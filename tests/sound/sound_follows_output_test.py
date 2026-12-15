#!/usr/bin/env python3
"""The sound follows the system's default output while a film plays.

Plugging headphones in (or a speaker, a TV, a Bluetooth set) makes them the
system's default output; unplugging them makes the old one the default again.
The player must move its sound there as the system does, with no restart, no
stall and no lasting silence. This test does it to the real app, on Linux,
against a sound server of its own (PulseAudio with two "null" outputs, sinks
that only count samples), and judges by which output actually gets the
film's samples, not by any property the player reports:

  1. The app plays tests/data/chirp_30s.mp4 on "speakers", the only output.
  2. "headphones" appear and become the default (plugged in): within a few
     seconds the samples arrive there and stop on the speakers.
  3. "headphones" disappear (unplugged): the samples come back to the
     speakers.

The clip's sound is a rising tone, 300 Hz at 0:00 and 40 Hz higher each
second, so the pitch heard on an output says where in the film it is. After
each move the film must have gone on from where it was (no restart to 0:00,
no stall), and the sound may not have been silent on both outputs for longer
than MAX_GAP_S. Once the sound has arrived on an output it must play on
there, at its own pace: one break may last up to BREAK_GAP_S and all of
them together up to HOLD_GAP_S; a longer one (a pause, a mute, a stall),
or more of them (choppy sound), fails, and so does a film more than
POS_BEHIND_S behind where it should be (a jump back), or one that plays
slow or fast: less than PACE_MIN or more than PACE_MAX s of film a second
of its sound, over a hold and over its newest PACE_STRETCH_S (the last
hold, LAST_HOLD_S, is longer, so a player that turns slow late in it is
judged too). A break while the
threads that carry the sound (the player's and the sound server's) waited
for a CPU is the machine's, not the player's: those waits are left out
(Linux's run-queue wait, /proc/.../schedstat), as tst_big_folder does for
the window's stalls.

Needs pulseaudio, pactl and parec (Ubuntu: pulseaudio, pulseaudio-utils) and
an X display for the app (ctest runs it under tests/tools/with-xvfb.sh).
Without them it exits 77, which ctest reports as skipped. The sound server
is the test's own (its own runtime folder, socket and settings), never the
desktop's, and the app is pointed at it alone, so a desktop's PipeWire or
PulseAudio is neither used nor touched. The app is told to use its PulseAudio
output (--mpv-option ao=pulse), so its engine never tries PipeWire first.

  sound_follows_output_test.py --app build/bin/VideoPlayer \
      --clip tests/data/chirp_30s.mp4 [--keep]

docs/sound-output.md says what each system's player does and why.
"""

import argparse
import array
import os
import shutil
import subprocess
import sys
import tempfile
import time

SKIP = 77

RATE = 8000           # what the outputs are recorded at (mono, 16 bit)
WINDOW_S = 0.25       # each look is at the newest quarter second
F0, SLOPE = 300.0, 40.0   # the clip's pitch: F0 + SLOPE * seconds into it
LOUD = 1500           # peak above which an output counts as playing
QUIET = 300           # peak below which it counts as silent

