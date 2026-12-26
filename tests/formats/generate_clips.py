#!/usr/bin/env python3
"""Generate short sample clips in many video and audio formats with FFmpeg.

Each clip is 1-2 seconds of a moving colour test pattern (video) and/or a sine
tone (audio), small enough to make in CI on every run. A manifest.json next to
the clips describes each one for play_clips.py:

    {"clips": [{"name", "file", "kind": "video"|"audio", "container",
                "video_codec", "audio_codec", "display_w", "display_h",
                "duration", "note"}],
     "controls": [same fields + "control": "black"|"unplayable"|"silent"|"silent_late"|"silent_end"|"still"
                  |"still_late"|"lost_late"|"silent_start"|"ran_out"],
     "skipped": [{"name", "reason"}]}

A clip written byte by byte (offered_clips.py) may also list "file_peaks":
each channel's peak in dB, [[name, dB], ...] in FFmpeg's channel order. Once
made, the whole file is decoded with this FFmpeg and each channel's peak
measured (astats); a clip off by more than FILE_PEAK_SLACK dB in any channel
is skipped, so the script fails. That holds a click in the last samples,
which the player's own level reading can miss (it ends before them). Such a
clip may also name "file_peaks_decoder": the FFmpeg decoder that measure
needs. An FFmpeg without it (QOA came in FFmpeg 7.0; Ubuntu 24.04 has 6.1,
where the Windows check under Wine makes its clips) can't measure the file:
the clip is still made, with "file_peaks_unchecked" in the manifest saying
why, and a note. The Linux format check's FFmpeg has every one of them.

display_w/display_h are the size the picture should be shown at (after
rotation and pixel aspect ratio); play_clips.py checks the player's picture
against them. A sound clip whose blocks are long also has "block": their
length in seconds (see SOUND_SECONDS). A clip whose sound must be decoded
by one decoder alone, as a file that looks like another kind, also has
"audio_decoder": its name as mpv gives it (play_clips.py fails it on any other).

Usage:
    python3 tests/formats/generate_clips.py OUT_DIR [--ffmpeg PATH] [--only NAME,...]
        [--offered] [--jobs N]

--offered adds a sample of every other file type the app offers
(offered_clips.py: the Linux format check uses it; some of those need sox and
mpcenc besides FFmpeg), and fails if an offered type has no sample and is not
named in offered_clips.NO_SAMPLE. --jobs N makes N clips at a time (default
1: one after another).

    python3 tests/formats/generate_clips.py --check-offered

makes no clips: it only checks that every type the app offers
(src/playlist/MediaFiles.cpp) has a sample here or in offered_clips.py, or
is named in its NO_SAMPLE, and exits 1 if not.

A clip that this FFmpeg can't encode (no such encoder) is listed under
"skipped" with FFmpeg's reason, and the script fails, unless that clip is
named in --allow-skip. It also fails if fewer than --min-clips (default 20)
clips were made.

An FFmpeg call still running after --call-limit seconds (default 30) is
stuck: it is killed, named on stderr, and tried once more. A clip still not
made is skipped as above, with that reason. After --max-stuck (default 3)
stuck calls the script makes no more clips and fails.

    python3 tests/formats/generate_clips.py OUT_DIR --check-inputs [--ffmpeg PATH]

makes no clips: it exits 0 only if the clips in OUT_DIR were made from
files of the repository that are all the same now, byte for byte, and by
an FFmpeg that gives the same version line as this one (OUT_DIR/inputs.json,
written with the manifest: see InputWatch). The format check takes an
earlier run's clips only then.

    python3 tests/formats/generate_clips.py --ffmpeg-version [--ffmpeg PATH]

makes no clips: it prints the version line that inputs.json records for this
FFmpeg (the first line of `ffmpeg -version`), and exits 1 with nothing on
stdout if FFmpeg doesn't run, exits with an error or says nothing. The format
check puts this line in the clips' cache key, so clips made by another FFmpeg
are never found by their exact key.

    python3 tests/formats/generate_clips.py --check-encoders [--ffmpeg PATH]

makes no clips: it checks that this FFmpeg has every encoder the clips ask
for by name, prints the missing ones, and exits 1 if any is missing (2 if
FFmpeg doesn't run). The Mac build script uses it to pick an FFmpeg that can
make all of them (Homebrew's plain ffmpeg has no Vorbis, Theora or Speex
encoder).
"""

import argparse
import hashlib
import importlib.util
import json
import math
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

# ---- What the clips were made from ------------------------------------------
# The format check keeps the clips of one run for the next (actions/cache in
# .github/workflows/formats.yml). Its key names the runner image with its
# package list (FFmpeg, sox, mpcenc), these two scripts, and the content of
# tests/data, tests/formats/samples and MediaFiles.cpp. A run whose key
# differs only in that content (a file another test uses was added or
# changed) may still take the clips of an earlier run with the same scripts,
# but only if every file of the repository that making those clips read is
# still the same, byte for byte: inputs.json, next to the clips, lists each
# one with its SHA-256, and --check-inputs compares them with the checkout.
# It also holds the first line of `ffmpeg -version` of the FFmpeg that made
# them (on Ubuntu that names the package's own version, "8.0-1ubuntu1"), and
# the check fails if the FFmpeg it is given now says otherwise: the package
# list names FFmpeg but not its version, and the same runner image can get a
# newer or older one if its installed packages' snapshot is lost. (sox and
# mpcenc, which make a few offered clips, are still named only by the image
# and the package list.)
#
# The list is not kept by hand. Run as a script, this one watches every
# file Python opens to read (Python's audit hooks: the "open" event, which
# also covers the modules it loads, such as offered_clips.py and
# tests/data/make_spatial_sound.py), every folder it lists, and every
# argument of a program it starts that names a file, from the start of the
# script to the end of making the clips. Whatever of those lies in the
# repository, but not in the clips' own folder, is listed (a folder by the
# names in it). A module's byte code read from __pycache__ counts as its
# .py file, and the import system's own look through a folder for modules
# doesn't count as listing it.
REPO = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
INPUTS_FILE = "inputs.json"


class InputWatch:
    """Every file and folder of the repository this process reads: an
    audit hook (sys.addaudithook), installed when the script starts."""

    def __init__(self):
        self.installed = False
        self.broken = False
        self.on = True
        self.files = set()
        self.folders = set()
        self.lock = threading.Lock()

    def _in_repo(self, path):
        try:
            p = os.path.realpath(os.fsdecode(os.fspath(path)))
        except (TypeError, ValueError, OSError):
            return None
        if not p.startswith(REPO + os.sep):
            return None
        parts = p[len(REPO) + 1:].split(os.sep)
        if parts[0] == ".git":
            return None
        if "__pycache__" in parts:
            # A module's byte code, read in place of its source: the source.
            if len(parts) < 2 or parts[-2] != "__pycache__" or not parts[-1].endswith(".pyc"):
                return None
            p = os.path.join(os.path.dirname(os.path.dirname(p)), parts[-1].split(".")[0] + ".py")
        return p

    @staticmethod
    def _by_import():
        """True when Python's import system lists the folder: it looks
        through each folder of sys.path (the script's own, tests/formats,
        first) for a module, and again whenever that folder changed, as when
        it writes the __pycache__ of offered_clips.py. Which modules are found
        there is what the files listed say; the folder's names are not an
        input."""
        f = sys._getframe(2)
        while f is not None:
            if f.f_code.co_filename.startswith("<frozen importlib"):
                return True
            f = f.f_back
        return False

    def __call__(self, event, args):
        # An error here would fail whatever raised the event (an open, a
        # program's start): instead the watch counts as broken, and no list
        # is written, so these clips are never taken by a later run.
        if not self.on:
            return
        try:
            self._see(event, args)
        except Exception:  # noqa: BLE001
            self.broken = True

    def _see(self, event, args):
        if event == "open":
            path, mode, flags = args
            if path is None or isinstance(path, int):
                return
            if isinstance(mode, str):
                if "r" not in mode and "+" not in mode:
                    return                      # written only
            elif isinstance(flags, int) and flags & (os.O_WRONLY | os.O_RDWR) == os.O_WRONLY:
                return
            p = self._in_repo(path)
            if p:
                with self.lock:
                    self.files.add(p)
        elif event in ("os.listdir", "os.scandir"):
            if self._by_import():
                return
            p = self._in_repo(args[0] if args and args[0] is not None else ".")
            if p:
                with self.lock:
                    self.folders.add(p)
        elif event == "subprocess.Popen":
            for a in args[1] if isinstance(args[1], (list, tuple)) else [args[1]]:
                if isinstance(a, (str, bytes)) and os.path.exists(a):
                    p = self._in_repo(a)
                    if p:
                        with self.lock:
                            (self.folders if os.path.isdir(p) else self.files).add(p)


WATCH = InputWatch()
if __name__ == "__main__":
    sys.addaudithook(WATCH)
    WATCH.installed = True


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def folder_names(path):
    return sorted(os.listdir(path))


