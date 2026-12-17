// Canvas XAML 插件（MSVC / C++，阶段 1 的 XAML 深度样式载体）。
//
// 本阶段只做**只读探测**，不修改任何 XAML：
//   1. 复用 CanvasPluginApi（C ABI）+ ShellPipe（与 MinGW 宿主共用同一份实现）；
//   2. 作为 XAML 诊断 TAP DLL 导出 DllGetClassObject / DllCanUnloadNow；
//   3. 在目标进程内建立 XAML 诊断连接，把“哪个模块导出
//      InitializeXamlDiagnosticsEx、调用返回什么、TAP 是否被实例化、
//      site 提供哪些接口”写进日志；
//   4. 拿 IVisualTreeService3 挂 AdviseVisualTreeChange 回调，把 XAML 树
//      的类型/名称/父子关系转储进日志（仍然不修改任何元素）。
//
// 依据：Windows SDK 10.0.26100.0 um\xamlOM.h
//   HRESULT InitializeXamlDiagnosticsEx(LPCWSTR endPointName, DWORD pid,
//       LPCWSTR wszDllXamlDiagnostics, LPCWSTR wszTAPDllName, CLSID tapClsid,
//       LPCWSTR wszInitializationData);
//   interface IXamlDiagnostics { GetDispatcher, GetUiLayer, GetApplication, ... }
//   interface IVisualTreeService3 : IVisualTreeService2 ...

#include "../common/ShellPipe.h"
#include "../include/CanvasPluginApi.h"

#include <windows.h>
#include <initguid.h>
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <windows.graphics.effects.interop.h>

#include <docobj.h>
#include <inspectable.h>
#include <objbase.h>
#include <xamlOM.h>

#include <string>
#include <limits>
#include <vector>

// C++/WinRT：任务栏用的是系统 XAML（Windows.UI.Xaml.*），Windows SDK 自带投影，
// 不需要 WinAppSDK。用它持有 XAML 元素、设属性、并把工作封送到 XAML UI 线程。
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

// ===== 自建模糊（等价 Windhawk 的 WindhawkBlur / DynamicXamlBlurBrush）=====
//
// DWM 给任务栏的那层 backdrop 是 ~100px 级别的粗糊（观感=亚克力），玻璃要的细
// 边沿只能自己算：拿 backdrop 当源，过一遍高斯模糊，再和染色层做 SOURCE_OVER
// 合成（主题值：胶囊 BlurAmount=15 / 托盘=20，染色 0.2 / 0.4）。
//
// 这些效果类必须待在**具名**命名空间里：C++/WinRT 要求 guid_v 特化写在全局
// 作用域，而本文件主体包在匿名命名空间里，在那里写特化会直接 C2888。
namespace canvasfx {

namespace awge = ABI::Windows::Graphics::Effects;
namespace wf = winrt::Windows::Foundation;
using winrt::Windows::Graphics::Effects::IGraphicsEffect;
using winrt::Windows::Graphics::Effects::IGraphicsEffectSource;
using winrt::Windows::UI::Composition::Compositor;
using winrt::Windows::UI::Composition::CompositionBrush;
using winrt::Windows::UI::Composition::CompositionEffectSourceParameter;

// 主题里的模糊半径（LiquidGlass：胶囊 Background=15，托盘 ElementBackground=20）。
constexpr float kPillBlur = 15.0f;
constexpr float kTrayBlur = 20.0f;

// CreateEffectFactory 失败时把"compositor 到底调了哪些方法"打出来：全是 0 说明
// 它根本没碰我们的对象（问题在接口/工厂那一侧），有值说明是某个方法返回了错。
struct EffectTrace {
    int id = 0;
    int named = 0;
    int count = 0;
    int prop = 0;
    int sourceCount = 0;
    int source = 0;
    long lastHr = 0;

