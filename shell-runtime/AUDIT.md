# shell-runtime 接回审计（2026-12-17）

背景：主人验收 Rust 版发布包，发现任务栏托盘美化没了。根因：
第一期只重写了壁纸 host + Tauri 界面，shell-runtime（explorer
注入 + XAML 插件）既没进本仓、CI 也没编译打包，zip 里只有
`canvas-host.exe` / `canvas-app.exe` / `libmpv-2.dll` / `README.md`。
本文件记录这次接回的核查结论；构建与触发方式见同目录 `README.md`。

## 复制清单（与原仓逐字节一致，`cmp` 校验通过）

源：`~/workspace/canvas-cpp`（luokett/canvas `main`，HEAD `cc6bef5`
"chore(release): 发布版本 1.2.3"，工作区干净）。

| 本仓路径 | 行数 | 说明 |
|---|---|---|
| `shell-runtime/host/CanvasShellHost.cpp` | 563 | 命令行注入宿主（`wmain`，`--inject/--status/--state/--restore/--unload/--window-effect`） |
| `shell-runtime/common/ShellPipe.cpp` / `.h` | 229 / 45 | 宿主↔插件命名管道（SID+会话+PID 推导名，ACL 限当前用户） |
| `shell-runtime/include/CanvasPluginApi.h` | 65 | 插件 C ABI v1 |
| `shell-runtime/plugins/explorer-probe/CanvasExplorerProbe.cpp` | 265 | 最小探针插件（`__declspec(dllexport)` 导出 ABI） |
| `shell-runtime/sleeper/CanvasSleeper.cpp` | 18 | 注入测试目标进程 |
| `shell-runtime/xaml-plugin/CanvasXamlPlugin.cpp` | 3528 | 任务栏/托盘/溢出面板/开始菜单 XAML 美化本体 |
| `shell-runtime/xaml-plugin/CMakeLists.txt` | 56 | 原样保留（MSVC、`/MT`、`/EXPORT:` 导出表） |
| `shell-runtime/client-reference/`（5 文件） | 1001 | 原仓 `src/shell/` 原样副本（Qt 客户端 + 任务栏特效 + 主题状态），仅作 Rust 触发重写的参照，不参与构建 |

新增（本仓原创，非复制）：`shell-runtime/CMakeLists.txt`（顶层构建：
宿主/探针/sleeper + 可选 xaml 子目录）、`shell-runtime/README.md`、
本文件。改动范围仅 `shell-runtime/` 与 `.github/workflows/release.yml`。

## 排除项：`xaml-plugin/winui2proj/winrt/`（24 文件，约 5.6 MB）

cppwinrt 生成的 `Microsoft.UI.Xaml.*`（WinUI 2）投影头。
核查：全仓 grep 无任何 `#include` 引用该目录，
`xaml-plugin/CMakeLists.txt` 也未将其加入 include 路径；
`CanvasXamlPlugin.cpp` 实际 include 的是 Windows SDK 自带的
系统 XAML 投影（`winrt/Windows.UI.Xaml.h` 等）+ `xamlOM.h`，
源码注释亦明说"任务栏用的是系统 XAML，不需要 WinAppSDK"。
结论：早期探索残留，可由 cppwinrt 从 WinUI 2 NuGet 的
`Microsoft.UI.Xaml.winmd` 重新生成，不 vendoring 进本仓。
这也意味着 xaml-plugin 在 CI 上**不需要 NuGet 还原**，
windows-latest 的 VS 2022 + Windows SDK 理论上可直接编
（原仓注释提到该 CMakeLists 在本机 VS 生成器下构建过）。

## MSVC 兼容性核查（原仓宿主/探针是 MinGW 构建）

- 入口 `wmain`、探针 `__declspec(dllexport)`、无 `__attribute__` /
  typeof / VLA 等 GNU 习语；`_wcsicmp`、`_wtoi`、`fwprintf %ls`
  MSVC 均支持。
