#!/usr/bin/env python3
"""The Wine checks notice a resize or activate that xdotool gave up on (run by ctest).

scripts/wine/check-wine.py and scripts/wine/check-upgrade.py resize the
player's window and activate it (before each key press) with xdotool's
--sync commands. Those wait for the window manager at most about 15 s, then
return success as if they had done what was asked, so a resize the window
manager refused, or an activate that never landed, let the checks after it
pass without testing anything. Both scripts now go through resize() and
activate(), which look at the window afterwards and log a FAIL when it
didn't happen. This test runs those two helpers of each script, and key(),
against stand-in xdotool and xwininfo programs (small Python scripts on the
PATH that keep the window's size and the active window in a state file):

  - a resize the window manager refuses (the size stays): one FAIL;
    the same after a give-up as slow as xdotool's own (here scaled down):
    one FAIL that says xdotool gave up;
  - a resize to another size than asked (a clamp): one FAIL;
  - a resize that lands, also one that lands a moment after xdotool
    returned, and one to the size the window already has: no FAIL;
  - an activate that never lands, also through key(), and one of a window
    that has closed (xdotool exits 1 at once): one FAIL each; one that
    lands: no FAIL;
  - a tool that never returns: one FAIL only (the time limit's own);
and checks that neither script calls xdotool's windowsize --sync or
windowactivate --sync anywhere but in those helpers.

Linux and macOS only (the stand-ins are scripts that start by their #! line).
"""

import contextlib
import importlib.util
import io
import json
import os
import re
import shutil
import sys
import tempfile
import time
import types

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPTS = {"check-wine": os.path.join(REPO, "scripts", "wine", "check-wine.py"),
           "check-upgrade": os.path.join(REPO, "scripts", "wine", "check-upgrade.py")}

XDOTOOL = r'''#!/usr/bin/env python3
import json, os, sys, time
path = os.environ["STANDIN_STATE"]
s = json.load(open(path))
a = sys.argv[1:]
def save():
    json.dump(s, open(path, "w"))
if a[0] == "getactivewindow":
    print(s["active"])
elif a[0] == "windowsize":
    w, h = int(a[3]), int(a[4])
    if [w, h] == s["size"]:
        sys.exit(0)   # already at that size: xdotool skips it
    time.sleep(s["delay"])
    m = s["resize"]
    if m == "accept":
        s["size"] = [w, h]
    elif m == "late":   # the window manager gets there a moment after xdotool returned
        s["pending"] = [w, h, time.time() + 0.5]
    elif m == "clamp":
        s["size"] = [w - 40, h]
    save()   # "refuse": the size stays, and xdotool still returns 0
elif a[0] == "windowactivate":
    time.sleep(s["delay"])
    if s["activate"] == "closed":
        print("X Error of failed request:  BadWindow", file=sys.stderr)
        sys.exit(1)
    if s["activate"] == "accept":
        s["active"] = a[2]
    save()
elif a[0] == "key":
    s.setdefault("keys", []).append(a[1])
    save()
'''

XWININFO = r'''#!/usr/bin/env python3
import json, os, time
s = json.load(open(os.environ["STANDIN_STATE"]))
p = s.get("pending")
w, h = p[:2] if p and time.time() >= p[2] else s["size"]
print("  Absolute upper-left X:  130")
print("  Absolute upper-left Y:  140")
print(f"  Width: {w}")
print(f"  Height: {h}")
'''

HANG = '''#!/bin/sh
sleep 30
'''

failures = []


