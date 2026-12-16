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

use canvas_core::ipc::{HostCommand, HostEvent, HostStatus};
#[cfg(windows)]
use canvas_core::ipc::encode_line;
use canvas_core::{importer, Config, Library, WallpaperItem};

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
fn list_wallpapers(state: State<'_, AppState>)
