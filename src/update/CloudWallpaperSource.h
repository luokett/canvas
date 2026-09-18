#pragma once

#include <QObject>
#include <QNetworkAccessManager>
#include <QVector>
#include <QJsonObject>
#include <QJsonArray>

struct CloudWallpaperItem {
    QString id;
    QString title;
    QString previewUrl;
    QString downloadUrl;
    qint64 size = 0;
    QStringList tags;

    static CloudWallpaperItem fromJson(const QJsonObject &obj) {
        CloudWallpaperItem item;
        item.id = obj["id"].toString();
        item.title = obj["title"].toString();
        item.previewUrl = obj["previewUrl"].toString();
        item.downloadUrl = obj["downloadUrl"].toString();
        item.size = obj["size"].toInteger();
        for (const auto &t : obj["tags"].toArray())
            item.tags << t.toString();
        return item;
    }
};

class CloudWallpaperSource : public QObject {
    Q_OBJECT
public:
    explicit CloudWallpaperSource(QObject *parent = nullptr);
    void fetchList();
    void download(const CloudWallpaperItem &item, const QString &saveDir);

signals:
    void listReady(const QVector<CloudWallpaperItem> &items);
    void downloadProgress(qint64 received, qint64 total);
    void downloadComplete(const QString &localPath);
    void downloadFailed(const QString &error);

private:
    QNetworkAccessManager *m_network;
    static constexpr const char *API_ENDPOINT =
        "https://api.desktopcanvas.app/api/wallpapers";
};
