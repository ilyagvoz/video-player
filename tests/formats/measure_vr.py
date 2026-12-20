#!/usr/bin/env python3
"""How fast does the flat VR view play here, and how long does a turn take?

The flat VR view (docs/vr.md) shows one eye of a VR video as an ordinary
picture: FFmpeg's v360 filter makes each frame again, in the processor, and
each turn (J, L, I, K) makes v360 build its tables again. This plays the
heaviest kind of VR film there is in the app and reports what it managed:

- the clip: VR180, side by side, 8192x4096 (two eyes of 4096x4096), 60
  frames a second, HEVC 10-bit at 80 Mbit/s, a key frame each second, about
  10 s; its name ends in "_180_LR" and Google's spherical video boxes are in
  it, as a VR180 camera's file has them. Made once with FFmpeg (a few
  minutes) and kept in --work. The project's own clip, never another file:
  this tool has no way to be given one.
- the layout the app found as the file opened (its "[player] VR: the file
  opened in its flat view (...)" line), and the video decoder mpv used;
- straight ahead, playing: the frames the window drew a second, beside the
  clip's 60, the frames mpv dropped, and how far the clip played against
  the time that took;
- turned, paused half a second after a key frame, as one stops to look
  round: the time from a turn (as a press of J, L, I or K) until the
  turned view is drawn, for 8 turns (left and back, up and back, twice),
  the middle one and the slowest. Paused, mpv decodes the frame shown
  again, from a key frame before it, and makes it with the new view. The
  app answers once the window draws a frame that differs from the one
  before the turn (mpv first asks to draw the old picture again);
- turning while it plays: 4 turns a second and a half apart, and the frames
  drawn a second and dropped meanwhile.

It plays in one run of the app, with --test-hooks (vp-test-vr-turn,
vp-test-frames: MainWindow::enableTestHooks()), its own settings folder and
no sound output. The app is quit at the end (vp-test-quit), or ended by its
own process id if it doesn't quit within 30 s, and this script waits until
it is gone, so no player of this run is left open after it.

Reported, not judged: the numbers are what this computer manages. Only a
run where the app couldn't play the clip, or never showed the flat view,
fails (exit code 1). A clip FFmpeg can't make means nothing was measured:
that fails too, and the summary line starts with "NOT MEASURED", so a check
that measured nothing never reads as passed.

The owner's local checks run it (scripts/local/build-windows.ps1,
scripts/local/build-macos.sh). By hand:

    python3 tests/formats/measure_vr.py --app PATH/TO/VideoPlayer \\
        --work build/vr-clips --out dist/vr-speed

Writes vr-speed.md, vr-speed.json and summary.txt (one line) to --out.
Needs FFmpeg with libx265.
"""

import argparse
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "data"))
from play_clips import IS_WINDOWS, IpcError, connect_ipc  # noqa: E402
from make_vr_clips import add_to_sample_entry, spherical_boxes  # noqa: E402

# The clip: VR180 side by side, two eyes of 4096x4096.
W, H, FPS, SECONDS = 8192, 4096, 60, 10
LABEL = "8K VR180 side by side, 60 fps HEVC 10-bit"
# A moving test pattern with film grain, so the decoder has real work.
PATTERN = "testsrc2=size={w}x{h}:rate={fps}:duration={dur},noise=alls=6:allf=t"
VIDEO = ["-c:v", "libx265", "-preset", "ultrafast", "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1",
         "-b:v", "80M", "-g", str(FPS), "-x265-params", "log-level=error"]
# Making it takes 2-3 minutes on 4 cores; past this, give up.
FFMPEG_LIMIT = 1800

# The turns: as many degrees right and up as each press of J, L, I or K
# turns (vrview::kTurnDegrees), each within what a VR180 view can turn from
# straight ahead, and back to it after each pair.
STEP = 30
PLAY_TURNS = [(-STEP, 0), (STEP, 0), (0, STEP), (0, -STEP)]
TURNS = PLAY_TURNS * 2
# Where the turns are made, paused: half a second after the key frame at 8 s.
# (One list of places: the report names each.)
SPOTS = [("mid", 8.5, "half a second after a key frame")]
# Playing straight ahead is measured from here (once the view is up) ...
PLAY_FROM = 1.0
# ... to this much before the end.
PLAY_END_LEAD = 1.0
# Turns while playing start here, one every TURN_GAP seconds.
PLAY_TURNS_FROM = 1.0
TURN_GAP = 1.5
# The longest wait for one turn's picture (the app answers "timeout" at 60 s).
TURN_LIMIT = 70
# The whole run; past it the app is ended.
RUN_LIMIT = 600
# The time the app has to quit once asked, before it is ended.
QUIT_WAIT = 30
# The time the app has to open its player's connection.
CONNECT_WAIT = 60
# Paused, no new frame drawn for this long: nothing more is on its way.
SETTLE_QUIET = 0.5
# The longest wait for a seek's picture.
SEEK_WAIT = 60


