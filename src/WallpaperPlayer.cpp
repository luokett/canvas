#include "WallpaperPlayer.h"
#include "WebWallpaperView.h"

#include <QAudioOutput>
#include <QCoreApplication>
#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QLocalSocket>
#include <QMediaPlayer>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QResizeEvent>
#include <QStackedLayout>
#include <QProcess>
#include <QProgressBar>
#include <QCryptographicHash>
#include <QDir>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoFrame>
#include <QVideoSink>
#include <QVideoWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

#ifdef Q_OS_WIN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace {
void syncNativeChildToParent(QWidget *parent, QWidget *child)
{
#ifdef Q_OS_WIN
    if (!parent || !child) return;
    const HWND parentWindow = reinterpret_cast<HWND>(parent->winId());
    const HWND childWindow = reinterpret_cast<HWND>(child->winId());
    if (!parentWindow || !childWindow) return;

    RECT bounds{};
    if (!GetClientRect(parentWindow, &bounds)) return;
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return;
    SetWindowPos(childWindow, HWND_TOP, 0, 0, width, height,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
#else
    Q_UNUSED(parent)
    Q_UNUSED(child)
#endif
}

int qualityWidth(int qualityK)
{
    if (qualityK <= 1) return 1920;
    if (qualityK >= 4) return 3840;
    return 2560;
}

int qualityHeight(int qualityK)
{
    if (qualityK <= 1) return 1080;
    if (qualityK >= 4) return 2160;
    return 1440;
}

QImage readImageAtQuality(const QString &path, int qualityK)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);

    const QSize sourceSize = reader.size();
    const QSize limit(qualityWidth(qualityK), qualityHeight(qualityK));
    if (sourceSize.isValid()
        && (sourceSize.width() > limit.width() || sourceSize.height() > limit.height())) {
        reader.setScaledSize(sourceSize.scaled(limit, Qt::KeepAspectRatio));
    }
    return reader.read();
}

#ifdef Q_OS_WIN
struct VideoProbe {
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 bitrate = 0;
    double fps = 0.0;
    bool hasUncompressedAudio = false;
    bool valid = false;
};

VideoProbe probeVideo(const QString &path)
{
    VideoProbe probe;
    const HRESULT mfResult = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(mfResult)) return probe;

    IMFSourceReader *reader = nullptr;
    IMFMediaType *nativeType = nullptr;
    HRESULT result = MFCreateSourceReaderFromURL(path.toStdWString().c_str(), nullptr, &reader);
    if (SUCCEEDED(result)) result = reader->GetNativeMediaType(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nativeType);
    if (SUCCEEDED(result)) {
        UINT32 numerator = 0;
        UINT32 denominator = 0;
        result = MFGetAttributeSize(nativeType, MF_MT_FRAME_SIZE, &probe.width, &probe.height);
        if (SUCCEEDED(result)) nativeType->GetUINT32(MF_MT_AVG_BITRATE, &probe.bitrate);
        if (SUCCEEDED(result)) result = MFGetAttributeRatio(
            nativeType, MF_MT_FRAME_RATE, &numerator, &denominator);
        if (SUCCEEDED(result) && denominator > 0) {
            probe.fps = static_cast<double>(numerator) / denominator;
            probe.valid = probe.width > 0 && probe.height > 0 && probe.fps > 0.0;
        }
    }
    IMFMediaType *audioType = nullptr;
    // reader 可能为 null（MFCreateSourceReaderFromURL 失败时），这里必须判空，
    // 否则解引用空指针直接崩溃（实测 0xc0000005）。
    if (reader && SUCCEEDED(reader->GetNativeMediaType(
            MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &audioType))) {
        GUID subtype{};
        if (SUCCEEDED(audioType->GetGUID(MF_MT_SUBTYPE, &subtype))) {
            probe.hasUncompressedAudio = subtype == MFAudioFormat_PCM
                || subtype == MFAudioFormat_Float;
        }
    }
    if (audioType) audioType->Release();
    if (nativeType) nativeType->Release();
    if (reader) reader->Release();
    MFShutdown();
    return probe;
}

bool requiresVideoProxy(const QString &path, int qualityK, int targetFps)
{
    const VideoProbe source = probeVideo(path);
    if (!source.valid) return true;
    return source.width > static_cast<UINT32>(qualityWidth(qualityK))
        || source.height > static_cast<UINT32>(qualityHeight(qualityK))
        || source.fps > static_cast<double>(targetFps) + 0.01;
}

bool needsLowLoadVideoPath(const QString &path)
{
    const VideoProbe probe = probeVideo(path);
    return probe.hasUncompressedAudio
        || (probe.width >= 3840 && probe.height >= 2160
            && probe.fps >= 59.0 && probe.bitrate >= 45000000);
}
#endif

QString proxyPathFor(const QString &source, int qualityK, int targetFps)
{
    const QFileInfo info(source);
    const QByteArray identity = QStringLiteral("%1|%2|%3")
        .arg(info.absoluteFilePath()).arg(info.size()).arg(info.lastModified().toMSecsSinceEpoch()).toUtf8();
    const QString key = QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/video-proxies");
    QDir().mkpath(directory);
    return directory + QStringLiteral("/") + key + QStringLiteral("-v2-%1x%2-%3.mp4")
        .arg(qualityWidth(qualityK)).arg(qualityHeight(qualityK)).arg(targetFps);
}

QRect transformedRect(const QSize &container, const QSize &source, qreal scale, qreal offsetX, qreal offsetY)
{
    if (container.isEmpty()) return {};
    const QSize base = source.isEmpty() ? container : source.scaled(container, Qt::KeepAspectRatioByExpanding);
    const QSize target(qRound(base.width() * scale), qRound(base.height() * scale));
    const int overflowX = qMax(0, target.width() - container.width());
    const int overflowY = qMax(0, target.height() - container.height());
    return {-(overflowX / 2) + qRound(overflowX * offsetX / 200.0),
            -(overflowY / 2) + qRound(overflowY * offsetY / 200.0), target.width(), target.height()};
}

qreal projectAudioVolume(const WallpaperItem &item)
{
    const QJsonObject properties = item.project.value(QStringLiteral("general")).toObject()
        .value(QStringLiteral("properties")).toObject();
    const QJsonValue value = properties.value(QStringLiteral("bgmvolume"))
        .toObject().value(QStringLiteral("value"));
    if (value.isDouble()) return qBound<qreal>(0.0, value.toDouble() / 100.0, 1.0);
    return 1.0;
}
}

