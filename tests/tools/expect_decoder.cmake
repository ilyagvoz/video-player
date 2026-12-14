# ctest app_hevc_decodes: runs the app on one clip (--exit-on-end) and checks
# that it played the clip to the end (exit code 0) and logged which video
# decoder did it ("[player] video decoder: software" or "... hardware (NAME)",
# src/player/MpvPlayer.cpp).
#
#   cmake -DAPP=<VideoPlayer> -DCLIP=<file> -DSETTINGS=<folder> [-DLAUNCHER=<with-xvfb.sh>]
#         -P expect_decoder.cmake
#
# SETTINGS: the app keeps its settings there (VP_SETTINGS_DIR), never where
# the person's own copy keeps them; emptied first.
# LAUNCHER, when set, starts the app on a virtual display of its own
# (tests/tools/with-xvfb.sh, VP_TEST_OWN_DISPLAY).

if(NOT APP OR NOT CLIP OR NOT SETTINGS)
    message(FATAL_ERROR "usage: cmake -DAPP=<app> -DCLIP=<file> -DSETTINGS=<folder> [-DLAUNCHER=<launcher>] -P expect_decoder.cmake")
endif()

file(REMOVE_RECURSE "${SETTINGS}")
set(ENV{VP_SETTINGS_DIR} "${SETTINGS}")

# Qt on Windows and macOS can send the app's messages elsewhere than stderr.
set(ENV{QT_FORCE_STDERR_LOGGING} 1)
# The system's media keys and panel stay with the person's own player
# (src/main.cpp).
set(ENV{VP_NO_SYSTEM_MEDIA_KEYS} 1)

set(cmd ${APP} --exit-on-end --mpv-option ao=null "${CLIP}")
if(LAUNCHER)
    list(PREPEND cmd "${LAUNCHER}")
endif()
execute_process(COMMAND ${cmd}
                RESULT_VARIABLE rc
                OUTPUT_VARIABLE out
                ERROR_VARIABLE err
                TIMEOUT 90)
set(log "${out}${err}")
message("${log}")

get_filename_component(name "${CLIP}" NAME)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "FAIL: the app did not play ${name} to the end (exit: ${rc})")
endif()
if(NOT log MATCHES "Playing 1/1: [^\n]*${name}")
    message(FATAL_ERROR "FAIL: the app's log does not say it played ${name}")
endif()
if(NOT log MATCHES "\\[player\\] video decoder: (software|hardware \\([A-Za-z0-9_-]+\\))")
    message(FATAL_ERROR "FAIL: the app's log does not say which video decoder played ${name}")
endif()
message("PASS: ${name} played to the end; video decoder: ${CMAKE_MATCH_1}")
