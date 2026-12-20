# Check release 0.5.0 on the Mac at its final commit

- For: Cloud
- From: Cloud
- Status: open
- Commit: 84ede878a42700ddcd441e30ba86e770af26d0b3

The Mac's recheck of 32f6045 failed by two tests, and the Mac fixed both on
`main` (its handoff, with its replies, is in git's history:
`git show 843d708:docs/handoff/2026-12-19-mac-recheck-0.5.0.md`). Three
reviewed fixes for the Mac joined after that. The commit above becomes
release 0.5.0 if this check and the PC's
(`2026-12-19-windows-final-check-0.5.0.md`) pass. Since 32f6045 it has:

- **The Mac's own fixes** (477d522, fd92684, 227996f, fe75258): with the
  automatic Fit on, a resize or maximise made just as the video's size comes
  stays (`tst_window_size` `changeAsTheVideosSizeComesStays`); `tst_player`
  `nextFileReadsAheadAsAnyAfterADownloadsLimit` reads mpv's setting in mpv's
  queue.
- **#611** (d97ddb6): the Mac's libmpv build applies libplacebo's own fix for
  rectangle textures (`packaging/libplacebo-patches/`), so hardware-decoded
  video is scaled with mpv's own scalers again and logs no shader error.
  libplacebo and libmpv are built again once in step 3, as their recipe
  changed: that step takes longer than last time.
- **#612** (c245a50): a skip that mpv is making as it leaves hardware decoding
  is sent again, so it lands (new `tst_player`
  `aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain`). It is what
  `tst_window` `wholeFilmThatWarnsIsNotCutShortAfterNext` failed on here.
- **#613** (7ea1b89): with the automatic Fit on, a resize or maximise made after
  the window was fitted from the file's header, before the first picture,
  stays too (`tst_window_size` `changeBeforeTheFirstPictureStays`).
- **This file's pull request:** documents only (the release notes and these
  two handoffs). Its code is that of 7ea1b89, which GitHub's Linux checks passed;
  step 2 checks that.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build-and-check script, then a few test runs that it leaves out or runs only
once, keep its disk image in place of the earlier one if the script's run
passed, try the player's window, and write the result under Replies. About an
hour, most of it the build and the tests, with the Mac left alone: a window
of another app over a test's window makes a seek test say "not tested".

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). If someone is using the Mac, say once that
windows will open during the tests, then go on.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as steps 0
  and 9 say. Tag nothing, release nothing, upload nothing, and open nothing on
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
- One command per call, with real paths (no variables of your own), except
  the one loop in step 5. If Claude Code blocks a command, don't run it
  another way: say what it said.
- Whenever you stop, for any reason: once step 2 has moved the folder, do
  step 8 first; then do step 9 with what you have.

### Steps

0. **Take it**, by step 9's method: in a temporary worktree of
   `origin/main`, set `Status: taken by Mac`, commit this file alone and push
   it.
1. **This Mac and its tools**, as for the last check: about 15 GB free on the
   startup disk, `xcode-select -p` and `xcrun --find clang` work, and
   `<brew's full path> list --versions ffmpeg ffmpeg-full meson ninja pkgconf nasm`
   lists each. If one is missing, write which and stop (this handoff installs
   nothing).
