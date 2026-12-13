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
  its own after the batch, as the other stops at about 0.4 s are.
- stand-in-stall-gone: a stall then ends the file: the stalled request is
  answered "property unavailable" (with stand-in-stall-gone=quiet, not
  answered at all), mpv's end-file is sent, and it quits, as mpv does
  after it plays out the end of a file. With stand-in-stall=0 ten times
  then 1.5: stands still 1.5 s about 0.2 s into the file, then says it
  ended. Must fail, both ways: with 0.8 s of the file left, the 1.5 s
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

With none, it plays the file and must pass.

The check's own watch can be held up too (play_clips.play_clip's
hold_watch: once, right after it asks for the first position, it stops for
that long, as a busy machine can stop it, while the stand-in answers at once
and plays on):
- held 1.3 s on the first try, with a stand-in that plays the whole file:
  the answer is read 1.3 s late, after the file has ended, so that try
  fails "ended too soon" (the wait counts as the player stuck). Must pass,
  on the second try, and say that it was played again. (Once in 60 runs at
  12 self-tests at once on 2 busy cores, the plain case read its first
  answer 1.4 s late and failed.)
- held 1.3 s on every try, with stand-in-stall=1 and stand-in-stop=0.4 (a
  player stuck on its first answer, then stopped short): must fail, after
  every try: being played again lets no try pass that its own watch fails.
- held 2 s on the first try, at the first look that finds no answer once
  a position was shown, with stand-in-drain=0.75 (no answer while it
  plays out the rest, then it quits): the watch sees the quit 2 s late,
  with its request still unanswered, so that try fails (gone on 2 s after
  the last position, with at most 0.75 s left). Must pass, on the second
  try.
- held 0.3 s on the first try, with stand-in-stop=0.05 and
  stand-in-stop-once (it stops early on its first run only): that try
  misses 0.65 s, more than the watch was held up, so the hold-up can't
  explain it. Must fail, on the first try, not be played again (replayed
  after any hold-up, it passed on the second).
- stand-in-stall=1 with stand-in-stop=0.4 and stand-in-chatter (it sends
  events all the while it answers nothing): the player's own silence is
  not this script held up. Must fail, with no hold-up near 1 s counted
  (counted, as 0.96 s, it was played again).

