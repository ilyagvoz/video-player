cmake_minimum_required(VERSION 3.21)

# Oldest macOS the app supports (Qt 6.10 itself needs 13). Must be set before
# project(). libmpv must be built for it too: packaging/macos/build-libmpv.sh.
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")

project(VideoPlayer
    VERSION 0.10.0
    DESCRIPTION "Cross-platform desktop video player (Qt 6 + libmpv)"
    LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)   # src/player/CloudFiles.mm
    set(CMAKE_OBJCXX_STANDARD 17)
endif()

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

# Windows installs flat: VideoPlayer.exe and its DLLs side by side. Qt's
# deploy step reads this when Qt is found, so it is set before that.
if(WIN32)
    set(CMAKE_INSTALL_BINDIR "." CACHE STRING "Where cmake --install puts the .exe")
    # windows.h (pulled in by Qt's OpenGL and mpv headers) defines min/max
    # macros that break std::min/std::max; NOMINMAX turns them off. It also
    # defines near, far, small, interface, IN, OUT, ERROR and DELETE, which
    # no switch turns off: don't use those as names in this code.
    add_compile_definitions(NOMINMAX)
endif()

set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Network Widgets OpenGL OpenGLWidgets)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(Mpv)   # defines the mpv::mpv target (see cmake/Mpv.cmake, BUILDING.md)
include(QtHeadersOnce)     # vp_use_qt_headers(): CI reads the most used Qt headers once
include(WindowsManifest)   # vp_add_windows_manifest(): the Windows versions the app was made for

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_subdirectory(src)
include(Packaging)   # install rules and installer inputs (cmake/Packaging.cmake)

if(VP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
