#include "CanvasShellHostClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

constexpr int kWatchIntervalMs = 3000;
// Explorer 刚重启时 XAML 还没就绪，过早接入会拿到死连接，等一会儿再注入。
// explorer 重启后等 XAML 稳定再注入的延迟。原来是 20000，太久 ——
// 用户重启资源管理器后要盯着差不多半分钟才见效，感觉就是“不灵敏”。XAML 通常几秒就绪。
constexpr int kRestartInjectDelayMs = 8000;
// 其它 Shell 进程（开始菜单）一出现就注入：插件侧会等 XAML 稳定。
constexpr int kShellInjectDelayMs = 0;

// 宿主的文件名（构建目录里叫 canvas_shell_host.exe，安装包里是 CanvasShellHost.exe）。
const char *const kHostNames[] = {"CanvasShellHost.exe", "canvas_shell_host.exe"};
const char *const kPluginNames[] = {"CanvasXamlPlugin.dll"};

struct TargetSpec {
    const char *process;
    const char *label;
};

// 一个目标进程一份插件实例，因此这里逐进程控制。
// 设置 / 通知中心 / 系统弹窗 / 搜索 曾经也在表里，已移除：这几个界面里能改到的只有
// “最大那块背景”，边角控件全是各自独立绘制，改了反而显得半成品。移除入口 = 连带不再
// 注入这些进程，打开就是系统原样，不需要额外还原代码。
// 表里删项是安全的：设置键用的是进程名（不是下标），宿主只按 --target 被动接收。
const TargetSpec kTargets[] = {
    {"explorer.exe", "任务栏与系统托盘"},
    {"StartMenuExperienceHost.exe", "开始菜单"},
};

constexpr int kTargetCount = sizeof(kTargets) / sizeof(kTargets[0]);

QString settingsKey(int index)
{
    return QStringLiteral("shell/target/") + QLatin1String(kTargets[index].process);
}

// 插件 DLL 会被目标进程长期占用（explorer 杀掉后锁也不一定释放），直接覆盖原文件
// 常常失败。所以每次启动都按“大小 + 修改时间”复制出一份带指纹的副本再注入：
// 重建后换个名字就是新文件，永远不需要先杀进程。
QString stagePluginCopy(const QString &pluginPath)
{
    if (pluginPath.isEmpty()) return pluginPath;

    const QFileInfo info(pluginPath);
    const QString stamp = QStringLiteral("%1_%2")
                              .arg(info.size())
                              .arg(info.lastModified().toSecsSinceEpoch());
    const QString base = info.completeBaseName();
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                        + QStringLiteral("/staged");
    if (!QDir().mkpath(dir)) return pluginPath;

    const QString staged = QDir::toNativeSeparators(
        dir + QLatin1Char('/') + base + QLatin1Char('_') + stamp + QStringLiteral(".dll"));
    if (!QFileInfo::exists(staged) && !QFile::copy(pluginPath, staged)) {
        return pluginPath;  // 复制不了就按老办法用原路径
    }

    // 顺手清掉过期的副本；仍被占用的会删不掉，忽略即可。
    // 注意按文件名比较：absoluteFilePath() 用的是正斜杠，直接比整路径会把刚复制的那份也删掉。
    const QString keepName = QFileInfo(staged).fileName();
    const QFileInfoList stale =
        QDir(dir).entryInfoList({base + QStringLiteral("_*.dll")}, QDir::Files);
    for (const QFileInfo &entry : stale) {
        if (entry.fileName().compare(keepName, Qt::CaseInsensitive) != 0) {
            QFile::remove(entry.absoluteFilePath());
        }
    }
    return staged;
}

#ifdef Q_OS_WIN
quint32 processIdFor(const QLatin1String &exeName)
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    quint32 pid = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (QString::fromWCharArray(entry.szExeFile).compare(exeName, Qt::CaseInsensitive) == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}
#else
quint32 processIdFor(const QLatin1String &)
{
    return 0;
}
#endif

}  // namespace

