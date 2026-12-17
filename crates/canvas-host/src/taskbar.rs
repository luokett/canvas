//! 任务栏美化：原 C++ `src/shell/ShellTaskbarEffects.cpp` 的原生 Rust 移植。
//!
//! 机制：动态解析 user32!SetWindowCompositionAttribute（未公开但长期稳定，
//! 缺失时整体安静降级），给主/副任务栏及其 Win11 XAML 承载子窗口施加同一份
//! accent policy；接管前清掉 DWM 系统背景（DWMSBT_NONE）并记下原值，恢复时
//! 写回。不注入、不 Hook。无常驻线程：只在命令/托盘/Explorer 重启时施加一次。

/// 任务栏外观模式，与 C++ ShellTaskbarMode 一一对应。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum TaskbarMode {
    /// 不接管，交给 Windows 默认绘制（等价于恢复）。
    #[default]
    System,
    /// 全透明。
    Clear,
    /// 传统 DWM 模糊。
    Blur,
    /// 亚克力（带染色）。
    Acrylic,
}

impl TaskbarMode {
    /// 解析 IPC/托盘传来的模式字符串；不认识返回 None（调用方忽略该命令，
    /// 不把未知值误当成恢复而把用户现有美化冲掉）。
    pub fn parse(text: &str) -> Option<Self> {
        match text.trim().to_ascii_lowercase().as_str() {
            "system" | "none" | "off" | "default" | "restore" => Some(Self::System),
            "clear" | "transparent" | "transparency" => Some(Self::Clear),
            "blur" | "blurred" => Some(Self::Blur),
            "acrylic" => Some(Self::Acrylic),
            _ => None,
        }
    }

    pub fn as_str(self) -> &'static str {
        match self {
            Self::System => "system",
            Self::Clear => "clear",
            Self::Blur => "blur",
            Self::Acrylic => "acrylic",
        }
    }

    /// accent policy 的 state 值（ACCENT_STATE）。
    fn accent_state(self) -> u32 {
        match self {
            Self::System => 0,  // ACCENT_DISABLED
            Self::Clear => 2,   // ACCENT_ENABLE_TRANSPARENTGRADIENT
            Self::Blur => 3,    // ACCENT_ENABLE_BLURBEHIND
            Self::Acrylic => 4, // ACCENT_ENABLE_ACRYLICBLURBEHIND
        }
    }

    /// TranslucentTB 的做法：旧式透明/模糊用 flags=2，亚克力用 flags=0，
    /// Win11 对错误组合会静默忽略。
    fn accent_flags(self) -> u32 {
        match self {
            Self::Acrylic => 0,
            Self::System => 0,
            _ => 2,
        }
    }
}

/// 把 IPC 的 opacity 归一化到 0.0..=1.0。约定 0..1；大于 1 时按百分比
/// （0..100）理解，兼容界面层传 60 表示 60% 的写法。
pub fn normalize_opacity(opacity: f64) -> f64 {
    if !opacity.is_finite() {
        return 1.0;
    }
    let value = if opacity > 1.0 {
        opacity / 100.0
    } else {
        opacity
    };
    value.clamp(0.0, 1.0)
}

/// 默认染色（与 C++ ShellThemeState.tintColorAbgr 一致，深蓝灰）。
const DEFAULT_TINT_ABGR: u32 = 0x0026_354D;

/// 组装 accent policy 的 gradientColor：alpha 在高字节，低 24 位为染色。
pub fn gradient_color(mode: TaskbarMode, opacity: f64) -> u32 {
    if mode == TaskbarMode::System {
        return 0;
    }
    // 原版 tintOpacity 默认 96，染色要薄；滑杆映射 0..96 而非 0..255。
    let alpha = (normalize_opacity(opacity) * 96.0).round() as u32;
    (alpha << 24) | (DEFAULT_TINT_ABGR & 0x00FF_FFFF)
}

/// 一次施加的结果，供日志/状态汇报（对应 C++ ShellTaskbarReport）。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct TaskbarReport {
    pub primary_found: u32,
    pub secondary_found: u32,
    pub applied: u32,
    pub xaml_surfaces: u32,
    pub api_available: bool,
}

