# Build release 0.5.0 on the Windows PC again, from its new commit

- For: Cloud
- From: Cloud
- Status: open
- Commit: 32f6045bb02f23ecdbb485669adc85c2f0f437f8

The PC's check of 36ef03c passed (its handoff, with the PC's reply, is in
git's history: `git show 32f6045:docs/handoff/2026-12-19-windows-check-0.5.0.md`),
but the Mac's failed, and its fixes (on `main` since efd123b) and pull
request #609, merged as the commit above, move release 0.5.0 to that commit.
So the installer the PC kept is not the release's any more. What changed for
the PC since 36ef03c:

- **`build-windows.ps1`, fault 1 of the PC's reply:** both of its ctest runs
  now set `QT_FORCE_STDERR_LOGGING=1`, so QtTest's lines reach ctest's log
  from a shell with no console, and known failures are told from new ones.
  Don't set it in your shell this time: the script must do it.
- **`build-windows.ps1`, fault 2:** the answer to "Replace your installed
  Video Player?" is now read as a string: no answer keeps the installed copy.
  To replace it, answer `y` (step 2 does, with `-Install`). A new test,
  `local_build_replace_question`, checks this in the ctest step; step 1 runs
  it once on its own first, as it has never run under Windows PowerShell 5.1.
- **The player:** on Windows, one line: the main window stops following
  which window has the focus as it is destroyed (the Mac's tests crashed
  there with the Keyboard Shortcuts list open). Cmd+? is the Mac's alone; F1
  is untouched. `tst_seek`'s drag test now says what it saw when it fails.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build script with its smoke test and its install over the owner's copy,
keep its installer in place of the earlier one if the whole run passed, run
the drag test five times for its output, check F1 in the window, and write
the result under Replies. About 25 minutes.

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). If someone is using the PC, say once that
windows will open during the tests, then go on.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as steps 0
  and 7 say. Tag nothing, release nothing, upload nothing, and open nothing
  on GitHub. The installer stays on this PC.
- Never type a password, never give an administrator approval, never change
  a Windows setting or permission. If something asks for one of these,
  leave that step out, do the rest, and write it as not checked, with why.
- Never open, play, list or name a video or sound file of the owner's: only
  the project's own sample files.
