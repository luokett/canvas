#include "DesktopHost.h"

#include <QSettings>
#include <QFileInfo>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cstdint>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>

namespace {
constexpr UINT kGetDesktopWallpaper = 0x0073;
constexpr UINT kSetDesktopWallpaper = 0x0014;

QString readDesktopRegistryValue(const wchar_t *name)
{
    HKEY desktopKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_QUERY_VALUE, &desktopKey) != ERROR_SUCCESS) {
        return {};
    }

    wchar_t value[64] = {};
    DWORD size = sizeof(value);
    const LONG result = RegQueryValueExW(desktopKey, name, nullptr, nullptr,
                                         reinterpret_cast<BYTE *>(value), &size);
    RegCloseKey(desktopKey);
    return result == ERROR_SUCCESS ? QString::fromWCharArray(value) : QString();
}

void writeDesktopRegistryValue(const wchar_t *name, const QString &value)
{
    HKEY desktopKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_SET_VALUE, &desktopKey) != ERROR_SUCCESS) {
        return;
    }
    const std::wstring text = value.toStdWString();
    RegSetValueExW(desktopKey, name, 0, REG_SZ, reinterpret_cast<const BYTE *>(text.c_str()),
                   static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(desktopKey);
}

QString previousWallpaperFromHistory()
{
    HKEY historyKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                      0, KEY_QUERY_VALUE, &historyKey) != ERROR_SUCCESS) {
        return {};
    }

    QString result;
    for (int index = 1; index <= 4; ++index) {
        const std::wstring name = L"BackgroundHistoryPath" + std::to_wstring(index);
        wchar_t value[32768] = {};
        DWORD size = sizeof(value);
        if (RegQueryValueExW(historyKey, name.c_str(), nullptr, nullptr,
                             reinterpret_cast<BYTE *>(value), &size) == ERROR_SUCCESS) {
            const QString candidate = QString::fromWCharArray(value);
            if (QFileInfo::exists(candidate)) {
                result = candidate;
                break;
            }
        }
    }
    RegCloseKey(historyKey);
    return result;
}

struct WallpaperHost {
    HWND parent = nullptr;
    HWND insertAfter = HWND_TOP;
};

WallpaperHost findWallpaperHost()
{
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return {};

    DWORD_PTR result = 0;
    SendMessageTimeoutW(progman, 0x052C, 0x0000000D, 0x00000001, SMTO_NORMAL, 1000, &result);

    struct ShellViewLocation { HWND parent = nullptr; HWND view = nullptr; } shellView;
    EnumWindows([](HWND topLevel, LPARAM parameter) -> BOOL {
        const HWND view = FindWindowExW(topLevel, nullptr, L"SHELLDLL_DefView", nullptr);
        if (view) {
            auto *location = reinterpret_cast<ShellViewLocation *>(parameter);
            location->parent = topLevel;
            location->view = view;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&shellView));

    // Explorer can expose several WorkerW windows. The first one is not
    // necessarily the wallpaper surface; on some systems it is only a small
    // helper window. Choose the largest usable WorkerW instead of relying on
    // z-order or the shell view's sibling order.
    struct WorkerSearch {
        HWND window = nullptr;
        std::int64_t area = 0;
    } search;
    EnumWindows([](HWND topLevel, LPARAM parameter) -> BOOL {
        wchar_t className[32] = {};
        GetClassNameW(topLevel, className, static_cast<int>(std::size(className)));
        if (wcscmp(className, L"WorkerW") != 0) return TRUE;

        RECT client{};
        if (!GetClientRect(topLevel, &client)) return TRUE;
        const LONG width = client.right - client.left;
        const LONG height = client.bottom - client.top;
        if (width < 320 || height < 200) return TRUE;

        auto *result = reinterpret_cast<WorkerSearch *>(parameter);
        const std::int64_t area = static_cast<std::int64_t>(width) * height;
        if (area > result->area) {
            result->window = topLevel;
            result->area = area;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (search.window) return {search.window, HWND_TOP};

    // Some Explorer layouts expose the background WorkerW only as a child of
    // Progman. Retain that fallback, but reject unusable zero-sized hosts at
    // attach time below.
    if (const HWND worker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr)) {
        RECT client{};
        if (GetClientRect(worker, &client)
            && client.right - client.left >= 320
            && client.bottom - client.top >= 200) {
            return {worker, HWND_TOP};
        }
    }

    // Fallback for Explorer layouts without the generated WorkerW.
    if (shellView.view) {
        if (const HWND icons = FindWindowExW(shellView.view, nullptr, L"SysListView32", nullptr)) {
            return {shellView.view, icons};
        }
        return {shellView.view, HWND_TOP};
    }

    return {progman, HWND_TOP};
}

bool isShellSurface(HWND window)
{
    wchar_t className[64] = {};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    return wcscmp(className, L"Progman") == 0
        || wcscmp(className, L"WorkerW") == 0
        || wcscmp(className, L"SHELLDLL_DefView") == 0
        || wcscmp(className, L"Shell_TrayWnd") == 0
        || wcscmp(className, L"Shell_SecondaryTrayWnd") == 0;
}

bool isDwmCloaked(HWND window)
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED,
                                            &cloaked, sizeof(cloaked)))
        && cloaked != 0;
}

