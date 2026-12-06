#!/usr/bin/env bash
# Decides which tiers of checks a CI run needs, so GitHub Actions minutes go
# only where they buy proof. Mac minutes count 10x and Windows 2x against the
# account's allowance, and every job is rounded up to a whole minute, so even
# a 1-minute Mac job costs 10. See docs/ci.md.
#
# Writes to $GITHUB_OUTPUT (or stdout when unset):
#   desktop=true|false  Windows and one macOS job (build, tests, installers,
#                       smoke tests)
#   wide=true|false     costly extras: in ci.yml the extra Macs (macOS 15 on
#                       Apple Silicon and Intel) try the .dmg too
#
# Reads the event from the environment (set by .github/workflows/plan.yml):
#   EVENT, ACTION, BASE_REF, BASE_SHA, DRAFT, BEFORE, AFTER, REPO,
#   WANT_DESKTOP, WANT_WIDE (inputs of a run started by hand),
#   WIDE_PATHS (files whose change turns the wide tier on),
#   WIDE_CHECKS (names of the wide tier's jobs, to carry a pass forward)
# and uses `gh api` (GH_TOKEN) to see what changed since the pull request's
# previous head and how that head's checks ended.
set -uo pipefail

desktop=true
wide=false
why=""

# A comparison's status, its file count, then each file's name, and its old
# name too when it was renamed (a file moved out of src/ counts as src/).
FILES_JQ='.status, (.files | length), (.files[] | .filename, (.previous_filename // empty))'

# Files that never change what the app does or how it is built. Keep in
# step with paths-ignore in the workflows.
is_doc() {
  [[ "$1" =~ ^[^/]+\.md$ || "$1" =~ ^docs/ || "$1" =~ (^|/)README\.md$ ]]
}

# True if the commit's Windows and macOS jobs ran and none of them failed:
# at least one success of each, and nothing but success or skipped.
desktop_passed() {
  local sha=$1 rows
  rows=$(gh api "repos/$REPO/commits/$sha/check-runs?per_page=100" \
           --jq '.check_runs[] | [.name, (.conclusion // .status)] | @tsv') || return 1
  local win=0 mac=0 name concl
  while IFS=$'\t' read -r name concl; do
    case "$name" in
      Windows*|macOS*) ;;
      *) continue ;;
    esac
    case "$concl" in
      success) if [[ "$name" == Windows* ]]; then win=1; else mac=1; fi ;;
      skipped|neutral) ;;
      *) return 1 ;;
    esac
  done <<< "$rows"
  [[ $win == 1 && $mac == 1 ]]
}

# True if every file changed from $1 to $2 is documentation, and $2 simply
# follows $1 (no force-push, no rebase).
docs_only_since() {
  local before=$1 after=$2 out status count f
  out=$(gh api "repos/$REPO/compare/$before...$after" \
          --jq "$FILES_JQ") || return 1
  status=$(sed -n 1p <<< "$out")
  count=$(sed -n 2p <<< "$out")
  [[ "$status" == ahead && "$count" =~ ^[0-9]+$ && "$count" -gt 0 && "$count" -lt 300 ]] || return 1
  while IFS= read -r f; do
    is_doc "$f" || return 1
  done < <(sed -n '3,$p' <<< "$out")
  return 0
}

# True if a file matching $WIDE_PATHS (an extended regex; by default
# packaging/macos/, how the .dmg is built and checked) changed from $1 to
# $2, counted from their common ancestor. Then the wide tier runs too. On
# an error: false (that tier is extra). For a pull request $1 is its base,
# so every push to it runs that tier, and a failure there can't be hidden
# by a later push that doesn't touch those files.
touches_wide_paths() {
  local from=$1 to=$2 out count
  [[ -n "$from" && ! "$from" =~ ^0+$ && -n "$to" ]] || return 1
  out=$(gh api "repos/$REPO/compare/$from...$to" \
          --jq "$FILES_JQ") || return 1
  count=$(sed -n 2p <<< "$out")
  [[ "$count" =~ ^[0-9]+$ ]] || return 1
  # GitHub lists at most 300 files: with more, assume it does.
  [[ "$count" -lt 300 ]] || return 0
  # No pipe: grep -q stops at the first match, and under pipefail the
  # writer's SIGPIPE would turn that match into a miss.
  grep -Eq "${WIDE_PATHS:-^packaging/macos/}" <<< "$(sed -n '3,$p' <<< "$out")"
}

