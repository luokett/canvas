#pragma once

#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;
class QFile;
class QUrl;
class QProcess;

class WorkshopDownloadService final : public QObject {
    Q_OBJECT
public:
    explicit WorkshopDownloadService(QObject *parent = nullptr);

    void downloadPublishedFile(const QString &input);
    void downloadUrl(const QString &input);
    void downloadMoewallsPage(const QString &pageUrl);

    static QString publishedFileIdFromInput(const QString &input);

signals:
    void progress(qint64 received, qint64 total);
    void completed(const QString &path);
    void failed(const QString &message);

private:
    void startFileDownload(const QUrl &url, const QString &fileName,
                           const QString &publishedFileId);
    void startUrlDownload(const QUrl &url);
    void startMoewallsPageRequest(const QUrl &pageUrl);
    void startSteamCmdDownload(const QString &publishedFileId);
    QString findSteamCmd() const;

    QNetworkAccessManager *m_network = nullptr;
    QNetworkReply *m_reply = nullptr;
    QFile *m_file = nullptr;
    QProcess *m_steamCmd = nullptr;
    QString m_downloadPath;
};
