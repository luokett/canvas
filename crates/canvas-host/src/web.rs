//! 网页/场景壁纸：WebView2 窗口挂在 WorkerW 下渲染本地 html。
//!
//! 架构：专用 STA 线程持有 WebView2 环境与全部控制器并泵消息
//! （WebView2 的硬性要求），主循环只发控制消息 + PostThreadMessage 唤醒。
//! 每个显示器表面一个子窗口+控制器（跨屏模式只有一个）；仅主表面出声。
//! 切到视频/图片时 hide 会销毁全部控制器释放 GPU/内存，不驻留空转的
//! Chromium 渲染进程；环境保留复用，避免反复冷启动。
//!
//! 本地文件用 SetVirtualHostNameToFolderMapping 映射为
//! https://canvas-wallpaper.local/（同源、相对资源可达），不启本地
//! HTTP 服务线程/端口（原 C++ 用 QTcpServer，Rust 侧更省）；映射不可用
//! 时回退 file:// URL。
//!
//! 开销控制：
//! - 注入脚本包装 requestAnimationFrame 按 fps_cap 限帧（页面自己的
//!   rAF 循环被节流，场景渲染页同样受益）；
//! - 暂停 = controller SetIsVisible(false)（Chromium 停 rAF、节流
//!   定时器）+ JS 通知 wallpaperPropertyListener.setPaused/媒体暂停/
//!   场景 __dcPause，全屏/锁屏/电池暂停走同一路径；
//! - 静音 = ICoreWebView2_8::SetIsMuted + 页面媒体 volume/muted；
//! - user-data 目录固定一份 profile，不随切换壁纸增殖。

use canvas_core::WallpaperItem;
use std::path::{Path, PathBuf};

use crate::desktop::Rect;

/// 一次网页/场景壁纸的加载请求。
#[derive(Debug, Clone)]
pub struct WebRequest {
    /// 虚拟主机映射的根目录。
    pub folder: PathBuf,
    /// 入口文件相对 folder 的路径（正斜杠）。
    pub entry_rel: String,
    /// applyUserProperties 的参数 JSON（已含 targetfps）。
    pub properties_json: String,
    pub fps_cap: u32,
    pub muted: bool,
    pub volume: f64,
}

/// 解析网页壁纸入口：folder 向上找到 project.json 所在目录为项目根
/// （与原 C++ 一致，相对资源按项目根解析），否则用入口文件所在目录。
pub fn prepare_web(item: &WallpaperItem) -> std::io::Result<(PathBuf, String)> {
    let entry = &item.entry_path;
    if !entry.is_file() {
        return Err(std::io::Error::new(
            std::io::ErrorKind::NotFound,
            format!("网页入口文件不存在：{}", entry.display()),
        ));
    }
    let mut folder = entry
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let mut probe = folder.clone();
    for _ in 0..6 {
        if probe.join("project.json").is_file() {
            folder = probe;
            break;
        }
        if !probe.pop() {
            break;
        }
    }
    let entry_rel = entry
        .strip_prefix(&folder)
        .map(|rel| rel.to_string_lossy().replace('\\', "/"))
        .unwrap_or_else(|_| {
            entry
                .file_name()
                .map(|n| n.to_string_lossy().into_owned())
                .unwrap_or_else(|| "index.html".to_string())
        });
    Ok((folder, entry_rel))
}

/// 组装 WE 网页壁纸的 applyUserProperties 参数：project.json 里
/// general.properties 的默认值，被条目的 scene_properties 覆盖，
/// 再注入 targetfps（原 C++ projectProperties 的同款逻辑）。
pub fn properties_json(item: &WallpaperItem, fps_cap: u32) -> String {
    let mut props = serde_json::Map::new();
    if let Some(definitions) = item
        .project
        .get("general")
        .and_then(|g| g.get("properties"))
        .and_then(|p| p.as_object())
    {
        for (key, definition) in definitions {
            if let Some(value) = definition.get("value") {
                props.insert(key.clone(), serde_json::json!({ "value": value }));
            }
        }
    }
    for (key, value) in &item.scene_properties {
        let wrapped = if value.get("value").is_some() {
            value.clone()
        } else {
            serde_json::json!({ "value": value })
        };
        props.insert(key.clone(), wrapped);
    }
    props.insert(
        "targetfps".to_string(),
        serde_json::json!({ "value": fps_cap.clamp(1, 240) }),
    );
    serde_json::Value::Object(props).to_string()
}

