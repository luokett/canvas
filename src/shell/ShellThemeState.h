#pragma once

#include <cstdint>

// 任务栏 / Shell 外观状态。只放定长整数：同一份结构体将来要能穿过
// CanvasShellHost -> 插件 DLL 的边界（见 AGENT_HANDOFF_ZENDESKTOP.md 第六节），
// 所以这里不出现 Qt 类型、STL 容器或句柄。
constexpr uint32_t kShellThemeStateVersion = 1;

enum class ShellTaskbarMode : uint32_t {
    System = 0,   // 不接管任务栏，交给 Windows 默认绘制
    Clear = 1,    // 全透明
    Blur = 2,     // 传统 DWM 模糊
    Acrylic = 3,  // 亚克力（带染色）
};

struct ShellThemeState {
    uint32_t version = kShellThemeStateVersion;
    uint32_t enabled = 0;
    uint32_t mode = static_cast<uint32_t>(ShellTaskbarMode::System);
    // 着色用 ABGR（ACCENT_POLICY.gradientColor 的排布），与透明度分开存放。
    uint32_t tintColorAbgr = 0x0026354Du;
    uint32_t tintOpacity = 96;  // 0..255
};

// 目标任务栏的探测与应用结果，供日志、状态栏和冒烟测试判定。
struct ShellTaskbarReport {
    uint32_t primaryFound = 0;
    uint32_t secondaryFound = 0;
    uint32_t applied = 0;
    uint32_t xamlSurfaces = 0;  // 任务栏内承载 XAML 内容的子窗口数量
    uint32_t win32Error = 0;
    uint32_t windowsBuild = 0;
    uint32_t apiAvailable = 0;  // user32!SetWindowCompositionAttribute 是否存在
};
