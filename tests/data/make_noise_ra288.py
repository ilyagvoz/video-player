#!/usr/bin/env python3
"""Writes a bare RealAudio 2 file (".ra" 0xfd, header version 4) with
RealAudio 28.8 sound: the old format, with no packets, that a RealAudio 2
encoder wrote. FFmpeg can decode 28.8 but not encode it, so the sound is
made here: 28.8 frames of 38 bytes (160 samples, 20 ms each), 32 blocks of
a 3-bit gain and a 6- or 7-bit codebook entry (FFmpeg's ra288.c), the
entries drawn at random: a hiss, loud, as the decoder's own gain adapts. They are stored as
a RealAudio 2 file stores them, interleaved twelve rows deep ("Int4": 72
frames, 1.44 s, a block), four blocks: 5.76 s, about 11 KB.

    python3 make_noise_ra288.py noise_ra288_v4.ra     # in tests/data
"""
import random, struct, sys

ROWS, ROW_BYTES, FRAME = 12, 228, 38   # sub_packet_h, frame size, coded frame size
BLOCKS = 4
rng = random.Random(288)


def frame():
    bits, n = 0, 0
    for i in range(32):
        width = 6 + (i & 1)
        bits = (bits << (3 + width)) | (1 << width) | rng.getrandbits(width)   # gain 1
        n += 3 + width
    return bits.to_bytes(n // 8, "big")


def interleaved(block):
    # FFmpeg's rmdec.c reads row y's six frames into place x * 2 * 228 + y * 38.
    out = b""
    for y in range(ROWS):
        for x in range(ROWS // 2):
            at = x * 2 * ROW_BYTES + y * FRAME
            out += block[at:at + FRAME]
    return out


data = b"".join(interleaved(b"".join(frame() for _ in range(ROWS * ROW_BYTES // FRAME))) for _ in range(BLOCKS))
bytes_a_minute = FRAME * 50 * 60
# Version 4's header (rmdec.c reads it the same way): 2 bytes, ".ra4", the
# data's size, version again, the header's size, flavor, coded frame size,
# 4 bytes, bytes a minute (twice), rows, frame size, coded frame size,
# 2 bytes, sample rate, 4 bytes, channels, interleaver and codec (each a
# length byte first), 3 bytes, then title, author, copyright and comment
# (each a length byte, here empty).
header = (b"\0\0.ra4" + struct.pack(">IHIHIIII", len(data), 4, 0x39, 2, FRAME, 0x51540, bytes_a_minute, bytes_a_minute)
          + struct.pack(">HHHHHIH", ROWS, ROW_BYTES, FRAME, 0, 8000, 0x10, 1)
          + b"\x04Int4\x0428_8" + b"\0" * 3 + b"\0" * 4)
open(sys.argv[1], "wb").write(b".ra\xfd" + struct.pack(">H", 4) + header + data)
