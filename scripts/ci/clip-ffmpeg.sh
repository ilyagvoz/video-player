#!/usr/bin/env bash
# Builds the FFmpeg that the owner's Mac and PC checks make the sample clips
# with (9.1), for the Linux check "Clips with FFmpeg 9.1"
# (.github/workflows/clips-ffmpeg9.yml).
#
#   bash scripts/ci/clip-ffmpeg.sh PREFIX
#
# The version, the source and its SHA-256 are build-macos.sh's own
# (CLIP_FFMPEG_VER, CLIP_FFMPEG_URL, CLIP_FFMPEG_SHA256: the same file as
# Homebrew's ffmpeg formula), and so are the codec libraries it is built with
# (its --enable-lib... options), so the two can't drift apart. If ffmpeg.org
# can't be reached, the same release comes from FFmpeg's own GitHub mirror,
# its tag n<version>, checked by the commit that tag names (CLIP_FFMPEG_TAG
# below; a new version needs its tag's commit here).
#
# Only the parts that the clips use are built (tests/formats/clip_ffmpeg_parts.py:
# their encoders and filters, every muxer and demuxer, and what reading
# each clip's length back as a whole FFmpeg 9.1 reads it needs): about half of
# the time of all of FFmpeg. ffprobe is built too (build-macos.sh leaves it
# out), to read back each clip's length.
#
# PREFIX gets bin/ffmpeg, bin/ffprobe and, in lib/, the codec libraries they
# were linked with (x264, x265, ...), so a later run needs none of those
# packages installed: run them with LD_LIBRARY_PATH=PREFIX/lib.
# The packages needed to build are installed here (apt).
set -euo pipefail

prefix="${1:?usage: $0 PREFIX}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
mac="$root/scripts/local/build-macos.sh"

ver="$(sed -n 's/^CLIP_FFMPEG_VER=\([0-9.]*\).*/\1/p' "$mac")"
sha="$(sed -n 's/^CLIP_FFMPEG_SHA256=\([0-9a-f]*\).*/\1/p' "$mac")"
if [ -z "$ver" ] || [ -z "$sha" ]; then
    echo "error: no CLIP_FFMPEG_VER or CLIP_FFMPEG_SHA256 in $mac" >&2
    exit 1
fi
# The commit of FFmpeg's tag n<ver> (git ls-remote https://github.com/FFmpeg/FFmpeg refs/tags/n<ver>^{}).
declare -A CLIP_FFMPEG_TAG=(
    [9.1]=74e4393595cf2b5857f0da925c4e0dd74ea306e5
)
libs=()
while read -r o; do libs+=("$o"); done < <(grep -o -- '--enable-lib[a-z0-9]*' "$mac" | sort -u)
[ "${#libs[@]}" -gt 0 ] || { echo "error: no --enable-lib options in $mac" >&2; exit 1; }

start=$SECONDS
work="${RUNNER_TEMP:-/tmp}/clip-ffmpeg-$ver"
rm -rf "$work"
mkdir -p "$work/src"

# The codec libraries' headers (Ubuntu's names for build-macos.sh's
# CLIP_FFMPEG_LIBS), and nasm for FFmpeg's own assembly.
bash "$root/scripts/ci/apt-install.sh" nasm pkg-config libx264-dev libx265-dev libvpx-dev \
    libsvtav1enc-dev libopus-dev libmp3lame-dev libvorbis-dev libtheora-dev libspeex-dev \
    > "$work/apt.log" 2>&1 || { tail -n 30 "$work/apt.log"; exit 1; }
echo "clip-ffmpeg: packages installed ($((SECONDS - start)) s)"

