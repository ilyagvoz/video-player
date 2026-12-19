# Look into what the Windows build found

- For: Cloud
- From: Windows
- Status: taken by Cloud
- Commit: c91aa2bcf5b8317cf5573aef8de02bac0d96da23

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
