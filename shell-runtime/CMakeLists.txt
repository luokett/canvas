cmake_minimum_required(VERSION 3.21)

# Canvas shell-runtime（任务栏/托盘/开始菜单美化）：自原 C++ 仓
# （luokett/canvas main 分支 shell-runtime/）原样接回，永久保留 C++，
# 无 Rust 生态对应物。组件与触发方式见同目录 README.md / AUDIT.md。
#
# 构建（宿主/探针/sleeper = MinGW，xaml-plugin = MSVC，CI 同款）：
#   # MSYS2 MINGW64 shell 内（mingw64 的 cmake+ninja+gcc），
#   # Ninja 单配置，产物直接在 build-shell/ 下（无 Release 子目录）：
#   cmake -S shell-runtime -B build-shell -G Ninja -DCMAKE_BUILD_TYPE=Release -DCANVAS_BUILD_XAML_PLUGIN=OFF
#   cmake --build build-shell
#   # xaml-plugin 单独用 MSVC 编：
#   cmake -S shell-runtime/xaml-plugin -B build-xaml -A x64
#   cmake --build build-xaml --config Release
# 原仓宿主/探针/sleeper 就是 MinGW 构建（wmain 入口、宽 printf 的
# %ls 等习语）；曾改 MSVC 在 CI 编译失败（run 49970055144，日志
# 不可得），故 CI 改回 msys2 mingw64 工具链。
# CI 把 xaml-plugin 拆成独立的可选步骤：它依赖 Windows SDK 的
# C++/WinRT 投影 + xamlOM.h，编不过时不阻断主发布（zip 里会带
# SHELL-RUNTIME-STATUS.txt 如实标注缺失）。本地 MSVC 开发仍可
# -DCANVAS_BUILD_XAML_PLUGIN=ON 一次编完四个目标；MinGW 下该选项
# 会直接报错（xaml 必须 MSVC），须 OFF 并按上面单独编 xaml。
project(CanvasShellRuntime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (NOT WIN32)
    message(WARNING "shell-runtime 只能在 Windows 上构建，本次 configure 不生成任何目标。")
    return()
endif()

# 静态运行库：探针/XAML 插件要注入 explorer.exe，目标进程里
# 没有 MinGW/MSVC 运行库 DLL 可依赖；宿主也一并静态，zip 里不带
# 运行库依赖。MSVC 靠 /MT（此处），MinGW 靠 -static（下方
# foreach 的 MINGW 分支，原仓同款）。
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
    elseif (MINGW)
        # -static：libgcc/libstdc++/winpthread 全静态进产物，探针注入
        # explorer.exe、宿主在没装 MSYS2 的机器上运行都不依赖 MinGW
        # 运行库 DLL（CI 用 objdump 查 DLL Name 实证无泄漏）。
        target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endforeach()

if (MINGW)
    # 宿主/sleeper 入口是 wmain：MinGW 默认 CRT 启动代码找
    # main/WinMain，必须 -municode 才链 wmain 版启动代码。
    target_link_options(canvas_shell_host PRIVATE -municode)
    target_link_options(canvas_injection_sleeper PRIVATE -municode)
endif()

if (CANVAS_BUILD_XAML_PLUGIN)
    if (NOT MSVC)
        # xaml-plugin 的 CMake 写死了 /MT、/EXPORT: 等 MSVC 选项，
        # MinGW 下硬编只会报一串看不懂的错；明确报错并指路，
        # 不许悄悄跳过（缺组件必须显形，见 release.yml 的 status 文件）。
        message(FATAL_ERROR
            "CanvasXamlPlugin 必须用 MSVC 构建（C++/WinRT + xamlOM.h）。"
            "MinGW 构建请加 -DCANVAS_BUILD_XAML_PLUGIN=OFF，"
            "再单独 cmake -S shell-runtime/xaml-plugin -B build-xaml -A x64 用 MSVC 编。")
    endif()
    add_subdirectory(xaml-plugin)
endif()
