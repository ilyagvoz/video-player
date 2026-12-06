#!/usr/bin/env bash
# Tests for scripts/ci/plan-checks.sh, the step that decides which tiers of
# checks a CI run gets (docs/ci.md). Runs on Linux or macOS with bash and jq;
# no network. A fake `gh` answers the plan's GitHub API calls from fixture
# files; a call with no fixture fails, as an API error would.
#
#   bash tests/ci/plan-checks-test.sh       # exit 1 if any case fails
set -uo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
SCRIPT=${SCRIPT:-$here/../../scripts/ci/plan-checks.sh}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The fake gh: `gh api <path> --jq <expr>`, answered from $FIX/<path>.json
# with / ? = & . turned into _.
mkdir -p "$work/bin"
cat > "$work/bin/gh" <<'EOF'
#!/usr/bin/env bash
[[ "$1" == api && "$3" == --jq ]] || exit 2
key=$(printf '%s' "$2" | sed 's#^repos/o/r/##; s#[/?=&.]#_#g')
[[ -f "$FIX/$key.json" ]] || { echo "fake gh: no fixture for $2" >&2; exit 1; }
jq -r "$4" "$FIX/$key.json"
EOF
chmod +x "$work/bin/gh"

n=0
new() { n=$((n + 1)); FIX=$work/case$n; mkdir -p "$FIX"; }

# cmp A B STATUS FILE... : the compare A...B. "old>new" is a rename. The
# commits it lists come from $COMMITS (space-separated), oldest first.
cmp() {
  local a=$1 b=$2 st=$3 f files='[]' commits='[]' c
  shift 3
  for f in "$@"; do
    if [[ "$f" == *'>'* ]]; then
      files=$(jq -c --arg o "${f%%>*}" --arg n "${f#*>}" \
        '. + [{filename: $n, previous_filename: $o, status: "renamed"}]' <<< "$files")
    else
      files=$(jq -c --arg n "$f" '. + [{filename: $n}]' <<< "$files")
    fi
  done
  for c in ${COMMITS:-}; do commits=$(jq -c --arg s "$c" '. + [{sha: $s}]' <<< "$commits"); done
  jq -n --arg st "$st" --argjson f "$files" --argjson c "$commits" \
    '{status: $st, files: $f, commits: $c}' > "$FIX/compare_${a}___${b}.json"
}

# runs SHA "job name=conclusion"... : that commit's check runs.
# in_progress and queued are statuses with no conclusion yet.
runs() {
  local sha=$1 r name concl all='[]'
  shift
  for r in "$@"; do
    name=${r%=*} concl=${r##*=}
    case "$concl" in
      in_progress|queued)
        all=$(jq -c --arg n "$name" --arg s "$concl" '. + [{name: $n, conclusion: null, status: $s}]' <<< "$all") ;;
      *)
        all=$(jq -c --arg n "$name" --arg c "$concl" '. + [{name: $n, conclusion: $c, status: "completed"}]' <<< "$all") ;;
    esac
  done
  jq -n --argjson r "$all" '{check_runs: $r}' > "$FIX/commits_${sha}_check-runs_per_page_100.json"
}

pass=0 fail=0
# check NAME DESKTOP WIDE VAR=value... : run the plan with those variables.
check() {
  local name=$1 want_d=$2 want_w=$3 out d w
  shift 3
  out=$(env -i PATH="$work/bin:$PATH" HOME="${HOME:-/tmp}" FIX="$FIX" REPO=o/r "$@" \
          bash "$SCRIPT" 2>/dev/null | tail -n 1)
  d=$(sed -nE 's/^desktop=([a-z]+) .*/\1/p' <<< "$out")
  w=$(sed -nE 's/^desktop=[a-z]+ wide=([a-z]+) .*/\1/p' <<< "$out")
  if [[ "$d" == "$want_d" && "$w" == "$want_w" ]]; then
    pass=$((pass + 1)); echo "ok   $name"
  else
    fail=$((fail + 1)); echo "FAIL $name: got desktop=$d wide=$w, want desktop=$want_d wide=$want_w"
    echo "     $out"
  fi
}

