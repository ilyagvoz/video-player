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

--stuck look: no read of the film is stuck, but one of the app's looks at a
file on the share (src/player/DiskLooks.h), each on a thread of its own
whose name the stand-in waits for alone; the window, mpv's own reads and the
other looks answer. One run of the app for each kind --looks names, in turn
(all six by default), each in a work folder of its own:
  failed  why a file failed to open (thread "look:failed"): the file on the
          share isn't a film (some text), mpv says so at once, and the
          player's look at it (is it still there? can it be read?) waits on
          stat() (VP_SILENT_LOOKS);
  size    a film's size as it starts (MpvPlayer::checkLength(), thread
          "look:size"): a real film (--size-file) plays from the share, and
          the look at its size waits on stat();
  gone    whether a file and those after it are gone (missing::checkLater(),
          thread "look:gone"): the film isn't on the share, the player says
          it is gone, and the look at the folder that held it waits on
          stat();
  route   how the app's own streams read a file (localstreams::OnLoad,
          thread "look:route"): a Motion JPEG file (--route-file), whose
          first bytes say how mpv must read it, and that read waits
          (VP_SILENT_FILE from byte 0, on that thread alone);
  grown   whether a film found cut short has grown (a download still being
          written: MpvPlayer::lookForCutGrowth(), thread "look:grown"):
          the first half of a Matroska film (--grown-file) plays from the
          share, and the look a second later waits on stat();
  start   what the app was started with (no thread's name: any look at it
          waits, one by the window's thread too): the app must have its
          window all the same, wait for the film there, and quit from there.
          (It looked whether the file was there before it made a window, and
          showed none for as long as the share was silent.)
Each look reports to what the teardown deletes once the share answers, so
the quit must end by the app's quick exit, and say so: else the rest of its
teardown runs beside that look. With a kind that the app's end doesn't count
(DiskLooks.h), its row fails: no quick exit.

Usage:
  close_with_drive_silent.py --app PATH --shim LIB --file FILM --work DIR
                             --how close|quit [--limit SECONDS]
                             [--stuck engine|count|look] [--silent-after BYTE]
                             [--silent-thread NAME] [--mpv-option NAME=VALUE]...
  close_with_drive_silent.py --app PATH --shim LIB --work DIR --how quit
                             --stuck look [--looks failed,size,gone,route,grown,start]
                             --size-file FILM --route-file MJPEG
                             --grown-file MKV
                             [--limit SECONDS] [--mpv-option NAME=VALUE]...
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
    "start": "Quitting without waiting for a folder's reading",
}
# The looks at a file (--stuck look): each kind's thread (DiskLooks.h).
LOOK_THREADS = {
    "failed": "look:failed",
    "size": "look:size",
    "gone": "look:gone",
    "route": "look:route",
    "grown": "look:grown",
    "start": "",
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


def setup_look(kind, args, share, env):
    """The film for one kind of look (--stuck look), and what waits."""
    if LOOK_THREADS[kind]:
        env["VP_SILENT_THREAD"] = LOOK_THREADS[kind]
    if kind == "failed":
        film = os.path.join(share, "film.mp4")
        with open(film, "w") as f:   # mpv can't play it: the player looks at why
            f.write("Not a film: a stand-in for a file that fails to open.\n" * 200)
        env["VP_SILENT_LOOKS"] = share
    elif kind == "size":
        film = os.path.join(share, "film" + os.path.splitext(args.size_file)[1])
        shutil.copyfile(args.size_file, film)
        env["VP_SILENT_LOOKS"] = share
    elif kind == "grown":   # cut short, as a download is while it is written
        film = os.path.join(share, "film" + os.path.splitext(args.grown_file)[1])
        with open(args.grown_file, "rb") as f:
            data = f.read()
        with open(film, "wb") as f:
            f.write(data[: len(data) // 2])
        env["VP_SILENT_LOOKS"] = share
    elif kind == "start":
        film = os.path.join(share, "film" + os.path.splitext(args.size_file)[1])
        shutil.copyfile(args.size_file, film)
        env["VP_SILENT_LOOKS"] = share
    elif kind == "gone":
        film = os.path.join(share, "film.mp4")   # never there
        env["VP_SILENT_LOOKS"] = share
    else:   # route: its first bytes are read to choose how mpv reads it
        film = os.path.join(share, "film" + os.path.splitext(args.route_file)[1])
        shutil.copyfile(args.route_file, film)
        env["VP_SILENT_FILE"] = film
        env["VP_SILENT_AFTER"] = "0"
    return film


def run_once(args, work, look_kind=None):
    """Runs the app once, with what --stuck (and look_kind) say is stuck.
    Returns the problems found: none on PASS."""
    look = look_kind is not None
    shutil.rmtree(work, ignore_errors=True)
    share = os.path.join(work, "share")
    os.makedirs(share)
    marker = os.path.join(work, "reads-wait")
    sock = os.path.join(work, "mpv.sock")
    settings = os.path.join(work, "settings")
    log_path = os.path.join(work, "app.log")

    env = dict(os.environ)
    env.update({
        "LD_PRELOAD": os.path.abspath(args.shim),
        "VP_SILENT_MARKER": marker,
        "VP_SETTINGS_DIR": settings,
        "VP_NO_SYSTEM_MEDIA_KEYS": "1",   # no MPRIS name of its own (src/main.cpp)
    })
    env.pop("VP_SILENT_RELEASE", None)   # the server never answers again
    for name in ("VP_SILENT_FILE", "VP_SILENT_AFTER", "VP_SILENT_LOOKS", "VP_SILENT_THREAD"):
        env.pop(name, None)
    if look:
        # Only that look waits (its thread's name: src/player/DiskLooks.h):
        # not mpv's own reads, the window's looks, nor the other looks.
        film = setup_look(look_kind, args, share, env)
    else:
        film = os.path.join(share, "film" + os.path.splitext(args.file)[1])
        shutil.copyfile(args.file, film)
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
    try:
        deadline = time.monotonic() + STUCK_WAIT_S
        while not os.path.exists(marker) and app.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        if not os.path.exists(marker):
            log.flush()
            return ["%s (app %s)\n--- app output ---\n%s"
                    % ("the %s look never started to wait" % look_kind if look
                       else "the film's reader never reached the silent byte",
                       "exited %s" % app.returncode if app.poll() is not None else "still runs",
                       read(log_path).strip())]
        time.sleep(0.3)   # the reader, or the look, is in its wait now
        deadline = time.monotonic() + args.limit
        while not os.path.exists(sock) and time.monotonic() < deadline:
            time.sleep(0.05)
        if not os.path.exists(sock):
            return ["the app has no window: its start waits on the share"]
        message = "vp-test-close" if args.how == "close" else "vp-test-quit"
        start = time.monotonic()
        send(sock, ["script-message", message])
        try:
            code = app.wait(timeout=args.limit + EXTRA_S)
            took = time.monotonic() - start
        except subprocess.TimeoutExpired:
            return ["the app was still running %.0f s after the %s; stopped it"
                    % (args.limit + EXTRA_S, args.how)]
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        log.close()

    output = read(log_path)
    print("app exited %d, %.3f s after the %s (limit %.1f s)" % (code, took, args.how, args.limit))
    verdict = []
    if code != 0:
        verdict.append("exit code %d, not 0" % code)
    if took > args.limit:
        verdict.append("it took %.3f s, over the limit of %.1f s" % (took, args.limit))
    left = LEFT_LINES["start" if look_kind == "start" else args.stuck]
    if left not in output:
        verdict.append("the app didn't say \"%s\": was %s stuck at the quit?"
                       % (left, "the look" if look else "the reader"))
    saved = "".join(read(os.path.join(d, f)) for d, _, files in os.walk(settings)
                    for f in files if f.endswith(".ini"))
    if "width=" not in saved or "height=" not in saved:
        verdict.append("the window's size wasn't saved (settings: %s)" % (saved.strip() or "none"))
    if verdict:
        verdict[-1] += "\n--- app output ---\n" + output.strip()
    return verdict


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--shim", required=True)
    ap.add_argument("--file", default="", help="the film (not with --stuck look)")
    ap.add_argument("--work", required=True)
    ap.add_argument("--how", choices=("close", "quit"), required=True)
    ap.add_argument("--stuck", choices=("count", "engine", "look"), default="engine")
    ap.add_argument("--looks", default=",".join(LOOK_THREADS),
                    help="with --stuck look: the kinds, in turn (default: all)")
    ap.add_argument("--size-file", default="", help="a film, for the size and start looks")
    ap.add_argument("--route-file", default="", help="a Motion JPEG file, for the route look")
    ap.add_argument("--grown-file", default="", help="a Matroska film, half of it for the grown look")
    ap.add_argument("--silent-after", type=int, default=12000)
    ap.add_argument("--silent-thread", default="")
    ap.add_argument("--limit", type=float, default=1.0)
    ap.add_argument("--mpv-option", action="append", default=[])
    args = ap.parse_args()
    work = os.path.abspath(args.work)
    if args.stuck != "look":
        if not args.file:
            ap.error("--file is needed with --stuck engine or count")
        problems = run_once(args, work)
        for p in problems:
            print("FAIL: " + p)
        if not problems:
            print("PASS")
        return 1 if problems else 0

    kinds = [k.strip() for k in args.looks.split(",") if k.strip()]
    for k in kinds:
        if k not in LOOK_THREADS:
            ap.error("unknown look %r (known: %s)" % (k, ", ".join(LOOK_THREADS)))
    if ("size" in kinds or "start" in kinds) and not args.size_file:
        ap.error("--size-file is needed for the size and start looks")
    if "route" in kinds and not args.route_file:
        ap.error("--route-file is needed for the route look")
    if "grown" in kinds and not args.grown_file:
        ap.error("--grown-file is needed for the grown look")
    failed = []
    for k in kinds:
        print("--- the %s look (thread %s) stuck at the %s ---" % (k, LOOK_THREADS[k], args.how))
        problems = run_once(args, os.path.join(work, k), k)
        for p in problems:
            print("FAIL (%s): %s" % (k, p))
        if problems:
            failed.append(k)
        else:
            print("PASS (%s)" % k)
    if failed:
        print("FAIL: %d of %d kinds of look: %s" % (len(failed), len(kinds), ", ".join(failed)))
        return 1
    print("PASS: all %d kinds of look" % len(kinds))
    return 0


if __name__ == "__main__":
    sys.exit(main())
