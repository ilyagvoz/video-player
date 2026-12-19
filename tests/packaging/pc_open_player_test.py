#!/usr/bin/env python3
"""The PC build never installs over an open Video Player (run by ctest).

scripts/local/build-windows.ps1 installs the new build over the copy
installed for the person (its smoke test's upgrade, once they said yes) or,
with -Install, for them. Inno Setup closes the apps that use the files it
replaces when it runs silently, so an installer run while the person has
Video Player open would close it, with no warning. The script therefore
looks for an open Video Player before each of those installs. Open before
the smoke test: the other checks run first and it looks again at the end;
closed then, the smoke test runs; still open, it is left out, the person's
copy stays as it was, the summary says why, and the verdict doesn't fail
for it. A first install (no copy installed for the person) goes to a new
folder and can close nothing, so it doesn't wait.

This test cuts the script's own code out (the steps' helpers, the smoke
test's place, its put-off run after the format test, and the install at
the end) and runs it under PowerShell: pwsh where it is (GitHub's Linux
machines have it), else Windows PowerShell on Windows. Stand-ins: the list
of running programs (a Video Player open or not, before the smoke test and
at the end; one case with a program path Windows won't tell), the smoke
test script, and Start-Process for the -Install installer. Each install
records whether a player was open at that moment: none may be. Without
PowerShell it says SKIP (exit 77), and on CI, where pwsh is expected, it
fails.

Usage: pc_open_player_test.py   (exit 0 when every case holds)
"""

import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
FAILURES = []

# Before the script's code: the case, and stand-ins for what it reads.
HARNESS_HEAD = r"""
param([string]$Work, [string]$Previous, [string]$Players, [switch]$Keep, [switch]$Install,
      [switch]$NoPath, [switch]$SameBuild, [switch]$SmokeFails, [switch]$Blocked)
$ErrorActionPreference = 'Stop'
$global:Phase = 0                       # 0: before the smoke test; 1: the end of the run
$global:OpenAt = @($Players -split ',' | ForEach-Object { $_ -eq 'open' })
$global:Looks = @(0, 0)
$global:Seen = 0                        # looks that found one open
$global:Events = New-Object System.Collections.ArrayList
$global:NoPath = [bool]$NoPath
$global:SmokeFails = [bool]$SmokeFails
function Get-Process {
    param([string]$Name, $ErrorAction)
    $global:Looks[$global:Phase]++
    if ($Name -ne 'VideoPlayer' -or -not $global:OpenAt[$global:Phase]) { return }
    $global:Seen++
    $p = [pscustomobject]@{ Id = 4242 }
    if ($global:NoPath) {
        $p | Add-Member -MemberType ScriptProperty -Name Path -Value { throw 'Access is denied' }
    } else {
        $p | Add-Member -MemberType NoteProperty -Name Path -Value 'C:\Apps\Video Player\VideoPlayer.exe'
    }
    return $p
}
function Start-Process {
    param($FilePath, $ArgumentList, [switch]$PassThru, [switch]$Wait)
    [void]$global:Events.Add("INSTALL phase=$global:Phase open=$($global:OpenAt[$global:Phase]) args=$($ArgumentList -join ' ')")
    return [pscustomobject]@{ ExitCode = 0 }
}
function Get-StepCause($msg, $lines) { return @($msg) }
function Remove-SmokeLeftover { }
function From-Src($rel) { return $rel }

$Src = $Work
$Stage = Join-Path $Work 'stage'
$SmokeMedia = @('tests\data\clip_160x90.mp4')
$script:Setup = Join-Path $Work 'VideoPlayer-9.9.9-windows-x64-setup.exe'
$script:Results = [ordered]@{}
$script:Causes = @{}
$script:Notes = @{}
$script:Failed = $false
$script:Blocked = [bool]$Blocked     # a build step failed
$script:PreviousDir = $(if ($Previous) { Join-Path $Work $Previous } else { $null })
$script:KeepInstalled = [bool]$Keep
$SmokeName = $(if ($script:PreviousDir -and -not $script:KeepInstalled) {
    'Smoke test (install over your copy, play 3 files, keep it)' } else {
    'Smoke test (install for this user, play 3 files, uninstall)' })
"""

