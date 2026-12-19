#!/usr/bin/env python3
"""Tests the format check's watch on the app (tests/formats/play_clips.py),
run by ctest (Linux and macOS: the stand-in serves mpv's IPC on a Unix
socket, as the app does there).

play_clips.py asks the app's player (mpv, through its JSON IPC) where it is,
about every 30 ms, until the app quits at the end of the file. mpv answers
nothing while its core is busy, as when it sets up a decoder: FFV1's Vulkan
decoder, on a machine with no graphics card and Mesa's software Vulkan,
held every answer for over 10 s with six lanes on 2 cores. The watch used
to give up on an answer after 10 s and take that as the app's quit; the
clip, which then played to its end, failed as "played only 0.00 s".

First, with no player at all, the default share of a clip that a format
run must see played (play_clips.py --min-played) must be 75%: every case
below plays with that same default, so a lowered one would pass every real
run's sound files sooner and nothing else here would notice. Nor may a run
get round it: no script or doc of the repository passes its own
--min-played (check_callers), play_clips.py's own run plays every clip with
the bar it read and refuses a lower one, or none (NaN), and stops before
any clip plays if its manifest gives a clip a lower share of its own but one
cut short, at 30% (check_run_bar), and no clip in the generated list plays
to such a lower share (check_clip_bars). play_one refuses a caller's lower
bar, or none, too. The bar is a share of each clip's length in the list,
so a shorter length lowers it the same way: the run stops if the list
gives a clip less than generate_clips.py makes it (check_run_bar, which
plants it), generate_clips.py makes no clip shorter than its FFmpeg
commands say (check_made_lengths), and a file whose player says it is
longer than the list fails (the stand-in-length cases below).

A stand-in for the app (written here, started by its #! line) serves mpv's
IPC for a 1 s sound file, playing it in real time, and quits at its end
with exit code 0, as the app does with --exit-on-end. Its options, passed
as the app's --mpv-option, make it misbehave:

- stand-in-stall=SECONDS: answers nothing for that long once asked, then
  plays the whole file. Must pass: the file played. 11 s, longer than the
  old limit; the slow answer is named as a warning.
- stand-in-hang: answers nothing, ever, and never quits. Must fail: the app
  is killed at the clip's time limit.
- stand-in-stop=SECONDS: plays that much of the file, reports its end
  (mpv's end-file, "eof") and quits with exit code 0. Must fail: it played
  too little. (Played on its own, after the other cases: see main.)
- stand-in-stall=1 with stand-in-stop=0.4: answers its first request (the
  first position) only after 1 s, then plays 0.4 s and reports the end.
  Must fail: the playing time starts at that answer, not at the request.
  (From the request, the stuck second counted as playing and it passed; so,
  now and then, did the plain 0.4 s stop on a busy machine, whose first
  answer came up to 0.4 s late.)
- stand-in-garble: answers with a line that isn't JSON, then plays on.
  Must fail, and say that the watch was lost, not that the file played
  too little.
- stand-in-stall=SECONDS with stand-in-stop=0.05: answers nothing for that
  long, then plays 0.05 s and reports the end. Must fail: a stall in the
  answers is no playing time. (The check counted the real time from the
  first position seen, asked for before the stall, and passed it: with an
  11 s stall since the watch waits for slow answers, with a 6 s one before
  that too.)
- stand-in-drain=SECONDS: like mpv at the end of a file whose last audio is
  still queued (up to 0.75 s of a 1 s WavPack clip): once that much of the
  file is left, it answers nothing more, plays it out and quits; not before
  its sound decoder has been read, as mpv's has by then. (From 0.25 s on,
  a busy machine's slow first round of requests met the drain first, the
  decoder's request was never answered, and the case failed "no audio was
  decoded", once in 60 runs at 12 self-tests at once. Its twin, with
  stand-in-answer-delay=0.15, failed every time; without
  stand-in-stall-after, that delay is on every answer.) Must pass:
  the file played to its end, though the last position seen is short of it.
  With stand-in-drain-answer it then answers that request with "property
  unavailable" before it quits, as mpv does at the end of TTA and WavPack
  files (the request is answered after 0.99 s or 0.56 s). Must pass too,
  going on after its last position for no longer than what was left.
  With stand-in-drain-seen (on every such case here, and on those of
  stand-in-end-drain below), the file stands still where its play out
  starts until it has shown that position, and plays out from the next
  request: the watch sees where the play out began however slow its
  rounds are. (Without it, on 2 cores in a whole ctest run, the watch's
  round after its first came only once the play out had begun, it saw
  nothing past 0 s, and a good player failed for 1.16 s after that
  position.)
- stand-in-stall=0,1 with stand-in-stop=0.4: answers its first request
  (the first position) at once, then nothing for 1 s (standing still),
  then stops 0.4 s into the file. Must fail: a later stall is no playing
  time either. (It passed while only the first answer's stall was taken
  out of the playing time: under the stall budget, it came to 1.43 s.)
  Played on its own after the batch, as the plain 0.4 s stop is. Its
  sibling, stand-in-stall-after=3 with stand-in-stall=2.3 and
  stand-in-stop=0.05: answers its first round (the file held at 0 s),
  then nothing for 2.3 s on the next position request, then stops 0.05 s
  in. Must fail too (it came to 2.36 s).
- stand-in-stall=0,1.5,0.4 with stand-in-stall-plays-at=2 and
  stand-in-stop=0.45: answers its first request, then nothing for 1.5 s
  (standing still), then nothing for 0.4 s while it plays on (only the
  stall numbered 2, counting from 0, plays), then stops 0.45 s in. Must
  fail: both stalls come before the next position, and the 0.4 s it
  played covers them once, not once each (credited to each, only 0.97 s
  of the 1.5 s it stood still was taken out, and it passed). Played on
  its own after the batch, as the other stops at about 0.4 s are. Its
  file plays only in that stall until a position after it is shown (it
  stands still between requests): played on between the watch's rounds,
  it could reach 0.45 s before that position, and then failed for that.
- stand-in-stall-gone: a stall then ends the file: the stalled request is
  answered "property unavailable" (with stand-in-stall-gone=quiet, not
  answered at all), mpv's end-file is sent, and it quits, as mpv does
  after it plays out the end of a file. With stand-in-stall-from=0.2 and
  stand-in-stall=1.5: plays to 0.2 s, stands still there until the next
  request, answers nothing for 1.5 s on it, then says it ended. (The
  stall came on the eleventh request, meant as about 0.2 s in; on 2 cores
  in a whole ctest run the watch's rounds were slow enough that the file
  had played to 0.82-0.98 s by then, where a stall is mpv playing out the
  end, and the case passed.) Must fail, both ways: with 0.8 s of the file left, the 1.5 s
  after the last position can't all have been playing (it passed, playing
  time 1.77 s, while the stall stayed under the stall budget). So must
  stand-in-stall=0,0,0,2.3, standing still 2.3 s at the start. A stall no
  longer than what was left of the file (0.9 s about 0.2 s in) can't be
  told from mpv playing out the end of a file (below), and passes.
- stand-in-stall=0,0.5 with stand-in-stall-plays, stand-in-drain=0.3 and
  stand-in-drain-answer: answers nothing for 0.5 s while it plays on (its
  position moves on across the stall), then plays out the end as above.
  Must pass: a stall counts only as far as the position doesn't cover it.
- stand-in-stall=4.9, stand-in-stall=3,3 (one stall on each of two
  requests) or stand-in-stall=1.5,1.5,1.5, with stand-in-stop=0.05:
  shorter stalls, each under the 5 s that marks a slow answer, the later
  ones while the file plays. Playback
  stands still while the player answers nothing, as mpv's does when its
  core is stuck. Must fail: together they are no playing time either.
- stand-in-no-reply with stand-in-stall=11 and stand-in-stop=0.05 (and
  stand-in-stall-after=3: the first three requests, as far as its sound
  decoder, are answered): the stalled request is never answered; the player
  plays on to 0.05 s, reports the end and quits. Must fail: a wait that ends with the app's quit counts as
  a stall too. (Only answered requests were timed, so this passed.) The
  file stays at 0 s while those first requests are answered, and starts at
  the stall: had it started at the first answer, a busy machine's three
  round trips could reach its 0.05 s end, and it quit before the stall.
  Its twin adds stand-in-answer-delay=0.1 (each answered request takes
  0.1 s longer, 0.3 s in all, as on a busy machine) and must fail the same
  way.
- stand-in-hold=AT,SECONDS: once the file reaches AT, its position stands
  still there for SECONDS while it answers every request at once, then it
  reports the end and quits. With 0.2,1.5, 0.2,3 and 0.05,1 it must fail:
  its position fell behind real time, so the time that passed is no
  playing time (it passed: read until the end, a still position was never
  charged). Played on their own after the batch, as the early stops are.
  With stand-in-hold-plays it plays on meanwhile, as mpv's audio does while
  its position stands still for up to a block: with 0.2,0.5 its position
  then catches up, and with 0.5,0.6 it plays out the rest of the file
  that way (never seen past half of it). Both must pass.
  With stand-in-hold-quiet=SECONDS it then answers nothing for that long,
  still standing still, before it says the file ended.
- stand-in-duration=SECONDS: the clip's length (1 s unless given). On a
  clip as long as the sound samples (SOUND_SECONDS, 3 s), these must fail:
  stand-in-hold=0.5,3; stand-in-hold=0.2,1.5 with stand-in-hold-quiet=0.3
  (on a 1 s clip both passed: the 0.35 s the position may trail by, and
  what mpv plays out at the end, were a third of it); and
  stand-in-hold=0.6,0 with stand-in-hold-quiet=2 (shows 0.6 s, then answers
  nothing for 2 s, under the stall budget and the 2.4 s left: mpv plays out
  no more than about a block so, play_clips.PLAYOUT_MAX). Playing it all,
  playing out its last 1.05 s answering nothing, or with its position 0.8 s
  behind, must pass.
- stand-in-codec=NAME: mpv's name for the sound decoder (flac unless
  given).
- stand-in-length=SECONDS: what it says the file's length is (mpv's
  "duration"; the clip's length unless given), and stand-in-no-length:
  none, as mpv says for a raw H.264 stream. The clip list's length of a
  file is what the bar is a share of, so a list that gives less than the
  file holds passes it on less (see play_clips.LENGTH_SLACK). A 3 s file
  listed at 1.5 s must fail, by name, both played whole and stopped at
  1.4 s (past 75% of what the list says: without the check it passed);
  so must a 2 s video listed at 1 s, and a file listed at 1.5 s whose
  player says 1.5 s at first, then 3 s right before it says the file
  ended and quits (stand-in-length-at-end=3: in the write that answers a
  request, so read only once the app has closed the connection). One whose player says 0.2 s more
  than the list (real files said up to 0.12 s more), or no length at all,
  must pass. A clip marked "whole_length" (a TS file joined from pieces
  whose clock starts again) must fail, by name, played whole, if its player
  says half its length, or none; with all of it, or 0.2 s less, it passes.
- A clip whose blocks are long (its "block" in the manifest, as the TTA,
  WavPack and 8 kHz WAV samples have, generate_clips.py) is allowed more
  (play_clips.block_limits). As one with TTA's 1.04 s frames, a 3 s clip
  whose position stands still 1.2 s at 1 s while it plays, then plays out
  its last 0.8 s answering nothing, must pass; as a FLAC clip it must fail.
  So must a player that plays a 3 s file and says it ended 1.05 s before
  its end, playing that out answering nothing, and one whose position
  stands still at 3.5 s of a 6 s TTA clip while it plays to 4.75 s, then
  plays out the last 1.25 s so (TTA's block and 0.2 s: with the 0.5 s that
  other files may play out, it failed). On clips as long as those
  samples (6 s for TTA, 4 s for the others), a player seen up to 0.06 s
  short of where such a player first passes (24-26% of the clip), that
  stands still about as long as its block allows while it answers, then
  answers nothing for about as long as it may play out, and says the file
  ended, must fail, as must one as on a 3 s clip with short blocks (on 3 s
  clips before, a TTA player seen only up to 0.05 s passed so, and a FLAC
  one from 0.25 s). check_limits pins where that is from both sides.
- stand-in-lag=SECONDS: reports a position that lags what played by that
  much, as mpv's does on audio by up to one block (1 s on TTA, 0.5 s on
  WavPack). With stand-in-lag=0.5 and stand-in-stall=2, a file that is
  slow to answer once and never seen past half its length. Must pass: it
  played to its end, and one short stall is no reason to doubt it.
- stand-in-no-pos=COUNT: the first COUNT requests for the position are
  answered "property unavailable", as mpv's are before a file has loaded.
  Stalls before the first position is seen add nothing to the playing time
  (it starts in the round of requests that first sees one), so they don't
  count against the stall budget; from that round on, and with no position
  ever seen, they do:
  - with stand-in-stall=3 and stand-in-lag=0.5: a file slow to open (3 s
    before any position), then played whole, never seen past half its
    length. Must pass.
  - with stand-in-stall=3 and stand-in-stop=0.05: slow to open, then stops
    0.05 s into the file. Must fail: the stall before is no playing time.
    The file stays at 0 s until it shows its first position. (It started
    at the request after the stall, and on a busy machine it reached its
    end before the next round asked for the position: with none seen, the
    case failed for the stall instead, 2 runs in 120 at 12 self-tests at
    once.) Its twin adds stand-in-answer-delay=0.1, a round of answers
    longer than the 0.05 s it plays, and must fail the same way.
  - with stand-in-stall=3,0,0,3 and stand-in-stop=0.05: slow to open, then
    stuck 3 s on the request that first sees a position (the fourth: the
    first round asks for the position, then the sound decoder twice), then
    stops 0.05 s in. Must fail: that round is in the playing time.
  - with stand-in-no-pos=999 and stand-in-stall=3: never shows a position,
    and plays the whole file after a 3 s stall. Must fail: with no position
    seen, the playing time runs from the app's start and every stall counts.
- stand-in-picture=SECONDS: like mpv with a song whose album cover is
  inside the file, the position is 0 for that long while nothing plays (it
  shows the picture), then a playback-restart event says that the sound
  has started, and it plays. With 0.4 s, a player that then plays the
  whole file must pass; one that then stops 0.4 s in (stand-in-stop=0.4)
  must fail: the playing time starts at that event. (From the first
  position, the 0.4 s of picture counted as playing, and it passed;
  mpv's real cover songs on a busy machine showed the picture up to
  0.23 s, and an early stop passed with it.) Played on its own after the
  batch, as the plain 0.4 s stop is.
  The stand-in sends the event as the sound starts, as mpv does; it waits
  in the socket until the watch reads it, inside a request. With
  the watch itself held up 0.5 s right after the first position (a busy
  machine; the test holds it), the event is read that late, while the
  sound has played since. With 0.05 s of picture (a song without a cover,
  whose sound starts at once) or 0.2 s, and stand-in-hold=0.5,0.6 with
  stand-in-hold-plays (never seen past 0.5 s of the file, so judged by its
  playing time, as TTA and FLAC files were), a player that plays the whole
  file must pass. (Timed by when the event was read, the sound played
  meanwhile didn't count, and both failed "ended too soon".) With 0.4 s
  of picture and stand-in-stop=0.4, held the same way, it must fail: the
  file ends within the hold, so nothing shows that the hold was playing.
  (Timed by the earliest the event can have come, the hold counted as
  playing, and it passed every time.) Held on every play, it is played
  START_REPLAYS times more, and fails each. With 0.05 s of picture,
  stand-in-drain=0.75, stand-in-drain-unread and stand-in-drain-answer,
  and the watch held on the first play only, the sound starts within the
  hold and the stand-in plays out the file answering nothing after it, as
  mpv does with a short WavPack or 8-bit WAV file: no position shows the
  hold playing, so it fails at first; played again, without the hold, it
  must pass, on its second play.
- stand-in-drain-unread with stand-in-drain=0.75 and stand-in-drain-answer,
  and the watch held up the same way: the stand-in plays out the file
  answering nothing as soon as only 0.75 s is left, whether or not its
  sound decoder was asked for, as mpv does with a short file it has
  queued whole (WavPack, 8-bit 8 kHz and A-law WAV). The held watch asks
  for the decoder only after that. Must pass: the player said that its
  decoder runs (property-change events of the properties the watch
  observes). (Asked for only, it failed "no audio was decoded".) With
  stand-in-no-observe, a player that never says so, it must fail that way,
  on its first play: a hold doesn't explain that.
- stand-in-quit=SECONDS: after it says the file ended, it goes on for that
  long answering every request at once, with no file loaded ("property
  unavailable"), then quits: as mpv does, idle, while the app saves its
  settings to a disk busy with other writes, before it closes its player.
  With stand-in-stop=0.4 and 0.8 s: must fail. The playing time ends at
  the player's first answer after it said the file ended (counted to the
  quit, it came to 1.2 s and passed, as a real player planted to stop
  0.4 s into a song did with each sync to disk made 0.3 s slow, on 49 of 54
  songs). Played on its own after the batch, as the plain 0.4 s stop is.
  With 1.2 s after the whole file: must pass.
- stand-in-end-drain=SECONDS: mpv's own order at the end of a file whose
  last sound is still queued: once that much of the file is left, it says
  the file ended, plays the rest out answering nothing, then answers that
  the file is gone (stand-in-drain above answers first and says the file
  ended last). With 0.75 s: must pass; also with stand-in-quit=1.2 (the
  quit is no playing time, and no tail: going on 1.95 s after its last
  position, with 0.76 s of the file left, it failed while the quit
  counted); and with stand-in-quit=3 and stand-in-quit-answer-delay=1,
  each answer in the quit 1 s late: once the file has ended, a slow
  answer holds up no playing, so it doesn't count against the stall
  budget.
- stand-in-early-eof=AT: says once, at AT, that the file ended, then plays
  on to the end. With 0.2 s: must pass, as the positions after it show
  that it played on.
- stand-in-short=OPEN,SECONDS: like mpv with a short song that it queues
  whole as it opens (WavPack, 8-bit 8 kHz and A-law WAV played 0.4 s): it
  shows no position, and OPEN s after the watch connected it says that
  playback has started and that the file ended, in one go, plays SECONDS
  out answering nothing, then answers with no file, and quits. With 0.5,1:
  must pass. With 0.5,0.4: must fail, as the playing time starts at that
  event, not at the app's start (from there, it passed, as real songs
  planted to stop at 0.4 s did, 2 to 3 in 54). Played on its own after
  the batch, as the other early stops are. With the watch held up across
  all of it on the first play (1.3 s, from its first request 0.4 s after
  it connected; HeldOpenWatch), it reads the event only once the app has
  closed the connection: with 0.5,1 that play fails, since nothing shows
  when within the hold the sound played, and the next passes; with
  0.5,0.4 and a 1 s hold, both fail (timed from the earliest the event
  can have come, the hold counted, and it passed).

- stand-in-pictures=RATE: a video, like the DVD clip (VTS_01_1.VOB): its
  position moves on in steps of 1/RATE s, as mpv's does with each picture
  shown, and it sends each new one of itself once observed
  (observe_property), as mpv does. With 15, a watch held up 0.8 s right
  after the first position past 0.3 s (as on a busy machine; the case's
  watch is a subclass of MpvIpc) reads nothing more before the end: the
  file is past the 75% bar only from 0.8 s to its end at 1 s. Must pass
  that check: mpv's own positions show it played that far (read only by
  request, it failed "played only", as the DVD clip did once on CI). With
  stand-in-stop=0.7 too, it stops after its picture at 0.67 s and says it
  ended. Must fail, held up or not: no position past the bar ever came.
  (The stand-in draws no picture, so both fail "no frame captured" as
  well; only how far they played is checked.)

- stand-in-peak=DB: the peak of the sound so far, as the format check's
  level filter measures it (mpv's af-metadata/vplevel, play_clips.py
  LEVEL_FILTER); by default -18.06 dB, the test tone's. With -inf (digital
  silence) or -65 (below the -60 dB that can be heard) the file plays
  whole and must fail, saying its sound is silent; with "none", a player
  with no such measure (af-metadata/vplevel unavailable, never said), it
  must fail, saying the level was never measured. With
  stand-in-peak-from=SECONDS, the peak is -inf until the file has played
  that far, and then the peak given: a song that starts quiet. The level
  mpv says of itself is the first one only (mpv 0.37 says it once), so the
  watch must read it again until it is loud: with 0.5 s of a 1 s file it
  must pass. The stand-in answers each request for it at once, apart from
  every stall and delay above, which count the other requests.
- stand-in-muted, stand-in-volume=V: the app's player says it is muted, or
  at volume V (its observed mute and volume). Muted, or at volume 0, it
  must fail, saying its sound is silent: the app's volume acts after the
  measure. At volume 50 it must pass.
- A clip that is a "silent" control (generate_clips.py
  control_silent_sound) passes as a control only when it fails for its
  silence: with stand-in-peak=-inf it does; heard, or never measured, it
  doesn't.

With none, it plays the file and must pass.

Usage: play_clips_test.py     (exit 0 when every case holds)
"""

import concurrent.futures
import contextlib
import json
import os
import re
import shutil
import stat
import struct
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import play_clips  # noqa: E402
import generate_clips  # noqa: E402
from generate_clips import SOUND_SECONDS  # noqa: E402

FAILURES = []
# How long the watch is held up in the held-watch cases (see main).
WATCH_HOLD = 0.5
# How many cases of the batch (see main) play at once, each with its own
# stand-in and its own watch in a thread of this process. The cases time
# the watch against the stand-in's clock, so what they test is how late
# the watch is. With all 89 at once (89 watch threads sharing this
# process's one interpreter lock, and 89 stand-ins starting together), the
# batch held its own watches up far more than any machine's load holds
# up the format check, which watches one clip per process: on 2 cores in
# a whole ctest run, as on CI, the self-test failed on every run (5 of 5
# on 17 December 2026), a different case each time, and with 3 self-tests
# and 2 CPU hogs on 2 cores on 9 runs of 9 (19 different cases). With 16
# at a time, 0 of 6 failed so, and the whole ctest runs passed it; the
# batch takes about 10 s longer (60-65 s alone on 2 cores, against 55).
BATCH_WATCHES = 16

