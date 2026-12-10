#!/usr/bin/env python3
"""How long the player takes to open a file: from its start, as a
double-click starts it, to the file's first picture on screen, step by step
(docs/startup-time.md).

Starts the app once per run with the file (or folder) as its argument, reads
its timing log (VP_STARTUP_LOG, src/player/StartupTrace.h), and ends it once
the picture is on screen. Prints, for each step, the median time since the start
(the moment this script started the program) over the runs, and the fastest
and slowest.

    scripts/timing/open-times.py --app build/bin/VideoPlayer --runs 7 \\
        small=clip.mp4 film=film.mkv folder=/path/to/folder

    --cold      empties the system's file cache before each run (Linux, as
                root): the first start after a reboot. Each run also starts
                with no remembered window size.
    --wine PREFIX  the app is a Windows build: run it with wine, in this
                prefix (paths as given; Wine maps / to Z:). Use a prefix for
                this script alone, such as scripts/wine/build-and-test.sh's
                build-wine/wineprefix: its wineserver is ended after each run,
                and with it every program running in that prefix.

Needs a display (DISPLAY on Linux; e.g. Xvfb and a window manager). The
settings go to a folder of their own (VP_SETTINGS_DIR), so a person's own
player keeps what it remembers, and each run has its own instance key, so
it never reaches a player that is open.
"""

import argparse
import os
import re
import statistics
import subprocess
import sys
import tempfile
import time
import uuid

LINE = re.compile(r"vp\.startup: (-?[\d.]+) ms \((\d+)\): (.*)$")
DONE = "picture on screen"


def drop_caches():
    subprocess.run(["sync"], check=True)
    with open("/proc/sys/vm/drop_caches", "w") as f:
        f.write("3\n")


def one_run(app, wine, target, settings, timeout):
    env = dict(os.environ)
    log_path = os.path.join(settings, "startup-%s.log" % uuid.uuid4().hex[:8])
    env["VP_STARTUP_LOG"] = log_path
    env["VP_SETTINGS_DIR"] = settings
    env["VP_INSTANCE_KEY"] = "vp-timing-" + uuid.uuid4().hex[:12]
    if wine:
        env["WINEPREFIX"] = wine   # a prefix of its own: its wineserver is ended after each run
        env["WINEDEBUG"] = "-all"
        env["VP_SETTINGS_DIR"] = "Z:" + settings
        env["VP_STARTUP_LOG"] = "Z:" + log_path
    cmd = (["wine", app] if wine else [app]) + [target]
    started = time.time() * 1000
    proc = subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    steps = []   # (step, ms since start, ms since main)
    seen = set()
    deadline = time.time() + timeout
    done = False
    try:
        while not done and time.time() < deadline and proc.poll() is None:
            time.sleep(0.02)
            if not os.path.exists(log_path):
                continue
            with open(log_path, errors="replace") as f:
                lines = f.read().splitlines()
            for line in lines:
                m = LINE.search(line)
                if not m:
                    continue
                step = m.group(3)
                # Without its details (a path, a count); mpv's steps keep their name.
                name = step if step.startswith("mpv: ") else step.split(": ")[0]
                if name not in seen:   # the first of each (a folder sends files in batches)
                    seen.add(name)
                    steps.append((name, int(m.group(2)) - started, float(m.group(1))))
                if step == DONE:
                    done = True
                    break
    finally:
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        if wine:
            subprocess.run(["wineserver", "-k"], env=env)   # what terminate() left of the app
    if not done:
        sys.stderr.write("no picture within %d s; the log:\n%s\n" % (timeout, "\n".join(s for s, _, _ in steps)))
        return None
    return steps


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--app", required=True)
    p.add_argument("--runs", type=int, default=5)
    p.add_argument("--cold", action="store_true")
    p.add_argument("--wine", metavar="PREFIX",
                   help="a Windows build, run in this Wine prefix (one for this script alone)")
    p.add_argument("--timeout", type=int, default=60)
    p.add_argument("cases", nargs="+", help="name=path")
    a = p.parse_args()
    if a.wine:
        a.wine = os.path.abspath(a.wine)
        if not os.path.isfile(os.path.join(a.wine, "system.reg")):
            p.error("--wine %s is no Wine prefix (make one with WINEPREFIX=%s wineboot -i)" % (a.wine, a.wine))
    if a.cold and not os.access("/proc/sys/vm/drop_caches", os.W_OK):
        p.error("--cold empties the file cache through /proc/sys/vm/drop_caches: Linux, as root")

    for case in a.cases:
        name, _, path = case.partition("=")
        runs = []
        warm_settings = tempfile.mkdtemp(prefix="vp-timing-")
        if not a.cold:
            one_run(a.app, a.wine, path, warm_settings, a.timeout)   # fills the caches, sizes the window
        for _ in range(a.runs):
            if a.cold:
                drop_caches()
                settings = tempfile.mkdtemp(prefix="vp-timing-")
            else:
                settings = warm_settings
            steps = one_run(a.app, a.wine, path, settings, a.timeout)
            if steps:
                runs.append(steps)
            time.sleep(0.5)
        print("\n== %s (%s), %s, %d runs ==" % (name, path, "cold" if a.cold else "warm", len(runs)))
        if not runs:
            continue
        order = [s for s, _, _ in runs[0]]
        print("%-52s %8s %8s %8s" % ("step", "median", "min", "max"))
        print("%-52s %8s" % ("program started (this script)", "0"))
        for step in order:
            vals = [ms for r in runs for s, ms, _ in r if s == step]
            if len(vals) < len(runs):
                continue
            print("%-52s %8.0f %8.0f %8.0f" % (step, statistics.median(vals), min(vals), max(vals)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