    std::wstring dump() const
    {
        wchar_t buffer[192] = {};
        swprintf(buffer, std::size(buffer),
                 L"调用 id=%d named=%d count=%d prop=%d srcCount=%d src=%d，最后 hr=0x%08lX",
                 id, named, count, prop, sourceCount, source,
                 static_cast<unsigned long>(lastHr));
        return buffer;
    }
};

// IGraphicsEffectD2D1Interop 的 IID 实测值。SDK 头只声明接口、没给 cppwinrt 的
// guid_v；MSVC 下主模板走 __uuidof，而 SDK 用的是带 DECLSPEC_UUID 的
// DECLARE_INTERFACE_IID_，所以这里应当正好是 2FC57384-A068-44D7。
std::wstring interopGuid()
{
    const auto &g = winrt::impl::guid_v<awge::IGraphicsEffectD2D1Interop>;
    wchar_t buffer[64] = {};
    swprintf(buffer, std::size(buffer), L"%08lX-%04X-%04X", g.Data1, g.Data2, g.Data3);
    return buffer;
}

// 高斯模糊：D2D1_GAUSSIANBLUR，属性按上游一样映射 BlurAmount / Optimization /
// BorderMode（少一个都会让 CreateEffectFactory 失败）。
struct GaussianBlurEffect
    : winrt::implements<GaussianBlurEffect, IGraphicsEffect, IGraphicsEffectSource,
                        awge::IGraphicsEffectD2D1Interop> {
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID *id) noexcept override
    {
        if (trace) ++trace->id;
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1GaussianBlur;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR propertyName, UINT *index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING *mapping) noexcept override
    {
        if (trace) ++trace->named;
        if (!propertyName || !index || !mapping) return E_INVALIDARG;
        const std::wstring_view view(propertyName);
        if (view == L"BlurAmount") {
            *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (view == L"Optimization") {
            *index = D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (view == L"BorderMode") {
            *index = D2D1_GAUSSIANBLUR_PROP_BORDER_MODE;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *count) noexcept override
    {
        if (trace) ++trace->count;
        if (!count) return E_INVALIDARG;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
                                          ABI::Windows::Foundation::IPropertyValue **value) noexcept
        override try {
        if (trace) ++trace->prop;
        if (!value) return E_INVALIDARG;
        switch (index) {
        case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION:
            *value = wf::PropertyValue::CreateSingle(BlurAmount)
                         .as<ABI::Windows::Foundation::IPropertyValue>()
                         .detach();
            break;
        case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION:
            *value = wf::PropertyValue::CreateUInt32(Optimization)
                         .as<ABI::Windows::Foundation::IPropertyValue>()
                         .detach();
            break;
        case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE:
            *value = wf::PropertyValue::CreateUInt32(BorderMode)
                         .as<ABI::Windows::Foundation::IPropertyValue>()
                         .detach();
            break;
        default:
            if (trace) trace->lastHr = E_BOUNDS;
            return E_BOUNDS;
        }
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT *count) noexcept override
    {
        if (trace) ++trace->sourceCount;
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index,
                                        awge::IGraphicsEffectSource **source) noexcept override
    {
        if (trace) ++trace->source;
        if (!source) return E_INVALIDARG;
        if (index != 0) {
            if (trace) trace->lastHr = E_BOUNDS;
            return E_BOUNDS;
        }
        winrt::copy_to_abi(Source, *reinterpret_cast<void **>(source));
        return S_OK;
    }

    winrt::hstring Name()
    {
        return name;
    }
    void Name(winrt::hstring const &value)
    {
        name = value;
    }

    EffectTrace *trace = nullptr;
    IGraphicsEffectSource Source{nullptr};
    float BlurAmount = 15.0f;
    UINT32 Optimization = D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED;
    UINT32 BorderMode = D2D1_BORDER_MODE_SOFT;

private:
    winrt::hstring name = L"BlurEffect";
};

// 染色：D2D1_FLOOD，颜色按 RGBA 四元组给（上游同款）。
struct FloodEffect
    : winrt::implements<FloodEffect, IGraphicsEffect, IGraphicsEffectSource,
                        awge::IGraphicsEffectD2D1Interop> {
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID *id) noexcept override
    {
        if (trace) ++trace->id;
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1Flood;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR propertyName, UINT *index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING *mapping) noexcept override
    {
        if (trace) ++trace->named;
        if (!propertyName || !index || !mapping) return E_INVALIDARG;
        if (std::wstring_view(propertyName) == L"Color") {
            *index = D2D1_FLOOD_PROP_COLOR;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *count) noexcept override
    {
        if (trace) ++trace->count;
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
                                          ABI::Windows::Foundation::IPropertyValue **value) noexcept
        override try {
        if (trace) ++trace->prop;
        if (!value) return E_INVALIDARG;
        if (index != D2D1_FLOOD_PROP_COLOR) {
            if (trace) trace->lastHr = E_BOUNDS;
            return E_BOUNDS;
        }
        float rgba[4] = {Color.R / 255.0f, Color.G / 255.0f, Color.B / 255.0f, Color.A / 255.0f};
        *value = wf::PropertyValue::CreateSingleArray(rgba)
                     .as<ABI::Windows::Foundation::IPropertyValue>()
                     .detach();
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT *count) noexcept override
    {
        if (trace) ++trace->sourceCount;
        if (!count) return E_INVALIDARG;
        *count = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT, awge::IGraphicsEffectSource **source) noexcept override
    {
        if (trace) ++trace->source;
        if (!source) return E_INVALIDARG;
        if (trace) trace->lastHr = E_BOUNDS;
        return E_BOUNDS;
    }

    winrt::hstring Name()
    {
        return name;
    }
    void Name(winrt::hstring const &value)
    {
        name = value;
    }

    EffectTrace *trace = nullptr;
    winrt::Windows::UI::Color Color{};

private:
    winrt::hstring name = L"FloodEffect";
};

// 合成：D2D1_COMPOSITE SOURCE_OVER，[0]=模糊层，[1]=染色层。
struct CompositeEffect
    : winrt::implements<CompositeEffect, IGraphicsEffect, IGraphicsEffectSource,
                        awge::IGraphicsEffectD2D1Interop> {
    HRESULT STDMETHODCALLTYPE GetEffectId(GUID *id) noexcept override
    {
        if (trace) ++trace->id;
        if (!id) return E_INVALIDARG;
        *id = CLSID_D2D1Composite;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR propertyName, UINT *index,
        awge::GRAPHICS_EFFECT_PROPERTY_MAPPING *mapping) noexcept override
    {
        if (trace) ++trace->named;
        if (!propertyName || !index || !mapping) return E_INVALIDARG;
        if (std::wstring_view(propertyName) == L"Mode") {
            *index = D2D1_COMPOSITE_PROP_MODE;
            *mapping = awge::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *count) noexcept override
    {
        if (trace) ++trace->count;
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index,
                                          ABI::Windows::Foundation::IPropertyValue **value) noexcept
        override try {
        if (trace) ++trace->prop;
        if (!value) return E_INVALIDARG;
        if (index != D2D1_COMPOSITE_PROP_MODE) {
            if (trace) trace->lastHr = E_BOUNDS;
            return E_BOUNDS;
        }
        *value = wf::PropertyValue::CreateUInt32(static_cast<UINT32>(Mode))
                     .as<ABI::Windows::Foundation::IPropertyValue>()
                     .detach();
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT *count) noexcept override
    {
        if (trace) ++trace->sourceCount;
        if (!count) return E_INVALIDARG;
        *count = static_cast<UINT>(Sources.size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, awge::IGraphicsEffectSource **source) noexcept override
    {
        if (trace) ++trace->source;
        if (!source) return E_INVALIDARG;
        if (index >= Sources.size()) {
            if (trace) trace->lastHr = E_BOUNDS;
            return E_BOUNDS;
        }
        winrt::copy_to_abi(Sources[index], *reinterpret_cast<void **>(source));
        return S_OK;
    }

    winrt::hstring Name()
    {
        return name;
    }
    void Name(winrt::hstring const &value)
    {
        name = value;
    }

    EffectTrace *trace = nullptr;
    std::vector<IGraphicsEffectSource> Sources;
    D2D1_COMPOSITE_MODE Mode = D2D1_COMPOSITE_MODE_SOURCE_OVER;

private:
    winrt::hstring name = L"GlassEffect";
};

// backdrop → 高斯模糊（→ 染色层 SOURCE_OVER）。抛 hresult_error 表示这一档不可用。
// 源画刷只能用 CreateHostBackdropBrush：实测（棋盘格壁纸 + 像素剖面）
//   CreateBackdropBrush()     -> 岛内那层黑底，胶囊整块发黑（3,3,3）
//   CreateHostBackdropBrush() -> 桌面（DWM 已经糊过的），能用
CompositionBrush makeGlassBlurBrush(const Compositor &compositor, float blurAmount,
                                    winrt::Windows::UI::Color tint, bool withTint,
                                    EffectTrace &trace)
{
    auto blur = winrt::make_self<GaussianBlurEffect>();
    blur->Source = CompositionEffectSourceParameter(L"backdrop");
    blur->BlurAmount = blurAmount;
    blur->Name(L"BlurEffect");
    blur->trace = &trace;

    auto flood = winrt::make_self<FloodEffect>();
    flood->Color = tint;
    flood->Name(L"FloodEffect");
    flood->trace = &trace;

    auto composite = winrt::make_self<CompositeEffect>();
    composite->Sources.push_back(*blur);
    composite->Sources.push_back(*flood);
    composite->Name(L"GlassEffect");
    composite->trace = &trace;
    composite->Mode = D2D1_COMPOSITE_MODE_SOURCE_OVER;

    winrt::Windows::UI::Composition::CompositionEffectFactory factory{nullptr};
    factory = withTint ? compositor.CreateEffectFactory(*composite)
                       : compositor.CreateEffectFactory(*blur);

    auto brush = factory.CreateBrush();
    brush.SetSourceParameter(L"backdrop", compositor.CreateHostBackdropBrush());
    return brush;
}

}  // namespace canvasfx

namespace {

constexpr wchar_t kEndPointName[] = L"VisualDiagConnection1";

// TAP 的稳定 CLSID，与宿主无关，只需在插件内一致。
const CLSID kTapClsid = {
    0x4c1b0d5e, 0x9a2f, 0x4e77, {0x8e, 0x31, 0x5c, 0x6d, 0x2b, 0x7a, 0x10, 0x01}};

HMODULE g_module = nullptr;
HANDLE g_stopEvent = nullptr;
HANDLE g_thread = nullptr;
HANDLE g_pipeThread = nullptr;
// 溢出面板样式兜底轮询（见 pollOverflowPanel）。单实例，起一次。
HANDLE g_overflowThread = nullptr;
bool g_unloadRequested = false;
bool g_tapCreated = false;
bool g_siteSet = false;
CanvasThemeState g_state{};

std::wstring modulePath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(g_module, path, MAX_PATH);
    return path;
}

std::wstring logPath()
{
    wchar_t localAppData[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    std::wstring directory = length ? std::wstring(localAppData, length) : L".";
    directory += L"\\DesktopCanvas";
    CreateDirectoryW(directory.c_str(), nullptr);
    return directory + L"\\xaml-plugin.log";
}

void logLine(const char *level, const std::wstring &message)
{
    const HANDLE file = CreateFileW(logPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME now{};
    GetLocalTime(&now);
    char header[160] = {};
    const int headerLength = wsprintfA(
        header, "[%04u-%02u-%02u %02u:%02u:%02u][%s][pid=%lu tid=%lu] ", now.wYear, now.wMonth,
        now.wDay, now.wHour, now.wMinute, now.wSecond, level,
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long>(GetCurrentThreadId()));

    const int bytes = WideCharToMultiByte(CP_UTF8, 0, message.c_str(),
                                          static_cast<int>(message.size()), nullptr, 0, nullptr,
                                          nullptr);
    std::string utf8(static_cast<size_t>(bytes > 0 ? bytes : 0), '\0');
    if (bytes > 0) {
        WideCharToMultiByte(CP_UTF8, 0, message.c_str(), static_cast<int>(message.size()),
                            utf8.data(), bytes, nullptr, nullptr);
    }

    DWORD written = 0;
    WriteFile(file, header, static_cast<DWORD>(headerLength), &written, nullptr);
    if (!utf8.empty()) WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

std::wstring hex(HRESULT value)
{
    wchar_t buffer[32] = {};
    swprintf(buffer, std::size(buffer), L"0x%08lX", static_cast<unsigned long>(value));
    return buffer;
}

// -------------------------------------------------------- 任务栏背景修改

// 目标元素：任务栏 XAML 树里的 Taskbar.TaskbarBackground（Name=BackgroundControl）。
// 在 Win11 26200 / explorer.exe 里实测到的路径：
//   DesktopWindowXamlSource -> PopupRoot -> RootScrollViewer -> ScrollContentPresenter
//     -> Border -> Grid -> Taskbar.TaskbarFrame #TaskbarFrame
//                           -> Taskbar.TaskbarBackground #BackgroundControl
//                           -> SystemTray.SystemTrayFrame ...
IXamlDiagnostics *g_diagnostics = nullptr;
// 当前接管的背景层。不同应用的类型不一样（任务栏是 TaskbarBackground，
// 设置是 Border），所以只保存成 FrameworkElement，上色统一走上色候选。
winrt::Windows::UI::Xaml::FrameworkElement g_taskbarBackgroundElement{nullptr};
winrt::Windows::UI::Core::CoreDispatcher g_dispatcher{nullptr};


// 实测：Taskbar.TaskbarBackground 的 Background 属性改了画面不会变，但把它
// 置为 Collapsed/Opacity=0 画面会变——真正上色的是它模板里的子孙元素。
// 结构不能只靠 XAML 诊断的事件流：Explorer 重启后事件流可能什么都不送
// （连接返回 S_OK 但 SetSite 从未被调用），所以拿到任务栏框架后直接用
// VisualTreeHelper 往下找。
constexpr int kMaxPaintTargets = 12;
constexpr int kMaxElementDepth = 4;
constexpr int kMaxPaintDepth = 2;

// 每个候选元素连同它原来的刷子：还原时按原样放回去。
struct PaintTarget {
    winrt::Windows::UI::Xaml::DependencyObject object{nullptr};
    winrt::Windows::UI::Xaml::Media::Brush original{nullptr};
    int kind = 0;  // 1=Panel 2=Border 3=Shape.Fill 4=Control
    bool saved = false;
};
PaintTarget g_paintTargets[kMaxPaintTargets];
int g_paintTargetCount = 0;
// 通用应用策略下当前选中的背景层面积（只换更大的）。
double g_bestSurfaceArea = 0.0;

// 定义在后面：接管任务栏时要立刻按当前状态应用一次。
void applyTaskbarBackground();

// 把元素当前的布局/可见性写进日志：用来判断我们抓到的到底是不是
// 真正在画面上那块面板（尺寸为 0 就说明它不是绘制面）。
void logElementState(const wchar_t *when)
{
    if (!g_taskbarBackgroundElement) return;
    wchar_t text[256] = {};
    swprintf(text, std::size(text),
             L"%ls: ActualSize=%.1fx%.1f Visibility=%d Opacity=%.2f IsHitTestVisible=%d", when,
             g_taskbarBackgroundElement.ActualWidth(), g_taskbarBackgroundElement.ActualHeight(),
             static_cast<int>(g_taskbarBackgroundElement.Visibility()),
             g_taskbarBackgroundElement.Opacity(),
             g_taskbarBackgroundElement.IsHitTestVisible() ? 1 : 0);
    logLine("info", text);
}

// 把状态色变成一个 XAML 画刷。
winrt::Windows::UI::Xaml::Media::SolidColorBrush makeTintBrush()
{
    // tintColorAbgr 的打包方式与 ACCENT_POLICY.gradientColor 低 24 位一致：0x00BBGGRR。
    const uint32_t abgr = g_state.tintColorAbgr;
    winrt::Windows::UI::Color color{};
    color.A = static_cast<uint8_t>(g_state.tintOpacity);
    color.R = static_cast<uint8_t>(abgr & 0xFF);
    color.G = static_cast<uint8_t>((abgr >> 8) & 0xFF);
    color.B = static_cast<uint8_t>((abgr >> 16) & 0xFF);
    return winrt::Windows::UI::Xaml::Media::SolidColorBrush(color);
}

// 模糊/亚克力：不自己造画刷（AcrylicBrush + HostBackdrop 在本机会静默退化成
// 不透明的 FallbackColor，变成死板的色块），而是用半透明叠色：任务栏本来那层
// 亚克力由 Taskbar.View 提供，叠上半透明色 = 上色的同时保留模糊。
winrt::Windows::UI::Xaml::Media::Brush makeSurfaceBrush(bool wantAcrylic)
{
    (void)wantAcrylic;
    return makeTintBrush();
}

// 画刷的真实类型和参数——判断任务栏那层到底是不是亚克力、它的 tint 与背景源
// 怎么配的，全靠这一条日志。
void logBrushInfo(const wchar_t *tag, const winrt::Windows::UI::Xaml::Media::Brush &brush)
{
    if (!brush) {
        logLine("info", std::wstring(tag) + L": <null>");
        return;
    }
    std::wstring text = tag;
    wchar_t buffer[256] = {};
    try {
        text += L": class=" + std::wstring(winrt::get_class_name(brush).c_str());
    } catch (...) {
        text += L": class=?";
    }
    try {
        if (auto acrylic = brush.try_as<winrt::Windows::UI::Xaml::Media::AcrylicBrush>()) {
            const auto tint = acrylic.TintColor();
            swprintf(buffer, std::size(buffer), L" TintColor=#%02X%02X%02X%02X TintOpacity=%.3f",
                     tint.A, tint.R, tint.G, tint.B, acrylic.TintOpacity());
            text += buffer;
            text += L" BackgroundSource=" + std::to_wstring(static_cast<int>(acrylic.BackgroundSource()));
        } else if (auto solid = brush.try_as<winrt::Windows::UI::Xaml::Media::SolidColorBrush>()) {
            const auto color = solid.Color();
            swprintf(buffer, std::size(buffer), L" Color=#%02X%02X%02X%02X", color.A, color.R, color.G,
                     color.B);
            text += buffer;
        } else if (brush.try_as<winrt::Windows::UI::Xaml::Media::LinearGradientBrush>()) {
            text += L" <LinearGradientBrush>";
        }
    } catch (...) {
        text += L" (读参数失败)";
    }
    try {
        swprintf(buffer, std::size(buffer), L" Opacity=%.2f", brush.Opacity());
        text += buffer;
    } catch (...) {
    }
    logLine("info", text);
}

// 取候选元素当前挂着的画刷（上过色之后就等于我们塞进去的那把）。
winrt::Windows::UI::Xaml::Media::Brush currentBrushOf(const PaintTarget &target)
{
    try {
        switch (target.kind) {
        case 1:
            return target.object.as<winrt::Windows::UI::Xaml::Controls::Panel>().Background();
        case 2:
            return target.object.as<winrt::Windows::UI::Xaml::Controls::Border>().Background();
        case 3:
            return target.object.as<winrt::Windows::UI::Xaml::Shapes::Shape>().Fill();
        case 4:
            return target.object.as<winrt::Windows::UI::Xaml::Controls::Control>().Background();
        default:
            break;
        }
    } catch (...) {
    }
    return nullptr;
}

// 就地改亚克力：保留原画刷（也就是 Taskbar.View 那套 backdrop 配方），只换
// tint 与背景源。换成新画刷会让 backdrop 失效，所以这一步是关键。
bool applyAcrylicInPlace(const winrt::Windows::UI::Xaml::Media::Brush &brush, uint8_t alpha)
{
    try {
        auto acrylic = brush.try_as<winrt::Windows::UI::Xaml::Media::AcrylicBrush>();
        if (!acrylic) return false;

        const uint32_t abgr = g_state.tintColorAbgr;
        winrt::Windows::UI::Color color{};
        color.A = 255;  // 透明度统一由 TintOpacity 控制
        color.R = static_cast<uint8_t>(abgr & 0xFF);
        color.G = static_cast<uint8_t>((abgr >> 8) & 0xFF);
        color.B = static_cast<uint8_t>((abgr >> 16) & 0xFF);
        acrylic.BackgroundSource(winrt::Windows::UI::Xaml::Media::AcrylicBackgroundSource::HostBackdrop);
        acrylic.TintColor(color);
        acrylic.TintOpacity(static_cast<double>(alpha) / 255.0);
        return true;
    } catch (const winrt::hresult_error &error) {
        logLine("warning", L"就地改亚克力失败: " + hex(error.code()));
    } catch (...) {
        logLine("warning", L"就地改亚克力失败：未知异常");
    }
    return false;
}

// 对一个候选元素尽可能上色：模板里的子元素可能是 Panel / Border / Shape / Control。
// 第一次碰到时记下它原来的刷子，方便还原。
bool paintElement(PaintTarget &target, const winrt::Windows::UI::Xaml::Media::Brush &brush)
{
    if (!target.object || !target.kind) return false;

    try {
        switch (target.kind) {
        case 1: {
            auto panel = target.object.as<winrt::Windows::UI::Xaml::Controls::Panel>();
            if (!target.saved) {
                target.original = panel.Background();
                target.saved = true;
            }
            panel.Background(brush);
            return true;
        }
        case 2: {
            auto border = target.object.as<winrt::Windows::UI::Xaml::Controls::Border>();
            if (!target.saved) {
                target.original = border.Background();
                target.saved = true;
            }
            border.Background(brush);
            return true;
        }
        case 3: {
            auto shape = target.object.as<winrt::Windows::UI::Xaml::Shapes::Shape>();
            if (!target.saved) {
                target.original = shape.Fill();
                target.saved = true;
            }
            shape.Fill(brush);
            return true;
        }
        case 4: {
            auto control = target.object.as<winrt::Windows::UI::Xaml::Controls::Control>();
            if (!target.saved) {
                target.original = control.Background();
                target.saved = true;
            }
            control.Background(brush);
            return true;
        }
        default:
            break;
        }
    } catch (const winrt::hresult_error &error) {
        logLine("warning", L"候选元素上色失败: " + hex(error.code()));
    } catch (...) {
        logLine("warning", L"候选元素上色失败：未知异常");
    }
    return false;
}

// 可上色的元素类型：记录了种类，paintElement 才知道该设哪个属性。
int paintableKind(const winrt::Windows::UI::Xaml::DependencyObject &object)
{
    try {
        if (object.try_as<winrt::Windows::UI::Xaml::Controls::Panel>()) return 1;
        if (object.try_as<winrt::Windows::UI::Xaml::Controls::Border>()) return 2;
        if (object.try_as<winrt::Windows::UI::Xaml::Shapes::Shape>()) return 3;
        if (object.try_as<winrt::Windows::UI::Xaml::Controls::Control>()) return 4;
    } catch (...) {
    }
    return 0;
}

// 取某个元素当前真正在用的刷子（按种类）。
winrt::Windows::UI::Xaml::Media::Brush brushOf(const winrt::Windows::UI::Xaml::DependencyObject &object,
                                               int kind)
{
    try {
        switch (kind) {
        case 1:
            return object.as<winrt::Windows::UI::Xaml::Controls::Panel>().Background();
        case 2:
            return object.as<winrt::Windows::UI::Xaml::Controls::Border>().Background();
        case 3:
            return object.as<winrt::Windows::UI::Xaml::Shapes::Shape>().Fill();
        case 4:
            return object.as<winrt::Windows::UI::Xaml::Controls::Control>().Background();
        default:
            break;
        }
    } catch (...) {
    }
    return nullptr;
}

// 该元素当前是否真的带着刷子（用来区分“在画背景”和普通容器）。
bool hasBrush(const winrt::Windows::UI::Xaml::DependencyObject &object, int kind)
{
    try {
        switch (kind) {
        case 1:
            return object.as<winrt::Windows::UI::Xaml::Controls::Panel>().Background() != nullptr;
        case 2:
            return object.as<winrt::Windows::UI::Xaml::Controls::Border>().Background() != nullptr;
        case 3:
            return object.as<winrt::Windows::UI::Xaml::Shapes::Shape>().Fill() != nullptr;
        case 4:
            return object.as<winrt::Windows::UI::Xaml::Controls::Control>().Background() != nullptr;
        default:
            return false;
        }
    } catch (...) {
        return false;
    }
}

// 背景元素的子树（含自己，最多两层）就是真正在画面上色的那几层。
void collectPaintTargets(const winrt::Windows::UI::Xaml::DependencyObject &node, int depth)
{
    if (g_paintTargetCount >= kMaxPaintTargets || depth > kMaxPaintDepth) return;

    const int kind = paintableKind(node);
    if (kind != 0) {
        PaintTarget &target = g_paintTargets[g_paintTargetCount];
        target.object = node;
        target.kind = kind;
        target.original = nullptr;
        target.saved = false;
        ++g_paintTargetCount;
    }

    const int count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    for (int i = 0; i < count; ++i) {
        collectPaintTargets(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i),
                            depth + 1);
    }
}

// 目标应用的样式策略。按“自己这个进程叫什么名字”决定，因为每个进程只注入一份。
// 一个进程一套（管道名带进程 ID），所以每个进程只会命中第一个匹配的策略。
enum class SurfaceStrategy {
    AnchorByName,    // 事件流里按类型找锚点，再从锚点子树里按 Name 找背景层（任务栏 / 托盘）
    LargestSurface,  // 通用 XAML 应用（设置 / 通知中心 / 开始菜单）：取面积最大、真在画背景的那层
};

struct AppProfile {
    const wchar_t *processName;  // 小写进程名；"*" 表示兜底
    SurfaceStrategy strategy;
    const wchar_t *anchorType;  // AnchorByName 用
    const wchar_t *targetName;  // AnchorByName 用；空 = 取第一个可上色的
    int maxDepth;               // AnchorByName 用
};

const AppProfile kProfiles[] = {
    {L"explorer.exe", SurfaceStrategy::AnchorByName, L"Taskbar.TaskbarFrame", L"BackgroundControl",
     4},
    {L"explorer.exe", SurfaceStrategy::AnchorByName, L"SystemTray.SystemTrayFrame",
     L"BackgroundElement", 4},
    {L"*", SurfaceStrategy::LargestSurface, nullptr, nullptr, 0},
};

std::wstring currentProcessName()
{
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return {};
    std::wstring name = path;
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    for (wchar_t &ch : name) ch = static_cast<wchar_t>(towlower(ch));
    return name;
}

const AppProfile &profileForThisProcess()
{
    static const std::wstring name = currentProcessName();
    for (const AppProfile &candidate : kProfiles) {
        if (std::wstring(candidate.processName) == L"*" || name == candidate.processName) {
            return candidate;
        }
    }
    return kProfiles[sizeof(kProfiles) / sizeof(kProfiles[0]) - 1];
}

// 在可视树里找要上色的那个元素。
// 某些内部节点（PopupRoot / FullWindowMediaRoot 之类）不允许遍历，会抛
// E_UNEXPECTED，所以逐节点容错：走不通就跳过，不影响别的分支。
winrt::Windows::UI::Xaml::DependencyObject findSurfaceElement(
    const winrt::Windows::UI::Xaml::DependencyObject &node, int depth, const wchar_t *targetName,
    int maxDepth, bool requireBrush)
{
    if (depth > maxDepth) return nullptr;

    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return nullptr;
    }

    for (int i = 0; i < count; ++i) {
        try {
            auto child = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i);
            const int kind = paintableKind(child);
            if (depth == 0 && i < 6) {
                // 诊断：看看锚点下面到底是什么，为什么匹配不上。
                std::wstring text = L"[scan] 子节点 ";
                text += std::to_wstring(i) + L": ";
                try {
                    text += winrt::get_class_name(child);
                } catch (...) {
                    text += L"<?>";
                }
                text += kind != 0 ? L" 可上色" : L" 不可上色";
                logLine("info", text);
            }
            if (auto element = child.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
                if (targetName && *targetName) {
                    if (element.Name() == targetName) return child;
                } else if (kind != 0 && (!requireBrush || hasBrush(child, kind))) {
                    return child;
                }
            }
            if (auto found =
                    findSurfaceElement(child, depth + 1, targetName, maxDepth, requireBrush)) {
                return found;
            }
        } catch (...) {
            continue;
        }
    }
    return nullptr;
}

// 先找“本来就在画背景”的那层；找不到就退而求其次，取第一个可上色的元素，
// 由我们自己给它设刷子（任务栏的 Grid 就是这么处理的）。
winrt::Windows::UI::Xaml::DependencyObject findSurface(
    const winrt::Windows::UI::Xaml::DependencyObject &anchor, const wchar_t *targetName, int maxDepth)
{
    if (auto found = findSurfaceElement(anchor, 0, targetName, maxDepth, true)) return found;
    return findSurfaceElement(anchor, 0, targetName, maxDepth, false);
}

// 接管一个应用的背景层：收集上色候选、按当前状态上色。
void applySurfaceAttachment(const winrt::Windows::UI::Xaml::DependencyObject &surface)
{
    try {
        if (g_taskbarBackgroundElement && g_taskbarBackgroundElement == surface) return;

        g_taskbarBackgroundElement = surface.as<winrt::Windows::UI::Xaml::FrameworkElement>();
        g_paintTargetCount = 0;
        collectPaintTargets(surface, 0);
        logLine("info", L"已接管背景层 #" + std::wstring(g_taskbarBackgroundElement.Name())
                            + L"，上色候选 " + std::to_wstring(g_paintTargetCount) + L" 个");
        logElementState(L"刚接管");

        if (!g_dispatcher) {
            g_dispatcher = g_taskbarBackgroundElement.Dispatcher();
            logLine("info", g_dispatcher ? L"已取得 XAML UI 线程 dispatcher"
                                          : L"未取得 XAML UI 线程 dispatcher");
        }
        applyTaskbarBackground();
    } catch (const winrt::hresult_error &error) {
        logLine("error", L"接管背景层失败: " + hex(error.code()));
    } catch (...) {
        logLine("error", L"接管背景层失败：未知异常");
    }
}

// 锚点式：先从锚点子树找背景层，再接管。
void attachSurface(const winrt::Windows::UI::Xaml::DependencyObject &anchor, const wchar_t *targetName,
                   int maxDepth)
{
    auto background = findSurface(anchor, targetName, maxDepth);
    if (!background) {
        logLine("warning", L"锚点子树里没找到可上色的背景层（应用结构可能变了）");
        return;
    }
    applySurfaceAttachment(background);
}

void attachSurfaceFromHandle(InstanceHandle handle, const std::wstring &elementType)
{
    if (!g_diagnostics) return;

    const AppProfile &profile = profileForThisProcess();
    if (profile.strategy != SurfaceStrategy::AnchorByName) return;
    if (elementType.find(profile.anchorType) == std::wstring::npos) return;

    IInspectable *raw = nullptr;
    if (FAILED(g_diagnostics->GetIInspectableFromHandle(handle, &raw)) || !raw) {
        logLine("warning", L"取锚点元素失败");
        return;
    }
    winrt::Windows::Foundation::IInspectable inspectable{raw, winrt::take_ownership_from_abi};
    try {
        if (auto anchor = inspectable.try_as<winrt::Windows::UI::Xaml::DependencyObject>()) {
            logLine("info", L"命中锚点 " + std::wstring(profile.anchorType));
            attachSurface(anchor, profile.targetName, profile.maxDepth);
        }
    } catch (...) {
        logLine("warning", L"处理锚点元素失败");
    }
}

void examineProbeHandles();
void applyGenericGlass();

// 树事件发生时元素往往还没布局（ActualWidth/Height 是 0），所以“取最大背景层”不能
// 当场量。先把可能相关的句柄记下来，等下一次 apply（状态推送/重试）时再量尺寸。
constexpr int kMaxProbeHandles = 32;
InstanceHandle g_probeHandles[kMaxProbeHandles] = {};
int g_probeCount = 0;
bool g_probeScheduled = false;

// 记下候选就安排一次延后检查：打开开始菜单这种没有状态推送的场景，只靠 apply 是等不到的。
void scheduleProbeExamine()
{
    if (g_probeScheduled) return;
    if (!g_dispatcher) {
        // 这个进程还没 attach 过任何元素，所以没有 dispatcher —— 但树回调本身就跑在
        // XAML UI 线程上，直接同步查（前面的元素这时已经布局好了）。
        examineProbeHandles();
        applyGenericGlass();
        return;
    }
    g_probeScheduled = true;
    try {
        auto op = g_dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low, []() {
            g_probeScheduled = false;
            examineProbeHandles();
            applyGenericGlass();
        });
        (void)op;
    } catch (...) {
        g_probeScheduled = false;
    }
}

void rememberProbeHandle(InstanceHandle handle)
{
    if (!handle || g_probeCount >= kMaxProbeHandles) return;
    for (int i = 0; i < g_probeCount; ++i) {
        if (g_probeHandles[i] == handle) return;
    }
    g_probeHandles[g_probeCount++] = handle;
    scheduleProbeExamine();
}

// 通用应用：事件流里面积最大、又真的带着刷子的那层就是窗口背景。
void considerLargestSurface(InstanceHandle handle, const std::wstring &elementType)
{
    if (!g_diagnostics) return;
    IInspectable *raw = nullptr;
    if (FAILED(g_diagnostics->GetIInspectableFromHandle(handle, &raw)) || !raw) return;

    winrt::Windows::Foundation::IInspectable inspectable{raw, winrt::take_ownership_from_abi};
    try {
        auto element = inspectable.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
        if (!element) return;
        const int kind = paintableKind(element);
        if (kind == 0 || !hasBrush(element, kind)) return;

        const double area = element.ActualWidth() * element.ActualHeight();
        if (area < 40000.0) return;  // 太小的一律不算背景

        // 全屏遮罩不算面板：开始菜单打开时有个 2560x1392 的无名 Border 压暗背景，
        // 它是那个进程里最大的候选。跳过它，让真正的面板当候选。
        const double screenArea = static_cast<double>(GetSystemMetrics(SM_CXSCREEN))
                                  * static_cast<double>(GetSystemMetrics(SM_CYSCREEN));
        if (screenArea > 0.0 && area > screenArea * 0.8) return;

        // 背景是 AcrylicBrush 的元素最像“面板背景”（开始菜单/设置面板就是这种，
        // 而且它们不一定在最大的候选里），所以优先按刷子类型认。
        const int brushKind = paintableKind(element);
        const auto brush = brushKind ? brushOf(element, brushKind) : nullptr;
        const bool acrylic = brush && std::wstring(winrt::get_class_name(brush)).find(L"AcrylicBrush")
                                         != std::wstring::npos;
        if (!acrylic && (brushKind == 0 || !hasBrush(element, brushKind))) return;

        logLine("info", L"候选背景层 " + elementType + L" #" + std::wstring(element.Name()) + L" "
                            + std::to_wstring(static_cast<long long>(element.ActualWidth())) + L"x"
                            + std::to_wstring(static_cast<long long>(element.ActualHeight()))
                            + (acrylic ? L" [acrylic]" : L""));

        if (area <= g_bestSurfaceArea && !acrylic) return;
        g_bestSurfaceArea = area;
        applySurfaceAttachment(element);
    } catch (...) {
    }
}

// 把候选元素恢复成原来的刷子。
void restorePaintTargets()
{
    for (int i = 0; i < g_paintTargetCount; ++i) {
        if (g_paintTargets[i].saved) paintElement(g_paintTargets[i], g_paintTargets[i].original);
    }
}

// 任务栏窗口本身的 accent。XAML 背景会把它整块盖住，所以必须同时把 XAML 背景
// 清掉才看得见——这正是上游 Taskbar Background Helper + Taskbar Styler 的搭配。
// 参数必须和上游一致：blur/acrylic 用 flags=0、gradientColor 带 alpha；复位用
// TRANSPARENTGRADIENT + flags=0x13 + 无色。先前用 flags=2 会让任务栏直接变黑，
// 那是"任务栏没有 backdrop"这个错误结论的来源。
// 返回实际设置成功的窗口数（0 表示这条路不可用）。
using AccentState = int;
// ⚠️ "系统默认"用的就是 kAccentTransparent（下面那个注释里的复位配方），
// **不要**改成 kAccentDisabled —— 任务栏会失去系统自带的透明，底层露纯黑。
constexpr AccentState kAccentDisabled = 0;       // ACCENT_DISABLED（任务栏上不要用）
constexpr AccentState kAccentTransparent = 2;    // ACCENT_ENABLE_TRANSPARENTGRADIENT（= 系统默认的透明）
constexpr AccentState kAccentBlur = 3;           // ACCENT_ENABLE_BLURBEHIND
constexpr AccentState kAccentAcrylic = 4;        // ACCENT_ENABLE_ACRYLICBLURBEHIND
constexpr AccentState kAccentHostBackdrop = 5;   // 只开启 Compositor.CreateHostBackdropBrush 的能力

// 任务栏**原始**的 accent（第一次动手之前读出来）。
// “系统默认”= 把它原样写回去，**不是**猜一个配方。
// ⚠️ 踩过：一直以为默认就是 TRANSPARENTGRADIENT，但用户系统里“透明效果”可能是关的，
// 那时原生就是不透明 —— 强行设透明就变成用户报的“切回系统默认变成暗色透明”。
struct AccentPolicyRaw {
    int accentState = 0;
    int accentFlags = 0;
    uint32_t gradientColor = 0;
    int animationId = 0;
};
bool g_originalAccentValid = false;
AccentPolicyRaw g_originalAccent{};

// 读当前任务栏窗口的 accent（必须在改之前读）。
bool readTaskbarAccent(AccentPolicyRaw *out)
{
    struct WCAD {
        int attrib;
        void *pvData;
        uint32_t cbData;
    };
    using GetWcaFn = BOOL(WINAPI *)(HWND, WCAD *);
    static const GetWcaFn getWca = []() -> GetWcaFn {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32) return nullptr;
        return reinterpret_cast<GetWcaFn>(GetProcAddress(user32, "GetWindowCompositionAttribute"));
    }();
    if (!getWca || !out) {
        logLine("warning", getWca ? L"读 accent：out 为空"
                                  : L"读 accent：user32 没有 GetWindowCompositionAttribute");
        return false;
    }
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray) {
        logLine("warning", L"读 accent：没找到 Shell_TrayWnd");
        return false;
    }
    DWORD owner = 0;
    GetWindowThreadProcessId(tray, &owner);
    if (owner != GetCurrentProcessId()) {
        logLine("warning", L"读 accent：任务栏不属于本进程");
        return false;
    }
    AccentPolicyRaw policy{};
    WCAD data{};
    data.attrib = 19;  // WCA_ACCENT_POLICY
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    if (!getWca(tray, &data)) {
        logLine("warning", L"读 accent：GetWindowCompositionAttribute 返回失败");
        return false;
    }
    *out = policy;
    return true;
}

int applyTaskbarWindowAccent(AccentState state, int flags, uint32_t color)
{
    struct ACCENT_POLICY {
        int accentState;
        int accentFlags;
        uint32_t gradientColor;
        int animationId;
    };
    struct WCAD {
        int attrib;
        void *pvData;
        uint32_t cbData;
    };
    using SetWcaFn = BOOL(WINAPI *)(HWND, const WCAD *);

    static const SetWcaFn setWca = []() -> SetWcaFn {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (!user32) return nullptr;
        return reinterpret_cast<SetWcaFn>(GetProcAddress(user32, "SetWindowCompositionAttribute"));
    }();
    if (!setWca) {
        logLine("warning", L"没有 SetWindowCompositionAttribute，任务栏玻璃不可用");
        return 0;
    }

    ACCENT_POLICY policy{};
    policy.accentState = state;
    policy.accentFlags = flags;
    policy.gradientColor = color;

    WCAD data{};
    data.attrib = 19;  // WCA_ACCENT_POLICY
    data.pvData = &policy;
    data.cbData = sizeof(policy);

    // 只有任务栏所属进程才能改它：其它目标（设置/通知/开始菜单）的插件实例
    // 也在自己进程里跑，FindWindowW 却能找到别的进程的窗口，会把 explorer
    // 那份 accent 盖掉。上游同样用这个判断。
    const DWORD self = GetCurrentProcessId();
    auto ownedBySelf = [self](HWND hwnd) {
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        return owner == self;
    };

    // 第一次动手之前，把任务栏**原本**的 accent 记下来（“系统默认”就是写回它）。
    if (!g_originalAccentValid) {
        AccentPolicyRaw original{};
        if (readTaskbarAccent(&original)) {
            g_originalAccent = original;
            g_originalAccentValid = true;
            wchar_t line[192] = {};
            swprintf(line, std::size(line),
                     L"已记录任务栏原始 accent: state=%d flags=0x%X color=0x%08X",
                     original.accentState, original.accentFlags, original.gradientColor);
            logLine("info", line);
        }
    }

    int applied = 0;
    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (ownedBySelf(tray) && setWca(tray, &data)) ++applied;
    }
    for (HWND h = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); h;
         h = FindWindowExW(nullptr, h, L"Shell_SecondaryTrayWnd", nullptr)) {
        if (ownedBySelf(h) && setWca(h, &data)) ++applied;
    }

    wchar_t line[192] = {};
    swprintf(line, std::size(line),
             L"任务栏窗口 accent: state=%d flags=0x%X color=0x%08X，命中 %d 个窗口",
             policy.accentState, policy.accentFlags, policy.gradientColor, applied);
    logLine(applied > 0 ? "info" : "warning", line);
    return applied;
}

