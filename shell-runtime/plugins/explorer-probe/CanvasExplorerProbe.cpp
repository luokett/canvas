// Canvas Explorer 探针插件（阶段 1 的机制验证件）。
//
// 它刻意不做任何 Hook、不碰 XAML：存在的意义是把“定向注入 -> 插件自报家门 ->
// 宿主下发主题 -> 恢复 -> 自卸载”这条链路在真实 explorer.exe 里跑通，并留下日志。
// MSVC 工具链就绪后，XAML 深度样式在这层之上实现（同一个 ABI、同一条管道）。
//
// 载入方式是宿主 CreateRemoteThread + LoadLibraryW，因此：
//   - 不依赖 MinGW 运行库（CMake 里静态链接 libgcc/libstdc++/winpthread）；
//   - 只使用 kernel32，加载失败也不会影响 explorer 正常功能。

#include "../../include/CanvasPluginApi.h"
#include "../../common/ShellPipe.h"

#include <windows.h>

#include <string>

namespace {

// 本文件的管道调用只是把命名空间里的实现转一层，读起来短一些。
HANDLE shellpipeCreateServer(std::wstring *error)
{
    return shellpipe::createServer(GetCurrentProcessId(), error);
}

bool shellpipeConnectClient(HANDLE server)
{
    std::wstring error;
    return shellpipe::connectClient(server, &error);
}

bool shellpipeWrite(HANDLE pipe, const std::string &line, std::wstring *error)
{
    return shellpipe::writeLine(pipe, line, error);
}

bool shellpipeReadLine(HANDLE pipe, unsigned timeoutMs, std::string *line, std::wstring *error)
{
    return shellpipe::readLine(pipe, timeoutMs, line, error);
}

void shellpipeClose(HANDLE pipe)
{
    shellpipe::close(pipe);
}

HMODULE g_module = nullptr;
HANDLE g_stopEvent = nullptr;
HANDLE g_thread = nullptr;
CanvasPluginApi g_api{};
CanvasThemeState g_state{};
bool g_hasApi = false;
bool g_shuttingDown = false;
bool g_unloadRequested = false;

std::wstring logPath()
{
    wchar_t localAppData[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    std::wstring directory = length ? std::wstring(localAppData, length) : L".";
    directory += L"\\DesktopCanvas";
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory + L"\\shell-plugin.log";
}

void logLine(const char *level, const std::wstring &message)
{
    const std::wstring path = logPath();
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    char header[128] = {};
    const int headerLength = wsprintfA(
        header, "[%04u-%02u-%02u %02u:%02u:%02u][%s][pid=%lu] ",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, level,
        static_cast<unsigned long>(GetCurrentProcessId()));

    const int wideLength = WideCharToMultiByte(CP_UTF8, 0, message.c_str(),
                                               static_cast<int>(message.size()),
                                               nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(wideLength), '\0');
    if (wideLength > 0) {
        WideCharToMultiByte(CP_UTF8, 0, message.c_str(), static_cast<int>(message.size()),
                            utf8.data(), wideLength, nullptr, nullptr);
    }

    DWORD written = 0;
    WriteFile(file, header, static_cast<DWORD>(headerLength), &written, nullptr);
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

void report(const std::wstring &message)
{
    if (g_hasApi && g_api.log) g_api.log(0, message.c_str());
    logLine("info", message);
}

std::wstring stateToText(const CanvasThemeState &state)
{
    wchar_t buffer[256] = {};
    swprintf(buffer, std::size(buffer),
             L"state enabled=%u mode=%u tint=0x%06X opacity=%u covered=%u",
             state.enabled, state.mode, state.tintColorAbgr & 0x00FFFFFFu, state.tintOpacity,
             state.wallpaperCovered);
    return buffer;
}

// 应用主题：阶段 1 只记录与回报，真正的外观修改在 XAML 层实现。
int applyState(const CanvasThemeState &state)
{
    g_state = state;
    report(L"applied " + stateToText(state));
    return 1;
}

void serveClient(HANDLE pipe)
{
    for (;;) {
        std::string line;
        std::wstring error;
        if (!shellpipeReadLine(pipe, 5000, &line, &error)) {
            logLine("warning", L"管道读取结束: " + error);
            return;
        }
        // 简易 "命令 参数" 协议，参数为 key=value;key=value。
        const size_t space = line.find(' ');
        const std::string command = space == std::string::npos ? line : line.substr(0, space);
        const std::string payload = space == std::string::npos ? "" : line.substr(space + 1);

        if (command == "PING") {
            shellpipeWrite(pipe, "PONG " + std::to_string(GetCurrentProcessId()), &error);
        } else if (command == "STATE") {
            CanvasThemeState state{};
            state.size = sizeof(state);
            state.version = CANVAS_PLUGIN_ABI_VERSION;
            state.enabled = 1;
            // 解析 key=value 对
            size_t cursor = 0;
            while (cursor < payload.size()) {
                const size_t end = payload.find(';', cursor);
                const std::string token = payload.substr(cursor, end == std::string::npos
                    ? std::string::npos : end - cursor);
                const size_t equals = token.find('=');
                if (equals != std::string::npos) {
                    const std::string key = token.substr(0, equals);
                    const unsigned long value = wcstoul(
                        std::wstring(token.begin() + equals + 1, token.end()).c_str(), nullptr, 10);
                    if (key == "enabled") state.enabled = value;
                    else if (key == "mode") state.mode = value;
                    else if (key == "opacity") state.tintOpacity = value;
                    else if (key == "tint") state.tintColorAbgr = value;
                    else if (key == "covered") state.wallpaperCovered = value;
                }
                if (end == std::string::npos) break;
                cursor = end + 1;
            }
            const int result = applyState(state);
            shellpipeWrite(pipe, result ? "OK" : "FAILED", &error);
        } else if (command == "RESTORE") {
            g_state.enabled = 0;
            g_state.mode = CanvasTaskbarModeSystem;
            report(L"restore requested");
            shellpipeWrite(pipe, "OK", &error);
        } else if (command == "BYE") {
            report(L"unload requested by host");
            g_unloadRequested = true;
            SetEvent(g_stopEvent);
            return;
        } else {
            shellpipeWrite(pipe, "UNKNOWN " + command, &error);
        }
    }
}

DWORD WINAPI workerThread(LPVOID)
{
    report(L"plugin thread started");
    std::wstring error;
    // 服务端建在本进程里：管道的存在与否就等于插件是否在运行，
    // 宿主可以随时连、随时断，插件不依赖宿主存活。
    const HANDLE server = shellpipeCreateServer(&error);
    if (server == INVALID_HANDLE_VALUE) {
        logLine("error", L"建立管道失败: " + error);
        return 0;
    }
    report(L"pipe server ready");
    while (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {
        // 阻塞等待宿主连接；BYE 已在上一轮把 stop 事件置上，所以这里不会
        // 在卸载路径上卡住。
        if (!shellpipeConnectClient(server)) {
            if (WaitForSingleObject(g_stopEvent, 200) == WAIT_OBJECT_0) break;
            continue;
        }
        report(L"host connected");
        serveClient(server);
        // 服务端句柄即连接句柄：只断开实例，绝不关闭，否则管道名消失。
        shellpipe::disconnectServer(server);
    }
    shellpipeClose(server);
    report(L"plugin thread exiting");
    if (g_unloadRequested && g_module) {
        // 宿主用 LoadLibraryW 注入，引用计数为 1，自卸载是安全的；
        // 从本线程退出可以避免卸载后继续执行本模块代码。
        FreeLibraryAndExitThread(g_module, 0);
    }
    return 0;
}

}  // namespace

extern "C" __declspec(dllexport) uint32_t CanvasPluginAbiVersion(void)
{
    return CANVAS_PLUGIN_ABI_VERSION;
}

extern "C" __declspec(dllexport) int CanvasPluginInit(const CanvasPluginApi *api)
{
    if (api && api->size >= sizeof(CanvasPluginApi) && api->version == CANVAS_PLUGIN_ABI_VERSION) {
        g_api = *api;
        g_hasApi = true;
    }
    logLine("info", L"CanvasPluginInit");
    return 1;
}

extern "C" __declspec(dllexport) int CanvasPluginApplyTheme(const CanvasThemeState *state)
{
    if (!state || state->size < sizeof(CanvasThemeState)) return 0;
    return applyState(*state);
}

extern "C" __declspec(dllexport) void CanvasPluginShutdown(void)
{
    if (g_shuttingDown) return;
    g_shuttingDown = true;
    report(L"CanvasPluginShutdown");
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_thread) {
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stopEvent) {
            g_thread = CreateThread(nullptr, 0, workerThread, nullptr, 0, nullptr);
        }
    }
    return TRUE;
}
