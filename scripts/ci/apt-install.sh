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
before="$(mktemp)"   # the packages installed before
installed_packages > "$before"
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
# newer than the marker. A runner's /usr holds millions of files of its own
# tools (the first try, a find over all of /usr, took 187 s on GitHub), so
# under /usr only the folders that the new or changed packages use are
# looked at: each folder three levels down that is theirs or holds one of
# their files (/usr/lib/x86_64-linux-gnu, /usr/lib/ccache, ...), with all
# that is in it, and the two-level ones (/usr/bin, /usr/share, ...) without
# their subfolders. That also takes in what the packages' scripts made there
# (caches, links). /etc, /var/lib and /var/cache are looked at whole, bar
# apt's own caches and the runner's service state. Folders are kept as
# entries alone (--no-recursion), so nothing that was already there comes
# along. Each search has a time limit: a failure here only costs the next
# run its snapshot.
list="$(mktemp)"     # the snapshot's entries; removed below in every case
make_snapshot() {
    local changed roots
    changed="$(comm -13 "$before" <(installed_packages) | awk '{ print $2 }')" || return 1
    [ -n "$changed" ] || return 1
    # shellcheck disable=SC2086
    roots="$(dpkg-query -L $changed 2>/dev/null | grep '^/usr/' | awk -F/ '
        NF == 3 { print "2 /usr/" $3 }                  # /usr/bin
        NF == 4 { print "2 /usr/" $3; print "3 /usr/" $3 "/" $4 }
        NF >= 5 { print "3 /usr/" $3 "/" $4 }' | sort -u)" || return 1
    {
        (cd / && sudo timeout 20 find etc var/lib var/cache -xdev \
            \( -path var/cache/apt -o -path var/lib/apt/lists \
               -o -path var/lib/systemd -o -path var/lib/docker \
               -o -path var/lib/containerd -o -path var/lib/waagent \
               -o -path var/lib/snapd -o -path var/lib/private \) -prune \
            -o -cnewer "$marker" -print0) || return 1
        while read -r depth dir; do
            [ $((SECONDS - snap_start)) -lt 25 ] || return 1   # the whole search
            [ -d "$dir" ] && [ ! -L "$dir" ] || continue
            if [ "$depth" = 2 ]; then
                sudo timeout 20 find "$dir" -maxdepth 1 -xdev -cnewer "$marker" -print0
            else
                sudo timeout 20 find "$dir" -xdev -cnewer "$marker" -print0
            fi || return 1
        done <<< "$roots"
    } | sed -z 's|^/||' | sort -zu > "$list" || return 1
    mkdir -p "$snap" || return 1
    rm -f "$snap/key" "$snap/packages" "$snap_file"
    installed_packages > "$snap/packages" || return 1
    sudo timeout 60 tar -c -C / --null --no-recursion -T "$list" \
        --xattrs --xattrs-include='*' --ignore-failed-read \
        -I 'zstd -T0 -3' -f "$snap_file" || return 1
    sudo chown -R "$(id -u):$(id -g)" "$snap" || return 1
    echo "$snap_key" > "$snap/key" || return 1
    echo "apt-install: made a snapshot for the next run: $(echo "$changed" | wc -l)" \
         "new or changed packages, $(tr -cd '\0' < "$list" | wc -c) entries" \
         "under $(echo "$roots" | wc -l) folders of /usr and /etc, /var/lib," \
         "/var/cache, $(du -m "$snap_file" | cut -f1) MB; those outside /usr:"
    tr '\0' '\n' < "$list" | grep -v '^usr/' | sed 's|^|  /|'
}
if [ -n "$snap_key" ]; then
    snap_start=$SECONDS
    if make_snapshot; then
        echo "apt-install: snapshot took $((SECONDS - snap_start)) s"
    else
        echo "apt-install: could not make the snapshot (the next run installs with apt)" >&2
        # The whole folder goes: actions/cache saves a folder that exists,
        # even an empty one, and an empty snapshot saved under this key would
        # count as a hit on every later run on this runner image, which then
        # skips the cached .deb files and downloads every package again.
        sudo rm -rf "$snap"
    fi
fi
rm -f "$marker" "$before" "$list"