class TransformImageView final : public QWidget {
public:
    explicit TransformImageView(QWidget *parent = nullptr) : QWidget(parent) { setAttribute(Qt::WA_OpaquePaintEvent); }
    void setImage(QPixmap image) { m_image = std::move(image); update(); }
    void setPresentation(qreal scale, qreal x, qreal y) { m_scale = scale; m_x = x; m_y = y; update(); }
    void clear() { m_image = {}; update(); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this); painter.fillRect(rect(), Qt::black);
        if (!m_image.isNull()) painter.drawPixmap(transformedRect(size(), m_image.size(), m_scale, m_x, m_y), m_image);
    }
private:
    QPixmap m_image;
    qreal m_scale = 1.0, m_x = 0.0, m_y = 0.0;
};

class TransformVideoView final : public QWidget {
public:
    explicit TransformVideoView(QWidget *parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_OpaquePaintEvent);
    }
    bool setFrame(const QVideoFrame &frame) { const QImage image = frame.toImage(); if (image.isNull()) return false; m_frame = image; update(); return true; }
    void clear() { m_frame = {}; update(); }
    void setPresentation(qreal scale, qreal x, qreal y) { m_scale = scale; m_x = x; m_y = y; updateGeometry(); }
protected:
    void resizeEvent(QResizeEvent *event) override { QWidget::resizeEvent(event); update(); }
    void paintEvent(QPaintEvent *) override { QPainter painter(this); painter.fillRect(rect(), Qt::black); if (!m_frame.isNull()) painter.drawImage(transformedRect(size(), m_frame.size(), m_scale, m_x, m_y), m_frame); }
private:
    void updateGeometry() { update(); }
    QImage m_frame;
    qreal m_scale = 1.0, m_x = 0.0, m_y = 0.0;
};

// 加载提示**只保留一个实现**：MainWindow 预览区上那条 LoadingTapeLine（警戒线）。
// 本类不再画任何条 —— 这里只维护"正在为哪张壁纸等画面"的状态机，通过
// loadingChanged 信号把显隐决定交给外面（见 showLoading/hideLoading）。

WallpaperPlayer::WallpaperPlayer(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent);

    auto *layout = new QStackedLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    m_imageView = new TransformImageView(this);
    // The crop overlay paints into this surface. As a sibling of the player it
    // would become a native window above the picture, and Windows cannot make a
    // native child window translucent, so it keeps a stale copy of the picture.
    auto *imageHost = new QVBoxLayout(m_imageView);
    imageHost->setContentsMargins(0, 0, 0, 0);

    m_videoView = new TransformVideoView(this);
    // The native fallback view is not part of the stacked layout. Keep it
    // hidden until a video path explicitly needs it, otherwise it can cover
    // the image preview with its empty black surface.
    m_videoView->hide();
    m_videoSink = new QVideoSink(this);
    m_webView = new WebWallpaperView(this);

    m_statusView = new QLabel(this);
    m_statusView->setAlignment(Qt::AlignCenter);
    m_statusView->setWordWrap(true);
    m_statusView->setStyleSheet(QStringLiteral("background: #050505; color: #d0d7de; font-size: 16px;"));

    m_mediaPlayer = new QMediaPlayer(this);
    m_mpvProcess = new QProcess(this);
    m_audioOutput = new QAudioOutput(this);
    m_audioOutput->setMuted(true);
    m_mediaPlayer->setAudioOutput(m_audioOutput);
    m_mediaPlayer->setVideoOutput(m_videoSink);
    m_mediaPlayer->setLoops(QMediaPlayer::Infinite);
    m_mpvSocket = new QLocalSocket(this);
    connect(m_mpvSocket, &QLocalSocket::connected, this, [this] {
        if (m_current.kind != WallpaperKind::Video) return;
        sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("pause"), m_playbackPaused});
    });

    layout->addWidget(m_imageView);
    layout->addWidget(m_webView);
    layout->addWidget(m_statusView);

    // 视频帧转换用的单线程工作池：随播放器销毁（QThreadPool 析构会等跑着的任务
    // 收尾），不留悬空线程。单线程保证转换串行、内存里最多挂一帧。
    m_frameConvertPool = new QThreadPool(this);
    m_frameConvertPool->setMaxThreadCount(1);

    connect(m_videoSink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
        // YUV→RGB 的全幅转换**必须离开 GUI 线程** —— 这就是"移动窗口时视频壁纸掉帧"的根因。
        //
        // 每帧的代价是：frame.toImage() 做一次全幅 YUV→RGB 的 CPU 转换，再
        // QPixmap::fromImage() 把整幅传上去 —— 1080p60 就是每秒几百 MB 的搬运，
        // 全部压在 GUI 线程上。用户一拖窗口，GUI 线程同时要做 move/布局/重绘，
        // 转换把它堵死。以前的对策是"拖动期间每 3 帧抽 1 帧"（约 20fps），那是把
        // 卡顿换成掉帧 —— 用户要的是拖动时画面也顺滑。
        //
        // 现在转换整个挪到 m_frameConvertPool：GUI 线程每个视频帧只做两件轻活
        // （拷一个帧引用、排一次投递），拖窗口的 move/重绘不再被转换堵住。
        // 转换跟不上源帧率时用**背压**兜底 —— m_frameConvertBusy 为 true 期间到来的
        // 帧直接丢弃，绝不在队列里堆积旧帧（堆积 = 画面越播越滞后）；
        // 转换快于帧间隔时（1080p 通常是）一帧不丢，拖动期间照样满帧。
        if (!frame.isValid()) return;
        if (m_frameConvertBusy) return;
        // QVideoFrame 隐式共享：拷一份把底层解码缓冲保住，转换才能离开 GUI 线程做。
        const QVideoFrame snapshot = frame;
        m_frameConvertBusy = true;
        // stop() 会推代 m_playGeneration。转换结果回来时代已变 = 这帧属于已被
        // 掐掉的上一轮播放，丢弃（busy 照常清位，否则下一轮永远转不动）。
        const quint64 generation = m_playGeneration;
        QPointer<WallpaperPlayer> guard(this);
        m_frameConvertPool->start([guard, generation, snapshot] {
            QImage image = snapshot.toImage();
            QMetaObject::invokeMethod(qApp, [guard, generation, image = std::move(image)] {
                if (!guard) return;
                guard->m_frameConvertBusy = false;
                if (generation != guard->m_playGeneration) return;
                guard->handleConvertedVideoFrame(image);
            }, Qt::QueuedConnection);
        });
    });
    connect(m_mediaPlayer, &QMediaPlayer::errorOccurred, this,
            [this](QMediaPlayer::Error, const QString &message) {
                // 播放起不来就永远等不到"第一帧"来收条 —— 错误本身就是收条点。
                // 以前的 4 秒超时兜底删掉了（它会在长缓存还没生成完时把条子误收掉），
                // 收条只剩两条路：第一帧（videoFrameChanged）和这里。缺一不可。
                hideLoading();
                emit videoPlaybackError(message);
            });

    connect(m_webView, &WebWallpaperView::loadFailed, this, [this, layout](const QString &message) {
        if (m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) return;
        hideLoading();
        m_statusView->setText(message);
        layout->setCurrentWidget(m_statusView);
    });
    connect(m_webView, &WebWallpaperView::loadReady, this, [this, layout] {
        if (m_current.kind == WallpaperKind::Web || m_current.kind == WallpaperKind::Scene) {
            layout->setCurrentWidget(m_webView);
            m_webView->show();
            m_webView->raise();
            hideLoading();
        }
    });
}

