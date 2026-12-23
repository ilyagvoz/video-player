#!/usr/bin/env python3
"""Does the window stay alive with a skip key held, and does a film come back
after its disk was pulled out?

A tool for the PC and the Mac, not run on CI. It needs nobody at the
computer. It makes its own clips and its own small disk, plays them in the
app with --test-hooks, a settings folder of its own and no sound, and takes
the disk away while the film plays. Four parts:

- keys: a 4K HEVC .ts of 40 s. Right held to the film's end and Left held
  back to its start, 30 presses a second, three rounds, playing and paused:
  each press is the hook "vp-test-skip", which does what the key does. How
  long does the window not answer? Windows only: there the window itself can
  be asked from outside (SendMessageTimeout). A question that goes through
  the app's player, as in the next part on the Mac, also waits for the
  player, which is busy with the skips: 0.4 s, also with nothing wrong.
- disk: an 8K film on a disk of this script's own: an ISO file, mounted, on
  Windows, a disk image on the Mac. Neither should need an administrator.
  The disk is taken away while the film plays and comes back after 3 s; the
  same while it is paused; and it is taken away for good. The film must play
  on from the same place, and in the last case the next film must start
  after about 20 s. The app must answer all along.
- saved: a film is saved again while the app has it open, as an editing
  program does it: written over, or put in its place under its name. Does this
  computer let the other program save? The part says so. Where it does, Left at
  the film's end must play the new version; where not, the old one.
- black: a note only, unless the app breaks. The flat VR view is taken off and
  put back as V does it on these computers: is the window black for a moment?

The last line is the verdict: "PASS", "FAIL: <why>" or "NOT CHECKED: <why>",
and each part has such a line of its own. Exit code 0 for PASS only. On the Mac
run "disk", "saved" and "black" by themselves: "keys" is not checked there.

    python3 tests/formats/hold_and_unplug.py --app PATH/TO/VideoPlayer
        [--libmpv PATH/TO/libmpv-2.dll] [--only keys|disk|saved|black]
    python3 tests/formats/hold_and_unplug.py --clean-up

Needs FFmpeg, or --libmpv, for the clips (kept in --work and --vr-work, about
400 MB), and Pillow for "black" (the local builds' deps/venv has it).

It touches only what it made itself. Each run has a folder of its own in
--work, with a random name, and one for the app in the temporary folder. The
disk is an image in the first, and is taken out by that file's path, never by
its label, its letter or its folder in /Volumes, which another disk could
have. The player is the one it started. Everything is cleaned up at the end,
also after Ctrl+C or a polite kill. Where this script is killed outright,
Windows ends its player with it; a disk still in, and on a Mac the player, are
found by those folders and cleaned up by the next run, or by --clean-up, which
does nothing else. One run at a time: a second one says so and touches nothing.
"""
import argparse
import contextlib
import glob
import os
import plistlib
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import measure_vr  # noqa: E402
from play_clips import IS_WINDOWS, IpcError, connect_ipc, wait_for_grab  # noqa: E402

IS_MAC = sys.platform == "darwin"
DATA = os.path.join(os.path.dirname(HERE), "data")
NEXT_FILM = os.path.join(DATA, "clip_30s.mp4")

# The film for the keys. A transport stream has no index: the hardest to skip in.
KEYS_W, KEYS_H, KEYS_FPS, KEYS_SECONDS, KEYS_RATE = 3840, 2160, 30, 40, "60M"
KEY_EVERY = 1 / 30   # as a held key repeats
KEY_SKIP = 5         # seconds, as Left and Right
KEY_HOLD = 3.0       # each way: longer than the film takes, so it is also held at the end
# On Linux the window stood still for 200 to 1300 ms before #673, and for 50 ms
# after it, once 145 ms.
STILL_LIMIT = 0.150

RUN_LIMIT = 240      # one run of the app; past it, it is ended
SPACE = 3e9          # what --work's drive must have free: the clips, the disk and room to spare


class Fail(Exception):
    """The player did something wrong."""


class NotChecked(Exception):
    """This computer, or this script, can't show whether it does."""


class Stopped(BaseException):
    """Someone stopped this script. Not an Exception, so that only the clean-up acts on it."""


class Stop:
    """Turns the first Ctrl+C, or polite kill, into Stopped; the clean-up then goes on in peace."""

    def __init__(self):
        self.by = None
        self.raised = False
        self.held = 0

    def listen(self):
        for name in ("SIGINT", "SIGTERM", "SIGHUP", "SIGBREAK"):
            number = getattr(signal, name, None)
            if number and signal.getsignal(number) != signal.SIG_IGN:   # ignored: started with nohup
                signal.signal(number, self._caught)

    def _caught(self, number, _):
        self.by = self.by or signal.Signals(number).name
        self._act()

    def _act(self):
        if self.by and not self.held and not self.raised:
            self.raised = True
            raise Stopped(f"stopped ({self.by})")

    @contextlib.contextmanager
    def after_this(self):
        """What is begun in here is ended before a stop counts: nothing is left half done."""
        self.held += 1
        try:
            yield
        finally:
            self.held -= 1
            self._act()


STOP = Stop()


def say(text):
    """Prints, with ~ for the home folder. Whoever read this may have gone: the clean-up goes on all the same."""
    with contextlib.suppress(OSError):
        print(shorter(text), flush=True)


def shorter(text, **folders):
    """The text, with ~ for the home folder and <name> for each of the others."""
    home = os.path.expanduser("~")
    for folder, short in [(f, f"<{name}>") for name, f in folders.items()] + [(home, "~")]:
        if len(folder) > 1:
            text = text.replace(folder, short).replace(folder.replace("\\", "/"), short)
    return text


