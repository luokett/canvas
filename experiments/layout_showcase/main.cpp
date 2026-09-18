#include <QApplication>
#include <QComboBox>
#include <QColor>
#include <QFrame>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMoveEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSplitter>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <cmath>

namespace {

struct Palette {
    QString name;
    QString colorA;
    QString colorB;
    QString colorC;
    QString background;
    QString accent;
    QString text;
    QString muted;
    QString windowText;
    QString surfaceText;
    QString previewText;
};

const QVector<Palette> palettes = {
    {QStringLiteral("极地玫瑰"), QStringLiteral("#c36f8b"), QStringLiteral("#111e30"), QStringLiteral("#9aa4b0"), QStringLiteral("#c36f8b"), QStringLiteral("#c36f8b"), QStringLiteral("#111e30"), QStringLiteral("#9aa4b0"), QStringLiteral("#9aa4b0"), QStringLiteral("#c36f8b"), QStringLiteral("#111e30")},
    {QStringLiteral("玄武黑"), QStringLiteral("#1f2226"), QStringLiteral("#919aa4"), QStringLiteral("#e6e8e5"), QStringLiteral("#1f2226"), QStringLiteral("#1f2226"), QStringLiteral("#e6e8e5"), QStringLiteral("#919aa4"), QStringLiteral("#e6e8e5"), QStringLiteral("#1f2226"), QStringLiteral("#1f2226")},
    {QStringLiteral("暮光紫"), QStringLiteral("#977dbf"), QStringLiteral("#96a7c9"), QStringLiteral("#d6aac2"), QStringLiteral("#977dbf"), QStringLiteral("#977dbf"), QStringLiteral("#d6aac2"), QStringLiteral("#96a7c9"), QStringLiteral("#d6aac2"), QStringLiteral("#977dbf"), QStringLiteral("#977dbf")},
    {QStringLiteral("冰裂青"), QStringLiteral("#2fbbd2"), QStringLiteral("#0c2b4e"), QStringLiteral("#deeaf0"), QStringLiteral("#2fbbd2"), QStringLiteral("#2fbbd2"), QStringLiteral("#0c2b4e"), QStringLiteral("#deeaf0"), QStringLiteral("#0c2b4e"), QStringLiteral("#deeaf0"), QStringLiteral("#2fbbd2")},
    {QStringLiteral("极夜蓝"), QStringLiteral("#0d2349"), QStringLiteral("#bdcddc"), QStringLiteral("#768294"), QStringLiteral("#0d2349"), QStringLiteral("#0d2349"), QStringLiteral("#bdcddc"), QStringLiteral("#768294"), QStringLiteral("#bdcddc"), QStringLiteral("#0d2349"), QStringLiteral("#0d2349")}
};

QString rgba(const QString &hex, int alpha)
{
    const QColor color(hex);
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
}

Palette restoredPalette(const Palette &source)
{
    Palette palette = source;

    if (source.colorA == QStringLiteral("#c36f8b")) {
        palette.background = source.colorB;
        palette.accent = source.colorA;
        palette.text = source.colorC;
        palette.muted = source.colorC;
    } else if (source.colorA == QStringLiteral("#1f2226")) {
        palette.background = source.colorA;
        palette.accent = source.colorC;
        palette.text = source.colorC;
        palette.muted = source.colorB;
    } else if (source.colorA == QStringLiteral("#977dbf")) {
        palette.background = source.colorA;
        palette.accent = source.colorC;
        palette.text = source.colorC;
        palette.muted = source.colorB;
    } else if (source.colorA == QStringLiteral("#2fbbd2")) {
        palette.background = source.colorB;
        palette.accent = source.colorA;
        palette.text = source.colorC;
        palette.muted = source.colorA;
    } else if (source.colorA == QStringLiteral("#0d2349")) {
        palette.background = source.colorA;
        palette.accent = source.colorB;
        palette.text = source.colorB;
        palette.muted = source.colorC;
    }

    palette.windowText = palette.text;
    palette.surfaceText = palette.text;
    palette.previewText = palette.text;
    return palette;
}

QString styleFor(const Palette &palette)
{
    const bool isRose = palette.name == QStringLiteral("极地玫瑰");
    const QString background = palette.background;
    const QString panel = rgba(palette.accent, isRose ? 18 : 26);
    const QString panelAlt = rgba(palette.accent, isRose ? 30 : 38);
    const QString border = rgba(palette.text, isRose ? 78 : 105);
    const QString text = palette.windowText;
    const QString muted = palette.muted;
    const QString accent = palette.accent;
    const QString controlFill = rgba(palette.accent, isRose ? 18 : 24);
    const QString surfaceText = palette.surfaceText;
    const QString primaryText = palette.background;
    const QString baseStyle = QStringLiteral(
        "QMainWindow{background:%1;} QWidget{color:%2;font-family:'Segoe UI','Microsoft YaHei UI';font-size:13px;}"
        "QFrame#surface,QFrame#toolbarSurface,QFrame#librarySurface,QFrame#inspectorSurface,QFrame#controlSurface,QFrame#headerSurface,QFrame#workspaceHeader{background:%3;border:1px solid %4;border-radius:14px;}"
        "QFrame#preview{background:%5;border:1px solid %4;border-radius:16px;}"
        "QFrame#surface QLabel,QFrame#toolbarSurface QLabel,QFrame#librarySurface QLabel,QFrame#inspectorSurface QLabel,QFrame#controlSurface QLabel,QFrame#headerSurface QLabel,QFrame#workspaceHeader QLabel{color:%10;}"
        "QFrame#surface QLineEdit,QFrame#surface QComboBox,QFrame#toolbarSurface QLineEdit,QFrame#toolbarSurface QComboBox,QFrame#librarySurface QLineEdit,QFrame#librarySurface QComboBox,QFrame#inspectorSurface QLineEdit,QFrame#inspectorSurface QComboBox,QFrame#controlSurface QLineEdit,QFrame#controlSurface QComboBox,QFrame#headerSurface QLineEdit,QFrame#headerSurface QComboBox{color:%10;}"
        "QFrame#preview{color:%11;}"
        "QLabel#brand{color:%2;font-size:26px;font-weight:700;} QLabel#kicker{color:%6;font-size:11px;font-weight:700;}"
        "QLabel#muted{color:%7;} QLabel#title{color:%2;font-size:21px;font-weight:700;} QLabel#section{color:%2;font-size:15px;font-weight:700;}"
        "QLabel#hint{color:%7;font-size:11px;} QLabel#badge{background:%8;color:%2;border-radius:12px;padding:5px 12px;font-weight:700;}"
        "QLabel#paletteValues{color:%7;font-size:11px;font-family:'Consolas','Segoe UI';}"
        "QPushButton{min-height:36px;padding:0 15px;border:1px solid %4;border-radius:8px;background:%8;color:%10;font-weight:600;}"
        "QPushButton:hover{background:%6;color:%2;} QPushButton#primary{background:%6;color:%12;border:0;} QPushButton#primary:hover{background:%9;color:%12;} QPushButton#danger{color:%6;}"
        "QLineEdit,QComboBox{min-height:34px;border:1px solid %4;border-radius:8px;padding:0 9px;background:%8;color:%2;} QLineEdit:focus,QComboBox:focus{border:2px solid %6;}"
        "QListWidget{border:0;background:transparent;outline:0;} QListWidget::item{padding:9px;border-radius:9px;} QListWidget::item:selected{background:%8;color:%10;} QListWidget::item:hover{background:%8;}"
        "QSlider::groove:horizontal{height:5px;background:%4;border-radius:2px;} QSlider::sub-page:horizontal{background:%6;border-radius:2px;} QSlider::handle:horizontal{width:15px;margin:-5px 0;border-radius:7px;background:%6;}"
        "QComboBox QAbstractItemView{background:%1;color:%2;selection-background-color:%8;} QSplitter#workspaceSplitter::handle{background:transparent;} QSplitter#workspaceSplitter::handle:hover{background:%6;}"
        "QToolButton{min-width:28px;min-height:28px;border:0;border-radius:7px;color:%7;font-size:18px;} QToolButton:hover{background:%8;color:%2;}"
    ).arg(background, text, panel, border, panelAlt, accent, muted, controlFill, accent,
          surfaceText, palette.previewText, primaryText);

    if (!isRose) return baseStyle;

    return baseStyle + QStringLiteral(
        "QFrame#surface{border-radius:18px;}"
        "QFrame#headerSurface{background:%2;border:1px solid %1;border-radius:18px;}"
        "QFrame#toolbarSurface{background:%3;border-color:%1;} QFrame#librarySurface{background:%4;border-color:%1;}"
        "QFrame#workspaceHeader{background:%3;border-color:%1;border-radius:14px;}"
        "QFrame#preview{background:%5;border-radius:20px;border-color:%1;}"
        "QFrame#inspectorSurface,QFrame#controlSurface{background:%6;border-color:%1;}"
        "QPushButton{min-height:38px;border-radius:10px;background:%7;border-color:%1;}"
        "QPushButton:hover{background:%7;border-color:%9;color:%9;}"
        "QPushButton:pressed{background:%6;padding-top:2px;}"
        "QPushButton#primary{background:%8;color:%5;border:1px solid %8;}"
        "QPushButton#primary:hover{background:%9;color:%5;border-color:%9;}"
        "QPushButton#danger{color:%9;} QPushButton#danger:hover{background:%7;color:%9;border-color:%9;}"
        "QLineEdit,QComboBox{border-radius:10px;background:%7;border-color:%1;}"
        "QLineEdit:hover,QComboBox:hover{border-color:%9;} QLineEdit:focus,QComboBox:focus{border:2px solid %9;}"
        "QListWidget::item{padding:10px;border-radius:10px;} QListWidget::item:hover{background:%7;color:%9;}"
        "QListWidget::item:selected{background:%8;color:%9;}"
        "QToolButton{border-radius:9px;} QToolButton:hover{background:%7;color:%9;}"
    ).arg(rgba(palette.text, 78), rgba(palette.background, 250), rgba(palette.background, 246),
          rgba(palette.background, 184), palette.background, rgba(palette.background, 184),
          rgba(palette.accent, 18), palette.accent, QStringLiteral("#f5dce2"));
}

class PreviewCanvas final : public QFrame {
public:
    explicit PreviewCanvas(QWidget *parent = nullptr) : QFrame(parent)
    {
        setObjectName(QStringLiteral("preview"));
        setMinimumHeight(330);
    }
    void setPalette(const Palette &palette) { m_palette = palette; update(); }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QFrame::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRect area = rect().adjusted(24, 24, -24, -24);
        painter.setPen(Qt::NoPen);
        const bool isRose = m_palette.name == QStringLiteral("极地玫瑰");
        if (isRose) {
            paintSurfaceDetail(painter, rect(), m_palette);
            return;
        }
        painter.setBrush(QColor(m_palette.background));
        painter.drawRoundedRect(area, 12, 12);
        painter.setBrush(QColor(m_palette.accent));
        painter.drawRoundedRect(QRect(area.left() + 22, area.top() + 24, 148, 12), 6, 6);
        painter.setBrush(QColor(m_palette.text));
        painter.drawRoundedRect(QRect(area.left() + 22, area.top() + 58, area.width() - 44, 9), 4, 4);
        painter.drawRoundedRect(QRect(area.left() + 22, area.top() + 82, area.width() * 0.68, 9), 4, 4);
        painter.setBrush(QColor(m_palette.accent));
        painter.drawRoundedRect(QRect(area.left() + 22, area.bottom() - 86, area.width() - 44, 42), 9, 9);
        painter.setBrush(QColor(m_palette.text));
        painter.drawRoundedRect(QRect(area.right() - 132, area.bottom() - 76, 104, 22), 11, 11);
        painter.setPen(QColor(m_palette.text));
        painter.setFont(QFont(QStringLiteral("Segoe UI"), 15, QFont::DemiBold));
        painter.drawText(QRect(area.left() + 22, area.top() + 104, area.width() - 44, 28),
                         Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("桌面场景预览"));
        painter.setPen(QColor(m_palette.muted));
        painter.setFont(QFont(QStringLiteral("Segoe UI"), 10));
        painter.drawText(QRect(area.left() + 22, area.top() + 132, area.width() - 44, 22),
                         Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("主文字 / 辅助文字 / 当前预设"));
        painter.setPen(QColor(m_palette.background));
        painter.setFont(QFont(QStringLiteral("Segoe UI"), 9, QFont::DemiBold));
        painter.drawText(QRect(area.right() - 132, area.bottom() - 76, 104, 22),
                         Qt::AlignCenter, QStringLiteral("应用"));
    }

public:
    static void paintSurfaceDetail(QPainter &painter, const QRect &bounds,
                                   const Palette &palette)
    {
        const QColor rose(palette.accent);
        const QColor light(245, 220, 226);
        QColor frameInk(palette.background);
        frameInk.setAlpha(205);
        const QRectF outer = QRectF(bounds).adjusted(8, 8, -8, -8);
        const QRectF inner = outer.adjusted(5, 5, -5, -5);
        painter.save();
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(frameInk, 3.0,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawRoundedRect(outer, 12, 12);
        painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 145), 1.2,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawRoundedRect(inner, 9, 9);

        painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 205), 2.0,
                            Qt::SolidLine, Qt::SquareCap));
        const qreal arm = qBound(8.0, qMin(bounds.width(), bounds.height()) * 0.16, 18.0);
        const qreal gap = 13.0;
        painter.drawLine(QPointF(outer.left() + gap, outer.top() + arm),
                         QPointF(outer.left() + gap, outer.top() + gap));
        painter.drawLine(QPointF(outer.left() + gap, outer.top() + gap),
                         QPointF(outer.left() + gap + arm, outer.top() + gap));
        painter.drawLine(QPointF(outer.right() - gap - arm, outer.top() + gap),
                         QPointF(outer.right() - gap, outer.top() + gap));
        painter.drawLine(QPointF(outer.right() - gap, outer.top() + gap),
                         QPointF(outer.right() - gap, outer.top() + arm));
        painter.drawLine(QPointF(outer.left() + gap, outer.bottom() - arm),
                         QPointF(outer.left() + gap, outer.bottom() - gap));
        painter.drawLine(QPointF(outer.left() + gap, outer.bottom() - gap),
                         QPointF(outer.left() + gap + arm, outer.bottom() - gap));
        painter.drawLine(QPointF(outer.right() - gap - arm, outer.bottom() - gap),
                         QPointF(outer.right() - gap, outer.bottom() - gap));
        painter.drawLine(QPointF(outer.right() - gap, outer.bottom() - gap),
                         QPointF(outer.right() - gap, outer.bottom() - arm));

        painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 185), 2.0,
                            Qt::SolidLine, Qt::SquareCap));
        const qreal stripeStart = outer.left() + qBound(54.0, bounds.width() * 0.18, 112.0);
        for (int index = 0; index < 4; ++index) {
            const qreal x = stripeStart + index * 15.0;
            painter.drawLine(QPointF(x, outer.top() - 2), QPointF(x + 7, outer.top() + 5));
            painter.drawLine(QPointF(outer.right() - x + outer.left(), outer.bottom() + 2),
                             QPointF(outer.right() - x + outer.left() - 7, outer.bottom() - 5));
        }

        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 150));
        const qreal dotSize = qBound(1.0, bounds.width() * 0.004, 2.0);
        for (int index = 0; index < 4; ++index)
            painter.drawEllipse(QPointF(outer.right() - 24 - index * 8, outer.top() + 16),
                                dotSize, dotSize);

        if (bounds.width() >= 150 && bounds.height() >= 54) {
            const qreal bandWidth = qBound(34.0, bounds.width() * 0.16, 78.0);
            const QRectF band(outer.right() - bandWidth - 16, outer.bottom() - 11,
                              bandWidth, 6);
            painter.save();
            painter.setClipRect(band);
            painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 190));
            painter.drawRect(band);
            painter.setBrush(QColor(light.red(), light.green(), light.blue(), 170));
            for (qreal x = band.left() - band.height(); x < band.right(); x += 14.0) {
                QPolygonF stripe;
                stripe << QPointF(x, band.top())
                       << QPointF(x + band.height() * 0.6, band.top())
                       << QPointF(x + band.height() * 0.1, band.bottom())
                       << QPointF(x - band.height() * 0.5, band.bottom());
                painter.drawPolygon(stripe);
            }
            painter.restore();
        }
        painter.restore();
    }

    static void paintTitlePlate(QPainter &painter, const QRectF &area,
                                const Palette &palette, const QString &text,
                                qreal angle = -2.0)
    {
        if (area.width() < 58 || area.height() < 12) return;
        const QColor rose(palette.accent);
        const QColor light(245, 220, 226);
        QColor dark(palette.background);
        dark.setAlpha(235);
        painter.save();
        painter.translate(area.center());
        painter.rotate(angle);
        const QRectF plate(-area.width() / 2.0, -area.height() / 2.0,
                           area.width(), area.height());
        painter.setBrush(dark);
        painter.setPen(QPen(dark, 4.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawRect(plate);
        painter.setBrush(QColor(light.red(), light.green(), light.blue(), 235));
        painter.setPen(QPen(rose, 1.8, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawRect(plate.adjusted(2, 2, -2, -2));
        painter.setPen(dark);
        painter.setFont(comicFont(qBound(7, static_cast<int>(area.height() * 0.58), 13)));
        painter.drawText(plate.adjusted(5, 0, -5, 0), Qt::AlignCenter, text);

        painter.setPen(QPen(rose, 1.6, Qt::SolidLine, Qt::SquareCap));
        const qreal marker = qBound(7.0, area.height() * 0.42, 10.0);
        painter.drawLine(QPointF(plate.left() - marker, plate.top() + 3),
                         QPointF(plate.left() - 2, plate.top() + 3));
        painter.drawLine(QPointF(plate.right() + 2, plate.bottom() - 3),
                         QPointF(plate.right() + marker, plate.bottom() - 3));
        painter.restore();
    }

    static void paintRoseMotionDirect(QPainter &painter, const QRect &area,
                                      const Palette &palette, qreal motionOffset,
                                      bool drawFrame)
    {
        const QColor rose(palette.accent);
        const QColor light(245, 220, 226);
        const int tileWidth = 540;
        const int tileHeight = 330;
        painter.save();
        painter.setClipRect(area);

        for (int row = -2; row <= 4; ++row) {
            for (int column = -2; column <= 4; ++column) {
                const qreal x = area.left() + column * tileWidth + motionOffset * tileWidth;
                const qreal y = area.top() + row * tileHeight - motionOffset * tileHeight;
                painter.save();
                painter.translate(x, y);
                painter.rotate(-14);

                const int tileIndex = (row + column + 20) % 4;
                const QString word = tileIndex == 0 ? QStringLiteral("POW!")
                                   : tileIndex == 1 ? QStringLiteral("BAM!")
                                   : tileIndex == 2 ? QStringLiteral("ROSE")
                                                    : QStringLiteral("WATCH!");
                const QRectF wordBox(22, 44, 282, 112);

                painter.setBrush(Qt::NoBrush);
                if (tileIndex == 0) {
                    painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 82), 2.0));
                    const QPointF origin(150, 96);
                    for (int ray = 0; ray < 11; ++ray) {
                        const qreal angle = -1.35 + ray * 0.27;
                        painter.drawLine(origin, origin + QPointF(std::cos(angle) * 132, std::sin(angle) * 132));
                    }
                    painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 64), 2.0));
                    painter.drawEllipse(QRectF(82, 28, 148, 148));
                } else if (tileIndex == 1) {
                    QPainterPath burst;
                    const QPointF center(172, 102);
                    for (int point = 0; point < 24; ++point) {
                        const qreal angle = point * 3.14159265358979323846 / 12.0;
                        const qreal radius = point % 2 == 0 ? 112.0 : 76.0;
                        const QPointF vertex = center + QPointF(std::cos(angle) * radius,
                                                                std::sin(angle) * radius);
                        if (point == 0) burst.moveTo(vertex); else burst.lineTo(vertex);
                    }
                    burst.closeSubpath();
                    painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 42));
                    painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 68), 2.0));
                    painter.drawPath(burst);
                    painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 78), 2.0));
                    painter.drawLine(QPointF(28, 32), QPointF(82, 66));
                    painter.drawLine(QPointF(266, 146), QPointF(326, 178));
                } else if (tileIndex == 2) {
                    painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 76), 2.0));
                    painter.drawEllipse(QRectF(94, 20, 156, 156));
                    painter.drawEllipse(QRectF(116, 42, 112, 112));
                    painter.drawLine(QPointF(172, 8), QPointF(172, 34));
                    painter.drawLine(QPointF(172, 162), QPointF(172, 192));
                    painter.drawLine(QPointF(66, 98), QPointF(94, 98));
                    painter.drawLine(QPointF(250, 98), QPointF(278, 98));
                } else if (tileIndex == 3) {
                    paintWarningTape(painter, QRectF(18, 164, 300, 28), palette,
                                     QStringLiteral("CAUTION  /  NO ENTRY"), -3.0);
                    painter.setPen(QPen(QColor(light.r继续解决问题ed(), light.green(), light.blue(), 74), 2.0));
                    painter.drawLine(QPointF(286, 24), QPointF(334, 54));
                    painter.drawLine(QPointF(298, 44), QPointF(346, 74));
                }

                painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 28));
                for (int dotX = 34; dotX < 214; dotX += 13) {
                    for (int dotY = 32; dotY < 134; dotY += 13)
                        painter.drawEllipse(QPointF(dotX, dotY), 1.4, 1.4);
                }


                QPainterPath sticker;
                if (tileIndex == 0) {
                    sticker.moveTo(14, 72);
                    sticker.lineTo(34, 44);
                    sticker.lineTo(70, 50);
                    sticker.lineTo(100, 30);
                    sticker.lineTo(138, 46);
                    sticker.lineTo(182, 34);
                    sticker.lineTo(218, 48);
                    sticker.lineTo(270, 36);
                    sticker.lineTo(306, 66);
                    sticker.lineTo(292, 130);
                    sticker.lineTo(242, 144);
                    sticker.lineTo(204, 136);
                    sticker.lineTo(150, 148);
                    sticker.lineTo(112, 136);
                    sticker.lineTo(44, 150);
                    sticker.closeSubpath();
                } else if (tileIndex == 1) {
                    sticker.addRoundedRect(QRectF(14, 34, 300, 112), 18, 18);
                    sticker.moveTo(58, 142);
                    sticker.lineTo(38, 168);
                    sticker.lineTo(88, 148);
                    sticker.closeSubpath();
                } else if (tileIndex == 2) {
                    sticker.addEllipse(QRectF(22, 28, 300, 132));
                } else {
                    sticker.moveTo(10, 52);
                    sticker.lineTo(304, 28);
                    sticker.lineTo(320, 136);
                    sticker.lineTo(28, 158);
                    sticker.closeSubpath();
                }
                painter.setBrush(QColor(palette.background));
                painter.setPen(QPen(QColor(palette.background), 12.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPath(sticker);
                painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 86));
                painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 118), 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPath(sticker);

                painter.setFont(comicFont(tileIndex == 2 ? 68 : 72));
                painter.setPen(QPen(QColor(palette.background), 9.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawText(wordBox, Qt::AlignCenter, word);
                painter.setPen(QColor(rose.red(), rose.green(), rose.blue(), 190));
                painter.drawText(wordBox, Qt::AlignCenter, word);
                painter.setPen(QColor(light.red(), light.green(), light.blue(), 110));
                painter.setFont(comicFont(tileIndex == 2 ? 68 : 78));
                painter.drawText(wordBox.translated(3, -3), Qt::AlignCenter, word);
                painter.setPen(QColor(light.red(), light.green(), light.blue(), 82));
                painter.setFont(comicFont(11));
                painter.drawText(QPointF(34, 178), tileIndex == 0
                                     ? QStringLiteral("ACTION  /  IMPACT")
                                     : tileIndex == 3 ? QStringLiteral("RESTRICTED  /  KEEP OUT")
                                                      : QStringLiteral("MANGA  /  MOTION STUDY"));
                painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 130), 3.0, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(QPointF(32, 188), QPointF(168, 178));
                painter.drawLine(QPointF(176, 178), QPointF(246, 184));

                painter.restore();
            }
        }

        if (drawFrame)
            paintRoseFrame(painter, area, palette);
        painter.restore();
    }

    static void paintRoseMotion(QPainter &painter, const QRect &area,
                                const Palette &palette, qreal motionOffset)
    {
        constexpr int tileWidth = 540;
        constexpr int tileHeight = 330;
        static QImage cachedMotion;
        static QSize cachedViewport;
        static QString cachedPalette;
        const QString cacheKey = palette.background + palette.accent + palette.text;

        if (cachedMotion.isNull() || cachedViewport != area.size() || cachedPalette != cacheKey) {
            cachedViewport = area.size();
            cachedPalette = cacheKey;
            cachedMotion = QImage(area.width() + tileWidth * 2,
                                  area.height() + tileHeight * 2,
                                  QImage::Format_ARGB32_Premultiplied);
            cachedMotion.fill(Qt::transparent);
            QPainter cachePainter(&cachedMotion);
            cachePainter.setRenderHint(QPainter::Antialiasing);
            cachePainter.translate(tileWidth, tileHeight);
            paintRoseMotionDirect(cachePainter,
                                  QRect(-tileWidth, -tileHeight, cachedMotion.width(), cachedMotion.height()),
                                  palette, 0.0, false);
        }

        painter.save();
        painter.setClipRect(area);
        const QPointF cacheOrigin(area.left() - tileWidth + motionOffset * tileWidth,
                                  area.top() - tileHeight - motionOffset * tileHeight);
        painter.drawImage(cacheOrigin, cachedMotion);
        paintRoseFrame(painter, area, palette);
        painter.restore();
    }

    static QFont comicFont(int pointSize)
    {
        const QString family = QFontDatabase::families().contains(QStringLiteral("Comic Sans MS"))
                                    ? QStringLiteral("Comic Sans MS")
                                    : QStringLiteral("Impact");
        return QFont(family, pointSize, QFont::Black);
    }

    static void paintWarningTape(QPainter &painter, const QRectF &area,
                                 const Palette &palette, const QString &text, qreal angle)
    {
        painter.save();
        painter.translate(area.center());
        painter.rotate(angle);
        const QRectF tape(-area.width() / 2.0, -area.height() / 2.0,
                          area.width(), area.height());
        painter.setClipRect(tape);
        painter.setBrush(QColor(palette.accent));
        painter.setPen(QPen(QColor(palette.background), 2.0));
        painter.drawRect(tape);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(245, 220, 226, 190));
        for (qreal x = tape.left() - tape.height(); x < tape.right(); x += 30.0) {
            QPolygonF stripe;
            stripe << QPointF(x, tape.top())
                   << QPointF(x + tape.height() * 0.72, tape.top())
                   << QPointF(x + tape.height() * 0.12, tape.bottom())
                   << QPointF(x - tape.height() * 0.60, tape.bottom());
            painter.drawPolygon(stripe);
        }
        painter.setPen(QColor(palette.background));
        painter.setFont(comicFont(qMax(8, static_cast<int>(area.height() * 0.48))));
        painter.drawText(tape, Qt::AlignCenter, text);
        painter.restore();
    }

    static void paintRoseFrame(QPainter &painter, const QRect &area, const Palette &palette)
    {
        const QColor rose(palette.accent);
        const QColor light(245, 220, 226);
        const QRect frame = area.adjusted(18, 18, -18, -18);
        const QRect inner = frame.adjusted(20, 20, -20, -20);
        QPainterPath outer;
        outer.moveTo(frame.left() + 34, frame.top());
        outer.lineTo(frame.right() - 34, frame.top());
        outer.lineTo(frame.right(), frame.top() + 34);
        outer.lineTo(frame.right(), frame.bottom() - 34);
        outer.lineTo(frame.right() - 34, frame.bottom());
        outer.lineTo(frame.left() + 34, frame.bottom());
        outer.lineTo(frame.left(), frame.bottom() - 34);
        outer.lineTo(frame.left(), frame.top() + 34);
        outer.closeSubpath();

        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(palette.background), 18.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawPath(outer);
        painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 150), 7.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawPath(outer);

        QPainterPath innerPath;
        innerPath.moveTo(inner.left() + 22, inner.top());
        innerPath.lineTo(inner.right() - 22, inner.top());
        innerPath.lineTo(inner.right(), inner.top() + 22);
        innerPath.lineTo(inner.right(), inner.bottom() - 22);
        innerPath.lineTo(inner.right() - 22, inner.bottom());
        innerPath.lineTo(inner.left() + 22, inner.bottom());
        innerPath.lineTo(inner.left(), inner.bottom() - 22);
        innerPath.lineTo(inner.left(), inner.top() + 22);
        innerPath.closeSubpath();
        painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 100), 2.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter.drawPath(innerPath);

        paintWarningTape(painter, QRectF(frame.left() + 114, frame.top() - 10, 188, 24),
                         palette, QStringLiteral("NO ENTRY"), -4.0);
        paintWarningTape(painter, QRectF(frame.right() - 232, frame.bottom() + 8, 214, 24),
                         palette, QStringLiteral("CAUTION"), -4.0);

        painter.setPen(QPen(QColor(rose.red(), rose.green(), rose.blue(), 120), 3.0));
        for (int index = 0; index < 26; ++index) {
            const qreal x = frame.left() + 52 + index * 22;
            painter.drawLine(QPointF(x, frame.top() - 2), QPointF(x + 8, frame.top() + 8));
            painter.drawLine(QPointF(x, frame.bottom() + 2), QPointF(x + 8, frame.bottom() - 8));
        }
        for (int index = 0; index < 16; ++index) {
            const qreal y = frame.top() + 54 + index * 22;
            painter.drawLine(QPointF(frame.left() - 2, y), QPointF(frame.left() + 8, y + 8));
            painter.drawLine(QPointF(frame.right() + 2, y), QPointF(frame.right() - 8, y + 8));
        }

        painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 68));
        painter.setPen(QPen(QColor(palette.background), 3.0));
        const QPointF corners[] = {
            QPointF(frame.left() + 24, frame.top() + 24),
            QPointF(frame.right() - 24, frame.top() + 24),
            QPointF(frame.left() + 24, frame.bottom() - 24),
            QPointF(frame.right() - 24, frame.bottom() - 24)
        };
        for (const QPointF &corner : corners) {
            painter.drawEllipse(corner, 24.0, 24.0);
            painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 115), 1.2));
            for (int ring = 1; ring < 4; ++ring)
                painter.drawEllipse(corner, 24.0 - ring * 5.0, 24.0 - ring * 5.0);
            painter.setPen(QPen(QColor(palette.background), 3.0));
        }

        painter.setBrush(QColor(rose.red(), rose.green(), rose.blue(), 54));
        painter.setPen(Qt::NoPen);
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 10; ++column) {
                const qreal x = frame.left() + 42 + column * 14;
                const qreal y = frame.top() + 20 + row * 8;
                painter.drawEllipse(QPointF(x, y), 1.7, 1.7);
                painter.drawEllipse(QPointF(frame.right() - 42 - column * 14, frame.bottom() - 20 - row * 8), 1.7, 1.7);
            }
        }

        painter.setPen(QColor(light.red(), light.green(), light.blue(), 150));
        painter.setFont(comicFont(11));
        painter.drawText(QRect(frame.left() + 46, frame.top() + 13, 160, 24),
                         Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("ROSE COMICS"));
        painter.drawText(QRect(frame.right() - 184, frame.bottom() - 36, 138, 24),
                         Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("ISSUE 01"));

        painter.setPen(QPen(QColor(light.red(), light.green(), light.blue(), 145), 2.0));
        painter.drawLine(QPointF(frame.left() + 50, frame.top() + 42),
                         QPointF(frame.left() + 84, frame.top() + 42));
        painter.drawLine(QPointF(frame.left() + 50, frame.top() + 48),
                         QPointF(frame.left() + 72, frame.top() + 48));
        painter.drawLine(QPointF(frame.right() - 84, frame.bottom() - 48),
                         QPointF(frame.right() - 50, frame.bottom() - 48));
        painter.drawLine(QPointF(frame.right() - 72, frame.bottom() - 42),
                         QPointF(frame.right() - 50, frame.bottom() - 42));
    }

