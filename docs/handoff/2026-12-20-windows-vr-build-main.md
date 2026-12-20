# Build main with the flat VR view on the Windows PC, after the final 0.5.0 check

- For: Windows
- From: Cloud
- Status: taken by Windows
- Commit: 18ff2331664e5b55e5a6bb7c4c8c051a9eb98631

The owner asked for the PC to try release 0.5.0 and the flat VR view in the
same sitting. The final 0.5.0 check (`2026-12-19-windows-final-check-0.5.0.md`,
at 84ede87) is the first part. This handoff is the second part, and it starts
only once the first is answered (see "When to start"). It builds `main` at the
commit above, which is 84ede87's code with three changes:

- **VR videos as flat pictures** (#610, d659097; `src/player/VrView.cpp`,
  `src/player/MpvPlayer.cpp`, `src/ui/MainWindow.cpp`; `docs/vr.md`): a VR
  video opens as one eye's forward view, undistorted. V turns the view off
  and on, and J, L, I and K look around. The view is FFmpeg's `v360` filter
  in mpv, working on frames in memory, so with the view on D3D11 decoding
  becomes `d3d11va-copy`. It has never run on real Windows (only on Linux
  and under Wine). Its tests: `tst_vr_view` (lite); in `tst_player`,
  `vrVideoShowsItsFlatView`, `flatVrViewTurnsOffAndOnAgain`,
  `flatVrViewTurns`, `flatVrViewOfAFileThatIsNotMarked` and
  `untaggedHdrColoursComeBeforeTheFlatVrView`; in `tst_window_size`,
  `flatVrViewFitsAndVTurnsItOff`.
- **Skips in Ogg files** (#619, f627903; `src/player/MpvPlayer.cpp`): a skip
  made as an Ogg file opens waits for mpv to say the file's format, so FLAC
  and Speex in Ogg land where the clock says. Its tests in `tst_player`:
  `oggFlacSkipLandsWhereTheClockSays`, `oggSpeexSkipLandsWhereTheClockSays`,
  `aSkipAsAFileOpensWaitsForItsFormat` and
  `theWayBackAsAFileLoadsWaitsForItsFormat`.
- **The VR view's speed** (#620, the commit above;
  `tests/formats/measure_vr.py`, step 11b of `scripts\local\build-windows.ps1`):
  after "4K decoding", the step "VR flat view: speed" makes an 8K VR180 clip
  of the project's own (once, a few minutes), plays it in the app with the
  flat view on, and writes `dist\vr-speed\summary.txt` and `vr-speed.md`. It
  plays only its own clip, and its player is gone before the step ends. It
  needs FFmpeg. The last two runs on this PC said `FFmpeg not installed` for
  "4K decoding", so this step will most likely say
  `SKIPPED (FFmpeg not installed: ...)`. Write that line as it is: the VR
  speed was not measured on this PC because it has no FFmpeg. Don't
  install FFmpeg for it: a program from elsewhere is for the owner to allow
  (`README.md` in this folder, "Safety"). The VR view's pass or fail here
  doesn't rest on this step: it rests on the VR tests (steps 3 and 4) and
  on window check V (step 7), which need no FFmpeg.

GitHub's Linux checks passed on the commit above itself (CI, Format playback
and Clips with FFmpeg 9.1, on `main`).

