// CanvasShellHost：阶段 1 的 Shell 插件宿主（命令行版）。
//
// 职责（刻意只做这些）：
//   - 校验目标进程（镜像路径、位数、会话）后才注入，绝不全局注入；
//   - 用 LoadLibraryW 把插件 DLL 载入目标进程，并检查是否已加载（防重复注入）；
//   - 建立当前用户专属的命名管道，向插件下发主题状态、请求恢复、请求卸载；
//   - 一切失败都只影响本命令的退出码，不影响目标进程。
//
// 尚未实现（等 MSVC 工具链）：
//   - CanvasShellRuntime.dll（进程内插件管理器）与 XAML 深度样式；
//   - 常驻监控模式（Explorer 重启后自动重注）暂用外部重复调用代替。

#include "../common/ShellPipe.h"

#include <tlhelp32.h>
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kDefaultTarget[] = L"explorer.exe";
constexpr wchar_t kExplorerPath[] = L"C:\\Windows\\explorer.exe";

struct Options {
    std::wstring target = kDefaultTarget;
    std::wstring dll;
    std::wstring state;
    // 普通窗口磨砂（资源管理器窗口这类）：窗口层 accent，不需要注入。
    std::wstring windowEffect;
    int watchMs = 0;
    unsigned long parentPid = 0;
    bool inject = false;
    bool status = false;
    bool restore = false;
    bool unload = false;
    bool strictTargetPath = true;
};

std::wstring logPath()
{
    wchar_t localAppData[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    std::wstring directory = length ? std::wstring(localAppData, length) : L".";
    directory += L"\\DesktopCanvas";
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory + L"\\shell-host.log";
}

void log(const std::wstring &message, bool toStderr = false)
{
    FILE *stream = toStderr ? stderr : stdout;
    // MinGW 的宽 printf 把 %s 当窄字符串，这里必须用 %ls。
    fwprintf(stream, L"%ls\n", message.c_str());
    fflush(stream);

    const std::wstring path = logPath();
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char header[96] = {};
    const int headerLength = wsprintfA(header, "[%04u-%02u-%02u %02u:%02u:%02u] ", now.wYear,
                                       now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, message.c_str(),
                                          static_cast<int>(message.size()), nullptr, 0, nullptr,
                                          nullptr);
    std::string utf8(static_cast<size_t>(bytes), '\0');
    if (bytes > 0) {
        WideCharToMultiByte(CP_UTF8, 0, message.c_str(), static_cast<int>(message.size()),
                            utf8.data(), bytes, nullptr, nullptr);
    }
    DWORD written = 0;
    WriteFile(file, header, static_cast<DWORD>(headerLength), &written, nullptr);
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

std::wstring executableDirectory()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring text(path);
    const size_t slash = text.find_last_of(L'\\');
    return slash == std::wstring::npos ? L"." : text.substr(0, slash);
}

void printUsage()
{
    log(L"Usage: canvas_shell_host <command> [options]\n"
        L"  --inject                 load the plugin DLL into the target process\n"
        L"  --status                 report target process and plugin load state\n"
        L"  --state \"k=v;k=v\"      push a theme state to the injected plugin\n"
        L"  --restore                ask the plugin to restore the default appearance\n"
        L"  --unload                 ask the plugin to unload itself and verify removal\n"
        L"  --target <exe>           target image name (default explorer.exe)\n"
        L"  --dll <path>             plugin DLL (default CanvasExplorerProbe.dll next to this exe)\n"
        L"  --window-effect \"k=v;k=v\"  普通窗口（资源管理器窗口）磨砂，不需要注入\n"
        L"  --watch <ms>             配合 --window-effect：常驻，定期重新应用\n"
        L"  --parent <pid>           配合 --watch：父进程退出就结束\n"
        L"  --allow-any-path         skip the explorer image path check (diagnostics only)");
}

DWORD findTargetProcess(const std::wstring &imageName)
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD found = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, imageName.c_str()) != 0) continue;
            DWORD targetSession = 0;
            ProcessIdToSessionId(entry.th32ProcessID, &targetSession);
            if (targetSession != session) continue;  // 只碰当前用户会话
            found = entry.th32ProcessID;
            break;
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

