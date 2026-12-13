#!/usr/bin/env python3
"""A test that didn't run shows in the Mac summary as "not tested" (run by ctest).

The owner's Mac run (scripts/local/build-macos.sh) ends in a summary that
the owner, or their Claude Code, pastes back as it is. A test that skipped
(QSKIP: say, the key tests when macOS keeps Terminal in front) still lets
its step say PASS, so the summary must name it, or a skip reads as a pass.
Under the ctest step and the window-size step the summary carries:

    not tested: <test>: <part>, <part> (<why>)
    note: <test>: <how it measured or pressed keys>

and, when any test didn't run, a second line at the top that says so.

This test cuts the script's own code out of build-macos.sh (its step and
summary machinery, test_notes and its awk program, the lines that run the
two steps and the whole summary section) and runs it under bash with stand-
in steps that leave the logs a real run leaves: ctest's LastTest.log (each
test's whole output, as ctest 3.28 writes it), ctest's own output with its
"The following tests did not run:" list, and the window-size test's output.
Then it reads the summary file and the screen's summary:

- every skipped part is named under its own step, with its reason: QtTest's
  SKIP lines (data rows counted, a skip in initTestCase as the whole test),
  a Python test's "SKIP:" line, and a test that ctest skipped (with the
  test's last line) or that was disabled; tst_window and the window-size
  test's scaled runs, which the Mac run leaves out, are named too;
- the "Measuring ..." and "Keys: ..." lines show as note: lines, once each;
- nothing else in a test's output (a FAIL! line, ctest's own lines, a
  SKIP-looking line outside a test's output) makes a line;
- a summary with nothing skipped has no not-tested line at the top, and
  each line is cut to 300 characters;
- a step that didn't run (blocked) shows no lines, even with an old log
  from an earlier run in place.

Run again with BASH_COMPAT=3.2 (the Mac's bash is 3.2) and with each other
awk found here (mawk, gawk --posix, busybox, original-awk, which is the
One True AWK that macOS's awk comes from).

Usage: not_tested_summary_test.py     (exit 0 when every case holds)
"""

import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
MAC = os.path.join(REPO, "scripts", "local", "build-macos.sh")
BASH = shutil.which("bash") or "/bin/bash"
FAILURES = []


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    "))


def read(p):
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read()


def mac_parts():
    """The pieces of build-macos.sh this test runs, as text to source."""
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
            (r"^CAUSE_AWK='\n.*?^\}'$", "CAUSE_AWK"),
            (r"^test_notes\(\) \{\n.*?^\}$", "test_notes()"),
            (r"^NOTES_AWK='\n.*?^\}'$", "NOTES_AWK")):
        m = re.search(rx, text, re.M | re.S)
        if not m:
            raise LookupError("no %s in %s" % (what, MAC))
        out.append(m.group(0))
    # The two steps as the script runs them, with what follows each.
    m = re.search(r'^step "Tests \(ctest\)" run_tests check\n.*?^fi$', text, re.M | re.S)
    if not m:
        raise LookupError("no ctest step with its notes in " + MAC)
    ctest_run = m.group(0)
    m = re.search(r'^    step "Window-size test on the desktop" window_size check\n(    .*\n)*', text, re.M)
    if not m:
        raise LookupError("no window-size step in " + MAC)
    window_run = re.sub(r"^    ", "", m.group(0), flags=re.M)
    # The summary's functions (defined before the steps run, so that a run
    # that stops early still gets its summary), then the script's end.
    m = re.search(r"^# --- summary -+\n.*?^# --- end of summary -+\n", text, re.M | re.S)
    end = re.search(r"^# --- the end -+\n.*\Z", text, re.M | re.S)
    if not m or not end:
        raise LookupError("no summary section, or no end section, in " + MAC)
    return "\n\n".join(out) + "\n", ctest_run, window_run, m.group(0) + end.group(0)