bool isFullyTransparent(HWND window)
{
    const LONG_PTR extendedStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((extendedStyle & WS_EX_LAYERED) == 0) return false;

    COLORREF colorKey = 0;
    BYTE alpha = 255;
    DWORD flags = 0;
    if (!GetLayeredWindowAttributes(window, &colorKey, &alpha, &flags)) return false;
    return (flags & LWA_ALPHA) != 0 && alpha == 0;
}

bool fullyCovers(const RECT &cover, const RECT &target)
{
    return cover.left <= target.left && cover.top <= target.top
        && cover.right >= target.right && cover.bottom >= target.bottom;
}

double coveredAreaRatio(const RECT &cover, const RECT &target)
{
    const LONG left = std::max(cover.left, target.left);
    const LONG top = std::max(cover.top, target.top);
    const LONG right = std::min(cover.right, target.right);
    const LONG bottom = std::min(cover.bottom, target.bottom);
    const std::int64_t targetWidth = static_cast<std::int64_t>(target.right) - target.left;
    const std::int64_t targetHeight = static_cast<std::int64_t>(target.bottom) - target.top;
    if (targetWidth <= 0 || targetHeight <= 0 || right <= left || bottom <= top) return 0.0;

    const std::int64_t overlapWidth = static_cast<std::int64_t>(right) - left;
    const std::int64_t overlapHeight = static_cast<std::int64_t>(bottom) - top;
    return static_cast<double>(overlapWidth * overlapHeight)
        / static_cast<double>(targetWidth * targetHeight);
}

bool coversWallpaperSurface(HWND coverWindow, HWND host, const RECT &cover, const RECT &target)
{
    if (fullyCovers(cover, target)) return true;

    // A maximized window normally ends at the work-area edge, leaving the
    // taskbar outside its window rectangle. It still hides the wallpaper.
    const HMONITOR targetMonitor = MonitorFromWindow(host, MONITOR_DEFAULTTONEAREST);
    if (!targetMonitor || MonitorFromWindow(coverWindow, MONITOR_DEFAULTTONEAREST) != targetMonitor) {
        return false;
    }

    constexpr double kNearFullscreenCoverage = 0.90;
    const double minimumCoverage = IsZoomed(coverWindow)
        ? kNearFullscreenCoverage - 0.05
        : kNearFullscreenCoverage;
    return coveredAreaRatio(cover, target) >= minimumCoverage;
}

}
#endif

bool DesktopHost::attach(QWidget *wallpaper)
{
    if (!wallpaper) return false;
#ifdef Q_OS_WIN
    const WallpaperHost host = findWallpaperHost();
    if (!host.parent) return false;
    const HWND window = reinterpret_cast<HWND>(wallpaper->winId());
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    SetWindowLongPtrW(window, GWL_STYLE, ((style | WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS) & ~WS_POPUP));
    SetParent(window, host.parent);
    m_wallpaper = wallpaper;
    m_workerWindow = host.parent;
    m_insertAfter = host.insertAfter;
    wallpaper->show();
    if (syncAttachedGeometry()) return true;

    SetParent(window, nullptr);
    m_wallpaper = nullptr;
    m_workerWindow = nullptr;
    m_insertAfter = nullptr;
    return false;
#else
    Q_UNUSED(wallpaper)
    return false;
#endif
}

void DesktopHost::rememberSystemWallpaper()
{
#ifdef Q_OS_WIN
    QSettings settings;
    if (settings.contains(QStringLiteral("runtime/originalWallpaperPath"))) return;

    std::array<wchar_t, 32768> path {};
    if (SystemParametersInfoW(kGetDesktopWallpaper, static_cast<UINT>(path.size()), path.data(), 0) == FALSE) return;

    settings.setValue(QStringLiteral("runtime/originalWallpaperPath"), QString::fromWCharArray(path.data()));
    settings.setValue(QStringLiteral("runtime/originalWallpaperStyle"), readDesktopRegistryValue(L"WallpaperStyle"));
    settings.setValue(QStringLiteral("runtime/originalTileWallpaper"), readDesktopRegistryValue(L"TileWallpaper"));
#endif
}

