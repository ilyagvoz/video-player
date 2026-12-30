find_package(Qt6 REQUIRED COMPONENTS Test)

# On Windows, <windows.h> turns some everyday words into macros, and the
# tests see it through Qt's OpenGL headers (qopengl.h, behind QOpenGLWidget
# and the player's video widget) or include it themselves (tst_playback):
#   near, far   empty words (every Windows compiler)
#   interface   `struct` (every Windows compiler: the Wine build too)
#   small       `char` (Microsoft's SDK, rpcndr.h: the owner's MSVC build
#               only; llvm-mingw, and so the Wine build, leaves it out)
# A test that names a variable with one of them builds on Linux and macOS
# but not on Windows, where the owner's PC build
# (scripts/local/build-windows.ps1) builds every test before it makes the
# installer: it stopped there once (tst_window, `near`, "expected
# unqualified-id"). Elsewhere the tests get the same macros, so Linux CI
# fails such a name at once. The app's own code (src/) is built without
# them: files there that leave <windows.h> out on purpose may use these
# names (WindowSizing.cpp does).
if(NOT WIN32)
    add_compile_definitions(near= far= interface=struct small=char)
endif()

# Sample media used by the tests (a few KB each, generated with ffmpeg; see
# tests/data/README.md).
set(VP_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/data")
# The Windows test build made on Linux (scripts/wine/build-and-test.sh) runs
# its tests under Wine, where the source folder (/home/...) is on drive Z:.
# A path with no drive letter comes back from Qt as Z:/home/..., so tests that
# compare names would differ for Wine's sake; the Wine script sets "Z:" here.
# Empty (the default) everywhere else: real Windows paths have their drive.
set(VP_TEST_DATA_DRIVE "" CACHE STRING "Drive put before the test data path (Z: under Wine)")
if(VP_TEST_DATA_DRIVE)
    set(VP_TEST_DATA_DIR "${VP_TEST_DATA_DRIVE}${VP_TEST_DATA_DIR}")
endif()

# Linux CI: each test that opens a window runs on a virtual display of its
# own (tests/tools/with-xvfb.sh), so `ctest -j` can run them side by side.
# Off by default: then run ctest under one `xvfb-run` (or on a desktop) as
# before. The tests themselves are the same either way.
option(VP_TEST_OWN_DISPLAY "Give each window test its own Xvfb display (Linux)" OFF)
set(VP_DISPLAY_LAUNCHER "")
if(VP_TEST_OWN_DISPLAY)
    set(VP_DISPLAY_LAUNCHER "${CMAKE_CURRENT_SOURCE_DIR}/tools/with-xvfb.sh")
endif()
# Linux CI: the longest window tests (mostly real-time waits for timers and
# playback) run as this many processes each, every one taking a share of the
# test functions of about the same seconds (tests/tools/qtest-shard.sh,
# tests/shard-seconds.txt), so together they still run every function.
# 1 (the default) runs each as one process.
set(VP_TEST_SHARDS 1 CACHE STRING "Processes per long window test (ctest -j)")
# The timing tests at the end of the run (vp_quiet_tests, below) run in
# shares too, so that their part, with most of the machine idle, ends
# sooner: tst_seek, the longest of them (about 40 s of functions alone),
# in five; tst_seek_keys_without_system (about 11 s) in two. In three and
# one, its shares took 12-16 s there on 16 December 2026, and
# tst_seek_keys_without_system 11-14 s, and the rest of the run waited for
# them. tst_launch stays one test (below).
#
# tst_window, the longest busy test (about 356 s of functions beside the
# others on CI, 117-160 s a share in three), runs in five. In three, one of
# its shares was the last busy test to end on CI (160 s on the slower
# runners, AMD EPYC 7763, against the others' 132-136 s; 127 s against
# 109-116 s on the faster ones), and the timing tests at the end waited for
# it with most of the machine idle: here, 10-14 s with one or two window
# shares left and the 4 cores 10-40 % busy. In five they took 64-77 s
# each here and ended with the other busy tests: the tests took 137-138 s
# here against 150-169 s, the same CPU time (18 December 2026). So does
# tst_window_size since 22 December 2026: in three, with less for the other
# tests to do, its shares were the last to end again (146-199 s of a 217 s
# run on 3 cores here).
#
# tst_vanished_files runs in VP_TEST_SHARDS (three) since 23 December 2026:
# with the tests of a film that waits for its disk it took 99 s in one
# process on CI (run 51244782421), started behind the longer tests, and was
# the last busy test to end, 7 s after the next one.
if(VP_TEST_SHARDS GREATER 1)
    set(vp_seek_shards 5)
    if(VP_TEST_SHARDS GREATER 5)
        set(vp_seek_shards ${VP_TEST_SHARDS})
    endif()
    set(vp_window_shards 5)
    if(VP_TEST_SHARDS GREATER 5)
        set(vp_window_shards ${VP_TEST_SHARDS})
    endif()
    set(vp_quiet_pair_shards 2)
else()
    set(vp_seek_shards 1)
    set(vp_window_shards 1)
    set(vp_quiet_pair_shards 1)
endif()
# The height of the window of tst_window, tst_seek, tst_access and the others
# named below, on displays of their own (VP_TEST_OWN_DISPLAY), at its usual
# width: ShortWindow.h.
set(VP_TEST_WINDOW_HEIGHT 200 CACHE STRING "Test window height on own displays (0: usual size)")

# A stand-in for a network share whose server went silent: from a given
# byte on, reads of one file wait (tools/silent_drive.cpp). Loaded with
# LD_PRELOAD by the tests of closing while such a read waits, so Linux only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(vp_silent_drive MODULE tools/silent_drive.cpp)
    target_link_libraries(vp_silent_drive PRIVATE ${CMAKE_DL_LIBS})
    # The stand-in itself: a waiting look goes on once the "server answers
    # again" file exists, also when that file lies in the folder whose
    # looks wait (it crashed there once). Well under 1 s.
    add_executable(silent_release_probe tools/silent_release_probe.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(silent_release_probe PRIVATE Threads::Threads)
    add_dependencies(silent_release_probe vp_silent_drive)
    add_test(NAME silent_drive_release_in_looks
             COMMAND $<TARGET_FILE:silent_release_probe> "${CMAKE_CURRENT_BINARY_DIR}/silent-release-probe")
    set_tests_properties(silent_drive_release_in_looks PROPERTIES TIMEOUT 30
        ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:vp_silent_drive>")

    # Brings about, each time, the moment at which mpv 0.37's own log file
    # stops the app for good (tools/mpv_log_race.cpp; app_mpv_log_race).
    add_library(vp_mpv_log_race MODULE tools/mpv_log_race.cpp)
    target_link_libraries(vp_mpv_log_race PRIVATE ${CMAKE_DL_LIBS})
endif()

# A crash report that shows the thread that crashed (tests/CrashReport.cpp):
# linked into every Qt Test program on Linux. On a crash in any thread it
# prints that thread's own stack from inside it, then, where gdb is
# installed, stops the whole program and has gdb print every thread. Qt's own
# report starts gdb while the other threads run on, so it could show where
# the main thread had got to instead. Nothing runs until a test crashes.
set(VP_CRASH_REPORT "")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(vp_crash_report OBJECT CrashReport.cpp)
    set(VP_CRASH_REPORT vp_crash_report)
endif()

# Qt Test's QTEST_FUNCTION_TIMEOUT for the tests of vp_add_test: 120 s.
# Qt 6.5 and later stop a test function that hangs after that long, with a
# report naming it. Qt 6.4.2 (Ubuntu 24.04: CI and scripts/local/linux.sh)
# starts its watchdog's clock at the first test function and starts it again
# only if the watchdog's thread wakes in the gap between one function's end
# and the next one's start, microseconds long, which it mostly misses
# (WatchDog::run in qtestcase.cpp): there the limit counts much of the
# process, often all of it. Measured with Qt 6.4.2 here (18 December 2026):
# functions of 0.3 s under a 2 s limit were stopped at 2 s in 2 of 3 runs on
# an idle machine, 1 of 6 with every core busy. With 60 s, the ten
# tst_player shares (45-65 s each under ctest on CI, 18 December 2026) ran
# up to the limit, and tst_black_bars (39-47 s) came within 13 s of it: a
# slow runner could stop one with every test passing. 120 s leaves them
# 55 s or more. A test that hangs on CI is still stopped and named inside
# the job: by Qt at most 2 minutes after that function starts, or by
# ctest's --stop-time at 4 min 40 s (.github/workflows/ci.yml).
set(VP_QTEST_FUNCTION_TIMEOUT 120000)

# vp_add_test(name [HOOKS]): HOOKS links vp_core_test_hooks in place of
# vp_core, for a test that uses MpvPlayer's test-only hooks (src/CMakeLists.txt).
function(vp_add_test name)
    # WINDOW: it shows the app's window. A Mac's offscreen platform paints
    # it; on Linux Qt 6.4's crashes painting the video's OpenGL widget, so
    # there it gets a display, as the window tests do.
    cmake_parse_arguments(PARSE_ARGV 1 arg "HOOKS;WINDOW" "" "")
    if(arg_HOOKS)
        set(core vp_core_test_hooks)
    else()
        set(core vp_core)
    endif()
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE ${core} Qt6::Test ${VP_CRASH_REPORT})
    target_compile_definitions(${name} PRIVATE VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}")
    # GUI-less tests: no display needed on CI machines. A test function that
    # hangs is stopped after VP_QTEST_FUNCTION_TIMEOUT (above) with a report
    # naming it.
    # tst_player (about 140 s one function after another here, 145-185 s
    # on CI beside the other tests, mostly real-time waits for playback)
    # runs as several processes, as the long window tests do below. Five
    # at least: Qt 6.4.2's watchdog caps each process at
    # QTEST_FUNCTION_TIMEOUT (then 60 s) in all, not per function (see the
    # window tests below). In three, CI's shares took 52-64 s on 14
    # December 2026 and one was stopped at 60 s; four would be 46-50 s
    # beside a full run here. In five they took 37-40 s there (27-29 s
    # alone), but with 121 functions (29-32 s alone) one of CI's shares
    # took 60.7 s on 14 December 2026 (#392), the shares holding the
    # real-time waits for growing files slowing most beside the other
    # tests. Six at least then; seven since the tests of playback waiting
    # at a download's edge (14 December 2026, real time there, about 23 s
    # more, their rows side by side), which took the six to 42 s each
    # alone. Eight since the steady download's next stop and the stop as a
    # download comes whole near its end (15 December 2026, about 10 s more:
    # the slowest of seven was at 44 s here). Nine since a Matroska
    # download is read a whole cluster at a time (15 December 2026: about
    # 28 s more, a test of its own and up to 3 s at the end of a
    # just-written cut film in six others), which would take each of eight
    # to about 45 s by tests/shard-seconds.txt; nine took 20-40 s beside a
    # full run here. Ten since raw TrueHD and MLP are counted (18 December
    # 2026, about 6 s more): with all 200 functions timed again, CI's nine
    # shares took 41-60 s, the slowest 0.4 s short of the 60 s cap, and
    # one had been stopped at it before they were timed again. The limit is
    # 120 s since 18 December 2026 (VP_QTEST_FUNCTION_TIMEOUT, above), so
    # the count of shares is now about the run's length, not the cap.
    # A new function counts as the program's average until
    # tests/shard-seconds.txt has its time. The shares start
    # first (their COST, below vp_test_seconds), and three long-radio
    # functions count by their time beside the other tests
    # (tests/shard-seconds-busy.txt).
    if(VP_TEST_SHARDS GREATER 1 AND name STREQUAL "tst_player")
        set(shards 10)
        if(VP_TEST_SHARDS GREATER 10)
            set(shards ${VP_TEST_SHARDS})
        endif()
        foreach(i RANGE 1 ${shards})
            set(test "${name}_${i}of${shards}")
            add_test(NAME ${test}
                     COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tools/qtest-shard.sh"
                             ${i} ${shards} $<TARGET_FILE:${name}>)
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT}"
                TIMEOUT 300 COST 100)
        endforeach()
    elseif(VP_TEST_SHARDS GREATER 1 AND name STREQUAL "tst_playlist")
        # tst_playlist is one of the quiet tests at the end of the run
        # (vp_quiet_tests, below), and it was the longest of them: 11-22 s
        # on CI, with its 126 functions one after another, mostly its own
        # CPU, while tst_seek's shares (12-13 s) and tst_launch (10 s) were
        # done and the rest of the machine idle. As VP_TEST_SHARDS processes
        # (no display: offscreen) it ends with them, and every function
        # still runs in one share (tests/shard-seconds.txt evens them out).
        foreach(i RANGE 1 ${VP_TEST_SHARDS})
            set(test "${name}_${i}of${VP_TEST_SHARDS}")
            add_test(NAME ${test}
                     COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tools/qtest-shard.sh"
                             ${i} ${VP_TEST_SHARDS} $<TARGET_FILE:${name}>)
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT}"
                TIMEOUT 300)
        endforeach()
    elseif(arg_WINDOW AND NOT APPLE)
        add_test(NAME ${name} COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:${name}>)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT}" TIMEOUT 300)
    else()
        # tst_player in one process (a Mac, a PC: no shares there) took
        # 539 s on the owner's PC (19 December 2026): 900 s for it. A
        # function that hangs is still stopped by Qt, at
        # VP_QTEST_FUNCTION_TIMEOUT.
        set(timeout 300)
        if(name STREQUAL "tst_player")
            set(timeout 900)
        endif()
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT}"
            TIMEOUT ${timeout})
    endif()
    vp_copy_mpv_runtime(${name})
    vp_copy_soundfont(${name})