/// 任务栏主题的持有者：记住当前模式/透明度与各任务栏的原始 DWM 背景，
/// Explorer 重启（TaskbarCreated）后可按原主题重施加，退出时完整恢复。
#[derive(Default)]
pub struct TaskbarTheme {
    mode: TaskbarMode,
    opacity: f64,
    #[cfg(windows)]
    backdrop_entries: Vec<imp::BackdropEntry>,
}

impl TaskbarTheme {
    pub fn new() -> Self {
        Self {
            mode: TaskbarMode::System,
            opacity: 1.0,
            #[cfg(windows)]
            backdrop_entries: Vec::new(),
        }
    }

    pub fn mode(&self) -> TaskbarMode {
        self.mode
    }

    pub fn opacity(&self) -> f64 {
        self.opacity
    }

    /// 应用新主题（System = 恢复默认外观）。
    pub fn apply(&mut self, mode: TaskbarMode, opacity: f64) -> TaskbarReport {
        self.mode = mode;
        self.opacity = normalize_opacity(opacity);
        #[cfg(windows)]
        {
            imp::apply(self)
        }
        #[cfg(not(windows))]
        {
            TaskbarReport::default()
        }
    }

    /// 按当前主题重新施加（显示器变化/Explorer 重启后任务栏窗口已换新句柄）。
    pub fn reapply(&mut self) -> TaskbarReport {
        if self.mode == TaskbarMode::System {
            return TaskbarReport::default();
        }
        #[cfg(windows)]
        {
            imp::apply(self)
        }
        #[cfg(not(windows))]
        {
            TaskbarReport::default()
        }
    }

    /// 恢复所有被本进程改过的任务栏（退出/关闭开关统一走这里）。
    pub fn restore(&mut self) -> TaskbarReport {
        self.apply(TaskbarMode::System, 1.0)
    }
}

#[cfg(windows)]
mod imp {
    use super::{gradient_color, TaskbarMode, TaskbarReport, TaskbarTheme};
    use std::ffi::c_void;
    use windows::core::{w, PCWSTR};
    use windows::Win32::Foundation::{BOOL, HWND, LPARAM};
    use windows::Win32::Graphics::Dwm::{
        DwmGetWindowAttribute, DwmSetWindowAttribute, DWMWINDOWATTRIBUTE,
    };
    use windows::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
    use windows::Win32::UI::WindowsAndMessaging::{
        EnumWindows, FindWindowExW, FindWindowW, GetClassNameW, GetWindowTextW, IsWindow,
    };

    // WCA_ACCENT_POLICY
    const WCA_ACCENT_POLICY: i32 = 19;
    // DWMWA_SYSTEMBACKDROP_TYPE（windows 0.58 未导出该常量，按 MSDN 定义）
    const DWMWA_SYSTEMBACKDROP_TYPE: DWMWINDOWATTRIBUTE = DWMWINDOWATTRIBUTE(38);
    const DWMSBT_NONE: u32 = 1;

    #[repr(C)]
    struct AccentPolicy {
        state: u32,
        flags: u32,
        gradient_color: u32,
        animation_id: u32,
    }

    #[repr(C)]
    struct WindowCompositionAttributeData {
        attribute: i32,
        data: *mut c_void,
        size_of_data: usize,
    }

    type SetWindowCompositionAttributeFn =
        unsafe extern "system" fn(HWND, *mut WindowCompositionAttributeData) -> BOOL;

    pub struct BackdropEntry {
        window: isize,
        backdrop: u32,
        /// 是否读到过原值；没读到则恢复时不写回，避免把猜测值写进系统。
        backdrop_read: bool,
    }

    fn composition_setter() -> Option<SetWindowCompositionAttributeFn> {
        // 每次施加时解析一次即可（非热路径），不缓存函数指针跨 Explorer 重启。
        unsafe {
            let user32 = GetModuleHandleW(w!("user32.dll")).ok()?;
            let proc = GetProcAddress(user32, windows::core::s!("SetWindowCompositionAttribute"))?;
            Some(std::mem::transmute::<
                unsafe extern "system" fn() -> isize,
                SetWindowCompositionAttributeFn,
            >(proc))
        }
    }

