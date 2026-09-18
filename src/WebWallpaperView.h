#pragma once

#include <QWidget>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#include <WebView2.h>

#include <QJsonObject>

class QLibrary;
class QTcpServer;

class WebWallpaperView : public QWidget {
    Q_OBJECT
public:
    explicit WebWallpaperView(QWidget *parent = nullptr);
    ~WebWallpaperView() override;

    void loadLocalFile(const QString &path, const QJsonObject &project = {});
    void loadUrl(const QUrl &url);
    void reload();
    void setRenderPreferences(int qualityK, int targetFps);
    void setAudioSettings(qreal volume, bool muted);
    void setPaused(bool paused);
    void clear();

signals:
    void loadFailed(const QString &message);
    void loadReady();
    void urlChanged(const QUrl &url);

protected:
    void resizeEvent(QResizeEvent *event) override;

public:
    // Called by the COM completion handlers defined in the implementation.
    void environmentCompleted(HRESULT result, ICoreWebView2Environment *environment, quint64 generation);
    void controllerCompleted(HRESULT result, ICoreWebView2Controller *controller, quint64 generation);
    void navigationStarting(quint64 navigationId, const QString &uri);
    void navigationCompleted(bool succeeded, int errorStatus, quint64 navigationId);

private:
    void createEnvironment();
    bool ensureLocalServer(const QString &folder);
    QJsonObject projectProperties() const;
    QString selectModelResolution(const QString &folder) const;
    void applyProjectProperties();
    void applyAudioSettings();
    void stopPageMedia();
    void createController();
    void releaseWebView();
    void updateBounds();
    void navigatePendingUrl();
    bool hasPendingNavigation() const;

    QLibrary *m_loader = nullptr;
    QTcpServer *m_localServer = nullptr;
    ICoreWebView2Environment *m_environment = nullptr;
    ICoreWebView2Controller *m_controller = nullptr;
    ICoreWebView2 *m_webView = nullptr;
    QString m_pendingPath;
    QUrl m_pendingUrl;
    QJsonObject m_pendingProject;
    QString m_servedFolder;
    QString m_modelResolution;
    int m_requestedQualityK = 2;
    int m_targetFps = 60;
    qreal m_audioVolume = 1.0;
    bool m_audioMuted = false;
    bool m_paused = false;
    bool m_remoteMode = false;
    int m_navigationRetries = 0;
    quint64 m_loadGeneration = 0;
    quint64 m_controllerGeneration = 0;
    bool m_creatingController = false;
    bool m_creatingEnvironment = false;
    quint64 m_activeNavigationId = 0;
    quint64 m_readyGeneration = 0;
    QString m_expectedNavigationUrl;
};
#else
class WebWallpaperView : public QWidget {
    Q_OBJECT
public:
    explicit WebWallpaperView(QWidget *parent = nullptr) : QWidget(parent) {}
    void loadLocalFile(const QString &, const QJsonObject & = {}) {}
    void loadUrl(const QUrl &) {}
    void reload() {}
    void setRenderPreferences(int, int) {}
    void setAudioSettings(qreal, bool) {}
    void setPaused(bool) {}
    void clear() {}
signals:
    void loadFailed(const QString &);
    void loadReady();
    void urlChanged(const QUrl &);
};
#endif