ShellHostClient::ShellHostClient(QObject *parent)
    : QObject(parent)
    , m_modes(kTargetCount, 0)
    , m_appliedPid(kTargetCount, 0)
{
    const QString applicationDir = QCoreApplication::applicationDirPath();
    const QStringList searchDirs = {applicationDir, applicationDir + QStringLiteral("/shell")};

    QString hostPath;
    QString pluginPath;
    for (const QString &dir : searchDirs) {
        if (hostPath.isEmpty()) {
            for (const char *name : kHostNames) {
                const QString candidate = dir + QLatin1Char('/') + QLatin1String(name);
                if (QFileInfo::exists(candidate)) {
                    hostPath = candidate;
                    break;
                }
            }
        }
        if (pluginPath.isEmpty()) {
            for (const char *name : kPluginNames) {
                const QString candidate = dir + QLatin1Char('/') + QLatin1String(name);
                if (QFileInfo::exists(candidate)) {
                    pluginPath = candidate;
                    break;
                }
            }
        }
    }

    // 宿主校验的是 Windows 形式绝对路径，Qt 给的是正斜杠。
    m_hostPath = QDir::toNativeSeparators(hostPath);
    m_pluginPath = stagePluginCopy(QDir::toNativeSeparators(pluginPath));
    m_available = !m_hostPath.isEmpty() && !m_pluginPath.isEmpty();

    QSettings settings;
    for (int index = 0; index < kTargetCount; ++index) {
        m_modes[index] = settings.value(settingsKey(index), 0u).toUInt();
    }
    m_folderMode = settings.value(QStringLiteral("shell/folderMode"), 0u).toUInt();
    m_overflowMode = settings.value(QStringLiteral("shell/overflowMode"), 0u).toUInt();

    // 旧版本把任务栏模式存在 shell/taskbarMode + shell/enabled：迁移到按目标进程的新键，
    // 否则升级后 explorer 会被当成“系统默认”，启动时直接不注入。
    if (!settings.contains(settingsKey(0)) && settings.contains(QStringLiteral("shell/taskbarMode"))) {
        const quint32 legacyMode = settings.value(QStringLiteral("shell/taskbarMode"), 0u).toUInt();
        const bool legacyEnabled = settings.value(QStringLiteral("shell/enabled"), 0u).toUInt() != 0;
        if (legacyEnabled && legacyMode != 0) {
            m_modes[0] = legacyMode;
            settings.setValue(settingsKey(0), legacyMode);
        }
    }

    m_watchTimer.setInterval(kWatchIntervalMs);
    connect(&m_watchTimer, &QTimer::timeout, this, &ShellHostClient::checkTargets);
}

QString ShellHostClient::runtimeHint() const
{
    if (m_available) return QString();
    return QStringLiteral("未找到 Shell 运行时组件（需要 CanvasShellHost.exe 与 CanvasXamlPlugin.dll "
                          "与主程序同目录）");
}

int ShellHostClient::targetCount() const
{
    return kTargetCount;
}

QString ShellHostClient::targetLabel(int index) const
{
    if (index < 0 || index >= kTargetCount) return QString();
    return QString::fromUtf8(kTargets[index].label);
}

QString ShellHostClient::targetProcess(int index) const
{
    if (index < 0 || index >= kTargetCount) return QString();
    return QString::fromLatin1(kTargets[index].process);
}

bool ShellHostClient::targetRunning(int index) const
{
    if (index < 0 || index >= kTargetCount) return false;
    return processIdFor(QLatin1String(kTargets[index].process)) != 0;
}

quint32 ShellHostClient::targetMode(int index) const
{
    if (index < 0 || index >= kTargetCount) return 0;
    return m_modes[index];
}

void ShellHostClient::setTargetMode(int index, quint32 mode)
{
    if (index < 0 || index >= kTargetCount) return;
    m_modes[index] = mode;
    QSettings().setValue(settingsKey(index), mode);

    if (!m_available) return;

    if (mode == static_cast<quint32>(ShellTaskbarMode::System)) {
        // 任务栏（index 0 = explorer）选“系统默认”= **重启资源管理器**。
        // 我们也做了完进程内还原，但实测残留（黑块/线条）：因为改动全在 explorer
        // 进程的 XAML 里，而任务栏原始 accent 读不回来
        // （GetWindowCompositionAttribute 在这个 build 上返回失败），只能猜，猜就错。
        // 进程重建 = 零残留，所以这里以“重启”为准（用户已确认接受文件夹窗口被关）。
        if (index == 0) {
            restartExplorer();
            return;
        }
        restoreTarget(index);
        return;
    }
    // 切模式一律重新注入：LoadLibrary 对已加载的 DLL 只是加引用，不会产生第二个实例，
    // 而“只推状态不注入”一旦碰上插件不在（被杀 / 卸载 / 从没注进去）就完全没反应，
    // 用户看到的就是“压根无效”。导入计数是幂等的，这里以稳为主。
    requestApply(index, true);
    if (!m_watchTimer.isActive()) m_watchTimer.start();
}

