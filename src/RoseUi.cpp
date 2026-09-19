#include "RoseUi.h"

#include <QApplication>
#include <QDialog>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <QPolygonF>
#include <QPushButton>
#include <QResizeEvent>
#include <QTimer>
#include <QTransform>
#include <QVBoxLayout>

#include <cmath>

namespace {

const QColor kInk(QStringLiteral("#111e30"));
const QColor kRose(QStringLiteral("#c36f8b"));
const QColor kLight(QStringLiteral("#f5dce2"));
const QColor kMuted(QStringLiteral("#9aa4b0"));

QFont comicFont(int pointSize)
{
    const QString family = QFontDatabase::families().contains(QStringLiteral("Comic Sans MS"))
        ? QStringLiteral("Comic Sans MS") : QStringLiteral("Impact");
    return QFont(family, pointSize, QFont::Black);
}

void paintWarningTape(QPainter &painter, const QRectF &area,
                      const QString &text, qreal angle)
{
    if (area.width() < 18 || area.height() < 5) return;
    painter.save();
    painter.translate(area.center());
    painter.rotate(angle);
    const QRectF tape(-area.width() / 2.0, -area.height() / 2.0,
                      area.width(), area.height());
    painter.setClipRect(tape);
    painter.setBrush(kRose);
    painter.setPen(QPen(kInk, 1.2));
    painter.drawRect(tape);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(245, 220, 226, 190));
    for (qreal x = tape.left() - tape.height(); x < tape.right(); x += qMax<qreal>(12.0, tape.height() * 2.2)) {
        QPolygonF stripe;
        stripe << QPointF(x, tape.top())
               << QPointF(x + tape.height() * 0.72, tape.top())
               << QPointF(x + tape.height() * 0.12, tape.bottom())
               << QPointF(x - tape.height() * 0.60, tape.bottom());
        painter.drawPolygon(stripe);
    }
    if (!text.isEmpty()) {
        painter.setPen(kInk);
        painter.setFont(comicFont(qMax(6, static_cast<int>(area.height() * 0.56))));
        painter.drawText(tape.adjusted(3, 0, -3, 0), Qt::AlignCenter, text);
    }
    painter.restore();
}

