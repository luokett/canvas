#include "AppIcon.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

// 设计规格（相对画布边长的比例）：深色圆角底 + 极地玫瑰色山峦与圆点，
// 四角是漫画风格的取景框，与 RoseUi 的玫瑰配色保持一致。
namespace {

const QColor kTile(QStringLiteral("#10191B"));
const QColor kInk(QStringLiteral("#F5DCE2"));
const QColor kRose(QStringLiteral("#C36F8B"));
const QColor kRoseLight(QStringLiteral("#E3A0B3"));

} // namespace

namespace AppIcon {

QList<int> sizes()
{
    return {16, 20, 24, 32, 48, 64, 128, 256};
}

void paint(QPainter &painter, qreal size)
{
    const qreal s = size;
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);

    painter.setBrush(kTile);
    painter.drawRoundedRect(QRectF(s * 0.06, s * 0.06, s * 0.88, s * 0.88),
                            s * 0.20, s * 0.20);

    painter.setBrush(kInk);
    painter.drawEllipse(QPointF(s * 0.65, s * 0.38), s * 0.066, s * 0.066);

    QPainterPath mountain;
    mountain.moveTo(s * 0.23, s * 0.73);
    mountain.lineTo(s * 0.41, s * 0.51);
    mountain.lineTo(s * 0.52, s * 0.63);
    mountain.lineTo(s * 0.61, s * 0.52);
    mountain.lineTo(s * 0.78, s * 0.73);
    mountain.closeSubpath();
    painter.setBrush(kRose);
    painter.drawPath(mountain);

    QPainterPath foreground;
    foreground.moveTo(s * 0.23, s * 0.73);
    foreground.lineTo(s * 0.41, s * 0.59);
    foreground.lineTo(s * 0.52, s * 0.69);
    foreground.lineTo(s * 0.61, s * 0.61);
    foreground.lineTo(s * 0.78, s * 0.73);
    foreground.closeSubpath();
    painter.setBrush(kRoseLight);
    painter.drawPath(foreground);

    QPainterPath frame;
    frame.moveTo(s * 0.27, s * 0.38);
    frame.lineTo(s * 0.27, s * 0.27);
    frame.lineTo(s * 0.38, s * 0.27);
    frame.moveTo(s * 0.62, s * 0.27);
    frame.lineTo(s * 0.73, s * 0.27);
    frame.lineTo(s * 0.73, s * 0.38);
    frame.moveTo(s * 0.73, s * 0.62);
    frame.lineTo(s * 0.73, s * 0.73);
    frame.lineTo(s * 0.62, s * 0.73);
    frame.moveTo(s * 0.38, s * 0.73);
    frame.lineTo(s * 0.27, s * 0.73);
    frame.lineTo(s * 0.27, s * 0.62);
    QPen framePen(kInk);
    framePen.setWidthF(s * 0.052);
    framePen.setCapStyle(Qt::RoundCap);
    framePen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(framePen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(frame);
}

QIcon icon()
{
    QIcon result;
    for (const int size : sizes()) {
        for (const int scale : {1, 2, 3}) {
            QPixmap pixmap(size * scale, size * scale);
            pixmap.fill(Qt::transparent);
            QPainter painter(&pixmap);
            paint(painter, size * scale);
            painter.end();
            pixmap.setDevicePixelRatio(scale);
            result.addPixmap(pixmap);
        }
    }
    return result;
}

} // namespace AppIcon
