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
    player/AmbisonicSound.cpp
    player/AmbisonicSound.h
    player/AmigaSound.cpp
    player/AmigaSound.h
    player/BarProbe.cpp
    player/BarProbe.h
    player/CloudFiles.cpp
    player/CloudFiles.h
    player/VideoProbe.cpp
    player/VideoProbe.h
    player/ContainerCrop.cpp
    player/ContainerCrop.h
    player/DiskLooks.cpp
    player/DiskLooks.h
    player/DssEnd.cpp
    player/DssEnd.h
    player/EndPlace.cpp
    player/EndPlace.h
    player/EngineClose.cpp
    player/EngineClose.h
    player/FileBytes.h
    player/GrowingMatroska.cpp
    player/GrowingMatroska.h
    player/IamfMix.cpp
    player/IamfMix.h
    player/LocalStreams.cpp
    player/LocalStreams.h
    player/MatroskaStart.cpp
    player/MatroskaStart.h
    player/MediaLength.cpp
    player/MediaLength.h
    player/MidiStream.cpp
    player/MidiStream.h
    player/MpvLogFile.cpp
    player/MpvLogFile.h
    player/PlaybackPolicy.cpp
    player/PlaybackPolicy.h
    player/Ra144TimeFix.cpp
    player/Ra144TimeFix.h
    player/DiskHangs.cpp
    player/DiskHangs.h
    player/ReadStops.cpp
    player/ReadStops.h
    player/RealAudio1.cpp
    player/RealAudio1.h
    player/RealMediaIndex.cpp
    player/RealMediaIndex.h
    player/SoundChoice.cpp
    player/SoundChoice.h
    player/SoundLength.cpp
    player/SoundLength.h
    player/StartupTrace.cpp
    player/StartupTrace.h
    player/TiVoClock.cpp
    player/TiVoClock.h
    player/TsJoins.cpp
    player/TsJoins.h
    player/VrFinder.cpp
    player/VrFinder.h
    player/VrShader.cpp
    player/VrShader.h
    player/VrMesh.cpp
    player/VrMesh.h
    player/VrView.cpp
    player/VrView.h
    player/WavHeaderFix.cpp
    player/WavHeaderFix.h
    player/WindowsPaths.cpp
    player/WindowsPaths.h
    sizing/BlackBars.cpp
    sizing/BlackBars.h
    sizing/NativePixels.cpp
    sizing/NativePixels.h
    sizing/WindowSizing.cpp
    sizing/WindowSizing.h
    sizing/WindowMemory.cpp
    sizing/WindowMemory.h
    playlist/Playlist.cpp
    playlist/Playlist.h
    playlist/PlainToolTip.h
    playlist/MediaFiles.cpp
    playlist/MediaFiles.h
    playlist/LeftOut.h
    playlist/MediaSniff.cpp
    playlist/MediaSniff.h
    playlist/FolderScan.cpp
    playlist/FolderScan.h
    playlist/ScanSteps.h
    playlist/MissingFiles.cpp
    playlist/MissingFiles.h
    instance/SingleInstance.cpp
    instance/SingleInstance.h
    power/KeepAwake.cpp
    power/KeepAwake.h
    power/SystemKeepAwake.cpp
)
# The look for black bars reads every pixel of a frame: compiled without
# optimisation, it was more than half of tst_black_bars' work. So it is
# optimised in a Debug build too (its assertions and debug information stay).
# The look for VR in the pictures (VrView.cpp) likewise: it compares two
# halves of a picture at many places, in every test that shows a wide one.
if(NOT MSVC)
    set_source_files_properties(sizing/BlackBars.cpp player/VrView.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
endif()
target_include_directories(vp_core_parts PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vp_core_parts PUBLIC Qt6::Core Qt6::Gui Qt6::Network mpv::mpv)
if(WIN32)
    # SingleInstance checks which account the running player belongs to;
    # sizing asks each monitor's physical pixels (GetMonitorInfo).
    target_link_libraries(vp_core_parts PRIVATE advapi32 user32)
    # Files in OneDrive that are only in the cloud: fetched by a read on a
    # thread of their own (player/CloudFiles.h).
    target_sources(vp_core_parts PRIVATE player/CloudFilesWindows.cpp)
endif()
# The screen stays on while a video plays (power/SystemKeepAwake.cpp): an
# IOKit power assertion on macOS; on Linux the desktop's screen saver over
# D-Bus, where Qt has its D-Bus module (else nothing is asked). Windows needs
# only kernel32.
if(APPLE)
    target_link_libraries(vp_core_parts PRIVATE "-framework IOKit" "-framework CoreFoundation")
    # Files that are in iCloud but not on this Mac (player/CloudFiles.h).
    target_sources(vp_core_parts PRIVATE player/CloudFiles.mm)
    set_source_files_properties(player/CloudFiles.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(vp_core_parts PRIVATE "-framework Foundation")
    # A video's size from its header, before mpv opens it (player/VideoProbe.h).
    target_sources(vp_core_parts PRIVATE player/VideoProbe.mm)
    set_source_files_properties(player/VideoProbe.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(vp_core_parts PRIVATE "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo")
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
        player/MpvPlayerPrivate.h
        player/MpvPlayerTestHooks.h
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
# An object library, without MpvPlayer.cpp: each program that links it links
# a core too, vp_core (the app, most window tests) or vp_core_test_hooks (a
# window test that uses MpvPlayer's test-only hooks, tests/CMakeLists.txt),
# never both. So the widgets are compiled once for either.
# ---------------------------------------------------------------------------
add_library(vp_ui OBJECT
    player/MpvVideoWidget.cpp
    player/MpvVideoWidget.h
    ui/MainWindow.cpp
    ui/MainWindow.h
    ui/MainWindowPrivate.h
    ui/ControlBar.cpp
    ui/ControlBar.h
    ui/ComeForward.h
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
    ui/LaunchKind.h
    ui/MediaKeys.cpp
    ui/MediaKeys.h
    ui/MediaKeysSystem.h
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
target_link_libraries(vp_ui PUBLIC
    vp_core_parts Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
# How the app was launched: to open files, or plainly (ui/LaunchKind.h).
if(APPLE)
    target_sources(vp_ui PRIVATE ui/LaunchKind.mm)
    set_source_files_properties(ui/LaunchKind.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(vp_ui PRIVATE "-framework AppKit")
else()
    target_sources(vp_ui PRIVATE ui/LaunchKind.cpp)
endif()
# The window comes to the front with the keyboard after a drop from another
# app (ui/ComeForward.h): user32 on Windows, AppKit on macOS (linked above).
if(WIN32)
    target_sources(vp_ui PRIVATE ui/ComeForwardWindows.cpp)
elseif(APPLE)
    target_sources(vp_ui PRIVATE ui/ComeForwardMac.mm)
    set_source_files_properties(ui/ComeForwardMac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
else()
    target_sources(vp_ui PRIVATE ui/ComeForwardNone.cpp)
endif()
if(WIN32)
    # WindowSizer asks the desktop window manager which part of the window's
    # frame shows (Fit keeps all of that on screen). MpvVideoWidget keeps the
    # video's own window a plain child window (user32's window styles).
    target_link_libraries(vp_ui PRIVATE dwmapi user32)
endif()
# macOS keeps Cmd+?, the key of the Keyboard Shortcuts list, for its own Help
# search: the player takes it first (ui/HelpKey.h).
if(APPLE)
    target_sources(vp_ui PRIVATE ui/HelpKeyMac.mm)
    set_source_files_properties(ui/HelpKeyMac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
endif()
# The system's media controls: media keys from anywhere and the system's
# panel of what plays (ui/MediaKeys.h). Windows: its System Media Transport
# Controls (the Windows Runtime's activation and strings, runtimeobject);
# macOS: Now Playing (MediaPlayer); Linux: MPRIS over D-Bus, where Qt has its
# D-Bus module.
if(WIN32)
    target_sources(vp_ui PRIVATE ui/MediaKeysWindows.cpp)
    target_link_libraries(vp_ui PRIVATE runtimeobject)
elseif(APPLE)
    target_sources(vp_ui PRIVATE ui/MediaKeysMac.mm)
    set_source_files_properties(ui/MediaKeysMac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(vp_ui PRIVATE "-framework MediaPlayer")
else()
    find_package(Qt6 QUIET COMPONENTS DBus)
    if(TARGET Qt6::DBus)
        target_sources(vp_ui PRIVATE ui/MediaKeysMpris.cpp)
        target_link_libraries(vp_ui PUBLIC Qt6::DBus)
    else()
        target_sources(vp_ui PRIVATE ui/MediaKeysNone.cpp)
    endif()
endif()

# ---------------------------------------------------------------------------
# The application.
# ---------------------------------------------------------------------------
qt_add_executable(VideoPlayer WIN32 MACOSX_BUNDLE
    main.cpp
)
target_link_libraries(VideoPlayer PRIVATE vp_ui vp_core)
target_compile_definitions(VideoPlayer PRIVATE
    VP_VERSION="${PROJECT_VERSION}")
set_target_properties(VideoPlayer PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Video Player"
    # The build folder's app has an ID of its own, so macOS never takes it
    # for the installed app (Finder's "Open With", the app that opens a
    # video). make-dmg.sh gives the app in the .dmg the real one.
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.videoplayer.app.dev"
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
                "${VP_WINDOWS_NOTICES}"
                "$<TARGET_FILE_DIR:VideoPlayer>/THIRD-PARTY-NOTICES.txt")
endif()

# App icon, stylesheet and control icons (cmake/AppResources.cmake).
include(AppResources)
vp_add_app_resources(VideoPlayer)
# Windows: the manifest that says which Windows versions the app was made
# for (cmake/WindowsManifest.cmake, resources/windows/VideoPlayer.manifest).
vp_add_windows_manifest(VideoPlayer)

# CI's build only (cmake/QtHeadersOnce.cmake). Not for the files that include
# no QObject, nor for the two compiled with -O2, which can't use what was read
# without it.
vp_qt_headers(Core "QObject" Qt6::Core Qt6::Gui Qt6::Network)
vp_use_qt_headers(Core vp_core_parts
                  EXCEPT player/EndPlace.cpp sizing/NativePixels.cpp sizing/BlackBars.cpp player/VrView.cpp)
vp_use_qt_headers(Core vp_core)   # and vp_core_test_hooks, of the same files
vp_use_qt_headers(Core vp_ui EXCEPT ui/ComeForwardNone.cpp)