# --- what a run makes, and how it is cleaned up ------------------------------

def end_children_with_me():
    """Windows ends what this script started, the app too, when this script is
    ended, however that is done: all of it is put in one job. Undone by the
    call that is returned."""
    import ctypes
    from ctypes import wintypes

    class Limits(ctypes.Structure):   # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        _fields_ = [("times", ctypes.c_int64 * 2), ("flags", wintypes.DWORD), ("sizes", ctypes.c_size_t * 2),
                    ("processes", wintypes.DWORD), ("affinity", ctypes.c_size_t), ("classes", wintypes.DWORD * 2),
                    ("counters", ctypes.c_uint64 * 6), ("memory", ctypes.c_size_t * 4)]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    kernel32.CreateJobObjectW.restype = wintypes.HANDLE
    kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    job = kernel32.CreateJobObjectW(None, None)   # closed by Windows when this script has gone

    def limit(flags):
        limits = Limits(flags=flags)
        return kernel32.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits))

    # 0x2000: JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if not (job and limit(0x2000) and kernel32.AssignProcessToJobObject(job, kernel32.GetCurrentProcess())):
        say(f"note: if this script is killed, its player stays open (Windows error {ctypes.get_last_error()})")
    return lambda: limit(0)


def only_one(work):
    """A file that stays locked until this script has gone, however it goes."""
    lock = open(os.path.join(work, "hold_and_unplug.lock"), "a+b")
    try:
        if IS_WINDOWS:
            import msvcrt
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as e:
        lock.close()
        raise NotChecked("another run of this script is going on") from e
    return lock


class Run:
    """What one run makes: its folder in --work, with the disk's image, and
    the app's folder, in the temporary one (a Mac's socket needs a short path)."""
    NAME, APP_NAME, APP_FILE = "hold-run-", "vp-hold-", "app-folder.txt"

    def __init__(self, folder):
        self.folder = folder
        self.note = os.path.join(folder, self.APP_FILE)
        with open(self.note, encoding="utf-8") as f:
            self.app_folder = f.read()
        if not os.path.basename(self.app_folder).startswith(self.APP_NAME):
            self.app_folder = ""   # cut off before it was written down

    @classmethod
    def new(cls, work):
        folder = tempfile.mkdtemp(prefix=cls.NAME, dir=work)
        with open(os.path.join(folder, cls.APP_FILE), "w", encoding="utf-8") as f:
            f.write(tempfile.mkdtemp(prefix=cls.APP_NAME))
        return cls(folder)

    @classmethod
    def left_behind(cls, work):
        """The runs that were killed: only_one() says that none is going on."""
        files = glob.glob(os.path.join(glob.escape(work), cls.NAME + "*", cls.APP_FILE))
        return [cls(os.path.dirname(f)) for f in files]

    def pipe(self):
        """Where the app's player listens. The name is in the app's command line, and in no other's."""
        if IS_WINDOWS:
            return rf"\\.\pipe\{os.path.basename(self.app_folder)}"
        return os.path.join(self.app_folder, "ipc")

    def clean_up(self):
        """Ends the run's player, takes its disk out and deletes its folders; what could not be done, or ""."""
        for wait in (0, 1, 3, 6):   # Windows lets go of a file a little later
            time.sleep(wait)
            left = self._clean_up()
            if not left:
                break
        return left

    def _clean_up(self):
        try:
            if not IS_WINDOWS:   # there, see end_children_with_me()
                if self.app_folder:
                    end_all("input-ipc-server=", self.pipe())
                end_all("(ffmpeg|libmpv_encode[.]py) .*", self.folder + "/")
                if started("hdiutil .*", self.folder + "/"):
                    raise NotChecked("hdiutil is still at work on the test disk")
            for disk in DISKS:
                disk.take_out_of(self.folder)
        except Exception as e:   # whatever it is, it is told; the image stays, as the disk is found by its path
            return str(e)
        # The note goes last: while anything is left, the next clean-up finds the run by it.
        for path in (self.app_folder, *self.files(), self.note, self.folder):
            if os.path.isdir(path):
                shutil.rmtree(path, ignore_errors=True)
            elif path:
                with contextlib.suppress(OSError):
                    os.remove(path)
            if path and os.path.exists(path):
                return f"{path} could not be deleted"
        return ""

    def files(self):
        """What is in the run's folder, but for the note."""
        with contextlib.suppress(OSError):   # the folder has just gone
            return [os.path.join(self.folder, name) for name in os.listdir(self.folder) if name != self.APP_FILE]
        return []


def started(words, path):
    """The process ids of the programs whose command line has these words (a
    pattern) and then this path, which only a run of this script has (Mac, Linux)."""
    pattern = words + re.sub(r"([][\\.*+?(){}|^$])", r"\\\1", path)
    found = subprocess.run(["pgrep", "-f", pattern], capture_output=True, text=True)
    if found.returncode > 1:   # 1: none
        raise NotChecked(f"pgrep: {found.stderr.strip()}")
    return [int(pid) for pid in found.stdout.split()]


def end_all(words, path):
    """Ends what a killed run left running: its player, or what made its clips."""
    for _ in range(50):
        pids = started(words, path)
        if not pids:
            return
        for pid in pids:
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
        time.sleep(0.1)
    raise NotChecked("a program of the killed run does not end")