// 状态色 / 不透明度 -> accent 用的 0xAABBGGRR。
uint32_t accentColorOfState(uint32_t alpha)
{
    if (alpha > 255) alpha = 255;
    return (alpha << 24) | (g_state.tintColorAbgr & 0x00FFFFFFu);
}

// 亚克力胶囊的底色。不依赖窗口 backdrop —— kAccentHostBackdrop 在任务栏上
// XAML 没盖住的地方就是纯黑（实测），所以底色只能自己画。
winrt::Windows::UI::Xaml::Media::Brush acrylicFillBrush()
{
    const uint32_t abgr = accentColorOfState(g_state.tintOpacity);
    winrt::Windows::UI::Color color{};
    color.A = static_cast<uint8_t>(abgr >> 24);
    color.R = static_cast<uint8_t>(abgr & 0xFF);
    color.G = static_cast<uint8_t>((abgr >> 8) & 0xFF);
    color.B = static_cast<uint8_t>((abgr >> 16) & 0xFF);
    winrt::Windows::UI::Xaml::Media::SolidColorBrush brush;
    brush.Color(color);
    return brush;
}

// 组合层玻璃：HostBackdrop（DWM 已经把窗口后面的内容模糊好了）再加一层薄染色。
// 注意 HostBackdrop 必须先给窗口贴 kAccentHostBackdrop，否则整块变黑；而挂它的
// 元素绝不能是 Collapsed 的，否则子视觉也不渲染；挂到 Grid#RootGrid 上会落进
// 岛内那层黑底，实测整个胶囊变纯黑。
// 圆角得自己裁：组合层的矩形不跟 XAML 的 CornerRadius 走，所以用
// RoundedRectangleGeometry 做几何裁剪，并在元素尺寸变化时刷新。
//
// 为什么所有卡住的地方都写在同一个容器里：
// 子视觉是画在**该元素子树之上**的。挂在 SystemTray.SystemTrayFrame 上会把托盘
// 图标整个盖住；挂在 Grid#SystemTrayFrameGrid 上则完全不渲染（那个槽被 XAML 自己
// 占着）；把托盘块当成容器里的第二个孩子也不行 —— 容器的宿主元素只有胶囊那么大，
// 超出边界一点就渲染不出来（实测）。所以现在只给胶囊挂玻璃，托盘只保留形状样式。
constexpr int kGlassSlots = 1;  // 0 = 任务栏胶囊

// 自建模糊的效果类（GaussianBlur / Flood / Composite）已搬到文件顶部的具名
// 命名空间 canvasfx —— 那里有说明和 CreateEffectFactory 的调用。

struct GlassLayer {
    winrt::Windows::UI::Composition::ContainerVisual block{nullptr};
    winrt::Windows::UI::Composition::CompositionRoundedRectangleGeometry geometry{nullptr};
    winrt::Windows::UI::Xaml::FrameworkElement target{nullptr};
    winrt::event_token sizeToken{};
};
GlassLayer g_glass[kGlassSlots];
// 挂到 #BackgroundControl 上的外层容器。它自己**不能**带裁剪，否则胶囊那圈圆角
// 会把托盘块一起裁没；裁剪放在每块自己的 block 上。
winrt::Windows::UI::Composition::ContainerVisual g_glassRoot{nullptr};

// 只在 UI 线程上跑：跟着元素的实际尺寸刷一份尺寸和裁剪几何。
void updateGlassGeometry(int slot)
{
    GlassLayer &layer = g_glass[slot];
    if (!layer.block || !layer.target) return;
    try {
        const float width = static_cast<float>(layer.target.ActualWidth());
        const float height = static_cast<float>(layer.target.ActualHeight());
        if (width <= 0.0f || height <= 0.0f) return;
        layer.geometry.Size({width, height});
        layer.block.Size({width, height});
    } catch (...) {
    }
}

// 挂载那一刻元素可能还没量出尺寸（ActualWidth=0），SizeChanged 也不一定来，
// 所以在 UI 线程上再补刷一次。
void refreshGlassGeometrySoon(int slot)
{
    if (!g_dispatcher) return;
    try {
        auto op = g_dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low,
                                        [slot]() { updateGlassGeometry(slot); });
        (void)op;
    } catch (...) {
    }
}

void detachGlassLayer(int slot);

bool attachGlassLayer(int slot, const winrt::Windows::UI::Xaml::FrameworkElement &target,
                      uint32_t alpha, float cornerRadius, float blurAmount)
{
    if (slot < 0 || slot >= kGlassSlots || !target) return false;
    detachGlassLayer(slot);
    try {
        auto compositor =
            winrt::Windows::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(target)
                .Compositor();

        // 尺寸/偏移统一交给 updateGlassGeometry：先建 0 尺寸，随后补上。
        auto block = compositor.CreateContainerVisual();

        if (cornerRadius > 0.0f) {
            g_glass[slot].geometry = compositor.CreateRoundedRectangleGeometry();
            g_glass[slot].geometry.CornerRadius({cornerRadius, cornerRadius});
            block.Clip(compositor.CreateGeometricClip(g_glass[slot].geometry));
        }

        const uint32_t abgr = g_state.tintColorAbgr;
        winrt::Windows::UI::Color tint{};
        tint.A = static_cast<uint8_t>(alpha > 255 ? 255 : alpha);
        tint.R = static_cast<uint8_t>(abgr & 0xFF);
        tint.G = static_cast<uint8_t>((abgr >> 8) & 0xFF);
        tint.B = static_cast<uint8_t>((abgr >> 16) & 0xFF);

        // 自建模糊（= WindhawkBlur）：backdrop 过一遍高斯模糊，再和染色层合成。
        // 失败就先退到"只模糊不加染色"，再失败才退 DWM 的 HostBackdrop + 叠色素。
        canvasfx::EffectTrace trace;
        winrt::Windows::UI::Composition::CompositionBrush glass{nullptr};
        try {
            glass = canvasfx::makeGlassBlurBrush(compositor, blurAmount, tint, true, trace);
        } catch (const winrt::hresult_error &error) {
            trace.lastHr = error.code();
            logLine("warning", L"自建模糊（模糊+染色）失败 " + hex(error.code()) + L"，接口 "
                                + canvasfx::interopGuid() + L"，" + trace.dump());
            try {
                glass = canvasfx::makeGlassBlurBrush(compositor, blurAmount, tint, false, trace);
            } catch (const winrt::hresult_error &second) {
                trace.lastHr = second.code();
                logLine("warning", L"自建模糊（只模糊）也失败 " + hex(second.code()) + L"，"
                                    + trace.dump());
            } catch (...) {
            }
        }

        auto blur = compositor.CreateSpriteVisual();
        blur.RelativeSizeAdjustment({1.0f, 1.0f});
        blur.Brush(glass ? glass : compositor.CreateHostBackdropBrush());
        block.Children().InsertAtTop(blur);
        if (!glass) {
            // 退路：DWM 那层 backdrop 已经糊好了，只补色素。
            auto tintVisual = compositor.CreateSpriteVisual();
            tintVisual.RelativeSizeAdjustment({1.0f, 1.0f});
            tintVisual.Brush(compositor.CreateColorBrush(tint));
            block.Children().InsertAtTop(tintVisual);
        }

        g_glassRoot = compositor.CreateContainerVisual();
        g_glassRoot.Children().InsertAtTop(block);
        winrt::Windows::UI::Xaml::Hosting::ElementCompositionPreview::SetElementChildVisual(
            target, g_glassRoot);

        g_glass[slot].block = block;
        g_glass[slot].target = target;
        g_glass[slot].sizeToken =
            target.SizeChanged([slot](auto &&, auto &&) { updateGlassGeometry(slot); });
        updateGlassGeometry(slot);
        refreshGlassGeometrySoon(slot);

        wchar_t line[224] = {};
        swprintf(line, std::size(line),
                 L"已挂上组合层玻璃 #%d（%s，alpha=%u，圆角=%.0f，模糊=%.0f，目标=%s%.0fx%.0f）",
                 slot, glass ? L"自建模糊 + 染色" : L"HostBackdrop 粗糊退路", alpha, cornerRadius,
                 blurAmount, winrt::get_class_name(target).c_str(), target.ActualWidth(),
                 target.ActualHeight());
        logLine(glass ? "info" : "warning", line);
        return true;
    } catch (const winrt::hresult_error &error) {
        logLine("warning", L"组合层玻璃失败: " + hex(error.code()));
    } catch (...) {
        logLine("warning", L"组合层玻璃失败：未知异常");
    }
    return false;
}

void detachGlassLayer(int slot)
{
    if (slot < 0 || slot >= kGlassSlots) return;
    GlassLayer &layer = g_glass[slot];
    if (layer.target) {
        try {
            if (layer.sizeToken.value) layer.target.SizeChanged(layer.sizeToken);
        } catch (...) {
        }
    }
    if (layer.block) {
        try {
            winrt::Windows::UI::Xaml::Hosting::ElementCompositionPreview::SetElementChildVisual(
                layer.target, nullptr);
            g_glassRoot = nullptr;
        } catch (...) {
        }
    }
    layer.block = nullptr;
    layer.geometry = nullptr;
    layer.target = nullptr;
    layer.sizeToken = {};
}

void detachAllGlassLayers()
{
    for (int i = 0; i < kGlassSlots; ++i) detachGlassLayer(i);
    g_glassRoot = nullptr;
}

