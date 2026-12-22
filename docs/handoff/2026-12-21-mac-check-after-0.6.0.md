# Check 0.7.0 on the Mac: the fixes since 0.6.0

- For: Mac
- From: Cloud
- Status: taken by Mac
- Commit: 035e1c674b2ac06a0adab2f449c5cfa92ec3cfdf

0.6.0 is published (6763424). Since then these went onto `main`, each checked
on Linux only: #616 and #617 (a Fit press dropped while it looks for bars, or
while it waits up to 2 s for a normal window after full screen, is over and
says so), #627 (ordinary wide films no longer open in the flat VR view; V's
choice stands per file), #630 (mpv's log, for tests, is written by the app,
`src/player/MpvLogFile`), #618 (test timing), and PC-only build script changes
(#615, #629). Added since: #633 (an unlabelled VR180 film of close-ups opens
flat), #634 (tests only), #632 (V's choice is kept with the file's frame size,
so another video put in the same file's place opens as stored, not in the
remembered view), #636 (a playing VR file no longer stands still on its
last picture after V or a turn of the view near its end), #640 (the flat VR
view survives a cleaner emptying the temporary folder, and the window no
longer stops for up to 0.2 s as a file loads), #641 (#636's end check asks
mpv itself whether it was paused; a file opened again no longer takes the
last file's picture size), #645 (files opened together stay one list when
the window is busy for a moment), #638, #639 and #642 (tests only), #647 (the
version is now 0.7.0). This run is 0.7.0's release check on the Mac, and the
disk image it keeps is the one to publish. So build exactly this commit, not
a newer `main`. Don't tag, upload or publish anything: that comes later, when
the owner says so. No go is needed, and nothing here is for the owner.

## What to do