    fn class_name(window: HWND) -> String {
        let mut buffer = [0u16; 256];
        let length = unsafe { GetClassNameW(window, &mut buffer) };
        if length <= 0 {
            String::new()
        } else {
            String::from_utf16_lossy(&buffer[..length as usize])
        }
    }

    fn window_title(window: HWND) -> String {
        let mut buffer = [0u16; 128];
        let length = unsafe { GetWindowTextW(window, &mut buffer) };
        if length <= 0 {
            String::new()
        } else {
            String::from_utf16_lossy(&buffer[..length as usize])
        }
    }

    unsafe extern "system" fn collect_secondary(window: HWND, parameter: LPARAM) -> BOOL {
        let targets = &mut *(parameter.0 as *mut Vec<HWND>);
        if class_name(window) == "Shell_SecondaryTrayWnd" {
            targets.push(window);
        }
        true.into()
    }

    /// 主任务栏 + 每台副屏的副任务栏（各自独立的顶层窗口）。
    fn taskbar_windows() -> Vec<HWND> {
        let mut targets = Vec::new();
        if let Ok(primary) = unsafe { FindWindowW(w!("Shell_TrayWnd"), None) } {
            targets.push(primary);
        }
        unsafe {
            let _ = EnumWindows(
                Some(collect_secondary),
                LPARAM((&mut targets as *mut Vec<HWND>) as isize),
            );
        }
        targets
    }

    // Win11 任务栏的可见背景由 XAML 绘制，accent 必须同时打在任务栏本体和
    // 承载 XAML 的子窗口上，否则外观完全不变（C++ 在 build 26200 实测的
    // 子窗口结构，TranslucentTB 用同一组目标）。
    const XAML_BRIDGE_CLASS: &str = "Windows.UI.Composition.DesktopWindowContentBridge";
    const XAML_ISLAND_CLASS: &str = "Windows.UI.Core.CoreWindow";
    const XAML_HOST_TITLE: &str = "DesktopWindowXamlSource";

    fn collect_xaml_surfaces(parent: HWND, found: &mut Vec<HWND>) {
        let mut current: Option<HWND> = None;
        loop {
            let next =
                unsafe { FindWindowExW(parent, current.unwrap_or_default(), PCWSTR::null(), None) };
            let Ok(child) = next else { break };
            if child.0.is_null() {
                break;
            }
            let class = class_name(child);
            if class == XAML_BRIDGE_CLASS
                || (class == XAML_ISLAND_CLASS && window_title(child) == XAML_HOST_TITLE)
            {
                found.push(child);
            }
            collect_xaml_surfaces(child, found);
            current = Some(child);
        }
    }

    fn accent_windows(taskbar: HWND) -> (Vec<HWND>, u32) {
        let mut surfaces = Vec::new();
        collect_xaml_surfaces(taskbar, &mut surfaces);
        let count = surfaces.len() as u32;
        let mut windows = vec![taskbar];
        windows.extend(surfaces);
        (windows, count)
    }

    fn apply_accent(
        setter: SetWindowCompositionAttributeFn,
        window: HWND,
        mode: TaskbarMode,
        opacity: f64,
    ) -> bool {
        let mut policy = AccentPolicy {
            state: mode.accent_state(),
            flags: mode.accent_flags(),
            gradient_color: gradient_color(mode, opacity),
            animation_id: 0,
        };
        let mut data = WindowCompositionAttributeData {
            attribute: WCA_ACCENT_POLICY,
            data: (&mut policy as *mut AccentPolicy).cast(),
            size_of_data: std::mem::size_of::<AccentPolicy>(),
        };
        unsafe { setter(window, &mut data).as_bool() }
    }

    fn set_backdrop(window: HWND, backdrop: u32) {
        unsafe {
            let _ = DwmSetWindowAttribute(
                window,
                DWMWA_SYSTEMBACKDROP_TYPE,
                (&backdrop as *const u32).cast(),
                std::mem::size_of::<u32>() as u32,
            );
        }
    }