// ===== 浮动胶囊 + 渐变描边（照搬 Taskbar Styler 的 LiquidGlass 主题）=====
// 主题里的关键值：TaskbarFrame 浮动居中、RootGrid 上 12px 圆角 /
// 0.3,1,0.3,0.3 的垂直渐变描边（#50808080 → #50404040 → #50808080）、
// 系统自带的 BackgroundFill / BackgroundStroke 关掉。
/* global */
void replayVisualTree();
// 重放树的限频时间戳。定义在 namespace liquidglass 里，但 applyState 也要能重置它，
// 所以对外暴露一个“允许马上重放”的入口。
void allowImmediateTreeReplay();

namespace liquidglass {

struct Saved {
    double width = 0;
    double minWidth = 0;
    double maxWidth = 0;
    winrt::Windows::UI::Xaml::HorizontalAlignment align{};
    winrt::Windows::UI::Xaml::Thickness margin{};
    winrt::Windows::UI::Xaml::CornerRadius corner{};
    winrt::Windows::UI::Xaml::Thickness border{};
    winrt::Windows::UI::Xaml::Thickness padding{};
    winrt::Windows::UI::Xaml::Media::Brush borderBrush{nullptr};
    // ★ RootGrid 自己的 Background。**必须保存**：亚克力的白底就铺在它上面，
    // 不还原的话选“系统默认”后白底会留在那（用户报的“系统默认还是不对”）。
    winrt::Windows::UI::Xaml::Media::Brush gridBackground{nullptr};
    winrt::Windows::UI::Xaml::Visibility fillVisibility{};
    winrt::Windows::UI::Xaml::Visibility strokeVisibility{};
    // 胶囊的底/外发光就画在这两个矩形上（主题的做法），还原时要放回去。
    winrt::Windows::UI::Xaml::Media::Brush fillBrush{nullptr};
    winrt::Windows::UI::Xaml::Media::Brush fillStroke{nullptr};
    double fillStrokeThickness = 0;
    double fillRadiusX = 0;
    double fillRadiusY = 0;
    winrt::Windows::UI::Xaml::Media::Brush glowFill{nullptr};
    winrt::Windows::UI::Xaml::Media::Brush glowStroke{nullptr};
    double glowStrokeThickness = 0;
    double glowRadiusX = 0;
    double glowRadiusY = 0;
    // 系统托盘块（主题里的 ElementBackground：自己的玻璃块 + 8px 圆角 + 边距）。
    winrt::Windows::UI::Xaml::Media::Brush trayBackground{nullptr};
    winrt::Windows::UI::Xaml::CornerRadius trayCorner{};
    winrt::Windows::UI::Xaml::Thickness trayBorder{};
    winrt::Windows::UI::Xaml::Media::Brush trayBorderBrush{nullptr};
    winrt::Windows::UI::Xaml::Thickness trayMargin{};
    bool valid = false;
};

Saved g_saved;
// 投射类型没有默认构造，存数组会编译不过，用 vector（它不需要默认构造）。
std::vector<winrt::Windows::UI::Xaml::Controls::Control> g_iconTargets;
std::vector<winrt::Windows::UI::Xaml::CornerRadius> g_iconCorners;
// 任务栏按钮/搜索框/托盘图标的深色底（就是那几块黑块），收集后置空。
std::vector<winrt::Windows::UI::Xaml::Controls::Border> g_blockTargets;
std::vector<winrt::Windows::UI::Xaml::Media::Brush> g_blockBrushes;
bool g_applied = false;
winrt::Windows::UI::Xaml::FrameworkElement g_root{nullptr};
winrt::Windows::UI::Xaml::FrameworkElement g_frame{nullptr};
winrt::Windows::UI::Xaml::FrameworkElement g_grid{nullptr};
winrt::Windows::UI::Xaml::FrameworkElement g_fill{nullptr};
winrt::Windows::UI::Xaml::FrameworkElement g_stroke{nullptr};
winrt::Windows::UI::Xaml::FrameworkElement g_tray{nullptr};
// 同名元素可能有好几个（溢出菜单里也有一个），全收下来再挑。
std::vector<winrt::Windows::UI::Xaml::FrameworkElement> g_trayCandidates;

// 托盘/按钮可能不在 TaskbarFrame 子树里（托盘就在胶囊外面），所以搜索得从
// 岛的根元素开始，否则找不到。
winrt::Windows::UI::Xaml::FrameworkElement topAncestor()
{
    winrt::Windows::UI::Xaml::DependencyObject current =
        g_taskbarBackgroundElement.try_as<winrt::Windows::UI::Xaml::DependencyObject>();
    for (int i = 0; i < 40 && current; ++i) {
        try {
            auto parent = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
            if (!parent) break;
            current = parent;
        } catch (...) {
            break;
        }
    }
    return current ? current.try_as<winrt::Windows::UI::Xaml::FrameworkElement>() : nullptr;
}

// 按 XAML 类名收集元素（托盘图标那些没有固定 Name，只能按类找）。
void collectByClass(const winrt::Windows::UI::Xaml::DependencyObject &node, const wchar_t *className,
                    int depth)
{
    if (!node || depth > 24) return;
    try {
        if (auto element = node.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
            if (winrt::get_class_name(element) == className) {
                if (auto control = element.try_as<winrt::Windows::UI::Xaml::Controls::Control>()) {
                    g_iconTargets.push_back(control);
                    g_iconCorners.push_back(control.CornerRadius());
                }
            }
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        collectByClass(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i),
                       className, depth + 1);
    }
}

winrt::Windows::UI::Xaml::FrameworkElement findByName(
    const winrt::Windows::UI::Xaml::DependencyObject &node, const wchar_t *name, int depth)
{
    // 深度放到 40：溢出面板挂在 PopupRoot 下面，链子比任务栏本体长，24 不够。
    if (!node || depth > 40) return nullptr;
    try {
        if (auto element = node.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
            if (element.Name() == name) return element;
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        // **不能 return**：PopupRoot / 内部节点会抛 E_UNEXPECTED，一 return 整棵
        // 子树就被跳过了 —— 溢出面板正好挂在这种节点下面（实测找不到就是这原因）。
        return nullptr;
    }
    for (int i = 0; i < count; ++i) {
        winrt::Windows::UI::Xaml::DependencyObject child{nullptr};
        try {
            child = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i);
        } catch (...) {
            continue;  // 单个子级拿不到就跳过它，不要整棵放弃
        }
        if (auto found = findByName(child, name, depth + 1)) return found;
    }
    return nullptr;
}

// 按名字收全部匹配（托盘那种同名元素会重复）。
void collectByName(const winrt::Windows::UI::Xaml::DependencyObject &node, const wchar_t *name,
                   int depth)
{
    if (!node || depth > 24) return;
    try {
        if (auto element = node.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
            if (element.Name() == name) g_trayCandidates.push_back(element);
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        collectByName(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i), name,
                      depth + 1);
    }
}

// 胶囊子树里所有带底色的元素（按钮/搜索框的深色底就在这一层）。亚克力模式下
// 玻璃本身是暗的，这些深色底叠上去就成一块块的"黑块"，必须全部置空。
constexpr int kMaxPillPaintTargets = 32;
PaintTarget g_pillTargets[kMaxPillPaintTargets];
int g_pillTargetCount = 0;

// 收集胶囊子树里所有"在画底色"的元素，供置空/还原使用。
void collectPillBackgrounds(const winrt::Windows::UI::Xaml::DependencyObject &node, int depth)
{
    if (!node || depth > 12 || g_pillTargetCount >= kMaxPillPaintTargets) return;
    try {
        const int kind = paintableKind(node);
        if (kind != 0 && hasBrush(node, kind)) {
            PaintTarget &target = g_pillTargets[g_pillTargetCount];
            target.object = node;
            target.kind = kind;
            target.original = nullptr;
            target.saved = false;
            ++g_pillTargetCount;
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        collectPillBackgrounds(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i),
                               depth + 1);
    }
}

// 从背景元素往上找 Taskbar.TaskbarFrame（上游也是这么定位的）。
winrt::Windows::UI::Xaml::FrameworkElement taskbarFrame()
{
    winrt::Windows::UI::Xaml::DependencyObject current =
        g_taskbarBackgroundElement.try_as<winrt::Windows::UI::Xaml::DependencyObject>();
    for (int i = 0; i < 12 && current; ++i) {
        try {
            if (winrt::get_class_name(current) == L"Taskbar.TaskbarFrame") {
                return current.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
            }
            current = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(current);
        } catch (...) {
            return nullptr;
        }
    }
    return nullptr;
}

// 主题（LiquidGlass2）那条描边的**原值**：两端亮、中间深，玻璃边缘的"厚度感"全
// 靠它。之前用的是自己减淡过的三档渐变，用户反馈"有点淡"，所以照抄主题的七档。
// 注意：不要换成白色高光（试过，用户说更差）。
winrt::Windows::UI::Xaml::Media::Brush makeEdgeBrush()
{
    winrt::Windows::UI::Xaml::Media::LinearGradientBrush brush;
    brush.StartPoint({0.0f, 0.0f});
    brush.EndPoint({0.0f, 1.0f});
    const uint32_t stops[7][2] = {{0x96F0F0F0u, 0},  {0x9A8A8A8Au, 10}, {0x9A6A6A6Au, 25},
                                  {0x8C3A3A3Au, 50}, {0x9A6A6A6Au, 75}, {0x9A8A8A8Au, 90},
                                  {0x92E0E0E0u, 100}};
    for (const auto &entry : stops) {
        winrt::Windows::UI::Xaml::Media::GradientStop stop;
        stop.Color(winrt::Windows::UI::Color{static_cast<uint8_t>(entry[0] >> 24),
                                             static_cast<uint8_t>(entry[0] >> 16),
                                             static_cast<uint8_t>(entry[0] >> 8),
                                             static_cast<uint8_t>(entry[0])});
        stop.Offset(static_cast<double>(entry[1]) / 100.0);
        brush.GradientStops().Append(stop);
    }
    return brush;
}

// 外发光：主题用的是 <WindhawkBlur BlurAmount="25" TintColor="#00000000"/>，
// 也就是一圈 6px 的纯模糊描边。我们没有真模糊，用极淡的亮色描边模拟柔光
// （上下略亮、中间很淡），比直接给实色描边柔和得多。
winrt::Windows::UI::Xaml::Media::Brush makeGlowBrush()
{
    winrt::Windows::UI::Xaml::Media::LinearGradientBrush brush;
    brush.StartPoint({0.0f, 0.0f});
    brush.EndPoint({0.0f, 1.0f});
    const uint32_t stops[3][2] = {{0x40FFFFFFu, 0}, {0x1CFFFFFFu, 50}, {0x40FFFFFFu, 100}};
    for (const auto &entry : stops) {
        winrt::Windows::UI::Xaml::Media::GradientStop stop;
        stop.Color(winrt::Windows::UI::Color{static_cast<uint8_t>(entry[0] >> 24),
                                             static_cast<uint8_t>(entry[0] >> 16),
                                             static_cast<uint8_t>(entry[0] >> 8),
                                             static_cast<uint8_t>(entry[0])});
        stop.Offset(static_cast<double>(entry[1]) / 100.0);
        brush.GradientStops().Append(stop);
    }
    return brush;
}

// 白高光描边（亚克力用）：垂直白渐变，靠**亮度**（不是粗细）做出“只有部分边被点亮”
// 的立体玻璃质感 —— 顶部几乎纯白、两侧很淡、底部一圈内反射。
// 用户点名要这一版（“透明加线条凸显立体玻璃质感的那个”）。
// 注意：这是给**亚克力**用的，玻璃仍然用 makeEdgeBrush()，别把那个换掉。
winrt::Windows::UI::Xaml::Media::Brush makeHighlightBrush()
{
    winrt::Windows::UI::Xaml::Media::LinearGradientBrush brush;
    brush.StartPoint({0.0f, 0.0f});
    brush.EndPoint({0.0f, 1.0f});
    const uint32_t stops[5][2] = {{0xEBFFFFFFu, 0},  {0x5EFFFFFFu, 12}, {0x33FFFFFFu, 50},
                                  {0x5AFFFFFFu, 88}, {0xBFFFFFFFu, 100}};
    for (const auto &entry : stops) {
        winrt::Windows::UI::Xaml::Media::GradientStop stop;
        stop.Color(winrt::Windows::UI::Color{static_cast<uint8_t>(entry[0] >> 24),
                                             static_cast<uint8_t>(entry[0] >> 16),
                                             static_cast<uint8_t>(entry[0] >> 8),
                                             static_cast<uint8_t>(entry[0])});
        stop.Offset(static_cast<double>(entry[1]) / 100.0);
        brush.GradientStops().Append(stop);
    }
    return brush;
}

// 玻璃面底色：主题给托盘的值是 #39101010（约 22% 暗色）。没有真模糊可依赖，
// 一层淡底 + 描边就是"一块玻璃"的全部；alpha=0 就是完全透明。
winrt::Windows::UI::Xaml::Media::Brush makeGlassSurfaceBrush(uint8_t alpha = 0x39)
{
    winrt::Windows::UI::Xaml::Media::SolidColorBrush brush;
    brush.Color(winrt::Windows::UI::Color{alpha, 0x10, 0x10, 0x10});
    return brush;
}

// 亮版：同样一层淡底，但用**白色**。
// 任务栏/溢出面板背后通常是暗色，淡黑底在上面等于隐形 —— 用户说的"溢出面板不显示了"
// 和"玻璃跟亚克力2 没区别"都是这么来的。玻璃要的是透亮，所以玻璃用这个；
// 磨砂感的亚克力2 才用上面的暗底。
winrt::Windows::UI::Xaml::Media::Brush makeWhiteSurfaceBrush(uint8_t alpha = 0x1C)
{
    winrt::Windows::UI::Xaml::Media::SolidColorBrush brush;
    brush.Color(winrt::Windows::UI::Color{alpha, 0xFF, 0xFF, 0xFF});
    return brush;
}

// 全透明刷子：清黑块时用它代替 nullptr。Background=null 的元素不再参与命中测试，
// 按钮就点不动了（实测的 bug）；换成透明刷子视觉上一样，但还能点。
winrt::Windows::UI::Xaml::Media::Brush makeTransparentBrush()
{
    winrt::Windows::UI::Xaml::Media::SolidColorBrush brush;
    brush.Color(winrt::Windows::UI::Color{0, 0, 0, 0});
    return brush;
}

// 菜单那层底色：菜单必须有对比度，所以给一块半透明暗底（没模糊可依赖），
// 外面再套同一条灰渐变描边 —— 跟胶囊、托盘是同一套语言。
winrt::Windows::UI::Xaml::Media::Brush makeMenuSurfaceBrush()
{
    winrt::Windows::UI::Xaml::Media::SolidColorBrush brush;
    brush.Color(winrt::Windows::UI::Color{0xB4, 0x1A, 0x1A, 0x1A});
    return brush;
}

winrt::Windows::UI::Xaml::Controls::Border findFirstBorder(
    const winrt::Windows::UI::Xaml::DependencyObject &node, int depth)
{
    if (!node || depth > 6) return nullptr;
    try {
        if (auto border = node.try_as<winrt::Windows::UI::Xaml::Controls::Border>()) return border;
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return nullptr;
    }
    for (int i = 0; i < count; ++i) {
        if (auto found = findFirstBorder(
                winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i), depth + 1)) {
            return found;
        }
    }
    return nullptr;
}

// 弹出菜单（右键菜单 / flyout）也套同样的玻璃样式。
// 菜单是临时元素，每次打开都是新建的，所以不需要保存/还原。
bool styleMenuFlyout(const winrt::Windows::UI::Xaml::DependencyObject &node)
{
    auto presenter = node.try_as<winrt::Windows::UI::Xaml::Controls::Control>();
    if (!presenter) return false;
    presenter.Background(nullptr);
    presenter.BorderThickness(winrt::Windows::UI::Xaml::Thickness{0, 0, 0, 0});
    presenter.CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{12, 12, 12, 12});

    auto border = findFirstBorder(node, 0);
    if (!border) return false;
    border.Background(makeMenuSurfaceBrush());
    border.BorderBrush(makeEdgeBrush());
    border.BorderThickness(winrt::Windows::UI::Xaml::Thickness{0.7, 1.3, 0.7, 0.7});
    border.CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{12, 12, 12, 12});
    return true;
}

// Panel 基类没有 CornerRadius / BorderBrush / BorderThickness，Grid / StackPanel 才有，
// 所以托盘那个元素得先看看到底是哪种。
template <typename F>
void withPanel(const winrt::Windows::UI::Xaml::FrameworkElement &element, F &&fn)
{
    if (!element) return;
    if (auto grid = element.try_as<winrt::Windows::UI::Xaml::Controls::Grid>()) {
        fn(grid);
        return;
    }
    if (auto stack = element.try_as<winrt::Windows::UI::Xaml::Controls::StackPanel>()) {
        fn(stack);
        return;
    }
}

// 找那种“一块深色底”的 Border：任务栏按钮的 BackgroundElement、搜索框的
// SearchPillBackgroundElement 等。它们就是看着像黑块的东西。
void collectBlockBorders(const winrt::Windows::UI::Xaml::DependencyObject &node, int depth)
{
    if (!node || depth > 24) return;
    try {
        if (auto border = node.try_as<winrt::Windows::UI::Xaml::Controls::Border>()) {
            const auto name = border.Name();
            const std::wstring_view view(name.c_str());
            if (view == L"BackgroundElement" || view == L"SearchPillBackgroundElement" ||
                view == L"OverflowFlyoutBackgroundBorder" || view == L"BackgroundBorder" ||
                view == L"SearchBoxBackgroundElement") {
                g_blockTargets.push_back(border);
                g_blockBrushes.push_back(border.Background());
            }
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        collectBlockBorders(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i),
                            depth + 1);
    }
}

// 找不到托盘时把候选元素打出来（类名前缀 SystemTray. / 名字非空）。
void logTrayCandidates(const winrt::Windows::UI::Xaml::DependencyObject &node, int depth)
{
    if (!node || depth > 24) return;
    try {
        if (auto element = node.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
            const auto className = winrt::get_class_name(element);
            const auto name = element.Name();
            if (std::wstring_view(className.c_str()).rfind(L"SystemTray.", 0) == 0 && !name.empty()) {
                logLine("info", L"托盘候选: " + std::wstring(className.c_str()) + L" #"
                                    + std::wstring(name.c_str()));
            }
        }
    } catch (...) {
    }
    int count = 0;
    try {
        count = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChildrenCount(node);
    } catch (...) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        logTrayCandidates(winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetChild(node, i),
                          depth + 1);
    }
}

