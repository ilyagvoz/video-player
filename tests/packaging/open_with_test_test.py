#!/usr/bin/env python3
"""Tests packaging/macos/open-with-test.py (Finder's Open With list) on any
machine but Windows, with stand-ins for Apple's osascript and lsregister.

The stand-in osascript answers as NSWorkspace would, from a scenario: the
app copy offered for every type it lists and for none of .m4p .aa .aax
.drc (passes), offered for .m4p too (fails), not offered for .mp4 (fails),
not known to Launch Services (not tested), another copy listed in its
place (not tested), and osascript failing (not tested). The stand-in
lsregister must be asked to register the copy and to forget it again.

Run by ctest (mac_open_with_list).
"""

import os
import plistlib
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "packaging", "macos", "open-with-test.py")

FAKE_OSASCRIPT = r'''#!/usr/bin/env python3
import os, sys
scenario = os.environ["SCENARIO"]
app = os.environ["APP"]
other = "/Applications/Video Player.app"
args = sys.argv[sys.argv.index("-") + 1:]
sys.stdin.read()
if scenario == "fails":
    print("execution error: something", file=sys.stderr)
    sys.exit(1)
bid = args[0]
lines = ["@bundle\t" + "|".join(([] if scenario == "unknown" else [app + "=" + bid]) + [other + "=" + bid])]
for path in args[1:]:
    ext = path.rsplit(".", 1)[1]
    apps = ["/System/Applications/QuickTime Player.app=com.apple.QuickTimePlayerX"]
    mine = ext not in ("m4p", "aa", "aax", "drc")
    if scenario == "m4p" and ext == "m4p":
        mine = True
    if scenario == "no-mp4" and ext == "mp4":
        mine = False
    if scenario == "other-copy":
        apps.append(other + "=" + bid)
    elif mine:
        apps.append(app + "=" + bid)
    lines.append(path + "\t" + "|".join(apps))
print("\n".join(lines))
'''

FAKE_LSREGISTER = r'''#!/bin/sh
echo "$@" >> "$LSLOG"
'''


def write_exec(path, text):
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def main():
    failures = []
    with tempfile.TemporaryDirectory() as work:
        app = os.path.join(work, "Applications", "Video Player.app")
        os.makedirs(os.path.join(app, "Contents"))
        info = {
            "CFBundleIdentifier": "org.example.videoplayer",
            "CFBundleDocumentTypes": [
                {"CFBundleTypeName": "Matroska", "LSItemContentTypes": ["org.matroska.mkv"]},
                {"CFBundleTypeName": "Video and audio",
                 "CFBundleTypeExtensions": ["mp4", "mov", "mp3", "m4a", "mkv", "mp+", "dvr-ms"]},
                {"CFBundleTypeName": "Folder", "LSItemContentTypes": ["public.folder"]},
            ],
        }
        with open(os.path.join(app, "Contents", "Info.plist"), "wb") as f:
            plistlib.dump(info, f)
        osa = os.path.join(work, "osascript")
        lsr = os.path.join(work, "lsregister")
        write_exec(osa, FAKE_OSASCRIPT)
        write_exec(lsr, FAKE_LSREGISTER)
        lslog = os.path.join(work, "lsregister.log")

        cases = [
            ("good", 0, "ok: Finder offers Video Player for all 7 of its types"),
            ("m4p", 1, "error: Finder offers Video Player for types it can't play: .m4p"),
            ("no-mp4", 1, "error: Finder doesn't offer Video Player for 1 of its 7 types: .mp4"),
            ("unknown", 0, "not tested: Finder's Open With list: the whole check (Launch Services doesn't know"),
            ("other-copy", 0, "not tested: Finder's Open With list: the whole check (Launch Services lists "
                              "another copy"),
            ("fails", 0, "not tested: Finder's Open With list: the whole check (osascript exited 1"),
        ]
        for scenario, want_rc, want_text in cases:
            if os.path.exists(lslog):
                os.remove(lslog)
            env = dict(os.environ, VP_OSASCRIPT=osa, VP_LSREGISTER=lsr, SCENARIO=scenario,
                       APP=os.path.realpath(app), LSLOG=lslog, TMPDIR=work)
            r = subprocess.run([sys.executable, "-I", SCRIPT, app], capture_output=True, text=True, env=env)
            out = r.stdout + r.stderr
            ok = r.returncode == want_rc and want_text in out
            calls = open(lslog).read().splitlines() if os.path.exists(lslog) else []
            ok_reg = calls == [f"-f {os.path.realpath(app)}", f"-u {os.path.realpath(app)}"]
            left = [n for n in os.listdir(work) if n.startswith("vp-open-with-")]
            print(("PASS " if ok and ok_reg and not left else "FAIL ")
                  + f"{scenario}: exit {r.returncode} (want {want_rc}), says {want_text!r}; "
                  + "registers this copy, then forgets it; leaves no sample files")
            if not (ok and ok_reg and not left):
                print("     output: " + out.strip().replace("\n", "\n             "))
                print(f"     lsregister calls: {calls}; left: {left}")
                failures.append(scenario)
    print(f"{'FAILED' if failures else 'OK'}: {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
