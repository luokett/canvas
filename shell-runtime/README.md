# shell-runtime — 任务栏 / 托盘 / 开始菜单美化（C++，永久保留）

Rust 重写第一期验收时发现任务栏托盘美化没了：这部分在原 C++ 版里
由独立的 shell-runtime 承担（explorer 注入 + XAML 诊断 TAP），
Rust 侧没有对应实现，也没有把二进制带进发布包。本目录把原仓
（luokett/canvas `main` 分支）`shell-runtime/` 源码原样接回本仓，
CI 在 windows-latest 上用 MSVC 编译并打进发布 zip。

## 组件

| 产物 | 源码 | 作用 |
|---|---|---|
| `CanvasShellHost.exe`（zip 里另有同内容别名 `canvas-shell-host.exe`） | `host/CanvasShellHost.cpp` + `common/ShellPipe.*` | 命令行宿主：校验目标进程后用 `LoadLibraryW` 远程注入插件 DLL，经命名管道下发主题状态 / 恢复 / 卸载；另有 `--window-effect` 普通窗口（资源管理器窗口）磨砂模式，不注入 |
| `CanvasXamlPlugin.dll` | `xaml-plugin/CanvasXamlPlugin.cpp` | 真正的美化载体：注入 explorer / 开始菜单进程，作为 XAML 诊断 TAP 拿到 `IVisualTreeService3`，改任务栏、系统托盘、溢出面板、开始菜单的 XAML 样式（液态玻璃模糊/染色）。依赖 Windows SDK 的 C++/WinRT 投影（`winrt/Windows.UI.Xaml.h` 等）+ `xamlOM.h`，**不需要 WinUI 2 / WinAppSDK** |
| `CanvasExplorerProbe.dll` | `plugins/explorer-probe/CanvasExplorerProbe.cpp` | 最小探针插件：验证注入 + 管道通路，宿主 `--dll` 的默认值 |
| `canvas_injection_sleeper.exe` | `sleeper/CanvasSleeper.cpp` | 注入测试目标进程，诊断用，**不进发布 zip**（CI 只编译验证） |
| （不构建） | `client-reference/` | 原仓 `src/shell/` 五个文件原样副本：Qt 侧 `ShellHostClient`（找宿主/插件、按目标进程注入、推状态、Explorer 重启看护、插件 DLL 指纹副本防占用）+ `ShellTaskbarEffects` + `ShellThemeState`。Rust 侧触发逻辑照它重写，不要直接编译（依赖 Qt） |

插件 ABI 见 `include/CanvasPluginApi.h`（C ABI，定长整数 + 裸指针，
不跨 DLL 传 STL/Qt 类型）。宿主↔插件管道名由
`用户 SID + 会话 ID + 目标 PID` 推导（`common/ShellPipe.h`），
插件做服务端、宿主做客户端，管道存在即插件在运行。

## 构建

Windows + MSVC（VS 2022 / windows-latest 自带 Windows SDK 即可，
无第三方依赖、无 NuGet）：

```powershell
# 宿主 + 探针 + sleeper（必须编过，CI 阻断项）
cmake -S shell-runtime -B build-shell -A x64 -DCANVAS_BUILD_XAML_PLUGIN=OFF
cmake --build build-shell --config Release

# XAML 插件（CI 里是可选步骤，编不过不阻断主发布，见下）
cmake -S shell-runtime/xaml-plugin -B build-xaml -A x64
cmake --build build-xaml --config Release

# 本地也可以一次编完四个目标：
cmake -S shell-runtime -B build-shell -A x64   # CANVAS_BUILD_XAML_PLUGIN 默认 ON
cmake --build build-shell --config Release
```

全部目标 `/MT` 静态运行库：插件要注入 explorer.exe，目标进程里
没有可依赖的运行库 DLL；zip 里因此不需要 VC redist。

### 没带进来的：`xaml-plugin/winui2proj/`

