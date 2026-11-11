#include "DesktopHost.h"

#include <QSettings>
#include <QFileInfo>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <thread>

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

// 广播"桌面壁纸变了"。SPIF_SENDCHANGE 是同步广播，会挨个等所有顶层窗口处理完
// WM_SETTINGCHANGE 才返回，桌面上窗口一多就卡好几秒。这里自己用后台线程发：
// 发送本身是异步投递，不阻塞 UI 线程。
void broadcastWallpaperChangeAsync()
{
    std::thread([] {
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            reinterpret_cast<LPARAM>(L"Desktop"), SMTO_ABORTIFHUNG,
                            200, nullptr);
    }).detach();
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
    // 壁纸默认沉到宿主最底层；置顶会盖住桌面图标和所有普通窗口。
    HWND insertAfter = HWND_BOTTOM;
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
    if (search.window) return {search.window, HWND_BOTTOM};

    // Some Explorer layouts expose the background WorkerW only as a child of
    // Progman. Retain that fallback, but reject unusable zero-sized hosts at
    // attach time below.
    if (const HWND worker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr)) {
        RECT client{};
        if (GetClientRect(worker, &client)
            && client.right - client.left >= 320
            && client.bottom - client.top >= 200) {
            return {worker, HWND_BOTTOM};
        }
    }

    // Fallback for Explorer layouts without the generated WorkerW.
    // 壁纸必须压在宿主的最底层：这里曾经用 HWND_TOP，只要拿不到图标层句柄
    // （SysListView32 在部分 Explorer 布局下不存在）就会把全屏壁纸放到兄弟窗口
    // 最上面，盖住桌面图标和所有窗口。图标层只是"更靠下"的参照物，拿不到时
    // 直接沉底即可，不必退化成置顶。
    if (shellView.view) {
        if (const HWND icons = FindWindowExW(shellView.view, nullptr, L"SysListView32", nullptr)) {
            return {shellView.view, icons};
        }
        return {shellView.view, HWND_BOTTOM};
    }

    return {progman, HWND_BOTTOM};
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
    // Explorer 重建桌面宿主（休眠唤醒、explorer 重启等）时，挂在旧宿主上的壁纸窗口
    // 会被 Windows 一并销毁。Qt 会收到 External WM_DESTROY，但仍缓存着旧 WId；
    // 不先重建原生窗口的话，后面的 SetParent / IsWindow 全是在死句柄上操作，
    // attach 永远失败，只能重启 app。
    HWND window = reinterpret_cast<HWND>(wallpaper->winId());
    if (!window || !IsWindow(window)) {
        if (QWindow *handle = wallpaper->windowHandle()) {
            handle->destroy();
            handle->create();
        }
        window = reinterpret_cast<HWND>(wallpaper->winId());
    }

    // 刚唤醒时 Explorer 可能还没把 Progman/WorkerW 准备好，宿主发现给几次短重试，
    // 避免把"还没就绪"当成"找不到"直接报错。
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) Sleep(150);
        const WallpaperHost host = findWallpaperHost();
        if (!host.parent) continue;

        const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
        SetWindowLongPtrW(window, GWL_STYLE, ((style | WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS) & ~WS_POPUP));
        if (!SetParent(window, host.parent)) continue;
        m_wallpaper = wallpaper;
        m_workerWindow = host.parent;
        m_insertAfter = host.insertAfter;
        // 挂载后立刻把 Qt 侧的几何对齐到宿主大小，否则它会用默认尺寸（200x100）
        // 覆盖 SetWindowPos 的结果，导致壁纸只渲染在一小块区域。
        RECT hostClient{};
        if (GetClientRect(reinterpret_cast<HWND>(host.parent), &hostClient)) {
            wallpaper->setGeometry(0, 0, hostClient.right - hostClient.left,
                                   hostClient.bottom - hostClient.top);
        }
        wallpaper->show();
        if (syncAttachedGeometry()) return true;

        SetParent(window, nullptr);
        m_wallpaper = nullptr;
        m_workerWindow = nullptr;
        m_insertAfter = nullptr;
    }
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
    // 同 restoreSystemWallpaper：SPIF_SENDCHANGE 的同步广播能卡住 UI 好几秒，
    // 这里只落盘 + 生效，广播交给后台线程。
    const bool applied = SystemParametersInfoW(kSetDesktopWallpaper, 0,
                                               const_cast<wchar_t *>(imagePath.c_str()),
                                               SPIF_UPDATEINIFILE) == TRUE;
    broadcastWallpaperChangeAsync();
    return applied;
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
    // SPIF_SENDCHANGE 会让 SPI 同步给所有顶层窗口广播 WM_SETTINGCHANGE 并等它们返回，
    // 桌面上窗口一多就要好几秒 —— 实测同一台机器从 1.1 秒到 5.7 秒不等，期间 UI 线程
    // 完全卡死（用户点"停止壁纸"后软件拖不动）。拆成两步：这里只落盘 + 让壁纸立即换掉
    // （SPIF_UPDATEINIFILE 本身很快），广播丢到后台线程去发，卡不到界面。
    const bool restored = SystemParametersInfoW(kSetDesktopWallpaper, 0,
                                                const_cast<wchar_t *>(originalPath.c_str()),
                                                SPIF_UPDATEINIFILE) == TRUE;
    broadcastWallpaperChangeAsync();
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

    // insertAfter 是挂载时抓到的图标层句柄，Explorer 重建桌面后会失效。
    // SetWindowPos 遇到无效的 hWndInsertAfter 会整体失败（连尺寸都不设），
    // 表现就是壁纸卡在最初的小窗口尺寸上，所以这里必须先校验再降级。
    // 降级目标是 HWND_BOTTOM 而不是 HWND_TOP：全屏壁纸一旦置顶就会盖住桌面
    // 图标和所有普通窗口，沉底才是壁纸该有的层级。
    HWND insertAfter = m_insertAfter
        ? reinterpret_cast<HWND>(m_insertAfter) : HWND_BOTTOM;
    const bool insertAfterValid = (insertAfter == HWND_TOP || insertAfter == HWND_BOTTOM
        || insertAfter == HWND_TOPMOST || insertAfter == HWND_NOTOPMOST)
        ? true : (IsWindow(insertAfter) != FALSE);
    if (!insertAfterValid) {
        m_insertAfter = nullptr;
        insertAfter = HWND_BOTTOM;
    }

    const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        | (IsWindowVisible(window) ? SWP_SHOWWINDOW : 0);
    if (!SetWindowPos(window, insertAfter, 0, 0, width, height, flags)) {
        // Z 序操作仍可能被拒（例如 insertAfter 同属别的进程且正被销毁）。
        // 尺寸和位置比层级重要得多：放弃调整 Z 序再试一次，保证壁纸铺满桌面。
        SetWindowPos(window, nullptr, 0, 0, width, height, flags | SWP_NOZORDER);
    }

    // SetWindowPos 只改了 Win32 那一侧。这是个 Qt 窗口，Qt 自己也缓存了一份几何值：
    // 一旦它认为尺寸变了（比如控件重新布局、窗口被显示/隐藏），就会用那份缓存把
    // 窗口打回默认大小（实测 200x100），于是 WebView2 的容器缩成一小块，场景壁纸
    // 只画在那块上。这里把 Qt 侧的几何一起对齐，避免两边打架。
    if (m_wallpaper) {
        m_wallpaper->setGeometry(0, 0, width, height);
    }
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

bool DesktopHost::needsReattach() const
{
#ifdef Q_OS_WIN
    if (!m_wallpaper) return false;
    const HWND window = reinterpret_cast<HWND>(m_wallpaper->winId());
    if (!window || !IsWindow(window)) return true;
    const HWND host = reinterpret_cast<HWND>(m_workerWindow);
    if (!host || !IsWindow(host)) return true;
    return false;
#else
    return false;
#endif
}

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
