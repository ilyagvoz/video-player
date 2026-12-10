#!/usr/bin/env bash
# Installs Ubuntu packages on a GitHub Linux runner as fast as it can.
#
#   bash scripts/ci/apt-install.sh PACKAGE...
#
# Fastest: unpack a snapshot of what an earlier run installed. When the
# environment sets APT_SNAPSHOT=1 and ~/apt-snapshot holds a snapshot made
# for the same packages, the same runner image (ImageOS, ImageVersion) and
# this same script, the files that installing changed (under /usr, /etc,
# /var/lib and /var/cache: the programs and libraries, dpkg's own records,
# the users and caches that the packages' scripts made) are unpacked over
# the runner as they were: a few seconds, instead of 30-55 s of apt and dpkg.
# The runner image is the same one, so the result is the same as installing.
# Without a matching snapshot, it installs as below and then makes one
# (actions/cache keeps ~/apt-snapshot between runs; the workflow keys it on
# the runner image and the package list).
#
# Otherwise from the .deb files cached in ~/apt-cache (actions/cache keeps
# that folder between runs too). The package lists that chose those .deb
# files are kept in the same folder (~/apt-cache/lists), so the two always
# match:
# 1. With cached lists, install from them and the cached .deb files alone:
#    no `apt-get update` (8-20 s on GitHub) and no download.
# 2. Without them, or if that can't be done (a package new to the list),
#    run `apt-get update` into ~/apt-cache/lists and install as usual,
#    downloading what is missing; the cache saved after the job has both.
#
# The runner's own lists can't be used for step 1: they are older than the
# cached .deb files, so apt asks for versions the cache doesn't hold.
# Either way the same packages end up installed. dpkg skips fsync (the
# runner is thrown away after the job), and man-db's index rebuild and
# needrestart's service restarts are off; these only make installing faster.
set -euo pipefail

if [ "$#" -eq 0 ]; then
    echo "usage: $0 PACKAGE..." >&2
    exit 2
fi

start=$SECONDS

# --- The snapshot of an earlier install -----------------------------------
snap="$HOME/apt-snapshot"
snap_file="$snap/installed.tar.zst"
snap_key=""
if [ "${APT_SNAPSHOT:-0}" = 1 ]; then
    if ! command -v zstd > /dev/null; then
        echo "apt-install: no zstd: no snapshot"
    elif [ -n "${ImageOS:-}" ] && [ -n "${ImageVersion:-}" ]; then
        # The packages (sorted), the runner image and this script.
        snap_key="$( { printf '%s\n' "$@" | sort -u; echo "$ImageOS $ImageVersion";
                       cat "$0"; } | sha256sum | cut -d' ' -f1)"
    else
        echo "apt-install: no ImageOS/ImageVersion (not a GitHub runner?): no snapshot"
    fi
fi

# Every package dpkg counts as installed, with its version.
installed_packages() {
    dpkg-query -W -f='${db:Status-Abbrev} ${binary:Package} ${Version}\n' | grep '^ii' | sort
}

reinstall=()
if [ -n "$snap_key" ] && [ -f "$snap_file" ] \
        && [ "$(cat "$snap/key" 2>/dev/null)" = "$snap_key" ]; then
    if sudo tar -x -p --same-owner --xattrs --xattrs-include='*' --zstd \
            -f "$snap_file" -C / \
            && installed_packages | cmp -s - "$snap/packages"; then
        echo "apt-install: unpacked the snapshot of an earlier install" \
             "($(du -m "$snap_file" | cut -f1) MB; dpkg now lists the same" \
             "$(wc -l < "$snap/packages") installed packages as after that install;" \
             "$((SECONDS - start)) s)"
        exit 0
    fi
    # Not expected; install for real over whatever was unpacked.
    echo "apt-install: the snapshot did not unpack whole; installing with apt" >&2
    reinstall=(--reinstall)
fi

# --- apt, from the cached .deb files --------------------------------------
cache="$HOME/apt-cache"
lists="$cache/lists"
mkdir -p "$cache/partial" "$lists/partial"

marker="$(mktemp)"   # what installing changes is newer than this (ctime)
sleep 0.05

sudo rm -f /var/lib/man-db/auto-update
echo force-unsafe-io | sudo tee /etc/dpkg/dpkg.cfg.d/90-ci-unsafe-io > /dev/null

apt_opts=(-o Dir::Cache::Archives="$cache" -o Dir::State::Lists="$lists")
install() {
    sudo DEBIAN_FRONTEND=noninteractive NEEDRESTART_SUSPEND=1 \
        apt-get install -y -q --no-install-recommends "${reinstall[@]}" \
        "${apt_opts[@]}" "$@"
}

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

# --- Make the snapshot for the next run -----------------------------------
# Every file, link and folder that installing made or changed: its ctime is
# newer than the marker. Folders are kept as entries alone (--no-recursion),
# so nothing that was already there comes along. apt's own caches and the
# runner's service state are left out. A failure here only costs the next
# run its snapshot.
make_snapshot() {
    local list
    list="$(mktemp)"
    (cd / && sudo find usr etc var/lib var/cache -xdev \
        \( -path var/cache/apt -o -path var/lib/apt/lists \
           -o -path var/lib/systemd -o -path var/lib/docker \
           -o -path var/lib/containerd -o -path var/lib/waagent \
           -o -path var/lib/snapd -o -path var/lib/private \) -prune \
        -o -cnewer "$marker" -print0) > "$list" || return 1
    mkdir -p "$snap" || return 1
    rm -f "$snap/key" "$snap/packages" "$snap_file"
    installed_packages > "$snap/packages" || return 1
    sudo tar -c -C / --null --no-recursion -T "$list" \
        --xattrs --xattrs-include='*' --ignore-failed-read \
        -I 'zstd -T0 -3' -f "$snap_file" || return 1
    sudo chown -R "$(id -u):$(id -g)" "$snap" || return 1
    echo "$snap_key" > "$snap/key" || return 1
    echo "apt-install: made a snapshot for the next run: $(tr -cd '\0' < "$list" | wc -c)" \
         "entries, $(du -m "$snap_file" | cut -f1) MB; those outside /usr:"
    tr '\0' '\n' < "$list" | grep -v '^usr/' | sed 's|^|  /|'
    rm -f "$list"
}
if [ -n "$snap_key" ]; then
    snap_start=$SECONDS
    if make_snapshot; then
        echo "apt-install: snapshot took $((SECONDS - snap_start)) s"
    else
        echo "apt-install: could not make the snapshot (the next run installs with apt)" >&2
        rm -f "$snap/key" "$snap/packages" "$snap_file"
    fi
fi
rm -f "$marker"