class App:
    """One run of the app with these files in its list, ended with the block."""

    def __init__(self, args, files, options=()):
        self.box = tempfile.mkdtemp(dir=args.run.app_folder)
        self.log_path = os.path.join(self.box, "app.log")
        self.log = self.proc = self.timer = self.ipc = self.answers = None
        self.seen = 0
        try:
            with STOP.after_this():
                self._start(args, files, options)
            self.ipc = connect_ipc(args.run.pipe(), self.proc, time.monotonic() + 60)
        except BaseException:
            self.end()
            raise

    def _start(self, args, files, options):
        if os.path.exists(args.run.pipe()) and not IS_WINDOWS:
            os.remove(args.run.pipe())   # the last player's
        env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1",
                   VP_SETTINGS_DIR=os.path.join(self.box, "settings"))
        self.log = open(self.log_path, "wb")
        options = ["ao=null", "input-ipc-server=" + args.run.pipe(), *options]
        self.proc = subprocess.Popen(
            [args.app, "--test-hooks", *[a for o in options for a in ("--mpv-option", o)], *files],
            stdout=self.log, stderr=subprocess.STDOUT, env=env)
        self.timer = threading.Timer(RUN_LIMIT, self.proc.kill)
        self.timer.daemon = True
        self.timer.start()

    def __enter__(self):
        return self

    def __exit__(self, kind, error, trace):
        crashed = self.proc.poll()
        quit_itself = self.end()
        if kind is Stopped:
            return
        if kind:
            say("  the app's last lines:\n    " + "\n    ".join(self.said().splitlines()[-12:]))
        if crashed is not None:
            raise Fail(f"the app went away by itself (exit code {crashed})") from error
        if not kind and not quit_itself:
            raise Fail("the app did not quit within 30 s of being asked")
        if not kind and self.proc.returncode:
            raise Fail(f"the app ended with exit code {self.proc.returncode}")

    def end(self):
        """Quits the app, or ends it; whether it quit itself."""
        with STOP.after_this():
            if self.answers:
                self.answers.end()   # asks no window that has gone
            quit_itself = True
            if self.proc:
                try:
                    if self.ipc:
                        with contextlib.suppress(IpcError):   # it may have gone before its answer was read
                            self.send("vp-test-quit")
                        self.ipc.close()
                    self.proc.wait(timeout=30 if self.ipc else 0)
                except (IpcError, OSError, subprocess.TimeoutExpired):
                    quit_itself = self.proc.poll() is not None
                    self.proc.kill()   # only the app this script started
                    self.proc.wait()
            if self.timer:
                self.timer.cancel()
            if self.log:
                self.log.close()
            return quit_itself

    def send(self, *args):
        self.ipc.command("script-message", *args)

    def get(self, name):
        return self.ipc.get(name)

    def time(self):
        got = self.get("time-pos")
        return float(got) if isinstance(got, (int, float)) else None

    def said(self):
        """The app's messages so far, without the names of the person's folders."""
        with open(self.log_path, encoding="utf-8", errors="replace") as f:
            return shorter(f.read(), temp=self.box)

    def until(self, what, true, limit):
        """Waits until true() gives something, and gives that; else Fail(what)."""
        end = time.monotonic() + limit
        while time.monotonic() < end:
            got = true()
            if got:
                return got
            time.sleep(0.05)
        raise Fail(f"{what} (waited {limit} s)")

    def plays(self, name, beyond, limit):
        self.until(f"{name} did not play past {beyond:.1f} s",
                   lambda: self.get("filename") == name and (self.time() or 0) > beyond, limit)

    def answered(self):
        """True once the app has answered the last vp-test-frames."""
        self.get("pause")   # reads, and so collects, what came
        events, found = self.ipc.events, False
        while self.seen < len(events):
            found |= (events[self.seen].get("args") or [""])[0] == "vp-test-frames-done"
            self.seen += 1
        return found


class Answers:
    """How long the app's window does not answer, from start() to stop().

    On Windows a thread asks the window; elsewhere step(), called often, asks
    through the player."""

    def __init__(self, app):
        self.app = app
        app.answers = self
        self.longest = 0.0
        self.count = 0
        self.asked = None
        self.gone = False
        self.over = threading.Event()
        self.thread = None
        if IS_WINDOWS:
            self.window = window_of(app.proc.pid)
            self.thread = threading.Thread(target=self._ask, daemon=True)
            self.thread.start()

    def _ask(self):
        while not self.over.is_set():
            t = time.perf_counter()
            answers = window_answers(self.window)
            took = time.perf_counter() - t
            if not answers and took < 1:
                self.gone = not self.over.is_set()   # the window has gone, and with it the rest of the answers
                return
            self.longest = max(self.longest, took)
            self.count += 1
            time.sleep(0.003)

    def step(self):
        if self.thread:
            return
        now = time.perf_counter()
        if self.asked is None:
            self.app.seen = len(self.app.ipc.events)
            self.asked = now
            self.app.send("vp-test-frames")
        elif self.app.answered():
            self.longest = max(self.longest, time.perf_counter() - self.asked)
            self.count += 1
            self.asked = None
        else:
            self.longest = max(self.longest, now - self.asked)

    def end(self):
        self.over.set()
        if self.thread:
            self.thread.join(15)

    def stop(self):
        self.end()
        if self.gone:
            raise NotChecked("the window that was asked went away")
        if self.count < 10:
            raise NotChecked("the window was asked too seldom")
        return self.longest


