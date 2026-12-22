#!/usr/bin/env python3
"""Tests what tests/formats/compare_vr_view.py counts and says (run by ctest).

No app, no picture library, under 2 s:
- the chart as an exact view of it, worked out here: all of its contrast is
  left; half as strong, half is; other stripes over it count as not in it;
  a window too small for the finest stripes leaves those out; and lines
  round the disc are seen, dark and bright;
- the verdicts, on numbers like those measured;
- the change that the script names for the lighter view is there to be made,
  once, in src/player/VrShader.cpp, and the view before is the old kind.

Usage: compare_vr_view_test.py     (exit 0 when every case holds)
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import compare_vr_view as tool  # noqa: E402

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     |", detail)


def view(W, H, strength=1.0, extra=0.0, line=0):
    """The chart as a flat view W x H shows it, its stripes `strength` as
    strong, with other stripes `extra` as strong over them; the ground
    beside the disc darker by `line`, the disc's rim brighter by half that."""
    f = min(W, H * 16 / 9) / 2 / tool.ACROSS
    patches = {(right, up > 0): (share, level) for right, up, share, level in tool.patches()}

    def grey(x, y):
        px, py = (x + .5 - W / 2) / f, (H / 2 - y - .5) / f
        lon, lat = math.atan(px), math.asin(py / math.sqrt(px * px + py * py + 1))
        right, up = math.degrees(lon), math.degrees(lat)
        if up > 5:
            off = (math.hypot(right - tool.DISC[0], up - tool.DISC[1]) - tool.DISC[2]) * 4096 / 180
            seen = (tool.DARK if off > 0 else tool.BRIGHT) - 16
            return seen * 255 / 219 - (line if 0 < off < 3 else -line / 2 if -3 < off < 0 else 0)
        share, level = patches[5 * max(-2, min(2, round(right / 5))), up > 0]
        a = tool.EYE * (.5 - lat / math.pi if level else .5 + lon / math.pi) - .5
        wave = strength * math.sin(math.pi * share * a) + extra * math.sin(1.1 * x + .7 * y)
        return 127 + tool.HIGH * 255 / 219 * wave
    return tool.read_chart(grey, W, H)


def near(got, want, by=1.5):
    return all(v is None or abs(v - want) < by for v in got.values())


left, false, outline = view(3840, 2160)
expect("an exact view keeps all of the contrast", None not in left.values() and near(left, 100) and near(false, 0),
       (left, false))
expect("and has no line round the disc", max(outline) < 1, outline)
left, false, outline = view(2560, 1421, strength=.5, extra=.3, line=12)
expect("half as strong, with other stripes over it", near(left, 50, 3) and near({s: false[s] for s in tool.SHARES[:4]}, 30, 3),
       (left, false))
expect("a 1440p window leaves out the finest stripes", [s for s, v in left.items() if v is None] == [.9], left)
expect("lines round the disc, dark and bright", abs(outline[0] - 12) < 1 and abs(outline[1] - 6) < 1, outline)


# What the script counted on three sizes of window, drawn in software: the
# view before, now, the lighter one, and three that are wrong: as #668 was at
# first, a fifth softer than now, and with false stripes: never widened, or in
# a window finer than the file the nearest of its pixels alone.
def seen(left, false, *outline):
    return (*(dict(zip(tool.SHARES, v)) for v in (left, false)), outline)


