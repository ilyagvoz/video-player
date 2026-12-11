#!/usr/bin/env bash
# Installs the app from the .dmg the way a person would (copies it out of the
# mounted image) and plays media files with it, to prove the bundle is
# complete: Qt, libmpv and the codecs all load and decode on this Mac.
#
# Usage: smoke-test.sh <VideoPlayer.dmg> <media file>...
#
# Passes when the app plays every file to the end and exits 0 (--exit-on-end),
# within the time limit, and mpv's log shows that the video went through the
# OpenGL renderer and the sound through an audio output. With a universal app
# and Rosetta present, the Intel half is run too. Also checks that the app
# carries the third-party notices (licence texts), the same text as
# packaging/third-party/THIRD-PARTY-NOTICES-macos.txt, where its Help menu
# looks for them, and the MIDI instrument sounds (TimGM6mb.sf2). A .mid among
# the media files proves MIDI plays: without the sounds it fails to load and
# the app exits 1. A .mod (tracker music) does the same for libopenmpt in
# libmpv (build-libmpv.sh): FFmpeg can't read one without it.
#
# It also proves the installed app is self-contained, twice: check-bundle-libs.py
# resolves every library path in the copied app (no fixing here), and the
# native run is made with DYLD_PRINT_LIBRARIES=1, so dyld lists every image
# it really loads; any image outside the app and macOS (Homebrew, the build
# folder) fails the test. This Mac may well have Homebrew, where an app that
# still points at it would start and play anyway.
#
# Then open-with-test.py asks Launch Services which types Finder's Open With
# offers the installed app for: every type its Info.plist lists, and none of
# .m4p .aa .aax .drc (copy-protected iTunes music, Audible audiobooks, raw
# Dirac), which it can't play. It prints a "not tested:" line instead when
# it can't ask.
#
# Last, finder-open-test.sh opens the first media file in the installed app
# the way Finder does (open -a: LaunchServices and an open-documents Apple
# Event, not the command line), with this run's own settings folder, and
# fails unless it plays to the end; it prints a "not tested:" line instead
# when this Mac's open can't start the app that way. So the first file needs
# a picture and sound.
#
# VP_PYTHON: the Python 3 to run the checks with (default: python3).
set -euo pipefail
EXPECTED_NOTICES="$(cd "$(dirname "$0")/../third-party" && pwd)/THIRD-PARTY-NOTICES-macos.txt"
CHECK_LIBS="$(cd "$(dirname "$0")" && pwd)/check-bundle-libs.py"
PY="${VP_PYTHON:-python3}"

