#!/usr/bin/env python3
"""Writes an MP4 whose tracks are stored one after another, not side by
side: every chunk of the first track, then every chunk of the next, as some
cameras and editors write them. Cut short, such a file can hold all of its
video and only part of its sound. The input needs its index (moov) before
its media data (ffmpeg's -movflags +faststart) and 32-bit chunk offsets.

    python3 tests/data/make_mp4_apart.py clip_30s_sound.mp4 clip_30s_sound_apart.mp4
"""
import struct, sys

data = open(sys.argv[1], "rb").read()

def boxes(start, end):
    while start + 8 <= end:
        size, kind = struct.unpack(">I4s", data[start:start + 8])
        assert size >= 8, "no 64-bit or to-the-end boxes here"
        yield kind.decode("latin1"), start, start + size
        start += size

def child(start, end, kind):
    return next((s, e) for k, s, e in boxes(start + 8, end) if k == kind)

top = {k: (s, e) for k, s, e in boxes(0, len(data))}
moov, mdat = top["moov"], top["mdat"]
assert moov[1] <= mdat[0], "the index must come first"

tracks = []   # per track: the stco table's place, and its chunks' (offset, size)
for kind, s, e in boxes(moov[0] + 8, moov[1]):
    if kind != "trak":
        continue
    stbl = child(*child(*child(s, e, "mdia"), "minf"), "stbl")
    stco, stsc, stsz = (child(*stbl, k) for k in ("stco", "stsc", "stsz"))
    chunks = struct.unpack_from(">I", data, stco[0] + 12)[0]
    offsets = struct.unpack_from(">%dI" % chunks, data, stco[0] + 16)
    runs = struct.unpack_from(">I", data, stsc[0] + 12)[0]
    runs = [struct.unpack_from(">III", data, stsc[0] + 16 + 12 * i) for i in range(runs)]
    uniform, samples = struct.unpack_from(">II", data, stsz[0] + 12)
    sizes = [uniform] * samples if uniform else list(struct.unpack_from(">%dI" % samples, data, stsz[0] + 20))
    sample, sized = 0, []
    for c in range(1, chunks + 1):
        per = [r for r in runs if r[0] <= c][-1][1]
        sized.append((offsets[c - 1], sum(sizes[sample:sample + per])))
        sample += per
    tracks.append((stco[0], sized))

out = bytearray(data[:mdat[0] + 8])
for stco, sized in tracks:
    for i, (offset, size) in enumerate(sized):
        struct.pack_into(">I", out, stco + 16 + 4 * i, len(out))
        out += data[offset:offset + size]
struct.pack_into(">I", out, mdat[0], len(out) - mdat[0])
open(sys.argv[2], "wb").write(out)