START_WAIT_S = 15.0   # the app's start, the sound's first samples (CI load)
MOVE_WAIT_S = 4.0     # for the sound to arrive at the new default output
HOLD_S = 1.5          # how long it must then stay there, and only there
MAX_GAP_S = 1.0       # the longest silence allowed on both outputs at a move
# How long the breaks in the sound may last, all together, once the sound has
# arrived on an output, while it is held there. A starved sound server, on a
# machine busy with other work, was seen to drop 80-95 ms; the player's own
# faults (a pause, a mute, a sound restart, a stall) leave more, though not
# by much: 0.20-0.32 s was measured on an idle machine (docs/sound-output.md),
# and load only lengthens them. Choppy sound adds up past it. Smaller than
# MAX_GAP_S, as no move is going on then.
HOLD_GAP_S = 0.2
# How long any one of those breaks may last, with what the sound's waits for
# a CPU explain of it left out (excused()). A break that the machine caused
# is explained all but a few hundredths of a second: starvation alone, of
# 0.3-0.5 s, counted at most 0.043 s in 48 runs beside four busy loops (12
# of them four copies of the test at once, 16 with the test's own process
# not starved), and 40 runs with no starvation had no break at all
# (docs/sound-output.md). A pause of 0.3 s with the test's cores taken for
# 0.2 s inside it counts 0.18-0.21 s, as the wait explains only the part of
# the pause it lies in: under 0.2 s, so HOLD_GAP_S alone let it through
# about half the time. A 0.3 s freeze counts 0.2 s, a 0.15 s pause 0.15 s.
BREAK_GAP_S = 0.1
# Where the film is, by its pitch, against where it should be (where it was
# plus the time since). A restart or a jump back puts it behind; a stall
# leaves a break in the sound too. The pitch reading, which leaves breaks
# out, was at most 0.15 s behind in 20 runs beside full CPU load.
POS_BEHIND_S = 0.35
POS_AHEAD_S = 0.6
# The last hold is longer: no hold comes after it to catch a player that
# turns slow or fast late in it (PACE_STRETCH_S).
LAST_HOLD_S = 2.5
# How fast the film goes on while the sound is held on an output: film
# seconds per second of sound the output got, by the pitch's rise along
# it (film_pace()). A healthy player plays the film at 1.0 there, and a
# machine short of CPU doesn't change that: a starved player or sound
# server leaves a break, not slower or faster sound. A player playing slow
# or fast (mpv's speed, which keeps the pitch, so the film's position by
# the pitch still reads right) does: 0.9x reads 0.89-0.91, 1.2x 1.18-1.21.
# The film's place against the clock (POS_BEHIND_S, POS_AHEAD_S) can't
# tell that apart in one hold: 20% slow is 0.3 s behind after 1.5 s, under
# the 0.35 s, and 1.2x passed every run. The breaks are cut out of the
# sound, and the pace is fitted to each stretch of sound between two
# breaks on its own (one slope, each stretch its own place): a starved
# machine's break can lose some of the film's sound, so the film is
# further on after it, which read as fast as 2.0 when the fit ran across
# the breaks, and hid a slow player in the same hold. Fitted between
# them, holds beside four busy loops with nothing wrong, or with the
# test's cores taken for 0.5-2.0 s, read 0.984-1.019
# (docs/sound-output.md).
PACE_MIN = 0.95
PACE_MAX = 1.05
# The pace is judged over the whole hold, and over its newest stretch of
# sound as steady as PACE_STRETCH_S of sound with no break (as many points,
# as far apart; a break cuts the fit in two, so it needs more sound):
# a player that turns slow late in a hold reads too near 1.0 over the
# whole of it. Shorter stretches are too uneven to judge by: mpv's
# time-stretching (which keeps the pitch at 0.9x) makes the pitch jitter,
# so a 0.9x player's 0.75 s stretches read 0.78-0.97, its 1.5 s ones
# 0.88-0.92. A hold goes on past its HOLD_S (a starved machine's breaks
# leave less steady sound in it) till its sound has such a stretch, for at
# most PACE_WAIT_S more.
PACE_STRETCH_S = 1.5
PACE_WAIT_S = 5.0
PACE_STEP_S = 0.05    # the pace is read a WINDOW_S at a time, in these steps
# A break in the sound is set against what the threads that carry it
# waited for a CPU from this long before it began until this long after it
# ended: the player keeps about 0.1 s of sound queued at the sound server
# (mpv's pulse-buffer), so a stall of its threads, or of the server's,
# shows up as a break somewhat later than the stall began, and the sound
# takes a moment to come back once they run again. On a CI runner busy with
# other tests these threads were seen to wait 0.3 s and more for a CPU
# (docs/sound-output.md).
CPU_WAIT_BEFORE_S = 0.3
CPU_WAIT_AFTER_S = 0.1
# But that queue plays on through the start of a stall, so a stall leaves a
# break shorter than itself, while a pause or a mute of the player leaves
# one as long as itself, longer than any wait inside it, and a frozen
# player waits for no CPU at all. So a wait of w s excuses only
# w - CPU_WAIT_QUEUED_S of a break. Measured with two real-time busy loops
# taking the test's cores for 0.12-0.8 s (48 runs): a wait of w s left a
# break of w - 0.057 s to w - 0.098 s, so such a break counts for at most
# 0.023 s. A pause of 0.35 s with the cores taken for 0.2 s inside it left
# a break of 0.34-0.36 s while they waited 0.20-0.22 s: it counts for
# 0.22 s or more, and fails. Ordinary waits on a busy machine, 0.01-0.05 s,
# excuse nothing.
CPU_WAIT_QUEUED_S = 0.08
# The player's threads that carry the sound: mpv's core (decodes it), its
# demuxer (reads it), its sound output ("ao"), and libpulse's own thread.
# The sound server's threads all count.
APP_SOUND_THREADS = ("core", "demux", "ao", "threaded-ml")


def log(msg):
    print(f"[{time.monotonic() - T0:6.2f}] {msg}", flush=True)


T0 = time.monotonic()


