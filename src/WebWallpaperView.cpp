#include "WebWallpaperView.h"

#ifdef Q_OS_WIN

#include <QCoreApplication>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLibrary>
#include <QPointer>
#include <QScreen>
#include <QTcpServer>
#include <QTcpSocket>
#include <QResizeEvent>
#include <QStandardPaths>
#include <QDir>
#include <QUrl>
#include <QFile>
#include <QMimeDatabase>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QTimer>

#include <atomic>
#include <algorithm>

namespace {

template <typename Interface, const IID &InterfaceId>
class CallbackBase : public Interface {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --m_references;
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override
    {
        if (!object) return E_POINTER;
        if (iid == IID_IUnknown || iid == InterfaceId) {
            *object = static_cast<Interface *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

private:
    std::atomic<ULONG> m_references {1};
};

class EnvironmentHandler final : public CallbackBase<
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
    IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
public:
    EnvironmentHandler(WebWallpaperView *view, quint64 generation)
        : m_view(view), m_generation(generation) {}

    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment *environment) override
    {
        if (m_view) m_view->environmentCompleted(result, environment, m_generation);
        return S_OK;
    }

private:
    QPointer<WebWallpaperView> m_view;
    quint64 m_generation = 0;
};

class ControllerHandler final : public CallbackBase<
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
    IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
public:
    ControllerHandler(WebWallpaperView *view, quint64 generation)
        : m_view(view), m_generation(generation) {}

    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller *controller) override
    {
        if (m_view) m_view->controllerCompleted(result, controller, m_generation);
        return S_OK;
    }

private:
    QPointer<WebWallpaperView> m_view;
    quint64 m_generation = 0;
};

class NavigationCompletedHandler final : public CallbackBase<
    ICoreWebView2NavigationCompletedEventHandler,
    IID_ICoreWebView2NavigationCompletedEventHandler> {
public:
    explicit NavigationCompletedHandler(WebWallpaperView *view) : m_view(view) {}

    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *args) override
    {
        BOOL succeeded = FALSE;
        COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
        UINT64 navigationId = 0;
        if (args) {
            args->get_IsSuccess(&succeeded);
            args->get_WebErrorStatus(&status);
            args->get_NavigationId(&navigationId);
        }
        if (m_view) m_view->navigationCompleted(succeeded == TRUE, static_cast<int>(status), navigationId);
        return S_OK;
    }

private:
    QPointer<WebWallpaperView> m_view;
};

class NavigationStartingHandler final : public CallbackBase<
    ICoreWebView2NavigationStartingEventHandler,
    IID_ICoreWebView2NavigationStartingEventHandler> {
public:
    explicit NavigationStartingHandler(WebWallpaperView *view) : m_view(view) {}

    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) override
    {
        UINT64 navigationId = 0;
        QString uri;
        if (args) {
            args->get_NavigationId(&navigationId);
            LPWSTR rawUri = nullptr;
            if (SUCCEEDED(args->get_Uri(&rawUri)) && rawUri) {
                uri = QString::fromWCharArray(rawUri);
                CoTaskMemFree(rawUri);
            }
        }
        if (m_view) m_view->navigationStarting(navigationId, uri);
        return S_OK;
    }

private:
    QPointer<WebWallpaperView> m_view;
};

class ScriptCompletedHandler final : public CallbackBase<
    ICoreWebView2ExecuteScriptCompletedHandler,
    IID_ICoreWebView2ExecuteScriptCompletedHandler> {
public:
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT, LPCWSTR) override { return S_OK; }
};

using CreateEnvironmentWithOptions = HRESULT(STDAPICALLTYPE *)(
    PCWSTR,
    PCWSTR,
    ICoreWebView2EnvironmentOptions *,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

QString webViewDataDirectory(const QString &profileName)
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    // WebView2 不允许两个环境同时初始化同一个 user-data 目录，所以预览 / 桌面 /
    // 工坊各用一个固定目录。以前用控件指针地址命名，每 new 一个视图就新建一份
    // 完整的 EBWebView profile（~60MB）且从不清理，C 盘两个月涨了 30+GB。
    const QString path = QDir(base).filePath(QStringLiteral("webview2/%1").arg(profileName));
    QDir().mkpath(path);
    return path;
}

// 场景壁纸的宿主页：由本地 HTTP 服务在 /__scene.html 提供。页内从 /__webwallgl.js
// 取库（qrc 里的 UMD 副本），用相对基址 httpSource("./") 解析同目录的 scene.pkg。
// 帧率取 location 查询参数；渲染器自建的 canvas 尺寸随容器（即视图）变化。
QString webSceneHostPage()
{
    return QStringLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<style>html,body{margin:0;height:100%;background:#000;overflow:hidden}"
        "#stage{position:relative;width:100vw;height:100vh}</style></head>"
        "<body><div id=\"stage\"></div>"
        "<script src=\"/__webwallgl.js\"></script>"
        "<script>(function(){"
        "var api=window.WebWallGL;if(!api){console.error('WebWallGL missing');return;}"
        "var fps=parseInt((location.search.match(/[?&]fps=(\\d+)/)||[])[1]||'60',10);"
        "var dpr=parseFloat((location.search.match(/[?&]dpr=([\\d.]+)/)||[])[1]||'0');"
        "window.__wp=null;"
        "var opts={source:api.httpSource('./'),fps:fps,"
        "onDiagnostic:function(m,l){if(l==='error')console.error(m);}};"
        "if(dpr>0)opts.renderDpr=dpr;"
        "api.mount(document.getElementById('stage'),opts)"
        ".then(function(wp){window.__wp=wp;"
        "window.__dcPushPointer=function(u,v,b){try{wp.pushPointer(u,v,b||0);}catch(e){}};"
        "window.__dcPause=function(p){try{p?wp.pause():wp.resume();}catch(e){}};"
        "})"
        ".catch(function(e){console.error('scene mount failed',e);});"
        "})();</script></body></html>");
}

} // namespace

