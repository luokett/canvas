#include "WallpaperImporter.h"

#include "ScenePackageReader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>

#ifdef Q_OS_WIN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace {

const QStringList kImageSuffixes = {
    QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
    QStringLiteral("bmp"), QStringLiteral("webp")
};

const QStringList kVideoSuffixes = {
    QStringLiteral("mp4"), QStringLiteral("webm"), QStringLiteral("mkv"),
    QStringLiteral("avi"), QStringLiteral("mov"), QStringLiteral("m4v")
};

#ifdef Q_OS_WIN
// 普通视频文件没有自带封面，导入时从第一帧抽一张存到缓存目录，
// 列表左边的小预览窗口才有画面（否则新导入的视频那一格是空的）。
QString videoThumbnailPath(const QString &id)
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                        + QStringLiteral("/thumbs");
    QDir().mkpath(dir);
    return dir + QStringLiteral("/%1.png").arg(id);
}

// 抽第一帧当封面。已有缓存就直接返回。
QString makeVideoThumbnail(const QString &videoPath, const QString &id)
{
    const QString target = videoThumbnailPath(id);
    if (QFileInfo::exists(target)) return target;
    if (!QFileInfo::exists(videoPath)) return QString();
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return QString();

    QString result;
    IMFSourceReader *reader = nullptr;
    IMFMediaType *type = nullptr;
    IMFSample *sample = nullptr;
    // 不开视频处理的话，源格式（NV12 之类）不能直接转成 RGB32，
    // SetCurrentMediaType 会直接失败。
    IMFAttributes *readerAttributes = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&readerAttributes, 1)) && readerAttributes) {
        readerAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    if (SUCCEEDED(MFCreateSourceReaderFromURL(videoPath.toStdWString().c_str(), readerAttributes, &reader)) && reader) {
        if (SUCCEEDED(MFCreateMediaType(&type)) && type) {
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            if (SUCCEEDED(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type))) {
                DWORD flags = 0;
                LONGLONG timestamp = 0;
                // 开头几帧常常是空的，多读几次。
                for (int attempt = 0; attempt < 30 && !sample; ++attempt) {
                    if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr,
                                                  &flags, &timestamp, &sample))) break;
                    if (sample) break;
                }
                if (sample) {
                    IMFMediaBuffer *buffer = nullptr;
                    if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && buffer) {
                        BYTE *data = nullptr;
                        DWORD length = 0;
                        if (SUCCEEDED(buffer->Lock(&data, nullptr, &length)) && data) {
                            IMFMediaType *current = nullptr;
                            UINT32 width = 0;
                            UINT32 height = 0;
                            LONG stride = 0;
                            if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current)) && current) {
                                MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height);
                                UINT32 rawStride = 0;
                                if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
                                    stride = static_cast<LONG>(rawStride);
                                }
                                current->Release();
                            }
                            if (width > 0 && height > 0 && width < 16384 && height < 16384) {
                                // 负 stride = 自下而上存，图得翻回来。
                                const bool flipped = stride < 0;
                                if (stride == 0) stride = static_cast<LONG>(width) * 4;
                                if (flipped) stride = -stride;
                                QImage frame(data, int(width), int(height), stride, QImage::Format_RGB32);
                                if (flipped) frame = frame.flipped(Qt::Vertical);
                                const QImage small = frame.scaled(320, 200, Qt::KeepAspectRatio,
                                                                  Qt::SmoothTransformation);
                                if (small.save(target, "PNG")) result = target;
                            }
                            buffer->Unlock();
                        }
                        buffer->Release();
                    }
                    sample->Release();
                }
            }
        }
        if (type) type->Release();
        reader->Release();
    }
    if (readerAttributes) readerAttributes->Release();
    MFShutdown();
    return result;
}
#endif

QString canonicalOrAbsolute(const QFileInfo &info)
{
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? info.absoluteFilePath() : canonical;
}

QString makeId(const QString &path)
{
    return QString::fromLatin1(QCryptographicHash::hash(canonicalOrAbsolute(QFileInfo(path)).toUtf8(),
                                                        QCryptographicHash::Sha256).toHex());
}

bool hasSuffix(const QString &path, const QStringList &suffixes)
{
    return suffixes.contains(QFileInfo(path).suffix().toLower());
}

WallpaperKind kindFromProjectType(const QString &type)
{
    const QString normalized = type.trimmed().toLower();
    if (normalized == QStringLiteral("scene")) return WallpaperKind::Scene;
    if (normalized == QStringLiteral("video")) return WallpaperKind::Video;
    if (normalized == QStringLiteral("web")) return WallpaperKind::Web;
    return WallpaperKind::Unsupported;
}

