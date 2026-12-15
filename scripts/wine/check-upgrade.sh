#!/usr/bin/env bash
# Upgrade and uninstall check for the Windows installer, under Wine, on Linux.
# Run scripts/wine/build-and-test.sh first (same VP_WINE_WORK): this uses its
# app build, install folder, Wine prefix and Inno Setup. About 3 minutes more.
#
#   scripts/wine/check-upgrade.sh
#   scripts/wine/check-upgrade.sh --new-ref f457692     # an older installer script as the "new" one
#   scripts/wine/check-upgrade.sh --release e062684=/path/VideoPlayer-...-setup-e062684.exe
#
# It makes four installers from the same app build and runs
# scripts/wine/check-upgrade.py on them:
#   - an "older build" (version 0.0.9), from the installer script at --old-ref
#     (default: this checkout, so it keeps the list of the player's files,
#     VideoPlayer.files, as every installer does from now on), that ships two
#     files the new one doesn't: old-only.dll in the program folder and
#     imageformats/qoldformat.dll, and whose VideoPlayer.exe and Qt6Core.dll
#     differ from the new ones
#   - the new build, from the installer script at --new-ref (default: this
#     checkout, as it is on disk)
#   - two "legacy" older builds (0.0.9) from the installer script at
#     --legacy-ref (default: f457692, the script of every installer made
#     before the upgrade step was added, which keeps no list): one of the
#     older build's files, one of the new build's
# then installs the older build, runs it so it saves a window size and a
# volume, installs the new build over it as a double-click would, checks
# settings, files, "Open with", the Start menu shortcut and the version, and
# uninstalls; then installs the older build again and, with it open and
# playing, installs the new build over it; (as root, on a small disk
# mounted for it) lets an upgrade fail half way for want of space; puts the
# person's own files and another program's in the program folder before an
# upgrade, which must keep them; kills a setup half way and runs it again,
# which must delete the set-aside copy; and upgrades the two legacy builds.
# Each --release adds
# the same upgrade from a real older installer (no while-open step).
#
# Not part of GitHub's checks: Wine runs take far longer than the few
# minutes those may use.

set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${VP_WINE_WORK:-$REPO/build-wine}"
XDISPLAY="${VP_WINE_DISPLAY:-:94}"
SCREEN="${VP_WINE_SCREEN:-1920x1080}"
OLD_REF=worktree
NEW_REF=worktree
LEGACY_REF=f457692
RELEASES=()
while [ $# -gt 0 ]; do
    case "$1" in
        --old-ref) OLD_REF="$2"; shift ;;
        --new-ref) NEW_REF="$2"; shift ;;
        --legacy-ref) LEGACY_REF="$2"; shift ;;
        --release) RELEASES+=("$2"); shift ;;
        -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done

STAGE="$WORK/stage"
UP="$WORK/upgrade"
export WINEPREFIX="$WORK/wineprefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES="mscoree,mshtml="
# the fonts build-and-test.sh's checks run with (its emoji_font)
[ -f "$WORK/fontconfig/fonts.conf" ] && export FONTCONFIG_FILE="$WORK/fontconfig/fonts.conf"
ISCC="$WINEPREFIX/drive_c/InnoSetup/ISCC.exe"
for need in "$STAGE/VideoPlayer.exe" "$ISCC"; do
    [ -e "$need" ] || { echo "missing $need: run scripts/wine/build-and-test.sh first (same VP_WINE_WORK)" >&2; exit 1; }
done
VERSION=$(sed -n 's/^ *VERSION \([0-9.]*\)$/\1/p' "$REPO/CMakeLists.txt" | head -1)
winpath() { echo "Z:$(realpath "$1" | sed 's|/|\\|g')"; }

rm -rf "$UP"; mkdir -p "$UP"