O = None
SIZES = {
    (1920, 1061): {
        "before": seen((84, 64, O, O, O), (4, 5, O, 24, 17), 2, 3),
        "now": seen((100, 87, O, O, O), (5, 9, O, 17, 11), 0, 0),
        "lighter": seen((97, 78, O, O, O), (5, 8, O, 21, 12), 0, 0),
        "outlined": seen((105, 90, O, O, O), (10, 13, O, 17, 11), 40, 10),
        "soft": seen((97, 65, O, O, O), (11, 8, O, 9, 17), 0, 0),
        "false stripes": seen((100, 96, O, O, O), (2, 6, O, 83, 74), 0, 0)},
    (2560, 1421): {
        "before": seen((91, 77, 65, 38, O), (4, 7, 12, 15, 33), 7, 6),
        "now": seen((100, 95, 82, 61, O), (2, 6, 10, 5, 36), 0, 0),
        "lighter": seen((99, 92, 75, 56, O), (2, 5, 7, 5, 39), 0, 0),
        "outlined": seen((101, 102, 88, 61, O), (1, 7, 6, 5, 36), 24, 11),
        "soft": seen((100, 92, 65, 31, O), (3, 8, 5, 7, 12), 0, 0),
        "false stripes": seen((100, 96, 89, 82, O), (2, 6, 14, 14, 74), 0, 0)},
    (3840, 2141): {
        "before": seen((101, 98, 98, 64, 43), (1, 4, 6, 15, 31), 15, 18),
        "now": seen((100, 96, 88, 82, 66), (2, 6, 15, 15, 33), 0, 0),
        "lighter": seen((100, 95, 84, 75, 61), (2, 6, 15, 19, 34), 0, 0),
        "outlined": seen((100, 100, 97, 84, 67), (1, 1, 4, 14, 33), 16, 18),
        "soft": seen((100, 96, 82, 64, 35), (2, 6, 12, 4, 8), 0, 0),
        "false stripes": seen((97, 92, 88, 77, 72), (27, 39, 51, 62, 73), 0, 0)}}
for size, views in SIZES.items():
    for name, counted in views.items():
        why = tool.judge_sharpness(views["before"], counted, *size)
        expect(f"{name}, at {size[0]}x{size[1]}: {'passes' if name in ('now', 'lighter') else 'fails'}",
               (why == []) == (name in ("now", "lighter")), why)
OLD_4K = SIZES[3840, 2141]["before"]


def not_checked(judge, *args):
    try:
        return "not refused: %r" % judge(*args)
    except tool.NotChecked:
        return ""


NONE = seen((O,) * 5, (O,) * 5, 0, 0)
expect("a window too small for any: not checked", not not_checked(tool.judge_sharpness, NONE, NONE, 640, 360))
BLACK = seen((1,) * 5, (0,) * 5, 0, 0)
expect("the view before not drawn: not checked", not not_checked(tool.judge_sharpness, BLACK, OLD_4K, 3840, 2141))
expect("the view now not drawn: fails", tool.judge_sharpness(OLD_4K, BLACK, 3840, 2141))

expect("one hiccup in three rounds doesn't count", tool.middle_of([0, 40, 0.5]) == 0.5)
expect("no frame lost: passes", tool.judge_speed({"before": 0, "now": 0.5, "lighter": 0}) == [])
expect("a few lost either way: passes", tool.judge_speed({"before": 2, "now": 2.5, "lighter": 2}) == [])
expect("many lost before too: not checked", not not_checked(tool.judge_speed, {"before": 95, "now": 97, "lighter": 95}))
expect("many lost before, none now: passes", tool.judge_speed({"before": 9, "now": 0, "lighter": 0}) == [])


def says(*args):
    return "".join(tool.judge_speed(*args))


change = (*tool.LIGHTER, tool.LIGHTER_FILE)
why = says({"before": 0, "now": 9, "lighter": 0}, [])
expect("too slow, the lighter one passes: names the change", all(s in why for s in change), why)
why = says({"before": 0, "now": 30, "lighter": 12}, [])
expect("both too slow: no change named", why and tool.LIGHTER[1] not in why, why)
why = says({"before": 0, "now": 9, "lighter": 0}, ["the finest stripes keep 0 %"])
expect("the lighter one fast but not sharp: no change named", why and tool.LIGHTER[1] not in why, why)

with open(os.path.join(tool.ROOT, *tool.LIGHTER_FILE.split("/")), encoding="utf-8") as f:
    text = f.read()
    expect("the change can be made in " + tool.LIGHTER_FILE + ", or has been",
           sum(text.count(line + "\n") for line in tool.LIGHTER) == 1, "no such line: LIGHTER in compare_vr_view.py is old")
with open(tool.BEFORE, encoding="utf-8") as f:
    text = f.read()
    expect("the view before is drawn at the file's own size", "//!WIDTH vr_width" in text and "OUTPUT" not in text)

print(f"{len(FAILURES)} failed" if FAILURES else "all passed")
sys.exit(1 if FAILURES else 0)
