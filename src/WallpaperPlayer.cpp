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
#include <QResizeEvent>
#include <QStackedLayout>
#include <QProcess>
#include <QProgressBar>
#include <QCryptographicHash>
#include <QDir>
#include <QStandardPaths>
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

    m_loadingView = nullptr;
    buildLoadingView();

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

    connect(m_videoSink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
        const QImage image = frame.toImage();
        if (!image.isNull()) {
            m_videoFrame = image;
            if (m_renderVideoInRoot) presentVideoFrameNative(image);
            else if (m_imageView) m_imageView->setImage(QPixmap::fromImage(image));
        }
        if (!image.isNull() && !m_videoFrameNotified) {
            m_videoFrameNotified = true;
            const QColor sample = image.pixelColor(image.width() / 2, image.height() / 2);
            emit videoFrameRendered(QStringLiteral("%1,%2,%3").arg(sample.red()).arg(sample.green()).arg(sample.blue()));
        }
    });
    connect(m_mediaPlayer, &QMediaPlayer::errorOccurred, this,
            [this](QMediaPlayer::Error, const QString &message) { emit videoPlaybackError(message); });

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

void WallpaperPlayer::setProfileName(const QString &name)
{
    if (m_webView) m_webView->setProfileName(name);
}

void WallpaperPlayer::pushScenePointer(qreal u, qreal v, int buttons)
{
    if (m_current.kind != WallpaperKind::Scene || !m_webView) return;
    m_webView->pushScenePointer(u, v, buttons);
}

void WallpaperPlayer::play(const WallpaperItem &item)
{
    stop();
    m_playbackPaused = false;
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
        showLoading(QStringLiteral("正在准备视频壁纸..."));
        // 只有桌面（挂了原生宿主窗口）才走"自己往窗口里画帧"那条路。
        m_renderVideoInRoot = (m_nativeVideoHost != nullptr);
        // 预览要把帧画在图片层上（裁剪框也在那层），所以不能把图片层藏了。
        if (m_renderVideoInRoot) m_imageView->hide();
        m_videoView->clear();
        m_videoView->hide();
        m_webView->hide();
        m_statusView->hide();
        if (!startMpv(item)) {
            hideLoading();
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
        showLoading(QStringLiteral("正在加载网页壁纸..."));
        m_webView->loadLocalFile(item.entryPath, item.project);
        return;
    }

    if (item.kind == WallpaperKind::Scene) {
        stack->setCurrentWidget(m_webView);
        m_webView->show();
        m_webView->raise();
        m_webView->setRenderPreferences(m_qualityK, m_targetFps);
        m_webView->setAudioSettings(m_webAudioVolume, m_webAudioMuted);
        showLoading(QStringLiteral("正在加载场景壁纸..."));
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

void WallpaperPlayer::buildLoadingView()
{
    if (m_loadingView) return;
    m_loadingView = new QWidget(this);
    // 必须是原生窗口：网页预览里的 WebView2、视频预览里的 mpv 都是原生子窗口，
    // 普通 Qt 控件盖不住它们。
    m_loadingView->setAttribute(Qt::WA_NativeWindow);
    m_loadingView->setAutoFillBackground(true);
    m_loadingView->setStyleSheet(QStringLiteral("background: #050505; color: #d0d7de;"));
    auto *loadingLayout = new QVBoxLayout(m_loadingView);
    loadingLayout->setContentsMargins(32, 32, 32, 32);
    loadingLayout->setSpacing(12);
    m_loadingLabel = new QLabel(QStringLiteral("正在加载壁纸..."), m_loadingView);
    m_loadingLabel->setAlignment(Qt::AlignCenter);
    m_loadingLabel->setWordWrap(true);
    m_loadingProgress = new QProgressBar(m_loadingView);
    m_loadingProgress->setRange(0, 0);
    m_loadingProgress->setTextVisible(false);
    m_loadingProgress->setFixedHeight(6);
    loadingLayout->addStretch();
    loadingLayout->addWidget(m_loadingLabel);
    loadingLayout->addWidget(m_loadingProgress);
    loadingLayout->addStretch();
    m_loadingLabel->hide();
    m_loadingProgress->hide();
    m_loadingView->hide();
}

void WallpaperPlayer::showLoading(const QString &message)
{
    m_loadingVisible = true;
    emit loadingChanged(true, message);
    buildLoadingView();
    if (!m_loadingView) return;
    m_loadingLabel->setText(message);
    m_loadingLabel->show();
    m_loadingProgress->show();
    m_loadingView->setGeometry(rect());
    m_loadingView->show();
    m_loadingView->raise();
}

void WallpaperPlayer::hideLoading()
{
    if (m_loadingVisible) {
        m_loadingVisible = false;
        emit loadingChanged(false, QString());
    }
    // 加载层是原生窗口（网页/视频那两档）。直接 hide 的话，它那块像素会被 DWM 留在
    // 合成结果里，把下面的预览一直盖住（看起来就是“一直卡在加载中”）；销毁也不行。
    // 改成缩到 1x1 再隐藏：尺寸一变 DWM 就会更新它的表面，留下的最多就一个像素。
    // ⚠️ 必须先藏掉里面的文字和进度条，否则布局的 minimumSize 会把窗口顶回去，
    // 缩不动（踩过）。
    if (m_loadingView) {
        if (m_loadingLabel) m_loadingLabel->hide();
        if (m_loadingProgress) m_loadingProgress->hide();
        m_loadingView->setGeometry(0, 0, 1, 1);
        m_loadingView->hide();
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

void WallpaperPlayer::beginWindowChange()
{
    // 只有网页/场景壁纸需要这层遮挡：视频/图片预览都是普通 Qt widget，拖拽时会正常重绘。
    if (m_current.kind != WallpaperKind::Web && m_current.kind != WallpaperKind::Scene) return;
    if (m_windowChanging) return;
    m_windowChanging = true;
    showLoading(QStringLiteral("正在加载壁纸..."));
}

void WallpaperPlayer::endWindowChange()
{
    if (!m_windowChanging) return;
    m_windowChanging = false;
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
        if (m_windowChanging) return;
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
    m_nativeVideoHost = window;
    if (m_nativeVideoHost && m_loadingView) {
        m_loadingView->setAttribute(Qt::WA_NativeWindow);
    }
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
    // WebView2 is a native child window. Clearing its page does not remove
    // the native surface from the preview stack, so hide every inactive view
    // before another wallpaper type is selected.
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
        return true;
    }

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
        hideLoading();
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
        hideLoading();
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
    hideLoading();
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
        if (!m_playbackPaused && generation == m_playGeneration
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
    // 只在加载层真的在用时才让它跟随尺寸；收起时它被缩成 1x1 挪在角落，
    // 不能在这里又被拉回全尺寸。
    if (m_loadingView && m_loadingVisible) {
        m_loadingView->setGeometry(rect());
        syncNativeChildToParent(this, m_loadingView);
    }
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
