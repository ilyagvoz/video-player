#!/usr/bin/env python3
"""Tests tests/tools/late_starts.py, which CI's Test step runs after ctest.

On made-up ctest output: a long test with no COST is named; a long test
with a COST, a long test with DEPENDS (the timing tests at the end), a
short test with no COST, and the list of failed tests at the end of
ctest's record are not; the warning names the test and its time; the
script exits 0 with warnings and 2 when it can't read its files.
"""
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "late_starts.py")


def test(name, props=None):
    return {"name": name,
            "properties": [{"name": k, "value": v} for k, v in (props or {}).items()]}


TESTS = {"tests": [
    test("long_unordered", {"TIMEOUT": 300.0}),
    test("long_ordered", {"COST": 30.0}),
    test("long_quiet", {"DEPENDS": ["long_ordered"]}),
    test("short_unordered"),
    test("also_long_unordered"),
    test("zero_cost", {"COST": 0.0}),
]}
COSTS = """long_unordered 1 21.4
long_ordered 1 40.2
long_quiet 1 15.0
short_unordered 1 4.9
also_long_unordered 1 6.0
zero_cost 1 8.0
---
long_unordered
"""


def run(*args):
    return subprocess.run([sys.executable, "-I", SCRIPT, *args],
                          capture_output=True, text=True, timeout=30)


def main():
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        tests = os.path.join(tmp, "tests.json")
        costs = os.path.join(tmp, "CTestCostData.txt")
        with open(tests, "w", encoding="utf-8") as f:
            json.dump(TESTS, f)
        with open(costs, "w", encoding="utf-8") as f:
            f.write(COSTS)
        r = run(tests, costs)
        lines = r.stdout.splitlines()
        if r.returncode != 0:
            failures.append(f"exit {r.returncode} with warnings, want 0: {r.stderr}")
        named = [l.split("::warning::", 1)[1].split(" ", 1)[0] for l in lines
                 if l.startswith("::warning::")]
        if named != ["long_unordered", "zero_cost", "also_long_unordered"]:
            failures.append(f"named {named}, want long_unordered, zero_cost, "
                            f"also_long_unordered (longest first)")
        if not any("long_unordered took 21 s" in l for l in lines):
            failures.append(f"the warning doesn't give the test's time: {lines}")
        r = run(tests, os.path.join(tmp, "missing.txt"))
        if r.returncode != 2:
            failures.append(f"exit {r.returncode} for a file it can't read, want 2")
    for f in failures:
        print("FAIL:", f)
    print("late_starts: " + ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