bool imageIsX64(const std::wstring &path, std::wstring *error)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = L"无法打开镜像: " + path;
        return false;
    }
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    DWORD read = 0;
    bool ok = false;
    if (ReadFile(file, &dos, sizeof(dos), &read, nullptr) && dos.e_magic == IMAGE_DOS_SIGNATURE) {
        SetFilePointer(file, dos.e_lfanew, nullptr, FILE_BEGIN);
        if (ReadFile(file, &nt, sizeof(nt), &read, nullptr)
            && nt.Signature == IMAGE_NT_SIGNATURE
            && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64) {
            ok = true;
        }
    }
    CloseHandle(file);
    if (!ok && error) *error = L"镜像不是 x64 PE: " + path;
    return ok;
}

bool moduleLoaded(DWORD pid, const std::wstring &modulePath, std::wstring *loadedPath)
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExePath, modulePath.c_str()) == 0) {
                found = true;
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (found && loadedPath) *loadedPath = entry.szExePath;
    return found;
}

struct TargetInfo {
    DWORD pid = 0;
    std::wstring imagePath;
    HANDLE handle = INVALID_HANDLE_VALUE;

    ~TargetInfo()
    {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};

bool openTarget(const Options &options, TargetInfo *info)
{
    info->pid = findTargetProcess(options.target);
    if (!info->pid) {
        log(L"目标进程未运行: " + options.target, true);
        return false;
    }

    info->handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE,
                               info->pid);
    if (info->handle == INVALID_HANDLE_VALUE) {
        log(L"无法查询目标进程（权限不足或已退出）", true);
        return false;
    }

    wchar_t path[MAX_PATH] = {};
    DWORD length = static_cast<DWORD>(std::size(path));
    if (!QueryFullProcessImageNameW(info->handle, 0, path, &length)) {
        log(L"无法读取目标镜像路径", true);
        return false;
    }
    info->imagePath.assign(path, length);
    log(L"target pid=" + std::to_wstring(info->pid) + L" image=" + info->imagePath);

    // 只允许系统目录里的 explorer.exe，避免被当成通用注入器使用。
    if (options.strictTargetPath && _wcsicmp(info->imagePath.c_str(), kExplorerPath) != 0) {
        log(L"目标路径不是 " + std::wstring(kExplorerPath) + L"，已拒绝注入（可用 --allow-any-path 仅在排障时跳过）",
            true);
        return false;
    }

    BOOL wow64 = FALSE;
    if (IsWow64Process(info->handle, &wow64) && wow64) {
        log(L"目标是 32 位进程，当前只支持 x64", true);
        return false;
    }
    return true;
}

bool injectPlugin(const Options &options, const TargetInfo &info)
{
    const std::wstring dll = options.dll;
    if (_wcsnicmp(dll.c_str(), L"\\\\?\\", 4) != 0 && dll.find(L":\\") == std::wstring::npos) {
        log(L"插件 DLL 需要绝对路径: " + dll, true);
        return false;
    }
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log(L"插件 DLL 不存在: " + dll, true);
        return false;
    }
    std::wstring error;
    if (!imageIsX64(dll, &error)) {
        log(error, true);
        return false;
    }

    std::wstring loaded;
    if (moduleLoaded(info.pid, dll, &loaded)) {
        log(L"插件已加载，跳过重复注入: " + loaded);
        return true;
    }

    const HANDLE process = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE,
        FALSE, info.pid);
    if (!process) {
        log(L"OpenProcess 失败: win32=" + std::to_wstring(GetLastError()), true);
        return false;
    }

    const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void *remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE,
                                 PAGE_READWRITE);
    bool ok = false;
    if (!remote) {
        log(L"VirtualAllocEx 失败: win32=" + std::to_wstring(GetLastError()), true);
    } else if (!WriteProcessMemory(process, remote, dll.c_str(), bytes, nullptr)) {
        log(L"WriteProcessMemory 失败: win32=" + std::to_wstring(GetLastError()), true);
    } else {
        const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
        const auto loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(
            GetProcAddress(kernel32, "LoadLibraryW"));
        const HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLibrary, remote, 0,
                                                 nullptr);
        if (!thread) {
            log(L"CreateRemoteThread 失败: win32=" + std::to_wstring(GetLastError()), true);
        } else {
            WaitForSingleObject(thread, 10000);
            CloseHandle(thread);
            ok = moduleLoaded(info.pid, dll, nullptr);
            log(ok ? L"注入成功" : L"注入后未在目标模块列表中找到插件 DLL", !ok);
        }
    }

    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    CloseHandle(process);
    return ok;
}

