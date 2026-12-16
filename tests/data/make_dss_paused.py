#!/usr/bin/env python3
"""Writes two Olympus dictation files in SP mode (DssEnd.h) with the same
126 frames of a voice-like buzz whose pitch wanders (3.02 s at 11 kHz):

- dictation_sp_paused.dss: recorded with a pause after its 61st frame, as a
  recorder writes it: the block it paused in ends early, filled with zeros,
  and states its frames in the pause form (0 in byte 2, the count in byte
  5); the frames after the pause start afresh at the next block, the first
  of them unswapped, as that block's header says. FFmpeg up to 8.0 reads
  straight on from the frame before the pause, so it reads the rest out of
  step: noise.
- dictation_sp_unbroken.dss: the same frames recorded without the pause.

Both end with their last block filled with zeros. No free encoder writes SP,
so the frames are made bit by bit (tests/formats/offered_clips.py,
dss_sp_frame). Run from the repository's top folder:

    python3 tests/data/make_dss_paused.py tests/data
"""
import importlib.util
import os
import random
import sys

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("offered_clips", os.path.join(here, "..", "formats", "offered_clips.py"))
offered = importlib.util.module_from_spec(spec)
spec.loader.exec_module(offered)

PAUSED_AFTER = 61
FRAMES = 126


def frames(n, seed=1):
    """n frames through a flat filter: pitch lags that wander from 60, pulses
    in random places with random signs and sizes, gains that vary."""
    r = random.Random(seed)
    flat = [25, 10, 9, 5, 8, 5, 7, 6, 4, 3, 4, 4, 4, 4]
    out, lag = [], 60
    for _ in range(n):
        lag = max(40, min(140, lag + r.randint(-6, 6)))
        lags = [lag]
        for _ in range(3):
            lags.append(min(max(lags[-1] - 23, 36) + r.randint(15, 32), 180))
        subframes = [(r.randint(6, 14), r.randint(0, 10_000_000), r.randint(40, 63), [r.randint(0, 7) for _ in range(7)])
                     for _ in range(4)]
        out.append(offered.dss_sp_frame(flat, subframes, lags))
    return out


def blocks(stretch, pause_form=False):
    """512-byte blocks holding one stretch of frames from a fresh start: 41
    bytes each run on, each 16-bit word's bytes swapped; frame k read from
    82 (k // 2), or 42 into its pair if it is the second (swapped). Each
    block's header: bit 7 of byte 0, its first frame is swapped; byte 1,
    where that frame is read from, in words, less one if swapped; byte 2,
    how many frames start in it. The last block filled with zeros."""
    t = b"".join(stretch)
    if len(t) % 2:
        t += b"\0"
    stream = b"".join(bytes([t[i + 1], t[i]]) for i in range(0, len(t), 2))
    starts = [82 * (k // 2) + (42 if k % 2 else 0) for k in range(len(stretch))]
    out = []
    for at in range(0, len(stream), 506):
        piece = stream[at:at + 506]
        k = next((k for k, i in enumerate(starts) if i >= at), None)
        first, odd = (starts[k] - at, k % 2) if k is not None else (len(stream) - at, 0)
        count = sum(1 for i in starts if at <= i < at + 506)
        out.append([[0x80 * odd, (6 + first) // 2 - odd, count, 0, 0, 0], piece + b"\0" * (506 - len(piece))])
    if pause_form:
        header = out[-1][0]
        header[2], header[5] = 0, header[2]
    return b"".join(bytes(h) + p for h, p in out)


def main(folder):
    sound = frames(FRAMES)
    head = offered._dss_head(0)
    with open(os.path.join(folder, "dictation_sp_paused.dss"), "wb") as f:
        f.write(head + blocks(sound[:PAUSED_AFTER], pause_form=True) + blocks(sound[PAUSED_AFTER:]))
    with open(os.path.join(folder, "dictation_sp_unbroken.dss"), "wb") as f:
        f.write(head + blocks(sound))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else ".")
