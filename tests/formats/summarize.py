#!/usr/bin/env python3
"""Combine play_clips.py results from several machines into one table.

Usage:
  python3 tests/formats/summarize.py RESULTS_DIR [RESULTS_DIR ...] --out summary.md

Each RESULTS_DIR holds a results.json written by play_clips.py (searched
recursively, so a folder of downloaded CI artifacts works). Writes a Markdown
table with one row per clip and one column per machine, and appends it to the
GitHub job summary when GITHUB_STEP_SUMMARY is set. Exit code 1 if any clip
failed anywhere, a machine has no results, or a machine skipped a clip
that another one played.
"""

import argparse
import glob
import json
import os
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dirs", nargs="+")
    ap.add_argument("--out", required=True)
    ap.add_argument("--expect", default="", help="comma-separated labels that must be present")
    args = ap.parse_args()

    runs = []
    for d in args.dirs:
        for path in sorted(glob.glob(os.path.join(d, "**", "results.json"), recursive=True)):
            with open(path, encoding="utf-8") as f:
                runs.append(json.load(f))
    runs.sort(key=lambda r: r["label"])
    labels = [r["label"] for r in runs]
    # A machine counts as missing if it has no results file or played nothing.
    missing = [l for l in args.expect.split(",")
               if l and not any(r["label"] == l and r["results"] for r in runs)]

    order, info = [], {}
    for run in runs:
        for r in run["results"]:
            if r["name"] not in info:
                order.append(r["name"])
                info[r["name"]] = r
    by = {(run["label"], r["name"]): r for run in runs for r in run["results"]}

    totals = []
    for run in runs:
        fmts = [r for r in run["results"] if not r.get("control")]
        p = sum(r["passed"] for r in fmts)
        totals.append(f"{run['label']}: {p} of {len(fmts)}")
    fmt_names = [n for n in order if not info[n].get("control")]
    n_ctrl = len(order) - len(fmt_names)
    n_video = sum(1 for n in fmt_names if info[n]["kind"] == "video")
    lines = ["## Format playback on every system", "",
             f"{len(fmt_names)} sample files ({n_video} video, {len(fmt_names) - n_video} audio-only), "
             "each played to the end in the real app. " + " · ".join(totals), ""]
    if n_ctrl:
        lines += [f"Plus {n_ctrl} controls (a black video, still ones, ones that freeze or go black halfway, a silent sound file, ones that go silent after 1 s and after 2.1 s of 3, one silent for its first second, songs cut off at two-thirds or so of their length though their headers still state the whole of it, a text file named .mp4) that must fail; "
                  "✅ on a control row means it failed as expected, proving the checks work.", ""]
    if missing:
        lines += [f"**No results from: {', '.join(missing)}** (that job failed before playing anything, or played no clip).", ""]
    lines += ["| File | Container | Video | Audio | " + " | ".join(labels) + " |",
              "|---|---|---|---|" + "---|" * len(labels)]
    any_fail = bool(missing) or not runs
    for name in order:
        i = info[name]
        cells = []
        for l in labels:
            r = by.get((l, name))
            if r is None:
                any_fail = True   # this machine didn't play this clip
                cells.append("❌ not played")
            elif r["passed"]:
                cells.append("✅ failed as expected" if r.get("control") else "✅")
            else:
                any_fail = True
                cells.append("❌ " + "; ".join(r["problems"]).replace("|", "/"))
        label = f"{i['file']} (control)" if i.get("control") else i["file"]
        lines.append(f"| {label} | {i['container']} | {i['video_codec'] or '—'} | "
                     f"{i['audio_codec'] or '—'} | " + " | ".join(cells) + " |")
    # Every OS plays the same generated clips, so this is normally one list;
    # merge them anyway in case runs were made from different clip sets.
    skipped, seen = [], set()
    for run in runs:
        for sk in run.get("skipped", []):
            if sk["name"] not in seen:
                seen.add(sk["name"])
                skipped.append(sk)
    if skipped:
        lines += ["", "Not generated (the CI machine's FFmpeg could not encode them):", ""]
        lines += [f"- {s['name']}: {s['reason']}" for s in skipped]
    md = "\n".join(lines) + "\n"
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(md)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as f:
            f.write(md)
    print(md)
    return 1 if any_fail else 0


if __name__ == "__main__":
    sys.exit(main())
