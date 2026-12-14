#!/usr/bin/env bash
# One command on a Linux machine (Ubuntu 24.04, x86-64): builds Video Player
# for 64-bit Windows, makes the Windows installer with Inno Setup under Wine,
# then, under Wine, installs it silently, runs the unit tests and the
# big-folder, odd-names and HDR colour window tests, plays the format test's
# sample clips with the installed app, checks the window-size and Fit rules, checks that the size
# comes back after a restart (with "Fit Every Video Automatically" off, as shipped, and turned on), and uninstalls. Prints PASS/FAIL per check and the time of every step.
#
#   scripts/wine/build-and-test.sh            # everything
#   scripts/wine/build-and-test.sh --no-apt   # don't install Ubuntu packages
#
# It changes the machine's package setup (use a throwaway machine or
# container, or --no-apt after installing its step 1 packages yourself): it adds
# the i386 architecture (Wine's 32-bit part, which Inno Setup needs), turns
# on Ubuntu's source lists (deb-src, for apt-get source), installs the
# packages, and creates /run/user/<uid> if it is missing.
#
# Work folder: build-wine/ in the checkout (VP_WINE_WORK changes it). Qt and
# the downloads are kept there, so a second run skips them.
#
# What it uses, all fetched by this script and checked against SHA-256 pins:
#   - llvm-mingw (clang, lld, libc++, Universal C runtime) from its own
#     GitHub releases (mstorsjo/llvm-mingw)
#   - libmpv: the same shinchiro package and pin as the Windows builds
#     (scripts/ci/get-libmpv-windows.ps1)
#   - Inno Setup from its own GitHub releases (jrsoftware/issrc)
#   - Qt 6.4.2 built here for Windows from Ubuntu's qt6-base source package
#     (apt-get source; Qt's download site, which aqtinstall uses, is not
#     reachable from every machine), with the fixes in scripts/wine/qt-patches. The owner's installers use Qt 6.10.1
#     for MSVC: this build proves the code, the packaging and the installer
#     script, not that exact binary.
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
CHECK_ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --no-apt) DO_APT=0 ;;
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
QT_SRC_VERSION=6.4.2+dfsg-21.1build5           # Ubuntu 24.04's qt6-base
QT_ORIG_SHA256=4f14b89a9463a540fd84a6718b8519a2297119b454ef547721015a9e9019ae9e
QT_DEBIAN_SHA256=80dcad2d79766b9dabe69b507f4622e7225be34d2c0ca6bdab77791f720f21fd
MPV_GETTER="$REPO/scripts/ci/get-libmpv-windows.ps1"
MPV_ASSET=$(sed -n "s/^\$PinnedAsset *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
MPV_SHA256=$(sed -n "s/^\$PinnedSha256 *= *'\(.*\)'.*/\1/p" "$MPV_GETTER")
MPV_TAG=$(echo "$MPV_ASSET" | sed -n 's/^mpv-dev-x86_64-\([0-9]\{8\}\)-git-.*/\1/p')
[ -n "$MPV_ASSET" ] && [ -n "$MPV_SHA256" ] && [ -n "$MPV_TAG" ] || { echo "can't read the libmpv pin from $MPV_GETTER" >&2; exit 1; }

DL="$WORK/downloads"
DEPS="$WORK/deps"
LLVM_MINGW="$DEPS/llvm-mingw-$LLVM_MINGW_TAG"
MPV_DIR="$DEPS/mpv-$MPV_TAG"
QT_WIN="$DEPS/qt-6.4.2-windows-llvm-mingw"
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
    # are only the loaders); xz-utils:
    # llvm-mingw's .tar.xz; fonts-noto-color-emoji: the colour emoji font
    # that the emoji-named starts of check-wine.py need (Wine offers the
    # machine's fonts through fontconfig, and only such a font makes Qt's
    # unpatched GDI font code crash, so without it that check proves nothing)
    local pkgs=(wine wine64 wine32:i386 xz-utils p7zip-full patch xvfb openbox tint2 wmctrl xdotool x11-utils imagemagick
                qt6-base-dev qt6-base-dev-tools libgl1-mesa-dri ffmpeg dpkg-dev cmake ninja-build
                python3 python3-pil curl ca-certificates fontconfig fonts-noto-color-emoji)
    if [ $DO_APT -eq 1 ]; then
        grep -qx i386 <<<"$(dpkg --print-foreign-architectures)" || $SUDO dpkg --add-architecture i386
        # apt-get source needs the deb-src lines
        if [ -f /etc/apt/sources.list.d/ubuntu.sources ] && ! grep -q '^Types:.*deb-src' /etc/apt/sources.list.d/ubuntu.sources; then
            $SUDO sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/ubuntu.sources
        fi
        $SUDO apt-get update -qq
        DEBIAN_FRONTEND=noninteractive $SUDO apt-get install -y -qq --no-install-recommends "${pkgs[@]}" >/dev/null
    fi
    for c in wine wineserver wineboot xz curl 7z patch Xvfb openbox tint2 wmctrl xdotool xwininfo xprop import ffmpeg cmake ninja dpkg-source fc-list; do
        command -v "$c" >/dev/null || { echo "missing: $c (run without --no-apt, or install it)"; exit 1; }
    done
    /usr/bin/python3 -c 'import PIL' || { echo "missing: python3-pil"; exit 1; }
    # The emoji-named starts (check-wine.py, open phase) must run for real:
    # stop here, before the long build, if no colour emoji font is visible.
    # sed reads the whole list: head would leave fc-list writing into a
    # closed pipe, and pipefail would end the run here.
    local colour; colour=$(fc-list :color=true family | sed -n 1p)
    [ -n "$colour" ] || { echo "missing: a colour emoji font (fonts-noto-color-emoji; run without --no-apt, or install it)"; exit 1; }
    echo "colour emoji font: $colour"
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
    fetch "https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/$MPV_TAG/$MPV_ASSET" \
          "$DL/mpv/$MPV_ASSET" "$MPV_SHA256"
    fetch "https://github.com/jrsoftware/issrc/releases/download/is-${INNO_VERSION//./_}/innosetup-$INNO_VERSION.exe" \
          "$DL/inno/innosetup-$INNO_VERSION.exe" "$INNO_SHA256"
    if [ ! -x "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++" ]; then
        rm -rf "$LLVM_MINGW" "$DEPS/x"; mkdir -p "$DEPS/x"
        tar -C "$DEPS/x" -xf "$DL/llvm-mingw/$LLVM_MINGW_ASSET"
        mv "$DEPS/x/${LLVM_MINGW_ASSET%.tar.xz}" "$LLVM_MINGW"; rmdir "$DEPS/x"
    fi
    if [ ! -f "$MPV_DIR/include/mpv/client.h" ]; then
        rm -rf "$MPV_DIR"; mkdir -p "$MPV_DIR"
        7z x -y "-o$MPV_DIR" "$DL/mpv/$MPV_ASSET" >/dev/null
    fi
    "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++" --version | head -1
    ls "$MPV_DIR"
}

