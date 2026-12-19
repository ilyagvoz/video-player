#!/usr/bin/env python3
"""An evening of use in one run of the real player (tests/soak/README.md).

    python3 tests/soak/soak.py --app build-rel/bin/VideoPlayer \\
        --clips CLIPS --drop-folder DROP --drag-source /tmp/drag_source \\
        --switches 300 --out OUT

CLIPS is a folder of tests/formats/generate_clips.py (its manifest.json says
what each file is); DROP a second folder, dropped on the window once, half
way (make one with --make-drop-folder DROP). The player starts on CLIPS, as
a double-click on a folder does, with its own settings (so the shipped
defaults: Keep my size), on its own X display (Xvfb, openbox) and a stand-in
sound card (PulseAudio's null sink). Then it plays the list the way a person
does over an evening: most files run to their end and the next starts on its
own; along the way N (Next), B (Previous), seeks, pauses, volume moves, Fit
(W) a few times, one resize of the window by hand, and one folder drop. When
the list ends before --switches, the folder is opened again from outside, as
a second double-click does.

At each switch it writes one line to OUT/switches.jsonl: what started the
switch (the file's end, a key, the drop), how long until the new file played
(mpv's playback restart, read through mpv's IPC inside the app), the
window's size, and the player's memory (RSS), open files and threads. It
checks, and lists in OUT/faults.json:

  * size:   with Keep my size, the window keeps the size the person last
            gave it (their resize, or a Fit) across every switch;
  * stuck:  the next file starts within --limit seconds of a file's end, a
            key or the drop; a playing file's clock moves; keys still work;
  * picture: every 10th video shows a picture (the app's own grab, not
            black);
  * growth: memory, open files or threads that keep rising; memory only
            on runs of 300 switches or more (a shorter run says "memory
            not judged" in its summary and on stderr, and is no pass);
  * restart: after Ctrl+Q the player quits within 5 s, and a new start
            comes back at the last size.

Prints a summary and writes OUT/summary.json. Exit 1 if a fault was found.

With --wine, --app is the Windows build's VideoPlayer.exe (installed in
WINEPREFIX), run under Wine: the same evening, with mpv's IPC reached through
tests/soak/wine_helper.c (a Windows named pipe, relayed to a local TCP port),
and the player's Windows handles counted by the same helper; memory, threads
and open files are those of the Wine process, from /proc (Wine 9.0 reports no
private bytes or handle count of its own: wine_helper.c says how they are
read). See README.md, "Under Wine".
"""

import argparse
import json
import os
import posixpath
import random
import re
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import uuid


# ---------------------------------------------------------------- helpers

def now():
    return time.monotonic()


def proc_numbers(pid):
    out = {}
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                key = line.split(":")[0]
                if key in ("VmRSS", "VmHWM", "RssAnon", "Threads"):
                    out[key] = int(line.split()[1])
        out["fds"] = len(os.listdir("/proc/%d/fd" % pid))
    except OSError:
        return None
    return out


def slope(xs, ys):
    """Least-squares slope of ys over xs."""
    n = len(xs)
    if n < 3:
        return 0.0
    mx, my = sum(xs) / n, sum(ys) / n
    den = sum((x - mx) ** 2 for x in xs)
    return sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / den if den else 0.0


def line_within(stream, seconds):
    """One line of a child's output, or "" if none comes in time."""
    import select
    ready, _, _ = select.select([stream], [], [], seconds)
    return stream.readline() if ready else ""


# Memory is judged only on runs this long: the player's own warm-up (decoder
# pools and drawing buffers growing to the biggest picture and window met,
# the allocator keeping what it freed) climbs for the first few hundred
# switches, at times faster than a leak of 3 MB a file.
MEMORY_MIN_SWITCHES = 300
# A leak: memory still rising by more than this, in MB a switch, over the
# last half of the run, and by more than half of it in each of that half's
# two quarters. Measured clean runs of 300-1,000 switches stayed at or under
# 0.54 (median slope over the last half); planted leaks of 1 MB a file read
# 1.23 or more.
LEAK_MB_A_SWITCH = 0.75
# Windows handles (under --wine): a steady climb of more than this a switch
# over the last half, and half of it in each of its quarters: one handle kept
# from every fourth file or more. A count that wanders with what plays (a
# decoder's threads and events come and go) moves the median slope little.
LEAK_HANDLES_A_SWITCH = 0.25