/// 注入页面的限帧脚本：包装 rAF，超过 fps_cap 的帧回调直接丢弃排队
/// 到下一允许时刻。宿主通过 window.__canvasFpsCap 动态调整。
pub fn fps_throttle_script(fps_cap: u32) -> String {
    format!(
        "(function(){{window.__canvasFpsCap={};\
         if(window.__canvasRafWrapped)return;window.__canvasRafWrapped=true;\
         var nativeRaf=window.requestAnimationFrame.bind(window);\
         var last=0;\
         window.requestAnimationFrame=function(cb){{\
           return nativeRaf(function(now){{\
             var cap=window.__canvasFpsCap||0;\
             if(cap>0&&last&&now-last<1000/cap){{window.requestAnimationFrame(cb);return;}}\
             last=now;cb(now);\
           }});\
         }};}})();",
        fps_cap.clamp(1, 240)
    )
}

/// 暂停/恢复脚本（原 C++ setPaused 的同款语义 + 场景页 __dcPause）。
pub fn pause_script(paused: bool) -> String {
    format!(
        "(function(paused){{\
         try{{if(typeof window.__dcPause==='function')window.__dcPause(paused);}}catch(e){{}}\
         try{{if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.setPaused==='function')\
         window.wallpaperPropertyListener.setPaused(paused);}}catch(e){{}}\
         try{{document.querySelectorAll('audio,video').forEach(function(media){{\
         if(paused){{media.__canvasWasPlaying=!media.paused;if(!media.paused)media.pause();}}\
         else if(media.__canvasWasPlaying){{var r=media.play();\
         if(r&&typeof r.catch==='function')r.catch(function(){{}});\
         media.__canvasWasPlaying=false;}}}});}}catch(e){{}}\
         try{{var ctx=window.__desktopCanvasAudioContext;\
         if(ctx){{if(paused&&ctx.suspend)ctx.suspend();\
         if(!paused&&ctx.resume)ctx.resume();}}}}catch(e){{}}\
         }})({paused});"
    )
}

/// 音量/静音脚本（页面媒体层；WebView2 层另有 SetIsMuted）。
pub fn audio_script(volume: f64, muted: bool) -> String {
    format!(
        "(function(volume,muted){{\
         window.__canvasAudioVolume=volume;window.__canvasAudioMuted=muted;\
         document.querySelectorAll('audio,video').forEach(function(media){{\
         media.volume=volume;media.muted=muted;}});\
         try{{if(typeof bgm!=='undefined'&&bgm){{bgm.volume=volume;bgm.muted=muted;}}}}catch(e){{}}\
         }})({:.4},{muted});",
        volume.clamp(0.0, 1.0)
    )
}

/// 属性应用脚本（导航完成后执行，此时 wallpaperPropertyListener 已就绪）。
pub fn apply_properties_script(properties_json: &str, paused: bool) -> String {
    format!(
        "(function(){{var props={properties_json};\
         try{{if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.applyUserProperties==='function')\
         window.wallpaperPropertyListener.applyUserProperties(props);}}catch(e){{}}\
         try{{if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.setPaused==='function')\
         window.wallpaperPropertyListener.setPaused({paused});}}catch(e){{}}\
         }})();"
    )
}

/// URL 路径段百分号编码（保留 / 分隔）。
pub fn encode_url_path(path: &str) -> String {
    let mut out = String::with_capacity(path.len());
    for byte in path.bytes() {
        match byte {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' | b'/' => {
                out.push(byte as char)
            }
            _ => out.push_str(&format!("%{byte:02X}")),
        }
    }
    out
}

/// 网页壁纸控制器句柄（主循环侧）。
pub struct WebWallpaper {
    #[cfg(windows)]
    control: Option<std::sync::mpsc::Sender<imp::Control>>,
    #[cfg(windows)]
    thread_id: u32,
    active: std::sync::Arc<std::sync::atomic::AtomicBool>,
}

