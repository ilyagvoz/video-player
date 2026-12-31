#!/usr/bin/env bash
# Builds Qt for the Linux AppImage from its own source: qtbase and qtsvg, at the
# version the Mac and Windows installers use. From source, because Qt's
# ready-made Linux build needs more libraries of the system, and so fails on
# some, and brings a 30 MB language library (ICU) that the app doesn't use.
#
# Runs in the build container: use packaging/linux/build-appimage.sh.
# Result: /work/qt.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"

# shellcheck disable=SC2034  # make-notices.py reads it
QT_VERSION=6.10.1   # as in scripts/local/build-macos.sh and packaging/third-party/make-notices.py
QTBASE_COMMIT=90b845d15ffb97693dba527385db83510ebd121a   # qt/qtbase v6.10.1
QTSVG_COMMIT=4b1a183d3592f497bc3fd3a2c7130f228175b899    # qt/qtsvg v6.10.1

OUT="$WORK/qt"; BUILD="$WORK/build-qt"
id="$(cat "${BASH_SOURCE[0]}" "$(dirname "${BASH_SOURCE[0]}")/common.sh" "$REPO/packaging/linux/Dockerfile" | sha256sum | cut -c1-16)"
if [[ -f $OUT/.id && "$(cat "$OUT/.id")" == "$id" ]]; then echo "Qt: up to date ($id)"; exit 0; fi

sources() {
    git_at qtbase https://github.com/qt/qtbase "$QTBASE_COMMIT"
    git_at qtsvg https://github.com/qt/qtsvg "$QTSVG_COMMIT"
}
build_qtbase() {
    fresh_dir "$OUT"; fresh_dir "$BUILD/qtbase"
    # Qt's own copies of the picture, text and compression libraries, as in
    # its official builds, but the system's FreeType, which fontconfig goes
    # with; screen readers (AT-SPI); X11 and Wayland both; no encryption, databases,
    # printing or GTK, which the app doesn't use.
    (cd "$BUILD/qtbase" && quiet "$BUILD/qtbase.configure.log" "$SRC/qtbase/configure" \
        -prefix "$OUT" -release -shared -opensource -confirm-license -no-pch \
        -nomake examples -nomake tests -nomake benchmarks -nomake manual-tests \
        -qt-zlib -qt-libpng -qt-libjpeg -qt-harfbuzz -qt-pcre -qt-doubleconversion -system-freetype -fontconfig \
        -no-icu -no-glib -no-openssl -no-gtk -no-cups -no-libproxy -no-zstd -no-sql-sqlite -no-sql-odbc -no-sql-psql -no-sql-mysql \
        -no-mtdev -no-libinput -no-tslib -no-evdev -no-kms -no-gbm -no-linuxfb -no-directfb -no-eglfs \
        -no-feature-vulkan -no-feature-printsupport -no-feature-sql -no-feature-testlib -no-feature-androiddeployqt \
        -no-feature-gssapi -no-feature-journald -no-feature-syslog -no-feature-brotli -no-feature-libudev \
        -opengl desktop -egl -xcb -xcb-xlib -bundled-xcb-xinput -xkbcommon -feature-wayland -dbus-linked -feature-accessibility-atspi-bridge \
        -- -DCMAKE_C_FLAGS="-ffile-prefix-map=$WORK=/build" -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$WORK=/build")
    quiet "$BUILD/qtbase.build.log" cmake --build "$BUILD/qtbase" --parallel "$JOBS"
    quiet "$BUILD/qtbase.install.log" cmake --install "$BUILD/qtbase"
}
build_qtsvg() {   # the app's icons are SVG
    fresh_dir "$BUILD/qtsvg"
    (cd "$BUILD/qtsvg" && quiet "$BUILD/qtsvg.configure.log" "$OUT/bin/qt-configure-module" "$SRC/qtsvg")
    quiet "$BUILD/qtsvg.build.log" cmake --build "$BUILD/qtsvg" --parallel "$JOBS"
    quiet "$BUILD/qtsvg.install.log" cmake --install "$BUILD/qtsvg"
}
check() {   # what the app can't do without
    local f
    for f in lib/libQt6{Core,Gui,Widgets,OpenGL,OpenGLWidgets,Network,DBus,Svg,XcbQpa,WaylandClient}.so.6 \
             plugins/platforms/lib{qxcb,qwayland}.so plugins/xcbglintegrations/libqxcb-{glx,egl}-integration.so \
             plugins/iconengines/libqsvgicon.so plugins/imageformats/libqsvg.so; do
        [[ -e $OUT/$f ]] || die "Qt was built without $f: see $BUILD/qtbase.configure.log"
    done
    ls "$OUT/plugins"/*
    printf '%s' "$id" > "$OUT/.id"
}
step sources sources
step qtbase build_qtbase
step qtsvg build_qtsvg
step check check
