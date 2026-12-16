#!/usr/bin/env python3
"""Writes an ACT voice recording (.act: the cheap Chinese dictaphones' and
MP3 players' recorder files) from an 8 kHz mono 16-bit WAV, with the G.729
encoder of Belledonne's bcg729 (Ubuntu's libbcg729-0). No FFmpeg encodes
G.729, and no other free tool writes ACT.

The file, as FFmpeg's act.c reads it: a 512-byte header (a RIFF WAVE "fmt "
chunk at 8 kHz, zeros, 0x84 at byte 256, then the length: milliseconds as
16 bits, seconds as 8, minutes as 32, all little-endian), then the sound in
512-byte chunks of 51 G.729 frames (10 bytes each, 10 ms each) and two
bytes of padding. In each frame the recorder stores the codec's bytes
shuffled: its bytes 1, 3, 5, 7 and 9 first, then 0, 2, 4, 6 and 8.

    python3 make_act.py IN.wav OUT.act
"""
import ctypes
import ctypes.util
import struct
import sys
import wave

lib = ctypes.CDLL(ctypes.util.find_library("bcg729") or "libbcg729.so.0")
lib.initBcg729EncoderChannel.restype = ctypes.c_void_p
lib.initBcg729EncoderChannel.argtypes = [ctypes.c_uint8]
lib.bcg729Encoder.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int16),
                              ctypes.c_char_p, ctypes.POINTER(ctypes.c_uint8)]
lib.closeBcg729EncoderChannel.argtypes = [ctypes.c_void_p]

with wave.open(sys.argv[1], "rb") as w:
    if (w.getframerate(), w.getnchannels(), w.getsampwidth()) != (8000, 1, 2):
        sys.exit("need 8 kHz mono 16-bit PCM")
    pcm = w.readframes(w.getnframes())

state = lib.initBcg729EncoderChannel(0)   # no voice activity detection: every frame 10 bytes
frames = []
out = ctypes.create_string_buffer(10)
size = ctypes.c_uint8()
for i in range(0, len(pcm) - 159, 160):    # 10 ms: 80 samples
    speech = (ctypes.c_int16 * 80)(*struct.unpack("<80h", pcm[i:i + 160]))
    lib.bcg729Encoder(state, speech, out, ctypes.byref(size))
    if size.value != 10:
        sys.exit(f"bcg729 wrote a {size.value}-byte frame, not 10")
    frames.append(out.raw[:10])
lib.closeBcg729EncoderChannel(state)

data = bytearray()
for at in range(0, len(frames), 51):
    chunk = b"".join(bytes(f[1::2] + f[0::2]) for f in frames[at:at + 51])
    data += chunk if at + 51 >= len(frames) else chunk + bytes(512 - len(chunk))
ms = len(frames) * 10
header = bytearray(512)
header[:44] = (b"RIFF" + struct.pack("<I", 512 - 8 + len(data)) + b"WAVE"
               + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 8000, 16000, 2, 16)
               + b"data" + struct.pack("<I", len(data)))
header[256] = 0x84
header[257:264] = struct.pack("<HBI", ms % 1000, ms // 1000 % 60, ms // 60000)
with open(sys.argv[2], "wb") as f:
    f.write(bytes(header) + bytes(data))
