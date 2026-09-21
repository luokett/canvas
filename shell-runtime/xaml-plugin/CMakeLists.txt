cmake_minimum_required(VERSION 3.21)

# Canvas XAML 插件（阶段 1 的 XAML 深度样式载体）。
# 必须用 MSVC 构建：C++/WinRT 与 XAML 诊断接口只在 MSVC/Windows SDK 下可用。
# 主程序仍然是 MinGW 构建，两者只通过 C ABI + 命名管道交互。
project(CanvasXamlPlugin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(CanvasXamlPlugin SHARED
    CanvasXamlPlugin.cpp
    ../common/ShellPipe.cpp
    ../common/ShellPipe.h
)

target_include_directories(CanvasXamlPlugin PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../common"
)

target_compile_definitions(CanvasXamlPlugin PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

# /MT：注入 explorer.exe 的 DLL 不能依赖 MSVC 运行库的安装。
target_compile_options(CanvasXamlPlugin PRIVATE /MT /W4 /EHsc /utf-8 /permissive-)

# 显式导出：objbase.h 把 DllGetClassObject / DllCanUnloadNow 声明为 dllimport，
# 源码里写 __declspec(dllexport) 会报 C2375；.def 在本机 VS 生成器下没被采纳，
# 所以直接用 /EXPORT。
target_link_options(CanvasXamlPlugin PRIVATE
    /EXPORT:CanvasPluginAbiVersion
    /EXPORT:CanvasPluginInit
    /EXPORT:CanvasPluginApplyTheme
    /EXPORT:CanvasPluginShutdown
    /EXPORT:DllGetClassObject
    /EXPORT:DllCanUnloadNow
)

target_link_libraries(CanvasXamlPlugin PRIVATE
    user32
    advapi32
    ole32
    oleaut32
    # C++/WinRT 的激活工厂调用（RoGetActivationFactory 等）。
    windowsapp
)

set_target_properties(CanvasXamlPlugin PROPERTIES
    OUTPUT_NAME "CanvasXamlPlugin"
    PREFIX ""
)