def block(n, total, name, output, passed=True):
    """One test's block of ctest's LastTest.log, as ctest 3.28 writes it."""
    return ("%d/%d Testing: %s\n%d/%d Test: %s\nCommand: \"/b/bin/%s\"\nDirectory: /b/tests\n"
            "\"%s\" start time: Dec 09 21:41 UTC\nOutput:\n"
            "----------------------------------------------------------\n%s<end of output>\n"
            "Test time =   1.00 sec\n----------------------------------------------------------\n"
            "Test %s.\n\"%s\" end time: Dec 09 21:41 UTC\n\"%s\" time elapsed: 00:00:01\n"
            "----------------------------------------------------------\n\n"
            % (n, total, name, n, total, name, name, name, output, "Passed" if passed else "Failed", name, name))


KEYS_QT = ("Keys: the system left the window inactive (on a Mac: Terminal stayed in front), so it was made "
           "active in Qt alone; key presses took the app's usual way through Qt to it")
NOT_ACTIVE = "the window can't be made active here (macOS left Terminal active), so its keys don't reach it"
MEASURING = ("Measuring the picture mpv drew in the window (no screen grab: VP_HDR_GRAB, "
             "or no Screen Recording access on this Mac)")
LONG = "x" * 400
LETTERS = "\u6f22" * 150   # three bytes each: the cut at 300 bytes falls inside one

LAST_TEST_LOG = (
    "Start testing: Dec 09 21:41 UTC\n----------------------------------------------------------\n"
    + block(1, 7, "tst_seek",
            "********* Start testing of TestSeek *********\n"
            "Config: Using QtTest library 6.10.1, Qt 6.10.1 (arm64-little_endian-lp64 shared (dynamic) release build; by Apple LLVM 17.0.0 (clang-1700.0.13.3)), macos 15.5\n"
            "PASS   : TestSeek::initTestCase()\n"
            "QINFO  : TestSeek::heldKeyShowsPicturesThenLandsExactly() " + KEYS_QT + "\n"
            "SKIP   : TestSeek::heldKeyShowsPicturesThenLandsExactly() " + NOT_ACTIVE + "\n"
            "   Loc: [/Users/me/video-player/tests/tst_seek.cpp(655)]\n"
            "SKIP   : TestSeek::singlePressIsExact() " + NOT_ACTIVE + "\n"
            "   Loc: [/Users/me/video-player/tests/tst_seek.cpp(670)]\n"
            "QINFO  : TestSeek::singlePressIsExact() " + KEYS_QT + "\n"
            "SKIP   : TestSeek::timeShowsTheTargetAtOnce() " + NOT_ACTIVE + "\n"
            "   Loc: [/Users/me/video-player/tests/tst_seek.cpp(685)]\n"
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
            "SKIP   : TestHdrColour::longLetters() " + LETTERS + "\n"
            "Totals: 4 passed, 0 failed, 3 skipped, 0 blacklisted, 9000ms\n")
    + block(3, 7, "tst_closing",
            "SKIP   : TestClosing::initTestCase() the stand-in for a slow network drive doesn't work in this build\n"
            "Totals: 0 passed, 0 failed, 1 skipped, 0 blacklisted, 1ms\n")
    + block(4, 7, "local_build_failure_causes",
            "PASS: rules: every kind is used\nSKIP: the Mac script's runs (no bash)\nall cases hold\n")
    + block(5, 7, "tst_player_1of3",
            "FAIL!  : TestPlayer::seekNearTheEnd() Compared values are not the same\n"
            "SKIP   : TestPlayer::pipeOpens() needs a FIFO, a file whose opening waits\n"
            "Totals: 10 passed, 1 failed, 1 skipped, 0 blacklisted, 31000ms\n", passed=False)
    + block(6, 7, "sound_follows_output", "no PulseAudio here: install pulseaudio pulseaudio-utils\n")
    + block(7, 7, "quiet_test",
            "PASS   : TestQuiet::a()\nQINFO  : TestQuiet::a() Measuring nothing twice\n"
            "QINFO  : TestQuiet::b() Measuring nothing twice\n")
    + "SKIP   : TestStray::outside() a line outside every test's output\n"
    "End testing: Dec 09 21:42 UTC\n")

CTEST_OUTPUT = (
    "Test project /b\n"
    "      Start  1: tst_seek\n 1/7 Test  #1: tst_seek .........................   Passed   19.00 sec\n"
    "SKIP   : TestConsole::seenOnlyOnTheScreen() ctest printed this for a failed test\n"
    "86% tests passed, 1 tests failed out of 7\n\nTotal Test time (real) =  95.19 sec\n\n"
    "The following tests did not run:\n"
    "\t  6 - sound_follows_output (Skipped)\n"
    "\t  8 - tst_disabled (Disabled)\n\n"
    "The following tests FAILED:\n\t  5 - tst_player_1of3 (Failed)\nErrors while running CTest\n")

