#!/usr/bin/env python3
"""How hard does the computer work to play a big 4K video, and does it keep up?

Makes sample clips with FFmpeg, then plays each one in the app:
- 4K at 24 frames a second, in HEVC 10-bit (the usual 4K film format) and
  AV1, about 25 Mbit/s like a 4K download; each played twice, with the
  app's own decoder settings and with hardware decoding off
  (--mpv-option hwdec=no);
- the two heaviest videos for drawing: 4K at 60 frames a second in HEVC
  10-bit (40 Mbit/s), and 1080p at 120 frames a second in H.264
  (30 Mbit/s); at most 10 s each, played once, with the app's settings.
  On a machine with no graphics chip these dropped the most frames
  (Qt's extra drawing step, done by the processor there); they show
  whether a real graphics chip plays them smoothly.
For each run it reports which video decoder mpv used (its `hwdec-current`,
"software" when none), the processor time the app used (100% = one core
busy all the time), and the frames mpv dropped because they were late, out
of the clip's frames, beside its frame rate and the screen's refresh rate
(a 120 fps clip on a 60 Hz screen loses about half its frames in any
player).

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
and libx264 (and libsvtav1 or libaom-av1 for the AV1 clip; skipped without
either). A clip FFmpeg can't make is reported as not measured.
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

# The size and frame rate of the 4K film clips (each clip names its own).
W, H, FPS = 3840, 2160, 24
# A moving test pattern with a little film grain (about 25 Mbit/s in HEVC
# at 4K24, like a real 4K file), so the decoder has real work to do.
PATTERN = "testsrc2=size={w}x{h}:rate={fps}:duration={dur},noise=alls=6:allf=t"

RUNS = [("app settings", []), ("hardware decoding off", ["hwdec=no"])]

X265 = ["-c:v", "libx265", "-preset", "ultrafast", "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1",
        "-x265-params", "log-level=error"]

CLIPS = [
    dict(name="hevc10", label="4K HEVC 10-bit", ext="mp4", w=W, h=H, fps=FPS, runs=RUNS,
         video=X265 + ["-crf", "24"]),
    dict(name="av1", label="4K AV1", ext="mkv", w=W, h=H, fps=FPS, runs=RUNS,
         video=["-c:v", "libsvtav1", "-preset", "12", "-crf", "30", "-pix_fmt", "yuv420p"],
         alt_video=["-c:v", "libaom-av1", "-cpu-used", "8", "-row-mt", "1", "-crf", "34",
                    "-pix_fmt", "yuv420p", "-usage", "realtime"]),
    # The two that dropped the most frames where the processor draws every
    # picture (no graphics chip): the same recipes, cut to 10 s, as there.
    # Played once, with the app's settings: smooth playback is the question,
    # and that keeps the added time to under half a minute a run.
    dict(name="hevc10_4k60", label="4K 60 fps HEVC 10-bit", ext="mp4", w=W, h=H, fps=60,
         max_seconds=10, runs=RUNS[:1], video=X265 + ["-b:v", "40M"]),
    dict(name="h264_1080p120", label="1080p 120 fps H.264", ext="mp4", w=1920, h=1080, fps=120,
         max_seconds=10, runs=RUNS[:1],
         video=["-c:v", "libx264", "-preset", "veryfast", "-b:v", "30M", "-pix_fmt", "yuv420p"]),
]

# Making one clip takes under a minute on a recent computer; past this, give up on it.
FFMPEG_LIMIT = 900


def clip_seconds(clip, seconds):
    """How long this clip is: --seconds, but at most the clip's own limit."""
    return min(seconds, clip.get("max_seconds", seconds))


def clip_path(clip, work, seconds):
    # The 4K24 clips keep their file names, so clips made by an earlier run are reused.
    stem = f"{clip['name']}_4k" if clip["fps"] == FPS and clip["w"] == W else clip["name"]
    return os.path.join(work, f"{stem}_{seconds}s.{clip['ext']}")


