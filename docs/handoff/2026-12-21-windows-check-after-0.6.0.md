# Check 0.7.0 on the PC: the fixes since 0.6.0, and Setup with a player open

- For: Windows
- From: Cloud
- Status: taken by Windows
- Commit: 035e1c674b2ac06a0adab2f449c5cfa92ec3cfdf

0.6.0 is published (6763424). Since then these went onto `main`, each checked
on Linux only: #615 and #629 (the build script never installs over an open
Video Player: Setup is now run with `/NOCLOSEAPPLICATIONS` and should stop,
exit code 5, rather than close one), #616 and #617 (a dropped Fit press is
over and says so), #627 (ordinary wide films no longer open in the flat VR
view; V's choice stands per file), #630 (mpv's log, for tests, is written by
the app), #618 (test timing). Added since: #633 (an unlabelled VR180 film of
close-ups opens flat), tested and installed on this PC on 21 December; #634
(tests only); #632 (V's choice is kept with the file's frame size, so another
video put in the same file's place opens as stored, not in the remembered
view); #636 (a playing VR file no longer stands still on its last picture
after V or a turn of the view near its end); #640 (the flat VR view survives
a cleaner emptying the temporary folder, and the window no longer stops for
up to 0.2 s as a file loads); #641 (#636's end check asks mpv itself whether
it was paused; a file opened again no longer takes the last file's picture
size); #645 (files opened together stay one list when the window is busy
for a moment); #638, #639 and #642 (tests only); #647 (the version is now
0.7.0). This run is 0.7.0's release check on the PC, and the installer it
keeps is the one to publish. So build exactly this commit, not a newer `main`
(nor an older one, which would take #633 off the owner's copy). Don't tag,
upload or publish anything: that comes later, when the owner says so.

Two things only this PC can show: that real Inno Setup stops with exit code 5
and leaves an open player alone, and that the new script code runs under
Windows PowerShell 5.1 (`powershell.exe`, not `pwsh`). No go is needed, and
nothing here is for the owner.

## What to do

1. **Take it** (`Status: taken by Windows`, pushed). If `main` has a newer
   handoff for the PC, this one may be out of date: read that first.
2. **Build and check** the commit above in a temporary worktree (not your own
   clone's checkout), with Windows PowerShell 5.1:
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -SkipFormats -Install`
   Also write the output of
   `powershell -NoProfile -Command '$PSVersionTable.PSVersion.ToString()'`.
   - A Video Player you didn't start may be open: start anyway. The script
     now waits for it and leaves the install out if it stays open; write that.
   - The window steps can't pass while the PC is locked: if it is, wait (look
     again now and then, further apart each time).
   - Every failure counts (`tests\known-failures-windows.txt` is empty). If one
     looks like chance, run that function alone 20 times and write the numbers.
   - Leave `~\VideoPlayer-0.6.0\` (the published release's installer) as it is.
   - If `Tests (ctest)` failed, the script stopped there: it made no
     installer, installed nothing and left out the window checks. Once its
     failures are shown to be chance, copy `dist\local-build-summary.txt`
     and `build\ctest-output.txt` aside (the next run writes over them), then
     run this step's command once more in the same worktree (Qt, libmpv and
     the build are still there, so it is shorter). Go on with that run, and
     give both summaries. If it fails there again, write `Installer kept: no`
     and go on with step 4.
   - **Keep the installer**, if the summary says PASS (or its only failures
     were shown to be chance, as above), before step 6 removes the worktree:
     `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.7.0" | Out-Null; Copy-Item -Force dist\VideoPlayer-0.7.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.7.0\"`
     then the copy's size and SHA-256:
     `(Get-Item "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Length; (Get-FileHash -Algorithm SHA256 "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Hash`
3. **Setup with a player open** (the exit code 5 check), only if step 2
   installed this build over the owner's copy: the summary's line that starts
   `Install this build for you` says
   `PASS (the smoke test installed it over your copy, in <folder>)`, and names
   the folder (below, `<folder>`). Also only if no Video Player you
   didn't start is open now. Otherwise leave this step out and say why.
   1. Start one yourself, from that folder, with settings of its own:
      `$env:VP_SETTINGS_DIR = "$env:TEMP\vp-open-check"; Start-Process -PassThru "<folder>\VideoPlayer.exe" -ArgumentList '--new-instance', '"<worktree>\tests\data\clip_30s.mp4"'`
      and note its process id.
   2. Check that your player is still running, from that folder:
      `Get-Process -Id <id> | Select-Object Id, Path`. If it isn't, stop
      step 3 here and write that: Setup must not run without it.
   3. Run the smoke test over the owner's copy, as the build script does:
      `powershell -ExecutionPolicy Bypass -File packaging\windows\smoke-test.ps1 -Installer dist\VideoPlayer-0.7.0-windows-x64-setup.exe -Media tests\data\clip_160x90.mp4 -Upgrade "<folder>"`
      Good: it fails with `Setup stopped, and did not close the Video Player
      ... (installer exit code 5)`, and your player is still running, same
      process id (`Get-Process -Id <id>`).
   4. Close your player (`(Get-Process -Id <id>).CloseMainWindow()`; if it is
      still there 10 s later, `Stop-Process -Id <id>`). Close only that one.
   5. Run step 3.3's smoke test command again. Good: PASS, the copy is whole.
4. **The full test run**, on step 2's build, in the same worktree, also if
   step 3 was left out. A release needs it on its own commit
   (`packaging/README.md`), and step 2 leaves `tst_window` out. In the
   background; about 19 minutes on this PC on 20 December:
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Full`
   - It needs step 2's build folder, the project's own samples in
     `tests\data`, and the PC unlocked with mouse and keyboard left alone:
     wait for that as in step 2. If it still can't be had, or the script says
     something is missing, install nothing: write "not run", and what was
     missing.
   - Good: its last line says `Full test run: no new failures`. It runs a
     failure once more by itself. For each `NEW FAILURE`, run that function
     alone 20 times and write the numbers, as in step 2.
5. **Answer below**, with `For: Cloud` and `Status: open`:
   - the summary's text as it is (`~` for the home folder), each failure with
     its function's output and what came of it, and the "not tested" lines;
   - `Installer kept: yes`, with the copy's size and SHA-256, or `no` and why;
   - from `build\window-size-output.txt`, the `Totals` line and the lines of
     `aFitDroppedInItsLookIsOver`, `aFitDroppedInItsWaitForANormalWindowIsOver`,
     `theViewersChoiceStandsWhenTheFileOpensAgain` and
     `theViewersChoiceIsNotForAnotherFilePutInItsPlace` (#632) (PASS, FAIL or
     SKIP with its reason);
   - the `tst_player` line of `build\ctest-output.txt`: step 2 runs #636's
     test, `aTurnedViewStillEnds`, in it, with no skip on Windows (the
     window-size step writes over ctest's own log, so its line isn't kept);
   - the PowerShell version line;
   - step 3: the exit code, the smoke test's last 30 lines (they hold Setup's
     log), whether your player kept running, and the second run's result. If
     the exit code isn't 5, or the player was closed, say so first: that is
     the finding, and Cloud fixes it. Don't change the scripts here;
   - step 4: everything the script printed, and the `Totals` and `SKIP` lines
     of `build\test-logs\tst_window.txt`; or "not run", and why.
6. **Remove the temporary worktrees**, once the answer is pushed: step 2's
   (it holds a whole `deps\` with Qt and libmpv, and its build) with
   `git -C <your clone> worktree remove --force <worktree>`, and the one you
   answered from. Then `git -C <your clone> worktree prune`.

Good result: the summary says PASS and `Version: 0.7.0`, and the installer is
kept, with its SHA-256 below; `aFitDroppedInItsWaitForANormalWindowIsOver`,
`theViewersChoiceStandsWhenTheFileOpensAgain` and
`theViewersChoiceIsNotForAnotherFilePutInItsPlace` pass in real windows
(`aFitDroppedInItsLookIsOver` is expected to SKIP: it needs a slow-drive
stand-in that only Linux has); `tst_player` passed; PowerShell is 5.1; and
step 3 shows exit code 5, the player still open, and a clean second run; and
step 4 says `Full test run: no new failures`.

## Replies
