#!/usr/bin/env python3
"""The PC's and the Mac's build ctest step: known failures don't count, others do (run by ctest).

scripts/local/build-windows.ps1 makes the installer only after its ctest step
passes. tests/known-failures-windows.txt lists the test functions that fail on
the owner's PC with plain main too; scripts/local/test.ps1 doesn't count them,
and the build script must not either, or the PC run stops before the
installer every time (the owner's PC, 19 December 2026). When ctest fails,
the script asks scripts/local/known-failures.py, and passes the step only if
every failure is on that list. scripts/local/build-macos.sh does the same
with tests/known-failures-macos.txt (its ctest step is a check: a failure
there fails the run's verdict, not the disk image). This test:

1. runs known-failures.py on ctest's own LastTest.log and printed output, from
   a real ctest run (the ctest that runs this test, on stand-in tests that
   print QtTest's lines) and as Windows PowerShell 5.1 saves it (a byte-order
   mark, Windows' line ends): only known failures (exit 0, a "known:" line
   each), a known and a new one, a function of another program with a known
   function's name, a timeout, a test that ended before QtTest's "Totals:",
   a failed test with no FAIL! line (a Python test), XPASS, a tst_player
   share's name, no failed test listed (exit 2);
2. where PowerShell 7 (pwsh) is here, as on GitHub's Linux machines, runs the
   script's own Step, Native and Test-OnlyKnownFailures and its ctest step
   with a stand-in ctest: known failures only pass the step and are named as
   notes; a new failure, ctest missing, or no Python fail it; ctest runs
   with QT_FORCE_STDERR_LOGGING=1, and the step leaves that variable as it
   found it (QtTest writes nothing with no console, so on the PC's 0.5.0
   check, run from a shell with none, the log had no test's lines and every
   failed program was called new; the window-size step's ctest run sets it
   too, read from the script). Without pwsh those runs are named as not run
   (on CI, where pwsh is expected, a failure). Not on Windows (the
   stand-ins start by their #! line);
3. runs the Mac script's own run_tests, only_known_failures, step machinery
   and ctest step (with its notes) under bash, and again as bash 3.2 (the
   Mac's /bin/bash), with a stand-in ctest that leaves a real run's logs:
   known failures only pass the step and are named as notes; a new failure,
   a timeout, a crash, a missing list, no Python, or ctest missing fail it;
   a run where every test passed has no note, even with an earlier run's
   known-failure lines left in place. Not on Windows.

Usage: known_failures_test.py [<cmake> <ctest> [<generator> [<make program>]]]
       (exit 0 when every case holds). ctest passes the project's own: the
       stand-ins' project is then made with the generator the project was
       built with, so it needs no build tool that the build didn't (in
       scripts/local/linux.sh's container there is Ninja but no make). With
       none given: cmake and ctest from the PATH, and CMake's own generator.
"""

import fnmatch
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
TOOL = os.path.join(REPO, "scripts", "local", "known-failures.py")
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
MAC = os.path.join(REPO, "scripts", "local", "build-macos.sh")
BASH = shutil.which("bash")
FAILURES = []

KNOWN = """# A comment line
tst_seek clickSeeksOnce
tst_player seekAsAFileOpensLandsThere
# Comes and goes.
tst_hdr_colour naturalColour
"""


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    ")[-4000:])


def write(path, text, bom=False, crlf=False):
    if crlf:
        text = text.replace("\n", "\r\n")
    with open(path, "wb") as f:
        f.write((b"\xef\xbb\xbf" if bom else b"") + text.encode("utf-8"))


def qt_lines(program, passed, failed, xpass=(), totals=True):
    lines = ["********* Start testing of %s *********" % program]
    lines += ["PASS   : %s::%s()" % (program, f) for f in passed]
    for f in failed:
        lines += ["FAIL!  : %s::%s(a row) Compared values are not the same" % (program, f),
                  "   Loc: [%s.cpp(12)]" % program]
    lines += ["XPASS  : %s::%s() passed" % (program, f) for f in xpass]
    if totals:
        lines.append("Totals: %d passed, %d failed, 0 skipped" % (len(passed), len(failed) + len(xpass)))
    return lines


