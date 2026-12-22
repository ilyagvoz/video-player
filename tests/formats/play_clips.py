#!/usr/bin/env python3
"""Play every clip in a manifest through the real Video Player app.

For each clip the app is started as a user would start it, with the file on
its command line, plus:

  --exit-on-end                 quit after the file; exit code 1 if it failed
  --mpv-option ao=null          no sound card needed
  --mpv-option input-ipc-server=<pipe or socket>

The last one opens mpv's JSON IPC inside the app, so this script can watch the
app's own player while it plays: how far it got, which decoder it used, and a
"video" screenshot (the decoded frame the app is drawing), which must not be
black and must have the clip's display shape (catches lost rotation or pixel
aspect).

Controls in the manifest (a black video, a silent sound file, a text file
named .mp4) must FAIL,
for the expected reason; that proves on every machine that the checks bite.

A clip passes when all of these hold:
  * the app exits by itself with code 0 (it reached the end, no error),
  * it played at least --min-played (default 75%) of the clip: seen playing
    that far (on video, also by a position mpv sent of itself), or, for audio-only files, mpv reported the end of the file
    after at least that much playing time (real time, from the answer
    that first gave a position, or, with none, from mpv's playback-restart
    event, to mpv's first answer after it said the file ended, or to the
    app's quit if none came: file_gone; less the time its player stood
    still: frozen_time, or the time its position
    fell behind real time: held_time), and its player was stuck, answering
    nothing, for no more than 2.5 s in all over that time (STALL_BUDGET:
    from the round of requests that first saw a position, or from the
    app's start if none was seen), nor went on after the last position it
    showed for longer than the rest of the file can play (tail_problem),
  * an audio decoder ran (every clip except the one with no sound track),
  * its sound can be heard: the loudest moment of what the decoder gave
    the app's sound output peaks above AUDIBLE_PEAK (-60 dB), measured on
    the way to that output (LEVEL_FILTER), and the app's player is not
    muted or at volume 0,
  * its sound is still heard late in the clip: from late_sound_at() on
    (60% of it), a block of what the decoder gives peaks above
    AUDIBLE_PEAK and is not one flat level (LATE_FILTER), so a copy whose
    sound is lost after its first moments fails,
  * its sound is heard to near its end: once heard late, it may not stand
    silent or flat from before 87% of the clip, by the samples decoded
    (SOUND_TO_END), to the end of what played (end_silence_problems), so a
    copy whose sound is lost at 70% or 80% of it fails too, and so does
    one whose sound track ends there, the picture playing on
    (track_end_problems: the samples decoded must reach that line),
  * for a surround sample that lists each channel's level (the IAMF 5.1
    ones, and the IAMF one whose base layer asks for an output gain): every
    channel reaches the output, each at its own level (channel_problems;
    the gain one within 0.3 dB, so the gain must be given, and given right),
  * for video: a decoder ran and the frame is not black (mean brightness
    above 20 of 255 and real contrast) with the expected aspect ratio,
  * for a clip marked "whole_length" (a TS file joined from pieces whose
    clock starts again): its player says it is as long as the list does,
    less LENGTH_SLACK at most, so the seek bar spans all of it.

Writes into --out: results.json, results.md (a Markdown table), one log per
clip under logs/ and one frame per video clip under frames/. With
GITHUB_STEP_SUMMARY set (GitHub Actions) the table is also added to the job
summary. Exit code 1 if any clip failed.

Usage:
  python3 tests/formats/play_clips.py --app build/bin/VideoPlayer \
      --clips clips/ --out results/ --label "Linux" [--mpv-option NAME=VALUE ...]

Needs Pillow (pip install pillow) for the frame check.
"""

import argparse
import importlib.util
import itertools
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

IS_WINDOWS = os.name == "nt"

# mpv options every run gets (through the app's --mpv-option):
#   ao=null             no sound card on CI machines; audio is still decoded
#                       and timed in real time
#   ao-null-buffer, audio-buffer
#                       small audio buffers: with the defaults (0.2 s + 0.2 s)
#                       mpv reports the end of an audio file while 0.4 s of it
#                       is still queued, and the app then quits, so the
#                       measured position stops short of the end
#   gapless-audio=no    videos only (VIDEO_OPTIONS, below): mpv's sound
#                       output says where it is (audio-pts, see
#                       TRACK_TO_END) to the end of the sound: by default
#                       (weak) mpv stops saying it once the last sound is
#                       decoded and queued, with 0.07-0.11 s of it still to
#                       play, so a 1 s video's sound seemed to end that much
#                       too soon. It also moves when mpv says a file has
#                       ended, so songs don't get it (see VIDEO_OPTIONS)
#   ao-null-outburst    mpv's null output writes in bursts of 256 samples by
#                       default; a 0.05 s buffer of an 8 kHz file is only 400
#                       samples, and then mpv drops about 0.45 s of a 1 s
#                       clip (plain mpv too: 0.66 s instead of 1.1 s). With
#                       64-sample bursts it plays all of it.
#   screenshot-format=jpg
#                       a 4K PNG takes long enough to encode that a 1 s clip
#                       ends meanwhile; JPEG is fast and fine for a black check
#   screenshot-jpeg-source-chroma=no
#                       by default mpv writes the JPEG with the video's own
#                       colour subsampling, and libjpeg refuses Sorenson
#                       Video 1's 4:1:0 ("Error writing file"); the picture
#                       is then 4:2:0, which every frame converts to
#   af=@vplevel:lavfi=[astats...]
#                       measures the sound on its way to the output (see
#                       LEVEL_FILTER below); it changes no sample
# The sound must be heard, not only decoded: a file that decodes to silence
# (a tracker song that starts no note, a broken encoder, a decoder that gives
# zeros) passed while the check only asked that a decoder ran (a 3 s silent
# WAV did, 15 December 2026). With ao=null nothing reaches a speaker, so the
# sound is measured on its way there: FFmpeg's astats filter, in the app's
# player's own filter chain right after the decoder (before the volume and
# the conversion to the sound device's format), keeps the loudest sample of
# every channel since the file opened (its peak, in dB of full
# scale) and mpv shows it as af-metadata/vplevel. The app's volume and mute
# act after it, so they are read too (play_one). A clip passes only when that
# peak is above AUDIBLE_PEAK.
LEVEL_LABEL = "vplevel"
LEVEL_PROPERTY = "af-metadata/" + LEVEL_LABEL
LEVEL_KEY = "lavfi.astats.Overall.Peak_level"
LEVEL_FILTER = (f"af=@{LEVEL_LABEL}:lavfi=[astats=metadata=1:measure_perchannel=Peak_level"
                ":measure_overall=Peak_level,"
                "astats=metadata=1:reset=1:measure_perchannel=none:measure_overall=Number_of_samples]")
# The same filter's second part says how many samples of each channel the
# piece of sound it last saw held, as the decoder handed it over (reset
# after each): PIECE_KEY. mpv's clock on sound moves with these pieces, so
# a decoder that hands over a long one leaves the clock standing still while
# it plays: FFmpeg's Amiga IFF reader handed over a whole song as one piece,
# and a person saw 0:00 to its end. This script's own LATE_FILTER cuts the
# sound into LATE_BLOCK pieces with their own times after that, so mpv's
# clock, as this script reads it, ran on: every Amiga sample passed with its
# clock read to 96% (mpv 0.41, 17 December 2026). So the largest piece is
# judged on its own: on an audio-only clip it may be no longer than
# PIECE_MAX, or the clip's own block and BLOCK_LAG_SLACK (piece_problems).
PIECE_KEY = "lavfi.astats.Overall.Number_of_samples"
# Each channel's peak, as the same filter keeps it: lavfi.astats.N.Peak_level
# for channel N (from 1, in the order of the sound's channel layout, FFmpeg's
# and mpv's: FL FR FC LFE BL BR ... SL SR). A clip that lists "channel_peaks"
# (a surround sample with its own tone and level in each channel) must reach
# the output with that many channels, each within CHANNEL_PEAK_SLACK dB of
# its own level: a channel that is lost, silent, or another's (two swapped)
# fails it. Its levels lie 4 dB apart, and Opus moves a tone's peak by less
# than 0.5 dB. A clip may set its own "channel_peak_slack": the IAMF sample
# with an output gain, in FLAC, whose peaks nothing moves, is held to 0.3 dB,
# so a gain that is missing or off fails it; its "output_gain" ({"db",
# "channels"}) names the channels that take the gain, for the message.
# A clip whose first moments play at its channels' levels and the rest 6 dB
# below them names that moment's length, in seconds, as "loud_start" (the
# xWMA samples, offered_clips.py): a channel that peaks below its level then
# lost the start of the sound, and the message says so.
CHANNEL_PEAK_KEY = re.compile(r"^lavfi\.astats\.(\d+)\.Peak_level$")
CHANNEL_PEAK_SLACK = 1.5
# Quieter than this at its loudest, and nobody hears the file: -60 dB is a
# thousandth of full scale, about the hiss of a cassette. Every sound sample
# peaks between -23 and -5 dB (all 310 with sound, on Ubuntu 24.04 and
# 26.04, 15 December 2026); a file of digital silence peaks at -inf.
AUDIBLE_PEAK = -60.0
# The sound must still be heard late in the clip, not only at its start.
# The peak above is the loudest moment since the file opened, so a copy
# whose sound is lost after its first moments (zeros from some byte on, as
# a disk error or an unfinished copy leaves a file) peaked loud before the
# loss, and passed. Zeros decode to silence, or, for 8-bit, mu-law and
# A-law PCM, DSD and most ADPCM (game sound: THP, ADX, Yamaha), to one flat
# level that nobody hears, held at up to full scale, which the peak counts
# as loud.
#
# So a second measure follows the first in the same chain (LATE_FILTER):
# the sound cut into blocks of LATE_BLOCK samples (asetnsamples, which
# changes no sample: 11.6 ms at 44.1 kHz, 64 ms at 8 kHz), then astats
# again, its numbers started anew with each block (reset=1), so
# af-metadata/vplate is the block decoded last: its peak, and the largest
# step between two of its samples (Max_difference, 0 for a flat level).
# A third astats before it, never started anew, says how many samples of
# each channel were decoded up to the end of that block (LATE_COUNT_KEY):
# over the rate (audio-params), where in the sound that block ends
# (decoded_to), whatever position it was read at (see SOUND_TO_END). Each
# writes its own keys into the same block's metadata, so one read has
# all three. From late_sound_at() on, the watch reads it every round
# until a block is heard (peak above AUDIBLE_PEAK, not flat); a clip whose
# every block read from there was silent or flat fails: its sound "went
# silent late". The decoder runs ahead of what plays, never behind, so a
# block read at position p is from p or later, and once the decoder has
# reached the end it stays the file's last block. Measured on Ubuntu 26.04
# with all 405 sound clips, 16 December 2026 (tests/formats/README.md):
# copies zeroed from half their bytes on, 62 passed before and 5 now;
# zeroed after their first 4 KB, 57 and 6. Those left decode zeros to a
# loud buzz, not to silence (G.722, GSM), or keep their sound past 80% of
# the clip (4 KB of low-rate GSM or RealAudio 14.4). Every good clip is
# heard there.
LATE_LABEL = "vplate"
LATE_PROPERTY = "af-metadata/" + LATE_LABEL
LATE_BLOCK = 512
LATE_FILTER = (f"@{LATE_LABEL}:lavfi=[asetnsamples=n={LATE_BLOCK}:p=0,"
               "astats=metadata=1:reset=0:measure_perchannel=none:measure_overall=Number_of_samples,"
               "astats=metadata=1:reset=1:measure_perchannel=none:measure_overall=Peak_level+Max_difference]")
LATE_STEP_KEY = "lavfi.astats.Overall.Max_difference"
LATE_COUNT_KEY = "lavfi.astats.Overall.Number_of_samples"
# Where the late sound is judged from: this share of the clip (of a file
# cut short, that share of what its own bar asks, as for the late picture
# pair: move_pair). Copies zeroed from half their bytes on go silent near
# half their length. A clip whose sound ends early by design names that
# time, in seconds, as "sound_ends" (MIDI: its notes end at 2 s of 3, and
# the synthesizer's release dies away by about 2.3 s; the IAMF sample with
# an output gain: a 0.5 s tone, then silence): its sound is judged from
# SOUND_END_SLACK before that, or not late at all if that is no later than
# the clip's start.
LATE_SOUND = 0.6
SOUND_END_SLACK = 0.6
# A read that finds no level (af-metadata/vplate unavailable) is no block:
# one can come as the file ends, between a round's position and its read.
# This many, with no level read at all, and the late level was never
# measured, which fails, as for the level since the start.
LATE_UNMEASURED_FAIL = 3
# The sound must still be heard near the clip's end. The rule above stops
# reading once one block is heard from 60% on, so a copy whose sound is
# lost after that (silenced from 70% or 80% of the clip, zeros from 75% of
# its bytes) passed. So the watch reads the block decoded last on every
# round to the end, and keeps the run of reads, after the last heard one,
# that were all silent or flat: the sound's silent end. One that began
# before SOUND_TO_END of the clip (end_line, below), with END_QUIET_READS
# reads or more, fails: its sound "stopped before the end".
#
# Where in the sound: by the samples decoded (decoded_to), not by the
# position the block was read at. The decoder runs ahead of what plays, by
# 0.10-0.14 s on 4 cores and up to 0.23 s on 2 busy ones (Ubuntu 26.04, 16
# December 2026), so by the position a silent end shows that much before
# it begins: a good 1 s file whose last 10% was quiet showed one from
# about 70-80% of its length and failed, in 8 of 14 sound types. By the
# samples, the last block heard began before the silent end and the first
# quiet one after it at the end or later; it is judged at the middle of
# the two (silent_end_from), so the reads, END_READ_GAP apart while the
# decoder is within END_DENSE of the line (before or after it), place it
# to within a few hundredths of a second. A decoder seen behind the
# position read just before (dec_behind: a sound that starts after the
# picture) moves it on by that much, taken only on reads that found new
# sound decoded: once a sound track ends before the picture, the position
# runs on while the count stands, and that gap is no delay (a video silent
# from 75% whose track ended at 85% passed so, 16 December 2026). The
# line, end_line, is SOUND_TO_END of the clip (of a file cut short, that
# share of its own bar): 87%, where by the position it was 85% (#500).
# Measured in Ubuntu 26.04 Docker, 16 December 2026, 18 lanes, on 4 cores
# and held to 2, against where the sound of each planted file truly ends
# (its last sample above AUDIBLE_PEAK, decoded by FFmpeg): the middle was
# off by at most 0.031 s on 4 cores and 0.047 s on 2 (but for endings that
# hover at AUDIBLE_PEAK, where "truly" is moot). Good 1 s files of 14
# sound types quiet from 90% were placed from 0.888 s on, and copies lost
# from 70-80% at 0.853 s at the latest (an Opus copy silenced from 75%,
# whose sound its encoder carries to 83%): 87% lies between the two, 85%
# did not (that Opus copy passed once on 2 cores). Every 1 and 3 s file
# quiet from 90 or 92% passed, every copy silenced or turned down 60 dB
# from 70-80% (1, 2, 3 and 10 s) failed. A 1 s file quiet from 88% lies at
# the line: some of the 14 failed. Of the 458 samples none has a silent
# end before 97% of its length but the MIDI ones, whose sound ends by
# design ("sound_ends", which moves the line to the same time as for the
# rule above).
#
# A file whose sound ends well before its end by design, a fade to silence
# at 70% and then nothing, fails as a lost one does: nothing tells the two
# apart; such a sample names its "sound_ends". A player that doesn't say
# how many samples it decoded (no LATE_COUNT_KEY) is judged by the
# position, from sound_end_at() on: SOUND_TO_END of the clip, or END_LEAD
# before its end if that is earlier.
#
# The sound track itself may end early: a video whose sound track stops at
# 75% of the picture, the picture playing on, passed both rules above, its
# last block heard read again and again to the end (16 December 2026). So
# its sound must also go as far as end_line (track_end_problems): how far
# it went (sound_reach) is the samples decoded (decoded_to, moved on by
# dec_behind), or where mpv's sound output said it was (its observed
# "audio-pts", for videos), whichever is further. It is judged only once
# the position has run past both: to where the sound went, at the last
# read of the count (the count stood while the position ran on: mpv's
# clock follows the sound while there is any, so the track has ended;
# within TRACK_LEAD),
# and past end_line, by the furthest position seen. The sound output's
# time counts too, as mpv may play the sound that follows a gap in it
# (lost packets of a damaged file) at once, so the samples decoded fall
# short of its time; a damaged sample that lacks some of its sound names
# how much ("sound_lost"), and its sound may run out that much sooner.
# Measured in Ubuntu 26.04 Docker, 17 December 2026, 18 lanes, on 4 cores
# and held to 2 (tests/formats/README.md): every video (H.264 with AAC in
# MP4 and with MP3 in MKV, VP9 with Opus in WebM, MPEG-4 with AC-3 in AVI,
# H.264 with PCM in MOV; 1, 2, 3 and 10 s) whose sound track ends at 70,
# 75 or 80% failed, on 4 cores in each of two runs, and on 2 in one run
# of two; in the other a 1 s one whose track ends at 0.8 s passed: its
# last round of reads came at 0.76 s, and the file ended while the late
# frames were taken. Every one whose track ends at 95 or 97%, or 50 ms
# short, passed, as did all 466 samples. TRACK_TO_END names this rule: it
# has the same line as the rule above.
#
# The sound output says where it is to the end of the sound only with
# gapless-audio=no (VIDEO_OPTIONS). By default mpv stops saying it once the
# last sound is decoded and queued, 0.07-0.11 s before that has played,
# and the count, moved on by dec_behind, places a sound that starts after
# the picture about 0.1 s short (the gap is read against a decoder that
# runs ahead of the position): a good 1 s video whose sound starts 0.25 s
# late and ends at 95% was placed at 0.84-0.86 s, and failed every run in
# MP4/AAC, MKV/FLAC, MKV/Opus and MOV/ALAC. With it, measured in Ubuntu
# 26.04 Docker, 17 December 2026, 18 lanes, two runs on 4 cores and two
# held to 2, against 8 kinds of video (MP4/AAC, MKV/FLAC, MKV/Opus,
# MOV/ALAC, MPEG-TS/MP2, WebM/Vorbis, ASF/WMA, Ogg/Vorbis; 1, 2 and 4 s):
# tracks that end at 80% were placed at 0.80-0.82 s of 1 s, and those late
# ones at 0.91-0.95 s (0.04 s of room or more); copies that lost the
# packets from 35 to 75% of their sound at 0.95 s or more (0.004 s of room
# before). mpv plays WMA's sound in ASF about 0.09 s after its time (it
# starts there), so a 1 s ASF video whose track "ends at 80%" is heard to
# 0.86-0.88 s, and passed on 4 cores: one that ends at 75%, heard to
# 0.78-0.84 s, fails. Every track that ends at 60-80% of the other kinds
# failed, and every one at 70 or 75% of the ASF ones; all 480 samples
# passed, the lanes as fast as before.
SOUND_TO_END = 0.87
TRACK_TO_END = SOUND_TO_END
# While there is sound to decode, mpv's decoder runs ahead of the position
# (0.10-0.23 s, above), so a count less than this ahead of the position at
# its last read had stopped: a 1 s AVI video whose track ended at 0.8 s,
# its count last read at 0.80 s (the late frames due after it), passed
# once in two runs on 2 cores when the position had to pass the count.
# No good file or sample had its last count read before its sound was all
# decoded, but the two damaged ones ("sound_lost").
TRACK_LEAD = 0.05
END_LEAD = 0.15
# A silent end of fewer reads is not judged (one read can be the file's
# last block, read as the file ends).
END_QUIET_READS = 2
END_DENSE = 0.3
END_READ_GAP = 0.01
# An audio-only file must also hold the sound that it is judged to have
# played: no more of it can play than its player decoded. A song cut off at
# 70% of its length (an MP3 or WAV whose header still states the whole
# length, as an interrupted download leaves it) plays to the cut, and then
# its position stands still there, mpv answering at once, for up to 0.8 s
# before the app says the file ended (the app counts a cut MP3's frames,
# and looks whether the file still grows, as a download being written
# does: src/player/MpvPlayerPrivate.h, lookForCutGrowth). Its playing time
# forgave that standstill up to HOLD_ALLOWANCE (mpv's position on audio
# trails what played by up to a block) and counted the time after the last
# position read, so a 2 s MP3 cut to 64-72% came to more than the 75% bar
# and passed, in one run of four on 4 cores (#513's review: 1.28 s of
# sound, playing time 1.66 s, its position 0.64 s behind real time); with
# #513's gapless-audio=no, whose end mpv says once the sound has played
# out, a 1 s MP3 cut to 72% passed in 6 runs of 6.
# So the watch has mpv say how many samples it has decoded, as the count
# changes: it observes af-metadata/vplate, whose LATE_COUNT_KEY is the
# samples of each channel decoded so far (LATE_FILTER), and mpv looks for
# a change in it at every step of playback (mpv 0.37 and 0.41 alike,
# player/command.c, MPV_EVENT_TICK). Said of itself, the count waits in the
# socket until it is read, so a watch held up on a busy machine misses none
# of it, as it can miss reads; the last one said before the end of the file
# is all the sound that went through (MpvIpc.sound_count), and what never
# went through can't have played. Over mpv's sample rate, or the
# count read last if that is further, it is the sound decoded in all
# (sound_decoded), and a file whose sound decoded in all is short of what
# must play fails: its sound "ran out" (sound_short_problem), whatever its
# playing time. It is judged only where the counts show the whole of it:
# mpv said SOUND_COUNTS or more of them, each more than the one before (a
# count that falls is a filter chain started anew, and the sound is more
# than the last chain's), and the last is no less than the furthest
# position seen, less TRACK_LEAD (the position never runs ahead of the
# sound decoded, so a count short of it is one that mpv stopped saying). A
# player that says no count of itself (the self-test's stand-in by
# default) is judged by its playing time alone, as before.
SOUND_COUNTS = 3
# The sound must be heard from near the clip's start, too. A tracker song
# read a few bytes out of step (a SoundFX 2.0 sample missing the 4 bytes
# after its order list) loses its first note and starts with 0.84 s of
# silence, then plays to its end: its peak, the late rule and the end rule
# all passed it. So from the start the watch reads the block decoded last
# (LATE_FILTER) every round until one is heard, and keeps the last read
# before it that was silent or flat. As the decoder runs ahead of what
# plays, a silent block read at position p is from p or later: one read at
# or after sound_start_by() (START_SOUND of the clip, at most
# START_SOUND_MAX), with START_QUIET_READS such reads or more, means the
# sound had not begun there, and fails: its sound "started late". A slow
# first read can't fail a clip (a read is never earlier than what played),
# nor can the short silence many decoders give first (encoder delay,
# priming). A sample whose sound starts late by design names that time,
# in seconds, as "sound_starts", and is judged from START_SOUND_MAX after
# it.
START_SOUND = 0.3
START_SOUND_MAX = 0.5
START_QUIET_READS = 2
BASE_OPTIONS = ["ao=null", "ao-null-buffer=0.05", "ao-null-outburst=64", "audio-buffer=0",
                "screenshot-format=jpg", "screenshot-jpeg-quality=90", "screenshot-jpeg-source-chroma=no",
                LEVEL_FILTER + "," + LATE_FILTER]
