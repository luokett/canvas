#pragma once

#include "ShellThemeState.h"

// 任务栏外观的最小视觉核心：只做 Windows 已完成文档化的窗口合成属性设置，
// 不注入、不 Hook、不依赖 Qt。同一份实现将来可以直接被 CanvasShellHost 下的
// 注入插件复用（见 AGENT_HANDOFF_ZENDESKTOP.md 第十二节第 2 步）。
namespace shell {

// user32!SetWindowCompositionAttribute 是否可用（动态解析，缺失时整体降级）。
bool taskbarEffectsApiAvailable();

// 应用状态。state.enabled == 0 或 mode == System 时等价于恢复默认外观。
ShellTaskbarReport applyTaskbarTheme(const ShellThemeState &state);

// 恢复所有被本进程改过的任务栏。退出、关闭开关、安全模式统一走这里。
void restoreAllTaskbars();

const wchar_t *taskbarModeName(ShellTaskbarMode mode);

}  // namespace shell
