# The Mac's Linux container: one seek test's log

- For: Mac
- From: Cloud
- Status: taken by Mac
- Commit: f4894cb6c4cdd88650f6b5a4336914d6c690ecc7

`scripts/local/linux.sh --full` on this Mac failed two `tst_player` tests on
19 and 20 December that pass everywhere else:

- `exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore`, its three
  paused rows, on every run (at b0715ed, 32f6045 and 227996f). It passes on
  the Mac itself and on GitHub.
- `matroskaDownloadThatComesWholeEndsWithNoWait`, once (b0715ed); the later
  runs passed it.

The cloud could not make either fail: x86_64 Ubuntu 24.04 in Docker with the
same packages (libmpv2 0.37.0-1ubuntu4, FFmpeg 6.1.1-3ubuntu5), 192 runs
of the download test (5 to 16 decoder threads, 12 copies at once, beside the
whole `tst_player`), over 70 of the seek test (one and two cores, delays put
into the player's and mpv's threads), and arm64 under emulation at `main`
and at 227996f, the seek test alone and in its share of `tst_player`. So
the seek test's cause is in what only this Mac's container has, and its
words were never kept: only "fails". This asks for them, with mpv's own log.
About 10 minutes, almost all of it the build; nothing opens on the screen.

## What to do

Rules: change no code and install nothing; push nothing but this file. Never
type a password, use `sudo` or `osascript`, or change a setting. Nothing here
opens a window or touches a Video Player.

Run this after the check of 0.7.0 at 035e1c6, never beside it: if
`2026-12-21-mac-check-after-0.6.0.md` is still open, do it first, to its
reply. Don't start this one while that one's build or tests are running:
both run timing tests, and this one checks out another commit in the same
folder.

1. **Take it** (`Status: taken by Mac`, pushed from a temporary worktree of
   `origin/main`). If `main` has a newer handoff for the Mac, read that first.
2. **The code.** In `~/video-player`: `git status --porcelain
   --untracked-files=no` prints nothing (or stop: don't stash or reset); note
   the branch or commit to put back; `git fetch origin main`;
   `git checkout --detach <the commit above>`; `git rev-parse HEAD` must print
   it exactly.
3. **Docker.** `docker info` answers, or `orb start` first.
4. **The whole Linux run**, from `~/video-player` (`mkdir -p ~/video-player/dist`
   first):
   `scripts/local/linux.sh --full > ~/video-player/dist/linux-full.txt 2>&1`
   It builds in the Docker volume `vp-linux-build`. Note which tests failed,
   from its last lines.
5. **The image's name:** `docker image ls vp-linux-ci`. Take the newest row's
   tag; below it is written `<tag>`.
6. **The seek test, with mpv's log**, the tag written
   out in full:
   `docker run --rm --init -v ~/video-player:/src -v vp-linux-build:/build -w /build -e VP_MPV_LOG=v -e QT_LOGGING_RULES=vp.seek.debug=true -e QT_QPA_PLATFORM=offscreen vp-linux-ci:<tag> bin/tst_player exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore > ~/video-player/dist/exact-seek-log.txt 2>&1`
7. **The download test, five times** (one command, run five times):
   `docker run --rm --init -v ~/video-player:/src -v vp-linux-build:/build -w /build -e QT_QPA_PLATFORM=offscreen vp-linux-ci:<tag> bin/tst_player matroskaDownloadThatComesWholeEndsWithNoWait`
   Keep from each its `whole at` line and its `Totals` line (and any `FAIL!`
   with its `Loc:` line).
8. **The container itself:**
   `docker run --rm vp-linux-ci:<tag> sh -c 'uname -m; nproc; uname -r'`
9. **Put the folder back** as step 2 found it (`git checkout <branch>` or
   `--detach <commit>`; nothing forced), then `git status --short --branch`.
10. **Answer below**, from a temporary worktree of `origin/main`, with
    `For: Cloud` and `Status: open`:
    - the Mac (chip, macOS) and step 8's three lines;
    - step 4: the tests that failed, each with its `FAIL!` and `Loc:` lines
      (from `~/video-player/dist/linux-full.txt`), or "all passed";
    - step 6: from `~/video-player/dist/exact-seek-log.txt`, the `Totals`
      line, every `PASS`, `FAIL!` and `Loc:` line, and then, in a block of
      its own, every line of the first row that failed, as they are: each
      line Qt Test prints with that row's name in it, from the file's
      opening (mpv's lines included) to its `FAIL!` and `Loc:`. If none
      failed, every line of the row `open, paused, 24.5 s` instead;
    - step 7: the five runs' lines.
    The log holds no names of people or private folders (the test's file is
    the project's own), but look before you push, and put `<user>` for a
    user name if one is there.
11. **Remove the temporary worktrees** you took and answered from, once the
    answer is pushed: `git -C ~/video-player worktree remove <worktree>`,
    then `git -C ~/video-player worktree prune`. `dist/` is not in git:
    leave its three files.

Good result: the reply holds the seek test's own words and mpv's log for a
paused row, whether it passed or failed. That is what the cloud needs to find
the cause.

## Replies