impl WebWallpaper {
    pub fn new() -> Self {
        let active = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        #[cfg(windows)]
        {
            let (control, thread_id) = imp::spawn(std::sync::Arc::clone(&active));
            Self {
                control: Some(control),
                thread_id,
                active,
            }
        }
        #[cfg(not(windows))]
        {
            Self { active }
        }
    }

    pub fn is_active(&self) -> bool {
        self.active.load(std::sync::atomic::Ordering::Relaxed)
    }

    /// 在 WorkerW 下按表面矩形显示网页/场景壁纸（重建全部表面）。
    pub fn show(&self, worker: isize, surfaces: Vec<(Rect, bool)>, request: WebRequest) {
        #[cfg(windows)]
        self.send(imp::Control::Show {
            worker,
            surfaces,
            request,
        });
        #[cfg(not(windows))]
        let _ = (worker, surfaces, request);
    }

    pub fn set_paused(&self, paused: bool) {
        #[cfg(windows)]
        self.send(imp::Control::SetPaused(paused));
        #[cfg(not(windows))]
        let _ = paused;
    }

    pub fn set_muted(&self, muted: bool) {
        #[cfg(windows)]
        self.send(imp::Control::SetMuted(muted));
        #[cfg(not(windows))]
        let _ = muted;
    }

    pub fn set_fps_cap(&self, fps: u32) {
        #[cfg(windows)]
        self.send(imp::Control::SetFpsCap(fps));
        #[cfg(not(windows))]
        let _ = fps;
    }

    /// 隐藏并销毁全部控制器（切到视频/图片/停止时调用，释放渲染进程）。
    pub fn hide(&self) {
        #[cfg(windows)]
        self.send(imp::Control::Hide);
    }

    pub fn shutdown(&self) {
        #[cfg(windows)]
        self.send(imp::Control::Shutdown);
    }

    #[cfg(windows)]
    fn send(&self, control: imp::Control) {
        if let Some(sender) = &self.control {
            if sender.send(control).is_ok() && self.thread_id != 0 {
                imp::wake(self.thread_id);
            }
        }
    }
}

impl Default for WebWallpaper {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(windows)]
mod imp {
    use super::{
        apply_properties_script, audio_script, encode_url_path, fps_throttle_script, pause_script,
        Rect, WebRequest,
    };
    use std::cell::RefCell;
    use std::ffi::c_void;
    use std::path::PathBuf;
    use std::rc::Rc;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::mpsc::{Receiver, Sender};
    use std::sync::Arc;

    use webview2_com::Microsoft::Web::WebView2::Win32::*;
    use webview2_com::{
        CreateCoreWebView2ControllerCompletedHandler,
        CreateCoreWebView2EnvironmentCompletedHandler, ExecuteScriptCompletedHandler,
        NavigationCompletedEventHandler,
    };
    use windows62::core::{w, Interface, HSTRING, PCWSTR};
    use windows62::Win32::Foundation::{E_POINTER, HWND, LPARAM, LRESULT, RECT, WPARAM};
    use windows62::Win32::Graphics::Gdi::HBRUSH;
    use windows62::Win32::System::Com::{CoInitializeEx, COINIT_APARTMENTTHREADED};
    use windows62::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows62::Win32::System::Threading::GetCurrentThreadId;
    use windows62::Win32::UI::WindowsAndMessaging::*;

    const VIRTUAL_HOST: &str = "canvas-wallpaper.local";

    pub enum Control {
        Show {
            worker: isize,
            surfaces: Vec<(Rect, bool)>,
            request: WebRequest,
        },
        SetPaused(bool),
        SetMuted(bool),
        SetFpsCap(u32),
        Hide,
        Shutdown,
    }

    pub fn wake(thread_id: u32) {
        unsafe {
            let _ = PostThreadMessageW(thread_id, WM_APP, WPARAM(0), LPARAM(0));
        }
    }

    pub fn spawn(active: Arc<AtomicBool>) -> (Sender<Control>, u32) {
        let (tx, rx) = std::sync::mpsc::channel::<Control>();
        let (id_tx, id_rx) = std::sync::mpsc::channel::<u32>();
        std::thread::spawn(move || {
            let _ = id_tx.send(unsafe { GetCurrentThreadId() });
            run(rx, active);
        });
        let thread_id = id_rx.recv().unwrap_or(0);
        (tx, thread_id)
    }