def window_of(pid):
    """The app's largest visible window (Windows)."""
    import ctypes
    from ctypes import wintypes
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    found = []
    kind = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.EnumWindows.argtypes = [kind, wintypes.LPARAM]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]

    def look(window, _):
        owner, box = wintypes.DWORD(), wintypes.RECT()
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(window):
            user32.GetWindowRect(window, ctypes.byref(box))
            found.append(((box.right - box.left) * (box.bottom - box.top), window))
        return True

    user32.EnumWindows(kind(look), 0)
    if not found:
        raise NotChecked("the app's window was not found")
    return max(found)[1]


def window_answers(window):
    """Asks the window to do nothing (WM_NULL), and waits until it has (Windows)."""
    import ctypes
    from ctypes import wintypes
    ask = ctypes.WinDLL("user32").SendMessageTimeoutW
    ask.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM, wintypes.UINT,
                    wintypes.UINT, ctypes.c_void_p]
    ask.restype = ctypes.c_ssize_t
    got = ctypes.c_size_t()
    return ask(window, 0, 0, 0, 0, 10000, ctypes.byref(got)) != 0


# --- keys --------------------------------------------------------------------

def keys_clip(args):
    # Alone in its folder: the app plays on to what is beside a film, and only
    # the last film of a list stands at its end.
    folder = os.path.join(args.work, "keys")
    path = os.path.join(folder, "keys_4k.ts")
    if os.path.exists(path):
        return path
    os.makedirs(folder, exist_ok=True)
    part = os.path.join(args.run.folder, "keys_4k.ts")
    pattern = measure_vr.PATTERN.format(w=KEYS_W, h=KEYS_H, fps=KEYS_FPS, dur=KEYS_SECONDS)
    tone = f"sine=frequency=440:sample_rate=48000:duration={KEYS_SECONDS}"
    if shutil.which(args.ffmpeg):
        cmd = [args.ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", pattern, "-f", "lavfi", "-i", tone,
               "-c:v", "libx265", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-b:v", KEYS_RATE,
               "-g", str(4 * KEYS_FPS), "-x265-params", "log-level=error", "-c:a", "aac", part]
    elif args.libmpv:
        options = ["of=mpegts", "ovc=libx265", "vf=format=yuv420p", "oac=aac",
                   f"ovcopts=preset=ultrafast,b={KEYS_RATE},g={4 * KEYS_FPS},x265-params=log-level=error"]
        cmd = [sys.executable, "-I", measure_vr.LIBMPV_ENCODE, "--libmpv", args.libmpv, "--out", part,
               "--source", f"av://lavfi:{pattern}[out0];{tone}[out1]", *[a for o in options for a in ("--option", o)]]
    else:
        raise NotChecked("no FFmpeg and no --libmpv, so no 4K clip")
    say("  making the 4K clip (a minute or a few)")
    done = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=1800)
    if done.returncode or not os.path.exists(part) or os.path.getsize(part) < 100e6:
        raise NotChecked("the 4K clip could not be made: "
                         + ((done.stdout + done.stderr).strip().splitlines() or ["no reason given"])[-1])
    os.replace(part, path)
    return path


def vr_clip(args):
    """measure_vr.py's 8K film, made in this run's folder if the local build hasn't made it."""
    path = measure_vr.clip_path(args.vr_work)
    if not os.path.exists(path):
        made, why = measure_vr.make_clip(args.ffmpeg, args.run.folder, args.libmpv)
        if not made:
            raise NotChecked(f"no 8K clip: {why}")
        os.makedirs(args.vr_work, exist_ok=True)
        os.replace(made, path)
    return path


def hold(app, answers, skip, seconds):
    """Presses the key every KEY_EVERY s for `seconds`; how many presses went out."""
    start = time.perf_counter()
    pressed = 0
    while (now := time.perf_counter() - start) < seconds:
        if now >= pressed * KEY_EVERY:
            app.send("vp-test-skip", str(skip))
            pressed += 1
        answers.step()
        time.sleep(0.002)
    return pressed


def keys(args):
    if not IS_WINDOWS:
        raise NotChecked("only Windows lets this script ask the window itself")
    clip = keys_clip(args)
    slow, rounds = 0, []
    with App(args, [clip]) as app:
        app.plays("keys_4k.ts", 1.0, 60)
        length = app.get("duration") or 0
        if length < KEYS_SECONDS - 2:
            raise NotChecked(f"the 4K clip is {length:.0f} s long, not {KEYS_SECONDS} s")
        for paused in (False, True):
            for n in (1, 2, 3):
                app.ipc.command("set_property", "pause", paused)
                time.sleep(0.5)
                answers = Answers(app)
                pressed = hold(app, answers, KEY_SKIP, KEY_HOLD)
                far = app.time()
                far = length if far is None else far   # none: the end. (0 is the start: the key did nothing.)
                pressed += hold(app, answers, -KEY_SKIP, KEY_HOLD)
                longest = answers.stop()
                app.until("the film did not come back to its start with Left held",
                          lambda: (app.time() if app.time() is not None else length) < 6, 10)
                if far < length - 6:
                    raise Fail(f"Right held for {KEY_HOLD:.0f} s came to {far:.0f} s of {length:.0f} s only")
                rounds.append(longest)
                slow += longest > STILL_LIMIT
                say(f"  {'paused' if paused else 'playing'}, round {n}: {pressed} presses, the longest "
                      f"standstill {longest * 1000:.0f} ms ({answers.count} answers)")
    # One hiccup of the computer is no fault of the player's.
    if slow > 1:
        raise Fail(f"the window stands still with a key held: over {STILL_LIMIT * 1000:.0f} ms in {slow} of "
                   f"{len(rounds)} rounds, {max(rounds) * 1000:.0f} ms the longest")
    return f"longest standstill {max(rounds) * 1000:.0f} ms"


