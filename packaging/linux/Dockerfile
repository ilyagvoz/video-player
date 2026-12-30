# The computer that the Linux AppImage is built on (packaging/linux/build-appimage.sh):
# Ubuntu 22.04, whose C library (glibc 2.35) every distribution since spring
# 2022 can run programs of. Pinned: the image by its digest, and every package
# to what Ubuntu's archive held at SNAPSHOT, so a later build gets the same.
FROM ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f

ARG SNAPSHOT=20261215T000000Z
ENV DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8

# ca-certificates first, from the plain archive over HTTP (apt checks its
# signatures): the snapshot service speaks HTTPS alone. ca/ holds a proxy's
# certificate where the network needs one, and is empty elsewhere.
COPY ca/ /usr/local/share/ca-certificates/
COPY ca-certificates.deb openssl.deb /tmp/
RUN dpkg -i /tmp/openssl.deb /tmp/ca-certificates.deb && update-ca-certificates && rm /tmp/*.deb \
 && printf 'deb https://snapshot.ubuntu.com/ubuntu/%s jammy main universe\n\
deb https://snapshot.ubuntu.com/ubuntu/%s jammy-updates main universe\n\
deb https://snapshot.ubuntu.com/ubuntu/%s jammy-security main universe\n' \
    "$SNAPSHOT" "$SNAPSHOT" "$SNAPSHOT" > /etc/apt/sources.list

# apt-snapshot PACKAGE...: apt-get install from the snapshot, which is slow and
# turns away a build that asks it for 250 files. Most are still in Ubuntu's
# ordinary archive too, under the same path: those are taken from there first,
# and apt, which knows each file's SHA-256 from the snapshot's signed lists,
# uses them only if they are the same, and fetches the rest itself.
COPY <<'SH' /usr/local/bin/apt-snapshot
#!/bin/sh
set -eu
cd /var/cache/apt/archives
apt-get install --print-uris -qq -y --no-install-recommends "$@" | sed -n "s/^'\\([^']*\\)' \\([^ ]*\\) .*/\\1 \\2/p" \
    | sed 's#^https://snapshot.ubuntu.com/ubuntu/[^/]*/#https://archive.ubuntu.com/ubuntu/#' \
    | xargs -P 8 -n 2 sh -c '/usr/lib/apt/apt-helper download-file "$0" "$1" >/dev/null 2>&1 || rm -f "$1"'
for try in 1 2 3 4 5; do
    if apt-get install -y --no-install-recommends -o Acquire::Retries=5 "$@"; then exit 0; fi
    sleep 20
done
exit 1
SH

# Without libopengl-dev: Qt would then need libOpenGL.so.0, which many desktops
# lack, in place of libGL.so.1, which every one with a graphics driver has.
RUN chmod 755 /usr/local/bin/apt-snapshot && apt-get update && apt-snapshot \
        gcc-12 g++-12 cmake ninja-build nasm make patch perl python3 python3-pip python3-jinja2 \
        pkg-config git curl xz-utils file binutils patchelf squashfs-tools zstd hwdata \
        autoconf automake libtool \
        libgl-dev libegl-dev libglx-dev mesa-common-dev libvulkan-dev \
        libx11-dev libx11-xcb-dev libxext-dev libxi-dev libxrender-dev libsm-dev libice-dev \
        libxcb1-dev libxcb-cursor-dev libxcb-glx0-dev libxcb-icccm4-dev libxcb-image0-dev \
        libxcb-keysyms1-dev libxcb-randr0-dev libxcb-render0-dev libxcb-render-util0-dev \
        libxcb-shape0-dev libxcb-shm0-dev libxcb-sync-dev libxcb-util-dev libxcb-xfixes0-dev \
        libxcb-xinput-dev libxcb-xkb-dev libxkbcommon-dev libxkbcommon-x11-dev \
        libwayland-dev libwayland-bin wayland-protocols \
        libfontconfig-dev libfreetype-dev libdbus-1-dev libatspi2.0-dev libasound2-dev libpulse-dev libva-dev \
 && apt-get clean && rm -rf /var/lib/apt/lists/* \
 && update-alternatives --install /usr/bin/cc cc /usr/bin/gcc-12 90 \
 && update-alternatives --install /usr/bin/c++ c++ /usr/bin/g++-12 90 \
 && ln -sf gcc-12 /usr/bin/gcc && ln -sf g++-12 /usr/bin/g++ \
 && git config --system --add safe.directory '*'

# meson: libplacebo and mpv need a newer one than Ubuntu 22.04's.
RUN SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt PIP_CERT=/etc/ssl/certs/ca-certificates.crt \
    pip3 install --no-cache-dir --no-deps --require-hashes -r /dev/stdin <<'PIP'
meson==1.9.1 --hash=sha256:f824ab770c041a202f532f69e114c971918ed2daff7ea56583d80642564598d0
PIP
