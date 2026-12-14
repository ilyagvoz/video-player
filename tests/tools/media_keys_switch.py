#!/usr/bin/env python3
"""The real app takes the system's media keys, and the test switch really stops it.

The app shows what plays in the system's media panel and takes the
keyboard's and headphones' media keys (on Linux: an org.mpris.MediaPlayer2
name on the session bus, src/ui/MediaKeysMpris.cpp). The tests that start
the real app set VP_NO_SYSTEM_MEDIA_KEYS=1 (src/main.cpp), so a test run on a
person's computer leaves those keys to the app the person listens with.

Nothing else watches that switch on the real app: tst_media_keys tests the
backends inside its own process, and tst_launch only reads the switch's log
line. Two broken switches passed every test before this check: one that logs
its line but leaves the keys taken, and one that is on for everyone, so the
app as shipped loses its media keys and panel without a word.

How: run by ctest under dbus-run-session, so on a session bus of its own,
never the person's. dbus-monitor records every NameOwnerChanged on that bus.
The app plays a short sound to its end (--exit-on-end) twice:
  - switch unset, as everyone runs it: it must take an org.mpris.MediaPlayer2
    name, and give it back as it ends;
  - VP_NO_SYSTEM_MEDIA_KEYS=1: it must take none, and log that it leaves
    the keys alone.
Both runs must exit 0 and play the file to its end. Before and after each
run, dbus-send takes a marker name of its own on the bus for a moment: the
bus hands a monitor its messages in order, so once the second marker's name
shows up in the record, everything the run did on the bus is in it, between
the two. About 1 s a run on CI.

  dbus-run-session -- media_keys_switch.py --app VideoPlayer --file tone.mp3
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

SWITCH = "VP_NO_SYSTEM_MEDIA_KEYS"
MPRIS = 'string "org.mpris.MediaPlayer2.'
LEFT_ALONE = "Media keys: the system's are left alone"
PLAYED_TO_END = "End of the list: every file played to its end"


class Monitor:
    """dbus-monitor's record of the names that come and go on the bus."""

    def __init__(self):
        self.lines = []
        self.lock = threading.Lock()
        self.count = 0
        self.proc = subprocess.Popen(
            ["dbus-monitor", "--session",
             "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged'"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.proc.stdout:
            with self.lock:
                self.lines.append(line.rstrip("\n"))

    def snapshot(self):
        with self.lock:
            return list(self.lines)

    def marker(self, timeout=10.0):
        """Takes a name of its own on the bus for a moment (a new connection,
        so the name comes and goes), and waits until the record shows that
        name: the bus hands a monitor its messages in order, so all that
        came before is in the record too. Returns the record's index of the
        name's first line."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.count += 1
            name = "org.videoplayer.TestMarker.m%d" % self.count
            out = subprocess.run(
                ["dbus-send", "--session", "--print-reply", "--dest=org.freedesktop.DBus",
                 "/org/freedesktop/DBus", "org.freedesktop.DBus.RequestName",
                 "string:" + name, "uint32:0"],
                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            if out.returncode != 0:
                sys.exit("FAIL: dbus-send can't reach the session bus (run this under "
                         "dbus-run-session): " + out.stderr.strip())
            wanted = 'string "%s"' % name
            wait_until = time.monotonic() + 2.0
            while time.monotonic() < wait_until:
                for i, line in enumerate(self.snapshot()):
                    if wanted in line:
                        return i
                time.sleep(0.01)
            # The monitor wasn't listening yet: take another name.
        sys.exit("FAIL: dbus-monitor recorded no marker within %.0f s" % timeout)

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def run_app(args, monitor, switch, work):
    """Plays the file once; returns (exit code, log, org.mpris lines, seconds)."""
    env = dict(os.environ)
    env.pop(SWITCH, None)
    if switch is not None:
        env[SWITCH] = switch
    # Settings of its own, never the person's.
    env["VP_SETTINGS_DIR"] = os.path.join(work, "settings")
    env["XDG_CONFIG_HOME"] = os.path.join(work, "config")
    env["QT_FORCE_STDERR_LOGGING"] = "1"
    start = monitor.marker()
    began = time.monotonic()
    try:
        out = subprocess.run(
            [args.app, "--exit-on-end", "--mpv-option", "ao=null", "--mpv-option", "speed=4"]
            + [x for opt in args.mpv_option for x in ("--mpv-option", opt)]
            + [args.file],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace", timeout=args.timeout)
        code, log = out.returncode, out.stdout
    except subprocess.TimeoutExpired as e:
        code = "timeout after %d s" % args.timeout
        log = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
    seconds = time.monotonic() - began
    end = monitor.marker()
    mpris = [l.strip() for l in monitor.snapshot()[start:end] if MPRIS in l]
    return code, log, mpris, seconds


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--app", required=True, help="the built VideoPlayer program")
    ap.add_argument("--file", required=True, help="a short sound or film to play")
    ap.add_argument("--mpv-option", action="append", default=[],
                    help="more --mpv-option values for the app (repeatable)")
    ap.add_argument("--timeout", type=int, default=60, help="seconds a run may take")
    args = ap.parse_args()

    for tool in ("dbus-monitor", "dbus-send"):
        if not shutil.which(tool):
            sys.exit("FAIL: %s not found (Ubuntu: dbus-bin)" % tool)
    if not os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        sys.exit("FAIL: no session bus: run this under dbus-run-session, never on the "
                 "person's own bus")

    failures = []
    monitor = Monitor()
    try:
        with tempfile.TemporaryDirectory(prefix="vp-media-keys-switch-") as work:
            for label, switch in (("switch unset", None), (SWITCH + "=1", "1")):
                code, log, mpris, seconds = run_app(args, monitor, switch, work)
                print("== %s: exit %s, %.1f s, org.mpris name changes: %d"
                      % (label, code, seconds, len(mpris)))
                for l in mpris:
                    print("   " + l)
                bad = []
                if code != 0:
                    bad.append("exit code %s, not 0" % code)
                if PLAYED_TO_END not in log:
                    bad.append("the file wasn't played to its end (no %r line)" % PLAYED_TO_END)
                if switch is None:
                    # Taken, then given back as the app ends.
                    if len(mpris) < 2:
                        bad.append("the app as shipped took no media panel name "
                                   "(org.mpris.MediaPlayer2...): the switch is on for everyone, "
                                   "or the system's media keys are lost")
                    if LEFT_ALONE in log:
                        bad.append("it logged %r without the switch" % LEFT_ALONE)
                else:
                    if mpris:
                        bad.append("with the switch on, the app still took the media panel "
                                   "name: a test run takes the person's media keys")
                    if LEFT_ALONE not in log:
                        bad.append("no %r line" % LEFT_ALONE)
                if bad:
                    failures += ["%s: %s" % (label, b) for b in bad]
                    print("-- its output:")
                    print(log.rstrip())
    finally:
        monitor.stop()

    if failures:
        for f in failures:
            print("FAIL: " + f)
        return 1
    print("PASS: the app takes the media keys without the switch, and leaves them with it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
