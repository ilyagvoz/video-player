#!/usr/bin/env python3
"""Writes an AMR-WB storage file (.awb) from a 16 kHz mono 16-bit WAV with
the VisualOn AMR-WB encoder (libvo-amrwbenc; Ubuntu's libvo-amrwbenc0), mode
8 (23.85 kbit/s), as Android's voice recorders write it. No FFmpeg here
encodes AMR-WB, and sox can't write it either.

    python3 make_amrwb.py IN.wav OUT.awb
"""
import ctypes
import ctypes.util
import struct
import sys
import wave

lib = ctypes.CDLL(ctypes.util.find_library("vo-amrwbenc") or "libvo-amrwbenc.so.0")
lib.E_IF_init.restype = ctypes.c_void_p
lib.E_IF_encode.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_short),
                            ctypes.c_char_p, ctypes.c_int]
lib.E_IF_exit.argtypes = [ctypes.c_void_p]

with wave.open(sys.argv[1], "rb") as w:
    if (w.getframerate(), w.getnchannels(), w.getsampwidth()) != (16000, 1, 2):
        sys.exit("need 16 kHz mono 16-bit PCM")
    pcm = w.readframes(w.getnframes())
state = lib.E_IF_init()
out = bytearray(b"#!AMR-WB\n")
frame = ctypes.create_string_buffer(64)
for i in range(0, len(pcm) - 639, 640):            # 20 ms: 320 samples
    speech = (ctypes.c_short * 320)(*struct.unpack("<320h", pcm[i:i + 640]))
    size = lib.E_IF_encode(state, 8, speech, frame, 0)   # mode 8: 23.85 kbit/s
    out += frame.raw[:size]
lib.E_IF_exit(state)
with open(sys.argv[2], "wb") as f:
    f.write(out)