# And for videos alone (clip kind "video"; songs and pictures don't get it):
# gapless-audio=no, so the sound output says where it is to the end of the
# sound (TRACK_TO_END, which only videos are judged by). On a song it also
# moves when mpv says the file has ended: from when its last sound is
# queued to when that has played out, and what played is counted up to
# then, some 0.04 s more. Songs cut to 64-74% of their sound then passed
# the 75% bar about twice as often: 36 of 240 plays against 17 (MP3, FLAC,
# M4A, Ogg and WAV, 1 and 2 s; a 1 s WAV holding 0.70 s passed 3 of 10),
# and 14 of 240 with it for videos only (Ubuntu 26.04 Docker, 18 lanes, 4
# and 2 cores, 17 December 2026). An extra --mpv-option of the caller's
# comes after these, and so wins.
VIDEO_OPTIONS = ["gapless-audio=no"]


def mpv_options(clip):
    """The mpv options a clip is played with, before the caller's own."""
    return BASE_OPTIONS + (VIDEO_OPTIONS if clip["kind"] == "video" else [])


def sound_peak(level):
    """The peak, in dB, in a value of mpv's af-metadata/vplevel (a map of
    astats' strings), or None if it holds none. Silence is -inf."""
    if not isinstance(level, dict):
        return None
    try:
        peak = float(level.get(LEVEL_KEY))
    except (TypeError, ValueError):
        return None
    return None if peak != peak else peak   # NaN: none


def late_sound_at(clip, bar):
    """Where, in seconds of the clip, its sound must still be heard from
    (LATE_SOUND, and the clip's "sound_ends"), for a clip played to `bar`
    of its length; None if it isn't judged late."""
    at = clip["duration"] * LATE_SOUND * min(1.0, bar / PLAYED_BAR)
    if clip.get("sound_ends") is not None:
        at = min(at, float(clip["sound_ends"]) - SOUND_END_SLACK)
    return at if at > 0 else None


def sound_end_at(clip, bar, lead=END_LEAD):
    """Where, in seconds of the clip, a silent end may begin at the
    earliest (SOUND_TO_END, `lead`, and the clip's "sound_ends"), for a
    clip played to `bar` of its length; None if no end is judged."""
    length = clip["duration"] * min(1.0, bar / PLAYED_BAR)
    at = min(length * SOUND_TO_END, length - lead)
    if clip.get("sound_ends") is not None:
        at = min(at, float(clip["sound_ends"]) - SOUND_END_SLACK)
    return at if at > 0 else None


def sound_start_by(clip, bar):
    """By when, in seconds of the clip, its sound must have begun
    (START_SOUND, START_SOUND_MAX and the clip's "sound_starts"), for a
    clip played to `bar` of its length; None if its start isn't judged."""
    length = clip["duration"] * min(1.0, bar / PLAYED_BAR)
    at = min(length * START_SOUND, START_SOUND_MAX)
    if clip.get("sound_starts") is not None:
        at = float(clip["sound_starts"]) + START_SOUND_MAX
    return at if at < length else None


def late_level(level):
    """(peak, flat) of the block that af-metadata/vplate measured last (a
    value of mpv's, see LATE_FILTER): its peak in dB, or None if it holds
    none, and whether it is one flat level (no step between two samples)."""
    peak = sound_peak(level)
    try:
        flat = float(level.get(LATE_STEP_KEY)) == 0.0
    except (AttributeError, TypeError, ValueError):
        flat = False
    return peak, flat


def sample_count(level):
    """The samples of each channel decoded so far, in a value of mpv's
    af-metadata/vplate (LATE_COUNT_KEY), or None if it holds none."""
    try:
        count = float(level.get(LATE_COUNT_KEY))
    except (AttributeError, TypeError, ValueError):
        return None
    return count if count == count and 0 <= count < float("inf") else None


def decoded_to(level, params):
    """Where the block that af-metadata/vplate measured last ends, in
    seconds of the sound since its first sample (LATE_COUNT_KEY, the
    samples of each channel decoded so far, over mpv's audio-params
    samplerate), or None if either is missing."""
    try:
        count = float(level.get(LATE_COUNT_KEY))
        rate = float(params.get("samplerate"))
    except (AttributeError, TypeError, ValueError):
        return None
    if not rate > 0 or count != count or count < 0:
        return None
    return count / rate


def channel_peaks(level):
    """Each channel's peak, in dB, in a value of mpv's af-metadata/vplevel,
    in channel order (see CHANNEL_PEAK_KEY); [] if it holds none."""
    if not isinstance(level, dict):
        return []
    peaks = {}
    for key, value in level.items():
        m = CHANNEL_PEAK_KEY.match(str(key))
        if not m:
            continue
        try:
            peaks[int(m.group(1))] = float(value)
        except (TypeError, ValueError):
            return []
    if sorted(peaks) != list(range(1, len(peaks) + 1)):
        return []
    return [peaks[n] for n in sorted(peaks)]


def piece_samples(level):
    """The samples of each channel in the piece of sound that the decoder
    handed over last, in a value of mpv's af-metadata/vplevel (PIECE_KEY),
    or None if it holds none."""
    try:
        count = float(level.get(PIECE_KEY))
    except (AttributeError, TypeError, ValueError):
        return None
    return count if count == count and 0 < count < float("inf") else None


def piece_problems(r, clip):
    """Why an audio-only clip's decoder handed over too long a piece of
    sound at once (r["dec_piece"], in seconds; see PIECE_KEY): the player's
    clock stands still while such a piece plays. The most is PIECE_MAX, or
    the clip's own "block" and BLOCK_LAG_SLACK."""
    piece = r.get("dec_piece")
    if piece is None:
        return []
    most = max(PIECE_MAX, (clip.get("block") or 0.0) + BLOCK_LAG_SLACK)
    if piece <= most:
        return []
    return [f"its sound decoder handed over {piece:.2f} s of sound in one piece (at most {most:.2f} s may "
            "come at once): the player's clock stands still while such a piece plays, then jumps"]


def channel_problems(r, clip):
    """Why a clip that lists each channel's level ("channel_peaks": [[name,
    dB], ...], in channel order) didn't play every channel as its own: too
    few or too many channels reached the output (a surround file played as
    its front pair), or one peaked away from its level (silent, or
    another's)."""
    want = clip.get("channel_peaks")
    if not want:
        return []
    got = r.get("channel_peaks") or []
    names = " ".join(name for name, _ in want)
    if len(got) != len(want):
        return [f"{len(got)} sound channels reached the output, not the file's {len(want)} ({names}): "
                "not every channel plays"]
    slack = clip.get("channel_peak_slack", CHANNEL_PEAK_SLACK)
    gain = clip.get("output_gain") or {}
    problems = []
    for (name, level), peak in zip(want, got):
        if abs(peak - level) <= slack:
            continue
        if clip.get("loud_start") and peak < level:
            problems.append(f"its {name} channel peaked at {peak:.1f} dB, not {level:g} dB (within {slack:g}): "
                            f"its first {clip['loud_start']:g} s, louder than the rest, was not played: "
                            "the sound started late")
        elif name in gain.get("channels", []) and peak > level - gain["db"] - 2 * slack:
            problems.append(f"its {name} channel peaked at {peak:.1f} dB, not {level:g} dB (within {slack:g}): "
                            f"the file's output gain of {gain['db']:+g} dB was not given to it right")
        else:
            problems.append(f"its {name} channel peaked at {peak:.1f} dB, not {level:g} dB (within {slack:g}): "
                            "that channel is silent, carries another's sound, or plays at the wrong level")
    return problems


class IpcError(Exception):
    pass


# How long one read of the app's player waits before it looks whether the
# app still runs. mpv answers nothing while its core is busy, as when it
# sets up a decoder: FFV1's Vulkan decoder, which mpv picks on a machine
# with no graphics card when Mesa's software Vulkan (lavapipe) is installed,
# held every answer for 3 s while its shaders were made (2 cores), and for
# over 10 s with six lanes playing on 2 cores. A request waits for its
# answer as long as the app runs: the clip's time limit (--timeout) bounds
# it, as the app is killed there, which closes the connection. (A 10 s read
# limit once ended the watch there as if the app had quit: the clip, which
# then played to its end, failed as "played only 0.00 s".)
READ_WAIT = 1.0
# An answer that took longer than this is named in the results: a warning,
# not a failure. (On an audio-only file, STALL_BUDGET below, which counts
# every stall, decides whether the time that passed shows how much played.)
SLOW_ANSWER = 5.0
# mpv answers within a few milliseconds while it plays; a wait longer than
# this is time its core was stuck (busy, or frozen), and playback stood
# still with it but for its tiny audio queue (BASE_OPTIONS). Each wait's
# time beyond this, and that of a request still unanswered when the app
# quit, adds up to the time the player was stuck.
ANSWER_FLOOR = 0.1
# On an audio-only file, the most stuck time, in all, that the playing time
# may hold: more, and the file must be seen playing far enough (see the
# verdict in play_one). Shorter stalls add up: two of 3 s each, or one of
# 4.9 s, that then stopped 0.05 s into a 1 s file, passed with the 5 s rule
# alone. Only stalls within the playing time count: from the round of
# requests that first saw a position (that round's start is where the
# playing time starts), or, with no position seen, from the app's start,
# to the end of the file (file_gone). A stall before that adds nothing to
# the playing time, so a file that is slow to open, then plays, can't fail
# for it, and nor can a file whose app is slow to quit. On 2 cores with two
# CPU hogs and six lanes, the most of any audio
# file was 0.89 s (TTA, one 0.99 s answer; WavPack 0.43 s; every other file
# under 0.1 s): 2.5 s leaves room for slower machines. (TTA's and
# WavPack's waits are mpv playing out the end of the file; answered waits
# before that are also taken out of the playing time: see frozen_time.)
STALL_BUDGET = 2.5
# On an audio-only file judged by its playing time: after the last position
# seen, the player can still play out what was left of the file (mpv's
# position can only trail what played, so no more than the clip's length
# less that position), and then the app quits. The time from that position
# to the end of the file (file_gone), or, with no answer after mpv said the
# file ended, to the player's last sign (its last answer, or the app's quit
# while a request waited), may be longer than that by this much at most:
# more, and the player stood still in it, so the time doesn't show how much
# played (see tail_problem). On 2 cores with two CPU hogs and six lanes, no real
# audio file went on more than 0.13 s past what was left (tracker modules,
# which run a little past their length). In the self-test, 12 at once on 2
# cores beside 4 CPU hogs, a file that plays to its end went on up to 0.5 s
# past it: this script noticed the app's quit that late.
TAIL_SLACK = 0.6
# ... and no more than this is ever left to play out then, however much of
# the file is left: mpv plays out, answering nothing, only what it has
# queued, which is at most about one block of the file's sound. Of the 3 s
# sound samples, on 2 cores beside four CPU hogs with six lanes, every file
# whose blocks are short went on at most 0.22 s after its last position.
# A clip whose blocks are long says so in the manifest ("block",
# generate_clips.py), and gets that block and BLOCK_PLAYOUT_SLACK instead
# (block_limits). Without this bound a 3 s clip left room for a stall
# nearly as long as the clip: a player that showed 0.6 s, then stood still
# answering nothing for 2 s and said the file ended, passed (playing time
# 2.6 s, its 2 s stall under STALL_BUDGET and under the 2.4 s left plus
# TAIL_SLACK). And with one bound for all, as long as TTA's 1.04 s frame
# (1.1 s), a FLAC player that stood still 1 s at 0.25 s, then answered
# nothing for 1.65 s, passed.
PLAYOUT_MAX = 0.5
# On an audio-only file judged by its playing time: how far the position
# may fall behind real time, from the first position seen to the last,
# before the time it fell behind beyond this counts as standing still (see
# held_time). mpv's position on audio moves on in steps, and trails what
# played by up to a block. Of the 65 audio samples, on 2 cores beside two
# or four CPU hogs with six lanes (8 rounds), TTA fell up to 0.43 s behind
# (seen past 75% of its length, so not judged by its playing time), 8-bit
# 8 kHz WAV 0.23 s and WavPack 0.19 s; every file judged by its playing
# time kept at least 0.26 s to spare with this, and would have even with
# none. The self-test's position that lags 0.5 s (standing at 0 for its
# first 0.5 s) needs most of it. On the 3 s samples (generate_clips.py,
# SOUND_SECONDS), same load, 8 rounds: 8-bit 8 kHz WAV, A-law WAV and
# WavPack fell up to 0.51 s behind and kept at least 0.59 s to spare;
# every other file stayed under 0.14 s.
HOLD_ALLOWANCE = 0.35
# ... but a clip whose blocks are longer than that has its own (its
# "block" in the manifest, generate_clips.py; block_limits): mpv's position
# on a TTA file stands still at the start of a frame (1.04 s of sound) for
# up to a whole frame while it plays, answering at once, then it plays out
# the last frame answering nothing. On 2 cores beside four CPU hogs with
# six lanes, 16 rounds, the 6 s TTA clip fell up to 1.04 s behind and
# played out up to 0.85 s (1.00 s on 3 s), WavPack (0.5 s blocks, 4 s)
# 0.49 s and 0.58 s, 8-bit and A-law WAV at 8 kHz (0.512 s packets, 4 s)
# 0.50 s and 0.50 s; each kept 0.72 s or more to spare at the end
# (tail_problem), and 0.98 s or more over the bar, or was seen past it.
# Its position may fall behind by its block and BLOCK_LAG_SLACK, and it may
# play out its block and BLOCK_PLAYOUT_SLACK. These are loose by a block or
# two however long the clip is, so such clips are longer (6 s for TTA, 4 s
# for the others): a player that stands still, then goes quiet before it
# says the file ended, must still be seen past about a quarter of the clip.
BLOCK_LAG_SLACK = 0.1
BLOCK_PLAYOUT_SLACK = 0.2


