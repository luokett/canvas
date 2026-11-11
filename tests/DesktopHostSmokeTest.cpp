// 桌面宿主挂载回归测试：模拟 Explorer 重建桌面时把壁纸窗口的原生句柄一起销毁，
// 然后 detach + attach。修复前这里会因为 Qt 侧缓存的死 WId 而失败，
// 表现为用户看到"没有找到 Windows 桌面宿主窗口"。
#include <QApplication>
#include <QWidget>
#include <QDebug>

#include "DesktopHost.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

#ifdef Q_OS_WIN
    QWidget wallpaper;
    wallpaper.setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
    wallpaper.resize(640, 360);

    DesktopHost host;
    if (!host.attach(&wallpaper)) {
        qWarning("initial attach failed");
        return 1;
    }
    const HWND hwnd = reinterpret_cast<HWND>(wallpaper.winId());
    if (!hwnd || !IsWindow(hwnd)) {
        qWarning("no valid native window after initial attach");
        return 2;
    }
    if (host.needsReattach()) {
        qWarning("needsReattach is true right after a successful attach");
        return 5;
    }

    // 模拟 Explorer 重建宿主时把子窗口（壁纸）一起销毁。
    DestroyWindow(hwnd);
    if (!host.needsReattach()) {
        qWarning("needsReattach did not detect the destroyed wallpaper window");
        return 6;
    }
    host.detach();

    const HWND stale = reinterpret_cast<HWND>(wallpaper.winId());
    qInfo() << "stale HWND reproduced after external destroy:" << (!stale || !IsWindow(stale));

    if (!host.attach(&wallpaper)) {
        qWarning("reattach after external HWND destruction failed");
        return 3;
    }
    const HWND reattached = reinterpret_cast<HWND>(wallpaper.winId());
    if (!reattached || !IsWindow(reattached)) {
        qWarning("native window was not recreated on reattach");
        return 4;
    }
    if (host.needsReattach()) {
        qWarning("needsReattach is still true after a successful reattach");
        return 7;
    }
    host.detach();
    qInfo("desktop host reattach after external HWND destruction: OK");
    return 0;
#else
    qInfo("desktop host smoke test is Windows-only");
    return 0;
#endif
}
