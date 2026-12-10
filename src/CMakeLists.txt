# ---------------------------------------------------------------------------
# vp_core: everything that has no widgets, so unit tests can link it headless.
#   player/   MpvPlayer  - libmpv wrapper (load, pause, seek, volume, events)
#   sizing/   window-size rules: keep-size picture, Fit button, remembered
#             placement (see docs/sizing.md)
#   playlist/ Playlist   - ordered list of files and the current entry
#             (also the playlist panel's model); MediaFiles - folders to
#             media files, in natural order; FolderScan - the
#             same, read on a thread of its own for big folders
#   instance/ SingleInstance - one window for all opens: a later start hands
#             its files to the running app (local socket / named pipe)
#   power/    KeepAwake - the screen stays on while a video plays
#             (docs/keep-awake.md)
#
# Built in two parts: vp_core_parts (everything but MpvPlayer.cpp) and
# MpvPlayer.cpp, which goes into two libraries: vp_core, for the app and most
# tests, and vp_core_test_hooks (test builds only), compiled with
# VP_TEST_HOOKS, which adds MpvPlayer's test-only hooks (MpvPlayer.h says
# which). So the app never carries them, and only MpvPlayer.cpp is compiled
# twice. MpvPlayer.h is the same in both: no #ifdef in it.
# ---------------------------------------------------------------------------
add_library(vp_core_parts OBJECT
    player/BarProbe.cpp
    player/BarProbe.h
    player/ContainerCrop.cpp
    player/ContainerCrop.h
    player/DiskLooks.cpp
    player/DiskLooks.h
    player/EngineClose.cpp
    player/EngineClose.h
    player/LocalStreams.cpp
    player/LocalStreams.h
    player/MediaLength.cpp
    player/MediaLength.h
    player/MidiStream.cpp
    player/MidiStream.h
    player/PlaybackPolicy.cpp
    player/PlaybackPolicy.h
    player/Ra144TimeFix.cpp
    player/Ra144TimeFix.h
    player/RealAudio1.cpp
    player/RealAudio1.h
    player/RealMediaIndex.cpp
    player/RealMediaIndex.h
    player/StartupTrace.cpp
    player/StartupTrace.h
    player/WavHeaderFix.cpp
    player/WavHeaderFix.h
    player/WindowsPaths.cpp
    player/WindowsPaths.h
    sizing/BlackBars.cpp
    sizing/BlackBars.h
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
    playlist/MissingFiles.cpp
    playlist/MissingFiles.h
    instance/SingleInstance.cpp
    instance/SingleInstance.h
    power/KeepAwake.cpp
    power/KeepAwake.h
    power/SystemKeepAwake.cpp
)
target_include_directories(vp_core_parts PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vp_core_parts PUBLIC Qt6::Core Qt6::Gui Qt6::Network mpv::mpv)
if(WIN32)
    # SingleInstance checks which account the running player belongs to.
    target_link_libraries(vp_core_parts PRIVATE advapi32)
