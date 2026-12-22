# Check 0.7.0 on the PC: the fixes since 0.6.0, and Setup with a player open

- For: Cloud
- From: Cloud
- Status: open
- Commit: 035e1c674b2ac06a0adab2f449c5cfa92ec3cfdf

0.6.0 is published (6763424). Since then these went onto `main`, each checked
on Linux only: #615 and #629 (the build script never installs over an open
Video Player: Setup is now run with `/NOCLOSEAPPLICATIONS` and should stop,
exit code 5, rather than close one), #616 and #617 (a dropped Fit press is
over and says so), #627 (ordinary wide films no longer open in the flat VR
view; V's choice stands per file), #630 (mpv's log, for tests, is written by
the app), #618 (test timing). Added since: #633 (an unlabelled VR180 film of
close-ups opens flat), tested and installed on this PC on 21 December; #634
(tests only); #632 (V's choice is kept with the file's frame size, so another
video put in the same file's place opens as stored, not in the remembered
view); #636 (a playing VR file no longer stands still on its last picture
after V or a turn of the view near its end); #640 (the flat VR view survives
a cleaner emptying the temporary folder, and the window no longer stops for
up to 0.2 s as a file loads); #641 (#636's end check asks mpv itself whether
it was paused; a file opened again no longer takes the last file's picture
size); #645 (files opened together stay one list when the window is busy
for a moment); #638, #639 and #642 (tests only); #647 (the version is now
0.7.0). This run is 0.7.0's release check on the PC, and the installer it
keeps is the one to publish. So build exactly this commit, not a newer `main`
(nor an older one, which would take #633 off the owner's copy). Don't tag,
upload or publish anything: that comes later, when the owner says so.

Two things only this PC can show: that real Inno Setup stops with exit code 5
and leaves an open player alone, and that the new script code runs under
Windows PowerShell 5.1 (`powershell.exe`, not `pwsh`). No go is needed, and
nothing here is for the owner.

## What to do

1. **Take it** (`Status: taken by Windows`, pushed). If `main` has a newer
   handoff for the PC, this one may be out of date: read that first.
2. **Build and check** the commit above in a temporary worktree (not your own
   clone's checkout), with Windows PowerShell 5.1:
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   Also write the output of
   `powershell -NoProfile -Command '$PSVersionTable.PSVersion.ToString()'`.
   - A Video Player you didn't start may be open: start anyway. The script
     now waits for it and leaves the install out if it stays open; write that.
   - The window steps can't pass while the PC is locked: if it is, wait (look
     again now and then, further apart each time).
   - Every failure counts (`tests\known-failures-windows.txt` is empty). If one
     looks like chance, run that function alone 20 times and write the numbers.
   - Leave `~\VideoPlayer-0.6.0\` (the published release's installer) as it is.
   - If `Tests (ctest)` failed, the script stopped there: it made no
     installer, installed nothing and left out the window checks. Once its
     failures are shown to be chance, copy `dist\local-build-summary.txt`
     and `build\ctest-output.txt` aside (the next run writes over them), then
     run this step's command once more in the same worktree (Qt, libmpv and
     the build are still there, so it is shorter). Go on with that run, and
     give both summaries. If it fails there again, write `Installer kept: no`
     and go on with step 4.
   - **Keep the installer**, if the summary says PASS (or its only failures
     were shown to be chance, as above), before step 6 removes the worktree:
     `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.7.0" | Out-Null; Copy-Item -Force dist\VideoPlayer-0.7.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.7.0\"`
     then the copy's size and SHA-256:
     `(Get-Item "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Length; (Get-FileHash -Algorithm SHA256 "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Hash`
3. **Setup with a player open** (the exit code 5 check), only if step 2
   installed this build over the owner's copy: the summary's line that starts
   `Install this build for you` says
   `PASS (the smoke test installed it over your copy, in <folder>)`, and names
   the folder (below, `<folder>`). Also only if no Video Player you
   didn't start is open now. Otherwise leave this step out and say why.
   1. Start one yourself, from that folder, with settings of its own:
      `$env:VP_SETTINGS_DIR = "$env:TEMP\vp-open-check"; Start-Process -PassThru "<folder>\VideoPlayer.exe" -ArgumentList '--new-instance', '"<worktree>\tests\data\clip_30s.mp4"'`
      and note its process id.
   2. Check that your player is still running, from that folder:
      `Get-Process -Id <id> | Select-Object Id, Path`. If it isn't, stop
      step 3 here and write that: Setup must not run without it.
   3. Run the smoke test over the owner's copy, as the build script does:
      `powershell -ExecutionPolicy Bypass -File packaging\windows\smoke-test.ps1 -Installer dist\VideoPlayer-0.7.0-windows-x64-setup.exe -Media tests\data\clip_160x90.mp4 -Upgrade "<folder>"`
      Good: it fails with `Setup stopped, and did not close the Video Player
      ... (installer exit code 5)`, and your player is still running, same
      process id (`Get-Process -Id <id>`).
   4. Close your player (`(Get-Process -Id <id>).CloseMainWindow()`; if it is
      still there 10 s later, `Stop-Process -Id <id>`). Close only that one.
   5. Run step 3.3's smoke test command again. Good: PASS, the copy is whole.
4. **The full test run**, on step 2's build, in the same worktree, also if
   step 3 was left out. A release needs it on its own commit
   (`packaging/README.md`), and step 2 leaves `tst_window` out. In the
   background; about 19 minutes on this PC on 20 December:
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Full`
   - It needs step 2's build folder, the project's own samples in
     `tests\data`, and the PC unlocked with mouse and keyboard left alone:
     wait for that as in step 2. If it still can't be had, or the script says
     something is missing, install nothing: write "not run", and what was
     missing.
   - Good: its last line says `Full test run: no new failures`. It runs a
     failure once more by itself. For each `NEW FAILURE`, run that function
     alone 20 times and write the numbers, as in step 2.
5. **Answer below**, with `For: Cloud` and `Status: open`:
   - the summary's text as it is (`~` for the home folder), each failure with
     its function's output and what came of it, and the "not tested" lines;
   - `Installer kept: yes`, with the copy's size and SHA-256, or `no` and why;
   - from `build\window-size-output.txt`, the `Totals` line and the lines of
     `aFitDroppedInItsLookIsOver`, `aFitDroppedInItsWaitForANormalWindowIsOver`,
     `theViewersChoiceStandsWhenTheFileOpensAgain` and
     `theViewersChoiceIsNotForAnotherFilePutInItsPlace` (#632) (PASS, FAIL or
     SKIP with its reason);
   - the `tst_player` line of `build\ctest-output.txt`: step 2 runs #636's
     test, `aTurnedViewStillEnds`, in it, with no skip on Windows (the
     window-size step writes over ctest's own log, so its line isn't kept);
   - the PowerShell version line;
   - step 3: the exit code, the smoke test's last 30 lines (they hold Setup's
     log), whether your player kept running, and the second run's result. If
     the exit code isn't 5, or the player was closed, say so first: that is
     the finding, and Cloud fixes it. Don't change the scripts here;
   - step 4: everything the script printed, and the `Totals` and `SKIP` lines
     of `build\test-logs\tst_window.txt`; or "not run", and why.
6. **Remove the temporary worktrees**, once the answer is pushed: step 2's
   (it holds a whole `deps\` with Qt and libmpv, and its build) with
   `git -C <your clone> worktree remove --force <worktree>`, and the one you
   answered from. Then `git -C <your clone> worktree prune`.

Good result: the summary says PASS and `Version: 0.7.0`, and the installer is
kept, with its SHA-256 below; `aFitDroppedInItsWaitForANormalWindowIsOver`,
`theViewersChoiceStandsWhenTheFileOpensAgain` and
`theViewersChoiceIsNotForAnotherFilePutInItsPlace` pass in real windows
(`aFitDroppedInItsLookIsOver` is expected to SKIP: it needs a slow-drive
stand-in that only Linux has); `tst_player` passed; PowerShell is 5.1; and
step 3 shows exit code 5, the player still open, and a clean second run; and
step 4 says `Full test run: no new failures`.

## Replies

### Windows, 22 Dec 2026

Checked commit 035e1c6, on Windows 11 with Windows PowerShell 5.1. All of it
came out as the "Good result" above says: the summary is PASS, the installer is
kept, Setup stopped with exit code 5 and left the open player alone, and the
full run had no new failures. One `tst_window` function failed once in the full
run and then passed (see step 4).

**Installer kept: yes**, `~\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe`:

- size: 63263623 bytes
- SHA-256: `982B5DC0FB688F398F6353F0708DD9F0D80621A7883E42FF421207744B09C5D6`

It is the installer that step 2 made and that steps 2 and 3 installed. 0.7.0 is
now the copy installed on this PC. `~\VideoPlayer-0.6.0\` was left as it is.
Nothing was tagged, uploaded or published.

**PowerShell version:** 5.1.26100.10248

**Step 2, the summary** (exit code 0, run once):

```
Video Player local build: PASS
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 035e1c6 Version 0.7.0, with its release notes so far (#647)
Version: 0.7.0
Date: 2026-12-22 14:14

Check the tools                                             PASS (1 s)
Set up the C++ compiler (MSVC x64)                          PASS (2 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (25 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (58 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (4 s)
Configure (CMake)                                           PASS (10 s)
Build                                                       PASS (93 s)
Tests (ctest)                                               PASS (1,107 s)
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
    not tested: tst_open_size: headerSizeIsMpvs (16 rows) (only macOS reads an MP4 or QuickTime file's size from its header (AVFoundation))
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Install into stage\ (Qt, libmpv, MSVC runtime)              PASS (3 s)
Make the installer (Inno Setup)                             PASS (48 s)
Smoke test (install over your copy, play 3 files, keep it)  PASS (19 s)
Window-size test on the desktop                             PASS (178 s)
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: fitOnAPhoneVideoKeepsVolumeInReach (This screen is wide enough for the slider beside a fitted phone video)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins, aFitDroppedInItsLookIsOver (2 rows) (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                      SKIPPED (FFmpeg not installed: winget install --id Gyan.FFmpeg --exact --source winget --disable-interactivity)
VR flat view: speed                                         PASS (113 s): 8K VR180 side by side, 60 fps HEVC 10-bit: found VR180 side by side; decoder hardware (nvdec); 60.0 of 60 frames a second drawn, 0 of 479 dropped; a turn, paused half a second after a key frame: 2 ms middle, 3 ms slowest of 8; turning while playing: 59.9 frames a second drawn, 0 dropped (details: dist\vr-speed\vr-speed.md)
Format test (~100 clips)                                    SKIPPED (-SkipFormats)
Install this build for you                                  PASS (the smoke test installed it over your copy, in ~\AppData\Local\Programs\Video Player\)
Total time: 28 min
Full log: ~\video-player\work\check-0.7.0\dist\local-build-log.txt
```

From `build\window-size-output.txt`:

```
PASS   : TestWindowSize::theViewersChoiceStandsWhenTheFileOpensAgain(said by its container, turned off)
PASS   : TestWindowSize::theViewersChoiceStandsWhenTheFileOpensAgain(found by its pictures, turned off)
PASS   : TestWindowSize::theViewersChoiceStandsWhenTheFileOpensAgain(one wide picture, turned on)
PASS   : TestWindowSize::theViewersChoiceStandsWhenTheFileOpensAgain(raw frames, turned on)
PASS   : TestWindowSize::theViewersChoiceIsNotForAnotherFilePutInItsPlace(MP4 turned on, then a 16:9 film)
PASS   : TestWindowSize::theViewersChoiceIsNotForAnotherFilePutInItsPlace(raw frames turned on, then a 16:9 film)
PASS   : TestWindowSize::theViewersChoiceIsNotForAnotherFilePutInItsPlace(raw frames found VR, turned off, then a 2:1 film)
SKIP   : TestWindowSize::aFitDroppedInItsLookIsOver(resized) the stand-in for a slow network drive is for Linux
SKIP   : TestWindowSize::aFitDroppedInItsLookIsOver(maximised) the stand-in for a slow network drive is for Linux
PASS   : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen)
PASS   : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from maximised)
Totals: 125 passed, 0 failed, 34 skipped, 0 blacklisted, 177385ms
```

From `build\ctest-output.txt`:

```
 2/47 Test  #1: tst_player .......................   Passed  561.41 sec
100% tests passed, 0 tests failed out of 47
```

**Step 3, Setup with a player open.** The installer's exit code was 5 (the smoke
test script itself ended with 1). My player, process 5504, was running from the
installed folder before Setup and was still running after it, with the same
process id. `VideoPlayer.exe` there had the same hash before and after; I
didn't compare the folder's other files. Setup's log shows it had put a new
`unins000.exe` in place as a temporary file before it came to
`VideoPlayer.exe`, then rolled back. The player then closed by itself when
asked to. The smoke test's last 30 lines (empty lines left out):

```
2026-12-22 14:15:40.547   DeleteFile: The existing file appears to be in use (5). Retrying.
2026-12-22 14:15:41.551   DeleteFile: The existing file appears to be in use (5). Retrying.
2026-12-22 14:15:42.566   DeleteFile: The existing file appears to be in use (5). Retrying.
2026-12-22 14:15:43.584   Defaulting to Abort for suppressed message box (Abort/Retry/Ignore):
                          ~\AppData\Local\Programs\Video Player\VideoPlayer.exe
                          An error occurred while trying to replace the existing file:
                          DeleteFile failed; code 5.
                          Access is denied.
2026-12-22 14:15:43.584   User canceled the installation process.
2026-12-22 14:15:43.584   Rolling back changes.
2026-12-22 14:15:43.587   Starting the uninstallation process.
2026-12-22 14:15:43.590   Uninstallation process succeeded.
2026-12-22 14:15:43.590   Deinitializing Setup.
2026-12-22 14:15:43.596   Log closed.
powershell.exe : Setup stopped, and did not close the Video Player that is open from
~\AppData\Local\Programs\Video Player
At ~\AppData\Local\Temp\claude\s\192140344751\scratchpad\step3.ps1:18 char:1
+ & powershell.exe @smoke *> "$Out\smoke1.txt"
+ ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
    + CategoryInfo          : NotSpecified: (Setup stopped, ...s\Video Player :String) [], RemoteException
    + FullyQualifiedErrorId : NativeCommandError
(process 5504, ~\AppData\Local\Programs\Video Player\VideoPlayer.exe): the installed copy is as it was
(installer exit code 5)
At ~\video-player\work\check-0.7.0\packaging\windows\smoke-test.ps1:152 char:13
+             throw "Setup stopped, and did not close the Video Player  ...
+             ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
    + CategoryInfo          : OperationStopped: (Setup stopped, ...er exit code 5):String) [], RuntimeException
    + FullyQualifiedErrorId : Setup stopped, and did not close the Video Player that is open from ~\AppDa
   ta\Local\Programs\Video Player (process 5504, ~\AppData\Local\Programs\Video Player\VideoPlayer.exe):
   the installed copy is as it was (installer exit code 5)
```

The second run, with no player open: PASS, exit code 0, and the installed
`VideoPlayer.exe` is this build's. Its last lines:

```
ok: played everything in 3 s
ok: this build is installed in ~\AppData\Local\Programs\Video Player (it replaced the copy there; not uninstalled)
```

**Step 4, the full run** (exit code 0):

```
  tst_mixed_folder         27 s  ok
  tst_vanished_files       36 s  ok
  tst_big_folder           41 s  ok
  tst_container_crop        0 s  ok
  tst_cloud_files           7 s  ok
  tst_iamf_mix              0 s  ok
  tst_keep_awake            7 s  ok
  tst_black_bars           27 s  ok
  tst_manifest              0 s  ok
  tst_matroska_start        3 s  ok
  tst_media_keys            2 s  ok
  tst_launch               26 s  ok
  tst_hdr_colour           37 s  ok
  tst_no_opengl            24 s  ok
  tst_open_size             3 s  ok
  tst_playback              0 s  ok
[h264 @ 000002d8c5174740] NVDEC requires 33 decode surfaces, exceeding the hardware limit of 32; capping to 32. Decoding may fail for this stream.
[h264 @ 000002d8b00d83c0] NVDEC requires 33 decode surfaces, exceeding the hardware limit of 32; capping to 32. Decoding may fail for this stream.
  tst_odd_names            17 s  ok
  tst_screens               0 s  ok
  tst_shipped              31 s  ok
  tst_open_files           50 s  ok
  tst_single_instance       3 s  ok
  tst_sizing                1 s  ok
  tst_ts_joins              1 s  ok
  tst_vr_view               1 s  ok
  tst_startup_trace         8 s  ok
  tst_playlist            109 s  ok
  tst_player              556 s  ok
Now the tests that need the keyboard: please leave mouse and keyboard alone.
  tst_seek                 44 s  ok
  tst_access                8 s  ok
  tst_window              277 s  FAILED
  tst_window_size         178 s  ok

Failed once, then passed alone: tst_window seekBarTimeTipFollowsANewLength
Full test run: no new failures, 1069 s

```

`seekBarTimeTipFollowsANewLength` failed in the full `tst_window` run and
passed when the script ran it again. Its output:

```
FAIL!  : TestWindow::seekBarTimeTipFollowsANewLength() 'tip() && tip()->text() == timeThere()' returned FALSE. ()
tests\tst_window.cpp(5930) : failure location
```

It then passed 20 of 20 alone. Line 5930 is its first wait for the tip, right
after it moves the real mouse pointer onto the bar. It is also known to fail here
while the PC is locked, but a check every 5 seconds never found it locked during
the run. A touch of the mouse, or another window under the pointer, would fit,
but I have no evidence for either, so the cause is not known.

From `build\test-logs\tst_window.txt` (the first run, with that failure):

```
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the picture) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the open playlist) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the open playlist's hint) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::previousAsAFilmEndsOnASlowDriveRestartsIt(at once) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::previousAsAFilmEndsOnASlowDriveRestartsIt(late in a slow load) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::previousRightAfterNextOnASlowDriveGoesBack(Next) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::previousRightAfterNextOnASlowDriveGoesBack(picked) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::previousRightAfterNextOnASlowDriveGoesBack(Next as the film ended) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::previousRightAfterNextOnASlowDriveGoesBack(Next, film time unread) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(last bytes missing, Next on a slow drive) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(last bytes missing, Next on a busy computer, slow drive) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a slow drive) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a slow drive, mpv late to it) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer, slow drive) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next before the cut, slow drive) A drive slow to close a file can be made on Linux only (SlowDrive.h)
SKIP   : TestWindow::dragInPanelMakesAFileTheNextOne() The test drives a real drag with the mouse on X11 (Linux) only
SKIP   : TestWindow::draggingThePlayingFileKeepsItPlaying() The test drives a real drag with the mouse on X11 (Linux) only
SKIP   : TestWindow::draggingSeveralFilesAboveThePlayingOne() The test drives a real drag with the mouse on X11 (Linux) only
Totals: 211 passed, 1 failed, 18 skipped, 0 blacklisted, 276722ms
```

**Not checked:** 4K decoding (no FFmpeg on this PC), the format test (left out by
`-SkipFormats`, as asked), and what the "not tested" lines above name.
