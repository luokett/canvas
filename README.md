# Canvas — Rust 重写（第一期）

Windows 桌面美化 / 壁纸挂载 app 的 Rust 重写。原 C++/Qt6 版在
[luokett/canvas](https://github.com/luokett/canvas) 的 `main` 分支；
本目录是 `rust-rewrite` 分支的第一期：**降 GPU/CPU 开销 + 高级简约
线条风界面**。`shell-runtime/`（explorer 注入 + WinUI2/XAML 插件）
无 Rust 生态对应物，永久保留 C++，不在本仓库范围内。

## 架构

三进程分工，常驻的只有最轻的那个：

```
┌─────────────────────┐   命名管道 JSON 行协议   ┌──────────────────────┐
│ app/  Tauri 2 界面   │ ───────────────────────▶ │ crates/canvas-host   │
│ 原生 HTML/CSS/TS     │   \\.\pipe\canvas-host   │ 无界面常驻            │
│ 用完可退出           │ ◀─────────────────────── │ WorkerW 挂载          │
└─────────────────────┘   HostEvent 状态事件      │ mpv 硬解播放          │
          │                                       │ 全屏/锁屏/电池暂停     │
          ▼                                       │ 系统托盘              │
┌─────────────────────┐                           └──────────────────────┘
│ crates/canvas-core  │ ◀──────────── 两边共用 ────────────┘
│ 纯逻辑：壁纸包解析   │
│ 导入/媒体库/配置/IPC │
└─────────────────────┘
```

- **canvas-core**：无平台代码，Linux 可测。`pkg` 是 Wallpaper Engine
  `scene.pkg`（PKGV0021）读取器（只读目录、按需 seek 读文件，不整包
  载入内存）；`importer` 识别图片/视频/场景/网页/WE 项目目录；
  `library`/`config` JSON 原子写（.tmp + rename）；`ipc` 是 host 与
  界面之间的命令/事件协议（一行一个 JSON）。
- **canvas-host**：常驻进程。WorkerW 桌面挂载（催生 WorkerW 后选
  面积最大的、沉 HWND_BOTTOM 不盖图标，经验移植自 C++ DesktopHost）；
  视频/图片统一走 libmpv 硬解直出；隐藏消息窗口收锁屏/电源事件，
  1 秒定时器查全屏覆盖（≥90% 判定），全屏/锁屏/电池自动暂停、
  同因恢复；托盘菜单暂停/恢复/打开面板/退出；单实例互斥。
  Windows 代码全部 `cfg(windows)` 隔离，非 Windows 有 stub 自检。
- **app/**：Tauri 2 控制面板。前端原生 HTML/CSS/TypeScript，
  无框架、无 CDN、无外链字体；深色底 + 1px 细线 + 留白的线条风；
  壁纸库网格 + 预览 + 设置页（暂停策略/帧率上限/静音/自启）。
  浏览器直接打开 `app/src/index.html` 有 mock 数据可预览
  （需先 `npx tsc` 生成同目录 JS）。

## 开销优化点（相对 Qt 版）

| 方面 | Qt 版 | Rust 版 |
|---|---|---|
| 常驻进程 | Qt Widgets 全家桶常驻 | host 无 GUI 框架，界面进程按需拉起、用完退出 |
| 视频渲染 | MF/QPainter 帧拷贝合成 | mpv 硬解（hwdec=auto-safe）直出宿主窗口 |
| 帧率 | 跟随源帧率 | 默认上限 30fps（vf=fps 限帧），设置可调 15–60 |
| 暂停 | — | 全屏/锁屏/电池自动暂停解码，事件驱动无忙轮询 |
| 场景包 | 整包索引+按需读 | 同左，且目录解析零拷贝校验 |
| 状态同步 | — | 界面 5s 轮询且页面隐藏即停；host 纯事件驱动 |
| 二进制 | Qt DLL 群 | 单 exe（strip + thin LTO），运行时仅需 libmpv + WebView2（系统自带） |

## 与原 C++ 的对应关系

| C++ | Rust | 状态 |
|---|---|---|
| ScenePackageReader | core::pkg | ✅ 移植 + 测试 |
| WallpaperImporter / Library / Types | core::importer / library / types | ✅ 骨架（缩略图抽帧未做） |
| DesktopHost（WorkerW） | host::desktop | ✅ 移植（含全屏覆盖判定） |
| MfVideoPlayer / WallpaperPlayer | host::player（libmpv） | ✅ 骨架（场景/网页壁纸未接） |
| MainWindow / RoseUi | app/ Tauri 线条风 | ✅ 骨架（网格/预览/设置） |
| WebWallpaperView（WebView2） | — | ⏳ 第二期 |
| WorkshopDownloadService / Market | — | ⏳ 第二期 |
| update/ 更新器 | — | ⏳ 第二期 |
| shell/ 任务栏特效 + ShellPipe | host 侧预留 | ⏳ 第二期（触发保留 C++ shell-runtime） |
| shell-runtime/ explorer 注入 WinUI2 | 保留 C++ | 🚫 不重写 |

## 构建与验证

```sh
# core + host（Linux/macOS 可 check/test，Windows 代码 cfg 隔离）
cargo test -p canvas-core -p canvas-host
cargo run -p canvas-host -- --status     # 非 Windows 自检

# Windows 目标类型检查（无需 Windows 机器）
rustup target add x86_64-pc-windows-msvc
cargo check -p canvas-core -p canvas-host -p canvas-app \
    --target x86_64-pc-windows-msvc

# 前端
cd app && npm install && npm run typecheck && npx tsc

# Windows 真机完整构建（需 MSVC + libmpv 开发库 + WebView2 运行时）
cargo build --release -p canvas-host
cd app && npm run build                  # Tauri 打包 nsis
```

运行时依赖（Windows）：`libmpv-2.dll` 与 host exe 同目录；
WebView2 Runtime（Win10/11 多数自带，Tauri 安装包可引导）。

## 未完成清单（第二期）

- [ ] WebView2 网页壁纸宿主（限帧/后台节流/音频策略）
- [ ] Wallpaper Engine 场景壁纸渲染（scene.json 解析 + 属性面板）
- [ ] 视频缩略图抽帧、壁纸预览图生成
- [ ] Steam 创意工坊下载与市场页
- [ ] 应用更新器（UpdateChecker/AppUpdater 对应物）
- [ ] 任务栏特效触发（经现有 ShellPipe 调 C++ shell-runtime）
- [ ] 双屏/混合 DPI 每屏独立壁纸、Explorer 重启自动 re-attach 回归
- [ ] 开机自启注册表写入、安装包签名
- [ ] Windows 真机验收：24h 句柄/显存不增长、睡眠恢复、强杀清理

## 验收状态（第一期，2026-12-17）

- ✅ `cargo test`：core 15 + host 3 全过（Linux）
- ✅ `cargo check --target x86_64-pc-windows-msvc`：core/host 通过
- ✅ 前端 `tsc --noEmit` strict 通过，编译产物 node --check 通过
- ✅ Tauri app Windows target check 通过（需 llvm-rc 在 PATH）；真机运行待主人 Windows 验收
