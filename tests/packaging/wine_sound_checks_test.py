#!/usr/bin/env python3
"""The Windows check under Wine judges the sound the app wrote (run by ctest).

scripts/wine/check-wine.py's play phase has the installed app write its
sound to a WAV file (mpv's ao=pcm) and judges it as the Linux format check
judges what it measures (tests/formats/play_clips.py): it must peak above
-60 dB, and at least 75% of the clip's length must play (a file cut short:
its own lower share), told for a sound file by the WAV's length and for a
video by how far its picture got on its first play, from mpv's log. Before,
it asked only for exit code 0 and mpv's "AO:" line, and a copy cut at half
its length, or one whose sound was silent, passed. This test writes WAV
files and mpv log lines as mpv does and checks:

  - wav_sound reads length and peak from float (WAVE_FORMAT_EXTENSIBLE, as
    mpv writes), 16-bit and unsigned 8-bit files (silence at 128), and from
    one whose header sizes were never filled in (an app that crashed);
  - a whole, loud file passes; one with half its length, or silent, or
    very quiet, fails, saying why; no file at all fails;
  - a video's sound is judged by its peak alone (it plays twice there, and
    a second play's length differs between containers); a file cut short
    passes at its own share and fails below it;
  - a video's first play is read from mpv's log, from where it started
    (a file whose first picture comes late starts past 0) to the first end
    of its picture; one that reaches its end at half its length fails, as
    does a log with no end; a one-frame file isn't timed;
  - a passing file's WAV is removed, a failing one's kept;
  - a control counts as caught only when every problem found is its own
    kind: a cut-off song (ran_out) by its sound's length, the silent one
    by its level, the black one by its picture; one played whole, caught
    for another reason too, or with no rule here, fails.
"""

import importlib.util
import math
import os
import struct
import sys
import tempfile
import types

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

failures = []


def expect(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


def check_wine():
    # Pillow reads screenshots, which nothing here takes.
    pil = types.ModuleType("PIL")
    pil.Image = pil.ImageStat = None
    sys.modules.setdefault("PIL", pil)
    spec = importlib.util.spec_from_file_location("check_wine", os.path.join(REPO, "scripts", "wine", "check-wine.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def write_u8_wav(path, seconds, peak_db, rate=8000):
    """Unsigned 8-bit mono PCM, as mpv writes an 8-bit WAV's sound: silence is 128."""
    amp = 0.0 if peak_db is None else 10 ** (peak_db / 20)
    body = bytes(128 + int(round(127 * amp * math.sin(2 * math.pi * 440 * i / rate))) for i in range(int(seconds * rate)))
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate, 1, 8)
    data = b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(body)) + body
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 4 + len(data)) + b"WAVE" + data)


def write_wav(path, seconds, peak_db, rate=48000, channels=2, float32=True, sizes=True):
    """A tone of `seconds` peaking at `peak_db` (None: digital silence), as
    mpv's ao=pcm writes it: float in WAVE_FORMAT_EXTENSIBLE, or 16-bit PCM.
    sizes=False leaves the RIFF and data sizes 0, as a crash leaves them."""
    amp = 0.0 if peak_db is None else 10 ** (peak_db / 20)
    n = int(seconds * rate)
    frames = []
    for i in range(n):
        v = amp * math.sin(2 * math.pi * 440 * i / rate)
        frames.append(struct.pack("<f", v) * channels if float32
                      else struct.pack("<h", int(round(v * 32767))) * channels)
    body = b"".join(frames)
    bits = 32 if float32 else 16
    align = channels * bits // 8
    if float32:
        fmt = struct.pack("<HHIIHH", 0xFFFE, channels, rate, rate * align, align, bits)
        fmt += struct.pack("<HHI", 22, bits, 3) + struct.pack("<H", 3) + bytes.fromhex("000000001000800000aa00389b71")
    else:
        fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * align, align, bits)
    data = b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(body) if sizes else 0) + body
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 4 + len(data) if sizes else 0) + b"WAVE" + data)


