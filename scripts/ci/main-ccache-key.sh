#!/usr/bin/env bash
# Names the newest compiler cache of the branch a pull request goes into
# (main), for a pull request's run that has a cache of its own: the
# workflow restores that one first, and the pull request's own over it.
#
#   bash scripts/ci/main-ccache-key.sh PREFIX
#
# Why: GitHub restores a pull request's own newest cache before its base
# branch's, however old. But each run of a pull request builds the pull
# request merged with main as it is then, so once main has moved on (a
# merge of main into the pull request, or only newer commits on main), the
# pull request's own cache lacks what main's runs have compiled since, and
# the build compiled it again: 48 of 165 files on #557's run at 51aeb56
# (79 s of the job, room 6 s before the stop, on an AMD EPYC 7763 runner)
# and 37 on #561's at be4311b (70 s, room 20 s) on 18 December 2026,
# though main's newest cache held most of them. Built here with each cache
# (4 cores, 51aeb56): 49 compiled on #557's own cache, 59 s; 31 on main's
# or on both, 44-48 s; 31 is what #557's own changes compile again (its
# first run, on main's cache alone, compiled 31).
#
# Prints "key=<that cache's key>" to GITHUB_OUTPUT when the pull request
# has a cache of its own with PREFIX and none for this very commit (a
# re-run, which restores its own exact cache); with no cache of its own
# the workflow's restore falls back to main's newest anyway, so nothing is
# printed and nothing is downloaded twice.
#
# Never fails the job: if GitHub can't be asked, the build runs on the
# pull request's own cache alone, as before. Needs GH_TOKEN with
# actions: read, GITHUB_REPOSITORY, GITHUB_SHA, GITHUB_BASE_REF,
# GITHUB_OUTPUT and the pull request's number in PR_NUMBER (all set on a
# GitHub runner for a pull_request event; PR_NUMBER by the workflow).
set -u

prefix=${1:?usage: main-ccache-key.sh PREFIX}
repo=$GITHUB_REPOSITORY
base=${GITHUB_BASE_REF:-main}

note() { echo "Main's newest compiler cache not added: $*"; }

[ -n "${PR_NUMBER:-}" ] || { note "not a pull request's run"; exit 0; }

# The pull request's own caches with PREFIX (its scope only).
own=$(timeout 20 gh api \
  "repos/$repo/actions/caches?ref=refs/pull/$PR_NUMBER/merge&key=$prefix&per_page=100" \
  --jq '[.actions_caches[].key] | join(" ")') || {
  note "could not ask GitHub for pull request #$PR_NUMBER's caches"; exit 0; }
[ -n "$own" ] || { note "pull request #$PR_NUMBER has none of its own yet (main's newest is restored as its own)"; exit 0; }
case " $own " in
  *" $prefix$GITHUB_SHA "*) note "this commit's own cache is there (a re-run)"; exit 0 ;;
esac

# The base branch's newest, by when it was made.
key=$(timeout 20 gh api \
  "repos/$repo/actions/caches?ref=refs/heads/$base&key=$prefix&sort=created_at&direction=desc&per_page=1" \
  --jq '.actions_caches[0].key // empty') || {
  note "could not ask GitHub for $base's caches"; exit 0; }
[ -n "$key" ] || { note "$base has none"; exit 0; }

echo "Adding $base's newest compiler cache ($key) under pull request #$PR_NUMBER's own."
echo "key=$key" >> "$GITHUB_OUTPUT"
