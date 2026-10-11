#include "UpdateChecker.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

// 版本号由 CMake 的 project(DesktopCanvas VERSION ...) 注入，避免两处写死而不同步。
#ifndef DESKTOP_CANVAS_VERSION
#define DESKTOP_CANVAS_VERSION "1.2.2"
#endif

// 更新源默认指向 GitHub Releases；构建或联调时可覆盖为自建镜像地址。
#ifndef DESKTOP_CANVAS_UPDATE_API
#define DESKTOP_CANVAS_UPDATE_API GITHUB_RELEASES_API
#endif
#ifndef DESKTOP_CANVAS_UPDATE_PAGE
#define DESKTOP_CANVAS_UPDATE_PAGE GITHUB_RELEASES_LATEST_PAGE
#endif

namespace {

struct ParsedVersion {
    QList<int> numbers;
    bool preRelease = false;
};

QString stripVersionPrefix(const QString &raw)
{
    QString text = raw.trimmed();
    while (!text.isEmpty()
           && (text.at(0) == QLatin1Char('v') || text.at(0) == QLatin1Char('V'))) {
        text.remove(0, 1);
    }
    return text;
}

// 解析 "v1.2.3" / "1.2.3-beta.1"：逐段取出数字，遇到预发布后缀即停止。
ParsedVersion parseVersion(const QString &raw)
{
    const QString text = stripVersionPrefix(raw);

    ParsedVersion parsed;
    int index = 0;
    while (index < text.size()) {
        const QChar ch = text.at(index);
        if (ch.isDigit()) {
            int value = 0;
            while (index < text.size() && text.at(index).isDigit()) {
                value = value * 10 + text.at(index).digitValue();
                ++index;
            }
            parsed.numbers.append(value);
        } else if (ch == QLatin1Char('.')) {
            ++index;
        } else {
            parsed.preRelease = true;
            break;
        }
    }
    return parsed;
}

// 在 Release 附件里挑可自动安装的包：优先安装器（setup/install），其次任意 exe，
// 再次便携包 .zip（本项目发布包就是整包 zip），都没有则退回发布页。
QString pickDownloadUrl(const QJsonArray &assets, const QString &fallback)
{
    QString firstExecutable;
    QString firstArchive;
    for (const QJsonValue &value : assets) {
        const QJsonObject asset = value.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QString url = asset.value(QStringLiteral("browser_download_url")).toString();
        if (name.isEmpty() || url.isEmpty()) continue;

        const QString lowered = name.toLower();
        if (lowered.endsWith(QStringLiteral(".exe"))) {
            if (firstExecutable.isEmpty()) firstExecutable = url;
            if (lowered.contains(QStringLiteral("setup"))
                || lowered.contains(QStringLiteral("install"))) {
                return url;
            }
        } else if (lowered.endsWith(QStringLiteral(".zip")) && firstArchive.isEmpty()) {
            firstArchive = url;
        }
    }
    if (!firstExecutable.isEmpty()) return firstExecutable;
    if (!firstArchive.isEmpty()) return firstArchive;
    return fallback;
}

} // namespace

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this)) {}

QString UpdateChecker::currentVersion()
{
    return QStringLiteral(DESKTOP_CANVAS_VERSION);
}

int UpdateChecker::compareVersions(const QString &a, const QString &b)
{
    const ParsedVersion left = parseVersion(a);
    const ParsedVersion right = parseVersion(b);
    const int count = qMax(left.numbers.size(), right.numbers.size());
    for (int i = 0; i < count; ++i) {
        const int lhs = left.numbers.value(i, 0);
        const int rhs = right.numbers.value(i, 0);
        if (lhs != rhs) return lhs < rhs ? -1 : 1;
    }
    // 数字段相同：正式版高于同号预发布版本（1.2.0 > 1.2.0-beta.1）。
    if (left.preRelease != right.preRelease) return left.preRelease ? -1 : 1;
    return 0;
}

void UpdateChecker::check()
{
    QNetworkRequest request{QUrl(QString::fromLatin1(DESKTOP_CANVAS_UPDATE_API))};
    // GitHub 接口强制要求 User-Agent，缺失会直接返回 403。
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("DesktopCanvas/%1").arg(currentVersion()));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    request.setTransferTimeout(15000);

    QNetworkReply *reply = m_network->get(request);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply]() { handleGithubReply(reply); });
}

void UpdateChecker::handleGithubReply(QNetworkReply *reply)
{
    reply->deleteLater();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 404) {
        // 仓库还没有发布任何 Release：这与“已是最新”不同，交给专门的信号。
        emit noReleasePublished();
        return;
    }

    if (reply->error() != QNetworkReply::NoError) {
        // 限流（403）、被墙或超时：改走发布页跳转探测，这条路不受接口限流影响。
        probeReleasePage();
        return;
    }

    const QJsonObject release = QJsonDocument::fromJson(reply->readAll()).object();
    const QString tag = release.value(QStringLiteral("tag_name")).toString();
    if (tag.isEmpty()) {
        emit noUpdate();
        return;
    }

    UpdateInfo info;
    info.currentVersion = currentVersion();
    info.latestVersion = stripVersionPrefix(tag);
    info.releaseUrl = release.value(QStringLiteral("html_url")).toString();
    if (info.releaseUrl.isEmpty())
        info.releaseUrl = QString::fromLatin1(GITHUB_RELEASES_LATEST_PAGE);
    info.downloadUrl = pickDownloadUrl(release.value(QStringLiteral("assets")).toArray(),
                                       info.releaseUrl);
    info.changelog = release.value(QStringLiteral("body")).toString();
    info.hasUpdate = compareVersions(info.latestVersion, info.currentVersion) > 0;

    if (info.hasUpdate)
        emit updateAvailable(info);
    else
        emit noUpdate();
}

// 用 HEAD 请求 github.com/<repo>/releases/latest：GitHub 会重定向到
// /releases/tag/<tag>，跳转后的地址即最新版本；没有任何 Release 时返回 404。
// 这条路径不消耗 REST 接口配额，作为限流/不可达时的兜底。
void UpdateChecker::probeReleasePage()
{
    QNetworkRequest request{QUrl(QString::fromLatin1(DESKTOP_CANVAS_UPDATE_PAGE))};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("DesktopCanvas/%1").arg(currentVersion()));
    request.setTransferTimeout(15000);

    QNetworkReply *reply = m_network->head(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 404) {
            emit noReleasePublished();
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            emit checkFailed(reply->errorString());
            return;
        }

        const QString marker = QStringLiteral("/releases/tag/");
        const QString path = reply->url().path();
        const int index = path.indexOf(marker);
        if (index < 0) {
            emit noUpdate();
            return;
        }

        UpdateInfo info;
        info.currentVersion = currentVersion();
        info.latestVersion = stripVersionPrefix(
            QUrl::fromPercentEncoding(path.mid(index + marker.size()).toUtf8()));
        info.releaseUrl = reply->url().toString();
        info.downloadUrl = info.releaseUrl;
        info.hasUpdate = compareVersions(info.latestVersion, info.currentVersion) > 0;

        if (info.hasUpdate)
            emit updateAvailable(info);
        else
            emit noUpdate();
    });
}
