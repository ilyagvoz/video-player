#!/usr/bin/env python3
"""Quits the real app while it still counts a file's length, and times the exit.

The player counts an MP3's frames (and an AVI's chunks, a RealAudio file's
packets, a Motion JPEG file's pictures) in the background to find its true
length; on a big file on a slow drive that takes seconds or minutes. Before
pull request #124 the app's exit waited for the count to end (Qt waits for
its global thread pool as the app closes): closing the player in the middle
of a 2-hour MP3 on a slow drive took 6 s, of a big AVI 28 s. Now closing
stops the count at its next step. The unit tests prove that on the player
object; this check proves it on the whole app, as the person runs it, on
the computer it runs on (process teardown and file reading differ between
Linux, Windows and macOS).

How: the app plays an MP3 whose frames take long to count. The sample is
small (tests/data/vbr_noxing.mp3, 462 frames), so VP_TEST_COUNT_PAUSE_US
makes the count wait 50 ms at each frame, as a slow drive would: counted to
the end it takes 23 s, on any computer. mpv's own "end" option ends the
file after 5 s of playing, and --exit-on-end then quits the app (the same
QApplication exit as the Quit menu item or closing the window), with the
count about a fifth of the way through. (After 2 s, a computer kept busy by
other programs sometimes had not started the count yet: 3 of 30 runs beside
four busy processes. The count starts once the app has read mpv's answers
about the file, and says so: "mpv: counting the length of ...".) The check
passes when:
  - the app exits within the limit (default 5 s) of the moment mpv logs
    the file's end, with exit code 0;
  - the app says it stopped counting because the player closed (its line
    "mpv: stopped counting the length of ...: the player closed"): so the
    count really was running at the quit, and the quit stopped it.
With the stop broken, the exit waits about 17 s for the count, and the
"stopped" line is missing.

An app from before pull request #134 has no VP_TEST_COUNT_PAUSE_US: it counts
this small file at full speed, so there is no count left to stop at the
quit, and the check says nothing about its quit. Its output has its own
"mpv: " lines but no "Length counts:" line, and the check names that first,
before the exit code, the timing and the frame count, so such a run never
reads as a broken quit (nor passes). An app whose own lines don't reach the
output at all gets its own message, after the exit code and the timing.

The limit: with the stop working, the app exits 0.05-0.3 s after the file's
end on Linux (Xvfb) and under Wine; the count's own stop takes at most one
50-ms step; under heavy load the exit took up to 1.7 s. 5 s leaves room for
a slow computer's teardown (mpv, the video output, an antivirus look at the
exit), and stays under a third of the 17 s that a count left running would
hold the exit. The PC check kit's step
(check-windows-installer.ps1) has the same rules and numbers.

Usage:
  quit_during_count.py --app PATH --file MP3 --work DIR
                       [--launcher CMD]... [--mpv-option NAME=VALUE]...
                       [--limit SECONDS] [--pause-us US] [--windows-paths]
                       [--no-app-output]
  --launcher       put this before the app (repeatable), e.g. wine
  --windows-paths  give the app Windows paths (Z:\\...), for an app under Wine
  --no-app-output  don't require the app's own lines (counting, stopped): for
                   the Wine test build, whose messages reach no output; the
                   timing and the exit code are still checked
Exit code 0 on PASS, 1 on FAIL, 2 on a usage error.
"""

import argparse
import os
import shutil
import subprocess
import sys
import time