**This is not a release, and it replaces the 0.5.0 install.** `main` still
calls itself 0.5.0 (`CMakeLists.txt` hasn't been raised for 0.6.0 yet), so
this build's installer is named `VideoPlayer-0.5.0-windows-x64-setup.exe`,
and Windows' list of apps will show Video Player 0.5.0. But once this run
has installed it, the owner's Video Player is this build of `main`, with the
VR view (V, or Flat VR View in the View menu, tells it apart from 0.5.0).

**The 0.5.0 release's installer stays where the final 0.5.0 check put it**,
in `$HOME\VideoPlayer-0.5.0\`, for publishing 0.5.0. This run never writes
there: its own installer, with the same name, stays in its worktree's
`dist\` and goes with the worktree in step 8. Steps 1 and 6 check that the
file in `$HOME\VideoPlayer-0.5.0\` is unchanged.

Not in this check: a real VR film. Only the owner may open their own videos
("On the owner's computers" in `CLAUDE.md`). Don't open, list or look for
one, and write nothing about one in the reply.

## What to do

Build the commit above (not the newest `main`) with the build script, first
without installing it. Read what that run says about the VR view, the Ogg
skips and the VR speed step, and run the window-size area tests. Only if all
of that passed, run the build script again with its smoke test and its
install over the owner's copy. Then check that the 0.5.0 installer is
untouched, try the VR view in the window, and write the result under
Replies. About 55 minutes, most of it the two runs of the build script.

### When to start

Only after the final 0.5.0 check has been answered. Before step 0, run
`git fetch origin main`, then read that check as it is on `origin/main`:
`git show origin/main:docs/handoff/2026-12-19-windows-final-check-0.5.0.md`

- It says `For: Cloud`, or the file is gone: start.
- It says `For: Windows` and `Status: open`: do that one first, as written
  there (the oldest first, as `README.md` in this folder says), then come
  back to this one.
- It says `Status: taken by Windows`: a session on this PC is running it
  now. Don't start this one while it runs. Two runs at once would share the
  screen for their window tests, and both install over the owner's copy.
  Look again later, with a new `git fetch origin main` each time, further
  apart each time, if this session can set itself a check; otherwise stop
  here and say in this chat that this handoff waits for the final 0.5.0
  check's reply. Only if that check has been taken for more than a day with
  no reply (`git log -1 --format=%cI origin/main -- docs/handoff/2026-12-19-windows-final-check-0.5.0.md`
  gives when it was taken) is it free to take again (`README.md`): then take
  that one first, as written there. Its Status already says taken, so for a
  change to push, add the line
  `Taken again by Windows on <date>: no reply had come for over a day.`
  under its Status.

Waiting or stopping here changes nothing in this file: the last rule below
starts only with step 0's push.

No go from the owner is needed ("On the owner's computers" in `CLAUDE.md`).
Before the first build starts, say once in this chat, whether or not someone
seems to be using the PC: "Windows will open during the tests. Please don't
open Video Player until this run ends: the build installs over your copy,
and the installer closes a Video Player that is running." Then go on,
without waiting for an answer.

### Why the build script runs twice

`CLAUDE.md` ("Installing on the owner's PC") asks for the lite tests and the
changed area's tests to pass before an install. The VR area includes
`tst_window_size` (`flatVrViewFitsAndVTurnsItOff`). In one run with
`-Install`, the build script installs over the owner's copy in its smoke
test (its step 9) before its window-size test (its step 10), and `test.ps1`
needs the build folder that the script makes. So:

- **The first run** (step 2) has no `-Install`. Without it, the script asks
  whether to replace the installed Video Player, and in Claude Code's shell,
  which gives it no answer, it keeps the owner's copy and skips the smoke
  test (a fault in that answer was fixed in 32f6045 and its test passed on
  this PC). It builds, runs every test, makes the installer and runs the
  window-size test, all with nothing installed.
- **The area tests** (step 4) come after it, still with nothing installed.
- **The second run** (step 5), with `-Install`, comes only if the first
  run's results on the changed code and the area tests passed (step 5 says
  what must hold). It runs the same tests again (about 20 minutes), then
  its smoke test installs this build over the owner's copy and checks it
  there.

### Rules for this handoff

On top of `CLAUDE.md` and `README.md` in this folder:

- Change no code. Commit and push nothing but this file, and only as steps 0
  and 9 say. Tag nothing, release nothing, upload nothing, and open nothing
  on GitHub.
- Write nothing in `$HOME\VideoPlayer-0.5.0\`: no copy, no move, no delete.
  That folder's installer belongs to the 0.5.0 release.
- Install nothing but this build, as the build script does: no FFmpeg, no
  other tool.
- Never type a password, never give an administrator approval, never change
  a Windows setting or permission. If something asks for one of these,
  leave that step out, do the rest, and write it as not checked, with why.
- Never open, play, list or name a video or sound file of the owner's: only
  the project's own sample files (`tests\data\`) and the clips the build
  script makes.
- Never end a Video Player that you didn't start. Before step 5, look:
  `Get-Process VideoPlayer -ErrorAction SilentlyContinue`. If one is
  running, wait a few minutes and look again. If it is still running, leave
  step 5 out ("the owner's player was open"), since step 5 installs this
  build over the owner's copy, and do the steps after it. The installer
  closes a player that runs from the owner's copy when it installs over it,
  and the build script doesn't look first: so look once more right before
  you start step 5, and again right after it ends, and write both answers.
  If a player was running after step 5, say so plainly. Either way, write in
  the reply that a player opened during the build may have been closed by
  the install, as this check can't see one that came and went.
- Windows PowerShell 5.1: one command per call, with real paths. If Claude
  Code blocks a command, don't run it another way: say what it said (steps 2
  and 5 say what to do then).
- Once step 0's push has gone through (this file says `taken by Windows` on
  `origin/main`, by your commit), whenever you stop, for any reason: do
  step 8 first, then step 9 with what you have. Before that push, stopping
  changes nothing in this file: if you wait or stop in "When to start", or
  step 0 finds that another session has taken it, remove any worktree you
  made, commit nothing, and stop.

### Steps

0. **Take it**: in a temporary worktree of `origin/main` (as step 9 says),
   set `Status: taken by Windows` in this file, commit this file alone and
   push it to `main`. If the push is refused, don't rebase: run
   `git fetch origin main` and read this file on `origin/main` again. If it
   still says `Status: open`, make the change again on the new `origin/main`
   and push once more. If it says taken, another session has it: remove
   your worktree and stop, as the last rule says. Once the push has gone
   through, remove this worktree.
1. **The code.**
   - In the clone this repository's Claude on the PC works in:
     `git status --porcelain --untracked-files=no` prints nothing, or stop
     (don't commit, discard, reset or stash anything); note the branch
     (`git rev-parse --abbrev-ref HEAD`) and commit (`git rev-parse HEAD`)
     for step 8; `git fetch origin main`.
   - Build in a temporary worktree inside the clone, as the 0.5.0 checks
     did, in a folder of its own (not the final 0.5.0 check's, if that one
     is still there), so the clone stays on its branch:
     `git worktree add --detach <a folder inside the clone> 18ff2331664e5b55e5a6bb7c4c8c051a9eb98631`,
     then copy the clone's `deps\` into it (Qt, libmpv and the Python
     environment). Run every later command in that worktree.
   - Check: `git rev-parse HEAD` in it prints exactly the commit above;
     `git branch -r --contains 18ff2331664e5b55e5a6bb7c4c8c051a9eb98631`
     lists `origin/main` (the commit is on `main`, as `CLAUDE.md` asks of
     what is built on the owner's computers);
     `Select-String -Path CMakeLists.txt -Pattern "VERSION 0.5.0"` finds one
     line (this build calls itself 0.5.0, as said above);
     `Test-Path tests\formats\measure_vr.py` prints `True`;
     `Select-String -Path scripts\local\build-windows.ps1 -Pattern "VR flat view: speed"`
     finds lines (the VR speed step is in the script); and
     `$env:QT_FORCE_STDERR_LOGGING` prints nothing (if it prints something,
     open a new shell). If any of these differs, write it and stop (see the
     last rule).
   - The 0.5.0 installer, before the build:
     `Get-FileHash "$HOME\VideoPlayer-0.5.0\VideoPlayer-0.5.0-windows-x64-setup.exe"`.
     Note its SHA-256 for step 6. If it isn't there, note that, and go on.
2. **The first run: build and test, no install.**
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats`
   It takes about 25 minutes, longer than a command in the foreground may
   run, so run it in the background and follow it by reading its output.
   Don't stop it, start it twice, or run other commands meanwhile. If it
   stops at its question about replacing the installed Video Player and
   waits for an answer instead of going on, stop it, write what it showed,
   and leave steps 3 to 5 out: nothing is installed.
   Good: the summary's first line says PASS; the ctest step says PASS with
   each known failure named on a `note: ... a known failure on this PC (not
   counted)` line (not as `new:` or "ended early"); `Install into stage\`,
   `Make the installer (Inno Setup)` and `Window-size test on the desktop`
   each say PASS; the smoke test says
   `SKIPPED (you kept your installed Video Player)`; and
   `VR flat view: speed` says SKIPPED because FFmpeg isn't installed, or
   PASS with its numbers. (If no Video Player was installed for you, there
   is no question: the smoke test installs this build in a temporary folder,
   checks it and removes it, and should say PASS.)
   - **If Claude Code blocks that command:** don't run the script another
     way. Stop and ask the owner, in this chat, to approve that one command,
     quoting it and the block's words, and saying that it builds and tests
     Video Player without installing it. If they approve it, run it. If they
     say no, or the block stays: write the block's words, leave steps 3 to 5
     out, and do the steps after them. That is not a pass, and Cloud opens
     this handoff again.
   - A failure in the ctest step stops the script before the installer:
     write, under Replies, the failed function's whole output from
     `build\ctest-output.txt`, every line from its start to its `FAIL!` and
     `Loc:` lines, `QINFO` and `mpv` lines included. A failure in the
     window-size step doesn't stop the later steps: write its output from
     the summary's `why:` lines and from `build\window-size-output.txt`.
   - If "Configure" or "Build" says FAIL: the 40 log lines above its last
     line that starts with `FAILED:`.
   - If the summary's first line isn't PASS (other than a FAIL that comes
     only from a `NOT MEASURED` VR speed line, as step 3 says), read step 3
     anyway, leave steps 4 and 5 out (nothing gets installed), and do the
     steps after them.
3. **What the first run says about the changed code.** Read it now: the
   second run replaces these files. The window-size step replaces ctest's
   `build\Testing\Temporary\LastTest.log` with its own, so the ctest step's
   output is read from `build\ctest-output.txt` (it holds every test's
   `Passed` or `Failed` line, and the whole output of each failed one, known
   failures included). Write each command's output. Step 5 installs only
   if these are good (it says exactly what must hold); step 4 runs
   whatever they say, since it installs nothing:
   - `Select-String -Path build\ctest-output.txt -Pattern "tst_vr_view |tst_player |tst_seek |tst_open_size |tst_startup_trace |tst_cloud_files |tst_no_opengl "`
     (good: each `Passed`; `tst_player` and `tst_seek` may say `Failed` only
     if the summary names each of their failures on a known-failure `note:`
     line). `ctest-output.txt` has a test's own lines only when it failed,
     so only if `tst_player` says `Failed`, also
     `Select-String -Path build\ctest-output.txt -Pattern "vrVideoShowsItsFlatView|flatVrView|untaggedHdrColoursComeBeforeTheFlatVrView|oggFlacSkipLandsWhereTheClockSays|oggSpeexSkipLandsWhereTheClockSays|aSkipAsAFileOpensWaitsForItsFormat|theWayBackAsAFileLoadsWaitsForItsFormat"`
     (good: every `PASS`, `FAIL!` or `SKIP` line of these functions says
     `PASS`). A VR function that fails here has never run on real Windows
     before: write its whole output, `mpv` lines included.
   - The summary's `not tested:` lines: write every one that names
     `tst_vr_view`, one of the VR or Ogg functions above, or
     `flatVrViewFitsAndVTurnsItOff`. Good is none. Each one is not tested,
     never passed. The script cuts a line at 300 characters, ending it in
     `...`: write a cut line of `tst_vr_view`, `tst_player` or
     `tst_window_size` as it is, with `(cut)`. If `tst_player` passed and
     one of its lines is cut, the names after the cut can't be seen: count
     its VR and Ogg functions as not tested.
   - `Select-String -Path build\window-size-output.txt -Pattern "flatVrViewFitsAndVTurnsItOff|automaticFitGivesABarFreeWindow|Totals:"`
     (good: every `PASS`, `FAIL!` or `SKIP` line says `PASS`, and `Totals:`
     says `0 failed`). A `SKIP` is not tested, never passed: write it with
     its reason line. `flatVrViewFitsAndVTurnsItOff` skips if the window
     can't be made active, for example when the PC was in use; step 4 runs
     it again. If no line names `flatVrViewFitsAndVTurnsItOff`, write
     `flatVrViewFitsAndVTurnsItOff: not found` (the file keeps a long step's
     first 5000 and last 15000 lines): not found is not a pass.
   - **The VR view's speed on this PC:** the summary's `VR flat view: speed`
     line as it is. If it says PASS or FAIL (FFmpeg was there after all),
     also `Get-Content dist\vr-speed\summary.txt`: the layout the player
     found, the decoder, the frames drawn a second of the clip's 60, the
     frames dropped, and the time a turn takes. These are reported, not
     judged. A line that starts `NOT MEASURED` means no clip could be made
     (an FFmpeg without libx265): write it as it is. It makes the step, and
     so the summary's first line, say FAIL; that alone doesn't stop step 5.
     A `FAIL` otherwise means the app couldn't play the clip in its flat
     view: copy `dist\vr-speed\vr-speed.md` whole, with the app's last lines
     in it.
   - **The drag test's printout, only if the summary has the line**
     `note: tst_seek: dragShowsPicturesThenLandsExactly failed, a known failure on this PC (not counted)`:
     it failed in this run, and its printout is what is needed to find why.
     The second run replaces it, so copy it now. With your file-reading
     tool, find `dragShowsPicturesThenLandsExactly` in
     `build\ctest-output.txt` (the only copy left: the window-size step has
     replaced ctest's `LastTest.log`, and step 4 doesn't run `tst_seek`),
     and copy into the reply every line from `Seen (ms on the watch's clock`
     to the end of the seek log under it, and the function's `FAIL!` and
     `Loc:` lines. If the block isn't there (that file keeps a long step's
     first 5000 and last 15000 lines), write
     `Seen block: not in ctest-output.txt` with the file's line count
     (`(Get-Content build\ctest-output.txt).Count`).
   - **Only if the summary has the line**
     `note: tst_player: seekAsAFileOpensLandsThere failed, a known failure on this PC (not counted)`:
     copy that function's whole output from `build\ctest-output.txt`, from
     its start to its `FAIL!` and `Loc:` lines (it prints no `Seen` block).
4. **The window-size area tests**, still before any install. They show
   windows with the project's own sample clips: leave the mouse and keyboard
   alone while they run.
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Only tst_window_size,tst_screens,tst_shipped`
   Write its last lines (which tests passed, failed, or were known failures)
   and, from `build\test-logs\`, each file's `Totals:` line. `tst_screens`
   skips on a PC (it needs X11) and parts of `tst_shipped` too: that is
   expected; write them as not tested. For a failure, its function's whole
   output from its log file, from its start to its `FAIL!` and `Loc:` lines.
   Then
   `Select-String -Path build\test-logs\tst_window_size.txt -Pattern "flatVrViewFitsAndVTurnsItOff"`
   (good: its line says `PASS`; a `SKIP` is not tested: write it with its
   reason line). A new failure here (its last line says `FAILED`) means no
   install: leave step 5 out and do the steps after it.
5. **The second run: install over the owner's copy**, only if all of these
   hold, since an install needs the changed area's tests passed (`CLAUDE.md`,
   "Installing on the owner's PC"):
   - step 2's run passed: its first line PASS, or FAIL only for a
     `NOT MEASURED` VR speed line;
   - step 3: `tst_vr_view`, `tst_open_size`, `tst_startup_trace`,
     `tst_cloud_files` and `tst_no_opengl` passed, `tst_player` and
     `tst_seek` passed or failed only by known failures, no VR or Ogg
     function failed, and neither `tst_vr_view` nor any of those functions
     is on a `not tested:` line, apart from `flatVrViewFitsAndVTurnsItOff`
     (next point);
   - `flatVrViewFitsAndVTurnsItOff` says `PASS` in step 3's window-size
     lines or in step 4's, and fails in neither: skipped or not found in
     the first run, it needs a `PASS` in step 4;
   - step 4 has no new failure.

   If one doesn't hold, leave step 5 out, write
   `Install: left out (<which, and why>)`, and do the steps after it. A VR
   test that didn't run is as much a reason as one that failed. Otherwise,
   look for a running player first, as the rules say. Then, as the 0.5.0
   checks did (`-Install` is the script's own yes to its question):
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   About 20 minutes, in the background, followed as in step 2: it runs the
   same tests again, then installs.
   Good: the summary's first line says PASS (or FAIL only for a
   `NOT MEASURED` VR speed line); the ctest step says PASS with known
   failures only as `note:` lines; and the installer step,
   `Smoke test (install over your copy, play 3 files, keep it)`,
   `Window-size test on the desktop` and `Install this build for you` each
   say PASS. A run without the smoke test and the install is not a pass.
   Write its summary too. Only for what differs from the first run: the
   output of a failure, as step 2 says; a `note:` line that the first run
   didn't have; and the drag test's printout, as step 3 says, if its note
   line is there this time.
   - **If Claude Code blocks that command:** don't get the install done
     another way, and don't run the script without `-Install` instead, which
     would skip the smoke test. Stop and ask the owner, in this chat, to
     approve that one command, quoting it and the block's words, and saying
     that it installs this build over their Video Player as an upgrade
     (their settings and "Open with" entries stay). If they approve it, run
     it. If they say no, or the block stays: write the block's words and
     `Install: NOT CHECKED (<why>)`, and do the steps after this one. That
     is not a pass, and Cloud opens this handoff again.
   - If anything fails in this run after the smoke test has passed, the
     owner's player is this build anyway: say so plainly. Cloud decides
     whether to put 0.5.0 back from its kept installer.
6. **The 0.5.0 installer is untouched:**
   `Get-FileHash "$HOME\VideoPlayer-0.5.0\VideoPlayer-0.5.0-windows-x64-setup.exe"`
   again. Good: the same SHA-256 as in step 1. Write
   `0.5.0 installer: unchanged, <its SHA-256>`, or what differs. Keep no
   copy of this run's installer anywhere: it goes with the worktree.
7. **Window check V, the flat VR view, done by you with computer use**, only
   if this session has it (otherwise NOT CHECKED, "no computer use here").
   The final 0.5.0 check has its own window checks, A and E. This build's
   changes to the window are the VR view's own (among them a Fit pressed
   right after V, which waits for the view's size), and V tries those.
   - **Look first**, since the owner may have opened their player
     meanwhile: `Get-Process VideoPlayer -ErrorAction SilentlyContinue | Select-Object Id, Path`.
     If it lists a player, write V as NOT CHECKED ("the owner's player was
     open") and leave the rest of this step out. Otherwise
     `Test-Path stage\VideoPlayer.exe`: if it prints `False`, write V as
     NOT CHECKED ("no build in stage\") and leave the rest out. If it
     prints `True`, run `Get-Date`, for the settings check below.
   - **Start the build's own copy** with a settings folder and a
     single-instance key of its own, with the project's VR180 sample clip.
     The key keeps it apart from the owner's player: without it, a player of
     theirs that opened meanwhile would take the clip, and you would be
     testing and closing theirs. Claude Code doesn't keep a variable set in
     one call for the next, so set both and start the player in the same
     call, as this one line (the one exception to "one command per call";
     the quotes around the clip's path keep a space in the folder's path
     from splitting it):
     `$env:VP_SETTINGS_DIR = "$PWD\dist\hands-on-settings"; $env:VP_INSTANCE_KEY = 'vp-hands-on-vr'; Start-Process -FilePath stage\VideoPlayer.exe -ArgumentList ('"{0}"' -f "$PWD\tests\data\vrmeta_hemi_sbs.mp4")`
     Then `Get-Process VideoPlayer -ErrorAction SilentlyContinue | Select-Object Id, Path`:
     good is one player, whose Path is this worktree's
     `stage\VideoPlayer.exe`; note its Id. If none is there, don't start it
     another way: write V as NOT CHECKED ("the player ended with the call").
     If the request for access to its window gets no answer or is declined,
     write V as NOT CHECKED with that reason, and close the player as below.
   - **V.** The clip is two seconds of one still picture, and stays on its
     last picture at its end. If a key seems to do nothing there, press
     Space and try the key once more, and write that you did.
     Good, as it opens: a message that starts "Flat VR view: VR180" (it
     shows for 6 seconds; if you missed it, or a narrow window showed only
     "Flat VR view: J, L, I, K look around", press V twice and read it
     then), and the picture is one view of a wall of even light and
     mid-grey squares with a red disc right of and above the middle, not
     two bent pictures side by side. Click Fit (or press W): within about a
     second the window has the picture's 16:9 shape, with no black bars.
     Press L: "Looking 30° right", the window's size unchanged, and the
     wall now seen at an angle: its lines straight or nearly so, running
     together towards the right, its squares smaller towards the right
     (several times smaller at the right than at the left), and the red
     disc moved left, to just left of the middle. Nothing bent into arcs,
     and no second picture beside it. The wall ends some way to the right:
     past it, at the picture's right side, is a plain area of soft colour
     with no squares, which is part of the clip. Press L until the message
     ends "the picture goes no further": no streaks or black at the
     picture's right edge.
     Press V: "VR view off: shown as stored", two bent pictures side by side,
     the window's size unchanged. Press W: the window takes the stored
     picture's 2:1 shape. Press V and, right after it, W: the flat view,
     looking straight ahead, and within about three seconds the window has
     the view's 16:9 shape again, with no black bars. Write what each
     message said.
   - Close the player you started: its window's close button, or, if you
     can't click it, `(Get-Process -Id <its Id>).CloseMainWindow()`. Check
     with `Get-Process VideoPlayer -ErrorAction SilentlyContinue | Select-Object Id, Path`
     that it ended. Close no player with another Id.
   - Check that the player kept its settings in its own folder:
     `Get-ChildItem -Path dist\hands-on-settings -Recurse -Filter *.ini | Select-Object FullName, LastWriteTime`
     Good: `dist\hands-on-settings\VideoPlayer\Video Player.ini`, written
     after the time `Get-Date` gave. Write `Hands-on settings: their own`.
     If it isn't there, or is older than that, the player used the owner's
     own settings, and their player may now open at the test window's size
     and place. Don't change or delete anything in the owner's settings or
     the registry to undo that: write `Hands-on settings: the owner's (<what
     the command printed>)`, and Cloud tells the owner.
8. **Put the folder back**: remove the build's worktree (step 1's; step 0's
   went after its push, and step 9 removes its own). Then check, in the
   clone, that it is on the branch and commit step 1 noted
   (`git status --short --branch` and `git rev-parse HEAD`), and that
   `git worktree list` shows none of this run's worktrees. Don't pull,
   reset or force anything.
9. **Answer here**: `git fetch origin main`, then edit this file as it is on
   `origin/main` (a temporary worktree of `origin/main`, never your own
   branch): your reply at the end of Replies, `For: Cloud`,
   `Status: open`. Commit this file alone, push it to `main` (if refused:
   fetch, rebase that one commit onto `origin/main`, push once more), and
   remove the worktree.

A good result: the first run's summary says PASS with known failures only as
`note:` lines and the window-size step passed; step 3's rows pass, with no
VR or Ogg function not tested, and `flatVrViewFitsAndVTurnsItOff` passed in
step 3 or step 4; the VR speed line is written as it is; step 4 has no
failure; the second run's smoke test, window-size step and `Install this
build for you` say PASS; the 0.5.0 installer is unchanged; and V passes or
is not checked for a stated reason.

## Replies

<!-- Write: when you started, and what the final 0.5.0 check's file said
then; both runs' summaries as they are, with ~ for the home folder and
<user> for any user name; the output of any failure; any block's words and
what the owner said; the two looks for a running player around step 5, or
"Install: left out (why)"; step 3's lines, step 4's
`flatVrViewFitsAndVTurnsItOff` line, the VR speed line (and summary.txt if
there is one), and the drag test's printout if its note line was there; step 4's last lines
and Totals lines; "0.5.0 installer: ..."; V, PASS, FAIL or NOT CHECKED,
with what you saw and each message; "Hands-on settings: their own, or the
owner's (why)"; "Folder put back: yes, on <branch or commit>" or git's
words. No video titles, private paths or secrets: this repository is
public. -->
