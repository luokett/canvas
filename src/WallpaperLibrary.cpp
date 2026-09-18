#include "WallpaperLibrary.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>

namespace {
QJsonObject toJson(const WallpaperItem &item)
{
    return {{QStringLiteral("id"), item.id}, {QStringLiteral("title"), item.title},
            {QStringLiteral("source"), item.sourcePath}, {QStringLiteral("entry"), item.entryPath},
            {QStringLiteral("preview"), item.previewPath}, {QStringLiteral("kind"), static_cast<int>(item.kind)},
            {QStringLiteral("project"), item.project}, {QStringLiteral("scale"), item.scale},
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

void WallpaperLibrary::addOrUpdate(const WallpaperItem &item)
{
    for (WallpaperItem &existing : m_items) {
        if (existing.id == item.id) { existing = item; save(); emit changed(); return; }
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
        if (item.kind == WallpaperKind::Scene) continue;
        m_items.append(item);
    }
}

void WallpaperLibrary::save() const
{
    QJsonArray array;
    for (const WallpaperItem &item : m_items) array.append(toJson(item));
    QSettings().setValue(QStringLiteral("library/items"), QJsonDocument(array).toJson(QJsonDocument::Compact));
}