private:
    Palette m_palette = palettes.first();
};

class ComicFrame final : public QFrame {
public:
    explicit ComicFrame(QWidget *parent = nullptr) : QFrame(parent) {}

    void setComicPalette(const Palette &palette)
    {
        m_palette = palette;
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QFrame::paintEvent(event);
        if (m_palette.name != QStringLiteral("极地玫瑰")) return;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        PreviewCanvas::paintSurfaceDetail(painter, rect(), m_palette);

        const bool compact = width() < 190 || height() < 62;
        if (compact) return;
        const QString role = objectName();
        if (role == QStringLiteral("toolbarSurface")) {
            PreviewCanvas::paintTitlePlate(painter, QRectF(22, 1, 106, 17),
                                           m_palette, QStringLiteral("ACTION 01"), -2.0);
        } else if (role == QStringLiteral("controlSurface")) {
            PreviewCanvas::paintTitlePlate(painter, QRectF(18, 1, 94, 17),
                                           m_palette, QStringLiteral("CAUTION"), -2.0);
        } else if (role == QStringLiteral("librarySurface")) {
            const qreal plateWidth = qBound(92.0, width() * 0.36, 146.0);
            PreviewCanvas::paintTitlePlate(painter, QRectF(18, 1, plateWidth, 18),
                                           m_palette, QStringLiteral("RESTRICTED"), -2.5);
        } else if (role == QStringLiteral("workspaceHeader")) {
            PreviewCanvas::paintTitlePlate(painter, QRectF(width() - 122, 1, 104, 17),
                                           m_palette, QStringLiteral("LIVE SCENE"), 2.0);
        } else if (role == QStringLiteral("inspectorSurface")) {
            PreviewCanvas::paintTitlePlate(painter, QRectF(18, 1, 92, 17),
                                           m_palette, QStringLiteral("CONTROL"), -2.0);
        }
    }

private:
    Palette m_palette = palettes.first();
};