# --- disk --------------------------------------------------------------------

def both(n, size):
    """A number as ISO 9660 has it: the small end first, then the large end first."""
    return n.to_bytes(size, "little") + n.to_bytes(size, "big")


def write_iso(path, label, films):
    """A plain ISO 9660 disk with these files in its top folder: {"FILM.MP4": path}."""
    block = 2048
    when = bytes([126, 1, 1, 0, 0, 0, 0])   # 1 January 2026

    def entry(name, at, size, folder):
        body = (b"\0" + both(at, 4) + both(size, 4) + when + bytes([2 if folder else 0, 0, 0]) + both(1, 2)
                + bytes([len(name)]) + name + (b"" if len(name) % 2 else b"\0"))
        return bytes([len(body) + 1]) + body

    # 16 empty blocks, 16: the disk's description, 17: its end mark, 18 and 19:
    # the table of folders, 20: the top folder, from 21 on: the files.
    top, at, places = 20, 21, []
    listing = entry(b"\0", top, block, True) + entry(b"\1", top, block, True)
    for name, source in sorted(films.items()):
        size = os.path.getsize(source)
        listing += entry(name.encode("ascii") + b";1", at, size, False)
        places.append((source, size))
        at += (size + block - 1) // block

    def text(value, size):
        return value.encode("ascii").ljust(size)

    table = b"\1\0" + struct.pack("<I", top) + struct.pack("<H", 1) + b"\0\0"
    table_big = b"\1\0" + struct.pack(">I", top) + struct.pack(">H", 1) + b"\0\0"
    never = b"0" * 16 + b"\0"
    head = (b"\1CD001\1\0" + text("", 32) + text(label, 32) + bytes(8) + both(at, 4) + bytes(32)
            + both(1, 2) + both(1, 2) + both(block, 2) + both(len(table), 4)
            + struct.pack("<II", 18, 0) + struct.pack(">II", 19, 0)
            + entry(b"\0", top, block, True) + text("", 128 * 4) + text("", 37 * 3)
            + never * 4 + b"\1\0")
    with open(path, "wb") as f:
        f.write(bytes(16 * block))
        for part in (head, b"\xffCD001\1", table, table_big, listing):
            f.write(part.ljust(block, b"\0"))
        for source, size in places:
            with open(source, "rb") as g:
                shutil.copyfileobj(g, f, 1 << 20)
            f.write(bytes(-size % block))


def run_tool(*cmd, limit=120, env=None):   # well under RUN_LIMIT, which ends the app
    # Its own session, or no window: a Ctrl+C for this script doesn't end it halfway.
    alone = {"creationflags": subprocess.CREATE_NO_WINDOW} if IS_WINDOWS else {"start_new_session": True}
    try:
        done = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=limit,
                              stdin=subprocess.DEVNULL, env=env, **alone)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise NotChecked(f"{cmd[0]}: {e}") from e
    if done.returncode:
        why = " ".join((done.stderr or done.stdout).split())[:300]
        raise NotChecked(f"{os.path.basename(cmd[0])} {cmd[1]} failed: {why}")
    return done.stdout


class IsoDisk:
    """An ISO file as a disk of its own (Windows)."""
    IMAGE, NAME = "vp-disk.iso", "FILM.MP4"

    def __init__(self, folder, film):
        self.image = os.path.join(folder, self.IMAGE)
        write_iso(self.image, "VP_TEST_DISK", {self.NAME: film})

    @staticmethod
    def shell(image, command):
        """Runs this with $image, the image's full path."""
        # PowerShell 7 hands its own modules' folders on, and this one (5.1) can't load those.
        env = {name: value for name, value in os.environ.items() if name.upper() != "PSMODULEPATH"}
        env["VP_TEST_IMAGE"] = os.path.abspath(image)
        return run_tool("powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command",
                        "$ErrorActionPreference = 'Stop'; $image = $env:VP_TEST_IMAGE; " + command,
                        env=env)

    def put_in(self):
        """The film's path on the disk."""
        letter = self.shell(self.image, "$null = Mount-DiskImage -ImagePath $image; "
                            "foreach ($n in 1..50) { "
                            "$letter = \"$((Get-DiskImage -ImagePath $image | Get-Volume -ErrorAction SilentlyContinue)"
                            ".DriveLetter)\"; if ($letter -match '^[A-Z]$') { $letter; break }; "
                            "Start-Sleep -Milliseconds 200 }").strip()
        if len(letter) != 1:
            raise NotChecked(f"Windows gave the ISO file no drive letter ({letter!r})")
        return letter + ":\\" + self.NAME

    @classmethod
    def take_out_of(cls, folder):
        """Takes the disk out whose image is in this folder, if it is in."""
        image = os.path.join(folder, cls.IMAGE)
        if os.path.exists(image):
            cls.shell(image, "if ((Get-DiskImage -ImagePath $image).Attached) "
                      "{ $null = Dismount-DiskImage -ImagePath $image }")