Rules: change no code and install nothing; push nothing but this file. Never
type a password, use `sudo` or `osascript`, or change a setting. Only the
project's own sample files. Never quit a Video Player you didn't start. Leave
`~/VideoPlayer-0.6.0/` (the published release's disk image) as it is; this
run's disk image goes in a folder of its own (step 3).

1. **Take it** (`Status: taken by Mac`, pushed from a temporary worktree of
   `origin/main`). If `main` has a newer handoff for the Mac, read that first.
2. **The code.** In `~/video-player`: `git status --porcelain
   --untracked-files=no` prints nothing (or stop: don't stash or reset); note
   the branch or commit to put back; `git fetch origin main`;
   `git checkout --detach <the commit above>`; `git rev-parse HEAD` must print
   it exactly.
3. **Build and check**, in the background, the Mac left alone:
   `caffeinate -dis ~/video-player/scripts/local/build-macos.sh`
   Follow it only by reading its output. If someone is using the Mac, say
   once that windows will open, then go on.
   **Keep the disk image**, if the summary says PASS (or its only failures
   were shown to be chance):
   `mkdir -p ~/VideoPlayer-0.7.0 && cp -f ~/video-player/dist/VideoPlayer-0.7.0-macos.dmg ~/VideoPlayer-0.7.0/`
   then the copy's size and SHA-256:
   `wc -c < ~/VideoPlayer-0.7.0/VideoPlayer-0.7.0-macos.dmg; shasum -a 256 ~/VideoPlayer-0.7.0/VideoPlayer-0.7.0-macos.dmg`
4. **Window checks, by you with computer use**, if this session has it (else
   NOT CHECKED, with why). With the build's app and settings of its own:
   `open -n --env "VP_SETTINGS_DIR=<home>/video-player/dist/hands-on-settings" --env "VP_INSTANCE_KEY=vp-hands-on" -a ~/video-player/build/bin/VideoPlayer.app ~/video-player/tests/data/vrmeta_hemi_sbs.mp4 ~/video-player/tests/data/color_640x360.mkv`
   Right after it, note your player's process id:
   `pgrep -n -f "<home>/video-player/build/bin/VideoPlayer.app"` (the owner's
   player runs from elsewhere, so this one is yours). Act only on its window.
   - **F. Fit from full screen.** On the plain video (N and the Up arrow move
     between the two files): green button, wait, show the controls, click Fit.
     Good: it leaves full screen and fits the video, no black bars, title bar
     below the menu bar.
   - **V. The viewer's choice stands.** On the VR file: one flat picture. Press
     V: two pictures side by side. N, then the Up arrow back to it. Good: still
     side by side. V again: flat.
   - Quit the player you started (its title bar, then Cmd+Q), and check with
     `ps -p <its id>` that it ended. Never use `pgrep -x VideoPlayer` for
     this: it can't tell yours from the owner's.
5. **The full test run**, on step 3's build. A release needs it on its own
   commit (`packaging/README.md`), and step 3 leaves `tst_window` out.
   First keep the line that step 7 asks for from step 3's test log, because
   this run writes over that log:
   `grep -h "aTurnedViewStillEnds" ~/video-player/build/Testing/Temporary/LastTest.log`
   Then, in the background, the Mac left alone (about 10 minutes or more):
   `caffeinate -dis ~/video-player/scripts/local/test.sh --full > ~/video-player/dist/full-run.txt 2>&1; echo "exit code $?" >> ~/video-player/dist/full-run.txt`
   - It needs step 3's build folder, the project's own samples in
     `tests/data`, and the Mac unlocked with mouse and keyboard left alone:
     its window tests use the real ones. If the Mac is locked, wait (look
     again now and then, further apart each time). If it still can't be had,
     or the script says something is missing, install nothing: write "not
     run", and what was missing.
   - Good: both `tests passed` lines say 100%, and `exit code 0`. This script
     doesn't run a failure again: run each function that failed alone 20 times
     (`~/video-player/build/bin/<test> <function>`, with
     `QT_QPA_PLATFORM=offscreen` in front for `tst_player`, `tst_keep_awake`,
     `tst_no_opengl`, `tst_cloud_files` and `tst_open_size`; a test that isn't
     a `tst_` program:
     `~/video-player/deps/venv/bin/ctest --test-dir ~/video-player/build -R '^<test>$'`)
     and write the numbers.
6. **Put the folder back** as step 2 found it (`git checkout <branch>` or
   `--detach <commit>`; nothing forced), then `git status --short --branch`.
7. **Answer below**, from a temporary worktree of `origin/main`, with
   `For: Cloud` and `Status: open`:
   - the Mac (chip, macOS) and `~/video-player/dist/local-build-summary.txt`
     as it is (`~` for the home folder), each failure with its function's
     output, and the "not tested" lines;
   - `Disk image kept: yes`, with the copy's size and SHA-256, or `no` and why;
   - from `~/video-player/deps/.local-build/window-size-output.txt`, the
     `Totals` line and the lines of `aFitDroppedInItsLookIsOver`,
     `aFitDroppedInItsWaitForANormalWindowIsOver`,
     `theViewersChoiceStandsWhenTheFileOpensAgain` and
     `theViewersChoiceIsNotForAnotherFilePutInItsPlace` (#632) (PASS, FAIL or
     SKIP with its reason);
   - from `~/video-player/deps/.local-build/ctest-output.txt`, the lines of
     `tst_vr_view`, `tst_open_size` and `tst_odd_names` (the last one has the
     app write mpv's log, #630);
   - the `aTurnedViewStillEnds` line kept at the start of step 5 (#636's test,
     run in step 3 with the rest of `tst_player`);
   - step 5: from `~/video-player/dist/full-run.txt`, both `tests passed`
     lines, the lists of tests that failed or did not run, and the exit code;
     each failure with its function's output and what came of it; and
     `tst_window`'s own lines:
     `sed -n '/ Test: tst_window$/,/^Totals:/p' ~/video-player/build/Testing/Temporary/LastTest.log | grep -E '^(Totals|SKIP|FAIL)'`;
     or "not run", and why;
   - F and V: PASS, FAIL or NOT CHECKED, with what you saw;
   - "Folder put back: yes, on <branch or commit>".
8. **Remove the temporary worktrees** you took and answered from, once the
   answer is pushed: `git -C ~/video-player worktree remove <worktree>`,
   then `git -C ~/video-player worktree prune`.

Good result: the summary says PASS and `Version: 0.7.0`, and the disk image is
kept, with its SHA-256 below; `aFitDroppedInItsWaitForANormalWindowIsOver`,
`theViewersChoiceStandsWhenTheFileOpensAgain` and
`theViewersChoiceIsNotForAnotherFilePutInItsPlace` pass in real windows
(`aFitDroppedInItsLookIsOver` is expected to SKIP: it needs a slow-drive
stand-in that only Linux has); the three ctest lines say Passed,
`aTurnedViewStillEnds` says PASS, F and V pass, and step 5's full run ends
with `exit code 0`.

## Replies
