#!/usr/bin/env bash
# Runs scripts/local/test.sh on Linux as CI does (Ubuntu 24.04, Qt 6.4, the
# packages of .github/workflows/ci.yml), in a Docker container, from a Mac or
# any computer with Docker (on a Mac: OrbStack or Docker Desktop, running).
# Use it to see a Linux failure in a minute or two, instead of pushing and
# waiting for GitHub's CI to show it.
#
#   scripts/local/linux.sh                      lite
#   scripts/local/linux.sh tst_window:seekBar   lite, and these (side by side)
#   scripts/local/linux.sh --full               every test, as CI runs them
#   scripts/local/linux.sh --shell              a shell in the container
#
# The first run makes the image (a few minutes: the packages); later runs
# reuse it, and the build, kept in the Docker volume vp-linux-build, so only
# what changed is built again. The image is made anew when the package list
# or the image's recipe below changes (bump recipe= with it). Window tests run on virtual displays inside the
# container: nothing shows on this computer's screen, and the mouse and
# keyboard are free meanwhile.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

command -v docker >/dev/null || { echo "No docker here: install OrbStack or Docker Desktop" >&2; exit 2; }
docker info >/dev/null 2>&1 || { echo "Docker isn't running (on a Mac: orb start, or open Docker Desktop)" >&2; exit 2; }

# APT_PACKAGES from ci.yml: the folded lines under it, up to the next key.
packages=$(awk '/APT_PACKAGES: >-/ {on=1; next} on && /^ *[A-Z_]+:/ {exit} on {printf "%s ", $0}' \
           .github/workflows/ci.yml | tr -s ' ')
[[ -n ${packages// } ]] || { echo "No APT_PACKAGES found in .github/workflows/ci.yml" >&2; exit 2; }
recipe=1
tag=$(echo "$packages $recipe" | shasum -a 256 | cut -c1-12)
image=vp-linux-ci:$tag

if ! docker image inspect "$image" >/dev/null 2>&1; then
    echo "Making the Linux image $image (once per package list) ..."
    docker build -t "$image" - <<EOF
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \\
 && apt-get install -y --no-install-recommends $packages \\
        cmake g++ python3 python3-pil git ca-certificates file \\
 && rm -rf /var/lib/apt/lists/* \\
 && git config --system --add safe.directory '*'
EOF
fi

tty=()
[[ -t 0 && -t 1 ]] && tty=(-it)
if [[ ${1:-} == --shell ]]; then
    exec docker run --rm ${tty[@]+"${tty[@]}"} -v "$PWD":/src -v vp-linux-build:/build -e BUILD=/build -w /src \
        "$image" bash
fi
# The build lives in the volume, not in the checkout's build folder (the
# Mac's). ccache would add little: the volume keeps the build between runs.
exec docker run --rm ${tty[@]+"${tty[@]}"} --init -v "$PWD":/src -v vp-linux-build:/build -e BUILD=/build -w /src \
    -e VP_REQUIRE_PIXELS=1 "$image" scripts/local/test.sh "$@"
