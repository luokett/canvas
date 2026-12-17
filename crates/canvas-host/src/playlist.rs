//! 播放列表轮换：纯逻辑 + 单个事件驱动定时线程。
//!
//! 开销：定时线程平时阻塞在 `recv_timeout(剩余时长)` 上，无轮询、无忙等；
//! 暂停（手动/全屏/锁屏/电池）时冻结剩余时长，恢复后接着走，不在暂停期间
//! 轮换，也不因暂停把间隔重新拉满。

use canvas_core::WallpaperItem;
use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender};
use std::time::{Duration, Instant};

/// 轮换间隔下限，防止界面误传 0/1 秒导致壁纸疯狂切换烧 CPU。
pub const MIN_INTERVAL_SECS: u64 = 5;

#[derive(Debug, Clone, Default)]
pub struct Playlist {
    items: Vec<WallpaperItem>,
    interval: Duration,
    index: usize,
}

impl Playlist {
    /// items 少于 2 个或 interval 为 0 时返回 None（等价于取消轮换）。
    pub fn new(items: Vec<WallpaperItem>, interval_secs: u64) -> Option<Self> {
        if items.len() < 2 || interval_secs == 0 {
            return None;
        }
        Some(Self {
            items,
            interval: Duration::from_secs(interval_secs.max(MIN_INTERVAL_SECS)),
            index: 0,
        })
    }

    pub fn interval(&self) -> Duration {
        self.interval
    }

    pub fn current(&self) -> &WallpaperItem {
        &self.items[self.index]
    }

    /// 推进到下一项并返回它（循环）。
    pub fn advance(&mut self) -> &WallpaperItem {
        self.index = (self.index + 1) % self.items.len();
        self.current()
    }

    pub fn len(&self) -> usize {
        self.items.len()
    }
}

enum TimerControl {
    /// 开始/重启计时；generation 用于主循环丢弃过期 tick。
    Start {
        generation: u64,
        interval: Duration,
    },
    /// 冻结剩余时长（暂停期间不轮换）。
    Suspend,
    /// 按冻结的剩余时长继续。
    Resume,
    Cancel,
}

/// 轮换定时器句柄。内部线程随句柄 drop 时的 Cancel 退出。
pub struct PlaylistTimer {
    control: Sender<TimerControl>,
}

impl PlaylistTimer {
    /// tick 通道收到 generation 时，主循环应推进播放列表。
    pub fn spawn(tick_tx: Sender<u64>) -> Self {
        let (control_tx, control_rx) = std::sync::mpsc::channel::<TimerControl>();
        std::thread::spawn(move || timer_loop(control_rx, tick_tx));
        Self {
            control: control_tx,
        }
    }

    pub fn start(&self, generation: u64, interval: Duration) {
        let _ = self.control.send(TimerControl::Start {
            generation,
            interval,
        });
    }

    pub fn suspend(&self) {
        let _ = self.control.send(TimerControl::Suspend);
    }

    pub fn resume(&self) {
        let _ = self.control.send(TimerControl::Resume);
    }

    pub fn cancel(&self) {
        let _ = self.control.send(TimerControl::Cancel);
    }
}

fn timer_loop(control_rx: Receiver<TimerControl>, tick_tx: Sender<u64>) {
    // deadline 为 None 表示未在计时（未开始/已取消/暂停冻结中）。
    let mut deadline: Option<Instant> = None;
    let mut frozen_remaining: Option<Duration> = None;
    let mut generation: u64 = 0;
    let mut interval = Duration::ZERO;

    loop {
        let message = match deadline {
            Some(at) => {
                let wait = at.saturating_duration_since(Instant::now());
                match control_rx.recv_timeout(wait) {
                    Ok(message) => Some(message),
                    Err(RecvTimeoutError::Timeout) => {
                        // 到点：通知主循环轮换，并立即排下一轮。
                        if tick_tx.send(generation).is_err() {
                            return;
                        }
                        deadline = Some(Instant::now() + interval);
                        continue;
                    }
                    Err(RecvTimeoutError::Disconnected) => return,
                }
            }
            None => match control_rx.recv() {
                Ok(message) => Some(message),
                Err(_) => return,
            },
        };

        match message {
            Some(TimerControl::Start {
                generation: gen,
                interval: span,
            }) => {
                generation = gen;
                interval = span;
                frozen_remaining = None;
                deadline = Some(Instant::now() + span);
            }
            Some(TimerControl::Suspend) => {
                if let Some(at) = deadline.take() {
                    frozen_remaining = Some(at.saturating_duration_since(Instant::now()));
                }
            }
            Some(TimerControl::Resume) => {
                if deadline.is_none() {
                    if let Some(remaining) = frozen_remaining.take() {
                        deadline = Some(Instant::now() + remaining);
                    }
                }
            }
            Some(TimerControl::Cancel) => {
                deadline = None;
                frozen_remaining = None;
            }
            None => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use canvas_core::WallpaperKind;
    use std::path::PathBuf;

    fn item(id: &str) -> WallpaperItem {
        WallpaperItem {
            id: id.to_string(),
            title: id.to_string(),
            source_path: PathBuf::from(format!("{id}.mp4")),
            entry_path: PathBuf::from(format!("{id}.mp4")),
            kind: WallpaperKind::Video,
            ..Default::default()
        }
    }

    #[test]
    fn playlist_requires_two_items_and_interval() {
        assert!(Playlist::new(vec![], 60).is_none());
        assert!(Playlist::new(vec![item("a")], 60).is_none());
        assert!(Playlist::new(vec![item("a"), item("b")], 0).is_none());
        let list = Playlist::new(vec![item("a"), item("b")], 1).unwrap();
        assert_eq!(list.interval(), Duration::from_secs(MIN_INTERVAL_SECS));
    }

    #[test]
    fn playlist_cycles() {
        let mut list = Playlist::new(vec![item("a"), item("b"), item("c")], 60).unwrap();
        assert_eq!(list.current().id, "a");
        assert_eq!(list.advance().id, "b");
        assert_eq!(list.advance().id, "c");
        assert_eq!(list.advance().id, "a");
    }

    #[test]
    fn timer_ticks_and_suspend_freezes() {
        let (tick_tx, tick_rx) = std::sync::mpsc::channel();
        let timer = PlaylistTimer::spawn(tick_tx);
        timer.start(7, Duration::from_millis(60));
        // 暂停冻结：远超间隔也不应 tick。
        timer.suspend();
        assert!(tick_rx.recv_timeout(Duration::from_millis(200)).is_err());
        // 恢复后按剩余时长 tick。
        timer.resume();
        assert_eq!(tick_rx.recv_timeout(Duration::from_secs(2)).unwrap(), 7);
        timer.cancel();
    }
}
