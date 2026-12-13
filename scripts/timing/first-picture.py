#!/usr/bin/env python3
"""How long each sample file takes to show its first picture (or, for a
sound-only file, to start its sound): opened as a double-click opens it, and
reached by Next in a list (docs/startup-time.md, "Every format").

    scripts/timing/first-picture.py --app build/bin/VideoPlayer \\
        --clips CLIPS_DIR --out OUT_DIR [--runs 5] [--modes open,next]

CLIPS_DIR is what tests/formats/generate_clips.py makes (its manifest.json
says which files are sound only). Only the manifest's clips are timed, not
its controls; they are copied into OUT_DIR/folder first, so the folder holds
nothing else.

open: the app is started once per file and run, with the file as its
      argument, as a double-click starts it (its folder fills the list).
      Timed from the moment this script starts the program, and from the
      moment the player asks mpv for the file, to the end mark below.
next: the app is started once per run with the folder (biggest file first,
      as the app sorts it); each time a file has shown its picture (or started
      its sound) and played 0.3 s, Next is pressed (the --test-hooks message
      vp-test-next, which triggers the Next action as a key press does).
      Timed from the press to the next file's end mark.

The end mark is the app's own timing log (VP_STARTUP_LOG,
src/player/StartupTrace.h), not a timer: "picture on screen" (the first
picture drawn in the window) for a video, mpv's playback restart ("mpv: first
picture ready", its sound under way) for a sound-only file. Every time comes
from the wall-clock stamp the app writes on each line, so how often this
script reads the log doesn't count.

Writes OUT_DIR/<mode>.json, one list of times (ms) per file, None where no end
mark came within --limit seconds (a file this system's mpv can't play), and
OUT_DIR/<mode>.md, each file's median and slowest. Opens windows: on a
person's own computer, leave the mouse and keyboard alone while it runs. On
Linux it needs a display (DISPLAY) and, for real sound, a sound server
(PulseAudio: see docs/startup-time.md on its stalls).
"""

import argparse
import json
import os
import re
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time
import uuid

LINE = re.compile(r"vp\.startup: (-?[\d.]+) ms \((\d+)\): (.*)$")
PICTURE = "picture on screen"
RESTART = "mpv: first picture ready"
NEXT = "next pressed"


class Log:
    """Reads the app's timing log as it grows."""

    def __init__(self, path):
        self.path = path
        self.pos = 0
        self.buf = ""
        self.lines = []   # (wall ms, ms since main, step)

    def poll(self):
        if not os.path.exists(self.path):
            return []
        with open(self.path, errors="replace") as f:
            f.seek(self.pos)
            data = f.read()
            self.pos = f.tell()
        self.buf += data
        new = []
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            m = LINE.search(line)
            if m:
                new.append((int(m.group(2)), float(m.group(1)), m.group(3)))
        self.lines += new
        return new


WINDOWS = os.name == "nt"


def ipc_path_for(work, name):
    # mpv's IPC: a named pipe on Windows, a Unix socket elsewhere.
    if WINDOWS:
        return r"\\.\pipe\vp-timing-%s-%s" % (name, uuid.uuid4().hex[:8])
    return os.path.join(work, "ipc-%s-%s" % (name, uuid.uuid4().hex[:8]))


def ipc_send(path, command, timeout=5.0):
    line = (json.dumps({"command": command}) + "\n").encode()
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            if WINDOWS:
                with open(path, "r+b", buffering=0) as pipe:
                    pipe.write(line)
            else:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.settimeout(timeout)
                s.connect(path)
                s.sendall(line)
                s.close()
            return True
        except OSError:
            time.sleep(0.02)
    return False


def remove_ipc(path):
    if not WINDOWS and os.path.exists(path):
        os.remove(path)


