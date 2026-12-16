#[derive(Default)]
pub struct DesktopHost {
    worker: Option<isize>,
    window: Option<isize>,
    #[cfg(windows)]
    saved_wallpaper: Option<String>,
    #[cfg(windows)]
    saved_style: Option<String>,
    #[cfg(windows)]
    saved_tile: Option<String>,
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
    use super::{coverage_ratio, DesktopHost};
    use std::ffi::c_void;
    use std::io;
    use windows::core::{w, PCWSTR};
    use windows::Win32::Foundation::{BOOL, COLORREF, HWND, LPARAM, LRESULT, RECT, WPARAM};
    use windows::Win32::Graphics::Dwm::{DwmGetWindowAttribute, DWMWA_CLOAKED};
    use windows::Win32::Graphics::Gdi::HBRUSH;
    use windows::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows::Win32::System::Registry::{
        RegCloseKey, RegOpenKeyExW, RegQueryValueExW, RegSetValueExW, HKEY, HKEY_CURRENT_USER,
        KEY_READ, KEY_WRITE, REG_SZ, REG_VALUE_TYPE,
    };
    use windows::Win32::UI::WindowsAndMessaging::*;

    fn io_error(message: &str) -> io::Error {
        io::Error::new(io::ErrorKind::Other, message.to_string())
    }

    fn hwnd(value: isize) -> HWND {
        HWND(value as *mut c_void)
    }

    fn raw_hwnd(value: HWND) -> isize {
        value.0 as isize
    }

    fn class_name(window: HWND) -> String {
        let mut buffer = [0u16; 256];
        // buffer 在整个调用期间有效，Win32 返回的是实际复制长度。
        let length = unsafe { GetClassNameW(window, &mut buffer) };
        if length <= 0 {
            String::new()
        } else {
            String::from_utf16_lossy(&buffer[..length as usize])
        }
    }

