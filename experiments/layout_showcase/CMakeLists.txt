cmake_minimum_required(VERSION 3.21)

project(desktop_canvas_layout_showcase VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)

qt_standard_project_setup()

qt_add_executable(desktop_canvas_layout_showcase
    main.cpp
)

target_link_libraries(desktop_canvas_layout_showcase PRIVATE Qt6::Widgets)