def ffmpeg_version(ffmpeg):
    """The first line of `ffmpeg -version` ("ffmpeg version 8.0-1ubuntu1
    Copyright ..."), or None if it doesn't run or says nothing."""
    try:
        p = subprocess.run([ffmpeg, "-hide_banner", "-version"], stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, errors="replace", timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    lines = p.stdout.splitlines()
    return lines[0].strip() if p.returncode == 0 and lines and lines[0].strip() else None


def write_inputs(out_dir, ffmpeg):
    """inputs.json in out_dir: the version line of the FFmpeg that made the
    clips (`ffmpeg`, as ffmpeg_version gave it), each file of the repository
    read while making them (path from the repository's top: SHA-256), and
    each folder listed (path: its names). Nothing is written without the
    watch, or if it broke (this module imported rather than run, an error in
    the watch): --check-inputs then fails, as it must."""
    WATCH.on = False
    if not WATCH.installed or WATCH.broken:
        print("note: no inputs.json: what the clips were made from was not watched in full")
        return
    own = os.path.realpath(out_dir) + os.sep
    with WATCH.lock:
        files = {p for p in WATCH.files | {os.path.realpath(__file__)} if not p.startswith(own)}
        folders = {p for p in WATCH.folders if not (p + os.sep).startswith(own)}
    rel = lambda p: os.path.relpath(p, REPO).replace(os.sep, "/")   # noqa: E731
    record = {"ffmpeg": ffmpeg,
              "files": {rel(p): file_sha256(p) if os.path.isfile(p) else None for p in sorted(files)},
              "folders": {rel(p): folder_names(p) if os.path.isdir(p) else None for p in sorted(folders)}}
    with open(os.path.join(out_dir, INPUTS_FILE), "w", encoding="utf-8") as f:
        json.dump(record, f, indent=1)


def check_inputs(out_dir, ffmpeg):
    """0 if out_dir/inputs.json lists what the clips were made from, every
    file and folder in it is as it was then, and `ffmpeg` gives the version
    line of the FFmpeg that made them (else 1, saying what differs)."""
    try:
        with open(os.path.join(out_dir, INPUTS_FILE), encoding="utf-8") as f:
            record = json.load(f)
        files, folders = record["files"], record["folders"]
    except (OSError, ValueError, KeyError, TypeError) as e:
        print(f"clips in {out_dir}: no list of what they were made from ({type(e).__name__}: {e})")
        return 1
    differ = []
    made_by, now_by = record.get("ffmpeg"), ffmpeg_version(ffmpeg)
    if not made_by or now_by != made_by:
        differ.append(f"FFmpeg: made by {made_by or '(not recorded)'!r}, now {now_by or '(does not run)'!r}")
    for name, sha in files.items():
        p = os.path.join(REPO, *name.split("/"))
        now = file_sha256(p) if os.path.isfile(p) else None
        if now != sha:
            differ.append(f"{name}: {'changed' if now and sha else 'gone' if sha else 'new'}")
    for name, names in folders.items():
        p = os.path.join(REPO, *name.split("/"))
        if (folder_names(p) if os.path.isdir(p) else None) != names:
            differ.append(f"{name}/: its files changed")
    if not files or differ:
        print(f"clips in {out_dir}: made from {len(files)} files and {len(folders)} folders of the "
              f"repository; {len(differ)} differ now: " + ("; ".join(differ[:10]) or "(no files listed)"))
        return 1
    print(f"clips in {out_dir}: the {len(files)} files and {len(folders)} folders of the repository "
          f"they were made from are the same now, and so is FFmpeg ({now_by})")
    return 0


# Moving, colourful pattern: never black, so a black frame means a fault.
# (testsrc2 rounds odd sizes down; scale afterwards for an odd-sized clip.)
def vsrc(w, h, rate=25, dur=2.0):
    return ["-f", "lavfi", "-i", f"testsrc2=size={w}x{h}:rate={rate}:duration={dur}"]


# How long each audio-only clip lasts: the ones this script makes the sound
# of, the MIDI and tracker music (as many notes or rows), and the ready-made
# sound samples (samples/make_samples.sh; not LC3, which must be refused).
# A sound file that
# stops short is judged by the time it took to play, and that time is
# loose by about 0.35 s of mpv's position lag (play_clips.py,
# HOLD_ALLOWANCE) and by what mpv plays out at the end answering nothing:
# on a 1 s clip that was over a third of it, so a player whose position
# stood still at 0.4 s, or that went quiet 0.3 s before it said the file
# ended, passed. On 3 s clips the same slack is an eighth, and such a
# player fails. Each extra second adds about 1 s / 6 lanes per clip to the
# Linux check (about 20 s in all for ~60 sound clips; about 2 s more for
# the eleven MIDI, tracker, AMR-WB and IAMF clips, which were 1-1.9 s and
# let such a player pass from the start). play_clips_test.py checks every
# sound clip's limits against its length (check_limits).
SOUND_SECONDS = 3.0
# A few sound files come in long blocks, and mpv's position on them stands
# still for up to a block while it plays, then it plays out up to about a
# block at the end answering nothing: the check allows each such clip that
# much more (its "block", in seconds, below; play_clips.py, block_limits).
# That looseness is a block or two, whatever the clip's length, so these
# clips are longer, to keep it to the same share of the clip as on the
# others: a player that stands still, then goes quiet before it says the
# file ended, fails unless it was seen past about a quarter of the clip.
# The blocks, from mpv 0.37 / FFmpeg 6.1 on 2 cores beside four CPU hogs
# (the most its position fell behind, and the most it played out at the
# end): TTA's frames are 1.04 s (1.04 s, 1.00 s); WavPack's blocks 0.5 s
# (0.49 s, 0.58 s); a WAV file of 8-bit or A-law sound at 8 kHz is read in
# 4096-byte packets, 0.512 s (0.52 s, 0.52 s). Every other sound sample
# fell behind 0.12 s at most and played out 0.22 s at most (musepack and
# IMA ADPCM come in long packets too, but their decoders split them).
TTA_FRAME = 1.045
TTA_SECONDS = 6.0
WAVPACK_BLOCK = 0.5
WAV_8K_PACKET = 0.512
LONG_BLOCK_SECONDS = 4.0
COVER_RATE = f"1/{SOUND_SECONDS + 1:g}"   # a cover picture's frame rate (below)


def asrc(rate=48000, dur=2.0, freq=440, layout="stereo"):
    return ["-f", "lavfi", "-i",
            f"sine=frequency={freq}:sample_rate={rate}:duration={dur},"
            f"aformat=channel_layouts={layout}"]


def test_data(name):
    """The bytes of a file in tests/data (one not made with FFmpeg)."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", name), "rb") as f:
        return f.read()


# MIDI: half a beat per note at 120 bpm, so 4 notes a second.
MIDI_NOTES_SECONDS = 2.0


def midi_file(seconds):
    """A Standard MIDI file (format 0, 96 ticks a beat, 120 bpm) that plays
    a piano scale from C4, one note every half beat (0.25 s), for `seconds`."""
    scale = [60, 62, 64, 65, 67, 69, 71, 72]               # C4 D4 E4 F4 G4 A4 B4 C5
    track = bytes.fromhex("00c000")                         # piano
    for i in range(round(seconds * 4)):
        note = scale[i % len(scale)]
        track += bytes([0x00, 0x90, note, 0x64, 0x30, 0x80, note, 0x00])   # on, half a beat later off
    track += bytes.fromhex("00ff2f00")                      # end of track
    return (bytes.fromhex("4d54686400000006000000010060")   # MThd: format 0, 1 track, 96 ticks/beat
            + b"MTrk" + len(track).to_bytes(4, "big") + track)


# Tracker music: rows of 6 ticks at 125 BPM, 0.12 s each.
TRACKER_ROWS = 25


def tune_mod(rows):
    """tests/data/make_tune_mod.py's tracker tune, `rows` rows long."""
    spec = importlib.util.spec_from_file_location(
        "make_tune_mod", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "make_tune_mod.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.tune_mod(rows)


def spatial_sound():
    """tests/data/make_spatial_sound.py: stand-ins for newer iPhones'
    spatial sound (an APAC track first, then stereo AAC)."""
    spec = importlib.util.spec_from_file_location(
        "make_spatial_sound",
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "make_spatial_sound.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# The IAMF 5.1 samples' channels, in the order they reach the output
# (FFmpeg's), each with the peak its tone was made at (samples/
# make_samples.sh: a 300 Hz tone in the front left at -14 dB, 500 Hz in the
# front right at -18, 700 Hz in the centre at -22, 60 Hz in the LFE at -26,
# 1100 Hz in the left surround at -30, 1300 Hz in the right at -34).
IAMF_51_PEAKS = [["FL", -14], ["FR", -18], ["FC", -22], ["LFE", -26], ["SL", -30], ["SR", -34]]
# The IAMF sample whose base layer asks for an output gain (samples/
# make_samples.sh, audio_iamf_gain_mp4.mp4): a 3.1.2 base layer whose front
# left and top front pair the decoder must raise by IAMF_GAIN_DB. Each
# channel's peak at the output, as AOM's reference decoder (libiamf) renders
# the file's base layout: its tone's level (the sine source's 1/8, -18.06 dB,
# then 300 Hz +4 dB in FL, 500 Hz 0 in FR, 700 Hz -4 in FC, 60 Hz -8 in the
# LFE, 1500 Hz -6 in TFL, 1700 Hz -10 in TFR), plus the gain in FL, TFL and
# TFR. FLAC, so nothing moves a peak: the format check holds each channel to
# IAMF_GAIN_SLACK, and a gain that is missing, or off by more than that,
# fails it.
IAMF_GAIN_DB = 4.5
IAMF_GAIN_CHANNELS = ["FL", "TFL", "TFR"]
IAMF_GAIN_PEAKS = [["FL", -9.56], ["FR", -18.06], ["FC", -22.06], ["LFE", -26.06], ["TFL", -19.56], ["TFR", -23.56]]
IAMF_GAIN_SLACK = 0.3


def sample(name):
    """The bytes of a ready-made sample in tests/formats/samples: a format
    that FFmpeg can play but not make (or only with an encoder that the
    machines making the clips don't have). samples/README.md says how each
    was made."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "samples", name), "rb") as f:
        return f.read()


# ---- DSD (Super Audio CD) files, written byte by byte ------------------------
# No FFmpeg can encode DSD, so these two are made here: a 441 Hz tone at
# -6 dB, through a second-order delta-sigma modulator as in a DSD recorder,
# at DSD64 (2.8224 MHz, 1 bit). 2822400 / 441 = 6400 bits make one period, so
# one settled period is made and repeated (about 0.1 s in Python).
DSD64 = 2822400


def dsd_bits(seconds, freq=441):
    per = DSD64 // freq
    i1 = i2 = 0.0
    y = 1.0
    period = []
    for n in range(per * 3):                # two periods to settle, then one kept
        x = 0.5 * math.sin(2 * math.pi * n / per)
        i1 += x - y
        i2 += i1 - y
        y = 1.0 if i2 >= 0 else -1.0
        if n >= per * 2:
            period.append(1 if y > 0 else 0)
    total = int(DSD64 * seconds)
    return (period * (total // per + 1))[:total]


def pack_bits(bits, lsb_first):
    weights = [1 << k for k in range(8)] if lsb_first else [0x80 >> k for k in range(8)]
    return bytes(sum(w for w, b in zip(weights, bits[i:i + 8]) if b) for i in range(0, len(bits), 8))


def dsf_file(seconds=1.0, channels=2):
    """Sony's DSD stream file (.dsf): 4096-byte blocks per channel, each
    channel's bytes least significant bit first."""
    bits = dsd_bits(seconds)
    ch = pack_bits(bits, lsb_first=True)
    block = 4096
    nblocks = -(-len(ch) // block)
    ch += b"\0" * (nblocks * block - len(ch))
    data = b"".join(ch[i * block:(i + 1) * block] * channels for i in range(nblocks))
    # version 1, format 0 (raw DSD), channel type (2: stereo), channels,
    # rate, 1 bit, samples per channel, block size, reserved
    fmt = struct.pack("<4sQIIIIIIQII", b"fmt ", 52, 1, 0, 2 if channels == 2 else 1, channels,
                      DSD64, 1, len(bits), block, 0)
    body = fmt + struct.pack("<4sQ", b"data", 12 + len(data)) + data
    return struct.pack("<4sQQQ", b"DSD ", 28, 28 + len(body), 0) + body


def dff_file(seconds=1.0, channels=2):
    """Philips' DSDIFF file (.dff): one uncompressed DSD chunk, the channels'
    bytes interleaved, most significant bit first; big-endian chunk sizes."""
    ch = pack_bits(dsd_bits(seconds), lsb_first=False)
    data = bytes(b for byte in ch for b in (byte,) * channels)

    def chunk(cid, body):
        return cid + struct.pack(">Q", len(body)) + body + (b"\0" if len(body) % 2 else b"")
    names = [b"SLFT", b"SRGT"] if channels == 2 else [b"C   "]
    prop = b"SND " + chunk(b"FS  ", struct.pack(">I", DSD64)) \
        + chunk(b"CHNL", struct.pack(">H", channels) + b"".join(names)) \
        + chunk(b"CMPR", b"DSD " + bytes([14]) + b"not compressed" + b"\0")
    return chunk(b"FRM8", b"DSD " + chunk(b"FVER", struct.pack(">I", 0x01050000))
                 + chunk(b"PROP", prop) + chunk(b"DSD ", data))


def dts_14bit_wav(out, tmp):
    """A WAV ripped from a DTS music CD as most were mastered: the DTS frames
    (FFmpeg's, in {tmp}: 16-bit big-endian words, 1792-byte frames at
    1234.8 kbit/s) cut into 14-bit pieces, each sign-extended to a 16-bit
    little-endian CD sample, so 1792 bytes fill 1024 words, 512 stereo
    samples, a frame's length. The DTS sync 7FFE8001 becomes 1FFF E800 07Fx,
    and the sound looks like quiet CD audio: a player that takes it for PCM
    plays noise."""
    with open(tmp, "rb") as f:
        dts = f.read()
    if not dts or len(dts) % 1792:
        raise ValueError(f"{len(dts)} bytes of DTS: not whole 1792-byte frames (bit rate 1234.8 kbit/s at 44.1 kHz)")
    words = bytearray()
    for i in range(0, len(dts), 7):              # 56 bits: four 14-bit words
        group = int.from_bytes(dts[i:i + 7], "big")
        for shift in (42, 28, 14, 0):
            w = (group >> shift) & 0x3FFF
            words += (w | 0xC000 if w & 0x2000 else w).to_bytes(2, "little")
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16)   # PCM, 2 ch, 44.1 kHz, 16-bit
    with open(out, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(words)) + b"WAVE"
                + b"fmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(words)) + words)


def xavc_brand(out, tmp):
    """Sony's XAVC S MP4: the QuickTime file FFmpeg wrote in {tmp} (H.264
    and 'twos' PCM, which its MP4 writer refuses), with the file type box
    of Sony's cameras: brand XAVC, compatible with XAVC and mp42 (the same
    20 bytes as QuickTime's, so nothing after it moves)."""
    with open(tmp, "rb") as f:
        data = bytearray(f.read())
    if data[4:12] != b"ftypqt  " or int.from_bytes(data[0:4], "big") != 20:
        raise ValueError(f"unexpected QuickTime file type box: {bytes(data[0:20])!r}")
    data[8:20] = b"XAVC" + (0x01001F20).to_bytes(4, "big") + b"XAVC"
    data[0:4] = (24).to_bytes(4, "big")
    data[20:20] = b"mp42"      # one more compatible brand
    # Every chunk offset (stco/co64, in moov/trak/mdia/minf/stbl) moves by
    # the 4 bytes added.
    def walk(start, end):
        while start + 8 <= end:
            size = int.from_bytes(data[start:start + 4], "big")
            kind = bytes(data[start + 4:start + 8])
            if size < 8:
                raise ValueError(f"box {kind!r} of size {size}")
            if kind in (b"moov", b"trak", b"mdia", b"minf", b"stbl"):
                walk(start + 8, start + size)
            elif kind in (b"stco", b"co64"):
                width = 4 if kind == b"stco" else 8
                count = int.from_bytes(data[start + 12:start + 16], "big")
                for k in range(count):
                    p = start + 16 + k * width
                    data[p:p + width] = (int.from_bytes(data[p:p + width], "big") + 4).to_bytes(width, "big")
            start += size
    walk(0, len(data))
    with open(out, "wb") as f:
        f.write(data)


def append_tmp(out, tmp):
    """Puts the file FFmpeg wrote in {tmp} after {out}: two Ogg streams one
    after the other make a chained Ogg file."""
    with open(tmp, "rb") as f, open(out, "ab") as o:
        o.write(f.read())


# A Video CD's track as it lies on the disc and as copying it from the disc
# gives it (MPEGAV/AVSEQ01.DAT): RIFF "CDXA", a 16-byte "fmt " chunk of the
# disc's XA attributes, then "data": every 2352-byte raw sector whole, each
# a 12-byte sync, its address on the disc (minutes, seconds, sectors, in
# BCD, mode 2), an 8-byte subheader (file, channel, submode: 0x62 a video
# sector, 0x64 an audio one, the same twice), 2324 bytes of the MPEG-1
# program stream (FFmpeg's "vcd" target writes packs of that size), and a
# 4-byte check that nothing reads back. FFmpeg's MPEG-PS reader skips the
# rest of each sector as it looks for the next pack.
def wrap_vcd_dat(out, tmp):
    with open(tmp, "rb") as f:
        mpeg = f.read()
    if len(mpeg) % 2324:
        raise ValueError(f"the VCD stream is {len(mpeg)} bytes, not whole 2324-byte packs")

    def bcd(n):
        return (n // 10) << 4 | n % 10

    sectors = []
    for i in range(len(mpeg) // 2324):
        pack = mpeg[i * 2324:(i + 1) * 2324]
        at = 375 + i   # the sector's place on the disc: past the 2 s pregap and the disc's first track
        sid = pack[15] if pack.startswith(b"\x00\x00\x01\xba") else 0
        submode = 0x62 if sid == 0xE0 else 0x64 if 0xC0 <= sid <= 0xDF else 0x60
        sectors.append(b"\x00" + b"\xff" * 10 + b"\x00" + bytes([bcd(at // 4500), bcd(at // 75 % 60), bcd(at % 75), 2])
                       + bytes([1, 1, submode, 0]) * 2 + pack + bytes(4))
    data = b"".join(sectors)
    xa = struct.pack(">HHH", 0, 0, 0x0D55) + b"XA" + bytes([1]) + bytes(7)   # owner, permissions, "XA", file 1
    body = b"CDXA" + b"fmt " + struct.pack("<I", len(xa)) + xa + b"data" + struct.pack("<I", len(data)) + data
    with open(out, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body)) + body)


def id3v2_tag(title):
    """An ID3v2.3 tag holding a title (TIT2), as taggers put in front of a file."""
    text = b"\x00" + title.encode("latin-1")
    frame = b"TIT2" + struct.pack(">I", len(text)) + b"\0\0" + text
    size = len(frame)
    syncsafe = bytes([(size >> 21) & 0x7F, (size >> 14) & 0x7F, (size >> 7) & 0x7F, size & 0x7F])
    return b"ID3\x03\x00\x00" + syncsafe + frame


def flac_picture_b64(jpeg):
    """A FLAC picture block (front cover, JPEG) in base64: an Ogg Vorbis or
    Opus file's METADATA_BLOCK_PICTURE comment."""
    import base64
    mime = b"image/jpeg"
    block = (struct.pack(">II", 3, len(mime)) + mime + struct.pack(">I", 0)
             + struct.pack(">IIIII", 300, 300, 24, 0, len(jpeg)) + jpeg)
    return base64.b64encode(block).decode("ascii")


def written_an_hour_ago(out, tmp):
    """Dates {out} an hour back, as a download that finished then: the app
    reads a file written to in the last 10 s as it is, since it may still
    be coming in (src/player/TsJoins.h, kStillWritingMs), and the format
    check plays the clips seconds after they are made."""
    then = time.time() - 3600
    os.utime(out, (then, then))


# VP8 (libvpx) is encoded on one thread ("-threads", "1", here and in
# offered_clips.py). Its encoder threads wait for each other by spinning:
# with the clips made four at a time beside the app's compile, as the format
# check does, webm_vp8_vorbis took 5.0 CPU-s instead of 0.2, and the five
# VP8 clips 11.1 CPU-s instead of 0.5 (Ubuntu 26.04, 4 cores, 16 December
# 2026). The bitstream is VP8 either way; one thread is as fast alone.
X264 = ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv420p"]
X265 = ["-c:v", "libx265", "-preset", "ultrafast", "-crf", "34", "-x265-params", "log-level=error"]
AAC = ["-c:a", "aac", "-b:a", "64k"]
# Raw AAC (ADTS) holds no length: the player estimates one from the bitrate
# of its first frames. FFmpeg 9's AAC encoder (the Mac's clip FFmpeg is 9.1,
# scripts/local/build-macos.sh) starts near half its bitrate and rises, so a
# 3 s clip is estimated at 3.36 s, past the format check's LENGTH_SLACK
# (play_clips.py). Its fast coder spends evenly from the first frame: 3.08 s
# there, 3.10 s with Ubuntu 24.04's FFmpeg 6.1.
AAC_RAW = AAC + ["-aac_coder", "fast"]

# Fields: name, file, container, vc/ac (video/audio codec as shown in the
# report), kind ("audio" for audio-only), size (display w, h), dur (seconds,
# default 2.0; must match the durations in args), args.
# `args` are FFmpeg arguments between "-y" and the output file. Inputs come
# first (video then audio); -shortest keeps the streams the same length.
CLIPS = [
    # ---- video ------------------------------------------------------------
    dict(name="mp4_h264_aac", file="mp4_h264_aac.mp4", container="MP4", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC + ["-movflags", "+faststart"]),
    dict(name="mp4_hevc_aac", file="mp4_hevc_aac.mp4", container="MP4", vc="HEVC (H.265)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-tag:v", "hvc1"] + AAC),
    dict(name="mp4_hevc10_aac", file="mp4_hevc10_aac.mp4", container="MP4", vc="HEVC Main 10 (10-bit)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-pix_fmt", "yuv420p10le", "-tag:v", "hvc1"] + AAC),
    dict(name="mp4_av1_aac", file="mp4_av1_aac.mp4", container="MP4", vc="AV1", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p"] + AAC),
    dict(name="mov_h264_aac", file="mov_h264_aac.mov", container="QuickTime MOV", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC),
    dict(name="mov_prores_pcm", dur=1.0, file="mov_prores_pcm.mov", container="QuickTime MOV", vc="Apple ProRes 422", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "prores_ks", "-profile:v", "2", "-c:a", "pcm_s16le"]),
    dict(name="mkv_vp9_opus", file="mkv_vp9_opus.mkv", container="Matroska MKV", vc="VP9", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_av1_opus", file="mkv_av1_opus.mkv", container="Matroska MKV", vc="AV1", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_h264_flac", file="mkv_h264_flac.mkv", container="Matroska MKV", vc="H.264", ac="FLAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + ["-c:a", "flac"]),
    dict(name="mkv_hevc_ac3", file="mkv_hevc_ac3.mkv", container="Matroska MKV", vc="HEVC (H.265)", ac="Dolby Digital AC-3 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X265 + ["-c:a", "ac3", "-b:a", "192k"]),
    dict(name="webm_vp8_vorbis", file="webm_vp8_vorbis.webm", container="WebM", vc="VP8", ac="Vorbis",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-threads", "1", "-b:v", "300k", "-c:a", "libvorbis", "-q:a", "2"]),
    dict(name="webm_vp9_opus_odd", file="webm_vp9_opus_odd.webm", container="WebM", vc="VP9, odd size 333x187", ac="Opus",
         size=(333, 187), args=vsrc(334, 188) + asrc() + ["-vf", "scale=333:187","-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "200k", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="avi_mpeg4_mp3", file="avi_mpeg4_mp3.avi", container="AVI", vc="MPEG-4 Part 2 (XviD tag)", ac="MP3",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "mpeg4", "-q:v", "6", "-vtag", "XVID", "-c:a", "libmp3lame", "-b:a", "96k"]),
    dict(name="avi_mjpeg_pcm", dur=1.0, file="avi_mjpeg_pcm.avi", container="AVI", vc="Motion JPEG", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "mjpeg", "-q:v", "8", "-pix_fmt", "yuvj420p", "-c:a", "pcm_s16le"]),
    dict(name="wmv_wmv2_wma", file="wmv_wmv2_wma.wmv", container="Windows Media (ASF)", vc="WMV 8 (wmv2)", ac="WMA 2",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "wmv2", "-b:v", "500k", "-c:a", "wmav2", "-b:a", "64k"]),
    dict(name="flv_flv1_mp3", file="flv_flv1_mp3.flv", container="Flash Video FLV", vc="Sorenson Spark (flv1)", ac="MP3",
         size=(320, 240), args=vsrc(320, 240) + asrc(rate=44100) + ["-c:v", "flv", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "64k"]),
    dict(name="flv_h264_aac", file="flv_h264_aac.flv", container="Flash Video FLV", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc(rate=44100) + X264 + AAC),
    dict(name="ts_h264_aac", file="ts_h264_aac.ts", container="MPEG-TS", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC + ["-f", "mpegts"]),
    dict(name="m2ts_hevc_ac3", file="m2ts_hevc_ac3.m2ts", container="MPEG-TS (Blu-ray .m2ts)", vc="HEVC (H.265)", ac="AC-3",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-c:a", "ac3", "-b:a", "128k", "-mpegts_m2ts_mode", "1", "-f", "mpegts"]),
    dict(name="mpg_mpeg2_mp2_dvd", file="mpg_mpeg2_mp2_dvd.mpg", container="MPEG-2 Program Stream", vc="MPEG-2, 720x480 anamorphic 16:9", ac="MPEG Layer II",
         size=(853, 480), args=vsrc(720, 480, rate=30) + asrc() + ["-c:v", "mpeg2video", "-q:v", "6", "-aspect", "16:9", "-c:a", "mp2", "-b:a", "128k", "-f", "vob"]),
    dict(name="3gp_h263_aac", file="3gp_h263_aac.3gp", container="3GP (mobile)", vc="H.263", ac="AAC mono",
         size=(176, 144), args=vsrc(176, 144, rate=15) + asrc(rate=22050, layout="mono") + ["-c:v", "h263", "-q:v", "8", "-c:a", "aac", "-b:a", "32k"]),
    dict(name="ogv_theora_vorbis", file="ogv_theora_vorbis.ogv", container="Ogg OGV", vc="Theora", ac="Vorbis",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2"]),
    dict(name="mp4_h264_portrait", file="mp4_h264_portrait.mp4", container="MP4", vc="H.264, portrait 360x640 (phone video)", ac="AAC",
         size=(360, 640), args=vsrc(360, 640, rate=30) + asrc() + X264 + AAC),
    dict(name="mp4_h264_rotated90", file="mp4_h264_rotated90.mp4", container="MP4", vc="H.264, 640x360 stored, rotated 90° by metadata", ac="AAC",
         size=(360, 640), pre="rotate", args=vsrc(640, 360) + asrc() + X264 + AAC),
    dict(name="mp4_h264_4k60", dur=1.0, file="mp4_h264_4k60.mp4", container="MP4", vc="H.264, 4K 3840x2160 60 fps", ac="AAC",
         size=(3840, 2160), args=vsrc(3840, 2160, rate=60, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libx264", "-preset", "ultrafast", "-crf", "40", "-pix_fmt", "yuv420p"] + AAC),
    dict(name="mkv_hevc_4k", dur=1.0, file="mkv_hevc_4k.mkv", container="Matroska MKV", vc="HEVC, 4K 3840x2160 10-bit", ac="Opus",
         size=(3840, 2160), args=vsrc(3840, 2160, rate=24, dur=1.0) + asrc(dur=1.0) + X265 + ["-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mp4_h264_noaudio", file="mp4_h264_noaudio.mp4", container="MP4", vc="H.264, no sound track", ac="(none)",
         size=(640, 360), args=vsrc(640, 360) + X264 + ["-an"]),
    dict(name="mp4_h264_10bit", file="mp4_h264_10bit.mp4", container="MP4", vc="H.264 High 10 (10-bit)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv420p10le"] + AAC),
    dict(name="mkv_hevc10_hdr10", file="mkv_hevc10_hdr10.mkv", container="Matroska MKV", vc="HEVC 10-bit HDR10 (PQ, BT.2020)", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265[:-2] + [
             "-x265-params", "log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:"
             "master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):max-cll=1000,400:hdr10=1",
             "-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_h264_eac3", file="mkv_h264_eac3.mkv", container="Matroska MKV", vc="H.264", ac="Dolby Digital Plus E-AC-3 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X264 + ["-c:a", "eac3", "-b:a", "192k"]),
    dict(name="mkv_h264_dts", file="mkv_h264_dts.mkv", container="Matroska MKV", vc="H.264", ac="DTS 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X264 + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k"]),
    dict(name="mkv_h264_aac_srt", file="mkv_h264_aac_srt.mkv", container="Matroska MKV", vc="H.264, with an SRT subtitle track (marked default)", ac="AAC",
         size=(640, 360), subtitle="Subtitle test line", files={"subs.srt": "1\n00:00:00,000 --> 00:00:02,000\nSubtitle test line\n"},
         args=vsrc(640, 360) + asrc() + ["-i", "{dir}/subs.srt", "-map", "0:v", "-map", "1:a", "-map", "2:s"] + X264 + AAC + ["-c:s", "srt", "-disposition:s:0", "default"]),
    dict(name="ts_mpeg2_interlaced", file="ts_mpeg2_interlaced.ts", container="MPEG-TS (DVB TV recording)", vc="MPEG-2, 720x576 interlaced, 4:3", ac="MPEG Layer II",
         size=(768, 576), args=vsrc(720, 576) + asrc() + ["-vf", "interlace", "-c:v", "mpeg2video", "-flags", "+ildct+ilme", "-q:v", "6", "-aspect", "4:3", "-c:a", "mp2", "-b:a", "128k", "-f", "mpegts"]),
    # ---- audio only -------------------------------------------------------
    dict(name="audio_mp3", dur=SOUND_SECONDS, file="audio_mp3.mp3", container="MP3", ac="MP3", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k"]),
    dict(name="audio_m4a_aac", dur=SOUND_SECONDS, file="audio_m4a_aac.m4a", container="MPEG-4 audio M4A", ac="AAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + AAC),
    dict(name="audio_aac_adts", dur=SOUND_SECONDS, file="audio_aac_adts.aac", container="raw AAC (ADTS)", ac="AAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + AAC_RAW + ["-f", "adts"]),
    dict(name="audio_m4a_alac", dur=SOUND_SECONDS, file="audio_m4a_alac.m4a", container="MPEG-4 audio M4A", ac="Apple Lossless (ALAC)", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "alac"]),
    dict(name="audio_flac", dur=SOUND_SECONDS, file="audio_flac.flac", container="FLAC", ac="FLAC", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "flac"]),
    dict(name="audio_flac_24bit_96k", dur=SOUND_SECONDS, file="audio_flac_24bit_96k.flac", container="FLAC", ac="FLAC 24-bit 96 kHz (hi-res)", kind="audio",
         args=asrc(rate=96000, dur=SOUND_SECONDS) + ["-c:a", "flac", "-sample_fmt", "s32"]),
    dict(name="audio_wav", dur=SOUND_SECONDS, file="audio_wav.wav", container="WAV", ac="PCM 16-bit", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "pcm_s16le"]),
    dict(name="audio_aiff", dur=SOUND_SECONDS, file="audio_aiff.aiff", container="AIFF", ac="PCM 16-bit big-endian", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "pcm_s16be"]),
    dict(name="audio_ogg_vorbis", dur=SOUND_SECONDS, file="audio_ogg_vorbis.ogg", container="Ogg", ac="Vorbis", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libvorbis", "-q:a", "3"]),
    dict(name="audio_opus", dur=SOUND_SECONDS, file="audio_opus.opus", container="Ogg Opus", ac="Opus", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libopus", "-b:a", "64k"]),
    dict(name="audio_wma", dur=SOUND_SECONDS, file="audio_wma.wma", container="Windows Media Audio (ASF)", ac="WMA 2", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "wmav2", "-b:a", "96k"]),
    dict(name="audio_ac3", dur=SOUND_SECONDS, file="audio_ac3.ac3", container="raw AC-3", ac="Dolby Digital AC-3 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "ac3", "-b:a", "192k"]),
    dict(name="audio_eac3", dur=SOUND_SECONDS, file="audio_eac3.eac3", container="raw E-AC-3", ac="Dolby Digital Plus E-AC-3 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "eac3", "-b:a", "192k"]),
    dict(name="audio_dts", dur=SOUND_SECONDS, file="audio_dts.dts", container="raw DTS", ac="DTS 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k"]),
    dict(name="audio_mka_opus", dur=SOUND_SECONDS, file="audio_mka_opus.mka", container="Matroska audio MKA", ac="Opus", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libopus", "-b:a", "64k"]),
] + [dict(c, rare=True) for c in [
    # ---- rarer files: the ones that commonly trip players up ---------------
    # Small (320x180 unless the format fixes the size) and 1 s long (sound
    # alone: SOUND_SECONDS), so the extra clips add little time to the run.
    # HDR and high bit depth
    dict(name="mp4_hevc10_hlg", dur=1.0, file="mp4_hevc10_hlg.mp4", container="MP4", vc="HEVC 10-bit HLG (broadcast HDR)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265[:-2] + [
             "-x265-params", "log-level=error:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc",
             "-color_primaries", "bt2020", "-color_trc", "arib-std-b67", "-colorspace", "bt2020nc",
             "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1"] + AAC),
    dict(name="mp4_hevc10_hdr10", dur=1.0, file="mp4_hevc10_hdr10.mp4", container="MP4", vc="HEVC 10-bit HDR10 (PQ, BT.2020)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265[:-2] + [
             "-x265-params", "log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:"
             "master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):max-cll=1000,400:hdr10=1",
             "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1"] + AAC),
    dict(name="webm_vp9_10bit", dur=1.0, file="webm_vp9_10bit.webm", container="WebM", vc="VP9 profile 2 (10-bit)", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "200k", "-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="webm_av1_opus", dur=1.0, file="webm_av1_opus.webm", container="WebM", vc="AV1", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_av1_10bit", dur=1.0, file="mkv_av1_10bit.mkv", container="Matroska MKV", vc="AV1 10-bit", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    # Chroma formats hardware decoders refuse (the player must fall back)
    dict(name="mp4_h264_444", dur=1.0, file="mp4_h264_444.mp4", container="MP4", vc="H.264 High 4:4:4", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv444p"] + AAC),
    dict(name="mov_h264_422_10bit", dur=1.0, file="mov_h264_422_10bit.mov", container="QuickTime MOV", vc="H.264 4:2:2 10-bit (camera)", ac="PCM 24-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv422p10le", "-c:a", "pcm_s24le"]),
    dict(name="mkv_hevc_444", dur=1.0, file="mkv_hevc_444.mkv", container="Matroska MKV", vc="HEVC 4:4:4 (screen recording)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265 + ["-pix_fmt", "yuv444p"] + AAC),
    # Transparency
    dict(name="webm_vp9_alpha", dur=1.0, file="webm_vp9_alpha.webm", container="WebM", vc="VP9 with transparency (alpha)", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-vf", "format=yuva420p,geq=lum='p(X,Y)':cb='p(X,Y)':cr='p(X,Y)':a='if(lt(X,W/2),255,160)'",
             "-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mov_prores4444_alpha", dur=1.0, file="mov_prores4444_alpha.mov", container="QuickTime MOV", vc="Apple ProRes 4444 with alpha", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-pix_fmt", "yuva444p10le", "-c:v", "prores_ks", "-profile:v", "4", "-c:a", "pcm_s16le"]),
    # Professional and archival
    dict(name="mxf_dnxhr_pcm", dur=1.0, file="mxf_dnxhr_pcm.mxf", container="MXF (broadcast/editing)", vc="Avid DNxHR LB", ac="PCM 16-bit",
         size=(640, 360), args=vsrc(640, 360, dur=1.0) + asrc(dur=1.0) + ["-c:v", "dnxhd", "-profile:v", "dnxhr_lb", "-pix_fmt", "yuv422p", "-c:a", "pcm_s16le"]),
    dict(name="mkv_ffv1_flac", dur=1.0, file="mkv_ffv1_flac.mkv", container="Matroska MKV", vc="FFV1 (lossless, archives)", ac="FLAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "ffv1", "-c:a", "flac"]),
    dict(name="dv_pal", dur=1.0, file="dv_pal.dv", container="DV (camcorder tape)", vc="DV, 720x576 PAL 4:3", ac="PCM 16-bit",
         size=(768, 576), args=vsrc(720, 576, dur=1.0) + asrc(dur=1.0) + ["-c:v", "dvvideo", "-pix_fmt", "yuv420p", "-chroma_sample_location", "topleft", "-aspect", "4:3", "-c:a", "pcm_s16le", "-f", "dv"]),
    # TV and disc
    dict(name="ts_h264_interlaced", dur=1.0, file="ts_h264_interlaced.ts", container="MPEG-TS (HD TV recording)", vc="H.264, 720x576 interlaced", ac="MPEG Layer II",
         size=(720, 576), args=vsrc(720, 576, dur=1.0) + asrc(dur=1.0) + ["-vf", "interlace", "-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-flags", "+ildct+ilme", "-x264-params", "tff=1", "-pix_fmt", "yuv420p", "-c:a", "mp2", "-b:a", "128k", "-f", "mpegts"]),
    dict(name="vob_mpeg2_ac3", dur=1.0, file="VTS_01_1.VOB", container="DVD VOB file", vc="MPEG-2, 720x480 NTSC interlaced 16:9", ac="AC-3",
         size=(853, 480), args=vsrc(720, 480, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + ["-vf", "interlace", "-c:v", "mpeg2video", "-flags", "+ildct+ilme", "-b:v", "3M", "-aspect", "16:9", "-c:a", "ac3", "-b:a", "192k", "-f", "vob"]),
    dict(name="mpg_mpeg1_vcd", dur=1.0, file="mpg_mpeg1_vcd.mpg", container="MPEG-1 system stream (Video CD)", vc="MPEG-1, 352x240", ac="MPEG Layer II",
         size=(352, 240), args=vsrc(352, 240, rate=30, dur=1.0) + asrc(rate=44100, dur=1.0) + ["-c:v", "mpeg1video", "-q:v", "6", "-c:a", "mp2", "-b:a", "128k", "-f", "mpeg"]),
    dict(name="vcd_dat_pal", dur=1.0, file="AVSEQ01.DAT", container="Video CD track as copied from the disc (.DAT: RIFF CDXA, raw 2352-byte sectors)",
         vc="MPEG-1, 352x288 PAL 4:3", ac="MPEG Layer II", size=(384, 288),
         steps=[["ffmpeg"] + vsrc(352, 288, dur=1.0) + asrc(rate=44100, dur=1.0) + ["-target", "pal-vcd", "-aspect", "4:3", "-f", "vcd", "{tmp}"],
                wrap_vcd_dat]),
    # Old Windows, Real and QuickTime
    dict(name="avi_divx3_mp3", dur=1.0, file="avi_divx3_mp3.avi", container="AVI", vc="MS MPEG-4 v3 (DivX 3)", ac="MP3",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=44100, dur=1.0) + ["-c:v", "msmpeg4v3", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "96k"]),
    dict(name="wmv_wmv1_wma1", dur=1.0, file="wmv_wmv1_wma1.wmv", container="Windows Media (ASF)", vc="WMV 7 (wmv1)", ac="WMA 1",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=44100, dur=1.0) + ["-c:v", "wmv1", "-b:v", "400k", "-c:a", "wmav1", "-b:a", "64k"]),
    dict(name="rm_rv20_ra144", dur=1.0, file="rm_rv20_ra144.rm", container="RealMedia", vc="RealVideo 2 (rv20)", ac="RealAudio 14.4",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=8000, dur=1.0, layout="mono") + ["-c:v", "rv20", "-b:v", "300k", "-c:a", "real_144"]),
    dict(name="avi_cinepak_pcm", dur=1.0, file="avi_cinepak_pcm.avi", container="AVI", vc="Cinepak (1990s CD-ROM)", ac="PCM 8-bit",
         size=(160, 120), args=vsrc(160, 120, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + ["-c:v", "cinepak", "-c:a", "pcm_u8"]),
    dict(name="mov_qtrle_pcm", dur=1.0, file="mov_qtrle_pcm.mov", container="QuickTime MOV", vc="QuickTime Animation (RLE)", ac="PCM 16-bit big-endian",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "qtrle", "-c:a", "pcm_s16be"]),
    dict(name="avi_h264_mp3", dur=1.0, file="avi_h264_mp3.avi", container="AVI", vc="H.264 in AVI", ac="MP3",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=44100, dur=1.0) + X264 + ["-c:a", "libmp3lame", "-b:a", "96k"]),
    # Timing oddities
    dict(name="mp4_h264_240fps", dur=1.0, file="mp4_h264_240fps.mp4", container="MP4", vc="H.264, 240 fps (slow-motion phone video)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, rate=240, dur=1.0) + asrc(dur=1.0) + X264 + AAC),
    dict(name="mkv_h264_vfr", file="mkv_h264_vfr.mkv", container="Matroska MKV", vc="H.264, variable frame rate (30 fps, then 7.5 fps)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, rate=30) + asrc() + ["-vf", "select='lt(n\\,30)+not(mod(n\\,4))'", "-fps_mode", "vfr"] + X264 + AAC),
    # Raw Dirac / SMPTE VC-2 (BBC), at 30 fps: FFmpeg stamps its pictures
    # with times that put them all within 0.1 ms, and mpv dropped them and
    # ended at once; the app plays it frame by frame at the rate its header
    # states (src/player/LocalStreams.h, isRawDirac()).
    dict(name="drc_dirac_raw", dur=1.0, file="drc_dirac_raw.drc", container="raw Dirac (no container)", vc="Dirac / SMPTE VC-2, 30 fps", ac="(none)",
         size=(320, 180), args=vsrc(320, 180, rate=30, dur=1.0) + ["-c:v", "vc2", "-an", "-f", "dirac"]),
    dict(name="mp4_h264_1frame", dur=0.04, file="mp4_h264_1frame.mp4", container="MP4", vc="H.264, a single frame", ac="(none)",
         size=(320, 180), one_frame=True, args=vsrc(320, 180, dur=1.0) + ["-frames:v", "1"] + X264 + ["-an"]),
    dict(name="mkv_h264_ass", dur=1.0, file="mkv_h264_ass.mkv", container="Matroska MKV", vc="H.264, with styled ASS subtitles (anime releases)", ac="AAC",
         size=(320, 180), subtitle="Styled subtitle line",
         files={"subs.ass": "[Script Info]\nScriptType: v4.00+\nPlayResX: 320\nPlayResY: 180\n\n"
                "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
                "Style: Default,Arial,20,&H0000FFFF,&H000000FF,&H00000000,&H80000000,-1,0,0,0,100,100,0,0,1,2,1,2,10,10,10,1\n\n"
                "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,{\\i1}Styled{\\i0} subtitle line\n"},
         args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-i", "{dir}/subs.ass", "-map", "0:v", "-map", "1:a", "-map", "2:s"] + X264 + AAC + ["-c:s", "ass", "-disposition:s:0", "default"]),
    # Files with the wrong name, or damaged
    dict(name="wrongext_mkv_named_mp4", dur=1.0, file="wrongext_mkv_named_mp4.mp4", container="Matroska, named .mp4", vc="H.264", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + ["-c:a", "libopus", "-b:a", "48k", "-f", "matroska"]),
    dict(name="wrongext_mp3_named_wav", dur=SOUND_SECONDS, file="wrongext_mp3_named_wav.wav", container="MP3, named .wav", ac="MP3", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
    # Saved under another type's name, a text file's, or none: what people
    # get from chat apps, phone backups and old downloads. mpv tells the
    # format by what is inside; the app plays such a file opened by itself
    # (a "clip.txt" too: it looks inside, MediaSniff.cpp), and a folder's
    # files with names that don't say what they are (tst_playlist,
    # folderPlaysFilesNamedOtherwise).
    dict(name="wrongext_mp4_named_avi", dur=1.0, file="wrongext_mp4_named_avi.avi", container="MP4, named .avi", vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-f", "mp4"]),
    dict(name="wrongext_mp4_named_txt", dur=1.0, file="wrongext_mp4_named_txt.txt", container="MP4, saved as .txt", vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-f", "mp4"]),
    dict(name="wrongext_mpeg_named_dat", dur=1.0, file="wrongext_mpeg_named_dat.dat", container="MPEG-1 (Video CD), named .dat",
         vc="MPEG-1, 352x240", ac="MPEG Layer II",
         size=(352, 240), args=vsrc(352, 240, rate=30, dur=1.0) + asrc(rate=44100, dur=1.0) + ["-c:v", "mpeg1video", "-q:v", "6", "-c:a", "mp2", "-b:a", "128k", "-f", "mpeg"]),
    dict(name="noext_mkv", dur=1.0, file="noext_mkv", container="Matroska, no extension", vc="H.264", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + ["-c:a", "libopus", "-b:a", "48k", "-f", "matroska"]),
    dict(name="noext_mp3", dur=SOUND_SECONDS, file="noext_mp3", container="MP3, no extension", ac="MP3", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
    # Cut off halfway (an interrupted download): plays the part that is
    # there, then ends normally.
    dict(name="truncated_mkv", file="truncated_mkv.mkv", container="Matroska MKV, cut off halfway", vc="H.264", ac="AAC",
         size=(320, 180), post="truncate", min_played=0.3, cut_short=True,
         args=vsrc(320, 180) + asrc() + X264 + AAC),
    dict(name="truncated_mp4", file="truncated_mp4.mp4", container="MP4 (index first), cut off halfway", vc="H.264", ac="AAC",
         size=(320, 180), post="truncate", min_played=0.3, cut_short=True,
         args=vsrc(320, 180) + asrc() + X264 + AAC + ["-movflags", "+faststart"]),
    # Screen and stream recorders (OBS, browsers' recordings) write MP4 in
    # pieces, each with an index of its own, a piece a keyframe (OBS: 2 s
    # and more). Cut off inside a piece, as here (one 2 s piece), it plays
    # to the cut and says it ended early. (Cut off within the last moment
    # of the pieces it holds, it would play to their end and say nothing,
    # as a film lacking its last few bytes does: tst_window,
    # wholeFilmThatWarnsIsNotCutShortAfterNext.)
    # No sound: in one piece the sound's bytes come after all the
    # pictures', and the cut takes them.
    dict(name="truncated_mp4_fragmented", file="truncated_mp4_fragmented.mp4",
         container="fragmented MP4 (screen recording, no sound), cut off halfway",
         vc="H.264", size=(320, 180), post="truncate", min_played=0.3, cut_short=True,
         args=vsrc(320, 180) + X264 + ["-g", "50", "-movflags", "+frag_keyframe+empty_moov+default_base_moof"]),
    # A song cut off halfway: its first frame (LAME's and FFmpeg's Info
    # header) states the whole song's length, which mpv takes and says
    # nothing of at the end; the app counts the frames there are, and says
    # the song ended early.
    dict(name="truncated_mp3", dur=SOUND_SECONDS, file="truncated_mp3.mp3", container="MP3, cut off halfway", ac="MP3", kind="audio",
         post="truncate", min_played=0.3, cut_short=True,
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k"]),
    # Damaged beyond use: the app must refuse it quickly with a message.
    dict(name="truncated_mp4_no_index", dur=2.0, file="truncated_mp4_no_index.mp4", container="MP4 cut off before its index", vc="H.264", ac="AAC",
         size=(320, 180), post="truncate", expect="refused", message_has="cut off before its index",
         args=vsrc(320, 180) + asrc() + X264 + AAC),
    dict(name="broken_header_mp4", dur=2.0, file="broken_header_mp4.mp4", container="MP4, first 4 KB overwritten", vc="H.264", ac="AAC",
         size=(320, 180), post="zero_head", expect="refused", args=vsrc(320, 180) + asrc() + X264 + AAC + ["-movflags", "+faststart"]),
    dict(name="empty_file", file="empty_file.mkv", container="empty file (0 bytes)", vc="—", ac="—",
         expect="refused", message_has="empty", data=b""),
]] + [dict(c, rare=True) for c in [
    # ---- rarer audio --------------------------------------------------------
    dict(name="audio_flac_24bit_192k", dur=SOUND_SECONDS, file="audio_flac_24bit_192k.flac", container="FLAC", ac="FLAC 24-bit 192 kHz", kind="audio",
         args=asrc(rate=192000, dur=SOUND_SECONDS) + ["-c:a", "flac", "-sample_fmt", "s32"]),
    dict(name="audio_alac_24bit_96k", dur=SOUND_SECONDS, file="audio_alac_24bit_96k.m4a", container="MPEG-4 audio M4A", ac="Apple Lossless 24-bit 96 kHz", kind="audio",
         args=asrc(rate=96000, dur=SOUND_SECONDS) + ["-c:a", "alac", "-sample_fmt", "s32p"]),
    dict(name="audio_wavpack", dur=LONG_BLOCK_SECONDS, block=WAVPACK_BLOCK, file="audio_wavpack.wv", container="WavPack",
         ac="WavPack (lossless)", kind="audio",
         args=asrc(rate=44100, dur=LONG_BLOCK_SECONDS) + ["-c:a", "wavpack"]),
    dict(name="audio_tta", dur=TTA_SECONDS, block=TTA_FRAME, file="audio_tta.tta", container="True Audio",
         ac="TTA (lossless)", kind="audio",
         args=asrc(rate=44100, dur=TTA_SECONDS) + ["-c:a", "tta"]),
    dict(name="audio_wav_float_96k", dur=SOUND_SECONDS, file="audio_wav_float_96k.wav", container="WAV", ac="PCM 32-bit float 96 kHz", kind="audio",
         args=asrc(rate=96000, dur=SOUND_SECONDS) + ["-c:a", "pcm_f32le"]),
    dict(name="audio_wav_8bit_8k", dur=LONG_BLOCK_SECONDS, block=WAV_8K_PACKET, file="audio_wav_8bit_8k.wav", container="WAV",
         ac="PCM 8-bit 8 kHz mono", kind="audio",
         args=asrc(rate=8000, dur=LONG_BLOCK_SECONDS, layout="mono") + ["-c:a", "pcm_u8"]),
    dict(name="audio_w64", dur=SOUND_SECONDS, file="audio_w64.w64", container="Sony Wave64", ac="PCM 24-bit", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "pcm_s24le"]),
    dict(name="audio_au_mulaw", dur=SOUND_SECONDS, file="audio_au_mulaw.au", container="Sun AU", ac="µ-law 8 kHz", kind="audio",
         args=asrc(rate=8000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "pcm_mulaw"]),
    dict(name="audio_caf_alac", dur=SOUND_SECONDS, file="audio_caf_alac.caf", container="Apple CAF", ac="Apple Lossless (ALAC)", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "alac"]),
    dict(name="audio_m4b", dur=SOUND_SECONDS, file="audio_m4b.m4b", container="M4B audiobook", ac="AAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + AAC + ["-f", "ipod"]),
    dict(name="audio_mp2", dur=SOUND_SECONDS, file="audio_mp2.mp2", container="MPEG audio", ac="MPEG Layer II", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "mp2", "-b:a", "192k"]),
    dict(name="audio_speex", dur=SOUND_SECONDS, file="audio_speex.spx", container="Ogg Speex", ac="Speex (speech)", kind="audio",
         args=asrc(rate=16000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "libspeex"]),
    dict(name="audio_weba_opus", dur=SOUND_SECONDS, file="audio_weba_opus.weba", container="WebM audio", ac="Opus", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libopus", "-b:a", "64k", "-f", "webm"]),
    # Surround beyond 5.1
    dict(name="audio_aac_71", dur=SOUND_SECONDS, file="audio_aac_71.m4a", container="MPEG-4 audio M4A", ac="AAC 7.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="7.1") + ["-c:a", "aac", "-b:a", "256k"]),
    dict(name="audio_flac_71", dur=SOUND_SECONDS, file="audio_flac_71.flac", container="FLAC", ac="FLAC 7.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="7.1") + ["-c:a", "flac"]),
    dict(name="audio_truehd_71", dur=SOUND_SECONDS, file="audio_truehd_71.mka", container="Matroska audio MKA", ac="Dolby TrueHD 7.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="7.1") + ["-c:a", "truehd", "-strict", "-2"]),
    dict(name="audio_opus_51", dur=SOUND_SECONDS, file="audio_opus_51.opus", container="Ogg Opus", ac="Opus 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "libopus", "-b:a", "192k"]),
    # Not recorded sound: notes for a synthesizer. libmpv has none; the app
    # plays the notes with its own (src/player/MidiStream.h): 2 s of notes
    # and its 1 s release tail, SOUND_SECONDS in all, as long as the other
    # sound clips, so it is judged as strictly (see SOUND_SECONDS).
    # Its sound ends with its notes and their release (sound_ends: see
    # play_clips.py, LATE_SOUND).
    dict(name="audio_midi", dur=MIDI_NOTES_SECONDS + 1.0, file="audio_midi.mid", container="Standard MIDI file", ac="MIDI (the app's synthesizer, TimGM6mb sounds)", kind="audio",
         sound_ends=MIDI_NOTES_SECONDS, data=midi_file(MIDI_NOTES_SECONDS)),
    # Tracker music: FFmpeg reads it only through libopenmpt, which the
    # Mac's self-built libmpv must include (packaging/macos/build-libmpv.sh).
    # The smoke tests' tune (tests/data/make_tune_mod.py), 25 rows long
    # instead of 16: 25 x 0.12 s = SOUND_SECONDS, as long as the other sound
    # clips, so it is judged as strictly (see SOUND_SECONDS).
    dict(name="audio_mod_tracker", dur=TRACKER_ROWS * 0.12, file="audio_mod_tracker.mod", container="ProTracker module (tracker music)", ac="tracker music (libopenmpt)", kind="audio",
         data=lambda: tune_mod(TRACKER_ROWS)),
]] + [dict(c, rare=True, newest=True) for c in [
    # ---- today's codecs and containers (added December 2026) --------------
    # Phones, cameras, streaming downloads and hi-res music of today. The
    # ones that FFmpeg plays but can't make are ready-made files in
    # tests/formats/samples (each a few KB; samples/README.md says how each
    # was made and with which encoder).
    # Video codecs of today
    dict(name="mp4_vvc_aac", dur=1.0, file="mp4_vvc_aac.mp4", container="MP4", vc="H.266 / VVC (vvenc)", ac="AAC",
         size=(320, 180), data=lambda: sample("mp4_vvc_aac.mp4")),
    dict(name="mkv_vvc_opus", dur=1.0, file="mkv_vvc_opus.mkv", container="Matroska MKV", vc="H.266 / VVC 10-bit (vvenc)", ac="Opus",
         size=(320, 180), data=lambda: sample("mkv_vvc_opus.mkv")),
    dict(name="mp4_apv_aac", dur=1.0, file="mp4_apv_aac.mp4", container="MP4", vc="APV 4:2:2 10-bit (Samsung pro video, OpenAPV)", ac="AAC",
         size=(320, 180), data=lambda: sample("mp4_apv_aac.mp4")),
    dict(name="mkv_av1_hdr10_grain", dur=1.0, file="mkv_av1_hdr10_grain.mkv", container="Matroska MKV", vc="AV1 10-bit HDR10 with film grain synthesis", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p10le",
             "-svtav1-params", "film-grain=8:color-primaries=9:transfer-characteristics=16:matrix-coefficients=9:"
             "mastering-display=G(0.17,0.797)B(0.131,0.046)R(0.708,0.292)WP(0.3127,0.329)L(1000,0.0001):content-light=1000,400",
             "-color_primaries", "bt2020", "-color_trc", "smpte2084", "-colorspace", "bt2020nc",
             "-c:a", "libopus", "-b:a", "48k"]),
    # Dolby Vision (streaming downloads and phones): profile 5 has no HDR10
    # picture underneath, so a player that ignores its colour data shows it
    # green and purple; profile 8.1 falls back to HDR10.
    dict(name="mp4_hevc_dv5", dur=1.0, file="mp4_hevc_dv5.mp4", container="MP4", vc="HEVC Dolby Vision profile 5 (streaming)", ac="AAC",
         size=(320, 180), data=lambda: sample("mp4_hevc_dv5.mp4")),
    dict(name="mkv_hevc_dv81", dur=1.0, file="mkv_hevc_dv81.mkv", container="Matroska MKV", vc="HEVC Dolby Vision profile 8.1 (HDR10 base)", ac="E-AC-3 5.1",
         size=(320, 180), data=lambda: sample("mkv_hevc_dv81.mkv")),
    # Apple: transparency and spatial (3D) video in HEVC
    dict(name="mov_hevc_alpha", dur=1.0, file="mov_hevc_alpha.mov", container="QuickTime MOV", vc="HEVC with transparency (alpha layer, Apple)", ac="AAC",
         size=(320, 180), data=lambda: sample("mov_hevc_alpha.mov")),
    dict(name="mov_mvhevc_spatial", dur=1.0, file="mov_mvhevc_spatial.mov", container="QuickTime MOV", vc="MV-HEVC, two views (iPhone spatial video)", ac="AAC",
         size=(320, 180), data=lambda: sample("mov_mvhevc_spatial.mov")),
    # Newer iPhones' spatial sound: Apple's APAC track first and marked
    # default, which no FFmpeg decodes, then the same sound in stereo AAC
    # (some iPhone 17 videos; tests/data/make_spatial_sound.py makes the
    # APAC track from an AAC one). mpv by itself chose APAC: no sound in
    # the video, and the recording of sound alone (Voice Memos) didn't play;
    # the app plays the stereo track (src/player/SoundChoice.h).
    dict(name="mov_h264_spatial_sound_first", dur=1.0, file="mov_h264_spatial_sound_first.mov", container="QuickTime MOV",
         vc="H.264", ac="APAC spatial (no decoder) first, then AAC stereo (iPhone)", audio_decoder="aac",
         size=(320, 180), steps=[["ffmpeg"] + spatial_sound().ffmpeg_args(1.0, True, size="320x180") + ["{tmp}"],
                                 lambda out, tmp: spatial_sound().spatial_first(out, tmp)]),
    dict(name="audio_spatial_sound_first", dur=SOUND_SECONDS, file="audio_spatial_sound_first.m4a", container="MPEG-4 audio M4A",
         ac="APAC spatial (no decoder) first, then AAC stereo (iPhone Voice Memos)", kind="audio", audio_decoder="aac",
         steps=[["ffmpeg"] + spatial_sound().ffmpeg_args(SOUND_SECONDS, False, bitrate="96k") + ["{tmp}"],
                lambda out, tmp: spatial_sound().spatial_first(out, tmp)]),
    # Cameras
    dict(name="mov_hevc_422_10bit", dur=1.0, file="mov_hevc_422_10bit.mov", container="QuickTime MOV", vc="HEVC 4:2:2 10-bit (mirrorless camera)", ac="PCM 24-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265 + ["-pix_fmt", "yuv422p10le", "-tag:v", "hvc1", "-c:a", "pcm_s24le"]),
    dict(name="mxf_xavc_intra", dur=1.0, file="mxf_xavc_intra.mxf", container="MXF (Sony XAVC style)", vc="H.264 High 4:2:2 Intra 10-bit", ac="PCM 24-bit",
         size=(640, 360), args=vsrc(640, 360, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "libx264", "-preset", "ultrafast", "-crf", "30", "-pix_fmt", "yuv422p10le", "-profile:v", "high422",
             "-x264-params", "keyint=1", "-c:a", "pcm_s24le"]),
    # Containers written in pieces: screen recorders (OBS), live streams, CMAF
    dict(name="mp4_fragmented", dur=1.0, file="mp4_fragmented.mp4", container="MP4, fragmented (CMAF / streaming)", vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC
         + ["-movflags", "frag_keyframe+empty_moov+default_base_moof"]),
    dict(name="mov_fragmented", dur=1.0, file="mov_fragmented.mov", container="MOV, fragmented (OBS recording)", vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-movflags", "frag_keyframe+empty_moov", "-f", "mov"]),
    dict(name="mp4_h264_opus", dur=1.0, file="mp4_h264_opus.mp4", container="MP4", vc="H.264", ac="Opus (Opus in MP4)",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + ["-c:a", "libopus", "-b:a", "48k"]),
    # Audio of today
    dict(name="audio_opus_71", dur=SOUND_SECONDS, file="audio_opus_71.opus", container="Ogg Opus", ac="Opus 7.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="7.1") + ["-c:a", "libopus", "-b:a", "256k"]),
    # mpv takes no ambisonic channel layout ("Converting libavcodec frame to
    # mpv frame failed", mpv 0.41 to its December 2026 master): the app reads
    # it with other words for the channels and mixes them to stereo
    # (src/player/AmbisonicSound.h). The tone is straight ahead: as loud in
    # the first channel (all round) as in the fourth (front to back).
    dict(name="audio_opus_ambisonics", dur=SOUND_SECONDS, file="audio_opus_ambisonics.opus", container="Ogg Opus", ac="Opus ambisonics (first order, 360° video sound)", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="mono") + ["-af", "pan=4.0|c0=c0|c3=c0", "-c:a", "libopus", "-b:a", "128k", "-mapping_family", "2"]),
    dict(name="audio_flac_mp4", dur=SOUND_SECONDS, file="audio_flac_mp4.m4a", container="MPEG-4 audio M4A", ac="FLAC in MP4", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "flac", "-f", "mp4"]),
    # IAMF 5.1: each channel its own tone at its own level (samples/
    # make_samples.sh), so the check sees every channel play as itself
    # (play_clips.py, channel_problems): FFmpeg and mpv read each of its
    # sub-streams as a track, and the app joins them (src/player/IamfMix.h).
    dict(name="audio_iamf", dur=SOUND_SECONDS, file="audio_iamf.iamf", container="IAMF (Immersive Audio Model and Formats)", ac="IAMF, Opus 5.1 (YouTube, Android)", kind="audio",
         channel_peaks=IAMF_51_PEAKS, data=lambda: sample("audio_iamf.iamf")),
    dict(name="audio_iamf_mp4", dur=SOUND_SECONDS, file="audio_iamf_mp4.mp4", container="MP4", ac="IAMF, Opus stereo", kind="audio",
         data=lambda: sample("audio_iamf_mp4.mp4")),
    dict(name="mp4_h264_iamf51", dur=1.0, file="mp4_h264_iamf51.mp4", container="MP4", vc="H.264", ac="IAMF, Opus 5.1 (beside a picture)",
         size=(320, 180), channel_peaks=IAMF_51_PEAKS, data=lambda: sample("mp4_h264_iamf51.mp4")),
    dict(name="audio_iamf51_mp4", dur=SOUND_SECONDS, file="audio_iamf51_mp4.mp4", container="MP4", ac="IAMF, Opus 5.1 (as YouTube and Android ship it)", kind="audio",
         channel_peaks=IAMF_51_PEAKS, data=lambda: sample("audio_iamf51_mp4.mp4")),
    # Scalable IAMF: the same 5.1 as its base layer, then a 7.1.4 layer whose
    # sub-streams are tracks too; the app joins the base layer's six channels.
    dict(name="audio_iamf_scalable_mp4", dur=SOUND_SECONDS, file="audio_iamf_scalable_mp4.mp4", container="MP4", ac="IAMF, Opus scalable (5.1 base, 7.1.4 layer)", kind="audio",
         channel_peaks=IAMF_51_PEAKS, data=lambda: sample("audio_iamf_scalable_mp4.mp4")),
    # The same, raw: mpv by itself can't open it (it seeks to the start, and
    # FFmpeg can't seek in raw IAMF); the app reads it through a stream that
    # can't seek (src/player/LocalStreams.cpp, isIamfFileName()).
    dict(name="audio_iamf_scalable", dur=SOUND_SECONDS, file="audio_iamf_scalable.iamf", container="IAMF (Immersive Audio Model and Formats)", ac="IAMF, Opus scalable (5.1 base, 7.1.4 layer), raw", kind="audio",
         channel_peaks=IAMF_51_PEAKS, data=lambda: sample("audio_iamf_scalable.iamf")),
    # Scalable IAMF whose base layer asks for an output gain, as AOM's own
    # test files 225, 226, 228 and 229 do: the app must raise those channels
    # (src/player/IamfMix.h, graphFor), each to within 0.3 dB of the
    # reference decoder's level. Its tones last 0.5 s, then silence
    # (sound_ends: see play_clips.py, LATE_SOUND).
    dict(name="audio_iamf_gain_mp4", dur=SOUND_SECONDS, file="audio_iamf_gain_mp4.mp4", container="MP4", ac="IAMF, FLAC scalable (3.1.2 base with output gain, 5.1.2 layer)", kind="audio",
         sound_ends=0.5, channel_peaks=IAMF_GAIN_PEAKS, channel_peak_slack=IAMF_GAIN_SLACK,
         output_gain=dict(db=IAMF_GAIN_DB, channels=IAMF_GAIN_CHANNELS), data=lambda: sample("audio_iamf_gain_mp4.mp4")),
    # Bluetooth LE Audio's codec: FFmpeg decodes it only through liblc3, which
    # neither the Windows nor the Mac build has, so the app must refuse it at
    # once, with a message. (1 s: refused, it is never judged by its playing
    # time, and Ubuntu 26.04's FFmpeg, which made the 3 s sound samples, has
    # no liblc3 to make a longer one.)
    dict(name="audio_lc3", dur=1.0, file="audio_lc3.lc3", container="LC3 file", ac="LC3 (Bluetooth LE Audio)", kind="audio",
         expect="refused", data=lambda: sample("audio_lc3.lc3")),
    dict(name="audio_dsf", dur=SOUND_SECONDS, file="audio_dsf.dsf", container="DSF (Sony DSD stream file)", ac="DSD64 1-bit 2.8 MHz (SACD)", kind="audio",
         data=lambda: dsf_file(SOUND_SECONDS)),
    dict(name="audio_dff", dur=SOUND_SECONDS, file="audio_dff.dff", container="DSDIFF (Philips .dff)", ac="DSD64 1-bit 2.8 MHz (SACD)", kind="audio",
         data=lambda: dff_file(SOUND_SECONDS)),
]] + [dict(c, rare=True, disks=True) for c in [
    # ---- what people's own disks hold (added 12 December 2026) -------------
    # Types the app already offers, with the codecs that real files of
    # those types carry and the list above lacked: camcorders, DVD rips,
    # capture tools, old Windows and Mac CD-ROMs, voice and phone
    # recordings, field recorders, and songs with their cover picture.
    # JVC Everio, Panasonic and Canon SD camcorders (2005-2010): MPEG-2
    # program stream named .MOD, the same type name as tracker music.
    dict(name="mod_camcorder_mpeg2", dur=1.0, file="MOV001.MOD", container="SD camcorder .MOD (MPEG-2 program stream)",
         vc="MPEG-2, 720x480 interlaced 16:9", ac="AC-3 stereo",
         size=(853, 480), args=vsrc(720, 480, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + [
             "-vf", "interlace", "-c:v", "mpeg2video", "-flags", "+ildct+ilme", "-b:v", "6M", "-aspect", "16:9",
             "-c:a", "ac3", "-b:a", "256k", "-f", "vob"]),
    # DVD rips of the 2000s: XviD with the DVD's AC-3 5.1 in AVI
    dict(name="avi_xvid_ac3", dur=1.0, file="avi_xvid_ac3.avi", container="AVI (DVD rip)", vc="MPEG-4 Part 2 (XviD)", ac="AC-3 5.1",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0, layout="5.1") + [
             "-c:v", "mpeg4", "-vtag", "XVID", "-q:v", "6", "-c:a", "ac3", "-b:a", "384k", "-f", "avi"]),
    # Lossless capture: OBS, Bandicam and VirtualDub recordings
    dict(name="avi_utvideo_pcm", dur=1.0, file="avi_utvideo_pcm.avi", container="AVI (lossless screen or game capture)", vc="Ut Video",
         ac="PCM 16-bit", size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "utvideo", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16le", "-f", "avi"]),
    dict(name="avi_huffyuv_pcm", dur=1.0, file="avi_huffyuv_pcm.avi", container="AVI (VirtualDub capture)", vc="Huffyuv 4:2:2",
         ac="PCM 16-bit", size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "huffyuv", "-pix_fmt", "yuv422p", "-c:a", "pcm_s16le", "-f", "avi"]),
    # Windows 95 and 1990s Mac CD-ROM video
    dict(name="avi_msvideo1_pcm8", dur=1.0, file="avi_msvideo1_pcm8.avi", container="AVI (Windows 95 CD-ROM)", vc="Microsoft Video 1",
         ac="PCM 8-bit 22 kHz mono", size=(320, 180), args=vsrc(320, 180, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-c:v", "msvideo1", "-pix_fmt", "rgb555le", "-c:a", "pcm_u8", "-f", "avi"]),
    dict(name="mov_svq1_ima4", dur=1.0, file="mov_svq1_ima4.mov", container="QuickTime MOV (1990s Mac)", vc="Sorenson Video 1",
         ac="IMA ADPCM (ima4)", size=(320, 176), args=vsrc(320, 176, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-c:v", "svq1", "-c:a", "adpcm_ima_qt", "-f", "mov"]),
    # Voice: a Telegram voice message (Opus in .ogg), a voice recorder's
    # ADPCM WAV, a recorded phone call (G.711 A-law)
    dict(name="audio_ogg_opus_voice", dur=SOUND_SECONDS, file="audio_ogg_opus_voice.ogg", container="Ogg (Telegram voice message)",
         ac="Opus mono 24 kbit/s (speech)", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="mono") + ["-c:a", "libopus", "-b:a", "24k", "-application", "voip", "-f", "ogg"]),
    dict(name="audio_wav_ima_adpcm", dur=SOUND_SECONDS, file="audio_wav_ima_adpcm.wav", container="WAV (voice recorder)",
         ac="IMA ADPCM 16 kHz mono", kind="audio",
         args=asrc(rate=16000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "adpcm_ima_wav", "-f", "wav"]),
    dict(name="audio_wav_alaw", dur=LONG_BLOCK_SECONDS, block=WAV_8K_PACKET, file="audio_wav_alaw.wav",
         container="WAV (recorded phone call)", ac="G.711 A-law 8 kHz mono", kind="audio",
         args=asrc(rate=8000, dur=LONG_BLOCK_SECONDS, layout="mono") + ["-c:a", "pcm_alaw", "-f", "wav"]),
    # Field and studio recorders write RF64 once a take passes 4 GB, under .wav
    dict(name="audio_wav_rf64", dur=SOUND_SECONDS, file="audio_wav_rf64.wav", container="RF64 WAV (field recorder, over 4 GB)",
         ac="PCM 24-bit", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "pcm_s24le", "-rf64", "always", "-f", "wav"]),
    # Bought and ripped music: the album cover inside the file. The app
    # shows it as a still picture (tst_mixed_folder); the check is that the
    # song still plays to its end. The picture is one frame (-frames:v 1),
    # and FFmpeg ends the file where that frame does: at 1 frame a second,
    # the song was cut to 0.96 s, so the frame lasts longer than the sound.
    dict(name="audio_mp3_cover", dur=SOUND_SECONDS, file="audio_mp3_cover.mp3", container="MP3 with its cover (ID3v2 picture)",
         ac="MP3", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + vsrc(300, 300, rate=COVER_RATE, dur=SOUND_SECONDS) + [
             "-map", "0:a", "-map", "1:v", "-frames:v", "1", "-c:a", "libmp3lame", "-b:a", "128k",
             "-c:v", "mjpeg", "-disposition:v", "attached_pic", "-id3v2_version", "3"]),
    dict(name="audio_m4a_cover", dur=SOUND_SECONDS, file="audio_m4a_cover.m4a", container="M4A with its cover (iTunes)",
         ac="AAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + vsrc(300, 300, rate=COVER_RATE, dur=SOUND_SECONDS) + [
             "-map", "0:a", "-map", "1:v", "-frames:v", "1"] + AAC + ["-c:v", "png", "-disposition:v", "attached_pic"]),
    dict(name="audio_flac_cover", dur=SOUND_SECONDS, file="audio_flac_cover.flac", container="FLAC with its cover (picture block)",
         ac="FLAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + vsrc(300, 300, rate=COVER_RATE, dur=SOUND_SECONDS) + [
             "-map", "0:a", "-map", "1:v", "-frames:v", "1", "-c:a", "flac",
             "-c:v", "mjpeg", "-disposition:v", "attached_pic"]),
]] + [dict(c, rare=True, disks=True) for c in [
    # ---- more of what people's disks hold (added 14 December 2026) ---------
    # Containers and codecs of offered types that real files carry and the
    # lists above lacked, each made by an encoder inside FFmpeg itself (no
    # outside library), so the owner's PC and Mac runs make them too.
    # MakeMKV's DVD rips: the disc's MPEG-2 and AC-3 copied into MKV
    dict(name="mkv_mpeg2_ac3", dur=1.0, file="mkv_mpeg2_ac3.mkv", container="Matroska MKV (MakeMKV DVD rip)",
         vc="MPEG-2, 720x480 16:9", ac="AC-3 stereo",
         size=(853, 480), args=vsrc(720, 480, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "mpeg2video", "-b:v", "4M", "-aspect", "16:9", "-c:a", "ac3", "-b:a", "192k"]),
    # YouTube's VP9 with Opus, as downloaders save it in MP4
    dict(name="mp4_vp9_opus", dur=1.0, file="mp4_vp9_opus.mp4", container="MP4 (YouTube download)", vc="VP9", ac="Opus",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k",
             "-c:a", "libopus", "-b:a", "48k"]),
    # FFmpeg itself writes HEVC in MP4 as hev1 (its picture settings inside
    # the stream), not hvc1 as mp4_hevc_aac: what most converted files carry
    dict(name="mp4_hevc_hev1", dur=1.0, file="mp4_hevc_hev1.mp4", container="MP4 (FFmpeg and HandBrake output)",
         vc="HEVC, hev1 tag", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265 + ["-tag:v", "hev1"] + AAC),
    # Camera and editing exports with a timecode track beside the picture
    dict(name="mov_h264_timecode", dur=1.0, file="mov_h264_timecode.mov", container="QuickTime MOV with a timecode track (camera, editing export)",
         vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + ["-timecode", "01:00:00:00"] + AAC),
    # Digital still cameras' video of the 2000s: Motion JPEG in MOV
    dict(name="mov_mjpeg_pcm8", dur=1.0, file="mov_mjpeg_pcm8.mov", container="QuickTime MOV (2000s photo camera)",
         vc="Motion JPEG 4:2:2, 320x240 30 fps", ac="PCM 8-bit 16 kHz mono",
         size=(320, 240), args=vsrc(320, 240, rate=30, dur=1.0) + asrc(rate=16000, dur=1.0, layout="mono") + [
             "-c:v", "mjpeg", "-q:v", "5", "-pix_fmt", "yuvj422p", "-c:a", "pcm_u8", "-f", "mov"]),
    # GoPro CineForm, from GoPro Studio and editing apps
    dict(name="mov_cineform_pcm", dur=1.0, file="mov_cineform_pcm.mov", container="QuickTime MOV (GoPro Studio export)",
         vc="GoPro CineForm 4:2:2 10-bit", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "cfhd", "-pix_fmt", "yuv422p10le", "-c:a", "pcm_s16le", "-f", "mov"]),
    # Animation and screen exports with QuickTime's PNG codec
    dict(name="mov_png_pcm", dur=1.0, file="mov_png_pcm.mov", container="QuickTime MOV (animation export)",
         vc="PNG (lossless frames)", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "png", "-c:a", "pcm_s16le", "-f", "mov"]),
    # Capture cards and Blackmagic recorders: uncompressed 10-bit 4:2:2
    dict(name="mov_v210_pcm", dur=1.0, file="mov_v210_pcm.mov", container="QuickTime MOV (capture card)",
         vc="uncompressed 10-bit 4:2:2 (v210)", ac="PCM 24-bit",
         size=(160, 120), args=vsrc(160, 120, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "v210", "-c:a", "pcm_s24le", "-f", "mov"]),
    # Game capture (OBS, Bandicam): MagicYUV
    dict(name="avi_magicyuv_pcm", dur=1.0, file="avi_magicyuv_pcm.avi", container="AVI (lossless game capture)",
         vc="MagicYUV", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "magicyuv", "-c:a", "pcm_s16le", "-f", "avi"]),
    # DOSBox's recordings of old games: ZMBV, 320x200 at 70 frames a second
    dict(name="avi_zmbv_pcm", dur=1.0, file="avi_zmbv_pcm.avi", container="AVI (DOSBox game recording)",
         vc="Zip Motion Blocks Video (ZMBV), 256 colours", ac="PCM 16-bit 44.1 kHz",
         size=(320, 200), args=vsrc(320, 200, rate=70, dur=1.0) + asrc(rate=44100, dur=1.0) + [
             "-vf", "format=pal8", "-c:v", "zmbv", "-c:a", "pcm_s16le", "-f", "avi"]),
    # Uncompressed AVI, as old capture programs wrote it (RGB, rows bottom up)
    dict(name="avi_rawvideo_rgb", dur=1.0, file="avi_rawvideo_rgb.avi", container="AVI (uncompressed capture)",
         vc="uncompressed RGB 24-bit", ac="PCM 16-bit",
         size=(160, 120), args=vsrc(160, 120, rate=15, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "rawvideo", "-pix_fmt", "bgr24", "-c:a", "pcm_s16le", "-f", "avi"]),
    # Digital cinema and film archives: JPEG 2000 in MXF
    dict(name="mxf_jpeg2000_pcm", dur=1.0, file="mxf_jpeg2000_pcm.mxf", container="MXF (digital cinema, film archive)",
         vc="JPEG 2000", ac="PCM 24-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "jpeg2000", "-pix_fmt", "yuv420p", "-c:a", "pcm_s24le", "-f", "mxf"]),
    # Flash webcam recordings of the 2000s: Sorenson Spark with Nellymoser
    dict(name="flv_flv1_nellymoser", dur=1.0, file="flv_flv1_nellymoser.flv", container="Flash Video FLV (webcam recording)",
         vc="Sorenson Spark (flv1), 15 fps", ac="Nellymoser 22 kHz mono",
         size=(320, 180), args=vsrc(320, 180, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-c:v", "flv1", "-c:a", "nellymoser", "-f", "flv"]),
    # ---- sound ----
    # Windows' own ADPCM, in WAV files of the 1990s and 2000s
    dict(name="audio_wav_ms_adpcm", dur=SOUND_SECONDS, file="audio_wav_ms_adpcm.wav", container="WAV (1990s Windows sound)",
         ac="Microsoft ADPCM 22 kHz mono", kind="audio",
         args=asrc(rate=22050, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "adpcm_ms", "-f", "wav"]),
    # MP3 inside a WAV file (radio playout systems)
    dict(name="audio_wav_mp3", dur=SOUND_SECONDS, file="audio_wav_mp3.wav", container="WAV holding MP3 (radio playout)",
         ac="MP3", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "wav"]),
    # Broadcast Wave with MPEG Layer II (EBU's BWF for radio news)
    dict(name="audio_bwf_mp2", dur=SOUND_SECONDS, file="audio_bwf_mp2.wav", container="Broadcast Wave with its bext chunk (radio)",
         ac="MPEG Layer II", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "mp2", "-b:a", "192k", "-write_bext", "1", "-f", "wav"]),
    # Surround stems from music and film software: 5.1, 24-bit, in a WAV
    # with WAVE_FORMAT_EXTENSIBLE and its channel mask
    dict(name="audio_wav_51_24bit", dur=SOUND_SECONDS, file="audio_wav_51_24bit.wav", container="WAV (extensible, surround mix)",
         ac="PCM 24-bit 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "pcm_s24le", "-f", "wav"]),
    # DTS music CDs ripped to WAV: DTS frames inside what looks like CD audio,
    # which a player that takes it for PCM plays as loud noise. Here the
    # frames fill the CD's 16-bit words whole, as on the rarer 16-bit discs:
    # FFmpeg's spdif muxer writes no IEC 61937 burst preamble when a frame
    # fills its burst exactly (2048 bytes), so this is plain DTS, no wrapper.
    # Most DTS CDs pack 14 bits to a word: audio_wav_dts_cd_14bit below.
    dict(name="audio_wav_dts_cd", dur=SOUND_SECONDS, file="audio_wav_dts_cd.wav", container="WAV ripped from a DTS music CD",
         ac="DTS 5.1 in 16-bit words of 44.1 kHz CD audio (no IEC 61937 wrapper)", kind="audio", audio_decoder="dts",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS, layout="5.1")
                + ["-c:a", "dca", "-strict", "-2", "-f", "spdif", "{tmp}"],
                ["ffmpeg", "-f", "s16le", "-ar", "44100", "-ac", "2", "-i", "{tmp}",
                 "-c:a", "pcm_s16le", "-f", "wav", "{out}"]]),
    # Voice recorders and low-rate podcasts: MPEG 2.5 Layer III at 8 kHz
    dict(name="audio_mp3_8khz", dur=SOUND_SECONDS, file="audio_mp3_8khz.mp3", container="MP3 (voice recorder)",
         ac="MP3 8 kHz mono 16 kbit/s (MPEG 2.5)", kind="audio",
         args=asrc(rate=8000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "libmp3lame", "-b:a", "16k"]),
    # Digital radio recorded from DVB: AAC in LATM inside MPEG-TS, no picture
    dict(name="audio_ts_aac_latm", dur=SOUND_SECONDS, file="audio_ts_aac_latm.ts", container="MPEG-TS radio recording (DVB)",
         ac="AAC in LATM", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "aac", "-b:a", "96k", "-mpegts_flags", "+latm", "-f", "mpegts"]),
    # Dolby Digital Plus music in MP4 (Dolby's own music files)
    dict(name="audio_mp4_eac3", dur=SOUND_SECONDS, file="audio_mp4_eac3.mp4", container="MP4 audio",
         ac="Dolby Digital Plus E-AC-3 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "eac3", "-b:a", "384k", "-f", "mp4"]),
]] + [dict(c, rare=True, disks=True) for c in [
    # ---- still more of what disks hold (added 14 December 2026, later) -----
    # Editing, broadcast and camera files, old computers' animations, and
    # sound from phones, Macs and CDs; each made by an encoder inside FFmpeg
    # itself, so the owner's PC and Mac runs make them too.
    # Avid's DNxHD (not the DNxHR of mxf_dnxhr_pcm): fixed 1080p rates
    dict(name="mov_dnxhd_pcm", dur=1.0, file="mov_dnxhd_pcm.mov", container="QuickTime MOV (Avid and Resolve export)",
         vc="Avid DNxHD 36, 1920x1080", ac="PCM 16-bit",
         size=(1920, 1080), args=vsrc(1920, 1080, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "dnxhd", "-b:v", "36M", "-pix_fmt", "yuv422p", "-c:a", "pcm_s16le", "-f", "mov"]),
    # Sony XDCAM HD422 (broadcast cameras and news): MPEG-2 4:2:2 at
    # 50 Mbit/s, long GOP, in MXF with 24-bit sound
    dict(name="mxf_mpeg2_xdcam", dur=1.0, file="mxf_mpeg2_xdcam.mxf", container="MXF (Sony XDCAM HD422, broadcast)",
         vc="MPEG-2 4:2:2 Profile, 1280x720 50 fps, 50 Mbit/s", ac="PCM 24-bit",
         size=(1280, 720), args=vsrc(1280, 720, rate=50, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "mpeg2video", "-pix_fmt", "yuv422p", "-profile:v", "0", "-level:v", "2",
             "-b:v", "50M", "-minrate", "50M", "-maxrate", "50M", "-bufsize", "17825792", "-g", "12", "-bf", "2",
             "-c:a", "pcm_s24le", "-f", "mxf"]),
    # A MiniDV tape captured on Windows (Movie Maker, WinDV): NTSC DV in AVI,
    # 4:1:1 colour, 4:3 with narrow pixels
    dict(name="avi_dv_ntsc", dur=1.0, file="avi_dv_ntsc.avi", container="AVI (MiniDV tape capture)",
         vc="DV, 720x480 NTSC 4:3 (4:1:1)", ac="PCM 16-bit",
         size=(640, 480), args=vsrc(720, 480, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "dvvideo", "-pix_fmt", "yuv411p", "-aspect", "4:3", "-c:a", "pcm_s16le", "-f", "avi"]),
    # Panasonic's DVCPRO HD (P2 cameras, edited in Final Cut): 1280x1080
    # stored, shown 1920x1080
    dict(name="mov_dvcpro_hd", dur=1.0, file="mov_dvcpro_hd.mov", container="QuickTime MOV (Panasonic DVCPRO HD)",
         vc="DVCPRO HD, 1280x1080 stored, 16:9", ac="PCM 16-bit",
         size=(1920, 1080), args=vsrc(1280, 1080, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "dvvideo", "-pix_fmt", "yuv422p", "-aspect", "16:9", "-c:a", "pcm_s16le", "-f", "mov"]),
    # Phones, photo cameras and PSPs of the 2000s: MPEG-4 Part 2 in MP4
    dict(name="mp4_mpeg4_aac", dur=1.0, file="mp4_mpeg4_aac.mp4", container="MP4 (2000s phone and camera)",
         vc="MPEG-4 Part 2 Simple Profile, 320x240 15 fps", ac="AAC mono",
         size=(320, 240), args=vsrc(320, 240, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-c:v", "mpeg4", "-q:v", "6", "-c:a", "aac", "-b:a", "48k"]),
    # SD television recorded from DVB: H.264 720x576 whose 16:9 shape is in
    # the picture stream alone (MPEG-TS has no field for it)
    dict(name="ts_h264_anamorphic", dur=1.0, file="ts_h264_anamorphic.ts", container="MPEG-TS (SD TV recording)",
         vc="H.264, 720x576 anamorphic 16:9 (in the stream alone)", ac="MPEG Layer II",
         size=(1024, 576), args=vsrc(720, 576, dur=1.0) + asrc(dur=1.0) + [
             "-vf", "setsar=64/45"] + X264 + ["-c:a", "mp2", "-b:a", "128k", "-f", "mpegts"]),
    # MKV whose 16:9 shape is only in Matroska's display size (as mkvmerge's
    # --aspect-ratio writes it), the picture stream itself square-pixelled
    dict(name="mkv_h264_display_aspect", dur=1.0, file="mkv_h264_display_aspect.mkv", container="Matroska MKV (display size set by the muxer)",
         vc="H.264, 720x576 square pixels, shown 16:9", ac="AAC",
         size=(1024, 576), steps=[
             ["ffmpeg"] + vsrc(720, 576, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-shortest", "-f", "matroska", "{tmp}"],
             ["ffmpeg", "-i", "{tmp}", "-c", "copy", "-aspect", "16:9", "-f", "matroska", "{out}"]]),
    # German DVB-T2 HD recordings: HEVC with Dolby Digital Plus in MPEG-TS
    dict(name="ts_hevc_eac3", dur=1.0, file="ts_hevc_eac3.ts", container="MPEG-TS (DVB-T2 HD recording)",
         vc="HEVC", ac="E-AC-3 (Dolby Digital Plus)",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X265 + [
             "-c:a", "eac3", "-b:a", "192k", "-f", "mpegts"]),
    # HandBrake's MP4 with the disc's Dolby Digital passed through
    dict(name="mp4_h264_ac3", dur=1.0, file="mp4_h264_ac3.mp4", container="MP4 (HandBrake, AC-3 passthrough)",
         vc="H.264", ac="AC-3 5.1",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0, layout="5.1") + X264 + [
             "-c:a", "ac3", "-b:a", "384k", "-f", "mp4"]),
    # 1990s Mac CD-ROMs: QuickTime's Apple Video (road pizza) and Graphics
    dict(name="mov_rpza_ima4", dur=1.0, file="mov_rpza_ima4.mov", container="QuickTime MOV (1990s Mac CD-ROM)",
         vc="Apple Video (rpza), 16-bit colour", ac="IMA ADPCM 22 kHz mono",
         size=(160, 120), args=vsrc(160, 120, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-c:v", "rpza", "-c:a", "adpcm_ima_qt", "-f", "mov"]),
    dict(name="mov_smc_pcm8", dur=1.0, file="mov_smc_pcm8.mov", container="QuickTime MOV (1990s Mac animation)",
         vc="Apple Graphics (smc), 256 colours", ac="PCM 8-bit 22 kHz mono",
         size=(160, 120), args=vsrc(160, 120, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-vf", "format=pal8", "-c:v", "smc", "-c:a", "pcm_u8", "-f", "mov"]),
    # Windows 3.1 and 95 animations and screen recordings: Microsoft RLE
    dict(name="avi_msrle_pcm8", dur=1.0, file="avi_msrle_pcm8.avi", container="AVI (Windows 95 animation)",
         vc="Microsoft RLE, 256 colours", ac="PCM 8-bit 22 kHz mono",
         size=(320, 200), args=vsrc(320, 200, rate=15, dur=1.0) + asrc(rate=22050, dur=1.0, layout="mono") + [
             "-vf", "format=pal8", "-c:v", "msrle", "-c:a", "pcm_u8", "-f", "avi"]),
    # ---- sound ----
    # Most DTS music CDs: 14 bits to each 16-bit CD word (dts_14bit_wav). It
    # must be decoded as DTS, as the 16-bit one above
    dict(name="audio_wav_dts_cd_14bit", dur=SOUND_SECONDS, file="audio_wav_dts_cd_14bit.wav", container="WAV ripped from a DTS music CD (14-bit, as most were)",
         ac="DTS 5.1 in 14-bit words of 44.1 kHz CD audio", kind="audio", audio_decoder="dts",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS, layout="5.1")
                + ["-c:a", "dca", "-strict", "-2", "-b:a", "1234800", "-f", "dts", "{tmp}"],
                dts_14bit_wav]),
    # Telephone systems and voice recorders: G.726 ADPCM in WAV
    dict(name="audio_wav_g726", dur=SOUND_SECONDS, file="audio_wav_g726.wav", container="WAV (telephone system, voice recorder)",
         ac="G.726 ADPCM 32 kbit/s, 8 kHz mono", kind="audio",
         args=asrc(rate=8000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "g726", "-b:a", "32k", "-f", "wav"]),
    # Old Mac sounds and game effects: IMA4 ADPCM in AIFF-C, and in Apple's
    # CAF (iPhone games' sound effects)
    dict(name="audio_aifc_ima4", dur=SOUND_SECONDS, file="audio_aifc_ima4.aifc", container="AIFF-C (Mac sound)",
         ac="IMA4 ADPCM 22 kHz mono", kind="audio",
         args=asrc(rate=22050, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "adpcm_ima_qt", "-f", "aiff"]),
    dict(name="audio_caf_ima4", dur=SOUND_SECONDS, file="audio_caf_ima4.caf", container="Apple CAF (iPhone game sound)",
         ac="IMA4 ADPCM 22 kHz mono", kind="audio",
         args=asrc(rate=22050, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "adpcm_ima_qt", "-f", "caf"]),
    # Studio masters from Logic and Pro Tools on a Mac: 24-bit 96 kHz AIFF
    dict(name="audio_aiff_24bit_96k", dur=SOUND_SECONDS, file="audio_aiff_24bit_96k.aiff", container="AIFF (studio master)",
         ac="PCM 24-bit big-endian, 96 kHz", kind="audio",
         args=asrc(rate=96000, dur=SOUND_SECONDS) + ["-c:a", "pcm_s24be", "-f", "aiff"]),
    # Most MP3 rips since LAME 3.9x: variable bit rate, with the length and
    # seek table in a Xing header (audio_mp3 is constant bit rate)
    dict(name="audio_mp3_vbr", dur=SOUND_SECONDS, file="audio_mp3_vbr.mp3", container="MP3 (variable bit rate, Xing header)",
         ac="MP3 VBR (LAME -V 2)", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-q:a", "2"]),
]] + [dict(c, rare=True) for c in [
    # ---- what disks hold, fourth round (14 December 2026) ------------------
    # Sony's XAVC S cameras (and Canon's): H.264 with uncompressed PCM in an
    # MP4 whose brand is XAVC; the sound is QuickTime's 'twos', which
    # FFmpeg's MP4 writer refuses, so the file is written as QuickTime and
    # its brand set as Sony's are (xavc_brand).
    dict(name="mp4_h264_lpcm_xavc", dur=1.0, file="mp4_h264_lpcm_xavc.mp4", container="MP4 (Sony XAVC S camera)",
         vc="H.264", ac="PCM 16-bit big-endian ('twos')",
         size=(640, 360), steps=[
             ["ffmpeg"] + vsrc(640, 360, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + X264 + [
                 "-c:a", "pcm_s16be", "-shortest", "-f", "mov", "{tmp}"],
             xavc_brand]),
    # Blu-ray discs' uncompressed sound (concert and music discs): LPCM
    # in Blu-ray's own framing, in a .m2ts
    dict(name="m2ts_h264_lpcm", dur=1.0, file="m2ts_h264_lpcm.m2ts", container="MPEG-TS (Blu-ray .m2ts)",
         vc="H.264", ac="Blu-ray LPCM 16-bit stereo",
         size=(640, 360), args=vsrc(640, 360, rate=24, dur=1.0) + asrc(dur=1.0) + X264 + [
             "-c:a", "pcm_bluray", "-mpegts_m2ts_mode", "1", "-f", "mpegts"]),
    # Music DVDs: MPEG-2 with DVD's LPCM in a .VOB
    dict(name="vob_mpeg2_lpcm", dur=1.0, file="vob_mpeg2_lpcm.vob", container="DVD .VOB (music DVD)",
         vc="MPEG-2, 720x480 16:9", ac="DVD LPCM 16-bit stereo",
         size=(853, 480), args=vsrc(720, 480, rate="30000/1001", dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "mpeg2video", "-b:v", "4M", "-aspect", "16:9", "-c:a", "pcm_dvd", "-f", "dvd"]),
    # Sony IMX (D-10): MPEG-2 4:2:2 intra at 50 Mbit/s, 720x608 (576 lines
    # of picture and 32 of the blanking interval), in D-10's MXF; TV archives.
    # Top field first by the setfield filter: FFmpeg 9 has no -top option
    # (the Mac's clip FFmpeg, scripts/local/build-macos.sh, is 9.1), and
    # Ubuntu's 6.1 writes the same file either way.
    dict(name="mxf_d10_imx", dur=1.0, file="mxf_d10_imx.mxf", container="MXF D-10 (Sony IMX 50)",
         vc="MPEG-2 4:2:2 intra, 720x608, 50 Mbit/s", ac="PCM 24-bit, 4 channels",
         size=(811, 608), args=vsrc(720, 576, dur=1.0) + asrc(dur=1.0, layout="4.0") + [
             "-vf", "pad=720:608:0:32,setfield=tff", "-c:v", "mpeg2video", "-pix_fmt", "yuv422p", "-g", "1",
             "-b:v", "50M", "-minrate", "50M", "-maxrate", "50M", "-bufsize", "2000000",
             "-rc_init_occupancy", "2000000", "-intra_vlc", "1", "-qmin", "1", "-qmax", "12",
             "-dc", "10", "-ps", "1", "-flags", "+ildct+low_delay", "-aspect", "4:3",
             "-c:a", "pcm_s24le", "-f", "mxf_d10"]),
    # Avid Media Composer's own media files: OP-Atom MXF, one track per file
    # (the picture here, its sound in files beside it)
    dict(name="mxf_opatom_dnxhd", dur=1.0, file="mxf_opatom_dnxhd.mxf", container="MXF OP-Atom (Avid media file)",
         vc="Avid DNxHD 36, 1920x1080 (its sound is in files of its own)", ac="(none)",
         size=(1920, 1080), args=vsrc(1920, 1080, dur=1.0) + [
             "-c:v", "dnxhd", "-b:v", "36M", "-pix_fmt", "yuv422p", "-an", "-f", "mxf_opatom"]),
    # HDV camcorders (2004-2010): MPEG-2 1440x1080 interlaced, shown
    # 1920x1080, with MPEG Layer II, captured over FireWire to .m2t (top
    # field first by setfield, as for IMX above)
    dict(name="m2t_hdv_mpeg2", dur=1.0, file="m2t_hdv_mpeg2.m2t", container="MPEG-TS (HDV camcorder .m2t)",
         vc="MPEG-2 1440x1080 interlaced, shown 1920x1080", ac="MPEG Layer II 384 kbit/s",
         size=(1920, 1080), args=vsrc(1440, 1080, dur=1.0) + asrc(dur=1.0) + [
             "-vf", "setfield=tff", "-c:v", "mpeg2video", "-b:v", "25M", "-maxrate", "25M", "-bufsize", "7M",
             "-flags", "+ilme+ildct", "-aspect", "16:9", "-g", "12", "-bf", "2",
             "-c:a", "mp2", "-b:a", "384k", "-f", "mpegts"]),
    # Super Video CD (late 1990s-2000s): MPEG-2 480x480, shown 4:3
    dict(name="mpg_svcd", dur=1.0, file="mpg_svcd.mpg", container="MPEG-2 program stream (Super Video CD)",
         vc="MPEG-2 480x480, shown 4:3", ac="MPEG Layer II",
         size=(640, 480), args=vsrc(640, 480, rate="30000/1001", dur=1.0) + asrc(rate=44100, dur=1.0) + [
             "-target", "ntsc-svcd"]),
    # A phone video trimmed on the phone (Photos, QuickTime): the start
    # is cut by an edit list, not by re-encoding, so the file holds pictures
    # before the cut that must not be shown, and its length is the trimmed one
    dict(name="mp4_h264_editlist", dur=1.4, file="mp4_h264_editlist.mp4", container="MP4 trimmed by an edit list",
         vc="H.264 (first 0.6 s hidden by the edit list)", ac="AAC",
         size=(640, 360), steps=[
             ["ffmpeg"] + vsrc(640, 360) + asrc() + X264 + ["-g", "25"] + AAC + ["-shortest", "-f", "mp4", "{tmp}"],
             ["ffmpeg", "-ss", "0.6", "-i", "{tmp}", "-c", "copy", "-f", "mp4", "{out}"]]),
    # iTunes and HandBrake MP4s: a text subtitle track (mov_text) beside
    # the picture and sound
    dict(name="mp4_h264_movtext", dur=1.0, file="mp4_h264_movtext.mp4", container="MP4 with a subtitle track",
         vc="H.264, with a mov_text subtitle track", ac="AAC",
         size=(640, 360), files={"movtext.srt": "1\n00:00:00,000 --> 00:00:01,000\nSubtitle line\n"},
         args=vsrc(640, 360, dur=1.0) + asrc(dur=1.0) + ["-i", "{dir}/movtext.srt", "-map", "0", "-map", "1", "-map", "2"]
         + X264 + AAC + ["-c:s", "mov_text"]),
    # A browser's recording (MediaRecorder: web meetings, screen recorders
    # in the browser): WebM written as it streams, with no length, no index
    # (cues) and a segment of unknown size
    dict(name="webm_mediarecorder", dur=1.0, file="webm_mediarecorder.webm", container="WebM as a browser records it (no length, no index)",
         vc="VP8", ac="Opus",
         size=(640, 360), args=vsrc(640, 360, rate=30, dur=1.0) + asrc(dur=1.0) + [
             "-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-threads", "1", "-b:v", "300k",
             "-c:a", "libopus", "-b:a", "48k", "-f", "webm", "-live", "1"]),
    # Anime and film downloads with two languages: the first sound track
    # (Japanese) is not the default one, the second (English) is
    dict(name="mkv_h264_dual_audio", dur=1.0, file="mkv_h264_dual_audio.mkv", container="Matroska MKV, two sound tracks",
         vc="H.264", ac="AAC (Japanese) and Opus (English, the default)",
         size=(640, 360), args=vsrc(640, 360, rate=24, dur=1.0) + asrc(dur=1.0) + asrc(dur=1.0, freq=880) + [
             "-map", "0", "-map", "1", "-map", "2"] + X264 + [
             "-c:a:0", "aac", "-b:a:0", "64k", "-c:a:1", "libopus", "-b:a:1", "48k",
             "-metadata:s:a:0", "language=jpn", "-metadata:s:a:1", "language=eng",
             "-disposition:a:0", "0", "-disposition:a:1", "default"]),
    # 2000s XviD rips with quarter-pixel motion and B-frames, which many
    # DVD players and some software decoders got wrong
    dict(name="avi_xvid_qpel", dur=1.0, file="avi_xvid_qpel.avi", container="AVI (XviD rip)",
         vc="MPEG-4 Part 2 with quarter-pixel motion and B-frames (XviD tag)", ac="MP3",
         size=(640, 352), args=vsrc(640, 352, dur=1.0) + asrc(rate=44100, dur=1.0) + [
             "-c:v", "mpeg4", "-vtag", "XVID", "-q:v", "4", "-bf", "2", "-flags", "+qpel+mv4",
             "-c:a", "libmp3lame", "-b:a", "128k"]),
    # VirtualDub and AutoGK rips: MP3 of variable bit rate inside AVI
    dict(name="avi_xvid_mp3_vbr", dur=1.0, file="avi_xvid_mp3_vbr.avi", container="AVI (rip with VBR MP3)",
         vc="MPEG-4 Part 2 (XviD tag)", ac="MP3 variable bit rate",
         size=(640, 352), args=vsrc(640, 352, dur=1.0) + asrc(rate=44100, dur=1.0) + [
             "-c:v", "mpeg4", "-vtag", "XVID", "-q:v", "5", "-c:a", "libmp3lame", "-q:a", "4"]),
    # A Flash webcam or chat recording with the microphone in Speex
    dict(name="flv_flv1_speex", dur=1.0, file="flv_flv1_speex.flv", container="Flash Video FLV (webcam recording)",
         vc="Sorenson Spark (flv1)", ac="Speex 16 kHz mono",
         size=(320, 240), args=vsrc(320, 240, rate=15, dur=1.0) + asrc(rate=16000, dur=1.0, layout="mono") + [
             "-c:v", "flv", "-q:v", "6", "-c:a", "libspeex"]),
    # SD satellite or cable recording (DVB-S): MPEG-2 with two sound tracks,
    # MPEG Layer II and Dolby Digital
    dict(name="ts_dvb_two_audio", dur=1.0, file="ts_dvb_two_audio.ts", container="MPEG-TS (DVB-S TV recording, two sound tracks)",
         vc="MPEG-2 720x576 16:9", ac="MPEG Layer II and AC-3",
         size=(1024, 576), args=vsrc(720, 576, dur=1.0) + asrc(dur=1.0) + asrc(dur=1.0, freq=660) + [
             "-map", "0", "-map", "1", "-map", "2", "-c:v", "mpeg2video", "-b:v", "4M", "-aspect", "16:9",
             "-c:a:0", "mp2", "-b:a:0", "192k", "-c:a:1", "ac3", "-b:a:1", "192k", "-f", "mpegts"]),
    # An AVI download or copy that stopped halfway: its index (idx1, at the
    # end) is lost
    dict(name="truncated_avi", file="truncated_avi.avi", container="AVI, cut off halfway", vc="MPEG-4 Part 2 (XviD tag)", ac="MP3",
         size=(320, 180), post="truncate", min_played=0.3, cut_short=True,
         args=vsrc(320, 180) + asrc(rate=44100) + ["-c:v", "mpeg4", "-vtag", "XVID", "-q:v", "5",
                                                   "-c:a", "libmp3lame", "-b:a", "96k"]),
    # A TV recording whose start is missing (a recorder that joined the
    # broadcast late, or a copy cut from the middle): it begins inside a
    # 188-byte packet and inside a group of pictures (cut_head)
    dict(name="ts_cut_start", file="ts_cut_start.ts", container="MPEG-TS starting mid-packet, mid-picture",
         vc="H.264", ac="AAC",
         size=(640, 360), post="cut_head", args=vsrc(640, 360) + asrc() + X264 + ["-g", "12"] + AAC + ["-f", "mpegts"]),
    # A stream (HLS) download whose pieces were joined byte-wise into one
    # file, the stream's clock starting again at the join (an ad break, a
    # stream that restarted): two 1 s pieces, each stamped from FFmpeg's
    # start (1.4 s). FFmpeg read it as 1 s long, and mpv's clock fell back to
    # 0:00 at the join (played only 0.94 of 2 s); the app moves the second
    # piece's times on (src/player/TsJoins.h), so its length is the whole
    # file's ("whole_length": the player may not say less).
    dict(name="ts_joined_clock_reset", file="ts_joined_clock_reset.ts",
         container="MPEG-TS, two stream pieces joined byte-wise, the clock starting again at the join",
         vc="H.264", ac="AAC, 1 s + 1 s", size=(640, 360), whole_length=True,
         steps=[["ffmpeg"] + vsrc(640, 360, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-f", "mpegts", "{out}"],
                ["ffmpeg"] + vsrc(640, 360, dur=1.0) + asrc(dur=1.0, freq=660) + X264 + AAC
                + ["-f", "mpegts", "{tmp}"],
                append_tmp, written_an_hour_ago]),
    # ---- sound -------------------------------------------------------------
    # Internet radio recorded to Ogg: each song a stream of its own, one
    # after another in the same file (chained Ogg)
    dict(name="audio_ogg_chained", dur=SOUND_SECONDS, file="audio_ogg_chained.ogg", container="Ogg, two chained streams (internet radio recording)",
         ac="Vorbis, 1.5 s + 1.5 s", kind="audio",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS / 2) + [
                    "-c:a", "libvorbis", "-q:a", "2", "-metadata", "title=First song", "-f", "ogg", "{out}"],
                ["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS / 2, freq=660) + [
                    "-c:a", "libvorbis", "-q:a", "2", "-metadata", "title=Second song", "-f", "ogg", "{tmp}"],
                append_tmp]),
    # The same with Opus (Icecast radio streams and their recordings since
    # the 2010s)
    dict(name="audio_opus_chained", dur=SOUND_SECONDS, file="audio_opus_chained.opus", container="Ogg Opus, two chained streams (internet radio recording)",
         ac="Opus, 1.5 s + 1.5 s", kind="audio",
         steps=[["ffmpeg"] + asrc(dur=SOUND_SECONDS / 2) + [
                    "-c:a", "libopus", "-b:a", "48k", "-metadata", "title=First song", "-f", "ogg", "{out}"],
                ["ffmpeg"] + asrc(dur=SOUND_SECONDS / 2, freq=660) + [
                    "-c:a", "libopus", "-b:a", "48k", "-metadata", "title=Second song", "-f", "ogg", "{tmp}"],
                append_tmp]),
    # Vorbis in WebM audio (browser and youtube-dl audio before Opus)
    dict(name="audio_weba_vorbis", dur=SOUND_SECONDS, file="audio_weba_vorbis.weba", container="WebM audio",
         ac="Vorbis", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libvorbis", "-q:a", "2", "-f", "webm"]),
    # Recorded internet phone calls (VoIP, HD voice): G.722 in WAV
    dict(name="audio_wav_g722", dur=SOUND_SECONDS, file="audio_wav_g722.wav", container="WAV (recorded VoIP call)",
         ac="G.722 ADPCM 16 kHz mono", kind="audio",
         args=asrc(rate=16000, dur=SOUND_SECONDS, layout="mono") + ["-c:a", "adpcm_g722", "-f", "wav"]),
    # Sound alone in a QuickTime movie (a Mac's sound recordings and
    # exports of a film's sound)
    dict(name="audio_mov_aac", dur=SOUND_SECONDS, file="audio_mov_aac.mov", container="QuickTime MOV, sound only",
         ac="AAC", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + AAC + ["-f", "mov"]),
    # Dolby Digital Plus as a raw stream under its usual name, .ec3
    # (Dolby's demo files, streaming downloads)
    dict(name="audio_ec3", dur=SOUND_SECONDS, file="audio_ec3.ec3", container="raw E-AC-3 stream (.ec3)",
         ac="Dolby Digital Plus E-AC-3 5.1", kind="audio",
         args=asrc(dur=SOUND_SECONDS, layout="5.1") + ["-c:a", "eac3", "-b:a", "384k", "-f", "eac3"]),
]] + [dict(c, rare=True) for c in [
    # ---- what people still met that nothing above covered (December 2026) --
    # Phone videos stored turned: a portrait selfie (front camera, stored
    # turned the other way from the back camera's), and one filmed with the
    # phone upside down
    dict(name="mp4_h264_rotated270", dur=1.0, file="mp4_h264_rotated270.mp4", container="MP4 (phone, front camera)",
         vc="H.264, 320x180 stored, rotated 270° by metadata", ac="AAC",
         size=(180, 320), pre="rotate", rotation=-90, args=vsrc(320, 180, rate=30, dur=1.0) + asrc(dur=1.0) + X264 + AAC),
    dict(name="mp4_h264_rotated180", dur=1.0, file="mp4_h264_rotated180.mp4", container="MP4 (phone held upside down)",
         vc="H.264, rotated 180° by metadata", ac="AAC",
         size=(320, 180), pre="rotate", rotation=180, args=vsrc(320, 180, rate=30, dur=1.0) + asrc(dur=1.0) + X264 + AAC),
    # What iPhones record by default: HEVC 10-bit HLG HDR in a QuickTime
    # movie, stored landscape and turned to portrait, with a timecode track
    dict(name="mov_hevc10_hlg_iphone", dur=1.0, file="mov_hevc10_hlg_iphone.mov", container="QuickTime MOV (iPhone video)",
         vc="HEVC 10-bit HLG, rotated 90°, timecode track", ac="AAC",
         size=(180, 320), pre="rotate", rotation=-90,
         args=vsrc(320, 180, rate=30, dur=1.0) + asrc(dur=1.0, layout="mono") + X265[:-2] + [
             "-x265-params", "log-level=error:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc",
             "-color_primaries", "bt2020", "-color_trc", "arib-std-b67", "-colorspace", "bt2020nc",
             "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1", "-timecode", "01:02:03:04", "-f", "mov"] + AAC),
    # Phone and screen recordings (phones, Zoom, Xbox Game Bar) in MP4: the
    # frame rate follows what moves
    dict(name="mp4_h264_vfr", file="mp4_h264_vfr.mp4", container="MP4 (phone or screen recording)",
         vc="H.264, variable frame rate (30 fps, then 5 fps, then 60 fps)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, rate=60) + asrc() + [
             "-vf", "select='lt(t\\,0.7)*not(mod(n\\,2))+between(t\\,0.7\\,1.4)*not(mod(n\\,12))+gte(t\\,1.4)'",
             "-fps_mode", "vfr"] + X264 + AAC),
    # YouTube's sound alone, as yt-dlp and browsers save it: Opus in a .webm
    # with no picture
    dict(name="audio_webm_opus", dur=SOUND_SECONDS, file="audio_webm_opus.webm", container="WebM, sound only (YouTube download)",
         ac="Opus", kind="audio",
         args=asrc(dur=SOUND_SECONDS) + ["-c:a", "libopus", "-b:a", "96k", "-f", "webm"]),
    # A stream download saved as .mp4 that is MPEG-TS inside (HLS
    # downloaders, IPTV recorders)
    dict(name="wrongext_ts_named_mp4", dur=1.0, file="wrongext_ts_named_mp4.mp4", container="MPEG-TS, named .mp4 (stream download)",
         vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC + ["-f", "mpegts"]),
    # Raw AAC named .mp3 (podcast and ringtone sites, old phones)
    dict(name="wrongext_aac_named_mp3", dur=SOUND_SECONDS, file="wrongext_aac_named_mp3.mp3", container="raw AAC (ADTS), named .mp3",
         ac="AAC", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + AAC_RAW + ["-f", "adts"]),
    # A TV recording with reception errors: packets lost and damaged across
    # the middle of the file (rain on a satellite dish, a weak aerial).
    # "sound_lost": how much of its sound the damage takes out (0.60 s of
    # the 2 s: 1.408 s decoded, Ubuntu 26.04's FFmpeg 8.0, 17 December
    # 2026). mpv may play the sound after a gap at once, not at its own
    # time, so the sound track can run out that much before the picture
    # ends (play_clips.py TRACK_TO_END); so can the next one's.
    dict(name="ts_reception_errors", file="ts_reception_errors.ts", container="MPEG-TS (TV recording with reception errors)",
         vc="H.264", ac="AAC", size=(320, 180), post="ts_errors", sound_lost=0.6,
         args=vsrc(320, 180) + asrc() + X264 + ["-g", "12"] + AAC + ["-f", "mpegts"]),
    # A download that isn't finished, or a torrent with a piece missing:
    # the missing part is zeros in the middle of the file. In the MKV it
    # takes out 0.62 s of the sound (1.408 s decoded of 2.03; the MP4's
    # loses none of it), which mpv played at once after 0.70 s in one run
    # of four on 2 cores: its sound track ran out at 1.45 s of 2.
    dict(name="mkv_zeroed_piece", file="mkv_zeroed_piece.mkv", container="Matroska MKV, a piece in the middle all zeros",
         vc="H.264", ac="AAC", size=(320, 180), post="zero_piece", sound_lost=0.62,
         args=vsrc(320, 180) + asrc() + X264 + ["-g", "12"] + AAC),
    dict(name="mp4_zeroed_piece", file="mp4_zeroed_piece.mp4", container="MP4, a piece in the middle all zeros",
         vc="H.264", ac="AAC", size=(320, 180), post="zero_piece",
         args=vsrc(320, 180) + asrc() + X264 + ["-g", "12"] + AAC + ["-movflags", "+faststart"]),
    # A recorder that lost power or crashed: the WAV header's sizes were
    # never filled in (zero)
    dict(name="audio_wav_unfinished", dur=SOUND_SECONDS, file="audio_wav_unfinished.wav", container="WAV whose header was never finished",
         ac="PCM 16-bit", kind="audio", post="wav_sizes_zero",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "pcm_s16le", "-f", "wav"]),
    # A song recorded from internet radio (streamripper): it starts inside
    # an MP3 frame
    dict(name="audio_mp3_cut_start", dur=SOUND_SECONDS, file="audio_mp3_cut_start.mp3", container="MP3 starting mid-frame (radio recording)",
         ac="MP3", kind="audio", post="cut_head_bytes",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0", "-id3v2_version", "0"]),
    # Studio and recorder exports: 32-bit whole-number WAV, and a Mac's
    # AIFF-C with its sound stored the other way round ("sowt")
    dict(name="audio_wav_s32", dur=SOUND_SECONDS, file="audio_wav_s32.wav", container="WAV (extensible)",
         ac="PCM 32-bit integer", kind="audio",
         args=asrc(rate=48000, dur=SOUND_SECONDS) + ["-c:a", "pcm_s32le", "-f", "wav"]),
    dict(name="audio_aifc_sowt", dur=SOUND_SECONDS, file="audio_aifc_sowt.aif", container="AIFF-C (Mac export)",
         ac="PCM 16-bit little-endian (sowt)", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "pcm_s16le", "-f", "aiff"]),
    # MP3 sound in an MP4 (some cameras, converters and screen recorders)
    dict(name="mp4_h264_mp3", dur=1.0, file="mp4_h264_mp3.mp4", container="MP4", vc="H.264", ac="MP3",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=44100, dur=1.0) + X264 + ["-c:a", "libmp3lame", "-b:a", "96k"]),
    # HEVC in FLV ("enhanced RTMP": OBS streams and their recordings, and
    # Chinese video sites' downloads)
    dict(name="flv_hevc_aac", dur=1.0, file="flv_hevc_aac.flv", container="Flash Video FLV (enhanced, HEVC)",
         vc="HEVC (H.265)", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(rate=44100, dur=1.0) + X265 + AAC + ["-f", "flv"]),
    # Sound alone in a .mkv (music videos' sound kept, concert recordings)
    dict(name="audio_mkv_flac", dur=SOUND_SECONDS, file="audio_mkv_flac.mkv", container="Matroska MKV, sound only",
         ac="FLAC", kind="audio",
         args=asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "flac", "-f", "matroska"]),
    # AAC in AVI (phone and camera converters, some screen recorders)
    dict(name="avi_h264_aac", dur=1.0, file="avi_h264_aac.avi", container="AVI", vc="H.264", ac="AAC",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + X264 + AAC),
    # FLAC with an ID3v2 tag in front, as some Windows taggers write it
    dict(name="audio_flac_id3v2", dur=SOUND_SECONDS, file="audio_flac_id3v2.flac", container="FLAC with an ID3v2 tag in front",
         ac="FLAC", kind="audio",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "flac", "-f", "flac", "{tmp}"],
                lambda out, tmp: open(out, "wb").write(id3v2_tag("Tagged song") + open(tmp, "rb").read())]),
    # yt-dlp's sound with the video's picture as its cover (--embed-thumbnail):
    # Opus with a METADATA_BLOCK_PICTURE comment
    dict(name="audio_opus_cover", dur=SOUND_SECONDS, file="audio_opus_cover.opus", container="Ogg Opus with its cover (yt-dlp)",
         ac="Opus", kind="audio",
         steps=[["ffmpeg"] + vsrc(300, 300, dur=1.0) + ["-frames:v", "1", "-c:v", "mjpeg", "-f", "mjpeg", "{tmp}"],
                lambda out, tmp: open(out + ".meta", "w").write(
                    ";FFMETADATA1\nMETADATA_BLOCK_PICTURE=" + flac_picture_b64(open(tmp, "rb").read()) + "\n"),
                ["ffmpeg"] + asrc(dur=SOUND_SECONDS) + ["-f", "ffmetadata", "-i", "{out}.meta", "-map", "0:a", "-map_metadata", "1",
                                                       "-c:a", "libopus", "-b:a", "96k", "-f", "ogg", "{out}"],
                lambda out, tmp: os.remove(out + ".meta")]),
    # Music in Matroska audio with its cover as an attachment (mkvmerge's way)
    dict(name="audio_mka_cover", dur=SOUND_SECONDS, file="audio_mka_cover.mka", container="Matroska audio with a cover attachment",
         ac="FLAC", kind="audio",
         steps=[["ffmpeg"] + vsrc(300, 300, dur=1.0) + ["-frames:v", "1", "-c:v", "mjpeg", "-f", "mjpeg", "{out}.jpg"],
                ["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "flac", "-attach", "{out}.jpg",
                                                                    "-metadata:s:t", "mimetype=image/jpeg", "-metadata:s:t", "filename=cover.jpg",
                                                                    "-f", "matroska", "{out}"],
                lambda out, tmp: os.remove(out + ".jpg")]),
    # A US over-the-air recording (HDHomeRun, Plex DVR): MPEG-2 1080i and
    # Dolby Digital 5.1
    dict(name="ts_atsc_mpeg2_ac3", dur=1.0, file="ts_atsc_mpeg2_ac3.ts", container="MPEG-TS (US TV recording, ATSC)",
         vc="MPEG-2 1920x1080 interlaced", ac="AC-3 5.1",
         size=(1920, 1080), args=vsrc(1920, 1080, rate=30, dur=1.0) + asrc(dur=1.0, layout="5.1") + [
             "-vf", "interlace", "-c:v", "mpeg2video", "-flags", "+ildct+ilme", "-b:v", "8M",
             "-c:a", "ac3", "-b:a", "384k", "-f", "mpegts"]),
    # 360-degree cameras' clips under their own names: Insta360's .insv, an
    # MP4 with each lens's picture as a video track of its own, and GoPro
    # MAX's .360, an MP4 with the two halves of the sphere as two HEVC
    # tracks. The app didn't offer either: the Open dialog hid them, a
    # folder left them out.
    dict(name="insv_h264_two_lenses", dur=1.0, file="insv_h264_two_lenses.insv", container="Insta360 .insv (MP4, a track per lens)",
         vc="H.264, two tracks", ac="AAC",
         size=(160, 160), args=vsrc(160, 160, dur=1.0) + vsrc(160, 160, dur=1.0) + asrc(dur=1.0) + [
             "-map", "0:v", "-map", "1:v", "-map", "2:a"] + X264 + AAC + ["-f", "mp4"]),
    dict(name="gopro_max_hevc", dur=1.0, file="gopro_max_hevc.360", container="GoPro MAX .360 (MP4, two HEVC tracks)",
         vc="HEVC, two tracks", ac="AAC",
         size=(320, 104), args=vsrc(320, 104, dur=1.0) + vsrc(320, 104, dur=1.0) + asrc(dur=1.0) + [
             "-map", "0:v", "-map", "1:v", "-map", "2:a"] + X265 + ["-tag:v", "hvc1"] + AAC + ["-f", "mp4"]),
    # An album ripped to one FLAC with its track list in a .cue sheet
    dict(name="audio_cue_flac", dur=SOUND_SECONDS, file="audio_cue_flac.cue", container="CUE sheet of one FLAC album file",
         ac="FLAC, two tracks", kind="audio",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=SOUND_SECONDS) + ["-c:a", "flac", "{out}.flac"],
                lambda out, tmp: open(out, "w", encoding="utf-8").write(
                    'PERFORMER "Test"\nTITLE "Album"\nFILE "' + os.path.basename(out) + '.flac" WAVE\n'
                    '  TRACK 01 AUDIO\n    TITLE "One"\n    INDEX 01 00:00:00\n'
                    '  TRACK 02 AUDIO\n    TITLE "Two"\n    INDEX 01 00:01:50\n')]),
]]

# Controls: files that MUST fail, so every run also proves its checks can
# fail on that machine. play_clips.py counts a control as passed only when it
# fails for the expected reason ("black", "unplayable", "silent",
# "silent_late", "silent_end", "silent_start", "still", "still_late",
# "lost_late" or "ran_out").
# Where the late controls' pictures are lost (s, of their 2 s).
LATE_LOSS_AT = 1.0
# Where the silent-end control's tone stops (s, of its SOUND_SECONDS).
SILENT_END_AT = 2.1
# Where the silent-start control's tone begins (s, of its SOUND_SECONDS).
SILENT_START_AT = 1.0


# Songs cut off short of the 75% bar (cut_song): how much of each is left,
# of its sound (WAV, cut on a whole sample) or of its bytes (MP3).
CUT_SONGS = (("mp3", 2.0, 0.70), ("mp3", 1.0, 0.72), ("wav", 2.0, 0.64), ("wav", 1.0, 0.72))


def cut_song(path, share):
    """Keeps the first `share` of a sound file, as an interrupted download
    or copy leaves it, its header still stating the whole length: of a
    WAV's samples (on a whole sample frame, its RIFF and data sizes as
    they were), of any other file's bytes."""
    with open(path, "rb") as f:
        data = f.read()
    keep = len(data) * share
    if data[:4] == b"RIFF" and data[8:12] == b"WAVE":
        at, align = 12, None
        while at + 8 <= len(data):
            kind, size = data[at:at + 4], struct.unpack("<I", data[at + 4:at + 8])[0]
            if kind == b"fmt ":
                align = struct.unpack("<H", data[at + 20:at + 22])[0]
            elif kind == b"data" and align:
                keep = at + 8 + int(size // align * share) * align
                break
            at += 8 + size + size % 2
        else:
            raise ValueError(f"{path}: no fmt and data chunks")
    with open(path, "wb") as f:
        f.write(data[:int(keep)])


def silent_start_wav(rate=44100):
    """A 16-bit stereo WAV of SOUND_SECONDS: zeros until SILENT_START_AT,
    then a 440 Hz tone at -6 dB to its end (written here: the clips' FFmpeg
    builds have no filter that delays a sound)."""
    n, start = round(rate * SOUND_SECONDS), round(rate * SILENT_START_AT)
    frames = bytearray(4 * n)
    for i in range(start, n):
        v = round(16384 * math.sin(2 * math.pi * 440 * (i - start) / rate))
        struct.pack_into("<hh", frames, 4 * i, v, v)
    fmt = struct.pack("<HHIIHH", 1, 2, rate, rate * 4, 4, 16)
    return (b"RIFF" + struct.pack("<I", 36 + len(frames)) + b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt
            + b"data" + struct.pack("<I", len(frames)) + bytes(frames))

CONTROLS = [
    dict(name="control_black_video", file="control_black_video.mp4", container="MP4",
         vc="H.264, all-black picture", ac="AAC", size=(640, 360), expect="black",
         args=["-f", "lavfi", "-i", "color=c=black:size=640x360:rate=25:duration=2"] + asrc() + X264 + AAC),
    dict(name="control_not_media", file="control_not_media.mp4", container="(text file named .mp4)",
         vc="—", ac="—", expect="unplayable", text="This is not a video file.\n"),
    # Plays to its end, with sound, a bright picture full of contrast, and
    # the right shape, but its picture never changes (colour bars): it must
    # be caught by the check that the picture moves (play_clips.py,
    # MOVE_GAP), as a file whose later pictures were lost is.
    dict(name="control_still_video", file="control_still_video.mp4", container="MP4",
         vc="H.264, a picture that never changes", ac="AAC", size=(640, 360), expect="still",
         args=["-f", "lavfi", "-i", "smptebars=size=640x360:rate=25:duration=2"] + asrc() + X264 + AAC),
    # Pictures lost late: these two move as they should for their first
    # half, then freeze, or go black, from LATE_LOSS_AT on. Only the late
    # pair of frames (play_clips.py, move_pair) can catch them: the frame
    # the other checks judge (0.3 s), and an early pair (0.3 s and 0.6 s),
    # all fall before the loss, and the late pair (1.4 s and 1.55 s of
    # these 2 s clips, then each frame to 1.7 s, as those two are the
    # same) after it. So if the late pair, or its check for a black or
    # flat picture, stops working, these pass, and the run fails; the four
    # controls above fail for other reasons, whatever the late check does.
    # play_clips_test.py (check_late_controls) holds the loss between the
    # two pairs.
    dict(name="control_freezes_late", file="control_freezes_late.mp4", container="MP4",
         vc="H.264, moves, then one picture from halfway", ac="AAC", size=(640, 360), expect="still_late",
         args=vsrc(640, 360) + asrc() + X264 + AAC
         + ["-vf", f"trim=end={LATE_LOSS_AT},tpad=stop_mode=clone:stop_duration={2.0 - LATE_LOSS_AT}"]),
    dict(name="control_black_late", file="control_black_late.mp4", container="MP4",
         vc="H.264, moves, then black from halfway", ac="AAC", size=(640, 360), expect="lost_late",
         args=vsrc(640, 360) + asrc() + X264 + AAC
         + ["-vf", f"drawbox=enable='gte(t,{LATE_LOSS_AT})':color=black:t=fill"]),
    # Plays to its end, decoded, but every sample is zero: it must be
    # caught by the check that the sound can be heard (its peak level).
    dict(name="control_silent_sound", dur=SOUND_SECONDS, file="control_silent_sound.wav", container="WAV",
         ac="PCM 16-bit, silence", kind="audio", expect="silent",
         args=["-f", "lavfi", "-i", "anullsrc=sample_rate=44100:channel_layout=stereo",
               "-t", str(SOUND_SECONDS), "-c:a", "pcm_s16le"]),
    # Plays to its end, decoded, heard at its start, then every sample from
    # 1 s on is zero (apad, a filter every FFmpeg command has: see
    # clip_ffmpeg_parts.py), as a copy whose sound is lost after its first moments:
    # it must be caught by the check that the sound is still heard late
    # (play_clips.py, LATE_SOUND), not by its peak, which its first second
    # sets.
    dict(name="control_silent_late", dur=SOUND_SECONDS, file="control_silent_late.wav", container="WAV",
         ac="PCM 16-bit, a tone for 1 s, then silence", kind="audio", expect="silent_late",
         args=asrc(rate=44100, dur=1.0) + ["-af", "apad", "-t", str(SOUND_SECONDS), "-c:a", "pcm_s16le"]),
    # The same, its tone lasting to 70% of the clip (SILENT_END_AT), so it is
    # heard late, and the check that it is still heard late passes it: it
    # must be caught by the check that the sound is heard to near its end
    # (play_clips.py, SOUND_TO_END), as a copy whose sound is lost at 70%.
    dict(name="control_silent_end", dur=SOUND_SECONDS, file="control_silent_end.wav", container="WAV",
         ac="PCM 16-bit, a tone for 2.1 s, then silence", kind="audio", expect="silent_end",
         args=asrc(rate=44100, dur=SILENT_END_AT) + ["-af", "apad", "-t", str(SOUND_SECONDS), "-c:a", "pcm_s16le"]),
    # Silent for its first second (SILENT_START_AT), then a tone to its end,
    # as a tracker song read out of step, which loses its first note: it is
    # heard, heard late and to its end, so it must be caught by the check
    # that the sound is heard from near its start (play_clips.py,
    # START_SOUND).
    dict(name="control_silent_start", dur=SOUND_SECONDS, file="control_silent_start.wav", container="WAV",
         ac="PCM 16-bit, silence for 1 s, then a tone", kind="audio", expect="silent_start",
         data=silent_start_wav),
] + [
    # Songs cut off short of the 75% bar, as an interrupted download leaves
    # them: the header still states the whole length (the MP3's first frame,
    # LAME's and FFmpeg's Info header, whose length mpv takes; the WAV's RIFF
    # and data sizes, which FFmpeg holds to the file's size, so mpv says the
    # cut WAV's own length). Each plays to its cut, where the cut MP3's
    # position then stands still for up to 0.8 s before the app says the
    # file ended. They must be caught by the sound decoded in all
    # (play_clips.py, SOUND_COUNTS): judged by the playing time, which
    # forgives a position standing still by up to a block, a 2 s MP3 cut to
    # 64-72% passed in about one run in four, and, with #513's
    # gapless-audio=no, a 1 s MP3 cut to 72% in 6 runs of 6.
    dict(name=f"control_cut_song_{ext}_{dur:g}s", dur=dur, file=f"control_cut_song_{ext}_{dur:g}s.{ext}",
         container=ext.upper() + f", cut off at {share:.0%} (its header states the whole length)", kind="audio",
         ac="MP3" if ext == "mp3" else "PCM 16-bit", expect="ran_out",
         steps=[["ffmpeg"] + asrc(rate=44100, dur=dur)
                + (["-c:a", "libmp3lame", "-b:a", "128k"] if ext == "mp3" else ["-c:a", "pcm_s16le"]) + ["{out}"],
                lambda out, tmp, share=share: cut_song(out, share)])
    for ext, dur, share in CUT_SONGS
]


def damage(path, how):
    """Break a finished file the way real files get broken."""
    size = os.path.getsize(path)
    if how == "truncate":
        # An interrupted download or copy: only the first half arrived. In
        # an MP4 written without faststart the index (moov) is at the end,
        # so it is lost; Matroska is readable up to the cut.
        with open(path, "r+b") as f:
            f.truncate(size // 2)
    elif how == "cut_head":
        # A recording that joined late, or a piece copied from the middle:
        # the first 3% of the file is gone, cut inside a 188-byte packet
        # (and inside a group of pictures), so it starts mid-packet.
        cut = size * 3 // 100
        cut += 1 if cut % 188 == 0 else 0
        with open(path, "rb") as f:
            f.seek(cut)
            rest = f.read()
        with open(path, "wb") as f:
            f.write(rest)
    elif how == "cut_head_bytes":
        # A recording that began inside a frame: the first 1000 bytes are
        # gone (an MP3 frame at 128 kb/s is 418 bytes).
        with open(path, "rb") as f:
            rest = f.read()[1000:]
        with open(path, "wb") as f:
            f.write(rest)
    elif how == "zero_piece":
        # A piece of a download that never came (a torrent client keeps
        # the file at full size, zeros where pieces are missing): 16 KB
        # from 40% of the way in.
        with open(path, "r+b") as f:
            f.seek(size * 40 // 100)
            f.write(b"\0" * min(16384, size // 8))
    elif how == "ts_errors":
        # Reception errors: from 30% to 70% of the file, every 7th 188-byte
        # packet is lost and every 11th has 20 bytes of noise in its
        # payload (a fixed pattern, so every run makes the same file).
        with open(path, "rb") as f:
            data = f.read()
        n = len(data) // 188
        out = bytearray()
        for i in range(n):
            pkt = bytearray(data[i * 188:(i + 1) * 188])
            if n * 3 // 10 <= i < n * 7 // 10:
                if i % 7 == 0:
                    continue
                if i % 11 == 0:
                    pkt[100:120] = bytes((i * 37 + k * 101) & 0xFF for k in range(20))
            out += pkt
        with open(path, "wb") as f:
            f.write(out + data[n * 188:])
    elif how == "wav_sizes_zero":
        # The RIFF and data sizes that a recorder writes last, never
        # written: both zero.
        with open(path, "r+b") as f:
            head = f.read(4096)
            f.seek(4)
            f.write(b"\0\0\0\0")
            at = head.find(b"data")
            f.seek(at + 4)
            f.write(b"\0\0\0\0")
    elif how == "zero_head":
        # A damaged start: the first 4 KB (file type and index) are zeros.
        with open(path, "r+b") as f:
            f.write(b"\0" * min(4096, size))
    else:
        raise ValueError(how)


# Each FFmpeg call gets a time limit. The slowest clip (4K HEVC 10-bit) takes
# 2.2 s on CI while the app builds beside it, and took at most 8.4 s in 5,900
# local calls on loaded machines (three generators at once on 4 cores; two on
# 2 cores beside two busy loops), so a call still running at 30 s is stuck,
# not slow. Once, on a CI machine, one call hung and kept the check
# busy until its 5-minute cap cut it off, before any clip played and with no
# word of which clip it was. Now a stuck call is killed with any process it started,
# named, and tried once more; a clip that is still not made is listed under
# "skipped" with the reason, and the run fails (unless --allow-skip names it),
# so a missing clip can never pass. After --max-stuck stuck calls the run
# stops trying: the clips not yet made are skipped, and it fails at once.
CALL_LIMIT = 30.0
MAX_STUCK = 3


def run_once(cmd, limit):
    """Run one command, its output (stdout and stderr together) captured, its
    stdin empty. Returns (CompletedProcess, stuck): stuck is True when it was
    still running after `limit` seconds and was killed (None: no limit)."""
    kw = {}
    if os.name == "posix":
        # A process group of its own, to kill it with anything it started:
        # a child that outlived it would keep the output pipe open.
        kw["start_new_session"] = True
    proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, errors="replace", **kw)
    try:
        out, _ = proc.communicate(timeout=limit)
        return subprocess.CompletedProcess(cmd, proc.returncode, out), False
    except subprocess.TimeoutExpired:
        pass
    try:
        if os.name == "posix":
            os.killpg(proc.pid, signal.SIGKILL)
        else:
            proc.kill()
    except OSError:
        pass
    try:
        out, _ = proc.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        # Something that left the process group still holds the pipe open:
        # give up on the output (FFmpeg itself is dead, or dies now).
        proc.kill()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass
        proc.stdout.close()
        out = "(no output: the pipe stayed open after the kill)"
    # Never a success: FFmpeg may have exited 0 while something it started
    # still wrote to the pipe, so its output file can be incomplete.
    return subprocess.CompletedProcess(cmd, -9, out or ""), True


class Runner:
    """Runs the FFmpeg calls, each under the time limit, and writes each
    command and its output to the log. A call that is stuck (or killed by a
    signal) is tried once more; if that fails too, the result carries a
    `failure` line naming the clip and what happened."""

    def __init__(self, log, limit, max_stuck):
        self.log = log
        self.lock = threading.Lock()   # clips may be made several at a time (--jobs)
        self.limit = limit if limit and limit > 0 else None
        self.max_stuck = max_stuck
        self.stuck = []          # the clip of each call killed at the limit
        self.slowest = (0.0, "")

    def gave_up(self):
        return self.max_stuck > 0 and len(self.stuck) >= self.max_stuck

    def __call__(self, cmd, what):
        for attempt in (1, 2):
            start = time.monotonic()
            p, stuck = run_once(cmd, self.limit)
            took = time.monotonic() - start
            with self.lock:
                self.log.write("$ " + " ".join(cmd) + "\n" + p.stdout + "\n")
            if not stuck and p.returncode >= 0:
                with self.lock:
                    if took > self.slowest[0]:
                        self.slowest = (took, what)
                if attempt == 2:
                    print(f"{what}: made on the second try ({took:.1f} s)", flush=True)
                return p
            if stuck:
                with self.lock:
                    self.stuck.append(what)
                msg = (f"FFmpeg call for {what} still running after {self.limit:g} s "
                       f"(try {attempt} of 2), killed")
            else:
                msg = f"FFmpeg call for {what} was killed by signal {-p.returncode} (try {attempt} of 2)"
            with self.lock:
                self.log.write(msg + "\n$ " + " ".join(cmd) + "\n")
            print(msg + ": " + " ".join(cmd), file=sys.stderr, flush=True)
            if attempt == 1 and not self.gave_up():
                continue
            p.failure = msg
            return p


def last_error(text):
    lines = [l.strip() for l in text.strip().splitlines() if l.strip()]
    for l in reversed(lines):
        if "Unknown encoder" in l or "Encoder not found" in l or "not found" in l.lower():
            return l
    return lines[-1] if lines else "ffmpeg failed"


def needed_encoders():
    """The encoders the clips ask for by name (-c:v, -c:a, -c:s, -c)."""
    names = set()
    for c in CLIPS + CONTROLS:
        a = c.get("args", [])
        for i, x in enumerate(a[:-1]):
            if x == "-c" or x.startswith("-c:"):
                names.add(a[i + 1])
    names.discard("copy")
    return sorted(names)


def check_encoders(ffmpeg):
    """0: this FFmpeg has every encoder needed_encoders() names; 1: some are
    missing (printed); 2: FFmpeg didn't run."""
    try:
        p = subprocess.run([ffmpeg, "-hide_banner", "-encoders"], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as e:
        print(f"error: could not run {ffmpeg}: {e}", file=sys.stderr)
        return 2
    have, listing = set(), False
    for line in p.stdout.splitlines():
        if line.strip().startswith("------"):
            listing = True
        elif listing and line.split():
            # " V....D msmpeg4   MPEG-4 part 2 Microsoft variant version 3 (codec msmpeg4v3)":
            # FFmpeg takes an encoder's name, or the name of the codec it
            # encodes (that is what -c:v msmpeg4v3 means).
            parts = line.split()
            if len(parts) >= 2:
                have.add(parts[1])
                m = re.search(r"\(codec (\S+)\)\s*$", line)
                if m:
                    have.add(m.group(1))
    if p.returncode != 0 or not have:
        print(f"error: {ffmpeg} -encoders failed: {(p.stdout.strip().splitlines() or ['no output'])[-1]}",
              file=sys.stderr)
        return 2
    missing = [e for e in needed_encoders() if e not in have]
    if missing:
        print(f"missing encoders: {' '.join(missing)}")
        return 1
    print(f"all {len(needed_encoders())} encoders the clips need are there")
    return 0


def manifest_entry(c, nbytes):
    """Clip `c`'s entry in the manifest (as play_clips.py reads it), for a
    file of `nbytes` bytes; make_clip adds "expect" or "control"."""
    w, h = c.get("size", (0, 0))
    entry = {
        "name": c["name"], "file": c["file"], "kind": c.get("kind", "video"),
        "container": c["container"], "video_codec": c.get("vc", ""),
        "audio_codec": c.get("ac", ""), "display_w": w, "display_h": h,
        "duration": c.get("dur", 2.0), "bytes": nbytes,
    }
    for key in ("subtitle", "rare", "offered", "note", "min_played", "one_frame", "cut_short", "message_has", "block",
                "audio_decoder", "whole_length", "channel_peaks", "channel_peak_slack", "output_gain", "loud_start",
                "sound_ends", "sound_lost"):
        if key in c:
            entry[key] = c[key]
    return entry


# How far a channel's peak in the whole decoded file may be from the clip's
# "file_peaks" (dB): as far as play_clips.py lets the player's reading be.
FILE_PEAK_SLACK = 1.5


def file_peaks(text):
    """Each channel's peak in dB, in order, from FFmpeg's astats report
    ("Peak level dB: -8.726098" after "Channel: 1"); -inf for silence."""
    peaks = []
    for line in text.splitlines():
        m = re.search(r"\bPeak level dB:\s*(\S+)", line)
        if m:
            try:
                peaks.append(float(m.group(1)))
            except ValueError:
                pass
    return peaks


def file_peak_problem(want, got):
    """Why measured peaks `got` don't match the clip's "file_peaks" `want`
    ([[name, dB], ...]), or None if they do."""
    if len(got) != len(want):
        return f"the decoded file has {len(got)} channels, {len(want)} expected"
    off = [f"{name} peaks at {g:.1f} dB, not {w:.1f}" for (name, w), g in zip(want, got)
           if not abs(g - w) <= FILE_PEAK_SLACK]
    return "decoded whole: " + "; ".join(off) if off else None


DECODERS = {}


def has_decoder(ffmpeg, name):
    """Whether this FFmpeg lists decoder `name` (ffmpeg -decoders). True if
    the list can't be read: the measure then runs, and fails, as before."""
    if ffmpeg not in DECODERS:
        have, listing = set(), False
        try:
            p = subprocess.run([ffmpeg, "-hide_banner", "-decoders"], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, timeout=60)
            lines = p.stdout.splitlines()
        except (OSError, subprocess.SubprocessError):
            lines = []
        for line in lines:
            if line.strip().startswith("------"):
                listing = True
            elif listing and len(line.split()) >= 2:
                have.add(line.split()[1])
        DECODERS[ffmpeg] = have
    return not DECODERS[ffmpeg] or name in DECODERS[ffmpeg]


def check_file_peaks(c, out, args, run):
    """Decodes clip `c`'s file `out` whole and returns why its channels'
    peaks are off (see file_peak_problem), or None. A clip that lists
    "file_peaks_samples" is measured over that many samples from its start:
    a format whose padding older FFmpeg plays as sound, and the app's player
    cuts (DSS dictation, src/player/DssEnd.h)."""
    stats = "astats=measure_perchannel=Peak_level:measure_overall=none"
    if c.get("file_peaks_samples"):
        stats = f"atrim=end_sample={int(c['file_peaks_samples'])}," + stats
    cmd = [args.ffmpeg, "-hide_banner", "-nostdin", "-loglevel", "info", "-i", out,
           "-af", stats, "-f", "null", "-"]
    p = run(cmd, c["name"] + " (peaks)")
    if getattr(p, "failure", None):
        return p.failure
    return file_peak_problem(c["file_peaks"], file_peaks(p.stdout))


def make_clip(c, args, run):
    """Makes one clip. Returns ("clip" | "control" | "skip", its manifest entry
    or its skip line)."""
    if run.gave_up():
        reason = f"not tried: stopped after {len(run.stuck)} stuck FFmpeg calls"
        print(f"SKIP {c['name']}: {reason}")
        return "skip", {"name": c["name"], "reason": reason}
    kind = c.get("kind", "video")
    out = os.path.join(args.out_dir, c["file"])
    # -nostdin: FFmpeg reads no keys (its stdin is empty anyway).
    base = [args.ffmpeg, "-hide_banner", "-nostdin", "-loglevel", "error", "-y"]
    helpers = []
    for fname, text in c.get("files", {}).items():   # e.g. a subtitle file
        fpath = os.path.join(args.out_dir, fname)
        with open(fpath, "w", encoding="utf-8") as f:
            f.write(text)
        helpers.append(fpath)
    c = dict(c, args=[a.replace("{dir}", args.out_dir) for a in c.get("args", [])])
    if "text" in c or "data" in c:
        data = c.get("data")
        with open(out, "wb") as f:
            # data: bytes, or a function that makes them (DSD files)
            f.write((data() if callable(data) else data) if "data" in c else c["text"].encode("utf-8"))
        p = subprocess.CompletedProcess([], 0, "")
    elif "steps" in c:
        # More than one command (offered_clips.py): FFmpeg, then a tool
        # such as sox, or a Python function that wraps FFmpeg's output.
        tmp = out + ".tmp.wav"   # mpcenc reads a WAV only by that name
        p = subprocess.CompletedProcess([], 0, "")
        for step in c["steps"]:
            if callable(step):
                try:
                    step(out, tmp)
                except Exception as e:  # noqa: BLE001 -- any fault skips this clip alone
                    p = subprocess.CompletedProcess([], 1, f"{c['name']}: {type(e).__name__}: {e}")
            else:
                cmd = [x.replace("{out}", out).replace("{tmp}", tmp) for x in step]
                if cmd[0] == "ffmpeg":
                    cmd = base + cmd[1:]
                elif shutil.which(cmd[0]) is None:
                    p = subprocess.CompletedProcess(cmd, 1, f"{cmd[0]} not found (needed for {c['file']})")
                    break
                p = run(cmd, c["name"])
            if p.returncode != 0 or getattr(p, "failure", None):
                break
        if os.path.exists(tmp):
            os.remove(tmp)
    elif c.get("pre") == "rotate":
        # Encode upright, then copy into a new file whose display
        # matrix says "rotate 90°" (what phones write).
        plain = out + ".plain.mp4"
        p = run(base + c["args"] + ["-shortest", plain], c["name"])
        if p.returncode == 0:
            p = run(base + ["-display_rotation", str(c.get("rotation", 90)), "-i", plain, "-c", "copy", out], c["name"] + " (rotation)")
        if os.path.exists(plain):
            os.remove(plain)
    else:
        p = run(base + c["args"] + (["-shortest"] if kind == "video" and "-an" not in c["args"] else []) + [out], c["name"])
    for fpath in helpers:
        os.remove(fpath)
    if p.returncode == 0 and os.path.exists(out) and c.get("post"):
        damage(out, c["post"])
    made = os.path.exists(out) and (os.path.getsize(out) > 0 or c.get("data") == b"")
    if p.returncode != 0 or not made or getattr(p, "failure", None):
        reason = getattr(p, "failure", None) or last_error(p.stdout)
        print(f"SKIP {c['name']}: {reason}")
        if os.path.exists(out):
            os.remove(out)
        return "skip", {"name": c["name"], "reason": reason}
    unchecked = None
    if c.get("file_peaks") and c.get("file_peaks_decoder") and not has_decoder(args.ffmpeg, c["file_peaks_decoder"]):
        unchecked = f"this FFmpeg has no {c['file_peaks_decoder']} decoder to measure its peaks"
        print(f"note: {c['name']}: made, peaks not measured: {unchecked}")
    elif c.get("file_peaks"):
        reason = check_file_peaks(c, out, args, run)
        if reason:
            print(f"SKIP {c['name']}: {reason}")
            os.remove(out)
            return "skip", {"name": c["name"], "reason": reason}
    entry = manifest_entry(c, os.path.getsize(out))
    if unchecked:
        entry["file_peaks_unchecked"] = unchecked
    print(f"made {c['file']:28s} {os.path.getsize(out) // 1024:6d} KB")
    if c.get("expect") == "refused":
        # Damaged or unplayable on purpose: a test of how the app
        # refuses it (quickly, with a message), listed with the clips.
        entry["expect"] = "refused"
        return "clip", entry
    if "expect" in c:
        entry["control"] = c["expect"]
        return "control", entry
    return "clip", entry


HERE = os.path.dirname(os.path.abspath(__file__))


def offered_module():
    """offered_clips.py, loaded by its path: under python -I this script's
    folder is not on the import path."""
    spec = importlib.util.spec_from_file_location("offered_clips", os.path.join(HERE, "offered_clips.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def app_offers():
    """The file types the Open dialog and folder reading take
    (mediaExtensions() in src/playlist/MediaFiles.cpp)."""
    with open(os.path.join(HERE, "..", "..", "src", "playlist", "MediaFiles.cpp"), encoding="utf-8") as f:
        text = f.read()
    block = text[text.index("mediaExtensions(bool"):text.index("nonMediaExtensions()")]
    quoted = re.findall(r'"([^"\n]*)"', block)
    odd = [q for q in quoted if not re.fullmatch(r"[a-z0-9+\-]+", q)]
    found = set(quoted)
    # A list read wrong would let every check below pass: so few types, or
    # one in a form this reading doesn't expect, is a fault of its own.
    if odd or len(found) < 80:
        raise ValueError(f"MediaFiles.cpp's mediaExtensions() read as {len(found)} types"
                         + (f", with unexpected entries {odd[:5]}" if odd else "")
                         + ": the reading in generate_clips.py needs updating")
    return found


def check_offered(clips, mod):
    """Every type the app offers has a sample (or is named in NO_SAMPLE).
    Returns the lines to print and whether it holds."""
    # (A clip with no extension, as people's files have, offers no type.)
    have = {os.path.splitext(c["file"])[1][1:].lower() for c in clips if c.get("expect") != "refused"} - {""}
    try:
        offered = app_offers()
    except ValueError as e:
        return [f"error: {e}"], False
    missing = sorted(offered - have - set(mod.NO_SAMPLE))
    stale = sorted(set(mod.NO_SAMPLE) & have | set(mod.NO_SAMPLE) - offered)
    none = sorted(offered & set(mod.NO_SAMPLE))
    lines = [f"the app offers {len(offered)} file types; {len(offered & have)} have a sample here"
             + (f", {len(none)} have none (" + ", ".join(f".{e} ({mod.NO_SAMPLE[e]})" for e in none) + ")"
                if none else "")]
    if missing:
        lines.append("error: offered, with no sample: " + " ".join("." + e for e in missing)
                     + " (add one to tests/formats/offered_clips.py, or name it in NO_SAMPLE there)")
    if stale:
        lines.append("error: named in NO_SAMPLE but sampled, or no longer offered: "
                     + " ".join("." + e for e in stale))
    return lines, not missing and not stale

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out_dir", nargs="?")
    ap.add_argument("--check-encoders", action="store_true",
                    help="make no clips: check that --ffmpeg has every encoder the clips need")
    ap.add_argument("--ffmpeg", default=shutil.which("ffmpeg") or "ffmpeg")
    ap.add_argument("--only", default="", help="comma-separated clip names")
    ap.add_argument("--min-clips", type=int, default=20)
    ap.add_argument("--allow-skip", default="",
                    help="comma-separated clip names that may be skipped; any other skip fails")
    ap.add_argument("--call-limit", type=float, default=CALL_LIMIT,
                    help=f"seconds one FFmpeg call may take before it counts as stuck, is killed "
                         f"and tried once more (default {CALL_LIMIT:g}; 0: no limit)")
    ap.add_argument("--max-stuck", type=int, default=MAX_STUCK,
                    help=f"after this many stuck calls, make no more clips and fail (default {MAX_STUCK}; 0: never)")
    ap.add_argument("--offered", action="store_true",
                    help="also a sample of every other type the app offers (offered_clips.py); "
                         "fails if an offered type has none")
    ap.add_argument("--check-offered", action="store_true",
                    help="make no clips: check that every type the app offers has a sample")
    ap.add_argument("--jobs", type=int, default=1, help="clips made at a time (default 1)")
    ap.add_argument("--check-inputs", action="store_true",
                    help="make no clips: exit 0 only if the clips in OUT_DIR were made from files of "
                         "the repository that are all the same now (OUT_DIR/inputs.json)")
    ap.add_argument("--ffmpeg-version", action="store_true",
                    help="make no clips: print --ffmpeg's version line as inputs.json records it "
                         "(exit 1 if FFmpeg doesn't run)")
    args = ap.parse_args()
    # On Windows, output to a pipe is in the ANSI code page, and one letter
    # outside it (say, of a user name in a path) would stop this script.
    # Line by line: CI writes this to a file, which shows how far it got even
    # if the run is cut off.
    sys.stdout.reconfigure(errors="replace", line_buffering=True)
    if args.check_encoders:
        return check_encoders(args.ffmpeg)
    if args.ffmpeg_version:
        version = ffmpeg_version(args.ffmpeg)
        if not version:
            print(f"{args.ffmpeg}: no version line (it doesn't run, exits with an error or says nothing)",
                  file=sys.stderr)
            return 1
        print(version)
        return 0
    if args.check_inputs:
        if not args.out_dir:
            ap.error("--check-inputs needs OUT_DIR")
        return check_inputs(args.out_dir, args.ffmpeg)
    offered = []
    if args.offered or args.check_offered:
        mod = offered_module()
        offered = mod.offered(sys.modules[__name__])
        lines, ok = check_offered(CLIPS + offered, mod)
        print("\n".join(lines))
        if args.check_offered:
            return 0 if ok else 1
        if not ok:
            return 1
    if not args.out_dir:
        ap.error("OUT_DIR is needed (or --check-encoders, --check-offered)")

    os.makedirs(args.out_dir, exist_ok=True)
    only = {n for n in args.only.split(",") if n}
    todo = CLIPS + offered + CONTROLS
    todo = [c for c in todo if not only or c["name"] in only]
    log_path = os.path.join(args.out_dir, "generate.log")
    with open(log_path, "w", encoding="utf-8") as log:
        run = Runner(log, args.call_limit, args.max_stuck)
        version = ffmpeg_version(args.ffmpeg)
        log.write(f"$ {args.ffmpeg} -hide_banner -version\n{version}\n")
        print(version or "ffmpeg: version unknown")
        made = [None] * len(todo)

        def one(i):
            try:
                made[i] = make_clip(todo[i], args, run)
            except Exception as e:  # noqa: BLE001
                # A fault in Python (a data function, a full disk): this clip
                # is skipped, with why, and the run fails as for any skip,
                # instead of a traceback after the other clips.
                reason = f"{type(e).__name__}: {e}"
                print(f"SKIP {todo[i]['name']}: {reason}")
                made[i] = ("skip", {"name": todo[i]["name"], "reason": reason})

        if args.jobs > 1:
            # Threads: each clip is a separate FFmpeg (or tool) process; the
            # manifest keeps the list's order whatever finishes first.
            with ThreadPoolExecutor(max_workers=args.jobs) as pool:
                list(pool.map(one, range(len(todo))))
        else:
            for i in range(len(todo)):
                one(i)
    clips = [e for k, e in made if k == "clip"]
    controls = [e for k, e in made if k == "control"]
    skipped = [e for k, e in made if k == "skip"]

    with open(os.path.join(args.out_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump({"clips": clips, "controls": controls, "skipped": skipped}, f, indent=2)
    write_inputs(args.out_dir, version)
    nv = sum(1 for c in clips if c["kind"] == "video")
    print(f"{len(clips)} clips ({nv} video, {len(clips) - nv} audio-only), "
          f"{len(controls)} controls, {len(skipped)} skipped")
    if run.slowest[1]:
        print(f"slowest FFmpeg call: {run.slowest[1]}, {run.slowest[0]:.1f} s (limit {args.call_limit:g} s)")
    if run.stuck:
        print(f"stuck FFmpeg calls, killed at the limit: {', '.join(run.stuck)}")
    if run.gave_up():
        print(f"error: stopped after {len(run.stuck)} stuck FFmpeg calls ({', '.join(run.stuck)})",
              file=sys.stderr)
        return 1
    allowed = {n for n in args.allow_skip.split(",") if n}
    not_allowed = [sk["name"] for sk in skipped if sk["name"] not in allowed]
    if not_allowed:
        print(f"error: could not make {', '.join(not_allowed)} (not on --allow-skip)", file=sys.stderr)
        return 1
    if len(clips) < args.min_clips:
        print(f"error: fewer than {args.min_clips} clips were made", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