// 转换好的视频帧回到 GUI 线程后的唯一入口：上屏 + 收加载条 + 首帧采样。
// 原来这段逻辑写在 videoFrameChanged 的 lambda 里、和 YUV→RGB 转换挤在 GUI 线程；
// 转换挪去工作线程后（见构造函数），这里只剩 GUI 线程的轻活。
void WallpaperPlayer::handleConvertedVideoFrame(const QImage &image)
{
    if (image.isNull()) return;
    m_videoFrame = image;
    if (m_renderVideoInRoot) presentVideoFrameNative(image);
    else if (m_imageView) m_imageView->setImage(QPixmap::fromImage(image));
    // 画面真的上来了 = 这张壁纸缓存/加载完了。
    //
    // 两件事一起做，缺一个都会"粘滞"：
    //   1. 记下"这张壁纸已经出过画面"（isLoadingItem 靠它返回 false），
    //      这样即使 hideLoading 因为时序没跑到，判据本身也不再认为它在加载；
    //   2. 收掉此刻挂着的条。
    if (!m_current.id.isEmpty()) m_loadingDoneForId = m_current.id;
    if (m_loadingVisible && m_loadingItemId == m_current.id) hideLoading();
    if (!m_videoFrameNotified) {
        m_videoFrameNotified = true;
        const QColor sample = image.pixelColor(image.width() / 2, image.height() / 2);
        emit videoFrameRendered(QStringLiteral("%1,%2,%3").arg(sample.red()).arg(sample.green()).arg(sample.blue()));
    }
}

void WallpaperPlayer::setProfileName(const QString &name)
{
    if (m_webView) m_webView->setProfileName(name);
}

void WallpaperPlayer::pushScenePointer(qreal u, qreal v, int buttons)
{
    // 场景壁纸走 WebWallGL 的 pushPointer；网页壁纸走合成 DOM 事件（同一份桌面
    // 坐标，只是下游通道不同）—— 两者都收不到系统鼠标消息，得靠外部推。
    if (!m_webView) return;
    if (m_current.kind == WallpaperKind::Scene) {
        m_webView->pushScenePointer(u, v, buttons);
    } else if (m_current.kind == WallpaperKind::Web) {
        m_webView->pushWebPointer(u, v, buttons);
    }
}

void WallpaperPlayer::play(const WallpaperItem &item)
{
    stop();
    m_playbackPaused = false;
    // 换了壁纸 = "已出画面"这个记录作废，新壁纸重新算加载态。
    // 不清的话，切回一张之前看过的视频会走"已经好了"的分支，该提醒时不提醒。
    if (m_loadingDoneForId != item.id) m_loadingDoneForId.clear();
    m_current = item;
    m_webAudioVolume = item.webAudioVolume >= 0.0
        ? qBound<qreal>(0.0, item.webAudioVolume, 1.0)
        : projectAudioVolume(item);
    m_webAudioMuted = item.webAudioMuted;
    setPresentation(item);
    auto *stack = qobject_cast<QStackedLayout *>(layout());

    if (item.kind == WallpaperKind::Image) {
        hideLoading();
        showImage(item.entryPath);
        stack->setCurrentWidget(m_imageView);
        return;
    }

    if (item.kind == WallpaperKind::Video) {
        // 这里**不再** showLoading()。正常切视频（缓存命中或直接播）等待期只有几十
        // 毫秒，弹条只会闪一下 —— 用户原话："正在准备壁纸这个条其实也多余…显示的
        // 时间本来就短，现在还闪这一下，更难看。就显示一个缓存就好。"
        // 条子只在**真的要生成缓存**时出现：全项目唯一的一次 showLoading 在
        // startMpv 的代理生成分支里，文案固定为「正在生成播放缓存...」。
        //
        // 只有桌面（挂了原生宿主窗口）才走"自己往窗口里画帧"那条路。
        m_renderVideoInRoot = (m_nativeVideoHost != nullptr);
        // 预览要把帧画在图片层上（裁剪框也在那层），所以不能把图片层藏了。
        if (m_renderVideoInRoot) m_imageView->hide();
        m_videoView->clear();
        m_videoView->hide();
        m_webView->hide();
        m_statusView->hide();
        // 条子什么时候收，由**第一帧真的画出来**决定（videoFrameChanged 里那个
        // handler）；播放器根本起不来时由 errorOccurred 收（见构造函数）。
        // 不设任何超时兜底 —— 超时会在长缓存还没生成完时把条子误收掉，那正是
        // "显示后不消失 / 挂好几秒"之外另一种粘滞。
        if (!startMpv(item)) {
            m_mediaPlayer->setSource(QUrl::fromLocalFile(item.entryPath));
            m_mediaPlayer->play();
        }
        return;
    }

    if (item.kind == WallpaperKind::Web) {
        stack->setCurrentWidget(m_webView);
        m_webView->show();
        m_webView->raise();
        m_webView->setRenderPreferences(m_qualityK, m_targetFps);
        m_webView->setAudioSettings(m_webAudioVolume, m_webAudioMuted);
        // 不盖加载层：网页壁纸是边下边画的，黑底会随页面绘制自己填满。盖上"正在加载"
        // 反而让用户看到一块多余的黑条浮在预览上，页面出来后还要再收一次，观感更差。
        hideLoading();
        m_webView->loadLocalFile(item.entryPath, item.project);
        return;
    }

    if (item.kind == WallpaperKind::Scene) {
        stack->setCurrentWidget(m_webView);
        m_webView->show();
        m_webView->raise();
        m_webView->setRenderPreferences(m_qualityK, m_targetFps);
        m_webView->setAudioSettings(m_webAudioVolume, m_webAudioMuted);
        // 同上：场景壁纸首帧由 WebWallGL 自己画，不需要这层过渡提示。
        hideLoading();
        // 场景包目录 = entryPath（project.json）所在目录，或 pkg 所在目录。
        const QFileInfo entry(item.entryPath);
        QString dir = entry.isDir() ? entry.absoluteFilePath() : entry.absolutePath();
        if (!QFileInfo::exists(QDir(dir).filePath(QStringLiteral("scene.pkg")))
            && QFileInfo::exists(QDir(item.sourcePath).filePath(QStringLiteral("scene.pkg")))) {
            dir = item.sourcePath;
        }
        m_webView->loadScene(dir);
        return;
    }

    showProjectStatus(item);
    hideLoading();
    stack->setCurrentWidget(m_statusView);
}

