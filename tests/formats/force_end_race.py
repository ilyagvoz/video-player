#!/usr/bin/env python3
"""Play clips with play_clips.py's checks while forcing the race at a clip's
end, to prove the verdict holds (Linux and macOS; a developer's tool, not run
on CI).

play_clips.py polls the app's player every 30 ms. With no pause between
requests, a request is nearly always in flight when mpv queues its end-file
event; mpv then writes the reply first and the event after it, and the app
quits on the same event at once. A verdict that loses that event and trusts
the furthest position seen calls a played-through clip cut short (a 1 s
WavPack clip: "played only 0.25 of 1.0 s", 4 runs of 10 before the fix).

Extra mpv options make a player that stops early on purpose, which must
fail: --mpv-option length=0.4 stops after 0.4 s and still reports the end
of the file.

    python3 tests/formats/force_end_race.py --app build/bin/VideoPlayer \\
        --clips clips --out race --only audio_wavpack,audio_tta --runs 20 \\
        [--mpv-option length=0.4]

Run it on a display (Linux: tests/tools/with-xvfb.sh, or xvfb-run).
Exit code 1 if any run failed.
"""
import argparse
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import play_clips  # noqa: E402

POLL_PAUSE = 0.03   # play_clips.py's pause between polls


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--clips", required=True, help="folder with manifest.json")
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", required=True, help="comma-separated clip names")
    ap.add_argument("--runs", type=int, default=10)
    ap.add_argument("--mpv-option", action="append", default=[])
    args = ap.parse_args()

    sleep = time.sleep
    play_clips.time.sleep = lambda s: sleep(0 if s == POLL_PAUSE else s)

    with open(os.path.join(args.clips, "manifest.json"), encoding="utf-8") as f:
        manifest = json.load(f)
    clips = {c["name"]: c for c in manifest["clips"] + manifest.get("controls", [])}
    for d in ("logs", "frames", "window"):
        os.makedirs(os.path.join(args.out, d), exist_ok=True)
    play_clips.APP_ENV["VP_SETTINGS_DIR"] = os.path.abspath(os.path.join(args.out, "app-settings"))
    unknown = [n for n in args.only.split(",") if n not in clips]
    if unknown:
        print(f"not in the manifest: {', '.join(unknown)}", file=sys.stderr)
        return 2
    failed = 0
    for name in args.only.split(","):
        bad = 0
        for i in range(args.runs):
            r = play_clips.play_one(args.app, clips[name], args.clips, args.out,
                                    args.mpv_option, 60.0,
                                    play_clips.make_parser().get_default("min_played"))
            bad += bool(r["problems"])
            print(f"{name} {i + 1}: {'FAIL' if r['problems'] else 'pass'}  {r['seconds']:.2f} s, "
                  f"end {r.get('end_reason')}, seen {r['played']:.2f} s, "
                  f"playing time {r.get('playing_time')}  {'; '.join(r['problems'])}", flush=True)
        print(f"== {name}: {bad} of {args.runs} failed")
        failed += bad
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
