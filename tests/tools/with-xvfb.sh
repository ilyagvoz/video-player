#!/usr/bin/env bash
# Runs one command on a virtual X display of its own, then stops the display.
#
#   tests/tools/with-xvfb.sh COMMAND [ARGS...]
#
# Used by ctest when the build is configured with -DVP_TEST_OWN_DISPLAY=ON
# (Linux CI): every test that opens a window gets its own Xvfb, so
# `ctest -j` can run those tests at the same time without one test's windows,
# focus or screen size reaching another. Xvfb picks a free display number
# itself (-displayfd), so parallel starts don't race for the same number the
# way `xvfb-run -a` can.
#
# Screen: 1600x1000x24, the same as the plain `xvfb-run` the tests used before.
# VP_XVFB_SCREEN overrides it.
#
# Monitors: VP_XVFB_MONITORS="NAME:WxH+X+Y NAME:WxH+X+Y ..." splits that
# screen into monitors (RandR 1.5, `xrandr --setmonitor`), which Qt reports
# as separate QScreens, the first one primary. Tests can then remove and add
# monitors while they run (tst_screens). Xvfb runs with -noreset, or it would
# forget the monitors when xrandr disconnects.
#
# The monitor tool: VP_XRANDR if set (CMake sets it to the build's own
# vp_xrandr, which needs only libxcb), else `xrandr` (x11-xserver-utils). With
# neither, the display stays one monitor and a warning says why; a test that
# needs two then skips, or fails where it is told to (VP_REQUIRE_SCREENS).
#
# Start: Xvfb's own error output is kept, and printed if it doesn't start
# (exits, or isn't ready within VP_XVFB_START_WAIT seconds, 10 by default);
# then it is started once more, on a display number it picks afresh, before
# the script gives up. So a start that fails says why, and a one-off hiccup
# costs a wait, not a red test. Worst case, two starts that hang: measured
# 23 s on an idle machine and about 29 s under heavy CPU load (two 10 s
# waits, up to 1 s each to stop a hung Xvfb, and the polling's own time).
#
# No window manager, unless VP_XVFB_WM=openbox: then openbox runs on the
# display first (frames, and the resize steps X11 window managers apply), if
# it is installed; without it the command runs on the bare display and says
# so.
set -euo pipefail

if [ "$#" -eq 0 ]; then
    echo "usage: $0 COMMAND [ARGS...]" >&2
    exit 2
fi

screen="${VP_XVFB_SCREEN:-1600x1000x24}"
start_wait="${VP_XVFB_START_WAIT:-10}"
case "$start_wait" in
    ''|*[!0-9]*|0) echo "with-xvfb: VP_XVFB_START_WAIT must be a whole number of seconds, not '$start_wait'" >&2; exit 2 ;;
esac
numfile="$(mktemp)"
errfile="$(mktemp)"
xvfb_pid=""
wm_pid=""
cmd_pid=""
start_why=""

# Stops Xvfb, also one that hangs and ignores the polite signal (1 s grace).
stop_xvfb() {
    if [ -z "$xvfb_pid" ]; then return 0; fi
    kill "$xvfb_pid" 2>/dev/null || true
    for _ in $(seq 1 20); do
        if ! kill -0 "$xvfb_pid" 2>/dev/null; then break; fi
        sleep 0.05
    done
    kill -9 "$xvfb_pid" 2>/dev/null || true
    wait "$xvfb_pid" 2>/dev/null || true
    xvfb_pid=""
}

cleanup() {
    if [ -n "$cmd_pid" ]; then
        kill "$cmd_pid" 2>/dev/null || true
    fi
    if [ -n "$wm_pid" ]; then
        kill "$wm_pid" 2>/dev/null || true
    fi
    stop_xvfb
    rm -f "$numfile" "$errfile"
}
trap cleanup EXIT
trap 'exit 143' TERM
trap 'exit 130' INT

monitors="${VP_XVFB_MONITORS:-}"
extra=()
if [ -n "$monitors" ]; then
    extra=(-noreset)