// 溢出面板（“显示隐藏的图标”）的**唯一**一套样式，只此一处 —— 当前启用的是**原版**。
// 以前这里有两份各写各的（树事件路径 + apply 兜底），参数还不一样，所以面板时而“只有一圈”、
// 时而“多一圈” —— 用户反复报的“样式无故掉了/乱了”有一半就是这个。以后再调样式**只改这个函数**。
//
// 原版参数（用户认可、且与任务栏胶囊同源）：
//   Background      = makeGlassSurfaceBrush(0x15)，8% 暗色
//   CornerRadius    = 27（面板高 156 的 ≈35%；任务栏胶囊只有 46 高，要按比例折成 16，
//                        直接抄 27 会超半高被强制成半圆端 → “左右两边太凸”）
//   BorderThickness = 1,1,1,1（**均匀细线**）
//   BorderBrush     = makeEdgeBrush()，垂直渐变 → 上边落在最亮档，所以上边自然高亮
//
// （另有一版“不描边”的做法，几乎全透 + 大圆角、不画描边，用户说“挺有特色，以后可以作为新样式”，
//   已记录在 LIQUID_GLASS_HANDOFF.md 的“样式变体”小节，**当前没有启用**。）
// 溢出面板是 explorer 的临时元素。套样式前先把**原生值**记下来，点“系统默认”时写回。
//
// 两个关键约束（都是踩过的坑）：
// 1. **原生值只记一次**（`captured`），绝不能每次重记 —— 否则还原后再套一次就会把
//    “我们自己设的值”当成原生值存起来，以后永远还原不回去。
// 2. **`handle` 不能在还原时清零**。元素是长期复用的（只是样式被 explorer 重置），
//    清掉句柄就等于以后再也找不到它 —— 表现就是“切换一下就又没用了”。
//
// 另外访问面板**必须用句柄**：它挂在 `PopupRoot` 下，`findByName(g_root, ...)` 找不到它。
struct OverflowPanelOriginal {
    bool captured = false;      // 原生值是否已记录（只记一次）
    InstanceHandle handle = 0;  // 面板元素句柄（长期保留）
    winrt::Windows::UI::Xaml::Media::Brush background{nullptr};
    winrt::Windows::UI::Xaml::Media::Brush borderBrush{nullptr};
    winrt::Windows::UI::Xaml::Thickness thickness{0, 0, 0, 0};
    winrt::Windows::UI::Xaml::CornerRadius corner{0, 0, 0, 0};
};
OverflowPanelOriginal g_overflowOriginal;

bool applyOverflowPanelStyle(const winrt::Windows::UI::Xaml::FrameworkElement &element)
{
    if (!element) return false;
    try {
        const auto background = makeGlassSurfaceBrush(0x15);
        const auto edge = makeEdgeBrush();
        const auto corner = winrt::Windows::UI::Xaml::CornerRadius{27, 27, 27, 27};
        const auto thickness = winrt::Windows::UI::Xaml::Thickness{1, 1, 1, 1};
        if (auto border = element.try_as<winrt::Windows::UI::Xaml::Controls::Border>()) {
            // 原生值**只记一次**（见结构体上方注释）。
            if (!g_overflowOriginal.captured) {
                g_overflowOriginal.background = border.Background();
                g_overflowOriginal.borderBrush = border.BorderBrush();
                g_overflowOriginal.thickness = border.BorderThickness();
                g_overflowOriginal.corner = border.CornerRadius();
                g_overflowOriginal.captured = true;
                logLine("diag", L"面板原生值已记录（本地 radius="
                                      + std::to_wstring(static_cast<long long>(
                                            g_overflowOriginal.corner.TopLeft))
                                      + L"）");
            }
            border.Background(background);
            border.CornerRadius(corner);
            border.BorderThickness(thickness);
            border.BorderBrush(edge);
        } else if (auto grid = element.try_as<winrt::Windows::UI::Xaml::Controls::Grid>()) {
            grid.Background(background);
            grid.CornerRadius(corner);
            grid.BorderThickness(thickness);
            grid.BorderBrush(edge);
        } else if (auto panel = element.try_as<winrt::Windows::UI::Xaml::Controls::Panel>()) {
            // Panel 基类只有 Background（CornerRadius / BorderBrush 那些是 Grid/Control 才有的）。
            panel.Background(background);
        } else if (auto control = element.try_as<winrt::Windows::UI::Xaml::Controls::Control>()) {
            control.Background(background);
            control.CornerRadius(corner);
            control.BorderThickness(thickness);
            control.BorderBrush(edge);
        } else {
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

// 把溢出面板还原成原生（RESTORE / 切到“系统默认”时调）。
// 找不到面板（关着）也要把 valid 清掉，这样下次打开时会重新记录原生值。
// 定义在下面（逐层向上搜 PopupRoot），这里先用。
winrt::Windows::UI::Xaml::FrameworkElement findOverflowPanel();

// 重放树的限频时间戳（replayVisualTree 的调用点用它做 10 秒限频）。
DWORD g_lastReplayTick = 0;

// 面板选项变了：允许下一次重放马上发生，不等 10 秒限频。
void allowImmediateTreeReplay()
{
    g_lastReplayTick = 0;
}

// 实现在后面（TAP 那边）。
void replayVisualTree();

void restoreOverflowPanelStyle()
{
    logLine("diag", std::wstring(L"面板还原: captured=")
                          + (g_overflowOriginal.captured ? L"1" : L"0")
                          + L" handle=" + std::to_wstring(g_overflowOriginal.handle));
    if (!g_overflowOriginal.captured) return;
    try {
        // **优先用记下的句柄**（树事件修好 Type 判断后就能正常记到了），
        // 找不到再退回逐层搜索 —— findOverflowPanel() 单独用往往搜不到。
        winrt::Windows::UI::Xaml::FrameworkElement element{nullptr};
        if (g_diagnostics && g_overflowOriginal.handle != 0) {
            IInspectable *raw = nullptr;
            if (SUCCEEDED(g_diagnostics->GetIInspectableFromHandle(g_overflowOriginal.handle,
                                                                  &raw)) &&
                raw) {
                winrt::Windows::Foundation::IInspectable inspectable{
                    raw, winrt::take_ownership_from_abi};
                element = inspectable.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
            }
        }
        if (!element) element = findOverflowPanel();
        if (!element) {
            // 找不到面板：让 TAP 重放一次树（面板在别的 island 里，遍历搜不到）。
            // 这里同样限频，但比 applyState 那条宽松的路径慢一点没关系。
            const DWORD now = GetTickCount();
            if (now - g_lastReplayTick > 2000) {
                g_lastReplayTick = now;
                ::replayVisualTree();
            }
            logLine("info", L"面板还原: 没找到面板（关着，无需还原）");
            return;
        }
        if (auto border = element.try_as<winrt::Windows::UI::Xaml::Controls::Border>()) {
            border.Background(g_overflowOriginal.background);
            border.BorderBrush(g_overflowOriginal.borderBrush);
            border.BorderThickness(g_overflowOriginal.thickness);
            border.CornerRadius(g_overflowOriginal.corner);
            logLine("info", L"溢出面板 -> 已还原成原生");
        }
    } catch (...) {
        logLine("warning", L"面板还原失败");
    }
    // 注意：**不清 captured / handle** —— 元素是长期复用的，留着以后切回玻璃/亚克力时用。
}

// 面板样式重设（轮询用）。返回 true 表示成功重设了一次。
bool refreshOverflowPanelStyle()
{
    try {
        winrt::Windows::UI::Xaml::FrameworkElement element{nullptr};
        // 先用记下的句柄（树事件抓到过就最快），**拿不到就直接搜** ——
        // 以前没有这个兜底，而树事件 4 次只来 1 次，所以面板“大部分时候基本无效”。
        if (g_diagnostics && g_overflowOriginal.handle != 0) {
            IInspectable *raw = nullptr;
            if (SUCCEEDED(g_diagnostics->GetIInspectableFromHandle(g_overflowOriginal.handle,
                                                                  &raw)) &&
                raw) {
                winrt::Windows::Foundation::IInspectable inspectable{
                    raw, winrt::take_ownership_from_abi};
                element = inspectable.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
            }
        }
        if (!element) element = findOverflowPanel();
        if (!element) {
            // 找不到面板：让 TAP 重放一次树，下一轮就能重新捕获句柄。
            // **限频 10 秒**，不然每一轮都刷整棵树（几千元素，太贵）。
            const DWORD now = GetTickCount();
            if (now - g_lastReplayTick > 10000) {
                g_lastReplayTick = now;
                ::replayVisualTree();
            }
            return false;
        }
        return applyOverflowPanelStyle(element);
    } catch (...) {
        return false;
    }
}

// 溢出面板是否有自己的样式。**与任务栏模式解耦**（用户建议：面板单独一个按钮）：
// 面板只看 `overflowMode`，不再跟着任务栏的玻璃/亚克力走 —— 以前挤在一个开关里，
// 切任务栏模式就会连带面板，任何一步错就“一会行一会不行”。
bool overflowStyleEnabled()
{
    return g_state.overflowMode == CanvasTaskbarModeBlur
           || g_state.overflowMode == CanvasTaskbarModeAcrylic;
}

// 找溢出面板（`Border#OverflowFlyoutBackgroundBorder`）。
//
// **不要只用 `findByName(g_root, ...)`**：这个面板挂在 `PopupRoot` 下，可能不在
// `g_root` 那棵子树里（实测找不到，那时面板明明开着）。所以从 `g_root` 出发**逐层向上**，
// 每上一层都往下搜一遍 —— 总能搜到 PopupRoot 那一层。
// 也**不要依赖树事件记句柄**：那个事件实测 4 次开面板只来 1 次，拿不到句柄就永久失效
// （用户报的“从别的切换成玻璃，直接变不回来了”）。
winrt::Windows::UI::Xaml::FrameworkElement findOverflowPanel()
{
    winrt::Windows::UI::Xaml::DependencyObject node =
        g_root ? g_root.try_as<winrt::Windows::UI::Xaml::DependencyObject>() : nullptr;
    for (int i = 0; i < 40 && node; ++i) {
        try {
            if (auto found = findByName(node, L"OverflowFlyoutBackgroundBorder", 0)) return found;
        } catch (...) {
        }
        try {
            auto parent = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(node);
            if (!parent) break;
            node = parent;
        } catch (...) {
            break;
        }
    }
    return nullptr;
}

// 胶囊的底：在 `clearElementBackground()` **之后**调（那个函数会把背景层子树里的刷子全清掉，
// 胶囊底就在其中 —— 否则“底永远看不见”）。这里两个模式都不铺底，只保证底是干净的。
void applyPillFill()
{
    if (!g_grid) return;
    try {
        auto grid2 = g_grid.try_as<winrt::Windows::UI::Xaml::Controls::Grid>();
        if (!grid2) return;
        grid2.Background(nullptr);
    } catch (...) {
    }
}

bool apply()
{
    if (!g_taskbarBackgroundElement) return false;
    try {
        auto frame = taskbarFrame();
        if (!frame) {
            logLine("warning", L"液态玻璃：没找到 Taskbar.TaskbarFrame");
            return false;
        }
        auto grid = findByName(frame, L"RootGrid", 0);
        if (!grid) {
            logLine("warning", L"液态玻璃：没找到 Grid#RootGrid");
            return false;
        }
        auto grid2 = grid.try_as<winrt::Windows::UI::Xaml::Controls::Grid>();
        if (!grid2) {
            logLine("warning", L"液态玻璃：RootGrid 不是 Grid");
            return false;
        }

        if (!g_saved.valid) {
            g_saved.width = frame.Width();
            g_saved.minWidth = frame.MinWidth();
            g_saved.maxWidth = frame.MaxWidth();
            g_saved.align = frame.HorizontalAlignment();
            g_saved.margin = frame.Margin();
            g_saved.corner = grid2.CornerRadius();
            g_saved.border = grid2.BorderThickness();
            g_saved.padding = grid2.Padding();
            g_saved.borderBrush = grid2.BorderBrush();
            g_saved.gridBackground = grid2.Background();
            g_saved.valid = true;
        }

        g_frame = frame;
        g_grid = grid;
        g_fill = findByName(frame, L"BackgroundFill", 0);
        g_stroke = findByName(frame, L"BackgroundStroke", 0);
        if (g_fill && !g_applied) g_saved.fillVisibility = g_fill.Visibility();
        if (g_stroke && !g_applied) g_saved.strokeVisibility = g_stroke.Visibility();

        // 浮动胶囊：宽度自适应、居中、四周留边（别动这几行，图标位置会跟着变）。
        // 下留白 1：大胶囊，底边贴屏（用户明确选了这个 —— 大比"底边可见"重要）。
        frame.Width(std::numeric_limits<double>::quiet_NaN());
        frame.MinWidth(100.0);
        frame.MaxWidth(1200.0);
        frame.HorizontalAlignment(winrt::Windows::UI::Xaml::HorizontalAlignment::Center);
        frame.Margin(winrt::Windows::UI::Xaml::Thickness{0, 1, 12, 1});

        // 玻璃与亚克力的差异**只在底色**（用户要“亚克力不要和玻璃一模一样”）：
        //   亚克力（mode 3） = **透明 + 白高光描边**，靠亮度做出立体玻璃质感
        //   玻璃（mode 2）   = 极淡黑底（0x15）+ 均匀细描边，几乎全透
        // 胶囊形状两者一致（用户要求“胶囊别扔了”）。
        const bool acrylicMode = g_state.mode == CanvasTaskbarModeAcrylic;

        grid2.CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{16, 16, 16, 16});
        if (acrylicMode) {
            grid2.BorderBrush(makeHighlightBrush());
            grid2.BorderThickness(winrt::Windows::UI::Xaml::Thickness{1.6, 1.6, 1.6, 1.6});
        } else {
            // 线条**和托盘 / 溢出面板完全同一条**（同一个 makeEdgeBrush、都不减淡）。
            // 以前这里多写了 `edge.Opacity(0.55)`，导致任务栏的线比那两处淡 45% ——
            // 用户明确要求"至少和它们一致"（原话：比系统托盘和溢出面板的要淡一点）。
            // 不要再加 Opacity 减淡；要更重就调 makeEdgeBrush 的 alpha，但那会同时影响托盘。
            grid2.BorderBrush(makeEdgeBrush());
            grid2.BorderThickness(winrt::Windows::UI::Xaml::Thickness{1, 1, 1, 1});
        }

        // 左右各 14：胶囊变宽、图标不贴边（用户要的"大号版"）。
        grid2.Padding(winrt::Windows::UI::Xaml::Thickness{14, 0, 14, 0});
        // 底：两个模式都**不铺**（亚克力靠白高光描边出立体感，玻璃靠极淡底）。
        grid2.Background(nullptr);

        // 胶囊的"三件套"就画在这两个矩形上（主题的做法）：
        //   BackgroundFill   = 淡底 + 自己的 1px 描边（主题 TintColor=#14090909）
        //   BackgroundStroke = 外发光（主题是 Blur(25) 的 6px 纯模糊描边）
        // 所以我们没模糊，底就用同色但稍浓一点（用户要"稍大稍更明显"），
        // 描边靠 RootGrid 那条渐变（有粗有细），外发光用极淡亮色模拟。
        if (auto fillRect = g_fill
                                ? g_fill.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                : nullptr) {
            if (!g_applied) {
                g_saved.fillBrush = fillRect.Fill();
                g_saved.fillStroke = fillRect.Stroke();
                g_saved.fillStrokeThickness = fillRect.StrokeThickness();
                g_saved.fillRadiusX = fillRect.RadiusX();
                g_saved.fillRadiusY = fillRect.RadiusY();
            }
            fillRect.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
            // 极淡底（两模式共用）：亚克力的立体感靠 RootGrid 的白高光描边，不靠底。
            fillRect.Fill(makeGlassSurfaceBrush(0x15));
            fillRect.Stroke(nullptr);
            fillRect.RadiusX(16);
            fillRect.RadiusY(16);
        } else if (g_fill) {
            g_fill.Visibility(winrt::Windows::UI::Xaml::Visibility::Collapsed);
        }
        if (auto strokeRect = g_stroke
                                  ? g_stroke.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                  : nullptr) {
            if (!g_applied) {
                g_saved.glowFill = strokeRect.Fill();
                g_saved.glowStroke = strokeRect.Stroke();
                g_saved.glowStrokeThickness = strokeRect.StrokeThickness();
                g_saved.glowRadiusX = strokeRect.RadiusX();
                g_saved.glowRadiusY = strokeRect.RadiusY();
            }
            // 外发光两个模式都关：Rectangle.Stroke 是均匀实心、没有渐隐，
            // 10px 白边叠上去必然留一条硬分割线（用户报的“线条生硬”）。
            strokeRect.Visibility(winrt::Windows::UI::Xaml::Visibility::Collapsed);
        } else if (g_stroke) {
            g_stroke.Visibility(winrt::Windows::UI::Xaml::Visibility::Collapsed);
        }

        // 系统托盘：主题里它是一块自己的玻璃块（ElementBackground + 8px 圆角 + 边距 6）。
        // 同名元素不止一个（溢出菜单里也有），所以全收下来，取位置上最靠右的那个：
        // 任务栏上真正显示的那块托盘在最右边。
        g_root = topAncestor();
        if (g_root) {
            g_trayCandidates.clear();
            collectByName(g_root, L"SystemTrayFrameGrid", 0);
            if (g_trayCandidates.empty()) {
                // 名字对不上时把带 SystemTray 前缀的元素名都打出来，方便对表。
                logTrayCandidates(g_root, 0);
            }
            double bestX = -1e9;
            for (auto &candidate : g_trayCandidates) {
                double x = 0.0;
                double y = 0.0;
                try {
                    const auto point =
                        candidate.TransformToVisual(nullptr).TransformPoint({0.0f, 0.0f});
                    x = point.X;
                    y = point.Y;
                } catch (...) {
                }
                wchar_t info[192] = {};
                swprintf(info, std::size(info), L"托盘候选: %s#%s %.0fx%.0f @%.0f,%.0f",
                         winrt::get_class_name(candidate).c_str(), candidate.Name().c_str(),
                         candidate.ActualWidth(), candidate.ActualHeight(), x, y);
                logLine("info", info);
                if (x > bestX) {
                    bestX = x;
                    g_tray = candidate;
                }
            }
            if (g_tray) {
                logLine("info", L"托盘块目标: " + std::wstring(winrt::get_class_name(g_tray).c_str())
                                    + L"#" + std::wstring(g_tray.Name().c_str()) + L" 候选 "
                                    + std::to_wstring(g_trayCandidates.size()) + L" 个");
            }
        }
        if (g_tray) {
            withPanel(g_tray, [&](auto &&panel) {
                if (!g_applied) {
                    g_saved.trayBackground = panel.Background();
                    g_saved.trayCorner = panel.CornerRadius();
                    g_saved.trayBorder = panel.BorderThickness();
                    g_saved.trayBorderBrush = panel.BorderBrush();
                    g_saved.trayMargin = g_tray.Margin();
                }
                // 一块玻璃 = 淡白底 + 圆角 + 细描边（和溢出面板、胶囊同一套语言）。
                // 这里原来给的是 nullptr（完全透明）—— 而它本身就不画底，
                // 所以用户说"托盘一直没变化"是必然的（黑块那边也踩过同一个坑）。
                panel.Background(makeGlassSurfaceBrush(0x15));
                panel.CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{12, 12, 12, 12});
                panel.BorderThickness(winrt::Windows::UI::Xaml::Thickness{1, 1, 1, 1});
                panel.BorderBrush(makeEdgeBrush());
            });
            g_tray.Margin(winrt::Windows::UI::Xaml::Thickness{0, 1, 0, 1});
        }

        // 托盘图标 / 任务栏按钮的圆角（主题：ElementCornerRadius=8）。
        if (!g_applied && g_root) {
            collectByClass(g_root, L"SystemTray.ChevronIconView", 0);
            collectByClass(g_root, L"SystemTray.OmniButton", 0);
            collectByClass(g_root, L"Taskbar.TaskListButton", 0);
            collectByClass(g_root, L"Taskbar.ExperienceToggleButton", 0);
            for (size_t i = 0; i < g_iconTargets.size(); ++i) {
                g_iconTargets[i].CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{8, 8, 8, 8});
            }

            // 黑块：按钮/搜索框那层深色底全部清掉，让它们浮在玻璃上。
            // 用透明刷子而不是 nullptr —— nullptr 会让按钮不再接收点击。
            if (g_root) collectBlockBorders(g_root, 0);
            for (size_t i = 0; i < g_blockTargets.size(); ++i) {
                g_blockTargets[i].Background(makeTransparentBrush());
            }
            // 按名字挑的那几个不够：按钮面板自己还带底色，亚克力下会显成黑块。
            // 干脆把胶囊子树里所有带底色的元素都收下来置空（能还原）。
            g_pillTargetCount = 0;
            collectPillBackgrounds(g_frame, 0);
            for (int i = 0; i < g_pillTargetCount; ++i) {
                paintElement(g_pillTargets[i], makeTransparentBrush());
            }
            logLine("info", L"黑块清理：按钮/搜索框底 " + std::to_wstring(g_blockTargets.size())
                                + L" 个，胶囊内底色 " + std::to_wstring(g_pillTargetCount)
                                + L" 个，圆角元素 " + std::to_wstring(g_iconTargets.size()) + L" 个");
        }

        // 玻璃与亚克力**同一套**（用户要求：“亚克力2 用之前那个玻璃的”）。
        // 必须在黑块清理**之后**设：collectPillBackgrounds 会把 BackgroundFill/BackgroundStroke
        // 也当成"带底色的元素"清掉（实测底永远看不见就是这个原因）。
        if (auto fillRect = g_fill ? g_fill.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                  : nullptr) {
            fillRect.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
            // 极淡底（两模式共用）—— 必须和上面那一处保持一致。
            fillRect.Fill(makeGlassSurfaceBrush(0x15));
            fillRect.Stroke(nullptr);
            // 圆角按**比例**来：溢出面板 27 是按它高 156 定的（≈35% 高度），
            // 胶囊只有 46 高，27 已经超过半高 → 被强制成半圆端，左右就"太凸"（用户报的）。
            // 46 × 35% ≈ 16。
            fillRect.RadiusX(16);
            fillRect.RadiusY(16);
        }

        // 注意：grid2 的圆角/描边**只在上面设一次**（1866 行往上那处）。
        // 这里原本还有一份重复的，会把它覆盖掉 —— 那是"改了参数却没效果"的根源，已删除。

        // 外发光两种模式都关掉：XAML 描边是均匀实心的、没有渐隐，那圈叠上去必然留下
        // 一条硬分割线（用户报的"线条生硬"）。要过渡就调底和描边，别堆描边。
        if (auto strokeRect = g_stroke
                                  ? g_stroke.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                  : nullptr) {
            strokeRect.Visibility(winrt::Windows::UI::Xaml::Visibility::Collapsed);
        }

        // 溢出面板兜底：面板关着时找不到（无害），开着时每次 apply 都重设一遍。
        // 面板样式**只有 `applyOverflowPanelStyle` 一处**，不要再在这里写第二份参数。
        if (g_root) {
            if (auto overflow = findByName(g_root, L"OverflowFlyoutBackgroundBorder", 0)) {
                if (applyOverflowPanelStyle(overflow)) {
                    logLine("info", L"托盘溢出面板 -> 玻璃样式（apply 兜底）");
                }
            }
        }

        g_applied = true;

        wchar_t info[192] = {};
        swprintf(info, std::size(info),
                 L"液态玻璃：TaskbarFrame %.0fx%.0f（Width=Auto MaxWidth=1200 居中），"
                 L"RootGrid %.0fx%.0f",
                 g_frame.ActualWidth(), g_frame.ActualHeight(), grid2.ActualWidth(),
                 grid2.ActualHeight());
        logLine("info", info);
        return true;
    } catch (const winrt::hresult_error &error) {
        logLine("warning", L"液态玻璃应用失败: " + hex(error.code()));
    } catch (...) {
        logLine("warning", L"液态玻璃应用失败：未知异常");
    }
    return false;
}

