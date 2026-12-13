#!/usr/bin/env python3
"""Writes tune.mod: tracker music, a 4-channel ProTracker module ("M.K.")
with one looped sine-wave instrument, four notes (C, D, E, F) on channel 1
and a pattern break after row 16, so the song is 16 rows long:
16 rows x 6 ticks at 125 BPM (50 ticks/s) = 1.92 s.

Tracker music plays through libopenmpt (FFmpeg has no reader of its own for
it), so this file proves that the playback engine has it: on the Mac, where
libmpv is built from source (packaging/macos/build-libmpv.sh), the smoke test
and the format test both play it.

    python3 tests/data/make_tune_mod.py tests/data/tune.mod
"""
import math
import struct
import sys


def tune_mod(rows=16):
    """The module's bytes: `rows` rows long (at most 64), a note every 4
    rows (C, D, E, F, then C again), each row 0.12 s."""
    sample = bytes((int(100 * math.sin(2 * math.pi * i / 32)) & 0xFF) for i in range(32))
    words = len(sample) // 2
    head = b"format test".ljust(20, b"\0")
    # 31 instruments: name, length (words), finetune, volume, loop start, loop length.
    head += struct.pack(">22sHBBHH", b"sine".ljust(22, b"\0"), words, 0, 64, 0, words)
    head += struct.pack(">22sHBBHH", b"", 0, 0, 0, 0, 1) * 30
    head += bytes([1, 127]) + bytes(128) + b"M.K."   # song length 1; order list: pattern 0
    periods = [428, 381, 339, 320]                     # C-2, D-2, E-2, F-2
    pattern = bytearray()
    for row in range(64):
        for channel in range(4):
            cell = bytearray(4)                        # period, instrument, effect
            if channel == 0 and row % 4 == 0 and row < rows:
                period = periods[row // 4 % len(periods)]
                cell[:] = bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            if channel == 1 and row == rows - 1:
                cell[2:4] = bytes([0x0D, 0x00])        # Dxx: pattern break, the song ends
            pattern += cell
    return head + bytes(pattern) + sample


if __name__ == "__main__":
    with open(sys.argv[1], "wb") as f:
        f.write(tune_mod())