void paintTitlePlate(QPainter &painter, const QRectF &area, const QString &text,
                     qreal angle = -2.0)
{
    if (area.width() < 58 || area.height() < 12) return;
    painter.save();
    painter.translate(area.center());
    painter.rotate(angle);
    const QRectF plate(-area.width() / 2.0, -area.height() / 2.0,
                       area.width(), area.height());
    QColor dark = kInk;
    dark.setAlpha(238);
    painter.setBrush(dark);
    painter.setPen(QPen(dark, 4.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    painter.drawRect(plate);
    painter.setBrush(kRose);
    painter.setPen(QPen(kRose, 1.8, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    painter.drawRect(plate.adjusted(2, 2, -2, -2));
    painter.save();
    painter.setClipRect(plate.adjusted(3, 3, -3, -3));
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(kLight.red(), kLight.green(), kLight.blue(), 225));
    const qreal stripeWidth = qMax<qreal>(4.0, plate.height() * 0.76);
    for (qreal x = plate.left() - plate.height(); x < plate.right();
         x += stripeWidth * 1.65) {
        QPolygonF stripe;
        stripe << QPointF(x, plate.top())
               << QPointF(x + stripeWidth, plate.top())
               << QPointF(x - stripeWidth * 0.15, plate.bottom())
               << QPointF(x - stripeWidth * 1.15, plate.bottom());
        painter.drawPolygon(stripe);
    }
    painter.restore();
    painter.setPen(dark);
    painter.setFont(comicFont(qBound(7, static_cast<int>(area.height() * 0.58), 13)));
    painter.drawText(plate.adjusted(5, 0, -5, 0), Qt::AlignCenter, text);
    painter.setPen(QPen(kRose, 1.6, Qt::SolidLine, Qt::SquareCap));
    const qreal marker = qBound(7.0, area.height() * 0.42, 10.0);
    painter.drawLine(QPointF(plate.left() - marker, plate.top() + 3),
                     QPointF(plate.left() - 2, plate.top() + 3));
    painter.drawLine(QPointF(plate.right() + 2, plate.bottom() - 3),
                     QPointF(plate.right() + marker, plate.bottom() - 3));
    painter.restore();
}

// Comic style gear used by the header settings entry: thick ink outline, rose
// fill and a light highlight arc so it matches the rest of the rose palette.
void paintSettingsGlyph(QPainter &painter, const QRectF &box)
{
    const QPointF center = box.center();
    const qreal radius = qMin(box.width(), box.height()) / 2.0;
    const qreal bodyRadius = radius * 0.56;
    const qreal toothLength = radius * 0.40;
    const qreal toothWidth = radius * 0.44;

    QPainterPath gear;
    gear.addEllipse(center, bodyRadius, bodyRadius);
    for (int index = 0; index < 8; ++index) {
        QPainterPath tooth;
        tooth.addRoundedRect(QRectF(-toothWidth / 2.0,
                                    -bodyRadius - toothLength * 0.60,
                                    toothWidth, toothLength + bodyRadius * 0.55),
                             toothWidth * 0.34, toothWidth * 0.34);
        QTransform transform;
        transform.translate(center.x(), center.y());
        transform.rotate(index * 45.0);
        gear = gear.united(transform.map(tooth));
    }
    QPainterPath hub;
    hub.addEllipse(center, bodyRadius * 0.44, bodyRadius * 0.44);
    gear = gear.subtracted(hub);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(kRose);
    painter.setPen(QPen(kInk, qMax<qreal>(1.5, radius * 0.20),
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(gear);
    painter.setPen(QPen(kInk, qMax<qreal>(1.2, radius * 0.16),
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(center, bodyRadius * 0.44, bodyRadius * 0.44);
    const qreal shine = bodyRadius * 0.86;
    painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 205),
                        qMax<qreal>(1.0, radius * 0.08),
                        Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(QRectF(center.x() - shine, center.y() - shine, shine * 2.0, shine * 2.0),
                    35 * 16, 110 * 16);
    painter.restore();
}

void paintPanelDetail(QPainter &painter, const QRect &bounds, bool drawBottomTape)
{
    const QRectF outer = QRectF(bounds).adjusted(8, 8, -8, -8);
    const QRectF inner = outer.adjusted(5, 5, -5, -5);
    painter.save();
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(kInk.red(), kInk.green(), kInk.blue(), 210), 3.0,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawRoundedRect(outer, 12, 12);
    painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 145), 1.2,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawRoundedRect(inner, 9, 9);

    painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 205), 2.0,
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

    const qreal stripeStart = outer.left() + qBound(54.0, bounds.width() * 0.18, 112.0);
    for (int index = 0; index < 4; ++index) {
        const qreal x = stripeStart + index * 15.0;
        painter.drawLine(QPointF(x, outer.top() - 2), QPointF(x + 7, outer.top() + 5));
        painter.drawLine(QPointF(outer.right() - x + outer.left(), outer.bottom() + 2),
                         QPointF(outer.right() - x + outer.left() - 7, outer.bottom() - 5));
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(kRose.red(), kRose.green(), kRose.blue(), 150));
    const qreal dotSize = qBound(1.0, bounds.width() * 0.004, 2.0);
    for (int index = 0; index < 4; ++index)
        painter.drawEllipse(QPointF(outer.right() - 24 - index * 8, outer.top() + 16),
                            dotSize, dotSize);

    if (drawBottomTape && bounds.width() >= 150 && bounds.height() >= 54) {
        const qreal bandWidth = qBound(34.0, bounds.width() * 0.16, 78.0);
        paintWarningTape(painter, QRectF(outer.right() - bandWidth - 16,
                                         outer.bottom() - 11, bandWidth, 6), {}, 0.0);
    }
    painter.restore();
}

QString panelTitle(const QObject *object)
{
    const QString explicitTitle = object->property("roseTitle").toString();
    if (!explicitTitle.isEmpty()) return explicitTitle;
    const QString name = object->objectName();
    if (name == QStringLiteral("toolbarPanel")) return QStringLiteral("ACTION 01");
    if (name == QStringLiteral("libraryPanel")) return QStringLiteral("RESTRICTED");
    if (name == QStringLiteral("workspaceHeader")) return QStringLiteral("LIVE SCENE");
    if (name == QStringLiteral("inspectorPanel")) return QStringLiteral("CONTROL");
    if (name == QStringLiteral("loadingPanel")) return QStringLiteral("LOADING");
    return {};
}

void paintRoseTile(QPainter &painter, const QRectF &tile, int tileIndex)
{
    painter.save();
    painter.translate(tile.topLeft());
    painter.rotate(-14);
    const QString word = tileIndex == 0 ? QStringLiteral("POW!")
                       : tileIndex == 1 ? QStringLiteral("BAM!")
                       : tileIndex == 2 ? QStringLiteral("ROSE")
                                        : QStringLiteral("WATCH!");
    const QRectF wordBox(22, 44, 282, 112);
    painter.setBrush(Qt::NoBrush);
    if (tileIndex == 0) {
        painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 82), 2.0));
        const QPointF origin(150, 96);
        for (int ray = 0; ray < 11; ++ray) {
            const qreal angle = -1.35 + ray * 0.27;
            painter.drawLine(origin, origin + QPointF(std::cos(angle) * 132,
                                                      std::sin(angle) * 132));
        }
        painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 64), 2.0));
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
        painter.setBrush(QColor(kRose.red(), kRose.green(), kRose.blue(), 42));
        painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 68), 2.0));
        painter.drawPath(burst);
        painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 78), 2.0));
        painter.drawLine(QPointF(28, 32), QPointF(82, 66));
        painter.drawLine(QPointF(266, 146), QPointF(326, 178));
    } else if (tileIndex == 2) {
        painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 76), 2.0));
        painter.drawEllipse(QRectF(94, 20, 156, 156));
        painter.drawEllipse(QRectF(116, 42, 112, 112));
        painter.drawLine(QPointF(172, 8), QPointF(172, 34));
        painter.drawLine(QPointF(172, 162), QPointF(172, 192));
        painter.drawLine(QPointF(66, 98), QPointF(94, 98));
        painter.drawLine(QPointF(250, 98), QPointF(278, 98));
    } else {
        paintWarningTape(painter, QRectF(18, 164, 300, 28),
                         QStringLiteral("CAUTION  /  NO ENTRY"), -3.0);
        painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 74), 2.0));
        painter.drawLine(QPointF(286, 24), QPointF(334, 54));
        painter.drawLine(QPointF(298, 44), QPointF(346, 74));
    }

    painter.setBrush(QColor(kRose.red(), kRose.green(), kRose.blue(), 28));
    for (int dotX = 34; dotX < 214; dotX += 13) {
        for (int dotY = 32; dotY < 134; dotY += 13)
            painter.drawEllipse(QPointF(dotX, dotY), 1.4, 1.4);
    }

    QPainterPath sticker;
    if (tileIndex == 0) {
        sticker.moveTo(14, 72); sticker.lineTo(34, 44); sticker.lineTo(70, 50);
        sticker.lineTo(100, 30); sticker.lineTo(138, 46); sticker.lineTo(182, 34);
        sticker.lineTo(218, 48); sticker.lineTo(270, 36); sticker.lineTo(306, 66);
        sticker.lineTo(292, 130); sticker.lineTo(242, 144); sticker.lineTo(204, 136);
        sticker.lineTo(150, 148); sticker.lineTo(112, 136); sticker.lineTo(44, 150);
        sticker.closeSubpath();
    } else if (tileIndex == 1) {
        sticker.addRoundedRect(QRectF(14, 34, 300, 112), 18, 18);
        sticker.moveTo(58, 142); sticker.lineTo(38, 168); sticker.lineTo(88, 148);
        sticker.closeSubpath();
    } else if (tileIndex == 2) {
        sticker.addEllipse(QRectF(22, 28, 300, 132));
    } else {
        sticker.moveTo(10, 52); sticker.lineTo(304, 28); sticker.lineTo(320, 136);
        sticker.lineTo(28, 158); sticker.closeSubpath();
    }
    painter.setBrush(kInk);
    painter.setPen(QPen(kInk, 12.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(sticker);
    painter.setBrush(QColor(kRose.red(), kRose.green(), kRose.blue(), 86));
    painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 118), 2.2,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawPath(sticker);

    painter.setFont(comicFont(tileIndex == 2 ? 68 : 72));
    painter.setPen(QPen(kInk, 9.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawText(wordBox, Qt::AlignCenter, word);
    painter.setPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 190));
    painter.drawText(wordBox, Qt::AlignCenter, word);
    painter.setPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 110));
    painter.setFont(comicFont(tileIndex == 2 ? 68 : 78));
    painter.drawText(wordBox.translated(3, -3), Qt::AlignCenter, word);
    painter.setPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 82));
    painter.setFont(comicFont(11));
    painter.drawText(QPointF(34, 178), tileIndex == 0
                         ? QStringLiteral("ACTION  /  IMPACT")
                         : tileIndex == 3 ? QStringLiteral("RESTRICTED  /  KEEP OUT")
                                          : QStringLiteral("MANGA  /  MOTION STUDY"));
    painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 130), 3.0,
                        Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(32, 188), QPointF(168, 178));
    painter.drawLine(QPointF(176, 178), QPointF(246, 184));
    painter.restore();
}