原仓该目录有 24 个 cppwinrt 生成的 `Microsoft.UI.Xaml.*`（WinUI 2）
投影头，共约 5.6 MB。核查结论：**没有任何源码 include 它们**
（`CanvasXamlPlugin.cpp` 用的是系统 XAML 的 `Windows.UI.Xaml.*`
SDK 投影，任务栏本身就是系统 XAML），`xaml-plugin/CMakeLists.txt`
也没有把该目录加进 include 路径——是早期探索 WinUI 2 时的残留。
故不复制进本仓。若将来真需要 WinUI 2 投影，用 cppwinrt 从
Microsoft.UI.Xaml NuGet 包的 `Microsoft.UI.Xaml.winmd` 重新生成，
不要把生成头 vendoring 进仓库。

## CI 打包（.github/workflows/release.yml）

- `Build shell-runtime` 步骤（阻断）：编宿主/探针/sleeper，
  校验产物存在 + 探针 DLL 导出 `CanvasPluginInit` 等 ABI 符号。
- `Build xaml-plugin` 步骤（`continue-on-error`，可选）：编
  `CanvasXamlPlugin.dll` 并校验导出
  （`CanvasPluginInit` / `DllGetClassObject` / `DllCanUnloadNow` 等）。
  编不过时主发布照常出 zip，但 zip 里会带 `SHELL-RUNTIME-STATUS.txt`
  明说 XAML 插件缺失、任务栏美化不可用，Actions 里也有
  `::warning::` 标注——**不允许再出现"zip 出了但美化悄悄没了"**。
- zip 根目录新增：`CanvasShellHost.exe`、`canvas-shell-host.exe`
  （同一文件的别名副本：原 Qt 客户端按前者找，Rust 侧约定后者，
  两个名字都留，触发代码用哪个都行）、`CanvasExplorerProbe.dll`、
  `CanvasXamlPlugin.dll`（编过时）、`AUDIT.md`（本目录审计记录）、
  `SHELL-RUNTIME-README.md`（本文件）、`SHELL-RUNTIME-STATUS.txt`
  （本次构建的 shell 组件清单与 xaml 插件是否包含）。
  原有 `canvas-host.exe` / `canvas-app.exe` / `libmpv-2.dll` /
  `README.md` 不变。四个二进制必须与主程序同目录（插件 DLL 还会被
  目标进程长期占用，触发侧应学 Qt 客户端做指纹副本再注入，
  见 `client-reference/CanvasShellHostClient.cpp` 的 `stagePluginCopy`）。

## 运行时触发（Rust 侧待接，照 Qt 客户端的打法）

二进制进 zip 只是第一步；不调用宿主，任务栏不会自己变。原版流程：

```powershell
# 1) 注入（每个目标进程一份插件实例；explorer=任务栏+托盘，
#    StartMenuExperienceHost=开始菜单）
CanvasShellHost.exe --target explorer.exe --allow-any-path --inject --dll <插件DLL绝对路径>
CanvasShellHost.exe --target StartMenuExperienceHost.exe --allow-any-path --inject --dll <插件DLL绝对路径>

# 2) 推主题状态（mode: 0=系统默认 1=全透明 2=模糊 3=亚克力；
#    opacity/tint 随亮暗色取，overflow=溢出面板独立模式）
CanvasShellHost.exe --target explorer.exe --allow-any-path --state "enabled=1;mode=2;opacity=24;tint=2105376;overflow=2"

# 状态查询 / 恢复默认 / 卸载
CanvasShellHost.exe --target explorer.exe --status
CanvasShellHost.exe --target explorer.exe --restore
CanvasShellHost.exe --target explorer.exe --unload
```

注意点（都来自 Qt 客户端的实测注释，见 `client-reference/`）：

- 注入后插件管道要等一会儿才建好，状态要延迟补推两次
  （explorer 1.2s/2.4s，其它目标 0.6s/1.2s），丢一次状态就表现为
  "注入成功但界面没变化"。
- Explorer 重启后要重新注入（原版有看护定时器轮询目标 PID 变化；
  刚重启时 XAML 未就绪，过早注入会拿到死连接，要等几秒）。
- 插件 DLL 被 explorer 占用时覆盖原文件会失败：按
  "大小+修改时间"指纹复制到 `%LOCALAPPDATA%\DesktopCanvas\shell\`
  再注入那份副本。
- 宿主日志：`%LOCALAPPDATA%\DesktopCanvas\shell-host.log`。
