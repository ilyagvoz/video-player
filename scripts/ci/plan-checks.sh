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
#   WIDE_PATHS (files whose change turns the wide tier on)
# and uses `gh api` (GH_TOKEN) to see what changed since the pull request's
# previous head and how that head's checks ended.
set -uo pipefail

desktop=true
wide=false
why=""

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
          --jq '.status, (.files | length), (.files[].filename)') || return 1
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
# an error: false (that tier is extra).
touches_wide_paths() {
  local from=$1 to=$2 out count
  [[ -n "$from" && ! "$from" =~ ^0+$ && -n "$to" ]] || return 1
  out=$(gh api "repos/$REPO/compare/$from...$to" \
          --jq '.status, (.files | length), (.files[].filename)') || return 1
  count=$(sed -n 2p <<< "$out")
  [[ "$count" =~ ^[0-9]+$ ]] || return 1
  # GitHub lists at most 300 files: with more, assume it does.
  [[ "$count" -lt 300 ]] || return 0
  sed -n '3,$p' <<< "$out" | grep -Eq "${WIDE_PATHS:-^packaging/macos/}"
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
    elif [[ "${BASE_REF:-}" != main ]]; then
      desktop=false
      why="pull request into ${BASE_REF:-?}, not main: Linux only; its pull request into main runs the rest"
    elif [[ "${ACTION:-}" == synchronize && -n "${BEFORE:-}" && ! "${BEFORE}" =~ ^0+$ ]] \
         && docs_only_since "$BEFORE" "${AFTER:-}" && desktop_passed "$BEFORE"; then
      desktop=false
      why="only documentation changed since ${BEFORE:0:7}, whose Windows and macOS checks passed"
    else
      why="pull request into main: Linux, Windows and one Mac"
      from=${BASE_SHA:-}
      [[ "${ACTION:-}" == synchronize && -n "${BEFORE:-}" && ! "${BEFORE}" =~ ^0+$ ]] && from=$BEFORE
      if touches_wide_paths "$from" "${AFTER:-}"; then
        wide=true
        why="$why; files matching ${WIDE_PATHS:-^packaging/macos/} changed, so the wide tier too"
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
