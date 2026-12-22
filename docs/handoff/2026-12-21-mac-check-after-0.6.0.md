# Check 0.7.0 on the Mac: the fixes since 0.6.0

- For: Cloud
- From: Cloud
- Status: open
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

### Mac, 22 December 2026: FAIL, one new Fit test fails every time; disk image not kept

Apple M2 Pro, macOS 26.6.2, at 035e1c674b2ac06a0adab2f449c5cfa92ec3cfdf (`Version: 0.7.0`).
The Mac was unlocked and left alone through both runs.

**The one release-blocking result:** `tst_window_size aFitDroppedInItsWaitForANormalWindowIsOver(from full screen)`
(#617) fails at line 3369: the Fit pressed in full screen is not dropped (`fitted.drops().size()` 0,
expected 1). Alone, that row failed **20 of 20** (each run about 14 s), so it is not chance. The
`from maximised` row passes. In the log, the second `toggleFullscreen()` during the Fit's wait for a
normal window changes nothing the sizer hears: the wait runs out ("window state changed after 2143 ms
(no word from the window system)") and the Fit is made, over the window, instead of being dropped.
On macOS a full-screen change in the middle of the exit animation seems not to be taken; whether the
app or the test has to change for the Mac is for you to decide. No code was changed here.

**Disk image kept: no** (the summary says FAIL, and the failure is not chance). The built image,
`~/video-player/dist/VideoPlayer-0.7.0-macos.dmg`, is left where the script put it, unchecked by hand.

#### The summary (`~/video-player/dist/local-build-summary.txt`)

```
Video Player local build: FAIL
Some tests did not run on this Mac: see the "not tested:" lines below. They were not tested, not passed.
macOS: 26.6.2 (arm64), Apple M2 Pro
Code: HEAD, 035e1c6 Version 0.7.0, with its release notes so far (#647)
Version: 0.7.0
Date: 2026-12-22 14:28

Check the tools                                                  PASS (2 s)
Python tools (aqtinstall, CMake)                                 PASS (1 s)
Qt 6.10.1 (clang_64)                                             PASS (0 s)
libmpv for macOS 13.0+ (arm64, from source)                      PASS (1 s)
Configure (CMake)                                                PASS (1 s)
Build                                                            PASS (30 s)
Tests (ctest)                                                    PASS (1172 s)
    not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; Linux CI runs it)
    not tested: tst_window_size_at_1.25x, 1.5x, 1.75x, 2x: the whole test (left out on a Mac: they set Qt's scaling and read the screen's pixels; Linux CI runs them, and the window-size step runs the test at this Mac's own scaling)
    not tested: tst_big_folder: theAppsOwnThreadsStarvingTheReaderCount (a thread's waits for a CPU are told apart on Linux only)
    not tested: tst_big_folder: theStallReportNamesWhatTheWindowWaitedIn (the calls a thread waits in are told on Linux only)
    not tested: tst_big_folder: aFilmOnASlowNetworkDriveDoesNotHoldTheWindow, aFileThatFailsOnASlowNetworkDriveDoesNotHoldTheWindow (3 rows), theLastFileFailingOnASlowNetworkDriveSaysSoOnScreen (2 rows), aFileSlowToStartDoesNotShowTheOneBeforeOnScreen (2 rows), aFileSlowToStartAfterAStopDoesNotShowTh...
    not tested: tst_screens: the whole test (needs X11 (RandR monitors), here: cocoa)
    not tested: tst_shipped: freshInstallKeepsTheWindowSize, everyVideoFitsWithAutomaticFitOn, keptSizeWithAutomaticFitOff (Needs X11 (libxcb) to see the window from outside)
    not tested: tst_access: barStaysWhileTheKeyboardIsOnIt (the keyboard's checks passed; that Tab brings faded controls back was not tested: it needs the pointer moved off the bar, which a test does only on Linux (X11))
    not tested: local_build_open_player: a part (no PowerShell here (GitHub's Linux machines have pwsh))
    not tested: local_build_replace_question: a part (no PowerShell here (GitHub's Linux machines have pwsh))
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: windowsFileKeyFindsLongPaths (Windows only: the Windows branch isn't built here)
    not tested: tst_startup_trace: windowsOpenPathIsFull (Windows only: elsewhere the log opens by its own path)
    not tested: tst_startup_trace: aCopyThatWaitsTooLongKeepsItsLines (2 rows) (Windows only: elsewhere each line goes whole without a turn (O_APPEND))
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    not tested: local_build_replace_question: the whole test, skipped by ctest (SKIP: no PowerShell here (GitHub's Linux machines have pwsh))
    not tested: local_build_open_player: the whole test, skipped by ctest (SKIP: no PowerShell here (GitHub's Linux machines have pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Make the .dmg                                                    PASS (27 s)
Smoke test (install the .dmg, play 5 files, open one as Finder)  PASS (17 s)
    not tested: Finder's Open With list: the whole check (Launch Services doesn't know this copy at <temp> Player.app; it knows /Applications/Video Player.app)
Decoding: hardware, ProRes start-up time                         PASS: H.264 in hardware (videotoolbox); ProRes 1 s clip: first 2.1 s, again 2.1 s, hardware decoding off 2.1 s, third file 2.0 s; app said: first: hardware (videotoolbox), hardware tried; again: hardware (videotoolbox), hardware tried; third: hardware (videotoolbox), hardware tried
Quit at once while it still counts a file's length               PASS (6 s)
Window-size test on the desktop                                  FAIL
    why: FAIL! : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Compared values are not the same; Actual (fitted.drops().size()): 0; Expected (1) : 1
    why: Totals: 125 passed, 1 failed, 33 skipped, 0 blacklisted, 205692ms
    why: error: tst_window_size exited with code 1
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins, aFitDroppedInItsLookIsOver (2 rows) (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                           PASS (107 s): 4K HEVC 10-bit: hardware (videotoolbox) 19% CPU, 0 dropped (software 66%, 0 dropped); 4K AV1: software 64% CPU, 0 dropped (software 64%, 0 dropped); 4K 60 fps HEVC 10-bit: hardware (videotoolbox) 33% CPU, 1 of 600 frames dropped; 1080p 120 fps H.264: hardware (videotoolbox) 30% CPU, 8 of 1200 frames dropped (details: dist/decoding-4k/decoding.md)
VR flat view: speed                                              PASS (21 s): 8K VR180 side by side, 60 fps HEVC 10-bit: found VR180 side by side; decoder hardware (videotoolbox); 59.9 of 60 frames a second drawn, 0 of 479 dropped; a turn, paused half a second after a key frame: 10 ms middle, 10 ms slowest of 8; turning while playing: 59.5 frames a second drawn, 0 dropped (details: dist/vr-speed/vr-speed.md)
Format test (~100 clips)                                         PASS (688 s): 238 of 238 formats passed (details: dist/format-results/results.md)
Total time: 42 min
Full log: ~/video-player/dist/local-build-log.txt
```

#### The failed function's output (step 3)

```
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Screen kept on while a video plays by: macos
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Playing 1/1: ~/video-player/tests/data/color_1920x804.mp4
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) mpv info: [player] video decoder: hardware (videotoolbox)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Screen kept on: a video plays
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: looking for black bars in the picture (frames 1920x804)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: bars: 1 frames in 51 ms: trim 0,0,0,0 (no bar can be: each edge shows picture in a frame)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: picture ready (no bars to trim)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: 1920x804 video -> window 0,199 1292x541 on Built-in Retina Display (picture 2584x1082 physical pixels, no bars; frame shown 0,32,0,0)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: bars: done after 1 frames, 61 ms (no trim)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: undone, back to 40,90 820x380
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Full screen: 0,30 1352x848
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: window state changed after 2143 ms (no word from the window system)
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Fit: 1920x804 video -> window 0,199 1292x541 on Built-in Retina Display (picture 2584x1082 physical pixels, no bars; frame shown 0,32,0,0)
FAIL!  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Compared values are not the same
QINFO  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Screen may sleep again
```

#### The window-size step's lines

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
FAIL!  : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from full screen) Compared values are not the same
PASS   : TestWindowSize::aFitDroppedInItsWaitForANormalWindowIsOver(from maximised)
Totals: 125 passed, 1 failed, 33 skipped, 0 blacklisted, 205692ms
```

ctest (step 3):

```
20/57 Test #51: tst_odd_names ....................   Passed    9.39 sec
22/57 Test  #7: tst_vr_view ......................   Passed    0.83 sec
34/57 Test #15: tst_open_size ....................   Passed    2.24 sec
PASS   : TestPlayer::aTurnedViewStillEnds()
```

#### Step 5: the full run (`test.sh --full`)

```
100% tests passed, 0 tests failed out of 17
95% tests passed, 2 tests failed out of 42
	 27 - pc_kit_explorer_open (Skipped)
	 30 - local_build_replace_question (Skipped)
	 31 - local_build_open_player (Skipped)
	 47 - tst_window (Failed)
	 48 - tst_window_size (Failed)
