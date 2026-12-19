#!/usr/bin/env python3
"""The PC build keeps the installed player unless the answer is yes (run by ctest).

scripts/local/build-windows.ps1 asks, when Video Player is installed on the
PC already, whether its smoke test may install the new build over it. Only
"y" or "yes" may replace it; anything else, and no answer at all, keeps the
installed copy and skips the smoke test. On the PC's 0.5.0 check, run from a
shell that gives the script no input (Claude Code's), Windows PowerShell
5.1's Read-Host gave an empty result, not '', and the script's -notmatch on
that gave nothing: no answer replaced the installed copy.

This test cuts the question out of the script (from its Get-InstalledPlayer
call to the end of its if block) and runs it under PowerShell: pwsh where it
is (GitHub's Linux machines have it), else Windows PowerShell on Windows (the
version the PC runs the script with). Read-Host is a stand-in that gives an
empty result (what 5.1's gave with no input, as the PC's reply found with
those lines alone), $null, an error, Enter alone, "n", "no", "y", " Y " and
"yes". Only the last three may replace the installed copy. The real
Read-Host is not run: what it does with no input differs by version and
host, and a wait for input would hold the PC's build. Without PowerShell it
says SKIP (exit 77), and on CI, where pwsh is expected, it fails.

Usage: pc_replace_question_test.py   (exit 0 when every case holds)
"""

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

HARNESS_HEAD = r"""
param([string]$Case)
$ErrorActionPreference = 'Stop'
$Install = $false
function Get-InstalledPlayer { return 'D:\Video Player' }
function Read-Host {
    switch -Regex ($Case) {
        '^nothing$' { return , @() }
        '^null$' { return $null }
        '^throws$' { throw 'no console' }
        '^say:' { return $Case.Substring(4) }
    }
}
"""

HARNESS_TAIL = r"""
Write-Output ("KEEP=" + $script:KeepInstalled)
"""

# Case, what it stands for, whether the installed copy must stay.
CASES = [
    ("nothing", "an empty result, as Windows PowerShell 5.1's Read-Host with no input", True),
    ("null", "$null", True),
    ("throws", "Read-Host fails", True),
    ("say:", "Enter alone", True),
    ("say:n", "n", True),
    ("say:no", "no", True),
    ("say:y", "y", False),
    ("say: Y ", "Y with spaces", False),
    ("say:yes", "yes", False),
]


def expect(name, ok, detail=""):
    print("%s: %s" % ("PASS" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("    " + detail.replace("\n", "\n    ")[-2000:])


def question(text):
    """The script's question, from its Get-InstalledPlayer call to the end of its if block."""
    m = re.search(r"^\$script:PreviousDir = Get-InstalledPlayer.*?^if \(\$script:PreviousDir -and -not \$Install\) \{\n.*?^\}$",
                  text, re.M | re.S)
    return m.group(0) if m else None


def main():
    shell = shutil.which("pwsh")
    if not shell and os.name == "nt":
        shell = shutil.which("powershell")
    if not shell:
        if os.environ.get("CI") == "true":
            expect("PowerShell is here, to run the PC script's question", False, "no pwsh on this CI machine")
            return 1
        print("SKIP: no PowerShell here (GitHub's Linux machines have pwsh)")
        return 77
    with open(PC, encoding="utf-8") as f:
        text = f.read().replace("\r\n", "\n")
    block = question(text)
    expect("the script asks before its smoke test replaces the installed copy", block is not None and "Read-Host" in block)
    if block is None:
        return 1
    tmp = tempfile.mkdtemp(prefix="pc-replace-")
    try:
        harness = os.path.join(tmp, "harness.ps1")
        with open(harness, "w", encoding="ascii", newline="\r\n") as f:
            f.write(HARNESS_HEAD + block + "\n" + HARNESS_TAIL)
        cmd = [shell, "-NoProfile"]
        if os.path.basename(shell).lower().startswith("powershell"):
            cmd += ["-ExecutionPolicy", "Bypass"]   # this process only: Windows PowerShell runs no script file by default
        for case, what, keep in CASES:
            try:
                r = subprocess.run(cmd + ["-File", harness, "-Case", case], stdin=subprocess.DEVNULL,
                                   capture_output=True, timeout=30)
                out = (r.stdout + r.stderr).decode("utf-8", "replace")
            except subprocess.TimeoutExpired:
                out = "no answer in 30 s"
            m = re.search(r"^KEEP=(\w+)", out, re.M)
            kept = m.group(1) if m else None
            expect("%s: %s" % (what, "keeps the installed copy" if keep else "replaces it"),
                   kept == ("True" if keep else "False"), "KEEP=%s\n%s" % (kept, out[-1500:]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
