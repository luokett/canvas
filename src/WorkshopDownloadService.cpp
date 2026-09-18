#include "WorkshopDownloadService.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>

namespace {
constexpr qint64 kMaximumDownloadBytes = 2LL * 1024LL * 1024LL * 1024LL;

bool isPublishedFileId(const QString &value)
{
    if (value.isEmpty() || value.size() > 20) return false;
    for (const QChar character : value) {
        if (!character.isDigit()) return false;
    }
    return true;
}

QString extractPublishedFileId(const QString &input)
{
    const QString value = input.trimmed();
    if (isPublishedFileId(value)) return value;
    const QUrl url = QUrl::fromUserInput(value);
    if (!url.isValid()) return {};
    const QString id = QUrlQuery(url).queryItemValue(QStringLiteral("id"));
    return isPublishedFileId(id) ? id : QString();
}

QString safeFileName(const QString &name, const QString &fallback)
{
    QString fileName = QFileInfo(name).fileName();
    if (fileName.isEmpty()) fileName = fallback;
    fileName.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    return fileName;
}

QString fileNameFromUrl(const QUrl &url)
{
    const QString pathName = QFileInfo(url.path()).fileName();
    return pathName.isEmpty() ? QStringLiteral("wallpaper-download.bin") : pathName;
}

QString suffixForContentType(const QByteArray &contentType)
{
    const QByteArray type = contentType.split(';').first().trimmed().toLower();
    if (type == "image/jpeg") return QStringLiteral("jpg");
    if (type == "image/png") return QStringLiteral("png");
    if (type == "image/webp") return QStringLiteral("webp");
    if (type == "image/gif") return QStringLiteral("gif");
    if (type == "video/mp4") return QStringLiteral("mp4");
    if (type == "video/webm") return QStringLiteral("webm");
    if (type == "video/quicktime") return QStringLiteral("mov");
    return {};
}

QString fileNameFromContentDisposition(const QByteArray &header)
{
    const QString value = QString::fromLatin1(header);
    const QRegularExpression expression(
        QStringLiteral("filename\\*?=(?:UTF-8''|\\\")?([^;\\\"]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = expression.match(value);
    return match.hasMatch() ? QUrl::fromPercentEncoding(match.captured(1).toUtf8()) : QString();
}

bool isMoewallsHost(const QString &host)
{
    const QString normalized = host.trimmed().toLower();
    return normalized == QStringLiteral("moewalls.com")
        || normalized == QStringLiteral("www.moewalls.com");
}
}

WorkshopDownloadService::WorkshopDownloadService(QObject *parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this))
{
}

QString WorkshopDownloadService::publishedFileIdFromInput(const QString &input)
{
    return extractPublishedFileId(input);
}

void WorkshopDownloadService::downloadUrl(const QString &input)
{
    if (m_reply || m_steamCmd) {
        emit failed(QStringLiteral("已有壁纸下载正在进行。"));
        return;
    }

    const QUrl url = QUrl::fromUserInput(input.trimmed());
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0
        || url.host().isEmpty()) {
        emit failed(QStringLiteral("请输入 HTTPS 直链，而不是网页地址。"));
        return;
    }
    startUrlDownload(url);
}

void WorkshopDownloadService::downloadMoewallsPage(const QString &pageUrl)
{
    if (m_reply || m_steamCmd) {
        emit failed(QStringLiteral("已有壁纸下载正在进行。"));
        return;
    }

    const QUrl url = QUrl::fromUserInput(pageUrl.trimmed());
    if (!isMoewallsHost(url.host())) {
        emit failed(QStringLiteral("当前页面不是 Moewalls 壁纸详情页。"));
        return;
    }
    startMoewallsPageRequest(url);
}

