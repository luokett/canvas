#pragma once

#include <windows.h>

#include <string>

// 宿主 <-> 注入插件的本地管道。管道名由“当前用户 SID + 会话 ID + 目标进程 ID”推导，
// 两端各自算一次，不通过命令行传递，因此不会监听全局管道。
//
// 加上目标进程 ID 是必需的：Explorer、设置、通知中心等进程各自注入一份插件，
// 只有一个共享名字的话，第二个进程会因管道名被占而坐不下去。
//
// 方向：插件（目标进程内）做服务端，宿主做客户端。
// 这样“管道是否存在”就等于“插件是否在运行”，宿主可以反复连、随时断开，
// 也不会出现两个宿主争同一个管道名的情况。
namespace shellpipe {

// \\.\pipe\DesktopCanvas.ShellHost.v1.<sessionId>.<sidSuffix>.<targetPid>
std::wstring shellPipeName(unsigned long targetPid);

// 插件侧：建立单实例服务管道（ACL 只允许当前用户和 SYSTEM，拒绝远程客户端）。
// 注意：服务端句柄本身就是连接句柄，服务完一个客户端后只能
// disconnectServer() 复位，绝不能再 close()，否则管道名会消失。
HANDLE createServer(unsigned long targetPid, std::wstring *error);

// 插件侧：阻塞等待宿主连接。返回 true 表示已连接，可以开始收发。
// 用阻塞模式是因为对已断开的实例 PeekNamedPipe 会立刻成功，
// 轮询等客户端会陷入假阳性自旋。需要空闲期可中断时改用重叠 I/O。
bool connectClient(HANDLE server, std::wstring *error);

// 宿主侧：连接插件；插件未注入时快速失败。
HANDLE connectToServer(unsigned long targetPid, unsigned timeoutMs, std::wstring *error);

// 行协议：一行一条消息，UTF-8，\n 结尾，单行上限 4 KiB。
bool writeLine(HANDLE pipe, const std::string &line, std::wstring *error);
bool readLine(HANDLE pipe, unsigned timeoutMs, std::string *line, std::wstring *error);

// 服务端专用：把实例从上一个连接断开，否则无法再次监听。
// 客户端断开后必须调用，返回 true 表示可以继续 acceptClient。
bool disconnectServer(HANDLE server);

// 只关句柄：不 flush、不 disconnect（对端已退出时那两步会阻塞）。
void close(HANDLE pipe);

}  // namespace shellpipe
