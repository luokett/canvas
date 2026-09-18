#include "CloudWallpaperSource.h"
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QFileInfo>
#include <QDir>

CloudWallpaperSource::CloudWallpaperSource(QObject *parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this)) {}

void CloudWallpaperSource::fetchList()
{
    QNetworkRequest req{QUrl(API_ENDPOINT)};
    auto *reply = m_network->get(req);

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit downloadFailed(reply->errorString());
            return;
        }
        const auto doc = QJsonDocument::fromJson(reply->readAll());
        const auto arr = doc.object()["wallpapers"].toArray();

        QVector<CloudWallpaperItem> items;
        for (const auto &v : arr)
            items << CloudWallpaperItem::fromJson(v.toObject());

        emit listReady(items);
    });
}

void CloudWallpaperSource::download(const CloudWallpaperItem &item,
                                     const QString &saveDir)
{
    const QString fileName = item.id + ".zip";
    const QString filePath = QDir(saveDir).absoluteFilePath(fileName);

    auto *file = new QFile(filePath, this);
    if (!file->open(QIODevice::WriteOnly)) {
        emit downloadFailed(
            QStringLiteral("Cannot write to %1").arg(filePath));
        delete file;
        return;
    }

    QNetworkRequest req(QUrl(item.downloadUrl));
    auto *reply = m_network->get(req);

    connect(reply, &QNetworkReply::readyRead, this, [reply, file]() {
        file->write(reply->readAll());
    });
    connect(reply, &QNetworkReply::downloadProgress, this,
            [this](qint64 received, qint64 total) {
                emit downloadProgress(received, total);
            });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, file, filePath]() {
                file->close();
                reply->deleteLater();
                file->deleteLater();

                if (reply->error() != QNetworkReply::NoError) {
                    QFile::remove(filePath);
                    emit downloadFailed(reply->errorString());
                    return;
                }
                emit downloadComplete(filePath);
            });
}