void WorkshopDownloadService::downloadPublishedFile(const QString &input)
{
    if (m_reply || m_steamCmd) {
        emit failed(QStringLiteral("已有 Steam Workshop 下载正在进行。"));
        return;
    }
    const QString publishedFileId = extractPublishedFileId(input);
    if (publishedFileId.isEmpty()) {
        emit failed(QStringLiteral("Workshop ID 必须是数字。"));
        return;
    }

    QNetworkRequest request(QUrl(QStringLiteral("https://api.steampowered.com/ISteamRemoteStorage/GetPublishedFileDetails/v1/")));
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      QStringLiteral("application/x-www-form-urlencoded"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("itemcount"), QStringLiteral("1"));
    query.addQueryItem(QStringLiteral("publishedfileids[0]"), publishedFileId);
    m_reply = m_network->post(request, query.toString(QUrl::FullyEncoded).toUtf8());
    connect(m_reply, &QNetworkReply::finished, this, [this, publishedFileId] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray payload = reply->readAll();
        const auto finish = [reply] { reply->deleteLater(); };
        if (reply->error() != QNetworkReply::NoError) {
            emit failed(QStringLiteral("无法查询 Workshop 项目：%1").arg(reply->errorString()));
            finish();
            return;
        }
        QJsonParseError parseError;
        const QJsonObject root = QJsonDocument::fromJson(payload, &parseError).object();
        if (parseError.error != QJsonParseError::NoError) {
            emit failed(QStringLiteral("Steam 返回了无效的 Workshop 数据。"));
            finish();
            return;
        }
        const QJsonArray details = root.value(QStringLiteral("response"))
                                       .toObject().value(QStringLiteral("publishedfiledetails")).toArray();
        if (details.isEmpty()) {
            emit failed(QStringLiteral("没有找到这个 Workshop 项目。"));
            finish();
            return;
        }
        const QJsonObject item = details.first().toObject();
        const QString fileUrl = item.value(QStringLiteral("file_url")).toString();
        const QUrl downloadUrl(fileUrl);
        if (fileUrl.isEmpty() || !downloadUrl.isValid()
            || downloadUrl.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
            startSteamCmdDownload(publishedFileId);
            finish();
            return;
        }
        if (fileUrl.isEmpty() || !downloadUrl.isValid()
            || downloadUrl.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
            emit failed(QStringLiteral("该项目没有公开下载地址，可能需要 Steam 授权或属于场景壁纸。"));
            finish();
            return;
        }
        startFileDownload(downloadUrl, item.value(QStringLiteral("filename")).toString(), publishedFileId);
        finish();
    });
}

QString WorkshopDownloadService::findSteamCmd() const
{
    QStringList candidates = {
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("steamcmd/steamcmd.exe")),
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("steamcmd.exe")),
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("steamcmd/steamcmd.exe")),
        QStandardPaths::findExecutable(QStringLiteral("steamcmd.exe")),
        QStandardPaths::findExecutable(QStringLiteral("steamcmd"))
    };
#ifdef Q_OS_WIN
    candidates.append(QStringLiteral("C:/SteamCMD/steamcmd.exe"));
    candidates.append(QStringLiteral("C:/Program Files (x86)/Steam/steamcmd.exe"));
#endif
    for (const QString &candidate : candidates) {
        if (!candidate.isEmpty() && QFileInfo::exists(candidate)) return QFileInfo(candidate).absoluteFilePath();
    }
    return {};
}

void WorkshopDownloadService::startSteamCmdDownload(const QString &publishedFileId)
{
    const QString steamCmd = findSteamCmd();
    if (steamCmd.isEmpty()) {
        emit failed(QStringLiteral(
            "Steam has no direct file URL for this item. Put steamcmd.exe in the application's steamcmd folder and retry."));
        return;
    }

    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/workshop/") + publishedFileId;
    if (!QDir().mkpath(root)) {
        emit failed(QStringLiteral("Unable to create the Workshop download directory."));
        return;
    }

    m_steamCmd = new QProcess(this);
    m_steamCmd->setProgram(steamCmd);
    m_steamCmd->setWorkingDirectory(QFileInfo(steamCmd).absolutePath());
    m_steamCmd->setArguments({
        QStringLiteral("+force_install_dir"), root,
        QStringLiteral("+login"), QStringLiteral("anonymous"),
        QStringLiteral("+workshop_download_item"), QStringLiteral("431960"), publishedFileId,
        QStringLiteral("+quit")
    });
    QProcess *process = m_steamCmd;
    connect(process, &QProcess::finished, this,
            [this, process, root, publishedFileId](int exitCode, QProcess::ExitStatus exitStatus) {
        const QByteArray output = process->readAllStandardOutput() + process->readAllStandardError();
        const QString contentPath = QDir(root).filePath(
            QStringLiteral("steamapps/workshop/content/431960/%1").arg(publishedFileId));
        m_steamCmd = nullptr;
        if (exitStatus != QProcess::NormalExit || exitCode != 0
            || !QFileInfo(contentPath).isDir()) {
            const QString detail = QString::fromLocal8Bit(output).trimmed();
            emit failed(detail.isEmpty()
                            ? QStringLiteral("SteamCMD could not download this item. It may require Steam authorization or Wallpaper Engine ownership.")
                            : QStringLiteral("SteamCMD could not download this item: %1").arg(detail.right(600)));
        } else {
            emit completed(contentPath);
        }
        process->deleteLater();
    });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            emit failed(QStringLiteral("SteamCMD could not be started."));
        }
    });
    process->start();
}

