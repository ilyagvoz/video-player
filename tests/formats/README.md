# Format playback test

Proves the player plays the files people actually have, and that the picture
really appears in its window. CI runs it on Linux for each pull request
(`.github/workflows/formats.yml`: one job, about 2-3 minutes). GitHub's macOS
and Windows machines are not used for this repository; on those systems the
same scripts run on the owner's own computers (see "Run it yourself").

1. **Make clips.** `generate_clips.py` uses FFmpeg on Ubuntu to make 48
   sample files, 1–2 seconds each (about 9 MB in all): video in many
   containers and codecs, and audio-only files. The same files then go to
   every system, so a difference between systems is the player's, not the
   samples'. CI makes them on the same machine that plays them. If FFmpeg can't make one of them, the run fails, unless that
   clip is named in `--allow-skip` (none is today).
2. **Play them in the real app.** `play_clips.py` starts the built
   `VideoPlayer` once per file, as a user would open a file, with
   `--exit-on-end` (the app quits at the end, exit code 1 if it couldn't
   play), `--mpv-option ao=null` (no sound card on CI) and `--test-hooks`
   (below). It also turns on the app's mpv IPC
   (`--mpv-option input-ipc-server=…`) to watch the app's own player.
3. **Check.** A file passes when all of these hold:
   - the app played it to the end by itself (exit code 0, mpv reported end
     of file) and at least 75% of its length was seen playing;
   - an audio decoder ran (when the file has sound);
   - for video, **what the app's window shows**: mid-clip the test asks the
     app for a picture of its video area, taken from the OpenGL widget's own
     framebuffer, the pixels the user sees. The picture inside the black
     bars must not be black or flat, and must have the clip's display shape
     (so a lost rotation or pixel aspect ratio fails);
   - for video, mpv's decoded frame (before drawing) must also be non-black
     with the right shape;
   - for the subtitle clip, mpv must be showing its subtitle line.

   Two **controls** must fail every time: an all-black video (it must be
   caught by the window check) and a text file named `.mp4` (the app must
   report it can't play it). If a control passes, the run fails: the checks
   would not catch a real fault on that machine.
4. **Report.** A Markdown table goes into the job summary and the
   `format-results-linux` artifact (with logs, the window pictures, the
   decoded frames, and pictures of the whole screen as extra evidence).
   `summarize.py` can join the results of several systems into one table.
   Any failure fails the workflow. CI plays the clips in two halves at
   once, each on its own virtual display, and joins the results. A clip
   that takes more than 5× its length plus 5 s is flagged "slow" (not a
   failure; CI machines have no GPU).

## The app's test hook

`--test-hooks` (hidden from `--help`) makes the app answer one mpv
`script-message`: `vp-test-grab <file.png>` saves
`QOpenGLWidget::grabFramebuffer()` of the video widget to that file, then the
app replies `vp-test-grab-done <file> ok|failed`. Without the flag the app
ignores the message. It only matters when something can talk to mpv, which
the app allows only when started with `--mpv-option input-ipc-server=…`.

## What is covered

| Video | Audio-only |
|---|---|
| MP4: H.264/AAC, H.264 10-bit, HEVC, HEVC 10-bit, AV1; portrait; rotated by metadata; 4K 60 fps; no sound track | MP3 |
| MOV: H.264/AAC, ProRes 422/PCM | M4A: AAC, Apple Lossless (ALAC) |
| MKV: VP9/Opus, AV1/Opus, H.264/FLAC, HEVC/AC-3 5.1, H.264/E-AC-3 5.1, H.264/DTS 5.1, HEVC 4K 10-bit, HEVC 10-bit HDR10, H.264 with SRT subtitles | raw AAC (ADTS) |
| WebM: VP8/Vorbis, VP9/Opus at an odd size (333x187) | FLAC, FLAC 24-bit 96 kHz |
| AVI: MPEG-4 Part 2 (XviD)/MP3, Motion JPEG/PCM | WAV, AIFF |
| WMV (WMV 8/WMA 2), FLV (Sorenson/MP3, H.264/AAC) | Ogg Vorbis, Opus |
| MPEG-TS H.264/AAC, interlaced MPEG-2 (TV recording), Blu-ray .m2ts HEVC/AC-3 | WMA |
| MPEG-2 program stream (DVD, anamorphic 16:9) | AC-3 5.1, E-AC-3 5.1, DTS 5.1 |
| 3GP H.263/AAC, Ogg Theora/Vorbis | Matroska audio (MKA) |

Not covered: WMV 9 / VC-1 (FFmpeg has no encoder for it, and no sample file
is committed), Dolby TrueHD, DTS-HD MA, H.266/VVC, RealMedia, Dolby Vision,
image subtitles (PGS, VobSub), long files and seeking. libmpv decodes these
too; they are not tested here.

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

- The window check was proven by breaking the app on purpose: with the
  video widget changed to draw nothing (it only clears to black), all 33
  video clips fail with "app window shows a black or blank picture", and the
  audio-only clips still pass. Ignoring rotation or pixel aspect ratio fails
  the rotated and DVD clips on shape.
- With `ao=null` and mpv's default 0.4 s of audio buffering, mpv reports the
  end of an audio file while its last 0.4 s is still queued; the app then
  quits, so the last position seen is short of the end. The script shrinks
  the buffers (`ao-null-buffer`, `audio-buffer`) and counts mpv's own
  end-of-file report as proof of reaching the end. This is a test-only
  effect: in normal use mpv plays out the buffer.
- The CI machine has no GPU: Linux uses Mesa's software OpenGL on Xvfb,
  where mpv's full renderer draws some clips black or only partly though
  they decode fine, so the CI run uses mpv's `gpu-dumb-mode=yes`, which draws
  them correctly. A real GPU is not tested on CI.
- Earlier runs on GitHub's macOS and Windows machines, which this repository
  no longer uses, found the same on the Mac VM ("Apple Software Renderer":
  VP8, MJPEG and Sorenson black or partly drawn without `gpu-dumb-mode`), and
  that the Windows VM's Qt fell back to its Mesa software OpenGL
  (`opengl32sw.dll`), where the full renderer worked. They also found ProRes
  slow on the Mac VM: with `hwdec=auto-safe`, mpv first tried Apple's
  VideoToolbox, which failed there ("output image buffer is null: -19092")
  before decoding in software, so a 1 s clip took about 30 s (about 3 s with
  `hwdec=no`). Real Macs normally decode ProRes in VideoToolbox; run the test
  on your own Mac to see (see "Run it yourself").
- `QT_QPA_PLATFORM=offscreen` isn't used: with Ubuntu 24.04's Qt 6.4 the app
  crashes there (its OpenGL video widget gets no context, then Qt's repaint
  crashes). The tests use a real or virtual display.
- On Windows the app is a GUI program and writes nothing to the console, so
  its per-clip logs there are empty.
