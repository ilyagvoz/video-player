#!/usr/bin/env python3
"""Stand-ins for newer iPhones' spatial sound: a QuickTime file whose first
sound track is Apple's spatial one (APAC), which no FFmpeg decodes, marked
default, and whose second is the same sound in plain stereo AAC (mpv issue
18581, Immich issue 30511: some iPhone 17 videos are laid out so). No
encoder writes APAC, so FFmpeg writes both tracks in AAC, and the first
one's sample entry is then renamed "apac", its AAC setup ("esds") hidden in
a "free" box: FFmpeg reads that track as a codec it doesn't know, as it
reads a real APAC track (FFmpeg 8.0), and has no decoder for it, as for a
real one (FFmpeg's master since June 2026 names it apple_apac, still with
no decoder). The 4-channel tone of the spatial track (660 Hz) is not the
stereo one's (440 Hz).

    python3 tests/data/make_spatial_sound.py [FOLDER]   # writes the four below into FOLDER (.)

  sound_spatial_first.mov  H.264 160x90, 1 s; APAC first (default), then AAC stereo
  sound_spatial_first.m4a  the same sound alone, as Voice Memos records it
  sound_spatial_only.mov   H.264 160x90, 1 s; APAC alone: nothing to hear
  sound_two_tracks.mov     sound_spatial_first.mov as FFmpeg wrote it: both
                           tracks AAC, the 4-channel one first and default

The format check makes its own clips the same way (tests/formats/
generate_clips.py imports spatial_first()).
"""
import os
import subprocess
import sys


def _boxes(data, start, end):
    while start + 8 <= end:
        size = int.from_bytes(data[start:start + 4], "big")
        if size < 8:
            raise ValueError(f"box {bytes(data[start + 4:start + 8])!r} of size {size}")
        yield bytes(data[start + 4:start + 8]), start, start + size
        start += size


def _first_aac_entry(data, start, end):
    """The first AAC ("mp4a") sample entry in the file's tracks, in their
    order: (where it starts, where it ends)."""
    for kind, s, e in _boxes(data, start, end):
        if kind in (b"moov", b"trak", b"mdia", b"minf", b"stbl"):
            found = _first_aac_entry(data, s + 8, e)
            if found:
                return found
        elif kind == b"stsd":
            # Full box (4 bytes), then the entry count (4), then the entries.
            for entry, es, ee in _boxes(data, s + 16, e):
                if entry == b"mp4a":
                    return es, ee
    return None


def spatial_first(out, tmp):
    """Writes to `out` the QuickTime file FFmpeg wrote in `tmp`, its first
    AAC sound track made into an APAC one."""
    with open(tmp, "rb") as f:
        data = bytearray(f.read())
    found = _first_aac_entry(data, 0, len(data))
    if not found:
        raise ValueError(f"no AAC sound track in {tmp}")
    start, end = found
    data[start + 4:start + 8] = b"apac"
    esds = data.find(b"esds", start, end)
    if esds < 0:
        raise ValueError(f"no esds in the first AAC sample entry of {tmp}")
    data[esds:esds + 4] = b"free"
    with open(out, "wb") as f:
        f.write(data)


def ffmpeg_args(seconds, picture, stereo=True, size="160x90", rate=48000, bitrate="32k"):
    """FFmpeg's inputs and options (no output name) for such a file: a
    picture or not, the spatial track (4 channels, default), and with
    `stereo` the stereo track after it (not default)."""
    args, n = [], 0
    if picture:
        args += ["-f", "lavfi", "-i", f"testsrc2=size={size}:rate=25:duration={seconds}"]
        n = 1
    args += ["-f", "lavfi", "-i",
             f"sine=frequency=660:sample_rate={rate}:duration={seconds},aformat=channel_layouts=4.0"]
    if stereo:
        args += ["-f", "lavfi", "-i",
                 f"sine=frequency=440:sample_rate={rate}:duration={seconds},aformat=channel_layouts=stereo"]
    args += (["-map", "0:v"] if picture else []) + ["-map", f"{n}:a"] + (["-map", f"{n + 1}:a"] if stereo else [])
    if picture:
        args += ["-c:v", "libx264", "-preset", "veryslow", "-crf", "45", "-g", "25", "-pix_fmt", "yuv420p"]
    args += ["-c:a", "aac", "-b:a", bitrate, "-disposition:a:0", "default"]
    if stereo:
        args += ["-disposition:a:1", "0"]
    return args + ["-f", "mov"]


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "."
    for name, picture, stereo, spatial in (("sound_spatial_first.mov", True, True, True),
                                           ("sound_spatial_first.m4a", False, True, True),
                                           ("sound_spatial_only.mov", True, False, True),
                                           ("sound_two_tracks.mov", True, True, False)):
        out = os.path.join(folder, name)
        tmp = out + ".tmp"
        subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-y"]
                       + ffmpeg_args(1, picture, stereo) + [tmp], check=True)
        try:
            if spatial:
                spatial_first(out, tmp)
            else:
                os.replace(tmp, out)
        finally:
            if os.path.exists(tmp):
                os.remove(tmp)


if __name__ == "__main__":
    main()