// 从 project.json 的 general.properties 抽出每个属性的定义值（value 字段）。
// 面板据此生成控件；未设过的属性以作者默认值起步。
QJsonObject sceneDefaultProperties(const QJsonObject &project)
{
    QJsonObject result;
    const QJsonObject definitions = project.value(QStringLiteral("general")).toObject()
                                        .value(QStringLiteral("properties")).toObject();
    for (auto it = definitions.constBegin(); it != definitions.constEnd(); ++it) {
        const QJsonValue value = it.value().toObject().value(QStringLiteral("value"));
        if (!value.isUndefined() && !value.isNull()) result.insert(it.key(), value);
    }
    return result;
}

QString firstExisting(const QStringList &paths)
{
    for (const QString &path : paths) {
        if (!path.isEmpty() && QFileInfo::exists(path)) return path;
    }
    return {};
}

QString findBestMedia(const QString &directory, const QStringList &suffixes)
{
    QFileInfo best;
    QDirIterator it(directory, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo info(it.next());
        if (!suffixes.contains(info.suffix().toLower())) continue;
        if (!best.exists() || info.size() > best.size()) best = info;
    }
    return best.exists() ? best.absoluteFilePath() : QString();
}

QString titleFromPath(const QString &path)
{
    const QFileInfo info(path);
    return info.completeBaseName().isEmpty() ? info.fileName() : info.completeBaseName();
}

QString extractProjectString(const QString &text, const QString &key)
{
    const QRegularExpression expression(
        QStringLiteral("\"%1\"\\s*:\\s*\"([^\"]*)\"").arg(QRegularExpression::escape(key)));
    const QRegularExpressionMatch match = expression.match(text);
    return match.hasMatch() ? match.captured(1) : QString();
}

} // namespace

QString WallpaperImporter::videoThumbnail(const QString &videoPath, const QString &id)
{
#ifdef Q_OS_WIN
    if (videoPath.isEmpty() || id.isEmpty()) return QString();
    return makeVideoThumbnail(videoPath, id);
#else
    Q_UNUSED(videoPath)
    Q_UNUSED(id)
    return QString();
#endif
}

bool WallpaperImporter::isSupportedFile(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return kImageSuffixes.contains(suffix) || kVideoSuffixes.contains(suffix)
        || suffix == QStringLiteral("gif")
        || suffix == QStringLiteral("html")
        || suffix == QStringLiteral("htm")
        || suffix == QStringLiteral("json")
        || suffix == QStringLiteral("pkg");
}

WallpaperItem WallpaperImporter::importPath(const QString &path, QString *error)
{
    const QFileInfo info(path);
    if (!info.exists()) {
    if (error) *error = QStringLiteral("路径不存在。" );
        return {};
    }

    if (info.isDir()) return importDirectory(info.absoluteFilePath(), error);
    return importPlainFile(info.absoluteFilePath(), error);
}

WallpaperItem WallpaperImporter::importPlainFile(const QString &path, QString *error)
{
    const QFileInfo info(path);
    const QString suffix = info.suffix().toLower();

    if (info.fileName().compare(QStringLiteral("project.json"), Qt::CaseInsensitive) == 0) {
        return importProjectDirectory(info.absolutePath(), error);
    }

    WallpaperItem item;
    item.id = makeId(path);
    item.title = titleFromPath(path);
    item.sourcePath = path;
    item.entryPath = path;

    if (kImageSuffixes.contains(suffix)) {
        item.kind = WallpaperKind::Image;
        return item;
    }

    if (kVideoSuffixes.contains(suffix)) {
        item.kind = WallpaperKind::Video;
        // 没有自带封面就抽一帧，不然列表左边那格是空的。
        item.previewPath = WallpaperImporter::videoThumbnail(path, item.id);
        return item;
    }

    if (suffix == QStringLiteral("html") || suffix == QStringLiteral("htm")) {
        item.kind = WallpaperKind::Web;
        item.sourcePath = info.absolutePath();
        return item;
    }

    if (suffix == QStringLiteral("pkg")) {
        // 裸 scene.pkg：entryPath 指向 pkg 本身，播放时用其所在目录。
        item.kind = WallpaperKind::Scene;
        item.sourcePath = info.absolutePath();
        return item;
    }

    if (error) *error = QStringLiteral("不支持的文件类型。" );
    return {};
}

