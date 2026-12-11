#!/usr/bin/env python3
"""Makes a folder that looks like a real person's Downloads folder, for
walk.py: nested folders two and three deep, a few hundred files of video and
sound in many containers and codecs, names with spaces, emoji, Cyrillic, CJK
and Arabic, copies of the repository's test clips, files that can't play (a
zero-byte .mp4, a download cut short, random bytes named .avi, text named
.mp4), things that aren't media at all (.txt, .jpg, .nfo, .srt, a Windows
shortcut, .exe, .zip, .part downloads, desktop.ini, ...), and, unless
--no-big, one film of about 3.4 GB (an hour-long 1080p H.264 Matroska, made
by repeating a minute of picture without re-encoding it).

    tests/tools/folder_walk/make_messy_folder.py OUT_DIR [--no-big] [--small]

--small makes a trimmed folder (about 60 files, a few seconds of work) for a
quick check. Writes OUT_DIR/manifest.json: every file, with what it is
("media", "bad" or "other") and its size.

OUT_DIR must be new, empty, or made by an earlier run (it holds the marker
file .made-by-make_messy_folder): such a folder is deleted and made again.
Any other folder is left alone, and the tool stops with an error.

Needs ffmpeg. Takes about a minute and a half on 4 cores, most of it the big
film.
"""

import argparse
import concurrent.futures
import json
import os
import random
import shutil
import struct
import subprocess
import sys

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
FF = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-nostdin"]

