#!/usr/bin/env bash
# Builds libmpv for macOS from source, for a chosen minimum macOS version, so
# the app bundle runs on Macs older than the build machine.
#
# Why: Homebrew's libmpv and its dependencies are built for the macOS version
# of the machine that installs them (macOS 26 on GitHub's macos-latest), so an
# app that bundles them refuses to start on older Macs.
#
# Result: one self-contained libmpv.2.dylib (FFmpeg, libplacebo, libass,
# libopenmpt with libogg and libvorbis, and the rest linked in statically,
# like the Windows libmpv-2.dll) plus headers, in <out>/<arch>/ for each architecture, and in
# <out>/universal/ one copy holding every architecture built. Configure the app with
# -DMPV_DIR=<out>/universal.
#
# Usage:  packaging/macos/build-libmpv.sh [--out DIR] [--min-macos 13.0] [--arch arm64]
# Needs:  Xcode command line tools, meson, ninja, pkgconf, nasm (x86_64), git, curl.
#
# Each library is rebuilt only when its version or recipe id changes (stamp
# files in <out>/<arch>/.stamps), so CI can cache <out> and resume.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$PWD/deps/macos"
MIN_MACOS="13.0"
ARCHS=()
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --min-macos) MIN_MACOS="$2"; shift 2 ;;
        --arch) ARCHS+=("$2"); shift 2 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
