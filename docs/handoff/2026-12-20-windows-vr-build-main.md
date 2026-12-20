# Build main with the flat VR view on the Windows PC, after the final 0.5.0 check

- For: Cloud
- From: Cloud
- Status: open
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

### Windows, 2026-12-20

**The first run did not pass at 18ff233, so nothing was installed: the
owner's Video Player is still the final 0.5.0 (84ede87).** Every VR and Ogg
test in the ctest step passed. Two tests that aren't about this build's
changes failed for the first time on this PC, and one of them comes back: see
"The two new failures".

Started at about 17:04, local time. The final 0.5.0 check's file said
`For: Cloud`, `Status: open` (answered). Step 1's checks all held. The first
run ended by 17:24. No command was blocked.

**Step 2, the first run's summary:**

```
Video Player local build: FAIL
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 18ff233 VR flat view: speed, a step of the PC and Mac builds (#620)
Version: 0.5.0
Date: 2026-12-20 17:24

Check the tools                                              PASS (0 s)
Set up the C++ compiler (MSVC x64)                           PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                      PASS (1 s)
Qt 6.10.1 (win64_msvc2022_64)                                PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)   PASS (4 s)
Configure (CMake)                                            PASS (5 s)
Build                                                        PASS (80 s)
Tests (ctest)                                                FAIL
    why: ctest failed (exit code 8)
    why: FAIL! : TestSeek::dragShowsPicturesThenLandsExactly() 'r.distinct >= 3' returned FALSE. (the picture must follow the handle)
    why: The following tests FAILED: tst_single_instance (Failed); tst_seek (Failed); tst_hdr_colour (Failed); tst_vanished_files (Failed); tst_launch (Failed) [+23 more like these in the log]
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
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Install into stage\ (Qt, libmpv, MSVC runtime)               NOT RUN
Make the installer (Inno Setup)                              NOT RUN
Smoke test (install for this user, play 3 files, uninstall)  NOT RUN
Window-size test on the desktop                              NOT RUN
4K decoding: decoder and processor use                       NOT RUN
VR flat view: speed                                          NOT RUN
Format test (~100 clips)                                     NOT RUN
Total time: 20 min
Full log: ~\video-player\work\vr-main\dist\local-build-log.txt
```

The script stopped before the installer, so it wrote no known-failure `note:`
lines. Its log names two failures as `new:`:

```
new: tst_single_instance slowStartingPrimaryStillGetsEveryFile
new: tst_launch severalFilesOpenedTogetherStartOneWindow
```

The other failed functions are all in `tests\known-failures-windows.txt`:
`tst_seek` `dragShowsPicturesThenLandsExactly`, `tst_hdr_colour`
`naturalColour` (3 rows) and `naturalColourFromFileToFile`, and
`tst_vanished_files` `goneFolderIsSkippedInOneStep`,
`stalledDriveDoesntHoldTheWindow`, `driveGoesWhileAFilePlays`,
`listEditedWhileCheckWaits` and `oldAnswerIsLeftOut` (12 rows).

**The two new failures**, as `build\ctest-output.txt` has them:

```
FAIL!  : TestSingleInstance::slowStartingPrimaryStillGetsEveryFile() 'busy.elapsed() < 3000' returned FALSE. (the later starts must not wait for the window)
~\video-player\work\vr-main\tests\tst_single_instance.cpp(293) : failure location
FAIL!  : TestLaunch::severalFilesOpenedTogetherStartOneWindow() 'log.contains(QStringLiteral("Playing 1/3: ") + data("clip_160x90.mp4"))' returned FALSE. (Settings: kept in ~\AppData\Local\Temp\tst_launch-IfEanY (VP_SETTINGS_DIR)?
Media keys: the system's are left alone (VP_NO_SYSTEM_MEDIA_KEYS)?
Screen kept on while a video plays by: windows?
Playing 1/2: ~/video-player/work/vr-main/tests/data/clip_160x90.mp4?
mpv warn: [ffmpeg/video] h264: NVDEC requires 33 decode surfaces, exceeding the hardware limit of 32; capping to 32. Decoding may fail for this stream.?
Screen kept on: a video plays?
mpv info: [player] video decoder: hardware (nvdec)?
Video: Qt made the video's own window a layered window; it is a plain child window again?
)
~\video-player\work\vr-main\tests\tst_launch.cpp(291) : failure location
QWARN  : TestLaunch::severalFilesOpenedTogetherStartOneWindow() QProcess: Destroyed while process ("~\\video-player\\work\\vr-main\\build\\bin\\VideoPlayer.exe") is still running.
```