WINDOW_OUTPUT = (
    "********* Start testing of TestWindowSize *********\n"
    "PASS   : TestWindowSize::initTestCase()\n"
    "QINFO  : TestWindowSize::fitKeyFitsToo() " + KEYS_QT + "\n"
    "PASS   : TestWindowSize::fitKeyFitsToo()\n"
    "SKIP   : TestWindowSize::pixelsOnly() no pixels here\n"
    "Totals: 30 passed, 0 failed, 1 skipped, 0 blacklisted, 31000ms\n")

WINDOW_CLEAN = WINDOW_OUTPUT.replace("SKIP   : TestWindowSize::pixelsOnly() no pixels here\n", "")

# Stand-in steps: each writes what its real step leaves behind.
STEPS_SH = r'''
run_tests() {
    rm -f "$BUILD/Testing/Temporary/LastTest.log" "$STATE/ctest-output.txt"
    mkdir -p "$BUILD/Testing/Temporary"
    cp "$FIXTURES/LastTest.log" "$BUILD/Testing/Temporary/LastTest.log"
    cat "$FIXTURES/ctest-output.txt" | tee "$STATE/ctest-output.txt"
    return "${CTEST_RC:-0}"
}
window_size() {
    rm -f "$STATE/window-size-output.txt"
    cat "$FIXTURES/window.txt" | tee "$STATE/window-size-output.txt"
}
build_fn() { echo "error: the build failed (stand-in)"; return "${BUILD_RC:-0}"; }
'''


def write_tool(folder, name, body):
    p = os.path.join(folder, name)
    with open(p, "w") as f:
        f.write("#!/bin/bash\n" + body)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def sh_quote(s):
    return "'" + s.replace("'", "'\"'\"'") + "'"


def run(tmp, parts, window_text=WINDOW_OUTPUT, ctest_rc=0, blocked=False, awk=None, compat=None, old_log=False):
    work = tempfile.mkdtemp(prefix="mac-", dir=tmp)
    dirs = {k: os.path.join(work, k) for k in ("bin", "home", "state", "dist", "build", "fixtures")}
    for d in dirs.values():
        os.makedirs(d)
    write_tool(dirs["bin"], "sw_vers", "echo 15.5\n")
    write_tool(dirs["bin"], "sysctl", '[[ $2 == machdep.cpu.brand_string ]] && echo "Apple M2"; exit 0\n')
    write_tool(dirs["bin"], "uname", '[[ $1 == -m ]] && echo arm64 || echo Darwin\n')
    if awk:
        write_tool(dirs["bin"], "awk", 'exec %s "$@"\n' % awk)
    for name, text in (("LastTest.log", LAST_TEST_LOG), ("ctest-output.txt", CTEST_OUTPUT), ("window.txt", window_text)):
        with open(os.path.join(dirs["fixtures"], name), "w", encoding="utf-8") as f:
            f.write(text)
    if old_log:   # an earlier run's log and output, left in place
        os.makedirs(os.path.join(dirs["build"], "Testing", "Temporary"))
        shutil.copy(os.path.join(dirs["fixtures"], "LastTest.log"),
                    os.path.join(dirs["build"], "Testing", "Temporary", "LastTest.log"))
        shutil.copy(os.path.join(dirs["fixtures"], "ctest-output.txt"), os.path.join(dirs["state"], "ctest-output.txt"))
        shutil.copy(os.path.join(dirs["fixtures"], "window.txt"), os.path.join(dirs["state"], "window-size-output.txt"))
    lib, ctest_run, window_run, summary = parts
    head = "\n".join([
        "set -uo pipefail",
        "ROOT=%s" % sh_quote(REPO),
        "SRC=\"$ROOT\"",
        "BRANCH=''",
        "STATE=%s" % sh_quote(dirs["state"]),
        "DIST=%s" % sh_quote(dirs["dist"]),
        "BUILD=%s" % sh_quote(dirs["build"]),
        "FIXTURES=%s" % sh_quote(dirs["fixtures"]),
        "LOG=\"$DIST/local-build-log.txt\"",
        "C_CYAN='' C_GREEN='' C_RED='' C_YELLOW='' C_OFF=''",
    ]) + "\n"
    body = 'step "Build" build_fn\n' + ctest_run + "\n" + window_run + "\n" + 'step "After" build_fn check\n'
    script = os.path.join(work, "harness.sh")
    with open(script, "w") as f:
        f.write(head + lib + STEPS_SH + body + summary)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VP_", "BASH_COMPAT"))}
    env.update(PATH=dirs["bin"] + os.pathsep + env.get("PATH", "/usr/bin:/bin"), HOME=dirs["home"], LC_ALL="C",
               CTEST_RC=str(ctest_rc), BUILD_RC="1" if blocked else "0")
    if compat:
        env["BASH_COMPAT"] = compat
    r = subprocess.run([BASH, script], cwd=work, env=env, capture_output=True, text=True, errors="replace", timeout=50)
    p = os.path.join(dirs["dist"], "local-build-summary.txt")
    text = read(p) if os.path.exists(p) else ""
    detail = "exit %d\n--- summary\n%s--- output (end)\n%s%s" % (r.returncode, text, r.stdout[-3000:], r.stderr[-2000:])
    return r, text, detail


