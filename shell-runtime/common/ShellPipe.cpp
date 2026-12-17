#include "ShellPipe.h"

#include <sddl.h>

#include <cstdio>
#include <vector>

namespace {

constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\DesktopCanvas.ShellHost.v1";
constexpr unsigned kMaxLine = 4096;

std::wstring currentUserSidString()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    std::wstring sid;
    if (GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        auto *user = reinterpret_cast<TOKEN_USER *>(buffer.data());
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(user->User.Sid, &text)) {
            sid = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return sid;
}

DWORD currentSessionId()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return session;
}

// 只把接入权限给当前用户（外加 SYSTEM，便于排障服务读取）。
// 管道同时带 PIPE_REJECT_REMOTE_CLIENTS，避免被远程命名管道访问。
std::wstring pipeSddl()
{
    const std::wstring sid = currentUserSidString();
    if (sid.empty()) return {};
    return L"D:P(A;;GA;;;" + sid + L")(A;;GA;;;SY)";
}

std::wstring formatError(DWORD code)
{
    wchar_t buffer[256] = {};
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
        buffer, static_cast<DWORD>(std::size(buffer)), nullptr);
    std::wstring text = length ? std::wstring(buffer, length) : L"";
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) text.pop_back();
    wchar_t suffix[32] = {};
    swprintf(suffix, std::size(suffix), L" (win32=%lu)", static_cast<unsigned long>(code));
    return text + suffix;
}

bool waitReadable(HANDLE pipe, unsigned timeoutMs, std::wstring *error)
{
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
            if (error) *error = formatError(GetLastError());
            return false;
        }
        if (available > 0) return true;
        if (GetTickCount64() >= deadline) {
            if (error) *error = L"读取超时";
            return false;
        }
        // ponytail: 轮询等待，协议只有几条命令时够用；命令变多或需要并发时换成
        // 重叠 I/O + WaitForMultipleObjects。
        Sleep(20);
    }
}

}  // namespace

namespace shellpipe {

std::wstring shellPipeName(unsigned long targetPid)
{
    wchar_t name[256] = {};
    const std::wstring sid = currentUserSidString();
    // SID 里的 '-' 换成 '_' 只是可读性处理，去掉前缀 "S-1-5-" 缩短长度。
    std::wstring shortSid = sid;
    if (shortSid.rfind(L"S-1-5-", 0) == 0) shortSid = shortSid.substr(6);
    for (wchar_t &ch : shortSid) {
        if (ch == L'-') ch = L'_';
    }
    // MinGW 的宽 printf 里 %s 是窄字符串，宽参数必须写 %ls。
    swprintf(name, std::size(name), L"%ls.%lu.%ls.%lu", kPipePrefix,
             static_cast<unsigned long>(currentSessionId()), shortSid.c_str(), targetPid);
    return name;
}

HANDLE createServer(unsigned long targetPid, std::wstring *error)
{
    const std::wstring sddl = pipeSddl();
    if (sddl.empty()) {
        if (error) *error = L"无法读取当前用户 SID";
        return INVALID_HANDLE_VALUE;
    }

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        if (error) *error = formatError(GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;

    const std::wstring name = shellPipeName(targetPid);
    // 不加 FILE_FLAG_FIRST_PIPE_INSTANCE：上一端的句柄可能还在释放中，
    // 直接重试比拿一个瞬时 ERROR_PIPE_BUSY 更稳。max instances = 1，
    // 因此第二个宿主天然建不出实例，不会出现双服务端。
    for (int attempt = 0; attempt < 10; ++attempt) {
        const HANDLE pipe = CreateNamedPipeW(
            name.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, kMaxLine * 4, kMaxLine * 4, 0, &attributes);
        if (pipe != INVALID_HANDLE_VALUE) {
            LocalFree(descriptor);
            return pipe;
        }
        const DWORD lastError = GetLastError();
        if (lastError != ERROR_PIPE_BUSY) {
            if (error) *error = formatError(lastError);
            LocalFree(descriptor);
            return INVALID_HANDLE_VALUE;
        }
        Sleep(200);
    }
    LocalFree(descriptor);
    if (error) *error = L"管道名被占用（可能已有宿主在运行）";
    return INVALID_HANDLE_VALUE;
}

bool connectClient(HANDLE server, std::wstring *error)
{
    if (server == INVALID_HANDLE_VALUE) {
        if (error) *error = L"管道未建立";
        return false;
    }
    if (!ConnectNamedPipe(server, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
        if (error) *error = formatError(GetLastError());
        return false;
    }
    return true;
}

HANDLE connectToServer(unsigned long targetPid, unsigned timeoutMs, std::wstring *error)
{
    const std::wstring name = shellPipeName(targetPid);
    if (!WaitNamedPipeW(name.c_str(), timeoutMs)) {
        if (error) *error = formatError(GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    const HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error) *error = formatError(GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    return pipe;
}

bool writeLine(HANDLE pipe, const std::string &line, std::wstring *error)
{
    if (line.size() > kMaxLine) {
        if (error) *error = L"单行超出 4 KiB";
        return false;
    }
    std::string payload = line + "\n";
    DWORD written = 0;
    if (!WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr)
        || written != payload.size()) {
        if (error) *error = formatError(GetLastError());
        return false;
    }
    return true;
}

bool readLine(HANDLE pipe, unsigned timeoutMs, std::string *line, std::wstring *error)
{
    line->clear();
    if (!waitReadable(pipe, timeoutMs, error)) return false;

    // 逐字节读到换行：字节模式下 PeekNamedPipe 只报总量，读到多余内容需要缓存，
    // 这里用一次性读取 + 内部缓冲折中（协议是请求/响应，不会黏包多条）。
    char buffer[kMaxLine] = {};
    DWORD read = 0;
    if (!ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr)) {
        if (error) *error = formatError(GetLastError());
        return false;
    }
    std::string text(buffer, read);
    const size_t newline = text.find('\n');
    *line = text.substr(0, newline == std::string::npos ? text.size() : newline);
    while (!line->empty() && (line->back() == '\r')) line->pop_back();
    return true;
}

bool disconnectServer(HANDLE server)
{
    if (server == INVALID_HANDLE_VALUE || !server) return false;
    // 一次连接结束后（即使是被动断开）必须断开实例，否则名字会消失、
    // 后续宿主一律连不上（表现为 win32=2 ERROR_FILE_NOT_FOUND）。
    return DisconnectNamedPipe(server) != FALSE;
}

void close(HANDLE pipe)
{
    if (pipe == INVALID_HANDLE_VALUE || !pipe) return;
    // 只关句柄：FlushFileBuffers 在对端退出后会在客户端句柄上长期阻塞，
    // DisconnectNamedPipe 在客户端句柄上也可能阻塞；任一处卡住都会让管道名
    // 一直保持 ERROR_PIPE_BUSY，后续命令再也建不出服务端。
    CloseHandle(pipe);
}

}  // namespace shellpipe