What I looked at beyond the steps (nothing changed, nothing installed; these
runs don't count as a pass):

- `src/instance`, `src/main.cpp`, `src/ui/ExternalOpen.cpp` and both tests are
  the same as at 84ede87, where both tests passed on this PC an hour earlier.
  So the final 0.5.0 has the same code.
- `slowStartingPrimaryStillGetsEveryFile` alone, 30 times: 28 passed in about
  0.35 s, 2 failed the same way at about 5.2 s. It had also failed 1 of 3 just
  before (5.2 s). Run together with `racingStartsEndUpInOneWindow`, 8 of 8
  passed, but 3 of them took about 5.5 s instead of 0.5 s.
- `secondStartHandsOverFiles` (one second start, not two at once), 20 times:
  20 passed, each about 0.24 s.
- `severalFilesOpenedTogetherStartOneWindow` alone, 5 times, and the whole of
  `tst_launch` once: all passed.
- So now and then, when two or more starts hand over at once, one takes about
  5 s longer, and its file still arrives (`Role::Sent`). 5 s is
  `m_answerMs` in `SingleInstance.h`, the limit of `sendTo()`'s
  `waitForBytesWritten` and `waitForReadyRead`; the waits to connect and to
  disconnect are 1 s each. A wait there that isn't woken though the data has
  come would look like this. That is a guess from the code, not measured.
- `tst_launch`'s failure may be the same thing: the window had 2 of the 3
  files when the test looked. Not shown.
- If so, for a person: of several videos opened together from Explorer, now and
  then one joins the list about 5 s late.

**Step 3.**

```
 2/46 Test  #1: tst_player .......................   Passed  571.22 sec
 3/46 Test #38: tst_seek .........................***Failed   44.28 sec
 5/46 Test #16: tst_no_opengl ....................   Passed   24.25 sec
19/46 Test #14: tst_cloud_files ..................   Passed    6.76 sec
25/46 Test #15: tst_open_size ....................   Passed    2.84 sec
30/46 Test  #7: tst_vr_view ......................   Passed    0.20 sec
34/46 Test #12: tst_startup_trace ................   Passed    7.86 sec
```

- `tst_player` passed whole, so its VR and Ogg functions did. No
  `not tested:` line names `tst_vr_view` or one of those functions, and no
  `tst_player` or `tst_vr_view` line is cut.
- `tst_seek` failed only by `dragShowsPicturesThenLandsExactly`, a known one.
- `flatVrViewFitsAndVTurnsItOff`: not tested. The window-size step was
  `NOT RUN`, so there is no `build\window-size-output.txt`.
- The VR view's speed: `VR flat view: speed   NOT RUN`. This PC has no FFmpeg
  on its path either.
- The drag test's printout, with the measuring line before it:

```
QINFO  : TestSeek::dragShowsPicturesThenLandsExactly() seek_longgop.mp4             | drag bar           | first 4 ms | worst -1 ms | settle -1652 ms | pictures 2 (2 new) | max gap 1652 ms | landed -1.60 s off | timeouts 0/93 | bar off 0.00 s
QINFO  : TestSeek::dragShowsPicturesThenLandsExactly() Seen (ms on the watch's clock; pressed or grabbed at 1607, let go at 3310):
  picture at 1611 ms: 0.000 s (mpv said the seek was done at 1611 ms)
  picture at 1658 ms: 13.700 s (mpv said the seek was done at 1660 ms)
  the watch: 2 playback-restarts; waiting for no frame; frames asked 50, answered 50; drawn in the native window (62 frames there)
  the player: not seeking, the last seek exact; shown 16.400 s, asked 16.400 s; the window active
  settling: from 3611 ms: the player's seeks done (none running, the last exact) at 3611 ms, then the last picture waited for until 4414 ms
  the player's seek log (vp.seek), from the press or grab:
    1608 ms [21729] asked: 13.696 s keyframe, from 13.000 s (picture at 13.000 s)
    1608 ms [21729] #2 sent: 13.696 s keyframe
    1609 ms [21729] #2 taken by mpv
    1610 ms [21730] #2 run by mpv
    1611 ms [21731] #2 done: target 13.696 s, picture at 0.000 s
    1622 ms [21743] asked: 13.696 s exact, from 13.696 s (picture at 0.000 s)
    1622 ms [21743] #3 sent: 13.696 s exact
    1622 ms [21743] #3 taken by mpv
    1628 ms [21748] #3 run by mpv
    1660 ms [21780] #3 done: target 13.696 s, picture at 13.700 s
FAIL!  : TestSeek::dragShowsPicturesThenLandsExactly() 'r.distinct >= 3' returned FALSE. (the picture must follow the handle)
~\video-player\work\vr-main\tests\tst_seek.cpp(1350) : failure location
```

**Step 4.** Left out, as step 2 says: the summary's first line isn't PASS.

**Step 5.** Install: left out (the first run failed on the two new failures
above). So there were no looks for a player around it. No player was running
right before the first run or after it.

**Step 6.** 0.5.0 installer: unchanged,
`27D0CABD8B7EC884032D2CBE57A599B9D75EBBD2DDCD5916E355568EA249B303`.

**Step 7.** V: NOT CHECKED ("no build in stage\"): the run stopped before it
made `stage\`. So the flat VR view hasn't been seen in a window on real
Windows yet. Hands-on settings: no player was started.

**Step 8.** Folder put back: yes, on `main` at 515ea86.

### Windows, 2026-12-20, later

The owner asked for this to be fixed on the PC. Windows has it now: the late
hand-over between starts (`tst_single_instance`, `tst_launch`), the functions
in `tests/known-failures-windows.txt`, and the VR view on the owner's kind of
file. Cloud: please leave these to Windows until there is a reply here.

### Windows, 2026-12-20, done

On e15a2925c9d216b23dd01b6070dfdf42d2adea92 (`main` with #625).

**The VR view.** Works in the installed app on the PC. #625 draws it with
mpv's renderer (a user shader) where that runs shaders; FFmpeg's filter gave
6.8 of 60 frames a second on the 8K clip. It also finds VR180 files that say
nowhere that they are VR by their pictures (`src/player/VrFinder`):
119 of the owner's VR-sized files on one disk are such. `docs/vr.md` has both.

Measured in the installed app (nvdec, the screen locked meanwhile):

| File | Playing | A turn, paused | Turning while it plays |
|---|---|---|---|
| the project's 8K60 VR180 clip | 480 drawn of 479, none dropped | 1.3 to 2.9 ms | 361 of 361 |
| one unlabelled 6144x3072 VR180 at 60 fps, named by the owner for this | 480 of 479, none dropped | 1.8 to 6.8 ms | 360 of 360 |

`flatVrViewIsDrawnStraight` compares the drawn view with the scene: passes
for VR180, 360 top-bottom, 360 one eye and a 200-degree fisheye pair. The
owner's file was measured only, its picture not looked at.

**The late hand-over.** Same cause found here, but #623 has the fix, and more:
mine is dropped. Run on this PC, merged with `main`: 80 of 80 repeats of the
hand-over tests passed (the numbers are on #623), then merged as
a65edba6e45f55dfe992cfc95d26666020b04138. That build is what is installed now:
four files opened at once went to one window in about 0.2 s, 5 of 5. The VR
numbers above are from e15a292, the same code but for the hand-over.

**`tests/known-failures-windows.txt`** is empty: all 18 pass here, each alone
and in a full run. #625 says what was wrong with each group.

**A full run** (`test.ps1 -Full`, before the last fixes): one real fault, fixed
in #625, and six `tst_window` functions. `wholeFilmThatWarnsIsNotCutShortAfterNext`
is fixed there too. The other five need the pointer, and the PC's lock screen
was up at every run: `controlsFadeAndReturn`,
`controlsStayTheWholeWaitAfterEachMove`, `directDrawingCanBeLimited`,
`pictureDrawnDirectlyWithTheControlsOverIt`, `seekBarTimeTipFollowsANewLength`.
They pass on Linux CI. **Not checked** here; they run once the PC is unlocked
and idle, and a failure then is Windows' to fix.
The run also reached `tst_window`'s 300 s limit in `directDrawingCanBeLimited`,
so the 29 functions after it had not run. Run one by one since: 28 pass, and
`pointerOverAPlayingPictureBringsTheControlsBack` fails, the PC still locked.
It needs the pointer too, so six wait for an unlocked screen, not five.

**Installed** over the owner's copy with `smoke-test.ps1 -Upgrade`, which passed.
Not through `build-windows.ps1`: its window steps can't pass on a locked PC. The
0.5.0 installer that was kept is unchanged (SHA-256 `27D0CABD...E249B303`).

**For the Mac, when it next builds `main`:** the shader, the look for unlabelled
files and `flatVrViewIsDrawnStraight` have not run on a Mac.

### Windows, 2026-12-20, later: nothing left on the PC

On 46a2d33c2e3c5714078080cd4ba7bf5069464416, the screen unlocked.

- The six pointer tests pass. `controlsStayTheWholeWaitAfterEachMove` needed a
  fix in the test (#626): Windows loses one mouse move as mpv's own window comes
  up under the pointer, and the test sent only one.
- A full run (`test.ps1 -Full`, 1121 s): no new failures. `tst_seek
  singlePressIsExact` and `tst_window seekBarTimeTipFollowsANewLength` failed
  once in it and passed in its repeat, then 20 of 20 each alone.
- `tst_window` took 296 s of the 300 s `test.ps1` gave it; it has 600 s now.
- New since: dragging the picture looks around the flat view (#626, asked for by
  the owner; `docs/vr.md`). Installed on the PC. A real mouse drag there turned
  the view with no pause, and the 8K60 clip still plays with no frame dropped.
- For the Mac, with the rest: `aDragLooksRoundTheFlatVrView` has not run there.
