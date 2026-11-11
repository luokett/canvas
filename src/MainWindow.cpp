#include "MainWindow.h"

#include "WallpaperImporter.h"
#include "WallpaperPlayer.h"
#include "RoseUi.h"
#include "WorkshopDownloadService.h"
#include "WorkshopMarketDialog.h"
#include "shell/CanvasShellHostClient.h"
#include "update/UpdateChecker.h"
#include "update/UpdateDialog.h"

#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QCursor>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QImage>
#include <QIcon>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QDateTime>
#include <QSplitter>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <QProgressBar>
#include <QResizeEvent>
#include <QScreen>
#include <QSlider>
#include <QShowEvent>
#include <QStandardPaths>
#include <QStatusBar>
#include <QSignalBlocker>
#include <QStackedLayout>
#include <QStackedWidget>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVector>
#include <QVBoxLayout>
#include <QToolButton>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>

#include <functional>
#include <climits>
#include <atomic>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#include <shobjidl.h>
#endif


namespace {
#ifdef Q_OS_WIN
constexpr wchar_t kAutoStartValueName[] = L"DesktopCanvas";

// 桌面壁纸挂在 DefView 下，那层收不到鼠标事件（被图标层和普通窗口吃掉），
// 所以按键状态得靠低级鼠标钩子（WH_MOUSE_LL）截获。钩子是全局的、只读不改，
// 回调里只记一个位掩码，开销可以忽略。
// 掩码沿用 Qt 的 Qt::MouseButton 值（左1 右2 中4），好直接喂给 WebWallGL。
std::atomic<int> g_mouseHookButtons {0};
HHOOK g_mouseHook = nullptr;

LRESULT CALLBACK mouseHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION) {
        auto *info = reinterpret_cast<MSLLHOOKSTRUCT *>(lParam);
        // 有些鼠标把按键状态放在 mouseData 高位。
        const DWORD extra = (info->mouseData >> 16) & 0xFFFF;
        int mask = g_mouseHookButtons.load(std::memory_order_relaxed);
        const int kLeft = 1, kRight = 2, kMiddle = 4;
        switch (wParam) {
        case WM_LBUTTONDOWN: mask |= kLeft; break;
        case WM_LBUTTONUP:   mask &= ~kLeft; break;
        case WM_RBUTTONDOWN: mask |= kRight; break;
        case WM_RBUTTONUP:   mask &= ~kRight; break;
        case WM_MBUTTONDOWN: mask |= kMiddle; break;
        case WM_MBUTTONUP:   mask &= ~kMiddle; break;
        case WM_XBUTTONDOWN:
            if (extra == XBUTTON1) mask |= 8;
            else if (extra == XBUTTON2) mask |= 16;
            break;
        case WM_XBUTTONUP:
            if (extra == XBUTTON1) mask &= ~8;
            else if (extra == XBUTTON2) mask &= ~16;
            break;
        default: break;
        }
        g_mouseHookButtons.store(mask, std::memory_order_relaxed);
    }
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
}

void ensureMouseHook()
{
    if (g_mouseHook) return;
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, mouseHookProc, GetModuleHandleW(nullptr), 0);
}

int mouseHookButtons()
{
    ensureMouseHook();
    return g_mouseHookButtons.load(std::memory_order_relaxed);
}

// Windows 把每个启动项的"启用/禁用"状态单独记在 StartupApproved\Run 里：
// 12 字节 REG_BINARY，首字节 2/6 = 启用、1/3 = 禁用，其后是时间戳。
// 只写 Run 键是不够的 —— 一旦这里被标成禁用（任务管理器/设置里关过一次，或系统写入），
// 开机就不会启动它，而且没有任何 UI 能反映出来（菜单只读 Run 键，会一直显示"已勾选"）。
void setStartupApprovedEnabled(bool enabled)
{
    QSettings approved(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"),
        QSettings::NativeFormat);
    if (enabled) {
        // 无记录 = 默认启用（等同从未在任务管理器里动过）。
        approved.remove(QString::fromWCharArray(kAutoStartValueName));
    } else {
        QByteArray disabled(12, '\0');
        disabled[0] = '\x03';
        approved.setValue(QString::fromWCharArray(kAutoStartValueName), disabled);
    }
    approved.sync();
}

bool startupApprovedEnabled()
{
    QSettings approved(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"),
        QSettings::NativeFormat);
    const QByteArray value = approved.value(QString::fromWCharArray(kAutoStartValueName)).toByteArray();
    if (value.isEmpty()) return true;   // 无记录 = 启用
    const unsigned char flag = static_cast<unsigned char>(value.at(0));
    return flag == 2 || flag == 6;      // 2/6 = 启用；1/3 = 禁用
}

bool setAutoStartEnabled(bool enabled)
{
    QSettings runSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"),
                          QSettings::NativeFormat);
    if (!enabled) {
        runSettings.remove(QString::fromWCharArray(kAutoStartValueName));
        runSettings.sync();
        setStartupApprovedEnabled(false);
        return true;
    }

    const QString executable = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    if (executable.isEmpty()) return false;
    runSettings.setValue(QString::fromWCharArray(kAutoStartValueName),
                         QStringLiteral("\"%1\"").arg(executable));
    runSettings.sync();
    if (runSettings.status() != QSettings::NoError) return false;
    setStartupApprovedEnabled(true);
    return true;
}

bool autoStartEnabled()
{
    QSettings runSettings(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"),
                          QSettings::NativeFormat);
    if (!runSettings.contains(QString::fromWCharArray(kAutoStartValueName))) return false;
    return startupApprovedEnabled();
}
#endif

QString importFilter()
{
    return QStringLiteral(
        "壁纸来源 (*.json *.pkg *.html *.htm *.mp4 *.webm *.mkv *.avi *.mov *.m4v *.png *.jpg *.jpeg *.bmp *.webp);;"
        "Wallpaper Engine 项目 (project.json);;"
        "场景包 (*.pkg);;"
        "视频 (*.mp4 *.webm *.mkv *.avi *.mov *.m4v);;"
        "图片 (*.png *.jpg *.jpeg *.bmp *.webp);;"
        "网页入口 (*.html *.htm);;"  
        "所有文件 (*.*)");
}

qreal defaultWebAudioVolume(const WallpaperItem &item)
{
    const QJsonObject properties = item.project.value(QStringLiteral("general")).toObject()
        .value(QStringLiteral("properties")).toObject();
    const QJsonValue value = properties.value(QStringLiteral("bgmvolume"))
        .toObject().value(QStringLiteral("value"));
    return value.isDouble() ? qBound<qreal>(0.0, value.toDouble() / 100.0, 1.0) : 1.0;
}

QString croppedStaticImagePath(const WallpaperItem &item, const QSize &outputSize)
{
    if (item.entryPath.isEmpty() || outputSize.isEmpty()) return {};

    QImageReader reader(item.entryPath);
    reader.setAutoTransform(true);
    const QImage source = reader.read();
    if (source.isNull()) return {};

    const QByteArray identity = QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
        .arg(item.entryPath).arg(QFileInfo(item.entryPath).lastModified().toMSecsSinceEpoch())
        .arg(outputSize.width()).arg(outputSize.height())
        .arg(item.scale, 0, 'f', 6).arg(item.offsetX, 0, 'f', 6).arg(item.offsetY, 0, 'f', 6)
        .toUtf8();
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/static-wallpapers");
    if (!QDir().mkpath(directory)) return {};
    const QString path = directory + QStringLiteral("/")
        + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".png");
    if (QFileInfo::exists(path) && QFileInfo(path).size() > 0) return path;

    const QSize base = source.size().scaled(outputSize, Qt::KeepAspectRatioByExpanding);
    const qreal scale = qMax<qreal>(1.0, item.scale);
    const qreal overflowX = qMax<qreal>(0.0, base.width() * scale - outputSize.width());
    const qreal overflowY = qMax<qreal>(0.0, base.height() * scale - outputSize.height());
    const qreal targetX = -overflowX / 2.0 + overflowX * item.offsetX / 200.0;
    const qreal targetY = -overflowY / 2.0 + overflowY * item.offsetY / 200.0;
    const qreal sourceScale = static_cast<qreal>(base.width()) / source.width();
    const QRectF sourceRect(
        -targetX / scale / sourceScale,
        -targetY / scale / sourceScale,
        outputSize.width() / scale / sourceScale,
        outputSize.height() / scale / sourceScale);
    const QRect crop = sourceRect.toAlignedRect().intersected(source.rect());
    if (crop.isEmpty()) return {};

    const QImage result = source.copy(crop).scaled(outputSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return result.save(path, "PNG") ? path : QString();
}

QIcon thumbnailForItem(const WallpaperItem &item)
{
    QString path = item.previewPath;
    if (path.isEmpty() && item.kind == WallpaperKind::Image) path = item.entryPath;
    // 视频没封面就现抽一帧（带缓存）—— 旧版本导入的项没有封面，这里也能补上。
    if (path.isEmpty() && item.kind == WallpaperKind::Video) {
        path = WallpaperImporter::videoThumbnail(item.entryPath, item.id);
    }
    if (path.isEmpty() || !QFileInfo::exists(path)) return {};

    QImageReader reader(path);
    reader.setAutoTransform(true);
    reader.setScaledSize(QSize(112, 70));
    const QImage image = reader.read();
    if (image.isNull()) return {};

    QPixmap tile(QSize(92, 58));
    tile.fill(QColor(QStringLiteral("#0a0d0f")));
    QPainter painter(&tile);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QPixmap pixmap = QPixmap::fromImage(image).scaled(
        tile.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    painter.drawPixmap((tile.width() - pixmap.width()) / 2,
                       (tile.height() - pixmap.height()) / 2, pixmap);
    return QIcon(tile);
}

QString customBrandFontFamily()
{
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + QStringLiteral("/fonts/DesktopCanvasBrand.ttf"),
        QStringLiteral("D:/VSCODE/字魂荧智 W5.ttf")
    };
    for (const QString &path : candidates) {
        if (!QFileInfo::exists(path)) continue;
        const int fontId = QFontDatabase::addApplicationFont(path);
        if (fontId < 0) continue;
        const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) return families.first();
    }
    return {};
}

// 预览区上的缓存提示条 = 一条斜纹警戒线，横在正中。
//
// 它与 RoseUi 里 Backdrop 边框上的装饰牌用的是同一套视觉语言（玫瑰底 + 浅色斜纹 +
// 墨色文字），但**只有这条线本身**：没有外框、没有底色面板、没有圆角。用户明确要求
// "除了警戒线以外的框都不要"。所以直接自绘，不用 RoseUi::Panel。
//
// 条纹间距固定，跟条高解耦：主界面那套小牌子的间距是按牌高算的（height*2.2），
// 铺到一条上千像素的长带上就成了几十个一样大的斜块，像贴图。
//
// 实测教训：条纹用 alpha 110 的浅粉压在玫瑰底上（#c36f8b），两者只差 ~12 个 RGB 值，
// 缩到预览里就是一条**纯粉色平带**，完全看不出斜纹（用户截图证实）。所以这里不靠
// 透明度做"含蓄"，而是给足明度差 —— 浅条接近白、底保持饱和玫瑰，斜纹才立得住。
class LoadingTapeLine final : public QWidget {
public:
    explicit LoadingTapeLine(QWidget *parent = nullptr) : QWidget(parent)
    {
        // 必须**半透明合成**，绝不能 WA_OpaquePaintEvent —— 这是"条子样式变差"的根因。
        //
        // 这条以 30fps 自刷（下面 m_timer），画法 RoseUi::paintGlitchBand 用的是
        // alpha 96~150 的半透明墨底，靠透出底下**实时更新的视频画面**才有玻璃
        // 故障带的质感。声明 opaque 之后 Qt 不再重绘条子底下的区域：每帧的半透明
        // 墨都叠在自己上一帧的残迹上，alpha 逐帧累积，几秒内就闷成一块不透明的
        // 死黑板。以前它只闪一两秒看不出；缓存提示一挂好几十秒，累积全发作。
        // 三个属性从旧的播放器内部条（WarningTapeBar，用户认可的那条）原样搬来：
        //   WA_TranslucentBackground —— 本控件没有不透明底板，逐像素 alpha 与底下
        //     的画面合成；
        //   WA_NoSystemBackground —— 别让系统再补一次背景；
        //   autoFillBackground(false) —— Qt 也别填调色板底色。
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAutoFillBackground(false);
        m_timer = new QTimer(this);
        m_timer->setInterval(33);                 // ~30fps，够顺滑又不费
        connect(m_timer, &QTimer::timeout, this, [this] {
            // 滚动相位按"一个间距"循环。间距现在是按带宽算的，所以这里不引用具体值，
            // 直接让相位在 [0,1) 之间转，绘制时再乘上实际 step —— 带宽变了滚动速度
            // 仍然是一个周期一秒多，不会因为条变宽就疯狂闪。
            m_phase += 0.9 / 60.0;
            if (m_phase >= 1.0) m_phase -= 1.0;
            update();
        });
        m_timer->setTimerType(Qt::CoarseTimer);
    }

    void setMessage(const QString &message) { m_message = message; update(); }
    QString message() const { return m_message; }
    // 24px：跟主界面那些牌子（24/28px）同高。横向比过 18/20/22/24/28/32（离线预览
    // tools/TapePreview.cpp），24 是"斜纹读得清、文字也读得清、整条不显笨重"的那个点。
    // 更矮文字糊，更高就成一块厚板子。
    static int lineHeight() { return 24; }

protected:
    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        // 只在显示时滚动：隐藏时停表，别为一个看不见的控件白刷帧。
        if (m_timer) m_timer->start();
    }
    void hideEvent(QHideEvent *event) override
    {
        if (m_timer) m_timer->stop();
        QWidget::hideEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        // 全部交给 RoseUi::paintWarningTapeScrolling —— 和主界面边框上那几块警示牌
        // 用的是同一份画法。之前在这里自己编过一套"圆柱 + 高饱和 + 文字衬底"，
        // 跟应用其它地方的视觉语言不搭，已删。
        //
        // 角度必须是 0：这条横贯整个预览区（上千像素），倾 1.5° 就会让两端各上下偏出
        // 二十来个像素 —— 端头被 clipRect 切掉，剩下一个角露着壁纸（用户截图里左边
        // 那道浅绿缝就是它），看着"斜的、没对齐"。主界面那些牌子能倾斜是因为它们短
        // （190~300px），1.5° 只偏几个像素。长条只有摆正才像"一条横贯的带子"。
        const QRectF tape = QRectF(rect()).adjusted(6.0, 0.0, -6.0, 0.0);
        RoseUi::paintWarningTapeScrolling(painter, tape, m_message, m_phase, 0.0);
    }

