#!/usr/bin/env python3
"""Writes camera_2s.dav: 2 s of a Dahua security camera's export, H.264
160x90 at 25 pictures a second with a key frame each second, as cameras
make them, and an A-law tone, packed as the format check's off_dav is
(tests/formats/offered_clips.py, wrap_dav). FFmpeg can't write the format.
tst_player repeats its packets, with the camera's dates moved on, into
exports of any length.

    python3 -I make_camera_dav.py camera_2s.dav     # in tests/data, with ffmpeg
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
    h264 = os.path.join(tmp, "v.h264")
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=160x90:rate=25:duration=2", "-c:v", "libx264", "-preset", "veryslow",
           "-crf", "40", "-bf", "0", "-x264-params", "aud=1:keyint=25:min-keyint=25:scenecut=0",
           "-pix_fmt", "yuv420p", "-an", "-f", "h264", h264)
    ffmpeg("-f", "lavfi", "-i", "sine=frequency=440:sample_rate=8000:duration=2", "-ac", "1",
           "-c:a", "pcm_alaw", "-f", "alaw", out)
    offered_clips.wrap_dav(out, h264, fps=25, w=160, h=90)
