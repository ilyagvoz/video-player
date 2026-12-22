#!/usr/bin/env python3
"""Is the flat VR view sharper than it was, and does it still keep up?

Where the graphics chip draws the flat VR view (docs/vr.md, "On the graphics
chip"), it is drawn at the window's size. Before, it was drawn at the file's
own size and mpv scaled it. This shows three views in turn, in one window as
large as the screen, and compares them:

- before: vr_view_before.glsl, beside this script;
- now: the app's own;
- lighter: the app's own with one line of src/player/VrShader.cpp changed
  (LIGHTER, below), for a graphics chip that can't keep up with it.

1. Sharpness: a still 8K VR180 chart of stripes, 45, 60, 75 and 90 % as fine
   as the file can hold. Counted in the window's own picture: how much of
   each one's contrast is left, and how much is there that isn't in the
   chart. PASS: of the finest stripes that the window's pixels can show, at
   least 4 points more is left than before; of the others, at most 5 points
   less (the lighter view: 8); and, on average, at most 3 points more isn't
   in the chart.
2. Speed: measure_vr.py's 8K clip, 60 frames a second, 3 s of it with each
   view, three times in turn. PASS: at most 1 % of the frames lost, or at
   most 1 % more than before. Where the view before loses over 3 % too, as on
   a slow display or with a slow decoder, that shows nothing about the view:
   not checked, unless the view now loses none.

One run answers for both the view now and the lighter one. The last line is
the verdict on the view now: PASS (exit code 0), "FAIL: <why>" or "NOT
CHECKED: <why>" (both 1). If it lost frames, that line says whether the
lighter one passes, and the exact change that makes it the app's own. Not
checked is also a computer where the app draws the view with FFmpeg's filter
instead.

It takes about 2 minutes, with a window open and no sound; the first time a
few minutes more, to make the clip (kept in --work; the local builds have
made it in build/vr-clips). Both clips are the project's own: this script has
no way to be given another file. The app runs as in measure_vr.py, with
settings of its own, and is quit at the end, or ended by its own process id
if it doesn't quit. No other player is touched.

A tool for the PC and the Mac, not run on CI, whose software graphics never
use the shader. Needs Pillow (the local builds' deps/venv has it), and for
the clip FFmpeg with libx265 or --libmpv, as measure_vr.py does:

    python3 tests/formats/compare_vr_view.py --app PATH/TO/VideoPlayer \\
        [--work build/vr-clips] [--libmpv PATH/TO/libmpv-2.dll]
"""
import argparse
import math
import os
import shutil
import struct
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import measure_vr as vr  # noqa: E402
from play_clips import IpcError, wait_for_grab  # noqa: E402

BEFORE = os.path.join(HERE, "vr_view_before.glsl")
BEFORE_SIZE = "vr_width=3108,vr_height=1748"   # what the player gave it for an eye of 4096 x 4096
LIGHTER_FILE = "src/player/VrShader.cpp"
LIGHTER = ("#define VR_REACH 3", "#define VR_REACH 2")

EYE = 4096                    # the chart's eye, across and down
SHARES = (.45, .6, .75, .9)   # of the finest stripes an eye can hold
HIGH = 70                     # the stripes' height above and below GREY, of 16 to 235
GREY = 126
ACROSS = math.tan(math.radians(50))   # half the view's width, 1 ahead (vrview::kAcrossDegrees)
SPEED_FROM, SPEED_FOR = 1.0, 3.0
SETTINGS = "[window]\nversion=1\nx=100\ny=100\nwidth=960\nheight=540\nmaximized=true\n"


class NotChecked(Exception):
    """This computer, or this script, can't show it."""


# ------------------------------------------------------------- the chart --

def patches():
    """(degrees right, degrees up, share, whether its stripes lie level)."""
    return [((i - 1.5) * 5, up, share, level)
            for up, level in ((3, False), (-3, True)) for i, share in enumerate(SHARES)]