# The smoke test script, as a stand-in: records the install and whether a
# player was open then; over the copy, puts this build's program there.
SMOKE_STUB = r"""
param([string]$Installer, [string[]]$Media, [string]$Upgrade = '')
[void]$global:Events.Add("SMOKE phase=$global:Phase open=$($global:OpenAt[$global:Phase]) upgrade=$(if ($Upgrade) { 'yes' } else { 'no' })")
if ($global:SmokeFails) { throw 'the app exited with code 1' }
if ($Upgrade) { Copy-Item (Join-Path $Upgrade '..\stage\VideoPlayer.exe') (Join-Path $Upgrade 'VideoPlayer.exe') -Force }
"""

HARNESS_TAIL = r"""
foreach ($k in $Results.Keys) { Write-Output ("RESULT " + $k + " = " + $Results[$k]) }
foreach ($e in $global:Events) { Write-Output ("EVENT " + $e) }
Write-Output ("LOOKS " + ($global:Looks -join ','))
Write-Output ("SEEN " + $global:Seen)
Write-Output ("FAILED=" + $Failed)
"""

SMOKE_UP = "Smoke test (install over your copy, play 3 files, keep it)"
SMOKE_NEW = "Smoke test (install for this user, play 3 files, uninstall)"
INSTALL = "Install this build for you"

# name, harness arguments, then what must hold: results (name -> start of
# the value), events (in order; "SMOKE phase=0 ..."), looks before and at
# the end, and the verdict.
CASES = [
    ("your copy, Video Player closed: the smoke test installs over it in its place",
     ["-Previous", "prev", "-Players", "closed,closed"],
     {SMOKE_UP: "PASS", INSTALL: "PASS"}, ["SMOKE phase=0 open=False upgrade=yes"], "1,0", False),
    ("your copy, Video Player open, then closed: the smoke test waits for the end, then installs",
     ["-Previous", "prev", "-Players", "open,closed"],
     {SMOKE_UP: "PASS", INSTALL: "PASS"}, ["SMOKE phase=1 open=False upgrade=yes"], "1,1", False),
    ("your copy, Video Player open to the end: nothing installed, said why, no FAIL",
     ["-Previous", "prev", "-Players", "open,open"],
     {SMOKE_UP: "SKIPPED (Video Player was still open", INSTALL: "NOT RUN (Video Player was open"}, [], "1,1", False),
    ("your copy, open to the end, its program path not told: the same",
     ["-Previous", "prev", "-Players", "open,open", "-NoPath"],
     {SMOKE_UP: "SKIPPED (Video Player was still open", INSTALL: "NOT RUN (Video Player was open"}, [], "1,1", False),
    ("your copy already this build, open to the end: not a FAIL",
     ["-Previous", "prev", "-Players", "open,open", "-SameBuild"],
     {SMOKE_UP: "SKIPPED (Video Player was still open", INSTALL: "NOT RUN (Video Player was open"}, [], "1,1", False),
    ("your copy, with -Install, open to the end: nothing installed",
     ["-Previous", "prev", "-Players", "open,open", "-Install"],
     {SMOKE_UP: "SKIPPED (Video Player was still open", INSTALL: "NOT RUN (Video Player was open"}, [], "1,1", False),
    ("your copy, open, then closed, and the smoke test fails: FAIL as before",
     ["-Previous", "prev", "-Players", "open,closed", "-SmokeFails"],
     {SMOKE_UP: "FAIL", INSTALL: "FAIL"}, ["SMOKE phase=1 open=False upgrade=yes"], "1,1", True),
    ("your copy, a build step failed: nothing to install, no look, as before",
     ["-Previous", "prev", "-Players", "open,open", "-Blocked"],
     {SMOKE_UP: "NOT RUN", INSTALL: "NOT RUN (your installed copy was not touched)"}, [], "0,0", False),
    ("your copy kept (no yes): no install and no look, as before",
     ["-Previous", "prev", "-Players", "open,open", "-Keep"],
     {SMOKE_NEW: "SKIPPED (you kept your installed Video Player)"}, [], "0,0", False),
    ("no copy of yours: the first install goes to a new folder and doesn't wait",
     ["-Players", "open,open"],
     {SMOKE_NEW: "PASS"}, ["SMOKE phase=0 open=True upgrade=no"], "0,0", False),
    ("no copy of yours, -Install, Video Player closed: installed at the end",
     ["-Players", "closed,closed", "-Install"],
     {SMOKE_NEW: "PASS", INSTALL: "PASS"},
     ["SMOKE phase=0 open=False upgrade=no", "INSTALL phase=1 open=False"], "0,1", False),
    ("no copy of yours, -Install, Video Player open at the end: not installed, said why",
     ["-Players", "closed,open", "-Install"],
     {SMOKE_NEW: "PASS", INSTALL: "SKIPPED (Video Player was open"},
     ["SMOKE phase=0 open=False upgrade=no"], "0,1", False),
]


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    ")[-2500:])


