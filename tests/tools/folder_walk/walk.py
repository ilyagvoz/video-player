#!/usr/bin/env python3
"""Walks a messy folder through the real, running player, from the drop to
the end of its list, and times it (tests/tools/folder_walk/README.md).

    tests/tools/folder_walk/walk.py --app build/bin/VideoPlayer \\
        --folder /tmp/messy --drag-source /tmp/drag_source [--cores 0,1 --load] \\
        [--files LIST] [--auto-advance 12] [--json out.json]

Starts its own X display (Xvfb, with openbox), starts the player there with
a timing log (VP_STARTUP_LOG), and drops the folder (or, with --files, the
files listed in LIST, one path a line) onto it from a separate drag-source
window with xdotool, through the X server's own drag and drop (XDND), as a
file manager does. Then:

- time from the drop to the first picture on screen, and to the list's end
  ("folder read to its end" in the log; a drop of loose files has no such
  line, and its list is whole at once);
- presses N (Next) once each file has started, until only --auto-advance
  files are left, then lets those play to their end on their own;
- reads which file the player asked mpv to play, each step, and the
  "Can't play" lines on its error output, so the order walked is the list's
  order; checks it against the rule (biggest file first, then folder and
  name in natural order) and that nothing but media was played;
- notes each step that took longer than --stall seconds (no picture, no
  sound, no error), and the memory the player used before the drop and after
  the walk.

--cores 0,1 runs the player on those cores only; --load adds one busy
process per core there, at the lowest priority (nice 19), as other programs
on a busy computer. Exits 1 if a check failed, prints a summary, and writes
all of it as JSON to --json.
"""

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import uuid

LINE = re.compile(r"vp\.startup: (-?[\d.]+) ms \((\d+)\): ([^:]+?)(?:: (.*))?$")
MEDIA_KINDS = ("media", "sample", "partial", "bad")


def now_ms():
    return int(time.time() * 1000)


def natural_key(s):
    parts = re.split(r"(\d+)", s.casefold())
    return [(0, int(p), "") if p.isdigit() else (1, 0, p) for p in parts]


def expected_order(entries):
    def key(e):
        folder, _, name = e["path"].rpartition("/")
        return (-e["size"], natural_key(folder + "/"), natural_key(name))
    return [e["path"] for e in sorted(entries, key=key)]


class Log:
    """Follows the player's timing log and its error output."""

    def __init__(self, path, err_path):
        self.path, self.err_path = path, err_path
        self.pos = self.err_pos = 0
        self.events = []   # (wall ms, step, detail)
        self.errors = []   # (wall ms seen, line)

    def poll(self):
        if os.path.exists(self.path):
            with open(self.path, "rb") as f:
                f.seek(self.pos)
                data = f.read()
            cut = data.rfind(b"\n") + 1
            self.pos += cut
            for raw in data[:cut].decode("utf-8", "replace").splitlines():
                m = LINE.search(raw)
                if m:
                    step, detail = m.group(3), m.group(4) or ""
                    if step == "mpv":   # "mpv: file opened" is one step
                        step, detail = "mpv: " + detail, ""
                    self.events.append((int(m.group(2)), step, detail))
        with open(self.err_path, "rb") as f:
            f.seek(self.err_pos)
            data = f.read()
        cut = data.rfind(b"\n") + 1
        self.err_pos += cut
        t = now_ms()
        for raw in data[:cut].decode("utf-8", "replace").splitlines():
            self.errors.append((t, raw))

    def first(self, step, after=0, detail=None):
        for t, s, d in self.events:
            if t >= after and s == step and (detail is None or d == detail):
                return t
        return None


def rss_kb(pid):
    """The player's memory now and at its highest; empty once it has ended."""
    out = {}
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith(("VmRSS:", "VmHWM:")):
                    out[line.split(":")[0]] = int(line.split()[1])
    except OSError:
        pass
    return out


def cpu_s(pid):
    with open("/proc/%d/stat" % pid) as f:
        fields = f.read().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def x(env, *args, check=True):
    return subprocess.run(["xdotool"] + list(args), env=env, check=check, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True).stdout.strip()