// 这张壁纸此刻是不是"还在等画面"？只有视频类会进加载态：
//   - 图片是同步读完的（showImage 里 readImageAtQuality 直接返回），没有等待期
//   - 网页/场景的首帧由 WebWallGL / 页面自己画，不需要过渡提示
//     （用户明确要求过：不要"正在加载场景壁纸"那种常驻提示）
// 且**不能只看 kind**：只看 kind 等于"只要是视频就永远在加载"，条子收不收全靠
// 别处调 hideLoading，少调一次就永远粘在预览区（用户的原话："别奇奇怪怪粘滞了"）。
// 所以加上完成判据 —— **这张壁纸的画面已经出来过**（m_loadingDoneForId 记着
// 已经把画面送上来的那张壁纸 id）。画面一到就记下来，此后这张壁纸不再算加载中，
// "还在等图" vs "已经好了"由这个纯函数表达，不依赖调用顺序。
bool WallpaperPlayer::isLoadingItem(const WallpaperItem &item) const
{
    if (item.kind != WallpaperKind::Video) return false;
    // 画面已经出来过的壁纸，不再算加载中。
    if (!item.id.isEmpty() && m_loadingDoneForId == item.id) return false;
    return true;
}

// 加载态的起点：记下"正在为哪张壁纸等什么"，并给**对外播报**上一道 180ms 的延迟门。
//
// WallpaperPlayer 自己不画任何条（全项目唯一那条在 MainWindow 预览区上，桌面壁纸
// 本来也不该被盖条子）。这里只发 loadingChanged 信号，而信号**不立刻发**：
//   - 正常切视频时缓存几十毫秒就命中，第一帧在延迟窗口内就把加载态收掉了
//     （hideLoading），信号根本发不出去 —— 条子一次都不闪（用户："切换必须干净"）；
//   - 真的等了 180ms 还没画面（正在生成缓存），才播报，预览区的条子亮出来。
//     "快 = 什么都不显示，慢 = 一条稳定的条"。
// 以前这个延迟只管播放器内部的条，loadingChanged 却是立刻发的 —— 结果预览区那条
// 浮层每个视频切换必闪一下，还和内部条并存，这就是"非常杂"的直接来源。
void WallpaperPlayer::showLoading(const QString &message)
{
    // 记下这条提示是给哪张壁纸转的：切到别的壁纸时 id 对不上，状态自动作废。
    m_loadingItemId = m_current.id;
    m_loadingMessage = message;
    if (m_loadingVisible) return;   // 同一段加载还在继续（如暂停后恢复生成），只刷新文案
    m_loadingVisible = true;
    if (m_loadingShowTimer) return;
    m_loadingShowTimer = new QTimer(this);
    m_loadingShowTimer->setSingleShot(true);
    m_loadingShowTimer->setInterval(180);
    connect(m_loadingShowTimer, &QTimer::timeout, this, [this] {
        m_loadingShowTimer->deleteLater();
        m_loadingShowTimer = nullptr;
        // 到点再核一遍：这 180ms 里可能已经出了画面、换了壁纸或停了播放。
        if (!m_loadingVisible || m_loadingAnnounced) return;
        if (m_loadingItemId.isEmpty() || m_loadingItemId != m_current.id) return;
        if (!isLoadingItem(m_current)) return;
        m_loadingAnnounced = true;
        emit loadingChanged(true, m_loadingMessage);
    });
    m_loadingShowTimer->start();
}

// 加载态的终点：取消还没到点的播报，并收回已经发出去的播报。
// 到得了这里只有两条路 —— **第一帧**（videoFrameChanged / showImage / loadReady）
// 和**播放出错**（errorOccurred）。没有超时兜底：超时会在长缓存还没生成完时
// 把条子误收掉，那是另一种"粘滞/杂乱"。
void WallpaperPlayer::hideLoading()
{
    // 第一帧已经来了（或要停了），没到点的播报直接取消。
    if (m_loadingShowTimer) {
        m_loadingShowTimer->stop();
        m_loadingShowTimer->deleteLater();
        m_loadingShowTimer = nullptr;
    }
    m_loadingItemId.clear();
    m_loadingMessage.clear();
    m_loadingVisible = false;
    // 已经播报过的必须发配对的 loadingChanged(false) —— 预览区那条条子就靠它消失。
    if (m_loadingAnnounced) {
        m_loadingAnnounced = false;
        emit loadingChanged(false, QString());
    }
}

void WallpaperPlayer::setPresentation(const WallpaperItem &item)
{
    m_current.scale = item.scale;
    m_current.offsetX = item.offsetX;
    m_current.offsetY = item.offsetY;
    m_current.playbackRate = item.playbackRate;
    m_imageView->setPresentation(item.scale, item.offsetX, item.offsetY);
    m_videoView->setPresentation(item.scale, item.offsetX, item.offsetY);
    m_mediaPlayer->setPlaybackRate(item.playbackRate);

    if (item.kind == WallpaperKind::Video && m_mfPlayerActive && m_mpvProcess->state() != QProcess::NotRunning) {
        const QString crop = QStringLiteral("crop %1 %2 %3\n")
            .arg(item.scale, 0, 'f', 6).arg(item.offsetX, 0, 'f', 6).arg(item.offsetY, 0, 'f', 6);
        const QString rate = QStringLiteral("rate %1\n").arg(item.playbackRate, 0, 'f', 6);
        m_mpvProcess->write(crop.toUtf8());
        m_mpvProcess->write(rate.toUtf8());
        m_mpvProcess->waitForBytesWritten(250);
    } else if (item.kind == WallpaperKind::Video && m_mpvSocket) {
        sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("video-zoom"), std::log2(item.scale)});
        sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("video-pan-x"), item.offsetX / 200.0});
        sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("video-pan-y"), item.offsetY / 200.0});
        sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("speed"), item.playbackRate});
    }
}

void WallpaperPlayer::beginWindowChange(bool resized)
{
    // 只有网页/场景壁纸需要那层遮挡：视频帧转换已经在工作线程做（见构造函数里
    // videoFrameChanged 处的说明），拖拽期间 GUI 线程不再被转换堵住，视频/图片
    // 预览作为普通 Qt 控件自己会跟着重绘，不需要任何特殊处理。
    if (m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) return;

    // 纯拖动不改尺寸，WebView2 本来就在正常呈现，不需要遮罩 —— 盖上反而会让用户
    // 看到"拖一下预览就转圈"。只有缩放（尺寸真的变了、旧画面会花）才需要重绘。
    if (!resized) return;

    m_windowChangingWeb = true;
    // 这里**不再** showLoading()：缩放是一瞬间的事，条子闪一下更难看（用户原话），
    // 缩放需要的只是把画面重绘一遍（endWindowChange 里 refreshSurface 干的事）。
}