    fn rect_tuple(rect: RECT) -> (i32, i32, i32, i32) {
        (rect.left, rect.top, rect.right, rect.bottom)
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
        let mut rect = RECT::default();
        if GetWindowRect(window, &mut rect).is_err() {
            return true.into();
        }
        let width = rect.right - rect.left;
        let height = rect.bottom - rect.top;
        if width < 320 || height < 200 {
            return true.into();
        }
        let area = width as i64 * height as i64;
        // 多显示器及系统重启后可能有多个 WorkerW，取第一个会挂到错误桌面。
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

            // 某些 Explorer 版本不分离 WorkerW，而是保留为 Progman 的兄弟/子窗口。
            if let Ok(worker) = FindWindowExW(progman, None, w!("WorkerW"), None) {
                return Ok(worker);
            }

            // DefView 回退只能置于图标列表之后或底部，绝不能使用 HWND_TOP 覆盖图标。
            if let Ok(def_view) = FindWindowExW(progman, None, w!("SHELLDLL_DefView"), None) {
                return Ok(def_view);
            }
            Ok(progman)
        }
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
            self.worker = Some(raw_hwnd(host));
            self.create_wallpaper_window()?;
            self.sync_geometry().ok();
            Ok(())
        }

        fn create_wallpaper_window(&mut self) -> io::Result<()> {
            unsafe {
                let host = hwnd(self.worker.ok_or_else(|| io_error("没有桌面宿主"))?);
                let module =
                    GetModuleHandleW(None).map_err(|_| io_error("GetModuleHandleW 失败"))?;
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

                let mut rect = RECT {
                    right: 640,
                    bottom: 480,
                    ..Default::default()
                };
                let _ = GetClientRect(host, &mut rect);
                let window = CreateWindowExW(
                    WINDOW_EX_STYLE::default(),
                    w!("CanvasWallpaperWnd"),
                    w!("Canvas"),
                    WS_POPUP | WS_VISIBLE,
                    0,
                    0,
                    (rect.right - rect.left).max(1),
                    (rect.bottom - rect.top).max(1),
                    None,
                    None,
                    instance,
                    None,
                )
                .map_err(|_| io_error("创建壁纸窗口失败"))?;

                // SetParent 成功后 window 的生命周期由本结构显式管理，不使用窗口所有权智能指针。
                SetParent(window, host).map_err(|_| io_error("SetParent 失败"))?;
                let insert_after = if class_name(host) == "SHELLDLL_DefView" {
                    FindWindowExW(host, None, w!("SysListView32"), None).unwrap_or(HWND_BOTTOM)
                } else {
                    HWND_BOTTOM
                };
                SetWindowPos(
                    window,
                    insert_after,
                    0,
                    0,
                    0,
                    0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW,
                )
                .map_err(|_| io_error("SetWindowPos 失败"))?;
                self.window = Some(raw_hwnd(window));
                Ok(())
            }
        }

        pub fn detach(&mut self) -> io::Result<()> {
            if let Some(raw) = self.window.take() {
                let window = hwnd(raw);
                unsafe {
                    if IsWindow(window).as_bool() {
                        DestroyWindow(window).map_err(|_| io_error("DestroyWindow 失败"))?;
                    }
                }
            }
            Ok(())
        }

        pub fn is_attached(&self) -> bool {
            match (self.worker, self.window) {
                (Some(worker), Some(window)) => unsafe {
                    IsWindow(hwnd(worker)).as_bool() && IsWindow(hwnd(window)).as_bool()
                },
                _ => false,
            }
        }

        pub fn needs_reattach(&self) -> bool {
            !self.is_attached()
        }

        pub fn window_handle(&self) -> Option<isize> {
            self.window
                .filter(|raw| unsafe { IsWindow(hwnd(*raw)).as_bool() })
        }

        pub fn sync_geometry(&self) -> io::Result<()> {
            let worker = self.worker.ok_or_else(|| io_error("没有桌面宿主"))?;
            let window = self.window.ok_or_else(|| io_error("没有壁纸窗口"))?;
            unsafe {
                let mut rect = RECT::default();
                GetClientRect(hwnd(worker), &mut rect)
                    .map_err(|_| io_error("GetClientRect 失败"))?;
                MoveWindow(
                    hwnd(window),
                    0,
                    0,
                    (rect.right - rect.left).max(1),
                    (rect.bottom - rect.top).max(1),
                    true,
                )
                .map_err(|_| io_error("MoveWindow 失败"))?;
            }
            Ok(())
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
            let mut target = RECT::default();
            if unsafe { GetWindowRect(host, &mut target) }.is_err() {
                return false;
            }
            let mut search = CoverSearch {
                target: rect_tuple(target),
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
        let bytes = unsafe {
            // Vec 在 RegSetValueExW 同步返回前保持存活；注册表函数会复制数据。
            std::slice::from_raw_parts(wide.as_ptr().cast::<u8>(), wide.len() * 2)
        };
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
            | "CanvasWallpaperWnd" => return true.into(),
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

        let mut rect = RECT::default();
        if GetWindowRect(window, &mut rect).is_err() {
            return true.into();
        }
        let ratio = coverage_ratio(rect_tuple(rect), search.target);
        if ratio >= 0.90 || (IsZoomed(window).as_bool() && ratio > 0.0) {
            search.covered = true;
            return false.into();
        }
        true.into()
    }
}

#[cfg(windows)]
pub use imp::*;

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
        Ok(())
    }

    pub fn is_attached(&self) -> bool {
        false
    }

    pub fn needs_reattach(&self) -> bool {
        true
    }

    pub fn window_handle(&self) -> Option<isize> {
        None
    }

    pub fn sync_geometry(&self) -> std::io::Result<()> {
        Err(Self::unsupported())
    }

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
    use super::coverage_ratio;

    #[test]
    fn coverage_is_clamped_and_handles_empty_rectangles() {
        assert_eq!(coverage_ratio((0, 0, 100, 100), (0, 0, 100, 100)), 1.0);
        assert_eq!(coverage_ratio((0, 0, 50, 100), (0, 0, 100, 100)), 0.5);
        assert_eq!(coverage_ratio((200, 200, 300, 300), (0, 0, 100, 100)), 0.0);
        assert_eq!(coverage_ratio((0, 0, 10, 10), (0, 0, 0, 0)), 0.0);
    }
}