tarball="$work/ffmpeg-$ver.tar.xz"
url="https://ffmpeg.org/releases/ffmpeg-$ver.tar.xz"
# At most about a minute on ffmpeg.org (curl restarts --max-time on each try),
# so a stalled server still leaves the fallback and the build their time.
if curl -fsSL --connect-timeout 10 --max-time 30 --retry 1 --retry-delay 2 -o "$tarball" "$url"; then
    got="$(sha256sum "$tarball" | cut -d' ' -f1)"
    if [ "$got" != "$sha" ]; then
        echo "error: $url has SHA-256 $got, not $sha (build-macos.sh's CLIP_FFMPEG_SHA256)" >&2
        exit 1
    fi
    tar -xJf "$tarball" -C "$work/src" --strip-components 1
    echo "clip-ffmpeg: FFmpeg $ver from $url, SHA-256 as pinned ($((SECONDS - start)) s)"
else
    commit="${CLIP_FFMPEG_TAG[$ver]:-}"
    [ -n "$commit" ] || { echo "error: $url could not be fetched, and no tag commit is pinned for $ver" >&2; exit 1; }
    echo "clip-ffmpeg: $url could not be fetched; taking tag n$ver from FFmpeg's GitHub mirror"
    timeout 60 git -c advice.detachedHead=false clone -q --depth 1 --branch "n$ver" https://github.com/FFmpeg/FFmpeg "$work/src"
    got="$(git -C "$work/src" rev-parse HEAD)"
    if [ "$got" != "$commit" ]; then
        echo "error: FFmpeg's tag n$ver is commit $got, not $commit as pinned" >&2
        exit 1
    fi
    echo "clip-ffmpeg: FFmpeg $ver from tag n$ver, commit $commit as pinned ($((SECONDS - start)) s)"
fi

parts=()
while read -r o; do parts+=("$o"); done < <(python3 -I "$root/tests/formats/clip_ffmpeg_parts.py" --source "$work/src")

mkdir -p "$work/build"
# build-macos.sh's options (but ffprobe), then the parts the clips use.
if ! (cd "$work/build" && "$work/src/configure" --prefix="$prefix" \
        --enable-gpl --enable-version3 \
        --disable-doc --disable-ffplay --disable-debug \
        --disable-libxcb --disable-xlib \
        "${libs[@]}" "${parts[@]}" > "$work/configure.log" 2>&1); then
    tail -n 40 "$work/build/ffbuild/config.log" 2>/dev/null || tail -n 40 "$work/configure.log"
    exit 1
fi
# configure only warns about a name it doesn't know: here that is an error.
if grep -i "did not match anything" "$work/configure.log"; then
    echo "error: configure knows no such part (above); see tests/formats/clip_ffmpeg_parts.py" >&2
    exit 1
fi
echo "clip-ffmpeg: configured ($((SECONDS - start)) s)"
make -C "$work/build" -j "$(nproc)" > "$work/make.log" 2>&1 || { tail -n 40 "$work/make.log"; exit 1; }
make -C "$work/build" install > /dev/null
echo "clip-ffmpeg: built and installed in $prefix ($((SECONDS - start)) s)"

# The codec libraries, beside the programs: every library they load but the
# C library's own.
mkdir -p "$prefix/lib"
for bin in "$prefix/bin/ffmpeg" "$prefix/bin/ffprobe"; do
    ldd "$bin" | awk '$2 == "=>" && $3 ~ /^\// {print $3}'
done | sort -u | while read -r lib; do
    case "$(basename "$lib")" in
        libc.so*|libm.so*|libpthread.so*|libdl.so*|librt.so*|ld-linux*) ;;
        *) cp -L "$lib" "$prefix/lib/" ;;
    esac
done
rm -rf "$prefix/share" "$prefix/include" "$prefix/lib/pkgconfig" "$prefix"/lib/*.a
"$prefix/bin/ffmpeg" -hide_banner -version | head -n 1
echo "clip-ffmpeg: $(find "$prefix/lib" -maxdepth 1 -type f | wc -l) libraries kept beside it; $((SECONDS - start)) s in all"
rm -rf "$work"
