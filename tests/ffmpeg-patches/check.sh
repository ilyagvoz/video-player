#!/usr/bin/env bash
# Proves Video Player's FFmpeg patches on Linux, with the same FFmpeg as the
# Mac's libmpv: the version and source that packaging/macos/build-libmpv.sh
# pins (FFMPEG_VER, FFMPEG_SHA256), with the same patches applied by the same
# script (packaging/ffmpeg-patches/apply.sh).
#
#   bash tests/ffmpeg-patches/check.sh [WORK_DIR]
#
# What it checks:
#   0001-dhav-reset-time-after-seek.patch: Dahua .dav exports. dhav_seek.c
#   plays a 100 s export (make_dav.py) and skips ahead and back as mpv does;
#   every skip must land within 2 s of its time. Then the patch is taken out
#   again (only dhav.c is rebuilt) and the same run must fail: a skip ahead
#   past what was read lands 65.5 s late without it. If it doesn't fail, the
#   FFmpeg version pinned has fixed this itself, or the check no longer
#   reaches the fault: either way this script fails, and says so.
#
# Only the part of FFmpeg the check uses is built (libavformat with the .dav
# reader, and what it needs): FFmpeg's own seek code (seek.c), and its .dav
# reader, are the same code as in the Mac's whole FFmpeg. No decoding, so no
# codec libraries, nasm or packages beyond a C compiler, make and Python.
#
# Source: ffmpeg.org's release tarball, checked by build-libmpv.sh's
# SHA-256; if ffmpeg.org can't be reached, FFmpeg's GitHub mirror at the tag
# n<version>, checked by the commit pinned below.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
here="$root/tests/ffmpeg-patches"
mac="$root/packaging/macos/build-libmpv.sh"
patches="$root/packaging/ffmpeg-patches"
work="${1:-${RUNNER_TEMP:-/tmp}/ffmpeg-patches-check}"
start=$SECONDS

ver="$(sed -n 's/^FFMPEG_VER=\([0-9.]*\).*/\1/p' "$mac")"
sha="$(sed -n 's/^FFMPEG_SHA256=\([0-9a-f]*\).*/\1/p' "$mac")"
[[ -n $ver && -n $sha ]] || { echo "error: no FFMPEG_VER or FFMPEG_SHA256 in $mac" >&2; exit 1; }
# The commit of FFmpeg's tag n<ver> (git ls-remote https://github.com/FFmpeg/FFmpeg refs/tags/n<ver>).
declare -A FFMPEG_TAG=(
    [8.0.4]=254f19d922331abe208bd4f0b7df0fb0d493fd4a
)

case "$work" in /|"$HOME"|"$root") echo "error: refusing to use $work as the work folder" >&2; exit 1 ;; esac
rm -rf "$work"
mkdir -p "$work/src" "$work/build"
src="$work/src" build="$work/build"

# --- FFmpeg's source, as the Mac's build gets it -------------------------------
tarball="$work/ffmpeg-$ver.tar.xz"
url="https://ffmpeg.org/releases/ffmpeg-$ver.tar.xz"
if curl -fsSL --connect-timeout 10 --max-time 30 --retry 1 --retry-delay 2 -o "$tarball" "$url"; then
    got="$(sha256sum "$tarball" | cut -d' ' -f1)"
    if [[ $got != "$sha" ]]; then
        echo "error: $url has SHA-256 $got, not $sha (build-libmpv.sh's FFMPEG_SHA256)" >&2
        exit 1
    fi
    tar -xJf "$tarball" -C "$src" --strip-components 1
    echo "FFmpeg $ver from $url, SHA-256 as pinned ($((SECONDS - start)) s)"
else
    commit="${FFMPEG_TAG[$ver]:-}"
    [[ -n $commit ]] || { echo "error: $url could not be fetched, and no tag commit is pinned for $ver" >&2; exit 1; }
    echo "$url could not be fetched; taking tag n$ver from FFmpeg's GitHub mirror"
    timeout 120 git -c advice.detachedHead=false clone -q --depth 1 --branch "n$ver" https://github.com/FFmpeg/FFmpeg "$src"
    got="$(git -C "$src" rev-parse HEAD)"
    [[ $got == "$commit" ]] || { echo "error: FFmpeg's tag n$ver is commit $got, not $commit as pinned" >&2; exit 1; }
    echo "FFmpeg $ver from tag n$ver, commit $commit as pinned ($((SECONDS - start)) s)"
fi

bash "$patches/apply.sh" "$src"

# --- the part of FFmpeg the check uses ------------------------------------------
jobs="$(nproc 2>/dev/null || echo 4)"
(cd "$build" && "$src/configure" \
    --disable-everything --enable-demuxer=dhav --enable-protocol=file \
    --disable-programs --disable-doc --disable-debug --disable-autodetect \
    --disable-x86asm --disable-network \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --enable-static --disable-shared) > "$work/configure.log" 2>&1 \
    || { tail -n 30 "$work/configure.log"; exit 1; }
echo "configured ($((SECONDS - start)) s)"

libs=(libavformat/libavformat.a libavcodec/libavcodec.a libavutil/libavutil.a)
build_check() {   # (re)builds the libraries (only what changed) and dhav_seek
    make -C "$build" -j "$jobs" "${libs[@]}" > "$work/make.log" 2>&1 \
        || { tail -n 30 "$work/make.log"; exit 1; }
    cc -O1 -Wall -I"$build" -I"$src" "$here/dhav_seek.c" -o "$work/dhav_seek" \
        "${libs[@]/#/$build/}" -lm -lpthread
}
build_check
echo "built ($((SECONDS - start)) s)"

python3 -I "$here/make_dav.py" "$work/export.dav" 100

# --- with the patch: every skip lands -------------------------------------------
echo "== FFmpeg $ver with Video Player's patches (as the Mac's libmpv)"
rc=0
"$work/dhav_seek" "$work/export.dav" || rc=$?
if [[ $rc -ne 0 ]]; then
    echo "::error::With the patches, a skip in a .dav export lands off (or the check failed: exit $rc)."
    exit 1
fi

# --- without it: the same skips land off ----------------------------------------
dhav_patch="$patches/0001-dhav-reset-time-after-seek.patch"
patch -p1 -R -s -d "$src" -i "$dhav_patch"
build_check
echo "== FFmpeg $ver without $(basename "$dhav_patch")"
rc=0
"$work/dhav_seek" "$work/export.dav" || rc=$?
if [[ $rc -eq 0 ]]; then
    echo "::error::Without $(basename "$dhav_patch") every skip lands too: FFmpeg $ver may have fixed this itself (then drop the patch), or this check no longer reaches the fault."
    exit 1
elif [[ $rc -ne 1 ]]; then
    echo "::error::Without the patch the check failed to run (exit $rc), so it proved nothing."
    exit 1
fi
echo "As expected: without the patch a skip lands off; with it every skip lands ($((SECONDS - start)) s)."
