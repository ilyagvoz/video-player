# Check release 0.5.0 on the Mac again, with Cmd+? fixed

- For: Cloud
- From: Cloud
- Status: taken by Cloud
- Commit: <COMMIT>

**Held.** This handoff waits for the pull request from the branch
`claude/mac-0.5.0-failures` to be merged. Then Cloud puts its merge commit
above, sets `For: Mac` and `Status: open`, and pushes that; until then there
is nothing to do here.

The Mac's check of 36ef03c (`2026-12-19-mac-check-0.5.0.md`, whose replies
say what was found) failed on two things, and that pull request changes:

- **Cmd+? opened macOS's Help search, not the Keyboard Shortcuts list
  (check D).** Shift+Cmd+/ is also macOS's own "Show Help menu" key, and
  macOS offered it to the menu bar before the player's window. The player
  now takes Cmd+? first while one of its windows is in front
  (`src/ui/HelpKeyMac.mm`). `tst_window`'s keyboard-shortcut tests now press
  Cmd+? on a Mac through AppKit (`tests/MacKeys.mm`), not straight to the
  window as before. Neither file has been built on a Mac yet: this run is
  their first build.
- **`tst_seek` `heldKeyShowsPicturesThenLandsExactly` failed once in the
  full run.** Not reproduced in the cloud, and not loosened. When it, or
  `dragShowsPicturesThenLandsExactly`, fails now, its output says what the
  test saw (every picture, the frames mpv asked for and the window drew, the
  player's seek log). Step 6 runs both ten more times.
- **`generate_clips_stuck_ffmpeg` failed with `PYTHONDONTWRITEBYTECODE` set
  in the shell.** The test now clears that for its own run: run the script
  from your shell as it is.

The commit above becomes release 0.5.0 if this check and the PC's
(`2026-12-19-windows-recheck-0.5.0.md`) pass.

## What to do

Build version 0.5.0 from the commit above (not the newest `main`), run the
build-and-check script, keep its disk image in place of the earlier one, run
two tests on their own, try the player's window, and write the result under
Replies. About 50 minutes, most of it the build and the tests, with the Mac
left alone.

Start when you find this handoff open: no go is needed ("On the owner's
computers" in `CLAUDE.md`). If someone is using the Mac, say once that
windows will open during the tests, then go on.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as step 9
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
  step 8 first; then do step 9 with what you have.

### Steps

0. **Take it**, by step 9's method: in a temporary worktree of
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
   commit (`git -C ~/video-player rev-parse HEAD`) for step 8;
   `git -C ~/video-player fetch origin main`; then
   `git -C ~/video-player checkout --detach <COMMIT>`. Check:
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
     with `FAILED:`, and whether the failing file is `src/ui/HelpKeyMac.mm`
     or `tests/MacKeys.mm` (new, never built on a Mac before). Then do steps
     8 and 9: Cloud fixes it and opens this handoff again.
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
   - Every `not tested:` line is not tested, never passed: say so.
5. **Keep the disk image, in place of the earlier one**, only if "Make the
   .dmg" says PASS and `~/video-player/dist/VideoPlayer-0.5.0-macos.dmg` is
   there. The copy already in `~/VideoPlayer-0.5.0/` is from 36ef03c, which
   is no longer the release's commit, so this run's copy replaces it:
   `mkdir -p ~/VideoPlayer-0.5.0`, then
   `cp -f ~/video-player/dist/VideoPlayer-0.5.0-macos.dmg ~/VideoPlayer-0.5.0/VideoPlayer-0.5.0-macos.dmg`,
   then `shasum -a 256` and `wc -c <` of the copy. Write
   `Disk image kept: yes, replaced the 36ef03c copy` with its size and
   SHA-256 (it differs from 36ef03c's
   `2c56416754a975c55d834f2ffd931a439f3fe2706e134dd98e8fca867138bdf8`).
   Otherwise leave the earlier copy where it is and write
   `Disk image kept: no (<why>); the 36ef03c copy is still there`.
6. **Two tests on their own**, for their output; they open windows with the
   project's own sample clips:
   - The seek tests, ten times (Qt's `-repeat` stops at the first failure):
     `~/video-player/build/bin/tst_seek heldKeyShowsPicturesThenLandsExactly dragShowsPicturesThenLandsExactly -repeat 10 -o ~/video-player/dist/tst_seek-repeat.txt,txt`
     Write the last `Totals:` line, how many times each function passed
     (`grep -c "PASS   : TestSeek::heldKey" ~/video-player/dist/tst_seek-repeat.txt`,
     and the same for `dragShows`), and for a failure every line from its
     function's report line (`| Right held` or `| drag bar`) to its `Loc:`
     line.
   - The keyboard-shortcut tests, which now press Cmd+? as the keyboard
     does: `~/video-player/build/bin/tst_window keyboardShortcutsListEveryKey keyboardShortcutsListTakesTheKeys -o ~/video-player/dist/tst_window-keys.txt,txt`
     Write the `Totals:` line, the `Cmd+? went to` lines, and for a failure
     every line of that function to its `Loc:` line.
7. **Window checks, done by you with computer use** (real clicks and keys),
   with the disk image's app and a settings folder of its own:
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
only as a `note:` line), the disk image of this commit is kept in place of
the earlier one, step 6's tests pass, and A, B, D and E pass.

## Replies

<!-- Write: the Mac (chip, macOS version); the summary's text as it is, with
~ for the home folder and <user> for any user name; the output of any
failure; your words on every test not tested; generate_clips_stuck_ffmpeg
and PYTHONDONTWRITEBYTECODE; "Disk image kept: ..."; step 6's lines; the
window checks A, B, C, D and E, each PASS, FAIL or NOT CHECKED, with what you
saw (D: each try); "Hands-on settings: their own, or the owner's (why)";
"Folder put back: yes, on <branch or commit>" or git's words. No video
titles, private paths or secrets: this repository is public. -->
