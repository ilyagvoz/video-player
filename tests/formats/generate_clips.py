#!/usr/bin/env python3
"""Generate short sample clips in many video and audio formats with FFmpeg.

Each clip is 1-2 seconds of a moving colour test pattern (video) and/or a sine
tone (audio), small enough to make in CI on every run. A manifest.json next to
the clips describes each one for play_clips.py:

    {"clips": [{"name", "file", "kind": "video"|"audio", "container",
                "video_codec", "audio_codec", "display_w", "display_h",
                "duration", "note"}],
     "controls": [same fields + "control": "black"|"unplayable"],
     "skipped": [{"name", "reason"}]}

display_w/display_h are the size the picture should be shown at (after
rotation and pixel aspect ratio); play_clips.py checks the player's picture
against them.

Usage:
    python3 tests/formats/generate_clips.py OUT_DIR [--ffmpeg PATH] [--only NAME,...]

A clip that this FFmpeg can't encode (no such encoder) is listed under
"skipped" with FFmpeg's reason, and the script fails, unless that clip is
named in --allow-skip. It also fails if fewer than --min-clips (default 20)
clips were made.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

# Moving, colourful pattern: never black, so a black frame means a fault.
# (testsrc2 rounds odd sizes down; scale afterwards for an odd-sized clip.)
def vsrc(w, h, rate=25, dur=2.0):
    return ["-f", "lavfi", "-i", f"testsrc2=size={w}x{h}:rate={rate}:duration={dur}"]


def asrc(rate=48000, dur=2.0, freq=440, layout="stereo"):
    return ["-f", "lavfi", "-i",
            f"sine=frequency={freq}:sample_rate={rate}:duration={dur},"
            f"aformat=channel_layouts={layout}"]


X264 = ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv420p"]
X265 = ["-c:v", "libx265", "-preset", "ultrafast", "-crf", "34", "-x265-params", "log-level=error"]
AAC = ["-c:a", "aac", "-b:a", "64k"]

# Fields: name, file, container, vc/ac (video/audio codec as shown in the
# report), kind ("audio" for audio-only), size (display w, h), dur (seconds,
# default 2.0; must match the durations in args), args.
# `args` are FFmpeg arguments between "-y" and the output file. Inputs come
# first (video then audio); -shortest keeps the streams the same length.
CLIPS = [
    # ---- video ------------------------------------------------------------
    dict(name="mp4_h264_aac", file="mp4_h264_aac.mp4", container="MP4", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC + ["-movflags", "+faststart"]),
    dict(name="mp4_hevc_aac", file="mp4_hevc_aac.mp4", container="MP4", vc="HEVC (H.265)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-tag:v", "hvc1"] + AAC),
    dict(name="mp4_hevc10_aac", file="mp4_hevc10_aac.mp4", container="MP4", vc="HEVC Main 10 (10-bit)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-pix_fmt", "yuv420p10le", "-tag:v", "hvc1"] + AAC),
    dict(name="mp4_av1_aac", file="mp4_av1_aac.mp4", container="MP4", vc="AV1", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p"] + AAC),
    dict(name="mov_h264_aac", file="mov_h264_aac.mov", container="QuickTime MOV", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC),
    dict(name="mov_prores_pcm", dur=1.0, file="mov_prores_pcm.mov", container="QuickTime MOV", vc="Apple ProRes 422", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "prores_ks", "-profile:v", "2", "-c:a", "pcm_s16le"]),
    dict(name="mkv_vp9_opus", file="mkv_vp9_opus.mkv", container="Matroska MKV", vc="VP9", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_av1_opus", file="mkv_av1_opus.mkv", container="Matroska MKV", vc="AV1", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libsvtav1", "-preset", "12", "-crf", "45", "-pix_fmt", "yuv420p", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_h264_flac", file="mkv_h264_flac.mkv", container="Matroska MKV", vc="H.264", ac="FLAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + ["-c:a", "flac"]),
    dict(name="mkv_hevc_ac3", file="mkv_hevc_ac3.mkv", container="Matroska MKV", vc="HEVC (H.265)", ac="Dolby Digital AC-3 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X265 + ["-c:a", "ac3", "-b:a", "192k"]),
    dict(name="webm_vp8_vorbis", file="webm_vp8_vorbis.webm", container="WebM", vc="VP8", ac="Vorbis",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "300k", "-c:a", "libvorbis", "-q:a", "2"]),
    dict(name="webm_vp9_opus_odd", file="webm_vp9_opus_odd.webm", container="WebM", vc="VP9, odd size 333x187", ac="Opus",
         size=(333, 187), args=vsrc(334, 188) + asrc() + ["-vf", "scale=333:187","-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "200k", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="avi_mpeg4_mp3", file="avi_mpeg4_mp3.avi", container="AVI", vc="MPEG-4 Part 2 (XviD tag)", ac="MP3",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "mpeg4", "-q:v", "6", "-vtag", "XVID", "-c:a", "libmp3lame", "-b:a", "96k"]),
    dict(name="avi_mjpeg_pcm", dur=1.0, file="avi_mjpeg_pcm.avi", container="AVI", vc="Motion JPEG", ac="PCM 16-bit",
         size=(320, 180), args=vsrc(320, 180, dur=1.0) + asrc(dur=1.0) + ["-c:v", "mjpeg", "-q:v", "8", "-pix_fmt", "yuvj420p", "-c:a", "pcm_s16le"]),
    dict(name="wmv_wmv2_wma", file="wmv_wmv2_wma.wmv", container="Windows Media (ASF)", vc="WMV 8 (wmv2)", ac="WMA 2",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "wmv2", "-b:v", "500k", "-c:a", "wmav2", "-b:a", "64k"]),
    dict(name="flv_flv1_mp3", file="flv_flv1_mp3.flv", container="Flash Video FLV", vc="Sorenson Spark (flv1)", ac="MP3",
         size=(320, 240), args=vsrc(320, 240) + asrc(rate=44100) + ["-c:v", "flv", "-q:v", "6", "-c:a", "libmp3lame", "-b:a", "64k"]),
    dict(name="flv_h264_aac", file="flv_h264_aac.flv", container="Flash Video FLV", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc(rate=44100) + X264 + AAC),
    dict(name="ts_h264_aac", file="ts_h264_aac.ts", container="MPEG-TS", vc="H.264", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X264 + AAC + ["-f", "mpegts"]),
    dict(name="m2ts_hevc_ac3", file="m2ts_hevc_ac3.m2ts", container="MPEG-TS (Blu-ray .m2ts)", vc="HEVC (H.265)", ac="AC-3",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265 + ["-c:a", "ac3", "-b:a", "128k", "-mpegts_m2ts_mode", "1", "-f", "mpegts"]),
    dict(name="mpg_mpeg2_mp2_dvd", file="mpg_mpeg2_mp2_dvd.mpg", container="MPEG-2 Program Stream", vc="MPEG-2, 720x480 anamorphic 16:9", ac="MPEG Layer II",
         size=(853, 480), args=vsrc(720, 480, rate=30) + asrc() + ["-c:v", "mpeg2video", "-q:v", "6", "-aspect", "16:9", "-c:a", "mp2", "-b:a", "128k", "-f", "vob"]),
    dict(name="3gp_h263_aac", file="3gp_h263_aac.3gp", container="3GP (mobile)", vc="H.263", ac="AAC mono",
         size=(176, 144), args=vsrc(176, 144, rate=15) + asrc(rate=22050, layout="mono") + ["-c:v", "h263", "-q:v", "8", "-c:a", "aac", "-b:a", "32k"]),
    dict(name="ogv_theora_vorbis", file="ogv_theora_vorbis.ogv", container="Ogg OGV", vc="Theora", ac="Vorbis",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libtheora", "-q:v", "5", "-c:a", "libvorbis", "-q:a", "2"]),
    dict(name="mp4_h264_portrait", file="mp4_h264_portrait.mp4", container="MP4", vc="H.264, portrait 360x640 (phone video)", ac="AAC",
         size=(360, 640), args=vsrc(360, 640, rate=30) + asrc() + X264 + AAC),
    dict(name="mp4_h264_rotated90", file="mp4_h264_rotated90.mp4", container="MP4", vc="H.264, 640x360 stored, rotated 90° by metadata", ac="AAC",
         size=(360, 640), pre="rotate", args=vsrc(640, 360) + asrc() + X264 + AAC),
    dict(name="mp4_h264_4k60", dur=1.0, file="mp4_h264_4k60.mp4", container="MP4", vc="H.264, 4K 3840x2160 60 fps", ac="AAC",
         size=(3840, 2160), args=vsrc(3840, 2160, rate=60, dur=1.0) + asrc(dur=1.0) + ["-c:v", "libx264", "-preset", "ultrafast", "-crf", "40", "-pix_fmt", "yuv420p"] + AAC),
    dict(name="mkv_hevc_4k", dur=1.0, file="mkv_hevc_4k.mkv", container="Matroska MKV", vc="HEVC, 4K 3840x2160 10-bit", ac="Opus",
         size=(3840, 2160), args=vsrc(3840, 2160, rate=24, dur=1.0) + asrc(dur=1.0) + X265 + ["-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mp4_h264_noaudio", file="mp4_h264_noaudio.mp4", container="MP4", vc="H.264, no sound track", ac="(none)",
         size=(640, 360), args=vsrc(640, 360) + X264 + ["-an"]),
    dict(name="mp4_h264_10bit", file="mp4_h264_10bit.mp4", container="MP4", vc="H.264 High 10 (10-bit)", ac="AAC",
         size=(640, 360), args=vsrc(640, 360) + asrc() + ["-c:v", "libx264", "-preset", "veryfast", "-crf", "32", "-pix_fmt", "yuv420p10le"] + AAC),
    dict(name="mkv_hevc10_hdr10", file="mkv_hevc10_hdr10.mkv", container="Matroska MKV", vc="HEVC 10-bit HDR10 (PQ, BT.2020)", ac="Opus",
         size=(640, 360), args=vsrc(640, 360) + asrc() + X265[:-2] + [
             "-x265-params", "log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:"
             "master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):max-cll=1000,400:hdr10=1",
             "-pix_fmt", "yuv420p10le", "-c:a", "libopus", "-b:a", "48k"]),
    dict(name="mkv_h264_eac3", file="mkv_h264_eac3.mkv", container="Matroska MKV", vc="H.264", ac="Dolby Digital Plus E-AC-3 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X264 + ["-c:a", "eac3", "-b:a", "192k"]),
    dict(name="mkv_h264_dts", file="mkv_h264_dts.mkv", container="Matroska MKV", vc="H.264", ac="DTS 5.1",
         size=(640, 360), args=vsrc(640, 360) + asrc(layout="5.1") + X264 + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k"]),
    dict(name="mkv_h264_aac_srt", file="mkv_h264_aac_srt.mkv", container="Matroska MKV", vc="H.264, with an SRT subtitle track (marked default)", ac="AAC",
         size=(640, 360), subtitle="Subtitle test line", files={"subs.srt": "1\n00:00:00,000 --> 00:00:02,000\nSubtitle test line\n"},
         args=vsrc(640, 360) + asrc() + ["-i", "{dir}/subs.srt", "-map", "0:v", "-map", "1:a", "-map", "2:s"] + X264 + AAC + ["-c:s", "srt", "-disposition:s:0", "default"]),
    dict(name="ts_mpeg2_interlaced", file="ts_mpeg2_interlaced.ts", container="MPEG-TS (DVB TV recording)", vc="MPEG-2, 720x576 interlaced, 4:3", ac="MPEG Layer II",
         size=(768, 576), args=vsrc(720, 576) + asrc() + ["-vf", "interlace", "-c:v", "mpeg2video", "-flags", "+ildct+ilme", "-q:v", "6", "-aspect", "4:3", "-c:a", "mp2", "-b:a", "128k", "-f", "mpegts"]),
    # ---- audio only -------------------------------------------------------
    dict(name="audio_mp3", file="audio_mp3.mp3", container="MP3", ac="MP3", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "libmp3lame", "-b:a", "128k"]),
    dict(name="audio_m4a_aac", file="audio_m4a_aac.m4a", container="MPEG-4 audio M4A", ac="AAC", kind="audio",
         args=asrc() + AAC),
    dict(name="audio_aac_adts", file="audio_aac_adts.aac", container="raw AAC (ADTS)", ac="AAC", kind="audio",
         args=asrc() + AAC + ["-f", "adts"]),
    dict(name="audio_m4a_alac", file="audio_m4a_alac.m4a", container="MPEG-4 audio M4A", ac="Apple Lossless (ALAC)", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "alac"]),
    dict(name="audio_flac", file="audio_flac.flac", container="FLAC", ac="FLAC", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "flac"]),
    dict(name="audio_flac_24bit_96k", file="audio_flac_24bit_96k.flac", container="FLAC", ac="FLAC 24-bit 96 kHz (hi-res)", kind="audio",
         args=asrc(rate=96000) + ["-c:a", "flac", "-sample_fmt", "s32"]),
    dict(name="audio_wav", file="audio_wav.wav", container="WAV", ac="PCM 16-bit", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "pcm_s16le"]),
    dict(name="audio_aiff", file="audio_aiff.aiff", container="AIFF", ac="PCM 16-bit big-endian", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "pcm_s16be"]),
    dict(name="audio_ogg_vorbis", file="audio_ogg_vorbis.ogg", container="Ogg", ac="Vorbis", kind="audio",
         args=asrc() + ["-c:a", "libvorbis", "-q:a", "3"]),
    dict(name="audio_opus", file="audio_opus.opus", container="Ogg Opus", ac="Opus", kind="audio",
         args=asrc() + ["-c:a", "libopus", "-b:a", "64k"]),
    dict(name="audio_wma", file="audio_wma.wma", container="Windows Media Audio (ASF)", ac="WMA 2", kind="audio",
         args=asrc(rate=44100) + ["-c:a", "wmav2", "-b:a", "96k"]),
    dict(name="audio_ac3", file="audio_ac3.ac3", container="raw AC-3", ac="Dolby Digital AC-3 5.1", kind="audio",
         args=asrc(layout="5.1") + ["-c:a", "ac3", "-b:a", "192k"]),
    dict(name="audio_eac3", file="audio_eac3.eac3", container="raw E-AC-3", ac="Dolby Digital Plus E-AC-3 5.1", kind="audio",
         args=asrc(layout="5.1") + ["-c:a", "eac3", "-b:a", "192k"]),
    dict(name="audio_dts", file="audio_dts.dts", container="raw DTS", ac="DTS 5.1", kind="audio",
         args=asrc(layout="5.1") + ["-c:a", "dca", "-strict", "-2", "-b:a", "768k"]),
    dict(name="audio_mka_opus", file="audio_mka_opus.mka", container="Matroska audio MKA", ac="Opus", kind="audio",
         args=asrc() + ["-c:a", "libopus", "-b:a", "64k"]),
]

# Controls: files that MUST fail, so every run also proves its checks can
# fail on that machine. play_clips.py counts a control as passed only when it
# fails for the expected reason ("black" or "unplayable").
CONTROLS = [
    dict(name="control_black_video", file="control_black_video.mp4", container="MP4",
         vc="H.264, all-black picture", ac="AAC", size=(640, 360), expect="black",
         args=["-f", "lavfi", "-i", "color=c=black:size=640x360:rate=25:duration=2"] + asrc() + X264 + AAC),
    dict(name="control_not_media", file="control_not_media.mp4", container="(text file named .mp4)",
         vc="—", ac="—", expect="unplayable", text="This is not a video file.\n"),
]


def run(cmd, log):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    log.write("$ " + " ".join(cmd) + "\n" + proc.stdout + "\n")
    return proc


def last_error(text):
    lines = [l.strip() for l in text.strip().splitlines() if l.strip()]
    for l in reversed(lines):
        if "Unknown encoder" in l or "Encoder not found" in l or "not found" in l.lower():
            return l
    return lines[-1] if lines else "ffmpeg failed"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out_dir")
    ap.add_argument("--ffmpeg", default=shutil.which("ffmpeg") or "ffmpeg")
    ap.add_argument("--only", default="", help="comma-separated clip names")
    ap.add_argument("--min-clips", type=int, default=20)
    ap.add_argument("--allow-skip", default="",
                    help="comma-separated clip names that may be skipped; any other skip fails")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    only = {n for n in args.only.split(",") if n}
    clips, controls, skipped = [], [], []
    log_path = os.path.join(args.out_dir, "generate.log")
    with open(log_path, "w", encoding="utf-8") as log:
        ver = run([args.ffmpeg, "-hide_banner", "-version"], log).stdout.splitlines()
        print(ver[0] if ver else "ffmpeg: version unknown")
        for c in CLIPS + CONTROLS:
            if only and c["name"] not in only:
                continue
            kind = c.get("kind", "video")
            out = os.path.join(args.out_dir, c["file"])
            base = [args.ffmpeg, "-hide_banner", "-loglevel", "error", "-y"]
            helpers = []
            for fname, text in c.get("files", {}).items():   # e.g. a subtitle file
                fpath = os.path.join(args.out_dir, fname)
                with open(fpath, "w", encoding="utf-8") as f:
                    f.write(text)
                helpers.append(fpath)
            c = dict(c, args=[a.replace("{dir}", args.out_dir) for a in c.get("args", [])])
            if "text" in c:
                with open(out, "w", encoding="utf-8") as f:
                    f.write(c["text"])
                p = subprocess.CompletedProcess([], 0, "")
            elif c.get("pre") == "rotate":
                # Encode upright, then copy into a new file whose display
                # matrix says "rotate 90°" (what phones write).
                plain = out + ".plain.mp4"
                p = run(base + c["args"] + ["-shortest", plain], log)
                if p.returncode == 0:
                    p = run(base + ["-display_rotation", "90", "-i", plain, "-c", "copy", out], log)
                if os.path.exists(plain):
                    os.remove(plain)
            else:
                p = run(base + c["args"] + (["-shortest"] if kind == "video" and "-an" not in c["args"] else []) + [out], log)
            for fpath in helpers:
                os.remove(fpath)
            if p.returncode != 0 or not os.path.exists(out) or os.path.getsize(out) == 0:
                reason = last_error(p.stdout)
                skipped.append({"name": c["name"], "reason": reason})
                print(f"SKIP {c['name']}: {reason}")
                if os.path.exists(out):
                    os.remove(out)
                continue
            w, h = c.get("size", (0, 0))
            dur = c.get("dur", 2.0)
            entry = {
                "name": c["name"], "file": c["file"], "kind": kind,
                "container": c["container"], "video_codec": c.get("vc", ""),
                "audio_codec": c.get("ac", ""), "display_w": w, "display_h": h,
                "duration": dur, "bytes": os.path.getsize(out),
            }
            if "subtitle" in c:
                entry["subtitle"] = c["subtitle"]
            if "expect" in c:
                entry["control"] = c["expect"]
                controls.append(entry)
            else:
                clips.append(entry)
            print(f"made {c['file']:28s} {os.path.getsize(out) // 1024:6d} KB")

    with open(os.path.join(args.out_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump({"clips": clips, "controls": controls, "skipped": skipped}, f, indent=2)
    nv = sum(1 for c in clips if c["kind"] == "video")
    print(f"{len(clips)} clips ({nv} video, {len(clips) - nv} audio-only), "
          f"{len(controls)} controls, {len(skipped)} skipped")
    allowed = {n for n in args.allow_skip.split(",") if n}
    not_allowed = [sk["name"] for sk in skipped if sk["name"] not in allowed]
    if not_allowed:
        print(f"error: could not make {', '.join(not_allowed)} (not on --allow-skip)", file=sys.stderr)
        return 1
    if len(clips) < args.min_clips:
        print(f"error: fewer than {args.min_clips} clips were made", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