WallpaperItem WallpaperImporter::importDirectory(const QString &directory, QString *error)
{
    if (QFileInfo::exists(QDir(directory).filePath(QStringLiteral("project.json")))) {
        return importProjectDirectory(directory, error);
    }

    const QString video = findBestMedia(directory, kVideoSuffixes);
    if (!video.isEmpty()) return importPlainFile(video, error);

    const QString image = findBestMedia(directory, kImageSuffixes);
    if (!image.isEmpty()) return importPlainFile(image, error);

    if (error) *error = QStringLiteral("此文件夹中未找到 project.json、视频或图片。" );
    return {};
}

WallpaperItem WallpaperImporter::importProjectDirectory(const QString &directory, QString *error)
{
    const QDir dir(directory);
    QFile projectFile(dir.filePath(QStringLiteral("project.json")));
    if (!projectFile.open(QIODevice::ReadOnly)) {
    if (error) *error = QStringLiteral("无法打开 project.json。" );
        return {};
    }

    const QByteArray rawProject = projectFile.readAll();
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(rawProject, &parseError);
    const QJsonObject project = document.isObject() ? document.object() : QJsonObject();
    const QString rawText = QString::fromUtf8(rawProject);
    const QString projectEntry = project.value(QStringLiteral("file")).toString(
        extractProjectString(rawText, QStringLiteral("file")));
    const QString projectType = project.value(QStringLiteral("type")).toString(
        extractProjectString(rawText, QStringLiteral("type")));
    const QString projectTitle = project.value(QStringLiteral("title")).toString(
        extractProjectString(rawText, QStringLiteral("title")));
    const QString projectPreview = project.value(QStringLiteral("preview")).toString(
        extractProjectString(rawText, QStringLiteral("preview")));

    if (projectType.isEmpty() && projectEntry.isEmpty() && !QFileInfo::exists(dir.filePath(QStringLiteral("scene.pkg")))) {
    if (error) *error = QStringLiteral("project.json 中没有可识别的壁纸入口。" );
        return {};
    }

    WallpaperItem item;
    item.id = makeId(directory);
    item.title = projectTitle.isEmpty() ? QFileInfo(directory).fileName() : projectTitle;
    item.sourcePath = directory;
    item.previewPath = projectPreview.isEmpty() ? QString() : dir.filePath(projectPreview);
    item.project = project;
    item.kind = kindFromProjectType(projectType);
    item.entryPath = projectEntry.isEmpty() ? QString() : dir.filePath(projectEntry);

    if (item.kind == WallpaperKind::Unsupported && QFileInfo::exists(dir.filePath(QStringLiteral("scene.pkg")))) {
        // 有 scene.pkg 但没有可识别 project.json：当裸场景包处理。
        item.kind = WallpaperKind::Scene;
        item.entryPath = dir.filePath(QStringLiteral("scene.pkg"));
        item.sourcePath = directory;
        return item;
    }

    if (item.kind == WallpaperKind::Video) {
        item.entryPath = firstExisting({ item.entryPath, findBestMedia(directory, kVideoSuffixes) });
        if (item.entryPath.isEmpty()) {
        if (error) *error = QStringLiteral("视频壁纸没有可播放的视频文件。" );
            return {};
        }
        // 项目里没写 preview 的话，抽一帧补上，列表左边那格才不会是空的。
        if (item.previewPath.isEmpty()) {
            item.previewPath = WallpaperImporter::videoThumbnail(item.entryPath, item.id);
        }
        return item;
    }

    if (item.kind == WallpaperKind::Web) {
        item.entryPath = firstExisting({ item.entryPath, dir.filePath(QStringLiteral("index.html")) });
        if (item.entryPath.isEmpty()) {
        if (error) *error = QStringLiteral("网页壁纸没有 HTML 入口。" );
            return {};
        }
        return item;
    }

    if (item.kind == WallpaperKind::Scene) {
        // 场景壁纸：entryPath 保持指向 project.json（导入器已设）；
        // 渲染由 WebWallGL 完成，pkg 目录在播放时从 entry/source 推出。
        if (item.entryPath.isEmpty()) item.entryPath = QDir(directory).filePath(QStringLiteral("project.json"));
        item.sceneProperties = sceneDefaultProperties(item.project);
        return item;
    }

    const QString video = findBestMedia(directory, kVideoSuffixes);
    if (!video.isEmpty()) {
        item.kind = WallpaperKind::Video;
        item.entryPath = video;
        return item;
    }

    const QString image = findBestMedia(directory, kImageSuffixes);
    if (!image.isEmpty()) {
        item.kind = WallpaperKind::Image;
        item.entryPath = image;
        return item;
    }

        if (error) *error = QStringLiteral("壁纸项目类型暂不支持。" );
    return {};
}
