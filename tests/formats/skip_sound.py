#!/usr/bin/env python3
"""The sound after a skip, in the real Video Player app: the same as the
file's sound at that place played with no skip.

Some sound is stored as a change from one sample to the next, with nothing in
the file to start afresh from (game and phone formats: High Voltage's ALP,
Capcom's MCA, Yamaha's SMAF...). FFmpeg's decoder starts those running values
from zero after a seek, so the sound after a skip is wrong to the end of the
file (much quieter, or shifted off centre), though the skip lands where it was
asked to. The app decodes such sound again from the file's start for every
seek (src/player/MediaLength.cpp, soundFromStart()). This check plays each
clip in the app, skips once as Right does (the app's --test-hooks message
vp-test-skip, which presses the same action), and measures the sound on its
way to the output, before and after the skip: each channel's level (RMS) and
offset (DC), by FFmpeg's astats filter in the app's player (SKIP_FILTER). It
measures the file played straight through by FFmpeg the same way
(reference()). A clip passes when, before the skip and after it, every
channel of the file is there, within LEVEL_SLACK dB of that level at the same
place (a channel gone silent fails), its offset within DC_SLACK, and the
skip landed within LAND_SLACK of where it was asked to go. A clip the app
won't skip in fails, unless it is of a type the app refuses by design
(REFUSES: Shorten). Where FFmpeg can't read the file as the app does (a cue sheet, raw
µ-law), the sound after the skip is held to the sound before it.

Which clips: --only names them; --audio-only takes every clip of the
manifest that is sound alone, made from FFmpeg's steady tone (sine, as
tests/formats/generate_clips.py makes it), so that a measure over a stretch
of 0.8 s is the same wherever it starts (not MIDI played by the app's
synthesizer, tracker music, speech or the ready-made samples: STEADY_NOT).

Usage:
  python3 tests/formats/skip_sound.py --app build/bin/VideoPlayer --clips clips \\
      [--only off_tun,off_mca,...] [--audio-only] [--jobs 4] [--out results.json]

Exit code 1 if any clip failed. With QT_QPA_PLATFORM=offscreen no display is
needed: sound alone plays without one (tests/tst_no_opengl.cpp).
"""

import argparse
import concurrent.futures
import itertools
import json
import math
import os
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

# The sound, measured on its way to the output: at 48 kHz (aresample, which
# keeps its level and offset; DSD's 352.8 kHz, cut into the blocks below,
# made blocks of a little over one wave of the tone, whose offsets were
# 0.07 apart from one stretch to another), cut into blocks of SKIP_BLOCK
# samples (asetnsamples: 0.1 s, 44 whole waves of the 440 Hz tone, so that
# no part of a wave adds an offset of its own), then each block's RMS level
# (dB of full scale) and DC offset (share of full scale) in each channel,
# started anew with each block (reset=1), written to the log with its time
# (ametadata: FFmpeg's log, which mpv passes on at its level "v", and the
# app with VP_MPV_LOG=v). Every block is there, in order: mpv's own
# af-metadata property, read over its IPC, kept only the last of the blocks
# that came between two reads, and at a file's start, where mpv decodes
# ahead, those were most of them. mpv makes its filters anew with each seek,
# and they number their blocks from 0 again. They see all the sound decoded,
# also what a seek decodes on its way to the place (soundFromStart()): with
# them, a skip near the end of an hour's file takes several times as long.
SKIP_RATE = 48000
SKIP_BLOCK = 4800
SKIP_CHAIN = (f"aresample={SKIP_RATE},asetnsamples=n={SKIP_BLOCK}:p=0,"
              "astats=metadata=1:reset=1:measure_perchannel=RMS_level+DC_offset:measure_overall=none,"
              "ametadata=mode=print")