exit code 1
```

Did not run (skipped by ctest): `pc_kit_explorer_open`, `local_build_open_player`, `local_build_replace_question`.

`tst_window`'s own lines:

```
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the picture) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the open playlist) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::dropFromAnotherAppTakesTheKeyboard(on the open playlist's hint) Needs X11 and tests/tools/drop_source (Linux)
SKIP   : TestWindow::altEnterInThePlaylistIsFullscreen() Alt+Enter is a Windows and Linux key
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
FAIL!  : TestWindow::seekBarTimeTipLeavesTheTimeAndNameClear() 'tip()' returned FALSE. ()
FAIL!  : TestWindow::seekBarTimeTipFollowsANewLength() 'tip() && tip()->text() == timeThere()' returned FALSE. ()
SKIP   : TestWindow::pictureDrawnDirectlyWithTheControlsOverIt() This system drops mouse moves over a window that lets the mouse through (macOS): the controls never go over mpv's own window here (pointerOverAPlayingPictureBringsTheControlsBack)
SKIP   : TestWindow::controlsComeOverAPausedPicture() This system drops mouse moves over a window that lets the mouse through (macOS): the controls never go over mpv's own window here (pointerOverAPlayingPictureBringsTheControlsBack)
FAIL!  : TestWindow::directDrawingCanBeLimited(off) 'QTest::qWaitFor([&] { return moves.count > movesBefore; }, 5000)' returned FALSE. ()
SKIP   : TestWindow::volumePopupGivesTheWholeDelayHoweverTheLeavingIsSeen() The pointer can't be moved here (on a Mac: Terminal may not control this computer)
SKIP   : TestWindow::volumePopupGivesTheWholeDelayAfterComingBack() The pointer can't be moved here (on a Mac: Terminal may not control this computer)
SKIP   : TestWindow::dragInPanelMakesAFileTheNextOne() The test drives a real drag with the mouse on X11 (Linux) only
SKIP   : TestWindow::draggingThePlayingFileKeepsItPlaying() The test drives a real drag with the mouse on X11 (Linux) only
SKIP   : TestWindow::draggingSeveralFilesAboveThePlayingOne() The test drives a real drag with the mouse on X11 (Linux) only
Totals: 204 passed, 3 failed, 23 skipped, 0 blacklisted, 290551ms
```

Each failure run alone 20 times (`~/video-player/build/bin/<test> <function>`):

- `tst_window_size aFitDroppedInItsWaitForANormalWindowIsOver:from full screen`: 0 of 20 passed (above).
- `tst_window seekBarTimeTipLeavesTheTimeAndNameClear`: 20 of 20 passed.
- `tst_window directDrawingCanBeLimited`: 20 of 20 passed.
- `tst_window seekBarTimeTipFollowsANewLength`: 1 of 20 passed, then 1 of 20 again (2 of 40). Each
  failure is at its first check, line 5930: no tool tip shows after `QCursor::setPos()` onto the
  seek bar (`'tip() && tip()->text() == timeThere()' returned FALSE`), after about 15 s. Nothing in
  `src/ui/ControlBar*` or this test changed since 0.6.0 (6763424), so this is not new in 0.7.0; it
  may be how macOS reports a pointer moved by a program. A passing run takes under 1 s.

#### F and V by hand

NOT CHECKED, both: the build's own player was started as step 4 says, but the request to control its
window got no answer, so nothing was clicked or pressed. The player I started (its own id) was ended
by its id, and `ps -p` showed it gone.

Folder put back: yes, on `main`.