class ImageDisk:
    """A disk image as a disk of its own (Mac)."""
    NAME = "FILM.MP4"

    def __init__(self, folder, film):
        self.folder = folder
        self.image = os.path.join(folder, "vp-disk.dmg")
        label = "VP" + os.path.basename(folder)[-8:].replace("_", "0")
        source = os.path.join(folder, "on-the-disk")
        os.mkdir(source)
        shutil.copyfile(film, os.path.join(source, self.NAME))
        for left in (4, 3, 2, 1, 0):   # now and then it says "Resource busy" (packaging/macos/make-dmg.sh)
            try:
                run_tool("hdiutil", "create", "-ov", "-srcfolder", source, "-volname", label, "-format", "UDRO",
                         self.image)
                break
            except NotChecked:
                if not left:
                    raise
                time.sleep(5)
        shutil.rmtree(source)

    @staticmethod
    def place(disk):
        """Where a disk is, as hdiutil lists its parts: its folder in /Volumes, or its /dev/disk if it has none."""
        parts = disk.get("system-entities") or [{}]
        return next((p["mount-point"] for p in parts if p.get("mount-point")), parts[0].get("dev-entry"))

    @classmethod
    def places(cls, folder):
        """Where the disks are whose images are in this folder. macOS says which
        image each disk is from, so another disk of the same name is never meant."""
        found = []
        for disk in plistlib.loads(run_tool("hdiutil", "info", "-plist").encode()).get("images", []):
            image = disk.get("image-path", "")
            ours = os.path.join(folder, os.path.basename(image))
            if os.path.isfile(ours) and os.path.exists(image) and os.path.samefile(image, ours):
                found.append(cls.place(disk))
        return [place for place in found if place]

    def put_in(self):
        place = self.place(plistlib.loads(run_tool(
            "hdiutil", "attach", "-plist", "-readonly", "-nobrowse", "-noautoopen", self.image).encode()))
        if place and place not in self.places(self.folder):   # it couldn't be found again
            run_tool("hdiutil", "detach", "-force", place)
            raise NotChecked("macOS does not say where the disk image is in")
        if not (place or "").startswith("/Volumes/"):
            raise NotChecked("macOS gave the disk image no folder in /Volumes")
        film = os.path.join(place, self.NAME)
        run_tool("head", "-c", "1", film, limit=20)   # macOS may ask before it lets a program read there
        return film

    @classmethod
    def take_out_of(cls, folder):
        """Takes each disk out whose image is in this folder."""
        for place in cls.places(folder):
            run_tool("hdiutil", "detach", "-force", place)
        if cls.places(folder):
            raise NotChecked("the test disk could not be taken out")


# The kinds of disk that this computer can have.
DISKS = [IsoDisk] if IS_WINDOWS else [ImageDisk] if IS_MAC else []


class Unplug:
    """The disk, put in and taken out, with a look that each really happened."""

    def __init__(self, folder, film):
        self.folder = folder
        with STOP.after_this():
            self.disk = DISKS[0](folder, film)
        self.path = None
        self.is_in = False

    def put_in(self):
        try:
            with STOP.after_this():
                path = self.disk.put_in()
            self.path = self.path or path
            if path != self.path:
                raise NotChecked("the disk came back in another place, as a real one seldom does")
            end = time.monotonic() + 10
            while not os.path.exists(path):
                if time.monotonic() > end:
                    raise NotChecked("the disk was put in, but its film can't be seen")
                time.sleep(0.1)
        except NotChecked as e:   # it can be in all the same: the next case puts it in afresh
            try:
                self.take_out()
            except NotChecked as also:
                raise NotChecked(f"{e}; {also}") from e
            raise
        self.is_in = True

    def take_out(self):
        with STOP.after_this():
            self.disk.take_out_of(self.folder)
        self.is_in = False
        if self.path and os.path.exists(self.path):
            raise NotChecked("the disk was taken out, but its film can still be seen")


# Through the player (Mac), the answer also waits until it has opened an 8K film again.
FREEZE_LIMIT = 1 if IS_WINDOWS else 3
STOPPED = "Stopped at ([0-9.]+) s of [0-9.]+ s, its data no longer given"
NAME = "FILM.MP4"
CASES = ("playing", "paused", "left out")


