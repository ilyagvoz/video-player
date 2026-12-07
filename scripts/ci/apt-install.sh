#!/usr/bin/env bash
# Installs Ubuntu packages on a GitHub Linux runner as fast as it can, from
# the .deb files cached in ~/apt-cache (actions/cache keeps that folder
# between runs).
#
#   bash scripts/ci/apt-install.sh PACKAGE...
#
# The package lists that chose those .deb files are kept in the same folder
# (~/apt-cache/lists), so the two always match:
# 1. With cached lists, install from them and the cached .deb files alone:
#    no `apt-get update` (8-20 s on GitHub) and no download.
# 2. Without them, or if that can't be done (a package new to the list),
#    run `apt-get update` into ~/apt-cache/lists and install as usual,
#    downloading what is missing; the cache saved after the job has both.
#
# The runner's own lists can't be used for step 1: they are older than the
# cached .deb files, so apt asks for versions the cache doesn't hold.
# Either way the same packages end up installed. dpkg skips fsync (the
# runner is thrown away after the job), and man-db's index rebuild is off;
# both only make unpacking faster.
set -euo pipefail

if [ "$#" -eq 0 ]; then
    echo "usage: $0 PACKAGE..." >&2
    exit 2
fi

cache="$HOME/apt-cache"
lists="$cache/lists"
mkdir -p "$cache/partial" "$lists/partial"
sudo rm -f /var/lib/man-db/auto-update
echo force-unsafe-io | sudo tee /etc/dpkg/dpkg.cfg.d/90-ci-unsafe-io > /dev/null

apt_opts=(-o Dir::Cache::Archives="$cache" -o Dir::State::Lists="$lists")
install() {
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends \
        "${apt_opts[@]}" "$@"
}

start=$SECONDS
if compgen -G "$lists/*_Packages*" > /dev/null && install --no-download "$@"; then
    echo "apt-install: installed from the cached lists and packages ($((SECONDS - start)) s)"
else
    echo "apt-install: no usable cached lists; updating them"
    sudo apt-get update -q "${apt_opts[@]}"
    install "$@"
    echo "apt-install: installed after an update ($((SECONDS - start)) s)"
fi

sudo rm -rf "$cache/lock" "$cache/partial" "$lists/lock" "$lists/partial"
sudo chown -R "$(id -u):$(id -g)" "$cache"
