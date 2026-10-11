// 离线预览：把生产代码里那条加载警戒线**原样**渲染成 PNG，用来自己看效果，
// 不用反复启动主程序让用户截图。
//
// 关键点：这里只调 `RoseUi::paintWarningTapeScrolling`，**不复制**它的画法。
// 早先的版本自己在工具里重抄了一份绘制逻辑，结果改了 src/RoseUi.cpp 之后预览图
// 一点没变（sha 都一样）—— 自己骗自己。现在预览 = 生产，所见即所得。
//
// 每一条都压在模拟壁纸（亮部 + 暗部 + 高对比色块）上：半透明只有在有背景的前提下
// 才看得出来。用户的原话是「那个缓存条还是太难看了，还是弄成立体感加半透明吧」。
//
// 用法：ninja tape_preview && ./tape_preview
// 输出：D:/VSCODE/Canvas/temp/tape_preview.png

#include <QApplication>
#include <QFont>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QRectF>
#include <QString>

#include <cstdio>

#include "../src/RoseUi.h"

namespace {

// 一张花花绿绿的"壁纸"，让半透明有条可透。亮部/暗部/高对比色块都放一点 ——
// "透不透"在不同亮度上的观感完全不同。
void paintFakeWallpaper(QPainter &painter, const QRectF &area)
{
    QLinearGradient sky(area.left(), area.top(), area.right(), area.bottom());
    sky.setColorAt(0.0, QColor(0x2e, 0x6b, 0x8a));
    sky.setColorAt(0.4, QColor(0xd8, 0x8c, 0x4a));
    sky.setColorAt(0.75, QColor(0x7a, 0x9c, 0x54));
    sky.setColorAt(1.0, QColor(0x8c, 0x3b, 0x52));
    painter.setPen(Qt::NoPen);
    painter.setBrush(sky);
    painter.drawRect(area);

    painter.setBrush(QColor(255, 240, 200, 225));
    painter.drawEllipse(QPointF(area.left() + area.width() * 0.16, area.center().y() - 5), 44, 32);
    // 深色块放到条子的**左边**：原来摆在 46% 位置，正好压在文字下面，预览图里看着
    // 像条子自己带了一块灰底 —— 实际上是模拟壁纸的暗块。挪开，预览要诚实。
    painter.setBrush(QColor(18, 28, 44, 215));
    painter.drawRect(QRectF(area.left() + area.width() * 0.02, area.top() + 2, 110, 40));
    painter.setBrush(QColor(232, 232, 238, 240));
    painter.drawRect(QRectF(area.left() + area.width() * 0.80, area.center().y() - 13, 100, 30));
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    const int canvasWidth = 940;
    const int left = 16;
    const int stripWidth = canvasWidth - left * 2;
    const int height = 24;

    struct Case {
        const char *caption;
        qreal phase;
        const char *text;
        bool onWallpaper;   // 上面压模拟壁纸，下面压墨蓝底
    };
    const Case cases[] = {
        {"相位 0.00 | 压在壁纸上（亮部/暗部都要透出来）", 0.00, "正在生成播放缓存...", true},
        {"相位 0.25 | 压在壁纸上", 0.25, "正在生成播放缓存...", true},
        {"相位 0.50 | 压在壁纸上", 0.50, "正在生成播放缓存...", true},
        {"相位 0.75 | 压在壁纸上", 0.75, "正在生成播放缓存...", true},
        {"另一条文案 | 正在准备视频壁纸", 0.30, "正在准备视频壁纸...", true},
        {"短文案 | 准备中", 0.30, "准备中...", true},
        {"压在主界面墨蓝底上（不是壁纸）", 0.30, "正在生成播放缓存...", false},
    };
    const int caseCount = static_cast<int>(sizeof(cases) / sizeof(cases[0]));

    const int rowStride = 22 + height + 32;
    QImage image(canvasWidth, 12 + caseCount * rowStride + 12,
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(QStringLiteral("#0d1725")));

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QFont labelFont = painter.font();
    labelFont.setPointSize(9);
    labelFont.setBold(true);

    int y = 12;
    for (int i = 0; i < caseCount; ++i) {
        painter.setFont(labelFont);
        painter.setPen(QColor(QStringLiteral("#f5dce2")));
        painter.drawText(QRectF(left, y, stripWidth, 16),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QString::fromUtf8(cases[i].caption));
        y += 22;
        const QRectF row(left, y, stripWidth, height);
        if (cases[i].onWallpaper) {
            paintFakeWallpaper(painter, row.adjusted(0, -7, 0, 7));
        }
        // 只调生产函数 —— 预览所见即主程序所见。
        RoseUi::paintWarningTapeScrolling(painter, row, QString::fromUtf8(cases[i].text),
                                          cases[i].phase, 0.0);
        y += height + 32;
    }

    painter.end();

    const QString out = QStringLiteral("D:/VSCODE/Canvas/temp/tape_preview.png");
    if (!image.save(out)) {
        std::fprintf(stderr, "save failed\n");
        return 1;
    }
    std::printf("wrote %s (%dx%d)\n", qPrintable(out), image.width(), image.height());
    return 0;
}