winrt::Windows::UI::Xaml::FrameworkElement grid()
{
    return g_grid;
}

winrt::Windows::UI::Xaml::FrameworkElement trayElement()
{
    return g_tray;
}

void restore()
{
    if (!g_applied && !g_saved.valid) return;
    try {
        if (g_tray) {
            withPanel(g_tray, [&](auto &&panel) {
                panel.Background(g_saved.trayBackground);
                panel.CornerRadius(g_saved.trayCorner);
                panel.BorderThickness(g_saved.trayBorder);
                panel.BorderBrush(g_saved.trayBorderBrush);
            });
            g_tray.Margin(g_saved.trayMargin);
        }
        for (size_t i = 0; i < g_iconTargets.size() && i < g_iconCorners.size(); ++i) {
            g_iconTargets[i].CornerRadius(g_iconCorners[i]);
        }
        for (size_t i = 0; i < g_blockTargets.size() && i < g_blockBrushes.size(); ++i) {
            g_blockTargets[i].Background(g_blockBrushes[i]);
        }
        for (int i = 0; i < g_pillTargetCount; ++i) {
            if (g_pillTargets[i].saved) {
                paintElement(g_pillTargets[i], g_pillTargets[i].original);
            }
        }
        g_pillTargetCount = 0;
        g_iconTargets.clear();
        g_iconCorners.clear();
        g_blockTargets.clear();
        g_blockBrushes.clear();
        if (auto grid2 = g_grid ? g_grid.try_as<winrt::Windows::UI::Xaml::Controls::Grid>() : nullptr) {
            grid2.Background(nullptr);
            grid2.CornerRadius(g_saved.corner);
            grid2.BorderThickness(g_saved.border);
            grid2.BorderBrush(g_saved.borderBrush);
            grid2.Padding(g_saved.padding);
            // 还原成修改前的原样：白底（亚克力）必须清掉。
            grid2.Background(g_saved.gridBackground);
        }
        if (g_frame) {
            g_frame.Width(g_saved.width);
            g_frame.MinWidth(g_saved.minWidth);
            g_frame.MaxWidth(g_saved.maxWidth);
            g_frame.HorizontalAlignment(g_saved.align);
            g_frame.Margin(g_saved.margin);
        }
        if (auto fillRect = g_fill
                                ? g_fill.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                : nullptr) {
            fillRect.Fill(g_saved.fillBrush);
            fillRect.Stroke(g_saved.fillStroke);
            fillRect.StrokeThickness(g_saved.fillStrokeThickness);
            fillRect.RadiusX(g_saved.fillRadiusX);
            fillRect.RadiusY(g_saved.fillRadiusY);
        }
        if (auto strokeRect = g_stroke
                                  ? g_stroke.try_as<winrt::Windows::UI::Xaml::Shapes::Rectangle>()
                                  : nullptr) {
            strokeRect.Fill(g_saved.glowFill);
            strokeRect.Stroke(g_saved.glowStroke);
            strokeRect.StrokeThickness(g_saved.glowStrokeThickness);
            strokeRect.RadiusX(g_saved.glowRadiusX);
            strokeRect.RadiusY(g_saved.glowRadiusY);
        }
        if (g_fill) g_fill.Visibility(g_saved.fillVisibility);
        if (g_stroke) g_stroke.Visibility(g_saved.strokeVisibility);
    } catch (...) {
    }
    g_applied = false;
    g_root = nullptr;
    g_frame = nullptr;
    g_grid = nullptr;
    g_fill = nullptr;
    g_stroke = nullptr;
    g_tray = nullptr;
    g_trayCandidates.clear();
    g_saved = Saved{};
    logLine("info", L"液态玻璃已还原（浮动形状 / 描边 / 背景 / 托盘）");
}

// 溢出面板“无故掉样式”的兜底轮询（由 overflowWatchThread 每 1.2s 在 UI 线程上调一次）。
//
// 为什么必须轮询：实测 `AdviseVisualTreeChange` 事件 4 次开面板**只来 1 次** —— 元素被复用，
// 只有首次建树才有 Added 事件。所以面板一旦重建就可能没人给它套样式，表现成“又变回系统那个
// 灰方块”，也就是用户报的“无故掉样式”。而 `applyTaskbarBackground()` 只在推状态时跑，盖不住
// 这个窗口期。
//
// 幂等：重复套同样的值无害，所以这里不做“是否已经是我设的”判断 —— 保持简单。
// 不写日志：1.2s 一次会把日志刷爆，判定请用截图。
// 放在 namespace 内是因为 `g_root` 和 `findByName` 都在这层。
void pollOverflowPanel()
{
    if (!overflowStyleEnabled()) return;
    // 靠记下的句柄重设。面板不在任务栏岛根子树里，findByName(g_root, ...) 找不到它。
    refreshOverflowPanelStyle();
}

}  // namespace liquidglass

// 玻璃和形状是一体的，统一收尾，避免漏一个。
void resetGlassAndShape()
{
    detachAllGlassLayers();
    liquidglass::restore();
}

// 当前进程是不是任务栏的宿主（explorer）。托盘/任务栏都在这个进程里，
// 其它目标（设置/通知/开始菜单/搜索）虽然也被注入，但任务栏这套外观
// 不该由它们来改——它们的玻璃还没实现，所以现在保持不动。
bool ownsTaskbarWindow()
{
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD owner = 0;
    if (tray) GetWindowThreadProcessId(tray, &owner);
    cached = (owner == GetCurrentProcessId()) ? 1 : 0;
    logLine("info", cached ? L"本进程是任务栏宿主，接管任务栏外观"
                          : L"本进程不是任务栏宿主，跳过任务栏外观");
    return cached != 0;
}

// 玻璃由窗口 acccent / 组合层出的时候，XAML 背景必须让位——它本身是块
// 近乎不透明的亚克力，会把下面那层整个盖住。
void hideElementBackground(bool hide)
{
    g_taskbarBackgroundElement.Visibility(
        hide ? winrt::Windows::UI::Xaml::Visibility::Collapsed
             : winrt::Windows::UI::Xaml::Visibility::Visible);
    g_taskbarBackgroundElement.Opacity(hide ? 0.0 : 1.0);
    logElementState(hide ? L"接管后" : L"未接管");
}

// 组合层玻璃专用：不能把元素折叠掉（折叠后挂在它上面的子视觉也不画了），
// 只能把它的背景刷子清空、保持 Visible。亚克力胶囊走的就是这条。
int clearElementBackground()
{
    int cleared = 0;
    for (int i = 0; i < g_paintTargetCount; ++i) {
        if (paintElement(g_paintTargets[i], nullptr)) ++cleared;
    }
    g_taskbarBackgroundElement.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
    g_taskbarBackgroundElement.Opacity(1.0);
    logElementState(L"背景已清空（组合层玻璃）");
    return cleared;
}

// 通用玻璃样式：非任务栏进程（开始菜单 / 设置 / 通知中心…）只做这一件事 ——
// 把候选背景层（面板本体）换成半透明暗底 + 圆角 + 同一套描边。
// 只动背景层自己，不动它的子树（子树里的搜索框之类再上一层色就成暗块了）。
// 通用玻璃样式要保存/还原面板本来的底色与描边。
bool g_genericTaken = false;
winrt::Windows::UI::Xaml::Media::Brush g_genericBackground{nullptr};
winrt::Windows::UI::Xaml::CornerRadius g_genericCorner{};
winrt::Windows::UI::Xaml::Media::Brush g_genericBorderBrush{nullptr};
winrt::Windows::UI::Xaml::Thickness g_genericBorder{};

void applyGenericGlass()
{
    if (!g_taskbarBackgroundElement) return;
    try {
        auto border = g_taskbarBackgroundElement.try_as<winrt::Windows::UI::Xaml::Controls::Border>();
        const bool restoring = !g_state.enabled || g_state.mode == CanvasTaskbarModeSystem;

        if (restoring) {
            restorePaintTargets();
            if (g_genericTaken && border) {
                border.Background(g_genericBackground);
                border.CornerRadius(g_genericCorner);
                border.BorderBrush(g_genericBorderBrush);
                border.BorderThickness(g_genericBorder);
            }
            g_genericTaken = false;
            logLine("info", L"通用玻璃样式 -> 已还原");
            return;
        }

        if (border && !g_genericTaken) {
            g_genericBackground = border.Background();
            g_genericCorner = border.CornerRadius();
            g_genericBorderBrush = border.BorderBrush();
            g_genericBorder = border.BorderThickness();
            g_genericTaken = true;
        }

        const auto brush = liquidglass::makeMenuSurfaceBrush();
        int painted = 0;
        if (g_paintTargetCount > 0 && paintElement(g_paintTargets[0], brush)) ++painted;
        if (border) {
            border.CornerRadius(winrt::Windows::UI::Xaml::CornerRadius{12, 12, 12, 12});
            border.BorderBrush(liquidglass::makeEdgeBrush());
            border.BorderThickness(winrt::Windows::UI::Xaml::Thickness{0.8, 2.0, 0.8, 1.2});
            ++painted;
        }
        logLine("info", L"通用玻璃样式（面板 " + std::to_wstring(static_cast<long long>(
                                                       g_taskbarBackgroundElement.ActualWidth()))
                            + L"x"
                            + std::to_wstring(static_cast<long long>(
                                  g_taskbarBackgroundElement.ActualHeight()))
                            + L"）：上色 " + std::to_wstring(painted) + L" 处");
    } catch (const winrt::hresult_error &error) {
        logLine("warning", L"通用玻璃样式失败: " + hex(error.code()));
    } catch (...) {
        logLine("warning", L"通用玻璃样式失败：未知异常");
    }
}

// 把刚才记下的候选量一遍尺寸（树事件时它们还是 0），够格就接管为背景层。
void examineProbeHandles()
{
    if (g_probeCount == 0) return;
    logLine("info", L"待查候选 " + std::to_wstring(g_probeCount) + L" 个");
    if (!g_diagnostics) {
        g_probeCount = 0;
        return;
    }
    g_bestSurfaceArea = 0.0;
    for (int i = 0; i < g_probeCount; ++i) {
        IInspectable *raw = nullptr;
        if (FAILED(g_diagnostics->GetIInspectableFromHandle(g_probeHandles[i], &raw)) || !raw) {
            continue;
        }
        winrt::Windows::Foundation::IInspectable inspectable{raw, winrt::take_ownership_from_abi};
        auto element = inspectable.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
        if (!element) continue;
        considerLargestSurface(g_probeHandles[i], std::wstring(winrt::get_class_name(element)));
    }
    g_probeCount = 0;
}

