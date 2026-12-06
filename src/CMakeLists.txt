# ---------------------------------------------------------------------------
# vp_core: everything that has no widgets, so unit tests can link it headless.
#   player/   MpvPlayer  - libmpv wrapper (load, pause, seek, volume, events)
#   sizing/   window-size rules: keep-size picture, Fit button, remembered
#             placement (see docs/sizing.md)
#   playlist/ Playlist   - ordered list of files and the current entry
# ---------------------------------------------------------------------------
add_library(vp_core STATIC
    player/MpvPlayer.cpp
    player/MpvPlayer.h
    sizing/WindowSizing.cpp
    sizing/WindowSizing.h
    sizing/WindowMemory.cpp
    sizing/WindowMemory.h
    playlist/Playlist.cpp
    playlist/Playlist.h
)
target_include_directories(vp_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vp_core PUBLIC Qt6::Core Qt6::Gui mpv::mpv)

# ---------------------------------------------------------------------------
# The application: video surface + windows and controls.
#   player/MpvVideoWidget - renders mpv frames into a QOpenGLWidget
#   ui/                   - MainWindow, ControlBar
# ---------------------------------------------------------------------------
qt_add_executable(VideoPlayer WIN32 MACOSX_BUNDLE
    main.cpp
    player/MpvVideoWidget.cpp
    player/MpvVideoWidget.h
    ui/MainWindow.cpp
    ui/MainWindow.h
    ui/ControlBar.cpp
    ui/ControlBar.h
)
target_link_libraries(VideoPlayer PRIVATE
    vp_core Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
target_compile_definitions(VideoPlayer PRIVATE
    VP_VERSION="${PROJECT_VERSION}")
set_target_properties(VideoPlayer PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Video Player"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.videoplayer.app"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
vp_copy_mpv_runtime(VideoPlayer)

# App icon, stylesheet and control icons (cmake/AppResources.cmake).
include(AppResources)
vp_add_app_resources(VideoPlayer)