private:
    QTimer *m_timer = nullptr;
    // 滚动相位 [0,1)：RoseUi 那边按带宽算出斜纹间距后乘上它，所以带宽变化只影响
    // 走一格的距离，不影响走一格要多久。
    qreal m_phase = 0.0;
    QString m_message;
};

} // namespace

class WallpaperListDelegate final : public QStyledItemDelegate {
public:
    explicit WallpaperListDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(76);
        return size;
    }

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);

        const QRect card = option.rect.adjusted(3, 3, -3, -3);
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? QColor(195, 111, 139, 150)
                                   : hovered ? QColor(195, 111, 139, 58)
                                              : QColor(17, 30, 48, 150));
        painter->drawRoundedRect(card, 8, 8);

        if (selected) {
            painter->setBrush(QColor(245, 220, 226, 245));
            painter->drawRoundedRect(QRect(card.left(), card.top() + 12, 3, card.height() - 24), 1.5, 1.5);
        }

        const QRect imageRect(card.left() + 10, card.top() + 9, 92, 58);
        painter->save();
        QPainterPath imagePath;
        imagePath.addRoundedRect(QRectF(imageRect), 6, 6);
        painter->setClipPath(imagePath);
        const QPixmap thumbnail = index.data(Qt::DecorationRole).value<QIcon>().pixmap(
            imageRect.size(), QIcon::Normal, QIcon::Off);
        if (!thumbnail.isNull()) {
            painter->drawPixmap(imageRect, thumbnail);
        } else {
            painter->fillRect(imageRect, QColor(17, 30, 48, 235));
        }
        painter->restore();

        const QStringList lines = index.data(Qt::DisplayRole).toString().split(QLatin1Char('\n'));
        const QString title = lines.value(0);
        const QString kind = lines.value(1);
        const QRect textRect(imageRect.right() + 12, card.top() + 12,
                             card.right() - imageRect.right() - 22, card.height() - 20);

        QFont titleFont = option.font;
        titleFont.setPointSizeF(qMax<qreal>(10.5, option.font.pointSizeF() + 0.5));
        titleFont.setWeight(QFont::DemiBold);
        painter->setFont(titleFont);
        painter->setPen(selected ? QColor(QStringLiteral("#111e30"))
                                 : QColor(QStringLiteral("#f5dce2")));
        painter->drawText(textRect.adjusted(0, 0, 0, -20),
                          Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                          painter->fontMetrics().elidedText(title, Qt::ElideRight, textRect.width()));

        QFont kindFont = option.font;
        kindFont.setPointSizeF(qMax<qreal>(9.5, option.font.pointSizeF()));
        painter->setFont(kindFont);
        painter->setPen(selected ? QColor(QStringLiteral("#111e30"))
                                 : QColor(QStringLiteral("#9aa4b0")));
        painter->drawText(textRect.adjusted(0, 28, 0, 0),
                          Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine, kind);
        painter->restore();
    }
};

class FixedAspectContainer final : public QWidget {
public:
    FixedAspectContainer(QWidget *parent, qreal aspect)
        : QWidget(parent), m_aspect(qMax<qreal>(0.1, aspect))
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        // No WA_TranslucentBackground here. It is unsupported for child widgets:
        // on Windows Qt fills such a window with a screen copy of whatever was
        // under it and never refreshes it, which showed up as a second, smaller
        // copy of the preview. A plain child widget already lets its parents'
        // painting (the rose backdrop) show through.
    }

    void setContent(QWidget *content)
    {
        m_content = content;
        if (m_content) {
            m_content->setParent(this);
            m_content->show();
            updateContentGeometry();
        }
    }

    // 画布尺寸变化时回调，用来收尾清理（清掉中间尺寸留下的旧像素）。
    std::function<void()> contentGeometryChanged;

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        updateContentGeometry();
    }

private:
    void updateContentGeometry()
    {
        if (!m_content) return;
        const QSize available = size();
        int width = available.width();
        int height = qRound(width / m_aspect);
        if (height > available.height()) {
            height = available.height();
            width = qRound(height * m_aspect);
        }
        const QRect target((available.width() - width) / 2,
                           (available.height() - height) / 2,
                           qMax(0, width), qMax(0, height));
        if (target == m_content->geometry()) return;
        m_content->setGeometry(target);
        // 画布尺寸真的变了：外面拿它当"预览区域动过了"的信号（带节流）。
        if (contentGeometryChanged) contentGeometryChanged();
    }

    QWidget *m_content = nullptr;
    qreal m_aspect = 16.0 / 9.0;
};

class CanvasAdjustOverlay final : public QWidget {
public:
    explicit CanvasAdjustOverlay(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMouseTracking(true);
        // No WA_TranslucentBackground here: it is unsupported for child widgets
        // and turns the overlay into a native window that keeps stale copies of
        // the preview picture instead of showing it through. The overlay is
        // parented to the player's image surface, so simply not painting the
        // background is enough to stay transparent over the picture.
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_StyledBackground, false);
        setAutoFillBackground(false);
        setAttribute(Qt::WA_TransparentForMouseEvents, false);
    }

    void setDisplayAspect(qreal aspect)
    {
        if (aspect > 0.1) m_displayAspect = aspect;
        update();
    }

    void setSourceAspect(qreal aspect)
    {
        if (aspect > 0.1) m_sourceAspect = aspect;
        update();
    }

    void setPresentation(qreal scale, qreal offsetX, qreal offsetY)
    {
        m_scale = qBound<qreal>(1.0, scale, 8.0);
        m_offsetX = offsetX;
        m_offsetY = offsetY;
        const QRectF viewport = canvasRect();
        if (!viewport.isEmpty()) {
            const QRectF frame = frameFromPresentation(viewport);
            m_selection = normalizedFrame(frame, viewport);
            m_hasSelection = true;
        }
        update();
    }

    qreal scale() const { return m_scale; }
    qreal offsetX() const { return m_offsetX; }
    qreal offsetY() const { return m_offsetY; }
    std::function<void()> changed;

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        const QRectF viewport = canvasRect();
        if (!m_hasSelection && !viewport.isEmpty()) {
            m_selection = normalizedFrame(frameFromPresentation(viewport), viewport);
            m_hasSelection = true;
        }
        update();
    }

    void paintEvent(QPaintEvent *) override
    {
        if (!m_enabled) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const QRectF frame = cropFrame();

        // Keep the preview completely visible. The frame is guidance only; it
        // must not create a dark rectangle over the wallpaper.
        QPen shadowPen(QColor(17, 30, 48, 225));
        shadowPen.setWidth(5);
        painter.setPen(shadowPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(frame);

        QPen pen(QColor(195, 111, 139, 255));
        pen.setWidth(2);
        painter.setPen(pen);
        painter.drawRect(frame);

        painter.setPen(QPen(QColor(17, 30, 48, 245), 1));
        painter.setBrush(QColor(227, 160, 179, 255));
        const QVector<QPointF> points = handles(frame);
        for (int index = 0; index < points.size(); ++index) {
            const bool corner = (index % 2) == 0;
            painter.drawEllipse(points.at(index), corner ? 5.5 : 4.5, corner ? 5.5 : 4.5);
        }
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (!m_enabled || event->button() != Qt::LeftButton) {
            event->ignore();
            return;
        }

        const QRectF viewport = canvasRect();
        const QRectF frame = cropFrame();
        const QPointF position = event->position();
        if (!viewport.contains(position)) {
            event->ignore();
            return;
        }

        m_start = position;
        m_startFrame = frame;
        m_resizeHandle = handleAt(position);
        const bool frameFillsViewport = frame.width() >= viewport.width() - 2.0 &&
            frame.height() >= viewport.height() - 2.0;
        m_dragMode = m_resizeHandle >= 0 ? DragMode::Resize
            : (!frameFillsViewport && frame.contains(position) ? DragMode::Move : DragMode::Create);
        m_dragChanged = false;
        grabMouse();
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_enabled) return;
        if (!(event->buttons() & Qt::LeftButton) || m_dragMode == DragMode::None) {
            updateCursor(event->position());
            return;
        }

        if (QLineF(event->position(), m_start).length() < 3.0) return;
        const QRectF frame = m_dragMode == DragMode::Create
            ? frameFromAnchor(m_start, event->position())
            : m_dragMode == DragMode::Move
                ? frameFromMove(m_startFrame, event->position() - m_start)
                : frameFromHandle(m_startFrame, m_resizeHandle, event->position());
        const QRectF previous = cropFrame();
        setSelectionFrame(frame);
        m_dragChanged = m_dragChanged || !sameFrame(previous, cropFrame());
        update();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && m_dragMode != DragMode::None) {
            const bool commit = m_dragChanged;
            if (commit) commitSelection();
            m_dragMode = DragMode::None;
            m_resizeHandle = -1;
            m_dragChanged = false;
            releaseMouse();
            updateCursor(event->position());
            if (commit && changed) changed();
            event->accept();
            return;
        }
        event->ignore();
    }