def make_clip(ffmpeg, clip, work, seconds):
    path = clip_path(clip, work, seconds)
    if os.path.exists(path) and os.path.getsize(path) > 0:
        return path, None
    last_err = None
    for video in (clip["video"], clip.get("alt_video")):
        if not video:
            continue
        tmp = path + ".part." + clip["ext"]
        cmd = [ffmpeg, "-v", "error", "-y",
               "-f", "lavfi", "-i", PATTERN.format(w=clip["w"], h=clip["h"], fps=clip["fps"], dur=seconds),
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
    # VP_NO_SYSTEM_MEDIA_KEYS: the system's media keys and panel stay with
    # the person's own player (src/main.cpp).
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1",
               VP_SETTINGS_DIR=os.path.join(tmpdir, "settings"))
    log_path = os.path.join(tmpdir, "app.log")
    r = {"decoder": None, "played": 0.0, "dropped": None, "decoder_dropped": None,
         "display_fps": None, "exit_code": None, "wall": None, "cpu": None,
         "pixel_format": None, "problems": []}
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
                # The screen's refresh rate, as mpv knows it (not on every system).
                fps = ipc.get("display-fps")
                if isinstance(fps, (int, float)) and fps > 0:
                    r["display_fps"] = float(fps)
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


# --- The screen's refresh rate ------------------------------------------------
# mpv can't tell it here: the app draws through libmpv's render API
# (vo=libmpv), which gives mpv no display, so its display-fps stays unknown.
# This script asks the system for the main screen's rate itself, in a
# process of its own (--screen-hz), so that a system call that fails, or
# even crashes, leaves the rate "not known" and the measurement untouched.

def _screen_hz_windows():
    """The main screen's current rate (EnumDisplaySettingsW)."""
    import ctypes
    from ctypes import wintypes

    class DEVMODEW(ctypes.Structure):
        _fields_ = [("dmDeviceName", wintypes.WCHAR * 32), ("dmSpecVersion", wintypes.WORD),
                    ("dmDriverVersion", wintypes.WORD), ("dmSize", wintypes.WORD),
                    ("dmDriverExtra", wintypes.WORD), ("dmFields", wintypes.DWORD),
                    ("dmPositionX", wintypes.LONG), ("dmPositionY", wintypes.LONG),
                    ("dmDisplayOrientation", wintypes.DWORD), ("dmDisplayFixedOutput", wintypes.DWORD),
                    ("dmColor", ctypes.c_short), ("dmDuplex", ctypes.c_short),
                    ("dmYResolution", ctypes.c_short), ("dmTTOption", ctypes.c_short),
                    ("dmCollate", ctypes.c_short), ("dmFormName", wintypes.WCHAR * 32),
                    ("dmLogPixels", wintypes.WORD), ("dmBitsPerPel", wintypes.DWORD),
                    ("dmPelsWidth", wintypes.DWORD), ("dmPelsHeight", wintypes.DWORD),
                    ("dmDisplayFlags", wintypes.DWORD), ("dmDisplayFrequency", wintypes.DWORD),
                    ("dmICMMethod", wintypes.DWORD), ("dmICMIntent", wintypes.DWORD),
                    ("dmMediaType", wintypes.DWORD), ("dmDitherType", wintypes.DWORD),
                    ("dmReserved1", wintypes.DWORD), ("dmReserved2", wintypes.DWORD),
                    ("dmPanningWidth", wintypes.DWORD), ("dmPanningHeight", wintypes.DWORD)]

    dm = DEVMODEW()
    dm.dmSize = ctypes.sizeof(DEVMODEW)
    ENUM_CURRENT_SETTINGS = 0xFFFFFFFF   # (DWORD)-1
    user32 = ctypes.WinDLL("user32")
    user32.EnumDisplaySettingsW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(DEVMODEW)]
    user32.EnumDisplaySettingsW.restype = wintypes.BOOL
    if not user32.EnumDisplaySettingsW(None, ENUM_CURRENT_SETTINGS, ctypes.byref(dm)):
        return None
    # 0 and 1 mean "the hardware's default rate": not a number.
    return float(dm.dmDisplayFrequency) if dm.dmDisplayFrequency > 1 else None


