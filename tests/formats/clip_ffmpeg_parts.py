#!/usr/bin/env python3
"""The parts of FFmpeg that the sample clips use, as FFmpeg's configure options.

The owner's own Mac and PC checks make the format test's clips
(generate_clips.py, without --offered) with FFmpeg 9.1: Homebrew's
ffmpeg-full, or the copy scripts/local/build-macos.sh builds, on a Mac;
winget's Gyan.FFmpeg on the PC. Linux CI's format check makes them with
Ubuntu's FFmpeg, an older one, which accepts options 9.1 refused (-top) and
encodes some sound differently (AAC's rate control). The workflow "Clips
with FFmpeg 9.1" (.github/workflows/clips-ffmpeg9.yml) makes the clips with
9.1 too, on every change to them, so such a clip fails there and not on the
owner's computer.

All of FFmpeg 9.1 takes about 4 minutes to build on 4 cores, too long for a
check that must end within the owner's 4-5 minutes. So that check builds
only what the clips ask for: the encoders and filters that the clips' FFmpeg
commands name, every muxer and demuxer (making the clips and reading their
lengths back), a few decoders for what the clips read in (WAV, raw PCM,
subtitles), and the parser and decoders that reading some clips' lengths
needs (LENGTH_PARSERS, LENGTH_DECODERS). The encoders and filters are the
same code as in a whole FFmpeg, so the clips come out the same. This script reads them from
generate_clips.py's own clip list, so a new clip needs nothing here unless
it names an encoder by a name that differs from its configure name
(ENCODER_NAMES).

    python3 tests/formats/clip_ffmpeg_parts.py [--source FFMPEG_SOURCE_DIR]

prints the options, one per line. With --source it also checks each name
against that FFmpeg's own lists (configure --list-encoders, --list-filters),
and exits 1 naming any that FFmpeg doesn't know: add it to ENCODER_NAMES
(or EXTRA_FILTERS) then.
"""
import argparse
import importlib.util
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# An encoder's name on FFmpeg's command line (-c:v NAME: an encoder's name,
# or the name of the codec it makes) where configure calls it otherwise.
ENCODER_NAMES = {
    "libvpx": "libvpx_vp8",
    "libvpx-vp9": "libvpx_vp9",
    "flv1": "flv",            # the codec's name; the encoder is "flv"
    "g726": "adpcm_g726",
    "mov_text": "movtext",
    "real_144": "ra_144",
}

# Filters the ffmpeg program puts in by itself (to convert pictures and
# sound between steps, and for -t, -ss and -shortest), whatever the
# commands name.
EXTRA_FILTERS = ["scale", "aresample", "format", "aformat", "null", "anull",
                 "trim", "atrim", "setpts", "asetpts", "fps", "apad"]

# Decoders for what the clips read in besides FFmpeg's own test pictures and
# tones: raw and WAV sound (steps that make a file, then wrap or cut it),
# subtitle files, and the pictures and sound of an earlier step's file.
DECODERS = ["wrapped_avframe", "pcm_*", "subrip", "srt", "ass", "ssa", "movtext", "rawvideo"]

# What the clips copy from one file into another (-c copy: the rotated phone
# videos, the edit list, the Matroska display size) is read as a whole
# FFmpeg reads it: with its parser, and its decoder, which fills in what the
# stream says of itself (without the HEVC decoder, 9.1 left the HEVC iPhone
# clip's colour atom, colr, out).
PARSERS = ["h264", "hevc", "aac"]
COPIED = ["h264", "hevc", "aac"]

# What ffprobe needs to read each clip's length (clip_lengths.py) as a whole
# FFmpeg 9.1 reads it. Without these, 4 of the 236 clips read otherwise
# (16 December 2026): raw DTS said no length at all (3.008 s whole: the
# DTS decoder counts its channels), the two MPEG-1 program streams said
# 1.0109 s for 0.9942 (the MPEG video parser tells MPEG-1 from MPEG-2 and
# times its frames), and the LATM AAC transport stream 2.9013 s for 2.9227
# (the LATM decoder). With them, every clip's length, and each stream's
# codec and length, read exactly as a whole FFmpeg 9.1 reads them; all of
# FFmpeg's parsers added nothing more. A new clip in a format none of the
# others use: compare its ffprobe length with a whole FFmpeg 9.1's.
LENGTH_PARSERS = ["mpegvideo"]
LENGTH_DECODERS = ["dca", "aac_latm"]