void ShellHostClient::setOverflowMode(quint32 mode)
{
    m_overflowMode = mode;
    QSettings().setValue(QStringLiteral("shell/overflowMode"), mode);
    if (!m_available) return;
    // **不要重新注入**：插件刚注入时要 10~15 秒才连上管道，这期间推的状态全丢，
    // 用户看到的就是“点了没反应”。插件通常已经在（心跳会补注入），这里只推状态。
    requestApply(0, false);
    if (!m_watchTimer.isActive()) m_watchTimer.start();
}

void ShellHostClient::restartExplorer()
{
    // 插件能还原的就先还原（至少把文件夹窗口之外的状态清干净），然后重建进程。
    restoreTarget(0);
    m_appliedPid[0] = 0;

    // 杀掉 shell。Windows 一般会自己把它拉起来；保险起见 2.5 秒后确认一次，
    // 没起来就手动拉一个（否则用户就没任务栏了）。
    QProcess::startDetached(QStringLiteral("taskkill"),
                            {QStringLiteral("/f"), QStringLiteral("/im"),
                             QStringLiteral("explorer.exe")});
    QTimer::singleShot(2500, this, [] {
        if (processIdFor(QLatin1String("explorer.exe")) == 0) {
            QProcess::startDetached(QStringLiteral("explorer.exe"), {});
        }
    });
}

void ShellHostClient::restoreTarget(int index)
{
    if (!m_available) return;
    m_appliedPid[index] = 0;
    runHost({QStringLiteral("--target"), targetProcess(index), QStringLiteral("--allow-any-path"),
             QStringLiteral("--restore")});
}

void ShellHostClient::restoreAll()
{
    m_watchTimer.stop();
    for (int index = 0; index < kTargetCount; ++index) {
        if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System)) continue;
        restoreTarget(index);
        m_modes[index] = static_cast<quint32>(ShellTaskbarMode::System);
        QSettings().setValue(settingsKey(index), m_modes[index]);
    }
    // 溢出面板也要跟着回系统默认（它是独立选项，任务栏模式为 System 时上面那个
    // continue 会把它跳过，所以要单独处理）。推一次 overflow=0 就行。
    if (m_overflowMode != 0) {
        m_overflowMode = 0;
        QSettings().setValue(QStringLiteral("shell/overflowMode"), 0u);
        pushState(0);
    }
    if (m_folderMode != 0) {
        setFolderMode(static_cast<quint32>(ShellTaskbarMode::System));
    }
}

bool ShellHostClient::prepareExit()
{
    if (m_exited) return false;
    m_exited = true;

    // 任务栏（index 0 = explorer）和溢出面板的改动全在 explorer 进程的 XAML 里，
    // 插件那套"还原"只是猜（原始 accent 读不回来，实测会留黑块/线条）。
    // 所以退出时以"重建 explorer"为准 —— 和用户在系统界面选"系统默认"走同一条路。
    const bool explorerTouched = m_available
        && (m_modes.value(0) != static_cast<quint32>(ShellTaskbarMode::System) || m_overflowMode != 0);

    // explorer 不再走进程内还原（反正马上整个重建），只把设置写回系统默认，
    // 下次启动就是干净状态。restoreAll() 会跳过已经是 System 的目标。
    if (m_modes.value(0) != static_cast<quint32>(ShellTaskbarMode::System)) {
        m_modes[0] = static_cast<quint32>(ShellTaskbarMode::System);
        QSettings().setValue(settingsKey(0), m_modes[0]);
    }
    restoreAll();

    if (!explorerTouched) return false;

    // ⚠️ 这里不能像以前那样"发一条脱离的命令就完事"：要么在 cmd 里拼引号（cmd 不认
    // CRT 那套转义，很容易拼坏），要么丢掉"explorer 没自己起来就手动拉一个"的兜底。
    // restartExplorer() 里已经有这条兜底，所以改为**让调用方晚几秒再退出**。
    restartExplorer();
    return true;
}

