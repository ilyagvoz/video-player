# Seeking: keys, the seek bar, and files that are hard to seek in

What happens when someone moves through a file, and what the player does for
files that mpv or FFmpeg can't seek in properly by themselves. How each rule
came about, with every measurement, is in
[archive/seeking.md](archive/seeking.md); `tests/tst_seek.cpp` measures.

## The rules

| Input | What the player does |
|---|---|
| Right / Left, one press | An **exact** seek of 5 s (Shift: 30 s), even where keyframes are far apart. |
| Right / Left **held down**, or pressed faster than every 200 ms | Each repeat is a **keyframe** seek, which shows a picture fast. Every press still counts 5 s, and 250 ms after the last one an exact seek lands where the presses lead. |
| Right / Left pressed again **before the last seek is done** | A keyframe seek, which shows a picture at once, then the exact one. |
| A click on the seek bar | One exact seek to the clicked time. |
| Dragging the handle | Keyframe seeks while it moves; letting go lands exactly where the handle is. |

A press while a film is still opening counts once it has opened
(`MainWindow::Private::seekBy`).

Two things make a held key or a drag show pictures as it goes
(`MpvPlayer::seekTo`):

- **Pacing.** While a keyframe seek runs, the next one waits for its picture,
  and only the newest waiting one is kept. Otherwise each seek would cancel the
  one before it, and nothing would show. An exact seek, which can decode for
  seconds, is replaced at once.
- **Never backwards.** A keyframe seek that would move the picture against the
  way the seeks go is skipped. The final exact seek lands on the target.

## The bar and the time stay honest

- While a seek runs, the bar and the time show **where it goes**, and never
  jump back to where the picture was (`MpvPlayer::position()`).
- Paused on a song, mpv's time after a seek reads short by what the sound
  output holds. The bar and the next press go by the target instead, while mpv
  is at most 1 s short of it (`m_seekHeld`, and `m_resumeHeld` as it plays on).
- **The window never waits for mpv.** A plain read or set of an mpv property can
  hold the window for 0.2 s or more while a film plays. During a film's skips
  mpv is asked, and answers with an event (`readAheadFor()`; `tst_player`
  `skipsNeverWaitForMpv`). Keep new code to this.
- While the seek bar is held with the mouse, the file stays, also at its end:
  the hand may still go back. Letting go at the end of a playing file ends it.
- Paused in a film, a skip to its end stays on its last picture. A song that is
  paused and taken to its end ends, and the next file waits paused.

## Past the end

The list's last file stops on its last frame, paused
(`MpvPlayer::setHoldAtEnd`). A seek to the end is not made while mpv holds the
file there: it would undo the end, and the list would no longer count as
finished. What Play, Left and new files do from there is in
[design.md](design.md), "End of the list".

## A seek that can't be made

A live stream, or a file read from a pipe, can be seeked only within what mpv
has read. Farther, mpv drops the seek and never says that it is done. The player
ends it itself (`MpvPlayer::checkSeekIgnored`), and the clock and the bar go back
to where the picture is.

## Files that need help to land where asked

| File | What goes wrong by itself | What the player does |
|---|---|---|
| MPEG-TS and MPEG-PS (FLV near its end) | There is no index, and FFmpeg finds the keyframe *after* the target, or none near the end | Seeks again from further back (`hr-seek-demuxer-offset`), up to six times and 60 s, then keeps what worked for that file. A seek to within a second of the start goes from the first byte. |
| HEVC in MPEG-TS | A seek lands on a picture that can't be decoded alone (grey blocks, or nothing) | Measures the gap between random-access pictures as the file opens (`tsjoin::keyframeGap()`), and starts exact seeks that much earlier |
| MPEG-TS joined from pieces whose clocks start again | Wrong length; skips land in the wrong piece | Reads it through a stream that moves the later pieces' times on (`vpts://`, `TsJoins.h`) |
| MPEG-TS with several TV channels | The clock starts hours in | The same stream leaves the other channels out |
| MPEG-TS and raw video still being written, or just finished | mpv waits at the end for more | Reads it through the growing-file stream (`GrowingMatroska.h`), which waits only while the file grows |
| ADPCM WAV whose header misstates its bytes per second | Skips land far off | Puts those four bytes right as the file is read (`vpwav://`, `WavHeaderFix.h`) |
| FLAC or Speex in Ogg | The sound starts up to a page early | Starts exact seeks 2 s (FLAC) or 16 s (Speex) earlier |
| RealMedia written by FFmpeg | Every sound packet is stamped 0:00; no index | Puts the times right (`Ra144TimeFix.h`), and reads the file whole ahead (`RealMediaIndex.h`) |
| Musepack SV8, small Dahua exports (`.dav`) | Skips land late, or a minute off | Reads the file whole into mpv's cache (`localstreams::isMusepackFileName`, `isDahuaExport`) |
| NuppelVideo, THP, Nullsoft video, FLAC with very big frames | FFmpeg's seek ends playback | Reads it straight through and seeks among what mpv holds (`isUnindexedFilm`, `isFlacOfBigFrames`) |
| TiVo recordings (`.ty`) | FFmpeg can't seek; the clock can roll over | Read straight through, with the times moved on (`TiVoClock.h`) |
| Amiga samples (`.8svx`, `.iff`, `.16sv`) | The whole sound is one piece | Read as an AIFF of the same sound (`AmigaSound.h`) |
| MP4 or MOV whose tracks all start late | Starts at 0:10, with the wrong length | Has mpv look for the start, for that file (`containercrop::Header::startsAt`) |