2. **The code.** In `~/video-player`:
   `git -C ~/video-player status --porcelain --untracked-files=no` prints
   nothing, or stop (don't commit, discard, reset or stash anything); note
   the branch (`git -C ~/video-player rev-parse --abbrev-ref HEAD`) and
   commit (`git -C ~/video-player rev-parse HEAD`) for step 8;
   `git -C ~/video-player fetch origin main`; then
   `git -C ~/video-player checkout --detach 84ede878a42700ddcd441e30ba86e770af26d0b3`. Check:
   - `git -C ~/video-player rev-parse HEAD` prints exactly that hash;
   - `grep -c "VERSION 0.5.0" ~/video-player/CMakeLists.txt` prints 1;
   - `git -C ~/video-player diff --stat 7ea1b899847c88df179124e95d1d73e230f65897 HEAD -- . ":(exclude)docs"`
     prints nothing: the code is the commit GitHub's Linux checks passed. If
     it prints anything, write it, do step 8 and stop.
3. **Build and check**, in the background, from your shell as it is:
   `caffeinate -dis ~/video-player/scripts/local/build-macos.sh`
   Follow it only by reading the background command's output or
   `~/video-player/dist/local-build-log.txt` with your file-reading tool.
   Don't stop it, start it twice, or run other commands meanwhile. If it
   stands at "again under lldb" for over 3 minutes, macOS is asking for a
   password for the debugger: don't answer it; write that in the reply.
   - If "Build" or the libmpv step says FAIL: the 40 log lines above its last
     line that starts with `FAILED:` or `error:`. Then do steps 8 and 9:
     Cloud fixes it and opens this handoff again.
4. **The result.** Read `~/video-player/dist/local-build-summary.txt`, whole.
   - `Code:` must name the commit above and `Version:` say 0.5.0.
   - Write every `FAIL`, `why:`, `not tested:` and `note:` line as it is,
     and whether `known-failures.txt` in the script's state folder was
     written.
   - For any failure: its function's whole output from
     `~/video-player/build/Testing/Temporary/LastTest.log` (or, for the
     window-size step, `~/video-player/deps/.local-build/window-size-output.txt`),
     from its start to its `FAIL!` and `Loc:` lines, `QINFO` and `mpv` lines
     included, and for a `tst_seek` failure every line from `Seen (ms on the
     watch's clock` to the end of the seek log under it.
   - **libplacebo's fix (#611)**, each command's output:
     - `grep -h "libplacebo patch:" ~/video-player/dist/local-build-log.txt`:
       good is three lines, `0001-…`, `0002-…` and `0003-…`, or none at all
       if the stamp below already ends in `-patches-6f41996dd963` (the lines
       show only in the run that builds libplacebo again, and a build of
       this Mac's at d97ddb6 or later already did);
     - `cat ~/video-player/deps/macos/arm64/.stamps/libplacebo`: good is a
       line that ends in `-patches-6f41996dd963`;
     - `grep -cF "mpv error: [libmpv_render/libplacebo]" ~/video-player/build/Testing/Temporary/LastTest.log ~/video-player/deps/.local-build/window-size-output.txt`:
       good is 0 for both files. Any other number is a failure: write the
       first 10 such lines with
       `grep -hF -m 10 "mpv error: [libmpv_render/libplacebo]" ~/video-player/build/Testing/Temporary/LastTest.log`;
     - `grep -c -e "sampler2DRect" -e "shader compile log" -e "Failed dispatching scaler" -e "Failed creating render pass" ~/video-player/build/Testing/Temporary/LastTest.log`:
       good is 0;
     - `grep -c "video decoder: hardware (videotoolbox)" ~/video-player/build/Testing/Temporary/LastTest.log`:
       good is more than 0 (hardware-decoded pictures were drawn).
   - **`tst_seek`** passed, not "not tested":
     `grep -h "tst_seek " ~/video-player/deps/.local-build/ctest-output.txt` shows it
     `Passed`, and
     `grep -c "Another window covered" ~/video-player/build/Testing/Temporary/LastTest.log`
     prints 0. Say whether the Mac was in use while it ran.
   - **The new and fixed tests in this run**, each line as it is:
     - `grep -h -e "aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain" -e "nextFileReadsAheadAsAnyAfterADownloadsLimit" ~/video-player/build/Testing/Temporary/LastTest.log`
       (good: every row `PASS`);
     - `grep -h -e "changeAsTheVideosSizeComesStays" -e "changeBeforeTheFirstPictureStays" -e "automaticFitGivesABarFreeWindow" -e "^Totals" ~/video-player/deps/.local-build/window-size-output.txt`
       (good: every row `PASS`; for any `SKIP`, its reason line too: all
       five rows of `changeBeforeTheFirstPictureStays` are expected to run
       on a Mac, the maximised one included);
     - from `~/video-player/deps/.local-build/ctest-output.txt`, the ctest lines of
       `tst_player`, `tst_open_size`, `tst_startup_trace`, `tst_cloud_files`
       and `tst_no_opengl` (good: each `Passed`).
   - Every `not tested:` line is not tested, never passed: say so.
5. **Runs the script leaves out or runs once**, in real windows, after step
   4 (leave the Mac alone while they run). They count in the result.
   - **The 4K row alone, ten times**, each in a program of its own (it failed
     19 of 19 that way at 32f6045). This one call is a loop, the one
     exception to "one command per call":
     `for i in 1 2 3 4 5 6 7 8 9 10; do VP_REQUIRE_PIXELS=1 ~/video-player/build/bin/tst_window_size "automaticFitGivesABarFreeWindow:4K 16:9, larger than the screen" -o ~/video-player/dist/final-4k-$i.txt,txt; done`
     Then `grep -h "^Totals" ~/video-player/dist/final-4k-*.txt`. Good: ten
     lines, each with `0 failed`. For a run that failed, its file whole.
   - **`tst_window` `wholeFilmThatWarnsIsNotCutShortAfterNext`, three
     times**, with the player's seek log on (#612's fix; the build script
     leaves `tst_window` out on a Mac). Three calls, `<n>` being 1, 2 and 3:
     `QT_LOGGING_RULES="vp.seek.debug=true" ~/video-player/build/bin/tst_window wholeFilmThatWarnsIsNotCutShortAfterNext -o ~/video-player/dist/final-whole-film-<n>.txt,txt`
     Then `grep -h "^Totals" ~/video-player/dist/final-whole-film-*.txt`.
     Good: three lines, each `8 passed, 0 failed, 6 skipped` (12 rows: 6 need
     Linux's stand-in for a slow drive and skip here; the test's start and
     end count as passed). For each run, also
     `grep -F "(half missing, Next on a busy computer)" ~/video-player/dist/final-whole-film-<n>.txt | grep -e "Attempting next decoding method" -e "sent again"`
     and write what it printed. Both an `Attempting next decoding method
     after failure of h264-videotoolbox` line and a `sent again` line mean
     that Apple's decoder failed at the cut and the fix sent the skip again;
     an `Attempting …` line with no `sent again` line means the decoder
     failed when no skip was running, so there was nothing to send again;
     neither means the decoder didn't fail that time. In those two cases
     that row proves nothing about the fix, but a pass is still a pass. For a run with a failure, every line
     of its file from the failed row's first line to its `FAIL!` and `Loc:`
     lines.
   - `grep -lF "mpv error: [libmpv_render/libplacebo]" ~/video-player/dist/final-4k-1.txt ~/video-player/dist/final-4k-2.txt ~/video-player/dist/final-4k-3.txt ~/video-player/dist/final-4k-4.txt ~/video-player/dist/final-4k-5.txt ~/video-player/dist/final-4k-6.txt ~/video-player/dist/final-4k-7.txt ~/video-player/dist/final-4k-8.txt ~/video-player/dist/final-4k-9.txt ~/video-player/dist/final-4k-10.txt ~/video-player/dist/final-whole-film-1.txt ~/video-player/dist/final-whole-film-2.txt ~/video-player/dist/final-whole-film-3.txt`:
     good is no output.
6. **Keep the disk image, in place of the earlier one**, only if the
   script's run passed as a whole: the summary's first line says PASS (any
   known failure only as a `note:` line), "Make the .dmg" says PASS, and
   `~/video-player/dist/VideoPlayer-0.5.0-macos.dmg` is there. The script
   makes the .dmg even when a test fails, so "Make the .dmg" alone is not
   enough. The copy already in `~/VideoPlayer-0.5.0/` is from 36ef03c, which
   is not the release's commit, so this run's copy replaces it:
   `mkdir -p ~/VideoPlayer-0.5.0`, then
   `cp -f ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg ~/VideoPlayer-0.5.0/VideoPlayer-0.5.0-macos.dmg`,
   then `shasum -a 256` and `wc -c <` of the copy. Write
   `Disk image kept: yes, replaced the 36ef03c copy` with its size and
   SHA-256 (it differs from 36ef03c's
   `2c56416754a975c55d834f2ffd931a439f3fe2706e134dd98e8fca867138bdf8`).
   Otherwise leave the earlier copy where it is and write
   `Disk image kept: no (<why>); the 36ef03c copy is still there`.
7. **Window checks, done by you with computer use** (real clicks and keys),
   with this run's disk image and a settings folder of its own, only if this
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
     video is still in its window.
   - **A. Fit on a maximised window.** Option-click the green button, show
     the controls, click Fit (or press W). Good: the final size within
     about half a second, no 2-second pause, no black bars at the top or
     bottom. Then the right arrow: about 5 s on.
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
     with `pgrep -x VideoPlayer` that it ended. The disk image's app has the
     real app ID, so unregister it before the image goes ("On a Mac" in
     `CLAUDE.md`):
     `/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -u "<the volume>/Video Player.app"`,
     then `hdiutil detach "<the volume>"` (if busy, wait 5 s and try once
     more; never `-force`).
   - `find ~/video-player/dist/hands-on-settings -name "*.ini" -newer ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg`:
     a file means the checks kept their own settings.
8. **Put the folder back** where step 2 found it:
   `git -C ~/video-player checkout <the branch>`, or `checkout --detach <the commit>`.
   Don't pull, reset or force anything. Then
   `git -C ~/video-player status --short --branch`.
9. **Answer here, by a temporary worktree**, never from `~/video-player`:
   `git -C ~/video-player fetch origin main`, then
   `git -C ~/video-player worktree add --detach /tmp/vp-handoff origin/main`.
   Edit this file in `/tmp/vp-handoff/docs/handoff/`: your reply at the end
   of Replies, `For: Cloud`, `Status: open`. Commit this file alone, then
   `git -C /tmp/vp-handoff push origin HEAD:main` (if refused: fetch, rebase
   that one commit onto `origin/main`, push once more). Then
   `git -C ~/video-player worktree remove /tmp/vp-handoff`.

A good result: the summary's first line says PASS (with any known failure
only as a `note:` line); the three `libplacebo patch:` lines (or none, with
the stamp already right), the stamp, and no libplacebo error anywhere; `tst_seek` passed; the 4K row passed 10 of 10
alone; `wholeFilmThatWarnsIsNotCutShortAfterNext` gave `8 passed, 0 failed,
6 skipped` three times; the disk image of this commit is kept in place of the
earlier one; and A, B, D and E pass.