Usage: play_clips_test.py     (exit 0 when every case holds)
"""

import concurrent.futures
import os
import shutil
import stat
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import play_clips  # noqa: E402

FAILURES = []

STAND_IN = r'''
import json, socket, sys, time

opts = {}
args = sys.argv[1:]
for i, a in enumerate(args):
    if a == "--mpv-option" and i + 1 < len(args):
        k, _, v = args[i + 1].partition("=")
        opts[k] = v
DURATION = 1.0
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
# stand-in-stop-once=PATH: stops early (stand-in-stop) only on the first run,
# the one that finds no file at PATH; later runs play the whole file.
if "stand-in-stop-once" in opts:
    import os
    if os.path.exists(opts["stand-in-stop-once"]):
        end = DURATION
    else:
        open(opts["stand-in-stop-once"], "w").close()
stall_no = 0            # stalls so far (stand-in-stall-plays-at)
# stand-in-hold=AT,SECONDS: once the file reaches AT, its position stands
# still there for SECONDS while every request is answered at once.
hold = [float(t) for t in opts["stand-in-hold"].split(",")] if "stand-in-hold" in opts else None
hold_from = None        # when the position first stood still at hold[0]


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
    return max(0.0, now - started - paused_for)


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


while True:
    check_hold()
    if hold_from is not None and time.monotonic() - hold_from >= hold[1] and hold[1] >= 0:
        if "stand-in-hold-plays" not in opts:
            # Stood still all that time: says the file ended, and quits.
            send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
            print("End of the list: every file played to its end", flush=True)
            sys.exit(0)
        hold[1] = -1    # played on meanwhile: the position catches up
    if started is not None and position() >= end:
        send(json.dumps({"event": "end-file", "reason": "eof"}).encode() + b"\n")
        print("End of the list: every file played to its end", flush=True)
        sys.exit(0)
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
    if "stand-in-hang" in opts:
        time.sleep(3600)
    if "stand-in-drain" in opts and started is not None and decoder_read \
            and position() >= DURATION - float(opts["stand-in-drain"]):
        time.sleep(max(0.0, end - position()))   # plays it out, answering nothing
        if "stand-in-drain-answer" in opts:
            # As mpv does: once its queue has played out, it answers, but
            # the file is gone, and the app quits.
            send(json.dumps({"request_id": req["request_id"], "error": "property unavailable"}).encode() + b"\n")
        continue
    if stalls and answer_first > 0:
        answer_first -= 1
        if started is None:
            started = held_at = time.monotonic()
        time.sleep(answer_delay)
    elif stalls:
        if held_at is not None:
            # The file starts playing at the stall (and stands still in it).
            paused_for += time.monotonic() - held_at
            held_at = None
        # Playback stands still while the player answers nothing (mpv's
        # core is stuck), so the stall is no playing time.
        took = stalls.pop(0)
        if "stand-in-chatter" in opts:
            # Sends events all the while it answers nothing.
            stop_at = time.monotonic() + took
            while time.monotonic() < stop_at:
                send(b'{"event": "audio-reconfig"}\n')
                time.sleep(0.02)
        else:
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
        pos = hold[0] if hold_from is not None and hold[1] >= 0 else max(0.0, position() - LAG)
        values = {"time-pos": pos, "idle-active": False, "pause": paused_at is not None,
                  "audio-params": {"format": "floatp", "samplerate": 44100, "channel-count": 2},
                  "audio-codec-name": "flac"}
        if cmd[1] == "time-pos" and no_pos > 0:
            no_pos -= 1
            reply["error"] = "property unavailable"
        elif cmd[1] in values:
            reply["data"] = values[cmd[1]]
        else:
            reply["error"] = "property unavailable"
    elif cmd[:2] == ["set_property", "pause"]:
        if cmd[2] and paused_at is None:
            paused_at = time.monotonic()
        elif not cmd[2] and paused_at is not None:
            paused_for += time.monotonic() - paused_at
            paused_at = None
    if cmd[:2] == ["get_property", "audio-codec-name"] and "data" in reply:
        decoder_read = True
    if opening and cmd[:2] == ["get_property", "time-pos"] and "data" in reply:
        opening = False   # the file plays on from the position shown
        if held_at is not None:
            paused_for += time.monotonic() - held_at
            held_at = None
    send(json.dumps(reply).encode() + b"\n")
'''


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     | " + detail.replace("\n", "\n     | "))


def main():
    if play_clips.IS_WINDOWS:
        print("skipped: on Windows the app's player is reached through a named pipe")
        return 0
    work = tempfile.mkdtemp(prefix="vp-play-clips-test-")
    try:
        app = os.path.join(work, "VideoPlayer")
        with open(app, "w", encoding="utf-8") as f:
            f.write("#!" + sys.executable + " -I\n" + STAND_IN)
        os.chmod(app, os.stat(app).st_mode | stat.S_IXUSR)
        clips = os.path.join(work, "clips")
        out = os.path.join(work, "out")
        os.makedirs(clips)
        for d in ("logs", "frames", "window"):
            os.makedirs(os.path.join(out, d))
        with open(os.path.join(clips, "song.flac"), "wb") as f:
            f.write(b"fLaC")   # never read: the stand-in plays nothing
        play_clips.APP_ENV["VP_SETTINGS_DIR"] = os.path.join(out, "app-settings")

        def play(name, options, timeout=30.0, hold_watch=()):
            clip = {"name": name, "file": "song.flac", "kind": "audio", "container": "flac",
                    "video_codec": "", "audio_codec": "flac", "duration": 1.0,
                    "display_w": 0, "display_h": 0}
            r = play_clips.play_clip(app, clip, clips, out, options, timeout, 0.75, hold_watch)
            play_clips.add_warnings(r)
            return r

        def show(r):
            return (f"passed {r['passed']}, problems {r['problems']}, warnings {r['warnings']}, "
                    f"played {r['played']:.2f}, exit {r['exit_code']}, {r['seconds']} s, "
                    f"slowest answer {r.get('slowest_answer')}, stuck {r.get('stuck')} "
                    f"(before playing {r.get('stuck_before_playing')}), "
                    f"waits {r.get('long_waits')}, this script held up {r.get('watch_held')}, "
                    f"tries {r.get('tries')} (before: {r.get('earlier_tries')}), playing time {r.get('playing_time')} "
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

        # Every case plays at once in this process, each app's player on a
        # socket of its own: the path came from a hash of the case's name,
        # cut to 5 digits, and two names shared one about once in 650 runs.
        a, b = play_clips.ipc_path_for("song"), play_clips.ipc_path_for("song")
        expect("every clip played gets a player socket of its own, even under the same name",
               a != b, f"both {a}" if a == b else f"{a} and {b}")

        # Every case at once: they are almost all waiting (two of them 11 s
        # of it), so together they take as long as the longest one.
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
                 "slow-open-lag": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-lag=0.5"], 30.0),
                 "slow-open-stop": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-stop=0.05"], 30.0),
                 "slow-open-slow-answers-stop": (["stand-in-no-pos=1", "stand-in-stall=3", "stand-in-answer-delay=0.1",
                                                  "stand-in-stop=0.05"], 30.0),
                 "slow-open-3s-stall-stop": (["stand-in-no-pos=1", "stand-in-stall=3,0,0,3",
                                              "stand-in-stop=0.05"], 30.0),
                 "no-pos-stall": (["stand-in-no-pos=999", "stand-in-stall=3"], 30.0),
                 "drain": (["stand-in-drain=0.75"], 30.0),
                 "slow-answers-drain": (["stand-in-drain=0.75", "stand-in-answer-delay=0.15"], 30.0),
                 "later-2.3s-stall-stop": (["stand-in-stall-after=3", "stand-in-stall=2.3",
                                            "stand-in-stop=0.05"], 30.0),
                 "drain-answered": (["stand-in-drain=0.75", "stand-in-drain-answer"], 30.0),
                 "stall-plays-drain-answered": (["stand-in-stall=0,0.5", "stand-in-stall-plays",
                                                 "stand-in-drain=0.3", "stand-in-drain-answer"], 30.0),
                 "mid-1.5s-stall-gone": (["stand-in-stall=" + "0," * 10 + "1.5", "stand-in-stall-gone"], 30.0),
                 "mid-1.5s-stall-quits": (["stand-in-stall=" + "0," * 10 + "1.5", "stand-in-stall-gone=quiet"], 30.0),
                 "early-2.3s-stall-gone": (["stand-in-stall=0,0,0,2.3", "stand-in-stall-gone"], 30.0),
                 "hold-plays": (["stand-in-hold=0.2,0.5", "stand-in-hold-plays"], 30.0),
                 "end-hold-plays": (["stand-in-hold=0.5,0.6", "stand-in-hold-plays"], 30.0),
                 "garble": (["stand-in-garble"], 30.0)}
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(cases)) as pool:
            runs = {name: pool.submit(play, name, *case) for name, case in cases.items()}
            runs["held-watch-plays"] = pool.submit(play, "held-watch-plays", [], 30.0, [1.3])
            runs["held-watch-drain"] = pool.submit(play, "held-watch-drain", ["stand-in-drain=0.75"], 30.0,
                                                   [(2.0, True)])
        res = {name: run.result() for name, run in runs.items()}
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
        res["stop"] = play("stop", ["stand-in-stop=0.4"])
        res["slow-first-answer-stop"] = play("slow-first-answer-stop", ["stand-in-stall=1", "stand-in-stop=0.4"])
        res["later-1s-stall-stop"] = play("later-1s-stall-stop", ["stand-in-stall=0,1", "stand-in-stop=0.4"])
        # Stood still while answering, then said the file ended: their
        # playing time is short by far more than the plain stop's (above).
        for name, at, secs in (("hold-1.5s", 0.2, 1.5), ("hold-3s", 0.2, 3), ("early-hold-1s", 0.05, 1)):
            res[name] = play(name, [f"stand-in-hold={at},{secs}"])
        # Played on their own too: they stop early, as the ones above.
        res["held-watch-small-flaky-stop"] = play(
            "held-watch-small-flaky-stop",
            ["stand-in-stop=0.05", "stand-in-stop-once=" + os.path.join(work, "stopped-once")], 30.0, [0.3])
        res["chatter-stall-stop"] = play("chatter-stall-stop",
                                         ["stand-in-stall=1", "stand-in-stop=0.4", "stand-in-chatter"])
        res["held-watch-stall-stop"] = play("held-watch-stall-stop", ["stand-in-stall=1", "stand-in-stop=0.4"],
                                            30.0, [1.3] * play_clips.MAX_TRIES)
        res["frozen-then-playing-stall-stop"] = play("frozen-then-playing-stall-stop", [
            "stand-in-stall=0,1.5,0.4", "stand-in-stall-plays-at=2", "stand-in-stop=0.45"])

        def unasked(warnings):
            # Played again because this script was held up (a busy machine):
            # said, as it should be, but no fault of the player's.
            return [w for w in warnings if not w.startswith("played again")]

        r = res["plays"]
        expect("a file that plays to its end passes", r["passed"] and not unasked(r["warnings"]), show(r))

        r = res["held-watch-plays"]
        expect("... also when the check's own watch is held up 1.3 s right after it asks for the first "
               "position, so it reads the answer after the file has ended: played again, it passes, "
               "and says so",
               r["passed"] and r.get("tries", 1) >= 2 and not unasked(r["warnings"])
               and max(r["earlier_tries"][0]["watch_held"]) >= 1.0
               and any(w.startswith("played again") for w in r["warnings"]), show(r))

        r = res["held-watch-drain"]
        expect("... and so does a player that plays out the last 0.75 s without answering, then quits, "
               "when the watch is held up 2 s with that request in flight and sees the quit late",
               r["passed"] and r.get("tries", 1) >= 2 and not unasked(r["warnings"])
               and max(r["earlier_tries"][0]["watch_held"]) >= 1.5, show(r))

        r = res["held-watch-stall-stop"]
        expect("a player stuck 1 s on its first answer that then stops 0.4 s into a 1 s file still fails "
               "when the check's watch is held up on every try (each try is judged by every rule)",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and r.get("tries") == play_clips.MAX_TRIES, show(r))

        r = res["held-watch-small-flaky-stop"]
        expect("a player that stops 0.05 s into a 1 s file on its first run only fails, on that run, when "
               "the watch is held up 0.3 s: a hold-up shorter than the miss can't explain it, so the clip "
               "is not played again",
               not r["passed"] and r.get("tries") == 1 and any("ended too soon" in p for p in r["problems"])
               and sum(r.get("watch_held") or []) >= 0.2, show(r))

        r = res["chatter-stall-stop"]
        expect("a player stuck 1 s that sends events all the while, then stops 0.4 s in, fails, and its "
               "silence is not taken for this script held up",
               not r["passed"] and any("ended too soon" in p for p in r["problems"])
               and max([h for t in [r] + (r.get("earlier_tries") or []) for h in t.get("watch_held") or []],
                       default=0) < 0.6, show(r))

        r = res["stall"]
        expect("a player that answers nothing for 11 s, then plays the whole file, passes",
               r["passed"] and r["played"] >= 0.75, show(r))
        expect("... and its 11 s are not taken for this script held up: it looked all the while, "
               "and found nothing", max(r.get("watch_held") or [0]) < 5, show(r))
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

        r = res["hold-plays"]
        expect("a player whose position stands still 0.5 s about 0.2 s into the file while it plays on, "
               "then catches up and plays to the end, passes (as mpv's does on audio for up to a block)",
               r["passed"] and r.get("held", 1) < 0.1, show(r))

        r = res["end-hold-plays"]
        expect("a player whose position stands still at 0.5 s for the rest of the file while it plays it "
               "out answering, then says the file ended, passes (a position a block behind at the end)",
               r["passed"] and r["played"] < 0.75, show(r))

        # Played again only for a failure that may be this script's own.
        wrong = [f"{name}: {t}" for name, r in res.items() for t in r.get("earlier_tries") or []
                 if not t["watch_held"] or not all(p.startswith(play_clips.WATCH_JUDGED) for p in t["problems"])]
        expect("a clip is played again only after a try that failed for when answers were read, "
               "while this script was held up", not wrong, "; ".join(wrong))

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