# (container suffix, video codec args, audio codec args), each a short film.
VIDEO_KINDS = [
    ("mp4", ["-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p"], ["-c:a", "aac", "-b:a", "64k"]),
    ("mkv", ["-c:v", "libx265", "-preset", "ultrafast", "-x265-params", "log-level=error"], ["-c:a", "libopus", "-b:a", "48k"]),
    ("webm", ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k"], ["-c:a", "libopus", "-b:a", "48k"]),
    ("webm", ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k"], ["-c:a", "libvorbis", "-q:a", "2"]),
    ("avi", ["-c:v", "libxvid", "-q:v", "6"], ["-c:a", "libmp3lame", "-b:a", "96k"]),
    ("mov", ["-c:v", "mjpeg", "-q:v", "8"], ["-c:a", "pcm_s16le"]),
    ("ts", ["-c:v", "mpeg2video", "-b:v", "800k"], ["-c:a", "mp2", "-b:a", "128k"]),
    ("flv", ["-c:v", "flv", "-b:v", "400k"], ["-c:a", "libmp3lame", "-b:a", "64k", "-ar", "44100"]),
    ("wmv", ["-c:v", "wmv2", "-b:v", "400k"], ["-c:a", "wmav2", "-b:a", "64k"]),
    ("mpg", ["-c:v", "mpeg1video", "-b:v", "600k"], ["-c:a", "mp2", "-b:a", "128k"]),
    ("ogv", ["-c:v", "libtheora", "-q:v", "5"], ["-c:a", "libvorbis", "-q:a", "2"]),
    ("m4v", ["-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p"], ["-c:a", "aac", "-b:a", "64k"]),
    ("3gp", ["-c:v", "h263", "-s", "352x288"], ["-c:a", "aac", "-b:a", "32k", "-ar", "16000", "-ac", "1"]),
    ("mkv", ["-c:v", "libaom-av1", "-cpu-used", "8", "-row-mt", "1", "-b:v", "200k"], ["-c:a", "flac"]),
    ("mov", ["-c:v", "prores_ks", "-profile:v", "0"], ["-c:a", "pcm_s16be"]),
    ("mkv", ["-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p"], ["-c:a", "ac3", "-b:a", "192k"]),
    ("mp4", ["-c:v", "libx265", "-preset", "ultrafast", "-tag:v", "hvc1", "-x265-params", "log-level=error"], ["-c:a", "aac"]),
    ("avi", ["-c:v", "mpeg4", "-q:v", "5"], ["-c:a", "ac3"]),
]

AUDIO_KINDS = [
    ("mp3", ["-c:a", "libmp3lame", "-b:a", "128k"]),
    ("flac", ["-c:a", "flac"]),
    ("ogg", ["-c:a", "libvorbis", "-q:a", "3"]),
    ("opus", ["-c:a", "libopus", "-b:a", "64k"]),
    ("m4a", ["-c:a", "aac", "-b:a", "128k"]),
    ("wav", ["-c:a", "pcm_s16le"]),
    ("aiff", ["-c:a", "pcm_s16be"]),
    ("wma", ["-c:a", "wmav2", "-b:a", "96k"]),
    ("ac3", ["-c:a", "ac3", "-b:a", "192k"]),
    ("mka", ["-c:a", "libopus", "-b:a", "64k"]),
    ("m4a", ["-c:a", "alac"]),
    ("wv", ["-c:a", "wavpack"]),
]

# Test clips the player doesn't offer: LC3 (no shipped FFmpeg decodes it) and
# Flash (src/playlist/MediaFiles.cpp leaves .swf out).
NOT_OFFERED = (".lc3", ".swf")

PATTERNS = ["testsrc2", "smptebars", "rgbtestsrc", "mandelbrot", "life=mold=10:ratio=0.3:s=320x240", "cellauto"]


def video_job(path, kind, seconds, size, seed):
    suffix, vargs, aargs = kind
    pattern = PATTERNS[seed % len(PATTERNS)]
    if "=" not in pattern:
        pattern = "%s=size=%s:rate=25" % (pattern, size)
    else:
        pattern += ":r=25" if pattern.startswith("life") or pattern.startswith("cellauto") else ""
    tone = "sine=frequency=%d:sample_rate=48000" % (220 + 37 * (seed % 20))
    cmd = FF + ["-f", "lavfi", "-i", pattern, "-f", "lavfi", "-i", tone, "-t", str(seconds),
                "-vf", "scale=%s,format=yuv420p" % size.replace("x", ":") if "-s" not in vargs else "format=yuv420p"]
    cmd += vargs + aargs + ["-shortest", path]
    return cmd


def audio_job(path, kind, seconds, seed):
    suffix, aargs = kind
    src = "sine=frequency=%d:sample_rate=44100" % (180 + 53 * (seed % 15))
    return FF + ["-f", "lavfi", "-i", src, "-t", str(seconds), "-ac", "2"] + aargs + [path]


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        raise RuntimeError("ffmpeg failed (%s): %s" % (cmd[-1], r.stderr.strip()[-400:]))
    return cmd[-1]


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def windows_shortcut():
    # The fixed header of a .lnk file (MS-SHLLINK), then padding: what a
    # "Shortcut to Videos.lnk" starts with.
    head = struct.pack("<I", 0x4C) + bytes.fromhex("0114020000000000C000000000000046")
    return head + b"\x9b\x00\x08\x00\x20\x00\x00\x00" + bytes(200)


# Written into OUT_DIR first, so a later run knows the folder is its own and
# may wipe it: a mistyped OUT_DIR (a real Videos folder, a home folder) is
# never deleted.
MARKER = ".made-by-make_messy_folder"
MARKER_TEXT = "Made by tests/tools/folder_walk/make_messy_folder.py; a new run deletes this folder.\n"


def refuse_to_replace(out):
    """Why OUT_DIR must be left alone, or None: it may be missing, an empty
    folder, or a folder with this tool's marker in it."""
    if os.path.islink(out):
        return "is a link"
    if not os.path.exists(out):
        return None
    if not os.path.isdir(out):
        return "is not a folder"
    if not os.listdir(out):
        return None
    marker = os.path.join(out, MARKER)
    if os.path.islink(marker) or not os.path.isfile(marker):
        return "is not empty, and this tool didn't make it"
    with open(marker, encoding="utf-8", errors="replace") as f:
        if f.read() != MARKER_TEXT:
            return "is not empty, and this tool didn't make it"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--no-big", action="store_true")
    ap.add_argument("--small", action="store_true")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    why = refuse_to_replace(out)
    if why:
        sys.exit("make_messy_folder.py: %s: %s; give a new or empty folder, or one this tool made" % (out, why))
    if os.path.isdir(out) and os.listdir(out):
        shutil.rmtree(out)   # one this tool made (refuse_to_replace)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, MARKER), "w", encoding="utf-8") as f:
        f.write(MARKER_TEXT)
    rnd = random.Random(20261211)
    jobs = []      # (path, command)
    kinds = {}     # relative path -> "media" | "bad" | "other"

    def video(rel, seconds=2, size="320x240", kind=None):
        k = kind if kind is not None else VIDEO_KINDS[len(jobs) % len(VIDEO_KINDS)]
        rel = rel if os.path.splitext(rel)[1] else rel + "." + k[0]
        path = os.path.join(out, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        jobs.append((path, video_job(path, k, seconds, size, len(jobs))))
        kinds[rel] = "media"
        return rel

    def audio(rel, seconds=3, kind=None):
        k = kind if kind is not None else AUDIO_KINDS[len(jobs) % len(AUDIO_KINDS)]
        rel = rel if os.path.splitext(rel)[1] else rel + "." + k[0]
        path = os.path.join(out, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        jobs.append((path, audio_job(path, k, seconds, len(jobs))))
        kinds[rel] = "media"
        return rel

    def other(rel, data):
        write(os.path.join(out, rel), data)
        kinds[rel] = "other"

    scale = 4 if args.small else 1

    # Loose files at the top, as downloads land.
    video("Holiday 2024 – beach (1).mp4", 6, "640x360", VIDEO_KINDS[0])
    video("IMG_4031.MOV", 4, "640x360", VIDEO_KINDS[5])
    video("VID_20240812_183355.mp4", 5, "360x640", VIDEO_KINDS[0])
    video("Screen Recording 2024-11-02 at 10.14.33.mov", 3, "640x400", VIDEO_KINDS[14])
    video("Невеста — трейлер.mkv", 4, "640x272", VIDEO_KINDS[1])
    video("東京の夜 4K.webm", 3, "640x360", VIDEO_KINDS[2])
    video("حفلة الزفاف.mp4", 3, "480x270", VIDEO_KINDS[16])
    audio("🎉 party mix 🎶.mp3", 20, AUDIO_KINDS[0])
    audio("voice message (3).ogg", 4, AUDIO_KINDS[2])
    video("cat video FINAL final (2).mp4", 2, "320x240", VIDEO_KINDS[0])
    other("readme.txt", b"Thanks for downloading!\r\n")
    other("cover.jpg", b"\xff\xd8\xff\xe0" + bytes(4000) + b"\xff\xd9")
    other("Shortcut to Videos.lnk", windows_shortcut())
    other("setup.exe", b"MZ" + bytes(3000))
    other("photos.zip", b"PK\x03\x04" + bytes(2000))
    other("manual.pdf", b"%PDF-1.4\n" + bytes(2000))
    other("Some.Film.2009.720p.mkv.part", bytes(150000))
    other("clip.mp4.crdownload", bytes(90000))
    other("desktop.ini", b"[.ShellClassInfo]\r\n")
    other("Thumbs.db", bytes(3000))
    other("links.url", b"[InternetShortcut]\r\nURL=https://example.com/\r\n")
    other("budget.xlsx", b"PK\x03\x04" + bytes(5000))
    # Hidden on Linux and a Mac (dot names); a Mac leaves them on USB sticks.
    other("._IMG_4031.MOV", b"\x00\x05\x16\x07" + bytes(4092))
    other(".DS_Store", bytes(6148))

    # The big film, with what comes with such a download.
    big = "Movie.Name.2019.1080p.WEB-DL.x264-GRP"
    other(big + ".nfo", b"Release notes\n" * 40)
    other(big + ".srt", "1\n00:00:01,000 --> 00:00:03,000\nПривет 你好\n\n".encode())
    other(big + ".jpg", b"\xff\xd8\xff\xe0" + bytes(20000) + b"\xff\xd9")
    if not args.no_big:
        kinds[big + ".mkv"] = "media"   # made below
    else:
        video(big + ".mkv", 12, "1280x720", VIDEO_KINDS[15])

    # Files that look like media and can't play.
    other_bad = {
        "empty.mp4": b"",
        "random bytes.avi": bytes(rnd.getrandbits(8) for _ in range(60000)),
        "not really a video.mp4": b"<html><body>404 Not Found</body></html>\n" * 30,
    }
    for rel, data in other_bad.items():
        write(os.path.join(out, rel), data)
        kinds[rel] = "bad"

    # A series: identical episodes, so their sizes tie and names decide
    # (Episode 2 before Episode 10).
    season = "Series/Show Name (2021)/Season 01"
    first = video(season + "/Show Name - S01E01 - Pilot.mkv", 5, "640x360", VIDEO_KINDS[1])
    episodes = [season + "/Show Name - S01E%02d.mkv" % n for n in range(2, 13 if not args.small else 4)]
    other(season + "/Show Name - S01E01 - Pilot.srt", b"1\n00:00:00,500 --> 00:00:02,000\nHi\n\n")
    tie_source = video("Series/Show Name (2021)/Season 02/Episode 1.mp4", 3, "320x180", VIDEO_KINDS[0])
    ties = ["Series/Show Name (2021)/Season 02/Episode %d.mp4" % n for n in (2, 3, 10, 11, 20)]
    video("Series/Сериал/Сезон 1/Серия 1.mkv", 3, "320x180", VIDEO_KINDS[3 % len(VIDEO_KINDS)])
    video("Series/Сериал/Сезон 1/Серия 2.mkv", 3, "320x180", VIDEO_KINDS[3 % len(VIDEO_KINDS)])
    other("Series/Сериал/Сезон 1/описание.txt", "Описание сериала\n".encode())

    # Music: albums with covers, a playlist, Cyrillic and CJK names.
    albums = [
        ("Music/Артист - Альбом (2019)", ["Вступление", "Песня о ветре", "Ночь", "Финал"]),
        ("Music/周杰伦 - 范特西", ["爱在西元前", "简单爱", "忍者", "开不了口", "上海一九四三"]),
        ("Music/Various Artists/Summer Hits/CD1", ["%02d - Track %d" % (n, n) for n in range(1, 9)]),
        ("Music/Various Artists/Summer Hits/CD2", ["%02d - Track %d" % (n, n) for n in range(1, 9)]),
        ("Music/The Band - Live at the Hall", ["Intro", "Song One", "Song Two", "Encore"]),
        ("Music/podcasts", ["Episode %d – Ελληνικά" % n for n in range(1, 7)]),
    ]
    for folder, tracks in albums[: (6 if not args.small else 2)]:
        for n, t in enumerate(tracks):
            audio("%s/%s" % (folder, t), 3 + (n % 5), AUDIO_KINDS[(n + len(folder)) % len(AUDIO_KINDS)])
        other(folder + "/cover.jpg", b"\xff\xd8\xff\xe0" + bytes(9000) + b"\xff\xd9")
    other("Music/Артист - Альбом (2019)/folder.jpg", b"\xff\xd8\xff\xe0" + bytes(5000) + b"\xff\xd9")
    other("Music/Артист - Альбом (2019)/log.txt", b"EAC extraction log\n")
    other("Music/The Band - Live at the Hall/info.nfo", b"live\n")

    # A phone's camera roll, three deep.
    for n in range(0 if not args.small else 30, 40):
        size = "360x640" if n % 3 else "640x360"
        video("Phone backup/DCIM/Camera/VID_2024%04d_%06d.mp4" % (601 + n, 120000 + 731 * n), 1 + n % 4, size,
              VIDEO_KINDS[0] if n % 2 else VIDEO_KINDS[16])
    other("Phone backup/DCIM/Camera/IMG_0001.jpg", b"\xff\xd8\xff\xe0" + bytes(30000) + b"\xff\xd9")
    other("Phone backup/DCIM/.thumbnails/VID_thumb.jpg", bytes(500))

    # Lectures and a format zoo: one short film per kind of file.
    for n in range(1, 13 if not args.small else 3):
        video("Courses/Лекция %d – Введение в C++.mp4" % n, 3 + n % 3, "640x360", VIDEO_KINDS[0])
    other("Courses/slides.pdf", b"%PDF-1.4\n" + bytes(9000))
    for i, kind in enumerate(VIDEO_KINDS if not args.small else VIDEO_KINDS[:4]):
        video("Clips/format zoo/zoo %02d %s.%s" % (i + 1, kind[1][1].replace("lib", ""), kind[0]), 2, "320x240", kind)
    for i, kind in enumerate(AUDIO_KINDS if not args.small else AUDIO_KINDS[:3]):
        audio("Clips/sound zoo/zoo %02d %s.%s" % (i + 1, kind[1][1].replace("lib", ""), kind[0]), 2, kind)

    # Many more downloads: random names, sizes and formats.
    words = ["trailer", "funny", "dance", "tutorial", "gameplay", "recording", "интервью", "концерт",
             "旅行", "料理", "🎬 movie night", "remix", "lofi beats 🎧", "meeting", "webinar"]
    for n in range((120 if not args.small else 6)):
        w = words[n % len(words)]
        folder = ["", "Clips/", "Clips/old/", "Clips/old/2019/", "Telegram Desktop/", "WhatsApp Video/"][n % 6]
        if n % 4 == 3:
            audio("%s%s %d" % (folder, w, n), 2 + n % 7)
        else:
            video("%s%s %d" % (folder, w, n), 1 + n % 5, ["320x240", "480x270", "640x360", "256x144"][n % 4])

    # Very short clips, the smallest real media, so they come near the end
    # (auto-advance walks them).
    for n in range(1, 7):
        video("Clips/shorts/short %d.mp4" % n, 0.6, "160x90", VIDEO_KINDS[0])

    # Copies of the repository's own test clips.
    copies = 0
    data = os.path.join(REPO, "tests", "data")
    for name in sorted(os.listdir(data)):
        if name.endswith((".md", ".txt", ".py")) or copies >= (60 if not args.small else 5):
            continue
        dst = "From the repo/test clips/" + name
        os.makedirs(os.path.dirname(os.path.join(out, dst)), exist_ok=True)
        shutil.copy(os.path.join(data, name), os.path.join(out, dst))
        kinds[dst] = "not offered" if name.endswith(NOT_OFFERED) else "sample"
        copies += 1
    samples = os.path.join(REPO, "tests", "formats", "samples")
    for name in sorted(os.listdir(samples)):
        if name.endswith((".md", ".sh")):
            continue
        dst = "From the repo/new formats/" + name
        os.makedirs(os.path.dirname(os.path.join(out, dst)), exist_ok=True)
        shutil.copy(os.path.join(samples, name), os.path.join(out, dst))
        kinds[dst] = "not offered" if name.endswith(NOT_OFFERED) else "sample"

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for done in pool.map(run, [c for _, c in jobs]):
            pass

    # Ties: byte-for-byte copies.
    for rel in episodes:
        shutil.copy(os.path.join(out, first), os.path.join(out, rel))
        kinds[rel] = "media"
    for rel in ties:
        shutil.copy(os.path.join(out, tie_source), os.path.join(out, rel))
        kinds[rel] = "media"
    os.makedirs(os.path.join(out, "Clips/copies"), exist_ok=True)
    for rel in ("Clips/copies/cat video FINAL final (2).mp4", "Clips/copies/cat video FINAL final (2) - Copy.mp4"):
        shutil.copy(os.path.join(out, "cat video FINAL final (2).mp4"), os.path.join(out, rel))
        kinds[rel] = "media"

    # A download cut short: the first third of a real film.
    src = os.path.join(out, "Holiday 2024 – beach (1).mp4")
    with open(src, "rb") as f:
        head = f.read(os.path.getsize(src) // 3)
    write(os.path.join(out, "broken download.mkv"), head)
    kinds["broken download.mkv"] = "bad"
    # A Matroska cut short keeps its start: it plays what is there.
    src = os.path.join(out, first)
    with open(src, "rb") as f:
        head = f.read(os.path.getsize(src) // 2)
    write(os.path.join(out, "Series/half an episode.mkv"), head)
    kinds["Series/half an episode.mkv"] = "partial"

    # An .m3u beside its album, as rippers leave them.
    album = "Music/The Band - Live at the Hall"
    tracks = sorted(f for f in os.listdir(os.path.join(out, album)) if not f.endswith((".jpg", ".nfo")))
    other(album + "/playlist.m3u", ("\n".join(tracks) + "\n").encode())

    if not args.no_big:
        make_big(os.path.join(out, big + ".mkv"))

    def has_picture(rel):
        r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=codec_type",
                            "-of", "csv=p=0", os.path.join(out, rel)], stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL, text=True)
        return "video" in r.stdout

    looked = [rel for rel, kind in kinds.items() if kind in ("media", "sample", "partial")]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        pictures = dict(zip(looked, pool.map(has_picture, looked)))
    manifest = []
    for rel, kind in sorted(kinds.items()):
        manifest.append({"path": rel, "kind": kind, "size": os.path.getsize(os.path.join(out, rel)),
                         "picture": pictures.get(rel, False)})
    with open(os.path.join(out, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump({"files": manifest}, f, ensure_ascii=False, indent=1)
    counts = {}
    for e in manifest:
        counts[e["kind"]] = counts.get(e["kind"], 0) + 1
    total = sum(e["size"] for e in manifest)
    print("made %d files (%s), %.1f GB, in %s" % (len(manifest), counts, total / 1e9, out))


def make_big(path):
    """About 3.4 GB: a minute of 1080p H.264 at 7.5 Mb/s with AAC sound,
    repeated to an hour without re-encoding (the stream is copied, so it
    takes as long as writing the file)."""
    tmp = path + ".minute.mkv"
    run(FF + ["-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=24", "-f", "lavfi",
              "-i", "sine=frequency=330:sample_rate=48000", "-t", "60", "-c:v", "libx264", "-preset",
              "ultrafast", "-b:v", "7500k", "-maxrate", "7500k", "-bufsize", "7500k", "-g", "48",
              "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k", tmp])
    run(FF + ["-stream_loop", "59", "-i", tmp, "-c", "copy", "-map", "0", path])
    os.remove(tmp)


if __name__ == "__main__":
    sys.exit(main())
