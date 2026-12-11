#!/usr/bin/env bash
# Builds and tests the player on Linux (a cloud session too) or a Mac: a lite
# run, or a full one. When to use which: CLAUDE.md, "Testing". (On Windows:
# test.ps1.)
#
#   scripts/local/test.sh                       lite: the tests with no window
#   scripts/local/test.sh tst_window:keyboard   lite, and these: a test program,
#                                               or program:function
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

pattern=$(IFS='|'; echo "${lite[*]}")
ctest --test-dir "$build" --output-on-failure --no-tests=error -j 4 -R "^($pattern)\$"

# Each goes on after another's failure, so one run names them all.
failed=()
for t in ${only[@]+"${only[@]}"}; do
    name=${t%%:*}
    run=("$build/bin/$name")
    [[ $t == *:* ]] && run+=("${t#*:}")
    launcher=()
    case $name in
        tst_player|tst_keep_awake) export QT_QPA_PLATFORM=offscreen ;;
        *)  unset QT_QPA_PLATFORM
            [[ $(uname) == Linux ]] && launcher=(tests/tools/with-xvfb.sh) ;;
    esac
    ${launcher[@]+"${launcher[@]}"} "${run[@]}" || failed+=("$t")
done
if ((${#failed[@]})); then
    echo "FAILED: ${failed[*]}"
    exit 1
fi
echo "Lite test run: no failures"
