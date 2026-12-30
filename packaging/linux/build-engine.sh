#!/usr/bin/env bash
# Builds libmpv for the Linux AppImage, by the Mac's recipe
# (packaging/macos/build-libmpv.sh): the same FFmpeg with Video Player's
# fixes, dav1d, libopenmpt, libass with its libraries, libplacebo and mpv, at
# the same versions, all inside one libmpv.so.2. So a security fix taken for
# the Mac reaches Linux with it, whatever the distribution has.
#
# Runs in the build container: use packaging/linux/build-appimage.sh.
# Result: /work/engine (lib/libmpv.so.2, include/mpv).
#
# Every source is pinned. The versions, commits and hashes are the ones that
# the Windows engine's script prints (--print-pins), which takes them from
# the Mac's, so the three can't drift apart. Only what Linux alone needs is
# pinned here.
#
# What stays outside libmpv.so.2 is what has to fit the computer it runs on:
# VA-API (libva, which loads the graphics driver's own decoder), PulseAudio
# and ALSA (sound), fontconfig (the system's fonts). NVIDIA's decoder is
# loaded by name, when there is one.
set -euo pipefail

# NVIDIA's decoder interface (headers alone). Not the newest: each version asks
# for a newer NVIDIA driver, and this one is the oldest that FFmpeg 8 takes.
NVCODEC_VER=12.1.14.1
NVCODEC_COMMIT=7c8e7fc751f803c672b42c37d9199c8a4f98b327   # FFmpeg/nv-codec-headers n12.1.14.1
# mpv opens the graphics chip's decoder through these two; Ubuntu 22.04's
# libdrm is older than mpv takes. Ubuntu's own copies of the release files.
UBUNTU=https://snapshot.ubuntu.com/ubuntu/20261215T000000Z/pool
LIBDRM_VER=2.4.120
LIBDRM_SHA256=3bf55363f76c7250946441ab51d3a6cc0ae518055c0ff017324ab76cdefb327a
LIBDISPLAY_INFO_VER=0.1.1
LIBDISPLAY_INFO_SHA256=a5aeef57817916286526292ec816a5338c4d3c0094ce91e584fc82b57070a44f

. "$(dirname "${BASH_SOURCE[0]}")/common.sh"

pins="$(bash "$REPO/packaging/windows/build-libmpv.sh" --print-pins)"
for v in FFMPEG_VER FFMPEG_COMMIT MPV_VER MPV_COMMIT LIBPLACEBO_COMMIT DAV1D_COMMIT LIBOPENMPT_COMMIT FREETYPE_COMMIT \
         FRIBIDI_VER FRIBIDI_SHA256 HARFBUZZ_VER HARFBUZZ_SHA256 LIBASS_VER LIBASS_SHA256 ZLIB_VER ZLIB_SHA256; do
    printf -v "$v" '%s' "$(sed -n "s/^$v=//p" <<< "$pins")"
    [[ -n ${!v} ]] || die "packaging/windows/build-libmpv.sh --print-pins names no $v"
done
PATCHES="$REPO/packaging/ffmpeg-patches"

OUT="$WORK/engine"; BUILD="$WORK/build-engine"; PREFIX="$WORK/engine-parts"
id="$({ echo "$pins"; cat "${BASH_SOURCE[0]}" "$(dirname "${BASH_SOURCE[0]}")/common.sh" "$REPO/packaging/linux/Dockerfile"; } | sha256sum | cut -c1-16)"
if [[ -f $OUT/.id && "$(cat "$OUT/.id")" == "$id" ]]; then echo "engine: up to date ($id)"; exit 0; fi

export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"   # first; then the container's own, for libva and the like
export CFLAGS="-O2 -fPIC -I$PREFIX/include -ffile-prefix-map=$WORK=/build" LDFLAGS="-L$PREFIX/lib"
export CXXFLAGS="$CFLAGS"