private:
    enum class DragMode { None, Create, Move, Resize };

    QRectF canvasRect() const
    {
        // The selection must use the complete preview image area. An inset
        // here makes it impossible to crop exactly to any image edge.
        const QRectF bounds = rect();
        return bounds;
    }

    QRectF cropFrame() const
    {
        const QRectF viewport = canvasRect();
        return selectionFrame(viewport);
    }

    QRectF frameFromPresentation(const QRectF &viewport) const
    {
        const qreal scale = qBound<qreal>(1.0, m_scale, 8.0);
        const qreal width = viewport.width() / scale;
        const qreal height = viewport.height() / scale;
        const qreal baseWidth = m_sourceAspect > m_displayAspect
            ? viewport.height() * m_sourceAspect : viewport.width();
        const qreal baseHeight = m_sourceAspect > m_displayAspect
            ? viewport.height() : viewport.width() / m_sourceAspect;
        const qreal baseLeft = (viewport.width() - baseWidth) / 2.0;
        const qreal baseTop = (viewport.height() - baseHeight) / 2.0;
        const qreal overflowX = baseWidth - width;
        const qreal overflowY = baseHeight - height;
        // The frame is the visible part of the transformed image. A positive
        // presentation offset moves the image right/down, so the visible
        // frame moves left/up by the same amount.
        const QRectF frame(baseLeft + overflowX * (100.0 - m_offsetX) / 200.0,
                           baseTop + overflowY * (100.0 - m_offsetY) / 200.0,
                           width, height);
        return frame.intersected(viewport);
    }

    QRectF selectionFrame(const QRectF &viewport) const
    {
        if (!m_hasSelection || m_selection.width() <= 0.0 || m_selection.height() <= 0.0) {
            return frameFromPresentation(viewport);
        }
        return {viewport.left() + m_selection.left() * viewport.width(),
                viewport.top() + m_selection.top() * viewport.height(),
                m_selection.width() * viewport.width(),
                m_selection.height() * viewport.height()};
    }

    static QRectF normalizedFrame(const QRectF &frame, const QRectF &viewport)
    {
        const qreal left = (frame.left() - viewport.left()) / viewport.width();
        const qreal top = (frame.top() - viewport.top()) / viewport.height();
        const qreal width = frame.width() / viewport.width();
        const qreal height = frame.height() / viewport.height();
        const qreal epsilon = 0.0001;
        if (qAbs(left) < epsilon && qAbs(top) < epsilon
            && qAbs(width - 1.0) < epsilon && qAbs(height - 1.0) < epsilon) {
            return {0.0, 0.0, 1.0, 1.0};
        }
        return {qBound<qreal>(0.0, left, 1.0), qBound<qreal>(0.0, top, 1.0),
                qBound<qreal>(0.0, width, 1.0), qBound<qreal>(0.0, height, 1.0)};
    }

    static QVector<QPointF> handles(const QRectF &frame)
    {
        const qreal centerX = frame.center().x();
        const qreal centerY = frame.center().y();
        return {
            frame.topLeft(), {centerX, frame.top()}, frame.topRight(),
            {frame.right(), centerY}, frame.bottomRight(), {centerX, frame.bottom()},
            frame.bottomLeft(), {frame.left(), centerY}
        };
    }

    static bool sameFrame(const QRectF &left, const QRectF &right)
    {
        return qAbs(left.left() - right.left()) < 0.01 &&
            qAbs(left.top() - right.top()) < 0.01 &&
            qAbs(left.width() - right.width()) < 0.01 &&
            qAbs(left.height() - right.height()) < 0.01;
    }

    int handleAt(const QPointF &position) const
    {
        const QVector<QPointF> points = handles(cropFrame());
        for (int index = 0; index < points.size(); ++index) {
            if (QLineF(points.at(index), position).length() <= 18.0) return index;
        }
        return -1;
    }

    QRectF frameFromAnchor(const QPointF &anchor, const QPointF &position) const
    {
        const qreal dx = position.x() - anchor.x();
        const qreal dy = position.y() - anchor.y();
        const qreal directionX = dx >= 0.0 ? 1.0 : -1.0;
        const qreal directionY = dy >= 0.0 ? 1.0 : -1.0;
        const qreal maximum = maximumFrameWidth(anchor, directionX, directionY);
        const qreal minimum = minimumFrameWidth(maximum);
        const qreal requested = qMax(qAbs(dx), qAbs(dy) * m_displayAspect);
        const qreal width = qBound(minimum, requested, maximum);
        const qreal height = width / m_displayAspect;
        const qreal left = directionX > 0.0 ? anchor.x() : anchor.x() - width;
        const qreal top = directionY > 0.0 ? anchor.y() : anchor.y() - height;
        return {left, top, width, height};
    }

    QRectF frameFromHandle(const QRectF &startFrame, int handle, const QPointF &position) const
    {
        if (handle == 1 || handle == 5) {
            const qreal directionY = handle == 1 ? -1.0 : 1.0;
            const qreal anchorY = handle == 1 ? startFrame.bottom() : startFrame.top();
            const qreal verticalLimit = directionY > 0.0
                ? canvasRect().bottom() - anchorY : anchorY - canvasRect().top();
            const qreal horizontalLimit = 2.0 * qMin(startFrame.center().x() - canvasRect().left(),
                                                     canvasRect().right() - startFrame.center().x());
            const qreal maximumHeight = qMin(verticalLimit, horizontalLimit / m_displayAspect);
            const qreal height = qBound(minimumFrameWidth(maximumHeight * m_displayAspect)
                                           / m_displayAspect,
                                       qAbs(position.y() - anchorY), maximumHeight);
            const qreal width = height * m_displayAspect;
            return {startFrame.center().x() - width / 2.0,
                    directionY > 0.0 ? anchorY : anchorY - height, width, height};
        }

        if (handle == 3 || handle == 7) {
            const qreal directionX = handle == 3 ? 1.0 : -1.0;
            const qreal anchorX = handle == 3 ? startFrame.left() : startFrame.right();
            const qreal horizontalLimit = directionX > 0.0
                ? canvasRect().right() - anchorX : anchorX - canvasRect().left();
            const qreal verticalLimit = 2.0 * qMin(startFrame.center().y() - canvasRect().top(),
                                                   canvasRect().bottom() - startFrame.center().y());
            const qreal maximumWidth = qMin(horizontalLimit, verticalLimit * m_displayAspect);
            const qreal width = qBound(minimumFrameWidth(maximumWidth),
                                       qAbs(position.x() - anchorX), maximumWidth);
            const qreal height = width / m_displayAspect;
            return {directionX > 0.0 ? anchorX : anchorX - width,
                    startFrame.center().y() - height / 2.0, width, height};
        }

        const int corner = handle == 0 ? 0
            : handle == 2 ? 1
            : handle == 6 ? 2
                          : 3;
        const QPointF anchor = corner == 0 ? startFrame.bottomRight()
            : corner == 1 ? startFrame.bottomLeft()
            : corner == 2 ? startFrame.topRight()
                          : startFrame.topLeft();
        const qreal directionX = corner == 0 || corner == 2 ? -1.0 : 1.0;
        const qreal directionY = corner == 0 || corner == 1 ? -1.0 : 1.0;
        const qreal maximum = maximumFrameWidth(anchor, directionX, directionY);
        const qreal minimum = minimumFrameWidth(maximum);
        const qreal horizontalExtent = qMax<qreal>(0.0, directionX * (position.x() - anchor.x()));
        const qreal verticalExtent = qMax<qreal>(0.0, directionY * (position.y() - anchor.y()));
        const qreal requested = qMax(horizontalExtent, verticalExtent * m_displayAspect);
        const qreal width = qBound(minimum, requested, maximum);
        const qreal height = width / m_displayAspect;
        return {directionX > 0.0 ? anchor.x() : anchor.x() - width,
                directionY > 0.0 ? anchor.y() : anchor.y() - height, width, height};
    }

    qreal maximumFrameWidth(const QPointF &anchor, qreal directionX, qreal directionY) const
    {
        const QRectF viewport = canvasRect();
        const qreal horizontal = directionX > 0.0 ? viewport.right() - anchor.x() : anchor.x() - viewport.left();
        const qreal vertical = directionY > 0.0 ? viewport.bottom() - anchor.y() : anchor.y() - viewport.top();
        return qMax<qreal>(1.0, qMin(horizontal, vertical * m_displayAspect));
    }

    qreal minimumFrameWidth(qreal maximum) const
    {
        return qMin(maximum, 48.0);
    }

    QRectF frameFromMove(const QRectF &startFrame, const QPointF &delta) const
    {
        const QRectF viewport = canvasRect();
        const qreal left = qBound(viewport.left(), startFrame.left() + delta.x(),
                                  viewport.right() - startFrame.width());
        const qreal top = qBound(viewport.top(), startFrame.top() + delta.y(),
                                 viewport.bottom() - startFrame.height());
        return {left, top, startFrame.width(), startFrame.height()};
    }

    void setSelectionFrame(const QRectF &candidate)
    {
        const QRectF viewport = canvasRect();
        if (viewport.isEmpty() || candidate.isEmpty()) return;
        const qreal maximumWidth = viewport.width();
        const qreal minimumWidth = qMin(maximumWidth, 48.0);
        const qreal width = qBound(minimumWidth, candidate.width(), maximumWidth);
        const qreal height = width / m_displayAspect;
        const qreal left = qBound(viewport.left(), candidate.left(), viewport.right() - width);
        const qreal top = qBound(viewport.top(), candidate.top(), viewport.bottom() - height);
        m_selection = normalizedFrame({left, top, width, height}, viewport);
        m_hasSelection = true;
    }

    void commitSelection()
    {
        const QRectF viewport = canvasRect();
        const QRectF frame = selectionFrame(viewport);
        if (viewport.isEmpty() || frame.isEmpty()) return;
        const bool fullSelection = frame.left() <= viewport.left() + 0.5
            && frame.top() <= viewport.top() + 0.5
            && frame.right() >= viewport.right() - 0.5
            && frame.bottom() >= viewport.bottom() - 0.5;
        if (fullSelection) {
            m_selection = {0.0, 0.0, 1.0, 1.0};
            m_scale = 1.0;
            m_offsetX = 0.0;
            m_offsetY = 0.0;
            return;
        }
        m_scale = qBound<qreal>(1.0, viewport.width() / frame.width(), 8.0);
        const qreal overflowX = viewport.width() - frame.width();
        const qreal overflowY = viewport.height() - frame.height();
        m_offsetX = overflowX > 0.0
            ? 100.0 - (frame.left() - viewport.left()) * 200.0 / overflowX
            : 0.0;
        m_offsetY = overflowY > 0.0
            ? 100.0 - (frame.top() - viewport.top()) * 200.0 / overflowY
            : 0.0;
    }

    void updateCursor(const QPointF &position)
    {
        if (!m_enabled || !canvasRect().contains(position)) {
            unsetCursor();
            return;
        }
        const int handle = handleAt(position);
        if (handle == 0 || handle == 4) setCursor(Qt::SizeFDiagCursor);
        else if (handle == 2 || handle == 6) setCursor(Qt::SizeBDiagCursor);
        else if (handle == 1 || handle == 5) setCursor(Qt::SizeVerCursor);
        else if (handle == 3 || handle == 7) setCursor(Qt::SizeHorCursor);
        else if (cropFrame().contains(position)) setCursor(Qt::SizeAllCursor);
        else setCursor(Qt::CrossCursor);
    }

public:
    void setEnabledForItem(bool enabled) { m_enabled = enabled; setVisible(enabled); }

private:
    qreal m_displayAspect = 16.0 / 9.0;
    qreal m_sourceAspect = 16.0 / 9.0;
    bool m_enabled = false;
    DragMode m_dragMode = DragMode::None;
    int m_resizeHandle = -1;
    bool m_dragChanged = false;
    bool m_hasSelection = false;
    qreal m_scale = 1.0, m_offsetX = 0.0, m_offsetY = 0.0;
    QPointF m_start;
    QRectF m_startFrame;
    QRectF m_selection{0.0, 0.0, 1.0, 1.0};
};