class Recorder:
    """Records one output's monitor (all it plays) to a file, and reads the
    newest WINDOW_S of it."""

    def __init__(self, parec, env, sink, path):
        self.sink = sink
        self.path = path
        self.file = open(path, "wb")
        self.proc = subprocess.Popen(
            [parec, "-d", f"{sink}.monitor", "--raw", "--format=s16le",
             f"--rate={RATE}", "--channels=1", "--latency-msec=40"],
            stdout=self.file, stderr=subprocess.DEVNULL, env=env)
        self.size = 0
        self.grew_at = time.monotonic()

    def read_from(self, offset):
        """The samples recorded from byte `offset` on, and where they end."""
        size = os.path.getsize(self.path) & ~1
        if size <= offset:
            return array.array("h"), offset
        with open(self.path, "rb") as f:
            f.seek(offset)
            data = f.read(size - offset)
        data = data[: len(data) & ~1]
        return array.array("h", data), offset + len(data)

    def newest(self):
        """The newest WINDOW_S of samples, or none if the recording stopped
        growing (an output that is gone, or a recorder that died)."""
        size = os.path.getsize(self.path)
        now = time.monotonic()
        if size != self.size:
            self.size, self.grew_at = size, now
        if now - self.grew_at > 0.5:
            return array.array("h")
        want = int(WINDOW_S * RATE) * 2
        with open(self.path, "rb") as f:
            f.seek(max(0, size - want) & ~1)
            data = f.read(want)
        return array.array("h", data[: len(data) & ~1])

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.file.close()


class CpuWaits:
    """How long the threads that carry the sound waited for a CPU (the
    kernel's run-queue wait, the second number in a thread's schedstat):
    sampled at each look, so a break can be set against the waits around
    it. Where schedstat can't be read, every wait is 0, and breaks count in
    full."""

    def __init__(self):
        self.procs = []        # (pid, thread names that count, or None for all)
        self.samples = []      # (time, {(pid, tid): ns waited so far})

    def watch(self, pid, names=None):
        self.procs.append((pid, names))

    def sample(self, now):
        waits = {}
        for pid, names in self.procs:
            task = f"/proc/{pid}/task"
            try:
                tids = os.listdir(task)
            except OSError:
                continue
            for tid in tids:
                try:
                    if names is not None:
                        with open(f"{task}/{tid}/comm") as f:
                            if f.read().strip() not in names:
                                continue
                    with open(f"{task}/{tid}/schedstat") as f:
                        waits[(pid, tid)] = int(f.read().split()[1])
                except (OSError, ValueError, IndexError):
                    continue
        self.samples.append((now, waits))

    def longest(self, start, end, used=None):
        """The longest that any one of the threads waited for a CPU between
        `start` and `end`, in s (from the sample before `start` to the one
        after `end`, where there are such). With `used`, a wait counts only
        once: what was counted for an earlier break, up to its end, is left
        out, and `used` then marks every thread's waits up to this `end` as
        counted."""
        if not self.samples:
            return 0.0
        before = self.samples[0][1]
        after = self.samples[-1][1]
        for t, waits in self.samples:
            if t <= start:
                before = waits
            if t >= end:
                after = waits
                break
        if used is None:
            used = {}
        longest = max((after[k] - max(before[k], used.get(k, 0)) for k in after if k in before),
                      default=0)
        for k in after:
            used[k] = max(used.get(k, 0), after[k])
        return max(0, longest) / 1e9


def excused(waited):
    """How much of a break, or of the film's lag, a wait of `waited` s for a
    CPU can explain (CPU_WAIT_QUEUED_S)."""
    return max(0.0, waited - CPU_WAIT_QUEUED_S)


def peak(samples):
    return max((abs(x) for x in samples), default=0)


