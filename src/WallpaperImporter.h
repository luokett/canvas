#pragma once

#include "WallpaperTypes.h"

class WallpaperImporter {
public:
    static WallpaperItem importPath(const QString &path, QString *error = nullptr);
    // 视频没有自带封面时抽一帧存到缓存目录（列表左边的小预览窗口用）。
    // 已有缓存就直接返回。抽不到返回空。
    static QString videoThumbnail(const QString &videoPath, const QString &id);
    static bool isSupportedFile(const QString &path);

private:
    static WallpaperItem importDirectory(const QString &directory, QString *error);
    static WallpaperItem importProjectDirectory(const QString &directory, QString *error);
    static WallpaperItem importPlainFile(const QString &path, QString *error);
};
