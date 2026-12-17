//! Shell 美化运行时触发：拉起同目录的 CanvasShellHost.exe，把
//! CanvasXamlPlugin.dll 注入 explorer（任务栏+托盘）与
//! StartMenuExperienceHost（开始菜单），并按 shell-runtime 协议推主题状态。
//!
//! 照 `shell-runtime/client-reference/CanvasShellHostClient.cpp`（原 Qt
//! 客户端）的打法重写，协议见 shell-runtime/README.md：
//!   CanvasShellHost.exe --target explorer.exe --allow-any-path --inject --dll <插件>
//!   CanvasShellHost.exe --target explorer.exe --allow-any-path --state "enabled=1;mode=2;opacity=..;tint=..;overflow=2"
//!   ... --status / --restore
//!
//! 要点（都来自原客户端实测注释）：
//! - 插件 DLL 按"大小+mtime"指纹复制到 %LOCALAPPDATA%\Canvas\staged 再注入，
//!   避免被 explorer 占用时覆盖失败；
//! - 注入后管道未就绪，状态立即推一次再延迟补推两次
//!   （explorer 1.2s/2.4s，开始菜单 0.6s/1.2s）；
//! - 看护线程仅在主题启用期间运行：轮询目标 PID + 宿主 --status 探测插件
//!   存活，Explorer 重启（PID 变化）等 8 秒 XAML 稳定后重新注入；
//! - 切回系统默认且本会话注入过时，按原版做法恢复后重启 explorer 清
//!   XAML 残留（进程内猜还原会留黑块），并兜底手动拉起 explorer。
//!
//! 全部工作在独立线程里完成，主循环只发消息，注入/探测不阻塞壁纸播放。
//! 运行时组件缺失时 available() 为 false，调用方回退到 taskbar.rs 的
//! 原生 accent 实现，主题命令不至于完全无效。

use crate::taskbar::{normalize_opacity, TaskbarMode};
use std::path::{Path, PathBuf};

/// 宿主 exe 的候选名（发布 zip 里两个名字都有，见 shell-runtime/README）。
const HOST_NAMES: [&str; 3] = [
    "CanvasShellHost.exe",
    "canvas-shell-host.exe",
    "canvas_shell_host.exe",
];
const PLUGIN_NAME: &str = "CanvasXamlPlugin.dll";

/// 注入目标：任务栏/托盘在 explorer，开始菜单是独立进程。
pub const TARGETS: [&str; 2] = ["explorer.exe", "StartMenuExperienceHost.exe"];

impl TaskbarMode {
    /// shell-runtime 协议的 mode 编号（ShellTaskbarMode）。
    pub fn shell_code(self) -> u32 {
        match self {
            TaskbarMode::System => 0,
            TaskbarMode::Clear => 1,
            TaskbarMode::Blur => 2,
            TaskbarMode::Acrylic => 3,
        }
    }
}

/// 组装 --state 参数。tint 必须中性（深 #202020 / 浅 #F3F3F3），
/// 用强调色会整条任务栏被染色（原版翻过车）。opacity 为 tint 不透明度
/// 0..255，由界面滑杆 0..1 映射；全透明模式按原版固定 0（真透明）。
/// overflow=2 让托盘溢出面板跟随玻璃样式（原版是独立开关，Rust 界面
/// 暂无该开关，启用美化时一并打开，关闭时随 restore 回到系统默认）。
pub fn state_text(mode: TaskbarMode, opacity: f64, light_theme: bool) -> String {
    let tint: u32 = if light_theme {
        0x00F3_F3F3
    } else {
        0x0020_2020
    };
    // 原版固定值 Blur=24/Acrylic=45（染色要薄）；滑杆 0..1 映射到
    // 0..96 量级，默认 1.0 也不再是实心条。
    let opacity_byte = if mode == TaskbarMode::Clear {
        0
    } else {
        (normalize_opacity(opacity) * 96.0).round() as u32
    };
    format!(
        "enabled=1;mode={};opacity={};tint={};overflow=2",
        mode.shell_code(),
        opacity_byte,
        tint
    )
}