# The longest piece of sound a decoder may hand over at once, in seconds,
# on an audio-only clip with no "block" of its own (see PIECE_KEY): the
# clock stands still through each piece, then jumps. TTA's 1.045 s frames
# have their own (generate_clips.py, TTA_FRAME); of the other audio samples
# none came near this.
PIECE_MAX = 0.6


def block_limits(clip):
    """How far an audio-only clip's position may fall behind real time
    (see held_time), and the most it may play out after its last position
    answering nothing (see tail_problem): HOLD_ALLOWANCE and PLAYOUT_MAX,
    or more for a clip whose blocks are long (its "block" in the manifest,
    in seconds)."""
    block = clip.get("block") or 0.0
    return max(HOLD_ALLOWANCE, block + BLOCK_LAG_SLACK), max(PLAYOUT_MAX, block + BLOCK_PLAYOUT_SLACK)


# An audio-only file that fails "ended too soon" only because this script
# was held up across the start of its sound (see playback_start: the hold
# counts as playing only as far as a position read after it shows), and
# that would pass were that start as early as it can have been, is played
# again, up to this many times: the verdict is the last play's. A player
# that stops early fails each play: with the watch held 0.5 s right after
# the first position every time, a player stopped at 0.4 s of a 1 s song
# with its cover failed all of them. Only such a failure is played again,
# and only when the hold is longer than one round of requests and covers
# what it missed by: a player that fails for anything else (no sound
# decoder, a stall, an end it didn't play) fails at once, also if the
# check was held up (a replay after any hold let a player that sometimes
# plays without sound pass). On 2 cores with four CPU hogs and six lanes,
# with the watch held that way, 6 plays of WavPack, 8-bit 8 kHz WAV and
# A-law WAV in 1404 of all audio samples failed so without this: mpv plays
# out such a short file answering nothing, so no position after the hold
# shows its sound.
START_REPLAYS = 3


class MpvIpc:
    """Minimal synchronous client for mpv's JSON IPC (one request at a time).

    Windows named pipes opened synchronously can't read and write at the same
    time from two threads, so this client never keeps a read pending: it
    writes one request, then reads until that request's reply arrives,
    dropping event lines on the way.
    """

    def __init__(self, path, alive=None):
        self.path = path
        self.alive = alive    # the app still runs (None: assume it does)
        self.buf = b""
        # Where each read's bytes end in `buf`, and the earliest they can
        # have come: when the read before it returned (what had come by
        # then, it would have taken). See _line.
        self.marks = []
        self.last_read = time.monotonic()   # when the last read returned
        self.next_id = 1
        self.events = []
        self.closed = False   # the app's end of the connection is gone
        self.restarted = None # the earliest mpv's first playback-restart event can have come
        self.restart_read = None   # and when the read that brought it returned: the latest
        # The same two, when it was read only once the app had closed the
        # connection (take_rest): see play_one, where no position was seen.
        self.restarted_late = None
        self.props = {}       # each observed property's last value, while it had one (observe_property)
        # The highest time-pos mpv sent of itself (observe_property, see
        # play_one): every change, also while this script was held up.
        self.top_pos = None
        # The most samples of each channel in one piece of sound that the
        # decoder handed over (piece_samples), in any value of
        # af-metadata/vplevel seen, sent of itself or read.
        self.top_piece = None
        # The furthest time mpv's sound output was at (its observed
        # "audio-pts", see TRACK_TO_END), while it had one.
        self.top_audio_pts = None
        # The longest length of the file mpv said (its observed "duration",
        # see LENGTH_SLACK): mpv may first estimate it, and say more later.
        self.top_duration = None
        # The samples of each channel decoded so far, as mpv last said them
        # of itself (its observed af-metadata/vplate, see SOUND_COUNTS), how
        # many different counts it said, and whether one was ever lower
        # than the one before (its filter chain started anew).
        self.sound_count = None
        self.sound_counts = 0
        self.sound_count_fell = False
        self.slowest = 0.0    # seconds, the longest wait for an answer
        self.stuck = 0.0      # seconds, every wait's time beyond ANSWER_FLOOR
        self.unanswered = 0.0 # seconds the last request waited, if never answered
        self.long_waits = []  # each wait longer than ANSWER_FLOOR, in seconds
        self.answered_stalls = []  # (asked, answered) of each answered one of those
        self.last_answer = None    # when the last answer of any kind came
        # mpv said the file ended (its end-file event, "eof"), and then
        # answered: by that answer nothing plays any more (see file_gone()).
        self.eof_read = False      # that event has been read
        self.gone_at = None        # when the first answer after it came
        self.stuck_at_gone = None  # self.stuck then
        self.f = None
        self.sock = None
        if IS_WINDOWS:
            # Reads block until the app answers or its pipe closes (when it
            # quits or is killed at the clip's time limit).
            self.f = open(path, "r+b", buffering=0)
        else:
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.settimeout(10)
            self.sock.connect(path)
            self.sock.settimeout(READ_WAIT)

    def close(self):
        try:
            if self.sock:
                self.sock.close()
            if self.f:
                self.f.close()
        except OSError:
            pass

    def _send(self, data):
        try:
            if self.sock:
                self.sock.sendall(data)
            else:
                self.f.write(data)
        except socket.timeout:
            raise
        except OSError:
            self.closed = True   # a pipe or socket the app has closed
            raise

    def _recv(self, wait=True):
        """The next bytes from the app. With `wait`, for as long as the app
        runs (READ_WAIT); else a read that finds nothing for a while raises
        socket.timeout."""
        while True:
            try:
                if self.sock:
                    data = self.sock.recv(65536)
                else:
                    data = self.f.read(65536)
                break
            except socket.timeout:
                if not wait:
                    raise
                if self.alive is not None and not self.alive():
                    # The app is gone, yet its end of the connection isn't.
                    self.closed = True
                    raise IpcError("connection closed (the app has quit)")
                continue   # mpv is busy: its answer comes later
            except OSError:
                self.closed = True   # a pipe or socket the app has closed
                raise
        if not data:
            self.closed = True
            raise IpcError("connection closed")
        return data

    def _fill(self, wait=True):
        """Read what the app sent next into `buf`, noting when it can have
        come, at the earliest (see _line)."""
        earliest = self.last_read
        data = self._recv(wait)
        self.last_read = time.monotonic()
        self.buf += data
        self.marks.append((len(self.buf), earliest))

    def _line(self):
        """The first line in `buf`, taken out, and the earliest it can have
        come: when the read before the one that brought its first bytes
        returned. Lines are read only inside a request, and wait in the
        socket, or in `buf` after a reply, until then: had this script been
        held up (a busy machine), the time a line was taken says nothing of
        when it came."""
        line, self.buf = self.buf.split(b"\n", 1)
        used = len(line) + 1
        earliest = self.marks[0][1] if self.marks else self.last_read
        self.marks = [(end - used, e) for end, e in self.marks if end > used]
        return line, earliest

    def take_rest(self):
        """Once the app has closed the connection: keep the events it had
        already sent. They can sit unread in two places: after a reply in
        the last read (command() stops at its reply), and in the socket,
        when the next request found the app gone. mpv's end-file event is
        often one of them: when a request is in flight as mpv queues it,
        mpv writes the reply first, and the app quits at once on the same
        event."""
        if self.closed:
            try:
                if self.sock:
                    self.sock.settimeout(1.0)
                for _ in range(64):
                    self._fill(wait=False)
            except (IpcError, OSError):
                pass
        while self.buf:
            if b"\n" in self.buf:
                line, came = self._line()
            else:
                line, came, self.buf = self.buf, self.last_read, b""
            try:
                msg = json.loads(line) if line.strip() else None
            except ValueError:
                continue   # a cut-off last line
            if isinstance(msg, dict) and "event" in msg:
                if msg["event"] == "playback-restart" and self.restarted is None \
                        and self.restarted_late is None:
                    self.restarted_late = (came, self.last_read)
                self._event(msg)
        self.marks = []

    def _event(self, msg):
        if msg["event"] == "property-change":
            # mpv says that an observed property has no value any more at
            # the end of the file: keep the last one it had.
            if msg.get("data") is not None:
                self.props[msg.get("name")] = msg["data"]
            if msg.get("name") == "time-pos" and isinstance(msg.get("data"), (int, float)):
                self.top_pos = max(self.top_pos or 0.0, float(msg["data"]))
            if msg.get("name") == "audio-pts" and isinstance(msg.get("data"), (int, float)) \
                    and not isinstance(msg.get("data"), bool):
                self.top_audio_pts = max(self.top_audio_pts or 0.0, float(msg["data"]))
            if msg.get("name") == "duration" and isinstance(msg.get("data"), (int, float)) \
                    and not isinstance(msg.get("data"), bool):
                self.top_duration = max(self.top_duration or 0.0, float(msg["data"]))
            if msg.get("name") == LEVEL_PROPERTY:
                self.note_level(msg.get("data"))
            if msg.get("name") == LATE_PROPERTY:
                count = sample_count(msg.get("data"))
                if count is not None and count != self.sound_count:
                    if self.sound_count is not None and count < self.sound_count:
                        self.sound_count_fell = True
                    self.sound_count = count
                    self.sound_counts += 1
        if msg["event"] == "end-file" and msg.get("reason") == "eof":
            self.eof_read = True
        self.events.append(msg)

    def note_level(self, level):
        """Keep the largest piece of sound in a value of
        af-metadata/vplevel (see top_piece)."""
        piece = piece_samples(level)
        if piece is not None:
            self.top_piece = max(self.top_piece or 0.0, piece)

    def _waited(self, seconds, answered=True):
        """Count one wait for an answer: an answered one, or the one in
        flight when the connection closed (the app quit or was killed)."""
        if answered:
            self.slowest = max(self.slowest, seconds)
        else:
            self.unanswered = seconds
        if seconds > ANSWER_FLOOR:
            self.stuck += seconds - ANSWER_FLOOR
            self.long_waits.append(round(seconds, 2))

    def command(self, *args):
        rid = self.next_id
        self.next_id += 1
        asked = time.monotonic()
        try:
            return self._command(rid, args, asked)
        except IpcError:
            # The request in flight when the app closed the connection: its
            # wait counts too. An app that answered nothing for 11 s, then
            # quit at the end of a file it played 0.05 s of, never answered
            # that request, and only answered ones were timed.
            self._waited(time.monotonic() - asked, answered=False)
            raise

    def _command(self, rid, args, asked):
        try:
            self._send((json.dumps({"command": list(args), "request_id": rid}) + "\n").encode())
            while True:
                while b"\n" not in self.buf:
                    self._fill()
                line, came = self._line()
                if not line.strip():
                    continue
                msg = json.loads(line)
                if "event" in msg:
                    if msg["event"] == "playback-restart" and self.restarted is None:
                        self.restarted = came   # see playback_start
                        self.restart_read = self.last_read
                    self._event(msg)
                    continue
                if msg.get("request_id") == rid:
                    answered = time.monotonic()
                    self.last_answer = answered
                    self._waited(answered - asked)
                    if answered - asked > ANSWER_FLOOR:
                        self.answered_stalls.append((asked, answered))
                    if self.eof_read and self.gone_at is None:
                        # The first answer that came after mpv's end-file
                        # event (read before it, on the way to it or
                        # earlier): see file_gone().
                        self.gone_at = answered
                        self.stuck_at_gone = self.stuck
                    return msg
        except (OSError, ValueError) as e:
            raise IpcError(str(e))

    def get(self, name):
        msg = self.command("get_property", name)
        return msg.get("data") if msg.get("error") == "success" else None


def connect_ipc(path, proc, deadline):
    last = None
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise IpcError(f"app exited (code {proc.returncode}) before its player could be watched")
        try:
            if not IS_WINDOWS and not os.path.exists(path):
                raise FileNotFoundError(path)
            return MpvIpc(path, alive=lambda: proc.poll() is None)
        except OSError as e:
            last = e
            time.sleep(0.02)
    raise IpcError(f"could not connect to the app's player: {last}")


# Pixels darker than this count as the black bars around the picture.
BAR_LEVEL = 24
# The drawn picture is scaled to the window, so its edges can be a pixel off.
WINDOW_SHAPE_TOLERANCE = 0.06


def window_stats(png):
    """Brightness of the app's video area, and the box the picture fills
    inside it (everything brighter than the black bars)."""
    from PIL import Image, ImageStat
    with Image.open(png) as im:
        gray = im.convert("L")
        w, h = gray.size
        bbox = gray.point(lambda v: 255 if v > BAR_LEVEL else 0).getbbox()
        out = {"w": w, "h": h, "bbox": None, "mean": 0.0, "stddev": 0.0}
        if bbox:
            x0, y0, x1, y1 = bbox
            st = ImageStat.Stat(gray.crop(bbox))
            out.update(bbox=[x0, y0, x1 - x0, y1 - y0],
                       mean=round(st.mean[0], 1), stddev=round(st.stddev[0], 1))
        return out


def window_problems(png, clip):
    """What is wrong with the app's picture of its video area (empty: fine)."""
    ws = window_stats(png)
    if ws["bbox"] is None or ws["mean"] < 20 or ws["stddev"] < 8:
        return ["app window shows a black or blank picture "
                f"(brightness {ws['mean']:.0f}, contrast {ws['stddev']:.0f})"]
    bw, bh = ws["bbox"][2], ws["bbox"][3]
    ew, eh = clip["display_w"], clip["display_h"]
    if ew and eh and abs((bw / bh) / (ew / eh) - 1) > WINDOW_SHAPE_TOLERANCE:
        return [f"app window shows a {bw}x{bh} picture, expected the shape of {ew}x{eh}"]
    return []


def frame_stats(png):
    from PIL import Image, ImageStat  # imported here so --help works without Pillow
    with Image.open(png) as im:
        w, h = im.size
        gray = im.convert("L")
        st = ImageStat.Stat(gray)
        return w, h, st.mean[0], st.stddev[0]


# A video's picture must keep moving: mpv's decoded frame is taken twice,
# MOVE_GAP s of the clip apart, late in the clip (see move_pair), and the
# two must differ. A file whose later pictures are lost can still decode to
# a picture that never changes, and play to its end: a Bink file zeroed
# after its first 4 KB, as a disk error or an unfinished copy leaves it,
# shows the same picture from its third frame on (FFmpeg reads a zeroed
# frame as a picture of its own, the same every time), and passed every
# check above, which judge one picture alone.
# MOVE_GAP is longer than the gap between two pictures of any clip that
# moves (the slowest, the variable frame rate MP4, shows 5 a second for a
# while; the DVD clip 15).
MOVE_GAP = 0.3
# How much the two pictures must differ: the share of a small copy of each
# (128x128) whose brightness changed by 16 or more of 255. Two JPEG files
# of one decoded picture differ by 0; every moving sample clip by about 2%
# or more (the 4K ones, whose moving parts are small in the picture).
MOVE_SHARE = 0.003
# Where the pair ends: no later than this share of the clip, as mpv shows
# the last picture at 81-98% of every sample clip.
MOVE_END = 0.8
# The late pair's own gap, shorter, so its first frame comes later: on a
# 1 s clip (most samples) at 0.6 s, not 0.45 s, and a copy whose picture
# freezes from 0.6 s on is still caught (with MOVE_GAP, 4 of 5 copies that
# froze from 0.6 s passed). The later frame is taken once mpv's position,
# the time of the frame it shows, has passed the first by LATE_GAP, so it
# is always a newer frame, however slow the clip's frame rate (the VFR
# clips' 5 and 7.5 a second too). Every moving sample changed by 1.5% or
# more in 0.15 s (Ubuntu 26.04 Docker, 16 December 2026, the 448 clips and
# controls), against 1.7% in 0.3 s.
# A newer frame need not be a newer picture: a file stored at 25 frames a
# second whose picture changes 5 times a second (an animation or slide show
# made at a low rate, then saved at a fixed one) repeats each picture for
# 0.2 s, and both frames of the pair can show the same one: copies of the
# 119 1 s and 2 s video samples made so (FFmpeg -vf fps=5,fps=<the file's
# own rate>) failed as "stood still" in 61 of 119 (Ubuntu 26.04 Docker,
# 16 December 2026). So when the two late frames are the same, frames are
# taken on, each new one the clip shows, until one has moved on from the
# pair's first, or until MOVE_GAP after it (see further_after).
LATE_GAP = 0.15


def move_pair(duration, bar, shot_pos):
    """Where the two frames that must differ are taken: (base_at, later_at),
    positions of the clip in seconds. base_at None: the pair starts at the
    frame the checks above judge (taken at shot_pos) and the later one is
    due at later_at; else the first is due at base_at, and the later one
    LATE_GAP after it.

    Late in the clip: the pair ends at MOVE_END of it, so a copy whose
    second half is lost is judged where the loss is. Taken early (0.3 s and
    0.6 s), the pair passed copies of the Bink and Sega FILM samples zeroed
    from half their bytes on: their first half moves as it should. A file
    cut short (an interrupted download, with a lower share of its own to
    play, "min_played": `bar`) holds less than its length says, so its end
    comes that much sooner, in the same proportion to its bar as the run's
    80% to the run's 75%: there the pair stays where it was (the truncated_*
    samples end before a late pair, and would only say "not seen to move").
    A clip too short for a late pair after the frame judged above (shot_pos)
    gets the early one, ending no later than MOVE_END of the clip."""
    end = duration * MOVE_END
    late_end = end * min(1.0, bar / PLAYED_BAR)
    # Which clips get a late pair is as with a MOVE_GAP pair, so a file cut
    # short, or a clip too short, keeps the early one; the pair itself is
    # LATE_GAP long, ending at late_end as before.
    if late_end - MOVE_GAP - 0.05 > shot_pos + 0.05:
        return late_end - LATE_GAP - 0.05, None
    return None, min(shot_pos + MOVE_GAP, end)


def pair_shot_problem(what, reply, ended):
    """The problem a frame of a late pair (or one after it) makes when its
    screenshot's reply is not "success", or None. `ended`: by the time the
    reply came, the file had ended (mpv's end-file read, nothing loaded, or
    the app gone). The later frame of a 1 s clip is due at about 0.8 s, so a
    busy machine whose round read 0.79 s and asked a moment later can find
    the file over: the screenshot then fails, "error running command",
    though nothing is wrong with the picture (CRI USM's sample on CI, 17
    December 2026: the app said the list had played to its end before mpv
    said the screenshot failed). Then the frame is missing, as when the
    file ended before it was due, and the pair is said to be unchecked, not
    failed (move_unchecked). While the file still plays, a failed
    screenshot is a picture lost."""
    if reply.get("error") == "success" or ended:
        return None
    return f"{what} screenshot failed: {reply.get('error')}"


