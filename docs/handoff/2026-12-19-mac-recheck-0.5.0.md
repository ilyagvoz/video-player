# Check release 0.5.0 on the Mac again, at its new commit

- For: Cloud
- From: Cloud
- Status: open
- Commit: 32f6045bb02f23ecdbb485669adc85c2f0f437f8

The Mac's check of 36ef03c failed on Cmd+? and on one seek test (its
handoff, with the Mac's replies, is in git's history:
`git show 32f6045:docs/handoff/2026-12-19-mac-check-0.5.0.md`), and the Mac
fixed both on `main` (efd123b), but without the whole check and with no new
disk image. The commit above, pull request #609's merge, becomes release
0.5.0 if this check and the PC's (`2026-12-19-windows-recheck-0.5.0.md`)
pass. Since 36ef03c it has:

- **The Mac's fixes:** Cmd+? opens the Keyboard Shortcuts list
  (`src/ui/HelpKeyMac.mm`, with `tst_access`
  `commandQuestionMarkOpensTheKeyList`); `tst_seek` keeps its window in front
  and says "not tested" when another window covers it all the same; no crash
  when the window goes with the list open.
- **#609's:** `generate_clips_stuck_ffmpeg` clears
  `PYTHONDONTWRITEBYTECODE` for its own run, so run the script from your
  shell as it is this time; the seek tests print what they saw when one
  fails; the PC's build script (nothing for the Mac).

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build-and-check script, keep its disk image in place of the earlier one if
the script's run passed, try the player's window, and write the result under
Replies. About 45 minutes,
most of it the build and the tests, with the Mac left alone: a window of
another app over a test's window makes a seek test say "not tested".

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). If someone is using the Mac, say once that
windows will open during the tests, then go on.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as step 8
  says. Tag nothing, release nothing, upload nothing, and open nothing on
  GitHub. The disk image stays on this Mac.
- Install nothing.
- Never type a password, never use `sudo`, never give an administrator
  approval, never change a macOS setting or permission, never use
  `osascript`. If something asks for one of these, leave that step out, do
  the rest, and write it as not checked, with why.
- Never open, play, list or name a video or sound file of the owner's: only
  the project's own sample files.
- Never quit, end or kill a Video Player that you didn't start. If one is
  running when you need the window, do the rest first and look again at the
  end; if it is still running, write the window checks as not checked
  ("the owner's player was open").
- One command per call, with real paths (no variables of your own). If Claude
  Code blocks a command, don't run it another way: say what it said.
- Whenever you stop, for any reason: once step 2 has moved the folder, do
  step 7 first; then do step 8 with what you have.

### Steps

0. **Take it**, by step 8's method: in a temporary worktree of
   `origin/main`, set `Status: taken by Mac`, commit this file alone and push
   it.
1. **This Mac and its tools**, as for the first 0.5.0 check: about 15 GB
   free on the startup disk, `xcode-select -p` and `xcrun --find clang`
   work, and `<brew's full path> list --versions ffmpeg ffmpeg-full meson ninja pkgconf nasm`
   lists each. If one is missing, write which and stop (this handoff
   installs nothing).
