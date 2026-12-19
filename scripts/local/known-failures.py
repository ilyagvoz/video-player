#!/usr/bin/env python3
"""Whether a ctest run on the owner's PC or Mac failed only where the code fails there without any change too.

scripts/local/build-windows.ps1 runs this with its own Python when its ctest
step fails, so that the failures listed in tests/known-failures-windows.txt
(they fail on the owner's PC without any change: see that file) don't stop
the build before the installer, as scripts/local/test.ps1 doesn't count them
either. scripts/local/build-macos.sh does the same with
tests/known-failures-macos.txt, so that they don't fail the Mac's verdict.
Every other failure still counts.

A test that ctest says failed is "known" only when all of these hold:
  - ctest says "Failed" (not a timeout, a crash or an exception);
  - its output in LastTest.log has QtTest's "Totals:" line (it ran to its end)
    and at least one "FAIL!" or "XPASS" line;
  - each function on those lines is listed for that program in the known list
    ("<program> <function>"; a share "tst_player_3of10" is the program
    tst_player).
Anything else, a Python test's failure included, is new; and so is the run
when ctest's "N tests failed" count differs from the rows read, or a FAIL!
line's function can't be read.

Usage:
  known-failures.py [--out FILE] KNOWN_LIST LASTTEST_LOG CTEST_OUTPUT
      LASTTEST_LOG is ctest's own Testing/Temporary/LastTest.log; CTEST_OUTPUT
      what ctest printed, for its "The following tests FAILED:" list.

Prints one line for each failure:
  known: <program> <function>
  new: <program> <function>     or     new: <test> (<why>)
With --out the lines go to FILE, in UTF-8. Exit code: 0 every failure is
known; 1 a new one; 2 no failed test could be found in CTEST_OUTPUT (nothing
here to go by, so the step's own failure stands).
"""

import re
import sys

TEST_LINE = re.compile(r"^[0-9]+/[0-9]+ Test: ")
# A row of ctest's "The following tests FAILED:" list. Its reason is any
# text in the last brackets: "Failed", "Timeout", "SEGFAULT", "Not Run", and
# on Windows "Exit code 0xc0000409" (a crash ctest has no name for).
FAILED_ROW = re.compile(r"^[ \t]+[0-9]+ - (.+) \(([^()]*)\)[ \t\r]*$")
COUNT_LINE = re.compile(r"^[0-9]+% tests passed, ([0-9]+) tests? failed out of [0-9]+")
FAIL_START = re.compile(r"^(FAIL!|XPASS) *:")
# The function is the last name before "(": a class in a namespace too.
FAIL_LINE = re.compile(r"^(FAIL!|XPASS) *: [^ (]+::([A-Za-z_][A-Za-z_0-9]*)\(")
SHARD = re.compile(r"_[0-9]+of[0-9]+$")


def lines_of(path):
    try:
        with open(path, "rb") as f:
            text = f.read().decode("utf-8", errors="replace")
    except OSError:
        return []
    if text.startswith("\ufeff"):   # Windows PowerShell 5.1's UTF-8 files start with one
        text = text[1:]
    return [l.rstrip("\r") for l in text.split("\n")]


def known_list(path):
    known = set()
    for line in lines_of(path):
        m = re.match(r"^(tst_\w+) (\w+)", line)
        if m:
            known.add((m.group(1), m.group(2)))
    return known


def failed_tests(ctest_output):
    """ctest's "The following tests FAILED:" rows, [(test, why)], and the
    count of failed tests that ctest's summary line gives (None if none)."""
    rows, inlist, count = [], False, None
    for line in lines_of(ctest_output):
        m = COUNT_LINE.match(line)
        if m:
            count = int(m.group(1))
        if line.startswith("The following tests FAILED:"):
            inlist = True
            continue
        if inlist:
            m = FAILED_ROW.match(line)
            if not m:
                inlist = False
                continue
            rows.append((m.group(1), m.group(2)))
    return rows, count


def outputs(last_test_log):
    """Each test's output in LastTest.log: {test: [lines]}."""
    out, cur, inout = {}, None, False
    for line in lines_of(last_test_log):
        if TEST_LINE.match(line):
            cur = TEST_LINE.sub("", line, count=1).strip()
            out[cur] = []
            inout = False
        elif line.startswith("Output:"):
            inout = True
        elif line.startswith("<end of output>"):
            inout = False
        elif inout and cur is not None:
            out[cur].append(line)
    return out


def verdict(known, failed, out):
    lines, new = [], False
    for test, why in failed:
        program = SHARD.sub("", test)
        text = out.get(test, [])
        fns, unread = [], False
        for line in text:
            if not FAIL_START.match(line):
                continue
            m = FAIL_LINE.match(line)
            if not m:
                unread = True   # a FAIL! line whose function can't be read: it counts
            elif m.group(2) not in fns:
                fns.append(m.group(2))
        ended = any(line.startswith("Totals:") for line in text)
        if unread:
            lines.append("new: %s (a failure whose function can't be read)" % test)
            new = True
        if why != "Failed" or not ended or not fns:
            what = why if why != "Failed" else ("no QtTest failure in its output" if ended else "ended early")
            lines.append("new: %s (%s)" % (test, what))
            new = True
            continue
        for fn in fns:
            if (program, fn) in known:
                lines.append("known: %s %s" % (program, fn))
            else:
                lines.append("new: %s %s" % (program, fn))
                new = True
    return lines, new


def main(argv):
    out_file = None
    if len(argv) >= 2 and argv[0] == "--out":
        out_file, argv = argv[1], argv[2:]
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    known_path, last_test_log, ctest_output = argv
    failed, count = failed_tests(ctest_output)
    if not failed:
        lines, code = [], 2
    else:
        lines, new = verdict(known_list(known_path), failed, outputs(last_test_log))
        # A row that couldn't be read leaves the list short of ctest's count.
        if count != len(failed):
            lines.append("new: %s failed test(s) by ctest's count, %d listed"
                         % ("an unknown number of" if count is None else count, len(failed)))
            new = True
        code = 1 if new else 0
    text = "".join(l + "\n" for l in lines)
    if out_file:
        with open(out_file, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
