cmake_minimum_required(VERSION 3.21)

# Canvas shell-runtime（任务栏/托盘/开始菜单美化）：自原 C++ 仓
# （luokett/canvas main 分支 shell-runtime/）原样接回，永久保留 C++，
# 无 Rust 生态对应物。组件与触发方式见同目录 README.md / AUDIT.md。
#
# 构建（Windows + MSVC，CI 同款）：
#   cmake -S shell-runtime -B build-shell -A x64 -DCANVAS_BUILD_XAML_PLUGIN=OFF
#   cmake --build build-shell --config Release
#   cmake -S shell-runtime/xaml-plugin -B build-xaml -A x64
#   cmake --build build-xaml --config Release
# CI 把 xaml-plugin 拆成独立的可选步骤：它依赖 Windows SDK 的
# C++/WinRT 投影 + xamlOM.h，编不过时不阻断主发布（zip 里会带
# SHELL-RUNTIME-STATUS.txt 如实标注缺失）。本地开发可直接
# -DCANVAS_BUILD_XAML_PLUGIN=ON 一次编完四个目标。
project(CanvasShellRuntime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (NOT WIN32)
    message(WARNING "shell-runtime 只能在 Windows 上构建，本次 configure 不生成任何目标。")
    return()
endif()

# /MT 静态运行库：探针/XAML 插件要注入 explorer.exe，目标进程里
# 没有 MinGW/MSVC 运行库 DLL 可依赖；宿主也一并静态，zip 里不带
# VC redist 依赖。（原仓 MinGW 构建靠 -static 达成同一效果。）
if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

option(CANVAS_BUILD_XAML_PLUGIN "同时构建 CanvasXamlPlugin.dll（需 Windows SDK C++/WinRT 投影）" ON)

# 宿主：命令行注入器 + 管道客户端。原仓目标名 canvas_shell_host，
# 安装包名 CanvasShellHost.exe（Qt 客户端按此名查找），故输出名定为
# CanvasShellHost；CI 打包时另复制一份 canvas-shell-host.exe 别名。
add_executable(canvas_shell_host
    host/CanvasShellHost.cpp
    common/ShellPipe.cpp
    common/ShellPipe.h
)
set_target_properties(canvas_shell_host PROPERTIES OUTPUT_NAME "CanvasShellHost")
target_link_libraries(canvas_shell_host PRIVATE user32 advapi32)

# 探针插件：最小注入验证 DLL，也是宿主 --dll 的默认值。
add_library(canvas_explorer_probe SHARED
    plugins/explorer-probe/CanvasExplorerProbe.cpp
    common/ShellPipe.cpp
    common/ShellPipe.h
)
set_target_properties(canvas_explorer_probe PROPERTIES
    PREFIX ""
    OUTPUT_NAME "CanvasExplorerProbe"
)
target_include_directories(canvas_explorer_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(canvas_explorer_probe PRIVATE advapi32)

# 注入测试目标进程（诊断用，不进发布 zip，CI 只做编译验证）。
add_executable(canvas_injection_sleeper
    sleeper/CanvasSleeper.cpp
)

foreach (target canvas_shell_host canvas_explorer_probe canvas_injection_sleeper)
    target_compile_definitions(${target} PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )
    if (MSVC)
        # /utf-8：源码含中文注释/日志字符串，不加 MSVC 按本地代码页误读。
        target_compile_options(${target} PRIVATE /utf-8 /EHsc /W3 /permissive-)
    endif()
endforeach()

if (CANVAS_BUILD_XAML_PLUGIN)
    add_subdirectory(xaml-plugin)
endif()
