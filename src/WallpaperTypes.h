#pragma once

#include <QString>
#include <QJsonObject>

enum class WallpaperKind {
    Image,
    Video,
    Scene,
    Web,
    ProjectPreview,
    Unsupported
};

struct WallpaperItem {
    QString id;
    QString title;
    QString sourcePath;
    QString entryPath;
    QString previewPath;
    WallpaperKind kind = WallpaperKind::Unsupported;
    QJsonObject project;
    // 场景壁纸的用户属性覆盖值（键=属性名，值=标量）。未设过的属性不出现。
    QJsonObject sceneProperties;
    qreal scale = 1.0;
    qreal offsetX = 0.0;
    qreal offsetY = 0.0;
    qreal playbackRate = 1.0;
    qreal webAudioVolume = -1.0;
    bool webAudioMuted = false;
};

inline QString wallpaperKindName(WallpaperKind kind)
{
    switch (kind) {
    case WallpaperKind::Image: return QStringLiteral("图片");
    case WallpaperKind::Video: return QStringLiteral("视频");
    case WallpaperKind::Scene: return QStringLiteral("Wallpaper Engine 场景");
    case WallpaperKind::Web: return QStringLiteral("网页壁纸");
    case WallpaperKind::ProjectPreview: return QStringLiteral("Wallpaper Engine 项目预览");
    default: return QStringLiteral("不支持");
    }
}