def main():
    cw = check_wine()
    with tempfile.TemporaryDirectory(prefix="wine-sound-test-") as tmp:
        wav = os.path.join(tmp, "s.wav")

        write_wav(wav, 3.0, -12.0)
        secs, peak = cw.wav_sound(wav)
        expect(abs(secs - 3.0) < 0.01 and abs(peak + 12.0) < 0.1, f"float WAV: 3 s at -12 dB read as {secs:.2f} s, {peak:.1f} dB")
        write_wav(wav, 1.5, -20.0, float32=False, rate=44100)
        secs, peak = cw.wav_sound(wav)
        expect(abs(secs - 1.5) < 0.01 and abs(peak + 20.0) < 0.2, f"16-bit WAV: 1.5 s at -20 dB read as {secs:.2f} s, {peak:.1f} dB")
        write_u8_wav(wav, 4.0, -6.0)
        secs, peak = cw.wav_sound(wav)
        expect(abs(secs - 4.0) < 0.01 and abs(peak + 6.0) < 0.2,
               f"unsigned 8-bit WAV (an 8-bit file's sound, as mpv writes it): 4 s at -6 dB read as {secs:.2f} s, {peak:.1f} dB")
        write_u8_wav(wav, 1.0, None)
        expect(cw.wav_sound(wav)[1] is None, "... and its silence (every byte 128) has no peak")
        write_wav(wav, 2.0, -12.0, sizes=False)
        secs, peak = cw.wav_sound(wav)
        expect(abs(secs - 2.0) < 0.01, f"a WAV whose sizes were never written is read to its end ({secs:.2f} s)")
        write_wav(wav, 1.0, None)
        expect(cw.wav_sound(wav)[1] is None, "digital silence has no peak")
        with open(wav, "wb") as f:
            f.write(b"not a wav")
        try:
            cw.wav_sound(wav)
            expect(False, "a file that isn't a WAV is refused")
        except ValueError:
            expect(True, "a file that isn't a WAV is refused")

        song = {"name": "song", "duration": 3.0}
        video = {"name": "clip", "duration": 2.0}
        cut = {"name": "cut", "duration": 2.0, "cut_short": True, "min_played": 0.3}

        def judge(clip, seconds, peak, judge_length=True):
            write_wav(wav, seconds, peak)
            r = {}
            return cw.sound_problems(r, clip, wav, judge_length), r

        p, r = judge(song, 3.0, -12.0)
        expect(p == [] and not os.path.exists(wav), f"a whole, loud song passes, and its WAV is removed: {p}")
        expect(r.get("sound_seconds") == 3.0 and r.get("sound_peak") == -12.0, f"its length and peak are kept: {r}")
        p, _ = judge(song, 1.5, -12.0)
        expect(len(p) == 1 and "only 1.50 s of sound played" in p[0] and os.path.exists(wav),
               f"a song cut at half its length fails, and its WAV is kept: {p}")
        p, _ = judge(song, 2.2, -12.0)
        expect(len(p) == 1 and "75%" in p[0], f"... and so does one at 73%: {p}")
        p, _ = judge(song, 3.0, None)
        expect(len(p) == 1 and "is silent" in p[0] and "-inf" in p[0], f"a silent song fails: {p}")
        p, _ = judge(song, 3.0, -70.0)
        expect(len(p) == 1 and "is silent" in p[0], f"... and so does one peaking at -70 dB: {p}")
        p, _ = judge(video, 1.0, -12.0, judge_length=False)
        expect(p == [], f"a video's sound isn't timed (1 s of a 2 s video's passes): {p}")
        p, _ = judge(video, 2.0, None, judge_length=False)
        expect(len(p) == 1 and "is silent" in p[0], f"... but a video whose sound is silent fails: {p}")
        p, _ = judge(cut, 0.8, -12.0)
        expect(p == [], f"a file cut short passes at its own share (40% of it played): {p}")
        p, _ = judge(cut, 0.4, -12.0)
        expect(len(p) == 1 and "30%" in p[0], f"... and fails below it: {p}")
        os.remove(wav)
        p = cw.sound_problems({}, song, wav, True)
        expect(len(p) == 1 and "no sound" in p[0], f"no WAV at all fails: {p}")

        # The cut-off songs (generate_clips.py, CUT_SONGS: a 1 s or 2 s MP3
        # or WAV cut at 64-72%, its header stating the whole length) are
        # controls: caught by their sound's length alone, they pass; played
        # whole, or caught for another reason too, they fail.
        for secs, dur in ((1.41, 2.0), (0.73, 1.0), (1.28, 2.0), (0.72, 1.0)):
            p, _ = judge({"name": "control_cut_song", "duration": dur}, secs, -21.5)
            expect(cw.control_caught("ran_out", p),
                   f"a {dur:g} s cut-off song that plays {secs} s is caught, as it must be: {p}")
        p, _ = judge({"name": "control_cut_song", "duration": 2.0}, 2.0, -21.5)
        expect(p == [] and not cw.control_caught("ran_out", p),
               f"... but one that plays whole isn't: the control fails: {p}")
        p, _ = judge({"name": "control_cut_song", "duration": 2.0}, 1.4, None)
        expect(len(p) == 2 and not cw.control_caught("ran_out", p),
               f"... nor one that is short and silent too (not the reason it must fail for): {p}")
        expect(not cw.control_caught("ran_out", ["only 0.70 s of the video played, less than 75% of 1 s"]),
               "... nor one whose picture, not its sound, ran short")
        expect(not cw.control_caught("ran_out", ["exit code 1", "only 0.70 s of sound played, less than 75% of 1 s"]),
               "... nor one the app also failed on")
        expect(cw.control_caught("silent", ["its sound is silent: peak -inf dB, not above -60 dB"])
               and not cw.control_caught("silent", ["only 0.70 s of sound played, less than 75% of 1 s"]),
               "the silent control is still caught by its level alone")
        expect(cw.control_caught("black", ["window shows a black or flat picture ({})"])
               and not cw.control_caught("black", []), "the black one by its picture alone, and not when it plays clean")
        expect(not cw.control_caught("some_new_control", ["anything"]) and not cw.control_caught("some_new_control", []),
               "a control this check has no rule for never counts as caught")

    # mpv's log lines (-v), as the app writes them under Wine: a 1 s MPEG-TS
    # cut from the middle of a stream, whose first picture is at 0.5 s, and
    # that plays twice (loop-file=1).
    def log(end_at, start_pos=0.501333, ends=True):
        lines = ["[   0.700][v][cplayer] Opening done: clip.ts",
                 "[   0.793][v][cplayer] Starting playback...",
                 f"[   0.813][v][cplayer] playback restart complete @ {start_pos}, audio=ready, video=playing"]
        if ends:
            lines += [f"[{end_at:8.3f}][v][vf] filter output EOF",
                      f"[{end_at + 0.039:8.3f}][d][cplayer] video EOF (status=4)",
                      f"[{end_at + 0.063:8.3f}][v][cplayer] playback restart complete @ {start_pos}, audio=ready, video=playing",
                      f"[{end_at + 1.5:8.3f}][v][vf] filter output EOF",
                      f"[{end_at + 1.54:8.3f}][v][cplayer] EOF code: 1"]
        return "\n".join(lines) + "\n"

    ts = {"name": "ts", "duration": 1.0}
    end = cw.video_play_end(log(1.254))
    expect(end is not None and abs(end - 0.962) < 0.002,
           f"a TS starting at 0.5 s that ends its picture 0.46 s after it starts played to {end} s (0.5 + 0.46)")
    r = {}
    p = cw.video_play_problems(r, ts, log(1.254))
    expect(p == [] and r.get("video_played") == 0.96, f"... which passes: {p} {r}")
    p = cw.video_play_problems({}, ts, log(1.0))
    expect(len(p) == 1 and "only 0.71 s of the video played" in p[0], f"... but one that ends 0.21 s in fails: {p}")
    p = cw.video_play_problems({}, video, log(1.793, start_pos=0))
    expect(len(p) == 1 and "75% of 2 s" in p[0], f"a 2 s video that ends its first play at 1 s (cut at half) fails: {p}")
    p = cw.video_play_problems({}, video, log(2.393, start_pos=0))
    expect(p == [], f"... and one that plays 1.6 s of it passes: {p}")
    p = cw.video_play_problems({}, cut, log(1.493, start_pos=0))
    expect(p == [], f"a video cut short passes at its own share (0.7 s): {p}")
    p = cw.video_play_problems({}, video, log(0, ends=False))
    expect(len(p) == 1 and "no end" in p[0], f"a log with no end to the picture fails: {p}")
    p = cw.video_play_problems({}, dict(video, one_frame=True), log(0, ends=False))
    expect(p == [], f"a one-frame file isn't timed: {p}")
    print(f"{len(failures)} failed" if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
