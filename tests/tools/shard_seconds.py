#!/usr/bin/env python3
"""Writes tests/shard-seconds.txt: how long each test function takes.

    tests/tools/shard_seconds.py RESULT.xml... > tests/shard-seconds.txt

Each RESULT.xml is a Qt Test program's JUnit report of a whole run, named
after the program, e.g. tst_big_folder.xml from

    bin/tst_big_folder -o tst_big_folder.xml,junitxml

(run it the way ctest does, on a display of its own:
tests/tools/with-xvfb.sh). A data-driven function's rows are added up.
tests/tools/qtest-shard.sh reads the file to give each share of a sharded
program about the same seconds; a function that isn't in it counts as the
program's average, so the file only needs a new run when the shares drift
apart (CI's step "Test" shows each share's time).
"""
import os
import re
import sys


def main(paths):
    print("# Seconds each test function took in one whole run of its program;")
    print("# written by tests/tools/shard_seconds.py. Only the proportions")
    print("# within a program matter: tests/tools/qtest-shard.sh uses them to")
    print("# even out the shares of a sharded program.")
    for path in paths:
        program = os.path.splitext(os.path.basename(path))[0]
        with open(path, encoding="utf-8") as f:
            text = f.read()
        seconds = {}
        for name, value in re.findall(
                r'<testcase name="([^"]+)"[^>]*?time="([0-9.]+)"', text):
            function = name.split("(", 1)[0]
            if function in ("initTestCase", "cleanupTestCase"):
                continue
            seconds[function] = seconds.get(function, 0.0) + float(value)
        if not seconds:
            sys.exit(f"shard_seconds: no test functions in {path}")
        for function, value in sorted(seconds.items(), key=lambda kv: (-kv[1], kv[0])):
            print(f"{program} {function} {value:.2f}")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv[1:])