    struct Surface {
        window: HWND,
        controller: ICoreWebView2Controller,
        webview: ICoreWebView2,
        primary: bool,
        nav_token: i64,
    }

    struct ApplyState {
        properties_json: String,
        paused: bool,
        muted: bool,
        volume: f64,
    }

    struct WebThread {
        environment: Option<ICoreWebView2Environment>,
        surfaces: Vec<Surface>,
        apply: Rc<RefCell<ApplyState>>,
        fps_cap: u32,
        active: Arc<AtomicBool>,
    }

    fn run(rx: Receiver<Control>, active: Arc<AtomicBool>) {
        unsafe {
            let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
        }
        let mut state = WebThread {
            environment: None,
            surfaces: Vec::new(),
            apply: Rc::new(RefCell::new(ApplyState {
                properties_json: "{}".to_string(),
                paused: false,
                muted: true,
                volume: 0.0,
            })),
            fps_cap: 30,
            active,
        };

        loop {
            // 先排空控制消息，再阻塞等窗口/唤醒消息（无轮询）。
            // 创建环境/控制器时 wait_with_pump 会泵掉 WM_APP 唤醒，
            // 但消息本体在 channel 里，回到循环顶部仍会被处理。
            loop {
                match rx.try_recv() {
                    Ok(Control::Shutdown) => {
                        state.hide();
                        return;
                    }
                    Ok(control) => state.handle(control),
                    Err(_) => break,
                }
            }
            let mut message = MSG::default();
            let result = unsafe { GetMessageW(&mut message, None, 0, 0) };
            if result.0 == 0 || result.0 == -1 {
                state.hide();
                return;
            }
            if message.message != WM_APP {
                unsafe {
                    let _ = TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
    }

    impl WebThread {
        fn handle(&mut self, control: Control) {
            match control {
                Control::Show {
                    worker,
                    surfaces,
                    request,
                } => {
                    if let Err(error) = self.show(worker, surfaces, request) {
                        eprintln!("canvas-host: web wallpaper: {error}");
                        self.hide();
                    }
                }
                Control::SetPaused(paused) => self.set_paused(paused),
                Control::SetMuted(muted) => self.set_muted(muted),
                Control::SetFpsCap(fps) => {
                    self.fps_cap = fps.clamp(1, 240);
                    self.execute_all(&format!("window.__canvasFpsCap={};", self.fps_cap));
                }
                Control::Hide => self.hide(),
                Control::Shutdown => self.hide(),
            }
        }

        fn show(
            &mut self,
            worker: isize,
            surfaces: Vec<(Rect, bool)>,
            request: WebRequest,
        ) -> Result<(), String> {
            self.hide();
            self.fps_cap = request.fps_cap.clamp(1, 240);
            {
                let mut apply = self.apply.borrow_mut();
                apply.properties_json = request.properties_json.clone();
                apply.paused = false;
                apply.muted = request.muted;
                apply.volume = request.volume;
            }
            let environment = self.environment()?;
            let worker_hwnd = HWND(worker as *mut c_void);
            let worker_rect = window_rect(worker_hwnd);

            for (rect, primary) in surfaces {
                let window = create_surface_window(worker_hwnd, worker_rect, rect)?;
                let controller = create_controller(&environment, window)?;
                let webview = unsafe { controller.CoreWebView2() }
                    .map_err(|e| format!("CoreWebView2: {e}"))?;
                configure_settings(&webview);
                unsafe {
                    let _ = controller.SetBounds(RECT {
                        left: 0,
                        top: 0,
                        right: rect.width().max(1),
                        bottom: rect.height().max(1),
                    });
                    let _ = controller.SetIsVisible(true);
                }

                // 限帧脚本在文档创建时注入，先于页面自身脚本。
                add_init_script(&webview, &fps_throttle_script(self.fps_cap));

                // 虚拟主机映射本地目录；失败回退 file://。
                let url = match map_virtual_host(&webview, &request.folder) {
                    true => format!(
                        "https://{VIRTUAL_HOST}/{}",
                        encode_url_path(&request.entry_rel)
                    ),
                    false => file_url(&request.folder.join(&request.entry_rel)),
                };

                let nav_token = add_navigation_handler(&webview, Rc::clone(&self.apply));
                set_webview_muted(&webview, request.muted || !primary);
                unsafe {
                    webview
                        .Navigate(&HSTRING::from(url.as_str()))
                        .map_err(|e| format!("Navigate: {e}"))?;
                }
                self.surfaces.push(Surface {
                    window,
                    controller,
                    webview,
                    primary,
                    nav_token,
                });
            }
            self.active.store(true, Ordering::Relaxed);
            Ok(())
        }

        fn hide(&mut self) {
            for surface in self.surfaces.drain(..) {
                unsafe {
                    let _ = surface
                        .webview
                        .remove_NavigationCompleted(surface.nav_token);
                    let _ = surface.controller.Close();
                    if IsWindow(Some(surface.window)).as_bool() {
                        let _ = DestroyWindow(surface.window);
                    }
                }
            }
            self.active.store(false, Ordering::Relaxed);
        }

        fn set_paused(&mut self, paused: bool) {
            self.apply.borrow_mut().paused = paused;
            // SetIsVisible(false) 让 Chromium 停 rAF 并节流定时器；
            // JS 再通知页面自身暂停逻辑（媒体/场景渲染器）。
            for surface in &self.surfaces {
                unsafe {
                    let _ = surface.controller.SetIsVisible(!paused);
                }
            }
            self.execute_all(&pause_script(paused));
        }

        fn set_muted(&mut self, muted: bool) {
            let volume = {
                let mut apply = self.apply.borrow_mut();
                apply.muted = muted;
                apply.volume
            };
            for surface in &self.surfaces {
                set_webview_muted(&surface.webview, muted || !surface.primary);
            }
            self.execute_all(&audio_script(volume, muted));
        }

        fn execute_all(&self, script: &str) {
            for surface in &self.surfaces {
                execute_script(&surface.webview, script);
            }
        }

        fn environment(&mut self) -> Result<ICoreWebView2Environment, String> {
            if let Some(environment) = &self.environment {
                return Ok(environment.clone());
            }
            let user_data = user_data_dir();
            let _ = std::fs::create_dir_all(&user_data);
            let options = webview2_com::CoreWebView2EnvironmentOptions::default();
            unsafe {
                // 自动播放（壁纸音频不需要手势）；关掉用不上的浏览器功能省内存。
                options.set_additional_browser_arguments(
                    "--autoplay-policy=no-user-gesture-required \
                     --disable-features=Translate,MediaRouter,OptimizationHints \
                     --no-first-run"
                        .to_string(),
                );
                options.set_are_browser_extensions_enabled(false);
            }
            let (tx, rx) = std::sync::mpsc::channel();
            unsafe {
                CreateCoreWebView2EnvironmentWithOptions(
                    PCWSTR::null(),
                    &HSTRING::from(user_data.to_string_lossy().as_ref()),
                    &ICoreWebView2EnvironmentOptions::from(options),
                    &CreateCoreWebView2EnvironmentCompletedHandler::create(Box::new(
                        move |error_code, environment| {
                            let result = (|| {
                                error_code?;
                                environment.ok_or_else(|| windows62::core::Error::from(E_POINTER))
                            })();
                            tx.send(result)
                                .map_err(|_| windows62::core::Error::from(E_POINTER))
                        },
                    )),
                )
                .map_err(|e| format!("CreateCoreWebView2EnvironmentWithOptions: {e}"))?;
            }
            let environment = webview2_com::wait_with_pump(rx)
                .map_err(|e| format!("WebView2 环境创建失败（运行时未安装？）: {e}"))?
                .map_err(|e| format!("WebView2 环境创建失败（运行时未安装？）: {e}"))?;
            self.environment = Some(environment.clone());
            Ok(environment)
        }
    }

    fn user_data_dir() -> PathBuf {
        // 固定一份 profile（原 C++ 教训：按实例建目录会涨出几十 GB）。
        let config = canvas_core::config::Config::default_path();
        config
            .parent()
            .map(|p| p.join("webview2").join("wallpaper"))
            .unwrap_or_else(|| std::env::temp_dir().join("canvas-webview2"))
    }

    fn window_rect(window: HWND) -> Rect {
        let mut rect = RECT::default();
        if unsafe { GetWindowRect(window, &mut rect) }.is_ok() {
            Rect {
                left: rect.left,
                top: rect.top,
                right: rect.right,
                bottom: rect.bottom,
            }
        } else {
            Rect::default()
        }
    }

    unsafe extern "system" fn web_window_proc(
        window: HWND,
        message: u32,
        wparam: WPARAM,
        lparam: LPARAM,
    ) -> LRESULT {
        DefWindowProcW(window, message, wparam, lparam)
    }

    fn create_surface_window(worker: HWND, worker_rect: Rect, rect: Rect) -> Result<HWND, String> {
        unsafe {
            let module = GetModuleHandleW(None).map_err(|e| e.to_string())?;
            let instance = module.into();
            let class = WNDCLASSEXW {
                cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
                style: CS_HREDRAW | CS_VREDRAW,
                lpfnWndProc: Some(web_window_proc),
                hInstance: instance,
                hbrBackground: HBRUSH(std::ptr::null_mut()),
                lpszClassName: w!("CanvasWebWallpaperWnd"),
                ..Default::default()
            };
            let _ = RegisterClassExW(&class);
            let window = CreateWindowExW(
                WINDOW_EX_STYLE::default(),
                w!("CanvasWebWallpaperWnd"),
                w!("Canvas"),
                WS_POPUP | WS_VISIBLE,
                rect.left - worker_rect.left,
                rect.top - worker_rect.top,
                rect.width().max(1),
                rect.height().max(1),
                None,
                None,
                Some(instance),
                None,
            )
            .map_err(|e| format!("创建网页壁纸窗口失败: {e}"))?;
            SetParent(window, Some(worker)).map_err(|e| format!("SetParent 失败: {e}"))?;
            let _ = SetWindowPos(
                window,
                Some(HWND_BOTTOM),
                rect.left - worker_rect.left,
                rect.top - worker_rect.top,
                rect.width().max(1),
                rect.height().max(1),
                SWP_NOACTIVATE | SWP_SHOWWINDOW,
            );
            Ok(window)
        }
    }

    fn create_controller(
        environment: &ICoreWebView2Environment,
        window: HWND,
    ) -> Result<ICoreWebView2Controller, String> {
        let (tx, rx) = std::sync::mpsc::channel();
        let handler = CreateCoreWebView2ControllerCompletedHandler::create(Box::new(
            move |error_code, controller| {
                let result = (|| {
                    error_code?;
                    controller.ok_or_else(|| windows62::core::Error::from(E_POINTER))
                })();
                tx.send(result)
                    .map_err(|_| windows62::core::Error::from(E_POINTER))
            },
        ));
        unsafe {
            environment
                .CreateCoreWebView2Controller(window, &handler)
                .map_err(|e| format!("CreateCoreWebView2Controller: {e}"))?;
        }
        webview2_com::wait_with_pump(rx)
            .map_err(|e| format!("WebView2 控制器创建失败: {e}"))?
            .map_err(|e| format!("WebView2 控制器创建失败: {e}"))
    }

    fn configure_settings(webview: &ICoreWebView2) {
        unsafe {
            if let Ok(settings) = webview.Settings() {
                let _ = settings.SetAreDefaultContextMenusEnabled(false);
                let _ = settings.SetIsStatusBarEnabled(false);
                let _ = settings.SetIsZoomControlEnabled(false);
                let _ = settings.SetAreDevToolsEnabled(false);
            }
        }
    }

    fn add_init_script(webview: &ICoreWebView2, script: &str) {
        // 异步完成即可，不等回调（脚本在导航前注册就生效）。
        let handler = webview2_com::AddScriptToExecuteOnDocumentCreatedCompletedHandler::create(
            Box::new(|error_code, _id| error_code),
        );
        unsafe {
            let _ = webview.AddScriptToExecuteOnDocumentCreated(&HSTRING::from(script), &handler);
        }
    }

    fn add_navigation_handler(webview: &ICoreWebView2, apply: Rc<RefCell<ApplyState>>) -> i64 {
        let webview_clone = webview.clone();
        let handler = NavigationCompletedEventHandler::create(Box::new(move |_sender, args| {
            let mut success = windows62::core::BOOL(0);
            let succeeded = args
                .map(|args| unsafe { args.IsSuccess(&mut success) }.is_ok() && success.as_bool())
                .unwrap_or(false);
            if succeeded {
                let (props, paused, muted, volume) = {
                    let state = apply.borrow();
                    (
                        state.properties_json.clone(),
                        state.paused,
                        state.muted,
                        state.volume,
                    )
                };
                execute_script(&webview_clone, &apply_properties_script(&props, paused));
                execute_script(&webview_clone, &audio_script(volume, muted));
            }
            Ok(())
        }));
        let mut token = 0i64;
        unsafe {
            let _ = webview.add_NavigationCompleted(&handler, &mut token);
        }
        token
    }

    fn map_virtual_host(webview: &ICoreWebView2, folder: &std::path::Path) -> bool {
        let Ok(webview3) = webview.cast::<ICoreWebView2_3>() else {
            return false;
        };
        unsafe {
            webview3
                .SetVirtualHostNameToFolderMapping(
                    &HSTRING::from(VIRTUAL_HOST),
                    &HSTRING::from(folder.to_string_lossy().as_ref()),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW,
                )
                .is_ok()
        }
    }

    fn set_webview_muted(webview: &ICoreWebView2, muted: bool) {
        if let Ok(webview8) = webview.cast::<ICoreWebView2_8>() {
            unsafe {
                let _ = webview8.SetIsMuted(muted);
            }
        }
    }

    fn execute_script(webview: &ICoreWebView2, script: &str) {
        let handler =
            ExecuteScriptCompletedHandler::create(Box::new(|error_code, _result| error_code));
        unsafe {
            let _ = webview.ExecuteScript(&HSTRING::from(script), &handler);
        }
    }

    fn file_url(path: &std::path::Path) -> String {
        let text = path.to_string_lossy().replace('\\', "/");
        format!("file:///{}", encode_url_path(text.trim_start_matches('/')))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use canvas_core::WallpaperKind;

    #[test]
    fn encode_url_path_escapes_non_ascii() {
        assert_eq!(encode_url_path("index.html"), "index.html");
        assert_eq!(
            encode_url_path("a b/壁纸.html"),
            "a%20b/%E5%A3%81%E7%BA%B8.html"
        );
    }

    #[test]
    fn properties_merge_and_target_fps() {
        let mut item = WallpaperItem {
            kind: WallpaperKind::Web,
            project: serde_json::json!({
                "general": {"properties": {
                    "speed": {"value": 2},
                    "color": {"value": "1 0 0"}
                }}
            }),
            ..Default::default()
        };
        item.scene_properties
            .insert("speed".to_string(), serde_json::json!(5));
        let props: serde_json::Value = serde_json::from_str(&properties_json(&item, 30)).unwrap();
        assert_eq!(props["speed"]["value"], 5);
        assert_eq!(props["color"]["value"], "1 0 0");
        assert_eq!(props["targetfps"]["value"], 30);
    }

    #[test]
    fn scripts_carry_pause_and_fps_hooks() {
        assert!(fps_throttle_script(30).contains("__canvasFpsCap=30"));
        assert!(pause_script(true).contains("__dcPause"));
        assert!(pause_script(true).contains("setPaused"));
        assert!(audio_script(0.5, true).contains("0.5000,true"));
    }

    #[test]
    fn prepare_web_finds_project_root() {
        let root = std::env::temp_dir().join(format!("canvas-web-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("sub")).unwrap();
        std::fs::write(root.join("project.json"), "{}").unwrap();
        std::fs::write(root.join("sub").join("index.html"), "<html/>").unwrap();
        let item = WallpaperItem {
            entry_path: root.join("sub").join("index.html"),
            kind: WallpaperKind::Web,
            ..Default::default()
        };
        let (folder, rel) = prepare_web(&item).unwrap();
        assert_eq!(folder, root);
        assert_eq!(rel, "sub/index.html");
        let _ = std::fs::remove_dir_all(&root);
    }
}