def clip_path(work):
    # The VR tags end the name, as VR players read them.
    return os.path.join(work, f"vrspeed_8k60_{SECONDS}s_180_LR.mp4")


def make_clip(ffmpeg, work):
    """The clip, made now or by an earlier run: (path, None), or (None, why)."""
    path = clip_path(work)
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return path, None
    os.makedirs(work, exist_ok=True)
    tmp = path + ".part.mp4"
    # No +faststart: the movie box comes after the media, so the boxes put
    # into it move nothing that a chunk offset points at (add_to_sample_entry).
    cmd = [ffmpeg, "-v", "error", "-y",
           "-f", "lavfi", "-i", PATTERN.format(w=W, h=H, fps=FPS, dur=SECONDS),
           "-f", "lavfi", "-i", f"sine=frequency=440:sample_rate=48000:duration={SECONDS}",
           *VIDEO, "-c:a", "aac", "-b:a", "96k", tmp]
    t0 = time.monotonic()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=FFMPEG_LIMIT)
    except subprocess.TimeoutExpired:
        if os.path.exists(tmp):
            os.remove(tmp)
        return None, f"FFmpeg took over {FFMPEG_LIMIT} s"
    except OSError as e:   # no FFmpeg there at all
        return None, f"could not run {ffmpeg}: {e.strerror or e}"
    if p.returncode != 0:
        if os.path.exists(tmp):
            os.remove(tmp)
        return None, (p.stderr.strip().splitlines() or ["ffmpeg failed"])[-1]
    try:
        # VR180 (the front half of the sphere), left eye beside the right.
        add_to_sample_entry(tmp, spherical_boxes("half", 2))
    except (SystemExit, OSError, ValueError, TypeError) as e:
        os.remove(tmp)
        return None, f"could not add the spherical video boxes: {e}"
    os.replace(tmp, path)
    print(f"  made {os.path.basename(path)} in {time.monotonic() - t0:.0f} s")
    return path, None