[[ ${#ARCHS[@]} -gt 0 ]] || ARCHS=("$(uname -m)")
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
SRC="$OUT/src"
mkdir -p "$SRC"

# --- versions -------------------------------------------------------------------
# Bump a version here and that library (and only it) is rebuilt. Each source
# archive is checked against its SHA-256 below; after a bump, put the new
# file's hash there (shasum -a 256). libplacebo comes from git (its release
# tarballs lack the bundled submodules), pinned to the commit its tag names;
# after a bump, put that commit there (git ls-remote --tags <repo> v<ver>,
# the line ending in ^{}).
FFMPEG_VER=8.0.4   # 8.0 has known security holes (CVE-2026-8461 among them)
FFMPEG_SHA256=4ac09a40b68b0d5328c195b264ed92021d821bfc26dfba80c3be25c47aec2e3a
# mpv comes from git, pinned to a commit, like libplacebo: the same mpv as
# the Windows build's libmpv (mpv-winbuild-cmake, 2026-12-04), newer than
# the 0.42.0 release. Its render API, which the app draws with, uses the
# gpu-next renderer (libplacebo); 0.42.0's has only the old gpu renderer,
# which ignores Dolby Vision, so profile 5 files (streaming services) came
# out green and purple (docs/hdr.md). After a bump, put the new commit and
# its `git describe` there.
MPV_VER=0.42.0-248-g97f1d5071   # git describe
MPV_COMMIT=97f1d50712d2f1256a6a99a5031a91ba9804e65b
# libplacebo is built with Video Player's patches (packaging/libplacebo-patches:
# after a bump, its README says what to do with them).
LIBPLACEBO_VER=7.387.0   # mpv needs 7.387 or newer
LIBPLACEBO_COMMIT=275f7dea27924cdd34ab2e6c20e448b6bc4fab65   # tag v7.387.0
LIBASS_VER=0.17.5
LIBASS_SHA256=2dca25c0e0c837ddf00b52011b3f82cac1e4ddd3ad018227806b0c2288864acc
HARFBUZZ_VER=15.2.0
HARFBUZZ_SHA256=e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb
FREETYPE_VER=2.15.0
FREETYPE_SHA256=93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5
FRIBIDI_VER=1.0.16
FRIBIDI_SHA256=1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c
DAV1D_VER=1.5.1
DAV1D_SHA256=401813f1f89fa8fd4295805aa5284d9aed9bc7fc1fdbe554af4292f64cbabe21
LIBOPENMPT_VER=0.8.11   # a security release; the Windows libmpv has 0.8.10 (no newer package is out)
LIBOPENMPT_SHA256=8cb9e1952fa7dc362a31cce97a6c4586de22edf042de427121a8d4919d77e724
# Ogg Vorbis, for libopenmpt alone: the sounds inside OggMod (.oxm) and MO3
# modules. The same hashes as Homebrew's libogg and libvorbis formulas.
LIBOGG_VER=1.3.6
LIBOGG_SHA256=83e6704730683d004d20e21b8f7f55dcb3383cdf84c0daedf30bde175f774638
LIBVORBIS_VER=1.3.7
LIBVORBIS_SHA256=b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b

# --- helpers --------------------------------------------------------------------
log() { printf '\n=== %s\n' "$*"; }

# Removes and recreates a directory below $OUT (refuses anything else).
fresh_dir() {
    local d="${1:?}"
    case "$d" in "$OUT"/?*) ;; *) echo "refusing to clear $d" >&2; exit 1 ;; esac
    rm -rf "${d:?}"
    mkdir -p "$d"
}

fetch() {   # fetch <url> <file> <sha256>: download into $SRC once, check its SHA-256
    local url="$1" file="$SRC/$2" want="$3"
    if [[ ! -s "$file" ]]; then
        log "download $url"
        curl -fL --retry 4 --retry-delay 5 -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi
    local got
    got="$(shasum -a 256 "$file" | cut -d' ' -f1)"
    if [[ "$got" != "$want" ]]; then
        echo "error: $2 has SHA-256 $got, expected $want" >&2
        rm -f "$file"
        exit 1
    fi
}

unpack() {  # unpack <archive> <dir>: a fresh source tree in $SRC/<dir>
    fresh_dir "$SRC/$2"
    tar -xf "$SRC/$1" -C "$SRC/$2" --strip-components=1
}

# Per-architecture environment. Nothing from Homebrew's prefix may leak in:
# pkg-config sees only our prefix, FFmpeg autodetects nothing, and the checks
# at the end of this script and in make-dmg.sh fail on any library outside
# the bundle and the system.
setup_arch() {
    ARCH="$1"
    PREFIX="$OUT/$ARCH"
    BUILD="$OUT/build-$ARCH"
    mkdir -p "$PREFIX/lib/pkgconfig" "$PREFIX/include" "$PREFIX/.stamps" "$BUILD"
    export MACOSX_DEPLOYMENT_TARGET="$MIN_MACOS"
    export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"
    unset PKG_CONFIG_PATH
    local archflags="-arch $ARCH -mmacosx-version-min=$MIN_MACOS"
    export CC="clang" CXX="clang++" OBJC="clang"
    export CFLAGS="$archflags -O2 -I$PREFIX/include"
    export CXXFLAGS="$CFLAGS"
    export OBJCFLAGS="$CFLAGS"
    export LDFLAGS="$archflags -L$PREFIX/lib"
    MESON_CROSS=()
    HOST_TRIPLE=""
    CROSS=0
    if [[ "$ARCH" != "$(uname -m)" ]]; then
        CROSS=1
        local cpu_family="$ARCH"
        [[ "$ARCH" == arm64 ]] && cpu_family=aarch64
        cat > "$BUILD/cross.ini" <<INI
[binaries]
c = ['clang', '-arch', '$ARCH']
cpp = ['clang++', '-arch', '$ARCH']
objc = ['clang', '-arch', '$ARCH']
objcpp = ['clang++', '-arch', '$ARCH']
ar = 'ar'
strip = 'strip'
pkg-config = 'pkg-config'

[properties]
needs_exe_wrapper = true

[host_machine]
system = 'darwin'
subsystem = 'macos'
kernel = 'xnu'
cpu_family = '$cpu_family'
cpu = '$ARCH'
endian = 'little'
INI
        MESON_CROSS=(--cross-file "$BUILD/cross.ini")
        HOST_TRIPLE="$cpu_family-apple-darwin"
    fi
}

# A library is built again only if its recipe id changes. The id includes
# the ids of the libraries it is built on, so rebuilding one (say FFmpeg
# after a version bump) also rebuilds everything that links it in statically
# (libmpv).
recipe() {  # recipe <own id> <libraries it is built on...>: prints the full id
    local id="$1" dep; shift
    for dep in "$@"; do
        [[ -f "$PREFIX/.stamps/$dep" ]] || { echo "error: $dep must be built before this" >&2; exit 1; }
        id="$id+[$(cat "$PREFIX/.stamps/$dep")]"
    done
    printf '%s' "$id"
}
stamp_ok() { [[ -f "$PREFIX/.stamps/$1" ]] && [[ "$(cat "$PREFIX/.stamps/$1")" == "$2" ]]; }
stamp_set() { printf '%s' "$2" > "$PREFIX/.stamps/$1"; }

meson_build() {  # meson_build <srcdir> <builddir> [meson options...]
    local src="$1" bld="$2"; shift 2
    fresh_dir "$bld"
    meson setup "$bld" "$src" ${MESON_CROSS[@]+"${MESON_CROSS[@]}"} \
        --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static -Dprefer_static=true \
        -Dc_args="$CFLAGS" -Dcpp_args="$CXXFLAGS" -Dobjc_args="$OBJCFLAGS" \
        -Dc_link_args="$LDFLAGS" -Dcpp_link_args="$LDFLAGS" -Dobjc_link_args="$LDFLAGS" \
        "$@"
    meson compile -C "$bld" -j "$JOBS"
    meson install -C "$bld"
}

autotools_build() {  # autotools_build <name> [configure options...]: $SRC/<name> into $PREFIX, static
    local name="$1"; shift
    local host=()
    [[ $CROSS == 1 ]] && host=(--host="$HOST_TRIPLE")
    fresh_dir "$BUILD/$name"
    (cd "$BUILD/$name" && "$SRC/$name/configure" \
        --prefix="$PREFIX" --disable-shared --enable-static \
        "$@" ${host[@]+"${host[@]}"})
    make -C "$BUILD/$name" -j "$JOBS"
    make -C "$BUILD/$name" install
}

# --- libraries ------------------------------------------------------------------
build_dav1d() {   # AV1 decoder (FFmpeg's own AV1 decoder needs hardware support)
    local id="dav1d-$DAV1D_VER-1"
    stamp_ok dav1d "$id" && return 0
    fetch "https://downloads.videolan.org/pub/videolan/dav1d/$DAV1D_VER/dav1d-$DAV1D_VER.tar.xz" "dav1d-$DAV1D_VER.tar.xz" "$DAV1D_SHA256"
    unpack "dav1d-$DAV1D_VER.tar.xz" dav1d
    meson_build "$SRC/dav1d" "$BUILD/dav1d" -Denable_tools=false -Denable_tests=false
    stamp_set dav1d "$id"
}

# macOS's own zlib (in /usr/lib on every Mac, so it is not in the app),
# described for pkg-config: libopenmpt finds zlib only that way, and its
# libopenmpt.pc then names it for FFmpeg's and mpv's static link. Nothing is
# built; the version is the SDK's zlib.h's.
build_zlib_pc() {
    local ver
    ver="$(printf '#include <zlib.h>\nZLIB_VERSION\n' | $CC $CFLAGS -E -P - | tail -n 1 | tr -d '" ')"
    [[ "$ver" =~ ^[0-9]+(\.[0-9]+)+$ ]] || { echo "error: no zlib.h in the SDK (got '$ver')" >&2; exit 1; }
    cat > "$PREFIX/lib/pkgconfig/zlib.pc" <<PC
Name: zlib
Description: zlib compression library (macOS's own, /usr/lib/libz.dylib)
Version: $ver
Libs: -lz
Cflags:
PC
    stamp_set zlib "zlib-system-$ver-1"
}

build_libogg() {   # Ogg, the container of the Vorbis sounds in OggMod (.oxm) and MO3 modules
    local id="libogg-$LIBOGG_VER-1"
    stamp_ok libogg "$id" && return 0
    fetch "https://github.com/xiph/ogg/releases/download/v$LIBOGG_VER/libogg-$LIBOGG_VER.tar.gz" \
        "libogg-$LIBOGG_VER.tar.gz" "$LIBOGG_SHA256"
    unpack "libogg-$LIBOGG_VER.tar.gz" libogg
    autotools_build libogg
    stamp_set libogg "$id"
}

build_libvorbis() {   # Vorbis decoder (libvorbis and libvorbisfile) for those sounds
    local id; id="$(recipe "libvorbis-$LIBVORBIS_VER-1" libogg)"
    stamp_ok libvorbis "$id" && return 0
    fetch "https://github.com/xiph/vorbis/releases/download/v$LIBVORBIS_VER/libvorbis-$LIBVORBIS_VER.tar.xz" \
        "libvorbis-$LIBVORBIS_VER.tar.xz" "$LIBVORBIS_SHA256"
    unpack "libvorbis-$LIBVORBIS_VER.tar.xz" libvorbis
    # Its configure adds -force_cpusubtype_ALL to the compiler flags on
    # macOS, a linker option from the PowerPC days that today's Xcode
    # doesn't need. Drop it, as Homebrew's libvorbis formula does.
    local conf="$SRC/libvorbis/configure"
    perl -pi -e 's/ -force_cpusubtype_ALL//g' "$conf"
    if grep -n -- '-force_cpusubtype_ALL' "$conf"; then
        echo "error: could not remove -force_cpusubtype_ALL from $conf" >&2
        exit 1
    fi
    autotools_build libvorbis --disable-docs --disable-examples
    stamp_set libvorbis "$id"
}

build_libopenmpt() {   # tracker music (.mod, .xm, .it, .s3m and more); FFmpeg has no reader of its own
    local id; id="$(recipe "libopenmpt-$LIBOPENMPT_VER-2" zlib libogg libvorbis)"
    stamp_ok libopenmpt "$id" && return 0
    fetch "https://lib.openmpt.org/files/libopenmpt/src/libopenmpt-$LIBOPENMPT_VER+release.autotools.tar.gz" \
        "libopenmpt-$LIBOPENMPT_VER.tar.gz" "$LIBOPENMPT_SHA256"
    unpack "libopenmpt-$LIBOPENMPT_VER.tar.gz" libopenmpt
    # zlib unpacks Jazz Jackrabbit 2 music (.j2b) and Ogg Vorbis the sounds
    # inside OggMod (.oxm) and MO3 modules: without them .j2b doesn't open
    # and .oxm plays silent. (This autotools release has none of the bundled
    # stand-ins, miniz and stb_vorbis, that libopenmpt's own Makefile builds
    # in on Windows.) mpg123, for MP3 sounds inside MO3, stays out.
    # libopenmpt is C++: CXXSTDLIB_PCLIBSPRIVATE puts the C++ library
    # (libc++ on macOS) in libopenmpt.pc, so the C code that links it
    # statically (FFmpeg's configure check, libmpv) links that too.
    autotools_build libopenmpt \
        --disable-openmpt123 --disable-examples --disable-tests \
        --disable-doxygen-doc --disable-doxygen-html \
        --with-zlib --without-mpg123 --with-ogg --with-vorbis --with-vorbisfile \
        CXXSTDLIB_PCLIBSPRIVATE="-lc++"
    stamp_set libopenmpt "$id"
}

build_ffmpeg() {
    # Video Player's own fixes to FFmpeg (packaging/ffmpeg-patches: what each
    # fixes and where it comes from), applied by the same script as the Linux
    # check of them (tests/ffmpeg-patches/check.sh). Their hash is part of the
    # recipe id, so a changed patch rebuilds FFmpeg and libmpv.
    local patches="$HERE/../ffmpeg-patches"
    local id; id="$(recipe "ffmpeg-$FFMPEG_VER-2-patches-$(bash "$patches/apply.sh" --id)" dav1d libopenmpt)"
    stamp_ok ffmpeg "$id" && return 0
    fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" "ffmpeg-$FFMPEG_VER.tar.xz" "$FFMPEG_SHA256"
    unpack "ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg
    bash "$patches/apply.sh" "$SRC/ffmpeg"
    # FFmpeg's check for libopenmpt links "-lstdc++", which macOS no longer
    # has (Apple's C++ library is libc++), so the check would fail. Drop it:
    # libopenmpt.pc already names libc++ (see build_libopenmpt).
    local conf="$SRC/ffmpeg/configure"
    perl -pi -e 's/(openmpt_module_create) -lstdc\+\+ && append libopenmpt_extralibs "-lstdc\+\+"/$1/' "$conf"
    if grep -n 'libopenmpt.*-lstdc++' "$conf"; then
        echo "error: could not remove -lstdc++ from FFmpeg's libopenmpt check in $conf" >&2
        exit 1
    fi
    local cross=()
    if [[ $CROSS == 1 ]]; then
        cross=(--enable-cross-compile --target-os=darwin --arch="$ARCH")
    fi
    fresh_dir "$BUILD/ffmpeg"
    # --disable-autodetect: only what is named here, so nothing is picked up
    # from Homebrew or X11 on the build machine. LGPL build (no --enable-gpl).
    # Every decoder, demuxer, parser and filter FFmpeg has stays enabled.
    (cd "$BUILD/ffmpeg" && "$SRC/ffmpeg/configure" \
        --prefix="$PREFIX" --enable-static --disable-shared --enable-pic \
        --disable-programs --disable-doc --disable-debug \
        --disable-autodetect \
        --enable-zlib --enable-bzlib --enable-iconv \
        --enable-videotoolbox --enable-audiotoolbox \
        --enable-libdav1d --enable-libopenmpt \
        --cc="clang -arch $ARCH" --cxx="clang++ -arch $ARCH" \
        --extra-cflags="-mmacosx-version-min=$MIN_MACOS -I$PREFIX/include" \
        --extra-ldflags="-mmacosx-version-min=$MIN_MACOS -L$PREFIX/lib" \
        --pkg-config=pkg-config --pkg-config-flags=--static \
        ${cross[@]+"${cross[@]}"})
    make -C "$BUILD/ffmpeg" -j "$JOBS"
    make -C "$BUILD/ffmpeg" install
    stamp_set ffmpeg "$id"
}

build_freetype() {
    local id="freetype-$FREETYPE_VER-1"
    stamp_ok freetype "$id" && return 0
    fetch "https://download.savannah.gnu.org/releases/freetype/freetype-$FREETYPE_VER.tar.xz" "freetype-$FREETYPE_VER.tar.xz" "$FREETYPE_SHA256"
    unpack "freetype-$FREETYPE_VER.tar.xz" freetype
    meson_build "$SRC/freetype" "$BUILD/freetype" \
        -Dbrotli=disabled -Dbzip2=disabled -Dharfbuzz=disabled -Dpng=disabled \
        -Dzlib=system -Dhvf=disabled -Dtests=disabled
    stamp_set freetype "$id"
}

build_fribidi() {
    local id="fribidi-$FRIBIDI_VER-1"
    stamp_ok fribidi "$id" && return 0
    fetch "https://github.com/fribidi/fribidi/releases/download/v$FRIBIDI_VER/fribidi-$FRIBIDI_VER.tar.xz" "fribidi-$FRIBIDI_VER.tar.xz" "$FRIBIDI_SHA256"
    unpack "fribidi-$FRIBIDI_VER.tar.xz" fribidi
    meson_build "$SRC/fribidi" "$BUILD/fribidi" -Ddocs=false -Dbin=false -Dtests=false
    stamp_set fribidi "$id"
}

build_harfbuzz() {
    local id; id="$(recipe "harfbuzz-$HARFBUZZ_VER-1" freetype)"
    stamp_ok harfbuzz "$id" && return 0
    fetch "https://github.com/harfbuzz/harfbuzz/releases/download/$HARFBUZZ_VER/harfbuzz-$HARFBUZZ_VER.tar.xz" "harfbuzz-$HARFBUZZ_VER.tar.xz" "$HARFBUZZ_SHA256"
    unpack "harfbuzz-$HARFBUZZ_VER.tar.xz" harfbuzz
    meson_build "$SRC/harfbuzz" "$BUILD/harfbuzz" \
        -Dfreetype=enabled -Dglib=disabled -Dgobject=disabled -Dcairo=disabled \
        -Dicu=disabled -Dgraphite2=disabled -Dchafa=disabled \
        -Draster=disabled -Dvector=disabled -Dgpu=disabled -Dgpu_demo=disabled \
        -Dsubset=disabled \
        -Dtests=disabled -Ddocs=disabled -Dutilities=disabled -Dintrospection=disabled
    stamp_set harfbuzz "$id"
}

build_libass() {  # subtitles
    local id; id="$(recipe "libass-$LIBASS_VER-1" freetype fribidi harfbuzz)"
    stamp_ok libass "$id" && return 0
    fetch "https://github.com/libass/libass/releases/download/$LIBASS_VER/libass-$LIBASS_VER.tar.xz" "libass-$LIBASS_VER.tar.xz" "$LIBASS_SHA256"
    unpack "libass-$LIBASS_VER.tar.xz" libass
    local host=()
    [[ $CROSS == 1 ]] && host=(--host="$HOST_TRIPLE")
    fresh_dir "$BUILD/libass"
    (cd "$BUILD/libass" && "$SRC/libass/configure" \
        --prefix="$PREFIX" --disable-shared --enable-static \
        --disable-fontconfig --enable-coretext --disable-require-system-font-provider \
        ${host[@]+"${host[@]}"})
    make -C "$BUILD/libass" -j "$JOBS"
    make -C "$BUILD/libass" install
    stamp_set libass "$id"
}

# The libplacebo source tree must be exactly $LIBPLACEBO_COMMIT, with each
# submodule at the commit that this commit records for it, and nothing
# changed or added. A commit id covers the whole tree, the recorded submodule
# commits included, so this pins every file that goes into the build.
check_libplacebo_src() {  # check_libplacebo_src <dir>: returns 1 on any mismatch
    local dir="$1" head bad
    head="$(git -C "$dir" rev-parse HEAD)"
    if [[ "$head" != "$LIBPLACEBO_COMMIT" ]]; then
        echo "error: libplacebo source is at commit $head, expected $LIBPLACEBO_COMMIT (tag v$LIBPLACEBO_VER)" >&2
        return 1
    fi
    # ' ' = checked out at the recorded commit; '-' missing, '+' other commit,
    # 'U' conflicted.
    bad="$(git -C "$dir" submodule status --recursive | grep -v '^ ' || true)"
    if [[ -n "$bad" ]]; then
        echo "error: libplacebo submodules are not at the commits $LIBPLACEBO_COMMIT records:" >&2
        echo "$bad" >&2
        return 1
    fi
    # Changed or added files, in the tree and in its submodules. Python's
    # byte-code caches (from libplacebo's code generators, run by an earlier
    # build of a cached tree) are not source; untracked files inside the
    # submodules are not listed.
    bad="$(git -C "$dir" status --porcelain --ignore-submodules=untracked --untracked-files=all \
           | grep -vE '(^|/)__pycache__/|\.pyc$' || true)"
    if [[ -n "$bad" ]]; then
        echo "error: libplacebo source tree has local changes:" >&2
        echo "$bad" >&2
        return 1
    fi
    echo "libplacebo source: commit $head (v$LIBPLACEBO_VER), submodules:"
    git -C "$dir" submodule status --recursive
}

clone_libplacebo() {  # clone_libplacebo <dir>: a fresh clone of tag v$LIBPLACEBO_VER
    local dir="$1" repo=https://code.videolan.org/videolan/libplacebo.git
    fresh_dir "$dir"
    if ! git -c advice.detachedHead=false clone --quiet --depth 1 --branch "v$LIBPLACEBO_VER" \
            --recurse-submodules --shallow-submodules "$repo" "$dir"; then
        echo "error: no tag v$LIBPLACEBO_VER in $repo; its newest tags:" >&2
        git ls-remote --tags --refs "$repo" | awk -F/ '{ print $NF }' | sort -V | tail -n 8 >&2
        exit 1
    fi
}

build_libplacebo() {  # mpv's renderer
    # Video Player's own fixes to libplacebo (packaging/libplacebo-patches:
    # what each fixes is in its README; tests/libplacebo-patches/check.sh
    # proves them on Linux). Their hash is part of the recipe id, so a
    # changed patch rebuilds libplacebo and libmpv.
    local patches="$HERE/../libplacebo-patches"
    local id; id="libplacebo-$LIBPLACEBO_VER-$LIBPLACEBO_COMMIT-1-patches-$(bash "$patches/apply.sh" --id)"
    stamp_ok libplacebo "$id" && return 0
    local dir="$SRC/libplacebo-$LIBPLACEBO_VER"
    # Checked on every build. A tree kept from an earlier build (the CI
    # cache) that fails the check is cloned again once; a fresh clone that
    # fails it stops the build (the tag no longer names the pinned commit).
    if [[ -d "$dir/.git" ]] && ! check_libplacebo_src "$dir"; then
        echo "the kept libplacebo tree does not match the pin; cloning it again" >&2
        rm -rf "${dir:?}"
    fi
    if [[ ! -d "$dir/.git" ]]; then
        clone_libplacebo "$dir"
        if ! check_libplacebo_src "$dir"; then
            echo "error: a fresh clone of tag v$LIBPLACEBO_VER does not match LIBPLACEBO_COMMIT;" >&2
            echo "       the tag may have been moved upstream: check before changing the pin" >&2
            rm -rf "${dir:?}"
            exit 1
        fi
    fi
    # The pinned tree stays as it is, so the check above holds on the next
    # build; the patches go into a fresh copy of it, which is what's built.
    local work="$BUILD/src-libplacebo"
    fresh_dir "$work"
    cp -R "$dir/." "$work/"
    bash "$patches/apply.sh" "$work"
    PYTHONDONTWRITEBYTECODE=1 meson_build "$work" "$BUILD/libplacebo" \
        -Dvulkan=disabled -Dopengl=enabled -Dd3d11=disabled \
        -Dglslang=disabled -Dshaderc=disabled -Dlcms=disabled -Dlibdovi=disabled \
        -Dunwind=disabled -Dxxhash=disabled \
        -Ddemos=false -Dtests=false
    stamp_set libplacebo "$id"
}

# The mpv source tree must be exactly $MPV_COMMIT, with nothing changed or
# added (as for libplacebo: a commit id pins every file).
check_mpv_src() {  # check_mpv_src <dir>: returns 1 on any mismatch
    local dir="$1" head bad
    head="$(git -C "$dir" rev-parse HEAD)"
    if [[ "$head" != "$MPV_COMMIT" ]]; then
        echo "error: mpv source is at commit $head, expected $MPV_COMMIT" >&2
        return 1
    fi
    bad="$(git -C "$dir" status --porcelain --untracked-files=all | grep -vE '(^|/)__pycache__/|\.pyc$' || true)"
    if [[ -n "$bad" ]]; then
        echo "error: mpv source tree has local changes:" >&2
        echo "$bad" >&2
        return 1
    fi
    echo "mpv source: commit $head ($MPV_VER)"
}

build_mpv() {
    local id; id="$(recipe "mpv-$MPV_VER-$MPV_COMMIT-4" ffmpeg libass libplacebo)"
    stamp_ok mpv "$id" && return 0
    local dir="$SRC/mpv-git"
    if [[ -d "$dir/.git" ]] && ! check_mpv_src "$dir"; then
        echo "the kept mpv tree does not match the pin; fetching it again" >&2
        rm -rf "${dir:?}"
    fi
    if [[ ! -d "$dir/.git" ]]; then
        fresh_dir "$dir"
        git -C "$dir" init --quiet
        # GitHub serves any commit of the repository by its id.
        git -C "$dir" fetch --quiet --depth 1 https://github.com/mpv-player/mpv.git "$MPV_COMMIT"
        git -C "$dir" -c advice.detachedHead=false checkout --quiet FETCH_HEAD
        check_mpv_src "$dir" || { rm -rf "${dir:?}"; exit 1; }
    fi
    # libmpv is the one shared library; everything under it is static.
    # mpv's macOS code (needed for the OpenGL/VideoToolbox interop) is partly
    # Swift; swiftc gets the minimum macOS as an explicit target.
    # The static C++ libraries (harfbuzz, libplacebo) need libc++.
    local saved_ldflags="$LDFLAGS"
    LDFLAGS="$LDFLAGS -lc++"
    meson_build "$dir" "$BUILD/mpv" \
        --default-library=shared \
        -Dlibmpv=true -Dcplayer=false \
        -Dgl=enabled -Dplain-gl=enabled -Dcocoa=enabled -Dgl-cocoa=enabled \
        -Dvideotoolbox-gl=enabled -Dcoreaudio=enabled \
        -Dswift-build=enabled -Dswift-flags="-target $ARCH-apple-macos$MIN_MACOS" \
        -Dmacos-media-player=disabled -Dmacos-touchbar=disabled -Dmacos-cocoa-cb=disabled \
        -Dlua=disabled -Djavascript=disabled \
        -Dvulkan=disabled -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled
    LDFLAGS="$saved_ldflags"
    # An absolute install name, so the app links to this exact file and
    # macdeployqt finds it and copies it into the bundle.
    local lib
    lib="$(cd "$PREFIX/lib" && ls libmpv.*.dylib | head -n1)"
    [[ -n "$lib" ]] || { echo "error: mpv installed no libmpv.*.dylib" >&2; exit 1; }
    install_name_tool -id "$PREFIX/lib/$lib" "$PREFIX/lib/$lib"
    codesign --force --sign - "$PREFIX/lib/$lib"
    stamp_set mpv "$id"
}

# --- main -------------------------------------------------------------------------
for a in "${ARCHS[@]}"; do
    log "building libmpv for $a, minimum macOS $MIN_MACOS"
    setup_arch "$a"
    build_dav1d
    build_zlib_pc
    build_libogg
    build_libvorbis
    build_libopenmpt
    build_ffmpeg
    build_freetype
    build_fribidi
    build_harfbuzz
    build_libass
    build_libplacebo
    build_mpv
done

# One library with every architecture built (a plain copy with one).
UNI="$OUT/universal"
fresh_dir "$UNI"
mkdir -p "$UNI/lib" "$UNI/include"
cp -R "$OUT/${ARCHS[0]}/include/mpv" "$UNI/include/"
LIBNAME="$(cd "$OUT/${ARCHS[0]}/lib" && ls libmpv.*.dylib | head -n1)"
inputs=()
for a in "${ARCHS[@]}"; do inputs+=("$OUT/$a/lib/$LIBNAME"); done
lipo -create "${inputs[@]}" -output "$UNI/lib/$LIBNAME"
install_name_tool -id "$UNI/lib/$LIBNAME" "$UNI/lib/$LIBNAME"
ln -sf "$LIBNAME" "$UNI/lib/libmpv.dylib"
codesign --force --sign - "$UNI/lib/$LIBNAME"

log "result: $UNI/lib/$LIBNAME"
lipo -info "$UNI/lib/$LIBNAME"
"$(dirname "$0")/macho-report.sh" "$UNI/lib/$LIBNAME"
