# Build release 0.5.0 on the Windows PC at its final commit

- For: Cloud
- From: Cloud
- Status: open
- Commit: 84ede878a42700ddcd441e30ba86e770af26d0b3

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
     `git worktree add --detach <a folder inside the clone> 84ede878a42700ddcd441e30ba86e770af26d0b3`,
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

### Windows, 2026-12-20

**The run passes at 84ede87; window checks A and E are NOT CHECKED**, because
the request for access to the player's window got no answer in time (nobody
seemed to be at the PC; it was not declined). Built in a temporary worktree of
the clone. Step 1's checks held: the commit is exact, `VERSION 0.5.0` is one
line, the diff to 7ea1b89 outside `docs` is empty, and
`QT_FORCE_STDERR_LOGGING` was not set.

**The owner's player around step 2.** The first look, at 15:42:14, found the
owner's own player open. I left it alone, and at 15:42:43 it was
gone, not ended by me. The look right before step 2 (15:42:47): none running. The
look right after it (16:03:08): none running. A player opened during the build
may have been closed by the install: this check can't see one that came and
went.

**Step 2, the summary** (the command was not blocked):

```
Video Player local build: PASS
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 84ede87 Handoffs: the final 0.5.0 checks for the PC and the Mac (held); 0.5.0's release notes (#614)
Version: 0.5.0
Date: 2026-12-20 16:03

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (0 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (4 s)
Configure (CMake)                                           PASS (5 s)
Build                                                       PASS (50 s)
Tests (ctest)                                               PASS (962 s)
    not tested: tst_window: the whole test (left out on a PC: it needs the keyboard's focus; Linux CI runs it)
    not tested: tst_big_folder: theAppsOwnThreadsStarvingTheReaderCount (a thread's waits for a CPU are told apart on Linux only)
    not tested: tst_big_folder: theStallReportNamesWhatTheWindowWaitedIn (the calls a thread waits in are told on Linux only)
    not tested: tst_big_folder: aFilmOnASlowNetworkDriveDoesNotHoldTheWindow, aFileThatFailsOnASlowNetworkDriveDoesNotHoldTheWindow (3 rows), theLastFileFailingOnASlowNetworkDriveSaysSoOnScreen (2 rows), aFileSlowToStartDoesNotShowTheOneBeforeOnScreen (2 rows), aFileSlowToStartAfterAStopDoesNotShowTh...
    not tested: tst_player: headerIsNotReadOnTheWindowsThread (2 rows), closingDoesNotWaitForAStalledWavCheck, aStalledFileDoesNotHoldTheNext (needs a FIFO, a file whose opening waits)
    not tested: tst_player: seekThatCantBeMadeEnds (reads the file through a POSIX pipe (fd://))
    not tested: tst_player: aPipeNamedLikeASongIsNotCounted (Windows has no pipes among the files)
    not tested: tst_screens: the whole test (needs X11 (RandR monitors), here: windows)
    not tested: tst_shipped: freshInstallKeepsTheWindowSize, everyVideoFitsWithAutomaticFitOn, keptSizeWithAutomaticFitOff (Needs X11 (libxcb) to see the window from outside)
    not tested: local_build_failure_causes: a part (the Mac script's runs (Windows))
    not tested: generate_clips_stuck_ffmpeg: a part (the FFmpeg stand-ins are POSIX shell scripts; nothing checked on this system)
    not tested: tst_access: commandQuestionMarkOpensTheKeyList (macOS only: elsewhere no system key is in the way (tst_window presses the list's key))
    not tested: tst_access: barStaysWhileTheKeyboardIsOnIt (the keyboard's checks passed; that Tab brings faded controls back was not tested: it needs the pointer moved off the bar, which a test does only on Linux (X11))
    not tested: local_build_not_tested: a part (the Mac script's runs (Windows))
    not tested: local_build_not_tested_pc: a part (the comparison with the Mac's awk (Windows))
    not tested: tst_open_size: headerSizeIsMpvs (14 rows) (only macOS reads an MP4 or QuickTime file's size from its header (AVFoundation))
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
    note: tst_player: seekAsAFileOpensLandsThere failed, a known failure on this PC (not counted)
    note: tst_seek: dragShowsPicturesThenLandsExactly failed, a known failure on this PC (not counted)
    note: tst_hdr_colour: naturalColour failed, a known failure on this PC (not counted)
    note: tst_hdr_colour: naturalColourFromFileToFile failed, a known failure on this PC (not counted)
    note: tst_vanished_files: goneFolderIsSkippedInOneStep failed, a known failure on this PC (not counted)
    note: tst_vanished_files: stalledDriveDoesntHoldTheWindow failed, a known failure on this PC (not counted)
    note: tst_vanished_files: driveGoesWhileAFilePlays failed, a known failure on this PC (not counted)
    note: tst_vanished_files: listEditedWhileCheckWaits failed, a known failure on this PC (not counted)
    note: tst_vanished_files: oldAnswerIsLeftOut failed, a known failure on this PC (not counted)
Install into stage\ (Qt, libmpv, MSVC runtime)              PASS (1 s)
Make the installer (Inno Setup)                             PASS (33 s)
Smoke test (install over your copy, play 3 files, keep it)  PASS (17 s)
Window-size test on the desktop                             PASS (133 s)
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: fitOnAPhoneVideoKeepsVolumeInReach (This screen is wide enough for the slider beside a fitted phone video)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                      SKIPPED (FFmpeg not installed: winget install --id Gyan.FFmpeg --exact --source winget --disable-interactivity)
Format test (~100 clips)                                    SKIPPED (-SkipFormats)
Install this build for you                                  PASS (the smoke test installed it over your copy, in ~\AppData\Local\Programs\Video Player\)
Total time: 20 min
Full log: ~\video-player\work\final-050\dist\local-build-log.txt
```

