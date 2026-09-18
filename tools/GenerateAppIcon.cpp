// 用 src/AppIcon.cpp 里的绘制代码生成 exe 资源与桌面快捷方式要用的图标文件：
//   src/icons/desktop-canvas.ico  （多尺寸：16/20/24/32/48/64/128/256）
//   src/icons/desktop-canvas.svg  （同一份设计的设计稿）
// 用法：generate_app_icon [输出目录]，默认写入 src/icons。
// 小尺寸写为 BMP(DIB) 帧、128/256 写为 PNG 帧，兼容各版本 Windows 外壳。

#include "AppIcon.h"

#include <QBuffer>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTextStream>

namespace {

constexpr int kPngFromSize = 128;  // 该尺寸及以上用 PNG 压缩帧

QImage renderIcon(int size)
{
    QImage image(size, size, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    AppIcon::paint(painter, size);
    painter.end();
    return image;
}

// 32bpp XOR 位图 + 1bpp AND 掩码，均按 ICO 规范自下而上排列。
QByteArray encodeDib(const QImage &image)
{
    const QImage source = image.convertToFormat(QImage::Format_ARGB32);
    const int width = source.width();
    const int height = source.height();
    const int maskStride = ((width + 31) / 32) * 4;
    const int pixelsBytes = width * height * 4;

    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << quint32(40)                            // biSize
           << qint32(width) << qint32(height * 2)    // biWidth / biHeight（含掩码）
           << quint16(1) << quint16(32)              // biPlanes / biBitCount
           << quint32(0)                             // biCompression = BI_RGB
           << quint32(pixelsBytes + maskStride * height)
           << qint32(0) << qint32(0)                 // 分辨率
           << quint32(0) << quint32(0);              // 调色板

    for (int y = height - 1; y >= 0; --y) {
        const uchar *line = source.constScanLine(y);  // ARGB32 在内存中即 BGRA
        payload.append(reinterpret_cast<const char *>(line), width * 4);
    }

    QByteArray mask(maskStride * height, '\0');
    for (int y = 0; y < height; ++y) {
        const uchar *line = source.constScanLine(height - 1 - y);
        uchar *row = reinterpret_cast<uchar *>(mask.data()) + y * maskStride;
        for (int x = 0; x < width; ++x) {
            if (line[x * 4 + 3] == 0) row[x / 8] |= uchar(0x80 >> (x % 8));
        }
    }
    payload.append(mask);
    return payload;
}

QByteArray encodePng(const QImage &image)
{
    QByteArray payload;
    QBuffer buffer(&payload);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return payload;
}

bool writeIco(const QString &path, const QList<int> &sizes, QString *error)
{
    struct Frame {
        int size = 0;
        QByteArray payload;
    };

    QList<Frame> frames;
    for (const int size : sizes) {
        const QImage image = renderIcon(size);
        frames.append({size, size >= kPngFromSize ? encodePng(image) : encodeDib(image)});
    }

    QByteArray file;
    QDataStream stream(&file, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << quint16(0) << quint16(1) << quint16(frames.size());

    quint32 offset = 6 + frames.size() * 16;
    for (const Frame &frame : frames) {
        stream << quint8(frame.size >= 256 ? 0 : frame.size)
               << quint8(frame.size >= 256 ? 0 : frame.size)
               << quint8(0) << quint8(0)
               << quint16(1) << quint16(32)
               << quint32(frame.payload.size())
               << offset;
        offset += frame.payload.size();
    }
    for (const Frame &frame : frames) file.append(frame.payload);

    QFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, output.errorString());
        return false;
    }
    output.write(file);
    output.close();
    return true;
}

// 与绘制代码同参数的设计稿，方便后续导出其它格式。
bool writeSvg(const QString &path, QString *error)
{
    constexpr qreal k = 1024.0;
    const auto n = [](qreal value) {
        return QString::number(value, 'f', 2);
    };
    QString svg = QStringLiteral(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1024 1024\" "
        "width=\"1024\" height=\"1024\">\n"
        "  <rect x=\"%1\" y=\"%1\" width=\"%2\" height=\"%2\" rx=\"%3\" fill=\"#10191B\"/>\n"
        "  <circle cx=\"%4\" cy=\"%5\" r=\"%6\" fill=\"#F5DCE2\"/>\n"
        "  <path d=\"M%7 %8 L%9 %10 L%11 %12 L%13 %14 L%15 %8 Z\" fill=\"#C36F8B\"/>\n"
        "  <path d=\"M%7 %8 L%16 %17 L%11 %18 L%19 %20 L%15 %8 Z\" fill=\"#E3A0B3\"/>\n"
        "  <path d=\"M%21 %22 L%21 %23 L%24 %23 M%25 %23 L%26 %23 L%26 %22 "
        "M%26 %27 L%26 %28 L%25 %28 M%24 %28 L%21 %28 L%21 %27\" "
        "fill=\"none\" stroke=\"#F5DCE2\" stroke-width=\"%29\" "
        "stroke-linecap=\"round\" stroke-linejoin=\"round\"/>\n"
        "</svg>\n");
    const QString body = svg
        .arg(n(k * 0.06))                  // 1  底框 x/y
        .arg(n(k * 0.88))                  // 2  底框边长
        .arg(n(k * 0.20))                  // 3  圆角
        .arg(n(k * 0.65))                  // 4  圆点 cx
        .arg(n(k * 0.38))                  // 5  圆点 cy
        .arg(n(k * 0.066))                 // 6  圆点 r
        .arg(n(k * 0.23)).arg(n(k * 0.73)) // 7,8  山脚左
        .arg(n(k * 0.41)).arg(n(k * 0.51)) // 9,10 后山尖
        .arg(n(k * 0.52)).arg(n(k * 0.63)) // 11,12 山谷
        .arg(n(k * 0.61)).arg(n(k * 0.52)) // 13,14 前山尖
        .arg(n(k * 0.78))                  // 15 山脚右
        .arg(n(k * 0.41)).arg(n(k * 0.59)) // 16,17 前山左尖
        .arg(n(k * 0.69))                  // 18
        .arg(n(k * 0.61)).arg(n(k * 0.61)) // 19,20 前山右尖
        .arg(n(k * 0.27)).arg(n(k * 0.38)) // 21,22 左上角
        .arg(n(k * 0.27))                  // 23
        .arg(n(k * 0.38))                  // 24
        .arg(n(k * 0.62))                  // 25
        .arg(n(k * 0.73))                  // 26
        .arg(n(k * 0.62))                  // 27
        .arg(n(k * 0.73))                  // 28
        .arg(n(k * 0.052));                // 29 描边宽度

    QFile output(path);
    if (!output.open(QIODevice::WriteOnly | QIODevice::Text)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, output.errorString());
        return false;
    }
    output.write(body.toUtf8());
    output.close();
    return true;
}

} // namespace

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QTextStream output(stdout);

    const QString targetDir = argc > 1
        ? QString::fromLocal8Bit(argv[1])
        : QDir::current().filePath(QStringLiteral("src/icons"));
    if (!QDir().mkpath(targetDir)) {
        output << "无法创建目录 " << targetDir << '\n';
        return 1;
    }

    QString error;
    if (!writeIco(QDir(targetDir).filePath(QStringLiteral("desktop-canvas.ico")),
                  AppIcon::sizes(), &error)
        || !writeSvg(QDir(targetDir).filePath(QStringLiteral("desktop-canvas.svg")), &error)) {
        output << error << '\n';
        return 1;
    }

    output << "已生成图标资源到 " << targetDir << '\n';
    return 0;
}
