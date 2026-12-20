#!/usr/bin/env bash
# Proves Video Player's libplacebo patches on Linux, with the same libplacebo
# as the Mac's libmpv: the version and commit that
# packaging/macos/build-libmpv.sh pins (LIBPLACEBO_VER, LIBPLACEBO_COMMIT),
# built with the same options, with the same patches applied by the same
# script (packaging/libplacebo-patches/apply.sh).
#
#   bash tests/libplacebo-patches/check.sh [WORK_DIR]
#
# rect_check.c draws video frames whose planes are rectangle textures, as
# mpv's VideoToolbox interop hands them to libplacebo on the Mac, and the
# same frames from ordinary 2D textures, in an OpenGL context made like the
# Mac's (GLSL 4.10, no compute shaders; here Mesa's software renderer, with
# no window), and compares the two. What it checks:
#
#   With every patch: every case passes (no shader error, nothing turned off,
#   the same picture as from 2D textures).
#   0003-film_grain-fix-texelFetch-on-rectangle-samplers.patch taken out:
#   AV1 film grain fails again, with texelFetch() on a rectangle texture,
#   and only that case.
#   0002-shaders-fix-the-texture-size-of-rectangle-samplers.patch taken out
#   too: the scaling cases fail again, with textureSize() asked of a
#   rectangle texture, the Mac's own error.
#   (0001 adds what the other two use: nothing to see without them.)
#   And the 2D textures' pictures are the same with and without the patches:
#   they change nothing for ordinary textures.
#
# If a fault doesn't come back with its patch taken out, the libplacebo
# pinned has the fix itself, or the check no longer reaches the fault:
# either way this script fails, and says so.
#
# Needs: a C compiler, git, meson (1.3 or newer), ninja, Python 3, EGL and
# Mesa's OpenGL drivers (Ubuntu: meson ninja-build libegl-dev libegl-mesa0
# libgl1-mesa-dri).
#
# Source: libplacebo's tag v<version> from its GitHub mirror (GitHub's
# runners reach it fastest); if that can't be reached, from
# code.videolan.org, where the Mac's build clones it. Either way the commit
# must be LIBPLACEBO_COMMIT, which pins every file.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
here="$root/tests/libplacebo-patches"
mac="$root/packaging/macos/build-libmpv.sh"
patches="$root/packaging/libplacebo-patches"
work="${1:-${RUNNER_TEMP:-/tmp}/libplacebo-patches-check}"
start=$SECONDS

ver="$(sed -n 's/^LIBPLACEBO_VER=\([0-9.]*\).*/\1/p' "$mac")"
commit="$(sed -n 's/^LIBPLACEBO_COMMIT=\([0-9a-f]*\).*/\1/p' "$mac")"
[[ -n $ver && -n $commit ]] || { echo "error: no LIBPLACEBO_VER or LIBPLACEBO_COMMIT in $mac" >&2; exit 1; }

# The work folder is emptied first: only one this script made (it holds its
# mark), or a new or empty one.
mark=.libplacebo-patches-check
if [[ -e $work && ! -d $work ]] || [[ -d $work && ! -e $work/$mark && -n "$(ls -A "$work")" ]]; then
    echo "error: $work holds something other than this check's work; give a new or empty folder" >&2
    exit 1
fi
rm -rf "$work"
mkdir -p "$work"
: > "$work/$mark"
src="$work/src" build="$work/build" prefix="$work/prefix"

# --- libplacebo's source, as the Mac's build gets it ------------------------------
# Only the submodules an OpenGL build reads (the Mac's build clones them all,
# the demos' too).
mods=(3rdparty/glad 3rdparty/jinja 3rdparty/markupsafe 3rdparty/fast_float 3rdparty/Vulkan-Headers)
subs=()
for m in "${mods[@]}"; do subs+=("--recurse-submodules=$m"); done
clone() {   # clone <repo>
    timeout 60 git -c advice.detachedHead=false clone -q --depth 1 --branch "v$ver" \
        "${subs[@]}" --shallow-submodules "$1" "$src"
}
from=https://github.com/haasn/libplacebo
if ! clone "$from"; then
    rm -rf "$src"
    from=https://code.videolan.org/videolan/libplacebo.git
    echo "libplacebo's GitHub mirror could not be reached; taking tag v$ver from code.videolan.org"
    clone "$from"
fi
got="$(git -C "$src" rev-parse HEAD)"
[[ $got == "$commit" ]] || { echo "error: libplacebo's tag v$ver is commit $got, not $commit as pinned" >&2; exit 1; }
bad="$(git -C "$src" submodule status "${mods[@]}" | grep -v '^ ' || true)"
[[ -z $bad ]] || { echo "error: libplacebo's submodules are not at the commits $commit records:"; echo "$bad"; exit 1; } >&2
echo "libplacebo $ver from $from, commit $commit as pinned ($((SECONDS - start)) s)"