def pitch(samples):
    """The tone's frequency in Hz, from its rising crossings (with a dead
    band, so noise near zero counts for nothing): their number over the time
    they span, leaving out any break in the sound (a span between two
    crossings more than twice the usual one), so a window that the sound
    fills only in part (it just arrived, just left, or broke off for a
    moment) still reads right. None if the sound lasts too little of the
    window to tell."""
    band = max(200, peak(samples) // 4)
    rising = []
    state = 0
    for i, x in enumerate(samples):
        if state <= 0 and x > band:
            rising.append(i)
            state = 1
        elif state >= 0 and x < -band:
            state = -1
    spans = [b - a for a, b in zip(rising, rising[1:])]
    if len(spans) < 9:
        return None
    usual = sorted(spans)[len(spans) // 2]
    spans = [d for d in spans if d <= 2 * usual]
    if len(spans) < 9 or sum(spans) < 0.1 * RATE:
        return None
    return len(spans) / (sum(spans) / RATE)


class PacePoints:
    """Where the film is, by its pitch, along one output's sound with the
    breaks cut out (`sound`, cut at the indices `cuts`): one point a
    WINDOW_S, in steps of PACE_STEP_S, none across a cut, each with the
    stretch between two cuts that it lies in. Read as the sound grows: a
    cut only ever comes at the sound's end, so a point once read stays."""

    def __init__(self):
        self.points = []   # (where in the sound, s; the film's position, s; stretch)
        self.next = 0

    def update(self, sound, cuts):
        w, step = int(WINDOW_S * RATE), int(PACE_STEP_S * RATE)
        while self.next + w <= len(sound):
            i = self.next
            self.next += step
            if any(i < c < i + w for c in cuts):
                continue
            f = pitch(sound[i:i + w])
            if f is None or f < F0 - 20:
                continue
            self.points.append(((i + w / 2) / RATE, (f - F0) / SLOPE,
                                sum(1 for c in cuts if c <= i)))


def pace_fit(points):
    """The least-squares slope of the film's position against where in the
    sound it was, each stretch between two breaks with its own place (so a
    jump in the film across a break counts for nothing), and how much the
    fit has to go by: the sum of each point's squared distance from its
    stretch's mean time (more, and further apart, is steadier)."""
    sums = {}
    for t, p, k in points:
        s = sums.setdefault(k, [0, 0.0, 0.0, 0.0, 0.0])
        s[0] += 1
        s[1] += t
        s[2] += p
        s[3] += t * t
        s[4] += t * p
    num = sum(s[4] - s[1] * s[2] / s[0] for s in sums.values())
    spread = sum(s[3] - s[1] * s[1] / s[0] for s in sums.values())
    return (num / spread if spread > 1e-9 else None), spread


# What the newest stretch of a hold's sound needs to go by: as much as
# PACE_STRETCH_S of sound with no break gives.
_n = int(round((PACE_STRETCH_S - WINDOW_S) / PACE_STEP_S)) + 1
PACE_SPREAD = PACE_STEP_S ** 2 * _n * (_n * _n - 1) / 12 - 1e-6


def film_pace(points):
    """How many seconds of film the sound plays per second of it, over all
    of `points` (a PacePoints' list), and over the newest of them that have
    PACE_SPREAD to go by: (whole, newest, how many seconds of sound the
    newest reach back), or None till there is such a stretch."""
    for first in range(len(points) - 1, -1, -1):
        newest, spread = pace_fit(points[first:])
        if spread >= PACE_SPREAD:
            whole, _ = pace_fit(points)
            return whole, newest, points[-1][0] - points[first][0] + WINDOW_S
    return None


def film_position(samples):
    """Where in the clip the newest of its sound in `samples` comes from, in
    s (the sound's pitch says when it was; the window ends now)."""
    f = pitch(samples)
    if f is None or f < F0 - 20:
        return None
    # The pitch is the average over the sound in the window, about its
    # middle; the window's last WINDOW_S / 2 is at most that much later.
    return (f - F0) / SLOPE + WINDOW_S / 2


class Failure(Exception):
    pass


class Run:
    def __init__(self, args, tools):
        self.args = args
        self.tools = tools
        self.tmp = tempfile.mkdtemp(prefix="vp-sound-")
        self.runtime = os.path.join(self.tmp, "run")
        os.mkdir(self.runtime, 0o700)
        os.mkdir(os.path.join(self.tmp, "home"))
        # The test's own sound server and nothing else: its own runtime
        # folder (no desktop PipeWire or PulseAudio socket in it), its own
        # home for the server's settings, no autospawn. The app is also told
        # ao=pulse (start_app); the missing PipeWire stays as a second guard.
        self.env = dict(os.environ)
        self.env.update({
            "XDG_RUNTIME_DIR": self.runtime,
            "HOME": os.path.join(self.tmp, "home"),
            "PULSE_SERVER": f"unix:{self.runtime}/pulse/native",
            "PULSE_RUNTIME_PATH": os.path.join(self.runtime, "pulse"),
            "PIPEWIRE_REMOTE": os.path.join(self.runtime, "no-pipewire"),
        })
        self.env.pop("PULSE_SINK", None)
        # A Wayland display named relative to the runtime folder ("wayland-0")
        # is looked for in it: keep pointing at the desktop's own.
        wayland = os.environ.get("WAYLAND_DISPLAY", "")
        if wayland and not os.path.isabs(wayland) and os.environ.get("XDG_RUNTIME_DIR"):
            self.env["WAYLAND_DISPLAY"] = os.path.join(os.environ["XDG_RUNTIME_DIR"], wayland)
        self.server = None
        self.server_log = None
        self.app = None
        self.app_log = None
        self.recorders = {}
        self.headphones_module = None
        self.samples = []   # (time, peak on speakers, peak on headphones)
        self.cpu = CpuWaits()

    # The sound server

    def pactl(self, *argv, check=True):
        r = subprocess.run([self.tools["pactl"], *argv], env=self.env,
                           capture_output=True, text=True, timeout=10)
        if check and r.returncode != 0:
            raise Failure(f"pactl {' '.join(argv)} failed: {r.stderr.strip()}")
        return r.stdout.strip()

    def start_server(self):
        # A desktop's usual modules for this: stream-restore (which can tie a
        # stream to the output it was last on) and the default output kept;
        # no idle suspend, so an output's monitor runs on when nothing plays.
        # A microphone stand-in is the default input, set by name: otherwise
        # the default input is the default output's monitor, and recordings
        # of a monitor (the test's own) would move with it.
        server_env = dict(self.env)
        server_env.pop("PULSE_SERVER", None)
        self.server_log = open(os.path.join(self.tmp, "pulseaudio.log"), "wb")
        self.server = subprocess.Popen(
            [self.tools["pulseaudio"], "-n", "--daemonize=no", "--exit-idle-time=-1",
             "--disallow-exit", "--use-pid-file=no", "--log-target=stderr", "--log-level=notice",
             "-L", "module-native-protocol-unix",
             "-L", "module-null-sink sink_name=speakers sink_properties=device.description=Speakers",
             "-L", "module-null-source source_name=mic",
             "-L", "module-stream-restore",
             "-L", "module-default-device-restore"],
            env=server_env, stdout=subprocess.DEVNULL, stderr=self.server_log)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if self.server.poll() is not None:
                raise Failure("pulseaudio exited at start: "
                              + open(os.path.join(self.tmp, "pulseaudio.log")).read()[-2000:])
            if subprocess.run([self.tools["pactl"], "info"], env=self.env,
                              capture_output=True).returncode == 0:
                break
            time.sleep(0.1)
        else:
            raise Failure("pulseaudio didn't answer within 10 s")
        self.cpu.watch(self.server.pid)
        # The headphones' output exists from the start, unused, as a device
        # the system knows but doesn't play to: a new null output delivers
        # its first samples only after about 2 s (its first block), which
        # would stall whatever is moved onto it, a hold-up real headphones
        # don't have. Plugging them in is their becoming the default.
        self.headphones_module = self.pactl(
            "load-module", "module-null-sink", "sink_name=headphones",
            "sink_properties=device.description=Headphones")
        self.pactl("set-default-sink", "speakers")
        self.pactl("set-default-source", "mic")
        for sink in ("speakers", "headphones"):
            self.recorders[sink] = Recorder(self.tools["parec"], self.env, sink,
                                            os.path.join(self.tmp, f"{sink}.raw"))
        # Both recordings running (their first samples also take about 2 s).
        deadline = time.monotonic() + 10
        while not all(os.path.getsize(r.path) > 0 for r in self.recorders.values()):
            if time.monotonic() > deadline:
                raise Failure("the outputs' recordings didn't start within 10 s")
            time.sleep(0.05)
        log("sound server up: outputs 'speakers' (the default) and 'headphones' (unused)")

    def plug_in_headphones(self):
        # What macOS and Windows do on their own when headphones are plugged
        # in: they become the default output.
        self.pactl("set-default-sink", "headphones")

    def unplug_headphones(self):
        # Gone: the system's default goes back to the speakers.
        self.pactl("unload-module", self.headphones_module)
        self.headphones_module = None

    # The app

    def start_app(self):
        app_env = dict(self.env)
        app_env["VP_SETTINGS_DIR"] = os.path.join(self.tmp, "settings")
        app_env["VP_NO_SYSTEM_MEDIA_KEYS"] = "1"   # the system's media keys stay the person's
        # ao=pulse: the test's server is PulseAudio, so the player's engine
        # opens it straight away. Left to choose, it tries its PipeWire
        # output first, which here finds no server and gives up; mpv 0.41
        # with PipeWire 1.6 (Ubuntu 26.04) can freeze for good while it
        # gives up, about once in 60 opens on a busy machine (fixed in
        # mpv 0.42, mpv commit 1a78f9f). Only the test names the output:
        # the app sets no ao of its own (docs/sound-output.md).
        argv = [self.args.app, "--new-instance", "--mpv-option", "gpu-dumb-mode=yes",
                "--mpv-option", "ao=pulse", *self.args.extra_mpv_option, self.args.clip]
        self.app_log = open(os.path.join(self.tmp, "app.log"), "wb")
        self.app = subprocess.Popen(argv, env=app_env, stdout=self.app_log, stderr=subprocess.STDOUT)
        self.cpu.watch(self.app.pid, APP_SOUND_THREADS)
        log("app started: " + " ".join(argv[1:]))

    def check_app(self):
        if self.app.poll() is not None:
            raise Failure(f"the app exited (code {self.app.returncode}) while the film should play")

    # Looking at the outputs

    def look(self):
        now = time.monotonic()
        self.cpu.sample(now)
        seen = {}
        for sink in ("speakers", "headphones"):
            rec = self.recorders.get(sink)
            s = rec.newest() if rec else array.array("h")
            seen[sink] = (peak(s), film_position(s))
        self.samples.append((now, seen["speakers"][0], seen["headphones"][0]))
        if self.args.verbose:
            log("  look: " + ", ".join(
                f"{sink} {rec.size // 2 / RATE:.2f} s recorded, peak {seen[sink][0]}, film at "
                + (f"{seen[sink][1]:.2f}" if seen[sink][1] is not None else "-")
                for sink, rec in self.recorders.items()))
        return now, seen

    def wait_for(self, sink, other, timeout, what):
        """Until `sink` plays and `other` is silent; returns (time, film
        position) there."""
        deadline = time.monotonic() + timeout
        while True:
            self.check_app()
            now, seen = self.look()
            p, pos = seen[sink]
            if p >= LOUD and pos is not None and seen[other][0] <= QUIET:
                return now, pos
            if now > deadline:
                raise Failure(f"{what}: no sound on '{sink}' alone within {timeout:g} s "
                              f"(peaks now: speakers {seen['speakers'][0]}, headphones {seen['headphones'][0]})")
            time.sleep(0.05)

    def hold(self, sink, other, at, pos_at, what, hold_s=HOLD_S):
        """`sink` plays, alone, for `hold_s` (and on till its sound has a
        stretch steady enough to judge the pace by, PACE_STRETCH_S), and the
        film goes on at its own pace from (at, pos_at), and at PACE_MIN to
        PACE_MAX along its sound, over the whole hold and its newest
        stretch, with no break in the sound longer than BREAK_GAP_S and
        breaks that together last no longer than HOLD_GAP_S, once the
        sound's waits for a CPU are left out. Returns the newest (time,
        position) and how long it held."""
        rec = self.recorders[sink]
        self.cpu.sample(time.monotonic())
        offset = os.path.getsize(rec.path) & ~1
        # The sample at byte `o` of the recording played at about this time
        # (the recording trails by its latency, which CPU_WAIT_BEFORE_S
        # covers).
        t_first, o_first = time.monotonic(), offset
        def played_at(o):
            return t_first + (o - o_first) / 2 / RATE
        silent_run = 0
        silent_from = offset
        breaks = []   # (when it began, how long), of 20 ms or more
        # The hold's sound with its breaks cut out (and where), for its
        # pace (film_pace()); `quiet` is the run of silence so far, kept
        # if it ends up too short to be a break (a tone's crossings).
        sound, cuts, quiet = array.array("h"), [], array.array("h")
        pace_points = PacePoints()
        BREAK_MIN = int(0.02 * RATE)
        hold_began = time.monotonic()
        end = hold_began + hold_s
        last = (at, pos_at)
        bad_since = None
        while True:
            self.check_app()
            time.sleep(0.1)
            now, seen = self.look()
            # Every sample the output got since the hold began: each run of
            # silence of 20 ms or more in them is a break in the sound (a
            # tone's own crossings are a sample or two). One break may last
            # BREAK_GAP_S, all of them together HOLD_GAP_S, so sound that
            # keeps breaking off (choppy) fails too.
            start_o = offset
            samples, offset = rec.read_from(offset)
            for i, x in enumerate(samples):
                if -QUIET <= x <= QUIET:
                    if silent_run == 0:
                        silent_from = start_o + 2 * i
                    silent_run += 1
                    quiet.append(x)
                else:
                    if silent_run >= BREAK_MIN:
                        breaks.append((played_at(silent_from), silent_run / RATE))
                        if sound:
                            cuts.append(len(sound))
                    else:
                        sound.extend(quiet)
                    silent_run = 0
                    del quiet[:]
                    sound.append(x)
            going = [(played_at(silent_from), silent_run / RATE)] if silent_run >= BREAK_MIN else []
            # Each break, less what the sound's threads' waits for a CPU
            # from CPU_WAIT_BEFORE_S before it to CPU_WAIT_AFTER_S after its
            # end can explain of it (excused()), each wait left out of one
            # break only (breaks close together share their look back).
            # A thread's wait for a CPU shows only once it runs again, so a
            # break is held to BREAK_GAP_S only once it has ended and its
            # look after (CPU_WAIT_AFTER_S) is over: till then the sound's
            # threads may still be waiting, unseen, and it is held to
            # HOLD_GAP_S, as all breaks together are.
            judged = []   # (length, waited, counted, settled)
            used = {}
            for (break_at, length), ended in [(b, True) for b in breaks] + [(b, False) for b in going]:
                waited = self.cpu.longest(break_at - CPU_WAIT_BEFORE_S,
                                          min(now, break_at + length + CPU_WAIT_AFTER_S), used)
                settled = ended and now >= break_at + length + CPU_WAIT_AFTER_S
                judged.append((length, waited, max(0.0, length - excused(waited)), settled))
            longest = max((j[2] for j in judged if j[3]), default=0.0)
            unsettled = max((j[2] for j in judged if not j[3]), default=0.0)
            in_breaks = sum(j[2] for j in judged)
            if longest > BREAK_GAP_S or unsettled > HOLD_GAP_S or in_breaks > HOLD_GAP_S:
                worst = max(judged, key=lambda j: j[2])
                raise Failure(f"{what}: the sound on '{sink}' broke off after it had arrived: "
                              f"longest break {worst[2]:.3f} s (at most {BREAK_GAP_S} s once it "
                              f"has ended, {HOLD_GAP_S} s till then), all breaks {in_breaks:.3f} s (at most "
                              f"{HOLD_GAP_S} s), with the sound's waits for a CPU left out "
                              f"(that break {worst[0]:.3f} s, while they waited {worst[1]:.3f} s, "
                              f"which can explain {excused(worst[1]):.3f} s of it)")
            if seen[other][0] > QUIET:
                raise Failure(f"{what}: sound on '{other}' too (peak {seen[other][0]}), not only on '{sink}'")
            p, pos = seen[sink]
            if p < LOUD or pos is None:
                # A short break can spoil one look or two; a longer one, or
                # sound that isn't the film's tone, fails, unless the
                # sound's threads were waiting for a CPU.
                bad_since = now if bad_since is None else bad_since
                waited = self.cpu.longest(bad_since - CPU_WAIT_BEFORE_S, now)
                if now - bad_since > HOLD_GAP_S + WINDOW_S + excused(waited):
                    raise Failure(f"{what}: the sound on '{sink}' stopped or broke off after it had arrived "
                                  f"(newest quarter second: peak {p}, " + ("no steady tone" if p >= LOUD else "silent")
                                  + f"; the sound's threads waited {waited:.2f} s for a CPU meanwhile)")
                continue
            bad_since = None
            if not all(j[3] for j in judged):
                # The sound broke off moments ago, or still is broken off:
                # the newest quarter second's pitch is of the sound before
                # that, and the sound's threads may still be waiting for a
                # CPU, unseen. Its pace is judged once the break has
                # settled.
                continue
            # The film's pace by the output's own clock: the newest quarter
            # second's pitch is that of the recording's end, which, while
            # the sound server waits for a CPU, stops growing and falls
            # behind the wall clock (it renders what it missed once it runs
            # again, a break of silence if the player was starved too).
            # Judged by the wall clock, a server that got no CPU for 0.5 s
            # made the film look 0.4 s behind with no wait seen yet.
            heard = min(now, played_at(os.path.getsize(rec.path) & ~1))
            self.check_pace(at, pos_at, heard, pos, what)
            last = (heard, pos)
            if now < end:
                continue
            pace_points.update(sound, cuts)
            pace = film_pace(pace_points.points)
            if pace is not None or now >= end + PACE_WAIT_S:
                for length, waited, counted, _ in judged:
                    log(f"  a break of {length:.3f} s on '{sink}' while the sound's threads waited "
                        f"{waited:.3f} s for a CPU: counted {counted:.3f} s")
                log(f"  breaks on '{sink}' counted: longest {longest:.3f} s (at most {BREAK_GAP_S} s), "
                    f"all {in_breaks:.3f} s (at most {HOLD_GAP_S} s)")
                self.check_film_pace(pace, sound, cuts, sink, what)
                return last, now - hold_began

    def check_pace(self, at, pos_at, now, pos, what):
        expected = pos_at + (now - at)
        # The sound's waits for a CPU since put it behind too, by as much
        # as they can explain of a break (excused()).
        waited = self.cpu.longest(at, now) if pos < expected - POS_BEHIND_S else 0.0
        if pos < expected - POS_BEHIND_S - excused(waited) or pos > expected + POS_AHEAD_S:
            raise Failure(f"{what}: the film is at {pos:.2f} s by its sound, expected {expected:.2f} s "
                          f"(it was at {pos_at:.2f} s {now - at:.2f} s before; the sound's threads "
                          f"waited {waited:.2f} s for a CPU meanwhile): "
                          + ("it restarted or stalled" if pos < expected else "it jumped ahead"))

    def check_film_pace(self, pace, sound, cuts, sink, what):
        if pace is None:
            raise Failure(f"{what}: too little steady sound on '{sink}' to tell the film's pace "
                          f"({len(sound) / RATE:.2f} s of it, {len(cuts)} break(s) cut out, "
                          f"{PACE_WAIT_S:g} s after the hold's end)")
        whole, newest, reach = pace
        log(f"  the film's pace on '{sink}': {whole:.3f} s of film a second of sound "
            f"({len(sound) / RATE:.2f} s of it, {len(cuts)} break(s) cut out), "
            f"{newest:.3f} in its newest {reach:.2f} s (each {PACE_MIN} to {PACE_MAX})")
        for value, where in ((whole, "its sound"), (newest, f"its newest {reach:.2f} s of sound")):
            if not PACE_MIN <= value <= PACE_MAX:
                raise Failure(f"{what}: the film played {'slow' if value < PACE_MIN else 'fast'} "
                              f"on '{sink}': {value:.3f} s of film a second of {where} "
                              f"({PACE_MIN} to {PACE_MAX}), with the breaks in the sound cut out")

    def longest_gap(self, since):
        gap, start = 0.0, None
        for t, ps, ph in self.samples:
            if t < since:
                continue
            if ps <= QUIET and ph <= QUIET:
                start = t if start is None else start
                gap = max(gap, t - start)
            else:
                start = None
        return gap

    def move(self, action, sink, other, at, pos_at, what, hold_s=HOLD_S):
        """Do `action`, then the sound must arrive on `sink` alone, with the
        film where it should be, and no long silence, and stay there for
        `hold_s` (hold())."""
        moved_at = time.monotonic()
        action()
        log(f"{what} (film at about {pos_at + moved_at - at:.2f} s)")
        arrived, pos = self.wait_for(sink, other, MOVE_WAIT_S, what)
        log(f"  sound on '{sink}' alone after {arrived - moved_at:.2f} s, film at {pos:.2f} s")
        self.check_pace(at, pos_at, arrived, pos, what)
        gap = self.longest_gap(moved_at)
        log(f"  longest silence on both outputs: {gap:.2f} s")
        if gap > MAX_GAP_S:
            raise Failure(f"{what}: silent on both outputs for {gap:.2f} s (at most {MAX_GAP_S} s)")
        last, held = self.hold(sink, other, arrived, pos, what, hold_s)
        log(f"  held on '{sink}' for {held:.2f} s (at least {hold_s:g} s), film at {last[1]:.2f} s")
        return last

    def run(self):
        self.start_server()
        self.start_app()
        at, pos = self.wait_for("speakers", "headphones", START_WAIT_S, "the film's start")
        log(f"film playing on 'speakers', at {pos:.2f} s")
        (at, pos), _ = self.hold("speakers", "headphones", at, pos, "before any change")
        at, pos = self.move(self.plug_in_headphones, "headphones", "speakers", at, pos,
                            "headphones plugged in and made the default")
        self.move(self.unplug_headphones, "speakers", "headphones", at, pos,
                  "headphones unplugged", LAST_HOLD_S)

    def close(self):
        if self.app and self.app.poll() is None:
            self.app.terminate()
            try:
                self.app.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.app.kill()
                self.app.wait()
        for rec in self.recorders.values():
            rec.stop()
        if self.server and self.server.poll() is None:
            self.server.terminate()
            try:
                self.server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.server.kill()
                self.server.wait()
        for f in (self.app_log, self.server_log):
            if f:
                f.close()

    def show_logs(self):
        for name in ("app.log", "pulseaudio.log"):
            path = os.path.join(self.tmp, name)
            if os.path.exists(path):
                text = open(path, errors="replace").read().strip()
                print(f"--- {name} (last 3000 characters) ---\n{text[-3000:]}", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--app", required=True)
    ap.add_argument("--clip", required=True)
    ap.add_argument("--keep", action="store_true", help="keep the recordings and logs")
    ap.add_argument("--verbose", action="store_true", help="print every look at the outputs")
    ap.add_argument("--extra-mpv-option", action="append", default=[], metavar="NAME=VALUE",
                    help="passed to the app as --mpv-option, to break the player on purpose "
                         "(e.g. input-ipc-server=PATH, to pause or seek it from outside). "
                         "audio-device=pulse/speakers does not pin the sound here: "
                         "PulseAudio 16 moves a stream to the new default even when "
                         "its device was named")
    args = ap.parse_args()
    args.extra_mpv_option = [x for o in args.extra_mpv_option for x in ("--mpv-option", o)]

    tools = {name: shutil.which(name) for name in ("pulseaudio", "pactl", "parec")}
    missing = [name for name, path in tools.items() if not path]
    if missing:
        print("SKIP: needs " + ", ".join(missing)
              + " (Ubuntu: apt install pulseaudio pulseaudio-utils)", flush=True)
        return SKIP
    if not os.environ.get("DISPLAY") and not os.environ.get("WAYLAND_DISPLAY"):
        print("SKIP: needs a display for the app (run under tests/tools/with-xvfb.sh or xvfb-run)",
              flush=True)
        return SKIP

    run = Run(args, tools)
    try:
        run.run()
        log("PASS: the sound followed the default output both ways, the film went on")
        return 0
    except Failure as e:
        log(f"FAIL: {e}")
        run.show_logs()
        return 1
    finally:
        run.close()
        if args.keep:
            print(f"recordings and logs kept in {run.tmp}", flush=True)
        else:
            shutil.rmtree(run.tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