WebWallpaperView::WebWallpaperView(QWidget *parent) : QWidget(parent)
{
    // Deliberately no WA_NativeWindow here. WebView2 needs a native window only
    // while a page is loaded; createController() asks for winId() and Qt then
    // creates the handle on demand. Making this view native up front also made
    // every ancestor native, and separate native windows inside the preview
    // area get filled with stale copies of the picture instead of showing it.
    setAttribute(Qt::WA_OpaquePaintEvent);
    setStyleSheet(QStringLiteral("background: #050505;"));
}

void WebWallpaperView::setProfileName(const QString &name)
{
    if (name.isEmpty() || name == m_profileName) return;
    m_profileName = name;
    // 目录换了，已建好的环境就属于旧目录；下次加载时重建。
    if (m_environment) releaseWebView();
}

WebWallpaperView::~WebWallpaperView()
{
    releaseWebView();
    delete m_loader;
}

void WebWallpaperView::loadLocalFile(const QString &path, const QJsonObject &project)
{
    if (!QFileInfo::exists(path)) {
        emit loadFailed(QStringLiteral("网页入口文件不存在：%1").arg(path));
        return;
    }
    ++m_loadGeneration;
    m_navigationRetries = 0;
    m_activeNavigationId = 0;
    m_readyGeneration = 0;
    m_expectedNavigationUrl.clear();
    m_pendingPath = path;
    m_pendingUrl = QUrl();
    m_pendingProject = project;
    m_remoteMode = false;
    m_sceneMode = false;
    if (m_webView) {
        navigatePendingUrl();
        return;
    }
    if (m_environment) {
        if (!m_creatingController) createController();
        return;
    }
    if (!m_creatingEnvironment) createEnvironment();
}

void WebWallpaperView::loadUrl(const QUrl &url)
{
    if (!url.isValid()        || (url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0
            && url.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) != 0)) {
        emit loadFailed(QStringLiteral("Remote URL must use HTTP or HTTPS."));
        return;
    }
    ++m_loadGeneration;
    m_navigationRetries = 0;
    m_activeNavigationId = 0;
    m_readyGeneration = 0;
    m_expectedNavigationUrl.clear();
    m_pendingPath.clear();
    m_pendingUrl = QUrl();
    m_pendingProject = {};
    m_pendingUrl = url;
    m_remoteMode = true;
    if (m_webView) {
        navigatePendingUrl();
        return;
    }
    if (m_environment) {
        if (!m_creatingController) createController();
        return;
    }
    if (!m_creatingEnvironment) createEnvironment();
}

void WebWallpaperView::loadScene(const QString &pkgDir)
{
    if (pkgDir.isEmpty() || !QFileInfo::exists(pkgDir)) {
        emit loadFailed(QStringLiteral("场景包目录不存在：%1").arg(pkgDir));
        return;
    }
    ++m_loadGeneration;
    m_navigationRetries = 0;
    m_activeNavigationId = 0;
    m_readyGeneration = 0;
    m_expectedNavigationUrl.clear();
    m_remoteMode = false;
    m_sceneMode = true;
    m_lastPointerU = -1.0;
    m_lastPointerV = -1.0;
    m_lastPointerButtons = -1;
    // 复用 Web 管线：entry 指向本地服务的虚拟宿主页（相对该目录解析 scene.pkg）。
    m_sceneHostPath = QDir(pkgDir).filePath(QStringLiteral("__scene_host__.html"));
    m_pendingPath = m_sceneHostPath;
    m_pendingUrl = QUrl();
    m_pendingProject = {};
    if (m_webView) {
        navigatePendingUrl();
        return;
    }
    if (m_environment) {
        if (!m_creatingController) createController();
        return;
    }
    if (!m_creatingEnvironment) createEnvironment();
}

void WebWallpaperView::pushScenePointer(qreal u, qreal v, int buttons)
{
    if (!m_sceneMode || !m_webView) return;
    // 高频调用（~60Hz）：位置/按键没变就不必再往 JS 里推一次。
    if (qFuzzyCompare(u + 1.0, m_lastPointerU + 1.0)
        && qFuzzyCompare(v + 1.0, m_lastPointerV + 1.0)
        && buttons == m_lastPointerButtons) return;
    m_lastPointerU = u;
    m_lastPointerV = v;
    m_lastPointerButtons = buttons;
    const QString script = QStringLiteral(
        "(function(){if(typeof window.__dcPushPointer==='function')"
        "window.__dcPushPointer(%1,%2,%3);})();")
        .arg(QString::number(qBound<qreal>(0.0, u, 1.0), 'f', 5),
             QString::number(qBound<qreal>(0.0, v, 1.0), 'f', 5))
        .arg(buttons);
    m_webView->ExecuteScript(script.toStdWString().c_str(), new ScriptCompletedHandler());
}

