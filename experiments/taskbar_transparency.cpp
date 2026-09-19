#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <string>
#include <cstdlib>
#include <string_view>

namespace {

// SetWindowCompositionAttribute is an undocumented but widely used Windows
// composition entry point. Resolve it dynamically so the tool still starts
// cleanly if a future Windows version removes the export.
enum class AccentState : int {
    Disabled = 0,
    EnableTransparentGradient = 2,
    EnableBlurBehind = 3,
    EnableAcrylicBlurBehind = 4,
};

struct AccentPolicy {
    AccentState state;
    DWORD flags;
    DWORD gradientColor;
    DWORD animationId;
};

struct WindowCompositionAttributeData {
    int attribute;
    void *data;
    SIZE_T sizeOfData;
};

using SetWindowCompositionAttributeFn = BOOL(WINAPI *)(
    HWND,
    WindowCompositionAttributeData *);

constexpr int kWcaAccentPolicy = 19;

struct Options {
    AccentState state = AccentState::EnableTransparentGradient;
    BYTE alpha = 0;
    bool watch = false;
    DWORD intervalMs = 1000;
};

DWORD accentFlags(const Options &options)
{
    // TranslucentTB uses flags=2 for the legacy transparent/blur states and
    // flags=0 for Acrylic. Win11 may silently ignore the wrong combination.
    return options.state == AccentState::EnableAcrylicBlurBehind ? 0u : 2u;
}

SetWindowCompositionAttributeFn compositionSetter()
{
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32
        ? reinterpret_cast<SetWindowCompositionAttributeFn>(
              GetProcAddress(user32, "SetWindowCompositionAttribute"))
        : nullptr;
}

BOOL CALLBACK applyToSecondaryTaskbars(HWND window, LPARAM parameter)
{
    wchar_t className[64] = {};
    GetClassNameW(window, className, static_cast<int>(std::size(className)));
    if (wcscmp(className, L"Shell_SecondaryTrayWnd") == 0) {
        auto *options = reinterpret_cast<Options *>(parameter);
        const auto setter = compositionSetter();
        if (setter) {
            AccentPolicy policy{options->state, accentFlags(*options),
                                 static_cast<DWORD>(options->alpha) << 24, 0};
            WindowCompositionAttributeData data{
                kWcaAccentPolicy, &policy, sizeof(policy)};
            setter(window, &data);
        }
    }
    return TRUE;
}

bool applyToTaskbar(HWND taskbar, const Options &options)
{
    const auto setter = compositionSetter();
    if (!setter || !taskbar) return false;

    AccentPolicy policy{options.state, accentFlags(options),
                        static_cast<DWORD>(options.alpha) << 24, 0};
    WindowCompositionAttributeData data{
        kWcaAccentPolicy, &policy, sizeof(policy)};
    return setter(taskbar, &data) != FALSE;
}

bool applyToAllTaskbars(const Options &options)
{
    Options callbackOptions = options;
    bool found = false;
    const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (primary) found = applyToTaskbar(primary, options) || found;

    EnumWindows(applyToSecondaryTaskbars,
                reinterpret_cast<LPARAM>(&callbackOptions));
    return found || primary != nullptr;
}

bool parseByte(std::wstring_view text, BYTE *value)
{
    if (text.empty()) return false;
    wchar_t *end = nullptr;
    const std::wstring copy(text);
    const unsigned long parsed = std::wcstoul(copy.c_str(), &end, 10);
    if (!end || *end != L'\0' || parsed > 255) return false;
    *value = static_cast<BYTE>(parsed);
    return true;
}

bool parseOptions(int argc, wchar_t **argv, Options *options)
{
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view argument(argv[index]);
        if (argument == L"--clear") {
            options->state = AccentState::EnableTransparentGradient;
            options->alpha = 0;
        } else if (argument == L"--blur") {
            options->state = AccentState::EnableBlurBehind;
            options->alpha = 0;
        } else if (argument == L"--acrylic") {
            options->state = AccentState::EnableAcrylicBlurBehind;
            options->alpha = 96;
            if (index + 1 < argc && argv[index + 1][0] != L'-') {
                if (!parseByte(argv[++index], &options->alpha)) return false;
            }
        } else if (argument == L"--restore") {
            options->state = AccentState::Disabled;
            options->alpha = 0;
        } else if (argument == L"--watch") {
            options->watch = true;
        } else if (argument == L"--interval" && index + 1 < argc) {
            const unsigned long interval = std::wcstoul(argv[++index], nullptr, 10);
            options->intervalMs = static_cast<DWORD>(std::max(100UL, interval));
        } else {
            return false;
        }
    }
    return true;
}

void printUsage()
{
    wprintf(L"Usage: taskbar_transparency.exe [mode] [options]\n"
            L"  --clear                 transparent taskbar (default)\n"
            L"  --acrylic [alpha]       acrylic taskbar, alpha 0..255\n"
            L"  --blur                  blur taskbar\n"
            L"  --restore               restore normal taskbar rendering\n"
            L"  --watch                 reapply after Explorer recreates taskbar\n"
            L"  --interval <ms>         polling interval for --watch\n");
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
    Options options;
    if (!parseOptions(argc, argv, &options)) {
        printUsage();
        return EXIT_FAILURE;
    }

    if (!applyToAllTaskbars(options)) {
        fwprintf(stderr, L"Could not find or modify the Windows taskbar.\n");
        return EXIT_FAILURE;
    }

    if (options.watch) {
        for (;;) {
            Sleep(options.intervalMs);
            applyToAllTaskbars(options);
        }
    }
    return EXIT_SUCCESS;
}