fi

# Starts Xvfb and waits until it is ready; 0 then. Else Xvfb is stopped,
# start_why says what went wrong, and errfile holds what Xvfb printed.
# Xvfb writes the display number to fd 3 once it accepts connections; with
# -displayfd it takes the first free number, so a second start doesn't reuse
# one that a failed first start may still hold.
start_xvfb() {
    : > "$numfile"
    : > "$errfile"
    Xvfb -displayfd 3 -screen 0 "$screen" -nolisten tcp "${extra[@]}" 3>"$numfile" 2>"$errfile" &
    xvfb_pid=$!
    local code
    for _ in $(seq 1 $((start_wait * 20))); do
        if [ -s "$numfile" ]; then return 0; fi
        if ! kill -0 "$xvfb_pid" 2>/dev/null; then
            code=0
            wait "$xvfb_pid" 2>/dev/null || code=$?
            xvfb_pid=""
            start_why="Xvfb exited (code $code) before it was ready"
            return 1
        fi
        sleep 0.05
    done
    if [ -s "$numfile" ]; then return 0; fi
    stop_xvfb
    start_why="Xvfb did not start within $start_wait s"
    return 1
}

# Says why a start failed, with the last lines Xvfb printed.
tell_why() {
    echo "with-xvfb: $start_why ($1); Xvfb's own output:" >&2
    if [ -s "$errfile" ]; then
        tail -n 20 "$errfile" | sed 's/^/with-xvfb: | /' >&2
    else
        echo "with-xvfb: | (nothing)" >&2
    fi
}

if ! start_xvfb; then
    tell_why "try 1 of 2"
    echo "with-xvfb: starting Xvfb once more" >&2
    if ! start_xvfb; then
        tell_why "try 2 of 2"
        exit 1
    fi
    echo "with-xvfb: Xvfb started on the second try" >&2
fi

export DISPLAY=":$(tr -d '[:space:]' < "$numfile")"
# The X server, for a test that tells its waits from the app's
# (tst_big_folder's StallMeter).
export VP_XVFB_PID="$xvfb_pid"

# The first monitor takes over Xvfb's one output (so the whole-screen monitor
# goes); the others have none.
xrandr_tool="${VP_XRANDR:-xrandr}"
if [ -n "$monitors" ] && ! command -v "$xrandr_tool" > /dev/null 2>&1; then
    echo "with-xvfb: $xrandr_tool not found (install x11-xserver-utils, or build vp_xrandr): one monitor only" >&2
    monitors=""
fi
output=screen
for m in $monitors; do
    name="${m%%:*}"
    geo="${m#*:}"                      # WxH+X+Y
    w="${geo%%x*}"; rest="${geo#*x}"
    h="${rest%%+*}"; pos="${rest#*+}"
    x="${pos%%+*}"; y="${pos#*+}"
    # Sizes in mm at 96 dpi, so Qt computes 96 dpi (scaling 1).
    "$xrandr_tool" --setmonitor "$name" "$w/$((w * 254 / 960))x$h/$((h * 254 / 960))+$x+$y" "$output" > /dev/null
    output=none
done
#
if [ "${VP_XVFB_WM:-}" = openbox ]; then
    if command -v openbox >/dev/null 2>&1; then
        # openbox runs its --startup command once it manages the screen.
        ready="$numfile.wm"
        openbox --sm-disable --startup "touch '$ready'" >/dev/null 2>&1 &
        wm_pid=$!
        for _ in $(seq 1 100); do      # up to 5 s
            if [ -e "$ready" ]; then break; fi
            sleep 0.05
        done
        rm -f "$ready"
    else
        echo "with-xvfb: openbox is not installed; no window manager" >&2
    fi
fi
# The command runs in the background so a stop signal (ctest's timeout) is
# handled at once: the trap stops the command and then the display.
"$@" &
cmd_pid=$!
rc=0
wait "$cmd_pid" || rc=$?
cmd_pid=""
exit "$rc"
