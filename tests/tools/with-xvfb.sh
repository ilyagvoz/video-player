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
numfile="$(mktemp)"
xvfb_pid=""
wm_pid=""
cmd_pid=""

cleanup() {
    if [ -n "$cmd_pid" ]; then
        kill "$cmd_pid" 2>/dev/null || true
    fi
    if [ -n "$wm_pid" ]; then
        kill "$wm_pid" 2>/dev/null || true
    fi
    if [ -n "$xvfb_pid" ]; then
        kill "$xvfb_pid" 2>/dev/null || true
        wait "$xvfb_pid" 2>/dev/null || true
    fi
    rm -f "$numfile"
}
trap cleanup EXIT
trap 'exit 143' TERM
trap 'exit 130' INT

# Xvfb writes the display number to fd 3 once it accepts connections.
Xvfb -displayfd 3 -screen 0 "$screen" -nolisten tcp 3>"$numfile" 2>/dev/null &
xvfb_pid=$!

for _ in $(seq 1 200); do              # up to 10 s
    if [ -s "$numfile" ]; then break; fi
    if ! kill -0 "$xvfb_pid" 2>/dev/null; then
        echo "with-xvfb: Xvfb exited before it was ready" >&2
        exit 1
    fi
    sleep 0.05
done
if [ ! -s "$numfile" ]; then
    echo "with-xvfb: Xvfb did not start within 10 s" >&2
    exit 1
fi

export DISPLAY=":$(tr -d '[:space:]' < "$numfile")"

if [ "${VP_XVFB_WM:-}" = openbox ]; then
    if command -v openbox >/dev/null 2>&1; then
        # openbox runs its --startup command once it manages the screen.
        ready="$numfile.wm"
        openbox --sm-disable --startup "touch $ready" >/dev/null 2>&1 &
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
