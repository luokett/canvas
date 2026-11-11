cmake_minimum_required(VERSION 3.21)

project(DesktopCanvas VERSION 1.2.3 LANGUAGES CXX)

# 更新检查指向的发布仓库（owner/name）。源码仓库 luokett/canvas 只用于开发，
# 发布版的 Release 安装包放在 luokett/canvas_release；打包其它渠道时用
# -DDESKTOP_CANVAS_RELEASE_REPO=owner/name 覆盖即可，不用改代码。
set(DESKTOP_CANVAS_RELEASE_REPO "luokett/canvas_release" CACHE STRING
    "GitHub owner/name of the repository whose Releases the update checker queries")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets Multimedia MultimediaWidgets Concurrent Network)

qt_standard_project_setup()
set(CMAKE_AUTORCC ON)

if (WIN32)
    # Keep the first material test isolated from the production window. These
    # options make QWindowKit a static, local dependency for the probe only.
    # qmsetup uses QT_VERSION_MAJOR to select the normal Qt package lookup.
    set(QT_VERSION_MAJOR 6)
    set(QWINDOWKIT_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(QWINDOWKIT_BUILD_WIDGETS ON CACHE BOOL "" FORCE)
    set(QWINDOWKIT_BUILD_QUICK OFF CACHE BOOL "" FORCE)
    set(QWINDOWKIT_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QWINDOWKIT_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/qwindowkit-1.5.0 qwindowkit-build EXCLUDE_FROM_ALL)
    add_subdirectory(
        third_party/qwindowkit-1.5.0/examples/shared/widgetframe
        qwindowkit-widgetframe-build
        EXCLUDE_FROM_ALL
    )

    qt_add_executable(qwindowkit_acrylic_probe WIN32
        experiments/qwindowkit_acrylic_probe.cpp
        third_party/qwindowkit-1.5.0/examples/mainwindow/mainwindow.qrc
        third_party/qwindowkit-1.5.0/examples/shared/resources/shared.qrc
    )
    target_link_libraries(qwindowkit_acrylic_probe PRIVATE
        Qt6::Widgets
        Qt6::OpenGL
        Qt6::OpenGLWidgets
        QWindowKit::Widgets
        WidgetFrame
    )
    get_filename_component(QT_ROOT_DIR "${Qt6Core_DIR}/../../.." ABSOLUTE)
    if (EXISTS "${QT_ROOT_DIR}/bin/Qt6OpenGL.dll")
        add_custom_command(TARGET qwindowkit_acrylic_probe POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${QT_ROOT_DIR}/bin/Qt6OpenGL.dll"
                "$<TARGET_FILE_DIR:qwindowkit_acrylic_probe>/Qt6OpenGL.dll"
        )
    endif()

    qt_add_executable(qt_raw_transparency_probe WIN32
        experiments/qt_raw_transparency_probe.cpp
    )
    target_link_libraries(qt_raw_transparency_probe PRIVATE Qt6::Widgets)
endif()

qt_add_executable(desktop_canvas WIN32
    src/main.cpp
    src/AppIcon.cpp
    src/AppIcon.h
    src/desktop-canvas.rc
    src/resources.qrc
    src/DesktopHost.cpp
    src/DesktopHost.h
    src/MainWindow.cpp
    src/MainWindow.h
    src/RoseUi.cpp
    src/RoseUi.h
    src/ScenePackageReader.cpp
    src/ScenePackageReader.h
    src/WallpaperImporter.cpp
    src/WallpaperImporter.h
    src/WallpaperLibrary.cpp
    src/WallpaperLibrary.h
    src/WallpaperPlayer.cpp
    src/WallpaperPlayer.h
    src/WallpaperTypes.h
    src/WorkshopDownloadService.cpp
    src/WorkshopDownloadService.h
    src/WorkshopMarketDialog.cpp
    src/WorkshopMarketDialog.h
    src/WebWallpaperView.cpp
    src/WebWallpaperView.h
    src/update/UpdateChecker.cpp
    src/update/UpdateChecker.h
    src/update/UpdateDialog.cpp
    src/update/UpdateDialog.h
    src/update/AppUpdater.cpp
    src/update/AppUpdater.h
    src/update/CloudWallpaperSource.cpp
    src/update/CloudWallpaperSource.h
    src/shell/CanvasShellHostClient.cpp
    src/shell/CanvasShellHostClient.h
    src/shell/ShellThemeState.h
)

add_executable(mf_video_player
    src/MfVideoPlayer.cpp
)

add_executable(mf_proxy_generator
    src/MfProxyGenerator.cpp
)

if (WIN32)
    add_executable(taskbar_transparency
        experiments/taskbar_transparency.cpp
    )
    target_link_options(taskbar_transparency PRIVATE -municode)
endif()

add_dependencies(desktop_canvas mf_proxy_generator)

target_link_libraries(mf_proxy_generator PRIVATE
    mfplat
    mfreadwrite
    mfuuid
    ole32
    propsys
)

target_link_libraries(mf_video_player PRIVATE
    mfplay
    mfplat
    mfuuid
    ole32
    propsys
    user32
)

# mfplay.h 的 IMFPMediaPlayerCallback / MFP_EVENT_HEADER 声明受
# WINVER >= _WIN32_WINNT_WIN7(0x0601) 保护，这里显式声明为 Win7 级别，
# 保证接口在 MinGW-w64 头文件中可见（旧版 GCC8.1 头文件缺失 UUID 声明亦是根因）。
if (WIN32)
    target_compile_definitions(mf_video_player PRIVATE
        WINVER=0x0601
        _WIN32_WINNT=0x0601
    )
endif()

add_dependencies(desktop_canvas mf_video_player)

target_link_libraries(desktop_canvas PRIVATE
    Qt6::Widgets
    Qt6::Multimedia
    Qt6::MultimediaWidgets
    Qt6::Concurrent
    Qt6::Network
)

target_include_directories(desktop_canvas PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# 版本号只写一处：project(DesktopCanvas VERSION ...)。
# 代码里的宏只是给不经过 CMake 的编辑器索引用的兜底，两边以前会飘。
# 更新源指向发布仓库，由 DESKTOP_CANVAS_RELEASE_REPO 决定。
target_compile_definitions(desktop_canvas PRIVATE
    DESKTOP_CANVAS_VERSION="${PROJECT_VERSION}"
    DESKTOP_CANVAS_UPDATE_API="https://api.github.com/repos/${DESKTOP_CANVAS_RELEASE_REPO}/releases/latest"
    DESKTOP_CANVAS_UPDATE_PAGE="https://github.com/${DESKTOP_CANVAS_RELEASE_REPO}/releases/latest"
)

if (WIN32)
    target_compile_definitions(desktop_canvas PRIVATE
        WINVER=0x0600
        _WIN32_WINNT=0x0600
    )
endif()

if (WIN32)
    get_filename_component(MINGW_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(QT_ROOT_DIR "${Qt6Core_DIR}/../../.." ABSOLUTE)
    target_link_libraries(desktop_canvas PRIVATE
        user32
        dwmapi
        shell32
        mfplat
        mfreadwrite
        mfuuid
        ole32
    )
    # 引入 WebView2 的头文件搜索路径
    target_include_directories(desktop_canvas PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2-sdk/build/native/include"
    )
    add_custom_command(TARGET desktop_canvas POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:mf_video_player>"
            "$<TARGET_FILE_DIR:desktop_canvas>/mf_video_player.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:mf_proxy_generator>"
            "$<TARGET_FILE_DIR:desktop_canvas>/mf_proxy_generator.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libgcc_s_seh-1.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/libgcc_s_seh-1.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libstdc++-6.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/libstdc++-6.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libwinpthread-1.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/libwinpthread-1.dll"
    )
    add_custom_command(TARGET desktop_canvas POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2-sdk/runtimes/win-x64/native/WebView2Loader.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/WebView2Loader.dll"
    )

    # Keep the executable directory self-contained and ensure all Qt files come
    # from the same Qt installation used by the current CMake configure step.
    set(QT_RUNTIME_DLLS
        Qt6Core.dll
        Qt6Gui.dll
        Qt6Widgets.dll
        Qt6Network.dll
        Qt6Concurrent.dll
        Qt6Multimedia.dll
        Qt6MultimediaWidgets.dll
        Qt6OpenGL.dll
        Qt6Svg.dll
    )
    foreach(QT_RUNTIME_DLL IN LISTS QT_RUNTIME_DLLS)
        if (EXISTS "${QT_ROOT_DIR}/bin/${QT_RUNTIME_DLL}")
            add_custom_command(TARGET desktop_canvas POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${QT_ROOT_DIR}/bin/${QT_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:desktop_canvas>/${QT_RUNTIME_DLL}"
            )
        endif()
    endforeach()

    set(QT_PLUGIN_DIRS
        platforms
        imageformats
        multimedia
        networkinformation
        styles
        tls
        iconengines
        generic
    )
    foreach(QT_PLUGIN_DIR IN LISTS QT_PLUGIN_DIRS)
        if (IS_DIRECTORY "${QT_ROOT_DIR}/plugins/${QT_PLUGIN_DIR}")
            add_custom_command(TARGET desktop_canvas POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${QT_ROOT_DIR}/plugins/${QT_PLUGIN_DIR}"
                    "$<TARGET_FILE_DIR:desktop_canvas>/${QT_PLUGIN_DIR}"
            )
        endif()
    endforeach()

    add_custom_command(TARGET desktop_canvas POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:desktop_canvas>/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/fonts/DesktopCanvasBrand.ttf"
            "$<TARGET_FILE_DIR:desktop_canvas>/fonts/DesktopCanvasBrand.ttf"
    )
    add_custom_command(TARGET desktop_canvas POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:desktop_canvas>/mpv"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/mpv.exe"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/mpv.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/mpv.com"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/mpv.com"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/d3dcompiler_43.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/d3dcompiler_43.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/D3Dcompiler_47.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/D3Dcompiler_47.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libgcc_s_seh-1.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/libgcc_s_seh-1.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libstdc++-6.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/libstdc++-6.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MINGW_BIN_DIR}/libwinpthread-1.dll"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/libwinpthread-1.dll"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:desktop_canvas>/mpv/mpv"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/mpv/fonts.conf"
            "$<TARGET_FILE_DIR:desktop_canvas>/mpv/mpv/fonts.conf"
    )
endif()

# 加载警戒线的离线预览：把 RoseUi 那套画法直接渲染成 PNG。
# 调样式时用它自己看结果，不用反复启动主程序让用户截图（之前就是这么来回磨了七八轮）。
# 不属于发布产物，只在开发机上手动 build。
add_executable(tape_preview
    tools/TapePreview.cpp
    src/RoseUi.cpp
    src/RoseUi.h
)

target_link_libraries(tape_preview PRIVATE Qt6::Widgets)
target_include_directories(tape_preview PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

add_executable(importer_smoke_test
    tests/ImporterSmokeTest.cpp
    src/ScenePackageReader.cpp
    src/ScenePackageReader.h
    src/WallpaperImporter.cpp
    src/WallpaperImporter.h
    src/WallpaperTypes.h
)

target_link_libraries(importer_smoke_test PRIVATE Qt6::Core)
target_include_directories(importer_smoke_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

add_executable(video_decode_smoke_test
    tests/VideoDecodeSmokeTest.cpp
)

target_link_libraries(video_decode_smoke_test PRIVATE
    Qt6::Widgets
    Qt6::Multimedia
)

# 桌面宿主挂载回归测试：模拟 Explorer 重建桌面时壁纸窗口的原生句柄被销毁，
# 验证 detach/attach 能恢复，而不是报"没有找到 Windows 桌面宿主窗口"。
add_executable(desktop_host_smoke_test
    tests/DesktopHostSmokeTest.cpp
    src/DesktopHost.cpp
    src/DesktopHost.h
)
target_link_libraries(desktop_host_smoke_test PRIVATE Qt6::Widgets)
target_include_directories(desktop_host_smoke_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
if (WIN32)
    target_link_libraries(desktop_host_smoke_test PRIVATE user32 dwmapi)
endif()

# 任务栏效果冒烟测试：不依赖 Qt，可单独跑，用来验证目标机上的任务栏发现、
# 应用和恢复。带 --hold 时可在保持效果期间做人工目视确认。
# 该目标目前是唯一使用者：在主程序接入第一个真正生效的机制之前，不把这份
# 代码编进 desktop_canvas，避免死代码进入发布体积。
add_executable(shell_effects_smoke_test
    tests/ShellEffectsSmokeTest.cpp
    src/shell/ShellTaskbarEffects.cpp
    src/shell/ShellTaskbarEffects.h
    src/shell/ShellThemeState.h
)

target_include_directories(shell_effects_smoke_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

if (WIN32)
    target_link_libraries(shell_effects_smoke_test PRIVATE
        user32
        dwmapi
    )
    target_link_options(shell_effects_smoke_test PRIVATE -municode)
endif()

# Shell 运行时（阶段 1）：命令行宿主 + 探针插件 DLL + 注入测试目标进程。
# 这里刻意不含 Qt：宿主和插件都要能在没有 Qt 的进程（explorer.exe）里工作。
if (WIN32)
    add_executable(canvas_shell_host
        shell-runtime/host/CanvasShellHost.cpp
        shell-runtime/common/ShellPipe.cpp
        shell-runtime/common/ShellPipe.h
    )
    target_link_libraries(canvas_shell_host PRIVATE user32 advapi32)
    target_link_options(canvas_shell_host PRIVATE -municode)

    add_library(canvas_explorer_probe SHARED
        shell-runtime/plugins/explorer-probe/CanvasExplorerProbe.cpp
        shell-runtime/common/ShellPipe.cpp
        shell-runtime/common/ShellPipe.h
    )
    set_target_properties(canvas_explorer_probe PROPERTIES
        PREFIX ""
        OUTPUT_NAME "CanvasExplorerProbe"
    )
    target_include_directories(canvas_explorer_probe PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/shell-runtime"
    )
    target_link_libraries(canvas_explorer_probe PRIVATE advapi32)
    # 注入 explorer 的 DLL 必须自带运行库：目标进程里没有 MinGW 的 DLL。
    target_link_options(canvas_explorer_probe PRIVATE
        -static
        -static-libgcc
        -static-libstdc++
        -Wl,--no-undefined
    )

    add_executable(canvas_injection_sleeper
        shell-runtime/sleeper/CanvasSleeper.cpp
    )
    target_link_options(canvas_injection_sleeper PRIVATE -municode)

    add_dependencies(canvas_shell_host canvas_explorer_probe)
    # 宿主与插件输出到同一目录，无需额外拷贝步骤。
endif()
