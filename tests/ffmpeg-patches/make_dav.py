#!/usr/bin/env python3
"""Writes a Dahua .dav export for tests/ffmpeg-patches/check.sh.

    python3 -I make_dav.py OUT.dav [SECONDS]

As a Dahua recorder writes it: one DHAV chunk per video frame (25 a second,
an I-frame chunk 0xFD each second, P-frame chunks 0xFC between) and one sound
chunk (0xF0, A-law, 8 kHz, mono) after each, every chunk dated with the whole
clock time (2026-12-12 10:00:00 on: seconds, minutes and hours advance) and
its 16-bit millisecond counter. The frames' bytes are filler: FFmpeg's .dav
reader doesn't look inside them, and the check only reads packets and their
times, decoding nothing. About 50 KB a second.

(The format check's own writer, dav_chunk in tests/formats/offered_clips.py,
dates only seconds 0-63, so it can't make a file longer than a minute.)
"""
import struct
import sys

FPS = 25
W, H = 320, 180
VIDEO_BYTES = 1500                  # per frame: filler
SOUND_BYTES = 8000 // FPS           # A-law bytes per frame's time


def chunk(kind, number, ms, ext, payload):
    length = 24 + len(ext) + len(payload) + 8
    t = 10 * 3600 + ms // 1000
    sec, mins, hour = t % 60, (t // 60) % 60, (t // 3600) % 24
    date = sec | (mins << 6) | (hour << 12) | (12 << 17) | (12 << 22) | ((2026 - 2000) << 26)
    head = (b"DHAV" + bytes([kind, 0, 0, 0]) + struct.pack("<III", number, length, date)
            + struct.pack("<H", ms & 0xFFFF) + bytes([len(ext), 0]))
    return head + ext + payload + b"dhav" + struct.pack("<I", length)


def main():
    out = sys.argv[1]
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 100
    video_ext = bytes([0x82, 0, 0, 0]) + struct.pack("<HH", W, H) + bytes([0x81, 0, 0x02, FPS])
    sound_ext = bytes([0x83, 1, 0x0E, 2])           # mono, A-law, 8000 Hz
    frame = bytes(range(256)) * (VIDEO_BYTES // 256 + 1)
    sound = b"\xd5" * SOUND_BYTES                   # A-law silence
    number = 0
    with open(out, "wb") as f:
        for i in range(seconds * FPS):
            ms = i * 1000 // FPS
            key = i % FPS == 0
            f.write(chunk(0xFD if key else 0xFC, number, ms, video_ext, frame[:VIDEO_BYTES]))
            f.write(chunk(0xF0, number + 1, ms, sound_ext, sound))
            number += 2


if __name__ == "__main__":
    main()