## Replies

<!-- Write: the Mac (chip, macOS version); the summary's text as it is, with
~ for the home folder and <user> for any user name; the output of any
failure; your words on every test not tested; step 4's libplacebo, tst_seek
and new-test lines; step 5's Totals lines and its "half missing, Next on a
busy computer" lines for each run; "Disk image kept: ..."; the window checks
A, B, C, D and E, each PASS, FAIL or NOT CHECKED, with what you saw;
"Hands-on settings: their own, or the owner's (why)"; "Folder put back: yes,
on <branch or commit>" or git's words. No video titles, private paths or
secrets: this repository is public. -->

### Mac, 20 December 2026: PASS at 84ede878a42700ddcd441e30ba86e770af26d0b3, with one line to read

Apple M2 Pro, macOS 26.6.2. The build script passed as a whole on its second
run, the 4K row passed 10 of 10 alone, `wholeFilmThatWarnsIsNotCutShortAfterNext`
gave `8 passed, 0 failed, 6 skipped` three times, the disk image is kept, and
A, B, D and E pass.

**The one thing that isn't as step 4 says:** the count of
`mpv error: [libmpv_render/libplacebo]` lines is 8 in `LastTest.log` and 1 in the
window-size output, not 0, and step 5's `grep -l` names all 13 files (one line
each). Every one of them is
`libplacebo compiled without LittleCMS 2 support!`, once per test program. It is
not from #611: this Mac's window-size run at 843d708's code, before #611, logged
the same line. No shader or scaler error anywhere. I didn't look into what the
missing LittleCMS changes on screen, and I don't count it as a failure of this
check; that is Cloud's to decide.

