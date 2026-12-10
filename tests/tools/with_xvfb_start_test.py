#!/usr/bin/env python3
"""tests/tools/with-xvfb.sh says why a display didn't start, and tries once more (run by ctest).

Every test that opens a window in Linux CI runs under with-xvfb.sh. Once,
all four lanes of the format check failed with "Xvfb did not start within
10 s" and a re-run passed; the script had thrown Xvfb's own output away, so
nobody could tell why. Now it keeps that output, prints it when a start
fails, and starts Xvfb once more before it gives up.

A stand-in Xvfb (first on PATH) fails in known ways:
1. it prints an error and exits, every time: the script fails, says so for
   both tries with the exit code and Xvfb's own line, and never runs the
   command;
2. it prints a line and hangs without ever being ready, and ignores the
   polite stop signal: with VP_XVFB_START_WAIT=1 the script gives up after
   two short waits, says it didn't start, shows the line, and leaves no
   stand-in running;
3. it fails the first time and works the second: the command runs on the
   display the second start gave, its exit code comes back, and the first
   failure is still told.
Then the real Xvfb, where installed: it starts at once and the script says
nothing about it.

Usage: with_xvfb_start_test.py            (exit 0 when every case holds)
"""

import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "with-xvfb.sh")
BASH = shutil.which("bash") or "/bin/bash"

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("     | " + detail.rstrip("\n").replace("\n", "\n     | "))


# Each stand-in records its pid in $STATE/pids, one line per start.
EXITS = r'''#!/bin/bash
echo $$ >> "$STATE/pids"
echo "_XSERVTransMakeAllCOTSServerListeners: server already running (stand-in)" >&2
echo "(EE) Fatal server error: (stand-in)" >&2
exit 1
'''
HANGS = r'''#!/bin/bash
echo $$ >> "$STATE/pids"
trap '' TERM
echo "(stand-in) waiting for something that never comes" >&2
while :; do sleep 0.1; done
'''
SECOND = r'''#!/bin/bash
echo $$ >> "$STATE/pids"
if [ ! -e "$STATE/tried" ]; then
    touch "$STATE/tried"
    echo "(EE) first start fails (stand-in)" >&2
    exit 1
fi
echo 7 >&3
exec 3>&-
trap 'exit 0' TERM
while :; do sleep 0.1; done
'''


def run_with(tmp, label, fake, command, env_extra=None):
    state = tempfile.mkdtemp(prefix=label + "-", dir=tmp)
    bindir = os.path.join(state, "bin")
    os.mkdir(bindir)
    if fake is not None:
        p = os.path.join(bindir, "Xvfb")
        with open(p, "w") as f:
            f.write(fake)
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    env = dict(os.environ)
    env["PATH"] = bindir + os.pathsep + env.get("PATH", "")
    env["STATE"] = state
    env.pop("VP_XVFB_MONITORS", None)
    env.pop("VP_XVFB_WM", None)
    env.pop("VP_XVFB_START_WAIT", None)
    if env_extra:
        env.update(env_extra)
    t0 = time.monotonic()
    # Its own process group, so a script that hangs is stopped with all it started.
    proc = subprocess.Popen([BASH, SCRIPT] + command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, start_new_session=True)
    hung = ""
    try:
        out, err = proc.communicate(timeout=30)
    except subprocess.TimeoutExpired:
        hung = " (hung: stopped after 30 s)"
        os.killpg(proc.pid, signal.SIGKILL)
        out, err = proc.communicate()
    took = time.monotonic() - t0
    r = subprocess.CompletedProcess(proc.args, -1 if hung else proc.returncode, out, err)
    pids = []
    try:
        with open(os.path.join(state, "pids")) as f:
            pids = [int(x) for x in f.read().split()]
    except OSError:
        pass
    if hung:
        for p in pids:
            try:
                os.kill(p, signal.SIGKILL)
            except OSError:
                pass
    detail = "exit %d after %.1f s%s\nstdout:\n%s\nstderr:\n%s" % (r.returncode, took, hung, r.stdout, r.stderr)
    return r, took, pids, state, detail


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    # A zombie still answers; ask /proc where there is one.
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().split(")")[-1].split()[0] != "Z"
    except OSError:
        return True