def start_app(args, target, settings, log_path, ipc_path):
    if args.auto_fit:
        ini = os.path.join(settings, "VideoPlayer", "Video Player.ini")
        if not os.path.exists(ini):
            os.makedirs(os.path.dirname(ini), exist_ok=True)
            with open(ini, "w") as f:
                f.write("[view]\nautoFit=true\n")
    env = dict(os.environ)
    env["VP_STARTUP_LOG"] = log_path
    env["VP_SETTINGS_DIR"] = settings
    # An instance key of its own: the app then starts as a double-click
    # starts it (it checks for a running copy, and waits for other selected
    # files), and never reaches a player that is open.
    env["VP_INSTANCE_KEY"] = "vp-timing-" + uuid.uuid4().hex[:12]
    cmd = [args.app, "--test-hooks", "--mpv-option", "input-ipc-server=" + ipc_path]
    for o in args.mpv_option:
        cmd += ["--mpv-option", o]
    cmd.append(target)
    started = time.time() * 1000
    proc = subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            **({} if WINDOWS else {"start_new_session": True}))
    return proc, started


def stop_app(proc):
    if proc.poll() is not None:
        return
    if WINDOWS:
        proc.terminate()
    else:
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
    try:
        proc.wait(5)
    except subprocess.TimeoutExpired:
        if WINDOWS:
            proc.kill()
        else:
            os.killpg(proc.pid, signal.SIGKILL)
        proc.wait()


def same_file(step, path):
    # The app writes paths with forward slashes, also on Windows.
    return step.replace("\\", "/").endswith(path.replace("\\", "/"))


def ends(step, path, sound_only):
    return step == (RESTART if sound_only else PICTURE)


def run_open(args, clips, folder, work):
    results = {c["file"]: {"start": [], "ask": []} for c in clips}
    settings = os.path.join(work, "settings-open")
    for run in range(args.runs):
        for c in clips:
            path = os.path.join(folder, c["file"])
            sound_only = c["kind"] == "audio"
            log_path = os.path.join(work, "open-%s.log" % uuid.uuid4().hex[:8])
            ipc_path = ipc_path_for(work, "open")
            proc, started = start_app(args, path, settings, log_path, ipc_path)
            log = Log(log_path)
            asked = None      # first asked of mpv (ahead, out of sight, or not)
            played = None     # asked to play: not ahead, or taken over from ahead
            restart = None    # a sound-only file's playback restart
            done = None
            moved_on = False  # it failed, and the list moved on to another file
            deadline = time.time() + args.limit
            while done is None and not moved_on and time.time() < deadline and proc.poll() is None:
                time.sleep(0.01)
                for wall, _, step in log.poll():
                    if step.startswith("file asked of mpv") and same_file(step, path):
                        if asked is None:
                            asked = wall
                        if "out of sight" not in step:
                            played = wall
                    elif step.startswith("file asked of mpv") and played is not None:
                        moved_on = True   # what shows next is not this file's
                        break
                    elif asked is not None and sound_only and step == RESTART:
                        restart = wall
                    elif played is not None and not sound_only and step == PICTURE:
                        done = wall
                        break
                    # A file opened ahead, out of sight, is paused until its
                    # batch is complete: its sound starts as it is taken over.
                    if sound_only and played is not None and restart is not None:
                        done = max(played, restart)
                        break
            stop_app(proc)
            results[c["file"]]["start"].append(None if done is None else done - started)
            results[c["file"]]["ask"].append(None if done is None else done - asked)
            if not args.keep_logs and os.path.exists(log_path):
                os.remove(log_path)
            remove_ipc(ipc_path)
            print("open run %d %-40s %s" % (run + 1, c["file"],
                  "none" if done is None else "%.0f / %.0f ms" % (done - started, done - asked)), flush=True)
    return results