void WorkshopDownloadService::startFileDownload(const QUrl &url, const QString &fileName,
                                                const QString &publishedFileId)
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/workshop/") + publishedFileId;
    if (!QDir().mkpath(root)) {
        emit failed(QStringLiteral("无法创建 Workshop 下载目录。"));
        return;
    }

    const QString name = safeFileName(fileName, QStringLiteral("workshop-%1.bin").arg(publishedFileId));
    m_downloadPath = QDir(root).filePath(name);
    const QString temporaryPath = m_downloadPath + QStringLiteral(".part");
    delete m_file;
    m_file = new QFile(temporaryPath, this);
    if (!m_file->open(QIODevice::WriteOnly)) {
        emit failed(QStringLiteral("无法创建下载文件：%1").arg(m_file->errorString()));
        m_file->deleteLater();
        m_file = nullptr;
        return;
    }

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_network->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (!m_reply || !m_file) return;
        if (m_file->size() + m_reply->bytesAvailable() > kMaximumDownloadBytes) {
            m_reply->abort();
            return;
        }
        m_file->write(m_reply->readAll());
    });
    connect(m_reply, &QNetworkReply::downloadProgress, this, &WorkshopDownloadService::progress);
    connect(m_reply, &QNetworkReply::finished, this, [this, temporaryPath] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        if (m_file) {
            m_file->write(reply->readAll());
            m_file->flush();
            m_file->close();
        }
        const bool ok = reply->error() == QNetworkReply::NoError
            && m_file && QFileInfo(temporaryPath).size() <= kMaximumDownloadBytes;
        if (ok) {
            QFile::remove(m_downloadPath);
            if (!QFile::rename(temporaryPath, m_downloadPath)) {
                emit failed(QStringLiteral("无法完成 Workshop 文件保存。"));
            } else {
                emit completed(m_downloadPath);
            }
        } else {
            QFile::remove(temporaryPath);
            emit failed(reply->error() == QNetworkReply::NoError
                            ? QStringLiteral("Workshop file exceeds the 2 GB safety limit.")
                            : QStringLiteral("Workshop 文件下载失败：%1").arg(reply->errorString()));
        }
        if (m_file) {
            m_file->deleteLater();
            m_file = nullptr;
        }
        reply->deleteLater();
    });
}

