#!/usr/bin/env bash
# Turns the installed app bundle into a drag-to-install disk image.
#
#   cmake --install build --prefix "$PWD/stage"   # VideoPlayer.app + Qt + libmpv (macdeployqt)
#   packaging/macos/make-dmg.sh stage dist/VideoPlayer-<version>-macos.dmg [--min-macos 13.0]
#
# Steps: rename the bundle to "Video Player.app", drop the code for processors
# the app isn't built for (Qt's files also hold Intel code), check that it needs nothing
# outside itself and the system (check-bundle-libs.py: every library path,
# @rpath included, resolves inside the app or to macOS, and no library is in
# it twice) and runs on the promised macOS version, sign it ad hoc (Apple
# Silicon runs only signed code; this is not a Developer ID signature, see
# README "First launch"), and build the .dmg with a link to /Applications.
#
# VP_PYTHON: the Python 3 to run the check with (default: python3).
set -euo pipefail

STAGE="${1:?usage: make-dmg.sh <install-prefix> <out.dmg> [--min-macos X]}"
DMG="${2:?usage: make-dmg.sh <install-prefix> <out.dmg> [--min-macos X]}"
shift 2
MIN_MACOS=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --min-macos) MIN_MACOS="$2"; shift 2 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
HERE="$(cd "$(dirname "$0")" && pwd)"
APP_NAME="Video Player.app"
BUNDLE_ID="com.videoplayer.app"   # the installed app's

STAGE="$(cd "$STAGE" && pwd)"
if [[ -d "$STAGE/VideoPlayer.app" ]]; then
    [[ ! -e "$STAGE/$APP_NAME" ]] || { echo "both VideoPlayer.app and $APP_NAME in $STAGE" >&2; exit 1; }
    mv "$STAGE/VideoPlayer.app" "$STAGE/$APP_NAME"
fi
APP="$STAGE/$APP_NAME"
[[ -x "$APP/Contents/MacOS/VideoPlayer" ]] || { echo "no app bundle in $STAGE" >&2; exit 1; }
# CMake writes the bundle's Info.plist when it configures, not when it
# builds: a build/bin/VideoPlayer.app deleted and built again has none, and
# signing it failed only at the end ("bundle format unrecognized").
[[ -f "$APP/Contents/Info.plist" ]] || {
    echo "$APP has no Contents/Info.plist: configure the build again (cmake -S . -B build), build, install" >&2
    exit 1
}

echo "== app ID: $BUNDLE_ID"
# The build folder's app is com.videoplayer.app.dev (src/CMakeLists.txt).
plutil -replace CFBundleIdentifier -string "$BUNDLE_ID" "$APP/Contents/Info.plist"

echo "== architectures: only the app's own"
# Qt comes as universal files (Apple Silicon and Intel). An app built for one
# of them never runs the other half, so it goes. Before the signing below.
APP_ARCHS="$(lipo -archs "$APP/Contents/MacOS/VideoPlayer")"
echo "the app: $APP_ARCHS"
if [[ "$APP_ARCHS" != *" "* ]]; then
    while IFS= read -r -d '' f; do
        have="$(lipo -archs "$f" 2>/dev/null)" || continue   # not a Mach-O file
        [[ "$have" != "$APP_ARCHS" ]] || continue
        lipo "$f" -thin "$APP_ARCHS" -output "$f.thin"
        chmod "$(stat -f %Lp "$f")" "$f.thin"
        mv -f "$f.thin" "$f"
        echo "thinned ($have): ${f#"$STAGE/"}"
    done < <(find "$APP" -type f -print0)
fi
echo
echo "== bundle contents"
find "$APP/Contents" -maxdepth 2 | sed "s|$STAGE/||" | sort
echo
echo "== libraries: everything the app loads is inside it or part of macOS"
# Removes LC_RPATH entries that point outside the app (a build folder,
# Homebrew), then resolves every library path the way dyld does. Fails,
# naming each file, on anything that would load from outside the app.
# The signing below comes after, as removing an entry breaks a signature.
"${VP_PYTHON:-python3}" -I "$HERE/check-bundle-libs.py" "$APP" --fix-rpaths

echo
echo "== libraries and minimum macOS"
if [[ -n "$MIN_MACOS" ]]; then
    "$HERE/macho-report.sh" "$APP" --max-minos "$MIN_MACOS"
else
    "$HERE/macho-report.sh" "$APP"
fi
lipo -info "$APP/Contents/MacOS/VideoPlayer"

echo
echo "== ad-hoc signature"
codesign --force --deep --sign - --timestamp=none "$APP"
codesign --verify --deep --strict --verbose=2 "$APP"

echo
echo "== disk image"
mkdir -p "$(dirname "$DMG")"
DMG="$(cd "$(dirname "$DMG")" && pwd)/$(basename "$DMG")"
DMGROOT="$(mktemp -d)"
ditto "$APP" "$DMGROOT/$APP_NAME"
ln -s /Applications "$DMGROOT/Applications"
rm -f "$DMG"
# hdiutil sometimes fails with "Resource busy" on CI machines; try again.
for attempt in 1 2 3 4; do
    if hdiutil create -volname "Video Player" -srcfolder "$DMGROOT" -ov -format UDZO "$DMG"; then
        break
    fi
    [[ $attempt == 4 ]] && exit 1
    echo "hdiutil failed, retrying in 5 s"; sleep 5
done
rm -rf "${DMGROOT:?}"
hdiutil verify "$DMG"
ls -l "$DMG"
