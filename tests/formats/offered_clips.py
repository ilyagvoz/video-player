#!/usr/bin/env python3
"""A short sample of every file type the app offers that the main format list
(generate_clips.py) has no sample of.

The Open dialog and folder reading take every type in mediaExtensions()
(src/playlist/MediaFiles.cpp), about 117 of them; the installers' "Open with"
lists take fewer (cmake/FileTypes.cmake). The main list samples the formats
people have most, and check_file_types.py holds the installers to it. This
list adds one sample of each remaining offered type, so the format check also
plays .m2p, .vp9, .tod, .mpc and the rest: a type that the app offers but no
engine plays (raw Dirac .drc was one, until 11 December 2026) then fails the
check instead of reaching people.

generate_clips.py makes these only with --offered (the Linux format check
does, and the Windows check under Wine, scripts/wine/build-and-test.sh, which
plays them with the Windows build): some need tools besides FFmpeg (sox for AMR, mpcenc for Musepack) that
the owner's PC and Mac runs don't have. The same flag fails the run when an
offered type has no sample here or in the main list and is not named in
NO_SAMPLE (--check-offered checks only that, without making anything).

Each sample is 1-2 s, small (320x180, or a size its format needs, 160x120
for uncompressed .y4m), and made
here with FFmpeg, sox, mpcenc, or written byte by byte; nothing is
downloaded. The entries have the main list's fields (generate_clips.py), plus
"steps" for a file that takes more than one command:

    steps: a list of commands, run in order; "ffmpeg" as a command's first
           word is FFmpeg as generate_clips.py runs it, and {out} and {tmp}
           are the clip's file and a scratch file beside it (removed after).
           A step may also be a Python function, called with (out, tmp).
"""

import math
import operator
import os
import random
import struct
import threading
import zlib

# Offered types no free encoder in Ubuntu's packages makes, and no sample of
# which is downloaded: both engines carry their decoders by name, untested.
# (Empty since the eleventh group wrote Monkey's Audio byte by byte.)
NO_SAMPLE = {}

# ---- tracker music: XM, S3M, IT, written byte by byte -------------------------
# One looped sine sample; a note every 8 rows on one channel; 25 rows at speed
# 6, 125 BPM: 25 * 6 * 2.5 / 125 = 3 s, as long as the other sound clips
# (generate_clips.py, SOUND_SECONDS), so they are judged as strictly. Each
# ends with a pattern break to no further order, so the song ends rather than
# loops. (ProTracker .mod is in the main list.)
ROWS = 25
TRACKER_SECONDS = ROWS * 6 * 2.5 / 125
NOTES = [0, 2, 4, 5]          # C D E F
SINE8 = bytes((int(100 * math.sin(2 * math.pi * i / 32)) & 0xFF) for i in range(32))   # signed 8-bit


def xm_file(sample=SINE8, data=None):
    """`data`: the sample's bytes as stored, if not XM's delta-coded `sample`
    (an OggMod's Ogg Vorbis, below)."""
    hdr = (b"Extended Module: " + b"offered type test".ljust(20, b"\0") + b"\x1a"
           + b"video player check".ljust(20, b"\0") + struct.pack("<H", 0x0104))
    order = bytes([0]) + bytes(255)
    # header size, song length 1, restart 0, 2 channels, 1 pattern, 1 instrument,
    # linear frequencies, speed 6, 125 BPM
    body = struct.pack("<IHHHHHHHH", 276, 1, 0, 2, 1, 1, 1, 6, 125) + order
    pat = bytearray()
    for row in range(ROWS):
        for ch in range(2):
            if ch == 0 and row % 8 == 0:
                pat += bytes([49 + NOTES[row // 8], 1, 0, 0, 0])   # C-4.. on instrument 1
            elif ch == 1 and row == ROWS - 1:
                pat += bytes([0, 0, 0, 0x0D, 0])                   # D00: pattern break
            else:
                pat += bytes(5)
    pattern = struct.pack("<IBHH", 9, 0, ROWS, len(pat)) + bytes(pat)
    delta, prev = bytearray(), 0
    for b in sample:
        v = b - 256 if b > 127 else b
        delta.append((v - prev) & 0xFF)
        prev = v
    data = bytes(delta) if data is None else data
    ins_rest = (struct.pack("<I", 40) + bytes(96) + bytes(48) + bytes(48)
                + bytes(14) + struct.pack("<HH", 0, 0) + bytes(20))
    ins_head = b"sine".ljust(22, b"\0") + bytes([0]) + struct.pack("<H", 1)
    ins = struct.pack("<I", 4 + len(ins_head) + len(ins_rest)) + ins_head + ins_rest
    smp_hdr = struct.pack("<IIIBbBBbB", len(data), 0, len(sample), 64, 0, 1, 128, 0, 0) + b"sine".ljust(22, b"\0")
    return hdr + body + pattern + ins + smp_hdr + data


def _para(buf):
    while len(buf) % 16:
        buf.append(0)
    return len(buf) // 16


def s3m_file():
    ordnum, insnum, patnum = 2, 1, 1
    head = bytearray(b"offered type test".ljust(28, b"\0") + bytes([0x1A, 16, 0, 0]))
    head += struct.pack("<HHHHHH", ordnum, insnum, patnum, 0, 0x1320, 2)
    head += b"SCRM" + bytes([64, 6, 125, 0xB0, 0, 0]) + bytes(8) + struct.pack("<H", 0)
    head += bytes([0, 8] + [255] * 30)
    head += bytes([0, 255])                                   # orders: pattern 0, end
    ptr_at = len(head)
    head += bytes(2 * insnum + 2 * patnum)
    ins_para = _para(head)
    ins_at = len(head)
    head += bytes(80)
    pat_para = _para(head)
    pat = bytearray()
    for row in range(64):                                     # S3M patterns are 64 rows
        if row < ROWS and row % 8 == 0:
            pat += bytes([0x20 | 0, (4 << 4) | NOTES[row // 8], 1])
        if row == ROWS - 1:
            pat += bytes([0x80 | 0, 3, 0])                    # C00: pattern break
        pat += b"\0"
    head += struct.pack("<H", len(pat) + 2) + pat
    smp_para = _para(head)
    head += bytes((b + 128) & 0xFF for b in SINE8)            # unsigned samples
    struct.pack_into("<HH", head, ptr_at, ins_para, pat_para)
    ins = bytearray([1]) + b"SINE.SMP".ljust(12, b"\0")
    ins += bytes([(smp_para >> 16) & 0xFF]) + struct.pack("<H", smp_para & 0xFFFF)
    ins += struct.pack("<III", len(SINE8), 0, len(SINE8)) + bytes([64, 0, 0, 1])
    ins += struct.pack("<I", 8363) + bytes(12) + b"sine".ljust(28, b"\0") + b"SCRS"
    head[ins_at:ins_at + 80] = ins
    return bytes(head)


def it_file(cwtv=0x0214, cmwt=0x0214):
    ordnum, insnum, smpnum, patnum = 2, 0, 1, 1
    h = bytearray(b"IMPM" + b"offered type test".ljust(26, b"\0"))
    h += struct.pack("<HHHHHHHHH", 0x1004, ordnum, insnum, smpnum, patnum, cwtv, cmwt, 1, 0)
    h += bytes([128, 48, 6, 125, 128, 0]) + struct.pack("<HII", 0, 0, 0)
    h += bytes([32] + [32 | 128] * 63) + bytes([64] * 64)
    h += bytes([0, 255])
    ptr_at = len(h)
    h += bytes(4 * (smpnum + patnum))
    smp_at = len(h)
    h += bytes(80)
    pat_at = len(h)
    pat = bytearray()
    for row in range(ROWS):
        if row % 8 == 0:
            pat += bytes([0x81, 0x03, 60 + NOTES[row // 8], 1])   # channel 1: note + sample
        if row == ROWS - 1:
            pat += bytes([0x81, 0x08, 3, 0])                     # C00: pattern break
        pat += b"\0"
    h += struct.pack("<HH", len(pat), ROWS) + bytes(4) + pat
    data_at = len(h)
    h += SINE8
    struct.pack_into("<II", h, ptr_at, smp_at, pat_at)
    s = bytearray(b"IMPS" + b"SINE.SMP".ljust(12, b"\0") + bytes([0, 64, 0x01 | 0x10, 64]))
    s += b"sine".ljust(26, b"\0") + bytes([1, 0])
    s += struct.pack("<IIIIIII", len(SINE8), 0, len(SINE8), 8363, 0, 0, data_at) + bytes(4)
    h[smp_at:smp_at + 80] = s
    return bytes(h)


# OpenMPT's own format (.mptm): an IT file that says it was made by OpenMPT
# (made-with version 0x0889, compatible-with 0x0888) and ends with OpenMPT's
# block: "228" where the file's last four bytes say. libopenmpt reads it as
# MPTM, not IT, only with both.
def mptm_file():
    h = bytearray(it_file(cwtv=0x0889, cmwt=0x0888))
    at = len(h)
    h += b"228" + struct.pack("<I", at)
    return bytes(h)


# Scream Tracker 2 (.stm, DOS, 1990-1993): 4 channels, 31 sample slots, 64-row
# patterns of 4-byte cells (0xFC: an empty cell in one byte). Tempo byte 0x60
# is speed 6 at ST2's 125.07 BPM (23863 / 477 samples a tick), so 25 rows last
# 25 * 6 * 477 / 23863 s, as long as the other tracker clips; then a pattern
# break (C00) to the end of the order list (99) ends the song.
STM_SECONDS = ROWS * 6 * 477 / 23863


def stm_file():
    head = (b"offered type test".ljust(20, b"\0") + b"!Scream!" + bytes([0x1A, 2, 2, 21, 0x60, 1, 64]) + bytes(13))
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                # octave 3, note; instrument 1, volume 64 (its high bits in the
                # command byte's high nibble), no command
                pattern += bytes([0x30 + NOTES[row // 8], 1 << 3, 0x80, 0])
            elif ch == 1 and row == ROWS - 1:
                pattern += bytes([0xFF, 0, 0xF3, 0])                 # no note or volume; C00
            else:
                pattern += b"\xfc"
    orders = bytes([0]) + bytes([99] * 127)
    data_at = len(head) + 31 * 32 + len(orders) + len(pattern)
    pad = (-data_at) % 16                                            # sample data on a paragraph
    smp = (b"SINE.SMP".ljust(12, b"\0") + bytes([0, 0]) + struct.pack("<HHHH", (data_at + pad) // 16, len(SINE8), 0, len(SINE8))
           + bytes([64, 0]) + struct.pack("<H", 8363) + bytes(6))
    empty = bytes(12) + bytes([0, 0]) + struct.pack("<HHHH", 0, 0, 0, 0xFFFF) + bytes([0, 0]) + struct.pack("<H", 8363) + bytes(6)
    return head + smp + empty * 30 + orders + bytes(pattern) + bytes(pad) + SINE8


# Composer 669 (.669, DOS, 1992): 8 channels, 3-byte cells, each pattern's
# speed and break row in the header. 78 BPM and speed 4: 25 rows last
# 25 * 4 * 2.5 / 78 s. Samples are unsigned.
SIXSIXNINE_SECONDS = ROWS * 4 * 2.5 / 78


def file_669():
    head = (b"if" + b"offered type test".ljust(108, b" ") + bytes([1, 1, 0])
            + bytes([0]) + bytes([0xFF] * 127)                       # orders: pattern 0, end
            + bytes([4]) + bytes(127)                                # its speed
            + bytes([ROWS - 1]) + bytes(127))                        # its last row
    smp = b"sine.smp".ljust(13, b"\0") + struct.pack("<III", len(SINE8), 0, len(SINE8))
    pattern = bytearray()
    for row in range(64):
        for ch in range(8):
            if ch == 0 and row < ROWS and row % 8 == 0:
                pattern += bytes([(24 + NOTES[row // 8]) << 2, 0x0F, 0xFF])   # note, instrument 1, volume 15
            else:
                pattern += b"\xff\x00\xff"
    return head + smp + bytes(pattern) + bytes((b + 128) & 0xFF for b in SINE8)


# MultiTracker (.mtm, DOS, 1993): patterns are lists of 64-row tracks, one
# per channel (track 0: empty). Speed 6, 125 BPM by default, so 25 rows are
# TRACKER_SECONDS; track 2 breaks the pattern (D00) on the last of them.
def mtm_file():
    head = (b"MTM" + bytes([0x10]) + b"offered type test".ljust(20, b"\0")
            + struct.pack("<HBBHBBBB", 2, 0, 0, 0, 1, 0, 64, 4) + bytes([3, 12, 12, 3] + [0] * 28))
    smp = b"sine".ljust(22, b"\0") + struct.pack("<IIIbBB", len(SINE8), 0, len(SINE8), 0, 64, 0)
    notes, brk = bytearray(), bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            notes += bytes([(24 + NOTES[row // 8]) << 2, 1 << 4, 0])  # note, instrument 1
        else:
            notes += bytes(3)
        brk += bytes([0, 0x0D, 0]) if row == ROWS - 1 else bytes(3)
    patterns = struct.pack("<32H", 1, 2, *([0] * 30))
    return head + smp + bytes(128) + bytes(notes) + bytes(brk) + patterns + bytes((b + 128) & 0xFF for b in SINE8)


# ---- more tracker music, written byte by byte (16 December 2026) -----------
# Like the clips above: one looped sine sample, a note every 8 rows on one
# channel (C D E F), 25 rows, then the song ends rather than loops. Each
# *_SECONDS is the song's length by its format's own tempo rules, as
# libopenmpt plays it.
def _delta(signed8):
    # Signed 8-bit samples as differences from the sample before (XM, PTM).
    out, prev = bytearray(), 0
    for b in signed8:
        v = b - 256 if b > 127 else b
        out.append((v - prev) & 0xFF)
        prev = v
    return bytes(out)


# ---- Amiga MODs without ProTracker's own tag ----------------------------------
# The MOD layout (tests/data/make_tune_mod.py): a 20-byte title, sample
# headers of 30 bytes (name, length in words, finetune, volume, loop start
# and length), song length, a restart byte, 128 orders, a 4-byte tag (none
# in the 15-sample kind), then 64-row patterns of 4-byte cells (period,
# sample, effect) and the sample data. Periods 428, 381, 339, 320 are C-2,
# D-2, E-2, F-2.
PERIODS = [428, 381, 339, 320]


def _mod(samples, tag, channels=4, restart=0, every=8, rows=ROWS, brk=True):
    head = b"offered type test".ljust(20, b"\0")
    words = len(SINE8) // 2
    head += struct.pack(">22sHBBHH", b"sine".ljust(22, b"\0"), words, 0, 64, 0, words)
    head += struct.pack(">22sHBBHH", b"", 0, 0, 0, 0, 1) * (samples - 1)
    head += bytes([1, restart]) + bytes(128) + tag    # song length 1; order list: pattern 0
    pattern = bytearray()
    for row in range(64):
        for ch in range(channels):
            cell = bytearray(4)
            if ch == 0 and row < rows and row % every == 0:
                period = PERIODS[row // every]
                cell[:] = bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            elif ch == 1 and brk and row == rows - 1:
                cell[2:4] = bytes([0x0D, 0x00])           # D00: pattern break, the song ends
            pattern += cell
    return head + bytes(pattern) + SINE8


# NoiseTracker (.nst, Amiga, 1989): ProTracker's forerunner, 31 samples and
# 4 channels like a MOD but tagged "N.T.". libopenmpt times it by the 50 Hz
# vertical blank, as NoiseTracker did (Fxx is always speed): speed 6 is
# 6 / 50 s a row, so 25 rows are 3 s; D00 ends the song.
NST_SECONDS = ROWS * 6 / 50


def nst_file():
    return _mod(31, b"N.T.")


# Mod's Grave (.wow, DOS, 1994): 669 songs converted to MOD for the Grave
# demo group's player, 8 channels but tagged "M.K." like a 4-channel MOD.
# libopenmpt tells them apart only by size: the file must be exactly the
# header, 8-channel patterns and samples (no finetune, every sample at
# volume 64, restart 0). Speed 6, 125 BPM: TRACKER_SECONDS; D00 on channel 2.
WOW_SECONDS = ROWS * 6 * 2.5 / 125


def wow_file():
    return _mod(31, b"M.K.", channels=8)


# Ultimate Soundtracker (.stk, Amiga, 1987-88): the first tracker, 15 samples,
# no tag (libopenmpt guesses it from the headers being sane) and no pattern
# break: a pattern is always 64 rows. From version 1.8 the restart byte
# holds the tempo, a CIA timer value: 195 is (240 - 195) * 122 / 709379 s a
# tick, so 64 rows at speed 6 last about 2.97 s. With no effects at all,
# libopenmpt calls it "Ultimate Soundtracker 1.8-2.0". A note every 16 rows.
STK_TEMPO = 195
STK_SECONDS = 64 * 6 * (240 - STK_TEMPO) * 122 / 709379


def stk_file():
    return _mod(15, b"", restart=STK_TEMPO, every=16, rows=64, brk=False)


# Soundtracker 2.x 15-sample module (.m15, Amiga, 1988-89): the same layout
# as .stk, with the default tempo byte 0x78 (125 BPM, speed 6) and a pattern
# break: one D00 in a pattern makes libopenmpt read it as SoundTracker 2.0
# ("Dxx" was a volume slide before), so 25 rows are TRACKER_SECONDS.
M15_SECONDS = ROWS * 6 * 2.5 / 125


def m15_file():
    return _mod(15, b"", restart=0x78)


# ---- Unreal music packages (.umx) -----------------------------------------------
# Unreal Tournament (1999) kept its music as tracker modules inside its own
# package format: a header (tag C1 83 2A 9E, package version 69), a name
# table, an import table naming the class Engine.Music, and an export table
# whose one object, of that class, holds the module after a few fields.
# Numbers in the tables are Unreal's "compact indexes" (6 bits, then 7 bits
# a byte). Here the module is the Impulse Tracker clip (it_file),
# so the song lasts TRACKER_SECONDS.
UMX_SECONDS = TRACKER_SECONDS


def _index(v):
    sign = 0x80 if v < 0 else 0
    v = abs(v)
    out = bytearray([sign | (v & 0x3F) | (0x40 if v > 0x3F else 0)])
    v >>= 6
    while v:
        out.append((v & 0x7F) | (0x80 if v > 0x7F else 0))
        v >>= 7
    return bytes(out)


def umx_file(module=None):
    module = it_file() if module is None else module
    names = [b"None", b"it", b"Engine", b"Core", b"Class", b"Package", b"Music", b"OfferedTest"]
    N = {n: i for i, n in enumerate(names)}
    flags = 0x00070010                                   # load for client, server, editor
    name_table = b"".join(_index(len(n) + 1) + n + b"\0" + struct.pack("<I", flags) for n in names)
    # import 0: Engine.Music (a class); import 1: the package Engine
    imports = (_index(N[b"Core"]) + _index(N[b"Class"]) + struct.pack("<i", -2) + _index(N[b"Music"])
               + _index(N[b"Core"]) + _index(N[b"Package"]) + struct.pack("<i", 0) + _index(N[b"Engine"]))
    head_len = 36 + 16 + 4 + 8                           # header, GUID, one generation
    name_at = head_len
    obj_at = name_at + len(name_table)
    # The Music object: no properties ("None"), its format's name, the offset
    # just past the object, the module's size and the module.
    size_field = _index(len(module))
    fixed = _index(N[b"None"]) + _index(N[b"it"])
    obj_len = len(fixed) + 4 + len(size_field) + len(module)
    obj = fixed + struct.pack("<I", obj_at + obj_len) + size_field + module
    import_at = obj_at + len(obj)
    export_at = import_at + len(imports)
    export = (_index(-1) + _index(0) + struct.pack("<i", 0) + _index(N[b"OfferedTest"])
              + struct.pack("<I", 0x00070004) + _index(len(obj)) + _index(obj_at))
    head = (b"\xC1\x83\x2A\x9E" + struct.pack("<HHI", 69, 0, 0x0001)
            + struct.pack("<IIIIII", len(names), name_at, 1, export_at, 2, import_at)
            + bytes(range(16)) + struct.pack("<III", 1, 1, len(names)))
    return head + name_table + obj + imports + export


# ---- Oktalyzer (.okt, Amiga, 1990) ------------------------------------------------
# IFF-style chunks after "OKTASONG": CMOD (4 voices, none split in two), SAMP
# (36 sample headers: name, length in bytes, loop start and length in words,
# volume, type 1 = 8-bit for unsplit voices), SPEE, SLEN, PLEN, PATT (the
# order list), one PBOD per pattern (its row count, then 4-byte cells: note
# 1-36 where 13 is C, sample from 0, effect, parameter) and one SBOD per
# sample. Oktalyzer has no pattern break; a pattern can be any length, so
# the one pattern is 25 rows long. Speed 6 at 50 Hz: 3 s.
OKT_SECONDS = ROWS * 6 / 50


def okt_file():
    def chunk(name, data):
        return name + struct.pack(">I", len(data)) + data

    smp = (b"sine".ljust(20, b"\0") + struct.pack(">IHHHH", len(SINE8), 0, len(SINE8) // 2, 64, 1))
    empty = bytes(20) + struct.pack(">IHHHH", 0, 0, 0, 0, 1)
    pat = bytearray(struct.pack(">H", ROWS))
    for row in range(ROWS):
        for ch in range(4):
            if ch == 0 and row % 8 == 0:
                pat += bytes([13 + NOTES[row // 8], 0, 0, 0])
            else:
                pat += bytes(4)
    return (b"OKTASONG"
            + chunk(b"CMOD", struct.pack(">4H", 0, 0, 0, 0))
            + chunk(b"SAMP", smp + empty * 35)
            + chunk(b"SPEE", struct.pack(">H", 6))
            + chunk(b"SLEN", struct.pack(">H", 1))
            + chunk(b"PLEN", struct.pack(">H", 1))
            + chunk(b"PATT", bytes(128))
            + chunk(b"PBOD", bytes(pat))
            + chunk(b"SBOD", SINE8))


# ---- UltraTracker (.ult, DOS, 1993-95) --------------------------------------------
# "MAS_UTrack_V004" (version 1.6), sample headers of 66 bytes (loop and size
# in bytes, volume 0-255, flag 8 = looped, C-speed), 256 orders (0xFF ends
# them), then the channels' tracks one after the other: 5-byte events (note
# 1-96, sample, two effect nibbles, two parameters; 0xFC repeats an event).
# Note 25 at the C-speed 8363 is middle C. Speed 6, 125 BPM: 25 rows are
# TRACKER_SECONDS; the second channel breaks the pattern (D00).
ULT_SECONDS = ROWS * 6 * 2.5 / 125


def ult_file():
    head = b"MAS_UTrack_V004" + b"offered type test".ljust(32, b" ") + bytes([0])
    smp = (b"sine".ljust(32, b" ") + b"SINE.SMP".ljust(12, b" ")
           + struct.pack("<IIIIBBHh", 0, len(SINE8), 0, len(SINE8), 255, 8, 8363, 0))
    orders = bytes([0]) + bytes([0xFF] * 255)
    chans = bytes([1, 0]) + bytes([3, 12])               # 2 channels, 1 pattern; pannings
    notes, brk = bytearray(), bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            notes += bytes([25 + NOTES[row // 8], 1, 0, 0, 0])
        else:
            notes += bytes(5)
    brk += bytes([0xFC, ROWS - 1, 0, 0, 0, 0, 0])        # 24 empty events
    brk += bytes([0, 0, 0x0D, 0, 0])                     # D00 in the first effect
    brk += bytes([0xFC, 64 - ROWS, 0, 0, 0, 0, 0])
    return head + bytes([1]) + smp + orders + chans + bytes(notes) + bytes(brk) + SINE8


# ---- Farandole Composer (.far, DOS, 1994) ------------------------------------------
# "FAR" 0xFE, a 40-byte title, 16 channels (all on, panned to the middle), no song message,
# 256 orders, each pattern's size in bytes, then the patterns: a break-row
# byte and 64 rows of 16 4-byte cells (note 1-72 where 13 is middle C at
# Farandole's 16726 Hz C-speed, sample from 0, volume 1-16, effect). The
# break byte 23 makes libopenmpt end the pattern after row 24 (break+1).
# libopenmpt plays Farandole's speed at 80 BPM: speed 4 makes 25 rows
# 25 * 4 * 2.5 / 80 s.
FAR_SECONDS = ROWS * 4 * 2.5 / 80


def far_file():
    pat = bytearray([ROWS - 2, 0])
    for row in range(64):
        for ch in range(16):
            if ch == 0 and row < ROWS and row % 8 == 0:
                pat += bytes([13 + NOTES[row // 8], 0, 16, 0])
            else:
                pat += bytes(4)
    head = (b"FAR\xfe" + b"offered type test".ljust(40, b"\0") + b"\r\n\x1a"
            + struct.pack("<HB", 98 + 771, 0x10) + bytes([1] * 16)
            + bytes(9) + bytes([4]) + bytes([8] * 16) + bytes(4) + struct.pack("<H", 0))
    orders = (bytes([0]) + bytes([0xFF] * 255) + bytes([1, 1, 0])
              + struct.pack("<256H", len(pat), *([0] * 255)))
    smp = (b"sine".ljust(32, b"\0") + struct.pack("<IBBIIBB", len(SINE8), 0, 15, 0, len(SINE8), 0, 8))
    return head + orders + bytes(pat) + bytes([1]) + bytes(7) + smp + SINE8


# ---- PolyTracker (.ptm, DOS, 1994) -------------------------------------------------
# S3M-like: a 608-byte header ("PTMF", version 2.03, channel pannings, 256
# orders, pattern offsets in 16-byte paragraphs), 80-byte sample headers
# ("PTMS", C-4 speed, data offset, loop end one past), packed patterns (a
# byte of what follows and the channel; 0 ends a row; notes 1-120, 49 = C-4)
# and delta-coded samples. Speed 6, 125 BPM: 25 rows are TRACKER_SECONDS;
# the second channel's D00 ends the song.
PTM_SECONDS = ROWS * 6 * 2.5 / 125


def ptm_file():
    pat = bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            pat += bytes([0x20 | 0, 49 + NOTES[row // 8], 1])
        if row == ROWS - 1:
            pat += bytes([0x40 | 1, 0x0D, 0])
        pat += b"\0"
    pat_at = 608 + 80
    pat_at += (-pat_at) % 16
    data_at = pat_at + len(pat)
    head = (b"offered type test".ljust(28, b"\0") + bytes([26, 0x03, 0x02, 0])
            + struct.pack("<HHHHH", 1, 1, 1, 2, 0) + bytes(2) + b"PTMF" + bytes(16)
            + bytes([3, 12] + [7] * 30) + bytes([0]) + bytes([0xFF] * 255)
            + struct.pack("<128H", pat_at // 16, *([0] * 127)))
    smp = (bytes([0x01 | 0x04]) + b"SINE.SMP".ljust(12, b"\0") + bytes([64]) + struct.pack("<H", 8363)
           + bytes(2) + struct.pack("<IIII", data_at, len(SINE8), 0, len(SINE8) + 1)
           + bytes(14) + b"sine".ljust(28, b"\0") + b"PTMS")
    body = head + smp
    return body + bytes(pat_at - len(body)) + bytes(pat) + _delta(SINE8)

# DigiBooster 1.x (.digi, Amiga, 1993-95): a MOD relative with up to 8
# channels: a 610-byte header ("DIGI Booster module\0", version, channels,
# packing off, the order list, then 31 sample lengths, loop starts and loop
# lengths in bytes, volumes and fine-tunes), the song's and samples' names,
# the patterns unpacked (MOD cells, each channel's 64 rows in turn) and the
# samples, signed 8-bit. Speed 6, 125 BPM: 25 rows are TRACKER_SECONDS;
# channel 2 breaks the pattern (D00) on the last of them.
DIGI_SECONDS = ROWS * 6 * 2.5 / 125


def digi_file(channels=4):
    head = (b"DIGI Booster module\0" + b"V1.6" + bytes([0x16, channels, 0]) + bytes(19) + bytes([0, 0])
            + bytes(128)                                          # orders: pattern 0
            + struct.pack(">31I", len(SINE8), *([0] * 30)) + struct.pack(">31I", *([0] * 31))
            + struct.pack(">31I", len(SINE8), *([0] * 30)) + bytes([64] + [0] * 30) + bytes(31))
    names = b"offered type test".ljust(32, b"\0") + b"sine".ljust(30, b"\0") + bytes(30 * 30)
    pattern = bytearray()
    for ch in range(channels):                                    # column-major: each channel's rows in turn
        for row in range(64):
            cell = bytearray(4)
            if ch == 0 and row < ROWS and row % 8 == 0:
                period = PERIODS[row // 8]
                cell[:] = bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            elif ch == 1 and row == ROWS - 1:
                cell[2:4] = bytes([0x0D, 0x00])
            pattern += cell
    return head + names + bytes(pattern) + SINE8


# DigiBooster Pro 2 (.dbm, Amiga, 1997-2000): "DBM0", the version, then IFF
# chunks: NAME, INFO (instruments, samples, songs, patterns, channels),
# SONG (each song's name and order list), INST (name, sample, volume, rate,
# loop, panning, flags), PATT (each pattern's row count, then packed
# events: channel, a mask, the note and instrument; 0 ends a row), SMPL
# (flags, length, signed big-endian samples). A pattern can be any length,
# so the one pattern is 25 rows: at speed 6 and 125 BPM, TRACKER_SECONDS.
DBM_SECONDS = ROWS * 6 * 2.5 / 125


def dbm_file(channels=4):
    def chunk(cid, data):
        return cid + struct.pack(">I", len(data)) + data

    events = bytearray()
    for row in range(ROWS):
        if row % 8 == 0:
            events += bytes([1, 0x03, 0x40 + NOTES[row // 8], 1])  # channel 1: note (octave 4) and instrument 1
        events += b"\0"
    inst = (b"sine".ljust(30, b"\0") + struct.pack(">HHIIIhH", 1, 64, 8363, 0, len(SINE8), 0, 1))
    return (b"DBM0" + bytes([2, 0x15, 0, 0])
            + chunk(b"NAME", b"offered type test".ljust(44, b"\0"))
            + chunk(b"INFO", struct.pack(">HHHHH", 1, 1, 1, 1, channels))
            + chunk(b"SONG", b"offered type test".ljust(44, b"\0") + struct.pack(">HH", 1, 0))
            + chunk(b"INST", inst)
            + chunk(b"PATT", struct.pack(">HI", ROWS, len(events)) + bytes(events))
            + chunk(b"SMPL", struct.pack(">II", 1, len(SINE8)) + SINE8))


# General Digital Music (.gdm, DOS, 1994-96): BWSB's 2GDM converted MOD, S3M,
# 669, FAR, ULT, STM and MED songs into it for DOS games (Epic MegaGames,
# Apogee). A 157-byte header ("GDM\xfe", title, musician, "GMFS", channel
# panning up to the first 255, speed, BPM, the format it came from, and
# where the orders, patterns, sample headers and sample data are), then
# those: 62-byte sample headers, unsigned 8-bit samples, and patterns of
# 64 rows packed as channel bytes (0x20: a note and instrument follow,
# 0x40: an effect follows; 0 ends a row). Converted from S3M: speed 6,
# 125 BPM, so 25 rows are TRACKER_SECONDS; D00 on channel 2 ends the song.
GDM_SECONDS = ROWS * 6 * 2.5 / 125


def gdm_file(channels=4):
    pattern = bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            pattern += bytes([0x20 | 0, ((4 << 4) | NOTES[row // 8]) + 1, 1])
        if row == ROWS - 1:
            pattern += bytes([0x40 | 1, 0x0D, 0])                 # channel 2: D00
        pattern += b"\0"
    pattern = struct.pack("<H", len(pattern) + 2) + bytes(pattern)
    smp = (b"sine".ljust(32, b"\0") + b"SINE.SMP".ljust(12, b"\0")
           + struct.pack("<BIIIBHBB", 0, len(SINE8), 0, len(SINE8) + 1, 0x01 | 0x04, 8363, 64, 0xFF))
    orders = bytes([0])
    order_at = 157
    smp_at = order_at + len(orders)
    data_at = smp_at + len(smp)
    pattern_at = data_at + len(SINE8)
    pan = bytes([3, 12, 12, 3][:channels]) + bytes([0xFF] * (32 - channels))
    head = (b"GDM\xfe" + b"offered type test".ljust(32, b"\0") + b"Unknown".ljust(32, b"\0") + b"\r\n\x1a"
            + b"GMFS" + bytes([1, 0]) + struct.pack("<HBB", 0, 1, 0) + pan + bytes([64, 6, 125])
            + struct.pack("<HIBIBIIBIIIHIH", 3, order_at, 0, pattern_at, 0, smp_at, data_at, 0, 0, 0, 0, 0, 0, 0))
    assert len(head) == 157, len(head)
    return head + orders + smp + bytes((b + 128) & 0xFF for b in SINE8) + pattern



# ---- MPEG audio layer I (.mp1), written bit by bit ----------------------------
# No free encoder in Ubuntu writes layer I. 48 kHz mono, 192 kbit/s, a tone in
# the lowest subbands.
def mp1_file(seconds=1.0):
    frame_bytes = 12 * 192000 // 48000 * 4          # 192 bytes, no padding at 48 kHz
    out = bytearray()
    for f in range(int(seconds * 48000 / 384)):
        v, n = 0, 0

        def put(val, bits):
            nonlocal v, n
            v = (v << bits) | (val & ((1 << bits) - 1))
            n += bits
        # sync, MPEG-1, layer I, no CRC; 192 kbit/s, 48 kHz, no padding, mono
        for val, bits in ((0xFFF, 12), (1, 1), (0b11, 2), (1, 1), (6, 4), (0b01, 2), (0, 1), (0, 1),
                          (0b11, 2), (0, 2), (0, 1), (1, 1), (0, 2)):
            put(val, bits)
        alloc = [4] * 4 + [0] * 28                # 5-bit samples in subbands 0-3
        for a in alloc:
            put(a, 4)
        for sb, a in enumerate(alloc):
            if a:
                put(10 + sb * 4, 6)               # scale factor: loudest in subband 0
        for s in range(12):
            for sb, a in enumerate(alloc):
                if a:
                    t = f * 12 + s
                    put(max(0, min(30, int(15.5 + 14 * math.sin(2 * math.pi * t / (12 + 6 * sb))))), a + 1)
        out += (v << (frame_bytes * 8 - n)).to_bytes(frame_bytes, "big")
    return bytes(out)


# ---- DTS-HD file (.dtshd): FFmpeg's DTS core inside the DTSHDHDR chunks --------
def wrap_dtshd(out, tmp):
    with open(tmp, "rb") as f:
        data = f.read()
    if not data:
        raise ValueError("FFmpeg wrote no DTS frames")
    hdr = bytes(16)
    with open(out, "wb") as f:
        f.write(b"DTSHDHDR" + struct.pack(">Q", len(hdr)) + hdr
                + b"STRMDATA" + struct.pack(">Q", len(data)) + data)


# ---- Dahua DVR and security camera export (.dav), written byte by byte --------
# FFmpeg can read DAV (its dhav demuxer) but not write it. Each chunk: "DHAV",
# its kind (0xFD key frame, 0xFC other frame, 0xF0 sound), a running number,
# its length, the recorder's packed date, a millisecond counter, the stream's
# details (size, codec, frame rate; for sound its channels, codec, rate), the
# frame, then "dhav" and the length again. As recorders write it: H.264 with
# no B-frames and G.711 A-law sound at 8 kHz.
def annexb_access_units(data):
    """(bytes, is_key_frame) of each access unit of an Annex B H.264 stream
    written with access unit delimiters (x264's aud=1)."""
    starts, i = [], 0
    while True:
        j = data.find(b"\x00\x00\x01", i)
        if j < 0 or j + 3 >= len(data):
            break
        if data[j + 3] & 0x1F == 9:                       # access unit delimiter
            starts.append(j - 1 if j > 0 and data[j - 1] == 0 else j)
        i = j + 3
    starts.append(len(data))
    units = [data[a:b] for a, b in zip(starts, starts[1:])]
    return [(u, any(u[k + 3] & 0x1F == 5 for k in range(len(u) - 3) if u[k:k + 3] == b"\x00\x00\x01"))
            for u in units]


def dav_chunk(kind, number, ms, ext, payload):
    length = 24 + len(ext) + len(payload) + 8
    t = 10 * 3600 + ms // 1000
    # 2026-12-12 10:00:00 on, packed as Dahua recorders do: seconds,
    # minutes and hours each in a field of their own
    date = (t % 60) | ((t // 60 % 60) << 6) | ((t // 3600 % 24) << 12) | (12 << 17) | (12 << 22) \
        | ((2026 - 2000) << 26)
    head = (b"DHAV" + bytes([kind, 0, 0, 0]) + struct.pack("<III", number, length, date)
            + struct.pack("<H", ms & 0xFFFF) + bytes([len(ext), 0]))
    return head + ext + payload + b"dhav" + struct.pack("<I", length)


def wrap_dav(out, tmp, fps=25, w=320, h=180):
    """{tmp}: FFmpeg's raw H.264; {out}: its raw A-law sound, replaced by the .dav."""
    with open(tmp, "rb") as f:
        video = annexb_access_units(f.read())
    with open(out, "rb") as f:
        alaw = f.read()
    if not video:
        raise ValueError("FFmpeg wrote no H.264 access units")
    per = 8000 // fps                                     # A-law bytes per video frame
    chunks = []
    for i, (au, key) in enumerate(video):
        ms = i * 1000 // fps
        ext = bytes([0x82, 0, 0, 0]) + struct.pack("<HH", w, h) + bytes([0x81, 0, 0x02, fps])
        chunks.append(dav_chunk(0xFD if key else 0xFC, len(chunks), ms, ext, au))
        sound = alaw[i * per:(i + 1) * per]
        if sound:                                         # mono, A-law, 8 kHz
            chunks.append(dav_chunk(0xF0, len(chunks), ms, bytes([0x83, 1, 0x0E, 2]), sound))
    with open(out, "wb") as f:
        f.write(b"".join(chunks))


# ---- Nullsoft video (.nsv), written byte by byte -------------------------------
# Winamp's streaming video: an NSVf file header, then one chunk per video
# frame, "NSVs" with the stream formats on each key frame and 0xBEEF on the
# others, each carrying that frame and the MP3 bytes of its time. Real files
# hold VP3 or VP6 video, which FFmpeg can't make; VP8 is the same family
# and NSV's own tag for it is in both engines' demuxer.
def ivf_frames(data):
    if data[:4] != b"DKIF":
        raise ValueError("FFmpeg wrote no IVF file")
    i, frames = struct.unpack_from("<H", data, 6)[0], []
    while i + 12 <= len(data):
        size = struct.unpack_from("<I", data, i)[0]
        frames.append(data[i + 12:i + 12 + size])
        i += 12 + size
    return frames


def wrap_nsv(out, tmp, fps=25, w=320, h=180):
    """{tmp}: FFmpeg's VP8 in IVF; {out}: its MP3, replaced by the .nsv."""
    with open(tmp, "rb") as f:
        frames = ivf_frames(f.read())
    with open(out, "rb") as f:
        mp3 = f.read()
    if not frames:
        raise ValueError("FFmpeg wrote no VP8 frames")
    body = bytearray()
    for i, frame in enumerate(frames):
        sound = mp3[len(mp3) * i // len(frames):len(mp3) * (i + 1) // len(frames)]
        if not frame[0] & 1:                              # a VP8 key frame
            body += b"NSVs" + b"VP80" + b"MP3 " + struct.pack("<HHBh", w, h, fps, 0)
        else:
            body += b"\xef\xbe"
        body += bytes([(len(frame) & 0xF) << 4]) + struct.pack("<HH", len(frame) >> 4, len(sound)) + frame + sound
    head = b"NSVf" + struct.pack("<IIIIII", 28, 28 + len(body), len(frames) * 1000 // fps, 0, 0, 0)
    with open(out, "wb") as f:
        f.write(head + bytes(body))


def remove_aside(out, tmp):
    """Removes the file a step left beside the clip ({out}.amr)."""
    if os.path.exists(out + ".amr"):
        os.remove(out + ".amr")


def rmi_file(smf):
    """RIFF MIDI (.rmi): a standard MIDI file inside a RIFF RMID chunk."""
    data = b"data" + struct.pack("<I", len(smf)) + smf + (b"\0" if len(smf) % 2 else b"")
    return b"RIFF" + struct.pack("<I", 4 + len(data)) + b"RMID" + data


# ---- Shorten (.shn), written bit by bit -----------------------------------
# Live-concert trading's lossless format of the 1990s and 2000s. No encoder
# for it ships in Ubuntu or FFmpeg, so this writes one as shorten 3.x does:
# version 2, 16-bit little-endian samples, the WAV header kept verbatim at
# the start (FFmpeg's decoder needs it), then for each block of 256 samples
# and each channel the second-order difference of the samples, Rice-coded
# (FN_DIFF2), and FN_QUIT at the end. Lossless: FFmpeg decodes it back to
# exactly the samples written.
class _Bits:
    def __init__(self):
        self.out, self.acc, self.n = bytearray(), 0, 0

    def put(self, val, bits):
        for i in range(bits - 1, -1, -1):
            self.acc = (self.acc << 1) | ((val >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                self.acc, self.n = 0, 0

    def uvar(self, v, k):
        """Rice code: v >> k zero bits, a one, then the low k bits of v."""
        self.put(0, v >> k)
        self.put(1, 1)
        self.put(v & ((1 << k) - 1), k)

    def svar(self, v, k):
        """Signed: zigzag (0, -1, 1, -2 ... as 0, 1, 2, 3 ...), k + 1 low bits."""
        self.uvar(v << 1 if v >= 0 else (-v << 1) - 1, k + 1)

    def uint(self, v):
        """A header number (version 1 on): first its width, then itself."""
        self.uvar(v.bit_length(), 2)
        self.uvar(v, v.bit_length())

    def done(self):
        if self.n:
            self.put(0, 8 - self.n)
        return bytes(self.out)


def shn_file(seconds=3.0, rate=44100, block=256):
    """Stereo 16-bit Shorten: a 440 Hz tone on the left, 660 Hz on the right."""
    n = int(rate * seconds)
    chans = [[int(12000 * math.sin(2 * math.pi * f * i / rate)) for i in range(n)] for f in (440, 660)]
    wav = (b"RIFF" + struct.pack("<I", 36 + n * 4) + b"WAVE"
           + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, rate, rate * 4, 4, 16)
           + b"data" + struct.pack("<I", n * 4))
    b = _Bits()
    # type 5 (signed 16-bit, low byte first), 2 channels, block size, no LPC,
    # no running mean, no bytes to skip
    for x in (5, 2, block, 0, 0, 0):
        b.uint(x)
    b.uvar(9, 2)                          # FN_VERBATIM: the WAV header, byte by byte
    b.uvar(len(wav), 5)
    for x in wav:
        b.uvar(x, 8)
    hist = [[0, 0], [0, 0]]
    for start in range(0, n, block):
        if n - start < block:
            block = n - start
            b.uvar(5, 2)                  # FN_BLOCKSIZE: a shorter last block
            b.uint(block)
        for ch in (0, 1):
            p1, p2 = hist[ch]
            res = []
            for x in chans[ch][start:start + block]:
                res.append(x - (2 * p1 - p2))
                p1, p2 = x, p1
            hist[ch] = [p1, p2]
            mean = sum(abs(r) for r in res) / block
            k = int(math.log2(mean)) if mean >= 1 else 0
            b.uvar(2, 2)                  # FN_DIFF2, then its Rice width
            b.uvar(k, 3)
            for r in res:
                b.svar(r, k)
    b.uvar(4, 2)                          # FN_QUIT
    return b"ajkg" + bytes([2]) + b.done()


# ---- batch of 16 December 2026: writers for files no FFmpeg muxer makes ----
# Autodesk FLIC animation (.fli: Animator, 1989, 320x200 and 64-level
# colours; .flc: Animator Pro, 1993, any size, 256 colours), written byte by
# byte, as no free encoder makes it: DOS games' and demos' cut-scenes and
# 3D Studio's animations. A palette of eight colour bands (none near black,
# so the format check sees the picture's whole width) and white, sent
# with the first frame (COLOR_64 for .fli, COLOR_256 for .flc), then every
# frame whole, run-length coded (BYTE_RUN): the bands, and a white square
# that moves across them. .fli times frames in 1/70 s (7: 10 a second),
# .flc in milliseconds (40: 25 a second).
FLIC_BANDS = [(235, 235, 235), (235, 235, 16), (16, 235, 235), (16, 235, 16),
              (235, 16, 235), (235, 16, 16), (16, 16, 235), (128, 128, 128)]


def flic_file(kind, w=320, h=180, frames=25):
    fli = kind == "fli"
    palette = FLIC_BANDS + [(255, 255, 255)]
    colours = bytes(c >> 2 if fli else c for rgb in palette for c in rgb)
    colour_chunk = struct.pack("<HBB", 1, 0, len(palette)) + colours
    colour_chunk += bytes(len(colour_chunk) % 2)               # chunks are a whole number of words
    colour_chunk = struct.pack("<IH", 6 + len(colour_chunk), 11 if fli else 4) + colour_chunk
    out = bytearray()
    for f in range(frames):
        box_x = (w - 40) * f // max(1, frames - 1)
        lines = bytearray()
        for y in range(h):
            row = bytearray(min(7, x * 8 // w) for x in range(w))
            if h // 2 - 20 <= y < h // 2 + 20:
                row[box_x:box_x + 40] = bytes([8]) * 40
            line, x = bytearray([0]), 0
            while x < w:                                      # runs of one colour, 127 at most
                run = 1
                while x + run < w and run < 127 and row[x + run] == row[x]:
                    run += 1
                line += bytes([run, row[x]])
                x += run
            lines += line
        brun = struct.pack("<IH", 6 + len(lines) + len(lines) % 2, 15) + lines + bytes(len(lines) % 2)
        chunks = ([colour_chunk] if f == 0 else []) + [brun]
        body = b"".join(chunks)
        out += struct.pack("<IHH8x", 16 + len(body), 0xF1FA, len(chunks)) + body
    speed = 7 if fli else 40
    head = struct.pack("<IHHHHHHI", 128 + len(out), 0xAF11 if fli else 0xAF12, frames, w, h, 8, 3, speed)
    head = head.ljust(80, b"\0")
    head += struct.pack("<II", 128, 128 + struct.unpack_from("<I", out, 0)[0])   # first and second frame
    return head.ljust(128, b"\0") + bytes(out)


# Sony's OpenMG audio (.oma, SonicStage; .aa3, Sony's ATRAC Audio files):
# an "ea3" ID3v2 tag, then the 96-byte EA3 header naming the codec, then
# the sound. Sony's own files mostly hold ATRAC3 or ATRAC3plus, which no
# free encoder writes; the same header also carries MP3 (codec 3) and
# 16-bit 44.1 kHz big-endian PCM (codec 4), as SonicStage stored them. Not
# encrypted (key id 0xFFFF): protected files are refused, as in every
# other player but Sony's.
def oma_file(codec, sound):
    title = b"\0offered type test"                       # Latin-1 TIT2 frame
    frame = b"TIT2" + struct.pack(">I", len(title)) + b"\0\0" + title
    tag = b"ea3\x03\x00\x00" + bytes((len(frame) >> s) & 0x7F for s in (21, 14, 7, 0)) + frame
    header = bytearray(b"EA3\x01\x00\x60\xff\xff") + bytes(88)
    header[32] = codec
    # FFmpeg reads it in blocks of 1024 bytes and marks a shorter last one
    # as damaged (it still decodes it): PCM is padded with silence to a
    # whole block. MP3 can't be padded with zeros (they don't decode), so
    # its last block stays short, as in Sony's own MP3 files.
    if codec == 4:
        sound += bytes(-len(sound) % 1024)
    return tag + bytes(header) + sound


def wrap_oma_mp3(out, tmp):
    with open(tmp, "rb") as f:
        mp3 = f.read()
    with open(out, "wb") as f:
        f.write(oma_file(3, mp3))


def wrap_oma_pcm(out, tmp):
    with open(tmp, "rb") as f:
        pcm = f.read()
    with open(out, "wb") as f:
        f.write(oma_file(4, pcm))


# NIST SPHERE (.sph): speech corpora (TIMIT, Switchboard, the LDC's
# recordings), a 1024-byte text header of name, type and value, then the
# samples. 16 kHz mono 16-bit little-endian PCM, as TIMIT's.
def wrap_sphere(out, tmp, rate=16000):
    with open(tmp, "rb") as f:
        pcm = f.read()
    text = ("NIST_1A\n   1024\n"
            f"sample_count -i {len(pcm) // 2}\nsample_rate -i {rate}\nchannel_count -i 1\n"
            "sample_n_bytes -i 2\nsample_byte_format -s2 01\nsample_coding -s3 pcm\n"
            "speaker_id -s4 test\nend_head\n").encode()
    with open(out, "wb") as f:
        f.write(text.ljust(1024, b" ") + pcm)


# A VDR recording (.vdr, Linux's Video Disk Recorder before 2008, "001.vdr"
# and on): MPEG-2 PES packets one after another, with no pack headers.
# FFmpeg writes a program stream, and this keeps its video and sound
# packets alone.
def strip_packs(out, tmp):
    with open(tmp, "rb") as f:
        d = f.read()
    pes, i = bytearray(), 0
    while i + 4 <= len(d):
        if d[i:i + 3] != b"\0\0\1":
            raise ValueError(f"no start code at {i} in the program stream")
        sid = d[i + 3]
        if sid == 0xBA:                                    # MPEG-2 pack header and its stuffing
            i += 14 + (d[i + 13] & 7)
            continue
        if sid == 0xB9:                                    # end code
            i += 4
            continue
        n = struct.unpack_from(">H", d, i + 4)[0]
        if sid not in (0xBB, 0xBE):                        # not the system header or padding
            pes += d[i:i + 6 + n]
        i += 6 + n
    with open(out, "wb") as f:
        f.write(bytes(pes))


# ---- 16 December 2026: game music and sound, dictation, PVR recordings --------
# Each written byte by byte around sound or pictures FFmpeg makes, or, where
# no free encoder writes the codec, around a tone encoded here. Sounds last
# SOUND_SECONDS (generate_clips.py) like the other audio-only clips.
def _tone(rate, seconds, freq=440, amp=12000):
    """A sine tone as 16-bit sample values."""
    return [int(amp * math.sin(2 * math.pi * freq * i / rate)) for i in range(int(rate * seconds))]


def _c_div(a, b):
    """C's integer division (toward zero), as FFmpeg's decoders divide."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


# Sony's PlayStation ADPCM ("VAG" sound, PS1 to PS3): frames of 16 bytes,
# a filter and shift, a flag byte, then 28 four-bit steps. Encoded here with
# filter 1 (each sample predicted as 60/64 of the one before), each frame's
# shift picked against FFmpeg's decoder (adpcm_psx), whose rounding this
# copies so the encoder's idea of the sound stays the decoder's.
def psx_adpcm(samples):
    out, s1 = bytearray(), 0
    for at in range(0, len(samples), 28):
        block = samples[at:at + 28]
        block = block + [0] * (28 - len(block))
        best = None
        for shift in range(13):
            prev, steps, err = s1, [], 0
            for x in block:
                pred = _c_div(prev * 60, 64)
                unit = 4096 >> shift
                n = max(-8, min(7, round((x - pred) / unit)))
                y = ((n * 4096) >> shift) + pred
                steps.append(n & 15)
                err += (x - y) ** 2
                prev = y
                if best is not None and err >= best[0]:
                    break   # can't beat the best shift so far: the same choice, sooner
            if best is None or err < best[0]:
                best = (err, shift, steps, prev)
        _, shift, steps, s1 = best
        out += bytes([(1 << 4) | shift, 0]) + bytes(steps[i] | (steps[i + 1] << 4) for i in range(0, 28, 2))
    return bytes(out)


# Nintendo's DSP ADPCM (GameCube, Wii, Wii U, 3DS music): frames of 8 bytes,
# a predictor pair and a scale, then 14 four-bit steps; the file carries 8
# predictor pairs. Here one pair (2048, 0: each sample predicted as the one
# before), each frame's scale picked against FFmpeg's decoder (adpcm_thp).
# Returns the frames and, for each frame, the two samples before it.
def dsp_adpcm(samples):
    out, hist, s1, s2 = bytearray(), [], 0, 0
    for at in range(0, len(samples), 14):
        block = samples[at:at + 14]
        block = block + [0] * (14 - len(block))
        hist.append((s1, s2))
        best = None
        for scale in range(13):
            a, b, steps, err = s1, s2, [], 0
            for x in block:
                pred = (a * 2048) >> 11
                n = max(-8, min(7, round((x - pred) / (1 << scale))))
                y = max(-32768, min(32767, pred + n * (1 << scale)))
                steps.append(n & 15)
                err += (x - y) ** 2
                a, b = y, a
                if best is not None and err >= best[0]:
                    break   # as in psx_adpcm()
            if best is None or err < best[0]:
                best = (err, scale, steps, a, b)
        _, scale, steps, s1, s2 = best
        out += bytes([scale]) + bytes((steps[i] << 4) | steps[i + 1] for i in range(0, 14, 2))
    return bytes(out), hist


DSP_COEFS = [2048, 0] * 8

# The written tones' levels: a sine of amplitude 12000 peaks at -8.7 dB of
# full scale, one of 6000 at -14.7 dB. A clip that lists them as its
# "file_peaks" is decoded whole once made, and fails to be made if a channel
# peaks elsewhere (generate_clips.py, within 1.5 dB): a click at full
# scale, as zero padding made at the end of the .sds sample, peaks at 0 dB.
# As "channel_peaks" they are checked as the app plays the clip
# (play_clips.py, channel_problems), up to where the player's reading ends.
STEREO_TONES = ((440, 12000), (660, 6000))
TONE_PEAKS_MONO = [["FC", round(20 * math.log10(12000 / 32768), 1)]]
TONE_PEAKS_STEREO = [["FL", round(20 * math.log10(12000 / 32768), 1)], ["FR", round(20 * math.log10(6000 / 32768), 1)]]
# where the looping samples go back to: a DSP frame's start, about 1 s in
DSP_LOOP_AT = 14 * 2285


def _pad(data, align):
    return data + bytes(-len(data) % align)


def _dsp_stream(rate, block_size, seconds, tones=((440, 12000),), loop_at=None):
    """A DSP ADPCM tone per channel (tones: each channel's frequency and
    amplitude) and the numbers its file headers carry. loop_at: the sample
    a looping song goes back to (a frame's start), or None."""
    chans = []
    for freq, amp in tones:
        pcm = _tone(rate, seconds, freq, amp)
        data, hist = dsp_adpcm(pcm)
        chans.append(dict(pcm=pcm, data=data, hist=hist, first=data[0]))
    pcm, data = chans[0]["pcm"], chans[0]["data"]
    per_block = block_size // 8 * 14
    blocks = -(-len(data) // block_size)
    last_used = len(data) - (blocks - 1) * block_size
    for c in chans:
        c["seek"] = [c["hist"][b * block_size // 8] for b in range(blocks)]
        # where a loop starts: that frame's predictor and scale, and the two
        # samples before it (the decoder's history there)
        f = (loop_at or 0) // 14
        c["loop"] = (c["data"][f * 8], *c["hist"][f])
    return dict(pcm=pcm, data=data, blocks=blocks, per_block=per_block, block_size=block_size,
                last_used=last_used, last_samples=len(pcm) - (blocks - 1) * per_block,
                last_size=-(-last_used // 32) * 32, seek=chans[0]["seek"], first=data[0],
                chans=chans, loop=1 if loop_at is not None else 0, loop_at=loop_at or 0)


def _dsp_blocks(s):
    """The blocks of a DSP stream as the file holds them: each block holds
    each channel's piece in turn; the last block's pieces padded to 32
    bytes each."""
    out = bytearray()
    for b in range(s["blocks"]):
        for c in s["chans"]:
            piece = c["data"][b * s["block_size"]:(b + 1) * s["block_size"]]
            out += piece if b < s["blocks"] - 1 else _pad(piece, 32)
    return bytes(out)


# Wii music (.brstm, "RSTM"): big-endian. A file header naming its chunks;
# HEAD (stream info: codec 2 = DSP ADPCM, loop flag, channels, rate, loop
# start, length, blocks; then the tracks; then the channels: a table of
# their offsets, and each one's predictor pairs, starting history and
# history at the loop start); ADPC (each block's starting history, per
# channel); DATA (the blocks, each holding each channel's piece in turn).
# 32 kHz; mono by default. tones: each channel's frequency and amplitude;
# loop_at: the sample a looping song goes back to, as most game music does.
def brstm_file(seconds, rate=32000, tones=((440, 12000),), loop_at=None):
    s = _dsp_stream(rate, 0x2000, seconds, tones, loop_at)
    n = len(s["chans"])
    head1_at, head2_at, head3_at = 0x18, 0x4C, 0x5C
    ch0_at = head3_at + 4 + 8 * n                      # past the channel count and offsets
    info = 8 + 48                                      # a channel: its info's offset, then the info
    body = (struct.pack(">IIIIII", 0x01000000, head1_at, 0x01000000, head2_at, 0x01000000, head3_at))
    head1 = bytearray(struct.pack(">BBBBHHIIIIIIIIIII", 2, s["loop"], n, 0, rate, 0, s["loop_at"], len(s["pcm"]),
                                  0, s["blocks"], s["block_size"], s["per_block"],
                                  s["last_used"], s["last_samples"], s["last_size"], s["per_block"], 4))
    # one track holding every channel
    head2 = struct.pack(">BBHII", 1, 0, 0, 0x01000000, head2_at + 12) + bytes([n] + list(range(n)) + [0] * (3 - n))
    head3 = struct.pack(">BBH", n, 0, 0) + b"".join(struct.pack(">II", 0x01000000, ch0_at + k * info) for k in range(n))
    for k, c in enumerate(s["chans"]):
        head3 += (struct.pack(">II", 0x01000000, ch0_at + k * info + 8) + struct.pack(">16h", *DSP_COEFS)
                  + struct.pack(">HHhhHhhH", 0, c["first"], 0, 0, *c["loop"], 0))
    head_body = body + bytes(head1) + head2 + head3
    head = _pad(b"HEAD" + struct.pack(">I", 0) + head_body, 32)
    head = head[:4] + struct.pack(">I", len(head)) + head[8:]
    adpc = _pad(b"ADPC" + struct.pack(">I", 0)
                + b"".join(struct.pack(">hh", *c["seek"][b]) for b in range(s["blocks"]) for c in s["chans"]), 32)
    adpc = adpc[:4] + struct.pack(">I", len(adpc)) + adpc[8:]
    blocks = _dsp_blocks(s)
    head_at = 0x40
    adpc_at = head_at + len(head)
    data_at = adpc_at + len(adpc)
    data = b"DATA" + struct.pack(">II", 0x20 + len(blocks), 0x18) + bytes(0x14) + bytes(blocks)
    # the stream info's start of the sound: just past DATA's own 0x20 bytes
    head = bytearray(head)
    struct.pack_into(">I", head, 8 + len(body) + 16, data_at + 0x20)
    size = data_at + len(data)
    top = (b"RSTM" + struct.pack(">HBBIHH", 0xFEFF, 1, 0, size, 0x40, 2)
           + struct.pack(">IIIIII", head_at, len(head), adpc_at, len(adpc), data_at, len(data)))
    return _pad(top, 0x40) + bytes(head) + adpc + data


# Wii U and 3DS music (.bfstm "FSTM", big-endian; .bcstm "CSTM", little-
# endian): a header naming its sections (INFO 0x4000, SEEK 0x4001, DATA
# 0x4002); INFO holds references to the stream info (codec 2 = DSP ADPCM,
# loop flag, channels, rate, loop start, length, blocks), the tracks and the
# channels (a table of references to each channel's info, each of which
# refers to its DSP ADPCM info: predictor pairs, starting history, history
# at the loop start); SEEK each block's starting history per channel
# (little-endian in the big-endian kind too, as Nintendo's tools wrote it);
# DATA the blocks, each holding each channel's piece in turn. 32 kHz; mono
# by default; tones and loop_at as for brstm_file().
def cstm_file(magic, seconds, rate=32000, tones=((440, 12000),), loop_at=None):
    e = ">" if magic == b"FSTM" else "<"
    s = _dsp_stream(rate, 0x2000, seconds, tones, loop_at)
    n = len(s["chans"])
    stream_info = struct.pack(e + "BBBBIIIIIIIIIII", 2, s["loop"], n, 0, rate, s["loop_at"], len(s["pcm"]), s["blocks"],
                              s["block_size"], s["per_block"], s["last_used"], s["last_samples"],
                              s["last_size"], 4, s["per_block"]) + struct.pack(e + "HHI", 0x1F00, 0, 0x18)
    # The channel table (count, then a reference to each channel's info, from
    # the table's start), the channels' infos (each a reference to its DSP
    # ADPCM info, from the info's start), then the DSP ADPCM infos.
    table = 4 + 8 * n
    channels = struct.pack(e + "I", n) + b"".join(struct.pack(e + "HHI", 0x4102, 0, table + 8 * k) for k in range(n))
    dsp_at = table + 8 * n
    channels += b"".join(struct.pack(e + "HHI", 0x0300, 0, dsp_at + 46 * k - (table + 8 * k)) for k in range(n))
    for c in s["chans"]:
        channels += struct.pack(e + "16h", *DSP_COEFS) + struct.pack(e + "HhhHhhH", c["first"], 0, 0, *c["loop"], 0)
    refs_len = 24
    stream_at = refs_len
    channels_at = stream_at + len(stream_info)
    refs = (struct.pack(e + "HHI", 0x4100, 0, stream_at) + struct.pack(e + "HHI", 0x0101, 0, 0xFFFFFFFF)
            + struct.pack(e + "HHI", 0x0101, 0, channels_at))
    info = _pad(b"INFO" + struct.pack(e + "I", 0) + refs + stream_info + channels, 32)
    info = info[:4] + struct.pack(e + "I", len(info)) + info[8:]
    seek = _pad(b"SEEK" + struct.pack(e + "I", 0)
                + b"".join(struct.pack("<hh", *c["seek"][b]) for b in range(s["blocks"]) for c in s["chans"]), 32)
    seek = seek[:4] + struct.pack(e + "I", len(seek)) + seek[8:]
    blocks = _dsp_blocks(s)
    data = b"DATA" + struct.pack(e + "I", 0x20 + len(blocks)) + bytes(0x18) + bytes(blocks)
    info_at = 0x40
    seek_at = info_at + len(info)
    data_at = seek_at + len(seek)
    size = data_at + len(data)
    bom = b"\xfe\xff" if e == ">" else b"\xff\xfe"
    top = (magic + bom + struct.pack(e + "HIIHH", 0x40, 0x02000000, size, 3, 0)
           + struct.pack(e + "HHII", 0x4000, 0, info_at, len(info)) + struct.pack(e + "HHII", 0x4001, 0, seek_at, len(seek))
           + struct.pack(e + "HHII", 0x4002, 0, data_at, len(data)))
    return _pad(top, 0x40) + info + seek + data


# PlayStation sound (.vag, PS1 and PS2 sound effects and voices): "VAGp", a
# version, the data's size and its rate, big-endian, a name; from 0x30 the
# PlayStation ADPCM frames, mono, after one silent frame as Sony's tools write.
def vag_file(seconds, rate=22050):
    data = bytes(16) + psx_adpcm(_tone(rate, seconds))
    head = b"VAGp" + struct.pack(">IIII", 0x20, 0, len(data), rate) + bytes(12) + b"offered type".ljust(16, b"\0")
    return head + data


# PlayStation 2 music (.ss2, .ads: Sony's PS2 SDK "SShd"/"SSbd"): a
# little-endian header (codec 0x10 = PlayStation ADPCM, rate, channels,
# interleave), then the data: each channel's next `interleave` bytes in
# turn. Mono by default, 16-byte interleave; tones: each channel's
# frequency and amplitude. A channel's sound is filled out to a whole
# number of interleave pieces with silent frames, as Sony's tools do.
def ss2_file(seconds, rate=22050, tones=((440, 12000),), interleave=0x10):
    chans = [psx_adpcm(_tone(rate, seconds, freq, amp)) for freq, amp in tones]
    pieces = -(-len(chans[0]) // interleave)
    chans = [c.ljust(pieces * interleave, b"\0") for c in chans]
    data = b"".join(c[k * interleave:(k + 1) * interleave] for k in range(pieces) for c in chans)
    return (b"SShd" + struct.pack("<IIIIIII", 0x18, 0x10, rate, len(chans), interleave, 0xFFFFFFFF, 0xFFFFFFFF)
            + b"SSbd" + struct.pack("<I", len(data)) + data)


# PlayStation 3 music and sound (.msf, "MSFC"): a big-endian header (codec
# 7 = MP3, channels, data size, rate), padded to 0x40, then MPEG audio.
def wrap_msf(out, tmp):
    with open(tmp, "rb") as f:
        mp3 = f.read()
    head = b"MSFC" + struct.pack(">IIII", 7, 2, len(mp3), 44100) + struct.pack(">I", 0xFFFFFFFF)
    with open(out, "wb") as f:
        f.write(_pad(head + bytes(4 * 4), 0x40) + mp3)


# xWMA (.xwm, .xwma: Xbox 360 and PC games' music and voices, as Skyrim's and
# Fallout's): RIFF "XWMA" with a WMA 2 "fmt " chunk, "dpds" (bytes decoded
# after each packet) and the packets. FFmpeg's WMA 2 encoder writes its
# packets into a WAV; this moves them into xWMA. Microsoft's xWMA encoder
# writes no codec data (FFmpeg then assumes the flags it chose); FFmpeg's
# packets need theirs, so the "fmt " chunk keeps FFmpeg's.
def wrap_xwma(out, tmp):
    with open(tmp, "rb") as f:
        wav = f.read()
    if wav[:4] != b"RIFF" or wav[8:12] != b"WAVE":
        raise ValueError("FFmpeg wrote no WAV")
    chunks, i = {}, 12
    while i + 8 <= len(wav):
        cid, n = wav[i:i + 4], struct.unpack_from("<I", wav, i + 4)[0]
        chunks[cid] = wav[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    fmt, data = chunks[b"fmt "], chunks[b"data"]
    channels, rate = struct.unpack_from("<HI", fmt, 2)
    align = struct.unpack_from("<H", fmt, 12)[0]
    packets = len(data) // align
    per_packet = 2048 * channels * 2                  # 2048 samples a packet, 16-bit, decoded
    dpds = b"".join(struct.pack("<I", (k + 1) * per_packet) for k in range(packets))
    body = (b"XWMA" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"dpds" + struct.pack("<I", len(dpds)) + dpds
            + b"data" + struct.pack("<I", packets * align) + data[:packets * align])
    with open(out, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body)) + body)


# The xWMA samples' sound: a tone in each channel at its level in
# TONE_PEAKS_STEREO for the first frame that the decoder gives (2048
# samples, XWMA_LOUD_START seconds), 6 dB below it after, so that each
# channel's level holds only if the sound played from its start
# (play_clips.py, "loud_start"): mpv seeked to the start as it turned the
# sound on, FFmpeg's xWMA reader has no place for the first packet, and the
# seek landed on the second (LocalStreams.h, isXwma()). FFmpeg's WMA 2
# encoder writes a frame a packet, and the decoded sound leaves out the
# start of its input: its input stays loud for XWMA_ENCODER_LOUD seconds, and
# the decoded file's first frame, its first packet, is loud (each channel's
# peak at its level, then 6 dB below from sample 2048 on: FFmpeg 6.1, 16
# December 2026).
XWMA_LOUD_START = 0.05
XWMA_ENCODER_LOUD = 0.06


def xwma_sound(seconds):
    left, right = (10 ** (level / 20) for _, level in TONE_PEAKS_STEREO)
    loud = f"if(lt(t,{XWMA_ENCODER_LOUD}),1,0.5)*sin(2*PI*440*t)"
    return ["-f", "lavfi", "-i", f"aevalsrc='{left:.4f}*{loud}|{right:.4f}*{loud}':s=44100:d={seconds}"]


def _dss_head(codec):
    """A DSS file's header: 2 blocks of 512 bytes ("\\x02dss", author,
    recording times as YYMMDDhhmmss, the codec at 0x2A4, a comment)."""
    head = bytearray(1024)
    head[0:4] = b"\x02dss"
    head[0x0C:0x1C] = b"TEST".ljust(16, b"\0")
    head[0x26:0x32] = b"261216100000"
    head[0x32:0x3E] = b"261216100003"
    head[0x2A4] = codec
    head[0x31E:0x31E + 16] = b"offered type".ljust(16, b"\0")
    return bytes(head)


# Olympus dictation (.dss, Digital Speech Standard: Olympus and Philips
# voice recorders): the header (_dss_head; codec 2 = LP mode, G.723.1),
# then 512-byte blocks of a 6-byte block header (where the first frame
# starts, how many start there) and 506 bytes of G.723.1 frames, which run
# on across blocks. The last block is filled with zeros past the last
# frame, as Olympus' software writes it (FFmpeg's notes on 13 of its LP
# files, November 2026; other files end the sound with 0xFF and fill the
# block with that). FFmpeg 8.0 and older read zeros as more frames, near
# silent; the app's player ends the file at its last frame
# (src/player/DssEnd.h).
def wrap_dss(out, tmp):
    with open(tmp, "rb") as f:
        frames = f.read()
    head = _dss_head(2)
    stream = frames
    starts, at = [], 0   # where each frame starts in the sound (G.723.1: 24, 20, 4 or 1 bytes)
    while at < len(frames):
        starts.append(at)
        at += (24, 20, 4, 1)[frames[at] & 3]
    body = bytearray()
    for at in range(0, len(stream), 506):
        piece = stream[at:at + 506]
        # Byte 1: where the block's first frame starts, in 16-bit words from
        # the block's start (past the rest of a frame the block before
        # began; where the sound ends, if no frame starts in the block).
        # Byte 2: how many frames start in the block. FFmpeg 8.0 seeks by
        # byte 1 (mpv seeks to the start as it begins); newer FFmpeg (the
        # Windows build's) reads each block's frames by both, so a file with
        # 0 there plays nothing.
        first = next((i for i in starts if i >= at), len(frames)) - at
        count = sum(1 for i in starts if at <= i < at + 506)
        body += bytes([2, (6 + first) // 2, count, 0, 0, 0]) + piece + bytes(506 - len(piece))
    with open(out, "wb") as f:
        f.write(bytes(head) + bytes(body))


# DSS in SP mode (codec 0: the recorders' standard-play mode, Olympus' own
# codec, which FFmpeg decodes as dss_sp): frames of 328 bits (41 bytes),
# each 264 samples at 11 kHz: 14 indexes into the codec's filter tables;
# four subframes, each with its pitch (adaptive) gain, the places of its 7
# pulses as one combinatorial number, their gain and each pulse's sign and
# size; the four subframes' pitch lags as one number. No free encoder
# writes it, so the frames are made here: a voice-like buzz, a pulse train
# at a pitch of 200 Hz (a lag of 60 samples at the codec's inner 12 kHz)
# through a flat filter, its pitch gain low enough that it holds steady
# (about -13 dB at its peak). On disk the frames run on as one stream of
# 16-bit words with their bytes swapped, in 512-byte blocks whose 6-byte
# header gives where the block's first frame starts (byte 1, in words; a
# frame starting at an odd byte of its pair shows in bit 7 of byte 0) and
# how many start in it (byte 2).
# 126 frames: 3.02 s, near the other sound samples' 3 s (play_clips_test.py
# holds them to about that length). The last block is filled with zeros
# past the last frame, as recorders write whole blocks (Olympus' software
# fills LP files' with zeros, and SP recordings carry up to a block's
# padding too: 5 and 8 frames' worth in two of those FFmpeg's notes of
# November 2026 measured). FFmpeg 8.0 and older read that padding as 9 more
# frames, a burst at full scale (0.0 dB): the app's player ends the file at
# its last frame (src/player/DssEnd.h), and newer FFmpeg stops there too.
# So the whole-file check decodes the frames the file states and no more
# (file_peaks_samples); tst_player plays the same file through the app's
# player and measures all of it (aDictationEndsAtItsLastFrame).
DSS_SP_FRAMES = 126
DSS_SP_SECONDS = DSS_SP_FRAMES * 264 / 11000
DSS_SP_PEAKS = [["FC", -12.7]]   # as FFmpeg 6.1, 8.0 and the Windows engine decode it


def dss_sp_frame(filters, subframes, lags):
    """One SP frame: filters (14 table indexes), subframes (4 of: pitch
    gain index, pulse places, pulse gain index, 7 pulse values), lags (4
    pitch lags: the first 36-186, each later one within 0-47 of the one
    before less 23, as the codec codes them)."""
    bits = []

    def put(v, n):
        bits.extend((v >> (n - 1 - i)) & 1 for i in range(n))

    for i, f in enumerate(filters):
        put(f, 5 if i < 2 else 4 if i < 8 else 3)
    for gain, places, pulse_gain, values in subframes:
        put(gain, 5)
        put(places, 31)
        put(pulse_gain, 6)
        for v in values:
            put(v, 3)
    combined, scale, prev = lags[0] - 36, 151, lags[0]
    for lag in lags[1:]:
        step = lag - (139 if prev > 162 else max(prev - 23, 36))
        if not 0 <= step < 48:
            raise ValueError(f"pitch lag {lag} after {prev} can't be coded")
        combined += step * scale
        scale *= 48
        prev = lag
    put(combined, 24)
    return bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, 328, 8))


def dss_sp_file(frames=DSS_SP_FRAMES):
    flat = [25, 10, 9, 5, 8, 5, 7, 6, 4, 3, 4, 4, 4, 4]      # each the table's entry nearest 0
    sub = (12, 123456, 63, [7, 0, 7, 0, 7, 0, 7])
    frame = dss_sp_frame(flat, [sub] * 4, [60] * 4)
    t = frame * frames
    if frames % 2:
        raise ValueError("SP frames come in pairs")
    stream = b"".join(bytes([t[i + 1], t[i]]) for i in range(0, len(t), 2))
    # Where each frame starts: the first of a pair at its first byte; the
    # second two bytes into its pair's second half (its first byte sits in
    # the word before, beside the first frame's last).
    starts = [82 * (k // 2) + (42 if k % 2 else 0) for k in range(frames)]
    body = bytearray()
    for at in range(0, len(stream), 506):
        piece = stream[at:at + 506]
        k = next((k for k, i in enumerate(starts) if i >= at), None)
        first, odd = (starts[k] - at, k % 2) if k is not None else (len(stream) - at, 0)
        count = sum(1 for i in starts if at <= i < at + 506)
        body += bytes([0x80 * odd, (6 + first) // 2 - odd, count, 0, 0, 0]) + piece + bytes(506 - len(piece))
    return _dss_head(0) + bytes(body)


class _BitList(list):
    """Bits, most significant first, for the encoders below."""

    def put(self, value, n):
        self.extend((value >> (n - 1 - i)) & 1 for i in range(n))

    def to_bytes(self, size):
        if len(self) > size * 8:
            raise ValueError(f"{len(self)} bits don't fit in {size} bytes")
        b = self + [0] * (size * 8 - len(self))
        return bytes(int("".join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))


def _mdct_kernels(half, window, lines):
    """Rows of window[n] * cos(pi/half * (n + 0.5 + half/2) * (k + 0.5)),
    one per line k: the forward MDCT that FFmpeg's inverse one undoes."""
    return {k: [window[n] * math.cos(math.pi / half * (n + 0.5 + half / 2) * (k + 0.5)) for n in range(2 * half)]
            for k in lines}


def _mdct_frames(x, half, kernels, frames):
    """Each frame's MDCT of x: frame t over x[(t-1)*half, (t+1)*half), with
    zeros outside x."""
    out = []
    for t in range(frames):
        seg = [x[j] if 0 <= j < len(x) else 0.0 for j in range((t - 1) * half, (t + 1) * half)]
        out.append({k: sum(map(operator.mul, row, seg)) for k, row in kernels.items()})
    return out


# PS3 music and sound in ATRAC3 (.msf, codecs 4-6: Sony's ATRAC3 at 66, 105
# and 132 kbit/s, the first in joint stereo), as most PS3 games carry it.
# No free encoder writes ATRAC3, so the frames are made here: a tone in the
# lowest of its four bands (0-5.5 kHz), as ATRAC3 codes it: the band's
# signal (the tone at a quarter of the rate) through the MDCT that FFmpeg's
# decoder undoes (256 lines, its window shape), the lowest 32 lines in four
# subbands, each with a scale factor and 6-bit values. Each channel's sound
# unit: 0x28, one band coded, no gain changes, no tonal parts, then the
# spectrum. In joint stereo (codec 4) a frame holds both: the sum signal's
# unit from the frame's start, the difference's written backwards from its
# end, after its weighting and matrix codes (3: left = sum + difference,
# right = sum - difference). Frames of 1024 samples, 44.1 kHz.
AT3_SUBBANDS = [0, 8, 16, 24, 32]
AT3_SCALE = [2.0 ** ((i - 15) / 3.0) for i in range(64)]
AT3_FRAME_BYTES = {4: 96, 5: 152, 6: 192}      # per channel, as FFmpeg's MSF reader sets them
AT3_GAIN = 128   # the decoder's output level for the MDCT here: found by decoding it


def _at3_unit(bits, spectrum, second=False):
    bits.put(3, 2) if second else bits.put(0x28, 6)
    bits.put(0, 2)                    # one band coded (the lowest)
    bits.put(0, 3)                    # no gain changes in it
    bits.put(0, 5)                    # no tonal components
    bits.put(len(AT3_SUBBANDS) - 2, 5)
    bits.put(1, 1)                    # values of constant length
    for _ in AT3_SUBBANDS[1:]:
        bits.put(7, 3)                # 6-bit values in each subband
    scales = []
    for a, b in zip(AT3_SUBBANDS, AT3_SUBBANDS[1:]):
        top = max(abs(spectrum[k]) for k in range(a, b))
        sf = next((i for i, v in enumerate(AT3_SCALE) if v * 31 / 31.5 >= top), 63)
        scales.append(sf)
        bits.put(sf, 6)
    for (a, b), sf in zip(zip(AT3_SUBBANDS, AT3_SUBBANDS[1:]), scales):
        for k in range(a, b):
            bits.put(max(-32, min(31, round(spectrum[k] * 31.5 / AT3_SCALE[sf]))) & 63, 6)


def msf_atrac3_file(codec, seconds, rate=44100, tones=((440, 12000), (440, 6000))):
    """A stereo .msf in ATRAC3 (codec 4, 5 or 6): each channel a tone
    (frequency, amplitude) in the lowest band."""
    band_rate = rate / 4
    n = int(band_rate * seconds)
    sig = [[amp / 32768 * math.sin(2 * math.pi * freq * i / band_rate) for i in range(n)] for freq, amp in tones]
    if codec == 4:   # joint stereo: the sum and the difference
        sig = [[(l + r) / 2 for l, r in zip(*sig)], [(l - r) / 2 for l, r in zip(*sig)]]
    window = [0.0] * 512
    for i in range(256):
        window[i] = window[511 - i] = math.sin(((i + 0.5) / 256 - 0.5) * math.pi) + 1
    kernels = _mdct_kernels(256, window, range(AT3_SUBBANDS[-1]))
    frames = -(-n // 256) + 1
    spectra = [[{k: v * AT3_GAIN for k, v in f.items()} for f in _mdct_frames(x, 256, kernels, frames)] for x in sig]
    size = AT3_FRAME_BYTES[codec]
    data = bytearray()
    for t in range(frames):
        if codec == 4:
            first, second = _BitList(), _BitList()
            _at3_unit(first, spectra[0][t])
            second.put(0, 1)
            second.put(7, 3)               # no weighting of the upper bands
            for _ in range(4):
                second.put(3, 2)           # each band: left = sum + difference, right = sum - difference
            _at3_unit(second, spectra[1][t], second=True)
            a = first.to_bytes(-(-len(first) // 8))
            b = second.to_bytes(-(-len(second) // 8))
            data += a + bytes(2 * size - len(a) - len(b)) + b[::-1]
        else:
            for ch in spectra:
                bits = _BitList()
                _at3_unit(bits, ch[t])
                data += bits.to_bytes(size)
    head = b"MSFC" + struct.pack(">IIII", codec, 2, len(data), rate) + struct.pack(">I", 0xFFFFFFFF)
    return _pad(head + bytes(4 * 4), 0x40) + bytes(data)


# xWMA as Microsoft's own encoder (xWMAEncode) writes it, as Xbox 360 and PC
# games carry it: WMA 2 with no codec data in its "fmt " chunk, which
# FFmpeg's xWMA reader then fills in with the flags that encoder uses: a bit
# reservoir (frames run on across packets, each packet saying how many
# bits of the frame before it holds) and blocks of varying length (each
# frame names its own). FFmpeg's WMA 2 encoder writes neither, so the frames
# are made here: 2048-sample frames, each one block of the full length, a
# tone in each channel through the MDCT that FFmpeg's decoder undoes (its
# sine window), the lines that matter coded as escapes, with flat
# exponents; filled out with coded zeros to the stream's bit rate, so its
# packets hold as many frames as their time. 44.1 kHz stereo at 48 kbit/s
# in packets of 2230 bytes; "dpds" gives the samples decoded after each
# packet, as the encoder writes it.
#
# With loud_start, the tones play at their levels in the first frame alone
# (the first 2048 samples, 0.05 s: the decoder gives a frame of what it was
# fed a frame before) and 6 dB below them after it, so that the levels of
# each channel hold only if the sound played from its first sample: the
# app's player once seeked to the start as it turned the sound on, and that
# seek landed on the second packet, losing the first 0.42 s (LocalStreams.h,
# isXwma()).
XWMA_RATE, XWMA_BITRATE, XWMA_ALIGN = 44100, 48000, 2230
XWMA_GAIN = 32       # the decoder's output level for the MDCT here: found by decoding it
XWMA_TOTAL_GAIN = 90  # the frames' gain: their values then take 9 bits
XWMA_ESCAPE, XWMA_END = (0x3E6, 11), (0xF6, 9)   # in the coefficient table FFmpeg picks at this rate


def _xwma_bands(frame_len, rate):
    """The exponent bands of a full-length block, as FFmpeg's WMA decoder
    works them out from the critical frequencies."""
    bands, last = [], 0
    for f in (100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000, 2320, 2700, 3150, 3700,
              4400, 5300, 6400, 7700, 9500, 12000, 15500, 24500):
        pos = min(((frame_len * 2 * f) + (rate << 1)) // (4 * rate) << 2, frame_len)
        if pos > last:
            bands.append(pos - last)
        if pos >= frame_len:
            break
        last = pos
    return bands


def xwma_file(seconds, tones=((440, 12000), (440, 6000)), loud_start=False):
    rate, flb, half = XWMA_RATE, 11, 2048
    channels = len(tones)
    bps = XWMA_BITRATE / (channels * rate)
    offset_bits = int(bps * half / 8 + 0.5).bit_length() - 1 + 2     # the packet header's bit offset width
    length_bits = 3                                                   # 5 block lengths
    coefs = half - half * 9 // 100
    bands = _xwma_bands(half, rate)
    values = 9                                                        # bits of an escaped value at this gain
    n = int(rate * seconds)
    window = [math.sin(math.pi * (i + 0.5) / (2 * half)) for i in range(2 * half)]
    kernels = _mdct_kernels(half, window, range(25, 58))             # the lines around 440 Hz
    frames = -(-n // half) + 2                                         # and the decoder's two frames of delay
    scale = XWMA_GAIN * 1024 / 10 ** (XWMA_TOTAL_GAIN / 20)
    loud = 2 * half if loud_start else n                           # the input that comes out first
    spectra = [_mdct_frames([amp / 32768 * (1 if i < loud else 0.5) * math.sin(2 * math.pi * freq * i / rate)
                             for i in range(n)], half, kernels, frames) for freq, amp in tones]
    head = 4 + 4 + offset_bits + 3
    room = XWMA_ALIGN * 8 - head
    per_packet = XWMA_ALIGN * 8 / XWMA_BITRATE * rate / half          # frames a packet's time holds

    def frame(t, reset, fill):
        b = _BitList()
        if reset:                        # a packet's first frame names the block lengths before and now
            b.put(0, length_bits)
            b.put(0, length_bits)
        b.put(0, length_bits)            # and the next: all full length
        b.put(0, 1)                      # no mid/side
        for _ in range(channels):
            b.put(1, 1)                  # each channel coded
        b.put(XWMA_TOTAL_GAIN - 1, 7)
        for _ in range(channels):
            for _ in bands:
                b.put(0, 1)              # every exponent band as the one before (flat)
        for ch, spectrum in enumerate(spectra):
            levels = {k: round(v * scale) for k, v in spectrum[t].items()}
            if ch == 0:
                for i in range(fill):
                    levels[coefs - 2 - i] = None          # a coded zero, to fill the frame
            last = -1
            for k in sorted(levels):
                v = levels[k]
                if v == 0:
                    continue
                v = v or 0
                if abs(v) >= 1 << values:
                    raise ValueError("an xWMA value doesn't fit")
                b.put(*XWMA_ESCAPE)
                b.put(abs(v), values)
                b.put(k - last - 1, flb)
                b.put(1 if v > 0 else 0, 1)
                last = k
            b.put(*XWMA_END)
        return b

    stream, ends, starters = _BitList(), [], set()
    unit = XWMA_ESCAPE[1] + values + flb + 1
    for t in range(frames):
        p = len(stream) // room
        reset = p not in starters
        starters.add(p)
        bare = len(frame(t, reset, 0))
        fill = max(0, round((round((t + 1) * room / per_packet) - len(stream) - bare) / unit))
        stream += frame(t, reset, fill)
        ends.append(len(stream))
    data, decoded = bytearray(), []
    for p in range(-(-len(stream) // room)):
        lo, hi = p * room, (p + 1) * room
        done = [e for e in ends if lo < e <= hi]
        carried = p > 0 and lo not in ends            # a frame begun in the packet before runs on here
        if not done or len(done) > 15:
            raise ValueError("an xWMA packet must end 1 to 15 frames")
        b = _BitList()
        b.put(p & 15, 4)
        b.put(len(done) + (0 if carried else 1), 4)
        b.put(done[0] - lo if carried else 0, offset_bits + 3)
        b.extend(stream[lo:hi])
        data += b.to_bytes(XWMA_ALIGN)
        decoded.append(sum(1 for e in ends if e <= hi) * half * channels * 2)
    fmt = struct.pack("<HHIIHHH", 0x161, channels, rate, XWMA_BITRATE // 8, XWMA_ALIGN, 16, 0)
    dpds = b"".join(struct.pack("<I", d) for d in decoded)
    body = (b"XWMA" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"dpds" + struct.pack("<I", len(dpds)) + dpds
            + b"data" + struct.pack("<I", len(data)) + bytes(data))
    return b"RIFF" + struct.pack("<I", len(body)) + body


# MIDI Sample Dump Standard (.sds: samplers' sounds sent over MIDI, as
# sample librarians save them): a dump header (F0 7E ch 01: sample number,
# bit depth, sample period in ns, length, loop points), then data packets
# of 120 bytes (F0 7E ch 02 n ... checksum F7), each sample as 7-bit
# bytes, offset binary, most significant bits first. 16-bit, 22.05 kHz.
# The last packet is filled out with silence (40 00 00: 0x8000, the middle
# of offset binary), as samplers send it: zero bytes there are -32768, a
# click at full scale (the check's peak for this clip catches one).
SDS_SILENCE = bytes([0x40, 0x00, 0x00])


def sds_file(seconds, rate=22050):
    pcm = _tone(rate, seconds)

    def three(v):
        return bytes([v & 0x7F, (v >> 7) & 0x7F, (v >> 14) & 0x7F])

    period = 1000000000 // rate
    head = b"\xf0\x7e\x00\x01" + bytes([0, 0, 16]) + three(period) + three(len(pcm)) + three(0) + three(len(pcm) - 1) + b"\x7f\xf7"
    raw = bytearray()
    for v in pcm:
        u = (v + 0x8000) << 5                     # 16 bits, left-justified in three 7-bit bytes
        raw += bytes([(u >> 14) & 0x7F, (u >> 7) & 0x7F, u & 0x7F])
    out, n = bytearray(head), 0
    for at in range(0, len(raw), 120):
        chunk = raw[at:at + 120]
        chunk += SDS_SILENCE * ((120 - len(chunk)) // 3)
        pkt = bytes([0x7E, 0, 2, n & 0x7F]) + chunk
        ck = 0
        for b in pkt:
            ck ^= b
        out += b"\xf0" + pkt + bytes([ck & 0x7F]) + b"\xf7"
        n += 1
    return bytes(out)


# Astronomy cameras' video (.ser: SharpCap, FireCapture, Lucam Recorder):
# a 178-byte header ("LUCAM-RECORDER", colour id 100 = RGB, little-endian,
# width, height, bits per plane, frame count, observer, instrument,
# telescope, two dates), then the frames as raw pixels. No sound; 25 frames
# a second, FFmpeg's default for a file with no time stamps.
def wrap_ser(out, tmp, w=160, h=120):
    with open(tmp, "rb") as f:
        rgb = f.read()
    frames = len(rgb) // (w * h * 3)
    head = (b"LUCAM-RECORDER" + struct.pack("<IIIIIII", 0, 100, 0, w, h, 8, frames)
            + b"Video Player".ljust(40, b"\0") + b"offered type test".ljust(40, b"\0") + b"".ljust(40, b"\0")
            + struct.pack("<QQ", 0, 0))
    with open(out, "wb") as f:
        f.write(head + rgb[:frames * w * h * 3])


# MythTV recordings (.nuv, NuppelVideo as MythTV wrote it, 2002-2010): a
# 72-byte header ("MythTVVideo", size, aspect, frame rate as doubles, packet
# counts), then 12-byte frame headers (kind, compression, key frame, time in
# ms, length): "D"/"R" the video's codec data, "X" MythTV's extended data
# (video fourcc DIVX, audio LAME at 44.1 kHz), then "V" video frames and
# "A" sound frames in time order. MPEG-4 Part 2 and MP3, as MythTV's own
# encoders recorded them.
def _nuv_frame(kind, comp, key, ms, payload):
    return bytes([ord(kind), ord(comp), 0 if key else 1, 0]) + struct.pack("<iI", ms, len(payload)) + payload


def wrap_nuv(out, tmp, fps=25, w=320, h=180):
    """{tmp}: FFmpeg's raw MPEG-4 Part 2; {out}: its MP3, replaced by the .nuv."""
    with open(tmp, "rb") as f:
        m4v = f.read()
    with open(out, "rb") as f:
        mp3 = f.read()
    vops = [i for i in range(len(m4v) - 3) if m4v[i:i + 4] == b"\0\0\1\xb6"]
    if not vops:
        raise ValueError("FFmpeg wrote no MPEG-4 frames")
    config = m4v[:vops[0]]
    frames = [m4v[a:b] for a, b in zip(vops, vops[1:] + [len(m4v)])]
    head = (b"MythTVVideo\0" + b"0.07\0" + bytes(3) + struct.pack("<iiii", w, h, w, h) + b"P" + bytes(3)
            + struct.pack("<dd", 1.0 * w / h, float(fps)) + struct.pack("<iiii", -1, -1, -1, 30))
    ext = struct.pack("<I", 1) + b"DIVX" + b"LAME" + struct.pack("<iii", 44100, 16, 2)
    body = bytearray(_nuv_frame("D", "R", True, 0, config) + _nuv_frame("X", "0", True, 0, ext.ljust(512, b"\0")))
    per = -(-len(mp3) // len(frames))
    for i, frame in enumerate(frames):
        ms = i * 1000 // fps
        key = (frame[4] >> 6) == 0                          # an I-VOP
        body += _nuv_frame("V", "3", key, ms, frame)
        sound = mp3[i * per:(i + 1) * per]
        if sound:
            body += _nuv_frame("A", "3", True, ms, sound)
    with open(out, "wb") as f:
        f.write(head + bytes(body))


# ---- Added 16 December 2026, the ninth group --------------------------------------
# ProTracker 3.6 (.pt36, Amiga, 1993-95): a ProTracker MOD wrapped in IFF
# ("FORM", "MODL"): a VERS chunk ("PT3.61"), INFO (title, counts, volume,
# tempo, flags, the date saved, the play time), CMNT (author, then lines of
# 40 characters) and PTDT, the MOD itself. libopenmpt reads chunk sizes as
# PT3.6 wrote them: header included, and 4 bytes more for the first chunk.
# INFO's flag 0x100 is CIA timing at its tempo: 125 BPM, speed 6, so 25
# rows last TRACKER_SECONDS; D00 ends the song.
PT36_SECONDS = ROWS * 6 * 2.5 / 125


def pt36_file():
    def chunk(cid, data, extra=8):
        return cid + struct.pack(">I", len(data) + extra) + data
    vers = chunk(b"VERS", bytes(4) + b"PT3.61", extra=12)
    # title; samples, orders, patterns; volume 64, tempo 125, CIA timing;
    # saved 16 Dec 2026 12:00:00; play time 0:00:03.000
    info = chunk(b"INFO", b"offered type test".ljust(32, b"\0")
                 + struct.pack(">16H", 31, 1, 1, 64, 125, 0x100, 16, 12, 126, 12, 0, 0, 0, 0, 3, 0))
    cmnt = chunk(b"CMNT", b"video player check".ljust(32, b"\0"))
    body = b"MODL" + vers + info + cmnt + chunk(b"PTDT", _mod(31, b"M.K."))
    return b"FORM" + struct.pack(">I", len(body)) + body


# SoundTracker 2.6 (.st26, MnemoTroN) and Ice Tracker (.ice), Amiga, 1990:
# a MOD's title and 31 sample headers, then an order count and a track
# count and, in place of the order list, 128 patterns of four track
# numbers: each channel plays a track of its own (64 rows of 4-byte MOD
# cells), so one track can serve many patterns. The tag "MTN\0" or "IT10"
# sits at 1464, then the tracks, then the samples. Speed 6, 125 BPM, D00
# on channel 2: TRACKER_SECONDS.
ICE_SECONDS = ROWS * 6 * 2.5 / 125


def ice_file(magic):
    head = b"offered type test".ljust(20, b"\0")
    words = len(SINE8) // 2
    head += struct.pack(">22sHBBHH", b"sine".ljust(22, b"\0"), words, 0, 64, 0, words)
    head += struct.pack(">22sHBBHH", b"", 0, 0, 0, 0, 1) * 30
    head += bytes([1, 3]) + bytes([0, 1, 2, 2]) + bytes(4 * 127)   # 1 pattern: tracks 0, 1 and the empty 2 twice
    notes, brk = bytearray(), bytearray()
    for row in range(64):
        cell = bytearray(4)
        if row < ROWS and row % 8 == 0:
            period = PERIODS[row // 8]
            cell[:] = bytes([period >> 8, period & 0xFF, 1 << 4, 0])
        notes += cell
        brk += bytes([0, 0, 0x0D, 0]) if row == ROWS - 1 else bytes(4)
    return head + magic + bytes(notes) + bytes(brk) + bytes(256) + SINE8


# DSIK's RIFF module (.dsm: Digital Sound Interface Kit, DOS games such as
# Epic MegaGames' and Apogee's, 1994-96): a RIFF "DSMF" file of chunks, SONG
# first (title, version, flags, counts, volumes, speed 6, 125 BPM, each
# channel's panning, 128 orders), then INST (a sample's header and its
# 8-bit signed sound) and PATT (packed rows: a byte saying which channel and
# what follows, 0 ending a row). Every channel in the middle; D00 on channel
# 2 ends the song after 25 rows: TRACKER_SECONDS.
DSM_SECONDS = ROWS * 6 * 2.5 / 125


def dsm_file():
    def chunk(cid, data):
        return cid + struct.pack("<I", len(data)) + data
    song = (b"offered type test".ljust(28, b"\0") + struct.pack("<HHHHHHHH", 0x0100, 0, 0, 0, 1, 1, 1, 4)
            + bytes([64, 0x80 | 64, 6, 125]) + bytes([0x40] * 16) + bytes([0]) + bytes([0xFF] * 127))
    pat = bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            pat += bytes([0x80 | 0x40 | 0, 49 + NOTES[row // 8], 1])     # channel 1: note, instrument 1
        if row == ROWS - 1:
            pat += bytes([0x10 | 1, 0x0D, 0])                           # channel 2: D00
        pat += b"\0"
    # sample: looped, signed; volume 64; length, loop start and end; 8363 Hz
    smp = (b"SINE.SMP".ljust(13, b"\0") + struct.pack("<HB", 0x03, 64)
           + struct.pack("<IIIII", len(SINE8), 0, len(SINE8), 0, 8363) + b"sine".ljust(28, b"\0"))
    body = (b"DSMF" + chunk(b"SONG", song) + chunk(b"INST", smp + SINE8)
            + chunk(b"PATT", struct.pack("<H", len(pat) + 2) + pat))
    return b"RIFF" + struct.pack("<I", len(body)) + body


# Imago Orpheus (.imf, DOS, 1994-96): a 576-byte header (title, counts,
# speed 6, 125 BPM, master volume, amplification, "IM10", 32 channel
# settings: two on, the rest off), 256 orders, patterns of packed rows
# (as in DSM; notes as octave and semitone in a byte), then each
# instrument ("II10": a note map, three envelopes, fade-out) with its
# samples ("IS10" headers, 8-bit signed). U00 on channel 2: 25 rows,
# TRACKER_SECONDS.
IMF_SECONDS = ROWS * 6 * 2.5 / 125


def imf_file():
    chans = b"".join(bytes(12) + bytes([0, 0, 0x80, 0 if ch < 2 else 2]) for ch in range(32))
    head = (b"offered type test".ljust(32, b"\0") + struct.pack("<HHHH", 1, 1, 1, 0) + bytes(8)
            + bytes([6, 125, 64, 48]) + bytes(8) + b"IM10" + chans)
    orders = bytes([0]) + bytes([0xFF] * 255)
    pat = bytearray()
    for row in range(ROWS):
        if row % 8 == 0:
            pat += bytes([0x20 | 0, 0x40 | NOTES[row // 8], 1])         # channel 1: C-5.., instrument 1
        if row == ROWS - 1:
            pat += bytes([0x40 | 1, 0x1E, 0])                          # channel 2: U00, pattern break
        pat += b"\0"
    ins = (b"sine".ljust(32, b"\0") + bytes(120) + bytes(8) + bytes(192) + bytes(24)
           + struct.pack("<HH", 0, 1) + b"II10")
    smp = (b"SINE.SMP".ljust(13, b"\0") + bytes(3) + struct.pack("<IIII", len(SINE8), 0, len(SINE8), 8363)
           + bytes([64, 0x80]) + bytes(14) + bytes([0x01]) + bytes(5) + struct.pack("<HI", 0, 0) + b"IS10")
    return head + orders + struct.pack("<HH", len(pat) + 4, ROWS) + bytes(pat) + ins + smp + SINE8


# WSD (.wsd: the 1-bit Audio Consortium's DSD files, Japanese hi-res shops
# and Korg's recorders): a 2048-byte big-endian header ("1bit", version
# 1.1, where the text and the sound start, the play time, 2.8224 MHz,
# channels, which speakers) with its text fields (title, composer and the
# rest, space-filled) at 0x80, then DSD64 bytes, most significant bit
# first, the channels interleaved byte by byte. g: generate_clips.
def wsd_file(g, seconds, channels=2):
    ch = g.pack_bits(g.dsd_bits(seconds), lsb_first=False)
    h = bytearray(b" " * 0x800)
    h[0:0x80] = bytes(0x80)
    h[0:4] = b"1bit"
    h[8] = 0x11
    struct.pack_into(">II", h, 20, 0x80, 0x800)
    struct.pack_into(">II", h, 32, int(seconds), g.DSD64)
    h[44] = channels
    struct.pack_into(">I", h, 48, 0x3 if channels == 2 else 0x1)
    h[0x80:0x80 + 17] = b"offered type test"
    return bytes(h) + bytes(b for byte in ch for b in (byte,) * channels)


# Portable Voice Format (.pvf: mgetty's vgetty voice modems' answering
# machine, its pvftools): "PVF1", a line of channels, rate and bits, then
# big-endian signed samples. 8 kHz mono 16-bit, as a voice message.
def pvf_file(seconds, rate=8000):
    return b"PVF1\n1 %d 16\n" % rate + b"".join(struct.pack(">h", x) for x in _tone(rate, seconds))


# Radical Entertainment's game sound (.rsd: The Simpsons Hit & Run,
# Scarface, Prototype): "RSD" and a version digit, a codec tag, channels,
# bits, rate, then the sound at 0x800. Version 4 "VAG " is PlayStation
# ADPCM, the channels' 16-byte frames in turn, as the PS2 games hold it;
# version 4 "PCM " is 16-bit little-endian PCM.
def rsd_file(codec, seconds, rate=22050, tones=STEREO_TONES):
    if codec == b"VAG ":
        chans = [psx_adpcm(_tone(rate, seconds, freq, amp)) for freq, amp in tones]
        data = b"".join(c[k:k + 16] for k in range(0, len(chans[0]), 16) for c in chans)
    else:
        chans = [_tone(rate, seconds, freq, amp) for freq, amp in tones]
        data = b"".join(struct.pack("<h", c[i]) for i in range(len(chans[0])) for c in chans)
    head = b"RSD4" + codec + struct.pack("<IIII", len(tones), 16, rate, 0)
    return head.ljust(0x800, b"\0") + data


# Quite OK Audio (.qoa, 2023: games, raylib, embedded players): "qoaf" and
# the samples per channel, then frames of up to 5120 samples a channel: a
# header (channels, rate, samples, size), each channel's predictor (4
# history samples, 4 weights), then slices of 20 samples, a 64-bit word per
# channel in turn: a 4-bit scale factor and twenty 3-bit steps. Each sample
# is predicted from the 4 before it, and the weights learn as they go. No
# free tool in Ubuntu writes it: encoded here as the reference encoder does
# (its first weights, a scale factor for each slice picked by the error it
# leaves), against FFmpeg's decoder (qoadec.c), whose table this rounds to.
QOA_STEPS = [0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7, -7]
QOA_DEQUANT = [[int(math.copysign(math.floor(abs(round(math.pow(s + 1, 2.75)) * b) + 0.5), b)) for b in QOA_STEPS]
               for s in range(16)]


def qoa_file(seconds, rate=44100, tones=STEREO_TONES):
    chans = [_tone(rate, seconds, freq, amp) for freq, amp in tones]
    n, nch = len(chans[0]), len(chans)
    out = bytearray(b"qoaf" + struct.pack(">I", n))
    lms = [([0, 0, 0, 0], [0, 0, -(1 << 13), 1 << 14]) for _ in chans]
    last_sf = [0] * nch
    for f0 in range(0, n, 5120):
        flen = min(5120, n - f0)
        slices = -(-flen // 20)
        out += struct.pack(">BBHHH", nch, rate >> 16, rate & 0xFFFF, flen, 8 + 16 * nch + slices * 8 * nch)
        for hist, weights in lms:
            out += struct.pack(">4h4h", *hist, *weights)
        for s0 in range(f0, f0 + flen, 20):
            for c in range(nch):
                x = chans[c][s0:min(s0 + 20, f0 + flen)]
                best = None
                # the scale factors near the last slice's: a tone's level
                # changes slowly, and the error picks among them
                for sf in range(max(0, last_sf[c] - 3), min(15, last_sf[c] + 3) + 1):
                    hist, weights = list(lms[c][0]), list(lms[c][1])
                    err, steps, table = 0, [], QOA_DEQUANT[sf]
                    for v in x:
                        pred = sum(w * h for w, h in zip(weights, hist)) >> 13
                        q = min(range(8), key=lambda k: abs(v - pred - table[k]))
                        y = max(-32768, min(32767, pred + table[q]))
                        err += (v - y) ** 2
                        if best is not None and err >= best[0]:
                            break
                        steps.append(q)
                        delta = table[q] >> 4
                        weights = [w - delta if h < 0 else w + delta for w, h in zip(weights, hist)]
                        hist = hist[1:] + [y]
                    else:
                        best = (err, sf, steps, hist, weights)
                _, sf, steps, hist, weights = best
                lms[c], last_sf[c] = (hist, weights), sf
                word = sf
                for q in steps + [0] * (20 - len(steps)):
                    word = (word << 3) | q
                out += struct.pack(">Q", word)
    return bytes(out)


# ---- Added 16 December 2026, the tenth group ------------------------------------
# OctaMED and MED (.med, Amiga, 1989-95: Teijo Kinnunen's trackers) saved
# songs as "MMD" modules; MMD0 is MED 3's and OctaMED 4's form: 4 channels,
# 3-byte cells. Big-endian, every pointer an absolute file offset: a
# 52-byte header ("MMD0", the file's size, where the song, the block
# pointers, the sample pointers and the expansion data are), the song (63
# 8-byte sample headers: loop start and length in words, MIDI channel and
# preset, volume, transpose; then the block and sequence counts, the
# 256-entry play sequence, tempo, transpose, flags, flags2, ticks a line,
# 16 track volumes, master volume, sample count), the block pointers, each
# block (tracks, lines less one, then 3-byte cells: note, instrument and
# command, parameter), the sample pointers, each sample's header (length,
# type 0: 8-bit) and data, and the expansion data, which holds the song's
# name. Not in BPM mode, a tempo of 33 is 33 / 0.264 = 125 BPM and 6 ticks
# a line the speed; the one block is 25 lines long and the only entry in
# the sequence, so the song ends after it: TRACKER_SECONDS.
MED_TEMPO = 33
MED_SECONDS = ROWS * 6 * 2.5 / (MED_TEMPO / 0.264)


def med_file():
    def align(buf):
        while len(buf) % 4:
            buf.append(0)
        return len(buf)
    f = bytearray(52)                                    # the header, filled in last
    song_at = len(f)
    f += struct.pack(">HHBBBb", 0, len(SINE8) // 2, 0, 0, 64, 0)
    f += bytes(8) * 62
    f += struct.pack(">HH", 1, 1) + bytes(256)
    f += struct.pack(">HbBBB", MED_TEMPO, 0, 0, 0, 6)
    f += bytes([64] * 16) + bytes([64, 1])
    block_arr_at = len(f)
    f += bytes(4)
    block_at = len(f)
    f += bytes([4, ROWS - 1])
    for row in range(ROWS):
        for ch in range(4):
            if ch == 0 and row % 8 == 0:
                f += bytes([13 + NOTES[row // 8], 0x10, 0])
            else:
                f += bytes(3)
    smp_arr_at = align(f)
    f += bytes(4)
    instr_at = align(f)
    f += struct.pack(">Ih", len(SINE8), 0) + SINE8
    exp_at = align(f)
    f += bytes(80)
    name = b"offered type test\0"
    name_at = len(f)
    f += name
    struct.pack_into(">II", f, exp_at + 44, name_at, len(name))
    struct.pack_into(">I", f, block_arr_at, block_at)
    struct.pack_into(">I", f, smp_arr_at, instr_at)
    struct.pack_into(">4sIIHHIB3xIIII11xB", f, 0, b"MMD0", len(f), song_at, 0, 0, block_arr_at, 0, smp_arr_at, 0, exp_at, 0, 0)
    return bytes(f)


# Epic MegaGames' MASI (.psm, DOS, 1993-96): the newer PSM of Epic Pinball,
# Jazz Jackrabbit, One Must Fall 2097 and Extreme Pinball: "PSM ", a size,
# "FILE", then chunks (an ID, a little-endian length): SDFT ("MAINSONG"),
# TITL, SONG (its name, compression 1, the channel count, then OPLH, a
# small play list: 01 and a pattern's ID plays it, 07 sets the speed, 08
# the tempo, 00 ends it), a DSMP per sample (a 96-byte header, then 8-bit
# sound coded as differences) and a PBOD per pattern (its length again,
# its ID, the row count, then each row's size and events: flags, channel,
# note as octave and semitone, instrument). A pattern can be any length
# and the play list holds the one, so 25 rows at speed 6 and 125 BPM last
# TRACKER_SECONDS and the song ends.
PSM_SECONDS = ROWS * 6 * 2.5 / 125


def psm_file(channels=4):
    def chunk(cid, data):
        return cid + struct.pack("<I", len(data)) + data
    rows = bytearray()
    for row in range(ROWS):
        event = b""
        if row % 8 == 0:
            event = bytes([0x80 | 0x40, 0, 0x40 | NOTES[row // 8], 0])
        rows += struct.pack("<H", 2 + len(event)) + event
    body = b"P0  " + struct.pack("<H", ROWS) + bytes(rows)
    pattern = struct.pack("<I", 4 + len(body)) + body
    playlist = struct.pack("<H", 3) + b"\x01P0  " + bytes([0x07, 6, 0x08, 125, 0x00])
    song = b"MAINSONG " + bytes([1, channels]) + chunk(b"OPLH", playlist)
    smp = struct.pack("<B8s4s33s6sHIIIBBBII19s", 0x80, b"SINE", b"INS0", b"sine", b"\0\0\0\0\0\xff",
                      0, len(SINE8), 0, len(SINE8) - 1, 0, 0, 127, 0, 8363, b"")
    body = (chunk(b"SDFT", b"MAINSONG") + chunk(b"TITL", b"offered type test")
            + chunk(b"SONG", song) + chunk(b"DSMP", smp + _delta(SINE8)) + chunk(b"PBOD", pattern))
    return b"PSM " + struct.pack("<I", len(body)) + b"FILE" + body


# Jazz Jackrabbit 2's music (.j2b, 1998): a Galaxy Sound System module
# (RIFF "AMFF", the older kind) compressed with zlib behind a 24-byte
# "MUSE" header: a magic number (DE AD BA BE for AMFF), the file's size,
# the CRC-32 of the compressed bytes, their length and the module's;
# libopenmpt checks them all. The module: "RIFF", "AMFF", then chunks with
# no padding: MAIN (title, flags, channels, speed, tempo, two period limits,
# global volume, each channel's panning), ORDR (the order count less one,
# the orders), PATT (the pattern's number, its length, rows less one, then
# events: channel | 0x40, instrument, note; 0 ends a row) and INST (a
# 225-byte instrument header, then the sample's 64-byte "SAMP" header and
# its signed 8-bit sound). The one pattern is 25 rows and the only order:
# at speed 6 and 125 BPM, TRACKER_SECONDS, then the song ends.
J2B_SECONDS = ROWS * 6 * 2.5 / 125


def j2b_file(channels=4):
    def chunk(cid, data):
        return cid + struct.pack("<I", len(data)) + data
    main = (b"offered type test".ljust(64, b"\0")
            + struct.pack("<BBBBHHB", 0, channels, 6, 125, 113 * 16, 856 * 16, 128)
            + bytes([32] * channels))
    pat = bytearray([ROWS - 1])
    for row in range(ROWS):
        if row % 8 == 0:
            pat += bytes([0x40 | 0, 1, 61 + NOTES[row // 8]])
        pat += b"\0"
    ins = struct.pack("<BB28sB120sBHHH65sH", 0, 0, b"sine", 1, bytes(120), 0, 0, 0, 0, bytes(65), 0)
    smp = struct.pack("<4sI28sBBHIIIIII", b"SAMP", 64 + len(SINE8), b"sine", 32, 64, 0x80 | 0x08,
                      len(SINE8), 0, len(SINE8), 8363, 0, 0)
    riff = (b"AMFF" + chunk(b"MAIN", main) + chunk(b"ORDR", bytes([0, 0]))
            + chunk(b"PATT", bytes([0]) + struct.pack("<I", len(pat)) + bytes(pat))
            + chunk(b"INST", ins + smp + SINE8))
    module = b"RIFF" + struct.pack("<I", len(riff)) + riff
    packed = zlib.compress(module, 9)
    return (b"MUSE" + struct.pack("<IIIII", 0xBEBAADDE, 24 + len(packed),
                                  zlib.crc32(packed) & 0xFFFFFFFF, len(packed), len(module)) + packed)


# X-Tracker (.dmf, DOS, 1995-96: D-Lusion's "Delusion Digital Music
# Format"): a 66-byte header ("DDMF", format version 8, "XTRACKER", title,
# composer, the day made), then chunks of a name and a 32-bit length: SEQU
# (the loop's first and last order, then 16-bit orders), PATT (the pattern
# and track counts, then each pattern's tracks, rows a beat in the high
# nibble, rows, data size and packed rows: a global track's byte, effect
# and data, then a byte per track saying what follows: 0x40 an instrument,
# 0x20 a note, 37 = C-3), SMPI (each sample's name, length, loop, C-3 rate,
# volume, flags, library name), SMPD (each sample's length and its signed
# 8-bit sound, here not compressed) and "ENDE". The global effect 2 on the
# first row sets 125 beats a minute at 4 rows a beat: 0.12 s a row, so the
# one 25-row pattern, the only order, lasts 3 s and the song ends.
DMF_SECONDS = ROWS * 60 / (125 * 4)


def dmf_file():
    pat = bytearray()
    for row in range(ROWS):
        pat += bytes([0x02, 125]) if row == 0 else b"\0"
        if row % 8 == 0:
            pat += bytes([0x40 | 0x20, 1, 37 + NOTES[row // 8]])
        else:
            pat += b"\0"
    def chunk(cid, data):
        return cid + struct.pack("<I", len(data)) + data
    head = (b"DDMF" + bytes([8]) + b"XTRACKER" + b"offered type test".ljust(30, b" ")
            + b"video player check".ljust(20, b" ") + bytes([16, 12, 126]))
    smp = (bytes([1, 4]) + b"sine"
           + struct.pack("<IIIHBB", len(SINE8), 0, len(SINE8), 8363, 255, 0x01)
           + b" " * 8 + bytes(6))
    return (head
            + chunk(b"SEQU", struct.pack("<HHH", 0, 0, 0))
            + chunk(b"PATT", struct.pack("<HB", 1, 1)
                    + struct.pack("<BBHI", 1, 0x40, ROWS, len(pat)) + bytes(pat))
            + chunk(b"SMPI", smp)
            + chunk(b"SMPD", struct.pack("<I", len(SINE8)) + SINE8)
            + b"ENDE")


# MadTracker 2 (.mt2, Windows, 1998-2002): a 126-byte header ("MT20", a
# user ID, version 2.03, the tracker's name, the title, the order count,
# restart, pattern and channel counts, samples a tick, ticks a line, lines a
# beat, flags, instrument and sample counts), 256 orders, the drums' and
# extra data's sizes (none), each pattern (rows, size, then 7-byte cells:
# note, 49 = C-4, instrument, volume, panning, effect and its two bytes),
# always 255 instrument and 256 sample slots (a 32-byte name and a size;
# empty slots are only that), each instrument's sample groups, then the
# samples, 8-bit sound coded as differences. 882 samples a tick at 44.1 kHz
# and 6 ticks a line is 0.12 s a line, so 25 rows are 3 s; D00 on channel 2
# ends the song.
MT2_SECONDS = ROWS * 6 * 882 / 44100


def mt2_file():
    channels = 2
    pat = bytearray()
    for row in range(ROWS):
        for ch in range(channels):
            if ch == 0 and row % 8 == 0:
                pat += bytes([49 + NOTES[row // 8], 1, 0, 0, 0, 0, 0])
            elif ch == 1 and row == ROWS - 1:
                pat += bytes([0, 0, 0, 0, 0x00, 0x00, 0x0D])
            else:
                pat += bytes(7)
    head = (b"MT20" + struct.pack("<IH", 0, 0x0203) + b"MadTracker 2.0".ljust(32, b"\0")
            + b"offered type test".ljust(64, b"\0")
            + struct.pack("<HHHHHBBIHH", 1, 0, 1, channels, 882, 6, 4, 0, 1, 1))
    assert len(head) == 126, len(head)
    body = bytes(256)
    body += struct.pack("<HI", 0, 0)
    body += struct.pack("<HI", ROWS, len(pat)) + bytes(pat)
    ins = (struct.pack("<H", 1) + bytes(96) + bytes(4) + struct.pack("<HH", 0, 0)
           + struct.pack("<HI", 0, 0))
    body += b"sine".ljust(32, b"\0") + struct.pack("<I", len(ins) - 4) + ins
    body += (bytes(32) + struct.pack("<I", 0)) * 254
    smp = struct.pack("<IIBBBBIIHbbh", len(SINE8), 8363, 1, 1, 0, 1, 0, len(SINE8), 0x8000, 0, 49, 0)
    body += b"sine".ljust(32, b"\0") + struct.pack("<I", len(smp)) + smp
    body += (bytes(32) + struct.pack("<I", 0)) * 255
    body += bytes([0, 128, 0]) + bytes(5)
    return head + body + _delta(SINE8)


# DigiTrakker (.mdl, DOS, 1994-95): "DMDL", a version byte (0x11:
# Digitrakker 3), then chunks of a 2-byte ID and a 32-bit length: IN (title,
# composer, order count, restart, global volume, speed, tempo, 32 channel
# settings, 0x80 off, the order list, the channels' names), PA (each
# pattern's channel count, last row and name, then a track per channel), TR
# (the tracks: a length, then packed rows: low bits 3 a cell follows, the
# bits above saying what; low bits 0 that many empty rows less one), IS (the
# sample headers: number, name, file name, C-4 rate, length, loop start and
# length, volume, flags: pack type 0, plain signed sound) and SA (the sound).
# With no instrument chunk a cell's instrument is the sample. The one
# pattern is 25 rows: speed 6, 125 BPM, TRACKER_SECONDS.
MDL_SECONDS = ROWS * 6 * 2.5 / 125


def mdl_file():
    def chunk(cid, data):
        return cid + struct.pack("<I", len(data)) + data
    track = bytearray()
    for i, note in enumerate(NOTES):
        if i:
            track += bytes([(7 - 1) << 2])
        track += bytes([(0x01 | 0x02) << 2 | 3, 49 + note, 1])
    info = (b"offered type test".ljust(32, b" ") + b"video player check".ljust(20, b" ")
            + struct.pack("<HHBBB", 1, 0, 255, 6, 125)
            + bytes([64] + [0x80] * 31)
            + bytes([0])
            + b"sine".ljust(8, b" "))
    pats = bytes([1, 1, ROWS - 1]) + bytes(b" " * 16) + struct.pack("<H", 1)
    smp = (bytes([1, 1]) + b"sine".ljust(32, b" ") + b"sine.smp"
           + struct.pack("<IIIIBB", 8363, len(SINE8), 0, len(SINE8), 255, 0))
    return (b"DMDL" + bytes([0x11])
            + chunk(b"IN", info)
            + chunk(b"PA", pats)
            + chunk(b"TR", struct.pack("<HH", 1, len(track)) + bytes(track))
            + chunk(b"IS", smp)
            + chunk(b"SA", SINE8))


# Velvet Studio (.ams, DOS, 1996-98: Velvet Development's AMS, the one most
# .ams files are; Extreme's Tracker wrote an older AMS that libopenmpt also
# reads): "AMShdr" 0x1A, the song's name led by its length, version 2.02,
# instrument, pattern and order counts, tempo (8.8 fixed point), speed, three
# editor bytes, flags; then each instrument (name, sample count, a sample
# for each of 120 notes, volume, pan and vibrato envelopes, flags, and each
# sample's name and 20-byte header: length, loop start and end, rate, pan
# and finetune, C-4 rate, transpose, volume 0-127, flags: 0x08 looped, plain
# signed 8-bit), the composer, 32 channel names, the description (none),
# the order list, and patterns of any length (rows less one, a byte
# libopenmpt skips, a name, then events: a byte of channel and flags, 0x80
# the row's last, the note, 50 = C-4, and the instrument; 0xFF an empty
# row). The one pattern is 25 rows: speed 6, 125 BPM, TRACKER_SECONDS.
AMS_SECONDS = ROWS * 6 * 2.5 / 125


def ams_file():
    def name(s):
        return bytes([len(s)]) + s
    pat = bytearray([ROWS - 1, 31]) + name(b"")
    for row in range(ROWS):
        if row % 8 == 0:
            pat += bytes([0x80 | 0, 50 + NOTES[row // 8], 1])
        else:
            pat += b"\xff"
    head = (b"AMShdr\x1a" + name(b"offered type test")
            + struct.pack("<BBBHH", 2, 2, 1, 1, 1)
            + struct.pack("<HB", 125 << 8, 6) + bytes(3) + struct.pack("<H", 0))
    ins = (name(b"sine") + bytes([1]) + bytes(120)
           + bytes(5) * 3
           + struct.pack("<BHH", 0, 0, 0)
           + name(b"sine")
           + struct.pack("<IIIHBHbBB", len(SINE8), 0, len(SINE8), 8363, 0, 8363, 0, 127, 0x08))
    return (head + ins + name(b"") + name(b"") * 32
            + struct.pack("<IIBBB", 11, 0, 1, 0, 1)
            + struct.pack("<H", 0)
            + struct.pack("<I", len(pat)) + bytes(pat) + SINE8)


# SoundFX (.sfx, Amiga, 1988-89): a Soundtracker relative with its sample
# table up front: 15 sample lengths in bytes, "SONG" at byte 60, the tempo
# as a CIA timer count and 14 spare bytes, 15 sample headers (name, length
# in words, finetune, volume, loop start in bytes, loop length in words),
# the song length, a restart byte and 128 orders, then 64-row patterns of
# MOD cells (FF FC in a cell: a pattern break) and the samples. The speed
# is always 6; libopenmpt plays the count as 14565 * 122 / count BPM, so
# 14216 is 124.995 BPM, and counting each tick in whole samples (960 at
# 48 kHz) it plays 25 rows in exactly 3 s. FF FC on channel 2 after row 24
# breaks to no further order: the song ends.
SFX_TEMPO = 14216
SFX_SECONDS = TRACKER_SECONDS


def sfx_file():
    words = len(SINE8) // 2
    lengths = struct.pack(">15I", len(SINE8), *([0] * 14))
    head = b"SONG" + struct.pack(">H", SFX_TEMPO) + bytes(14)
    smp = struct.pack(">22sHBBHH", b"sine".ljust(22, b"\0"), words, 0, 64, 0, words)
    empty = struct.pack(">22sHBBHH", b"", 0, 0, 0, 0, 0)
    orders = bytes([1, 0]) + bytes(128)
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                period = PERIODS[row // 8]
                pattern += bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            elif ch == 1 and row == ROWS - 1:
                pattern += b"\xff\xfc\x00\x00"
            else:
                pattern += bytes(4)
    return lengths + head + smp + empty * 14 + orders + bytes(pattern) + SINE8


# Soundtracker Pro II (.stp, Amiga, 1990): "STP3" and a 204-byte header (the
# format version, 0 here, the song length, the patterns' length, 25 rows,
# 128 orders, speed, a speed fraction, the tempo as a CIA timer count, 50
# MIDI bytes, the sample count and the size of each sample's record), then
# each sample (its number, then path, flags, name, length, volume, loop
# start and length in bytes), the pattern count, the patterns (4 channels of
# 4-byte cells: sample, note, effect, parameter) and the signed 8-bit
# samples. libopenmpt plays a count of 3546 as 125 BPM, speed 6: the one
# 25-row pattern lasts TRACKER_SECONDS, then the song ends.
STP_TIMER = 3546
STP_SECONDS = ROWS * 6 * 2.5 / (125 * 3546 / STP_TIMER)


def stp_file():
    head = (b"STP3" + struct.pack(">HBB", 0, 1, ROWS) + bytes(128)
            + struct.pack(">HHHHIH", 6, 0, STP_TIMER, 0, 0, 50) + bytes(50)
            + struct.pack(">HH", 1, 82))
    assert len(head) == 204, len(head)
    smp = (struct.pack(">H", 1) + b"sine.smp".ljust(31, b"\0") + bytes([0]) + b"sine".ljust(30, b"\0")
           + struct.pack(">IBBIIHHBB", len(SINE8), 64, 0, 0, len(SINE8), 0, 0, 0, 0))
    pattern = bytearray()
    for row in range(ROWS):
        for ch in range(4):
            if ch == 0 and row % 8 == 0:
                pattern += bytes([1, 24 + NOTES[row // 8], 0, 0])
            else:
                pattern += bytes(4)
    return head + smp + struct.pack(">H", 1) + bytes(pattern) + SINE8


# Digital Tracker (.dtm, Atari Falcon, 1993-95): "D.T.", the header's size,
# type 0 (a module), stereo mode, bit depth, speed, tempo, a sample rate and
# the title, then IFF chunks: S.Q. (song length, restart, the order list),
# PATT (channels, patterns stored, pattern format 0: ProTracker's cells),
# INST (50-byte sample headers: length, finetune, volume, loop, name, bit
# depth, rate), a DAPT per pattern (FF FF FF FF, its number and row count,
# then MOD cells row by row) and a DAIT per sample (its number, then signed
# samples). A pattern can be any length, so the one pattern is 25 rows:
# speed 6, 125 BPM, TRACKER_SECONDS.
DTM_SECONDS = ROWS * 6 * 2.5 / 125


def dtm_file(channels=4):
    def chunk(cid, data):
        return cid + struct.pack(">I", len(data)) + data
    title = b"offered type test".ljust(18, b"\0")
    head = b"D.T." + struct.pack(">IHBBHHHI", 14 + len(title), 0, 0, 8, 0, 6, 125, 8363) + title
    pattern = bytearray()
    for row in range(ROWS):
        for ch in range(channels):
            if ch == 0 and row % 8 == 0:
                period = PERIODS[row // 8]
                pattern += bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            else:
                pattern += bytes(4)
    smp = struct.pack(">IIBBII22sBBHHI", 0x204, len(SINE8), 0, 64, 0, len(SINE8),
                      b"sine".ljust(22, b"\0"), 0, 8, 0, 0, 8363)
    return (head
            + chunk(b"S.Q.", struct.pack(">HH", 1, 0) + bytes(4) + bytes(128))
            + chunk(b"PATT", struct.pack(">HHI", channels, 1, 0))
            + chunk(b"INST", struct.pack(">H", 1) + smp)
            + chunk(b"DAPT", b"\xff\xff\xff\xff" + struct.pack(">HH", 0, ROWS) + bytes(pattern))
            + chunk(b"DAIT", struct.pack(">H", 0) + SINE8))


# Disorder Tracker 2 (.plm, DOS, 1995-96): "PLM" 0x1A and a 96-byte header
# (its size, version 0x10, title, channels, maximum volume, amplification,
# tempo, speed, 32 pannings, sample, pattern and order counts), then the
# order items (start row, first channel, pattern), the patterns' and
# samples' offsets in the file. A PLM song is one long track on which order
# items place patterns; each pattern has a 32-byte header (size, rows,
# channels, colour, name) and rows of 5-byte cells (note as octave and
# semitone, sample, volume, FF none, effect, parameter); a sample is "PLS"
# 0x1A, a 71-byte header and unsigned 8-bit sound. libopenmpt ends the song
# after the last row of the last order item, row 24, and channel 2's jump
# to an order that isn't there ends it too: speed 6, 125 BPM, TRACKER_SECONDS.
PLM_SECONDS = ROWS * 6 * 2.5 / 125


def plm_file(channels=4):
    cells = bytearray()
    for row in range(ROWS):
        for ch in range(channels):
            if ch == 0 and row % 8 == 0:
                cells += bytes([0x40 | NOTES[row // 8], 1, 0xFF, 0, 0])
            elif ch == 1 and row == ROWS - 1:
                cells += bytes([0, 0, 0xFF, 0x0B, 1])
            else:
                cells += bytes([0, 0, 0xFF, 0, 0])
    pattern = struct.pack("<IBBB", 32 + len(cells), ROWS, channels, 0) + bytes(25) + bytes(cells)
    pattern_at = 96 + 4 * 3
    sample_at = pattern_at + len(pattern)
    head = (b"PLM\x1a" + bytes([96, 0x10]) + b"offered type test".ljust(48, b"\0")
            + bytes([channels, 0, 0x40, 0x40, 125, 6])
            + bytes([3, 12, 12, 3][:channels] + [0] * (32 - channels))
            + bytes([1, 1]) + struct.pack("<H", 1))
    assert len(head) == 96, len(head)
    index = struct.pack("<HBB", 0, 0, 0) + struct.pack("<II", pattern_at, sample_at)
    smp = (b"PLS\x1a" + bytes([71, 0x10]) + b"sine".ljust(32, b"\0") + b"SINE.SMP".ljust(12, b"\0")
           + bytes([0xFF, 64, 0]) + struct.pack("<H", 8363) + bytes(4)
           + struct.pack("<III", 0, len(SINE8), len(SINE8)))
    return head + index + pattern + smp + bytes((b + 128) & 0xFF for b in SINE8)


# ---- more trackers, eleventh group: Real Tracker 2 (.rtm), DSMI's AMF (.amf),
# Future Composer (.fc .fc13 .fc14 .smod: Amiga) and Symphonie (.symmod:
# Amiga), each written from libopenmpt's loader (Load_rtm.cpp, Load_amf.cpp,
# Load_fc.cpp, Load_symmod.cpp). The same tune as the others: C D E F on rows
# 0, 8, 16, 24 of 25 at speed 6, 125 BPM (3 s), one order, so it ends there.
# Future Composer has no instruments of its own, only scripts: one sets the
# waveform (the file's sample 1), the other the volume. Symphonie plays its
# sample at full scale, so at half volume here, the same in both channels
# (it pans the first left and the second right).
def _rtm_object(tag, size, name=b""):
    return tag + b"\x20" + name.ljust(32, b"\0") + b"\x1a" + struct.pack("<HH", 0x0112, size)

def rtm_file():
    song = struct.pack("<20s32sHBBHHBB32bI32s", b"offered type test", b"", 0, 1, 1, 1, 1, 6, 125,
                       *([0] * 32), 2, b"")
    rows = bytearray()
    for row in range(ROWS):
        if row % 8 == 0:
            rows += bytes([0x02 | 0x04, 48 + NOTES[row // 8], 1])
        rows += b"\0"
    pattern = _rtm_object(b"RTND", 9) + struct.pack("<HBHI", 1, 1, ROWS, len(rows)) + bytes(rows)
    ins = (_rtm_object(b"RTIN", 341, b"sine") + bytes([1]) + struct.pack("<H", 0) + bytes(120)
           + bytes(102) + bytes(102) + bytes(4) + struct.pack("<H", 0) + bytes(8))
    smp = (_rtm_object(b"RTSM", 26, b"sine")
           + struct.pack("<HBBIB3sIIIBb", 0, 64, 64, len(SINE8), 1, b"", 0, len(SINE8), 8363, 48, 0) + SINE8)
    return _rtm_object(b"RTMM", 130, b"offered type test") + song + struct.pack("<H", 0) + pattern + ins + smp

def amf_file():
    events = b""
    for row in range(0, ROWS, 8):
        events += bytes([row, 0x80, 0x00, row, 0x3C + NOTES[row // 8], 0x40])
    track = struct.pack("<HB", len(events) // 3, 0) + events
    head = (b"AMF\x0e" + b"offered type test".ljust(32, b"\0") + struct.pack("<BBHB", 1, 1, 1, 1)
            + bytes(32) + bytes([125, 6]) + struct.pack("<HH", ROWS, 1)
            + struct.pack("<B32s13sIIHBII", 1, b"sine", b"SINE.SMP", 1, len(SINE8), 8363, 64, 0, len(SINE8))
            + struct.pack("<H", 1))
    return head + track + bytes((b + 128) & 0xFF for b in SINE8)

def fc_file(fc14=False):
    """Future Composer 1.3 ("SMOD") or 1.4 ("FC14": a table of 80 waveform
    lengths after the header, all 0 here, each sample 2 bytes longer)."""
    pattern = bytearray(64)
    for row in range(0, ROWS, 8):
        pattern[2 * row] = 0x18 + NOTES[row // 8]
    pattern[2 * ROWS] = 0x49                      # the pattern ends: rows 0-24 play
    seq_at = 180 if fc14 else 100
    sample = SINE8 + (bytes(2) if fc14 else b"")
    at = seq_at + 13
    offsets = [13, at, 128, at + 128, 64, at + 192, 64, at + 256]
    offsets.append(at + 256 + len(sample) if fc14 else len(sample))   # the waveforms, or the samples' size
    head = struct.pack(">4s9I", b"FC14" if fc14 else b"SMOD", *offsets)
    head += struct.pack(">3H", len(SINE8) // 2, 0, len(SINE8) // 2) + bytes(54) + (bytes(80) if fc14 else b"")
    seq = bytes([0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 6])
    freq = bytes([0xE2, 0, 0, 0xE1]).ljust(64, b"\0")
    vol = bytes([1, 0, 0, 0, 0, 0x40, 0xE1]).ljust(64, b"\0")
    return head + seq + bytes(pattern) + bytes(64) + freq + vol + sample


def symmod_file():
    ins = bytearray(256)
    ins[0:4] = b"sine"
    ins[128] = 4                                   # looped
    ins[130] = 100                                 # loop length 100 %
    ins[134] = 50                                  # half: the sample is played at full scale
    ins[140] = 0x10                                # the new loop system
    ins[152:154] = b"\xff\xff"
    events = b""
    for row in range(ROWS):
        cell = bytes([0, 12 + NOTES[row // 8], 100, 0]) if row % 8 == 0 else bytes([0, 0xFF, 0, 0])
        events += cell * 2                         # the same in both channels, left and right
    position = struct.pack(">4xHHHHHHhH12x", 1, 0, 0, 0, ROWS, 6, 0, 0)
    sequence = struct.pack(">HHHhh6x", 0, 1, 0, 0, 0)
    chunk = lambda cid, data: struct.pack(">iI", cid, len(data)) + data
    return (struct.pack(">4sIiI", b"SymM", 1, -1, 2) + struct.pack(">iI", -2, ROWS)
            + chunk(-14, bytes(ins)) + chunk(-11, SINE8) + chunk(-13, events)
            + chunk(-10, position) + chunk(-15, sequence))


# PSP and PS3 games' ATRAC3 in a WAV (.at3, as Sony's at3tool wrote it):
# RIFF WAVE, "fmt " with format 0x0270 and its 14 extra bytes (1, the
# samples per channel, the coding mode twice: 0 for two channels each
# coded alone, 1 for joint stereo, then 1 and 0), a "fact" chunk with the
# sample count, then "data": the same frames as the .msf above, a
# channel's block after the other's. FFmpeg checks the block size against
# the three rates (96, 152 or 192 bytes a channel).
def at3_file(codec, seconds, rate=44100):
    frames = msf_atrac3_file(codec, seconds, rate)[0x40:]
    block = 2 * AT3_FRAME_BYTES[codec]
    samples = 1024 * (len(frames) // block)
    joint = 1 if codec == 4 else 0
    extra = struct.pack("<HIHHHH", 1, samples, joint, joint, 1, 0)
    fmt = struct.pack("<HHIIHHH", 0x0270, 2, rate, block * rate // 1024, block, 0, len(extra)) + extra
    body = (b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"fact" + struct.pack("<III", 8, samples, 0)
            + b"data" + struct.pack("<I", len(frames)) + frames)
    return b"RIFF" + struct.pack("<I", len(body)) + body


# ---- batch 11 (16 December 2026): game video, lossless sound, recorders -------
class _LsbBits:
    """Bits, least significant first: each value's bit 0 goes first, into
    the lowest free bit of the current byte (FFmpeg's little-endian bit
    reader, as Bink and TAK use)."""

    def __init__(self):
        self.out, self.acc, self.n = bytearray(), 0, 0

    def put(self, value, n):
        self.acc |= (value & ((1 << n) - 1)) << self.n
        self.n += n
        while self.n >= 8:
            self.out.append(self.acc & 0xFF)
            self.acc >>= 8
            self.n -= 8

    def bits(self):
        return len(self.out) * 8 + self.n

    def align(self, bits=8):
        """Zero bits up to the next multiple of `bits` from the start."""
        self.put(0, -self.bits() % bits)
        return bytes(self.out)


# Bink video (.bik: RAD Game Tools; countless PC and console games' film
# scenes), version 'i', written byte by byte from FFmpeg's demuxer and
# decoder (libavformat/bink.c, libavcodec/bink.c), as no free tool makes
# Bink. The header: "BIKi", the file's size less 8, the frame count, the
# largest frame, a skipped word, width, height, the frame rate as a
# fraction, the video flags (none: no alpha) and the audio tracks (none,
# as Bink audio's encoder is RAD's alone), then each frame's offset (bit 0:
# a keyframe) and the file's end. Each frame: a skipped word, then the
# planes Y, V, U, each made of 8x8 blocks of one colour (Bink's FILL
# block): the plane starts with its bundles' code trees (all tree 0: a
# value is 4 plain bits), then for each row of blocks the count of block
# types (all FILL, as one run) and of colours (one per block, its high
# then its low four bits), the other bundles empty, and the plane ends on
# a 32-bit boundary. The picture: diagonal stripes of light and dark that
# move one block a frame, under a band of red that grows across the frame
# from left to right, over blue at the top and yellowish green at the
# bottom.
def _bink_plane(w, cols, width):
    bw = len(cols[0])
    aw = (max(width, 8) + 7) & ~7
    bt = ((aw >> 3) + 511).bit_length()
    sub = ((aw >> 4) + 511).bit_length()
    col = (bw * 64 + 511).bit_length()
    pat = ((bw << 3) + 511).bit_length()
    mv = ((aw >> 3) + 511).bit_length()
    run = (bw * 48 + 511).bit_length()
    w.put(0, 92)                         # each bundle's tree: tree 0, plain 4-bit values
    for by, row in enumerate(cols):
        w.put(bw, bt)
        w.put(1, 1)                      # one run: every block of the row
        w.put(6, 4)                      # FILL_BLOCK
        if by == 0:
            w.put(0, sub)                # no sub-block types: this bundle closes
        w.put(bw, col)
        w.put(0, 1)                      # a colour for each block
        for v in row:
            w.put(v >> 4, 4)
            w.put(v & 15, 4)
        if by == 0:
            for n in (pat, mv, mv, mv, mv, run):   # pattern, x and y offsets, DCs, runs: none
                w.put(0, n)
    w.align(32)


def bink_file(w=320, h=180, fps=25, frames=25):
    lbw, lbh = (w + 7) >> 3, (h + 7) >> 3
    cbw, cbh = (w + 15) >> 4, (h + 15) >> 4
    packets = []
    for f in range(frames):
        bits = _LsbBits()
        bits.put(0, 32)
        luma = [[60 + 140 * ((bx + by + f) // 4 % 2) for bx in range(lbw)] for by in range(lbh)]
        red = [[200 if bx < cbw * f // frames + 3 else 110 for bx in range(cbw)] for _ in range(cbh)]
        blue = [[90 if by < cbh // 2 else 180 for _ in range(cbw)] for by in range(cbh)]
        _bink_plane(bits, luma, w)
        _bink_plane(bits, red, w >> 1)
        _bink_plane(bits, blue, w >> 1)
        packets.append(bits.align(32))
    at = 44 + 4 * (frames + 1)
    offsets = []
    for p in packets:
        offsets.append(at)
        at += len(p)
    head = b"BIKi" + struct.pack("<10I", at - 8, frames, max(map(len, packets)), 0, w, h, fps, 1, 0, 0)
    return head + b"".join(struct.pack("<I", o | 1) for o in offsets) + struct.pack("<I", at) + b"".join(packets)


# TAK (.tak: Tom's lossless Audio Kompressor; lossless rips, above all of
# Japanese music), written byte by byte from FFmpeg's demuxer and decoder
# (libavformat/takdec.c, libavcodec/tak.c and takdec.c), as TAK's own
# encoder runs on Windows alone and is closed. "tBaK", a STREAMINFO block
# (codec 2, frames of 4096 samples, the sample count, rate, 16 bits, two
# channels, front left and right) with its CRC-24, the end block, then
# the frames: each a sync word, flags (its last, and with the stream's
# info), its number, the stream info again, a CRC-24 of that header, then
# each channel unpredicted: its first sample, then every other sample as a
# residue in coding mode 31 (17 bits, zigzagged), the channels left
# uncorrelated, and a CRC-24 of the audio. Lossless: FFmpeg decodes it
# back to exactly the samples written (checked with -err_detect crccheck).
_TAK_CRC = []
for _i in range(256):
    _c = _i << 24
    for _ in range(8):
        _c = ((_c << 1) & 0xFFFFFFFF) ^ (0x864CFB00 if _c & 0x80000000 else 0)
    _TAK_CRC.append(int.from_bytes(_c.to_bytes(4, "big"), "little"))


def _tak_crc(data):
    """CRC-24 as FFmpeg checks TAK's (AV_CRC_24_IEEE from 0xCE04B7), big-endian."""
    c = 0xCE04B7
    for b in data:
        c = _TAK_CRC[(c ^ b) & 0xFF] ^ (c >> 8)
    return c.to_bytes(3, "big")


def _tak_streaminfo(w, samples, rate, channels):
    w.put(2, 6)                # codec: mono or stereo
    w.put(0, 4)                # profile
    w.put(4, 4)                # frames of 4096 samples
    w.put(samples, 35)
    w.put(0, 3)                # data type: PCM
    w.put(rate - 6000, 18)
    w.put(16 - 8, 5)
    w.put(channels - 1, 4)
    w.put(1, 1)                # a channel layout follows
    w.put(0, 5)
    w.put(1, 1)
    for ch in range(channels):
        w.put(ch + 1, 6)       # front left, front right


def tak_file(seconds, rate=44100, tones=STEREO_TONES):
    n = int(round(seconds * rate))
    chans = [[int(round(amp * math.sin(2 * math.pi * freq * i / rate))) for i in range(n)] for freq, amp in tones]
    si = _LsbBits()
    _tak_streaminfo(si, n, rate, len(chans))
    si = si.align().ljust(13, b"\0")
    out = bytearray(b"tBaK" + bytes([1, 16, 0, 0]) + si + _tak_crc(si) + bytes(4))
    frame = 4096
    count = -(-n // frame)
    for k in range(count):
        at, size, last = k * frame, min(frame, n - k * frame), k == count - 1
        hw = _LsbBits()
        hw.put(0xA0FF, 16)
        hw.put(2 | (1 if last else 0), 3)
        hw.put(k, 21)
        if last:
            hw.put(size - 1, 14)
            hw.put(0, 2)
        _tak_streaminfo(hw, n, rate, len(chans))
        hw.put(0, 6)
        head = hw.align()
        dw = _LsbBits()
        for ch in chans:
            piece = ch[at:at + size]
            dw.put(0, 1)                     # no sample shift
            dw.put(piece[0] & 0xFFFF, 16)    # the first sample as it is
            dw.put(0, 2)                     # no integration
            dw.put(0, 3)                     # one subframe
            dw.put(0, 1)                     # unpredicted
            dw.put(0, 1)                     # one coding mode for all of it
            dw.put(31, 6)
            for v in piece[1:]:
                dw.put(2 * v if v >= 0 else -2 * v - 1, 17)
        if len(chans) == 2:
            dw.put(0, 1)
            dw.put(0, 3)                     # channels uncorrelated
        body = dw.align()
        out += head + _tak_crc(head) + body + _tak_crc(body)
    return bytes(out)


# Nintendo GameCube and Wii film scenes (.thp), written byte by byte as
# FFmpeg's thp.c reads them: "THP\0", version 1.0, the largest frame and
# sound packet, the frame rate (a float), the frame count, the first
# frame's size, the data's end, where the components are and where the
# first and last frames are; the components (a video one: width and
# height; an audio one: channels, rate, samples); then each frame: the
# next and previous frames' sizes, its picture's and sound's sizes, a
# JPEG picture with its scan's bytes not stuffed (THP's own: no 00 after
# FF), and its sound: the size of each channel's part, the samples, each
# channel's eight DSP ADPCM predictor pairs, the two samples before, then
# the channels' frames (Nintendo's DSP ADPCM, encoded here: dsp_adpcm()),
# each frame padded to 32 bytes. Every frame's sound is a whole number of
# 14-sample ADPCM frames: FFmpeg's decoder fails a last packet that isn't.

# ---- Monkey's Audio (.ape), written byte by byte --------------------------------
# No encoder is in Ubuntu's packages, so this is the simplest stream FFmpeg's
# decoder (libavcodec/apedec.c, libavformat/ape.c) takes: version 3.86,
# "fast" (compression 1000), the old 32-byte header, 9216 samples a frame.
# Each frame: a 32-bit CRC (not checked below 3.90; written 0), then the mid
# and the side channel, each through the one-tap adaptive predictor
# (filter_fast_3320) and the adaptive Rice code with no escape
# (ape_decode_value_3860), bits first-to-last in 32-bit words stored little
# endian. Decodes to exactly the PCM it was made from.

def _wrap32(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v & 0x80000000 else v


class _MsbWords:
    def __init__(self):
        self.words, self.cur, self.n = [], 0, 0

    def put(self, value, n):
        for i in range(n - 1, -1, -1):
            self.cur = (self.cur << 1) | ((value >> i) & 1)
            self.n += 1
            if self.n == 32:
                self.words.append(self.cur)
                self.cur, self.n = 0, 0

    def finish(self):
        if self.n:
            self.put(0, 32 - self.n)
        return b"".join(struct.pack("<I", w) for w in self.words)


def _ape_rice(bits, values):
    k, ksum = 10, 16384
    for v in values:
        x = 2 * v - 1 if v > 0 else -2 * v
        q = x >> k
        while q >= 32:
            bits.put(0, 32)
            q -= 32
        bits.put(1, q + 1)                  # q zeros, then a one
        if k:
            bits.put(x & ((1 << k) - 1), k)
        ksum = (ksum + x - ((ksum + 8) >> 4)) & 0xFFFFFFFF
        if k and ksum < (1 << (k + 4)):
            k -= 1
        elif ksum >= (1 << (k + 5)) and k < 24:
            k += 1


def _ape_residues(seq):
    out, coef, a1, a2, prev = [], 375, 0, 0, 0
    for n, t in enumerate(seq):
        if n < 3:
            d = last = t
        else:
            pred = _wrap32(2 * a1 - a2)
            last = _wrap32(t - prev)
            d = _wrap32(last - (_wrap32(pred * coef) >> 9))
            coef += 1 if (d ^ pred) > 0 else -1
        prev = t
        out.append(d)
        a2, a1 = a1, last
    return out


def ape_file(seconds, rate=44100, tones=STEREO_TONES):
    n = int(round(seconds * rate))
    left, right = ([int(round(amp * math.sin(2 * math.pi * freq * i / rate))) for i in range(n)]
                   for freq, amp in tones)
    per = 9216
    frames = []
    for at in range(0, n, per):
        side = [r - l for l, r in zip(left[at:at + per], right[at:at + per])]
        mid = [l + int(d / 2) for l, d in zip(left[at:at + per], side)]
        bits = _MsbWords()
        bits.put(0, 32)                     # CRC
        _ape_rice(bits, _ape_residues(mid))
        _ape_rice(bits, _ape_residues(side))
        frames.append(bits.finish())
    final = n - (len(frames) - 1) * per
    head = struct.pack("<4sHHHHIIIII", b"MAC ", 3860, 1000, 0, 2, rate, 0, 0, len(frames), final)
    seek, pos = [], 32 + 4 * len(frames)
    for f in frames:
        seek.append(pos)
        pos += len(f)
    return head + b"".join(struct.pack("<I", p) for p in seek) + b"".join(frames)

def _jpegs(data):
    out, at = [], 0
    while True:
        start = data.find(b"\xff\xd8", at)
        if start < 0:
            return out
        end = data.find(b"\xff\xd9", start)
        out.append(data[start:end + 2])
        at = end + 2


def _thp_jpeg(jpeg):
    """A JPEG as THP holds it: the scan's 00 after each FF taken out."""
    at = 2
    while jpeg[at + 1] != 0xDA:
        at += 2 + struct.unpack(">H", jpeg[at + 2:at + 4])[0]
    scan_at = at + 2 + struct.unpack(">H", jpeg[at + 2:at + 4])[0]
    return jpeg[:scan_at] + jpeg[scan_at:-2].replace(b"\xff\x00", b"\xff") + b"\xff\xd9"


def thp_file(jpegs, fps=25, rate=32000, tones=STEREO_TONES):
    pics = [_thp_jpeg(j) for j in _jpegs(jpegs)]
    n = len(pics)
    total = -(-round(n * rate / fps) // 14) * 14
    cuts = [min(total, round(k * rate / fps) // 14 * 14) for k in range(n)] + [total]
    chans = [dsp_adpcm(_tone(rate, total / rate, freq, amp)) for freq, amp in tones]
    sizes = struct.unpack(">HH", pics[0][pics[0].find(b"\xff\xc0") + 5:][:4])
    frames = []
    for k in range(n):
        a, b = cuts[k] // 14, cuts[k + 1] // 14
        snd = struct.pack(">II", (b - a) * 8, (b - a) * 14)
        snd += b"".join(struct.pack(">16h", *DSP_COEFS) for _ in chans)
        snd += b"".join(struct.pack(">hh", *hist[a]) for _, hist in chans)
        snd += b"".join(data[a * 8:b * 8] for data, _ in chans)
        frames.append((pics[k], snd))
    comp = (struct.pack(">I", 2) + bytes([0, 1]) + b"\xff" * 14 + struct.pack(">II", sizes[1], sizes[0])
            + struct.pack(">III", len(chans), rate, total))
    first = -(-(0x30 + len(comp)) // 32) * 32
    sized = [16 + len(p) + len(s) for p, s in frames]
    sized = [s + -s % 32 for s in sized]
    body, offsets, at = bytearray(), [], first
    for k, (pic, snd) in enumerate(frames):
        offsets.append(at)
        at += sized[k]
        frame = struct.pack(">IIII", sized[(k + 1) % n], sized[k - 1], len(pic), len(snd)) + pic + snd
        body += frame + bytes(sized[k] - len(frame))
    head = b"THP\0" + struct.pack(">IIIfIIIIIII", 0x10000, max(sized), max(cuts[k + 1] - cuts[k] for k in range(n)),
                                  float(fps), n, sized[0], at, 0x30, 0, first, offsets[-1])
    return head + comp + bytes(first - 0x30 - len(comp)) + bytes(body)


def wrap_thp(out, tmp):
    with open(tmp, "rb") as f:
        jpegs = f.read()
    with open(out, "wb") as f:
        f.write(thp_file(jpegs))


# Smacker video (.smk: RAD Game Tools, the 1990s games' film scenes: Diablo,
# StarCraft, Heroes of Might and Magic), written byte by byte from FFmpeg's
# demuxer and decoder (libavformat/smacker.c, libavcodec/smacker.c), as no
# free tool makes Smacker. The header: "SMK2", width, height, frames, each
# frame's length in milliseconds, the audio tracks' rates and flags (one:
# 22.05 kHz, 16-bit, mono, not packed), the size of the code trees and of
# each tree's table; each frame's size and what it holds; the trees; then
# each frame: a palette in the first (nine colours, the rest skipped), its
# sound (a size, then PCM) and its picture. Of Smacker's four code trees
# only the block-type one is here: each 4x4 block of a picture is a FILL
# block, in runs of 40 (half a row), and the tree's leaves are the eight
# colours, so a run costs 3 bits. The picture: bands of eight colours that
# move a step every third frame.
def smk_file(seconds=1.0, w=320, h=180, fps=25, rate=22050, depth=3):
    frames, colours, run = round(seconds * fps), 1 << depth, 40
    t = _LsbBits()
    for present in (0, 0, 0, 1):              # MMAP, MCLR, FULL: none; TYPE
        t.put(present, 1)
    t.put(1, 1)                               # the type's low byte: one value,
    t.put(0, 1)
    t.put(((run - 1) << 2) | 3, 8)            # FILL, run 40
    t.put(0, 1)

    def colour_tree(d, first):                # the high byte: colours 1 to 8
        if d == 0:
            t.put(0, 1)
            t.put(first, 8)
        else:
            t.put(1, 1)
            colour_tree(d - 1, first)
            colour_tree(d - 1, first + (1 << (d - 1)))

    t.put(1, 1)
    colour_tree(depth, 1)
    t.put(0, 1)
    t.put(0, 48)                              # three escape values: none used

    def big_tree(d, k):                       # its leaves: low byte (no bits), high byte's code
        if d == 0:
            t.put(0, 1)
            for i in range(depth - 1, -1, -1):
                t.put((k >> i) & 1, 1)
        else:
            t.put(1, 1)
            big_tree(d - 1, k)
            big_tree(d - 1, k + (1 << (d - 1)))

    big_tree(depth, 0)
    t.put(0, 1)
    trees = t.align()
    # the palette: entries 0 to 8 as 6-bit RGB, then 247 skipped
    palette = bytearray([0])
    for rgb in ((0, 0, 0), (63, 10, 10), (10, 55, 10), (12, 12, 63), (63, 63, 10), (63, 30, 0), (10, 55, 63),
                (55, 10, 55), (60, 60, 60)):
        palette += bytes(rgb)
    palette += bytes([0x80 | 127, 0x80 | (256 - 9 - 128 - 1)])
    palette += bytes(-len(palette) % 4)
    palette[0] = len(palette) // 4
    per = rate // fps
    tone = _tone(rate, frames * per / rate, 440, 12000)
    packets = []
    for f in range(frames):
        pcm = tone[f * per:(f + 1) * per]
        sound = struct.pack("<I", 4 + 2 * len(pcm)) + struct.pack(f"<{len(pcm)}h", *pcm)
        pic = _LsbBits()
        for by in range(-(-h // 4)):
            for half in range((w >> 2) // run):
                k = (by * 2 // 9 + half * 3 + f // 3) % colours
                for i in range(depth - 1, -1, -1):
                    pic.put((k >> i) & 1, 1)
        frame = (bytes(palette) if f == 0 else b"") + sound + pic.align() + bytes(4)
        packets.append((frame + bytes(-len(frame) % 4), 0x03 if f == 0 else 0x02))
    head = (b"SMK2" + struct.pack("<IIIiI", w, h, frames, 1000 // fps, 0) + bytes(28)
            + struct.pack("<I", len(trees)) + struct.pack("<4I", 0, 0, 0, 4 * (2 * colours - 1))
            + struct.pack("<I", rate | 0x20 << 24) + bytes(24) + bytes(4)
            + b"".join(struct.pack("<I", len(p)) for p, _ in packets) + bytes(flag for _, flag in packets))
    return head + trees + b"".join(p for p, _ in packets)


# Topfield's video recorders (.rec: TF5000 and its kin, satellite and
# terrestrial, much sold in Europe and Australia): an MPEG transport
# stream after a 3712-byte header, "TFrc" first, then the service's and
# its streams' numbers and the recording's name, as VLC's ts.c reads it
# (the rest, the programme's text, left as zeros). Other recorders' .rec
# are a plain transport stream.
def wrap_topfield(out, tmp):
    with open(tmp, "rb") as f:
        ts = f.read()
    head = bytearray(3712)
    head[0:4] = b"TFrc"
    head[18:28] = struct.pack(">5H", 1, 0x1000, 0x100, 0x100, 0x101)   # service, PMT, PCR, video and audio PIDs (FFmpeg's)
    head[28:52] = b"offered type test".ljust(24, b"\0")
    with open(out, "wb") as f:
        f.write(bytes(head) + ts)


# ---- batch 12 (16 December 2026): game sound and film, CCTV recorders, -------
# Amiga and Playdate video, Bluetooth and VoIP sound, raw H.261 and H.263.
# Each written byte by byte from FFmpeg's demuxer for it (libavformat), around
# sound or pictures FFmpeg makes or encoded here (the PlayStation and Nintendo
# ADPCM encoders above).
def _interleave(chans, piece):
    """Channels' bytes in turn, `piece` bytes of each at a time; each channel
    filled out with zeros (silent ADPCM frames) to whole pieces."""
    pieces = -(-max(map(len, chans)) // piece)
    chans = [c.ljust(pieces * piece, b"\0") for c in chans]
    return b"".join(c[k * piece:(k + 1) * piece] for k in range(pieces) for c in chans)


# Each tone encoded once: several of these files hold the same tones at the
# same rate, and the encoder is Python (the clips' threads take turns at it).
_psx_tones, _psx_lock = {}, threading.Lock()


def _psx_chans(rate, seconds, tones):
    chans = []
    for freq, amp in tones:
        with _psx_lock:
            key = (rate, seconds, freq, amp)
            if key not in _psx_tones:
                _psx_tones[key] = psx_adpcm(_tone(rate, seconds, freq, amp))
            chans.append(_psx_tones[key])
    return chans


# Konami's PS2 music (.svag: Silent Hill, Metal Gear Solid 2 and 3, Pro
# Evolution Soccer): "Svag", the data's size, rate, channels and each
# channel's interleave, little-endian; the PlayStation ADPCM from 0x800.
def svag_file(seconds, rate=44100, tones=STEREO_TONES, interleave=0x800):
    data = _interleave(_psx_chans(rate, seconds, tones), interleave)
    head = b"Svag" + struct.pack("<IIII", len(data), rate, len(tones), interleave)
    return head.ljust(0x800, b"\0") + data


# Sony's VPK (.vpk: PS2 games' music and voices, as in God of War): " KPV",
# each channel's data size, the data's start (0x800), the interleave of all
# channels together, rate and channels, little-endian. FFmpeg's demuxer
# never plays the last block (a part of one it hands on short, which its
# decoder refuses; a whole one as nothing), so the sound ends with a block
# of silence, counted in the size. (Valve's game archives, also .vpk,
# start 34 12 AA 55.)
def vpk_file(seconds, rate=44100, tones=STEREO_TONES, interleave=0x400):
    chans = [c + bytes(-len(c) % interleave + interleave) for c in _psx_chans(rate, seconds, tones)]
    data = _interleave(chans, interleave)
    head = b" KPV" + struct.pack("<IIIII", len(chans[0]), 0x800, interleave * len(chans), rate, len(chans))
    return head.ljust(0x800, b"\0") + data


# Sony's XVAG (.xvag: PS3 and Vita games' music and voices, as in
# Uncharted), big-endian as on the PS3: "XVAG", the data's start, then from
# 0x20 the "fmat" chunk: codec 0x1C (PlayStation ADPCM), channels, the
# sample count and the rate; the channels interleaved every 16-byte frame.
def xvag_file(seconds, rate=48000, tones=STEREO_TONES):
    chans = _psx_chans(rate, seconds, tones)
    samples = int(rate * seconds)
    head = bytearray(0x100)
    head[0:8] = b"XVAG" + struct.pack(">I", len(head))
    head[0x20:0x24] = b"fmat"
    struct.pack_into(">IIIIIII", head, 0x24, 0x1C, len(chans), 0, samples, 0, 0, rate)
    return bytes(head) + _interleave(chans, 16)


# GENH (.genh: the "generic header" game-music rippers put before a raw
# stream so players know it; vgmstream's tool): "GENH", channels, each
# channel's interleave, rate, loop start, the sample count, codec 0
# (PlayStation ADPCM), the sound's start, the header's size; then the
# stream as the game held it.
def genh_file(seconds, rate=44100, tones=STEREO_TONES, interleave=0x800):
    data = _interleave(_psx_chans(rate, seconds, tones), interleave)
    head = b"GENH" + struct.pack("<IIIiIIII", len(tones), interleave, rate, -1, int(rate * seconds), 0, 0x800, 0x40)
    return head.ljust(0x800, b"\0") + data


# Eurocom's MUSX (.musx: their PS2 games' music, as in Sphinx and the
# Cursed Mummy, Harry Potter): "MUSX", the file's size, version 10, then
# the platform "PS2_" (32 kHz stereo PlayStation ADPCM, 0x80-byte
# interleave); the sound from 0x800.
def musx_file(seconds, rate=32000, tones=STEREO_TONES):
    data = _interleave(_psx_chans(rate, seconds, tones), 0x80)
    head = b"MUSX" + struct.pack("<II", 0x800 + len(data), 10) + bytes(4) + b"PS2_"
    return head.ljust(0x800, b"\0") + data


# Capcom's MCA (.mca: their 3DS and Switch games' music and sound, as in
# Monster Hunter), version 5: "MADP", the version, channels, the block size
# (0x100 bytes of each channel), the sample count, rate, loop start and
# end, the header's size, the data's size, no metadata; at the header's
# end the data's start and each channel's 16 predictor pairs (little-
# endian, 0x30 bytes each); then the blocks, each channel's 0x100 bytes in
# turn. Nintendo's DSP ADPCM, little-endian (FFmpeg's adpcm_thp_le).
# (Minecraft's region files are .mca too: they start with a table of
# chunk offsets.)
def mca_file(seconds, rate=32000, tones=STEREO_TONES, block=0x100):
    per_block = block // 8 * 14
    count = -(-int(rate * seconds) // per_block) * per_block
    chans = [dsp_adpcm(_tone(rate, count / rate, freq, amp))[0] for freq, amp in tones]
    n = len(chans)
    header = 0x2C + 4 + 0x30 * n
    data = _interleave(chans, block)
    head = (b"MADP" + struct.pack("<HHBBHIIIIIIIHH", 5, 0, n, 0, block, count, rate, 0, count, header, len(data),
                                     0, 0, 0)
            + struct.pack("<I", header)
            + b"".join(struct.pack("<16h", *DSP_COEFS) + bytes(16) for _ in chans))
    return head + data


# Square's SVS (.svs: their PS2 games' music, as in Unlimited SaGa): "SVS",
# a zero, loop points, then the pitch (4096 for 48 kHz), little-endian; the
# PlayStation ADPCM from 32, the two channels interleaved every 16-byte
# frame. (Aperio's microscope slide scans are .svs too: TIFF files.)
def svs_file(seconds, rate=48000, tones=STEREO_TONES):
    head = b"SVS\0" + struct.pack("<IIIIIII", 0, 0, 0, rate * 4096 // 48000, 0, 0, 0)
    return head + _interleave(_psx_chans(rate, seconds, tones), 16)


# Raw G.729 (.g729: VoIP phones' and call recorders' captures, as Asterisk
# and Cisco's tools save them): the codec's 10-byte frames, 10 ms each,
# nothing else. Taken from the ready-made ACT sample (samples/make_act.py,
# bcg729), whose 512-byte chunks hold 51 frames with their bytes shuffled.
def g729_from_act(act):
    frames, body = [], act[512:]
    for at in range(0, len(body), 512):
        chunk = body[at:at + 510]
        for f in range(0, len(chunk) - 9, 10):
            s = chunk[f:f + 10]
            frame = bytearray(10)
            frame[1::2], frame[0::2] = s[:5], s[5:]
            frames.append(bytes(frame))
    return b"".join(frames)


# CRI's USM (.usm: Sofdec2, film scenes in many Japanese and other games,
# PS3 to PC), as FFmpeg's demuxer reads it: chunks, each its tag ("CRID",
# "@SFV" video, "@SFA" audio), size, then a 0x18-byte header (the payload's
# offset, padding, channel, payload kind: 1 a header table, 0 data, 2 a
# marker such as "#HEADER END", the time and the frame rate times 100). A
# stream's header table is CRI's @UTF: columns, each a type byte and its
# name, and one row of values (big-endian). VP9 video (Sofdec2's codec 9)
# and CRI's ADX sound, its header first; chunks padded to 32 bytes.
def _cri_utf(name, columns):
    """An @UTF table of one row: columns (name, value) of 32-bit values."""
    strings = bytearray(b"<NULL>\0")
    def text(s):
        at = len(strings)
        strings.extend(s.encode() + b"\0")
        return at
    table_name = text(name)
    cols = b"".join(struct.pack(">BI", 0x54, text(c)) for c, _ in columns)
    row = b"".join(struct.pack(">I", v & 0xFFFFFFFF) for _, v in columns)
    rows_at = 24 + len(cols)
    strings_at = rows_at + len(row)
    body = (struct.pack(">IIIIHHI", rows_at, strings_at, strings_at + len(strings), table_name, len(columns),
                        len(row), 1) + cols + row + bytes(strings))
    body = _pad(body, 8)
    return b"@UTF" + struct.pack(">I", len(body)) + body


def _usm_chunk(tag, kind, payload, channel=0, time=0, rate=2500):
    pad = -(0x18 + len(payload)) % 32
    head = struct.pack(">BBHBBBBII8x", 0, 0x18, pad, channel, 0, 0, kind, time, rate)
    return tag + struct.pack(">I", len(head) + len(payload) + pad) + head + payload + bytes(pad)


def wrap_usm(out, tmp, fps=25, w=320, h=180, rate=48000, channels=2):
    """{tmp}: FFmpeg's VP9 in IVF; {out}: its ADX sound, replaced by the .usm."""
    with open(tmp, "rb") as f:
        frames = ivf_frames(f.read())
    with open(out, "rb") as f:
        adx = f.read()
    if not frames or adx[:2] != b"\x80\x00":
        raise ValueError("FFmpeg wrote no VP9 frames or no ADX file")
    start = struct.unpack(">H", adx[2:4])[0] + 4
    total = struct.unpack(">I", adx[12:16])[0]
    adx_head, adx_frames = adx[:start], adx[start:]
    unit = 18 * channels                                  # 32 samples of each channel
    per_frame = -(-rate // fps // 32) * unit
    video_head = _cri_utf("VIDEO_HDRINFO", [("width", w), ("height", h), ("mat_width", w), ("mat_height", h),
                                            ("disp_width", w), ("disp_height", h), ("total_frames", len(frames)),
                                            ("framerate_n", fps * 1000), ("framerate_d", 1000), ("mpeg_codec", 9)])
    audio_head = _cri_utf("AUDIO_HDRINFO", [("audio_codec", 2), ("sampling_rate", rate),
                                            ("num_channels", channels), ("total_samples", total)])
    crid = _cri_utf("CRIUSF_DIR_STREAM", [("fmtver", 0x01000000), ("filesize", 0), ("minchk", 1)])
    body = [_usm_chunk(b"CRID", 1, crid),
            _usm_chunk(b"@SFV", 1, video_head), _usm_chunk(b"@SFA", 1, audio_head),
            _usm_chunk(b"@SFV", 2, b"#HEADER END     ===============\0"),
            _usm_chunk(b"@SFA", 2, b"#HEADER END     ===============\0"),
            _usm_chunk(b"@SFA", 0, adx_head)]
    for i, frame in enumerate(frames):
        ms = i * 1000 // fps
        body.append(_usm_chunk(b"@SFV", 0, frame, time=ms, rate=fps * 100))
        sound = adx_frames[i * per_frame:(i + 1) * per_frame]
        if i == len(frames) - 1:
            sound = adx_frames[i * per_frame:]
        if sound:
            body.append(_usm_chunk(b"@SFA", 0, sound, time=ms, rate=fps * 100))
    body += [_usm_chunk(b"@SFV", 2, b"#CONTENTS END   ===============\0"),
             _usm_chunk(b"@SFA", 2, b"#CONTENTS END   ===============\0")]
    with open(out, "wb") as f:
        f.write(b"".join(body))


# LVF (.lvf: video recorders' and IP cameras' recordings, as FFmpeg's
# lvfdec.c reads them): "LVFF", the stream count; from 1032 each stream's
# format ("00fm": the picture's size and codec tag, "H264"; "01fm": the
# sound's WAV codec tag, 6 = A-law, channels, rate, bits), a zero; from
# 2056 the frames, each "00dc" (video) or "01wb" (sound), its size, its
# milliseconds and flags (bit 12: a key frame), then the frame.
def wrap_lvf(out, tmp, fps=25, w=320, h=180, rate=8000):
    """{tmp}: FFmpeg's raw H.264; {out}: its A-law sound, replaced by the .lvf."""
    with open(tmp, "rb") as f:
        video = annexb_access_units(f.read())
    with open(out, "rb") as f:
        alaw = f.read()
    if not video:
        raise ValueError("FFmpeg wrote no H.264 access units")
    head = bytearray(2048 + 8)
    head[0:4] = b"LVFF"
    struct.pack_into("<I", head, 16, 2)
    fm = (b"00fm" + struct.pack("<IIIII", 20, 0, w, h, 0) + b"H264"
          + b"01fm" + struct.pack("<IHHH8xB", 15, 6, 1, rate, 8))
    head[1032:1032 + len(fm)] = fm
    head[2048:2056] = b"DATA" + struct.pack("<I", 0xFFFFFFFF)
    per = rate // fps
    body = bytearray()
    for i, (au, key) in enumerate(video):
        ms = i * 1000 // fps
        body += b"00dc" + struct.pack("<III", len(au) + 8, ms, (1 << 12) if key else 0) + au
        piece = alaw[i * per:(i + 1) * per]
        if piece:
            body += b"01wb" + struct.pack("<III", len(piece) + 8, ms, 1 << 12) + piece
    with open(out, "wb") as f:
        f.write(bytes(head) + bytes(body) + struct.pack("<II", 0, 0xFFFFFFFF))


# Amiga CDXL (.cdxl: Commodore's CDTV and CD32 film format, demos and
# discs of the early 1990s): one chunk per frame, each a 32-byte header
# (type 1: a 12-bit palette; mono sound; the chunk's size, the one before,
# the frame's number; width, height, 6 bit planes; the palette's and the
# sound's size, the sound's rate, the frame rate), the palette (64 colours),
# the picture as 6 bit planes (each a whole picture of one bit of the
# colour, rows padded to 16 pixels), then the frame's 8-bit signed sound.
# The picture: bars of colour that move 4 pixels a frame over a dark ground,
# a lighter band moving down.
def cdxl_file(seconds=1.0, w=160, h=120, fps=25, rate=11025):
    frames, planes = round(seconds * fps), 6
    palette = b"".join(struct.pack(">H", ((i >> 4) * 5) << 8 | ((i >> 2 & 3) * 5) << 4 | (i & 3) * 5) for i in range(64))
    sound_per = rate // fps
    tone = [max(-127, min(127, round(v / 256))) for v in _tone(rate, frames * sound_per / rate, 440, 12000)]
    stride = -(-w // 16) * 16
    size = 32 + len(palette) + stride * h * planes // 8 + sound_per
    out = bytearray()
    for f in range(frames):
        pixels = [[((x + 4 * f) // 20 % 8) * 8 + (3 if (y - 3 * f) % h < 20 else 0) for x in range(w)]
                  for y in range(h)]
        image = bytearray()
        for p in range(planes):
            for row in pixels:
                bits = 0
                for x in range(stride):
                    bits = bits << 1 | ((row[x] >> p) & 1 if x < w else 0)
                image += bits.to_bytes(stride // 8, "big")
        head = (bytes([1, 0x00]) + struct.pack(">III", size, size if f else 0, f + 1)
                + struct.pack(">HHBBHHHB", w, h, 0, planes, len(palette), sound_per, rate, fps) + bytes(5))
        out += head + palette + image + bytes(v & 0xFF for v in tone[f * sound_per:(f + 1) * sound_per])
    return bytes(out)


# Panic's Playdate video (.pdv: the handheld's film format, 1-bit pictures):
# "Playdate VID" padded to 16 bytes, the frame count, the frame rate as a
# 32-bit float, width and height; a table of each frame's offset (shifted
# left 2) and kind (1 a key frame, 2 a change from the one before), with the
# end's offset last; then each frame: its rows of 1-bit pixels, compressed
# with zlib, a change frame's bits XORed with the frame before. The picture:
# a checkerboard whose squares move 4 pixels a frame, a solid band moving
# down, under a sprinkle of dither that changes every frame.
def pdv_file(seconds=1.0, w=400, h=240, fps=25.0, key_every=10):
    frames = round(seconds * fps)
    pictures = []
    for f in range(frames):
        rows = []
        for y in range(h):
            band = (y - 6 * f) % h < 24
            bits = 0
            for x in range(w):
                on = band or ((x + 4 * f) // 20 + y // 20) % 2 == 0
                bits = bits << 1 | on
            dots = random.Random(f * h + y)                       # dither, as Playdate films are
            grain = dots.getrandbits(w) & dots.getrandbits(w) & dots.getrandbits(w)
            rows.append((bits ^ grain).to_bytes(w // 8, "big"))
        pictures.append(b"".join(rows))
    packets, kinds = [], []
    for f, pic in enumerate(pictures):
        key = f % key_every == 0
        raw = pic if key else bytes(a ^ b for a, b in zip(pic, pictures[f - 1]))
        packets.append(zlib.compress(raw, 9))
        kinds.append(1 if key else 2)
    table, at = [], 0
    for packet, kind in zip(packets, kinds):
        table.append(at << 2 | kind)
        at += len(packet)
    table.append(at << 2)
    head = b"Playdate VID".ljust(16, b"\0") + struct.pack("<HHfHH", frames, 0, fps, w, h)
    return head + struct.pack(f"<{len(table)}I", *table) + b"".join(packets)


# ---- batch 13 (17 December 2026): TiVo and Xbox films, D-Cinema sound, -------
# game sound, Adobe's filmstrips, three more trackers. Written byte by byte
# from FFmpeg's demuxer (libavformat) or libopenmpt's loader for each, around
# pictures and sound FFmpeg makes, where no tool writes the file itself.
def _pes_pts(pts):
    """An MPEG PES header's 5-byte PTS (the '0010' form: PTS alone)."""
    return bytes([0x21 | ((pts >> 29) & 0x0E), (pts >> 22) & 0xFF, ((pts >> 14) & 0xFE) | 1,
                  (pts >> 7) & 0xFF, ((pts << 1) & 0xFE) | 1])


def _mpeg2_frames(es):
    """Raw MPEG-1/2 video cut into its pictures, each with the sequence and
    GOP headers before it."""
    starts, i = [], es.find(b"\0\0\1")
    last = None
    while i >= 0 and i + 3 < len(es):
        code = es[i + 3]
        if code in (0xB3, 0xB8, 0x00) and (last is None or 0x01 <= last <= 0xAF):
            starts.append(i)
        last = code
        i = es.find(b"\0\0\1", i + 3)
    return [es[a:b] for a, b in zip(starts, starts[1:] + [len(es)])]


def _mp2_frames(mp2):
    """MPEG audio Layer II frames, by their headers' bit rate and rate."""
    rates = {0: 44100, 1: 48000, 2: 32000}
    kbps = [0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384]
    frames, at = [], 0
    while at + 4 <= len(mp2):
        if mp2[at] != 0xFF or mp2[at + 1] & 0xF6 != 0xF4:
            raise ValueError(f"no Layer II frame at {at}")
        size = 144000 * kbps[mp2[at + 2] >> 4] // rates[(mp2[at + 2] >> 2) & 3] + ((mp2[at + 2] >> 1) & 1)
        frames.append(mp2[at:at + size])
        at += size
    return frames


# TiVo's own recordings (.ty, and .ty+ for a recording copied off in parts,
# as tytools, TyTool and mfs_ftp saved them from Series 1 and 2 boxes), as
# FFmpeg's ty.c reads them: 128 KB chunks. The first is a part header
# (F5 46 7A BD, 2, the chunk size); each other starts with its record count
# (one byte here), three more bytes, then 16 bytes per record (its size in
# 20 bits, its kind in 4 and its type: E0 video, C0 sound), then the
# records' data, then zeros to the chunk's end. A Series 2 stand-alone box's
# form: each picture an MPEG-2 PES packet of its own (kind 0B for a picture
# that starts a group, 0D for one that doesn't); each MPEG Layer II frame in
# a PES packet with a 16-byte header (kind 03). No B pictures: FFmpeg's
# reader hands on a picture's time as the decoder's, so the pictures go in
# the order they show.
TY_CHUNK = 128 * 1024


def _ty_record(kind, rtype, size):
    return bytes([(size >> 12) & 0x7F, (size >> 4) & 0xFF, ((size & 0x0F) << 4) | kind, rtype]) + bytes(12)


def wrap_ty(out, tmp, fps=25, base=90000):
    """{tmp}: FFmpeg's raw MPEG-2 video (no B pictures); {out}: its MPEG
    Layer II sound, replaced by the .ty."""
    with open(tmp, "rb") as f:
        pictures = _mpeg2_frames(f.read())
    with open(out, "rb") as f:
        sound = _mp2_frames(f.read())
    if not pictures or not sound:
        raise ValueError("FFmpeg wrote no MPEG-2 pictures or no Layer II frames")
    records = []                                              # (time, kind, type, data)
    for i, pic in enumerate(pictures):
        pts = base + i * 90000 // fps
        kind = 0x0B if pic[3] in (0xB3, 0xB8) else 0x0D
        head = b"\0\0\1\xe0" + struct.pack(">H", 0) + b"\x81\x80\x07" + _pes_pts(pts) + b"\xff\xff"
        records.append((pts, kind, 0xE0, head + pic))
    for j, frame in enumerate(sound):
        pts = base + j * 1152 * 90000 // 48000
        head = b"\0\0\1\xc0" + struct.pack(">H", len(frame) + 10) + b"\x81\x80\x07" + _pes_pts(pts) + b"\xff\xff"
        records.append((pts, 0x03, 0xC0, head + frame))
    records.sort(key=lambda r: (r[0], r[2] == 0xC0))
    chunks, now = [], []

    def close():
        heads = b"".join(_ty_record(k, t, len(d)) for _, k, t, d in now)
        chunk = bytes([len(now), 0, 0, 0]) + heads + b"".join(d for _, _, _, d in now)
        chunks.append(chunk.ljust(TY_CHUNK, b"\0"))
        now.clear()

    for r in records:
        if now and (len(now) == 200 or 4 + 16 * (len(now) + 1) + sum(len(d) for *_, d in now) + len(r[3]) > TY_CHUNK):
            close()
        now.append(r)
    close()
    part = (struct.pack(">III", 0xF5467ABD, 2, TY_CHUNK)).ljust(TY_CHUNK, b"\0")
    with open(out, "wb") as f:
        f.write(part + b"".join(chunks))


# SoundFX 2.0 (.sfx2, Amiga, 1991): SoundFX's layout (sfx_file()) with 31
# samples, "SO31" after their lengths, and 4 more bytes after the order
# list, as libopenmpt reads it (Load_sfx.cpp skips them: without them it
# reads every cell and sample 4 bytes late, and the song starts silent).
def sfx2_file():
    data = sfx_file()
    lengths = struct.pack(">31I", len(SINE8), *([0] * 30))
    head = b"SO31" + data[60 + 4:60 + 20]
    rest = data[60 + 20:]
    smp, empty = rest[:30], rest[30:60]
    orders, patterns = rest[30 * 15:30 * 15 + 130], rest[30 * 15 + 130:]
    return lengths + head + smp + empty * 30 + orders + bytes(4) + patterns


# Scream Tracker Music Interface Kit (.stx, DOS, 1994: STM2STX's output, the
# songs of games built on it), as libopenmpt reads it: a 64-byte header
# ("!Scream!", the pattern size, the pattern, sample and channel tables'
# paragraphs, global volume, ST2's tempo 0x60 = speed 6, then "SCRM"), the
# channel table with the orders after it (5 bytes each), then S3M's sample
# header and packed patterns, and signed samples. ST2's tempo: 25 rows last
# STM_SECONDS, then C00 breaks to order 99, the end.
STX_SECONDS = STM_SECONDS


def stx_file():
    pat = bytearray()
    for row in range(64):
        if row < ROWS and row % 8 == 0:
            pat += bytes([0x20 | 0x40 | 0, 0x30 + NOTES[row // 8], 1, 64])   # note, instrument 1, volume
        if row == ROWS - 1:
            pat += bytes([0x80 | 1, 3, 0])                                 # C00: pattern break
        pat += b"\0"
    pattern = struct.pack("<H", len(pat) + 2) + pat
    buf = bytearray(64)                                                       # the header, filled in below
    def para():
        while len(buf) % 16:
            buf.append(0)
        return len(buf) // 16
    chn_para = para()
    buf += bytes([0, 1, 2, 3] + [255] * 28) + bytes([0]) + bytes(4) + bytes([99]) + bytes(4)
    pat_table = para()
    pat_ptr_at = len(buf)
    buf += bytes(2)
    smp_table = para()
    smp_ptr_at = len(buf)
    buf += bytes(2)
    smp_para = para()
    buf += bytes(80)
    pat_para = para()
    buf += pattern
    data_para = para()
    buf += SINE8
    struct.pack_into("<H", buf, pat_ptr_at, pat_para)
    struct.pack_into("<H", buf, smp_ptr_at, smp_para)
    ins = bytearray([1]) + b"SINE.SMP".ljust(12, b"\0") + bytes([(data_para >> 16) & 0xFF]) + struct.pack("<H", data_para & 0xFFFF)
    ins += struct.pack("<III", len(SINE8), 0, len(SINE8)) + bytes([64, 0, 0, 1])
    ins += struct.pack("<I", 8363) + bytes(12) + b"sine".ljust(28, b"\0") + b"SCRS"
    buf[smp_para * 16:smp_para * 16 + 80] = ins
    head = (b"offered type test".ljust(20, b"\0") + b"!Scream!"
            + struct.pack("<HHHHHIBBIHHH", len(pattern), 0, pat_table, smp_table, chn_para, 0, 64, 0x60, 1, 1, 1, 2)
            + bytes(6) + b"SCRM")
    buf[0:64] = head
    return bytes(buf)


# Game Music Creator (.gmc, Amiga, 1989), as libopenmpt reads it: no tag; 15
# sample headers (where it was in the Amiga's memory, its length in words,
# volume, loop length: the loop ends with the sample), the order count and
# 100 orders (each its pattern times 1024), then MOD's 4-byte cells with
# GMC's own effects (4: pattern break) and signed samples. Speed 6, 125 BPM:
# TRACKER_SECONDS, then the break ends the song.
def gmc_file():
    words = len(SINE8) // 2
    head = struct.pack(">IHBBIHH", 0x10000, words, 0, 64, 0x10000, words, 0)
    head += bytes(16) * 14 + bytes(3) + bytes([1]) + bytes(200)
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                period = PERIODS[row // 8]
                pattern += bytes([period >> 8, period & 0xFF, 1 << 4, 0])
            elif ch == 1 and row == ROWS - 1:
                pattern += bytes([0, 0, 0x04, 0])
            else:
                pattern += bytes(4)
    return head + bytes(pattern) + SINE8


# Sample Dump eXchange (.sdx: samplers' sounds as the SDX tool, and the
# Sample Wrench and SDX Librarian programs, saved them from a MIDI sample
# dump), as FFmpeg's sdxdec.c reads it: "SDX:", a text line, 1A, the format
# version 1, the sample's name (its length first), 4 bytes, the sample
# depth, the rate, 16 bytes of loop points and such; then unsigned PCM.
def sdx_file(seconds, rate=44100):
    pcm = b"".join(struct.pack("<H", v + 0x8000) for v in _tone(rate, seconds))
    return (b"SDX:Sample Dump Exchange file\r\n\x1a" + bytes([1, 4]) + b"sine" + bytes(4) + bytes([16])
            + struct.pack("<I", rate) + bytes(16) + pcm)


# Marble's WADY (.way: the voices and sound of Japanese visual novels on
# the Marble engine), as FFmpeg's wady.c reads it: "WADY", a zero, the
# scale of its steps, channels, rate, the data's size, the sample count,
# the samples from 0x30. Marble's DPCM, a byte a sample (channels in turn):
# with its top bit set the sample itself in 7 bits, else a step from a
# table of 128 (times the scale) added to the one before. Encoded here,
# each byte the one that comes nearest.
WADY_TABLE = [0, 2, 4, 6, 8, 10, 12, 15, 18, 21, 24, 28, 32, 36, 40, 44, 49, 54, 59, 64, 70, 76, 82, 88, 95, 102,
              109, 116, 124, 132, 140, 148, 160, 170, 180, 190, 200, 210, 220, 230, 240, 255, 270, 285, 300, 320,
              340, 360, 380, 400, 425, 450, 475, 500, 525, 550, 580, 610, 650, 700, 750, 800, 900, 1000]
WADY_TABLE = WADY_TABLE + [-v for v in WADY_TABLE]


def wady_file(seconds, rate=22050, tones=STEREO_TONES, scale=2):
    chans = [_tone(rate, seconds, freq, amp) for freq, amp in tones]
    prev = [0] * len(chans)
    data = bytearray()
    for i in range(len(chans[0])):
        for c, ch in enumerate(chans):
            x = ch[i]
            k = min(range(128), key=lambda k: abs(prev[c] + scale * WADY_TABLE[k] - x))
            raw = max(-64, min(63, round(x / 512)))
            if abs((raw << 9) - x) < abs(prev[c] + scale * WADY_TABLE[k] - x):
                data.append(0x80 | (raw & 0x7F))
                prev[c] = raw << 9
            else:
                data.append(k)
                prev[c] = max(-32768, min(32767, prev[c] + scale * WADY_TABLE[k]))
    head = b"WADY" + bytes([0, scale]) + struct.pack("<HIII", len(chans), rate, len(data), len(chans[0]))
    return head.ljust(0x30, b"\0") + bytes(data)


# UNIC Tracker (.unic, Amiga, 1990s: a packer's modules, from game and demo
# rips), as libopenmpt reads it: the MOD layout with 3-byte cells (note
# number, sample, effect), each sample's finetune in the last two bytes of
# its name, "UNIC" in place of a MOD's tag. libopenmpt takes such a file
# only with 256 bytes of samples or more and 16 notes or more, so the sine
# sample is 8 periods long and the four notes are chords of all four
# channels. Speed 6, 125 BPM: 25 rows last TRACKER_SECONDS, then D00 ends it.
def unic_file():
    sample = SINE8 * 8
    smp = b"sine".ljust(22, b"\0") + struct.pack(">HBBHH", len(sample) // 2, 0, 32, 0, len(sample) // 2)   # half volume: chords
    empty = bytes(22) + struct.pack(">HBBHH", 0, 0, 0, 0, 1)
    head = b"offered type test".ljust(20, b"\0") + smp + empty * 30 + bytes([1, 0x7F]) + bytes(128) + b"UNIC"
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if row < ROWS and row % 8 == 0:
                brk = 0x0D if ch == 1 and row == ROWS - 1 else 0             # D00 with the last chord
                pattern += bytes([13 + NOTES[row // 8] + 4 * ch, 1 << 4 | brk, 0])
            else:
                pattern += bytes(3)
    return head + bytes(pattern) + sample


# ---- the fourteenth group (17 December 2026) ------------------------------------

# MTV (.mtv: the films of cheap MP4 players, as their converters made them),
# as FFmpeg's mtv.c reads it: "AMV", the file's size and its count of
# frames, "MP3" and the sound's bit rate in kbps at 43, "565", 16 bits a
# pixel, the picture's size and bytes; at 62 (0x3E) the count of 500-byte MP3
# pieces before each picture (each after 12 bytes of padding); from 512 the
# frames, each picture bottom row first. The frame rate is the bit rate / 4
# / pieces: 128 kbps in one piece a frame is 32 frames a second. The MP3 is
# 44.1 kHz.
def wrap_mtv(out, tmp, w=160, h=120, kbps=128, pieces=1):
    """{tmp}: FFmpeg's raw RGB565 (big-endian) pictures; {out}: its MP3
    sound (44.1 kHz, kbps), replaced by the .mtv."""
    with open(tmp, "rb") as f:
        raw = f.read()
    with open(out, "rb") as f:
        mp3 = f.read()
    size = w * h * 2
    pictures = [raw[i:i + size] for i in range(0, len(raw) - size + 1, size)]
    need = len(pictures) * pieces * 500
    if not pictures or len(mp3) < need:
        raise ValueError("FFmpeg wrote no pictures, or too little MP3")
    body = bytearray()
    for i, picture in enumerate(pictures):
        for p in range(pieces):
            at = (i * pieces + p) * 500
            body += bytes(12) + mp3[at:at + 500]
        body += b"".join(picture[r * w * 2:(r + 1) * w * 2] for r in reversed(range(h)))
    head = (b"AMV" + struct.pack("<II", 512 + len(body), len(pictures)) + bytes(32) + b"MP3"
            + struct.pack("<H", kbps) + b"565" + bytes([16]) + struct.pack("<HHH", w, h, size)
            + bytes(4) + struct.pack("<H", pieces))
    with open(out, "wb") as f:
        f.write(head.ljust(512, b"\0") + bytes(body))


# TechnoTrend's PVA (.pva: DVB cards' TV recordings, as their own and
# ProgDVB's software saved them), as FFmpeg's pva.c reads it: packets of
# "AV", the stream (1 video, 2 sound), a counter, 55, flags (10: a time
# follows) and the payload's length (big-endian, at most 6136 bytes). Video
# is MPEG-2 cut across packets, the first of each picture with its time (32
# bits, 90 kHz); sound is MPEG Layer II in PES packets, one a packet, each
# with its time.
PVA_MAX_PAYLOAD = 0x17F8


def wrap_pva(out, tmp, fps=25, base=90000):
    """{tmp}: FFmpeg's raw MPEG-2 video (no B pictures); {out}: its MPEG
    Layer II sound, replaced by the .pva."""
    with open(tmp, "rb") as f:
        pictures = _mpeg2_frames(f.read())
    with open(out, "rb") as f:
        sound = _mp2_frames(f.read())
    if not pictures or not sound:
        raise ValueError("FFmpeg wrote no MPEG-2 pictures or no Layer II frames")
    items = []                                                   # (time, stream, has its time, payload)
    for i, pic in enumerate(pictures):
        pts = base + i * 90000 // fps
        for k in range(0, len(pic), PVA_MAX_PAYLOAD - 4):
            items.append((pts, 1, k == 0, (struct.pack(">I", pts) if k == 0 else b"") + pic[k:k + PVA_MAX_PAYLOAD - 4]))
    for i, frame in enumerate(sound):
        pts = base + i * 1152 * 90000 // 48000
        pes = b"\x80\x80\x05" + _pes_pts(pts) + frame
        items.append((pts, 2, False, b"\0\0\x01\xc0" + struct.pack(">H", len(pes)) + pes))
    items.sort(key=lambda t: (t[0], t[1]))
    counters, body = {1: 0, 2: 0}, bytearray()
    for _, stream, timed, payload in items:
        body += (b"AV" + bytes([stream, counters[stream] & 0xFF, 0x55, 0x10 if timed else 0])
                 + struct.pack(">H", len(payload)) + payload)
        counters[stream] += 1
    with open(out, "wb") as f:
        f.write(bytes(body))


# Amiga IFF sound (.8svx, .svx, .iff, and .16sv for 16 bits), as FFmpeg's
# iff.c reads it: FORM, 8SVX or 16SV, then chunks: VHDR (the samples played
# once, the samples of the loop, a cycle's samples, the rate, octaves, the
# compression, the volume), NAME, CHAN (6: stereo, each channel's samples
# whole, left then right), BODY. 8SVX is signed 8-bit, or Fibonacci-delta
# packed (compression 1): each channel two bytes (a pad, the first value),
# then a 4-bit step a sample from the table below (Deluxe Sound's packing),
# two to a byte, the high nibble first, as EA's 8SVX specification unpacks
# them (D1Unpack: "high nybble then low nybble", in a byte that wraps) and
# real files hold them. FFmpeg's 8svx.c reads each byte's low nibble first
# (and clips where the specification wraps): it plays such files with a
# small error, which the tone's slow steps keep small (28 dB SNR here).
FIB_STEPS = [-34, -21, -13, -8, -5, -3, -2, -1, 0, 1, 2, 3, 5, 8, 13, 21]


def _fib_delta(values):
    """Signed 8-bit values packed by Fibonacci deltas, as the 8SVX
    specification unpacks them. No step leaves -128..127, so the
    specification's wrapping sum and FFmpeg's clipped one agree on it."""
    acc = values[0]
    out = bytearray([0, values[0] & 0xFF])
    nibbles = []
    for v in values:
        k = min((k for k in range(16) if -128 <= acc + FIB_STEPS[k] <= 127),
                key=lambda k: abs(acc + FIB_STEPS[k] - v))
        acc += FIB_STEPS[k]
        nibbles.append(k)
    if len(nibbles) % 2:
        nibbles.append(8)                                    # a zero step
    out += bytes(nibbles[i] << 4 | nibbles[i + 1] for i in range(0, len(nibbles), 2))
    return bytes(out)


def iff_sound(seconds, rate, tones, bits=8, packed=False):
    chans = [_tone(rate, seconds, freq, amp) for freq, amp in tones]
    if bits == 16:
        body = b"".join(struct.pack(f">{len(c)}h", *c) for c in chans)
    elif packed:
        body = b"".join(_fib_delta([v >> 8 for v in c]) for c in chans)
    else:
        body = b"".join(bytes((v >> 8) & 0xFF for v in c) for c in chans)
    vhdr = struct.pack(">IIIHBBI", len(chans[0]), 0, 32, rate, 1, 1 if packed else 0, 0x10000)
    chunks = b"VHDR" + struct.pack(">I", len(vhdr)) + vhdr + b"NAME" + struct.pack(">I", 4) + b"sine"
    if len(chans) == 2:
        chunks += b"CHAN" + struct.pack(">II", 4, 6)
    chunks += b"BODY" + struct.pack(">I", len(body)) + body + bytes(len(body) & 1)
    return b"FORM" + struct.pack(">I", 4 + len(chunks)) + (b"16SV" if bits == 16 else b"8SVX") + chunks


def wrap_bw64(out, tmp):
    """{tmp}: FFmpeg's RF64 WAV (-rf64 always); {out}: the same as BW64
    (ITU-R BS.2088: RF64's layout under its own name, as Dolby Atmos and
    other ADM tools write it)."""
    with open(tmp, "rb") as f:
        data = bytearray(f.read())
    if data[:4] != b"RF64" or data[12:16] != b"ds64":
        raise ValueError("FFmpeg wrote no RF64 with a ds64 chunk")
    data[:4] = b"BW64"
    with open(out, "wb") as f:
        f.write(bytes(data))


# Psion's voice notes (.wve: Series 3 and 5 organisers' Record), as FFmpeg's
# wvedec.c reads them: "ALawSoundFile**", a zero, 0F 10, the count of
# samples (big-endian), 00 00 00 01 and six zeros, then A-law at 8 kHz mono.
def wrap_wve(out, tmp):
    """{tmp}: FFmpeg's raw A-law, 8 kHz mono; {out}: replaced by the .wve."""
    with open(tmp, "rb") as f:
        alaw = f.read()
    with open(out, "wb") as f:
        f.write(b"ALawSoundFile**\0\x0f\x10" + struct.pack(">I", len(alaw)) + b"\0\0\0\x01" + bytes(6) + alaw)


# ---- the fifteenth group (17 December 2026) -------------------------------------

def _unsigned8(signed8):
    return bytes((b + 128) & 0xFF for b in signed8)


# TCB Tracker (.tcb, Atari ST, 1989: ModLand's and Fujiology's name for its
# songs), as libopenmpt reads it: "AN COOL.", the pattern count (32 bits),
# its tempo (speed 16 - tempo), 128 orders and their count; Amiga or PC
# periods; 16 sample names of 8 bytes and 16 pitch-bend values; 512-byte
# patterns of 2-byte cells (the note as octave and semitone, the sample and
# the effect: D ends the pattern); then the size of the rest, the samples'
# volumes and loop lengths (counted from their end), their offsets and
# lengths, and unsigned 8-bit samples. Tempo 10: speed 6 at 125 BPM, so 25
# rows last TRACKER_SECONDS.
def tcb_file():
    head = b"AN COOL." + struct.pack(">I", 1) + bytes([10, 0]) + bytes(128) + bytes([1, 0])
    head += struct.pack(">H", 1)                                    # Amiga periods
    head += b"sine    " + bytes(8) * 15 + bytes(32)
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                pattern += bytes([0x20 + NOTES[row // 8], 0x00])  # octave 2, sample 1, no effect
            elif ch == 1 and row == ROWS - 1:
                pattern += bytes([0, 0x0D])                       # end of the pattern, and of the song
            else:
                pattern += bytes(2)
    sample = _unsigned8(SINE8 * 4)
    volumes = bytes([127, 0]) + struct.pack(">H", len(sample) - len(SINE8)) + bytes(4) * 15   # loops all but its first cycle
    places = struct.pack(">II", 4 + 64 + 128, len(sample)) + bytes(8) * 15                     # from the size's start
    rest = volumes + places + sample
    return head + bytes(pattern) + struct.pack(">I", len(rest)) + rest


# EasyTrax (.etx, DOS, 1995), as libopenmpt reads it: "EASYTRAX 1.0", 01
# 00, the tempo (BPM), the last pattern, and where the orders (1024, FF
# ends them), the patterns, 128 sample headers and the samples are. Each
# pattern is 64 rows of 4 cells (note, volume 0-127, sample, unused); note FF
# on the first channel breaks the pattern after the row before. Samples are
# unsigned 8-bit. Speed 6 at 125 BPM: 25 rows last TRACKER_SECONDS.
def etx_file():
    orders = bytes([0]) + b"\xff" * 1023
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                pattern += bytes([24 + NOTES[row // 8], 127, 0, 0])   # 24: middle C
            elif ch == 0 and row == ROWS:
                pattern += bytes([0xFF, 0, 0, 0])
            else:
                pattern += bytes(4)
    sample = _unsigned8(SINE8 * 4)
    smp = b"sine".ljust(13, b"\0") + struct.pack("<IIIIbbB", 0, len(sample), 0, 8363, 0, 0, 0)
    empty = bytes(13) + struct.pack("<IIIIbbB", 0, 0, 0xFFFFFFFF, 8363, 0, 0, 0)
    order_at = 32
    pattern_at = order_at + len(orders)
    samples_at = pattern_at + len(pattern)
    data_at = samples_at + 128 * 32
    head = b"EASYTRAX 1.0\x01\x00" + bytes([125, 0]) + struct.pack("<IIII", order_at, pattern_at, samples_at, data_at)
    return head + orders + bytes(pattern) + smp + empty * 127 + sample


# Chuck Biscuits and Black Artist's module (.cba, Atari Falcon, 1993: the
# "Expoze" demo's), as libopenmpt reads it: "CBA", F9, the title, 1A, the
# message's length, channels, last pattern, orders, samples, speed, tempo,
# 32 pan positions and 255 orders; 48-byte sample headers (name, flags: 08
# loops, volume, rate, length, loop); patterns of 64 rows of 5-byte cells
# (sample, note: 49 is middle C, volume, MOD's effect plus one, its value);
# then delta-coded 8-bit samples. Speed 6 at 125 BPM: TRACKER_SECONDS.
def cba_file():
    sample = SINE8 * 4
    head = (b"CBA\xf9" + b"offered type test".ljust(32, b"\0") + b"\x1a" + struct.pack("<H", 0)
            + bytes([4, 0, 1, 1, 6, 125]) + bytes([0, 127, 127, 0]) + bytes(28) + bytes([0]) + b"\xff" * 254)
    smp = b"sine".ljust(32, b"\0") + struct.pack("<BBHIII", 0x08, 64, 8363, len(sample), 0, len(sample))
    pattern = bytearray()
    for row in range(64):
        for ch in range(4):
            if ch == 0 and row < ROWS and row % 8 == 0:
                pattern += bytes([1, 49 + NOTES[row // 8], 0, 0, 0])
            elif ch == 1 and row == ROWS - 1:
                pattern += bytes([0, 0, 0, 0x0D + 1, 0])          # D00: pattern break, the song ends
            else:
                pattern += bytes(5)
    deltas = bytes((sample[i] - (sample[i - 1] if i else 0)) & 0xFF for i in range(len(sample)))
    return head + smp + bytes(pattern) + deltas


# CDFM Composer 670 (.c67, DOS, 1994: demos' songs for the Gravis and
# Sound Blaster), as libopenmpt reads it: no tag; the speed, the restart
# order, 32 sample names (13 bytes, the last a zero), their lengths and
# loops, 32 OPL instrument names and registers (left empty here), 256
# orders; then 128 pattern offsets and lengths (every one must be sound,
# so all point at the one pattern) and the patterns: commands 0-3 a note
# on a sample channel (octave and note, sample and volume), 40 skips rows,
# 60 ends the pattern after the row before. Then unsigned 8-bit samples.
# The tempo is 143 BPM: speed 7 makes 25 rows last C67_SECONDS.
C67_SPEED = 7
C67_SECONDS = ROWS * C67_SPEED * 2.5 / 143


def c67_file():
    sample = _unsigned8(SINE8 * 4)
    head = (bytes([C67_SPEED, 0]) + b"sine".ljust(13, b"\0") + bytes(13) * 31
            + struct.pack("<IIII", 0, len(sample), 0, len(sample)) + bytes(16) * 31
            + bytes(13) * 32 + bytes(11) * 32 + bytes([0]) + b"\xff" * 255)
    pattern = bytearray()
    for i, note in enumerate(NOTES):
        pattern += bytes([0, 0x20 + note, 0x0F])                  # channel 0: middle C up, sample 1, full volume
        pattern += bytes([0x40, 8 if i < 3 else 1])                # 8 rows on (row 25 after the last)
    pattern += bytes([0x60])
    places = struct.pack("<128I", *([0] * 128)) + struct.pack("<128I", *([len(pattern)] * 128))
    return head + places + bytes(pattern) + sample


# FM Tracker (.fmt, DOS, 1990s: Davey W Taylor's AdLib tracker), as
# libopenmpt reads it: "FMTracker", 01 01, the tracker's and the song's
# names, 8 channels each with a name and its OPL instrument (11 registers),
# the last row, order and pattern; then the orders, each order's ticks a
# row (1-8, at 18.2 a second), the patterns' numbers, and each pattern
# channel by channel: 2-97 a note, 1 a cut, 0 nothing, 80 + n skips n more
# rows. The instrument: carrier and modulator at the note's frequency,
# held, the modulator almost silent, so it sounds near a sine. 2 ticks a
# row: 27 rows last FMT_SECONDS.
FMT_TICKS = 2
FMT_ROWS = 27
FMT_SECONDS = FMT_ROWS * FMT_TICKS / 18.2
OPL_SINE = bytes([0x21, 0x21, 0x3F, 0x00, 0xF0, 0xF0, 0x0F, 0x0F, 0, 0, 0])


def fmt_file():
    head = (b"FMTracker\x01\x01" + b"FM Tracker".ljust(20, b"\0") + b"offered type test".ljust(32, b"\0")
            + b"sine".ljust(8, b"\0") + OPL_SINE + bytes(19) * 7 + bytes([FMT_ROWS - 1, 0, 0]))
    body = bytearray([0, FMT_TICKS, 0])                           # orders, ticks, pattern numbers
    for i, note in enumerate(NOTES):                              # channel 0: a note every 8 rows
        body += bytes([49 + note])                               # 49: middle C
        body += bytes([0x80 | (6 if i < 3 else FMT_ROWS - 26)])  # 7 rows on (the rest after the last)
    body += bytes([0x80 | (FMT_ROWS - 1)]) * 7                    # the other channels: nothing
    return head + bytes(body)


# PumaTracker (.puma, Amiga, 1990), as libopenmpt reads it: the song's
# name, the last order, the pattern and instrument counts, 10 samples'
# offsets and lengths (none here); each order's 4 channels (pattern,
# instrument and note transpose) and speed; "patt" and each pattern's
# 32 rows as 4-byte cells (note times 2, instrument, effect value, the
# rows it lasts), "patt"; each instrument's "inst" volume script and
# "insf" pitch script, "inst". The instrument plays Puma's first built-in
# 32-byte waveform (looped) at volume 64 and holds it (the script jumps
# back to its ramp). Speed 5 at 50 Hz: 32 rows last PUMA_SECONDS.
PUMA_SPEED = 5
PUMA_SECONDS = 32 * PUMA_SPEED / 50


def puma_file():
    order = bytes([0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0]) + bytes([PUMA_SPEED, 0])   # channel 1 plays pattern 0
    patterns = bytearray(b"patt")
    for note in NOTES:
        patterns += bytes([(49 + note) * 2, 1, 0, 8])            # 49: middle C; 8 rows each
    patterns += b"patt" + bytes([0, 0, 0, 32]) + b"patt"            # pattern 1: silence
    instrument = (b"inst" + bytes([0xC0, 10, 0, 0, 0xA0, 64, 64, 1, 0xB0, 4, 0, 0])
                  + b"insf" + bytes([0xE0, 0, 0, 0]) + b"inst")
    head = b"offered test" + struct.pack(">HHHH", 0, 2, 1, 0) + bytes(60)
    return head + order + bytes(patterns) + instrument


# Face The Music (.ftm, Amiga, 1990s), as libopenmpt reads it: "FTMN",
# version 3, the sample count, measures, its timer (1777517 / timer BPM),
# key, the channels playing, global volume, flags (01: samples inside),
# ticks a row and rows a measure (96 / ticks), title, artist, effects; the
# samples' names; then for each of 8 channels its usual gap (rows) and its
# events (2 bytes: instrument and note, 13 is middle C; F0 sets the next
# gap); then each sample's loop start and length (words) and its signed
# 8-bit data. Timer 11109 is 160 BPM: 2 measures of 16 rows at 6 ticks
# last FTM_SECONDS.
FTM_TIMER = 11109
FTM_SECONDS = 32 * 6 * 2.5 / (1777517.482 / FTM_TIMER)


def ftm_file():
    sample = SINE8 * 4
    head = (b"FTMN" + bytes([3, 1]) + struct.pack(">HH", 2, FTM_TIMER) + bytes([0, 0xFF, 63, 0x01, 6, 16])
            + b"offered type test".ljust(32, b"\0") + b"video player check".ljust(32, b"\0") + bytes(2))
    events = bytes([0xF0, 0x00])                                  # no gap before the first note
    for note in NOTES:
        events += bytes([0x00, 0x40 | (13 + note)])               # instrument 1
    channels = struct.pack(">HI", 7, len(events)) + events + struct.pack(">HI", 0, 0) * 7
    return (head + b"sine".ljust(32, b"\0") + channels
            + struct.pack(">HH", 0, len(sample) // 2) + sample)


# Graoumf Tracker (.gtk, Atari Falcon, 1990s: the GT2 tracker's first
# format), as libopenmpt reads it: "GTK", version 4, the song's name, a
# comment, sample, row, channel and order counts, the restart order; 64-byte
# sample headers (name, panning, bytes a sample, rate, length, loop,
# volume, finetune); 256 orders (16 bits); patterns of 5-byte cells (note:
# 48 is middle C, sample, effect, its value, volume); signed big-endian
# samples. A 25-row pattern at speed 6 and 125 BPM: TRACKER_SECONDS.
def gtk_file():
    sample = SINE8 * 4
    head = (b"GTK" + bytes([4]) + b"offered type test".ljust(32, b" ") + b" " * 160
            + struct.pack(">HHHHH", 1, ROWS, 4, 1, 0))
    smp = (b"sine".ljust(28, b" ") + bytes(14) + struct.pack(">hHH", -1, 1, 8363)
           + struct.pack(">IIIHh", len(sample), 0, len(sample), 256, 0))
    pattern = bytearray()
    for row in range(ROWS):
        for ch in range(4):
            pattern += bytes([48 + NOTES[row // 8], 1, 0, 0, 255]) if ch == 0 and row % 8 == 0 else bytes(5)
    return head + smp + bytes(512) + bytes(pattern) + sample


# Vision Research's Phantom high-speed cameras' films (.cine), as FFmpeg's
# cinedec.c reads them: "CI", the header's size (44), compression (0:
# uncompressed), version 1, the frame count, where the bitmap header, the
# SETUP block and the frames' offsets are, a trigger time; a Windows
# BITMAPINFOHEADER (24 bits: BGR); the SETUP block ("ST" and its length at
# 140, then the flip flag, the frame rate, the colour filter and bits a
# pixel where Phantom's own files have them); the frames' offsets (64
# bits); each frame its annotation's size (8: none) and its size, then BGR
# rows, bottom row first, as Phantom's colour cameras save them.
def wrap_cine(out, tmp, w=160, h=120, fps=25):
    """{tmp}: FFmpeg's raw RGB24 pictures; {out}: the .cine."""
    with open(tmp, "rb") as f:
        raw = f.read()
    size = w * h * 3
    frames = [raw[i:i + size] for i in range(0, len(raw) - size + 1, size)]
    if not frames:
        raise ValueError("FFmpeg wrote no pictures")
    setup_at = 44 + 40
    setup = bytearray(6888)                                       # to the crop fields, the last FFmpeg reads
    struct.pack_into("<HH", setup, 140, 0x5453, len(setup))
    struct.pack_into("<I", setup, 760, 0)                         # bFlipV 0: bottom row first
    struct.pack_into("<I", setup, 768, fps)                       # FrameRate
    struct.pack_into("<I", setup, 808, 0)                         # CFA: none, colour already
    struct.pack_into("<I", setup, 896, 8)                         # RealBPP
    offsets_at = setup_at + len(setup)
    first = offsets_at + 8 * len(frames)
    head = (b"CI" + struct.pack("<HHH", 44, 0, 1)
            + struct.pack("<iIiIIII", 0, len(frames), 0, len(frames), 44, setup_at, offsets_at) + bytes(8))
    bitmap = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, size, 0, 0, 0, 0)
    body, offsets = bytearray(), []
    for frame in frames:
        offsets.append(first + len(body))
        bgr = bytearray(size)
        for r in range(h):                                        # bottom row first, BGR
            row = frame[(h - 1 - r) * w * 3:(h - r) * w * 3]
            bgr[r * w * 3:(r + 1) * w * 3] = bytes(row[i + 2 - 2 * (i % 3)] for i in range(len(row)))
        body += struct.pack("<II", 8, size) + bgr
    with open(out, "wb") as f:
        f.write(head + bitmap + bytes(setup) + struct.pack(f"<{len(offsets)}Q", *offsets) + bytes(body))


# ---- the sixteenth group (17 December 2026) -------------------------------------

# Vivo (.viv, .vivo: VivoActive's web films, 1996-1998), as FFmpeg's vivo.c
# reads it: packets, each led by a byte of its type (high nibble) and a
# sequence number (low), with 82 before that byte where a length follows
# it (one or two 7-bit bytes). Type 0 is the text header: "\r\n", then
# "Key:Value" lines, each ended by "\r\n" ("Version:Vivo/1.00" picks H.263
# and G.723.1 at 8 kHz; "Duration" in milliseconds; "FPS"). A picture is
# 128-byte type-1 packets and a last type-2 packet with its length, all
# with the picture's number; packets of one type and number that follow
# each other are one picture. Sound is 24-byte G.723.1 frames (30 ms), as
# type-4 packets, each with the next number so that none joins the one
# before; each picture's sound follows it.
def wrap_vivo(out, tmp, fps=15, w=176, h=144, time_units=False):
    """{tmp}: FFmpeg's raw H.263 (QCIF); {out}: its G.723.1 frames (6.3
    kbit/s), replaced by the .viv. `time_units`: the frame rate stated
    twice, also as "TimeUnitNumerator" (in thousandths) and
    "TimeUnitDenominator" before "FPS", as FFmpeg prefers it: FFmpeg 6.1
    (Ubuntu 24.04) misreads "FPS" and plays the pictures at 25 a second,
    while every FFmpeg reads the time units right (tests/data's longer
    Vivo film, which the tests time)."""
    with open(tmp, "rb") as f:
        h263 = f.read()
    with open(out, "rb") as f:
        g723 = f.read()
    starts = [i for i in range(len(h263) - 2) if h263[i] == 0 and h263[i + 1] == 0 and h263[i + 2] & 0xFC == 0x80]
    pictures = [h263[a:b] for a, b in zip(starts, starts[1:] + [len(h263)])]
    frames = [g723[i:i + 24] for i in range(0, len(g723) - 23, 24)]
    if not pictures or len(frames) * 0.03 < len(pictures) / fps:
        raise ValueError("FFmpeg wrote no pictures, or too little sound")

    def coded(n):
        return bytes([n]) if n < 128 else bytes([0x80 | n >> 7, n & 0x7F])
    text = ("\r\nVersion:Vivo/1.00\r\nSystemVersion:VivoActive Producer 1.0\r\n"
            f"Width:{w}\r\nHeight:{h}\r\n"
            + (f"TimeUnitNumerator:1000\r\nTimeUnitDenominator:{fps}\r\n" if time_units else "")
            + f"FPS:{fps}.000\r\nDuration:{len(pictures) * 1000 // fps}\r\n"
            "SamplingFrequency:8000\r\n\r\n").encode()
    body = bytearray([0x00]) + coded(len(text)) + text
    sent = 0
    for k, picture in enumerate(pictures):
        for at in range(0, len(picture), 128):
            piece = picture[at:at + 128]
            if at + 128 < len(picture):
                body += bytes([0x10 | k & 15]) + piece
            else:
                body += bytes([0x82, 0x20 | k & 15]) + coded(len(piece)) + piece
        while sent < len(frames) and sent * 0.03 < (k + 1) / fps:
            body += bytes([0x40 | sent & 15]) + frames[sent]
            sent += 1
    for frame in frames[sent:]:
        body += bytes([0x40 | sent & 15]) + frame
        sent += 1
    with open(out, "wb") as f:
        f.write(bytes(body))


# Digital Symphony (.dsym, Acorn Archimedes, 1990s), as libopenmpt's
# Load_dsym.cpp reads it: its 8-byte mark, version 1, the channel, order and
# track counts, the length of the text after the samples (24 bits); for
# each of 63 samples a name length (80: no sample) and its length in words
# (24 bits); the song's name after its length, 8 bytes of commands allowed
# (all here); the orders (a packing byte, 0: none, then each channel's
# track, 16 bits: one past the last is no track), the tracks (a packing
# byte, then 64 rows of 4-byte cells: note in 6 bits, 13 is MOD's C-2;
# sample in 6; command in 6, 0D a pattern break; value in 12), then each
# sample's name, loop start and length (words), volume, finetune, packing
# (2: signed 8-bit) and data. Speed 6 at 125 BPM: TRACKER_SECONDS.
def dsym_file():
    def u24(n):
        return struct.pack("<I", n)[:3]
    sample = SINE8 * 4
    head = b"\x02\x01\x13\x13\x14\x12\x01\x0b" + bytes([1, 4]) + struct.pack("<HH", 1, 1) + u24(0)
    samples = bytes([4]) + u24(len(sample) // 2) + bytes([0x80]) * 62
    title = b"offered type test"
    orders = bytes([0]) + struct.pack("<4H", 0, 1, 1, 1)               # channel 1 plays track 0
    track = bytearray()
    for row in range(64):
        cell = bytearray(4)
        if row < ROWS and row % 8 == 0:
            cell[0] = (13 + NOTES[row // 8]) | 1 << 6                  # sample 1 (its low bits)
        if row == ROWS - 1:
            cell[1] |= (0x0D & 3) << 6                                 # 0D: pattern break, the song ends
            cell[2] |= 0x0D >> 2
        track += cell
    smp = b"sine" + u24(0) + u24(len(sample) // 2) + bytes([64, 0, 2]) + sample
    return (head + samples + bytes([len(title)]) + title + b"\xff" * 8 + orders
            + bytes([0]) + bytes(track) + smp)


# ---- the seventeenth group (17 December 2026) -----------------------------------

# Ogg pages (RFC 3533): "OggS", version 0, flags (1: continues a packet, 2:
# first page of a stream, 4: last), the granule position, the stream's
# serial number, the page's number in its stream, a CRC-32 of the page with
# this field zero (polynomial 04C11DB7, not reflected, starting at 0), the
# count of lacing values and the values (a packet ends at one under 255).
def _ogg_crc(data):
    crc = 0
    for byte in data:
        crc ^= byte << 24
        for _ in range(8):
            crc = (crc << 1) ^ 0x04C11DB7 if crc & 0x80000000 else crc << 1
        crc &= 0xFFFFFFFF
    return crc


def _ogg_page(flags, granule, serial, number, packet):
    """One page holding one whole packet (at most 255 * 255 bytes)."""
    lacing = bytes([255] * (len(packet) // 255) + [len(packet) % 255])
    page = bytearray(b"OggS" + struct.pack("<BBqIII", 0, flags, granule, serial, number, 0)
                     + bytes([len(lacing)]) + lacing + packet)
    page[22:26] = struct.pack("<I", _ogg_crc(page))
    return bytes(page)


def _ogg_pages(data):
    """The pages of an Ogg file: (serial, flags, packets ended on it, bytes)."""
    pages, at = [], 0
    while at < len(data):
        if data[at:at + 4] != b"OggS":
            raise ValueError(f"no Ogg page at byte {at}")
        flags, serial, count = data[at + 5], struct.unpack_from("<I", data, at + 14)[0], data[at + 26]
        lacing = data[at + 27:at + 27 + count]
        end = at + 27 + count + sum(lacing)
        pages.append((serial, flags, sum(1 for n in lacing if n < 255), data[at:end]))
        at = end
    return pages


# Annodex (.axa, .axv: annodex.net's names for Ogg sound and film, 2005-2008,
# which freedesktop.org's shared MIME database and Python's mimetypes still
# give): Ogg with an Ogg Skeleton 3.0 stream (xiph.org's Ogg Skeleton spec),
# as Annodex's tools wrote it. The skeleton's first page, its "fishead"
# packet, comes before every other stream's first page; one "fisbone" packet
# for each stream, with that stream's serial number, header count, granule
# rate and Content-Type, comes after all their first pages; the skeleton's
# empty last page follows every stream's headers. FFmpeg reads the skeleton
# as a data stream (oggparseskeleton.c), which mpv leaves alone.
#
# An Annodex file of its own (.anx: freedesktop.org's application/annodex)
# carries a CMML stream too (cmml=True): its text track, as annodex.net's
# CMML spec has it: a first page of "CMML\0\0\0\0", version 2.0, a granule
# rate of 1000 a second and no shift, then its XML preamble and <head> as
# two more headers, and a <clip> at its start. freedesktop.org's database
# knows an Annodex file by that first packet within 512 bytes of the
# skeleton's. FFmpeg has no reader of CMML: it lists the stream as of
# no known kind, which mpv leaves alone.
def wrap_annodex(out, tmp, cmml=False):
    """{tmp}: FFmpeg's Ogg (Vorbis, or Theora and Vorbis); {out}: that Ogg
    with a skeleton (and with cmml, a CMML stream), replacing it."""
    with open(tmp, "rb") as f:
        pages = _ogg_pages(f.read())
    bos = [p for p in pages if p[1] & 2]
    rest = [p for p in pages if not p[1] & 2]
    skeleton = 0x0A0D0A0D
    fishead = (b"fishead\0" + struct.pack("<HHqqqq", 3, 0, 0, 1000, 0, 1000) + bytes(20))
    bones = []
    text = []
    if cmml:
        serial = 0x434D4D4C
        ident = b"CMML\0\0\0\0" + struct.pack("<HHqqB", 2, 0, 1000, 1, 0)
        bos = [(serial, 2, 1, _ogg_page(2, 0, serial, 0, ident))] + bos
        text = [_ogg_page(0, 0, serial, 1, b'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'),
                _ogg_page(0, 0, serial, 2, b"<head><title>Sample</title></head>"),
                _ogg_page(0, 0, serial, 3, b'<clip id="start" start="npt:0"><desc>Sample</desc></clip>'),
                _ogg_page(4, 0, serial, 4, b"")]
        bones.append(b"fisbone\0" + struct.pack("<IIIqqqIB3x", 44, serial, 3, 1000, 1, 0, 0, 0)
                     + b"Content-Type: text/x-cmml\r\n")
    for serial, _, _, page in bos:
        if page[27 + page[26]:].startswith(b"CMML"):
            continue
        packet = page[27 + page[26]:]
        if packet[1:7] == b"vorbis":
            rate, kind, headers, preroll, shift = struct.unpack_from("<I", packet, 12)[0], b"audio/vorbis", 3, 2, 0
            num, den = rate, 1
        elif packet[1:7] == b"theora":
            num, den = struct.unpack_from(">II", packet, 22)
            kind, headers, preroll, shift = b"video/theora", 3, 0, (packet[40] & 3) << 3 | packet[41] >> 5
        else:
            raise ValueError("a stream neither Vorbis nor Theora")
        bones.append(b"fisbone\0" + struct.pack("<IIIqqqIB3x", 44, serial, headers, num, den, 0, preroll, shift)
                     + b"Content-Type: " + kind + b"\r\n")
    # The pages that end each stream's header packets (3 each): the skeleton
    # ends after the last of them.
    seen, last_header = {}, 0
    for i, (serial, _, ended, _) in enumerate(rest):
        if seen.get(serial, 1) < 3:
            last_header = i + 1
        seen[serial] = seen.get(serial, 1) + ended
    body = _ogg_page(2, 0, skeleton, 0, fishead) + b"".join(p[3] for p in bos)
    body += b"".join(_ogg_page(0, 0, skeleton, 1 + i, bone) for i, bone in enumerate(bones))
    body += b"".join(p[3] for p in rest[:last_header]) + b"".join(text)
    body += _ogg_page(4, 0, skeleton, 1 + len(bones), b"")
    body += b"".join(p[3] for p in rest[last_header:])
    with open(out, "wb") as f:
        f.write(body)


# OggMod (.oxm: the FastTracker 2 modules OggMod packs, its samples in Ogg
# Vorbis), as libopenmpt's Load_xm.cpp reads it: an XM whose sample's data is
# its length unpacked (32 bits), then an Ogg Vorbis stream of it, the
# sample header's length counting both. Here the XM sample above, 64 times
# over (2048 bytes, a whole loop), at 8363 a second, C-4's rate.
OXM_SINE = SINE8 * 64


def oxm_sine(out, tmp):
    """{tmp}: the sample's signed 8-bit bytes, for FFmpeg to pack."""
    with open(tmp, "wb") as f:
        f.write(OXM_SINE)


def wrap_oxm(out, tmp):
    """{out}: FFmpeg's Ogg Vorbis of the sample, replaced by the .oxm."""
    with open(out, "rb") as f:
        vorbis = f.read()
    with open(out, "wb") as f:
        f.write(xm_file(OXM_SINE, struct.pack("<I", len(OXM_SINE)) + vorbis))


# Ensoniq PARIS (.fap: the PARIS workstation's sound files in their
# little-endian form; .paf, the big-endian one, is genealogy files' name
# too), as FFmpeg's epafdec.c reads it: "fap ", a zero, 1 (little-endian),
# the rate, the coding (0: 16-bit PCM), the channel count, then the sound
# from byte 2048.
def wrap_fap(out, tmp, rate=44100, channels=2):
    """{tmp}: FFmpeg's 16-bit little-endian PCM; {out}: the .fap."""
    with open(tmp, "rb") as f:
        pcm = f.read()
    head = b"fap " + struct.pack("<IIIII", 0, 1, rate, 0, channels)
    with open(out, "wb") as f:
        f.write(head.ljust(2048, b"\0") + pcm)


# SBaGen (.sbg: the binaural-beat generator's sequence files, read by FFmpeg's
# sbgdec.c, which plays them through its wave synthesizer): text. "-SE" ends
# the sequence at its last time; a tone set is a carrier in Hz, the beat
# between the ears ("+" raises the right ear's tone, the left's falls as
# much) and an amplitude in percent; "-" is silence. Here a 300 Hz tone
# beating at 8 Hz, at 50%, for SOUND_SECONDS.
def sbg_file(seconds):
    whole = int(seconds)
    return ("## Video Player's format check: a 300 Hz tone, beating at 8 Hz\n"
            "-SE\n"
            "tone: 300+8/50\n"
            "off: -\n"
            "NOW tone\n"
            f"+00:00:{whole:02d} == off\n").encode()


# ---- the nineteenth group (18 December 2026) -----------------------------------
# Nullsoft Streaming Audio (.nsa: Winamp's name for NSV with no picture),
# as wrap_nsv() writes NSV: an NSVf file header, then one chunk per
# 1/25 s, "NSVs" with the stream formats ("NONE" for the picture) once a
# second and 0xBEEF on the others, each carrying that time's MP3 bytes.
def mp3_frame_count(data):
    """The count of MPEG-1 Layer III frames in `data` (CBR, no tag)."""
    rates = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320]
    count, i = 0, 0
    while i + 4 <= len(data) and data[i] == 0xFF and (data[i + 1] & 0xFE) == 0xFA:
        rate = rates[data[i + 2] >> 4] * 1000
        hz = [44100, 48000, 32000][(data[i + 2] >> 2) & 3]
        i += 144 * rate // hz + ((data[i + 2] >> 1) & 1)
        count += 1
    if i != len(data):
        raise ValueError("not a plain MPEG-1 Layer III stream")
    return count


def wrap_nsa(out, tmp, fps=25, rate=44100):
    """{out}: FFmpeg's MP3, replaced by the .nsa."""
    with open(out, "rb") as f:
        mp3 = f.read()
    chunks = max(1, round(mp3_frame_count(mp3) * 1152 * fps / rate))
    body = bytearray()
    for i in range(chunks):
        sound = mp3[len(mp3) * i // chunks:len(mp3) * (i + 1) // chunks]
        if i % fps == 0:
            body += b"NSVs" + b"NONE" + b"MP3 " + struct.pack("<HHBh", 0, 0, fps, 0)
        else:
            body += b"\xef\xbe"
        body += bytes([0]) + struct.pack("<HH", 0, len(sound)) + sound
    head = b"NSVf" + struct.pack("<IIIIII", 28, 28 + len(body), chunks * 1000 // fps, 0, 0, 0)
    with open(out, "wb") as f:
        f.write(head + bytes(body))


# Sega's Sofdec films (.sfd: CRI's film scenes of Dreamcast, PlayStation 2,
# GameCube and PC games, MPC-BE's name for them): an MPEG-1 system stream
# whose sound is CRI's ADX in MPEG audio's packets (stream C0), its header
# first. FFmpeg's mpeg.c takes such packets for ADX once a private stream 2
# packet that says "Sofdec" has come, as real files carry one at their
# start ("SofdecStream" and CRI's copyright). Here FFmpeg's MPEG-1 system
# stream of the picture alone, with a packet of ADX after every few of its
# packs, each stamped with its first sample's time.
def _ts5(marker, t):
    return bytes([(marker << 4) | (((t >> 30) & 7) << 1) | 1, (t >> 22) & 0xFF, (((t >> 15) & 0x7F) << 1) | 1,
                  (t >> 7) & 0xFF, ((t & 0x7F) << 1) | 1])


def wrap_sfd(out, tmp, rate=44100, channels=2):
    """{tmp}: FFmpeg's MPEG-1 system stream, no sound; {out}: its ADX, replaced by the .sfd."""
    with open(tmp, "rb") as f:
        video = f.read()
    with open(out, "rb") as f:
        adx = f.read()
    if not video.startswith(b"\x00\x00\x01\xba") or adx[:2] != b"\x80\x00":
        raise ValueError("FFmpeg wrote no MPEG-1 system stream or no ADX file")
    end = b""
    if video.endswith(b"\x00\x00\x01\xb9"):
        video, end = video[:-4], video[-4:]
    starts = []
    at = video.find(b"\x00\x00\x01\xba")
    while at >= 0:
        starts.append(at)
        at = video.find(b"\x00\x00\x01\xba", at + 4)
    packs = [video[a:b] for a, b in zip(starts, starts[1:] + [len(video)])]
    # The picture's first time (its first packet's PTS), where the sound starts too.
    first = packs[0]
    q = first.find(b"\x00\x00\x01\xe0") + 6
    while first[q] == 0xFF:
        q += 1
    if first[q] & 0xC0 == 0x40:
        q += 2
    t0 = (((first[q] >> 1) & 7) << 30 | first[q + 1] << 22 | (first[q + 2] >> 1) << 15 | first[q + 3] << 7
          | first[q + 4] >> 1)
    start = struct.unpack(">H", adx[2:4])[0] + 4
    head, frames = adx[:start], adx[start:]
    unit = 18 * channels                                   # 32 samples of each channel
    chunks, pos = [(0, head)], 0
    while pos < len(frames):
        piece = frames[pos:pos + 56 * unit]
        chunks.append((pos // unit * 32, piece))
        pos += len(piece)

    def audio(sample, data):
        header = b"\x40\x20" + _ts5(2, t0 + 90000 * sample // rate)   # buffer size, PTS
        return b"\x00\x00\x01\xc0" + struct.pack(">H", len(header) + len(data)) + header + data

    mark = (b"SofdecStream        " + b"(c)CRI").ljust(64, b"\0")
    body, sent = bytearray(), 0
    for i, pack in enumerate(packs):
        # The pack header is 12 bytes in MPEG-1; the mark right after the first.
        body += pack[:12] + b"\x00\x00\x01\xbf" + struct.pack(">H", len(mark)) + mark + pack[12:] if i == 0 else pack
        while sent < len(chunks) and sent * len(packs) <= (i + 1) * len(chunks):
            body += pack[:12] + audio(*chunks[sent])
            sent += 1
    with open(out, "wb") as f:
        f.write(bytes(body) + end)


# DTS in WAV (.dtswav: Windows Media Player's name for a DTS CD's tracks
# copied as WAV): a 16-bit stereo 44.1 kHz WAV whose "PCM" is DTS, 14 bits
# of the stream in each 16-bit sample (sign-extended, little-endian), as DTS
# CDs hold it, each frame of 512 samples filling its 2048 bytes (zeros after
# the frame), so the WAV's length is the sound's. FFmpeg's wavdec.c finds
# the DTS in the samples and plays it.
def wrap_dtswav(out, tmp):
    """{tmp}: FFmpeg's DTS (512-sample frames, 44.1 kHz stereo); {out}: the .dtswav."""
    with open(tmp, "rb") as f:
        dts = f.read()
    body, i = bytearray(), 0
    while i + 10 <= len(dts):
        if dts[i:i + 4] != b"\x7f\xfe\x80\x01":
            raise ValueError("not DTS at byte %d" % i)
        size = (((dts[i + 5] & 3) << 12) | (dts[i + 6] << 4) | (dts[i + 7] >> 4)) + 1
        frame = dts[i:i + size]
        i += size
        bits = int.from_bytes(frame, "big") << (-len(frame) * 8 % 14)
        count = -(-len(frame) * 8 // 14)
        words = bytearray()
        for k in range(count - 1, -1, -1):
            w = (bits >> (14 * k)) & 0x3FFF
            words += struct.pack("<H", w | 0xC000 if w & 0x2000 else w)
        if len(words) > 2048:
            raise ValueError("a DTS frame too big for a CD's 512 samples")
        body += words + bytes(2048 - len(words))
    fmt = struct.pack("<HHIIHH", 1, 2, 44100, 176400, 4, 16)
    with open(out, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(body)) + b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt
                + b"data" + struct.pack("<I", len(body)) + bytes(body))
# ---- the twentieth group (18 December 2026) ------------------------------------
# SigmaTel's Motion Video (.smv: cheap MP3 and video players' films, as
# their makers' converters wrote them): a WAV of IMA ADPCM, then the
# header "SMV002000" and 24-bit little-endian values (the picture's width
# and height, the header's length in such values, 1, the size of each
# picture's block, frames a second, the frames in all, 1, 0, frames to a
# picture, four of 0x010101), then the pictures: JPEGs, each a few frames
# one under another, each block its 24-bit size, the JPEG and zeros up to
# the block's size, as FFmpeg's wavdec.c reads them (multimedia.cx's SMV
# page has the layout).
def _split_jpegs(data):
    out, at = [], 0
    while True:
        start = data.find(b"\xff\xd8", at)
        if start < 0:
            return out
        end = data.find(b"\xff\xd9", start)
        while end >= 0 and data[end + 2:end + 4] not in (b"\xff\xd8", b""):
            end = data.find(b"\xff\xd9", end + 2)
        if end < 0:
            raise ValueError("a JPEG with no end")
        out.append(data[start:end + 2])
        at = end + 2


def wrap_smv(out, tmp, width=128, height=96, rate=15, per=5):
    """{tmp}: FFmpeg's JPEGs, `per` frames one under another (tile=1x5); {out}: FFmpeg's IMA ADPCM WAV,
    replaced by the .smv."""
    with open(tmp, "rb") as f:
        jpegs = _split_jpegs(f.read())
    with open(out, "rb") as f:
        wav = f.read()
    if wav[:4] != b"RIFF" or wav[8:12] != b"WAVE" or not jpegs:
        raise ValueError("FFmpeg wrote no WAV or no JPEG")
    block = (max(len(j) for j in jpegs) + 3 + 511) // 512 * 512

    def u24(n):
        return struct.pack("<I", n)[:3]

    head = (b"SMV002000" + u24(width) + u24(height) + u24(16) + u24(1) + u24(block) + u24(rate)
            + u24(len(jpegs) * per) + u24(1) + u24(0) + u24(per) + u24(0x010101) * 4)
    body = b"".join((u24(len(j)) + j).ljust(block, b"\0") for j in jpegs)
    with open(out, "wb") as f:
        f.write(wav + head + body)


# ---- the twenty-first group (18 December 2026) ---------------------------------
# Game sound and film formats FFmpeg reads and seeks in, which no free tool
# writes: each is written here around FFmpeg's own sound and pictures, the
# ADPCM coded by choosing, sample by sample, the code whose decoding (as
# FFmpeg's adpcm.c decodes it, from the same state) comes nearest the sound.
def _s16(path):
    """The signed 16-bit little-endian samples in the file at `path`."""
    with open(path, "rb") as f:
        data = f.read()
    return list(struct.unpack("<%dh" % (len(data) // 2), data[:len(data) // 2 * 2]))


# Yamaha's ADPCM as the Dreamcast's AICA chip plays it (FFmpeg's
# adpcm_yamaha_expand_nibble()): a step that grows or shrinks with each code.
_YAMAHA_DIFF = [1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15]
_YAMAHA_SCALE = [230, 230, 230, 230, 307, 409, 512, 614] * 2


def _yamaha_codes(samples):
    """The 4-bit codes for `samples`, from the decoder's first state."""
    codes, pred, step = [], 0, 127
    for x in samples:
        best = None
        for n in range(16):
            d = step * _YAMAHA_DIFF[n]
            p = max(-32768, min(32767, pred + int(d / 8)))   # C's division, toward zero
            if best is None or abs(p - x) < best[0]:
                best = (abs(p - x), n, p)
        _, n, pred = best
        step = max(127, min(24576, (step * _YAMAHA_SCALE[n]) >> 8))
        codes.append(n)
    return codes


# Sega's Dreamcast streams (.str: FFmpeg's dcstr.c, "Sega Stream" at byte
# 213 of a 2 KB header): the channel count, rate, codec 4 (AICA ADPCM),
# each channel's bytes per block, the length in samples and a multiplier
# of the channels; then blocks of each channel's codes in turn, two to a
# byte, the first in the low nibble.
def wrap_dcstr(out, tmp, rate=44100, channels=2, align=0x400):
    """{tmp}: FFmpeg's 16-bit stereo PCM; {out}: the .str."""
    pcm = _s16(tmp)
    per = align * 2                                       # samples of a channel in a block
    blocks = len(pcm) // channels // per
    codes = [_yamaha_codes(pcm[c::channels][:blocks * per]) for c in range(channels)]
    body = bytearray()
    for b in range(blocks):
        for c in range(channels):
            run = codes[c][b * per:(b + 1) * per]
            body += bytes(run[i] | run[i + 1] << 4 for i in range(0, per, 2))
    head = struct.pack("<7I", channels, rate, 4, align, 0, blocks * per, 1).ljust(213, b"\0") + b"Sega Stream"
    with open(out, "wb") as f:
        f.write(head.ljust(0x800, b"\0") + bytes(body))


# Konami's XMD (FFmpeg's xmd.c and adpcm.c): "xmd", the channel count, the
# rate, the data's size; from byte 17, blocks of 21 bytes a channel, each
# two whole samples, a scale and 30 4-bit codes, each sample predicted from
# the two before it.
def _xmd_block(s):
    best = None
    first = max(abs(s[k] - ((s[k - 1] * 3667 - s[k - 2] * 1642) >> 11)) for k in range(2, 32))
    for scale in {max(1, -(-first * m // 7)) for m in (1, 2, 3, 4, 6)} | {max(1, first // 7)}:
        if scale > 0xFFFF:
            continue
        h1, h0, err, codes = s[0], s[1], 0, []
        for k in range(2, 32):
            pred = (h0 * 3667 - h1 * 1642) >> 11
            n = max(-8, min(7, round((s[k] - pred) / scale)))
            v = (n * scale + pred + 32768) % 65536 - 32768       # the decoder keeps it in 16 bits
            err += abs(v - s[k])
            codes.append(n & 15)
            h1, h0 = h0, v
        if best is None or err < best[0]:
            best = (err, scale, codes)
    _, scale, codes = best
    return struct.pack("<hhH", s[0], s[1], scale) + bytes(codes[k] | codes[k + 1] << 4 for k in range(0, 30, 2))


def wrap_xmd(out, tmp, rate=44100, channels=2):
    """{tmp}: FFmpeg's 16-bit stereo PCM; {out}: the .xmd."""
    pcm = _s16(tmp)
    body = bytearray()
    for b in range(len(pcm) // channels // 32):
        for c in range(channels):
            body += _xmd_block([pcm[(b * 32 + k) * channels + c] for k in range(32)])
    with open(out, "wb") as f:
        f.write(b"xmd" + bytes([channels]) + struct.pack("<HI", rate, len(body)) + bytes(7) + bytes(body))


# The Bitmap Brothers' JV films (.jv: FFmpeg's jvdec.c, their games' cut
# scenes): "JV", their copyright line, the size, frame count
# and each frame's milliseconds, the rate of the 8-bit sound; then a
# 16-byte record a frame and the frames: sound, picture, and a 6-bit
# palette. Each 8x8 block of the picture here is one colour (2 bits of
# block type, 1, and 8 of colour, as jvdec.c reads them, high bit first):
# FFmpeg's test picture, as 256-colour RGB 3-3-2.
JV_SIZE = (320, 200)


def wrap_jv(out, tmp, fps=25, rate=22050):
    """{tmp}: FFmpeg's RGB 3-3-2 frames; {out}: its 8-bit sound, replaced by the .jv."""
    w, h = JV_SIZE
    with open(tmp, "rb") as f:
        frames = f.read()
    with open(out, "rb") as f:
        sound = f.read()
    count = len(frames) // (w * h)
    per = rate // fps
    palette = b"".join(bytes([(i >> 5) * 63 // 7, (i >> 2 & 7) * 63 // 7, (i & 3) * 63 // 3]) for i in range(256))
    records, data = bytearray(), bytearray()
    for n in range(count):
        pic = frames[n * w * h:(n + 1) * w * h]
        bits = 0
        for y in range(0, h, 8):
            for x in range(0, w, 8):
                bits = bits << 10 | 1 << 8 | pic[(y + 4) * w + x + 4]   # type 1 (one colour), the colour
        nbits = (w // 8) * (h // 8) * 10
        video = (bits << (-nbits % 8)).to_bytes(-(-nbits // 8), "big")
        snd = sound[n * per:(n + 1) * per].ljust(per, b"\x80")
        pal = palette                                     # with each frame, so a seek has it
        records += struct.pack("<III", len(snd) + len(video) + len(pal), len(snd), len(video)) + bytes([bool(pal), 0, 0, 0])
        data += snd + video + pal
    copyright = b" Compression by John M Phillips Copyright (C) 1995 The Bitmap Brothers Ltd."
    head = (b"JV00" + copyright).ljust(80, b"\0") + struct.pack("<HHHH", w, h, count, 1000 // fps) + bytes(4)
    head += struct.pack("<H", rate) + bytes(10)
    with open(out, "wb") as f:
        f.write(head + bytes(records) + bytes(data))


# Ambisonic B-format sound (.amb: Richard Dobson's AMB format, as VLC's
# list of sound names gives it): a WAV with WAVE_FORMAT_EXTENSIBLE, no
# speaker positions (a channel mask of 0) and the ambisonic subformat, PCM's
# GUID 00000001-0721-11D3-8644-C8C1CA000000, which FFmpeg's riffdec.c
# reads as PCM. FFmpeg writes the extensible WAV; its mask and subformat
# are set here.
AMBISONIC_PCM = bytes.fromhex("010000002107d3118644c8c1ca000000")


def wrap_amb(out, tmp):
    """{tmp}: FFmpeg's 4-channel WAV, its sound W, X, Y, Z; {out}: the .amb."""
    with open(tmp, "rb") as f:
        wav = bytearray(f.read())
    fmt = wav.index(b"fmt ")
    assert struct.unpack_from("<H", wav, fmt + 8)[0] == 0xfffe, "FFmpeg wrote no WAVE_FORMAT_EXTENSIBLE"
    struct.pack_into("<I", wav, fmt + 28, 0)
    wav[fmt + 32:fmt + 48] = AMBISONIC_PCM
    with open(out, "wb") as f:
        f.write(wav)

# ---- the twenty-second group (18 December 2026) ---------------------------------
# More formats FFmpeg reads and seeks in that no free tool writes: films
# and sound from old computers and games, each written here around
# FFmpeg's own sound and pictures; ADPCM and DPCM coded as the twenty-first
# group's are, choosing sample by sample the code whose decoding (as
# FFmpeg decodes it, from the same state) comes nearest the sound.
# IMA ADPCM's steps and how its step index moves (FFmpeg's
# ff_adpcm_step_table and ff_adpcm_index_table): DERF's steps end with
# these, and MTAF's step index moves as IMA's does.
_IMA_STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80,
              88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
              658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
              3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
              16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
_IMA_INDEX = [-1, -1, -1, -1, 2, 4, 6, 8] * 2


# Konami's MTAF (.mtaf: FFmpeg's mtaf.c and adpcm.c, 48 kHz stereo): a
# 2 KB header ("MTAF", "HEAD" at 0x40, the samples a channel at 0x5c, one
# stream at 0x61), then blocks of 0x110 bytes, each 256 samples of both
# channels: four bytes FFmpeg skips, each channel's step index and
# prediction, then each channel's 128 bytes of codes, the first in the low
# nibble. Each code adds or takes a step of the step's row, the step index
# moving as IMA's does.
_MTAF_STEPS = [
    [1, 5, 9, 13, 16, 20, 24, 28], [2, 6, 11, 15, 20, 24, 29, 33],
    [2, 7, 13, 18, 23, 28, 34, 39], [3, 9, 15, 21, 28, 34, 40, 46],
    [3, 11, 18, 26, 33, 41, 48, 56], [4, 13, 22, 31, 40, 49, 58, 67],
    [5, 16, 26, 37, 48, 59, 69, 80], [6, 19, 31, 44, 57, 70, 82, 95],
    [7, 22, 38, 53, 68, 83, 99, 114], [9, 27, 45, 63, 81, 99, 117, 135],
    [10, 32, 53, 75, 96, 118, 139, 161], [12, 38, 64, 90, 115, 141, 167, 193],
    [15, 45, 76, 106, 137, 167, 198, 228], [18, 54, 91, 127, 164, 200, 237, 273],
    [21, 65, 108, 152, 195, 239, 282, 326], [25, 77, 129, 181, 232, 284, 336, 388],
    [30, 92, 153, 215, 276, 338, 399, 461], [36, 109, 183, 256, 329, 402, 476, 549],
    [43, 130, 218, 305, 392, 479, 567, 654], [52, 156, 260, 364, 468, 572, 676, 780],
    [62, 186, 310, 434, 558, 682, 806, 930], [73, 221, 368, 516, 663, 811, 958, 1106],
    [87, 263, 439, 615, 790, 966, 1142, 1318], [104, 314, 523, 733, 942, 1152, 1361, 1571],
    [124, 374, 623, 873, 1122, 1372, 1621, 1871], [148, 445, 743, 1040, 1337, 1634, 1932, 2229],
    [177, 531, 885, 1239, 1593, 1947, 2301, 2655], [210, 632, 1053, 1475, 1896, 2318, 2739, 3161],
    [251, 753, 1255, 1757, 2260, 2762, 3264, 3766], [299, 897, 1495, 2093, 2692, 3290, 3888, 4486],
    [356, 1068, 1781, 2493, 3206, 3918, 4631, 5343], [424, 1273, 2121, 2970, 3819, 4668, 5516, 6365],
]


def _mtaf_codes(samples, pred, step):
    codes = []
    for x in samples:
        row = _MTAF_STEPS[step]
        best = None
        for n in range(16):
            p = max(-32768, min(32767, pred - row[n & 7] if n & 8 else pred + row[n & 7]))
            if best is None or abs(p - x) < best[0]:
                best = (abs(p - x), n, p)
        _, n, pred = best
        step = max(0, min(31, step + _IMA_INDEX[n]))
        codes.append(n)
    return codes, pred, step


def wrap_mtaf(out, tmp):
    """{tmp}: FFmpeg's 16-bit stereo PCM at 48 kHz; {out}: the .mtaf."""
    pcm = _s16(tmp)
    blocks = len(pcm) // 2 // 256
    state = [(0, 0), (0, 0)]
    body = bytearray()
    for b in range(blocks):
        heads, runs = [], []
        for c in range(2):
            pred, step = state[c]
            heads.append((step, pred))
            codes, pred, step = _mtaf_codes(pcm[c::2][b * 256:(b + 1) * 256], pred, step)
            state[c] = (pred, step)
            runs.append(bytes(codes[i] | codes[i + 1] << 4 for i in range(0, 256, 2)))
        body += bytes(4) + struct.pack("<HHhHhH", heads[0][0], heads[1][0], heads[0][1], 0, heads[1][1], 0)
        body += runs[0] + runs[1]
    head = bytearray(0x800)
    head[0:4], head[0x40:0x44] = b"MTAF", b"HEAD"
    struct.pack_into("<I", head, 0x5c, blocks * 256)
    head[0x61] = 1
    with open(out, "wb") as f:
        f.write(bytes(head) + bytes(body))


# Computerized Speech Lab's speech files (.nsp: FFmpeg's nspdec.c; KayPENTAX's
# speech analysis): "FORMDS16" and the size, a "HEDR" chunk (its date, the
# rate, the length, each channel's peak), then "SDA_", one channel of
# 16-bit PCM.
def wrap_nsp(out, tmp, rate=16000):
    """{tmp}: FFmpeg's 16-bit mono PCM; {out}: the .nsp."""
    with open(tmp, "rb") as f:
        pcm = f.read()
    hedr = b"Dec 18 2026 12:00:00" + struct.pack("<IIhhhh", rate, len(pcm) // 2, 0x7fff, -1, 0, 0)
    chunks = b"HEDR" + struct.pack("<I", len(hedr)) + hedr + b"SDA_" + struct.pack("<I", len(pcm)) + pcm
    with open(out, "wb") as f:
        f.write(b"FORMDS16" + struct.pack("<I", len(chunks)) + chunks)


# Xilam's DERF (.adp: FFmpeg's derf.c and dpcm.c, the sound of Xilam's
# games): "DERF", the channel count, the data's size; then a byte for
# each sample, the channels in turn, a sign (its high bit) and the index of
# a step that adds to or takes from the channel's last sample, at 22.05 kHz.
_DERF_STEPS = list(range(15)) + [16] + _IMA_STEPS[9:]


def wrap_derf(out, tmp):
    """{tmp}: FFmpeg's 16-bit stereo PCM at 22.05 kHz; {out}: the .adp."""
    pcm = _s16(tmp)
    last, body = [0, 0], bytearray()
    for i, x in enumerate(pcm):
        c = i & 1
        d = x - last[c]
        k = min(range(len(_DERF_STEPS)), key=lambda k: abs(abs(d) - _DERF_STEPS[k]))
        last[c] = max(-32768, min(32767, last[c] - _DERF_STEPS[k] if d < 0 else last[c] + _DERF_STEPS[k]))
        body.append((0x80 if d < 0 else 0) | k)
    with open(out, "wb") as f:
        f.write(b"DERF" + struct.pack("<II", 2, len(body)) + bytes(body))


# Ensoniq PARIS under its other name (.paf: FFmpeg's epafdec.c, as .fap
# above), here in its big-endian form: " paf", a zero, 0 for big-endian,
# the rate, codec 0 (16-bit PCM) and the channel count, then the sound
# from byte 2048, 16-bit big-endian.
def wrap_paf_be(out, tmp, rate=44100, channels=2):
    """{tmp}: FFmpeg's 16-bit big-endian PCM; {out}: the .paf."""
    with open(tmp, "rb") as f:
        pcm = f.read()
    head = b" paf" + struct.pack(">IIIII", 0, 0, rate, 0, channels)
    with open(out, "wb") as f:
        f.write(head.ljust(2048, b"\0") + pcm)


# Silicon Graphics' movies (.mv, .movie: FFmpeg's mvdec.c), version 2:
# "MOVI", the rate, a sound track and a picture track described, a
# title; then an index of each frame's place and sizes, and each frame's
# sound (16-bit big-endian PCM) followed by its picture, raw ARGB.
SGI_SIZE = (160, 120)


def wrap_sgi_movie(out, tmp, fps=15, rate=22050):
    """{tmp}: FFmpeg's ARGB frames; {out}: its 16-bit big-endian stereo PCM, replaced by the movie."""
    w, h = SGI_SIZE
    with open(tmp, "rb") as f:
        frames = f.read()
    with open(out, "rb") as f:
        sound = f.read()
    count = len(frames) // (w * h * 4)
    per = rate // fps * 4
    head = b"MOVI" + struct.pack(">H", 2) + bytes(10) + struct.pack(">d", fps)
    head += struct.pack(">HHIIII", 1, 0, count, 2, w, h) + bytes(12)    # 1 sound track; raw ARGB pictures
    head += struct.pack(">IIII", rate, 2, 401, 2) + bytes(8)              # 16-bit, twos-complement, stereo
    head += b"Video Player test".ljust(128, b"\0") + bytes(256 + 128)
    pos = len(head) + 20 * count
    index, data = bytearray(), bytearray()
    for n in range(count):
        snd = sound[n * per:(n + 1) * per].ljust(per, b"\0")
        pic = frames[n * w * h * 4:(n + 1) * w * h * 4]
        index += struct.pack(">III", pos + len(data), len(snd), len(pic)) + bytes(8)
        data += snd + pic
    with open(out, "wb") as f:
        f.write(head + bytes(index) + bytes(data))


# Simbiosis Interactive's IMAX films (.imx: FFmpeg's imx.c and the
# Simbiosis IMX decoder, 320x160 at 256 colours, 8-bit sound at 22.05 kHz):
# "IMAX", the frame count, the rate, 02 01; then chunks of a size and a
# kind: a 6-bit palette (AA98), a frame (AA97: here runs of up to 63
# pixels written as they are), its sound (AA99), and an end (AAFF). The
# picture is FFmpeg's test picture as 256-colour RGB 3-3-2, a palette with
# each frame, so a seek has it.
IMX_SIZE = (320, 160)


def wrap_imx(out, tmp, fps=10, rate=22050):
    """{tmp}: FFmpeg's RGB 3-3-2 frames; {out}: its 8-bit sound, replaced by the .imx."""
    w, h = IMX_SIZE
    with open(tmp, "rb") as f:
        frames = f.read()
    with open(out, "rb") as f:
        sound = f.read()
    count = len(frames) // (w * h)
    per = rate // fps
    palette = b"".join(bytes([(i >> 5) * 63 // 7, (i >> 2 & 7) * 63 // 7, (i & 3) * 63 // 3]) for i in range(256))
    data = bytearray(b"IMAX" + struct.pack("<IHH", count, fps, 0x102) + bytes(10))
    for n in range(count):
        pic = frames[n * w * h:(n + 1) * w * h]
        video = b"".join(bytes([0x40 | len(pic[k:k + 63])]) + pic[k:k + 63] for k in range(0, len(pic), 63))
        snd = sound[n * per:(n + 1) * per].ljust(per, b"\x80")
        data += struct.pack("<II", len(palette), 0xAA98) + palette
        data += struct.pack("<II", len(video), 0xAA97) + video
        data += struct.pack("<II", len(snd), 0xAA99) + snd
    data += struct.pack("<II", 0, 0xAAFF)
    with open(out, "wb") as f:
        f.write(bytes(data))


# Youku's downloads (.kux: FFmpeg's flvdec.c): "KDK" and two zeros, and the
# FLV at 0xE40000, its data offset counted from the start of the file.
KUX_FLV_AT = 0xE40000


def wrap_kux(out, tmp):
    """{tmp}: FFmpeg's FLV; {out}: the .kux."""
    with open(tmp, "rb") as f:
        flv = bytearray(f.read())
    struct.pack_into(">I", flv, 5, KUX_FLV_AT + struct.unpack_from(">I", flv, 5)[0])
    with open(out, "wb") as f:
        f.write(b"KDK\0\0")
        f.seek(KUX_FLV_AT)
        f.write(flv)


# ---- Apple's QuickTime audio (18 December 2026) ---------------------------------
# Voice Memos' .qta (iOS 26 on): a QuickTime file ("qt  ") with a stereo
# AAC track, the one that plays, and a spatial one, Apple's APAC, that
# neither FFmpeg nor any other engine here decodes (and two timed-metadata
# tracks, which FFmpeg can't write and players pass over). FFmpeg writes the
# two audio tracks, the second as AAC; here that one's sample entry is
# renamed APAC, as Apple's, and its AAC description ("esds") made a "free"
# box, so nothing can decode it: the app must play the AAC track alone.


def _boxes(data, start, end):
    """Each box in data[start:end]: (its type, where it starts, where its body starts, where it ends)."""
    at = start
    while at + 8 <= end:
        size, kind = struct.unpack_from(">I4s", data, at)
        body = at + 8
        if size == 1:
            size = struct.unpack_from(">Q", data, body)[0]
            body += 8
        assert size >= 8 and at + size <= end, "a box runs past its parent"
        yield kind, at, body, at + size
        at += size


def _sample_entries(mov, start, end, path=(b"moov", b"trak", b"mdia", b"minf", b"stbl", b"stsd")):
    """Each sample entry of each track: its type, where it starts, where its body starts, where it ends."""
    for kind, _, body, stop in _boxes(mov, start, end):
        if kind != path[0]:
            continue
        if len(path) == 1:
            # stsd: its version and flags, a count, then the entries
            yield from _boxes(mov, body + 8, stop)
        else:
            yield from _sample_entries(mov, body, stop, path[1:])


def wrap_qta(out, tmp):
    """{tmp}: FFmpeg's QuickTime file, two AAC tracks; {out}: the .qta, its
    second track's sample entry made APAC."""
    with open(tmp, "rb") as f:
        mov = bytearray(f.read())
    sound = [e for e in _sample_entries(mov, 0, len(mov)) if e[0] == b"mp4a"]
    assert len(sound) == 2, "FFmpeg wrote no two AAC tracks"
    _, at, body, end = sound[1]
    mov[at + 4:at + 8] = b"apac"
    # QuickTime keeps the AAC description in a "wave" box inside the entry,
    # after a sound description whose length depends on its version: the
    # entry is a few dozen bytes of numbers, so the name is found by search
    esds = mov.find(b"esds", body, end)
    assert esds > 0, "the second track has no AAC description"
    mov[esds:esds + 4] = b"free"
    with open(out, "wb") as f:
        f.write(mov)


# ---- karaoke discs' pictures (18 December 2026) ---------------------------------
# CD+Graphics (.cdg: karaoke discs' pictures, as rippers save them beside
# the song, "MP3+G"; the app plays them with that song as their sound, and
# alone, as here, silent): 24-byte packets, 300 a second, as FFmpeg's cdg.c
# reads them; each a command (09), an instruction and 16 bytes of data (the
# parity bytes left zero, as rippers' files have them). Each second: a
# Memory Preset (instruction 1, repeat 0: what FFmpeg marks as a key frame,
# where a skip lands), a Border Preset (2) in white, so the picture is
# framed from its first moment, not one flat colour, the 16 colours (30,
# 31), then Tile Blocks (6), each 6x12 pixels of two colours, spread over
# the whole screen from the first (a step of 37 through its 16 rows of 48
# tiles): the middle of the picture is never one flat colour for long. (Drawn
# row by row, the first third of a second was a flat screen with a strip at
# its top, and the Windows check under Wine, which looks at the middle of
# the window, took it for a flat picture.)
def _cdg_packet(instruction, data):
    return bytes([0x09, instruction, 0, 0]) + bytes(data).ljust(16, b"\0") + bytes(4)


def _cdg_colour(r, g, b):
    return bytes([(r << 2) | (g >> 2), ((g & 3) << 4) | b])


def cdg_file(seconds):
    palette = [(0, 0, 0), (15, 15, 15), (15, 0, 0), (0, 15, 0), (0, 0, 15), (15, 15, 0), (0, 15, 15), (15, 0, 15),
               (8, 8, 8), (15, 8, 0), (8, 0, 15), (0, 8, 8), (8, 15, 8), (15, 8, 8), (8, 8, 15), (4, 4, 4)]
    low = b"".join(_cdg_colour(*c) for c in palette[:8])
    high = b"".join(_cdg_colour(*c) for c in palette[8:])
    out = bytearray()
    for second in range(round(seconds)):
        back = (2, 3, 4, 5, 6, 7, 9, 10)[second % 8]
        fore = (1, 12, 13, 14, 11)[second % 5]
        packets = [_cdg_packet(1, [back, 0]), _cdg_packet(2, [1]), _cdg_packet(30, low), _cdg_packet(31, high)]
        for i in range(300 - len(packets)):
            tile = (i * 37) % (16 * 48)
            row, column = 1 + tile // 48, 1 + tile % 48
            pixels = [0x3F] * 12 if (row + second) % 3 else [0x2A, 0x15] * 6
            packets.append(_cdg_packet(6, [back, fore, row, column] + pixels))
        out += b"".join(packets)
    return bytes(out)


def offered(g):
    """The clips, in generate_clips.py's form. g: the generate_clips module
    (its vsrc, asrc, X264, X265, AAC and the main list's MIDI notes)."""
    vsrc, asrc, X264, X265, AAC = g.vsrc, g.asrc, g.X264, g.X265, g.AAC
    midi, midi_seconds, midi_ends = next((c["data"], c["dur"], c["sound_ends"]) for c in g.CLIPS
                                         if c["name"] == "audio_midi")

    def v(w=320, h=180, rate=25):
        return vsrc(w, h, rate=rate, dur=1.0)

    def a(rate=48000, layout="stereo"):
        return asrc(rate=rate, dur=1.0, layout=layout)

    def sound(rate=48000, layout="stereo"):
        # An audio-only clip's sound: SOUND_SECONDS long (generate_clips.py).
        return asrc(rate=rate, dur=g.SOUND_SECONDS, layout=layout)

    MPEG2 = ["-c:v", "mpeg2video", "-q:v", "6"]
    AC3 = ["-c:a", "ac3", "-b:a", "128k"]
    MP2 = ["-c:a", "mp2", "-b:a", "128k"]
    H263 = ["-c:v", "h263", "-q:v", "8", "-c:a", "aac", "-b:a", "32k"]
    QCIF = (176, 144)

    def wav_step(rate=44100, layout="stereo"):
        return ["ffmpeg"] + sound(rate, layout) + ["-c:a", "pcm_s16le", "-f", "wav", "{tmp}"]

    def mpc(name, ext, note):
        return dict(name=name, dur=g.SOUND_SECONDS, file=f"{name}.{ext}", container=f"Musepack, named .{ext}",
                    ac="Musepack SV8 (mpcenc)", kind="audio", note=note,
                    steps=[wav_step(), ["mpcenc", "--silent", "--overwrite", "{tmp}", "{out}"]])

    video = [
        # Phones: 3GPP and 3GPP2 under their other names
        dict(name="off_3g2", file="off_3g2.3g2", container="3GPP2 (CDMA phones)", vc="H.263", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + H263 + ["-f", "3g2"]),
        dict(name="off_3gp2", file="off_3gp2.3gp2", container="3GPP2, named .3gp2", vc="H.263", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + H263 + ["-f", "3g2"]),
        dict(name="off_3gpp", file="off_3gpp.3gpp", container="3GPP, named .3gpp", vc="H.263", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + H263 + ["-f", "3gp"]),
        # MP4 and QuickTime under other names
        dict(name="off_m4v", file="off_m4v.m4v", container="iTunes M4V (MP4)", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mp4"]),
        dict(name="off_svi", file="off_svi.svi", container="Samsung .svi (MP4)", vc="MPEG-4 Part 2", ac="AAC",
             size=(320, 180), args=v() + a() + ["-c:v", "mpeg4", "-q:v", "6"] + AAC + ["-f", "mp4"]),
        dict(name="off_f4v", file="off_f4v.f4v", container="Adobe F4V", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "f4v"]),
        dict(name="off_qt", file="off_qt.qt", container="QuickTime, named .qt", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mov"]),
        dict(name="off_mk3d", file="off_mk3d.mk3d", container="Matroska 3D name (.mk3d)", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "matroska"]),
        # Old Windows
        dict(name="off_asf", file="off_asf.asf", container="ASF (1990s Windows Media)", vc="MS MPEG-4 v2", ac="WMA 1",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "msmpeg4v2", "-b:v", "400k", "-c:a", "wmav1", "-b:a", "64k", "-f", "asf"]),
        dict(name="off_dvr_ms", file="off_dvr_ms.dvr-ms", container="plain ASF, named .dvr-ms", vc="MPEG-2", ac="MPEG Layer II",
             size=(320, 180), args=v() + a() + MPEG2 + MP2 + ["-f", "asf"]),
        dict(name="off_wtv", file="off_wtv.wtv", container="Windows Media Center recording (.wtv)", vc="MPEG-2", ac="AC-3",
             size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "wtv"]),
        dict(name="off_divx", file="off_divx.divx", container="AVI, named .divx", vc="MPEG-4 Part 2 (DX50 tag)", ac="MP3",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-vtag", "DX50", "-c:a", "libmp3lame", "-b:a", "96k", "-f", "avi"]),
        dict(name="off_amv", file="off_amv.amv", container="AMV (cheap MP4 players)", vc="AMV (Motion JPEG variant)", ac="IMA ADPCM (AMV)",
             size=(160, 120), args=v(160, 120, rate=15) + a(22050, "mono") + [
                 "-c:v", "amv", "-pix_fmt", "yuvj420p", "-c:a", "adpcm_ima_amv", "-block_size", "1470",
                 "-strict", "-1", "-f", "amv"]),
        # MPEG program streams: DVD, HD DVD, DVD recorders
        dict(name="off_mpeg", file="off_mpeg.mpeg", container="MPEG-1 system stream, named .mpeg", vc="MPEG-1", ac="MPEG Layer II",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_mpe", file="off_mpe.mpe", container="MPEG-2 program stream, named .mpe", vc="MPEG-2", ac="MPEG Layer II",
             size=(320, 180), args=v() + a() + MPEG2 + MP2 + ["-f", "vob"]),
        dict(name="off_m2p", file="off_m2p.m2p", container="MPEG-2 program stream (.m2p)", vc="MPEG-2", ac="AC-3",
             size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "vob"]),
        dict(name="off_vro", file="off_vro.vro", container="DVD recorder .VRO (MPEG-2 program stream)", vc="MPEG-2", ac="AC-3",
             size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "vob"]),
        dict(name="off_evo", file="off_evo.evo", container="MPEG-2 program stream, named .evo (not HD DVD's codecs)", vc="MPEG-2", ac="AC-3",
             size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "vob"]),
        # MPEG transport streams: camcorders, recorders, TV boxes
        dict(name="off_m2t", file="off_m2t.m2t", container="MPEG-TS, named .m2t (HDV camcorders)", vc="MPEG-2", ac="MPEG Layer II",
             size=(320, 180), args=v() + a() + MPEG2 + MP2 + ["-f", "mpegts"]),
        dict(name="off_mts", file="off_mts.mts", container="AVCHD .mts (192-byte packets)", vc="H.264", ac="AC-3",
             size=(320, 180), args=v() + a() + X264 + AC3 + ["-mpegts_m2ts_mode", "1", "-f", "mpegts"]),
        dict(name="off_tts", file="off_tts.tts", container="MPEG-TS with timestamps (.tts)", vc="H.264", ac="AC-3",
             size=(320, 180), args=v() + a() + X264 + AC3 + ["-mpegts_m2ts_mode", "1", "-f", "mpegts"]),
        dict(name="off_tod", file="off_tod.tod", container="JVC camcorder .TOD (MPEG-TS)", vc="MPEG-2", ac="AC-3",
             size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "mpegts"]),
        dict(name="off_trp", file="off_trp.trp", container="MPEG-TS, Topfield's .trp", vc="H.264", ac="MPEG Layer II",
             size=(320, 180), args=v() + a() + X264 + MP2 + ["-f", "mpegts"]),
        # Raw video streams (no sound)
        dict(name="off_h264", file="off_h264.h264", container="raw H.264 (Annex B)", vc="H.264", ac="(none)",
             size=(320, 180), args=v() + X264 + ["-an", "-f", "h264"]),
        dict(name="off_h265", file="off_h265.h265", container="raw HEVC, named .h265", vc="HEVC", ac="(none)",
             size=(320, 180), args=v() + X265 + ["-an", "-f", "hevc"]),
        dict(name="off_hevc", file="off_hevc.hevc", container="raw HEVC", vc="HEVC", ac="(none)",
             size=(320, 180), args=v() + X265 + ["-an", "-f", "hevc"]),
        dict(name="off_m1v", file="off_m1v.m1v", container="raw MPEG-1 video", vc="MPEG-1", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "mpeg1video", "-q:v", "4", "-an", "-f", "mpeg1video"]),
        dict(name="off_m2v", file="off_m2v.m2v", container="raw MPEG-2 video", vc="MPEG-2", ac="(none)",
             size=(320, 180), args=v() + MPEG2 + ["-an", "-f", "mpeg2video"]),
        dict(name="off_mp2v", file="off_mp2v.mp2v", container="raw MPEG-2 video, named .mp2v", vc="MPEG-2", ac="(none)",
             size=(320, 180), args=v() + MPEG2 + ["-an", "-f", "mpeg2video"]),
        dict(name="off_mpv", file="off_mpv.mpv", container="raw MPEG video, named .mpv", vc="MPEG-2", ac="(none)",
             size=(320, 180), args=v() + MPEG2 + ["-an", "-f", "mpeg2video"]),
        dict(name="off_mp4v", file="off_mp4v.mp4v", container="raw MPEG-4 Part 2 video", vc="MPEG-4 Part 2", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "mpeg4", "-q:v", "4", "-an", "-f", "m4v"]),
        dict(name="off_mjpeg", file="off_mjpeg.mjpeg", container="raw Motion JPEG", vc="Motion JPEG", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "mjpeg", "-q:v", "8", "-pix_fmt", "yuvj420p", "-an", "-f", "mjpeg"]),
        dict(name="off_mjpg", file="off_mjpg.mjpg", container="raw Motion JPEG, named .mjpg", vc="Motion JPEG", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "mjpeg", "-q:v", "8", "-pix_fmt", "yuvj420p", "-an", "-f", "mjpeg"]),
        dict(name="off_y4m", file="off_y4m.y4m", container="YUV4MPEG2 (uncompressed)", vc="raw 4:2:0", ac="(none)",
             size=(160, 120), args=v(160, 120) + ["-pix_fmt", "yuv420p", "-an", "-f", "yuv4mpegpipe"]),
        dict(name="off_ivf", file="off_ivf.ivf", container="IVF", vc="VP8", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-threads", "1", "-b:v", "300k", "-an", "-f", "ivf"]),
        dict(name="off_vp8", file="off_vp8.vp8", container="IVF, named .vp8", vc="VP8", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-threads", "1", "-b:v", "300k", "-an", "-f", "ivf"]),
        dict(name="off_vp9", file="off_vp9.vp9", container="IVF, named .vp9", vc="VP9", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-an", "-f", "ivf"]),
        dict(name="off_obu", file="off_obu.obu", container="raw AV1 (OBU stream)", vc="AV1", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p", "-an", "-f", "obu"]),
        dict(name="off_av1", file="off_av1.av1", container="raw AV1 (OBU stream), named .av1", vc="AV1", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p", "-an", "-f", "obu"]),
        dict(name="off_roq", file="off_roq.roq", container="id RoQ (game cut-scenes)", vc="RoQ", ac="(none)",
             size=(256, 256), args=v(256, 256, rate=30) + ["-c:v", "roqvideo", "-an", "-f", "roq"]),
        # Other containers
        dict(name="off_nut", file="off_nut.nut", container="NUT", vc="MPEG-4 Part 2", ac="MP3",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "96k", "-f", "nut"]),
        dict(name="off_ogm", file="off_ogm.ogm", container="plain Ogg, named .ogm (no OGM stream headers)", vc="Theora", ac="Vorbis",
             size=(320, 180), args=v() + a() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2", "-f", "ogg"]),
        dict(name="off_rmvb", file="off_rmvb.rmvb", container="RealMedia, named .rmvb", vc="RealVideo 2 (rv20)", ac="RealAudio 14.4",
             size=(320, 180), args=v() + a(8000, "mono") + ["-c:v", "rv20", "-b:v", "300k", "-c:a", "real_144", "-f", "rm"],
             note="RealVideo 2: no free encoder makes the RealVideo 4 that real .rmvb files hold"),
        # Security cameras, dashcams and TV recorders (added 12 December 2026)
        dict(name="off_dav", file="off_dav.dav", container="Dahua DVR / security camera export (.dav)", vc="H.264 (no B-frames)",
             ac="G.711 A-law 8 kHz mono", size=(320, 180),
             steps=[["ffmpeg"] + v() + X264 + ["-bf", "0", "-x264-params", "aud=1:keyint=25", "-an", "-f", "h264", "{tmp}"],
                    ["ffmpeg"] + asrc(rate=8000, dur=1.0, layout="mono") + ["-c:a", "pcm_alaw", "-f", "alaw", "{out}"],
                    wrap_dav]),
        dict(name="off_264", file="off_264.264", container="raw H.264, named .264 (security cameras, dashcams)", vc="H.264 (no B-frames)",
             ac="(none)", size=(320, 180), args=v() + X264 + ["-bf", "0", "-an", "-f", "h264"]),
        dict(name="off_265", file="off_265.265", container="raw HEVC, named .265 (security cameras)", vc="HEVC",
             ac="(none)", size=(320, 180), args=v() + X265 + ["-an", "-f", "hevc"]),
        dict(name="off_tp", file="off_tp.tp", container="MPEG-TS, named .tp (HDTV recorders and capture cards)", vc="MPEG-2 16:9",
             ac="AC-3", size=(320, 180), args=v() + a() + MPEG2 + ["-aspect", "16:9"] + AC3 + ["-f", "mpegts"]),
        dict(name="off_gxf", file="off_gxf.gxf", container="GXF (broadcast servers)", vc="MPEG-2, 720x576",
             ac="PCM 16-bit mono", size=(720, 576), args=v(720, 576) + a(48000, "mono") + MPEG2 + ["-c:a", "pcm_s16le", "-f", "gxf"]),
        dict(name="off_nsv", file="off_nsv.nsv", container="Nullsoft video (Winamp, SHOUTcast TV)", vc="VP8 (real files: VP3 or VP6)",
             ac="MP3", size=(320, 180),
             steps=[["ffmpeg"] + a(44100) + ["-c:a", "libmp3lame", "-b:a", "96k", "-write_xing", "0", "-id3v2_version", "0",
                                            "-f", "mp3", "{out}"],
                    ["ffmpeg"] + v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-threads", "1", "-b:v", "300k", "-g", "25",
                                        "-an", "-f", "ivf", "{tmp}"],
                    wrap_nsv]),
        # Old phone video: H.263 with AMR narrowband sound (sox makes the AMR;
        # the main list's 3GP has AAC, as later phones wrote)
        dict(name="off_3gp_amr", file="off_3gp_amr.3gp", container="3GP (2000s phone video)", vc="H.263",
             ac="AMR narrowband (sox)", size=QCIF,
             steps=[wav_step(8000, "mono"), ["sox", "-q", "{tmp}", "-r", "8000", "-c", "1", "-t", "amr-nb", "{out}.amr"],
                    ["ffmpeg"] + v(*QCIF, rate=15) + ["-i", "{out}.amr", "-c:v", "h263", "-q:v", "8", "-c:a", "copy",
                                                    "-shortest", "-f", "3gp", "{out}"],
                    remove_aside]),
        # Added 15 December 2026: more names people's files carry
        dict(name="off_ogx", file="off_ogx.ogx", container="Ogg, named .ogx (Xiph's name for Ogg with several streams)",
             vc="Theora", ac="Vorbis", size=(320, 180),
             args=v() + a() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2", "-f", "ogg"]),
        dict(name="off_dif", file="off_dif.dif", container="raw DV, named .dif (DV capture tools, Final Cut and iMovie exports)",
             vc="DV 25 PAL 4:3, 720x576", ac="PCM 16-bit, 48 kHz", size=(768, 576),
             args=v(720, 576) + a() + ["-c:v", "dvvideo", "-pix_fmt", "yuv420p", "-chroma_sample_location", "topleft",
                                       "-aspect", "4:3", "-c:a", "pcm_s16le", "-f", "dv"]),
        dict(name="off_xvid", file="off_xvid.xvid", container="AVI, named .xvid", vc="MPEG-4 Part 2 (XVID tag)", ac="MP3",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-vtag", "XVID", "-c:a", "libmp3lame",
                                                     "-b:a", "96k", "-f", "avi"]),
        dict(name="off_gvi", file="off_gvi.gvi", container="Google Video download (.gvi, AVI)", vc="MPEG-4 Part 2", ac="MP3",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "96k",
                                                     "-f", "avi"]),
        dict(name="off_ismv", file="off_ismv.ismv", container="Smooth Streaming download (.ismv, fragmented MP4)",
             vc="H.264", ac="AAC", size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "ismv"]),
        dict(name="off_wm", file="off_wm.wm", container="Windows Media, named .wm", vc="Windows Media Video 8 (WMV2)",
             ac="WMA 2", size=(320, 180), args=v() + a(44100) + ["-c:v", "wmv2", "-b:v", "400k", "-c:a", "wmav2", "-b:a", "64k",
                                                              "-f", "asf"]),
        dict(name="off_moov", file="off_moov.moov", container="QuickTime, old Mac name .moov", vc="Cinepak",
             ac="PCM 16-bit big-endian", size=(320, 180),
             args=v() + a(22050) + ["-c:v", "cinepak", "-c:a", "pcm_s16be", "-f", "mov"]),
        dict(name="off_mqv", file="off_mqv.mqv", container="Sony camera QuickTime (.mqv)", vc="MPEG-4 Part 2", ac="AAC",
             size=(320, 180), args=v() + a() + ["-c:v", "mpeg4", "-q:v", "6"] + AAC + ["-f", "mov"]),
        dict(name="off_k3g", file="off_k3g.k3g", container="Korean phone video (.k3g, 3GP)", vc="MPEG-4 Part 2", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + ["-c:v", "mpeg4", "-q:v", "8", "-c:a", "aac", "-b:a", "32k",
                                                                    "-f", "3gp"]),
        dict(name="off_skm", file="off_skm.skm", container="Korean phone video (.skm, 3GP)", vc="H.263", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + H263 + ["-f", "3gp"]),
        # Added 16 December 2026: more names people's files carry
        dict(name="off_mj2", file="off_mj2.mj2", container="Motion JPEG 2000 (.mj2: archives, digital cinema masters)",
             vc="JPEG 2000", ac="PCM 16-bit big-endian", size=(320, 180),
             args=v() + a() + ["-c:v", "jpeg2000", "-pix_fmt", "yuv420p", "-c:a", "pcm_s16be", "-brand", "mjp2",
                               "-f", "mov"]),
        dict(name="off_vdr", file="001.vdr", container="Linux VDR recording (.vdr: MPEG-2 PES packets, no pack headers)",
             vc="MPEG-2", ac="MPEG Layer II", size=(320, 180),
             steps=[["ffmpeg"] + v() + a() + MPEG2 + MP2 + ["-f", "vob", "{tmp}"], strip_packs]),
        dict(name="off_ssif", file="off_ssif.ssif", container="Blu-ray 3D's .ssif (MPEG-TS, 192-byte packets; the base view)",
             vc="H.264", ac="AC-3", size=(320, 180), args=v() + a() + X264 + AC3 + ["-f", "mpegts", "-mpegts_m2ts_mode", "1"]),
        dict(name="off_fli", file="off_fli.fli", container="Autodesk FLIC animation (.fli, DOS games and demos)",
             vc="FLIC, 64-level colours, 10 a second (written byte by byte)", ac="(none)", size=(320, 180),
             data=lambda: flic_file("fli", frames=10)),
        dict(name="off_flc", file="off_flc.flc", container="Autodesk FLIC animation (.flc, Animator Pro, 3D Studio)",
             vc="FLIC, 256 colours, 25 a second (written byte by byte)", ac="(none)", size=(320, 180),
             data=lambda: flic_file("flc")),
        # Added 17 December 2026: Media Player Classic's name for a FLIC
        # animation, here an Animator Pro one, timed by the frames counted
        # since #537 (src/player/MediaLength.cpp, countFlic())
        dict(name="off_flic", file="off_flic.flic", container="Autodesk FLIC animation (.flic, Media Player Classic's name)",
             vc="FLIC, 256 colours, 25 a second (written byte by byte)", ac="(none)", size=(320, 180),
             data=lambda: flic_file("flc")),
        # Added 16 December 2026: astronomy cameras, MythTV recordings, raw H.264 as .avc
        dict(name="off_ser", file="off_ser.ser", container="SER (astronomy cameras: SharpCap, FireCapture)",
             vc="uncompressed RGB, 160x120, 25 a second (written byte by byte)", ac="(none)", size=(160, 120),
             steps=[["ffmpeg"] + v(160, 120) + ["-pix_fmt", "rgb24", "-an", "-f", "rawvideo", "{tmp}"], wrap_ser]),
        dict(name="off_nuv", file="off_nuv.nuv", container="MythTV recording (.nuv, NuppelVideo as MythTV wrote it)",
             vc="MPEG-4 Part 2 (DIVX)", ac="MP3", size=(320, 180),
             steps=[["ffmpeg"] + a(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0", "-id3v2_version", "0",
                                            "-f", "mp3", "{out}"],
                    ["ffmpeg"] + v() + ["-c:v", "mpeg4", "-q:v", "5", "-bf", "0", "-g", "25", "-an", "-f", "m4v", "{tmp}"],
                    wrap_nuv]),
        dict(name="off_avc", file="off_avc.avc", container="raw H.264, named .avc", vc="H.264", ac="(none)",
             size=(320, 180), args=v() + X264 + ["-an", "-f", "h264"]),
        # Added 16 December 2026, the eleventh group
        dict(name="off_bik", file="off_bik.bik", container="Bink video (.bik: RAD Game Tools, games' film scenes), version i",
             vc="Bink video, 8x8 colour blocks (written byte by byte)", ac="(none)", size=(320, 180), data=bink_file),
        dict(name="off_thp", file="off_thp.thp", container="Nintendo THP (.thp: GameCube and Wii games' film scenes)",
             vc="THP (JPEG pictures)", ac="Nintendo DSP ADPCM, 32 kHz stereo (written byte by byte)", size=(320, 180),
             steps=[["ffmpeg"] + v() + ["-c:v", "mjpeg", "-pix_fmt", "yuvj420p", "-q:v", "5", "-f", "mjpeg", "{tmp}"],
                    wrap_thp]),
        dict(name="off_rec", file="off_rec.rec", container="Topfield video recorder .rec (a header, then MPEG-TS)",
             vc="MPEG-2", ac="MPEG Layer II", size=(320, 180),
             steps=[["ffmpeg"] + v() + a() + MPEG2 + MP2 + ["-shortest", "-f", "mpegts", "{tmp}"], wrap_topfield]),
        dict(name="off_smk", file="off_smk.smk", container="Smacker video (.smk: RAD Game Tools, 1990s games' film scenes)",
             vc="Smacker video, 4x4 colour blocks (written byte by byte)", ac="PCM 16-bit, 22 kHz mono", size=(320, 180),
             data=smk_file),
        dict(name="off_cpk", file="off_cpk.cpk", container="Sega FILM (.cpk: Sega Saturn and 3DO games' film scenes)",
             vc="Cinepak", ac="PCM 16-bit big-endian, 22 kHz stereo", size=(160, 120),
             # small, and one strip with no extra codebook rounds: FFmpeg's
             # Cinepak encoder took 4.6 s for 320x180
             args=v(160, 120) + a(22050) + ["-c:v", "cinepak", "-max_extra_cb_iterations", "0", "-max_strips", "1",
                                           "-min_strips", "1", "-c:a", "pcm_s16be_planar", "-f", "film_cpk"]),
    ] + [
        # Raw H.266 / VVC under its three names: the ready-made VVC sample's
        # picture, taken out of its MP4 once (samples/README.md: no FFmpeg
        # making these clips has a VVC encoder, and Ubuntu 24.04's 6.1 can't
        # take it out)
        dict(name=f"off_{ext}", file=f"off_{ext}.{ext}", container=f"raw H.266 / VVC, named .{ext}",
             vc="H.266 / VVC 10-bit (vvenc)", ac="(none)", size=(320, 180),
             data=lambda: g.sample("video_vvc.266"))
        for ext in ("266", "vvc", "h266")
    ] + [
        # Added 16 December 2026, the twelfth group
        dict(name="off_usm", file="off_usm.usm", container="CRI USM (.usm: Sofdec2, games' film scenes)",
             vc="VP9", ac="CRI ADX, 48 kHz stereo", size=(320, 180),
             steps=[["ffmpeg"] + v() + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k",
                                        "-g", "25", "-threads", "1", "-an", "-f", "ivf", "{tmp}"],
                    ["ffmpeg"] + a(48000) + ["-c:a", "adpcm_adx", "-f", "adx", "{out}"],
                    wrap_usm]),
        dict(name="off_lvf", file="off_lvf.lvf", container="LVF (.lvf: video recorders' and IP cameras' recordings)",
             vc="H.264 (no B-frames)", ac="G.711 A-law 8 kHz mono", size=(320, 180),
             steps=[["ffmpeg"] + v() + X264 + ["-bf", "0", "-x264-params", "aud=1:keyint=25", "-an", "-f", "h264", "{tmp}"],
                    ["ffmpeg"] + asrc(rate=8000, dur=1.0, layout="mono") + ["-c:a", "pcm_alaw", "-f", "alaw", "{out}"],
                    wrap_lvf]),
        dict(name="off_cdxl", file="off_cdxl.cdxl", container="Amiga CDXL (.cdxl: CDTV and CD32 films)",
             vc="CDXL, 6 bit planes, 64 colours (written byte by byte)", ac="PCM 8-bit, 11 kHz mono",
             size=(160, 120), data=cdxl_file),
        dict(name="off_pdv", file="off_pdv.pdv", container="Playdate video (.pdv: Panic's handheld)",
             vc="PDV, 1-bit pictures in zlib (written byte by byte)", ac="(none)", size=(400, 240), data=pdv_file),
        dict(name="off_h261", file="off_h261.h261", container="raw H.261 (video calls, ISDN video phones)",
             vc="H.261, 30 fps (its picture clock)", ac="(none)", size=(352, 288),
             args=v(352, 288, rate=30) + ["-c:v", "h261", "-q:v", "8", "-an", "-f", "h261"]),
        dict(name="off_h263", file="off_h263.h263", container="raw H.263 (video calls, old phones)",
             # CIF in baseline H.263 has 12:11 pixels, so it shows 384x288 (4:3)
             vc="H.263, CIF, 30 fps (its picture clock)", ac="(none)", size=(384, 288),
             args=v(352, 288, rate=30) + ["-vf", "setsar=12/11", "-c:v", "h263", "-q:v", "8", "-an", "-f", "h263"]),
    ] + [
        # Added 17 December 2026, the thirteenth group
        dict(name=f"off_{label}", file=f"off_{label}.{ext}",
             container=f"TiVo recording (.{ext}: Series 2 stand-alone box, as tytools saved it; written byte by byte)",
             vc="MPEG-2 (no B pictures)", ac="MPEG Layer II, 48 kHz stereo", size=(320, 180),
             steps=[["ffmpeg"] + v() + MPEG2 + ["-bf", "0", "-g", "12", "-an", "-f", "mpeg2video", "{tmp}"],
                    ["ffmpeg"] + a(48000) + ["-c:a", "mp2", "-b:a", "192k", "-f", "mp2", "{out}"],
                    wrap_ty])
        for label, ext in (("ty", "ty"), ("ty_plus", "ty+"))
    ] + [
        dict(name="off_flm", file="off_flm.flm", container="Adobe Filmstrip (.flm: Premiere's and After Effects' frame exports)",
             vc="raw RGBA", ac="(none)", size=(160, 120),
             args=v(160, 120) + ["-pix_fmt", "rgba", "-an", "-f", "filmstrip"]),
        dict(name="off_h26l", file="off_h26l.h26l", container="raw H.264, named .h26l (its draft's name, the JM reference tools')",
             vc="H.264", ac="(none)", size=(320, 180), args=v() + X264 + ["-an", "-f", "h264"]),
    ] + [
        # Added 17 December 2026, the fourteenth group
        dict(name="off_pva", file="off_pva.pva", container="TechnoTrend PVA (.pva: DVB cards' TV recordings; written byte by byte)",
             vc="MPEG-2 (no B pictures)", ac="MPEG Layer II, 48 kHz stereo", size=(320, 180),
             steps=[["ffmpeg"] + v() + MPEG2 + ["-bf", "0", "-g", "12", "-an", "-f", "mpeg2video", "{tmp}"],
                    ["ffmpeg"] + a(48000) + ["-c:a", "mp2", "-b:a", "192k", "-f", "mp2", "{out}"],
                    wrap_pva]),
        dict(name="off_mtv", file="off_mtv.mtv", container="MTV (.mtv: cheap MP4 players' films; written byte by byte)",
             vc="raw RGB565, 32 fps (bottom row first)", ac="MP3, 44.1 kHz stereo, 128 kbps", size=(160, 120),
             steps=[["ffmpeg"] + vsrc(160, 120, rate=32, dur=1.0) + ["-pix_fmt", "rgb565be", "-an", "-f", "rawvideo", "{tmp}"],
                    ["ffmpeg"] + asrc(rate=44100, dur=1.1) + ["-c:a", "libmp3lame", "-b:a", "128k",
                                                             "-write_xing", "0", "-id3v2_version", "0", "-f", "mp3", "{out}"],
                    wrap_mtv]),
    ] + [
        # Added 17 December 2026, the fifteenth group
        dict(name="off_cine", file="off_cine.cine", container="Phantom Cine (.cine: Vision Research's high-speed cameras; written byte by byte)",
             vc="raw BGR, 25 fps (bottom row first)", ac="(none)", size=(160, 120),
             steps=[["ffmpeg"] + v(160, 120) + ["-pix_fmt", "rgb24", "-an", "-f", "rawvideo", "{tmp}"], wrap_cine]),
    ] + [
        # Added 17 December 2026, the sixteenth group: names freedesktop.org's
        # shared MIME database gives these kinds of film (shared-mime-info
        # 2.4), and Vivo's own
        dict(name="off_rv", file="off_rv.rv", container="RealMedia, named .rv (RealVideo)", vc="RealVideo 1 (rv10)",
             ac="RealAudio 14.4", size=(320, 176),
             args=v(320, 176) + a(8000, "mono") + ["-c:v", "rv10", "-b:v", "300k", "-c:a", "real_144", "-f", "rm"]),
        dict(name="off_rvx", file="off_rvx.rvx", container="RealMedia, named .rvx (RealVideo)", vc="RealVideo 2 (rv20)",
             ac="AC-3 (RealAudio's dnet), 48 kHz stereo", size=(320, 180),
             args=v() + a() + ["-c:v", "rv20", "-b:v", "300k"] + AC3 + ["-f", "rm"]),
        dict(name="off_3gpp2", file="off_3gpp2.3gpp2", container="3GPP2 (CDMA phones), named .3gpp2", vc="MPEG-4 Part 2",
             ac="AAC mono", size=QCIF,
             args=v(*QCIF, rate=15) + a(22050, "mono") + ["-c:v", "mpeg4", "-q:v", "6", "-c:a", "aac", "-b:a", "32k",
                                                          "-f", "3g2"]),
        dict(name="off_mjp2", file="off_mjp2.mjp2", container="Motion JPEG 2000, named .mjp2", vc="JPEG 2000",
             ac="PCM 24-bit big-endian", size=(320, 180),
             args=v() + a() + ["-c:v", "jpeg2000", "-pix_fmt", "yuv420p", "-c:a", "pcm_s24be", "-brand", "mjp2",
                               "-f", "mov"]),
        dict(name="off_viv", file="off_viv.viv", container="Vivo (.viv: VivoActive's web films; written byte by byte)",
             vc="H.263, 176x144, 15 fps (12:11 pixels)", ac="G.723.1, 8 kHz mono", size=(192, 144),
             steps=[["ffmpeg"] + v(*QCIF, rate=15) + ["-c:v", "h263", "-q:v", "6", "-an", "-f", "h263", "{tmp}"],
                    ["ffmpeg"] + asrc(rate=8000, dur=1.05, layout="mono") + ["-c:a", "g723_1", "-b:a", "6300",
                                                                             "-f", "g723_1", "{out}"],
                    wrap_vivo]),
        dict(name="off_vivo", file="off_vivo.vivo", container="Vivo, named .vivo (written byte by byte)",
             vc="H.263, 176x144, 15 fps (12:11 pixels)", ac="G.723.1, 8 kHz mono", size=(192, 144),
             steps=[["ffmpeg"] + v(*QCIF, rate=15) + ["-c:v", "h263", "-q:v", "10", "-an", "-f", "h263", "{tmp}"],
                    ["ffmpeg"] + asrc(rate=8000, dur=1.05, layout="mono") + ["-c:a", "g723_1", "-b:a", "6300",
                                                                             "-f", "g723_1", "{out}"],
                    wrap_vivo]),
    ] + [
        # Added 17 December 2026, the seventeenth group: names other lists
        # give formats the app plays: freedesktop.org's shared MIME database
        # (.avf), Debian's /etc/mime.types (.mpg4, .lsf), Windows Media
        # Player's own list (.mpv2), and Annodex's Ogg (.axv)
        dict(name="off_avf", file="off_avf.avf", container="AVI, named .avf", vc="MPEG-4 Part 2", ac="MP3",
             size=(320, 180), args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "96k",
                                                     "-f", "avi"]),
        dict(name="off_mpg4", file="off_mpg4.mpg4", container="MP4, named .mpg4", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mp4"]),
        dict(name="off_mpv2", file="off_mpv2.mpv2", container="raw MPEG-2 video, named .mpv2", vc="MPEG-2", ac="(none)",
             size=(320, 180), args=v() + MPEG2 + ["-an", "-f", "mpeg2video"]),
        dict(name="off_lsf", file="off_lsf.lsf", container="ASF, named .lsf (NetShow's streaming name)",
             vc="MS MPEG-4 v3", ac="WMA 2", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "msmpeg4", "-b:v", "400k", "-c:a", "wmav2", "-b:a", "64k", "-f", "asf"]),
        dict(name="off_axv", file="off_axv.axv", container="Annodex video (.axv: Ogg with a Skeleton stream)",
             vc="Theora", ac="Vorbis", size=(320, 180),
             steps=[["ffmpeg"] + v() + a() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2",
                                             "-f", "ogg", "{tmp}"],
                    wrap_annodex]),
    ] + [
        # Added 17 December 2026, the eighteenth group: names other players'
        # and lists' type lists give formats the app plays: VLC's (.mpeg1,
        # .mpeg2, .mpeg4, .ps), Media Player Classic's (.mpv4, .hdmov, .wmp),
        # SMPlayer's (.vfw) and freedesktop.org's shared MIME database
        # (.fxm: JavaFX's name for FLV)
        dict(name="off_mpeg1", file="off_mpeg1.mpeg1", container="MPEG-1 system stream, named .mpeg1", vc="MPEG-1",
             ac="MPEG Layer II", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_mpeg2", file="off_mpeg2.mpeg2", container="MPEG-2 program stream, named .mpeg2", vc="MPEG-2",
             ac="AC-3", size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "vob"]),
        dict(name="off_ps", file="off_ps.ps", container="MPEG-2 program stream, named .ps", vc="MPEG-2",
             ac="MPEG Layer II", size=(320, 180), args=v() + a() + MPEG2 + MP2 + ["-f", "vob"]),
        dict(name="off_mpeg4", file="off_mpeg4.mpeg4", container="MP4, named .mpeg4", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mp4"]),
        dict(name="off_mpv4", file="off_mpv4.mpv4", container="MP4, named .mpv4", vc="MPEG-4 Part 2", ac="AAC",
             size=(320, 180), args=v() + a() + ["-c:v", "mpeg4", "-q:v", "6"] + AAC + ["-f", "mp4"]),
        dict(name="off_hdmov", file="off_hdmov.hdmov", container="MP4, named .hdmov", vc="H.264", ac="AC-3",
             size=(320, 180), args=v() + a() + X264 + AC3 + ["-f", "mp4"]),
        dict(name="off_wmp", file="off_wmp.wmp", container="Windows Media (ASF), named .wmp",
             vc="Windows Media Video 8 (WMV2)", ac="WMA 2", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "wmv2", "-b:v", "400k", "-c:a", "wmav2", "-b:a", "64k", "-f", "asf"]),
        dict(name="off_vfw", file="off_vfw.vfw", container="AVI (Video for Windows), named .vfw",
             vc="Cinepak, 160x120, 15 a second", ac="PCM 8-bit, 22.05 kHz mono", size=(160, 120),
             args=v(160, 120, rate=15) + a(22050, "mono") + ["-c:v", "cinepak", "-c:a", "pcm_u8", "-f", "avi"]),
        dict(name="off_fxm", file="off_fxm.fxm", container="Flash Video (FLV), named .fxm (JavaFX's name)",
             vc="Sorenson Spark (FLV1)", ac="MP3", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "flv", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "96k", "-f", "flv"]),
    ] + [
        # Added 18 December 2026, the nineteenth group: names other players
        # give formats the app plays: mpv's own list of the types it opens
        # on a Mac (.rmd, .hdv, .263), DivX's players (.div), RealPlayer's
        # and Nokia's (.m4e), MPC-BE's (.sfd: Sega's Sofdec)
        dict(name="off_rmd", file="off_rmd.rmd", container="RealMedia, named .rmd", vc="RealVideo 2 (rv20)", ac="AC-3",
             size=(320, 176), args=v(320, 176) + a(44100) + ["-c:v", "rv20", "-b:v", "300k"] + AC3 + ["-f", "rm"]),
        dict(name="off_div", file="off_div.div", container="AVI, named .div (DivX)", vc="MPEG-4 Part 2 (DX50 tag)",
             ac="MP3", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg4", "-q:v", "6", "-vtag", "DX50", "-c:a", "libmp3lame", "-b:a", "128k",
                                    "-f", "avi"]),
        dict(name="off_m4e", file="off_m4e.m4e", container="MP4, named .m4e", vc="MPEG-4 Part 2", ac="AAC",
             size=(320, 180), args=v() + a() + ["-c:v", "mpeg4", "-q:v", "6"] + AAC + ["-f", "mp4"]),
        dict(name="off_hdv", file="off_hdv.hdv", container="MPEG-TS, named .hdv (HDV camcorders: 1440x1080, 16:9)",
             vc="MPEG-2, 1440x1080 shown 16:9", ac="MPEG Layer II, 384 kbit/s", size=(1920, 1080),
             args=v(1440, 1080) + a() + ["-c:v", "mpeg2video", "-b:v", "8M", "-g", "12", "-bf", "2", "-aspect", "16:9",
                                          "-c:a", "mp2", "-b:a", "384k", "-f", "mpegts"]),
        dict(name="off_263", file="off_263.263", container="raw H.263, named .263",
             # CIF in baseline H.263 has 12:11 pixels, so it shows 384x288 (4:3), as off_h263
             vc="H.263, CIF, 30 fps (its picture clock)", ac="(none)", size=(384, 288),
             args=v(352, 288, rate=30) + ["-vf", "setsar=12/11", "-c:v", "h263", "-q:v", "8", "-an", "-f", "h263"]),
        dict(name="off_sfd", file="off_sfd.sfd", container="Sega Sofdec (.sfd: MPEG-1 system stream with CRI ADX)",
             vc="MPEG-1", ac="CRI ADX, 44.1 kHz stereo", size=(320, 240),
             steps=[["ffmpeg"] + v(320, 240, rate=30) + ["-c:v", "mpeg1video", "-q:v", "6", "-an", "-f", "mpeg", "{tmp}"],
                    ["ffmpeg"] + a(44100) + ["-c:a", "adpcm_adx", "-f", "adx", "{out}"],
                    wrap_sfd]),
        # Added 18 December 2026, the twentieth group: names MKVToolNix's
        # mkvmerge takes formats the app plays by (mkvmerge --list-types:
        # .evob, .webmv), freedesktop.org's name for an
        # Annodex file (.anx), and a format of its own (.smv)
        dict(name="off_evob", file="off_evob.evob", container="MPEG-2 program stream, named .evob (HD DVD's name)",
             vc="MPEG-2", ac="DTS", size=(320, 180),
             # Finer pictures and 384 kb/s of DTS: FFmpeg's program streams
             # carry the pictures well ahead of the sound, and at 768 kb/s
             # the first half of the file held 23 of the 25 pictures, which
             # passed as played to the end.
             args=v() + a() + ["-c:v", "mpeg2video", "-q:v", "2", "-c:a", "dca", "-strict", "-2", "-b:a", "384k",
                               "-f", "vob"]),
        dict(name="off_webmv", file="off_webmv.webmv", container="WebM, named .webmv", vc="VP9", ac="Opus",
             size=(320, 180),
             args=v() + a() + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k",
                               "-g", "25", "-threads", "1", "-c:a", "libopus", "-b:a", "48k", "-f", "webm"]),
        dict(name="off_smv", file="off_smv.smv", container="SigmaTel Motion Video (.smv: cheap players' films)",
             vc="JPEG, 5 frames a picture, 15 a second", ac="IMA ADPCM, 22 kHz mono", size=(128, 96),
             steps=[["ffmpeg"] + v(128, 96, rate=15) + ["-vf", "tile=1x5", "-c:v", "mjpeg", "-q:v", "5",
                                                        "-pix_fmt", "yuvj420p", "-f", "mjpeg", "{tmp}"],
                    ["ffmpeg"] + a(22050, "mono") + ["-c:a", "adpcm_ima_wav", "-f", "wav", "{out}"],
                    wrap_smv]),
        dict(name="off_anx", file="off_anx.anx", container="Annodex (.anx: Ogg with a Skeleton and a CMML stream)",
             vc="Theora", ac="Vorbis", size=(320, 180),
             steps=[["ffmpeg"] + v() + a() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2",
                                             "-f", "ogg", "{tmp}"],
                    lambda out, tmp: wrap_annodex(out, tmp, cmml=True)]),
        # Added 18 December 2026, the twenty-first group: names other
        # players and lists give formats the app plays: MPlayerX's (.mjp:
        # raw Motion JPEG; .mpg2: MPEG-2 program streams) and Apple's
        # (.m75: MPEG, in macOS's public.mpeg type); and the Bitmap
        # Brothers' game films, which FFmpeg reads and seeks in, written
        # here (.jv)
        dict(name="off_mjp", file="off_mjp.mjp", container="raw Motion JPEG, named .mjp", vc="Motion JPEG",
             ac="(none)", size=(320, 180),
             args=v() + ["-c:v", "mjpeg", "-q:v", "8", "-pix_fmt", "yuvj420p", "-an", "-f", "mjpeg"]),
        dict(name="off_mpg2", file="off_mpg2.mpg2", container="MPEG-2 program stream, named .mpg2", vc="MPEG-2",
             ac="AC-3", size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "vob"]),
        dict(name="off_m75", file="off_m75.m75", container="MPEG-1 system stream, named .m75", vc="MPEG-1",
             ac="MPEG Layer II", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_jv", file="off_jv.jv", container="Bitmap Brothers JV (.jv)", vc="JV (8x8 blocks, 256 colours)",
             ac="PCM 8-bit, 22.05 kHz", size=JV_SIZE,
             steps=[["ffmpeg"] + v(*JV_SIZE) + ["-pix_fmt", "rgb8", "-f", "rawvideo", "{tmp}"],
                    ["ffmpeg"] + a(22050, "mono") + ["-c:a", "pcm_u8", "-f", "u8", "{out}"],
                    wrap_jv]),
        # Added 18 December 2026, the twenty-second group: film formats
        # FFmpeg reads and seeks in: DVD-flavoured MPEG-2 program streams
        # under its muxer's name (.dvd), and, written here, Silicon
        # Graphics' movies (.mv, .movie), Simbiosis Interactive's IMAX
        # game films (.imx) and Youku's downloads (.kux: an FLV after
        # Youku's own 14 MB header)
        dict(name="off_dvd", file="off_dvd.dvd", container="DVD-flavoured MPEG-2 program stream (.dvd)",
             vc="MPEG-2", ac="AC-3", size=(320, 180), args=v() + a() + MPEG2 + AC3 + ["-f", "dvd"]),
        dict(name="off_mv", file="off_mv.mv", container="Silicon Graphics movie (.mv), version 2",
             vc="raw ARGB, 15 frames a second", ac="PCM 16-bit big-endian, 22.05 kHz stereo", size=SGI_SIZE,
             steps=[["ffmpeg"] + v(*SGI_SIZE, rate=15) + ["-pix_fmt", "argb", "-f", "rawvideo", "{tmp}"],
                    ["ffmpeg"] + a(22050) + ["-c:a", "pcm_s16be", "-f", "s16be", "{out}"],
                    wrap_sgi_movie]),
        dict(name="off_movie", file="off_movie.movie", container="Silicon Graphics movie (.movie), version 2",
             vc="raw ARGB, 15 frames a second", ac="PCM 16-bit big-endian, 22.05 kHz stereo", size=SGI_SIZE,
             steps=[["ffmpeg"] + v(*SGI_SIZE, rate=15) + ["-pix_fmt", "argb", "-f", "rawvideo", "{tmp}"],
                    ["ffmpeg"] + a(22050) + ["-c:a", "pcm_s16be", "-f", "s16be", "{out}"],
                    wrap_sgi_movie]),
        dict(name="off_imx", file="off_imx.imx", container="Simbiosis Interactive IMAX film (.imx)",
             vc="Simbiosis IMX, 256 colours, 10 frames a second", ac="PCM 8-bit, 22.05 kHz", size=IMX_SIZE,
             steps=[["ffmpeg"] + v(*IMX_SIZE, rate=10) + ["-pix_fmt", "rgb8", "-f", "rawvideo", "{tmp}"],
                    ["ffmpeg"] + a(22050, "mono") + ["-c:a", "pcm_u8", "-f", "u8", "{out}"],
                    wrap_imx]),
        dict(name="off_kux", file="off_kux.kux", container="Youku download (.kux: FLV after Youku's header)",
             vc="H.264", ac="AAC", size=(320, 180),
             steps=[["ffmpeg"] + v() + a(44100) + X264 + ["-g", "25"] + AAC + ["-f", "flv", "{tmp}"], wrap_kux]),
        dict(name="off_cdg", file="off_cdg.cdg", container="CD+Graphics (.cdg: karaoke discs' pictures)",
             vc="CD+G, 16 colours, 300 packets a second (written byte by byte)", ac="(none)", size=(300, 216),
             data=lambda: cdg_file(1.0)),
        # Added 18 December 2026, the twenty-third group: MPEG-1, 3GPP, MP4
        # and MPEG-TS under the names other players and systems give them:
        # QuickTime Player's and Windows Media Player's (.m1s, .mpm: MPEG),
        # Android's (.mpv1: MPEG-1 video, as its .mpv2 is MPEG-2's; .mp1v: a
        # program stream), Apple's (.sdv: its public.3gpp type), GOM
        # Player's and PotPlayer's (.lmp4: MP4), K-Lite's and Media Player
        # Classic's (.tps: MPEG-TS)
        dict(name="off_m1s", file="off_m1s.m1s", container="MPEG-1 system stream, named .m1s", vc="MPEG-1",
             ac="MPEG Layer II", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_mpm", file="off_mpm.mpm", container="MPEG-1 system stream, named .mpm", vc="MPEG-1",
             ac="MPEG Layer II", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_mpv1", file="off_mpv1.mpv1", container="raw MPEG-1 video, named .mpv1", vc="MPEG-1",
             ac="(none)", size=(320, 180), args=v() + ["-c:v", "mpeg1video", "-q:v", "4", "-an", "-f", "mpeg1video"]),
        dict(name="off_mp1v", file="off_mp1v.mp1v", container="MPEG-1 system stream, named .mp1v", vc="MPEG-1",
             ac="MPEG Layer II", size=(320, 180),
             args=v() + a(44100) + ["-c:v", "mpeg1video", "-q:v", "6"] + MP2 + ["-f", "mpeg"]),
        dict(name="off_sdv", file="off_sdv.sdv", container="3GPP, named .sdv", vc="H.263", ac="AAC mono",
             size=QCIF, args=v(*QCIF, rate=15) + a(22050, "mono") + H263 + ["-f", "3gp"]),
        dict(name="off_lmp4", file="off_lmp4.lmp4", container="MP4, named .lmp4", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mp4"]),
        dict(name="off_tps", file="off_tps.tps", container="MPEG-TS, named .tps", vc="H.264", ac="AAC",
             size=(320, 180), args=v() + a() + X264 + AAC + ["-f", "mpegts"]),
    ]
    audio = [
        dict(name="off_3ga", file="off_3ga.3ga", container="Samsung voice recorder .3ga (3GP)", ac="AAC mono",
             args=sound(16000, "mono") + ["-c:a", "aac", "-b:a", "32k", "-f", "3gp"]),
        dict(name="off_adts", file="off_adts.adts", container="raw AAC (ADTS), named .adts", ac="AAC",
             args=sound() + AAC + ["-f", "adts"]),
        dict(name="off_aif", file="off_aif.aif", container="AIFF, named .aif", ac="PCM 16-bit big-endian",
             args=sound(44100) + ["-c:a", "pcm_s16be", "-f", "aiff"]),
        dict(name="off_aifc", file="off_aifc.aifc", container="AIFF-C", ac="PCM 16-bit little-endian (sowt)",
             args=sound(44100) + ["-c:a", "pcm_s16le", "-f", "aiff"]),
        dict(name="off_alac", file="off_alac.alac", container="MPEG-4 audio, named .alac", ac="Apple Lossless (ALAC)",
             args=sound(44100) + ["-c:a", "alac", "-f", "ipod"]),
        dict(name="off_m4r", file="off_m4r.m4r", container="iPhone ringtone .m4r", ac="AAC",
             args=sound(44100) + AAC + ["-f", "ipod"]),
        dict(name="off_mpa", file="off_mpa.mpa", container="MPEG audio, named .mpa", ac="MPEG Layer II",
             args=sound() + MP2 + ["-f", "mp2"]),
        dict(name="off_mp1", file="off_mp1.mp1", container="MPEG audio layer I", ac="MP1, 48 kHz mono (written bit by bit)",
             data=lambda: mp1_file(g.SOUND_SECONDS)),
        dict(name="off_oga", file="off_oga.oga", container="Ogg FLAC (.oga)", ac="FLAC",
             args=sound() + ["-c:a", "flac", "-f", "ogg"]),
        dict(name="off_snd", file="off_snd.snd", container="Sun audio, named .snd", ac="µ-law 8 kHz",
             args=sound(8000, "mono") + ["-c:a", "pcm_mulaw", "-f", "au"]),
        dict(name="off_voc", file="off_voc.voc", container="Creative Voice (DOS games)", ac="PCM 8-bit",
             args=sound(11025, "mono") + ["-c:a", "pcm_u8", "-f", "voc"]),
        dict(name="off_gsm", file="off_gsm.gsm", container="raw GSM 06.10", ac="GSM full rate",
             args=sound(8000, "mono") + ["-c:a", "libgsm", "-f", "gsm"]),
        # GSM 06.10 in WAV: Asterisk's voicemail (WAV49) and Windows' Sound
        # Recorder (libgsm, which the PC and Mac runs may lack)
        dict(name="off_wav_gsm", file="off_wav_gsm.wav", container="WAV (voicemail, Windows Sound Recorder)",
             ac="GSM 06.10 (Microsoft framing)", args=sound(8000, "mono") + ["-c:a", "libgsm_ms", "-f", "wav"]),
        dict(name="off_ra", file="off_ra.ra", container="RealMedia file named .ra (as RealPlayer 5 on wrote them)", ac="RealAudio 14.4",
             args=sound(8000, "mono") + ["-c:a", "real_144", "-f", "rm"]),
        dict(name="off_mlp", file="off_mlp.mlp", container="raw MLP (DVD-Audio)", ac="MLP lossless",
             args=sound() + ["-c:a", "mlp", "-strict", "-2", "-f", "mlp"]),
        dict(name="off_thd", file="off_thd.thd", container="raw Dolby TrueHD", ac="TrueHD",
             args=sound() + ["-c:a", "truehd", "-strict", "-2", "-f", "truehd"]),
        dict(name="off_dtshd", file="off_dtshd.dtshd", container="DTS-HD file (DTSHDHDR, STRMDATA)", ac="DTS core",
             steps=[["ffmpeg"] + sound() + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k", "-f", "dts", "{tmp}"], wrap_dtshd]),
        dict(name="off_amr", file="off_amr.amr", container="AMR-NB (phone voice memo)", ac="AMR narrowband (sox)",
             steps=[wav_step(8000, "mono"), ["sox", "-q", "{tmp}", "-r", "8000", "-c", "1", "-t", "amr-nb", "{out}"]],
             note="AMR-NB only: no free encoder makes AMR-WB here"),
        dict(name="off_shn", file="off_shn.shn", container="Shorten (.shn, live-concert trading)",
             ac="Shorten lossless, 16-bit stereo (written bit by bit)", data=shn_file),
        mpc("off_mpc", "mpc", ""),
        mpc("off_mpp", "mpp", ""),
        mpc("off_mp_plus", "mp+", "SV8 under SV7's old name: Ubuntu's Musepack tools no longer write SV7"),
        # MIDI under its other names: the app plays the notes with its own synthesizer
        dict(name="off_midi", dur=midi_seconds, file="off_midi.midi", container="Standard MIDI file, named .midi",
             ac="MIDI (the app's synthesizer)", sound_ends=midi_ends, data=midi),
        dict(name="off_kar", dur=midi_seconds, file="off_kar.kar", container="Standard MIDI file, karaoke's .kar",
             ac="MIDI (the app's synthesizer)", sound_ends=midi_ends, data=midi),
        dict(name="off_rmi", dur=midi_seconds, file="off_rmi.rmi", container="RIFF MIDI (RMID)",
             ac="MIDI (the app's synthesizer)", sound_ends=midi_ends, data=rmi_file(midi)),
        # Tracker music through libopenmpt
        dict(name="off_xm", dur=TRACKER_SECONDS, file="off_xm.xm", container="FastTracker 2 module (.xm)",
             ac="tracker music (libopenmpt)", data=xm_file),
        dict(name="off_s3m", dur=TRACKER_SECONDS, file="off_s3m.s3m", container="Scream Tracker 3 module (.s3m)",
             ac="tracker music (libopenmpt)", data=s3m_file),
        dict(name="off_it", dur=TRACKER_SECONDS, file="off_it.it", container="Impulse Tracker module (.it)",
             ac="tracker music (libopenmpt)", data=it_file),
        # Broadcast, phones and games (added 12 December 2026)
        dict(name="off_bwf", file="off_bwf.bwf", container="Broadcast Wave (.bwf, with its bext chunk)", ac="PCM 24-bit",
             args=sound() + ["-c:a", "pcm_s24le", "-write_bext", "1", "-metadata", "description=Take 3",
                         "-metadata", "originator=Field recorder", "-metadata", "origination_date=2026-12-12",
                         "-metadata", "origination_time=10:00:00", "-f", "wav"]),
        dict(name="off_awb", file="off_awb.awb", container="AMR-WB (Android voice recordings)", ac="AMR wideband 23.85 kbit/s",
             data=lambda: g.sample("audio_amrwb.awb"), note="ready-made (samples/README.md): no FFmpeg here encodes AMR-WB"),
        dict(name="off_adx", file="off_adx.adx", container="CRI ADX (game music and voices)", ac="CRI ADX ADPCM",
             args=sound() + ["-c:a", "adpcm_adx", "-f", "adx"]),
        dict(name="off_ast", file="off_ast.ast", container="Nintendo AST (GameCube and Wii music)", ac="PCM 16-bit big-endian",
             args=sound() + ["-c:a", "pcm_s16be_planar", "-f", "ast"]),
        # Added 15 December 2026: more names people's files carry
        dict(name="off_m1a", file="off_m1a.m1a", container="MPEG-1 audio, named .m1a", ac="MPEG-1 Layer II, 44.1 kHz",
             args=sound(44100) + MP2 + ["-f", "mp2"]),
        dict(name="off_m2a", file="off_m2a.m2a", container="MPEG-2 audio, named .m2a", ac="MPEG-2 Layer II, 24 kHz (half rate)",
             args=sound(24000) + ["-c:a", "mp2", "-b:a", "64k", "-f", "mp2"]),
        dict(name="off_mpga", file="off_mpga.mpga", container="MP3, named .mpga (by its web type, audio/mpeg)", ac="MP3",
             args=sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
        dict(name="off_wave", file="off_wave.wave", container="WAV, named .wave", ac="PCM 16-bit",
             args=sound(44100) + ["-c:a", "pcm_s16le", "-f", "wav"]),
        dict(name="off_rf64", file="off_rf64.rf64", container="RF64 (WAV for files over 4 GB: broadcast, field recorders)",
             ac="PCM 24-bit", args=sound() + ["-c:a", "pcm_s24le", "-rf64", "always", "-f", "wav"]),
        dict(name="off_latm", file="off_latm.latm", container="AAC in LATM/LOAS, named .latm (DVB-T2 and Japanese TV sound)",
             ac="AAC", args=sound() + AAC + ["-f", "latm"]),
        dict(name="off_loas", file="off_loas.loas", container="AAC in LATM/LOAS, named .loas", ac="AAC",
             args=sound() + AAC + ["-f", "latm"]),
        dict(name="off_a52", file="off_a52.a52", container="raw Dolby Digital, old name .a52", ac="AC-3",
             args=sound() + AC3 + ["-f", "ac3"]),
        dict(name="off_f4a", file="off_f4a.f4a", container="Adobe Flash audio (.f4a, MP4)", ac="AAC",
             args=sound(44100) + AAC + ["-f", "f4v"]),
        dict(name="off_f4b", file="off_f4b.f4b", container="Adobe Flash audiobook (.f4b, MP4)", ac="AAC",
             args=sound(44100) + AAC + ["-f", "f4v"]),
        dict(name="off_isma", file="off_isma.isma", container="Smooth Streaming sound (.isma, fragmented MP4)", ac="AAC",
             args=sound() + AAC + ["-f", "ismv"]),
        dict(name="off_mptm", dur=TRACKER_SECONDS, file="off_mptm.mptm", container="OpenMPT module (.mptm)",
             ac="tracker music (libopenmpt)", data=mptm_file),
        dict(name="off_stm", dur=STM_SECONDS, file="off_stm.stm", container="Scream Tracker 2 module (.stm)",
             ac="tracker music (libopenmpt)", data=stm_file),
        dict(name="off_669", dur=SIXSIXNINE_SECONDS, file="off_669.669", container="Composer 669 module (.669)",
             ac="tracker music (libopenmpt)", data=file_669),
        dict(name="off_mtm", dur=TRACKER_SECONDS, file="off_mtm.mtm", container="MultiTracker module (.mtm)",
             ac="tracker music (libopenmpt)", data=mtm_file),
        # Added 16 December 2026: more names people's files carry
        dict(name="off_nst", dur=NST_SECONDS, file="off_nst.nst", container="NoiseTracker module (.nst, Amiga)",
             ac="tracker music (libopenmpt)", data=nst_file),
        dict(name="off_wow", dur=WOW_SECONDS, file="off_wow.wow", container="Mod's Grave module (.wow, 8 channels)",
             ac="tracker music (libopenmpt)", data=wow_file),
        dict(name="off_stk", dur=STK_SECONDS, file="off_stk.stk", container="Ultimate Soundtracker module (.stk, 15 samples)",
             ac="tracker music (libopenmpt)", data=stk_file),
        dict(name="off_m15", dur=M15_SECONDS, file="off_m15.m15", container="Soundtracker 2 module (.m15, 15 samples)",
             ac="tracker music (libopenmpt)", data=m15_file),
        dict(name="off_umx", dur=UMX_SECONDS, file="off_umx.umx", container="Unreal music package (.umx, Unreal Tournament)",
             ac="tracker music: Impulse Tracker inside (libopenmpt)", data=umx_file),
        dict(name="off_okt", dur=OKT_SECONDS, file="off_okt.okt", container="Oktalyzer module (.okt, Amiga)",
             ac="tracker music (libopenmpt)", data=okt_file),
        dict(name="off_ult", dur=ULT_SECONDS, file="off_ult.ult", container="UltraTracker module (.ult)",
             ac="tracker music (libopenmpt)", data=ult_file),
        dict(name="off_far", dur=FAR_SECONDS, file="off_far.far", container="Farandole Composer module (.far)",
             ac="tracker music (libopenmpt)", data=far_file),
        dict(name="off_ptm", dur=PTM_SECONDS, file="off_ptm.ptm", container="PolyTracker module (.ptm)",
             ac="tracker music (libopenmpt)", data=ptm_file),
        dict(name="off_mmf", file="off_mmf.mmf", container="Yamaha SMAF (.mmf: 2000s phones' ringtones)",
             ac="Yamaha ADPCM, 22 kHz mono", args=sound(22050, "mono") + ["-c:a", "adpcm_yamaha", "-f", "mmf"]),
        dict(name="off_sox", file="off_sox.sox", container="SoX's own format (.sox)", ac="PCM 32-bit",
             args=sound(44100) + ["-c:a", "pcm_s32le", "-f", "sox"]),
        dict(name="off_ircam", file="off_ircam.ircam", container="Berkeley/IRCAM/CARL sound file (.ircam: computer music)",
             ac="PCM 32-bit float", args=sound(44100) + ["-c:a", "pcm_f32le", "-f", "ircam"]),
        dict(name="off_g722", file="off_g722.g722", container="raw G.722 (wideband phone calls; Asterisk's .g722)",
             ac="G.722, 16 kHz mono", args=sound(16000, "mono") + ["-c:a", "g722", "-f", "g722"]),
        dict(name="off_sph", file="off_sph.sph", container="NIST SPHERE (.sph: TIMIT and other speech corpora)",
             ac="PCM 16-bit, 16 kHz mono",
             steps=[["ffmpeg"] + sound(16000, "mono") + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_sphere]),
        dict(name="off_avr", file="off_avr.avr", container="Audio Visual Research (.avr: Atari and Mac samplers)",
             ac="PCM 16-bit big-endian (sox)", steps=[wav_step(22050, "mono"), ["sox", "-q", "{tmp}", "-t", "avr", "{out}"]]),
        dict(name="off_oma", file="off_oma.oma", container="Sony OpenMG audio (.oma, SonicStage), MP3 inside",
             ac="MP3", steps=[["ffmpeg"] + sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0",
                                                         "-id3v2_version", "0", "-f", "mp3", "{tmp}"], wrap_oma_mp3]),
        dict(name="off_aa3", file="off_aa3.aa3", container="Sony ATRAC Audio file (.aa3, OpenMG), PCM inside",
             ac="PCM 16-bit big-endian, 44.1 kHz",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "pcm_s16be", "-f", "s16be", "{tmp}"], wrap_oma_pcm]),
        # Added 16 December 2026: game music and sound, dictation, samplers
        dict(name="off_brstm", file="off_brstm.brstm", container="Nintendo BRSTM (.brstm: Wii music)",
             ac="Nintendo DSP ADPCM, 32 kHz mono (written byte by byte)",
             file_peaks=TONE_PEAKS_MONO, data=lambda: brstm_file(g.SOUND_SECONDS)),
        dict(name="off_bfstm", file="off_bfstm.bfstm", container="Nintendo BFSTM (.bfstm: Wii U and Switch music)",
             ac="Nintendo DSP ADPCM, 32 kHz mono (written byte by byte)",
             file_peaks=TONE_PEAKS_MONO, data=lambda: cstm_file(b"FSTM", g.SOUND_SECONDS)),
        dict(name="off_bcstm", file="off_bcstm.bcstm", container="Nintendo BCSTM (.bcstm: 3DS music, little-endian)",
             ac="Nintendo DSP ADPCM, 32 kHz mono (written byte by byte)",
             file_peaks=TONE_PEAKS_MONO, data=lambda: cstm_file(b"CSTM", g.SOUND_SECONDS)),
        dict(name="off_vag", file="off_vag.vag", container="Sony VAG (.vag: PlayStation 1 and 2 sound)",
             ac="PlayStation ADPCM, 22 kHz mono (written byte by byte)",
             file_peaks=TONE_PEAKS_MONO, data=lambda: vag_file(g.SOUND_SECONDS)),
        dict(name="off_ss2", file="off_ss2.ss2", container="Sony PS2 stream (.ss2, SShd/SSbd)",
             ac="PlayStation ADPCM, 22 kHz mono (written byte by byte)",
             file_peaks=TONE_PEAKS_MONO, data=lambda: ss2_file(g.SOUND_SECONDS)),
        dict(name="off_msf", file="off_msf.msf", container="Sony MSF (.msf: PlayStation 3 music and sound)", ac="MP3",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0",
                                                 "-id3v2_version", "0", "-f", "mp3", "{tmp}"], wrap_msf]),
        dict(name="off_xwm", file="off_xwm.xwm", container="xWMA (.xwm: Xbox 360 and PC games' music and voices)",
             ac="WMA 2", channel_peaks=TONE_PEAKS_STEREO, file_peaks=TONE_PEAKS_STEREO, loud_start=XWMA_LOUD_START,
             steps=[["ffmpeg"] + xwma_sound(g.SOUND_SECONDS) + ["-c:a", "wmav2", "-b:a", "96k", "-f", "wav", "{tmp}"],
                    wrap_xwma]),
        dict(name="off_xwma", file="off_xwma.xwma", container="xWMA, named .xwma", ac="WMA 2",
             channel_peaks=TONE_PEAKS_STEREO, file_peaks=TONE_PEAKS_STEREO, loud_start=XWMA_LOUD_START,
             steps=[["ffmpeg"] + xwma_sound(g.SOUND_SECONDS) + ["-c:a", "wmav2", "-b:a", "96k", "-f", "wav", "{tmp}"],
                    wrap_xwma]),
        dict(name="off_aud", file="off_aud.aud", container="Westwood Studios audio (.aud: Command & Conquer)",
             ac="IMA ADPCM (Westwood), 22 kHz mono", args=sound(22050, "mono") + ["-c:a", "adpcm_ima_ws", "-f", "wsaud"]),
        dict(name="off_dss", file="off_dss.dss", container="Olympus DSS dictation (.dss, LP mode)", ac="G.723.1, 8 kHz mono",
             steps=[["ffmpeg"] + sound(8000, "mono") + ["-c:a", "g723_1", "-b:a", "6300", "-f", "g723_1", "{tmp}"], wrap_dss]),
        # Added 16 December 2026: the variants real files of these types
        # mostly are (stereo, looping, the codecs the consoles' own tools
        # wrote), each channel at its own level so that a lost, swapped or
        # garbled channel shows in its peak (play_clips.py, channel_problems)
        dict(name="off_brstm_stereo_loop", file="off_brstm_stereo_loop.brstm",
             container="Nintendo BRSTM, stereo, looping (as Wii game music)",
             ac="Nintendo DSP ADPCM, 32 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: brstm_file(g.SOUND_SECONDS, tones=STEREO_TONES, loop_at=DSP_LOOP_AT)),
        dict(name="off_bfstm_stereo_loop", file="off_bfstm_stereo_loop.bfstm",
             container="Nintendo BFSTM, stereo, looping (as Wii U and Switch game music)",
             ac="Nintendo DSP ADPCM, 32 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: cstm_file(b"FSTM", g.SOUND_SECONDS, tones=STEREO_TONES, loop_at=DSP_LOOP_AT)),
        dict(name="off_bcstm_stereo_loop", file="off_bcstm_stereo_loop.bcstm",
             container="Nintendo BCSTM, stereo, looping (as 3DS game music)",
             ac="Nintendo DSP ADPCM, 32 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: cstm_file(b"CSTM", g.SOUND_SECONDS, tones=STEREO_TONES, loop_at=DSP_LOOP_AT)),
        dict(name="off_ss2_stereo", file="off_ss2_stereo.ss2", container="Sony PS2 stream, stereo, 1 KB interleave (as PS2 music)",
             ac="PlayStation ADPCM, 22 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: ss2_file(g.SOUND_SECONDS, tones=STEREO_TONES, interleave=0x400)),
        dict(name="off_msf_atrac3", file="off_msf_atrac3.msf", container="Sony MSF, ATRAC3 at 132 kbit/s (codec 6: PS3 games)",
             ac="ATRAC3, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: msf_atrac3_file(6, g.SOUND_SECONDS)),
        dict(name="off_msf_atrac3_105", file="off_msf_atrac3_105.msf", container="Sony MSF, ATRAC3 at 105 kbit/s (codec 5: PS3 games)",
             ac="ATRAC3, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: msf_atrac3_file(5, g.SOUND_SECONDS)),
        dict(name="off_msf_atrac3_joint", file="off_msf_atrac3_joint.msf",
             container="Sony MSF, ATRAC3 at 66 kbit/s, joint stereo (codec 4: PS3 games)",
             ac="ATRAC3 joint stereo, 44.1 kHz (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO,
             data=lambda: msf_atrac3_file(4, g.SOUND_SECONDS)),
        dict(name="off_xwma_plain", file="off_xwma_plain.xwma",
             container="xWMA as Microsoft's encoder writes it: no codec data, bit reservoir, block lengths per frame",
             ac="WMA 2, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, loud_start=XWMA_LOUD_START,
             data=lambda: xwma_file(g.SOUND_SECONDS, loud_start=True)),
        dict(name="off_dss_sp", dur=DSS_SP_SECONDS, file="off_dss_sp.dss", container="Olympus DSS dictation (.dss, SP mode)",
             ac="DSS SP, 11 kHz mono (written byte by byte)",
             file_peaks=DSS_SP_PEAKS, file_peaks_samples=DSS_SP_FRAMES * 264, data=dss_sp_file),
        dict(name="off_sds", file="off_sds.sds", container="MIDI Sample Dump Standard (.sds: samplers' sounds)",
             ac="PCM 16-bit, 22 kHz mono, in 7-bit MIDI bytes (written byte by byte)", channel_peaks=TONE_PEAKS_MONO, file_peaks=TONE_PEAKS_MONO,
             data=lambda: sds_file(g.SOUND_SECONDS)),
        dict(name="off_omg", file="off_omg.omg", container="Sony OpenMG audio (.omg, older SonicStage name), MP3 inside",
             ac="MP3", steps=[["ffmpeg"] + sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0",
                                                         "-id3v2_version", "0", "-f", "mp3", "{tmp}"], wrap_oma_mp3]),
        dict(name="off_digi", dur=DIGI_SECONDS, file="off_digi.digi", container="DigiBooster 1.x module (.digi, Amiga)",
             ac="tracker music (libopenmpt)", data=digi_file),
        dict(name="off_dbm", dur=DBM_SECONDS, file="off_dbm.dbm", container="DigiBooster Pro module (.dbm, Amiga)",
             ac="tracker music (libopenmpt)", data=dbm_file),
        dict(name="off_gdm", dur=GDM_SECONDS, file="off_gdm.gdm", container="General Digital Music module (.gdm, DOS games)",
             ac="tracker music (libopenmpt)", data=gdm_file),
        # Added 16 December 2026, the ninth group: more names people's
        # files carry
        dict(name="off_pt36", dur=PT36_SECONDS, file="off_pt36.pt36", container="ProTracker 3.6 module (.pt36: IFF-wrapped MOD, Amiga)",
             ac="tracker music (libopenmpt)", data=pt36_file),
        dict(name="off_st26", dur=ICE_SECONDS, file="off_st26.st26", container="SoundTracker 2.6 module (.st26, MnemoTroN, Amiga)",
             ac="tracker music (libopenmpt)", data=lambda: ice_file(b"MTN\0")),
        dict(name="off_ice", dur=ICE_SECONDS, file="off_ice.ice", container="Ice Tracker module (.ice, Amiga)",
             ac="tracker music (libopenmpt)", data=lambda: ice_file(b"IT10")),
        dict(name="off_dsm", dur=DSM_SECONDS, file="off_dsm.dsm", container="DSIK module (.dsm: RIFF DSMF, DOS games)",
             ac="tracker music (libopenmpt)", data=dsm_file),
        dict(name="off_imf", dur=IMF_SECONDS, file="off_imf.imf", container="Imago Orpheus module (.imf, DOS)",
             ac="tracker music (libopenmpt)", data=imf_file),
        dict(name="off_wsd", file="off_wsd.wsd", container="WSD (.wsd: 1-bit Audio Consortium's DSD files)",
             ac="DSD64, 1-bit 2.8224 MHz, stereo (written byte by byte)", data=lambda: wsd_file(g, g.SOUND_SECONDS)),
        dict(name="off_dfpwm", file="off_dfpwm.dfpwm", container="raw DFPWM (.dfpwm: Minecraft's ComputerCraft speakers)",
             ac="DFPWM1a, 48 kHz mono", args=sound(48000, "mono") + ["-c:a", "dfpwm", "-f", "dfpwm"]),
        dict(name="off_rso", file="off_rso.rso", container="Lego Mindstorms sound (.rso: NXT bricks)",
             ac="PCM 8-bit unsigned, 8 kHz mono", args=sound(8000, "mono") + ["-c:a", "pcm_u8", "-f", "rso"]),
        dict(name="off_sbc", file="off_sbc.sbc", container="raw SBC (.sbc: Bluetooth A2DP sound as captured)",
             ac="SBC, 44.1 kHz stereo, 328 kbit/s", args=sound(44100) + ["-c:a", "sbc", "-b:a", "328k", "-f", "sbc"]),
        dict(name="off_msbc", file="off_msbc.msbc", container="raw mSBC (.msbc: Bluetooth wideband speech as captured)",
             ac="mSBC, 16 kHz mono", args=sound(16000, "mono") + ["-c:a", "sbc", "-msbc", "1", "-f", "sbc"]),
        dict(name="off_722", file="off_722.722", container="raw G.722, named .722", ac="G.722, 16 kHz mono",
             args=sound(16000, "mono") + ["-c:a", "g722", "-f", "g722"]),
        dict(name="off_sf", file="off_sf.sf", container="Berkeley/IRCAM/CARL sound file, named .sf (CSound, CARL)",
             ac="PCM 16-bit, 44.1 kHz mono", args=sound(44100, "mono") + ["-c:a", "pcm_s16le", "-f", "ircam"]),
        dict(name="off_nist", file="off_nist.nist", container="NIST SPHERE, named .nist", ac="PCM 16-bit, 16 kHz mono",
             steps=[["ffmpeg"] + sound(16000, "mono") + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_sphere]),
        dict(name="off_pvf", file="off_pvf.pvf", container="Portable Voice Format (.pvf: vgetty voice modems)",
             ac="PCM 16-bit big-endian, 8 kHz mono (written byte by byte)", channel_peaks=TONE_PEAKS_MONO,
             file_peaks=TONE_PEAKS_MONO, data=lambda: pvf_file(g.SOUND_SECONDS)),
        dict(name="off_rsd", file="off_rsd.rsd", container="Radical Entertainment RSD4 (.rsd: PS2 games), PlayStation ADPCM",
             ac="PlayStation ADPCM, 22 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: rsd_file(b"VAG ", g.SOUND_SECONDS)),
        dict(name="off_rsd_pcm", file="off_rsd_pcm.rsd", container="Radical Entertainment RSD4 (.rsd: PC games), PCM",
             ac="PCM 16-bit, 22 kHz mono (written byte by byte)", channel_peaks=TONE_PEAKS_MONO,
             file_peaks=TONE_PEAKS_MONO, data=lambda: rsd_file(b"PCM ", g.SOUND_SECONDS, tones=((440, 12000),))),
        # Added 16 December 2026, the tenth group
        dict(name="off_ads", file="off_ads.ads", container="Sony PS2 stream named .ads (SShd/SSbd: most PS2 games' music)",
             ac="PlayStation ADPCM, 22 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: ss2_file(g.SOUND_SECONDS, tones=STEREO_TONES, interleave=0x400)),
        dict(name="off_at3", file="off_at3.at3", container="ATRAC3 in a WAV (.at3: PSP and PS3 games, Sony's at3tool)",
             ac="ATRAC3, 132 kbit/s, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: at3_file(6, g.SOUND_SECONDS)),
        dict(name="off_dtsma", file="off_dtsma.dtsma", container="DTS-HD file named .dtsma (DTS-HD Master Audio, as tools save it)",
             ac="DTS core", steps=[["ffmpeg"] + sound() + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k", "-f", "dts", "{tmp}"],
                                   wrap_dtshd]),
        dict(name="off_med", dur=MED_SECONDS, file="off_med.med", container="OctaMED module (.med: MMD0, Amiga)",
             ac="tracker music (libopenmpt)", data=med_file),
        dict(name="off_psm", dur=PSM_SECONDS, file="off_psm.psm", container="Epic MegaGames MASI module (.psm: Epic Pinball, Jazz Jackrabbit)",
             ac="tracker music (libopenmpt)", data=psm_file),
        dict(name="off_j2b", dur=J2B_SECONDS, file="off_j2b.j2b", container="Jazz Jackrabbit 2 music (.j2b: zlib-packed AMFF module)",
             ac="tracker music (libopenmpt)", data=j2b_file),
        dict(name="off_dmf", dur=DMF_SECONDS, file="off_dmf.dmf", container="X-Tracker module (.dmf: DDMF, DOS)",
             ac="tracker music (libopenmpt)", data=dmf_file),
        dict(name="off_mt2", dur=MT2_SECONDS, file="off_mt2.mt2", container="MadTracker 2 module (.mt2, Windows)",
             ac="tracker music (libopenmpt)", data=mt2_file),
        dict(name="off_mdl", dur=MDL_SECONDS, file="off_mdl.mdl", container="DigiTrakker module (.mdl, DOS)",
             ac="tracker music (libopenmpt)", data=mdl_file),
        dict(name="off_ams", dur=AMS_SECONDS, file="off_ams.ams", container="Velvet Studio module (.ams, DOS)",
             ac="tracker music (libopenmpt)", data=ams_file),
        dict(name="off_sfx", dur=SFX_SECONDS, file="off_sfx.sfx", container="SoundFX module (.sfx, Amiga)",
             ac="tracker music (libopenmpt)", data=sfx_file),
        dict(name="off_stp", dur=STP_SECONDS, file="off_stp.stp", container="Soundtracker Pro II module (.stp, Amiga)",
             ac="tracker music (libopenmpt)", data=stp_file),
        dict(name="off_dtm", dur=DTM_SECONDS, file="off_dtm.dtm", container="Digital Tracker module (.dtm, Atari Falcon)",
             ac="tracker music (libopenmpt)", data=dtm_file),
        dict(name="off_plm", dur=PLM_SECONDS, file="off_plm.plm", container="Disorder Tracker 2 module (.plm, DOS)",
             ac="tracker music (libopenmpt)", data=plm_file),
        dict(name="off_qoa", file="off_qoa.qoa", container="Quite OK Audio (.qoa: games, raylib)",
             ac="QOA, 44.1 kHz stereo (encoded here)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, file_peaks_decoder="qoa", data=lambda: qoa_file(g.SOUND_SECONDS)),
        # Added 16 December 2026, the eleventh group
        dict(name="off_tak", file="off_tak.tak", container="TAK (.tak: Tom's lossless Audio Kompressor)",
             ac="TAK, 44.1 kHz stereo, lossless (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: tak_file(g.SOUND_SECONDS)),
        dict(name="off_ape", file="off_ape.ape", container="Monkey's Audio (.ape)",
             ac="Monkey's Audio 3.86, 44.1 kHz stereo, lossless (written byte by byte)",
             channel_peaks=TONE_PEAKS_STEREO, file_peaks=TONE_PEAKS_STEREO,
             data=lambda: ape_file(g.SOUND_SECONDS)),
        dict(name="off_rtm", dur=TRACKER_SECONDS, file="off_rtm.rtm", container="Real Tracker 2 module (.rtm, DOS)",
             ac="tracker music (libopenmpt)", data=rtm_file),
        dict(name="off_amf", dur=TRACKER_SECONDS, file="off_amf.amf", container="DSMI module (.amf: DOS games)",
             ac="tracker music (libopenmpt)", data=amf_file),
        dict(name="off_symmod", dur=TRACKER_SECONDS, file="off_symmod.symmod", container="Symphonie module (.symmod, Amiga)",
             ac="tracker music (libopenmpt)", data=symmod_file),
        dict(name="off_fc14", dur=TRACKER_SECONDS, file="off_fc14.fc14", container="Future Composer 1.4 module (.fc14, Amiga)",
             ac="tracker music (libopenmpt)", data=lambda: fc_file(fc14=True)),
        dict(name="off_act", file="off_act.act", container="ACT voice recording (.act: cheap dictaphones and MP3 players)",
             ac="G.729, 8 kHz mono (ready-made: samples/make_act.py, bcg729)", data=lambda: g.sample("audio_act.act")),
        dict(name="off_adt", file="off_adt.adt", container="raw AAC (ADTS), named .adt", ac="AAC",
             args=sound() + AAC + ["-f", "adts"]),
    ] + [
        dict(name=f"off_{ext}", dur=TRACKER_SECONDS, file=f"off_{ext}.{ext}",
             container=f"Future Composer 1.3 module (.{ext}, Amiga)", ac="tracker music (libopenmpt)", data=fc_file)
        for ext in ("fc", "fc13", "smod")
    ] + [
        # Added 16 December 2026, the twelfth group
        dict(name="off_svag", file="off_svag.svag", container="Konami PS2 music (.svag: Silent Hill, Metal Gear Solid)",
             ac="PlayStation ADPCM, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: svag_file(g.SOUND_SECONDS)),
        dict(name="off_vpk", file="off_vpk.vpk", container="Sony VPK (.vpk: PS2 games' music and voices)",
             ac="PlayStation ADPCM, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: vpk_file(g.SOUND_SECONDS)),
        dict(name="off_xvag", file="off_xvag.xvag", container="Sony XVAG (.xvag: PS3 and Vita games' music)",
             ac="PlayStation ADPCM, 48 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: xvag_file(g.SOUND_SECONDS)),
        dict(name="off_genh", file="off_genh.genh", container="GENH (.genh: game music rips with a generic header)",
             ac="PlayStation ADPCM, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: genh_file(g.SOUND_SECONDS)),
        dict(name="off_musx", file="off_musx.musx", container="Eurocom MUSX (.musx: their PS2 games' music)",
             ac="PlayStation ADPCM, 32 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: musx_file(g.SOUND_SECONDS)),
        dict(name="off_mca", file="off_mca.mca", container="Capcom MCA (.mca: 3DS and Switch games, Monster Hunter)",
             ac="Nintendo DSP ADPCM, 32 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: mca_file(g.SOUND_SECONDS)),
        dict(name="off_svs", file="off_svs.svs", container="Square SVS (.svs: their PS2 games' music)",
             ac="PlayStation ADPCM, 48 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: svs_file(g.SOUND_SECONDS)),
        dict(name="off_g729", file="off_g729.g729", container="raw G.729 (.g729: VoIP phones' and call recorders')",
             ac="G.729, 8 kHz mono (from the ready-made ACT sample: samples/make_act.py, bcg729)",
             data=lambda: g729_from_act(g.sample("audio_act.act"))),
        dict(name="off_aptx", file="off_aptx.aptx", container="raw aptX (.aptx: Bluetooth sound as captured)",
             ac="aptX, 48 kHz stereo", args=sound() + ["-c:a", "aptx", "-f", "aptx"]),
        dict(name="off_aptxhd", file="off_aptxhd.aptxhd", container="raw aptX HD (.aptxhd: Bluetooth sound as captured)",
             ac="aptX HD, 48 kHz stereo", args=sound() + ["-c:a", "aptx_hd", "-f", "aptx_hd"]),
    ] + [
        # Added 17 December 2026, the thirteenth group
        dict(name="off_tun", file="off_tun.tun", container="High Voltage Software's ALP (.tun: their games' music, as in The Simpsons: Hit & Run)",
             ac="IMA ADPCM (ALP), 22 kHz stereo", args=sound(22050) + ["-c:a", "adpcm_ima_alp", "-f", "alp", "-type", "tun"]),
    ] + [
        dict(name=f"off_{ext}", file=f"off_{ext}.{ext}", container=f"D-Cinema sound (.{ext}: SMPTE 302M, 24-bit, 96 kHz 5.1)",
             ac="PCM 24-bit (SMPTE 302M), 96 kHz 5.1", args=sound(96000, "5.1") + ["-c:a", "pcm_s24daud", "-f", "daud"])
        for ext in ("302", "daud")
    ] + [
        dict(name="off_sfx2", dur=SFX_SECONDS, file="off_sfx2.sfx2", container="SoundFX 2.0 module (.sfx2, Amiga)",
             ac="tracker music (libopenmpt)", data=sfx2_file),
        dict(name="off_stx", dur=STX_SECONDS, file="off_stx.stx", container="Scream Tracker Music Interface Kit module (.stx, DOS)",
             ac="tracker music (libopenmpt)", data=stx_file),
        dict(name="off_unic", dur=TRACKER_SECONDS, file="off_unic.unic", container="UNIC Tracker module (.unic, Amiga)",
             ac="tracker music (libopenmpt)", data=unic_file),
        dict(name="off_gmc", dur=TRACKER_SECONDS, file="off_gmc.gmc", container="Game Music Creator module (.gmc, Amiga)",
             ac="tracker music (libopenmpt)", data=gmc_file),
        dict(name="off_sdx", file="off_sdx.sdx", container="Sample Dump eXchange (.sdx: samplers' sounds from a MIDI sample dump)",
             ac="PCM 16-bit unsigned, 44.1 kHz mono (written byte by byte)", channel_peaks=TONE_PEAKS_MONO,
             file_peaks=TONE_PEAKS_MONO, data=lambda: sdx_file(g.SOUND_SECONDS)),
        dict(name="off_way", file="off_way.way", container="Marble WADY (.way: Japanese visual novels' voices and sound)",
             ac="Marble DPCM, 22 kHz stereo (encoded here)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: wady_file(g.SOUND_SECONDS)),
    ] + [
        # Added 17 December 2026, the fourteenth group
        dict(name="off_8svx", file="off_8svx.8svx", container="Amiga IFF 8SVX (.8svx: Amiga samplers' and games' sounds)",
             ac="PCM 8-bit, 22 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: iff_sound(g.SOUND_SECONDS, 22050, STEREO_TONES)),
        dict(name="off_svx", file="off_svx.svx", container="Amiga IFF 8SVX, named .svx",
             ac="PCM 8-bit, 16 kHz mono (written byte by byte)", channel_peaks=TONE_PEAKS_MONO,
             file_peaks=TONE_PEAKS_MONO, data=lambda: iff_sound(g.SOUND_SECONDS, 16000, STEREO_TONES[:1])),
        dict(name="off_iff", file="off_iff.iff", container="Amiga IFF 8SVX, named .iff",
             ac="Fibonacci-delta 8-bit, 22 kHz mono (packed here)", channel_peaks=TONE_PEAKS_MONO,
             file_peaks=TONE_PEAKS_MONO, data=lambda: iff_sound(g.SOUND_SECONDS, 22050, STEREO_TONES[:1], packed=True)),
        dict(name="off_16sv", file="off_16sv.16sv", container="Amiga IFF 16SV (.16sv: 16-bit Amiga samples)",
             ac="PCM 16-bit, 44.1 kHz stereo (written byte by byte)", channel_peaks=TONE_PEAKS_STEREO,
             file_peaks=TONE_PEAKS_STEREO, data=lambda: iff_sound(g.SOUND_SECONDS, 44100, STEREO_TONES, bits=16)),
        dict(name="off_bw64", file="off_bw64.bw64", container="BW64 (.bw64: Broadcast Wave 64, ITU-R BS.2088; Dolby Atmos and ADM tools)",
             ac="PCM 24-bit, 48 kHz stereo",
             steps=[["ffmpeg"] + sound(48000) + ["-c:a", "pcm_s24le", "-rf64", "always", "-f", "wav", "{tmp}"], wrap_bw64]),
        dict(name="off_wve", file="off_wve.wve", container="Psion voice note (.wve: Series 3 and 5 organisers' Record)",
             ac="A-law, 8 kHz mono",
             steps=[["ffmpeg"] + sound(8000, "mono") + ["-c:a", "pcm_alaw", "-f", "alaw", "{tmp}"], wrap_wve]),
        dict(name="off_smf", dur=midi_seconds, file="off_smf.smf", container="Standard MIDI file, named .smf",
             ac="MIDI (the app's synthesizer)", sound_ends=midi_ends, data=midi),
    ] + [
        # Added 17 December 2026, the fifteenth group
        dict(name="off_mac", file="off_mac.mac", container="Monkey's Audio under its first versions' name (.mac)",
             ac="Monkey's Audio 3.86, 44.1 kHz stereo, lossless (written byte by byte)",
             channel_peaks=TONE_PEAKS_STEREO, file_peaks=TONE_PEAKS_STEREO,
             data=lambda: ape_file(g.SOUND_SECONDS)),
        dict(name="off_tcb", dur=TRACKER_SECONDS, file="off_tcb.tcb", container="TCB Tracker module (.tcb, Atari ST)",
             ac="tracker music (libopenmpt)", data=tcb_file),
        dict(name="off_etx", dur=TRACKER_SECONDS, file="off_etx.etx", container="EasyTrax module (.etx, DOS)",
             ac="tracker music (libopenmpt)", data=etx_file),
        dict(name="off_cba", dur=TRACKER_SECONDS, file="off_cba.cba", container="Chuck Biscuits and Black Artist module (.cba, Atari Falcon)",
             ac="tracker music (libopenmpt)", data=cba_file),
        dict(name="off_c67", dur=C67_SECONDS, file="off_c67.c67", container="CDFM Composer 670 module (.c67, DOS)",
             ac="tracker music (libopenmpt)", data=c67_file),
        dict(name="off_fmt", dur=FMT_SECONDS, file="off_fmt.fmt", container="FM Tracker module (.fmt, DOS; OPL)",
             ac="tracker music, OPL FM synthesis (libopenmpt)", data=fmt_file),
        dict(name="off_puma", dur=PUMA_SECONDS, file="off_puma.puma", container="PumaTracker module (.puma, Amiga)",
             ac="tracker music, a built-in waveform (libopenmpt)", data=puma_file),
        dict(name="off_ftm", dur=FTM_SECONDS, file="off_ftm.ftm", container="Face The Music module (.ftm, Amiga)",
             ac="tracker music (libopenmpt)", data=ftm_file),
        dict(name="off_gtk", dur=TRACKER_SECONDS, file="off_gtk.gtk", container="Graoumf Tracker module (.gtk, Atari Falcon)",
             ac="tracker music (libopenmpt)", data=gtk_file),
    ] + [
        # Added 17 December 2026, the sixteenth group
        dict(name="off_rax", file="off_rax.rax", container="RealMedia, named .rax (RealAudio)",
             ac="AC-3 (RealAudio's dnet), 44.1 kHz stereo", args=sound(44100) + AC3 + ["-f", "rm"]),
        dict(name="off_aiffc", file="off_aiffc.aiffc", container="AIFF-C, named .aiffc", ac="A-law, 22.05 kHz mono",
             args=sound(22050, "mono") + ["-c:a", "pcm_alaw", "-f", "aiff"]),
        dict(name="off_mms", dur=SFX_SECONDS, file="off_mms.mms", container="MultiMedia Sound module (.mms, Amiga: SoundFX 2.0's later name)",
             ac="tracker music (libopenmpt)", data=sfx2_file),
        dict(name="off_fst", dur=TRACKER_SECONDS, file="off_fst.fst", container="ProTracker module, named .fst",
             ac="tracker music (libopenmpt)", data=lambda: _mod(31, b"M.K.")),
        dict(name="off_dsym", dur=TRACKER_SECONDS, file="off_dsym.dsym", container="Digital Symphony module (.dsym, Acorn Archimedes)",
             ac="tracker music (libopenmpt)", data=dsym_file),
    ] + [
        # Added 17 December 2026, the seventeenth group
        dict(name="off_wvp", file="off_wvp.wvp", container="WavPack, named .wvp", ac="WavPack, 0.1 s blocks",
             args=sound(44100) + ["-c:a", "wavpack", "-frame_size", "4410", "-f", "wv"]),
        dict(name="off_mpega", file="off_mpega.mpega", container="MP3, named .mpega", ac="MP3, 44.1 kHz stereo",
             args=sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
        dict(name="off_axa", file="off_axa.axa", container="Annodex sound (.axa: Ogg with a Skeleton stream)",
             ac="Vorbis",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "libvorbis", "-q:a", "2", "-f", "ogg", "{tmp}"], wrap_annodex]),
        dict(name="off_fap", file="off_fap.fap", container="Ensoniq PARIS (.fap; written byte by byte)",
             ac="PCM 16-bit little-endian, 44.1 kHz mono",
             steps=[["ffmpeg"] + sound(44100, "mono") + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"],
                    lambda out, tmp: wrap_fap(out, tmp, channels=1)]),
        dict(name="off_sbg", file="off_sbg.sbg", container="SBaGen sequence (.sbg: text, played by FFmpeg's synthesizer)",
             ac="binaural beat, 44.1 kHz stereo", data=lambda: sbg_file(g.SOUND_SECONDS)),
        dict(name="off_oxm", dur=TRACKER_SECONDS, file="off_oxm.oxm", container="OggMod module (.oxm: XM, its sample in Ogg Vorbis)",
             ac="tracker music (libopenmpt)",
             steps=[oxm_sine, ["ffmpeg", "-f", "s8", "-ar", "8363", "-ac", "1", "-i", "{tmp}", "-c:a", "libvorbis",
                               "-q:a", "6", "-f", "ogg", "{out}"], wrap_oxm]),
    ] + [
        # Added 17 December 2026, the eighteenth group: MPEG audio and MP4
        # sound under the names the Apache web server's mime.types gives
        # them (.mp2a, .m3a, .mp4a)
        dict(name="off_mp2a", file="off_mp2a.mp2a", container="MPEG Layer II, named .mp2a", ac="MP2, 48 kHz stereo",
             args=sound() + ["-c:a", "mp2", "-b:a", "192k", "-f", "mp2"]),
        dict(name="off_m3a", file="off_m3a.m3a", container="MP3, named .m3a", ac="MP3, 44.1 kHz stereo",
             args=sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
        dict(name="off_mp4a", file="off_mp4a.mp4a", container="MP4 sound (M4A), named .mp4a", ac="AAC",
             args=sound() + ["-c:a", "aac", "-b:a", "128k", "-f", "ipod"]),
    ] + [
        # Added 18 December 2026, the nineteenth group: RealAudio, NSV,
        # FLAC, AAC and DTS under the names other players give them
        dict(name="off_rmj", file="off_rmj.rmj", container="RealMedia sound, named .rmj (RealJukebox)",
             ac="AC-3 (RealAudio's dnet)", args=sound(44100) + AC3 + ["-f", "rm"]),
        dict(name="off_nsa", file="off_nsa.nsa", container="Nullsoft Streaming Audio (.nsa: NSV with no picture)",
             ac="MP3, 44.1 kHz stereo",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-write_xing", "0",
                                                 "-id3v2_version", "0", "-f", "mp3", "{out}"],
                    wrap_nsa]),
        dict(name="off_fla", file="off_fla.fla", container="FLAC, named .fla", ac="FLAC",
             args=sound(44100) + ["-c:a", "flac", "-f", "flac"]),
        dict(name="off_aacp", file="off_aacp.aacp", container="ADTS AAC, named .aacp (AAC+ streams)",
             ac="AAC (real files: HE-AAC)", args=sound(44100) + ["-c:a", "aac", "-b:a", "64k", "-f", "adts"]),
        dict(name="off_dtswav", file="off_dtswav.dtswav", container="DTS in WAV (.dtswav: a DTS CD's track, 14-bit)",
             ac="DTS, 44.1 kHz stereo",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "dca", "-strict", "-2", "-b:a", "1152k", "-f", "dts", "{tmp}"],
                    wrap_dtswav]),
        # Added 18 December 2026, the twentieth group: Dolby, DTS and WebM
        # sound under the names mkvmerge takes them by
        dict(name="off_eb3", file="off_eb3.eb3", container="raw E-AC-3, named .eb3", ac="Dolby Digital Plus E-AC-3 5.1",
             args=sound(layout="5.1") + ["-c:a", "eac3", "-b:a", "192k", "-f", "eac3"]),
        dict(name="off_truehd", file="off_truehd.truehd", container="raw Dolby TrueHD, named .truehd", ac="TrueHD",
             args=sound() + ["-c:a", "truehd", "-strict", "-2", "-f", "truehd"]),
        dict(name="off_true_hd", file="off_true_hd.true-hd", container="raw Dolby TrueHD, named .true-hd",
             ac="TrueHD", args=sound() + ["-c:a", "truehd", "-strict", "-2", "-f", "truehd"]),
        dict(name="off_dts_hd", file="off_dts_hd.dts-hd", container="raw DTS, named .dts-hd", ac="DTS core",
             args=sound() + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k", "-f", "dts"]),
        dict(name="off_webma", file="off_webma.webma", container="WebM audio, named .webma", ac="Opus",
             args=sound() + ["-c:a", "libopus", "-b:a", "64k", "-f", "webm"]),
        # Added 18 December 2026, the twenty-first group: IINA's name for MP3
        # (.mpg3), Apple's for Sun audio (.ulw, in macOS's public.ulaw-audio
        # type), FFmpeg's for S/PDIF streams (.spdif: IEC 61937, its muxer's
        # name), VLC's for ambisonic WAV (.amb), and two game sound formats
        # FFmpeg reads and seeks in, written here (.str: Sega's Dreamcast
        # streams; .xmd: Konami's)
        dict(name="off_mpg3", file="off_mpg3.mpg3", container="MP3, named .mpg3", ac="MP3",
             args=sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
        dict(name="off_ulw", file="off_ulw.ulw", container="Sun audio, named .ulw", ac="µ-law 8 kHz",
             args=sound(8000, "mono") + ["-c:a", "pcm_mulaw", "-f", "au"]),
        # Most .ulw files are µ-law with no header, from telephones and old
        # Macs: the app reads one at 8 kHz, one channel (LocalStreams.h,
        # weaklyFoundFormat()), as FFmpeg can't find it by itself
        dict(name="off_ulw_raw", file="off_ulw_raw.ulw", container="µ-law with no header, named .ulw",
             ac="µ-law 8 kHz", args=sound(8000, "mono") + ["-c:a", "pcm_mulaw", "-f", "mulaw"]),
        dict(name="off_spdif", file="off_spdif.spdif", container="S/PDIF stream (IEC 61937), .spdif",
             ac="AC-3 in IEC 61937 bursts, 48 kHz",
             args=sound(48000) + AC3 + ["-f", "spdif"]),
        dict(name="off_amb", file="off_amb.amb", container="Ambisonic B-format WAV (.amb)",
             ac="PCM 16-bit, 4 channels (W X Y Z), 48 kHz",
             steps=[["ffmpeg"] + sound(48000, "4.0") + ["-c:a", "pcm_s16le", "-f", "wav", "{tmp}"], wrap_amb]),
        dict(name="off_str", file="off_str.str", container="Sega Dreamcast stream (.str)",
             ac="Yamaha AICA ADPCM, 44.1 kHz stereo",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_dcstr]),
        dict(name="off_xmd", file="off_xmd.xmd", container="Konami XMD (.xmd)", ac="Konami XMD ADPCM, 44.1 kHz stereo",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_xmd]),
        # Added 18 December 2026, the twenty-second group: sound formats
        # FFmpeg reads and seeks in: High Voltage Software's ALP under its
        # other name (.pcm), which FFmpeg writes, and, written here, Konami's
        # MTAF (.mtaf), Computerized Speech Lab's speech files (.nsp),
        # Xilam's DERF (.adp) and Ensoniq PARIS under its other name (.paf),
        # big-endian
        dict(name="off_alp_pcm", file="off_alp_pcm.pcm", container="High Voltage ALP (.pcm)",
             ac="IMA ADPCM (ALP), 44.1 kHz stereo",
             args=sound(44100) + ["-c:a", "adpcm_ima_alp", "-f", "alp", "-type", "pcm"]),
        dict(name="off_mtaf", file="off_mtaf.mtaf", container="Konami MTAF (.mtaf)", ac="Konami MTAF ADPCM, 48 kHz stereo",
             steps=[["ffmpeg"] + sound(48000) + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_mtaf]),
        dict(name="off_nsp", file="off_nsp.nsp", container="Computerized Speech Lab NSP (.nsp)",
             ac="PCM 16-bit, 16 kHz mono",
             steps=[["ffmpeg"] + sound(16000, "mono") + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_nsp]),
        dict(name="off_derf", file="off_derf.adp", container="Xilam DERF (.adp)", ac="DERF DPCM, 22.05 kHz stereo",
             steps=[["ffmpeg"] + sound(22050) + ["-c:a", "pcm_s16le", "-f", "s16le", "{tmp}"], wrap_derf]),
        dict(name="off_paf", file="off_paf.paf", container="Ensoniq PARIS, big-endian (.paf)",
             ac="PCM 16-bit big-endian, 44.1 kHz stereo",
             steps=[["ffmpeg"] + sound(44100) + ["-c:a", "pcm_s16be", "-f", "s16be", "{tmp}"], wrap_paf_be]),
        # Added 18 December 2026, the twenty-third group: Apple's QuickTime
        # audio (.qta: what Voice Memos saves since iOS 26, a stereo AAC
        # track beside a spatial one, APAC, that neither engine decodes:
        # the AAC track plays), and AIFF and MP3 under QuickTime's and
        # iTunes' names for them (.cdda: an audio CD's track, copied off
        # the disc on a Mac; .swa: MPEG Layer-3)
        dict(name="off_qta", file="off_qta.qta", container="QuickTime audio (.qta: Apple Voice Memos)",
             ac="AAC stereo, beside a 4-channel track marked APAC (as Voice Memos writes it)",
             steps=[["ffmpeg"] + sound(48000) + sound(48000, "4.0")
                    + ["-map", "0:a", "-map", "1:a"] + AAC + ["-disposition:a:1", "0", "-f", "mov", "{tmp}"],
                    wrap_qta]),
        dict(name="off_cdda", file="off_cdda.cdda", container="AIFF, named .cdda (an audio CD's track on a Mac)",
             ac="PCM 16-bit big-endian, 44.1 kHz stereo",
             args=sound(44100) + ["-c:a", "pcm_s16be", "-f", "aiff"]),
        dict(name="off_swa", file="off_swa.swa", container="MP3, named .swa", ac="MP3",
             args=sound(44100) + ["-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"]),
    ]
    for c in audio:
        c.setdefault("dur", g.SOUND_SECONDS)
        c["kind"] = "audio"
    for c in video:
        c["dur"] = 1.0
    return [dict(c, rare=True, offered=True) for c in video + audio]