def file_ended(ipc):
    """Whether the file has ended, read after a request that failed: mpv
    said end-file (eof), it has nothing loaded, or the app is gone."""
    return bool(ipc.eof_read or ipc.closed or ipc.get("idle-active") is True)


def further_after(base_pos, last_pos, change):
    """After a late pair whose two frames are the same: the position (s of
    the clip) after which the next frame is taken, or None to take no more.
    `last_pos` is where the last frame taken was (the pair's second, then
    each further one), `change` how much of it differs from the pair's
    first (base_pos), as picture_change says (None: couldn't be measured).
    Frames are taken on, each new one the clip shows, until one has moved
    on (MOVE_SHARE), or one is MOVE_GAP or more after the pair's first:
    by then every clip that moves shows a new picture, however long each is
    repeated (at least every 0.3 s in every sample, the VFR clips' 5 a
    second too: see MOVE_GAP), and a picture that froze is still the same.
    Each new frame, not one MOVE_GAP on: that one was the last frame of a
    1 s clip (0.92 s) in most of those copies at 5 pictures a second, and
    one copy ended before it was taken. Taken frame by frame, every copy
    had moved on within 0.22 s of the pair's first, in one or two frames,
    also with two CPU hogs running. A clip that ends first keeps the
    verdict of the last frame taken."""
    if change is not None and change >= MOVE_SHARE:
        return None
    if last_pos is None or last_pos >= base_pos + MOVE_GAP - 1e-6:
        return None
    return last_pos


def is_blank(mean, sd):
    """A picture of this brightness and contrast (0-255, of its grey copy:
    frame_stats) is black or blank, too dark or too flat, as a decoded
    frame of any sample clip never is."""
    return mean < 20 or sd < 8


def blank_problem(png, what):
    """A problem if the picture in `png` is black or blank (is_blank), else None."""
    w, h, mean, sd = frame_stats(png)
    if is_blank(mean, sd):
        return f"{what} is black or blank (brightness {mean:.0f}, contrast {sd:.0f})"
    return None


def frame_change(png_a, png_b):
    """picture_change, or None if either picture can't be read."""
    try:
        return picture_change(png_a, png_b)
    except Exception:
        return None


def picture_change(png_a, png_b):
    """The share (0-1) of the picture whose brightness differs by 16 or
    more of 255 between two pictures, each shrunk to 128x128 first, so
    JPEG noise and a picture's size don't count."""
    from PIL import Image, ImageChops
    with Image.open(png_a) as a, Image.open(png_b) as b:
        a = a.convert("L").resize((128, 128), Image.BILINEAR)
        b = b.convert("L").resize((128, 128), Image.BILINEAR)
        hist = ImageChops.difference(a, b).histogram()
        return sum(hist[16:]) / (128 * 128)


SCREEN_GRAB = False

# A one-frame clip's picture must end by itself within this many seconds of
# playing time (time this script holds it paused doesn't count, nor does it
# for mpv). mpv's default shows it for 1 s (mpv 0.37) or 5 s (newer mpv);
# the margin is for a busy machine. Longer means the app keeps a still
# picture up for good, and a playlist with a photo or a one-frame file in it
# would stop there: the clip fails then, without waiting for --timeout.
STILL_PICTURE_LIMIT = 20.0
# Only while the picture is up: once the player is idle (the file has ended,
# nothing is loaded) the app is just quitting. Then it has until --timeout,
# as any clip does; killed there, it fails for not quitting, and a quit
# later than SLOW_QUIT seconds after the end passes with a warning. (The app
# quits within about a second of the end, also on a busy machine.)
SLOW_QUIT = 5.0


def wait_for_grab(ipc, path, timeout):
    """Wait for the app's "vp-test-grab-done <path> ok|failed" message."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for ev in ipc.events:
            args = ev.get("args") or []
            if ev.get("event") == "client-message" and args[:2] == ["vp-test-grab-done", path]:
                return args[2] if len(args) > 2 else "?"
        ipc.get("pause")      # reads, and so collects, pending events
        time.sleep(0.05)
    return None


def grab_screen(dest, r):
    """Evidence only, never a pass/fail input: a picture of the whole screen
    while the clip plays, showing what the app's window actually drew."""
    try:
        from PIL import ImageGrab
        im = ImageGrab.grab()
        im.thumbnail((1280, 1280))
        im.convert("RGB").save(dest, quality=80)
        r["screen"] = os.path.basename(dest)
    except Exception as e:  # no display access, no permission, ...
        r["screen_error"] = str(e)[:200]


# Numbers the app's player sockets within this process (see ipc_path_for).
_IPC_NUMBERS = itertools.count(1)


def ipc_path_for(name):
    """Where the app's player serves its IPC for one clip: a new path on
    every call. The format check's self-test plays its cases at once, in one
    process; the path once came from a hash of the clip's name, cut to 5
    digits, and two of its 18 names got the same one in about 1 run in 650:
    the second app's player then took over the first's socket, and a case
    failed with nothing wrong."""
    if IS_WINDOWS:
        return rf"\\.\pipe\vp-formats-{os.getpid()}-{name}"
    # Unix socket paths are limited to ~104 bytes, and macOS's $TMPDIR is
    # long: prefer /tmp and keep the name short.
    tmp = "/tmp" if os.path.isdir("/tmp") else tempfile.gettempdir()
    return os.path.join(tmp, f"vpf-{os.getpid()}-{next(_IPC_NUMBERS)}.sock")


def playback_start(first_pos, positions, restarted, restart_read=None):
    """Where the playing time of an audio-only file starts: (when, the
    position then). At the first position seen (`first_pos`), or, if mpv's
    first playback-restart event (its "playback has started") came later,
    there: some time between the earliest it can have come (`restarted`)
    and when the read that brought it returned (`restart_read`).

    A song with its album cover inside has a video track, the picture: mpv
    gives the position 0 as soon as it shows the picture, and starts the
    sound only after that, saying so with playback-restart. Up to then
    nothing played. On 2 cores with two CPU hogs and six lanes, that came
    0.03-0.23 s after the first position on the three cover samples (0.05 s
    on an idle machine), and counted as playing: a player stopped at 0.4 s
    of a 1 s song with its cover came to up to 0.84 s of playing time, and
    passed 22 times in 54. On every other audio sample the event was read
    within 0.035 s of the first position, before or after it (one round of
    requests), so the playing time stays as it was there. With no
    playback-restart read while the app ran, as from a stand-in, the start
    stays at the first position.

    The event is read only inside a request: it waits in the socket until
    then, while the sound plays, and nothing says when it came. Read on
    time, that is within one round of requests; held up across it, as this
    script is on a busy machine, anywhere in that hold. With the watch held
    0.5 s right after the first position: timed by its read, the sound
    played meanwhile didn't count, and 8 plays in 54 of six real audio
    samples failed "ended too soon"; timed by the earliest it can have
    come (MpvIpc._line), the hold counted as playing, and a player stopped
    at 0.4 s of a 1 s song with its cover passed 16 times in 54 (0.45 s:
    28), most of them having ended within the hold. So the start counts
    only what was seen: the playing time (from `since` at position `at`)
    gets at - since, the most that the latest, or any position p read
    after it at t, shows (p - t: the position moves on no faster than real
    time, so the sound started no later than that), and never more than
    the earliest gives. A song that plays on after the hold shows it by
    its position; one that ended within it shows nothing, and its hold
    counts as no playing. The position there is the last one read by the
    earliest.
    """
    if restarted is None or restarted <= first_pos[0]:
        return first_pos
    at = max((p for t, p in positions if t <= restarted), default=first_pos[1])
    latest = restarted if restart_read is None else max(restarted, restart_read)
    shown = max([at - latest] + [p - t for t, p in positions if t >= latest])
    return at - min(at - restarted, shown), at


def frozen_time(ipc, positions, since, at):
    """Seconds within the playing time (from `since`, where the position
    was `at`) that the player stood still: of each answered request that
    took longer than ANSWER_FLOOR, the time beyond that, less how far the
    position moved on across it.

    A player stuck there stands still (mpv plays on only what it had
    queued), so the time that passed is no playing time. Without this, a
    player that answered once, then nothing for 2.3 s, then played 0.05 s
    of a 1 s file and said it ended, passed (playing time 2.36), and so did
    one stuck 1 s that stopped at 0.4 s (1.43): stalls under STALL_BUDGET
    counted as playing. The first answer's own stall is not in it: the
    playing time starts at that answer.

    The position read first after the stall shows how far the file moved
    on across it; a player that really played through a stall is not
    charged. A stall with no position read after it is the end of the
    file: mpv plays out its queue there, answering nothing until that is
    done, then says the file is gone ("property unavailable" for time-pos),
    and the app quits. On 2 busy cores with six lanes, every real audio
    file whose position stops short ended that way (TTA's stall 0.99 s,
    WavPack's 0.56 s), and no real file stalled anywhere else. It counts
    as playing, as a request still unanswered at the quit does; the stall
    budget bounds both (STALL_BUDGET), and so does what was left of the
    file (tail_problem). A player that stands still no longer than that,
    then quits before it shows a position again, can't be told from it.
    """
    frozen = 0.0
    if ipc is None:
        return frozen
    # The stalls between the same two positions are added up first, and the
    # position's move across them, and ANSWER_FLOOR, are taken off once.
    # Taken off each stall, one move was credited to every one of them: a
    # player frozen 1.5 s, then slow 0.4 s on the next request while it
    # really played, that stopped 0.45 s into a 1 s file, passed with the
    # 0.4 s it played taken off both stalls (and one that stopped at 0.55 s
    # still passed with ANSWER_FLOOR taken off each).
    # A gap is known by the next position's place in `positions` (read in
    # order), not by the positions' values: a position that stands still
    # over several reads, as mpv's does on audio while it plays, would make
    # two gaps look like one.
    gaps = {}   # index of the next position -> its gap's stalls' time in all
    for asked, answered in ipc.answered_stalls:
        if asked < since:
            continue   # before the playing time (the first answer's stall)
        nxt = next((i for i, (t, p) in enumerate(positions) if t >= answered), None)
        if nxt is None:
            continue   # after the last position: see tail_problem
        gaps[nxt] = gaps.get(nxt, 0.0) + answered - asked
    for nxt, stalled in gaps.items():
        before = max((p for t, p in positions[:nxt]), default=at)
        frozen += max(0.0, stalled - ANSWER_FLOOR - max(0.0, positions[nxt][1] - before))
    return frozen


def held_time(positions, since, at, allowance=HOLD_ALLOWANCE):
    """Seconds within the playing time (from `since`, where the position
    was `at`, to the last position read) that the position fell behind real
    time, beyond HOLD_ALLOWANCE: the time that passed, less how far the
    position moved on (to the highest one seen).

    A player whose position stands still while it answers at once stands
    still: frozen_time, which counts only slow answers, can't see it, and
    tail_problem times the end from the last read of the position, so a
    position still being read was never charged. One that kept answering
    while its position stood still 1.5 s at 0.2 s of a 1 s file, or 3 s,
    or 1 s at 0.05 s, then said the file ended, passed (playing time 1.7 s,
    3.2 s, 1.1 s). This counts all of the time the position stood still,
    answered or not, so the playing time is taken as the larger of the two
    (see play_one): together with the rest after the last read (bounded by
    tail_problem), it comes to the highest position seen, plus the time
    after its last read, plus HOLD_ALLOWANCE.

    mpv's position on audio stands still while it plays for up to a block,
    then jumps on: the jump covers that time, so only a position that ends
    up behind real time counts, and then only past HOLD_ALLOWANCE (a
    position that trails what played by a block at the end of the file).
    A position that only goes on slowly falls behind too, and counts.
    `allowance`: HOLD_ALLOWANCE, or the clip's own (block_limits).
    """
    return max(0.0, behind_time(positions, since, at) - allowance)


def behind_time(positions, since, at):
    """How far the position fell behind real time, from `since` (where it
    was `at`) to the last position read: the time that passed, less how far
    it moved on (to the highest one seen). held_time is this, beyond
    HOLD_ALLOWANCE."""
    if not positions:
        return 0.0
    top = max(p for t, p in positions)
    return max(0.0, (positions[-1][0] - since) - (top - at))


def file_gone(ipc, positions):
    """When mpv was last seen with sound of the file left to play: its first
    answer after it said the file ended (its end-file event, "eof"), or
    None if no answer came after that (the app quit first), or a position
    was read after it (the file played on).

    By that answer nothing of the file plays any more, so the playing time
    ends there, not at the app's quit. mpv says the file ended once its
    decoder is done, while the sound output still holds the last of it (up
    to 1 s on TTA), and plays that out as it goes idle, answering nothing
    until it is done (player/loadfile.c, then idle_loop() in
    player/playloop.c: uninit_audio_out(), "draining left over audio"; the
    same in mpv 0.37 and 0.41). So an answer that came after the event, in
    the order mpv wrote them, came after the sound ended. (mpv's position
    can be unavailable earlier, while that sound still plays: an A-law WAV
    answered so 0.03 s before the event, then 0.5 s later.)

    The app quits after that, and the quit can take long: it first saves
    its settings, with two syncs to disk, while mpv, idle with no file,
    answers at once. A disk busy with other writes (a Docker build, clip
    making and large writes on the machine's other cores) held one sync
    up to 0.37 s, and the quit after this answer took up to 1.36 s.
    Counted to the quit, that time passed for playing: a player that
    stopped 0.4 s into a 1 s song, with each sync 0.3 s slow, passed on 49
    of 54 songs (the other five failed for other reasons), and with each
    sync 0.6 s slow on none, counted to this answer. Real audio samples
    judged by their playing time kept at least 0.23 s over the bar, on 2
    cores with two or four CPU hogs and six lanes, and beside that disk.
    """
    gone = getattr(ipc, "gone_at", None)
    if gone is None or (positions and positions[-1][0] > gone):
        return None
    return gone


def tail_problem(r):
    """What is wrong with the end of an audio-only file's playing time
    (None: nothing): the player went on, after the last position seen,
    for longer than what was left of the file can play, or than mpv ever
    plays out so (PLAYOUT_MAX, or the clip's own: block_limits), plus
    TAIL_SLACK.

    After its last position, mpv can still play out the end of a file
    answering nothing (TTA: 0.99 s, WavPack: 0.56 s, on 2 busy cores), then
    say the file is gone, and the app quits. That time counts as playing
    (frozen_time can't take it out: no position follows to show how far
    the file moved). But it can't be longer than what was left: mpv's
    position never runs ahead of what played, so the clip's length less the
    last position seen is the most that can still play. A player that
    stood still 1.5 s at 0.2 s of a 1 s file, then said the file was gone
    and quit, passed (playing time 1.77 s): its last 1.5 s can't all have
    been playing, with 0.8 s of the file left, so the time that passed
    doesn't show how much played, and the file must be seen playing far
    enough. Nor can it be longer than what mpv had queued, about a block
    (r["playout_max"]): on a 3 s clip a player that stood still 2 s at 0.6 s,
    answering nothing, then said the file ended, passed. A stall no longer
    than both can't be told from mpv playing out the end: one of 0.9 s at
    0.2 s of a 1 s file still passes.
    """
    after, left = r.get("after_last_position"), r.get("left_at_last_position")
    playout = r.get("playout_max", PLAYOUT_MAX)
    if after is None or left is None or after <= min(left, playout) + TAIL_SLACK:
        return None
    if left > playout:
        why = (f"with {left:.2f} s of the file left, more than the {playout:.2f} s that mpv ever "
               "plays out answering nothing")
    else:
        why = f"with only {left:.2f} s of the file left to play"
    return (f"played only {r['played']:.2f} of {r['duration']:.1f} s: mpv reported the end of the file, "
            f"but its player went on for {after:.2f} s after the last position it showed, {why}, "
            "so it stood still, and the time that passed doesn't show how much played")


# The share of each clip that a run must see played: --min-played's
# default, and the least a run, or a caller of play_one, may judge by.
PLAYED_BAR = 0.75

# A file cut short (an interrupted download: truncated_mkv, truncated_mp4 in
# generate_clips.py) holds less than its stated length, so its manifest
# entry may set a lower share of its own to play ("min_played"), but not
# below this. No other clip's own share may be under the run's bar.
CUT_SHORT_BAR = 0.3


def clip_bar(clip, run_bar):
    """The share of `clip` that must be seen played: the run's bar, or the
    clip's own "min_played" from the manifest. Raises ValueError for a bar
    that would judge the clip by less: a run's bar below PLAYED_BAR (a
    caller of play_one passes its own: force_end_race.py), an own share
    below the run's bar on a clip that isn't cut short, below CUT_SHORT_BAR
    on one that is, or no number at all (NaN compares False, so every test
    is written as "not >="). main() checks every clip so before any plays;
    play_one again, for a caller that plays a clip itself."""
    if isinstance(run_bar, bool) or not isinstance(run_bar, (int, float)) or not run_bar >= PLAYED_BAR:
        raise ValueError(f"the run's bar of {run_bar!r} is not a number at or above {PLAYED_BAR:.0%}: "
                         "a run, or a caller of play_one, may raise it, never lower it")
    if "min_played" not in clip:
        return run_bar
    own = clip["min_played"]
    floor = CUT_SHORT_BAR if clip.get("cut_short") else run_bar
    if isinstance(own, bool) or not isinstance(own, (int, float)) or not own >= floor:
        raise ValueError(
            f"clip {clip.get('name')!r} in the manifest plays to {own!r} of its own, not at or "
            + (f"above {CUT_SHORT_BAR:.0%}, the least for a file cut short" if clip.get("cut_short")
               else f"above the run's bar of {run_bar:.0%}; only a file cut short may go lower"))
    return own


def clip_length(clip):
    """The clip's length in seconds, as its manifest entry gives it: what its
    bar is a share of. Raises ValueError for no number, or one that isn't
    above 0 and finite: with NaN, a sound clip's "playing time < limit"
    is False, and it passes on any playing at all."""
    length = clip.get("duration")
    if isinstance(length, bool) or not isinstance(length, (int, float)) or not 0 < length < float("inf"):
        raise ValueError(f"clip {clip.get('name')!r} in the manifest is {length!r} s long: "
                         "its length must be a number of seconds above 0")
    return float(length)


