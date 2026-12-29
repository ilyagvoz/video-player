#!/usr/bin/env python3
"""The Qt headers that CI reads once per build hide no missing #include.

    qt_headers_once_test.py BUILD_FOLDER

cmake/QtHeadersOnce.cmake precompiles three small sets of Qt headers. A file
compiled with one sees all of it, included or not, so a file that forgot an
#include would pass on CI and fail on the owner's computers. This follows the
#include lines of each file that uses a set, through the project's headers and
Qt's, and fails if they don't lead to every header that the set was made of:
then the file sees nothing through the set that it wouldn't see anyway.

The compiler's own list of what a file includes (Ninja's deps) can't say it:
it names the whole set for each file that uses it. Lines are followed whatever
#if they are under.
"""
import functools
import json
import os
import re
import subprocess
import sys

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*([<"])([^>"]+)[>"]', re.M)


@functools.lru_cache(maxsize=None)
def lines(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return INCLUDE.findall(f.read())


@functools.lru_cache(maxsize=None)
def find(name, folders):
    for folder in folders:
        path = os.path.join(folder, name)
        if os.path.isfile(path):
            return os.path.realpath(path)
    return None


def reached(source, folders):
    """Every file that the #include lines of the source lead to."""
    seen, left = set(), [source]
    while left:
        path = left.pop()
        for quote, name in lines(path):
            beside = os.path.join(os.path.dirname(path), name)
            to = os.path.realpath(beside) if quote == '"' and os.path.isfile(beside) else find(name, folders)
            if to and to not in seen:
                seen.add(to)
                left.append(to)
    return seen


def main():
    build = os.path.realpath(sys.argv[1])
    compiled = json.loads(subprocess.run(["ninja", "-C", build, "-t", "compdb"], check=True,
                                         capture_output=True, text=True).stdout)
    sets, users = {}, []
    for step in compiled:
        source = os.path.join(build, step["file"])
        # The project's folders and Qt's; what a set is made of is Qt's.
        folders = tuple(f for f in re.findall(r" -(?:I|isystem )(\S+)", step["command"])
                        if "/qt6" in f or f.startswith(os.path.dirname(os.path.dirname(os.path.dirname(__file__)))))
        if " -x c++-header " in step["command"]:
            # <QObject> is a file with one line, #include "qobject.h".
            sets[os.path.realpath(os.path.join(build, step["output"]))] = {
                find(name, (os.path.dirname(whole),))
                for _, asked in lines(source) if (whole := find(asked, folders))
                for _, name in lines(whole)}
        elif used := re.search(r" -include-pch (\S+)", step["command"]):
            users.append((step["output"], source, folders, os.path.realpath(os.path.join(build, used[1]))))

    bad = 0
    for made, source, folders, used in users:
        if missing := sets[used] - reached(source, folders):
            print(f"FAIL {made} doesn't include {', '.join(sorted(map(os.path.basename, missing)))}:"
                  " name its source after EXCEPT where vp_use_qt_headers() names its target")
            bad += 1
    print(f"{len(users)} files use one of {len(sets)} sets of Qt headers read once, {bad} of them wrongly")
    if len(users) < 50 or not all(sets.values()) or None in set().union(*sets.values()):   # about 90
        print("FAIL the build's commands were not understood")
        bad += 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