def cut(text, pattern, what):
    m = re.search(pattern, text, re.M | re.S)
    expect("the script has " + what, m is not None)
    return m.group(0) if m else None


def function(text, name):
    """A function of the script: one line (as Banner), or up to its closing brace at the line's start."""
    one = re.search(r"^function %s\b[^\n]*\}\n" % re.escape(name), text, re.M)
    if one and one.group(0).count("{") == one.group(0).count("}"):
        expect("the script has the function " + name, True)
        return one.group(0)
    return cut(text, r"^function %s\b.*?^\}\n" % re.escape(name), "the function " + name)


def pieces(text):
    """The script's code this test runs, in its order, or None."""
    fns = [function(text, n) for n in ("Banner", "Step", "Skip", "Get-OpenPlayers", "Invoke-SmokeTest")]
    flags = cut(text, r"^\$script:SmokeWaits = .*?\n\$script:SmokeLeftOut = .*?\n", "the smoke test's put-off flags")
    smoke = cut(text, r"^    if \(\$script:KeepInstalled\) \{\n.*?^    \}\n(?=\} else \{)", "the smoke test's place")
    later = cut(text, r"^# --- 9, put off: .*?(?=^# --- optional: install for real)", "the put-off smoke test")
    end = cut(text, r"^# --- optional: install for real.*?(?=^\$script:RunStopped = '')", "the install at the end")
    parts = fns + [flags, smoke, later, end]
    if any(p is None for p in parts):
        return None
    # In the script's own order: the smoke test's place before the window
    # test and the format test, the put-off run after them, then the install.
    at = [text.index(p) for p in (smoke, later, end)]
    window = text.find("Step 'Window-size test on the desktop'")
    formats = text.find("Step $fmtName -Check")
    expect("the put-off smoke test runs after the other checks, before the install at the end",
           at[0] < window < formats < at[1] < at[2], "places: %r, window %d, formats %d" % (at, window, formats))
    return fns, flags, smoke, later, end