- 链接库：宿主 `user32+advapi32`（`EnumWindows`、管道 ACL 的
  `ConvertStringSecurityDescriptor...`/`GetTokenInformation`），
  探针 `advapi32`（经 ShellPipe），sleeper 仅 kernel32；
  与原仓 CMake 链接表一致，MSVC 默认库补 kernel32。
- 源码含中文注释/字符串：顶层 CMake 给 MSVC 加 `/utf-8`。
- 运行库：原仓靠 MinGW `-static` 让注入 DLL 自带运行库；
  本仓顶层 CMake 设 `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`
  （`/MT`），与 xaml-plugin 原有 `/MT` 一致，zip 不需 VC redist。
- 未在本地验证编译：本机是 Linux，无 MSVC/Windows SDK；
  顶层 CMake 在非 Windows 上 configure 为无目标（已本地验证
  configure 通过）。真实编译结果以 CI 为准。

## CI 改动（release.yml）

- 新增阻断步骤 `Build shell-runtime`：CMake（VS 生成器，`-A x64`，
  `CANVAS_BUILD_XAML_PLUGIN=OFF`）编宿主/探针/sleeper，校验三个
  产物存在，并用 `dumpbin /exports` 校验探针 DLL 导出
  `CanvasPluginAbiVersion/Init/ApplyTheme/Shutdown`。
- 新增可选步骤 `Build xaml-plugin`（`continue-on-error: true`）：
  独立 CMake 构建 `CanvasXamlPlugin.dll`，校验导出含
  `CanvasPluginInit`、`DllGetClassObject`、`DllCanUnloadNow`。
  失败不阻断主发布（按任务要求隔离），但打包步骤会生成
  `SHELL-RUNTIME-STATUS.txt` 如实标注缺失并发出 `::warning::`。
- 打包步骤在原有四件（host/app/libmpv/README）之外加入：
  `CanvasShellHost.exe` + `canvas-shell-host.exe`（别名副本）、
  `CanvasExplorerProbe.dll`、`CanvasXamlPlugin.dll`（编过时）、
  `AUDIT.md`、`SHELL-RUNTIME-README.md`、`SHELL-RUNTIME-STATUS.txt`。
  sleeper 不进 zip（诊断工具，原发布包也不含）。
- 原有步骤（libmpv 下载、`mpv.lib` 生成、cargo 构建、前端 tsc）
  未改动。

## 仍未接通 / 风险（如实标注）

1. **Rust 侧触发未接**：zip 里有二进制不等于美化生效。canvas-host /
   app 目前没有任何调用 `CanvasShellHost.exe` 的代码（本任务范围
   只含 `shell-runtime/` 与 CI）。触发逻辑需照
   `client-reference/CanvasShellHostClient.cpp` 重写：目标进程
   explorer + StartMenuExperienceHost、注入后延迟补推状态、
   Explorer 重启看护重注、插件 DLL 指纹副本、模式/透明度/染色
   设置项。在此之前可手动按 README 的命令验证美化本体。
2. **xaml-plugin CI 编译未实测**：依据是"原仓在本机 VS 生成器下
   编过 + 只依赖 SDK 投影"，但 windows-latest 的 SDK 版本
   （10.0.26100）与原机是否一致、`/W4 /permissive-` 下是否有
   新警告变错误（未设 `/WX`，警告不阻断），都要等第一次 CI。
   若失败，zip 的 `SHELL-RUNTIME-STATUS.txt` 会明说，修法是看
   该步骤日志对症处理，不要把可选步骤改成静默跳过。
3. **宿主/探针首次改 MSVC 构建**：源码习语核查无碍，但同样以
   第一次 CI 为准；该步骤是阻断项，编不过 CI 会红，不会出
   缺组件的 zip（xaml 除外，见上）。
4. 注入类工具的固有风险不变：杀软可能拦截远程注入、Explorer
   更新可能改 XAML 树结构使样式失效——与原版相同，非本次引入。