MainWindow::MainWindow()
{
    setWindowIcon(QApplication::windowIcon());
    const QString customFont = customBrandFontFamily();
    setWindowTitle(QStringLiteral("桌面画布"));
    // 窗口尺寸 —— 2026-10-11 按用户要求整体调小一档（最小 960x640、默认上限 1200x780）。
    // 【后路】上一版数值：最小 1120x720、默认 qBound(760, min(1380, 屏宽-24), 1380)
    //          x qBound(420, min(900, 屏高-24), 900)。改毁时把下面两行改回这组数即可。
    setMinimumSize(960, 640);
    const QScreen *primaryScreen = QGuiApplication::primaryScreen();
    QSize availableSize = primaryScreen
        ? primaryScreen->availableGeometry().size()
        : QSize(1240, 820);
    if (primaryScreen) {
        const qreal deviceScale = qMax<qreal>(1.0, primaryScreen->devicePixelRatio());
        availableSize = QSize(qRound(availableSize.width() / deviceScale),
                              qRound(availableSize.height() / deviceScale));
    }
    resize(qBound(760, qMin(1200, availableSize.width() - 24), 1200),
           qBound(420, qMin(780, availableSize.height() - 24), 780));
    move(0, 0);
    setStyleSheet(RoseUi::styleSheet());
    auto *central = new RoseUi::Backdrop(this);
    m_roseBackdrop = static_cast<RoseUi::Backdrop *>(central);
    m_moveResumeTimer = new QTimer(this);
    m_moveResumeTimer->setSingleShot(true);
    m_moveResumeTimer->setInterval(180);
    connect(m_moveResumeTimer, &QTimer::timeout, this, [this] {
        if (m_roseBackdrop) m_roseBackdrop->setAnimating(true);
        refreshAfterWindowChange();
    });
    central->setObjectName(QStringLiteral("centralWorkspace"));
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(14, 8, 14, 8);
    root->setSpacing(6);

    auto *headerPanel = new RoseUi::Panel(central);
    headerPanel->setObjectName(QStringLiteral("headerPanel"));
    headerPanel->setProperty("roseTitle", "CLASSIFIED");
    headerPanel->setFixedHeight(84);
    auto *header = new QHBoxLayout(headerPanel);
    header->setContentsMargins(16, 16, 16, 8);
    header->setSpacing(12);
    auto *brandMark = new QLabel(central);
    brandMark->setObjectName(QStringLiteral("brandMark"));
    brandMark->setFixedSize(40, 40);
    brandMark->setAlignment(Qt::AlignCenter);
    brandMark->setPixmap(QApplication::windowIcon().pixmap(QSize(32, 32)));
    header->addWidget(brandMark);
    auto *brand = new QVBoxLayout;
    brand->setSpacing(1);
    auto *brandKicker = new QLabel(QStringLiteral("动态壁纸工作台"), central);
    brandKicker->setObjectName(QStringLiteral("brandKicker"));
    auto *brandTitle = new QLabel(QStringLiteral("桌面画布"), central);
    brandTitle->setObjectName(QStringLiteral("brandTitle"));
    if (!customFont.isEmpty()) {
        QFont brandFont(customFont);
        brandFont.setPixelSize(21);
        brandFont.setWeight(QFont::Bold);
        brandTitle->setFont(brandFont);
    }
    brand->addWidget(brandKicker);
    brand->addWidget(brandTitle);
    header->addLayout(brand);
    header->addStretch();
    auto *settingsButton = new RoseUi::Button(QString(), central);
    settingsButton->setObjectName(QStringLiteral("settingsAction"));
    settingsButton->setIcon(RoseUi::settingsIcon(22));
    settingsButton->setIconSize(QSize(22, 22));
    settingsButton->setFixedSize(38, 38);
    settingsButton->setToolTip(QStringLiteral("壁纸与应用设置"));
    auto *settingsMenu = new QMenu(settingsButton);
    auto *autoStartAction = settingsMenu->addAction(QStringLiteral("开机启动"));
    autoStartAction->setCheckable(true);
#ifdef Q_OS_WIN
    autoStartAction->setChecked(autoStartEnabled());
#else
    autoStartAction->setEnabled(false);
#endif
    settingsMenu->addSeparator();
    auto *shortcutAction = settingsMenu->addAction(QStringLiteral("创建桌面快捷方式"));
    settingsMenu->addSeparator();
    auto *checkUpdateAction = settingsMenu->addAction(QStringLiteral("检查更新"));
    auto *versionAction = settingsMenu->addAction(
        QStringLiteral("当前版本 %1").arg(UpdateChecker::currentVersion()));
    versionAction->setEnabled(false);
    // Pop the menu manually so the icon button keeps a clean comic look instead
    // of QPushButton painting a dropdown indicator on top of it.
    connect(settingsButton, &QPushButton::clicked, this,
            [settingsButton, settingsMenu, autoStartAction] {
#ifdef Q_OS_WIN
        // 外部（任务管理器/系统设置）可能改过启动项状态，弹出前刷新勾选，避免显示过期状态。
        const QSignalBlocker blocker(autoStartAction);
        autoStartAction->setChecked(autoStartEnabled());
#endif
        settingsMenu->exec(settingsButton->mapToGlobal(QPoint(0, settingsButton->height() + 2)));
    });
    header->addWidget(settingsButton, 0, Qt::AlignVCenter);
    auto *supportButton = new RoseUi::Button(QStringLiteral("赞助支持"), central);
    supportButton->setObjectName(QStringLiteral("supportAction"));
    supportButton->setProperty("role", "secondary");
    supportButton->setToolTip(QStringLiteral("支持桌面画布项目"));
    header->addWidget(supportButton, 0, Qt::AlignVCenter);
    root->addWidget(headerPanel);

    
    auto *toolbarPanel = new RoseUi::Panel(central);
    toolbarPanel->setObjectName(QStringLiteral("toolbarPanel"));
    toolbarPanel->setFixedHeight(80);
    auto *toolbarStack = new QVBoxLayout(toolbarPanel);
    toolbarStack->setContentsMargins(16, 2, 16, 10);
    toolbarStack->setSpacing(1);
    auto *libraryToggle = new QToolButton(toolbarPanel);
    libraryToggle->setText(QStringLiteral("‹"));
    libraryToggle->setFixedSize(30, 30);
    libraryToggle->setToolTip(QStringLiteral("收起壁纸库"));
    auto *actionTitle = new RoseUi::GraffitiTitle(QStringLiteral("ACTION"), toolbarPanel);
    toolbarStack->addWidget(actionTitle, 0, Qt::AlignLeft);
    auto *toolbarRow = new QWidget(toolbarPanel);
    toolbarRow->setObjectName(QStringLiteral("actionRow"));
    toolbarRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *toolbar = new QHBoxLayout(toolbarRow);
    toolbar->setContentsMargins(0, 0, 0, 0);
    toolbar->setSpacing(10);
    toolbar->addWidget(libraryToggle, 0, Qt::AlignVCenter);
    auto *importButton = new RoseUi::Button(QStringLiteral("导入壁纸"), toolbarPanel);
    importButton->setObjectName(QStringLiteral("primaryAction"));
    importButton->setProperty("role", "primary");
    auto *importMenu = new QMenu(importButton);
    auto *importFolderAction = importMenu->addAction(QStringLiteral("导入文件夹"));
    auto *importFileAction = importMenu->addAction(QStringLiteral("导入文件"));
    importMenu->addAction(QStringLiteral("壁纸来源中心"));
    importButton->setMenu(importMenu);
    auto *marketButton = new RoseUi::Button(QStringLiteral("壁纸来源"), toolbarPanel);
    marketButton->setObjectName(QStringLiteral("sourceAction"));
    marketButton->setProperty("role", "source");
    marketButton->setToolTip(QStringLiteral("浏览壁纸网站并下载导入"));

    auto *removeButton = new RoseUi::Button(QStringLiteral("删除"), toolbarPanel);
    removeButton->setObjectName(QStringLiteral("dangerAction"));
    removeButton->setProperty("role", "danger");
    removeButton->setToolTip(QStringLiteral("从壁纸库移除选中项目"));
    auto *applyButton = new RoseUi::Button(QStringLiteral("设为壁纸"), toolbarPanel);
    applyButton->setObjectName(QStringLiteral("primaryAction"));
    applyButton->setProperty("role", "primary");
    applyButton->setToolTip(QStringLiteral("将选中的壁纸应用到桌面"));
    auto *stopButton = new RoseUi::Button(QStringLiteral("停止壁纸"), toolbarPanel);
    stopButton->setProperty("role", "stop");
    stopButton->setToolTip(QStringLiteral("停止当前桌面壁纸"));
    // Keep every action at its natural width so the labels never elide, and pin
    // the whole row to the left instead of squeezing the buttons into the panel.
    const auto placeAction = [toolbar](RoseUi::Button *button) {
        button->setFixedHeight(32);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        toolbar->addWidget(button, 0, Qt::AlignVCenter);
    };
    placeAction(importButton);
    placeAction(marketButton);
    placeAction(removeButton);
    placeAction(stopButton);
    placeAction(applyButton);
    // Absorb the remaining width so the actions stay packed against the left
    // edge instead of having the extra space spread between them.
    toolbar->addStretch(1);
    toolbarStack->addWidget(toolbarRow, 1);
    root->addWidget(toolbarPanel);

    auto *splitter = new QSplitter(Qt::Horizontal, central);
    splitter->setHandleWidth(8);
    auto *libraryPanel = new RoseUi::Panel(splitter);
    libraryPanel->setObjectName(QStringLiteral("libraryPanel"));
    libraryPanel->setMinimumWidth(0);
    auto *libraryLayout = new QVBoxLayout(libraryPanel);
    libraryLayout->setContentsMargins(14, 14, 14, 14);
    libraryLayout->setSpacing(11);
    auto *libraryHeader = new QHBoxLayout;
    m_libraryCount = new QLabel(libraryPanel);
    m_libraryCount->setObjectName(QStringLiteral("mutedLabel"));
    libraryHeader->addStretch();
    libraryHeader->addWidget(m_libraryCount);
    libraryLayout->addLayout(libraryHeader);
    m_librarySearch = new QLineEdit(libraryPanel);
    m_librarySearch->setPlaceholderText(QStringLiteral("搜索标题或类型"));
    m_librarySearch->setClearButtonEnabled(true);
    libraryLayout->addWidget(m_librarySearch);
    m_libraryList = new QListWidget(libraryPanel);
    m_libraryList->setIconSize(QSize(92, 58));
    m_libraryList->setSpacing(4);
    m_libraryList->setItemDelegate(new WallpaperListDelegate(m_libraryList));
    m_libraryList->setUniformItemSizes(true);
    m_libraryList->setTextElideMode(Qt::ElideRight);
    libraryLayout->addWidget(m_libraryList, 1);

    auto *right = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(10);

    auto *workspaceHeaderPanel = new RoseUi::Panel(right);
    workspaceHeaderPanel->setObjectName(QStringLiteral("workspaceHeader"));
    workspaceHeaderPanel->setProperty("roseTitle", "LIVE SCENE");
    workspaceHeaderPanel->setFixedHeight(64);
    auto *workspaceHeader = new QHBoxLayout(workspaceHeaderPanel);
    workspaceHeader->setContentsMargins(14, 14, 14, 6);
    workspaceHeader->setSpacing(10);
    auto *workspaceIdentity = new QVBoxLayout;
    workspaceIdentity->setSpacing(1);
    m_titleLabel = new QLabel(QStringLiteral("未选择壁纸"), right);
    m_titleLabel->setObjectName(QStringLiteral("wallpaperTitle"));
    m_infoLabel = new QLabel(QStringLiteral("从左侧壁纸库选择一个项目开始预览"), right);
    m_infoLabel->setObjectName(QStringLiteral("detailLabel"));
    m_infoLabel->setWordWrap(true);
    workspaceIdentity->addWidget(m_titleLabel);
    workspaceIdentity->addWidget(m_infoLabel);
    workspaceHeader->addLayout(workspaceIdentity, 1);
    //auto *previewHint = new QLabel(QStringLiteral("预览画面"), right);
    //previewHint->setObjectName(QStringLiteral("sectionHint"));
    //workspaceHeader->addWidget(previewHint, 0, Qt::AlignBottom);
    rightLayout->addWidget(workspaceHeaderPanel);

    qreal previewAspect = 16.0 / 9.0;
    if (const QScreen *screen = QGuiApplication::primaryScreen()) {
        const QRect screenGeometry = screen->geometry();
        if (screenGeometry.width() > 0 && screenGeometry.height() > 0) {
            previewAspect = static_cast<qreal>(screenGeometry.width()) / screenGeometry.height();
        }
    }
    auto *previewContainer = new FixedAspectContainer(right, previewAspect);
    // 预览画布每次改尺寸（启动、拖拽、切页）都会在中间尺寸上留下旧边框像素，
    // 稳定下来之后统一清一次。复用移动/缩放那个 180ms 节流定时器。
    previewContainer->contentGeometryChanged = [this] {
        if (m_moveResumeTimer) m_moveResumeTimer->start();
    };
    right->setMinimumWidth(0);
    m_previewSurface = new QFrame(previewContainer);
    m_previewSurface->setObjectName(QStringLiteral("previewSurface"));
    // Only the player takes part in the layout; the overlay is parented to the
    // player's image surface by setPreviewOverlay() so both share one window.
    auto *previewLayout = new QGridLayout(m_previewSurface);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(0);
    m_previewPlayer = new WallpaperPlayer(m_previewSurface);
    m_previewPlayer->setProfileName(QStringLiteral("preview"));
    m_previewPlayer->setMinimumSize(1, 1);
    m_canvasOverlay = new CanvasAdjustOverlay(m_previewSurface);
    m_canvasOverlay->setDisplayAspect(previewAspect);
    previewContainer->setContent(m_previewSurface);
    previewLayout->addWidget(m_previewPlayer, 0, 0);
    m_previewPlayer->show();
    m_previewPlayer->setPreviewOverlay(m_canvasOverlay);

    // 这条缓存提示条以前是 rightLayout 里的一个普通成员：它一 setVisible(true)
    // 就往布局里插了一行，把下面的预览区整体往下顶 —— 用户看到的"点应用预览区向下跳"
    // 就是它。现在改成预览区上的浮层：不在布局流里，显示/隐藏都不改变任何几何。
    //
    // 它本身**不是一块面板**：没有底色方框、没有描边、没有圆角 —— 就是一条斜纹警戒线
    // 横在预览正中（用户明确要求"除了警戒线以外的框都不要"）。所以这里自己画，
    // 不用 RoseUi::Panel（Panel 自带 QFrame 的底和边）。
    m_loadingPanel = new LoadingTapeLine(m_previewSurface);
    m_loadingPanel->setObjectName(QStringLiteral("loadingPanel"));
    m_loadingPanel->hide();
    // 这条浮层**画在预览区上**，所以它必须跟着**预览播放器**走，不是桌面播放器。
    //
    // 原来它接的是 m_desktopPlayer->loadingChanged（见下面 setupConnections 里那条）。
    // 后果就是用户看到的："条子乱出现、切换不干净、还粘在预览区不收" ——
    // 因为桌面播放器在放视频时是 hide() 掉的，它的加载状态跟预览里正在放什么
    // 完全没关系，却在控制预览区上的这条线。
    connect(m_previewPlayer, &WallpaperPlayer::loadingChanged, this,
            &MainWindow::updatePreviewLoading);

    m_renderPanel = new RoseUi::Panel(right);
    m_renderPanel->setObjectName(QStringLiteral("settingsPanel"));
    m_renderPanel->setProperty("roseTitle", "RENDER");
    m_renderPanel->setFixedHeight(80);
    auto *renderStack = new QVBoxLayout(m_renderPanel);
    renderStack->setContentsMargins(16, 2, 16, 10);
    renderStack->setSpacing(1);
    auto *renderTitle = new RoseUi::GraffitiTitle(QStringLiteral("RENDER"), m_renderPanel);
    renderStack->addWidget(renderTitle, 0, Qt::AlignLeft);
    auto *renderRow = new QWidget(m_renderPanel);
    renderRow->setObjectName(QStringLiteral("controlRow"));
    renderRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *renderLayout = new QHBoxLayout(renderRow);
    renderLayout->setContentsMargins(0, 0, 0, 0);
    renderLayout->setSpacing(8);
    auto *qualityLabel = new QLabel(QStringLiteral("画质"), m_renderPanel);
    qualityLabel->setObjectName(QStringLiteral("controlLabel"));
    renderLayout->addWidget(qualityLabel, 0, Qt::AlignVCenter);
    m_qualityControl = new RoseUi::ComboBox(m_renderPanel);
    m_qualityControl->addItem(QStringLiteral("1K"), 1);
    m_qualityControl->addItem(QStringLiteral("2K"), 2);
    m_qualityControl->addItem(QStringLiteral("4K"), 4);
    m_qualityControl->setFixedSize(78, 36);
    m_qualityControl->setToolTip(QStringLiteral("选择输出画质"));
    renderLayout->addWidget(m_qualityControl, 0, Qt::AlignVCenter);
    auto *fpsLabel = new QLabel(QStringLiteral("帧率"), m_renderPanel);
    fpsLabel->setObjectName(QStringLiteral("controlLabel"));
    renderLayout->addWidget(fpsLabel, 0, Qt::AlignVCenter);
    m_frameRateControl = new RoseUi::ComboBox(m_renderPanel);
    m_frameRateControl->addItem(QStringLiteral("跟随"), 0);
    m_frameRateControl->addItem(QStringLiteral("60"), 60);
    m_frameRateControl->addItem(QStringLiteral("100"), 100);
    m_frameRateControl->addItem(QStringLiteral("144"), 144);
    m_frameRateControl->setFixedSize(78, 36);
    m_frameRateControl->setToolTip(QStringLiteral("目标帧率；“跟随”= 跟随显示器刷新率"));
    renderLayout->addWidget(m_frameRateControl, 0, Qt::AlignVCenter);
    renderLayout->addStretch(1);
    const int savedQuality = QSettings().value(QStringLiteral("runtime/outputQualityK"), 2).toInt();
    const int savedFps = QSettings().value(QStringLiteral("runtime/outputFps"), 0).toInt();
    m_qualityControl->setCurrentIndex(qMax(0, m_qualityControl->findData(savedQuality)));
    m_frameRateControl->setCurrentIndex(qMax(0, m_frameRateControl->findData(savedFps)));
    renderStack->addWidget(renderRow, 1);
    m_presentationPanel = new RoseUi::Panel(right);
    m_presentationPanel->setObjectName(QStringLiteral("settingsPanel"));
    m_presentationPanel->setProperty("roseTitle", "MOTION");
    m_presentationPanel->setFixedHeight(80);
    auto *presentationStack = new QVBoxLayout(m_presentationPanel);
    presentationStack->setContentsMargins(16, 2, 16, 10);
    presentationStack->setSpacing(1);
    auto *presentationTitle = new RoseUi::GraffitiTitle(QStringLiteral("MOTION"), m_presentationPanel);
    presentationStack->addWidget(presentationTitle, 0, Qt::AlignLeft);
    auto *presentationRow = new QWidget(m_presentationPanel);
    presentationRow->setObjectName(QStringLiteral("controlRow"));
    presentationRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *presentationLayout = new QHBoxLayout(presentationRow);
    presentationLayout->setContentsMargins(0, 0, 0, 0);
    presentationLayout->setSpacing(8);
    auto *speedLabel = new QLabel(QStringLiteral("视频速度"), m_presentationPanel);
    speedLabel->setObjectName(QStringLiteral("controlLabel"));
    m_speedControl = new QDoubleSpinBox(m_presentationPanel);
    m_speedControl->setRange(0.25, 3.0);
    m_speedControl->setSingleStep(0.05);
    m_speedControl->setSuffix(QStringLiteral(" x"));
    m_speedControl->setFixedSize(88, 32);
    m_resetPresentationButton = new RoseUi::Button(QStringLiteral("重置"), m_presentationPanel);
    m_resetPresentationButton->setObjectName(QStringLiteral("resetPresentationButton"));
    m_resetPresentationButton->setProperty("role", "secondary");
    // 宽度交给 sizeHint（“重置”两个字 + 内边距），写死 56 会把文字切掉。
    m_resetPresentationButton->setFixedHeight(32);
    m_resetPresentationButton->setToolTip(QStringLiteral("重置画面位置"));
    presentationLayout->addWidget(speedLabel, 0, Qt::AlignVCenter);
    presentationLayout->addWidget(m_speedControl, 0, Qt::AlignVCenter);
    presentationLayout->addWidget(m_resetPresentationButton, 0, Qt::AlignVCenter);
    presentationLayout->addStretch(1);
    presentationStack->addWidget(presentationRow, 1);
    rightLayout->addWidget(previewContainer, 1);
    auto *controlRow = new QHBoxLayout;
    controlRow->setSpacing(10);
    controlRow->addWidget(m_renderPanel, 1);
    controlRow->addWidget(m_presentationPanel, 1);
    rightLayout->addLayout(controlRow);

    m_webAudioPanel = new RoseUi::Panel(right);
    m_webAudioPanel->setObjectName(QStringLiteral("settingsPanel"));
    m_webAudioPanel->setProperty("roseTitle", "AUDIO");
    m_webAudioPanel->setFixedHeight(76);
    auto *audioStack = new QVBoxLayout(m_webAudioPanel);
    audioStack->setContentsMargins(16, 2, 16, 6);
    audioStack->setSpacing(1);
    auto *audioTitle = new RoseUi::GraffitiTitle(QStringLiteral("AUDIO"), m_webAudioPanel);
    audioStack->addWidget(audioTitle, 0, Qt::AlignLeft);
    auto *audioLayout = new QHBoxLayout;
    audioLayout->setContentsMargins(0, 0, 0, 0);
    audioLayout->setSpacing(10);
    m_webAudioSlider = new QSlider(Qt::Horizontal, m_webAudioPanel);
    m_webAudioSlider->setRange(0, 100);
    m_webAudioSlider->setSingleStep(5);
    m_webAudioSlider->setPageStep(10);
    m_webAudioSlider->setToolTip(QStringLiteral("网页壁纸音量"));
    audioLayout->addWidget(m_webAudioSlider, 1);
    m_webMuteButton = new QToolButton(m_webAudioPanel);
    m_webMuteButton->setCheckable(true);
    m_webMuteButton->setText(QStringLiteral("静音"));
    m_webMuteButton->setToolTip(QStringLiteral("静音网页壁纸"));
    audioLayout->addWidget(m_webMuteButton);
    audioStack->addLayout(audioLayout);
    rightLayout->addWidget(m_webAudioPanel);

    // 右侧“中心”只是导航：点分类换整个主区域页面，不弹新窗口、不动窗口尺寸。
    auto *hubPanel = new RoseUi::Panel(splitter);
    hubPanel->setObjectName(QStringLiteral("inspectorPanel"));
    hubPanel->setProperty("roseTitle", "CENTER");
    hubPanel->setFixedWidth(196);
    auto *hubLayout = new QVBoxLayout(hubPanel);
    hubLayout->setContentsMargins(16, 20, 16, 12);
    hubLayout->setSpacing(8);
    auto *hubTitle = new QLabel(QStringLiteral("中心"), hubPanel);
    hubTitle->setObjectName(QStringLiteral("sectionTitle"));
    hubLayout->addWidget(hubTitle);
    auto *hubHint = new QLabel(QStringLiteral("选择要调节的部分"), hubPanel);
    hubHint->setObjectName(QStringLiteral("detailLabel"));
    hubHint->setWordWrap(true);
    hubLayout->addWidget(hubHint);

    // 导航项：壁纸 / 系统界面。（鼠标图案后续再加，现在不摆按钮。）
    auto *wallpaperTab = new RoseUi::Button(QStringLiteral("壁纸"), hubPanel);
    wallpaperTab->setProperty("role", "hub");
    wallpaperTab->setCheckable(true);
    auto *systemTab = new RoseUi::Button(QStringLiteral("系统界面"), hubPanel);
    systemTab->setProperty("role", "hub");
    systemTab->setCheckable(true);
    hubLayout->addWidget(wallpaperTab);
    hubLayout->addWidget(systemTab);
    hubLayout->addStretch(1);

    auto *hubGroup = new QButtonGroup(hubPanel);
    hubGroup->setExclusive(true);
    hubGroup->addButton(wallpaperTab, 0);
    hubGroup->addButton(systemTab, 1);
    wallpaperTab->setChecked(true);
    connect(hubGroup, &QButtonGroup::idClicked, this, [this](int index) {
        if (m_pageStack) m_pageStack->setCurrentIndex(index);
        // 切页要重画整页，这时背景动画插进来只会拖慢首帧；先停，静止后恢复。
        if (m_roseBackdrop) m_roseBackdrop->setAnimating(false);
        if (m_moveResumeTimer) m_moveResumeTimer->start();
    });

    // 主区域整页切换：第 0 页是原来的壁纸界面；系统界面页在 ShellHostClient 就绪后建。
    m_pageStack = new QStackedWidget(splitter);
    m_pageStack->addWidget(right);

    splitter->addWidget(libraryPanel);
    splitter->addWidget(m_pageStack);
    splitter->addWidget(hubPanel);
    splitter->setChildrenCollapsible(false);
    splitter->setCollapsible(0, true);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);
    splitter->setSizes({300, 1, 196});
    root->addWidget(splitter, 1);
    setCentralWidget(central);
    QTimer::singleShot(0, this, [splitter] {
        constexpr int inspectorWidth = 196;
        const int libraryWidth = qMin(300, qMax(0, splitter->width() / 4));
        const int centerWidth = qMax(1, splitter->width() - libraryWidth - inspectorWidth);
        splitter->setSizes({libraryWidth, centerWidth, inspectorWidth});
    });
    statusBar()->setSizeGripEnabled(false);
    m_statusLabel = new QLabel(QStringLiteral("就绪"), this);
    m_statusLabel->setObjectName(QStringLiteral("statusText"));
    statusBar()->addWidget(m_statusLabel);
    auto *statusHint = new QLabel(QStringLiteral("后台保护已开启  ·  单实例运行"), this);
    statusHint->setObjectName(QStringLiteral("mutedLabel"));
    statusBar()->addPermanentWidget(statusHint);

    
    m_desktopPlayer = new WallpaperPlayer;
    m_desktopPlayer->setProfileName(QStringLiteral("desktop"));
    m_desktopPlayer->setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
    m_occlusionTimer = new QTimer(this);
    m_occlusionTimer->setInterval(250);
    connect(m_occlusionTimer, &QTimer::timeout, this, &MainWindow::updateDesktopOcclusion);
    m_occlusionTimer->start();
    // 场景壁纸的视差跟随鼠标：250ms 的遮挡定时器只有 4Hz，鼠标微动会明显发钝
    // （预览窗口是事件驱动的，所以同屏对比下一眼能看出差别）。这里单独一条高频
    // 定时器，只在桌面确实挂着场景壁纸时才跑，其它类型壁纸不占 CPU。
    m_scenePointerTimer = new QTimer(this);
    m_scenePointerTimer->setInterval(16);
    connect(m_scenePointerTimer, &QTimer::timeout, this, &MainWindow::pushScenePointerFromCursor);
    m_scenePointerTimer->start();
    m_workshopDownloader = new WorkshopDownloadService(this);
    m_workshopMarket = new WorkshopMarketDialog(m_workshopDownloader, this);
    connect(m_workshopMarket, &WorkshopMarketDialog::wallpaperReady,
            this, [this](const QString &path) { importSinglePath(path); });
    // 注意：loadingChanged 的接线在 m_loadingPanel 创建处（接的是 m_previewPlayer）。
    // 这里**不要**再接 m_desktopPlayer —— 那条浮层画在预览区上，跟桌面播放器无关。
    connect(importButton, &QPushButton::clicked, this, &MainWindow::importWallpaper);
    connect(importFolderAction, &QAction::triggered, this, &MainWindow::importFolder);
    connect(importFileAction, &QAction::triggered, this, &MainWindow::importFile);
    connect(importMenu->actions().last(), &QAction::triggered, this, &MainWindow::importWorkshop);
    connect(marketButton, &QPushButton::clicked, this, &MainWindow::importWorkshop);
    connect(removeButton, &QPushButton::clicked, this, &MainWindow::removeSelected);
    connect(applyButton, &QPushButton::clicked, this, &MainWindow::applySelected);
