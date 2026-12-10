#!/usr/bin/env python3
"""A test that didn't run shows in the PC summary as "not tested" (run by ctest).

The owner's PC run (scripts/local/build-windows.ps1) ends in a summary that
the owner, or their Claude Code, pastes back as it is. A test that skipped
(QSKIP, a Python test's "SKIP:" line, a test ctest itself skipped or found
disabled) still lets its step say PASS, so the summary must name it, or a
skip reads as a pass. Under the ctest step and the window-size step the
summary carries, as the Mac's does:

    not tested: <test>: <part>, <part> (<why>)
    note: <test>: <how it measured or pressed keys>

and, when any test didn't run, a second line at the top that says so.

The PC script has no awk: scripts/local/test-notes.py, run with the build's
own Python, reads ctest's LastTest.log and what ctest printed, and must
print what build-macos.sh's awk program (NOTES_AWK) prints. This test:

1. runs test-notes.py on the logs a real run leaves (ctest's LastTest.log,
   as ctest 3.28 writes it, its "The following tests did not run:" list, and
   the window-size test's own ctest -V run), with Windows' line ends and the
   byte-order mark that Windows PowerShell 5.1 writes, and checks every line:
   each skipped part under its own test with its reason, data rows counted,
   a skip in initTestCase as the whole test, a Python test's "SKIP:" line,
   a test that ctest skipped (with its last line) or that was disabled, the
   "Measuring ..." and "Keys: ..." lines once each, nothing from outside a
   test's output or from a FAIL! line, a long line cut to 300 characters,
   missing files, and non-ASCII text through --out (UTF-8);
   Then the same with a real ctest (the one that runs this test): stand-in
   tests that print QtTest's and the Python tests' lines, skip by exit code
   77 with and without a line, fail, or are disabled; a test that printed
   nothing has the log's row of dashes as its last line, never its reason;
2. where build-macos.sh has NOTES_AWK (pull request #165 and later), runs
   that awk program on the same logs, the real run's too, with each awk
   found here, and wants the very same lines: so both summaries read alike;
3. reads build-windows.ps1 (no PowerShell here): it deletes ctest's old log
   and output before each of the two ctest runs, keeps what ctest printed,
   reads both through test-notes.py right after each step, unless the step
   didn't run, names tst_window (which the PC run leaves out), prints the
   lines under their step on the screen and in the summary file, and the
   second line when any test didn't run; and it stays plain ASCII. It reads
   the script twice: as it is, and with Windows' line ends, as Git for
   Windows checks it out on the owner's PC (core.autocrlf=true, its
   installer's default), where this test runs too. Whether Windows
   PowerShell runs these lines as read is not run.

Usage: pc_not_tested_summary_test.py [CMAKE CTEST [GENERATOR [MAKE_PROGRAM]]]
       (exit 0 when every case holds)
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
NOTES = os.path.join(REPO, "scripts", "local", "test-notes.py")
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
MAC = os.path.join(REPO, "scripts", "local", "build-macos.sh")
FAILURES = []


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    "))


_expect = expect


def read(p):
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read()


def block(n, total, name, output, passed=True):
    """One test's block of ctest's LastTest.log, as ctest 3.28 writes it."""
    return ("%d/%d Testing: %s\n%d/%d Test: %s\nCommand: \"C:/b/bin/%s.exe\"\nDirectory: C:/b/tests\n"
            "\"%s\" start time: Dec 09 21:41 UTC\nOutput:\n"
            "----------------------------------------------------------\n%s<end of output>\n"
            "Test time =   1.00 sec\n----------------------------------------------------------\n"
            "Test %s.\n\"%s\" end time: Dec 09 21:41 UTC\n\"%s\" time elapsed: 00:00:01\n"
            "----------------------------------------------------------\n\n"
            % (n, total, name, n, total, name, name, name, output, "Passed" if passed else "Failed", name, name))


KEYS_QT = ("Keys: the system left the window inactive (on a Mac: Terminal stayed in front), so it was made "
           "active in Qt alone; key presses took the app's usual way through Qt to it")
NOT_ACTIVE = "the window can't be made active here, so its keys don't reach it"
MEASURING = "Measuring the picture mpv drew in the window (no screen grab: VP_HDR_GRAB)"
LONG = "x" * 400

LAST_TEST_LOG = (
    "Start testing: Dec 09 21:41 UTC\n----------------------------------------------------------\n"
    + block(1, 7, "tst_seek",
            "********* Start testing of TestSeek *********\n"
            "Config: Using QtTest library 6.10.1, Qt 6.10.1 (x86_64-little_endian-llp64 shared (dynamic) release build; by MSVC 2022), windows 11\n"
            "PASS   : TestSeek::initTestCase()\n"
            "QINFO  : TestSeek::heldKeyShowsPicturesThenLandsExactly() " + KEYS_QT + "\n"
            "SKIP   : TestSeek::heldKeyShowsPicturesThenLandsExactly() " + NOT_ACTIVE + "\n"
            "   Loc: [C:\\Users\\me\\video-player\\tests\\tst_seek.cpp(655)]\n"
            "SKIP   : TestSeek::singlePressIsExact() " + NOT_ACTIVE + "\n"
            "   Loc: [C:\\Users\\me\\video-player\\tests\\tst_seek.cpp(670)]\n"
            "QINFO  : TestSeek::singlePressIsExact() " + KEYS_QT + "\n"
            "SKIP   : TestSeek::timeShowsTheTargetAtOnce() " + NOT_ACTIVE + "\n"
            "QINFO  : TestSeek::dragShowsPicturesThenLandsExactly() drag of 30 moves took 1503 ms\n"
            "PASS   : TestSeek::dragShowsPicturesThenLandsExactly()\n"
            "Totals: 4 passed, 0 failed, 3 skipped, 0 blacklisted, 19000ms\n"
            "********* Finished testing of TestSeek *********\n")
    + block(2, 7, "tst_hdr_colour",
            "QINFO  : TestHdrColour::initTestCase() " + MEASURING + "\r\n"
            "PASS   : TestHdrColour::naturalColour(SDR)\n"
            "SKIP   : TestHdrColour::naturalColourFromFileToFile(HLG to PQ) mpv keeps the first file's colours\n"
            "SKIP   : TestHdrColour::naturalColourFromFileToFile(PQ to HLG) mpv keeps the first file's colours\n"
            "SKIP   : TestHdrColour::longReason() " + LONG + "\n"
            "Totals: 4 passed, 0 failed, 3 skipped, 0 blacklisted, 9000ms\n")
    + block(3, 7, "tst_closing",
            "SKIP   : TestClosing::initTestCase() the stand-in for a slow network drive doesn't work in this build\n"
            "Totals: 0 passed, 0 failed, 1 skipped, 0 blacklisted, 1ms\n")
    + block(4, 7, "local_build_failure_causes",
            "PASS: rules: every kind is used\nSKIP: the Mac script's runs (Windows)\nall cases hold\n")
    + block(5, 7, "tst_player_1of3",
            "FAIL!  : TestPlayer::seekNearTheEnd() Compared values are not the same\n"
            "SKIP   : TestPlayer::pipeOpens() needs a FIFO, a file whose opening waits\n"
            "Totals: 10 passed, 1 failed, 1 skipped, 0 blacklisted, 31000ms\n", passed=False)
    + block(6, 7, "sound_follows_output", "no PulseAudio here: install pulseaudio pulseaudio-utils\n")
    + block(7, 7, "quiet_test",
            "PASS   : TestQuiet::a()\nQINFO  : TestQuiet::a() Measuring nothing twice\n"
            "QINFO  : TestQuiet::b() Measuring nothing twice\n")
    + block(9, 9, "tst_silent", "")
    + "SKIP   : TestStray::outside() a line outside every test's output\n"
    "End testing: Dec 09 21:42 UTC\n")

CTEST_OUTPUT = (
    "Test project C:/b\n"
    "      Start  1: tst_seek\n 1/7 Test  #1: tst_seek .........................   Passed   19.00 sec\n"
    "SKIP   : TestConsole::seenOnlyOnTheScreen() ctest printed this for a failed test\n"
    "86% tests passed, 1 tests failed out of 7\n\nTotal Test time (real) =  95.19 sec\n\n"
    "The following tests did not run:\n"
    "\t  6 - sound_follows_output (Skipped)\n"
    "\t  8 - tst_disabled (Disabled)\n"
    "\t  9 - tst_silent (Skipped)\n\n"
    "The following tests FAILED:\n\t  5 - tst_player_1of3 (Failed)\nErrors while running CTest\n")

WANT_CTEST = [
    "not tested: tst_seek: heldKeyShowsPicturesThenLandsExactly, singlePressIsExact, timeShowsTheTargetAtOnce ("
    + NOT_ACTIVE + ")",
    "not tested: tst_hdr_colour: naturalColourFromFileToFile (2 rows) (mpv keeps the first file's colours)",
    ("not tested: tst_hdr_colour: longReason (" + LONG)[:297] + "...",
    "not tested: tst_closing: the whole test (the stand-in for a slow network drive doesn't work in this build)",
    "not tested: local_build_failure_causes: a part (the Mac script's runs (Windows))",
    "not tested: tst_player_1of3: pipeOpens (needs a FIFO, a file whose opening waits)",
    "not tested: sound_follows_output: the whole test, skipped by ctest "
    "(no PulseAudio here: install pulseaudio pulseaudio-utils)",
    "not tested: tst_disabled: the whole test, disabled by ctest (no reason given)",
    "not tested: tst_silent: the whole test, skipped by ctest (no reason given)",
    "note: tst_seek: " + KEYS_QT,
    "note: tst_hdr_colour: " + MEASURING,
    "note: quiet_test: Measuring nothing twice",
]

# The window-size step: ctest -V -R '^tst_window_size$', its own LastTest.log
# and what it printed (each test line with ctest -V's "1: " in front).
WINDOW_TEST = (
    "********* Start testing of TestWindowSize *********\n"
    "PASS   : TestWindowSize::initTestCase()\n"
    "QINFO  : TestWindowSize::fitKeyFitsToo() " + KEYS_QT + "\n"
    "PASS   : TestWindowSize::fitKeyFitsToo()\n"
    "SKIP   : TestWindowSize::pixelsOnly() no pixels here\n"
    "Totals: 30 passed, 0 failed, 1 skipped, 0 blacklisted, 31000ms\n")
WINDOW_LOG = ("Start testing: Dec 09 21:50 UTC\n----------------------------------------------------------\n"
              + block(1, 1, "tst_window_size", WINDOW_TEST) + "End testing: Dec 09 21:51 UTC\n")
WINDOW_OUTPUT = ("UpdateCTestConfiguration  from :C:/b/DartConfiguration.tcl\nTest project C:/b\n"
                 + "".join("1: " + l + "\n" for l in WINDOW_TEST.splitlines())
                 + "1/1 Test #1: tst_window_size ..................   Passed   31.20 sec\n\n"
                 "100% tests passed, 0 tests failed out of 1\n")
WANT_WINDOW = ["not tested: tst_window_size: pixelsOnly (no pixels here)", "note: tst_window_size: " + KEYS_QT]


def write(path, text, crlf=False, bom=False):
    data = text.replace("\n", "\r\n") if crlf else text
    with open(path, "wb") as f:
        f.write((b"\xef\xbb\xbf" if bom else b"") + data.encode("utf-8"))


def notes(args, cwd):
    r = subprocess.run([sys.executable, "-I", NOTES] + args, cwd=cwd, capture_output=True, timeout=30)
    return r.returncode, r.stdout.decode("utf-8", errors="replace").splitlines(), r.stderr.decode("utf-8", "replace")


def show(lines):
    return "\n".join(lines)


def test_notes(tmp):
    log, out = os.path.join(tmp, "LastTest.log"), os.path.join(tmp, "ctest-output.txt")
    write(log, LAST_TEST_LOG)
    write(out, CTEST_OUTPUT)
    rc, got, err = notes([log, out], tmp)
    expect("ctest step: every test that didn't run, with its reason, then the notes, in this order",
           rc == 0 and got == WANT_CTEST, "exit %d\n%s\n--- want\n%s\n%s" % (rc, show(got), show(WANT_CTEST), err))
    expect("ctest step: nothing from outside a test's output, nor a FAIL! line, nor the log's row of dashes",
           not any(("TestStray" in x or "seenOnly" in x or "seekNearTheEnd" in x or "---" in x) for x in got),
           show(got))
    expect("a long line is cut to 300 characters",
           any(len(x) == 300 and x.endswith("...") for x in got if "longReason" in x), show(got))

    # As on the PC: ctest's log with Windows' line ends, and what ctest
    # printed saved by Windows PowerShell 5.1 (Set-Content -Encoding UTF8:
    # a byte-order mark, Windows' line ends).
    write(log, LAST_TEST_LOG, crlf=True)
    write(out, CTEST_OUTPUT, crlf=True, bom=True)
    rc, got, err = notes([log, out], tmp)
    expect("ctest step, Windows' line ends and a byte-order mark: the same lines",
           rc == 0 and got == WANT_CTEST, "exit %d\n%s\n%s" % (rc, show(got), err))

    wlog, wout = os.path.join(tmp, "window-LastTest.log"), os.path.join(tmp, "window-size-output.txt")
    write(wlog, WINDOW_LOG, crlf=True)
    write(wout, WINDOW_OUTPUT, crlf=True, bom=True)
    rc, got, err = notes([wlog, wout], tmp)
    expect("window-size step (ctest -V): its skip and its keys, not its \"1: \" lines twice",
           rc == 0 and got == WANT_WINDOW, "exit %d\n%s\n%s" % (rc, show(got), err))
    write(wlog, WINDOW_LOG.replace("SKIP   : TestWindowSize::pixelsOnly() no pixels here\n", ""))
    rc, got, err = notes([wlog, wout], tmp)
    expect("window-size step with nothing skipped in its log: only its note",
           rc == 0 and got == WANT_WINDOW[1:], show(got))

    rc, got, err = notes([os.path.join(tmp, "none.log"), os.path.join(tmp, "none.txt")], tmp)
    expect("no files: no lines, exit code 0", rc == 0 and got == [], "exit %d\n%s\n%s" % (rc, show(got), err))
    rc, got, err = notes([os.path.join(tmp, "none.log"), out], tmp)
    expect("no log, but ctest's list: those tests, with no reason given",
           rc == 0 and got == ["not tested: sound_follows_output: the whole test, skipped by ctest (no reason given)",
                               "not tested: tst_disabled: the whole test, disabled by ctest (no reason given)",
                               "not tested: tst_silent: the whole test, skipped by ctest (no reason given)"],
           show(got))

    write(log, block(1, 1, "tst_names", "SKIP   : TestNames::emoji() needs \u00e9\u00e8 and \u65e5\u672c\n"))
    dest = os.path.join(tmp, "notes.txt")
    rc, got, err = notes(["--out", dest, log], tmp)
    with open(dest, "rb") as f:
        data = f.read()
    expect("--out: the lines in UTF-8, none printed",
           rc == 0 and got == [] and data.decode("utf-8")
           == "not tested: tst_names: emoji (needs \u00e9\u00e8 and \u65e5\u672c)\n", repr(data))


# --- 1b. a real ctest run ----------------------------------------------------------------

# Stand-in tests, run by a real ctest: what they print is QtTest's and the
# Python tests' own form; the log, the list and the skip are ctest's own.
EMIT = r"""import sys
mode = sys.argv[1]
if mode == "qtskip":
    print("********* Start testing of TestKeys *********")
    print("PASS   : TestKeys::initTestCase()")
    print("QINFO  : TestKeys::arrow() Keys: made active by the system")
    print("SKIP   : TestKeys::arrow() no focus here")
    print("   Loc: [tst_keys.cpp(10)]")
    print("Totals: 1 passed, 0 failed, 1 skipped, 0 blacklisted, 5ms")