STAND_IN = r'''
import json, socket, sys, time

opts = {}
args = sys.argv[1:]
for i, a in enumerate(args):
    if a == "--mpv-option" and i + 1 < len(args):
        k, _, v = args[i + 1].partition("=")
        opts[k] = v
# The gapless-audio it was played with (mpv's default is weak), for the case
# that checks songs don't get the videos' gapless-audio=no.
print("stand-in gapless-audio=" + opts.get("gapless-audio", "weak"), flush=True)
DURATION = float(opts.get("stand-in-duration", 1.0))   # the clip's length
# What mpv says the file's length is (its "duration"): the clip's length,
# or stand-in-length=SECONDS; with stand-in-no-length, none, as mpv says
# for a raw H.264 stream.
LENGTH = None if "stand-in-no-length" in opts else float(opts.get("stand-in-length", DURATION))
# stand-in-length-at-end=SECONDS: at the end of the file, it answers the
# next request and, in the same write, says that length (a change of the
# observed "duration") and that the file ended, then quits: the watch takes
# its answer, and finds the rest only once the app has closed the
# connection (take_rest).
LENGTH_AT_END = opts.get("stand-in-length-at-end")
CODEC = opts.get("stand-in-codec", "flac")   # mpv's name for its sound decoder
# The sound's peak so far (stand-in-peak, stand-in-peak-from) and the app's
# volume and mute (stand-in-volume, stand-in-muted): None, never said.
PEAK = opts.get("stand-in-peak", "-18.06")
PEAK_FROM = float(opts.get("stand-in-peak-from", 0))
LEVEL = "af-metadata/vplevel"
# The block of sound decoded last (play_clips.py LATE_FILTER): the peak
# given, with steps between its samples, until stand-in-late-quiet=SECONDS
# of the file has played, then silence (-inf, or stand-in-late-peak=DB),
# up to its end or, with stand-in-late-quiet=FROM,TO, until TO (a pause);
# or with stand-in-late-flat=SECONDS one flat level at full scale (no step
# between two samples); with stand-in-late-none, never measured. Each
# answer also says how many samples of each channel were decoded so far
# (play_clips.LATE_COUNT_KEY, at 44.1 kHz, in blocks of
# play_clips.LATE_BLOCK), and the block it measures is the one that ends
# there: by default where the file has played to, with
# stand-in-lead=SECONDS that far ahead of it (a decoder that runs ahead, as
# mpv's does by 0.1-0.23 s), with stand-in-track-ends=SECONDS no further
# than there (a sound track that ends before the picture: the count stands
# while the position runs on), with stand-in-sound-starts=SECONDS counted
# from there (a sound track that starts after the picture: nothing is
# decoded before it), and with stand-in-no-count as a player that doesn't
# say it (the position alone is then judged, play_clips.END_LEAD).
LATE = "af-metadata/vplate"
LATE_BLOCK = @LATE_BLOCK@
LATE_COUNT_KEY = "@LATE_COUNT_KEY@"
LEAD = float(opts.get("stand-in-lead", 0))
TRACK_ENDS = float(opts.get("stand-in-track-ends", DURATION))
SOUND_STARTS = float(opts.get("stand-in-sound-starts", 0))
# Where its sound output is (mpv's "audio-pts", observed on videos): with
# each position it sends, the position, while the sound plays, from
# SOUND_STARTS; before that, and once the sound has ended, none. As mpv
# 0.41 does by default (gapless-audio=weak), it says none from when the last
# sound has been decoded (LEAD before the end of the sound track) while
# that still plays out; with gapless-audio=no (play_clips.VIDEO_OPTIONS),
# only once it has played out (see play_clips.TRACK_TO_END).
SOUND_OUT_TO = TRACK_ENDS if opts.get("gapless-audio") == "no" else TRACK_ENDS - LEAD
LATE_QUIET = [float(t) for t in opts["stand-in-late-quiet"].split(",")] if "stand-in-late-quiet" in opts else None
LATE_PEAK = opts.get("stand-in-late-peak", "-inf")
LATE_FLAT = float(opts["stand-in-late-flat"]) if "stand-in-late-flat" in opts else None
VOLUME = float(opts["stand-in-volume"]) if "stand-in-volume" in opts else None
MUTE = True if "stand-in-muted" in opts else None
server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
server.bind(opts["input-ipc-server"])
server.listen(1)
conn, _ = server.accept()
conn.settimeout(0.01)
buf = b""
started = None          # playback starts at the first request (mpv: once loaded)
# One stall (answering nothing) on each of the first requests.
stalls = [float(t) for t in opts.get("stand-in-stall", "").split(",") if t]
LAG = float(opts.get("stand-in-lag", 0))
# stand-in-picture=SECONDS: like mpv with a song's cover picture, the
# position is 0 for that long while nothing plays (the picture shows), then
# a playback-restart event says the sound has started.
PICTURE = float(opts.get("stand-in-picture", 0))
restart_sent = False
no_pos = int(opts.get("stand-in-no-pos", 0))   # position requests answered "unavailable"
answer_first = int(opts.get("stand-in-stall-after", 0))   # requests answered before them
# Each of those answered requests (with no stand-in-stall-after, every one)
# takes this much longer, as on a busy machine (the deterministic twin of a
# slow round trip).
answer_delay = float(opts.get("stand-in-answer-delay", 0))
decoder_read = False    # its sound decoder was asked for, and answered
# With stand-in-no-pos and stand-in-stop, the file stays at 0 s until its
# first position is shown, so it can't reach its end before that.
opening = "stand-in-no-pos" in opts and "stand-in-stop" in opts
paused_at = None
paused_for = 0.0
# The clock stands still until the stall after the answered requests: the
# file is still opening (position 0), so the stand-in can't reach its end,
# however slow the round trips, before it gets to that stall.
held_at = None
end = min(DURATION, float(opts.get("stand-in-stop", DURATION)))
stall_no = 0            # stalls so far (stand-in-stall-plays-at)
# stand-in-stall-from=SECONDS: the stalls wait for the file to reach that
# far: it stands still there until the next request, which takes the first
# stall. Keyed to how many requests came before, the stall came that much
# later into the file on a busy machine (its watch's rounds slow, the file
# playing on in real time), and a stall meant to come at 0.2 s of a 1 s
# file came at 0.8-0.98 s, where it is mpv playing out the end, and passed.
STALL_FROM = float(opts["stand-in-stall-from"]) if "stand-in-stall-from" in opts else None
stall_armed = STALL_FROM is None   # the file has reached STALL_FROM
# stand-in-drain-seen, with stand-in-drain or stand-in-end-drain: the play
# out waits for a position at its start to be shown: the file stands still
# there until it answers a request for the position, and plays out from
# the next request on. Without it, on a busy machine, the watch's next
# round came after the file was past that point, and the last position it
# saw was from its round before, up to the whole play out earlier: a good
# player then looked as if it had stood still, and failed (0.00 s seen of
# a 1 s file, then 1.16 s of play out).
drain_seen = "stand-in-drain-seen" not in opts   # its start was shown
# With stand-in-stall-plays-at, the file plays only in that stall until a
# position after it is shown: from the first answer on, it stands still
# between requests (and in the other stalls), and after that stall it
# stands still until a position is read, then plays on. Between rounds the
# watch sleeps 30 ms, more on a busy machine: played on meanwhile, the
# 0.05 s it had left past the stall ran out first, and the file ended
# before any position after the stall was shown (once in two full ctest
# -j16 runs on 4 cores; at once with a 50 ms sleep).
plays_at = opts.get("stand-in-stall-plays-at")
plays_held = plays_at is not None   # until that stall is played and a position after it shown
# stand-in-hold=AT,SECONDS: once the file reaches AT, its position stands
# still there for SECONDS while every request is answered at once.
hold = [float(t) for t in opts["stand-in-hold"].split(",")] if "stand-in-hold" in opts else None
hold_from = None        # when the position first stood still at hold[0]
# stand-in-pictures=RATE: a video whose position moves on a picture at a time.
PICTURES = float(opts.get("stand-in-pictures", 0))
observed = {}          # each property the client observes, and its id
# stand-in-quit=SECONDS: after it says the file ended, it answers every
# request at once for that long, with no file loaded, then quits.
QUIT = float(opts.get("stand-in-quit", 0))
gone_until = None       # once the file has ended: when it quits
# stand-in-quit-answer-delay=SECONDS: meanwhile each answer comes that late.
QUIT_DELAY = float(opts.get("stand-in-quit-answer-delay", 0))
# stand-in-early-eof=AT: says once, at AT, that the file ended, and plays on.
early_eof = float(opts["stand-in-early-eof"]) if "stand-in-early-eof" in opts else None
# stand-in-short=OPEN,SECONDS: shows no position; after OPEN it says that
# playback has started and that the file ended, plays SECONDS answering
# nothing, then answers with no file, and quits.
SHORT = [float(t) for t in opts["stand-in-short"].split(",")] if "stand-in-short" in opts else None
short_from = time.monotonic()
pushed = None           # the last time-pos sent of itself
pushed_out = None       # and the last audio-pts
# stand-in-counts: once the block decoded last (LATE) is observed, it says
# each new count of samples decoded of itself, as mpv does at every step
# of playback (play_clips.SOUND_COUNTS): the count late_level() gives, in
# steps of 4 blocks (46 ms; mpv said 25 counts in the 1.41 s of a cut
# MP3's sound), and to the block at the end of the file, so a position
# that stands still (stand-in-hold) holds the count with it, as a song cut
# off there does; and before it plays out the end of the file answering
# nothing (stand-in-drain, stand-in-end-drain), the count at the end of
# what it plays, as mpv has decoded that by then. (Said at every block,
# with the position at every turn, they filled the socket while the watch
# was held up 0.5 s, and the stand-in, whose send gives up after 10 ms,
# took the watch to be gone; mpv's events wait, a property's latest value
# only.) With
# stand-in-counts=stop:AT it says none once the file has played to AT (a
# player that stopped saying it); with stand-in-counts=fall:AT the count
# starts again from 0 at AT (a filter chain started anew, as for a file
# joined from pieces); with stand-in-counts=once:AT, and stand-in-short, it
# says one count, of AT, as playback starts, and no more.
COUNTS = opts.get("stand-in-counts")
counted = None          # the last count said of itself


def say_count(upto=None):
    global counted
    if COUNTS is None or LATE not in observed or started is None or PEAK == "none" \
            or "stand-in-late-none" in opts or "stand-in-no-count" in opts:
        return
    played = position() if upto is None else upto
    if COUNTS.startswith("stop:") and played >= float(COUNTS[5:]):
        return
    since = float(COUNTS[5:]) if COUNTS.startswith("fall:") and played >= float(COUNTS[5:]) else 0.0
    to = min(played + LEAD, DURATION, TRACK_ENDS)
    step = LATE_BLOCK if upto is not None or to >= min(DURATION, TRACK_ENDS) else 4 * LATE_BLOCK
    count = int((to - since) * 44100) // step * step
    if count != counted:
        counted = count
        send(json.dumps({"event": "property-change", "id": observed[LATE], "name": LATE,
                         "data": dict(late_level() or {}, **{LATE_COUNT_KEY: f"{count:.6f}"})}).encode() + b"\n")


def level():
    if PEAK == "none":
        return None
    loud = PEAK_FROM == 0 or (started is not None and position() >= PEAK_FROM)
    return {"lavfi.astats.Overall.Peak_level": PEAK if loud else "-inf"}


def late_level():
    if PEAK == "none" or "stand-in-late-none" in opts:
        return None
    played = position() if started is not None else 0.0
    # The block decoded last: it ends at `count` samples, and starts one
    # block before (`now`, which decides what it holds).
    if played + LEAD < SOUND_STARTS:
        return None   # no sound decoded yet: no block measured
    count = int((min(played + LEAD, DURATION, TRACK_ENDS) - SOUND_STARTS) * 44100) // LATE_BLOCK * LATE_BLOCK
    now = max(0.0, (count - LATE_BLOCK) / 44100)
    said = {} if "stand-in-no-count" in opts else {LATE_COUNT_KEY: f"{count:.6f}"}
    if LATE_FLAT is not None and now >= LATE_FLAT:
        return dict(said, **{"lavfi.astats.Overall.Peak_level": "0.000000",
                             "lavfi.astats.Overall.Max_difference": "0.000000"})
    quiet = LATE_QUIET is not None and now >= LATE_QUIET[0] and (len(LATE_QUIET) == 1 or now < LATE_QUIET[1])
    if PEAK_FROM and now < PEAK_FROM:
        return dict(said, **{"lavfi.astats.Overall.Peak_level": "-inf",
                             "lavfi.astats.Overall.Max_difference": "0.000000"})
    if quiet:
        return dict(said, **{"lavfi.astats.Overall.Peak_level": LATE_PEAK,
                             "lavfi.astats.Overall.Max_difference": "0.000000" if LATE_PEAK == "-inf" else "0.000300"})
    return dict(said, **{"lavfi.astats.Overall.Peak_level": PEAK, "lavfi.astats.Overall.Max_difference": "0.050000"})


def check_hold():
    global hold_from, held_at
    if hold and started is not None and hold_from is None and position() >= hold[0]:
        hold_from = time.monotonic()
        if "stand-in-hold-plays" not in opts:
            held_at = hold_from   # stands still: plays nothing meanwhile


def position():
    now = paused_at if paused_at is not None else time.monotonic()
    if held_at is not None:
        now = min(now, held_at)
    return max(0.0, now - started - paused_for - PICTURE)


def shown():
    # The position mpv reports: on a video, the last picture shown.
    pos = position()
    return round(int(pos * PICTURES) / PICTURES, 6) if PICTURES else pos


def send(data):
    # Like mpv, the player plays on when the client has gone ("Write error
    # (Broken pipe)" in the app's log), and the app quits at the end.
    global conn
    if conn is None:
        return
    try:
        conn.sendall(data)
    except OSError:
        print("mpv error: [ipc_0] Write error (Broken pipe)", flush=True)
        conn = None


def drain_from():
    if "stand-in-end-drain" in opts:
        return DURATION - float(opts["stand-in-end-drain"])
    return DURATION - float(opts["stand-in-drain"])


def check_marks():
    # Stands still where a stall or a play out is to start (see
    # stand-in-stall-from, stand-in-drain-seen), from the moment it got there.
    global stall_armed, held_at
    if started is None or held_at is not None or paused_at is not None:
        return
    if not stall_armed and position() >= STALL_FROM:
        stall_armed = True
        held_at = time.monotonic() - (position() - STALL_FROM)
    elif not drain_seen and decoder_read and position() >= drain_from():
        held_at = time.monotonic()


while True:
    check_hold()
    check_marks()
    say_count()
    if PICTURE and not restart_sent and started is not None and paused_at is None \
            and position() > 0:
        # The sound has started: said at once, as mpv does, whether or not
        # a request is in flight (the event waits in the socket until the
        # watch reads it).
        restart_sent = True
        send(json.dumps({"event": "playback-restart"}).encode() + b"\n")
    if hold_from is not None and time.monotonic() - hold_from >= hold[1] and hold[1] >= 0:
        if "stand-in-hold-plays" not in opts:
            # Stood still all that time: says the file ended, and quits;
            # with stand-in-hold-quiet=SECONDS, after answering nothing,
            # still standing still, for that long.
            time.sleep(float(opts.get("stand-in-hold-quiet", 0)))
            send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
            print("End of the list: every file played to its end", flush=True)
            sys.exit(0)
        hold[1] = -1    # played on meanwhile: the position catches up
    if started is not None and "time-pos" in observed and position() < end and shown() != pushed:
        # As mpv does with an observed property: each new value, unasked.
        pushed = shown()
        send(json.dumps({"event": "property-change", "id": observed["time-pos"], "name": "time-pos",
                         "data": pushed}).encode() + b"\n")
        if "audio-pts" in observed:
            out = position()
            out = round(out, 6) if SOUND_STARTS <= out < SOUND_OUT_TO else None
            if out != pushed_out:
                pushed_out = out
                send(json.dumps({"event": "property-change", "id": observed["audio-pts"], "name": "audio-pts",
                                 "data": out}).encode() + b"\n")
    if gone_until is not None and time.monotonic() >= gone_until:
        sys.exit(0)
    if SHORT and time.monotonic() - short_from >= SHORT[0]:
        # Opened: like mpv with a short file that it queues whole at once,
        # it says playback has started and the file ended in one go, then
        # plays its sound out answering nothing, whether or not a request
        # is in flight.
        send(json.dumps({"event": "playback-restart"}).encode() + b"\n")
        if COUNTS is not None and COUNTS.startswith("once:") and LATE in observed:
            send(json.dumps({"event": "property-change", "id": observed[LATE], "name": LATE,
                             "data": {LATE_COUNT_KEY: f"{int(float(COUNTS[5:]) * 44100):.6f}"}}).encode() + b"\n")
        send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
        print("End of the list: every file played to its end", flush=True)
        time.sleep(SHORT[1])
        SHORT = None
        gone_until = time.monotonic() + max(QUIT, 0.05)   # answers what came meanwhile, and quits
    if early_eof is not None and started is not None and position() >= early_eof:
        early_eof = None
        send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
    if started is not None and position() >= end and gone_until is None and LENGTH_AT_END is None:
        send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
        print("End of the list: every file played to its end", flush=True)
        if not QUIT:
            sys.exit(0)
        gone_until = time.monotonic() + QUIT   # the app saves its settings first
    if b"\n" not in buf:
        data = None
        if conn is not None:
            try:
                data = conn.recv(65536)
            except socket.timeout:
                pass
            except OSError:
                data = b""
        else:
            time.sleep(0.01)
        if data == b"":
            conn = None
            if started is None:
                started = time.monotonic()
        elif data:
            buf += data
        continue
    line, buf = buf.split(b"\n", 1)
    req = json.loads(line)
    if req["command"][0] == "observe_property" and "stand-in-hang" not in opts:
        # The watch's first requests, before it asks for the position: no
        # stall, delay or start of playback of the cases below applies to
        # them. As mpv does, the property's value now, and again when it
        # changes (here it never does); with stand-in-no-observe, as a
        # player that never says so. A position, once playing, it sends
        # with each change (stand-in-pictures).
        observed[req["command"][2]] = req["command"][1]
        if "stand-in-no-observe" not in opts:
            data = {"audio-params": {"format": "floatp", "samplerate": 44100, "channel-count": 2},
                    "audio-codec-name": CODEC, "duration": LENGTH, LEVEL: level(),
                    "volume": VOLUME, "mute": MUTE}.get(req["command"][2])
            send(json.dumps({"event": "property-change", "id": req["command"][1],
                             "name": req["command"][2], "data": data}).encode() + b"\n")
        send(json.dumps({"request_id": req["request_id"], "error": "success"}).encode() + b"\n")
        continue
    if "stand-in-hang" in opts:
        time.sleep(3600)
    if gone_until is not None:
        # The file has ended: mpv, idle, answers at once, with no file.
        time.sleep(QUIT_DELAY)
        send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"
                         if req["command"][0] == "get_property" else "success"}).encode() + b"\n")
        continue
    if SHORT:
        # Still opening: no position, nothing playing.
        send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"
                         if req["command"][0] == "get_property" else "success"}).encode() + b"\n")
        continue
    check_marks()
    if "stand-in-end-drain" in opts and started is not None and decoder_read and drain_seen \
            and position() >= DURATION - float(opts["stand-in-end-drain"]):
        # mpv's own order at the end of a file whose last sound is still
        # queued: it says the file ended, plays that sound out answering
        # nothing, then answers that the file is gone.
        say_count(end)
        send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
        print("End of the list: every file played to its end", flush=True)
        time.sleep(max(0.0, end - position()))
        send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"}).encode() + b"\n")
        if not QUIT:
            sys.exit(0)
        gone_until = time.monotonic() + QUIT
        continue
    if "stand-in-drain" in opts and started is not None \
            and (decoder_read or "stand-in-drain-unread" in opts) and drain_seen \
            and position() >= DURATION - float(opts["stand-in-drain"]):
        say_count(end)
        time.sleep(max(0.0, end - position()))   # plays it out, answering nothing
        if "stand-in-drain-answer" in opts:
            # As mpv does: once its queue has played out, it answers, but
            # the file is gone, and the app quits.
            send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"}).encode() + b"\n")
        continue
    if req["command"][:2] == ["get_property", LEVEL]:
        # The sound's peak so far: answered at once, outside the stalls and
        # delays, which count the other requests (the watch asks for it
        # only while the sound is not yet loud enough).
        lv = level() if started is not None else None
        send(json.dumps(dict({"request_id": req["request_id"]},
                             **({"error": "success", "data": lv} if lv is not None
                                else {"error": "property unavailable"}))).encode() + b"\n")
        continue
    if req["command"][:2] == ["get_property", LATE]:
        # The block decoded last: answered at once too, as the level above.
        lv = late_level() if started is not None else None
        send(json.dumps(dict({"request_id": req["request_id"]},
                             **({"error": "success", "data": lv} if lv is not None
                                else {"error": "property unavailable"}))).encode() + b"\n")
        continue
    if stalls and answer_first > 0:
        answer_first -= 1
        if started is None:
            started = held_at = time.monotonic()
        time.sleep(answer_delay)
    elif stalls and stall_armed:
        if held_at is not None:
            # The file starts playing at the stall (and stands still in it).
            paused_for += time.monotonic() - held_at
            held_at = None
        # Playback stands still while the player answers nothing (mpv's
        # core is stuck), so the stall is no playing time.
        took = stalls.pop(0)
        time.sleep(took)
        plays = "stand-in-stall-plays" in opts or opts.get("stand-in-stall-plays-at") == str(stall_no)
        stall_no += 1
        if started is not None and paused_at is None and not plays:
            paused_for += took
        if took > 0 and "stand-in-stall-gone" in opts:
            # Says the file is gone (as mpv does once it has played out the
            # end of a file), or with "quiet" answers nothing, and quits.
            if opts["stand-in-stall-gone"] != "quiet":
                send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"}).encode() + b"\n")
            send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
            print("End of the list: every file played to its end", flush=True)
            sys.exit(0)
        if "stand-in-no-reply" in opts:
            # Never answers this request: plays on to its end and quits.
            if started is None:
                started = time.monotonic()
            while position() < end:
                time.sleep(0.005)
            continue
    if started is None:
        started = time.monotonic()
        if opening:
            held_at = started
    if plays_held and held_at is None:
        held_at = time.monotonic()   # stands still until the next stall or position
    if answer_delay and "stand-in-stall-after" not in opts:
        time.sleep(answer_delay)
    if "stand-in-garble" in opts:
        opts.pop("stand-in-garble")
        send(b"{not json\n")
        continue
    cmd = req["command"]
    reply = {"request_id": req["request_id"], "error": "success"}
    if cmd[0] == "get_property":
        check_hold()
        pos = hold[0] if hold_from is not None and hold[1] >= 0 else max(0.0, shown() - LAG)
        values = {"time-pos": pos, "idle-active": False, "pause": paused_at is not None,
                  "video-format": "mpeg2video", "hwdec-current": "no",
                  "audio-params": {"format": "floatp", "samplerate": 44100, "channel-count": 2},
                  "audio-codec-name": CODEC, "duration": LENGTH}
        if cmd[1] == "duration" and LENGTH is None:
            reply["error"] = "property unavailable"
        elif cmd[1] == "time-pos" and no_pos > 0:
            no_pos -= 1
            reply["error"] = "property unavailable"
        elif cmd[1] in values:
            reply["data"] = values[cmd[1]]
        else:
            reply["error"] = "property unavailable"
    elif cmd[0] == "observe_property":
        observed[cmd[2]] = cmd[1]
    elif cmd[:2] == ["set_property", "pause"]:
        if cmd[2] and paused_at is None:
            paused_at = time.monotonic()
        elif not cmd[2] and paused_at is not None:
            paused_for += time.monotonic() - paused_at
            paused_at = None
    if cmd[:2] == ["get_property", "audio-codec-name"] and "data" in reply:
        decoder_read = True
    if not drain_seen and held_at is not None and cmd[:2] == ["get_property", "time-pos"] and "data" in reply:
        drain_seen = True   # its start shown: plays on, and plays out from the next request
        paused_for += time.monotonic() - held_at
        held_at = None
    if opening and cmd[:2] == ["get_property", "time-pos"] and "data" in reply:
        opening = False   # the file plays on from the position shown
        if held_at is not None:
            paused_for += time.monotonic() - held_at
            held_at = None
    if plays_held and stall_no > int(plays_at) and cmd[:2] == ["get_property", "time-pos"] and "data" in reply:
        plays_held = False   # shown after the stall that plays: plays on from there
        paused_for += time.monotonic() - held_at
        held_at = None
    if LENGTH_AT_END is not None and started is not None and position() >= end:
        send(json.dumps(reply).encode() + b"\n"
             + json.dumps({"event": "property-change", "id": observed.get("duration"), "name": "duration",
                           "data": float(LENGTH_AT_END)}).encode() + b"\n"
             + json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
        print("End of the list: every file played to its end", flush=True)
        sys.exit(0)
    send(json.dumps(reply).encode() + b"\n")
'''


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     | " + detail.replace("\n", "\n     | "))


