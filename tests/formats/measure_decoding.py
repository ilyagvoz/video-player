#!/usr/bin/env python3
"""How hard does the computer work to play a big 4K video?

Makes 4K sample clips with FFmpeg (HEVC 10-bit, the usual 4K film format,
and AV1; about 25 Mbit/s, like a 4K download), then plays each one in the
app twice: with the app's own decoder settings, and with hardware decoding
off (--mpv-option hwdec=no). For each run it reports which video decoder
mpv used (its `hwdec-current`, "software" when none), the processor time
the app used (100% = one core busy all the time), and the frames mpv
dropped because they were late.

On a computer whose graphics chip decodes the format, the first run should
name a hardware decoder and use far less processor time than the second.
A clip that the app can't play to the end, or that is still playing at its
limit (3 x its length + 60 s; the app is then stopped), fails the run (exit
code 1). The numbers themselves are reported, not judged. A clip that
FFmpeg can't make is reported as not measured; when no clip at all could be
made, nothing was measured, and that fails the run too (exit code 1, and a
summary line that starts with "NOT MEASURED"), so a check that measured
nothing never reads as passed.

The owner's local checks run it (scripts/local/build-macos.sh,
scripts/local/build-windows.ps1). By hand:

    python3 tests/formats/measure_decoding.py --app PATH/TO/VideoPlayer \\
        --work build/decoding-clips --out dist/decoding [--seconds 20]

Writes decoding.md and decoding.json to --out. Needs FFmpeg with libx265
(and libsvtav1 or libaom-av1 for the AV1 clip; skipped without either).
"""

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from play_clips import IS_WINDOWS, IpcError, connect_ipc  # noqa: E402

if not IS_WINDOWS:
    import resource

W, H, FPS = 3840, 2160, 24
# A moving test pattern with a little film grain: about 25 Mbit/s in HEVC,
# like a real 4K file, so the decoder has real work to do.
PATTERN = f"testsrc2=size={W}x{H}:rate={FPS}:duration={{dur}},noise=alls=6:allf=t"

CLIPS = [
    dict(name="hevc10", label="4K HEVC 10-bit", ext="mp4",
         video=["-c:v", "libx265", "-preset", "ultrafast", "-crf", "24",
                "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1", "-x265-params", "log-level=error"]),
    dict(name="av1", label="4K AV1", ext="mkv",
         video=["-c:v", "libsvtav1", "-preset", "12", "-crf", "30", "-pix_fmt", "yuv420p"],
         alt_video=["-c:v", "libaom-av1", "-cpu-used", "8", "-row-mt", "1", "-crf", "34",
                    "-pix_fmt", "yuv420p", "-usage", "realtime"]),
]

# Making one clip takes under a minute on a recent computer; past this, give up on it.
FFMPEG_LIMIT = 900

RUNS = [("app settings", []), ("hardware decoding off", ["hwdec=no"])]


def make_clip(ffmpeg, clip, work, seconds):
    path = os.path.join(work, f"{clip['name']}_4k_{seconds}s.{clip['ext']}")
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return path, None
    last_err = None
    for video in (clip["video"], clip.get("alt_video")):
        if not video:
            continue
        tmp = path + ".part." + clip["ext"]
        cmd = [ffmpeg, "-v", "error", "-y",
               "-f", "lavfi", "-i", PATTERN.format(dur=seconds),
               "-f", "lavfi", "-i", f"sine=frequency=440:sample_rate=48000:duration={seconds}",
               *video, "-c:a", "aac", "-b:a", "96k", tmp]
        t0 = time.monotonic()
        try:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=FFMPEG_LIMIT)
        except subprocess.TimeoutExpired:
            last_err = f"FFmpeg took over {FFMPEG_LIMIT} s"
            if os.path.exists(tmp):
                os.remove(tmp)
            continue
        except OSError as e:   # no FFmpeg there at all
            return None, f"could not run {ffmpeg}: {e.strerror or e}"
        if p.returncode == 0:
            os.replace(tmp, path)
            print(f"  made {os.path.basename(path)} in {time.monotonic() - t0:.0f} s")
            return path, None
        last_err = (p.stderr.strip().splitlines() or ["ffmpeg failed"])[-1]
        if os.path.exists(tmp):
            os.remove(tmp)
    return None, last_err


def cpu_seconds_windows(proc):
    """Processor time (kernel + user) of a finished child, or None.

    Uses Popen's own process handle (CPython keeps it open until the Popen
    object goes away, so the times are still there after wait()); else opens
    one from the PID. Never raises: a missing number shows as "?"."""
    try:
        import ctypes
        from ctypes import wintypes
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.OpenProcess.restype = wintypes.HANDLE
        k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
        k32.CloseHandle.argtypes = [wintypes.HANDLE]
        handle, opened = getattr(proc, "_handle", None), False
        if handle is None:
            PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
            handle = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, proc.pid)
            opened = bool(handle)
            if not handle:
                return None
        try:
            ft = [wintypes.FILETIME() for _ in range(4)]
            if not k32.GetProcessTimes(wintypes.HANDLE(int(handle)), *[ctypes.byref(f) for f in ft]):
                return None
        finally:
            if opened:
                k32.CloseHandle(handle)

        def secs(f):
            return ((f.dwHighDateTime << 32) | f.dwLowDateTime) / 1e7
        return secs(ft[2]) + secs(ft[3])   # kernel + user
    except Exception:   # noqa: BLE001 (a report without this number is still a report)
        return None