// 一条命令 = 连上插件的管道 -> 收发一行 -> 关闭。插件就是服务端，
// 所以“连不上”直接等于“插件没在运行”。
int talkToPlugin(const Options &options, const std::string &payload, const std::string &expect,
                 bool waitForUnload)
{
    // 管道名带目标进程 ID：不同目标进程各有一份插件实例。
    const DWORD targetPid = findTargetProcess(options.target);
    std::wstring error;
    const HANDLE pipe = shellpipe::connectToServer(targetPid, 2000, &error);
    if (pipe == INVALID_HANDLE_VALUE) {
        log(L"未连接到插件（未注入或已卸载）: " + error, true);
        return 3;
    }

    std::string reply;
    // BYE 不需要回执：插件会立刻自卸载，连接随即断开，读回执只会拿到
    // ERROR_NO_DATA。expect 为空即不回执。
    const bool expectReply = !expect.empty();
    bool ok = shellpipe::writeLine(pipe, payload, &error);
    if (ok && expectReply) {
        ok = shellpipe::readLine(pipe, 5000, &reply, &error);
        if (ok) {
            log(L"应答: " + std::wstring(reply.begin(), reply.end()));
            ok = reply.rfind(expect, 0) == 0;
        }
    }
    if (!ok) log(L"通信失败: " + error, true);
    shellpipe::close(pipe);

    if (ok && waitForUnload) {
        Sleep(1500);
        std::wstring loaded;
        const bool still = moduleLoaded(findTargetProcess(options.target), options.dll, &loaded);
        ok = !still;
        log(still ? L"插件 DLL 仍在目标进程中" : L"插件 DLL 已卸载");
    }
    return ok ? 0 : 1;
}

// 普通窗口的窗口层 accent。实测：资源管理器窗口有效，任务栏那类 XAML island 无效。
struct AccentPolicy {
    int state;
    int flags;
    int gradientColor;
    int animationId;
};

struct WindowCompositionAttributeData {
    int attribute;
    void *data;
    unsigned long dataSize;
};

using SetWindowCompositionAttributeFn = int(WINAPI *)(HWND, WindowCompositionAttributeData *);

bool applyWindowAccent(HWND window, int mode, unsigned long tintAbgr, unsigned long opacity)
{
    static SetWindowCompositionAttributeFn setAttribute = [] {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32 ? reinterpret_cast<SetWindowCompositionAttributeFn>(
                            GetProcAddress(user32, "SetWindowCompositionAttribute"))
                      : nullptr;
    }();
    if (!setAttribute) return false;

    AccentPolicy policy{};
    switch (mode) {
    case 1: policy.state = 2; break;   // 透明渐变
    case 2: policy.state = 3; break;   // 模糊
    case 3: policy.state = 4; break;   // 亚克力
    default: policy.state = 0; break;  // 关闭（还原）
    }
    // ⚠️ 文件夹窗口（普通 Win32 窗口）**必须 flags=2** —— 和任务栏**正好相反**！
    // 实测对照：flags=2 时四个模式全部生效；改成 0（或按模式分 0/0x13）后**全部无变化**
    // （luma 恒 64）。任务栏那边要 0/0x13，这两个场景的配方不能互相照搬。
    policy.flags = 2;
    // tint + alpha 是必须的：它决定"磨砂的浓度和色调"。
    // tint 用中性色（深色 #202020 / 浅色 #F3F3F3）—— **绝对不要用 Windows 强调色**，
    // 否则整窗被染成强调色（第一次实测就是整窗发亮发蓝，任务栏那边也翻过同样的车）。
    policy.gradientColor = static_cast<int>((opacity << 24) | (tintAbgr & 0x00FFFFFFul));

    WindowCompositionAttributeData data{};
    data.attribute = 19;  // WCA_ACCENT_POLICY
    data.data = &policy;
    data.dataSize = sizeof(policy);
    return setAttribute(window, &data) != 0;
}

