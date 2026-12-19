#!/usr/bin/env python3
"""Tests the verdict of the format check's sound after a skip
(tests/formats/skip_sound.py, compare()), run by ctest: no app, no FFmpeg.

The check holds each channel's level and offset after a skip to the file
played straight through. The second look at #586 found that a channel gone
silent passed (a channel silent in every block was left out, and only the
channels on both sides were compared), and that its 2 dB slack let LP
dictation's fault of 1.5 dB through. Here, blocks as astats gives them:
- the same sound, and sound 0.3 dB off (a lossy codec's own), pass;
- one channel silent, one missing, one more than the file's, 1.2 dB off,
  and an offset of 0.02, fail;
- a channel the app gives at -119 dB where FFmpeg gives -inf (5.1 E-AC-3's
  silent channels) passes: both are silent.
"""
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skip_sound as ss  # noqa: E402


def blocks(*channels, n=8):
    """n blocks of {channel: (rms_db, dc)}, channels numbered from 1."""
    return [{str(i + 1): c for i, c in enumerate(channels)} for _ in range(n)]


TONE = (-24.1, 0.0)
SILENT = (-math.inf, 0.0)
CASES = [
    ("the same sound", blocks(TONE, TONE), blocks(TONE, TONE), True),
    ("0.3 dB off", blocks((-23.8, 0.0), TONE), blocks(TONE, TONE), True),
    ("-119 dB against -inf", blocks(TONE, (-119.0, 0.0)), blocks(TONE, SILENT), True),
    ("right channel silent", blocks(TONE, SILENT), blocks(TONE, TONE), False),
    ("both channels silent", blocks(SILENT, SILENT), blocks(TONE, TONE), False),
    ("right channel missing", blocks(TONE), blocks(TONE, TONE), False),
    ("a channel the file hasn't", blocks(TONE, TONE), blocks(TONE), False),
    ("1.2 dB too loud", blocks((-22.9, 0.0), (-22.9, 0.0)), blocks(TONE, TONE), False),
    ("1.5 dB too loud (LP dictation's)", blocks((-22.6, 0.0)), blocks(TONE), False),
    ("offset 0.02", blocks((-24.1, 0.02), TONE), blocks(TONE, TONE), False),
    ("no sound measured", [], blocks(TONE, TONE), False),
]


def main():
    failed = 0
    for name, measured, wanted, passes in CASES:
        problems, _, _ = ss.compare(measured, wanted, "after the skip")
        ok = (not problems) == passes
        failed += not ok
        print(f"{'ok' if ok else 'WRONG':<6} {name}: {'passes' if not problems else 'fails'}"
              + "".join(f"\n         {p}" for p in problems))
    print(f"{len(CASES) - failed} of {len(CASES)} verdicts right")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
