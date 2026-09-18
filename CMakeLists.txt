cmake_minimum_required(VERSION 3.21)

project(DesktopCanvas VERSION 0.1.0 LANGUAGES CXX)

option(DESKTOP_CANVAS_BUILD_EXPERIMENTS "Build local rendering probes" OFF)
option(DESKTOP_CANVAS_BUILD_TESTS "Build smoke tests" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets OpenGL OpenGLWidgets Multimedia MultimediaWidgets Concurrent Network)

qt_standard_project_setup()
set(CMAKE_AUTORCC ON)

if (WIN32 AND DESKTOP_CANVAS_BUILD_EXPERIMENTS)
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
    src/desktop-canvas.rc
    src/resources.qrc
    src/AppIcon.cpp
    src/AppIcon.h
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
    src/update/CloudWallpaperSource.cpp
    src/update/CloudWallpaperSource.h
)

# CMake 默认不跟踪 .rc 里引用的文件，补上依赖让图标变更能触发重新编译，
# 否则换了图标后 exe/快捷方式还是旧的。
set_property(SOURCE src/desktop-canvas.rc APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/icons/desktop-canvas.ico"
)

add_executable(mf_video_player
    src/MfVideoPlayer.cpp
)

add_executable(mf_proxy_generator
    src/MfProxyGenerator.cpp
)

# 图标的几何形状定义在 src/AppIcon.cpp，运行时图标直接用它绘制；
# exe 资源与桌面快捷方式用的 src/icons/desktop-canvas.ico 由这个生成器产出，
# 改设计后执行：cmake --build build --target generate_app_icon
qt_add_executable(generate_app_icon
    tools/GenerateAppIcon.cpp
    src/AppIcon.cpp
    src/AppIcon.h
)

target_include_directories(generate_app_icon PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(generate_app_icon PRIVATE
    Qt6::Gui
)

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

# 更新检查需要比较自身版本，统一由 project(VERSION) 注入，避免源码里再写死一份。
target_compile_definitions(desktop_canvas PRIVATE
    DESKTOP_CANVAS_VERSION="${PROJECT_VERSION}"
)
# 让子目录（如 src/update）里的文件也能直接 include 项目根的头文件。
target_include_directories(desktop_canvas PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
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
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpv/mpv.exe")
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
endif()

if (DESKTOP_CANVAS_BUILD_TESTS)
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

# 离线验证更新检查：把更新源指向测试进程内的 stub 服务，不依赖 GitHub 网络与限流。
add_executable(update_checker_smoke_test
    tests/UpdateCheckerSmokeTest.cpp
    src/update/UpdateChecker.cpp
    src/update/UpdateChecker.h
)

target_link_libraries(update_checker_smoke_test PRIVATE
    Qt6::Core
    Qt6::Network
)

target_include_directories(update_checker_smoke_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(update_checker_smoke_test PRIVATE
    DESKTOP_CANVAS_VERSION="0.1.0"
    DESKTOP_CANVAS_UPDATE_API="http://127.0.0.1:18087/release.json"
    DESKTOP_CANVAS_UPDATE_PAGE="http://127.0.0.1:18087/releases/latest"
)
endif()