def _screen_hz_mac():
    """The main screen's rate: NSScreen's maximumFramesPerSecond (macOS 12+;
    120 on a MacBook Pro's ProMotion screen), else CoreGraphics' mode rate
    (0 on some built-in screens), else system_profiler's "@ 60.00Hz"."""
    import ctypes
    import re
    try:
        ctypes.cdll.LoadLibrary("/System/Library/Frameworks/AppKit.framework/AppKit")
        objc = ctypes.cdll.LoadLibrary("/usr/lib/libobjc.A.dylib")
        objc.objc_getClass.restype = ctypes.c_void_p
        objc.objc_getClass.argtypes = [ctypes.c_char_p]
        objc.sel_registerName.restype = ctypes.c_void_p
        objc.sel_registerName.argtypes = [ctypes.c_char_p]
        send = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)(
            ("objc_msgSend", objc))
        send_long = ctypes.CFUNCTYPE(ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p)(
            ("objc_msgSend", objc))
        screen = send(objc.objc_getClass(b"NSScreen"), objc.sel_registerName(b"mainScreen"))
        if screen:
            fps = send_long(screen, objc.sel_registerName(b"maximumFramesPerSecond"))
            if fps > 1:
                return float(fps)
    except (OSError, AttributeError):
        pass
    try:
        cg = ctypes.cdll.LoadLibrary("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cg.CGMainDisplayID.restype = ctypes.c_uint32
        cg.CGDisplayCopyDisplayMode.restype = ctypes.c_void_p
        cg.CGDisplayCopyDisplayMode.argtypes = [ctypes.c_uint32]
        cg.CGDisplayModeGetRefreshRate.restype = ctypes.c_double
        cg.CGDisplayModeGetRefreshRate.argtypes = [ctypes.c_void_p]
        cg.CGDisplayModeRelease.argtypes = [ctypes.c_void_p]
        mode = cg.CGDisplayCopyDisplayMode(cg.CGMainDisplayID())
        if mode:
            hz = cg.CGDisplayModeGetRefreshRate(mode)
            cg.CGDisplayModeRelease(mode)
            if hz > 1:
                return float(hz)
    except (OSError, AttributeError):
        pass
    out = subprocess.run(["system_profiler", "SPDisplaysDataType"], capture_output=True,
                         text=True, timeout=30).stdout
    m = re.search(r"@\s*([0-9]+(?:\.[0-9]+)?)\s*Hz", out)
    return float(m.group(1)) if m else None


def _screen_hz_x11():
    """The rate of the current mode (marked *) of the first screen, by xrandr."""
    import re
    out = subprocess.run(["xrandr", "--current"], capture_output=True, text=True, timeout=10).stdout
    for line in out.splitlines():
        m = re.search(r"([0-9]+(?:\.[0-9]+)?)\*", line)
        if m and float(m.group(1)) > 1:
            return float(m.group(1))
    return None


def screen_hz_here():
    """The main screen's refresh rate, or None; may raise or crash (see screen_hz)."""
    if IS_WINDOWS:
        return _screen_hz_windows()
    if sys.platform == "darwin":
        return _screen_hz_mac()
    return _screen_hz_x11()


def screen_hz():
    """The main screen's refresh rate, asked in a process of its own: None when not known."""
    try:
        p = subprocess.run([sys.executable, "-I", os.path.abspath(__file__), "--screen-hz"],
                           capture_output=True, text=True, timeout=60)
        hz = float(p.stdout.strip()) if p.returncode == 0 and p.stdout.strip() else None
        return hz if hz and hz > 1 else None
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return None


def describe(decoder):
    if not decoder:
        return "not known"
    if decoder in ("no", "software"):
        return "software"
    if decoder.startswith("hardware"):
        return decoder
    return f"hardware ({decoder})"


def decoding_path(decoder):
    """Where the decoded pictures went: mpv's "-copy" decoders (d3d11va-copy,
    which the app uses on Windows with AMD or Intel graphics, vaapi-copy)
    copy each picture back from the graphics chip into memory, and the app
    sends it up again to draw it; the others hand it to the drawing
    directly (videotoolbox on a Mac, nvdec or d3d11va). The app's own log
    line says "hardware (d3d11va-copy)"."""
    d = describe(decoder)
    if d in ("not known", "software"):
        return d
    name = d[d.find("(") + 1:d.rfind(")")] if "(" in d else d
    if name.endswith("-copy"):
        return "hardware, each picture copied back to memory"
    return "hardware, straight to drawing"


def drops_text(r):
    """Dropped frames, out of the clip's frames: "3 of 600 (0.5%)"."""
    if r["dropped"] is None:
        return "?"
    if not r.get("frames"):
        return str(r["dropped"])
    return f"{r['dropped']} of {r['frames']} ({100.0 * r['dropped'] / r['frames']:.1f}%)"


def main():
    if sys.argv[1:] == ["--screen-hz"]:
        # The helper process of screen_hz(): prints the rate, or nothing.
        try:
            hz = screen_hz_here()
        except Exception:   # noqa: BLE001 (not known is an answer)
            hz = None
        if hz:
            print(f"{hz:.2f}")
        return 0
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--work", required=True, help="folder for the clips (kept, reused)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--seconds", type=int, default=20)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--only", default="",
                    help="clip names, comma-separated (" + ", ".join(c["name"] for c in CLIPS) + ")")
    ap.add_argument("--label", default=platform.system())
    args = ap.parse_args()
    # A Windows console can't print every character of the app's log.
    sys.stdout.reconfigure(errors="replace")

    os.makedirs(args.work, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)
    only = {s for s in args.only.split(",") if s}
    cores = os.cpu_count() or 1
    # mpv's own display-fps is used where it has one; else the system's.
    system_hz = screen_hz()
    print(f"Screen refresh: {f'{system_hz:.2f} Hz' if system_hz else 'not known'} (main screen)")
    rows, failed, skipped = [], False, []
    for clip in CLIPS:
        if only and clip["name"] not in only:
            continue
        seconds = clip_seconds(clip, args.seconds)
        print(f"{clip['label']} ({clip['w']}x{clip['h']}, {clip['fps']} fps), {seconds} s:")
        path, err = make_clip(args.ffmpeg, clip, args.work, seconds)
        if not path:
            skipped.append(f"{clip['label']}: FFmpeg could not make it ({err})")
            print(f"  skipped: {err}")
            continue
        for run_label, opts in clip["runs"]:
            r = play(args.app, path, opts, seconds)
            r.update(clip=clip["label"], run=run_label, seconds=seconds, fps=clip["fps"],
                     size=f"{clip['w']}x{clip['h']}", frames=clip["fps"] * seconds)
            if not r.get("display_fps") and system_hz:
                r["display_fps"] = system_hz
            r["path"] = decoding_path(r["decoder"])
            r["cpu_percent"] = (100.0 * r["cpu"] / r["wall"]) if r["cpu"] is not None and r["wall"] else None
            # The position is read every half second or so, so the last
            # reading can be up to about a second before the clip's end.
            ok = r["exit_code"] == 0 and not r["problems"] \
                and r["played"] >= min(seconds * 0.9, seconds - 1.5)
            if not ok and r["exit_code"] == 0 and not r["problems"]:
                r["problems"].append(f"played {r['played']:.1f} of {seconds} s")
            r["passed"] = ok
            failed |= not ok
            rows.append(r)
            print("  {:<22} decoder: {:<28} processor: {:>5}  dropped frames: {}  {}".format(
                run_label + ":", describe(r["decoder"]),
                f"{r['cpu_percent']:.0f}%" if r["cpu_percent"] is not None else "?",
                drops_text(r), "; ".join(r["problems"])))
            for ln in r.get("log_tail", []):
                print("    | " + ln)

    screens = sorted({round(r["display_fps"]) for r in rows if r.get("display_fps")})
    screen = (" and ".join(f"{s} Hz" for s in screens) + " (the main screen)") if screens \
        else "not known (neither the player nor the system could tell)"
    lines = [f"### 4K decoding and heavy video: {args.label}", "",
             f"{cores} processor cores; 100% = one core busy all the time. "
             f"Screen refresh: {screen}.", "",
             "| Clip | Size | Frames a second | Length | Run | Video decoder | Decoding path "
             "| Processor | Dropped frames | Result |",
             "|---|---|---|---|---|---|---|---|---|---|"]
    for r in rows:
        lines.append("| {} | {} | {} | {} s | {} | {} | {} | {} | {} | {} |".format(
            r["clip"], r["size"], r["fps"], r["seconds"], r["run"], describe(r["decoder"]), r["path"],
            f"{r['cpu_percent']:.0f}% ({r['cpu']:.1f} s in {r['wall']:.1f} s)" if r["cpu_percent"] is not None else "?",
            drops_text(r),
            "✅ played to the end" if r["passed"] else "❌ " + "; ".join(r["problems"])))
    lines += ["", "Dropped frames are the pictures the player skipped because they were late, "
              "out of the clip's pictures (frames a second x length)."]
    # A clip with more pictures a second than the screen shows loses the
    # difference in any player: say so beside it, so its drops read right.
    for r in rows:
        if r.get("display_fps") and r["fps"] > r["display_fps"] + 1:
            unavoidable = round((r["fps"] - r["display_fps"]) * r["seconds"])
            lines.append(f"{r['clip']} ({r['run']}): {r['fps']} frames a second on a "
                         f"{round(r['display_fps'])} Hz screen, so about {unavoidable} of its "
                         f"{r['frames']} frames can't be shown in any player; only drops beyond "
                         "that are the app's.")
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
        elif len(mine) == 1 and mine[0]["cpu_percent"] is not None:
            # The heavy clips, played once: their drops out of their frames,
            # and the screen's refresh rate when the clip has more frames.
            r = mine[0]
            screen = f" on a {round(r['display_fps'])} Hz screen" \
                if r.get("display_fps") and r["fps"] > r["display_fps"] + 1 else ""
            parts.append(f"{clip['label']}: {describe(r['decoder'])} {r['cpu_percent']:.0f}% CPU, "
                         f"{r['dropped'] if r['dropped'] is not None else '?'} of {r['frames']} "
                         f"frames dropped{screen}")
    if rows:
        # A clip FFmpeg couldn't make (the AV1 one, without an AV1 encoder)
        # is named beside the ones measured.
        parts += [f"{s.split(': ', 1)[0]}: not measured" for s in skipped]
        summary = "; ".join(parts)
    else:
        # Nothing was played, so nothing was checked: never a pass.
        failed = True
        why = "; ".join(skipped) or "no clip was chosen"
        summary = (f"NOT MEASURED: no clip could be made, so the app played nothing ({why}). "
                   "Needs an FFmpeg with libx265 and libx264 (and libsvtav1 or libaom-av1 for AV1)")
    with open(os.path.join(args.out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(summary + "\n")
    print(summary)
    # Reported, not judged: only a clip the app couldn't play, or nothing
    # measured at all, fails the run. A clip FFmpeg couldn't make, beside
    # one that was measured, is reported as not measured.
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