void WorkshopDownloadService::startUrlDownload(const QUrl &url)
{
    const QString key = QString::fromLatin1(
        QCryptographicHash::hash(url.toString(QUrl::FullyEncoded).toUtf8(),
                                 QCryptographicHash::Sha256).toHex().left(16));
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/wallpaper-sources/") + key;
    if (!QDir().mkpath(root)) {
        emit failed(QStringLiteral("无法创建壁纸来源下载目录。"));
        return;
    }

    const QString suggestedName = safeFileName(fileNameFromUrl(url),
                                                QStringLiteral("wallpaper-%1.bin").arg(key));
    m_downloadPath = QDir(root).filePath(suggestedName);
    const QString temporaryPath = m_downloadPath + QStringLiteral(".part");
    delete m_file;
    m_file = new QFile(temporaryPath, this);
    if (!m_file->open(QIODevice::WriteOnly)) {
        emit failed(QStringLiteral("无法创建壁纸下载文件：%1").arg(m_file->errorString()));
        m_file->deleteLater();
        m_file = nullptr;
        return;
    }

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    m_reply = m_network->get(request);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (!m_reply || !m_file) return;
        if (m_file->size() + m_reply->bytesAvailable() > kMaximumDownloadBytes) {
            m_reply->abort();
            return;
        }
        m_file->write(m_reply->readAll());
    });
    connect(m_reply, &QNetworkReply::downloadProgress, this, &WorkshopDownloadService::progress);
    connect(m_reply, &QNetworkReply::finished, this, [this, temporaryPath] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        if (m_file) {
            m_file->write(reply->readAll());
            m_file->flush();
            m_file->close();
        }

        const QByteArray contentType = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
        const QString dispositionName = fileNameFromContentDisposition(
            reply->rawHeader("Content-Disposition"));
        if (!dispositionName.isEmpty()) {
            m_downloadPath = QDir(QFileInfo(m_downloadPath).absolutePath())
                .filePath(safeFileName(dispositionName,
                                        QFileInfo(m_downloadPath).fileName()));
        }
        const bool looksLikeHtml = contentType.toLower().startsWith("text/html");
        if (!looksLikeHtml && m_downloadPath.endsWith(QStringLiteral(".bin"), Qt::CaseInsensitive)) {
            const QString suffix = suffixForContentType(contentType);
            if (!suffix.isEmpty()) {
                m_downloadPath = QDir(QFileInfo(m_downloadPath).absolutePath())
                    .filePath(QStringLiteral("wallpaper-%1.%2")
                                  .arg(QFileInfo(m_downloadPath).baseName(), suffix));
            }
        }
        const bool ok = reply->error() == QNetworkReply::NoError
            && m_file && QFileInfo(temporaryPath).size() <= kMaximumDownloadBytes
            && !looksLikeHtml && QFileInfo(temporaryPath).size() > 0;
        if (ok) {
            QFile::remove(m_downloadPath);
            if (!QFile::rename(temporaryPath, m_downloadPath)) {
                emit failed(QStringLiteral("无法完成壁纸文件保存。"));
            } else {
                emit completed(m_downloadPath);
            }
        } else {
            QFile::remove(temporaryPath);
            emit failed(looksLikeHtml
                            ? QStringLiteral("这个地址返回的是网页，不是壁纸文件。请复制图片或视频直链。")
                            : (reply->error() == QNetworkReply::NoError
                                   ? QStringLiteral("壁纸文件为空或超过 2 GB 安全限制。")
                                   : QStringLiteral("壁纸直链下载失败：%1").arg(reply->errorString())));
        }
        if (m_file) {
            m_file->deleteLater();
            m_file = nullptr;
        }
        reply->deleteLater();
    });
}

void WorkshopDownloadService::startMoewallsPageRequest(const QUrl &pageUrl)
{
    QNetworkRequest request(pageUrl);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                                     "AppleWebKit/537.36 Chrome/120 Safari/537.36"));
    m_reply = m_network->get(request);
    connect(m_reply, &QNetworkReply::finished, this, [this, pageUrl] {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        const QByteArray html = reply->readAll();
        const auto finish = [reply] { reply->deleteLater(); };
        if (reply->error() != QNetworkReply::NoError) {
            emit failed(QStringLiteral("无法读取 Moewalls 页面：%1").arg(reply->errorString()));
            finish();
            return;
        }

        const QRegularExpression expression(
            QStringLiteral("<a[^>]*id=[\\\"']moe-download[\\\"'][^>]*data-url\\s*="
                           "[\\\"']([^\\\"']+)[\\\"']"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch match = expression.match(QString::fromUtf8(html));
        if (!match.hasMatch()) {
            emit failed(QStringLiteral(
                "这个 Moewalls 页面没有找到可用的下载按钮，请打开具体壁纸详情页。"));
            finish();
            return;
        }

        QUrl downloadUrl(QStringLiteral("https://go.moewalls.com/download.php"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("video"),
                           QUrl::fromPercentEncoding(match.captured(1).toUtf8()));
        downloadUrl.setQuery(query);
        finish();
        startUrlDownload(downloadUrl);
    });
}
