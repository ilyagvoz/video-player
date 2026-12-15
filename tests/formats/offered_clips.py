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
does): some need tools besides FFmpeg (sox for AMR, mpcenc for Musepack) that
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
import os
import struct

# Offered types no free encoder in Ubuntu's packages makes, and no sample of
# which is downloaded: both engines carry their decoders by name, untested.
NO_SAMPLE = {
    "ape": "Monkey's Audio",
    "bik": "Bink video",
    "tak": "TAK",
}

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


def xm_file():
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
    for b in SINE8:
        v = b - 256 if b > 127 else b
        delta.append((v - prev) & 0xFF)
        prev = v
    ins_rest = (struct.pack("<I", 40) + bytes(96) + bytes(48) + bytes(48)
                + bytes(14) + struct.pack("<HH", 0, 0) + bytes(20))
    ins_head = b"sine".ljust(22, b"\0") + bytes([0]) + struct.pack("<H", 1)
    ins = struct.pack("<I", 4 + len(ins_head) + len(ins_rest)) + ins_head + ins_rest
    smp_hdr = struct.pack("<IIIBbBBbB", len(SINE8), 0, len(SINE8), 64, 0, 1, 128, 0, 0) + b"sine".ljust(22, b"\0")
    return hdr + body + pattern + ins + smp_hdr + bytes(delta)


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
    sec = ms // 1000
    # 2026-12-12 10:00:ss, packed as Dahua recorders do
    date = (sec & 0x3F) | (10 << 12) | (12 << 17) | (12 << 22) | ((2026 - 2000) << 26)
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


def offered(g):
    """The clips, in generate_clips.py's form. g: the generate_clips module
    (its vsrc, asrc, X264, X265, AAC and the main list's MIDI notes)."""
    vsrc, asrc, X264, X265, AAC = g.vsrc, g.asrc, g.X264, g.X265, g.AAC
    midi, midi_seconds = next((c["data"], c["dur"]) for c in g.CLIPS if c["name"] == "audio_midi")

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
             size=(320, 180), args=v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-an", "-f", "ivf"]),
        dict(name="off_vp8", file="off_vp8.vp8", container="IVF, named .vp8", vc="VP8", ac="(none)",
             size=(320, 180), args=v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-an", "-f", "ivf"]),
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
                    ["ffmpeg"] + v() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-g", "25",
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
             ac="MIDI (the app's synthesizer)", data=midi),
        dict(name="off_kar", dur=midi_seconds, file="off_kar.kar", container="Standard MIDI file, karaoke's .kar",
             ac="MIDI (the app's synthesizer)", data=midi),
        dict(name="off_rmi", dur=midi_seconds, file="off_rmi.rmi", container="RIFF MIDI (RMID)",
             ac="MIDI (the app's synthesizer)", data=rmi_file(midi)),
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
    ]
    for c in audio:
        c.setdefault("dur", g.SOUND_SECONDS)
        c["kind"] = "audio"
    for c in video:
        c["dur"] = 1.0
    return [dict(c, rare=True, offered=True) for c in video + audio]
