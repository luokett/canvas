#include "RoseUi.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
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

// 下拉框画成面板上的凹槽：上暗下亮的反向渐变 + 内侧顶阴影 + 右侧玫瑰色箭头方块。

const QColor kEdgeInk(QStringLiteral("#0b1522"));

// 加载一次就记住：QFontDatabase 在进程内是全局的，重复 addApplicationFont 会
// 一次次注册同一份字体。
QString cachedBrandFontFamily()
{
    static const QString family = [] {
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
        return QString();
    }();
    return family;
}

// 像素风的向下箭头：一格一格画、关掉抗锯齿，边是硬的（用户喜欢这种像素味）。
// 斜线拆成阶梯，不做平滑 —— 平滑的圆头折线跟按钮那套硬边语言不是一家人。
void paintPixelArrow(QPainter &painter, const QPointF &center, const QColor &colour)
{
    static const char *const kRows[] = {
        "XX.....XX",
        ".XX...XX.",
        "..XX.XX..",
        "...XXX...",
        "....X....",
    };
    constexpr int kRowCount = 5;
    constexpr int kColumnCount = 9;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colour);
    const qreal x0 = qRound(center.x() - kColumnCount / 2.0);
    const qreal y0 = qRound(center.y() - kRowCount / 2.0);
    for (int row = 0; row < kRowCount; ++row) {
        for (int column = 0; column < kColumnCount; ++column) {
            if (kRows[row][column] != 'X') continue;
            painter.drawRect(QRectF(x0 + column, y0 + row, 1.0, 1.0));
        }
    }
    painter.restore();
}