class Run:
    """One run of the app: its player's IPC, the app's own messages, and a
    watchdog that ends it at RUN_LIMIT whatever happens."""

    def __init__(self, app, clip):
        self.tmpdir = tempfile.mkdtemp(prefix="vp-vr-")
        self.ipc_path = (r"\\.\pipe\vp-vr-" + os.path.basename(self.tmpdir)) if IS_WINDOWS \
            else os.path.join(self.tmpdir, "ipc.sock")
        cmd = [app, "--test-hooks", "--mpv-option", "ao=null",
               "--mpv-option", f"input-ipc-server={self.ipc_path}", clip]
        # VP_SETTINGS_DIR: settings of its own, never the person's own.
        # VP_NO_SYSTEM_MEDIA_KEYS: the system's media keys and panel stay
        # with the person's own player (src/main.cpp).
        env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1",
                   VP_SETTINGS_DIR=os.path.join(self.tmpdir, "settings"))
        self.log_path = os.path.join(self.tmpdir, "app.log")
        self.log = open(self.log_path, "wb")
        self.t0 = time.monotonic()
        self.proc = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        self.killed = threading.Event()
        self.timer = threading.Timer(RUN_LIMIT, self._watchdog)
        self.timer.daemon = True
        self.timer.start()
        self.ipc = None
        self.seen = 0   # events already looked at by wait_message

    def _watchdog(self):
        if self.proc.poll() is None:
            self.killed.set()
            self.proc.kill()

    def connect(self):
        self.ipc = connect_ipc(self.ipc_path, self.proc, time.monotonic() + CONNECT_WAIT)

    def get(self, name):
        return self.ipc.get(name)

    def wait_message(self, name, limit):
        """The args after `name` of the app's next "script-message <name> ...",
        or None if none came within `limit` seconds."""
        end = time.monotonic() + limit
        while time.monotonic() < end and self.proc.poll() is None:
            events = self.ipc.events
            while self.seen < len(events):
                ev = events[self.seen]
                self.seen += 1
                args = ev.get("args") or []
                if ev.get("event") == "client-message" and args[:1] == [name]:
                    return args[1:]
            self.ipc.get("pause")   # reads, and so collects, pending events
            time.sleep(0.01)
        return None

    def seek(self, to):
        """Seeks exactly to `to` s, and waits until its picture is shown
        (mpv's playback-restart: time-pos says `to` at once, long before)."""
        self.seen = len(self.ipc.events)
        self.ipc.command("seek", to, "absolute+exact")
        end = time.monotonic() + SEEK_WAIT
        while time.monotonic() < end and self.proc.poll() is None:
            events = self.ipc.events
            while self.seen < len(events):
                self.seen += 1
                if events[self.seen - 1].get("event") == "playback-restart":
                    return True
            self.ipc.get("pause")   # reads, and so collects, pending events
            time.sleep(0.01)
        return False

    def ask(self, *args, reply, limit=30):
        self.seen = len(self.ipc.events)
        self.ipc.command("script-message", *args)
        return self.wait_message(reply, limit)

    def frames_drawn(self):
        got = self.ask("vp-test-frames", reply="vp-test-frames-done")
        try:
            return int(got[0])
        except (TypeError, IndexError, ValueError):
            return None

    def end(self):
        """Quits the app, or ends it by its process id, and waits until it
        is gone: no player of this run outlives this call."""
        if self.ipc and self.proc.poll() is None:
            try:
                self.ipc.command("script-message", "vp-test-quit")
            except (IpcError, OSError):
                pass
        if self.ipc:
            self.ipc.close()
        try:
            self.proc.wait(timeout=QUIT_WAIT)
            quit_itself = True
        except subprocess.TimeoutExpired:
            self.proc.kill()
            quit_itself = False
        self.proc.wait()   # killed: returns once it is gone
        self.timer.cancel()
        self.log.close()
        with open(self.log_path, "r", errors="replace") as f:
            text = f.read()
        shutil.rmtree(self.tmpdir, ignore_errors=True)
        return quit_itself, text


def drop_counts(run):
    vo = run.get("frame-drop-count")
    dec = run.get("decoder-frame-drop-count")
    return (vo if isinstance(vo, int) else 0) + (dec if isinstance(dec, int) else 0)


def settle(run, limit=60):
    """Waits until the window has drawn no new frame for SETTLE_QUIET s
    (paused: nothing more is on its way)."""
    end = time.monotonic() + limit
    last = run.frames_drawn()
    while time.monotonic() < end and run.proc.poll() is None:
        time.sleep(SETTLE_QUIET)
        now = run.frames_drawn()
        if now == last:
            return
        last = now


def wait_position(run, at, limit):
    """Waits until the clip has played to `at` s; its position then, or None."""
    end = time.monotonic() + limit
    while time.monotonic() < end and run.proc.poll() is None:
        pos = run.get("time-pos")
        if isinstance(pos, (int, float)) and pos >= at:
            return float(pos)
        time.sleep(0.02)
    return None


