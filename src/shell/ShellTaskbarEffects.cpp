#include "ShellTaskbarEffects.h"

#ifdef _WIN32

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <cwchar>
#include <utility>
#include <vector>

namespace {

// SetWindowCompositionAttribute 是未公开但长期稳定的合成入口，动态解析，
// 未来版本移除时整个功能安静降级而不影响壁纸播放。
enum AccentState : DWORD {
    kAccentDisabled = 0,
    kAccentTransparentGradient = 2,
    kAccentBlurBehind = 3,
    kAccentAcrylicBlurBehind = 4,
};

constexpr int kWcaAccentPolicy = 19;

struct AccentPolicy {
    DWORD state;
    DWORD flags;
    DWORD gradientColor;
    DWORD animationId;
};

struct WindowCompositionAttributeData {
    int attribute;
    void *data;
    SIZE_T sizeOfData;
};

using SetWindowCompositionAttributeFn = BOOL(WINAPI *)(HWND, WindowCompositionAttributeData *);

// Win11 任务栏自己带 DWM 系统背景（Mica/Acrylic）。不清掉它，accent policy
// 会被盖住，所以接管时改成 DWMSBT_NONE，并在恢复时写回原值。
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr DWORD kDwmsbtNone = 1;

struct BackdropEntry {
    HWND window = nullptr;
    DWORD backdrop = kDwmsbtNone;
    DWORD backdropRead = 0;  // 0 表示没读到过原值，恢复时不做写回
};

std::vector<BackdropEntry> &backdropEntries()
{
    static std::vector<BackdropEntry> entries;
    return entries;
}

SetWindowCompositionAttributeFn compositionSetter()
{
    static SetWindowCompositionAttributeFn setter = [] {
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32
            ? reinterpret_cast<SetWindowCompositionAttributeFn>(
                  GetProcAddress(user32, "SetWindowCompositionAttribute"))
            : nullptr;
    }();
    return setter;
}

DWORD windowsBuildNumber()
{
    struct OsVersionInfo {
        DWORD size;
        DWORD major;
        DWORD minor;
        DWORD build;
        DWORD platformId;
        wchar_t servicePack[128];
    };
    using RtlGetVersionFn = LONG(WINAPI *)(OsVersionInfo *);
    static const DWORD build = []() -> DWORD {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto rtlGetVersion = ntdll
            ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))
            : nullptr;
        OsVersionInfo info{};
        info.size = sizeof(info);
        if (rtlGetVersion && rtlGetVersion(&info) == 0) return info.build;
        return 0;
    }();
    return build;
}

bool sameWindowClass(HWND window, const wchar_t *expected)
{
    wchar_t className[64] = {};
    if (!window || !GetClassNameW(window, className, static_cast<int>(std::size(className)))) {
        return false;
    }
    return wcscmp(className, expected) == 0;
}

BOOL CALLBACK collectSecondaryTaskbar(HWND window, LPARAM parameter)
{
    if (!sameWindowClass(window, L"Shell_SecondaryTrayWnd")) return TRUE;
    auto *targets = reinterpret_cast<std::vector<HWND> *>(parameter);
    targets->push_back(window);
    return TRUE;
}

// Win11 任务栏的可见背景由 XAML 绘制，accent policy 必须同时打在
// Shell_TrayWnd 和承载 XAML 的子窗口上，否则任务栏外观完全不变。
// build 26200 实测结构（Shell_TrayWnd 子窗口）：
//   Windows.UI.Composition.DesktopWindowContentBridge "DesktopWindowXamlSource"
//   Windows.UI.Core.CoreWindow                     "DesktopWindowXamlSource"
// TranslucentTB 的 taskbarattributeworker 用的是同一组目标。
constexpr wchar_t kXamlBridgeClass[] = L"Windows.UI.Composition.DesktopWindowContentBridge";
constexpr wchar_t kXamlIslandClass[] = L"Windows.UI.Core.CoreWindow";
constexpr wchar_t kXamlHostTitle[] = L"DesktopWindowXamlSource";

bool hasTitle(HWND window, const wchar_t *expected)
{
    wchar_t title[64] = {};
    GetWindowTextW(window, title, static_cast<int>(std::size(title)));
    return wcscmp(title, expected) == 0;
}

void collectXamlSurfaces(HWND parent, std::vector<HWND> *found)
{
    HWND current = nullptr;
    while ((current = FindWindowExW(parent, current, nullptr, nullptr)) != nullptr) {
        if (sameWindowClass(current, kXamlBridgeClass)) {
            found->push_back(current);
        } else if (sameWindowClass(current, kXamlIslandClass) && hasTitle(current, kXamlHostTitle)) {
            found->push_back(current);
        }
        collectXamlSurfaces(current, found);
    }
}

// 需要施加同一份 accent 的窗口：任务栏本体 + 承载 XAML 内容的子窗口。
std::vector<HWND> accentWindows(HWND taskbar, uint32_t *xamlSurfaceCount = nullptr)
{
    std::vector<HWND> windows{taskbar};
    std::vector<HWND> surfaces;
    collectXamlSurfaces(taskbar, &surfaces);
    windows.insert(windows.end(), surfaces.begin(), surfaces.end());
    if (xamlSurfaceCount) *xamlSurfaceCount = static_cast<uint32_t>(surfaces.size());
    return windows;
}

