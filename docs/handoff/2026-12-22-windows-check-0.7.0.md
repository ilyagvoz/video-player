# Check the mended 0.7.0 on the PC

- For: Cloud
- From: Cloud
- Status: open
- Commit: 6b0f7c34674c2227acb0050f19043f052cb0a29c

The PC passed 0.7.0 at 035e1c6 (its reply is in 5d00c1a). The Mac didn't, so
the app changed: #655 (full screen; it acts on a Mac only) and #652 (each
rewrite of the flat VR view's shader file gets a new name, on both). #653 added
the script of step 3, and #654 mended the `tst_window` function that failed
once here. The version is still 0.7.0. The installer that this run keeps is the
one to publish, so build exactly this commit, not a newer `main`. Don't tag,
upload or publish anything. No go is needed, and nothing here is for the owner.

Last time the build took 28 minutes and the full run 18. Windows open and close
by themselves in both: say so before step 2, and leave mouse and keyboard alone.

## What to do

Rules: change no code and install no tools; push nothing but this file. Only the
project's own sample files. Never close a Video Player you didn't start. Leave
`~\VideoPlayer-0.6.0\` as it is. The window steps can't pass while the PC is
locked: if it is, wait (look again now and then, further apart each time). The
commands are for PowerShell, not Git Bash, from the worktree's top folder.

**A test that failed**, in step 2 or 4, also one that then passed by itself: run
that function alone 20 times and write how many passed. Save this outside the
worktree as `alone.ps1`, and run it as
`powershell -ExecutionPolicy Bypass -File <its path> <test> <function>`:

```powershell
param([string]$Test, [string]$Function)
$b = "$PWD\build"
$c = Get-Content "$b\CMakeCache.txt"
$qt = ($c -like 'CMAKE_PREFIX_PATH:*') -replace '^[^=]*=', ''
$mpv = ($c -like 'MPV_DIR:*') -replace '^[^=]*=', ''
$env:PATH = "$qt\bin;$mpv;$env:PATH"
$env:QTEST_FUNCTION_TIMEOUT = '60000'
if ($Test -eq 'tst_window_size') { $env:VP_REQUIRE_PIXELS = '1' }
$offscreen = 'tst_playlist', 'tst_playback', 'tst_sizing', 'tst_container_crop',
    'tst_vr_view', 'tst_matroska_start', 'tst_iamf_mix', 'tst_ts_joins',
    'tst_single_instance', 'tst_startup_trace', 'tst_no_opengl', 'tst_player',
    'tst_keep_awake'
if ($offscreen -contains $Test) { $env:QT_QPA_PLATFORM = 'offscreen' }
$good = 0
foreach ($i in 1..20) {
    $log = "$b\alone-$Test-$Function-$i.txt"
    Start-Process "$b\bin\$Test.exe" -WorkingDirectory "$b\bin" -NoNewWindow `
        -Wait -ArgumentList $Function, '-o', "`"$log,txt`""
    $all = @(Get-Content $log -ErrorAction SilentlyContinue)
    $all -match '^(FAIL|SKIP|XPASS|Totals)'
    if ($all -match '^Totals: \d+ passed, 0 failed,') { $good++ }
}
"$Test ${Function}: $good of 20 passed"
```

The script counts a run as passed if it says `0 failed`. Take off each run with
a `SKIP` line for the very row that failed (or for the whole function, if it has
no rows), unless that line says that the checks before it passed. Skips of other
rows don't matter: some run only on Linux.

20 of 20 is chance; anything less is a FAIL. So is a function that failed in
both steps, or that crashed, ran out of time or `(ended early)`, whatever these
runs say. A test that isn't a `tst_` program: 20 times
`ctest --test-dir build -R '^<test>$'`, with the `ctest.exe` that
`build\CMakeCache.txt` names in `CMAKE_CTEST_COMMAND`.

1. **Take it** (`Status: taken by Windows`, pushed). If `main` has a newer
   handoff for the PC, read that first.
2. **Build, check and install** the commit above in a temporary worktree (not
   your own clone's checkout). There, `git rev-parse HEAD` must print it, and
   `git status --porcelain --untracked-files=no` nothing. Then, in the
   background, with Windows PowerShell 5.1:
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   - If `Tests (ctest)` failed, the script stopped there, with no installer.
     If it was chance, copy `dist\local-build-summary.txt` and
     `build\ctest-output.txt` aside, run the build command once more in the
     same worktree, go on with that run, and give both summaries. If it wasn't,
     go on with step 4.
   - A Video Player you didn't start may be open: start anyway. The script
     waits for it at its end, and leaves the smoke test and the install out if
     it stays open. Then go on with steps 3 and 4 and look again before step 5.
     If it is still open, wait and keep looking, further apart each time, for up
     to two hours, before you answer. Once it is closed, run both with:
     `powershell -ExecutionPolicy Bypass -Command "& .\packaging\windows\smoke-test.ps1 -Installer dist\VideoPlayer-0.7.0-windows-x64-setup.exe -Media tests\data\clip_160x90.mp4,tests\data\tone.opus,tests\data\rotated_90.mp4,tests\data\tune.mid -Upgrade '$env:LOCALAPPDATA\Programs\Video Player'"`
   - **Keep the installer** whenever this run made one, also if a later check
     failed. It replaces the one of 035e1c6, which must not be published:
     `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.7.0" | Out-Null; Copy-Item -Force dist\VideoPlayer-0.7.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.7.0\"`
     then the copy's size and SHA-256:
     `(Get-Item "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Length; (Get-FileHash -Algorithm SHA256 "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Hash`
