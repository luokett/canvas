#include "WallpaperImporter.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QTextStream output(stdout);
    QTextStream error(stderr);

    if (app.arguments().size() != 2) {
        error << "Usage: importer_smoke_test <wallpaper-path>\n";
        return 2;
    }

    QString importError;
    const WallpaperItem item = WallpaperImporter::importPath(app.arguments().at(1), &importError);
    if (item.id.isEmpty()) {
        error << "IMPORT_FAILED: " << importError << '\n';
        return 1;
    }

    output << "KIND=" << wallpaperKindName(item.kind) << '\n';
    output << "ENTRY=" << item.entryPath << '\n';
    output << "ENTRY_EXISTS=" << QFileInfo::exists(item.entryPath) << '\n';
    return QFileInfo::exists(item.entryPath) ? 0 : 1;
}
