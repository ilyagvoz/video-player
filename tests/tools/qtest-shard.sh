#!/usr/bin/env bash
# Runs one share of a Qt Test program's test functions.
#
#   tests/tools/qtest-shard.sh INDEX COUNT PROGRAM [QTEST-ARGS...]
#
# Lists PROGRAM's test functions (PROGRAM -functions) and runs every
# COUNT-th one, starting at INDEX (1-based): with COUNT=2, share 1 runs the
# 1st, 3rd, 5th... function and share 2 the 2nd, 4th... Every function lands
# in exactly one share, including functions added later, so the shares
# together run the whole program. initTestCase/cleanupTestCase run in each
# share, as Qt Test always runs them.
#
# Used by ctest when the build is configured with -DVP_TEST_SHARDS=N (Linux
# CI), so a long window test runs as N processes side by side, each on its
# own display (tests/tools/with-xvfb.sh).
set -euo pipefail

if [ "$#" -lt 3 ]; then
    echo "usage: $0 INDEX COUNT PROGRAM [QTEST-ARGS...]" >&2
    exit 2
fi
index="$1"; count="$2"; program="$3"; shift 3

if ! [[ "$index" =~ ^[0-9]+$ && "$count" =~ ^[0-9]+$ ]] \
        || [ "$index" -lt 1 ] || [ "$index" -gt "$count" ]; then
    echo "qtest-shard: INDEX must be 1..COUNT (got $index of $count)" >&2
    exit 2
fi

# Listing needs no window, so it uses Qt's offscreen platform.
listing="$(QT_QPA_PLATFORM=offscreen "$program" -functions)"
mapfile -t all < <(printf '%s\n' "$listing" | sed -n 's/^\([A-Za-z_][A-Za-z0-9_]*\)()$/\1/p')
if [ "${#all[@]}" -eq 0 ]; then
    echo "qtest-shard: $program listed no test functions:" >&2
    printf '%s\n' "$listing" >&2
    exit 1
fi

mine=()
for i in "${!all[@]}"; do
    if [ $(( i % count + 1 )) -eq "$index" ]; then mine+=("${all[$i]}"); fi
done

# The shares of one program run at the same time and would share its saved
# settings (Qt Test's test-mode folder is under $HOME): each gets a home of
# its own, so one share's saved window size can't reach another.
home="$(mktemp -d)"
trap 'rm -rf "$home"' EXIT
export HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" \
       XDG_DATA_HOME="$home/.local/share"

echo "qtest-shard: share $index of $count runs ${#mine[@]} of ${#all[@]} functions: ${mine[*]:-none}"
if [ "${#mine[@]}" -eq 0 ]; then
    exit 0      # fewer functions than shares: nothing left for this one
fi
"$program" "$@" "${mine[@]}"
