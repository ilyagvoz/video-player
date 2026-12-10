#!/usr/bin/env python3
"""The "not tested:" and "note:" lines of a local build summary (the PC's).

scripts/local/build-windows.ps1 runs this with its own Python after a test
step, so that a test that didn't run on the owner's PC reads "not tested"
in the summary, never as a pass. It prints the same lines as the awk program
(NOTES_AWK) in scripts/local/build-macos.sh, for the same input, so both
summaries read alike:

  not tested: <test>: <part>, <part> (<why>)
      one line per test and reason: QtTest's "SKIP   :" lines (a skip in
      initTestCase means the whole test), a Python test's "SKIP:" lines,
      and the tests ctest itself didn't run (Skipped, Disabled), with the
      test's last output line as the reason (never a row of dashes);
  note: <test>: <line>
      how a test measured or pressed keys: its "Measuring ..." and
      "Keys: ..." QINFO lines, once each.

Usage:
  test-notes.py [--out FILE] LASTTEST_LOG CTEST_OUTPUT
      LASTTEST_LOG is ctest's own Testing/Temporary/LastTest.log, which keeps
      every test's whole output, a passed one's too; each block names its
      test ("3/45 Test: tst_seek"). ctest writes "Test Passed." in it for a
      skipped or disabled test too, so those are read from CTEST_OUTPUT,
      what ctest printed, from its "The following tests did not run:" list.
  test-notes.py --name TEST [--out FILE] OUTPUT
      OUTPUT is one test program's own output.
A file that isn't there is left out. With --out the lines go to FILE, in
UTF-8 (Windows PowerShell 5.1 would read printed text in the console's code
page). Each line is cut to 300 characters. Exit code 0, also with no lines.
"""

import re
import sys

TEST_LINE = re.compile(r"^[0-9]+/[0-9]+ Test: ")
NOT_RUN_ROW = re.compile(r"^[ \t]+[0-9]+ - .* \([A-Za-z ]+\)[ \t\r]*$")
QT_LINE = re.compile(r"^(SKIP|QINFO) *: [^ ]+::[^ (]+\(")


def cut(s):
    return s[:297] + "..." if len(s) > 300 else s


def tidy(s):
    s = s.replace("\r", "")
    s = re.sub(r"[ \t]+", " ", s)
    if s.startswith(" "):
        s = s[1:]
    if s.endswith(" "):
        s = s[:-1]
    return s


def records(path):
    """A file's lines as awk reads them: split at \\n only, \\r kept."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError:
        return []
    text = data.decode("utf-8", errors="replace")
    if text.startswith("\ufeff"):   # Windows PowerShell 5.1's UTF-8 files start with one
        text = text[1:]
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    return lines


def notes(paths, name=""):
    order, tests, whys, seq, rows = [], {}, {}, {}, {}
    noted, note_lines = set(), []
    lastline = {}

    def skipped(test, part, why):
        if why == "":
            why = "no reason given"
        k = (test, why)
        if k not in tests:
            order.append(k)
            tests[k], whys[k], seq[k] = test, why, []
        if (k, part) in rows:
            rows[(k, part)] += 1
            return
        rows[(k, part)] = 1
        seq[k].append(part)

    def note(test, line):
        if (test, line) in noted:
            return
        noted.add((test, line))
        note_lines.append("note: " + test + ": " + line)

    cur, inout, notrun = name, False, False
    for path in paths:
        for line in records(path):
            if name == "" and TEST_LINE.match(line):
                cur = tidy(TEST_LINE.sub("", line, count=1))
                inout = False
                continue
            if name == "" and line.startswith("Output:"):
                inout = True
                continue
            if name == "" and line.startswith("<end of output>"):
                inout = False
                continue
            if name == "" and line.startswith("The following tests did not run:"):
                notrun = True
                continue
            if notrun:
                if not NOT_RUN_ROW.match(line):
                    notrun = False
                    continue
                t = re.sub(r"^[0-9]+ - ", "", tidy(line), count=1)
                how = re.sub(r"^.* \(", "", t, count=1)
                how = re.sub(r"\)$", "", how, count=1)
                t = re.sub(r" \([A-Za-z ]+\)$", "", t, count=1)
                skipped(t, "the whole test, " + how.lower() + " by ctest", lastline.get(t, ""))
                continue
            s = tidy(line)
            if s == "" or cur == "":
                continue
            if name == "" and not inout:
                continue
            # A test's last line is the reason ctest skipped it: not the row
            # of dashes that LastTest.log puts right under "Output:".
            if s != "<end of output>" and not re.match(r"^-+$", s):
                lastline[cur] = s
            if s.startswith("SKIP: "):
                skipped(cur, "a part", s[len("SKIP: "):])
                continue
            if QT_LINE.match(s):
                kind = re.sub(r" *:.*", "", s, count=1)
                rest = re.sub(r"^[A-Z]+ *: [^ ]+::", "", s, count=1)
                fn = re.sub(r"\(.*", "", rest, count=1)
                i = rest.find(") ")
                msg = rest[i + 2:] if i >= 0 else ""
                if kind == "SKIP":
                    skipped(cur, "the whole test" if fn == "initTestCase" else fn, msg)
                elif msg.startswith("Measuring ") or msg.startswith("Keys: "):
                    note(cur, msg)

    out = []
    for k in order:
        parts = []
        for p in seq[k]:
            r = rows[(k, p)]
            parts.append(p + (" (%d rows)" % r if r > 1 else ""))
        out.append(cut("not tested: " + tests[k] + ": " + ", ".join(parts) + " (" + whys[k] + ")"))
    out.extend(cut(n) for n in note_lines)
    return out


def main(argv):
    name, out, files = "", None, []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--name" and i + 1 < len(argv):
            name = argv[i + 1]
            i += 2
        elif a == "--out" and i + 1 < len(argv):
            out = argv[i + 1]
            i += 2
        else:
            files.append(a)
            i += 1
    lines = notes(files, name)
    text = "".join(l + "\n" for l in lines)
    if out:
        with open(out, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
