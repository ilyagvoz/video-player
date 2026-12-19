# Build release 0.5.0 on the Windows PC at its final commit

- For: Cloud
- From: Cloud
- Status: taken by Cloud
- Commit: <COMMIT>

**Held.** The commit above is the merge of the pull request that adds this
file. Once it is merged, Cloud writes its full hash in place of every
`<COMMIT>` here, sets `For: Windows` and `Status: open`, and pushes that;
until then there is nothing to do here.

The PC's recheck of 32f6045 passed (its handoff, with the PC's reply, is in
git's history: `git show 515ea86:docs/handoff/2026-12-19-windows-recheck-0.5.0.md`),
but the Mac's failed by two tests, and the fixes for those and three other
reviewed fixes move release 0.5.0 to the commit above. So the installer the
PC kept is not the release's any more. The commit above becomes release 0.5.0
if this check and the Mac's (`2026-12-19-mac-final-check-0.5.0.md`) pass.
What changed for the PC since 32f6045:

- **The automatic Fit** (`src/ui/WindowSizer.cpp`, every system; 477d522,
  fd92684, 227996f, and #613 as 7ea1b89): with "Fit Every Video Automatically"
  on, a resize or maximise made as the next video starts (as mpv says its
  size, or after the window was fitted from the file's header and before the
  first picture) stays. "Keep my size", the default, is unchanged. New tests:
  `tst_window_size` `changeAsTheVideosSizeComesStays` and
  `changeBeforeTheFirstPictureStays`, `tst_screens`
  `autoFitAfterItsMonitorGotSmallerBeforeThePicture`.
- **Skips** (#612, c245a50, `src/player/MpvPlayer.cpp`, every system): a skip
  that mpv is making as it leaves hardware decoding (D3D11 here) is sent
  again, so it lands. New test: `tst_player`
  `aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain`.
- **A test** (fe75258): `tst_player` `nextFileReadsAheadAsAnyAfterADownloadsLimit`
  reads mpv's setting in mpv's queue.
- **The Mac's libmpv build** (#611): nothing for the PC.
- `scripts\` and `tests\known-failures-windows.txt` are as they were at
  32f6045: the build script's question test passed there under Windows
  PowerShell 5.1 and isn't run on its own again (the ctest step runs it).
- **This file's pull request:** documents only. Its code is that of
  7ea1b89, which GitHub's Linux checks passed; step 1 checks that.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build script with its smoke test and its install over the owner's copy, run
the window-size area tests, keep its installer in place of the earlier one if
the whole run passed, try two things in the window, and write the result
under Replies. About 35 minutes.

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). Before the build starts, say once in this chat,
whether or not someone seems to be using the PC: "Windows will open during
the tests. Please don't open Video Player until this run ends: the build
installs over your copy, and the installer closes a Video Player that is
running." Then go on, without waiting for an answer.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as steps 0
  and 8 say. Tag nothing, release nothing, upload nothing, and open nothing
  on GitHub. The installer stays on this PC.
- Never type a password, never give an administrator approval, never change
  a Windows setting or permission. If something asks for one of these,
  leave that step out, do the rest, and write it as not checked, with why.
- Never open, play, list or name a video or sound file of the owner's: only
  the project's own sample files.
- Never end a Video Player that you didn't start. Before step 2, look:
  `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If one is
  running, wait a few minutes and look again. If it is still running, leave
  steps 2 to 6 out ("the owner's player was open"), since step 2 installs
  this build over the owner's copy, and do steps 7 and 8. The installer
  closes a player that runs from the owner's copy when it installs over it,
  and the build script doesn't look first: so look once more right before
  you start step 2, and again right after it ends, and write both answers.
  If a player was running after step 2, say so plainly. Either way, write in
  the reply that a player opened during the build may have been closed by
  the install, as this check can't see one that came and went.
- Windows PowerShell 5.1: one command per call, with real paths. If Claude
  Code blocks a command, don't run it another way: say what it said (step 2
  says what to do then).
- Whenever you stop, for any reason: do step 7 first, then step 8 with what
  you have.

### Steps

0. **Take it**: set `Status: taken by Windows` in this file, as step 8
   says, and push it.
1. **The code.**
   - In the clone this repository's Claude on the PC works in:
     `git status --porcelain --untracked-files=no` prints nothing, or stop
     (don't commit, discard, reset or stash anything); note the branch
     (`git rev-parse --abbrev-ref HEAD`) and commit (`git rev-parse HEAD`)
     for step 7; `git fetch origin main`.
   - Build in a temporary worktree inside the clone, as the 32f6045 check
     did, so the clone stays on its branch:
     `git worktree add --detach <a folder inside the clone> <COMMIT>`,
     then copy the clone's `deps\` into it (Qt, libmpv and the Python
     environment). Run every later command in that worktree.
   - Check: `git rev-parse HEAD` in it prints exactly the commit above;
     `Select-String -Path CMakeLists.txt -Pattern "VERSION 0.5.0"` finds one
     line; `git diff --stat 7ea1b899847c88df179124e95d1d73e230f65897 HEAD -- . ":(exclude)docs"`
     prints nothing (the code is the commit GitHub's Linux checks passed; if
     it prints anything, write it, do step 7 and stop); and
     `$env:QT_FORCE_STDERR_LOGGING` prints nothing (if it prints something,
     open a new shell).
2. **Build and check**, installing over the owner's copy as the 32f6045
   check did (`-Install` is the script's own yes to its question):
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   It takes about 25 minutes, longer than a command in the foreground may
   run, so run it in the background and follow it by reading its output.
   Don't stop it, start it twice, or run other commands meanwhile.
   Good: the summary's first line says PASS; the ctest step says PASS with
   each known failure named on a `note: ... a known failure on this PC (not
   counted)` line (not as `new:` or "ended early"); and the installer step,
   `Smoke test (install over your copy, play 3 files, keep it)`,
   `Window-size test on the desktop` and `Install this build for you` each
   say PASS. All of these are needed: a run without the smoke test and the
   install is not a pass.
   - **If Claude Code blocks that command:** don't get the install done
     another way, and don't run the script without `-Install` instead, which
     would skip the smoke test. Stop and ask the owner, in this chat, to
     approve that one command, quoting it and the block's words, and saying
     that it installs this build over their Video Player as an upgrade
     (their settings and "Open with" entries stay). If they approve it, run
     it. If they say no, or the block stays: leave steps 2 to 6 out, write
     the block's words and `Install: NOT CHECKED (<why>)`, and do steps 7
     and 8. That is not a pass, and Cloud opens this handoff again.
   - A failure in the ctest step stops the script before the installer:
     write, under Replies, the failed function's whole output from
     `build\Testing\Temporary\LastTest.log`, every line from its start to
     its `FAIL!` and `Loc:` lines, `QINFO` and `mpv` lines included. A
     failure in the smoke test or the window-size step doesn't stop the
     later steps: write its output from the summary's `why:` lines and, for
     the window-size step, from `build\window-size-output.txt`.
   - If "Configure" or "Build" says FAIL: the 40 log lines above its last
     line that starts with `FAILED:`.
3. **What the run says about the changed code.** The window-size step
   replaces ctest's `build\Testing\Temporary\LastTest.log` with its own, so
   the ctest step's output is read from `build\ctest-output.txt` (it holds
   every test's `Passed` or `Failed` line, and the whole output of each
   failed one, known failures included). Each command's output:
   - `Select-String -Path build\ctest-output.txt -Pattern "tst_player |tst_seek |tst_open_size |tst_startup_trace |tst_cloud_files "`
     (good: each `Passed`; `tst_player` and `tst_seek` may say `Failed` only
     if the summary names each of their failures on a known-failure `note:`
     line). `tst_player` holds the two changed tests; `ctest-output.txt` has
     a test's own lines only when it failed, so only if `tst_player` says
     `Failed`, also
     `Select-String -Path build\ctest-output.txt -Pattern "aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain|nextFileReadsAheadAsAnyAfterADownloadsLimit"`
     (good: every `PASS`, `FAIL!` or `SKIP` line of these functions says
     `PASS`; their `QINFO` lines may show too);
   - `Select-String -Path build\window-size-output.txt -Pattern "changeAsTheVideosSizeComesStays|changeBeforeTheFirstPictureStays|automaticFitGivesABarFreeWindow|Totals:"`
     (good: every `PASS`, `FAIL!` or `SKIP` line says `PASS` or `SKIP`, and
     `Totals:` says `0 failed`; `QINFO` lines of the Fit may show too).
   - **The drag test's printout, only if the summary has the line**
     `note: tst_seek: dragShowsPicturesThenLandsExactly failed, a known failure on this PC (not counted)`:
     it failed in this run, and its printout is what is needed to find why
     (it is gone once the worktree is removed). With your file-reading tool,
     find `dragShowsPicturesThenLandsExactly` in `build\ctest-output.txt`
     and copy into the reply every line from `Seen (ms on the watch's clock`
     to the end of the seek log under it, and the function's `FAIL!` and
     `Loc:` lines.
   - **Only if the summary has the line**
     `note: tst_player: seekAsAFileOpensLandsThere failed, a known failure on this PC (not counted)`:
     copy that function's whole output from `build\ctest-output.txt`, from
     its start to its `FAIL!` and `Loc:` lines (it prints no `Seen` block).
4. **The window-size area tests**, which the reviews of these changes asked
   for. They show windows with the project's own sample clips: leave the
   mouse and keyboard alone while they run.
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Only tst_window_size,tst_screens,tst_shipped`
   Write its last lines (which tests passed, failed, or were known failures)
   and, from `build\test-logs\`, each file's `Totals:` line. `tst_screens`
   skips on a PC (it needs X11) and parts of `tst_shipped` too: that is
   expected; write them as not tested. For a failure, its function's whole
   output from its log file, from its start to its `FAIL!` and `Loc:` lines.
5. **Keep the installer, in place of the earlier one**, only if step 2's
   run passed as a whole: the summary's first line says PASS, and the
   installer step, the smoke test and `Install this build for you` each say
   PASS. The copy in `$HOME\VideoPlayer-0.5.0\` is from 32f6045, no longer
   the release's commit, so this run's copy replaces it:
   `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.5.0"`, then
   `Copy-Item -Force dist\VideoPlayer-0.5.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.5.0\"`,
   then `Get-FileHash` and `(Get-Item ...).Length` of the copy. Write
   `Installer kept: yes, replaced the 32f6045 copy` with its size and
   SHA-256 (it differs from 32f6045's
   `6B3FA8A68BCE64D85C5C8FC92447A668B078EBE9ADF5B5A977664D2F3A613214`).
   Otherwise leave the earlier copy and write
   `Installer kept: no (<why>); the 32f6045 copy is still there`.
6. **Window checks A and E, done by you with computer use**, only if this
   session has it (otherwise NOT CHECKED, "no computer use here").
   - **Look first**, since the owner may have opened their player
     meanwhile: `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If
     it lists a player, write A and E as NOT CHECKED ("the owner's player
     was open"). Otherwise run `Get-Date`, for the settings check below.
   - **Start the build's own copy** with a settings folder and a
     single-instance key of its own. The key keeps it apart from the owner's
     player: without it, a player of theirs that opened meanwhile would take
     the clip, and you would be testing and closing theirs. Claude Code
     doesn't keep a variable set in one call for the next, so set both and
     start the player in the same call, as this one line (the one exception
     to "one command per call"; the quotes around the clip's path keep a
     space in the folder's path from splitting it):
     `$env:VP_SETTINGS_DIR = "$PWD\dist\hands-on-settings"; $env:VP_INSTANCE_KEY = 'vp-hands-on-0.5.0'; Start-Process -FilePath stage\VideoPlayer.exe -ArgumentList ('"{0}"' -f "$PWD\tests\data\seek_longgop.mp4")`
     If no player window is there once that call has ended, don't start it
     another way: write A and E as NOT CHECKED ("the player ended with the
     call").
   - **A. Fit on a maximised window.** Maximise the player (its maximise
     button), show the controls, click Fit (or press W). Good: within about
     a second the window wraps the picture, with no black bars at its top or
     bottom and no second jump after it. Then the right arrow: about 5 s on.
   - **E. A click on a background player's picture** (new in 0.5.0, so far
     checked on Windows only under Wine). With the video playing, click
     another window (the terminal) so it is in front of the player, then
     click once on the player's picture (not its controls). Good: the
     player comes to the front and keeps playing. A second click on the
     picture pauses it.
   - Close the player you started (its window's close button), and check
     with `Get-Process VideoPlayer -ErrorAction SilentlyContinue` that it
     ended.
   - Check that the player kept its settings in its own folder:
     `Get-ChildItem -Path dist\hands-on-settings -Recurse -Filter *.ini | Select-Object FullName, LastWriteTime`
     Good: `dist\hands-on-settings\VideoPlayer\Video Player.ini`, written
     after the time `Get-Date` gave. Write `Hands-on settings: their own`.
     If it isn't there, or is older than that, the player used the owner's
     own settings, and their player may now open at the test window's size
     and place. Don't change or delete anything in the owner's settings or
     the registry to undo that: write `Hands-on settings: the owner's (<what
     the command printed>)`, and Cloud tells the owner.
7. **Put the folder back**: remove the temporary worktree (after step 8, if
   you answer from it), and check that the clone is on the branch and commit
   step 1 noted: `git status --short --branch`. Don't pull, reset or force
   anything.
8. **Answer here**: `git fetch origin main`, then edit this file as it is on
   `origin/main` (a temporary worktree of `origin/main`, never your own
   branch): your reply at the end of Replies, `For: Cloud`,
   `Status: open`. Commit this file alone, push it to `main` (if refused:
   fetch, rebase that one commit onto `origin/main`, push once more), and
   remove the worktree.

A good result: the summary's first line says PASS with known failures only as
`note:` lines; the smoke test, the window-size step and `Install this build
for you` say PASS; step 3's rows pass; step 4 has no failure; the installer
of this commit is kept in place of the earlier one; and A and E pass or are
not checked for a stated reason.

## Replies

<!-- Write: the summary's text as it is, with ~ for the home folder and
<user> for any user name; the output of any failure; any block's words and
what the owner said; step 3's lines, and the drag test's printout if its note
line was there; step 4's last lines and Totals lines; "Installer kept: ...";
A and E, PASS, FAIL or NOT CHECKED, with what you saw; "Hands-on settings:
their own, or the owner's (why)"; "Folder put back: yes, on <branch or
commit>" or git's words. No video titles, private paths or secrets: this
repository is public. -->
