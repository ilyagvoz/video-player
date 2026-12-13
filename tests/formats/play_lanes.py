#!/usr/bin/env python3
"""Play every sample clip in the app, in several lanes at once.

Playback is real-time, so one machine plays several clips at the same time
with its cores still mostly idle. This splits the clip list (clips and
controls from manifest.json) into LANES lanes, round-robin, plays each lane
with play_clips.py on a virtual X display of its own
(tests/tools/with-xvfb.sh), and joins their results into one results.json in
the order of the manifest, so the results table has a single column.

It fails if any lane fails, or if any clip of the manifest has no result or
more than one: every clip is played and checked exactly once.

    python3 tests/formats/play_lanes.py --lanes 4 --clips clips --out results \\
        --lanes-dir lanes -- --app build/bin/VideoPlayer --label Linux \\
        --screen-grab --mpv-option gpu-dumb-mode=yes

Everything after "--" goes to play_clips.py as it is.

--stop-at TIME (seconds since 1970, as `date +%s` prints them): lanes still
playing then are stopped, and the run fails, naming them and the clip each
was playing (its app log, under the lane's logs/, is the newest of the
lane's: play_clips.py starts one per clip, in order). Each clip has its own limit in
play_clips.py (--timeout, 60 s), but many clips that each hang up to it, or
a lane that hangs between clips, would otherwise run on until CI's job cap
ends the job with no word on what hung (.github/workflows/formats.yml).
"""
import argparse
import json
import os
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WITH_XVFB = os.path.join(HERE, "..", "tools", "with-xvfb.sh")
PLAY = os.path.join(HERE, "play_clips.py")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--lanes", type=int, default=4)
    ap.add_argument("--clips", required=True, help="folder with manifest.json")
    ap.add_argument("--out", required=True, help="folder for the joined results.json")
    ap.add_argument("--lanes-dir", required=True, help="folder for each lane's own output")
    ap.add_argument("--screen", default="1920x1080x24", help="each lane's virtual screen")
    ap.add_argument("--stop-at", type=float, default=0.0,
                    help="stop lanes still playing at this time (seconds since 1970)")
    ap.add_argument("play_args", nargs=argparse.REMAINDER,
                    help='after "--": arguments for play_clips.py')
    args = ap.parse_args()
    play_args = args.play_args[1:] if args.play_args[:1] == ["--"] else args.play_args
    if args.lanes < 1:
        ap.error("--lanes must be 1 or more")

    with open(os.path.join(args.clips, "manifest.json"), encoding="utf-8") as f:
        manifest = json.load(f)
    order = [c["name"] for c in manifest["clips"] + manifest.get("controls", [])]
    lanes = [order[i::args.lanes] for i in range(args.lanes)]
    lanes = [lane for lane in lanes if lane]

    env = dict(os.environ, VP_XVFB_SCREEN=args.screen)
    env.pop("GITHUB_STEP_SUMMARY", None)   # the joined table is written once, later
    os.makedirs(args.lanes_dir, exist_ok=True)
    start = time.monotonic()
    procs = []
    for i, names in enumerate(lanes, 1):
        out = os.path.join(args.lanes_dir, str(i))
        log = open(os.path.join(args.lanes_dir, f"lane-{i}.log"), "w", encoding="utf-8")
        cmd = [WITH_XVFB, sys.executable, PLAY, "--clips", args.clips, "--out", out,
               "--only", ",".join(names)] + play_args
        # A process group of its own, so a stop (--stop-at) reaches the
        # lane's app too, which may not quit with its display.
        procs.append((i, names, out, log, subprocess.Popen(
            cmd, env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)))

    rc = 0
    stopped = []

    def signal_lanes(sig):
        for i, names, out, log, p in procs:
            try:
                os.killpg(p.pid, sig)
            except OSError:
                pass   # the whole group has gone

    def stop_lanes():
        # TERM to each lane's whole group: with-xvfb.sh then stops its
        # display, and play_clips.py and the app stop too. KILL after 5 s,
        # for any of them that doesn't stop.
        for i, names, out, log, p in procs:
            if p.poll() is None:
                stopped.append(i)
        signal_lanes(signal.SIGTERM)
        grace = time.monotonic() + 5
        for i, names, out, log, p in procs:
            try:
                p.wait(timeout=max(0.0, grace - time.monotonic()))
            except subprocess.TimeoutExpired:
                pass
        signal_lanes(signal.SIGKILL)
        for i, names, out, log, p in procs:
            p.wait()

    try:
        for i, names, out, log, p in procs:
            try:
                code = p.wait(timeout=max(0.0, args.stop_at - time.time()) if args.stop_at else None)
            except subprocess.TimeoutExpired:
                stop_lanes()
                code = p.wait()
            log.close()
            print(f"== lane {i}: {len(names)} clips, exit {code}, "
                  f"{'STOPPED at the time limit' if i in stopped else 'done'} "
                  f"after {time.monotonic() - start:.0f} s")
            if code != 0:
                rc = 1
    except KeyboardInterrupt:
        # The lanes, in groups of their own, don't get the terminal's Ctrl-C.
        stopped.clear()
        stop_lanes()
        raise
    for i, names, out, log, p in procs:
        print(f"\n== lane {i} log")
        with open(log.name, encoding="utf-8", errors="replace") as f:
            sys.stdout.write(f.read())

    # Clips FFmpeg could not make are listed once, from the manifest: every
    # lane's results.json repeats the manifest's whole list, so joining the
    # lanes' lists would repeat each entry once per lane.
    results, skipped = [], manifest.get("skipped", [])
    for i, names, out, log, p in procs:
        path = os.path.join(out, "results.json")
        if not os.path.exists(path):
            print(f"lane {i} wrote no results.json", file=sys.stderr)
            rc = 1
            continue
        with open(path, encoding="utf-8") as f:
            run = json.load(f)
        results += run["results"]

    seen = [r["name"] for r in results]
    missing = [n for n in order if n not in seen]
    doubled = sorted({n for n in seen if seen.count(n) > 1})
    extra = sorted(set(seen) - set(order))
    if missing or doubled or extra:
        print(f"results do not cover the manifest once each: missing {missing}, "
              f"twice {doubled}, unknown {extra}", file=sys.stderr)
        rc = 1
    print(f"\n{len(results)} results from {len(procs)} lanes for {len(order)} clips "
          f"in {time.monotonic() - start:.0f} s")
    if stopped:
        print(f"Time limit: lane {', '.join(map(str, stopped))} still playing when the run's "
              "time ran out (--stop-at), so stopped.", file=sys.stderr)
        for i, names, out, log, p in procs:
            if i in stopped:
                print(f"  lane {i} was playing: {playing_clip(out, names) or 'no clip yet'}",
                      file=sys.stderr)
        rc = 1

    results.sort(key=lambda r: order.index(r["name"]) if r["name"] in order else len(order))
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "results.json"), "w", encoding="utf-8") as f:
        json.dump({"label": _label(play_args), "results": results, "skipped": skipped},
                  f, indent=2)
    return rc


def playing_clip(out, names):
    """The clip a stopped lane was playing: play_clips.py plays its clips in
    order and starts each one's app log (logs/NAME.log) as it starts it, so
    the last of the lane's clips with a log is the one it was on."""
    started = [n for n in names if os.path.exists(os.path.join(out, "logs", n + ".log"))]
    return started[-1] if started else None


def _label(play_args):
    if "--label" in play_args:
        i = play_args.index("--label")
        if i + 1 < len(play_args):
            return play_args[i + 1]
    return sys.platform


if __name__ == "__main__":
    sys.exit(main())