# The manifest's length of a clip, its "duration", is what the bar is a share
# of, so a list that gives a file less than it holds judges it by less, the
# same as a lower bar: halving every sound clip's length as the list is
# written let a player through that played half as much. So the app's own
# player is asked how long the file is (mpv's "duration", observed: the
# longest it says, as it may first estimate), and a file longer than the
# list says by more than LENGTH_SLACK fails, named. Shorter is no harm: the
# bar is then stricter, and some files are, by a frame or a packet
# (mkv_h264_vfr: 1.92 of 2 s), or by design (a file cut short). The app's
# player says more than the list on some real samples, as their containers
# count padding or a last packet (with the app on Ubuntu 26.04, all 217
# clips, 13 December 2026: AVI with MP3, 1.123 of 1 s; AMR-WB 3.10 of 3 s;
# tracker music 3.10 of 3 s once it has played; raw AAC 3.09 of 3 s;
# fragmented MP4 1.08 of 1 s): 0.123 s at most. The shortest clip, 1 s,
# halved is 0.5 s short. It says no length, or one far too short, for a few
# kinds of file (raw H.264 and HEVC streams, none; raw Dirac, 0.03 s;
# Musepack 1.67 of 3 s, until 18 December): there it can't show the list
# wrong, so main()
# also holds the list to generate_clips.py's own lengths (made_lengths).
LENGTH_SLACK = 0.25


def made_lengths():
    """Each clip's length as generate_clips.py makes it, {name: seconds}:
    every clip it can make (the --offered ones and the controls too), as
    its manifest_entry() gives it. main() holds the written manifest to
    these, before any clip plays: a length changed on the way into the
    list, as the manifest is written, is caught there for every clip,
    also the few whose length mpv can't tell (LENGTH_SLACK). That each
    clip's length is what FFmpeg is asked to make, the self-test checks
    (play_clips_test.py, check_made_lengths). Loaded by its path, as
    generate_clips.py loads offered_clips.py: under python -I this script's
    folder is not on the import path."""
    here = os.path.dirname(os.path.abspath(__file__))
    spec = importlib.util.spec_from_file_location("generate_clips", os.path.join(here, "generate_clips.py"))
    gen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen)
    every = gen.CLIPS + gen.offered_module().offered(gen) + gen.CONTROLS
    return {c["name"]: gen.manifest_entry(c, 0)["duration"] for c in every}


def check_length(clip, made):
    """Raises ValueError if `clip`'s length in the manifest is no number, or
    shorter than generate_clips.py makes it (`made`, from made_lengths), or
    if it is no clip that generate_clips.py makes. Longer is no harm: the
    bar is then stricter."""
    length = clip_length(clip)
    name = clip.get("name")
    if name not in made:
        raise ValueError(f"clip {name!r} in the manifest is none that generate_clips.py makes, "
                         "so its length can't be checked")
    if not length >= made[name]:
        raise ValueError(f"clip {name!r} is {length:g} s long in the manifest, but generate_clips.py "
                         f"makes it {made[name]:g} s: a list that gives a file less than it holds "
                         "judges it by less, the same as a lower bar")


def note_decoded(r, level, params, pos):
    """decoded_to() of this read, kept to the millisecond, and how far the
    decoder was seen behind the position read just before it (dec_behind,
    the most; see SOUND_TO_END), or None. That gap is taken only on a read
    that found new sound decoded since the one before: once a sound track
    ends before the picture, the position runs on while the count stands,
    and the gap would grow to the end of the file, pushing a silent end
    found earlier past the line (a video silent from 75% whose track ends
    at 85% would pass)."""
    dec = decoded_to(level, params)
    if dec is None:
        return None
    rate = float(params["samplerate"])
    r["dec_block"] = round(LATE_BLOCK / rate, 4)
    moved = dec > r.get("dec_last", -1.0)
    r["dec_last"] = dec
    r["dec_read_at"] = round(float(pos), 3)
    behind = float(pos) - dec
    if moved and behind > r.get("dec_behind", 0.0):
        r["dec_behind"] = round(behind, 3)
    return round(dec, 3)


def read_sound_end(r, ipc, pos):
    """One read, for a clip heard late, of the block decoded last (see
    SOUND_TO_END): the run of silent or flat ones after the last heard,
    by the position `pos` and by the time of the sound (note_decoded).
    Returns that time, or None."""
    level = ipc.get(LATE_PROPERTY)
    peak, flat = late_level(level)
    dec = note_decoded(r, level, ipc.props.get("audio-params"), pos)
    if peak is not None and peak > AUDIBLE_PEAK and not flat:
        r["late_last_heard"] = round(float(pos), 2)
        r["late_last_heard_dec"] = dec
        for key in ("end_quiet", "end_quiet_dec", "end_reads", "end_loudest", "end_flat"):
            r.pop(key, None)
    elif peak is not None:
        if r.get("end_quiet") is None:
            r["end_quiet"] = round(float(pos), 2)
            r["end_quiet_dec"] = dec
        r["end_reads"] = r.get("end_reads", 0) + 1
        if r.get("end_loudest") is None or peak > r["end_loudest"]:
            r["end_loudest"] = round(peak, 1)
        if flat and peak > AUDIBLE_PEAK:
            r["end_flat"] = r.get("end_flat", 0) + 1
    return dec


def past_end_line(r, dec):
    """The block read, which ends at `dec` (note_decoded), began where a
    silent end may begin (r["end_line"]) or later, in time of the sound."""
    if dec is None or r.get("end_line") is None:
        return False
    return dec - r.get("dec_block", 0.0) + r.get("dec_behind", 0.0) >= r["end_line"]


def heard(r, ipc):
    """The sound measured so far is loud enough (see AUDIBLE_PEAK), by what
    was read or what mpv said of itself."""
    said = sound_peak(ipc.props.get(LEVEL_PROPERTY))
    peaks = [p for p in (r.get("sound_peak"), said) if p is not None]
    return bool(peaks) and max(peaks) > AUDIBLE_PEAK


def late_silence_problems(r):
    """Why a clip heard at its start can't be heard late (see LATE_FILTER):
    every block read from r["late_at"] on was silent or flat. Each starts
    "its sound went silent late" or "its sound level late". A clip whose
    sound was never read there (the file ended first, as a busy machine can
    see it) is said, not failed (r["late_unchecked"], a warning)."""
    if r.get("late_at") is None or r.get("late_heard_at") is not None:
        return []
    reads = r.get("late_reads", 0)
    unmeasured = r.get("late_unmeasured", 0)
    if not reads and unmeasured >= LATE_UNMEASURED_FAIL:
        return [f"its sound level late in the clip was never measured (its player showed no "
                f"{LATE_PROPERTY} in {unmeasured} reads from {r['late_at']:.2f} s on), so it can't be told "
                "that it was still heard"]
    if not reads:
        past = r.get("late_past_line", 0)
        if past:
            r["late_unchecked"] = (f"each block read from {r['late_at']:.2f} s on was quiet and began at or "
                                   f"after {r['end_line']:.2f} s of its sound, where a quiet ending may begin "
                                   f"({past} reads)")
        else:
            r["late_unchecked"] = (f"no position at or after {r['late_at']:.2f} s was read while its sound "
                                   "played" + (f" ({unmeasured} read with no level: the file had ended)"
                                               if unmeasured else ""))
        return []
    loudest = r.get("late_loudest")
    if loudest == float("-inf"):
        what = "every sample was zero"
    elif r.get("late_flat"):
        what = f"its level stood flat, which can't be heard (no step between two samples; at {loudest:.1f} dB)"
    else:
        what = f"its loudest block was {loudest:.1f} dB, below the {AUDIBLE_PEAK:g} dB that can be heard"
    return [f"its sound went silent late: heard at its start, but from {r['late_quiet']:.2f} s of the "
            f"{r['duration']:g} s clip on (it must still be heard after {r['late_at']:.2f} s; "
            f"{reads} reads) {what}"]


def start_silence_problems(r):
    """Why a clip whose sound is heard didn't start with it (see
    START_SOUND): START_QUIET_READS or more reads before its sound was
    first heard were silent or flat, the last of them from r["start_at"]
    on. Starts "its sound started late"."""
    if r.get("start_at") is None or r.get("start_quiet") is None:
        return []
    if r.get("start_reads", 0) < START_QUIET_READS or r["start_quiet"] < r["start_at"]:
        return []
    heard = r.get("start_heard_at")
    loudest = r.get("start_loudest")
    if loudest == float("-inf"):
        what = "every sample was zero"
    elif r.get("start_flat"):
        what = f"its level stood flat, which can't be heard (no step between two samples; at {loudest:.1f} dB)"
    else:
        what = f"its loudest block was {loudest:.1f} dB, below the {AUDIBLE_PEAK:g} dB that can be heard"
    return [f"its sound started late: from the start of the {r['duration']:g} s clip to "
            f"{r['start_quiet']:.2f} s ({r['start_reads']} reads) {what}"
            + (f", first heard at {heard:.2f} s" if heard is not None else ", and never heard after")
            + f"; it must be heard by {r['start_at']:.2f} s"]
def silent_end_from(r):
    """Where the sound's silent end began, in seconds of the sound (see
    SOUND_TO_END), or None if the player didn't say how much it decoded.
    The last block heard began before it (heard_after), the first quiet
    one after that began at it or after (silent_by): it is judged at the
    middle of the two (silent_from), each moved on by dec_behind. Kept in
    `r`, for the results."""
    if r.get("end_quiet_dec") is None or r.get("late_last_heard_dec") is None or r.get("end_line") is None:
        return None
    shift, block = r.get("dec_behind", 0.0), r.get("dec_block", 0.0)
    r["heard_after"] = round(r["late_last_heard_dec"] - block + shift, 3)
    r["silent_by"] = round(r["end_quiet_dec"] - block + shift, 3)
    r["silent_from"] = round((r["heard_after"] + r["silent_by"]) / 2, 3)
    return r["silent_from"]


def sound_reach(r):
    """How far into the clip its sound went, in seconds (see TRACK_TO_END):
    the samples decoded by the last read that said so (dec_last), moved on
    by the decoder's delay behind the position (dec_behind), or the
    furthest time the sound output said it was at (audio_pts_top), which
    is further; None if the player said neither. Kept in `r`."""
    reach = [r["dec_last"] + r.get("dec_behind", 0.0)] if r.get("dec_last") is not None else []
    if r.get("audio_pts_top") is not None:
        reach.append(r["audio_pts_top"])
    if not reach:
        return None
    r["sound_reach"] = round(max(reach), 3)
    return r["sound_reach"]


def track_end_problems(r):
    """Why a clip's sound track ended before its end (see TRACK_TO_END):
    the sound went no further (sound_reach) than short of r["end_line"],
    while the position ran on to where it went, or to within TRACK_LEAD
    of it (dec_read_at, the position of the last read that said how many
    samples were decoded: the count stood there) and past that line (r["played"], the furthest
    position seen). A damaged sample that lacks some of its sound
    ("sound_lost") may run out that much sooner. Starts "its sound stopped
    before the end"."""
    reach = sound_reach(r)
    if reach is None or r.get("end_line") is None or r.get("dec_read_at") is None:
        return []
    line = r["end_line"] - r.get("sound_lost", 0.0)
    ran_to = max(r.get("played") or 0.0, r["dec_read_at"])
    if reach >= line or r["dec_read_at"] + TRACK_LEAD < reach or ran_to < r["end_line"]:
        return []
    lost = f" (less the {r['sound_lost']:g} s that the file lacks)" if r.get("sound_lost") else ""
    return [f"its sound stopped before the end: its sound track ended at about {reach:.2f} s of the "
            f"{r['duration']:g} s clip (by the samples decoded and where its sound output was), while the "
            f"clip played on to {ran_to:.2f} s; its sound must reach {line:.2f} s{lost}"]


def sound_decoded(r, ipc):
    """The sound an audio-only file's player decoded in all, in seconds
    (see SOUND_COUNTS): the last count mpv said of itself, over its sample
    rate, or the count read last (dec_last) if that is further; None, and
    not judged, unless mpv said SOUND_COUNTS or more counts, none of them
    lower than the one before, and the last no less than the furthest
    position seen, less TRACK_LEAD. Kept in `r` ("sound_decoded"), with
    how many counts mpv said ("sound_counts") and, if one fell, that
    ("sound_count_fell")."""
    r["sound_counts"] = ipc.sound_counts
    if ipc.sound_count_fell:
        r["sound_count_fell"] = True
    try:
        rate = float((ipc.props.get("audio-params") or {}).get("samplerate"))
    except (AttributeError, TypeError, ValueError):
        return None
    if ipc.sound_count is None or ipc.sound_counts < SOUND_COUNTS or ipc.sound_count_fell or not rate > 0:
        return None
    said = ipc.sound_count / rate
    if said < (r.get("played") or 0.0) - TRACK_LEAD:
        return None
    r["sound_decoded"] = round(max(said, r.get("dec_last") or 0.0), 3)
    return r["sound_decoded"]


def sound_short_problem(r, limit):
    """Why an audio-only file can't have played `limit` seconds of itself
    (None: it can, or that isn't known): its player decoded less sound
    than that in all (sound_decoded, see SOUND_COUNTS). Starts "its sound
    ran out"."""
    decoded = r.get("sound_decoded")
    if decoded is None or decoded >= limit:
        return None
    return (f"its sound ran out at {decoded:.2f} s of the {r['duration']:g} s clip: its player decoded "
            f"no more than that (the samples it counted, to the end of the file), so it can't have "
            f"played the {limit:.2f} s that must play (seen up to {r['played']:.2f} s)")


def end_silence_problems(r):
    """Why a clip heard late can't be heard to its end (see SOUND_TO_END):
    after the last block heard, END_QUIET_READS or more reads to the end of
    what played were all silent or flat, and that silent end began before
    r["end_line"] of the sound (silent_end_from), or, with no time of the
    sound, was read from before the position r["end_at"]. Starts "its sound
    stopped before the end". Only for a clip heard late (late_heard_at):
    one never heard there is late_silence_problems'."""
    if r.get("late_heard_at") is None or r.get("end_at") is None or r.get("end_quiet") is None:
        return []
    reads = r.get("end_reads", 0)
    if reads < END_QUIET_READS:
        return []
    silent_from = silent_end_from(r)
    if silent_from is not None:
        if silent_from >= r["end_line"]:
            return []
    elif r["end_quiet"] >= r["end_at"]:
        return []
    loudest = r.get("end_loudest")
    if loudest == float("-inf"):
        what = "every sample was zero"
    elif r.get("end_flat"):
        what = f"its level stood flat, which can't be heard (no step between two samples; at {loudest:.1f} dB)"
    else:
        what = f"its loudest block was {loudest:.1f} dB, below the {AUDIBLE_PEAK:g} dB that can be heard"
    said = (f"its sound stopped before the end: last heard at {r['late_last_heard']:.2f} s, then from "
            f"{r['end_quiet']:.2f} s of the {r['duration']:g} s clip to the last position read "
            f"({r['played']:.2f} s; {reads} reads) {what}")
    if silent_from is not None:
        return [said + f"; by the samples decoded, silent from about {silent_from:.2f} s of its sound (heard in "
                f"a block from {r['heard_after']:.2f} s, quiet in one from {r['silent_by']:.2f} s); it must "
                f"still be heard after {r['end_line']:.2f} s"]
    return [said + f"; it must still be heard after {r['end_at']:.2f} s"]


def silence_problems(r):
    """Why a clip whose sound was decoded can't be heard: its peak (see
    LEVEL_FILTER) never rose above AUDIBLE_PEAK, or was never measured, or
    the app's player was muted or at volume 0 (they act after the
    measure). Each starts "its sound is silent" or "its sound level"."""
    problems = []
    peak = r.get("sound_peak")
    if peak is None:
        problems.append("its sound level was never measured (the app's player showed no "
                        f"{LEVEL_PROPERTY}), so it can't be told that it was heard")
    elif not peak > AUDIBLE_PEAK:
        problems.append("its sound is silent: " + ("every sample was zero" if peak == float("-inf") else
                        f"its loudest moment was {peak:.1f} dB, below the {AUDIBLE_PEAK:g} dB that can be heard"))
    if r.get("mute") is True:
        problems.append("its sound is silent: the app's player is muted")
    if isinstance(r.get("volume"), (int, float)) and not isinstance(r.get("volume"), bool) \
            and not r["volume"] > 0:
        problems.append(f"its sound is silent: the app's player is at volume {r['volume']:g}")
    return problems


def play_clip(app, clip, clips_dir, out_dir, extra_opts, timeout, min_played):
    """play_one, played again while it fails only for a start of its sound
    that this script was held up across (see START_REPLAYS)."""
    plays = 0
    while True:
        r = play_one(app, clip, clips_dir, out_dir, extra_opts, timeout, min_played)
        plays += 1
        if plays > START_REPLAYS or r["passed"] or not r.get("start_unknown") or len(r["problems"]) != 1:
            break
    r["plays"] = plays
    if plays > 1 and not r["passed"]:
        r["problems"][-1] += f" (played {plays} times, held up so each time)"
    return r


