#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>

class QNetworkReply;

// 更新检查结果，字段来自 GitHub Releases 响应。
struct UpdateInfo {
    bool hasUpdate = false;
    QString currentVersion;  // 当前运行版本
    QString latestVersion;   // 远端最新版本（已去掉 tag 的 v 前缀）
    QString downloadUrl;     // 安装包直链；Release 没有附件时退回发布页
    QString releaseUrl;      // GitHub 发布页
    QString changelog;       // 发布说明（Markdown）
};

class UpdateChecker : public QObject {
    Q_OBJECT
public:
    explicit UpdateChecker(QObject *parent = nullptr);

    // 当前构建版本，来自 CMake 注入的 DESKTOP_CANVAS_VERSION。
    static QString currentVersion();
    // 语义化版本比较：a 比 b 新返回正数，旧返回负数，相同返回 0。
    // 支持 "v1.2.3"、"1.2"、"1.2.0-beta.1" 等写法。
    static int compareVersions(const QString &a, const QString &b);

    // 发起一次检查，结果通过 updateAvailable / noUpdate / checkFailed 返回。
    void check();

signals:
    void updateAvailable(const UpdateInfo &info);
    void noUpdate();
    // 仓库还没有任何 Release（接口返回 404）。它与“已是最新版”是两回事，
    // 不能粗暴地说成“已是最新”。
    void noReleasePublished();
    void checkFailed(const QString &error);

private:
    void handleGithubReply(QNetworkReply *reply);
    // GitHub REST 接口对未认证请求限流（60 次/小时/IP），限流或不可达时改走发布页探测。
    void probeReleasePage();

    QNetworkAccessManager *m_network = nullptr;

    // 更新源：默认指向发布仓库 luokett/canvas_release 的 GitHub Releases。
    // 仓库在 CMake 里由 DESKTOP_CANVAS_RELEASE_REPO（owner/name）配置；下面的常量
    // 仅作为不经 CMake 编译时的兜底。
    static constexpr const char *GITHUB_RELEASES_API =
        "https://api.github.com/repos/luokett/canvas_release/releases/latest";
    static constexpr const char *GITHUB_RELEASES_LATEST_PAGE =
        "https://github.com/luokett/canvas_release/releases/latest";
};
