#pragma once

#include "WallpaperTypes.h"

#include <QPixmap>
#include <QImage>
#include <QWidget>

class QLabel;
class QProgressBar;
class QAudioOutput;
class QMediaPlayer;
class QProcess;
class QResizeEvent;
class QMouseEvent;
class QVideoSink;
class QLocalSocket;
class QJsonArray;
class WebWallpaperView;
class TransformImageView;
class TransformVideoView;

class WallpaperPlayer : public QWidget {
    Q_OBJECT
public:
    explicit WallpaperPlayer(QWidget *parent = nullptr);
    // 该播放器的固定 WebView2 profile 名（"preview" / "desktop"）。预览与桌面是
    // 两个独立环境，必须用不同的固定目录，否则会各自新建 profile 且从不清理。
    void setProfileName(const QString &name);
    void play(const WallpaperItem &item);
    void showSelectionPreview(const WallpaperItem &item);
    void setPresentation(const WallpaperItem &item);
    void setRenderPreferences(int qualityK, int targetFps);
    void setWebAudio(qreal volume, bool muted);
    // 音频总开关：同一张网页壁纸在预览和桌面各有一路时，关掉一路避免两路声音打架。
    void setWebAudioActive(bool active);
    qreal webAudioVolume() const;
    bool webAudioMuted() const;
    void setNativeVideoHost(void *window);
    // 拖动/缩放主窗口结束后调用：让网页视图重新呈现，否则会停在错位的那一帧。
    void refreshPreviewSurface();
    // 主窗口正在被拖动/调整大小：先盖上加载层（它是原生窗口，能把拖拽中的花屏和历史
    // 帧全遮住），别让用户看着一地碎片。endWindowChange 时才真正收尾。
    void beginWindowChange();
    void endWindowChange();
    // 裁剪框挂到播放器自己身上（不是挂在某个画面控件里），这样图片预览和视频
    // 预览都能看到它；mpv 那种原生子窗口会盖住一切 Qt 控件，所以预览不用 mpv。
    void setPreviewOverlay(QWidget *overlay);
    void setPlaybackPaused(bool paused);
    // 场景壁纸：外部（桌面层）把 0..1 归一化指针推给 WebWallGL。
    void pushScenePointer(qreal u, qreal v, int buttons);
    void stop();
    const WallpaperItem &currentItem() const;

signals:
    void videoFrameRendered(const QString &sample);
    void videoPlaybackError(const QString &message);
    void loadingChanged(bool active, const QString &message);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    // 场景壁纸：把鼠标位置/按键推给 WebWallGL（预览能直接收到；桌面层由 MainWindow 转发）。
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    void showImage(const QString &path);
    void rescaleImage();
    void showProjectStatus(const WallpaperItem &item);
    void presentVideoFrameNative(const QImage &image);
    void showLoading(const QString &message);
    void hideLoading();
    // 加载层用完就销毁（见 hideLoading），需要时重建，避免留下盖住预览的幽灵像素。
    void buildLoadingView();
    bool startMpv(const WallpaperItem &item);
    bool startVideoProcess(const WallpaperItem &item, const QString &playbackPath, bool preferMpv = false);
    void handleProxyFinished(QProcess *process, int exitCode, bool normalExit);
    void stopMpv();
    void sendMpvCommand(const QJsonArray &command);

    TransformImageView *m_imageView = nullptr;
    QLabel *m_statusView = nullptr;
    TransformVideoView *m_videoView = nullptr;
    QVideoSink *m_videoSink = nullptr;
    WebWallpaperView *m_webView = nullptr;
    QWidget *m_loadingView = nullptr;
    QLabel *m_loadingLabel = nullptr;
    QProgressBar *m_loadingProgress = nullptr;
    QAudioOutput *m_audioOutput = nullptr;
    QMediaPlayer *m_mediaPlayer = nullptr;
    QProcess *m_mpvProcess = nullptr;
    QProcess *m_proxyProcess = nullptr;
    bool m_proxyCancelledForPause = false;
    QLocalSocket *m_mpvSocket = nullptr;
    QString m_mpvSocketName;
    QString m_pendingProxyPath;
    QString m_pendingProxyTempPath;
    qint64 m_mpvPid = 0;
    void *m_nativeVideoHost = nullptr;
    WallpaperItem m_current;
    QPixmap m_sourcePixmap;
    quint64 m_imageLoadToken = 0;
    QImage m_videoFrame;
    bool m_renderVideoInRoot = false;
    bool m_videoFrameNotified = false;
    bool m_mfPlayerActive = false;
    int m_qualityK = 2;
    int m_targetFps = 60;
    qreal m_webAudioVolume = 1.0;
    bool m_webAudioMuted = false;
    bool m_webAudioActive = true;
    bool m_playbackPaused = false;
    bool m_loadingVisible = false;
    // 正处于“拖动/调整窗口”状态（这时候屏幕上盖的是加载层）。
    bool m_windowChanging = false;
    WallpaperItem m_pendingVideoItem;
    bool m_pendingPreferMpv = false;
    quint64 m_playGeneration = 0;
    quint64 m_pendingPlaybackGeneration = 0;
};