def run_next(args, clips, folder, work):
    by_file = {c["file"]: c for c in clips}
    results = {c["file"]: [] for c in clips}
    for run in range(args.runs):
        settings = os.path.join(work, "settings-next-%d" % run)
        log_path = os.path.join(work, "next-%d.log" % run)
        ipc_path = ipc_path_for(work, "next")
        proc, _ = start_app(args, folder, settings, log_path, ipc_path)
        log = Log(log_path)
        current = None       # the file asked for last
        pressed = None       # wall time of the last Next
        timed = None         # the file whose end mark counts from that press
        seen = set()
        idle_since = time.time()
        press_at = None
        while proc.poll() is None and time.time() - idle_since < args.limit:
            time.sleep(0.01)
            for wall, _, step in log.poll():
                if step == NEXT:
                    pressed = wall
                    timed = None
                elif step.startswith("file asked of mpv"):
                    path = step.split(": ", 1)[1] if ": " in step else ""
                    current = os.path.basename(path)
                    idle_since = time.time()
                    if pressed is not None and timed is None:
                        timed = current
                    else:
                        timed = None   # moved on by itself (an end, a failure)
                elif current in by_file and ends(step, current, by_file[current]["kind"] == "audio") \
                        and current not in seen:
                    seen.add(current)
                    if timed == current:
                        results[current].append(wall - pressed)
                        print("next run %d %-40s %.0f ms" % (run + 1, current, wall - pressed), flush=True)
                    pressed = None
                    timed = None
                    press_at = time.time() + args.settle
            if press_at is not None and time.time() >= press_at:
                press_at = None
                ipc_send(ipc_path, ["script-message", "vp-test-next"])
            if len(seen) == len(clips):
                break
        stop_app(proc)
        remove_ipc(ipc_path)
        missing = [f for f in results if f not in seen]
        print("next run %d: %d of %d files timed; not reached or shown: %s" % (
            run + 1, sum(1 for f in seen if results[f]), len(clips), ", ".join(missing) or "none"), flush=True)
        if not args.keep_logs and os.path.exists(log_path):
            os.remove(log_path)
    return results


def write_table(path, mode, clips, res):
    def cell(times):
        done = [t for t in times if t is not None]
        if not done:
            return "none"
        text = "%d / %d" % (round(statistics.median(done)), round(max(done)))
        if len(done) < len(times):
            text += " (%d none)" % (len(times) - len(done))
        return text

    with open(path, "w") as f:
        if mode == "open":
            f.write("| File | Kind | From the start: median / slowest ms | From asking mpv |\n|---|---|---|---|\n")
            for c in clips:
                r = res[c["file"]]
                f.write("| %s | %s | %s | %s |\n" % (c["file"], c["kind"], cell(r["start"]), cell(r["ask"])))
        else:
            f.write("| File | Kind | From Next: median / slowest ms |\n|---|---|---|\n")
            for c in clips:
                f.write("| %s | %s | %s |\n" % (c["file"], c["kind"], cell(res[c["file"]])))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--clips", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--modes", default="open,next")
    ap.add_argument("--only", default="", help="comma-separated clip file names")
    ap.add_argument("--limit", type=float, default=15.0, help="seconds to wait for an end mark")
    ap.add_argument("--settle", type=float, default=0.3, help="seconds a file plays before Next")
    ap.add_argument("--mpv-option", action="append", default=[])
    ap.add_argument("--keep-logs", action="store_true")
    ap.add_argument("--auto-fit", action="store_true",
                    help='with "Fit Every Video Automatically" turned on (off by default)')
    args = ap.parse_args()

    manifest = json.load(open(os.path.join(args.clips, "manifest.json")))
    clips = manifest["clips"]
    if args.only:
        wanted = set(args.only.split(","))
        clips = [c for c in clips if c["file"] in wanted]
    os.makedirs(args.out, exist_ok=True)
    folder = os.path.join(os.path.abspath(args.out), "folder")
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder)
    for c in clips:
        shutil.copy2(os.path.join(args.clips, c["file"]), folder)
    work = tempfile.mkdtemp(prefix="vp-first-picture-", dir=os.path.abspath(args.out))
    for mode in args.modes.split(","):
        res = (run_open if mode == "open" else run_next)(args, clips, folder, work)
        with open(os.path.join(args.out, mode + ".json"), "w") as f:
            json.dump({"clips": {c["file"]: c["kind"] for c in clips}, "times": res}, f, indent=1)
        write_table(os.path.join(args.out, mode + ".md"), mode, clips, res)
    if not args.keep_logs:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
