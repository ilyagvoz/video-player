find_package(Qt6 REQUIRED COMPONENTS Test)

# Sample media used by the tests (a few KB each, generated with ffmpeg; see
# tests/data/README.md).
set(VP_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/data")

function(vp_add_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE vp_core Qt6::Test)
    target_compile_definitions(${name} PRIVATE VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}")
    add_test(NAME ${name} COMMAND ${name})
    # GUI-less tests: no display needed on CI machines. A test function that
    # hangs is stopped after 60 s with a report naming it (Qt 6.5+).
    set_tests_properties(${name} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=60000"
        TIMEOUT 300)
    vp_copy_mpv_runtime(${name})
endfunction()

vp_add_test(tst_player)     # MpvPlayer against real files, headless
vp_add_test(tst_playlist)
vp_add_test(tst_sizing)     # window-size rules (docs/sizing.md), no display or media needed

# The whole app on a short clip: it must play it, quit on its own and exit 0.
# A crash or Qt assert during teardown (exit 134 or similar) fails it. Opens a
# real window, so it is off by default; CI runs it in a Debug build under Xvfb.
if(VP_APP_QUIT_TEST)
    add_test(NAME app_quit_clean
             COMMAND $<TARGET_FILE:VideoPlayer> --exit-on-end
                     --mpv-option ao=null --mpv-option gpu-dumb-mode=yes
                     "${VP_TEST_DATA_DIR}/clip_160x90.mp4")
    set_tests_properties(app_quit_clean PROPERTIES TIMEOUT 120)
endif()

# The real window (video, controls, playlist panel, keyboard, drops). Needs a
# display and OpenGL, so it is opt-in: -DVP_UI_TESTS=ON, and on Linux run
# ctest under xvfb-run.
if(VP_UI_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test Widgets)
    add_executable(tst_window tst_window.cpp)
    target_link_libraries(tst_window PRIVATE vp_ui Qt6::Test)
    # The app's stylesheet and icons, so the window looks as it does in the app.
    set_target_properties(tst_window PROPERTIES AUTORCC ON)
    target_sources(tst_window PRIVATE "${PROJECT_SOURCE_DIR}/resources/resources.qrc")
    target_compile_definitions(tst_window PRIVATE VP_TEST_DATA_DIR="${VP_TEST_DATA_DIR}")
    add_test(NAME tst_window COMMAND tst_window)
    set_tests_properties(tst_window PROPERTIES
        ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=60000"
        TIMEOUT 300)
    vp_copy_mpv_runtime(tst_window)
endif()
