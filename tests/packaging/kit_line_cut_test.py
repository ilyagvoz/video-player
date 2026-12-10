#!/usr/bin/env python3
"""The PC check kit's script never cuts a summary line inside a letter (run by ctest).

The ready-made PC check (check-windows-installer.ps1, kept outside this
repository with the kit's other files) shortens long lines of its summary:
the "not tested:" and "note:" lines (300 characters), the "its log:" line
(160), and a failed window-size or keep-awake test's "first failure:" line
(200) with its Actual and Expected values (100 each). The owner pastes that
summary back from their PC. .NET holds text as UTF-16 units, where a letter
outside the BMP (an emoji, a rare letter in a file or user name) takes two,
a surrogate pair: a cut by units alone can keep the first half and drop the
second, and the summary then shows a broken character.

The kit's script cuts with Limit-CauseLine, the same function as
scripts/local/build-windows.ps1 (pull request #177), which steps back one
unit where a cut would split a pair. No PowerShell runs here, so this test
runs the script's cuts in a twin, statement by statement:
  - every line of the kit's script that cuts a line ("Substring(0, ..." or a
    call of Limit-CauseLine) must be one that KIT_CUTS below knows, and the
    twin runs it as .NET would on UTF-16 units; the old plain cuts are known
    too, so a script that still has one fails on what it prints (a broken
    character), not only on a line the twin doesn't know;
  - its Limit-CauseLine must be build-windows.ps1's, line for line, and each
    of that function's statements one that failure_causes_test.py's twin
    runs (the same twin runs it here);
  - the script stays plain ASCII (Windows PowerShell 5.1 reads a file with
    no byte-order mark in the PC's code page).
Each cut is run with a line of emoji and letters at every length from 1 to
twice its limit: none may print half a letter or more than its limit.

Without --kit (ctest, where the kit's script isn't), it checks the twin
itself: build-windows.ps1's Limit-CauseLine run through it keeps every
letter whole, and a made-up script with each of the kit's four old plain
cuts fails while the same script with the fixed lines passes. With --kit it
checks the kit's own script: before a kit is built, run

    python3 -I tests/packaging/kit_line_cut_test.py --kit <check-windows-installer.ps1 or a kit zip>

Usage: kit_line_cut_test.py [--kit <.ps1 or .zip>]...   (exit 0 when every case holds)
"""

import argparse
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
KIT_MEMBER = "VideoPlayer-windows-check/check-windows-installer.ps1"
LIMIT_HEAD = "function Limit-CauseLine([string]$s, [int]$limit = 200) {"

sys.path.insert(0, HERE)
from failure_causes_test import PC_STATEMENTS, utf16, from_utf16  # noqa: E402

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("     | " + detail.rstrip("\n").replace("\n", "\n     | "))


def plain_cut(units, limit):
    """A cut by UTF-16 units alone: the kit's old lines."""
    return units if len(units) <= limit else units[:limit - 3] + utf16("...")


# Each line of the kit's script that cuts a line: (the variable it cuts, its
# limit, whether it uses Limit-CauseLine). The old plain cuts are here too.
KIT_CUTS = {
    # Get-TestNotes: each "not tested:" and "note:" line
    "return @(foreach ($l in $out) { if ($l.Length -gt 300) { $l.Substring(0, 297) + '...' } else { $l } })":
        ("a not-tested or note line", 300, False),
    "return @(foreach ($l in $out) { Limit-CauseLine $l 300 })":
        ("a not-tested or note line", 300, True),
    # Last-ErrorLine: the play steps' "its log:" line
    "if ($best.Length -gt 160) { $best = $best.Substring(0, 157) + '...' }":
        ("the its-log line", 160, False),
    "$best = Limit-CauseLine $best 160":
        ("the its-log line", 160, True),
    # the window-size and keep-awake steps: the first FAIL! line ...
    "if ($f.Length -gt 200) { $f = $f.Substring(0, 197) + '...' }":
        ("a first-failure line", 200, False),
    "$f = Limit-CauseLine $f 200":
        ("a first-failure line", 200, True),
    # ... and each Actual/Expected value under it
    "if ($v.Length -gt 100) { $v = $v.Substring(0, 97) + '...' }":
        ("an Actual or Expected value", 100, False),
    "$v = Limit-CauseLine $v 100":
        ("an Actual or Expected value", 100, True),
}


