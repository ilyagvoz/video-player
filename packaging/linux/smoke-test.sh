#!/usr/bin/env bash
# Runs the Linux AppImage on clean systems, each in a Docker container of its
# own, and plays media files with it, to prove that the one file is complete:
# Qt, libmpv and the codecs all load, decode and draw there.
#
#   packaging/linux/smoke-test.sh <AppImage> [SYSTEM...]
#
# SYSTEM is a row of `systems` below; the default is all of them, side by
# side. Three kinds:
#   bare      Ubuntu with Mesa's OpenGL and a font and nothing else: the
#             AppImage must lend it everything a desktop would have;
#   half      Ubuntu 26.04 with FFmpeg's own libraries, which bring some of what
#             a desktop has and not the rest: lent libraries and the
#             system's newer ones must work side by side;
#   desktops  Fedora, Arch and Debian with a whole desktop installed: the
#             AppImage must get on with their own, newer libraries.
#
# On each one:
#   - every media file below plays to its end and the app exits 0
#     (--exit-on-end), with the video drawn through OpenGL;
#   - no library comes from anywhere but the AppImage and the system, and Qt
#     and libmpv come from the AppImage;
#   - the app finds its licence notices (the ones of this checkout, with the
#     AppImage's own part 4 after them) where its Help menu looks;
#   - it plays on X11, and on Wayland alone; the display is a virtual one
#     (Xvfb, weston) in a container beside it;
#   - its window has the class that video-player.desktop names, so docks show
#     its icon.
# VP_OLD_NOTICES=1: for an AppImage of 0.9.0, whose code doesn't look for the
# notices on Linux yet; the file is then looked for where it is.
# The file is run by --appimage-extract-and-run: a container has no FUSE.
#
# Not covered: hardware decoding (VA-API, NVDEC), sound on a real output, and
# mounting by FUSE, none of which a container has.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; REPO="$(cd "$HERE/../.." && pwd)"

# name | image | packages to add (Ubuntu's; the desktops have what it takes)
systems() {
    local x="libgl1 libegl1 libgl1-mesa-dri fonts-dejavu-core"
    echo "ubuntu-22.04|ubuntu:22.04|$x"
    echo "ubuntu-24.04|ubuntu:24.04|$x"
    echo "ubuntu-26.04|ubuntu:26.04|$x"
    echo "half|ubuntu:26.04|$x ffmpeg"
    echo "fedora|linuxserver/webtop:fedora-xfce|"
    echo "arch|linuxserver/webtop:arch-xfce|"
    echo "debian|linuxserver/webtop:debian-xfce|"
}
MEDIA=(clip_160x90.mp4 tone.opus rotated_90.mp4 tune.mid tune.mod)

# ---------------------------------------------------------------- in the container
inside() {
    local app=/tmp/app/AppRun failed=0
    export HOME=/tmp/home XDG_RUNTIME_DIR=/tmp/run VP_SETTINGS_DIR=/tmp/settings VP_NO_SYSTEM_MEDIA_KEYS=1 LIBGL_ALWAYS_SOFTWARE=1
    unset WAYLAND_DISPLAY DISPLAY LD_LIBRARY_PATH QT_QPA_PLATFORM QT_PLUGIN_PATH DBUS_SESSION_BUS_ADDRESS
    mkdir -p "$HOME" "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"
    bad() { echo "FAILED: $*"; failed=1; }
    . /etc/os-release; echo "== $PRETTY_NAME, $(ldd --version 2>&1 | head -n1)"

    export DISPLAY=:77
    # The file itself, once, as a person without FUSE runs it.
    (cd /tmp && /app.AppImage --appimage-extract >/dev/null && mv squashfs-root app)
    local version; version="$(/app.AppImage --appimage-extract-and-run --version 2>&1 | tail -n1)" || bad "--version"
    echo "version: $version"

    local notices; notices="$("$app" --notices-path 2>/dev/null)" || true
    if [[ ${VP_OLD_NOTICES:-} == 1 ]]; then notices=/tmp/app/usr/bin/THIRD-PARTY-NOTICES.txt; fi
    if [[ ! -f $notices ]]; then bad "the app doesn't find its notices (got: $notices)"
    elif [[ "$(head -c "$(wc -c < /notices.txt)" "$notices" | sha256sum)" != "$(sha256sum < /notices.txt)" ]]; then bad "other notices than this checkout's"
    elif ! grep -q '^PART 4\.' "$notices"; then bad "the notices have no part 4"; else echo "ok: notices"; fi

    play() {   # play <label> <media...>: to the end, exit 0, drawn through OpenGL
        local label="$1" log="/tmp/play-$1.log" code=0; shift
        LD_DEBUG=libs LD_DEBUG_OUTPUT=/tmp/ld-$label VP_LAUNCHER_LOG=1 VP_MPV_LOG=v \
            timeout -k 5 100 "$app" --exit-on-end --mpv-option ao=null "$@" > "$log" 2>&1 || code=$?
        if [[ $code != 0 ]]; then tail -n 40 "$log"; bad "$label: exit code $code"; return; fi
        grep -qE 'GL_VERSION|GL_RENDERER' "$log" || { tail -n 40 "$log"; bad "$label: no sign of OpenGL in mpv's log"; }
        # What the program itself loaded (its process is the one that starts VideoPlayer).
        local libs; libs="$(cat /tmp/ld-"$label".* | sed -n 's/.*calling init: \(.*\)/\1/p' | sort -u)"
        local own; own="$(grep -c '^/tmp/app/' <<< "$libs" || true)"
        local n; for n in libmpv.so.2 libQt6Core.so.6 libQt6Widgets.so.6; do
            grep -q "^/tmp/app/usr/.*/$n\$" <<< "$libs" || bad "$label: $n didn't come from the AppImage"
        done
        local lent; lent="$(sed -n 's/.*has no \(.*\): using.*/\1/p' "$log" | sort | tr '\n' ' ')"
        echo "ok: $label: $# files played; $own libraries from the AppImage; lent by the AppImage: ${lent:-none}"
    }

    play x11 "${MEDIA[@]/#//media/}"
    grep -q 'libqxcb' /tmp/ld-x11.* || bad "x11: Qt didn't use its X11 plug-in"
    # A window left open, whose class the display's side reads.
    "$app" >/tmp/window.log 2>&1 & local p=$! i
    for i in $(seq 150); do [[ ! -s /display/class ]] || break; sleep 0.1; done
    local class; class="$(cat /display/class 2>/dev/null || true)"
    kill "$p" 2>/dev/null || true; wait "$p" 2>/dev/null || true
    local want; want="$(sed -n 's/^StartupWMClass=//p' /tmp/app/video-player.desktop)"
    if [[ $class == *"\"$want\""* ]]; then echo "ok: the window's class: $class"; else bad "the window's class is '$class', not $want"; fi
    unset DISPLAY

    export WAYLAND_DISPLAY=/display/wayland-vp
    play wayland /media/clip_160x90.mp4 /media/tone.opus
    grep -q 'libqwayland' /tmp/ld-wayland.* || bad "wayland: Qt didn't use its Wayland plug-in"
    if [[ $failed == 0 ]]; then echo "PASSED"; else exit 1; fi
}
if [[ ${1:-} == --inside ]]; then inside; exit; fi

