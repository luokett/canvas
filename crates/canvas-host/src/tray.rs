use crate::taskbar::TaskbarMode;
use std::sync::mpsc::Sender;

#[derive(Debug, Clone, Copy)]
pub enum TrayAction {
    TogglePause,
    OpenPanel,
    /// 托盘菜单里选的任务栏美化模式（透明度沿用当前值）。
    TaskbarTheme(TaskbarMode),
    /// 每屏独立 <-> 跨屏合并切换。
    ToggleDisplayMode,
    /// 播放列表手动切下一张。
    NextWallpaper,
    Quit,
}

#[cfg(windows)]
pub fn spawn(tx: Sender<TrayAction>) {
    std::thread::spawn(move || {
        use tray_icon::menu::{Menu, MenuEvent, MenuItem, PredefinedMenuItem, Submenu};
        use tray_icon::TrayIconBuilder;

        let menu = Menu::new();
        let toggle = MenuItem::new("暂停 / 恢复", true, None);
        let next = MenuItem::new("下一张壁纸", true, None);
        let open = MenuItem::new("打开控制面板", true, None);
        let display_mode = MenuItem::new("跨屏合并 / 每屏独立", true, None);
        let quit = MenuItem::new("退出", true, None);

        // 任务栏美化子菜单：与控制面板同一组模式，托盘里可直接开关。
        let taskbar_menu = Submenu::new("任务栏美化", true);
        let theme_system = MenuItem::new("系统默认", true, None);
        let theme_clear = MenuItem::new("全透明", true, None);
        let theme_blur = MenuItem::new("毛玻璃", true, None);
        let theme_acrylic = MenuItem::new("亚克力", true, None);
        if taskbar_menu.append(&theme_system).is_err()
            || taskbar_menu.append(&theme_clear).is_err()
            || taskbar_menu.append(&theme_blur).is_err()
            || taskbar_menu.append(&theme_acrylic).is_err()
        {
            return;
        }

        if menu.append(&toggle).is_err()
            || menu.append(&next).is_err()
            || menu.append(&open).is_err()
            || menu.append(&PredefinedMenuItem::separator()).is_err()
            || menu.append(&taskbar_menu).is_err()
            || menu.append(&display_mode).is_err()
            || menu.append(&PredefinedMenuItem::separator()).is_err()
            || menu.append(&quit).is_err()
        {
            return;
        }
        let toggle_id = toggle.id().clone();
        let next_id = next.id().clone();
        let open_id = open.id().clone();
        let display_mode_id = display_mode.id().clone();
        let quit_id = quit.id().clone();
        let theme_ids = [
            (theme_system.id().clone(), TaskbarMode::System),
            (theme_clear.id().clone(), TaskbarMode::Clear),
            (theme_blur.id().clone(), TaskbarMode::Blur),
            (theme_acrylic.id().clone(), TaskbarMode::Acrylic),
        ];

        let tray = TrayIconBuilder::new()
            .with_menu(Box::new(menu))
            .with_tooltip("Canvas")
            .with_icon(make_icon())
            .build();
        let Ok(_tray) = tray else {
            return;
        };

        // _tray 在本线程存活。tray-icon 要求创建托盘的线程跑 Win32
        // 消息泵，否则点击/菜单消息永不派发（旧版托盘菜单必死）。
        // PeekMessage 泵消息 + 非阻塞收菜单事件，空闲 30ms 休眠。
        use windows::Win32::UI::WindowsAndMessaging::{
            DispatchMessageW, PeekMessageW, TranslateMessage, MSG, PM_REMOVE,
        };
        let mut quit = false;
        while !quit {
            unsafe {
                let mut msg = MSG::default();
                while PeekMessageW(&mut msg, None, 0, 0, PM_REMOVE).as_bool() {
                    let _ = TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            let event = match MenuEvent::receiver().try_recv() {
                Ok(event) => event,
                Err(_) => {
                    std::thread::sleep(std::time::Duration::from_millis(30));
                    continue;
                }
            };
            if event.id == toggle_id {
                let _ = tx.send(TrayAction::TogglePause);
            } else if event.id == next_id {
                let _ = tx.send(TrayAction::NextWallpaper);
            } else if event.id == display_mode_id {
                let _ = tx.send(TrayAction::ToggleDisplayMode);
            } else if let Some((_, mode)) = theme_ids.iter().find(|(id, _)| *id == event.id) {
                let _ = tx.send(TrayAction::TaskbarTheme(*mode));
            } else if event.id == open_id {
                if let Ok(executable) = std::env::current_exe() {
                    if let Some(directory) = executable.parent() {
                        let _ =
                            std::process::Command::new(directory.join("canvas-app.exe")).spawn();
                    }
                }
                let _ = tx.send(TrayAction::OpenPanel);
            } else if event.id == quit_id {
                let _ = tx.send(TrayAction::Quit);
                quit = true;
            }
        }
    });
}

#[cfg(windows)]
fn make_icon() -> tray_icon::Icon {
    let mut rgba = vec![0u8; 16 * 16 * 4];
    for y in 0..16 {
        for x in 0..16 {
            let border = x == 2 || x == 13 || y == 2 || y == 13;
            let stroke = x >= 4 && x <= 11 && (x == y || x + y == 15);
            let offset = (y * 16 + x) * 4;
            if border || stroke {
                rgba[offset] = 90;
                rgba[offset + 1] = 180;
                rgba[offset + 2] = 255;
                rgba[offset + 3] = 255;
            }
        }
    }
    // 固定尺寸和缓冲区长度保证 from_rgba 的前置条件；失败时给全透明合法图标。
    tray_icon::Icon::from_rgba(rgba, 16, 16).unwrap_or_else(|_| {
        tray_icon::Icon::from_rgba(vec![0; 16 * 16 * 4], 16, 16)
            .expect("16x16 RGBA buffer has a fixed valid size")
    })
}

#[cfg(not(windows))]
pub fn spawn(_tx: Sender<TrayAction>) {
    // 避免在非 Windows 检查环境引入 gtk/AppIndicator 系统依赖。
}
