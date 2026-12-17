//! 播放状态机（跨平台纯逻辑）。
//!
//! 设计要点（降开销）：状态变化才产生事件，主循环据事件驱动
//! player/desktop，不轮询。自动暂停带 reason，恢复时只认同因，
//! 手动暂停不会被全屏退出之类的自动事件误恢复。

use canvas_core::config::Config;
use canvas_core::ipc::{HostCommand, HostEvent, HostStatus, PlaybackState};
use canvas_core::WallpaperItem;

pub struct HostState {
    pub status: HostStatus,
    pub config: Config,
    /// 当前壁纸条目（显示器变化/Explorer 重启后按它重挂重播）。
    pub current_item: Option<WallpaperItem>,
}

impl HostState {
    pub fn new(config: Config) -> Self {
        Self {
            status: HostStatus {
                state: PlaybackState::Idle,
                current_id: None,
                attached: false,
                paused_reason: None,
            },
            config,
            current_item: None,
        }
    }

    /// 应用一条 IPC/托盘命令，返回要广播的事件。
    pub fn apply_command(&mut self, cmd: &HostCommand) -> Vec<HostEvent> {
        match cmd {
            HostCommand::SetWallpaper { item } => {
                self.current_item = Some(item.clone());
                self.status.current_id = Some(item.id.clone());
                self.status.state = PlaybackState::Playing;
                self.status.paused_reason = None;
                self.config.current_wallpaper_id = Some(item.id.clone());
                vec![
                    HostEvent::WallpaperChanged {
                        id: item.id.clone(),
                    },
                    self.status_event(),
                ]
            }
            HostCommand::Pause => {
                self.pause_for("manual");
                vec![self.status_event()]
            }
            HostCommand::Resume => {
                if self.status.state == PlaybackState::Paused {
                    self.status.state = PlaybackState::Playing;
                    self.status.paused_reason = None;
                }
                vec![self.status_event()]
            }
            HostCommand::Stop => {
                self.status.state = PlaybackState::Stopped;
                self.current_item = None;
                self.status.current_id = None;
                self.status.paused_reason = None;
                vec![self.status_event()]
            }
            HostCommand::GetStatus => vec![self.status_event()],
            HostCommand::SetFpsCap { fps } => {
                self.config.fps_cap = (*fps).clamp(1, 240);
                vec![self.status_event()]
            }
            HostCommand::SetMuted { muted } => {
                self.config.muted = *muted;
                vec![self.status_event()]
            }
            // 轮换与任务栏主题的运行时处理在 main；状态机只回状态快照。
            HostCommand::SetPlaylist { .. } | HostCommand::ApplyTaskbarTheme { .. } => {
                vec![self.status_event()]
            }
            HostCommand::Shutdown => {
                self.status.state = PlaybackState::Stopped;
                vec![self.status_event()]
            }
        }
    }

    /// 自动暂停（全屏/锁屏/电池/手动）。仅 Playing 时生效，
    /// 返回是否真的发生了暂停（主循环据此停 player，避免重复调用）。
    pub fn pause_for(&mut self, reason: &str) -> bool {
        if self.status.state != PlaybackState::Playing {
            return false;
        }
        self.status.state = PlaybackState::Paused;
        self.status.paused_reason = Some(reason.to_string());
        true
    }

    /// 仅当暂停原因匹配时恢复，防止手动暂停被自动事件冲掉。
    pub fn resume_if_reason(&mut self, reason: &str) -> bool {
        if self.status.state != PlaybackState::Paused {
            return false;
        }
        if self.status.paused_reason.as_deref() != Some(reason) {
            return false;
        }
        self.status.state = PlaybackState::Playing;
        self.status.paused_reason = None;
        true
    }

    fn status_event(&self) -> HostEvent {
        HostEvent::Status {
            status: self.status.clone(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use canvas_core::{WallpaperItem, WallpaperKind};
    use std::path::PathBuf;

    fn item(id: &str) -> WallpaperItem {
        WallpaperItem {
            id: id.to_string(),
            title: id.to_string(),
            source_path: PathBuf::from("a.mp4"),
            entry_path: PathBuf::from("a.mp4"),
            preview_path: None,
            kind: WallpaperKind::Video,
            project: serde_json::Value::Null,
            scene_properties: serde_json::Map::new(),
            scale: 1.0,
            offset_x: 0.0,
            offset_y: 0.0,
            playback_rate: 1.0,
            web_audio_volume: -1.0,
            web_audio_muted: false,
        }
    }

    #[test]
    fn set_pause_resume_stop() {
        let mut s = HostState::new(Config::default());
        let ev = s.apply_command(&HostCommand::SetWallpaper { item: item("w1") });
        assert_eq!(s.status.state, PlaybackState::Playing);
        assert!(matches!(ev[0], HostEvent::WallpaperChanged { .. }));

        assert!(s.pause_for("fullscreen"));
        assert!(!s.pause_for("locked")); // 已暂停不叠加
        assert!(!s.resume_if_reason("locked")); // 异因不恢复
        assert!(s.resume_if_reason("fullscreen"));

        s.apply_command(&HostCommand::Pause);
        assert_eq!(s.status.paused_reason.as_deref(), Some("manual"));
        assert!(!s.resume_if_reason("fullscreen")); // 手动暂停不被自动恢复
        s.apply_command(&HostCommand::Resume);
        assert_eq!(s.status.state, PlaybackState::Playing);

        s.apply_command(&HostCommand::Stop);
        assert_eq!(s.status.state, PlaybackState::Stopped);
        assert_eq!(s.status.current_id, None);
    }

    #[test]
    fn fps_cap_clamped() {
        let mut s = HostState::new(Config::default());
        s.apply_command(&HostCommand::SetFpsCap { fps: 9999 });
        assert_eq!(s.config.fps_cap, 240);
    }
}