sources() {
    git_at ffmpeg https://github.com/FFmpeg/FFmpeg "$FFMPEG_COMMIT"
    git_at mpv https://github.com/mpv-player/mpv "$MPV_COMMIT"
    git_at libplacebo https://github.com/haasn/libplacebo "$LIBPLACEBO_COMMIT" --submodules
    git_at dav1d https://github.com/videolan/dav1d "$DAV1D_COMMIT"
    git_at freetype https://github.com/freetype/freetype "$FREETYPE_COMMIT"
    git_at openmpt https://github.com/OpenMPT/openmpt "$LIBOPENMPT_COMMIT"
    git_at nv-codec-headers https://github.com/FFmpeg/nv-codec-headers "$NVCODEC_COMMIT"
    fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" "zlib-$ZLIB_VER.tar.gz" "$ZLIB_SHA256"
    fetch "https://github.com/fribidi/fribidi/releases/download/v$FRIBIDI_VER/fribidi-$FRIBIDI_VER.tar.xz" "fribidi-$FRIBIDI_VER.tar.xz" "$FRIBIDI_SHA256"
    fetch "https://github.com/harfbuzz/harfbuzz/releases/download/$HARFBUZZ_VER/harfbuzz-$HARFBUZZ_VER.tar.xz" "harfbuzz-$HARFBUZZ_VER.tar.xz" "$HARFBUZZ_SHA256"
    fetch "https://github.com/libass/libass/releases/download/$LIBASS_VER/libass-$LIBASS_VER.tar.xz" "libass-$LIBASS_VER.tar.xz" "$LIBASS_SHA256"
    fetch "$UBUNTU/main/libd/libdrm/libdrm_$LIBDRM_VER.orig.tar.xz" "libdrm-$LIBDRM_VER.tar.xz" "$LIBDRM_SHA256"
    fetch "$UBUNTU/universe/libd/libdisplay-info/libdisplay-info_$LIBDISPLAY_INFO_VER.orig.tar.gz" "libdisplay-info-$LIBDISPLAY_INFO_VER.tar.gz" "$LIBDISPLAY_INFO_SHA256"
}

meson_build() {  # meson_build <srcdir> <name> [meson options...]
    local src="$1" bld="$BUILD/$2"; shift 2
    fresh_dir "$bld"
    quiet "$bld.setup.log" meson setup "$bld" "$src" --prefix="$PREFIX" --libdir=lib --buildtype=release \
        --default-library=static --wrap-mode=nodownload "$@"
    quiet "$bld.build.log" meson compile -C "$bld" -j "$JOBS"
    quiet "$bld.install.log" meson install -C "$bld"
}
work_copy() { fresh_dir "$BUILD/src-$1"; git -C "$SRC/$1" archive HEAD | tar -x -C "$BUILD/src-$1"; }
unpack() { fresh_dir "$BUILD/src-$2"; tar -xf "$DL/$1" -C "$BUILD/src-$2" --strip-components=1; }

