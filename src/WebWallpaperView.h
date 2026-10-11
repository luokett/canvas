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

    // WebView2 user-data 目录名（webview2/<name>）。必须固定且同一时刻唯一，
    // 否则每次 new 视图都会新建一份完整 profile 且从不回收。
    void setProfileName(const QString &name);

    void loadLocalFile(const QString &path, const QJsonObject &project = {});
    void loadUrl(const QUrl &url);
    // 场景壁纸（Wallpaper Engine scene.pkg）：内部搭一个 WebWallGL 宿主页，
    // pkgDir 是包含 scene.pkg 的目录（用本地 HTTP 服务喂给库）。
    void loadScene(const QString &pkgDir);
    // 重新挂载场景（窗口被拖动/遮挡后 WebView2 不会自己恢复呈现）。
    void reloadScene(const QString &pkgDir);
    // 场景实例指针（场景壁纸才有效）：宿主页面里 pushPointer 用。
    void pushScenePointer(qreal u, qreal v, int buttons);
    // 网页壁纸的指针：桌面层收不到鼠标事件，这里在页面内合成真实 DOM 鼠标事件
    // （mousemove/mousedown/mouseup），让网页壁纸的点击、悬停效果也能用。
    // u/v 是相对壁纸区域的 0..1 归一化坐标，buttons 沿用 Qt::MouseButton 位掩码。
    void pushWebPointer(qreal u, qreal v, int buttons);
    void reload();
    // 重新加载当前本地页面。直接 Navigate 同一个地址经常不会触发导航事件
    // （于是等不到 loadReady、页面也不刷新），所以先退到空白页再导航回来。
    void reloadPage(const QString &path, const QJsonObject &project);
    void setRenderPreferences(int qualityK, int targetFps);
    void setAudioSettings(qreal volume, bool muted);
    // 音频总开关，独立于 setAudioSettings 的 muted：预览和桌面同时加载同一个网页
    // 壁纸时，关掉其中一路（通常关预览），避免两路音频一前一后地互相干扰。
    void setAudioActive(bool active);
    void setPaused(bool paused);
    // 窗口被拖动/遮挡后 WebView2 不一定会自己重画（它是独立合成的），屏上会停在
    // 被拖乱的那一帧。推一次可见性和尺寸逼它重新呈现。
    void refreshSurface();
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
    // 目标帧率：0 表示跟随显示器刷新率（scene 与 web 共用）。
    int effectiveTargetFps() const;
    // 画质档位 -> WebWallGL renderDpr（贴图倍率）。
    qreal sceneRenderDpr() const;

    QLibrary *m_loader = nullptr;
    QTcpServer *m_localServer = nullptr;
    ICoreWebView2Environment *m_environment = nullptr;
    ICoreWebView2Controller *m_controller = nullptr;
    ICoreWebView2 *m_webView = nullptr;
    QString m_pendingPath;
    QUrl m_pendingUrl;
    QJsonObject m_pendingProject;
    QString m_servedFolder;
    QString m_sceneHostPath;
    bool m_sceneMode = false;
    qreal m_lastPointerU = -1.0;
    qreal m_lastPointerV = -1.0;
    int m_lastPointerButtons = -1;
    // 网页壁纸指针：上一帧的按键掩码，用来合成 mousedown/mouseup 边沿事件。
    int m_lastWebButtons = -1;
    qreal m_lastWebPointerU = -2.0;
    qreal m_lastWebPointerV = -2.0;
    QString m_modelResolution;
    int m_requestedQualityK = 2;
    int m_targetFps = 60;
    qreal m_audioVolume = 1.0;
    bool m_audioMuted = false;
    // 该 WebView 当前是否允许发声（由 WallpaperPlayer 按"桌面优先"规则设置）。
    bool m_audioActive = true;
    bool m_paused = false;
    bool m_remoteMode = false;
    int m_navigationRetries = 0;
    quint64 m_loadGeneration = 0;
    quint64 m_controllerGeneration = 0;
    bool m_creatingController = false;
    bool m_creatingEnvironment = false;
    QString m_profileName = QStringLiteral("web");
    quint64 m_activeNavigationId = 0;
    quint64 m_readyGeneration = 0;
    // 递增序号：resize 连续来时只让最后一次真的去推 WebView2 的尺寸。
    quint64 m_boundsGeneration = 0;
    QString m_expectedNavigationUrl;
};
#else
class WebWallpaperView : public QWidget {
    Q_OBJECT
public:
    explicit WebWallpaperView(QWidget *parent = nullptr) : QWidget(parent) {}
    void setProfileName(const QString &) {}
    void loadLocalFile(const QString &, const QJsonObject & = {}) {}
    void loadUrl(const QUrl &) {}
    void loadScene(const QString &) {}
    void reloadScene(const QString &) {}
    void pushScenePointer(qreal, qreal, int) {}
    void reload() {}
    void reloadPage(const QString &, const QJsonObject &) {}
    void setRenderPreferences(int, int) {}
    void setAudioSettings(qreal, bool) {}    void setAudioActive(bool) {}    void setPaused(bool) {}
    void refreshSurface() {}
    void clear() {}
signals:
    void loadFailed(const QString &);
    void loadReady();
    void urlChanged(const QUrl &);
};
#endif
