#!/usr/bin/env bash
# Installs Ubuntu packages on a GitHub Linux runner as fast as it can, from
# the .deb files cached in ~/apt-cache (actions/cache keeps that folder
# between runs).
#
#   bash scripts/ci/apt-install.sh PACKAGE...
#
# 1. Try with the runner's own package lists and only the cached .deb files:
#    no `apt-get update` (15-20 s on GitHub) and no download.
# 2. If that can't be done (the cache lacks a version those lists ask for,
#    or the lists are missing), run `apt-get update` and install as usual,
#    downloading what is missing into the cache for the next run.
#
# Either way the same packages end up installed. dpkg skips fsync (the
# runner is thrown away after the job), and man-db's index rebuild is off;
# both only make unpacking faster.
set -euo pipefail

if [ "$#" -eq 0 ]; then
    echo "usage: $0 PACKAGE..." >&2
    exit 2
fi

cache="$HOME/apt-cache"
mkdir -p "$cache/partial"
sudo rm -f /var/lib/man-db/auto-update
echo force-unsafe-io | sudo tee /etc/dpkg/dpkg.cfg.d/90-ci-unsafe-io > /dev/null

install() {
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends \
        -o Dir::Cache::Archives="$cache" "$@"
}

start=$SECONDS
if install --no-download "$@"; then
    echo "apt-install: installed from the cache, no update ($((SECONDS - start)) s)"
else
    echo "apt-install: the cache did not cover it; updating the package lists"
    sudo apt-get update -q
    install "$@"
    echo "apt-install: installed after an update ($((SECONDS - start)) s)"
fi

sudo rm -rf "$cache/lock" "$cache/partial"
sudo chown -R "$(id -u):$(id -g)" "$cache"
