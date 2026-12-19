#!/usr/bin/env python3
"""The local build's summary is saved, copied and shown, also when the run stops (run by ctest).

The owner runs scripts/local/build-macos.sh on their Mac and
scripts/local/build-windows.ps1 on their PC, and pastes the summary back.
Each script ends by saving the summary in dist/local-build-summary.txt,
beside the log, putting it on the clipboard (pbcopy on the Mac; Set-Clipboard,
else clip.exe, on the PC), reading the clipboard back to be sure, and saying
on the screen whether it is there. A copy that fails never fails the run. A
run that stops early still does all of that, says FAIL with how it stopped,
and shows the step it stopped in as STOPPED.

1. The Mac script's own code (its step machinery, its summary section, its
   traps, and its end, cut out of build-macos.sh) runs under bash with
   stand-in steps and stand-ins for pbcopy and pbpaste:
   - a run that passes, and one with a failed check: the file holds the
     commit, macOS, the version, the date, each step and the log's path; the
     clipboard holds the file's text; the screen says so; the exit code
     follows the verdict;
   - no pbcopy, a pbcopy that never answers (given up after 5 s), and a
     clipboard that reads back other text: the file is saved, the screen
     says why the copy failed, and the verdict and exit code don't change;
   - Ctrl+C in a step (SIGINT to the whole process group, as a terminal
     sends it), in the first step and in a later one, also with a pbcopy
     that never answers; SIGTERM to the group, as a program that started
     the run stops it; and an error in the script itself (an unset variable
     under set -u): the summary is saved and copied, says FAIL with how the
     run stopped, names the step as STOPPED, keeps the steps before it,
     reaches the screen the script started with and the log, and is
     written once;
   - Ctrl+C while a finished run's summary is being copied: the summary
     goes on to its end, on the screen too, and the run keeps its verdict;
   all of it again with BASH_COMPAT=3.2 (as near as this machine gets to
   the Mac's bash 3.2: it doesn't show all of 3.2's ways). Not run here: a
   real Terminal and pasteboard, HUP, and BSD tee, sed and cmp.
2. The PC script: where PowerShell 7 (pwsh) is here, as on GitHub's Linux
   machines, it parses build-windows.ps1, then runs its summary section (cut
   out of the script, with Get-CimInstance and git as they are here) with
   stand-ins for Set-Clipboard and Get-Clipboard and a stand-in cmd.exe that
   keeps the bytes of the file it gives clip.exe: a run that passes, a run that stopped
   in a step, Set-Clipboard failing (clip.exe takes over, given UTF-16 with
   its byte-order mark, so letters outside ASCII arrive whole), and both
   failing. Without pwsh those runs are named as not run (on CI, where
   pwsh is expected, that is a failure). Always, by
   reading: the steps run in one try block whose finally block is the
   summary, the try block's last line clears the stop, and the script stays
   plain ASCII. Whether Windows PowerShell 5.1 and a real clipboard do the
   same is only seen on a PC.

Usage: summary_copy_test.py     (exit 0 when every case holds)
"""

import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
MAC = os.path.join(REPO, "scripts", "local", "build-macos.sh")
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
BASH = shutil.which("bash") or "/bin/bash"
FAILURES = []


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    ")[-4000:])


def read(p):
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read()


def read_bytes(p):
    with open(p, "rb") as f:
        return f.read()


def write_tool(folder, name, body):
    p = os.path.join(folder, name)
    with open(p, "w") as f:
        f.write("#!/bin/bash\n" + body)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def sh_quote(s):
    return "'" + s.replace("'", "'\"'\"'") + "'"


# --- 1. the Mac script ---------------------------------------------------------------

