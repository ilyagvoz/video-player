# Check the mended 0.7.0 on the PC

- For: Windows
- From: Cloud
- Status: taken by Windows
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