def main():
    tmp = tempfile.mkdtemp(prefix="with-xvfb-test-")
    try:
        ran = os.path.join(tmp, "ran")
        cmd = [BASH, "-c", 'echo "$DISPLAY" > "$0"; exit 3', ran]

        # 1. exits every time
        r, took, pids, _, d = run_with(tmp, "exits", EXITS, cmd)
        err = r.stderr
        expect("exits: the script fails, and the command never runs", r.returncode == 1 and not os.path.exists(ran), d)
        expect("exits: Xvfb was started twice", len(pids) == 2, d)
        expect("exits: both tries say Xvfb exited, with its code",
               "with-xvfb: Xvfb exited (code 1) before it was ready (try 1 of 2); Xvfb's own output:" in err
               and "with-xvfb: Xvfb exited (code 1) before it was ready (try 2 of 2); Xvfb's own output:" in err, d)
        expect("exits: Xvfb's own error lines are shown, under each try",
               err.count("with-xvfb: | (EE) Fatal server error: (stand-in)") == 2
               and err.count("with-xvfb: | _XSERVTransMakeAllCOTSServerListeners: server already running") == 2, d)
        expect("exits: it says it starts once more", "with-xvfb: starting Xvfb once more" in err, d)

        # 2. hangs, never ready, ignores TERM
        r, took, pids, _, d = run_with(tmp, "hangs", HANGS, cmd, {"VP_XVFB_START_WAIT": "1"})
        err = r.stderr
        expect("hangs: the script fails, and the command never runs", r.returncode == 1 and not os.path.exists(ran), d)
        # About 4 s on an idle machine, 6.4 s with 8 busy loops per core, 8.4 s with 16;
        # the ceiling leaves room for a busy CI machine. Without the forced stop the
        # script hangs to the 30 s guard, so the case still fails then.
        expect("hangs: two waits of 1 s, plus at most 1 s each to stop it (under 10 s in all)",
               2.0 <= took < 10.0 and len(pids) == 2, d)
        expect("hangs: both tries say it didn't start in time, with what Xvfb printed",
               "with-xvfb: Xvfb did not start within 1 s (try 1 of 2); Xvfb's own output:" in err
               and "with-xvfb: Xvfb did not start within 1 s (try 2 of 2); Xvfb's own output:" in err
               and err.count("with-xvfb: | (stand-in) waiting for something that never comes") == 2, d)
        time.sleep(0.3)
        left = [p for p in pids if alive(p)]
        expect("hangs: no stand-in Xvfb is left running", not left, "still running: %s\n%s" % (left, d))
        for p in left:
            try:
                os.kill(p, signal.SIGKILL)
            except OSError:
                pass

        # 3. fails once, then works
        r, took, pids, state, d = run_with(tmp, "second", SECOND, cmd)
        err = r.stderr
        shown = open(ran).read().strip() if os.path.exists(ran) else ""
        expect("second try: the command runs on the display the second start gave, and its exit code comes back",
               r.returncode == 3 and shown == ":7" and len(pids) == 2, d)
        expect("second try: the first failure is still told, with Xvfb's own line",
               "with-xvfb: Xvfb exited (code 1) before it was ready (try 1 of 2); Xvfb's own output:" in err
               and "with-xvfb: | (EE) first start fails (stand-in)" in err
               and "with-xvfb: Xvfb started on the second try" in err and "try 2 of 2" not in err, d)
        time.sleep(0.3)
        expect("second try: the display is stopped when the command ends", not any(alive(p) for p in pids), d)
        if os.path.exists(ran):
            os.remove(ran)

        # 4. the real Xvfb
        if shutil.which("Xvfb"):
            r, took, pids, _, d = run_with(tmp, "real", None, cmd)
            shown = open(ran).read().strip() if os.path.exists(ran) else ""
            expect("real Xvfb: starts at once, the command runs on it, and the script says nothing",
                   r.returncode == 3 and shown.startswith(":") and "with-xvfb:" not in r.stderr, d)
        else:
            print("     (no Xvfb here: the real one is not run)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