def mac_parts():
    text = read(MAC)
    out = []
    for rx, what in (
            (r"^STEPS=\(\)$.*?^STARTED_ALL=\$SECONDS$", "STEPS=() block"),
            (r"^record\(\) \{[^\n]*\}$", "record()"),
            (r"^set_last\(\) \{[^\n]*\}$", "set_last()"),
            (r"^run_logged\(\) \{\n.*?^\}$", "run_logged()"),
            (r"^step\(\) \{\n.*?^\}$", "step()"),
            (r"^step_cause\(\) \{\n.*?^\}$", "step_cause()"),
            (r"^CAUSE_RULES=[^\n]*$", "CAUSE_RULES="),
            (r"^CAUSE_AWK='\n.*?^\}'$", "CAUSE_AWK")):
        m = re.search(rx, text, re.M | re.S)
        if not m:
            raise LookupError("no %s in %s" % (what, MAC))
        out.append(m.group(0))
    m = re.search(r"^exec 8>&1\n: > \"\$LOG\"\nexec > >\(trap '' INT; exec tee -a \"\$LOG\"\) 2>&1$", text, re.M)
    if not m:
        raise LookupError("no fd 8 and tee lines in " + MAC)
    screen = m.group(0)
    m = re.search(r"^# --- summary -+\n.*?^# --- end of summary -+\n", text, re.M | re.S)
    if not m:
        raise LookupError("no summary section in " + MAC)
    summary = m.group(0)
    m = re.search(r"^# --- run -+\n((#[^\n]*|trap [^\n]*)\n)+", text, re.M)
    if not m or "trap 'on_exit $?' EXIT" not in m.group(0):
        raise LookupError("no traps at the start of the run section in " + MAC)
    traps = m.group(0)
    m = re.search(r"^# --- the end -+\n.*\Z", text, re.M | re.S)
    if not m:
        raise LookupError("no end section in " + MAC)
    return screen, "\n\n".join(out) + "\n", summary, traps, m.group(0)


STEPS_SH = r'''
ok_fn() { echo "fine"; }
bad_fn() { echo "error: the check failed (stand-in)"; return 1; }
slow_fn() { echo "slow step started"; : > "$WORK/slow-started"; sleep 30; echo "slow step ended"; }
'''

BODIES = {
    "pass": 'step "Check the tools" ok_fn\nstep "Build" ok_fn\nstep "Tests (ctest)" ok_fn check\n',
    "fail": 'step "Check the tools" ok_fn\nstep "Build" ok_fn\nstep "Format test (~100 clips)" bad_fn check\n',
    "slow-first": 'step "Check the tools" slow_fn\nstep "Build" ok_fn\n',
    "slow-later": 'step "Check the tools" ok_fn\nstep "Format test (~100 clips)" bad_fn check\n'
                  'step "Build" slow_fn\nstep "After" ok_fn\n',
    "unset": 'step "Check the tools" ok_fn\necho "$NOT_SET_ANYWHERE"\nstep "Build" ok_fn\n',
}


def system_path(work, clip):
    """The system's own tools for the harness's PATH. A Mac has its pbcopy
    and pbpaste there too, so with clip none they are links to all the others:
    else the run found this Mac's own, and wrote over its clipboard."""
    if clip != "none" or not any(os.path.exists("/usr/bin/" + t) for t in ("pbcopy", "pbpaste")):
        return "/usr/bin:/bin"
    tools = os.path.join(work, "system-tools")
    os.makedirs(tools)
    for folder in ("/usr/bin", "/bin"):
        for name in os.listdir(folder):
            link = os.path.join(tools, name)
            if name not in ("pbcopy", "pbpaste") and not os.path.lexists(link):
                os.symlink(os.path.join(folder, name), link)
    return tools