elif mode == "silent":
    sys.exit(77)
elif mode == "said":
    print("no PulseAudio here: install pulseaudio")
    sys.exit(77)
elif mode == "fail":
    print("FAIL!  : TestX::f() Compared values are not the same")
    sys.exit(1)
elif mode == "pyskip":
    print("SKIP: the Mac script's runs (no bash)")
    print("all cases hold")
"""
REAL_LISTS = r"""cmake_minimum_required(VERSION 3.16)
project(notes NONE)
enable_testing()
foreach(m qtskip silent said fail pyskip)
  add_test(NAME t_${m} COMMAND "@PY@" "${CMAKE_SOURCE_DIR}/emit.py" ${m})
endforeach()
set_tests_properties(t_silent t_said PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME t_disabled COMMAND "@PY@" "${CMAKE_SOURCE_DIR}/emit.py" qtskip)
set_tests_properties(t_disabled PROPERTIES DISABLED TRUE)
"""
WANT_REAL = [
    "not tested: t_qtskip: arrow (no focus here)",
    "not tested: t_pyskip: a part (the Mac script's runs (no bash))",
    "not tested: t_silent: the whole test, skipped by ctest (no reason given)",
    "not tested: t_said: the whole test, skipped by ctest (no PulseAudio here: install pulseaudio)",
    "not tested: t_disabled: the whole test, disabled by ctest (no reason given)",
    "note: t_qtskip: Keys: made active by the system",
]


def real_ctest(tmp, cmake, ctest, generator=None, make=None):
    """Runs the stand-ins with a real ctest; returns its LastTest.log and its output file, or None."""
    src, build = os.path.join(tmp, "real-src"), os.path.join(tmp, "real-build")
    os.makedirs(src)
    # In UTF-8, which CMake reads: Python's own path is in the file, and on a
    # PC whose user name has letters outside English (C:/Users/<name>/AppData/
    # Local/Programs/Python/...) Python 3.12's default, the Windows code page,
    # can't write them, or writes bytes CMake reads as other letters.
    with open(os.path.join(src, "emit.py"), "w", encoding="utf-8") as f:
        f.write(EMIT)
    with open(os.path.join(src, "CMakeLists.txt"), "w", encoding="utf-8") as f:
        f.write(REAL_LISTS.replace("@PY@", sys.executable.replace("\\", "/")))
    # The generator the project itself is built with (Ninja on the PC), so
    # the configure needs nothing more than the build had.
    gen = (["-G", generator] if generator else []) + (["-DCMAKE_MAKE_PROGRAM=" + make] if make else [])
    # (Its output as bytes: it may hold that path, in UTF-8, which the code page can't always read.)
    r = subprocess.run([cmake, "-S", src, "-B", build] + gen, capture_output=True, timeout=60)
    if r.returncode != 0:
        said = (r.stdout + r.stderr).decode("utf-8", errors="replace")
        expect("a real ctest run: the stand-ins' project configures", False, said[-3000:])
        return None
    r = subprocess.run([ctest, "--test-dir", build, "--output-on-failure"], capture_output=True, timeout=60)
    out = os.path.join(tmp, "real-ctest-output.txt")
    with open(out, "wb") as f:
        f.write(r.stdout + r.stderr)
    return os.path.join(build, "Testing", "Temporary", "LastTest.log"), out


def test_real(tmp, cmake, ctest, generator=None, make=None):
    files = real_ctest(tmp, cmake, ctest, generator, make)
    if not files:
        return None
    rc, got, err = notes(list(files), tmp)
    expect("a real ctest run: each test that didn't run, with its reason (no row of dashes), and the note",
           rc == 0 and got == WANT_REAL, "exit %d\n%s\n--- want\n%s\n%s" % (rc, show(got), show(WANT_REAL), err))
    return files


# --- 2. the same lines as the Mac's awk -------------------------------------------

def notes_awk():
    m = re.search(r"^NOTES_AWK='\n(.*?^\})'$", read(MAC), re.M | re.S)
    return m.group(1) if m else None


def test_same_as_mac(tmp, real=None):
    program = notes_awk()
    if program is None:
        print("(build-macos.sh has no NOTES_AWK yet: the comparison with the Mac's lines is not run)")
        return
    if os.name == "nt":
        print("SKIP: the comparison with the Mac's awk (Windows)")
        return
    awks = [("awk", ["awk"]), ("mawk", ["mawk"]), ("gawk --posix", ["gawk", "--posix"]), ("busybox awk", ["busybox", "awk"]),
            ("original-awk", ["original-awk"])]
    ran = []
    cases = [("ctest step", [("LastTest.log", LAST_TEST_LOG, False, False), ("out.txt", CTEST_OUTPUT, False, False)], ""),
             ("ctest step, Windows' line ends", [("LastTest.log", LAST_TEST_LOG, True, False),
                                                 ("out.txt", CTEST_OUTPUT, True, False)], ""),
             ("window-size step (ctest -V)", [("LastTest.log", WINDOW_LOG, False, False),
                                             ("out.txt", WINDOW_OUTPUT, False, False)], ""),
             ("one test's own output (--name)", [("window.txt", WINDOW_TEST, False, False)], "tst_window_size")]
    if real:   # a real ctest run's log and output, as they are
        cases.append(("a real ctest run", [(None, None)] * len(real), ""))
    for label, cmd in awks:
        exe = shutil.which(cmd[0])
        if not exe:
            continue
        ran.append(label)
        for what, files, name in cases:
            paths = []
            for n, spec in enumerate(files):
                if spec[1] is None:   # a real run's file: compared as ctest wrote it
                    paths.append(real[n])
                    continue
                fname, text, crlf, bom = spec
                p = os.path.join(tmp, fname)
                write(p, text, crlf, bom)
                paths.append(p)
            env = dict(os.environ, LC_ALL="C")
            a = subprocess.run([exe] + cmd[1:] + ["-v", "name=" + name, program] + paths, capture_output=True,
                               timeout=30, env=env)
            rc, got, err = notes((["--name", name] if name else []) + paths, tmp)
            mac = a.stdout.decode("utf-8", errors="replace").splitlines()
            expect("%s: test-notes.py prints what the Mac's awk (%s) prints" % (what, label),
                   rc == 0 and a.returncode == 0 and got == mac and got,
                   "awk:\n%s\n--- test-notes.py:\n%s\n%s" % (show(mac), show(got), err))
    if not ran:
        print("SKIP: the comparison with the Mac's awk (no awk here)")
    else:
        print("     (awks run: %s)" % ", ".join(ran))


# --- 3. the PC script, by reading ------------------------------------------------------

def test_pc(raw, where=""):
    """Reads build-windows.ps1 (its bytes): where says how its lines end."""
    def expect(name, ok, detail=""):   # each case names the line ends it read
        _expect(name + where, ok, detail)
    try:
        raw.decode("ascii")
        ascii_ok = True
    except UnicodeDecodeError:
        ascii_ok = False
    expect("PC: build-windows.ps1 is plain ASCII (Windows PowerShell 5.1 reads it in the PC's code page)", ascii_ok)
    # The cases below read the script's lines as lines, whatever ends them:
    # Git for Windows checks text files out with Windows' line ends unless
    # told otherwise (core.autocrlf=true, its installer's default), so on
    # the owner's PC this file ends its lines in CR LF.
    text = raw.decode("ascii", errors="replace").replace("\r\n", "\n")

    m = re.search(r"^function Get-TestNotes\(.*?^\}$", text, re.M | re.S)
    gtn = m.group(0) if m else ""
    expect("PC: Get-TestNotes runs test-notes.py beside the script with the build's Python, into a UTF-8 file it reads",
           "& $VenvPy -I (Join-Path $PSScriptRoot 'test-notes.py') --out $out @Files 2>&1" in gtn
           and "Remove-Item -LiteralPath $out" in gtn
           and gtn.find("Remove-Item -LiteralPath $out") < gtn.find("& $VenvPy")
           and "$LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $out)" in gtn
           and "Get-Content -LiteralPath $out -Encoding UTF8" in gtn
           and "$ErrorActionPreference = 'Continue'" in gtn, gtn)
    expect("PC: when test-notes.py can't run, the step gets a note: line that says so, not nothing",
           re.search(r"return @\(Limit-CauseLine \"note: the tests that didn't run could not be listed \(\$why\)", gtn)
           is not None and "catch { $why =" in gtn, gtn)
    expect("PC: test-notes.py is beside the script", os.path.exists(NOTES))

    m = re.search(r"^Step 'Tests \(ctest\)' \{\n(.*?)^\}\n(.*?)^\}$", text, re.M | re.S)
    body, after = (m.group(1), m.group(2)) if m else ("", "")
    ctest = re.search(r"& ctest --test-dir \$Build --output-on-failure -E '(\^tst_window)'", body)
    expect("PC: the ctest step deletes ctest's old log and output, runs ctest, and keeps what it printed, also on a failure",
           bool(ctest)
           and 0 <= body.find("Remove-Item -LiteralPath $LastTestLog, $CtestOutput") < body.find("Native 'ctest'")
           and re.search(r"\} finally \{\n\s+Save-StepOutput \$CtestOutput\n", body) is not None, body)
    expect("PC: right after it (unless it didn't run): tst_window, which the step leaves out, then test-notes.py's lines",
           after.startswith("# Whatever it gave")
           and "if ($Results['Tests (ctest)'] -ne 'NOT RUN') {" in after
           and "$Notes['Tests (ctest)'] = @(\"not tested: tst_window: the whole test (left out on a PC: it needs the "
               "keyboard's focus; Linux CI runs it)\") +" in after
           and "@(Get-TestNotes -Files $LastTestLog, $CtestOutput)" in after
           and bool(ctest) and ctest.group(1) == "^tst_window", after[:800])
    m = re.search(r"^\$LastTestLog = Join-Path \$Build 'Testing\\Temporary\\LastTest\.log'$", text, re.M)
    expect("PC: ctest's own log is the build folder's Testing\\Temporary\\LastTest.log", m is not None)
    m = re.search(r"^function Save-StepOutput\(.*?^\}$", text, re.M | re.S)
    sso = m.group(0) if m else ""
    expect("PC: Save-StepOutput keeps what Native kept of the step's programs: its first lines and its last ones",
           "@($script:StepOutput) + @($script:StepTail)" in sso
           and "Set-Content -LiteralPath $path -Encoding UTF8" in sso, sso)

    m = re.search(r"^    Step 'Window-size test on the desktop' -Check \{\n(.*?)^    \}\n(.*?)^\} else \{", text,
                  re.M | re.S)
    wbody, wafter = (m.group(1), m.group(2)) if m else ("", "")
    expect("PC: the window-size step deletes the ctest step's log first (its own ctest run writes a new one), "
           "and keeps what ctest printed",
           0 <= wbody.find("Remove-Item -LiteralPath $LastTestLog, $WindowOutput") < wbody.find("Native 'tst_window_size'")
           and "Save-StepOutput $WindowOutput" in wbody, wbody)
    expect("PC: after it (unless it didn't run): test-notes.py's lines for that run",
           "if ($Results['Window-size test on the desktop'] -ne 'NOT RUN') {" in wafter
           and "$Notes['Window-size test on the desktop'] = @(Get-TestNotes -Files $LastTestLog, $WindowOutput)" in wafter,
           wafter)
    expect("PC: the ctest step's log is read before the window-size step's ctest run replaces it",
           0 <= text.find("@(Get-TestNotes -Files $LastTestLog, $CtestOutput)")
           < text.find("Native 'tst_window_size'"))

    m = re.search(r"^# --- summary -+\n(.*)\Z", text, re.M | re.S)
    summ = m.group(1) if m else ""
    m = re.search(r"^function Get-NoteLines\(.*?^\}$", summ, re.M | re.S)
    gnl = m.group(0) if m else ""
    expect("PC: Get-NoteLines indents a step's lines like the why: lines",
           "@($Notes[$k] | Where-Object { $_ } | ForEach-Object { \"    $_\" })" in gnl, gnl)
    screen = re.search(r"^foreach \(\$k in \$Results\.Keys\) \{\n(    \$v = .*?)\n\}", summ, re.M | re.S)
    filed = re.search(r"^foreach \(\$k in \$Results\.Keys\) \{\n(    \$summary \+=.*?)\n\}", summ, re.M | re.S)
    expect("PC: the screen's summary prints the lines under each step, after its why: lines",
           bool(screen) and 0 <= screen.group(1).find("Get-WhyLines $k")
           < screen.group(1).find("foreach ($line in (Get-NoteLines $k)) { Write-Host \"  $line\" }"),
           screen.group(1) if screen else summ[:1500])
    expect("PC: the summary file has the lines under each step, after its why: lines",
           bool(filed) and 0 <= filed.group(1).find("$summary += @(Get-WhyLines $k)")
           < filed.group(1).find("$summary += @(Get-NoteLines $k)"), filed.group(1) if filed else summ[:1500])
    want_top = 'Some tests did not run on this PC: see the "not tested:" lines {0}. They were not tested, not passed.'
    expect("PC: any not tested: line makes the second line of the file, and a line under the verdict on the screen",
           "$Untested = @($Notes.Values | ForEach-Object { $_ } | Where-Object { \"$_\" -like 'not tested: *' }).Count -gt 0"
           in summ
           and "$UntestedLine = '%s'" % want_top in summ
           and re.search(r"\$summary = @\(\"Video Player local build: \$verdict\"\)\n"
                         r"if \(\$Untested\) \{ \$summary \+= \(\$UntestedLine -f 'below'\) \}\n"
                         r"\$summary \+= @\(\"Windows: ", summ) is not None
           and re.search(r"^Write-Host \$verdict .*\nif \(\$Untested\) \{ Write-Host \(\$UntestedLine -f 'above'\)", summ,
                         re.M) is not None, summ[-2500:])
    expect("PC: the help text says what the not tested: lines are",
           '"not tested:" lines name each test that didn\'t run' in text.split("#>")[0])


def main():
    tmp = tempfile.mkdtemp(prefix="pc-not-tested-")
    try:
        test_notes(tmp)
        cmake = sys.argv[1] if len(sys.argv) > 2 else shutil.which("cmake")
        ctest = sys.argv[2] if len(sys.argv) > 2 else shutil.which("ctest")
        real = None
        if cmake and ctest:
            real = test_real(tmp, cmake, ctest, *(sys.argv[3:5]))
        else:
            print("SKIP: a real ctest run (no cmake or ctest here)")
        test_same_as_mac(tmp, real)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    raw = open(PC, "rb").read()
    test_pc(raw)
    # As a clone on the owner's PC has it (Git for Windows' default): every
    # line ending in CR LF. The same cases must hold.
    test_pc(raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"), " (Windows' line ends)")
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