def play_one(app, clip, clips_dir, out_dir, extra_opts, timeout, min_played):
    name = clip["name"]
    min_played = clip_bar(clip, min_played)   # before it plays: raises for a lower bar or own share
    clip_length(clip)                         # and for a length that is no number
    path = os.path.abspath(os.path.join(clips_dir, clip["file"]))
    frame = os.path.abspath(os.path.join(out_dir, "frames", name + ".jpg"))
    later_frame = os.path.abspath(os.path.join(out_dir, "frames", name + ".later.jpg"))
    base_frame = os.path.abspath(os.path.join(out_dir, "frames", name + ".base.jpg"))
    further_frame = os.path.abspath(os.path.join(out_dir, "frames", name + ".further.jpg"))
    for old in (later_frame, base_frame, further_frame):
        if os.path.exists(old):
            os.remove(old)
    window_png = os.path.abspath(os.path.join(out_dir, "window", name + ".png"))
    if os.path.exists(window_png):
        os.remove(window_png)
    log_path = os.path.join(out_dir, "logs", name + ".log")
    ipc_path = ipc_path_for(name)
    if not IS_WINDOWS and os.path.exists(ipc_path):
        os.remove(ipc_path)

    cmd = [app, "--exit-on-end", "--test-hooks", "--mpv-option", f"input-ipc-server={ipc_path}"]
    for o in mpv_options(clip):
        cmd += ["--mpv-option", o]
    for o in extra_opts:
        cmd += ["--mpv-option", o]
    # A one-frame clip gets no option of its own. mpv shows a file of one
    # picture and no sound as a still image for image-display-duration of
    # playing time (paused time doesn't count), then ends it, and the app
    # moves on. The test must play it with the app's own settings: an option
    # here would win over the app's (the app applies --mpv-option after its
    # own), and so would hide an app that keeps such a picture up forever.
    # mpv's default is 1 s in mpv 0.37 (Linux) and 5 s in the newer mpv of
    # the Windows and Mac builds, which divides it by the playback speed, so
    # the clip plays at normal speed. Either is long enough to pause on the
    # picture and check it; STILL_PICTURE_LIMIT below bounds the rest.
    cmd.append(path)

    r = {"name": name, "file": clip["file"], "kind": clip["kind"],
         "container": clip["container"], "video_codec": clip["video_codec"],
         "audio_codec": clip["audio_codec"], "duration": clip["duration"],
         "exit_code": None, "played": 0.0, "decoder_video": None,
         "decoder_audio": None, "frame": None, "problems": [],
         "late_at": late_sound_at(clip, min_played), "end_at": sound_end_at(clip, min_played),
         "end_line": sound_end_at(clip, min_played, lead=0.0),
         "start_at": sound_start_by(clip, min_played)}
    if clip.get("sound_lost") is not None:
        r["sound_lost"] = float(clip["sound_lost"])
    for key in ("late_at", "end_at", "end_line", "start_at"):
        if r[key] is not None:
            r[key] = round(r[key], 2)
    refused = clip.get("expect") == "refused"
    want_video = clip["kind"] == "video" and not refused
    want_audio = clip["audio_codec"] not in ("", "(none)", "—") and not refused

    start = time.monotonic()
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        log.write("$ " + " ".join(cmd) + "\n")
        log.flush()
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=APP_ENV)
        killed = threading.Event()

        def watchdog():
            try:
                proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                killed.set()
                proc.kill()
        threading.Thread(target=watchdog, daemon=True).start()

        ipc = None
        first_pos = None      # (when asked, position): the first position seen
        positions = []        # (when answered, position) of every position seen
        stuck_at_round = 0.0  # ipc.stuck at the start of this round of requests
        stuck_before = 0.0    # ipc.stuck before the playing time began (see STALL_BUDGET)
        paused = 0.0          # seconds this script held the clip paused
        ended_at = None       # when the app closed its player's connection
        gone = None           # when the file had surely ended (see file_gone)
        shot_taken = False
        base_at = None        # where to take the first frame of a late pair (move_pair)
        later_at = None       # where to take the frame MOVE_GAP after the pair's first
        further = None        # after which position to take another frame of a late pair (further_after)
        hw_settled = False
        window_asked = None
        picture_at = None     # one-frame clip: when its picture was first seen
        idle_at = None        # one-frame clip: when its player was first seen idle
        try:
            ipc = connect_ipc(ipc_path, proc, start + timeout)
            if not refused:
                # mpv's own length of the file, sent as soon as it knows it,
                # and again when it changes (see LENGTH_SLACK).
                ipc.command("observe_property", 4, "duration")
            if want_video:
                # mpv then sends every new position of itself, as it shows
                # each picture (ipc.top_pos). Read only by request, a busy
                # machine's late round can miss the last ones: the DVD clip
                # (VTS_01_1.VOB) shows 15 pictures a second, at 0.74, 0.81
                # and 0.88 s, then ends at 0.96 s, so it is past the 75% bar
                # for only about 0.15 s, and a round of requests held up
                # 0.3 s after 0.74 saw nothing later (on CI, 13 December
                # 2026). A player that stops early sends no later position.
                ipc.command("observe_property", 3, "time-pos")
            if want_audio:
                # mpv says so itself (property-change events) as soon as its
                # sound decoder runs, also when no request of this script's
                # gets there in time: see where decoder_audio is read.
                for n, prop in enumerate(("audio-params", "audio-codec-name"), 1):
                    ipc.command("observe_property", n, prop)
                # The sound's peak so far (LEVEL_FILTER): mpv says it as
                # the first sound is measured, also when no request gets
                # there in time, as with the decoder above. It may not say
                # it again (mpv 0.37), so it is also read below, round by
                # round, until it is loud enough. The app's volume and
                # mute: their last values.
                for n, prop in enumerate((LEVEL_PROPERTY, "volume", "mute"), 5):
                    ipc.command("observe_property", n, prop)
                if not want_video:
                    # The samples decoded so far, said by mpv of itself
                    # as they change, to the end of the file: how much
                    # sound there was to play (see SOUND_COUNTS).
                    ipc.command("observe_property", 9, LATE_PROPERTY)
                if want_video:
                    # Where the sound output is in the file, as it plays:
                    # past a gap in the sound, ahead of the samples decoded
                    # (see TRACK_TO_END).
                    ipc.command("observe_property", 8, "audio-pts")
            while True:
                asked = time.monotonic()
                end_dec = None   # this round's read_sound_end(), if any
                if first_pos is None:
                    # Until a position is seen: this round may be the one
                    # that sees it, where the playing time starts (asked).
                    stuck_at_round = ipc.stuck
                # One-frame clip, once its picture was checked: is the
                # player idle, that is, has the file ended and nothing is
                # loaded? Then the picture is gone and the app only has to
                # quit, however long that takes: never blame the picture.
                # Read anew on every round, so a file that is loaded again
                # (a loop through the app's playlist) is still caught.
                idle = picture_at is not None and ipc.get("idle-active") is True
                if idle and idle_at is None:
                    idle_at = asked
                if picture_at is not None and not idle \
                        and asked - picture_at - paused > STILL_PICTURE_LIMIT:
                    # The single picture has been up, playing, for longer
                    # than any mpv's default shows one: the app keeps it up
                    # and would never move on to the next file.
                    r["image_display_duration"] = ipc.get("image-display-duration")
                    r["still_stuck"] = True
                    r["problems"].append(
                        f"the single picture stayed up for more than {STILL_PICTURE_LIMIT:.0f} s "
                        "of playing time and the app did not move on to the next file "
                        f"(its player's image-display-duration: {r['image_display_duration']})")
                    proc.kill()
                    break
                pos_asked = time.monotonic()
                pos = ipc.get("time-pos")
                if isinstance(pos, (int, float)):
                    positions.append((time.monotonic(), float(pos)))
                    r["played"] = max(r["played"], float(pos))
                    if first_pos is None:
                        # Where the playing time starts: when the player
                        # gave this position, which is no earlier than
                        # ANSWER_FLOOR before its answer came. A slower
                        # answer is time its core was stuck (see
                        # ANSWER_FLOOR), no playing time. From the request
                        # instead, a busy machine's slow first answer
                        # counted as playing: a player that stopped 0.4 s
                        # into a 1 s file passed, as did one stuck 1 s on
                        # that answer. (It still counts against
                        # STALL_BUDGET, from the start of this round.) An
                        # answer only slow to arrive, the position read at
                        # once, makes the playing time short by its delay
                        # beyond ANSWER_FLOOR: on 2 cores with 4 CPU hogs
                        # and 12 self-tests at once, the files that play
                        # through still kept over 0.2 s to spare.
                        answered = time.monotonic()
                        first_pos = (max(pos_asked, answered - ANSWER_FLOOR), float(pos))
                        r["first_answer"] = round(answered - pos_asked, 2)
                        stuck_before = stuck_at_round
                if r["decoder_video"] is None and want_video:
                    r["decoder_video"] = ipc.get("video-format")
                if want_video and not hw_settled:
                    # mpv's choice: "no" is software (no hardware decoder
                    # for this format here, or it failed and mpv fell back,
                    # which it does within the first frames: read again
                    # once the clip has played a little).
                    hw = ipc.get("hwdec-current")
                    if isinstance(hw, str) and hw:
                        r["hwdec"] = hw
                        hw_settled = r["played"] >= 0.2
                if r["decoder_audio"] is None and want_audio:
                    if ipc.get("audio-params"):
                        r["decoder_audio"] = ipc.get("audio-codec-name") or ipc.get("audio-codec")
                if want_audio and r["decoder_audio"] and not heard(r, ipc):
                    # Not loud enough yet (or not measured yet): the peak
                    # since the file opened, read again until it is. A file
                    # whose sound starts quiet is heard once it gets loud;
                    # one that never does is read to its end.
                    level = ipc.get(LEVEL_PROPERTY)
                    ipc.note_level(level)
                    peak = sound_peak(level)
                    if peak is not None:
                        r["sound_peak"] = max(peak, r.get("sound_peak", peak))
                if want_audio and r["decoder_audio"] and r["start_at"] is not None \
                        and r.get("start_heard_at") is None and isinstance(pos, (int, float)):
                    # The block of sound decoded last, from the start until
                    # one is heard (see START_SOUND).
                    peak, flat = late_level(ipc.get(LATE_PROPERTY))
                    if peak is not None and peak > AUDIBLE_PEAK and not flat:
                        r["start_heard_at"] = round(float(pos), 2)
                    elif peak is not None:
                        r["start_quiet"] = round(float(pos), 2)
                        r["start_reads"] = r.get("start_reads", 0) + 1
                        if r.get("start_loudest") is None or peak > r["start_loudest"]:
                            r["start_loudest"] = round(peak, 1)
                        if flat and peak > AUDIBLE_PEAK:
                            r["start_flat"] = r.get("start_flat", 0) + 1
                if want_audio and r["decoder_audio"] and r["late_at"] is not None \
                        and r.get("late_heard_at") is not None and isinstance(pos, (int, float)):
                    # Heard late: the block decoded last, every round to the
                    # end, for the sound's silent end (see SOUND_TO_END).
                    end_dec = read_sound_end(r, ipc, pos)
                elif want_audio and r["decoder_audio"] and r["late_at"] is not None \
                        and isinstance(pos, (int, float)) and pos >= r["late_at"]:
                    # The block of sound decoded last, from late_sound_at()
                    # on, until one is heard (see LATE_FILTER).
                    level = ipc.get(LATE_PROPERTY)
                    peak, flat = late_level(level)
                    dec = note_decoded(r, level, ipc.props.get("audio-params"), pos)
                    if peak is None:
                        # Unavailable: as when the file ended between this
                        # round's position and this read. Counted apart.
                        r["late_unmeasured"] = r.get("late_unmeasured", 0) + 1
                    elif not (peak > AUDIBLE_PEAK and not flat) and past_end_line(r, dec):
                        # A quiet block from where a quiet ending may
                        # begin (end_line, see SOUND_TO_END): of a short
                        # file the decoder can be there already. It says
                        # nothing of the late sound: counted apart.
                        r["late_past_line"] = r.get("late_past_line", 0) + 1
                        peak = None
                    else:
                        r["late_reads"] = r.get("late_reads", 0) + 1
                    if peak is not None and peak > AUDIBLE_PEAK and not flat:
                        r["late_heard_at"] = r["late_last_heard"] = round(float(pos), 2)
                        r["late_last_heard_dec"] = dec
                    elif peak is not None:
                        if r.get("late_quiet") is None:
                            r["late_quiet"] = round(float(pos), 2)
                        if r.get("late_loudest") is None or peak > r["late_loudest"]:
                            r["late_loudest"] = round(peak, 1)
                        if flat and peak > AUDIBLE_PEAK:
                            r["late_flat"] = r.get("late_flat", 0) + 1
                if clip.get("subtitle") and not r.get("subtitle_seen"):
                    txt = ipc.get("sub-text")
                    if txt:
                        r["subtitle_seen"] = txt
                if base_at is not None and isinstance(pos, (int, float)) and pos >= base_at:
                    # The first frame of a late pair (move_pair). Paused, so
                    # the time it takes doesn't count as playing.
                    base_at = None
                    ipc.command("set_property", "pause", True)
                    paused_at = time.monotonic()
                    base_pos = ipc.get("time-pos")
                    r["base_pos"] = base_pos if isinstance(base_pos, (int, float)) else float(pos)
                    reply = ipc.command("screenshot-to-file", base_frame, "video")
                    if reply.get("error") != "success":
                        problem = pair_shot_problem("late", reply, file_ended(ipc))
                        if problem:
                            r["problems"].append(problem)
                        else:
                            r["pair_shot_after_end"] = "late"
                    paused += time.monotonic() - paused_at
                    ipc.command("set_property", "pause", False)
                    later_at = r["base_pos"] + LATE_GAP
                if later_at is not None and isinstance(pos, (int, float)) and pos >= later_at:
                    # The frame MOVE_GAP (a late pair: LATE_GAP) after the
                    # pair's first, to see the picture move. Paused too, so
                    # the time it takes doesn't count as playing.
                    later_at = None
                    ipc.command("set_property", "pause", True)
                    paused_at = time.monotonic()
                    r["later_pos"] = ipc.get("time-pos")
                    reply = ipc.command("screenshot-to-file", later_frame, "video")
                    if reply.get("error") != "success":
                        problem = pair_shot_problem("second", reply, file_ended(ipc))
                        if problem:
                            r["problems"].append(problem)
                        else:
                            r["pair_shot_after_end"] = "second"
                    elif r.get("base_pos") is not None and os.path.exists(base_frame):
                        # A late pair whose two frames are the same may show
                        # one picture repeated (see LATE_GAP): then frames
                        # further on (further_after). Measured here, still
                        # paused, so the time it takes doesn't count as playing.
                        later_pos = r["later_pos"] if isinstance(r["later_pos"], (int, float)) else float(pos)
                        further = further_after(r["base_pos"], later_pos, frame_change(base_frame, later_frame))
                    paused += time.monotonic() - paused_at
                    ipc.command("set_property", "pause", False)
                if further is not None and isinstance(pos, (int, float)) and pos > further:
                    # The next frame after a late pair that was the same
                    # (further_after). Paused too, and compared here.
                    ipc.command("set_property", "pause", True)
                    paused_at = time.monotonic()
                    further_pos = ipc.get("time-pos")
                    r["further_pos"] = further_pos if isinstance(further_pos, (int, float)) else float(pos)
                    reply = ipc.command("screenshot-to-file", further_frame, "video")
                    r["further_frames"] = r.get("further_frames", 0) + 1
                    if reply.get("error") != "success":
                        # Ended first: the verdict of the last frame taken.
                        problem = pair_shot_problem("further", reply, file_ended(ipc))
                        if problem:
                            r["problems"].append(problem)
                        else:
                            r["pair_shot_after_end"] = "further"
                        further = None
                    else:
                        further = further_after(r["base_pos"], r["further_pos"],
                                                frame_change(base_frame, further_frame))
                    paused += time.monotonic() - paused_at
                    ipc.command("set_property", "pause", False)
                if want_video and not shot_taken and isinstance(pos, (int, float)) \
                        and (pos >= min(0.3, clip["duration"] * 0.25) or clip.get("one_frame")) \
                        and ipc.get("video-params"):
                    vp = ipc.get("video-params") or {}
                    r["video_params"] = {k: vp.get(k) for k in ("w", "h", "dw", "dh", "rotate", "pixelformat", "hw-pixelformat") if k in vp}
                    if clip.get("one_frame"):
                        picture_at = time.monotonic()
                    # Pause, so the picture stays up while it is captured
                    # (a short clip on a slow machine could otherwise end
                    # first, and an idle player draws black).
                    ipc.command("set_property", "pause", True)
                    paused_at = time.monotonic()   # paused by now, at the latest
                    # Ask the app for a picture of what its video area shows
                    # (needs --test-hooks) and wait for its answer.
                    # If the first picture is wrong, ask again a few times
                    # (still paused): the user sees the picture once it is
                    # right, and a first grab can catch a frame not yet
                    # drawn. A player that never draws it still fails.
                    r["window_attempts"] = []
                    for attempt in range(4):
                        if attempt:
                            time.sleep(0.3)
                        if os.path.exists(window_png):
                            os.remove(window_png)
                        ipc.events.clear()
                        ipc.command("script-message", "vp-test-grab", window_png)
                        window_asked = time.monotonic()
                        r["window_reply"] = wait_for_grab(ipc, window_png, 15)
                        verdict = window_problems(window_png, clip) if os.path.exists(window_png) else ["no picture"]
                        r["window_attempts"].append("; ".join(verdict) or "ok")
                        if not verdict:
                            break
                    r["shot_pos"] = ipc.get("time-pos")
                    reply = ipc.command("screenshot-to-file", frame, "video")
                    shot_taken = True
                    if not clip.get("one_frame") and isinstance(r["shot_pos"], (int, float)):
                        base_at, later_at = move_pair(clip["duration"], min_played, r["shot_pos"])
                    if reply.get("error") != "success":
                        r["problems"].append(f"screenshot failed: {reply.get('error')}")
                    if SCREEN_GRAB:
                        grab_screen(os.path.join(out_dir, "screens", name + ".jpg"), r)
                    paused += time.monotonic() - paused_at   # still paused until now
                    ipc.command("set_property", "pause", False)
                if end_dec is not None and r.get("end_line") is not None \
                        and abs(end_dec - r["end_line"]) <= END_DENSE \
                        and base_at is None and later_at is None and further is None:
                    # Near where a quiet ending may begin: the block decoded
                    # last, read again every END_READ_GAP in place of the
                    # pause between rounds (see SOUND_TO_END). Not while a
                    # frame of the late pair is due: on 2 busy cores the
                    # reads held its second frame past the end of 1 s
                    # videos (2 of 466 clips failed so in each of two runs).
                    until = time.monotonic() + 0.03
                    while time.monotonic() < until:
                        time.sleep(END_READ_GAP)
                        end_dec = read_sound_end(r, ipc, pos)
                else:
                    time.sleep(0.03)
        except IpcError as e:
            # Normal end: the app quit at the end of the file and closed the
            # connection. Anything before a connection is a problem, and so
            # is losing the connection while the app's end of it is still
            # open (an answer this script can't read): the watch ended, not
            # the file.
            ended_at = time.monotonic()
            if ipc is None:
                r["problems"].append(str(e))
            elif not ipc.closed and proc.poll() is None:
                r["problems"].append(f"lost the watch on the app's player while it ran: {e}")
        finally:
            if ipc:
                r["slowest_answer"] = round(ipc.slowest, 2)
                gone = file_gone(ipc, positions)
                # Stuck within the playing time, the one judged: to the end
                # of the file (file_gone), or to the app's quit if mpv
                # answered nothing after the end; with no position seen,
                # from the app's start (stuck_before stays 0). Once the
                # file has ended, a slow answer holds up no playing.
                r["stuck"] = round((ipc.stuck_at_gone if gone is not None else ipc.stuck) - stuck_before, 2)
                r["stuck_before_playing"] = round(stuck_before, 2)
                r["unanswered"] = round(ipc.unanswered, 2)
                r["long_waits"] = ipc.long_waits[-20:]
                ipc.take_rest()
                # After take_rest: a length mpv said last, just before the
                # app closed the connection, waits unread until then.
                if ipc.top_duration is not None:
                    r["player_duration"] = round(ipc.top_duration, 3)
                if want_audio and not r["decoder_audio"] and ipc.props.get("audio-params"):
                    # Asked for only after the first position, the decoder
                    # can be missed: if this script was held up just then
                    # (a busy machine), mpv may have queued the rest of a
                    # short file by the time it asks, and plays it out
                    # answering nothing, then says the file is gone. With
                    # the watch held 0.5 s right after the first position,
                    # WavPack, 8-bit 8 kHz WAV and A-law WAV files failed
                    # "no audio was decoded" every time, played to the end.
                    r["decoder_audio"] = ipc.props.get("audio-codec-name") or "(unnamed)"
                if want_audio:
                    said = sound_peak(ipc.props.get(LEVEL_PROPERTY))
                    if said is not None:
                        r["sound_peak"] = max(said, r.get("sound_peak", said))
                    if "sound_peak" in r:
                        r["sound_peak"] = round(r["sound_peak"], 1)
                    if clip.get("channel_peaks"):
                        # Since the file opened: what mpv said last.
                        r["channel_peaks"] = [round(p, 1) for p in
                                              channel_peaks(ipc.props.get(LEVEL_PROPERTY))]
                    for prop in ("volume", "mute"):
                        if ipc.props.get(prop) is not None:
                            r[prop] = ipc.props[prop]
                    try:
                        rate = float((ipc.props.get("audio-params") or {}).get("samplerate"))
                    except (TypeError, ValueError):
                        rate = 0.0
                    if ipc.top_piece is not None and rate > 0:
                        r["dec_piece"] = round(ipc.top_piece / rate, 3)
                if ipc.top_audio_pts is not None:
                    r["audio_pts_top"] = round(ipc.top_audio_pts, 3)
                if want_video and ipc.top_pos is not None and ipc.top_pos > r["played"]:
                    r["played_polled"] = r["played"]   # as read by request
                    r["played"] = ipc.top_pos
                for ev in ipc.events:
                    if ev.get("event") == "end-file":
                        r["end_reason"] = ev.get("reason")
                        if ev.get("file_error"):
                            r["end_error"] = ev.get("file_error")
                ipc.close()
        try:
            proc.wait(timeout=max(1.0, timeout - (time.monotonic() - start)))
        except subprocess.TimeoutExpired:
            killed.set()
            proc.kill()
            proc.wait()
    exited_at = time.monotonic()   # the app's process is gone by now
    r["exit_code"] = proc.returncode
    r["seconds"] = round(exited_at - start, 2)
    if idle_at is not None:
        # From the end of the file (the player first seen idle) to the end
        # of the app's process, or to its kill: the app closes its player's
        # connection before the rest of its shutdown, which counts too.
        r["quit_seconds"] = round(exited_at - idle_at, 2)
    if first_pos and ipc is not None and not want_video:
        # Audio only: no playing time before mpv says that playback has
        # started (a song's cover picture shows first; see playback_start).
        restart = playback_start(first_pos, positions, ipc.restarted, ipc.restart_read)
        if ipc.restarted is not None and ipc.restart_read is not None:
            r["restart_window"] = round(ipc.restart_read - ipc.restarted, 2)
        if restart != first_pos:
            r["started_after_first_position"] = round(restart[0] - first_pos[0], 2)
            # Held up across it: how much earlier the sound can have started.
            r["start_unseen"] = round(restart[0] - max(first_pos[0], ipc.restarted), 2)
            first_pos = restart
    if ended_at is not None:
        # The most of the clip that can have played: playback runs in real
        # time (ao=null keeps time like a sound card), so from the first
        # position seen it can have moved on by no more than the time that
        # passed, less the time this script held it paused, until mpv's
        # first answer after it said the file ended (file_gone: it has
        # played out its last sound by then), or, with no answer after
        # that, until the app closed its player. Not to the app's quit
        # after that answer: the quit plays nothing, and on a busy disk it
        # took long enough for an early stop to pass. Without a position
        # seen, from mpv's playback-restart (audio only, see below), or,
        # with none read, from the app's start.
        # The first position counts from its answer, less ANSWER_FLOOR (see
        # where it is read): a slow first answer is stuck time, not playing.
        # Past that, a busy machine makes this larger (a slow answer, and,
        # with none after the end, the quit and a late look at the closed
        # connection, count too); a player that stops early, even one that
        # says it reached the end, makes it small.
        # A later stall is no playing time either, unless the position
        # shows that the file played on through it (see frozen_time).
        since, at = first_pos if first_pos else (start, 0.0)
        if not first_pos and not want_video and ipc is not None:
            # Audio with no position seen: mpv played a short file out whole
            # as it opened, its core too busy to answer (it queues all of a
            # WavPack, 8-bit 8 kHz or A-law WAV file at once), or this
            # script was held up throughout. Its sound starts with mpv's
            # playback-restart ("playback has started"); before it the app
            # was starting and mpv opening the file. Counted from the app's
            # start, that opening (0.65 s here) was playing time, and a
            # player planted to stop 0.4 s into a 1 s song passed: 2 to 3 of
            # 54 songs on every run, with no other load, once observed
            # properties told their sound decoder (with no position, they
            # had failed "no audio was decoded" before). The event says
            # only that it came between the read before the one that
            # brought it and that read's return; nothing after it shows
            # which, so, as in playback_start, the start is the latest: a
            # hold across it counts as no playing, and a file that fails
            # only for that is played again (START_REPLAYS).
            if ipc.restarted is not None:
                earliest, latest = ipc.restarted, max(ipc.restarted, ipc.restart_read or ipc.restarted)
            else:
                earliest, latest = ipc.restarted_late or (None, None)
            if earliest is not None:
                since = latest
                r["start_unseen"] = round(latest - earliest, 2)
        play_end = gone if gone is not None else ended_at
        if gone is not None:
            r["quit_after_end"] = round(ended_at - gone, 2)   # not counted
        r["frozen"] = round(frozen_time(ipc, positions, since, at), 2) if first_pos else 0.0
        # Audio only, as below: video is paused for its picture, and is
        # judged by its position alone.
        allowance, r["playout_max"] = block_limits(clip)
        r["held"] = round(held_time(positions, since, at, allowance), 2) if first_pos and not want_video else 0.0
        if first_pos and not want_video:
            r["behind"] = round(behind_time(positions, since, at), 2)
        r["playing_time"] = round(at + (play_end - since) - paused - max(r["frozen"], r["held"]), 2)
        if first_pos and positions and not want_video:
            # The end of the playing time (audio only: video is never judged
            # by it, and is paused for its picture): from the last position
            # seen to the player's last sign of life (see TAIL_SLACK), or to
            # the end of the file, if mpv answered after it (file_gone).
            seen_at = positions[-1][0]
            if gone is not None:
                last_sign = gone
            else:
                last_sign = ended_at if ipc.unanswered > ANSWER_FLOOR else (ipc.last_answer or seen_at)
            r["after_last_position"] = round(max(0.0, last_sign - seen_at), 2)
            r["left_at_last_position"] = round(max(0.0, clip["duration"] - r["played"]), 2)
        if want_audio and not want_video and ipc is not None:
            sound_decoded(r, ipc)
    if window_asked is not None:
        # The app writes the file (atomically, by rename) before it quits.
        while not os.path.exists(window_png) and time.monotonic() - window_asked < 5:
            time.sleep(0.05)
    if not IS_WINDOWS and os.path.exists(ipc_path):
        try:
            os.remove(ipc_path)
        except OSError:
            pass

    # ---- verdict ----------------------------------------------------------
    with open(log_path, encoding="utf-8", errors="replace") as f:
        app_log = f.read()
    if refused:
        return refused_verdict(r, clip, path, app_log, killed.is_set())
    if r.get("still_stuck"):
        pass   # said above; the app was stopped then
    elif killed.is_set() and r.get("quit_seconds") is not None:
        r["problems"].append(
            f"the app played the file to its end but did not quit: still running "
            f"{r['quit_seconds']:.0f} s after the file ended (killed at the {timeout:.0f} s limit)")
    elif killed.is_set():
        r["problems"].append(f"app did not finish within {timeout:.0f} s (killed)")
    elif r["exit_code"] != 0:
        r["problems"].append(f"app exit code {r['exit_code']} (it reported a playback failure)")
    # Played through: seen playing at least min_played of the clip, or, for
    # audio only, mpv reported the end of the file (its end-file event,
    # "eof") after long enough. On audio the position alone can stop short:
    # mpv reports the end while the last audio is still queued, then plays
    # that out (up to 0.75 s of a 1 s WavPack clip, whose blocks are 0.5 s
    # long) without answering requests, and the app quits. mpv's report
    # alone is not enough either: a player that stops early ("length=", a
    # file cut short) also reports "eof", so its playing time must cover
    # min_played of the clip too. That playing time runs to the end of the
    # file (file_gone), not to the app's quit, which can be slow; so it is
    # loose only by mpv's next answer there, and, on video, by the picture
    # requests: with the quit counted too (0.2-0.45 s), a 1 s video that
    # stopped at 50-70% passed. Video needs no such bound: its position is
    # the last frame's, which mpv reports before the end (0.81-0.98 of every
    # sample clip), so a video clip must be seen playing that far: in an
    # answer, or in a position mpv sent of itself (ipc.top_pos), which a
    # watch held up on a busy machine can't miss (the DVD clip is past the
    # bar for only its last 0.15 s).
    limit = clip["duration"] * min_played
    r["reached_end"] = r.get("end_reason") == "eof"
    if r.get("end_reason") not in (None, "eof"):
        r["problems"].append(f"playback ended with '{r['end_reason']}' {r.get('end_error', '')}".strip())
    elif clip.get("one_frame") and (r.get("still_stuck") or r.get("quit_seconds") is not None
                                    or (r["exit_code"] == 0 and not killed.is_set())):
        # A single frame has no playing time to measure (mpv's position stays
        # at 0), and the app can quit before mpv's end-of-file report reaches
        # this script. The app's exit code 0 says it played the file to its
        # end without a failure; so does its player going idle after the
        # picture; the picture is checked below. (A picture that never ended,
        # or an app that did not quit after it, is a problem already.)
        pass
    elif r["played"] >= limit:
        pass
    elif want_video:
        r["problems"].append(f"played only {r['played']:.2f} of {clip['duration']:.1f} s"
                             + (" (mpv reported the end of the file)" if r["reached_end"] else ""))
    elif not r["reached_end"]:
        r["problems"].append(f"played only {r['played']:.2f} of {clip['duration']:.1f} s")
    elif (short := sound_short_problem(r, limit)):
        # mpv said the file ended, and had decoded less sound than must
        # play, so no playing time can make up for it (see SOUND_COUNTS):
        # judged before the time, which forgives a position standing still
        # by up to a block, and a file that holds less never plays again
        # for START_REPLAYS.
        r["problems"].append(short)
    elif r.get("stuck", 0.0) > STALL_BUDGET:
        # The playing time counts real time, also the time mpv answered
        # nothing because its core was stuck, when it plays on only what it
        # had queued. Stalls would then stand in for the file: a player
        # stuck for 11 s, or for 4.9 s, or twice for 3 s, that then stopped
        # 0.05 s into a 1 s file passed, and so did one whose stalled
        # request was never answered before the app quit. Its time can't be
        # told from the stalls' (mpv's position can lag what it played by
        # its queue, a whole 1 s block on TTA, so it can't bound the time
        # either), so the file must be seen playing far enough. Every stall
        # within the playing time, answered or not, adds up against
        # STALL_BUDGET: no real audio file came near it (at most 0.89 s, on
        # 2 busy cores with six lanes). Stalls before it (a file slow to
        # open) can't stand in for the file, and don't count.
        r["problems"].append(
            f"played only {r['played']:.2f} of {clip['duration']:.1f} s: mpv reported the end of "
            f"the file, but its player answered nothing for {r['stuck']:.1f} s in all, so the "
            "time that passed doesn't show how much played")
    elif (tail := tail_problem(r)):
        r["problems"].append(tail)
    elif r.get("playing_time", 0.0) < limit:
        r["problems"].append(
            f"ended too soon: mpv reported the end after at most {r.get('playing_time', 0.0):.2f} s "
            f"of playing, for {clip['duration']:.1f} s of the clip (seen up to {r['played']:.2f} s"
            + (f"; its player stood still for {max(r['frozen'], r.get('held', 0.0)):.2f} s more"
               if r.get("frozen") or r.get("held") else "") + ")")
        unseen = r.get("start_unseen", 0.0)
        if unseen > ANSWER_FLOOR and r["playing_time"] + unseen >= limit:
            # See START_REPLAYS.
            r["start_unknown"] = True
            r["problems"][-1] += (f"; this check was held up across the start of its sound, "
                                  f"which can have come up to {unseen:.2f} s earlier")
    if want_audio and not r["decoder_audio"]:
        r["problems"].append("no audio was decoded")
    elif want_audio and clip.get("audio_decoder") and r["decoder_audio"] != clip["audio_decoder"]:
        # A file whose sound looks like another kind (a DTS music CD's WAV
        # looks like plain CD audio) and plays as noise if taken for it.
        r["problems"].append(f"its sound was decoded as {r['decoder_audio']}, not {clip['audio_decoder']}")
    if want_audio and r["decoder_audio"]:
        silent = silence_problems(r)
        r["problems"] += silent
        if not silent:
            r["problems"] += start_silence_problems(r)
            lost = late_silence_problems(r) + end_silence_problems(r)
            r["problems"] += lost or track_end_problems(r)
            sound_reach(r)
        r["problems"] += channel_problems(r, clip)
        if not want_video:
            r["problems"] += piece_problems(r, clip)
    if r.get("player_duration") is not None and r["player_duration"] > clip["duration"] + LENGTH_SLACK:
        r["problems"].append(
            f"the clip list says the file is {clip['duration']:g} s long, but its player says "
            f"{r['player_duration']:.2f} s: the list is wrong, and judged by it the clip would pass "
            f"on less than {min_played:.0%} of the file")
    if clip.get("whole_length") and (r.get("player_duration") is None
                                     or r["player_duration"] < clip["duration"] - LENGTH_SLACK):
        # Joined from pieces whose clock starts again: FFmpeg takes a TS
        # file's length from the times at its start and its end, the last
        # piece's alone, unless the app moves them on (src/player/TsJoins.h).
        said = "no length" if r.get("player_duration") is None else f"{r['player_duration']:.2f} s"
        r["problems"].append(f"its player says {said} of the {clip['duration']:g} s the file holds: "
                             "the seek bar spans only part of it")
    if clip.get("cut_short"):
        # Cut off halfway: it must play up to the cut, and the app must say
        # that the file ended early.
        if app_says(app_log, "Ended early, the file is cut short: ", path) is not None:
            r["message"] = "ended early: the file is cut short"
        else:
            r["problems"].append("the app did not say that the file ended early")
    if clip.get("subtitle") and (r.get("subtitle_seen") or "").strip() != clip["subtitle"]:
        r["problems"].append(f"subtitle not shown (mpv's current subtitle: {r.get('subtitle_seen')!r})")
    if want_video:
        if not r["decoder_video"]:
            r["problems"].append("no video decoder ran")
        # What the user sees: the app's own video area.
        if os.path.exists(window_png):
            try:
                r["window"] = window_stats(window_png)
                r["problems"] += window_problems(window_png, clip)
            except Exception as e:
                r["problems"].append(f"app window picture unreadable: {e}")
        elif window_asked is not None:
            r["problems"].append("the app saved no picture of its video area "
                                 f"(its answer: {r.get('window_reply') or 'none'})")
        if os.path.exists(frame):
            try:
                w, h, mean, sd = frame_stats(frame)
                r["frame"] = {"w": w, "h": h, "mean": round(mean, 1), "stddev": round(sd, 1)}
                if is_blank(mean, sd):
                    r["problems"].append(f"picture is black or blank (brightness {mean:.0f}, contrast {sd:.0f})")
                # mpv's "video" screenshot is the decoded frame before
                # rotation; the renderer turns it by video-params' rotate.
                rot = (r.get("video_params") or {}).get("rotate") or 0
                sw, sh = (h, w) if rot in (90, 270) else (w, h)
                r["frame"]["shown_w"], r["frame"]["shown_h"] = sw, sh
                ew, eh = clip["display_w"], clip["display_h"]
                if ew and eh and abs((sw / sh) / (ew / eh) - 1) > 0.03:
                    r["problems"].append(f"picture would show as {sw}x{sh}, expected the shape of {ew}x{eh}")
            except Exception as e:  # unreadable image
                r["problems"].append(f"frame unreadable: {e}")
        elif not any(p.startswith("screenshot failed") for p in r["problems"]):
            r["problems"].append("no frame captured")
        if os.path.exists(frame) and not clip.get("one_frame"):
            # The picture must move on from the pair's first frame (MOVE_GAP):
            # the frame judged above, or a late one (move_pair).
            first, first_pos, want_gap = frame, r.get("shot_pos"), MOVE_GAP
            if os.path.exists(base_frame):
                first, first_pos, want_gap = base_frame, r.get("base_pos"), LATE_GAP
            if not os.path.exists(later_frame):
                # The file ended before the second frame was due: a busy
                # machine that saw the clip late. Said, not failed.
                r["move_unchecked"] = "the file ended before a second frame was taken"
                # But a late first frame that is black is a picture lost
                # all the same: a Theora copy of a 2 s clip, black from
                # 1.4 s on, gave the late pair's first frame at 1.72 s,
                # black, and no second (Ubuntu 26.04 Docker, 16 December
                # 2026: mpv's position skipped ahead over the black part).
                if first == base_frame:
                    try:
                        lost = blank_problem(first, f"the frame at {first_pos:.2f} s")
                    except Exception as e:  # unreadable image
                        lost = f"the frame at {first_pos:.2f} s is unreadable: {e}"
                    if lost:
                        r["problems"].append(f"the picture was lost later: {lost}")
            else:
                try:
                    change = picture_change(first, later_frame)
                    gap = (r.get("later_pos") or 0) - (first_pos or 0)
                    r["picture_change"] = round(change, 4)
                    # Late frames lost to zeros can decode black, or to one
                    # flat colour, and so differ from a good frame before
                    # them: a Sega SER copy zeroed from half its bytes on
                    # went black there, and "moved".
                    late_blank = [p for p in (
                        blank_problem(first, f"the frame at {first_pos:.2f} s") if first == base_frame else None,
                        blank_problem(later_frame, f"the frame at {(r.get('later_pos') or 0):.2f} s"))
                        if p]
                    if late_blank:
                        r["problems"] += [f"the picture was lost later: {p}" for p in late_blank]
                    elif change >= MOVE_SHARE:
                        pass
                    elif first == base_frame and os.path.exists(further_frame):
                        # The late pair's frames are the same: has the
                        # picture moved on by the last frame taken further
                        # on (further_after)? A picture repeated for longer
                        # than LATE_GAP has; a frozen one has not.
                        further_pos = r.get("further_pos") or 0
                        moved_on = picture_change(first, further_frame)
                        r["further_change"] = round(moved_on, 4)
                        lost = blank_problem(further_frame, f"the frame at {further_pos:.2f} s")
                        if lost:
                            r["problems"].append(f"the picture was lost later: {lost}")
                        elif moved_on < MOVE_SHARE:
                            r["problems"].append(
                                f"the picture stood still: the frames at {first_pos:.2f} s and "
                                f"{r['later_pos']:.2f} s are the same ({change:.2%} of it changed), "
                                f"and so is the last of {r.get('further_frames', 0)} taken on, "
                                f"at {further_pos:.2f} s ({moved_on:.2%})")
                    elif gap < want_gap - 0.01:
                        # Taken too close to tell (the clip's first frame
                        # came late, and the second can't wait past 80% of
                        # it): said, not failed.
                        r["move_unchecked"] = f"the two frames came only {gap:.2f} s of the clip apart"
                    else:
                        r["problems"].append(
                            f"the picture stood still: the frames at {first_pos:.2f} s and "
                            f"{r['later_pos']:.2f} s are the same ({change:.2%} of it changed)")
                except Exception as e:  # unreadable image
                    r["problems"].append(f"second frame unreadable: {e}")
    if clip.get("control"):
        # A control must fail, and for the expected reason.
        r["control"] = clip["control"]
        text = " ".join(r["problems"])
        if clip["control"] == "black":
            # Must be caught by the check of what the app's window shows.
            r["passed"] = "app window shows a black" in text
        elif clip["control"] == "still":
            # Must be caught by the check that the picture moves.
            r["passed"] = "the picture stood still" in text
        elif clip["control"] == "silent_late":
            # Heard at its start, then silence: must be caught by the check
            # that the sound is still heard late (LATE_FILTER).
            r["passed"] = "its sound went silent late: " in text
        elif clip["control"] == "silent_end":
            # Heard late, then silence before the end: must be caught by
            # the check that the sound is heard to near its end
            # (SOUND_TO_END), not by the one that it is heard late.
            r["passed"] = "its sound stopped before the end: " in text
        elif clip["control"] == "ran_out":
            # A song cut off short of the bar, its header stating the whole
            # length: must be caught by the sound decoded in all
            # (SOUND_COUNTS), not by its playing time, which forgave the
            # standstill at the cut (it passed so in one run of four).
            r["passed"] = "its sound ran out at " in text
        elif clip["control"] == "silent_start":
            # Silent at its start, then heard to its end: must be caught by
            # the check that the sound is heard from near its start
            # (START_SOUND), not by its level or the later rules.
            r["passed"] = "its sound started late: " in text
        elif clip["control"] == "still_late":
            # Must be caught by the late pair of frames (move_pair): its
            # first half moves, so an early pair sees it move.
            r["passed"] = "the picture stood still" in text and r.get("base_pos") is not None
        elif clip["control"] == "lost_late":
            # Must be caught by the late pair's check for a black or flat
            # picture: without it, two black frames are only "the same".
            r["passed"] = "the picture was lost later: " in text
        elif clip["control"] == "silent":
            # Must be caught by the sound's level, measured, not by the
            # lack of a measure: it plays to its end, decoded.
            r["passed"] = "its sound is silent: " in text and "never measured" not in text
        else:
            r["passed"] = "exit code" in text or "playback ended with" in text
        r["problems"] = (["(expected) " + p for p in r["problems"]] if r["passed"]
                         else [f"control did not fail as expected ({clip['control']}): "
                               + (text or "it passed")])
    else:
        r["passed"] = not r["problems"]
    return r