**Step 3, the changed code.** From `build\ctest-output.txt`:

```
 2/44 Test  #1: tst_player .......................***Failed  542.29 sec
 3/44 Test #36: tst_seek .........................***Failed   43.39 sec
18/44 Test #13: tst_cloud_files ..................   Passed    6.80 sec
24/44 Test #14: tst_open_size ....................   Passed    2.44 sec
32/44 Test #11: tst_startup_trace ................   Passed    7.82 sec
```

`tst_player` (401 passed, 1 failed, 6 skipped) and `tst_seek` (12 passed, 1
failed) each failed by one function, both on known-failure `note:` lines. The
two changed tests of `tst_player`:

```
PASS   : TestPlayer::aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain(paused, by the cut)
PASS   : TestPlayer::aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain(playing)
PASS   : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited, then the next file)
PASS   : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts)
```

From `build\window-size-output.txt`, the result lines (the `QINFO` and `QWARN`
lines are left out):

```
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen)
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(2.39:1 film)
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(portrait phone video)
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(phone video, turned 270 degrees)
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(16:9 DVD with wide pixels)
35: PASS   : TestWindowSize::automaticFitGivesABarFreeWindow(tiny 16:9, enlarged)
35: PASS   : TestWindowSize::changeAsTheVideosSizeComesStays(resized)
35: PASS   : TestWindowSize::changeAsTheVideosSizeComesStays(maximised)
35: PASS   : TestWindowSize::changeBeforeTheFirstPictureStays(left alone)
35: PASS   : TestWindowSize::changeBeforeTheFirstPictureStays(resized)
35: PASS   : TestWindowSize::changeBeforeTheFirstPictureStays(maximised)
35: PASS   : TestWindowSize::changeBeforeTheFirstPictureStays(left alone, the header wrong)
35: PASS   : TestWindowSize::changeBeforeTheFirstPictureStays(resized, fitted already)
35: Totals: 106 passed, 0 failed, 32 skipped, 0 blacklisted, 132602ms
```

`seekAsAFileOpensLandsThere` failed (known). All that `ctest-output.txt` has of
it:

```
FAIL!  : TestPlayer::seekAsAFileOpensLandsThere() 'firstPicture && seekRuns' returned FALSE. ()
~\video-player\work\final-050\tests\tst_player.cpp(6119) : failure location
QINFO  : TestPlayer::seekAsAFileOpensLandsThere() mpv: stopped counting the length of seek_longgop.mp4: the player closed
```

`dragShowsPicturesThenLandsExactly` failed (known; it passed at 32f6045). This
time 65 pictures came (5 new), and it landed 0.50 s off, with 0.25 s allowed.
The last seek in its log is at 2860 ms (62.217 s, exact), before the let-go at
3393 ms, while the player says it was asked for 63.900 s and shows that. Its
printout, with the measuring line before it:

```
QINFO  : TestSeek::dragShowsPicturesThenLandsExactly() seek_longgop.mp4             | drag bar           | first 3 ms | worst -1 ms | settle -525 ms | pictures 65 (5 new) | max gap 525 ms | landed -0.50 s off | timeouts 0/93 | bar off 0.00 s
QINFO  : TestSeek::dragShowsPicturesThenLandsExactly() Seen (ms on the watch's clock; pressed or grabbed at 1591, let go at 3393):
  picture at 1594 ms: 0.000 s (mpv said the seek was done at 1594 ms)
  picture at 1613 ms: 0.000 s (mpv said the seek was done at 1613 ms)
  picture at 1633 ms: 0.000 s (mpv said the seek was done at 1633 ms)
  picture at 1653 ms: 0.000 s (mpv said the seek was done at 1653 ms)
  picture at 1672 ms: 0.000 s (mpv said the seek was done at 1672 ms)
  picture at 1693 ms: 0.000 s (mpv said the seek was done at 1693 ms)
  picture at 1712 ms: 0.000 s (mpv said the seek was done at 1713 ms)
  picture at 1733 ms: 0.000 s (mpv said the seek was done at 1733 ms)
  picture at 1752 ms: 0.000 s (mpv said the seek was done at 1752 ms)
  picture at 1771 ms: 20.000 s (mpv said the seek was done at 1771 ms)
  picture at 1791 ms: 20.000 s (mpv said the seek was done at 1791 ms)
  picture at 1810 ms: 20.000 s (mpv said the seek was done at 1811 ms)
  picture at 1845 ms: 20.000 s (mpv said the seek was done at 1846 ms)
  picture at 1849 ms: 20.000 s (mpv said the seek was done at 1849 ms)
  picture at 1870 ms: 20.000 s (mpv said the seek was done at 1870 ms)
  picture at 1891 ms: 20.000 s (mpv said the seek was done at 1891 ms)
  picture at 1910 ms: 20.000 s (mpv said the seek was done at 1910 ms)
  picture at 1931 ms: 20.000 s (mpv said the seek was done at 1931 ms)
  picture at 1952 ms: 20.000 s (mpv said the seek was done at 1952 ms)
  picture at 1971 ms: 20.000 s (mpv said the seek was done at 1971 ms)
  picture at 1990 ms: 20.000 s (mpv said the seek was done at 1990 ms)
  picture at 2009 ms: 20.000 s (mpv said the seek was done at 2010 ms)
  picture at 2028 ms: 20.000 s (mpv said the seek was done at 2029 ms)
  picture at 2049 ms: 20.000 s (mpv said the seek was done at 2049 ms)
  picture at 2068 ms: 20.000 s (mpv said the seek was done at 2068 ms)
  picture at 2090 ms: 20.000 s (mpv said the seek was done at 2090 ms)
  picture at 2109 ms: 20.000 s (mpv said the seek was done at 2109 ms)
  picture at 2128 ms: 20.000 s (mpv said the seek was done at 2128 ms)
  picture at 2148 ms: 20.000 s (mpv said the seek was done at 2148 ms)
  picture at 2168 ms: 20.000 s (mpv said the seek was done at 2168 ms)
  picture at 2187 ms: 20.000 s (mpv said the seek was done at 2188 ms)
  picture at 2208 ms: 20.000 s (mpv said the seek was done at 2208 ms)
  picture at 2249 ms: 20.000 s (mpv said the seek was done at 2250 ms)
  picture at 2265 ms: 20.000 s (mpv said the seek was done at 2265 ms)
  picture at 2270 ms: 20.000 s (mpv said the seek was done at 2270 ms)
  picture at 2291 ms: 40.000 s (mpv said the seek was done at 2291 ms)
  picture at 2311 ms: 40.000 s (mpv said the seek was done at 2311 ms)
  picture at 2332 ms: 40.000 s (mpv said the seek was done at 2332 ms)
  picture at 2374 ms: 40.000 s (mpv said the seek was done at 2375 ms)
  picture at 2388 ms: 40.000 s (mpv said the seek was done at 2389 ms)
  picture at 2396 ms: 40.000 s (mpv said the seek was done at 2396 ms)
  picture at 2415 ms: 40.000 s (mpv said the seek was done at 2415 ms)
  picture at 2435 ms: 40.000 s (mpv said the seek was done at 2435 ms)
  picture at 2466 ms: 40.000 s (mpv said the seek was done at 2466 ms)
  picture at 2474 ms: 40.000 s (mpv said the seek was done at 2474 ms)
  picture at 2493 ms: 40.000 s (mpv said the seek was done at 2493 ms)
  picture at 2512 ms: 40.000 s (mpv said the seek was done at 2512 ms)
  picture at 2532 ms: 40.000 s (mpv said the seek was done at 2532 ms)
  picture at 2552 ms: 40.000 s (mpv said the seek was done at 2552 ms)
  picture at 2571 ms: 40.000 s (mpv said the seek was done at 2571 ms)
  picture at 2591 ms: 40.000 s (mpv said the seek was done at 2591 ms)
  picture at 2611 ms: 40.000 s (mpv said the seek was done at 2611 ms)
  picture at 2631 ms: 40.000 s (mpv said the seek was done at 2631 ms)
  picture at 2651 ms: 40.000 s (mpv said the seek was done at 2651 ms)
  picture at 2672 ms: 40.000 s (mpv said the seek was done at 2672 ms)
  picture at 2691 ms: 40.000 s (mpv said the seek was done at 2691 ms)
  picture at 2711 ms: 40.000 s (mpv said the seek was done at 2711 ms)
  picture at 2731 ms: 40.000 s (mpv said the seek was done at 2731 ms)
  picture at 2752 ms: 40.000 s (mpv said the seek was done at 2753 ms)
  picture at 2772 ms: 40.000 s (mpv said the seek was done at 2772 ms)
  picture at 2790 ms: 40.000 s (mpv said the seek was done at 2790 ms)
  picture at 2809 ms: 60.000 s (mpv said the seek was done at 2810 ms)
  picture at 2829 ms: 60.000 s (mpv said the seek was done at 2829 ms)
  picture at 2849 ms: 60.000 s (mpv said the seek was done at 2849 ms)
  picture at 2868 ms: 62.300 s (mpv said the seek was done at 2868 ms)
  the watch: 65 playback-restarts; waiting for no frame; frames asked 102, answered 102; drawn in the native window (110 frames there)
  the player: not seeking, the last seek exact; shown 63.900 s, asked 63.900 s; the window active
  settling: from 3695 ms: the player's seeks done (none running, the last exact) at 3695 ms, then the last picture waited for until 4496 ms
  the player's seek log (vp.seek), from the press or grab:
    1591 ms [58233] asked: 13.696 s keyframe, from 13.000 s (picture at 13.000 s)
    1591 ms [58233] #2 sent: 13.696 s keyframe
    1592 ms [58234] #2 taken by mpv
    1592 ms [58234] #2 run by mpv
    1594 ms [58237] #2 done: target 13.696 s, picture at 0.000 s
    1610 ms [58253] asked: 14.478 s keyframe, from 13.696 s (picture at 0.000 s)
    1610 ms [58253] #3 sent: 14.478 s keyframe
    1610 ms [58253] #3 taken by mpv
    1610 ms [58253] #3 run by mpv
    1613 ms [58256] #3 done: target 14.478 s, picture at 0.000 s
    1629 ms [58272] asked: 15.261 s keyframe, from 14.478 s (picture at 0.000 s)
    1629 ms [58272] #4 sent: 15.261 s keyframe
    1630 ms [58272] #4 taken by mpv
    1630 ms [58272] #4 run by mpv
    1633 ms [58275] #4 done: target 15.261 s, picture at 0.000 s
    1649 ms [58292] asked: 16.043 s keyframe, from 15.261 s (picture at 0.000 s)
    1649 ms [58292] #5 sent: 16.043 s keyframe
    1650 ms [58293] #5 taken by mpv
    1650 ms [58293] #5 run by mpv
    1653 ms [58295] #5 done: target 16.043 s, picture at 0.000 s
    1669 ms [58311] asked: 16.826 s keyframe, from 16.043 s (picture at 0.000 s)
    1669 ms [58311] #6 sent: 16.826 s keyframe
    1669 ms [58311] #6 taken by mpv
    1669 ms [58311] #6 run by mpv
    1671 ms [58313] #6 done: target 16.826 s, picture at 0.000 s
    1689 ms [58331] asked: 17.609 s keyframe, from 16.826 s (picture at 0.000 s)
    1689 ms [58331] #7 sent: 17.609 s keyframe
    1689 ms [58332] #7 taken by mpv
    1689 ms [58332] #7 run by mpv
    1693 ms [58335] #7 done: target 17.609 s, picture at 0.000 s
    1708 ms [58351] asked: 18.391 s keyframe, from 17.609 s (picture at 0.000 s)
    1708 ms [58351] #8 sent: 18.391 s keyframe
    1709 ms [58352] #8 taken by mpv
    1709 ms [58352] #8 run by mpv
    1712 ms [58355] #8 done: target 18.391 s, picture at 0.000 s
    1729 ms [58371] asked: 19.174 s keyframe, from 18.391 s (picture at 0.000 s)
    1729 ms [58371] #9 sent: 19.174 s keyframe
    1730 ms [58372] #9 taken by mpv
    1730 ms [58372] #9 run by mpv
    1733 ms [58375] #9 done: target 19.174 s, picture at 0.000 s
    1748 ms [58391] asked: 19.957 s keyframe, from 19.174 s (picture at 0.000 s)
    1749 ms [58391] #10 sent: 19.957 s keyframe
    1749 ms [58391] #10 taken by mpv
    1749 ms [58391] #10 run by mpv
    1752 ms [58394] #10 done: target 19.957 s, picture at 0.000 s
    1768 ms [58410] asked: 20.609 s keyframe, from 19.957 s (picture at 0.000 s)
    1768 ms [58410] #11 sent: 20.609 s keyframe
    1768 ms [58411] #11 taken by mpv
    1768 ms [58411] #11 run by mpv
    1771 ms [58414] #11 done: target 20.609 s, picture at 20.000 s
    1787 ms [58430] asked: 21.391 s keyframe, from 20.609 s (picture at 20.000 s)
    1787 ms [58430] #12 sent: 21.391 s keyframe
    1788 ms [58430] #12 taken by mpv
    1788 ms [58430] #12 run by mpv
    1791 ms [58433] #12 done: target 21.391 s, picture at 20.000 s
    1807 ms [58449] asked: 22.174 s keyframe, from 21.391 s (picture at 20.000 s)
    1807 ms [58449] #13 sent: 22.174 s keyframe
    1807 ms [58449] #13 taken by mpv
    1807 ms [58449] #13 run by mpv
    1811 ms [58453] #13 done: target 22.174 s, picture at 20.000 s
    1826 ms [58469] asked: 22.957 s keyframe, from 22.174 s (picture at 20.000 s)
    1826 ms [58469] #14 sent: 22.957 s keyframe
    1827 ms [58470] #14 taken by mpv
    1827 ms [58470] #14 run by mpv
    1845 ms [58488] asked: 23.739 s keyframe, from 22.957 s (picture at 22.957 s), waits for the running keyframe seek
    1846 ms [58489] #14 done: target 23.739 s, picture at 20.000 s, the waiting seek goes next
    1846 ms [58489] #15 sent: 23.739 s keyframe
    1846 ms [58489] #15 taken by mpv
    1846 ms [58489] mpv's report of its time, 20.000 s, is from before the seek ended: it is at 23.739 s
    1846 ms [58489] #15 run by mpv
    1849 ms [58491] #15 done: target 23.739 s, picture at 20.000 s
    1866 ms [58508] asked: 24.522 s keyframe, from 23.739 s (picture at 20.000 s)
    1866 ms [58508] #16 sent: 24.522 s keyframe
    1867 ms [58509] #16 taken by mpv
    1867 ms [58509] #16 run by mpv
    1870 ms [58512] #16 done: target 24.522 s, picture at 20.000 s
    1887 ms [58530] asked: 25.304 s keyframe, from 24.522 s (picture at 20.000 s)
    1887 ms [58530] #17 sent: 25.304 s keyframe
    1889 ms [58531] #17 taken by mpv
    1889 ms [58531] #17 run by mpv
    1891 ms [58534] #17 done: target 25.304 s, picture at 20.000 s
    1907 ms [58550] asked: 26.087 s keyframe, from 25.304 s (picture at 20.000 s)
    1907 ms [58550] #18 sent: 26.087 s keyframe
    1908 ms [58550] #18 taken by mpv
    1908 ms [58550] #18 run by mpv
    1910 ms [58552] #18 done: target 26.087 s, picture at 20.000 s
    1927 ms [58570] asked: 26.870 s keyframe, from 26.087 s (picture at 20.000 s)
    1927 ms [58570] #19 sent: 26.870 s keyframe
    1928 ms [58570] #19 taken by mpv
    1928 ms [58570] #19 run by mpv
    1931 ms [58573] #19 done: target 26.870 s, picture at 20.000 s
    1948 ms [58590] asked: 27.522 s keyframe, from 26.870 s (picture at 20.000 s)
    1948 ms [58590] #20 sent: 27.522 s keyframe
    1948 ms [58591] #20 taken by mpv
    1948 ms [58591] #20 run by mpv
    1952 ms [58594] #20 done: target 27.522 s, picture at 20.000 s
    1968 ms [58611] asked: 28.304 s keyframe, from 27.522 s (picture at 20.000 s)
    1968 ms [58611] #21 sent: 28.304 s keyframe
    1969 ms [58611] #21 taken by mpv
    1969 ms [58611] #21 run by mpv
    1971 ms [58614] #21 done: target 28.304 s, picture at 20.000 s
    1987 ms [58630] asked: 29.087 s keyframe, from 28.304 s (picture at 20.000 s)
    1987 ms [58630] #22 sent: 29.087 s keyframe
    1988 ms [58630] #22 taken by mpv
    1988 ms [58630] #22 run by mpv
    1990 ms [58632] #22 done: target 29.087 s, picture at 20.000 s
    2006 ms [58649] asked: 29.870 s keyframe, from 29.087 s (picture at 20.000 s)
    2006 ms [58649] #23 sent: 29.870 s keyframe
    2007 ms [58649] #23 taken by mpv
    2007 ms [58649] #23 run by mpv
    2009 ms [58652] #23 done: target 29.870 s, picture at 20.000 s
    2025 ms [58668] asked: 30.652 s keyframe, from 29.870 s (picture at 20.000 s)
    2025 ms [58668] #24 sent: 30.652 s keyframe
    2026 ms [58668] #24 taken by mpv
    2026 ms [58668] #24 run by mpv
    2028 ms [58671] #24 done: target 30.652 s, picture at 20.000 s
    2045 ms [58688] asked: 31.435 s keyframe, from 30.652 s (picture at 20.000 s)
    2045 ms [58688] #25 sent: 31.435 s keyframe
    2046 ms [58689] #25 taken by mpv
    2046 ms [58689] #25 run by mpv
    2049 ms [58691] #25 done: target 31.435 s, picture at 20.000 s
    2065 ms [58707] asked: 32.217 s keyframe, from 31.435 s (picture at 20.000 s)
    2065 ms [58707] #26 sent: 32.217 s keyframe
    2065 ms [58707] #26 taken by mpv
    2065 ms [58707] #26 run by mpv
    2068 ms [58711] #26 done: target 32.217 s, picture at 20.000 s
    2084 ms [58727] asked: 33.000 s keyframe, from 32.217 s (picture at 20.000 s)
    2084 ms [58727] #27 sent: 33.000 s keyframe
    2085 ms [58728] #27 taken by mpv
    2085 ms [58728] #27 run by mpv
    2090 ms [58733] #27 done: target 33.000 s, picture at 20.000 s
    2105 ms [58748] asked: 33.783 s keyframe, from 33.000 s (picture at 20.000 s)
    2105 ms [58748] #28 sent: 33.783 s keyframe
    2106 ms [58748] #28 taken by mpv
    2106 ms [58748] #28 run by mpv
    2109 ms [58751] #28 done: target 33.783 s, picture at 20.000 s
    2125 ms [58768] asked: 34.435 s keyframe, from 33.783 s (picture at 20.000 s)
    2125 ms [58768] #29 sent: 34.435 s keyframe
    2126 ms [58768] #29 taken by mpv
    2126 ms [58768] #29 run by mpv
    2128 ms [58770] #29 done: target 34.435 s, picture at 20.000 s
    2145 ms [58787] asked: 35.217 s keyframe, from 34.435 s (picture at 20.000 s)
    2145 ms [58787] #30 sent: 35.217 s keyframe
    2145 ms [58787] #30 taken by mpv
    2145 ms [58787] #30 run by mpv
    2148 ms [58790] #30 done: target 35.217 s, picture at 20.000 s
    2164 ms [58807] asked: 36.000 s keyframe, from 35.217 s (picture at 20.000 s)
    2164 ms [58807] #31 sent: 36.000 s keyframe
    2165 ms [58807] #31 taken by mpv
    2165 ms [58807] #31 run by mpv
    2168 ms [58810] #31 done: target 36.000 s, picture at 20.000 s
    2184 ms [58827] asked: 36.783 s keyframe, from 36.000 s (picture at 20.000 s)
    2184 ms [58827] #32 sent: 36.783 s keyframe
    2185 ms [58828] #32 taken by mpv
    2185 ms [58828] #32 run by mpv
    2187 ms [58830] #32 done: target 36.783 s, picture at 20.000 s
    2204 ms [58847] asked: 37.565 s keyframe, from 36.783 s (picture at 20.000 s)
    2204 ms [58847] #33 sent: 37.565 s keyframe
    2205 ms [58847] #33 taken by mpv
    2205 ms [58847] #33 run by mpv
    2208 ms [58850] #33 done: target 37.565 s, picture at 20.000 s
    2224 ms [58867] asked: 38.348 s keyframe, from 37.565 s (picture at 20.000 s)
    2224 ms [58867] #34 sent: 38.348 s keyframe
    2225 ms [58867] #34 taken by mpv
    2225 ms [58867] #34 run by mpv
    2247 ms [58890] asked: 39.130 s keyframe, from 38.348 s (picture at 38.348 s), waits for the running keyframe seek
    2250 ms [58893] #34 done: target 39.130 s, picture at 20.000 s, the waiting seek goes next
    2250 ms [58893] #35 sent: 39.130 s keyframe
    2250 ms [58893] #35 taken by mpv
    2251 ms [58893] mpv's report of its time, 20.000 s, is from before the seek ended: it is at 39.130 s
    2251 ms [58893] #35 run by mpv
    2265 ms [58907] #35 done: target 39.130 s, picture at 20.000 s
    2267 ms [58910] asked: 39.913 s keyframe, from 39.130 s (picture at 20.000 s)
    2267 ms [58910] #36 sent: 39.913 s keyframe
    2268 ms [58910] #36 taken by mpv
    2268 ms [58910] #36 run by mpv
    2270 ms [58912] #36 done: target 39.913 s, picture at 20.000 s
    2287 ms [58930] asked: 40.696 s keyframe, from 39.913 s (picture at 20.000 s)
    2287 ms [58930] #37 sent: 40.696 s keyframe
    2288 ms [58931] #37 taken by mpv
    2288 ms [58931] #37 run by mpv
    2291 ms [58933] #37 done: target 40.696 s, picture at 40.000 s
    2307 ms [58950] asked: 41.478 s keyframe, from 40.696 s (picture at 40.000 s)
    2307 ms [58950] #38 sent: 41.478 s keyframe
    2308 ms [58951] #38 taken by mpv
    2308 ms [58951] #38 run by mpv
    2311 ms [58953] #38 done: target 41.478 s, picture at 40.000 s
    2327 ms [58970] asked: 42.130 s keyframe, from 41.478 s (picture at 40.000 s)
    2327 ms [58970] #39 sent: 42.130 s keyframe
    2328 ms [58970] #39 taken by mpv
    2328 ms [58970] #39 run by mpv
    2332 ms [58974] #39 done: target 42.130 s, picture at 40.000 s
    2347 ms [58990] asked: 42.913 s keyframe, from 42.130 s (picture at 40.000 s)
    2347 ms [58990] #40 sent: 42.913 s keyframe
    2348 ms [58990] #40 taken by mpv
    2348 ms [58990] #40 run by mpv
    2372 ms [59015] asked: 43.696 s keyframe, from 42.913 s (picture at 42.913 s), waits for the running keyframe seek
    2375 ms [59018] #40 done: target 43.696 s, picture at 40.000 s, the waiting seek goes next
    2375 ms [59018] #41 sent: 43.696 s keyframe
    2375 ms [59018] #41 taken by mpv
    2376 ms [59018] mpv's report of its time, 40.000 s, is from before the seek ended: it is at 43.696 s
    2376 ms [59018] #41 run by mpv
    2388 ms [59030] #41 done: target 43.696 s, picture at 40.000 s
    2393 ms [59035] asked: 44.478 s keyframe, from 43.696 s (picture at 40.000 s)
    2393 ms [59035] #42 sent: 44.478 s keyframe
    2393 ms [59035] #42 taken by mpv
    2393 ms [59035] #42 run by mpv
    2396 ms [59039] #42 done: target 44.478 s, picture at 40.000 s
    2411 ms [59054] asked: 45.261 s keyframe, from 44.478 s (picture at 40.000 s)
    2411 ms [59054] #43 sent: 45.261 s keyframe
    2412 ms [59054] #43 taken by mpv
    2412 ms [59054] #43 run by mpv
    2415 ms [59057] #43 done: target 45.261 s, picture at 40.000 s
    2431 ms [59074] asked: 46.043 s keyframe, from 45.261 s (picture at 40.000 s)
    2431 ms [59074] #44 sent: 46.043 s keyframe
    2432 ms [59075] #44 taken by mpv
    2432 ms [59075] #44 run by mpv
    2435 ms [59077] #44 done: target 46.043 s, picture at 40.000 s
    2451 ms [59094] asked: 46.826 s keyframe, from 46.043 s (picture at 40.000 s)
    2451 ms [59094] #45 sent: 46.826 s keyframe
    2452 ms [59094] #45 taken by mpv
    2452 ms [59094] #45 run by mpv
    2466 ms [59108] #45 done: target 46.826 s, picture at 40.000 s
    2470 ms [59113] asked: 47.609 s keyframe, from 46.826 s (picture at 40.000 s)
    2470 ms [59113] #46 sent: 47.609 s keyframe
    2471 ms [59114] #46 taken by mpv
    2471 ms [59114] #46 run by mpv
    2474 ms [59116] #46 done: target 47.609 s, picture at 40.000 s
    2489 ms [59132] asked: 48.391 s keyframe, from 47.609 s (picture at 40.000 s)
    2489 ms [59132] #47 sent: 48.391 s keyframe
    2490 ms [59133] #47 taken by mpv
    2490 ms [59133] #47 run by mpv
    2493 ms [59135] #47 done: target 48.391 s, picture at 40.000 s
    2508 ms [59151] asked: 49.043 s keyframe, from 48.391 s (picture at 40.000 s)
    2508 ms [59151] #48 sent: 49.043 s keyframe
    2509 ms [59151] #48 taken by mpv
    2509 ms [59151] #48 run by mpv
    2512 ms [59154] #48 done: target 49.043 s, picture at 40.000 s
    2529 ms [59172] asked: 49.826 s keyframe, from 49.043 s (picture at 40.000 s)
    2529 ms [59172] #49 sent: 49.826 s keyframe
    2530 ms [59172] #49 taken by mpv
    2530 ms [59172] #49 run by mpv
    2532 ms [59175] #49 done: target 49.826 s, picture at 40.000 s
    2549 ms [59191] asked: 50.609 s keyframe, from 49.826 s (picture at 40.000 s)
    2549 ms [59191] #50 sent: 50.609 s keyframe
    2550 ms [59192] #50 taken by mpv
    2550 ms [59192] #50 run by mpv
    2552 ms [59194] #50 done: target 50.609 s, picture at 40.000 s
    2568 ms [59211] asked: 51.391 s keyframe, from 50.609 s (picture at 40.000 s)
    2568 ms [59211] #51 sent: 51.391 s keyframe
    2569 ms [59211] #51 taken by mpv
    2569 ms [59211] #51 run by mpv
    2571 ms [59214] #51 done: target 51.391 s, picture at 40.000 s
    2587 ms [59230] asked: 52.174 s keyframe, from 51.391 s (picture at 40.000 s)
    2587 ms [59230] #52 sent: 52.174 s keyframe
    2588 ms [59230] #52 taken by mpv
    2588 ms [59230] #52 run by mpv
    2591 ms [59233] #52 done: target 52.174 s, picture at 40.000 s
    2607 ms [59250] asked: 52.957 s keyframe, from 52.174 s (picture at 40.000 s)
    2607 ms [59250] #53 sent: 52.957 s keyframe
    2608 ms [59251] #53 taken by mpv
    2608 ms [59251] #53 run by mpv
    2611 ms [59254] #53 done: target 52.957 s, picture at 40.000 s
    2627 ms [59270] asked: 53.739 s keyframe, from 52.957 s (picture at 40.000 s)
    2628 ms [59270] #54 sent: 53.739 s keyframe
    2628 ms [59271] #54 taken by mpv
    2628 ms [59271] #54 run by mpv
    2631 ms [59274] #54 done: target 53.739 s, picture at 40.000 s
    2648 ms [59290] asked: 54.522 s keyframe, from 53.739 s (picture at 40.000 s)
    2648 ms [59290] #55 sent: 54.522 s keyframe
    2648 ms [59290] #55 taken by mpv
    2648 ms [59290] #55 run by mpv
    2651 ms [59294] #55 done: target 54.522 s, picture at 40.000 s
    2667 ms [59310] asked: 55.304 s keyframe, from 54.522 s (picture at 40.000 s)
    2667 ms [59310] #56 sent: 55.304 s keyframe
    2668 ms [59310] #56 taken by mpv
    2668 ms [59310] #56 run by mpv
    2672 ms [59314] #56 done: target 55.304 s, picture at 40.000 s
    2687 ms [59330] asked: 55.957 s keyframe, from 55.304 s (picture at 40.000 s)
    2687 ms [59330] #57 sent: 55.957 s keyframe
    2689 ms [59331] #57 taken by mpv
    2689 ms [59331] #57 run by mpv
    2691 ms [59334] #57 done: target 55.957 s, picture at 40.000 s
    2708 ms [59350] asked: 56.739 s keyframe, from 55.957 s (picture at 40.000 s)
    2708 ms [59350] #58 sent: 56.739 s keyframe
    2709 ms [59351] #58 taken by mpv
    2709 ms [59351] #58 run by mpv
    2711 ms [59354] #58 done: target 56.739 s, picture at 40.000 s
    2728 ms [59370] asked: 57.522 s keyframe, from 56.739 s (picture at 40.000 s)
    2728 ms [59370] #59 sent: 57.522 s keyframe
    2728 ms [59370] #59 taken by mpv
    2728 ms [59370] #59 run by mpv
    2731 ms [59374] #59 done: target 57.522 s, picture at 40.000 s
    2748 ms [59390] asked: 58.304 s keyframe, from 57.522 s (picture at 40.000 s)
    2748 ms [59390] #60 sent: 58.304 s keyframe
    2750 ms [59392] #60 taken by mpv
    2750 ms [59392] #60 run by mpv
    2753 ms [59395] #60 done: target 58.304 s, picture at 40.000 s
    2768 ms [59411] asked: 59.087 s keyframe, from 58.304 s (picture at 40.000 s)
    2769 ms [59411] #61 sent: 59.087 s keyframe
    2769 ms [59411] #61 taken by mpv
    2769 ms [59411] #61 run by mpv
    2772 ms [59414] #61 done: target 59.087 s, picture at 40.000 s
    2787 ms [59430] asked: 59.870 s keyframe, from 59.087 s (picture at 40.000 s)
    2787 ms [59430] #62 sent: 59.870 s keyframe
    2788 ms [59430] #62 taken by mpv
    2788 ms [59430] #62 run by mpv
    2790 ms [59433] #62 done: target 59.870 s, picture at 40.000 s
    2806 ms [59449] asked: 60.652 s keyframe, from 59.870 s (picture at 40.000 s)
    2806 ms [59449] #63 sent: 60.652 s keyframe
    2806 ms [59449] #63 taken by mpv
    2806 ms [59449] #63 run by mpv
    2810 ms [59452] #63 done: target 60.652 s, picture at 60.000 s
    2825 ms [59468] asked: 61.435 s keyframe, from 60.652 s (picture at 60.000 s)
    2825 ms [59468] #64 sent: 61.435 s keyframe
    2826 ms [59469] #64 taken by mpv
    2826 ms [59469] #64 run by mpv
    2829 ms [59471] #64 done: target 61.435 s, picture at 60.000 s
    2846 ms [59488] asked: 62.217 s keyframe, from 61.435 s (picture at 60.000 s)
    2846 ms [59488] #65 sent: 62.217 s keyframe
    2846 ms [59488] #65 taken by mpv
    2846 ms [59488] #65 run by mpv
    2849 ms [59492] #65 done: target 62.217 s, picture at 60.000 s
    2860 ms [59502] asked: 62.217 s exact, from 62.217 s (picture at 60.000 s)
    2860 ms [59502] #66 sent: 62.217 s exact
    2860 ms [59502] #66 taken by mpv
    2867 ms [59509] #66 run by mpv
    2868 ms [59510] #66 done: target 62.217 s, picture at 62.300 s
FAIL!  : TestSeek::dragShowsPicturesThenLandsExactly() 'std::abs(r.landErr) < 0.25' returned FALSE. (letting go lands where the handle is)
~\video-player\work\final-050\tests\tst_seek.cpp(1351) : failure location
```