class ComicButton final : public QPushButton {
public:
    explicit ComicButton(const QString &text, QWidget *parent = nullptr)
        : QPushButton(text, parent)
    {
        setProperty("comicButton", true);
    }

    void setRoseMode(bool enabled)
    {
        m_roseMode = enabled;
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QPushButton::paintEvent(event);
        if (!m_roseMode || width() < 82 || height() < 28) return;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const qreal shortEdge = qMin(width(), height());
        const qreal line = qBound(1.0, shortEdge * 0.045, 2.0);
        painter.setPen(QPen(QColor("#f5dce2"), line));
        painter.drawLine(QPointF(10, qBound(7.0, height() * 0.25, 12.0)),
                         QPointF(10 + qBound(8.0, width() * 0.09, 16.0), 5));
        if (width() >= 108) {
            painter.drawLine(QPointF(10, qBound(14.0, height() * 0.43, 20.0)),
                             QPointF(10 + qBound(10.0, width() * 0.12, 22.0), 7));
        }

        if (height() >= 24) {
            const qreal tapeHeight = qBound(5.0, height() * 0.17, 9.0);
            const qreal tapeWidth = qBound(26.0, width() * 0.30, 68.0);
            const QRectF tape(width() - tapeWidth - 9, height() - tapeHeight - 3,
                              tapeWidth, tapeHeight);
            PreviewCanvas::paintWarningTape(
                painter, tape, palettes.first(), width() >= 130 && height() >= 34
                    ? QStringLiteral("CAUTION") : QString(), 0.0);
        }

        if (width() >= 130 && height() >= 34) {
            const qreal tabWidth = qBound(18.0, shortEdge * 0.48, 28.0);
            const QRectF tab(width() - tabWidth - 7, 5, tabWidth, 5);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor("#f5dce2"));
            painter.drawRect(tab);
        }
    }

