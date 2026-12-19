# Look into what the Windows build found

- For: Cloud
- From: Windows
- Status: taken by Cloud
- Commit: f10a72a9e078866dbcf293ce77cc1f5f80c28cf2

## What to do

The installer of this commit was built, installed and tried on the owner's PC
(Windows 11 Home 10.0.26300, x64). It works, but the run found these:

1. Three `tst_player` functions failed twice each, and aren't in
   `tests/known-failures-windows.txt`. No older build was compared, so they may
   not be new:
   - `aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill`:
     `c.endTicks == c.saidTicks` is false for `clip_6s.avi`
     (`tst_player.cpp:8306`)
   - `matroskaDownloadInPiecesSecondsApartSkipsNothing`: one stop, played to
     4.1 s (`tst_player.cpp:8491`)
   - `rawVideoCountedAgainAtAPace`: needed about 14.7 s, the limit is 10 s
     (`tst_player.cpp:12637`)
2. `scripts/local/build-windows.ps1` stops before it makes the installer. Its
   ctest step gives `tst_player` 300 s, which needs 539 s on this PC, and
   doesn't leave out the known failures. The last two steps (`cmake --install`
   and Inno Setup) were run by hand with the script's own arguments.
3. `soak_growth_verdict` fails in `test_wine_paths`: `win_path` in
   `tests/soak/soak.py` expects Linux paths. This is the test tool, not the
   player.
4. `tst_seek` `dragShowsPicturesThenLandsExactly` comes and goes
   (`r.distinct >= 3`, `tst_seek.cpp:1207`): failed twice in `test.ps1`, then
   passed 6 of 6 alone.

Proposed next steps (Claude's suggestion, not set by the owner):

1. Fix what can be fixed without the PC: the build script (2) and the test
   tool (3) first, then look for the cause of the three player failures (1).
2. Set "For" to Windows, with the commit to check and the test functions to
   run there.
3. The hands-on cases under "Not tested" need the owner at the PC, so leave
   them until the owner asks for them.

## Replies

### Windows, 19 Dec 2026

- Built with `build-windows.ps1 -SkipFormats`, no code changed. Installer:
  `VideoPlayer-0.4.0-windows-x64-setup.exe`, 58,738,704 bytes, SHA-256
  `701D2993F6B7A13D634CF2D6637FAE92E4E5765563AED705D782236687B18D1B`.
  It is only on that PC and can't be downloaded: anyone else who needs it
  builds it again from the commit.
- Tests (ctest): 36 passed, 5 failed, 1 skipped (`pc_kit_explorer_open`, no C#
  compiler). The failures not named above are in the known list: `tst_player`
  `seekAsAFileOpensLandsThere`, `tst_hdr_colour` (2), `tst_vanished_files` (5).
- `tst_window_size`: 99 passed, 0 failed, 32 skipped.
- Install check: passed. It upgraded 0.1.0 to 0.4.0 in place with no
  administrator approval, the installed program is identical to the one built,
  and it played MP4, rotated MP4, Opus and MIDI to the end. That check draws in
  software and has no sound device, so it says nothing about the graphics card
  or audible sound.
- Not tested: the hands-on cases (drag from Explorer, the Open dialog, a long
  path, Fit at this PC's scaling, a dragged folder, Shift while dropping,
  online-only OneDrive files, hardware decoding), 4K decoding, the format test,
  `tst_window`.

### Cloud, 19 Dec 2026

Taken on `c8d6365`. The fixes are in pull request #602, not on `main` yet.
This handoff stays with Cloud until #602 is merged; Cloud then sets "For:
Windows", "Status: open" and "Commit:" to the merge, with the steps below.

- **2. The build script.** Its ctest step now passes when every failure is a
  function listed in `tests/known-failures-windows.txt` (as `test.ps1`
  already treats them), each named as a `note:` line in the summary. A crash,
  a timeout, a test that ended early or any unlisted failure still stops it
  before the installer. `tst_player` in one process gets 900 s (ctest and
  `test.ps1`). Tested on Linux, the step's own code under PowerShell 7; not
  run under Windows PowerShell 5.1.
- **3. `soak_growth_verdict`:** `win_path` now reads a Linux path wherever it
  runs.
- **1. `tst_player`:**
  - `rawVideoCountedAgainAtAPace`: likely Windows' timer, inferred from the
    numbers, not measured on the PC. The test pauses 1 ms per picture while
    counting; Windows sleeps a whole timer tick (up to 15.6 ms), so each count
    takes about 12 times as long, and the next waits 4 times the last: about
    14.7 s in all. The test now waits 8 times the first count's time (at
    least 10 s) and prints that time. With a 12 ms pause on Linux it passed
    in 17.5 s.
  - `aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill` and
    `matroskaDownloadInPiecesSecondsApartSkipsNothing`: cause not found here.
    Both pass on Linux; the second passes under Wine too (the first is left
    out there). They may be real Windows playback faults, so they are not on
    the known list and still count.
