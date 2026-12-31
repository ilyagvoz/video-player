#!/usr/bin/env bash
# Builds the app against /work/engine and /work/qt, puts everything it needs
# in an AppDir and makes the AppImage from that.
#
# Runs in the build container: use packaging/linux/build-appimage.sh.
#   make-appimage.sh <version> <commit>     the app's code is in /source
# Result: /out/VideoPlayer-<version>-linux-x86_64.AppImage, and
# /out/linux-bundle-report.txt (what is in it, and what it needs of a system).
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
VERSION="$1"; COMMIT="$2"

# The program at the AppImage's start, which mounts the rest of the file and
# starts it. Its own release, pinned; it needs no libfuse on the computer.
RUNTIME_VER=20251108
RUNTIME_SHA256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

BUILD="$WORK/build-app"; APP="$WORK/AppDir"; HERE="$REPO/packaging/linux"
OUT="/out/VideoPlayer-$VERSION-linux-x86_64.AppImage"

build_app() {
    fresh_dir "$BUILD"
    quiet "$WORK/app.configure.log" cmake -S /source -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="$WORK/qt" -DMPV_DIR="$WORK/engine" -DVP_BUILD_TESTS=OFF \
        -DCMAKE_CXX_FLAGS="-ffile-prefix-map=/source=/build -ffile-prefix-map=$WORK=/build"
    grep -E 'libmpv:' "$WORK/app.configure.log"
    grep -q "$WORK/engine/lib" "$WORK/app.configure.log" || die "the app was set up with another libmpv: see $WORK/app.configure.log"
    grep -q 'VP_HAVE_QTDBUS' "$BUILD/build.ninja" || die "the app was set up without Qt's D-Bus module (screen saver, media keys)"
    quiet "$WORK/app.build.log" cmake --build "$BUILD" --target VideoPlayer
}
assemble() {
    fresh_dir "$APP"; mkdir -p "$APP"/usr/{bin,lib,plugins}
    install -m 755 "$BUILD/bin/VideoPlayer" "$APP/usr/bin/"
    install -m 644 /source/resources/soundfonts/TimGM6mb.sf2 "$APP/usr/bin/"   # beside the program: MidiStream.cpp
    install -m 644 "$REPO/packaging/third-party/THIRD-PARTY-NOTICES-linux.txt" "$APP/usr/bin/THIRD-PARTY-NOTICES.txt"
    ln -s usr/bin/THIRD-PARTY-NOTICES.txt "$APP/THIRD-PARTY-NOTICES.txt"
    printf '[Paths]\nPrefix = ..\nPlugins = plugins\n' > "$APP/usr/bin/qt.conf"
    cp -L "$WORK/engine/lib/libmpv.so.2" "$APP/usr/lib/"
    # Qt's plug-ins: windows (X11, Wayland), OpenGL, picture formats, input
    # methods, the desktop's look and file dialog.
    local d
    for d in platforms xcbglintegrations iconengines imageformats platforminputcontexts platformthemes networkinformation tls \
             wayland-decoration-client wayland-graphics-integration-client wayland-shell-integration; do
        [[ ! -d $WORK/qt/plugins/$d ]] || cp -r "$WORK/qt/plugins/$d" "$APP/usr/plugins/"
    done
    rm -f "$APP"/usr/plugins/platforms/libq{minimal,minimalegl,vnc,offscreen}.so
    install -m 644 "$HERE/video-player.desktop" "$APP/"
    install -m 644 /source/resources/icons/app/icon-256.png "$APP/video-player.png"
    ln -s video-player.png "$APP/.DirIcon"
    mkdir -p "$APP"/usr/share/{applications,icons/hicolor/256x256/apps,icons/hicolor/scalable/apps}
    cp "$APP/video-player.desktop" "$APP/usr/share/applications/"
    cp "$APP/video-player.png" "$APP/usr/share/icons/hicolor/256x256/apps/"
    install -m 644 /source/resources/icons/app/icon.svg "$APP/usr/share/icons/hicolor/scalable/apps/video-player.svg"
    quiet "$WORK/launcher.log" cc -O2 -Wall -Wextra -Werror -o "$APP/AppRun" "$HERE/launcher.c" -ldl
    strip "$APP/AppRun" "$APP/usr/bin/VideoPlayer"
    printf 'Video Player %s for Linux, built from commit %s\n' "$VERSION" "$COMMIT" > "$APP/usr/bin/BUILD.txt"
    python3 -I "$HERE/collect-libs.py" "$APP" --qt "$WORK/qt/lib" --report /out/linux-bundle-report.txt \
        --notices "$APP/usr/bin/THIRD-PARTY-NOTICES.txt"
    find "$APP/usr/lib" "$APP/usr/plugins" -name '*.so*' -type f -exec strip --strip-unneeded {} +
}
pack() {
    fetch "https://github.com/AppImage/type2-runtime/releases/download/$RUNTIME_VER/runtime-x86_64" \
        "appimage-runtime-$RUNTIME_VER" "$RUNTIME_SHA256"
    # SOURCE_DATE_EPOCH (common.sh) is mksquashfs's clock too: the same files
    # give the same AppImage. zstd, which starts faster than xz.
    rm -f "$WORK/app.squashfs" "$OUT"
    quiet "$WORK/squashfs.log" mksquashfs "$APP" "$WORK/app.squashfs" -root-owned -noappend -comp zstd -Xcompression-level 19 \
        -b 256K -no-xattrs
    cat "$DL/appimage-runtime-$RUNTIME_VER" "$WORK/app.squashfs" > "$OUT"
    chmod 755 "$OUT"
    ls -l "$OUT"
    (cd /out && sha256sum "$(basename "$OUT")")
}
if [[ ${VP_STEPS-all} == all ]]; then step app build_app; fi   # VP_STEPS= keeps the app as last built
step assemble assemble
step pack pack
