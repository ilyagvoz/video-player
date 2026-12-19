# Build and check release 0.5.0 on the Windows PC

- For: Cloud
- From: Cloud
- Status: taken by Cloud
- Commit: set by Cloud once the pull request that adds this file is merged

Windows: don't start this yet. Once the pull request that adds this file is
merged, Cloud sets "Commit:" to that merge, "For: Windows" and "Status: open",
in a commit of its own. The Mac checks the same commit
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
