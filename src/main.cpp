#include "AppIcon.h"
#include "MainWindow.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QIcon>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QString>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
#include <dbghelp.h>
#endif

namespace {
#ifdef Q_OS_WIN

// 崩溃时把现场写进文件。
//
// 为什么需要它：这个程序崩过好几次，每次都只能靠用户在 CrashDumps 里翻 .dmp，
// 而我只能对着 offset 猜是哪个模块 —— 猜错过好几轮（先后误判成原生窗口残影、
// deleteLater 时序、setParent 重建），代价是用户反复看到"exe 打不开"。
// 这里在崩溃瞬间直接把**异常地址 + 调用栈（模块名+偏移）**写成文本，
// 下次崩溃一眼就能看到是谁调崩的，不用再猜。
LONG WINAPI crashHandler(EXCEPTION_POINTERS *info)
{
    FILE *f = fopen("D:/VSCODE/Canvas/temp/crash.log", "a");
    if (f) {
        const DWORD code = info->ExceptionRecord->ExceptionCode;
        void *addr = info->ExceptionRecord->ExceptionAddress;
        fprintf(f, "\n=== CRASH === code=0x%08lX addr=%p\n", (unsigned long)code, addr);

        HANDLE process = GetCurrentProcess();

        // 手工走栈（不用 StackWalk64，它在 x64 上需要正确的 unwind 表，
        // 而 MinGW 生成的 .pdata 未必被 dbghelp 认全；直接用 rsp 扫描返回地址
        // 更糙但足够指出"崩在谁调用的路径上"）。
        CONTEXT *ctx = info->ContextRecord;
        const DWORD64 rsp = ctx->Rsp;
        const DWORD64 rbp = ctx->Rbp;
        fprintf(f, "RIP=%p RSP=%p RBP=%p\n", (void *)ctx->Rip, (void *)rsp, (void *)rbp);

        const DWORD64 *stack = reinterpret_cast<const DWORD64 *>(rsp);
        int shown = 0;
        for (int i = 0; i < 64 && shown < 24; ++i) {
            DWORD64 value = 0;
            // 直接读栈内存，越界就读不到，跳过即可。
            if (IsBadReadPtr(stack + i, sizeof(value))) continue;
            value = stack[i];
            if (value < 0x10000) continue;

            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                        | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(value), &module)
                || !module) {
                continue;
            }
            wchar_t path[MAX_PATH] = {};
            GetModuleFileNameW(module, path, MAX_PATH);
            const wchar_t *base = wcsrchr(path, L'\\');
            base = base ? base + 1 : path;
            const DWORD64 offset = value - reinterpret_cast<DWORD64>(module);

            fprintf(f, "  [%02d] %ls+0x%llX\n", shown,
                    base, (unsigned long long)offset);
            ++shown;
        }
        (void)process;
        fclose(f);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// 读当前进程的强制完整性级别（Mandatory Integrity Level）。
// 返回 SECURITY_MANDATORY_*_RID；读不到返回 0xFFFFFFFF。
//
// 为什么要查这个：程序所在目录一旦被打上 Low Mandatory Level 标签，
// 从这里启动的进程就会以低完整性运行。UIPI 随后挡掉它与 explorer 的
// 一切交互 —— 托盘图标不出现、桌面壁纸挂不上、任务栏美化静默失效，
// 而程序自己完全不报错。症状看起来像三个无关的 bug，其实是同一个原因。
DWORD currentIntegrityRid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 0xFFFFFFFF;
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    if (size == 0) { CloseHandle(token); return 0xFFFFFFFF; }
    auto *buffer = static_cast<BYTE *>(malloc(size));
    DWORD rid = 0xFFFFFFFF;
    if (buffer && GetTokenInformation(token, TokenIntegrityLevel, buffer, size, &size)) {
        auto *label = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(buffer);
        if (label->Label.Sid) {
            const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
            if (count > 0) rid = *GetSidSubAuthority(label->Label.Sid, count - 1);
        }
    }
    free(buffer);
    CloseHandle(token);
    return rid;
}

// 弹出受限模式提示；用户点「立即修复」就以管理员权限跑一次 icacls。
// 修完提示重启（当前进程的完整性级别改不了，必须重启才生效）。
void warnIfLowIntegrity()
{
    const DWORD rid = currentIntegrityRid();
    if (rid != SECURITY_MANDATORY_LOW_RID) return;

    // 目录从 exe 路径推出来，不写死 —— 用户可能把程序放在任何地方。
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString nativeDir = QDir::toNativeSeparators(exeDir);

    QMessageBox box;
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QStringLiteral("运行受限"));
    box.setText(QStringLiteral("程序运行在受限模式下，部分功能会失效。"));
    box.setInformativeText(QStringLiteral(
        "检测到所在目录被标记为「低完整性」，导致：\n"
        "  • 托盘图标不显示\n"
        "  • 桌面壁纸挂载失败\n"
        "  • 任务栏美化无效\n\n"
        "这通常由安全软件把该目录判定为不受信任引起。\n"
        "点「立即修复」会自动修正目录标记（需要管理员授权）。\n\n"
        "目录：%1").arg(nativeDir));
    QPushButton *fixButton = box.addButton(QStringLiteral("立即修复"), QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("暂不处理"), QMessageBox::RejectRole);
    box.exec();

    if (box.clickedButton() != fixButton) return;

    // 用 PowerShell 以管理员身份跑 icacls：Start-Process -Verb RunAs 会弹 UAC。
    // 先改目录本身再递归 —— 目录那一条才是决定性的。
    const QString script = QStringLiteral(
        "icacls '%1' /setintegritylevel Medium; "
        "icacls '%1' /setintegritylevel Medium /T /C").arg(nativeDir);

    const bool started = QProcess::startDetached(QStringLiteral("powershell"),
        {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
         QStringLiteral("-Command"),
         QStringLiteral("Start-Process powershell -Verb RunAs -Wait -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-Command','%1'")
             .arg(script)});

    if (!started) {
        QMessageBox::critical(nullptr, QStringLiteral("修复失败"),
                              QStringLiteral("无法启动修复进程。请手动以管理员身份执行：\n\n"
                                             "icacls \"%1\" /setintegritylevel Medium /T /C").arg(nativeDir));
        return;
    }

    QMessageBox::information(nullptr, QStringLiteral("修复已启动"),
                             QStringLiteral("修复命令已执行。请关闭并重新启动程序，让新设置生效。"));
}