# Lines that cut text right before an ASCII character that they found in it:
# such a cut ends where a whole letter ends (a low surrogate is never followed
# by half of anything, and '(' is no half), so it can't split a pair.
SAFE_CUTS = {
    # Get-TestNotes: a SKIP line's test function name, up to its "("
    "$fn = if ($rest.IndexOf('(') -ge 0) { $rest.Substring(0, $rest.IndexOf('(')) } else { $rest }",
}


def limit_body(text):
    """Limit-CauseLine's statements in this script, or None if it has none."""
    m = re.search(r"^function Limit-CauseLine\(.*?^\}$", text, re.M | re.S)
    if not m:
        return None
    lines = [ln.strip() for ln in m.group(0).splitlines()]
    lines = [ln for ln in lines if ln and not ln.startswith("#")]
    if len(lines) < 3 or lines[0] != LIMIT_HEAD or lines[-1] != "}":
        return None
    return lines[1:-1]


def run_limit(body, units, limit):
    v = {"s": units, "limit": limit}
    for ln in body:
        r = PC_STATEMENTS[ln](v)
        if isinstance(r, list):
            return r
    raise AssertionError("Limit-CauseLine returned nothing")


def mixed(n):
    """n letters, every third one an emoji (two UTF-16 units)."""
    return "".join("\U0001F3AC" if i % 3 == 0 else "e" for i in range(n))


def bad_cuts(cut, limit):
    """Lengths (in UTF-16 units) at which the cut breaks a letter or runs long."""
    bad = []
    for shift in (0, 1, 2):  # the emoji falls on each side of the cut
        s = utf16("x" * shift + mixed(limit * 2))
        for n in range(1, len(s) + 1):
            units = s[:n]
            if from_utf16(units) is None:
                continue  # the input itself must be whole text
            out = cut(units, limit)
            if from_utf16(out) is None or len(out) > limit:
                bad.append(n)
    return bad


def check_script(label, text, must_pass=True):
    """Every case on one script's text. Returns the names that failed."""
    before = len(FAILURES)
    pre = label + ": "
    try:
        text.encode("ascii")
        expect(pre + "plain ASCII", True)
    except UnicodeEncodeError as e:
        expect(pre + "plain ASCII", False, str(e))
    text = text.replace("\r\n", "\n")
    # Limit-CauseLine's own Substring is checked below, as the function.
    rest = re.sub(r"^function Limit-CauseLine\(.*?^\}$", "", text, flags=re.M | re.S)
    cut_lines = [ln.strip() for ln in rest.splitlines()
                 if not ln.strip().startswith("#")
                 and ("Substring(0," in ln or re.search(r"Limit-CauseLine \$", ln))]
    cut_lines = [ln for ln in cut_lines if ln not in SAFE_CUTS]
    unknown = [ln for ln in cut_lines if ln not in KIT_CUTS]
    expect(pre + "every line that cuts a line is one that the twin here runs",
           bool(cut_lines) and not unknown, "\n".join(unknown) or "(no line that cuts a line found)")
    uses = any(KIT_CUTS[ln][2] for ln in cut_lines if ln in KIT_CUTS)
    body = limit_body(text)
    pc_body = limit_body(open(PC, encoding="utf-8").read())
    if uses or body is not None:
        expect(pre + "has Limit-CauseLine, the same as build-windows.ps1's, line for line",
               body is not None and body == pc_body,
               "kit: %r\nbuild-windows.ps1: %r" % (body, pc_body))
        expect(pre + "every line of its Limit-CauseLine is one that the twin runs",
               body is not None and all(ln in PC_STATEMENTS for ln in body),
               "\n".join(ln for ln in (body or []) if ln not in PC_STATEMENTS))
    for ln in cut_lines:
        if ln not in KIT_CUTS:
            continue
        what, limit, whole = KIT_CUTS[ln]
        if whole:
            if body is None or not all(x in PC_STATEMENTS for x in body):
                continue
            cut = lambda u, lim, b=body: run_limit(b, u, lim)  # noqa: E731
        else:
            cut = plain_cut
        bad = bad_cuts(cut, limit)
        expect(pre + "%s (cut at %d) never splits a letter or runs long" % (what, limit),
               not bad, "%d lengths, e.g. %s; e.g. %r" % (len(bad), bad[:6], ln))
    # The cases a person sees: an emoji or a rare letter right across each cut.
    for ln in cut_lines:
        if ln not in KIT_CUTS:
            continue
        what, limit, whole = KIT_CUTS[ln]
        if whole and (body is None or not all(x in PC_STATEMENTS for x in body)):
            continue
        cut = (lambda u, lim, b=body: run_limit(b, u, lim)) if whole else plain_cut
        for letter, name in (("\U0001F3AC", "an emoji"), ("\U00020BB7", "a rare letter in a user name")):
            s = "a" * (limit - 4) + letter + "b" * 20
            out = from_utf16(cut(utf16(s), limit))
            want = "a" * (limit - 4) + "..."
            expect(pre + "%s: %s across the cut is left out whole" % (what, name),
                   out == want, "got %r" % (out[-12:] if out else out,))
    return len(FAILURES) - before