def play(app, clip_path, extra_opts, seconds):
    """Plays one clip; returns a dict of what was measured."""
    tmpdir = tempfile.mkdtemp(prefix="vp-dec-")
    ipc_path = (r"\\.\pipe\vp-dec-" + os.path.basename(tmpdir)) if IS_WINDOWS \
        else os.path.join(tmpdir, "ipc.sock")
    cmd = [app, "--exit-on-end", "--mpv-option", "ao=null",
           "--mpv-option", f"input-ipc-server={ipc_path}"]
    for o in extra_opts:
        cmd += ["--mpv-option", o]
    cmd.append(clip_path)
    # VP_SETTINGS_DIR: settings of its own, fresh for each run (no decoder
    # failure remembered from the run before), never the person's own.
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1",
               VP_SETTINGS_DIR=os.path.join(tmpdir, "settings"))
    log_path = os.path.join(tmpdir, "app.log")
    r = {"decoder": None, "played": 0.0, "dropped": None, "decoder_dropped": None,
         "exit_code": None, "wall": None, "cpu": None, "pixel_format": None, "problems": []}
    limit = seconds * 3 + 60
    with open(log_path, "wb") as log:
        before = None if IS_WINDOWS else resource.getrusage(resource.RUSAGE_CHILDREN)
        t0 = time.monotonic()
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env)
        # Every run ends by `limit`, whatever the app or its player does: a
        # watchdog kills the app then. That also ends a read from the player
        # that never returns (a Windows named pipe has no read timeout).
        killed = threading.Event()

        def watchdog():
            if proc.poll() is None:
                killed.set()
                proc.kill()
        timer = threading.Timer(limit, watchdog)
        timer.daemon = True
        timer.start()
        ipc = None
        ipc_error = None
        try:
            ipc = connect_ipc(ipc_path, proc, t0 + 30)
            while proc.poll() is None and time.monotonic() - t0 < limit:
                pos = ipc.get("time-pos")
                if isinstance(pos, (int, float)):
                    r["played"] = max(r["played"], float(pos))
                hw = ipc.get("hwdec-current")
                if isinstance(hw, str) and hw:
                    r["decoder"] = hw
                for key, prop in (("dropped", "frame-drop-count"),
                                  ("decoder_dropped", "decoder-frame-drop-count")):
                    v = ipc.get(prop)
                    if isinstance(v, int):
                        r[key] = v
                vp = ipc.get("video-params")
                if isinstance(vp, dict) and vp.get("pixelformat"):
                    r["pixel_format"] = vp.get("hw-pixelformat") or vp.get("pixelformat")
                time.sleep(0.5)
        except IpcError as e:
            ipc_error = str(e)
        finally:
            if ipc:
                ipc.close()
        # The player's connection can end a moment before the app exits at
        # the clip's end (a broken pipe): wait for the exit, up to the limit,
        # and count the connection's end as a problem only if the app then
        # fails or doesn't exit. Too short a play is caught below either way.
        try:
            proc.wait(timeout=max(1.0, limit - (time.monotonic() - t0)))
        except subprocess.TimeoutExpired:
            killed.set()
            proc.kill()
        timer.cancel()
        proc.wait()   # killed: returns at once
        if killed.is_set():
            r["problems"].append(f"did not finish within {limit} s (stopped)")
        elif ipc_error and proc.returncode != 0:
            r["problems"].append(f"lost the player: {ipc_error}")
        if IS_WINDOWS:
            r["cpu"] = cpu_seconds_windows(proc)
        else:
            # The app is this script's only child while it runs (the clips
            # are made before), so the children's total grows by its use.
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
            r["cpu"] = (after.ru_utime + after.ru_stime) - (before.ru_utime + before.ru_stime)
        r["wall"] = time.monotonic() - t0
        r["exit_code"] = proc.returncode
    with open(log_path, "r", errors="replace") as f:
        text = f.read()
    # The app's own line (src/player/MpvPlayer.cpp) names the decoder too,
    # also when the run ended before the player could be asked.
    said = [ln.split("video decoder:", 1)[1].strip() for ln in text.splitlines()
            if "[player] video decoder:" in ln]
    r["app_said"] = said
    if r["decoder"] is None and said:
        r["decoder"] = said[-1]
    if r["exit_code"] != 0:
        r["problems"].append(f"the app exited with code {r['exit_code']}")
        r["log_tail"] = text.splitlines()[-15:]
    shutil.rmtree(tmpdir, ignore_errors=True)
    return r


