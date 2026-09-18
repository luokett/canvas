// UpdateChecker 的离线冒烟测试：用本地 stub HTTP 服务驱动真实的检查逻辑，
// 不依赖 GitHub（线上 REST 接口对未认证请求限流 60 次/小时/IP）。
// 构建时通过 DESKTOP_CANVAS_UPDATE_API / DESKTOP_CANVAS_UPDATE_PAGE
// 把更新源指向本进程内的 stub 服务。

#include "update/UpdateChecker.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QHostAddress>
#include <QList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <functional>

namespace {

constexpr quint16 kStubPort = 18087;

struct StubResponse {
    int status = 200;
    QByteArray reason = "OK";
    QByteArray contentType = "application/json";
    QByteArray body;
    QByteArray location;  // 非空则返回 302 并带上 Location
};

// 极简 HTTP 服务：只解析请求行，按路径返回预置响应，响应后立即断开。
class StubServer
{
public:
    using Handler = std::function<StubResponse(const QString &path)>;

    bool start(quint16 port)
    {
        if (!m_server.listen(QHostAddress::LocalHost, port)) return false;
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this]() {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() {
                    if (socket->property("answered").toBool()) return;
                    socket->setProperty("answered", true);

                    const QByteArray request = socket->readAll();
                    const int lineEnd = request.indexOf("\r\n");
                    const QList<QByteArray> requestLine =
                        request.left(lineEnd < 0 ? request.size() : lineEnd).split(' ');
                    const bool isHead = requestLine.value(0) == "HEAD";
                    const QString path =
                        QUrl(QString::fromUtf8(requestLine.value(1))).path();

                    const StubResponse response = m_handler ? m_handler(path) : StubResponse{};
                    QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status)
                        + " " + response.reason + "\r\n";
                    if (response.status == 302)
                        head += "Location: " + response.location + "\r\n";
                    head += "Content-Type: " + response.contentType + "\r\n";
                    head += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
                    head += "Connection: close\r\n\r\n";

                    socket->write(head);
                    if (!isHead) socket->write(response.body);
                    socket->flush();
                    socket->disconnectFromHost();
                });
                QObject::connect(socket, &QTcpSocket::disconnected, socket,
                                 &QObject::deleteLater);
            }
        });
        return true;
    }

    void setHandler(Handler handler) { m_handler = std::move(handler); }

private:
    QTcpServer m_server;
    Handler m_handler;
};

struct Outcome {
    enum Kind { None, Update, NoUpdate, Failed };
    Kind kind = None;
    UpdateInfo info;
    QString error;
};

Outcome runCheck(UpdateChecker &checker)
{
    Outcome outcome;
    QEventLoop loop;
    const auto onUpdate = QObject::connect(&checker, &UpdateChecker::updateAvailable,
        [&](const UpdateInfo &info) {
            outcome.kind = Outcome::Update;
            outcome.info = info;
            loop.quit();
        });
    const auto onNoUpdate = QObject::connect(&checker, &UpdateChecker::noUpdate,
        [&]() { outcome.kind = Outcome::NoUpdate; loop.quit(); });
    const auto onFailed = QObject::connect(&checker, &UpdateChecker::checkFailed,
        [&](const QString &error) {
            outcome.kind = Outcome::Failed;
            outcome.error = error;
            loop.quit();
        });

    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    checker.check();
    loop.exec();

    QObject::disconnect(onUpdate);
    QObject::disconnect(onNoUpdate);
    QObject::disconnect(onFailed);
    return outcome;
}

QTextStream &out()
{
    static QTextStream stream(stdout);
    return stream;
}

int g_failures = 0;

void check(bool condition, const QString &label)
{
    out() << (condition ? "PASS  " : "FAIL  ") << label << '\n';
    out().flush();
    if (!condition) ++g_failures;
}