def mac_run(tmp, parts, body, clip="good", signal_to=None, compat=None):
    """Runs the harness; clip: good, none, hang or other. signal_to: None,
    'group-int' (Ctrl+C) or 'group-term' (a stop of the whole run, as a
    program that started it in the background stops it), sent to the
    process group once the slow step has started. (SIGTERM to the script
    alone waits for the step's running command to end: bash runs a trap
    only between commands.)"""
    screen, lib, summary, traps, end = parts
    work = tempfile.mkdtemp(prefix="mac-", dir=tmp)
    dirs = {k: os.path.join(work, k) for k in ("bin", "home", "state", "dist", "src")}
    for d in dirs.values():
        os.makedirs(d)
    write_tool(dirs["bin"], "sw_vers", "echo 15.5\n")
    write_tool(dirs["bin"], "sysctl", '[[ $2 == machdep.cpu.brand_string ]] && echo "Apple M2"; exit 0\n')
    write_tool(dirs["bin"], "uname", '[[ $1 == -m ]] && echo arm64 || echo Darwin\n')
    write_tool(dirs["bin"], "git", 'case "$*" in *rev-parse*) echo main ;; *log*) echo "abc1234 A commit" ;; esac\n')
    clip_file = os.path.join(work, "clipboard")
    if clip in ("good", "other", "hang"):
        copy = {"good": 'cat > "$WORK/clipboard"; echo "$LANG" > "$WORK/clip-lang"\n',
                "other": 'cat > "$WORK/clipboard"\n',
                "hang": ': > "$WORK/slow-started"; sleep 60\n'}[clip]
        write_tool(dirs["bin"], "pbcopy", copy)
        paste = 'echo "something else"\n' if clip == "other" else 'cat "$WORK/clipboard" 2>/dev/null\n'
        write_tool(dirs["bin"], "pbpaste", paste)
    with open(os.path.join(dirs["src"], "CMakeLists.txt"), "w") as f:
        f.write("project(VideoPlayer\n    VERSION 4.5.6\n    LANGUAGES CXX)\n")
    head = "\n".join([
        "set -uo pipefail",
        "ROOT=%s" % sh_quote(REPO),
        "SRC=%s" % sh_quote(dirs["src"]),
        "BRANCH=''",
        "WORK=%s" % sh_quote(work),
        "STATE=%s" % sh_quote(dirs["state"]),
        "DIST=%s" % sh_quote(dirs["dist"]),
        "STAGE=%s" % sh_quote(os.path.join(work, "stage")),
        "LOG=\"$DIST/local-build-log.txt\"",
        "C_CYAN='' C_GREEN='' C_RED='' C_YELLOW='' C_OFF=''",
    ]) + "\n" + screen + "\n"
    script = os.path.join(work, "harness.sh")
    with open(script, "w") as f:
        f.write(head + lib + STEPS_SH + summary + traps + body + end)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VP_", "BASH_COMPAT"))}
    # Only the stand-ins and the system's own tools: no pbcopy of this machine's.
    env.update(PATH=dirs["bin"] + os.pathsep + system_path(work, clip), HOME=work + "/", LC_ALL="C", WORK=work)
    if compat:
        env["BASH_COMPAT"] = compat
    t0 = time.time()
    p = subprocess.Popen([BASH, script], cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         start_new_session=True)
    if signal_to:
        marker = os.path.join(work, "slow-started")
        while not os.path.exists(marker) and time.time() - t0 < 20:
            time.sleep(0.05)
        time.sleep(0.3)
        os.killpg(p.pid, signal.SIGINT if signal_to == "group-int" else signal.SIGTERM)
    try:
        out, _ = p.communicate(timeout=60)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        out, _ = p.communicate()
    took = time.time() - t0
    out = out.decode("utf-8", "replace")
    sp = os.path.join(dirs["dist"], "local-build-summary.txt")
    text = read(sp) if os.path.exists(sp) else ""
    log = read(os.path.join(dirs["dist"], "local-build-log.txt")) if os.path.exists(
        os.path.join(dirs["dist"], "local-build-log.txt")) else ""
    clipped = read_bytes(clip_file) if os.path.exists(clip_file) else None
    detail = "exit %s after %.1f s\n--- summary\n%s--- output\n%s" % (p.returncode, took, text, out[-2500:])
    return dict(rc=p.returncode, took=took, out=out, text=text, log=log, clip=clipped,
                summary_bytes=read_bytes(sp) if os.path.exists(sp) else b"", work=work, detail=detail)


def check_mac_common(label, r, verdict_start):
    text = r["text"]
    lines = text.splitlines()
    expect("%s: the summary file is saved beside the log, first line %r" % (label, verdict_start),
           bool(lines) and lines[0].startswith(verdict_start), r["detail"])
    for want in ("macOS: 15.5 (arm64), Apple M2", "Code: main, abc1234 A commit", "Version: 4.5.6"):
        expect("%s: the summary says %s" % (label, want), want in lines, r["detail"])
    expect("%s: the summary has the date, the total time and, last, the log's path, the home folder as ~" % label,
           any(x.startswith("Date: ") for x in lines) and any(x.startswith("Total time: ") for x in lines)
           and bool(lines) and lines[-1] == "Full log: ~/dist/local-build-log.txt",
           r["detail"])
    expect("%s: the screen names the file" % label,
           "Summary to paste: " + os.path.join(r["work"], "dist", "local-build-summary.txt") in r["out"], r["detail"])


def check_copied(label, r):
    expect("%s: the clipboard holds the summary file's text, byte for byte" % label,
           r["clip"] is not None and r["clip"] == r["summary_bytes"] and r["clip"], r["detail"])
    lang = os.path.join(r["work"], "clip-lang")
    expect("%s: pbcopy is told the text is UTF-8" % label,
           os.path.exists(lang) and read(lang).strip() == "en_US.UTF-8", r["detail"])
    expect("%s: the screen says the summary is on the clipboard" % label,
           "The summary is on the clipboard: paste it" in r["out"], r["detail"])


