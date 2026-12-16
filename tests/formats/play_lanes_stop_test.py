#!/usr/bin/env python3
"""Tests the format check's time limit for its lanes (tests/formats/
play_lanes.py --stop-at), run by ctest on Linux (each lane runs on a
virtual display of its own, tests/tools/with-xvfb.sh, which needs Xvfb).

CI's format check has a 5-minute cap on its whole job. Each clip has a
limit of its own in play_clips.py, but many clips that each hang up to it
would run the job into the cap, which ends it with no word on what hung.
So play_lanes.py stops the lanes still playing at --stop-at and fails,
naming them.

A stand-in for the app (written here) quits at once on clip0 and clip1
(the first clip of each of two lanes, which then fail), and never answers
nor quits on clip2 and clip3 (each lane's second):
- with --stop-at 10 s ahead, and each clip's own limit far longer, the run
  must end within a few seconds of it, fail, name both lanes as stopped
  and the clip each was playing, and leave none of its processes (lanes, stand-ins, displays) behind;
- with --stop-at 60 s ahead, and each clip's own limit 1 s, the lanes end
  by themselves (failing their clips) and none may be called stopped.

Exit code 77 (ctest: skipped) without Xvfb.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
LANES = os.path.join(HERE, "play_lanes.py")
sys.path.insert(0, HERE)
from generate_clips import SOUND_SECONDS  # noqa: E402
# Four of the sound clips generate_clips.py makes, each SOUND_SECONDS long.
CLIPS = ["audio_mp3", "audio_m4a_aac", "audio_flac", "audio_wav"]
# Long enough for each lane to start its display and get past its first
# clip on a busy machine (ctest -j 16 on 4 cores).
STOP_IN = 10


def ours(marker):
    """Processes whose command line names this run's folder."""
    out = subprocess.run(["ps", "-eo", "pid=,args="], capture_output=True, text=True).stdout
    return [line.strip() for line in out.splitlines()
            if marker in line and str(os.getpid()) != line.split()[0]]


def run(work, stop_in, clip_limit):
    out = os.path.join(work, f"out-{stop_in}")
    lanes = os.path.join(work, f"lanes-{stop_in}")
    cmd = [sys.executable, "-I", LANES, "--lanes", "2", "--clips", os.path.join(work, "clips"),
           "--out", out, "--lanes-dir", lanes, "--stop-at", str(time.time() + stop_in), "--",
           "--app", os.path.join(work, "app"), "--label", "Test", "--timeout", str(clip_limit)]
    start = time.monotonic()
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=stop_in + 40)
    return p, time.monotonic() - start


def main():
    if not shutil.which("Xvfb"):
        print("SKIP: no Xvfb")
        return 77
    work = tempfile.mkdtemp(prefix="vp-lanes-stop-")
    try:
        clips = os.path.join(work, "clips")
        os.makedirs(clips)
        # Clips that generate_clips.py makes, at the length it makes them:
        # play_clips.py refuses a manifest with any other (check_length).
        manifest = {"clips": [], "controls": []}
        for name in CLIPS:
            open(os.path.join(clips, name + ".wav"), "wb").close()
            manifest["clips"].append({
                "name": name, "file": name + ".wav", "kind": "audio", "container": "WAV",
                "video_codec": "(none)", "audio_codec": "PCM", "duration": SOUND_SECONDS})
        with open(os.path.join(clips, "manifest.json"), "w", encoding="utf-8") as f:
            json.dump(manifest, f)
        app = os.path.join(work, "app")
        with open(app, "w", encoding="utf-8") as f:
            f.write("#!/usr/bin/env python3\nimport sys, time\n"
                    f"if sys.argv[-1].endswith(('{CLIPS[2]}.wav', '{CLIPS[3]}.wav')):\n"
                    "    time.sleep(1000)\n")
        os.chmod(app, 0o755)

        failures = []

        p, took = run(work, STOP_IN, 1000)
        text = p.stdout + p.stderr
        print(f"-- stop in {STOP_IN} s, clip limit 1000 s: exit {p.returncode} after {took:.1f} s")
        if p.returncode == 0:
            failures.append("a run stopped at its time limit passed")
        if took > STOP_IN + 10:
            failures.append(f"the run ended {took:.1f} s after it began, not near its {STOP_IN} s limit")
        for lane in (1, 2):
            if f"== lane {lane}: 2 clips, exit" not in text or "STOPPED at the time limit" not in text:
                failures.append(f"lane {lane} not reported as stopped")
        if "Time limit: lane 1, 2 still playing" not in text:
            failures.append("the run did not name the stopped lanes")
        # Round-robin: lane 1 has the first and third clip, lane 2 the second
        # and fourth; each hangs on its second.
        for lane, clip in ((1, CLIPS[2]), (2, CLIPS[3])):
            if f"lane {lane} was playing: {clip}" not in text:
                failures.append(f"lane {lane}'s clip that hung ({clip}) not named")
        time.sleep(1)
        left = ours(work)
        if left:
            failures.append("processes left behind: " + "; ".join(left))

        p, took = run(work, 60, 1)
        text = p.stdout + p.stderr
        print(f"-- stop in 60 s, clip limit 1 s: exit {p.returncode} after {took:.1f} s")
        if "STOPPED" in text or "Time limit:" in text:
            failures.append("lanes that ended by themselves were called stopped")
        if text.count("done after") != 2:
            failures.append("the lanes that ended by themselves were not reported as done")
        if took > 40:
            failures.append(f"lanes that end by themselves took {took:.1f} s")

        if failures:
            print("FAIL: " + "; ".join(failures))
            print("---- last run's output ----\n" + text[-4000:])
            return 1
        print("PASS")
        return 0
    finally:
        for line in ours(work):
            try:
                os.kill(int(line.split()[0]), 9)
            except (OSError, ValueError):
                pass
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