struct WindowEffectState {
    int mode = 0;
    unsigned long tint = 0;
    unsigned long opacity = 200;
};

int applyWindowEffects(const WindowEffectState &state)
{
    struct EnumContext {
        int mode;
        unsigned long tint;
        unsigned long opacity;
        int applied;
    } context{state.mode, state.tint, state.opacity, 0};

    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            auto *ctx = reinterpret_cast<EnumContext *>(param);
            wchar_t className[64] = {};
            GetClassNameW(window, className, ARRAYSIZE(className));
            if (wcscmp(className, L"CabinetWClass") == 0 || wcscmp(className, L"ExploreWClass") == 0) {
                if (applyWindowAccent(window, ctx->mode, ctx->tint, ctx->opacity)) ++ctx->applied;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    return context.applied;
}

// "mode=3;opacity=200;tint=0x1C1C20" 形式的小解析器。
WindowEffectState parseWindowEffect(const std::wstring &text)
{
    WindowEffectState state;
    size_t cursor = 0;
    while (cursor < text.size()) {
        const size_t end = text.find(L';', cursor);
        const std::wstring token =
            text.substr(cursor, end == std::wstring::npos ? std::wstring::npos : end - cursor);
        const size_t equals = token.find(L'=');
        if (equals != std::wstring::npos) {
            const std::wstring key = token.substr(0, equals);
            const std::wstring value = token.substr(equals + 1);
            if (key == L"mode") state.mode = _wtoi(value.c_str());
            else if (key == L"opacity") state.opacity = wcstoul(value.c_str(), nullptr, 10);
            else if (key == L"tint") state.tint = wcstoul(value.c_str(), nullptr, 0);
        }
        if (end == std::wstring::npos) break;
        cursor = end + 1;
    }
    return state;
}

int runWindowEffect(const Options &options)
{
    const WindowEffectState state = parseWindowEffect(options.windowEffect);
    log(L"window-effect mode=" + std::to_wstring(state.mode) + L" opacity="
        + std::to_wstring(state.opacity) + L" tint=0x"
        + std::to_wstring(state.tint & 0x00FFFFFFul));

    if (options.watchMs <= 0) {
        const int applied = applyWindowEffects(state);
        log(L"已应用窗口数: " + std::to_wstring(applied), applied == 0);
        return applied > 0 ? 0 : 1;
    }

    // 常驻看护：新开的资源管理器窗口也要跟上；父进程（Canvas）退出就结束。
    for (;;) {
        applyWindowEffects(state);
        Sleep(static_cast<DWORD>(options.watchMs));
        if (options.parentPid) {
            const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, options.parentPid);
            if (!parent) break;
            const DWORD wait = WaitForSingleObject(parent, 0);
            CloseHandle(parent);
            if (wait == WAIT_OBJECT_0) break;
        }
    }
    log(L"窗口看护退出");
    return 0;
}