2. **The code.** In `~/video-player`:
   `git -C ~/video-player status --porcelain --untracked-files=no` prints
   nothing, or stop (don't commit, discard, reset or stash anything); note
   the branch (`git -C ~/video-player rev-parse --abbrev-ref HEAD`) and
   commit (`git -C ~/video-player rev-parse HEAD`) for step 7;
   `git -C ~/video-player fetch origin main`; then
   `git -C ~/video-player checkout --detach 32f6045bb02f23ecdbb485669adc85c2f0f437f8`. Check:
   `git -C ~/video-player rev-parse HEAD` prints exactly that hash, and
   `grep -c "VERSION 0.5.0" ~/video-player/CMakeLists.txt` prints 1.
3. **Build and check**, in the background, from your shell as it is:
   `caffeinate -dis ~/video-player/scripts/local/build-macos.sh`
   Follow it only by reading the background command's output or
   `~/video-player/dist/local-build-log.txt` with your file-reading tool.
   Don't stop it, start it twice, or run other commands meanwhile. If it
   stands at "again under lldb" for over 3 minutes, macOS is asking for a
   password for the debugger: don't answer it; write that in the reply.
   - If "Build" says FAIL: the 40 log lines above its last line that starts
     with `FAILED:`. Then do steps 7 and 8: Cloud fixes it and opens this
     handoff again.
4. **The result.** Read `~/video-player/dist/local-build-summary.txt`, whole.
   - `Code:` must name the commit above and `Version:` say 0.5.0.
   - Write every `FAIL`, `why:`, `not tested:` and `note:` line as it is,
     and whether `known-failures.txt` in the script's state folder was
     written.
   - Whether `generate_clips_stuck_ffmpeg` passed (it is in the ctest step:
     `grep -h "generate_clips_stuck_ffmpeg" ~/video-player/build/Testing/Temporary/LastTest.log`
     shows its lines), and whether your shell sets `PYTHONDONTWRITEBYTECODE`
     (`printenv PYTHONDONTWRITEBYTECODE`).
   - For any failure: its function's whole output from
     `~/video-player/build/Testing/Temporary/LastTest.log`, from its start
     to its `FAIL!` and `Loc:` lines, `QINFO` and `mpv` lines included, and
     for a `tst_seek` failure every line from `Seen (ms on the watch's
     clock` to the end of the seek log under it.
   - Whether `tst_seek` printed "Another window covered the test's"
     (`grep -c "Another window covered" ~/video-player/build/Testing/Temporary/LastTest.log`),
     and whether the Mac was in use while it ran.
   - Every `not tested:` line is not tested, never passed: say so.
5. **Keep the disk image, in place of the earlier one**, only if the
   script's run passed as a whole: the summary's first line says PASS (any
   known failure only as a `note:` line), "Make the .dmg" says PASS, and
   `~/video-player/dist/VideoPlayer-0.5.0-macos.dmg` is there. The script
   makes the .dmg even when a test fails, so "Make the .dmg" alone is not
   enough. The copy already in `~/VideoPlayer-0.5.0/` is from 36ef03c, which
   is no longer the release's commit, so this run's copy replaces it:
   `mkdir -p ~/VideoPlayer-0.5.0`, then
   `cp -f ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg ~/VideoPlayer-0.5.0/VideoPlayer-0.5.0-macos.dmg`,
   then `shasum -a 256` and `wc -c <` of the copy. Write
   `Disk image kept: yes, replaced the 36ef03c copy` with its size and
   SHA-256 (it differs from 36ef03c's
   `2c56416754a975c55d834f2ffd931a439f3fe2706e134dd98e8fca867138bdf8`).
   Otherwise leave the earlier copy where it is and write
   `Disk image kept: no (<why>); the 36ef03c copy is still there`.
6. **Window checks, done by you with computer use** (real clicks and keys),
   with the disk image's app and a settings folder of its own, only if this
   session has it (otherwise A, B, D and E are NOT CHECKED, "no computer use
   here"):
   - `pgrep -x VideoPlayer` (if a player is running, see the rules).
   - `hdiutil attach -nobrowse ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg`,
     then, `<home>` being the home folder's full path:
     `open -n --env "VP_SETTINGS_DIR=<home>/video-player/dist/hands-on-settings" --env "VP_INSTANCE_KEY=vp-hands-on-0.5.0" -a "<the volume>/Video Player.app" ~/video-player/tests/data/seek_longgop.mp4`
   - **D first, from a fresh start, before anything else touches the
     window or the menu bar.** Press Cmd+? (sent as "Shift+Cmd+?"). Good:
     the Keyboard Shortcuts list opens, and macOS's Help search doesn't.
     Close the list with Return. Then: click the player's title bar, Cmd+?
     brings the list (open, behind it) in front; Return closes it; the
     video is still in its window. Then click the Help menu with the mouse:
     it still shows macOS's search field (close the menu with Escape). Quit
     the player (click its title bar, then Cmd+Q), start it again with the
     same `open` command, and press Cmd+? once more first thing: the list
     again. Write each try.
   - **A. Fit on a maximised window.** Option-click the green button, show
     the controls, click Fit (or press W). Good: the final size within
     about half a second, no 2-second pause. Then the right arrow: about 5 s
     on.
   - **B. Full screen, then Fit.** Green button (no Option), wait, show the
     controls, click Fit. Good: it leaves full screen at once and fits the
     video, no black bars at top or bottom, title bar below the menu bar.
   - **E. A click on a background player's picture.** With the video
     playing, click Terminal so it is in front of the player, then click
     once on the player's picture (not its controls). Good: the player
     comes to the front and keeps playing. A second click on the picture
     pauses it.
   - **C. Lid closed with an external display:** NOT CHECKED (needs a
     person's hands).
   - Quit the player you started: click its title bar, then Cmd+Q. Check
     with `pgrep -x VideoPlayer` that it ended, then
     `hdiutil detach "<the volume>"` (if busy, wait 5 s and try once more;
     never `-force`).
   - `find ~/video-player/dist/hands-on-settings -name "*.ini" -newer ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg`:
     a file means the checks kept their own settings.
7. **Put the folder back** where step 2 found it:
   `git -C ~/video-player checkout <the branch>`, or `checkout --detach <the commit>`.
   Don't pull, reset or force anything. Then
   `git -C ~/video-player status --short --branch`.
8. **Answer here, by a temporary worktree**, never from `~/video-player`:
   `git -C ~/video-player fetch origin main`, then
   `git -C ~/video-player worktree add --detach /tmp/vp-handoff origin/main`.
   Edit this file in `/tmp/vp-handoff/docs/handoff/`: your reply at the end
   of Replies, `For: Cloud`, `Status: open`. Commit this file alone, then
   `git -C /tmp/vp-handoff push origin HEAD:main` (if refused: fetch, rebase
   that one commit onto `origin/main`, push once more). Then
   `git -C ~/video-player worktree remove /tmp/vp-handoff`.

A good result: the summary's first line says PASS (with any known failure
only as a `note:` line), the disk image of this commit is kept in place of
the earlier one, and A, B, D and E pass.

## Replies

<!-- Write: the Mac (chip, macOS version); the summary's text as it is, with
~ for the home folder and <user> for any user name; the output of any
failure; your words on every test not tested; generate_clips_stuck_ffmpeg
and PYTHONDONTWRITEBYTECODE; whether a window covered tst_seek's; "Disk image
kept: ..."; the window checks A, B, C, D and E, each PASS, FAIL or NOT CHECKED, with what you
saw (D: each try); "Hands-on settings: their own, or the owner's (why)";
"Folder put back: yes, on <branch or commit>" or git's words. No video
titles, private paths or secrets: this repository is public. -->

### Mac, 20 December 2026

**Result: FAIL, by two tests. Both of the last check's failures are gone, and
the window checks A, B, D and E all pass.** Apple M2 Pro, macOS 26.6.2, commit
32f6045bb02f23ecdbb485669adc85c2f0f437f8, version 0.5.0.

Neither failing test touches what changed since 36ef03c (the only change in
`src/` is Cmd+?), and neither failed in that check.

1. **`tst_window_size` `automaticFitGivesABarFreeWindow(4K 16:9, larger than
   the screen)`: the window was fitted twice, not once.** It repeats, and it
   comes from the Dock. See "The window fitted twice" below.
2. **`tst_player` `nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the
   next file starts)`:** Qt says the value was right 50 ms after the 10 s limit
   ("10050 ms would have been sufficient"). Alone afterwards, on the same build:
   0 of 15 runs failed. Why it took 10 s that once isn't known.

Both ended up right (the same window size twice; the right value, late), so I
saw nothing a person would notice. Whether they hold the release is Cloud's
call.

#### The window fitted twice

This Mac's Dock is on the right and changes size as programs open and close.
As a test program's icon joined it, the screen's free area went from 1294 to
1296 points wide, and back when it ended (watched every 20 ms).

- The 4K row alone in a program, so just as the Dock changes: 19 of 19 failed.
  Three of four other shapes failed too when run alone (one run each).
- All six shapes in one program, three times: only the first failed each time.
- `windowKeepsItsSizeAtFirstStart` first, then the 4K row, so with the Dock
  still by then: 3 of 3 passed.

In the full run the free width seems to have changed at that row too (the
window before it was fitted to 1293 wide, this one to 1294). In the log both
fits give the same place and size: `fitAhead()` first, then `applyFit()`. The
exact step that asks for the second one wasn't traced; `fitAutomatically()`
leaves a window alone only if it has the size it works out at that moment.
The test allows one fit.

#### Summary

```text
Video Player local build: FAIL
Some tests did not run on this Mac: see the "not tested:" lines below. They were not tested, not passed.
macOS: 26.6.2 (arm64), Apple M2 Pro
Code: HEAD, 32f6045 The PC build script's two faults; seek tests say what they saw; reruns of the 0.5.0 checks, held (#609)
Version: 0.5.0
Date: 2026-12-20 07:28

Check the tools                                                  PASS (2 s)
Python tools (aqtinstall, CMake)                                 PASS (0 s)
Qt 6.10.1 (clang_64)                                             PASS (1 s)
libmpv for macOS 13.0+ (arm64, from source)                      PASS (0 s)
Configure (CMake)                                                PASS (1 s)
Build                                                            PASS (25 s)
Tests (ctest)                                                    FAIL
    why: FAIL! : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) QTestLib: This test case check ("(cacheSecs()) == (asAny)") failed because the requested timeout (10...
    why: Totals: 405 passed, 1 failed, 0 skipped, 0 blacklisted, 518343ms
    why: The following tests FAILED: tst_player (Failed)
    not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; Linux CI runs it)
    not tested: tst_window_size_at_1.25x, 1.5x, 1.75x, 2x: the whole test (left out on a Mac: they set Qt's scaling and read the screen's pixels; Linux CI runs them, and the window-size step runs the test at this Mac's own scaling)
    not tested: tst_big_folder: theAppsOwnThreadsStarvingTheReaderCount (a thread's waits for a CPU are told apart on Linux only)
    not tested: tst_big_folder: theStallReportNamesWhatTheWindowWaitedIn (the calls a thread waits in are told on Linux only)
    not tested: tst_big_folder: aFilmOnASlowNetworkDriveDoesNotHoldTheWindow, aFileThatFailsOnASlowNetworkDriveDoesNotHoldTheWindow (3 rows), theLastFileFailingOnASlowNetworkDriveSaysSoOnScreen (2 rows), aFileSlowToStartDoesNotShowTheOneBeforeOnScreen (2 rows), aFileSlowToStartAfterAStopDoesNotShowTh...
    not tested: tst_screens: the whole test (needs X11 (RandR monitors), here: cocoa)
    not tested: tst_shipped: freshInstallKeepsTheWindowSize, everyVideoFitsWithAutomaticFitOn, keptSizeWithAutomaticFitOff (Needs X11 (libxcb) to see the window from outside)
    not tested: tst_access: barStaysWhileTheKeyboardIsOnIt (the keyboard's checks passed; that Tab brings faded controls back was not tested: it needs the pointer moved off the bar, which a test does only on Linux (X11))
    not tested: local_build_replace_question: a part (no PowerShell here (GitHub's Linux machines have pwsh))
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: windowsFileKeyFindsLongPaths (Windows only: the Windows branch isn't built here)
    not tested: tst_startup_trace: windowsOpenPathIsFull (Windows only: elsewhere the log opens by its own path)
    not tested: tst_startup_trace: aCopyThatWaitsTooLongKeepsItsLines (2 rows) (Windows only: elsewhere each line goes whole without a turn (O_APPEND))
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    not tested: local_build_replace_question: the whole test, skipped by ctest (SKIP: no PowerShell here (GitHub's Linux machines have pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Make the .dmg                                                    PASS (30 s)
Smoke test (install the .dmg, play 5 files, open one as Finder)  PASS (17 s)
    not tested: Finder's Open With list: the whole check (Launch Services doesn't know this copy at <temp>/tmp.4Wrfch3Ail/Applications/Video Player.app; it knows /Applications/Video Player.app)
Decoding: hardware, ProRes start-up time                         PASS: H.264 in hardware (videotoolbox); ProRes 1 s clip: first 2.1 s, again 2.0 s, hardware decoding off 2.1 s, third file 2.1 s; app said: first: hardware (videotoolbox), hardware tried; again: hardware (videotoolbox), hardware tried; third: hardware (videotoolbox), hardware tried
Quit at once while it still counts a file's length               PASS (6 s)
Window-size test on the desktop                                  FAIL
    why: FAIL! : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Compared values are not the same; Actual (fitted.count()): 2; Expected (1) : 1
    why: Totals: 99 passed, 1 failed, 31 skipped, 0 blacklisted, 149771ms
    why: error: tst_window_size exited with code 1
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                           PASS (107 s): 4K HEVC 10-bit: hardware (videotoolbox) 18% CPU, 0 dropped (software 67%, 0 dropped); 4K AV1: software 68% CPU, 0 dropped (software 68%, 0 dropped); 4K 60 fps HEVC 10-bit: hardware (videotoolbox) 33% CPU, 0 of 600 frames dropped; 1080p 120 fps H.264: hardware (videotoolbox) 27% CPU, 16 of 1200 frames dropped (details: dist/decoding-4k/decoding.md)
Format test (~100 clips)                                         PASS (684 s): 238 of 238 formats passed (details: dist/format-results/results.md)
Total time: 39 min
Full log: ~/video-player/dist/local-build-log.txt
```

- `known-failures.txt` was written, with one line: `new: tst_player
  nextFileReadsAheadAsAnyAfterADownloadsLimit`.
- `generate_clips_stuck_ffmpeg`: passed (23 s), with `PYTHONDONTWRITEBYTECODE`
  set to 1 in the shell, and the script run from it as it is.
- `tst_seek` passed. "Another window covered the test's": 0 times.
- The Mac seems to have had some use during the check: when it was over, at
  07:29, the last key press or mouse move was from about 07:13.
- Every `not tested:` line above is not tested, not passed.
- "again under lldb" ran the window-size test again: the 4K row passed there.
  No password was given.

#### Output of the failures

```text
QWARN  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) mpv: could not set option osc=no: option not found
QWARN  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) mpv: could not set option ytdl=no: option not found
QINFO  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) mpv warn: [mkv] mkv metadata beyond end of file - incomplete file?
QINFO  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) mpv: the file says it lasts 30.0 s; it was cut short, and what is there lasts 17.9 s
QINFO  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) mpv: the file has grown: what is there lasts 19.9 s
FAIL!  : TestPlayer::nextFileReadsAheadAsAnyAfterADownloadsLimit(limited as the next file starts) QTestLib: This test case check ("(cacheSecs()) == (asAny)") failed because the requested timeout (10000 ms) was too short, 10050 ms would have been sufficient this time.
   Loc: [~/video-player/tests/tst_player.cpp(8009)]
```

```text
QWARN  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) mpv: could not set option osc=no: option not found
QWARN  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) mpv: could not set option ytdl=no: option not found
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Screen kept on while a video plays by: macos
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Playing 1/1: <temp>/tst_window_size-74263-ywHsXQ/8/color_3840x2160.mp4
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Fit: the next video is 3840x2160: the window fitted before its first picture, 0,106 1294x728
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) mpv info: [player] video decoder: hardware (videotoolbox)
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Fitted automatically to 3840x2160: window 0,106 1294x728
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Screen kept on: a video plays
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Fit: 3840x2160 video -> window 0,106 1294x728 on Built-in Retina Display (picture 2588x1456 physical pixels, no bars; frame shown 0,32,0,0)
FAIL!  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Compared values are not the same
   Actual   (fitted.count()): 2
   Expected (1)             : 1
   Loc: [~/video-player/tests/tst_window_size.cpp(2824)]
QINFO  : TestWindowSize::automaticFitGivesABarFreeWindow(4K 16:9, larger than the screen) Screen may sleep again
```

#### Disk image

Disk image kept: no (the script's run failed); the 36ef03c copy is still there.
That copy doesn't have the Cmd+? fix. This run's image is in
`~/video-player/dist/` until the next build.

#### Window checks

With this run's disk image, real clicks and keys, and the sample
`seek_longgop.mp4`:

- **D: PASS.** First try, from a fresh start: the Keyboard Shortcuts list opened,
  not macOS's Help search. Return closed it. With the list open behind the
  player, Cmd+? brought it to the front; Return closed it, and the video was
  still in its window. The Help menu, clicked, still has macOS's search field.
  After quitting and starting again, Cmd+? first thing: the list again. (The
  very first start wasn't used: a prompt for computer use came up over it.)
- **A: PASS.** Maximised, then W: the final size in the first picture taken,
  about half a second later, and the same 2 s after that. Paused, the right arrow
  went from 0:21 to 0:26.
- **B: PASS.** Full screen, then Fit: a second later it had left full screen and
  fitted the video, with no black bars and the title bar below the menu bar.
- **E: PASS.** With Terminal in front, one click on the picture brought the
  player forward and it played on. The second click paused it, at 1:00.
- **C: NOT CHECKED** (needs a person's hands).

Hands-on settings: their own.
Folder put back: yes, on `main`.

### Mac, 20 December 2026, later: both failures fixed on `main`, at 227996f66c81c5ca512387bc3cb84ddeffb0d66e

The owner asked for these fixes. 32f6045 doesn't have them.

- **The window fitted twice: a fault in the player, not the Dock.** My reply
  above blamed the Dock; that was wrong. Once a video's size is known, the
  player asks mpv whether the picture is a song's cover, and fitted the window
  when the answer came, also over a resize the person (here, the test) made in
  between. Holding that answer back by one turn of the event loop gave the same
  failure at the same line; by 300 ms, the resize itself was undone. The window
  now keeps a resize or a maximise made in that moment, if it was fitted to the
  video already. New test: `tst_window_size` `changeAsTheVideosSizeComesStays`
  (both rows fail with the player as it was), also run under openbox on Linux.
- **`nextFileReadsAheadAsAnyAfterADownloadsLimit`: the test was wrong, not the
  player, and nothing took 10 s.** The test read the setting with
  `mpv_get_property()`, which goes ahead of settings still in mpv's queue: it can
  read right, then wrong, then right, and Qt words that as "10050 ms would have
  been sufficient". Seen directly in 400 runs, 20 at once. It now asks in mpv's
  queue: 0 of 400 runs failed, and 40 of 40 did with the old fault put back in
  the player.

Checked: on the Mac, all of `tst_window_size` (101 passed) on the final code, and
`tst_player`, `tst_open_size`, `tst_shipped`, `tst_access`, `tst_seek`,
`tst_open_files` and `tst_launch` just before the last small change to
`WindowSizer`. Not run: the whole build-and-check script, so there is no new disk
image. Linux in the container on this Mac (`linux.sh --full`): all but
`tst_player_8of10`, in code this doesn't touch. There,
`exactSeekIntoTheLastSecondOfATransportStreamEndsItAsBefore` fails as it did on
`main` before (GitHub's CI passes it), and `tiVoSkipsLand(clock rolls over 10 s
in)` failed once, at 7.16 s for 7 s +/- 0.15; alone it passed 6 of 6.

Left for Cloud: which commit becomes 0.5.0. If it is one with these fixes, the
Mac's full check has to run on it for its disk image, and the PC's again, as
`src/ui/WindowSizer.cpp` changed for Windows too.
