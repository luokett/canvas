//! Canvas 控制面板（Tauri 2）后端。
//!
//! 设计边界（降开销的核心）：
//! - 本进程 = 「界面 + 编排」：读写配置、维护壁纸库内存副本、把用户意图翻译成 IPC 指令；
//! - 真正常驻、真正调用桌面 API 的是 `canvas-host.exe`，两者通过 Windows 命名管道
//!   `\\.\pipe\canvas-host` 交换「一行 JSON」；
//! - 面板进程退出后本进程不留任何线程、定时器或钩子 —— 常驻的只有 host，
//!   所以这里没有 `spawn`、没有 `loop`、没有 `tokio::time`，一切按需触发。

use std::path::{Path, PathBuf};
use std::sync::Mutex;

use tauri::{Manager, State};

#[cfg(windows)]
use canvas_core::ipc::encode_line;
use canvas_core::ipc::{HostCommand, HostEvent, HostStatus};
use canvas_core::{importer, update, Config, ImportResult, Library, UpdateInfo, WallpaperItem};

/// host 命名管道名（与 canvas-host 侧约定一致）。
#[cfg(windows)]
const HOST_PIPE: &str = r"\\.\pipe\canvas-host";

/// 面板进程的共享状态，由 `app.manage` 注入，命令里用 `State<'_, AppState>` 取。
struct AppState {
    /// 壁纸库的内存副本：启动时读一次，之后所有增改都在这把锁里串行执行，
    /// 避免「导入」与「设为壁纸」并发时互相覆盖写盘。
    library: Mutex<Library>,
    /// 配置文件路径（`Config::default_path()`）。
    config_path: PathBuf,
    /// 当前 `library.json` 路径：`save_config` 改了 `library_path` 时要跟着换。
    library_path: Mutex<PathBuf>,
}

fn lock_poisoned() -> String {
    "壁纸库状态锁被污染".to_string()
}

// ---------------------------------------------------------------------------
// 路径解析
// ---------------------------------------------------------------------------

/// 库文件路径：`config.library_path` 优先（`canvas-core` 中为 `Option<PathBuf>`），
/// 未配置则落到配置目录下的 `library.json`。
fn resolve_library_path(cfg: &Config) -> PathBuf {
    match cfg.library_path.clone() {
        Some(p) if !p.as_os_str().is_empty() => p,
        _ => default_library_path(),
    }
}

/// 与 `config.json` 同目录：`%APPDATA%\fun.luonew.canvas\library.json`。
fn default_library_path() -> PathBuf {
    Config::default_path()
        .parent()
        .map(|dir| dir.join("library.json"))
        .unwrap_or_else(|| PathBuf::from("library.json"))
}

// ---------------------------------------------------------------------------
// 命名管道桥（与 canvas-host 通信）
// ---------------------------------------------------------------------------

/// 向 canvas-host 发一条指令，并读回它的一行应答（单向指令无应答时返回 `None`）。
///
/// 热路径：host 常驻 → 直接连管道，一次写入 + 一次按行读取，微秒级，
/// 不会给界面引入可感知延迟。
#[cfg(windows)]
fn send_to_host(cmd: &HostCommand) -> Result<Option<HostEvent>, String> {
    use std::io::{BufRead, BufReader, Write};

    let line = encode_line(cmd).map_err(|e| format!("编码 IPC 指令失败：{e}"))?;
    let mut pipe = connect_host()?;

    pipe.write_all(line.as_bytes())
        .and_then(|_| pipe.flush())
        .map_err(|e| format!("写入 host 管道失败：{e}"))?;

    // 约定：host 对每条指令至多回写一行 HostEvent，因此这里不会长等。
    let mut reader = BufReader::new(pipe);
    let mut buf = String::new();
    match reader.read_line(&mut buf) {
        // 0 字节 = 对端关闭且无应答（Pause/Resume 这类单向下发）
        Ok(0) => Ok(None),
        Ok(_) => {
            let text = buf.trim();
            if text.is_empty() {
                return Ok(None);
            }
            serde_json::from_str::<HostEvent>(text)
                .map(Some)
                .map_err(|e| format!("解析 host 应答失败：{e}"))
        }
        Err(e) => Err(format!("读取 host 应答失败：{e}")),
    }
}