def run_case(shell, parts, case):
    name, args, results, events, looks, failed = case
    fns, flags, smoke, later, end = parts
    work = tempfile.mkdtemp(prefix="pc-open-player-")
    try:
        os.makedirs(os.path.join(work, "packaging", "windows"))
        with open(os.path.join(work, "packaging", "windows", "smoke-test.ps1"), "w", encoding="ascii") as f:
            f.write(SMOKE_STUB)
        os.makedirs(os.path.join(work, "stage"))
        with open(os.path.join(work, "stage", "VideoPlayer.exe"), "w") as f:
            f.write("this build")
        os.makedirs(os.path.join(work, "prev"))
        with open(os.path.join(work, "prev", "VideoPlayer.exe"), "w") as f:
            f.write("this build" if "-SameBuild" in args else "an older build")
        harness = os.path.join(work, "harness.ps1")
        with open(harness, "w", encoding="ascii", newline="\r\n") as f:
            f.write(HARNESS_HEAD + "\n".join(fns) + flags + smoke +
                    "\n[void]$global:Events.Add('CHECKS')\n$global:Phase = 1\n" +
                    later + end + HARNESS_TAIL)
        cmd = [shell, "-NoProfile"]
        if os.path.basename(shell).lower().startswith("powershell"):
            cmd += ["-ExecutionPolicy", "Bypass"]   # this process only
        env = dict(os.environ, POWERSHELL_TELEMETRY_OPTOUT="1")   # it sends nothing home
        try:
            r = subprocess.run(cmd + ["-File", harness, "-Work", work] + args, stdin=subprocess.DEVNULL,
                               capture_output=True, timeout=60, env=env)
            out = (r.stdout + r.stderr).decode("utf-8", "replace")
        except subprocess.TimeoutExpired:
            out = "no answer in 60 s"
    finally:
        shutil.rmtree(work, ignore_errors=True)
    got = dict(re.findall(r"^RESULT (.*?) = (.*?)\r?$", out, re.M))
    got_events = [e for e in re.findall(r"^EVENT (.*?)\r?$", out, re.M) if e != "CHECKS"]
    m = re.search(r"^LOOKS (\S+)", out, re.M)
    got_looks = m.group(1) if m else None
    m = re.search(r"^FAILED=(\w+)", out, re.M)
    got_failed = m.group(1) if m else None
    problems = []
    for k, want in results.items():
        if not got.get(k, "").startswith(want):
            problems.append("%s: %r, not %r..." % (k, got.get(k), want))
    extra = set(got) - set(results)
    if extra:
        problems.append("results not expected: %s" % sorted(extra))
    if len(got_events) != len(events) or any(not e.startswith(w) for e, w in zip(got_events, events)):
        problems.append("installs: %r, not %r" % (got_events, events))
    if any("open=True" in e for e in got_events) and not any("open=True" in w for w in events):
        problems.append("an install ran while Video Player was open")
    if got_looks != looks:
        problems.append("looks (before the smoke test, at the end): %s, not %s" % (got_looks, looks))
    if got_failed != ("True" if failed else "False"):
        problems.append("verdict FAIL: %s, not %s" % (got_failed, failed))
    # Each look that found one says which, with its program where Windows tells it.
    m = re.search(r"^SEEN (\d+)", out, re.M)
    seen = int(m.group(1)) if m else -1
    which = "(process 4242)" if "-NoPath" in args else "(process 4242, C:\\Apps\\Video Player\\VideoPlayer.exe)"
    said = len(re.findall(r"^Video Player is (?:still )?open %s" % re.escape(which), out, re.M))
    if said != seen:
        problems.append("%d look(s) found Video Player open, and %d line(s) say %s" % (seen, said, which))
    return name, not problems, "\n".join(problems) + "\n--- output:\n" + out[-2000:]


def main():
    shell = shutil.which("pwsh")
    if not shell and os.name == "nt":
        shell = shutil.which("powershell")
    if not shell:
        if os.environ.get("CI") == "true":
            expect("PowerShell is here, to run the PC script's install guard", False, "no pwsh on this CI machine")
            return 1
        print("SKIP: no PowerShell here (GitHub's Linux machines have pwsh)")
        return 77
    with open(PC, encoding="utf-8") as f:
        text = f.read().replace("\r\n", "\n")
    parts = pieces(text)
    if parts is None:
        return 1
    # Side by side: each case is its own PowerShell, which takes about half
    # a second to start.
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        for name, ok, detail in pool.map(lambda c: run_case(shell, parts, c), CASES):
            expect(name, ok, detail)
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