// 把当前状态应用到背景层。只能在 XAML UI 线程上调用。
void applyTaskbarBackground()
{
    try {
        if (!ownsTaskbarWindow()) {
            // 不是任务栏宿主（开始菜单 / 设置 / 通知中心…）：先量待查候选，再套通用玻璃样式。
            examineProbeHandles();
            applyGenericGlass();
            return;
        }
        if (!g_taskbarBackgroundElement) return;
        const bool restoring = !g_state.enabled || g_state.mode == CanvasTaskbarModeSystem;

        if (restoring) {
            // 诊断：确认收到的状态里 overflow 到底是什么（面板“无效”多半就卡在这）。
            {
                wchar_t dbg[160] = {};
                swprintf(dbg, std::size(dbg),
                         L"还原分支: enabled=%u mode=%u overflowMode=%u",
                         g_state.enabled, g_state.mode, g_state.overflowMode);
                logLine("diag", dbg);
            }
            // 顺序要紧：`resetGlassAndShape()` 会把 `g_root` 置空，而面板还原要靠它去找元素。
            // 面板**只看自己的 overflowMode**：只有它也是“系统默认”时才还原，
            // 否则用户切任务栏模式时会连带把面板样式也抹掉（以前就挤在一个开关里）。
            if (g_state.overflowMode == CanvasTaskbarModeSystem) {
                liquidglass::restoreOverflowPanelStyle();
            }
            resetGlassAndShape();
            // **把任务栏原本的 accent 原样写回去** —— 这才是"未修改时的原样"。
            // 不再猜"默认 = 透明"：用户系统里"透明效果"可能是关的，那时原生就不透明，
            // 强行设透明就变成"暗色透明"。没读到原始值才退回透明配方（老配方）。
            if (g_originalAccentValid) {
                applyTaskbarWindowAccent(g_originalAccent.accentState,
                                         g_originalAccent.accentFlags,
                                         g_originalAccent.gradientColor);
            } else {
                // 读不到原始值：**什么都不要设**，这是最接近“原样”的选择。
                // 绝对不要退回“透明配方”—— 用户系统里“透明效果”可能是关的，那会变成“暗色透明”。
                applyTaskbarWindowAccent(kAccentDisabled, 0, 0);
            }
            restorePaintTargets();
            g_taskbarBackgroundElement.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
            g_taskbarBackgroundElement.Opacity(1.0);
            logElementState(L"还原后");
            logLine("info", L"背景层 -> 系统默认");
            return;
        }

        if (g_state.mode == CanvasTaskbarModeClear) {
            resetGlassAndShape();
            const int applied = applyTaskbarWindowAccent(kAccentTransparent, 0x13, 0);
            restorePaintTargets();
            hideElementBackground(applied > 0);
            logLine("info", L"背景层 -> 全透明（窗口 accent 已设为透明）");
            return;
        }

        if (g_state.mode == CanvasTaskbarModeBlur
            || g_state.mode == CanvasTaskbarModeAcrylic) {
            // 玻璃 / 亚克力2 共用这一条可靠路径，区别只在 apply() 里那几组参数。
            // 不做模糊（任务栏岛上拿不到未糊的桌面，自建模糊只能更糊）。
            resetGlassAndShape();
            restorePaintTargets();
            const int transparent = applyTaskbarWindowAccent(kAccentTransparent, 0x13, 0);
            if (transparent > 0 && liquidglass::apply()) {
                // 背景层必须保持可见：胶囊的底和描边就画在它的模板里
                // （Rectangle#BackgroundFill / #BackgroundStroke）。窗口 accent 是全透明，
                // 所以不会像旧亚克力那次（host backdrop）整条发黑。
                hideElementBackground(false);
                clearElementBackground();   // 清掉系统那层深色底，否则胶囊里是实的
                // **关键**：上面这句会把胶囊的底一起清掉（它就在背景层的子树里），
                // 所以底必须在它**之后**再补一次 —— 否则“底永远看不见”（老坑，又踩了一次）。
                liquidglass::applyPillFill();
                logLine("info", g_state.mode == CanvasTaskbarModeAcrylic
                                    ? L"背景层 -> 亚克力（透明 + 白高光描边）"
                                    : L"背景层 -> 玻璃（极淡底 + 大圆角 + 匀细描边）");
                return;
            }
            logLine("warning", L"液态玻璃：窗口 accent 没生效，退回系统默认");
            resetGlassAndShape();
            restorePaintTargets();
            g_taskbarBackgroundElement.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
            g_taskbarBackgroundElement.Opacity(1.0);
            return;
        }

        // 旧亚克力（host backdrop）已搁置：XAML 盖不住的地方全是纯黑，试过两次都是这个结果。
        // 代码保留但不进入。
        resetGlassAndShape();
        restorePaintTargets();
        const int acrylicTransparent = applyTaskbarWindowAccent(kAccentTransparent, 0x13, 0);
        if (acrylicTransparent > 0 && liquidglass::apply()) {
            hideElementBackground(false);
            clearElementBackground();
            logLine("info", L"背景层 -> 亚克力2（浓底 + 有粗有细的描边 + 光晕）");
            return;
        }

        // 只有连透明 accent 都拿不到时才退回 XAML 叠色。
        const bool translucent = true;
        g_taskbarBackgroundElement.Visibility(winrt::Windows::UI::Xaml::Visibility::Visible);
        g_taskbarBackgroundElement.Opacity(1.0);
        restorePaintTargets();

        static bool described = false;
        if (!described) {
            described = true;
            for (int i = 0; i < g_paintTargetCount; ++i) {
                const std::wstring tag = L"原始画刷#" + std::to_wstring(i);
                logBrushInfo(tag.c_str(), currentBrushOf(g_paintTargets[i]));
            }
        }

        // Blur 模式刻意只给很低的 tint 透明度：越接近全透明越能看清有没有真模糊。
        uint32_t alpha = g_state.tintOpacity;
        if (g_state.mode == CanvasTaskbarModeBlur) alpha = 24;
        if (alpha > 255) alpha = 255;

        int inPlace = 0;
        for (int i = 0; i < g_paintTargetCount; ++i) {
            if (applyAcrylicInPlace(currentBrushOf(g_paintTargets[i]), static_cast<uint8_t>(alpha))) {
                ++inPlace;
            }
        }

        int painted = 0;
        if (inPlace == 0) {
            // 找不到亚克力（或本来就只剩纯色层）才退回叠色。
            const auto brush = makeSurfaceBrush(translucent);
            for (int i = 0; i < g_paintTargetCount; ++i) {
                if (paintElement(g_paintTargets[i], brush)) ++painted;
            }
        }
        logLine("info", L"背景层 -> "
                            + std::wstring(inPlace > 0 ? L"就地亚克力 x" + std::to_wstring(inPlace)
                                                       : L"叠色 x" + std::to_wstring(painted))
                            + L"，alpha=" + std::to_wstring(alpha) + L"/255");
    } catch (const winrt::hresult_error &error) {
        logLine("error", L"设置背景层失败: " + hex(error.code()));
    } catch (...) {
        logLine("error", L"设置背景层失败：未知异常");
    }
}

// 从任意线程请求应用。状态是由管道在插件工作线程上推过来的，
// 而 XAML 只能在 UI 线程上动，所以这里统一封送一次。
void requestApply()
{
    if (!g_dispatcher) {
        // 还没拿到 dispatcher（元素还没出现），等元素到达时会再应用一次。
        return;
    }
    try {
        if (g_dispatcher.HasThreadAccess()) {
            applyTaskbarBackground();
        } else {
            g_dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal,
                                  []() { applyTaskbarBackground(); });
        }
    } catch (const winrt::hresult_error &error) {
        logLine("error", L"封送到 XAML UI 线程失败: " + hex(error.code()));
    } catch (...) {
        logLine("error", L"封送到 XAML UI 线程失败：未知异常");
    }
}

// ---------------------------------------------------------------- 树转储

// 只读转储：XAML 诊断通过 IVisualTreeServiceCallback 把树里的每个元素推给我们。
// 这里只记录「类型 / 名称 / 父子关系」，不申请属性链内存，因而没有释放风险；
// 目标是弄清楚任务栏 XAML 树里到底有哪些元素，供下一步定位要改的那个。
constexpr int kMaxTreeLogLines = 4000;
constexpr int kMaxTrackedHandles = 8192;

IVisualTreeService3 *g_treeService = nullptr;
IVisualTreeServiceCallback2 *g_treeCallback = nullptr;

// 让 XAML 诊断**重放一遍整棵树**。
//
// 这是“重新拿到溢出面板句柄”的唯一可靠办法：面板在**另一个 island** 里，
// 从 `g_root` 遍历根本搜不到它（实测日志：`handle=0 g_root=1`），
// 只有 TAP 的树事件能把它推过来，而那个事件 4 次开面板只来 1 次。
// `AdviseVisualTreeChange` 会**同步重放**现有树，所以重新挂一次就能再收到一遍。
void replayVisualTree()
{
    if (!g_treeService || !g_treeCallback) return;
    try {
        g_treeService->UnadviseVisualTreeChange(g_treeCallback);
        g_treeService->AdviseVisualTreeChange(g_treeCallback);
        logLine("diag", L"已请求 XAML 重放整棵树（为了重新捕获溢出面板句柄）");
    } catch (...) {
        logLine("warning", L"重放整棵树失败");
    }
}
LONG g_treeLines = 0;
int g_propertyDumps = 0;

struct HandleDepth {
    InstanceHandle handle;
    unsigned depth;
};

HandleDepth g_handleDepths[kMaxTrackedHandles] = {};
unsigned g_handleDepthCount = 0;

unsigned depthOf(InstanceHandle handle, bool *found)
{
    for (unsigned i = 0; i < g_handleDepthCount; ++i) {
        if (g_handleDepths[i].handle == handle) {
            *found = true;
            return g_handleDepths[i].depth;
        }
    }
    *found = false;
    return 0;
}

void rememberDepth(InstanceHandle handle, unsigned depth)
{
    if (g_handleDepthCount < kMaxTrackedHandles) {
        g_handleDepths[g_handleDepthCount].handle = handle;
        g_handleDepths[g_handleDepthCount].depth = depth;
        ++g_handleDepthCount;
    }
}

std::wstring bstrText(BSTR value)
{
    return value ? std::wstring(value) : std::wstring(L"?");
}

std::wstring handleText(InstanceHandle handle)
{
    wchar_t buffer[32] = {};
    swprintf(buffer, std::size(buffer), L"0x%llX", static_cast<unsigned long long>(handle));
    return buffer;
}

// 只对任务栏相关的少数元素展开属性链（其余元素只记类型）：用来看清
// “任务栏背景”到底叫什么名字、属于哪个 XAML 运行时、当前值是什么。
bool isInterestingElement(const VisualElement &element)
{
    const std::wstring type = bstrText(element.Type);
    const std::wstring name = element.Name ? std::wstring(element.Name) : std::wstring();
    return type.find(L"TaskbarBackground") != std::wstring::npos
           || type.find(L"TaskbarFrame") != std::wstring::npos || name == L"BackgroundControl"
           || name == L"BackgroundElement";
}

// 属性链里 264 项大多是 AutomationProperties/Typography 之类的附加属性，
// 这里只看真正跟外观有关的那几个。
bool isPropertyOfInterest(const wchar_t *name)
{
    if (!name) return false;
    const std::wstring text(name);
    if (text == L"Name") return true;
    static const wchar_t *keywords[] = {L"Background", L"Opacity", L"CornerRadius", L"Border",
                                        L"Fill",       L"ActualWidth", L"ActualHeight", L"Margin",
                                        L"Padding",    L"Visibility", L"ThemeTransition"};
    for (const wchar_t *keyword : keywords) {
        if (text.find(keyword) != std::wstring::npos) return true;
    }
    return false;
}

void dumpProperties(IVisualTreeService3 *service, InstanceHandle handle, const std::wstring &label)
{
    // 注意：两个出参必须都是有效指针，传 nullptr 会得到 E_INVALIDARG。
    unsigned int sourceCount = 0;
    PropertyChainSource *sources = nullptr;
    unsigned int count = 0;
    PropertyChainValue *values = nullptr;
    const HRESULT result =
        service->GetPropertyValuesChain(handle, &sourceCount, &sources, &count, &values);
    logLine("info", L"[props] " + label + L" -> " + hex(result) + L" count=" + std::to_wstring(count));
    if (FAILED(result)) return;

    for (unsigned int i = 0; sources && i < sourceCount && i < 6; ++i) {
        std::wstring line = L"[props] src target=";
        line += sources[i].TargetType ? sources[i].TargetType : L"?";
        logLine("info", line);
    }

    for (unsigned int i = 0; values && i < count; ++i) {
        if (!isPropertyOfInterest(values[i].PropertyName)) continue;
        std::wstring line = L"[props]   ";
        line += values[i].PropertyName ? values[i].PropertyName : L"?";
        if (values[i].Type && *values[i].Type) line += std::wstring(L" : ") + values[i].Type;
        if (values[i].Value && *values[i].Value) line += L" = " + std::wstring(values[i].Value);
        logLine("info", line);
    }

    // 只释放数组本身：BSTR 成员的归属没有明确文档，宁可漏一点也不误放。
    if (sources) CoTaskMemFree(sources);
    if (values) CoTaskMemFree(values);
}

// 菜单元素刚创建时模板还没展开（子树是空的），所以套不上时把句柄记下来，
// 等下一次树变化事件（模板展开会产生事件）再试。
InstanceHandle g_pendingMenu = 0;

// 托盘溢出面板（用户截图里那个“显示隐藏的图标”面板）。
bool styleOverflowFlyoutFromHandle(InstanceHandle handle)
{
    if (!g_diagnostics || !ownsTaskbarWindow()) return false;
    // 面板现在**只看自己的 overflowMode**，与任务栏模式无关。
    if (!liquidglass::overflowStyleEnabled()) return false;

    IInspectable *raw = nullptr;
    if (FAILED(g_diagnostics->GetIInspectableFromHandle(handle, &raw)) || !raw) return false;
    winrt::Windows::Foundation::IInspectable inspectable{raw, winrt::take_ownership_from_abi};
    try {
        auto element = inspectable.try_as<winrt::Windows::UI::Xaml::FrameworkElement>();
        if (!element) return false;
        // 只认这一个名字。之前写成“名字里带 Overflow 就套”，结果模板里几层容器全被套上，
        // 面板外面就多出了一圈胶囊轮廓（用户报的“外边又多了个胶囊”）—— 别改回模糊匹配。
        if (std::wstring_view(element.Name()) != L"OverflowFlyoutBackgroundBorder") return false;
        // 诊断：这个面板同名元素不止一个，先弄清各有几个、父级和尺寸（谁包着谁）。
        {
            std::wstring parentName = L"<none>";
            if (auto parent = winrt::Windows::UI::Xaml::Media::VisualTreeHelper::GetParent(element)) {
                parentName = winrt::get_class_name(parent).c_str();
                if (auto parentElement = parent.try_as<winrt::Windows::UI::Xaml::FrameworkElement>()) {
                    const std::wstring name = parentElement.Name().c_str();
                    if (!name.empty()) parentName = name + L"/" + parentName;
                }
            }
            wchar_t geometry[128] = {};
            swprintf(geometry, std::size(geometry), L" x=%.0f y=%.0f w=%.0f h=%.0f",
                     element.ActualOffset().x, element.ActualOffset().y,
                     element.ActualWidth(), element.ActualHeight());
            logLine("diag", (L"溢出候选: " + std::wstring(winrt::get_class_name(element).c_str())
                              + geometry + L" | parent=" + parentName).c_str());
        }
        // 样式参数全在 `liquidglass::applyOverflowPanelStyle` 里，这里只负责“找到它”。
        if (!liquidglass::applyOverflowPanelStyle(element)) return false;
        // 记下句柄：面板挂在 PopupRoot 下，以后还原/轮询只能靠句柄找回来。
        liquidglass::g_overflowOriginal.handle = handle;
        logLine("info", L"托盘溢出面板 -> 玻璃样式: " + std::wstring(element.Name().c_str()));
        return true;
    } catch (...) {
        logLine("warning", L"托盘溢出面板套样式失败");
    }
    return false;
}

// true = 已经套上了。
bool styleMenuFlyoutFromHandle(InstanceHandle handle)
{
    if (!g_diagnostics || !ownsTaskbarWindow()) return false;
    if (g_state.mode != CanvasTaskbarModeBlur && g_state.mode != CanvasTaskbarModeAcrylic) return false;

    IInspectable *raw = nullptr;
    if (FAILED(g_diagnostics->GetIInspectableFromHandle(handle, &raw)) || !raw) return false;
    winrt::Windows::Foundation::IInspectable inspectable{raw, winrt::take_ownership_from_abi};
    try {
        auto node = inspectable.try_as<winrt::Windows::UI::Xaml::DependencyObject>();
        if (!node) return false;
        if (!liquidglass::styleMenuFlyout(node)) return false;
        logLine("info", L"弹出菜单 -> 玻璃样式");
        return true;
    } catch (...) {
        logLine("warning", L"菜单套样式失败");
    }
    return false;
}

class TreeDumpCallback final : public IVisualTreeServiceCallback2 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override
    {
        if (!object) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IVisualTreeServiceCallback)
            || riid == __uuidof(IVisualTreeServiceCallback2)) {
            *object = static_cast<IVisualTreeServiceCallback2 *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_refs); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&m_refs);
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element,
                                                 VisualMutationType mutationType) override
    {
        // 菜单是临时元素、每次打开都是新建的，所以要在"树日志截断"判断之前处理。
        // 模板展开时子树才会出现，所以第一次失败就记下来等下一次事件重试。
        // 菜单 / 溢出面板。**不能只按 `element.Type` 判断**：
        // TAP 给的 Type 经常是空的（元素刚创建），那样整条分支会被跳过 ——
        // 溢出面板就永远不会被套样式（用户报的"一次都没成功"就是这个）。
        // Type 为空时也试一把，用名字在函数内部过滤；顺便按 Border/Grid/Panel 收窄，
        // 少做几次跨进程的 GetIInspectableFromHandle。
        if (mutationType != Remove) {
            const std::wstring_view type =
                element.Type ? std::wstring_view(element.Type) : std::wstring_view{};
            if (type == L"Windows.UI.Xaml.Controls.MenuFlyoutPresenter") {
                if (!styleMenuFlyoutFromHandle(element.Handle)) g_pendingMenu = element.Handle;
            } else if (type.empty() || type.find(L"Border") != std::wstring_view::npos
                       || type.find(L"Grid") != std::wstring_view::npos
                       || type.find(L"Panel") != std::wstring_view::npos) {
                styleOverflowFlyoutFromHandle(element.Handle);
            }
            if (g_pendingMenu) {
                if (styleMenuFlyoutFromHandle(g_pendingMenu)) g_pendingMenu = 0;
            }
        } else if (element.Handle == g_pendingMenu) {
            g_pendingMenu = 0;
        }

        // 背景层候选要在"树日志截断"之前处理：树一深就提前 return，否则候选根本记不上。
        // 元素此时通常还没布局（尺寸 0），所以只记句柄，量尺寸留到下次 apply。
        if (element.Type && mutationType != Remove) {
            if (profileForThisProcess().strategy == SurfaceStrategy::AnchorByName) {
                attachSurfaceFromHandle(element.Handle, std::wstring(element.Type));
            } else {
                rememberProbeHandle(element.Handle);
            }
        }

        if (InterlockedIncrement(&g_treeLines) > kMaxTreeLogLines) {
            if (g_treeLines == kMaxTreeLogLines + 1) logLine("info", L"[tree] ...已截断");
            return S_OK;
        }

        if (mutationType == Remove) {
            logLine("info", L"[tree] - " + bstrText(element.Type) + L" " + handleText(element.Handle));
            if (element.Type && std::wstring(element.Type).find(L"TaskbarBackground") != std::wstring::npos) {
                // 任务栏被重建：旧引用失效，清掉等新元素到达。
                g_taskbarBackgroundElement = nullptr;
                g_dispatcher = nullptr;
                g_bestSurfaceArea = 0.0;
                g_paintTargetCount = 0;
                logLine("info", L"任务栏背景元素已移除，等待重建");
            }
            return S_OK;
        }

        bool parentKnown = false;
        const unsigned parentDepth = depthOf(relation.Parent, &parentKnown);
        const unsigned depth = parentKnown ? parentDepth + 1 : 0;
        rememberDepth(element.Handle, depth);

        std::wstring line(depth * 2, L' ');
        line += bstrText(element.Type);
        if (element.Name && *element.Name) line += std::wstring(L" #") + element.Name;
        line += L" [ch=" + std::to_wstring(element.NumChildren) + L" idx="
                + std::to_wstring(relation.ChildIndex) + L"] " + handleText(element.Handle);
        logLine("info", line);

        if (g_treeService && g_propertyDumps < 6 && isInterestingElement(element)) {
            ++g_propertyDumps;
            std::wstring label = bstrText(element.Type);
            if (element.Name && *element.Name) label += std::wstring(L" #") + element.Name;
            dumpProperties(g_treeService, element.Handle, label);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState,
                                                    LPCWSTR) override
    {
        return S_OK;
    }

private:
    LONG m_refs = 1;
};