# Prints the newest commit of the pull request, before its head $2 and after
# its base $1, whose wide-tier checks ($WIDE_CHECKS, an extended regex for
# job names; by default the extra Macs) ran and all passed. Commits whose
# wide checks didn't run (skipped, or no checks at all) are passed over; the
# first one where they failed or were cancelled ends the search: none. Looks
# at 20 commits at most.
last_wide_pass() {
  local base=$1 head=$2 shas sha rows name concl ran bad n=0 re=${WIDE_CHECKS:-^macOS 15}
  [[ -n "$base" && -n "$head" ]] || return 1
  shas=$(gh api "repos/$REPO/compare/$base...$head" --jq '.commits[].sha') || return 1
  while IFS= read -r sha; do
    [[ -n "$sha" && "$sha" != "$head"* ]] || continue
    (( n++ < 20 )) || return 1
    rows=$(gh api "repos/$REPO/commits/$sha/check-runs?per_page=100" \
             --jq '.check_runs[] | [.name, (.conclusion // .status)] | @tsv') || return 1
    ran=0; bad=0
    while IFS=$'\t' read -r name concl; do
      [[ -n "$name" && "$name" =~ $re ]] || continue
      case "$concl" in
        success) ran=1 ;;
        skipped|neutral) ;;
        *) bad=1 ;;
      esac
    done <<< "$rows"
    (( bad )) && return 1
    if (( ran )); then echo "$sha"; return 0; fi
  done < <(tac <<< "$shas")
  return 1
}

case "${EVENT:-}" in
  workflow_dispatch)
    desktop=${WANT_DESKTOP:-true}
    wide=${WANT_WIDE:-false}
    [[ "$desktop" == true ]] || desktop=false
    [[ "$wide" == true ]] || wide=false
    [[ "$wide" == true ]] && desktop=true
    why="started by hand with desktop=$desktop, wide=$wide"
    ;;
  push)
    why="new commits on ${GITHUB_REF_NAME:-the branch}: Linux, Windows and one Mac"
    ;;
  pull_request)
    if [[ "${DRAFT:-false}" == true ]]; then
      desktop=false
      why="draft pull request: Linux only until it is marked ready for review"
    elif [[ "${ACTION:-}" == synchronize && -n "${BEFORE:-}" && ! "${BEFORE}" =~ ^0+$ ]] \
         && docs_only_since "$BEFORE" "${AFTER:-}" && desktop_passed "$BEFORE"; then
      desktop=false
      why="only documentation changed since ${BEFORE:0:7}, whose Windows and macOS checks passed"
    else
      why="pull request into ${BASE_REF:-?}: Linux, Windows and one Mac"
      if touches_wide_paths "${BASE_SHA:-}" "${AFTER:-}"; then
        if c=$(last_wide_pass "${BASE_SHA:-}" "${AFTER:-}") \
           && ! touches_wide_paths "$c" "${AFTER:-}"; then
          why="$why; files matching ${WIDE_PATHS:-^packaging/macos/} changed in this pull request, but not since ${c:0:7}, where the wide tier passed"
        else
          wide=true
          why="$why; files matching ${WIDE_PATHS:-^packaging/macos/} changed, so the wide tier too"
        fi
      fi
    fi
    ;;
  *)
    why="event ${EVENT:-?}: Linux, Windows and one Mac"
    ;;
esac
if [[ "${EVENT:-}" == push ]] && touches_wide_paths "${BEFORE:-}" "${AFTER:-}"; then
  wide=true
  why="$why; files matching ${WIDE_PATHS:-^packaging/macos/} changed, so the wide tier too"
fi

out=${GITHUB_OUTPUT:-/dev/stdout}
echo "desktop=$desktop" >> "$out"
echo "wide=$wide" >> "$out"

if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  {
    echo "### Checks planned for this run"
    echo "- Linux build and tests: yes"
    echo "- Windows and one Mac (build, tests, installers): $desktop"
    echo "- Wide tier (in CI: the extra Macs): $wide"
    echo
    echo "Why: $why. To run more, use Run workflow in the Actions tab, on any branch."
  } >> "$GITHUB_STEP_SUMMARY"
fi
echo "desktop=$desktop wide=$wide ($why)"