# --------------------------------------------------- in the container with the display
display() {   # an X server, a Wayland compositor, and the class of the first window left open
    set +e   # looks again and again, mostly for nothing
    export XDG_RUNTIME_DIR=/display HOME=/tmp
    # No shared memory: the two containers have none in common.
    Xvfb :77 -screen 0 1280x800x24 +extension GLX -extension MIT-SHM -ac &
    weston --backend=headless-backend.so --socket=wayland-vp --idle-time=0 &
    export DISPLAY=:77
    while sleep 0.3; do   # its line in the tree: "title": ("name" "class") size
        xwininfo -root -tree 2>/dev/null | sed -n 's/^ *0x[0-9a-f]* "Video Player": \(("[^)]*)\).*/\1/p' > /display/class.new
        [[ -s /display/class || ! -s /display/class.new ]] || mv /display/class.new /display/class
    done
}
if [[ ${1:-} == --display ]]; then display; exit; fi

# ---------------------------------------------------------------------- on the host
APPIMAGE="$(realpath "${1:?usage: smoke-test.sh <AppImage> [system...]}")"; shift
[[ -x $APPIMAGE ]] || { echo "error: $APPIMAGE isn't an executable file" >&2; exit 2; }
LOGS="$(mktemp -d)"; echo "logs: $LOGS"
trap 'docker rm -f $(docker ps -q --filter "label=vp-smoke=$$") >/dev/null 2>&1 || true' EXIT
image_with() {   # image_with <tag> <base> <Ubuntu packages>: made once
    docker image inspect "vp-linux-smoke:$1" >/dev/null 2>&1 || docker build -q --network host -t "vp-linux-smoke:$1" - >/dev/null <<EOF
FROM $2
RUN apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends $3
EOF
}
one() {   # one <name> <image> <packages>
    local image="$2" shared="$LOGS/$1.display" i
    if [[ -n $3 ]]; then image_with "$1" "$2" "$3"; image="vp-linux-smoke:$1"; fi
    mkdir -m 777 "$shared" "$shared.x11"; chmod 1777 "$shared.x11"
    local run=(docker run --rm --init --network none --user 1000:1000 --entrypoint bash --label "vp-smoke=$$"
        -v "$HERE/smoke-test.sh:/smoke-test.sh:ro" -v "$shared:/display" -v "$shared.x11:/tmp/.X11-unix")
    "${run[@]}" --name "vp-smoke-$$-$1" -d vp-linux-smoke:display /smoke-test.sh --display >/dev/null
    for i in $(seq 100); do [[ -S $shared/wayland-vp && -S $shared.x11/X77 ]] && break; sleep 0.1; done
    [[ -S $shared/wayland-vp && -S $shared.x11/X77 ]] || { docker logs "vp-smoke-$$-$1" | tail -n 20; echo "no display"; return 1; }
    "${run[@]}" -e "VP_OLD_NOTICES=${VP_OLD_NOTICES:-}" -v "$APPIMAGE:/app.AppImage:ro" -v "$REPO/tests/data:/media:ro" \
        -v "$REPO/packaging/third-party/THIRD-PARTY-NOTICES-linux.txt:/notices.txt:ro" "$image" /smoke-test.sh --inside
}
image_with display ubuntu:24.04 "xvfb weston x11-utils libgl1-mesa-dri"
names=(); pids=()
while IFS='|' read -r name image packages; do
    [[ $# == 0 || " $* " == *" $name "* ]] || continue
    one "$name" "$image" "$packages" > "$LOGS/$name.log" 2>&1 < /dev/null & pids+=($!); names+=("$name")
done < <(systems)
[[ ${#names[@]} -gt 0 ]] || { echo "error: no such system: $*" >&2; exit 2; }
failed=0
for i in "${!names[@]}"; do
    if wait "${pids[$i]}"; then echo "--- ${names[$i]}"; else echo "--- ${names[$i]}: FAILED"; failed=1; fi
    sed 's/^/    /' "$LOGS/${names[$i]}.log" | tail -n 60
done
exit "$failed"