def measure(app, clip):
    """Plays the clip once in the app; returns a dict of what was measured."""
    r = {"layout": None, "decoder": None, "flat_view": False, "play": None,
         "turns": {key: [] for key, _, _ in SPOTS}, "turn_answers": {key: [] for key, _, _ in SPOTS},
         "play_turns": None, "problems": []}
    run = Run(app, clip)
    try:
        run.connect()
        # The flat view, as the file opened: its entry ("@vr") among mpv's filters.
        end = time.monotonic() + 60
        while time.monotonic() < end and run.proc.poll() is None:
            vf = run.get("vf")
            if isinstance(vf, list) and any(isinstance(f, dict) and f.get("label") == "vr" for f in vf):
                r["flat_view"] = True
                break
            time.sleep(0.1)
        if not r["flat_view"]:
            r["problems"].append("the flat VR view did not come on as the clip opened")
            return r

        # Straight ahead, playing.
        p0 = wait_position(run, PLAY_FROM, 60)
        if p0 is None:
            r["problems"].append("the clip did not play")
            return r
        d0, drops0, t0 = run.frames_drawn(), drop_counts(run), time.monotonic()
        p0 = run.get("time-pos") or p0
        p1 = wait_position(run, SECONDS - PLAY_END_LEAD, SECONDS * 3 + 30)
        if p1 is None:
            r["problems"].append("the clip stopped playing before its end")
            return r
        p1 = run.get("time-pos") or p1
        d1, drops1, t1 = run.frames_drawn(), drop_counts(run), time.monotonic()
        hw = run.get("hwdec-current")
        r["decoder"] = hw if isinstance(hw, str) and hw else None
        wall = t1 - t0
        r["play"] = {"from": round(p0, 3), "to": round(p1, 3), "wall": round(wall, 3),
                     "drawn": (d1 - d0) if d0 is not None and d1 is not None else None,
                     "frames": round((p1 - p0) * FPS), "dropped": drops1 - drops0}

        # Turned, paused (SPOTS).
        run.ipc.command("set_property", "pause", True)
        for key, at, _ in SPOTS:
            if not run.seek(at):
                # Its picture never came: a turn timed from there would be
                # timed from somewhere else.
                r["turn_answers"][key].append(f"the seek to {at} s never ended")
                continue
            for right, up in TURNS:
                # Nothing else on its way to the screen: the seek's picture
                # or the last turn's, drawn.
                settle(run)
                got = run.ask("vp-test-vr-turn", str(right), str(up), reply="vp-test-vr-turn-done",
                              limit=TURN_LIMIT)
                answer = got[0] if got else "no answer"
                r["turn_answers"][key].append(answer)
                if _num(answer):
                    r["turns"][key].append(float(answer))

        # Turning while it plays.
        run.seek(PLAY_TURNS_FROM)
        run.ipc.command("set_property", "pause", False)
        wait_position(run, PLAY_TURNS_FROM + 0.2, 30)
        d0, drops0, t0 = run.frames_drawn(), drop_counts(run), time.monotonic()
        p0 = run.get("time-pos")
        for right, up in PLAY_TURNS:
            run.ipc.command("script-message", "vp-test-vr-turn", str(right), str(up))
            time.sleep(TURN_GAP)
        d1, drops1, t1 = run.frames_drawn(), drop_counts(run), time.monotonic()
        p1 = run.get("time-pos")
        if isinstance(p0, (int, float)) and isinstance(p1, (int, float)):
            r["play_turns"] = {"wall": round(t1 - t0, 3), "played": round(p1 - p0, 3),
                               "drawn": (d1 - d0) if d0 is not None and d1 is not None else None,
                               "frames": round((p1 - p0) * FPS), "dropped": drops1 - drops0}
    except IpcError as e:
        r["problems"].append(f"lost the player: {e}")
    finally:
        quit_itself, text = run.end()
        if run.killed.is_set():
            r["problems"].append(f"did not finish within {RUN_LIMIT} s (stopped)")
        elif not quit_itself:
            r["problems"].append(f"did not quit within {QUIT_WAIT} s of being asked (stopped)")
        r["exit_code"] = run.proc.returncode
        # The app's own lines: the layout it found, and the decoder.
        for ln in text.splitlines():
            if "[player] VR: the file opened in its flat view (" in ln:
                r["layout"] = ln.split("flat view (", 1)[1].rsplit(")", 1)[0]
            if "[player] video decoder:" in ln and not r["decoder"]:
                r["decoder"] = ln.split("video decoder:", 1)[1].strip()
        if r["problems"]:
            r["log_tail"] = text.splitlines()[-15:]
    return r


def describe(decoder):
    if not decoder:
        return "not known"
    if decoder in ("no", "software"):
        return "software"
    if decoder.startswith("hardware"):
        return decoder
    return f"hardware ({decoder})"


def per_second(n, wall):
    return n / wall if n is not None and wall else None


def turn_text(turns, answers):
    """"420 ms middle, 450 ms slowest of 4", and any turn not measured."""
    if not turns:
        return "not measured (" + ", ".join(answers or ["no turn made"]) + ")"
    text = (f"{statistics.median(turns):.0f} ms middle, {max(turns):.0f} ms slowest "
            f"of {len(turns)}")
    missed = [a for a in answers if not _num(a)]
    return text + (f" ({len(missed)} more not measured: {', '.join(missed)})" if missed else "")


def _num(s):
    try:
        float(s)
        return True
    except ValueError:
        return False