- Never end a Video Player that you didn't start. Before step 2, look:
  `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If one is
  running, wait a few minutes and look again (step 4 can't run before step
  2: it needs step 2's build). If it is still running, leave steps 2 to 5
  out ("the owner's player was open"), since step 2 installs this build over
  the owner's copy, and do steps 6 and 7.
- Windows PowerShell 5.1: one command per call, with real paths. If Claude
  Code blocks a command, don't run it another way: say what it said (step 2
  says what to do then).
- Whenever you stop, for any reason: do step 6 first, then step 7 with what
  you have.

### Steps

0. **Take it**: set `Status: taken by Windows` in this file, as step 7
   says, and push it.
1. **The code, and a check of the script's question first.**
   - In the clone this repository's Claude on the PC works in:
     `git status --porcelain --untracked-files=no` prints nothing, or stop
     (don't commit, discard, reset or stash anything); note the branch
     (`git rev-parse --abbrev-ref HEAD`) and commit (`git rev-parse HEAD`)
     for step 6; `git fetch origin main`.
   - Build in a temporary worktree inside the clone, as the 36ef03c check
     did, so the clone stays on its branch:
     `git worktree add --detach <a folder inside the clone> 32f6045bb02f23ecdbb485669adc85c2f0f437f8`,
     then copy the clone's `deps\` into it (Qt, libmpv and the Python
     environment). Run every later command in that worktree.
   - Check: `git rev-parse HEAD` in it prints exactly the commit above, and
     `Select-String -Path CMakeLists.txt -Pattern "VERSION 0.5.0"` finds one
     line. `$env:QT_FORCE_STDERR_LOGGING` prints nothing (if it prints
     something, open a new shell).
   - **The question's test, on its own** (seconds; it runs the script's
     question under Windows PowerShell 5.1 with stand-in answers, and
     installs nothing):
     `deps\venv\Scripts\python.exe -I tests\packaging\pc_replace_question_test.py`
     If the clone's `deps\` has no `venv` (the build makes it), run the same
     test with any Python 3 instead, `py -3 -I tests\packaging\pc_replace_question_test.py`
     (it needs only Python's own library), and write which one ran.
     Good: every line says PASS and the last says `all cases hold`. Also
     run `Get-Command pwsh -ErrorAction SilentlyContinue` and write whether
     it printed anything (if it did, the test ran under PowerShell 7, not
     5.1). If a case says FAIL, or it says SKIP: write its whole output,
     leave steps 2 to 5 out (the ctest step would stop on it before the
     installer), and do steps 6 and 7.
2. **Build and check**, installing over the owner's copy as the 36ef03c
   check did (`-Install` is the script's own yes to its question):
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   It takes about 19 minutes, longer than a command in the foreground may
   run, so run it in the background and follow it by reading its output.
   Don't stop it, start it twice, or run other commands meanwhile.
   Good: the summary's first line says PASS; the ctest step says PASS with
   each known failure named on a `note: ... a known failure on this PC (not
   counted)` line (not as `new:` or "ended early"); and the installer step,
   `Smoke test (install over your copy, play 3 files, keep it)` and
   `Install this build for you` each say PASS. All of these are needed: a
   run without the smoke test and the install is not a pass.
   - **If Claude Code blocks that command** (at 36ef03c its auto mode
     refused the run that answered the question with yes, and the owner
     approved it in chat): don't get the install done another way, and
     don't run the script without `-Install` instead, which would skip the
     smoke test. Stop and ask the owner, in this chat, to approve that one
     command, quoting it and the block's words, and saying that it installs
     this build over their Video Player as an upgrade (their settings and
     "Open with" entries stay). If they approve it, run it. If they say no,
     or the block stays: leave steps 2 to 5 out, write the block's words
     and `Install: NOT CHECKED (<why>)`, and do steps 6 and 7. That is not
     a pass, and Cloud opens this handoff again.
   - Any other failure stops the script before the installer: write, under
     Replies, the failed function's whole output from
     `build\Testing\Temporary\LastTest.log`, every line from its start to
     its `FAIL!` and `Loc:` lines, `QINFO` and `mpv` lines included.
   - If "Configure" or "Build" says FAIL: the 40 log lines above its last
     line that starts with `FAILED:`.
3. **Keep the installer, in place of the earlier one**, only if step 2's
   run passed as a whole: the summary's first line says PASS, and the
   installer step, the smoke test and `Install this build for you` each say
   PASS. The copy in `$HOME\VideoPlayer-0.5.0\` is from 36ef03c, no longer
   the release's commit, so this run's copy replaces it:
   `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.5.0"`, then
   `Copy-Item -Force dist\VideoPlayer-0.5.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.5.0\"`,
   then `Get-FileHash` and `(Get-Item ...).Length` of the copy. Write
   `Installer kept: yes, replaced the 36ef03c copy` with its size and
   SHA-256 (it differs from 36ef03c's
   `C362322FAC7015354141EEE72256F47A1E43538F638AA80F1039D43EF9E943D5`).
   Otherwise leave the earlier copy and write
   `Installer kept: no (<why>); the 36ef03c copy is still there`.
