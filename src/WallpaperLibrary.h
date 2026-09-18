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
    void updatePresentation(const WallpaperItem &item);
    void updateWebAudio(const WallpaperItem &item);
    void remove(const QString &id);

signals:
    void changed();

private:
    void load();
    void save() const;
    QVector<WallpaperItem> m_items;
};
