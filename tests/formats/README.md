# Format playback test

Proves the player plays the files people actually have, on every system it
ships for. CI runs it on each pull request (`.github/workflows/formats.yml`):

1. **Make clips.** `generate_clips.py` uses FFmpeg on Ubuntu to make about 40
   sample files, 1–2 seconds each (about 8 MB in all): video in many
   containers and codecs, and audio-only files. The same files then go to
   every system, so a difference between systems is the player's, not the
   samples'.
2. **Play them in the real app.** `play_clips.py` starts the built
   `VideoPlayer` once per file, exactly as a user would open a file, with
   `--exit-on-end` (the app quits at the end, exit code 1 if it couldn't
   play) and `--mpv-option ao=null` (no sound card on CI). It also turns on
   the app's mpv IPC (`--mpv-option input-ipc-server=…`) to watch the app's
   own player while it plays.
3. **Check.** A file passes when the app played it to the end by itself
   (exit code 0, mpv reported end of file), an audio decoder ran (when the
   file has sound), and for video a decoder ran and a captured frame is not
   black and has the right shape (so lost rotation or pixel aspect fails).
   Two **controls** must fail every time: an all-black video (must fail the
   black check) and a text file named `.mp4` (the app must report it can't
   play it). If a control passes, the run fails: the checks would not catch
   a real fault on that machine.
4. **Report.** A Markdown table per system goes into the job summary and the
   `format-results-<os>` artifact (with logs, the captured frames and, as
   evidence, a picture of the screen during playback). The **Format results
   table** job combines the three into one table (`format-results-table`
   artifact). Any failure fails the workflow.

## What is covered

| Video | Audio-only |
|---|---|
| MP4: H.264/AAC, HEVC, HEVC 10-bit, AV1; portrait; rotated by metadata; 4K 60 fps; no sound track | MP3 |
| MOV: H.264/AAC, ProRes 422/PCM | M4A: AAC, Apple Lossless (ALAC) |
| MKV: VP9/Opus, AV1/Opus, H.264/FLAC, HEVC/AC-3 5.1, HEVC 4K 10-bit | raw AAC (ADTS) |
| WebM: VP8/Vorbis, VP9/Opus at an odd size (333x187) | FLAC, FLAC 24-bit 96 kHz |
| AVI: MPEG-4 Part 2 (XviD)/MP3, Motion JPEG/PCM | WAV, AIFF |
| WMV (WMV 8/WMA 2), FLV (Sorenson/MP3, H.264/AAC) | Ogg Vorbis, Opus |
| MPEG-TS H.264/AAC, Blu-ray .m2ts HEVC/AC-3 | WMA |
| MPEG-2 program stream (DVD, anamorphic 16:9) | AC-3 5.1 |
| 3GP H.263/AAC, Ogg Theora/Vorbis | Matroska audio (MKA) |

Not covered, because FFmpeg on a stock runner can't encode them or the files
would be too big for every CI run: Dolby TrueHD/DTS-HD, H.266/VVC, RealMedia,
DivX 3, HDR10/Dolby Vision metadata, subtitles. libmpv decodes these too; they
are not tested here.

## Run it yourself

```sh
python3 tests/formats/generate_clips.py /tmp/clips            # needs ffmpeg
pip install pillow
python3 tests/formats/play_clips.py --app build/bin/VideoPlayer \
    --clips /tmp/clips --out /tmp/results --label "my machine"
#   macOS:   --app build/bin/VideoPlayer.app/Contents/MacOS/VideoPlayer
#   Windows: --app build\bin\VideoPlayer.exe   (Qt's bin folder on PATH)
#   Linux without a display: xvfb-run -a python3 ... --mpv-option gpu-dumb-mode=yes
```

`--only mp4_h264_aac,audio_flac` plays just those; `--screen-grab` also saves a
picture of the whole screen per video clip.

## Notes on the method

- The frame is mpv's "video" screenshot: the decoded picture the app is about
  to draw, before rotation. The check turns it by the rotation mpv reports
  before comparing shapes. The screen pictures show the drawn window itself,
  but they are evidence only, not a pass/fail input (desktops differ).
- With `ao=null` and mpv's default 0.4 s of audio buffering, mpv reports the
  end of an audio file while its last 0.4 s is still queued; the app then
  quits, so the last position seen is short of the end. The script shrinks
  the buffers (`ao-null-buffer`, `audio-buffer`) and counts mpv's own
  end-of-file report as proof of reaching the end. This is a test-only
  effect: in normal use mpv plays out the buffer.
- Linux CI has no GPU: Mesa's software OpenGL on Xvfb, with mpv's
  `gpu-dumb-mode=yes` (otherwise frames render black).
- `QT_QPA_PLATFORM=offscreen` isn't used: with Ubuntu 24.04's Qt 6.4 the app
  crashes there (its OpenGL video widget gets no context, then Qt's repaint
  crashes). The tests use a real or virtual display.