// ---------------------------------------------------------------- TAP 侧

// 站点回调：XAML 诊断运行时把 site 交给我们。这里只枚举 site 提供了哪些
// 接口，方便下一步挑选正确的入口（IVisualTreeService3 是改元素属性的入口）。
class TapSite final : public IObjectWithSite {
public:
    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override
    {
        if (!object) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) {
            *object = static_cast<IObjectWithSite *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_refs); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&m_refs);
        if (remaining == 0) delete this;
        return remaining;
    }

    // IObjectWithSite
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown *site) override
    {
        if (m_site) {
            m_site->Release();
            m_site = nullptr;
        }
        if (!site) {
            logLine("info", L"SetSite(nullptr)：诊断连接已断开");
            return S_OK;
        }
        site->AddRef();
        m_site = site;
        g_siteSet = true;
        logLine("info", L"SetSite 已调用，开始探测 site 接口");

        probeInterface(site, __uuidof(IXamlDiagnostics), L"IXamlDiagnostics");
        probeInterface(site, __uuidof(IVisualTreeService3), L"IVisualTreeService3");
        probeInterface(site, __uuidof(IVisualTreeService2), L"IVisualTreeService2");
        probeInterface(site, __uuidof(IVisualTreeService), L"IVisualTreeService");

        if (auto *diagnostics = query<IXamlDiagnostics>(site, __uuidof(IXamlDiagnostics))) {
            BSTR data = nullptr;
            const HRESULT dataResult = diagnostics->GetInitializationData(&data);
            logLine("info", L"GetInitializationData -> " + hex(dataResult)
                                + (data ? L" '" + std::wstring(data) + L"'" : L""));
            if (data) SysFreeString(data);

            IInspectable *layer = nullptr;
            const HRESULT layerResult = diagnostics->GetUiLayer(&layer);
            logLine("info", L"GetUiLayer -> " + hex(layerResult));
            if (layer) layer->Release();
            if (!g_diagnostics) g_diagnostics = diagnostics;
            else diagnostics->Release();
        }

        // 拿到 IVisualTreeService3 并挂上回调：从现在开始树里每个元素都会被记下来。
        if (auto *service = query<IVisualTreeService3>(site, __uuidof(IVisualTreeService3))) {
            if (!g_treeService) {
                g_treeService = service;  // 故意不 Release：诊断服务未必持回调引用，留着更安全
                auto *callback = new (std::nothrow) TreeDumpCallback();
                const HRESULT adviseResult =
                    callback ? service->AdviseVisualTreeChange(callback) : E_OUTOFMEMORY;
                if (SUCCEEDED(adviseResult)) g_treeCallback = callback;
                logLine("info", L"AdviseVisualTreeChange -> " + hex(adviseResult));
                // 回调对象同样故意不 Release：服务若没接管引用，Release 会留下悬空指针。
            } else {
                service->Release();
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void **site) override
    {
        if (!site) return E_POINTER;
        if (!m_site) {
            *site = nullptr;
            return E_FAIL;
        }
        return m_site->QueryInterface(riid, site);
    }

private:
    template <typename T>
    static T *query(IUnknown *site, REFIID riid)
    {
        void *object = nullptr;
        if (FAILED(site->QueryInterface(riid, &object)) || !object) return nullptr;
        return static_cast<T *>(object);
    }

    static void probeInterface(IUnknown *site, REFIID riid, const wchar_t *name)
    {
        void *object = nullptr;
        const HRESULT result = site->QueryInterface(riid, &object);
        logLine("info", std::wstring(L"site->QueryInterface(") + name + L") -> " + hex(result));
        if (object) static_cast<IUnknown *>(object)->Release();
    }

    LONG m_refs = 1;
    IUnknown *m_site = nullptr;
};

class TapClassFactory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override
    {
        if (!object) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *object = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_refs); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&m_refs);
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID riid, void **object) override
    {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        logLine("info", L"TAP CreateInstance 被调用（XAML 诊断已接入）");
        g_tapCreated = true;
        auto *tap = new (std::nothrow) TapSite();
        if (!tap) return E_OUTOFMEMORY;
        const HRESULT result = tap->QueryInterface(riid, object);
        tap->Release();
        return result;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override
    {
        if (lock) ++g_serverLocks;
        else --g_serverLocks;
        return S_OK;
    }

private:
    LONG m_refs = 1;
    static LONG g_serverLocks;
};

LONG TapClassFactory::g_serverLocks = 0;

// ------------------------------------------------- XAML 诊断入口探测

using InitializeXamlDiagnosticsExFn = HRESULT(WINAPI *)(LPCWSTR endPointName, DWORD pid,
                                                        LPCWSTR xamlDiagnosticsDll,
                                                        LPCWSTR tapDllName, CLSID tapClsid,
                                                        LPCWSTR initializationData);

// 逐个候选模块找导出；找不到就说明当前进程里没有提供诊断入口的模块。
InitializeXamlDiagnosticsExFn resolveInitializeXamlDiagnostics()
{
    const wchar_t *candidates[] = {
        L"Windows.UI.Xaml.dll",
        L"Microsoft.UI.Xaml.dll",
        L"XamlDiagnostics.dll",
        L"Windows.UI.Xaml.Controls.dll",
        L"Taskbar.View.dll",
    };
    for (const wchar_t *name : candidates) {
        HMODULE module = GetModuleHandleW(name);
        if (!module) {
            logLine("info", std::wstring(L"模块未加载: ") + name);
            continue;
        }
        const auto fn = reinterpret_cast<InitializeXamlDiagnosticsExFn>(
            GetProcAddress(module, "InitializeXamlDiagnosticsEx"));
        logLine("info", std::wstring(name) + (fn ? L" 导出 InitializeXamlDiagnosticsEx"
                                                 : L" 无该导出"));
        if (fn) return fn;
    }
    return nullptr;
}

bool xamlRuntimeLoaded()
{
    return GetModuleHandleW(L"Windows.UI.Xaml.dll") != nullptr
           || GetModuleHandleW(L"Microsoft.UI.Xaml.dll") != nullptr;
}

bool tryConnectXamlDiagnostics(int attempt)
{
    const std::wstring path = modulePath();
    logLine("info", L"尝试 XAML 诊断接入（第 " + std::to_wstring(attempt) + L" 次），TAP dll=" + path);

    const auto initialize = resolveInitializeXamlDiagnostics();
    if (!initialize) {
        logLine("warning", L"当前进程没有任何模块导出 InitializeXamlDiagnosticsEx");
        return false;
    }

    // wszDllXamlDiagnostics 传 nullptr：让 XAML 运行时用它自带的诊断提供方
    // （Visual Studio 场景下这一项由 VS 传入 XamlDiagnostics.dll）。
    // 端点名必须固定：XAML 运行时是按这个名字找目标 island 的，换名字永远找不到。
    const HRESULT result = initialize(kEndPointName, GetCurrentProcessId(), nullptr,
                                      path.c_str(), kTapClsid, nullptr);
    logLine("info", L"InitializeXamlDiagnosticsEx -> " + hex(result));
    if (FAILED(result)) return false;

    // 返回 S_OK 不代表真的挂上了：等 SetSite 被调用，否则就是个死连接。
    for (int wait = 0; wait < 8; ++wait) {
        if (g_siteSet) return true;
        if (WaitForSingleObject(g_stopEvent, 250) == WAIT_OBJECT_0) break;
    }
    if (!g_siteSet) logLine("warning", L"连接返回成功但 SetSite 未被调用，视为失败并重试");
    return g_siteSet;
}

// ------------------------------------------------------------ 管道服务

// 低频兜底轮询：在 UI 线程上把面板样式重设一遍（幂等）。
//
// 间隔取 1.5s：面板的样式就靠它兑底（树事件 4 次只来 1 次，不可靠），
// 长了会出现“点了按钮半天不变”（用户报的“大部分时候基本无效”）。
// 这里只做一次轻量的 findByName，不再有同步等待，所以短间隔不会卡任务栏。
DWORD WINAPI overflowWatchThread(LPVOID)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    while (WaitForSingleObject(g_stopEvent, 1500) != WAIT_OBJECT_0) {
        if (!liquidglass::overflowStyleEnabled()) continue;
        try {
            if (!g_dispatcher) continue;
            g_dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low,
                                  []() { liquidglass::pollOverflowPanel(); });
        } catch (...) {
        }
    }
    CoUninitialize();
    return 0;
}

int applyState(const CanvasThemeState &state)
{
    const uint32_t previousOverflow = g_state.overflowMode;
    g_state = state;
    wchar_t buffer[256] = {};
    swprintf(buffer, std::size(buffer),
             L"applied state enabled=%u mode=%u tint=0x%06X opacity=%u covered=%u overflow=%u",
             state.enabled, state.mode, state.tintColorAbgr & 0x00FFFFFFu, state.tintOpacity,
             state.wallpaperCovered, state.overflowMode);
    logLine("info", buffer);
    requestApply();

    // 面板选项变了：**立刻**重放树 + 重套样式。
    // 面板在另一个 island 里，只有树事件能拿到句柄，而那个事件不常来 ——
    // 所以不能等 1.5s 轮询 + 10s 限频，否则用户点了按钮要好几秒才看到变化（“切换不灵敏”）。
    if (state.overflowMode != previousOverflow) {
        liquidglass::allowImmediateTreeReplay();
        if (g_dispatcher) {
            try {
                g_dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low,
                                      []() {
                                          ::replayVisualTree();
                                          if (liquidglass::overflowStyleEnabled()) {
                                              liquidglass::refreshOverflowPanelStyle();
                                          } else {
                                              liquidglass::restoreOverflowPanelStyle();
                                          }
                                      });
            } catch (...) {
            }
        }
    }

    // 面板样式的兜底轮询，起一次就够（插件在单进程内只服务一个实例）。
    if (!g_overflowThread) {
        g_overflowThread = CreateThread(nullptr, 0, overflowWatchThread, nullptr, 0, nullptr);
    }
    return 1;
}

void serveClient(HANDLE pipe)
{
    for (;;) {
        std::string line;
        std::wstring error;
        if (!shellpipe::readLine(pipe, 5000, &line, &error)) {
            logLine("warning", L"管道读取结束: " + error);
            return;
        }
        const size_t space = line.find(' ');
        const std::string command = space == std::string::npos ? line : line.substr(0, space);
        const std::string payload = space == std::string::npos ? "" : line.substr(space + 1);

        if (command == "PING") {
            shellpipe::writeLine(pipe, "PONG " + std::to_string(GetCurrentProcessId()), &error);
        } else if (command == "STATE") {
            CanvasThemeState state{};
            state.size = sizeof(state);
            state.version = CANVAS_PLUGIN_ABI_VERSION;
            state.enabled = 1;
            size_t cursor = 0;
            while (cursor < payload.size()) {
                const size_t end = payload.find(';', cursor);
                const std::string token =
                    payload.substr(cursor, end == std::string::npos ? std::string::npos : end - cursor);
                const size_t equals = token.find('=');
                if (equals != std::string::npos) {
                    const std::string key = token.substr(0, equals);
                    const std::wstring value(token.begin() + equals + 1, token.end());
                    const unsigned long number = wcstoul(value.c_str(), nullptr, 10);
                    if (key == "enabled") state.enabled = number;
                    else if (key == "mode") state.mode = number;
                    else if (key == "opacity") state.tintOpacity = number;
                    else if (key == "tint") state.tintColorAbgr = number;
                    else if (key == "covered") state.wallpaperCovered = number;
                    else if (key == "overflow") state.overflowMode = number;
                }
                if (end == std::string::npos) break;
                cursor = end + 1;
            }
            shellpipe::writeLine(pipe, applyState(state) ? "OK" : "FAILED", &error);
        } else if (command == "RESTORE") {
            g_state.enabled = 0;
            g_state.mode = 0;
            logLine("info", L"restore requested");
            // 少了这一句就只是"改状态"：界面不会真的变回去（app 退出后任务栏还原不了的根源）。
            requestApply();
            shellpipe::writeLine(pipe, "OK", &error);
        } else if (command == "BYE") {
            if (g_siteSet) {
                // TAP 已被 XAML 诊断接管：此时 FreeLibrary 会让对方持有的 vtable 悬空。
                logLine("warning", L"拒绝卸载：TAP 仍被 XAML 诊断占用，需要重启 explorer");
                shellpipe::writeLine(pipe, "BUSY-SITED", &error);
                continue;
            }
            logLine("info", L"unload requested by host");
            g_unloadRequested = true;
            SetEvent(g_stopEvent);
            return;
        } else {
            shellpipe::writeLine(pipe, "UNKNOWN " + command, &error);
        }
    }
}

// XAML 接入单独一条线程：
//   - 在 XAML 运行时加载之前绝不调用 InitializeXamlDiagnosticsEx（实测过早
//     调用会让该进程后续一直返回 ERROR_NOT_FOUND）；
//   - XAML 加载后再等一小段稳定时间才第一次调用；
//   - 失败后 3 秒重试一次，长时间等下一个窗口。
DWORD WINAPI xamlThread(LPVOID)
{
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logLine("info", L"XAML 线程启动，CoInitializeEx -> " + hex(comResult));

    bool waitedForXaml = false;
    for (int attempt = 1; attempt <= 300 && !g_siteSet; ++attempt) {
        if (WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0) break;

        if (!xamlRuntimeLoaded()) {
            if (WaitForSingleObject(g_stopEvent, 500) == WAIT_OBJECT_0) break;
            continue;
        }
        if (!waitedForXaml) {
            waitedForXaml = true;
            logLine("info", L"XAML 运行时已加载，稳定后再接入");
            if (WaitForSingleObject(g_stopEvent, 2500) == WAIT_OBJECT_0) break;
        }

        if (tryConnectXamlDiagnostics(attempt)) break;
        if (WaitForSingleObject(g_stopEvent, 3000) == WAIT_OBJECT_0) break;
    }
    logLine("info", L"XAML 线程退出");
    CoUninitialize();
    return 0;
}

DWORD WINAPI pipeThread(LPVOID)
{
    std::wstring error;
    const HANDLE server = shellpipe::createServer(GetCurrentProcessId(), &error);
    if (server == INVALID_HANDLE_VALUE) {
        // 同进程已有实例在服务：安静退掉自己就行。
        // 绝不能 SetEvent(g_stopEvent)——那是进程级共享事件，一 Set 连正在服务的那个实例
        // 也会一起退出，表现就是"用一会儿就没反应、切模式怎么点都不生效"（踩过）。
        logLine("warning", L"建立管道失败（同进程已有实例？），本实例退出: " + error);
        return 0;
    }
    logLine("info", L"管道服务端就绪");
    while (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {
        if (!shellpipe::connectClient(server, &error)) {
            if (WaitForSingleObject(g_stopEvent, 200) == WAIT_OBJECT_0) break;
            continue;
        }
        serveClient(server);
        shellpipe::disconnectServer(server);
    }
    shellpipe::close(server);
    logLine("info", L"插件线程退出");

    // XAML 线程可能还在重试连接：等它退完再卸自己，否则会把自己的代码抽掉。
    if (g_unloadRequested && g_module) {
        if (g_overflowThread) WaitForSingleObject(g_overflowThread, 3000);
        if (g_thread && WaitForSingleObject(g_thread, 3000) == WAIT_OBJECT_0) {
            FreeLibraryAndExitThread(g_module, 0);
        }
        logLine("warning", L"XAML 线程仍在运行，跳过本次卸载");
    }
    return 0;
}

}  // namespace

// ------------------------------------------------------------- 导出

// 导出声明统一放在 CanvasXamlPlugin.def 里：objbase.h 把 DllGetClassObject /
// DllCanUnloadNow 声明为 dllimport，这里再写 __declspec(dllexport) 会 C2375。

extern "C" uint32_t CanvasPluginAbiVersion(void)
{
    return CANVAS_PLUGIN_ABI_VERSION;
}

extern "C" int CanvasPluginInit(const CanvasPluginApi *)
{
    logLine("info", L"CanvasPluginInit");
    return 1;
}

extern "C" int CanvasPluginApplyTheme(const CanvasThemeState *state)
{
    // size 检查放宽：往后加字段（如 overflowMode）不能让旧宿主直接失败。
    if (!state || state->size < 32) return 0;
    return applyState(*state);
}

extern "C" void CanvasPluginShutdown(void)
{
    logLine("info", L"CanvasPluginShutdown");
    if (g_stopEvent) SetEvent(g_stopEvent);
}

// TAP 契约：XAML 诊断运行时按 CLSID 调这两个导出。
extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!object) return E_POINTER;
    *object = nullptr;
    if (clsid != kTapClsid) return CLASS_E_CLASSNOTAVAILABLE;
    logLine("info", L"DllGetClassObject 被调用：XAML 诊断正在寻找我们的 TAP");
    auto *factory = new (std::nothrow) TapClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT result = factory->QueryInterface(riid, object);
    factory->Release();
    return result;
}

extern "C" HRESULT __stdcall DllCanUnloadNow(void)
{
    return g_unloadRequested && !g_siteSet ? S_OK : S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
        logLine("info", L"CanvasXamlPlugin 已载入");
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stopEvent) {
            g_thread = CreateThread(nullptr, 0, xamlThread, nullptr, 0, nullptr);
            g_pipeThread = CreateThread(nullptr, 0, pipeThread, nullptr, 0, nullptr);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        logLine("info", L"CanvasXamlPlugin 已卸载");
    }
    return TRUE;
}
