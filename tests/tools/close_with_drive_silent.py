#!/usr/bin/env python3
"""Closes or quits the real app while its film's server has gone silent, and times it.

A film plays from a network share, and the share's server goes silent
(switched off, gone from the network, no reply at all). A read sent to it
waits until the computer's share client gives up: 20 s on Linux's smbnetfs,
minutes elsewhere, and nobody can cancel it. mpv's thread that reads the
film is stuck there. Before this check existed, closing the window or
quitting waited for that thread: 16-57 s on a stand-in share, with the
window gone and the app still running (a new start handed its files to it).
Now the window waits a moment for mpv's engine, then leaves it, and the app
ends without waiting for it (src/player/EngineClose.h, src/main.cpp).

How: the silent server is tests/tools/silent_drive.cpp, loaded into the app
with LD_PRELOAD (Linux only): reads of the film from a given byte on wait for
ever. The app plays the film (a copy, in the work folder) and its reader
gets stuck at that byte; the library then creates a marker file. The check
then closes the window (as its close button does) or quits (as the Quit menu
item does), through the app's test hooks (--test-hooks: mpv's IPC, script
message vp-test-close or vp-test-quit), and times the app's exit from there.
It passes when:
  - the app exits within the limit (default 1 s), with exit code 0;
  - it says that it quit without waiting for the engine (so the reader
    really was stuck at the quit, and the quit left it);
  - the window's size and place were saved (the settings file has them).
With the close waiting for the reader, the app never ends on its own (the
server never answers): the check stops it after the limit and 10 s more.

--stuck look: no read is stuck, but the player's look at why a file failed
to open (src/player/DiskLooks.h, on a thread named "look:failed"): the file
on the share isn't a film (some text, under the name of --file or
"film.mp4"), mpv says so at once, and the player's look at it (is it still
there? can it be read?) waits, as on a share that has just gone silent
(silent_drive.cpp's VP_SILENT_LOOKS, on that thread alone). The quit must
then end by the app's quick exit, and say so: else the rest of its teardown
runs beside that look, which reports to the player once the share answers.

Usage:
  close_with_drive_silent.py --app PATH --shim LIB --file FILM --work DIR
                             --how close|quit [--limit SECONDS]
                             [--stuck engine|count|look] [--silent-after BYTE]
                             [--silent-thread NAME] [--mpv-option NAME=VALUE]...
Exit code 0 on PASS, 1 on FAIL, 2 on a usage error.
"""

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import time

LEFT_LINES = {
    "engine": "Quitting without waiting for the player's engine",
    "count": "Quitting without waiting for a count of a file's length",
    "look": "Quitting without waiting for a look at a file",
}
STUCK_WAIT_S = 30      # for the reader to reach the silent byte
EXTRA_S = 10           # after the limit, before a hung app is stopped


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def send(sock_path, command):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(5)
        s.connect(sock_path)
        s.sendall((json.dumps({"command": command}) + "\n").encode())
        try:
            s.recv(4096)   # mpv's answer; the app may already be closing
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--shim", required=True)
    ap.add_argument("--file", default="", help="the film (not needed with --stuck look)")
    ap.add_argument("--work", required=True)
    ap.add_argument("--how", choices=("close", "quit"), required=True)
    ap.add_argument("--stuck", choices=sorted(LEFT_LINES), default="engine")
    ap.add_argument("--silent-after", type=int, default=12000)
    ap.add_argument("--silent-thread", default="")
    ap.add_argument("--limit", type=float, default=1.0)
    ap.add_argument("--mpv-option", action="append", default=[])
    args = ap.parse_args()
    look = args.stuck == "look"
    if not look and not args.file:
        ap.error("--file is needed, but with --stuck look")

    work = os.path.abspath(args.work)
    shutil.rmtree(work, ignore_errors=True)
    share = os.path.join(work, "share")
    os.makedirs(share)
    film = os.path.join(share, "film" + (os.path.splitext(args.file)[1] if args.file else ".mp4"))
    if look:
        with open(film, "w") as f:   # mpv can't play it: the player looks at why
            f.write("Not a film: a stand-in for a file that fails to open.\n" * 200)
    else:
        shutil.copyfile(args.file, film)
    marker = os.path.join(work, "reads-wait")
    sock = os.path.join(work, "mpv.sock")
    settings = os.path.join(work, "settings")
    log_path = os.path.join(work, "app.log")

    env = dict(os.environ)
    env.update({
        "LD_PRELOAD": os.path.abspath(args.shim),
        "VP_SILENT_MARKER": marker,
        "VP_SETTINGS_DIR": settings,
    })
    env.pop("VP_SILENT_RELEASE", None)   # the server never answers again
    for name in ("VP_SILENT_FILE", "VP_SILENT_AFTER", "VP_SILENT_LOOKS", "VP_SILENT_THREAD"):
        env.pop(name, None)
    if look:
        # Only the player's look at the failed file waits (its thread's name:
        # src/player/DiskLooks.h): not mpv's own try, nor the window's.
        env["VP_SILENT_LOOKS"] = share
        env["VP_SILENT_THREAD"] = args.silent_thread or "look:failed"
    else:
        env["VP_SILENT_FILE"] = film
        env["VP_SILENT_AFTER"] = str(args.silent_after)
        if args.silent_thread:
            env["VP_SILENT_THREAD"] = args.silent_thread
    cmd = [args.app, "--test-hooks", "--mpv-option", "ao=null",
           "--mpv-option", "input-ipc-server=" + sock]
    for opt in args.mpv_option:
        cmd += ["--mpv-option", opt]
    cmd.append(film)

    log = open(log_path, "wb")
    app = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT)
    verdict = []
    try:
        deadline = time.monotonic() + STUCK_WAIT_S
        while not os.path.exists(marker) and app.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        if not os.path.exists(marker):
            print("FAIL: %s (app %s)"
                  % ("the player never looked at the failed file" if look
                     else "the film's reader never reached the silent byte",
                     "exited %s" % app.returncode if app.poll() is not None else "still runs"))
            log.flush()
            print("--- app output ---\n" + read(log_path).strip())
            return 1
        time.sleep(0.3)   # the reader, or the look, is in its wait now
        message = "vp-test-close" if args.how == "close" else "vp-test-quit"
        start = time.monotonic()
        send(sock, ["script-message", message])
        try:
            code = app.wait(timeout=args.limit + EXTRA_S)
            took = time.monotonic() - start
        except subprocess.TimeoutExpired:
            app.kill()
            app.wait()
            print("FAIL: the app was still running %.0f s after the %s; stopped it"
                  % (args.limit + EXTRA_S, args.how))
            return 1
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        log.close()

    output = read(log_path)
    print("app exited %d, %.3f s after the %s (limit %.1f s)" % (code, took, args.how, args.limit))
    if code != 0:
        verdict.append("exit code %d, not 0" % code)
    if took > args.limit:
        verdict.append("it took %.3f s, over the limit of %.1f s" % (took, args.limit))
    left = LEFT_LINES[args.stuck]
    if left not in output:
        verdict.append("the app didn't say \"%s\": was the reader stuck at the quit?" % left)
    saved = "".join(read(os.path.join(d, f)) for d, _, files in os.walk(settings)
                    for f in files if f.endswith(".ini"))
    if "width=" not in saved or "height=" not in saved:
        verdict.append("the window's size wasn't saved (settings: %s)" % (saved.strip() or "none"))
    if verdict:
        print("FAIL: " + "; ".join(verdict))
        print("--- app output ---\n" + output.strip())
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