bool parseOptions(int argc, wchar_t **argv, Options *options)
{
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument(argv[index]);
        if (argument == L"--inject") options->inject = true;
        else if (argument == L"--status") options->status = true;
        else if (argument == L"--restore") options->restore = true;
        else if (argument == L"--unload") options->unload = true;
        else if (argument == L"--window-effect" && index + 1 < argc) options->windowEffect = argv[++index];
        else if (argument == L"--watch" && index + 1 < argc) options->watchMs = _wtoi(argv[++index]);
        else if (argument == L"--parent" && index + 1 < argc) options->parentPid = wcstoul(argv[++index], nullptr, 10);
        else if (argument == L"--allow-any-path") options->strictTargetPath = false;
        else if (argument == L"--target" && index + 1 < argc) options->target = argv[++index];
        else if (argument == L"--dll" && index + 1 < argc) options->dll = argv[++index];
        else if (argument == L"--state" && index + 1 < argc) options->state = argv[++index];
        else {
            printUsage();
            return false;
        }
    }
    if (options->dll.empty()) {
        options->dll = executableDirectory() + L"\\CanvasExplorerProbe.dll";
    }
    return true;
}

std::string narrow(const std::wstring &text)
{
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                          static_cast<int>(text.size()), nullptr, 0, nullptr,
                                          nullptr);
    std::string result(static_cast<size_t>(bytes), '\0');
    if (bytes > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                            result.data(), bytes, nullptr, nullptr);
    }
    return result;
}

}  // namespace

int wmain(int argc, wchar_t **argv)
{
    SetConsoleOutputCP(CP_UTF8);  // 让中文日志在终端里可读
    Options options;
    if (argc < 2 || !parseOptions(argc, argv, &options)) return 2;

    // 普通窗口磨砂：不需要目标进程，也不需要注入。
    if (!options.windowEffect.empty()) return runWindowEffect(options);

    log(L"canvas_shell_host dll=" + options.dll + L" target=" + options.target);

    TargetInfo info;
    if (!openTarget(options, &info)) return 4;
    log(L"pipe=" + shellpipe::shellPipeName(info.pid));

    std::wstring error;
    if (!imageIsX64(options.dll, &error) && !options.inject) {
        log(L"提示: " + error);
    }

    if (options.inject) {
        if (!injectPlugin(options, info)) return 1;
        // 插件在自己的线程里建管道，注入成功后需要重试几次才能连上。
        std::wstring error;
        HANDLE client = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 20 && client == INVALID_HANDLE_VALUE; ++attempt) {
            client = shellpipe::connectToServer(info.pid, 500, &error);
        }
        if (client == INVALID_HANDLE_VALUE) {
            log(L"注入成功但插件管道未就绪: " + error, true);
            return 3;
        }
        log(L"已连接插件");
        if (!options.state.empty()) {
            std::string reply;
            if (shellpipe::writeLine(client, "STATE " + narrow(options.state), nullptr)
                && shellpipe::readLine(client, 5000, &reply, &error)) {
                log(L"应答: " + std::wstring(reply.begin(), reply.end()));
            } else {
                log(L"下发主题状态失败: " + error, true);
            }
        }
        shellpipe::close(client);
        log(L"完成");
        return 0;
    }

    if (options.status) {
        // 判断依据只能是“管道能不能连上”：options.dll 在没给 --dll 时是默认的 probe，
        // 拿它去查模块名永远查不到，会把在线插件报成“未加载”（踩过）。
        std::wstring loaded;
        const bool moduleSeen = moduleLoaded(info.pid, options.dll, &loaded);
        if (moduleSeen) log(L"参照 DLL 已加载: " + loaded);
        return talkToPlugin(options, "PING", "PONG", false);
    }

    if (!options.state.empty()) return talkToPlugin(options, "STATE " + narrow(options.state), "OK", false);
    if (options.restore) return talkToPlugin(options, "RESTORE", "OK", false);
    if (options.unload) {
        // 不回执：插件收到 BYE 后立刻自卸载，回执包必然读不到。
        return talkToPlugin(options, "BYE", "", true);
    }

    printUsage();
    return 2;
}
