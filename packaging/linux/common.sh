# Shared by build-engine.sh and build-qt.sh, which run in the build container
# (packaging/linux/build-appimage.sh starts them). Sourced, never run.
# shellcheck shell=bash
REPO=/repo          # this checkout, read only
WORK=/work          # downloads and builds, kept between runs (a Docker volume)
DL="$WORK/downloads"; SRC="$WORK/src"
JOBS="${JOBS:-$(nproc)}"
mkdir -p "$DL" "$SRC"
# The same sources give the same files: no build time inside them.
export SOURCE_DATE_EPOCH=0

die() { echo "error: $*" >&2; exit 1; }
fresh_dir() {  # fresh_dir <dir below $WORK>
    case "$1" in "$WORK"/?*) ;; *) die "refusing to clear $1" ;; esac
    rm -rf "${1:?}"; mkdir -p "$1"
}
fetch() {  # fetch <url> <file in $DL> <sha256>
    local file="$DL/$2" got
    if [[ ! -s $file ]] || [[ "$(sha256sum "$file" | cut -d' ' -f1)" != "$3" ]]; then
        curl -fsSL --retry 4 --retry-delay 5 -o "$file.part" "$1"
        mv "$file.part" "$file"
    fi
    got="$(sha256sum "$file" | cut -d' ' -f1)"
    [[ $got == "$3" ]] || { rm -f "$file"; die "$1 has SHA-256 $got, expected $3"; }
    echo "ok: $2 (SHA-256 as pinned)"
}
git_at() {  # git_at <dir name> <repo url> <commit> [--submodules]: $SRC/<dir> at exactly that commit
    local d="$SRC/$1" bad
    if [[ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" != "$3" ]] \
        || [[ -n "$(git -C "$d" status --porcelain --untracked-files=all 2>/dev/null | grep -vE '(^|/)__pycache__/|\.pyc$')" ]]; then
        fresh_dir "$d"
        git -C "$d" init -q
        git -C "$d" fetch -q --depth 1 "$2" "$3"
        git -C "$d" -c advice.detachedHead=false checkout -q FETCH_HEAD
        [[ ${4:-} != --submodules ]] || git -C "$d" submodule -q update --init --recursive --depth 1
    fi
    [[ "$(git -C "$d" rev-parse HEAD)" == "$3" ]] || die "$1 is not at $3"
    if [[ ${4:-} == --submodules ]]; then
        bad="$(git -C "$d" submodule status --recursive | grep -v '^ ' || true)"
        [[ -z $bad ]] || die "$1's submodules are not at the commits $3 records: $bad"
    fi
    echo "ok: $1 at $3"
}
quiet() {  # quiet <log> <command...>: its output goes to the log, whose end shows if it fails
    local log="$1"; shift
    "$@" > "$log" 2>&1 || { tail -n 40 "$log"; die "failed: $* (whole log: $log)"; }
}
step() { local n="$1" t=$SECONDS; shift; echo "=== $n"; "$@"; echo "    $n: $((SECONDS - t)) s"; }