void WebWallpaperView::pushWebPointer(qreal u, qreal v, int buttons)
{
    // 场景壁纸有自己的通道（WebWallGL 的 pushPointer），不走这里。
    if (m_sceneMode || !m_webView || m_remoteMode) return;

    const int prev = m_lastWebButtons < 0 ? 0 : m_lastWebButtons;

    // 和场景一样去重：位置和按键都没变就不必再跑一趟脚本。
    if (qFuzzyCompare(u + 1.0, m_lastWebPointerU + 1.0)
        && qFuzzyCompare(v + 1.0, m_lastWebPointerV + 1.0)
        && buttons == m_lastWebButtons) return;

    m_lastWebPointerU = u;
    m_lastWebPointerV = v;
    m_lastWebButtons = buttons;

    // 桌面层的壁纸窗口收不到系统鼠标消息，所以点击、hover 全是死的。
    // 这里在页面内补一份真实 DOM 鼠标事件，网页壁纸的交互就活了。
    // 用 elementFromPoint 定目标；事件带 bubbles，让挂在 document/window 上的
    // 监听器也能收到（不少壁纸就是这么写的）。
    // 按键位沿用 Qt::MouseButton：左=1 右=2 中=4。
    const int ui = qRound(qBound<qreal>(0.0, u, 1.0) * 100000.0);
    const int vi = qRound(qBound<qreal>(0.0, v, 1.0) * 100000.0);
    const QString script = QStringLiteral(
        "(function(){"
        "var u=%1/100000,v=%2/100000,now=%3,prev=%4;"
        "var x=Math.round(u*window.innerWidth),y=Math.round(v*window.innerHeight);"
        "var t=document.elementFromPoint(x,y)||document.documentElement;"
        "function fire(kind,btn,mask){try{"
        "t.dispatchEvent(new MouseEvent(kind,{clientX:x,clientY:y,screenX:x,screenY:y,"
        "buttons:mask,button:btn,bubbles:true,cancelable:true,view:window}));"
        "}catch(e){}}"
        "fire('mousemove',0,now);"
        "var down=now&~prev,up=prev&~now;"
        "if(down&1)fire('mousedown',0,now);"
        "if(down&2)fire('mousedown',2,now);"
        "if(down&4)fire('mousedown',1,now);"
        "if(up&1)fire('mouseup',0,now);"
        "if(up&2)fire('mouseup',2,now);"
        "if(up&4)fire('mouseup',1,now);"
        "if(up&1)fire('click',0,now);"
        "})();")
        .arg(ui).arg(vi).arg(buttons).arg(prev);
    m_webView->ExecuteScript(script.toStdWString().c_str(), new ScriptCompletedHandler());
}

void WebWallpaperView::reload()
{
    if (m_webView && m_remoteMode) {
        m_activeNavigationId = 0;
        m_webView->Reload();
        return;
    }
    if (m_pendingUrl.isValid()) {
        loadUrl(m_pendingUrl);
    }
}

void WebWallpaperView::reloadPage(const QString &path, const QJsonObject &project)
{
    if (!m_webView || path.isEmpty()) return;
    m_expectedNavigationUrl.clear();
    m_activeNavigationId = 0;
    m_webView->Navigate(L"about:blank");
    QTimer::singleShot(60, this, [this, path, project] {
        if (m_webView) loadLocalFile(path, project);
    });
}

void WebWallpaperView::reloadScene(const QString &pkgDir)
{
    if (!m_webView || pkgDir.isEmpty()) return;
    m_expectedNavigationUrl.clear();
    m_activeNavigationId = 0;
    m_webView->Navigate(L"about:blank");
    QTimer::singleShot(60, this, [this, pkgDir] {
        if (m_webView) loadScene(pkgDir);
    });
}

void WebWallpaperView::setAudioSettings(qreal volume, bool muted)
{
    m_audioVolume = qBound<qreal>(0.0, volume, 1.0);
    m_audioMuted = muted;
    if (m_webView) applyAudioSettings();
}

void WebWallpaperView::setRenderPreferences(int qualityK, int targetFps)
{
    m_requestedQualityK = qualityK <= 1 ? 1 : qualityK >= 4 ? 4 : 2;
    // 0（或负）= 跟随显示器刷新率；不再把上限砍到 100（100Hz 屏应能跑满）。
    m_targetFps = targetFps < 0 ? 0 : (targetFps > 240 ? 240 : targetFps);
}

int WebWallpaperView::effectiveTargetFps() const
{
    if (m_targetFps > 0) return m_targetFps;
    if (const QScreen *screen = QGuiApplication::primaryScreen()) {
        const qreal rate = screen->refreshRate();
        if (rate > 1.0) return qBound(24, qRound(rate), 240);
    }
    return 60;
}

// 画质档位 -> renderDpr（决定贴图倍率 R）。实测：默认 0 时 R 只有 0.6（发糊），
// 1.5 时 R=1.0（全分辨率贴图）。
qreal WebWallpaperView::sceneRenderDpr() const
{
    return m_requestedQualityK <= 1 ? 1.0 : (m_requestedQualityK >= 4 ? 2.0 : 1.5);
}

void WebWallpaperView::setAudioActive(bool active)
{
    m_audioActive = active;
    if (m_webView) applyAudioSettings();
}

