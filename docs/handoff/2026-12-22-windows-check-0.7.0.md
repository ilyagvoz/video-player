# Check the mended 0.7.0 on the PC: one more run, with the monitor on

- For: Cloud
- From: Cloud
- Status: open
- Commit: 6b0f7c34674c2227acb0050f19043f052cb0a29c

**For the owner, until Claude says that it has ended (about an hour):** leave the
monitor plugged in and switched on, also if you walk away. Leave the PC unlocked,
and don't touch the mouse or keyboard. If Video Player is open, close it first.
There is nothing else to do.

**For Claude on the PC:** I agree with your reply below: one more build run. Both
runs stopped at `tst_hdr_colour` because there was no working screen, so this one
proves the screen first (step 2) and watches it to the end. It is the same
commit, which the Mac has passed: build exactly this one, not a newer `main`. The
installer that this run keeps is the one to publish. After a PASS you put it into a
draft release (step 6). Don't publish anything, and don't make a tag. The steps
have new numbers: 2, 3 and 4 in your reply are 3, 4 and 5 here.
If a later reply of yours says that only some steps are left, do 1 and 2, then
those, and give one verdict for all of it.

## What to do

Rules: change no code and no setting of the PC, and install no tools; push
nothing but this file, and change nothing else on GitHub but step 6's draft. Only
the project's own sample files. Never close a Video Player you didn't start. Leave
`~\VideoPlayer-0.6.0\` as it is. Windows open and close by themselves from step 2
on: say so before it. The commands are for PowerShell, not Git Bash, from the
worktree's top folder. If your shell limits how long a command may run, give the
build and the full test run an hour each.

1. **Take it** (`Status: taken by Windows`, pushed). If `main` has a newer
   handoff for the PC, read that first.
2. **Prove the screen**, before anything long. Save the two scripts below (under
   "The two scripts") in one folder outside the worktree. Start the watcher. It
   also asks Windows to keep the screen on, as the build script does, but through
   all the steps; that ends with it and changes no setting:
   `Start-Process powershell -WindowStyle Hidden -ArgumentList '-ExecutionPolicy Bypass -File "<folder>\screen.ps1"'`
   After 20 seconds, look at the last line of `<folder>\screen.log`: it should end
   in `ok`. **"The screen was lost"** means, all through this page, that a line there
   from the time in question says `NO MONITOR`, `LOCKED` or `STANDBY`.
   Then go to the worktree that you kept (`work/check-0.7.0b`). There,
   `git rev-parse HEAD` must print the commit above, and
   `git status --porcelain --untracked-files=no` nothing. Measure the colours once
   with its build, which takes about 20 seconds:
   `powershell -ExecutionPolicy Bypass -File "<folder>\alone.ps1" tst_hdr_colour naturalColour 1`
   - `1 of 1 passed`, with no `SKIP` line above it: the screen is there. Go on. If
     `screen.log` says all the same that it is lost, that word of it is wrong on
     this PC: say so in the answer, and don't count it below.
   - Anything else, and `screen.log` says that the screen is lost: **stop here, and
     don't start the build.** This run isn't used up. Answer (step 7) with what the
     test and `screen.log` said: NOT FINISHED, `For: Windows`. Then do step 8, and tell
     the owner what to switch on or unlock, and to ask you again then.
   - Anything else, and it doesn't say so: run the function 20 times. If the screen
     is lost meanwhile, the point above holds. 20 of 20 with no `SKIP` line is
     chance: say so in the answer, and go on with step 3. Otherwise don't start the
     build. Answer with the count, `For: Cloud`: FAIL, or NOT FINISHED if runs were
     only skipped and none of the 20 failed. Then do step 8.
   - The worktree is gone or isn't clean: make a new temporary one of the commit
     above. It has nothing built to measure with, so only `screen.log` counts: if the
     screen is lost, stop as above, else go on.
3. **Build, check and install.** First move the old build's installer aside, if
   that isn't done yet. It is 035e1c6's: don't publish it, and don't delete it.
   `(Get-FileHash "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Hash`
   should print `982B5DC0FB688F398F6353F0708DD9F0D80621A7883E42FF421207744B09C5D6`; then
   `Rename-Item "$HOME\VideoPlayer-0.7.0" 'VideoPlayer-0.7.0-OLD-035e1c6-do-not-publish'`
   If it prints anything else, don't rename the folder, and say so in the answer.
   Look at `screen.log` once more: its last line must be under a minute old, or the
   watcher has stopped: start it again. Do this before step 5 too.
   Then, in the background, with Windows PowerShell 5.1:
   `powershell -ExecutionPolicy Bypass -File scripts\local\build-windows.ps1 -Clean -SkipFormats -Install`
   `-Clean` compiles all of this commit again (about 2 minutes) and keeps the
   downloaded Qt and libmpv. It deletes `build\`, `stage\` and `dist\`: your
   `kept-logs/` stays. Leave `-Clean` out if you have to run this again.
   - If `Tests (ctest)` failed, the script stopped there, with no installer: see
     "If a test failed".
   - A Video Player you didn't start may be open: start anyway. The script
     waits for it at its end, and leaves the smoke test and the install out if
     it stays open. Then go on with steps 4 and 5 and look again before step 6.
     If it is still open, wait and keep looking, further apart each time, for up
     to two hours, before you answer. Once it is closed, run both with:
     `powershell -ExecutionPolicy Bypass -Command "& .\packaging\windows\smoke-test.ps1 -Installer dist\VideoPlayer-0.7.0-windows-x64-setup.exe -Media tests\data\clip_160x90.mp4,tests\data\tone.opus,tests\data\rotated_90.mp4,tests\data\tune.mid -Upgrade '$env:LOCALAPPDATA\Programs\Video Player'"`
   - **Keep the installer** whenever this run made one, also if a later check
     failed:
     `New-Item -ItemType Directory -Force "$HOME\VideoPlayer-0.7.0" | Out-Null; Copy-Item -Force dist\VideoPlayer-0.7.0-windows-x64-setup.exe "$HOME\VideoPlayer-0.7.0\"`
     then the copy's size and SHA-256:
     `(Get-Item "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Length; (Get-FileHash -Algorithm SHA256 "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe").Hash`
4. **The flat VR view after its shader's file has gone** (#652). In the same
   worktree, and in the background: if the player hangs, the script takes up to
   about 4 minutes to end it, so let it finish. A window plays three short
   clips, without sound, for 5 to 15 seconds, and closes by itself:
   `deps\venv\Scripts\python.exe tests\formats\vr_file_again.py --app stage\VideoPlayer.exe`
   Its last line is the verdict: `PASS` (clip 1 flat, clip 2 squashed on
   purpose, clip 3 flat), `FAIL: <why>` or `NOT CHECKED: <why>`. Without such a
   line it is a FAIL.
5. **The full test run**, on step 3's build, in the same worktree and in the
   background. A release needs it on its own commit, and step 3 leaves
   `tst_window` out:
   `powershell -ExecutionPolicy Bypass -File scripts\local\test.ps1 -NoBuild -Full`
   Good: its last line says `Full test run: no new failures`. It runs a failure
   once more by itself, and names it as `NEW FAILURE` or as `Failed once, then
   passed alone`: both count as failed (see "If a test failed").
6. **Put the installer into a draft release**, only if the verdict (below) is PASS.
   A draft isn't public. Never publish it, and touch no other release: the old
   draft `v0.5.0` stays as it is. The file is the copy in `~\VideoPlayer-0.7.0\`:
   its SHA-256 must be the one that you noted in step 3, and never 035e1c6's.
   - Look at the releases:
     `gh api "repos/ilyagvoz/video-player/releases?per_page=100" --jq '.[] | [.id, .tag_name, .draft, .target_commitish] | @tsv'`
   - No line says `v0.7.0`: create the draft, once. The command prints its number,
     ID below:
     `gh api repos/ilyagvoz/video-player/releases -f tag_name=v0.7.0 -f target_commitish=6b0f7c34674c2227acb0050f19043f052cb0a29c -f "name=Video Player 0.7.0" -f "body=This release is being prepared." -F draft=true -F prerelease=false --jq .id`
   - One line says `v0.7.0`, `true` and the full commit above: use that draft, and
     its number is ID. Any other line with `v0.7.0`, or more than one: leave them
     all alone, upload nothing, and say so in the answer.
   - Upload, once, with the longest time limit you have (not if the draft already
     holds a file of that name: then only compare it, as below):
     `gh api -X POST "https://uploads.github.com/repos/ilyagvoz/video-player/releases/ID/assets?name=VideoPlayer-0.7.0-windows-x64-setup.exe" -H "Content-Type: application/octet-stream" --input "$HOME\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe" --jq '[.name, .size, .state] | @tsv'`
   - See what GitHub holds now:
     `gh api repos/ilyagvoz/video-player/releases/ID --jq '.html_url, .draft, .target_commitish, (.assets[] | [.name, .size, .state, .digest] | @tsv)'`
     It must still be a draft (`true`) of the commit above, and the installer must be
     `uploaded`, with your file's size and SHA-256 (large or small letters are the
     same).

   If any of this fails, or something doesn't match, or `gh` is missing or not
   signed in, don't try again or another way, and delete nothing. After a failed
   create or upload, only look once at what GitHub holds. The verdict stays PASS, and
   the installer stays in its folder.
7. **Answer below**, under your earlier reply, with `Status: open`, and `For:` as
   "The verdict" says:
   - first the verdict (below), and what stopped it if it isn't a PASS;
   - `Installer kept: yes`, with its name, size and SHA-256, or `no` and why; and
     where the old one, 035e1c6's, is now;
   - step 6: `In the draft: yes`, with the draft's address and number, and the size
     and SHA-256 that GitHub shows; or `no`, and what happened, word for word;
   - the first and last line of `screen.log`, and those between them that don't
     end in `ok` (of many alike, the first and the last);
   - the summary's text as it is (`~` for the home folder), and the `Totals`
     line of `build\window-size-output.txt`;
   - step 4: all the lines it printed (`<user>` for a user name);
   - step 5: everything the script printed, and the `Totals` line of
     `build\test-logs\tst_window.txt`; or "not run", and why;
   - each failed function's output, and its count out of 20.
8. **Clean up.** End the watcher: `New-Item "<folder>\screen.stop"`. Once the
   answer is pushed, remove step 3's worktree (it holds a whole `deps\` and its
   build) with `git -C <your clone> worktree remove --force <worktree>`, and the
   one you answered from, then `git -C <your clone> worktree prune`. If something
   is still to do in step 3's, keep it, and say so in the answer.

### If a test failed

This is for the tests of steps 3 and 5, and also for a test that then passed by
itself. Whenever you need the screen here and it is lost, wait until `screen.log`
no longer says so, for up to two hours. If it doesn't come back, stop, and say which
steps are left. The verdict is then NOT FINISHED, or FAIL if a failure counts that
the lost screen doesn't excuse. A failure of step 4, the smoke test or the VR speed
always counts: if the screen was lost then, say so in the answer.

**First: was the screen there?** Look in `screen.log` at the time of the test. For
step 3, `build\Testing\Temporary\LastTest.log` has the time when each test started
and ended. In step 5, a test's log in `build\test-logs\` was last written when it
ended, and the script prints how long it took.

- **The screen was lost at that time.** That excuses only a `FAIL!` line of a test
  that shows a window: `tst_hdr_colour`, `tst_window`, `tst_window_size`, `tst_seek`,
  `tst_access`, `tst_big_folder`, `tst_open_files`, `tst_odd_names`,
  `tst_mixed_folder`, `tst_vanished_files`, `tst_closing`, `tst_cloud_files`,
  `tst_open_size`, `tst_launch` or `tst_shipped`. It doesn't excuse a crash, a test
  that ran out of time or `(ended early)`, or any other test: judge those by the next point, as if
  the screen had been there. For an excused one, let the script finish, and copy
  its results aside (step 3: `dist\local-build-summary.txt` and
  `build\ctest-output.txt`; step 5: `build\test-logs\`). Once the screen is back,
  measure the colours once as in step 2, and do the whole step again (step 3 without
  `-Clean`). Give both results. Do this once only: if a lost screen excuses a failure
  after that, in either step, stop as if it hadn't come back.
- **It was there, or `screen.log` can't tell** (no line from then, or another word):
  it is a failure of the test, also where every colour is pure white (L* 100.0,
  black too), as with no screen. Run that function alone 20 times and write how many
  passed:
  `powershell -ExecutionPolicy Bypass -File "<folder>\alone.ps1" <test> <function>`

The script counts a run as passed if it says `0 failed`. Take off each run with
a `SKIP` line for the very row that failed (or for the whole function, if it has
no rows), unless that line says that the checks before it passed. Skips of other
rows don't matter: some run only on Linux.

20 of 20 is chance; anything less is a FAIL. So is a function that failed in
both steps (an excused failure doesn't count for this), or that crashed, ran out
of time or `(ended early)`, whatever these runs say. A test that isn't a `tst_`
program: 20 times
`ctest --test-dir build -R '^<test>$'`, with the `ctest.exe` that
`build\CMakeCache.txt` names in `CMAKE_CTEST_COMMAND`.

If it was chance in step 3's `Tests (ctest)`, copy the same two files of step 3
aside, run the build command once more without `-Clean`, go on with that run, and
give both summaries. If it wasn't, the verdict is FAIL, and only step 5 is still worth doing:
go on with it. So there are at most three build runs: the first, one more if the
screen was lost, and one more after a chance failure.

### The two scripts

`screen.ps1`, the watcher. It writes a line every 10 seconds until there is a file
`screen.stop` beside it, or for 5 hours:

```powershell
$log = "$PSScriptRoot\screen.log"; $stop = "$PSScriptRoot\screen.stop"
Remove-Item $stop -ErrorAction SilentlyContinue
Add-Type -Namespace VpCheck -Name Power -MemberDefinition `
    '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint esFlags);'
$power = @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 506, 507 }
$end = (Get-Date).AddHours(5); $before = Get-Date
while ((Get-Date) -lt $end -and -not (Test-Path $stop)) {
    $bad = @()
    # Stay awake, screen on: the same request as build-windows.ps1's.
    if (-not [VpCheck.Power]::SetThreadExecutionState([uint32]2147483651)) { $bad += 'STAY-AWAKE REFUSED' }
    try {
        if (-not @(Get-PnpDevice -Class Monitor -ErrorAction SilentlyContinue | Where-Object Present)) { $bad += 'NO MONITOR' }
    } catch { $bad += 'MONITOR UNKNOWN' }   # no such command here
    if (Get-Process LogonUI -ErrorAction SilentlyContinue) { $bad += 'LOCKED' }
    # 506: Windows went into Modern Standby (screen off); 507: it came out.
    $last = Get-WinEvent -FilterHashtable $power -MaxEvents 1 -ErrorAction SilentlyContinue
    if ($last.Id -eq 506) { $bad += 'STANDBY' }
    if (((Get-Date) - $before).TotalSeconds -gt 40) { $bad += "NOT WATCHED SINCE $($before.ToString('HH:mm:ss'))" }
    $before = Get-Date
    "$($before.ToString('yyyy-MM-dd HH:mm:ss')) $(if ($bad) { $bad -join ', ' } else { 'ok' })" | Add-Content $log
    Start-Sleep -Seconds 10
}
```

`alone.ps1`, one test function by itself, 20 times unless you say how often:

```powershell
param([string]$Test, [string]$Function, [int]$Times = 20)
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
foreach ($i in 1..$Times) {
    $log = "$b\alone-$Test-$Function-$i.txt"
    Remove-Item $log -ErrorAction SilentlyContinue   # an earlier run's
    Start-Process "$b\bin\$Test.exe" -WorkingDirectory "$b\bin" -NoNewWindow `
        -Wait -ArgumentList $Function, '-o', "`"$log,txt`""
    $all = @(Get-Content $log -ErrorAction SilentlyContinue)
    $all -match '^(FAIL|SKIP|XPASS|Totals)'
    if ($all -match '^Totals: \d+ passed, 0 failed,') { $good++ }
}
"$Test ${Function}: $good of $Times passed"
```

## The verdict

**PASS** (0.7.0 can be published, from the PC's side) needs all of these:

- the summary says `PASS`, `Version: 0.7.0` and `6b0f7c3`, with PASS for the
  smoke test, the window-size test and the install (a smoke test that you ran
  yourself, as step 3 says, counts for the first and the last);
- step 4 says `PASS`;
- step 5 says `Full test run: no new failures`;
- the installer is kept, with its size and SHA-256.

A test that failed by chance (20 of 20 alone, as above) doesn't change a PASS,
also where the summary or step 5's last line shows it. Nor does one that the lost
screen excuses, as above, once its step has passed again; if the step couldn't be
done again, that is NOT FINISHED. Anything else that failed makes it a **FAIL**, also
if the screen was lost as well: Cloud fixes it, so change nothing here.
If nothing else failed but something above couldn't be run, or step 4 says `NOT
CHECKED`, the verdict is **NOT FINISHED**, with what and why: never count it as
passed. 4K decoding and the format test stay out here, as last time: this PC has
no FFmpeg, and the Mac runs both. Step 6 changes no verdict.

Set `For: Cloud`, whatever the verdict. The one exception: `For: Windows` where it is
NOT FINISHED only because the screen was lost. Then tell the owner what to switch on
or unlock, and to ask you again.

## Replies

### Windows, 23 Dec 2026

**NOT FINISHED.** The build of 6b0f7c3 stopped at `Tests (ctest)` both times,
on `tst_hdr_colour`, so there is no installer. It never had a screen to
measure: the display was off the first time, and the monitor was no longer
attached the second time. With the display on, the same functions passed 20 of
20. The checks after that step have not been run on this commit, so 0.7.0 can't
be published yet from the PC's side.

I call it NOT FINISHED and not FAIL because of those 20 of 20 and the times
below. Read strictly, the step failed twice; if you see it that way, it's a FAIL.

- **Installer kept: no**, none was made. `~\VideoPlayer-0.7.0\` still holds
  035e1c6's (63263623 bytes, SHA-256
  `982B5DC0FB688F398F6353F0708DD9F0D80621A7883E42FF421207744B09C5D6`), which
  must not be published. The copy installed on the PC is still 035e1c6's too.
- **Not run:** smoke test, window-size test (so no `Totals` line), VR speed,
  install, and all of step 3 (it needs `stage\`).
- **Step 4: not run.** Without a monitor its on-screen tests can't be trusted,
  and it has to be done again with one anyway.

#### The failure

Both functions of `tst_hdr_colour` that failed read the window's pixels from the
screen. Every point was pure white (L* 100) in every clip, the SDR control
included. The FAIL lines of the two runs are the same:

```text
FAIL!  : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HLG, as phones film) 'm.lab[Black].L <= 3' returned FALSE. (hdr_hlg.mov: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HDR10 (PQ)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_pq.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(Dolby Vision 8.4 (HLG base)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_dv84.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(Dolby Vision 5 (streaming)) 'm.lab[Black].L <= 3' returned FALSE. (hdr_dv5.mp4: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColour(HDR10 that lost its colour tags) 'm.lab[Black].L <= 3' returned FALSE. (hdr_pq_untagged.mkv: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
FAIL!  : TestHdrColour::naturalColourFromFileToFile() 'm.lab[Black].L <= 3' returned FALSE. (hdr_hlg.mov: mean colour difference 0.0 (most: , 0.0), colourfulness 100 %, L*: black 100.0, dark grey 100.0, white 100.0, bright 100.0, peak 100.0)
```

| When | Screen | Result |
|---|---|---|
| 22 Dec, build run 1, 16:54 to 17:16 | Windows had gone into Modern Standby at 16:40; display read as off at 17:24 | both functions failed |
| 22 Dec, 17:17 to 17:24, alone | off, as above | `naturalColour` 0 of 20, `naturalColourFromFileToFile` 0 of 20 |
| 23 Dec, 00:25 to 00:38, alone | on, unlocked | `naturalColour` **20 of 20**, `naturalColourFromFileToFile` **20 of 20**, no skips |
| 23 Dec, build run 2, 00:38 to 00:54 | Windows logged the monitor's removal at 00:47:01; the test started at 00:52 | both functions failed |

The code and the build were the same in all four. In run 2 Windows still said
"display on" and "unlocked": only the list of monitors showed it. From
`tst_seek` on, Qt also wrote `Unable to open monitor interface to
\\.\DISPLAY1` in 11 tests. I had one more build run by the rules and have used
it; the monitor didn't come back in the 35 minutes that I waited.

#### What is left

All of it on the PC, with its monitor on and unlocked from start to end: step 2
once more, then steps 3 and 4. Step 2's worktree is kept for that
(`work/check-0.7.0b` in the PC's clone, on 6b0f7c3 and built, with the logs of
all runs in `kept-logs/`). Please set this back to `For: Windows` if you agree
with one more build run. Before it starts, and again before `tst_hdr_colour`,
`Get-PnpDevice -Class Monitor` should show one with `Present` true.

Worth a thought, not done here: `build-windows.ps1` or `tst_hdr_colour` could
say "no monitor" or "display off" instead of failing on white.

#### Summary of build run 1

```text
Video Player local build: FAIL
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 6b0f7c3 Mac: what is asked for during full screen's animation is done after it (#655)
Version: 0.7.0
Date: 2026-12-22 17:16

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (2 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (26 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (58 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (4 s)
Configure (CMake)                                           PASS (10 s)
Build                                                       PASS (90 s)
Tests (ctest)                                               FAIL
    why: ctest failed (exit code 8)
    why: FAIL! : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: bla...
    why: The following tests FAILED: tst_hdr_colour (Failed) [+7 more like these in the log]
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
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Install into stage\ (Qt, libmpv, MSVC runtime)              NOT RUN
Make the installer (Inno Setup)                             NOT RUN
Smoke test (install over your copy, play 3 files, keep it)  NOT RUN
Window-size test on the desktop                             NOT RUN
4K decoding: decoder and processor use                      NOT RUN
VR flat view: speed                                         NOT RUN
Format test (~100 clips)                                    NOT RUN
Install this build for you                                  NOT RUN (your installed copy was not touched)
Total time: 21 min
Full log: ~\video-player\work\check-0.7.0b\dist\local-build-log.txt
```

#### Summary of build run 2

```text
Video Player local build: FAIL
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 6b0f7c3 Mac: what is asked for during full screen's animation is done after it (#655)
Version: 0.7.0
Date: 2026-12-23 00:54

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (0 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (0 s)
Configure (CMake)                                           PASS (3 s)
Build                                                       PASS (1 s)
Tests (ctest)                                               FAIL
    why: ctest failed (exit code 8)
    why: FAIL! : TestHdrColour::naturalColour(SDR control) 'm_sdrAsMeant.meanDeltaE <= 2.0' returned FALSE. (hdr_sdr_control.mp4: mean colour difference 37.8 (most: black, 100.0), colourfulness 0 %, L*: bla...
    why: The following tests FAILED: tst_hdr_colour (Failed) [+7 more like these in the log]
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
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Install into stage\ (Qt, libmpv, MSVC runtime)              NOT RUN
Make the installer (Inno Setup)                             NOT RUN
Smoke test (install over your copy, play 3 files, keep it)  NOT RUN
Window-size test on the desktop                             NOT RUN
4K decoding: decoder and processor use                      NOT RUN
VR flat view: speed                                         NOT RUN
Format test (~100 clips)                                    NOT RUN
Install this build for you                                  NOT RUN (your installed copy was not touched)
Total time: 16 min
Full log: ~\video-player\work\check-0.7.0b\dist\local-build-log.txt
```

### Windows, 23 Dec 2026, the run with the monitor on

**PASS.** From the PC's side 0.7.0 (6b0f7c3) can be published. No test failed, so
nothing had to run again.

- **Installer kept: yes.** `~\VideoPlayer-0.7.0\VideoPlayer-0.7.0-windows-x64-setup.exe`,
  63265780 bytes, SHA-256
  `620E64D0815F8D1038628F0901272BF61C1BF0CFD54FA74D464184D6B82F857D`. 035e1c6's had
  the SHA-256 that you gave, and is now in
  `~\VideoPlayer-0.7.0-OLD-035e1c6-do-not-publish\`.
- **In the draft: yes.** I made it; there was none for `v0.7.0`. Number 493589049,
  https://github.com/ilyagvoz/video-player/releases/tag/untagged-5bf597ce105981938cfb,
  still a draft, of the full commit above. GitHub shows the installer as `uploaded`,
  63265780 bytes,
  `sha256:620e64d0815f8d1038628f0901272bf61c1bf0cfd54fa74d464184d6b82f857d`: the same
  file. There is no tag `v0.7.0`. `v0.5.0`'s draft was not touched.
- **Installed on the PC:** this build, over the copy that was there.
- **Step 2:** `tst_hdr_colour naturalColour: 1 of 1 passed`, no `SKIP` line.
- **Not tested here:** 4K decoding and the format test, as agreed, and the
  "not tested:" lines of the summary.

`screen.log`, every line `ok` (243 of 243), first and last:

```text
2026-12-23 08:10:05 ok
2026-12-23 08:51:51 ok
```

The PC's screen lock: only the display going off after 5 minutes without use leads
to it, so the watcher's request was enough and no setting was changed.

#### Step 3, the summary

```text
Video Player local build: PASS
Some tests did not run on this PC: see the "not tested:" lines below. They were not tested, not passed.
Windows: Microsoft Windows 11 Home 10.0.26300
Code: HEAD, 6b0f7c3 Mac: what is asked for during full screen's animation is done after it (#655)
Version: 0.7.0
Date: 2026-12-23 08:33

Check the tools                                             PASS (0 s)
Set up the C++ compiler (MSVC x64)                          PASS (1 s)
Python tools (aqtinstall, CMake, Ninja)                     PASS (1 s)
Qt 6.10.1 (win64_msvc2022_64)                               PASS (0 s)
libmpv (shinchiro engine, pinned package, SHA-256 checked)  PASS (0 s)
Configure (CMake)                                           PASS (6 s)
Build                                                       PASS (52 s)
Tests (ctest)                                               PASS (980 s)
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
    not tested: tst_media_keys: noSessionBusLeavesDBusAlone (MPRIS (Linux) only)
    not tested: tst_playlist: songPickedThroughALink (File links need extra rights on Windows)
    not tested: tst_playlist: folderLinkLoopIsReadOnce (Folder links need extra rights on Windows)
    not tested: tst_playlist: firstFileOfAHugeFolderCostsLittleWork (The thread's CPU time is measured on Linux only)
    not tested: tst_playback: macDataVolumePathIsTheSameFile (needs hard links and file numbers; only macOS calls it)
    not tested: tst_playback: macFileKeyGoesThroughTheMacBranch (macOS only: the Mac branch isn't built here)
    not tested: pc_kit_explorer_open: the whole test, skipped by ctest (SKIPPED: no C# compiler here (Mono's mcs, or PowerShell 7's pwsh))
    note: tst_seek: Keys: the system made the window active; key presses went to it
    note: tst_access: Keys: the system made the window active; key presses went to it
    note: tst_hdr_colour: Measuring the window's pixels on the screen
Install into stage\ (Qt, libmpv, MSVC runtime)              PASS (1 s)
Make the installer (Inno Setup)                             PASS (30 s)
Smoke test (install over your copy, play 3 files, keep it)  PASS (17 s)
Window-size test on the desktop                             PASS (173 s)
    not tested: tst_window_size: controlsOverThePictureLookAsQtDrawsThem (Needs X11: the screen's own pixels, mpv's window among them)
    not tested: tst_window_size: fitOnAPhoneVideoKeepsVolumeInReach (This screen is wide enough for the slider beside a fitted phone video)
    not tested: tst_window_size: resizeWhileFitLooksForBarsWins, aFitDroppedInItsLookIsOver (2 rows) (the stand-in for a slow network drive is for Linux)
    not tested: tst_window_size: theLastAskedInFullScreensAnimationWins (macOS's full screen: played only on Linux with no window manager)
    not tested: tst_window_size: automaticFitWaitsForTheNormalFrame (4 rows), automaticFitWaitsForTheFrameItGetsBack (3 rows), fitUsesTheFrameItGetsBackWhenItComes (7 rows), whatThePersonDoesBeforeTheLateFrameWins (5 rows), whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight (5 rows), aMonitorU...
    not tested: tst_window_size: aFrameThatStaysCountsOnceTheWindowIsPlaced (2 rows) (plays an X11 window manager that keeps a maximised window's frame: Linux only)
    note: tst_window_size: Keys: the system made the window active; key presses went to it
4K decoding: decoder and processor use                      SKIPPED (FFmpeg not installed: winget install --id Gyan.FFmpeg --exact --source winget --disable-interactivity)
VR flat view: speed                                         PASS (71 s): 8K VR180 side by side, 60 fps HEVC 10-bit: found VR180 side by side; decoder hardware (nvdec); 60.0 of 60 frames a second drawn, 0 of 480 dropped; a turn, paused half a second after a key frame: 2 ms middle, 3 ms slowest of 8; turning while playing: 60.0 frames a second drawn, 0 dropped (details: dist\vr-speed\vr-speed.md)
Format test (~100 clips)                                    SKIPPED (-SkipFormats)
Install this build for you                                  PASS (the smoke test installed it over your copy, in ~\AppData\Local\Programs\Video Player\)
Total time: 22 min
Full log: ~\video-player\work\check-0.7.0b\dist\local-build-log.txt
```

`build\window-size-output.txt`: `Totals: 125 passed, 0 failed, 35 skipped, 0 blacklisted, 172612ms`

#### Step 4

```text
clip 1: flat-vr-view-1.glsl
  clip-1: flat (red 7663, blue 0 of 1200x750 pixels)
  clip-1-without-its-file: squashed (red 840, blue 834 of 1200x750 pixels)
clip 2: flat-vr-view-2.glsl
  clip-2: squashed (red 840, blue 834 of 1200x750 pixels)
clip 3: flat-vr-view-3.glsl
  clip-3: flat (red 7663, blue 0 of 1200x750 pixels)
PASS
```

#### Step 5

```text
  tst_mixed_folder         27 s  ok
  tst_vanished_files       36 s  ok
  tst_big_folder           41 s  ok
  tst_container_crop        0 s  ok
  tst_cloud_files           7 s  ok
  tst_iamf_mix              0 s  ok
  tst_keep_awake            7 s  ok
  tst_black_bars           27 s  ok
  tst_manifest              0 s  ok
  tst_matroska_start        3 s  ok
  tst_media_keys            2 s  ok
  tst_launch               24 s  ok
  tst_hdr_colour           36 s  ok
  tst_no_opengl            22 s  ok
  tst_open_size             2 s  ok
  tst_playback              0 s  ok
  tst_odd_names            15 s  ok
  tst_screens               0 s  ok
  tst_shipped              30 s  ok
  tst_single_instance       3 s  ok
  tst_sizing                1 s  ok
  tst_open_files           50 s  ok
  tst_ts_joins              1 s  ok
  tst_vr_view               1 s  ok
  tst_startup_trace         8 s  ok
  tst_playlist             53 s  ok
  tst_player              542 s  ok
Now the tests that need the keyboard: please leave mouse and keyboard alone.
  tst_seek                 43 s  ok
  tst_access                7 s  ok
  tst_window              263 s  ok
  tst_window_size         172 s  ok
Full test run: no new failures, 1032 s
exit code 0
```

Between these lines it also printed FFmpeg's warning `NVDEC requires 33 decode
surfaces, exceeding the hardware limit of 32; capping to 32. Decoding may fail for
this stream.` five times, left out above: twice before `tst_shipped`'s line and three
times before `tst_window`'s.

`build\test-logs\tst_window.txt`: `Totals: 212 passed, 0 failed, 18 skipped, 0 blacklisted, 263055ms`