bash "$patches/apply.sh" "$src"

# --- build it as the Mac's build does (OpenGL only), and the check -----------------
# The options are the Mac's (build_libplacebo in build-libmpv.sh); shared
# here, so the check needn't be linked again after each rebuild.
PYTHONDONTWRITEBYTECODE=1 meson setup "$build" "$src" --prefix="$prefix" --libdir=lib \
    --buildtype=release --default-library=shared \
    -Dvulkan=disabled -Dopengl=enabled -Dd3d11=disabled \
    -Dglslang=disabled -Dshaderc=disabled -Dlcms=disabled -Dlibdovi=disabled \
    -Dunwind=disabled -Dxxhash=disabled \
    -Ddemos=false -Dtests=false > "$work/setup.log" 2>&1 \
    || { tail -n 30 "$work/setup.log"; exit 1; }
rebuild() {
    PYTHONDONTWRITEBYTECODE=1 meson install -C "$build" > "$work/build.log" 2>&1 \
        || { tail -n 30 "$work/build.log"; exit 1; }
}
rebuild
cc -O1 -Wall -Wextra -Werror -I"$prefix/include" "$here/rect_check.c" -o "$work/rect_check" \
    -L"$prefix/lib" -Wl,-rpath,"$prefix/lib" -lplacebo -lEGL -lm
echo "built ($((SECONDS - start)) s)"

run() {   # run <name>: runs the check into $work/<name>.out, prints it, returns its exit code
    local rc=0
    "$work/rect_check" > "$work/$1.out" 2>&1 || rc=$?
    sed 's/^/  /' "$work/$1.out"
    return $rc
}
results() { sed -n 's/^result //p' "$work/$1.out"; }   # "<case> pass|fail [faults]", one a line
pictures() { sed -n 's/^2d-picture //p' "$work/$1.out"; }
cases="$("$work/rect_check" --list)"

# --- with every patch: every case passes --------------------------------------------
echo "== libplacebo $ver with Video Player's patches (as the Mac's libmpv)"
rc=0
run patched || rc=$?
if [[ $rc -ne 0 ]]; then
    echo "::error::With the patches, a frame from rectangle textures still fails (exit $rc; 2 means the check couldn't run)."
    exit 1
fi
[[ $(results patched | grep -c ' pass$') -eq $(wc -l <<< "$cases") ]] \
    || { echo "::error::The check passed, but not every case says pass."; exit 1; }

# --- 0003 taken out: AV1 film grain fails again, and only it -----------------------------
p3="$patches/0003-film_grain-fix-texelFetch-on-rectangle-samplers.patch"
patch -p1 -R -s -d "$src" -i "$p3"
rebuild
echo "== without $(basename "$p3")"
rc=0
run without-0003 || rc=$?
want3="$(sed 's/$/ pass/; s/^420-av1-grain pass$/420-av1-grain fail texelFetch-rect/' <<< "$cases")"
if [[ $rc -ne 1 || "$(results without-0003)" != "$want3" ]]; then
    echo "::error::Without $(basename "$p3"), AV1 film grain should fail with texelFetch() on a rectangle texture, and nothing else (exit $rc). If it passes, libplacebo $ver has the fix itself (then drop the patch), or this check no longer reaches the fault."
    exit 1
fi

# --- 0002 taken out too: the scaling cases fail with the Mac's error -----------------------
p2="$patches/0002-shaders-fix-the-texture-size-of-rectangle-samplers.patch"
patch -p1 -R -s -d "$src" -i "$p2"
rebuild
echo "== without $(basename "$p2") as well"
rc=0
run without-0002 || rc=$?
bad=""
while read -r name verdict faults; do
    case "$name" in
        420-av1-grain) [[ $verdict == fail ]] || bad+=" $name" ;;
        *) [[ $verdict == fail && " $faults " == *" textureSize-rect "* ]] || bad+=" $name" ;;
    esac
done <<< "$(results without-0002)"
if [[ $rc -ne 1 || -n $bad ]]; then
    echo "::error::Without $(basename "$p2"), every scaling case should fail with textureSize() asked of a rectangle texture (exit $rc; not so:$bad). If they pass, libplacebo $ver has the fix itself (then drop the patch), or this check no longer reaches the fault."
    exit 1
fi

# --- ordinary textures: the same pictures with and without the patches --------------------
if [[ "$(pictures patched)" != "$(pictures without-0002)" ]]; then
    echo "::error::The pictures from ordinary 2D textures differ with and without the patches; they should change only rectangle textures."
    diff <(pictures patched) <(pictures without-0002) || true
    exit 1
fi

echo "As expected: with the patches every frame from rectangle textures draws as from 2D textures; without each, its fault comes back; ordinary textures draw the same either way ($((SECONDS - start)) s)."
