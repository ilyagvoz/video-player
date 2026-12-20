#!/usr/bin/env python3
"""Tests tests/formats/measure_vr.py, the VR speed check (run by ctest).

The owner's local runs (scripts/local/build-windows.ps1, build-macos.sh) show
its summary line beside PASS or FAIL. The app and FFmpeg are stood in, so
this runs on any machine without either, in a few seconds:

- FFmpeg that fails, and FFmpeg that isn't there: nothing was measured, so
  the run fails and its summary says NOT MEASURED;
- no FFmpeg, and --libmpv: the clip is made with that libmpv (a library
  that won't load: NOT MEASURED, naming it), and an FFmpeg that is there
  is used first; a real libmpv (the system's, on Linux: CI has it) makes a
  small clip with the tool's own encoding settings, and the tool's check
  reads its HEVC, size, bit depth and frames, and rejects it as not the
  8K clip;
- the tool takes no file to measure: only its own clip, in --work;
- the PC's build step (read as text): without FFmpeg, only shinchiro's
  engine hands its libmpv to the tool, and the summary line is cleaned of
  the home folder;
- the summary and the report, from what a run measured (main() with the
  clip and the measuring stood in);
- a stand-in app that serves the player's connection as the app does
  (--test-hooks): the run measures (a seek whose picture never comes
  leaves the turns there untimed), quits the app, and the app is gone when
  the tool returns; one that won't quit is ended by its process id; one
  that never opens the connection, and one that exits at once, fail the run
  and leave no process either. The PC's build script looks for any Video
  Player still open before it installs, so none of this step may be left.
  Not on Windows: the stand-in app starts by its #! line.

The real app's hooks (vp-test-vr-turn, vp-test-frames) are not run here: an
8K clip takes minutes to make. They run in the local builds' step.

Usage: measure_vr_test.py     (exit 0 when every case holds)
"""

import ctypes.util
import importlib.util
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "measure_vr.py")

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     | " + str(detail).replace("\n", "\n     | "))


def run_tool(work, *extra):
    out = os.path.join(work, "out")
    shutil.rmtree(out, ignore_errors=True)
    p = subprocess.run([sys.executable, "-I", TOOL, "--app", os.path.join(work, "no-app"),
                        "--work", os.path.join(work, "clips"), "--out", out, *extra],
                       capture_output=True, text=True, timeout=60)
    summary = ""
    if os.path.exists(os.path.join(out, "summary.txt")):
        with open(os.path.join(out, "summary.txt"), encoding="utf-8") as f:
            summary = f.read()
    return p.returncode, summary, p.stdout + p.stderr


# A stand-in for the app: serves the player's connection (mpv's JSON IPC,
# one client) as the app with --test-hooks does, playing a clip in real time
# at 50 frames a second drawn. MODE: "quits" (as the app, on vp-test-quit),
# "seek-never-ends" (the same, but a seek's picture never comes),
# "stays" (answers, but never quits), "silent" (never opens the connection),
# "dies" (exits at once, code 3).
FAKE_APP = r'''
import json, os, socket, sys, time
MODE = %(mode)r
if MODE == "dies":
    sys.exit(3)
path = [a.split("=", 1)[1] for a in sys.argv if a.startswith("input-ipc-server=")][0]
with open(%(pidfile)r, "w") as f:
    f.write(str(os.getpid()))
print("mpv info: [player] video decoder: hardware (videotoolbox)", flush=True)
if MODE == "silent":
    time.sleep(3600)
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(1)
conn, _ = srv.accept()
print("mpv info: [player] VR: the file opened in its flat view (VR180 side by side)", flush=True)
start, base, paused, drawn_base = time.monotonic(), 0.0, False, 0.0
def pos():
    return base if paused else base + time.monotonic() - start
def drawn():
    return int(drawn_base if paused else drawn_base + 50 * (time.monotonic() - start))
def send(obj):
    conn.sendall((json.dumps(obj) + "\n").encode())
buf = b""
while True:
    data = conn.recv(65536)
    if not data:
        break
    buf += data
    while b"\n" in buf:
        line, buf = buf.split(b"\n", 1)
        msg = json.loads(line)
        cmd, rid = msg["command"], msg.get("request_id")
        events, reply = [], {"error": "success", "request_id": rid}
        if cmd[0] == "get_property":
            values = {"vf": [{"name": "lavfi", "label": "vr", "enabled": True, "params": {}}],
                      "time-pos": pos(), "hwdec-current": "videotoolbox", "pause": paused,
                      "frame-drop-count": int(pos()), "decoder-frame-drop-count": 0}
            reply["data"] = values.get(cmd[1])
        elif cmd[:2] == ["set_property", "pause"]:
            if cmd[2] != paused:
                base, drawn_base, start, paused = pos(), drawn(), time.monotonic(), cmd[2]
        elif cmd[0] == "seek":
            base, start = float(cmd[1]), time.monotonic()
            drawn_base = drawn() + 1
            if MODE != "seek-never-ends":
                events.append({"event": "playback-restart"})
        elif cmd[:2] == ["script-message", "vp-test-frames"]:
            events.append({"event": "client-message", "args": ["vp-test-frames-done", str(drawn())]})
        elif cmd[:2] == ["script-message", "vp-test-vr-turn"]:
            events.append({"event": "client-message", "args": ["vp-test-vr-turn-done", "123.4"]})
        elif cmd[:2] == ["script-message", "vp-test-quit"]:
            send(reply)
            if MODE == "quits":
                sys.exit(0)
            continue
        send(reply)
        for e in events:
            send(e)
if MODE == "stays":
    time.sleep(3600)   # the connection closed: still no quitting
'''


