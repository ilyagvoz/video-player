#!/usr/bin/env bash
# Builds Video Player's own libmpv for 64-bit Windows, on Linux, by the Mac's
# recipe (packaging/macos/build-libmpv.sh): FFmpeg with Video Player's own
# fixes (packaging/ffmpeg-patches, applied by the same apply.sh), dav1d,
# libopenmpt, the libass stack, libplacebo (OpenGL) and mpv, all linked into
# one self-contained libmpv-2.dll, as in the ready-made package the Windows
# build uses by default (shinchiro's mpv-dev, scripts/ci/get-libmpv-windows.ps1).
# Why: that package's FFmpeg lacks the fixes, so skips in big Dahua camera
# exports (.dav) go wrong on Windows (packaging/windows/LIBMPV.md).
#
#   packaging/windows/build-libmpv.sh [--out DIR] [--no-patches]
#   packaging/windows/build-libmpv.sh --print-pins   # what it would build
#
# Result, in DIR (default: build-libmpv-windows/ in the checkout):
#   libmpv-windows-x64-<id>.7z              the package: libmpv-2.dll,
#       libmpv.dll.a (MinGW), mpv.def (for MSVC's lib.exe), include/mpv/*.h,
#       VIDEO-PLAYER-ENGINE.txt (what is inside), licenses/
#   libmpv-windows-x64-<id>.7z.sha256       its SHA-256, the line the
#       Windows build pins (get-libmpv-windows.ps1, $OwnSha256)
#   libmpv-windows-x64-<id>-sources.tar.xz  every source built, as built, and
#       this recipe: FFmpeg's and mpv's licences ask for the source beside
#       a binary, so it goes wherever the package goes
#   package/                                the package, unpacked
# where <id> names mpv's commit, FFmpeg's version and the patches' id.
#
# Needs: Linux x86-64 (Ubuntu 24.04 tested), meson, ninja, nasm, pkgconf,
# perl, python3, git, make, curl, xz, 7z, patch. About 10 minutes on 4
# cores: too long for GitHub's Linux runners within the owner's 5-minute
# rule, so a person or a Claude session runs it, never CI.
#
# Every source is pinned: the versions the Mac build pins are read from its
# script, so the two can't drift; this script pins, for each, the commit of
# its release tag (sources from GitHub, where the project has its official
# mirror) or the release file's SHA-256 (the Mac's, for the same file).
# When the Mac's script moves a version, this script stops until the commit
# for that version is put here. The compiler (llvm-mingw) is the Wine
# check's (scripts/wine/build-and-test.sh), read from there.
#
# Reproducible: the same sources give the same package, byte for byte, at
# any path (no time stamps or build paths inside), so anyone can rebuild a
# published package and compare its SHA-256.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
MAC="$REPO/packaging/macos/build-libmpv.sh"
WINE_SH="$REPO/scripts/wine/build-and-test.sh"
PATCHES="$REPO/packaging/ffmpeg-patches"
OUT="$REPO/build-libmpv-windows"
WITH_PATCHES=1
PRINT_PINS=0
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"   # a Mac (--print-pins in its test list) has no nproc
RECIPE=3   # raise when this script changes what it builds, so the name changes

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --no-patches) WITH_PATCHES=0; shift ;;   # for checking that the fixes matter
        --print-pins) PRINT_PINS=1; shift ;;     # print every pin and the package name, build nothing
        -h|--help) sed -n '2,43p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

# --- pins -----------------------------------------------------------------------
pin_from() {  # pin_from <file> <NAME>: the value of NAME=... in a shell script
    local v; v="$(sed -n "s/^$2=\([^ #]*\).*/\1/p" "$1" | head -n1)"
    [[ -n $v ]] || { echo "error: no $2 in $1" >&2; exit 1; }
    printf '%s' "$v"
}
FFMPEG_VER=$(pin_from "$MAC" FFMPEG_VER)
MPV_VER=$(pin_from "$MAC" MPV_VER)
MPV_COMMIT=$(pin_from "$MAC" MPV_COMMIT)
LIBPLACEBO_VER=$(pin_from "$MAC" LIBPLACEBO_VER)
LIBPLACEBO_COMMIT=$(pin_from "$MAC" LIBPLACEBO_COMMIT)
DAV1D_VER=$(pin_from "$MAC" DAV1D_VER)
LIBOPENMPT_VER=$(pin_from "$MAC" LIBOPENMPT_VER)
FREETYPE_VER=$(pin_from "$MAC" FREETYPE_VER)
FRIBIDI_VER=$(pin_from "$MAC" FRIBIDI_VER)
FRIBIDI_SHA256=$(pin_from "$MAC" FRIBIDI_SHA256)
HARFBUZZ_VER=$(pin_from "$MAC" HARFBUZZ_VER)
HARFBUZZ_SHA256=$(pin_from "$MAC" HARFBUZZ_SHA256)
LIBASS_VER=$(pin_from "$MAC" LIBASS_VER)
LIBASS_SHA256=$(pin_from "$MAC" LIBASS_SHA256)
LLVM_MINGW_TAG=$(pin_from "$WINE_SH" LLVM_MINGW_TAG)
LLVM_MINGW_SHA256=$(pin_from "$WINE_SH" LLVM_MINGW_SHA256)
LLVM_MINGW_ASSET="llvm-mingw-${LLVM_MINGW_TAG}-ucrt-ubuntu-20.04-x86_64.tar.xz"
# The LLVM that llvm-mingw's clang was built from (its --version names the
# commit; checked in toolchain). Its runtime libraries linked into the DLL
# (libc++, libc++abi, libunwind, compiler-rt) each carry a licence file of
# their own, not LLVM's general one that llvm-mingw ships: those four files,
# from LLVM's source at that commit, by their SHA-256.
LLVM_VER=17.0.6
LLVM_COMMIT=6009708b4367171ccdbf4b5905cb6a803753fe18   # llvm/llvm-project llvmorg-17.0.6
# LLVM_LICENCE_SHA256: each runtime's licence file, by its folder. A case
# table, as TAG_COMMIT below is, not an associative array (bash 4):
# --print-pins runs on the Mac too (windows_engine_pins, in the Mac's test
# list), whose /bin/bash is 3.2.
llvm_licence_sha256() {  # llvm_licence_sha256 <runtime folder>
    case "$1" in
        libcxx)      echo 539dd7aed86e8a4f12cbdd0e6c50c189c7d74847e4fecc64ce2c6ee3a01da38b ;;
        libcxxabi)   echo e2b35be49f7284a45b7baca8fc7b3ab7440e7902392b2528a457816b5bb2a15c ;;
        libunwind)   echo b5efebcaca80879234098e52d1725e6d9eb8fb96a19fce625d39184b705f7b6d ;;
        compiler-rt) echo 1a8f1058753f1ba890de984e48f0242a3a5c29a6a8f2ed9fd813f36985387e8d ;;
        *) echo "error: no LLVM_LICENCE_SHA256 for $1 in $0" >&2; exit 1 ;;
    esac
}
LLVM_RUNTIMES="libcxx libcxxabi libunwind compiler-rt"