// 形如 GitHub `/releases/latest` 的响应体。
QByteArray releaseJson(const QString &tag)
{
    return QByteArray(R"({
  "tag_name": "@TAG@",
  "name": "Desktop Canvas release",
  "html_url": "https://github.com/luokett/canvas/releases/tag/@TAG@",
  "body": "# 更新内容\n\n- 修复桌面宿主偶发闪退\n- 新增壁纸预览",
  "assets": [
    { "name": "DesktopCanvas-Setup-0.2.0.exe",
      "browser_download_url": "https://example.test/DesktopCanvas-Setup-0.2.0.exe" },
    { "name": "source.zip",
      "browser_download_url": "https://example.test/source.zip" }
  ]
})").replace("@TAG@", tag.toUtf8());
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);

    // 版本比较：升级 / 相同 / 回退 / 预发布 / 位数不对齐。
    check(UpdateChecker::compareVersions("1.2.3", "1.2.2") > 0, "compare 1.2.3 > 1.2.2");
    check(UpdateChecker::compareVersions("v1.0.0", "1.0.0") == 0, "compare v1.0.0 == 1.0.0");
    check(UpdateChecker::compareVersions("1.10.0", "1.9.9") > 0, "compare 1.10.0 > 1.9.9");
    check(UpdateChecker::compareVersions("1.2", "1.2.0") == 0, "compare 1.2 == 1.2.0");
    check(UpdateChecker::compareVersions("1.2.0-beta.1", "1.2.0") < 0,
          "compare 1.2.0-beta.1 < 1.2.0");
    check(UpdateChecker::currentVersion() == QLatin1String("0.1.0"), "currentVersion = 0.1.0");

    StubServer server;
    if (!server.start(kStubPort)) {
        out() << "FAIL  stub server 无法监听 127.0.0.1:" << kStubPort << '\n';
        out().flush();
        return 1;
    }

    UpdateChecker checker;
    StubResponse apiResponse;
    StubResponse pageResponse;

    server.setHandler([&](const QString &path) -> StubResponse {
        if (path == QLatin1String("/release.json")) return apiResponse;
        if (path == QLatin1String("/releases/latest")) return pageResponse;
        if (path.startsWith(QLatin1String("/releases/tag/"))) return {};
        return {404, "Not Found", "text/plain", "not found", {}};
    });

    // 1) 接口返回合法 JSON 且远端版本更高 -> 提示更新，并带出安装包与更新说明。
    apiResponse = {200, "OK", "application/json", releaseJson("v0.2.0"), {}};
    pageResponse = {404, "Not Found", "text/plain", "", {}};
    Outcome outcome = runCheck(checker);
    check(outcome.kind == Outcome::Update, "json: 有新版本时发出 updateAvailable");
    check(outcome.info.latestVersion == QLatin1String("0.2.0"), "json: latestVersion 去掉 v 前缀");
    check(outcome.info.currentVersion == QLatin1String("0.1.0"), "json: currentVersion 为构建版本");
    check(outcome.info.downloadUrl.endsWith(QLatin1String("DesktopCanvas-Setup-0.2.0.exe")),
          "json: 优先取安装包资产作为下载地址");
    check(outcome.info.changelog.contains(QStringLiteral("修复桌面宿主偶发闪退")),
          "json: 带出发布说明");

    // 2) 远端版本不高于本地 -> 不提示更新。
    apiResponse = {200, "OK", "application/json", releaseJson("v0.1.0"), {}};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::NoUpdate, "json: 版本相同不提示更新");

    apiResponse = {200, "OK", "application/json", releaseJson("v0.0.9"), {}};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::NoUpdate, "json: 远端版本更低不提示更新");

    // 3) 仓库还没有任何 Release -> 404 视为暂无更新。
    apiResponse = {404, "Not Found", "text/plain", "", {}};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::NoUpdate, "json: 404 视为暂无更新");

    // 4) REST 接口限流/失败时改走发布页跳转探测。
    apiResponse = {403, "Forbidden", "application/json", R"({"message":"rate limit"})", {}};
    pageResponse = {404, "Not Found", "text/plain", "", {}};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::NoUpdate, "probe: 接口 403 且发布页 404 时视为暂无更新");

    pageResponse = {302, "Found", "text/plain", {},
                    QStringLiteral("http://127.0.0.1:%1/releases/tag/v0.3.0")
                        .arg(kStubPort).toUtf8()};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::Update, "probe: 403 时回退发布页并识别出新版本");
    check(outcome.info.latestVersion == QLatin1String("0.3.0"), "probe: 从跳转地址解析 tag");
    check(outcome.info.releaseUrl.endsWith(QLatin1String("/releases/tag/v0.3.0")),
          "probe: 发布页地址作为下载兜底");

    // 5) 两条路径都不可用时给出失败信号，而不是静默。
    apiResponse = {500, "Internal Server Error", "text/plain", "", {}};
    pageResponse = {500, "Internal Server Error", "text/plain", "", {}};
    outcome = runCheck(checker);
    check(outcome.kind == Outcome::Failed, "probe: 全部失败时发出 checkFailed");
    check(!outcome.error.isEmpty(), "probe: 失败时带出原因");

    if (g_failures == 0) {
        out() << "\nALL PASSED\n";
    } else {
        out() << "\n" << g_failures << " FAILED\n";
    }
    out().flush();
    return g_failures == 0 ? 0 : 1;
}
