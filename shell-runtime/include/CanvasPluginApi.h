#pragma once

#include <stdint.h>

// Canvas Shell 插件 ABI v1。
//
// 边界规则（见 AGENT_HANDOFF_ZENDESKTOP.md 第六节）：
//   - 只跨 DLL 传定长整数、裸指针和 wchar_t 字符串；
//   - 不传 Qt 类型、QString、QWidget、STL 容器、异常；
//   - 每个结构体第一个字段是 size，接收方据此判断版本兼容；
//   - 所有导出函数都可能从宿主的工作线程调用，实现方必须自己保证线程安全，
//     不允许阻塞超过 5 秒（宿主会超时并放弃加载/卸载）。
#ifdef __cplusplus
extern "C" {
#endif

#define CANVAS_PLUGIN_ABI_VERSION 1u

// 与 Desktop Canvas 主程序的 ShellTaskbarMode 数值保持一致。
typedef enum CanvasTaskbarMode {
    CanvasTaskbarModeSystem = 0,
    CanvasTaskbarModeClear = 1,
    CanvasTaskbarModeBlur = 2,
    CanvasTaskbarModeAcrylic = 3,
} CanvasTaskbarMode;

typedef struct CanvasThemeState {
    uint32_t size;  // 生产者填 sizeof(CanvasThemeState)
    uint32_t version;
    uint32_t enabled;
    uint32_t mode;             // CanvasTaskbarMode
    uint32_t tintColorAbgr;    // ABGR，与 ACCENT_POLICY.gradientColor 低 24 位一致
    uint32_t tintOpacity;      // 0..255
    uint32_t wallpaperCovered; // 桌面被全屏窗口遮挡（低负载模式的提示）
    // 溢出面板（“显示隐藏的图标”）自己的模式，**与任务栏模式解耦**（用户建议）。
    // 0 = 系统默认（不碰面板），2 = 玻璃。旧宿主不填这个字段时为 0。
    uint32_t overflowMode;
} CanvasThemeState;

// 宿主提供给插件的回调。插件只读，不得保存包体以外的指针。
typedef struct CanvasPluginApi {
    uint32_t size;  // 宿主填 sizeof(CanvasPluginApi)
    uint32_t version;
    // level: 0=info 1=warning 2=error，message 为 UTF-16，宿主负责落盘。
    void (*log)(uint32_t level, const wchar_t *message);
    // 读取当前主题状态，成功返回 1。
    uint32_t (*readThemeState)(CanvasThemeState *state);
    // 插件主动要求恢复系统默认外观（例如检测到宿主已退出）。
    void (*requestRestore)(void);
} CanvasPluginApi;

// ---- 插件必须导出的函数 ----
// ABI 版本，宿主先调用它再决定是否继续。
uint32_t CanvasPluginAbiVersion(void);
// 初始化。api 指针只在本次调用及其后的 ApplyTheme 调用期间有效。
// 成功返回 1；返回 0 时宿主不会继续使用该插件。
int CanvasPluginInit(const CanvasPluginApi *api);
// 应用主题。成功返回 1。
int CanvasPluginApplyTheme(const CanvasThemeState *state);
// 卸载前调用：恢复外观、停止线程、释放资源。允许重复调用。
void CanvasPluginShutdown(void);

#ifdef __cplusplus
}
#endif