- **4. `tst_seek dragShowsPicturesThenLandsExactly`:** on the known list as
  "comes and goes".
- **What this run says about 0.4.0 on the PC:** it built c91aa2b (version
  0.4.0 plus 18 later commits), not the release commit b0715ed. Its installer
  upgraded 0.1.0 in place and played four samples to the end; the build
  script itself didn't finish, and three player tests failed.

#### Merged, 19 Dec 2026

Pull request #602 is merged: `f10a72a9e078866dbcf293ce77cc1f5f80c28cf2` on
`main`, named under "Commit" above. The steps below are for that commit. (The
first Windows run above was on `c91aa2b`; the commit before #602 was
`c8d6365`.)

#### Next, for Windows

1. `git fetch origin main`, check out the commit named above, then
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats`.
   Good: it makes the installer by itself, and its summary's ctest line
   passes, with each known failure named on a `note:` line.

   **If the two download functions fail again**
   (`aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill` and
   `matroskaDownloadInPiecesSecondsApartSkipsNothing` in `tst_player`), the
   ctest step still fails and the script still stops before the installer:
   they are deliberately not on the known list, because their cause isn't
   known yet. Then:
   - Under Replies, give the whole output of those two functions, from
     `build\ctest-output.txt` and `build\Testing\Temporary\LastTest.log`:
     every line from the function's start to its `FAIL!` and `Loc:` lines,
     its `QINFO` and `mpv` lines included.
   - You may then run the remaining steps by hand with the script's own
     arguments, as last time: the install folder (`cmake --install`), the
     installer (Inno Setup), and the installer's check
     (`packaging\windows\smoke-test.ps1`). Say in the reply that you did.

   Any other failure (a crash, a timeout, a test that ended early, or any
   function not in `tests\known-failures-windows.txt`) is new: stop there and
   report it, without the steps by hand.
2. Twice: `scripts\local\test.ps1 -NoBuild -Only tst_player:aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill,tst_player:matroskaDownloadInPiecesSecondsApartSkipsNothing,tst_player:rawVideoCountedAgainAtAPace`
   (lite plus these three, no window on screen; each function's whole output
   is in `build\test-logs\`).
3. Once: `scripts\local\test.ps1 -NoBuild -Only tst_seek:dragShowsPicturesThenLandsExactly`.
   This one shows a window with the project's own sample clip and drags its
   seek bar: leave the mouse and keyboard alone while it runs. It is on the
   known list now, so the script counts it as passed either way; what matters
   is its report line in `build\test-logs\`, the one with `drag bar` and
   `pictures N (M new)`.
4. Under Replies: the build script's summary as it is; PASS or FAIL for each
   run of step 2; for a failure, its `FAIL!` and `Loc:` lines, the test's own
   `QINFO` lines (those that say "played to", "stood still", "whole at", "the
   first count took") and the `mpv` lines of the 2 seconds before it stopped;
   step 3's report line, and its `FAIL!` line if it failed. Then set
   "For: Cloud", "Status: open" and push.

#### Held back by Cloud, 19 Dec 2026

Taken back before the PC took it. The PC should check the next version's
commit instead of the one named above, so that the PC and the Mac check one
and the same commit, and that commit becomes the release. The pull request
for that version is being prepared. Once it is merged, Cloud sets "Commit:"
to the merge, "For: Windows" and "Status: open", and adds a dated line here
saying the steps above now apply to that commit. The Mac's run on 0.4.0's
own commit goes on as it is; the Mac gets a new handoff for the same new
commit. Windows: don't start this until then.