def disk_case(args, unplug, case):
    """One run of the app: what was seen, in words; or Fail or NotChecked."""
    # cache=no: as mpv does by itself with a disk of the computer's own. It
    # could take this one for a network folder, and read the film whole.
    with App(args, [unplug.path, NEXT_FILM], ["cache=no"]) as app:
        app.plays(NAME, 1.5, 60)
        answers = Answers(app)

        def wait(what, true, limit):
            def look():
                answers.step()
                return true()
            return app.until(what, look, limit)

        def plays_on(at, further=1):
            """The film plays on from `at`: it is seen there first, and then `further` s past it."""
            low = high = None

            def look():
                nonlocal low, high
                now = app.time() if app.get("filename") == NAME else None
                if now is None or app.get("seeking"):
                    return False
                low, high = min(now, low or now), max(now, high or now)
                return high > at + further
            wait(f"the film did not play on from {at:.1f} s", look, 25)
            if not at - 1 < low < at + 1:
                raise Fail(f"the film was at {at:.1f} s and played on from {low:.1f} s")

        def put_back():
            """After 3 s, and with no question open: it would count the time the disk takes."""
            back = time.monotonic() + 3
            wait("the app did not answer with its disk gone",
                 lambda: time.monotonic() > back and answers.asked is None, 15)
            unplug.put_in()

        if case == "paused":
            app.ipc.command("set_property", "pause", True)
            time.sleep(0.5)
            at = app.time()
            unplug.take_out()
            put_back()
            app.ipc.command("set_property", "pause", False)
            plays_on(at, 3)   # beyond what it had read ahead
            seen = f"played on from {at:.1f} s"
        else:
            left = (app.get("duration") or 0) - app.time()
            start = time.monotonic()
            unplug.take_out()
            gone = time.monotonic()
            if gone - start > left - 4:
                raise NotChecked(f"taking the disk out took {gone - start:.0f} s: too long for this film")

            def over():
                said = re.search(STOPPED, app.said())
                if not said and app.get("filename") != NAME:
                    time.sleep(0.5)   # the player lets go of the film before the app says why
                    said = re.search(STOPPED, app.said()) or True
                return said
            ended = wait("the film neither stopped nor ended without its disk", over, left + 10)
            if ended is True:
                if time.monotonic() - start > left - 2.5:   # its last 2 s count as its end (ReadStops.cpp)
                    raise NotChecked("the film came to its end before its disk was missed")
                raise Fail("the film ended with no word of its disk, and the next one started")
            at = float(ended[1])
            stopped = time.monotonic()
            if case == "playing":
                put_back()
                if time.monotonic() - stopped > 15:   # the player waits 20 s
                    raise NotChecked("the disk came back too late for the player's wait of 20 s")
                plays_on(at)
                seen = f"stopped at {at:.1f} s and played on from there"
            else:
                wait("the next film did not start", lambda: app.get("filename") == os.path.basename(NEXT_FILM), 40)
                after = time.monotonic() - gone
                if after < 15:
                    raise Fail(f"the next film started after {after:.0f} s, not about 20 s")
                app.plays(os.path.basename(NEXT_FILM), 0.5, 10)
                seen = f"stopped at {at:.1f} s; the next film started {after:.0f} s after the disk went"
        longest = answers.stop()
    if longest > FREEZE_LIMIT:
        raise Fail(f"{seen}, but the {'window' if IS_WINDOWS else 'app'} did not answer for {longest:.1f} s")
    return f"{seen}; longest standstill {longest * 1000:.0f} ms"


def disk(args):
    if not DISKS:
        raise NotChecked("this part knows Windows and the Mac only")
    film = vr_clip(args)
    unplug = Unplug(args.run.folder, film)
    faults, unchecked = [], []
    for case in CASES:
        try:
            if not unplug.is_in:
                unplug.put_in()
            say(f"  {case}: {disk_case(args, unplug, case)}")
        except (Fail, IpcError) as e:
            faults.append(f"{case}: {e}")
            say(f"  {case}: FAIL: {e}")
        except NotChecked as e:
            unchecked.append(f"{case}: {e}")
            say(f"  {case}: NOT CHECKED: {e}")
    if faults:
        raise Fail("; ".join(faults + unchecked))
    if unchecked:
        raise NotChecked("; ".join(unchecked))
    return "the film came back twice, and the list went on once"


# --- saved -------------------------------------------------------------------

OLD_FILM, OLD_WIDTH = NEXT_FILM, 160
NEW_FILM, NEW_WIDTH = os.path.join(DATA, "h264_640x360.mp4"), 640
SAVES = (("written over at its end", False, True), ("put in its place at its end", False, False),
         ("put in its place as it plays", True, False))


def save_again(film, over):
    """Saves the new version as the film, as another program would. What it still holds open, for close()."""
    if over:
        # Not closed yet, as a recording that goes on: Windows can then be late to tell a file's new size.
        f = open(film, "wb")
        try:
            with open(NEW_FILM, "rb") as new:
                shutil.copyfileobj(new, f)
            f.flush()
        except BaseException:
            f.close()
            raise
        return f
    part = film + ".part"
    shutil.copyfile(NEW_FILM, part)
    os.replace(part, film)
    return contextlib.nullcontext()


def saved_case(args, as_it_plays, over):
    """One run of the app; whether the computer let the film be saved."""
    # Alone in its folder: the last film of a list stands at its end.
    folder = tempfile.mkdtemp(prefix="saved-", dir=args.run.folder)
    film = os.path.join(folder, "saved.mp4")
    shutil.copyfile(OLD_FILM, film)
    with contextlib.ExitStack() as held, App(args, [film]) as app:
        let = None

        def save():
            nonlocal let
            try:
                held.enter_context(save_again(film, over))
                let = True
            except PermissionError:   # Windows: "being used by another process"
                let = False

        app.plays("saved.mp4", 1.0, 60)
        if as_it_plays:
            save()
        app.send("vp-test-skip", str(int(app.get("duration") or 30) - 3))
        app.until("the film did not come to its end", lambda: app.get("eof-reached") is True, 15)
        if app.get("width") != OLD_WIDTH:
            raise Fail("the film changed before it was asked for again")
        if not as_it_plays:
            save()
        app.send("vp-test-skip", "-5")   # as Left
        # (The new version is 1 s long, so it may stand at its end again when this looks.)
        app.until(f"Left at its end did not play the {'new' if let else 'old'} version",
                  lambda: app.get("width") == NEW_WIDTH if let else app.get("eof-reached") is False, 15)
        # And the window goes on: the answer to this comes from there.
        app.seen = len(app.ipc.events)
        app.send("vp-test-frames")
        app.until("the app did not answer afterwards", app.answered, 5)
    return let


def saved(args):
    faults, unchecked, refused = [], [], []
    for name, as_it_plays, over in SAVES:
        try:
            let = saved_case(args, as_it_plays, over)
            say(f"  {name}: " + ("saved, and its new version plays" if let
                                 else "this computer does not let it be saved; the old version plays on"))
            if not let:
                refused.append(name)
        except (Fail, IpcError) as e:
            faults.append(f"{name}: {e}")
            say(f"  {name}: FAIL: {e}")
        except OSError as e:   # the clip could not be copied, or the app not started
            unchecked.append(f"{name}: {e}")
            say(f"  {name}: NOT CHECKED: {e}")
    if faults:
        raise Fail("; ".join(faults + unchecked))
    if unchecked:
        raise NotChecked("; ".join(unchecked))
    return "refused by this computer: " + ", ".join(refused) if refused else "each new version plays"


