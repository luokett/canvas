#include "AppIcon.h"
#include "MainWindow.h"

#include <QApplication>
#include <QCoreApplication>
#include <QIcon>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {
#ifdef Q_OS_WIN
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
}


int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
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