endfunction()

vp_add_test(tst_player HOOKS)   # MpvPlayer against real files, headless
vp_add_test(tst_playlist)
vp_add_test(tst_playback)   # decoder fallback and drawing-mode choices, no media needed
vp_add_test(tst_sizing)     # window-size rules (docs/sizing.md), no display or media needed
vp_add_test(tst_black_bars) # Fit's trim of bars burnt into the picture: the rules on made-up frames, then real clips, headless
# SlowDrive.h's stand-in for a slow drive, compiled once for the six test
# programs that it is linked into.
add_library(vp_slow_drive OBJECT EXCLUDE_FROM_ALL SlowDrive.cpp)
target_link_libraries(vp_slow_drive PRIVATE Qt6::Core)
# Its drive that can't keep up with the closer look at a clip (SlowDrive.h:
# calls that mpv's reach only if the program exports them). Linux only: the
# test that uses it is built nowhere else.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(tst_black_bars PRIVATE $<TARGET_OBJECTS:vp_slow_drive>)
    set_target_properties(tst_black_bars PROPERTIES ENABLE_EXPORTS ON)
    target_link_libraries(tst_black_bars PRIVATE ${CMAKE_DL_LIBS})
endif()
vp_add_test(tst_container_crop)   # crop flags in MP4/QuickTime and Matroska containers, no display or libmpv
vp_add_test(tst_vr_view)   # VR videos: which are, how laid out, the flat view's size and filter; no display or libmpv
vp_add_test(tst_matroska_start)   # Matroska files that mpv would start late, no display or libmpv
vp_add_test(tst_iamf_mix)   # IAMF surround sound joined from its sub-streams: layouts, tracks, the samples; no display or libmpv
vp_add_test(tst_ambisonic_sound)   # sound that turns with the view: what is changed in a file's header, the mix to stereo; no display or libmpv
vp_add_test(tst_ts_joins)   # MPEG-TS joined from pieces whose clocks start again, no display or libmpv
vp_add_test(tst_single_instance)   # a later start hands its files to the running app
vp_add_test(tst_startup_trace)   # copies of the app writing the start-up timing log at once keep every line
vp_add_test(tst_keep_awake HOOKS) # the screen stays on while a video plays (src/power/KeepAwake.h)
vp_add_test(tst_cloud_files WINDOW)   # files in iCloud but not on this Mac: the app's window (no display on a Mac)
target_link_libraries(tst_cloud_files PRIVATE vp_ui vp_core)
vp_add_test(tst_open_size WINDOW)   # the window opens at its first video's fitted size (no display on a Mac)
target_link_libraries(tst_open_size PRIVATE vp_ui vp_core)
vp_add_test(tst_no_opengl)   # no OpenGL for the picture: the window says so, files still play (offscreen everywhere, no display)
target_link_libraries(tst_no_opengl PRIVATE vp_ui vp_core)
# The system's media keys and panel (src/ui/MediaKeys.h): the shared rules on
# a stand-in; on Windows the System Media Transport Controls of a real window
# (so not offscreen), on a Mac Now Playing, on Linux MPRIS on a session bus
# of its own (tst_media_keys_dbus).
if(WIN32)
    vp_add_test(tst_media_keys WINDOW)
else()
    vp_add_test(tst_media_keys)
endif()
target_link_libraries(tst_media_keys PRIVATE vp_ui vp_core)
if(NOT WIN32 AND NOT APPLE AND TARGET Qt6::DBus)
    find_program(VP_DBUS_RUN_SESSION dbus-run-session)
    if(VP_DBUS_RUN_SESSION)
        add_test(NAME tst_media_keys_dbus
                 COMMAND ${VP_DBUS_RUN_SESSION} -- $<TARGET_FILE:tst_media_keys>
                         noSessionBusLeavesDBusAlone theSystemsControlsShowWhatPlays)
        set_tests_properties(tst_media_keys_dbus PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT};VP_DBUS_TEST=1"
            TIMEOUT 120)
    endif()