# TAG_COMMIT: the commit of each release tag, for the version it belongs to
# (git ls-remote <repo> refs/tags/<tag> '<tag>^{}': the commit line). A case
# table, not an associative array: see LLVM_LICENCE_SHA256 above.
tag_commit() {  # tag_commit <name> <version>
    local c
    case "$1-$2" in
        ffmpeg-8.0.4)      c=254f19d922331abe208bd4f0b7df0fb0d493fd4a ;;  # FFmpeg/FFmpeg n8.0.4
        dav1d-1.5.1)       c=42b2b24fb8819f1ed3643aa9cf2a62f03868e3aa ;;  # videolan/dav1d 1.5.1
        freetype-2.15.0)   c=37515cf56ba3349656049edbed89ffc6f6466f2d ;;  # freetype/freetype VER-2-15-0
        libopenmpt-0.8.11) c=d11e2f5b83686aba96e8d100fa25463ba819e5f7 ;;  # OpenMPT/openmpt libopenmpt-0.8.11
        *)                 c="" ;;
    esac
    [[ -n $c ]] || { echo "error: no commit pinned for $1 $2 (the Mac's version) in TAG_COMMIT of $0" >&2; exit 1; }
    printf '%s' "$c"
}
FFMPEG_COMMIT=$(tag_commit ffmpeg "$FFMPEG_VER")
DAV1D_COMMIT=$(tag_commit dav1d "$DAV1D_VER")
FREETYPE_COMMIT=$(tag_commit freetype "$FREETYPE_VER")
LIBOPENMPT_COMMIT=$(tag_commit libopenmpt "$LIBOPENMPT_VER")
# Windows only (the Mac uses its system's zlib, and has no ANGLE).
ZLIB_VER=1.3.1
ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23   # as zlib.net publishes it
# ANGLE's EGL and KHR headers (headers only; shinchiro's package has them
# too): at mpv's pinned commit, hardware decoding (d3d-hwaccel) links only
# when mpv's Direct3D 11 output or its ANGLE support is built, as both bring
# d3d11_helpers.c, which vf_d3d11vpp.c needs; the Direct3D 11 output needs
# shaderc and SPIRV-Cross, and the app draws through OpenGL, so: ANGLE.
ANGLE_COMMIT=b81cd400f4feb1cee6e8e8916ecd52c0abf8152a

PATCH_ID=none
[[ $WITH_PATCHES == 1 ]] && PATCH_ID="$(bash "$PATCHES/apply.sh" --id)"
ID="mpv-${MPV_COMMIT:0:10}-ffmpeg-$FFMPEG_VER-patches-$PATCH_ID-r$RECIPE"
NAME="libmpv-windows-x64-$ID"

if [[ $PRINT_PINS == 1 ]]; then
    for v in FFMPEG_VER FFMPEG_COMMIT MPV_VER MPV_COMMIT LIBPLACEBO_VER LIBPLACEBO_COMMIT DAV1D_VER DAV1D_COMMIT \
             LIBOPENMPT_VER LIBOPENMPT_COMMIT FREETYPE_VER FREETYPE_COMMIT FRIBIDI_VER FRIBIDI_SHA256 \
             HARFBUZZ_VER HARFBUZZ_SHA256 LIBASS_VER LIBASS_SHA256 ZLIB_VER ZLIB_SHA256 ANGLE_COMMIT \
             LLVM_MINGW_TAG LLVM_MINGW_SHA256 LLVM_VER LLVM_COMMIT PATCH_ID NAME; do
        printf '%s=%s\n' "$v" "${!v}"
    done
    exit 0
fi

