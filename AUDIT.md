# Canvas Rust 全面完善审计表（2026-12-17）

对照原 C++（canvas-cpp）功能清单逐项审计。状态：✅ 代码路径完整接通并有自动化验证；⚠️ 代码接通、待 Windows 真机验证；⏸ 主人决定暂缓。

| 功能 | 状态 | 证据 |
|---|---|---|
| 导入图片/视频/网页/scene.pkg/WE项目 | ✅ | core importer import_paths 批量+去重+逐项错误，单测覆盖；前端文件选择/文件夹/拖拽接通 |
| 导入文件夹递归扫描 | ✅ | import_paths 递归+WE目录识别，单测 |
| 壁纸库网格/分类/搜索/预览/删除 | ✅ | 前端重做，缩略图 convertFileSrc+asset protocol，remove_wallpaper 命令 |
| 应用图片/视频(mpv硬解) | ⚠️ | host player hwdec=auto-safe+限帧，真机看 Video Decode 引擎 |
| 应用网页(WebView2) | ⚠️ | host web 表面+限帧脚本+节流，真机验 Runtime |
| 应用场景(scene.pkg) | ⚠️ | 流式解包到缓存+图层提取+渲染页；WE 完整着色器渲染未复刻，如实标注 |
| WorkerW 挂载/多显示器 | ⚠️ | desktop 多屏表面矩形单测，真机验双屏/DPI/Explorer重启 |
| 播放列表轮换 | ✅ | playlist 定时冻结/轮换单测，set_playlist 命令 |
| 任务栏透明/模糊/亚克力 | ⚠️ | host 原生 SetWindowCompositionAttribute + shell-runtime C++ 注入宿主 CI 编译打包，ApplyTaskbarTheme 拉起 CanvasShellHost 推状态 |
| 托盘美化/菜单 | ⚠️ | host tray 菜单含美化开关，真机验 |
| 更新器 | ✅ | core update 查 GitHub releases 版本比较单测，check_update 命令+前端按钮 |
| 创意工坊 | ⏸ | 主人 2026-12-17 决定本轮不做，界面无入口 |
| 界面精美简约线条风 | ⚠️ | 深色玻璃/细线/留白/微动效重做，无死按钮（命令清单与前端调用对齐审计），真机看效果 |
| 旧版假死根因 | ✅ | tauri.conf 未开 withGlobalTauri 致前端走 mock；新版走 __TAURI_INTERNALS__ 真 invoke |

## 开销审计（不牺牲效果）

### 常驻内存
- 面板关闭进程退出，只剩 canvas-host 常驻；host 无界面、无 WebView 常驻（网页壁纸时才创建）。
- scene.pkg 流式解包/按需 seek，不整包载入内存；缩略图懒加载+缓存限额，列表分页渲染。
- 测量：任务管理器看 canvas-host.exe 私有工作集（目标 <30MB 静态壁纸）；面板关闭后确认 canvas-app.exe 进程消失。

### 壁纸 GPU/CPU
- 视频 mpv 硬解直出（hwdec=auto-safe），vf=fps 限帧默认 30；静态图零重绘；全屏/锁屏/电池暂停解码；网页壁纸限帧脚本+隐藏节流；轮换暂停时冻结计时。
- 测量：任务管理器 GPU 引擎 Video Decode 占用、CPU%（1080p 视频目标 CPU <3%）；全屏游戏时确认解码暂停。

## 自动化验证（本机）
- cargo test：canvas-core 25 + canvas-host 23 全过。
- cargo check --target x86_64-pc-windows-msvc：core/host/app 全过。
- 前端 tsc --noEmit strict 过。
- CI release：见 GitHub Actions 运行页，zip 含 host/app/libmpv/shell-runtime 产物与 SHELL-RUNTIME-STATUS.txt。

## 真机未验（主人验收）
WorkerW 挂载、硬解引擎、WebView2 网页壁纸、场景渲染效果、任务栏美化实际效果、双屏/DPI、Explorer 重启恢复、24h 资源增长。
