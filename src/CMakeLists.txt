# ---------------------------------------------------------------------------
# vp_core: everything that has no widgets, so unit tests can link it headless.
#   player/   MpvPlayer  - libmpv wrapper (load, pause, seek, volume, events)
#   sizing/   window-size rules: keep-size picture, Fit button, remembered
#             placement (see docs/sizing.md)
#   playlist/ Playlist   - ordered list of files and the current entry
#             (also the playlist panel's model); MediaFiles - folders to
#             media files, in natural order; FolderScan - the
#             same, read on a thread of its own for big folders
# ---------------------------------------------------------------------------
add_library(vp_core STATIC
    player/MidiStream.cpp
    player/MidiStream.h
    player/MpvPlayer.cpp
    player/MpvPlayer.h
    player/PlaybackPolicy.cpp
    player/PlaybackPolicy.h
    sizing/WindowSizing.cpp
    sizing/WindowSizing.h
    sizing/WindowMemory.cpp
    sizing/WindowMemory.h
    playlist/Playlist.cpp
    playlist/Playlist.h
    playlist/MediaFiles.cpp
    playlist/MediaFiles.h
    playlist/FolderScan.cpp
    playlist/FolderScan.h
)
target_include_directories(vp_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vp_core PUBLIC Qt6::Core Qt6::Gui mpv::mpv)

# The General MIDI instrument set that MIDI files play with
# (player/MidiStream.h): TimGM6mb, GPL-2.0, see resources/soundfonts/README.md.
# The app finds it beside its executable (Windows, Linux) or in its bundle's
# Resources (macOS, cmake/Packaging.cmake). vp_copy_soundfont() puts a copy
# beside an executable of the build tree, for dev runs and the tests.
set(VP_SOUNDFONT "${PROJECT_SOURCE_DIR}/resources/soundfonts/TimGM6mb.sf2"
    CACHE INTERNAL "The instrument set for MIDI files")
function(vp_copy_soundfont target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${VP_SOUNDFONT}" "$<TARGET_FILE_DIR:${target}>/TimGM6mb.sf2")
endfunction()

# ---------------------------------------------------------------------------
# vp_ui: the video surface, the window and its controls. A library so the
# window test (tests/tst_window, VP_UI_TESTS) can drive the real window.
#   player/MpvVideoWidget - renders mpv frames into a QOpenGLWidget
#   ui/                   - MainWindow, ControlBar, PlaylistPanel, EmptyState,
#                           WindowSizer (the sizing rules applied to the window),
#                           Notices (third-party licences)
# ---------------------------------------------------------------------------
add_library(vp_ui STATIC
    player/MpvVideoWidget.cpp
    player/MpvVideoWidget.h
    ui/MainWindow.cpp
    ui/MainWindow.h
    ui/ControlBar.cpp
    ui/ControlBar.h
    ui/DropZone.cpp
    ui/DropZone.h
    ui/EmptyState.cpp
    ui/EmptyState.h
    ui/Icons.cpp
    ui/Icons.h
    ui/JumpSlider.cpp
    ui/JumpSlider.h
    ui/Notices.cpp
    ui/Notices.h
    ui/PlaylistPanel.cpp
    ui/PlaylistPanel.h
    ui/SeekSlider.cpp
    ui/SeekSlider.h
    ui/WindowSizer.cpp
    ui/WindowSizer.h
)
target_link_libraries(vp_ui PUBLIC
    vp_core Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
if(WIN32)
    # WindowSizer asks the desktop window manager which part of the window's
    # frame shows (Fit keeps all of that on screen).
    target_link_libraries(vp_ui PRIVATE dwmapi)
endif()

# ---------------------------------------------------------------------------
# The application.
# ---------------------------------------------------------------------------
qt_add_executable(VideoPlayer WIN32 MACOSX_BUNDLE
    main.cpp
)
target_link_libraries(VideoPlayer PRIVATE vp_ui)
target_compile_definitions(VideoPlayer PRIVATE
    VP_VERSION="${PROJECT_VERSION}")
set_target_properties(VideoPlayer PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Video Player"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.videoplayer.app"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
vp_copy_mpv_runtime(VideoPlayer)
if(NOT APPLE)
    # (In the macOS bundle it is a resource, cmake/Packaging.cmake: nothing
    # but code may go in Contents/MacOS.)
    vp_copy_soundfont(VideoPlayer)
endif()
if(WIN32)
    # Third-party notices beside the .exe in the build tree too (the
    # installer gets them from cmake/Packaging.cmake), for the Help menu in
    # dev runs.
    add_custom_command(TARGET VideoPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${PROJECT_SOURCE_DIR}/packaging/third-party/THIRD-PARTY-NOTICES-windows.txt"
                "$<TARGET_FILE_DIR:VideoPlayer>/THIRD-PARTY-NOTICES.txt")
endif()

# App icon, stylesheet and control icons (cmake/AppResources.cmake).
include(AppResources)
vp_add_app_resources(VideoPlayer)
