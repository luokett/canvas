#include <windows.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfplay.h>
#include <propvarutil.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {
constexpr UINT kControlMessage = WM_APP + 1;
constexpr UINT kPlaybackEndedMessage = WM_APP + 2;

struct CropSettings {
    double scale = 1.0;
    double panX = 0.0;
    double panY = 0.0;
};

struct AppState;

class MediaCallback final : public IMFPMediaPlayerCallback {
public:
    explicit MediaCallback(AppState *app) : m_app(app) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_references; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG references = --m_references;
        if (!references) delete this;
        return references;
    }
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER *event) override;

private:
    ULONG m_references = 1;
    AppState *m_app = nullptr;
};

struct AppState {
    HWND window = nullptr;
    HWND parent = nullptr;
    IMFPMediaPlayer *player = nullptr;
    CropSettings crop;
    float rate = 1.0f;
    bool closing = false;

    bool syncToParent()
    {
        if (!window || !parent || !IsWindow(parent)) return false;
        RECT bounds{};
        if (!GetClientRect(parent, &bounds)) return false;
        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        if (width <= 0 || height <= 0) return false;

        RECT parentRect{};
        RECT current{};
        if (!GetWindowRect(parent, &parentRect) || !GetWindowRect(window, &current)) return false;
        const bool geometryMatches = current.left == parentRect.left && current.top == parentRect.top
            && current.right == parentRect.left + width && current.bottom == parentRect.top + height;
        if (geometryMatches) return false;

        SetWindowPos(window, HWND_TOP, 0, 0, width, height,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        return true;
    }

    void applyCrop()
    {
        if (!player) return;
        syncToParent();
        SIZE videoSize{};
        SIZE aspectSize{};
        if (FAILED(player->GetNativeVideoSize(&videoSize, &aspectSize)) ||
            videoSize.cx <= 0 || videoSize.cy <= 0) return;

        RECT bounds{};
        GetClientRect(window, &bounds);
        const double destinationAspect = bounds.bottom > 0
            ? static_cast<double>(bounds.right) / bounds.bottom
            : static_cast<double>(videoSize.cx) / videoSize.cy;
        const double sourceAspect = static_cast<double>(videoSize.cx) / videoSize.cy;
        double baseWidth = 1.0;
        double baseHeight = 1.0;
        double baseX = 0.0;
        double baseY = 0.0;
        if (sourceAspect < destinationAspect) {
            baseHeight = sourceAspect / destinationAspect;
            baseY = (1.0 - baseHeight) / 2.0;
        } else if (sourceAspect > destinationAspect) {
            baseWidth = destinationAspect / sourceAspect;
            baseX = (1.0 - baseWidth) / 2.0;
        }

        const double width = baseWidth / std::max(1.0, crop.scale);
        const double height = baseHeight / std::max(1.0, crop.scale);
        const float left = static_cast<float>(baseX + (baseWidth - width) * (100.0 - crop.panX) / 200.0);
        const float top = static_cast<float>(baseY + (baseHeight - height) * (100.0 - crop.panY) / 200.0);
        const float right = static_cast<float>(baseX + (baseWidth - width) * (100.0 - crop.panX) / 200.0 + width);
        const float bottom = static_cast<float>(baseY + (baseHeight - height) * (100.0 - crop.panY) / 200.0 + height);
        MFVideoNormalizedRect source{left, top, right, bottom};
        player->SetVideoSourceRect(&source);
        player->SetRate(rate);
    }
};

struct ControlMessage {
    enum Type { Pause, Play, Rate, Crop, Close } type;
    CropSettings crop;
    float rate = 1.0f;
};

HRESULT STDMETHODCALLTYPE MediaCallback::QueryInterface(REFIID iid, void **object)
{
    if (!object) return E_POINTER;
    *object = nullptr;
    if (iid == IID_IUnknown || iid == __uuidof(IMFPMediaPlayerCallback)) {
        *object = static_cast<IMFPMediaPlayerCallback *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

void STDMETHODCALLTYPE MediaCallback::OnMediaPlayerEvent(MFP_EVENT_HEADER *event)
{
    if (!event || !m_app) return;
    if (event->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED) {
        PostMessageW(m_app->window, kPlaybackEndedMessage, 0, 0);
    } else if (event->eEventType == MFP_EVENT_TYPE_ERROR) {
        PostMessageW(m_app->window, WM_CLOSE, 0, 0);
    } else if (event->eEventType == MFP_EVENT_TYPE_MEDIAITEM_SET) {
        PostMessageW(m_app->window, kControlMessage, 0, 0);
    }
}

LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto *app = reinterpret_cast<AppState *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<CREATESTRUCTW *>(lParam);
        app = static_cast<AppState *>(create->lpCreateParams);
        app->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }

    switch (message) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case kControlMessage: {
        auto *control = reinterpret_cast<ControlMessage *>(lParam);
        if (control) {
            if (control->type == ControlMessage::Pause) app->player->Pause();
            if (control->type == ControlMessage::Play) app->player->Play();
            if (control->type == ControlMessage::Rate) {
                app->rate = control->rate;
                app->player->SetRate(app->rate);
            }
            if (control->type == ControlMessage::Crop) {
                app->crop = control->crop;
                app->applyCrop();
            }
            if (control->type == ControlMessage::Close) DestroyWindow(window);
            delete control;
        } else if (app && app->player) {
            app->applyCrop();
        }
        return 0;
    }
    case kPlaybackEndedMessage:
        if (app && app->player) {
            PROPVARIANT position;
            PropVariantInit(&position);
            position.vt = VT_I8;
            position.hVal.QuadPart = 0;
            app->player->SetPosition(MFP_POSITIONTYPE_100NS, &position);
            PropVariantClear(&position);
            app->player->Play();
        }
        return 0;
    case WM_SIZE:
        if (app && app->player) app->applyCrop();
        return DefWindowProcW(window, message, wParam, lParam);
    case WM_TIMER:
        if (app && app->parent && app->syncToParent()) app->applyCrop();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (app) app->closing = true;
        KillTimer(window, 1);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

bool parseNumber(const std::wstring &value, double *result)
{
    if (!result) return false;
    try {
        size_t consumed = 0;
        *result = std::stod(value, &consumed);
        return consumed == value.size();
    } catch (...) {
        return false;
    }
}

} // namespace

int main()
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    if (argc < 3) return 2;