/// 连接 host 管道：热路径直接连；连不上则拉起同目录的 `canvas-host.exe` 后重试一次。
#[cfg(windows)]
fn connect_host() -> Result<std::fs::File, String> {
    use std::time::Duration;

    let try_open = || {
        std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(HOST_PIPE)
    };

    // 热路径：host 已常驻
    if let Ok(file) = try_open() {
        return Ok(file);
    }

    // 冷路径：管道不存在 —— 拉起 host，然后轮询等待管道就绪（最多 500ms）。
    // 这段等待只发生在「host 首次被拉起」时，不影响日常指令延迟。
    spawn_host()?;
    for _ in 0..10 {
        std::thread::sleep(Duration::from_millis(50));
        if let Ok(file) = try_open() {
            return Ok(file);
        }
    }
    Err("连接 canvas-host 管道失败：host 未就绪".to_string())
}

/// 启动与面板 exe 同目录部署的 `canvas-host.exe`。
/// spawn 后立即返回：host 是常驻进程，面板退出后它继续活着。
#[cfg(windows)]
fn spawn_host() -> Result<(), String> {
    use std::process::Command;

    let host = std::env::current_exe()
        .ok()
        .and_then(|exe| exe.parent().map(|dir| dir.join("canvas-host.exe")))
        .ok_or_else(|| "无法定位当前可执行文件路径".to_string())?;

    if !host.is_file() {
        return Err(format!("找不到 host 程序：{}", host.display()));
    }

    Command::new(&host)
        .spawn()
        .map(|_| ())
        .map_err(|e| format!("启动 canvas-host 失败：{e}"))
}

/// 非 Windows 平台（本机 Linux 上跑 `cargo check` / 联调）：
/// 既没有命名管道也没有 host，一律「受理成功且无应答」，让上层走 mock 分支。
#[cfg(not(windows))]
fn send_to_host(_cmd: &HostCommand) -> Result<Option<HostEvent>, String> {
    Ok(None)
}

/// 查询 host 状态。
#[cfg(windows)]
fn status_from_host() -> Result<HostStatus, String> {
    match send_to_host(&HostCommand::GetStatus)? {
        Some(HostEvent::Status { status }) => Ok(status),
        _ => Err("host 未返回状态".to_string()),
    }
}

/// 非 Windows：用空 JSON 反序列化出一份默认状态（`HostStatus` 字段带 serde default），
/// 仅用于本机编译/联调，不作为发布行为。
#[cfg(not(windows))]
fn status_from_host() -> Result<HostStatus, String> {
    serde_json::from_str::<HostStatus>("{}").map_err(|e| format!("mock 状态不可用：{e}"))
}

// ---------------------------------------------------------------------------
// Tauri 命令
// ---------------------------------------------------------------------------

/// 列出壁纸库全部条目（只读内存副本，不碰磁盘，切页零延迟）。
#[tauri::command]
fn list_wallpapers(state: State<'_, AppState>) -> Result<Vec<WallpaperItem>, String> {
    let lib = state.library.lock().map_err(|_| lock_poisoned())?;
    Ok(lib.items().to_vec())
}

/// 导入一个文件/目录到壁纸库，返回导入的条目。
#[tauri::command]
fn import_wallpaper(state: State<'_, AppState>, path: String) -> Result<WallpaperItem, String> {
    let item = importer::import_path(Path::new(&path)).map_err(|e| e.to_string())?;
    let mut lib = state.library.lock().map_err(|_| lock_poisoned())?;
    if lib.contains_same_content(&item) {
        return Err("库中已有相同内容的壁纸".to_string());
    }
    lib.add_or_update(item.clone()).map_err(|e| e.to_string())?;
    Ok(item)
}