#ifdef Q_OS_WIN
    connect(autoStartAction, &QAction::toggled, this, [this, autoStartAction](bool enabled) {
        if (setAutoStartEnabled(enabled)) return;
        const QSignalBlocker blocker(autoStartAction);
        autoStartAction->setChecked(!enabled);
        RoseUi::showMessage(this, QStringLiteral("设置失败"),
                            QStringLiteral("无法更新 Windows 开机启动设置。"),
                            RoseUi::MessageKind::Warning);
    });
#endif
    connect(shortcutAction, &QAction::triggered, this, &MainWindow::createDesktopShortcut);
    connect(checkUpdateAction, &QAction::triggered, this, &MainWindow::checkForUpdates);
    connect(libraryToggle, &QToolButton::clicked, this, [splitter, libraryToggle] {
        const QList<int> currentSizes = splitter->sizes();
        const int inspectorWidth = qBound(180, currentSizes.value(2, 196), 196);
        const bool collapse = currentSizes.value(0) > 8;
        const int libraryWidth = collapse ? 0 : 300;
        const int centerWidth = qMax(1, splitter->width() - libraryWidth - inspectorWidth);
        splitter->setSizes({libraryWidth, centerWidth, inspectorWidth});
        if (collapse) {
            libraryToggle->setText(QStringLiteral("›"));
            libraryToggle->setToolTip(QStringLiteral("展开壁纸库"));
        } else {
            libraryToggle->setText(QStringLiteral("‹"));
            libraryToggle->setToolTip(QStringLiteral("收起壁纸库"));
        }
    });
    connect(stopButton, &QPushButton::clicked, this, &MainWindow::stopWallpaper);
    connect(supportButton, &QPushButton::clicked, this, &MainWindow::showSupportDialog);
    connect(m_qualityControl, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::saveRenderPreferences);
    connect(m_frameRateControl, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::saveRenderPreferences);
    connect(m_speedControl, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &MainWindow::savePresentation);
    connect(m_webAudioSlider, &QSlider::valueChanged, this, &MainWindow::saveWebAudio);
    connect(m_webMuteButton, &QToolButton::toggled, this, [this] {
        m_webMuteButton->setText(m_webMuteButton->isChecked()
            ? QStringLiteral("已静音") : QStringLiteral("静音"));
        saveWebAudio();
    });
    m_canvasOverlay->changed = [this] { savePresentation(); };
    connect(m_resetPresentationButton, &QPushButton::clicked, this, [this] {
        m_canvasOverlay->setPresentation(1.0, 0.0, 0.0);
        m_speedControl->setValue(1.0);
        savePresentation();
    });
    connect(m_libraryList, &QListWidget::currentRowChanged, this, [this] { selectWallpaper(); });
    connect(m_librarySearch, &QLineEdit::textChanged, this, &MainWindow::updateLibraryFilter);
    connect(&m_library, &WallpaperLibrary::changed, this, &MainWindow::refreshLibrary);

    // ShellHostClient 要先于托盘菜单创建：菜单里要按它是否可用决定能否点。
    m_shellHost = new ShellHostClient(this);
    setupTrayIcon();

    // 系统界面页：每个目标进程一行，各自选外观。
    if (m_pageStack) {
        auto *systemPage = new QWidget(m_pageStack);
        auto *systemPageLayout = new QVBoxLayout(systemPage);
        systemPageLayout->setContentsMargins(16, 16, 16, 16);
        systemPageLayout->setSpacing(12);
        auto *shellPanel = new RoseUi::Panel(systemPage);
        shellPanel->setObjectName(QStringLiteral("settingsPanel"));
        shellPanel->setProperty("roseTitle", "SYSTEM");
        auto *shellPanelLayout = new QVBoxLayout(shellPanel);
        shellPanelLayout->setContentsMargins(20, 22, 20, 20);
        shellPanelLayout->setSpacing(12);
        auto *shellTitle = new RoseUi::GraffitiTitle(QStringLiteral("SYSTEM"), shellPanel);
        shellPanelLayout->addWidget(shellTitle, 0, Qt::AlignLeft);

        m_targetCombos.clear();
        for (int index = 0; index < m_shellHost->targetCount(); ++index) {
            auto *row = new QWidget(shellPanel);
            row->setObjectName(QStringLiteral("controlRow"));
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(10);
            auto *label = new QLabel(m_shellHost->targetLabel(index), row);
            label->setObjectName(QStringLiteral("panelTitle"));
            label->setFixedWidth(150);
            rowLayout->addWidget(label, 0, Qt::AlignVCenter);
            auto *combo = new RoseUi::ComboBox(row);
            combo->addItem(QStringLiteral("系统默认"), static_cast<uint>(ShellTaskbarMode::System));
            combo->addItem(QStringLiteral("全透明"), static_cast<uint>(ShellTaskbarMode::Clear));
            combo->addItem(QStringLiteral("玻璃"), static_cast<uint>(ShellTaskbarMode::Blur));
            combo->addItem(QStringLiteral("亚克力"), static_cast<uint>(ShellTaskbarMode::Acrylic));
            combo->setFixedSize(178, 36);
            const int current = combo->findData(m_shellHost->targetMode(index));
            if (current >= 0) combo->setCurrentIndex(current);
            combo->setEnabled(m_shellHost->available());
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                    [this, index, combo](int row_) {
                        if (m_shellHost) {
                            m_shellHost->setTargetMode(index, combo->itemData(row_).toUInt());
                        }
                    });
            rowLayout->addWidget(combo, 0, Qt::AlignVCenter);
            auto *state = new QLabel(row);
            state->setObjectName(QStringLiteral("detailLabel"));
            state->setText(m_shellHost->targetRunning(index) ? QStringLiteral("运行中")
                                                            : QStringLiteral("未运行"));
            rowLayout->addWidget(state, 1, Qt::AlignVCenter);
            shellPanelLayout->addWidget(row);
            m_targetCombos.append(combo);
        }
        // 文件夹窗口：不是进程内的 XAML，走窗口层磨砂，所以单独一行。
        {
            auto *row = new QWidget(shellPanel);
            row->setObjectName(QStringLiteral("controlRow"));
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(10);
            auto *label = new QLabel(QStringLiteral("文件夹窗口（资源管理器）"), row);
            label->setObjectName(QStringLiteral("panelTitle"));
            label->setFixedWidth(150);
            rowLayout->addWidget(label, 0, Qt::AlignVCenter);
            auto *combo = new RoseUi::ComboBox(row);
            combo->addItem(QStringLiteral("系统默认"), static_cast<uint>(ShellTaskbarMode::System));
            combo->addItem(QStringLiteral("全透明"), static_cast<uint>(ShellTaskbarMode::Clear));
            combo->addItem(QStringLiteral("模糊"), static_cast<uint>(ShellTaskbarMode::Blur));
            combo->addItem(QStringLiteral("亚克力"), static_cast<uint>(ShellTaskbarMode::Acrylic));
            combo->setFixedSize(178, 36);
            const int current = combo->findData(m_shellHost->folderMode());
            if (current >= 0) combo->setCurrentIndex(current);
            combo->setEnabled(m_shellHost->available());
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                    [this, combo](int row_) {
                        if (m_shellHost) m_shellHost->setFolderMode(combo->itemData(row_).toUInt());
                    });
            rowLayout->addWidget(combo, 0, Qt::AlignVCenter);
            // 状态列统一短文案；长说明挪到悬停提示，否则两行长句把这一列撞得比其他行宽很多。
            auto *hint = new QLabel(row);
            hint->setObjectName(QStringLiteral("detailLabel"));
            const auto refreshHint = [hint](int row) {
                const bool enabled = row > 0;
                hint->setText(enabled ? QStringLiteral("已启用") : QStringLiteral("未启用"));
            };
            refreshHint(combo->currentIndex());
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, refreshHint);
            hint->setToolTip(QStringLiteral("窗口层模糊（真实磨砂，实测有效）。\n"
                                            "注意：只影响文件夹窗口的内容区，"
                                            "顶部那条（标签栏/地址栏/工具栏）是独立的 XAML 界面，改不到。"));
            rowLayout->addWidget(hint, 1, Qt::AlignVCenter);
            shellPanelLayout->addWidget(row);
        }
        // 溢出面板（托盘那个"显示隐藏的图标"）：**独立按钮**，和任务栏模式解耦。
        // 挤在任务栏模式里会导致"切任务栏就把面板一起改掉/还原"，一直出问题。
        {
            auto *row = new QWidget(shellPanel);
            row->setObjectName(QStringLiteral("controlRow"));
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(10);
            auto *label = new QLabel(QStringLiteral("托盘溢出面板"), row);
            label->setObjectName(QStringLiteral("panelTitle"));
            label->setFixedWidth(150);
            rowLayout->addWidget(label, 0, Qt::AlignVCenter);
            auto *combo = new RoseUi::ComboBox(row);
            combo->addItem(QStringLiteral("系统默认"), static_cast<uint>(ShellTaskbarMode::System));
            combo->addItem(QStringLiteral("玻璃"), static_cast<uint>(ShellTaskbarMode::Blur));
            combo->setFixedSize(178, 36);
            const int current = combo->findData(m_shellHost->overflowMode());
            if (current >= 0) combo->setCurrentIndex(current);
            combo->setEnabled(m_shellHost->available());
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                    [this, combo](int row_) {
                        if (m_shellHost) m_shellHost->setOverflowMode(combo->itemData(row_).toUInt());
                    });
            rowLayout->addWidget(combo, 0, Qt::AlignVCenter);
            auto *hint = new QLabel(row);
            hint->setObjectName(QStringLiteral("detailLabel"));
            const auto refreshHint2 = [hint](int row) {
                hint->setText(row > 0 ? QStringLiteral("已启用") : QStringLiteral("未启用"));
            };
            refreshHint2(combo->currentIndex());
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, refreshHint2);
            hint->setToolTip(QStringLiteral("托盘那个“显示隐藏的图标”面板的样式，"
                                            "独立于任务栏模式（互不影响）。\n"
                                            "面板关闭时元素不存在，切完设置后打开面板才能看到效果。"));
            rowLayout->addWidget(hint, 1, Qt::AlignVCenter);
            shellPanelLayout->addWidget(row);
        }
        shellPanelLayout->addStretch(1);
        systemPageLayout->addWidget(shellPanel, 1);
        m_pageStack->addWidget(systemPage);
    }

    m_shellHost->resume();
    importBundledWallpapers();
    refreshLibrary();


    QTimer::singleShot(0, this, [this] {
        const QString activeId = QSettings().value(QStringLiteral("runtime/activeWallpaperId")).toString();
        for (const WallpaperItem &item : m_library.items()) {
            if (item.id != activeId) continue;
            if (item.kind == WallpaperKind::Image) {
                const bool transformed = !qFuzzyCompare(item.scale, 1.0)
                    || !qFuzzyIsNull(item.offsetX) || !qFuzzyIsNull(item.offsetY);
                QString wallpaperPath = item.entryPath;
                if (transformed) {
                    const QScreen *screen = QGuiApplication::primaryScreen();
                    const QSize outputSize = screen ? screen->geometry().size() : QSize();
                    wallpaperPath = croppedStaticImagePath(item, outputSize);
                }
                m_desktopHost.setStaticImage(wallpaperPath);
                break;
            }
            m_desktopHost.rememberSystemWallpaper();
            if (m_desktopHost.attach(m_desktopPlayer)) {
                m_desktopPlayer->setNativeVideoHost(m_desktopHost.nativeHost());
                m_desktopPlayer->setRenderPreferences(m_qualityControl->currentData().toInt(),
                                                      m_frameRateControl->currentData().toInt());
                m_desktopPlayer->play(item);
                if (item.kind == WallpaperKind::Video) m_desktopPlayer->hide();
            }
            updateWebAudioOwnership();
            break;
        }
    });

    m_updateChecker = new UpdateChecker(this);
    connect(m_updateChecker, &UpdateChecker::updateAvailable,
            this, &MainWindow::onUpdateAvailable);
    connect(m_updateChecker, &UpdateChecker::noUpdate,
            this, &MainWindow::onUpdateUnavailable);
    connect(m_updateChecker, &UpdateChecker::noReleasePublished,
            this, &MainWindow::onNoReleasePublished);
    connect(m_updateChecker, &UpdateChecker::checkFailed,
            this, &MainWindow::onUpdateCheckFailed);
    // 启动后静默检查一次：没有更新或检查失败都不打扰用户。
    QTimer::singleShot(3000, m_updateChecker, &UpdateChecker::check);
    // 运行期间每 6 小时再静默检查一次（静默 = 无更新时不弹窗）。
    m_updateTimer = new QTimer(this);
    m_updateTimer->setInterval(6 * 60 * 60 * 1000);
    connect(m_updateTimer, &QTimer::timeout, m_updateChecker, &UpdateChecker::check);
    m_updateTimer->start();
}