void WallpaperPlayer::endWindowChange(bool resized)
{
    if (!m_windowChangingWeb) return;
    m_windowChangingWeb = false;

    // 拖动窗口（不是缩放）时，WebView2 的尺寸和可见性都没变过，它本来就在正常呈现。
    // 这里只要把自己的画面重画一遍就够 —— 重新导航会让壁纸停顿重载，那正是用户
    // 抱怨的"拖一下窗口预览就转圈"。缩放才需要真的重载（尺寸变了，旧帧已经花掉）。
    if (!resized) {
        hideLoading();
        if (m_webView) m_webView->refreshSurface();
        return;
    }

    if (m_current.kind == WallpaperKind::Scene) {
        // 场景：重新挂载（重新解析 scene.pkg，缓存命中不重下）。
        const QFileInfo entry(m_current.entryPath);
        QString dir = entry.isDir() ? entry.absoluteFilePath() : entry.absolutePath();
        if (!QFileInfo::exists(QDir(dir).filePath(QStringLiteral("scene.pkg")))
            && QFileInfo::exists(QDir(m_current.sourcePath).filePath(QStringLiteral("scene.pkg")))) {
            dir = m_current.sourcePath;
        }
        m_webView->reloadScene(dir);
    } else if (m_current.kind == WallpaperKind::Web) {
        m_webView->reloadPage(m_current.entryPath, m_current.project);
    } else {
        hideLoading();
        return;
    }
    // 注意：不能等 loadReady 来收这层过渡 —— 重新导航不一定再走一遍那个回调，
    // 等下去就会一直卡在“正在加载”。所以这里无条件收起：页面就算还没画完，
    // 也总比卡着转圈好（它会自己接着加载并在画完后显示出来）。
    QTimer::singleShot(400, this, [this] {
        // 判的是"网页那层遮罩是不是又被人重新拉起来了"，所以看 m_windowChangingWeb。
        if (m_windowChangingWeb) return;
        hideLoading();
    });
}

void WallpaperPlayer::refreshPreviewSurface()
{
    if ((m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) || !m_webView) return;
    if (!m_webView->isVisible()) return;
    m_webView->refreshSurface();
}

void WallpaperPlayer::mouseMoveEvent(QMouseEvent *event)
{
    QWidget::mouseMoveEvent(event);
    // 场景壁纸：把指针位置推给 WebWallGL（桌面层拿不到鼠标时由 MainWindow 转发）。
    if (m_current.kind != WallpaperKind::Scene || !m_webView) return;
    const qreal w = qMax(1, width());
    const qreal h = qMax(1, height());
    m_webView->pushScenePointer(event->position().x() / w, event->position().y() / h,
                                static_cast<int>(event->buttons()));
}

void WallpaperPlayer::mouseReleaseEvent(QMouseEvent *event)
{
    QWidget::mouseReleaseEvent(event);
    if (m_current.kind != WallpaperKind::Scene || !m_webView) return;
    const qreal w = qMax(1, width());
    const qreal h = qMax(1, height());
    m_webView->pushScenePointer(event->position().x() / w, event->position().y() / h, 0);
}

void WallpaperPlayer::setNativeVideoHost(void *window)
{
    // 这里以前会给提示条补一个 WA_NativeWindow（理由是"桌面那条路有原生视频子窗口，
    // 条子得同为原生才盖得住"）。现在条子一律是普通控件：桌面那条路条子挂在
    // MainWindow 的预览面板上，不在这个原生宿主里，本来也不冲突。
    m_nativeVideoHost = window;
}

void WallpaperPlayer::setPreviewOverlay(QWidget *overlay)
{
    // 挂在图片层上（原设计）：裁剪框和画面共享同一个窗口，自然就在画面之上。
    // 视频预览也复用这一层（见 startVideoProcess），所以两种预览都能看到裁剪框。
    if (!overlay || !m_imageView) return;
    auto *host = qobject_cast<QVBoxLayout *>(m_imageView->layout());
    if (!host) return;
    overlay->setParent(m_imageView);
    host->addWidget(overlay);
    overlay->show();
    overlay->raise();
}

void WallpaperPlayer::setRenderPreferences(int qualityK, int targetFps)
{
    m_qualityK = qualityK <= 1 ? 1 : qualityK >= 4 ? 4 : 2;
    // 0 = 跟随显示器刷新率（不再把上限砍到 100）。
    m_targetFps = targetFps < 0 ? 0 : (targetFps > 240 ? 240 : targetFps);
}

void WallpaperPlayer::setPlaybackPaused(bool paused)
{
    if (m_playbackPaused == paused) return;
    m_playbackPaused = paused;
    if (m_current.kind == WallpaperKind::Web || m_current.kind == WallpaperKind::Scene) {
        m_webView->setPaused(paused);
        return;
    }
    if (m_current.kind != WallpaperKind::Video) return;

    // Proxy generation can be more expensive than playback. Stop it while the
    // desktop is fully covered and restart it when the desktop becomes visible.
    if (paused && m_proxyProcess) {
        m_proxyCancelledForPause = true;
        m_proxyProcess->kill();
        return;
    }
    if (!paused && m_proxyProcess) return;

    if (m_mfPlayerActive && m_mpvProcess->state() != QProcess::NotRunning) {
        m_mpvProcess->write(paused ? "pause\n" : "play\n");
        m_mpvProcess->waitForBytesWritten(250);
        return;
    }
    if (m_mpvProcess && m_mpvProcess->state() != QProcess::NotRunning && m_mpvSocket) {
        if (m_mpvSocket->state() == QLocalSocket::UnconnectedState
            && !m_mpvSocketName.isEmpty()) {
            m_mpvSocket->connectToServer(m_mpvSocketName);
        }
        if (m_mpvSocket->state() == QLocalSocket::ConnectedState) {
            sendMpvCommand({QStringLiteral("set_property"), QStringLiteral("pause"), paused});
        }
        return;
    }
    if (m_mediaPlayer->playbackState() != QMediaPlayer::StoppedState) {
        if (paused) m_mediaPlayer->pause();
        else m_mediaPlayer->play();
        return;
    }
    if (!paused && !m_proxyCancelledForPause && m_current.kind == WallpaperKind::Video) {
        if (!startMpv(m_current)) {
            m_mediaPlayer->setSource(QUrl::fromLocalFile(m_current.entryPath));
            m_mediaPlayer->play();
        }
    }
}