[[ "$(uname -s)-$(uname -m)" == Linux-x86_64 ]] || { echo "error: this runs on Linux x86-64" >&2; exit 1; }
for c in meson ninja nasm pkg-config perl python3 git make curl xz 7z patch sha256sum; do
    command -v "$c" >/dev/null || { echo "error: missing $c" >&2; exit 1; }
done
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
case "$OUT" in /|"$HOME"|"$REPO") echo "error: refusing to use $OUT as the output folder" >&2; exit 1 ;; esac
SRC="$OUT/src"; BUILD="$OUT/build"; PREFIX="$OUT/prefix"; PKG="$OUT/package"; DL="$OUT/downloads"
mkdir -p "$SRC" "$DL"
H=x86_64-w64-mingw32
T0=$SECONDS
log() { printf '\n=== %s (%d s)\n' "$*" $((SECONDS - T0)); }
STEPS="$OUT/times.txt"; : > "$STEPS"
step() { local n=$1 t=$SECONDS; shift; log "$n"; "$@"; printf '%-12s %5d s\n' "$n" $((SECONDS - t)) | tee -a "$STEPS"; }
fresh_dir() {  # fresh_dir <dir below $OUT>
    case "$1" in "$OUT"/?*) ;; *) echo "refusing to clear $1" >&2; exit 1 ;; esac
    rm -rf "${1:?}"; mkdir -p "$1"
}

