#!/usr/bin/env bash
# Gets the compiler cache that a pull request's own CI run shared, for the
# first run on main after that pull request merged.
#
#   bash scripts/ci/fetch-pr-ccache.sh DIR
#
# Why: GitHub's caches are scoped. A run on main reads only main's caches,
# never a pull request's, so the first run on main after a merge restored
# main's previous cache and compiled again everything the pull request
# changed, though the pull request's own runs had just compiled the same
# tree (17 December 2026: a 70 s build instead of 5 s after #527, 38 s
# instead of 16 s after #528). Artifacts have no such scope: each run of a
# pull request from this repository puts the compiler cache entries that
# its build used in an artifact, ccache-pr-<number> (the workflow's "Share
# this build's compiler cache" steps).
#
# This script finds the pull request that GITHUB_SHA came from (its merge
# commit, or its head for a run started by hand on its branch), downloads
# that pull request's newest such artifact into DIR, and has the build read
# it as ccache's remote storage, read-only (CCACHE_REMOTE_STORAGE, through
# GITHUB_ENV). ccache then looks in main's restored cache first and in DIR
# only for what it lacks, copying each hit into the local cache, which the
# job saves as before. ccache checks every entry against the compiler and
# the preprocessed source, as for its own cache, so an entry that doesn't
# fit is a miss, never a wrong object.
#
# Only artifacts made by a run of this repository's own branches count:
# a fork's pull request runs with no access to share, and its artifacts,
# if any, are skipped.
#
# Never fails the job: without a pull request, an artifact or the network,
# the build runs on main's cache alone, as before. Needs GH_TOKEN with
# actions: read and pull-requests: read, GITHUB_REPOSITORY, GITHUB_SHA,
# GITHUB_ENV (all set on a GitHub runner).
set -u

dest=${1:?usage: fetch-pr-ccache.sh DIR}
repo=$GITHUB_REPOSITORY
sha=$GITHUB_SHA

note() { echo "No pull request compiler cache: $*; the build uses main's cache alone."; }

# The pull request this commit came from: merged with this commit as its
# merge commit (a squash or merge on main), or open with it as its head.
pr=$(timeout 20 gh api "repos/$repo/commits/$sha/pulls" --jq "
  [ .[] | select(.head.repo.full_name == \"$repo\")
        | select((.merged_at != null and .merge_commit_sha == \"$sha\")
                 or .head.sha == \"$sha\") ][0].number // empty") || {
  note "could not ask GitHub which pull request $sha came from"; exit 0; }
[ -n "$pr" ] || { note "$sha came from no pull request of this repository"; exit 0; }

# Its newest unexpired artifact, from a run of this repository's own branch.
read -r id run head < <(timeout 20 gh api \
  "repos/$repo/actions/artifacts?name=ccache-pr-$pr&per_page=20" --jq '
  [ .artifacts[] | select(.expired == false
        and .workflow_run.head_repository_id == .workflow_run.repository_id) ]
  | sort_by(.created_at) | last // empty
  | "\(.id) \(.workflow_run.id) \(.workflow_run.head_sha)"') || true
[ -n "${id:-}" ] || { note "pull request #$pr shared none (or it expired)"; exit 0; }

zip="${RUNNER_TEMP:-/tmp}/ccache-pr-$pr.zip"
start=$(date +%s)
if ! timeout 60 gh api "repos/$repo/actions/artifacts/$id/zip" > "$zip"; then
  note "the download of pull request #$pr's artifact failed"; exit 0
fi
rm -rf "$dest" && mkdir -p "$dest"
if ! unzip -q "$zip" -d "$dest"; then
  rm -rf "$dest"; note "pull request #$pr's artifact did not unpack"; exit 0
fi
rm -f "$zip"
echo "Pull request #$pr's compiler cache (run $run, its head ${head:0:7}):" \
  "$(find "$dest" -type f | wc -l) files, $(du -sm "$dest" | cut -f1) MB," \
  "in $(( $(date +%s) - start )) s. The build reads it where main's cache misses."
echo "CCACHE_REMOTE_STORAGE=file:$dest|read-only" >> "$GITHUB_ENV"
