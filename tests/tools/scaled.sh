#!/usr/bin/env bash
# Runs a Qt Test program at a display scaling, in a home folder of its own.
#
#   tests/tools/scaled.sh SCALE PROGRAM [QTEST-ARGS...]
#
# SCALE is Qt's QT_SCALE_FACTOR (1.25 is 125 %), so the program sees a screen
# the way it would at that Windows display scaling or on a Retina Mac (2):
# logical pixels, with each one SCALE physical pixels. The home folder keeps
# its saved settings apart from the other window tests running beside it.
# VP_SCREEN_PIXELS=1 has tst_window_size check the pixels on the screen too.
set -euo pipefail

if [ "$#" -lt 2 ]; then
    echo "usage: $0 SCALE PROGRAM [QTEST-ARGS...]" >&2
    exit 2
fi
scale="$1"; program="$2"; shift 2

home="$(mktemp -d)"
trap 'rm -rf "$home"' EXIT
export HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" \
       XDG_DATA_HOME="$home/.local/share"
export QT_SCALE_FACTOR="$scale" VP_SCREEN_PIXELS=1
echo "scaled: $program at ${scale}x"
"$program" "$@"