def summary_line(r):
    """One line for the local check's summary."""
    if r["problems"]:
        return f"{LABEL}: the app could not play it in its flat view ({'; '.join(r['problems'])})"
    play, pt = r["play"], r["play_turns"]
    parts = [f"{LABEL}: found {r['layout'] or 'a VR layout (not named in the log)'}",
             f"decoder {describe(r['decoder'])}"]
    fps = per_second(play["drawn"], play["wall"])
    parts.append(f"{fps:.1f} of {FPS} frames a second drawn, {play['dropped']} of {play['frames']} dropped"
                 if fps is not None else f"frames drawn not known, {play['dropped']} of {play['frames']} dropped")
    parts.append("a turn, paused " + ", ".join(
        f"{where}: {turn_text(r['turns'][key], r['turn_answers'][key])}" for key, _, where in SPOTS))
    if pt:
        fps = per_second(pt["drawn"], pt["wall"])
        parts.append(f"turning while playing: {fps:.1f} frames a second drawn, {pt['dropped']} dropped"
                     if fps is not None else f"turning while playing: {pt['dropped']} dropped")
    return "; ".join(parts)


def report(r, label):
    lines = [f"### The flat VR view's speed: {label}", "",
             f"The clip: {LABEL}, {W}x{H}, {SECONDS} s, made by this check "
             "(tests/formats/measure_vr.py). Reported, not judged.", ""]
    if r["problems"]:
        lines += ["❌ " + "; ".join(r["problems"]), ""]
        if r.get("log_tail"):
            lines += ["The app's last lines:", "", "```"] + r["log_tail"] + ["```", ""]
    lines += [f"- Layout the app found: {r['layout'] or 'not known'}",
              f"- Video decoder: {describe(r['decoder'])}"]
    play = r["play"]
    if play:
        fps = per_second(play["drawn"], play["wall"])
        lines.append(
            f"- Straight ahead, playing from {play['from']:.1f} s to {play['to']:.1f} s of the clip "
            f"in {play['wall']:.1f} s: "
            + (f"{fps:.1f} frames a second drawn of the clip's {FPS}" if fps is not None
               else "frames drawn not known")
            + f"; {play['dropped']} of its {play['frames']} frames dropped by the player.")
    for key, at, where in SPOTS:
        answers = r["turn_answers"][key]
        lines.append(f"- A turn, paused {where} ({at:.1f} s; the clip has one each second), from the "
                     f"press to the turned view drawn: {turn_text(r['turns'][key], answers)}"
                     + (f". Each, in ms: {', '.join(answers)}." if answers else "."))
    pt = r["play_turns"]
    if pt:
        fps = per_second(pt["drawn"], pt["wall"])
        lines.append(f"- Turning while it plays ({len(PLAY_TURNS)} turns, {TURN_GAP} s apart, "
                     f"{pt['wall']:.1f} s, {pt['played']:.1f} s of the clip played): "
                     + (f"{fps:.1f} frames a second drawn; " if fps is not None else "")
                     + f"{pt['dropped']} frames dropped by the player.")
    lines += ["", "Frames drawn are the clip's frames the window drew; the player drops a frame "
              "when it is late. A turn makes the view's tables again (docs/vr.md); paused, mpv "
              "also decodes the frame shown again, from a key frame before it."]
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--work", required=True, help="folder for the clip (kept, reused)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--label", default=platform.system())
    args = ap.parse_args()
    # A Windows console can't print every character of the app's log.
    sys.stdout.reconfigure(errors="replace")
    os.makedirs(args.out, exist_ok=True)

    print(f"{LABEL} ({W}x{H}), {SECONDS} s:")
    path, err = make_clip(args.ffmpeg, args.work)
    if not path:
        summary = (f"NOT MEASURED: FFmpeg could not make the {LABEL} clip, so the app played nothing "
                   f"({err}). Needs an FFmpeg with libx265")
        with open(os.path.join(args.out, "summary.txt"), "w", encoding="utf-8") as f:
            f.write(summary + "\n")
        with open(os.path.join(args.out, "vr-speed.md"), "w", encoding="utf-8") as f:
            f.write(f"### The flat VR view's speed: {args.label}\n\n{summary}\n")
        print(summary)
        return 1
    r = measure(args.app, path)
    r["label"] = args.label
    summary = summary_line(r)
    with open(os.path.join(args.out, "vr-speed.md"), "w", encoding="utf-8") as f:
        f.write(report(r, args.label))
    with open(os.path.join(args.out, "vr-speed.json"), "w", encoding="utf-8") as f:
        json.dump(r, f, indent=1)
    with open(os.path.join(args.out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(summary + "\n")
    print(summary)
    for ln in r.get("log_tail", []):
        print("    | " + ln)
    return 1 if r["problems"] else 0


if __name__ == "__main__":
    sys.exit(main())
