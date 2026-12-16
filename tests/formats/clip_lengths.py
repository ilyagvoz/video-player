#!/usr/bin/env python3
"""Reads each sample clip's length back with ffprobe, and fails on one that
says it is longer than the clip list does.

    python3 tests/formats/clip_lengths.py CLIPS_DIR [--ffprobe PATH]

The format test (play_clips.py) fails a clip whose player says it is longer
than the manifest's "duration" by more than LENGTH_SLACK: judged by the
shorter length, such a clip would pass having played less of the file than
the test means. The player takes that length from FFmpeg's libavformat, and
ffprobe gives the same: with FFmpeg 9.1's AAC encoder, raw AAC (ADTS) clips
came out estimated at 3.36 and 3.28 s for their 3 s, in ffprobe and in the
app alike, and failed the owner's Mac check. So the Linux check "Clips with
FFmpeg 9.1" (.github/workflows/clips-ffmpeg9.yml) runs this on the clips
that FFmpeg 9.1 made, with 9.1's own ffprobe, and such a clip fails there.

Only the rule above is checked; a file that says no length (raw video
streams) or less than the list (by design, for some) is listed, not failed.
Controls and clips made damaged on purpose ("expect": "refused") are left
out. Exit 0: every clip within; 1: some longer, named; 2: no manifest.
"""
import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))


def length_slack():
    """play_clips.LENGTH_SLACK: the same allowance as the format test's."""
    spec = importlib.util.spec_from_file_location("play_clips", os.path.join(HERE, "play_clips.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.LENGTH_SLACK


def probe(ffprobe, path):
    """The file's length in seconds as ffprobe says it, or None (no length),
    and ffprobe's error, if any."""
    p = subprocess.run([ffprobe, "-v", "error", "-show_entries", "format=duration",
                        "-of", "default=noprint_wrappers=1:nokey=1", path],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
    out = p.stdout.strip().splitlines()
    try:
        return float(out[0]), p.stderr.strip()
    except (IndexError, ValueError):
        return None, p.stderr.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("clips")
    ap.add_argument("--ffprobe", default=shutil.which("ffprobe") or "ffprobe")
    args = ap.parse_args()
    try:
        with open(os.path.join(args.clips, "manifest.json"), encoding="utf-8") as f:
            manifest = json.load(f)
    except (OSError, ValueError) as e:
        print(f"error: no clip list in {args.clips}: {e}", file=sys.stderr)
        return 2
    slack = length_slack()
    clips = [c for c in manifest["clips"] if c.get("expect") != "refused"]
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
        got = list(pool.map(lambda c: probe(args.ffprobe, os.path.join(args.clips, c["file"])), clips))
    longer, none, shorter = [], [], []
    for c, (length, err) in zip(clips, got):
        want = float(c["duration"])
        if length is None:
            none.append(f"{c['name']}" + (f" ({err.splitlines()[-1]})" if err else ""))
        elif length > want + slack:
            longer.append(f"{c['name']} ({c['file']}): ffprobe says {length:.2f} s, the clip list "
                          f"{want:g} s; the format test allows {slack:g} s more")
        elif length < want - slack:
            shorter.append(f"{c['name']}: {length:.2f} of {want:g} s")
    print(f"{len(clips)} clips read back with {args.ffprobe}: {len(clips) - len(longer)} within "
          f"{slack:g} s over their listed length, {len(longer)} longer")
    if none:
        print(f"no length said ({len(none)}, not judged): " + ", ".join(none))
    if shorter:
        print(f"shorter than listed ({len(shorter)}, not judged): " + "; ".join(shorter))
    for line in longer:
        print(f"FAIL {line}")
    if longer:
        print(f"error: {len(longer)} clip(s) say they are longer than the clip list does. The owner's format "
              "test fails each of them (play_clips.py, LENGTH_SLACK): change how generate_clips.py makes "
              "them, so that FFmpeg 9.1 makes them their listed length.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