def make_chart(path):
    """Two frames a minute apart, uncompressed in Matroska (no encoder
    needed; a kind of file whose name the app goes by): grey, with a square
    4 degrees wide for each patch, the same for both eyes."""
    def at(degrees):
        return int(EYE / 2 + degrees * EYE / 180)

    rows = {}
    for right, up, share, level in patches():
        for y in range(at(-up - 2), at(-up + 2)):
            row = rows.setdefault(y, bytearray([GREY]) * EYE)
            for x in range(at(right - 2), at(right + 2)):
                row[x] = round(GREY + HIGH * math.sin(math.pi * share * (y if level else x)))
    plain = bytes([GREY]) * (2 * EYE)
    frame = b"".join(bytes(rows[y]) * 2 if y in rows else plain for y in range(EYE)) \
        + bytes([128]) * (EYE * EYE)   # both colour planes, a quarter each

    def box(name, *parts):
        size = sum(len(p) for p in parts)
        return b"".join((bytes.fromhex(name), (size | 1 << 56).to_bytes(8, "big")) + parts)

    def number(name, n):
        return box(name, n.to_bytes(max(1, (n.bit_length() + 7) // 8), "big"))

    head = box("1A45DFA3", number("4286", 1), number("42F7", 1), number("42F2", 4), number("42F3", 8),
               box("4282", b"matroska"), number("4287", 4), number("4285", 2))
    info = box("1549A966", number("2AD7B1", 1000000), box("4489", struct.pack(">d", 120000.0)),
               box("4D80", b"vr chart"), box("5741", b"vr chart"))
    colour = box("55B0", number("55B1", 1), number("55B9", 1), number("55BA", 1), number("55BB", 1))
    video = box("E0", number("B0", 2 * EYE), number("BA", EYE), box("2EB524", b"I420"), colour)
    tracks = box("1654AE6B", box("AE", number("D7", 1), number("73C5", 1), number("83", 1),
                                 box("86", b"V_UNCOMPRESSED"), number("23E383", 60 * 10 ** 9), video))
    clusters = [box("1F43B675", number("E7", ms), box("A3", b"\x81\x00\x00\x80", frame)) for ms in (0, 60000)]
    with open(path, "wb") as f:
        f.write(head + box("18538067", info, tracks, *clusters))


def solve(rows, values):
    """Least squares, by the normal equations."""
    n = len(rows[0])
    m = [[sum(r[i] * r[j] for r in rows) for j in range(n)] + [sum(r[i] * v for r, v in zip(rows, values))]
         for i in range(n)]
    for i in range(n):
        p = max(range(i, n), key=lambda k: abs(m[k][i]))
        m[i], m[p] = m[p], m[i]
        for k in range(n):
            if k != i:
                q = m[k][i] / m[i][i]
                m[k] = [a - q * b for a, b in zip(m[k], m[i])]
    return [m[i][n] / m[i][i] for i in range(n)]


def read_chart(grey, W, H):
    """For each share: the contrast left, and what isn't in the chart, in
    percent of the chart's contrast; None for stripes finer than the window's
    pixels. `grey(x, y)`: the picture's brightness there, 0 to 255."""
    w = min(W, H * 16 / 9)   # the view: 16:9, in the middle of the window
    f = w / 2 / ACROSS       # pixels to a radian, in its middle
    left, false = {}, {}
    for right, up, share, level in patches():
        if share * EYE / 2 / math.pi > .95 * f / 2:   # stripes to a radian, against half its pixels
            left[share] = false[share] = None
            continue
        cx, cy = W / 2 + f * math.tan(math.radians(right)), H / 2 - f * math.tan(math.radians(up))
        r = min(int(f * math.radians(1.5)), 45)
        rows, values = [], []
        for y in range(int(cy) - r, int(cy) + r):
            for x in range(int(cx) - r, int(cx) + r):
                px, py = (x + .5 - W / 2) / f, (H / 2 - y - .5) / f
                lon, lat = math.atan(px), math.asin(py / math.sqrt(px * px + py * py + 1))
                a = math.pi * share * (EYE * (.5 - lat / math.pi if level else .5 + lon / math.pi) - .5)
                rows.append((1, math.sin(a), math.cos(a)))
                values.append(grey(x, y))
        c = solve(rows, values)
        full = HIGH * 255 / 219
        rest = [v - sum(a * b for a, b in zip(c, q)) for v, q in zip(values, rows)]
        left.setdefault(share, []).append(100 * math.hypot(c[1], c[2]) / full)
        false.setdefault(share, []).append(100 * math.sqrt(2 * sum(q * q for q in rest) / len(rest)) / full)
    return tuple({s: v and sum(v) / len(v) for s, v in d.items()} for d in (left, false))


# ----------------------------------------------------------- the verdicts --

def judge_sharpness(before, view, less=5):
    """What is wrong with `view`; each (left, false) of read_chart()."""
    (b, bf), (n, nf) = before, view
    seen = [s for s in SHARES if b[s] is not None]
    if not seen:
        raise NotChecked("the window is too small to show the file's fine detail")
    if b[seen[0]] < 40:   # about 60 in a window 1920 wide, more in a larger one
        raise NotChecked(f"the view before does not show the chart as it did (stripes at {100 * seen[0]:.0f} % "
                         f"keep {b[seen[0]]:.0f} %)")
    why = []
    if n[seen[-1]] < b[seen[-1]] + 4:
        why.append(f"the finest stripes keep {n[seen[-1]]:.0f} %, before {b[seen[-1]]:.0f} %")
    why += [f"stripes at {100 * s:.0f} % keep {n[s]:.0f} %, before {b[s]:.0f} %"
            for s in seen[:-1] if n[s] < b[s] - less]
    extra, had = (sum(d[s] for s in seen) / len(seen) for d in (nf, bf))
    if extra > had + 3:
        why.append(f"{extra:.0f} % isn't in the chart, before {had:.0f} %")
    return why


def judge_speed(lost, lighter_faults=None):
    """What is wrong with the view now. `lost`: percent of the frames, by
    view; `lighter_faults`: judge_sharpness() of the lighter one, or None if
    that wasn't looked at."""
    def slow(view):
        return lost[view] > 1 and lost[view] > lost["before"] + 1

    if lost["now"] <= 1:
        return []
    if lost["before"] > 3:
        raise NotChecked(f"the view before loses {lost['before']:.0f} % of the frames here too, "
                         f"the view now {lost['now']:.0f} %")
    if not slow("now"):
        return []
    why = f"{lost['now']:.1f} % of the frames lost, before {lost['before']:.1f} %"
    if "lighter" not in lost:
        return [why]
    if slow("lighter"):
        return [why + f"; the lighter view loses {lost['lighter']:.1f} %, too many as well"]
    if lighter_faults:
        return [why + "; the lighter view keeps up, but is not sharp enough: " + ", ".join(lighter_faults)]
    return [why + f"; the lighter view passes ({lost['lighter']:.1f} % lost"
            + (", its sharpness not looked at" if lighter_faults is None else "")
            + f"): to take it, in {LIGHTER_FILE} change '{LIGHTER[0]}' to '{LIGHTER[1]}'"]


# ------------------------------------------------------------ in the app --

def open_app(app, clip):
    """The app on `clip`, its window as large as the screen, once the graphics
    chip draws its flat view."""
    run = vr.Run(app, clip, SETTINGS)
    try:
        run.connect()
        end = time.monotonic() + 60
        while time.monotonic() < end and run.proc.poll() is None:
            # Its options are there before the file is; a picture, after.
            if "vr_projection" in (run.get("glsl-shader-opts") or {}) and run.get("time-pos") is not None \
                    and run.frames_drawn():
                return run
            if any(isinstance(v, dict) and v.get("label") == "vr" for v in run.get("vf") or []):
                raise NotChecked("the app draws the view with FFmpeg's filter on this computer, not the graphics chip")
            time.sleep(.1)
        raise NotChecked("the flat view did not come on")
    except BaseException:
        run.end()
        raise


class Views:
    """The app's own view, and the others put in its place."""

    def __init__(self, run, box):
        self.run = run
        files = run.get("glsl-shaders")
        opts = run.get("glsl-shader-opts")
        if "vr_width" in opts:
            raise NotChecked("this app still draws the view at the file's own size")
        own = ",".join(f"{k}={v}" for k, v in opts.items())

        def file(name, text):
            path = os.path.join(box, name + ".glsl")
            with open(path, "w", encoding="utf-8", newline="\n") as f:   # as the player writes its own
                f.write(text)
            return [path]

        with open(BEFORE, encoding="utf-8") as f:
            self.views = {"before": (file("before", f.read()), own + "," + BEFORE_SIZE), "now": (files, own)}
        with open(files[0], encoding="utf-8") as f:
            text = f.read()
        if LIGHTER[0] in text:   # else the app's own is the lighter one already
            self.views["lighter"] = (file("lighter", text.replace(*LIGHTER)), own)

    def show(self, view):
        files, opts = self.views[view]
        self.run.ipc.command("set_property", "file-local-options/glsl-shader-opts", opts)
        self.run.ipc.command("set_property", "file-local-options/glsl-shaders", files)
        got = self.run.get("glsl-shaders"), self.run.get("glsl-shader-opts") or {}
        if got[0] != files or ("vr_width" in got[1]) != (view == "before"):
            raise NotChecked(f"mpv did not take the view {view}")


def sharpness(app, box):
    """What is wrong with the view now, and with the lighter one."""
    from PIL import Image
    chart = os.path.join(box, "chart_180_LR.mkv")   # the tags end the name, as VR players read them
    make_chart(chart)
    run = open_app(app, chart)
    got = {}
    try:
        run.ipc.command("set_property", "pause", True)
        views = Views(run, box)
        for view in views.views:
            views.show(view)
            time.sleep(1)
            vr.settle(run)
            png = os.path.join(box, view + ".png")
            run.ipc.command("script-message", "vp-test-grab", png)
            if wait_for_grab(run.ipc, png, 60) != "ok":
                raise NotChecked("the app could not save its window's picture")
            with Image.open(png) as im:
                size = im.size
                pixels = im.convert("RGB").load()
            got[view] = read_chart(lambda x, y: sum(pixels[x, y]) / 3, *size)
            left, false = ("  ".join(f"{100 * s:.0f}%: " + ("-" if d[s] is None else f"{d[s]:.0f}") for s in SHARES)
                           for d in got[view])
            print(f"  {view:8s} at {size[0]}x{size[1]}: contrast left {left} | not in the chart {false}", flush=True)
    finally:
        run.end()
    lighter = judge_sharpness(got["before"], got["lighter"], less=8) if "lighter" in got else None
    if lighter is not None:
        print("  lighter: " + ("; ".join(lighter) or "sharp enough"), flush=True)
    return judge_sharpness(got["before"], got["now"]), lighter


def speed(app, box, args, lighter_faults):
    clip, problem = vr.make_clip(args.ffmpeg, args.work, args.libmpv)
    problem = problem or vr.check_clip(clip)
    if problem:
        raise NotChecked(f"no clip to play: {problem}")
    run = open_app(app, clip)
    lost, frames = {}, {}
    try:
        views = Views(run, box)
        order = list(views.views)
        for view in order + order[::-1] + order:   # so that no view is always the first
            views.show(view)
            if not run.seek(SPEED_FROM - .5):
                raise NotChecked("a seek in the clip never ended")
            run.ipc.command("set_property", "pause", False)
            started = vr.wait_position(run, SPEED_FROM, 60)
            d0, x0, p0, t0 = run.frames_drawn(), vr.drop_counts(run), run.get("time-pos"), time.monotonic()
            ended = vr.wait_position(run, SPEED_FROM + SPEED_FOR, 60)
            d1, x1, p1, t1 = run.frames_drawn(), vr.drop_counts(run), run.get("time-pos"), time.monotonic()
            if None in (started, ended, d0, d1, p0, p1):
                raise NotChecked("the clip did not play")
            n = round((p1 - p0) * vr.FPS)
            # A frame never drawn is lost too, whoever left it out. (Two may be on their way.)
            gone = max(x1 - x0, n - (d1 - d0) - 2, 0)
            frames[view] = frames.get(view, 0) + n
            lost[view] = lost.get(view, 0) + gone
            print(f"  {view:8s}: {(d1 - d0) / (t1 - t0):.1f} of {vr.FPS} frames a second drawn, {gone} of {n} lost", flush=True)
    finally:
        run.end()
    return judge_speed({view: 100 * lost[view] / frames[view] for view in lost}, lighter_faults)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--app", required=True)
    p.add_argument("--work", default=os.path.join(ROOT, "build", "vr-clips"), help="where the speed clip is kept")
    p.add_argument("--ffmpeg", default="ffmpeg")
    p.add_argument("--libmpv")
    p.add_argument("--only", choices=("sharpness", "speed"))
    args = p.parse_args()
    sys.stdout.reconfigure(errors="replace")
    why, unchecked = [], []
    lighter = None

    def both():
        nonlocal lighter
        faults, lighter = sharpness(args.app, box)
        return faults

    box = tempfile.mkdtemp(prefix="vpvr-")
    try:
        for name, check in (("sharpness", both), ("speed", lambda: speed(args.app, box, args, lighter))):
            if args.only and args.only != name:
                continue
            print(name + ":", flush=True)
            try:
                faults = check()
                print(f"  {name}: {'FAIL' if faults else 'PASS'}", flush=True)
                why += [f"{name}: {fault}" for fault in faults]
            except (NotChecked, IpcError, ImportError, OSError) as e:
                unchecked.append(f"{name}: {e}")
    finally:
        shutil.rmtree(box, ignore_errors=True)
    print("FAIL: " + "; ".join(why + unchecked) if why
          else "NOT CHECKED: " + "; ".join(unchecked) if unchecked else "PASS")
    return 1 if why or unchecked else 0


if __name__ == "__main__":
    sys.exit(main())