# --- sources ----------------------------------------------------------------------
fetch() {  # fetch <url> <file in $DL> <sha256>
    local url="$1" file="$DL/$2" want="$3" got
    if [[ ! -s $file ]] || [[ "$(sha256sum "$file" | cut -d' ' -f1)" != "$want" ]]; then
        curl -fsSL --retry 4 --retry-delay 5 -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi
    got="$(sha256sum "$file" | cut -d' ' -f1)"
    [[ $got == "$want" ]] || { echo "error: $url has SHA-256 $got, expected $want" >&2; rm -f "$file"; exit 1; }
    echo "ok: $2 (SHA-256 as pinned)"
}
git_at() {  # git_at <dir name> <repo url> <commit> [--submodules]: $SRC/<dir> at exactly that commit
    local d="$SRC/$1" url="$2" commit="$3"
    if [[ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" != "$commit" ]] || [[ -n "$(git -C "$d" status --porcelain --untracked-files=all 2>/dev/null | grep -vE '(^|/)__pycache__/|\.pyc$')" ]]; then
        fresh_dir "$d"
        git -C "$d" init -q
        git -C "$d" fetch -q --depth 1 "$url" "$commit"
        git -C "$d" -c advice.detachedHead=false checkout -q FETCH_HEAD
        if [[ ${4:-} == --submodules ]]; then
            git -C "$d" submodule -q update --init --recursive --depth 1
        fi
    fi
    [[ "$(git -C "$d" rev-parse HEAD)" == "$commit" ]] || { echo "error: $1 is not at $commit" >&2; exit 1; }
    if [[ ${4:-} == --submodules ]]; then
        local bad; bad="$(git -C "$d" submodule status --recursive | grep -v '^ ' || true)"
        [[ -z $bad ]] || { echo "error: $1's submodules are not at the commits $commit records: $bad" >&2; exit 1; }
    fi
    echo "ok: $1 at $commit"
}
sources() {
    git_at ffmpeg https://github.com/FFmpeg/FFmpeg "$FFMPEG_COMMIT"
    git_at mpv https://github.com/mpv-player/mpv "$MPV_COMMIT"
    git_at libplacebo https://github.com/haasn/libplacebo "$LIBPLACEBO_COMMIT" --submodules
    git_at dav1d https://github.com/videolan/dav1d "$DAV1D_COMMIT"
    git_at freetype https://github.com/freetype/freetype "$FREETYPE_COMMIT"
    git_at openmpt https://github.com/OpenMPT/openmpt "$LIBOPENMPT_COMMIT"
    # ANGLE: its include/ folder and licence alone (the whole tree is about 1 GB).
    local d="$SRC/angle"
    if [[ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" != "$ANGLE_COMMIT" ]]; then
        fresh_dir "$d"
        git -C "$d" init -q
        git -C "$d" config core.sparseCheckout true
        printf 'include/\n/LICENSE\n' > "$d/.git/info/sparse-checkout"
        git -C "$d" fetch -q --depth 1 --filter=blob:none https://github.com/google/angle "$ANGLE_COMMIT"
        git -C "$d" -c advice.detachedHead=false checkout -q FETCH_HEAD
    fi
    [[ "$(git -C "$d" rev-parse HEAD)" == "$ANGLE_COMMIT" ]] || { echo "error: angle is not at $ANGLE_COMMIT" >&2; exit 1; }
    echo "ok: angle at $ANGLE_COMMIT (include/ and LICENSE only)"
    fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" "zlib-$ZLIB_VER.tar.gz" "$ZLIB_SHA256"
    fetch "https://github.com/fribidi/fribidi/releases/download/v$FRIBIDI_VER/fribidi-$FRIBIDI_VER.tar.xz" "fribidi-$FRIBIDI_VER.tar.xz" "$FRIBIDI_SHA256"
    fetch "https://github.com/harfbuzz/harfbuzz/releases/download/$HARFBUZZ_VER/harfbuzz-$HARFBUZZ_VER.tar.xz" "harfbuzz-$HARFBUZZ_VER.tar.xz" "$HARFBUZZ_SHA256"
    fetch "https://github.com/libass/libass/releases/download/$LIBASS_VER/libass-$LIBASS_VER.tar.xz" "libass-$LIBASS_VER.tar.xz" "$LIBASS_SHA256"
    fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM_MINGW_TAG/$LLVM_MINGW_ASSET" "$LLVM_MINGW_ASSET" "$LLVM_MINGW_SHA256"
    local r sha
    for r in $LLVM_RUNTIMES; do
        sha="$(llvm_licence_sha256 "$r")"
        fetch "https://raw.githubusercontent.com/llvm/llvm-project/$LLVM_COMMIT/$r/LICENSE.TXT" \
            "llvm-$LLVM_VER-$r-LICENSE.TXT" "$sha"
    done
}

# --- toolchain ----------------------------------------------------------------------
TC="$OUT/llvm-mingw-$LLVM_MINGW_TAG"
toolchain() {
    if [[ ! -x "$TC/bin/$H-clang" ]]; then
        fresh_dir "$OUT/tc-x"
        tar -xf "$DL/$LLVM_MINGW_ASSET" -C "$OUT/tc-x"
        rm -rf "$TC"; mv "$OUT/tc-x/${LLVM_MINGW_ASSET%.tar.xz}" "$TC"; rmdir "$OUT/tc-x"
    fi
    local v; v="$("$TC/bin/$H-clang" --version | head -n1)"; echo "$v"
    # The runtime licences above are the ones of the LLVM this clang is.
    [[ $v == *"version $LLVM_VER "*"$LLVM_COMMIT"* ]] \
        || { echo "error: llvm-mingw $LLVM_MINGW_TAG is not LLVM $LLVM_VER at $LLVM_COMMIT; move LLVM_VER, LLVM_COMMIT and the licences' SHA-256" >&2; exit 1; }
}
setup_env() {
    export PATH="$TC/bin:$PATH"
    export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"; unset PKG_CONFIG_PATH
    # No build paths in the binary (assert messages, debug strings): the
    # same sources build the same DLL in any folder.
    local map="-ffile-prefix-map=$OUT=/build"
    export CFLAGS="-O2 -I$PREFIX/include $map" CXXFLAGS="-O2 -I$PREFIX/include $map"
    # --no-insert-timestamp: no link time in the DLL's header.
    export LDFLAGS="-L$PREFIX/lib -Wl,--no-insert-timestamp"
    export SOURCE_DATE_EPOCH=0
    cat > "$BUILD/cross.ini" <<INI
[binaries]
c = '$H-clang'
cpp = '$H-clang++'
ar = '$H-ar'
strip = '$H-strip'
windres = '$H-windres'
nasm = 'nasm'
pkg-config = 'pkg-config'

[properties]
needs_exe_wrapper = true

[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
INI
}

# mpv and FFmpeg keep their configure line in the DLL (mpv's "Configuration:",
# FFmpeg's avutil_configuration()), with this build's folders in it: put
# /build in their place, so the DLL is the same whatever --out is.
no_build_paths() {  # no_build_paths <generated config.h>
    [[ -f $1 ]] || return 0
    sed -i "s|$OUT|/build|g" "$1"
    if grep -q "$OUT" "$1"; then echo "error: $OUT still in $1" >&2; exit 1; fi
}

meson_build() {  # meson_build <srcdir> <name> [meson options...]
    local src="$1" bld="$BUILD/$2"; shift 2
    fresh_dir "$bld"
    meson setup "$bld" "$src" --cross-file "$BUILD/cross.ini" \
        --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static -Dprefer_static=true \
        -Dc_args="$CFLAGS" -Dcpp_args="$CXXFLAGS" \
        -Dc_link_args="$LDFLAGS" -Dcpp_link_args="$LDFLAGS" \
        "$@" > "$bld.setup.log" 2>&1 || { tail -40 "$bld.setup.log"; exit 1; }
    no_build_paths "$bld/config.h"
    meson compile -C "$bld" -j "$JOBS" > "$bld.build.log" 2>&1 || { tail -40 "$bld.build.log"; exit 1; }
    meson install -C "$bld" > /dev/null
}
work_copy() {  # work_copy <git dir in $SRC>: a clean copy without .git, in $BUILD/src-<name>
    fresh_dir "$BUILD/src-$1"
    git -C "$SRC/$1" archive HEAD | tar -x -C "$BUILD/src-$1"
}
unpack() {     # unpack <file in $DL> <name>: a fresh tree in $BUILD/src-<name>
    fresh_dir "$BUILD/src-$2"
    tar -xf "$DL/$1" -C "$BUILD/src-$2" --strip-components=1
}

# --- libraries ------------------------------------------------------------------------
build_zlib() {
    unpack "zlib-$ZLIB_VER.tar.gz" zlib
    make -C "$BUILD/src-zlib" -f win32/Makefile.gcc PREFIX=$H- CC=$H-clang AR=$H-ar RC=$H-windres \
        CFLAGS="$CFLAGS" libz.a -j "$JOBS" > "$BUILD/zlib.log" 2>&1 || { tail -30 "$BUILD/zlib.log"; exit 1; }
    cp "$BUILD/src-zlib/libz.a" "$PREFIX/lib/"
    cp "$BUILD/src-zlib/zlib.h" "$BUILD/src-zlib/zconf.h" "$PREFIX/include/"
    cat > "$PREFIX/lib/pkgconfig/zlib.pc" <<PC
prefix=$PREFIX
libdir=\${prefix}/lib
includedir=\${prefix}/include
Name: zlib
Description: zlib compression library
Version: $ZLIB_VER
Libs: -L\${libdir} -lz
Cflags: -I\${includedir}
PC
}

build_dav1d() {   # AV1 decoder
    work_copy dav1d
    meson_build "$BUILD/src-dav1d" dav1d -Denable_tools=false -Denable_tests=false
}

build_libopenmpt() {   # tracker music (.mod, .xm, .it, .s3m)
    # From git, with libopenmpt's own Makefile (the Mac builds the same
    # release from its autotools tarball, from a host this recipe avoids).
    # The library alone, without its optional libraries (the Mac links
    # its system's zlib, libogg and libvorbis instead). In their place its
    # Makefile builds small fallbacks that come with it: miniz (MIT) unpacks
    # Jazz Jackrabbit 2's .j2b and stb_vorbis (MIT or public domain) the Ogg
    # Vorbis samples of OggMod's .oxm, two types the app offers, so both stay
    # in, and the notices list them. minimp3 only unpacks the MP3 samples of
    # MO3 modules, a type the app doesn't offer: left out, as on the Mac.
    # (The Mac's autotools build has none of the three fallbacks; its zlib,
    # libogg and libvorbis are there for .j2b and .oxm.)
    # (Its Makefile takes CFLAGS and CXXFLAGS from the environment.)
    work_copy openmpt
    make -C "$BUILD/src-openmpt" CONFIG=mingw-w64 WINDOWS_ARCH=amd64 MINGW_COMPILER=clang MINGW_CRT=mingw32 \
        CC=$H-clang CXX=$H-clang++ AR=$H-ar \
        SHARED_LIB=0 STATIC_LIB=1 EXAMPLES=0 OPENMPT123=0 TEST=0 \
        NO_ZLIB=1 NO_MPG123=1 NO_OGG=1 NO_VORBIS=1 NO_VORBISFILE=1 NO_PORTAUDIO=1 NO_PORTAUDIOCPP=1 \
        NO_PULSEAUDIO=1 NO_SDL2=1 NO_SNDFILE=1 NO_FLAC=1 NO_MINIMP3=1 \
        PREFIX="$PREFIX" -j "$JOBS" install > "$BUILD/openmpt.log" 2>&1 || { tail -30 "$BUILD/openmpt.log"; exit 1; }
    rm -f "$PREFIX"/lib/libopenmpt*.dll* "$PREFIX"/bin/libopenmpt*.dll
    # The fallbacks in the library must be the ones the notices list.
    local syms; syms="$(llvm-nm "$PREFIX/lib/libopenmpt.a")"
    grep -qE ' T stb_vorbis_open_pushdata$' <<< "$syms" || { echo "error: libopenmpt.a has no stb_vorbis (.oxm)" >&2; exit 1; }
    grep -qE ' T tinfl_decompress$' <<< "$syms" || { echo "error: libopenmpt.a has no miniz (.j2b)" >&2; exit 1; }
    if grep -qE ' T mp3dec_' <<< "$syms"; then echo "error: libopenmpt.a holds minimp3, which the notices don't list" >&2; exit 1; fi
    # The C++ library for the C code that links it statically (FFmpeg's
    # check, libmpv): libc++ here, as on the Mac.
    local pc="$PREFIX/lib/pkgconfig/libopenmpt.pc"
    if grep -q '^Libs.private:' "$pc"; then sed -i 's/^Libs.private:.*/& -lc++/' "$pc"; else echo 'Libs.private: -lc++' >> "$pc"; fi
}

build_ffmpeg() {
    work_copy ffmpeg
    local s="$BUILD/src-ffmpeg"
    echo "$FFMPEG_VER" > "$s/RELEASE"   # as in the release tarball, which names the version
    if [[ $WITH_PATCHES == 1 ]]; then
        bash "$PATCHES/apply.sh" "$s"
    else
        echo "NOT applying Video Player's FFmpeg patches (--no-patches)"
    fi
    # As on the Mac: FFmpeg's libopenmpt check links -lstdc++; llvm-mingw's
    # C++ library is libc++, which libopenmpt.pc names.
    perl -pi -e 's/(openmpt_module_create) -lstdc\+\+ && append libopenmpt_extralibs "-lstdc\+\+"/$1/' "$s/configure"
    if grep -n 'libopenmpt.*-lstdc++' "$s/configure"; then echo "error: could not remove -lstdc++ from FFmpeg's libopenmpt check" >&2; exit 1; fi
    fresh_dir "$BUILD/ffmpeg"
    # --disable-autodetect: only what is named here. LGPL build (no
    # --enable-gpl). Every decoder, demuxer, parser and filter stays enabled.
    # d3d11va and dxva2: hardware decoding on Windows.
    (cd "$BUILD/ffmpeg" && "$s/configure" \
        --prefix="$PREFIX" --enable-static --disable-shared \
        --disable-programs --disable-doc --disable-debug \
        --disable-autodetect \
        --enable-zlib --enable-w32threads --enable-d3d11va --enable-dxva2 \
        --enable-libdav1d --enable-libopenmpt \
        --enable-cross-compile --target-os=mingw32 --arch=x86_64 \
        --cc=$H-clang --cxx=$H-clang++ --ar=$H-ar --ranlib=$H-ranlib --nm=$H-nm \
        --strip=$H-strip --windres=$H-windres \
        --extra-cflags="$CFLAGS" --extra-cxxflags="$CXXFLAGS" --extra-ldflags="$LDFLAGS" \
        --pkg-config=pkg-config --pkg-config-flags=--static) > "$BUILD/ffmpeg.configure.log" 2>&1 \
        || { tail -30 "$BUILD/ffmpeg.configure.log"; tail -30 "$BUILD/ffmpeg/ffbuild/config.log"; exit 1; }
    no_build_paths "$BUILD/ffmpeg/config.h"
    make -C "$BUILD/ffmpeg" -j "$JOBS" > "$BUILD/ffmpeg.build.log" 2>&1 || { tail -40 "$BUILD/ffmpeg.build.log"; exit 1; }
    make -C "$BUILD/ffmpeg" install > /dev/null
}

build_freetype() {
    work_copy freetype
    meson_build "$BUILD/src-freetype" freetype \
        -Dbrotli=disabled -Dbzip2=disabled -Dharfbuzz=disabled -Dpng=disabled \
        -Dzlib=system -Dtests=disabled
}
build_fribidi() {
    unpack "fribidi-$FRIBIDI_VER.tar.xz" fribidi
    meson_build "$BUILD/src-fribidi" fribidi -Ddocs=false -Dbin=false -Dtests=false
}
build_harfbuzz() {
    unpack "harfbuzz-$HARFBUZZ_VER.tar.xz" harfbuzz
    meson_build "$BUILD/src-harfbuzz" harfbuzz \
        -Dfreetype=enabled -Dglib=disabled -Dgobject=disabled -Dcairo=disabled \
        -Dicu=disabled -Dgraphite2=disabled -Dchafa=disabled -Dgdi=disabled -Ddirectwrite=disabled \
        -Draster=disabled -Dvector=disabled -Dgpu=disabled -Dgpu_demo=disabled -Dsubset=disabled \
        -Dtests=disabled -Ddocs=disabled -Dutilities=disabled -Dintrospection=disabled
}
build_libass() {   # subtitles; DirectWrite fonts on Windows (CoreText on the Mac)
    unpack "libass-$LIBASS_VER.tar.xz" libass
    fresh_dir "$BUILD/libass"
    (cd "$BUILD/libass" && "$BUILD/src-libass/configure" --host=$H \
        --prefix="$PREFIX" --disable-shared --enable-static \
        --disable-fontconfig --enable-directwrite --disable-require-system-font-provider) > "$BUILD/libass.log" 2>&1 \
        || { tail -30 "$BUILD/libass.log"; exit 1; }
    make -C "$BUILD/libass" -j "$JOBS" >> "$BUILD/libass.log" 2>&1 || { tail -30 "$BUILD/libass.log"; exit 1; }
    make -C "$BUILD/libass" install > /dev/null
}
build_libplacebo() {   # mpv's renderer; OpenGL only, as on the Mac
    fresh_dir "$BUILD/src-libplacebo"
    cp -a "$SRC/libplacebo/." "$BUILD/src-libplacebo/"
    PYTHONDONTWRITEBYTECODE=1 meson_build "$BUILD/src-libplacebo" libplacebo \
        -Dvulkan=disabled -Dopengl=enabled -Dd3d11=disabled \
        -Dglslang=disabled -Dshaderc=disabled -Dlcms=disabled -Dlibdovi=disabled \
        -Dunwind=disabled -Dxxhash=disabled -Ddemos=false -Dtests=false
}
build_mpv() {
    # From the git checkout itself (not a copy), as on the Mac, so mpv
    # names its version from git. Its build folder is outside the tree.
    cp -r "$SRC/angle/include/EGL" "$SRC/angle/include/KHR" "$PREFIX/include/"
    # One self-contained DLL: the C++ runtime (harfbuzz, libplacebo,
    # libopenmpt) and winpthreads linked in statically, as in shinchiro's
    # libmpv-2.dll. mpv checks that mingw's d3d11sdklayers.h defines
    # DXGI_DEBUG_D3D11 only when its Direct3D 11 output is built (left out,
    # see ANGLE above), but its D3D11 decoding code includes the header too:
    # say that the header has it (llvm-mingw's does).
    meson_build "$SRC/mpv" mpv --default-library=shared \
        -Dc_args="$CFLAGS -DHAVE_DXGI_DEBUG_D3D11=1" \
        -Dc_link_args="$LDFLAGS -static" -Dcpp_link_args="$LDFLAGS -static" \
        -Dlibmpv=true -Dcplayer=false -Dbuild-date=false \
        -Dgl=enabled -Dgl-win32=enabled -Dgl-dxinterop=enabled \
        -Dd3d-hwaccel=enabled -Dd3d9-hwaccel=enabled -Dgl-dxinterop-d3d9=enabled \
        -Dwasapi=enabled -Ddirect3d=enabled \
        -Dlua=disabled -Djavascript=disabled -Dvulkan=disabled -Dwin32-smtc=disabled \
        -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled
    git -C "$SRC/mpv" status --porcelain --untracked-files=all | grep -vE '(^|/)__pycache__/|\.pyc$' \
        && { echo "error: the mpv build changed its source tree" >&2; exit 1; } || true
    if llvm-strings -n 6 "$PREFIX/bin/libmpv-2.dll" | grep -qF "$OUT"; then
        echo "error: libmpv-2.dll holds this build's folder ($OUT):" >&2
        llvm-strings -n 6 "$PREFIX/bin/libmpv-2.dll" | grep -F "$OUT" | cut -c1-160 >&2
        exit 1
    fi
}

# --- package ------------------------------------------------------------------------------
licence() {  # licence <component> <files...>: into the package's licenses/<component>/
    mkdir -p "$PKG/licenses/$1"; local c="$1"; shift
    local f; for f in "$@"; do cp "$f" "$PKG/licenses/$c/"; done
}
package() {
    fresh_dir "$PKG"
    local dll="$PREFIX/bin/libmpv-2.dll"
    [[ -f $dll ]] || { echo "error: no libmpv-2.dll in $PREFIX/bin" >&2; exit 1; }
    cp "$dll" "$PREFIX/lib/libmpv.dll.a" "$PKG/"
    mkdir -p "$PKG/include"; cp -r "$PREFIX/include/mpv" "$PKG/include/"
    # The DLL may need only Windows' own DLLs and the Universal C runtime.
    # Windows' own DLLs are named without "lib"; the runtime DLLs that
    # llvm-mingw could have linked instead (libc++, libunwind,
    # libwinpthread) and any library built here are lib*.dll.
    local imports bad
    imports="$(llvm-readobj --coff-imports "$PKG/libmpv-2.dll" | sed -n 's/^ *Name: \(.*\.dll\)$/\1/Ip' | sort -uf)"
    bad="$(grep -iE '^lib' <<< "$imports" || true)"
    [[ -z $bad ]] || { echo "error: libmpv-2.dll needs DLLs that aren't Windows' own: $bad" >&2; exit 1; }
    echo "libmpv-2.dll imports only Windows' own DLLs: $(echo $imports)"
    # mpv.def: the exports, for MSVC's lib.exe (get-libmpv-windows.ps1 makes
    # mpv.lib from it).
    { echo "EXPORTS"; llvm-readobj --coff-exports "$PKG/libmpv-2.dll" | sed -n 's/^ *Name: \(mpv_.*\)$/\1/p'; } > "$PKG/mpv.def"
    [[ $(wc -l < "$PKG/mpv.def") -gt 20 ]] || { echo "error: too few exports in mpv.def" >&2; exit 1; }
    # Licences of what the DLL holds, from the sources built.
    licence ffmpeg "$SRC/ffmpeg/LICENSE.md" "$SRC/ffmpeg/COPYING.LGPLv2.1"
    licence mpv "$SRC/mpv/Copyright" "$SRC/mpv/LICENSE.GPL" "$SRC/mpv/LICENSE.LGPL"
    licence libplacebo "$SRC/libplacebo/LICENSE"
    licence glad "$SRC/libplacebo/3rdparty/glad/LICENSE"
    licence fast_float "$SRC/libplacebo/3rdparty/fast_float/LICENSE-MIT"
    licence dav1d "$SRC/dav1d/COPYING"
    licence libopenmpt "$SRC/openmpt/LICENSE"
    licence libopenmpt/miniz "$SRC/openmpt/include/miniz/LICENSE"
    mkdir -p "$PKG/licenses/libopenmpt/stb_vorbis"   # its licence ends its one source file
    sed -n '/^This software is available under 2 licenses/,$p' "$SRC/openmpt/include/stb_vorbis/stb_vorbis.c" \
        > "$PKG/licenses/libopenmpt/stb_vorbis/LICENSE"
    grep -q 'ALTERNATIVE B - Public Domain' "$PKG/licenses/libopenmpt/stb_vorbis/LICENSE" \
        || { echo "error: no licence at the end of stb_vorbis.c" >&2; exit 1; }
    licence freetype "$SRC/freetype/LICENSE.TXT" "$SRC/freetype/docs/FTL.TXT"
    licence fribidi "$BUILD/src-fribidi/COPYING"
    licence harfbuzz "$BUILD/src-harfbuzz/COPYING"
    licence libass "$BUILD/src-libass/COPYING"
    licence zlib "$BUILD/src-zlib/LICENSE"
    licence angle-headers "$SRC/angle/LICENSE"
    # The compiler's own code linked into the DLL: LLVM's C++ library,
    # unwinder and built-ins, each with its own licence file, and mingw-w64's
    # C runtime start-up and helpers (no winpthreads: nothing here uses POSIX
    # threads on Windows).
    local r
    for r in $LLVM_RUNTIMES; do
        mkdir -p "$PKG/licenses/llvm-runtimes/$r"
        cp "$DL/llvm-$LLVM_VER-$r-LICENSE.TXT" "$PKG/licenses/llvm-runtimes/$r/LICENSE.TXT"
    done
    licence mingw-w64-runtime "$TC/$H/share/mingw32/COPYING.MinGW-w64-runtime.txt"
    local patch_note="Video Player's FFmpeg patches: none (built with --no-patches)."
    if [[ $WITH_PATCHES == 1 ]]; then
        patch_note="Video Player's FFmpeg patches (id $PATCH_ID), applied by packaging/ffmpeg-patches/apply.sh:
$(cd "$PATCHES" && ls -1 ./*.patch | sed 's|^\./|  |')"
    fi
    cat > "$PKG/VIDEO-PLAYER-ENGINE.txt" <<TXT
Video Player's own libmpv for 64-bit Windows ($ID)
Built by packaging/windows/build-libmpv.sh of Video Player's source,
cross-compiled on Linux with llvm-mingw $LLVM_MINGW_TAG (UCRT).

mpv          $MPV_VER (commit $MPV_COMMIT), GPL-2.0-or-later
FFmpeg       $FFMPEG_VER (commit $FFMPEG_COMMIT), LGPL-2.1-or-later (no --enable-gpl)
libplacebo   $LIBPLACEBO_VER (commit $LIBPLACEBO_COMMIT), LGPL-2.1-or-later
dav1d        $DAV1D_VER (commit $DAV1D_COMMIT), BSD-2-Clause
libopenmpt   $LIBOPENMPT_VER (commit $LIBOPENMPT_COMMIT), BSD-3-Clause,
             with its bundled miniz (MIT) and stb_vorbis (MIT or public domain)
libass       $LIBASS_VER, ISC
harfbuzz     $HARFBUZZ_VER, MIT
freetype     $FREETYPE_VER (commit $FREETYPE_COMMIT), FTL
fribidi      $FRIBIDI_VER, LGPL-2.1-or-later
zlib         $ZLIB_VER, Zlib
ANGLE        headers only (commit $ANGLE_COMMIT), BSD-3-Clause
llvm-mingw   $LLVM_MINGW_TAG: LLVM $LLVM_VER's libc++, libc++abi, libunwind and
             compiler-rt built-ins (commit $LLVM_COMMIT),
             Apache-2.0 WITH LLVM-exception, their older code also under the
             University of Illinois/NCSA and MIT licences, each its own
             (licenses/llvm-runtimes/<library>/LICENSE.TXT); mingw-w64's C
             runtime start-up and helpers, its own licence and others
             (licenses/mingw-w64-runtime)

$patch_note

The source of everything above, as built: $NAME-sources.tar.xz.
Licence texts: licenses/.
TXT
    # Fixed times and order, so the archive is the same on every build.
    find "$PKG" -exec touch -h -d @0 {} +
    rm -f "$OUT/$NAME.7z"
    (cd "$PKG" && find . -type f | LC_ALL=C sort | sed 's|^\./||' > "$BUILD/pkg-files.txt" \
        && 7z a -t7z -mx=9 -mmt=1 -mtc=off -mta=off -bd -bso0 "$OUT/$NAME.7z" @"$BUILD/pkg-files.txt")
    (cd "$OUT" && sha256sum "$NAME.7z" > "$NAME.7z.sha256")
}

source_archive() {   # every source as built, plus this recipe and the patches
    local st="$BUILD/sources/$NAME-sources"
    fresh_dir "$BUILD/sources"; mkdir -p "$st"
    local d
    for d in ffmpeg mpv dav1d freetype openmpt; do
        mkdir -p "$st/$d"; git -C "$SRC/$d" archive HEAD | tar -x -C "$st/$d"
    done
    mkdir -p "$st/libplacebo"
    (cd "$SRC/libplacebo" && git ls-files --recurse-submodules -z | tar --null -T - -cf -) | tar -x -C "$st/libplacebo"
    mkdir -p "$st/angle"; cp -r "$SRC/angle/include" "$SRC/angle/LICENSE" "$st/angle/"
    cp "$DL/zlib-$ZLIB_VER.tar.gz" "$DL/fribidi-$FRIBIDI_VER.tar.xz" "$DL/harfbuzz-$HARFBUZZ_VER.tar.xz" "$DL/libass-$LIBASS_VER.tar.xz" "$st/"
    mkdir -p "$st/video-player/packaging/windows" "$st/video-player/packaging/macos" "$st/video-player/scripts/wine"
    cp -r "$PATCHES" "$st/video-player/packaging/"
    cp "$0" "$st/video-player/packaging/windows/"
    cp "$MAC" "$st/video-player/packaging/macos/"
    cp "$WINE_SH" "$st/video-player/scripts/wine/"
    cat > "$st/README.txt" <<TXT
The sources of $NAME.7z, exactly as built.
Each folder is a project's source at the commit VIDEO-PLAYER-ENGINE.txt names;
the .tar.* files are the release files themselves. FFmpeg was built with
Video Player's patches (video-player/packaging/ffmpeg-patches) applied, and
the recipe is video-player/packaging/windows/build-libmpv.sh.
llvm-mingw $LLVM_MINGW_TAG: https://github.com/mstorsjo/llvm-mingw/releases/tag/$LLVM_MINGW_TAG
TXT
    tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$BUILD/sources" -cf - "$NAME-sources" \
        | xz -6 -T1 > "$OUT/$NAME-sources.tar.xz"
}

# --- main -----------------------------------------------------------------------------------
# VP_LIBMPV_STEPS="mpv" (say) builds only those libraries again, on an
# earlier full build in the same folder: for work on this script.
ALL_STEPS="zlib dav1d libopenmpt ffmpeg freetype fribidi harfbuzz libass libplacebo mpv"
echo "Building $NAME in $OUT"
step sources sources
step toolchain toolchain
if [[ -z ${VP_LIBMPV_STEPS+x} ]]; then
    fresh_dir "$BUILD"; fresh_dir "$PREFIX"
fi
mkdir -p "$BUILD" "$PREFIX/lib/pkgconfig" "$PREFIX/include"
setup_env
for s in ${VP_LIBMPV_STEPS-$ALL_STEPS}; do
    step "$s" "build_$s"
done
step package package
step sources-archive source_archive
log "done"
ls -l "$OUT/$NAME.7z" "$OUT/$NAME-sources.tar.xz"
cat "$OUT/$NAME.7z.sha256"