SKIP_FILTER = f"af=@vpskip:lavfi=[{SKIP_CHAIN}]"
# As in play_clips.py (BASE_OPTIONS): no sound card; small buffers, so the
# decoder runs no more than about 0.05 s ahead of what plays.
OPTIONS = ["ao=null", "ao-null-buffer=0.05", "ao-null-outburst=64", "audio-buffer=0", SKIP_FILTER]

# When the skip is made, and how far. A clip of sound alone is 3 s long
# (generate_clips.py, SOUND_SECONDS): the skip goes from 0.6 s to 1.6 s,
# and the sound is judged from MEASURE_FROM after it lands for MEASURE_FOR,
# and before it from BEFORE_FROM to the skip.
SKIP_AT = 0.6
SKIP_BY = 1.0
BEFORE_FROM = 0.15
MEASURE_FROM = 0.2
MEASURE_FOR = 0.8
# Wrong sound after a skip is far outside these: 3 to 26 dB off (ALP and
# Westwood's AUD much too quiet, Yamaha's and DERF too loud), or an offset of
# 0.02 to 0.32 of full scale (Dreamcast, Yamaha, Nintendo DSP, DERF),
# measured with mpv 0.41 and FFmpeg 8.0.1, 18 December 2026 (the review of
# file types batch 22 and this check's own runs). A right one is within
# 0.32 dB and 0.0032 of FFmpeg's own decoding (every steady clip, same
# runs): a lossy codec's level moves a little, never by this much. The
# smallest fault, Olympus LP dictation's, was 1.5 dB at its least (+5 s from
# 4 s in a 20 s copy, the second look at #586): 1 dB lets no fault through.
LEVEL_SLACK = 1.0
# Below this a channel counts as silent: the app's silent channels of 5.1
# E-AC-3 read -119 dB, FFmpeg's own -inf.
SILENT_DB = -90.0
DC_SLACK = 0.01
LAND_SLACK = 0.75
# Clips of sound alone that are not the steady tone (or not all through):
# MIDI played by the app's synthesizer and tracker music (notes; not MIDI's
# sample dumps, .sds and .sdx, which hold the tone), speech codecs'
# ready-made samples (G.729,
# AMR-WB, LC3, DSS SP: a recording, or frames written byte by byte), FFmpeg's
# synthesizers (SBaGen's binaural beat, the wave synth), and the ones made
# loud at their start (loud_start), or whose sound ends early by design
# (sound_ends), or that are chained from parts.
STEADY_NOT = ("MIDI (the app's synthesizer", "tracker music", "G.729", "AMR wideband", "LC3", "DSS SP", "binaural",
              "wave synth", "IAMF", "chained", "1.5 s + 1.5 s", "ambisonics")
# Musepack SV8 clips of 3 s: FFmpeg's reader (mpc8) seeks past the end of
# such a short file, and any skip ends it (mpv: "stream level seek from
# 15705 to 553133" in a file of 15705 bytes; mpv 0.41 with FFmpeg 8.0.1).
# Its 20 s copies skip right, and a song is longer: a fault of its own,
# not this check's question.
SHORT_SKIP_ENDS = ("Musepack SV8",)
SHORT = 10.0
# What the app's log says of a file it can't skip through
# (MpvPlayer::updateSeeking()).
REFUSED = "can't be seeked in: the seek bar and keys leave it playing"
# The sound clips the app refuses to skip in, by design
# (medialength::seekingFor()): Shorten. Any other clip that refuses fails,
# and so does one of these that skips: a type made unskippable would
# otherwise pass.
REFUSES = ("Shorten",)
# The app is started anew for each clip; this bounds one clip's whole run.
CLIP_LIMIT = 30.0
CLIP_MIN = 5.0

APP_ENV = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1", VP_MPV_LOG="v")
_NUMBERS = itertools.count()