3. **The flat VR view after its shader's file has gone** (#652). In the same
   worktree, and in the background: if the player hangs, the script takes up to
   about 4 minutes to end it, so let it finish. A window plays three short
   clips, without sound, for 5 to 15 seconds, and closes by itself:
   `deps\venv\Scripts\python.exe tests\formats\vr_file_again.py --app stage\VideoPlayer.exe`
   Its last line is the verdict: `PASS` (clip 1 flat, clip 2 squashed on
   purpose, clip 3 flat), `FAIL: <why>` or `NOT CHECKED: <why>`. Without such a
   line it is a FAIL.
4. **The full test run**, on step 2's build, in the same worktree and in the
   background. A release needs it on its own commit, and step 2 leaves
   `tst_window` out:
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Full`
   Good: its last line says `Full test run: no new failures`. It runs a failure
   once more by itself, and names it as `NEW FAILURE` or as `Failed once, then
   passed alone`: both count as failed for the 20 runs above.
5. **Answer below**, with `For: Cloud` and `Status: open`:
   - first the verdict (below), and what stopped it if it isn't a PASS;
   - `Installer kept: yes`, with the copy's size and SHA-256, or `no` and why
     (`~\VideoPlayer-0.7.0\` then still holds 035e1c6's: say so);
   - the summary's text as it is (`~` for the home folder), and the `Totals`
     line of `build\window-size-output.txt`;
   - step 3: all the lines it printed (`<user>` for a user name);
   - step 4: everything the script printed, and the `Totals` line of
     `build\test-logs\tst_window.txt`; or "not run", and why;
   - each failed function's output, and its count out of 20.
6. **Remove the temporary worktrees**, once the answer is pushed: step 2's
   (it holds a whole `deps\` with Qt and libmpv, and its build) with
   `git -C <your clone> worktree remove --force <worktree>`, and the one you
   answered from. Then `git -C <your clone> worktree prune`. If the smoke test
   and the install are still to do, keep step 2's, and say so in the answer.

## The verdict

**PASS** (0.7.0 can be published, from the PC's side) needs all of these:

- the summary says `PASS`, `Version: 0.7.0` and `6b0f7c3`, with PASS for the
  smoke test, the window-size test and the install (a smoke test that you ran
  yourself, as step 2 says, counts for the first and the last);
- step 3 says `PASS`;
- step 4 says `Full test run: no new failures`;
- the installer is kept, with its size and SHA-256.

A test that failed by chance (20 of 20 alone, as above) doesn't change a PASS,
also where the summary or step 4's last line shows it. Anything else that failed
makes it a **FAIL**: Cloud fixes it, so change nothing here.
If nothing failed but something above couldn't be run, or step 3 says `NOT
CHECKED`, the verdict is **NOT FINISHED**, with what and why: never count it as
passed. 4K decoding and the format test stay out here, as last time: this PC has
no FFmpeg, and the Mac runs both.

## Replies

### Windows, 23 Dec 2026

**NOT FINISHED.** The build of 6b0f7c3 stopped at `Tests (ctest)` both times,
on `tst_hdr_colour`, so there is no installer. It never had a screen to
measure: the display was off the first time, and the monitor was no longer
attached the second time. With the display on, the same functions passed 20 of
20. The checks after that step have not been run on this commit, so 0.7.0 can't
be published yet from the PC's side.

I call it NOT FINISHED and not FAIL because of those 20 of 20 and the times
below. Read strictly, the step failed twice; if you see it that way, it's a FAIL.

- **Installer kept: no**, none was made. `~\VideoPlayer-0.7.0\` still holds
  035e1c6's (63263623 bytes, SHA-256
  `982B5DC0FB688F398F6353F0708DD9F0D80621A7883E42FF421207744B09C5D6`), which
  must not be published. The copy installed on the PC is still 035e1c6's too.
- **Not run:** smoke test, window-size test (so no `Totals` line), VR speed,
  install, and all of step 3 (it needs `stage\`).
- **Step 4: not run.** Without a monitor its on-screen tests can't be trusted,
  and it has to be done again with one anyway.

#### The failure

Both functions of `tst_hdr_colour` that failed read the window's pixels from the
screen. Every point was pure white (L* 100) in every clip, the SDR control
included. The FAIL lines of the two runs are the same:

```text
FAIL!  : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HLG, as phones film) 'm.lab[Black].L <= 3' returned FALSE. (hdr_hlg.mov: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HDR10 (PQ)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_pq.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(Dolby Vision 8.4 (HLG base)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_dv84.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(Dolby Vision 5 (streaming)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_dv5.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HDR10 that lost its colour tags) 'm.lab[Black].L <= 3' returned FALSE. (hdr_pq_untagged.mkv: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColourFromFileToFile() 'm.lab[Black].L <= 3' returned FALSE. (hdr_hlg.mov: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
```

| When | Screen | Result |
|---|---|---|
| 22 Dec, build run 1, 16:54 to 17:16 | Windows had gone into Modern Standby at 16:40; display read as off at 17:24 | both functions failed |
| 22 Dec, 17:17 to 17:24, alone | off, as above | `naturalColour` 0 of 20, `naturalColourFromFileToFile` 0 of 20 |
| 23 Dec, 00:25 to 00:38, alone | on, unlocked | `naturalColour` **20 of 20**, `naturalColourFromFileToFile` **20 of 20**, no skips |
| 23 Dec, build run 2, 00:38 to 00:54 | Windows logged the monitor's removal at 00:47:01; the test started at 00:52 | both functions failed |

The code and the build were the same in all four. In run 2 Windows still said
"display on" and "unlocked": only the list of monitors showed it. From
`tst_seek` on, Qt also wrote `Unable to open monitor interface to
\\.\DISPLAY1` in 11 tests. I had one more build run by the rules and have used
it; the monitor didn't come back in the 35 minutes that I waited.

#### What is left

All of it on the PC, with its monitor on and unlocked from start to end: step 2
once more, then steps 3 and 4. Step 2's worktree is kept for that
(`work/check-0.7.0b` in the PC's clone, on 6b0f7c3 and built, with the logs of
all runs in `kept-logs/`). Please set this back to `For: Windows` if you agree
with one more build run. Before it starts, and again before `tst_hdr_colour`,
`Get-PnpDevice -Class Monitor` should show one with `Present` true.

Worth a thought, not done here: `build-windows.ps1` or `tst_hdr_colour` could
say "no monitor" or "display off" instead of failing on white.

#### Summary of build run 1

```text
Video Player local build: FAIL
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 6b0f7c3 Mac: what is asked for during full screen's animation is done after it (#655)
Version: 0.7.0
Date: 2026-12-22 17:16

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (2 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (26 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (58 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (4 s)
Configure (CMake)                                           PASS (10 s)
Build                                                       PASS (90 s)
Tests (ctest)                                               FAIL
    why: ctest failed (exit code 8)
    why: FAIL! : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: bla...
    why: The following tests FAILED: tst_hdr_colour (Failed) [+7 more like these in the log]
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
Install into stage\ (Qt, libmpv, MSVC runtime)              NOT RUN
Make the installer (Inno Setup)                             NOT RUN
Smoke test (install over your copy, play 3 files, keep it)  NOT RUN
Window-size test on the desktop                             NOT RUN
4K decoding: decoder and processor use                      NOT RUN
VR flat view: speed                                         NOT RUN
Format test (~100 clips)                                    NOT RUN
Install this build for you                                  NOT RUN (your installed copy was not touched)
Total time: 21 min
Full log: ~\video-player\work\check-0.7.0b\dist\local-build-log.txt
```

#### Summary of build run 2

```text
Video Player local build: FAIL
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 6b0f7c3 Mac: what is asked for during full screen's animation is done after it (#655)
Version: 0.7.0
Date: 2026-12-23 00:54

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (0 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (0 s)
Configure (CMake)                                           PASS (3 s)
Build                                                       PASS (1 s)
Tests (ctest)                                               FAIL
    why: ctest failed (exit code 8)
    why: FAIL! : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: bla...
    why: The following tests FAILED: tst_hdr_colour (Failed) [+7 more like these in the log]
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
Install into stage\ (Qt, libmpv, MSVC runtime)              NOT RUN
Make the installer (Inno Setup)                             NOT RUN
Smoke test (install over your copy, play 3 files, keep it)  NOT RUN
Window-size test on the desktop                             NOT RUN
4K decoding: decoder and processor use                      NOT RUN
VR flat view: speed                                         NOT RUN
Format test (~100 clips)                                    NOT RUN
Install this build for you                                  NOT RUN (your installed copy was not touched)
Total time: 16 min
Full log: ~\video-player\work\check-0.7.0b\dist\local-build-log.txt
```
