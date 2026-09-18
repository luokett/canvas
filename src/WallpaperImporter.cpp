#include "WallpaperImporter.h"

#include "ScenePackageReader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

namespace {

const QStringList kImageSuffixes = {
    QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
    QStringLiteral("bmp"), QStringLiteral("webp")
};

const QStringList kVideoSuffixes = {
    QStringLiteral("mp4"), QStringLiteral("webm"), QStringLiteral("mkv"),
    QStringLiteral("avi"), QStringLiteral("mov"), QStringLiteral("m4v")
};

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
        return item;
    }

    if (suffix == QStringLiteral("html") || suffix == QStringLiteral("htm")) {
        item.kind = WallpaperKind::Web;
        item.sourcePath = info.absolutePath();
        return item;
    }

    if (suffix == QStringLiteral("pkg")) {
        if (error) *error = QStringLiteral("场景壁纸暂不支持，请导入图片或视频。" );
        return {};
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
        if (error) *error = QStringLiteral("场景壁纸暂不支持，请导入图片或视频。" );
        return {};
    }

    if (item.kind == WallpaperKind::Video) {
        item.entryPath = firstExisting({ item.entryPath, findBestMedia(directory, kVideoSuffixes) });
        if (item.entryPath.isEmpty()) {
        if (error) *error = QStringLiteral("视频壁纸没有可播放的视频文件。" );
            return {};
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
        if (error) *error = QStringLiteral("场景壁纸暂不支持，请导入图片或视频。" );
        return {};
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