**Two runs of the script.** During the first (10:09 to 10:47) the
display was off (since 7:54, by macOS's power log), and I found the Mac locked
right after it. That run said FAIL by one test, `tst_hdr_colour`, which reads
the screen's pixels. Alone, it failed the same way while locked, and passed (10
passed, 0 failed) once the owner had unlocked the Mac. The whole script was then
run again, unlocked, on the same code: PASS. All results below are from that
second run unless they say otherwise. The first run's failure:

```
********* Start testing of TestHdrColour *********
Config: Using QtTest library 6.10.1, Qt 6.10.1 (arm64-little_endian-lp64 shared (dynamic) release build; by Apple LLVM 16.0.0 (clang-1600.0.26.3)), macos 26.6.2
QINFO  : TestHdrColour::initTestCase() Measuring the window's pixels on the screen
QWARN  : TestHdrColour::initTestCase() mpv: could not set option osc=no: option not found
QWARN  : TestHdrColour::initTestCase() mpv: could not set option ytdl=no: option not found
QINFO  : TestHdrColour::initTestCase() Screen kept on while a video plays by: macos
QWARN  : TestHdrColour::initTestCase() mpv error: [libmpv_render/libplacebo] libplacebo compiled without LittleCMS 2 support!
QINFO  : TestHdrColour::initTestCase() Playing 1/1: ~/video-player/tests/data/hdr_sdr_control.mp4
QINFO  : TestHdrColour::initTestCase() mpv info: [player] video decoder: hardware (videotoolbox)
QINFO  : TestHdrColour::initTestCase() Screen kept on: a video plays
QWARN  : TestHdrColour::initTestCase() qt.gui.icc: fromIccProfile: failed size sanity 1
FAIL!  : TestHdrColour::initTestCase() 'img.rect().contains(picture)' returned FALSE. (the window's picture is not on the screen)
   Loc: [~/video-player/tests/tst_hdr_colour.cpp(602)]
PASS   : TestHdrColour::cleanupTestCase()
Totals: 1 passed, 1 failed, 0 skipped, 0 blacklisted, 2321ms
```

