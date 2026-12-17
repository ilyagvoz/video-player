#!/usr/bin/env bash
# One command on a Linux machine (Ubuntu 24.04, x86-64): builds Video Player
# for 64-bit Windows, makes the Windows installer with Inno Setup under Wine,
# then, under Wine, installs it silently, runs the unit tests and the
# big-folder, odd-names and HDR colour window tests, plays the format test's
# sample clips with the installed app (the main list and the sample of every
# other file type the app offers, as the Linux format check does), checks the window-size and Fit rules, checks that the size
# comes back after a restart (with "Fit Every Video Automatically" off, as shipped, and turned on), and uninstalls. Prints PASS/FAIL per check and the time of every step.
#
#   scripts/wine/build-and-test.sh            # everything
#   scripts/wine/build-and-test.sh --no-apt   # don't install Ubuntu packages
#   scripts/wine/build-and-test.sh --dpi 144   # at 150 % display scaling
#       # (Windows' LogPixels: 120 is 125 %, 144 is 150 %, 168 is 175 %;
#       # 96, 100 %, is the default, and a run without --dpi sets it back)
#   scripts/wine/build-and-test.sh --no-offered
#       # play only the main list's clips, not the samples of the other offered
#       # types (tests/formats/offered_clips.py): 173 of 411 clips on
#       # 16 December 2026, 13 minutes of the checks' 52 on 4 cores. Making
#       # those needs sox and mpcenc (Ubuntu's sox and musepack-tools) too.
#   scripts/wine/build-and-test.sh --engine own --engine-archive FILE.7z --engine-sha256 SHA
#       # with Video Player's own libmpv (packaging/windows/build-libmpv.sh,
#       # packaging/windows/LIBMPV.md) instead of shinchiro's: a package on
#       # this machine, checked against its SHA-256; once one is published,
#       # --engine own alone takes the one get-libmpv-windows.ps1 pins
#       # ($OwnAsset, $OwnUrl, $OwnSha256). VP_LIBMPV_ENGINE,
#       # VP_LIBMPV_ARCHIVE and MPV_DEV_SHA256 set the same.
#
# It changes the machine's package setup (use a throwaway machine or
# container, or --no-apt after installing its step 1 packages yourself): it adds
# the i386 architecture (Wine's 32-bit part, which Inno Setup needs), installs
# the packages, and creates /run/user/<uid> if it is missing.
#
# Work folder: build-wine/ in the checkout (VP_WINE_WORK changes it). Qt and
# the downloads are kept there, so a second run skips them (a cold run builds
# Qt twice, for Linux and for Windows: about 25 minutes on 4 cores).
#
# What it uses, all fetched by this script and checked against SHA-256 pins:
#   - llvm-mingw (clang, lld, libc++, Universal C runtime) from its own
#     GitHub releases (mstorsjo/llvm-mingw)
#   - libmpv: the same shinchiro package and pin as the Windows builds
#     (scripts/ci/get-libmpv-windows.ps1), or with --engine own Video
#     Player's own (packaging/windows/build-libmpv.sh)
#   - Inno Setup from its own GitHub releases (jrsoftware/issrc)
#   - Qt 6.10.1, the installers' Qt (scripts/local/build-windows.ps1), built
#     here from Qt's own qtbase source at the v6.10.1 tag (git, from Qt's
#     GitHub mirror, checked against the tag's commit; Qt's download site,
#     which aqtinstall uses, is not reachable from every machine): once for
#     Linux, for its build tools (moc, rcc, uic), and once for Windows, with
#     the fixes in scripts/wine/qt-patches. The installers use Qt's own MSVC
#     build of that source: this one has Qt's code and Windows feature
#     choices (DirectWrite fonts, dynamic OpenGL, native child windows), but
#     another compiler and C++ runtime, so it proves the code, the packaging
#     and the installer script against the installers' Qt, not that exact
#     binary.
#   - Wine, FFmpeg, Xvfb, openbox from Ubuntu.
#
# This is a test build: the installer it makes is not for release (its Qt,
# C++ runtime and compiler differ from the release build, and the third-party
# notices it carries are written for the release build).

set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="${VP_WINE_WORK:-$REPO/build-wine}"
JOBS="${JOBS:-$(nproc)}"
XDISPLAY="${VP_WINE_DISPLAY:-:93}"
SCREEN="${VP_WINE_SCREEN:-1920x1080}"
DO_APT=1
OFFERED=1
DPI=96
CHECK_ARGS=()
ENGINE="${VP_LIBMPV_ENGINE:-shinchiro}"
ENGINE_ARCHIVE="${VP_LIBMPV_ARCHIVE:-}"
ENGINE_SHA256="${MPV_DEV_SHA256:-}"
while [ $# -gt 0 ]; do
    case "$1" in
        --no-apt) DO_APT=0 ;;
        --engine) ENGINE="$2"; shift ;;
        --engine-archive) ENGINE_ARCHIVE="$2"; shift ;;
        --engine-sha256) ENGINE_SHA256="$2"; shift ;;
        --no-offered) OFFERED=0; CHECK_ARGS+=(--no-offered) ;;
        --dpi) DPI="$2"; shift ;;
        --phases) CHECK_ARGS+=(--phases "$2"); shift ;;
        --only) CHECK_ARGS+=(--only "$2"); shift ;;
        --mpv-option) CHECK_ARGS+=(--mpv-option "$2"); shift ;;
        -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done