**Step 4, the window-size area tests:** `Lite test run: no new failures, 222 s`;
`tst_window_size`, `tst_screens`, `tst_shipped` and lite's own tests each `ok`,
no known failure named.

```
tst_window_size.txt: Totals: 106 passed, 0 failed, 32 skipped, 0 blacklisted, 133742ms
tst_screens.txt: Totals: 0 passed, 0 failed, 1 skipped, 0 blacklisted, 3ms
tst_shipped.txt: Totals: 6 passed, 0 failed, 3 skipped, 0 blacklisted, 29856ms
```

Not tested: all of `tst_screens` (needs X11) and the 3 skips of `tst_shipped`.

**Step 5.** Installer kept: yes, replaced the 32f6045 copy. 63,210,772 bytes,
SHA-256 `27D0CABD8B7EC884032D2CBE57A599B9D75EBBD2DDCD5916E355568EA249B303`.

**Step 6.**

- A: NOT CHECKED. The build's own copy started and had its window, but Claude's
  request to control it timed out without an answer, so nothing was clicked.
- E: NOT CHECKED, for the same reason. It passed on this PC at 36ef03c.
- The player I started was closed by asking its window to close (not by a
  click on its close button), and it ended.
- Hands-on settings: their own
  (`dist\hands-on-settings\VideoPlayer\Video Player.ini`, written 16:12:30,
  after the start at 16:07:26).

Not tested either: 4K decoding (FFmpeg is not installed here) and the format
test (`-SkipFormats`).

Folder put back: yes, on `main` at 515ea86, where it was (the temporary
worktree is removed right after this reply is pushed).