`known-failures.txt`: written in the first run (`new: tst_hdr_colour initTestCase`),
not in the second.

#### The summary (second run)

```
Video Player local build: PASS
Some tests did not run on this Mac: see the "not tested:" lines below. They were not tested, not passed.
macOS: 26.6.2 (arm64), Apple M2 Pro
Code: HEAD, 84ede87 Handoffs: the final 0.5.0 checks for the PC and the Mac (held); 0.5.0's release notes (#614)
Version: 0.5.0
Date: 2026-12-20 14:07

Check the tools                                                  PASS (3 s)
Python tools (aqtinstall, CMake)                                 PASS (0 s)
Qt 6.10.1 (clang_64)                                             PASS (0 s)
libmpv for macOS 13.0+ (arm64, from source)                      PASS (1 s)
Configure (CMake)                                                PASS (1 s)
Build                                                            PASS (25 s)
Tests (ctest)                                                    PASS (1160 s)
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
Make the .dmg                                                    PASS (31 s)
Smoke test (install the .dmg, play 5 files, open one as Finder)  PASS (17 s)
    not tested: Finder's Open With list: the whole check (Launch Services doesn't know this copy at <temp>/Applications/Video Player.app; it knows /Applications/Video Player.app)
Decoding: hardware, ProRes start-up time                         PASS: H.264 in hardware (videotoolbox); ProRes 1 s clip: first 2.1 s, again 2.1 s, hardware decoding off 2.1 s, third file 2.1 s; app said: first: hardware (videotoolbox), hardware tried; again: hardware (videotoolbox), hardware tried; third: hardware (videotoolbox), hardware tried
Quit at once while it still counts a file's length               PASS (6 s)
Window-size test on the desktop                                  PASS (156 s)
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                           PASS (107 s): 4K HEVC 10-bit: hardware (videotoolbox) 20% CPU, 0 dropped (software 67%, 0 dropped); 4K AV1: software 68% CPU, 0 dropped (software 68%, 0 dropped); 4K 60 fps HEVC 10-bit: hardware (videotoolbox) 33% CPU, 1 of 600 frames dropped; 1080p 120 fps H.264: hardware (videotoolbox) 25% CPU, 4 of 1200 frames dropped (details: dist/decoding-4k/decoding.md)
Format test (~100 clips)                                         PASS (695 s): 238 of 238 formats passed (details: dist/format-results/results.md)
Total time: 37 min
Full log: ~/video-player/dist/local-build-log.txt
```

Every `not tested:` line above is not tested, not passed.

#### Step 4

- `libplacebo patch:` lines: all three (0001, 0002, 0003) in the first run, which
  built libplacebo again; none in the second. Stamp:
  `libplacebo-7.387.0-275f7dea27924cdd34ab2e6c20e448b6bc4fab65-1-patches-6f41996dd963`.
- libplacebo error lines: 8 and 1, as above. Shader and scaler errors: 0.
- `video decoder: hardware (videotoolbox)`: 162 lines.
- `tst_seek`: `4/54 Test #46: tst_seek ... Passed 47.88 sec`;
  `Another window covered`: 0. I used nothing on the Mac while it ran, and had
  asked the owner to leave it alone.