def describe(decoder):
    if not decoder:
        return "not known"
    if decoder in ("no", "software"):
        return "software"
    if decoder.startswith("hardware"):
        return decoder
    return f"hardware ({decoder})"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--work", required=True, help="folder for the clips (kept, reused)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--only", default="", help="clip names, comma-separated (hevc10, av1)")
    ap.add_argument("--label", default=platform.system())
    args = ap.parse_args()
    # A Windows console can't print every character of the app's log.
    sys.stdout.reconfigure(errors="replace")

    os.makedirs(args.work, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)
    only = {s for s in args.only.split(",") if s}
    cores = os.cpu_count() or 1
    rows, failed, skipped = [], False, []
    for clip in CLIPS:
        if only and clip["name"] not in only:
            continue
        print(f"{clip['label']}, {args.seconds} s:")
        path, err = make_clip(args.ffmpeg, clip, args.work, args.seconds)
        if not path:
            skipped.append(f"{clip['label']}: FFmpeg could not make it ({err})")
            print(f"  skipped: {err}")
            continue
        for run_label, opts in RUNS:
            r = play(args.app, path, opts, args.seconds)
            r.update(clip=clip["label"], run=run_label, seconds=args.seconds)
            r["cpu_percent"] = (100.0 * r["cpu"] / r["wall"]) if r["cpu"] is not None and r["wall"] else None
            # The position is read every half second or so, so the last
            # reading can be up to about a second before the clip's end.
            ok = r["exit_code"] == 0 and not r["problems"] \
                and r["played"] >= min(args.seconds * 0.9, args.seconds - 1.5)
            if not ok and r["exit_code"] == 0 and not r["problems"]:
                r["problems"].append(f"played {r['played']:.1f} of {args.seconds} s")
            r["passed"] = ok
            failed |= not ok
            rows.append(r)
            print("  {:<22} decoder: {:<28} processor: {:>5}  dropped frames: {}  {}".format(
                run_label + ":", describe(r["decoder"]),
                f"{r['cpu_percent']:.0f}%" if r["cpu_percent"] is not None else "?",
                r["dropped"] if r["dropped"] is not None else "?",
                "; ".join(r["problems"])))
            for ln in r.get("log_tail", []):
                print("    | " + ln)

    lines = [f"### 4K decoding: {args.label}", "",
             f"{cores} processor cores; 100% = one core busy all the time. "
             f"Each clip {args.seconds} s, {W}x{H}, {FPS} frames a second.", "",
             "| Clip | Run | Video decoder | Processor | Dropped frames | Result |",
             "|---|---|---|---|---|---|"]
    for r in rows:
        lines.append("| {} | {} | {} | {} | {} | {} |".format(
            r["clip"], r["run"], describe(r["decoder"]),
            f"{r['cpu_percent']:.0f}% ({r['cpu']:.1f} s in {r['wall']:.1f} s)" if r["cpu_percent"] is not None else "?",
            r["dropped"] if r["dropped"] is not None else "?",
            "✅ played to the end" if r["passed"] else "❌ " + "; ".join(r["problems"])))
    if skipped:
        lines += ["", "Not measured:", ""] + [f"- {s}" for s in skipped]
    with open(os.path.join(args.out, "decoding.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(args.out, "decoding.json"), "w", encoding="utf-8") as f:
        json.dump({"label": args.label, "cores": cores, "runs": rows, "skipped": skipped}, f, indent=1)

    # One line for the local check's summary.
    parts = []
    for clip in CLIPS:
        mine = [r for r in rows if r["clip"] == clip["label"]]
        if any(not r["passed"] for r in mine):
            parts.append(f"{clip['label']}: the app could not play it to the end")
        elif len(mine) == 2 and all(r["cpu_percent"] is not None for r in mine):
            parts.append(f"{clip['label']}: {describe(mine[0]['decoder'])} {mine[0]['cpu_percent']:.0f}% CPU, "
                         f"{mine[0]['dropped']} dropped (software {mine[1]['cpu_percent']:.0f}%, "
                         f"{mine[1]['dropped']} dropped)")
    if rows:
        # A clip FFmpeg couldn't make (the AV1 one, without an AV1 encoder)
        # is named beside the ones measured.
        parts += [f"{s.split(': ', 1)[0]}: not measured" for s in skipped]
        summary = "; ".join(parts)
    else:
        # Nothing was played, so nothing was checked: never a pass.
        failed = True
        why = "; ".join(skipped) or "no clip was chosen"
        summary = (f"NOT MEASURED: no 4K clip could be made, so the app played nothing ({why}). "
                   "Needs an FFmpeg with libx265 (and libsvtav1 or libaom-av1 for AV1)")
    with open(os.path.join(args.out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(summary + "\n")
    print(summary)
    # Reported, not judged: only a clip the app couldn't play, or nothing
    # measured at all, fails the run. A clip FFmpeg couldn't make, beside
    # one that was measured, is reported as not measured.
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