# The app's own messages (qInfo/qWarning) must reach the log on every
# system. A Windows GUI program sends them to the debugger, and on macOS (and
# on Linux without a terminal) Qt can send them to the system log instead,
# unless told to write them to stderr. VP_SETTINGS_DIR (set in main): the
# app keeps its settings in the results folder, never where the person's own
# copy keeps them. VP_NO_SYSTEM_MEDIA_KEYS: the app leaves the system's media
# keys and its panel of what plays alone (src/main.cpp), so a run on a
# person's own computer never takes them from the app they listen with.
APP_ENV = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_NO_SYSTEM_MEDIA_KEYS="1")


def app_says(app_log, prefix, path):
    """The rest of the app's log line `<prefix><path>: <rest>` (or
    `<prefix><path>` at the end of the line, giving ""), or None. The app
    writes the path the way Qt does: absolute, with / on every system, and
    possibly spelled differently from this script's path (a drive letter's
    case, macOS's /private/tmp), so only the file's own name is compared."""
    name = path.replace("\\", "/").rsplit("/", 1)[-1]
    for line in app_log.splitlines():
        if prefix not in line:
            continue
        rest = line.split(prefix, 1)[1].replace("\\", "/")
        if rest.rstrip() == name or rest.rstrip().endswith("/" + name):
            return ""
        tail = "/" + name + ": "
        if tail in rest or rest.startswith(name + ": "):
            return rest.split(name + ": ", 1)[1].strip()
    return None