/// 在程序目录及其 shell/ 子目录里找宿主与插件（与原客户端一致）。
pub fn locate_runtime(exe_dir: &Path) -> Option<(PathBuf, PathBuf)> {
    let dirs = [exe_dir.to_path_buf(), exe_dir.join("shell")];
    let host = dirs.iter().find_map(|dir| {
        HOST_NAMES
            .iter()
            .map(|name| dir.join(name))
            .find(|candidate| candidate.is_file())
    })?;
    let plugin = dirs
        .iter()
        .map(|dir| dir.join(PLUGIN_NAME))
        .find(|candidate| candidate.is_file())?;
    Some((host, plugin))
}

/// 插件指纹副本：%LOCALAPPDATA%\Canvas\staged\CanvasXamlPlugin_<大小>_<mtime>.dll。
/// 复制失败时回退原路径（与原客户端一致）。
#[cfg(windows)]
fn stage_plugin_copy(plugin: &Path) -> PathBuf {
    let Ok(metadata) = std::fs::metadata(plugin) else {
        return plugin.to_path_buf();
    };
    let mtime = metadata
        .modified()
        .ok()
        .and_then(|t| t.duration_since(std::time::SystemTime::UNIX_EPOCH).ok())
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let base = plugin
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_else(|| "CanvasXamlPlugin".to_string());
    let staged_dir = std::env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(std::env::temp_dir)
        .join("Canvas")
        .join("staged");
    if std::fs::create_dir_all(&staged_dir).is_err() {
        return plugin.to_path_buf();
    }
    let staged = staged_dir.join(format!("{base}_{}_{mtime}.dll", metadata.len()));
    if !staged.is_file() && std::fs::copy(plugin, &staged).is_err() {
        return plugin.to_path_buf();
    }
    // 清掉过期指纹副本；仍被占用的删不掉，忽略。
    if let Ok(entries) = std::fs::read_dir(&staged_dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if name.starts_with(&format!("{base}_"))
                && name.ends_with(".dll")
                && entry.path() != staged
            {
                let _ = std::fs::remove_file(entry.path());
            }
        }
    }
    staged
}

/// Shell 运行时客户端句柄。apply/restore 只发消息，不阻塞调用方。
pub struct ShellHostClient {
    #[cfg(windows)]
    control: Option<std::sync::mpsc::Sender<imp::Control>>,
    available: bool,
}

impl ShellHostClient {
    pub fn new() -> Self {
        #[cfg(windows)]
        {
            match imp::spawn() {
                Some(control) => Self {
                    control: Some(control),
                    available: true,
                },
                None => Self {
                    control: None,
                    available: false,
                },
            }
        }
        #[cfg(not(windows))]
        {
            Self { available: false }
        }
    }

    /// 同目录宿主 exe 与插件 DLL 是否齐全。
    pub fn available(&self) -> bool {
        self.available
    }

    /// 应用主题：System = 恢复默认（注入过则重启 explorer 清残留）。
    pub fn apply(&self, mode: TaskbarMode, opacity: f64) {
        #[cfg(windows)]
        if let Some(control) = &self.control {
            let _ = control.send(imp::Control::Apply { mode, opacity });
        }
        #[cfg(not(windows))]
        let _ = (mode, opacity);
    }

    /// Explorer 重启（TaskbarCreated）后按当前主题重新注入+推状态。
    pub fn reapply(&self) {
        #[cfg(windows)]
        if let Some(control) = &self.control {
            let _ = control.send(imp::Control::Reapply);
        }
    }

    /// 宿主退出收尾：推恢复命令，不杀 explorer（与原版 prepareExit 的
    /// 差异：canvas-host 退出不重建 explorer，避免关壁纸时任务栏闪断；
    /// 插件收到 restore 后自行还原，残留风险如实保留）。
    pub fn restore_on_exit(&self) {
        #[cfg(windows)]
        if let Some(control) = &self.control {
            let _ = control.send(imp::Control::RestoreOnExit);
        }
    }
}