def lines_under(text, step):
    """The lines indented under a step's line in the summary file."""
    out, inside = [], False
    for line in text.splitlines():
        if line.startswith("    "):
            if inside:
                out.append(line[4:])
            continue
        inside = re.match(r"^%s\s{2,}\S" % re.escape(step), line) is not None
    return out


# The window-size test's runs at Linux's display scalings, which -E '^tst_window'
# also leaves out and ctest doesn't list.
SCALED = ("not tested: tst_window_size_at_1.25x, 1.5x, 1.75x, 2x: the whole test (left out on a Mac: they set "
          "Qt's scaling and read the screen's pixels; Linux CI runs them, and the window-size step runs the test "
          "at this Mac's own scaling)")


def check_full(label, r, text, detail, ctest_failed=False):
    expect("%s: the summary was written" % label, text.startswith("Video Player local build: "), detail)
    top = text.splitlines()[1] if text.count("\n") >= 1 else ""
    expect("%s: the second line says some tests did not run" % label,
           top.startswith("Some tests did not run on this Mac") and "not tested, not passed" in top, detail)
    t = lines_under(text, "Tests (ctest)")
    want = [
        "not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; Linux CI runs it)",
        SCALED,
        "not tested: tst_seek: heldKeyShowsPicturesThenLandsExactly, singlePressIsExact, timeShowsTheTargetAtOnce ("
        + NOT_ACTIVE + ")",
        "not tested: tst_hdr_colour: naturalColourFromFileToFile (2 rows) (mpv keeps the first file's colours)",
        "not tested: tst_closing: the whole test (the stand-in for a slow network drive doesn't work in this build)",
        "not tested: local_build_failure_causes: a part (the Mac script's runs (no bash))",
        "not tested: tst_player_1of3: pipeOpens (needs a FIFO, a file whose opening waits)",
        "not tested: sound_follows_output: the whole test, skipped by ctest "
        "(no PulseAudio here: install pulseaudio pulseaudio-utils)",
        "not tested: tst_disabled: the whole test, disabled by ctest (no reason given)",
        "note: tst_seek: " + KEYS_QT,
        "note: tst_hdr_colour: " + MEASURING,
        "note: quiet_test: Measuring nothing twice",
    ]
    for w in want:
        expect("%s: ctest step has: %s" % (label, w[:90]), w in t, "\n".join(t) + "\n" + detail)
    longl = [x for x in t if "longReason" in x]
    expect("%s: a long line is cut to 300 characters" % label,
           len(longl) == 1 and len(longl[0]) == 300 and longl[0].endswith("..."), "\n".join(longl))
    lettersl = [x for x in t if "longLetters" in x]
    expect("%s: a long line of letters is cut before a letter, not inside one" % label,
           lettersl == ["not tested: tst_hdr_colour: longLetters (" + "\u6f22" * 85 + "..."], "\n".join(lettersl))
    expect("%s: the ctest step has those lines and no others" % label,
           len(t) == len(want) + 2 + (1 if ctest_failed else 0), "\n".join(t))
    expect("%s: nothing from outside a test's output, nor a FAIL! line" % label,
           not any(("TestStray" in x or "TestConsole" in x or "seenOnly" in x or "outside" in x
                    or "seekNearTheEnd" in x) for x in t), "\n".join(t))
    w = lines_under(text, "Window-size test on the desktop")
    expect("%s: window-size step: its skip and its keys" % label,
           w == ["not tested: tst_window_size: pixelsOnly (no pixels here)", "note: tst_window_size: " + KEYS_QT],
           "\n".join(w) + "\n" + detail)
    expect("%s: no lines under other steps" % label,
           not lines_under(text, "Build") and not lines_under(text, "After"), detail)
    expect("%s: the screen shows them too, and says they weren't passes" % label,
           "    not tested: tst_seek: heldKeyShows" in r.stdout and "      note: tst_window_size: Keys:" in r.stdout
           and "were not tested, not passed" in r.stdout.split("=== Summary")[-1], r.stdout[-3000:])