DMG="${1:?usage: smoke-test.sh <dmg> <media>...}"
shift
[[ $# -gt 0 ]] || { echo "no media files given" >&2; exit 2; }
MEDIA=()
for m in "$@"; do MEDIA+=("$(cd "$(dirname "$m")" && pwd)/$(basename "$m")"); done

WORK="$(mktemp -d)"
MNT="$WORK/mnt"
# Settings of its own, so this run never changes the window size, place or
# volume that the person's own copy keeps in the Mac's preferences.
export VP_SETTINGS_DIR="$WORK/settings"
mkdir -p "$MNT" "$WORK/Applications"
cleanup() { hdiutil detach "$MNT" -quiet -force 2>/dev/null || true; }
trap cleanup EXIT

sw_vers
hdiutil attach "$DMG" -nobrowse -readonly -mountpoint "$MNT"
ls -la "$MNT"
[[ -L "$MNT/Applications" ]] || { echo "the disk image has no Applications link" >&2; exit 1; }
ditto "$MNT/Video Player.app" "$WORK/Applications/Video Player.app"
# A just-mounted image can be "Resource busy" for a few seconds (Spotlight
# reads it): try again, and only then force (this run's own read-only mount).
for attempt in 1 2 3 4 5; do
    if hdiutil detach "$MNT" -quiet; then break; fi
    if [[ $attempt == 5 ]]; then hdiutil detach "$MNT" -quiet -force; break; fi
    echo "hdiutil detach failed, retrying in 3 s"; sleep 3
done
trap - EXIT

APP="$WORK/Applications/Video Player.app"
BIN="$APP/Contents/MacOS/VideoPlayer"
codesign --verify --deep --strict "$APP"

echo "== libraries of the installed app"
"$PY" -I "$CHECK_LIBS" "$APP"

echo "== third-party notices"
NOTICES="$APP/Contents/Resources/THIRD-PARTY-NOTICES.txt"
[[ -f "$NOTICES" ]] || { echo "error: the app has no $NOTICES" >&2; exit 1; }
cmp "$NOTICES" "$EXPECTED_NOTICES" || { echo "error: the app's notices differ from $EXPECTED_NOTICES" >&2; exit 1; }
for want in "GNU General Public License, version 2" "GNU Lesser General Public License, version 2.1" \
            "GNU Lesser General Public License, version 3" "GNU General Public License, version 3" \
            "FFmpeg" "libplacebo" "libopenmpt" "Qt Core" "TinySoundFont" "TimGM6mb"; do
    grep -qF "$want" "$NOTICES" || { echo "error: the notices do not mention \"$want\"" >&2; exit 1; }
done
found="$("$BIN" --notices-path)" || { echo "error: the app did not find its notices (got: $found)" >&2; exit 1; }
[[ "$found" -ef "$NOTICES" ]] || { echo "error: the app looks for its notices at $found" >&2; exit 1; }
echo "ok: $(wc -c < "$NOTICES" | tr -d ' ') bytes of notices in the app, found by the app at $found"

echo "== MIDI instrument sounds"
SOUNDFONT="$APP/Contents/Resources/TimGM6mb.sf2"
EXPECTED_SOUNDFONT="$(cd "$(dirname "$0")/../../resources/soundfonts" && pwd)/TimGM6mb.sf2"
[[ -f "$SOUNDFONT" ]] || { echo "error: the app has no $SOUNDFONT" >&2; exit 1; }
cmp "$SOUNDFONT" "$EXPECTED_SOUNDFONT" || { echo "error: the app's TimGM6mb.sf2 differs from $EXPECTED_SOUNDFONT" >&2; exit 1; }
echo "ok: MIDI instrument sounds in the app ($(wc -c < "$SOUNDFONT" | tr -d ' ') bytes)"

run_once() {   # run_once <label> [arch -x86_64]
    local label="$1"; shift
    local log="$WORK/$label.log" dyld=0
    echo "== playing ${#MEDIA[@]} files ($label)"
    # Qt logs to stderr only when asked to (else to the unified log).
    if [[ $# -eq 0 ]]; then
        # Native run: dyld lists each image it loads on stderr. Set here by
        # this shell, not through env or arch: macOS strips DYLD_* variables
        # from the environment of its own protected programs.
        dyld=1
        DYLD_PRINT_LIBRARIES=1 QT_FORCE_STDERR_LOGGING=1 VP_MPV_LOG=info \
            "$BIN" --exit-on-end --mpv-option ao=null "${MEDIA[@]}" >"$log" 2>&1 &
    else
        QT_FORCE_STDERR_LOGGING=1 VP_MPV_LOG=info \
            "$@" "$BIN" --exit-on-end --mpv-option ao=null "${MEDIA[@]}" >"$log" 2>&1 &
    fi
    local pid=$! waited=0
    while kill -0 "$pid" 2>/dev/null; do
        if (( waited >= 120 )); then
            kill -9 "$pid" 2>/dev/null || true
            show_log "$log"
            echo "error: the app did not finish within 120 s ($label)" >&2
            return 1
        fi
        sleep 1; waited=$((waited + 1))
    done
    local rc=0
    wait "$pid" || rc=$?
    show_log "$log"
    if [[ $rc != 0 ]]; then
        echo "error: the app exited with code $rc ($label)" >&2
        return 1
    fi
    if ! grep -Eq 'VO: \[libmpv\] [0-9]+x[0-9]+' "$log"; then
        echo "error: no video was drawn through libmpv's OpenGL renderer ($label)" >&2
        return 1
    fi
    if ! grep -Eq 'AO: \[null\]' "$log"; then
        echo "error: no sound was decoded ($label)" >&2
        return 1
    fi
    if [[ $dyld == 1 ]]; then
        echo "== what the app loaded ($label)"
        "$PY" -I "$CHECK_LIBS" "$APP" --dyld-log "$log" || return 1
    fi
    echo "ok: $label played everything in ${waited} s"
}

# The app's log without dyld's list of loaded images (hundreds of lines).
show_log() { grep -Ev '^dyld\[[0-9]+\]: ' "$1" || true; }

run_once native
if lipo -archs "$BIN" | grep -qw x86_64 && [[ "$(uname -m)" == arm64 ]]; then
    if arch -x86_64 /usr/bin/true 2>/dev/null; then
        run_once intel-rosetta arch -x86_64
    else
        echo "note: Rosetta is not installed here; the Intel half was not run"
    fi
fi
echo "== Finder's Open With list"
"$PY" -I "$(dirname "$0")/open-with-test.py" "$APP"
"$(dirname "$0")/finder-open-test.sh" "$APP" "${MEDIA[0]}"
rm -rf "${WORK:?}"