/// 批量导入：文件/文件夹混合传入，文件夹递归扫描、WE 项目目录整体识别，
/// 与库中已有及本批内部去重；逐项返回结果，成功项一次落盘。
#[tauri::command]
fn import_paths(
    state: State<'_, AppState>,
    paths: Vec<String>,
) -> Result<Vec<ImportResult>, String> {
    let paths: Vec<PathBuf> = paths.into_iter().map(PathBuf::from).collect();
    let mut lib = state.library.lock().map_err(|_| lock_poisoned())?;
    let results = importer::import_paths(&paths, lib.items());
    let accepted: Vec<WallpaperItem> = results
        .iter()
        .filter(|r| !r.skipped_duplicate)
        .filter_map(|r| r.item.clone())
        .collect();
    lib.add_or_update_many(accepted)
        .map_err(|e| e.to_string())?;
    Ok(results)
}

/// 从壁纸库移除一条（只删库记录，不删磁盘文件）；
/// 同步清理配置里的当前壁纸与播放列表引用。返回是否真的删掉了。
#[tauri::command]
fn remove_wallpaper(state: State<'_, AppState>, id: String) -> Result<bool, String> {
    let removed = {
        let mut lib = state.library.lock().map_err(|_| lock_poisoned())?;
        lib.remove(&id).map_err(|e| e.to_string())?
    };
    if removed {
        let mut config = Config::load(&state.config_path).map_err(|e| e.to_string())?;
        let mut dirty = false;
        if config.current_wallpaper_id.as_deref() == Some(id.as_str()) {
            config.current_wallpaper_id = None;
            dirty = true;
        }
        let before = config.playlist_ids.len();
        config.playlist_ids.retain(|pid| pid != &id);
        dirty |= config.playlist_ids.len() != before;
        if dirty {
            config.save(&state.config_path).map_err(|e| e.to_string())?;
        }
    }
    Ok(removed)
}

/// 检查更新：阻塞式 HTTP 放到阻塞线程池，不卡界面线程。
#[tauri::command]
async fn check_update() -> Result<UpdateInfo, String> {
    tauri::async_runtime::spawn_blocking(|| update::check_update(env!("CARGO_PKG_VERSION")))
        .await
        .map_err(|e| format!("更新检查任务失败：{e}"))?
        .map_err(|e| e.to_string())
}

/// 设置播放列表轮换：ids 按序解析为库中条目（不存在的 id 跳过），
/// 落盘配置并转发 host；ids 为空即停用轮换。返回实际生效的 id 列表。
#[tauri::command]
fn set_playlist(
    state: State<'_, AppState>,
    ids: Vec<String>,
    interval_secs: u64,
) -> Result<Vec<String>, String> {
    let items: Vec<WallpaperItem> = {
        let lib = state.library.lock().map_err(|_| lock_poisoned())?;
        ids.iter().filter_map(|id| lib.get(id).cloned()).collect()
    };
    let applied: Vec<String> = items.iter().map(|item| item.id.clone()).collect();

    let mut config = Config::load(&state.config_path).map_err(|e| e.to_string())?;
    config.playlist_ids = applied.clone();
    config.playlist_interval_secs = interval_secs;
    config.playlist_enabled = !applied.is_empty();
    config.save(&state.config_path).map_err(|e| e.to_string())?;

    send_to_host(&HostCommand::SetPlaylist {
        items,
        interval_secs,
    })?;
    Ok(applied)
}

/// 应用任务栏主题：mode 取 system/clear/blur/acrylic，opacity 夹到
/// 0.0..=1.0；落盘配置并转发 host 执行。
#[tauri::command]
fn apply_taskbar_theme(
    state: State<'_, AppState>,
    mode: String,
    opacity: f64,
) -> Result<String, String> {
    let opacity = opacity.clamp(0.0, 1.0);
    let mut config = Config::load(&state.config_path).map_err(|e| e.to_string())?;
    config.taskbar_mode = mode.clone();
    config.taskbar_opacity = opacity;
    config.save(&state.config_path).map_err(|e| e.to_string())?;
    send_to_host(&HostCommand::ApplyTaskbarTheme { mode, opacity })?;
    // 如实回报 shell 组件是否齐全，避免插件缺失时界面假成功。
    let dir = std::env::current_exe()
        .ok()
        .and_then(|exe| exe.parent().map(|d| d.to_path_buf()));
    let shell_ok = dir.as_ref().is_some_and(|d| {
        (d.join("CanvasShellHost.exe").is_file() || d.join("canvas-shell-host.exe").is_file())
            && d.join("CanvasXamlPlugin.dll").is_file()
    });
    Ok(if shell_ok {
        "原生 accent + XAML 插件已下发".to_string()
    } else {
        "仅原生 accent（同目录缺 CanvasShellHost.exe/CanvasXamlPlugin.dll，托盘/开始菜单美化不可用）"
            .to_string()
    })
}