void WallpaperPlayer::setWebAudio(qreal volume, bool muted)
{
    if (m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) return;
    m_webAudioVolume = qBound<qreal>(0.0, volume, 1.0);
    m_webAudioMuted = muted;
    m_current.webAudioVolume = m_webAudioVolume;
    m_current.webAudioMuted = muted;
    m_webView->setAudioSettings(m_webAudioVolume, muted);
}

void WallpaperPlayer::setWebAudioActive(bool active)
{
    if (m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) return;
    m_webAudioActive = active;
    m_webView->setAudioActive(active);
}

qreal WallpaperPlayer::webAudioVolume() const
{
    return m_webAudioVolume;
}

bool WallpaperPlayer::webAudioMuted() const
{
    return m_webAudioMuted;
}

void WallpaperPlayer::showSelectionPreview(const WallpaperItem &item)
{
    auto *stack = qobject_cast<QStackedLayout *>(layout());
    // 预览里的视频走的是 mpv 原生子窗口，不用根窗口绘制那条路。
    m_renderVideoInRoot = false;
    m_videoView->hide();
    if (item.kind == WallpaperKind::Web) {
        play(item);
        return;
    }
    if (item.kind == WallpaperKind::Scene) {
        play(item);
        return;
    }
    stop();
    m_current = item;
    setPresentation(item);
    if (item.kind == WallpaperKind::Video) {
        // 直接放着看：走与桌面同一套流程，需要降分辨率时由软件内的转换工具
        // （mf_proxy_generator.exe）先转出低画质版本再播。
        play(item);
        // mpv/mf 都没起来的退路：退回静态预览图，总比一片黑好。
        const bool playing = (m_mpvProcess && m_mpvProcess->state() != QProcess::NotRunning)
            || m_mfPlayerActive;
        if (!playing) {
            const QString image = item.previewPath;
            if (!image.isEmpty() && QFileInfo::exists(image)) {
                showImage(image);
                if (stack) stack->setCurrentWidget(m_imageView);
            }
        }
        return;
    }
    play(item);
}

void WallpaperPlayer::stop()
{
    ++m_playGeneration;
    if (m_proxyProcess) {
        disconnect(m_proxyProcess, nullptr, this, nullptr);
        if (m_proxyProcess->state() != QProcess::NotRunning) m_proxyProcess->kill();
        m_proxyProcess->deleteLater();
        m_proxyProcess = nullptr;
    }
    m_proxyCancelledForPause = false;
    QFile::remove(m_pendingProxyTempPath);
    m_pendingProxyPath.clear();
    m_pendingProxyTempPath.clear();
    m_pendingVideoItem = {};
    m_pendingPlaybackGeneration = 0;
    hideLoading();
    ++m_imageLoadToken;
    m_videoFrameNotified = false;
    m_renderVideoInRoot = false;
    m_videoFrame = {};
    stopMpv();
    m_mediaPlayer->stop();
    m_mediaPlayer->setSource({});
    m_imageView->hide();
    m_videoView->clear();
    m_videoView->hide();
    m_webView->clear();
    m_webView->hide();
    m_statusView->hide();
    m_sourcePixmap = {};
    m_imageView->clear();
}

void WallpaperPlayer::sendMpvCommand(const QJsonArray &command)
{
    if (!m_mpvSocket || m_mpvSocket->state() != QLocalSocket::ConnectedState) return;
    QJsonObject message;
    message.insert(QStringLiteral("command"), command);
    m_mpvSocket->write(QJsonDocument(message).toJson(QJsonDocument::Compact));
    m_mpvSocket->write("\n");
    m_mpvSocket->flush();
}

bool WallpaperPlayer::startMpv(const WallpaperItem &item)
{
#ifdef Q_OS_WIN
    stopMpv();

    // The desktop surface uses Media Foundation's native child window first.
    // It lets the OS keep decode and presentation in one hardware path instead
    // of copying every 4K frame through mpv's GPU compositor. Preview surfaces
    // still use mpv when a source needs its low-load compatibility path.
    const bool preferMpv = !m_nativeVideoHost && needsLowLoadVideoPath(item.entryPath);
    const QFileInfo input(item.entryPath);
    if (input.exists() && !requiresVideoProxy(item.entryPath, m_qualityK, m_targetFps)) {
        if (startVideoProcess(item, item.entryPath, preferMpv)) return true;
    }
    const QString proxy = proxyPathFor(item.entryPath, m_qualityK, m_targetFps);
    const QFileInfo cached(proxy);
    if (cached.exists() && cached.size() > 0 && cached.lastModified() >= input.lastModified()) {
        return startVideoProcess(item, proxy, preferMpv);
    }

    const QString generator = QCoreApplication::applicationDirPath() + QStringLiteral("/mf_proxy_generator.exe");
    if (input.exists() && QFileInfo::exists(generator)) {
        const QString temporary = proxy + QStringLiteral(".part-%1.mp4").arg(m_playGeneration);
        QFile::remove(temporary);
        m_pendingVideoItem = item;
        m_pendingPreferMpv = preferMpv;
        m_pendingProxyPath = proxy;
        m_pendingProxyTempPath = temporary;
        m_pendingPlaybackGeneration = m_playGeneration;

        auto *process = new QProcess(this);
        m_proxyProcess = process;
        connect(process, &QProcess::finished, this,
                [this, process](int exitCode, QProcess::ExitStatus status) {
                    handleProxyFinished(process, exitCode, status == QProcess::NormalExit);
                });
        connect(process, &QProcess::errorOccurred, this,
                [this, process](QProcess::ProcessError error) {
                    if (error == QProcess::FailedToStart) handleProxyFinished(process, -1, false);
                });
        process->setProgram(generator);
        process->setArguments({item.entryPath, temporary,
                               QString::number(qualityWidth(m_qualityK)),
                               QString::number(qualityHeight(m_qualityK)),
                               QString::number(m_targetFps)});
        process->setWorkingDirectory(QFileInfo(generator).absolutePath());
        showLoading(QStringLiteral("正在生成播放缓存..."));
        process->start();
        return true;    }

    return startVideoProcess(item, item.entryPath, preferMpv);
#else
    Q_UNUSED(item)
    return false;
#endif
}

