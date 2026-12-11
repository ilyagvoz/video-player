# The file types Video Player offers to open, and the installer files that
# register them: the Inno Setup script (Windows) and Info.plist (macOS).
#
# Used two ways:
#   - by cmake/Packaging.cmake, in a Windows or macOS build;
#   - in script mode, on any machine, so the Linux tests can check what the
#     installers will register (tests/packaging/check_file_types.py):
#       cmake -DVP_SOURCE_DIR=<checkout> -DVP_OUT_DIR=<folder> -DVP_VERSION=0.1.0
#             -P cmake/FileTypes.cmake
#
# The app offers itself under "Open with" (Windows) and "Open With" (Finder)
# for these types. It never makes itself the default app for any of them:
# people choose that themselves (Settings > Apps > Default apps on Windows,
# Get Info > Open with > Change All on a Mac).

# Every format the format test plays (tests/formats/generate_clips.py) is
# here, and each of these is one the app plays from a folder too
# (src/playlist/MediaFiles.cpp). MIDI music (.mid .midi .kar .rmi) is here
# too: it holds notes, not sound, and the app plays them with its own
# synthesizer (src/player/MidiStream.h). So is tracker music (.mod .xm .it
# .s3m), which libmpv plays through libopenmpt on both systems.
set(VP_VIDEO_EXTENSIONS
    3g2 3gp asf avi divx dv f4v flv h264 h265 hevc m2t m2ts m2v m4v mk3d mkv
    mov mp4 mpe mpeg mpg mts mxf ogm ogv qt rm rmvb ts vob webm wmv y4m)
set(VP_AUDIO_EXTENSIONS
    aac ac3 aif aifc aiff alac amr ape au caf dff dsf dts eac3 flac iamf m4a m4b mka mp2
    mp3 mpa oga ogg opus ra spx tta voc w64 wav weba wma wv
    mid midi kar rmi
    mod xm it s3m)

# Writes the Inno Setup script for this version to <out_file>.
function(vp_write_iss out_file source_dir version)
    set(PROJECT_VERSION "${version}")
    set(VP_ISS_FILE_TYPES "")
    foreach(ext IN LISTS VP_VIDEO_EXTENSIONS VP_AUDIO_EXTENSIONS)
        # The ProgID offers itself for the type ("Open with"); the
        # Applications key and the Capabilities list it for Default apps.
        # None of these writes the type's own default value, so the app
        # that opens it on a double-click stays the same.
        string(APPEND VP_ISS_FILE_TYPES
            "Root: HKA; Subkey: \"Software\\Classes\\.${ext}\\OpenWithProgids\"; ValueType: string; ValueName: \"VideoPlayer.media\"; ValueData: \"\"; Flags: uninsdeletevalue; Tasks: openwith\n"
            "Root: HKA; Subkey: \"Software\\Classes\\Applications\\VideoPlayer.exe\\SupportedTypes\"; ValueType: string; ValueName: \".${ext}\"; ValueData: \"\"; Tasks: openwith\n"
            "Root: HKA; Subkey: \"Software\\VideoPlayer.App\\Capabilities\\FileAssociations\"; ValueType: string; ValueName: \".${ext}\"; ValueData: \"VideoPlayer.media\"; Tasks: openwith\n")
    endforeach()
    set(VP_ISS_ICON "${source_dir}/resources/icons/app/icon.ico")
    if(EXISTS "${VP_ISS_ICON}")
        set(VP_ISS_SETUP_ICON "SetupIconFile=${VP_ISS_ICON}")
    else()
        set(VP_ISS_SETUP_ICON "; (no resources/icons/app/icon.ico yet: default setup icon)")
    endif()
    configure_file("${source_dir}/packaging/windows/VideoPlayer.iss.in" "${out_file}" @ONLY)
endfunction()

# Writes Info.plist's template to <out_file>: the @VARS@ filled in, the
# ${MACOSX_BUNDLE_*} ones left for CMake to fill when it writes the bundle.
function(vp_write_info_plist out_file source_dir min_macos)
    set(VP_MIN_MACOS "${min_macos}")
    set(VP_PLIST_EXTENSIONS "")
    foreach(ext IN LISTS VP_VIDEO_EXTENSIONS VP_AUDIO_EXTENSIONS)
        string(APPEND VP_PLIST_EXTENSIONS "                <string>${ext}</string>\n")
    endforeach()
    string(STRIP "${VP_PLIST_EXTENSIONS}" VP_PLIST_EXTENSIONS)
    configure_file("${source_dir}/packaging/macos/Info.plist.in" "${out_file}" @ONLY)
endfunction()

# Script mode (cmake -P): write both, for the Linux tests.
if(CMAKE_SCRIPT_MODE_FILE AND CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    if(NOT VP_SOURCE_DIR OR NOT VP_OUT_DIR)
        message(FATAL_ERROR "Pass -DVP_SOURCE_DIR=<checkout> -DVP_OUT_DIR=<folder>")
    endif()
    if(NOT VP_VERSION)
        set(VP_VERSION "0.0.0")
    endif()
    vp_write_iss("${VP_OUT_DIR}/VideoPlayer.iss" "${VP_SOURCE_DIR}" "${VP_VERSION}")
    vp_write_info_plist("${VP_OUT_DIR}/Info.plist.in" "${VP_SOURCE_DIR}" "13.0")
endif()
