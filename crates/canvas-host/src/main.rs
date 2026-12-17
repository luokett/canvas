#![cfg_attr(windows, windows_subsystem = "windows")]

//! canvas-host：壁纸宿主进程。
//!
//! 分工：desktop 挂 WorkerW 表面（每屏/跨屏），player 放视频/图片
//! （mpv 硬解），web 放网页/场景（WebView2），scene 解包 scene.pkg，
//! taskbar 原生 accent 美化，shell_host 拉起 CanvasShellHost 注入
//! XAML 插件美化任务栏/托盘，playlist 轮换定时，monitor 事件驱动
//! 全屏/锁屏/电池暂停与显示器/Explorer 重启看护。
//! 主循环纯事件驱动（IPC/托盘/监控/轮换 tick），无轮询。

mod command;
mod desktop;
mod ipc_server;
mod monitor;
mod player;
mod playlist;
mod scene;
mod shell_host;
mod state;
mod taskbar;
mod tray;
mod web;

use canvas_core::ipc::{HostCommand, HostEvent, HostStatus, PlaybackState};
use canvas_core::{WallpaperItem, WallpaperKind};
use command::HostAction;
use state::HostState;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

#[derive(Debug)]
enum AppMessage {
    Action(HostAction),
    Monitor(monitor::MonitorEvent),
    Tray(tray::TrayAction),
    /// 播放列表轮换到点（generation 过期则丢弃）。
    PlaylistTick(u64),
    /// 场景解包完成（异步，避免大 pkg 解包堵住主循环）。
    ScenePrepared {
        item_id: String,
        result: Result<scene::PreparedScene, String>,
    },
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
    let file_name = path
        .file_name()
        .map(|s| s.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let id = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "command-line".to_string());
    let extension = path
        .extension()
        .map(|s| s.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let kind = if file_name == "scene.pkg" {
        WallpaperKind::Scene
    } else {
        match extension.as_str() {
            "jpg" | "jpeg" | "png" | "bmp" | "gif" | "webp" => WallpaperKind::Image,
            "html" | "htm" => WallpaperKind::Web,
            _ => WallpaperKind::Video,
        }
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
        web_audio_volume: -1.0,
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

/// GUI 子系统无控制台，eprintln 全部蒸发、故障无从排查（主人实测
/// 「功能都不行」却无任何日志）。把 panic 与关键日志落到配置目录
/// canvas-host.log，用户可直接回传。
#[cfg(windows)]
fn init_file_log() {
    let dir = canvas_core::config::Config::default_path()
        .parent()
        .map(|p| p.to_path_buf())
        .unwrap_or_else(std::env::temp_dir);
    let _ = std::fs::create_dir_all(&dir);
    let path = dir.join("canvas-host.log");
    std::panic::set_hook(Box::new(move |info| {
        use std::io::Write;
        if let Ok(mut file) = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(&path)
        {
            let _ = writeln!(file, "panic: {info}");
        }
    }));
}

#[cfg(windows)]
fn main() {
    init_file_log();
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

/// Windows 运行时上下文：主循环持有的全部子系统。
#[cfg(windows)]
struct Runtime {
    state: HostState,
    desktop: desktop::DesktopHost,
    player: player::Player,
    web: web::WebWallpaper,
    taskbar: taskbar::TaskbarTheme,
    shell: shell_host::ShellHostClient,
    playlist: Option<playlist::Playlist>,
    playlist_timer: playlist::PlaylistTimer,
    playlist_generation: u64,
    config_path: PathBuf,
    app_tx: std::sync::mpsc::Sender<AppMessage>,
}

#[cfg(windows)]
impl Runtime {
    fn save_config(&self) {
        // 界面进程可能同时在写配置（播放列表等）；只合并本进程负责的
        // 三个字段到磁盘最新版本，避免整表覆盖冲掉对方的修改。
        let mut fresh = canvas_core::config::Config::load(&self.config_path).unwrap_or_default();
        fresh.taskbar_mode = self.state.config.taskbar_mode.clone();
        fresh.taskbar_opacity = self.state.config.taskbar_opacity;
        fresh.multi_monitor_mode = self.state.config.multi_monitor_mode.clone();
        let _ = fresh.save(&self.config_path);
    }

    fn surfaces(&self) -> Vec<(isize, bool)> {
        self.desktop
            .surfaces()
            .iter()
            .map(|s| (s.window, s.primary))
            .collect()
    }

    fn web_surfaces(&self) -> Vec<(desktop::Rect, bool)> {
        self.desktop
            .surfaces()
            .iter()
            .map(|s| (s.rect, s.primary))
            .collect()
    }

    /// 确保桌面表面已挂载；force_sync 时重新枚举显示器/WorkerW
    /// （显示器变化/Explorer 重启才需要，普通切壁纸不做，避免反复
    /// 给 Progman 发分离 WorkerW 的消息）。返回表面是否重建过。
    fn ensure_attached(&mut self, force_sync: bool) -> bool {
        if self.desktop.needs_reattach() {
            let _ = self.desktop.detach();
            return self.desktop.attach().is_ok();
        }
        if force_sync {
            return self.desktop.sync_geometry().unwrap_or(false);
        }
        false
    }

    /// 把条目真正播到桌面上（按类型分发 mpv / WebView2）。
    fn play_item(&mut self, item: &WallpaperItem) {
        self.ensure_attached(false);
        let fps_cap = self.state.config.fps_cap;
        let muted = self.state.config.muted;
        let volume = self.state.config.volume;
        match item.kind {
            WallpaperKind::Web => {
                self.player.stop().ok();
                self.desktop.set_surfaces_visible(false);
                match web::prepare_web(item) {
                    Ok((folder, entry_rel)) => self.show_web(web::WebRequest {
                        folder,
                        entry_rel,
                        properties_json: web::properties_json(item, fps_cap),
                        fps_cap,
                        muted: muted || item.web_audio_muted,
                        volume: effective_volume(item, volume),
                    }),
                    Err(error) => eprintln!("canvas-host: web wallpaper: {error}"),
                }
            }
            WallpaperKind::Scene => {
                self.player.stop().ok();
                self.desktop.set_surfaces_visible(false);
                // 解包可能要几秒，放独立线程；完成回投主循环再上屏。
                // 期间用户切走则按 item_id 丢弃结果。
                let item = item.clone();
                let app_tx = self.app_tx.clone();
                std::thread::spawn(move || {
                    let result = scene::prepare_scene(&item).map_err(|error| error.to_string());
                    let _ = app_tx.send(AppMessage::ScenePrepared {
                        item_id: item.id.clone(),
                        result,
                    });
                });
            }
            WallpaperKind::Image | WallpaperKind::Video | WallpaperKind::ProjectPreview => {
                self.web.hide();
                self.desktop.set_surfaces_visible(true);
                let surfaces = self.surfaces();
                if let Err(error) = self.player.play(&item.entry_path, item, &surfaces) {
                    eprintln!("canvas-host: mpv: {error}");
                }
            }
            WallpaperKind::Unsupported => {
                eprintln!("canvas-host: 不支持的壁纸类型：{}", item.id);
            }
        }
        monitor::set_playing(self.state.status.state == PlaybackState::Playing);
    }

    fn show_web(&mut self, request: web::WebRequest) {
        let Some(worker) = self.desktop.worker_handle() else {
            eprintln!("canvas-host: 没有 WorkerW，网页壁纸无法挂载");
            return;
        };
        let surfaces = self.web_surfaces();
        self.web.show(worker, surfaces, request);
    }

    /// 显示器/Explorer 变化后：重挂表面并按当前条目重播。
    fn reattach_and_replay(&mut self) {
        let rebuilt = self.ensure_attached(true);
        if rebuilt {
            if let Some(item) = self.state.current_item.clone() {
                let paused = self.state.status.state == PlaybackState::Paused;
                self.play_item(&item);
                if paused {
                    self.apply_pause(true);
                }
            }
        }
    }

    fn apply_pause(&mut self, paused: bool) {
        if paused {
            self.player.pause().ok();
            self.web.set_paused(true);
            self.playlist_timer.suspend();
            monitor::set_playing(false);
        } else {
            // 静态图片保持 mpv 暂停（零重绘），不被全屏退出等自动恢复解冻。
            let is_static_image = self.state.current_item.as_ref().is_some_and(|item| {
                matches!(
                    item.kind,
                    WallpaperKind::Image | WallpaperKind::ProjectPreview
                )
            });
            if !is_static_image {
                self.player.resume().ok();
            }
            self.web.set_paused(false);
            self.playlist_timer.resume();
            monitor::set_playing(true);
        }
    }

    fn stop_playback(&mut self) {
        self.player.stop().ok();
        self.web.hide();
        self.desktop.set_surfaces_visible(true);
        monitor::set_playing(false);
    }

    fn set_playlist(&mut self, items: Vec<WallpaperItem>, interval_secs: u64) {
        self.playlist_generation += 1;
        self.playlist = playlist::Playlist::new(items, interval_secs);
        match &self.playlist {
            Some(list) => {
                let interval = list.interval();
                let first = list.current().clone();
                self.playlist_timer
                    .start(self.playlist_generation, interval);
                // 立即播第一项；暂停状态下只换内容不解除暂停。
                let paused = self.state.status.state == PlaybackState::Paused;
                self.state.apply_command(&HostCommand::SetWallpaper {
                    item: first.clone(),
                });
                self.play_item(&first);
                if paused {
                    self.state.pause_for("manual");
                    self.apply_pause(true);
                }
            }
            None => self.playlist_timer.cancel(),
        }
    }

    fn cancel_playlist(&mut self) {
        if self.playlist.take().is_some() {
            self.playlist_generation += 1;
            self.playlist_timer.cancel();
        }
    }

    fn advance_playlist(&mut self, manual: bool) {
        let Some(list) = &mut self.playlist else {
            return;
        };
        let paused = self.state.status.state == PlaybackState::Paused;
        if paused && !manual {
            return; // 暂停期间定时轮换不走（定时器已冻结，这里再兜底）
        }
        let next = list.advance().clone();
        self.state
            .apply_command(&HostCommand::SetWallpaper { item: next.clone() });
        self.play_item(&next);
        if paused {
            // 手动切下一张不解除暂停。
            self.state.pause_for("manual");
            self.apply_pause(true);
        }
    }

    /// 任务栏主题：原生 accent 永远先施加（同步、可验证、注入失败也有
    /// 效果），shell 运行时可用时再叠加注入插件（任务栏+托盘+开始菜单
    /// 的 XAML 表面）。旧版文件齐全就跳过原生、注入失败静默无效果，
    /// 主人实测美化完全不行即此。模式/透明度持久化，启动时恢复。
    fn apply_taskbar_theme(&mut self, mode: taskbar::TaskbarMode, opacity: f64) {
        let opacity = taskbar::normalize_opacity(opacity);
        let report = self.taskbar.apply(mode, opacity);
        eprintln!(
            "canvas-host: 任务栏原生 accent applied={} primary={} secondary={} xaml={} api={} shell_available={}",
            report.applied,
            report.primary_found,
            report.secondary_found,
            report.xaml_surfaces,
            report.api_available,
            self.shell.available()
        );
        if self.shell.available() {
            self.shell.apply(mode, opacity);
        }
        self.state.config.taskbar_mode = mode.as_str().to_string();
        self.state.config.taskbar_opacity = opacity;
        self.save_config();
    }
}

#[cfg(windows)]
fn effective_volume(item: &WallpaperItem, config_volume: f64) -> f64 {
    if item.web_audio_volume >= 0.0 {
        item.web_audio_volume.clamp(0.0, 1.0)
    } else {
        config_volume.clamp(0.0, 1.0)
    }
}

#[cfg(windows)]
fn run_windows(
    config: canvas_core::config::Config,
    wallpaper: Option<PathBuf>,
) -> std::io::Result<()> {
    let (app_tx, app_rx) = std::sync::mpsc::channel::<AppMessage>();
    let (action_tx, action_rx) = std::sync::mpsc::channel::<HostAction>();

    let shared_status = Arc::new(Mutex::new(HostStatus {
        state: PlaybackState::Idle,
        current_id: None,
        attached: false,
        paused_reason: None,
    }));

    {
        let app_tx = app_tx.clone();
        std::thread::spawn(move || {
            while let Ok(action) = action_rx.recv() {
                if app_tx.send(AppMessage::Action(action)).is_err() {
                    break;
                }
            }
        });
    }

    ipc_server::serve(action_tx, Arc::clone(&shared_status));

    {
        let app_tx = app_tx.clone();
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

    let (tick_tx, tick_rx) = std::sync::mpsc::channel::<u64>();
    {
        let app_tx = app_tx.clone();
        std::thread::spawn(move || {
            while let Ok(generation) = tick_rx.recv() {
                if app_tx.send(AppMessage::PlaylistTick(generation)).is_err() {
                    break;
                }
            }
        });
    }

    let mut runtime = Runtime {
        player: player::Player::new(config.fps_cap, config.muted, config.volume),
        state: HostState::new(config),
        desktop: desktop::DesktopHost::default(),
        web: web::WebWallpaper::new(),
        taskbar: taskbar::TaskbarTheme::new(),
        shell: shell_host::ShellHostClient::new(),
        playlist: None,
        playlist_timer: playlist::PlaylistTimer::spawn(tick_tx),
        playlist_generation: 0,
        config_path: canvas_core::config::Config::default_path(),
        app_tx: app_tx.clone(),
    };
    runtime.desktop.remember_system_wallpaper().ok();

    // 多屏模式按配置恢复（mirror/per_monitor = 每屏一份，span = 跨屏）。
    if runtime.state.config.multi_monitor_mode == "span" {
        let _ = runtime.desktop.set_mode(desktop::DisplayMode::Span);
    }
    // 任务栏主题按上次设置恢复（原 C++ ShellHostClient::resume）。
    if let Some(mode) = taskbar::TaskbarMode::parse(&runtime.state.config.taskbar_mode) {
        if mode != taskbar::TaskbarMode::System {
            let opacity = runtime.state.config.taskbar_opacity;
            runtime.apply_taskbar_theme(mode, opacity);
        }
    }

    if let Some(path) = wallpaper {
        let _ = app_tx.send(AppMessage::Action(HostAction::Core(
            HostCommand::SetWallpaper {
                item: item_from_path(path),
            },
        )));
    }

    let mut running = true;
    while running {
        // 所有工作均由 IPC、托盘、监控或轮换定时器唤醒，无常驻轮询。
        let message = match app_rx.recv() {
            Ok(message) => message,
            Err(_) => break,
        };

        match message {
            AppMessage::Monitor(event) => match event {
                monitor::MonitorEvent::Pause(reason) => {
                    if runtime.state.pause_for(reason.as_str()) {
                        runtime.apply_pause(true);
                    }
                }
                monitor::MonitorEvent::Resume(reason) => {
                    if runtime.state.resume_if_reason(reason.as_str()) {
                        runtime.apply_pause(false);
                    }
                }
                monitor::MonitorEvent::DisplayChanged => {
                    runtime.reattach_and_replay();
                    runtime.taskbar.reapply();
                }
                monitor::MonitorEvent::TaskbarCreated => {
                    // Explorer 重启：WorkerW/任务栏都是新窗口。
                    runtime.reattach_and_replay();
                    runtime.shell.reapply();
                    runtime.taskbar.reapply();
                }
            },
            AppMessage::Tray(action) => match action {
                tray::TrayAction::TogglePause => {
                    let command = if runtime.state.status.state == PlaybackState::Paused {
                        HostCommand::Resume
                    } else {
                        HostCommand::Pause
                    };
                    let _ = app_tx.send(AppMessage::Action(HostAction::Core(command)));
                }
                tray::TrayAction::NextWallpaper => runtime.advance_playlist(true),
                tray::TrayAction::TaskbarTheme(mode) => {
                    let opacity = runtime.state.config.taskbar_opacity;
                    runtime.apply_taskbar_theme(mode, opacity);
                }
                tray::TrayAction::ToggleDisplayMode => {
                    let mode = runtime.desktop.mode().toggled();
                    if runtime.desktop.set_mode(mode).unwrap_or(false) {
                        runtime.state.config.multi_monitor_mode = match mode {
                            desktop::DisplayMode::Span => "span".to_string(),
                            desktop::DisplayMode::PerMonitor => "mirror".to_string(),
                        };
                        runtime.save_config();
                        if let Some(item) = runtime.state.current_item.clone() {
                            runtime.play_item(&item);
                        }
                    }
                }
                tray::TrayAction::OpenPanel => {}
                tray::TrayAction::Quit => {
                    let _ =
                        app_tx.send(AppMessage::Action(HostAction::Core(HostCommand::Shutdown)));
                }
            },
            AppMessage::ScenePrepared { item_id, result } => {
                let still_current = runtime
                    .state
                    .current_item
                    .as_ref()
                    .is_some_and(|item| item.id == item_id);
                if still_current {
                    match result {
                        Ok(prepared) => {
                            if prepared.layer_count == 0 {
                                eprintln!(
                                    "canvas-host: scene {item_id} 无可提取图层（粒子/特效/.tex 压缩贴图未复刻），呈现背景"
                                );
                            }
                            let fps_cap = runtime.state.config.fps_cap;
                            let properties_json = runtime
                                .state
                                .current_item
                                .as_ref()
                                .map(|item| web::properties_json(item, fps_cap))
                                .unwrap_or_else(|| "{}".to_string());
                            runtime.show_web(web::WebRequest {
                                folder: prepared.dir,
                                entry_rel: prepared.entry_name,
                                properties_json,
                                fps_cap,
                                muted: true, // 场景页无音频，恒静音省开销
                                volume: 0.0,
                            });
                            if runtime.state.status.state == PlaybackState::Paused {
                                runtime.web.set_paused(true);
                            }
                        }
                        Err(error) => eprintln!("canvas-host: scene wallpaper: {error}"),
                    }
                }
            }
            AppMessage::PlaylistTick(generation) => {
                if generation == runtime.playlist_generation {
                    runtime.advance_playlist(false);
                }
            }
            AppMessage::Action(action) => {
                running = handle_action(&mut runtime, action);
            }
        }

        runtime.state.status.attached = runtime.desktop.is_attached();
        publish_events(
            vec![HostEvent::Status {
                status: runtime.state.status.clone(),
            }],
            &shared_status,
        );
    }

    monitor::set_playing(false);
    runtime.playlist_timer.cancel();
    runtime.stop_playback();
    runtime.web.shutdown();
    runtime.shell.restore_on_exit();
    runtime.taskbar.restore();
    runtime.desktop.detach().ok();
    runtime.desktop.restore_system_wallpaper().ok();
    Ok(())
}

/// 处理一条 IPC 动作；返回是否继续运行。
#[cfg(windows)]
fn handle_action(runtime: &mut Runtime, action: HostAction) -> bool {
    match action {
        HostAction::SetPlaylist {
            items,
            interval_secs,
        } => {
            runtime.set_playlist(items, interval_secs);
            true
        }
        HostAction::ApplyTaskbarTheme { mode, opacity } => {
            match taskbar::TaskbarMode::parse(&mode) {
                Some(mode) => runtime.apply_taskbar_theme(mode, opacity),
                None => eprintln!("canvas-host: 未知任务栏模式 {mode:?}，忽略"),
            }
            true
        }
        HostAction::Core(command) => {
            match &command {
                HostCommand::SetWallpaper { item } => {
                    // 手动选壁纸取消轮换，避免定时器把用户选择冲掉。
                    runtime.cancel_playlist();
                    let item = item.clone();
                    runtime.state.apply_command(&command);
                    runtime.play_item(&item);
                    return true;
                }
                HostCommand::Pause => {
                    runtime.state.apply_command(&command);
                    runtime.apply_pause(true);
                    return true;
                }
                HostCommand::Resume => {
                    runtime.state.apply_command(&command);
                    if runtime.state.status.state == PlaybackState::Playing {
                        runtime.apply_pause(false);
                    }
                    return true;
                }
                HostCommand::Stop => {
                    runtime.cancel_playlist();
                    runtime.stop_playback();
                }
                HostCommand::SetFpsCap { fps } => {
                    runtime.player.set_fps_cap(*fps).ok();
                    runtime.web.set_fps_cap(*fps);
                }
                HostCommand::SetMuted { muted } => {
                    runtime.player.set_muted(*muted).ok();
                    runtime.web.set_muted(*muted);
                }
                HostCommand::SetPlaylist {
                    items,
                    interval_secs,
                } => {
                    // 经 core 变体直达时与 HostAction 路径等价。
                    runtime.set_playlist(items.clone(), *interval_secs);
                    return true;
                }
                HostCommand::ApplyTaskbarTheme { mode, opacity } => {
                    if let Some(mode) = taskbar::TaskbarMode::parse(mode) {
                        runtime.apply_taskbar_theme(mode, *opacity);
                    }
                    return true;
                }
                HostCommand::GetStatus | HostCommand::Shutdown => {}
            }
            let shutdown = matches!(command, HostCommand::Shutdown);
            runtime.state.apply_command(&command);
            !shutdown
        }
    }
}