QString ShellHostClient::folderEffectText() const
{
    // tint **必须中性**（深色 #202020 / 浅色 #F3F3F3）—— **绝对不要用 Windows 强调色**：
    // 任务栏那边就因为这个翻过车（整条被染成强调色），文件夹这里犯了同样的错
    // （实测透明度模式整窗发亮发蓝）。
    const QSettings personalize(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\"
                       "Personalize"),
        QSettings::NativeFormat);
    const bool lightTheme =
        personalize.value(QStringLiteral("AppsUseLightTheme"), 0u).toUInt() != 0;
    const quint32 tint = lightTheme ? 0x00F3F3F3u : 0x00202020u;

    // 实测调出来的浓度（在深色主题 + 暗色 tint 下）：
    //   透明 90（没模糊撑住，浓了整窗发亮）
    //   模糊 150（有 backdrop，雾感刚好、文字仍然清楚）← 观感最好的一档
    //   亚克力 110（170 实测整窗发暗、列表几乎看不清）
    const quint32 opacity = m_folderMode == static_cast<quint32>(ShellTaskbarMode::Clear)    ? 90u
                            : m_folderMode == static_cast<quint32>(ShellTaskbarMode::Blur)   ? 150u
                            : m_folderMode == static_cast<quint32>(ShellTaskbarMode::Acrylic) ? 110u
                                                                                             : 0u;
    return QStringLiteral("mode=%1;opacity=%2;tint=0x%3")
        .arg(m_folderMode)
        .arg(opacity)
        .arg(tint, 0, 16);
}

void ShellHostClient::stopFolderWatcher()
{
    if (m_folderWatcherPid <= 0) return;
    // 常驻看护是我们自己起的子进程，退出前要收掉，否则会一直改窗口。
#ifdef Q_OS_WIN
    const HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_folderWatcherPid));
    if (process) {
        TerminateProcess(process, 0);
        CloseHandle(process);
    }
#endif
    m_folderWatcherPid = 0;
}

void ShellHostClient::setFolderMode(quint32 mode)
{
    m_folderMode = mode;
    QSettings().setValue(QStringLiteral("shell/folderMode"), mode);
    if (!m_available) return;

    stopFolderWatcher();
    if (mode == static_cast<quint32>(ShellTaskbarMode::System)) {
        runHost({QStringLiteral("--window-effect"), QStringLiteral("mode=0")});
        return;
    }

    // 常驻看护：新开的资源管理器窗口也跟上；父进程退出就自己结束。
    auto *watcher = new QProcess(this);
    watcher->setProgram(m_hostPath);
    watcher->setArguments({QStringLiteral("--window-effect"), folderEffectText(),
                           QStringLiteral("--watch"), QStringLiteral("2500"),
                           QStringLiteral("--parent"),
                           QString::number(QCoreApplication::applicationPid())});
    watcher->startDetached(&m_folderWatcherPid);
    connect(watcher, &QProcess::finished, watcher, &QObject::deleteLater);
}

void ShellHostClient::resume()
{
    if (!m_available) return;
    bool any = false;
    for (int index = 0; index < kTargetCount; ++index) {
        // 溢出面板是独立选项：任务栏是系统默认时，explorer 那边可能仍需要推状态。
        const bool overflowNeeds = index == 0 && m_overflowMode != 0;
        if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System) && !overflowNeeds) {
            continue;
        }
        requestApply(index, true);
        any = true;
    }
    if (any && !m_watchTimer.isActive()) m_watchTimer.start();
    if (m_folderMode != 0) setFolderMode(m_folderMode);
}

void ShellHostClient::requestApply(int index, bool inject)
{
    if (!m_available || index < 0 || index >= kTargetCount) return;

    const QString process = targetProcess(index);
    if (inject) {
        // 目标没运行就不用管，看护定时器会在它启动后补上。
        // 已经加载过时 LoadLibrary 只加引用计数，不会产生第二个插件实例。
        runHost({QStringLiteral("--target"), process, QStringLiteral("--allow-any-path"),
                 QStringLiteral("--inject"), QStringLiteral("--dll"), m_pluginPath});
    }

    // 插件刚加载时管道还没建好，状态要晚一点再推，并补两次；
    // 丢一次状态就会表现成“注入成功但界面没变化”。补推的延迟要**短** ——
    // 拉长会变成“切完之后任务栏又闪一下”，用户说的“不灵敏”也包含这个等待。
    pushState(index);
    if (!inject) return;
    const int delay = index == 0 ? 1200 : 600;
    QTimer::singleShot(delay, this, [this, index, process] {
        if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System)
            && m_overflowMode == 0) {
            return;
        }
        pushState(index);
    });
    QTimer::singleShot(delay * 2, this, [this, index] {
        if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System)
            && m_overflowMode == 0) {
            return;
        }
        pushState(index);
    });
}

void ShellHostClient::pushState(int index)
{
    if (!m_available || index < 0 || index >= kTargetCount) return;
    runHost({QStringLiteral("--target"), targetProcess(index), QStringLiteral("--allow-any-path"),
             QStringLiteral("--state"), stateTextFor(index)});
}