    std::wstring path;
    uintptr_t parentValue = 0;
    AppState app;
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument == L"--parent" && index + 1 < argc) {
            parentValue = _wcstoui64(argv[++index], nullptr, 0);
        } else if (argument == L"--scale" && index + 1 < argc) {
            parseNumber(argv[++index], &app.crop.scale);
        } else if (argument == L"--pan-x" && index + 1 < argc) {
            parseNumber(argv[++index], &app.crop.panX);
        } else if (argument == L"--pan-y" && index + 1 < argc) {
            parseNumber(argv[++index], &app.crop.panY);
        } else if (argument == L"--rate" && index + 1 < argc) {
            double rate = 1.0;
            parseNumber(argv[++index], &rate);
            app.rate = static_cast<float>(rate);
        } else if (path.empty()) {
            path = argument;
        }
    }
    if (path.empty()) return 2;

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(comResult)) return 3;
    if (FAILED(MFStartup(MF_VERSION))) {
        CoUninitialize();
        return 4;
    }

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = windowProcedure;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"DesktopCanvasMfVideoWindow";
    RegisterClassW(&windowClass);

    app.parent = reinterpret_cast<HWND>(parentValue);
    // The video surface is display-only. WS_DISABLED prevents it from entering
    // the mouse/focus path; WS_EX_TRANSPARENT is intentionally not used because
    // it changes sibling paint ordering rather than providing mouse pass-through.
    const DWORD style = (app.parent ? WS_CHILD : WS_POPUP) | WS_DISABLED;
    app.window = CreateWindowExW(0, windowClass.lpszClassName, L"Desktop Canvas Video",
                                 style, 0, 0, 1, 1, app.parent, nullptr,
                                 windowClass.hInstance, &app);
    if (!app.window) {
        MFShutdown();
        CoUninitialize();
        return 5;
    }

    const LONG_PTR extendedStyle = GetWindowLongPtrW(app.window, GWL_EXSTYLE);
    SetWindowLongPtrW(app.window, GWL_EXSTYLE,
                      extendedStyle | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
    EnableWindow(app.window, FALSE);

    if (app.parent) {
        app.syncToParent();
        SetTimer(app.window, 1, 500, nullptr);
    }

    auto *callback = new MediaCallback(&app);
    const HRESULT createResult = MFPCreateMediaPlayer(path.c_str(), FALSE, MFP_OPTION_NONE,
                                                       callback, app.window, &app.player);
    callback->Release();
    if (FAILED(createResult)) {
        DestroyWindow(app.window);
        MFShutdown();
        CoUninitialize();
        return 6;
    }

    // Wallpaper playback is silent by default. This also avoids decoding and
    // routing large PCM tracks when a source video carries an audio stream.
    app.player->SetMute(TRUE);
    app.applyCrop();
    app.player->Play();
    ShowWindow(app.window, SW_SHOW);
    UpdateWindow(app.window);
    std::cout << "HWND=" << reinterpret_cast<uintptr_t>(app.window) << std::endl;

    std::atomic_bool running = true;
    std::thread commandReader([&] {
        std::string line;
        while (running && std::getline(std::cin, line)) {
            std::istringstream input(line);
            std::string command;
            input >> command;
            auto *control = new ControlMessage{};
            if (command == "pause") control->type = ControlMessage::Pause;
            else if (command == "play") control->type = ControlMessage::Play;
            else if (command == "rate") {
                control->type = ControlMessage::Rate;
                input >> control->rate;
            } else if (command == "crop") {
                control->type = ControlMessage::Crop;
                input >> control->crop.scale >> control->crop.panX >> control->crop.panY;
            } else if (command == "stop") control->type = ControlMessage::Close;
            else { delete control; continue; }
            PostMessageW(app.window, kControlMessage, 0, reinterpret_cast<LPARAM>(control));
        }
    });

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    running = false;
    commandReader.detach();
    if (app.player) {
        app.player->Shutdown();
        app.player->Release();
    }
    MFShutdown();
    CoUninitialize();
    return 0;
}
