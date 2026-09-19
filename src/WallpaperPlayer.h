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
    void play(const WallpaperItem &item);
    void showSelectionPreview(const WallpaperItem &item);
    void setPresentation(const WallpaperItem &item);
    void setRenderPreferences(int qualityK, int targetFps);
    void setWebAudio(qreal volume, bool muted);
    qreal webAudioVolume() const;
    bool webAudioMuted() const;
    void setNativeVideoHost(void *window);
    // Parents the crop overlay to the still image surface so that the frame is
    // painted in the same window as the picture.
    void setPreviewOverlay(QWidget *overlay);
    void setPlaybackPaused(bool paused);
    void stop();
    const WallpaperItem &currentItem() const;

signals:
    void videoFrameRendered(const QString &sample);
    void videoPlaybackError(const QString &message);
    void loadingChanged(bool active, const QString &message);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void showImage(const QString &path);
    void rescaleImage();
    void showProjectStatus(const WallpaperItem &item);
    void presentVideoFrameNative(const QImage &image);
    void showLoading(const QString &message);
    void hideLoading();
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
    bool m_playbackPaused = false;
    bool m_loadingVisible = false;
    WallpaperItem m_pendingVideoItem;
    bool m_pendingPreferMpv = false;
    quint64 m_playGeneration = 0;
    quint64 m_pendingPlaybackGeneration = 0;
};
