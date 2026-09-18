#pragma once

#include "WallpaperTypes.h"

class WallpaperImporter {
public:
    static WallpaperItem importPath(const QString &path, QString *error = nullptr);
    static bool isSupportedFile(const QString &path);

private:
    static WallpaperItem importDirectory(const QString &directory, QString *error);
    static WallpaperItem importProjectDirectory(const QString &directory, QString *error);
    static WallpaperItem importPlainFile(const QString &path, QString *error);
};