build_zlib() {
    unpack "zlib-$ZLIB_VER.tar.gz" zlib
    (cd "$BUILD/src-zlib" && quiet "$BUILD/zlib.log" ./configure --static --prefix="$PREFIX")
    quiet "$BUILD/zlib.build.log" make -C "$BUILD/src-zlib" -j "$JOBS" install
}
build_dav1d() { work_copy dav1d; meson_build "$BUILD/src-dav1d" dav1d -Denable_tools=false -Denable_tests=false; }
build_libopenmpt() {
    # As in the Windows engine: libopenmpt's own small stand-ins, miniz (.j2b)
    # and stb_vorbis (.oxm), and no minimp3, which only MO3 modules need.
    work_copy openmpt
    quiet "$BUILD/openmpt.log" make -C "$BUILD/src-openmpt" CONFIG=gcc CC=gcc CXX=g++ AR=ar \
        SHARED_LIB=0 STATIC_LIB=1 EXAMPLES=0 OPENMPT123=0 TEST=0 \
        NO_ZLIB=1 NO_MPG123=1 NO_OGG=1 NO_VORBIS=1 NO_VORBISFILE=1 NO_PORTAUDIO=1 NO_PORTAUDIOCPP=1 \
        NO_PULSEAUDIO=1 NO_SDL2=1 NO_SNDFILE=1 NO_FLAC=1 NO_MINIMP3=1 \
        PREFIX="$PREFIX" -j "$JOBS" install
    local syms; syms="$(nm "$PREFIX/lib/libopenmpt.a" 2>/dev/null)"
    grep -qE ' T stb_vorbis_open_pushdata$' <<< "$syms" || die "libopenmpt.a has no stb_vorbis (.oxm)"
    grep -qE ' T tinfl_decompress$' <<< "$syms" || die "libopenmpt.a has no miniz (.j2b)"
    if grep -qE ' T mp3dec_' <<< "$syms"; then die "libopenmpt.a holds minimp3, which the notices don't list"; fi
    local pc="$PREFIX/lib/pkgconfig/libopenmpt.pc"
    if grep -q '^Libs.private:' "$pc"; then sed -i 's/^Libs.private:.*/& -lstdc++ -lm/' "$pc"; else echo 'Libs.private: -lstdc++ -lm' >> "$pc"; fi
}
build_nvcodec() { quiet "$BUILD/nvcodec.log" make -C "$SRC/nv-codec-headers" PREFIX="$PREFIX" install; }
build_ffmpeg() {
    work_copy ffmpeg
    local s="$BUILD/src-ffmpeg"
    echo "$FFMPEG_VER" > "$s/RELEASE"   # as in the release tarball, which names the version
    bash "$PATCHES/apply.sh" "$s"
    fresh_dir "$BUILD/ffmpeg"
    # --disable-autodetect: only what is named here. LGPL build (no
    # --enable-gpl). Every decoder, demuxer, parser and filter stays enabled.
    (cd "$BUILD/ffmpeg" && quiet "$BUILD/ffmpeg.configure.log" "$s/configure" \
        --prefix="$PREFIX" --enable-static --disable-shared --enable-pic \
        --disable-programs --disable-doc --disable-debug --disable-autodetect \
        --enable-zlib --enable-iconv --enable-pthreads \
        --enable-vaapi --enable-libdrm --enable-ffnvcodec --enable-nvdec --enable-cuvid \
        --enable-libdav1d --enable-libopenmpt \
        --extra-cflags="$CFLAGS" --extra-cxxflags="$CXXFLAGS" --extra-ldflags="$LDFLAGS" --pkg-config-flags=--static)
    quiet "$BUILD/ffmpeg.build.log" make -C "$BUILD/ffmpeg" -j "$JOBS"
    quiet "$BUILD/ffmpeg.install.log" make -C "$BUILD/ffmpeg" install
}
build_freetype() {
    work_copy freetype
    meson_build "$BUILD/src-freetype" freetype -Dbrotli=disabled -Dbzip2=disabled -Dharfbuzz=disabled -Dpng=disabled \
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
        -Dicu=disabled -Dgraphite2=disabled -Dchafa=disabled \
        -Draster=disabled -Dvector=disabled -Dgpu=disabled -Dgpu_demo=disabled -Dsubset=disabled \
        -Dtests=disabled -Ddocs=disabled -Dutilities=disabled -Dintrospection=disabled
}
build_libass() {   # subtitles, with the system's fonts (fontconfig)
    unpack "libass-$LIBASS_VER.tar.xz" libass
    fresh_dir "$BUILD/libass"
    (cd "$BUILD/libass" && quiet "$BUILD/libass.log" "$BUILD/src-libass/configure" \
        --prefix="$PREFIX" --disable-shared --enable-static --with-pic --enable-fontconfig)
    quiet "$BUILD/libass.build.log" make -C "$BUILD/libass" -j "$JOBS" install
}
build_libplacebo() {   # mpv's renderer; OpenGL alone, as on the Mac (its patches are for the Mac's rectangle textures)
    fresh_dir "$BUILD/src-libplacebo"
    cp -a "$SRC/libplacebo/." "$BUILD/src-libplacebo/"
    PYTHONDONTWRITEBYTECODE=1 meson_build "$BUILD/src-libplacebo" libplacebo \
        -Dvulkan=disabled -Dopengl=enabled -Dd3d11=disabled \
        -Dglslang=disabled -Dshaderc=disabled -Dlcms=disabled -Dlibdovi=disabled \
        -Dunwind=disabled -Dxxhash=disabled -Ddemos=false -Dtests=false
}
build_libdrm() {
    unpack "libdrm-$LIBDRM_VER.tar.xz" libdrm
    meson_build "$BUILD/src-libdrm" libdrm -Dintel=disabled -Dradeon=disabled -Damdgpu=disabled -Dnouveau=disabled \
        -Dvmwgfx=disabled -Dcairo-tests=disabled -Dman-pages=disabled -Dvalgrind=disabled -Dtests=false
}
build_libdisplay_info() {
    unpack "libdisplay-info-$LIBDISPLAY_INFO_VER.tar.gz" libdisplay-info
    meson_build "$BUILD/src-libdisplay-info" libdisplay-info
}
build_mpv() {
    # From the git checkout itself, so mpv names its version from git. One
    # shared library; every library built above goes into it, with none of
    # their names showing, so they can't meet the system's own copies
    # (FreeType's, which fontconfig loads; FFmpeg's).
    local link="$LDFLAGS -Wl,--exclude-libs,ALL -Wl,-Bsymbolic"
    # -Dprefer_static stays off: libva, PulseAudio, ALSA and fontconfig are
    # the system's. The static libraries need their own private ones named.
    meson_build "$SRC/mpv" mpv --default-library=shared --auto-features=disabled \
        -Dc_link_args="$link -lstdc++" \
        -Dlibmpv=true -Dcplayer=false -Dbuild-date=false \
        -Dgl=enabled -Dplain-gl=enabled -Degl=enabled -Ddrm=enabled \
        -Dvaapi=enabled -Dvaapi-drm=enabled -Dcuda-hwaccel=enabled -Dcuda-interop=enabled \
        -Dpulse=enabled -Dalsa=enabled -Diconv=enabled -Dzlib=enabled -Dvector=enabled -Dcplugins=disabled \
        -Dlua=disabled
    ! git -C "$SRC/mpv" status --porcelain --untracked-files=all | grep -vE '(^|/)__pycache__/|\.pyc$' \
        || die "the mpv build changed its source tree"
}
package() {
    fresh_dir "$OUT"; mkdir -p "$OUT/lib" "$OUT/include"
    cp -L "$PREFIX/lib/libmpv.so.2" "$OUT/lib/libmpv.so.2"
    strip --strip-unneeded "$OUT/lib/libmpv.so.2"
    ln -s libmpv.so.2 "$OUT/lib/libmpv.so"
    cp -r "$PREFIX/include/mpv" "$OUT/include/"
    # Nothing but mpv's own functions may show.
    local other; other="$(nm -D --defined-only "$OUT/lib/libmpv.so.2" | awk '{print $3}' | grep -v '^mpv_' || true)"
    [[ -z $other ]] || die "libmpv.so.2 shows names that aren't mpv's: $(head -n 5 <<< "$other")"
    readelf -d "$OUT/lib/libmpv.so.2" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/    needs \1/p'
    printf '%s' "$id" > "$OUT/.id"
}

step sources sources
ALL="zlib dav1d libopenmpt nvcodec libdrm libdisplay_info ffmpeg freetype fribidi harfbuzz libass libplacebo mpv"
# VP_STEPS="mpv" (say) builds only that again, for work on this script.
if [[ -z ${VP_STEPS+x} ]]; then fresh_dir "$BUILD"; fresh_dir "$PREFIX"; fi
for s in ${VP_STEPS-$ALL}; do step "$s" "build_$s"; done
step package package