bool WallpaperPlayer::startVideoProcess(const WallpaperItem &item, const QString &playbackPath, bool preferMpv)
{
#ifdef Q_OS_WIN
    const QString mfExecutable = QCoreApplication::applicationDirPath() + QStringLiteral("/mf_video_player.exe");
    const QString executable = QCoreApplication::applicationDirPath() + QStringLiteral("/mpv/mpv.exe");

    // 没有原生宿主窗口 = 这是预览。预览用 Qt 自己渲染：mpv / mf 都是原生子窗口，
    // 会盖住裁剪框（普通 Qt 控件）。画面就画在图片层上，和裁剪框同一个窗口。
    if (!m_nativeVideoHost) {
        m_mfPlayerActive = false;
        m_imageView->clear();
        m_imageView->show();
        m_imageView->raise();
        // 这里**不能** hideLoading()。
        //
        // 预览（没有原生宿主）必然走这个分支。一旦在这里收条，startMpv 缓存生成
        // 分支里刚立起来的加载态就被当场清空，"正在生成播放缓存"永远显示不出来。
        // 收条统一由**第一帧真的画出来**决定（videoFrameChanged 里那个 handler），
        // 播放器起不来由 errorOccurred 决定。
        m_mediaPlayer->setSource(QUrl::fromLocalFile(playbackPath));
        m_mediaPlayer->play();
        return true;
    }

    if (!preferMpv && m_nativeVideoHost && QFileInfo::exists(mfExecutable)) {
        const quintptr host = reinterpret_cast<quintptr>(m_nativeVideoHost);
        const QStringList arguments = {
            QStringLiteral("--parent"), QString::number(host),
            QStringLiteral("--scale"), QString::number(item.scale, 'f', 6),
            QStringLiteral("--pan-x"), QString::number(item.offsetX, 'f', 6),
            QStringLiteral("--pan-y"), QString::number(item.offsetY, 'f', 6),
            QStringLiteral("--rate"), QString::number(item.playbackRate, 'f', 6),
            playbackPath
        };
        m_mpvProcess->setProgram(mfExecutable);
        m_mpvProcess->setArguments(arguments);
        m_mpvProcess->setWorkingDirectory(QFileInfo(mfExecutable).absolutePath());
        m_mpvProcess->start();
        if (!m_mpvProcess->waitForStarted(1000)) {
        emit videoPlaybackError(QStringLiteral("Media Foundation 视频播放器无法启动。"));
            return false;
        }
        m_mfPlayerActive = true;
        m_mpvPid = m_mpvProcess->processId();
        if (m_playbackPaused) {
            m_mpvProcess->write("pause\n");
            m_mpvProcess->waitForBytesWritten(250);
        }
        // 不在这里收条（原先是 hideLoading()）。"播放器进程起来了"不等于"画面出来了"，
        // 收条由第一帧决定 —— 见 videoFrameChanged。桌面宿主是原生窗口，画面不经 Qt，
        // 所以那条路由 presentVideoFrameNative 那一侧负责。
        return true;
    }

    m_mfPlayerActive = false;
    if (!QFileInfo::exists(executable)) return false;

    const double zoom = std::log2(item.scale);
    const quintptr host = m_nativeVideoHost
        ? reinterpret_cast<quintptr>(m_nativeVideoHost)
        : reinterpret_cast<quintptr>(winId());
    m_mpvSocketName = QStringLiteral("DesktopCanvas-mpv-%1")
        .arg(QCoreApplication::applicationPid());
    const QStringList arguments = {
        QStringLiteral("--wid=%1").arg(host),
        QStringLiteral("--input-ipc-server=\\\\.\\pipe\\%1").arg(m_mpvSocketName),
        QStringLiteral("--no-config"),
        QStringLiteral("--force-window=yes"),
        QStringLiteral("--no-terminal"),
        QStringLiteral("--loop-file=inf"),
        QStringLiteral("--no-audio"),
        QStringLiteral("--keep-open=no"),
        QStringLiteral("--hwdec=dxva2"),
        QStringLiteral("--vo=gpu"),
        QStringLiteral("--gpu-api=d3d11"),
        // Wallpaper playback does not need cinema-grade scaling. Keep the
        // compositor work small for 4K source videos.
        QStringLiteral("--scale=bilinear"),
        QStringLiteral("--cscale=bilinear"),
        QStringLiteral("--dscale=bilinear"),
        QStringLiteral("--correct-downscaling=no"),
        QStringLiteral("--linear-downscaling=no"),
        QStringLiteral("--sigmoid-upscaling=no"),
        QStringLiteral("--swapchain-depth=1"),
        QStringLiteral("--interpolation=no"),
        // Follow the source timestamps instead of scheduling a render on every
        // monitor refresh. This avoids duplicate desktop composites.
        QStringLiteral("--video-sync=desync"),
        QStringLiteral("--framedrop=vo"),
        QStringLiteral("--vd-lavc-threads=1"),
        QStringLiteral("--osd-level=0"),
        QStringLiteral("--no-input-default-bindings"),
        QStringLiteral("--speed=%1").arg(item.playbackRate, 0, 'f', 2),
        QStringLiteral("--video-zoom=%1").arg(zoom, 0, 'f', 4),
        QStringLiteral("--video-pan-x=%1").arg(item.offsetX / 200.0, 0, 'f', 4),
        QStringLiteral("--video-pan-y=%1").arg(item.offsetY / 200.0, 0, 'f', 4),
        playbackPath
    };
    m_mpvProcess->setProgram(executable);
    m_mpvProcess->setArguments(arguments);
    m_mpvProcess->setWorkingDirectory(QFileInfo(executable).absolutePath());
    m_mpvProcess->start();
    if (!m_mpvProcess->waitForStarted(1000)) {
        emit videoPlaybackError(QStringLiteral("mpv 播放器无法启动。"));
        return false;
    }
    m_mpvPid = m_mpvProcess->processId();

    m_mpvSocket->abort();
    m_mpvSocket->connectToServer(m_mpvSocketName);
    // 同上：不在这里收条，等第一帧。
    return true;
#else
    Q_UNUSED(item)
    Q_UNUSED(playbackPath)
    return false;
#endif
}

void WallpaperPlayer::handleProxyFinished(QProcess *process, int exitCode, bool normalExit)
{
    if (!process || process != m_proxyProcess) return;

    const bool cancelledForPause = m_proxyCancelledForPause;
    m_proxyCancelledForPause = false;
    const QString proxy = m_pendingProxyPath;
    const QString temporary = m_pendingProxyTempPath;
    const WallpaperItem pendingItem = m_pendingVideoItem;
    const bool preferMpv = m_pendingPreferMpv;
    const quint64 generation = m_pendingPlaybackGeneration;
    m_proxyProcess = nullptr;
    m_pendingProxyPath.clear();
    m_pendingProxyTempPath.clear();
    m_pendingVideoItem = {};
    m_pendingPreferMpv = false;
    m_pendingPlaybackGeneration = 0;

    const bool generated = normalExit && exitCode == 0
        && QFileInfo(temporary).exists() && QFileInfo(temporary).size() > 0;
    if (generated) {
        QFile::remove(proxy);
        if (!QFile::rename(temporary, proxy)) QFile::remove(temporary);
    } else {
        QFile::remove(temporary);
    }
    process->deleteLater();

    if (cancelledForPause) {
        if (m_playbackPaused) {
            // 暂停期间缓存生成被掐掉："正在生成播放缓存"已经不成立，条子必须收，
            // 否则它会一直挂到恢复播放才消失（又一种粘滞）。恢复播放时会重新
            // 走 startMpv：缓存已生成就直接播，没生成就重新 showLoading。
            hideLoading();
        } else if (generation == m_playGeneration
            && m_current.kind == WallpaperKind::Video && m_current.id == pendingItem.id) {
            QTimer::singleShot(0, this, [this, generation] {
                if (m_playbackPaused || generation != m_playGeneration
                    || m_current.kind != WallpaperKind::Video) return;
                if (!startMpv(m_current)) {
                    m_mediaPlayer->setSource(QUrl::fromLocalFile(m_current.entryPath));
                    m_mediaPlayer->play();
                }
            });
        }
        return;
    }

    if (generation != m_playGeneration || m_current.kind != WallpaperKind::Video
        || m_current.id != pendingItem.id) return;

    const QString playbackPath = generated && QFileInfo::exists(proxy) ? proxy : m_current.entryPath;
    if (!startVideoProcess(m_current, playbackPath, preferMpv)) {
        hideLoading();
        m_mediaPlayer->setSource(QUrl::fromLocalFile(m_current.entryPath));
        m_mediaPlayer->play();
    }
}