# Each case: the stand-in tests (name, lines it prints, exit code, seconds
# it sleeps, its ctest TIMEOUT), the exit code and the lines wanted.
CASES = [
    ("only known failures",
     [("tst_seek", qt_lines("tst_seek", ["a"], ["clickSeeksOnce"]), 1, 0, 0),
      ("tst_hdr_colour", qt_lines("tst_hdr_colour", [], ["naturalColour"]), 1, 0, 0),
      ("tst_ok", qt_lines("tst_ok", ["a"], []), 0, 0, 0)],
     0, ["known: tst_seek clickSeeksOnce", "known: tst_hdr_colour naturalColour"]),
    ("a known and a new failure",
     [("tst_seek", qt_lines("tst_seek", [], ["clickSeeksOnce", "dragLands"]), 1, 0, 0)],
     1, ["known: tst_seek clickSeeksOnce", "new: tst_seek dragLands"]),
    ("a known function's name in another program",
     [("tst_window", qt_lines("tst_window", [], ["clickSeeksOnce"]), 1, 0, 0)],
     1, ["new: tst_window clickSeeksOnce"]),
    ("a timeout, though its output names only a known failure",
     [("tst_seek", qt_lines("tst_seek", [], ["clickSeeksOnce"], totals=False), 0, 5, 1)],
     1, ["new: tst_seek (Timeout)"]),
    ("a test that ended before QtTest's totals",
     [("tst_player", qt_lines("tst_player", [], ["seekAsAFileOpensLandsThere"], totals=False), 3, 0, 0)],
     1, ["new: tst_player (ended early)"]),
    ("a failed test with no FAIL! line (a Python test)",
     [("soak_growth_verdict", ["FAIL: test_wine_paths (__main__.T)", "FAILED (failures=1)"], 1, 0, 0)],
     1, ["new: soak_growth_verdict (ended early)"]),
    ("XPASS counts as a failure",
     [("tst_seek", qt_lines("tst_seek", [], [], xpass=["clickSeeksOnce", "other"]), 1, 0, 0)],
     1, ["known: tst_seek clickSeeksOnce", "new: tst_seek other"]),
    ("a tst_player share is the program tst_player",
     [("tst_player_3of10", qt_lines("tst_player", [], ["seekAsAFileOpensLandsThere"]), 1, 0, 0)],
     0, ["known: tst_player seekAsAFileOpensLandsThere"]),
    ("a crash ctest names by its signal, listed before a known failure",
     [("tst_seek", qt_lines("tst_seek", [], ["clickSeeksOnce"]), "signal", 0, 0),
      ("tst_hdr_colour", qt_lines("tst_hdr_colour", [], ["naturalColour"]), 1, 0, 0)],
     1, ["new: tst_seek (*)", "known: tst_hdr_colour naturalColour"]),
    ("a FAIL! line of a class in a namespace",
     [("tst_seek", [l.replace("tst_seek::", "vp::Seek::") for l in qt_lines("tst_seek", [], ["clickSeeksOnce"])],
       1, 0, 0)],
     0, ["known: tst_seek clickSeeksOnce"]),
    ("a FAIL! line whose function can't be read, beside a known one",
     [("tst_seek", qt_lines("tst_seek", [], ["clickSeeksOnce"]) + ["FAIL!  : Received a fatal error."], 1, 0, 0)],
     1, ["new: tst_seek (a failure whose function can't be read)", "known: tst_seek clickSeeksOnce"]),
    ("no failed test",
     [("tst_ok", qt_lines("tst_ok", ["a"], []), 0, 0, 0)],
     2, []),
]


