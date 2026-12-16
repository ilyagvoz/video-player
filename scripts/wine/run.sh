#!/usr/bin/env bash
# Runs a Windows program under Wine the way build-and-test.sh's checks run
# it: in that script's Wine prefix, with its fonts (scripts/wine/fonts.sh).
# For runs by hand after that script, in place of plain `wine`:
#
#   scripts/wine/run.sh                     # the installed app
#   scripts/wine/run.sh 'C:\vp-test\Video Player\VideoPlayer.exe' --exit-on-end \
#       --mpv-option=ao=pcm '--mpv-option=ao-pcm-file=Z:\tmp\out.wav' 'Z:\tmp\clip.amf'
#   scripts/wine/run.sh build-wine/build/bin/tst_playlist.exe
#
# Plain `wine` there, without those fonts, made the app grow to many GB in
# its first starts (fonts.sh says why). After plain `wine` starts, this
# settles Wine's font list on those fonts again first, in up to 5 short Wine
# sessions, and fails while another Wine program there keeps a session up
# with another font list. DISPLAY is yours to set: the checks'
# X server ends with them (Xvfb :93 -screen 0 1920x1080x24 & export DISPLAY=:93).
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${VP_WINE_WORK:-$REPO/build-wine}"
export WINEPREFIX="$WORK/wineprefix" WINEARCH=win64 WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-mscoree,mshtml=}"
[ -f "$WINEPREFIX/system.reg" ] || {
    echo "no Wine prefix at $WINEPREFIX: run scripts/wine/build-and-test.sh first (same VP_WINE_WORK)" >&2; exit 1; }
# Wine 9.0 fails to start on Linux without it (build-and-test.sh). Not made
# elsewhere: a Mac runs this script only in its test, with stand-ins.
rt="/run/user/$(id -u)"
if [ "$(uname)" = Linux ] && [ ! -d "$rt" ]; then
    { mkdir -p "$rt" && chmod 700 "$rt"; } 2>/dev/null || echo "can't make $rt, which Wine 9.0 needs to start" >&2
fi
# shellcheck source=fonts.sh
. "$REPO/scripts/wine/fonts.sh"
check_fonts
[ $# -gt 0 ] || set -- 'C:\vp-test\Video Player\VideoPlayer.exe'
exec wine "$@"
