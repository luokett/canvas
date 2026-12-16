#![cfg_attr(windows, windows_subsystem = "windows")]

mod desktop;
mod ipc_server;
mod monitor;
mod player;
mod state;
mod tray;

use canvas_core::ipc::{HostCommand, HostEvent, HostStatus, PlaybackState};
use canvas_core::{WallpaperItem, WallpaperKind};
use state::HostState;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

#[derive(Debug)]
enum AppMessage {
    Command(HostCommand),
    Monitor(monitor::MonitorEvent),
    Tray(tray::TrayAction),
}

#[derive(Debug, Default)]
struct Arguments {
    wallpaper: Option<PathBuf>,
    status: bool,
    help: bool,
}

fn parse_arguments() -> Arguments {
    let mut result = Arguments::default();
    let mut args = std::env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--wallpaper" => result.wallpaper = args.next().map(PathBuf::from),
            "--status" => result.status = true,
            "--help" | "-h" => result.help = true,
            _ => {}
        }
    }
    result
}

fn print_help() {
    println!("canvas-host [--wallpaper <path>] [--status] [--help]");
}

fn item_from_path(path: PathBuf) -> WallpaperItem {
    let id = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "command-line".to_string());
    let extension = path
        .extension()
        .map(|s| s.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let kind = match extension.as_str() {
        "jpg" | "jpeg" | "png" | "bmp" | "gif" | "webp" => WallpaperKind::Image,
        _ => WallpaperKind::Video,
    };
    WallpaperItem {
        title: id.clone(),
        id,
        entry_path: path.clone(),
        source_path: path,
        preview_path: None,
        kind,
        project: serde_json::Value::Null,
        scene_properties: serde_json::Map::new(),
        scale: 1.0,
        offset_x: 0.0,
        offset_y: 0.0,
        playback_rate: 1.0,
        web_audio_volume: 1.0,
        web_audio_muted: false,
    }
}

fn publish_events(events: Vec<HostEvent>, shared: &Arc<Mutex<HostStatus>>) {
    for event in events {
        if let HostEvent::Status { status } = event {
            if let Ok(mut target) = shared.lock() {
                *target = status;
            }
        }
    }
}

#[cfg(not(windows))]
fn main() {
    let args = parse_arguments();
    if args.help {
        print_help();
        return;
    }

    println!("canvas-host: Windows only runtime; core logic OK");

    let config = canvas_core::config::Config::default();
    let mut state = HostState::new(config);
    if let Some(path) = args.wallpaper {
        let item = item_from_path(path);
        let id = item.id.clone();
        let _ = state.apply_command(&HostCommand::SetWallpaper { item });
        state.pause_for("manual");
        state.resume_if_reason("fullscreen");
        let _ = state.apply_command(&HostCommand::Resume);
        let _ = state.apply_command(&HostCommand::SetWallpaper {
            item: item_from_path(PathBuf::from(format!("{id}.self-test"))),
        });
    } else {
        let _ = state.apply_command(&HostCommand::GetStatus);
    }

    if args.status {
        match serde_json::to_string(&state.status) {
            Ok(json) => println!("{json}"),
            Err(_) => println!("{{\"state\":\"Idle\",\"current_id\":null,\"attached\":false,\"paused_reason\":null}}"),
        }
    }
}

#[cfg(windows)]
fn allocate_console() {
    // GUI 子系统默认没有控制台；仅命令行自检需要输出时分配。
    unsafe {
        let _ = windows::Win32::System::Console::AllocConsole();
    }
}

#[cfg(windows)]
fn main() {
    let args = parse_arguments();
    if args.help || args.status {
        allocate_console();
    }
    if args.help {
        print_help();
        return;
    }

    use windows::core::w;
    use windows::Win32::Foundation::{GetLastError, ERROR_ALREADY_EXISTS};
    use windows::Win32::System::Threading::CreateMutexW;

    // 互斥体句柄故意保留到 run_windows 返回，形成整个宿主生命周期的单实例保护。
    let mutex = unsafe { CreateMutexW(None, true, w!("CanvasHostMutex")) };
    let already_exists = unsafe { GetLastError() } == ERROR_ALREADY_EXISTS;
    if already_exists {
        if args.status {
            if let Ok(Some(HostEvent::Status { status })) =
                ipc_server::send_command(&HostCommand::GetStatus)
            {
                if let Ok(json) = serde_json::to_string(&status) {
                    println!("{json}");
                }
            }
        } else if let Some(path) = args.wallpaper {
            let _ = ipc_server::send_command(&HostCommand::SetWallpaper {
                item: item_from_path(path),
            });
        }
        drop(mutex);
        return;
    }

    if args.status {
        let status = HostStatus {
            state: PlaybackState::Idle,
            current_id: None,
            attached: false,
            paused_reason: None,
        };
        if let Ok(json) = serde_json::to_string(&status) {
            println!("{json}");
        }
        return;
    }

    let config_path = canvas_core::config::Config::default_path();
    let config = canvas_core::config::Config::load(&config_path).unwrap_or_default();
    let _ = run_windows(config, args.wallpaper);
}