QRectF paintWell(QPainter &painter, const QRectF &box, qreal radius, bool hovered, bool focused)
{
    const qreal inset = 1.6;
    const QRectF plate = box.adjusted(inset, inset, -inset, -inset);
    if (plate.width() < 10.0 || plate.height() < 8.0) return QRectF();

    QLinearGradient well(QPointF(plate.left(), plate.top()), QPointF(plate.left(), plate.bottom()));
    well.setColorAt(0.0, QColor(0x06, 0x0c, 0x16));
    well.setColorAt(0.55, QColor(0x0d, 0x19, 0x29));
    well.setColorAt(1.0, QColor(0x17, 0x2a, 0x43));

    const QRectF field = plate.adjusted(1.1, 1.1, -1.1, -1.1);
    painter.setPen(Qt::NoPen);
    painter.setBrush(well);
    painter.setPen(QPen(focused ? QColor(0xe3, 0xa0, 0xb3) : (hovered ? kRose : kEdgeInk),
                        2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawRoundedRect(field, radius - 1.0, radius - 1.0);

    painter.setPen(QPen(QColor(0, 0, 0, hovered ? 150 : 120), 2.0, Qt::SolidLine, Qt::FlatCap));
    const qreal y = field.top() + 3.4;
    painter.drawLine(QPointF(field.left() + radius * 0.85, y), QPointF(field.right() - radius * 0.85, y));
    return field;
}

// 右侧那块箭头方块 —— 自己也当一个小按钮画：右下一条厚暗边 + 上/左亮轮廓，
// 就是主工具栏按钮那一套的缩小版（用户特地要这个质感，可以多铺开）。
// 返回里面的“面”，调用方照它摆箭头。
QRectF paintBlockButton(QPainter &painter, const QRectF &block, const QColor &top, const QColor &bottom)
{
    const qreal dx = 2.6;
    const qreal dy = 3.2;
    const QRectF face = block.adjusted(0.6, 0.6, -(dx + 0.6), -(dy + 0.6));
    if (face.width() < 6.0 || face.height() < 6.0) return QRectF();

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(6, 13, 22, 240));
    painter.drawRoundedRect(face.translated(dx, dy), 6.5, 6.5);

    QLinearGradient shade(QPointF(face.left(), face.top()), QPointF(face.left(), face.bottom()));
    shade.setColorAt(0.0, top);
    shade.setColorAt(1.0, bottom);
    painter.setBrush(shade);
    painter.setPen(QPen(QColor(246, 226, 232, 250), 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawRoundedRect(face.adjusted(0.85, 0.85, -0.85, -0.85), 5.5, 5.5);
    return face;
}

QFont comicFont(int pointSize)
{
    const QString family = QFontDatabase::families().contains(QStringLiteral("Comic Sans MS"))
        ? QStringLiteral("Comic Sans MS") : QStringLiteral("Impact");
    return QFont(family, pointSize, QFont::Black);
}

// 一条"赛博故障带"：横贯长条专用的画法，语汇直接取自主界面本身。
//
// 为什么不是胶带：主界面的视觉语言是**墨蓝底 + 玫瑰描边 + 灯管细线 + 边框上那排
// 8px 斜切口**（见 paintBackdropFrame 里那 26 道斜线）+ 低 alpha 的堆叠。一条 24px
// 高的实心粉块压上去，不管叠多少层立体都像"贴了张纸"——用户连着说了好几轮
// "太难看""质感还差一点""风格太古了"，最后一句点破：「和app风格一致，赛博故障带
// 风格半透明」。问题从来不是立体感不够，是**语汇不对**。
//
// 所以这里拆掉实心底，改成一串"灯管 + 故障格"：
//   ① 极透的墨底 —— 背景要真的透得出来，只用来压住对比、保证字读得清；
//   ② 上下两道玫瑰灯管（细实线 + 内侧柔光）—— 条子靠这两条线"立起来"，不靠实心块；
//   ③ 斜切故障格 —— 跟边框那排斜切口同一形状，但只有少数几格是亮的，相位推着它
//      横向走，做出"信号在传输但有点坏"的动感；
//   ④ 扫描线小点 —— 主界面 tile 上那排点阵的同款，给平的地方一点织物感。
void paintGlitchBand(QPainter &painter, const QRectF &tape, qreal height, qreal phase)
{
    painter.setPen(Qt::NoPen);

    // ① 极透的墨底。中间比两头更透（两头要压住灯的起点/终点，中间让画面透上来）。
    QLinearGradient base(QPointF(tape.left(), tape.top()), QPointF(tape.left(), tape.bottom()));
    base.setColorAt(0.0, QColor(kInk.red(), kInk.green(), kInk.blue(), 150));
    base.setColorAt(0.5, QColor(kInk.red(), kInk.green(), kInk.blue(), 96));
    base.setColorAt(1.0, QColor(kInk.red(), kInk.green(), kInk.blue(), 150));
    painter.setBrush(base);
    painter.drawRect(tape);

    // ③ 斜切故障格：和边框装饰同一形状（8px 宽的平行四边形）。只有少数几格是亮的，
    //    而且是"整块亮/整块暗"，不是渐变 —— 故障信号就是这样一段一段断掉的。
    //    亮暗用格子下标的哈希决定，避免整条同步明灭（同步闪读起来像进度条）。
    //
    //    格子只占条高的中间 ~64%，上下给灯管让出位置。早先铺满整个条高的时候，
    //    一整条读起来像"粉白相间的色块"而不是"信号在闪"（放大 4 倍看的）。
    const qreal cell = 8.0;
    const qreal gap = 22.0;
    const qreal glide = phase * gap;
    const qreal cellTop = tape.top() + height * 0.18;
    const qreal cellBottom = tape.bottom() - height * 0.18;
    painter.setRenderHint(QPainter::Antialiasing, false);
    for (qreal x = tape.left() - gap; x < tape.right() + gap; x += gap) {
        const qreal sx = x + glide;
        const int index = static_cast<int>(std::floor((x - tape.left()) / gap));
        const int hash = static_cast<int>((static_cast<unsigned>(index) * 2654435761u) >> 28);
        if (hash > 5) continue;   // 约 1/3 的格子亮
        QPolygonF tick;
        tick << QPointF(sx, cellTop)
             << QPointF(sx + cell, cellTop)
             << QPointF(sx + cell - cell * 0.45, cellBottom)
             << QPointF(sx - cell * 0.45, cellBottom);
        // alpha 压低：故障格是"微微亮"，不是实心块。60+hash*12 在 24px 的条上太实。
        painter.setBrush(QColor(kRose.red(), kRose.green(), kRose.blue(), 44 + hash * 9));
        painter.drawPolygon(tick);
    }
    painter.setRenderHint(QPainter::Antialiasing, true);

    // ④ 扫描线小点：主界面 tile 上那排点阵的同款。
    painter.setBrush(QColor(kLight.red(), kLight.green(), kLight.blue(), 46));
    for (qreal x = tape.left() + 6.0; x < tape.right(); x += 7.0) {
        painter.drawEllipse(QPointF(x, tape.center().y()), 0.7, 0.7);
    }

    // ② 上下两道玫瑰灯管 —— "立体感"的真正来源。不是明暗渐变（那是实心块的画法），
    //    而是两条发光的边：一条细实线 + 一道很窄的内侧柔光。灯管在暗背景上会"晕开"，
    //    条子就有了厚度，同时中间还是透的。
    const qreal tube = qMax<qreal>(1.3, height * 0.062);
    for (int edge = 0; edge < 2; ++edge) {
        const bool top = (edge == 0);
        const qreal y = top ? tape.top() + tube * 0.5 : tape.bottom() - tube * 0.5;

        QLinearGradient halo(top ? QPointF(tape.left(), tape.top())
                                 : QPointF(tape.left(), tape.bottom()),
                             top ? QPointF(tape.left(), tape.top() + height * 0.42)
                                 : QPointF(tape.left(), tape.bottom() - height * 0.42));
        halo.setColorAt(0.0, QColor(kRose.red(), kRose.green(), kRose.blue(), top ? 120 : 92));
        halo.setColorAt(1.0, QColor(kRose.red(), kRose.green(), kRose.blue(), 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(halo);
        painter.drawRect(QRectF(tape.left(),
                                top ? tape.top() : tape.bottom() - height * 0.42,
                                tape.width(), height * 0.42));

        painter.setPen(QPen(QColor(kLight.red(), kLight.green(), kLight.blue(),
                                   top ? 210 : 150),
                            tube, Qt::SolidLine, Qt::FlatCap));
        painter.drawLine(QPointF(tape.left(), y), QPointF(tape.right(), y));
    }

    // 上下各一道极窄的墨色收口：没有它，灯管会跟壁纸的亮部糊在一起，条子找不到边。
    painter.setPen(QPen(QColor(kInk.red(), kInk.green(), kInk.blue(), 130), 1.0));
    painter.drawLine(QPointF(tape.left(), tape.top() + 0.5),
                     QPointF(tape.right(), tape.top() + 0.5));
    painter.drawLine(QPointF(tape.left(), tape.bottom() - 0.5),
                     QPointF(tape.right(), tape.bottom() - 0.5));
}

// phase：[0,1) 的滚动相位，乘到斜纹间距上就是横向偏移；0 = 静止（主界面那些牌子用）。
void paintWarningTapeImpl(QPainter &painter, const QRectF &area,
                          const QString &text, qreal angle, qreal phase = 0.0)
{
    if (area.width() < 18 || area.height() < 5) return;

    // 主界面边框上那几块牌子是「短而高」的（188x24、214x24、300x28，宽高比 8~13:1），
    // 斜纹间距按条高算就很好看。同一条画法拉成横贯整个预览的长条（900x24，宽高比
    // 37:1）会直接崩：间距 height*2.2 只有 50px 不到，斜纹被切成一层碎块，远看是
    // 摩尔纹。用户的原话是"太粗了，也很粗糙，没质感"。所以长条单独一套参数。
    const bool longStrip = area.width() > 520.0;

    painter.save();
    painter.translate(area.center());
    painter.rotate(angle);
    const QRectF tape(-area.width() / 2.0, -area.height() / 2.0,
                      area.width(), area.height());

    painter.setClipRect(tape);
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (longStrip) {
        // 长条：赛博故障带（见 paintGlitchBand 的说明）。
        paintGlitchBand(painter, tape, area.height(), phase);
    } else {
        // 短牌（主界面边框上那几块）：保持原来的实心胶带样式，一个字都不改。
        painter.setBrush(kRose);
        painter.setPen(QPen(kInk, 1.2));
        painter.drawRect(tape);
        painter.setPen(Qt::NoPen);

        painter.setBrush(QColor(245, 220, 226, 190));
        const qreal step = qMax<qreal>(12.0, tape.height() * 2.2);
        const qreal stripeWidth = tape.height() * 0.72;
        for (qreal x = tape.left() - tape.height() - step; x < tape.right(); x += step) {
            QPolygonF stripe;
            stripe << QPointF(x, tape.top())
                   << QPointF(x + stripeWidth, tape.top())
                   << QPointF(x + stripeWidth - tape.height() * 0.60, tape.bottom())
                   << QPointF(x - tape.height() * 0.60, tape.bottom());
            painter.drawPolygon(stripe);
        }
    }

    if (!text.isEmpty()) {
        // 文字按比例估字号是不行的：comicFont 是 Black 字重的 Comic Sans MS，实际
        // ascent+descent 比字号本身大不少。之前 height*0.56 在 32px 的条上给出 18pt
        // 的字，字高把整条顶满，上下被 clipRect 切掉一截，远看就是一道糊痕（离线预览
        // 逐像素量过：条底部整行都是文字墨色，就是被切下来的笔画）。
        //
        // 改成按**字体度量**反推：先取基准字号量出真实字高，再按条高缩放，
        // 保证实际字高落在条高的 72% 以内，永远切不到。
        QFont font = comicFont(10);
        const qreal unit = QFontMetricsF(font).height();
        if (unit > 0.0) {
            const qreal pointSize = qBound<qreal>(6.0, 10.0 * (area.height() * 0.72) / unit,
                                                  area.height() * 0.60);
            font.setPointSizeF(pointSize);
        }
        painter.setFont(font);
        // 文字用**浅色 + 墨色描边**，而不是直接用墨色字。墨字压在玫瑰底上对比太低，
        // 在 24px 的条上糊成一片（用户："太太太难看了"）；浅字又被浅斜纹吃掉。
        // 带一圈墨边的浅字两头都立得住，也跟应用里其它文字的处理一致。
        const qreal sidePadding = longStrip ? qMax<qreal>(8.0, area.height() * 0.30) : 4.0;
        const QRectF textArea = tape.adjusted(sidePadding, 0, -sidePadding, 0);
        QPainterPath path;
        path.addText(QPointF(0, 0), font, text);
        const QRectF bounds = path.boundingRect();
        path.translate(textArea.center().x() - bounds.center().x(),
                       textArea.center().y() - bounds.center().y());

        // 文字怎么压住背景 —— 试错记录，别再走回头路：
        //   1) 圆角墨色**牌子**垫底：硬边矩形在条子中间"挖"出一块深色方板，把上下灯管
        //      都截断，看着像贴了张名片（用户截图里那个 bug）。
        //   2) **双层同形笔画**（外圈很粗的墨色描边当底）：中文小字号下，向外糊出去的
        //      笔画会把字腔全部填死，整串字并成一坨墨块。离线预览量过：文字区平均亮度
        //      掉到 40.5，等于一块黑斑。
        //   3) 粗墨描边（字高的 16%）：同一回事，字腔还是糊。
        // 定案：**只画浅色字形，不加任何描边**，靠字色本身和条子的墨底拉开对比。
        // 条子的底是 alpha 96~150 的墨蓝，浅粉字压上去对比足够（实测底下亮部/暗部
        // 都能读清），而字腔一个像素都不会被吃掉 —— 小字号下这是唯一干净的做法。
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(QStringLiteral("#f8e7ec")));
        painter.drawPath(path);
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
        paintWarningTapeImpl(painter, QRectF(outer.right() - bandWidth - 16,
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
        paintWarningTapeImpl(painter, QRectF(18, 164, 300, 28),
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

// 边框装饰占用的屏幕区域（比 paintBackdropFrame 里的 frame 略放宽，把警示带
// 和斜线也算进去）。paintEvent 用它判断"这块损坏区要不要重画边框"。
QRect backdropFrameRect(const QRect &area)
{
    return area.adjusted(14, 14, -14, -14);
}

void paintBackdropFrame(QPainter &painter, const QRect &area)
{    const QRect frame = area.adjusted(18, 18, -18, -18);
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
    paintWarningTapeImpl(painter, QRectF(frame.left() + 114, frame.top() - 2, 188, 24),
                     QStringLiteral("NO ENTRY"), -4.0);
    paintWarningTapeImpl(painter, QRectF(frame.right() - 232, frame.bottom() + 4, 214, 24),
                     QStringLiteral("CAUTION"), -4.0);
    painter.restore();
}

} // namespace

namespace RoseUi {

QColor inkColor() { return kInk; }
QColor roseColor() { return kRose; }
QColor lightColor() { return kLight; }

void paintWarningTape(QPainter &painter, const QRectF &area, const QString &text, qreal angle)
{
    paintWarningTapeImpl(painter, area, text, angle);
}

void paintWarningTapeScrolling(QPainter &painter, const QRectF &area, const QString &text,
                               qreal phase, qreal angle)
{
    paintWarningTapeImpl(painter, area, text, angle, phase);
}

// 对外暴露漫画字体，供离线预览工具按同一份字体度量算字号。
QFont comicFontForSize(int pointSize)
{
    return comicFont(pointSize);
}

QString brandFontFamily()
{
    return cachedBrandFontFamily();
}

QString styleSheet()
{
    return QStringLiteral(
        "QMainWindow{background:#111e30;} QWidget{color:#9aa4b0;font-family:'Segoe UI','Microsoft YaHei UI','Microsoft YaHei';font-size:13px;}"
        "QWidget#centralWorkspace{background:#111e30;} QLabel{background:transparent;}"
        "QFrame#headerPanel,QFrame#toolbarPanel,QFrame#libraryPanel,QFrame#inspectorPanel,QFrame#settingsPanel,QFrame#loadingPanel,QFrame#workspaceHeader{background:rgba(17,30,48,246);border:1px solid rgba(245,220,226,145);border-radius:16px;}"
        // 主体面板压暗但不再盖死：底色留出透明度，让 RoseUi::Backdrop 上的运动涂鸦透出来。
        "QFrame#headerPanel{background:rgba(17,30,48,172);border-radius:18px;} QFrame#toolbarPanel{background:rgba(17,30,48,172);} QFrame#settingsPanel{background:rgba(17,30,48,172);} QFrame#libraryPanel{background:rgba(17,30,48,186);} QFrame#inspectorPanel{background:rgba(17,30,48,172);}"
        // "正在准备壁纸"这条 = 预览区上的一条警戒线，不是一块面板：去掉圆角和描边，
        // 用玫瑰色带做底（斜纹由 WarningTape 画不出来，这里靠底色 + 细进度条成立）。
        "QFrame#loadingPanel{background:rgba(195,111,139,235);border:none;border-radius:0px;}"
        "QLabel#loadingTapeLabel{color:#111e30;font-weight:700;font-size:12px;background:transparent;padding-left:10px;}"
        "QProgressBar#loadingTapeProgress{background:rgba(17,30,48,70);border:none;border-radius:0px;}"
        "QProgressBar#loadingTapeProgress::chunk{background:rgba(245,220,226,200);}"
        "QFrame#previewSurface{background:#0b1625;border:2px solid rgba(245,220,226,150);border-radius:18px;}"
        "QLabel#brandKicker,QLabel#sectionHint,QLabel#panelTitle{color:#f5dce2;font-size:11px;font-weight:700;}"
        "QLabel#brandTitle{color:#f5dce2;font-size:27px;font-weight:700;} QLabel#brandSubtitle,QLabel#mutedLabel,QLabel#detailLabel{color:#9aa4b0;}"
        "QLabel#sectionTitle{color:#f5dce2;font-size:16px;font-weight:700;} QLabel#wallpaperTitle{color:#f5dce2;font-size:22px;font-weight:700;}"
        "QLabel#controlLabel{color:#9aa4b0;font-size:12px;font-weight:600;} QLabel#statusText{color:#f5dce2;padding-left:4px;}"
        // 按钮 = 应用自己的“警示带”语言：粗墨边 + 右下沉边（贴纸感）。
        // 轮廓这一圈上/左用**亮色**勾边、下/右保持厚墨沉边：亮暗对比一起来才立得住。
        // ⚠️ pressed 不改边框宽度：那会改变 sizeHint、把旁边的按钮挤动。
        //    改成“内容下移 + 底色加深”，一样有按下去的手感。
        "QPushButton{border:2.5px solid rgba(245,220,226,140);border-right:4px solid #08111c;border-bottom:6px solid #08111c;"
        "border-radius:10px;min-height:36px;padding:0 20px;color:#f5dce2;font-weight:700;"
        "background:rgba(170,99,126,215);}"
        "QPushButton:hover{background:rgba(195,111,139,132);border-top-color:rgba(245,220,226,200);border-left-color:rgba(245,220,226,200);}"
        "QPushButton:pressed{padding-top:5px;background:rgba(150,72,98,190);}"
        "QPushButton:disabled{color:#5a6674;border-color:rgba(11,21,34,150);background:rgba(17,30,48,150);}"
        // 主操作：玫瑰粉实底 + 更厚的沉边，最凸。
        "QPushButton[role='primary']{color:#f5dce2;background:#c36f8b;"
        "border:2.5px solid rgba(245,220,226,170);border-right:4px solid #08111c;border-bottom:7px solid #08111c;}"
        "QPushButton[role='primary']:hover{background:#d98aa4;border-top-color:rgba(255,255,255,205);border-left-color:rgba(255,255,255,205);}"
        "QPushButton[role='primary']:pressed{padding-top:5px;background:#a95f79;}"
        // 壁纸来源：石板蓝底 + 玫瑰边。原来是近黑的墨底，跟右下的厚暗边糊成一片，
        // 现在全部角色的底色都抬到中明度，谁也不跟阴影（#08111c）混。
        "QPushButton[role='source']{color:#f5dce2;background:rgba(63,91,130,238);"
        "border:2.5px solid rgba(216,136,162,215);border-right:4px solid #08111c;border-bottom:6px solid #08111c;}"
        "QPushButton[role='source']:hover{background:rgba(82,114,158,248);border-top-color:#e3a0b3;border-left-color:#e3a0b3;}"
        "QPushButton[role='source']:pressed{padding-top:5px;background:rgba(48,72,105,248);}"
        // 停止壁纸：青底 + 亮白边，跟蓝色、玫瑰色都分得开。
        "QPushButton[role='stop']{color:#f5dce2;background:rgba(47,107,116,238);"
        "border:2.5px solid rgba(245,220,226,175);border-right:4px solid #08111c;border-bottom:6px solid #08111c;}"
        "QPushButton[role='stop']:hover{background:rgba(64,131,140,248);border-top-color:#f5dce2;border-left-color:#f5dce2;}"
        "QPushButton[role='stop']:pressed{padding-top:5px;background:rgba(35,84,92,248);}"
        // 删除：猩红底 + 红边，hover 再亮一档。
        "QPushButton[role='danger']{color:#ffe4ec;background:rgba(158,52,80,225);"
        "border:2.5px solid rgba(236,140,166,205);border-right:4px solid #08111c;border-bottom:5px solid #08111c;}"
        "QPushButton[role='danger']:hover{color:#ffffff;background:#d4506f;border-top-color:#f5dce2;border-left-color:#f5dce2;}"
        "QPushButton[role='danger']:pressed{padding-top:5px;background:#a83a58;}"
        "QPushButton[role='secondary']{min-height:34px;background:#a8617f;}"
        "QPushButton[role='secondary']:hover{background:#bd7692;border-top-color:rgba(245,220,226,205);border-left-color:rgba(245,220,226,205);}"
        "QPushButton[role='secondary']:pressed{padding-top:5px;background:#8c4f69;}"
        // 导航：选中 = 粉底 + 墨边 + 左侧白条。
        "QPushButton[role='hub']{min-height:38px;text-align:left;padding:0 12px 0 10px;border-radius:9px;"
        "border:2.5px solid transparent;background:transparent;color:rgba(245,220,226,215);}"
        "QPushButton[role='hub']:hover{border-color:rgba(245,220,226,120);background:rgba(245,220,226,26);}"
        "QPushButton[role='hub']:checked{color:#f5dce2;font-weight:700;border:2.5px solid #0b1522;"
        "border-left:6px solid #f5dce2;border-bottom:6px solid #08111c;background:#c36f8b;padding-left:6px;}"
        "QPushButton#settingsAction{padding:0;border:2.5px solid rgba(245,220,226,120);"
        "border-right:4px solid #08111c;border-bottom:6px solid #08111c;background:rgba(17,30,48,160);}"
        "QPushButton#settingsAction:hover{border-top-color:#c36f8b;border-left-color:#c36f8b;background:rgba(195,111,139,95);}"
        "QPushButton#settingsAction:pressed{background:rgba(195,111,139,145);}"
        "QWidget#actionRow QPushButton{font-size:12.5px;border-radius:10px;min-height:36px;padding:0 22px;}"
        "QWidget#actionRow QPushButton:pressed{padding-top:5px;}"
        "QWidget#actionRow QToolButton{min-width:36px;max-width:36px;min-height:36px;max-height:36px;"
        "border:2.5px solid rgba(245,220,226,140);border-right:4px solid #08111c;border-bottom:6px solid #08111c;border-radius:10px;"
        "font-size:16px;font-weight:700;color:#f5dce2;background:rgba(170,99,126,215);}"
        "QWidget#actionRow QToolButton:hover{background:rgba(195,111,139,235);}"
        "QWidget#controlRow QComboBox,QWidget#controlRow QDoubleSpinBox{min-height:36px;max-height:36px;}"
        // 下拉框自绘（RoseUi::ComboBox），QSS 只管尺寸和弹出列表。
        "QComboBox{border:0;border-radius:10px;padding:0 42px 0 13px;min-height:36px;background:transparent;}"
        "QComboBox::drop-down{width:30px;border:0;background:transparent;}"
        // 输入控件：面板上的“凹槽”，右侧一条色块当箭头按钮。
        // 左右内边距压到 7px：数字框右侧还有一列上下箭头，边距大了数字就显示不全。
        // ⚠️ QLineEdit 与 QDoubleSpinBox 的 padding 必须写成一样，否则内层把文字挤没。
        "QLineEdit,QDoubleSpinBox{min-height:38px;border:2.5px solid #0b1522;border-radius:10px;"
        "padding:0 7px;color:#f5dce2;selection-background-color:#c36f8b;background:rgba(9,17,28,195);}"
        "QLineEdit:hover,QDoubleSpinBox:hover{border-color:#c36f8b;}"
        "QLineEdit:focus,QDoubleSpinBox:focus{border-color:#e3a0b3;background:rgba(9,17,28,235);}"
        "QDoubleSpinBox::up-button{width:22px;border-left:2px solid rgba(195,111,139,130);background:rgba(195,111,139,80);"
        "border-top-right-radius:8px;}"
        "QDoubleSpinBox::down-button{width:22px;border-left:2px solid rgba(195,111,139,130);background:rgba(195,111,139,80);"
        "border-bottom-right-radius:8px;}"
        "QDoubleSpinBox::up-button:hover,QDoubleSpinBox::down-button:hover{background:rgba(195,111,139,140);}"
        "QListWidget{border:0;background:transparent;outline:0;} QListWidget::item{min-height:80px;padding:0;color:#f5dce2;} QListWidget::item:hover,QListWidget::item:selected{background:transparent;}"
        "QComboBox QAbstractItemView{background:#111e30;color:#f5dce2;border:2px solid #c36f8b;border-radius:8px;"
        "padding:4px;outline:0;selection-background-color:#c36f8b;selection-color:#1a0f16;}"
        "QComboBox QAbstractItemView::item{min-height:26px;padding:0 8px;border-radius:6px;}"
        "QComboBox QAbstractItemView::item:hover{background:rgba(195,111,139,95);}"
        "QComboBox QAbstractItemView::item:selected{background:#c36f8b;color:#1a0f16;}"
        "QToolButton{min-width:30px;min-height:30px;border:none;border-radius:11px;color:#f5dce2;background:transparent;} QToolButton:hover{background:rgba(245,220,226,32);} QToolButton:checked{background:rgba(195,111,139,120);color:#f5dce2;}"
        "QSlider::groove:horizontal{height:5px;background:rgba(245,220,226,90);border-radius:2px;} QSlider::sub-page:horizontal{background:#c36f8b;border-radius:2px;} QSlider::handle:horizontal{width:15px;margin:-5px 0;border-radius:7px;background:#f5dce2;}"
        "QProgressBar{border:0;background:rgba(245,220,226,60);border-radius:3px;} QProgressBar::chunk{background:#c36f8b;border-radius:3px;}"
        "QSplitter::handle{background:transparent;} QSplitter::handle:hover{background:#c36f8b;}"
        "QScrollBar:vertical{width:8px;background:transparent;margin:2px 0;} QScrollBar::handle:vertical{min-height:30px;background:#c36f8b;border-radius:4px;} QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
        "QStatusBar{min-height:25px;background:#111e30;color:#9aa4b0;border-top:1px solid rgba(245,220,226,100);} QStatusBar::item{border:0;}"
        "QMenu{background:#111e30;color:#f5dce2;border:1px solid #c36f8b;padding:5px;} QMenu::item{padding:8px 28px 8px 12px;border-radius:5px;} QMenu::item:selected{background:#c36f8b;color:#111e30;}"
        "QCheckBox{color:#f5dce2;spacing:8px;} QCheckBox::indicator{width:16px;height:16px;border:1px solid #c36f8b;border-radius:3px;background:rgba(195,111,139,22);} QCheckBox::indicator:checked{background:#c36f8b;}"
        // 弹窗外壳：无边框 + 半透明，才能让 QSS 的圆角真正生效。
        "QDialog#roseDialog{background:rgba(15,26,42,250);border-radius:16px;}"
        "QDialog#roseDialog QLabel#roseMessageText{color:#e6ebf2;font-size:18px;}"
        "QDialog#roseDialog QLabel#roseMessageText[roseKind='warning']{color:#f6cdd8;}"
        "QDialog#roseDialog QLabel#updateTitle{color:#f5dce2;font-size:22px;font-weight:700;}"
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
    message->setMinimumWidth(360);
    // 放大后的字号 + 项目自带字体；行高靠 QSS 的 line-height 兼顾。
    QFont bodyFont(message->font());
    bodyFont.setPixelSize(18);
    const QString brand = brandFontFamily();
    if (!brand.isEmpty()) bodyFont.setFamily(brand);
    message->setFont(bodyFont);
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

ComboBox::ComboBox(QWidget *parent) : QComboBox(parent)
{
    setAttribute(Qt::WA_Hover);
}

void ComboBox::enterEvent(QEnterEvent *event)
{
    QComboBox::enterEvent(event);
    m_hovered = true;
    update();
}

void ComboBox::leaveEvent(QEvent *event)
{
    QComboBox::leaveEvent(event);
    m_hovered = false;
    update();
}

void ComboBox::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    const QRectF box(rect());
    const bool enabled = isEnabled();
    const QRectF field = paintWell(painter, box, 10.0, m_hovered && enabled, hasFocus());
    if (!field.isValid()) return;

    const qreal blockWidth = qBound(22.0, field.width() * 0.36, 32.0);
    const QRectF block(field.right() - blockWidth - 3.4, field.top() + 1.6,
                       blockWidth, field.height() - 3.2);
    const QRectF blockFace = paintBlockButton(painter, block,
                                              enabled ? QColor(0xd8, 0x88, 0xa2) : QColor(0x33, 0x42, 0x55),
                                              enabled ? QColor(0xa3, 0x59, 0x73) : QColor(0x22, 0x2f, 0x40));
    if (blockFace.isValid()) {
        paintPixelArrow(painter, blockFace.center() + QPointF(0.0, 0.5),
                        QColor(0x2a, 0x0f, 0x19, enabled ? 230 : 130));
    }

    QFont font = painter.font();
    font.setPixelSize(13);
    font.setWeight(QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(enabled ? kLight : QColor(0x5a, 0x66, 0x74));
    QRectF area = field.adjusted(13.0, 0.0, -(blockWidth + 8.0), 0.0);
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter,
                     painter.fontMetrics().elidedText(currentText(), Qt::ElideRight,
                                                      qMax(0, qRound(area.width()))));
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
    buildPattern();

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, [this] {
        m_motionOffset += 0.0095;
        if (m_motionOffset >= 1.0) m_motionOffset -= 1.0;
        update();
    });
    m_timer->setTimerType(Qt::CoarseTimer);
    m_timer->start(50);

    // 缩放窗口时每个尺寸变化都要重画整个背景，再叠上 20fps 的图案动画就会把 UI
    // 线程压死（实测连续缩放 48 次 = 7 秒 CPU，拖动时大片区域画不上）。停到缩放
    // 停下来为止，静止后恢复。
    m_resumeTimer = new QTimer(this);
    m_resumeTimer->setSingleShot(true);
    m_resumeTimer->setInterval(250);
    m_resumeTimer->setTimerType(Qt::CoarseTimer);
    connect(m_resumeTimer, &QTimer::timeout, this, [this] { setAnimating(true); });
}

void Backdrop::setAnimating(bool enabled)
{
    if (enabled) {
        if (!m_timer->isActive()) m_timer->start(50);
    } else {
        m_timer->stop();
    }
}

void Backdrop::buildPattern()
{
    constexpr int tileWidth = 540;
    constexpr int tileHeight = 330;
    m_pattern = QPixmap(tileWidth * 4, tileHeight * 4);
    m_pattern.fill(Qt::transparent);
    QPainter patternPainter(&m_pattern);
    patternPainter.setRenderHint(QPainter::Antialiasing);
    // 4x4 个 tile 铺满整张图案（4 正好是一个花色周期，所以能无缝平铺）。
    // tile 的花色按“全局行列号”算：图案的 (0,0) 对应旧实现里的 (1,1)，这样花纹
    // 位置和以前按窗口尺寸建缓存时一模一样。
    // 旧写法裁到了图案外面，右下角四分之一是空的 —— 平铺时就成了一道道空白割裂。
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const int tileIndex = ((row + 1) + (column + 1) + 20) % 4;
            paintRoseTile(patternPainter,
                          QRectF(column * tileWidth, row * tileHeight, tileWidth, tileHeight),
                          tileIndex);
        }
    }
}

void Backdrop::paintEvent(QPaintEvent *event)
{
    // 只画 event->rect() 指定的损坏区域。以前这里无条件重画整个窗口（2560x1440
    // 的平铺图案 + 边框），而拖动/缩放窗口时 Windows 每次只要求重绘很小的一块，
    // 于是绝大部分绘制都是白费的 —— 这是拖动卡顿的主要来源。
    const QRect damaged = event->rect().intersected(rect());
    if (damaged.isEmpty()) return;

    QPainter painter(this);
    painter.fillRect(damaged, kInk);

    constexpr int tileWidth = 540;
    constexpr int tileHeight = 330;
    // 图案平移必须走浮点变换，不能用 drawTiledPixmap 的整数 offset。
    // 动画每帧推进 0.0095 * 540 ≈ 5.1 像素，整数 offset 会把这一步四舍五入到整像素，
    // 视觉上就是图案一格一格地弹（用户报的"背景抖动"）。translate 是浮点平移，
    // 位置连续；而且平移量只依赖 m_motionOffset 这个全局量，不论某次重绘覆盖窗口的
    // 哪一块，算出来都完全一致，所以分块重绘不会在接缝处错位。
    const qreal shiftX = -tileWidth + m_motionOffset * tileWidth;
    const qreal shiftY = -tileHeight - m_motionOffset * tileHeight;

    // 只处理真正落到 damaged 里的那几块 tile —— 比整窗口平铺省得多。
    // 求 damaged 在"平移前坐标系"里覆盖的 tile 下标范围。
    const int firstCol = static_cast<int>(std::floor((damaged.left() - shiftX) / tileWidth));
    const int lastCol = static_cast<int>(std::floor((damaged.right() - shiftX) / tileWidth));
    const int firstRow = static_cast<int>(std::floor((damaged.top() - shiftY) / tileHeight));
    const int lastRow = static_cast<int>(std::floor((damaged.bottom() - shiftY) / tileHeight));

    painter.save();
    painter.setClipRect(damaged);
    // m_pattern 是 4x4 个 tile 拼成的大图（花色周期正是 4），所以整幅图案的
    // 平铺周期是 4*tileWidth x 4*tileHeight。源矩形的起点按这个周期取模，
    // 保证画面连续无缝。
    constexpr int patternWidth = tileWidth * 4;
    constexpr int patternHeight = tileHeight * 4;
    for (int row = firstRow; row <= lastRow; ++row) {
        for (int col = firstCol; col <= lastCol; ++col) {
            const int tileX = ((col % 4) + 4) % 4;
            const int tileY = ((row % 4) + 4) % 4;
            const QRectF sourceRect(tileX * tileWidth, tileY * tileHeight, tileWidth, tileHeight);
            const QPointF target(col * tileWidth + shiftX, row * tileHeight + shiftY);
            painter.drawPixmap(target, m_pattern, sourceRect);
        }
    }
    painter.restore();

    // 边框装饰是固定位置的，重画代价不低（多处描边 + 斜线 + 两条警示带）。
    // 只有它确实和损坏区域相交时才画，并用裁剪把落在外面的部分切掉。
    if (backdropFrameRect(rect()).intersects(damaged)) {
        painter.save();
        painter.setClipRect(damaged);
        paintBackdropFrame(painter, rect());
        painter.restore();
    }
}

void Backdrop::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // 拖动边框期间每个 resize 都跟着重画背景是白费的：动画停了以后，等尺寸稳定
    // 再继续动。窗口被拖动（moveEvent）时也是同一套处理。
    if (m_timer && m_timer->isActive()) {
        m_timer->stop();
        if (m_resumeTimer) m_resumeTimer->start();
    }
}

} // namespace RoseUi