MainWindow::~MainWindow()
{
    m_desktopPlayer->stop();
    m_desktopHost.detach();
    if (QSettings().contains(QStringLiteral("runtime/originalWallpaperPath"))) {
        m_desktopHost.restoreSystemWallpaper();
        QSettings().remove(QStringLiteral("runtime/activeWallpaperId"));
    }
    delete m_desktopPlayer;
}

void MainWindow::importAndApplyPath(const QString &path)
{
    QString error;
    const WallpaperItem item = WallpaperImporter::importPath(path, &error);
    if (item.id.isEmpty()) {
        RoseUi::showMessage(this, QStringLiteral("导入失败"), error,
                            RoseUi::MessageKind::Warning);
        return;
    }

    m_library.addOrUpdate(item);
    for (int row = 0; row < m_libraryList->count(); ++row) {
        if (m_libraryList->item(row)->data(Qt::UserRole).toString() == item.id) {
            m_libraryList->setCurrentRow(row);
            applySelected();
            return;
        }
    }
}

void MainWindow::importBundledWallpapers()
{
    // 随发布包一起分发的内置壁纸：放在 exe 旁边的 default-wallpapers/ 里，
    // 启动时扫一次。不递归子目录 —— 一个子目录按导入规则只会取其中一个媒体文件，
    // 想要多张就平铺到这一层。
    // 已经在库里的（id 由路径算出来，稳定）直接跳过：重写一遍会把用户调过的
    // 缩放/位置/音量盖回去。出问题也不弹窗，内置内容不该挡启动。
    const QDir root(QDir(QCoreApplication::applicationDirPath())
                        .filePath(QStringLiteral("default-wallpapers")));
    if (!root.exists()) return;

    const QFileInfoList entries = root.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name);
    for (const QFileInfo &entry : entries) {
        if (entry.isFile() && !WallpaperImporter::isSupportedFile(entry.absoluteFilePath())) continue;
        QString error;
        const WallpaperItem item = WallpaperImporter::importPath(entry.absoluteFilePath(), &error);
        if (item.id.isEmpty()) continue;
        // 库里已有同一个壁纸就跳过。判据走内容指纹而不是 id —— 同一个文件放在
        // 不同目录（例如 build-ninja 和 release 各有一份 default-wallpapers）算出来
        // 的 id 不同，只比 id 会把它们当成两张壁纸重复开出来。
        if (m_library.containsSameContent(item)) continue;
        m_library.addOrUpdate(item);
    }
}

void MainWindow::importWallpaper()
{
    importFolder();
}

void MainWindow::importFolder()
{
    const QString path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择壁纸文件夹"));
    importSinglePath(path);
}

void MainWindow::importFile()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择壁纸文件"), {}, importFilter());
    importSinglePath(path);
}

void MainWindow::importWorkshop()
{
    m_workshopMarket->show();
    m_workshopMarket->raise();
    m_workshopMarket->activateWindow();
}

void MainWindow::importSinglePath(const QString &path)
{
    if (path.isEmpty()) return;

    QString error;
    const WallpaperItem item = WallpaperImporter::importPath(path, &error);
    if (item.id.isEmpty()) {
        RoseUi::showMessage(this, QStringLiteral("导入失败"), error,
                            RoseUi::MessageKind::Warning);
        return;
    }
    m_library.addOrUpdate(item);
}

void MainWindow::removeSelected()
{
    const WallpaperItem *item = selectedItem();
    if (!item) return;
    if (QSettings().value(QStringLiteral("runtime/activeWallpaperId")).toString() == item->id) stopWallpaper();
    m_library.remove(item->id);
}

void MainWindow::selectWallpaper()
{
    const WallpaperItem *item = selectedItem();
    updateDetails(item);
    if (!item) {
        m_previewPlayer->stop();
        return;
    }

    // 预览固定用 1K：视频预览走软件内转换工具生成的低画质版本，预览窗口小，够用且省开销。
    m_previewPlayer->setRenderPreferences(1, m_frameRateControl->currentData().toInt());
    m_previewPlayer->showSelectionPreview(*item);
    WallpaperItem original = *item;
    original.scale = 1.0;
    original.offsetX = 0.0;
    original.offsetY = 0.0;
    m_previewPlayer->setPresentation(original);
    updateWebAudioOwnership();
}

void MainWindow::applySelected()
{
    const WallpaperItem *item = selectedItem();
    if (!item) return;
    const WallpaperItem appliedItem = *item;
    const bool hasPresentationTransform = !qFuzzyCompare(appliedItem.scale, 1.0)
        || !qFuzzyIsNull(appliedItem.offsetX) || !qFuzzyIsNull(appliedItem.offsetY);

    if (appliedItem.kind == WallpaperKind::Image) {
        m_desktopPlayer->stop();
        m_desktopHost.detach();
        QString wallpaperPath = appliedItem.entryPath;
        if (hasPresentationTransform) {
            const QScreen *screen = QGuiApplication::primaryScreen();
            const QSize outputSize = screen ? screen->geometry().size() : QSize();
            wallpaperPath = croppedStaticImagePath(appliedItem, outputSize);
        }
        if (wallpaperPath.isEmpty() || !m_desktopHost.setStaticImage(wallpaperPath)) {
            RoseUi::showMessage(this, QStringLiteral("壁纸设置失败"),
                                QStringLiteral("Windows 无法将这张图片设置为桌面壁纸。"),
                                RoseUi::MessageKind::Warning);
            return;
        }
        QSettings().setValue(QStringLiteral("runtime/activeWallpaperId"), appliedItem.id);
        return;
    }

    if (!attachAndPlayDesktop(appliedItem)) {
        RoseUi::showMessage(this, QStringLiteral("壁纸设置失败"),
                            QStringLiteral("没有找到 Windows 桌面宿主窗口。"),
                            RoseUi::MessageKind::Warning);
        return;
    }
}

bool MainWindow::attachAndPlayDesktop(const WallpaperItem &item)
{
    m_desktopPlayer->stop();
    m_desktopHost.detach();
    m_desktopHost.rememberSystemWallpaper();
    if (!m_desktopHost.attach(m_desktopPlayer)) return false;
    m_desktopPlayer->setNativeVideoHost(m_desktopHost.nativeHost());
    m_desktopPlayer->setRenderPreferences(m_qualityControl->currentData().toInt(),
                                          m_frameRateControl->currentData().toInt());
    // play() 自己会把该显示的图层 show 出来（网页/场景 show 的是内部的 WebView 层）。
    // 桌面播放器此刻已经 SetParent 到桌面宿主上了，这里再调一次 show() 会让它作为
    // 独立窗口弹出来，表现为预览区上方多一条黑色加载条、还会跟着颤动。
    // 所以只在视频档位需要额外 hide（视频走 mpv 原生子窗口，由 nativeHost 呈现）。
    m_desktopPlayer->play(item);
    if (item.kind == WallpaperKind::Video) m_desktopPlayer->hide();
    QSettings().setValue(QStringLiteral("runtime/activeWallpaperId"), item.id);
    updateWebAudioOwnership();
    return true;
}

void MainWindow::recoverDesktopIfNeeded()
{
    if (!m_desktopPlayer) return;

    const QString activeId = QSettings().value(QStringLiteral("runtime/activeWallpaperId")).toString();
    if (activeId.isEmpty()) return;
    const WallpaperItem *active = nullptr;
    for (const WallpaperItem &item : m_library.items()) {
        if (item.id == activeId) { active = &item; break; }
    }
    // 静态图片不走 DesktopHost，无需恢复；壁纸被移出库时也不再强行复活。
    if (!active || active->kind == WallpaperKind::Image) return;
    // 已挂载且句柄有效 = 正常，直接返回；挂载失败后会处于未挂载状态，继续走重试。
    if (m_desktopHost.isAttached() && !m_desktopHost.needsReattach()) return;

    // 宿主持续不可用时按 5s 冷却重试，避免 250ms 的遮挡轮询反复撞 attach。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastDesktopRecoveryMs < 5000) return;
    m_lastDesktopRecoveryMs = now;
    attachAndPlayDesktop(*active);
}