# The installer script at a commit (or this checkout), for a version.
script_at() {   # script_at <ref> <version> <out dir>
    local ref="$1" version="$2" out="$3" src="$3/src"
    local f files=(packaging/windows/VideoPlayer.iss.in packaging/macos/Info.plist.in cmake/FileTypes.cmake)
    mkdir -p "$src/packaging/windows" "$src/packaging/macos" "$src/cmake" "$src/resources/icons/app"
    [ "$ref" = worktree ] || git -C "$REPO" cat-file -e "$ref^{commit}" 2>/dev/null || git -C "$REPO" fetch -q --depth 1 origin "$ref"
    for f in "${files[@]}"; do
        if [ "$ref" = worktree ]; then cp "$REPO/$f" "$src/$f"; else git -C "$REPO" show "$ref:$f" > "$src/$f"; fi
    done
    cp "$REPO/resources/icons/app/icon.ico" "$src/resources/icons/app/" 2>/dev/null || true
    cmake -DVP_SOURCE_DIR="$src" -DVP_OUT_DIR="$out" -DVP_VERSION="$version" -P "$src/cmake/FileTypes.cmake"
    # Linux paths in the script: under Wine the Linux root is drive Z:
    sed -i 's|^\(SetupIconFile=\)/|\1Z:/|' "$out/VideoPlayer.iss"
}
make_setup() {   # make_setup <iss dir> <stage> <out dir>
    mkdir -p "$3"
    wine "$ISCC" /Q "/DStageDir=$(winpath "$2")" "/O$(winpath "$3")" "$(winpath "$1/VideoPlayer.iss")"
    ls "$3"/*-setup.exe
}

echo "=== installers"
# The older build: the same app, two more files, an older version number.
cp -a "$STAGE" "$UP/old-stage"
plugin=$(ls "$STAGE"/imageformats/*.dll | head -1)   # any Qt image plugin, under a name of its own
cp "$plugin" "$UP/old-stage/imageformats/qoldformat.dll"
printf 'a file only the older build shipped\n' > "$UP/old-stage/old-only.dll"
# Its own copies of the app and of Qt's core (a few bytes added at the end,
# which Windows ignores), so the checks can tell which version each file is.
for f in VideoPlayer.exe Qt6Core.dll; do printf 'older build' >> "$UP/old-stage/$f"; done
script_at "$OLD_REF" 0.0.9 "$UP/old-script"
make_setup "$UP/old-script" "$UP/old-stage" "$UP/old-dist"
script_at "$NEW_REF" "$VERSION" "$UP/new-script"
make_setup "$UP/new-script" "$STAGE" "$UP/new-dist"
script_at "$LEGACY_REF" 0.0.9 "$UP/legacy-script"
make_setup "$UP/legacy-script" "$UP/old-stage" "$UP/legacy-extra-dist"
make_setup "$UP/legacy-script" "$STAGE" "$UP/legacy-same-dist"
OLD_SETUP=$(ls "$UP"/old-dist/*-setup.exe)
NEW_SETUP=$(ls "$UP"/new-dist/*-setup.exe)
OLDS=(--old "older-build=$OLD_SETUP")
for r in "${RELEASES[@]}"; do OLDS+=(--old "release-$r"); done

echo "=== checks (installer script: older $OLD_REF, new $NEW_REF, legacy $LEGACY_REF)"
Xvfb "$XDISPLAY" -screen 0 "${SCREEN}x24" >/dev/null 2>&1 & XVFB_PID=$!
export DISPLAY="$XDISPLAY"
sleep 1
openbox --sm-disable >/dev/null 2>&1 & OPENBOX_PID=$!
export VP_WINE_WINDOW_MANAGER=openbox   # as in build-and-test.sh's xstart()
sleep 1
tint2 >/dev/null 2>&1 & TINT2_PID=$!
sleep 2
# A small disk for the failed-upgrade check: room for the older build and
# 45 MB, not for a second copy (needs root, for mount).
SMALL="$WINEPREFIX/drive_c/vp-small"
SMALL_ARGS=()
mkdir -p "$SMALL"
if mountpoint -q "$SMALL" || mount -t tmpfs -o size=$(( $(du -sm "$UP/old-stage" | cut -f1) + 45 ))m tmpfs "$SMALL" 2>/dev/null; then
    SMALL_ARGS=(--small-disk "$SMALL")
else
    echo "note: can't mount a small disk (not root?): the failed-upgrade check is skipped"
fi
stop() {
    wineserver -k 2>/dev/null || true; kill "$TINT2_PID" "$OPENBOX_PID" "$XVFB_PID" 2>/dev/null || true
    if mountpoint -q "$SMALL"; then umount "$SMALL" || true; fi
}
trap stop EXIT
set +e
/usr/bin/python3 "$REPO/scripts/wine/check-upgrade.py" "${OLDS[@]}" --new "$NEW_SETUP" --new-stage "$STAGE" \
    --legacy-extra "$(ls "$UP"/legacy-extra-dist/*-setup.exe)" --legacy-same "$(ls "$UP"/legacy-same-dist/*-setup.exe)" \
    --new-version "$VERSION" --old-stage "$UP/old-stage" "${SMALL_ARGS[@]}" --clip "$REPO/tests/data/clip_30s.mp4" --out "$UP/results" 2>&1 | tee "$UP/results.log"
rc=${PIPESTATUS[0]}
set -e
echo "Results: $UP/results (results.log, upgrade-checks.json, the setup logs)"
if [ "$rc" -eq 0 ]; then echo PASS; else echo FAIL; fi
exit "$rc"