endif()
if(APPLE)
    target_link_libraries(tst_keep_awake PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(NOT WIN32 AND TARGET Qt6::DBus)
    # Linux: the request to the desktop's screen saver, against a stand-in on
    # a session bus of the test's own (dbus-run-session), never the
    # desktop's own bus. VP_DBUS_TEST turns those test functions on.
    target_link_libraries(tst_keep_awake PRIVATE Qt6::DBus)
    target_compile_definitions(tst_keep_awake PRIVATE VP_HAVE_QTDBUS)
    find_program(VP_DBUS_RUN_SESSION dbus-run-session)
    if(VP_DBUS_RUN_SESSION)
        add_test(NAME tst_keep_awake_dbus
                 COMMAND ${VP_DBUS_RUN_SESSION} -- $<TARGET_FILE:tst_keep_awake>
                         dbusAsksTheScreenSaver dbusWithoutScreenSaverIsHarmless)
        set_tests_properties(tst_keep_awake_dbus PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=${VP_QTEST_FUNCTION_TIMEOUT};VP_DBUS_TEST=1"
            TIMEOUT 120)
    endif()
endif()

# The app's Windows manifest (resources/windows/VideoPlayer.manifest): the
# built VideoPlayer.exe and this program carry it, and Windows takes it (its
# real version, a layered child window). Windows only: the owner's PC and
# the Wine build (scripts/wine/check-wine.py).
if(WIN32)
    add_executable(tst_manifest tst_manifest.cpp)
    target_link_libraries(tst_manifest PRIVATE Qt6::Core Qt6::Test user32)
    add_dependencies(tst_manifest VideoPlayer)
    add_test(NAME tst_manifest COMMAND tst_manifest)
    set_tests_properties(tst_manifest PROPERTIES TIMEOUT 60)
endif()

# What the Windows installer and the macOS Info.plist register for opening
# files ("Open with", no takeover of defaults, uninstall cleanup), checked on
# any machine: tests/packaging/check_file_types.py.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME installer_file_types
             COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/packaging/check_file_types.py"
                     --cmake "${CMAKE_COMMAND}" --work "${CMAKE_CURRENT_BINARY_DIR}/file-types")
    set_tests_properties(installer_file_types PROPERTIES TIMEOUT 60)
    # The Mac app's self-containment check (packaging/macos/check-bundle-libs.py)
    # on Mach-O files written by the test: fails on a library outside the
    # app, a missing one, an rpath outside, a library copied twice. Not on
    # Windows (the owner's PC run): its stand-in for Apple's install_name_tool
    # is a shell script, and it runs bash -n on the Mac scripts, neither of
    # which Windows can start. Linux CI and the Mac run it.
    if(NOT WIN32)
        add_test(NAME mac_bundle_libs
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/check_bundle_libs_test.py")
        set_tests_properties(mac_bundle_libs PROPERTIES TIMEOUT 60)
        # The Mac smoke test's check of Finder's Open With list
        # (packaging/macos/open-with-test.py), with stand-ins for osascript
        # and lsregister: passes, fails and says "not tested" when it should.
        add_test(NAME mac_open_with_list
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/open_with_test_test.py")
        set_tests_properties(mac_open_with_list PROPERTIES TIMEOUT 60)
    endif()
    # The Windows manifest's text, on any machine: XML that reads, the
    # Windows versions, nothing that Qt or the linker sets. A manifest that
    # Windows can't read stops the app from starting at all, so this fails
    # on Linux CI before any Windows build.
    add_test(NAME windows_manifest_text
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows_manifest_test.py")
    set_tests_properties(windows_manifest_text PROPERTIES TIMEOUT 60)
    # The Windows scripts' Path/PATH merge (Merge-DuplicateEnvironmentNames
    # in smoke-test.ps1 and build-windows.ps1): the same in both, and the
    # merged Path starts with the copy Windows gives programs. Text only.
    add_test(NAME windows_env_merge
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/check_env_merge.py")
    set_tests_properties(windows_env_merge PROPERTIES TIMEOUT 60)
    # Two guards of the Mac build script (scripts/local/build-macos.sh), run
    # under bash with stand-ins for the Mac's tools: the restart out of
    # Rosetta (once, options intact, never on an Intel Mac), and the FFmpeg
    # source checked by SHA-256 before any Homebrew install. Not on Windows:
    # its stand-ins are shell scripts for a Mac (where Git's bash is on the
    # PATH, it would try them there).
    if(NOT WIN32)
        add_test(NAME mac_build_script_guards
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/build_macos_guards_test.py")
        set_tests_properties(mac_build_script_guards PROPERTIES TIMEOUT 60)
        # The pins of Video Player's own Windows libmpv
        # (packaging/windows/build-libmpv.sh, built by hand on Linux, never
        # in CI): every pin resolves, a Mac version bump without its commit
        # stops that script, and the getter's own-engine pin is whole.
        add_test(NAME windows_engine_pins
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows_engine_pins_test.py")
        set_tests_properties(windows_engine_pins PROPERTIES TIMEOUT 60)
    endif()
    # Every FAIL line of the local build summaries (build-macos.sh,
    # build-windows.ps1) carries "why:" lines from the failed step's own
    # output: the Mac script's code run under bash (also as bash 3.2, and
    # with each awk found), the PC script by reading.
    add_test(NAME local_build_failure_causes
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/failure_causes_test.py")
    # About 13 s, mostly the guarded script's own waits (a 5 s hold among
    # them), with little CPU: started among the first, so it doesn't end
    # after the window tests.
    set_tests_properties(local_build_failure_causes PROPERTIES TIMEOUT 60 COST 100)
    # The PC check kit's script (kept outside this repository) cuts its summary
    # lines with build-windows.ps1's Limit-CauseLine, never inside a letter:
    # here the twin that checks it, on build-windows.ps1 and made-up old and
    # fixed cuts; give it --kit <the kit's script or zip> before a kit build.
    add_test(NAME pc_kit_line_cut
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/kit_line_cut_test.py")
    set_tests_properties(pc_kit_line_cut PROPERTIES TIMEOUT 60)
    # The PC check's Explorer step (packaging/windows/explorer-open-check.ps1:
    # five selected files opened with Windows' own Open) decides from the
    # app's timing log: its own C#, compiled here (as C# 5, by Mono's mcs or
    # PowerShell 7), on made-up logs and on logs recorded from the real app
    # (tests/packaging/data/explorer-open). Skipped (77) with no compiler,
    # except on CI. About 5 s, most of it the compile.
    add_test(NAME pc_kit_explorer_open
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/explorer_open_test.py")
    set_tests_properties(pc_kit_explorer_open PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
    # A test that didn't run on the owner's Mac shows in the Mac summary as
    # "not tested", under its step, never as a pass: the script's own code,
    # under bash (also as bash 3.2) and each awk found, on ctest's own log.
    add_test(NAME local_build_not_tested
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/not_tested_summary_test.py")
    set_tests_properties(local_build_not_tested PROPERTIES TIMEOUT 60)
    # The PC build's ctest step passes when its only failures are those of
    # tests/known-failures-windows.txt (plain main has them on the owner's PC
    # too), so that the installer is still made; any other failure stops it.
    # The Mac build's ctest step does the same with
    # tests/known-failures-macos.txt. scripts/local/known-failures.py on a
    # real ctest's logs, the PC script's own step under PowerShell 7 (on CI;
    # skipped elsewhere without it), and the Mac script's own step under
    # bash and as bash 3.2. About 6 s.
    add_test(NAME local_build_known_failures
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/known_failures_test.py"
                     "${CMAKE_COMMAND}" "${CMAKE_CTEST_COMMAND}" "${CMAKE_GENERATOR}" "${CMAKE_MAKE_PROGRAM}")
    set_tests_properties(local_build_known_failures PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    # The PC build replaces the installed player only on a yes: its question,
    # cut out of build-windows.ps1, under PowerShell (pwsh, on CI; Windows
    # PowerShell on the PC; skipped elsewhere without it), with a stand-in
    # Read-Host giving nothing, as Windows PowerShell 5.1's did with no input
    # on the PC's 0.5.0 check, and other answers. A few seconds.
    add_test(NAME local_build_replace_question
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/pc_replace_question_test.py")
    set_tests_properties(local_build_replace_question PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
    # ... and never installs over an open Video Player (Setup would close
    # it): build-windows.ps1's own smoke test, its put-off run and its
    # -Install, cut out and run under PowerShell as above, with stand-ins
    # for the running programs, the smoke test and the installer; Setup is
    # told to close nothing, and stopping for a player opened as it starts
    # is said, not a failure; the wait for the player at the end; a leftover
    # player from the build's folders. Plus smoke-test.ps1's own install
    # step over the copy. Twenty-seven cases, four at a time, a few seconds.
    add_test(NAME local_build_open_player
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/pc_open_player_test.py")
    set_tests_properties(local_build_open_player PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
    # The local build's summary ends on the clipboard and in a file beside
    # the log, also when the run stops early (Ctrl+C, a stop, an error): the
    # Mac script's own code under bash (also as bash 3.2) with stand-ins for
    # pbcopy and pbpaste, and the PC script's summary under PowerShell 7
    # (on CI; skipped elsewhere without it) with stand-in clipboards. Not on
    # Windows: the stand-ins start by their #! line. About 30 s without
    # PowerShell, 70-80 s on CI with it, most of it waits (a stand-in pbcopy
    # that never answers, PowerShell starting), with little CPU: started
    # among the first.
    if(NOT WIN32)
        add_test(NAME local_build_summary_copy
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/summary_copy_test.py")
        set_tests_properties(local_build_summary_copy PROPERTIES TIMEOUT 150 COST 100)
    endif()
    # The Windows checks under Wine (scripts/wine/check-wine.py and
    # check-upgrade.py) log a FAIL when a resize or activate by xdotool's
    # --sync didn't happen (xdotool gives up after 15 s and returns success):
    # their own helpers, run with stand-in xdotool and xwininfo. Not on
    # Windows: the stand-ins start by their #! line. About 20 s, almost all
    # of it waits, with little CPU: started among the first, so it doesn't end
    # after the window tests.
    if(NOT WIN32)
        add_test(NAME wine_checks_sync_give_up
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/wine_sync_checks_test.py")
        set_tests_properties(wine_checks_sync_give_up PROPERTIES TIMEOUT 90 COST 100)
        # The Wine check's play phase plays the sample of every other offered
        # type too (tests/formats/offered_clips.py), each line marked, and
        # fails a clips folder made without them: its play phase with a
        # stand-in for the app. Under a second.
        add_test(NAME wine_checks_offered_types
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/wine_offered_clips_test.py")
        set_tests_properties(wine_checks_offered_types PROPERTIES TIMEOUT 60)
        # Every Wine start after build-and-test.sh (scripts/wine/run.sh,
        # stress.sh, check-upgrade.sh) keeps that script's fonts, with Wine's
        # font list settled on them first, each read in a Wine session of its
        # own: after starts without them Wine can list a few fonts, and the
        # app has grown to many GB, drawn empty boxes or crashed there
        # (scripts/wine/fonts.sh). The scripts read, and run.sh run with
        # stand-ins for wine and wineserver that keep Wine's sessions and
        # font list as Wine 9.0 does. About 3 seconds.
        add_test(NAME wine_runs_keep_fonts
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/wine_fonts_test.py")
        set_tests_properties(wine_runs_keep_fonts PROPERTIES TIMEOUT 60)
        # The Wine check's play phase records the app's sound to a WAV
        # file (ao=pcm) and fails one cut short or silent, as the Linux
        # format check does: its WAV reading and verdict on files written
        # here. Under a second.
        add_test(NAME wine_checks_sound
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/wine_sound_checks_test.py")
        set_tests_properties(wine_checks_sound PROPERTIES TIMEOUT 60)
    endif()
    # The long-playlist soak's verdict (tests/soak/soak.py, run by hand: see
    # tests/soak/README.md): a warm-up that levels off passes; memory, open
    # files or threads that keep rising, or switches that keep slowing, fail.
    add_test(NAME soak_growth_verdict
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/soak/soak_test.py")
    set_tests_properties(soak_growth_verdict PROPERTIES TIMEOUT 60)
    # The 4K check's verdict (tests/formats/measure_decoding.py): a run that
    # could make no clip measured nothing and must not pass.
    add_test(NAME measure_decoding_verdict
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/measure_decoding_test.py")
    set_tests_properties(measure_decoding_verdict PROPERTIES TIMEOUT 60)
    # The VR speed check (tests/formats/measure_vr.py): a run that could
    # make no clip fails as NOT MEASURED; it takes no file but its own; its
    # summary; and a stand-in app is quit, or ended by its process id, and
    # gone when it returns (also one that never answers). About 8 s, mostly
    # waiting.
    add_test(NAME measure_vr_check
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/measure_vr_test.py")
    set_tests_properties(measure_vr_check PROPERTIES TIMEOUT 60)
    # What the comparison of the flat VR view with the one before counts
    # and says (tests/formats/compare_vr_view.py). About 1 s.
    add_test(NAME compare_vr_view_check
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/compare_vr_view_test.py")
    set_tests_properties(compare_vr_view_check PROPERTIES TIMEOUT 60)
    # The verdict of the format check's sound after a skip
    # (tests/formats/skip_sound.py, compare()): a channel gone silent or
    # missing, and 1.2 dB off, fail; a lossy codec's 0.3 dB passes. Under 1 s.
    add_test(NAME skip_sound_verdict
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/skip_sound_test.py")
    set_tests_properties(skip_sound_verdict PROPERTIES TIMEOUT 60)
    # A stuck FFmpeg call can't stall the format check's clip maker
    # (tests/formats/generate_clips.py): it is killed at its time limit,
    # named and tried once more (FFmpeg stood in; POSIX only).
    add_test(NAME generate_clips_stuck_ffmpeg
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/generate_clips_test.py")
    set_tests_properties(generate_clips_stuck_ffmpeg PROPERTIES TIMEOUT 60)
    # The format check's watch on the app (tests/formats/play_clips.py) waits
    # for its player's answer as long as the app runs: an answer 11 s late
    # (mpv's core busy setting up a decoder) still passes a file that played,
    # a player that never answers still fails at the clip's time limit, and
    # a player stuck for 11 s, 4.9 s, twice 3 s or three times 1.5 s (or
    # 11 s on a request it never answers, also when its first answers are
    # slow) that then stops 0.05 s into an
    # audio file fails (the app stood in; it serves mpv's IPC on a Unix socket, so not on
    # Windows). About 70-75 s, almost all of it waits (16 cases at a time,
    # play_clips_test.py BATCH_WATCHES, then 14 cut-song and count cases
    # together, then 30 one at a time): started
    # among the first. In whole ctest runs on 2 cores it took 78-90 s (17
    # December 2026): its limit is 150 s, as a stop for a hang. The 14 cut-song
    # and count cases add about 6 s (74 s alone here against main's 68, 77-80 s
    # with 3 copies and 2 CPU hogs on 2 cores; CI 82.19 s, 17 December 2026).
    if(NOT WIN32)
        add_test(NAME play_clips_slow_answer
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/play_clips_test.py")
        set_tests_properties(play_clips_slow_answer PROPERTIES TIMEOUT 150 COST 100)
    endif()
    # The format check's time limit for its lanes (tests/formats/play_lanes.py
    # --stop-at): lanes whose app hangs are stopped at it, named, and leave no
    # process behind, and lanes that end by themselves aren't called stopped
    # (the app stood in; each lane on its own Xvfb, so Linux only, skipped
    # without Xvfb). About 12 s, almost all of it waiting.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME play_lanes_stop
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/play_lanes_stop_test.py")
        set_tests_properties(play_lanes_stop PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77)
    endif()
    # CI's warning for a long test that ctest starts late, with no COST
    # (tests/tools/late_starts.py, run after the tests): on made-up ctest
    # output it names such a test and its time, and leaves alone the tests
    # with a COST, the timing tests at the end (DEPENDS) and short ones.
    # Under a second.
    add_test(NAME late_starts_check
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/late_starts_test.py")
    set_tests_properties(late_starts_check PROPERTIES TIMEOUT 30)
    # CI's moc (scripts/ci/moc.sh) reads less than the plain one: the same
    # output, so no test function is left out of a program. Under a second.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET Qt6::moc)
        add_test(NAME ci_moc_same_output
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci_moc_test.py" $<TARGET_FILE:Qt6::moc>
                         $<TARGET_PROPERTY:Qt6::Core,INTERFACE_INCLUDE_DIRECTORIES>
                         $<TARGET_PROPERTY:Qt6::Test,INTERFACE_INCLUDE_DIRECTORIES>
                 COMMAND_EXPAND_LISTS)
        set_tests_properties(ci_moc_same_output PROPERTIES TIMEOUT 30)
    endif()
    # And its Qt headers read once (below) hide no missing #include.
    if(VP_QT_HEADERS_ONCE)
        add_test(NAME ci_qt_headers_hide_nothing
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/qt_headers_once_test.py" "${CMAKE_BINARY_DIR}")
        set_tests_properties(ci_qt_headers_hide_nothing PROPERTIES TIMEOUT 30)
    endif()
    # Every file type the app offers (src/playlist/MediaFiles.cpp) has a
    # sample in the format check (tests/formats/offered_clips.py), or is named
    # there as one no free encoder makes: a type added to the Open dialog
    # without a sample fails here, before the format check would miss it.
    add_test(NAME offered_types_have_samples
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/formats/generate_clips.py" --check-offered)
    set_tests_properties(offered_types_have_samples PROPERTIES TIMEOUT 60)
    # A test that didn't run on the owner's PC shows in the PC summary as
    # "not tested", under its step, never as a pass: scripts/local/test-notes.py
    # on ctest's logs (made up, and a real ctest run's), the same lines as the
    # Mac script's awk where it has one, and build-windows.ps1 by reading.
    add_test(NAME local_build_not_tested_pc
             COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/pc_not_tested_summary_test.py"
                     "${CMAKE_COMMAND}" "${CMAKE_CTEST_COMMAND}" "${CMAKE_GENERATOR}" "${CMAKE_MAKE_PROGRAM}")
    set_tests_properties(local_build_not_tested_pc PROPERTIES TIMEOUT 60)
    # The Mac check's Finder-way open (packaging/macos/finder-open-test.sh:
    # open -a, an open-documents Apple Event): the script under bash, also
    # as bash 3.2, with stand-ins for macOS's open and the app. It plays,
    # says "not tested" (never FAIL) when open can't start the app with the
    # run's own settings folder, fails when the file doesn't arrive or play,
    # and leaves no copy of the app running; and the real app's probe start
    # (--notices-path) names that folder and writes no setting. About 18 s,
    # mostly the cases' own time limits, with little CPU: started early.
    # Not on Windows: the stand-ins are shell scripts.
    if(NOT WIN32)
        add_test(NAME mac_finder_open
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/packaging/finder_open_test.py"
                         --app $<TARGET_FILE:VideoPlayer>)
        set_tests_properties(mac_finder_open PROPERTIES TIMEOUT 90 COST 100)
    endif()
    # The display launcher (tests/tools/with-xvfb.sh), with a stand-in Xvfb
    # that fails: it prints Xvfb's own error output, tries the start once
    # more, and stops a hung Xvfb. About 5 s, mostly waiting.
    if(VP_TEST_OWN_DISPLAY)
        add_test(NAME display_launcher_start
                 COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/with_xvfb_start_test.py")
        set_tests_properties(display_launcher_start PROPERTIES TIMEOUT 120)
    endif()
endif()

# backgroundScanGivesTheSameListInBatches expects the window's thread to take
# the first files before the background scan ends. Beside the window tests
# (ctest -j on CI's 2 cores) it once didn't, so it runs without them (see
# vp_quiet_tests at the end of this file).

# The whole app on a short clip: it must play it, quit on its own and exit 0.
# A crash or Qt assert during teardown (exit 134 or similar) fails it. Opens a
# real window, so it is off by default; CI runs it in a Debug build under Xvfb.
if(VP_APP_QUIT_TEST)
    add_test(NAME app_quit_clean
             COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:VideoPlayer> --exit-on-end
                     --mpv-option ao=null --mpv-option gpu-dumb-mode=yes
                     "${VP_TEST_DATA_DIR}/clip_160x90.mp4")
    # Settings of its own (VP_SETTINGS_DIR), never the person's, and the
    # system's media keys left alone (VP_NO_SYSTEM_MEDIA_KEYS).
    # Nothing waits on a drive here, so its quit is the usual one, never the
    # quick exit (src/main.cpp: finish()), which says so.
    set_tests_properties(app_quit_clean PROPERTIES TIMEOUT 120
        ENVIRONMENT "VP_SETTINGS_DIR=${CMAKE_CURRENT_BINARY_DIR}/app-quit-settings;VP_NO_SYSTEM_MEDIA_KEYS=1"
        FAIL_REGULAR_EXPRESSION "Quitting without waiting")

    # The whole app on a dropped folder of one song and other programs'
    # files under the names of sound types (id's .imf music, Java's .SF,
    # PlantUML's .wsd...): it plays the song alone and exits 0
    # (tools/others_files_folder.py). About 2 s.
    if(Python3_Interpreter_FOUND)
        add_test(NAME app_others_files_folder
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${Python3_EXECUTABLE}" -I
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/others_files_folder.py"
                         --app $<TARGET_FILE:VideoPlayer> --song "${VP_TEST_DATA_DIR}/tone.flac"
                         --mpv-option gpu-dumb-mode=yes)
        set_tests_properties(app_others_files_folder PROPERTIES TIMEOUT 120)
    endif()

    # The whole app with mpv's log asked for (--mpv-option log-file=), at the
    # moment mpv 0.37's own log file would stop it for good, which
    # tools/mpv_log_race.cpp brings about each time: it must play its clip
    # and exit 0, with the clip's load and end in the log
    # (src/player/MpvLogFile.h). Linux only (LD_PRELOAD). About 2 s.
    if(Python3_Interpreter_FOUND AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME app_mpv_log_race
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${Python3_EXECUTABLE}" -I
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/mpv_log_race.py"
                         --app $<TARGET_FILE:VideoPlayer> --shim $<TARGET_FILE:vp_mpv_log_race>
                         --file "${VP_TEST_DATA_DIR}/clip_160x90.mp4" --mpv-option gpu-dumb-mode=yes)
        set_tests_properties(app_mpv_log_race PROPERTIES TIMEOUT 120)
    endif()

    # The whole app on a session bus of its own (Linux): unset, as shipped,
    # it takes the media panel's MPRIS name; with VP_NO_SYSTEM_MEDIA_KEYS=1
    # (src/main.cpp) it takes none. About 2 s.
    if(Python3_Interpreter_FOUND AND VP_DBUS_RUN_SESSION AND TARGET Qt6::DBus)
        add_test(NAME app_media_keys_switch
                 COMMAND ${VP_DISPLAY_LAUNCHER} ${VP_DBUS_RUN_SESSION} -- "${Python3_EXECUTABLE}" -I
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/media_keys_switch.py"
                         --app $<TARGET_FILE:VideoPlayer> --file "${VP_TEST_DATA_DIR}/tone.mp3"
                         --mpv-option gpu-dumb-mode=yes)
        set_tests_properties(app_media_keys_switch PROPERTIES TIMEOUT 120)
    endif()

    # The whole app quits at once while it still counts an MP3's length
    # (each frame made slow with VP_TEST_COUNT_PAUSE_US: 23 s in full); with
    # the stop broken, its exit waits ~17 s for the count. The same script
    # runs in the Mac build script's step of the same name; the PC check
    # kit has its twin. About 6 s. (Python 3: found above.)
    if(Python3_Interpreter_FOUND)
        add_test(NAME app_quit_during_count
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${Python3_EXECUTABLE}" -I
                         "${CMAKE_CURRENT_SOURCE_DIR}/tools/quit_during_count.py"
                         --app $<TARGET_FILE:VideoPlayer>
                         --file "${VP_TEST_DATA_DIR}/vbr_noxing.mp3"
                         --work "${CMAKE_CURRENT_BINARY_DIR}/app-quit-during-count"
                         --mpv-option gpu-dumb-mode=yes)
        set_tests_properties(app_quit_during_count PROPERTIES TIMEOUT 120)
    endif()

    # The whole app closes, and quits, at once while its film's reads wait
    # on a network share whose server went silent: a stand-in silent server
    # (tools/silent_drive.cpp, loaded with LD_PRELOAD, so Linux only) never
    # answers again, and the app must still exit within 1 s, exit code 0,
    # with the window's size saved. Before, it waited as long as the share
    # client did (16-57 s on a stand-in share). The third: only the count of
    # an MP3's length is stuck (reads from Qt's thread pool alone wait), and
    # the quit must not wait for it either (~QApplication would). The
    # fourth: only one of the app's looks at a file on the share is stuck
    # (src/player/DiskLooks.h), each kind in turn, one app run each: why a
    # file failed to open, a film's size, whether a file is gone, how the
    # app's streams read it, and what it was started with, before which it
    # must have its window. The quit must end by the quick exit, not run
    # the rest of its teardown beside that look: a kind the app's end
    # doesn't count fails its row. About 3 s each, the fourth about 6 s.
    if(Python3_Interpreter_FOUND AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(vp_silent_app
            ${VP_DISPLAY_LAUNCHER} "${Python3_EXECUTABLE}" -I
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/close_with_drive_silent.py"
            --app $<TARGET_FILE:VideoPlayer> --shim $<TARGET_FILE:vp_silent_drive>
            --mpv-option gpu-dumb-mode=yes)
        foreach(how close quit)
            add_test(NAME app_${how}_with_drive_silent
                     COMMAND ${vp_silent_app} --how ${how} --file "${VP_TEST_DATA_DIR}/clip_30s.mp4"
                             --work "${CMAKE_CURRENT_BINARY_DIR}/app-${how}-with-drive-silent")
        endforeach()
        add_test(NAME app_quit_with_count_stuck
                 COMMAND ${vp_silent_app} --how quit --file "${VP_TEST_DATA_DIR}/vbr_noxing.mp3"
                         --stuck count --silent-after 20000 --silent-thread pooled
                         --work "${CMAKE_CURRENT_BINARY_DIR}/app-quit-with-count-stuck")
        # Its proof is the quick exit's own line (without it the app ends at
        # once anyway, beside the stuck look); 3 s, as its last wait takes
        # 0.5 s of the 1 s of the others (0.57 s in all here, 1.7-2 s on a
        # starved computer). Its six kinds in two tests, each kind in turn,
        # one display each: in one test they took 6.5 s on CI, the last of
        # the run, while the other three quit checks beside it ended after
        # 1-3 s. Two tests end the run about 3 s sooner, and still no more
        # than five app runs are at once on CI's 4 cores, each mostly
        # waiting on its silent share.
        add_test(NAME app_quit_with_look_stuck
                 COMMAND ${vp_silent_app} --how quit --stuck look --limit 3
                         --looks failed,size,gone
                         --size-file "${VP_TEST_DATA_DIR}/clip_30s.mp4"
                         --work "${CMAKE_CURRENT_BINARY_DIR}/app-quit-with-look-stuck")
        add_test(NAME app_quit_with_read_look_stuck
                 COMMAND ${vp_silent_app} --how quit --stuck look --limit 3
                         --looks route,grown,start
                         --size-file "${VP_TEST_DATA_DIR}/clip_30s.mp4"
                         --route-file "${VP_TEST_DATA_DIR}/jpeg_160x90.mjpeg"
                         --grown-file "${VP_TEST_DATA_DIR}/clip_30s_sound.mkv"
                         --work "${CMAKE_CURRENT_BINARY_DIR}/app-quit-with-read-look-stuck")
        set(vp_quit_timing_tests app_close_with_drive_silent app_quit_with_drive_silent
                                 app_quit_with_count_stuck app_quit_with_look_stuck
                                 app_quit_with_read_look_stuck)
        set_tests_properties(${vp_quit_timing_tests} PROPERTIES TIMEOUT 120)
        # They time the app's exit, so they run last, once the busy tests
        # are done (vp_quiet_tests at the end of this file).
    endif()

    # The app's own decoder settings (hwdec, src/player/PlaybackPolicy.h) on
    # a 10-bit HEVC clip, the kind 4K films are: it must play to the end and
    # log which decoder did it. Where no hardware decoder exists (CI machines
    # have no graphics chip) that is mpv's fall back to software. Settings of
    # its own, emptied before each run (no decoder failure remembered).
    add_test(NAME app_hevc_decodes
             COMMAND ${CMAKE_COMMAND} "-DLAUNCHER=${VP_DISPLAY_LAUNCHER}"
                     "-DAPP=$<TARGET_FILE:VideoPlayer>"
                     "-DCLIP=${VP_TEST_DATA_DIR}/hevc10_160x90.mkv"
                     "-DSETTINGS=${CMAKE_CURRENT_BINARY_DIR}/app-hevc-settings"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/expect_decoder.cmake")
    set_tests_properties(app_hevc_decodes PROPERTIES TIMEOUT 120)

    # The sound follows the system's default output while a film plays
    # (headphones plugged in, then out): the whole app against a PulseAudio
    # server of the test's own, judged by which output gets the film's
    # samples and where in the film they come from (docs/sound-output.md).
    # About 8 s, mostly playing. Needs pulseaudio and pulseaudio-utils;
    # without them it reports itself skipped (exit 77).
    if(Python3_Interpreter_FOUND AND NOT WIN32 AND NOT APPLE)
        find_program(VP_PULSEAUDIO_PROGRAM pulseaudio)
        if(NOT VP_PULSEAUDIO_PROGRAM)
            message(STATUS "sound_follows_output: pulseaudio not found, so it is skipped "
                           "(install pulseaudio pulseaudio-utils)")
        endif()
        add_test(NAME sound_follows_output
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${Python3_EXECUTABLE}" -I
                         "${CMAKE_CURRENT_SOURCE_DIR}/sound/sound_follows_output_test.py"
                         --app $<TARGET_FILE:VideoPlayer>
                         --clip "${VP_TEST_DATA_DIR}/chirp_30s.mp4")
        set_tests_properties(sound_follows_output PROPERTIES
            TIMEOUT 120 SKIP_RETURN_CODE 77 COST 50)
    endif()
endif()

# The real window (video, controls, playlist panel, keyboard, drops). Needs a
# display and OpenGL, so it is opt-in: -DVP_UI_TESTS=ON, and on Linux run
# ctest under xvfb-run.
#   tst_window       the window itself (playlist, controls, keyboard)
#   tst_seek         how fast and where the picture follows keys, clicks on
#                    the seek bar and drags (docs/seeking.md)
#   tst_window_size  the window-size rules in the real window: the size is
#                    kept across files and restarts, and Fit leaves no bar
#                    (docs/sizing.md)
#   tst_big_folder   big folders open in order without freezing the window
#   tst_open_files   files from Finder (open events), from later starts of
#                    the app and from the launch itself (src/ui/ExternalOpen)
#   tst_screens      the remembered window and Fit with two monitors, one
#                    unplugged before start or while running (Linux: needs
#                    VP_TEST_OWN_DISPLAY for its two-monitor display)
#   tst_odd_names    files and folders with odd names (accents, Asian
#                    scripts, emoji, # % & ' ; [ ], a path over 260
#                    characters) open, play and list in order from every
#                    way in: dialog, drop, command line, second start
#   tst_mixed_folder a folder of videos, songs, cover art and bad files
#                    plays to its end in a window that keeps its size
#   tst_vanished_files files that go away under a playing list (deleted,
#                    renamed, a folder moved, a drive pulled out while a file
#                    on it plays) are skipped with one note, a run of them in
#                    one step, and the rest of the list plays
#   tst_hdr_colour   HDR video (HLG, HDR10, Dolby Vision 8.4 and 5) shows
#                    natural colour on an ordinary screen, measured in the
#                    window's pixels (tests/data/make_hdr_clips.py)
#   tst_access       every control by keyboard alone and as a screen reader
#                    reads it (Qt's accessibility interface): names, values,
#                    Tab order, Space and Return, the focus ring (about 8 s)
#   tst_launch       the app program itself: files given at launch play in
#                    order; a later start hands its files to the open window
#                    and ends; a crash leaves nothing that blocks a start
#   tst_shipped      the app program as shipped, with its own defaults on
#                    (biggest file first, folder fill, every video fitted):
#                    a folder, one video, a command line; Fit and the kept
#                    size, seen from outside (log, mpv's IPC, X server)
if(VP_UI_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test Widgets)
    foreach(name tst_window tst_window_size tst_big_folder tst_open_files tst_seek tst_screens tst_odd_names tst_access
                 tst_mixed_folder tst_hdr_colour tst_vanished_files)
        add_executable(${name} ${name}.cpp)
        # tst_open_files, tst_seek and tst_window hold back a step of mpv's
        # to force a race of a busy computer (MpvPlayer's test-only hooks,
        # src/CMakeLists.txt).
        if(name MATCHES "^(tst_open_files|tst_seek|tst_window)$")
            set(core vp_core_test_hooks)
        else()
            set(core vp_core)
        endif()
        target_link_libraries(${name} PRIVATE vp_ui ${core} Qt6::Test ${VP_CRASH_REPORT})
        # The app's stylesheet and icons, so the window looks as it does in the app.
        set_target_properties(${name} PROPERTIES AUTORCC ON)
        target_sources(${name} PRIVATE "${PROJECT_SOURCE_DIR}/resources/resources.qrc")
        target_compile_definitions(${name} PRIVATE VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}")
        # QTEST_FUNCTION_TIMEOUT is meant per test function, but Qt 6.4.2
        # (Ubuntu 24.04, the CI machine) seldom restarts its watchdog between
        # functions (VP_QTEST_FUNCTION_TIMEOUT, above), so it caps most of the
        # run: with 20 s, tst_window stops after 21 s in a function that took
        # 1 s. These two run about a
        # minute each, so give them 4 minutes; ctest's TIMEOUT still ends a
        # hung run (on CI, ctest's --stop-time first, inside the job's
        # cap: docs/ci.md).
        # tst_seek too (about 35 s alone): its shares run beside each other,
        # but not beside the busy tests (vp_quiet_tests below).
        # tst_big_folder too (about 57 s alone, 65-75 s beside the others,
        # most of it waiting for a slow drive's stand-in or for playback).
        # tst_seek's shares run in the quiet part of the run, at its end:
        # with its tests of taps during a slow seek (about 35 s alone), two
        # shares took 16 and 21 s there and three 12-15 s (4 cores, ctest
        # -j 16), and the timing tests beside them still passed.
        set(env "QTEST_FUNCTION_TIMEOUT=240000")
        # On displays of their own (Linux CI, scripts/local/linux.sh), the
        # window of the tests that aren't about its size starts shorter, at
        # its usual width: half the pixels for Mesa's software OpenGL to
        # draw, for every frame and every change to the controls
        # (ShortWindow.h). The window-size tests keep their sizes. tst_big_folder,
        # tst_open_files and tst_odd_names since 17 December 2026: 51.5 CPU-s
        # to 37.7 for their five tests on 4 cores here. tst_hdr_colour
        # since 24 December 2026.
        if(VP_TEST_OWN_DISPLAY AND name MATCHES "^(tst_window|tst_seek|tst_access|tst_big_folder|tst_open_files|tst_odd_names|tst_cloud_files)$")
            string(APPEND env ";VP_TEST_WINDOW_HEIGHT=${VP_TEST_WINDOW_HEIGHT}")
        elseif(VP_TEST_OWN_DISPLAY AND name STREQUAL "tst_hdr_colour" AND VP_TEST_WINDOW_HEIGHT GREATER 0)
            # Its picture must stay larger than the clips' 320 x 180.
            string(APPEND env ";VP_TEST_WINDOW_HEIGHT=300")
        endif()
        # The window-size tests make windows as large as the screen, dozens
        # of times. So theirs is 1280 x 800: the shape of the usual test
        # display (1600 x 1000, tools/with-xvfb.sh) with 36 % fewer pixels
        # to draw, so every video still meets the same edge of it. The
        # displays of real computers are below: 1920 x 1080 and 1366 x 768,
        # at their scalings.
        if(VP_TEST_OWN_DISPLAY AND name STREQUAL "tst_window_size")
            string(APPEND env ";VP_XVFB_SCREEN=1280x800x24")
        endif()
        if(VP_TEST_SHARDS GREATER 1 AND name MATCHES "^(tst_window|tst_window_size|tst_seek|tst_big_folder|tst_vanished_files)$")
            set(shards ${VP_TEST_SHARDS})
            if(name STREQUAL "tst_seek")
                set(shards ${vp_seek_shards})
            elseif(name MATCHES "^(tst_window|tst_window_size)$")
                set(shards ${vp_window_shards})
            endif()
            foreach(i RANGE 1 ${shards})
                set(test "${name}_${i}of${shards}")
                add_test(NAME ${test}
                         COMMAND ${VP_DISPLAY_LAUNCHER}
                                 "${CMAKE_CURRENT_SOURCE_DIR}/tools/qtest-shard.sh"
                                 ${i} ${shards} $<TARGET_FILE:${name}>)
                set_tests_properties(${test} PROPERTIES
                    ENVIRONMENT "${env}"
                    TIMEOUT 300 COST 100)
            endforeach()
        else()
            add_test(NAME ${name} COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:${name}>)
            set_tests_properties(${name} PROPERTIES
                ENVIRONMENT "${env}"
                TIMEOUT 300 COST 100)
        endif()
        vp_copy_mpv_runtime(${name})
        vp_copy_soundfont(${name})
    endforeach()

    # tst_access presses Cmd+? as a Mac's keyboard does (MacKey.h).
    if(APPLE)
        target_sources(tst_access PRIVATE MacKey.mm)
        set_source_files_properties(MacKey.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_link_libraries(tst_access PRIVATE "-framework AppKit")
    endif()

    # tst_window's windows open without macOS's zoom (MacWindows.h).
    if(APPLE)
        target_sources(tst_window PRIVATE MacWindows.mm)
        set_source_files_properties(MacWindows.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_link_libraries(tst_window PRIVATE "-framework Foundation")
    endif()

    # tst_big_folder's network drive that is slow to answer (SlowDrive.h),
    # tst_window_size's (Fit still looking for bars when the person
    # resizes), tst_window's (a film's file slow to close as it ends) and
    # tst_vanished_files' (one whose reads fail for a while, and one slow to
    # say that a file changed):
    # the C library's file calls defined in the test program itself, which
    # Qt's and mpv's calls reach only if the program exports them (Linux).
    foreach(name tst_big_folder tst_window_size tst_window tst_vanished_files)
        target_sources(${name} PRIVATE $<TARGET_OBJECTS:vp_slow_drive>)
        if(name STREQUAL "tst_big_folder")
            target_sources(${name} PRIVATE DiskSyncs.cpp)   # the window's syncs to disk (DiskSyncs.h)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set_target_properties(${name} PROPERTIES ENABLE_EXPORTS ON)
            target_link_libraries(${name} PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endforeach()

    # Closing the window while its film's reads wait on a silent network
    # share (tst_closing.cpp): a stand-in silent server, loaded with
    # LD_PRELOAD, so Linux only. About 15 s, mostly playing up to the byte
    # where the reads stop.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(tst_closing tst_closing.cpp $<TARGET_OBJECTS:vp_slow_drive>)
        target_link_libraries(tst_closing PRIVATE vp_ui vp_core Qt6::Test ${CMAKE_DL_LIBS} ${VP_CRASH_REPORT})
        set_target_properties(tst_closing PROPERTIES ENABLE_EXPORTS ON)   # SlowDrive.h
        set_target_properties(tst_closing PROPERTIES AUTORCC ON)
        target_sources(tst_closing PRIVATE "${PROJECT_SOURCE_DIR}/resources/resources.qrc")
        target_compile_definitions(tst_closing PRIVATE VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}")
        add_dependencies(tst_closing vp_silent_drive)
        add_test(NAME tst_closing COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_closing>)
        set_tests_properties(tst_closing PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;LD_PRELOAD=$<TARGET_FILE:vp_silent_drive>"
            TIMEOUT 300 COST 100)
    endif()

    # The window-size rules at display scaling: 125 % and 150 % (common on
    # Windows laptops), 175 %, and 200 % (a Retina Mac), on a 1920 x 1080
    # screen, the panel of most laptops set to 150 % or 175 %. A few cases
    # each: Fit leaves no bar on 2.39:1, 16:9, 4:3 and portrait video, as
    # large as on Windows and macOS, checked on the screen's own pixels (also
    # for phone video turned by its metadata, and at 150 %, where the window manager
    # sizes windows in 2 px steps, for a list of turned, plain and
    # non-square-pixel video: about 11 s more); the fitted size
    # comes back after a restart; and a restart at another scaling keeps the
    # physical size. Under openbox, if installed, so a window manager's
    # resize steps apply as on a Linux desktop (VP_XVFB_WM).
    # Without openbox they still run, on the bare display (with-xvfb.sh says
    # so in the test's output), which checks the same rules without a window
    # manager's resize steps; this line says so in the configure log too.
    if(VP_TEST_OWN_DISPLAY)
        find_program(VP_OPENBOX_PROGRAM openbox)
        if(NOT VP_OPENBOX_PROGRAM)
            message(STATUS "tst_window_size_at_*x: openbox not found, so they run without a window manager (install openbox)")
        endif()
    endif()
    # A Mac runs tst_window whole (no shares: test.sh --full runs window
    # tests one at a time), with real window animations: over 5 minutes.
    if(APPLE AND TARGET tst_window AND NOT VP_TEST_SHARDS GREATER 1)
        set_tests_properties(tst_window PROPERTIES TIMEOUT 900)
    endif()
    # Not on a Mac: Qt's scaling there (QT_SCALE_FACTOR) only stacks on the
    # screen's own 2x, which no Mac display mode does, and the screen's
    # pixels read back aren't the window's then. macOS's own scaling is the
    # screen's, which tst_window_size runs at as it is.
    if(APPLE)
        set(vp_scales "")
    else()
        set(vp_scales 1.25 1.5 1.75 2)
    endif()
    foreach(scale ${vp_scales})
        set(test "tst_window_size_at_${scale}x")
        set(extra "")
        # The controls laid over mpv's own window as Qt draws them, pixel
        # for pixel (about 4 s): at 125 % and 150 % their places fall
        # between two physical pixels.
        if(scale STREQUAL "1.25")
            set(extra controlsOverThePictureLookAsQtDrawsThem)
        endif()
        if(scale STREQUAL "1.5")
            set(extra playlistOfTurnedAndPlainVideo fitAtTheMinimumSizeIsRememberedAcrossRestarts
                      controlsOverThePictureLookAsQtDrawsThem)
        endif()
        if(scale STREQUAL "1.75")
            set(extra fitAtTheMinimumSizeIsRememberedAcrossRestarts)
        endif()
        # At 200 % a fitted phone video's window is the narrowest Fit makes
        # (about 270 px here): the volume pop-up still opens inside it. And
        # the automatic Fit through a playlist (about 9 s): leaving
        # maximised, the window manager may give the window's borders back
        # after it reports the window normal, and a Fit with the maximised
        # frame would leave the window past the screen's edges (WindowSizer
        # waits for the frame; tst_window_size_openbox_1of5 below).
        if(scale STREQUAL "2")
            set(extra fitOnAPhoneVideoKeepsVolumeInReach automaticFitThroughAPlaylist)
        endif()
        add_test(NAME ${test}
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" ${scale}
                         $<TARGET_FILE:tst_window_size>
                         "fitGivesABarFreeWindow:2.39:1 film" "fitGivesABarFreeWindow:4K 16:9, larger than the screen"
                         "fitGivesABarFreeWindow:DVD with tall pixels" "fitGivesABarFreeWindow:portrait phone video"
                         "fitGivesABarFreeWindow:phone video, turned 270 degrees" ${extra}
                         fitIsRememberedAcrossRestarts restoreAtAnotherScalingKeepsPhysicalSize)
        set_tests_properties(${test} PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=openbox;VP_XVFB_SCREEN=1920x1080x24"
            TIMEOUT 120 COST 50)
    endforeach()
    # The 150 % one is the longest (about 20 s, mostly waiting): started
    # among the first, so it doesn't end long after the others.
    if(NOT APPLE)
        set_tests_properties(tst_window_size_at_1.5x PROPERTIES COST 100)
    endif()

    # Leaving maximised for the automatic Fit at 100 % under openbox on a
    # 1920 x 1080 screen, where a 4K video's window spans the screen's
    # height: openbox may report the window normal before it gives back the
    # borders it leaves off a maximised window, and a Fit with the maximised
    # frame put the window past the screen's bottom, where it was shrunk,
    # with a bar (2 runs in 5). The playlist walk as it comes, and its twin
    # that makes openbox that slow every time (WindowSizer waits for the
    # frame). And the wait itself, where the frame remembered from the last
    # normal window is not the one openbox gives back, so only the wait sizes
    # the window right, also when the player is held up through all of it
    # (automaticFitWaitsForTheFrameItGetsBack). And when the frame of a
    # maximised window counts as a normal one's: only once the window
    # system has placed the window (aFrameThatStaysCountsOnceTheWindowIs
    # Placed); taken on the time alone, with openbox's answer heard only
    # after the check after the Fit, it sized the window too tall (the wait's
    # twin's third case; once on GitHub's machines). The stand-in window
    # manager of those twins gives back the window's place as the X server
    # has it when Qt hears it (its fourth case). And the frame that comes
    # back late, where the one remembered is another: heard while the Fit
    # waits, it ends the wait there and then; heard only after the Fit, the
    # check after the Fit fits once more with it, also for a frame
    # remembered narrower than openbox's, and by the Fit button
    # (fitUsesTheFrameItGetsBackWhenItComes). About 3 s, 9 s, 4 s, 3 s and
    # 9 s, beside the others. And Undo after a Fit from maximised, which
    # needs a window manager to maximise at all (undoFitByKeyAndFromMaximised,
    # about 2 s; it skips on the bare display). Only on a display of its
    # own, whose size it sets.
    #
    # Two processes, each on a display of its own, the six functions shared
    # by their seconds: alone here (4 cores) 2.8, 10.4 and 6.1 s in the
    # first, 3.4, 11.1 and 2.0 s in the second. As one process it took
    # 59 s on CI on a normal runner and 110 s on a slow one, and on 15
    # December 2026 a slow runner stopped it at its 120 s limit in its last
    # function (900bdb6; the re-run took 59 s). Its output showed every
    # function passing, only late: the machine was slow throughout (a share
    # of tst_window took 145 s on that run), and the retries of
    # fitUsesTheFrameItGetsBackWhenItComes, when the player hears openbox's
    # frame too late to tell, repeat whole cases there (now only its case of
    # the frame given back while the Fit waits; given back after the Fit, a
    # frame heard late is checked too, and two cases give it back after the
    # check after the Fit: about 4 s more). Here, the whole of
    # CI's tests on 2 of the 4 cores stopped it the same way. Each share keeps
    # the 120 s limit, so a hang still ends in its name.
    #
    # A third share: what the person does after a Fit made without the
    # normal frame, before openbox gives that frame back (a resize, a move,
    # Undo, maximise and back, a new file of another size), wins over the
    # Fit once more with that frame, and the window still ends on the
    # screen with it (whatThePersonDoesBeforeTheLateFrameWins: it fits a
    # 2.39:1 film, not a 4K one, which took twice the CPU; and ...AtThe
    # ScreensHeight, a small 16:9 one for the rows whose Fit spans the
    # screen's height). Added to either share
    # it would take that share past 50 s on CI, where main's own runs
    # already reach 54 s for the second; beside them it adds no share's
    # length (45 s on its first CI run, on a runner slow throughout).
    #
    # Five shares since 15 December 2026, by each function's seconds alone
    # here (4 cores): with three, CI's shares took 38, 42 and 47 s on a
    # normal runner and 51, 62 and 64 s on a slow one (e8a4c0a, 3d971c2),
    # over the 45 s aim. Now 2.5 + 9.9, 14.4, 3.5 + 11.9, 12.3 + 1.9 and
    # 5.5 s: at most about 15 s alone, which CI's runs have taken to two or
    # two and a half times as long. The rows of a monitor unplugged as that
    # frame comes run beside them on a display of two monitors
    # (tst_window_size_openbox_monitors, below). The last has a window
    # maximised as the next video's size comes too (about 1 s), and before
    # its first picture (about 3 s).
    #
    # On a screen of 1280 x 720 since 22 December 2026: the shape of a
    # 1920 x 1080 one, so a video meets the same edge of it, with less than
    # half the pixels to draw at every size a window goes through (these
    # tests are about whose size wins, not about one screen's numbers).
    if(VP_TEST_OWN_DISPLAY)
        set(vp_openbox_shares
            "automaticFitThroughAPlaylist automaticFitWaitsForTheNormalFrame"
            "fitUsesTheFrameItGetsBackWhenItComes"
            "aFrameThatStaysCountsOnceTheWindowIsPlaced whatThePersonDoesBeforeTheLateFrameWins"
            "whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight undoFitByKeyAndFromMaximised"
            "automaticFitWaitsForTheFrameItGetsBack changeAsTheVideosSizeComesStays changeBeforeTheFirstPictureStays")
        list(LENGTH vp_openbox_shares vp_openbox_count)
        set(i 0)
        foreach(functions IN LISTS vp_openbox_shares)
            math(EXPR i "${i} + 1")
            set(test "tst_window_size_openbox_${i}of${vp_openbox_count}")
            separate_arguments(functions UNIX_COMMAND "${functions}")
            add_test(NAME ${test}
                     COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_window_size> ${functions})
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=openbox;VP_XVFB_SCREEN=1280x720x24"
                TIMEOUT 120 COST 50)
            if("fitUsesTheFrameItGetsBackWhenItComes" IN_LIST functions)
                set(vp_openbox_late_frame_test ${test})
            endif()
        endforeach()
    endif()

    # The same rules on a small laptop's screen, 1600 x 1000, where Qt's
    # logical numbers are rounded: at 150 % it shows 1066.67 x 666.67 as
    # 1067 x 667, and a window that size is a physical pixel past the
    # screen. With no window manager, so the client area itself reaches
    # the screen's edges: Fit keeps the picture on the screen's own pixels
    # (phone video and the tall-pixel DVD span its height, tiny 16:9 its
    # width). At 175 % under openbox the first start's window, shrunk to
    # that screen, keeps its frame on it too. About 7 s and 2 s, beside the
    # others. Only on a display of their own, whose size they set.
    if(VP_TEST_OWN_DISPLAY)
        add_test(NAME tst_window_size_small_1.5x
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" 1.5
                         $<TARGET_FILE:tst_window_size>
                         "fitGivesABarFreeWindow:portrait phone video" "fitGivesABarFreeWindow:DVD with tall pixels"
                         "fitGivesABarFreeWindow:tiny 16:9, enlarged")
        set_tests_properties(tst_window_size_small_1.5x PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=;VP_XVFB_SCREEN=1600x1000x24"
            TIMEOUT 120 COST 50)
        add_test(NAME tst_window_size_small_1.75x
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" 1.75
                         $<TARGET_FILE:tst_window_size> firstStartGetsTheDefaultSize)
        set_tests_properties(tst_window_size_small_1.75x PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=openbox;VP_XVFB_SCREEN=1600x1000x24"
            TIMEOUT 120 COST 50)

        # Fit with the playlist open on a short screen, 480 logical px tall:
        # a phone video's picture is narrower than the panel there, so the
        # panel is half the window, as wide as the picture. Only here does
        # the real window rest on fitWindowToVideo()'s rule that a window
        # with the panel at its full width is at least twice the panel
        # across: without it Fit made a window too narrow for the full
        # panel, the panel shrank, and the picture came out wider than Fit
        # had sized it (285 px for 270), with bars. On 1600 x 1000 the
        # picture is wider than the panel and never meets the rule. At
        # 100 % with no window manager, and at 150 % under openbox (its
        # frame and resize steps, Qt's rounded logical pixels). About 3 s
        # each, beside the others.
        foreach(case "1024x480:1:none" "1536x720:1.5:openbox")
            string(REPLACE ":" ";" parts "${case}")
            list(GET parts 0 screen)
            list(GET parts 1 scale)
            list(GET parts 2 wm)
            if(wm STREQUAL "none")
                set(wm "")
            endif()
            set(test "tst_window_size_short_${scale}x")
            add_test(NAME ${test}
                     COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" ${scale}
                             $<TARGET_FILE:tst_window_size> "fitWithThePlaylistOpen:portrait phone video")
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=${wm};VP_XVFB_SCREEN=${screen}x24"
                TIMEOUT 120)
        endforeach()

        # The Keyboard Shortcuts list (F1) on a small laptop's screen,
        # 1366x768 at 125 % (614 logical px tall, where the check of #252
        # saw its Close button fall off the bottom), and on a 1920x1080 one
        # at 100 %, under a window manager that frames it: all of it on the
        # screen, every row in view, Close in reach; and it takes the
        # keyboard, so Return closes it and never reaches the player. About
        # 3 s each. The small laptop once more with no window manager
        # (_no_wm): there nothing but the list's own raise and activate
        # gives it the keyboard (the check of #256 found Return reaching the
        # player's Fullscreen without them, with every test passing).
        foreach(case "1366x768:1.25:openbox" "1920x1080:1:openbox" "1366x768:1.25:none")
            string(REPLACE ":" ";" parts "${case}")
            list(GET parts 0 screen)
            list(GET parts 1 scale)
            list(GET parts 2 wm)
            set(suffix "")
            if(wm STREQUAL "none")
                set(wm "")
                set(suffix "_no_wm")
            endif()
            set(test "tst_window_keys_${screen}_${scale}x${suffix}")
            add_test(NAME ${test}
                     COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" ${scale}
                             $<TARGET_FILE:tst_window> keyboardShortcutsListFitsTheScreen
                             keyboardShortcutsListEveryKey keyboardShortcutsListTakesTheKeys)
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=${wm};VP_XVFB_SCREEN=${screen}x24"
                TIMEOUT 120)
        endforeach()
    endif()

    # tst_mixed_folder checks that the window keeps its size through every
    # file, so it runs under openbox, if installed, as a desktop would
    # (VP_XVFB_WM): a window manager is what could move or resize it.
    # tst_hdr_colour asks macOS whether it may read the screen's pixels
    # (CGPreflightScreenCaptureAccess), and measures mpv's own picture if not.
    if(APPLE)
        target_link_libraries(tst_hdr_colour PRIVATE "-framework CoreGraphics")
    endif()

    set_tests_properties(tst_mixed_folder PROPERTIES
        ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=openbox")

    # tst_seek times how fast the picture follows keys and drags. It waited
    # a fixed 300 ms after a key was let go for the app's last exact seek
    # (250 ms later). Beside the other tests (ctest -j on CI's 2 cores) that
    # seek came late every time, so it runs without them (vp_quiet_tests).
    # It now waits for the app to ask for that seek (settle()), but its
    # counts of pictures still want a quiet machine.

    # tst_seek's key tests again, the way they go on a Mac whose Terminal
    # stays in front: the window shown without being activated and made
    # active in Qt alone (tests/KeysActive.h). It fails unless the keys took
    # that way. About 10 s, beside the other quiet tests.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(vp_keys_functions heldKeyShowsPicturesThenLandsExactly singlePressIsExact timeShowsTheTargetAtOnce)
        if(vp_quiet_pair_shards GREATER 1)
            # In shares, as the quiet tests at the end run (VP_TEST_SHARDS,
            # above): the same three functions, each in one share.
            list(JOIN vp_keys_functions " " vp_keys_only)
            foreach(i RANGE 1 ${vp_quiet_pair_shards})
                set(test "tst_seek_keys_without_system_${i}of${vp_quiet_pair_shards}")
                add_test(NAME ${test}
                         COMMAND ${VP_DISPLAY_LAUNCHER}
                                 "${CMAKE_CURRENT_SOURCE_DIR}/tools/qtest-shard.sh"
                                 ${i} ${vp_quiet_pair_shards} $<TARGET_FILE:tst_seek>)
                set_tests_properties(${test} PROPERTIES
                    ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_TEST_KEYS_WITHOUT_SYSTEM=1;VP_SHARD_ONLY=${vp_keys_only}"
                    TIMEOUT 300)
            endforeach()
        else()
            add_test(NAME tst_seek_keys_without_system
                     COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_seek> ${vp_keys_functions})
            set_tests_properties(tst_seek_keys_without_system PROPERTIES
                ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_TEST_KEYS_WITHOUT_SYSTEM=1"
                TIMEOUT 300)
        endif()

        # tst_access (Tab, Space and Return on the focused control, the
        # list's keys) the same way: the owner's Mac runs it so. About 8 s.
        add_test(NAME tst_access_keys_without_system
                 COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_access>)
        set_tests_properties(tst_access_keys_without_system PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_TEST_KEYS_WITHOUT_SYSTEM=1"
            TIMEOUT 300 COST 50)

        # tst_access's focus ring at 200 % display scaling, as on a Retina
        # Mac (two pixels to a point): a ring 2 points wide is 4 pixels in
        # the control's picture there, and the check inside it must allow
        # for that. About 1 s.
        add_test(NAME tst_access_at_2x
                 COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" 2
                         $<TARGET_FILE:tst_access> focusRingShowsOnlyThereAndMovesNothing)
        set_tests_properties(tst_access_at_2x PROPERTIES
            ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000"
            TIMEOUT 120)
    endif()

    # tst_screens plays the window manager's part (maximised, then normal
    # again, as a user's click on the title bar does) by setting the window's
    # _NET_WM_STATE itself, with libxcb, which Qt's own X11 support uses
    # (and libmpv-dev brings its headers).
    if(UNIX AND NOT APPLE)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(VP_XCB QUIET IMPORTED_TARGET xcb)
        endif()
        if(VP_XCB_FOUND)
            target_link_libraries(tst_screens PRIVATE PkgConfig::VP_XCB)
            target_compile_definitions(tst_screens PRIVATE VP_HAVE_XCB=1)
            # tst_window presses keys as the X server routes a keyboard's:
            # to its input focus window (keyboardShortcutsListTakesTheKeys).
            target_link_libraries(tst_window PRIVATE PkgConfig::VP_XCB)
            target_compile_definitions(tst_window PRIVATE VP_HAVE_XCB=1)
            # Another app that drops files on the player through the X
            # server, holding the keyboard until then
            # (dropFromAnotherAppTakesTheKeyboard): a program of its own.
            add_executable(vp_drop_source tools/drop_source.cpp)
            target_link_libraries(vp_drop_source PRIVATE Qt6::Widgets)
            add_dependencies(tst_window vp_drop_source)
            target_compile_definitions(tst_window PRIVATE VP_DROP_SOURCE="$<TARGET_FILE:vp_drop_source>")
            # The same under openbox, where the window manager decides on the
            # player's asking (tst_window's own shares have none). About 3 s.
            if(VP_TEST_OWN_DISPLAY)
                add_test(NAME tst_window_drop_openbox
                         COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_window> dropFromAnotherAppTakesTheKeyboard)
                set_tests_properties(tst_window_drop_openbox PROPERTIES
                    ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=240000;VP_XVFB_WM=openbox;VP_TEST_WINDOW_HEIGHT=${VP_TEST_WINDOW_HEIGHT}"
                    TIMEOUT 120)
            endif()
            # tst_window_size plays a window manager slow to give a window
            # its normal frame back after maximised, by holding back the X
            # events that bring it (automaticFitWaitsForTheNormalFrame).
            target_link_libraries(tst_window_size PRIVATE PkgConfig::VP_XCB)
            target_compile_definitions(tst_window_size PRIVATE VP_HAVE_XCB=1)
        endif()
    endif()

    # tst_screens needs two monitors: on Linux CI one virtual display split
    # into a 1600x1000 primary and a 1600x1200 monitor on its right, which the
    # test unplugs and plugs back in. The monitor tool is the build's own
    # vp_xrandr (tests/tools/vp_xrandr.cpp: xrandr's three monitor commands
    # over libxcb), so no xrandr program (x11-xserver-utils) is needed; without
    # libxcb, the xrandr program if there is one. With either, the test must
    # not skip there (VP_REQUIRE_SCREENS). With neither, it skips and says
    # why. Run by hand without its own display, it skips unless the screens
    # match.
    if(VP_XCB_FOUND)
        add_executable(vp_xrandr tools/vp_xrandr.cpp)
        target_link_libraries(vp_xrandr PRIVATE PkgConfig::VP_XCB)
        set_target_properties(vp_xrandr PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
        add_dependencies(tst_screens vp_xrandr)
        set(vp_xrandr_env "VP_XRANDR=$<TARGET_FILE:vp_xrandr>")
        set(vp_screens_tool ON)
    else()
        set(vp_xrandr_env "")
        find_program(VP_XRANDR_PROGRAM xrandr)
        set(vp_screens_tool OFF)
        if(VP_XRANDR_PROGRAM)
            set(vp_screens_tool ON)
        endif()
    endif()
    if(VP_TEST_OWN_DISPLAY)
        set(vp_screens_env
            "QTEST_FUNCTION_TIMEOUT=240000"
            "VP_XVFB_SCREEN=3200x1200x24"
            "VP_XVFB_MONITORS=Left:1600x1000+0+0 Right:1600x1200+1600+0")
        if(vp_screens_tool)
            list(APPEND vp_screens_env "VP_REQUIRE_SCREENS=1")
        else()
            message(STATUS "tst_screens: no libxcb and no xrandr, so it will skip (install x11-xserver-utils)")
        endif()
        if(vp_xrandr_env)
            list(APPEND vp_screens_env "${vp_xrandr_env}")
        endif()
        set_tests_properties(tst_screens PROPERTIES ENVIRONMENT "${vp_screens_env}")
    elseif(vp_xrandr_env)
        set_tests_properties(tst_screens PROPERTIES ENVIRONMENT
            "QTEST_FUNCTION_TIMEOUT=240000;${vp_xrandr_env}")
    endif()

    # The move back onto the screens after a monitor is unplugged, at 150 %
    # and 175 %: there the window's minimum is moved onto X11's resize steps
    # (WindowSizer::alignSizeSteps()), and the move back must keep to the
    # window's own (about 3 s each).
    if(VP_TEST_OWN_DISPLAY)
        foreach(scale 1.5 1.75)
            set(test "tst_screens_at_${scale}x")
            add_test(NAME ${test}
                     COMMAND ${VP_DISPLAY_LAUNCHER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/scaled.sh" ${scale}
                             $<TARGET_FILE:tst_screens> movedBackKeepsTheWindowsOwnMinimum)
            set_tests_properties(${test} PROPERTIES ENVIRONMENT "${vp_screens_env}" TIMEOUT 120)
        endforeach()
    endif()

    # A monitor unplugged as the frame a Fit was made without comes back
    # (tst_window_size, aMonitorUnpluggedAsTheLateFrameComesStillBrings
    # TheWindowBack): the window, moved onto that monitor by the person,
    # comes back onto the one left. Under openbox, on two 1280 x 720
    # monitors side by side, which the test unplugs and plugs back in; it
    # must not skip here (VP_REQUIRE_SCREENS). About 8 s alone, beside the
    # openbox shares above.
    if(VP_TEST_OWN_DISPLAY)
        set(vp_monitors_env
            "QTEST_FUNCTION_TIMEOUT=240000"
            "VP_XVFB_WM=openbox"
            "VP_XVFB_SCREEN=2560x720x24"
            "VP_XVFB_MONITORS=Left:1280x720+0+0 Right:1280x720+1280+0")
        if(vp_screens_tool)
            list(APPEND vp_monitors_env "VP_REQUIRE_SCREENS=1")
        endif()
        if(vp_xrandr_env)
            list(APPEND vp_monitors_env "${vp_xrandr_env}")
            add_dependencies(tst_window_size vp_xrandr)
        endif()
        add_test(NAME tst_window_size_openbox_monitors
                 COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_window_size>
                         aMonitorUnpluggedAsTheLateFrameComesStillBringsTheWindowBack)
        set_tests_properties(tst_window_size_openbox_monitors PROPERTIES
            ENVIRONMENT "${vp_monitors_env}" TIMEOUT 120 COST 50)
    endif()

    # tst_odd_names also starts the app itself, as Explorer does. Under Wine
    # its path needs Wine's drive letter, as the test data's does.
    add_dependencies(tst_odd_names VideoPlayer)
    target_compile_definitions(tst_odd_names PRIVATE
        VP_APP_PATH="${VP_TEST_DATA_DRIVE}$<TARGET_FILE:VideoPlayer>")

    add_executable(tst_launch tst_launch.cpp)
    target_link_libraries(tst_launch PRIVATE Qt6::Core Qt6::Test ${VP_CRASH_REPORT})
    add_dependencies(tst_launch VideoPlayer)
    target_compile_definitions(tst_launch PRIVATE
        VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}" VP_APP_PATH="$<TARGET_FILE:VideoPlayer>")
    add_test(NAME tst_launch COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_launch>)
    set(vp_launch_tests tst_launch)
    # It starts four copies of the app at once, and the files they hand over
    # must join one list in name order. Beside the other tests (ctest -j on
    # CI's 2 cores) a hand-over once came too late for that, so it runs alone.
    # It stays one test, though it ends the run with the other timing tests:
    # as two shares side by side it failed that hand-over once in 9 runs on
    # 3 cores (severalFilesOpenedTogetherJoinOneList, 16 December 2026).
    set_tests_properties(tst_launch PROPERTIES
        ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=120000"
        TIMEOUT 300)

    # tst_shipped: the app program as the owner gets it, with its shipped
    # defaults on (MainWindow::useAppDefaults(): biggest file first, a video
    # brings its folder, the window keeps its size), which most other tests
    # turn off. A folder, one video, a command line of several files; the
    # person's size kept as videos change on a fresh install; each video
    # fitted with no bar and on screen with the automatic Fit turned on,
    # the size kept with it off again; and the W key's Fit. It sees the window from
    # outside: the app's log, mpv's IPC socket and the X server (libxcb), on
    # a smaller screen under openbox, as a desktop would. About 15 s, beside
    # the other tests.
    add_executable(tst_shipped tst_shipped.cpp)
    find_package(Qt6 REQUIRED COMPONENTS Network)
    target_link_libraries(tst_shipped PRIVATE Qt6::Core Qt6::Network Qt6::Test ${VP_CRASH_REPORT})
    if(VP_XCB_FOUND)
        target_link_libraries(tst_shipped PRIVATE PkgConfig::VP_XCB)
        target_compile_definitions(tst_shipped PRIVATE VP_HAVE_XCB=1)
    endif()
    add_dependencies(tst_shipped VideoPlayer)
    target_compile_definitions(tst_shipped PRIVATE
        VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}" VP_APP_PATH="$<TARGET_FILE:VideoPlayer>")
    add_test(NAME tst_shipped COMMAND ${VP_DISPLAY_LAUNCHER} $<TARGET_FILE:tst_shipped>)
    set_tests_properties(tst_shipped PROPERTIES
        ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=120000;VP_XVFB_WM=openbox;VP_XVFB_SCREEN=1280x800x24"
        TIMEOUT 180 COST 50)
endif()

# The order ctest starts the tests in (COST, highest first): how long each
# test took on GitHub's 4-core runner beside the others, in seconds (the
# median of 52 CI runs on 13 December 2026); for a program split into shares
# (VP_TEST_SHARDS), its whole time over the number of shares. The longest
# start first, so they end with the others rather than after them. A test
# not named here starts after all those that are: with 16 slots kept full
# until the end of the busy part, it starts then, and if it is long the
# timing tests at the end wait for it. So every test of 2 s or more is named,
# and a new one of that length belongs here too (CI's step "Long tests
# started late" names one of 5 s or more that isn't). These replace the COST
# values above where they name the same test. tst_no_opengl counts more than
# it takes: it waits most of its 13-22 s with little CPU, and, started last,
# it was the last busy test to end on 50 of 52 runs, up to 14 s after the
# others. On 4 cores here these times took the tests from 148-150 s to
# 130-137 s, and 125 s with CI's shared shader cache (.github/workflows/ci.yml).
# Four were out of date that evening, by their median on 24 CI runs in this
# order: play_clips_slow_answer took 55-59 s, not 27, since the format
# check's 3 s sound clips (#330, #332), and, started after 31 others, it held
# the timing tests at the end back on 16 of 22 runs, by up to 7 s (about 5 s
# typically), and not at all on the other 6. tst_window_size_openbox
# took 58-85 s, not 38; pc_kit_explorer_open 66, not 56; and
# tst_window_size_small_1.75x 1 s, not 7. tst_mixed_folder: 11 s, and about
# 10 s more since its folder of misnamed files plays at its own speed (20 s
# here, 14 December 2026). tst_player: its shares added up to 144-184 s on
# 7 CI runs that day, about 160 s typically, not 108. 15 December:
# tst_screens' four tests of a monitor change that keeps the size the
# person chose added about 9 s to it alone (23 to 32 s here), and
# tst_window_size's resize during the Fit's offer about 5 s.
# Its Undo to a lost window that only moves, about 2 s more.
# tst_window_size_openbox runs as five shares since 15 December 2026 (#449),
# each counted at a fifth of 130 s, as a sharded program's are: its five
# shares took 127-133 s in all on 3 CI runs that day (12-16, 23-25, 29-30,
# 29-30 and 32-33 s each; 0ea9dbb, 644bb7f, 2a48401). Counted at a fifth of
# the 90 s that three shares took, they started behind every test of 19 s
# or more and were the last busy tests to end. tst_window_size_openbox_
# monitors, beside them on a display of two monitors, took 17-19 s on those
# runs (counted at 50 before). 16 December: tst_window_size_at_1.25x and
# _1.5x about 4 s more each, for the controls over mpv's own window.
# 18 December: tst_window 356, not 230 (its three shares' total, median of
# 74 CI runs of 16-18 December 2026; 339-419 s for the middle half): in five
# shares 71 s each, so its shares start at once with tst_window_size's,
# ahead of every shorter busy test.
# 21 December: the tests that CI's "Long tests started late" named on most
# runs that week, with no COST, by their median on 30 CI runs of 20-21
# December (tst_vr_view 3-21 s, wine_runs_keep_fonts 4-14 s, tst_ts_joins
# 4-12 s), and the others of 2 s or more with none. This buys no time:
# the 4 cores are busy to the busy part's end, whatever the order. With
# every COST here and the window tests' shares (tests/shard-seconds.txt)
# taken again from that week's times, the tests took 196-205 s on 3 cores
# here, against main's 195-202 s (3 runs each).
# 23 December: tst_vanished_files 99, not 70, and in three shares;
# tst_closing 22, not 14.
set(vp_test_seconds
    tst_window 356 tst_window_size 380 tst_big_folder 189 tst_player 160
    tst_window_size_openbox 130 pc_kit_explorer_open 66
    play_clips_slow_answer 82 tst_open_files 54 tst_vanished_files 99
    tst_window_size_at_2x 49 tst_window_size_at_1.5x 46 tst_shipped 34
    mac_finder_open 31 tst_black_bars 36 tst_screens 39
    wine_checks_sync_give_up 24 tst_window_size_at_1.75x 23
    tst_window_size_at_1.25x 25 local_build_failure_causes 21
    generate_clips_stuck_ffmpeg 19 tst_window_size_openbox_monitors 18
    tst_access_keys_without_system 17
    tst_access 16 tst_hdr_colour 14 tst_odd_names 14 tst_closing 22
    tst_no_opengl 60 play_lanes_stop 12 tst_window_size_small_1.5x 11
    tst_mixed_folder 21 sound_follows_output 10 measure_vr_check 9 tst_keep_awake 8
    tst_cloud_files 8 app_quit_during_count 6 display_launcher_start 6
    tst_window_size_short_1.5x 6 tst_window_size_short_1x 5
    local_build_not_tested 5 tst_window_keys_1366x768_1.25x 4
    tst_window_keys_1920x1080_1x 4 tst_window_drop_openbox 3
    tst_window_keys_1366x768_1.25x_no_wm 4 local_build_not_tested_pc 4
    tst_access_at_2x 4 app_quit_clean 4 tst_screens_at_1.5x 3
    tst_screens_at_1.75x 3 tst_single_instance 3 tst_open_size 3
    app_hevc_decodes 3 tst_sizing 2 mac_open_with_list 2
    local_build_known_failures 24 local_build_replace_question 5
    local_build_open_player 15
    tst_window_size_small_1.75x 1
    tst_vr_view 11 wine_runs_keep_fonts 7 tst_ts_joins 6 app_mpv_log_race 4
    app_others_files_folder 4 app_media_keys_switch 3 pc_kit_line_cut 3
    soak_growth_verdict 3 wine_checks_sound 3 tst_matroska_start 3
    mac_build_script_guards 3 measure_decoding_verdict 2 tst_media_keys 2)
get_property(vp_tests_to_order DIRECTORY PROPERTY TESTS)
list(LENGTH vp_test_seconds vp_test_seconds_length)
math(EXPR vp_test_seconds_last "${vp_test_seconds_length} - 1")
foreach(i RANGE 0 ${vp_test_seconds_last} 2)
    math(EXPR j "${i} + 1")
    list(GET vp_test_seconds ${i} name)
    list(GET vp_test_seconds ${j} seconds)
    foreach(test IN LISTS vp_tests_to_order)
        if(test STREQUAL name)
            set_tests_properties(${test} PROPERTIES COST ${seconds})
        elseif(test MATCHES "^${name}_[0-9]+of([0-9]+)$")
            math(EXPR share "${seconds} / ${CMAKE_MATCH_1}")
            set_tests_properties(${test} PROPERTIES COST ${share})
        endif()
    endforeach()
endforeach()
# tst_player's shares start first, before the window tests' shares (COST
# 63-76), though by their seconds they would start after them. Mostly
# real-time waits, they took 28-31 s alone or beside the others, but
# started 50-86 s into CI's tests (behind every longer test, 16 slots
# taken): the two shares with the long-radio functions, which read a long
# file with all the CPU they get, then ran in the busiest stretch and took
# 47-50 s (cf36d50, 7fef87b), near Qt's stop for the whole process (60 s
# then, 120 s since 18 December 2026). Started first, with those functions
# in shares of their own (tests/shard-seconds-busy.txt), on 3 cores here (a
# slow GitHub runner) they took 25-37 s, and the whole run 2-3 s less.
foreach(test IN LISTS vp_tests_to_order)
    if(test MATCHES "^tst_player_[0-9]+of[0-9]+$")
        set_tests_properties(${test} PROPERTIES COST 90)
    endif()
endforeach()

# The timing-sensitive tests above (tst_playlist, tst_seek, tst_launch) must
# not run beside the busy window tests, which keep every core of a CI machine
# at work. With a display of their own each (Linux CI), they run together,
# after every busy test has ended (DEPENDS orders them; it doesn't need the
# others to pass): they leave most of the machine idle, as they did one after
# another, but no longer wait for each other. Otherwise (one shared display,
# or a desktop) each still runs alone.
#
# They don't wait for the tests that mostly wait themselves (vp_light_tests):
# no window, and a few per cent of one core over their run (measured alone:
# tst_player's shares 5 %, the script checks 1-18 %, tst_keep_awake 8 %).
# Those may still be running, or start, beside them. On GitHub the busy
# tests' last few seconds, with only such tests left, kept the machine half
# idle before the timing tests could start (docs/ci.md). A test not named
# here counts as busy.
set(vp_light_tests
    local_build_failure_causes wine_checks_sync_give_up wine_checks_offered_types mac_finder_open
    generate_clips_stuck_ffmpeg play_clips_slow_answer play_lanes_stop late_starts_check ci_moc_same_output ci_qt_headers_hide_nothing offered_types_have_samples display_launcher_start tst_keep_awake
    tst_keep_awake_dbus tst_single_instance local_build_not_tested
    local_build_not_tested_pc measure_decoding_verdict measure_vr_check compare_vr_view_check pc_kit_line_cut
    windows_env_merge installer_file_types mac_bundle_libs mac_open_with_list
    mac_build_script_guards silent_drive_release_in_looks local_build_summary_copy)
get_property(vp_all_tests_so_far DIRECTORY PROPERTY TESTS)
foreach(test IN LISTS vp_all_tests_so_far)
    if(test MATCHES "^tst_player(_[0-9]+of[0-9]+)?$")
        list(APPEND vp_light_tests ${test})
    endif()
endforeach()
set(vp_light_tests_here "")
foreach(test IN LISTS vp_light_tests)
    if(test IN_LIST vp_all_tests_so_far)
        list(APPEND vp_light_tests_here ${test})
    endif()
endforeach()
if(VP_TEST_SHARDS GREATER 1)
    set(vp_quiet_tests "")
    foreach(i RANGE 1 ${VP_TEST_SHARDS})
        list(APPEND vp_quiet_tests "tst_playlist_${i}of${VP_TEST_SHARDS}")
    endforeach()
else()
    set(vp_quiet_tests tst_playlist)
endif()
if(VP_UI_TESTS)
    if(VP_TEST_SHARDS GREATER 1)
        foreach(i RANGE 1 ${vp_seek_shards})
            list(APPEND vp_quiet_tests "tst_seek_${i}of${vp_seek_shards}")
        endforeach()
    else()
        list(APPEND vp_quiet_tests tst_seek)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(vp_quiet_pair_shards GREATER 1)
            foreach(i RANGE 1 ${vp_quiet_pair_shards})
                list(APPEND vp_quiet_tests "tst_seek_keys_without_system_${i}of${vp_quiet_pair_shards}")
            endforeach()
        else()
            list(APPEND vp_quiet_tests tst_seek_keys_without_system)
        endif()
    endif()
    list(APPEND vp_quiet_tests ${vp_launch_tests})
endif()
if(VP_TEST_OWN_DISPLAY)
    get_property(vp_busy_tests DIRECTORY PROPERTY TESTS)
    list(REMOVE_ITEM vp_busy_tests ${vp_quiet_tests} ${vp_quit_timing_tests} ${vp_light_tests_here})
    set_tests_properties(${vp_quiet_tests} PROPERTIES DEPENDS "${vp_busy_tests}")
    # Each busy test takes one of the "heavy" places that CI's ctest is
    # given (tests/ci-resources.json, 16), and a "busy" place (19), the
    # light tests neither: they then run beside the 16 busy tests instead of
    # taking their places (ci.yml). A ctest run without a resource file
    # (scripts/local/test.sh) ignores this.
    # tst_player's shares take a busy place too, though they don't hold back
    # the timing tests: they wait on real reading, with QTest's time limit
    # per program, and beside 16 busy tests on 3 cores (a slow runner) or 2
    # their long Ogg and growing-file functions ran out of time (4 of 5 runs
    # on 3 cores, 16 December 2026). Only the script checks run beside them.
    # They take no heavy place: the 19 busy places let all ten of them
    # start at once with the nine longest busy tests (the late-frame share
    # below, tst_window's five shares and tst_window_size's three; in 16
    # places, three of tst_window's shares or three of tst_player's would
    # wait, and in CI's busiest stretch those near Qt's stop for a whole
    # share, then 60 s, could pass it), while no more than 16 busy tests
    # ever run at once, as before.
    set(vp_player_shares "")
    foreach(test IN LISTS vp_light_tests_here)
        if(test MATCHES "^tst_player(_[0-9]+of[0-9]+)?$")
            list(APPEND vp_player_shares ${test})
        endif()
    endforeach()
    set_tests_properties(${vp_busy_tests} PROPERTIES RESOURCE_GROUPS "busy:1,heavy:1")
    if(vp_player_shares)
        set_tests_properties(${vp_player_shares} PROPERTIES RESOURCE_GROUPS "busy:1")
    endif()
    # The share with fitUsesTheFrameItGetsBackWhenItComes starts first: it
    # needs openbox's answer within a moment, and in the middle of the run,
    # every place taken by a busy test, 3 cores (a slow runner) made it miss
    # all three tries (2 of 6 runs here, 16 December 2026). At the start
    # tst_player's shares, which mostly wait, hold 10 of the 19 places.
    if(vp_openbox_late_frame_test)
        set_tests_properties(${vp_openbox_late_frame_test} PROPERTIES COST 1000)
    endif()
    # ctest starts the tests that others wait for first, the most waited-for
    # (deepest) first: the busy tests, which the timing tests wait for. The
    # light tests, which only the quit checks below wait for, would start
    # after every busy test had started, at the end. This step, which does
    # nothing, waits for them, so they start with the busy tests, by COST.
    if(vp_light_tests_here)
        add_test(NAME light_tests_done COMMAND ${CMAKE_COMMAND} -E true)
        set_tests_properties(light_tests_done PROPERTIES DEPENDS "${vp_light_tests_here}")
    endif()
else()
    set_tests_properties(${vp_quiet_tests} PROPERTIES RUN_SERIAL TRUE)
endif()

# The quit checks with a drive that doesn't answer (app_close_with_drive_silent
# and the three after it) time the app's exit: within 1 s (3 s for the looks),
# against 0.3-0.6 s on an idle computer. Beside the busy tests (ctest -j 12 on
# two cores) every program there waits its turn for a core: a plain Qt
# window's close took up to 12 times as long, the app's own close with nothing
# stuck up to 20 times (0.02 s to 0.44 s), and these checks, which add the
# app's set waits to that, up to 1.8 s. So they run last, together, once every
# other test has ended (as the quiet tests above, after them): 4-6 s more in
# all, and each still fails if the exit waits for the drive. Otherwise (one
# shared display, or a desktop) each runs alone.
if(vp_quit_timing_tests)
    if(VP_TEST_OWN_DISPLAY)
        get_property(vp_before_quit_timing DIRECTORY PROPERTY TESTS)
        list(REMOVE_ITEM vp_before_quit_timing ${vp_quit_timing_tests})
        set_tests_properties(${vp_quit_timing_tests} PROPERTIES DEPENDS "${vp_before_quit_timing}")
    else()
        set_tests_properties(${vp_quit_timing_tests} PROPERTIES RUN_SERIAL TRUE)
    endif()
endif()

# Windows: every test program carries the app's manifest
# (cmake/WindowsManifest.cmake), so the app's code runs in them as Windows
# runs it in the app.
if(WIN32)
    get_property(vp_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS vp_test_targets)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            vp_add_windows_manifest(${target})
        endif()
    endforeach()
endif()

# A test whose program printed a crash report fails, whatever its exit code:
# a thread that ends the program at the moment of a crash can otherwise leave
# exit code 0 (tests/CrashReport.cpp). Only Linux test programs print it.
if(VP_CRASH_REPORT)
    get_property(vp_all_tests DIRECTORY PROPERTY TESTS)
    foreach(test IN LISTS vp_all_tests)
        set_property(TEST ${test} APPEND PROPERTY FAIL_REGULAR_EXPRESSION "=== Crash report: signal")
    endforeach()
endif()

# Each test program that makes the player's window, but tst_media_keys (the
# system's own controls, on purpose): the system's media controls are a
# stand-in from the start (NoSystemMediaKeys.cpp), so a test window that
# plays never takes the media keys or the system's media panel of the
# computer the tests run on. tst_window sets a stand-in of its own on top.
foreach(name tst_window tst_window_size tst_big_folder tst_open_files tst_seek tst_screens tst_odd_names
             tst_access tst_mixed_folder tst_hdr_colour tst_vanished_files tst_closing
             tst_cloud_files tst_open_size tst_no_opengl)
    if(TARGET ${name})
        target_sources(${name} PRIVATE NoSystemMediaKeys.cpp)
    endif()
endforeach()

# Linux CI only (ci.yml sets VP_SHORT_COMPILE_JOBS to 4, its runners'
# cores): at most that many of the app's and the tests' files compile at
# once, and the five longest test files to compile go in a pool of their own
# beside them (on 4 cores here: tst_player.cpp 16-19 s, tst_window.cpp up to
# 20 s when MpvPlayer.h changes, tst_playlist.cpp 10-13 s,
# tst_window_size.cpp and tst_big_folder.cpp 7-12 s). Ninja otherwise starts
# the files that are ready in the order they are written, the app's
# libraries before the tests, so tst_player.cpp started late and was
# compiled alone at the end, the other cores idle. Empty: no pools, Ninja's
# own -j. Set here, after every target is made, so that only the test build
# reads it.
set(VP_SHORT_COMPILE_JOBS "" CACHE STRING
    "Ninja: most files compiled at once besides the longest test files (empty: no limit)")
if(VP_SHORT_COMPILE_JOBS AND CMAKE_GENERATOR MATCHES "Ninja")
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS
        vp_short_compiles=${VP_SHORT_COMPILE_JOBS} vp_long_compiles=5)
    get_property(vp_src_targets DIRECTORY ${PROJECT_SOURCE_DIR}/src PROPERTY BUILDSYSTEM_TARGETS)
    get_property(vp_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(name IN LISTS vp_src_targets vp_test_targets)
        get_target_property(type ${name} TYPE)
        if(type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
            set_property(TARGET ${name} PROPERTY JOB_POOL_COMPILE vp_short_compiles)
        endif()
    endforeach()
    foreach(name tst_player tst_window tst_playlist tst_window_size tst_big_folder)
        if(TARGET ${name})
            set_property(TARGET ${name} PROPERTY JOB_POOL_COMPILE vp_long_compiles)
        endif()
    endforeach()
endif()

# CI's build only (cmake/QtHeadersOnce.cmake): every test program includes
# QTest, and those of the window QWidget.
vp_qt_headers(Test "QObject;QTest" Qt6::Core Qt6::Gui Qt6::Network Qt6::Test)
foreach(name tst_player tst_playlist tst_playback tst_sizing tst_black_bars tst_container_crop tst_vr_view
             tst_matroska_start tst_iamf_mix tst_ambisonic_sound tst_ts_joins tst_single_instance tst_startup_trace)
    vp_use_qt_headers(Test ${name})
endforeach()
if(VP_UI_TESTS)
    vp_qt_headers(WindowTest "QObject;QTest;QWidget" Qt6::Core Qt6::Gui Qt6::Network Qt6::Test Qt6::Widgets Qt6::OpenGLWidgets)
    foreach(name tst_window tst_window_size tst_big_folder tst_open_files tst_seek tst_screens tst_odd_names
                 tst_access tst_mixed_folder tst_hdr_colour tst_vanished_files tst_closing
                 tst_cloud_files tst_open_size tst_no_opengl tst_media_keys)
        vp_use_qt_headers(WindowTest ${name} EXCEPT NoSystemMediaKeys.cpp DiskSyncs.cpp)
    endforeach()
endif()
