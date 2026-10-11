#include "WallpaperLibrary.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>

namespace {
// 内容判据：同一个壁纸在不同目录下被导入时，id（路径哈希）是不同的，光靠 id
// 去重拦不住。这里用"类型 + 末级名字 + 条目大小"当指纹 —— 文件换个目录放，
// 这三项都不变；而不同壁纸撞上这三项的概率极低。
// 目录类条目（场景/网页/项目）没有单一文件大小，改用"入口文件名 + 目录名"。
QString contentFingerprint(const WallpaperItem &item)
{
    const QString name = QFileInfo(item.entryPath.isEmpty() ? item.sourcePath : item.entryPath)
                             .fileName().toLower();
    const QString dirName = QFileInfo(item.sourcePath).fileName().toLower();
    const QString kindTag = QString::number(static_cast<int>(item.kind));

    const QFileInfo entryInfo(item.entryPath);
    if (entryInfo.isFile()) {
        // 单文件壁纸：名字 + 字节数就够了。
        return kindTag + QLatin1Char('|') + name + QLatin1Char('|')
               + QString::number(entryInfo.size());
    }
    // 目录类壁纸：拿不到稳定的体积，用入口文件名 + 目录名。
    return kindTag + QLatin1Char('|') + name + QLatin1Char('|') + dirName;
}

QJsonObject toJson(const WallpaperItem &item)
{
    return {{QStringLiteral("id"), item.id}, {QStringLiteral("title"), item.title},
            {QStringLiteral("source"), item.sourcePath}, {QStringLiteral("entry"), item.entryPath},
            {QStringLiteral("preview"), item.previewPath}, {QStringLiteral("kind"), static_cast<int>(item.kind)},
            {QStringLiteral("project"), item.project},
            {QStringLiteral("sceneProperties"), item.sceneProperties},
            {QStringLiteral("scale"), item.scale},
            {QStringLiteral("offsetX"), item.offsetX}, {QStringLiteral("offsetY"), item.offsetY},
            {QStringLiteral("playbackRate"), item.playbackRate},
            {QStringLiteral("webAudioVolume"), item.webAudioVolume},
            {QStringLiteral("webAudioMuted"), item.webAudioMuted}};
}
WallpaperItem fromJson(const QJsonObject &json)
{
    WallpaperItem item;
    item.id = json.value(QStringLiteral("id")).toString();
    item.title = json.value(QStringLiteral("title")).toString();
    item.sourcePath = json.value(QStringLiteral("source")).toString();
    item.entryPath = json.value(QStringLiteral("entry")).toString();
    item.previewPath = json.value(QStringLiteral("preview")).toString();
    item.kind = static_cast<WallpaperKind>(json.value(QStringLiteral("kind")).toInt());
    item.project = json.value(QStringLiteral("project")).toObject();
    item.sceneProperties = json.value(QStringLiteral("sceneProperties")).toObject();
    item.scale = json.value(QStringLiteral("scale")).toDouble(1.0);
    item.offsetX = json.value(QStringLiteral("offsetX")).toDouble();
    item.offsetY = json.value(QStringLiteral("offsetY")).toDouble();
    item.playbackRate = json.value(QStringLiteral("playbackRate")).toDouble(1.0);
    item.webAudioVolume = json.value(QStringLiteral("webAudioVolume")).toDouble(-1.0);
    item.webAudioMuted = json.value(QStringLiteral("webAudioMuted")).toBool(false);
    return item;
}
}

WallpaperLibrary::WallpaperLibrary(QObject *parent) : QObject(parent)
{
    load();
}

const QVector<WallpaperItem> &WallpaperLibrary::items() const { return m_items; }

bool WallpaperLibrary::containsSameContent(const WallpaperItem &item) const
{
    const QString fingerprint = contentFingerprint(item);
    for (const WallpaperItem &existing : m_items) {
        // 先比 id：同一条目的常规更新（标题/缩放等）走快路径。
        if (existing.id == item.id) return true;
        if (contentFingerprint(existing) == fingerprint) return true;
    }
    return false;
}

void WallpaperLibrary::addOrUpdate(const WallpaperItem &item)
{
    for (WallpaperItem &existing : m_items) {
        if (existing.id == item.id) { existing = item; save(); emit changed(); return; }
    }
    // 同一份壁纸换个目录再导入时 id 会变（id 是路径哈希），只靠 id 拦不住，
    // 库列表里就会出现两条一模一样的条目。这里按内容指纹再拦一道：
    // 命中就只更新来源路径，保留用户已经调过的缩放/位置/音量等设置。
    const QString fingerprint = contentFingerprint(item);
    for (WallpaperItem &existing : m_items) {
        if (contentFingerprint(existing) != fingerprint) continue;
        existing.sourcePath = item.sourcePath;
        existing.entryPath = item.entryPath;
        existing.previewPath = item.previewPath;
        save();
        emit changed();
        return;
    }
    m_items.append(item);
    save();
    emit changed();
}

void WallpaperLibrary::updatePresentation(const WallpaperItem &item)
{
    for (WallpaperItem &existing : m_items) {
        if (existing.id != item.id) continue;
        existing.scale = item.scale;
        existing.offsetX = item.offsetX;
        existing.offsetY = item.offsetY;
        existing.playbackRate = item.playbackRate;
        save();
        return;
    }
}

void WallpaperLibrary::updateWebAudio(const WallpaperItem &item)
{
    for (WallpaperItem &existing : m_items) {
        if (existing.id != item.id) continue;
        existing.webAudioVolume = item.webAudioVolume;
        existing.webAudioMuted = item.webAudioMuted;
        save();
        return;
    }
}

void WallpaperLibrary::updateSceneProperties(const WallpaperItem &item)
{
    for (WallpaperItem &existing : m_items) {
        if (existing.id != item.id) continue;
        existing.sceneProperties = item.sceneProperties;
        save();
        return;
    }
}

void WallpaperLibrary::remove(const QString &id)
{
    m_items.removeIf([&id](const WallpaperItem &item) { return item.id == id; });
    save();
    emit changed();
}

void WallpaperLibrary::load()
{
    QSettings settings;
    const QJsonDocument document = QJsonDocument::fromJson(settings.value(QStringLiteral("library/items")).toByteArray());
    for (const QJsonValue &value : document.array()) {
        const WallpaperItem item = fromJson(value.toObject());
        m_items.append(item);
    }
}

void WallpaperLibrary::save() const
{
    QJsonArray array;
    for (const WallpaperItem &item : m_items) array.append(toJson(item));
    QSettings().setValue(QStringLiteral("library/items"), QJsonDocument(array).toJson(QJsonDocument::Compact));
}