def test_mac(tmp, parts, compat=None):
    tag = "Mac" + (", bash 3.2" if compat else "")
    r = mac_run(tmp, parts, BODIES["pass"], compat=compat)
    check_mac_common(tag + ", a run that passes", r, "Video Player local build: PASS")
    check_copied(tag + ", a run that passes", r)
    expect(tag + ", a run that passes: exit code 0, each step PASS, and the screen shows the summary",
           r["rc"] == 0 and len(re.findall(r"^\S.*  PASS \(\d+ s\)$", r["text"], re.M)) == 3
           and "=== Summary" in r["out"], r["detail"])
    expect(tag + ", a run that passes: the log has the summary too",
           "=== Summary" in r["log"] and "The summary is on the clipboard" in r["log"], r["log"][-1500:])

    r = mac_run(tmp, parts, BODIES["fail"], compat=compat)
    check_mac_common(tag + ", a failed check", r, "Video Player local build: FAIL")
    check_copied(tag + ", a failed check", r)
    expect(tag + ", a failed check: exit code 1, its why: line under its FAIL line",
           r["rc"] == 1 and re.search(r"^Format test \(~100 clips\)\s+FAIL\n    why: ", r["text"], re.M) is not None,
           r["detail"])

    for clip, why in (("none", "no pbcopy or pbpaste here"),
                      ("other", "the clipboard didn't hold the summary when read back"),
                      ("hang", "pbcopy failed or didn't answer")):
        r = mac_run(tmp, parts, BODIES["pass"], clip=clip, compat=compat)
        lab = "%s, clipboard %s" % (tag, clip)
        check_mac_common(lab, r, "Video Player local build: PASS")
        expect("%s: the screen says it couldn't copy, and why, and the run still passes (exit 0)" % lab,
               r["rc"] == 0 and ("The summary could not be put on the clipboard (%s): copy it from the file above."
                                 % why) in r["out"], r["detail"])
        if clip == "hang":
            expect("%s: given up after about 5 s" % lab, r["took"] < 15, r["detail"])

    for body, sig, how, rc, before in (
            ("slow-first", "group-int", "interrupted (Ctrl+C)", 130, []),
            ("slow-later", "group-int", "interrupted (Ctrl+C)", 130, ["Check the tools", "Format test (~100 clips)"]),
            ("slow-later", "group-term", "stopped by the program that started it (TERM)", 143,
             ["Check the tools", "Format test (~100 clips)"])):
        r = mac_run(tmp, parts, BODIES[body], signal_to=sig, compat=compat)
        lab = "%s, %s in %s step" % (tag, "Ctrl+C" if sig == "group-int" else "SIGTERM",
                                     "the first" if body == "slow-first" else "a later")
        stopped = {"slow-first": "Check the tools", "slow-later": "Build"}[body]
        check_mac_common(lab, r, "Video Player local build: FAIL (the run stopped before its end: %s)" % how)
        check_copied(lab, r)
        steps = re.findall(r"^(\S.*?)\s{2,}(PASS|FAIL|STOPPED)", r["text"], re.M)
        expect("%s: the steps before it, then the step it stopped in as STOPPED, and no later step" % lab,
               [s for s, _ in steps] == before + [stopped] and steps[-1][1] == "STOPPED"
               and re.search(r"^%s\s+STOPPED after \d+ s: the steps after it did not run$" % re.escape(stopped),
                             r["text"], re.M) is not None
               and "After" not in [s for s, _ in steps], r["detail"])
        expect("%s: exit code %d, at once" % (lab, rc), r["rc"] == rc and r["took"] < 20, r["detail"])
        expect("%s: the screen the script started with shows the summary and the clipboard line" % lab,
               "STOPPED after" in r["out"] and "The summary is on the clipboard" in r["out"]
               and r["out"].count("=== Summary") == 1, r["detail"])
        expect("%s: the log has it too, once" % lab,
               r["log"].count("=== Summary") == 1 and "STOPPED: " + how in r["log"]
               and "The summary is on the clipboard" in r["log"], r["log"][-2000:])
        expect("%s: the slow step never went on" % lab, "slow step ended" not in r["out"], r["detail"])

    r = mac_run(tmp, parts, BODIES["slow-later"], clip="hang", signal_to="group-int", compat=compat)
    lab = tag + ", Ctrl+C in a step, and a pbcopy that never answers"
    check_mac_common(lab, r, "Video Player local build: FAIL (the run stopped before its end: interrupted (Ctrl+C))")
    expect("%s: given up after about 5 s (its TERM ignored there: KILL), exit 130, the screen says why" % lab,
           r["rc"] == 130 and r["took"] < 20
           and "The summary could not be put on the clipboard (pbcopy failed or didn't answer)" in r["out"],
           r["detail"])

    r = mac_run(tmp, parts, BODIES["pass"], clip="hang", signal_to="group-int", compat=compat)
    lab = tag + ", Ctrl+C while the summary of a finished run is copied"
    check_mac_common(lab, r, "Video Player local build: PASS")
    expect("%s: the summary goes on to its end (screen, copy line), exit 0" % lab,
           r["rc"] == 0 and r["took"] < 20 and "=== Summary" in r["out"]
           and "The summary could not be put on the clipboard (pbcopy failed or didn't answer)" in r["out"],
           r["detail"])

    r = mac_run(tmp, parts, BODIES["unset"], compat=compat)
    lab = tag + ", an error in the script"
    check_mac_common(lab, r, "Video Player local build: FAIL (the run stopped before its end: "
                             "this script stopped on an error (exit code ")
    check_copied(lab, r)
    expect("%s: the step before it is kept, no later step, exit code not 0, one summary" % lab,
           r["rc"] not in (0, None) and re.search(r"^Check the tools\s+PASS", r["text"], re.M) is not None
           and not re.search(r"^Build\s", r["text"], re.M) and r["out"].count("=== Summary") == 1, r["detail"])