    fn remember_backdrop(theme: &mut TaskbarTheme, window: HWND) {
        let raw = window.0 as isize;
        if theme.backdrop_entries.iter().any(|e| e.window == raw) {
            return;
        }
        let mut backdrop = 0u32;
        let read = unsafe {
            DwmGetWindowAttribute(
                window,
                DWMWA_SYSTEMBACKDROP_TYPE,
                (&mut backdrop as *mut u32).cast(),
                std::mem::size_of::<u32>() as u32,
            )
            .is_ok()
        };
        theme.backdrop_entries.push(BackdropEntry {
            window: raw,
            backdrop,
            backdrop_read: read,
        });
    }

    pub fn apply(theme: &mut TaskbarTheme) -> TaskbarReport {
        let mut report = TaskbarReport::default();
        let targets = taskbar_windows();
        for window in &targets {
            if class_name(*window) == "Shell_TrayWnd" {
                report.primary_found += 1;
            } else {
                report.secondary_found += 1;
            }
        }

        let Some(setter) = composition_setter() else {
            // API 缺失时整体降级，不影响壁纸播放（与 C++ 一致）。
            return report;
        };
        report.api_available = true;

        if theme.mode == TaskbarMode::System {
            // 恢复：当前任务栏 + 本进程改过的旧句柄（Explorer 重启后可能已失效，
            // IsWindow 过滤），DWM 背景按原值写回，accent 置 DISABLED。
            let mut restore_targets = targets;
            for entry in theme.backdrop_entries.drain(..) {
                let window = HWND(entry.window as *mut c_void);
                if unsafe { IsWindow(window).as_bool() } {
                    if entry.backdrop_read {
                        set_backdrop(window, entry.backdrop);
                    }
                    if !restore_targets.contains(&window) {
                        restore_targets.push(window);
                    }
                }
            }
            for taskbar in restore_targets {
                let (windows, surfaces) = accent_windows(taskbar);
                report.xaml_surfaces += surfaces;
                for window in windows {
                    if apply_accent(setter, window, TaskbarMode::System, 1.0) {
                        report.applied += 1;
                    }
                }
            }
            return report;
        }

        for taskbar in targets {
            // 首次接管前记下原始系统背景；Win11 自带 Mica/Acrylic 背景不清掉
            // 会盖住 accent policy。
            remember_backdrop(theme, taskbar);
            set_backdrop(taskbar, DWMSBT_NONE);
            let (windows, surfaces) = accent_windows(taskbar);
            report.xaml_surfaces += surfaces;
            for window in windows {
                if apply_accent(setter, window, theme.mode, theme.opacity) {
                    report.applied += 1;
                }
            }
        }
        report
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_modes_and_aliases() {
        assert_eq!(TaskbarMode::parse("acrylic"), Some(TaskbarMode::Acrylic));
        assert_eq!(TaskbarMode::parse(" Blur "), Some(TaskbarMode::Blur));
        assert_eq!(TaskbarMode::parse("transparent"), Some(TaskbarMode::Clear));
        assert_eq!(TaskbarMode::parse("system"), Some(TaskbarMode::System));
        assert_eq!(TaskbarMode::parse("rainbow"), None);
        assert_eq!(TaskbarMode::parse(""), None);
    }

    #[test]
    fn opacity_normalization() {
        assert_eq!(normalize_opacity(0.5), 0.5);
        assert_eq!(normalize_opacity(60.0), 0.6);
        assert_eq!(normalize_opacity(-1.0), 0.0);
        assert_eq!(normalize_opacity(200.0), 1.0);
        assert_eq!(normalize_opacity(f64::NAN), 1.0);
    }

    #[test]
    fn gradient_color_alpha_and_tint() {
        assert_eq!(gradient_color(TaskbarMode::System, 0.5), 0);
        let color = gradient_color(TaskbarMode::Acrylic, 0.5);
        assert_eq!(color >> 24, 48); // round(0.5*96)，原版量级
        assert_eq!(color & 0x00FF_FFFF, 0x0026_354D);
        assert_eq!(gradient_color(TaskbarMode::Clear, 0.0) >> 24, 0);
    }
}
