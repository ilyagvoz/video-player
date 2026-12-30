#!/usr/bin/env bash
# One command that builds Video Player for Linux: one file, an AppImage, that
# runs on any distribution since spring 2022 (x86-64) with nothing installed.
#
#   packaging/linux/build-appimage.sh [--commit COMMIT] [--out DIR]
#   packaging/linux/build-appimage.sh --working-tree     # the code as it is in this folder
#
# Needs Docker, on Linux x86-64 (a cloud session has both; start dockerd
# there first), about 12 GB of disk and, the first time, an hour on 4
# cores: the build container's packages, Qt and the video engine. They stay in
# the Docker volume vp-linux-work, and later builds take 3 minutes until a
# version changes. Never in GitHub Actions (the owner's 5 minutes a run).
# On an Apple silicon Mac, Docker imitates x86-64: it works, but takes hours.
#
# --commit builds the app's code from that commit (a release's), with the
# packaging of this checkout; the default is HEAD.
#
# Then packaging/linux/smoke-test.sh runs the file on clean systems.
#
# Result, in DIR (default dist/): VideoPlayer-<version>-linux-x86_64.AppImage,
# its SHA-256 on the screen, and linux-bundle-report.txt (what is inside).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; REPO="$(cd "$HERE/../.." && pwd)"
COMMIT=HEAD; OUT="$REPO/dist"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --commit) COMMIT="$2"; shift 2 ;;
        --working-tree) COMMIT=""; shift ;;
        --out) OUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
docker info >/dev/null 2>&1 || { echo "error: Docker isn't running" >&2; exit 2; }
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT

# --- the build container -----------------------------------------------------------
UBUNTU=https://snapshot.ubuntu.com/ubuntu/20261215T000000Z/pool/main   # the Dockerfile's SNAPSHOT
deb() {  # deb <path> <name> <sha256>: what the image needs before it can reach that archive over HTTPS
    curl -fsSL --retry 4 -o "$TMP/image/$2" "$UBUNTU/$1"
    [[ "$(sha256sum "$TMP/image/$2" | cut -d' ' -f1)" == "$3" ]] || { echo "error: $1 isn't the pinned file" >&2; exit 1; }
}
image="vp-linux-build:$(sha256sum "$HERE/Dockerfile" | cut -c1-12)"
net=(--network host)
[[ -z ${HTTPS_PROXY:-} ]] || net+=(--build-arg "https_proxy=$HTTPS_PROXY")
if ! docker image inspect "$image" >/dev/null 2>&1; then
    echo "Making the build container $image (once, 5-10 minutes) ..."
    mkdir -p "$TMP/image/ca"; cp "$HERE/Dockerfile" "$TMP/image/"
    deb c/ca-certificates/ca-certificates_20261130ubuntu0.22.04.1_all.deb ca-certificates.deb \
        e394c2fd4b44c55271419e5ebdf7814682226840c7cce42693ba0051024b7a17
    deb o/openssl/openssl_3.0.2-0ubuntu1.31_amd64.deb openssl.deb \
        a833058740a12e395c710be0f04a208149829eebcff5505455001880701a4eac
    # A network whose proxy signs HTTPS itself (a cloud session's): name its
    # certificate in VP_PROXY_CA.
    [[ -z ${VP_PROXY_CA:-} ]] || cp "$VP_PROXY_CA" "$TMP/image/ca/proxy.crt"
    docker build --platform linux/amd64 "${net[@]}" -t "$image" "$TMP/image"
fi

# --- the app's code ------------------------------------------------------------------
if [[ -n $COMMIT ]]; then
    COMMIT="$(git -C "$REPO" rev-parse --verify "$COMMIT^{commit}")"
    mkdir "$TMP/source"; git -C "$REPO" archive "$COMMIT" | tar -x -C "$TMP/source"
    source="$TMP/source"
else
    source="$REPO"; COMMIT="$(git -C "$REPO" rev-parse HEAD), with changes"
fi
version="$(sed -n 's/^ *VERSION \([0-9.]*\)$/\1/p' "$source/CMakeLists.txt" | head -n1)"
[[ -n $version ]] || { echo "error: no version in $source/CMakeLists.txt" >&2; exit 1; }
echo "Video Player $version, commit $COMMIT"

# --- build ------------------------------------------------------------------------------
run() {
    docker run --rm --init --platform linux/amd64 --network host -e "https_proxy=${HTTPS_PROXY:-}" -e "VP_STEPS${VP_STEPS+=$VP_STEPS}" \
        -v "$REPO:/repo:ro" -v "$source:/source:ro" -v vp-linux-work:/work -v "$OUT:/out" "$image" "$@"
}
run bash /repo/packaging/linux/build-engine.sh
run bash /repo/packaging/linux/build-qt.sh
run bash /repo/packaging/linux/make-appimage.sh "$version" "$COMMIT"