# --- 2. the PC script --------------------------------------------------------------

PWSH_PARSE = r"""
param([string]$Path)
$tokens = $null; $errors = $null
[void][System.Management.Automation.Language.Parser]::ParseFile($Path, [ref]$tokens, [ref]$errors)
foreach ($e in $errors) { Write-Output ("line {0}: {1}" -f $e.Extent.StartLineNumber, $e.Message) }
"""

# Stand-ins: functions win over cmdlets of the same name.
PWSH_HEAD = r"""
$ErrorActionPreference = 'Stop'
function Set-Clipboard {
    [CmdletBinding()]
    param([Parameter(ValueFromPipeline = $true)][string]$Value)
    if ($env:FAKE_SET_CLIPBOARD -eq 'fail') { throw 'Requested Clipboard operation did not succeed.' }
    [IO.File]::WriteAllText($env:FAKE_CLIPBOARD, $Value, (New-Object Text.UTF8Encoding $false))
}
function Get-Clipboard {
    [CmdletBinding()]
    param([switch]$Raw)
    if (-not (Test-Path -LiteralPath $env:FAKE_CLIPBOARD)) { return $null }
    $b = [IO.File]::ReadAllBytes($env:FAKE_CLIPBOARD)
    if ($b.Length -ge 2 -and $b[0] -eq 0xFF -and $b[1] -eq 0xFE) {
        return [Text.Encoding]::Unicode.GetString($b, 2, $b.Length - 2)
    }
    return [Text.Encoding]::UTF8.GetString($b)
}
function Banner($text) { Write-Host ''; Write-Host "=== $text" }
$Results = [ordered]@{}
$Causes = @{}
$Notes = @{}
$Failed = $false
$Branch = ''
$Src = $env:FAKE_SRC
$Dist = $env:FAKE_DIST
$LogFile = Join-Path $Dist 'local-build-log.txt'
$StartedAll = (Get-Date).AddMinutes(-3)
$script:Setup = $null
$script:Awake = $false
$script:RunStopped = ''
$script:CurrentStep = ''
$script:StepStart = $null
"""

PWSH_CASES = {
    "pass": r"""
$Results['Check the tools'] = 'PASS (1 s)'
$Results['Build'] = 'PASS (60 s)'
""",
    "stopped": r"""
$Results['Check the tools'] = 'PASS (1 s)'
$Results['Format test (~100 clips)'] = 'FAIL'
$Causes['Format test (~100 clips)'] = @('the clip caf' + [char]0xE9 + ' ' + [char]0x2603 + ' failed')
$Failed = $true
$script:RunStopped = 'interrupted (Ctrl+C)'
$script:CurrentStep = 'Build'
$script:StepStart = (Get-Date).AddSeconds(-42)
""",
}