def ctest_run(tmp, name, tests):
    """A real ctest run of the stand-in tests: (LastTest.log, ctest's output)."""
    src = os.path.join(tmp, "src-" + re.sub(r"\W+", "-", name))
    build = src + "-build"
    os.makedirs(src)
    py = sys.executable.replace("\\", "/")
    lines = ["cmake_minimum_required(VERSION 3.16)", "project(t NONE)", "enable_testing()"]
    for test, out, code, sleep, timeout in tests:
        script = os.path.join(src, test + ".py")
        end = "os.kill(os.getpid(), signal.SIGUSR1)" if code == "signal" else "sys.exit(%d)" % code
        with open(script, "w", encoding="utf-8") as f:
            f.write("import os, signal, sys, time\nfor l in %r:\n    print(l)\nsys.stdout.flush()\ntime.sleep(%d)\n%s\n"
                    % (out, sleep, end))
        lines.append('add_test(NAME %s COMMAND "%s" -I "%s")' % (test, py, script.replace("\\", "/")))
        if timeout:
            lines.append("set_tests_properties(%s PROPERTIES TIMEOUT %d)" % (test, timeout))
    with open(os.path.join(src, "CMakeLists.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    gen = (["-G", GENERATOR] if GENERATOR else []) + (["-DCMAKE_MAKE_PROGRAM=" + MAKE] if MAKE else [])
    r = subprocess.run([CMAKE, "-S", src, "-B", build] + gen, capture_output=True, timeout=120)
    if r.returncode != 0:
        raise RuntimeError("the stand-ins' project didn't configure (%s):\n%s"
                           % (" ".join([CMAKE] + gen), (r.stdout + r.stderr).decode("utf-8", "replace")[-3000:]))
    r = subprocess.run([CTEST, "--test-dir", build, "--output-on-failure"], capture_output=True, timeout=120)
    return os.path.join(build, "Testing", "Temporary", "LastTest.log"), r.stdout.decode("utf-8", "replace")


RUNS = {}


def case_run(tmp, name):
    """ctest_run of the case of that name in CASES, made once and shared:
    each run reads its logs and leaves them as they are."""
    if name not in RUNS:
        RUNS[name] = ctest_run(tmp, name, next(tests for n, tests, _c, _w in CASES if n == name))
    return RUNS[name]


def matches(lines, want):
    """The lines wanted; a wanted line may end in "(*)": any reason (how
    ctest names a signal differs between its versions)."""
    return len(lines) == len(want) and all(
        fnmatch.fnmatchcase(l, w) if w.endswith("(*)") else l == w for l, w in zip(lines, want))


def run_tool(*args):
    r = subprocess.run([sys.executable, "-I", TOOL] + list(args), capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout.splitlines(), r.stderr


def test_tool(tmp):
    known = os.path.join(tmp, "known.txt")
    write(known, KNOWN)
    for name, tests, code, want in CASES:
        if os.name == "nt" and any(t[2] == "signal" for t in tests):
            continue   # no SIGUSR1 on Windows
        log, printed = case_run(tmp, name)
        out = os.path.join(tmp, "ctest-output.txt")
        write(out, printed)
        rc, lines, err = run_tool(known, log, out)
        expect("tool, %s: exit %d, %s" % (name, code, lines),
               rc == code and matches(lines, want), "exit %d, lines %r, stderr %s\n%s" % (rc, lines, err, printed[-800:]))
        # As Windows PowerShell 5.1 saves the output (and Windows' line ends).
        with open(log, "rb") as f:
            raw = f.read().decode("utf-8")
        log2 = log + ".crlf"
        write(log2, raw, crlf=True)
        write(out, printed, bom=True, crlf=True)
        known2 = known + ".crlf"
        write(known2, KNOWN, bom=True, crlf=True)
        rc2, lines2, _ = run_tool("--out", os.path.join(tmp, "o.txt"), known2, log2, out)
        with open(os.path.join(tmp, "o.txt"), encoding="utf-8") as f:
            written = f.read().splitlines()
        expect("tool, %s: the same with a byte-order mark and Windows' line ends, through --out" % name,
               rc2 == code and matches(written, want) and lines2 == [], "exit %d, %r" % (rc2, written))
    # A row that can't be read (here with a terminal's colour codes after it)
    # leaves the list short of ctest's own count: that counts, whatever the
    # rows read say. And a Windows crash's reason ("Exit code 0x...") is read.
    log, printed = case_run(tmp, CASES[0][0])
    out = os.path.join(tmp, "ctest-output.txt")
    rows = printed.replace("\t  2 - tst_hdr_colour (Failed)", "\t  2 - tst_hdr_colour (Failed)\x1b[0m")
    write(out, rows)
    rc, lines, _ = run_tool(known, log, out)
    expect("tool: a failed row that can't be read: the count differs, so a new failure (exit 1)",
           rc == 1 and lines[-1] == "new: 2 failed test(s) by ctest's count, 1 listed", "exit %d, %r\n%s" % (rc, lines, rows[-400:]))
    rows = printed.replace("\t  1 - tst_seek (Failed)", "\t  1 - tst_seek (Exit code 0xc0000409)")
    write(out, rows)
    rc, lines, _ = run_tool(known, log, out)
    expect("tool: a Windows crash's row (Exit code 0xc0000409) is read, and is new",
           rc == 1 and lines == ["new: tst_seek (Exit code 0xc0000409)", "known: tst_hdr_colour naturalColour"],
           "exit %d, %r" % (rc, lines))
    rc, lines, _ = run_tool(known, os.path.join(tmp, "none.log"), os.path.join(tmp, "none.txt"))
    expect("tool: missing files: exit 2, no line", rc == 2 and lines == [], "exit %d, %r" % (rc, lines))


PWSH_PARSE = r"""
param([string]$Path)
$tokens = $null; $errors = $null
[void][System.Management.Automation.Language.Parser]::ParseFile($Path, [ref]$tokens, [ref]$errors)
foreach ($e in $errors) { Write-Output ("line {0}: {1}" -f $e.Extent.StartLineNumber, $e.Message) }
"""

PWSH_HEAD = r"""
$ErrorActionPreference = 'Stop'
$Results = @{}; $Causes = @{}; $Notes = @{}
$script:Blocked = $false; $script:Failed = $false
$Build = $env:FAKE_BUILD; $Src = $env:FAKE_SRC; $Root = $env:FAKE_SRC
$VenvPy = $env:FAKE_PY
function Banner($name) { Write-Host "== $name" }
function Get-StepCause($msg, $lines) { return @($msg) }
function Get-TestNotes([string[]]$Files) { return @('note: stand-in notes') }
"""

PWSH_TAIL = r"""
Write-Output ("RESULT=" + $Results['Tests (ctest)'])
Write-Output ("STDERR_LOGGING_AFTER=" + $(if ($null -eq $env:QT_FORCE_STDERR_LOGGING) { 'unset' } else { $env:QT_FORCE_STDERR_LOGGING }))
Write-Output ("BLOCKED=" + $script:Blocked)
foreach ($n in $Notes['Tests (ctest)']) { Write-Output ("NOTE=" + $n) }
"""


def pc_parts(text):
    parts = []
    m = re.search(r"^\$script:StepHeadMax = .*?^function Add-StepOutput\b.*?^\}$", text, re.M | re.S)
    if not m:
        raise LookupError("no StepHeadMax ... Add-StepOutput in " + PC)
    parts.append(m.group(0))
    for fn in ("Step", "Exec", "Native", "From-Src"):
        m = re.search(r"^function %s\b.*?^\}$" % re.escape(fn), text, re.M | re.S)
        if not m:
            raise LookupError("no function %s in %s" % (fn, PC))
        parts.append(m.group(0))
    m = re.search(r"^\$LastTestLog = .*?^function Get-TestNotes", text, re.M | re.S)
    if not m:
        raise LookupError("no $LastTestLog ... Get-TestNotes in " + PC)
    # $LastTestLog, $CtestOutput and Save-StepOutput, not Get-TestNotes.
    head = m.group(0)[: -len("function Get-TestNotes")]
    head = re.sub(r"^# Get-TestNotes.*\Z", "", head, flags=re.M | re.S)
    parts.append(head)
    m = re.search(r"^# Test-OnlyKnownFailures:.*?^\}\n\n.*?^Step 'Tests \(ctest\)' \{.*?^\}\n.*?^if \(\$Results\['Tests \(ctest\)'\] .*?^\}$",
                  text, re.M | re.S)
    if not m:
        raise LookupError("no Test-OnlyKnownFailures and ctest step in " + PC)
    parts.append(m.group(0))
    return "\n".join(parts)


def write_tool(d, name, body):
    p = os.path.join(d, name)
    with open(p, "w") as f:
        f.write("#!/bin/sh\n" + body)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def pc_run(tmp, pwsh, body, case, ctest=True, python=True):
    work = tempfile.mkdtemp(prefix="pc-", dir=tmp)
    dirs = {k: os.path.join(work, k) for k in ("bin", "build", "src")}
    for d in dirs.values():
        os.makedirs(d)
    os.makedirs(os.path.join(dirs["src"], "tests"))
    os.makedirs(os.path.join(dirs["build"], "Testing", "Temporary"))
    write(os.path.join(dirs["src"], "tests", "known-failures-windows.txt"), KNOWN)
    shutil.copy(TOOL, work)   # beside the harness: $PSScriptRoot
    log, printed = case
    # The stand-in ctest leaves the logs of a real run, prints its output,
    # and fails as ctest does (exit code 8) when a test failed.
    fixture = os.path.join(work, "fixture")
    os.makedirs(fixture)
    shutil.copy(log, os.path.join(fixture, "LastTest.log"))
    write(os.path.join(fixture, "printed.txt"), printed)
    failed = "The following tests FAILED:" in printed
    # It notes the QT_FORCE_STDERR_LOGGING it ran with.
    seen = os.path.join(work, "stderr-logging.txt")
    if ctest:
        write_tool(dirs["bin"], "ctest", 'printf "%%s\\n" "${QT_FORCE_STDERR_LOGGING-unset}" > "%s"\n'
                   'cp "%s" "%s"\ncat "%s"\nexit %d\n'
                   % (seen, os.path.join(fixture, "LastTest.log"),
                      os.path.join(dirs["build"], "Testing", "Temporary", "LastTest.log"),
                      os.path.join(fixture, "printed.txt"), 8 if failed else 0))
    script = os.path.join(work, "harness.ps1")
    with open(script, "w", encoding="utf-8") as f:
        f.write(PWSH_HEAD + body + "\n" + PWSH_TAIL)
    env = {k: v for k, v in os.environ.items() if not k.startswith("FAKE_") and k != "QT_FORCE_STDERR_LOGGING"}
    # Only the stand-ins and the two tools they use: no real ctest.
    for tool in ("cp", "cat"):
        os.symlink(shutil.which(tool), os.path.join(dirs["bin"], tool))
    env.update(PATH=dirs["bin"], FAKE_BUILD=dirs["build"], FAKE_SRC=dirs["src"],
               FAKE_PY=sys.executable if python else os.path.join(work, "no-python"))
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", script], cwd=work, env=env,
                       capture_output=True, timeout=120)
    out = (r.stdout + r.stderr).decode("utf-8", "replace")
    res = re.search(r"^RESULT=(.*)$", out, re.M)
    blocked = re.search(r"^BLOCKED=(.*)$", out, re.M)
    notes = re.findall(r"^NOTE=(.*)$", out, re.M)
    after = re.search(r"^STDERR_LOGGING_AFTER=(.*)$", out, re.M)
    with_logging = None
    if os.path.exists(seen):
        with open(seen) as f:
            with_logging = f.read().strip()
    return dict(result=res.group(1).strip() if res else None, blocked=blocked.group(1).strip() if blocked else None,
                notes=notes, with_logging=with_logging, after=after.group(1).strip() if after else None,
                out=out[-3000:])


def test_pc(tmp):
    with open(PC, encoding="utf-8") as f:
        text = f.read()
    expect("PC: the ctest step asks known-failures.py about the known list, ctest's log and its output",
           "known-failures.py" in text and "tests\\known-failures-windows.txt" in text
           and "$LastTestLog $CtestOutput" in text)
    # The window-size step's own ctest run (not run here): QtTest's lines in
    # its log too, with no console.
    m = re.search(r"^    Step 'Window-size test on the desktop' -Check \{\n(.*?)^    \}$", text, re.M | re.S)
    expect("PC: the window-size step runs ctest with QT_FORCE_STDERR_LOGGING=1 and puts it back after",
           bool(m) and re.search(r"\$env:QT_FORCE_STDERR_LOGGING = '1'\n(.*\n)*.*& ctest ", m.group(1)) is not None
           and re.search(r"finally \{\n(.*\n)*?\s*\$env:QT_FORCE_STDERR_LOGGING = \$stderrLogging\n", m.group(1)) is not None,
           m.group(1)[:1500] if m else "no window-size step")
    if os.name == "nt":
        print("note: on Windows the PC script's ctest step is not run here (the stand-ins start by their #! line)")
        return
    pwsh = shutil.which("pwsh")
    if not pwsh:
        if os.environ.get("CI") == "true":
            expect("PC: PowerShell 7 (pwsh) is there, to run the PC script's ctest step", False, "none on this CI machine")
        else:
            print("note: no PowerShell 7 here: the PC script's ctest step was not run (GitHub's Linux machines have it)")
        return
    runner = os.path.join(tmp, "parse.ps1")
    with open(runner, "w", encoding="utf-8") as f:
        f.write(PWSH_PARSE)
    r = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-File", runner, "-Path", PC],
                       capture_output=True, text=True, timeout=120)
    expect("PC: PowerShell parses build-windows.ps1 with no error", r.returncode == 0 and not r.stdout.strip(),
           (r.stdout + r.stderr).strip()[-600:])
    try:
        body = pc_parts(text)
    except LookupError as e:
        expect("PC: the script's ctest step and its functions are there", False, str(e))
        return
    runs = {name: case_run(tmp, name) for name in ("only known failures", "a known and a new failure", "no failed test")}
    r = pc_run(tmp, pwsh, body, runs["only known failures"])
    expect("PC: ctest runs with QT_FORCE_STDERR_LOGGING=1, and the step leaves it unset after, as it found it",
           r["with_logging"] == "1" and r["after"] == "unset",
           "ctest ran with %r, after the step %r\n%s" % (r["with_logging"], r["after"], r["out"]))
    expect("PC, only known failures: the step passes, and names each as a note",
           (r["result"] or "").startswith("PASS") and r["blocked"] == "False"
           and r["notes"] == ["not tested: tst_window: the whole test (left out on a PC: it needs the keyboard's "
                              "focus; Linux CI runs it)", "note: stand-in notes",
                              "note: tst_seek: clickSeeksOnce failed, a known failure on this PC (not counted)",
                              "note: tst_hdr_colour: naturalColour failed, a known failure on this PC (not counted)"],
           "%r %r %r\n%s" % (r["result"], r["blocked"], r["notes"], r["out"]))
    r = pc_run(tmp, pwsh, body, runs["a known and a new failure"])
    expect("PC, a new failure: the step fails and blocks the rest, no known-failure note",
           r["result"] == "FAIL" and r["blocked"] == "True" and not any("known failure" in n for n in r["notes"]),
           "%r %r %r\n%s" % (r["result"], r["blocked"], r["notes"], r["out"]))
    r = pc_run(tmp, pwsh, body, runs["no failed test"])
    expect("PC, every test passes: the step passes, with no known-failure note",
           (r["result"] or "").startswith("PASS") and not any("known failure" in n for n in r["notes"]),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = pc_run(tmp, pwsh, body, runs["only known failures"], python=False)
    expect("PC, only known failures but no Python to tell: the step fails",
           r["result"] == "FAIL" and r["blocked"] == "True", "%r %r\n%s" % (r["result"], r["blocked"], r["out"]))
    r = pc_run(tmp, pwsh, body, runs["only known failures"], ctest=False)
    expect("PC, ctest missing: the step fails, known list or not",
           r["result"] == "FAIL" and r["blocked"] == "True", "%r %r\n%s" % (r["result"], r["blocked"], r["out"]))


def mac_parts(text):
    """The pieces of build-macos.sh that its ctest step runs, as text to source."""
    out = []
    for rx, what in (
            (r"^STEPS=\(\)$.*?^STARTED_ALL=\$SECONDS$", "STEPS=() block"),
            (r"^record\(\) \{[^\n]*\}$", "record()"),
            (r"^run_logged\(\) \{\n.*?^\}$", "run_logged()"),
            (r"^step\(\) \{\n.*?^\}$", "step()"),
            (r"^test_notes\(\) \{\n.*?^\}$", "test_notes()"),
            (r"^NOTES_AWK='\n.*?^\}'$", "NOTES_AWK"),
            (r"^from_src\(\) \{[^\n]*\}$", "from_src()"),
            (r"^run_tests\(\) \{\n.*?^\}$", "run_tests()"),
            (r"^only_known_failures\(\) \{\n.*?^\}$", "only_known_failures()"),
            (r'^step "Tests \(ctest\)" run_tests check\n.*?^fi$', "the ctest step with its notes")):
        m = re.search(rx, text, re.M | re.S)
        if not m:
            raise LookupError("no %s in %s" % (what, MAC))
        out.append(m.group(0))
    return "\n\n".join(out) + "\n"


MAC_HEAD = r"""set -uo pipefail
ROOT="$FAKE_ROOT"; SRC="$FAKE_SRC"; BUILD="$FAKE_BUILD"; STATE="$FAKE_STATE"; VENV="$FAKE_VENV"
C_CYAN='' C_GREEN='' C_RED='' C_YELLOW='' C_OFF=''
with_brew() { :; }
"""

MAC_TAIL = r"""
echo "RESULT=${RESULTS[0]}"
echo "FAILED=$FAILED"
echo "BLOCKED=$BLOCKED"
printf '%s\n' "${NOTES[0]:-}" | sed -n 's/^/NOTE=/p'
"""


def mac_run(tmp, body, case, ctest=True, python=True, listed=True, compat=None, stale=False):
    work = tempfile.mkdtemp(prefix="mac-", dir=tmp)
    dirs = {k: os.path.join(work, k) for k in ("root", "src", "build", "state", "venv", "fixture")}
    for d in dirs.values():
        os.makedirs(d)
    os.makedirs(os.path.join(dirs["venv"], "bin"))
    os.makedirs(os.path.join(dirs["root"], "scripts", "local"))
    shutil.copy(TOOL, os.path.join(dirs["root"], "scripts", "local"))
    if listed:
        os.makedirs(os.path.join(dirs["src"], "tests"))
        write(os.path.join(dirs["src"], "tests", "known-failures-macos.txt"), KNOWN)
    if python:
        os.symlink(sys.executable, os.path.join(dirs["venv"], "bin", "python"))
    log, printed = case
    shutil.copy(log, os.path.join(dirs["fixture"], "LastTest.log"))
    write(os.path.join(dirs["fixture"], "printed.txt"), printed)
    if stale:   # an earlier run's lines, left in place
        write(os.path.join(dirs["state"], "known-failures.txt"), "known: tst_seek clickSeeksOnce\n")
    failed = "The following tests FAILED:" in printed
    if ctest:
        os.makedirs(os.path.join(dirs["build"], "Testing", "Temporary"))
        p = os.path.join(dirs["venv"], "bin", "ctest")
        with open(p, "w") as f:
            f.write('#!/bin/sh\ncp "%s" "%s"\ncat "%s"\nexit %d\n'
                    % (os.path.join(dirs["fixture"], "LastTest.log"),
                       os.path.join(dirs["build"], "Testing", "Temporary", "LastTest.log"),
                       os.path.join(dirs["fixture"], "printed.txt"), 8 if failed else 0))
        os.chmod(p, 0o755)
    script = os.path.join(work, "harness.sh")
    with open(script, "w") as f:
        f.write(MAC_HEAD + body + MAC_TAIL)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("FAKE_", "VP_", "BASH_COMPAT"))}
    env.update(FAKE_ROOT=dirs["root"], FAKE_SRC=dirs["src"], FAKE_BUILD=dirs["build"], FAKE_STATE=dirs["state"],
               FAKE_VENV=dirs["venv"], LC_ALL="C")
    if compat:
        env["BASH_COMPAT"] = compat
    r = subprocess.run([BASH, script], cwd=work, env=env, capture_output=True, timeout=120)
    out = (r.stdout + r.stderr).decode("utf-8", "replace")
    res = re.search(r"^RESULT=(.*)$", out, re.M)
    failed_ = re.search(r"^FAILED=(.*)$", out, re.M)
    blocked = re.search(r"^BLOCKED=(.*)$", out, re.M)
    notes = re.findall(r"^NOTE=(.*)$", out, re.M)
    return dict(result=res.group(1).strip() if res else None, failed=failed_.group(1).strip() if failed_ else None,
                blocked=blocked.group(1).strip() if blocked else None, notes=notes, out=out[-3000:])


