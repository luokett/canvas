// 注入测试用的无害目标进程：只打印自己的 pid 然后等待。
// 先用它验证 CanvasShellHost 的注入/管道/卸载链路，再对 explorer.exe 动手。

#include <windows.h>

#include <cstdio>

int wmain(int argc, wchar_t **argv)
{
    DWORD seconds = 60;
    if (argc > 1) seconds = wcstoul(argv[1], nullptr, 10);
    wprintf(L"sleeper pid=%lu seconds=%lu\n", static_cast<unsigned long>(GetCurrentProcessId()),
            static_cast<unsigned long>(seconds));
    fflush(stdout);
    Sleep(seconds * 1000);
    wprintf(L"sleeper exiting\n");
    return 0;
}