QString ShellHostClient::stateTextFor(int index) const
{
    // tint 必须中性：accent 的 gradientColor 就是任务栏那一层玻璃的颜色，
    // 用 Windows 强调色会整条任务栏被染成强调色（上一版就是这么翻车的）。
    // 跟随系统亮暗色取背景色，深色用 #202020，浅色用 #F3F3F3。
    const QSettings personalize(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\"
                       "Personalize"),
        QSettings::NativeFormat);
    const bool lightTheme =
        personalize.value(QStringLiteral("AppsUseLightTheme"), 0u).toUInt() != 0;
    const quint32 tint = lightTheme ? 0x00F3F3F3u : 0x00202020u;

    const quint32 mode = m_modes.value(index, 0);
    // 这里的 0..255 直接就是 accent tint 的不透明度。要的是 mod 那种"液态玻璃"：
    // 靠模糊撑住可读性、染色尽量薄（对齐 Taskbar Styler 的 TintColor="#25323232"，
    // 也就是 0x25 = 37/255 ≈ 15%）。模糊用 DWM 的轻模糊，亚克力用重的那档。
    const quint32 opacity = mode == static_cast<quint32>(ShellTaskbarMode::Blur)  ? 24u
                            : mode == static_cast<quint32>(ShellTaskbarMode::Acrylic) ? 45u
                                                                                      : 0u;
    return QStringLiteral("enabled=1;mode=%1;opacity=%2;tint=%3;overflow=%4")
        .arg(mode)
        .arg(opacity)
        .arg(tint)
        .arg(m_overflowMode);
}

void ShellHostClient::checkTargets()
{
    if (!m_available) {
        m_watchTimer.stop();
        return;
    }

    for (int index = 0; index < kTargetCount; ++index) {
        // 任务栏已是系统默认时，只要溢出面板还有自己的样式，也要继续看护（index 0）。
        const bool overflowNeeds = index == 0 && m_overflowMode != 0;
        if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System) && !overflowNeeds) {
            continue;
        }
        const quint32 pid = processIdFor(QLatin1String(kTargets[index].process));
        if (pid == 0) continue;
        // **异步探测**：以前的同步 pluginAlive() 会在 UI 线程上对每个目标各等几十到几百毫秒，
        // 拼起来足以让界面“卡一下”—— 切面板样式时尤其明显。现在只启动进程、不等它。
        probePluginAsync(index, pid);
    }
}

void ShellHostClient::probePluginAsync(int index, quint32 pid)
{
    const QString process = targetProcess(index);
    auto *host = new QProcess(this);
    connect(host, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, host, index, pid](int exitCode, QProcess::ExitStatus) {
                host->deleteLater();
                if (exitCode == 0) {
                    // 插件活着：只记下它已经服务过这个 pid。
                    m_appliedPid[index] = pid;
                    return;
                }
                // 插件不在（或 pid 变了）→ 补注入。注入本身是 startDetached，不阻塞 UI。
                const bool restarted = pid != m_appliedPid[index];
                m_appliedPid[index] = pid;
                const int delay =
                    restarted ? (index == 0 ? kRestartInjectDelayMs : kShellInjectDelayMs) : 0;
                QTimer::singleShot(delay, this, [this, index] {
                    if (m_modes[index] == static_cast<quint32>(ShellTaskbarMode::System)
                        && m_overflowMode == 0) {
                        return;
                    }
                    requestApply(index, true);
                });
            });
    host->start(m_hostPath,
                {QStringLiteral("--target"), process, QStringLiteral("--allow-any-path"),
                 QStringLiteral("--status")});
}

bool ShellHostClient::pluginAlive(const QString &process)
{
    if (!m_available || process.isEmpty()) return false;
    QProcess host;
    host.start(m_hostPath,
               {QStringLiteral("--target"), process, QStringLiteral("--allow-any-path"),
                QStringLiteral("--status")});
    // 超时**必须短**：这个函数在每个心跳 tick 里对 6 个目标各调一次，而且是在 UI 线程上
    // 同步等。原来是 800ms，最坏情况能冻结界面 4.8 秒 —— 用户点按钮时正好卡住，
    // 表现就是“按钮没反应/不流畅”（踩过）。250ms 对一次本地管道探测足够了。
    if (!host.waitForFinished(250)) {
        host.kill();
        host.waitForFinished(150);
        return false;
    }
    return host.exitCode() == 0;
}

void ShellHostClient::runHost(const QStringList &arguments)
{
    // 宿主是短命 CLI：注入或连接管道、发一条命令、退出，不阻塞界面。
    QProcess::startDetached(m_hostPath, arguments);
}