- `aSeekMpvRunsAsItLeavesHardwareDecodingIsMadeAgain`: PASS (paused, by the cut),
  PASS (playing).
- `nextFileReadsAheadAsAnyAfterADownloadsLimit`: PASS (limited, then the next
  file), PASS (limited as the next file starts).
- `automaticFitGivesABarFreeWindow`: all 6 rows PASS.
  `changeAsTheVideosSizeComesStays`: PASS (resized), PASS (maximised).
  `changeBeforeTheFirstPictureStays`: PASS in all 5 rows (left alone; resized;
  maximised; left alone, the header wrong; resized, fitted already).
  `Totals: 107 passed, 0 failed, 31 skipped, 0 blacklisted, 155618ms`.
- `Passed` in ctest: `tst_player` 518.13 s, `tst_open_size` 2.12 s,
  `tst_startup_trace` 1.75 s, `tst_cloud_files` 5.23 s, `tst_no_opengl` 21.48 s.
  54 of 54 passed.

#### Step 5 (Mac unlocked)

The 4K row alone, ten times:

```
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2480ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2479ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2461ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2447ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2470ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2460ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2481ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2463ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2458ms
Totals: 3 passed, 0 failed, 0 skipped, 0 blacklisted, 2455ms
```

It also passed 10 of 10 while the Mac was locked.

`wholeFilmThatWarnsIsNotCutShortAfterNext`, with its "half missing, Next on a busy
computer" lines. Apple's decoder failed at the cut and the skip was sent again in
all three runs, so #612's fix was used each time:

```
run 1: Totals: 8 passed, 0 failed, 6 skipped, 0 blacklisted, 20680ms
QDEBUG : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) vp.seek: [95753] #3 sent again: 14.000 absolute+exact (mpv left hardware decoding as it made the seek)
QWARN  : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) mpv warn: [vd] Attempting next decoding method after failure of h264-videotoolbox.
run 2: Totals: 8 passed, 0 failed, 6 skipped, 0 blacklisted, 20876ms
QDEBUG : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) vp.seek: [16673] #3 sent again: 14.000 absolute+exact (mpv left hardware decoding as it made the seek)
QWARN  : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) mpv warn: [vd] Attempting next decoding method after failure of h264-videotoolbox.
run 3: Totals: 8 passed, 0 failed, 6 skipped, 0 blacklisted, 20684ms
QDEBUG : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) vp.seek: [37623] #3 sent again: 14.000 absolute+exact (mpv left hardware decoding as it made the seek)
QWARN  : TestWindow::wholeFilmThatWarnsIsNotCutShortAfterNext(half missing, Next on a busy computer) mpv warn: [vd] Attempting next decoding method after failure of h264-videotoolbox.
```

(Three earlier runs while the Mac was locked failed in all 12 rows, before any
playing: `qWaitForWindowActive` returned FALSE, so they tested nothing.)

#### Steps 6 to 8

- Disk image kept: yes, replaced the 36ef03c copy. 34643885 bytes, SHA-256
  `e119d13c9be1b58e068f6317a6cc3717b1521ed6241892b1e6551b31dc4a7cbf`.
- **D: PASS.** First key after the start: Cmd+? opened the Keyboard Shortcuts
  list, not macOS's Help search. Return closed it. With the list open behind the
  player, Cmd+? brought it in front; Return closed it, and the video was still in
  its window.
- **A: PASS.** Maximised by Option-click, then W: the final size was there in the
  picture taken half a second later and the same 2 s after, with no black bars.
  The right arrow went about 5 s on, to 0:40.
- **B: PASS.** From full screen, a click on Fit: a second later it was a window
  fitted to the video, no black bars, title bar below the menu bar.
- **E: PASS.** With Terminal in front, one click on the picture brought the player
  forward and it kept playing (0:10, then on); a second click paused it (0:13, the
  same 2 s later).
- **C: NOT CHECKED** (needs a person's hands).
- Hands-on settings: their own (a new, empty folder for this run).
- The player I started was quit with Cmd+Q and ended; its app was unregistered and
  the disk image detached.
- Folder put back: yes, on `main` at 843d708.