# ---- 3. Qt for Windows, from Ubuntu's source package --------------------------
qt_for_windows() {
    # "-network": Qt Network is built too (the app's single-instance
    # hand-off); a Qt built here before it was needs building again.
    # The stamp also names the patches in scripts/wine/qt-patches (their
    # SHA-256), so a Qt built without one of them is built again.
    local patches="$REPO/scripts/wine/qt-patches"
    # no .patch file (or no folder) means no fixes: Ubuntu's Qt as it is
    local patch_files=() patch_id=none p
    for p in "$patches"/*.patch; do [ -f "$p" ] && patch_files+=("$p"); done
    if [ ${#patch_files[@]} -gt 0 ]; then
        patch_id=$(cat "${patch_files[@]}" | sha256sum | cut -c1-12)
    fi
    echo "Qt patches: ${#patch_files[@]} (stamp id $patch_id)"
    local stamp="$QT_WIN/.built-$QT_SRC_VERSION-network-patches-$patch_id"
    if [ -f "$stamp" ]; then echo "Qt for Windows already built: $QT_WIN"; return; fi
    local src="$WORK/qt-src"
    rm -rf "$src"; mkdir -p "$src"
    ( cd "$src" && apt-get source --download-only "qt6-base=$QT_SRC_VERSION" )
    local orig="$src/qt6-base_${QT_SRC_VERSION%%-*}.orig.tar.xz" deb="$src/qt6-base_${QT_SRC_VERSION}.debian.tar.xz"
    [ "$(sha256sum "$orig" | cut -d' ' -f1)" = "$QT_ORIG_SHA256" ] || { echo "Qt source checksum mismatch" >&2; exit 1; }
    [ "$(sha256sum "$deb" | cut -d' ' -f1)" = "$QT_DEBIAN_SHA256" ] || { echo "Qt patches checksum mismatch" >&2; exit 1; }
    # unpack with Ubuntu's patches (security fixes) applied
    ( cd "$src" && dpkg-source -x "qt6-base_${QT_SRC_VERSION}.dsc" qtbase >/dev/null )
    # and this project's own fixes to that Qt (each file says what and why)
    for p in ${patch_files[@]+"${patch_files[@]}"}; do
        patch -p1 --forward --batch -d "$src/qtbase" < "$p" >/dev/null || { echo "Qt patch failed: $p" >&2; exit 1; }
    done
    rm -rf "$QT_WIN"   # an older build's files, if any, don't stay beside the new ones
    # Ubuntu's host Qt (same 6.4.2) provides moc, rcc and uic.
    # Off: modules the app doesn't use (Qt Network stays on: the app's
    # single-instance hand-off uses its local sockets); tablet support (its header,
    # wintab.h, is not in Ubuntu's source); DirectWrite 3 (fails to link
    # with MinGW in 6.4.2).
    # --fresh: settings cached by an earlier, failed attempt don't count.
    cmake --fresh -G Ninja -S "$src/qtbase" -B "$WORK/qt-build" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/scripts/wine/llvm-mingw.cmake" -DLLVM_MINGW="$LLVM_MINGW" \
        -DQT_HOST_PATH=/usr -DQT_HOST_PATH_CMAKE_DIR=/usr/lib/x86_64-linux-gnu/cmake \
        -DCMAKE_INSTALL_PREFIX="$QT_WIN" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
        -DQT_BUILD_EXAMPLES=OFF -DQT_BUILD_TESTS=OFF \
        -DFEATURE_sql=OFF -DFEATURE_network=ON -DFEATURE_dbus=OFF -DFEATURE_printsupport=OFF \
        -DFEATURE_concurrent=OFF -DFEATURE_xml=OFF -DFEATURE_tabletevent=OFF \
        -DFEATURE_direct2d=OFF -DFEATURE_directwrite3=OFF -DFEATURE_vulkan=OFF \
        -DFEATURE_opengl_desktop=ON >"$WORK/qt-configure.log" 2>&1 \
        || { tail -40 "$WORK/qt-configure.log"; exit 1; }
    cmake --build "$WORK/qt-build" --parallel "$JOBS" >"$WORK/qt-build.log" 2>&1 \
        || { grep -B2 -A12 FAILED "$WORK/qt-build.log" | head -60; exit 1; }
    cmake --install "$WORK/qt-build" >/dev/null
    touch "$stamp"
    rm -rf "$src" "$WORK/qt-build"
    ls "$QT_WIN/bin"
}

# ---- 4. the app ------------------------------------------------------------------------
app() {
    # VP_QT_DEPLOY=OFF: there is no windeployqt here; stage() copies Qt.
    # --no-zstd: Ubuntu's rcc compresses with zstd, which this Qt can't read.
    # VP_UI_TESTS=ON: the window tests are built too (the owner's Windows
    # source build runs them), and check-wine.py runs the big-folder,
    # odd-names and HDR colour tests;
    # VP_TEST_DATA_DRIVE=Z: gives the tests their data path with Wine's drive
    # letter, as a real Windows path has one (tests/CMakeLists.txt).
    cmake -G Ninja -S "$REPO" -B "$BUILD" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/scripts/wine/llvm-mingw.cmake" -DLLVM_MINGW="$LLVM_MINGW" \
        "-DVP_FIND_ROOTS=$QT_WIN;$MPV_DIR" -DCMAKE_PREFIX_PATH="$QT_WIN" \
        -DQT_HOST_PATH=/usr -DQT_HOST_PATH_CMAKE_DIR=/usr/lib/x86_64-linux-gnu/cmake \
        -DMPV_DIR="$MPV_DIR" -DCMAKE_BUILD_TYPE=Release -DVP_QT_DEPLOY=OFF \
        -DVP_UI_TESTS=ON -DVP_TEST_DATA_DRIVE=Z: \
        -DCMAKE_AUTORCC_OPTIONS=--no-zstd >"$WORK/app-configure.log" 2>&1 \
        || { tail -30 "$WORK/app-configure.log"; exit 1; }
    cmake --build "$BUILD" --parallel "$JOBS" 2>&1 | tail -3
    ls "$BUILD/bin"
}

# ---- 5. install folder: the app, libmpv, Qt and the C++ runtime -----------------
pe_imports() { "$LLVM_MINGW/bin/llvm-readobj" --coff-imports "$1" | sed -n 's/^ *Name: *//p'; }
stage() {
    rm -rf "$STAGE"
    cmake --install "$BUILD" --prefix "$STAGE" >/dev/null
    # Qt plugins, as windeployqt picks them for a Widgets app
    mkdir -p "$STAGE/platforms" "$STAGE/styles" "$STAGE/imageformats"
    cp "$QT_WIN/plugins/platforms/qwindows.dll" "$STAGE/platforms/"
    cp "$QT_WIN/plugins/styles/qwindowsvistastyle.dll" "$STAGE/styles/"
    cp "$QT_WIN/plugins/imageformats/"{qico,qjpeg,qgif}.dll "$STAGE/imageformats/"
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
    local iscc="$WINEPREFIX/drive_c/InnoSetup/ISCC.exe"
    if [ ! -f "$iscc" ]; then
        wine "$DL/inno/innosetup-$INNO_VERSION.exe" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /ALLUSERS '/DIR=C:\InnoSetup'
        wineserver -w
    fi
    [ -f "$iscc" ] || { echo "Inno Setup did not install under Wine" >&2; exit 1; }
    wine "$iscc" /? 2>&1 | head -1 || true   # it exits 1 after printing its usage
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
clips() {
    # The format test's clips and their manifest (tests/formats/generate_clips.py).
    local gen="$REPO/tests/formats/generate_clips.py"
    if [ ! -f "$CLIPS/manifest.json" ]; then
        /usr/bin/python3 "$gen" "$CLIPS" | tail -3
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
step "Downloads (llvm-mingw, libmpv, Inno Setup; SHA-256)" downloads
step "Qt 6.4.2 for Windows (built once, then kept)" qt_for_windows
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
