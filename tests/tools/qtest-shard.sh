#!/usr/bin/env bash
# Runs one share of a Qt Test program's test functions.
#
#   tests/tools/qtest-shard.sh INDEX COUNT PROGRAM [QTEST-ARGS...]
#
# Lists PROGRAM's test functions (PROGRAM -functions) and runs share INDEX
# (1-based) of COUNT. The shares get about the same seconds each: by the
# seconds that tests/shard-seconds.txt gives each function (a function not
# in it counts as the program's average there; one it times at 0 s, as 0;
# tests/shard-seconds-busy.txt replaces the seconds of a few that take far
# longer beside the other tests than alone),
# longest first, each function
# goes to the share with the fewest seconds so far (the lowest INDEX on a
# tie). Without any seconds for PROGRAM that is every COUNT-th function:
# with COUNT=2, share 1 runs the 1st, 3rd, 5th... and share 2 the 2nd,
# 4th... Every function lands in exactly one share, including functions
# added later, so the shares together run the whole program, each share's
# in the program's own order. initTestCase/cleanupTestCase run in each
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
# VP_SHARD_ONLY="f1 f2 ...": share out only these of the program's functions
# (a test that runs a few of a program's functions, in shares). Each must be
# one of the program's: a name it doesn't have fails, as Qt Test would.
if [ -n "${VP_SHARD_ONLY:-}" ]; then
    only=()
    for f in $VP_SHARD_ONLY; do
        if ! printf '%s\n' "${all[@]}" | grep -qx -- "$f"; then
            echo "qtest-shard: $program has no test function $f (VP_SHARD_ONLY)" >&2
            exit 1
        fi
        only+=("$f")
    done
    all=("${only[@]}")
fi
# VP_SHARD_EVERY_LAST="f1 ...": functions that check what the functions
# before them did in the same process (tst_launch's check that its runs left
# the person's settings alone). They go to no one share: each share runs
# them after its own functions, so each share's runs are checked.
last=()
if [ -n "${VP_SHARD_EVERY_LAST:-}" ]; then
    rest=()
    for f in "${all[@]}"; do
        if [[ " $VP_SHARD_EVERY_LAST " == *" $f "* ]]; then last+=("$f"); else rest+=("$f"); fi
    done
    if [ "${#last[@]}" -eq 0 ]; then
        echo "qtest-shard: $program has none of $VP_SHARD_EVERY_LAST (VP_SHARD_EVERY_LAST)" >&2
        exit 1
    fi
    all=("${rest[@]}")
fi
if [ "${#all[@]}" -eq 0 ]; then
    echo "qtest-shard: $program listed no test functions:" >&2
    printf '%s\n' "$listing" >&2
    exit 1
fi

seconds="$(dirname "$0")/../shard-seconds.txt"
[ -r "$seconds" ] || seconds=/dev/null
busy="$(dirname "$0")/../shard-seconds-busy.txt"
[ -r "$busy" ] || busy=/dev/null
mapfile -t mine < <(printf '%s\n' "${all[@]}" | awk \
    -v program="$(basename "$program")" -v count="$count" -v share="$index" -v seconds="$seconds" \
    -v busy="$busy" '
    BEGIN {
        # Their time beside the other tests, for the few that are far
        # slower there than alone (tests/shard-seconds-busy.txt).
        while ((getline line < busy) > 0) {
            if (line ~ /^#/) continue
            split(line, f, " ")
            if (f[1] == program && f[3] ~ /^[0-9]+(\.[0-9]+)?$/) beside[f[2]] = f[3] + 0
        }
        while ((getline line < seconds) > 0) {
            if (line ~ /^#/) continue
            split(line, f, " ")
            # A function the file times at 0 s (a check of a few
            # milliseconds) counts as 0, not as the average: as the average,
            # the measure function of tst_seek made one share 4 s longer
            # than another.
            if (f[1] == program && f[3] ~ /^[0-9]+(\.[0-9]+)?$/) {
                if (f[2] in beside) f[3] = beside[f[2]]
                known[f[2]] = f[3] + 0
                if (f[3] + 0 > 0) { sum += f[3]; n++ }
            }
        }
        average = n ? sum / n : 1
    }
    { name[NR] = $0; cost[NR] = ($0 in known) ? known[$0] : average; order[NR] = NR }
    END {
        # Longest first; a stable insertion sort keeps equal ones in order.
        for (i = 2; i <= NR; i++) {
            k = order[i]
            for (j = i - 1; j >= 1 && cost[order[j]] < cost[k]; j--) order[j + 1] = order[j]
            order[j + 1] = k
        }
        for (s = 1; s <= count; s++) load[s] = 0
        for (i = 1; i <= NR; i++) {
            k = order[i]; best = 1
            for (s = 2; s <= count; s++) if (load[s] < load[best]) best = s
            load[best] += cost[k]; owner[k] = best
        }
        for (i = 1; i <= NR; i++) if (owner[i] == share) print name[i]
    }')

# The shares of one program run at the same time and would share its saved
# settings (Qt Test's test-mode folder is under $HOME): each gets a home of
# its own, so one share's saved window size can't reach another.
home="$(mktemp -d)"
trap 'rm -rf "$home"' EXIT
export HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" \
       XDG_DATA_HOME="$home/.local/share"

if [ "${#mine[@]}" -eq 0 ]; then
    echo "qtest-shard: share $index of $count runs none of ${#all[@]} functions"
    exit 0      # fewer functions than shares: nothing left for this one
fi
mine+=("${last[@]}")
echo "qtest-shard: share $index of $count runs ${#mine[@]} of $(( ${#all[@]} + ${#last[@]} )) functions: ${mine[*]}"
"$program" "$@" "${mine[@]}"
