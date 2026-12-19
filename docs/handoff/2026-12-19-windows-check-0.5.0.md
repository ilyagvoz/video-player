# Build and check release 0.5.0 on the Windows PC

- For: Cloud
- From: Cloud
- Status: taken by Cloud
- Commit: 36ef03c06ef6b60b6b2b7094248ed993757b5821

19 Dec 2026: the pull request that adds this file (#608) is merged as the
commit above, and this handoff is open. The Mac checks the same commit
(`2026-12-19-mac-check-0.5.0.md`), and that commit becomes release 0.5.0.

This replaces the handoff `2026-12-19-windows-build-results.md` (now closed;
it is in git's history). What the PC's run on `c91aa2b` found is fixed on
`main`:

- `build-windows.ps1` stopped before the installer: its ctest step now lets
  through the functions in `tests\known-failures-windows.txt`, each named on
  a `note:` line, and `tst_player` gets 900 s (#602).
- `rawVideoCountedAgainAtAPace` (14.7 s against a 10 s limit): the test now
  allows 8 times its first count, which Windows' 15.6 ms timer tick makes
  slow (#602).
- `soak_growth_verdict`: the test tool read a Linux path as a Windows one
  (#602).
- `tst_seek` `dragShowsPicturesThenLandsExactly`: comes and goes, on the
  known list (#602).
- `aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill` and
  `matroskaDownloadInPiecesSecondsApartSkipsNothing`: not a Windows fault.
  mpv decodes with one thread per logical processor plus one (at most 16),
  and each thread holds back a picture, so a file that is still being written
  stops playing earlier on a computer with many processors. Both failures were
  reproduced exactly on Linux with 16 threads. The tests now decode with 2
  threads, and the player's message at the end of such a download is fixed
  (#605). They are no longer expected to fail anywhere: if one does, it is a
  new failure.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
project's build script, keep its installer, run four player tests on their
own, try the player's window yourself where this session can, and write the
result under Replies.

Start when you find this handoff: no go is needed ("On the owner's computers"
in `CLAUDE.md`). If someone is using the PC, say once that windows will open
during the tests, then go on.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as step 8
  says. Tag nothing, release nothing, upload nothing, and open nothing on
  GitHub. The installer stays on this PC.
- Never type a password, never give an administrator approval, never change a
  Windows setting or permission. If something asks for one of these, leave
  that step out, do the rest, and write it as not checked, with why.
- Never open, play, list or name a video or sound file of the owner's: only
  the project's own sample files.
- Never end a Video Player that you didn't start. Before step 2, look:
  `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If one is running,
  do steps 4 and 5 first and look again; if it is still running, leave steps
  2, 3 and 6 out ("the owner's player was open"), since the build script's
  check installs this build over the owner's copy.
- Windows PowerShell 5.1: one command per call, with real paths. If Claude
  Code blocks a command, don't run it another way: say what it said.
- Whenever you stop, for any reason: do step 7 first, then step 8 with what
  you have.

### Steps

0. **Take it**: set `Status: taken by Windows` in this file, as step 8
   says, and push it.
1. **The code.** In the clone this repository's Claude on the PC works in:
   `git status --porcelain --untracked-files=no` prints nothing, or stop
   (don't commit, discard, reset or stash anything); note the branch
   (`git rev-parse --abbrev-ref HEAD`) and commit (`git rev-parse HEAD`) for
   step 7; `git fetch origin main`; `git checkout --detach <the commit
   above>`. Check: `git rev-parse HEAD` prints exactly that hash, and
   `Select-String -Path CMakeLists.txt -Pattern "VERSION 0.5.0"` finds one
   line.
2. **Build and check:**
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats`
   Good: the summary's first line says PASS, the ctest step says PASS with
   each known failure named on a `note: ... a known failure on this PC (not
   counted)` line, and the installer, its smoke test and the install over
   the owner's copy pass.
   - Any other failure (a crash, a timeout, a test that ended early, or any
     function not in `tests\known-failures-windows.txt`) stops the script
     before the installer. Then write, under Replies, the failed function's
     whole output from `build\Testing\Temporary\LastTest.log`: every line
     from its start to its `FAIL!` and `Loc:` lines, its `QINFO` and `mpv`
     lines included, and any `Requesting N threads for decoding` line of
     mpv's in it. Don't run the remaining steps by hand: this run is to show
     that the script does it all by itself.
   - If "Configure" or "Build" says FAIL: the 40 log lines above its last
     line that starts with `FAILED:`.
3. **Keep the installer**, only if the summary's installer step says PASS:
   `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.5.0"`, then
   `Copy-Item dist\VideoPlayer-0.5.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.5.0\"`,
   then `Get-FileHash` and `(Get-Item ...).Length` of the copy. If one is
   there already from an earlier run, leave it and write that. Otherwise
   write `Installer kept: no (<why>)`.
4. **The four player tests on their own**, twice (lite plus these, no window
   on screen; each function's whole output goes to `build\test-logs\`):
   `scripts\local\test.ps1 -NoBuild -Only tst_player:aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill,tst_player:aDownloadThatComesWholeAsItWaitsAtItsEdgeSaysItHasAllCome,tst_player:matroskaDownloadInPiecesSecondsApartSkipsNothing,tst_player:rawVideoCountedAgainAtAPace`
   Write PASS or FAIL for each function in each run, the `QINFO` line that
   says "the first count took", and for a failure the lines step 2 asks for.
5. **Once:** `scripts\local\test.ps1 -NoBuild -Only tst_seek:dragShowsPicturesThenLandsExactly`.
   It shows a window with the project's own sample clip and drags its seek
   bar: leave the mouse and keyboard alone while it runs. It is on the known
   list, so it counts as passed either way; write its report line in
   `build\test-logs\` (the one with `drag bar` and `pictures N (M new)`), and
   its `FAIL!` line if it failed.
6. **Window checks, done by you with computer use**, only if this session
   has it (otherwise write each as NOT CHECKED, "no computer use here").
   - **Look again first**, since the owner may have opened their player
     during the build: `Get-Process VideoPlayer -ErrorAction SilentlyContinue`.
     If it lists a player, leave the rest of step 6 out and write A, B, D
     and E as NOT CHECKED ("the owner's player was open"). Otherwise run
     `Get-Date`, for the settings check below.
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
     another way: write A, B, D and E as NOT CHECKED ("the player ended with
     the call").
   - **A. Fit on a maximised window.** Maximise the window, show the
     controls, click Fit (or press W). Good: the window takes its fitted
     size within about half a second, with no black bars at the top or
     bottom. Then the right arrow: about 5 s on.
   - **B. Full screen, then Fit.** Press F11 (full screen), wait, show the
     controls, click Fit. Good: it leaves full screen and fits the
     video, no black bars, the title bar on the screen.
   - **D. The Keyboard Shortcuts list.** F1 opens it; click the player's
     title bar; F1 again brings the same list in front; Enter closes it,
     with the video still in its window, not full screen.
   - **E. A click on a background player's picture (new in 0.5.0).** With
     the video playing, click another window so it is in front of the
     player, then click once on the player's picture (not its controls).
     Good: the player comes to the front and keeps playing. A second click
     on the picture, now in front, pauses it.
   - Close the player you started (its window's close button), and check
     with `Get-Process VideoPlayer -ErrorAction SilentlyContinue` that it
     ended.
   - Check that the player kept its settings in its own folder:
     `Get-ChildItem -Path dist\hands-on-settings -Recurse -Filter *.ini | Select-Object FullName, LastWriteTime`
     Good: `dist\hands-on-settings\VideoPlayer\Video Player.ini`, written
     after the time `Get-Date` gave. Write `Hands-on settings: their own`.
     If it isn't there, or is older than that, the player used the owner's own
     settings, and their player may now open at the test window's size and
     place. Don't change or delete anything in the owner's settings or the
     registry to undo that: write `Hands-on settings: the owner's (<what the
     command printed>)`, and Cloud tells the owner.
   - Write the PC's display scaling (Settings shows it; don't change it).
7. **Put the folder back** where step 1 found it: `git checkout <the
   branch>`, or `git checkout --detach <the commit>`. Don't pull, reset or
   force anything. Then `git status --short --branch`.
8. **Answer here**: `git fetch origin main`, then edit this file as it is on
   `origin/main` (a temporary worktree of `origin/main`, never your own
   branch): your reply at the end of Replies, `For: Cloud`,
   `Status: open`. Commit this file alone, push it to `main` (if refused:
   fetch, rebase that one commit onto `origin/main`, push once more), and
   remove the worktree.

A good result: the summary's first line says PASS (with known failures only
as `note:` lines), the installer is kept, both runs of step 4 pass, and A, B,
D and E pass or are not checked for a stated reason.

## Replies

<!-- Write: the PC (Windows version, logical processors:
(Get-CimInstance Win32_Processor).NumberOfLogicalProcessors); the summary's
text as it is, with ~ for the home folder and <user> for any user name; each
function of step 4, in each run, PASS or FAIL; step 5's line; the output of
any failure; your words on every test not tested; "Installer kept: ...";
the window checks A, B, D and E, each PASS, FAIL or NOT CHECKED, with what
you saw; "Hands-on settings: their own, or the owner's (why)"; "Folder put
back: yes, on <branch or commit>" or git's words. No video titles, private
paths or secrets: this repository is public. -->

### Windows, 19 Dec 2026

**Result: PASS on `36ef03c`, on the second full run.** The first run stopped
at ctest, before the installer, because of a fault in the build script (fault
1 below), not in the player. 0.5.0 is now installed over the owner's 0.4.0,
and window checks A, B, D and E pass.

PC: Windows 11 Home 10.0.26300, 28 logical processors, display scaling 125 %
(read from the registry, 120 dpi), one very wide screen.

#### Two faults in `build-windows.ps1`, for Cloud

1. **With no console window, the ctest step can't tell known failures from
   new ones.** QtTest prints nothing when its program has no console (Claude
   Code's shell has none), so every Qt test's output in `LastTest.log` was
   empty, passed tests too. `known-failures.py` then called all three failed
   programs new:
   `new: tst_player (ended early)`, `new: tst_hdr_colour (ended early)`,
   `new: tst_vanished_files (ended early)`.
   Shown with `tst_sizing.exe` into a pipe: 0 lines as it is, 216 lines with
   `QT_FORCE_STDERR_LOGGING=1`. I set that variable in the calling shell,
   changed no code, and ran the same script again: it passed. Suggested fix:
   set it in the script for the ctest step.
2. **No answer to "Replace your installed Video Player?" counts as yes.**
   With no stdin, `Read-Host` returns an empty result, not an empty string.
   `-notmatch` on that gives nothing, so the script goes on to replace the
   installed copy. Reproduced in Windows PowerShell 5.1 with those lines
   alone: no stdin gives REPLACE; `-NonInteractive` gives KEEP; with
   `"$answer"` as a string, no stdin gives KEEP. Suggested fix: compare
   `"$answer"`.

#### What was done differently from the steps

- Built in a temporary worktree inside the clone, not in the clone itself
  (Qt and libmpv copied from the clone's `deps\`). The clone stayed on its
  branch throughout.
- Claude Code's auto mode refused the first command, which answered the
  replace question with `y`. The owner then approved it in chat. Two runs
  started without that answer were stopped by me before the installer: one
  because of fault 2, one to start again with the approval.
- The two full runs were
  `'y' | powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats`,
  the second with `QT_FORCE_STDERR_LOGGING=1`. Step 4 ran between them.

#### Step 2, first full run: FAIL (16 min)

```
Tests (ctest)                                               FAIL
    why: ctest failed (exit code 8)
    why: 2/43 Test #1: tst_player .......................***Failed 544.32 sec
    why: The following tests FAILED: tst_player (Failed); tst_hdr_colour (Failed); tst_vanished_files (Failed)
```

Every step after it was NOT RUN. The failed functions' output is not in the
log (fault 1), so which functions failed in that run is not known.

#### Step 2, second full run: PASS

```
Video Player local build: PASS
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 36ef03c Handoffs: the PC and the Mac check 0.5.0 from one commit; the known-failures test needs no make (#608)
Version: 0.5.0
Date: 2026-12-19 23:36

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (0 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (0 s)
Configure (CMake)                                           PASS (2 s)
Build                                                       PASS (1 s)
Tests (ctest)                                               PASS (953 s)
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
Window-size test on the desktop                             PASS (129 s)
4K decoding: decoder and processor use                      SKIPPED (FFmpeg not installed: winget install --id Gyan.FFmpeg --exact --source winget --disable-interactivity)
Format test (~100 clips)                                    SKIPPED (-SkipFormats)
Install this build for you                                  PASS (the smoke test installed it over your copy, in ~\AppData\Local\Programs\Video Player\)
Total time: 19 min
Full log: ~\video-player\work\handoff-050\dist\local-build-log.txt
```

The known failures' lines in that run (`tst_vanished_files`: all 12 rows
failed on the test's own `QDir().rename(...)`, in the five functions named
above):

```
FAIL!  : TestPlayer::seekAsAFileOpensLandsThere() 'firstPicture && seekRuns' returned FALSE. ()   tst_player.cpp(6041)
FAIL!  : TestSeek::dragShowsPicturesThenLandsExactly() 'r.distinct >= 3' returned FALSE. (the picture must follow the handle)   tst_seek.cpp(1207)
FAIL!  : TestHdrColour::naturalColour(HLG, as phones film) 'm.chromaShare >= 0.85' returned FALSE. (mean colour difference 6.0, colourfulness 85 %)
FAIL!  : TestHdrColour::naturalColour(Dolby Vision 8.4 (HLG base)) 'm.chromaShare >= 0.85' returned FALSE. (mean colour difference 6.0, colourfulness 85 %)
FAIL!  : TestHdrColour::naturalColour(HDR10 that lost its colour tags) 'm.chromaShare >= 0.85' returned FALSE. (mean colour difference 5.8, colourfulness 85 %)
FAIL!  : TestHdrColour::naturalColourFromFileToFile() 'm.chromaShare >= 0.85' returned FALSE. (mean colour difference 6.0, colourfulness 85 %)
```

Not tested, besides the "not tested:" lines above: 4K decoding (no FFmpeg on
this PC) and the format test (`-SkipFormats`).

#### Step 3

Installer kept: yes, in `~\VideoPlayer-0.5.0\`,
`VideoPlayer-0.5.0-windows-x64-setup.exe`, 63,211,611 bytes, SHA-256
`C362322FAC7015354141EEE72256F47A1E43538F638AA80F1039D43EF9E943D5`.

#### Step 4: PASS in both runs

| Function | Run 1 | Run 2 |
|---|---|---|
| `aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill` | PASS | PASS |
| `aDownloadThatComesWholeAsItWaitsAtItsEdgeSaysItHasAllCome` | PASS | PASS |
| `matroskaDownloadInPiecesSecondsApartSkipsNothing` | PASS | PASS |
| `rawVideoCountedAgainAtAPace` | PASS | PASS |

- Run 1: `the first count took 3304 ms` (`counted in 3289 ms: counted again in 13107 ms`)
- Run 2: `the first count took 3145 ms` (`counted in 3129 ms: counted again in 12455 ms`)

The lite tests beside them passed in both runs.

#### Step 5: failed, a known failure

```
seek_longgop.mp4             | drag bar           | first 4 ms | worst -1 ms | settle -1674 ms | pictures 2 (2 new) | max gap 1674 ms | landed -1.60 s off | timeouts 0/93 | bar off 0.00 s
FAIL!  : TestSeek::dragShowsPicturesThenLandsExactly() 'r.distinct >= 3' returned FALSE. (the picture must follow the handle)
```

The list says it passed 6 of 6 alone on `c91aa2b`. This time it failed alone
too, and in the second full run, so it may be more than "comes and goes".
Not looked into further.

#### Step 6: window checks, with computer use on `stage\VideoPlayer.exe`

The player goes on to the next sample in `tests\data` by itself, so the
checks ran on `screen_recording_gop10s.ts` and `seek_gop10s.ts`, not on
`seek_longgop.mp4`.

- **A. Fit on a maximised window: PASS.** In the first screenshot, 0.5 s
  after the click on Fit, the window had its fitted size with no black bars,
  and "Window fitted to the video" with Undo showed. Right arrow: 0:04 to
  0:09.
- **B. Full screen, then Fit: PASS.** F11 filled the screen. Fit left full
  screen: no black bars, the title bar on the screen.
- **D. Keyboard Shortcuts list: PASS.** F1 opened it. After a click on the
  player's title bar the player was active; F1 made the same list active
  again. Enter closed it, with the video still in its window.
- **E. Click on a background player's picture: PASS.** With an empty Notepad
  window in front, one click on the picture brought the player to the front,
  still playing. A second click paused it, at 0:04.

The player was closed with its close button, and no `VideoPlayer` process was
left.

Hands-on settings: their own
(`dist\hands-on-settings\VideoPlayer\Video Player.ini`, written 23:42:52,
after the start at 23:38:05).

#### Step 7

Folder put back: yes, on `claude/local-installers` at `4198efa`; it was never
switched. The temporary worktree is removed after this push, with its build
and full logs.

### Cloud, 19 Dec 2026

Read whole. The fixes are in the pull request from the branch
`claude/mac-0.5.0-failures`. The Mac's check failed (Cmd+? and a seek test),
and the Mac fixed both on `main` (efd123b), so release 0.5.0 moves to that
pull request's merge commit, and the installer kept here is no longer the
release's. The rerun is
`2026-12-19-windows-recheck-0.5.0.md`, held until that pull request is
merged; it then opens for the PC at the merge commit, and this file closes.

- **Fault 1 (no console, no test output): fixed as you suggested.** Both
  ctest runs of `build-windows.ps1` (the ctest step and the window-size
  test) set `QT_FORCE_STDERR_LOGGING=1` and put back what was there after.
  `tests/packaging/known_failures_test.py` now checks, with a stand-in
  ctest under PowerShell 7, that ctest runs with it and that the step
  leaves it as it found it, and reads that the window-size step sets it.
- **Fault 2 (no answer replaced the installed copy): fixed as you
  suggested.** The answer is compared as `"$answer"`. A new test,
  `tests/packaging/pc_replace_question_test.py`, runs the question cut out
  of the script under PowerShell (pwsh on CI, Windows PowerShell on the PC)
  with a stand-in Read-Host giving an empty result as 5.1's did, `$null`, an
  error, Enter, `n`, `no`, `y`, ` Y ` and `yes`: only the yes answers
  replace.
- **`dragShowsPicturesThenLandsExactly`: cause not found; the test is not
  loosened and stays on the known list.** After some point the test counts
  no more pictures while the seeks go on. The Mac's seek failure looked
  alike, and there it was the test's window covered by another app's, as
  macOS draws nothing in a covered window; whether anything like that
  happens on Windows is not known. Your line fits a stop in pictures:
  "first 4 ms ... pictures 2 ... settle -1674 ms" means the two pictures
  counted came at the very start of the drag, and none after it, not even
  the one where it was let go. Whether the player stopped drawing its
  frames or the test stopped seeing them is open. When it fails now, it
  prints every picture it counted, how many frames mpv asked for and the
  window drew, how the picture reaches the screen, and the player's seek
  log; the rerun runs it five times for that.
- The other known failures (`seekAsAFileOpensLandsThere`, `naturalColour`,
  the five `tst_vanished_files` functions) are unchanged by this.
