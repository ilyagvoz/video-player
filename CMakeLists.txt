cmake_minimum_required(VERSION 3.21)

project(VideoPlayer
    VERSION 0.1.0
    DESCRIPTION "Cross-platform desktop video player (Qt 6 + libmpv)"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# All executables (app + tests) land in one folder, so a single copy of the
# libmpv DLL on Windows serves all of them.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

option(VP_BUILD_TESTS "Build unit tests" ON)
# Runs the real app window on a short clip (needs a display or Xvfb; best in a
# Debug build, where Qt's asserts catch teardown faults). See BUILDING.md.
option(VP_APP_QUIT_TEST "Add a test that plays a clip in the app and checks it quits cleanly" OFF)
# The window test opens a real window with OpenGL video, so it needs a
# display (on Linux CI: xvfb-run). Off by default.
option(VP_UI_TESTS "Build and run the window test (needs a display)" OFF)

set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(Mpv)   # defines the mpv::mpv target (see cmake/Mpv.cmake, BUILDING.md)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_subdirectory(src)

if(VP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
