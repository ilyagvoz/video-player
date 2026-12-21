#!/usr/bin/env python3
"""The app given --mpv-option log-file= ends, at the moment mpv's own log file would stop it.

mpv 0.37's log file (the libmpv Linux CI builds with) can leave a thread
that logs a line, and mpv's thread that writes the file, waiting for each
other forever (src/player/MpvLogFile.h). On CI the app's window thread
stopped so as it made mpv's picture, and the files it was given never
opened (tst_odd_names, 20 December 2026). The library mpv_log_race.cpp,
loaded with LD_PRELOAD, brings that moment about each time.

The real app plays a clip with --exit-on-end and its log asked for: it
must end within 30 s, exit 0, and the log must name the clip mpv was asked
to load and its end. With mpv writing its own log file it never ends.
About 2 s. Linux only.

  mpv_log_race.py --app VideoPlayer --shim libvp_mpv_log_race.so --file clip.mp4
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

LOADFILE = re.compile(r'\[cplayer\] Run command: loadfile, .*?args=\[url="((?:[^"\\]|\\.)*)"')
ENDED = re.compile(r"\[cplayer\] (EOF code|finished playback)")


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--app", required=True)
    ap.add_argument("--shim", required=True)
    ap.add_argument("--file", required=True)
    ap.add_argument("--mpv-option", action="append", default=[])
    args = ap.parse_args()

    root = tempfile.mkdtemp(prefix="vp-mpv-log-race-")
    try:
        log = os.path.join(root, "mpv.log")
        trace = os.path.join(root, "startup.log")
        env = dict(os.environ, LD_PRELOAD=args.shim, VP_SETTINGS_DIR=os.path.join(root, "settings"),
                   VP_NO_SYSTEM_MEDIA_KEYS="1", VP_STARTUP_LOG=trace)
        command = [args.app, "--exit-on-end", "--mpv-option", "ao=null"]
        for option in args.mpv_option:
            command += ["--mpv-option", option]
        command += ["--mpv-option", "log-file=" + log, args.file]
        try:
            run = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, errors="replace", timeout=30)
        except subprocess.TimeoutExpired as e:
            output = e.output.decode(errors="replace") if isinstance(e.output, bytes) else (e.output or "")
            lines = read(log).splitlines()
            print("The app didn't end within 30 s: mpv's log file stopped it.\n--- it printed:\n" + output
                  + "\n--- its steps (VP_STARTUP_LOG):\n" + read(trace)
                  + "\n--- the end of mpv's log (%d lines):\n" % len(lines) + "\n".join(lines[-5:]))
            return 1
        text = read(log)
        loaded = [m.group(1).replace("\\\\", "\\") for m in LOADFILE.finditer(text)]
        ended = bool(ENDED.search(text))
        print("exit code %d; mpv's log: %d lines, loaded %s, end %s"
              % (run.returncode, len(text.splitlines()), [os.path.basename(p) for p in loaded],
                 "logged" if ended else "missing"))
        if run.returncode != 0 or [os.path.basename(p) for p in loaded] != [os.path.basename(args.file)] or not ended:
            print("Expected exit code 0, and the clip's load and end in mpv's log. The app said:\n" + run.stdout)
            return 1
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
