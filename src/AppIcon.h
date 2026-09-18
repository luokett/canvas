#pragma once

#include <QIcon>
#include <QList>

class QPainter;

// 应用图标的几何形状只在这里定义一次：
//  - 运行时图标（窗口、任务栏、托盘、界面品牌位）走 AppIcon::icon()；
//  - exe 资源 / 桌面快捷方式图标是 src/icons/desktop-canvas.ico，
//    由 tools/GenerateAppIcon.cpp 用同一份绘制代码生成。
// 这样改设计时不会出现"界面里是新的、桌面快捷方式还是旧的"。
namespace AppIcon {

// Windows 图标常用的尺寸档位。
QList<int> sizes();

// 在边长为 size 的正方形画布内绘制图标，画布需自行清空为透明。
void paint(QPainter &painter, qreal size);

// 带 1x/2x/3x 倍率的运行时图标，供高分屏使用。
QIcon icon();

} // namespace AppIcon