/// 设为当前壁纸：查库 → 经命名管道发给 canvas-host。
#[tauri::command]
fn set_wallpaper(state: State<'_, AppState>, id: String) -> Result<(), String> {
    let item = {
        let lib = state.library.lock().map_err(|_| lock_poisoned())?;
        lib.get(&id)
            .cloned()
            .ok_or_else(|| "壁纸不存在".to_string())?
    };
    send_to_host(&HostCommand::SetWallpaper { item })?;
    Ok(())
}

#[tauri::command]
fn pause_host() -> Result<(), String> {
    send_to_host(&HostCommand::Pause)?;
    Ok(())
}

#[tauri::command]
fn resume_host() -> Result<(), String> {
    send_to_host(&HostCommand::Resume)?;
    Ok(())
}

#[tauri::command]
fn get_status() -> Result<HostStatus, String> {
    status_from_host()
}

#[tauri::command]
fn get_config(state: State<'_, AppState>) -> Result<Config, String> {
    Config::load(&state.config_path).map_err(|e| e.to_string())
}

#[tauri::command]
fn save_config(state: State<'_, AppState>, config: Config) -> Result<(), String> {
    config.save(&state.config_path).map_err(|e| e.to_string())?;
    // library_path 可能被改：同步内存状态，下次导入落到新库文件。
    let new_path = resolve_library_path(&config);
    let mut cur = state.library_path.lock().map_err(|_| lock_poisoned())?;
    if *cur != new_path {
        let lib = Library::load(&new_path).map_err(|e| e.to_string())?;
        *state.library.lock().map_err(|_| lock_poisoned())? = lib;
        *cur = new_path;
    }
    drop(cur);
    // 帧率/静音/播放列表/任务栏主题即时下发 host，不等重启。
    let _ = send_to_host(&HostCommand::SetFpsCap {
        fps: config.fps_cap,
    });
    let _ = send_to_host(&HostCommand::SetMuted {
        muted: config.muted,
    });
    if let Ok(lib) = state.library.lock() {
        let items: Vec<WallpaperItem> = if config.playlist_enabled {
            config
                .playlist_ids
                .iter()
                .filter_map(|id| lib.get(id).cloned())
                .collect()
        } else {
            Vec::new()
        };
        let _ = send_to_host(&HostCommand::SetPlaylist {
            items,
            interval_secs: config.playlist_interval_secs,
        });
    }
    let _ = send_to_host(&HostCommand::ApplyTaskbarTheme {
        mode: config.taskbar_mode.clone(),
        opacity: config.taskbar_opacity.clamp(0.0, 1.0),
    });
    Ok(())
}

pub fn run() {
    let config_path = Config::default_path();
    let config = Config::load(&config_path).unwrap_or_default();
    let library_path = resolve_library_path(&config);
    let library = Library::load(&library_path)
        .unwrap_or_else(|_| Library::load(Path::new("library.json")).expect("empty library"));

    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .setup(move |app| {
            app.manage(AppState {
                library: Mutex::new(library),
                config_path,
                library_path: Mutex::new(library_path),
            });
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            list_wallpapers,
            import_wallpaper,
            import_paths,
            remove_wallpaper,
            check_update,
            set_playlist,
            apply_taskbar_theme,
            set_wallpaper,
            pause_host,
            resume_host,
            get_status,
            get_config,
            save_config
        ])
        .run(tauri::generate_context!())
        .expect("error while running canvas-app");
}