impl Default for ShellHostClient {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(windows)]
mod imp {
    use super::{locate_runtime, stage_plugin_copy, state_text, TARGETS};
    use crate::taskbar::TaskbarMode;
    use std::path::PathBuf;
    use std::process::{Child, Command, Stdio};
    use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender};
    use std::time::{Duration, Instant};

    pub enum Control {
        Apply { mode: TaskbarMode, opacity: f64 },
        Reapply,
        RestoreOnExit,
    }

    /// 看护轮询间隔（仅主题启用期间）。原版 3 秒；这里 5 秒，
    /// 且 --status 探测节流到 15 秒一次，压低常驻开销。
    const WATCH_INTERVAL: Duration = Duration::from_secs(5);
    const PROBE_INTERVAL: Duration = Duration::from_secs(15);
    /// Explorer 刚重启时 XAML 未就绪，过早注入拿死连接（原版 8 秒）。
    const EXPLORER_RESTART_DELAY: Duration = Duration::from_secs(8);

    struct Runtime {
        host: PathBuf,
        plugin: PathBuf, // 指纹副本路径
    }

    #[derive(Clone, Copy, PartialEq)]
    struct Theme {
        mode: TaskbarMode,
        opacity: f64,
    }

    pub fn spawn() -> Option<Sender<Control>> {
        let exe_dir = std::env::current_exe().ok()?.parent()?.to_path_buf();
        let (host, plugin) = locate_runtime(&exe_dir)?;
        let runtime = Runtime {
            host,
            plugin: stage_plugin_copy(&plugin),
        };
        let (tx, rx) = std::sync::mpsc::channel::<Control>();
        std::thread::spawn(move || worker(runtime, rx));
        Some(tx)
    }

    fn worker(runtime: Runtime, rx: Receiver<Control>) {
        let mut theme: Option<Theme> = None;
        // 本会话是否注入过（决定切回 System 时要不要重启 explorer 清残留）。
        let mut injected = false;
        let mut applied_pid = [0u32; TARGETS.len()];
        let mut last_probe = Instant::now() - PROBE_INTERVAL;

        loop {
            // 主题未启用时纯阻塞等待，零开销；启用后 5 秒一轮看护。
            let message = if theme.is_some() {
                match rx.recv_timeout(WATCH_INTERVAL) {
                    Ok(message) => Some(message),
                    Err(RecvTimeoutError::Timeout) => None,
                    Err(RecvTimeoutError::Disconnected) => return,
                }
            } else {
                match rx.recv() {
                    Ok(message) => Some(message),
                    Err(_) => return,
                }
            };

            match message {
                Some(Control::Apply { mode, opacity }) => {
                    if mode == TaskbarMode::System {
                        let was_injected = injected;
                        theme = None;
                        injected = false;
                        applied_pid = [0; TARGETS.len()];
                        restore_all(&runtime);
                        if was_injected {
                            restart_explorer();
                        }
                    } else {
                        theme = Some(Theme { mode, opacity });
                        // 切模式一律重新注入：LoadLibrary 对已加载 DLL 只加
                        // 引用计数，幂等；只推状态则插件不在时完全没反应。
                        for (index, target) in TARGETS.iter().enumerate() {
                            inject_and_push(&runtime, target, Theme { mode, opacity }, index);
                            applied_pid[index] = process_id_for(target);
                        }
                        injected = true;
                        last_probe = Instant::now();
                    }
                }
                Some(Control::Reapply) => {
                    if let Some(current) = theme {
                        // TaskbarCreated 到达时 explorer 已重建；等 XAML
                        // 稳定再注入（与看护路径同一延迟）。
                        std::thread::sleep(EXPLORER_RESTART_DELAY);
                        for (index, target) in TARGETS.iter().enumerate() {
                            inject_and_push(&runtime, target, current, index);
                            applied_pid[index] = process_id_for(target);
                        }
                        injected = true;
                    }
                }
                Some(Control::RestoreOnExit) => {
                    if theme.is_some() || injected {
                        restore_all(&runtime);
                    }
                    theme = None;
                    injected = false;
                }
                None => {
                    // 看护 tick：目标 PID 变化（重启）或插件探测失败则补注入。
                    if theme.is_none() {
                        continue;
                    }
                    let probe_due = last_probe.elapsed() >= PROBE_INTERVAL;
                    if probe_due {
                        last_probe = Instant::now();
                    }
                    for (index, target) in TARGETS.iter().enumerate() {
                        let pid = process_id_for(target);
                        if pid == 0 {
                            continue; // 目标没运行，等它出现后下一轮补
                        }
                        let restarted = pid != applied_pid[index];
                        if !restarted && !probe_due {
                            continue;
                        }
                        if !restarted && plugin_alive(&runtime, target) {
                            continue;
                        }
                        if restarted && index == 0 {
                            std::thread::sleep(EXPLORER_RESTART_DELAY);
                        }
                        // 睡眠期间用户可能已切回 System；醒来复查主题未变
                        // 才注入，避免把已关闭的美化又装回去。控制消息在
                        // 队列里，下轮循环会处理，这里只看本地 theme 快照
                        // 不够——用 try_recv 排空队列更新状态。
                        if drain_controls(&runtime, &rx, &mut theme, &mut injected) {
                            break;
                        }
                        let Some(current) = theme else { break };
                        inject_and_push(&runtime, target, current, index);
                        applied_pid[index] = process_id_for(target);
                        injected = true;
                    }
                }
            }
        }
    }

    /// 排空看护睡眠期间积压的控制消息；返回 true 表示主题已关闭，
    /// 调用方应放弃本轮补注入。Apply 非 System 的新主题由主循环下轮处理，
    /// 这里只同步 theme 快照防止用旧主题注入。
    fn drain_controls(
        runtime: &Runtime,
        rx: &Receiver<Control>,
        theme: &mut Option<Theme>,
        injected: &mut bool,
    ) -> bool {
        let mut closed = false;
        while let Ok(message) = rx.try_recv() {
            match message {
                Control::Apply { mode, opacity } => {
                    if mode == TaskbarMode::System {
                        // 与主分支一致地完成恢复，不能只改状态就吞掉命令。
                        let was_injected = *injected;
                        *theme = None;
                        *injected = false;
                        closed = true;
                        restore_all(runtime);
                        if was_injected {
                            restart_explorer();
                        }
                    } else {
                        *theme = Some(Theme { mode, opacity });
                        closed = false;
                    }
                }
                Control::RestoreOnExit => {
                    if theme.is_some() || *injected {
                        restore_all(runtime);
                    }
                    *theme = None;
                    *injected = false;
                    closed = true;
                }
                Control::Reapply => {}
            }
        }
        closed
    }

    fn run_host_detached(runtime: &Runtime, args: &[&str]) {
        // 宿主是短命 CLI：注入/发命令后退出，不等它。
        let _ = Command::new(&runtime.host)
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn();
    }

    fn push_state(runtime: &Runtime, target: &str, theme: Theme) {
        let text = state_text(theme.mode, theme.opacity, light_theme());
        run_host_detached(
            runtime,
            &["--target", target, "--allow-any-path", "--state", &text],
        );
    }

    fn inject_and_push(runtime: &Runtime, target: &str, theme: Theme, index: usize) {
        if process_id_for(target) == 0 {
            return; // 目标没运行，看护会在它启动后补注入
        }
        let plugin = runtime.plugin.to_string_lossy().into_owned();
        run_host_detached(
            runtime,
            &[
                "--target",
                target,
                "--allow-any-path",
                "--inject",
                "--dll",
                &plugin,
            ],
        );
        // 管道未就绪时状态会丢：立即推 + 延迟补推两次（原版时序）。
        push_state(runtime, target, theme);
        let delay = if index == 0 {
            Duration::from_millis(1200)
        } else {
            Duration::from_millis(600)
        };
        std::thread::sleep(delay);
        push_state(runtime, target, theme);
        std::thread::sleep(delay);
        push_state(runtime, target, theme);
    }

    fn restore_all(runtime: &Runtime) {
        for target in TARGETS {
            run_host_detached(
                runtime,
                &["--target", target, "--allow-any-path", "--restore"],
            );
        }
    }

    /// 插件存活探测：宿主 --status 连管道，退出码 0 为活。同步等待但
    /// 只在看护线程里跑且有超时上限，不冻结主循环。
    fn plugin_alive(runtime: &Runtime, target: &str) -> bool {
        let child = Command::new(&runtime.host)
            .args(["--target", target, "--allow-any-path", "--status"])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn();
        let Ok(mut child) = child else {
            return false;
        };
        wait_with_timeout(&mut child, Duration::from_millis(1000))
            .map(|status| status.success())
            .unwrap_or(false)
    }

    fn wait_with_timeout(child: &mut Child, timeout: Duration) -> Option<std::process::ExitStatus> {
        let deadline = Instant::now() + timeout;
        loop {
            match child.try_wait() {
                Ok(Some(status)) => return Some(status),
                Ok(None) => {
                    if Instant::now() >= deadline {
                        let _ = child.kill();
                        let _ = child.wait();
                        return None;
                    }
                    std::thread::sleep(Duration::from_millis(20));
                }
                Err(_) => return None,
            }
        }
    }

    /// 重启 explorer 清 XAML 残留；2.5 秒后没自己起来就手动拉一个，
    /// 否则用户没任务栏（原版兜底）。
    fn restart_explorer() {
        let _ = Command::new("taskkill")
            .args(["/f", "/im", "explorer.exe"])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn();
        std::thread::spawn(|| {
            std::thread::sleep(Duration::from_millis(2500));
            if process_id_for("explorer.exe") == 0 {
                let _ = Command::new("explorer.exe").spawn();
            }
        });
    }

    fn light_theme() -> bool {
        use windows::core::w;
        use windows::Win32::System::Registry::{
            RegCloseKey, RegOpenKeyExW, RegQueryValueExW, HKEY, HKEY_CURRENT_USER, KEY_READ,
            REG_VALUE_TYPE,
        };
        unsafe {
            let mut key = HKEY::default();
            if RegOpenKeyExW(
                HKEY_CURRENT_USER,
                w!("Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
                0,
                KEY_READ,
                &mut key,
            )
            .is_err()
            {
                return false;
            }
            let mut kind = REG_VALUE_TYPE::default();
            let mut value = 0u32;
            let mut size = std::mem::size_of::<u32>() as u32;
            let status = RegQueryValueExW(
                key,
                w!("AppsUseLightTheme"),
                None,
                Some(&mut kind),
                Some((&mut value as *mut u32).cast()),
                Some(&mut size),
            );
            let _ = RegCloseKey(key);
            status.is_ok() && value != 0
        }
    }

    fn process_id_for(exe_name: &str) -> u32 {
        use windows::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
        use windows::Win32::System::Diagnostics::ToolHelp::{
            CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W,
            TH32CS_SNAPPROCESS,
        };
        unsafe {
            let Ok(snapshot) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else {
                return 0;
            };
            if snapshot == INVALID_HANDLE_VALUE {
                return 0;
            }
            let mut entry = PROCESSENTRY32W {
                dwSize: std::mem::size_of::<PROCESSENTRY32W>() as u32,
                ..Default::default()
            };
            let mut pid = 0;
            if Process32FirstW(snapshot, &mut entry).is_ok() {
                loop {
                    let name = String::from_utf16_lossy(
                        &entry.szExeFile[..entry
                            .szExeFile
                            .iter()
                            .position(|c| *c == 0)
                            .unwrap_or(entry.szExeFile.len())],
                    );
                    if name.eq_ignore_ascii_case(exe_name) {
                        pid = entry.th32ProcessID;
                        break;
                    }
                    if Process32NextW(snapshot, &mut entry).is_err() {
                        break;
                    }
                }
            }
            let _ = CloseHandle(snapshot);
            pid
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn state_text_matches_shell_protocol() {
        // README 示例形态：enabled=1;mode=2;opacity=24;tint=2105376;overflow=2
        assert_eq!(
            state_text(TaskbarMode::Blur, 0.25, false),
            "enabled=1;mode=2;opacity=24;tint=2105376;overflow=2"
        );
        assert_eq!(
            state_text(TaskbarMode::Acrylic, 0.4, true),
            "enabled=1;mode=3;opacity=38;tint=15987699;overflow=2"
        );
        // 全透明固定 opacity=0（真透明，不染色）。
        assert_eq!(
            state_text(TaskbarMode::Clear, 0.9, false),
            "enabled=1;mode=1;opacity=0;tint=2105376;overflow=2"
        );
    }

    #[test]
    fn locate_runtime_finds_same_dir_and_shell_subdir() {
        let root = std::env::temp_dir().join(format!("canvas-shell-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("shell")).unwrap();
        assert!(locate_runtime(&root).is_none());
        std::fs::write(root.join("canvas-shell-host.exe"), b"x").unwrap();
        assert!(locate_runtime(&root).is_none()); // 缺插件仍不可用
        std::fs::write(root.join("shell").join("CanvasXamlPlugin.dll"), b"x").unwrap();
        let (host, plugin) = locate_runtime(&root).unwrap();
        assert!(host.ends_with("canvas-shell-host.exe"));
        assert!(plugin.ends_with("CanvasXamlPlugin.dll"));
        let _ = std::fs::remove_dir_all(&root);
    }
}