def gone(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return True
    except PermissionError:
        return False
    return False


def real_libmpv(work, mv):
    """A small clip made by a real libmpv (libmpv_encode.py) with the tool's
    own source and settings: HEVC (hev1), 10-bit, every frame, and the
    tool's check says it isn't the 8K clip. The system's libmpv: on Linux
    it must be there (CI installs libmpv-dev); elsewhere a run without one
    says so and goes on."""
    lib = ctypes.util.find_library("mpv")
    if not lib and sys.platform.startswith("linux"):
        lib = "libmpv.so.2"   # the system's loader finds it, with or without ldconfig's list
    if not lib:
        print("skip a real libmpv's clip: no libmpv found here")
        return
    seconds = 0.5

    def make(name, options):
        out = os.path.join(work, name)
        p = subprocess.run([sys.executable, "-I", mv.LIBMPV_ENCODE, "--libmpv", lib, "--out", out,
                            "--source", mv.LIBMPV_SOURCE.format(w=128, h=64, fps=mv.FPS, dur=seconds),
                            *[a for o in options for a in ("--option", o)]],
                           capture_output=True, text=True, timeout=60)
        return out, p

    t0 = time.monotonic()
    out, p = make("small.mp4", mv.LIBMPV_OPTIONS)
    took = time.monotonic() - t0
    expect("a real libmpv (%s) makes a clip with the tool's settings (%.1f s)" % (lib, took),
           p.returncode == 0 and os.path.exists(out), "exit %s\n%s%s" % (p.returncode, p.stdout, p.stderr))
    if p.returncode != 0 or not os.path.exists(out):
        return
    v = mv.video_track(out)
    frames = round(mv.FPS * seconds)
    expect("its clip: HEVC (hev1), 128x64, 10-bit, all %d frames" % frames,
           v == {"kind": "hev1", "width": 128, "height": 64, "depth": 10, "frames": frames}, v)
    short = "%d of its %d frames" % (frames, mv.FPS * mv.SECONDS)
    expect("the tool's check: not the 8K clip, and says how",
           mv.check_clip(out) == "128x64, " + short, mv.check_clip(out))

    # The check's other guards, each on a real clip that differs from the
    # tool's own in that one way: 8-bit, and not HEVC.
    eight, p = make("small-8bit.mp4", [o.replace("yuv420p10le", "yuv420p") for o in mv.LIBMPV_OPTIONS])
    expect("an 8-bit clip: the check says 8-bit",
           p.returncode == 0 and mv.check_clip(eight) == "128x64, 8-bit, " + short,
           (p.returncode, p.stdout, mv.check_clip(eight) if os.path.exists(eight) else "no file"))
    h264, p = make("small-h264.mp4", [o.replace("libx265", "libx264").replace("x265-params", "x264-params")
                                      for o in mv.LIBMPV_OPTIONS if not o.startswith("vf=")])
    got = mv.check_clip(h264) if p.returncode == 0 else None
    expect("an H.264 clip: the check says it isn't HEVC",
           got is not None and got.startswith("avc1, not HEVC, 128x64, "), (p.returncode, p.stdout, got))

    # make_clip checks what it made: a stand-in FFmpeg that "makes" the
    # small clip leaves no clip, and says why.
    if os.name != "nt":
        fake = os.path.join(work, "ffmpeg-small-clip")
        with open(fake, "w") as f:
            f.write('#!/bin/sh\nfor last; do :; done\ncp "%s" "$last"\n' % out)
        os.chmod(fake, os.stat(fake).st_mode | stat.S_IXUSR)
        clips = os.path.join(work, "checked-clips")
        got = mv.make_clip(fake, clips)
        expect("make_clip checks the clip made, keeps none that is wrong, and says why",
               got == (None, "FFmpeg made a clip that is not the one asked for: 128x64, " + short)
               and not os.listdir(clips), (got, os.listdir(clips)))


def pc_step():
    """The PC's build step (build-windows.ps1, 11b), read as text (no
    PowerShell here): without FFmpeg it hands the tool the libmpv only for
    shinchiro's engine, whose libmpv has libx265 (the own engine's has
    none: it skips, saying why), and the tool's summary line goes through
    Format-CauseLine (a reason may name a file in the home folder)."""
    path = os.path.join(os.path.dirname(os.path.dirname(HERE)), "scripts", "local", "build-windows.ps1")
    with open(path, encoding="utf-8") as f:
        text = f.read()
    a, b = text.find("$vrName = 'VR flat view: speed'"), text.find("# --- 12. format test")
    step = text[a:b] if 0 <= a < b else ""
    gate = step.find("} elseif (-not $HaveFfmpeg -and $Engine -ne 'shinchiro') {\n    Skip $vrName ")
    route = step.find("$makeArg = @('--libmpv', $vrMpv)")
    expect("PC step: without FFmpeg, the own engine skips (saying why) before the libmpv route",
           0 <= gate < route and "has no HEVC encoder (libx265)" in step[gate:gate + 300], step)
    expect("PC step: its summary line goes through Format-CauseLine",
           "Format-CauseLine ([string](Get-Content $vrSummary | Select-Object -First 1))" in step, step)


def main():
    pc_step()
    work = tempfile.mkdtemp(prefix="vp-measure-vr-")
    try:
        # --- nothing measured ---------------------------------------------------
        bad = os.path.join(work, "ffmpeg-without-x265")
        with open(bad, "w") as f:
            f.write("#!/bin/sh\necho \"Unknown encoder 'libx265'\" >&2\nexit 1\n")
        os.chmod(bad, os.stat(bad).st_mode | stat.S_IXUSR)
        if os.name != "nt":
            rc, summary, log = run_tool(work, "--ffmpeg", bad)
            expect("no clip made: the run fails (exit code 1)", rc == 1, "exit %s\n%s" % (rc, log))
            expect("no clip made: the summary says NOT MEASURED, with FFmpeg's reason",
                   summary.startswith("NOT MEASURED: the 8K VR180")
                   and "Unknown encoder 'libx265'" in summary and summary.count("\n") == 1, summary)
            expect("no clip made: no half-made clip is kept",
                   not os.listdir(os.path.join(work, "clips")), os.listdir(os.path.join(work, "clips")))
        rc, summary, log = run_tool(work, "--ffmpeg", os.path.join(work, "no-such-ffmpeg"))
        expect("no FFmpeg there: the run fails (exit code 1), without a traceback",
               rc == 1 and "Traceback" not in log, "exit %s\n%s" % (rc, log))
        expect("no FFmpeg there: the summary says NOT MEASURED and names it",
               summary.startswith("NOT MEASURED") and "no-such-ffmpeg" in summary, summary)

        # --- no FFmpeg: the clip from a libmpv ------------------------------------
        notlib = os.path.join(work, "not-a-libmpv.dll")
        with open(notlib, "w") as f:
            f.write("not a library\n")
        rc, summary, log = run_tool(work, "--ffmpeg", os.path.join(work, "no-such-ffmpeg"), "--libmpv", notlib)
        expect("no FFmpeg, a libmpv that won't load: NOT MEASURED, naming the libmpv",
               rc == 1 and summary.startswith("NOT MEASURED") and "could not load" in summary
               and "not-a-libmpv.dll" in summary and "Traceback" not in log, "exit %s\n%s\n%s" % (rc, summary, log))
        expect("no FFmpeg, a libmpv that won't load: no half-made clip is kept",
               not os.listdir(os.path.join(work, "clips")), os.listdir(os.path.join(work, "clips")))
        if os.name != "nt":
            rc, summary, log = run_tool(work, "--ffmpeg", bad, "--libmpv", notlib)
            expect("an FFmpeg that is there is used, not the libmpv",
                   rc == 1 and "Unknown encoder 'libx265'" in summary and "not-a-libmpv" not in summary, summary)

        # --- only its own clip -------------------------------------------------
        other = os.path.join(work, "someone's video_180_LR.mp4")
        open(other, "wb").close()
        for extra in ([other], ["--clip", other], ["--file", other]):
            rc, summary, log = run_tool(work, "--ffmpeg", bad, *extra)
            expect("another file can't be given (%s)" % " ".join(extra[:-1] or ["as an argument"]),
                   rc == 2 and "unrecognized arguments" in log and summary == "", "exit %s\n%s" % (rc, log))

        spec = importlib.util.spec_from_file_location("measure_vr", TOOL)
        mv = importlib.util.module_from_spec(spec)
        sys.path.insert(0, HERE)
        spec.loader.exec_module(mv)
        real_libmpv(work, mv)
        real_measure = mv.measure
        clips = os.path.join(work, "clips")
        expect("the clip: its own name in --work, with the VR tags at its end",
               mv.clip_path(clips) == os.path.join(clips, "vrspeed_8k60_10s_180_LR.mp4"), mv.clip_path(clips))
        with open(mv.clip_path(clips), "wb") as f:
            f.write(b"made before")
        expect("a clip made by an earlier run is used again, FFmpeg not asked",
               mv.make_clip(os.path.join(work, "no-such-ffmpeg"), clips) == (mv.clip_path(clips), None))
        os.remove(mv.clip_path(clips))

        # --- the summary and the report --------------------------------------------
        measured = {
            "layout": "VR180 side by side", "decoder": "d3d11va-copy", "flat_view": True,
            "play": {"from": 1.0, "to": 9.0, "wall": 8.0, "drawn": 460, "frames": 480, "dropped": 3},
            "turns": {"mid": [400.0, 450.0, 420.0, 600.0, 410.0, 430.0, 440.0]},
            "turn_answers": {"mid": ["400.0", "450.0", "420.0", "600.0", "410.0", "430.0", "440.0", "timeout"]},
            "play_turns": {"wall": 6.0, "played": 6.0, "drawn": 240, "frames": 360, "dropped": 40},
            "problems": [], "exit_code": 0}

        def run_main(result):
            mv.make_clip = lambda ff, w, libmpv=None: (os.path.join(w, "clip_180_LR.mp4"), None)
            mv.measure = lambda app, clip: dict(result)
            out = os.path.join(work, "main-out")
            shutil.rmtree(out, ignore_errors=True)
            old_argv, old_out = sys.argv, sys.stdout
            sys.argv = ["measure_vr.py", "--app", "x", "--work", clips, "--out", out, "--label", "Windows (this PC)"]
            sys.stdout = open(os.devnull, "w")
            try:
                rc = mv.main()
            finally:
                sys.stdout.close()
                sys.argv, sys.stdout = old_argv, old_out
            with open(os.path.join(out, "summary.txt"), encoding="utf-8") as f:
                summary = f.read()
            with open(os.path.join(out, "vr-speed.md"), encoding="utf-8") as f:
                run_main.report = f.read()
            return rc, summary

        rc, summary = run_main(measured)
        expect("measured: the run passes", rc == 0, "exit %s\n%s" % (rc, summary))
        expect("summary: one line", summary.count("\n") == 1, summary)
        expect("summary: the layout found and the decoder",
               summary.startswith("8K VR180 side by side, 60 fps HEVC 10-bit: found VR180 side by side; "
                                  "decoder hardware (d3d11va-copy); "), summary)
        expect("summary: frames drawn a second of the clip's 60, and the dropped ones",
               "; 57.5 of 60 frames a second drawn, 3 of 480 dropped; " in summary, summary)
        expect("summary: a turn's middle and slowest, and the turn not measured",
               "; a turn, paused half a second after a key frame: 430 ms middle, 600 ms slowest of 7 "
               "(1 more not measured: timeout); " in summary, summary)
        expect("summary: turning while playing",
               summary.rstrip().endswith("; turning while playing: 40.0 frames a second drawn, 40 dropped"),
               summary)
        report = run_main.report
        expect("report: each number, and each turn",
               report.startswith("### The flat VR view's speed: Windows (this PC)")
               and "- Layout the app found: VR180 side by side" in report
               and "- Video decoder: hardware (d3d11va-copy)" in report
               and "57.5 frames a second drawn of the clip's 60; 3 of its 480 frames dropped" in report
               and "Each, in ms: 400.0, 450.0, 420.0, 600.0, 410.0, 430.0, 440.0, timeout." in report
               and "40.0 frames a second drawn; 40 frames dropped" in report, report)

        failed = dict(measured, play=None, play_turns=None, turns={"mid": []}, turn_answers={"mid": []},
                      layout=None, problems=["the flat VR view did not come on as the clip opened"],
                      log_tail=["the app's last line"])
        rc, summary = run_main(failed)
        expect("no flat view: the run fails, and says so",
               rc == 1 and summary.startswith("8K VR180 side by side, 60 fps HEVC 10-bit: the app could not "
                                              "play it in its flat view (the flat VR view did not come on")
               and "the app's last line" in run_main.report, "exit %s\n%s" % (rc, summary))

        # --- the app's run, with a stand-in app: nothing left open -------------------
        if os.name != "nt":
            # Short: a clip of 2 s, quick turns, short waits.
            mv.SECONDS, mv.PLAY_FROM, mv.PLAY_END_LEAD = 2, 0.3, 0.8
            mv.SPOTS = [("mid", 1.5, "half a second after a key frame")]
            mv.TURNS = mv.TURNS[:4]
            mv.PLAY_TURNS_FROM, mv.TURN_GAP, mv.SETTLE_QUIET = 0.5, 0.05, 0.1
            mv.QUIT_WAIT, mv.CONNECT_WAIT, mv.SEEK_WAIT = 1, 1, 1

            def stand_in(mode):
                pidfile = os.path.join(work, "pid-" + mode)
                app = os.path.join(work, "app-" + mode)
                with open(app, "w") as f:
                    f.write("#!" + sys.executable + "\n" + FAKE_APP % {"mode": mode, "pidfile": pidfile})
                os.chmod(app, 0o755)
                t0 = time.monotonic()
                r = real_measure(app, os.path.join(work, "clip_180_LR.mp4"))
                took = time.monotonic() - t0
                pid = None
                if os.path.exists(pidfile):
                    with open(pidfile) as f:
                        pid = int(f.read())
                return r, pid, took

            r, pid, took = stand_in("quits")
            expect("stand-in app: measured, with no problem",
                   not r["problems"] and r["layout"] == "VR180 side by side" and r["decoder"] == "videotoolbox"
                   and r["play"] and r["play"]["drawn"] > 0 and r["turns"]["mid"] == [123.4] * 4
                   and r["play_turns"] and r["exit_code"] == 0, r)
            expect("stand-in app: it quit when asked, and is gone", pid and gone(pid), pid)

            r, pid, took = stand_in("seek-never-ends")
            expect("a seek whose picture never comes: its turns not timed, but said",
                   r["turns"]["mid"] == [] and r["turn_answers"]["mid"] == ["the seek to 1.5 s never ended"]
                   and "not measured (the seek to 1.5 s never ended)" in mv.summary_line(r)
                   and pid and gone(pid), (pid, r))

            r, pid, took = stand_in("stays")
            expect("an app that won't quit: ended by its process id, and gone",
                   pid and gone(pid) and r["exit_code"] != 0
                   and "did not quit within 1 s of being asked (stopped)" in r["problems"], (pid, r))

            r, pid, took = stand_in("silent")
            expect("an app that never opens its connection: the run fails, and the app is gone",
                   pid and gone(pid) and any("could not connect" in p for p in r["problems"]), (pid, r))

            r, pid, took = stand_in("dies")
            expect("an app that exits at once: the run fails",
                   r["exit_code"] == 3 and any("exited" in p for p in r["problems"]), r)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
