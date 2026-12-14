#!/usr/bin/env bash
# Checks Mach-O files (or every Mach-O file inside a folder such as an .app):
#   - prints the minimum macOS version each one needs, per architecture, and
#     the highest of them all;
#   - fails if any links to a library outside the system and the bundle
#     (e.g. /opt/homebrew or a build folder), which would not exist on
#     another Mac.
#
# Usage: macho-report.sh <file-or-folder>... [--max-minos 13.0]
# With --max-minos, also fails when anything needs a newer macOS than that.
set -euo pipefail

MAX=""
TARGETS=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --max-minos) MAX="$2"; shift 2 ;;
        *) TARGETS+=("$1"); shift ;;
    esac
done

files=()
for t in "${TARGETS[@]}"; do
    if [[ -d "$t" ]]; then
        while IFS= read -r -d '' f; do
            if [[ $(file -b "$f") == *Mach-O* ]]; then files+=("$f"); fi
        done < <(find "$t" -type f -print0)
    else
        files+=("$t")
    fi
done
[[ ${#files[@]} -gt 0 ]] || { echo "no Mach-O files found" >&2; exit 1; }

# "1.2" -> comparable number
vnum() { awk -F. '{ printf "%d%03d%03d\n", $1, $2, $3 }' <<<"$1"; }

highest="0.0"; highest_file=""
bad_links=0
printf '%-10s %-8s %s\n' "min macOS" "arch" "file"
for f in "${files[@]}"; do
    rel="${f#"${TARGETS[0]%/}/"}"
    # Each architecture's LC_BUILD_VERSION minos (or the older LC_VERSION_MIN_MACOSX).
    while read -r arch minos; do
        [[ -n "$minos" ]] || continue
        printf '%-10s %-8s %s\n' "$minos" "$arch" "$rel"
        if (( $(vnum "$minos") > $(vnum "$highest") )); then highest="$minos"; highest_file="$rel ($arch)"; fi
    done < <(otool -arch all -l "$f" | awk '
        /\(architecture / { arch=$NF; gsub(/[):]/, "", arch) }
        /cmd LC_BUILD_VERSION/ { want=1 } /cmd LC_VERSION_MIN_MACOSX/ { want=2 }
        want==1 && $1=="minos" { print (arch==""?"-":arch), $2; want=0 }
        want==2 && $1=="version" { print (arch==""?"-":arch), $2; want=0 }')
    # Linked libraries that are neither the system's nor inside the bundle.
    # (A library lists its own install name first; that is not a dependency.)
    own_id="$(otool -D "$f" | tail -n +2 | head -n1)"
    while read -r dep; do
        [[ -n "$dep" && "$dep" != "$own_id" ]] || continue
        case "$dep" in
            /System/Library/*|/usr/lib/*|@executable_path/*|@loader_path/*|@rpath/*) ;;
            *) echo "  links outside the system and bundle: $dep  (in $rel)"; bad_links=1 ;;
        esac
    done < <(otool -arch all -L "$f" | awk 'NR>1 && /^\t/ { print $1 }' | sort -u)
done

echo
echo "Highest minimum macOS needed: $highest  ($highest_file)"
status=0
if [[ $bad_links == 1 ]]; then
    echo "error: some files link to libraries that another Mac would not have (above)" >&2
    status=1
fi
if [[ -n "$MAX" ]] && (( $(vnum "$highest") > $(vnum "$MAX") )); then
    echo "error: $highest_file needs macOS $highest, newer than the $MAX this build promises" >&2
    status=1
fi
exit $status
