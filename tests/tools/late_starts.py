#!/usr/bin/env python3
"""Names the long tests that ctest started late, after CI's tests.

    ctest --test-dir build --show-only=json-v1 > tests.json
    tests/tools/late_starts.py tests.json build/Testing/Temporary/CTestCostData.txt

ctest starts the tests in the order of their COST, highest first
(vp_test_seconds in tests/CMakeLists.txt). A test with none starts after
every test that has one: on CI, with all 16 slots taken until the end of
the busy part of the run, that is at its end, and the timing tests that
come after the busy part (DEPENDS) wait for it. tst_no_opengl, new and
without a COST, held them back by up to 14 s that way.

So for each test that took MIN_SECONDS or more in the run (ctest's own
record, CTestCostData.txt) and has no COST and no DEPENDS, this prints a
GitHub warning that names it, its time, and where its time belongs. It
never fails the step (exit 0), bar files it can't read (exit 2).
"""
import json
import sys

MIN_SECONDS = 5.0


def late_tests(tests_json, cost_data, min_seconds=MIN_SECONDS):
    """[(name, seconds)] of the tests that ran min_seconds or more and have
    neither a COST nor a DEPENDS, longest first."""
    unordered = set()
    for test in tests_json.get("tests", []):
        props = {p["name"]: p["value"] for p in test.get("properties", [])}
        if float(props.get("COST", 0) or 0) > 0 or props.get("DEPENDS"):
            continue
        unordered.add(test["name"])
    late = []
    for line in cost_data.splitlines():
        fields = line.split()
        if len(fields) != 3:   # also the failed tests' names, after "---"
            continue
        name, _runs, seconds = fields
        try:
            seconds = float(seconds)
        except ValueError:
            continue
        if name in unordered and seconds >= min_seconds:
            late.append((name, seconds))
    return sorted(late, key=lambda t: -t[1])


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[2].strip(), file=sys.stderr)
        return 2
    try:
        with open(argv[1], encoding="utf-8") as f:
            tests_json = json.load(f)
        with open(argv[2], encoding="utf-8") as f:
            cost_data = f.read()
    except (OSError, ValueError) as e:
        print(f"late_starts: {e}", file=sys.stderr)
        return 2
    for name, seconds in late_tests(tests_json, cost_data):
        print(f"::warning::{name} took {seconds:.0f} s and has no COST, so ctest "
              f"started it after every test that has one, and the timing tests "
              f"at the end may have waited for it. Add it to vp_test_seconds in "
              f"tests/CMakeLists.txt with its time on CI.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