private:
    bool m_roseMode = false;
};

class MotionBackdrop final : public QWidget {
public:
    explicit MotionBackdrop(QWidget *parent = nullptr) : QWidget(parent)
    {
        m_motionTimer = new QTimer(this);
        connect(m_motionTimer, &QTimer::timeout, this, [this] {
            m_motionOffset += 0.0095;
            if (m_motionOffset >= 1.0) m_motionOffset -= 1.0;
            update();
        });
        m_motionTimer->setTimerType(Qt::CoarseTimer);
        m_motionTimer->start(50);
    }

    void setPalette(const Palette &palette)
    {
        m_palette = palette;
        update();
    }

    void setAnimating(bool enabled)
    {
        if (enabled) {
            if (!m_motionTimer->isActive()) m_motionTimer->start(50);
        } else {
            m_motionTimer->stop();
        }
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QWidget::paintEvent(event);
        if (m_palette.name != QStringLiteral("极地玫瑰")) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        PreviewCanvas::paintRoseMotion(painter, rect(), m_palette, m_motionOffset);
    }

private:
    Palette m_palette = palettes.first();
    QTimer *m_motionTimer = nullptr;
    qreal m_motionOffset = 0.0;
};

class ShowcaseWindow final : public QMainWindow {
public:
    ShowcaseWindow()
    {
        resize(1440, 900);
        setMinimumSize(1180, 760);
        setWindowTitle(QStringLiteral("DesktopCanvas · 排版与颜色预览"));
        auto *central = new MotionBackdrop(this);
        m_backdrop = central;
        auto *root = new QVBoxLayout(central);
        root->setContentsMargins(28, 24, 28, 22);
        root->setSpacing(16);

        auto *headerSurface = new ComicFrame; m_comicFrames.append(headerSurface);
        headerSurface->setObjectName(QStringLiteral("headerSurface"));
        auto *header = new QHBoxLayout(headerSurface);
        header->setContentsMargins(18, 14, 18, 14);
        auto *brandBox = new QVBoxLayout;
        auto *kicker = new QLabel(QStringLiteral("DESKTOP WALLPAPER WORKSPACE")); kicker->setObjectName(QStringLiteral("kicker"));
        auto *brand = new QLabel(QStringLiteral("桌面画布")); brand->setObjectName(QStringLiteral("brand"));
        auto *subtitle = new QLabel(QStringLiteral("管理、预览并应用你的桌面场景")); subtitle->setObjectName(QStringLiteral("muted"));
        brandBox->addWidget(kicker); brandBox->addWidget(brand); brandBox->addWidget(subtitle); header->addLayout(brandBox); header->addStretch();
        auto *presetLabel = new QLabel(QStringLiteral("颜色预设")); presetLabel->setObjectName(QStringLiteral("hint")); header->addWidget(presetLabel);
        m_paletteCombo = new QComboBox;
        for (const auto &palette : palettes) m_paletteCombo->addItem(palette.name);
        m_paletteCombo->setMinimumWidth(150); header->addWidget(m_paletteCombo);
        m_paletteValues = new QLabel;
        m_paletteValues->setObjectName(QStringLiteral("paletteValues"));
        header->addWidget(m_paletteValues);
        auto *badge = new QLabel(QStringLiteral("●  预览模式")); badge->setObjectName(QStringLiteral("badge")); header->addWidget(badge); root->addWidget(headerSurface);

        auto *toolbar = new ComicFrame; m_comicFrames.append(toolbar); toolbar->setObjectName(QStringLiteral("toolbarSurface"));
        auto *toolbarLayout = new QHBoxLayout(toolbar); toolbarLayout->setContentsMargins(14, 20, 14, 8);
        toolbarLayout->addWidget(new QLabel(QStringLiteral("操作")));
        auto *importButton = new ComicButton(QStringLiteral("导入壁纸")); importButton->setObjectName(QStringLiteral("primary")); toolbarLayout->addWidget(importButton);
        toolbarLayout->addWidget(new ComicButton(QStringLiteral("壁纸来源")));
        auto *removeButton = new ComicButton(QStringLiteral("删除")); removeButton->setObjectName(QStringLiteral("danger")); toolbarLayout->addWidget(removeButton);
        toolbarLayout->addStretch(); toolbarLayout->addWidget(new ComicButton(QStringLiteral("停止壁纸")));
        auto *applyButton = new ComicButton(QStringLiteral("设为壁纸")); applyButton->setObjectName(QStringLiteral("primary")); toolbarLayout->addWidget(applyButton); root->addWidget(toolbar);

        auto *workspaceSplitter = new QSplitter(Qt::Horizontal); workspaceSplitter->setChildrenCollapsible(true); workspaceSplitter->setHandleWidth(8); workspaceSplitter->setObjectName(QStringLiteral("workspaceSplitter"));
        auto *library = new ComicFrame; m_comicFrames.append(library); library->setObjectName(QStringLiteral("librarySurface")); library->setMinimumWidth(0);
        auto *libraryLayout = new QVBoxLayout(library); libraryLayout->setContentsMargins(16, 22, 16, 12); libraryLayout->setSpacing(12);
        auto *libraryHeader = new QHBoxLayout; auto *libraryTitle = new QLabel(QStringLiteral("壁纸库")); libraryTitle->setObjectName(QStringLiteral("section")); libraryHeader->addWidget(libraryTitle); libraryHeader->addStretch(); libraryHeader->addWidget(new QLabel(QStringLiteral("12 个项目")));
        auto *libraryToggle = new QToolButton; libraryToggle->setText(QStringLiteral("‹")); libraryToggle->setToolTip(QStringLiteral("收起壁纸库")); libraryToggle->setFixedSize(28, 28); libraryHeader->addWidget(libraryToggle); libraryLayout->addLayout(libraryHeader);
        auto *search = new QLineEdit; search->setPlaceholderText(QStringLiteral("搜索标题或类型")); libraryLayout->addWidget(search);
        auto *libraryHint = new QLabel(QStringLiteral("我的场景")); libraryHint->setObjectName(QStringLiteral("kicker")); libraryLayout->addWidget(libraryHint);
        auto *list = new QListWidget; list->addItems({QStringLiteral("Aurora Drift\n动态场景"), QStringLiteral("Midnight Lake\n视频壁纸"), QStringLiteral("Quiet Garden\n静态图片"), QStringLiteral("Neon Rain\n网页壁纸"), QStringLiteral("Paper Moon\n动态场景")}); list->setCurrentRow(0); libraryLayout->addWidget(list, 1); workspaceSplitter->addWidget(library);

        auto *workspaceWidget = new QWidget; auto *workspace = new QVBoxLayout(workspaceWidget); workspace->setContentsMargins(0, 0, 0, 0); workspace->setSpacing(12);
        auto *workspaceHeaderSurface = new ComicFrame; m_comicFrames.append(workspaceHeaderSurface); workspaceHeaderSurface->setObjectName(QStringLiteral("workspaceHeader"));
        auto *workspaceHeader = new QHBoxLayout(workspaceHeaderSurface); workspaceHeader->setContentsMargins(16, 10, 16, 10); auto *identity = new QVBoxLayout; auto *title = new QLabel(QStringLiteral("Aurora Drift")); title->setObjectName(QStringLiteral("title")); auto *hint = new QLabel(QStringLiteral("动态场景 · 16:9 · 最近使用")); hint->setObjectName(QStringLiteral("muted")); identity->addWidget(title); identity->addWidget(hint); workspaceHeader->addLayout(identity); workspaceHeader->addStretch(); workspaceHeader->addWidget(new QLabel(QStringLiteral("预览画面"))); workspace->addWidget(workspaceHeaderSurface);
        workspaceHeader->setContentsMargins(16, 20, 16, 10);
        m_preview = new PreviewCanvas; workspace->addWidget(m_preview, 1);
        auto *controlGrid = new QGridLayout; controlGrid->setSpacing(10); controlGrid->addWidget(controlPanel(QStringLiteral("渲染策略"), {QStringLiteral("画质  2K"), QStringLiteral("帧率  60")}), 0, 0); controlGrid->addWidget(controlPanel(QStringLiteral("画面节奏"), {QStringLiteral("视频速度  1.00x"), QStringLiteral("重置位置")}), 0, 1); controlGrid->addWidget(controlPanel(QStringLiteral("网页音频"), {QStringLiteral("音量"), QStringLiteral("静音")}), 1, 0, 1, 2); workspace->addLayout(controlGrid); workspaceSplitter->addWidget(workspaceWidget);

        auto *inspector = new ComicFrame; m_comicFrames.append(inspector); inspector->setObjectName(QStringLiteral("inspectorSurface")); inspector->setMinimumWidth(210); inspector->setMaximumWidth(248);
        auto *inspectorLayout = new QVBoxLayout(inspector); inspectorLayout->setContentsMargins(18, 22, 18, 16); inspectorLayout->setSpacing(14);
        auto *inspectorTitle = new QLabel(QStringLiteral("检查器")); inspectorTitle->setObjectName(QStringLiteral("section")); inspectorLayout->addWidget(inspectorTitle);
        auto *inspectorHint = new QLabel(QStringLiteral("当前场景的外观与应用状态")); inspectorHint->setObjectName(QStringLiteral("hint")); inspectorLayout->addWidget(inspectorHint);
        auto *themeLabel = new QLabel(QStringLiteral("界面主题")); themeLabel->setObjectName(QStringLiteral("kicker")); inspectorLayout->addWidget(themeLabel);
        auto *themeName = new QLabel(QStringLiteral("随颜色预设同步")); themeName->setObjectName(QStringLiteral("title")); themeName->setStyleSheet(QStringLiteral("font-size:16px;")); inspectorLayout->addWidget(themeName);
        auto *divider = new QFrame; divider->setFrameShape(QFrame::HLine); inspectorLayout->addWidget(divider);
        auto *statusTitle = new QLabel(QStringLiteral("场景状态")); statusTitle->setObjectName(QStringLiteral("kicker")); inspectorLayout->addWidget(statusTitle);
        auto *status = new QLabel(QStringLiteral("●  已载入\n\n    可预览并应用到桌面")); status->setObjectName(QStringLiteral("muted")); inspectorLayout->addWidget(status); inspectorLayout->addStretch();
        auto *inspectorAction = new ComicButton(QStringLiteral("应用到桌面")); inspectorAction->setObjectName(QStringLiteral("primary")); inspectorLayout->addWidget(inspectorAction); workspaceSplitter->addWidget(inspector);
        workspaceSplitter->setStretchFactor(0, 0); workspaceSplitter->setStretchFactor(1, 1); workspaceSplitter->setStretchFactor(2, 0); workspaceSplitter->setSizes({258, 960, 220}); root->addWidget(workspaceSplitter, 1); setCentralWidget(central);

        connect(m_paletteCombo, &QComboBox::currentIndexChanged, this, [this](int index) { if (index >= 0 && index < palettes.size()) applyPalette(palettes.at(index)); });
        connect(libraryToggle, &QToolButton::clicked, this, [workspaceSplitter, libraryToggle] { if (workspaceSplitter->sizes().value(0) > 8) { workspaceSplitter->setSizes({0, 960, 220}); libraryToggle->setText(QStringLiteral("›")); libraryToggle->setToolTip(QStringLiteral("展开壁纸库")); } else { workspaceSplitter->setSizes({258, 960, 220}); libraryToggle->setText(QStringLiteral("‹")); libraryToggle->setToolTip(QStringLiteral("收起壁纸库")); } });
        applyPalette(palettes.first());
    }

protected:
    void moveEvent(QMoveEvent *event) override
    {
        QMainWindow::moveEvent(event);
        m_backdrop->setAnimating(false);
        const int moveSerial = ++m_moveSerial;
        QTimer::singleShot(180, this, [this, moveSerial] {
            if (moveSerial == m_moveSerial) m_backdrop->setAnimating(true);
        });
    }

private:
    QFrame *controlPanel(const QString &title, const QStringList &items)
    {
        auto *panel = new ComicFrame; m_comicFrames.append(panel); panel->setObjectName(QStringLiteral("controlSurface")); auto *layout = new QHBoxLayout(panel); layout->setContentsMargins(14, 20, 14, 8); auto *label = new QLabel(title); label->setObjectName(QStringLiteral("kicker")); layout->addWidget(label); for (const auto &item : items) layout->addWidget(new ComicButton(item)); layout->addStretch(); return panel;
    }
    void applyPalette(const Palette &palette)
    {
        const Palette restored = restoredPalette(palette);
        setStyleSheet(styleFor(restored));
        for (ComicFrame *frame : m_comicFrames)
            frame->setComicPalette(restored);
        for (ComicButton *button : findChildren<ComicButton *>())
            button->setRoseMode(restored.name == QStringLiteral("极地玫瑰"));
        m_backdrop->setPalette(restored);
        m_preview->setPalette(restored);
        m_paletteValues->setText(QStringLiteral("%1 · %2 · %3")
            .arg(palette.colorA, palette.colorB, palette.colorC));
    }
    QComboBox *m_paletteCombo = nullptr;
    QLabel *m_paletteValues = nullptr;
    MotionBackdrop *m_backdrop = nullptr;
    PreviewCanvas *m_preview = nullptr;
    QVector<ComicFrame *> m_comicFrames;
    int m_moveSerial = 0;
};

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("DesktopCanvas Layout Showcase"));
    ShowcaseWindow window;
    window.show();
    return app.exec();
}
