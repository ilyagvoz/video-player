#!/usr/bin/env python3
"""Checks Merge-DuplicateEnvironmentNames in the Windows scripts (run by ctest).

When the environment holds both Path and PATH, Windows PowerShell 5.1's
Start-Process with redirected output throws "Item has already been added".
packaging/windows/smoke-test.ps1 and scripts/local/build-windows.ps1 (and the
PC check kit's check-windows-installer.ps1, kept outside this repository)
merge the copies into one Path first, with this function.

No PowerShell runs here, so this reads the function's text and checks:
  - every copy is the same, byte for byte (line ends aside), and plain ASCII;
  - the merged Path starts with the copy Windows gives programs: $orig, read
    by name through GetEnvironmentVariable (Windows' own lookup, whatever
    the case), is added before any copy read from GetEnvironmentVariables()
    by its exact name, whose order is a hashtable's and not Windows'. With
    the other order, the first folder on PATH could change (Git's usr\\bin
    ahead of System32, say).
It does not prove that the function runs; only Windows PowerShell can.

Usage: check_env_merge.py [--also <another .ps1 with the function>]...
"""

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPTS = [
    os.path.join(REPO, "packaging", "windows", "smoke-test.ps1"),
    os.path.join(REPO, "scripts", "local", "build-windows.ps1"),
]
NAME = "Merge-DuplicateEnvironmentNames"


def function_text(path):
    with open(path, "rb") as f:
        data = f.read()
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError as e:
        raise SystemExit(f"FAIL {path}: not plain ASCII ({e})")
    text = text.replace("\r\n", "\n")
    m = re.search(r"^function " + NAME + r" \{\n.*?^\}\n", text, re.S | re.M)
    if not m:
        raise SystemExit(f"FAIL {path}: no function {NAME}")
    return m.group(0)


def path_block(func):
    """The body of `if ($key -eq 'PATH') { ... }`, by brace counting."""
    m = re.search(r"if \(\$key -eq 'PATH'\) \{", func)
    if not m:
        return None
    depth, i = 1, m.end()
    while depth and i < len(func):
        depth += {"{": 1, "}": -1}.get(func[i], 0)
        i += 1
    return func[m.end():i - 1]


def problems(func):
    bad = []
    if not re.search(r"^\s*\$orig = \[Environment\]::GetEnvironmentVariable\(\$names\[0\]\)", func, re.M):
        bad.append("$orig is not read with GetEnvironmentVariable($names[0])")
    block = path_block(func)
    if block is None:
        return bad + ["no PATH block"]
    live = block.find("$orig")
    by_name = block.find("$all[")
    if live < 0:
        bad.append("the PATH merge never adds $orig, the copy Windows gives programs")
    elif by_name >= 0 and by_name < live:
        bad.append("the PATH merge adds copies by name before $orig")
    if by_name < 0:
        bad.append("the PATH merge never adds the other copies ($all[...])")
    # The entries are gathered in one list, de-duplicated, in order.
    if "[void]$entries.Add($e)" not in block or "$entries -contains $e" not in block:
        bad.append("the PATH merge no longer gathers entries once each, in order")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--also", action="append", default=[], help="another script holding the function")
    args = ap.parse_args()

    paths = SCRIPTS + args.also
    texts = {p: function_text(p) for p in paths}
    failed = False
    first = paths[0]
    for p in paths[1:]:
        if texts[p] != texts[first]:
            print(f"FAIL {p}: {NAME} differs from {first}")
            failed = True
    for p in paths:
        for b in problems(texts[p]):
            print(f"FAIL {p}: {b}")
            failed = True

    # The check must fail on the order it guards against: put the copies by
    # name first again and expect a complaint.
    broken = texts[first].replace('@("$orig") + @($names', '@($names').replace(
        '| ForEach-Object { "$($all[$_])" })', '| ForEach-Object { "$($all[$_])" }) + @("$orig")')
    if broken == texts[first] or not problems(broken):
        print("FAIL the check did not catch the copies-by-name-first order")
        failed = True

    if failed:
        return 1
    print(f"OK {NAME}: {len(paths)} copies identical; the merged Path starts with the copy Windows gives programs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