# A damaged or unplayable file must be refused within this many seconds.
REFUSE_WITHIN = 10.0


def refused_verdict(r, clip, path, app_log, killed):
    """A file that can't be played: the app must give up quickly, exit with
    code 1 (--exit-on-end) and tell the user why (the message it shows is
    also written to its log as "Can't play <path>: <reason>")."""
    line = app_says(app_log, "Can't play ", path)
    if line is not None:
        r["message"] = line
    if killed:
        r["problems"].append("the app hung on it (killed)")
    elif r["seconds"] > REFUSE_WITHIN:
        r["problems"].append(f"the app took {r['seconds']:.0f} s to give up")
    if r["exit_code"] in (0, None):
        r["problems"].append("the app reported success for a file it can't play")
    if not line:
        r["problems"].append("the app showed no message saying why it can't play it")
    elif clip.get("message_has") and clip["message_has"].lower() not in r["message"].lower():
        r["problems"].append(f"the app's message does not say why (expected it to mention "
                             f"\"{clip['message_has']}\"): {r['message']}")
    r["passed"] = not r["problems"]
    return r


def add_warnings(r):
    """Not failures: things worth a look."""
    r["warnings"] = []
    tries = r.get("window_attempts") or []
    if len(tries) > 1 and tries[-1] == "ok":
        r["warnings"].append(f"window picture right only on try {len(tries)} (first: {tries[0]})")
    if r["seconds"] > r["duration"] * 5 + 5:
        r["warnings"].append(f"slow: took {r['seconds']:.0f} s for a {r['duration']:.0f} s clip")
    if r["passed"] and r.get("quit_seconds", 0) > SLOW_QUIT:
        r["warnings"].append(f"slow to quit: {r['quit_seconds']:.0f} s after the file ended")
    if r["passed"] and r.get("plays", 1) > 1:
        r["warnings"].append(f"passed on play {r['plays']}: before, this check was held up across "
                             "the start of its sound, and it fell short without that time")
    if r.get("move_unchecked"):
        r["warnings"].append(f"not seen to move: {r['move_unchecked']}")
    if r.get("late_unchecked"):
        r["warnings"].append(f"sound not judged late: {r['late_unchecked']}")
    if r.get("slowest_answer", 0) > SLOW_ANSWER:
        r["warnings"].append(f"slow to answer: the app's player took {r['slowest_answer']:.0f} s "
                             "to answer one request (busy, as when it sets up a decoder)")


def markdown(results, label, skipped, meta):
    formats = [r for r in results if not r.get("control")]
    controls = [r for r in results if r.get("control")]
    n_pass = sum(r["passed"] for r in formats)
    lines = [f"### Format playback: {label} — {n_pass} of {len(formats)} formats passed", ""]
    if controls:
        ok = sum(r["passed"] for r in controls)
        lines += [f"Controls (files that must fail, to prove the checks work): {ok} of "
                  f"{len(controls)} failed as expected.", ""]
    if meta:
        lines += [meta, ""]
    lines += ["| Clip | Container | Video | Audio | Result | Played | Time | On screen (app window) | Decoded frame | Decoders | Problem |",
              "|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in results:
        shown = "—"
        if r.get("window"):
            ws = r["window"]
            if ws["bbox"]:
                shown = f"{ws['bbox'][2]}x{ws['bbox'][3]} picture in {ws['w']}x{ws['h']}, brightness {ws['mean']:.0f}"
            else:
                shown = f"black ({ws['w']}x{ws['h']})"
        took = f"{r['seconds']:.1f} s" + (" ⚠️ slow" if any(w.startswith("slow") for w in r.get("warnings", [])) else "")
        pic = "—"
        if r.get("frame"):
            f = r["frame"]
            pic = f"{f['shown_w']}x{f['shown_h']}, brightness {f['mean']:.0f}"
            if (f["shown_w"], f["shown_h"]) != (f["w"], f["h"]):
                pic += f" (decoded {f['w']}x{f['h']}, turned)"
        vdec = r.get("decoder_video")
        if vdec and r.get("hwdec"):
            vdec += " (software)" if r["hwdec"] == "no" else f" (hardware: {r['hwdec']})"
        dec = " / ".join(d for d in (vdec, r.get("decoder_audio")) if d) or "—"
        played = f"{r['played']:.2f} of {r['duration']:.1f} s"
        if r.get("reached_end"):
            played += ", to the end"
        if r.get("control"):
            verdict = "✅ failed as expected (control)" if r["passed"] else "❌ CONTROL DID NOT FAIL"
        elif r.get("message"):
            verdict = ("✅ " if r["passed"] else "❌ ") + "said: " + r["message"]
        else:
            verdict = "✅ pass" if r["passed"] else "❌ FAIL"
        lines.append("| {} | {} | {} | {} | {} | {} | {} | {} | {} | {} | {} |".format(
            r["file"], r["container"], r["video_codec"] or "—", r["audio_codec"] or "—",
            verdict, played, took, shown, pic,
            dec.replace("|", "/"),
            "; ".join(r["problems"] + ["⚠️ " + w for w in r.get("warnings", [])]).replace("|", "/") or ""))
    if skipped:
        lines += ["", "Not generated (this FFmpeg could not encode them):", ""]
        lines += [f"- {s['name']}: {s['reason']}" for s in skipped]
    return "\n".join(lines) + "\n"


def make_parser():
    """The command line, apart so the self-test (play_clips_test.py) reads
    the same defaults, the --min-played bar above all, that a format run uses.
    No abbreviations: --min-played is its only spelling, so the self-test's
    look for callers that set it (check_callers) can't miss one."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                 allow_abbrev=False)
    ap.add_argument("--app", required=True, help="the VideoPlayer executable")
    ap.add_argument("--clips", required=True, help="folder with manifest.json")
    ap.add_argument("--out", required=True)
    ap.add_argument("--label", default=sys.platform)
    ap.add_argument("--mpv-option", action="append", default=[], help="extra NAME=VALUE for the app")
    ap.add_argument("--timeout", type=float, default=60.0, help="seconds per clip")
    ap.add_argument("--min-played", type=float, default=PLAYED_BAR,
                    help="share of each clip that must be seen played (default 75%%); "
                         "a run may raise it, never lower it")
    ap.add_argument("--only", default="", help="comma-separated clip names")
    ap.add_argument("--screen-grab", action="store_true",
                    help="also save a picture of the whole screen per video clip (evidence only)")
    ap.add_argument("--window", default="", metavar="WxH",
                    help="the window size the app starts with, as if the person had left it "
                         "so (see seed_window); unset, the app's own default (960x600)")
    return ap


def parse_window(text):
    """--window's "WxH" as (w, h), or None for ""; raises ValueError."""
    if not text:
        return None
    m = re.fullmatch(r"(\d+)x(\d+)", text)
    if not m or int(m.group(1)) < 1 or int(m.group(2)) < 1:
        raise ValueError(f"--window wants WIDTHxHEIGHT, like 480x300, not {text!r}")
    return int(m.group(1)), int(m.group(2))


def seed_window(settings_dir, size):
    """Start the app at `size`, as if the person had left its window so:
    the window size it remembers (src/sizing/WindowMemory.cpp, its INI
    file under VP_SETTINGS_DIR), written only where it remembers none yet.
    Each clip then opens into that window and keeps it ("Keep my size"),
    the picture scaled to fit, as for a person.

    Why the format check uses it: on CI the app draws in software (Mesa's
    llvmpipe), and drawing is most of what playing a clip costs the
    machine there: a 2 s 640x360 clip cost 1.5 CPU-s in the 960x600 window
    the app opens with, and 0.7 CPU-s at 480x300; a 3 s sound file 0.54
    against 0.31 (Ubuntu 26.04 in Docker, 16 December 2026). With fourteen
    lanes on 4 cores the cores are full, so that time is the check's.
    What is checked stays the same: the picture still fills the window in
    the clip's shape (window_problems), the frame mpv decoded is still
    saved at the clip's own size (screenshot-to-file), and the sound and
    the playing to the end are untouched by the window."""
    ini = os.path.join(settings_dir, "VideoPlayer", "Video Player.ini")
    if os.path.exists(ini):
        return
    os.makedirs(os.path.dirname(ini), exist_ok=True)
    w, h = size
    with open(ini, "w", encoding="utf-8") as f:
        f.write(f"[window]\nversion=1\nx=100\ny=100\nwidth={w}\nheight={h}\n")


def main(argv=None):
    ap = make_parser()
    args = ap.parse_args(argv)
    # The bar a run judges every clip by (bar a cut-short clip's own,
    # generate_clips.py): a run may ask for more, never for less, so no
    # caller can pass sound files sooner. play_clips_test.py checks that
    # this value, unchanged, is what each clip is played with. Written as
    # "not >=", so a bar of NaN (which compares False both ways, and with
    # which every clip would pass) is refused too.
    if not args.min_played >= ap.get_default("min_played"):
        ap.error(f"--min-played {args.min_played} is not at or above the bar of "
                 f"{ap.get_default('min_played'):.0%}: a run may raise it, never lower it")
    # On Windows, output to a pipe is in the ANSI code page, and one letter
    # outside it (of a user name in a path, or a byte mpv logged that isn't
    # UTF-8) would stop this script after every clip had played.
    sys.stdout.reconfigure(errors="replace")
    global SCREEN_GRAB
    SCREEN_GRAB = args.screen_grab

    with open(os.path.join(args.clips, "manifest.json"), encoding="utf-8") as f:
        manifest = json.load(f)
    os.makedirs(os.path.join(args.out, "logs"), exist_ok=True)
    os.makedirs(os.path.join(args.out, "frames"), exist_ok=True)
    os.makedirs(os.path.join(args.out, "window"), exist_ok=True)
    APP_ENV["VP_SETTINGS_DIR"] = os.path.abspath(os.path.join(args.out, "app-settings"))
    try:
        window = parse_window(args.window)
    except ValueError as e:
        ap.error(str(e))
    if window:
        seed_window(APP_ENV["VP_SETTINGS_DIR"], window)
    if args.screen_grab:
        os.makedirs(os.path.join(args.out, "screens"), exist_ok=True)
    only = {n for n in args.only.split(",") if n}
    # A clip of the manifest with a lower share of its own (clip_bar) stops
    # the whole run before any clip plays, whichever clips --only picks:
    # the manifest was written wrong, so no result of it can be trusted.
    # So does a clip whose length in the manifest is shorter than
    # generate_clips.py makes it (check_length): judged by the length in the
    # list, the bar would be a share of less than the file holds.
    made = made_lengths()
    for clip in manifest["clips"] + manifest.get("controls", []):
        try:
            clip_bar(clip, args.min_played)
            check_length(clip, made)
        except ValueError as e:
            print(f"play_clips.py: error: {e}", file=sys.stderr)
            sys.exit(2)

    results = []
    for clip in manifest["clips"] + manifest.get("controls", []):
        if only and clip["name"] not in only:
            continue
        r = play_clip(args.app, clip, args.clips, args.out, args.mpv_option, args.timeout, args.min_played)
        add_warnings(r)
        results.append(r)
        if clip.get("control"):
            status = ("failed as expected (control)" if r["passed"]
                      else "CONTROL DID NOT FAIL: " + "; ".join(r["problems"]))
        else:
            status = "pass" if r["passed"] else "FAIL: " + "; ".join(r["problems"])
        print(f"{clip['file']:28s} {r['seconds']:6.2f}s  {status}", flush=True)

    meta = (f"App: `{os.path.basename(args.app)}` · extra mpv options: "
            f"{', '.join(args.mpv_option) or 'none'} · runner: {args.label}")
    md = markdown(results, args.label, manifest.get("skipped", []), meta)
    with open(os.path.join(args.out, "results.md"), "w", encoding="utf-8") as f:
        f.write(md)
    with open(os.path.join(args.out, "results.json"), "w", encoding="utf-8") as f:
        json.dump({"label": args.label, "results": results,
                   "skipped": manifest.get("skipped", [])}, f, indent=2)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as f:
            f.write(md + "\n")
    failed = [r["file"] for r in results if not r["passed"]]
    n_formats = sum(1 for r in results if not r.get("control"))
    n_fmt_fail = sum(1 for r in results if not r.get("control") and not r["passed"])
    print(f"\n{n_formats - n_fmt_fail} of {n_formats} clips passed" +
          (f"; failed: {', '.join(failed)}" if failed else ""))
    # On CI, show one video clip's app log (renderer and mpv warnings) and
    # the log of every failure, since artifacts are a download away.
    first_video = next((r for r in results if r["kind"] == "video" and not r.get("control")), None)
    show = ([first_video] if first_video else []) + [r for r in results if not r["passed"] or r.get("warnings")]
    for r in [r for i, r in enumerate(show) if r not in show[:i]]:
        print(f"\n---- app log: {r['file']} ----")
        with open(os.path.join(args.out, "logs", r["name"] + ".log"), encoding="utf-8", errors="replace") as f:
            print(f.read()[-4000:])
    return 1 if failed or not results else 0


if __name__ == "__main__":
    sys.exit(main())