def expect(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


def load(name, path):
    # check-wine.py reads screenshots with Pillow, which these helpers don't
    # need: a stand-in module, so the test needs no Pillow.
    pil = types.ModuleType("PIL")
    pil.Image = pil.ImageStat = None
    sys.modules.setdefault("PIL", pil)
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    m.SETTLE = 1.0          # 3 s in a real run
    return m


def main():
    tmp = tempfile.mkdtemp(prefix="wine-sync-test-")
    try:
        return run(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run(tmp):
    bin_dir = os.path.join(tmp, "bin")
    hang_dir = os.path.join(tmp, "hang")
    for d, files in ((bin_dir, {"xdotool": XDOTOOL, "xwininfo": XWININFO}),
                     (hang_dir, {"xdotool": HANG, "xwininfo": XWININFO})):
        os.makedirs(d)
        for n, text in files.items():
            with open(os.path.join(d, n), "w") as f:
                f.write(text)
            os.chmod(os.path.join(d, n), 0o755)
    state = os.path.join(tmp, "state.json")
    os.environ["STANDIN_STATE"] = state
    plain_path = os.environ.get("PATH", "/usr/bin:/bin")

    def setup(path=bin_dir, size=(800, 450), resize="accept", activate="accept", delay=0.0, active="999"):
        os.environ["PATH"] = path + os.pathsep + plain_path
        json.dump({"size": list(size), "resize": resize, "activate": activate, "delay": delay,
                   "active": active}, open(state, "w"))

    W = "4194311"
    for name, path in SCRIPTS.items():
        m = load(name, path)
        src = open(path).read()
        expect(len(re.findall(r'"windowsize", "--sync"', src)) == 1
               and len(re.findall(r'"windowactivate", "--sync"', src)) == 1,
               f"{name}: windowsize --sync and windowactivate --sync are called only in resize() and activate()")

        def fails_during(fn):
            n = len(m.results)
            with contextlib.redirect_stdout(io.StringIO()):   # the scripts' own PASS/FAIL lines
                fn()
            return [r for r in m.results[n:] if not r["ok"]]

        setup(resize="refuse")
        f = fails_during(lambda: m.resize(W, 960, 520))
        expect(len(f) == 1 and "800x450 before, 800x450 after" in f[0]["detail"]
               and "gives up" not in f[0]["detail"],
               f"{name}: a resize the window manager refuses is one FAIL ({f})")

        setup(resize="refuse", delay=0.6)
        m.SYNC_GIVE_UP = 0.5   # 14 s in a real run, where xdotool gives up after 15
        f = fails_during(lambda: m.resize(W, 960, 520))
        m.SYNC_GIVE_UP = 14.0
        expect(len(f) == 1 and "gives up after about 15 s" in f[0]["detail"],
               f"{name}: a refused resize that xdotool gave up on says so ({f})")

        setup(resize="clamp")
        f = fails_during(lambda: m.resize(W, 960, 520))
        expect(len(f) == 1 and "920x520 after" in f[0]["detail"],
               f"{name}: a resize to another size than asked is one FAIL ({f})")

        setup(resize="accept")
        g = None

        def ok_resize():
            nonlocal g
            g = m.resize(W, 960, 520)
        f = fails_during(ok_resize)
        expect(not f and (g[2], g[3]) == (960, 520), f"{name}: a resize that lands passes ({f}, {g})")

        setup(resize="late")
        f = fails_during(lambda: m.resize(W, 960, 520))
        expect(not f, f"{name}: a resize that lands just after xdotool returned passes ({f})")

        setup(resize="refuse", size=(700, 450))
        f = fails_during(lambda: m.resize(W, 700, 450))
        expect(not f, f"{name}: a resize to the size the window already has passes ({f})")

        setup(activate="refuse")
        f = fails_during(lambda: m.activate(W))
        expect(len(f) == 1 and "active window 999" in f[0]["detail"],
               f"{name}: an activate that never lands is one FAIL ({f})")

        setup(activate="refuse")
        f = fails_during(lambda: m.key(W, "w"))
        keys = json.load(open(state)).get("keys")
        expect(len(f) == 1 and "windowactivate" in f[0]["what"] and keys == ["w"],
               f"{name}: key() logs an activate that never landed as one FAIL, and still presses the key "
               f"({f}, keys {keys})")

        setup(activate="closed")
        f = fails_during(lambda: m.activate(W))
        expect(len(f) == 1, f"{name}: an activate of a window that has closed is one FAIL ({f})")

        setup(activate="accept")
        f = fails_during(lambda: m.key(W, "w"))
        expect(not f, f"{name}: an activate that lands passes ({f})")

        setup(path=hang_dir)
        m.SH_TIMEOUT = 1.0
        t0 = time.monotonic()
        f = fails_during(lambda: m.resize(W, 960, 520)) + fails_during(lambda: m.activate(W))
        m.SH_TIMEOUT = 30.0
        expect(len(f) == 2 and all("did not return within" in r["detail"] for r in f),
               f"{name}: a resize and an activate that never return are one FAIL each, the time limit's "
               f"({len(f)} FAILs, {time.monotonic() - t0:.1f} s)")

    print(f"{'FAILED' if failures else 'PASSED'}: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