void WallpaperPlayer::stopMpv()
{
    if (m_mpvSocket) m_mpvSocket->abort();
    if (m_mpvProcess && m_mpvProcess->state() != QProcess::NotRunning) {
        m_mpvProcess->kill();
        m_mpvProcess->waitForFinished(250);
    }
    m_mfPlayerActive = false;
#ifdef Q_OS_WIN
    if (m_mpvPid != 0 && m_mpvProcess && m_mpvProcess->state() != QProcess::NotRunning) {
        if (HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_mpvPid))) {
            TerminateProcess(process, 0);
            CloseHandle(process);
        }
        m_mpvProcess->waitForFinished(250);
    }
#endif
    // mpv is embedded with --wid and creates a native child HWND. Killing the
    // process does not synchronously remove that HWND, so clear it before the
    // next wallpaper is painted or the old surface can remain visible.
    m_mpvPid = 0;
}

const WallpaperItem &WallpaperPlayer::currentItem() const
{
    return m_current;
}

void WallpaperPlayer::showImage(const QString &path)
{
    ++m_imageLoadToken;
    m_imageView->clear();
    const QImage image = readImageAtQuality(path, m_qualityK);
    auto *stack = qobject_cast<QStackedLayout *>(layout());
    if (image.isNull()) {
        m_statusView->setText(QStringLiteral("图片无法加载。"));
        if (stack) stack->setCurrentWidget(m_statusView);
        return;
    }

    m_sourcePixmap = QPixmap::fromImage(image);
    m_imageView->setImage(m_sourcePixmap);
    m_webView->hide();
    m_videoView->hide();
    m_statusView->hide();
    if (stack) stack->setCurrentWidget(m_imageView);
    m_imageView->show();
    m_imageView->raise();
    m_imageView->update();
}

void WallpaperPlayer::rescaleImage()
{
    if (m_sourcePixmap.isNull()) return;
    m_imageView->setImage(m_sourcePixmap);
}

void WallpaperPlayer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // 视频预览的帧走图片层，所以这里不用管 m_videoView；
    // 裁剪框是图片层的子控件，自己会跟着尺寸变。
    // 加载条不在本类里（在 MainWindow 预览区上），这里没有要重摆的东西。
    if (m_current.kind == WallpaperKind::Image) rescaleImage();
}

void WallpaperPlayer::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    // 这一层必须真的填一次底。它带着 WA_OpaquePaintEvent，而且因为里面有 WebView2
    // 而成了原生窗口：Qt 会认为“这块我自己会画”而跳过，实际 paintEvent 如果什么都不
    // 做，保留在那里的就是更早的历史像素（旧边框、旧加载画面）—— 平时被预览画面
    // 盖住，一旦画面停住就变成满屏“遗留下来的线条”。颜色跟预览画布一致。
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0x0b, 0x16, 0x25));
}

void WallpaperPlayer::presentVideoFrameNative(const QImage &image)
{
#ifdef Q_OS_WIN
    const HWND window = reinterpret_cast<HWND>(winId());
    RECT bounds{};
    if (image.isNull() || !window || !GetClientRect(window, &bounds)) return;
    const int destinationWidth = bounds.right - bounds.left;
    const int destinationHeight = bounds.bottom - bounds.top;
    if (destinationWidth <= 0 || destinationHeight <= 0) return;
    const QImage frame = image.convertToFormat(QImage::Format_RGB32);
    const double destinationAspect = static_cast<double>(destinationWidth) / destinationHeight;
    const double sourceAspect = static_cast<double>(frame.width()) / frame.height();
    double baseX = 0, baseY = 0, baseWidth = frame.width(), baseHeight = frame.height();
    if (sourceAspect > destinationAspect) {
        baseWidth = frame.height() * destinationAspect;
        baseX = (frame.width() - baseWidth) / 2.0;
    } else {
        baseHeight = frame.width() / destinationAspect;
        baseY = (frame.height() - baseHeight) / 2.0;
    }
    const double cropWidth = baseWidth / m_current.scale;
    const double cropHeight = baseHeight / m_current.scale;
    const double sourceX = baseX + (baseWidth - cropWidth) * ((100.0 - m_current.offsetX) / 200.0);
    const double sourceY = baseY + (baseHeight - cropHeight) * ((100.0 - m_current.offsetY) / 200.0);

    BITMAPINFO info {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = frame.width();
    info.bmiHeader.biHeight = -frame.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    if (HDC context = GetDC(window)) {
        StretchDIBits(context, 0, 0, destinationWidth, destinationHeight, qRound(sourceX), qRound(sourceY),
                      qRound(cropWidth), qRound(cropHeight), frame.constBits(), &info,
                      DIB_RGB_COLORS, SRCCOPY);
        ReleaseDC(window, context);
    }
#else
    Q_UNUSED(image)
#endif
}

void WallpaperPlayer::showProjectStatus(const WallpaperItem &item)
{
    if (item.kind == WallpaperKind::Web) {
        m_statusView->setText(QStringLiteral("%1\n\n检测到网页壁纸，需要 WebGL 运行环境。\n入口：%2")
                                  .arg(item.title, item.entryPath));
        return;
    }

    if (item.kind == WallpaperKind::Scene) {
        m_statusView->setText(QStringLiteral("%1\n\n检测到场景壁纸，当前由场景渲染器处理此项目。\n入口：%2")
                                  .arg(item.title, item.entryPath));
        return;
    }

    m_statusView->setText(QStringLiteral("%1\n\n壁纸项目已导入，运行支持尚未完成。\n入口：%2")
                              .arg(item.title, item.entryPath));
}