# The judge's limits for each sound clip the format check plays (its
# manifest entry, generate_clips.py), checked from both sides with no player
# at all, so to the hundredth of a second and the same on every run:
#
# - not too strict: the most that real sound samples showed, on 2 cores
#   beside four CPU hogs with six lanes, with this script's look up to
#   LATE_LOOK late on top, passes. By clip (None: every other sound clip),
#   not by its "block", so a block lost on the way is caught too: how far
#   mpv's position fell behind real time while it
#   played, and how long mpv played out after its last position, answering
#   nothing (#336 and its review, 16 rounds and 10; then 10 rounds each on
#   Ubuntu 24.04's mpv 0.37 and 26.04's mpv 0.41 with every sound clip at
#   3 s or more, MIDI, tracker music, AMR-WB and IAMF included);
# - not too loose: a player that stands still while it answers as long as
#   the clip's position may fall behind, then answers nothing as long as the
#   clip may play out, plus TAIL_SLACK, and says the file ended, passes only
#   if it was seen at QUARTER of the clip or more (it played the rest of
#   the 75% bar in those two waits). A sound clip short for its limits (a
#   1 s IAMF clip, 1.5 s MIDI) let such a player pass from the start;
# - and no stricter than STRICTEST: a tightening shows here, where it is
#   a choice made with the real samples' margins in view, not a slip (one
#   that ignored TTA's own play-out allowance passed every case played).
REAL_WORST = {"audio_tta": (1.07, 1.00), "audio_wavpack": (0.50, 0.58), "audio_wav_8bit_8k": (0.51, 0.52),
              "audio_wav_alaw": (0.51, 0.52), None: (0.14, 0.24)}
LATE_LOOK = 0.5
QUARTER = 0.25
STRICTEST = 0.30
# The share of a clip a format run must see played: what play_clips.py's
# --min-played defaults to, read from its own parser, so the cases below
# judge the bar a real run uses. check_bar pins it at BAR: a lowered default
# would pass every real run's sound files sooner and nothing else here
# would notice (the cases follow it), so lowering it fails here.
BAR = 0.75
PLAYED_BAR = play_clips.make_parser().get_default("min_played")


def check_bar():
    expect(f"a format run's default played share (play_clips.py --min-played) is {BAR:.0%}",
           PLAYED_BAR == BAR, f"it is {PLAYED_BAR!r}; the bar is {BAR}")
    expect(f"... and so is the least a run, or a caller of play_one, may judge by (play_clips.py PLAYED_BAR)",
           play_clips.PLAYED_BAR == BAR, f"it is {play_clips.PLAYED_BAR!r}; the bar is {BAR}")
    expect(f"... and the least a file cut short may play (play_clips.py CUT_SHORT_BAR) is {CUT_SHORT_BAR:.0%}",
           play_clips.CUT_SHORT_BAR == CUT_SHORT_BAR,
           f"it is {play_clips.CUT_SHORT_BAR!r}; the bar is {CUT_SHORT_BAR}")


# The default alone can't keep a real run at the bar: three more ways round
# it, each checked here with no player, in well under a second.
#
# 1. A caller passes its own --min-played: the CI workflow, play_lanes.py,
#    the PC's and Mac's build scripts, or a command in the docs. play_clips.py
#    refuses a lower one when it runs, but a script on the PC or the Mac runs
#    only there; so no file of the repository but play_clips.py itself (and
#    this one) may pass it at all. The parser takes no abbreviation, so
#    "--min-played" is the only spelling to look for.
CALLER_PLACES = [".github", "scripts", "tests", "docs", "packaging", "cmake",
                 "CMakeLists.txt", "README.md", "BUILDING.md", "BUILDING-ON-YOUR-COMPUTER.md", "CLAUDE.md"]


def check_callers():
    root = os.path.normpath(os.path.join(HERE, "..", ".."))
    own = {os.path.join(HERE, "play_clips.py"), os.path.abspath(__file__)}
    found, looked = [], 0
    for place in CALLER_PLACES:
        top = os.path.join(root, place)
        paths = [top] if os.path.isfile(top) else \
            [os.path.join(d, n) for d, _, names in os.walk(top) if "__pycache__" not in d for n in names]
        for path in paths:
            if os.path.abspath(path) in own:
                continue
            looked += 1
            with open(path, "rb") as f:
                if b"--min-played" in f.read():
                    found.append(os.path.relpath(path, root))
    expect(f"no caller of play_clips.py sets its own --min-played ({looked} files looked at)",
           looked > 100 and not found,
           f"set in: {', '.join(found)}; a run's bar is the default, {BAR:.0%}" if found
           else f"only {looked} files found under {root}")