# CI's job names (.github/workflows/ci.yml).
L="Linux (Ubuntu, system Qt + libmpv)"
W="Windows (MSVC, shinchiro libmpv, installer)"
M="macOS (libmpv built for macOS 13+, .dmg)"
M15a="macOS 15, Apple Silicon (run the .dmg built above)"
M15i="macOS 15, Intel (run the .dmg built above)"
# The format playback workflow's jobs and its plan inputs.
FL="Play formats on Linux"; FM="Play formats on macOS"; FW="Play formats on Windows"
FPATHS=(WIDE_PATHS='^(tests/formats/|src/player/|packaging/macos/build-libmpv\.sh$|scripts/ci/get-libmpv-windows\.ps1$)'
        WIDE_CHECKS='^Play formats on (macOS|Windows)$')

PR=(EVENT=pull_request BASE_REF=main DRAFT=false BASE_SHA=base0)
SYN=("${PR[@]}" ACTION=synchronize BEFORE=b1 AFTER=a2)
PU=(EVENT=push BEFORE=p0 AFTER=p1)

echo "# Pushes to main"
new; cmp p0 p1 ahead src/x.cpp
check "main, code" true false "${PU[@]}"
new; cmp p0 p1 ahead packaging/macos/make-dmg.sh
check "main touching Mac packaging runs wide" true true "${PU[@]}"
new
check "main, compare API error runs wide" true true "${PU[@]}"
new
check "main, first push (before all zeros)" true false EVENT=push BEFORE=0000000000000000000000000000000000000000 AFTER=p1

echo "# Pull requests, desktop tier"
new
check "draft" false false "${PR[@]}" DRAFT=true ACTION=synchronize BEFORE=b1 AFTER=a2
new; cmp base0 a2 ahead src/x.cpp
check "opened" true false "${PR[@]}" ACTION=opened AFTER=a2
new; cmp base0 a2 ahead src/x.cpp
check "ready for review" true false "${PR[@]}" ACTION=ready_for_review AFTER=a2
new; cmp b1 a2 ahead README.md docs/ci.md; runs b1 "$L=success" "$W=success" "$M=success" "$M15a=skipped" "$M15i=skipped"; cmp base0 a2 ahead src/x.cpp README.md
check "docs-only after a green head skips desktop" false false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=failure" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "docs-only after failed Windows" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=success" "$M=cancelled"; cmp base0 a2 ahead src/x.cpp
check "docs-only after cancelled Mac" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=success" "$M=in_progress"; cmp base0 a2 ahead src/x.cpp
check "docs-only while the previous Mac still runs" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$L=failure" "$W=skipped" "$M=skipped"; cmp base0 a2 ahead src/x.cpp
check "docs-only after Linux failed (desktop skipped)" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=success"; cmp base0 a2 ahead src/x.cpp
check "docs-only, previous had Windows but no Mac" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=success" "$M=success" "$M15a=failure"; cmp base0 a2 ahead src/x.cpp
check "docs-only, previous extra Mac failed" true false "${SYN[@]}"
new; cmp b1 a2 diverged README.md; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "force-push with a docs diff" true false "${SYN[@]}"
new; cmp b1 a2 ahead "src/x.cpp>docs/x.cpp"; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "rename src -> docs" true false "${SYN[@]}"
new; cmp b1 a2 ahead "docs/old.md>src/new.cpp"; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "rename docs -> src" true false "${SYN[@]}"
new; cmp b1 a2 ahead packaging/third-party/texts/ffmpeg/LICENSE.md; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "a packaged license text is not docs" true false "${SYN[@]}"
new; cmp b1 a2 ahead packaging/README.md tests/data/README.md; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "nested READMEs are docs" false false "${SYN[@]}"
new; cmp b1 a2 ahead docsfoo/x.cpp; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "docsfoo/ is not docs" true false "${SYN[@]}"
new; cmp b1 a2 ahead; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "empty compare (0 files)" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; cmp base0 a2 ahead src/x.cpp
check "check-runs API error" true false "${SYN[@]}"
new; cmp base0 a2 ahead src/x.cpp
check "compare API error" true false "${SYN[@]}"
new; cmp b1 a2 ahead README.md; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "synchronize with before all zeros" true false "${PR[@]}" ACTION=synchronize BEFORE=0000000000000000000000000000000000000000 AFTER=a2
new; files=(); for i in $(seq 300); do files+=("docs/f$i.md"); done; cmp b1 a2 ahead "${files[@]}"; runs b1 "$W=success" "$M=success"; cmp base0 a2 ahead src/x.cpp
check "300 doc files (GitHub's capped list)" true false "${SYN[@]}"