def pc_parts(text):
    m = re.search(r"^function Format-CauseLine\(.*?^\}$", text, re.M | re.S)
    if not m:
        raise LookupError("no Format-CauseLine in " + PC)
    fmt = m.group(0)
    m = re.search(r"^\} finally \{\n(# --- summary -+\n.*)\n\}\n?\Z", text, re.M | re.S)
    if not m:
        raise LookupError("no summary section as the finally block at the end of " + PC)
    return fmt, m.group(1)


def pc_run(tmp, pwsh, fmt, summ, case, set_clip="ok", clip_exe=True):
    work = tempfile.mkdtemp(prefix="pc-", dir=tmp)
    dirs = {k: os.path.join(work, k) for k in ("bin", "dist", "src")}
    for d in dirs.values():
        os.makedirs(d)
    with open(os.path.join(dirs["src"], "CMakeLists.txt"), "w") as f:
        f.write("project(VideoPlayer\n    VERSION 4.5.6\n    LANGUAGES CXX)\n")
    clip_file = os.path.join(work, "clipboard")
    if clip_exe:
        # clip.exe is started by cmd.exe, as clip.exe < "<file>": the stand-in
        # cmd.exe copies that file's bytes, as clip.exe takes them.
        write_tool(dirs["bin"], "clip.exe", 'exit 3\n')
        write_tool(dirs["bin"], "cmd.exe", 's="$*"; [[ $s == *clip.exe* ]] || exit 9; f="${s##*< }"; f="${f//\\\"/}"\n'
                   'cat "$f" > "$FAKE_CLIPBOARD"\n')
    script = os.path.join(work, "harness.ps1")
    with open(script, "w", encoding="utf-8") as f:
        f.write(PWSH_HEAD + fmt + "\n" + PWSH_CASES[case] + summ + "\n")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VP_", "FAKE_"))}
    env.update(PATH=dirs["bin"] + os.pathsep + env.get("PATH", "/usr/bin:/bin"), FAKE_CLIPBOARD=clip_file,
               FAKE_SRC=dirs["src"], FAKE_DIST=dirs["dist"], FAKE_SET_CLIPBOARD=set_clip)
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", script], cwd=work, env=env,
                       capture_output=True, timeout=120)
    out = (r.stdout + r.stderr).decode("utf-8", "replace")
    sp = os.path.join(dirs["dist"], "local-build-summary.txt")
    raw = read_bytes(sp) if os.path.exists(sp) else b""
    text = raw.decode("utf-8-sig", "replace")
    clip = read_bytes(clip_file) if os.path.exists(clip_file) else None
    detail = "exit %d\n--- summary\n%s--- output\n%s" % (r.returncode, text, out[-2500:])
    return dict(rc=r.returncode, out=out, text=text, clip=clip, detail=detail, dist=dirs["dist"])


def clip_text(b):
    if b is None:
        return None
    if b[:2] == b"\xff\xfe":
        return b[2:].decode("utf-16-le")
    return b.decode("utf-8-sig")