def main():
    try:
        parts = mac_parts()
    except LookupError as e:
        expect("the script's parts are where this test looks", False, str(e))
        return 1
    if os.name == "nt" or not os.path.exists(BASH):
        print("SKIP: the Mac script's runs (%s)" % ("Windows" if os.name == "nt" else "no bash"))
        return 0
    tmp = tempfile.mkdtemp(prefix="not-tested-")
    try:
        r, text, d = run(tmp, parts)
        check_full("bash", r, text, d)
        expect("bash: the run passes (skips don't fail it)", r.returncode == 0
               and text.startswith("Video Player local build: PASS"), d)

        r, text, d = run(tmp, parts, ctest_rc=8)
        expect("ctest failed: the step is FAIL with its why: lines", re.search(r"^Tests \(ctest\)\s+FAIL$", text, re.M)
               is not None and "    why: " in text, d)
        check_full("ctest failed", r, text, d, ctest_failed=True)

        r, text, d = run(tmp, parts, window_text=WINDOW_CLEAN)
        w = lines_under(text, "Window-size test on the desktop")
        expect("nothing skipped in a test: only its note", w == ["note: tst_window_size: " + KEYS_QT], "\n".join(w))

        r, text, d = run(tmp, parts, blocked=True, old_log=True)
        expect("blocked: the two steps are NOT RUN, with no lines, though an old log is there",
               re.search(r"^Tests \(ctest\)\s+NOT RUN$", text, re.M) is not None
               and not lines_under(text, "Tests (ctest)") and not lines_under(text, "Window-size test on the desktop")
               and "not tested" not in text, d)

        # Nothing skipped anywhere but tst_window and the scaled window-size
        # runs, which a Mac never runs:
        # the top line still says so.
        global LAST_TEST_LOG, CTEST_OUTPUT
        saved = LAST_TEST_LOG, CTEST_OUTPUT
        LAST_TEST_LOG = re.sub(r"^SKIP.*\n", "", LAST_TEST_LOG, flags=re.M)
        CTEST_OUTPUT = CTEST_OUTPUT.split("The following tests did not run:")[0]
        r, text, d = run(tmp, parts, window_text=WINDOW_CLEAN)
        t = lines_under(text, "Tests (ctest)")
        expect("no skips: only tst_window and the notes", [x for x in t if x.startswith("not tested:")]
               == ["not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; "
                   "Linux CI runs it)", SCALED], "\n".join(t))
        LAST_TEST_LOG, CTEST_OUTPUT = saved

        r, text, d = run(tmp, parts, compat="3.2")
        check_full("BASH_COMPAT=3.2", r, text, d)
        awks = [("mawk", "mawk"), ("gawk --posix", "gawk"), ("busybox awk", "busybox"),
                ("original-awk", "original-awk")]
        found = [(cmd, shutil.which(exe)) for cmd, exe in awks]
        for cmd, path in found:
            if not path:
                print("(%s isn't here: not run with it)" % cmd)
                continue
            r, text, d = run(tmp, parts, awk=path + cmd[len(cmd.split()[0]):])
            check_full(cmd, r, text, d)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