def steady(clip):
    """Whether a clip of the manifest is sound alone, the steady tone all
    through: one this check can judge."""
    if clip.get("kind") != "audio" or clip.get("expect") or clip.get("sound_ends") is not None:
        return False
    if clip.get("loud_start") is not None or clip.get("cut_short") or clip.get("sound_lost") is not None:
        return False
    if float(clip.get("duration") or 0) < SKIP_AT + SKIP_BY + MEASURE_FROM + MEASURE_FOR + 0.2:
        return False
    text = (clip.get("audio_codec") or "") + " " + (clip.get("container") or "")
    if float(clip.get("duration") or 0) < SHORT and any(word in text for word in SHORT_SKIP_ENDS):
        return False
    return not any(word in text for word in STEADY_NOT)


class Player:
    """The app's player, through mpv's JSON IPC: requests, and the events
    and observed properties it sends of itself."""

    def __init__(self, path, alive):
        deadline = time.monotonic() + CLIP_LIMIT
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX)
                self.sock.connect(path)
                break
            except OSError:
                self.sock.close()
                if not alive() or time.monotonic() > deadline:
                    raise RuntimeError("the app's player never opened its IPC")
                time.sleep(0.05)
        self.sock.settimeout(0.1)
        self.buf = b""
        self.lock = threading.Lock()
        self.ids = itertools.count(1)
        self.replies = {}
        self.events = []      # (when, message) of every event and property change

    def send(self, *command):
        rid = next(self.ids)
        self.sock.sendall((json.dumps({"command": list(command), "request_id": rid}) + "\n").encode())
        return rid

    def pump(self, seconds):
        """Reads what the player sends for this long (at least once)."""
        end = time.monotonic() + seconds
        while True:
            try:
                data = self.sock.recv(65536)
                if not data:
                    return False
                self.buf += data
            except socket.timeout:
                pass
            except OSError:
                return False
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if "request_id" in msg and "event" not in msg:
                    self.replies[msg["request_id"]] = msg
                else:
                    self.events.append((time.monotonic(), msg))
            if time.monotonic() >= end:
                return True

    def close(self):
        self.sock.close()


def block_of(values):
    """{channel: (rms_db, dc)} of one block's astats values, or None."""
    out = {}
    for key, text in values.items():
        parts = key.split(".")   # lavfi.astats.<channel>.RMS_level
        if len(parts) != 4 or parts[0] != "lavfi" or parts[1] != "astats" or not parts[2].isdigit():
            continue
        try:
            number = float(text)
        except ValueError:
            continue
        rms, dc = out.get(parts[2], (None, None))
        if parts[3] == "RMS_level":
            rms = number
        elif parts[3] == "DC_offset":
            dc = number
        out[parts[2]] = (rms, dc)
    out = {ch: v for ch, v in out.items() if v[0] is not None and v[1] is not None}
    return out or None


def logged_runs(text):
    """The blocks ametadata printed, one list for each time the filters
    were made: [[(number, pts_time, {channel: (rms_db, dc)})]]. Takes FFmpeg's
    own lines ("frame:0 pts:0 pts_time:0", "lavfi.astats.1.RMS_level=...")
    and the app's log of them ("mpv v: [ffmpeg] Parsed_ametadata_3: ...")."""
    runs, number, when, values = [], None, None, {}

    def close():
        block = block_of(values) if number is not None else None
        if block:
            if number == 0 or not runs:
                runs.append([])
            runs[-1].append((number, when, block))

    for line in text.splitlines():
        if "Parsed_ametadata" in line:
            rest = line.split("Parsed_ametadata", 1)[1]
            line = rest.split(": ", 1)[1] if ": " in rest else ""
        elif line.startswith("mpv "):
            continue
        line = line.strip()
        if line.startswith("frame:"):
            close()
            fields = dict(f.split(":", 1) for f in line.split() if ":" in f)
            try:
                number, when = int(fields["frame"]), float(fields.get("pts_time", "nan"))
            except ValueError:
                number, when = None, None
            values = {}
        elif line.startswith("lavfi.astats.") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
    close()
    return runs


