#!/usr/bin/env bash
# Applies Video Player's changes to libplacebo's source (every *.patch in
# this folder, in name order), or prints an id for them.
#
#   packaging/libplacebo-patches/apply.sh SRC_DIR     apply them to the libplacebo tree SRC_DIR
#   packaging/libplacebo-patches/apply.sh --id        print a short hash of the patches
#
# Used by the Mac's libmpv build (packaging/macos/build-libmpv.sh, which
# applies them to a copy of the pinned tree and puts the --id in
# libplacebo's recipe id, so a changed patch rebuilds libplacebo and libmpv)
# and by the Linux check of the patches (tests/libplacebo-patches/check.sh),
# so both build the same libplacebo. Each patch says what it fixes and where
# it comes from; README.md lists them. A patch that doesn't apply stops the
# build: after a libplacebo version bump, see whether the new release has
# the change already (check.sh then says so) and drop it, or refresh it.
#
# Plain POSIX patch(1) options only: the Mac has BSD patch, Linux GNU patch.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
patches=()
for f in "$here"/*.patch; do
    [[ -e $f ]] && patches+=("$f")
done

if [[ ${1:-} == --id ]]; then
    if [[ ${#patches[@]} -eq 0 ]]; then
        echo none
    elif command -v sha256sum >/dev/null; then
        cat "${patches[@]}" | sha256sum | cut -c1-12
    else
        cat "${patches[@]}" | shasum -a 256 | cut -c1-12
    fi
    exit 0
fi

src="${1:?usage: $0 SRC_DIR | --id}"
[[ -f $src/src/include/libplacebo/renderer.h ]] || { echo "error: $src is not a libplacebo source tree" >&2; exit 1; }
for f in ${patches[@]+"${patches[@]}"}; do
    echo "libplacebo patch: $(basename "$f")"
    if ! patch -p1 -N -s -d "$src" -i "$f"; then
        echo "error: $(basename "$f") does not apply to the libplacebo source in $src" >&2
        exit 1
    fi
done
