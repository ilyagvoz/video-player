#!/usr/bin/env python3
"""Tests what tests/formats/compare_vr_view.py counts and says (run by ctest).

No app, no picture library, under 2 s:
- the chart as an exact view of it, worked out here: all of its contrast is
  left; half as strong, half is; other stripes over it count as not in it;
  and a window too small for the finest stripes leaves those out;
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


def view(W, H, strength=1.0, extra=0.0):
    """The chart as a flat view W x H shows it, its stripes `strength` as
    strong, with other stripes `extra` as strong over them."""
    f = min(W, H * 16 / 9) / 2 / tool.ACROSS

    def grey(x, y):
        px, py = (x + .5 - W / 2) / f, (H / 2 - y - .5) / f
        lon, lat = math.atan(px), math.asin(py / math.sqrt(px * px + py * py + 1))
        across, down = tool.EYE * (.5 + lon / math.pi) - .5, tool.EYE * (.5 - lat / math.pi) - .5
        right, up = math.degrees(lon), math.degrees(lat)
        _, _, share, level = min(tool.patches(), key=lambda p: (p[0] - right) ** 2 + (p[1] - up) ** 2)
        wave = strength * math.sin(math.pi * share * (down if level else across)) + extra * math.sin(1.1 * x + .7 * y)
        return 127 + tool.HIGH * 255 / 219 * wave
    return tool.read_chart(grey, W, H)


def near(got, want, by=1.5):
    return all(v is None or abs(v - want) < by for v in got.values())


left, false = view(3840, 2160)
expect("an exact view keeps all of the contrast", None not in left.values() and near(left, 100) and near(false, 0),
       (left, false))
left, false = view(2560, 1421, strength=.5, extra=.3)
expect("half as strong, with other stripes over it", near(left, 50, 3) and near(false, 30, 3), (left, false))
expect("a 1440p window leaves out the finest stripes", [s for s, v in left.items() if v is None] == [.9], left)


def numbers(*left_and_false):
    return tuple(dict(zip(tool.SHARES, v)) for v in left_and_false)


OLD_4K = numbers((98, 96, 82, 38), (4, 7, 14, 30))
expect("sharper: passes", tool.judge_sharpness(OLD_4K, numbers((100, 97, 84, 66), (1, 4, 14, 33))) == [])
expect("the same view again: fails", len(tool.judge_sharpness(OLD_4K, OLD_4K)) == 1)
expect("weaker in the middle: fails", len(tool.judge_sharpness(OLD_4K, numbers((97, 90, 76, 60), (3, 8, 20, 35)))) == 2)
expect("false stripes: fails", len(tool.judge_sharpness(OLD_4K, numbers((98, 97, 92, 80), (4, 10, 26, 60)))) == 1)
expect("the finest that the window shows is the one that counts",
       tool.judge_sharpness(numbers((77, 64, 47, None), (7, 12, 17, None)),
                            numbers((102, 89, 61, None), (7, 7, 5, None))) == [])
LIGHTER_4K = numbers((97, 90, 76, 60), (3, 8, 20, 35))
expect("the lighter view's own limits", tool.judge_sharpness(OLD_4K, LIGHTER_4K, less=8) == [])


def not_checked(judge, *args):
    try:
        return "not refused: %r" % judge(*args)
    except tool.NotChecked:
        return ""


NONE = numbers((None,) * 4, (None,) * 4)
expect("a window too small for any: not checked", not not_checked(tool.judge_sharpness, NONE, NONE))
BLACK = numbers((1, 1, 1, 1), (0, 0, 0, 0))
expect("the view before not drawn: not checked", not not_checked(tool.judge_sharpness, BLACK, OLD_4K))
expect("the view now not drawn: fails", tool.judge_sharpness(OLD_4K, BLACK))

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