def rise(ys):
    """How fast ys climbs, per row: the median of the slopes between every
    two of (at most 60, evenly spaced) points. One step up, as when a
    Fit makes the window bigger, moves few of those slopes and so not the
    median; a steady climb moves them all."""
    step = max(1, -(-len(ys) // 60))
    pts = list(range(0, len(ys), step))
    slopes = sorted((ys[j] - ys[i]) / (j - i) for a, i in enumerate(pts) for j in pts[a + 1:])
    return slopes[len(slopes) // 2] if slopes else 0.0


def not_judged(rows):
    """What a run was too short to judge, in words for its summary."""
    n = len([r for r in rows if r.get("VmRSS")])
    said = []
    if n < 100:
        said.append("nothing on growth or speed: %d switches, it needs 100" % n)
    elif n < MEMORY_MIN_SWITCHES:
        said.append("memory not judged: %d switches, it needs %d (the player's warm-up runs for the "
                    "first few hundred)" % (n, MEMORY_MIN_SWITCHES))
    return said


# Under Wine, the player's process holds 4 descriptors for each of its
# threads (Wine's own channels to its server) and about 20 more: they follow
# the threads, not the files it opens (a 330-switch run: 4 x threads + 20 in
# 319 of 330 rows). Its Windows handles, which wine_helper.c counts, are
# what a Windows program keeps open; under Wine those are judged instead.
WINE_FDS_NOTE = ("open files not judged under Wine: the Wine process's descriptors are 4 for each thread "
                 "and about 20 more; its Windows handles are judged instead")


def moved_on_before_key(events, t_key, slack=0.05):
    """When N is pressed as a file ends by itself, the list moves on by
    itself, and a press that lands before the next file plays is that same
    move, by the player's design (MainWindow::playNext(),
    movingOnByItself()). events: mpv's events since the file began to play,
    as (t, event). The time of that file's own end (end-file, reason eof or
    error) if it came before the key (slack: the time an event takes to
    reach the soak) and the next file wasn't playing yet at the key; else
    None. N's own change ends the file with reason "stop", which never
    counts, however soon after the key it comes (on Linux about 40 ms)."""
    for t, e in reversed(events):   # the newest end: several files may have ended since
        if e.get("event") == "end-file" and e.get("reason") in ("eof", "error") and t <= t_key + slack:
            played = [u for u, f in events if f.get("event") == "playback-restart" and t < u < t_key]
            return None if played else t
    return None


def handles_not_judged(rows):
    """Under Wine, open files are left to the handles: a run whose handle
    count couldn't be read (the helper's probe failed) must say that
    neither was judged, not pass quietly."""
    rows = [r for r in rows if r.get("VmRSS")]
    if len(rows) < 100:
        return []
    have = sum(1 for r in rows if r.get("handles"))   # 0: no reading (a live process holds some)
    if have >= 0.9 * len(rows):
        return []
    return ["handles not judged: only %d of %d switches had a handle count (wine_helper.exe probe), "
            "so neither open files nor handles were judged" % (have, len(rows))]


def growth_faults(rows, open_files=True):
    """What keeps growing over a run (rows: one per switch, in order, with
    VmRSS in kB, fds, Threads and switch_ms). The warm-up of the first files
    doesn't count:

      * open files or threads (100 switches or more): the last quarter's
        highest is more than 4 above the first quarter's highest;
      * Windows handles, under Wine (100 switches or more): they still rise
        by more than LEAK_HANDLES_A_SWITCH over the last half, and by more
        than half of that in each of its two quarters;
      * memory (MEMORY_MIN_SWITCHES or more): it still rises by more than
        LEAK_MB_A_SWITCH over the last half, and by more than half of that
        in each of the last two quarters, so a steady climb and not one step
        up. A leak smaller than that per switch passes;
      * switch time: for files met in both halves, the median switch to
        each (after its forerunner ended by itself) is above twice its
        first time and 200 ms more. A run that meets fewer than 10 files
        twice says nothing on it.

    not_judged() says what a run was too short for.
    """
    rows = [r for r in rows if r.get("VmRSS")]
    if len(rows) < 100:
        return []
    q = len(rows) // 4
    first, last = rows[:q], rows[-q:]
    found = []
    for key, name in (("fds", "open files"), ("Threads", "threads"))[0 if open_files else 1:]:
        a, b = max(r[key] for r in first), max(r[key] for r in last)
        if b > a + 4:
            found.append(dict(kind="growth", msg="%s rose from at most %d to %d" % (name, a, b)))
    hs = [r["handles"] for r in rows if r.get("handles")]
    if len(hs) >= 100 and len(hs) >= 0.9 * len(rows):   # else handles_not_judged() says so
        hq = len(hs) // 4
        half, r3, r4 = rise(hs[len(hs) // 2:]), rise(hs[2 * hq:3 * hq]), rise(hs[-hq:])
        if half > LEAK_HANDLES_A_SWITCH and min(r3, r4) > LEAK_HANDLES_A_SWITCH / 2:
            found.append(dict(kind="growth", msg="handles still rising %.2f a switch over the last half "
                              "(%.2f and %.2f in its two quarters), from at most %d to %d"
                              % (half, r3, r4, max(hs[:hq]), max(hs[-hq:]))))
    if len(rows) >= MEMORY_MIN_SWITCHES:
        mb = [r["VmRSS"] / 1024 for r in rows]
        half, r3, r4 = rise(mb[len(mb) // 2:]), rise(mb[2 * q:3 * q]), rise(mb[-q:])
        if half > LEAK_MB_A_SWITCH and min(r3, r4) > LEAK_MB_A_SWITCH / 2:
            found.append(dict(kind="growth", msg="memory still rising %.2f MB a switch over the last half "
                              "(%.2f and %.2f in its two quarters), from %d MB to %d MB"
                              % (half, r3, r4, sum(mb[2 * q:3 * q]) / q, sum(mb[-q:]) / q)))

    def median(xs):
        xs = sorted(xs)
        return xs[len(xs) // 2] if xs else None

    # The same file, reached at its forerunner's end, early and late: the
    # list's order mixes kinds unevenly (sound-only files, slower to switch
    # to after a video, come last), so only a file compared with itself
    # tells a player that slows down.
    early, late = {}, {}
    n = len(rows)
    for k, r in enumerate(rows):
        if r.get("why") != "end" or r.get("switch_ms") is None or not r.get("path"):
            continue
        if k < n // 2:
            early.setdefault(r["path"], r["switch_ms"])
        else:
            late[r["path"]] = r["switch_ms"]
    both = [p for p in early if p in late]
    if len(both) >= 10:
        s1, s4 = median([early[p] for p in both]), median([late[p] for p in both])
        if s4 > 2 * s1 + 200:
            found.append(dict(kind="slow", msg="a file's end to the next file took %d ms at first, %d ms "
                              "later, for the same %d files" % (s1, s4, len(both))))
    return found


class X:
    def __init__(self, env):
        self.env = env

    def run(self, *args, check=False):
        r = subprocess.run(["xdotool"] + [str(a) for a in args], env=self.env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True)
        if check and r.returncode:
            raise RuntimeError("xdotool %s: %s" % (" ".join(map(str, args)), r.stderr.strip()))
        return r.stdout.strip()

    def window_of(self, pid, timeout=20):
        """The player's real window (not Qt's 1x1 group leader)."""
        end = now() + timeout
        while now() < end:
            for wid in self.run("search", "--onlyvisible", "--pid", pid).split():
                size = self.size(wid)
                if size and size[0] > 50 and size[1] > 50:
                    return wid
            time.sleep(0.1)
        return None

    def size(self, wid):
        """The window's own (client) size, as X has it."""
        r = subprocess.run(["xwininfo", "-id", str(wid)], env=self.env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True)
        w = re.search(r"Width: (\d+)", r.stdout)
        h = re.search(r"Height: (\d+)", r.stdout)
        return (int(w.group(1)), int(h.group(1))) if w and h else None

    def geometry(self, wid):
        out = self.run("getwindowgeometry", "--shell", wid)
        v = dict(line.split("=") for line in out.splitlines() if "=" in line)
        return int(v.get("X", 0)), int(v.get("Y", 0)), int(v.get("WIDTH", 0)), int(v.get("HEIGHT", 0))

    def focused(self):
        return self.run("getwindowfocus")

    def key(self, wid, keys):
        """A key press as a person makes it: with the window in front."""
        self.run("windowactivate", "--sync", wid)
        focus = self.focused()
        self.run("key", "--clearmodifiers", keys)
        return focus


class Ipc:
    """mpv's JSON IPC inside the app: read-only watching (events and a few
    properties), plus the app's own test hook for a picture grab."""

    def __init__(self, path, timeout=20, linux_path=lambda p: p):
        """path: a Unix socket's path, or ("127.0.0.1", port) for the Wine
        helper's bridge. linux_path turns the player's file paths (Windows
        ones under Wine) into this machine's."""
        self.linux_path = linux_path
        end = now() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_INET if isinstance(path, tuple) else socket.AF_UNIX)
                self.sock.connect(path)
                break
            except OSError:
                if now() > end:
                    raise
                time.sleep(0.1)
        self.lock = threading.Lock()
        self.events = []          # (t, event dict)
        self.replies = {}
        self.next_id = 1000
        self.props = {}           # name -> (t, value) of the last change
        self.closed = False
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()
        for i, name in enumerate(("path", "pause", "volume", "eof-reached", "idle-active")):
            self.send({"command": ["observe_property", i + 1, name]})

    def _read(self):
        buf = b""
        while True:
            try:
                data = self.sock.recv(65536)
            except OSError:
                data = b""
            if not data:
                self.closed = True
                return
            buf += data
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                t = now()
                with self.lock:
                    if "request_id" in msg and "event" not in msg:
                        self.replies[msg["request_id"]] = msg
                    elif msg.get("event") == "property-change":
                        if msg.get("name") == "path" and msg.get("data"):
                            msg["data"] = self.linux_path(msg["data"])
                        self.props[msg.get("name")] = (t, msg.get("data"))
                        self.events.append((t, msg))
                    elif "event" in msg:
                        self.events.append((t, msg))

    def send(self, obj):
        try:
            self.sock.sendall((json.dumps(obj) + "\n").encode())
        except OSError:
            self.closed = True

    def get(self, name, timeout=2.0):
        with self.lock:
            rid = self.next_id
            self.next_id += 1
        self.send({"command": ["get_property", name], "request_id": rid})
        end = now() + timeout
        while now() < end:
            with self.lock:
                if rid in self.replies:
                    r = self.replies.pop(rid)
                    if r.get("error") != "success":
                        return None
                    return self.linux_path(r["data"]) if name == "path" and r.get("data") else r.get("data")
            time.sleep(0.01)
        raise TimeoutError(name)

    def since(self, t0, name=None):
        with self.lock:
            return [(t, e) for t, e in self.events if t >= t0 and (name is None or e.get("event") == name)]

    def wait(self, name, t0, timeout, pred=None):
        end = now() + timeout
        while now() < end:
            for t, e in self.since(t0, name):
                if pred is None or pred(e):
                    return t, e
            time.sleep(0.01)
        return None, None


def picture_ok(path):
    from PIL import Image, ImageStat
    img = Image.open(path).convert("L")
    st = ImageStat.Stat(img)
    return st.mean[0] > 20 and st.stddev[0] > 8, round(st.mean[0], 1)


# ------------------------------------------------------------------ Wine

def win_path(p):
    """Wine maps this machine's root to drive Z:. A path of this (Linux)
    machine's, so read as one wherever this runs (on Windows, os.path would
    put a drive in front)."""
    return "Z:" + posixpath.abspath(p).replace("/", "\\")


def linux_path(p):
    """A path as the Windows player names it (Z:\\x\\y or Z:/x/y), as this
    machine's; any other path as it is."""
    m = re.match(r"^[Zz]:[\\/](.*)$", p or "")
    return "/" + m.group(1).replace("\\", "/") if m else p


class WineSide:
    """tests/soak/wine_helper.c, run under Wine: the bridge to mpv's named
    pipe, and a probe of the player's Windows handles."""

    def __init__(self, helper, env, spawn):
        self.helper, self.env, self.spawn = helper, env, spawn
        self.probe = None

    def bridge(self, pipe):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        p = self.spawn(["wine", self.helper, "bridge", pipe, str(port)], env=self.env,
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        if not line_within(p.stdout, 60).startswith("listening"):
            raise SystemExit("the Wine helper's bridge didn't start")
        return ("127.0.0.1", port)

    def numbers(self, image="VideoPlayer.exe"):
        """The player's Windows-side numbers (handles, threads, and memory as
        Wine reports it); {} if they can't be read. With two players running
        (a second start handing its files over), the bigger one's."""
        try:
            if self.probe is None or self.probe.poll() is not None:
                self.probe = self.spawn(["wine", self.helper, "probe"], env=self.env, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            self.probe.stdin.write(image + "\n")
            self.probe.stdin.flush()
            line = line_within(self.probe.stdout, 30)
            found = json.loads(line) if line else []
        except (OSError, ValueError):
            return {}
        if not found:
            return {}
        p = max(found, key=lambda d: d.get("working_set_kb") or 0)
        return dict(handles=p.get("handles_in_table"), win_threads=p.get("threads"),
                    win_private_kb=p.get("pagefile_kb"), win_procs=len(found))


def linux_pid_of(image, after, timeout=60):
    """The Linux process Wine runs a Windows program as (by its name, which
    Wine gives the process), started after `after` (a set of pids)."""
    end = now() + timeout
    while now() < end:
        r = subprocess.run(["pgrep", "-x", image[:15]], stdout=subprocess.PIPE, text=True)
        pids = [int(p) for p in r.stdout.split() if int(p) not in after]
        if pids:
            return max(pids)
        time.sleep(0.2)
    return None


# ------------------------------------------------------------ drop folder

def make_drop_folder(folder, ffmpeg="ffmpeg"):
    """A second folder for the drop: 24 clips of 3-6 s in other sizes and
    shapes than the format clips (wide, tall, square, odd), a few formats."""
    os.makedirs(folder, exist_ok=True)
    sizes = [(1920, 1080), (1280, 720), (3840, 1600), (720, 1280), (1080, 1920), (800, 800),
             (640, 480), (2560, 1080), (480, 640), (1440, 1080), (352, 288), (1000, 400)]
    kinds = [("mp4", ["-c:v", "libx264", "-preset", "ultrafast", "-c:a", "aac"]),
             ("mkv", ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-c:a", "libopus"]),
             ("webm", ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-c:a", "libvorbis"]),
             ("mov", ["-c:v", "mpeg4", "-q:v", "5", "-c:a", "aac"])]
    n = 0
    for i, (w, h) in enumerate(sizes):
        for j in range(2):
            ext, codec = kinds[(i + j) % len(kinds)]
            dur = 3 + (i + j) % 4
            out = os.path.join(folder, "drop %02d %dx%d.%s" % (n + 1, w, h, ext))
            n += 1
            if os.path.exists(out):
                continue
            subprocess.run([ffmpeg, "-v", "error", "-y",
                            "-f", "lavfi", "-i", "testsrc2=size=%dx%d:rate=25:duration=%d" % (w, h, dur),
                            "-f", "lavfi", "-i", "sine=frequency=%d:duration=%d" % (300 + 40 * n, dur),
                            "-shortest", "-pix_fmt", "yuv420p"] + codec + [out], check=True)
    return n


# ------------------------------------------------------------------ main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app")
    ap.add_argument("--clips", help="a folder made by tests/formats/generate_clips.py")
    ap.add_argument("--drop-folder")
    ap.add_argument("--make-drop-folder", metavar="DIR", help="make the drop folder, then stop")
    ap.add_argument("--drag-source", help="tests/tools/folder_walk/drag_source.cpp, built")
    ap.add_argument("--switches", type=int, default=300)
    ap.add_argument("--out", default="soak-out")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--limit", type=float, default=5.0, help="seconds a switch may take before it counts as stuck")
    ap.add_argument("--display", default=":%d" % (60 + os.getpid() % 30))
    ap.add_argument("--fit-at", default="40,130,230", help="switches where W (Fit) is pressed")
    ap.add_argument("--resize-at", type=int, default=85, help="switch where the window is resized by hand")
    ap.add_argument("--drop-at", type=int, default=0, help="switch of the folder drop (0: half way)")
    ap.add_argument("--app-env", action="append", default=[], metavar="NAME=VALUE",
                    help="an environment variable for the player (e.g. VP_MPV_LOG=v)")
    ap.add_argument("--quick", action="store_true", help="a short run: fewer pauses between steps")
    ap.add_argument("--wine", action="store_true",
                    help="--app is the Windows build's VideoPlayer.exe, run under Wine (WINEPREFIX)")
    ap.add_argument("--wine-helper", help="tests/soak/wine_helper.c, built for Windows (with --wine)")
    ap.add_argument("--auto-fit", action="store_true",
                    help="start with Fit Every Video Automatically turned on (the person's choice): a video may "
                         "change the window's size, and at each Fit press on a playing video, Fit must change "
                         "nothing (auto-fit already made it that size)")
    ap.add_argument("--plant-auto-fit", action="store_true",
                    help="turn Fit Every Video Automatically on but judge by Keep my size: a check that the "
                         "size rule catches a player that fits every video (it must report size faults)")
    args = ap.parse_args()

    if args.make_drop_folder:
        print("made %d clips in %s" % (make_drop_folder(args.make_drop_folder), args.make_drop_folder))
        return 0
    for need in ("app", "clips", "drop_folder", "drag_source") + (("wine_helper",) if args.wine else ()):
        if not getattr(args, need):
            ap.error("--%s is needed" % need.replace("_", "-"))

    rng = random.Random(args.seed)
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="vp-soak-")
    clips = os.path.abspath(args.clips)
    drop_folder = os.path.abspath(args.drop_folder)
    fit_at = {int(s) for s in args.fit_at.split(",") if s}
    drop_at = args.drop_at or args.switches // 2

    # What each format clip is, to know video from sound and the files
    # meant to be refused (damaged ones the player skips with a message).
    manifest = json.load(open(os.path.join(clips, "manifest.json")))
    kind_of = {}
    for c in manifest["clips"]:
        kind_of[os.path.join(clips, c["file"])] = "refused" if c.get("expect") == "refused" else c["kind"]
    for c in manifest.get("controls", []):
        kind_of[os.path.join(clips, c["file"])] = "refused"
    for name in os.listdir(drop_folder):
        kind_of[os.path.join(drop_folder, name)] = "video"

    env = dict(os.environ, DISPLAY=args.display, LP_NUM_THREADS="0", XDG_RUNTIME_DIR=work)
    env.pop("WAYLAND_DISPLAY", None)
    procs = []

    def spawn(cmd, **kw):
        p = subprocess.Popen(cmd, env=kw.pop("env", env), **kw)
        procs.append(p)
        return p

    faults = []
    switches = []
    log = open(os.path.join(out, "switches.jsonl"), "w")
    notes = open(os.path.join(out, "steps.log"), "w")

    def note(msg):
        line = "%8.2f %s" % (now() - t_start, msg)
        notes.write(line + "\n")
        notes.flush()

    def fault(kind, msg, **extra):
        f = dict(kind=kind, msg=msg, switch=len(switches), t=round(now() - t_start, 2), **extra)
        faults.append(f)
        note("FAULT %s: %s" % (kind, msg))
        print("FAULT", kind, msg, file=sys.stderr)

    t_start = now()
    x = X(env)
    try:
        spawn(["Xvfb", args.display, "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if subprocess.run(["xdpyinfo"], env=env, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0:
                break
            time.sleep(0.05)
        spawn(["openbox"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        spawn(["pulseaudio", "--daemonize=no", "--exit-idle-time=-1", "-n", "--realtime=no",
               "--high-priority=no", "-L", "module-null-sink", "-L", "module-native-protocol-unix"],
              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = now() + 10
        while subprocess.run(["pactl", "info"], env=env, stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL).returncode != 0:
            if now() > end:
                raise SystemExit("the stand-in PulseAudio server didn't start")
            time.sleep(0.1)
        time.sleep(0.5)

        sock = os.path.join(work, "mpv.sock")
        settings = os.path.join(work, "settings")
        as_app = win_path if args.wine else (lambda p: p)   # a path as the player takes it
        app_env = dict(env, VP_SETTINGS_DIR=as_app(settings), VP_INSTANCE_KEY="vp-soak-" + uuid.uuid4().hex[:10],
                       VP_STARTUP_LOG=as_app(os.path.join(out, "startup.log")))
        app_env.update(kv.split("=", 1) for kv in args.app_env)
        if args.auto_fit or args.plant_auto_fit:
            # As the menu item saves it (MainWindow.cpp, kAutoFitKey), in
            # the INI file that VP_SETTINGS_DIR gives the player.
            os.makedirs(os.path.join(settings, "VideoPlayer"), exist_ok=True)
            with open(os.path.join(settings, "VideoPlayer", "Video Player.ini"), "w") as f:
                f.write("[view]\nautoFit=true\n")
        if args.wine:
            # The Windows player plays through Windows' own sound output,
            # which Wine sends to the stand-in PulseAudio. Its console
            # lines ("Playing N/M") reach no pipe or file under Wine, not
            # even with QT_FORCE_STDERR_LOGGING or Wine's debugstr channel:
            # at_list_end() asks the player instead. mpv's own log goes to a
            # file.
            pipe = "vp-soak-" + uuid.uuid4().hex[:10]
            wine_side = WineSide(os.path.abspath(args.wine_helper), env, spawn)
            app_cmd = ["wine", os.path.abspath(args.app), "--test-hooks",
                       "--mpv-option", "input-ipc-server=\\\\.\\pipe\\" + pipe,
                       "--mpv-option", "log-file=" + win_path(os.path.join(out, "mpv.log"))]
            starter = app_cmd[:2]
            before = set(int(p) for p in subprocess.run(["pgrep", "-x", "VideoPlayer.exe"], stdout=subprocess.PIPE,
                                                        text=True).stdout.split())
        else:
            # ao=pulse: the stand-in sound card is PulseAudio. Left to choose,
            # the engine tries PipeWire first, finds none, and on Ubuntu 26.04's
            # libmpv (mpv 0.41, PipeWire 1.6) can freeze for good while it gives
            # up (docs/sound-output.md). The app itself names no output.
            app_cmd = [os.path.abspath(args.app), "--test-hooks", "--mpv-option", "ao=pulse",
                       "--mpv-option", "input-ipc-server=" + sock]
            starter = app_cmd[:1]
        err = open(os.path.join(out, "player-stderr.log"), "wb")
        app = spawn(app_cmd + [as_app(clips)], env=app_env, stdout=subprocess.DEVNULL, stderr=err)
        pid = linux_pid_of("VideoPlayer.exe", before) if args.wine else app.pid
        if not pid:
            raise SystemExit("the player didn't start")
        wid = x.window_of(pid, 60 if args.wine else 20)
        if not wid:
            raise SystemExit("the player's window didn't show")
        ipc = Ipc(wine_side.bridge(pipe), 60, linux_path) if args.wine else Ipc(sock)
        t_first, _ = ipc.wait("playback-restart", t_start, 60 if args.wine else 20)
        if not t_first:
            raise SystemExit("the first file never played")
        time.sleep(1.0)
        expected = x.size(wid)
        first_size = expected
        note("window %s, first size %s" % (wid, expected))
        base = proc_numbers(pid)
        if args.wine:
            base.update(wine_side.numbers())

        # --- the evening -------------------------------------------------
        t_trigger, trigger = t_first, "start"
        last_restart = t_first
        resized = dropped = False
        reopened = 0
        grabs = 0
        stop_reason = None
        current = ipc.props.get("path", (0, None))[1]
        err_path = os.path.join(out, "player-stderr.log")
        next_probe = None   # under Wine: when at_list_end() pressed Next and a file started

        def at_list_end():
            """Whether the file that ended was the list's last, by the
            player's own "Playing N/M" line: a player that stops anywhere
            else is stuck, not done.

            Under Wine the player's console lines reach no file, so the
            player is asked as a person would find out: Next, which at the
            list's last file starts nothing. A file that starts means the
            player had stopped mid-list (next_probe is then when Next was
            pressed); a player that ignores Next too is caught when the folder
            is opened again and nothing plays."""
            nonlocal next_probe
            if args.wine:
                t_n = now()
                x.key(wid, "n")
                ts, _ = ipc.wait("start-file", t_n - 0.05, args.limit)
                if ts:
                    next_probe = t_n
                    return False, "Next started a file"
                return True, "Next starts nothing"
            last = None
            with open(err_path, "rb") as f:
                for line in f.read().decode("utf-8", "replace").splitlines():
                    m = re.search(r"Playing (\d+)/(\d+): ", line)
                    if m:
                        last = (int(m.group(1)), int(m.group(2)))
            return last is not None and last[0] == last[1], last

        def wait_switch(t0, timeout):
            """The next file's start after t0, and its playback restart."""
            ts, e = ipc.wait("start-file", t0, timeout)
            if not ts:
                return None, None, (None, None)
            tr, _ = ipc.wait("playback-restart", ts, timeout)
            # A refused file ends with an error before anything plays. A file
            # that plays is measured now, while it plays: waiting for its end
            # would let a short one end and the next start meanwhile.
            ends = [(t, e) for t, e in ipc.since(ts, "end-file") if tr is None or t <= tr]
            te, ee = ends[0] if ends else (None, None)
            return ts, tr, (te, ee)

        def measure(i, why, t0, t_play, path, extra=None):
            nonlocal expected
            size = x.size(wid)
            nums = proc_numbers(pid) or {}
            if args.wine:
                nums.update(wine_side.numbers())
            row = dict(i=i, why=why, t=round(now() - t_start, 2), path=os.path.relpath(path, "/") if path else None,
                       kind=kind_of.get(path, "?"), switch_ms=round((t_play - t0) * 1000) if t_play else None,
                       size=size, expected=expected, **nums)
            if extra:
                row.update(extra)
            if args.auto_fit:
                expected = size   # a video may fit the window to itself: judged at the Fit presses
            elif size and expected and (abs(size[0] - expected[0]) > 1 or abs(size[1] - expected[1]) > 1):
                fault("size", "window %dx%d, the person's size %dx%d" % (size + expected), path=row["path"])
                row["drift"] = True
                expected = size   # count each drift once
            log.write(json.dumps(row) + "\n")
            log.flush()
            switches.append(row)
            return row

        i = 0
        measure(0, "start", t_start, t_first, current)
        while i < args.switches:
            if app.poll() is not None:
                fault("stuck", "the player ended (exit %s)" % app.returncode)
                break
            i += 1
            try:
                path = ipc.get("path")
            except TimeoutError:
                path = ipc.props.get("path", (0, None))[1]
            kind = kind_of.get(path, "?")
            # Pick what the person does with this file.
            act = "end"
            if i == drop_at and not dropped:
                act = "drop"
            elif i in fit_at:
                act = "fit"
            elif i == args.resize_at and not resized:
                act = "resize"
            elif i % 5 == 1:
                act = "next"
            elif i % 13 == 6:
                act = "previous"
            elif i % 7 == 3:
                act = "seek-forward"
            elif i % 11 == 5:
                act = "pause"
            elif i % 9 == 4:
                act = "seek-back"
            elif i % 6 == 2:
                act = "volume"
            extra = {}
            t0 = now()
            if act == "next":
                time.sleep(rng.uniform(0.2, 0.9))
                t0 = now()
                extra["focus"] = x.key(wid, "n")
                trigger = "N"
                # A short file may end while the person reaches for N, and
                # the press is then that same move (moved_on_before_key()).
                # Timed from the key, the switch would run on to the end of
                # the next file (seconds, past --limit for a long one): time
                # it from the file's own end, as a file that ends by itself.
                time.sleep(0.1)   # an end just before the key reaches the soak
                ended = moved_on_before_key(ipc.since(last_restart), t0)
                if ended is not None:
                    t0 = ended
                    trigger = "end, N pressed as the list moved on"
            elif act == "previous":
                time.sleep(rng.uniform(0.2, 0.6))
                t0 = now()
                x.key(wid, "b")
                trigger = "B"
            elif act == "fit":
                time.sleep(0.4)
                before = x.size(wid)
                x.key(wid, "w")
                time.sleep(2.0)
                expected = x.size(wid)
                note("Fit: %s -> %s" % (before, expected))
                extra["fit"] = [before, expected]
                try:
                    still = ipc.get("path")   # the same file, so no new video fitted meanwhile
                except TimeoutError:
                    still = None
                playing_video = (kind == "video" and not ipc.props.get("idle-active", (0, None))[1]
                                 and still == path and not ipc.since(t0, "start-file"))
                if args.auto_fit and playing_video and before and expected and (
                        abs(before[0] - expected[0]) > 1 or abs(before[1] - expected[1]) > 1):
                    fault("size", "Fit Every Video Automatically is on, yet Fit changed the window %dx%d -> %dx%d"
                          % (before + expected), path=path)
                trigger = "end after Fit"
            elif act == "resize":
                time.sleep(0.3)
                want = (1100, 640) if expected[0] < 1100 else (820, 500)
                x.run("windowsize", "--sync", wid, want[0], want[1])
                time.sleep(1.5)
                expected = x.size(wid)
                resized = True
                note("resize asked %s, got %s" % (want, expected))
                extra["resize"] = [want, expected]
                trigger = "end after resize"
            elif act == "drop":
                lst = os.path.join(work, "drop.txt")
                with open(lst, "w") as f:
                    f.write(drop_folder + "\n")
                src = spawn([args.drag_source, lst], stdout=subprocess.PIPE, text=True)
                if not line_within(src.stdout, 10).startswith("ready"):
                    raise SystemExit("the drag source didn't start")
                swid = x.window_of(src.pid)
                # Beside the player, never under it: the press must land on
                # the source (a file manager's window next to the player).
                wx, wy, ww, wh = x.geometry(wid)
                x.run("windowmove", "--sync", swid, min(wx + ww + 40, 1700), max(wy, 40))
                x.run("windowactivate", "--sync", swid)
                sx, sy, sw, sh = x.geometry(swid)
                if sx < wx + ww and sy < wy + wh and sx + sw > wx and sy + sh > wy:
                    x.run("windowmove", "--sync", swid, 1700, 900)
                    sx, sy, sw, sh = x.geometry(swid)
                wx, wy, ww, wh = x.geometry(wid)
                sx, sy = sx + sw // 2, sy + sh // 2
                tx, ty = wx + ww // 4, wy + wh // 2        # the left half: "Play now"
                x.run("mousemove", "--sync", sx, sy)
                x.run("mousedown", 1)
                time.sleep(0.2)
                for k in range(1, 11):
                    x.run("mousemove", sx + (tx - sx) * k // 10, sy + (ty - sy) * k // 10)
                    time.sleep(0.05)
                time.sleep(0.4)
                t0 = now()
                x.run("mouseup", 1)
                said = line_within(src.stdout, 15).strip()       # "drag started"
                if said.startswith("drag started"):
                    said = line_within(src.stdout, 15).strip()   # "drag ended <action>"
                extra["drag_source"] = said
                if not extra["drag_source"].startswith("drag ended"):
                    fault("stuck", "the drop didn't finish (drag source: %r)" % extra["drag_source"])
                x.run("mousemove", wx + ww // 2, wy + wh // 2)
                dropped = True
                trigger = "drop"
            elif act in ("seek-forward", "seek-back", "pause", "volume"):
                time.sleep(rng.uniform(0.2, 0.5))
                if act == "seek-forward":
                    x.key(wid, "Right")
                elif act == "seek-back":
                    x.key(wid, "Left")
                elif act == "volume":
                    v0 = ipc.props.get("volume", (0, None))[1]
                    x.key(wid, "ctrl+Down")
                    time.sleep(0.3)
                    x.key(wid, "ctrl+Up")
                    time.sleep(0.3)
                    extra["volume"] = [v0, ipc.props.get("volume", (0, None))[1]]
                elif ipc.props.get("idle-active", (0, None))[1]:
                    extra["paused"] = None   # nothing plays: Space would start the list again
                else:
                    x.key(wid, "space")
                    t_p, _ = ipc.wait("property-change", now() - 0.3, 3,
                                      lambda e: e.get("name") == "pause" and e.get("data") is True)
                    time.sleep(1.2)
                    x.key(wid, "space")
                    t_u, _ = ipc.wait("property-change", now() - 0.3, 3,
                                      lambda e: e.get("name") == "pause" and e.get("data") is False)
                    extra["paused"] = bool(t_p) and bool(t_u)
                    if not (t_p and t_u):
                        fault("stuck", "Space didn't pause and play again (%s, %s)" % (bool(t_p), bool(t_u)),
                              path=path)
                trigger = "end after " + act
            else:
                trigger = "end"

            if act in ("end", "fit", "resize", "seek-forward", "seek-back", "pause", "volume"):
                # The file plays to its end; the clock must move meanwhile.
                t_wait = now()
                duration = 0
                try:
                    duration = ipc.get("duration") or 0
                    pos0 = ipc.get("time-pos")
                except TimeoutError:
                    fault("stuck", "mpv didn't answer", path=path)
                    pos0 = None
                te, ee = ipc.wait("end-file", last_restart, max(duration, 1) + args.limit + 5)
                if not te:
                    still = ipc.get("time-pos") if not ipc.closed else None
                    paused = ipc.props.get("pause", (0, None))[1]
                    at_end = ipc.props.get("eof-reached", (0, None))[1]
                    stopped = at_end or ipc.props.get("idle-active", (0, None))[1]
                    last_one, pos = at_list_end() if stopped or not args.wine else (False, None)
                    if stopped and last_one:
                        stop_reason = "list end"
                    elif stopped:
                        fault("stuck", "playback stopped after file %s; no next file"
                              % (pos if isinstance(pos, str) else "%s of %s" % (pos or ("?", "?"))), path=path)
                        if next_probe:
                            t0, next_probe = next_probe, None
                        else:
                            x.key(wid, "n")
                            t0 = now()
                        trigger = "N after stuck"
                    else:
                        fault("stuck", "no end of the file after %.1f s (clock %s -> %s, paused %s)"
                              % (now() - t_wait, pos0, still, paused), path=path)
                        x.key(wid, "n")
                        t0 = now()
                        trigger = "N after stuck"
                else:
                    t0 = te
                    if ee.get("reason") not in ("eof", "error"):
                        extra["end_reason"] = ee.get("reason")
            if stop_reason == "list end":
                # Open the folder again from outside, as a second
                # double-click does: the running player plays it.
                if reopened >= 50:
                    note("list ended; stop")
                    break
                reopened += 1
                note("list ended; the folder is opened again from outside (%d)" % reopened)
                t0 = now()
                subprocess.run(starter + [as_app(clips)], env=dict(app_env, WINEDEBUG="-all"),
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
                trigger = "opened again"
                stop_reason = None

            ts, tr, (te_err, ee_err) = wait_switch(t0 - 0.05, args.limit)
            if not ts:
                # The list's end: its last file held on its last frame, or,
                # when that file couldn't play, nothing left to play.
                at_end = ipc.props.get("eof-reached", (0, None))[1] or ipc.props.get("idle-active", (0, None))[1]
                if at_end and act != "drop" and at_list_end()[0]:
                    stop_reason = "list end"
                    i -= 1
                    continue
                fault("stuck", "no next file within %.1f s of %s" % (args.limit, trigger), path=path)
                # Do the controls still answer?
                if next_probe:
                    ts, tr, _ = wait_switch(next_probe - 0.05, args.limit)
                    next_probe = None
                else:
                    x.key(wid, "n")
                    ts, tr, _ = wait_switch(now() - 0.05, args.limit)
                if not ts:
                    fault("stuck", "N doesn't start a file either; giving up")
                    break
            # What plays now, asked of mpv (its change events can lag behind
            # a quick run of short files).
            try:
                new_path = ipc.get("path") or ipc.props.get("path", (0, None))[1]
            except TimeoutError:
                new_path = ipc.props.get("path", (0, None))[1]
            refused = kind_of.get(new_path) == "refused" or (
                ee_err and ee_err.get("reason") == "error" and (not tr or te_err < tr))
            if not tr and not refused:
                fault("stuck", "%s started but never played" % new_path, path=new_path)
            last_restart = tr or ts
            # Let the size settle, as a person would look.
            time.sleep(0.25 if args.quick else 0.5)
            pic = None
            if kind_of.get(new_path) == "video" and tr and (i % 5 == 0):
                # The picture the person sees, by the app's own grab. Between
                # two files mpv draws nothing for a moment (black), so a grab
                # that a file change overlapped is taken again; only a black
                # picture of a file still playing counts.
                for attempt in range(3):
                    if ipc.get("path") != new_path:
                        extra["moved_on_before_grab"] = True   # a short file ended meanwhile
                        break
                    grab = os.path.join(work, "grab%d-%d.png" % (i, attempt))
                    t_send = now()
                    ipc.send({"command": ["script-message", "vp-test-grab", as_app(grab)]})
                    tg, eg = ipc.wait("client-message", t_send, 5,
                                      lambda e: "vp-test-grab-done" in e.get("args", [])
                                      and as_app(grab) in e.get("args", []))
                    if not (tg and "ok" in eg.get("args", []) and os.path.exists(grab)):
                        fault("picture", "the app's picture grab didn't answer", path=new_path)
                        break
                    ok, pic = picture_ok(grab)
                    changing = (ipc.since(t_send - 0.3, "start-file") or ipc.since(t_send - 0.3, "end-file")
                                or ipc.get("path") != new_path)
                    if ok:
                        grabs += 1
                        break
                    if changing:
                        extra.setdefault("black_between_files", 0)
                        extra["black_between_files"] += 1
                        break
                    # What X shows of the window right now (what the person
                    # sees), and what mpv says of its picture.
                    wx, wy, ww, wh = x.geometry(wid)
                    shot = os.path.join(out, "black-%d-%d-screen.png" % (i, attempt))
                    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "x11grab", "-video_size",
                                    "%dx%d" % (ww, wh), "-i", "%s+%d,%d" % (args.display, wx, wy),
                                    "-frames:v", "1", shot], env=env)
                    seen = picture_ok(shot)[1] if os.path.exists(shot) else None
                    state = {}
                    for prop in ("time-pos", "eof-reached", "vo-configured", "core-idle", "pause",
                                 "vid", "video-params", "estimated-frame-number"):
                        try:
                            state[prop] = ipc.get(prop)
                        except TimeoutError:
                            state[prop] = "no answer"
                    extra.setdefault("black_grabs", []).append(dict(attempt=attempt, grab=pic, screen=seen,
                                                                    t=round(now() - t_start, 2), mpv=state))
                    if attempt == 2:
                        fault("picture", "the picture is black or flat (mean %s, screen %s)" % (pic, seen),
                              path=new_path)
                        shutil.copy(grab, os.path.join(out, "black-%d.png" % i))
                    time.sleep(0.3)
            extra["picture_mean"] = pic
            row = measure(i, trigger, t0, tr, new_path, extra)
            if row["switch_ms"] is not None and row["switch_ms"] > args.limit * 1000:
                fault("stuck", "switch took %d ms" % row["switch_ms"], path=row["path"])

        # --- quit, and start again: the size is back ---------------------
        sized_before_quit = x.size(wid)
        t_q = now()
        x.key(wid, "ctrl+q")
        try:
            app.wait(10)
        except subprocess.TimeoutExpired:
            fault("stuck", "Ctrl+Q didn't quit within 10 s")
            app.kill()
        quit_s = now() - t_q
        if quit_s > 5:
            fault("stuck", "quitting took %.1f s" % quit_s)
        if args.wine:
            before = set(int(p) for p in subprocess.run(["pgrep", "-x", "VideoPlayer.exe"], stdout=subprocess.PIPE,
                                                        text=True).stdout.split())
        app2 = spawn(starter, env=app_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        pid2 = linux_pid_of("VideoPlayer.exe", before) if args.wine else app2.pid
        wid2 = x.window_of(pid2, 60 if args.wine else 20) if pid2 else None
        time.sleep(1.5)
        size_after = x.size(wid2) if wid2 else None
        if size_after != sized_before_quit:
            fault("size", "after a restart the window is %s, it was %s" % (size_after, sized_before_quit))
        if wid2:
            x.key(wid2, "ctrl+q")
        try:
            app2.wait(10)
        except subprocess.TimeoutExpired:
            app2.kill()

        # --- summary -----------------------------------------------------
        rows = [r for r in switches if r["i"] > 0]
        half = len(rows) // 2

        def series(key):
            return [r[key] for r in rows if r.get(key) is not None]

        def trend(key, per=100):
            pts = [(r["i"], r[key]) for r in rows[half:] if r.get(key) is not None]
            return round(slope([p[0] for p in pts], [p[1] for p in pts]) * per, 2) if pts else None

        by_why = {}
        for r in rows:
            if r["switch_ms"] is not None:
                by_why.setdefault(r["why"], []).append(r["switch_ms"])
        first_q = [r["switch_ms"] for r in rows[:len(rows) // 4] if r["why"] == "end" and r["switch_ms"]]
        last_q = [r["switch_ms"] for r in rows[-len(rows) // 4:] if r["why"] == "end" and r["switch_ms"]]
        for f in growth_faults(rows, open_files=not args.wine):
            fault(f["kind"], f["msg"])
        unjudged = not_judged(rows) + ([WINE_FDS_NOTE] if args.wine and len(rows) >= 100 else [])
        if args.wine:
            unjudged += handles_not_judged(rows)
        for said in unjudged:
            note("NOT JUDGED: " + said)
            print("NOT JUDGED:", said, file=sys.stderr)
        summary = dict(not_judged=unjudged,
            switches=len(rows), faults=len(faults), fault_kinds=sorted({f["kind"] for f in faults}),
            minutes=round((now() - t_start) / 60, 1), first_size=first_size, last_size=sized_before_quit,
            size_after_restart=size_after, quit_s=round(quit_s, 2), reopened=reopened, grabs=grabs,
            rss_mb=dict(start=round(base["VmRSS"] / 1024), min=round(min(series("VmRSS")) / 1024),
                        max=round(max(series("VmRSS")) / 1024), end=round(rows[-1]["VmRSS"] / 1024),
                        slope_mb_per_100_second_half=round(trend("VmRSS") / 1024, 2)),
            fds=dict(start=base["fds"], min=min(series("fds")), max=max(series("fds")), end=rows[-1]["fds"],
                     slope_per_100_second_half=trend("fds")),
            threads=dict(start=base["Threads"], min=min(series("Threads")), max=max(series("Threads")),
                         end=rows[-1]["Threads"], slope_per_100_second_half=trend("Threads")),
            handles=dict(start=base.get("handles"), min=min(series("handles")), max=max(series("handles")),
                         end=rows[-1].get("handles"), slope_per_100_second_half=trend("handles"))
            if series("handles") else None,
            switch_ms={k: dict(n=len(v), median=round(statistics.median(v)), max=max(v)) for k, v in by_why.items()},
            end_switch_ms_first_quarter=round(statistics.median(first_q)) if first_q else None,
            end_switch_ms_last_quarter=round(statistics.median(last_q)) if last_q else None,
            end_switch_slope_ms_per_100=trend("switch_ms"),
        )
        json.dump(summary, open(os.path.join(out, "summary.json"), "w"), indent=1)
        json.dump(faults, open(os.path.join(out, "faults.json"), "w"), indent=1)
        print(json.dumps(summary, indent=1))
        return 1 if faults else 0
    finally:
        for p in reversed(procs):
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