void MainWindow::stopWallpaper()
{
    m_desktopPlayer->stop();

    m_desktopHost.detach();

    const bool restored = m_desktopHost.restoreSystemWallpaper();

    if (!restored) {
        RoseUi::showMessage(this, QStringLiteral("壁纸恢复失败"),
                            QStringLiteral("Windows 无法恢复原来的桌面壁纸。"),
                            RoseUi::MessageKind::Warning);
    }
    QSettings().remove(QStringLiteral("runtime/activeWallpaperId"));

    updateWebAudioOwnership();
}

// 桌面正在放这张网页壁纸 → 桌面出声、预览静音；否则预览出声。
// 两个 WebView2 各加载一份页面，所以必须显式地只让一路发声。
void MainWindow::updateWebAudioOwnership()
{
    // 判据用"桌面实际在放什么"，而不是"库里选中了谁"：启动恢复时列表可能还没选中，
    // 用选中项判断会把正在桌面上跑的那张壁纸的音频误关掉。
    const bool desktopOwnsAudio = m_desktopHost.isAttached()
        && m_desktopPlayer
        && (m_desktopPlayer->currentItem().kind == WallpaperKind::Web
            || m_desktopPlayer->currentItem().kind == WallpaperKind::Scene);
    if (m_previewPlayer) m_previewPlayer->setWebAudioActive(!desktopOwnsAudio);
    if (m_desktopPlayer) m_desktopPlayer->setWebAudioActive(desktopOwnsAudio);
}

void MainWindow::refreshLibrary()
{
    const QString previousId = selectedItem() ? selectedItem()->id : QString();
    {
        const QSignalBlocker blocker(m_libraryList);
        m_libraryList->clear();
        for (const WallpaperItem &item : m_library.items()) {
            auto *row = new QListWidgetItem(QStringLiteral("%1\n%2").arg(item.title, wallpaperKindName(item.kind)), m_libraryList);
            row->setIcon(thumbnailForItem(item));
            row->setSizeHint(QSize(0, 76));
            row->setData(Qt::UserRole, item.id);
        }
        for (int row = 0; row < m_libraryList->count(); ++row) {
            if (m_libraryList->item(row)->data(Qt::UserRole).toString() == previousId) {
                m_libraryList->setCurrentRow(row);
                break;
            }
        }
        if (m_libraryList->currentRow() < 0 && m_libraryList->count()) m_libraryList->setCurrentRow(0);
    }
    updateLibraryFilter();
    updateDetails(selectedItem());
    if (const WallpaperItem *current = selectedItem(); current && current->id != previousId) selectWallpaper();
}

void MainWindow::updateLibraryFilter()
{
    if (!m_libraryList || !m_librarySearch) return;
    const QString query = m_librarySearch->text().trimmed();
    int visible = 0;
    for (int row = 0; row < m_libraryList->count(); ++row) {
        QListWidgetItem *item = m_libraryList->item(row);
        const bool matches = query.isEmpty() || item->text().contains(query, Qt::CaseInsensitive);
        item->setHidden(!matches);
        if (matches) ++visible;
    }

    if (m_libraryCount) {
        m_libraryCount->setText(query.isEmpty()
            ? QStringLiteral("%1 张壁纸").arg(visible)
            : QStringLiteral("%1 / %2").arg(visible).arg(m_libraryList->count()));
    }

    const int current = m_libraryList->currentRow();
    if (current >= 0 && !m_libraryList->item(current)->isHidden()) return;
    for (int row = 0; row < m_libraryList->count(); ++row) {
        if (!m_libraryList->item(row)->isHidden()) {
            m_libraryList->setCurrentRow(row);
            return;
        }
    }
    m_libraryList->setCurrentRow(-1);
}

// 预览区正中那条警戒线 —— **全项目唯一的加载提示实现、唯一的文案来源**
// （"正在生成播放缓存..."在 WallpaperPlayer::startMpv 里，经 loadingChanged 传过来）。
//
// 判据全部由 WallpaperPlayer 内部算好：它只会在"真的在等画面且超过 180ms"时发
// loadingChanged(true)，第一帧一到或播放出错立刻发 loadingChanged(false)。这里只
// 负责画，不做任何计时、不做任何过期判断 —— 以前的计时代码正是"闪一下""粘滞"
// "两条并存"的来源。
void MainWindow::updatePreviewLoading(bool active, const QString &message)
{
    if (!m_loadingPanel) return;
    auto *line = static_cast<LoadingTapeLine *>(m_loadingPanel);
    if (!active) {
        m_loadingPanel->hide();
        return;
    }
    line->setMessage(message);
    // 摆位照搬旧内部条（用户认可的样式）：比画面左右各收 12px 呼吸位，垂直居中，
    // 不是从 x=0 铺到最右 —— 贴边会把 previewSurface 自己那圈 2px 描边也盖住。
    // 预览播放器铺满整个预览面，画面宽 = 预览面宽。
    const int hostWidth = m_previewSurface ? m_previewSurface->width() : 360;
    const int width = qMax(120, hostWidth - 24);
    const int height = LoadingTapeLine::lineHeight();
    const int x = qMax(0, (hostWidth - width) / 2);
    const int y = m_previewSurface ? qMax(0, (m_previewSurface->height() - height) / 2) : 0;
    m_loadingPanel->setGeometry(x, y, width, height);
    if (!m_loadingPanel->isVisible()) {
        m_loadingPanel->show();
        m_loadingPanel->raise();
    }
    // 状态栏**不参与**加载提示（用户："就显示一个缓存就好…现在仍然非常杂"）。
    // 状态栏只反映运行状态（就绪 / 检查更新结果等），由各自的路径维护。
}

// 壁纸挂在桌面层（DefView 的子窗口）上，那里收不到鼠标事件 —— 事件都被桌面
// 图标层和普通窗口吃掉了。所以位置靠轮询全局光标，按键靠低级鼠标钩子：
// 这两条加起来才等价于预览窗口那种"事件驱动"的手感。
// 场景（WebWallGL）和网页（DOM 事件）都吃这一份坐标，只是下游通道不同。
void MainWindow::pushScenePointerFromCursor()
{
    if (!m_desktopPlayer || !m_desktopHost.isAttached()) return;
    const WallpaperKind kind = m_desktopPlayer->currentItem().kind;
    if (kind != WallpaperKind::Scene && kind != WallpaperKind::Web) return;
    // 网页壁纸的鼠标交互不像场景那样需要 60Hz，10Hz 足够，省掉大量脚本往返。
    if (kind == WallpaperKind::Web && (++m_webPointerTick % 6) != 0) return;
    const QRect geo = m_desktopHost.attachedGeometry();
    if (geo.width() <= 0 || geo.height() <= 0) return;

    const QPoint global = QCursor::pos();
#ifdef Q_OS_WIN
    // 钩子记下的按键状态更贴近"桌面上的真实点击"：QCursor 只看 Qt 自己的窗口，
    // 用户点桌面/别的程序时它读不到。
    const int buttons = mouseHookButtons();
#else
    const int buttons = static_cast<int>(QGuiApplication::mouseButtons());
#endif
    m_desktopPlayer->pushScenePointer(
        static_cast<qreal>(global.x() - geo.x()) / geo.width(),
        static_cast<qreal>(global.y() - geo.y()) / geo.height(),
        buttons);
}

void MainWindow::updateDesktopOcclusion()
{
    // Explorer 重建桌面宿主（休眠唤醒、explorer 重启）后，壁纸窗口会失效；
    // 这里自动重挂并恢复播放，不用用户手动再点一次"应用壁纸"。
    recoverDesktopIfNeeded();
    if (!m_desktopPlayer || !m_desktopHost.isAttached()) return;
    m_desktopHost.syncAttachedGeometry();
    const bool covered = m_desktopHost.isCovered();
    if (covered != m_occlusionCandidate) {
        m_occlusionCandidate = covered;
        m_occlusionCandidateTicks = 1;
        return;
    }
    if (m_occlusionCandidateTicks < 3) {
        ++m_occlusionCandidateTicks;
        return;
    }
    if (m_occlusionState == covered) return;
    m_occlusionState = covered;
    m_desktopPlayer->setPlaybackPaused(covered);
    if (m_statusLabel) {
        m_statusLabel->setText(covered
            ? QStringLiteral("桌面被遮挡 · 已进入低负载模式")
            : QStringLiteral("壁纸正在运行"));
    }
}

const WallpaperItem *MainWindow::selectedItem() const
{
    const auto *row = m_libraryList->currentItem();
    if (!row) return nullptr;
    const QString id = row->data(Qt::UserRole).toString();
    for (const WallpaperItem &item : m_library.items()) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    const HWND window = reinterpret_cast<HWND>(winId());
    if (window) {
        BOOL darkMode = TRUE;
        DwmSetWindowAttribute(window, 20, &darkMode, sizeof(darkMode));
        const COLORREF borderColor = RGB(195, 111, 139);
        DwmSetWindowAttribute(window, 34, &borderColor, sizeof(borderColor));
    }
#endif
}

void MainWindow::moveEvent(QMoveEvent *event)
{
    QMainWindow::moveEvent(event);
    if (!m_roseBackdrop || !m_moveResumeTimer) return;
    m_roseBackdrop->setAnimating(false);
    // 拖动和缩放要分开记：拖动不会改变 WebView2 的尺寸，收尾时不需要重新加载，
    // 否则预览里的网页/场景壁纸会跟着转圈重载。
    m_windowResized = false;
    if (m_previewPlayer) m_previewPlayer->beginWindowChange(m_windowResized);
    m_moveResumeTimer->start();
}

void MainWindow::refreshAfterWindowChange()
{
    // 窗口或预览画布尺寸稳定下来后调用。要做三件事：
    // 1) 收尾拖拽状态 —— 网页预览会重新导航一次（WebView2 被遮住过就不会自己恢复
    //    呈现，重新导航是唯一可靠的办法）；其它类型直接收掉加载层。
    // 2) 让预览播放器重画自己那块 —— 它是原生窗口，Qt 重绘整窗口时会跳过它的
    //    区域，尺寸变化留下的旧像素（满屏的线条）只能靠它自己擦。
    // 3) 整个窗口强制重绘一次 —— 拖窗口的角时 Windows 在调整循环里直接拉伸旧画面，
    //    松手后那些拉伸痕迹要整窗重绘才能清干净。
    if (m_previewPlayer) {
        m_previewPlayer->endWindowChange(m_windowResized);
        m_previewPlayer->repaint();
    }
    // 桌面播放器不在这里刷新：它挂在 WorkerW 上，主窗口移动/缩放根本不会扰动它的
    // WebView2。对它做“缩一半再恢复”的抖动只会在桌面上闪一下（用户报的“软件本体
    // 移动时壁纸闪烁”），所以只有预览需要收尾。
    repaint();
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    // 拖窗口的角改大小时，每个尺寸变化都会重绘整个背景，而且网页视图（独立合成
    // 的原生窗口）在调整循环里会停止呈现，松手后就是一块花掉的旧画面。先在预览上
    // 盖一层加载过渡（原生层，遮住花屏），停下来之后再统一收尾。
    if (!m_roseBackdrop || !m_moveResumeTimer) return;
    m_roseBackdrop->setAnimating(false);
    // 缩放确实改了 WebView2 的尺寸，收尾时必须刷新，否则停在花掉的旧帧上。
    m_windowResized = true;
    if (m_previewPlayer) m_previewPlayer->beginWindowChange(m_windowResized);
    m_moveResumeTimer->start();
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
    Q_UNUSED(eventType);
    MSG *nativeMessage = static_cast<MSG *>(message);
    const UINT activateMessage = RegisterWindowMessageW(L"DesktopCanvas.Activate.v1");
    if (nativeMessage && activateMessage && nativeMessage->message == activateMessage) {
        showControlWindow();
        if (result) *result = 0;
        return true;
    }
#else
    Q_UNUSED(eventType);
    Q_UNUSED(message);
    Q_UNUSED(result);
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_quitting) {
        event->accept();
        return;
    }

    // Do not leave the application without a visible window when Explorer's
    // notification area is unavailable. Keep the control window usable.
    if (!m_trayReady || !m_trayIcon || !m_trayIcon->isVisible()
        || !QSystemTrayIcon::isSystemTrayAvailable()) {
        showNormal();
        raise();
        activateWindow();
        event->ignore();
        return;
    }

    hide();
    event->ignore();
    m_trayIcon->showMessage(QStringLiteral("桌面画布"), QStringLiteral("壁纸仍在后台运行。"));
}

void MainWindow::showControlWindow()
{
    showNormal();
    raise();
    activateWindow();
}

void MainWindow::createDesktopShortcut()
{
#ifdef Q_OS_WIN
    const QString executablePath = QCoreApplication::applicationFilePath();
    const QString desktopPath = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (executablePath.isEmpty() || desktopPath.isEmpty()) {
        RoseUi::showMessage(this, QStringLiteral("创建快捷方式失败"),
                            QStringLiteral("无法确定程序或桌面路径。"),
                            RoseUi::MessageKind::Warning);
        return;
    }

    const QString shortcutPath = QDir(desktopPath).filePath(QStringLiteral("桌面画布.lnk"));
    const HRESULT initializeResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool shouldUninitialize = SUCCEEDED(initializeResult);
    if (FAILED(initializeResult) && initializeResult != RPC_E_CHANGED_MODE) {
        RoseUi::showMessage(this, QStringLiteral("创建快捷方式失败"),
                            QStringLiteral("Windows Shell 初始化失败。"),
                            RoseUi::MessageKind::Warning);
        return;
    }

    IShellLinkW *shellLink = nullptr;
    HRESULT result = CoCreateInstance(CLSID_ShellLink,
                                       nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&shellLink));
    if (SUCCEEDED(result)) {
        result = shellLink->SetPath(reinterpret_cast<LPCWSTR>(executablePath.utf16()));
    }
    if (SUCCEEDED(result)) {
        const QString workingDirectory = QFileInfo(executablePath).absolutePath();
        result = shellLink->SetWorkingDirectory(
            reinterpret_cast<LPCWSTR>(workingDirectory.utf16()));
    }
    if (SUCCEEDED(result)) {
        result = shellLink->SetDescription(L"桌面画布动态壁纸");
    }
    if (SUCCEEDED(result)) {
        result = shellLink->SetIconLocation(
            reinterpret_cast<LPCWSTR>(executablePath.utf16()), 0);
    }

    if (SUCCEEDED(result)) {
        IPersistFile *persistFile = nullptr;
        result = shellLink->QueryInterface(IID_PPV_ARGS(&persistFile));
        if (SUCCEEDED(result)) {
            result = persistFile->Save(
                reinterpret_cast<LPCWSTR>(shortcutPath.utf16()), TRUE);
            persistFile->Release();
        }
    }

    if (shellLink) shellLink->Release();
    if (shouldUninitialize) CoUninitialize();

    if (SUCCEEDED(result)) {
        RoseUi::showMessage(this, QStringLiteral("快捷方式已创建"),
                            QStringLiteral("桌面快捷方式已创建，可以直接双击启动桌面画布。"));
    } else {
        RoseUi::showMessage(this, QStringLiteral("创建快捷方式失败"),
                            QStringLiteral("Windows 无法写入桌面快捷方式。"),
                            RoseUi::MessageKind::Warning);
    }