void WebWallpaperView::setPaused(bool paused)
{
    m_paused = paused;
    if (!m_webView) return;
    const QString script = QStringLiteral(
        "(function(paused){"
        "try{if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.setPaused==='function')"
        "window.wallpaperPropertyListener.setPaused(paused);}catch(e){}"
        "try{document.querySelectorAll('audio,video').forEach(function(media){"
        "if(paused){media.__desktopCanvasWasPlaying=!media.paused;if(!media.paused)media.pause();}"
        "else if(media.__desktopCanvasWasPlaying){var result=media.play();"
        "if(result&&typeof result.catch==='function')result.catch(function(){});"
        "media.__desktopCanvasWasPlaying=false;}});}catch(e){}"
        "try{var context=window.__desktopCanvasAudioContext;"
        "if(context){if(paused&&typeof context.suspend==='function')context.suspend();"
        "if(!paused&&typeof context.resume==='function')context.resume();}}catch(e){}"
        "})(%1);").arg(paused ? QStringLiteral("true") : QStringLiteral("false"));
    m_webView->ExecuteScript(script.toStdWString().c_str(), new ScriptCompletedHandler());
    if (m_controller) m_controller->put_IsVisible(paused ? FALSE : TRUE);
}

void WebWallpaperView::clear()
{
    ++m_loadGeneration;
    stopPageMedia();
    m_expectedNavigationUrl.clear();
    m_activeNavigationId = 0;
    m_readyGeneration = 0;
    if (m_webView) m_webView->Navigate(L"about:blank");
    m_pendingPath.clear();
    m_pendingProject = {};
    if (m_localServer) m_localServer->close();
    m_servedFolder.clear();
    m_sceneHostPath.clear();
    m_sceneMode = false;
    m_modelResolution.clear();
    m_paused = false;
    m_remoteMode = false;
    if (m_controller) m_controller->put_IsVisible(FALSE);
}

void WebWallpaperView::releaseWebView()
{
    clear();
    if (m_controller) {
        m_controller->Close();
        m_controller->Release();
        m_controller = nullptr;
    }
    if (m_webView) {
        m_webView->Release();
        m_webView = nullptr;
    }
    if (m_environment) {
        m_environment->Release();
        m_environment = nullptr;
    }
}