def window_of(env, pid, timeout=20):
    """The player's real window (not Qt's 1x1 group leader)."""
    end = time.time() + timeout
    while time.time() < end:
        ids = x(env, "search", "--onlyvisible", "--pid", str(pid), check=False).split()
        for wid in ids:
            geo = x(env, "getwindowgeometry", wid, check=False)
            m = re.search(r"Geometry: (\d+)x(\d+)", geo)
            if m and int(m.group(1)) > 50 and int(m.group(2)) > 50:
                return wid, geo
        time.sleep(0.1)
    raise RuntimeError("no window for pid %d" % pid)


def centre(env, wid):
    out = x(env, "getwindowgeometry", "--shell", wid)
    v = dict(line.split("=") for line in out.splitlines())
    return int(v["X"]) + int(v["WIDTH"]) // 2, int(v["Y"]) + int(v["HEIGHT"]) // 2


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--folder", required=True, help="made by make_messy_folder.py (has manifest.json)")
    ap.add_argument("--drag-source", required=True)
    ap.add_argument("--files", help="drop these files (one path a line) in place of the folder")
    ap.add_argument("--cores")
    ap.add_argument("--load", action="store_true")
    ap.add_argument("--auto-advance", type=int, default=12)
    ap.add_argument("--stall", type=float, default=2.0)
    ap.add_argument("--step-limit", type=float, default=45.0, help="give up on one step after this long")
    ap.add_argument("--sound", choices=("system", "pulse-null", "alsa-null"), default="system",
                    help="the sound device the player plays to: the machine's own (none in a"
                         " container: sound-only files then can't play), or a stand-in (README)")
    ap.add_argument("--look-ms", type=int, default=300, help="how long each file is watched before N")
    ap.add_argument("--rounds", type=int, default=1,
                    help="drop and walk this many times in one run of the player (the later drops"
                         " replace the list, with Shift): memory that grows each round is a leak")
    ap.add_argument("--display", default=":%d" % (90 + os.getpid() % 9))
    ap.add_argument("--json")
    args = ap.parse_args()

    folder = os.path.abspath(args.folder)
    with open(os.path.join(folder, "manifest.json"), encoding="utf-8") as f:
        manifest = json.load(f)["files"]
    by_path = {os.path.join(folder, e["path"]): e for e in manifest}

    def hidden(rel):
        return any(part.startswith(".") for part in rel.split("/"))

    if args.files:
        with open(args.files, encoding="utf-8") as f:
            dropped = [line.strip() for line in f if line.strip()]
        candidates = [by_path[p] for p in dropped if p in by_path]
    else:
        dropped = [folder]
        candidates = manifest
    expected_media = [e for e in candidates if e["kind"] in MEDIA_KINDS and not hidden(e["path"])]
    expected = [os.path.join(folder, p) for p in expected_order(expected_media)]

    work = tempfile.mkdtemp(prefix="vp-walk-")
    env = dict(os.environ, DISPLAY=args.display, LP_NUM_THREADS="0")
    if args.sound != "system" or "XDG_RUNTIME_DIR" not in env:
        env["XDG_RUNTIME_DIR"] = work   # a stand-in sound server of our own, found there
    env.pop("WAYLAND_DISPLAY", None)
    procs = []

    def spawn(cmd, **kw):
        p = subprocess.Popen(cmd, env=kw.pop("env", env), **kw)
        procs.append(p)
        return p

    result = {"dropped": "folder" if not args.files else "%d files" % len(dropped),
              "cores": args.cores or "all", "load": args.load, "expected_files": len(expected)}
    failures = []
    try:
        spawn(["Xvfb", args.display, "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if subprocess.run(["xdpyinfo"], env=env, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0:
                break
            time.sleep(0.05)
        spawn(["openbox"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # A stand-in sound card, when asked for (README, "Sound"): each one
        # misleads in its own way in a container.
        if args.sound == "pulse-null":
            spawn(["pulseaudio", "--daemonize=no", "--exit-idle-time=-1", "-n", "--realtime=no",
                   "--high-priority=no", "-L", "module-null-sink", "-L", "module-native-protocol-unix"],
                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            end = time.time() + 10
            while subprocess.run(["pactl", "info"], env=env, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL).returncode != 0:
                if time.time() > end:
                    raise SystemExit("the stand-in PulseAudio server didn't start")
                time.sleep(0.1)
        elif args.sound == "alsa-null":
            with open(os.path.join(work, ".asoundrc"), "w") as f:
                f.write("pcm.!default { type null }\n")
        time.sleep(0.5)
        if args.load and args.cores:
            for core in args.cores.split(","):
                spawn(["taskset", "-c", core, "nice", "-n", "19", "sh", "-c", "while :; do :; done"])

        log_path = os.path.join(work, "startup.log")
        err_path = os.path.join(work, "stderr.log")
        app_env = dict(env, VP_STARTUP_LOG=log_path, VP_SETTINGS_DIR=os.path.join(work, "settings"),
                       VP_INSTANCE_KEY="vp-walk-" + uuid.uuid4().hex[:10], VP_NO_SYSTEM_MEDIA_KEYS="1")
        if args.sound == "alsa-null":
            app_env["HOME"] = work   # for the .asoundrc
        cmd = [os.path.abspath(args.app)]
        if args.cores:
            cmd = ["taskset", "-c", args.cores] + cmd
        app = spawn(cmd, env=app_env, stdout=subprocess.DEVNULL, stderr=open(err_path, "wb"))
        log = Log(log_path, err_path)
        end = time.time() + 30
        while time.time() < end and not log.first("video surface ready"):
            time.sleep(0.05)
            log.poll()
        pid = app.pid
        if args.cores:   # taskset execs the player in its own place
            pid = app.pid
        wid, _ = window_of(env, pid)
        time.sleep(1.0)
        result["memory_before_kb"] = rss_kb(pid)

        rounds = []
        for round_no in range(args.rounds):
            # The drag: press on the source, move onto the player in steps (XDND
            # needs motion), release.
            list_path = os.path.join(work, "drop.txt")
            with open(list_path, "w", encoding="utf-8") as f:
                f.write("\n".join(dropped) + "\n")
            src = spawn([args.drag_source, list_path], stdout=subprocess.PIPE, text=True)
            assert src.stdout.readline().strip() == "ready"
            swid, _ = window_of(env, src.pid)
            x(env, "windowmove", "--sync", swid, "0", "0")
            x(env, "windowactivate", "--sync", wid, check=False)
            sx, sy = centre(env, swid)
            tx, ty = centre(env, wid)
            x(env, "mousemove", "--sync", str(sx), str(sy))
            x(env, "mousedown", "1")
            time.sleep(0.2)
            for i in range(1, 11):
                x(env, "mousemove", str(sx + (tx - sx) * i // 10), str(sy + (ty - sy) * i // 10))
                time.sleep(0.05)
            time.sleep(0.3)
            cpu_before = cpu_s(pid)
            t_drop = now_ms()
            if round_no:   # Shift: the drop replaces the list walked before
                x(env, "keydown", "shift")
            x(env, "mouseup", "1")
            if round_no:
                x(env, "keyup", "shift")
            result["drag_source_said"] = src.stdout.readline().strip()

            # The first picture, and the whole list.
            end = time.time() + 60
            t_open = t_pic = t_full = None
            while time.time() < end:
                log.poll()
                t_open = t_open or log.first("open", t_drop)
                t_pic = t_pic or log.first("picture on screen", t_drop)
                if args.files:
                    t_full = t_full or (t_open and log.first("file asked of mpv", t_drop))
                else:
                    t_full = t_full or log.first("folder read to its end", t_drop)
                if t_pic and t_full:
                    break
                time.sleep(0.02)
            result["drop_to_open_ms"] = t_open and t_open - t_drop
            result["drop_to_first_picture_ms"] = t_pic and t_pic - t_drop
            result["drop_to_list_full_ms"] = t_full and t_full - t_drop
            result["cpu_s_to_first_picture"] = round(cpu_s(pid) - cpu_before, 2)
            found = [int(d) for t, s, d in log.events if s == "folder files found" and t >= t_drop]
            result["batches"] = found
            if not t_pic:
                failures.append("no first picture within 60 s of the drop")
            elif t_pic - t_drop > 2000:
                failures.append("first picture took %d ms (over 2 s)" % (t_pic - t_drop))
            time.sleep(0.5)
            result["memory_list_full_kb"] = rss_kb(pid)

            # The walk.
            def current_since(t0):
                return [(t, d) for t, s, d in log.events
                        if t >= t0 and s.startswith("file asked of mpv") and "ahead, out of sight" not in s]

            played = []      # paths in the order the player asked mpv to play them
            steps = []       # per file: how long it took to start, and how
            seen = 0
            t_step = t_drop
            n_media = len(expected)
            auto_from = max(0, n_media - args.auto_advance)
            walk_start = time.time()
            while True:
                log.poll()
                if app.poll() is not None:
                    failures.append("the player ended (exit %s) after %d files; the last: %s"
                                    % (app.returncode, len(played), played[-1] if played else "none"))
                    break
                asked = current_since(t_drop)
                if len(asked) <= seen:
                    # Nothing new: the list may have ended.
                    if time.time() - t_step / 1000 > (args.step_limit if len(played) >= auto_from else 6):
                        break
                    time.sleep(0.02)
                    continue
                t_ask, path = asked[seen]
                seen += 1
                played.append(path)
                # Wait for this file to start: a picture, or sound only, or a
                # "Can't play", or the next file asked (skipped).
                # Wait for this file to start: its first picture on screen (a
                # file with a picture), mpv having opened it (sound only: the
                # window shows no picture for it), a "Can't play", or the next
                # file asked for (the player moved on by itself).
                entry = by_path.get(path, {})
                sound_only = entry.get("kind") in ("media", "sample", "partial") and not entry.get("picture")
                end = time.time() + args.step_limit
                how = "nothing"
                while time.time() < end:
                    log.poll()
                    errs = [line for t, line in log.errors if line.startswith("Can't play " + path + ": ")]
                    if errs:
                        how = "can't play: " + errs[-1][len("Can't play " + path + ": "):][:90]
                        break
                    if len(current_since(t_drop)) > seen:
                        how = "moved on by itself"
                        break
                    if sound_only and log.first("mpv: file opened", t_ask):
                        how = "sound"
                        break
                    ready = log.first("mpv: first picture ready", t_ask)
                    if not sound_only and ready and log.first("picture on screen", ready):
                        how = "picture"
                        break
                    time.sleep(0.01)
                t_done = now_ms()
                if how == "sound":
                    t_done = log.first("mpv: file opened", t_ask)
                elif how == "picture":
                    t_done = log.first("picture on screen", log.first("mpv: first picture ready", t_ask))
                took = t_done - t_ask
                step = {"file": os.path.relpath(path, folder) if path.startswith(folder) else path,
                        "how": how, "ms": took, "rss_kb": rss_kb(pid).get("VmRSS", 0)}
                listed = [line for t, line in log.errors if line.startswith("Playing ") and line.endswith(": " + path)]
                if listed:
                    step["listed_as"] = listed[-1].split(":")[0][len("Playing "):]
                steps.append(step)
                if how == "nothing":
                    failures.append("stall: %s had no picture, sound or error after %d s" % (path, args.step_limit))
                elif how == "moved on by itself" and len(played) < auto_from:
                    failures.append("%s was left with no message (%d ms)" % (path, took))
                elif took > args.stall * 1000:
                    failures.append("slow: %s took %d ms (%s)" % (path, took, how))
                t_step = t_done
                if how.startswith("can't play") or how == "moved on by itself":
                    continue   # the player moves on by itself
                if len(played) < auto_from:
                    # A person looks a moment before pressing Next; and a
                    # failure found once a file has opened (no sound device,
                    # say) moves the list on by itself, and must not meet
                    # the key half way.
                    time.sleep(args.look_ms / 1000)
                    log.poll()
                    late = [line for t, line in log.errors if line.startswith("Can't play " + path + ": ")]
                    if late:
                        # Opened, then failed (no sound device, say).
                        step["how"] = "can't play: " + late[-1][len("Can't play " + path + ": "):][:90]
                    if late or len(current_since(t_drop)) > seen:
                        continue
                    x(env, "windowactivate", wid, check=False)
                    step["key_at"] = now_ms()
                    x(env, "key", "n")
            result["walk_s"] = round(time.time() - walk_start, 1)
            log.poll()
            result["memory_after_kb"] = rss_kb(pid)
            rounds.append({"walk_s": result["walk_s"], "memory_after_mb": round(result["memory_after_kb"].get("VmRSS", 0) / 1024),
                           "first_picture_ms": result["drop_to_first_picture_ms"], "played": len(played),
                           "moved_on_by_itself": [st["file"] for st in steps if st["how"] == "moved on by itself"]})
            if app.poll() is not None:
                break
        if args.rounds > 1:
            result["rounds"] = rounds
        result["played"] = len(played)
        result["steps"] = steps
        result["auto_advanced_from"] = auto_from

        # The order and what was played.
        rel = lambda p: os.path.relpath(p, folder)
        result["order_matches_rule"] = played == expected
        size_of = lambda p: by_path[p]["size"] if p in by_path else -1
        groups = {}
        for p in played:
            groups.setdefault(size_of(p), []).append(rel(p))
        ties = {k: v for k, v in groups.items() if len(v) > 1}
        result["same_size_groups"] = list(ties.values())
        result["ties_in_a_different_name_order_than_plain_natural"] = [
            v for k, v in ties.items()
            if v != [rel(p) for p in expected if size_of(p) == k]]
        result["sizes_never_grow_checked"] = sorted(played) == sorted(expected) and \
            all(size_of(a) >= size_of(b) for a, b in zip(played, played[1:]))
        if played != expected:
            wrong = [(i, rel(a), rel(b)) for i, (a, b) in enumerate(zip(played, expected)) if a != b]
            result["order_first_differences"] = wrong[:10]
            missing = sorted(set(expected) - set(played))
            extra = [p for p in played if p not in set(expected)]
            result["not_played"] = [rel(p) for p in missing]
            result["played_but_not_expected"] = [rel(p) for p in extra]
            if extra:
                failures.append("played what isn't expected media: %s" % [rel(p) for p in extra][:5])
            if missing:
                failures.append("never played: %s" % [rel(p) for p in missing][:5])
            if not extra and not missing and not result["sizes_never_grow_checked"]:
                failures.append("order differs from the rule at %d place(s)" % len(wrong))
        result["sizes_never_grow"] = all(size_of(a) >= size_of(b) for a, b in zip(played, played[1:]))
        others = [rel(p) for p in played if p in by_path and by_path[p]["kind"] == "other"]
        result["non_media_played"] = others
        result["cant_play"] = {s["file"]: s["how"] for s in steps if s["how"].startswith("can't")}
        result["moved_on_by_itself"] = [s["file"] for s in steps if s["how"] == "moved on by itself"]
        rss = [s["rss_kb"] for s in steps]
        if rss:
            q = len(rss) // 4
            result["rss_mb_along_the_walk"] = [round(rss[i] / 1024) for i in (0, q, 2 * q, 3 * q, len(rss) - 1)]
        starts = sorted(s["ms"] for s in steps if s["how"] in ("picture", "sound"))
        if starts:
            result["start_ms_median_p90_max"] = [starts[len(starts) // 2], starts[int(len(starts) * 0.9)], starts[-1]]
        result["errors_on_stderr"] = len(log.errors)
        dialogs = x(env, "search", "--onlyvisible", "--pid", str(pid), check=False).split()
        result["visible_windows_at_end"] = len(dialogs)
        if app.poll() is not None and not any(f.startswith("the player ended") for f in failures):
            failures.append("the player ended (exit %s)" % app.returncode)
    finally:
        result["failures"] = failures
        for p in reversed(procs):
            try:
                p.send_signal(signal.SIGTERM)
                p.wait(5)
            except Exception:
                p.kill()
        if args.json:
            with open(args.json, "w", encoding="utf-8") as f:
                json.dump(result, f, ensure_ascii=False, indent=1)
        shutil.copy(os.path.join(work, "startup.log"), (args.json or "walk") + ".startup.log") \
            if os.path.exists(os.path.join(work, "startup.log")) else None
        shutil.copy(os.path.join(work, "stderr.log"), (args.json or "walk") + ".stderr.log") \
            if os.path.exists(os.path.join(work, "stderr.log")) else None
    brief = {k: v for k, v in result.items() if k not in ("steps",)}
    print(json.dumps(brief, ensure_ascii=False, indent=1))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
