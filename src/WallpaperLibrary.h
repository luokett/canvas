#pragma once

#include "WallpaperTypes.h"

#include <QObject>
#include <QVector>

class WallpaperLibrary : public QObject {
    Q_OBJECT
public:
    explicit WallpaperLibrary(QObject *parent = nullptr);
    const QVector<WallpaperItem> &items() const;
    void addOrUpdate(const WallpaperItem &item);
    // 库里是否已有"同一个壁纸"（按内容判据，不看路径）。
    // 用于拦截"同一个文件换个目录再导入"造成的重复条目。
    bool containsSameContent(const WallpaperItem &item) const;
    void updatePresentation(const WallpaperItem &item);
    void updateWebAudio(const WallpaperItem &item);
    // 场景壁纸：更新用户属性覆盖值。
    void updateSceneProperties(const WallpaperItem &item);
    void remove(const QString &id);

signals:
    void changed();

private:
    void load();
    void save() const;
    QVector<WallpaperItem> m_items;
};
