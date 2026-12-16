#!/usr/bin/env bash
# Runs one Windows test program under Wine many times, several loops side by
# side, to catch a fault that shows once in hundreds of runs (as a cut line
# in tst_startup_trace did, 1 run in 500: four loops of 250 on four cores).
# Needs what scripts/wine/build-and-test.sh made: its work folder, with Qt,
# llvm-mingw's runtime, the Wine prefix and the built tests.
#
#   scripts/wine/stress.sh tst_startup_trace            # 4 loops of 250 runs
#   scripts/wine/stress.sh tst_startup_trace 2 50 longLogPathKeepsEveryLine
#   LOOPS=... RUNS=...: the same as the 2nd and 3rd arguments
#
# Each run's QtTest log is kept only if it failed, in <work>/stress/<test>/.
# Prints each failure as it comes, then the totals; exits 1 if any failed.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${VP_WINE_WORK:-$REPO/build-wine}"
name="${1:?the test program, as tst_startup_trace}"
loops="${2:-${LOOPS:-4}}"
runs="${3:-${RUNS:-250}}"
shift $(( $# < 3 ? $# : 3 ))
functions=("$@")   # test functions to run, or none for all

exe="$WORK/build/bin/$name.exe"
[ -f "$exe" ] || { echo "not built: $exe (run scripts/wine/build-and-test.sh first)" >&2; exit 1; }
qt=$(ls -d "$WORK"/deps/qt-*-windows-llvm-mingw | head -1)
runtime=$(ls -d "$WORK"/deps/llvm-mingw-*/x86_64-w64-mingw32/bin | head -1)
winpath() { echo "Z:$(realpath -m "$1" | sed 's|/|\\|g')"; }

export WINEPREFIX="$WORK/wineprefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES="mscoree,mshtml="
export WINEPATH="$(winpath "$qt/bin");$(winpath "$runtime")"
export QT_QPA_PLATFORM=offscreen QTEST_FUNCTION_TIMEOUT=60000
rt="/run/user/$(id -u)"   # Wine 9.0 fails to start without it (build-and-test.sh)
[ -d "$rt" ] || { mkdir -p "$rt" && chmod 700 "$rt"; }
# shellcheck source=fonts.sh
. "$REPO/scripts/wine/fonts.sh"
check_fonts   # build-and-test.sh's fonts (scripts/wine/fonts.sh)

out="$WORK/stress/$name"
rm -rf "$out"; mkdir -p "$out"
wineserver -p 2>/dev/null || true   # one server for every loop, kept up between runs

loop() {   # loop <n>: `runs` runs, one after another; prints a line per failure
    local n=$1 i fails=0
    for ((i = 1; i <= runs; i++)); do
        local log="$out/loop$n-run$i.txt"
        local rc=0
        timeout 300 wine "$exe" -o "$(winpath "$log"),txt" "${functions[@]}" >/dev/null 2>&1 || rc=$?
        if [ "$rc" -eq 0 ] && grep -q '^Totals: .* 0 failed' "$log"; then
            rm -f "$log"
        else
            fails=$((fails + 1))
            # a run whose every function passed can still end badly, as Wine
            # 9.0's thread pool crashed QProcess's waits (exit 5)
            local why; why=$(grep -m1 -A1 '^FAIL!' "$log" 2>/dev/null | tr '\n' ' ') || true
            echo "FAIL loop $n run $i: exit $rc; ${why:-$(grep -m1 '^Totals' "$log" 2>/dev/null || echo 'no log')}"
        fi
    done
    echo "loop $n: $fails of $runs failed" > "$out/loop$n.result"
}

t0=$SECONDS
for ((n = 1; n <= loops; n++)); do loop "$n" & done
wait
total=0
for ((n = 1; n <= loops; n++)); do
    cat "$out/loop$n.result"
    total=$((total + $(sed -n 's/^loop [0-9]*: \([0-9]*\) of.*/\1/p' "$out/loop$n.result")))
done
echo "$name: $total of $((loops * runs)) runs failed, $((SECONDS - t0)) s"
[ "$total" -eq 0 ]
