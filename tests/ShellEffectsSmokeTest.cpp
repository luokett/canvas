#include "shell/ShellTaskbarEffects.h"

#include <windows.h>

#include <cstdlib>
#include <cwchar>
#include <string>

namespace {

void printUsage()
{
    wprintf(L"Usage: shell_effects_smoke_test [options]\n"
            L"  --list                report taskbar targets and API availability only\n"
            L"  --mode <clear|blur|acrylic|system>\n"
            L"  --alpha <0..255>      acrylic tint opacity (default 96)\n"
            L"  --hold <ms>           keep the state, then restore (default 0)\n"
            L"  --restore             restore the default taskbar appearance\n");
}

bool parseMode(const wchar_t *text, ShellTaskbarMode *mode)
{
    if (wcscmp(text, L"clear") == 0) { *mode = ShellTaskbarMode::Clear; return true; }
    if (wcscmp(text, L"blur") == 0) { *mode = ShellTaskbarMode::Blur; return true; }
    if (wcscmp(text, L"acrylic") == 0) { *mode = ShellTaskbarMode::Acrylic; return true; }
    if (wcscmp(text, L"system") == 0) { *mode = ShellTaskbarMode::System; return true; }
    return false;
}

void report(const ShellTaskbarReport &result, const ShellThemeState &state)
{
    wprintf(L"windowsBuild=%lu api=%ls primary=%lu secondary=%lu xamlSurfaces=%lu applied=%lu "
            L"mode=%ls alpha=%lu win32Error=%lu\n",
            static_cast<unsigned long>(result.windowsBuild),
            result.apiAvailable ? L"yes" : L"no",
            static_cast<unsigned long>(result.primaryFound),
            static_cast<unsigned long>(result.secondaryFound),
            static_cast<unsigned long>(result.xamlSurfaces),
            static_cast<unsigned long>(result.applied),
            shell::taskbarModeName(static_cast<ShellTaskbarMode>(state.mode)),
            static_cast<unsigned long>(state.tintOpacity),
            static_cast<unsigned long>(result.win32Error));
}

}  // namespace

int wmain(int argc, wchar_t **argv)
{
    ShellThemeState state;
    state.enabled = 1;
    state.mode = static_cast<uint32_t>(ShellTaskbarMode::Clear);
    DWORD holdMs = 0;
    bool listOnly = false;

    for (int index = 1; index < argc; ++index) {
        const std::wstring argument(argv[index]);
        if (argument == L"--list") {
            listOnly = true;
        } else if (argument == L"--restore") {
            state.enabled = 0;
            state.mode = static_cast<uint32_t>(ShellTaskbarMode::System);
        } else if (argument == L"--mode" && index + 1 < argc) {
            ShellTaskbarMode mode = ShellTaskbarMode::System;
            if (!parseMode(argv[++index], &mode)) { printUsage(); return EXIT_FAILURE; }
            state.mode = static_cast<uint32_t>(mode);
        } else if (argument == L"--alpha" && index + 1 < argc) {
            state.tintOpacity = static_cast<uint32_t>(wcstoul(argv[++index], nullptr, 10)) & 0xFFu;
        } else if (argument == L"--hold" && index + 1 < argc) {
            holdMs = static_cast<DWORD>(wcstoul(argv[++index], nullptr, 10));
        } else {
            printUsage();
            return EXIT_FAILURE;
        }
    }

    if (listOnly) {
        state.enabled = 0;
        state.mode = static_cast<uint32_t>(ShellTaskbarMode::System);
    }

    const ShellTaskbarReport result = shell::applyTaskbarTheme(state);
    report(result, state);

    if (result.windowsBuild == 0) {
        fwprintf(stderr, L"Could not read the Windows build number.\n");
        return EXIT_FAILURE;
    }

    const bool ok = listOnly
        ? (result.primaryFound > 0)
        : (!state.enabled ? result.apiAvailable != 0 : result.applied > 0);

    if (holdMs > 0) {
        Sleep(holdMs);
        shell::restoreAllTaskbars();
        wprintf(L"restored\n");
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
