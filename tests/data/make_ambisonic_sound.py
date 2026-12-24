#!/usr/bin/env python3
"""Stand-ins for 360 films whose sound turns with the view: an ambisonic
field, whose channels are no speakers' but W (all of it), Y (left less
right), Z (up less down) and X (front less back), each a 16-bit number
here, in that order and scale (ACN, SN3D). In each, a tone of 440 Hz comes
from the left, one of 880 Hz from the right and one of 1320 Hz from the
front, all as loud. No real film was at hand: these are made by the rules.

    python3 tests/data/make_ambisonic_sound.py [FOLDER]   # writes the three below into FOLDER (.)

  film_ambisonic.webm       VP9 128x64, 2 s, Opus of channel mapping family 2
                            (RFC 8486), as YouTube's 360 films have it
  sound_ambisonic_3.opus    1 s of the same sound alone, family 3: the
                            channels mixed into pairs, with the matrix that
                            takes them apart
  sound_ambisonic_pcm.mov   0.5 s of it uncompressed, 8 kHz, as cameras and
                            editing programs write it: Google's "SA3D" box
                            in the sample entry says what the channels are

Needs FFmpeg 5.1 or newer with libopus, and libopus 1.3 or newer itself,
whose encoder for family 3 FFmpeg doesn't use.
"""
import ctypes
import math
import os
import struct
import subprocess
import sys
import tempfile

LEVEL = 0.2


def field(rate, seconds):
    """The sound: W, Y, Z, X of each moment."""
    samples = bytearray()
    for t in range(int(rate * seconds)):
        left, right, front = (LEVEL * math.sin(2 * math.pi * f * t / rate) for f in (440, 880, 1320))
        samples += struct.pack("<4h", *(round(v * 32767) for v in (left + right + front, left - right, 0, front)))
    return bytes(samples)


def ffmpeg(*args, sound):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *args], input=sound, check=True)


def film(out):
    ffmpeg("-f", "lavfi", "-i", "testsrc2=s=128x64:r=10:d=2",
           "-f", "s16le", "-ar", "48000", "-ch_layout", "ambisonic 1", "-i", "pipe:0",
           "-c:v", "libvpx-vp9", "-b:v", "40k", "-g", "10", "-c:a", "libopus", "-b:a", "96k", "-mapping_family", "2",
           "-fflags", "+bitexact", "-flags:v", "+bitexact", "-flags:a", "+bitexact", out, sound=field(48000, 2))


def ogg_page(body, position, number, flags):
    lacing = bytes([255] * (len(body) // 255) + [len(body) % 255])
    page = bytearray(b"OggS" + struct.pack("<BBqIII", 0, flags, position, 1, number, 0) + bytes([len(lacing)]) + lacing
                     + body)
    crc = 0
    for byte in page:
        crc ^= byte << 24
        for _ in range(8):
            crc = (crc << 1 ^ 0x04C11DB7 if crc & 0x80000000 else crc << 1) & 0xFFFFFFFF
    page[22:26] = struct.pack("<I", crc)
    return bytes(page)


def projection(out):
    opus = ctypes.CDLL("libopus.so.0")
    opus.opus_projection_ambisonics_encoder_create.restype = ctypes.c_void_p
    streams, pairs, error, size, gain = (ctypes.c_int() for _ in range(5))
    encoder = ctypes.c_void_p(opus.opus_projection_ambisonics_encoder_create(
        48000, 4, 3, ctypes.byref(streams), ctypes.byref(pairs), 2049, ctypes.byref(error)))
    assert error.value == 0
    control = opus.opus_projection_encoder_ctl
    control(encoder, 4002, 96000)                       # OPUS_SET_BITRATE
    control(encoder, 6003, ctypes.byref(size))          # OPUS_PROJECTION_GET_DEMIXING_MATRIX_SIZE
    control(encoder, 6001, ctypes.byref(gain))          # ... _GAIN
    matrix = (ctypes.c_ubyte * size.value)()
    control(encoder, 6005, matrix, size.value)          # ... itself
    head = b"OpusHead" + struct.pack("<BBHIhBBB", 1, 4, 312, 48000, gain.value, 3, streams.value, pairs.value)
    tags = b"OpusTags" + struct.pack("<I", 0) + struct.pack("<I", 0)
    sound = field(48000, 1)
    frame, packet = 960, (ctypes.c_ubyte * 8000)()
    count = len(sound) // (frame * 8)
    with open(out, "wb") as f:
        f.write(ogg_page(head + bytes(matrix), 0, 0, 2) + ogg_page(tags, 0, 1, 0))
        for i in range(count):
            n = opus.opus_projection_encode(encoder, sound[i * frame * 8:(i + 1) * frame * 8], frame, packet, 8000)
            assert n > 0
            f.write(ogg_page(bytes(packet[:n]), (i + 1) * frame, i + 2, 4 if i == count - 1 else 0))


def pcm(out):
    with tempfile.TemporaryDirectory() as folder:
        plain = os.path.join(folder, "plain.mov")
        # Sound last, the movie box after it: a longer box moves nothing.
        ffmpeg("-f", "s16le", "-ar", "8000", "-ch_layout", "4.0", "-i", "pipe:0", "-c:a", "pcm_s16le",
               "-fflags", "+bitexact", plain, sound=field(8000, 0.5))
        with open(plain, "rb") as f:
            data = bytearray(f.read())
    # Version 0; periphonic; order 1; ACN; SN3D; 4 channels, as numbered.
    box = b"SA3D" + struct.pack(">BBIBBI4I", 0, 0, 1, 0, 0, 4, 0, 1, 2, 3)
    box = struct.pack(">I", len(box) + 4) + box
    # In place of the box that names four speakers.
    chan = data.index(b"chan") - 4
    old = int.from_bytes(data[chan:chan + 4], "big")
    data[chan:chan + old] = box
    for name in (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"stsd", b"sowt"):
        at = data.rindex(name, 0, chan) - 4
        size = int.from_bytes(data[at:at + 4], "big") + len(box) - old
        data[at:at + 4] = struct.pack(">I", size)
    with open(out, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    folder = sys.argv[1] if len(sys.argv) > 1 else "."
    film(os.path.join(folder, "film_ambisonic.webm"))
    projection(os.path.join(folder, "sound_ambisonic_3.opus"))
    pcm(os.path.join(folder, "sound_ambisonic_pcm.mov"))