def test_pc(tmp):
    text = read(PC)
    try:
        read_bytes(PC).decode("ascii")
        ascii_ok = True
    except UnicodeDecodeError:
        ascii_ok = False
    expect("PC: build-windows.ps1 stays plain ASCII", ascii_ok)
    i_try = text.find("\ntry {\n\n# --- 0. the code")
    i_end = text.find("\n$script:RunStopped = ''\n} catch {\n")
    i_fin = text.find("\n} finally {\n# --- summary")
    expect("PC: the steps run in one try block, from the code's step to the summary, which is its finally block",
           0 < i_try < i_end < i_fin and text.rstrip().endswith("if ($Failed) { exit 1 } else { exit 0 }\n}"),
           "try %d, end %d, finally %d" % (i_try, i_end, i_fin))
    expect("PC: until the steps have run, the run counts as stopped (Ctrl+C); an error no step caught says so",
           "$script:RunStopped = 'interrupted (Ctrl+C)'" in text[:i_try]
           and '$script:RunStopped = "this script stopped on an error: ' in text[i_end:i_fin], "")
    m = re.search(r"^function Step\(.*?^\}$", text, re.M | re.S)
    step = m.group(0) if m else ""
    expect("PC: Step notes the step it runs, and clears it only after the step's own try block",
           "$script:CurrentStep = $name" in step and step.rstrip().endswith("$script:CurrentStep = ''\n}"), step)

    pwsh = shutil.which("pwsh")
    if not pwsh:
        if os.environ.get("CI") == "true":
            expect("PC: PowerShell 7 (pwsh) is there, to run the PC script's summary", False,
                   "none on this CI machine")
        else:
            print("note: no PowerShell 7 here: the PC script was not parsed, and its summary not run "
                  "(GitHub's Linux machines have it)")
        return
    runner = os.path.join(tmp, "parse.ps1")
    with open(runner, "w", encoding="utf-8") as f:
        f.write(PWSH_PARSE)
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", runner, "-Path", PC],
                       capture_output=True, text=True, timeout=120)
    expect("PC: PowerShell parses build-windows.ps1 with no error", r.returncode == 0 and not r.stdout.strip(),
           (r.stdout + r.stderr).strip()[-600:])
    try:
        fmt, summ = pc_parts(text)
    except LookupError as e:
        expect("PC: the script's summary section is there", False, str(e))
        return

    r = pc_run(tmp, pwsh, fmt, summ, "pass")
    lines = r["text"].splitlines()
    expect("PC, a run that passes: the file says PASS, with the version, the steps and the log's path; exit 0",
           r["rc"] == 0 and lines[:1] == ["Video Player local build: PASS"] and "Version: 4.5.6" in lines
           and any(x.startswith("Code: ") for x in lines) and any(x.startswith("Windows: ") for x in lines)
           and re.search(r"^Build\s+PASS \(60 s\)$", r["text"], re.M) is not None
           and lines[-1].startswith("Full log: ") and lines[-1].endswith("local-build-log.txt"), r["detail"])
    expect("PC, a run that passes: Set-Clipboard got the summary, and the screen says it is on the clipboard",
           clip_text(r["clip"]) == r["text"] and "The summary is on the clipboard: paste it" in r["out"], r["detail"])

    r = pc_run(tmp, pwsh, fmt, summ, "stopped")
    lines = r["text"].splitlines()
    expect("PC, a run stopped in a step: FAIL with how it stopped, the steps before it, the step as STOPPED, exit 1",
           r["rc"] == 1
           and lines[:1] == ["Video Player local build: FAIL (the run stopped before its end: interrupted (Ctrl+C))"]
           and re.findall(r"^(\S.*?)\s{2,}(PASS|FAIL|STOPPED)", r["text"], re.M)
           == [("Check the tools", "PASS"), ("Format test (~100 clips)", "FAIL"), ("Build", "STOPPED")]
           and re.search(r"^Build\s+STOPPED after 4[0-9] s: the steps after it did not run$", r["text"], re.M)
           is not None, r["detail"])
    expect("PC, a run stopped in a step: on the clipboard, and on the screen",
           clip_text(r["clip"]) == r["text"] and "STOPPED after" in r["out"]
           and "The summary is on the clipboard" in r["out"], r["detail"])

    r = pc_run(tmp, pwsh, fmt, summ, "stopped", set_clip="fail")
    expect("PC, Set-Clipboard failing: clip.exe gets the text as UTF-16 with its byte-order mark, letters whole, "
           "and the file it read is gone",
           not os.path.exists(os.path.join(r["dist"], "local-build-summary-utf16.txt")) and r["clip"] is not None and r["clip"][:2] == b"\xff\xfe" and clip_text(r["clip"]) == r["text"]
           and "café ☃" in clip_text(r["clip"]) and "The summary is on the clipboard" in r["out"],
           r["detail"])

    r = pc_run(tmp, pwsh, fmt, summ, "pass", set_clip="fail", clip_exe=False)
    expect("PC, no clipboard at all: the file is saved, the screen says why, and the run still passes (exit 0)",
           r["rc"] == 0 and r["text"].startswith("Video Player local build: PASS")
           and re.search(r"The summary could not be put on the clipboard \(Set-Clipboard: Requested Clipboard "
                         r"operation did not succeed\.; clip\.exe: [^)]*\): copy it from the file above\.",
                         r["out"]) is not None, r["detail"])


def main():
    tmp = tempfile.mkdtemp(prefix="summary-copy-")
    try:
        try:
            parts = mac_parts()
        except LookupError as e:
            expect("Mac: the script's pieces are there", False, str(e))
            parts = None
        if parts:
            test_mac(tmp, parts)
            test_mac(tmp, parts, compat="3.2")
        test_pc(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
