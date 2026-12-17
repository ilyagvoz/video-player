# Install rules and installer inputs for Windows and macOS.
#
#   cmake --install build --prefix <absolute path>/stage
#
# leaves a folder that runs on a machine with nothing else installed:
#   Windows: stage/VideoPlayer.exe, libmpv-2.dll, the Qt DLLs and plugins
#            (windeployqt) and the MSVC runtime DLLs.
#   macOS:   stage/VideoPlayer.app with Qt and libmpv inside (macdeployqt).
# The installers are made from that folder:
#   Windows: build/packaging/VideoPlayer.iss (generated here) -> Inno Setup
#   macOS:   packaging/macos/make-dmg.sh -> .dmg
# See packaging/README.md.

if(NOT (WIN32 OR APPLE))
    return()
endif()

# Third-party notices (licence texts of mpv, FFmpeg, Qt and the rest), made by
# packaging/third-party/make-notices.py. Installed as THIRD-PARTY-NOTICES.txt:
# in the app bundle's Resources on macOS, next to VideoPlayer.exe on Windows.
# The app's Help menu shows it (src/ui/Notices.cpp).
set(VP_NOTICES_DIR "${PROJECT_SOURCE_DIR}/packaging/third-party")

# File types the app offers to open ("Open with" on Windows and macOS), and
# the installer files that register them. It never makes itself the default
# app for them.
include(FileTypes)

if(APPLE)
    # A bundle resource, so the app in the build tree has it too.
    set(VP_NOTICES "${PROJECT_BINARY_DIR}/packaging/THIRD-PARTY-NOTICES.txt")
    configure_file("${VP_NOTICES_DIR}/THIRD-PARTY-NOTICES-macos.txt" "${VP_NOTICES}" COPYONLY)
    target_sources(VideoPlayer PRIVATE "${VP_NOTICES}")
    set_source_files_properties("${VP_NOTICES}" TARGET_DIRECTORY VideoPlayer PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")
    # The instrument set for MIDI files (src/player/MidiStream.h), likewise.
    target_sources(VideoPlayer PRIVATE "${VP_SOUNDFONT}")
    set_source_files_properties("${VP_SOUNDFONT}" TARGET_DIRECTORY VideoPlayer PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")

    install(TARGETS VideoPlayer BUNDLE DESTINATION .)

    # First pass fills @VARS@; CMake fills the ${MACOSX_BUNDLE_*} ones when
    # it writes the bundle.
    vp_write_info_plist("${PROJECT_BINARY_DIR}/packaging/Info.plist.in" "${PROJECT_SOURCE_DIR}"
                        "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    set_target_properties(VideoPlayer PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${PROJECT_BINARY_DIR}/packaging/Info.plist.in"
        MACOSX_BUNDLE_EXECUTABLE_NAME VideoPlayer)
else()
    # Everything flat in the install folder, next to VideoPlayer.exe
    # (CMAKE_INSTALL_BINDIR is "." on Windows; see the top-level CMakeLists).
    install(TARGETS VideoPlayer RUNTIME DESTINATION .)
    install(FILES "${MPV_RUNTIME_DLL}" DESTINATION .)
    install(FILES "${VP_WINDOWS_NOTICES}"   # the engine's (cmake/Mpv.cmake)
            DESTINATION . RENAME THIRD-PARTY-NOTICES.txt)
    # The instrument set for MIDI files (src/player/MidiStream.h).
    install(FILES "${VP_SOUNDFONT}" DESTINATION .)
    # The MSVC runtime (msvcp140.dll, vcruntime140*.dll) goes next to the
    # .exe, so no separate "Visual C++ Redistributable" install is needed.
    # The Universal CRT is part of Windows 10 and later.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
    set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
    include(InstallRequiredSystemLibraries)

    # Inno Setup script with this version and the file types filled in.
    vp_write_iss("${PROJECT_BINARY_DIR}/packaging/VideoPlayer.iss" "${PROJECT_SOURCE_DIR}" "${PROJECT_VERSION}")
endif()

# Qt's deployment step: windeployqt or macdeployqt on the installed app. On
# macOS, macdeployqt also copies libmpv into the bundle and points the app
# at that copy.
#
# A Windows build made on Linux (scripts/wine/build-and-test.sh) has no
# windeployqt to run: it turns this off and copies Qt's DLLs itself.
option(VP_QT_DEPLOY "Run windeployqt/macdeployqt at install time" ON)
if(NOT VP_QT_DEPLOY)
    return()
endif()
if(Qt6_VERSION VERSION_LESS 6.5)
    message(FATAL_ERROR "The Windows and macOS install step needs Qt 6.5 or newer "
                        "(found ${Qt6_VERSION}); configure with -DVP_QT_DEPLOY=OFF to skip it.")
endif()
qt_generate_deploy_app_script(
    TARGET VideoPlayer
    OUTPUT_SCRIPT vp_deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
    NO_TRANSLATIONS
    NO_COMPILER_RUNTIME)
install(SCRIPT "${vp_deploy_script}")
