#pragma once

#include <QPointer>
#include <QString>

class QWidget;

class DesktopHost {
public:
    bool attach(QWidget *wallpaper);
    void rememberSystemWallpaper();
    bool setStaticImage(const QString &path);
    bool restoreSystemWallpaper();
    bool syncAttachedGeometry();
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