# --- black -------------------------------------------------------------------

def black(args):
    from PIL import Image, ImageStat
    film = vr_clip(args)
    names = ("glsl-shader-opts", "glsl-shaders", "video-aspect-override")   # in V's order
    with App(args, [film], ["loop-file=inf"]) as app:
        app.plays(os.path.basename(film), 1.0, 60)
        view = {name: app.get(name) for name in names}
        if not view["glsl-shaders"]:
            raise NotChecked("the app draws the view with the filter on this computer, not the shader")
        view["glsl-shader-opts"] = ",".join(f"{k}={v}" for k, v in view["glsl-shader-opts"].items())
        view["video-aspect-override"] = str(view["video-aspect-override"])
        plain = {"glsl-shaders": [], "video-aspect-override": "-1"}
        pictures = 0

        def light():
            nonlocal pictures
            pictures += 1
            png = os.path.join(app.box, f"{pictures}.png")
            app.send("vp-test-grab", png)
            if wait_for_grab(app.ipc, png, 20) != "ok":
                raise NotChecked("the app could not save its window's picture")
            with Image.open(png) as im:
                return ImageStat.Stat(im.convert("L")).mean[0]

        found = []
        for turn in range(6):
            to, what = (plain, "off") if turn % 2 == 0 else (view, "on")
            before = light()
            t = time.monotonic()
            for name in names:
                if name in to:
                    app.ipc.command("set_property", "file-local-options/" + name, to[name])
            seen = []
            while time.monotonic() < t + 1.5:
                at = time.monotonic() - t
                seen.append((at, light()))
            dark = [at for at, mean in seen if mean < before / 4 and mean < seen[-1][1] / 4]
            say(f"  view {what}: {len(seen)} pictures in 1.5 s, {len(dark)} nearly black"
                + (f", from {dark[0]:.2f} to {dark[-1]:.2f} s" if dark else ""))
            found += dark
    return f"{len(found)} nearly black pictures" if found else "never black"


def clean_up(run, unchecked):
    """Cleans up after this run or another, and adds what is left of it, if anything."""
    with STOP.after_this():
        left = run.clean_up()
        if left:
            say(f"not cleaned up: {left}")
            unchecked.append(f"not cleaned up ({left}): run this again with --clean-up")


def check(args, faults, unchecked):
    """Runs the parts, and adds what the player did wrong and what could not be checked: a stop loses neither."""
    parts = [(name, part) for name, part in (("keys", keys), ("disk", disk), ("saved", saved), ("black", black))
             if args.only in (None, name)]
    args.run = None
    try:
        with STOP.after_this():
            args.run = Run.new(args.work)
        for name, part in parts:
            say(name + ":")
            try:
                said = part(args)
                say(f"  {name}: {'note' if name == 'black' else 'PASS'}: {said}")
            except (Fail, IpcError) as e:   # IpcError: the app went away, or its player did
                faults.append(f"{name}: {e}")
                say(f"  {name}: FAIL: {e}")
            except (NotChecked, ImportError, OSError, subprocess.SubprocessError) as e:
                if name != "black" or args.only:   # beside the others a note only
                    unchecked.append(f"{name}: {e}")
                say(f"  {name}: NOT CHECKED: {e}")
    except Stopped as e:
        unchecked.append(str(e))
    finally:
        if args.run:
            clean_up(args.run, unchecked)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    what = p.add_mutually_exclusive_group(required=True)
    what.add_argument("--app")
    what.add_argument("--clean-up", action="store_true", help="only clean up after a run that was killed")
    p.add_argument("--ffmpeg", default="ffmpeg")
    p.add_argument("--libmpv")
    p.add_argument("--work", default=os.path.join(ROOT, "build", "hold-clips"), help="where the 4K clip is kept")
    p.add_argument("--vr-work", default=os.path.join(ROOT, "build", "vr-clips"), help="where the 8K clip is kept")
    p.add_argument("--only", choices=("keys", "disk", "saved", "black"))
    args = p.parse_args()
    args.work = os.path.abspath(args.work)
    sys.stdout.reconfigure(errors="replace")
    STOP.listen()
    faults, unchecked = [], []
    free_children = end_children_with_me() if IS_WINDOWS else lambda: None
    try:
        os.makedirs(args.work, exist_ok=True)
        with only_one(args.work):
            for run in Run.left_behind(args.work):
                say("cleaning up after a run that was killed")
                clean_up(run, unchecked)
            if args.app:
                if not os.path.isfile(args.app):
                    raise NotChecked(f"no app at {args.app}")
                if shutil.disk_usage(args.work).free < SPACE:
                    raise NotChecked(f"less than {SPACE / 1e9:.0f} GB free for the clips and the disk")
                check(args, faults, unchecked)
    except (NotChecked, OSError, Stopped) as e:
        unchecked.append(str(e))
    free_children()
    say("FAIL: " + "; ".join(faults + unchecked) if faults
        else "NOT CHECKED: " + "; ".join(unchecked) if unchecked else "PASS")
    return 1 if faults or unchecked else 0


if __name__ == "__main__":
    sys.exit(main())
