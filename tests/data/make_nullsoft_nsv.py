#!/usr/bin/env python3
"""Writes nullsoft_6s.nsv: 6 s of Nullsoft video (Winamp, SHOUTcast TV),
160x90 VP8 at 25 pictures a second with an MP3 tone, packed as the format
check's off_nsv is (tests/formats/offered_clips.py, wrap_nsv): an NSVf
header with an empty table of contents, as a stream recorder leaves it,
then a chunk a picture. FFmpeg can't write the format.

    python3 -I make_nullsoft_nsv.py nullsoft_6s.nsv     # in tests/data, with ffmpeg
"""
import os
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "formats"))
import offered_clips  # noqa: E402


def ffmpeg(*args):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *args], check=True)


out = sys.argv[1]
with tempfile.TemporaryDirectory() as tmp:
    ivf = os.path.join(tmp, "v.ivf")
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=160x90:rate=25:duration=6", "-c:v", "libvpx", "-deadline", "good",
           "-b:v", "40k", "-g", "25", "-an", "-f", "ivf", ivf)
    ffmpeg("-f", "lavfi", "-i", "sine=frequency=440:sample_rate=22050:duration=6", "-ac", "1",
           "-c:a", "libmp3lame", "-b:a", "32k", "-write_xing", "0", "-id3v2_version", "0", "-f", "mp3", out)
    offered_clips.wrap_nsv(out, ivf, fps=25, w=160, h=90)
