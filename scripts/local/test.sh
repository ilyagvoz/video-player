#!/usr/bin/env bash
# Builds and tests the player on Linux (a cloud session too) or a Mac: a lite
# run, or a full one. When to use which: CLAUDE.md, "Testing". (On Windows:
# test.ps1.)
#
#   scripts/local/test.sh                       lite: the tests with no window
#   scripts/local/test.sh tst_window:keyboard   lite, and these: a test program,
#                                               or program:function; on
#                                               Linux they run side by side
#   scripts/local/test.sh --full                every test, as CI runs them
#
# BUILD=<folder> picks the build folder (build). It is configured as on CI if
# it isn't yet; the packages it needs are APT_PACKAGES in
# .github/workflows/ci.yml.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
build=${BUILD:-build}

full=0
only=()
for arg in "$@"; do
    case $arg in
        --full) full=1 ;;
        tst_*) only+=("$arg") ;;
        *) echo "Unknown argument '$arg' (see the top of $0)" >&2; exit 2 ;;
    esac
done

lite=(tst_playlist tst_playback tst_sizing tst_container_crop tst_matroska_start tst_single_instance tst_startup_trace)

if [[ ! -f $build/CMakeCache.txt ]]; then
    options=(-G Ninja -DCMAKE_BUILD_TYPE=Debug -DVP_UI_TESTS=ON)
    if [[ $(uname) == Linux ]]; then
        options+=(-DVP_APP_QUIT_TEST=ON -DVP_TEST_OWN_DISPLAY=ON -DVP_TEST_SHARDS=2)
    fi
    cmake -S . -B "$build" "${options[@]}"
fi

if ((full)); then
    cmake --build "$build"
    if [[ $(uname) == Linux ]]; then
        VP_REQUIRE_PIXELS=1 ctest --test-dir "$build" --output-on-failure -j 12
    else
        ctest --test-dir "$build" --output-on-failure   # real windows: one at a time
    fi
    exit
fi

# Only what runs: the rest of the programs take most of the build's time.
targets=("${lite[@]}")
for t in ${only[@]+"${only[@]}"}; do
    targets+=("${t%%:*}")
done
cmake --build "$build" --target "${targets[@]}"

# How one named test runs on its own: the program, a function if named, on
# a virtual display of its own on Linux (no window: Qt's offscreen platform).
run_one() {
    local t=$1 name=${1%%:*}
    local run=("$build/bin/$name") launcher=()
    [[ $t == *:* ]] && run+=("${t#*:}")
    case $name in
        tst_player|tst_keep_awake) export QT_QPA_PLATFORM=offscreen ;;
        *)  unset QT_QPA_PLATFORM
            [[ $(uname) == Linux ]] && launcher=(tests/tools/with-xvfb.sh) ;;
    esac
    ${launcher[@]+"${launcher[@]}"} "${run[@]}"
}

# Side by side, as CI runs them, where each window test gets a display of
# its own (Linux, a build configured with VP_TEST_OWN_DISPLAY, as above):
# a whole program through ctest, in the shares CI uses, and each
# program:function on its own display at the same time. The timing-
# sensitive programs (tst_seek, tst_launch, tst_playlist; see vp_quiet_tests
# in tests/CMakeLists.txt) run after the busy ones, as on CI. Elsewhere (a
# Mac's real windows, one shared display) one after another.
side_by_side=0
if [[ $(uname) == Linux ]] && grep -q '^VP_TEST_OWN_DISPLAY:BOOL=ON$' "$build/CMakeCache.txt"; then
    side_by_side=1
fi

# Each goes on after another's failure, so one run names them all.
failed=()
if ((side_by_side)); then
    programs=("${lite[@]}")
    functions=()
    for t in ${only[@]+"${only[@]}"}; do
        if [[ $t == *:* ]]; then
            functions+=("$t")
        else
            if ! ctest --test-dir "$build" -N -R "^$t(_[0-9]+of[0-9]+)?\$" | grep -q 'Test *#'; then
                echo "No test named $t in $build (see tests/CMakeLists.txt)" >&2
                exit 2
            fi
            programs+=("$t")
        fi
    done
    logs="$build/test-logs"
    mkdir -p "$logs"
    quiet='^(tst_seek|tst_launch|tst_playlist):'
    # start_functions <busy|quiet>: starts that kind's program:function runs.
    pids=(); names=()
    start_functions() {
        local t
        for t in ${functions[@]+"${functions[@]}"}; do
            if { [[ $1 == quiet ]] && [[ $t =~ $quiet ]]; } || { [[ $1 == busy ]] && ! [[ $t =~ $quiet ]]; }; then
                run_one "$t" > "$logs/${t//[:\/ ]/_}.log" 2>&1 &
                pids+=($!); names+=("$t")
            fi
        done
    }
    wait_functions() {
        local i
        for i in ${pids[@]+"${!pids[@]}"}; do
            local log="$logs/${names[$i]//[:\/ ]/_}.log"
            if wait "${pids[$i]}"; then
                echo "Passed: ${names[$i]}"
            else
                echo "=== FAILED: ${names[$i]} (output below, also in $log)"
                cat "$log"
                failed+=("${names[$i]}")
            fi
        done
        pids=(); names=()
    }
    # run_programs <busy|quiet>: that kind's whole programs through ctest.
    run_programs() {
        local p picked=()
        for p in "${programs[@]}"; do
            if { [[ $1 == quiet ]] && [[ $p: =~ $quiet ]]; } || { [[ $1 == busy ]] && ! [[ $p: =~ $quiet ]]; }; then
                picked+=("$p")
            fi
        done
        ((${#picked[@]})) || return 0
        local pattern
        pattern=$(IFS='|'; echo "${picked[*]}")
        ctest --test-dir "$build" --output-on-failure --no-tests=error -j 12 \
              -R "^($pattern)(_[0-9]+of[0-9]+)?\$" || failed+=("(ctest $1, above)")
    }
    # The quiet ones start only once every busy one, program or function,
    # has ended: ctest's DEPENDS can't see the functions run here.
    start_functions busy
    run_programs busy
    wait_functions
    start_functions quiet
    run_programs quiet
    wait_functions
else
    pattern=$(IFS='|'; echo "${lite[*]}")
    ctest --test-dir "$build" --output-on-failure --no-tests=error -j 4 -R "^($pattern)\$" \
        || failed+=("(lite, above)")
    for t in ${only[@]+"${only[@]}"}; do
        run_one "$t" || failed+=("$t")
    done
fi
if ((${#failed[@]})); then
    echo "FAILED: ${failed[*]}"
    exit 1
fi
echo "Lite test run: no failures"