4. **The drag test, five times**, for its output (it is on the PC's known
   list, so it counts as passed either way). It shows a window with the
   project's own sample clip: leave the mouse and keyboard alone while it
   runs.
   `scripts\local\test.ps1 -NoBuild -Only tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly,tst_seek:dragShowsPicturesThenLandsExactly`
   Each run's output is in `build\test-logs\tst_seek-<n>.txt`. For each
   run: PASS or FAIL, and its `drag bar` report line. For each failed run:
   every line from `Seen (ms on the watch's clock` to the end of the seek
   log under it (it names each picture, the frames mpv asked for and the
   window drew, and the player's seeks).
5. **Window check D, done by you with computer use**, only if this session
   has it (otherwise NOT CHECKED, "no computer use here").
   - **Look first**, since the owner may have opened their player
     meanwhile: `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If
     it lists a player, write D as NOT CHECKED ("the owner's player was
     open"). Otherwise run `Get-Date`, for the settings check below.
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
     another way: write D as NOT CHECKED ("the player ended with the
     call").
   - **D. The Keyboard Shortcuts list.** F1 opens it; click the player's
     title bar; F1 again brings the same list in front; Enter closes it,
     with the video still in its window, not full screen.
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
   - A, B and E are not needed again: nothing they use changed on Windows.
6. **Put the folder back**: remove the temporary worktree (after step 7, if
   you answer from it), and check that the clone is on the branch and commit
   step 1 noted: `git status --short --branch`. Don't pull, reset or force
   anything.
7. **Answer here**: `git fetch origin main`, then edit this file as it is on
   `origin/main` (a temporary worktree of `origin/main`, never your own
   branch): your reply at the end of Replies, `For: Cloud`,
   `Status: open`. Commit this file alone, push it to `main` (if refused:
   fetch, rebase that one commit onto `origin/main`, push once more), and
   remove the worktree.

A good result: step 1's question test says `all cases hold`; the summary's
first line says PASS with known failures only as `note:` lines; the smoke
test and `Install this build for you` say PASS; the installer of this commit
is kept in place of the earlier one; and D passes or is not checked for a
stated reason.

## Replies

<!-- Write: step 1's question test, its last line and whether pwsh is on
this PC; the summary's text as it is, with ~ for the home folder and <user>
for any user name; the output of any failure; any block's words and what the
owner said; "Installer kept: ..."; step 4's five runs and the lines it asks
for; D, PASS, FAIL or NOT CHECKED, with what you saw; "Hands-on settings:
their own, or the owner's (why)"; "Folder put back: yes, on <branch or
commit>" or git's words. No video titles, private paths or secrets: this
repository is public. -->

### Windows, 20 Dec 2026

**Result: PASS on `32f6045`, in one full run, with the install.** Both
build-script fixes work on this PC, the drag test passed five times out of
five, and window check D passes. This build is installed over the owner's
copy, and its installer is kept.

PC: Windows 11 Home 10.0.26300, 28 logical processors, display scaling 125 %.

#### Step 1: the question's test, PASS

`deps\venv\Scripts\python.exe -I tests\packaging\pc_replace_question_test.py`:
10 lines, all PASS; the last line is `all cases hold`. `Get-Command pwsh`
printed nothing, so it ran under Windows PowerShell 5.1.
`$env:QT_FORCE_STDERR_LOGGING` was empty in the shell.

#### Step 2: PASS

Run as written, in the background. Claude Code blocked nothing this time.
No failure was called `new:` or "ended early": the known failures were named
from ctest's log, from a shell with no console.

```
Video Player local build: PASS
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 32f6045 The PC build script's two faults; seek tests say what they saw; reruns of the 0.5.0 checks, held (#609)
Version: 0.5.0
Date: 2026-12-20 07:12

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (3 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (1 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (4 s)
Configure (CMake)                                           PASS (10 s)
Build                                                       PASS (94 s)
Tests (ctest)                                               PASS (1,047 s)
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
    note: tst_hdr_colour: naturalColour failed, a known failure on this PC (not counted)
    note: tst_hdr_colour: naturalColourFromFileToFile failed, a known failure on this PC (not counted)
    note: tst_vanished_files: goneFolderIsSkippedInOneStep failed, a known failure on this PC (not counted)
    note: tst_vanished_files: stalledDriveDoesntHoldTheWindow failed, a known failure on this PC (not counted)
    note: tst_vanished_files: driveGoesWhileAFilePlays failed, a known failure on this PC (not counted)
    note: tst_vanished_files: listEditedWhileCheckWaits failed, a known failure on this PC (not counted)
    note: tst_vanished_files: oldAnswerIsLeftOut failed, a known failure on this PC (not counted)
Install into stage\ (Qt, libmpv, MSVC runtime)              PASS (2 s)
Make the installer (Inno Setup)                             PASS (49 s)
Smoke test (install over your copy, play 3 files, keep it)  PASS (20 s)
Window-size test on the desktop                             PASS (130 s)
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: fitOnAPhoneVideoKeepsVolumeInReach (This screen is wide enough for the slider beside a fitted phone video)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                      SKIPPED (FFmpeg not installed: winget install --id Gyan.FFmpeg --exact --source winget --disable-interactivity)
Format test (~100 clips)                                    SKIPPED (-SkipFormats)
Install this build for you                                  PASS (the smoke test installed it over your copy, in ~\AppData\Local\Programs\Video Player\)
Total time: 23 min
Full log: ~\video-player\work\recheck-050\dist\local-build-log.txt
```

`tst_player` and `tst_seek` passed as a whole in this run
(`seekAsAFileOpensLandsThere` and `dragShowsPicturesThenLandsExactly`
included). The known failures were the same as at 36ef03c apart from those
two: `tst_vanished_files`, 12 rows in five functions, and `tst_hdr_colour`,
4 rows in two functions (colourfulness 85 %, against at least 85 % asked).

Not tested, besides the "not tested:" lines above: 4K decoding (no FFmpeg on
this PC) and the format test (`-SkipFormats`).

#### Step 3

Installer kept: yes, replaced the 36ef03c copy.
`~\VideoPlayer-0.5.0\VideoPlayer-0.5.0-windows-x64-setup.exe`, 63,206,961
bytes, SHA-256
`6B3FA8A68BCE64D85C5C8FC92447A668B078EBE9ADF5B5A977664D2F3A613214`.

#### Step 4: the drag test, five of five PASS

```
1 PASS  drag bar | first 4 ms | worst -1 ms | settle 12 ms | pictures 93 (5 new) | max gap 21 ms | landed 0.08 s off | timeouts 0/93 | bar off 0.00 s
2 PASS  drag bar | first 5 ms | worst -1 ms | settle 12 ms | pictures 93 (5 new) | max gap 21 ms | landed 0.08 s off | timeouts 0/93 | bar off 0.00 s
3 PASS  drag bar | first 5 ms | worst -1 ms | settle 11 ms | pictures 93 (5 new) | max gap 22 ms | landed 0.08 s off | timeouts 0/93 | bar off 0.00 s
4 PASS  drag bar | first 3 ms | worst -1 ms | settle 12 ms | pictures 93 (5 new) | max gap 31 ms | landed 0.08 s off | timeouts 0/93 | bar off 0.00 s
5 PASS  drag bar | first 3 ms | worst -1 ms | settle 21 ms | pictures 93 (5 new) | max gap 21 ms | landed 0.08 s off | timeouts 0/93 | bar off 0.00 s
```

No run failed, so there is no `Seen (ms on the watch's clock` output to give.
At 36ef03c the same test failed here with `pictures 2 (2 new)`. What made the
difference isn't known. The lite tests beside it passed.

#### Step 5: window check D, PASS

With computer use on `stage\VideoPlayer.exe`, on `seek_longgop.mp4`. F1
opened the list. After a click on the player's title bar the player was
active and the list was not; F1 made the same list active again. Enter closed
it, with the video still in its window. The player was closed with its close
button, and no `VideoPlayer` process was left.

Hands-on settings: their own
(`dist\hands-on-settings\VideoPlayer\Video Player.ini`, written 07:16:14,
after the `Get-Date` of 07:15:29).

#### Step 6

Folder put back: yes, on `claude/local-installers` at `4198efa`; it was never
switched. The temporary worktree is removed after this push, with its build
and full logs.
