#!/usr/bin/env python3
"""Combine play_clips.py results from several machines into one table.

Usage:
  python3 tests/formats/summarize.py RESULTS_DIR [RESULTS_DIR ...] --out summary.md

Each RESULTS_DIR holds a results.json written by play_clips.py (searched
recursively, so a folder of downloaded CI artifacts works). Writes a Markdown
table with one row per clip and one column per machine, and appends it to the
GitHub job summary when GITHUB_STEP_SUMMARY is set. Exit code 1 if any clip
failed anywhere or a machine has no results.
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
    missing = [l for l in args.expect.split(",") if l and l not in labels]

    order, info = [], {}
    for run in runs:
        for r in run["results"]:
            if r["name"] not in info:
                order.append(r["name"])
                info[r["name"]] = r
    by = {(run["label"], r["name"]): r for run in runs for r in run["results"]}

    totals = []
    for run in runs:
        n = len(run["results"])
        p = sum(r["passed"] for r in run["results"])
        totals.append(f"{run['label']}: {p} of {n}")
    n_video = sum(1 for n in order if info[n]["kind"] == "video")
    lines = ["## Format playback on every system", "",
             f"{len(order)} sample files ({n_video} video, {len(order) - n_video} audio-only), "
             "each played to the end in the real app. " + " · ".join(totals), ""]
    if missing:
        lines += [f"**No results from: {', '.join(missing)}** (that job failed before playing anything).", ""]
    lines += ["| File | Container | Video | Audio | " + " | ".join(labels) + " |",
              "|---|---|---|---|" + "---|" * len(labels)]
    any_fail = bool(missing) or not runs
    for name in order:
        i = info[name]
        cells = []
        for l in labels:
            r = by.get((l, name))
            if r is None:
                cells.append("—")
            elif r["passed"]:
                cells.append("✅")
            else:
                any_fail = True
                cells.append("❌ " + "; ".join(r["problems"]).replace("|", "/"))
        lines.append(f"| {i['file']} | {i['container']} | {i['video_codec'] or '—'} | "
                     f"{i['audio_codec'] or '—'} | " + " | ".join(cells) + " |")
    skipped = runs[0].get("skipped", []) if runs else []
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
