#!/usr/bin/env python3
"""Writes a karaoke disc's track as rippers save it ("MP3+G"): two files of
one name in karaoke/, the song and its CD+Graphics pictures.

- karaoke/Track 01.cdg: 4 s of CD+G, as FFmpeg's cdg.c reads it: 24-byte
  packets, 300 a second, each a command (09), an instruction and 16 bytes
  of data, the parity bytes left zero as rippers' files have them. A lyric
  screen as karaoke discs draw it: black, with a black border, and each
  second a Memory Preset (instruction 1: a new screen, what FFmpeg marks
  as a key frame, where a skip lands), the 16 colours (30, 31), then two
  lines of "lyrics" in Tile Blocks (6: 6x12 pixels of two colours each),
  at the same rows every second, as a disc's lines are: a screen that
  could read as black bars above and below a band of picture. Each second
  has its own colour, so a frame tells which second it is from.
- karaoke/Track 01.mp3: its song, 4 s of a 660 Hz tone (MP3, mono, 32 kbps).

Run from the repository's top folder (needs ffmpeg with libmp3lame):

    python3 tests/data/make_karaoke.py tests/data
"""
import os
import subprocess
import sys

SECONDS = 4


def packet(instruction, data):
    return bytes([0x09, instruction, 0, 0]) + bytes(data).ljust(16, b"\0") + bytes(4)


def colour(r, g, b):
    return bytes([(r << 2) | (g >> 2), ((g & 3) << 4) | b])


def cdg(seconds):
    palette = [(0, 0, 0), (15, 15, 15), (15, 0, 0), (0, 15, 0), (0, 0, 15), (15, 15, 0), (0, 15, 15), (15, 0, 15),
               (8, 8, 8), (15, 8, 0), (8, 0, 15), (0, 8, 8), (8, 15, 8), (15, 8, 8), (8, 8, 15), (4, 4, 4)]
    low = b"".join(colour(*c) for c in palette[:8])
    high = b"".join(colour(*c) for c in palette[8:])
    out = bytearray()
    for second in range(seconds):
        fore = (1, 5, 6, 3)[second % 4]
        # Memory Preset to black (colour 0), Border Preset black too.
        packets = [packet(1, [0, 0]), packet(2, [0]), packet(30, low), packet(31, high)]
        # Two lines of "letters" on tile rows 6-7 and 10-11 (of 18), columns
        # 4 to 45 (of 50): blocks of 6x12 pixels, every other one lit.
        tiles = [(row, column) for row in (6, 7, 10, 11) for column in range(4, 46)]
        i = 0
        while len(packets) < 300:
            row, column = tiles[i % len(tiles)]
            lit = (column + second) % 3 != 0
            pixels = [0x1E, 0x21, 0x21, 0x3F, 0x21, 0x21] * 2 if lit else [0] * 12
            packets.append(packet(6, [0, fore, row, column] + pixels))
            i += 1
        out += b"".join(packets)
    return bytes(out)


def main():
    folder = os.path.join(sys.argv[1] if len(sys.argv) > 1 else ".", "karaoke")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "Track 01.cdg"), "wb") as f:
        f.write(cdg(SECONDS))
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi",
                    "-i", f"sine=frequency=660:sample_rate=44100:duration={SECONDS}",
                    "-c:a", "libmp3lame", "-b:a", "32k", "-ac", "1", "-map_metadata", "-1",
                    "-fflags", "+bitexact", "-write_xing", "1",
                    os.path.join(folder, "Track 01.mp3")], check=True)


if __name__ == "__main__":
    main()