FRAMES = 462          # in tests/data/vbr_noxing.mp3
END_MARKERS = ("EOF code:", "finished playback")   # mpv's log, at the file's end
STOPPED = "mpv: stopped counting the length of"


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--app", required=True)
    ap.add_argument("--file", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--launcher", action="append", default=[])
    ap.add_argument("--mpv-option", action="append", default=[])
    ap.add_argument("--limit", type=float, default=5.0)
    ap.add_argument("--pause-us", type=int, default=50000)
    ap.add_argument("--play", type=float, default=5.0, help="seconds played before the file ends")
    ap.add_argument("--windows-paths", action="store_true")
    ap.add_argument("--no-app-output", action="store_true")
    a = ap.parse_args()
    if a.pause_us <= 0:
        ap.error("--pause-us must be above 0: without the pause the count is too quick to quit during")

    shutil.rmtree(a.work, ignore_errors=True)
    os.makedirs(a.work)
    clip = os.path.join(a.work, "count-me.mp3")
    shutil.copyfile(a.file, clip)
    mpv_log = os.path.join(a.work, "mpv.log")
    out = os.path.join(a.work, "app-output.txt")

    def arg_path(p):
        p = os.path.abspath(p)
        return "Z:" + p.replace("/", "\\") if a.windows_paths else p

    env = dict(os.environ)
    env.update({
        "VP_TEST_COUNT_PAUSE_US": str(a.pause_us),
        "VP_SETTINGS_DIR": arg_path(os.path.join(a.work, "settings")),
        "QT_FORCE_STDERR_LOGGING": "1",
        # The system's media keys and panel stay with the person's own
        # player (src/main.cpp).
        "VP_NO_SYSTEM_MEDIA_KEYS": "1",
    })
    if a.windows_paths:
        env["WINEDEBUG"] = env.get("WINEDEBUG", "-all")
    cmd = a.launcher + [a.app, "--exit-on-end", "--mpv-option", "ao=null",
                        "--mpv-option", "end=%g" % a.play,
                        "--mpv-option", "log-file=" + arg_path(mpv_log)]
    for o in a.mpv_option:
        cmd += ["--mpv-option", o]
    cmd.append(arg_path(clip))
    full = FRAMES * a.pause_us / 1e6
    print("Counted to the end, this file's frames take %.0f s (%d frames, %d ms a frame)."
          % (full, FRAMES, a.pause_us // 1000))
    print("Running:", " ".join(cmd))

    with open(out, "wb") as o:
        t_start = time.monotonic()
        p = subprocess.Popen(cmd, stdout=o, stderr=subprocess.STDOUT, env=env, stdin=subprocess.DEVNULL)
        t_end = None
        t_look = t_start   # the last look at mpv's log that found no end
        # Until mpv logs the file's end (the app quits right after it).
        while time.monotonic() - t_start < 60 and p.poll() is None:
            if any(m in read(mpv_log) for m in END_MARKERS):
                t_end = time.monotonic()
                break
            t_look = time.monotonic()
            time.sleep(0.02)
        if t_end is None and p.poll() is not None and any(m in read(mpv_log) for m in END_MARKERS):
            # The app logged the end and exited between two looks (a quit
            # quicker than one look, 20 ms): time its exit from the last
            # look that found no end, at most one look too long. Never a
            # quit that waited: that one is still running at the next look.
            t_end = t_look
        if t_end is None:
            # No time to measure from: never a pass (timing from the exit
            # would make any teardown look instant).
            if p.poll() is None:
                p.kill()
                p.wait()
                return fail(a, "within 60 s mpv's log never said the file ended", out, mpv_log)
            return fail(a, "the app exited (code %s) before mpv's log said the file ended, so there is no end to "
                           "time its exit from" % p.returncode, out, mpv_log)
        # Until the app is gone: a count left running would hold it ~17 s.
        try:
            rc = p.wait(timeout=max(60.0, full * 2))
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            return fail(a, "the app was still running %.0f s after the file's end" % max(60.0, full * 2),
                        out, mpv_log)
        t_exit = time.monotonic()

    took = t_exit - t_end
    started = t_end - t_start
    text = read(out)
    for line in text.splitlines():
        if any(k in line for k in ("stopped counting", "counting the length", "its frames last", "Length counts:")):
            print("  app: " + line.strip())
    print("The file ended %.1f s after the start; the app exited %.2f s later, exit code %d." % (started, took, rc))
    has_pause = "Length counts:" in text
    # First: an app too old for this step (its own lines are there, but not
    # the pause's), whatever its exit and timing say.
    if not a.no_app_output and not has_pause and "mpv: " in text:
        return fail(a, "this app is too old for this step, so this run says nothing about quitting: its output has "
                       "no \"Length counts:\" line (VP_TEST_COUNT_PAUSE_US, pull request #134), so it counted this "
                       "small file too fast to quit during it. Use an app built from the same code as this check",
                    out, mpv_log)
    if rc != 0:
        return fail(a, "the app exited with code %d" % rc, out, mpv_log)
    if took > a.limit:
        return fail(a, "the app took %.1f s to exit after the file's end, over the %.0f s limit (a count left "
                       "running holds the exit; this one takes %.0f s in full)" % (took, a.limit, full), out, mpv_log)
    if "its frames last" in text:
        return fail(a, "the app finished counting the frames before it quit, so the quit stopped no count", out,
                    mpv_log)
    if not a.no_app_output:
        if not has_pause:
            return fail(a, "none of the app's own lines (\"Length counts:\", \"mpv: ...\") reached its output, so "
                           "the check can't tell whether it counted or stopped the count (QT_FORCE_STDERR_LOGGING=1 "
                           "should send them there)", out, mpv_log)
        if "mpv: counting the length of" not in text:
            return fail(a, "the app had not started counting the file's length when it quit (no \"mpv: counting "
                           "the length of\" line; a computer this busy delays it)", out, mpv_log)
        if STOPPED not in text:
            return fail(a, "no \"%s ...: the player closed\" line: the count was running, and the quit did not "
                           "stop it" % STOPPED, out, mpv_log)
        if "the player closed" not in text:
            return fail(a, "the count stopped, but not because the player closed", out, mpv_log)
    if a.no_app_output:
        print("PASS: quit %.2f s after the file's end (limit %.0f s; the full count takes %.0f s; the app's own "
              "lines not read)" % (took, a.limit, full))
    else:
        print("PASS: quit %.2f s after the file's end while its length was still being counted (limit %.0f s; "
              "the full count takes %.0f s)" % (took, a.limit, full))
    return 0


def fail(a, why, out, mpv_log):
    print("error: " + why)
    print("--- the app's output (%s), last 30 lines:" % out)
    for line in read(out).splitlines()[-30:]:
        print("  " + line)
    print("--- mpv's log: " + mpv_log)
    return 1


if __name__ == "__main__":
    sys.exit(main())