void paintBackdropFrame(QPainter &painter, const QRect &area)
{
    const QRect frame = area.adjusted(18, 18, -18, -18);
    painter.save();
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(kInk.red(), kInk.green(), kInk.blue(), 220), 18,
                        Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    painter.drawRect(frame);
    painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 145), 6,
                        Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
    painter.drawRect(frame);
    painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(), 110), 2));
    painter.drawRect(frame.adjusted(18, 18, -18, -18));
    painter.setPen(QPen(QColor(kRose.red(), kRose.green(), kRose.blue(), 120), 3));
    for (int index = 0; index < 26; ++index) {
        const qreal x = frame.left() + 52 + index * 22;
        painter.drawLine(QPointF(x, frame.top() - 2), QPointF(x + 8, frame.top() + 8));
        painter.drawLine(QPointF(x, frame.bottom() + 2), QPointF(x + 8, frame.bottom() - 8));
    }
    paintWarningTape(painter, QRectF(frame.left() + 114, frame.top() - 2, 188, 24),
                     QStringLiteral("NO ENTRY"), -4.0);
    paintWarningTape(painter, QRectF(frame.right() - 232, frame.bottom() + 4, 214, 24),
                     QStringLiteral("CAUTION"), -4.0);
    painter.restore();
}

void paintMotion(QPainter &painter, const QRect &area, qreal motionOffset)
{
    constexpr int tileWidth = 540;
    constexpr int tileHeight = 330;
    painter.save();
    painter.setClipRect(area);
    for (int row = -2; row <= 5; ++row) {
        for (int column = -2; column <= 4; ++column) {
            const qreal x = area.left() + column * tileWidth + motionOffset * tileWidth;
            const qreal y = area.top() + row * tileHeight - motionOffset * tileHeight;
            const int tileIndex = (row + column + 20) % 4;
            paintRoseTile(painter, QRectF(x, y, tileWidth, tileHeight), tileIndex);
        }
    }
    painter.restore();
}

} // namespace

