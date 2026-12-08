#!/usr/bin/env python3
"""Writes a RealAudio 1.0 file (".ra" 0xfd, header version 3): RealAudio 14.4
sound with no packets and no times, an older format than the RealMedia
(".RMF") that FFmpeg writes, also under the name .ra. FFmpeg can't write
it, so this takes the 14.4 frames out of a RealMedia file FFmpeg wrote
with that sound alone, and puts the old header before them.

    ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=8000:duration=6" \
           -ac 1 -c:a real_144 tone_ra144.ra
    python3 make_tone_ra1.py tone_ra144.ra tone_ra144_v1.ra     # in tests/data
"""
import struct, sys

src = open(sys.argv[1], "rb").read()
assert src[:4] == b".RMF", "not RealMedia"
# The chunks: .RMF, PROP, CONT, MDPR, then DATA and its packets.
at = struct.unpack(">I", src[4:8])[0]
while src[at:at + 4] != b"DATA":
    at += struct.unpack(">I", src[at + 4:at + 8])[0]
at += 18
frames = b""
while at + 12 <= len(src) and src[at:at + 2] == b"\0\0":
    length = struct.unpack(">H", src[at + 2:at + 4])[0]
    if length <= 12:
        break
    frames += src[at + 12:at + length]
    at += length
# Version 3's header (FFmpeg's rmdec.c reads it the same way): its size,
# 8 bytes, bytes a minute, 4 bytes, title, author, copyright and comment
# (each a length byte, here empty), a byte, then the codec "lpcJ".
body = b"\0" * 8 + struct.pack(">H", 1000 * 60) + b"\0" * 4 + b"\0" * 4 + b"\0" + b"\x04lpcJ"
open(sys.argv[2], "wb").write(b".ra\xfd" + struct.pack(">HH", 3, len(body)) + body + frames)
