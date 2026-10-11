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
class QTimer;
class QThreadPool;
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
    // 主窗口正在被拖动/调整大小。只有网页/场景壁纸需要特殊处理：缩放时 WebView2
    // 会停在一块花掉的旧帧上，盖一层遮挡等 endWindowChange 收尾；视频/图片是普通
    // Qt 控件、帧转换已经在工作线程做（见构造函数 videoFrameChanged 处的说明），
    // 拖拽期间自己会跟着重绘，这里不做任何事。
    //
    // resized 区分两种收尾方式，这个区别很关键：
    //   拖动（move）时 WebView2 的尺寸和可见性都没变，它不需要任何"唤醒"，直接留着
    //   让它继续画就行 —— 重新导航一次反而会让壁纸停顿重载，用户看到的就是拖窗口时
    //   预览里的网页/场景壁纸突然转圈。
    //   缩放（resize）时尺寸真的变了，WebView2 会停在一个花掉的旧帧上，必须刷新。
    void beginWindowChange(bool resized);
    void endWindowChange(bool resized);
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
    // 转换好的视频帧回到 GUI 线程后的唯一入口：上屏、收加载条、首帧采样。
    // （帧的 YUV→RGB 转换在工作线程做，见构造函数里 videoFrameChanged 处的说明。）
    void handleConvertedVideoFrame(const QImage &image);
    void showLoading(const QString &message);
    void hideLoading();
    // 判断"这张壁纸此刻是不是还在等画面"。只有视频类会进加载态
    // （图片是同步读完的、网页/场景首帧自己画），所以它同时是"该不该有条"的判据。
    bool isLoadingItem(const WallpaperItem &item) const;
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
    // —— 加载态状态机（实现见 showLoading / hideLoading）——
    // 逻辑上"正在等画面"（视频还没出第一帧）。它为 true **不等于**条子在显示：
    // 要过了 180ms 延迟门（m_loadingAnnounced）才算对外播报。
    bool m_loadingVisible = false;
    // 已经对外发出 loadingChanged(true)。只有它为 true 时，hideLoading 才会发
    // 配对的 loadingChanged(false)。延迟窗口内就被第一帧收掉的加载不发任何信号，
    // 预览区的条子一次都不闪（用户："切换必须干净"）。
    bool m_loadingAnnounced = false;
    // 提示属于哪张壁纸（缓存中的那个 item.id）。切到别的壁纸/停止时 id 对不上，
    // 状态自动作废，上一张壁纸的加载条不会赖在预览区。
    QString m_loadingItemId;
    QString m_loadingMessage;
    // 播报延迟门：showLoading 后先等 180ms，第一帧在窗口内到了就整段静默收场
    // （不发信号）；到点还没画面才发 loadingChanged(true)。
    QTimer *m_loadingShowTimer = nullptr;
    // 已经把画面送上来的那张壁纸 id。isLoadingItem() 靠它把"还在等图"和"已经好了"
    // 分开 —— 只靠 kind 判断的话，视频永远算加载中，条子就粘在预览区收不掉。
    QString m_loadingDoneForId;
    // 视频帧 YUV→RGB 转换用的单线程工作池（见构造函数 videoFrameChanged 处的说明）。
    // QThreadPool 析构会等跑着的任务收尾，随播放器一起销毁，不留悬空线程。
    QThreadPool *m_frameConvertPool = nullptr;
    // 上一帧是否还在工作线程里转换。只在本对象所在线程（GUI 线程）读写：
    // 置位在 videoFrameChanged，清位在转换结果排回 GUI 线程的那次投递里。
    // 为 true 时到来的新帧直接丢弃（背压），绝不排队堆积旧帧。
    bool m_frameConvertBusy = false;
    // 只有网页/场景壁纸在**缩放**窗口时才置位（盖遮挡、收尾时刷新）。
    // 视频路径不再需要任何拖拽特殊处理。
    bool m_windowChangingWeb = false;
    WallpaperItem m_pendingVideoItem;
    bool m_pendingPreferMpv = false;
    quint64 m_playGeneration = 0;
    quint64 m_pendingPlaybackGeneration = 0;
};
