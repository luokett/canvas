use std::sync::mpsc::Sender;

#[derive(Debug, Clone, Copy)]
pub enum TrayAction {
    TogglePause,
    OpenPanel,
    Quit,
}

#[cfg(windows)]
pub fn spawn(tx: Sender<TrayAction>) {
    std::thread::spawn(move || {
        use tray_icon::menu::{Menu, MenuEvent, MenuItem};
        use tray_icon::{Icon, TrayIconBuilder};

        let menu = Menu::new();
        let toggle = MenuItem::new("暂停 / 恢复", true, None);
        let open = MenuItem::new("打开控制面板", true, None);
        let quit = MenuItem::new("退出", true, None);
        if menu.append(&toggle).is_err()
            || menu.append(&open).is_err()
            || menu.append(&quit).is_err()
        {
            return;
        }
        let toggle_id = toggle.id().clone();
        let open_id = open.id().clone();
        let quit_id = quit.id().clone();

        let tray = TrayIconBuilder::new()
            .with_menu(Box::new(menu))
            .with_tooltip("Canvas")
            .with_icon(make_icon())
            .build();
        let Ok(_tray) = tray else {
            return;
        };

        // _tray 在本线程存活，菜单事件驱动，不启动 GUI 框架或额外渲染循环。
        while let Ok(event) = MenuEvent::receiver().recv() {
            if event.id == toggle_id {
                let _ = tx.send(TrayAction::TogglePause);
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
                break;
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