echo "# Pull requests, wide tier"
new; COMMITS="c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c1 "$W=success" "$M=success" "$M15a=skipped"
check "touches Mac packaging, no wide pass yet" true true "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; COMMITS="c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c1 "$M15a=success" "$M15i=success"; cmp c1 a2 ahead src/x.cpp
check "wide passed on c1, no Mac change since: carry" true false "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; COMMITS="c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c1 "$M15a=success" "$M15i=success"; cmp c1 a2 ahead packaging/macos/smoke-test.sh
check "wide passed on c1, Mac change since: wide" true true "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; COMMITS="c0 c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c0 "$M15a=success" "$M15i=success"; runs c1 "$M15a=success" "$M15i=failure"; cmp c0 a2 ahead src/x.cpp
check "a newer wide failure is not hidden by an older pass" true true "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; COMMITS="c0 c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c0 "$M15a=success" "$M15i=success"; runs c1 "$M15a=skipped" "$M15i=skipped"; cmp c0 a2 ahead src/x.cpp
check "skipped wide on c1 passes over to the pass on c0" true false "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; COMMITS="c1 a2" cmp base0 a2 ahead packaging/macos/make-dmg.sh; runs c1 "$M15a=success" "$M15i=success"
check "carry, but compare c1...a2 errors: wide" true true "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2
new; runs c1 "$M15a=success" "$M15i=success"
check "every compare errors: wide" true true "${PR[@]}" ACTION=synchronize BEFORE=c1 AFTER=a2

echo "# Format playback workflow (its own wide paths and checks)"
# The format workflow's wide jobs are not named Windows*/macOS*, so CI's
# Windows and macOS jobs decide desktop; its own wide jobs must still keep a
# failure visible on a documentation-only push.
fmt_head() { runs b1 "$L=success" "$W=success" "$M=success" "$FL=success" "$@"; }
for bad in failure cancelled timed_out in_progress queued; do
  new; cmp b1 a2 ahead README.md; fmt_head "$FM=$bad" "$FW=success"; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp README.md
  check "docs-only after Mac format run $bad: plays again" true true "${SYN[@]}" "${FPATHS[@]}"
done
new; cmp b1 a2 ahead README.md; fmt_head "$FM=success" "$FW=failure"; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp README.md
check "docs-only after Windows format run failed: plays again" true true "${SYN[@]}" "${FPATHS[@]}"
new; cmp b1 a2 ahead docs/ci.md; fmt_head "$FM=failure" "$FW=success"; COMMITS="b1 a2" cmp base0 a2 ahead tests/formats/play_clips.py docs/ci.md
check "docs/ push after Mac format run failed (tests/formats/ changed)" true true "${SYN[@]}" "${FPATHS[@]}"
new; cmp b1 a2 ahead README.md; fmt_head "$FM=success" "$FW=success"; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp README.md
check "docs-only after format runs passed: Linux only" false false "${SYN[@]}" "${FPATHS[@]}"
new; cmp b1 a2 ahead README.md; fmt_head "$FM=skipped" "$FW=skipped"; COMMITS="b1 a2" cmp base0 a2 ahead src/x.cpp README.md
check "docs-only, format wide never needed: Linux only" false false "${SYN[@]}" "${FPATHS[@]}"
new; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp; fmt_head "$FM=failure" "$FW=success"; cmp b1 a2 ahead src/x.cpp
check "code push after Mac format run failed: plays again" true true "${SYN[@]}" "${FPATHS[@]}"
new; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp; fmt_head "$FM=success" "$FW=success"; cmp b1 a2 ahead src/ui/x.cpp
check "code push outside the engine after format runs passed: carry" true false "${SYN[@]}" "${FPATHS[@]}"
# CI's extra Macs are not the format workflow's wide checks: a failure there
# reruns desktop (desktop_passed reads macOS* names) but not the format clips.
new; cmp b1 a2 ahead README.md; fmt_head "$M15a=failure" "$FM=success" "$FW=success"; COMMITS="b1 a2" cmp base0 a2 ahead src/player/MpvWidget.cpp README.md
check "CI extra Mac failed: desktop again, format clips carried" true false "${SYN[@]}" "${FPATHS[@]}"

echo "# Runs by hand"
new; check "dispatch default" true false EVENT=workflow_dispatch WANT_DESKTOP=true WANT_WIDE=false
new; check "dispatch desktop off" false false EVENT=workflow_dispatch WANT_DESKTOP=false WANT_WIDE=false
new; check "dispatch wide forces desktop" true true EVENT=workflow_dispatch WANT_DESKTOP=false WANT_WIDE=true
new; check "dispatch inputs empty" true false EVENT=workflow_dispatch

echo
echo "$pass passed, $fail failed"
(( fail == 0 ))