#[cfg(windows)]
fn run_windows(
    config: canvas_core::config::Config,
    wallpaper: Option<PathBuf>,
) -> std::io::Result<()> {
    let (app_tx, app_rx) = std::sync::mpsc::channel::<AppMessage>();
    let (command_tx, command_rx) = std::sync::mpsc::channel::<HostCommand>();

    let shared_status = Arc::new(Mutex::new(HostStatus {
        state: PlaybackState::Idle,
        current_id: None,
        attached: false,
        paused_reason: None,
    }));

    {
        let app_tx = app_tx.clone();
        std::thread::spawn(move || {
            while let Ok(command) = command_rx.recv() {
                if app_tx.send(AppMessage::Command(command)).is_err() {
                    break;
                }
            }
        });
    }

    ipc_server::serve(command_tx, Arc::clone(&shared_status));

    {
        let app_tx = app_tx.clone();
        monitor::spawn(
            config.clone(),
            std::sync::mpsc::channel::<monitor::MonitorEvent>().0,
        );
        // 使用独立事件通道，避免监控实现依赖主循环消息类型。
        let (monitor_tx, monitor_rx) = std::sync::mpsc::channel();
        monitor::spawn(config.clone(), monitor_tx);
        std::thread::spawn(move || {
            while let Ok(event) = monitor_rx.recv() {
                if app_tx.send(AppMessage::Monitor(event)).is_err() {
                    break;
                }
            }
        });
    }

    {
        let app_tx = app_tx.clone();
        let (tray_tx, tray_rx) = std::sync::mpsc::channel();
        tray::spawn(tray_tx);
        std::thread::spawn(move || {
            while let Ok(action) = tray_rx.recv() {
                if app_tx.send(AppMessage::Tray(action)).is_err() {
                    break;
                }
            }
        });
    }

    let mut state = HostState::new(config);
    let mut desktop = desktop::DesktopHost::default();
    let mut player = player::Player::new(None);
    desktop.remember_system_wallpaper().ok();

    if let Some(path) = wallpaper {
        let _ = app_tx.send(AppMessage::Command(HostCommand::SetWallpaper {
            item: item_from_path(path),
        }));
    }

    let mut running = true;
    while running {
        // 所有工作均由 IPC、托盘或 Windows 消息线程唤醒，无常驻轮询。
        let message = match app_rx.recv() {
            Ok(message) => message,
            Err(_) => break,
        };

        match message {
            AppMessage::Monitor(event) => match event {
                monitor::MonitorEvent::Pause(reason) => {
                    if state.pause_for(reason.as_str()) {
                        player.pause().ok();
                        monitor::set_playing(false);
                    }
                    publish_events(
                        vec![HostEvent::Status {
                            status: state.status.clone(),
                        }],
                        &shared_status,
                    );
                }
                monitor::MonitorEvent::Resume(reason) => {
                    if state.resume_if_reason(reason.as_str()) {
                        player.resume().ok();
                        monitor::set_playing(true);
                    }
                    publish_events(
                        vec![HostEvent::Status {
                            status: state.status.clone(),
                        }],
                        &shared_status,
                    );
                }
            },
            AppMessage::Tray(tray::TrayAction::TogglePause) => {
                let command = if state.status.state == PlaybackState::Paused {
                    HostCommand::Resume
                } else {
                    HostCommand::Pause
                };
                let _ = app_tx.send(AppMessage::Command(command));
            }
            AppMessage::Tray(tray::TrayAction::OpenPanel) => {}
            AppMessage::Tray(tray::TrayAction::Quit) => {
                let _ = app_tx.send(AppMessage::Command(HostCommand::Shutdown));
            }
            AppMessage::Command(command) => {
                match &command {
                    HostCommand::SetWallpaper { item } => {
                        if desktop.needs_reattach() {
                            desktop.detach().ok();
                            desktop.attach().ok();
                        }
                        if let Some(hwnd) = desktop.window_handle() {
                            player.set_hwnd(Some(hwnd));
                            if let Err(error) = player.play(&item.entry_path, item) {
                                eprintln!("canvas-host: mpv: {error}");
                            }
                        }
                        monitor::set_playing(true);
                    }
                    HostCommand::Pause => {
                        player.pause().ok();
                        monitor::set_playing(false);
                    }
                    HostCommand::Resume => {
                        player.resume().ok();
                        monitor::set_playing(true);
                    }
                    HostCommand::Stop | HostCommand::Shutdown => {
                        player.stop().ok();
                        monitor::set_playing(false);
                    }
                    HostCommand::SetFpsCap { fps } => {
                        player.set_fps_cap(*fps).ok();
                    }
                    HostCommand::SetMuted { muted } => {
                        player.set_muted(*muted).ok();
                    }
                    HostCommand::GetStatus => {}
                }

                if matches!(command, HostCommand::Shutdown) {
                    running = false;
                }
                let events = state.apply_command(&command);
                publish_events(events, &shared_status);
            }
        }
    }

    monitor::set_playing(false);
    player.stop().ok();
    desktop.detach().ok();
    desktop.restore_system_wallpaper().ok();
    Ok(())
}