# 2. play_clips.main changes the bar after reading its command line, or
#    plays a clip with another: main runs here as a real run would, on a
#    manifest of three clips, with play_clip standing in, which notes the
#    bar it is given. Each clip must get the default, unchanged; a lower
#    --min-played (or an abbreviation of it, or NaN, which compares False
#    both ways and would pass every clip) must stop the run before any
#    clip plays, and a higher one must reach the clips as it is (so the
#    refusal is no blanket one).
#    The same run reads the manifest as generate_clips.py wrote it, so a
#    lower share added on the way (after manifest_entry, or in the writer),
#    which check_clip_bars can't see, must stop it too, before any clip
#    plays: here manifests with such a clip are planted, beside ones that
#    must play (a cut-short clip at CUT_SHORT_BAR, a clip with a higher
#    share). play_one refuses such a clip too, before it starts the app.
def check_run_bar():
    work = tempfile.mkdtemp(prefix="vp-play-clips-bar-")
    clips_dir = os.path.join(work, "clips")
    os.makedirs(clips_dir)
    # Clips that generate_clips.py makes, at the lengths it makes them: the
    # run holds each clip's length to that (play_clips.check_length).
    made = {c["name"]: generate_clips.manifest_entry(c, 1) for c in generate_clips.CLIPS + generate_clips.CONTROLS}
    clips = [made["mp4_h264_aac"], made["audio_flac"]]
    controls = [dict(made["control_black_video"], control="black")]
    with open(os.path.join(clips_dir, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump({"clips": clips, "controls": controls, "skipped": []}, f)
    seen = []

    def fake_play_clip(app, clip, clips_in, out, extra_opts, timeout, min_played):
        seen.append((clip["name"], min_played))
        with open(os.path.join(out, "logs", clip["name"] + ".log"), "w", encoding="utf-8"):
            pass
        return dict(clip, passed=True, problems=[], seconds=0.0)

    def run(*extra, manifest=None):
        del seen[:]
        with open(os.path.join(clips_dir, "manifest.json"), "w", encoding="utf-8") as f:
            json.dump(manifest or {"clips": clips, "controls": controls, "skipped": []}, f)
        out = os.path.join(work, "out")
        shutil.rmtree(out, ignore_errors=True)
        argv = ["--app", os.path.join(work, "VideoPlayer"), "--clips", clips_dir, "--out", out] + list(extra)
        # Its output (and the parser's refusal) to a file: only what it did counts.
        with open(os.path.join(work, "run.log"), "w", encoding="utf-8") as log, \
                contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
            try:
                return play_clips.main(argv)
            except SystemExit as e:
                return f"stopped ({e.code})"
            except Exception as e:   # named, so the case fails by its name
                return f"crashed ({type(e).__name__}: {e})"

    saved = (play_clips.play_clip, play_clips.add_warnings, play_clips.markdown,
             os.environ.pop("GITHUB_STEP_SUMMARY", None), dict(play_clips.APP_ENV))
    play_clips.play_clip = fake_play_clip
    play_clips.add_warnings = lambda r: r.setdefault("warnings", [])
    play_clips.markdown = lambda *a: ""
    try:
        rc = run()
        want = [(c["name"], BAR) for c in clips + controls]
        expect(f"a run plays every clip, controls too, with the bar it read, {BAR:.0%}, unchanged",
               rc == 0 and seen == want, f"exit {rc}, played {seen}, expected {want}")
        lower = {flags: (run(*flags), list(seen)) for flags in
                 (("--min-played", "0.5"), ("--min-played=0.74",), ("--min-p", "0.5"), ("--min", "0.5"),
                  ("--min-played", "nan"), ("--min-played", "-inf"))}
        expect("a run with a lower --min-played, NaN, or an abbreviation of it, stops before any clip plays",
               all(rc == "stopped (2)" and not got for rc, got in lower.values()),
               "; ".join(f"{' '.join(k)}: {rc}, played {got}" for k, (rc, got) in lower.items()))
        rc = run("--min-played", "0.9")
        expect("... and a higher one reaches every clip as it is",
               rc == 0 and seen == [(n, 0.9) for n, _ in want], f"exit {rc}, played {seen}")

        def planted(i, **own):
            """The manifest with clip i (of clips + controls) given `own`."""
            every = [dict(c) for c in clips + controls]
            every[i].update(own)
            return {"clips": every[:len(clips)], "controls": every[len(clips):], "skipped": []}
        sound, control = 1, len(clips)
        low = {"a sound clip at 50%": ([], planted(sound, min_played=0.5)),
               "a sound clip at 74%": ([], planted(sound, min_played=0.74)),
               "a sound clip at NaN": ([], planted(sound, min_played=float("nan"))),
               "a sound clip at '0.9' (no number)": ([], planted(sound, min_played="0.9")),
               "a sound clip at 80% in a run at 90%": (["--min-played", "0.9"], planted(sound, min_played=0.8)),
               "a cut-short clip at 29%": ([], planted(sound, min_played=0.29, cut_short=True)),
               "a cut-short clip at NaN": ([], planted(sound, min_played=float("nan"), cut_short=True)),
               "a control at 50%": ([], planted(control, min_played=0.5)),
               "a sound clip at 50%, with --only another": (["--only", "mp4_h264_aac"], planted(sound, min_played=0.5))}
        got = {k: (run(*extra, manifest=m), list(seen)) for k, (extra, m) in low.items()}
        expect("a run whose manifest gives a clip a lower share of its own (bar one cut short, at "
               f"{CUT_SHORT_BAR:.0%} or more), or NaN, stops before any clip plays",
               all(rc == "stopped (2)" and not played for rc, played in got.values()),
               "; ".join(f"{k}: {rc}, played {played}" for k, (rc, played) in got.items()))
        fine = {"a cut-short clip at 30%": planted(sound, min_played=CUT_SHORT_BAR, cut_short=True),
                "a sound clip at 90%": planted(sound, min_played=0.9),
                "a sound clip at 75%": planted(sound, min_played=BAR)}
        got = {k: (run(manifest=m), list(seen)) for k, m in fine.items()}
        expect("... but one cut short at 30%, or a clip at the bar or higher, plays every clip with the run's bar",
               all(rc == 0 and played == want for rc, played in got.values()),
               "; ".join(f"{k}: {rc}, played {played}" for k, (rc, played) in got.items()))
        # The bar is a share of each clip's length in the manifest: a length
        # cut on the way into the list (after manifest_entry, or in the
        # writer) lowers it the same way, so it must stop the run too, before
        # any clip plays, whichever clips --only picks. So must a length
        # that is no number, and a clip that generate_clips.py doesn't make
        # (its length can't be checked).
        video = 0
        short = {"a sound clip at half its length": ([], planted(sound, duration=SOUND_SECONDS / 2)),
                 "a sound clip 0.01 s short": ([], planted(sound, duration=SOUND_SECONDS - 0.01)),
                 "a video clip at half its length": ([], planted(video, duration=1.0)),
                 "a control at half its length": ([], planted(control, duration=1.0)),
                 "a sound clip at NaN s": ([], planted(sound, duration=float("nan"))),
                 "a sound clip at infinite s": ([], planted(sound, duration=float("inf"))),
                 "a sound clip at 0 s": ([], planted(sound, duration=0)),
                 "a sound clip at '3' (no number)": ([], planted(sound, duration="3")),
                 "a sound clip with no length": ([], planted(sound, duration=None)),
                 "a clip generate_clips.py doesn't make": ([], planted(sound, name="not_made")),
                 "a sound clip at half, with --only another": (["--only", "mp4_h264_aac"],
                                                               planted(sound, duration=SOUND_SECONDS / 2))}
        got = {k: (run(*extra, manifest=m), list(seen)) for k, (extra, m) in short.items()}
        expect("a run whose manifest gives a clip less length than generate_clips.py makes it, or no number, "
               "stops before any clip plays",
               all(rc == "stopped (2)" and not played for rc, played in got.values()),
               "; ".join(f"{k}: {rc}, played {played}" for k, (rc, played) in got.items()))
        # The plant that found the hole, as generate_clips.py writes the
        # list: every sound clip it makes (all of them, --offered ones too)
        # at half its length. Each one must be caught, so each is planted
        # alone too, against check_length (main's own check, with no run).
        every = [generate_clips.manifest_entry(c, 1) for c in
                 generate_clips.CLIPS + generate_clips.offered_module().offered(generate_clips)]
        halved = [dict(e, duration=e["duration"] / 2) if e["kind"] == "audio" else e for e in every]
        rc = run(manifest={"clips": halved, "controls": controls, "skipped": []})
        expect(f"... as does one whose every sound clip of the {len(every)} generate_clips.py makes is at "
               "half its length", rc == "stopped (2)" and not seen, f"{rc}, played {len(seen)} clips")
        lengths = play_clips.made_lengths()
        missed = []
        every += [generate_clips.manifest_entry(c, 1) for c in generate_clips.CONTROLS]
        for e in every:
            try:
                play_clips.check_length(dict(e, duration=e["duration"] / 2), lengths)
                missed.append(e["name"])
            except ValueError:
                pass
        expect(f"... and each of the {len(every)} clips, controls too, at half its length alone, is caught",
               not missed and len(lengths) == len(every), f"missed {missed}; {len(lengths)} made")
        rc = run(manifest=planted(sound, duration=SOUND_SECONDS + 1))
        expect("... but a clip listed longer than it is made (a stricter bar) plays every clip",
               rc == 0 and seen == want, f"exit {rc}, played {seen}")
        # play_one, which a caller may run itself (force_end_race.py), refuses
        # such a clip before it starts the app (here none: it would fail otherwise).
        out = os.path.join(work, "out")
        refused = []
        for own in ({"min_played": 0.5}, {"min_played": float("nan")}, {"min_played": 0.2, "cut_short": True}):
            try:
                play_clips.play_one(os.path.join(work, "no-such-app"), dict(clips[sound], **own), clips_dir,
                                    out, [], 5.0, PLAYED_BAR)
            except ValueError:
                refused.append(own)
            except Exception as e:   # it went on to play
                print(f"     | {own}: {type(e).__name__}: {e}")
        expect("... and play_one refuses such a clip before it starts the app", len(refused) == 3,
               f"refused only {refused}")
        # ... and a caller's own bar, which play_one takes as the run's (main
        # checks a run's; force_end_race.py passes the default): a lower one,
        # NaN, or no number at all must be refused before the app starts. A
        # higher one, or the bar itself, goes on (to an app that isn't
        # there: no ValueError).
        def caller(bar, **own):
            try:
                play_clips.play_one(os.path.join(work, "no-such-app"), dict(clips[sound], **own), clips_dir,
                                    out, [], 5.0, bar)
            except ValueError:
                return "refused"
            except Exception:
                return "went on"
            return "went on"
        bars = {"0.5": 0.5, "0.74": 0.74, "NaN": float("nan"), "-inf": float("-inf"), "'0.9'": "0.9",
                "None": None, "True": True}
        got = {k: caller(b) for k, b in bars.items()}
        expect("... and refuses a caller's lower bar, NaN, or one that is no number, before it starts the app",
               all(v == "refused" for v in got.values()), f"{got}")
        got = {k: caller(b) for k, b in {"0.75": BAR, "0.9": 0.9, "inf": float("inf")}.items()}
        expect("... but takes the bar itself, or a higher one",
               all(v == "went on" for v in got.values()), f"{got}")
        got = {k: caller(PLAYED_BAR, duration=d) for k, d in
               {"NaN": float("nan"), "'3'": "3", "0": 0, "None": None}.items()}
        expect("... and refuses a clip whose length is no number above 0 before it starts the app",
               all(v == "refused" for v in got.values()), f"{got}")
    finally:
        (play_clips.play_clip, play_clips.add_warnings, play_clips.markdown, summary, app_env) = saved
        if summary is not None:
            os.environ["GITHUB_STEP_SUMMARY"] = summary
        play_clips.APP_ENV.clear()
        play_clips.APP_ENV.update(app_env)
        play_clips.SCREEN_GRAB = False
        shutil.rmtree(work, ignore_errors=True)


# 3. A clip in the generated list carries a lower share of its own (its
#    manifest entry's "min_played", which play_one takes over the run's).
#    Only a file cut short may: it holds less than its stated length, and
#    plays CUT_SHORT_BAR of it (truncated_mkv, truncated_mp4). Any other
#    clip's own share is at the bar or above, and a cut-short one's is at
#    CUT_SHORT_BAR or above.
CUT_SHORT_BAR = 0.3


def check_clip_bars():
    offered = generate_clips.offered_module().offered(generate_clips)
    entries = [generate_clips.manifest_entry(c, 1)
               for c in generate_clips.CLIPS + offered + generate_clips.CONTROLS]
    own = [e for e in entries if "min_played" in e]
    low = [f"{e['name']} ({e['min_played']}{', cut short' if e.get('cut_short') else ''})" for e in own
           if not e["min_played"] >= (CUT_SHORT_BAR if e.get("cut_short") else BAR)]
    cut = sorted(e["name"] for e in own if e.get("cut_short") and e["min_played"] < BAR)
    expect(f"no clip of the {len(entries)} generated plays to a lower share of its own, but one cut short, "
           f"at {CUT_SHORT_BAR:.0%} (now: {', '.join(cut) or 'none'})",
           not low, f"lower: {'; '.join(low)}")


# 4. A clip's length is lowered where generate_clips.py defines it ("dur"),
#    not where it writes the list: then the list matches what the run holds
#    it to (play_clips.made_lengths), and only the file shows it wrong. The
#    app's player tells most files' length (LENGTH_SLACK), but not those of
#    MPV_BLIND, the few it can't tell or tells far too short (measured on
#    Ubuntu 26.04 with the app, 13 December 2026: raw H.264 and HEVC
#    streams, none; raw Dirac, 0.03 s; Musepack told 1.67 of 3 s until
#    the app read its header's length, 18 December). So each
#    clip's length must be no less than its FFmpeg or sox commands make it
#    (the "duration=" of its test source, or a "-t"), but a single picture
#    (one_frame: its bar is not used); and those clips must be among the
#    ones so checked. The clips with no such command are ready-made files
#    or data written here, and the app's player tells each one's length.
MPV_BLIND = ["off_h264", "off_h265", "off_hevc", "off_264", "off_265", "drc_dirac_raw"]


def commanded_lengths(clip):
    """The lengths, in seconds, that a clip's FFmpeg or sox commands ask for."""
    found = []

    def walk(items):
        for i, a in enumerate(items):
            if isinstance(a, (list, tuple)):
                walk(a)
            elif isinstance(a, str):
                found.extend(float(m) for m in re.findall(r"(?<![a-z_])duration=([0-9.]+)", a))
                if a == "-t" and i + 1 < len(items):
                    try:
                        found.append(float(items[i + 1]))
                    except (TypeError, ValueError):
                        pass   # sox's -t names a file type
    walk(clip.get("args", []))
    walk(clip.get("steps", []))
    # A later step that copies the first one's file from a time on ("-ss"
    # before "-i {tmp}", as the MP4 trimmed by an edit list is made) makes
    # it that much shorter.
    trim = 0.0
    for step in clip.get("steps", []):
        if isinstance(step, (list, tuple)) and "-ss" in step and "{tmp}" in step:
            i = step.index("-ss")
            if i + 1 < len(step) and step.index("{tmp}") > i:
                trim += float(step[i + 1])
    return [f - trim for f in found]


def check_made_lengths():
    defs = generate_clips.CLIPS + generate_clips.offered_module().offered(generate_clips) + generate_clips.CONTROLS
    short, checked = [], set()
    for c in defs:
        asked = commanded_lengths(c)
        if not asked or c.get("one_frame"):
            continue
        checked.add(c["name"])
        listed = generate_clips.manifest_entry(c, 1)["duration"]
        if not listed >= min(asked) - 1e-9:
            short.append(f"{c['name']} (listed {listed:g} s, made {min(asked):g} s)")
    blind = [n for n in MPV_BLIND if n not in checked]
    expect(f"no clip generate_clips.py makes is listed shorter than its commands make it "
           f"({len(checked)} of {len(defs)} checked, every one whose length the app's player can't tell among them)",
           not short and not blind and len(checked) > 150,
           f"shorter: {'; '.join(short)}; not checked: {', '.join(blind)}")


# 5. The run's slack between a file's length in the list and its player's
#    (play_clips.LENGTH_SLACK), from both sides: it lets through the most
#    a real sample's player said over the list (on Ubuntu 26.04 with the
#    app, all 217: AVI with MP3, 1.123 of 1 s), and it catches the shortest
#    clip but a single picture listed at half its length.
REAL_LENGTH_OVER = 0.123


def check_length_slack():
    offered = generate_clips.offered_module().offered(generate_clips)
    entries = [generate_clips.manifest_entry(c, 1) for c in generate_clips.CLIPS + offered
               if "expect" not in c and not c.get("one_frame")]
    shortest = min(e["duration"] for e in entries)
    expect(f"the slack between a clip's listed length and its player's ({play_clips.LENGTH_SLACK} s) lets "
           f"through the most a real sample's player said over the list ({REAL_LENGTH_OVER} s), and catches "
           f"the shortest clip ({shortest:g} s) listed at half",
           REAL_LENGTH_OVER < play_clips.LENGTH_SLACK < shortest / 2,
           f"slack {play_clips.LENGTH_SLACK}, shortest clip {shortest}")


def check_limits():
    offered = generate_clips.offered_module().offered(generate_clips)
    clips = [generate_clips.manifest_entry(c, 1) for c in generate_clips.CLIPS + offered
             if c.get("kind") == "audio" and "expect" not in c]
    lag_short, tail_short, loose, strict = [], [], [], []
    for clip in clips:
        dur = clip["duration"]
        lag, playout = play_clips.block_limits(clip)
        real_lag, real_out = REAL_WORST.get(clip["name"], REAL_WORST[None])
        # The position fell behind real time by real_lag, from 1 s to the end.
        if play_clips.held_time([(1.0, 1.0), (dur + real_lag, dur)], 1.0, 1.0, lag) > 0:
            lag_short.append(f"{clip['name']} (lag {real_lag} s, allowed {lag:.3f})")
        # Played out real_out after its last position, with as much left,
        # this script's look at the end LATE_LOOK late.
        r = {"after_last_position": real_out + LATE_LOOK, "left_at_last_position": real_out,
             "playout_max": playout, "played": dur - real_out, "duration": dur}
        r2 = dict(r, left_at_last_position=dur - 1.0)   # its position read last 1 s in (a stall)
        if play_clips.tail_problem(r) or play_clips.tail_problem(r2):
            tail_short.append(f"{clip['name']} (played out {real_out} s, seen {LATE_LOOK} s late; "
                              f"allowed {min(real_out, playout) + play_clips.TAIL_SLACK:.3f}"
                              f" and {playout + play_clips.TAIL_SLACK:.3f})")
        # The stand-still-then-quiet player: from where it was seen, it
        # adds lag + playout + TAIL_SLACK of playing time; where must it be
        # seen to reach the bar? (The quiet is within tail_problem's
        # limit only while more than playout is left: true here.)
        quiet = playout + play_clips.TAIL_SLACK
        pass_from = PLAYED_BAR * dur - lag - quiet
        if play_clips.tail_problem({"after_last_position": quiet, "left_at_last_position": dur - pass_from,
                                    "playout_max": playout, "played": pass_from, "duration": dur}):
            pass_from = None   # the quiet alone fails it (then the shares below don't hold)
        share = (pass_from or 0.0) / dur
        if pass_from is not None and share < QUARTER - 1e-9:
            loose.append(f"{clip['name']} ({dur:g} s: from {share:.1%})")
        if pass_from is None or share > STRICTEST:
            strict.append(f"{clip['name']} ({dur:g} s: from {share:.1%})")
    expect(f"each of the {len(clips)} sound clips allows the most a real sample's position fell behind",
           not lag_short, "; ".join(lag_short))
    expect("... and the most a real sample played out at its end answering nothing, with this script's "
           f"look at the end {LATE_LOOK} s late",
           not tail_short, "; ".join(tail_short))
    expect(f"... and a player that stands still, then goes quiet, as long as the clip allows, passes only "
           f"if it was seen at {QUARTER:.0%} of the clip or more",
           not loose, "; ".join(loose))
    expect(f"... but it passes if it was seen at {STRICTEST:.0%}: the limits are no tighter than that",
           not strict, "; ".join(strict))


def check_channel_peaks():
    """The check of each channel of the IAMF 5.1 samples (play_clips.py,
    channel_problems): every channel at its own level passes; the front
    pair alone (as FFmpeg and mpv play such a file by themselves), a
    channel that is silent, and two swapped each fail; and the levels lie
    further apart than twice the slack, so no channel passes for another."""
    want = generate_clips.IAMF_51_PEAKS
    clip = {"channel_peaks": want}
    levels = [level for _, level in want]
    expect("each channel of a 5.1 IAMF sample at its own level passes",
           play_clips.channel_problems({"channel_peaks": [v + 0.4 for v in levels]}, clip) == [])
    front = play_clips.channel_problems({"channel_peaks": levels[:2]}, clip)
    expect("... its front pair alone fails: not every channel plays",
           len(front) == 1 and "2 sound channels reached the output, not the file's 6" in front[0], str(front))
    silent = play_clips.channel_problems({"channel_peaks": levels[:2] + [float("-inf")] + levels[3:]}, clip)
    expect("... a silent centre fails, named", len(silent) == 1 and "its FC channel peaked at -inf dB" in silent[0],
           str(silent))
    swapped = play_clips.channel_problems({"channel_peaks": levels[:4] + [levels[5], levels[4]]}, clip)
    expect("... its surrounds swapped fail, both named",
           len(swapped) == 2 and "SL" in swapped[0] and "SR" in swapped[1], str(swapped))
    expect("... and no level is within twice the slack of another",
           all(abs(a - b) > 2 * play_clips.CHANNEL_PEAK_SLACK for i, a in enumerate(levels) for b in levels[i + 1:]))
    expect("a clip that lists no channels is judged by none", play_clips.channel_problems({}, {}) == [])
    measured = play_clips.channel_peaks({"lavfi.astats.Overall.Peak_level": "-13.9",
                                         "lavfi.astats.2.Peak_level": "-17.8", "lavfi.astats.1.Peak_level": "-13.9"})
    expect("mpv's per-channel peaks are read in channel order", measured == [-13.9, -17.8], str(measured))
    expect("... and a gap in them reads as none",
           play_clips.channel_peaks({"lavfi.astats.2.Peak_level": "-17.8"}) == [])


def check_pieces():
    """The check of how much sound a decoder hands over at once (play_clips.py,
    piece_problems): FFmpeg's Amiga IFF reader handed over a 3 s sample as one
    piece, and the clock stood at 0:00 while it played; that fails, named. A
    piece within PIECE_MAX passes, and so does one within a clip's own block
    (TTA's 1.045 s frames); a clip with no measure is judged by none."""
    whole = play_clips.piece_problems({"dec_piece": 3.0}, {})
    expect("a 3 s sample handed over as one piece fails, named",
           len(whole) == 1 and "3.00 s of sound in one piece" in whole[0], str(whole))
    expect("... a piece within the most passes", play_clips.piece_problems({"dec_piece": 0.448}, {}) == [])
    expect("... and so does one within the clip's own block",
           play_clips.piece_problems({"dec_piece": 1.045}, {"block": 1.045}) == [])
    expect("... but a piece longer than the block and its slack fails",
           len(play_clips.piece_problems({"dec_piece": 1.5}, {"block": 1.045})) == 1)
    expect("a clip with no piece measured is judged by none", play_clips.piece_problems({}, {}) == [])
    expect("mpv's sample count is read from its own key",
           play_clips.piece_samples({play_clips.PIECE_KEY: "24000.000000"}) == 24000.0)
    expect("... and a level with none, or none at all, reads as none",
           play_clips.piece_samples({}) is None and play_clips.piece_samples(None) is None
           and play_clips.piece_samples({play_clips.PIECE_KEY: "nan"}) is None)
    expect("the level filter measures the pieces", play_clips.PIECE_KEY.split(".")[-1] in play_clips.LEVEL_FILTER)


def check_loud_start_peaks():
    """The xWMA samples' check (offered_clips.py, "loud_start"): each
    channel at its level passes; a player that lost the loud start (each
    channel 6 dB below) fails, each channel named as having started late;
    one that played too loud fails as before."""
    clips = [c for c in generate_clips.offered_module().offered(generate_clips) if c.get("loud_start")]
    expect("the three xWMA samples have a loud start", sorted(c["name"] for c in clips)
           == ["off_xwm", "off_xwma", "off_xwma_plain"], str([c["name"] for c in clips]))
    for c in clips:
        clip = generate_clips.manifest_entry(c, 0)
        levels = [level for _, level in clip["channel_peaks"]]
        expect(f"{c['name']} at its levels passes", play_clips.channel_problems({"channel_peaks": levels}, clip) == [])
        late = play_clips.channel_problems({"channel_peaks": [round(v - 5.6, 1) for v in levels]}, clip)
        expect("... its start lost fails, each channel named as starting late",
               len(late) == 2 and all("started late" in p and "louder than the rest" in p for p in late), str(late))
        loud = play_clips.channel_problems({"channel_peaks": [round(v + 3, 1) for v in levels]}, clip)
        expect("... too loud fails as the wrong level", len(loud) == 2 and all("wrong level" in p for p in loud),
               str(loud))
    expect("a clip with no loud start keeps its message", "started late" not in " ".join(
        play_clips.channel_problems({"channel_peaks": [-30.0]}, {"channel_peaks": [["FC", -14.6]]})))


def check_output_gain_peaks():
    """The check of the IAMF sample whose base layer asks for an output gain
    (generate_clips.py, IAMF_GAIN_PEAKS): each channel at its level passes,
    up to the clip's own slack (0.3 dB); a player that gives no gain, or
    0.4 dB too little or too much, fails, naming each channel that takes
    the gain and no other; a silent channel fails as before; and the
    levels lie further apart than twice that slack."""
    clip = next(c for c in generate_clips.CLIPS if c["name"] == "audio_iamf_gain_mp4")
    clip = generate_clips.manifest_entry(clip, 0)
    want = clip["channel_peaks"]
    gained = clip["output_gain"]["channels"]
    db = clip["output_gain"]["db"]
    expect("the gain sample is held to 0.3 dB, its gain on FL TFL TFR",
           clip["channel_peak_slack"] == 0.3 and gained == ["FL", "TFL", "TFR"] and db == 4.5, str(clip))
    levels = [level for _, level in want]
    names = [name for name, _ in want]
    measured = [round(v, 1) for v in levels]   # as play_one keeps them
    expect("each channel of the gain sample at its level passes", play_clips.channel_problems(
        {"channel_peaks": measured}, clip) == [], str(play_clips.channel_problems({"channel_peaks": measured}, clip)))
    for off in (0.25, -0.25):
        near = [round(v + off, 1) for v in levels]
        expect(f"... and {off:+g} dB in every channel passes",
               play_clips.channel_problems({"channel_peaks": near}, clip) == [])
    for label, change in (("no gain", -db), ("0.4 dB too little", -0.4), ("0.4 dB too much", 0.4)):
        got = [round(v + (change if n in gained else 0), 1) for n, v in want]
        p = play_clips.channel_problems({"channel_peaks": got}, clip)
        expect(f"... a player that gives {label} fails, each gained channel named as missing its gain",
               len(p) == 3 and all(f"its {n} channel" in x and "output gain of +4.5 dB" in x for n, x in zip(gained, p)),
               str(p))
    p = play_clips.channel_problems({"channel_peaks": [round(v + db, 1) if n == "FR" else round(v, 1)
                                                       for n, v in want]}, clip)
    expect("... one that gives the gain to FR too fails, FR named", len(p) == 1 and "its FR channel" in p[0], str(p))
    silent = play_clips.channel_problems({"channel_peaks": measured[:4] + [float("-inf")] + measured[5:]}, clip)
    expect("... a silent TFL fails as silent", len(silent) == 1 and "its TFL channel peaked at -inf dB" in silent[0]
           and "silent" in silent[0], str(silent))
    expect("... a file of silence fails in every channel",
           len(play_clips.channel_problems({"channel_peaks": [float("-inf")] * len(want)}, clip)) == len(want))
    expect("... and no level is within twice the slack of another",
           all(abs(a - b) > 2 * clip["channel_peak_slack"] for i, a in enumerate(levels) for b in levels[i + 1:]))
    expect("... and its channels are 3.1.2's, in FFmpeg's order", names == ["FL", "FR", "FC", "LFE", "TFL", "TFR"])


def check_window():
    """--window (the format check's 480x300): read as WIDTHxHEIGHT, refused
    otherwise, and written as the size the app remembers only where it
    remembers none, so a lane's own later size (the app saves it as it
    quits) and a person's settings are never overwritten."""
    expect("--window 480x300 is read as 480 by 300", play_clips.parse_window("480x300") == (480, 300))
    expect("... and no --window as none", play_clips.parse_window("") is None)
    for bad in ("480", "480x", "x300", "0x300", "480x0", "480X300", "-480x300", "480x300x24"):
        try:
            play_clips.parse_window(bad)
            refused = False
        except ValueError:
            refused = True
        expect(f"--window {bad!r} is refused", refused)
    work = tempfile.mkdtemp(prefix="vp-play-clips-window-")
    try:
        play_clips.seed_window(work, (480, 300))
        ini = os.path.join(work, "VideoPlayer", "Video Player.ini")
        text = open(ini, encoding="utf-8").read() if os.path.exists(ini) else ""
        expect("--window writes the app's remembered window size (src/sizing/WindowMemory.cpp)",
               text.startswith("[window]\n") and "\nwidth=480\n" in text and "\nheight=300\n" in text
               and "\nversion=1\n" in text, text)
        with open(ini, "w", encoding="utf-8") as f:
            f.write("[window]\nwidth=700\n")
        play_clips.seed_window(work, (480, 300))
        expect("... and leaves a size the app already remembers as it is",
               open(ini, encoding="utf-8").read() == "[window]\nwidth=700\n")
    finally:
        shutil.rmtree(work, ignore_errors=True)


def check_move_pair():
    """Where the two frames that must differ are taken (play_clips.py
    move_pair), for every video clip the format check makes, with no
    player: late enough that a copy whose second half is lost is judged
    there, and for a file cut short where it was before, so it keeps
    passing with no "not seen to move" warning (its own share to play ends
    before a late pair)."""
    every = generate_clips.CLIPS + generate_clips.offered_module().offered(generate_clips) + generate_clips.CONTROLS
    late, early, wrong = [], [], []
    for c in every:
        e = generate_clips.manifest_entry(c, 0)
        if e["kind"] != "video" or e.get("one_frame") or e.get("expect") == "refused":
            continue
        d = e["duration"]
        shot = min(0.3, d * 0.25)   # where the frame the other checks judge is taken
        bar = play_clips.clip_bar(e, PLAYED_BAR)
        base, later = play_clips.move_pair(d, bar, shot)
        if e.get("cut_short"):
            # As before the late pair: from the judged frame, MOVE_GAP on, no later than 80%.
            if base is not None or abs(later - min(shot + 0.3, d * 0.8)) > 1e-9:
                wrong.append(f"{e['name']} (cut short): {base}, {later}")
            early.append(e["name"])
        elif base is None:
            wrong.append(f"{e['name']} ({d:g} s): no late pair, {later}")
        elif not (base > shot + 0.05 and d * 0.5 < base + play_clips.LATE_GAP <= d * 0.8 + 1e-9):
            wrong.append(f"{e['name']} ({d:g} s): {base:.2f} and {base + play_clips.LATE_GAP:.2f} s")
        else:
            late.append(e["name"])
    expect(f"every video clip that isn't cut short ({len(late)}) is judged moving by a late pair, "
           "after the frame judged first, the later frame in the clip's second half and by 80% of it",
           not wrong and len(late) > 100, "; ".join(wrong) or f"only {len(late)}")
    expect(f"... and each cut-short one ({len(early)}) by the pair it had before",
           len(early) >= 4, ", ".join(early))
    base, later = play_clips.move_pair(2.0, PLAYED_BAR, 0.3)
    expect("a 2 s clip's pair is at 1.4 s and 1.55 s", base is not None and abs(base - 1.4) < 1e-9
           and later is None and abs(base + play_clips.LATE_GAP - 1.55) < 1e-9, f"{base}, {later}")
    base, later = play_clips.move_pair(2.0, 0.9, 0.3)
    expect("... and a run's higher bar moves it no later", base is not None and abs(base - 1.4) < 1e-9,
           f"{base}, {later}")
    base, later = play_clips.move_pair(1.0, PLAYED_BAR, 0.25)
    expect("a 1 s clip's pair is at 0.6 s and 0.75 s, so a freeze from 0.6 s on is caught",
           base is not None and abs(base - 0.6) < 1e-9 and later is None, f"{base}, {later}")
    base, later = play_clips.move_pair(0.5, PLAYED_BAR, 0.125)
    expect("a 0.5 s clip, too short for a late pair, gets the early one, by 80% of it",
           base is None and abs(later - 0.4) < 1e-9, f"{base}, {later}")
    # A file stored at 25 frames a second whose picture changes 5 times a
    # second repeats each picture for 0.2 s, longer than the pair's 0.15 s:
    # both its frames can be one picture (61 of 119 such copies of the 1 s
    # and 2 s samples failed as "stood still"). Then frames are taken on,
    # each new one the clip shows, until one has moved on, or until 0.3 s
    # after the pair's first, by when every clip that moves shows a new
    # picture.
    share = play_clips.MOVE_SHARE
    said = {n: play_clips.further_after(0.6, last, c) for n, (last, c) in {
        "pair the same": (0.76, 0.0), "pair nearly the same": (0.76, share / 2),
        "pair unmeasured": (0.76, None), "pair moved": (0.76, share), "pair moved a lot": (0.76, 0.08),
        "next the same": (0.8, 0.0), "next moved": (0.8, 0.03),
        "the same 0.28 s on": (0.88, 0.0), "the same 0.3 s on": (0.9, 0.0),
        "the same later still": (0.92, 0.0), "no position": (None, 0.0)}.items()}
    expect("after a late pair at 0.6 s whose frames are the same (or couldn't be compared), each new "
           "frame is taken until one has moved on, or until one 0.3 s after the pair's first; "
           "a pair that moved takes none",
           said == {"pair the same": 0.76, "pair nearly the same": 0.76, "pair unmeasured": 0.76,
                    "pair moved": None, "pair moved a lot": None, "next the same": 0.8,
                    "next moved": None, "the same 0.28 s on": 0.88, "the same 0.3 s on": None,
                    "the same later still": None, "no position": None}, repr(said))
    expect("... so frames are taken on for longer than a picture repeated 5 times a second lasts, "
           "and longer than the pair's own gap",
           play_clips.MOVE_GAP > play_clips.LATE_GAP and play_clips.MOVE_GAP > 0.2 + 0.05,
           f"{play_clips.MOVE_GAP}, {play_clips.LATE_GAP}")
    # A late frame lost to zeros decodes black (SER: brightness 0, contrast
    # 0), or to one flat colour (DV: 130 and 7): either fails. The late
    # frames of every good sample clip, in Ubuntu 26.04 Docker on 16
    # December 2026: brightness 110 or more, contrast 55 or more. (Numbers,
    # not pictures: CI's tests have no PIL.)
    said = {n: play_clips.is_blank(m, sd) for n, (m, sd) in
            {"black": (0, 0), "flat": (130, 7), "dark": (19, 60), "good": (110, 55)}.items()}
    expect("a black late frame, a flat one and a dark one are taken as lost; the good samples' are not",
           said == {"black": True, "flat": True, "dark": True, "good": False}, repr(said))


def check_late_sound():
    """Where the sound must still be heard from (play_clips.py
    late_sound_at), for every clip with sound that the format check makes,
    with no player: at LATE_SOUND of the clip, of a file cut short that
    share of its own bar, and for a clip whose sound ends by design
    ("sound_ends") early enough that its sound is still playing there."""
    every = generate_clips.CLIPS + generate_clips.offered_module().offered(generate_clips) + generate_clips.CONTROLS
    plain, wrong, ends = 0, [], {}
    for c in every:
        e = generate_clips.manifest_entry(c, 0)
        if e.get("expect") == "refused" or e.get("one_frame"):
            continue
        d = e["duration"]
        bar = play_clips.clip_bar(e, PLAYED_BAR)
        at = play_clips.late_sound_at(e, bar)
        if "sound_ends" in e:
            ends[e["name"]] = at
            if not 0 < e["sound_ends"] < d or (at is not None and at > e["sound_ends"] - 0.5):
                wrong.append(f"{e['name']}: sound ends at {e['sound_ends']} of {d:g} s, judged from {at}")
        elif at is None or abs(at - d * play_clips.LATE_SOUND * min(1.0, bar / PLAYED_BAR)) > 1e-9:
            wrong.append(f"{e['name']} ({d:g} s, bar {bar:g}): judged from {at}")
        else:
            plain += 1
    expect(f"every clip ({plain}) has its sound judged from {play_clips.LATE_SOUND:.0%} of it "
           "(of a file cut short, that share of its own bar), and one whose sound ends early by design "
           "from 0.6 s before that end, or not at all",
           not wrong and plain > 400, "; ".join(wrong) or f"only {plain}")
    expect("the MIDI clips are judged from 1.4 s of 3 (their notes end at 2 s), the IAMF sample with "
           "an output gain (a 0.5 s tone) not late at all",
           ends.get("audio_midi") is not None and abs(ends["audio_midi"] - 1.4) < 1e-9
           and all(ends.get(n) == ends["audio_midi"] for n in ("off_midi", "off_kar", "off_rmi"))
           and "audio_iamf_gain_mp4" in ends and ends["audio_iamf_gain_mp4"] is None, repr(ends))
    at = play_clips.late_sound_at({"duration": 3.0}, PLAYED_BAR)
    cut = play_clips.late_sound_at({"duration": 2.0}, 0.3)
    expect("a 3 s clip's sound is judged from 1.8 s, a 2 s one cut short (bar 30%) from 0.48 s",
           abs(at - 1.8) < 1e-9 and abs(cut - 0.48) < 1e-9, f"{at}, {cut}")
    said = {n: play_clips.late_level(v) for n, v in {
        "tone": {"lavfi.astats.Overall.Peak_level": "-18.1", "lavfi.astats.Overall.Max_difference": "0.005"},
        "zeros": {"lavfi.astats.Overall.Peak_level": "-inf", "lavfi.astats.Overall.Max_difference": "0.000000"},
        "flat": {"lavfi.astats.Overall.Peak_level": "-0.2", "lavfi.astats.Overall.Max_difference": "0.000000"},
        "none": None}.items()}
    expect("a block of the test tone reads as heard, one of zeros as silent, one flat level as flat",
           said == {"tone": (-18.1, False), "zeros": (float("-inf"), True), "flat": (-0.2, True),
                    "none": (None, False)}, repr(said))
    cases = {"one read with no level (the file ended)": {"late_unmeasured": 1},
             "no read": {},
             "three reads with no level": {"late_unmeasured": 3},
             "a heard read": {"late_reads": 1, "late_heard_at": 0.7, "late_unmeasured": 5}}
    verdicts = {}
    for name, extra in cases.items():
        r = dict({"late_at": 0.6, "duration": 1.0, "seconds": 2.0, "passed": True}, **extra)
        problems = play_clips.late_silence_problems(r)
        play_clips.add_warnings(r)
        verdicts[name] = (len(problems), [w for w in r["warnings"] if w.startswith("sound not judged late")] != [])
    expect("a clip with no late level read is said, not failed (one read that found none, as the file "
           "ended, or none at all); three reads that find none fail it as never measured; a heard read passes",
           verdicts == {"one read with no level (the file ended)": (0, True), "no read": (0, True),
                    "three reads with no level": (1, False), "a heard read": (0, False)}, repr(verdicts))


def check_sound_end():
    """Where a silent end may begin at the earliest (play_clips.py
    sound_end_at), and how one is judged (end_silence_problems), with no
    player."""
    end = play_clips.sound_end_at
    got = {"3 s": end({"duration": 3.0}, PLAYED_BAR), "60 s": end({"duration": 60.0}, PLAYED_BAR),
           "1 s": end({"duration": 1.0}, PLAYED_BAR), "0.4 s": end({"duration": 0.4}, PLAYED_BAR),
           "0.1 s": end({"duration": 0.1}, PLAYED_BAR),
           "2 s cut short (bar 30%)": end({"duration": 2.0}, 0.3),
           "MIDI (3 s, its sound ends at 2 s)": end({"duration": 3.0, "sound_ends": 2.0}, PLAYED_BAR)}
    want = {"3 s": 2.61, "60 s": 52.2, "1 s": 0.85, "0.4 s": 0.25, "0.1 s": None,
            "2 s cut short (bar 30%)": 0.65, "MIDI (3 s, its sound ends at 2 s)": 1.4}
    expect("a silent end may begin from 87% of the clip on (2.61 s of 3, 52.2 s of 60), of a "
           "short one, by the position, from 0.15 s before its end (0.85 s of 1, 0.25 s of 0.4; none for "
           "0.1 s), of a file cut short that "
           "share of its own bar, and of one whose sound ends by design from 0.6 s before that end",
           all((got[k] is None) == (want[k] is None) and (want[k] is None or abs(got[k] - want[k]) < 1e-9)
               for k in want), repr(got))
    every = generate_clips.CLIPS + generate_clips.offered_module().offered(generate_clips) + generate_clips.CONTROLS
    wrong = []
    for c in every:
        e = generate_clips.manifest_entry(c, 0)
        if e.get("expect") == "refused" or e.get("one_frame"):
            continue
        bar = play_clips.clip_bar(e, PLAYED_BAR)
        late, at = play_clips.late_sound_at(e, bar), end(e, bar)
        if late is not None and (at is None or at < late):
            wrong.append(f"{e['name']}: late from {late}, end from {at}")
    expect("for every clip judged late, its silent end is judged from no earlier than its late sound",
           not wrong, "; ".join(wrong))
    base = {"late_at": 1.8, "end_at": 2.61, "duration": 3.0, "played": 2.85, "late_heard_at": 1.85,
            "late_last_heard": 2.05, "end_loudest": float("-inf")}
    cases = {"silent from 2.1 s, 20 reads": {"end_quiet": 2.1, "end_reads": 20},
             "silent from 2.1 s, one read": {"end_quiet": 2.1, "end_reads": 1},
             "silent from 2.65 s, 8 reads": {"end_quiet": 2.65, "end_reads": 8},
             "silent from 2.61 s, 8 reads": {"end_quiet": 2.61, "end_reads": 8},
             "flat from 2.4 s": {"end_quiet": 2.4, "end_reads": 12, "end_loudest": -0.2, "end_flat": 12},
             "-65 dB from 2.4 s": {"end_quiet": 2.4, "end_reads": 12, "end_loudest": -65.0},
             "never heard late": {"late_heard_at": None, "end_quiet": 2.1, "end_reads": 20},
             "heard to the end": {}}
    verdicts = {}
    for name, extra in cases.items():
        problems = play_clips.end_silence_problems(dict(base, **extra))
        verdicts[name] = problems[0].split(";")[1].strip()[:12] if problems else None
    expect("a silent end from before 2.61 s of a 3 s clip, of two reads or more, fails, saying how "
           "(zeros, flat, too faint); one read, one from 2.61 s on, a clip never heard late (the rule "
           "before this one says why) and a clip heard to the end don't",
           verdicts == {"silent from 2.1 s, 20 reads": "20 reads) ev", "silent from 2.1 s, one read": None,
                        "silent from 2.65 s, 8 reads": None, "silent from 2.61 s, 8 reads": None,
                        "flat from 2.4 s": "12 reads) it", "-65 dB from 2.4 s": "12 reads) it",
                        "never heard late": None, "heard to the end": None}, repr(verdicts))
    # By the time of the sound (decoded_to), where the player says it: the
    # last block heard and the first quiet one after it (each ends there;
    # 512 samples at 44.1 kHz), the decoder seen behind the position by
    # dec_behind. Their position (end_quiet) is then not judged.
    dec = dict(base, end_line=2.61, dec_block=0.0116, end_reads=8)
    cases = {"heard to 2.42 s, quiet by 2.45 s": {"late_last_heard_dec": 2.42, "end_quiet_dec": 2.45,
                                                  "end_quiet": 2.3},
             "heard to 2.72 s, quiet by 2.75 s, read from 2.5 s on": {"late_last_heard_dec": 2.72,
                                                                      "end_quiet_dec": 2.75, "end_quiet": 2.5},
             "heard to 2.56 s, quiet by 2.72 s": {"late_last_heard_dec": 2.56, "end_quiet_dec": 2.72,
                                                  "end_quiet": 2.4},
             "heard to 2.47 s, quiet by 2.5 s, sound 0.2 s behind": {"late_last_heard_dec": 2.47,
                                                                    "end_quiet_dec": 2.5, "end_quiet": 2.4,
                                                                    "dec_behind": 0.2},
             "heard to 2.42 s, quiet by 2.45 s, one read": {"late_last_heard_dec": 2.42, "end_quiet_dec": 2.45,
                                                            "end_quiet": 2.3, "end_reads": 1}}
    verdicts = {name: bool(play_clips.end_silence_problems(dict(dec, **extra))) for name, extra in cases.items()}
    expect("judged by the time of the sound, a silent end that began before 2.61 s of a 3 s clip (the middle of "
           "the last heard block and the first quiet one) fails, wherever it was read; one from after it passes, "
           "also read at a position before it, and so does one the player's sound is seen behind by; one read "
           "doesn't count",
           verdicts == {"heard to 2.42 s, quiet by 2.45 s": True,
                        "heard to 2.72 s, quiet by 2.75 s, read from 2.5 s on": False,
                        "heard to 2.56 s, quiet by 2.72 s": False,
                        "heard to 2.47 s, quiet by 2.5 s, sound 0.2 s behind": False,
                        "heard to 2.42 s, quiet by 2.45 s, one read": False}, repr(verdicts))
    said = play_clips.end_silence_problems(dict(dec, late_last_heard_dec=2.42, end_quiet_dec=2.45, end_quiet=2.3))
    expect("... saying where in the sound it went silent",
           len(said) == 1 and "silent from about 2.42 s of its sound" in said[0], repr(said))
    late = {"quiet block from 2.63 s": play_clips.past_end_line({"end_line": 2.61, "dec_block": 0.0116}, 2.64),
            "quiet block from 2.5 s": play_clips.past_end_line({"end_line": 2.61, "dec_block": 0.0116}, 2.51),
            "quiet block from 2.5 s, sound 0.15 s behind":
                play_clips.past_end_line({"end_line": 2.61, "dec_block": 0.0116, "dec_behind": 0.15}, 2.51),
            "no time of the sound": play_clips.past_end_line({"end_line": 2.61}, None)}
    expect("a quiet block read late that began where a quiet ending may begin (2.61 s of 3) is set apart from "
           "the late sound's reads; one from before it, or with no time of the sound, isn't",
           late == {"quiet block from 2.63 s": True, "quiet block from 2.5 s": False,
                    "quiet block from 2.5 s, sound 0.15 s behind": True, "no time of the sound": False}, repr(late))
    # The sound track's end (track_end_problems): how far the sound went
    # (the samples decoded, moved on by dec_behind, or where the sound
    # output said it was, audio_pts_top: the further), against how far
    # the position ran (the last read of the count, dec_read_at, and the
    # furthest position seen, played).
    track = {"end_line": 2.61, "duration": 3.0, "played": 2.9}
    cases = {"ends at 2.25 s, read to 2.88 s": {"dec_last": 2.25, "dec_read_at": 2.88},
             "ends at 2.25 s, last read at 2.3 s": {"dec_last": 2.25, "dec_read_at": 2.3},
             "ends at 2.25 s, last read at 2.22 s": {"dec_last": 2.25, "dec_read_at": 2.22},
             "ends at 2.25 s, last read at 2.15 s": {"dec_last": 2.25, "dec_read_at": 2.15},
             "ends at 2.25 s, played to 2.5 s": {"dec_last": 2.25, "dec_read_at": 2.4, "played": 2.5},
             "ends at 2.9 s": {"dec_last": 2.9, "dec_read_at": 2.88},
             "2.25 s decoded, sound 0.5 s behind": {"dec_last": 2.25, "dec_behind": 0.5, "dec_read_at": 2.88},
             "2.25 s decoded, its output at 2.85 s (a gap in the sound)": {"dec_last": 2.25,
                                                                          "audio_pts_top": 2.85,
                                                                          "dec_read_at": 2.88},
             "no count": {"audio_pts_top": 2.2}}
    verdicts = {name: bool(play_clips.track_end_problems(dict(track, **extra))) for name, extra in cases.items()}
    expect("a sound track that ends at 2.25 s of a 3 s clip fails once the position runs to it (or to within "
           "0.05 s of it, where the decoder would run ahead) and past 2.61 s; not while the count was last read "
           "0.1 s before it ends, nor while the clip played only to 2.5 s; one "
           "that ends at 2.9 s passes, and so do one whose sound starts 0.5 s late, one whose sound output went "
           "on past a gap that the count skipped, and one whose player doesn't say the count",
           verdicts == {"ends at 2.25 s, read to 2.88 s": True, "ends at 2.25 s, last read at 2.3 s": True,
                        "ends at 2.25 s, last read at 2.22 s": True, "ends at 2.25 s, last read at 2.15 s": False,
                        "ends at 2.25 s, played to 2.5 s": False,
                        "ends at 2.9 s": False, "2.25 s decoded, sound 0.5 s behind": False,
                        "2.25 s decoded, its output at 2.85 s (a gap in the sound)": False,
                        "no count": False}, repr(verdicts))
    said = play_clips.track_end_problems(dict(track, dec_last=2.25, dec_read_at=2.88))
    expect("... saying where its sound track ended",
           len(said) == 1 and said[0].startswith("its sound stopped before the end: its sound track ended at about "
                                                 "2.25 s of the 3 s clip"), repr(said))
    flat = play_clips.end_silence_problems(dict(base, end_quiet=2.4, end_reads=12, end_loudest=-0.2, end_flat=12))
    faint = play_clips.end_silence_problems(dict(base, end_quiet=2.4, end_reads=12, end_loudest=-65.0))
    expect("... a flat one as flat, a faint one by its level",
           len(flat) == 1 and len(faint) == 1 and "stood flat" in flat[0] and "-65.0 dB, below" in faint[0]
           and flat[0].startswith("its sound stopped before the end: "), f"{flat}; {faint}")
    c = next(c for c in generate_clips.CONTROLS if c.get("expect") == "silent_end")
    e = generate_clips.manifest_entry(c, 0)
    bar = play_clips.clip_bar(e, PLAYED_BAR)
    stop = generate_clips.SILENT_END_AT
    late, at = play_clips.late_sound_at(e, bar), play_clips.sound_end_at(e, bar)
    expect(f"the silent-end control's tone stops at {stop:g} s of {e['duration']:g}: well after its late "
           f"sound is judged ({late:g} s), so that rule hears it, and well before its end is ({at:g} s)",
           late + 0.2 <= stop <= at - 0.3 and str(stop) in " ".join(c["args"]), f"{late}, {stop}, {at}")


def check_pair_shot_after_end():
    """A frame of the late pair whose screenshot fails once the file has
    ended (play_clips.py pair_shot_problem, file_ended): unchecked, not a
    failure; while the file plays, a failure. With no player."""
    shot = play_clips.pair_shot_problem
    failed = {"error": "error running command"}
    got = {"second, ended": shot("second", failed, True), "second, playing": shot("second", failed, False),
           "late, ended": shot("late", failed, True), "further, playing": shot("further", failed, False),
           "second, success": shot("second", {"error": "success"}, False)}
    want = {"second, ended": None, "second, playing": "second screenshot failed: error running command",
            "late, ended": None, "further, playing": "further screenshot failed: error running command",
            "second, success": None}
    expect("a late pair's screenshot that fails after the file ended is no problem (the pair is unchecked); "
           "one that fails while it plays is", got == want, repr(got))

    class Ipc:
        def __init__(self, eof_read=False, closed=False, idle=None):
            self.eof_read, self.closed, self.idle, self.asked = eof_read, closed, idle, []

        def get(self, name):
            self.asked.append(name)
            return self.idle if name == "idle-active" else None
    ended = play_clips.file_ended
    got = {"end-file read": ended(Ipc(eof_read=True)), "app gone": ended(Ipc(closed=True)),
           "idle": ended(Ipc(idle=True)), "playing": ended(Ipc(idle=False)),
           "no answer": ended(Ipc(idle=None))}
    want = {"end-file read": True, "app gone": True, "idle": True, "playing": False, "no answer": False}
    expect("the file counts as ended once mpv said end-file, the app is gone, or nothing is loaded",
           got == want, repr(got))


def check_sound_start():
    """By when the sound must have begun (play_clips.py sound_start_by), and
    how a late start is judged (start_silence_problems), with no player."""
    by = play_clips.sound_start_by
    got = {"3 s": by({"duration": 3.0}, PLAYED_BAR), "1 s": by({"duration": 1.0}, PLAYED_BAR),
           "60 s": by({"duration": 60.0}, PLAYED_BAR), "0.4 s": by({"duration": 0.4}, PLAYED_BAR),
           "2 s cut short (bar 30%)": by({"duration": 2.0}, 0.3),
           "3 s, its sound starts at 1 s": by({"duration": 3.0, "sound_starts": 1.0}, PLAYED_BAR),
           "1 s, its sound starts at 0.8 s": by({"duration": 1.0, "sound_starts": 0.8}, PLAYED_BAR)}
    want = {"3 s": 0.5, "1 s": 0.3, "60 s": 0.5, "0.4 s": 0.12, "2 s cut short (bar 30%)": 0.24,
            "3 s, its sound starts at 1 s": 1.5, "1 s, its sound starts at 0.8 s": None}
    expect("the sound must have begun by 30% of the clip, 0.5 s at most (0.3 s of 1, 0.5 s of 3 and of 60), "
           "of a file cut short by that share of its own bar, and of one whose sound starts late by design "
           "0.5 s after that start (none if that is past its end)",
           all((got[k] is None) == (want[k] is None) and (want[k] is None or abs(got[k] - want[k]) < 1e-9)
               for k in want), repr(got))
    base = {"start_at": 0.5, "duration": 3.0, "start_heard_at": 0.77, "start_loudest": float("-inf")}
    cases = {"silent to 0.73 s, 23 reads": {"start_quiet": 0.73, "start_reads": 23},
             "silent to 0.73 s, one read": {"start_quiet": 0.73, "start_reads": 1},
             "silent to 0.3 s, 8 reads": {"start_quiet": 0.3, "start_reads": 8, "start_heard_at": 0.34},
             "silent to 0.5 s, 3 reads": {"start_quiet": 0.5, "start_reads": 3},
             "flat to 0.9 s": {"start_quiet": 0.9, "start_reads": 9, "start_loudest": -0.2, "start_flat": 9},
             "-65 dB to 0.9 s": {"start_quiet": 0.9, "start_reads": 9, "start_loudest": -65.0},
             "silent to 2.9 s, never heard after": {"start_quiet": 2.9, "start_reads": 40, "start_heard_at": None},
             "heard at the first read": {"start_heard_at": 0.02},
             "not judged": {"start_at": None, "start_quiet": 0.9, "start_reads": 9}}
    verdicts = {}
    for name, extra in cases.items():
        problems = play_clips.start_silence_problems(dict(base, **extra))
        verdicts[name] = problems[0][:28] if problems else None
    late = "its sound started late: from"
    expect("silence read from 0.5 s on (the bound) before the sound is first heard, in two reads or more, "
           "fails; one read, silence only before the bound, a clip heard at its first read and one whose "
           "start isn't judged don't",
           verdicts == {"silent to 0.73 s, 23 reads": late, "silent to 0.73 s, one read": None,
                        "silent to 0.3 s, 8 reads": None, "silent to 0.5 s, 3 reads": late,
                        "flat to 0.9 s": late, "-65 dB to 0.9 s": late,
                        "silent to 2.9 s, never heard after": late, "heard at the first read": None,
                        "not judged": None}, repr(verdicts))
    flat = play_clips.start_silence_problems(dict(base, start_quiet=0.9, start_reads=9, start_loudest=-0.2,
                                                  start_flat=9))
    faint = play_clips.start_silence_problems(dict(base, start_quiet=0.9, start_reads=9, start_loudest=-65.0))
    zero = play_clips.start_silence_problems(dict(base, start_quiet=0.73, start_reads=23))
    expect("... a flat one as flat, a faint one by its level, zeros as zeros, with when it was first heard",
           "stood flat" in flat[0] and "-65.0 dB, below" in faint[0] and "every sample was zero" in zero[0]
           and "first heard at 0.77 s" in zero[0] and "heard by 0.50 s" in zero[0], f"{flat}; {faint}; {zero}")
    c = next(c for c in generate_clips.CONTROLS if c.get("expect") == "silent_start")
    e = generate_clips.manifest_entry(c, 0)
    bar = play_clips.clip_bar(e, PLAYED_BAR)
    at, start = play_clips.sound_start_by(e, bar), generate_clips.SILENT_START_AT
    late, end = play_clips.late_sound_at(e, bar), play_clips.sound_end_at(e, bar)
    wav = c["data"]()
    rate = struct.unpack("<I", wav[24:28])[0]
    frames = wav[44:]
    first = next(i for i in range(0, len(frames), 4) if frames[i:i + 4] != bytes(4)) // 4
    expect(f"the silent-start control's tone begins at {start:g} s of {e['duration']:g}: well after its "
           f"start is judged ({at:g} s), and well before its sound is judged late ({late:g} s) and at its "
           f"end ({end:g} s), so only the rule for its start fails it",
           at + 0.3 <= start <= late - 0.3 and abs(first / rate - start) < 0.001, f"{at}, {first / rate}, {late}")


def check_late_controls():
    """The two controls whose pictures are lost late (generate_clips.py,
    control_freezes_late and control_black_late) guard the late pair of
    frames (move_pair) only while their loss falls after every frame taken
    early and before the late pair: then an early pair, or the late pair
    without its black check, lets them pass, and the run fails."""
    late = {c["name"]: c for c in generate_clips.CONTROLS if c.get("expect") in ("still_late", "lost_late")}
    expect("there are two late controls, one that freezes and one that goes black",
           sorted(c["expect"] for c in late.values()) == ["lost_late", "still_late"], ", ".join(late))
    at = generate_clips.LATE_LOSS_AT
    for name, c in late.items():
        e = generate_clips.manifest_entry(c, 0)
        d = e["duration"]
        shot = min(0.3, d * 0.25)
        base, later = play_clips.move_pair(d, play_clips.clip_bar(e, PLAYED_BAR), shot)
        early_end = min(shot + play_clips.MOVE_GAP, d * play_clips.MOVE_END)
        expect(f"{name}: its picture is lost at {at:g} s, after the early frames "
               f"({shot:g} and {early_end:g} s) and before the late pair ({base} s)",
               base is not None and later is None and early_end + 0.2 < at < base - 0.1,
               f"{base}, {later}")
        vf = c["args"][c["args"].index("-vf") + 1] if "-vf" in c["args"] else ""
        expect(f"... and its filter loses the picture there ({vf})", str(at) in vf, vf)


def main():
    check_bar()
    check_window()
    check_move_pair()
    check_late_sound()
    check_sound_end()
    check_sound_start()
    check_pair_shot_after_end()
    check_late_controls()
    check_channel_peaks()
    check_pieces()
    check_output_gain_peaks()
    check_loud_start_peaks()
    check_callers()
    check_clip_bars()
    check_made_lengths()
    check_length_slack()
    check_run_bar()
    if play_clips.IS_WINDOWS:
        print("skipped: on Windows the app's player is reached through a named pipe")
        return 1 if FAILURES else 0
    check_limits()
    work = tempfile.mkdtemp(prefix="vp-play-clips-test-")
    try:
        app = os.path.join(work, "VideoPlayer")
        with open(app, "w", encoding="utf-8") as f:
            f.write("#!" + sys.executable + " -I\n" + STAND_IN.replace("@LATE_BLOCK@", str(play_clips.LATE_BLOCK))
                    .replace("@LATE_COUNT_KEY@", play_clips.LATE_COUNT_KEY))
        os.chmod(app, os.stat(app).st_mode | stat.S_IXUSR)
        clips = os.path.join(work, "clips")
        out = os.path.join(work, "out")
        os.makedirs(clips)
        for d in ("logs", "frames", "window"):
            os.makedirs(os.path.join(out, d))
        with open(os.path.join(clips, "song.flac"), "wb") as f:
            f.write(b"fLaC")   # never read: the stand-in plays nothing
        play_clips.APP_ENV["VP_SETTINGS_DIR"] = os.path.join(out, "app-settings")

        def stand_in_gapless(name):
            # The gapless-audio the stand-in said it was played with, in
            # the case's log; None if it said none.
            path = os.path.join(out, "logs", name + ".log")
            if not os.path.exists(path):
                return None
            with open(path, encoding="utf-8", errors="replace") as f:
                said = [line.partition("=")[2] for line in f.read().splitlines()
                        if line.startswith("stand-in gapless-audio=")]
            return said[0] if said else None

        def play(name, options, timeout=30.0, kind="audio", duration=1.0, block=None, listed=None, decoder=None,
                 whole=False, control=None, extra=None):
            # listed: the clip's length in the list, if not the file's (duration);
            # decoder: the one sound decoder the list allows it (audio_decoder);
            # whole: its player must say all of its length (whole_length)
            clip = {"name": name, "file": "song.flac", "kind": kind, "container": "flac",
                    "video_codec": "mpeg2video" if kind == "video" else "", "audio_codec": "flac",
                    "duration": duration if listed is None else listed, "display_w": 0, "display_h": 0}
            if block:
                clip["block"] = block
            if decoder:
                clip["audio_decoder"] = decoder
            if whole:
                clip["whole_length"] = True
            if control:
                clip["control"] = control
            clip.update(extra or {})
            if duration != 1.0:
                options = options + [f"stand-in-duration={duration}"]
            r = play_clips.play_clip(app, clip, clips, out, options, timeout, PLAYED_BAR)
            play_clips.add_warnings(r)
            return r

        class HeldWatch(play_clips.MpvIpc):
            """The watch, held up WATCH_HOLD s right before its first
            request after the first position it reads: on every play, or
            on as many as `plays` says."""
            plays = None
            def command(self, *args):
                if getattr(self, "hold_next", False):
                    self.hold_next = False
                    if HeldWatch.plays is None or HeldWatch.plays > 0:
                        if HeldWatch.plays is not None:
                            HeldWatch.plays -= 1
                        time.sleep(WATCH_HOLD)
                msg = super().command(*args)
                if not getattr(self, "held", False) and list(args[:2]) == ["get_property", "time-pos"] \
                        and isinstance(msg.get("data"), (int, float)):
                    self.held = self.hold_next = True
                return msg

        def play_held(name, options, plays=None):
            plain = play_clips.MpvIpc
            play_clips.MpvIpc = HeldWatch
            HeldWatch.plays = plays
            try:
                return play(name, options)
            finally:
                play_clips.MpvIpc = plain

        def show(r):
            return (f"passed {r['passed']}, problems {r['problems']}, warnings {r['warnings']}, "
                    f"played {r['played']:.2f}, exit {r['exit_code']}, {r['seconds']} s, "
                    f"slowest answer {r.get('slowest_answer')}, stuck {r.get('stuck')} "
                    f"(before playing {r.get('stuck_before_playing')}), "
                    f"waits {r.get('long_waits')}, playing time {r.get('playing_time')} "
                    f"(the quit after the end not in it: {r.get('quit_after_end')} s) "
                    f"(less {r.get('frozen')} s standing still, {r.get('held')} s fallen behind), {r.get('after_last_position')} s after "
                    f"the last position, {r.get('left_at_last_position')} s of the file left there")

        # frozen_time on its own: two stalls between two reads of the same
        # position (it stands still over three reads, as mpv's does on
        # audio) are two gaps, each with its own ANSWER_FLOOR; told apart
        # by the positions' values, they were one.
        class Ipc:
            answered_stalls = [(1.0, 1.5), (2.0, 2.5)]
        held = [(0.9, 0.5), (1.6, 0.5), (2.6, 0.5)]
        got = play_clips.frozen_time(Ipc(), held, 0.0, 0.5)
        expect("stalls between different reads of a position that stands still count as separate gaps",
               abs(got - 0.8) < 1e-9, f"frozen {got}, expected 0.8 (2 x (0.5 - 0.1))")

        # ... and five stalls of 0.3 s between the same two positions (as on
        # the other requests of one round), over which the position moved
        # on 0.2 s, are one gap: ANSWER_FLOOR and the move come off once,
        # 1.5 - 0.1 - 0.2. With ANSWER_FLOOR taken off each stall it came
        # to 0.8 s, and every other case still held: the frozen-then-
        # playing case below has only two stalls in its gap, one floor
        # apart, too close to tell on a busy machine. (No clock here, so no
        # load can move it.)
        class Ipc:
            answered_stalls = [(1.0, 1.3), (1.3, 1.6), (1.6, 1.9), (1.9, 2.2), (2.2, 2.5)]
        got = play_clips.frozen_time(Ipc(), [(0.9, 0.5), (2.6, 0.7)], 0.0, 0.5)
        expect("several stalls before the same next position take ANSWER_FLOOR off once, not once each",
               abs(got - 1.2) < 1e-9, f"frozen {got}, expected 1.2 (5 x 0.3 - 0.1 - 0.2 moved)")

        # Many cases play at once in this process, each app's player on a
        # socket of its own: the path came from a hash of the case's name,
        # cut to 5 digits, and two names shared one about once in 650 runs.
        a, b = play_clips.ipc_path_for("song"), play_clips.ipc_path_for("song")
        expect("every clip played gets a player socket of its own, even under the same name",
               a != b, f"both {a}" if a == b else f"{a} and {b}")

        # BATCH_WATCHES cases at a time, the longest (11 s stalls) first:
        # they are almost all waiting, so together they take not much more
        # than the longest one.
        cases = {"plays": ([], 30.0),
                 "stall": (["stand-in-stall=11"], 30.0),
                 "hang": (["stand-in-hang"], 4.0),
                 "stall-stop": (["stand-in-stall=11", "stand-in-stop=0.05"], 30.0),
                 "6s-stall-stop": (["stand-in-stall=6", "stand-in-stop=0.05"], 30.0),
                 "4.9s-stall-stop": (["stand-in-stall=4.9", "stand-in-stop=0.05"], 30.0),
                 "2x3s-stall-stop": (["stand-in-stall=3,3", "stand-in-stop=0.05"], 30.0),
                 "3x1.5s-stall-stop": (["stand-in-stall=1.5,1.5,1.5", "stand-in-stop=0.05"], 30.0),
                 "unanswered-stall-stop": (["stand-in-stall=11", "stand-in-stall-after=3", "stand-in-no-reply",
                                            "stand-in-stop=0.05"], 30.0),
                 "slow-answers-unanswered-stall-stop": (["stand-in-stall=11", "stand-in-stall-after=3",
                                                         "stand-in-answer-delay=0.1", "stand-in-no-reply",
                                                         "stand-in-stop=0.05"], 30.0),
                 "lag-short-stall": (["stand-in-lag=0.5", "stand-in-stall=2"], 30.0),
                 "picture-plays": (["stand-in-picture=0.4"], 30.0),
                 "slow-open-lag": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-lag=0.5"], 30.0),
                 "slow-open-stop": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-stop=0.05"], 30.0),
                 "slow-open-slow-answers-stop": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-answer-delay=0.1",
                                                  "stand-in-stop=0.05"], 30.0),
                 "slow-open-3s-stall-stop": (["stand-in-no-pos=1", "stand-in-stall=3,0,0,3",
                                              "stand-in-stop=0.05"], 30.0),
                 "no-pos-stall": (["stand-in-no-pos=999", "stand-in-stall=3"], 30.0),
                 "drain": (["stand-in-drain=0.75", "stand-in-drain-seen"], 30.0),
                 "slow-answers-drain": (["stand-in-drain=0.75", "stand-in-drain-seen", "stand-in-answer-delay=0.15"],
                                        30.0),
                 "later-2.3s-stall-stop": (["stand-in-stall-after=3", "stand-in-stall=2.3",
                                            "stand-in-stop=0.05"], 30.0),
                 "drain-answered": (["stand-in-drain=0.75", "stand-in-drain-seen", "stand-in-drain-answer"], 30.0),
                 "stall-plays-drain-answered": (["stand-in-stall=0,0.5", "stand-in-stall-plays",
                                                 "stand-in-drain=0.3", "stand-in-drain-seen",
                                                 "stand-in-drain-answer"], 30.0),
                 "mid-1.5s-stall-gone": (["stand-in-stall-from=0.2", "stand-in-stall=1.5", "stand-in-stall-gone"],
                                         30.0),
                 "mid-1.5s-stall-quits": (["stand-in-stall-from=0.2", "stand-in-stall=1.5",
                                           "stand-in-stall-gone=quiet"], 30.0),
                 "early-2.3s-stall-gone": (["stand-in-stall=0,0,0,2.3", "stand-in-stall-gone"], 30.0),
                 "hold-plays": (["stand-in-hold=0.2,0.5", "stand-in-hold-plays"], 30.0),
                 "end-hold-plays": (["stand-in-hold=0.5,0.6", "stand-in-hold-plays"], 30.0),
                 "end-drain-answered": (["stand-in-end-drain=0.75", "stand-in-drain-seen"], 30.0),
                 "end-drain-slow-quit": (["stand-in-end-drain=0.75", "stand-in-drain-seen", "stand-in-quit=1.2"], 30.0),
                 "plays-slow-quit": (["stand-in-quit=1.2"], 30.0),
                 "end-drain-slow-answers-quit": (["stand-in-end-drain=0.75", "stand-in-drain-seen", "stand-in-quit=3",
                                                  "stand-in-quit-answer-delay=1"], 30.0),
                 "early-eof-plays": (["stand-in-early-eof=0.2"], 30.0),
                 "garble": (["stand-in-garble"], 30.0)}
        # Good players of a 3 s clip (SOUND_SECONDS): one that plays it all;
        # one that plays out its last 1.05 s answering nothing, as mpv does
        # a TTA file's last frame (a clip with TTA's frames); one whose
        # position lags 0.8 s, as TTA's did on its 3 s sample.
        # And like mpv with a TTA file: its position stands still at 1 s,
        # the start of a frame, for 1.2 s (a little more than the most seen,
        # 1.04 s) while it plays and answers, then it says the file ended and
        # plays out the last 0.8 s answering nothing. Passes as a clip with
        # TTA's frames, by its own allowance (play_clips.block_limits); as
        # FLAC it fails (below): its position fell behind by more than
        # FLAC's blocks. And the same on a 6 s TTA clip, as long as the TTA
        # sample (generate_clips.TTA_SECONDS), standing still at 4 s.
        tta = generate_clips.TTA_FRAME
        tta_like = ["stand-in-hold=1.0,1.2", "stand-in-hold-plays", "stand-in-end-drain=0.8", "stand-in-codec=tta"]
        cases.update({"plays-3s-clip": ([], 30.0, "audio", SOUND_SECONDS),
                      "end-drain-3s-clip": (["stand-in-end-drain=1.05", "stand-in-codec=tta"], 30.0, "audio",
                                            SOUND_SECONDS, tta),
                      "lag-3s-clip": (["stand-in-lag=0.8"], 30.0, "audio", SOUND_SECONDS),
                      "tta-frame-3s-clip": (tta_like, 30.0, "audio", SOUND_SECONDS, tta),
                      "tta-frame-6s-clip": (["stand-in-hold=4.0,1.2", "stand-in-hold-plays", "stand-in-end-drain=1.0",
                                             "stand-in-codec=tta"], 30.0, "audio", generate_clips.TTA_SECONDS, tta),
                      "tta-playout-6s-clip": (["stand-in-hold=3.5,1.3", "stand-in-hold-plays", "stand-in-end-drain=1.25",
                                               "stand-in-codec=tta"], 30.0, "audio", generate_clips.TTA_SECONDS, tta),
                      "flac-frame-3s-clip": (tta_like[:-1], 30.0, "audio", SOUND_SECONDS)})
        # A list that gives a file less length than it holds (see
        # stand-in-length): a 3 s file listed at 1.5 s, played whole or
        # stopped at 1.4 s; a 2 s video listed at 1 s. And a player that
        # says a little more than the list, or no length.
        half = SOUND_SECONDS / 2
        cases.update({"listed-half-plays": ([], 30.0, "audio", SOUND_SECONDS, None, half),
                      "listed-half-stop": (["stand-in-stop=1.4"], 30.0, "audio", SOUND_SECONDS, None, half),
                      "listed-half-video": (["stand-in-pictures=25"], 30.0, "video", 2.0, None, 1.0),
                      "listed-half-said-late": ([f"stand-in-length={half}", f"stand-in-length-at-end={SOUND_SECONDS}"],
                                                30.0, "audio", SOUND_SECONDS, None, half),
                      "length-over-plays": ([f"stand-in-length={SOUND_SECONDS + 0.2}"], 30.0, "audio",
                                            SOUND_SECONDS),
                      "no-length-plays": (["stand-in-no-length"], 30.0, "audio", SOUND_SECONDS)})
        # A clip that must have its whole length (a TS file joined from
        # pieces whose clock starts again, generate_clips.py
        # ts_joined_clock_reset): played whole, but its player says the
        # length of its last piece alone, or none; and one that says all of
        # it, and a little less.
        cases.update({"whole-said-half": ([f"stand-in-length={half}"], 30.0, "audio", SOUND_SECONDS,
                                          None, None, None, True),
                      "whole-said-none": (["stand-in-no-length"], 30.0, "audio", SOUND_SECONDS,
                                          None, None, None, True),
                      "whole-said-all": ([], 30.0, "audio", SOUND_SECONDS, None, None, None, True),
                      "whole-said-nearly": ([f"stand-in-length={SOUND_SECONDS - 0.2}"], 30.0, "audio",
                                            SOUND_SECONDS, None, None, None, True)})
        # A file whose sound must go to one decoder (a DTS music CD's WAV,
        # generate_clips.py audio_wav_dts_cd): played by it, and played
        # whole by another, as a player that takes it for plain CD audio
        # plays it as noise.
        # Sound that can't be heard (stand-in-peak, stand-in-muted,
        # stand-in-volume), each played whole, and a sound that starts
        # quiet; and the silent control (generate_clips.py
        # control_silent_sound), silent, heard and never measured.
        cases.update({"silent": (["stand-in-peak=-inf"], 30.0),
                      "quiet": (["stand-in-peak=-65"], 30.0),
                      "level-unsaid": (["stand-in-peak=none"], 30.0),
                      "starts-quiet": (["stand-in-peak-from=0.2"], 30.0),
                      "muted": (["stand-in-muted"], 30.0),
                      "volume-0": (["stand-in-volume=0"], 30.0),
                      "volume-50": (["stand-in-volume=50"], 30.0),
                      "control-silent": (["stand-in-peak=-inf"], 30.0, "audio", 1.0, None, None, None, False,
                                         "silent"),
                      "control-silent-heard": ([], 30.0, "audio", 1.0, None, None, None, False, "silent"),
                      "control-silent-unsaid": (["stand-in-peak=none"], 30.0, "audio", 1.0, None, None, None, False,
                                                "silent")})
        # Sound heard at its start, then lost (play_clips.py LATE_FILTER):
        # silent, or one flat level, from 0.3 s of a 1 s file; silent only
        # past 0.9 s (on its own after the batch, below); a 3 s file silent
        # from 1.2 s, as a MIDI song whose notes end there, with and without
        # its "sound_ends"; never measured late; and the control
        # (generate_clips.py control_silent_late), silent late or heard.
        cases.update({"late-silent": (["stand-in-late-quiet=0.3"], 30.0),
                      "late-flat": (["stand-in-late-flat=0.3"], 30.0),
                      "late-silent-by-design": (["stand-in-late-quiet=1.2"], 30.0, "audio", SOUND_SECONDS,
                                                None, None, None, False, None, {"sound_ends": 1.2}),
                      "late-silent-not-by-design": (["stand-in-late-quiet=1.2"], 30.0, "audio", SOUND_SECONDS),
                      "late-unmeasured": (["stand-in-late-none"], 30.0),
                      "late-pause": (["stand-in-late-quiet=1.2,2.2"], 30.0, "audio", SOUND_SECONDS),
                      "late-faint": (["stand-in-late-quiet=0.3", "stand-in-late-peak=-65"], 30.0),
                      "late-soft": (["stand-in-late-quiet=0.3", "stand-in-late-peak=-55"], 30.0),
                      "control-silent-late": (["stand-in-late-quiet=0.3"], 30.0, "audio", 1.0, None, None, None,
                                              False, "silent_late"),
                      "control-silent-late-heard": ([], 30.0, "audio", 1.0, None, None, None, False,
                                                    "silent_late")})
        # Sound heard late, then lost before the end (play_clips.py
        # SOUND_TO_END), in a 3 s file: silent from 70% and 80%, one flat
        # level from 80%, -65 and -55 dB from 80%; silent only from 92% (a
        # quiet ending); a pause from 2.2 to 2.6 s; silent from 70% by
        # design ("sound_ends"); and the control (generate_clips.py
        # control_silent_end), silent at its end, heard to it, or silent so
        # early that the rule before this one catches it; and the
        # silent-late control silent only from 70%, which that rule doesn't
        # catch.
        cases.update({"end-silent-70": (["stand-in-late-quiet=2.1"], 30.0, "audio", SOUND_SECONDS),
                      "end-silent-80": (["stand-in-late-quiet=2.4"], 30.0, "audio", SOUND_SECONDS),
                      "end-flat-80": (["stand-in-late-flat=2.4"], 30.0, "audio", SOUND_SECONDS),
                      "end-faint-80": (["stand-in-late-quiet=2.4", "stand-in-late-peak=-65"], 30.0, "audio",
                                       SOUND_SECONDS),
                      "end-soft-80": (["stand-in-late-quiet=2.4", "stand-in-late-peak=-55"], 30.0, "audio",
                                      SOUND_SECONDS),
                      "end-silent-92": (["stand-in-late-quiet=2.76"], 30.0, "audio", SOUND_SECONDS),
                      "end-pause": (["stand-in-late-quiet=2.2,2.6"], 30.0, "audio", SOUND_SECONDS),
                      "end-silent-by-design": (["stand-in-late-quiet=2.1"], 30.0, "audio", SOUND_SECONDS,
                                               None, None, None, False, None, {"sound_ends": 2.1}),
                      "control-silent-end": (["stand-in-late-quiet=2.1"], 30.0, "audio", SOUND_SECONDS, None, None,
                                             None, False, "silent_end"),
                      "control-silent-end-heard": ([], 30.0, "audio", SOUND_SECONDS, None, None, None, False,
                                                   "silent_end"),
                      "control-silent-end-early": (["stand-in-late-quiet=1.0"], 30.0, "audio", SOUND_SECONDS, None,
                                                   None, None, False, "silent_end"),
                      "control-silent-late-at-end": (["stand-in-late-quiet=2.1"], 30.0, "audio", SOUND_SECONDS,
                                                     None, None, None, False, "silent_late")})
        # Sound that starts late (play_clips.py START_SOUND), in a 3 s
        # file: silent for its first 0.84 s (a tracker song read out of
        # step), silent only for its first 0.2 s (a decoder's
        # priming), silent to 1 s by design ("sound_starts"); and the
        # control (generate_clips.py control_silent_start), silent at its
        # start, or heard from it.
        cases.update({"start-silent-0.84": (["stand-in-late-quiet=0,0.84"], 30.0, "audio", SOUND_SECONDS),
                      "start-silent-0.2": (["stand-in-late-quiet=0,0.2"], 30.0, "audio", SOUND_SECONDS),
                      "start-silent-by-design": (["stand-in-late-quiet=0,1.0"], 30.0, "audio", SOUND_SECONDS,
                                                 None, None, None, False, None, {"sound_starts": 1.0}),
                      "control-silent-start": (["stand-in-late-quiet=0,1.0"], 30.0, "audio", SOUND_SECONDS, None,
                                               None, None, False, "silent_start"),
                      "control-silent-start-heard": ([], 30.0, "audio", SOUND_SECONDS, None, None, None, False,
                                                     "silent_start")})
        # Short files, judged by the time of the sound (the samples
        # decoded, play_clips.py decoded_to), not by the position, which
        # the decoder runs ahead of: a 1 s file with a quiet last 10%, its
        # decoder 0.23 s ahead (as mpv's on 2 busy cores) or 0.1 s, and one
        # whose sound is lost from 80%; the same quiet tail judged by the
        # position alone (a player that doesn't say how much it decoded:
        # stand-in-no-count), and a 3 s file lost from 80% so; a 0.4 s file
        # whose last 8% is quiet, its decoder there already at 60%.
        # (The first two play on their own, after the batch.)
        cases.update({"short-lost-80": (["stand-in-late-quiet=0.8"], 30.0, "audio", 1.0),
                      "short-lost-80-lead": (["stand-in-late-quiet=0.8", "stand-in-lead=0.23"], 30.0, "audio", 1.0),
                      "short-quiet-90-lead-no-count": (["stand-in-late-quiet=0.9", "stand-in-lead=0.23",
                                                        "stand-in-no-count"], 30.0, "audio", 1.0),
                      "end-silent-80-no-count": (["stand-in-late-quiet=2.4", "stand-in-no-count"], 30.0, "audio",
                                                 SOUND_SECONDS),
                      "tiny-quiet-tail-lead": (["stand-in-late-quiet=0.37", "stand-in-lead=0.15"], 30.0, "audio",
                                               0.4),
                      "track-ends-85-silent-75": (["stand-in-late-quiet=2.25", "stand-in-track-ends=2.55",
                                                   "stand-in-lead=0.1"], 30.0, "audio", SOUND_SECONDS),
                      # A sound track that simply ends at 75% of a 3 s
                      # file, the position running on (its last block,
                      # heard, read again and again), and one that ends at
                      # 97%, as a track a little shorter than its picture
                      # (play_clips.py TRACK_TO_END).
                      "track-ends-75": (["stand-in-track-ends=2.25", "stand-in-lead=0.1"], 30.0, "audio",
                                        SOUND_SECONDS),
                      "track-ends-97": (["stand-in-track-ends=2.91", "stand-in-lead=0.1"], 30.0, "audio",
                                        SOUND_SECONDS)})
        # Short videos (25 pictures a second) judged by where the sound
        # output said it was (audio-pts): a 1 s one whose sound starts
        # 0.25 s after the picture and ends at 0.95 s, its decoder 0.13 s
        # ahead, so that the count, moved on by the gap it sees, places the
        # end at 0.82 s; the same with mpv's default gapless-audio (weak),
        # whose sound output stops saying where it is once the last sound
        # is decoded; one whose sound so starts late and ends at 0.72 s, and
        # one whose sound track simply ends at 0.8 s (play_clips.py
        # TRACK_TO_END).
        # They play after the batch below, four at a time: each case in the
        # batch is a watch and a stand-in more on the same cores, and its
        # timing cases have little room (the case after a quiet tail judged
        # by the position, its reads due in the 0.07 s before its decoder
        # reaches that tail, read it first at 0.69 s once on CI with these
        # four in the batch).
        late_video = ["stand-in-pictures=25", "stand-in-sound-starts=0.25", "stand-in-lead=0.13"]
        videos = {"track-late-95-video": (late_video + ["stand-in-track-ends=0.95"], 30.0, "video", 1.0),
                  "track-late-95-video-weak": (late_video + ["stand-in-track-ends=0.95", "gapless-audio=weak"],
                                               30.0, "video", 1.0),
                  "track-late-72-video": (late_video + ["stand-in-track-ends=0.72"], 30.0, "video", 1.0),
                  "track-ends-80-video": (["stand-in-pictures=25", "stand-in-lead=0.13",
                                           "stand-in-track-ends=0.8"], 30.0, "video", 1.0)}
        # The samples decoded, said by the player of itself
        # (stand-in-counts, play_clips.py SOUND_COUNTS): a song cut off at
        # 70% of a 1 s file, and at 70% of a 2 s one, its position then
        # standing still at the cut for 0.8 s while it answers at once (the
        # app waits there to see whether the file still grows), and then
        # saying it ended; the same as a control (generate_clips.py
        # control_cut_song_*), which must fail so, and must not pass played
        # whole, nor where its player says no count; and good players that
        # say their counts: one that plays the file whole, two that play out
        # its end answering nothing (mpv has decoded it by then), as mpv
        # does a WavPack file's (with and without saying the end first), one
        # like mpv with a TTA file's frames on a 3 s clip, one that stops
        # saying its count at 0.3 s, once on its own and once before it
        # plays out its last half answering nothing, and one whose count
        # starts again from 0 at 0.5 s, once on its own and once from 0.3 s
        # before it plays out its last half answering nothing (its last
        # count, 0.7 s, then lies past the last position seen: only its
        # fall tells that it is not all of the sound); and one that shows no
        # position, as mpv with a short song it queues whole, and says one
        # count, of 0.05 s, as playback starts, and no more.
        # Played after the batch, all at once, so as to add no watch to it:
        # in it, 14 more watches made its cases that are timed closely fail
        # more often on 2 busy cores.
        cut = ["stand-in-hold=0.7,0.8", "stand-in-counts"]
        count_cases = {"cut-song": (cut, 30.0),
                       "cut-song-2s": (["stand-in-hold=1.4,0.8", "stand-in-counts"], 30.0, "audio", 2.0),
                       "control-cut-song": (cut, 30.0, "audio", 1.0, None, None, None, False, "ran_out"),
                       "control-cut-song-whole": (["stand-in-counts"], 30.0, "audio", 1.0, None, None, None, False,
                                                  "ran_out"),
                       "control-cut-song-uncounted": (cut[:1], 30.0, "audio", 1.0, None, None, None, False, "ran_out"),
                       "counts-plays": (["stand-in-counts"], 30.0),
                       "counts-drain-answered": (["stand-in-drain=0.75", "stand-in-drain-seen", "stand-in-drain-answer",
                                                  "stand-in-counts"], 30.0),
                       "counts-end-drain": (["stand-in-end-drain=0.75", "stand-in-drain-seen", "stand-in-counts"],
                                            30.0),
                       "counts-tta-frame-3s-clip": (tta_like + ["stand-in-counts"], 30.0, "audio", SOUND_SECONDS, tta),
                       "counts-stop-saying": (["stand-in-counts=stop:0.3"], 30.0),
                       "counts-stop-saying-drain": (["stand-in-drain=0.5", "stand-in-drain-seen",
                                                     "stand-in-drain-answer", "stand-in-counts=stop:0.3"],
                                                    30.0),
                       "counts-fall": (["stand-in-counts=fall:0.5"], 30.0),
                       "counts-fall-drain": (["stand-in-drain=0.5", "stand-in-drain-seen", "stand-in-drain-answer",
                                              "stand-in-counts=fall:0.3"], 30.0),
                       "counts-once-short": (["stand-in-short=0.5,1", "stand-in-counts=once:0.05"], 30.0)}
        # The cut-song control failing for another reason: cut off at 20%,
        # its player saying no count, it fails by its playing time alone,
        # not by the sound decoded in all, and must not count as passed
        # (as the silent-end control mustn't, caught by the rule before
        # it). In the batch: 0.2 s played is far enough under the bar
        # that a late look at the end can't lift it past it.
        cases["control-cut-song-other-reason"] = (["stand-in-stop=0.2"], 30.0, "audio", 1.0, None, None, None,
                                                  False, "ran_out")
        cases.update({"decoder-as-listed": (["stand-in-codec=dts"], 30.0, "audio", 1.0, None, None, "dts"),
                      "decoder-not-listed": (["stand-in-codec=pcm_s16le"], 30.0, "audio", 1.0, None, None, "dts")})
        # Seen at most a little under a quarter of the clip, then standing
        # still while answering for about as long as the clip's position
        # may fall behind, then answering nothing for about as long as it
        # may play out (play_clips.block_limits, plus TAIL_SLACK), and
        # saying the file ended: on each kind of clip, as long as its
        # samples are. Each must fail (below).
        long_block = generate_clips.LONG_BLOCK_SECONDS
        for name, at, dur, block, codec in (
                ("hold-quiet-tta-6s-clip", 1.45, generate_clips.TTA_SECONDS, tta, "tta"),
                ("hold-quiet-wavpack-4s-clip", 1.04, long_block, generate_clips.WAVPACK_BLOCK, "wavpack"),
                ("hold-quiet-alaw-4s-clip", 1.02, long_block, generate_clips.WAV_8K_PACKET, "pcm_alaw"),
                ("hold-quiet-flac-3s-clip", 0.74, SOUND_SECONDS, None, "flac")):
            lag, playout = play_clips.block_limits({"block": block})
            cases[name] = ([f"stand-in-hold={at},{lag + 0.05:.2f}",
                            f"stand-in-hold-quiet={playout + play_clips.TAIL_SLACK - 0.05:.2f}",
                            f"stand-in-codec={codec}"], 30.0, "audio", dur, block)
        with concurrent.futures.ThreadPoolExecutor(max_workers=BATCH_WATCHES) as pool:
            runs = {name: pool.submit(play, name, *case) for name, case in cases.items()}
        res = {name: run.result() for name, run in runs.items()}
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(videos)) as pool:
            runs = {name: pool.submit(play, name, *case) for name, case in videos.items()}
        res.update({name: run.result() for name, run in runs.items()})
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(count_cases)) as pool:
            runs = {name: pool.submit(play, name, *case) for name, case in count_cases.items()}
        res.update({name: run.result() for name, run in runs.items()})
        # The plain early stop plays on its own, afterwards, as the format
        # check plays every clip: one watch at a time in its process. Its
        # margin, 0.35 s against the 75% bar, is what a late look at the
        # closed connection eats into, and it can't be told from a player
        # that plays out its queue without answering (the drain case). In
        # the batch, among 19 watches and the start of 19 stand-ins, on 2
        # cores with 4 CPU hogs and 12 self-tests at once, that look came
        # up to 0.37 s late, and the case passed once in 120 runs; on its
        # own after the batch, at most 0.04 s in 360. So do the two others
        # that stop at 0.4 s after a stall: their margin is the same, and with
        # 24 watches in the batch the first of them passed 2 times in 120
        # (playing time 0.76 and 1.1).
        res["picture-stop"] = play("picture-stop", ["stand-in-picture=0.4", "stand-in-stop=0.4"])
        res["stop"] = play("stop", ["stand-in-stop=0.4"])
        res["slow-first-answer-stop"] = play("slow-first-answer-stop", ["stand-in-stall=1", "stand-in-stop=0.4"])
        res["later-1s-stall-stop"] = play("later-1s-stall-stop", ["stand-in-stall=0,1", "stand-in-stop=0.4"])
        res["stop-slow-quit"] = play("stop-slow-quit", ["stand-in-stop=0.4", "stand-in-quit=0.8"])
        res["short-stop"] = play("short-stop", ["stand-in-short=0.5,0.4"])
        # Its twin that plays the whole 1 s, on its own too: in the batch,
        # on 2 cores in a whole ctest run, the event that says it started
        # was read up to 0.16 s late, and its playing time came to 0.84 s
        # against the 0.9 s it must reach. That line stays strict, with
        # nothing added back for what the watch couldn't see of the start
        # (start_unseen): that grows by just as much as a start counted
        # too late takes off the playing time, so with it added, a fault
        # that counts the start 0.12-0.15 s late passed (17 December 2026).
        res["short-plays"] = play("short-plays", ["stand-in-short=0.5,1"])
        # The two good short quiet tails, their decoder ahead, on their own
        # too: their silent end is placed at the middle of the last block
        # heard and the first quiet one, as far apart as the watch's reads.
        # In the batch, with 3 self-tests and 2 CPU hogs on 2 cores, two
        # reads came 0.09 s apart across it, the middle fell at 0.865 s,
        # before the 0.87 s line, and a good player failed (1 run in 30 on
        # 17 December 2026; 0.88-0.90 s on the others).
        for name, lead in (("short-quiet-90-lead", "0.23"), ("short-quiet-90-lead-0.1", "0.1")):
            res[name] = play(name, ["stand-in-late-quiet=0.9", f"stand-in-lead={lead}"], 30.0, "audio", 1.0)
        # So does the 1 s file silent only past 0.9 s, its decoder at the
        # position: its silence lies 0.03 s past the same line. In the batch,
        # on 2 cores under heavy load, it failed 1 run in 27 (17 December
        # 2026), as its twins above did.
        res["late-silent-at-end"] = play("late-silent-at-end", ["stand-in-late-quiet=0.9"])
        # Stood still while answering, then said the file ended: their
        # playing time is short by far more than the plain stop's (above).
        for name, at, secs in (("hold-1.5s", 0.2, 1.5), ("hold-3s", 0.2, 3), ("early-hold-1s", 0.05, 1)):
            res[name] = play(name, [f"stand-in-hold={at},{secs}"])
        # The same on a 3 s clip, as long as the sound samples are
        # (generate_clips.py, SOUND_SECONDS): on a 1 s clip the first two
        # passed, the slack of the playing time being a third of the clip.
        for name, options in (("late-hold-3s-clip", ["stand-in-hold=0.5,3"]),
                              ("hold-quiet-3s-clip", ["stand-in-hold=0.2,1.5", "stand-in-hold-quiet=0.3"]),
                              ("quiet-2s-3s-clip", ["stand-in-hold=0.6,0", "stand-in-hold-quiet=2"])):
            res[name] = play(name, options, duration=SOUND_SECONDS)
        res["frozen-then-playing-stall-stop"] = play("frozen-then-playing-stall-stop", [
            "stand-in-stall=0,1.5,0.4", "stand-in-stall-plays-at=2", "stand-in-stop=0.45"])
        # The watch itself held up 0.5 s right after the first position, as
        # a busy machine can: one at a time, after the batch, since the
        # hold is in this process's watch (play_clips.MpvIpc).
        for name, picture in (("held-watch-restart-plays", 0.05), ("held-watch-picture-plays", 0.2)):
            res[name] = play_held(name, [f"stand-in-picture={picture}", "stand-in-hold=0.5,0.6", "stand-in-hold-plays"])
        res["held-watch-picture-stop"] = play_held("held-watch-picture-stop", ["stand-in-picture=0.4", "stand-in-stop=0.4"])
        drain = ["stand-in-drain=0.75", "stand-in-drain-unread", "stand-in-drain-answer"]
        res["held-once-restart-drain"] = play_held("held-once-restart-drain", ["stand-in-picture=0.05"] + drain, plays=1)
        res["held-watch-drain"] = play_held("held-watch-drain", drain)
        res["held-watch-drain-unsaid"] = play_held("held-watch-drain-unsaid", drain + ["stand-in-no-observe"])
        # The song cut off at 70%, and a good file played out from 0.25 s
        # before its end, each saying its counts, the watch held up so.
        res["held-watch-cut-song"] = play_held("held-watch-cut-song", cut)
        res["held-watch-drain-counts"] = play_held("held-watch-drain-counts", drain + ["stand-in-counts"])

        class HeldOpenWatch(play_clips.MpvIpc):
            """The watch, held up `hold` s before its first request 0.4 s or
            more after it connected, on the first play only: across all of
            a short file's sound (stand-in-short), which it then reads only
            once the app has closed the connection."""
            plays = 0
            hold = 0.0
            def __init__(self, *args, **kwargs):
                super().__init__(*args, **kwargs)
                self.born = time.monotonic()
            def command(self, *args):
                if HeldOpenWatch.plays > 0 and not getattr(self, "held", False) \
                        and time.monotonic() - self.born >= 0.4:
                    self.held = True
                    HeldOpenWatch.plays -= 1
                    time.sleep(HeldOpenWatch.hold)
                return super().command(*args)

        plain = play_clips.MpvIpc
        play_clips.MpvIpc = HeldOpenWatch
        try:
            for name, (sound, held_for) in (("held-once-short-plays", ("1", 1.3)),
                                            ("held-once-short-stop", ("0.4", 1.0))):
                HeldOpenWatch.plays, HeldOpenWatch.hold = 1, held_for
                res[name] = play(name, [f"stand-in-short=0.5,{sound}"])
        finally:
            play_clips.MpvIpc = plain

        # A video watched by a watch held up 0.8 s right after the first
        # position past 0.3 s: its next read comes after the file's end.
        class HeldVideoWatch(play_clips.MpvIpc):
            held = False

            def get(self, name):
                value = super().get(name)
                if name == "time-pos" and isinstance(value, (int, float)) and value > 0.3 and not self.held:
                    self.held = True
                    time.sleep(0.8)
                return value
        watch = play_clips.MpvIpc
        play_clips.MpvIpc = HeldVideoWatch
        try:
            for name, options in (("held-watch-pictures", ["stand-in-pictures=15"]),
                                  ("held-watch-pictures-stop", ["stand-in-pictures=15", "stand-in-stop=0.7"])):
                res[name] = play(name, options, kind="video")
        finally:
            play_clips.MpvIpc = watch
        res["pictures-stop"] = play("pictures-stop", ["stand-in-pictures=15", "stand-in-stop=0.7"], kind="video")

        r = res["plays"]
        expect("a file that plays to its end passes", r["passed"] and not r["warnings"], show(r))

        ran_out = "its sound ran out at "
        for name, what in (("cut-song", "a 1 s song cut off at 0.7 s"), ("cut-song-2s", "a 2 s song cut off at 1.4 s"),
                           ("held-watch-cut-song", "... and the 1 s one with the watch held up 0.5 s")):
            r = res[name]
            expect(f"{what}, its position standing still there 0.8 s while it answers, then said to have ended, "
                   "fails: its player said it decoded no more sound than that, short of the bar, though its playing "
                   "time, which forgives a position that stands still, came to more",
                   not r["passed"] and any(p.startswith(ran_out) for p in r["problems"])
                   and r.get("sound_decoded") is not None and r["sound_decoded"] < BAR * r["duration"]
                   and r.get("playing_time", 0.0) >= BAR * r["duration"], show(r) + f", sound decoded "
                   f"{r.get('sound_decoded')} ({r.get('sound_counts')} counts said)")
        r = res["control-cut-song"]
        expect("the cut-song control (generate_clips.py control_cut_song_*) counts as passed when it fails so",
               r["passed"] and any(ran_out in p for p in r["problems"]), show(r))
        for name, what in (("control-cut-song-whole", "played whole"),
                           ("control-cut-song-uncounted", "cut off, where its player says no count")):
            r = res[name]
            expect(f"... and doesn't, {what}", not r["passed"]
                   and any("control did not fail as expected" in p for p in r["problems"]), show(r))
        r = res["control-cut-song-other-reason"]
        expect("... nor when it fails for another reason: cut off at 0.2 s where its player says no count, it is "
               "caught by its playing time, not by the sound decoded in all",
               not r["passed"] and r["problems"][0].startswith("control did not fail as expected (ran_out)")
               and ("ended too soon" in r["problems"][0] or "played only" in r["problems"][0])
               and "its sound ran out" not in r["problems"][0], show(r))
        for name, what in (("counts-plays", "plays the file whole"),
                           ("counts-drain-answered", "plays out its last 0.75 s answering nothing"),
                           ("counts-end-drain", "says the file ended, then plays out its last 0.75 s answering nothing"),
                           ("held-watch-drain-counts", "plays out its last 0.75 s, the watch held up 0.5 s"),
                           ("counts-tta-frame-3s-clip", "plays a 3 s clip as mpv plays TTA's frames")):
            r = res[name]
            expect(f"a player that says its counts and {what} passes, judged by the sound it decoded in all",
                   r["passed"] and r.get("sound_decoded") is not None
                   and r["sound_decoded"] >= BAR * r["duration"], show(r)
                   + f", sound decoded {r.get('sound_decoded')} ({r.get('sound_counts')} counts said)")
        for name, what in (("counts-stop-saying", "stops saying its count at 0.3 s of the file"),
                           ("counts-stop-saying-drain", "stops saying its count at 0.3 s and plays out its last "
                                                        "half answering nothing"),
                           ("counts-fall", "starts its count again from 0 at 0.5 s"),
                           ("counts-fall-drain", "starts its count again from 0 at 0.3 s and plays out its last "
                                                 "half answering nothing"),
                           ("counts-once-short", "shows no position and says one count, of 0.05 s, as playback "
                                                 "starts")):
            r = res[name]
            expect(f"... and one that {what} passes, its counts not judged",
                   r["passed"] and r.get("sound_decoded") is None and r.get("sound_counts", 0) >= 1, show(r)
                   + f", sound decoded {r.get('sound_decoded')} ({r.get('sound_counts')} counts said)")

        named = "the clip list says the file is"
        r = res["listed-half-plays"]
        expect(f"a {SOUND_SECONDS:g} s file listed at {half:g} s fails, by name, though played whole: its player "
               "says how long it is", not r["passed"] and any(named in p for p in r["problems"])
               and r.get("player_duration") == SOUND_SECONDS, show(r))
        r = res["listed-half-stop"]
        expect(f"... and so does one that stops at 1.4 s, past {BAR:.0%} of the {half:g} s the list says, "
               "which passed it before: only its length fails it",
               not r["passed"] and [p for p in r["problems"] if named not in p] == []
               and len(r["problems"]) == 1 and r["played"] >= BAR * half, show(r))
        r = res["listed-half-video"]
        expect("... and a 2 s video listed at 1 s", not r["passed"] and any(named in p for p in r["problems"]),
               show(r))
        r = res["listed-half-said-late"]
        expect(f"... and a file listed at {half:g} s whose player says so at first, and {SOUND_SECONDS:g} s only right "
               "before it says the file ended and quits", not r["passed"] and any(named in p for p in r["problems"])
               and r.get("player_duration") == SOUND_SECONDS, show(r))
        for name, what in (("length-over-plays", "says 0.2 s more than the list"),
                           ("no-length-plays", "says no length, as for a raw H.264 stream,")):
            r = res[name]
            expect(f"... but a file whose player {what} passes", r["passed"], show(r))
        whole = "the seek bar spans only part of it"
        for name, what in (("whole-said-half", f"says {half:g} s of {SOUND_SECONDS:g}"),
                           ("whole-said-none", "says no length")):
            r = res[name]
            expect(f"a clip that must have its whole length (a joined TS file) fails, by name, played whole, "
                   f"if its player {what}", not r["passed"] and any(whole in p for p in r["problems"]), show(r))
        for name, what in (("whole-said-all", "says all of it"), ("whole-said-nearly", "says 0.2 s less")):
            r = res[name]
            expect(f"... and passes if its player {what}", r["passed"], show(r))

        r = res["stall"]
        expect("a player that answers nothing for 11 s, then plays the whole file, passes",
               r["passed"] and r["played"] >= 0.75, show(r))
        expect("... and its slow answer is named as a warning",
               any(w.startswith("slow to answer") for w in r["warnings"]), show(r))

        r = res["hang"]
        expect("a player that never answers, in an app that never quits, fails (killed at the limit)",
               not r["passed"] and any("killed" in p for p in r["problems"]), show(r))

        r = res["stop"]
        expect("a player that stops after 0.4 s of a 1 s file, and says it ended, fails",
               not r["passed"] and any("ended too soon" in p or "played only" in p for p in r["problems"]),
               show(r))

        r = res["slow-first-answer-stop"]
        expect("... and so does one whose first answer, the first position, takes 1 s "
               "(the playing time starts at that answer, not at the request)",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("first_answer", 0) >= 0.9, show(r))

        r = res["stall-stop"]
        expect("a player that answers nothing for 11 s, then stops 0.05 s into a 1 s file "
               "and says it ended, fails",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["6s-stall-stop"]
        expect("... and so does one that answers nothing for 6 s first",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["4.9s-stall-stop"]
        expect("... and one that answers nothing for 4.9 s first",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["2x3s-stall-stop"]
        expect("... and one that answers nothing for 3 s, twice",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["3x1.5s-stall-stop"]
        expect("... and one that answers nothing for 1.5 s, three times (none of them long, "
               "together long)",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["unanswered-stall-stop"]
        expect("... and one that answers nothing for 11 s, never answers that request, "
               "then stops 0.05 s into the file and quits",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["slow-answers-unanswered-stall-stop"]
        expect("... also when the three requests it answers first take 0.1 s each, longer in all than "
               "the 0.05 s it plays (as on a busy machine): it still gets to the stall",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["lag-short-stall"]
        expect("a player whose position lags 0.5 s, and that answers nothing for 2 s once, "
               "then plays the whole file, passes",
               r["passed"] and r["played"] < 0.75, show(r))

        r = res["picture-plays"]
        expect("a player that shows a song's cover picture at position 0 for 0.4 s, says the sound has "
               "started (playback-restart), then plays the whole file, passes",
               r["passed"] and r.get("started_after_first_position", 0) >= 0.3, show(r))

        r = res["picture-stop"]
        expect("... but one that then stops 0.4 s into the file fails: the playing time starts when "
               "the sound starts, not at the picture's position 0",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("started_after_first_position", 0) >= 0.3 and r.get("plays") == 1, show(r))

        for name, what in (("held-watch-restart-plays", "a song without a cover (sound from 0.05 s)"),
                           ("held-watch-picture-plays", "a song with its cover (sound from 0.2 s)")):
            r = res[name]
            expect(f"{what}, played whole and never seen past 0.5 s (its position standing still there, "
                   "as mpv's does for up to a block), while the watch is held up 0.5 s right after the first "
                   "position, passes: the sound played while its playback-restart waited unread",
                   r["passed"] and r["played"] < 0.75, show(r))

        r = res["held-watch-picture-stop"]
        expect("... but a song with its cover (sound from 0.4 s) that stops 0.4 s into the file, while the "
               "watch is held up the same way on every play, fails: the held-up time shows no playing, "
               "and it is played again only those few times",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("plays") == play_clips.START_REPLAYS + 1, show(r))

        r = res["held-once-restart-drain"]
        expect("a song whose sound starts while the watch is held up 0.5 s, and that plays out the rest of the "
               "file answering nothing (so no position shows that it played in the hold), passes when played "
               "again without the hold",
               r["passed"] and r.get("plays") == 2, show(r))

        r = res["held-watch-drain"]
        expect("a player that plays out a short file it has queued whole, answering nothing, while the watch is "
               "held up 0.5 s right after the first position (so the decoder isn't asked for in time), passes: "
               "it said its decoder runs",
               r["passed"] and r.get("decoder_audio") == "flac" and r["played"] < 0.75, show(r))

        r = res["held-watch-drain-unsaid"]
        expect("... but one whose player never says so fails: no audio was decoded (at once: the hold "
               "can't explain that)",
               not r["passed"] and "no audio was decoded" in r["problems"] and r.get("plays") == 1, show(r))

        def only_silence(r, says):
            # Played whole, and failed for its silence alone.
            return (not r["passed"] and r["played"] > 0.9 and len(r["problems"]) == 1
                    and says in r["problems"][0])
        r = res["plays"]
        expect("a player whose sound peaks at the test tone's -18 dB passes, its level read",
               r["passed"] and r.get("sound_peak") == -18.1, show(r) + f", peak {r.get('sound_peak')}")
        r = res["silent"]
        expect("a player that plays the whole file but whose every sample is zero (peak -inf) fails: "
               "its sound is silent", only_silence(r, "its sound is silent: every sample was zero"), show(r))
        r = res["quiet"]
        expect(f"... and so does one whose loudest moment is -65 dB, below the {play_clips.AUDIBLE_PEAK:g} dB "
               "that can be heard", only_silence(r, "its loudest moment was -65.0 dB"), show(r))
        r = res["level-unsaid"]
        expect("... and one whose level is never measured fails, saying so",
               only_silence(r, "never measured"), show(r))
        r = res["starts-quiet"]
        expect("a player whose sound is silent for its first 0.2 s, then loud, passes: the level is read "
               "again until it is loud (mpv says it of itself only once); 0.2 s is within the 0.3 s of this "
               "1 s clip that its sound may take to begin (START_SOUND)",
               r["passed"] and r.get("sound_peak") == -18.1, show(r) + f", peak {r.get('sound_peak')}")
        r = res["muted"]
        expect("a player that plays the file muted fails: its sound is silent",
               only_silence(r, "its sound is silent: the app's player is muted"), show(r))
        r = res["volume-0"]
        expect("... and so does one at volume 0", only_silence(r, "at volume 0"), show(r))
        r = res["volume-50"]
        expect("... but one at volume 50 passes", r["passed"] and r.get("volume") == 50, show(r))
        r = res["control-silent"]
        expect("the silent control passes as a control (fails as expected) when its sound is silent",
               r["passed"] and r.get("control") == "silent", show(r))
        r = res["control-silent-heard"]
        expect("... but not when its sound is heard (the control did not fail)",
               not r["passed"] and "control did not fail as expected (silent): it passed" in r["problems"],
               show(r))
        r = res["control-silent-unsaid"]
        expect("... nor when its level was never measured: that is no proof the check bites",
               not r["passed"] and r["problems"][0].startswith("control did not fail as expected (silent)"),
               show(r))
        r = res["late-silent"]
        expect("a player whose sound is heard at its start but silent from 0.3 s of the 1 s file on fails: "
               "its sound went silent late",
               only_silence(r, "its sound went silent late") and "every sample was zero" in r["problems"][0]
               and r.get("late_at") == 0.6, show(r))
        r = res["late-flat"]
        expect("... and so does one whose sound turns to one flat level at full scale (as zeros decode in "
               "8-bit or mu-law PCM, DSD and most ADPCM): loud by its peak, but nothing to hear",
               only_silence(r, "its sound went silent late") and "stood flat" in r["problems"][0], show(r))
        r = res["late-silent-at-end"]
        expect("a player whose sound goes silent only past 0.9 s of the 1 s file passes: heard after 0.6 s",
               r["passed"] and r.get("late_heard_at") is not None and r["late_heard_at"] >= 0.6, show(r))
        r = res["late-silent-not-by-design"]
        expect("a 3 s file silent from 1.2 s on fails",
               only_silence(r, "its sound went silent late"), show(r))
        r = res["late-silent-by-design"]
        expect("... but passes when its sound ends there by design (\"sound_ends\": 1.2): judged from 0.6 s",
               r["passed"] and r.get("late_at") == 0.6 and r.get("late_heard_at") is not None, show(r))
        r = res["late-unmeasured"]
        expect("a player whose sound is never measured late fails, saying so",
               only_silence(r, "its sound level late in the clip was never measured"), show(r))
        r = res["late-pause"]
        expect("a 3 s file silent from 1.2 s to 2.2 s, then heard again, passes: read on until heard",
               r["passed"] and (r.get("late_heard_at") or 0) >= 2.2 and r.get("late_reads", 0) > 1, show(r))
        r = res["late-faint"]
        expect(f"a file whose late sound peaks at -65 dB, below the {play_clips.AUDIBLE_PEAK:g} dB that can be "
               "heard, fails",
               only_silence(r, "its sound went silent late") and "-65.0 dB, below" in r["problems"][0], show(r))
        r = res["late-soft"]
        expect("... but at -55 dB it passes", r["passed"] and r.get("late_heard_at") is not None, show(r))
        r = res["control-silent-late"]
        expect("the silent-late control passes as a control (fails as expected) when its sound goes silent late",
               r["passed"] and r.get("control") == "silent_late", show(r))
        r = res["control-silent-late-heard"]
        expect("... but not when its sound is heard to the end (the control did not fail)",
               not r["passed"] and "control did not fail as expected (silent_late): it passed" in r["problems"],
               show(r))

        for name, at in (("end-silent-70", 2.1), ("end-silent-80", 2.4)):
            r = res[name]
            expect(f"a 3 s file heard late, then silent from {at:g} s to its end, fails: its sound stopped "
                   "before the end (not: went silent late, as it was heard after 1.8 s)",
                   only_silence(r, "its sound stopped before the end: ") and "every sample was zero" in r["problems"][0]
                   and r.get("late_heard_at") is not None and r.get("end_at") == 2.61
                   and r.get("end_quiet") is not None and abs(r["end_quiet"] - at) < 0.2, show(r))
        r = res["end-flat-80"]
        expect("... and so does one whose sound turns to one flat level from 2.4 s",
               only_silence(r, "its sound stopped before the end: ") and "stood flat" in r["problems"][0], show(r))
        r = res["end-faint-80"]
        expect("... and one whose sound falls to -65 dB from 2.4 s",
               only_silence(r, "its sound stopped before the end: ") and "-65.0 dB, below" in r["problems"][0],
               show(r))
        r = res["end-soft-80"]
        expect("... but at -55 dB it passes, heard to its end", r["passed"] and r.get("end_quiet") is None, show(r))
        r = res["end-silent-92"]
        expect("a 3 s file silent only from 2.76 s (a quiet ending) passes",
               r["passed"] and (r.get("end_quiet") or 0) >= 2.61, show(r))
        r = res["end-pause"]
        expect("a 3 s file silent from 2.2 to 2.6 s, then heard again, passes",
               r["passed"] and (r.get("late_last_heard") or 0) >= 2.6, show(r))
        r = res["end-silent-by-design"]
        expect("a 3 s file silent from 2.1 s by design (\"sound_ends\": 2.1) passes",
               r["passed"] and r.get("end_at") == 1.5, show(r))
        for name, lead in (("short-quiet-90-lead", 0.23), ("short-quiet-90-lead-0.1", 0.1)):
            r = res[name]
            expect(f"a 1 s file whose last 10% is quiet, its decoder {lead:g} s ahead of the position, passes: "
                   "its silent end is judged by the time of the sound (from about 0.9 s), not by the position "
                   "it was read at",
                   r["passed"] and r.get("end_line") == 0.87 and r.get("end_quiet_dec") is not None
                   and 0.87 <= (r.get("silent_by", 0) + r.get("heard_after", 0)) / 2 <= 0.93, show(r))
        r = res["short-lost-80"]
        expect("a 1 s file whose sound is lost from 0.8 s fails: its sound stopped before the end, silent by "
               "0.87 s of the sound",
               only_silence(r, "its sound stopped before the end: ") and r.get("silent_by") is not None
               and r["silent_by"] < 0.87, show(r))
        r = res["short-lost-80-lead"]
        expect("... and so does one whose decoder is 0.23 s ahead (lost before its late sound is judged, or after)",
               not r["passed"] and r["played"] > 0.9 and len(r["problems"]) == 1
               and r["problems"][0].startswith(("its sound stopped before the end: ", "its sound went silent late: ")),
               show(r))
        r = res["short-quiet-90-lead-no-count"]
        expect("... but a player that doesn't say how much it decoded is judged by the position (END_LEAD), "
               "which its decoder's 0.23 s lead puts before the line: it fails, as every short quiet tail did",
               only_silence(r, "its sound stopped before the end: ") and r.get("end_quiet_dec") is None, show(r))
        r = res["end-silent-80-no-count"]
        expect("... and so judged, a 3 s file lost from 2.4 s fails as before",
               only_silence(r, "its sound stopped before the end: ") and r.get("silent_by") is None
               and r.get("end_quiet") is not None and abs(r["end_quiet"] - 2.4) < 0.2, show(r))
        r = res["tiny-quiet-tail-lead"]
        expect("a 0.4 s file whose last 8% is quiet, its decoder 0.15 s ahead, so that every block read late is "
               "from that tail, passes, not judged late (a warning): a quiet block from where a quiet ending may "
               "begin says nothing of the late sound",
               r["passed"] and r.get("late_past_line", 0) >= 1
               and any(w.startswith("sound not judged late: each block read") for w in r["warnings"]), show(r))
        r = res["track-ends-85-silent-75"]
        expect("a 3 s file silent from 2.25 s whose sound track ends at 2.55 s, the position running on to 3 s, "
               "fails: the gap between position and sound is taken only while new sound comes, so the track's "
               "end doesn't push the silent end past the line",
               only_silence(r, "its sound stopped before the end: ") and r.get("silent_from") is not None
               and r["silent_from"] < 2.45 and (r.get("dec_behind") or 0) < 0.1, show(r))
        r = res["track-ends-75"]
        expect("a 3 s file whose sound track simply ends at 2.25 s, its last block heard to the end, the "
               "position running on to 3 s, fails: its sound track ended before 2.61 s (TRACK_TO_END)",
               only_silence(r, "its sound stopped before the end: its sound track ended at about 2.2")
               and r.get("sound_reach") is not None and r["sound_reach"] < 2.3, show(r))
        r = res["track-ends-97"]
        expect("... but one whose track ends at 2.91 s, a little before its picture, passes",
               r["passed"] and (r.get("sound_reach") or 0) >= 2.9, show(r))
        def track_end(r):
            return [p for p in r["problems"] if p.startswith("its sound stopped before the end: its sound track")]
        r = res["track-late-95-video"]
        expect("a 1 s video whose sound starts 0.25 s after its picture and ends at 0.95 s, its decoder 0.13 s "
               "ahead, passes the sound track's end: its sound output said where it was to its end (gapless-audio="
               "no), though the count, moved on by the gap it sees, falls short of 0.87 s",
               not track_end(r) and r.get("audio_pts_top") is not None and r["audio_pts_top"] >= 0.9
               and r.get("dec_last") is not None and r["dec_last"] + r.get("dec_behind", 0.0) < 0.87
               and stand_in_gapless("track-late-95-video") == "no", show(r))
        r = res["track-late-95-video-weak"]
        expect("... but with mpv's default gapless-audio, whose sound output stops saying where it is once its "
               "last sound is decoded, the same video fails: why the check plays with gapless-audio=no",
               len(track_end(r)) == 1 and (r.get("audio_pts_top") or 0) < 0.85, show(r))
        r = res["track-late-72-video"]
        expect("a 1 s video whose sound so starts late and ends at 0.72 s fails: its sound track ended before 0.87 s",
               len(track_end(r)) == 1 and r.get("sound_reach") is not None and r["sound_reach"] < 0.75, show(r))
        r = res["track-ends-80-video"]
        expect("... and so does one whose sound track simply ends at 0.8 s: its sound output, said to its end, "
               "goes no further",
               len(track_end(r)) == 1 and r.get("sound_reach") is not None and r["sound_reach"] < 0.83, show(r))
        # gapless-audio=no is for videos alone (play_clips.VIDEO_OPTIONS): on
        # a song it also moves when mpv says the file ended, and cut-off
        # songs then pass the 75% bar about twice as often.
        said = {name: stand_in_gapless(name) for name in res}
        songs = [name for name, r in res.items() if r["kind"] == "audio" and said[name] is not None]
        given = [name for name in songs if said[name] == "no"]
        expect("songs play with mpv's default gapless-audio, not the videos' gapless-audio=no: with it mpv says "
               "a song ended once its last sound has played, so a cut-off song's sound counts some 0.04 s more",
               len(songs) >= 20 and not given and said.get("track-ends-97") == "weak"
               and "gapless-audio=no" not in play_clips.BASE_OPTIONS,
               f"{len(songs)} songs, {len(given)} played with gapless-audio=no: {given[:5]}")
        own = [name for name, r in res.items() if r["kind"] == "video" and said[name] is not None
               and name != "track-late-95-video-weak"]
        expect("... and every video plays with it",
               len(own) >= 4 and all(said[name] == "no" for name in own),
               str({name: said[name] for name in own}))
        r = res["control-silent-end"]
        expect("the silent-end control passes as a control (fails as expected) when its sound stops before the end",
               r["passed"] and r.get("control") == "silent_end", show(r))
        r = res["control-silent-end-heard"]
        expect("... but not when its sound is heard to the end",
               not r["passed"] and "control did not fail as expected (silent_end): it passed" in r["problems"],
               show(r))
        r = res["control-silent-end-early"]
        expect("... nor when its sound is lost so early that the rule that it is heard late catches it",
               not r["passed"] and r["problems"][0].startswith("control did not fail as expected (silent_end)")
               and "its sound went silent late" in r["problems"][0], show(r))
        r = res["control-silent-late-at-end"]
        expect("the silent-late control does not pass by a silent end alone (from 2.1 s of 3): that is "
               "the other rule's",
               not r["passed"] and r["problems"][0].startswith("control did not fail as expected (silent_late)")
               and "its sound stopped before the end" in r["problems"][0], show(r))
        r = res["start-silent-0.84"]
        expect("a 3 s file silent for its first 0.84 s, then heard to its end, fails: its sound started late",
               only_silence(r, "its sound started late: ") and r.get("start_heard_at") is not None, show(r))
        r = res["start-silent-0.2"]
        expect("... but one silent only for its first 0.2 s (a decoder's priming) passes",
               r["passed"], show(r))
        r = res["start-silent-by-design"]
        expect("a 3 s file silent to 1 s by design (\"sound_starts\": 1.0) passes",
               r["passed"] and r.get("start_at") == 1.5, show(r))
        r = res["control-silent-start"]
        expect("the silent-start control passes as a control (fails as expected) when its sound starts late",
               r["passed"] and r.get("control") == "silent_start", show(r))
        r = res["control-silent-start-heard"]
        expect("... but not when its sound is heard from its start",
               not r["passed"] and "control did not fail as expected (silent_start): it passed" in r["problems"],
               show(r))

        r = res["decoder-as-listed"]
        expect("a file whose sound must go to one decoder (audio_decoder) passes when that decoder plays it",
               r["passed"] and r.get("decoder_audio") == "dts", show(r))
        r = res["decoder-not-listed"]
        expect("... and fails, played whole, when another decoder plays it (a DTS CD's WAV taken for plain CD audio)",
               not r["passed"] and any("decoded as pcm_s16le, not dts" in p for p in r["problems"]), show(r))

        r = res["slow-open-lag"]
        expect("a player that answers nothing for 3 s before any position, then plays the whole "
               "file with its position lagging 0.5 s, passes (the stall before playing doesn't count)",
               r["passed"] and r["played"] < 0.75 and r.get("stuck_before_playing", 0) > play_clips.STALL_BUDGET
               and r.get("stuck", 99) < 0.5, show(r))

        r = res["slow-open-stop"]
        expect("... but one that then stops 0.05 s into the file fails: the stall before is no playing time",
               not r["passed"] and any("ended too soon" in p for p in r["problems"]), show(r))

        r = res["slow-open-slow-answers-stop"]
        expect("... also when each answer takes 0.1 s (as on a busy machine), longer in all than the 0.05 s "
               "it plays: it still shows a position before it stops",
               not r["passed"] and any("ended too soon" in p for p in r["problems"]), show(r))

        r = res["slow-open-3s-stall-stop"]
        expect("... and one that then answers nothing for 3 s on the request that first sees a position, "
               "then stops 0.05 s in, fails (that round is in the playing time)",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["no-pos-stall"]
        expect("a player that never shows a position, answers nothing for 3 s, then plays the whole file, "
               "fails: every stall counts from the app's start",
               not r["passed"] and any("answered nothing" in p for p in r["problems"]), show(r))

        r = res["drain"]
        expect("a player that plays out the last 0.75 s without answering, and quits, passes",
               r["passed"] and r["played"] < 0.75, show(r))

        r = res["slow-answers-drain"]
        expect("... also when each answer takes 0.15 s (as on a busy machine), so the file is past "
               "0.25 s before its sound decoder is read: the decoder is still seen",
               r["passed"] and r["played"] < 0.75 and r.get("decoder_audio") == "flac", show(r))

        r = res["later-1s-stall-stop"]
        expect("a player that answers its first request, then nothing for 1 s (standing still), then stops "
               "0.4 s into a 1 s file and says it ended, fails: a later stall is no playing time either",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("frozen", 0) >= 0.8, show(r))

        r = res["later-2.3s-stall-stop"]
        expect("... and so does one stuck 2.3 s (under the stall budget) on a later position request, "
               "that then stops 0.05 s in",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("frozen", 0) >= 2.1, show(r))

        r = res["drain-answered"]
        expect("a player that plays out the last 0.75 s, then answers that the file is gone, and quits, "
               "passes (as mpv does at the end of TTA and WavPack files)",
               r["passed"] and r["played"] < 0.75 and r.get("frozen") == 0
               and r.get("after_last_position", 0) > 0.5, show(r))

        r = res["stall-plays-drain-answered"]
        expect("a player that answers nothing for 0.5 s while it plays on (its position moves on across it), "
               "then plays out the end that way, passes: only a stall the position doesn't cover counts",
               r["passed"] and r["played"] < 0.75 and r.get("frozen", 1) < 0.1, show(r))

        r = res["frozen-then-playing-stall-stop"]
        expect("a player that answers its first request, then nothing for 1.5 s (standing still), then "
               "nothing for 0.4 s while it plays on, then stops 0.45 s into a 1 s file, fails: the 0.4 s "
               "it played counts once for the two stalls before the next position, not once for each",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("frozen", 0) >= 1.2, show(r))

        for name, what in (("mid-1.5s-stall-gone", "says the file is gone"),
                           ("mid-1.5s-stall-quits", "answers nothing more")):
            r = res[name]
            expect(f"a player that stands still 1.5 s about 0.2 s into a 1 s file, then {what} and quits, "
                   "fails: with 0.8 s of the file left, its last 1.5 s can't all have been playing",
                   not r["passed"] and any("after the last position" in p for p in r["problems"]), show(r))

        r = res["early-2.3s-stall-gone"]
        expect("... and so does one that stands still 2.3 s (under the stall budget) at the start, "
               "then says the file is gone and quits (or, if a slow answer before it took the stalls "
               "past the stall budget, fails for that)",
               not r["passed"] and any("after the last position" in p or "answered nothing" in p
                                       for p in r["problems"]), show(r))

        for name, what in (("hold-1.5s", "1.5 s about 0.2 s into a 1 s file"),
                           ("hold-3s", "3 s about 0.2 s in"), ("early-hold-1s", "1 s about 0.05 s in")):
            r = res[name]
            expect(f"a player that keeps answering at once while its position stands still {what}, "
                   "then says the file ended and quits, fails: the position fell behind real time "
                   "(it passed, the position being read until the end)",
                   not r["passed"] and any("ended too soon" in p for p in r["problems"])
                   and r.get("held", 0) > 0.3, show(r))

        for name, what in (("late-hold-3s-clip", "stands still 3 s at 0.5 s of a 3 s file while it keeps "
                                                 "answering, then says the file ended"),
                           ("hold-quiet-3s-clip", "stands still 1.5 s at 0.2 s of a 3 s file while it keeps "
                                                  "answering, then answers nothing for 0.3 s and says the file "
                                                  "ended")):
            r = res[name]
            expect(f"a player that {what}, fails: on a 1 s file the 0.35 s its position may trail by took it "
                   "over the bar, but not on the 3 s the sound samples last",
                   not r["passed"] and any("ended too soon" in p for p in r["problems"])
                   and r.get("held", 0) > 0.3, show(r))

        r = res["quiet-2s-3s-clip"]
        expect("a player that shows 0.6 s of a 3 s file, then stands still answering nothing for 2 s (under "
               "the stall budget, and under the 2.4 s left) and says the file ended, fails: mpv plays out "
               "no more than about a block that way",
               not r["passed"] and any("after the last position" in p for p in r["problems"]), show(r))

        for name, what in (("plays-3s-clip", "plays a 3 s file to its end"),
                           ("end-drain-3s-clip", "plays a 3 s TTA file, says it ended 1.05 s before its end, and "
                                                 "plays that out answering nothing (mpv with a TTA file's last "
                                                 "frame)"),
                           ("lag-3s-clip", "plays a 3 s file with its position 0.8 s behind"),
                           ("tta-frame-3s-clip", "plays a 3 s TTA file, its position standing still 1.2 s at "
                                                 "1 s, then plays out the last 0.8 s answering nothing (mpv's "
                                                 "order with a TTA file's frames)")):
            r = res[name]
            expect(f"a player that {what}, passes", r["passed"], show(r))

        r = res["tta-frame-6s-clip"]
        expect("a player that plays a 6 s TTA file, its position standing still 1.2 s at 4 s, then plays out "
               "the last 1 s answering nothing, passes", r["passed"], show(r))

        r = res["tta-playout-6s-clip"]
        expect("... and one whose position stands still at 3.5 s while it plays to 4.75 s, then plays out the "
               "last 1.25 s answering nothing (TTA's frame and 0.2 s: its own play-out allowance, not other "
               "files' 0.5 s; never seen past the bar, it is judged by that tail)", r["passed"], show(r))

        r = res["flac-frame-3s-clip"]
        expect("... but the same as a FLAC file fails: its position stood still longer than FLAC's blocks",
               not r["passed"] and any("ended too soon" in p for p in r["problems"]), show(r))

        for name, what in (("hold-quiet-tta-6s-clip", "1.45 s of a 6 s TTA file"),
                           ("hold-quiet-wavpack-4s-clip", "1.04 s of a 4 s WavPack file"),
                           ("hold-quiet-alaw-4s-clip", "1.02 s of a 4 s A-law WAV file"),
                           ("hold-quiet-flac-3s-clip", "0.74 s of a 3 s FLAC file")):
            r = res[name]
            expect(f"a player seen only up to {what} (0.06 s short of where it first passes, about a "
                   "quarter), that then stands still while it answers for about as long as its position "
                   "may fall behind, then answers nothing for about as long as it may play out, and says "
                   "the file ended, fails: the slack of each kind of clip is about a quarter of it (on 3 s "
                   "clips such a TTA player passed from 0.05 s, and a FLAC one from 0.25 s)",
                   not r["passed"] and any("ended too soon" in p or "after the last position" in p
                                           for p in r["problems"]), show(r))

        r = res["hold-plays"]
        expect("a player whose position stands still 0.5 s about 0.2 s into the file while it plays on, "
               "then catches up and plays to the end, passes (as mpv's does on audio for up to a block)",
               r["passed"] and r.get("held", 1) < 0.1, show(r))

        r = res["end-hold-plays"]
        expect("a player whose position stands still at 0.5 s for the rest of the file while it plays it "
               "out answering, then says the file ended, passes (a position a block behind at the end)",
               r["passed"] and r["played"] < 0.75, show(r))

        # Only how far they played: the stand-in draws no picture.
        def played_problems(r):
            return [p for p in r["problems"] if "played only" in p or "ended too soon" in p]

        r = res["held-watch-pictures"]
        expect("a video whose watch was held up past its last pictures (as on a busy machine), and that "
               "played to its end, is seen playing that far by the positions mpv sent of itself",
               not played_problems(r) and r["played"] >= 0.75 and r.get("played_polled", 1) < 0.75, show(r))

        for name, what in (("held-watch-pictures-stop", "with its watch held up the same way"),
                           ("pictures-stop", "read as usual")):
            r = res[name]
            expect(f"a video that stops after its picture at 0.67 s of 1 s and says it ended, {what}, "
                   "fails: no position past the bar ever came",
                   any("played only" in p for p in played_problems(r)) and r["played"] < 0.75, show(r))

        r = res["end-drain-answered"]
        expect("a player that says the file ended, then plays out the last 0.75 s answering nothing, then "
               "answers that the file is gone, and quits, passes (mpv's own order at the end of a file)",
               r["passed"] and r["played"] < 0.75 and r.get("quit_after_end") is not None, show(r))

        r = res["end-drain-slow-quit"]
        expect("... also when the app then takes 1.2 s to quit while its player answers with no file "
               "(it saves its settings to a busy disk first): the quit is no playing time, and no tail",
               r["passed"] and r["played"] < 0.75 and r.get("quit_after_end", 0) >= 1.0
               and r.get("after_last_position", 9) < 1.0, show(r))

        r = res["plays-slow-quit"]
        expect("a player that plays the whole file, in an app that then takes 1.2 s to quit, passes",
               r["passed"] and r.get("quit_after_end", 0) >= 1.0, show(r))

        r = res["end-drain-slow-answers-quit"]
        expect("... and when its player answers 1 s late, again and again, through a 3 s quit: once the "
               "file has ended, a slow answer holds up no playing, so it doesn't count against the "
               "stall budget",
               r["passed"] and r.get("stuck", 9) < 1.0 and r.get("quit_after_end", 0) >= 2.5, show(r))

        r = res["early-eof-plays"]
        expect("a player that says the file ended 0.2 s into it, then plays on to the end and quits, passes: "
               "the positions after it show that it played on",
               r["passed"] and r.get("quit_after_end") is None and r.get("playing_time", 0) >= 0.9, show(r))

        r = res["stop-slow-quit"]
        expect("a player that stops after 0.4 s of a 1 s file and says it ended, in an app that then takes "
               "0.8 s to quit while its player answers with no file, fails: the playing time ends at the "
               "player's first answer after the end, not at the quit (to the quit, it passed)",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("quit_after_end", 0) >= 0.7, show(r))

        # Played on its own, after the batch (see there): its playing time
        # must reach 0.9 s by itself, so a start counted late fails it.
        r = res["short-plays"]
        expect("a player that shows no position, then says at 0.5 s that playback has started and the "
               "file ended, plays out the whole 1 s answering nothing, and quits, passes (mpv with a short "
               "song it queues whole)",
               r["passed"] and r["played"] == 0.0 and r.get("playing_time", 0) >= 0.9
               and r.get("plays") == 1, show(r) + f", start unseen {r.get('start_unseen')}")

        r = res["short-stop"]
        expect("... but one that plays out only 0.4 s fails: with no position seen, the playing time "
               "starts when playback starts, not at the app's start (from there, it passed)",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("playing_time", 9) < 0.6, show(r))

        r = res["held-once-short-plays"]
        expect("... and the whole 1 s with the watch held up 1.3 s across all of it, on its first play, "
               "fails that play and passes the next: nothing shows when within the hold it played",
               r["passed"] and r.get("plays") == 2, show(r))

        r = res["held-once-short-stop"]
        expect("... and the 0.4 s with the watch held up 1 s across all of it fails, held or not "
               "(from the earliest its start can have come, the hold counted, and it passed)",
               not r["passed"] and any("ended too soon" in p for p in r["problems"]), show(r))

        r = res["garble"]
        expect("an answer that isn't JSON fails, naming the lost watch",
               not r["passed"] and any(p.startswith("lost the watch") for p in r["problems"]), show(r))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if FAILURES:
        print(f"\n{len(FAILURES)} case(s) failed: {', '.join(FAILURES)}")
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