def read_kit(path):
    if path.lower().endswith(".zip"):
        with zipfile.ZipFile(path) as z:
            names = [n for n in z.namelist() if n.endswith("/check-windows-installer.ps1") or n == KIT_MEMBER]
            if not names:
                raise SystemExit("FAIL %s: no check-windows-installer.ps1 in it" % path)
            data = z.read(names[0])
    else:
        with open(path, "rb") as f:
            data = f.read()
    return data.decode("utf-8", errors="replace")


# A made-up script with the kit's six cuts, in their old and fixed forms.
OLD_LINES = [ln for ln, (_, _, whole) in KIT_CUTS.items() if not whole]
NEW_LINES = [ln for ln, (_, _, whole) in KIT_CUTS.items() if whole]


def made_up(lines, with_function):
    fn = ""
    if with_function:
        m = re.search(r"^function Limit-CauseLine\(.*?^\}$", open(PC, encoding="utf-8").read(), re.M | re.S)
        fn = m.group(0) + "\n"
    return fn + "".join("    " + ln + "\n" for ln in lines)


def self_check():
    # build-windows.ps1's own function, run through the twin.
    body = limit_body(open(PC, encoding="utf-8").read())
    expect("build-windows.ps1 has Limit-CauseLine, and the twin runs each of its lines",
           body is not None and all(ln in PC_STATEMENTS for ln in body))
    if body is None:
        return
    for limit in (100, 160, 200, 300):
        bad = bad_cuts(lambda u, lim: run_limit(body, u, lim), limit)
        expect("build-windows.ps1's Limit-CauseLine at %d never splits a letter or runs long" % limit,
               not bad, "lengths %s" % bad[:6])
    # The test bites: the old plain cuts fail, the fixed lines pass.
    saved = list(FAILURES)
    print("-- a made-up script with the kit's old plain cuts (each must FAIL):")
    n_old = check_script("old cuts", made_up(OLD_LINES, False))
    del FAILURES[len(saved):]
    expect("the old plain cuts fail here (the test would catch today's kit script)", n_old >= len(OLD_LINES),
           "%d cases failed, want at least %d" % (n_old, len(OLD_LINES)))
    print("-- a made-up script with the fixed lines:")
    check_script("fixed cuts", made_up(NEW_LINES, True))
    print("-- the fixed lines without the function:")
    saved = list(FAILURES)
    n_missing = check_script("no function", made_up(NEW_LINES, False))
    del FAILURES[len(saved):]
    expect("a script that calls Limit-CauseLine but lacks it fails here", n_missing >= 1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--kit", action="append", default=[],
                    help="the kit's check-windows-installer.ps1, or a kit zip (more than once for several)")
    args = ap.parse_args()
    self_check()
    for k in args.kit:
        check_script(os.path.basename(k), read_kit(k))
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nevery case holds")
    return 0


if __name__ == "__main__":
    sys.exit(main())