def summary(blocks):
    """{channel: (median rms_db, median dc)} of blocks. A channel silent in
    every block is kept, its level -inf: a channel gone silent is a fault."""
    channels = sorted({ch for b in blocks for ch in b}, key=int)
    out = {}
    for ch in channels:
        rms = [b[ch][0] for b in blocks if ch in b and math.isfinite(b[ch][0])]
        dc = [b[ch][1] for b in blocks if ch in b and math.isfinite(b[ch][1])]
        if any(ch in b for b in blocks):
            out[ch] = (statistics.median(rms) if rms else -math.inf, statistics.median(dc) if dc else 0.0)
    return out


def reference(ffmpeg, path):
    """[(start, {channel: (rms_db, dc)})] of the whole file played with no
    skip: FFmpeg's own decode, through SKIP_CHAIN. Each block's start
    counted from the blocks before it, not read from its time stamp:
    RealAudio 14.4's packets are all stamped 0:00 (MediaLength.cpp,
    seekingFor())."""
    out = subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-i", path, "-vn", "-af",
                          SKIP_CHAIN + ":file=-", "-f", "null", "-"],
                         capture_output=True, text=True, timeout=CLIP_LIMIT).stdout
    runs = logged_runs(out)
    return [(n * SKIP_BLOCK / SKIP_RATE, block) for n, _, block in runs[0]] if runs else []


def between(ref, start, end):
    """The reference blocks that start from start to end (seconds)."""
    return [b for t, b in ref if start <= t <= end]


def compare(measured, wanted, when):
    """The problems of sound measured in the player against the same stretch
    of the file played with no skip."""
    problems = []
    m, w = summary(measured), summary(wanted)
    if not m:
        problems.append(f"no sound measured {when}")
    if not w:
        problems.append(f"no sound in the file {when}, played with no skip")
    if m and w:
        for ch in sorted(set(w) - set(m), key=int):
            problems.append(f"channel {ch} {when}: missing")
        for ch in sorted(set(m) - set(w), key=int):
            problems.append(f"channel {ch} {when}: not in the file")
    for ch in sorted(set(m) & set(w), key=int):
        (rm, dm), (rw, dw) = m[ch], w[ch]
        if abs(max(rm, SILENT_DB) - max(rw, SILENT_DB)) > LEVEL_SLACK:
            problems.append(f"channel {ch} {when}: {rm:.1f} dB, not {rw:.1f} dB")
        if abs(dm - dw) > DC_SLACK:
            problems.append(f"channel {ch} {when}: offset {dm:+.3f}, not {dw:+.3f}")
    return problems, m, w