These streams are read-only and change what mpv reads, never the file on disk.
Which one a file needs is decided as mpv opens it, on a thread of its own
(`src/player/LocalStreams.h`), so a stalled drive doesn't hold the window.

In a file read straight through, a place that mpv doesn't hold is reached by
reading on to it, or by opening the file again from its start, out of sight
(`MpvPlayer::startReach()`).

**Known limits.** In a Dahua export of more than 128 MiB, a skip of less than a
minute ahead can land far off for a moment, except with an FFmpeg that has
Video Player's own fix (the Mac's: [packaging/ffmpeg-patches](../packaging/ffmpeg-patches/README.md)).
Surround FLAC with frames over about 200 KB (6 or 8 channels at 192 kHz) can't be
played.

## Sound stored as changes from one sample to the next

Some game and phone sound stores each sample as a change from the one before,
with nothing in the file to start afresh from: High Voltage's ALP (.tun, .pcm),
Capcom's MCA, Yamaha's SMAF (.mmf), Dreamcast streams (.str), Westwood's .aud,
Olympus dictation in LP mode (.dss) and Xilam's DERF (.adp). Decoded from
anywhere but the start, the sound is wrong to the end of the file. So every seek
in these decodes from the file's start (`medialength::soundFromStart()`).

A skip near the end of an hour-long file takes 0.35 to 4 s, by format. While mpv
decodes for one skip, the next waits, the newest only. G.729 (.g729, .act) is
left alone: its sound settles by itself. The format check skips once in every
clip of steady sound and compares what follows
(`tests/formats/skip_sound.py`).

## Files whose length is wrong or missing

The seek bar needs a true length. Where a file states none, or a wrong one, the
player counts it in the background (`src/player/MediaLength.h`,
`SoundLength.h`), from the file's own marks, without decoding:

- **States none:** MP3 with no Xing or VBRI header; AVI whose header was never
  filled in; raw video (Motion JPEG, MPEG-1/2/4, H.261, H.263, AV1); FLIC;
  raw TrueHD and MLP; aptX and SBC; AMV; recordings written live to Matroska or
  WebM.
- **States too much:** Matroska, MP4, MP3, AVI, FLAC, WavPack, APE, TTA, WAV
  and AIFF that were cut short. The bar spans what is there, and the end is told
  as early. What the player does with a file that is still coming is in
  [damaged-files.md](damaged-files.md).
- **Can't be told:** Ogg, Opus, WMA, CAF, W64, AC-3, DTS and MPEG-TS give no sign
  that they were cut. They just end.

Until a count is in, the length may be an estimate, which grows as playback
passes it. Seeks aren't cut to an estimate.

A count reads up to the whole file, which can take long on a slow drive. Each
one asks at every step whether to go on, and stops when the player closes or the
next file starts (`tst_player` `lengthScanStopsWithThePlayer`).

## Files no seek works in

Some formats have no index and no times to find a place by, and FFmpeg can't
seek in them: raw H.264, HEVC and VVC, raw Dirac (.drc), MJPEG under another
name than .mjpeg/.mjpg, Flash .swf, id's .roq, Vivo (.viv), Shorten (.shn) and
RealAudio 1.0. A seek there would end playback (`medialength::seekingFor`).

In these files the player makes no seek (`MpvPlayer::canSeek`):

- the arrow keys leave the file playing and say "This file can't be skipped
  through";
- the seek bar shows how far the file has played, in grey and with no handle;
- an unknown length shows as "–:––";
- Play after the end, or Previous, opens the file again.

## What stays slow

An exact seek decodes every frame from the keyframe before the target. In a 4K
10-bit HEVC file with 20 s between keyframes, decoded in software on 4 cores,
that is 2-4 s for a press. The bar and the time move at once, and the picture
follows. With hardware decoding, the default on Windows and macOS, it is several
times faster, and ordinary files take a few hundred milliseconds or less.

## Measuring

`tst_seek` drives the real window and times each input to the first new picture
on screen:

```sh
VP_SEEK_FILES=/path/a.mkv,/path/b.ts VP_SEEK_REPORT=seek.jsonl \
QTEST_FUNCTION_TIMEOUT=3600000 xvfb-run -a -s "-screen 0 1600x1000x24" \
  ./build/bin/tst_seek measure
```

| Setting | Effect |
|---|---|
| `VP_SEEK_ONLY=drag` | Only the scenarios with that in their name |
| `VP_SEEK_MPV="name=value ..."` | mpv options for the run |
| `VP_SEEK_PIXELS=1` | "New" pictures are judged by what was on screen |
| `VP_SEEK_TRACE=1` | Prints every picture |
| `QT_LOGGING_RULES="vp.seek.debug=true"` | In the app or any test: logs every seek, asked for, sent, done, and where it landed |

The FFmpeg commands that make the big test files are in the
[archive](archive/seeking.md#measuring).

Without `VP_SEEK_FILES`, `tst_seek` checks a small stand-in
(`tests/data/seek_longgop.mp4`), as CI does. When one of its checks fails on a
busy machine, read the seek log first: it tells a seek that was lost from a
picture that the test missed.