#else
    RoseUi::showMessage(this, QStringLiteral("桌面快捷方式"),
                        QStringLiteral("当前平台不支持 Windows 桌面快捷方式。"));
#endif
}

void MainWindow::showSupportDialog()
{
    RoseUi::showMessage(this, QStringLiteral("支持桌面画布"),
                        QStringLiteral("桌面画布永久免费使用。"));
}

void MainWindow::quitApplication()
{
    m_quitting = true;
    // 退出前把任务栏等系统界面恢复成原装。任务栏的改动只在 explorer 进程里，
    // 进程内还原会留残留，所以这一步会连带重建 explorer（约 3 秒）。
    const bool waitingForShellRestart = m_shellHost && m_shellHost->prepareExit();
    close();
    if (waitingForShellRestart) {
        // 托盘图标先收掉，让用户看到的是“已经退了”；进程再多活几秒，
        // 专门负责确认 explorer 回来没（没回来就手动拉一个）。
        if (m_trayIcon) m_trayIcon->hide();
        QTimer::singleShot(3500, qApp, &QApplication::quit);
        return;
    }
    QApplication::quit();
}

void MainWindow::setupTrayIcon()
{
    if (m_trayReady) return;

    const auto retryWhenUnavailable = [this] {
        if (!m_trayRetryTimer) {
            m_trayRetryTimer = new QTimer(this);
            m_trayRetryTimer->setInterval(2000);
            connect(m_trayRetryTimer, &QTimer::timeout, this, &MainWindow::setupTrayIcon);
        }
        if (!m_trayRetryTimer->isActive()) m_trayRetryTimer->start();
    };

    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        retryWhenUnavailable();
        return;
    }

    const QIcon icon = QApplication::windowIcon();
    if (icon.isNull()) {
        retryWhenUnavailable();
        return;
    }

    if (!m_trayIcon) m_trayIcon = new QSystemTrayIcon(this);
    m_trayIcon->setIcon(icon);
    m_trayIcon->setToolTip(QStringLiteral("Desktop Canvas"));
    auto *menu = new QMenu(this);
    auto *showAction = menu->addAction(QStringLiteral("显示控制面板"));
    auto *shortcutAction = menu->addAction(QStringLiteral("创建桌面快捷方式"));

    // ZenDesktop 效果入口：任务栏外观由独立的 Shell 插件运行时负责，
    // 这里只负责把用户选择送过去（见 AGENT_HANDOFF_ZENDESKTOP.md 第七节边界）。
    auto *taskbarMenu = menu->addMenu(QStringLiteral("任务栏效果"));
    if (m_shellHost && m_shellHost->available()) {
        m_taskbarModeActions = new QActionGroup(taskbarMenu);
        m_taskbarModeActions->setExclusive(true);
        const struct {
            const char *label;
            ShellTaskbarMode mode;
        } entries[] = {
            {"系统默认", ShellTaskbarMode::System},
            {"清除（全透明）", ShellTaskbarMode::Clear},
            {"玻璃", ShellTaskbarMode::Blur},
            {"亚克力", ShellTaskbarMode::Acrylic},
        };
        for (const auto &entry : entries) {
            auto *action = taskbarMenu->addAction(QString::fromUtf8(entry.label));
            action->setCheckable(true);
            action->setChecked(m_shellHost->targetMode(0) == static_cast<quint32>(entry.mode));
            m_taskbarModeActions->addAction(action);
            const quint32 mode = static_cast<quint32>(entry.mode);
            connect(action, &QAction::triggered, this, [this, mode] {
                if (m_shellHost) m_shellHost->setTargetMode(0, mode);
            });
        }
    } else {
        auto *missingAction = taskbarMenu->addAction(
            m_shellHost ? m_shellHost->runtimeHint() : QStringLiteral("Shell 运行时不可用"));
        missingAction->setEnabled(false);
    }

    auto *stopAction = menu->addAction(QStringLiteral("停止壁纸"));
    menu->addSeparator();
    auto *quitAction = menu->addAction(QStringLiteral("退出程序"));
    m_trayIcon->setContextMenu(menu);

    connect(showAction, &QAction::triggered, this, &MainWindow::showControlWindow);
    connect(shortcutAction, &QAction::triggered, this, &MainWindow::createDesktopShortcut);
    connect(stopAction, &QAction::triggered, this, &MainWindow::stopWallpaper);
    connect(quitAction, &QAction::triggered, this, &MainWindow::quitApplication);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) showControlWindow();
    });
    m_trayIcon->show();
    m_trayReady = m_trayIcon->isVisible();
    if (!m_trayReady) {
        m_trayIcon->hide();
        retryWhenUnavailable();
    } else if (m_trayRetryTimer) {
        m_trayRetryTimer->stop();
    }
}

void MainWindow::updateDetails(const WallpaperItem *item)
{
    if (!item) {
        m_titleLabel->setText(QStringLiteral("未选择壁纸"));
        m_infoLabel->setText(QStringLiteral("从左侧壁纸库选择一个项目开始预览"));
        m_infoLabel->setToolTip(QString());
        updatePresentationControls(nullptr);
        return;
    }

    m_titleLabel->setText(item->title);
    const QString sourceName = QFileInfo(item->sourcePath).fileName().isEmpty()
        ? item->sourcePath : QFileInfo(item->sourcePath).fileName();
    m_infoLabel->setText(QStringLiteral("%1  ·  %2")
                             .arg(wallpaperKindName(item->kind), sourceName));
    m_infoLabel->setToolTip(QStringLiteral("来源：%1\n入口：%2")
                                .arg(item->sourcePath, item->entryPath));
    updatePresentationControls(item);
}

void MainWindow::updatePresentationControls(const WallpaperItem *item)
{
    const bool supported = item && (item->kind == WallpaperKind::Image || item->kind == WallpaperKind::Video);
    const bool isWeb = item && (item->kind == WallpaperKind::Web || item->kind == WallpaperKind::Scene);
    const bool hasRenderPreferences = isWeb || (item && item->kind == WallpaperKind::Video);
    m_renderPanel->setVisible(hasRenderPreferences);
    m_presentationPanel->setVisible(supported && item->kind == WallpaperKind::Video);
    m_webAudioPanel->setVisible(isWeb);
    m_canvasOverlay->setEnabledForItem(supported);
    if (supported) m_canvasOverlay->raise();
    if (isWeb) {
        m_updatingPresentation = true;
        const qreal volume = item->webAudioVolume >= 0.0
            ? item->webAudioVolume : defaultWebAudioVolume(*item);
        m_webAudioSlider->setValue(qRound(qBound<qreal>(0.0, volume, 1.0) * 100.0));
        m_webMuteButton->setChecked(item->webAudioMuted);
        m_webMuteButton->setText(item->webAudioMuted
            ? QStringLiteral("已静音") : QStringLiteral("静音"));
        m_updatingPresentation = false;
    }
    if (!supported) return;
    m_updatingPresentation = true;
    const QString previewPath = item->kind == WallpaperKind::Image
        ? item->entryPath : item->previewPath;
    QImageReader reader(previewPath);
    const QSize sourceSize = reader.size();
    if (sourceSize.width() > 0 && sourceSize.height() > 0) {
        m_canvasOverlay->setSourceAspect(static_cast<qreal>(sourceSize.width()) / sourceSize.height());
    } else {
        m_canvasOverlay->setSourceAspect(16.0 / 9.0);
    }
    m_canvasOverlay->setPresentation(item->scale, item->offsetX, item->offsetY);
    m_speedControl->setValue(item->playbackRate);
    m_speedControl->setEnabled(item->kind == WallpaperKind::Video);
    m_presentationPanel->setVisible(item->kind == WallpaperKind::Video);
    m_updatingPresentation = false;
}

void MainWindow::saveRenderPreferences()
{
    if (m_updatingPresentation) return;
    const int qualityK = m_qualityControl->currentData().toInt();
    const int targetFps = m_frameRateControl->currentData().toInt();
    QSettings settings;
    settings.setValue(QStringLiteral("runtime/outputQualityK"), qualityK);
    settings.setValue(QStringLiteral("runtime/outputFps"), targetFps);

    const WallpaperItem *selected = selectedItem();
    if (!selected || (selected->kind != WallpaperKind::Video && selected->kind != WallpaperKind::Web
                      && selected->kind != WallpaperKind::Scene)) return;

    WallpaperItem item = *selected;
    m_previewPlayer->setRenderPreferences(1, targetFps);
    m_previewPlayer->showSelectionPreview(item);

    if (settings.value(QStringLiteral("runtime/activeWallpaperId")).toString() != item.id) return;
    m_desktopPlayer->setRenderPreferences(qualityK, targetFps);
    m_desktopPlayer->play(item);
    if (item.kind == WallpaperKind::Video) m_desktopPlayer->hide();
}

void MainWindow::savePresentation()
{
    if (m_updatingPresentation) return;
    const WallpaperItem *selected = selectedItem();
    if (!selected || (selected->kind != WallpaperKind::Image && selected->kind != WallpaperKind::Video)) return;

    WallpaperItem item = *selected;
    item.scale = m_canvasOverlay->scale();
    item.offsetX = m_canvasOverlay->offsetX();
    item.offsetY = m_canvasOverlay->offsetY();
    item.playbackRate = item.kind == WallpaperKind::Video ? m_speedControl->value() : 1.0;
    m_library.updatePresentation(item);
    WallpaperItem original = item;
    original.scale = 1.0;
    original.offsetX = 0.0;
    original.offsetY = 0.0;
    m_previewPlayer->setPresentation(original);

    if (QSettings().value(QStringLiteral("runtime/activeWallpaperId")).toString() != item.id) return;
    if (item.kind == WallpaperKind::Image && !m_desktopHost.isAttached()) {
        applySelected();
        return;
    }
    m_desktopPlayer->setPresentation(item);
}

void MainWindow::saveWebAudio()
{
    if (m_updatingPresentation) return;
    const WallpaperItem *selected = selectedItem();
    if (!selected || selected->kind != WallpaperKind::Web) return;

    WallpaperItem item = *selected;
    item.webAudioVolume = m_webAudioSlider->value() / 100.0;
    item.webAudioMuted = m_webMuteButton->isChecked();
    m_library.updateWebAudio(item);
    m_previewPlayer->setWebAudio(item.webAudioVolume, item.webAudioMuted);
    if (QSettings().value(QStringLiteral("runtime/activeWallpaperId")).toString() == item.id) {
        m_desktopPlayer->setWebAudio(item.webAudioVolume, item.webAudioMuted);
    }
    updateWebAudioOwnership();
}

void MainWindow::checkForUpdates()
{
    if (!m_updateChecker) return;
    m_manualUpdateCheck = true;
    if (m_statusLabel) m_statusLabel->setText(QStringLiteral("正在检查更新…"));
    m_updateChecker->check();
}

void MainWindow::onUpdateAvailable(const UpdateInfo &info)
{
    m_manualUpdateCheck = false;
    if (m_statusLabel)
        m_statusLabel->setText(QStringLiteral("发现新版本 %1").arg(info.latestVersion));

    auto *dialog = new UpdateDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setInfo(info);
    // 应用内下载完成后，退出本进程让替换脚本覆盖旧版并重启（Windows 不允许
    // 覆盖正在运行的 exe，所以必须由脚本在进程退出后接管）。退出前先明确告知，
    // 避免程序"毫无征兆地自己关掉"。
    connect(dialog, &UpdateDialog::installReady, this, [this]() {
        RoseUi::showMessage(this, QStringLiteral("更新已就绪"),
                            QStringLiteral("新版安装包已下载完成。\n"
                                           "点击「知道了」后将关闭程序，自动替换旧版并重新启动。"));
        quitApplication();
    });
    dialog->show();
}

void MainWindow::onUpdateUnavailable()
{
    // 静默检测（非手动）时什么都不做，不打扰用户。
    if (!m_manualUpdateCheck) return;
    m_manualUpdateCheck = false;
    if (m_statusLabel) m_statusLabel->setText(QStringLiteral("已是最新版本"));
    RoseUi::showMessage(this, QStringLiteral("检查更新"),
                        QStringLiteral("当前版本 %1 已是最新。")
                            .arg(UpdateChecker::currentVersion()));
}

void MainWindow::onNoReleasePublished()
{
    if (!m_manualUpdateCheck) return;
    m_manualUpdateCheck = false;
    if (m_statusLabel) m_statusLabel->setText(QStringLiteral("暂无发布版本"));
    RoseUi::showMessage(this, QStringLiteral("检查更新"),
                        QStringLiteral("该仓库还没有发布任何版本，\n暂时无法比较更新。"));
}

void MainWindow::onUpdateCheckFailed(const QString &error)
{
    if (!m_manualUpdateCheck) return;
    m_manualUpdateCheck = false;
    if (m_statusLabel) m_statusLabel->setText(QStringLiteral("检查更新失败"));
    RoseUi::showMessage(this, QStringLiteral("检查更新"),
                        QStringLiteral("无法连接更新服务器，请检查网络后重试。\n%1").arg(error),
                        RoseUi::MessageKind::Warning);
}
