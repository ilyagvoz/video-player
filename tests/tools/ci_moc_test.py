#!/usr/bin/env python3
"""CI's shorter moc (scripts/ci/moc.sh) writes what the plain moc writes (run by ctest, Linux).

It leaves the system's headers and QTest's macros unread. A test function
between #ifdef and #endif that it then left out would never run, and no test
would fail for it. So, with the folders CMake gives moc, on two files:

  - one that asks only about Qt's and the project's names, with a function
    for each and a signal of a type that a Qt header declares: read the
    short way, and the same output;
  - one that also asks about names of the system's headers (SYS_poll,
    __GLIBC__): the same output, which the short way alone would not give.

    ci_moc_test.py MOC FOLDER...    (Qt's folders)
"""

import glob
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(os.path.dirname(os.path.dirname(HERE)), "scripts", "ci", "moc.sh")
SYSTEM = ["/usr/include"] + glob.glob("/usr/include/*-linux-gnu*")

FILE = """
#include <QObject>
#include <QTest>
#include <QUrl>
#include <QVariant>
%s
class T : public QObject
{
    Q_OBJECT
signals:
    void went(const QUrl &where, const QVariantList &what);
private slots:
    void always() { QVERIFY(true); QTRY_COMPARE(1, 1); }
#ifdef Q_OS_LINUX
    void onLinux() {}
#endif
#if defined(Q_OS_WIN) || defined(VP_NOT_GIVEN)
    void elsewhere() {}
#endif
#ifdef VP_GIVEN
    void given() {}
#endif
%s
};
"""
ASKS = """
#ifdef SYS_poll
    void withPoll() {}
#endif
#ifdef __GLIBC__
    void withGlibc() {}
#endif
"""


def main():
    moc, folders = sys.argv[1], sys.argv[2:]
    failures = []

    def expect(ok, what):
        print(("ok   " if ok else "FAIL ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory(prefix="ci-moc-test-") as work:
        predefs = os.path.join(work, "predefs.h")
        with open(predefs, "w") as f:
            f.write("#define __linux__ 1\n#define __GNUC__ 13\n#define __x86_64__ 1\n#define __cplusplus 201703L\n")

        def run(program, name, asks, system=True):
            source = os.path.join(work, name)
            with open(source, "w") as f:
                f.write(FILE % ("#include <sys/syscall.h>" if asks else "", ASKS if asks else ""))
            args = ["-I" + d for d in folders + (SYSTEM if system else [])]
            r = subprocess.run([program, "-DVP_GIVEN=1", *args, "--include", predefs, source],
                               env=dict(os.environ, VP_MOC=moc), capture_output=True, text=True)
            expect(r.returncode == 0, f"{os.path.basename(program)} reads {name} {r.stderr.strip()}")
            return r.stdout

        plain, short = run(moc, "qt_names.cpp", False), run(SCRIPT, "qt_names.cpp", False)
        expect("onLinux" in plain and "given" in plain and "elsewhere" not in plain,
               "the plain moc sees the functions that Qt's and the project's names let in")
        expect(plain == short, "a file that asks about those names alone: the same output")

        plain, short = run(moc, "system_names.cpp", True), run(SCRIPT, "system_names.cpp", True)
        blind = run(moc, "system_names.cpp", True, system=False)
        expect("withPoll" in plain and "withGlibc" in plain and "withPoll" not in blind,
               "the system's headers let two more functions in, and are needed for that")
        expect(plain == short, "a file that asks about the system's names: the same output")
    print("FAILED" if failures else "PASSED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
