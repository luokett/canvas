use canvas_core::config::Config;
use std::sync::mpsc::Sender;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PauseReason {
    Fullscreen,
    Locked,
    Battery,
    Manual,
}

impl PauseReason {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Fullscreen => "fullscreen",
            Self::Locked => "locked",
            Self::Battery => "battery",
            Self::Manual => "manual",
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub enum MonitorEvent {
    Pause(PauseReason),
    Resume(PauseReason),
    /// 显示器插拔/分辨率变化（WM_DISPLAYCHANGE）：表面需要重挂。
    DisplayChanged,
    /// Explorer 重启（TaskbarCreated 广播）：WorkerW 与任务栏都是新窗口，
    /// 壁纸表面重挂 + 任务栏主题重新注入/施加。
    TaskbarCreated,
}

pub struct Monitor;

#[cfg(windows)]
mod imp {
    use super::*;
    use crate::desktop::DesktopHost;
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicBool, AtomicIsize, Ordering};
    use std::sync::{Mutex, OnceLock};
    use windows::core::w;
    use windows::Win32::Foundation::{HWND, LPARAM, LRESULT, WPARAM};
    use windows::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows::Win32::System::Power::{GetSystemPowerStatus, SYSTEM_POWER_STATUS};
    use windows::Win32::System::RemoteDesktop::{
        WTSRegisterSessionNotification, WTSUnRegisterSessionNotification, NOTIFY_FOR_THIS_SESSION,
    };
    use windows::Win32::UI::WindowsAndMessaging::*;

    // WM_WTSSESSION_CHANGE 的 wParam 值（windows crate 未导出常量，按 MSDN 定义）
    const WTS_SESSION_LOCK: u32 = 0x7;
    const WTS_SESSION_UNLOCK: u32 = 0x8;