def skip_one(app, ffmpeg, clip, clips_dir, log_dir, extra, skip_at=SKIP_AT, skip_by=SKIP_BY, stop_at=0):
    name = clip["name"]
    path = os.path.abspath(os.path.join(clips_dir, clip["file"]))
    # A clip takes about 2 s (one 3 s long, played to 1 s past the skip's
    # landing); none starts with less than CLIP_MIN left before --stop-at,
    # and none plays past it.
    limit = CLIP_LIMIT if not stop_at else min(CLIP_LIMIT, stop_at - time.time())
    if limit < CLIP_MIN:
        return {"name": name, "file": clip["file"], "audio_codec": clip.get("audio_codec"), "seconds": 0,
                "problems": ["not played: no time was left before --stop-at"]}
    ipc = os.path.join("/tmp" if os.path.isdir("/tmp") else tempfile.gettempdir(),
                       f"vpskip-{os.getpid()}-{next(_NUMBERS)}.sock")
    if os.path.exists(ipc):
        os.remove(ipc)
    settings = tempfile.mkdtemp(prefix="vpskip-settings-")
    cmd = [app, "--exit-on-end", "--test-hooks", "--mpv-option", f"input-ipc-server={ipc}"]
    for o in OPTIONS + extra:
        cmd += ["--mpv-option", o]
    cmd.append(path)
    r = {"name": name, "file": clip["file"], "audio_codec": clip.get("audio_codec"), "problems": []}
    log_path = os.path.join(log_dir, name + ".log")
    pos = skipped_at = landed = None   # mpv's time; when the skip was sent; where it landed
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        log.write("$ " + " ".join(cmd) + "\n")
        log.flush()
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                env=dict(APP_ENV, VP_SETTINGS_DIR=settings))
        started = time.monotonic()
        player = None
        try:
            player = Player(ipc, lambda: proc.poll() is None)
            player.send("observe_property", 1, "time-pos")
            restarted = False            # mpv restarted playback after the skip
            seen = 0
            while time.monotonic() - started < limit:
                if not player.pump(0.02):
                    break
                for when, msg in player.events[seen:]:
                    if msg.get("event") == "property-change" and msg.get("name") == "time-pos":
                        if isinstance(msg.get("data"), (int, float)):
                            pos = float(msg["data"])
                            if skipped_at is not None and landed is None and restarted:
                                landed = pos
                    elif msg.get("event") == "playback-restart" and skipped_at is not None and when > skipped_at:
                        if not restarted:
                            r["skip_took"] = round(when - skipped_at, 3)
                        restarted = True
                seen = len(player.events)
                if skipped_at is None and pos is not None and pos >= skip_at:
                    r["skip_from"] = round(pos, 3)
                    player.send("script-message", "vp-test-skip", str(skip_by))
                    skipped_at = time.monotonic()
                # Played on past what is measured after the skip (and the
                # blocks of it logged as they were filtered, ahead of play).
                if landed is not None and pos is not None and pos > landed + MEASURE_FROM + MEASURE_FOR:
                    break
        except (RuntimeError, OSError) as e:
            r["problems"].append(str(e))
        finally:
            if player:
                player.close()
            if proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            if os.path.exists(ipc):
                os.remove(ipc)
            subprocess.run(["rm", "-rf", settings])
    r["seconds"] = round(time.monotonic() - started, 2)
    with open(log_path, encoding="utf-8", errors="replace") as log:
        text = log.read()
    # A file the app can't skip through (medialength::seekingFor(): Shorten,
    # raw H.264...) plays on and says "This file can't be skipped through":
    # nothing to judge, and right only for the types that do so by design.
    clip_text = (clip.get("audio_codec") or "") + " " + (clip.get("container") or "")
    refuses = any(word in clip_text for word in REFUSES)
    if REFUSED in text:
        r["refused"] = True
        if not refuses:
            r["problems"].append("the app refused to skip in it")
        return r
    if refuses:
        r["problems"].append("the app skipped in it, though it should refuse (REFUSES)")
    if skipped_at is None:
        r["problems"].append("the clip never played to the skip's place")
        return r
    target = r["skip_from"] + skip_by
    r["landed"] = None if landed is None else round(landed, 3)
    if landed is None:
        r["problems"].append("the skip never landed (no playback restart, or no time after it)")
    elif abs(landed - target) > LAND_SLACK:
        r["problems"].append(f"the skip landed at {landed:.2f} s, not {target:.2f} s")
    # Before the skip: the filters' first run, its blocks counted from the
    # file's start. After it: their last run (made anew with the seek), its
    # blocks by their times, from MEASURE_FROM after the landing.
    runs = logged_runs(text)
    block_seconds = SKIP_BLOCK / SKIP_RATE
    before = [b for n, _, b in (runs[0] if runs else [])
              if n * block_seconds >= BEFORE_FROM and (n + 1) * block_seconds <= r["skip_from"]]
    after = []
    if landed is not None and len(runs) > 1:
        start = landed + MEASURE_FROM
        after = [b for _, t, b in runs[-1] if start <= t <= start + MEASURE_FOR]
    r["blocks"] = [len(before), len(after)]
    # The sound with no skip: FFmpeg's own decode of the file, where FFmpeg
    # reads it as the app does; else (a cue sheet, raw µ-law) the sound
    # before the skip, the steady tone.
    try:
        ref = reference(ffmpeg, path)
    except (OSError, subprocess.SubprocessError):
        ref = []
    r["unskipped_by"] = "ffmpeg" if ref else "before"
    if ref:
        problems, b, rb = compare(before, between(ref, BEFORE_FROM, r["skip_from"] - block_seconds),
                                  "before the skip")
        r["problems"] += problems
    else:
        b = rb = summary(before)
    a = ra = {}
    if landed is not None:
        start = landed + MEASURE_FROM
        problems, a, ra = compare(after, between(ref, start, start + MEASURE_FOR) if ref else before,
                                  "after the skip")
        r["problems"] += problems
    rounded = lambda d: {ch: [round(v[0], 2), round(v[1], 4)] for ch, v in d.items()}
    r["before"], r["after"] = rounded(b), rounded(a)
    r["unskipped_before"], r["unskipped_after"] = rounded(rb), rounded(ra)
    return r


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True, help="the VideoPlayer executable")
    ap.add_argument("--clips", required=True, help="folder with manifest.json")
    ap.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg, to play each clip with no skip")
    ap.add_argument("--only", default="", help="comma-separated clip names")
    ap.add_argument("--audio-only", action="store_true", help="every steady clip of sound alone (see steady())")
    ap.add_argument("--jobs", type=int, default=4, help="clips played at once")
    ap.add_argument("--out", default="", help="results as JSON")
    ap.add_argument("--logs", default="", help="the app's log of each clip (default: a temporary folder)")
    ap.add_argument("--mpv-option", action="append", default=[], help="extra NAME=VALUE for the app")
    ap.add_argument("--skip-at", type=float, default=SKIP_AT, help="skip once playback is here (s)")
    ap.add_argument("--skip-by", type=float, default=SKIP_BY, help="skip this far (s; Right is 5)")
    ap.add_argument("--stop-at", type=float, default=0,
                    help="start no clip that could still be playing at this time (seconds since 1970): "
                         "each such clip fails")
    args = ap.parse_args(argv)
    with open(os.path.join(args.clips, "manifest.json"), encoding="utf-8") as f:
        clips = json.load(f)["clips"]
    only = [n for n in args.only.split(",") if n]
    chosen = [c for c in clips if c["name"] in only or (args.audio_only and steady(c))]
    missing = sorted(set(only) - {c["name"] for c in clips})
    if missing:
        print("not in the manifest: " + ", ".join(missing))
        return 1
    if not chosen:
        print("no clips to judge")
        return 1
    log_dir = args.logs or tempfile.mkdtemp(prefix="vpskip-logs-")
    os.makedirs(log_dir, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        results = list(pool.map(lambda c: skip_one(args.app, args.ffmpeg, c, args.clips, log_dir, args.mpv_option,
                                                   args.skip_at, args.skip_by, args.stop_at), chosen))
    failed = [r for r in results if r["problems"]]
    for r in results:
        b = " ".join(f"{v[0]:.1f}dB/{v[1]:+.3f}" for v in r.get("before", {}).values())
        a = " ".join(f"{v[0]:.1f}dB/{v[1]:+.3f}" for v in r.get("after", {}).values())
        u = " ".join(f"{v[0]:.1f}dB/{v[1]:+.3f}" for v in r.get("unskipped_after", {}).values())
        verdict = "FAIL" if r["problems"] else "no skip" if r.get("refused") else "ok"
        print(f"{verdict:<7} {r['name']:<28} {r.get('audio_codec', '')[:34]:<34} "
              f"before {b:<26} after {a:<26} unskipped {u:<26} landed {r.get('landed')} in {r.get('skip_took')} s ({r['seconds']} s)"
              + ("".join("\n       " + p for p in r["problems"]) if r["problems"] else ""))
    print(f"{len(results) - len(failed)} of {len(results)} clips sound the same after a skip; logs in {log_dir}")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            json.dump(results, f, indent=2)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