OPTION_OF = {  # options whose value is a filter graph
    "-vf", "-af", "-filter_complex", "-lavfi", "-filter:v", "-filter:a",
    "-filter", "-filter_complex_script",
}


def load_generate_clips():
    spec = importlib.util.spec_from_file_location("generate_clips", os.path.join(HERE, "generate_clips.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def commands(gen):
    """Every FFmpeg command's arguments that the base clip set runs (as the
    owner's checks make it: no --offered)."""
    for c in gen.CLIPS + gen.CONTROLS:
        if c.get("args"):
            yield list(c["args"])
        for step in c.get("steps", []):
            if not callable(step) and step and step[0] == "ffmpeg":
                yield list(step[1:])


def split_graph(graph):
    """A filter graph's filters, as written: split at the commas and
    semicolons that FFmpeg splits at (not escaped with a backslash, not
    inside '...')."""
    parts, cur, quoted, i = [], [], False, 0
    while i < len(graph):
        ch = graph[i]
        if ch == "\\" and i + 1 < len(graph):
            cur.append(graph[i:i + 2])
            i += 2
            continue
        if ch == "'":
            quoted = not quoted
        elif ch in ",;" and not quoted:
            parts.append("".join(cur))
            cur = []
            i += 1
            continue
        cur.append(ch)
        i += 1
    parts.append("".join(cur))
    return parts


def filter_name(part):
    """'[in]scale=320:180[out]' -> 'scale'; '' for an empty part."""
    s = part.strip()
    while s.startswith("["):
        end = s.find("]")
        if end < 0:
            break
        s = s[end + 1:].strip()
    name = ""
    for ch in s:
        if ch.isalnum() or ch == "_":
            name += ch
        else:
            break
    return name


def parts(gen):
    encoders, filters = set(), set(EXTRA_FILTERS)
    for a in commands(gen):
        for i, x in enumerate(a[:-1]):
            v = a[i + 1]
            if x in ("-c", "-codec", "-vcodec", "-acodec", "-scodec") or x.startswith(("-c:", "-codec:")):
                if v != "copy":
                    encoders.add(ENCODER_NAMES.get(v, v.replace("-", "_")))
            elif x in OPTION_OF:
                filters.update(filter_name(p) for p in split_graph(v))
            elif x == "-f" and v == "lavfi" and i + 3 < len(a) and a[i + 2] == "-i":
                filters.update(filter_name(p) for p in split_graph(a[i + 3]))
    filters.discard("")
    return sorted(encoders), sorted(filters)


def configure_options(gen):
    encoders, filters = parts(gen)
    return [
        "--disable-everything",
        "--enable-encoder=" + ",".join(encoders),
        "--enable-decoder=" + ",".join(DECODERS + COPIED + LENGTH_DECODERS),
        "--enable-filter=" + ",".join(filters),
        "--enable-parser=" + ",".join(PARSERS + LENGTH_PARSERS),
        "--enable-muxers",
        "--enable-demuxers",
        "--enable-protocol=file,pipe",
        "--enable-indev=lavfi",
    ]


def configure_list(source, what):
    # configure writes ffbuild/config.log in the folder it runs in: a scratch one.
    with tempfile.TemporaryDirectory() as scratch:
        out = subprocess.run([os.path.join(os.path.abspath(source), "configure"), f"--list-{what}"], cwd=scratch,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=True).stdout
    return set(out.split())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", help="an FFmpeg source folder: check every name against its configure lists")
    args = ap.parse_args()
    gen = load_generate_clips()
    if args.source:
        encoders, filters = parts(gen)
        unknown = [f"encoder {e}" for e in encoders if e not in configure_list(args.source, "encoders")]
        unknown += [f"filter {f}" for f in filters if f not in configure_list(args.source, "filters")]
        if unknown:
            print("error: this FFmpeg's configure knows no " + ", ".join(unknown) + ". A clip in "
                  "generate_clips.py names it; if FFmpeg calls it otherwise, add that name to "
                  "ENCODER_NAMES in tests/formats/clip_ffmpeg_parts.py.", file=sys.stderr)
            return 1
    print("\n".join(configure_options(gen)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