std::vector<HWND> taskbarWindows()
{
    std::vector<HWND> targets;
    if (const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) targets.push_back(primary);
    // 每台显示器的副任务栏都是独立的顶层窗口，逐屏枚举而不是只看主屏。
    EnumWindows(collectSecondaryTaskbar, reinterpret_cast<LPARAM>(&targets));
    targets.erase(std::remove(targets.begin(), targets.end(), nullptr), targets.end());
    return targets;
}

BackdropEntry *backdropEntryFor(HWND window)
{
    auto &entries = backdropEntries();
    for (BackdropEntry &entry : entries) {
        if (entry.window == window) return &entry;
    }

    BackdropEntry entry;
    entry.window = window;
    DWORD backdrop = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, kDwmwaSystemBackdropType,
                                        &backdrop, sizeof(backdrop)))) {
        entry.backdrop = backdrop;
        entry.backdropRead = 1;
    }
    entries.push_back(entry);
    return &entries.back();
}

AccentState accentStateFor(ShellTaskbarMode mode)
{
    switch (mode) {
    case ShellTaskbarMode::Clear: return kAccentTransparentGradient;
    case ShellTaskbarMode::Blur: return kAccentBlurBehind;
    case ShellTaskbarMode::Acrylic: return kAccentAcrylicBlurBehind;
    case ShellTaskbarMode::System: break;
    }
    return kAccentDisabled;
}

// TranslucentTB 的做法：旧式透明/模糊用 flags=2，亚克力用 flags=0，
// Win11 对错误的组合会静默忽略。
DWORD accentFlagsFor(ShellTaskbarMode mode)
{
    return mode == ShellTaskbarMode::Acrylic ? 0u : 2u;
}

bool applyAccent(HWND window, const ShellThemeState &state)
{
    const auto setter = compositionSetter();
    if (!setter) return false;

    const auto mode = static_cast<ShellTaskbarMode>(state.mode);
    const bool restoring = !state.enabled || mode == ShellTaskbarMode::System;
    AccentPolicy policy{};
    policy.state = restoring ? kAccentDisabled : accentStateFor(mode);
    policy.flags = restoring ? 0u : accentFlagsFor(mode);
    policy.gradientColor = restoring
        ? 0u
        : ((state.tintOpacity & 0xFFu) << 24) | (state.tintColorAbgr & 0x00FFFFFFu);

    WindowCompositionAttributeData data{kWcaAccentPolicy, &policy, sizeof(policy)};
    return setter(window, &data) != FALSE;
}

void setBackdrop(HWND window, DWORD type)
{
    DwmSetWindowAttribute(window, kDwmwaSystemBackdropType, &type, sizeof(type));
}

}  // namespace

namespace shell {

bool taskbarEffectsApiAvailable()
{
    return compositionSetter() != nullptr;
}

ShellTaskbarReport applyTaskbarTheme(const ShellThemeState &state)
{
    ShellTaskbarReport report;
    report.windowsBuild = windowsBuildNumber();
    report.apiAvailable = taskbarEffectsApiAvailable() ? 1u : 0u;

    const std::vector<HWND> targets = taskbarWindows();
    for (HWND window : targets) {
        if (sameWindowClass(window, L"Shell_TrayWnd")) ++report.primaryFound;
        else ++report.secondaryFound;
    }

    const auto mode = static_cast<ShellTaskbarMode>(state.mode);
    const bool restoring = !state.enabled || mode == ShellTaskbarMode::System;

    if (restoring) {
        // 恢复本进程改过的任务栏，包括 Explorer 重启后已经失效的旧句柄。
        auto &entries = backdropEntries();
        std::vector<HWND> restoreTargets = targets;
        for (const BackdropEntry &entry : entries) {
            if (!IsWindow(entry.window)) continue;
            if (entry.backdropRead) setBackdrop(entry.window, entry.backdrop);
            restoreTargets.push_back(entry.window);
        }
        for (HWND taskbar : restoreTargets) {
            uint32_t surfaces = 0;
            for (HWND window : accentWindows(taskbar, &surfaces)) {
                if (applyAccent(window, state)) ++report.applied;
            }
            report.xamlSurfaces += surfaces;
        }
        entries.clear();
        if (!report.apiAvailable) report.win32Error = ERROR_CALL_NOT_IMPLEMENTED;
        return report;
    }

    if (!report.apiAvailable) {
        report.win32Error = ERROR_CALL_NOT_IMPLEMENTED;
        return report;
    }

    for (HWND taskbar : targets) {
        // 首次接管前记下原始系统背景，退出时按原值写回。
        backdropEntryFor(taskbar);
        setBackdrop(taskbar, kDwmsbtNone);
        uint32_t surfaces = 0;
        for (HWND window : accentWindows(taskbar, &surfaces)) {
            if (applyAccent(window, state)) ++report.applied;
        }
        report.xamlSurfaces += surfaces;
    }
    if (report.applied == 0) report.win32Error = GetLastError();
    return report;
}

void restoreAllTaskbars()
{
    ShellThemeState state;
    state.enabled = 0;
    state.mode = static_cast<uint32_t>(ShellTaskbarMode::System);
    applyTaskbarTheme(state);
}

const wchar_t *taskbarModeName(ShellTaskbarMode mode)
{
    switch (mode) {
    case ShellTaskbarMode::Clear: return L"clear";
    case ShellTaskbarMode::Blur: return L"blur";
    case ShellTaskbarMode::Acrylic: return L"acrylic";
    case ShellTaskbarMode::System: return L"system";
    }
    return L"unknown";
}

}  // namespace shell

#endif  // _WIN32