MAC_LEFT_OUT = ["not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; "
                "Linux CI runs it)",
                "not tested: tst_window_size_at_1.25x, 1.5x, 1.75x, 2x: the whole test (left out on a Mac: they set "
                "Qt's scaling and read the screen's pixels; Linux CI runs them, and the window-size step runs the "
                "test at this Mac's own scaling)"]


def test_mac(tmp):
    with open(MAC, encoding="utf-8") as f:
        text = f.read()
    expect("Mac: the ctest step asks known-failures.py about the Mac's known list, ctest's log and its output",
           "scripts/local/known-failures.py" in text and "tests/known-failures-macos.txt" in text
           and os.path.exists(os.path.join(REPO, "tests", "known-failures-macos.txt")))
    if os.name == "nt" or not BASH:
        print("note: the Mac script's ctest step was not run here (%s)" % ("Windows" if os.name == "nt" else "no bash"))
        return
    try:
        body = mac_parts(text)
    except LookupError as e:
        expect("Mac: the script's ctest step and its functions are there", False, str(e))
        return
    runs = {name: case_run(tmp, name) for name in (
        "only known failures", "a known and a new failure", "no failed test",
        "a timeout, though its output names only a known failure",
        "a crash ctest names by its signal, listed before a known failure")}
    known_notes = ["note: tst_seek: clickSeeksOnce failed, a known failure on this Mac (not counted)",
                   "note: tst_hdr_colour: naturalColour failed, a known failure on this Mac (not counted)"]

    def passed(r):
        return (r["result"] or "").startswith("PASS") and r["failed"] == "0"

    def failed(r):
        # A check: the run's verdict fails, the later steps still run.
        return r["result"] == "FAIL" and r["failed"] == "1" and r["blocked"] == "0" \
            and not any("known failure" in n for n in r["notes"])

    for compat in (None, "3.2"):
        how = "bash" if not compat else "bash 3.2"
        r = mac_run(tmp, body, runs["only known failures"], compat=compat)
        expect("Mac (%s), only known failures: the step passes, and names each as a note" % how,
               passed(r) and r["notes"] == MAC_LEFT_OUT + known_notes,
               "%r %r %r\n%s" % (r["result"], r["failed"], r["notes"], r["out"]))
        r = mac_run(tmp, body, runs["a known and a new failure"], compat=compat)
        expect("Mac (%s), a known and a new failure: the step fails, no known-failure note" % how, failed(r),
               "%r %r %r %r\n%s" % (r["result"], r["failed"], r["blocked"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["a timeout, though its output names only a known failure"])
    expect("Mac, a timeout whose output names only a known failure: the step fails", failed(r),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["a crash ctest names by its signal, listed before a known failure"])
    expect("Mac, a crash beside a known failure: the step fails", failed(r),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["no failed test"], stale=True)
    expect("Mac, every test passes, an earlier run's known-failure lines left in place: the step passes, no note",
           passed(r) and r["notes"] == MAC_LEFT_OUT, "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["only known failures"], listed=False)
    expect("Mac, only known failures but the code has no Mac list: the step fails", failed(r),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["only known failures"], python=False)
    expect("Mac, only known failures but no Python to tell: the step fails", failed(r),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))
    r = mac_run(tmp, body, runs["only known failures"], ctest=False)
    expect("Mac, ctest missing: the step fails, known list or not", failed(r),
           "%r %r\n%s" % (r["result"], r["notes"], r["out"]))


# The project's own cmake, ctest, generator and make program, as ctest
# passes them (tests/CMakeLists.txt), or what this PATH has.
ARGS = sys.argv[1:] + [""] * 4
CMAKE = ARGS[0] or shutil.which("cmake")
CTEST = ARGS[1] or shutil.which("ctest")
GENERATOR, MAKE = ARGS[2], ARGS[3]


def main():
    if not (CMAKE and CTEST):
        print("SKIP: no cmake and ctest here")
        return 77
    tmp = tempfile.mkdtemp(prefix="known-failures-")
    try:
        test_tool(tmp)
        test_pc(tmp)
        test_mac(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