bool DesktopHost::setStaticImage(const QString &path)
{
#ifdef Q_OS_WIN
    if (path.isEmpty()) return false;

    rememberSystemWallpaper();
    writeDesktopRegistryValue(L"WallpaperStyle", QStringLiteral("10"));
    writeDesktopRegistryValue(L"TileWallpaper", QStringLiteral("0"));

    const std::wstring imagePath = path.toStdWString();
    return SystemParametersInfoW(kSetDesktopWallpaper, 0,
                                 const_cast<wchar_t *>(imagePath.c_str()),
                                 SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == TRUE;
#else
    Q_UNUSED(path)
    return false;
#endif
}

bool DesktopHost::restoreSystemWallpaper()
{
#ifdef Q_OS_WIN
    QSettings settings;
    const bool hasCapturedOriginal = settings.contains(QStringLiteral("runtime/originalWallpaperPath"));
    const QString path = hasCapturedOriginal
        ? settings.value(QStringLiteral("runtime/originalWallpaperPath")).toString()
        : previousWallpaperFromHistory();
    if (path.isEmpty()) return true;

    if (hasCapturedOriginal) {
        writeDesktopRegistryValue(L"WallpaperStyle", settings.value(QStringLiteral("runtime/originalWallpaperStyle")).toString());
        writeDesktopRegistryValue(L"TileWallpaper", settings.value(QStringLiteral("runtime/originalTileWallpaper")).toString());
    }

    const std::wstring originalPath = path.toStdWString();
    const bool restored = SystemParametersInfoW(kSetDesktopWallpaper, 0,
                                                const_cast<wchar_t *>(originalPath.c_str()),
                                                SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) == TRUE;
    if (restored && hasCapturedOriginal) {
        settings.remove(QStringLiteral("runtime/originalWallpaperPath"));
        settings.remove(QStringLiteral("runtime/originalWallpaperStyle"));
        settings.remove(QStringLiteral("runtime/originalTileWallpaper"));
    }
    return restored;
#else
    return false;
#endif
}

bool DesktopHost::syncAttachedGeometry()
{
#ifdef Q_OS_WIN
    if (!m_wallpaper || !m_workerWindow) return false;
    const HWND host = reinterpret_cast<HWND>(m_workerWindow);
    const HWND window = reinterpret_cast<HWND>(m_wallpaper->winId());
    if (!IsWindow(host) || !IsWindow(window)) return false;

    RECT bounds{};
    if (!GetClientRect(host, &bounds)) return false;
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return false;

    // Use the native client size as the source of truth. This avoids keeping a
    // stale Qt top-level geometry after Explorer changes the desktop surface.
    POINT topLeft {0, 0};
    POINT bottomRight {width, height};
    MapWindowPoints(host, nullptr, &topLeft, 1);
    MapWindowPoints(host, nullptr, &bottomRight, 1);
    RECT current{};
    if (!GetWindowRect(window, &current)) return false;

    const bool geometryMatches = current.left == topLeft.x && current.top == topLeft.y
        && current.right == bottomRight.x && current.bottom == bottomRight.y;
    if (geometryMatches) return true;

    const HWND insertAfter = m_insertAfter
        ? reinterpret_cast<HWND>(m_insertAfter) : HWND_TOP;
    const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        | (IsWindowVisible(window) ? SWP_SHOWWINDOW : 0);
    SetWindowPos(window, insertAfter, 0, 0, width, height, flags);
    return true;
#else
    return false;
#endif
}

void DesktopHost::detach()
{
#ifdef Q_OS_WIN
    if (m_wallpaper) {
        const HWND window = reinterpret_cast<HWND>(m_wallpaper->winId());
        m_wallpaper->setUpdatesEnabled(true);
        SetParent(window, nullptr);
        m_wallpaper->hide();
    }
    m_workerWindow = nullptr;
    m_insertAfter = nullptr;
#endif
    m_wallpaper = nullptr;
}

bool DesktopHost::isAttached() const { return !m_wallpaper.isNull(); }

QRect DesktopHost::attachedGeometry() const
{
#ifdef Q_OS_WIN
    if (!m_wallpaper) return {};
    const HWND window = reinterpret_cast<HWND>(m_wallpaper->winId());
    if (!window || !IsWindow(window)) return {};
    RECT rect{};
    if (!GetWindowRect(window, &rect)) return {};
    return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
#else
    return {};
#endif
}

bool DesktopHost::isCovered() const
{
#ifdef Q_OS_WIN
    const HWND host = reinterpret_cast<HWND>(m_workerWindow);
    if (!host || !IsWindow(host)) return false;

    RECT hostRect{};
    if (!GetWindowRect(host, &hostRect)) return false;

    // A normal document window may overlap a small part of the desktop while
    // the remaining wallpaper is still visible and should keep running. Full
    // screen and maximized windows are allowed to stop at the work-area edge,
    // so use near-full coverage in addition to exact rectangle containment.
    for (HWND window = GetTopWindow(nullptr); window;
         window = GetWindow(window, GW_HWNDNEXT)) {
        if (window == host || !IsWindowVisible(window) || IsIconic(window)
            || isShellSurface(window) || isDwmCloaked(window)
            || isFullyTransparent(window) || GetAncestor(window, GA_ROOT) == host) {
            continue;
        }

        RECT windowRect{};
        if (!GetWindowRect(window, &windowRect)) continue;
        if (coversWallpaperSurface(window, host, windowRect, hostRect)) return true;
    }
    return false;
#else
    return false;
#endif
}

void *DesktopHost::nativeHost() const
{
#ifdef Q_OS_WIN
    return m_workerWindow;
#else
    return nullptr;
#endif
}