enum class SingleInstanceState {
    Acquired,
    AlreadyRunning,
    Unavailable,
};

struct SingleInstanceGuard {
    HANDLE handle = nullptr;
    SingleInstanceState state = SingleInstanceState::Unavailable;
};

struct ExistingWindowSearch {
    HWND window = nullptr;
};

constexpr wchar_t singleInstanceWindowPropertyName[] =
    L"DesktopCanvas.SingleInstanceWindow.v1";
constexpr wchar_t singleInstanceActivateMessageName[] =
    L"DesktopCanvas.Activate.v1";

SingleInstanceGuard acquireSingleInstance()
{
    constexpr wchar_t mutexName[] = L"Local\\DesktopCanvas.SingleInstance.v1";
    SetLastError(ERROR_SUCCESS);
    HANDLE handle = CreateMutexW(nullptr, TRUE, mutexName);
    if (!handle) return {};

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return {nullptr, SingleInstanceState::AlreadyRunning};
    }

    return {handle, SingleInstanceState::Acquired};
}

bool isLegacyDesktopCanvasProcess(HANDLE process)
{
    wchar_t path[MAX_PATH] = {};
    DWORD pathLength = ARRAYSIZE(path);
    if (!QueryFullProcessImageNameW(process, 0, path, &pathLength)) return false;

    const wchar_t *fileName = wcsrchr(path, L'\\');
    fileName = fileName ? fileName + 1 : path;
    return lstrcmpiW(fileName, L"desktop_canvas.exe") == 0
        || lstrcmpiW(fileName, L"desktop_canvas-market.exe") == 0;
}

BOOL CALLBACK findExistingWindowProc(HWND window, LPARAM parameter)
{
    auto *search = reinterpret_cast<ExistingWindowSearch *>(parameter);
    if (GetPropW(window, singleInstanceWindowPropertyName) != nullptr) {
        search->window = window;
        return FALSE;
    }

    // Keep wake-up compatibility with builds that used the same mutex but did
    // not yet mark their main window with the property above.
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (!processId || processId == GetCurrentProcessId()) return TRUE;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return TRUE;
    const bool isDesktopCanvas = isLegacyDesktopCanvasProcess(process);
    CloseHandle(process);

    if (!isDesktopCanvas || GetWindow(window, GW_OWNER) != nullptr) return TRUE;
    search->window = window;
    return FALSE;
}

HWND findExistingWindow()
{
    ExistingWindowSearch search;
    for (int attempt = 0; attempt < 20 && !search.window; ++attempt) {
        EnumWindows(findExistingWindowProc, reinterpret_cast<LPARAM>(&search));
        if (!search.window) Sleep(50);
    }
    return search.window;
}

void activateExistingWindow()
{
    HWND window = findExistingWindow();
    if (!window) return;

    const bool handlesActivationMessage =
        GetPropW(window, singleInstanceWindowPropertyName) != nullptr;
    const UINT activateMessage =
        RegisterWindowMessageW(singleInstanceActivateMessageName);
    if (activateMessage) PostMessageW(window, activateMessage, 0, 0);
    if (handlesActivationMessage) return;

    // Keep native wake-up compatibility with older builds that do not handle
    // the activation message yet.
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    SetWindowPos(window,
                 HWND_TOP,
                 0,
                 0,
                 0,
                 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(window);
    SetForegroundWindow(window);
}
#endif
}   // namespace


int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    // 崩溃现场落盘（见 crashHandler 的说明）。装在最前面，越早越好 ——
    // 这样连 QApplication 构造期间的崩溃都能抓到。
    SetUnhandledExceptionFilter(crashHandler);
    const SingleInstanceGuard singleInstance = acquireSingleInstance();
    if (singleInstance.state == SingleInstanceState::AlreadyRunning) {
        activateExistingWindow();
        return 0;
    }
    if (singleInstance.state == SingleInstanceState::Unavailable) return 1;
#endif

    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("DesktopCanvas"));
    QCoreApplication::setApplicationName(QStringLiteral("DesktopCanvas"));
    QApplication::setWindowIcon(AppIcon::icon());
    QApplication::setQuitOnLastWindowClosed(false);
#ifdef Q_OS_WIN
    // 目录被标记为低完整性时，托盘/壁纸/美化都会静默失效。与其让用户自己猜，
    // 不如在启动时直接说明并给一键修复。
    warnIfLowIntegrity();
#endif
    MainWindow window;
    window.show();
#ifdef Q_OS_WIN
    HWND mainWindow = reinterpret_cast<HWND>(window.winId());
    SetPropW(mainWindow, singleInstanceWindowPropertyName, mainWindow);
#endif
    const QStringList arguments = app.arguments();
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--apply")) {
        window.importAndApplyPath(arguments.at(2));
    }
    const int result = app.exec();
#ifdef Q_OS_WIN
    CloseHandle(singleInstance.handle);
#endif
    return result;
}
