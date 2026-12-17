//! 桌面挂载：找 WorkerW、在其下建壁纸窗口（每屏一个或跨屏一个）。
//!
//! 多显示器：枚举全部显示器矩形，PerMonitor 模式每屏一个挂载窗口
//! （各自独立渲染同一壁纸，主屏出声），Span 模式一个窗口铺满虚拟桌面
//! （只解码/渲染一份，开销最低）。显示器插拔/分辨率变化由 monitor 的
//! WM_DISPLAYCHANGE 事件触发 sync_geometry 重挂，不轮询。

/// 虚拟桌面坐标系下的矩形（left/top 可为负，副屏在主屏左侧时）。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Rect {
    pub left: i32,
    pub top: i32,
    pub right: i32,
    pub bottom: i32,
}

impl Rect {
    pub fn width(&self) -> i32 {
        (self.right - self.left).max(0)
    }
    pub fn height(&self) -> i32 {
        (self.bottom - self.top).max(0)
    }
    pub fn union(self, other: Rect) -> Rect {
        Rect {
            left: self.left.min(other.left),
            top: self.top.min(other.top),
            right: self.right.max(other.right),
            bottom: self.bottom.max(other.bottom),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MonitorInfo {
    pub rect: Rect,
    pub primary: bool,
}

/// 多屏挂载模式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum DisplayMode {
    /// 每台显示器一个挂载窗口（默认）。
    #[default]
    PerMonitor,
    /// 一个窗口跨全部显示器（单份解码，开销最低）。
    Span,
}

impl DisplayMode {
    pub fn from_env() -> Self {
        match std::env::var("CANVAS_DISPLAY_MODE")
            .unwrap_or_default()
            .to_ascii_lowercase()
            .as_str()
        {
            "span" | "spanned" | "across" => Self::Span,
            _ => Self::PerMonitor,
        }
    }

    pub fn toggled(self) -> Self {
        match self {
            Self::PerMonitor => Self::Span,
            Self::Span => Self::PerMonitor,
        }
    }
}

/// 一个挂载窗口及其覆盖的屏幕区域。
#[derive(Debug, Clone, Copy)]
pub struct Surface {
    pub window: isize,
    pub rect: Rect,
    pub primary: bool,
}

/// 按模式把显示器清单折算成要建的表面矩形（纯逻辑，可测）。
pub fn surface_rects(monitors: &[MonitorInfo], mode: DisplayMode) -> Vec<(Rect, bool)> {
    if monitors.is_empty() {
        return Vec::new();
    }
    match mode {
        DisplayMode::PerMonitor => monitors.iter().map(|m| (m.rect, m.primary)).collect(),
        DisplayMode::Span => {
            let union = monitors
                .iter()
                .skip(1)
                .fold(monitors[0].rect, |acc, m| acc.union(m.rect));
            vec![(union, true)]
        }
    }
}

pub struct DesktopHost {
    worker: Option<isize>,
    surfaces: Vec<Surface>,
    monitors: Vec<MonitorInfo>,
    mode: DisplayMode,
    #[cfg(windows)]
    saved_wallpaper: Option<String>,
    #[cfg(windows)]
    saved_style: Option<String>,
    #[cfg(windows)]
    saved_tile: Option<String>,
}

impl Default for DesktopHost {
    fn default() -> Self {
        Self {
            worker: None,
            surfaces: Vec::new(),
            monitors: Vec::new(),
            mode: DisplayMode::from_env(),
            #[cfg(windows)]
            saved_wallpaper: None,
            #[cfg(windows)]
            saved_style: None,
            #[cfg(windows)]
            saved_tile: None,
        }
    }
}

impl DesktopHost {
    pub fn mode(&self) -> DisplayMode {
        self.mode
    }

    pub fn surfaces(&self) -> &[Surface] {
        &self.surfaces
    }

    pub fn monitors(&self) -> &[MonitorInfo] {
        &self.monitors
    }

    pub fn worker_handle(&self) -> Option<isize> {
        self.worker
    }

    /// 主表面窗口（兼容旧单窗口路径/状态汇报）。
    pub fn window_handle(&self) -> Option<isize> {
        self.surfaces
            .iter()
            .find(|s| s.primary)
            .or_else(|| self.surfaces.first())
            .map(|s| s.window)
    }
}

/// 返回 cover 与 target 交集占 target 的比例；矩形为 left/top/right/bottom。
pub fn coverage_ratio(cover: (i32, i32, i32, i32), target: (i32, i32, i32, i32)) -> f64 {
    let left = cover.0.max(target.0);
    let top = cover.1.max(target.1);
    let right = cover.2.min(target.2);
    let bottom = cover.3.min(target.3);
    let intersection = (right - left).max(0) as f64 * (bottom - top).max(0) as f64;
    let area = (target.2 - target.0).max(0) as f64 * (target.3 - target.1).max(0) as f64;
    if area <= 0.0 {
        0.0
    } else {
        (intersection / area).clamp(0.0, 1.0)
    }
}

#[cfg(windows)]
mod imp {
    use super::{coverage_ratio, surface_rects, DesktopHost, DisplayMode, MonitorInfo, Rect};
    use std::ffi::c_void;
    use std::io;
    use windows::core::{w, PCWSTR};
    use windows::Win32::Foundation::{BOOL, HWND, LPARAM, LRESULT, RECT, WPARAM};
    use windows::Win32::Graphics::Dwm::{DwmGetWindowAttribute, DWMWA_CLOAKED};
    use windows::Win32::Graphics::Gdi::{
        EnumDisplayMonitors, GetMonitorInfoW, HBRUSH, HDC, HMONITOR, MONITORINFOEXW,
    };
    use windows::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows::Win32::System::Registry::{
        RegCloseKey, RegOpenKeyExW, RegQueryValueExW, RegSetValueExW, HKEY, HKEY_CURRENT_USER,
        KEY_READ, KEY_WRITE, REG_SZ, REG_VALUE_TYPE,
    };
    use windows::Win32::UI::WindowsAndMessaging::*;

    const MONITORINFOF_PRIMARY: u32 = 1;

    fn io_error(message: &str) -> io::Error {
        io::Error::new(io::ErrorKind::Other, message.to_string())
    }

    fn hwnd(value: isize) -> HWND {
        HWND(value as *mut c_void)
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

    fn window_rect(window: HWND) -> Option<Rect> {
        let mut rect = RECT::default();
        unsafe { GetWindowRect(window, &mut rect) }.ok()?;
        Some(Rect {
            left: rect.left,
            top: rect.top,
            right: rect.right,
            bottom: rect.bottom,
        })
    }

    struct WorkerSearch {
        best: Option<HWND>,
        best_area: i64,
    }

    unsafe extern "system" fn enum_worker(window: HWND, parameter: LPARAM) -> BOOL {
        let search = &mut *(parameter.0 as *mut WorkerSearch);
        if class_name(window) != "WorkerW" || !IsWindowVisible(window).as_bool() {
            return true.into();
        }
        let Some(rect) = window_rect(window) else {
            return true.into();
        };
        if rect.width() < 320 || rect.height() < 200 {
            return true.into();
        }
        let area = rect.width() as i64 * rect.height() as i64;
        // 多显示器及系统重启后可能有多个 WorkerW，取面积最大的桌面层。
        if area > search.best_area {
            search.best_area = area;
            search.best = Some(window);
        }
        true.into()
    }

    fn find_wallpaper_host() -> io::Result<HWND> {
        unsafe {
            let progman =
                FindWindowW(w!("Progman"), None).map_err(|_| io_error("找不到 Progman"))?;
            let mut result = 0usize;
            // 未公开但长期由 Explorer 使用的消息，用于分离壁纸 WorkerW。
            let _ = SendMessageTimeoutW(
                progman,
                0x052c,
                WPARAM(0x0d),
                LPARAM(1),
                SMTO_NORMAL,
                1000,
                Some(&mut result),
            );

            let mut search = WorkerSearch {
                best: None,
                best_area: 0,
            };
            let _ = EnumWindows(
                Some(enum_worker),
                LPARAM((&mut search as *mut WorkerSearch) as isize),
            );
            if let Some(worker) = search.best {
                return Ok(worker);
            }
            if let Ok(worker) = FindWindowExW(progman, None, w!("WorkerW"), None) {
                return Ok(worker);
            }
            // DefView 回退只能置于图标列表之后或底部，绝不能覆盖图标。
            if let Ok(def_view) = FindWindowExW(progman, None, w!("SHELLDLL_DefView"), None) {
                return Ok(def_view);
            }
            Ok(progman)
        }
    }

    unsafe extern "system" fn enum_monitor(
        monitor: HMONITOR,
        _dc: HDC,
        _rect: *mut RECT,
        parameter: LPARAM,
    ) -> BOOL {
        let monitors = &mut *(parameter.0 as *mut Vec<MonitorInfo>);
        let mut info = MONITORINFOEXW::default();
        info.monitorInfo.cbSize = std::mem::size_of::<MONITORINFOEXW>() as u32;
        if GetMonitorInfoW(monitor, &mut info.monitorInfo).as_bool() {
            let rc = info.monitorInfo.rcMonitor;
            monitors.push(MonitorInfo {
                rect: Rect {
                    left: rc.left,
                    top: rc.top,
                    right: rc.right,
                    bottom: rc.bottom,
                },
                primary: info.monitorInfo.dwFlags & MONITORINFOF_PRIMARY != 0,
            });
        }
        true.into()
    }

    pub fn enumerate_monitors() -> Vec<MonitorInfo> {
        let mut monitors = Vec::new();
        unsafe {
            let _ = EnumDisplayMonitors(
                None,
                None,
                Some(enum_monitor),
                LPARAM((&mut monitors as *mut Vec<MonitorInfo>) as isize),
            );
        }
        if monitors.is_empty() {
            // 枚举失败时退化为虚拟桌面单屏，保证至少有一块表面。
            unsafe {
                let left = GetSystemMetrics(SM_XVIRTUALSCREEN);
                let top = GetSystemMetrics(SM_YVIRTUALSCREEN);
                let width = GetSystemMetrics(SM_CXVIRTUALSCREEN).max(1);
                let height = GetSystemMetrics(SM_CYVIRTUALSCREEN).max(1);
                monitors.push(MonitorInfo {
                    rect: Rect {
                        left,
                        top,
                        right: left + width,
                        bottom: top + height,
                    },
                    primary: true,
                });
            }
        }
        if !monitors.iter().any(|m| m.primary) {
            monitors[0].primary = true;
        }
        monitors
    }

    unsafe extern "system" fn wallpaper_proc(
        window: HWND,
        message: u32,
        wparam: WPARAM,
        lparam: LPARAM,
    ) -> LRESULT {
        DefWindowProcW(window, message, wparam, lparam)
    }

    impl DesktopHost {
        pub fn attach(&mut self) -> io::Result<()> {
            if self.is_attached() {
                self.sync_geometry().ok();
                return Ok(());
            }
            let host = find_wallpaper_host()?;
            self.worker = Some(host.0 as isize);
            self.monitors = enumerate_monitors();
            self.rebuild_surfaces()
        }

        fn rebuild_surfaces(&mut self) -> io::Result<()> {
            self.destroy_surfaces();
            let host = hwnd(self.worker.ok_or_else(|| io_error("没有桌面宿主"))?);
            let host_rect = window_rect(host).unwrap_or_default();
            for (rect, primary) in surface_rects(&self.monitors, self.mode) {
                let window = create_surface_window(host, host_rect, rect)?;
                self.surfaces.push(super::Surface {
                    window: window.0 as isize,
                    rect,
                    primary,
                });
            }
            Ok(())
        }

        fn destroy_surfaces(&mut self) {
            for surface in self.surfaces.drain(..) {
                unsafe {
                    let window = hwnd(surface.window);
                    if IsWindow(window).as_bool() {
                        let _ = DestroyWindow(window);
                    }
                }
            }
        }

        pub fn detach(&mut self) -> io::Result<()> {
            self.destroy_surfaces();
            self.worker = None;
            Ok(())
        }

        pub fn is_attached(&self) -> bool {
            match self.worker {
                Some(worker) => {
                    let worker_alive = unsafe { IsWindow(hwnd(worker)).as_bool() };
                    worker_alive
                        && !self.surfaces.is_empty()
                        && self
                            .surfaces
                            .iter()
                            .all(|s| unsafe { IsWindow(hwnd(s.window)).as_bool() })
                }
                None => false,
            }
        }

        pub fn needs_reattach(&self) -> bool {
            !self.is_attached()
        }

        /// 切换每屏/跨屏模式；返回表面是否重建（调用方需重新绑定渲染）。
        pub fn set_mode(&mut self, mode: DisplayMode) -> io::Result<bool> {
            if self.mode == mode {
                return Ok(false);
            }
            self.mode = mode;
            if self.worker.is_some() {
                self.rebuild_surfaces()?;
                Ok(true)
            } else {
                Ok(false)
            }
        }

        /// 显示器变化后同步：重新枚举，清单或 WorkerW 变了就重挂。
        /// 返回表面是否重建。
        pub fn sync_geometry(&mut self) -> io::Result<bool> {
            let host = find_wallpaper_host()?;
            let monitors = enumerate_monitors();
            let worker_changed = self.worker != Some(host.0 as isize);
            if worker_changed || monitors != self.monitors || self.surfaces.is_empty() {
                self.worker = Some(host.0 as isize);
                self.monitors = monitors;
                self.rebuild_surfaces()?;
                return Ok(true);
            }
            // 清单未变：只把现有窗口位置校准一遍（WorkerW 可能被移动）。
            let host_rect = window_rect(host).unwrap_or_default();
            for surface in &self.surfaces {
                unsafe {
                    let _ = MoveWindow(
                        hwnd(surface.window),
                        surface.rect.left - host_rect.left,
                        surface.rect.top - host_rect.top,
                        surface.rect.width().max(1),
                        surface.rect.height().max(1),
                        true,
                    );
                }
            }
            Ok(false)
        }

        /// 网页/场景壁纸接管时隐藏 mpv 表面（保留挂载，切回零重挂成本）。
        pub fn set_surfaces_visible(&self, visible: bool) {
            for surface in &self.surfaces {
                unsafe {
                    let _ = ShowWindow(
                        hwnd(surface.window),
                        if visible { SW_SHOW } else { SW_HIDE },
                    );
                }
            }
        }

        pub fn remember_system_wallpaper(&mut self) -> io::Result<()> {
            let mut buffer = [0u16; 32768];
            unsafe {
                SystemParametersInfoW(
                    SPI_GETDESKWALLPAPER,
                    buffer.len() as u32,
                    Some(buffer.as_mut_ptr().cast()),
                    SYSTEM_PARAMETERS_INFO_UPDATE_FLAGS(0),
                )
                .map_err(|_| io_error("读取系统壁纸失败"))?;
                let length = buffer.iter().position(|v| *v == 0).unwrap_or(buffer.len());
                self.saved_wallpaper = Some(String::from_utf16_lossy(&buffer[..length]));
            }
            self.saved_style = read_registry_string(w!("WallpaperStyle"));
            self.saved_tile = read_registry_string(w!("TileWallpaper"));
            Ok(())
        }

        pub fn restore_system_wallpaper(&self) -> io::Result<()> {
            if let Some(path) = &self.saved_wallpaper {
                let wide: Vec<u16> = path.encode_utf16().chain(Some(0)).collect();
                unsafe {
                    SystemParametersInfoW(
                        SPI_SETDESKWALLPAPER,
                        0,
                        Some(wide.as_ptr() as *mut c_void),
                        SPIF_UPDATEINIFILE | SPIF_SENDCHANGE,
                    )
                    .map_err(|_| io_error("恢复系统壁纸失败"))?;
                }
            }
            if let Some(style) = &self.saved_style {
                write_registry_string(w!("WallpaperStyle"), style).ok();
            }
            if let Some(tile) = &self.saved_tile {
                write_registry_string(w!("TileWallpaper"), tile).ok();
            }
            Ok(())
        }

        pub fn is_covered(&self) -> bool {
            let host = match self.worker {
                Some(raw) => hwnd(raw),
                None => match find_wallpaper_host() {
                    Ok(host) => host,
                    Err(_) => return false,
                },
            };
            let Some(target) = window_rect(host) else {
                return false;
            };
            let mut search = CoverSearch {
                target: (target.left, target.top, target.right, target.bottom),
                covered: false,
            };
            unsafe {
                let _ = EnumWindows(
                    Some(enum_cover),
                    LPARAM((&mut search as *mut CoverSearch) as isize),
                );
            }
            search.covered
        }
    }

    fn create_surface_window(host: HWND, host_rect: Rect, rect: Rect) -> io::Result<HWND> {
        unsafe {
            let module = GetModuleHandleW(None).map_err(|_| io_error("GetModuleHandleW 失败"))?;
            let instance = module.into();
            let class = WNDCLASSEXW {
                cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
                style: CS_HREDRAW | CS_VREDRAW,
                lpfnWndProc: Some(wallpaper_proc),
                hInstance: instance,
                hbrBackground: HBRUSH(std::ptr::null_mut()),
                lpszClassName: w!("CanvasWallpaperWnd"),
                ..Default::default()
            };
            // 类已注册时返回 0 是正常情况，后续 CreateWindowExW 会给出真正错误。
            let _ = RegisterClassExW(&class);

            // 子窗口坐标相对 WorkerW 客户区原点（虚拟桌面原点可能为负）。
            let window = CreateWindowExW(
                WINDOW_EX_STYLE::default(),
                w!("CanvasWallpaperWnd"),
                w!("Canvas"),
                WS_POPUP | WS_VISIBLE,
                rect.left - host_rect.left,
                rect.top - host_rect.top,
                rect.width().max(1),
                rect.height().max(1),
                None,
                None,
                instance,
                None,
            )
            .map_err(|_| io_error("创建壁纸窗口失败"))?;

            SetParent(window, host).map_err(|_| io_error("SetParent 失败"))?;
            let insert_after = if class_name(host) == "SHELLDLL_DefView" {
                FindWindowExW(host, None, w!("SysListView32"), None).unwrap_or(HWND_BOTTOM)
            } else {
                HWND_BOTTOM
            };
            SetWindowPos(
                window,
                insert_after,
                rect.left - host_rect.left,
                rect.top - host_rect.top,
                rect.width().max(1),
                rect.height().max(1),
                SWP_NOACTIVATE | SWP_SHOWWINDOW,
            )
            .map_err(|_| io_error("SetWindowPos 失败"))?;
            Ok(window)
        }
    }

    fn read_registry_string(name: PCWSTR) -> Option<String> {
        unsafe {
            let mut key = HKEY::default();
            if RegOpenKeyExW(
                HKEY_CURRENT_USER,
                w!("Control Panel\\Desktop"),
                0,
                KEY_READ,
                &mut key,
            )
            .is_err()
            {
                return None;
            }
            let mut kind = REG_VALUE_TYPE::default();
            let mut bytes = [0u8; 64];
            let mut size = bytes.len() as u32;
            let status = RegQueryValueExW(
                key,
                name,
                None,
                Some(&mut kind),
                Some(bytes.as_mut_ptr()),
                Some(&mut size),
            );
            let _ = RegCloseKey(key);
            if status.is_err() || size < 2 {
                return None;
            }
            let words = std::slice::from_raw_parts(bytes.as_ptr().cast::<u16>(), size as usize / 2);
            let length = words.iter().position(|v| *v == 0).unwrap_or(words.len());
            Some(String::from_utf16_lossy(&words[..length]))
        }
    }

    fn write_registry_string(name: PCWSTR, value: &str) -> io::Result<()> {
        let wide: Vec<u16> = value.encode_utf16().chain(Some(0)).collect();
        let bytes =
            unsafe { std::slice::from_raw_parts(wide.as_ptr().cast::<u8>(), wide.len() * 2) };
        unsafe {
            let mut key = HKEY::default();
            RegOpenKeyExW(
                HKEY_CURRENT_USER,
                w!("Control Panel\\Desktop"),
                0,
                KEY_WRITE,
                &mut key,
            )
            .ok()
            .map_err(|_| io_error("打开桌面注册表失败"))?;
            let status = RegSetValueExW(key, name, 0, REG_SZ, Some(bytes));
            let _ = RegCloseKey(key);
            status.ok().map_err(|_| io_error("写入桌面注册表失败"))
        }
    }

    struct CoverSearch {
        target: (i32, i32, i32, i32),
        covered: bool,
    }

    unsafe extern "system" fn enum_cover(window: HWND, parameter: LPARAM) -> BOOL {
        let search = &mut *(parameter.0 as *mut CoverSearch);
        if search.covered || !IsWindowVisible(window).as_bool() {
            return (!search.covered).into();
        }
        match class_name(window).as_str() {
            "Progman"
            | "WorkerW"
            | "SHELLDLL_DefView"
            | "Shell_TrayWnd"
            | "Shell_SecondaryTrayWnd"
            | "CanvasWallpaperWnd"
            | "CanvasWebWallpaperWnd" => return true.into(),
            _ => {}
        }

        let mut cloaked = 0u32;
        if DwmGetWindowAttribute(
            window,
            DWMWA_CLOAKED,
            (&mut cloaked as *mut u32).cast(),
            std::mem::size_of::<u32>() as u32,
        )
        .is_ok()
            && cloaked != 0
        {
            return true.into();
        }

        let style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        if style & WS_EX_LAYERED.0 as isize != 0 {
            let mut alpha = 255u8;
            if GetLayeredWindowAttributes(window, None, Some(&mut alpha), None).is_ok()
                && alpha == 0
            {
                return true.into();
            }
        }

        let Some(rect) = window_rect(window) else {
            return true.into();
        };
        let ratio = coverage_ratio(
            (rect.left, rect.top, rect.right, rect.bottom),
            search.target,
        );
        if ratio >= 0.90 || (IsZoomed(window).as_bool() && ratio > 0.0) {
            search.covered = true;
            return false.into();
        }
        true.into()
    }
}

#[cfg(not(windows))]
impl DesktopHost {
    fn unsupported() -> std::io::Error {
        std::io::Error::new(
            std::io::ErrorKind::Unsupported,
            "desktop host is Windows only",
        )
    }

    pub fn attach(&mut self) -> std::io::Result<()> {
        Err(Self::unsupported())
    }

    pub fn detach(&mut self) -> std::io::Result<()> {
        self.surfaces.clear();
        self.worker = None;
        Ok(())
    }

    pub fn is_attached(&self) -> bool {
        false
    }

    pub fn needs_reattach(&self) -> bool {
        true
    }

    pub fn set_mode(&mut self, mode: DisplayMode) -> std::io::Result<bool> {
        let changed = self.mode != mode;
        self.mode = mode;
        Ok(changed)
    }

    pub fn sync_geometry(&mut self) -> std::io::Result<bool> {
        Err(Self::unsupported())
    }

    pub fn set_surfaces_visible(&self, _visible: bool) {}

    pub fn remember_system_wallpaper(&mut self) -> std::io::Result<()> {
        Ok(())
    }

    pub fn restore_system_wallpaper(&self) -> std::io::Result<()> {
        Ok(())
    }

    pub fn is_covered(&self) -> bool {
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn monitor(left: i32, primary: bool) -> MonitorInfo {
        MonitorInfo {
            rect: Rect {
                left,
                top: 0,
                right: left + 1920,
                bottom: 1080,
            },
            primary,
        }
    }

    #[test]
    fn coverage_is_clamped_and_handles_empty_rectangles() {
        assert_eq!(coverage_ratio((0, 0, 100, 100), (0, 0, 100, 100)), 1.0);
        assert_eq!(coverage_ratio((0, 0, 50, 100), (0, 0, 100, 100)), 0.5);
        assert_eq!(coverage_ratio((200, 200, 300, 300), (0, 0, 100, 100)), 0.0);
        assert_eq!(coverage_ratio((0, 0, 10, 10), (0, 0, 0, 0)), 0.0);
    }

    #[test]
    fn surface_rects_per_monitor_and_span() {
        // 副屏在主屏左侧（负坐标）。
        let monitors = vec![monitor(0, true), monitor(-1920, false)];
        let per = surface_rects(&monitors, DisplayMode::PerMonitor);
        assert_eq!(per.len(), 2);
        assert_eq!(per[1].0.left, -1920);
        assert!(!per[1].1);

        let span = surface_rects(&monitors, DisplayMode::Span);
        assert_eq!(span.len(), 1);
        assert_eq!(
            span[0].0,
            Rect {
                left: -1920,
                top: 0,
                right: 1920,
                bottom: 1080
            }
        );
        assert!(surface_rects(&[], DisplayMode::Span).is_empty());
    }
}