bool WebWallpaperView::ensureLocalServer(const QString &folder)
{
    if (!m_localServer) {
        m_localServer = new QTcpServer(this);
        connect(m_localServer, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_localServer->nextPendingConnection()) {
                const QString servedFolder = m_servedFolder;
                connect(socket, &QTcpSocket::readyRead, socket,
                        [this, socket, servedFolder, requestBuffer = QByteArray()]() mutable {
                    requestBuffer += socket->readAll();
                    if (requestBuffer.size() > 64 * 1024) {
                        socket->write("HTTP/1.1 431 Request Header Fields Too Large\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }

                    const int headerEnd = requestBuffer.indexOf("\r\n\r\n");
                    if (headerEnd < 0) return;

                    const QByteArray requestLine = requestBuffer.left(requestBuffer.indexOf("\r\n"));
                    const QList<QByteArray> fields = requestLine.split(' ');
                    if (fields.size() < 2 || (fields.at(0) != "GET" && fields.at(0) != "HEAD")) {
                        socket->write("HTTP/1.1 405 Method Not Allowed\r\nAllow: GET, HEAD\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }

                    const QUrl requestUrl = QUrl::fromEncoded(fields.at(1));
                    QString relative = requestUrl.path(QUrl::FullyDecoded);
                    relative.replace('\\', '/');
                    while (relative.startsWith('/')) relative.remove(0, 1);
                    if (relative.isEmpty()) relative = QStringLiteral("index.html");

                    // 场景壁纸的两个虚拟资源：WebWallGL 库（来自 qrc）与宿主页。
                    if (relative == QStringLiteral("__webwallgl.js")) {
                        QFile lib(QStringLiteral(":/third_party/webwallgl.global.min.js"));
                        if (!lib.open(QIODevice::ReadOnly)) {
                            socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                            socket->disconnectFromHost();
                            return;
                        }
                        const QByteArray body = lib.readAll();
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/javascript; charset=utf-8\r\n"
                                      "Content-Length: " + QByteArray::number(body.size())
                                      + "\r\nCache-Control: public, max-age=3600\r\nConnection: close\r\n\r\n");
                        if (fields.at(0) == "GET") socket->write(body);
                        socket->disconnectFromHost();
                        return;
                    }
                    if (relative == QStringLiteral("__scene.html")) {
                        const QByteArray body = webSceneHostPage().toUtf8();
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                                      "Content-Length: " + QByteArray::number(body.size())
                                      + "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
                        if (fields.at(0) == "GET") socket->write(body);
                        socket->disconnectFromHost();
                        return;
                    }

                    const QString root = QFileInfo(servedFolder).canonicalFilePath();
                    const QString cleanRelative = QDir::cleanPath(relative);
                    if (cleanRelative == QStringLiteral("..") || cleanRelative.startsWith(QStringLiteral("../"))) {
                        socket->write("HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }

                    const QString path = QDir(root).filePath(cleanRelative);
                    const QFileInfo fileInfo(path);
                    if (!fileInfo.exists() || !fileInfo.isFile()) {
                        socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }
                    const QString canonicalPath = fileInfo.canonicalFilePath();
                    if (canonicalPath.isEmpty()
                        || (!canonicalPath.startsWith(root + QLatin1Char('/'), Qt::CaseInsensitive)
                            && canonicalPath.compare(root, Qt::CaseInsensitive) != 0)) {
                        socket->write("HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }

                    QFile file(canonicalPath);
                    if (!file.open(QIODevice::ReadOnly)) {
                        socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }

                    const bool isMainScript = fileInfo.fileName().compare(QStringLiteral("main.js"), Qt::CaseInsensitive) == 0;
                    QByteArray patchedData;
                    qint64 contentLength = file.size();
                    if (isMainScript && !m_modelResolution.isEmpty()) {
                        patchedData = file.readAll();
                        QString source = QString::fromUtf8(patchedData);
                        const QRegularExpression modelExpression(
                            QStringLiteral("let\\s+modelResolution\\s*=\\s*['\\\"](?:1k|2k|4k|8k)['\\\"]\\s*;"));
                        patchedData = source.replace(modelExpression,
                            QStringLiteral("let modelResolution = '%1';").arg(m_modelResolution)).toUtf8();
                        contentLength = patchedData.size();
                    }

                    QString mime = QMimeDatabase().mimeTypeForFile(fileInfo).name();
                    const QString suffix = fileInfo.suffix().toLower();
                    if (suffix == QStringLiteral("js") || suffix == QStringLiteral("mjs")) mime = QStringLiteral("text/javascript");
                    if (suffix == QStringLiteral("wasm")) mime = QStringLiteral("application/wasm");
                    if (suffix == QStringLiteral("atlas") || suffix == QStringLiteral("glsl")) mime = QStringLiteral("text/plain");
                    if (suffix == QStringLiteral("json")) mime = QStringLiteral("application/json");
                    const QByteArray header = "HTTP/1.1 200 OK\r\nContent-Type: " + mime.toUtf8()
                        + "\r\nContent-Length: " + QByteArray::number(contentLength)
                        + "\r\nCache-Control: public, max-age=3600\r\nAccess-Control-Allow-Origin: *"
                        + "\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n";
                    socket->write(header);
                    if (fields.at(0) == "GET") {
                        if (isMainScript && !patchedData.isEmpty()) {
                            socket->write(patchedData);
                        } else {
                            constexpr qint64 chunkSize = 64 * 1024;
                            while (!file.atEnd()) {
                                const QByteArray chunk = file.read(chunkSize);
                                if (chunk.isEmpty()) break;
                                socket->write(chunk);
                                if (socket->bytesToWrite() > 4 * 1024 * 1024
                                    && !socket->waitForBytesWritten(5000)) break;
                            }
                        }
                    }
                    socket->disconnectFromHost();
                });
            }
        });
    }
    if (!m_localServer->isListening() && !m_localServer->listen(QHostAddress::LocalHost)) {
        emit loadFailed(QStringLiteral("本地网页壁纸服务无法启动：%1").arg(m_localServer->errorString()));
        return false;
    }
    m_servedFolder = folder;
    return true;
}

QString WebWallpaperView::selectModelResolution(const QString &folder) const
{
    const QDir assets(QDir(folder).filePath(QStringLiteral("assets")));
    if (!assets.exists()) return {};

    const QStringList directories = assets.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QVector<QPair<int, QString>> available;
    for (const QString &directory : directories) {
        if (!directory.endsWith(QLatin1Char('k'), Qt::CaseInsensitive)) continue;
        bool ok = false;
        const int value = directory.left(directory.size() - 1).toInt(&ok);
        if (ok && value > 0) available.append({value, directory});
    }
    if (available.isEmpty()) return {};

    std::sort(available.begin(), available.end(), [](const auto &left, const auto &right) {
        return left.first < right.first;
    });
    for (const auto &candidate : available) {
        if (candidate.first == m_requestedQualityK) return candidate.second;
    }
    QString bestLower;
    for (const auto &candidate : available) {
        if (candidate.first < m_requestedQualityK) bestLower = candidate.second;
    }
    return bestLower.isEmpty() ? available.first().second : bestLower;
}

QJsonObject WebWallpaperView::projectProperties() const
{
    QJsonObject properties;
    const QJsonObject general = m_pendingProject.value(QStringLiteral("general")).toObject();
    const QJsonObject definitions = general.value(QStringLiteral("properties")).toObject();
    for (auto it = definitions.constBegin(); it != definitions.constEnd(); ++it) {
        const QJsonValue value = it.value().toObject().value(QStringLiteral("value"));
        if (!value.isUndefined()) properties.insert(it.key(), QJsonObject {{QStringLiteral("value"), value}});
    }
    if (!m_modelResolution.isEmpty()) {
        properties.insert(QStringLiteral("modelresolution"),
                         QJsonObject {{QStringLiteral("value"), m_modelResolution}});
    }
    properties.insert(QStringLiteral("targetfps"),
                     QJsonObject {{QStringLiteral("value"), effectiveTargetFps()}});
    return properties;
}

void WebWallpaperView::applyProjectProperties()
{
    if (!m_webView) return;
    const QString properties = QString::fromUtf8(QJsonDocument(projectProperties()).toJson(QJsonDocument::Compact));
    const QString script = QStringLiteral(
        "(function(){const props=%1;"
        "if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.applyUserProperties==='function')"
        "window.wallpaperPropertyListener.applyUserProperties(props);"
        "if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.setPaused==='function')"
        "window.wallpaperPropertyListener.setPaused(%2);"
        "})();").arg(properties);
    m_webView->ExecuteScript(script.arg(m_paused ? QStringLiteral("true") : QStringLiteral("false"))
                                   .toStdWString().c_str(), new ScriptCompletedHandler());
    if (m_controller) m_controller->put_IsVisible(m_paused ? FALSE : TRUE);
    applyAudioSettings();
}

void WebWallpaperView::applyAudioSettings()
{
    if (!m_webView) return;
    const bool muted = m_audioMuted || !m_audioActive;
    ICoreWebView2_8 *audioController = nullptr;
    if (SUCCEEDED(m_webView->QueryInterface(IID_ICoreWebView2_8,
                                             reinterpret_cast<void **>(&audioController))) && audioController) {
        audioController->put_IsMuted(muted ? TRUE : FALSE);
        audioController->Release();
    }
    const QString script = QStringLiteral(
        "(function(volume,muted){"
        "window.__desktopCanvasAudioVolume=volume;"
        "window.__desktopCanvasAudioMuted=muted;"
        "document.querySelectorAll('audio,video').forEach(function(media){"
        "media.volume=volume; media.muted=muted;"
        "});"
        "try{if(typeof bgm!=='undefined'&&bgm){bgm.volume=volume;bgm.muted=muted;}}catch(e){}"
        "if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.applyUserProperties==='function')"
        "window.wallpaperPropertyListener.applyUserProperties({bgmvolume:{value:Math.round(volume*100)},voicevolume:{value:Math.round(volume*100)}});"
        "})(%1,%2);")
        .arg(QString::number(m_audioVolume, 'f', 4), muted ? QStringLiteral("true") : QStringLiteral("false"));
    m_webView->ExecuteScript(script.toStdWString().c_str(), new ScriptCompletedHandler());
}

void WebWallpaperView::stopPageMedia()
{
    if (!m_webView) return;
    ICoreWebView2_8 *audioController = nullptr;
    if (SUCCEEDED(m_webView->QueryInterface(IID_ICoreWebView2_8,
                                             reinterpret_cast<void **>(&audioController))) && audioController) {
        audioController->put_IsMuted(TRUE);
        audioController->Release();
    }
    const QString script = QStringLiteral(
        "(function(){"
        "try{if(window.wallpaperPropertyListener&&typeof window.wallpaperPropertyListener.setPaused==='function')"
        "window.wallpaperPropertyListener.setPaused(true);}catch(e){}"
        "try{document.querySelectorAll('audio,video').forEach(function(media){"
        "media.pause();media.currentTime=0;media.muted=true;media.removeAttribute('src');media.load();"
        "});}catch(e){}"
        "try{if(typeof bgm!=='undefined'&&bgm){bgm.pause();bgm.currentTime=0;bgm.muted=true;}}catch(e){}"
        "try{if(window.__desktopCanvasAudioContext&&typeof window.__desktopCanvasAudioContext.suspend==='function')"
        "window.__desktopCanvasAudioContext.suspend();}catch(e){}"
        "})();");
    m_webView->ExecuteScript(script.toStdWString().c_str(), new ScriptCompletedHandler());
    m_webView->Stop();
}

void WebWallpaperView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // 拖窗口的角时尺寸会连续变化很多次。每次都推一次尺寸会让 WebView2 不断重排，
    // 画面就会撕裂、松手后也可能停在错位的一帧上。等尺寸稳定下来再统一推一次。
    const quint64 generation = ++m_boundsGeneration;
    QTimer::singleShot(120, this, [this, generation] {
        if (generation != m_boundsGeneration) return;
        updateBounds();
    });
}

void WebWallpaperView::createEnvironment()
{
    if (!m_loader) {
        m_loader = new QLibrary(QCoreApplication::applicationDirPath() + QStringLiteral("/WebView2Loader.dll"), this);
    }
    if (!m_loader->isLoaded() && !m_loader->load()) {
        emit loadFailed(QStringLiteral("无法加载 WebView2Loader.dll。"));
        return;
    }

    const auto createEnvironment = reinterpret_cast<CreateEnvironmentWithOptions>(
        m_loader->resolve("CreateCoreWebView2EnvironmentWithOptions"));
    if (!createEnvironment) {
        emit loadFailed(QStringLiteral("未找到 WebView2 加载器入口。"));
        return;
    }

    const std::wstring dataPath = webViewDataDirectory(m_profileName).toStdWString();
    m_creatingEnvironment = true;
    const HRESULT result = createEnvironment(nullptr, dataPath.c_str(), nullptr,
                                             new EnvironmentHandler(this, m_loadGeneration));
    if (FAILED(result)) {
        m_creatingEnvironment = false;
        emit loadFailed(QStringLiteral("WebView2 运行环境创建失败。"));
    }
}

bool WebWallpaperView::hasPendingNavigation() const
{
    return !m_pendingPath.isEmpty() || m_pendingUrl.isValid();
}

void WebWallpaperView::createController()
{
    if (!m_environment || m_creatingController || !hasPendingNavigation()) return;
    m_creatingController = true;
    m_controllerGeneration = m_loadGeneration;
    const HRESULT result = m_environment->CreateCoreWebView2Controller(
        reinterpret_cast<HWND>(winId()), new ControllerHandler(this, m_controllerGeneration));
    if (FAILED(result)) {
        m_creatingController = false;
        emit loadFailed(QStringLiteral("WebView2 控制器创建失败（0x%1）。")
                            .arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0')));
    }
}

void WebWallpaperView::environmentCompleted(HRESULT result, ICoreWebView2Environment *environment, quint64 generation)
{
    if (generation != m_loadGeneration) {
        m_creatingEnvironment = false;
        if (SUCCEEDED(result) && environment) {
            environment->AddRef();
            if (m_environment) m_environment->Release();
            m_environment = environment;
            if (hasPendingNavigation() && !m_webView) createController();
        } else if (hasPendingNavigation() && !m_webView) {
            createEnvironment();
        }
        return;
    }
    m_creatingEnvironment = false;
    if (FAILED(result) || !environment) {
        emit loadFailed(QStringLiteral("WebView2 运行环境不可用（0x%1）。").arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0')));
        return;
    }

    environment->AddRef();
    if (m_environment) m_environment->Release();
    m_environment = environment;
    Q_UNUSED(generation)
    createController();
}

void WebWallpaperView::controllerCompleted(HRESULT result, ICoreWebView2Controller *controller, quint64 generation)
{
    if (generation != m_loadGeneration) {
        if (m_environment && !m_webView && hasPendingNavigation() &&
            (!m_creatingController || m_controllerGeneration != m_loadGeneration)) {
            createController();
        }
        return;
    }
    m_creatingController = false;
    if (FAILED(result) || !controller) {
        emit loadFailed(QStringLiteral("WebView2 控制器不可用（0x%1）。").arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0')));
        return;
    }

    controller->AddRef();
    m_controller = controller;
    if (FAILED(m_controller->get_CoreWebView2(&m_webView)) || !m_webView) {
        emit loadFailed(QStringLiteral("WebView2 页面创建失败。"));
        return;
    }

    ICoreWebView2Settings *settings = nullptr;
    if (SUCCEEDED(m_webView->get_Settings(&settings)) && settings) {
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_IsZoomControlEnabled(FALSE);
        settings->Release();
    }

    EventRegistrationToken startingToken {};
    const HRESULT startingResult = m_webView->add_NavigationStarting(
        new NavigationStartingHandler(this), &startingToken);
    EventRegistrationToken completedToken {};
    const HRESULT completedResult = m_webView->add_NavigationCompleted(
        new NavigationCompletedHandler(this), &completedToken);
    if (FAILED(startingResult) || FAILED(completedResult)) {
        const HRESULT eventResult = FAILED(startingResult) ? startingResult : completedResult;
        emit loadFailed(QStringLiteral("WebView2 导航事件设置失败（0x%1）。").arg(static_cast<quint32>(eventResult), 8, 16, QLatin1Char('0')));
        return;
    }

    updateBounds();
    m_controller->put_IsVisible(m_paused ? FALSE : TRUE);
    navigatePendingUrl();
}

void WebWallpaperView::refreshSurface()
{
    if (!m_controller) return;
    const qreal scale = devicePixelRatioF();
    RECT bounds { 0, 0, qRound(width() * scale), qRound(height() * scale) };
    if (bounds.right <= 1 || bounds.bottom <= 1) return;
    // 拖动窗口时 WebView2 的内容会跟窗口错位（它是独立合成的），松手后不会自己
    // 重画，屏上就停在错位的那一帧 —— 而 Qt 又会跳过它覆盖的区域不画，那块旧像素
    // 就永远留着（满屏线条）。1px 的抖动实测唤不醒它，缩一半再恢复才够（只存在
    // 一帧，用户看不到）。
    RECT shrunk { 0, 0, bounds.right / 2, bounds.bottom / 2 };
    m_controller->put_Bounds(shrunk);
    m_controller->put_Bounds(bounds);
#ifdef Q_OS_WIN
    if (HWND host = reinterpret_cast<HWND>(winId())) {
        InvalidateRect(host, nullptr, TRUE);
        UpdateWindow(host);
    }
#endif
}

void WebWallpaperView::updateBounds()
{
    if (!m_controller) return;
    // Qt owns the native host window's parent, position, and visibility.
    // WebView2 only needs the client rectangle inside that host. Moving the
    // host here with SetWindowPos can detach it from Qt's layout and leaves
    // every remote page outside the visible dialog.
    const qreal scale = devicePixelRatioF();
    RECT bounds {
        0,
        0,
        qRound(width() * scale),
        qRound(height() * scale)
    };
    if (bounds.right <= 0 || bounds.bottom <= 0) return;
    m_controller->put_Bounds(bounds);
}

void WebWallpaperView::navigatePendingUrl()
{
    if (!m_webView || !hasPendingNavigation()) return;
    if (m_remoteMode) {
        show();
        raise();
        updateBounds();
        m_activeNavigationId = 0;
        const HRESULT result = m_webView->Navigate(m_pendingUrl.toString().toStdWString().c_str());
        if (FAILED(result)) emit loadFailed(QStringLiteral("Remote market navigation failed."));
        return;
    }
    const QFileInfo entry(m_pendingPath);
    QString folder = entry.absolutePath();
    if (m_sceneMode) {
        // 场景壁纸：宿主页在 /__scene.html，scene.pkg 由同目录相对基址解析。
        if (!ensureLocalServer(folder)) return;
        m_modelResolution.clear();
        if (m_controller) {
            m_controller->put_IsVisible(m_paused ? FALSE : TRUE);
            updateBounds();
        }
        show();
        raise();
        const std::wstring sceneUrl = QStringLiteral("http://127.0.0.1:%1/__scene.html?fps=%2&dpr=%3")
                                          .arg(m_localServer->serverPort())
                                          .arg(effectiveTargetFps())
                                          .arg(QString::number(sceneRenderDpr(), 'f', 2))
                                          .toStdWString();
        m_expectedNavigationUrl = QString::fromStdWString(sceneUrl);
        const HRESULT sceneResult = m_webView->Navigate(sceneUrl.c_str());
        if (FAILED(sceneResult)) {
            m_expectedNavigationUrl.clear();
            emit loadFailed(QStringLiteral("场景壁纸导航无法启动（0x%1）。")
                                .arg(static_cast<quint32>(sceneResult), 8, 16, QLatin1Char('0')));
            return;
        }
        const quint64 sceneGeneration = m_loadGeneration;
        // 场景包比网页大（解析 + 贴图上传），给更长的超时。
        QTimer::singleShot(15000, this, [this, sceneGeneration] {
            if (sceneGeneration != m_loadGeneration || !hasPendingNavigation()
                || m_readyGeneration == sceneGeneration) return;
            if (m_navigationRetries < 2) {
                ++m_navigationRetries;
                navigatePendingUrl();
            } else {
                emit loadFailed(QStringLiteral("场景壁纸加载未完成。"));
            }
        });
        return;
    }
    QDir projectRoot(folder);
    while (!projectRoot.isRoot() && !QFileInfo::exists(projectRoot.filePath(QStringLiteral("project.json")))) {
        if (!projectRoot.cdUp()) break;
    }
    if (QFileInfo::exists(projectRoot.filePath(QStringLiteral("project.json")))) folder = projectRoot.absolutePath();
    if (!ensureLocalServer(folder)) return;
    m_modelResolution = selectModelResolution(folder);
    if (m_controller) {
        m_controller->put_IsVisible(m_paused ? FALSE : TRUE);
        updateBounds();
    }
    show();
    raise();
    QString relativeEntry = QDir(folder).relativeFilePath(entry.absoluteFilePath());
    relativeEntry.replace('\\', '/');
    const std::wstring url = QStringLiteral("http://127.0.0.1:%1/%2")
                                  .arg(m_localServer->serverPort())
                                  .arg(QUrl::toPercentEncoding(relativeEntry, QByteArrayLiteral("/")))
                                  .toStdWString();
    m_expectedNavigationUrl = QString::fromStdWString(url);
    const HRESULT result = m_webView->Navigate(url.c_str());
    if (FAILED(result)) {
        m_expectedNavigationUrl.clear();
        emit loadFailed(QStringLiteral("网页壁纸导航无法启动（0x%1）。")
                            .arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0')));
        return;
    }
    const quint64 generation = m_loadGeneration;
    QTimer::singleShot(8000, this, [this, generation] {
        if (generation != m_loadGeneration || !hasPendingNavigation()
            || m_readyGeneration == generation) return;
        if (m_navigationRetries < 2) {
            ++m_navigationRetries;
            navigatePendingUrl();
        } else {
            emit loadFailed(QStringLiteral("网页壁纸加载未完成。"));
        }
    });
}

void WebWallpaperView::navigationStarting(quint64 navigationId, const QString &uri)
{
    if (m_remoteMode) {
        emit urlChanged(QUrl(uri));
        m_activeNavigationId = navigationId;
        return;
    }
    if (m_pendingPath.isEmpty() || m_expectedNavigationUrl.isEmpty()
        || uri.compare(m_expectedNavigationUrl, Qt::CaseInsensitive) != 0) return;
    m_activeNavigationId = navigationId;
    m_expectedNavigationUrl.clear();
}

void WebWallpaperView::navigationCompleted(bool succeeded, int errorStatus, quint64 navigationId)
{
    if (m_remoteMode) {
        if (m_activeNavigationId == 0 || navigationId != m_activeNavigationId) return;
        if (!succeeded) {
            emit loadFailed(QStringLiteral("Remote page failed to load (WebView2 %1).")
                                .arg(errorStatus));
            return;
        }
        m_readyGeneration = m_loadGeneration;
        emit loadReady();
        return;
    }
    if (m_pendingPath.isEmpty() || m_activeNavigationId == 0 || navigationId != m_activeNavigationId) return;
    if (!succeeded) {
        if (m_navigationRetries < 2 && m_webView && !m_pendingPath.isEmpty()) {
            ++m_navigationRetries;
            const quint64 generation = m_loadGeneration;
            QTimer::singleShot(250, this, [this, generation] {
                if (generation == m_loadGeneration && m_webView) navigatePendingUrl();
            });
            return;
        }
        emit loadFailed(QStringLiteral("网页壁纸导航失败（WebView2 状态码 %1）。").arg(errorStatus));
        return;
    }
    m_navigationRetries = 0;
    m_readyGeneration = m_loadGeneration;
    applyProjectProperties();
    emit loadReady();
    const quint64 generation = m_loadGeneration;
    QTimer::singleShot(150, this, [this, generation] {
        if (generation != m_loadGeneration || !m_webView) return;
        m_webView->ExecuteScript(
            L"window.dispatchEvent(new Event('resize'));",
            new ScriptCompletedHandler());
    });
}

#else

WebWallpaperView::WebWallpaperView(QWidget *parent) : QWidget(parent) {}

#endif