namespace RoseUi {

QString styleSheet()
{
    return QStringLiteral(
        "QMainWindow{background:#111e30;} QWidget{color:#9aa4b0;font-family:'Segoe UI','Microsoft YaHei UI','Microsoft YaHei';font-size:13px;}"
        "QWidget#centralWorkspace{background:#111e30;} QLabel{background:transparent;}"
        "QFrame#headerPanel,QFrame#toolbarPanel,QFrame#libraryPanel,QFrame#inspectorPanel,QFrame#settingsPanel,QFrame#loadingPanel,QFrame#workspaceHeader{background:rgba(17,30,48,246);border:1px solid rgba(245,220,226,145);border-radius:16px;}"
        // 主体面板压暗但不再盖死：底色留出透明度，让 RoseUi::Backdrop 上的运动涂鸦透出来。
        "QFrame#headerPanel{background:rgba(17,30,48,172);border-radius:18px;} QFrame#toolbarPanel{background:rgba(17,30,48,172);} QFrame#settingsPanel{background:rgba(17,30,48,172);} QFrame#libraryPanel{background:rgba(17,30,48,186);} QFrame#inspectorPanel{background:rgba(17,30,48,172);} QFrame#loadingPanel{background:rgba(195,111,139,42);}"
        "QFrame#previewSurface{background:#0b1625;border:2px solid rgba(245,220,226,150);border-radius:18px;}"
        "QLabel#brandKicker,QLabel#sectionHint,QLabel#panelTitle{color:#f5dce2;font-size:11px;font-weight:700;}"
        "QLabel#brandTitle{color:#f5dce2;font-size:27px;font-weight:700;} QLabel#brandSubtitle,QLabel#mutedLabel,QLabel#detailLabel{color:#9aa4b0;}"
        "QLabel#sectionTitle{color:#f5dce2;font-size:16px;font-weight:700;} QLabel#wallpaperTitle{color:#f5dce2;font-size:22px;font-weight:700;}"
        "QLabel#controlLabel{color:#9aa4b0;font-size:12px;font-weight:600;} QLabel#statusText{color:#f5dce2;padding-left:4px;}"
        "QPushButton#settingsAction{padding:0;border-radius:13px;background:rgba(195,111,139,30);border:1px solid rgba(245,220,226,120);}"
        "QPushButton#settingsAction:hover{background:rgba(195,111,139,78);border-color:#f5dce2;} QPushButton#settingsAction:pressed{background:rgba(195,111,139,120);}"
        "QPushButton{min-height:30px;padding:0 8px;border:1px solid rgba(245,220,226,110);border-radius:8px;background:rgba(195,111,139,24);color:#f5dce2;font-weight:600;}"
        "QPushButton:hover{background:rgba(195,111,139,70);border-color:#f5dce2;} QPushButton:pressed{background:rgba(195,111,139,115);padding-top:2px;}"
        "QPushButton:disabled{color:#596572;background:rgba(17,30,48,190);border-color:rgba(154,164,176,45);}"
        "QPushButton[role='primary']{background:#c36f8b;color:#111e30;border-color:#c36f8b;font-weight:700;} QPushButton[role='primary']:hover{background:#e3a0b3;border-color:#f5dce2;}"
        "QPushButton[role='source']{background:rgba(195,111,139,36);color:#f5dce2;border-color:rgba(245,220,226,135);} QPushButton[role='source']:hover{background:rgba(195,111,139,82);}"
        "QPushButton[role='danger']{color:#f5dce2;border-color:rgba(227,160,179,150);} QPushButton[role='danger']:hover{background:rgba(195,111,139,92);border-color:#e3a0b3;}"
        "QPushButton[role='secondary']{min-height:30px;color:#f5dce2;border-color:rgba(245,220,226,110);background:rgba(195,111,139,26);}"
        "QWidget#actionRow QPushButton{font-size:12px;padding:0 12px;border-radius:9px;min-height:32px;}"
        "QWidget#actionRow QToolButton{min-width:32px;max-width:32px;min-height:32px;max-height:32px;border-radius:9px;font-size:15px;font-weight:700;background:rgba(195,111,139,26);border:1px solid rgba(245,220,226,110);}"
        "QWidget#actionRow QToolButton:hover{background:rgba(195,111,139,70);border-color:#f5dce2;}"
        "QWidget#controlRow QComboBox,QWidget#controlRow QDoubleSpinBox{min-height:32px;max-height:32px;padding:0 6px;border-radius:9px;}"
        "QWidget#controlRow QComboBox::drop-down{width:20px;}"
        "QLineEdit,QComboBox,QDoubleSpinBox{min-height:36px;border:1px solid rgba(245,220,226,105);border-radius:10px;padding:0 10px;background:rgba(195,111,139,22);color:#f5dce2;selection-background-color:#c36f8b;}"
        "QLineEdit:hover,QComboBox:hover,QDoubleSpinBox:hover{border-color:#e3a0b3;} QLineEdit:focus,QComboBox:focus,QDoubleSpinBox:focus{border:2px solid #e3a0b3;}"
        "QListWidget{border:0;background:transparent;outline:0;} QListWidget::item{min-height:80px;padding:0;color:#f5dce2;} QListWidget::item:hover,QListWidget::item:selected{background:transparent;}"
        "QComboBox QAbstractItemView{background:#111e30;color:#f5dce2;border:1px solid #c36f8b;selection-background-color:#c36f8b;} QComboBox::drop-down{width:28px;border:0;}"
        "QToolButton{min-width:30px;min-height:30px;border:0;border-radius:9px;color:#f5dce2;} QToolButton:hover{background:rgba(195,111,139,65);} QToolButton:checked{background:rgba(195,111,139,100);color:#f5dce2;}"
        "QSlider::groove:horizontal{height:5px;background:rgba(245,220,226,90);border-radius:2px;} QSlider::sub-page:horizontal{background:#c36f8b;border-radius:2px;} QSlider::handle:horizontal{width:15px;margin:-5px 0;border-radius:7px;background:#f5dce2;}"
        "QProgressBar{border:0;background:rgba(245,220,226,60);border-radius:3px;} QProgressBar::chunk{background:#c36f8b;border-radius:3px;}"
        "QSplitter::handle{background:transparent;} QSplitter::handle:hover{background:#c36f8b;}"
        "QScrollBar:vertical{width:8px;background:transparent;margin:2px 0;} QScrollBar::handle:vertical{min-height:30px;background:#c36f8b;border-radius:4px;} QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
        "QStatusBar{min-height:25px;background:#111e30;color:#9aa4b0;border-top:1px solid rgba(245,220,226,100);} QStatusBar::item{border:0;}"
        "QMenu{background:#111e30;color:#f5dce2;border:1px solid #c36f8b;padding:5px;} QMenu::item{padding:8px 28px 8px 12px;border-radius:5px;} QMenu::item:selected{background:#c36f8b;color:#111e30;}"
        "QCheckBox{color:#f5dce2;spacing:8px;} QCheckBox::indicator{width:16px;height:16px;border:1px solid #c36f8b;border-radius:3px;background:rgba(195,111,139,22);} QCheckBox::indicator:checked{background:#c36f8b;}"
        // 弹窗外壳：无边框 + 半透明，才能让 QSS 的圆角真正生效。
        "QDialog#roseDialog{background:rgba(15,26,42,250);border-radius:16px;}"
        "QDialog#roseDialog QLabel#roseMessageText{color:#dfe4ea;font-size:13px;}"
        "QDialog#roseDialog QLabel#roseMessageText[roseKind='warning']{color:#f0c3cd;}"
        "QDialog#roseDialog QLabel#updateTitle{color:#f5dce2;font-size:15px;font-weight:700;}"
    );
}

// 弹窗统一走这套外壳：深色圆角底 + 漫画边框 + 左上角标题牌，
// 与主界面同一套配色，避免原生浅色标题栏在深色主题里显得突兀。
QVBoxLayout *installDialogShell(QDialog *dialog, const QString &title)
{
    dialog->setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    dialog->setAttribute(Qt::WA_TranslucentBackground);
    dialog->setObjectName(QStringLiteral("roseDialog"));
    dialog->setWindowIcon(QApplication::windowIcon());

    auto *outer = new QVBoxLayout(dialog);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *plate = new Panel(dialog);
    plate->setProperty("roseTitle", title);
    outer->addWidget(plate);

    // 面板装饰边框内缩 13px、左上角标题牌高 18px，内容据此留白。
    auto *content = new QVBoxLayout(plate);
    content->setContentsMargins(26, 30, 26, 22);
    content->setSpacing(10);
    return content;
}

void showMessage(QWidget *parent, const QString &title, const QString &text, MessageKind kind)
{
    QDialog dialog(parent);
    QVBoxLayout *content = installDialogShell(&dialog, title);

    auto *message = new QLabel(text, &dialog);
    message->setObjectName(QStringLiteral("roseMessageText"));
    message->setWordWrap(true);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    message->setMinimumWidth(300);
    if (kind == MessageKind::Warning)
        message->setProperty("roseKind", "warning");
    content->addWidget(message);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    auto *confirm = new Button(QStringLiteral("知道了"), &dialog);
    confirm->setProperty("role", "primary");
    confirm->setMinimumWidth(96);
    buttons->addWidget(confirm);
    content->addLayout(buttons);

    QObject::connect(confirm, &QPushButton::clicked, &dialog, &QDialog::accept);
    confirm->setFocus();
    dialog.exec();
}

QIcon settingsIcon(int size)
{
    QIcon icon;
    const int clampedSize = qBound(12, size, 128);
    for (const int scale : {1, 2, 3}) {
        QPixmap pixmap(clampedSize * scale, clampedSize * scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.scale(scale, scale);
        paintSettingsGlyph(painter, QRectF(0, 0, clampedSize, clampedSize));
        painter.end();
        pixmap.setDevicePixelRatio(scale);
        icon.addPixmap(pixmap);
    }
    return icon;
}

Panel::Panel(QWidget *parent) : QFrame(parent) {}

void Panel::paintEvent(QPaintEvent *event)
{
    QFrame::paintEvent(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    paintPanelDetail(painter, rect(), objectName() != QStringLiteral("inspectorPanel"));
    if (objectName() == QStringLiteral("toolbarPanel")
        || objectName() == QStringLiteral("settingsPanel")) return;
    const QString title = panelTitle(this);
    if (title.isEmpty() || width() < 150 || height() < 54) return;
    if (objectName() == QStringLiteral("workspaceHeader")) {
        paintTitlePlate(painter, QRectF(width() - 122, 1, 104, 17), title, 2.0);
    } else if (objectName() == QStringLiteral("libraryPanel")) {
        const qreal plateWidth = qBound(92.0, width() * 0.36, 146.0);
        paintTitlePlate(painter, QRectF(18, 1, plateWidth, 18), title, -2.5);
    } else {
        const qreal plateWidth = qBound(86.0, width() * 0.22, 116.0);
        paintTitlePlate(painter, QRectF(18, 1, plateWidth, 17), title, -2.0);
    }
}

Button::Button(const QString &text, QWidget *parent) : QPushButton(text, parent) {}

void Button::paintEvent(QPaintEvent *event)
{
    QPushButton::paintEvent(event);
}

GraffitiTitle::GraffitiTitle(const QString &text, QWidget *parent)
    : QWidget(parent), m_text(text)
{
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // No WA_TranslucentBackground: unsupported for child widgets, and a plain
    // child widget already leaves the pixels behind its plate untouched.
}

QSize GraffitiTitle::sizeHint() const
{
    const QFontMetrics metrics(comicFont(11));
    return QSize(qMax(58, metrics.horizontalAdvance(m_text) + 12), 20);
}

void GraffitiTitle::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    paintTitlePlate(painter, QRectF(2, 2, width() - 4, height() - 4), m_text, -1.8);
}

Backdrop::Backdrop(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, [this] {
        m_motionOffset += 0.0095;
        if (m_motionOffset >= 1.0) m_motionOffset -= 1.0;
        update();
    });
    m_timer->setTimerType(Qt::CoarseTimer);
    m_timer->start(50);
}

void Backdrop::setAnimating(bool enabled)
{
    if (enabled) {
        if (!m_timer->isActive()) m_timer->start(50);
    } else {
        m_timer->stop();
    }
}

void Backdrop::rebuildCache()
{
    constexpr int tileWidth = 540;
    constexpr int tileHeight = 330;
    m_cache = QImage(width() + tileWidth * 2, height() + tileHeight * 3,
                     QImage::Format_ARGB32_Premultiplied);
    m_cache.fill(Qt::transparent);
    QPainter cachePainter(&m_cache);
    cachePainter.setRenderHint(QPainter::Antialiasing);
    paintMotion(cachePainter, QRect(-tileWidth, -tileHeight, m_cache.width(), m_cache.height()), 0.0);
    m_cachedSize = size();
}

void Backdrop::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    if (m_cachedSize != size() || m_cache.isNull()) rebuildCache();
    QPainter painter(this);
    painter.fillRect(rect(), kInk);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    constexpr int tileWidth = 540;
    constexpr int tileHeight = 330;
    const QPointF origin(-tileWidth + m_motionOffset * tileWidth,
                         -tileHeight - m_motionOffset * tileHeight);
    painter.drawImage(origin, m_cache);
    paintBackdropFrame(painter, rect());
}

void Backdrop::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    m_cachedSize = {};
}

} // namespace RoseUi
