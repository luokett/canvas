#pragma once

#include <QPointer>
#include <QRect>
#include <QString>

class QWidget;

class DesktopHost {
public:
    bool attach(QWidget *wallpaper);
    void rememberSystemWallpaper();
    bool setStaticImage(const QString &path);
    bool restoreSystemWallpaper();
    bool syncAttachedGeometry();
    // 已挂载壁纸窗口在屏幕上的矩形（场景壁纸把全局鼠标坐标换算成 0..1 用）。
    QRect attachedGeometry() const;
    void detach();
    bool isAttached() const;
    bool isCovered() const;
    void *nativeHost() const;

private:
    QPointer<QWidget> m_wallpaper;
#ifdef Q_OS_WIN
    void *m_workerWindow = nullptr;
    void *m_insertAfter = nullptr;
#endif
};