# ---- pins ---------------------------------------------------------------------
LLVM_MINGW_TAG=20231128   # LLVM 17.0.6, the version of Qt's own llvm-mingw builds
LLVM_MINGW_ASSET="llvm-mingw-${LLVM_MINGW_TAG}-ucrt-ubuntu-20.04-x86_64.tar.xz"
LLVM_MINGW_SHA256=0f21ff3be90311092fe32e0e30878ef3ae9d9437b8d9ac25ef279e0d84e9bb8e
INNO_VERSION=6.6.1
INNO_SHA256=d243ce440c02705530699554fb9612b9b2bd7a2a90629cdb7f41e66f5faeb91f
QT_VERSION=6.10.1                                # the installers' Qt (scripts/local/build-windows.ps1)
QT_GIT_URL=https://github.com/qt/qtbase.git      # as packaging/third-party/tools/import-qt.py reads it
QT_GIT_TAG=v$QT_VERSION
QT_GIT_COMMIT=90b845d15ffb97693dba527385db83510ebd121a   # what the tag names
# The colour emoji font Wine offers the app (emoji_font): Mozilla's Twemoji,
# a COLR font with outlines, as Windows' own Segoe UI Emoji is.
TWEMOJI_TAG=v0.7.0
TWEMOJI_SHA256=6d90152ee0d29e82fe2a87793af5aa4b7ad13e6538360889e141e81ed299ee8e
MPV_GETTER="$REPO/scripts/ci/get-libmpv-windows.ps1"
MPV_ASSET=$(sed -n "s/^\$PinnedAsset *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
MPV_SHA256=$(sed -n "s/^\$PinnedSha256 *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
MPV_TAG=$(echo "$MPV_ASSET" | sed -n 's/^mpv-dev-x86_64-\([0-9]\{8\}\)-git-.*/\1/p')
[ -n "$MPV_ASSET" ] && [ -n "$MPV_SHA256" ] && [ -n "$MPV_TAG" ] || { echo "can't read the libmpv pin from $MPV_GETTER" >&2; exit 1; }
# Video Player's own libmpv (--engine own): a package given here, or the one
# the getter pins once it is published.
case "$ENGINE" in
    shinchiro) ;;
    own)
        OWN_ASSET=$(sed -n "s/^\$OwnAsset *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
        OWN_URL=$(sed -n "s/^\$OwnUrl *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
        OWN_SHA256=$(sed -n "s/^\$OwnSha256 *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
        if [ -n "$ENGINE_ARCHIVE" ]; then
            [ -f "$ENGINE_ARCHIVE" ] || { echo "no file $ENGINE_ARCHIVE" >&2; exit 1; }
            ENGINE_ARCHIVE="$(cd "$(dirname "$ENGINE_ARCHIVE")" && pwd)/$(basename "$ENGINE_ARCHIVE")"
            [ "$(basename "$ENGINE_ARCHIVE")" = "$OWN_ASSET" ] && [ -z "$ENGINE_SHA256" ] && ENGINE_SHA256="$OWN_SHA256"
        else
            [ -n "$OWN_ASSET" ] && [ -n "$OWN_URL" ] && [ -n "$OWN_SHA256" ] \
                || { echo "the own libmpv isn't published yet (\$OwnAsset, \$OwnUrl, \$OwnSha256 empty in $MPV_GETTER): give --engine-archive and --engine-sha256" >&2; exit 1; }
            [ -z "$ENGINE_SHA256" ] && ENGINE_SHA256="$OWN_SHA256"
        fi
        [ -n "$ENGINE_SHA256" ] || { echo "--engine-archive needs --engine-sha256" >&2; exit 1; }
        ENGINE_SHA256=$(echo "$ENGINE_SHA256" | tr 'A-F' 'a-f')
        export VP_LIBMPV_ENGINE=own   # check-wine.py: the own engine's notices
        ;;
    *) echo "--engine must be shinchiro or own, not $ENGINE" >&2; exit 2 ;;
esac

DL="$WORK/downloads"
DEPS="$WORK/deps"
LLVM_MINGW="$DEPS/llvm-mingw-$LLVM_MINGW_TAG"
MPV_DIR="$DEPS/mpv-$MPV_TAG"
[ "$ENGINE" = own ] && MPV_DIR="$DEPS/mpv-own-${ENGINE_SHA256:0:12}"
QT_SRC="$DL/qtbase-$QT_VERSION"         # the git checkout, kept as fetched
QT_HOST="$DEPS/qt-$QT_VERSION-linux"     # moc, rcc, uic for the Windows build
QT_WIN="$DEPS/qt-$QT_VERSION-windows-llvm-mingw"
BUILD="$WORK/build"
STAGE="$WORK/stage"
DIST="$WORK/dist"
CLIPS="$WORK/clips"
COLOR_CLIPS="$WORK/color-clips"
OUT="$WORK/results"
export WINEPREFIX="$WORK/wineprefix" WINEARCH=win64 WINEDEBUG=-all
export WINEDLLOVERRIDES="mscoree,mshtml="   # no Mono/Gecko download prompts
SUDO=""; [ "$(id -u)" -eq 0 ] || SUDO=sudo

mkdir -p "$WORK" "$DL" "$DEPS"
TIMINGS="$WORK/timings.txt"; : > "$TIMINGS"
step() {   # step "name" command...  (times it; stops the script if it fails)
    local name="$1"; shift
    echo; echo "=== $name"
    local t0=$SECONDS
    "$@"
    local dt=$((SECONDS - t0))
    printf '%-52s %5d s\n' "$name" "$dt" | tee -a "$TIMINGS"
}

# ---- 1. Ubuntu packages ------------------------------------------------------------
packages() {
    # wine: the wine, wineserver and wineboot commands (wine64 and wine32
    # are only the loaders); xz-utils: llvm-mingw's .tar.xz; g++ and git:
    # Qt's source and its Linux build (the build tools). The colour emoji
    # font comes with the downloads (emoji_font). sox and musepack-tools
    # (mpcenc): some samples of the offered types (offered_clips.py).
    local pkgs=(wine wine64 wine32:i386 xz-utils p7zip-full patch xvfb openbox tint2 wmctrl xdotool x11-utils imagemagick
                libgl1-mesa-dri ffmpeg cmake ninja-build g++ git
                python3 python3-pil curl ca-certificates fontconfig sox musepack-tools)
    if [ $DO_APT -eq 1 ]; then
        grep -qx i386 <<<"$(dpkg --print-foreign-architectures)" || $SUDO dpkg --add-architecture i386
        $SUDO apt-get update -qq
        DEBIAN_FRONTEND=noninteractive $SUDO apt-get install -y -qq --no-install-recommends "${pkgs[@]}" >/dev/null
    fi
    for c in wine wineserver wineboot xz curl 7z patch Xvfb openbox tint2 wmctrl xdotool xwininfo xprop import ffmpeg cmake ninja g++ git fc-list; do
        command -v "$c" >/dev/null || { echo "missing: $c (run without --no-apt, or install it)"; exit 1; }
    done
    /usr/bin/python3 -c 'import PIL' || { echo "missing: python3-pil"; exit 1; }
    if [ $OFFERED -eq 1 ]; then
        for c in sox mpcenc; do
            command -v "$c" >/dev/null || { echo "missing: $c, for the offered types' samples (install sox and musepack-tools, or run with --no-offered)"; exit 1; }
        done
    fi
    # Ubuntu's Wine 9.0 crashes at start ("free(): invalid pointer" in
    # wineserver) when the user's runtime folder is missing, as on servers
    # and containers. A desktop session always has it.
    local rt="/run/user/$(id -u)"
    if [ ! -d "$rt" ]; then $SUDO mkdir -p "$rt"; $SUDO chown "$(id -u):$(id -g)" "$rt"; $SUDO chmod 700 "$rt"; fi
    wine --version
}

# ---- 2. downloads, checked against the pins ---------------------------------------
fetch() {   # fetch <url> <file> <sha256>
    local url="$1" file="$2" sha="$3"
    if [ ! -f "$file" ] || [ "$(sha256sum "$file" | cut -d' ' -f1)" != "$sha" ]; then
        echo "downloading $url"
        mkdir -p "$(dirname "$file")"
        curl -fsSL --retry 3 -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi
    local got; got=$(sha256sum "$file" | cut -d' ' -f1)
    if [ "$got" != "$sha" ]; then echo "SHA-256 mismatch for $file: expected $sha, got $got" >&2; exit 1; fi
    echo "ok: $(basename "$file") matches its pin"
}
downloads() {
    fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM_MINGW_TAG/$LLVM_MINGW_ASSET" \
          "$DL/llvm-mingw/$LLVM_MINGW_ASSET" "$LLVM_MINGW_SHA256"
    local mpv_pkg="$DL/mpv/$MPV_ASSET"
    if [ "$ENGINE" = own ] && [ -n "$ENGINE_ARCHIVE" ]; then
        mpv_pkg="$ENGINE_ARCHIVE"
        local got; got=$(sha256sum "$mpv_pkg" | cut -d' ' -f1)
        [ "$got" = "$ENGINE_SHA256" ] || { echo "SHA-256 mismatch for $mpv_pkg: expected $ENGINE_SHA256, got $got" >&2; exit 1; }
        echo "ok: $(basename "$mpv_pkg") (Video Player's own libmpv) matches its SHA-256"
    elif [ "$ENGINE" = own ]; then
        mpv_pkg="$DL/mpv/$OWN_ASSET"
        fetch "$OWN_URL" "$mpv_pkg" "$ENGINE_SHA256"
    else
        fetch "https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/$MPV_TAG/$MPV_ASSET" \
              "$mpv_pkg" "$MPV_SHA256"
    fi
    fetch "https://github.com/jrsoftware/issrc/releases/download/is-${INNO_VERSION//./_}/innosetup-$INNO_VERSION.exe" \
          "$DL/inno/innosetup-$INNO_VERSION.exe" "$INNO_SHA256"
    if [ ! -x "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++" ]; then
        rm -rf "$LLVM_MINGW" "$DEPS/x"; mkdir -p "$DEPS/x"
        tar -C "$DEPS/x" -xf "$DL/llvm-mingw/$LLVM_MINGW_ASSET"
        mv "$DEPS/x/${LLVM_MINGW_ASSET%.tar.xz}" "$LLVM_MINGW"; rmdir "$DEPS/x"
    fi
    if [ ! -f "$MPV_DIR/include/mpv/client.h" ]; then
        rm -rf "$MPV_DIR"; mkdir -p "$MPV_DIR"
        7z x -y "-o$MPV_DIR" "$mpv_pkg" >/dev/null
    fi
    "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++" --version | head -1
    ls "$MPV_DIR"
    emoji_font
}
# Wine offers Windows programs the machine's fonts, through fontconfig, and
# the app draws file names: an emoji in one is drawn with the colour emoji
# font in view. On Windows that is Segoe UI Emoji (COLR: outlines with
# colour layers). On Ubuntu it is usually Noto Color Emoji
# (fonts-noto-color-emoji), which has colour bitmaps only (CBDT), and Wine
# 9.0's DirectWrite, which Qt 6.10 draws text with, measures every glyph of
# that font as nonsense (advance 32767, left side bearing -31457872, height
# 1073754476 font units; Windows' DirectWrite reads the font's own
# metrics): Qt then reads past its glyph cache and crashes as it draws an
# emoji, as tst_odd_names and the emoji-named starts of check-wine.py did,
# or, where it draws ordinary text with that font, sizes the cache from those
# numbers and grows to many GB (scripts/wine/fonts.sh).
# So the checks run with a fontconfig setup of their own (FONTCONFIG_FILE,
# exported for every later step, and for later runs by hand through
# scripts/wine/run.sh): the machine's fonts without its colour
# fonts, plus Mozilla's Twemoji, a COLR font with outlines like Segoe UI
# Emoji, which Wine measures properly. Hiding a font with fontconfig's
# rejectfont is not enough: Wine reads each font folder's fontconfig cache
# itself, rejected fonts included, and then offered Noto Color Emoji to
# every other program start. So the machine's fonts are offered as links in
# a folder of their own, the colour ones left out, and Wine sees no other
# font folder. The emoji-named starts need a colour emoji font to mean
# anything, so the run stops here unless Twemoji is the one colour font in
# view.
emoji_font() {
    local font="$DL/twemoji/Twemoji.Mozilla-$TWEMOJI_TAG.ttf" fc="$WORK/fontconfig"
    local conf="$fc/fonts.conf" sys="$fc/system"
    fetch "https://github.com/mozilla/twemoji-colr/releases/download/$TWEMOJI_TAG/Twemoji.Mozilla.ttf" \
          "$font" "$TWEMOJI_SHA256"
    mkdir -p "$fc/fonts"
    cp "$font" "$fc/fonts/Twemoji.Mozilla.ttf"
    # The machine's own fonts, as its own fontconfig lists them.
    local all colour keep
    all=$(env -u FONTCONFIG_FILE fc-list --format '%{file}\n' | grep -v "^$fc/" | sort -u)
    colour=$(env -u FONTCONFIG_FILE fc-list --format '%{file}\n' :color=true | sort -u)
    keep=$(comm -23 <(printf '%s\n' "$all") <(printf '%s\n' "$colour") | grep -v '^$' || true)
    [ -n "$keep" ] || { echo "fontconfig lists no fonts on this machine" >&2; exit 1; }
    printf '%s\n' "$colour" | grep -v '^$' > "$fc/left-out.txt" || true
    if [ "$(cat "$fc/system.list" 2>/dev/null)" != "$keep" ]; then
        rm -rf "$sys"; mkdir -p "$sys"
        local i=0 f
        while IFS= read -r f; do i=$((i + 1)); ln -s "$f" "$sys/$i-${f##*/}"; done <<< "$keep"
        printf '%s\n' "$keep" > "$fc/system.list"
    fi
    cat > "$conf" <<EOF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<!-- Written by scripts/wine/build-and-test.sh (emoji_font): the machine's
     fonts, as links, without its colour fonts, plus Twemoji. The machine's
     conf.d still sets the families and rendering. -->
<fontconfig>
  <dir>$sys</dir>
  <dir>$fc/fonts</dir>
  <cachedir>$fc/cache</cachedir>
  <include ignore_missing="yes">/etc/fonts/conf.d</include>
</fontconfig>
EOF
    export FONTCONFIG_FILE="$conf"
    fc-cache "$sys" "$fc/fonts" >/dev/null
    local seen; seen=$(fc-list :color=true family | sort -u)
    [ "$seen" = "Twemoji Mozilla" ] || { echo "colour fonts in view: ${seen:-none}; want Twemoji Mozilla alone ($conf)" >&2; exit 1; }
    echo "colour emoji font: $seen; $(wc -l < "$fc/system.list") of the machine's font files in view, $(grep -c . "$fc/left-out.txt" || true) colour ones left out (FONTCONFIG_FILE=$conf)"
}

# ---- 3. Qt 6.10.1, from Qt's own source: for Linux (tools), then Windows ----
qt_source() {
    # One shallow clone of the tag, kept in downloads/ and never changed (the
    # builds work on a copy): its commit must be the pinned one.
    if [ "$(git -C "$QT_SRC" rev-parse HEAD 2>/dev/null)" != "$QT_GIT_COMMIT" ]; then
        rm -rf "$QT_SRC"
        git -c advice.detachedHead=false clone -q --depth 1 --branch "$QT_GIT_TAG" "$QT_GIT_URL" "$QT_SRC"
    fi
    local got; got=$(git -C "$QT_SRC" rev-parse HEAD)
    [ "$got" = "$QT_GIT_COMMIT" ] || { echo "Qt source: $QT_GIT_TAG is commit $got, not the pinned $QT_GIT_COMMIT" >&2; exit 1; }
    [ -z "$(git -C "$QT_SRC" status --porcelain)" ] || { echo "Qt source: $QT_SRC has local changes; delete it to fetch it again" >&2; exit 1; }
    echo "ok: qtbase $QT_GIT_TAG is the pinned commit $QT_GIT_COMMIT"
}
qt_copy_source() {   # qt_copy_source <dir>: a clean copy of the checkout, without .git
    rm -rf "$1"; mkdir -p "$1"
    tar -C "$QT_SRC" --exclude=.git -cf - . | tar -C "$1" -xf -
}
qt_for_linux() {
    # Only for the build tools that the Windows build runs here (moc, rcc,
    # uic, ...): a cross-build of Qt, and of the app, needs them from a Qt of
    # the same version for this machine (QT_HOST_PATH). So: Core, Gui and
    # Widgets, with no platform plugin or OpenGL, and nothing else.
    local stamp="$QT_HOST/.built-$QT_GIT_COMMIT"
    if [ -f "$stamp" ]; then echo "Qt $QT_VERSION for Linux (tools) already built: $QT_HOST"; return; fi
    qt_copy_source "$WORK/qt-src-linux"
    rm -rf "$QT_HOST"
    cmake --fresh -G Ninja -S "$WORK/qt-src-linux" -B "$WORK/qt-build-linux" \
        -DCMAKE_INSTALL_PREFIX="$QT_HOST" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
        -DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF \
        -DFEATURE_sql=OFF -DFEATURE_network=OFF -DFEATURE_dbus=OFF -DFEATURE_printsupport=OFF \
        -DFEATURE_concurrent=OFF -DFEATURE_xml=OFF -DFEATURE_testlib=OFF \
        -DINPUT_opengl=no -DFEATURE_vulkan=OFF -DFEATURE_xcb=OFF -DFEATURE_wayland=OFF \
        -DFEATURE_glib=OFF -DFEATURE_icu=OFF -DINPUT_openssl=no >"$WORK/qt-configure-linux.log" 2>&1 \
        || { tail -40 "$WORK/qt-configure-linux.log"; exit 1; }
    cmake --build "$WORK/qt-build-linux" --parallel "$JOBS" >"$WORK/qt-build-linux.log" 2>&1 \
        || { grep -B2 -A12 FAILED "$WORK/qt-build-linux.log" | head -60; exit 1; }
    cmake --install "$WORK/qt-build-linux" >/dev/null
    touch "$stamp"
    rm -rf "$WORK/qt-src-linux" "$WORK/qt-build-linux"
    ls "$QT_HOST/libexec"
}
qt_for_windows() {
    # "-network": Qt Network is built too (the app's single-instance
    # hand-off).
    # The stamp also names the patches in scripts/wine/qt-patches (their
    # SHA-256), so a Qt built without one of them is built again.
    local patches="$REPO/scripts/wine/qt-patches"
    # no .patch file (or no folder) means no fixes: Qt's source as it is
    local patch_files=() patch_id=none p
    for p in "$patches"/*.patch; do [ -f "$p" ] && patch_files+=("$p"); done
    if [ ${#patch_files[@]} -gt 0 ]; then
        patch_id=$(cat "${patch_files[@]}" | sha256sum | cut -c1-12)
    fi
    echo "Qt patches: ${#patch_files[@]} (stamp id $patch_id)"
    local stamp="$QT_WIN/.built-$QT_GIT_COMMIT-network-patches-$patch_id"
    if [ -f "$stamp" ]; then echo "Qt $QT_VERSION for Windows already built: $QT_WIN"; return; fi
    local src="$WORK/qt-src-windows"
    qt_copy_source "$src"
    # this project's own fixes to that Qt (each file says what and why)
    for p in ${patch_files[@]+"${patch_files[@]}"}; do
        patch -p1 --forward --batch -d "$src" < "$p" >/dev/null || { echo "Qt patch failed: $p" >&2; exit 1; }
    done
    rm -rf "$QT_WIN"   # an older build's files, if any, don't stay beside the new ones
    # Qt's Windows defaults otherwise, as in the installers' Qt: DirectWrite
    # fonts, dynamic OpenGL (opengl32.dll, else a software one), tablets.
    # Off: modules the app doesn't use (Qt Network stays on: the app's
    # single-instance hand-off uses its local sockets), and Qt's Wayland
    # scanner tool: Qt turns it on wherever this machine has wayland-scanner
    # (libwayland-bin), Windows or not, and then wants the Linux Qt's
    # qtwaylandscanner, which a Linux Qt built without wayland-scanner lacks
    # ("Failed to find the host tool Qt6::qtwaylandscanner").
    # --fresh: settings cached by an earlier, failed attempt don't count.
    cmake --fresh -G Ninja -S "$src" -B "$WORK/qt-build-windows" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/scripts/wine/llvm-mingw.cmake" -DLLVM_MINGW="$LLVM_MINGW" \
        -DQT_HOST_PATH="$QT_HOST" -DQT_HOST_PATH_CMAKE_DIR="$QT_HOST/lib/cmake" \
        -DCMAKE_INSTALL_PREFIX="$QT_WIN" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
        -DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF \
        -DFEATURE_sql=OFF -DFEATURE_network=ON -DFEATURE_dbus=OFF -DFEATURE_printsupport=OFF \
        -DFEATURE_concurrent=OFF -DFEATURE_xml=OFF -DFEATURE_vulkan=OFF \
        -DFEATURE_qtwaylandscanner=OFF >"$WORK/qt-configure-windows.log" 2>&1 \
        || { tail -40 "$WORK/qt-configure-windows.log"; exit 1; }
    # the Windows choices that matter for the app, from configure's summary
    grep -E "DirectWrite|Dynamic OpenGL|Desktop OpenGL|Direct 2D" "$WORK/qt-build-windows/config.summary" || true
    cmake --build "$WORK/qt-build-windows" --parallel "$JOBS" >"$WORK/qt-build-windows.log" 2>&1 \
        || { grep -B2 -A12 FAILED "$WORK/qt-build-windows.log" | head -60; exit 1; }
    cmake --install "$WORK/qt-build-windows" >/dev/null
    touch "$stamp"
    rm -rf "$src" "$WORK/qt-build-windows"
    ls "$QT_WIN/bin"
}

# ---- 4. the app ------------------------------------------------------------------------
app() {
    # VP_QT_DEPLOY=OFF: there is no windeployqt here; stage() copies Qt.
    # --no-zstd: the Linux rcc may compress with zstd, which this Qt can't read.
    # VP_UI_TESTS=ON: the window tests are built too (the owner's Windows
    # source build runs them), and check-wine.py runs the big-folder,
    # odd-names and HDR colour tests;
    # VP_TEST_DATA_DRIVE=Z: gives the tests their data path with Wine's drive
    # letter, as a real Windows path has one (tests/CMakeLists.txt).
    # A build folder configured against another Qt (an earlier run's Qt
    # 6.4.2, say) keeps that Qt's package folders in CMake's cache, and a new
    # CMAKE_PREFIX_PATH doesn't replace them: such a folder is configured
    # afresh, and the run stops unless every Qt package of the build is this
    # Qt's.
    local qt_mark="$BUILD/.vp-qt-for-windows" fresh=()
    [ "$(cat "$qt_mark" 2>/dev/null)" = "$QT_WIN $QT_GIT_COMMIT" ] || fresh=(--fresh)
    cmake ${fresh[@]+"${fresh[@]}"} -G Ninja -S "$REPO" -B "$BUILD" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/scripts/wine/llvm-mingw.cmake" -DLLVM_MINGW="$LLVM_MINGW" \
        "-DVP_FIND_ROOTS=$QT_WIN;$MPV_DIR" -DCMAKE_PREFIX_PATH="$QT_WIN" \
        -DQT_HOST_PATH="$QT_HOST" -DQT_HOST_PATH_CMAKE_DIR="$QT_HOST/lib/cmake" \
        -DMPV_DIR="$MPV_DIR" -DCMAKE_BUILD_TYPE=Release -DVP_QT_DEPLOY=OFF \
        -DVP_UI_TESTS=ON -DVP_TEST_DATA_DRIVE=Z: \
        -DCMAKE_AUTORCC_OPTIONS=--no-zstd >"$WORK/app-configure.log" 2>&1 \
        || { tail -30 "$WORK/app-configure.log"; exit 1; }
    # (its build tools' packages come from the Linux build of the same Qt)
    local other; other=$(sed -n 's/^Qt6[A-Za-z]*_DIR:PATH=//p' "$BUILD/CMakeCache.txt" | grep -v -e "^$QT_WIN/" -e "^$QT_HOST/" || true)
    [ -z "$other" ] || { echo "the app's build finds Qt outside $QT_WIN and $QT_HOST: $other" >&2; exit 1; }
    echo "$QT_WIN $QT_GIT_COMMIT" > "$qt_mark"
    echo "Qt for the app: $(sed -n 's/^Qt6_DIR:PATH=//p' "$BUILD/CMakeCache.txt")${fresh[@]+ (configured afresh)}"
    cmake --build "$BUILD" --parallel "$JOBS" 2>&1 | tail -3
    ls "$BUILD/bin"
}

# ---- 5. install folder: the app, libmpv, Qt and the C++ runtime -----------------
pe_imports() { "$LLVM_MINGW/bin/llvm-readobj" --coff-imports "$1" | sed -n 's/^ *Name: *//p'; }
stage() {
    rm -rf "$STAGE"
    cmake --install "$BUILD" --prefix "$STAGE" >/dev/null
    # Qt plugins, as Qt 6.10's windeployqt picks them for this app (Gui,
    # Widgets, Network): the Windows platform plugin alone of its kind, and
    # each plugin of the other kinds those modules use, as built here (Qt
    # SVG's are not: the installers carry them, but the app has no SVG).
    mkdir -p "$STAGE/platforms"
    cp "$QT_WIN/plugins/platforms/qwindows.dll" "$STAGE/platforms/"
    local kind
    for kind in styles imageformats iconengines generic networkinformation tls; do
        [ -d "$QT_WIN/plugins/$kind" ] || continue
        mkdir -p "$STAGE/$kind"
        cp "$QT_WIN/plugins/$kind/"*.dll "$STAGE/$kind/"
    done
    # every DLL the programs and plugins load from Qt or the toolchain, until
    # nothing new is needed (Windows' own DLLs stay out)
    local runtime="$LLVM_MINGW/x86_64-w64-mingw32/bin" changed=1
    while [ $changed -eq 1 ]; do
        changed=0
        while IFS= read -r -d '' pe; do
            for dll in $(pe_imports "$pe"); do
                [ -e "$STAGE/$dll" ] && continue
                for dir in "$QT_WIN/bin" "$runtime"; do
                    if [ -f "$dir/$dll" ]; then cp "$dir/$dll" "$STAGE/"; changed=1; break; fi
                done
            done
        done < <(find "$STAGE" -iname '*.exe' -print0 -o -iname '*.dll' -print0)
    done
    # anything still unresolved must be a part of Windows: Wine has its own
    # copy of each Windows DLL in its x86_64-windows folder
    local windlls; windlls=$(dirname "$(command -v wine)")/../lib/x86_64-linux-gnu/wine/x86_64-windows
    [ -d "$windlls" ] || windlls=$(ls -d /usr/lib/*/wine/x86_64-windows /usr/lib/wine/x86_64-windows 2>/dev/null | head -1)
    local missing=0 system=""
    while IFS= read -r -d '' pe; do
        for dll in $(pe_imports "$pe"); do
            [ -e "$STAGE/$dll" ] && continue
            local lc; lc=$(echo "$dll" | tr 'A-Z' 'a-z')
            case "$lc" in api-ms-win-*) continue ;; esac
            if [ -f "$windlls/$lc" ]; then system="$system $lc"; continue; fi
            echo "unresolved: $(basename "$pe") needs $dll"; missing=1
        done
    done < <(find "$STAGE" -iname '*.exe' -print0 -o -iname '*.dll' -print0)
    echo "from Windows itself:$(echo "$system" | tr ' ' '\n' | sort -u | tr '\n' ' ')"
    [ $missing -eq 0 ] || exit 1
    (cd "$STAGE" && find . -type f | sort | sed 's|^\./|  |')
    du -sh "$STAGE" | cut -f1 | sed 's/^/install folder: /'
}

# ---- 6. Wine and Inno Setup ---------------------------------------------------------
xstart() {
    Xvfb "$XDISPLAY" -screen 0 "${SCREEN}x24" >/dev/null 2>&1 & XVFB_PID=$!
    export DISPLAY="$XDISPLAY"
    sleep 1
    openbox --sm-disable >/dev/null 2>&1 & OPENBOX_PID=$!
    # Windows programs can't see Linux's window manager: this tells the
    # window-size test that one runs, so it allows for the frame openbox
    # draws (tests/tst_window_size.cpp, wineWindowManagerRuns()). A run
    # without a window manager leaves it unset, and the test wants windows
    # exactly where they were asked.
    export VP_WINE_WINDOW_MANAGER=openbox
    sleep 1
    tint2 >/dev/null 2>&1 & TINT2_PID=$!   # a taskbar, so the screen's free area is smaller than the screen
    sleep 2
}
xstop() {
    wineserver -k 2>/dev/null || true
    kill "${TINT2_PID:-}" "${OPENBOX_PID:-}" "${XVFB_PID:-}" 2>/dev/null || true
    unset VP_WINE_WINDOW_MANAGER
}
wine_prefix() {
    if [ ! -f "$WINEPREFIX/system.reg" ]; then wineboot -i >/dev/null 2>&1; wineserver -w; fi
    # Wine keeps the fonts it found in the registry, and a prefix that an
    # earlier run used without emoji_font's setup still lists Noto Color
    # Emoji there. Two program starts with this run's fonts, then the
    # registry must name none of the fonts emoji_font left out.
    local i f fonts
    for i in 1 2; do wine cmd /c exit >/dev/null 2>&1 || true; wineserver -w; done
    fonts=$(wine reg query 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\Fonts' 2>/dev/null; wine reg query 'HKCU\Software\Wine\Fonts\External Fonts' 2>/dev/null)
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        if grep -qiF "${f##*/}" <<< "$fonts"; then
            echo "Wine still lists ${f##*/}, which emoji_font left out (FONTCONFIG_FILE=${FONTCONFIG_FILE:-unset})" >&2; exit 1
        fi
    done < "$WORK/fontconfig/left-out.txt"
    local iscc="$WINEPREFIX/drive_c/InnoSetup/ISCC.exe"
    if [ ! -f "$iscc" ]; then
        wine "$DL/inno/innosetup-$INNO_VERSION.exe" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /ALLUSERS '/DIR=C:\InnoSetup'
        wineserver -w
    fi
    [ -f "$iscc" ] || { echo "Inno Setup did not install under Wine" >&2; exit 1; }
    wine "$iscc" /? 2>&1 | head -1 || true   # it exits 1 after printing its usage
    # The display scaling the app sees (--dpi): Wine reads it as a program
    # starts, once the Wine server has been restarted.
    wine reg add 'HKCU\Control Panel\Desktop' /v LogPixels /t REG_DWORD /d "$DPI" /f >/dev/null
    wineserver -k || true
    wineserver -w
    echo "display scaling: $DPI dpi ($((DPI * 100 / 96)) %)"
}
winpath() { echo "Z:$(realpath "$1" | sed 's|/|\\|g')"; }
installer() {
    rm -rf "$DIST"; mkdir -p "$DIST"
    # CMake wrote Linux paths (/home/...) into the script; under Wine the
    # Linux root is drive Z:.
    sed 's|^\(SetupIconFile=\)/|\1Z:/|' "$BUILD/packaging/VideoPlayer.iss" > "$BUILD/packaging/VideoPlayer-wine.iss"
    ( cd "$BUILD" && wine "$WINEPREFIX/drive_c/InnoSetup/ISCC.exe" /Q "/DStageDir=$(winpath "$STAGE")" \
          "/O$(winpath "$DIST")" "$(winpath "$BUILD/packaging/VideoPlayer-wine.iss")" )
    local made=("$DIST"/*-setup.exe)
    [ -f "${made[0]}" ] || { echo "Inno Setup made no installer in $DIST" >&2; exit 1; }
    SETUP="${made[0]}"
    ls -la "$SETUP"
    sha256sum "$SETUP"
}

# ---- 7. sample clips ------------------------------------------------------------------
# What the format clips are made from: the inputs the format check's clip
# cache is keyed on (.github/workflows/formats.yml), and FFmpeg's version.
clips_made_from() {
    cd "$REPO"
    {
        sha256sum tests/formats/generate_clips.py tests/formats/offered_clips.py src/playlist/MediaFiles.cpp
        find tests/formats/samples tests/data -type f -print0 | sort -z | xargs -0 sha256sum
        ffmpeg -version | sed -n 1p
    } | sha256sum | cut -c1-16
}

clips() {
    # The format test's clips and their manifest (tests/formats/generate_clips.py),
    # with the sample of every other offered type (--offered, as the Linux
    # format check makes them) unless --no-offered. Made anew when what
    # makes them changed (clips_made_from). A folder made with the offered
    # samples also serves --no-offered (check-wine.py leaves them out); one
    # made without them is made anew for a run with them.
    local gen="$REPO/tests/formats/generate_clips.py"
    local made_from have
    made_from="$(clips_made_from)"
    have="$(cat "$CLIPS/made-from" 2>/dev/null || true)"
    if [ ! -f "$CLIPS/manifest.json" ] || { [ "$have" != "$made_from offered=$OFFERED" ] && [ "$have" != "$made_from offered=1" ]; }; then
        rm -rf "$CLIPS"
        local more=()
        [ $OFFERED -eq 0 ] || more=(--offered)
        /usr/bin/python3 "$gen" "$CLIPS" "${more[@]}" --jobs "$JOBS" | tail -3
        echo "$made_from offered=$OFFERED" > "$CLIPS/made-from"
    else
        echo "clips: as made before from the same inputs ($have)"
    fi
    # Solid blue clips for the window-size checks (the same set as the Linux
    # window review): sizes from tiny to 4K, portrait, very wide, very tall,
    # rotated by metadata, non-square pixels.
    mkdir -p "$COLOR_CLIPS"
    local enc=(-c:v libx264 -preset ultrafast -pix_fmt yuv420p -an)
    mk() { [ -f "$COLOR_CLIPS/$1" ] || ffmpeg -v error -y -f lavfi -i "color=c=0x2f8fd8:s=$2:r=25:d=2" "${@:3}" "${enc[@]}" "$COLOR_CLIPS/$1"; }
    mk color_160x90.mp4 160x90
    mk color_3840x2160.mp4 3840x2160
    mk color_720x1280.mp4 720x1280
    mk color_1920x804.mp4 1920x804
    mk color_40x3200.mp4 40x3200
    mk color_720x480_tallpixels.mp4 720x480 -vf setsar=8/9
    if [ ! -f "$COLOR_CLIPS/color_160x90_rotated90.mp4" ]; then
        mk plain_160x90.mp4 160x90
        ffmpeg -v error -y -display_rotation 90 -i "$COLOR_CLIPS/plain_160x90.mp4" -c copy "$COLOR_CLIPS/color_160x90_rotated90.mp4"
        rm -f "$COLOR_CLIPS/plain_160x90.mp4"
    fi
    echo "$(python3 -c "import json,sys; m=json.load(open(sys.argv[1])); print(len(m['clips']), 'format clips,', len(m.get('controls', [])), 'controls')" "$CLIPS/manifest.json"); $(ls "$COLOR_CLIPS" | wc -l) window clips"
}

# ---- 8. the checks under Wine -----------------------------------------------------
checks() {
    rm -rf "$OUT"; mkdir -p "$OUT"
    set +e
    /usr/bin/python3 "$REPO/scripts/wine/check-wine.py" --setup "$SETUP" --build "$BUILD" --qt "$QT_WIN" \
        --runtime-bin "$LLVM_MINGW/x86_64-w64-mingw32/bin" --clips "$CLIPS" --color-clips "$COLOR_CLIPS" \
        --out "$OUT" "${CHECK_ARGS[@]}" 2>&1 | tee "$OUT/checks.log"
    CHECK_RC=${PIPESTATUS[0]}
    set -e
}

T_START=$SECONDS
step "Ubuntu packages (Wine, FFmpeg, Xvfb, host Qt tools)" packages
step "Downloads (llvm-mingw, libmpv, Inno Setup, emoji font; SHA-256)" downloads
step "Qt $QT_VERSION source (git tag, pinned commit)" qt_source
step "Qt $QT_VERSION for Linux, its tools (built once)" qt_for_linux
step "Qt $QT_VERSION for Windows (built once, then kept)" qt_for_windows
step "App and unit tests for Windows" app
step "Install folder (app, libmpv, Qt, C++ runtime)" stage
step "Sample clips" clips
trap xstop EXIT
xstart
step "Wine prefix and Inno Setup" wine_prefix
step "Installer (Inno Setup under Wine)" installer
CHECK_RC=1
step "Checks under Wine" checks
xstop; trap - EXIT
printf '%-52s %5d s\n' "Total" "$((SECONDS - T_START))" | tee -a "$TIMINGS"
echo
echo "Installer: $SETUP"
echo "Results:   $OUT (checks.log, checks.json, play/, window/)"
echo "Timings:"; cat "$TIMINGS"
if [ "$CHECK_RC" -eq 0 ]; then echo "PASS"; else echo "FAIL"; fi
exit "$CHECK_RC"