endif()
# The screen stays on while a video plays (power/SystemKeepAwake.cpp): an
# IOKit power assertion on macOS; on Linux the desktop's screen saver over
# D-Bus, where Qt has its D-Bus module (else nothing is asked). Windows needs
# only kernel32.
if(APPLE)
    target_link_libraries(vp_core_parts PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(NOT WIN32)
    find_package(Qt6 QUIET COMPONENTS DBus)
    if(TARGET Qt6::DBus)
        target_link_libraries(vp_core_parts PRIVATE Qt6::DBus)
        target_compile_definitions(vp_core_parts PRIVATE VP_HAVE_QTDBUS)
    endif()
endif()

# vp_core (the app's) and, in test builds, vp_core_test_hooks: the parts above
# and MpvPlayer.cpp. A test that needs the hooks links vp_core_test_hooks in
# place of vp_core (tests/CMakeLists.txt, vp_add_test's HOOKS), never both.
function(vp_add_core name)
    add_library(${name} STATIC
        player/MpvPlayer.cpp
        player/MpvPlayer.h
        player/PictureTrim.cpp
        player/PictureTrim.h
    )
    target_link_libraries(${name} PUBLIC vp_core_parts)
endfunction()
vp_add_core(vp_core)
if(VP_BUILD_TESTS)
    vp_add_core(vp_core_test_hooks)
    target_compile_definitions(vp_core_test_hooks PRIVATE VP_TEST_HOOKS)
endif()

# The General MIDI instrument set that MIDI files play with
# (player/MidiStream.h): TimGM6mb, GPL-2.0, see resources/soundfonts/README.md.
# The app finds it beside its executable (Windows, Linux) or in its bundle's
# Resources (macOS, cmake/Packaging.cmake). In the build tree one target copies
# it into the shared output folder, beside the app and the tests (a POST_BUILD
# copy per executable would make parallel links race on the same file, as
# cmake/Mpv.cmake says for libmpv's DLL).
set(VP_SOUNDFONT "${PROJECT_SOURCE_DIR}/resources/soundfonts/TimGM6mb.sf2"
    CACHE INTERNAL "The instrument set for MIDI files")
get_property(_vp_sf_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_vp_sf_multi_config)
    set(_vp_sf_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>")
else()
    set(_vp_sf_dir "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
endif()
add_custom_target(vp_soundfont
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_vp_sf_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VP_SOUNDFONT}" "${_vp_sf_dir}"
    COMMENT "Copying the MIDI instrument sounds"
    VERBATIM)
# Makes sure TimGM6mb.sf2 sits beside `target` in the build tree.
function(vp_copy_soundfont target)
    add_dependencies(${target} vp_soundfont)
endfunction()

# ---------------------------------------------------------------------------
# vp_ui: the video surface, the window and its controls. A library so the
# window test (tests/tst_window, VP_UI_TESTS) can drive the real window.
#   player/MpvVideoWidget - renders mpv frames into a QOpenGLWidget
#   ui/                   - MainWindow, ControlBar, PlaylistPanel, EmptyState,
#                           WindowSizer (the sizing rules applied to the window),
#                           ExternalOpen (files from the command line, Finder
#                           and later starts of the app),
#                           Notices (third-party licences)
# Built as vp_core is: the sources once (vp_ui_parts), then vp_ui, with
# vp_core, for the app and the window tests, and vp_ui_test_hooks (test
# builds only), with vp_core_test_hooks, for a window test that uses
# MpvPlayer's test-only hooks (tests/CMakeLists.txt). Never both in one
# program.
# ---------------------------------------------------------------------------
add_library(vp_ui_parts OBJECT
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
    ui/ExternalOpen.cpp
    ui/ExternalOpen.h
    ui/Icons.cpp
    ui/Icons.h
    ui/Accessibility.cpp
    ui/Accessibility.h
    ui/JumpSlider.cpp
    ui/JumpSlider.h
    ui/Notices.cpp
    ui/Notices.h
    ui/PlaylistPanel.cpp
    ui/PlaylistPanel.h
    ui/SeekSlider.cpp
    ui/SeekSlider.h
    ui/UiTiming.h
    ui/WindowSizer.cpp
    ui/WindowSizer.h
)
target_link_libraries(vp_ui_parts PUBLIC
    vp_core_parts Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
if(WIN32)
    # WindowSizer asks the desktop window manager which part of the window's
    # frame shows (Fit keeps all of that on screen).
    target_link_libraries(vp_ui_parts PRIVATE dwmapi)
endif()
function(vp_add_ui name core)
    add_library(${name} STATIC)
    target_link_libraries(${name} PUBLIC vp_ui_parts ${core})
endfunction()
vp_add_ui(vp_ui vp_core)
if(VP_BUILD_TESTS)
    vp_add_ui(vp_ui_test_hooks vp_core_test_hooks)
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
# (In the macOS bundle it is a resource instead, cmake/Packaging.cmake.)
vp_copy_soundfont(VideoPlayer)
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
