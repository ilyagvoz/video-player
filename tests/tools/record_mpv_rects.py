#!/usr/bin/env python3
"""Record where the real mpv draws the picture, to check sizing::mpvPictureRect().

The table in tst_sizing's mpvModelMatchesRealMpv() came from this script
(see docs/sizing.md, "How the mpv model was checked"). It is not part of the
build or of CI: run it by hand when moving to a new mpv version.

Needs ffmpeg, mpv and an X display (a virtual one is fine):

    Xvfb :97 -screen 0 4200x3200x24 &
    DISPLAY=:97 python3 tests/tools/record_mpv_rects.py --out rects.txt

Each output line: clip, display width and height, stored height, window
width and height, then the picture rectangle mpv logged (x y w h). With
--qtest, the lines are printed as rows for mpvModelMatchesRealMpv_data().
"""

import argparse
import os
import random
import re
import subprocess
import sys
import tempfile

# name -> (ffmpeg size, sample aspect ratio, display w, display h, stored h)
CLIPS = {
    "v_1920x1080": ("1920x1080", None, 1920, 1080, 1080),
    "v_1280x720": ("1280x720", None, 1280, 720, 720),
    "v_2560x1080": ("2560x1080", None, 2560, 1080, 1080),
    "v_1920x804": ("1920x804", None, 1920, 804, 804),
    "v_1080x1920": ("1080x1920", None, 1080, 1920, 1920),
    "v_640x480": ("640x480", None, 640, 480, 480),
    "v_3840x400": ("3840x400", None, 3840, 400, 400),
    # DVD video with non-square pixels: 480 stored lines shown as 540 / 480.
    "v_anam_720x480_sar8_9": ("720x480", "8/9", 720, 540, 480),
    "v_anam_720x480_sar32_27": ("720x480", "32/27", 853, 480, 480),
}

# Window sizes around Fit results and other spots where a pixel decides.
TARGETS = [
    (1779, 1001), (1781, 1001), (1793, 1009), (1794, 1009), (1345, 1009), (1920, 810),
    (567, 1009), (2351, 1322), (1763, 1322), (743, 1322), (3020, 1698), (2440, 1830),
    (3022, 1274), (1030, 1832), (3022, 1700), (1920, 200), (1656, 932), (853, 480),
    (720, 540), (1500, 1000), (960, 600),
]

VIDEO_DISPLAY = re.compile(r"Video display: \(\d+, \d+\) \d+x\d+ -> \((-?\d+), (-?\d+)\) (\d+)x(\d+)")
WINDOW_SIZE = re.compile(r"Window size: (\d+)x(\d+)")


def make_clip(folder, name, size, sar):
    path = os.path.join(folder, name + ".mp4")
    cmd = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi",
           "-i", "color=c=red:s=%s:d=0.5:r=10" % size]
    if sar:
        cmd += ["-vf", "setsar=" + sar]
    cmd += ["-c:v", "libx264", "-pix_fmt", "yuv420p", path]
    subprocess.run(cmd, check=True)
    return path


def picture_rect(clip, width, height):
    """Plays one frame in a window of width x height; returns (W, H, x, y, w, h) or None."""
    run = subprocess.run(
        ["mpv", "--no-config", "--ao=null", "--frames=1", "--vo=sdl",
         "--geometry=%dx%d" % (width, height), "-v", clip],
        capture_output=True, text=True, timeout=60)
    log = run.stdout + run.stderr
    sizes = WINDOW_SIZE.findall(log)
    rects = VIDEO_DISPLAY.findall(log)
    if not sizes or not rects:
        return None
    return tuple(map(int, sizes[-1])) + tuple(map(int, rects[-1]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", default="-", help="output file (default: standard output)")
    parser.add_argument("--random", type=int, default=25, help="random window sizes per clip (default 25)")
    parser.add_argument("--seed", type=int, default=7)
    parser.add_argument("--qtest", action="store_true", help="print QTest rows instead of plain lines")
    args = parser.parse_args()
    if not os.environ.get("DISPLAY"):
        sys.exit("No DISPLAY: start Xvfb (see the top of this file).")

    rng = random.Random(args.seed)
    out = sys.stdout if args.out == "-" else open(args.out, "w")
    count = 0
    with tempfile.TemporaryDirectory() as folder:
        for name, (size, sar, dw, dh, stored) in CLIPS.items():
            clip = make_clip(folder, name, size, sar)
            sizes = {(w + dx, h + dy) for (w, h) in TARGETS for dx in (-1, 0, 1) for dy in (-1, 0, 1)}
            sizes |= {(rng.randint(200, 4000), rng.randint(150, 3000)) for _ in range(args.random)}
            for (w, h) in sorted(sizes):
                got = picture_rect(clip, w, h)
                if got is None:
                    print("no picture logged for %s in %dx%d" % (name, w, h), file=sys.stderr)
                    continue
                W, H, x, y, pw, ph = got
                if args.qtest:
                    out.write('    QTest::newRow("%s in %dx%d") << QSize(%d, %d) << %d << QSize(%d, %d) << QRect(%d, %d, %d, %d);\n'
                              % (name, W, H, dw, dh, stored, W, H, x, y, pw, ph))
                else:
                    out.write("%s %d %d %d %d %d %d %d %d %d\n" % (name, dw, dh, stored, W, H, x, y, pw, ph))
                count += 1
    if out is not sys.stdout:
        out.close()
    print("%d cases recorded" % count, file=sys.stderr)


if __name__ == "__main__":
    main()