    static SENDER: OnceLock<Sender<MonitorEvent>> = OnceLock::new();
    static PLAYING: AtomicBool = AtomicBool::new(false);
    static WINDOW: AtomicIsize = AtomicIsize::new(0);
    static PAUSE_FULLSCREEN: AtomicBool = AtomicBool::new(true);
    static PAUSE_LOCK: AtomicBool = AtomicBool::new(true);
    static PAUSE_BATTERY: AtomicBool = AtomicBool::new(true);
    static FLAGS: OnceLock<Mutex<ConditionFlags>> = OnceLock::new();
    /// RegisterWindowMessageW("TaskbarCreated") 的消息号（运行时注册）。
    static TASKBAR_CREATED_MSG: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);

    #[derive(Default)]
    struct ConditionFlags {
        fullscreen: bool,
        locked: bool,
        battery: bool,
    }

    fn send(event: MonitorEvent) {
        if let Some(sender) = SENDER.get() {
            let _ = sender.send(event);
        }
    }

    fn flags() -> &'static Mutex<ConditionFlags> {
        FLAGS.get_or_init(|| Mutex::new(ConditionFlags::default()))
    }

    fn update_fullscreen() {
        if !PLAYING.load(Ordering::Relaxed) || !PAUSE_FULLSCREEN.load(Ordering::Relaxed) {
            return;
        }
        let covered = DesktopHost::default().is_covered();
        if let Ok(mut state) = flags().lock() {
            if covered != state.fullscreen {
                state.fullscreen = covered;
                send(if covered {
                    MonitorEvent::Pause(PauseReason::Fullscreen)
                } else {
                    MonitorEvent::Resume(PauseReason::Fullscreen)
                });
            }
        }
    }

    fn update_lock(locked: bool) {
        if !PAUSE_LOCK.load(Ordering::Relaxed) {
            return;
        }
        if let Ok(mut state) = flags().lock() {
            if state.locked != locked {
                state.locked = locked;
                send(if locked {
                    MonitorEvent::Pause(PauseReason::Locked)
                } else {
                    MonitorEvent::Resume(PauseReason::Locked)
                });
            }
        }
    }

    fn update_battery() {
        if !PAUSE_BATTERY.load(Ordering::Relaxed) {
            return;
        }
        let mut status = SYSTEM_POWER_STATUS::default();
        let battery =
            unsafe { GetSystemPowerStatus(&mut status).is_ok() } && status.ACLineStatus == 0;
        if let Ok(mut state) = flags().lock() {
            if state.battery != battery {
                state.battery = battery;
                send(if battery {
                    MonitorEvent::Pause(PauseReason::Battery)
                } else {
                    MonitorEvent::Resume(PauseReason::Battery)
                });
            }
        }
    }

    fn hwnd(raw: isize) -> HWND {
        HWND(raw as *mut c_void)
    }

    unsafe extern "system" fn window_proc(
        window: HWND,
        message: u32,
        wparam: WPARAM,
        lparam: LPARAM,
    ) -> LRESULT {
        let taskbar_created = TASKBAR_CREATED_MSG.load(Ordering::Relaxed);
        if taskbar_created != 0 && message == taskbar_created {
            send(MonitorEvent::TaskbarCreated);
            return LRESULT(0);
        }
        match message {
            WM_WTSSESSION_CHANGE => {
                if wparam.0 as u32 == WTS_SESSION_LOCK {
                    update_lock(true);
                } else if wparam.0 as u32 == WTS_SESSION_UNLOCK {
                    update_lock(false);
                }
                LRESULT(0)
            }
            WM_POWERBROADCAST => {
                // 电源事件到达时才查询，不周期性读取电池状态。
                update_battery();
                LRESULT(1)
            }
            WM_TIMER => {
                // 唯一低频检测：仅播放时由 set_playing 创建 1 秒定时器。
                update_fullscreen();
                LRESULT(0)
            }
            WM_DISPLAYCHANGE => {
                send(MonitorEvent::DisplayChanged);
                LRESULT(0)
            }
            WM_DESTROY => {
                let _ = WTSUnRegisterSessionNotification(window);
                PostQuitMessage(0);
                LRESULT(0)
            }
            _ => DefWindowProcW(window, message, wparam, lparam),
        }
    }

    pub fn spawn(config: Config, tx: Sender<MonitorEvent>) {
        let _ = SENDER.set(tx);
        PAUSE_FULLSCREEN.store(config.pause_on_fullscreen, Ordering::Relaxed);
        PAUSE_LOCK.store(config.pause_on_lock, Ordering::Relaxed);
        PAUSE_BATTERY.store(config.pause_on_battery, Ordering::Relaxed);

        std::thread::spawn(|| unsafe {
            let module = match GetModuleHandleW(None) {
                Ok(module) => module,
                Err(_) => return,
            };
            let instance = module.into();
            let class = WNDCLASSEXW {
                cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
                lpfnWndProc: Some(window_proc),
                hInstance: instance,
                lpszClassName: w!("CanvasMonitorWnd"),
                ..Default::default()
            };
            let _ = RegisterClassExW(&class);
            let window = match CreateWindowExW(
                WINDOW_EX_STYLE::default(),
                w!("CanvasMonitorWnd"),
                w!("CanvasMonitor"),
                // 隐藏的普通顶层窗口：HWND_MESSAGE 收不到 TaskbarCreated
                // 这类广播消息，故不用 message-only 窗口。
                WINDOW_STYLE::default(),
                0,
                0,
                0,
                0,
                None,
                None,
                instance,
                None,
            ) {
                Ok(window) => window,
                Err(_) => return,
            };
            WINDOW.store(window.0 as isize, Ordering::Release);
            // Explorer 重启广播；消息号运行时注册。
            let taskbar_created = RegisterWindowMessageW(w!("TaskbarCreated"));
            TASKBAR_CREATED_MSG.store(taskbar_created, Ordering::Relaxed);
            let _ = WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION);
            update_battery();

            // 消息阻塞等待：锁屏、会话及电源变化完全事件驱动，无忙等。
            let mut message = MSG::default();
            while GetMessageW(&mut message, None, 0, 0).into() {
                let _ = TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        });
    }

    pub fn set_playing(playing: bool) {
        PLAYING.store(playing, Ordering::Relaxed);
        let raw = WINDOW.load(Ordering::Acquire);
        if raw == 0 {
            return;
        }
        unsafe {
            if playing {
                let _ = SetTimer(hwnd(raw), 1, 1000, None);
            } else {
                let _ = KillTimer(hwnd(raw), 1);
                if let Ok(mut state) = flags().lock() {
                    state.fullscreen = false;
                }
            }
        }
    }
}

#[cfg(windows)]
pub use imp::{set_playing, spawn};

#[cfg(not(windows))]
pub fn spawn(_config: Config, _tx: Sender<MonitorEvent>) {
    // 非 Windows 仅用于核心逻辑自检，不生成模拟电源或锁屏事件。
}

#[cfg(not(windows))]
pub fn set_playing(_playing: bool) {}
