#!/usr/bin/env python3
"""Checks the Windows build of Video Player under Wine, driven from Linux.

scripts/wine/build-and-test.sh runs this inside an X display with a window
manager and a panel (Xvfb + openbox + tint2), so the screen has a title bar,
a taskbar and a free area, like a desktop. Each check prints one PASS or FAIL
line; the exit code is 1 if any check failed.

Phases (in this order; --phases picks some):
  install    run the installer silently for the current user (for all users
             if Wine can't: it has no per-user Program Files folder), then
             check the files, the third-party notices (and that the app finds
             them) and the "Open with" registry entries (and that no default
             app changed)
  tests      the unit tests (sizing rules, playlist, libmpv player, decoder
             choices and file ids (a file path over 260 characters too), the
             single-instance hand-off over a named pipe), the big-folder
             window test (big folders open in order without freezing the
             window; Clear and Undo) and the odd-names test (files and
             folders named with accents, Asian scripts, emoji, # % & ' ;
             [ ], and a path over 260 characters, open, play and list in
             order from the Open dialog, a drop, the command line and a
             second start) and the HDR colour test (phone HDR clips, HLG,
             HDR10 and Dolby Vision 8.4, show natural colour: measured from
             the window's pixels, as Windows' libmpv draws them with its
             gpu-next renderer, which Linux's checks can't see) and the
             black-bars test (Fit's look for bars stored in the picture, and
             its trim, with this libmpv) as Windows programs, from the build
             folder
  open       one window for all opens: one video opened brings its folder's
             other videos along (Next plays one); with the installed app
             open, a second start with more files hands them over and ends
             at once, and the open window plays them at once, the biggest
             first (the app lists the biggest file first); the registry's
             open command, run as
             Explorer runs it, does the same for a file with an odd name
             (accents, Japanese, emoji, # & %); then an emoji-named file plays
             in 40 fresh starts, with a colour emoji font in place
             (build-and-test.sh, emoji_font); and five copies started at once, one
             file each, as Explorer starts them for a selection, all keep
             their lines in the one start-up timing log they share
             (VP_STARTUP_LOG): five "Qt started" lines, every line whole
  play       play every clip of the format test's manifest with the installed
             app, one start per file as a user would open it: it must quit by
             itself with exit code 0, draw the picture through libmpv's
             OpenGL renderer and decode the sound; its sound, written to a
             WAV file (mpv's ao=pcm), must peak above -60 dB, and 75% of
             the clip's length must play (a sound file's WAV that long; a
             video's first play, by mpv's log, that far), as the Linux
             format check asks, so a copy cut short or a silent one
             fails; mid-clip a picture of the
             window must not be black; a text file named .mp4 must fail,
             and a WAV of digital silence too;
             a file the manifest marks expect=refused (damaged, empty, MIDI)
             must be refused: exit code 1, quickly, with no picture. The
             manifest must also hold the sample of every other file type the
             app offers (tests/formats/offered_clips.py; generate_clips.py
             --offered makes them, as the Linux format check and
             build-and-test.sh do): they play in the same list, each line
             marked [offered], and one missing is a FAIL. --no-offered
             leaves them out (13 of the play phase's 31 minutes on 16
             December 2026, 4 cores: 173 of 411 clips)
  window     the window-size rules, both ways the app can work. With "Fit
             Every Video Automatically" turned on (the person's saved
             choice): each video that starts, from a size the user set,
             makes the window what Fit makes it (inside the free screen
             area, as large as it allows, no black bars, and Fit by hand
             changes nothing), and the picture fills it keeping its shape.
             With nothing saved, as the app starts by default (it is off):
             the user's window size stays when the file
             changes and the picture fills it keeping its shape; Fit makes
             the window as large as the free screen area allows with no
             black bars; a resize after Fit is kept, and Undo after a Fit
             brings it back to the pixel. Quitting (Ctrl+Q, else
             closing the window) ends the app with exit code 0
  restart    with automatic fitting off (the default, as the window phase
             left it), the size from before quitting comes back on the next
             start, to the pixel (also at 150 %: build-and-test.sh --dpi 144); the app kept it in its own settings folder
             (VP_SETTINGS_DIR), and changed nothing in the registry. Then
             with it turned on (the person's saved choice): with no file the window comes back at
             its size and place; a video of another shape is fitted as it
             starts (as Fit makes it, no black bars); the person moves the
             fitted window, and the next start with that video brings it
             back at that size and place, and leaves it there
  uninstall  the uninstaller removes the app and its registry entries

usage: check-wine.py --setup SETUP.exe --build DIR --qt DIR --runtime-bin DIR
                     --clips DIR --color-clips DIR --out DIR
                     [--phases install,play,...] [--only CLIP,...]
                     [--no-offered] [--mpv-option OPTION]
"""

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

from PIL import Image, ImageStat

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
APP_ID = "{6E0D2B3A-4F1C-4C8E-9B57-2A7D9C51E0F4}"   # packaging/windows/VideoPlayer.iss.in
INSTALL_DIR_WIN = r"C:\vp-test\Video Player"

results = []


def log(ok, what, detail=""):
    results.append({"ok": bool(ok), "what": what, "detail": detail})
    print(("PASS " if ok else "FAIL ") + what + ("  -- " + detail if detail else ""), flush=True)


def note(text):
    print("     " + text, flush=True)


def winpath(p):
    """Wine maps the Linux root to drive Z:."""
    return "Z:" + os.path.abspath(p).replace("/", "\\")


def prefix_path(win):
    """C:\\x\\y -> <WINEPREFIX>/drive_c/x/y"""
    assert win[1:3] == ":\\"
    return os.path.join(os.environ["WINEPREFIX"], "drive_" + win[0].lower(), *win[3:].split("\\"))


def run(args, timeout=120, env=None, log_to=None):
    t0 = time.monotonic()
    try:
        r = subprocess.run(args, capture_output=True, text=True, errors="replace",
                           timeout=timeout, env=env)
        rc, out = r.returncode, r.stdout + r.stderr
    except subprocess.TimeoutExpired as e:
        rc = "timeout"
        out = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
    if log_to:
        with open(log_to, "w") as f:
            f.write(out)
    return rc, out, time.monotonic() - t0


# Every X tool these checks start gets a time limit: one that never returns
# (ImageMagick's import once sat still for 75 minutes on a black clip, until
# it was ended by hand) must cost one check, not the run. It does cost that
# check: a tool that was ended is a FAIL, so the run fails. Most of these
# tools act (a key press, a move, a resize, a close), and a check after one
# that never happened can pass without testing anything: auto-fit "gives the
# same size as Fit" when the Fit key never arrived.
SH_TIMEOUT = 30.0


def bounded(args, timeout):
    """Runs `args`; returns (exit code, stdout, stderr), or raises
    subprocess.TimeoutExpired once `timeout` s have passed and the tool, with
    anything it started (its own process group), has been ended."""
    p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, errors="replace",
                         start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        p.communicate()
        raise
    return p.returncode, out, err


def sh(*a):
    """A short X or font tool's output; "" if it didn't return in SH_TIMEOUT s:
    then it is ended, and logged as a failed check, so the run fails. The
    phase goes on, as the run would on a slow window manager; a check after
    it may pass or fail, but can't be trusted."""
    try:
        return bounded(a, SH_TIMEOUT)[1].strip()
    except subprocess.TimeoutExpired:
        log(False, f"{' '.join(a)} returned",
            f"did not return within {SH_TIMEOUT:.0f} s; ended it. What it was to do may not have "
            f"happened, so the checks after it in this phase prove nothing")
        return ""


# xdotool's windowsize --sync and windowactivate --sync wait for the window
# manager at most about 15 s (500 tries 30 ms apart, 15.1 s measured), then
# return success as if it had done what was asked. That is well within
# SH_TIMEOUT, so a resize the window manager refused, or an activate that
# never landed (and the key press after it went elsewhere), was silent, and
# the checks after it could pass without testing anything. So the two
# helpers below look at what happened instead: the window's size after a
# resize, the active window after an activate. One that didn't happen is a
# FAIL, so the run fails. A window already at the asked size passes: xdotool
# skips it then. (windowmove --sync has no such limit: it waits until the
# window moves, and SH_TIMEOUT catches one that never does.)
SYNC_GIVE_UP = 14.0   # s: a --sync call this slow was xdotool giving up
SETTLE = 3.0          # s to wait, after xdotool returned, for the asked state


def timed_sh(*a):
    """sh(*a), and the seconds it took (SH_TIMEOUT or more: it was ended,
    and sh has logged that as a FAIL already)."""
    t0 = time.monotonic()
    out = sh(*a)
    return out, time.monotonic() - t0


def resize(w, width, height):
    """xdotool windowsize --sync, checked: the window must take the asked
    size (the client area, as xwininfo gives it). Returns its geometry
    afterwards."""
    want = (int(width), int(height))
    before = geom(w)
    _, secs = timed_sh("xdotool", "windowsize", "--sync", w, str(want[0]), str(want[1]))
    if (before[2], before[3]) == want or secs >= SH_TIMEOUT:
        return geom(w)
    end = time.monotonic() + SETTLE
    g = geom(w)
    while (g[2], g[3]) != want and time.monotonic() < end:
        time.sleep(0.1)
        g = geom(w)
    if (g[2], g[3]) != want:
        log(False, f"xdotool windowsize {w} {want[0]} {want[1]}: the window took that size",
            f"{before[2]}x{before[3]} before, {g[2]}x{g[3]} after; xdotool returned after {secs:.1f} s"
            + (" (it gives up after about 15 s and returns as if it had resized)" if secs >= SYNC_GIVE_UP else "")
            + ". The checks after it in this phase may not test what they say")
    return g


def active_window():
    return sh("xdotool", "getactivewindow")


def activate(w):
    """xdotool windowactivate --sync, checked: the window must be the active
    one afterwards, so that a key press goes to it. Returns whether it is."""
    _, secs = timed_sh("xdotool", "windowactivate", "--sync", w)
    if secs >= SH_TIMEOUT:
        return False
    end = time.monotonic() + SETTLE
    now = active_window()
    while now != w and time.monotonic() < end:
        time.sleep(0.1)
        now = active_window()
    if now != w:
        log(False, f"xdotool windowactivate {w}: the window became the active one",
            f"active window {now or 'none'}; xdotool returned after {secs:.1f} s"
            + (" (it gives up after about 15 s and returns as if it had activated it)" if secs >= SYNC_GIVE_UP else "")
            + f". A key press after it went elsewhere, so the checks after it in this phase may not test what they say")
        return False
    return True


# A screenshot that doesn't return in this many seconds is ended and taken
# once more; if that one hangs too, the check it was for fails with the reason.
# (import -window <id> of a window that has just closed prints "no window
# with specified ID exists" and then never returns: a short clip's app can
# quit between the check that it runs and the screenshot.)
GRAB_TIMEOUT = 20.0


def grab(window, path, what, alive=None):
    """Photographs an X window ("root": the whole screen) into `path` with
    ImageMagick's import. `alive`, if given, says whether the window can
    still be there: no try is made once it says no. Returns None, or why no
    picture was taken."""
    for attempt in (1, 2):
        if alive is not None and not alive():
            return ("the window closed before the screenshot" if attempt == 1 else
                    f"the window closed while the screenshot was taken (import didn't return "
                    f"within {GRAB_TIMEOUT:.0f} s)")
        if os.path.exists(path):
            os.remove(path)   # never read what a try that was ended left behind
        try:
            rc, _, err = bounded(["import", "-window", window, path], GRAB_TIMEOUT)
        except subprocess.TimeoutExpired:
            note(f"{what}: screenshot try {attempt} did not return within {GRAB_TIMEOUT:.0f} s; ended it")
            continue
        if rc != 0 or not os.path.exists(path):
            return f"import failed (exit {rc}): {err.strip()[:200]}"
        return None
    if os.path.exists(path):
        os.remove(path)
    return f"the screenshot (import) did not return within {GRAB_TIMEOUT:.0f} s, twice"


def reg_query(key, value=None):
    args = ["wine", "reg", "query", key, "/reg:64"]   # the 64-bit view, as a 64-bit install writes it
    if value == "":
        args.append("/ve")          # the key's default value
    elif value is not None:
        args += ["/v", value]
    rc, out, _ = run(args, timeout=60)
    return rc == 0, out


def app_env(extra=None):
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1", VP_MPV_LOG="info")
    env.update(extra or {})
    return env


# ---------------------------------------------------------------- install --
REG_ROOT = "HKCU"   # where "Open with" lands: HKCU for a per-user install, HKLM for all users


def registered_file_types():
    """The types cmake/FileTypes.cmake has the installer offer itself for."""
    text = open(os.path.join(REPO, "cmake", "FileTypes.cmake"), encoding="utf-8").read()
    exts = set()
    for name in ("VP_VIDEO_EXTENSIONS", "VP_AUDIO_EXTENSIONS", "VP_PLAYLIST_EXTENSIONS"):
        m = re.search(r"^set\(" + name + r"\s(.*?)\)", text, re.S | re.M)
        exts |= set(m.group(1).split()) if m else set()
    return exts


def open_with_types(work):
    """The types whose "Open with" list (Software\\Classes\\.<type>\\OpenWithProgids)
    holds Video Player, read from one export of Software\\Classes, and the
    types listed under the app's SupportedTypes and its Default apps
    Capabilities: (open_with, supported, capabilities), or Nones if the
    export failed."""
    path = os.path.join(work, "classes-export.reg")
    if os.path.exists(path):
        os.remove(path)
    rc, out, _ = run(["wine", "reg", "export", REG_ROOT + r"\Software\Classes", winpath(path), "/reg:64", "/y"],
                     timeout=180)
    if rc != 0 or not os.path.isfile(path):
        note(f"reg export failed: exit {rc}: {out.strip()[-300:]}")
        return None, None, None
    raw = open(path, "rb").read()
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode("utf-8", "replace")
    open_with, key = set(), None
    for line in text.splitlines():
        m = re.fullmatch(r"\[HKEY_[A-Z_]+\\Software\\Classes\\\.([^\\\]]+)\\OpenWithProgids\]", line.strip(), re.I)
        if line.startswith("["):
            key = m.group(1).lower() if m else None
        elif key and line.startswith('"VideoPlayer.media"='):
            open_with.add(key)

    def values(subkey):
        ok, out = reg_query(REG_ROOT + subkey)
        return {v.lower()[1:] for v in re.findall(r"^\s+(\.\S+)\s+REG_", out, re.M)} if ok else set()

    return (open_with, values(r"\Software\Classes\Applications\VideoPlayer.exe\SupportedTypes"),
            values(r"\Software\VideoPlayer.App\Capabilities\FileAssociations"))


def install(a, mode, work):
    flag = "/CURRENTUSER" if mode == "currentuser" else "/ALLUSERS"
    logpath = os.path.join(work, f"install-{mode}.log")
    rc, out, secs = run(["wine", winpath(a.setup), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART",
                         flag, f"/DIR={INSTALL_DIR_WIN}", "/TASKS=openwith", "/LOG=" + winpath(logpath)],
                        timeout=600, log_to=os.path.join(work, f"installer-output-{mode}.log"))
    text = open(logpath, encoding="utf-8-sig", errors="replace").read() if os.path.exists(logpath) else ""
    return rc, secs, text


def phase_install(a):
    global REG_ROOT
    work = os.path.join(a.out, "install")
    os.makedirs(work, exist_ok=True)
    inst_dir = prefix_path(INSTALL_DIR_WIN)
    if os.path.exists(inst_dir):
        shutil.rmtree(inst_dir)
    mode = "currentuser"
    rc, secs, text = install(a, mode, work)
    if rc != 0 and 'shell folder constant "autopf"' in text:
        # Wine 9.0 has no per-user Programs folder (FOLDERID_UserProgramFiles),
        # which Inno Setup looks up for a per-user install even with /DIR.
        # Windows 10 and 11 have it. Install for all users instead.
        note("per-user install: Wine has no per-user Programs folder, so Inno Setup stops "
             "(\"Failed to expand shell folder constant autopf\"); Windows has it. Installing for all users instead.")
        mode = "allusers"
        REG_ROOT = "HKLM"
        rc, secs, text = install(a, mode, work)
    exe = os.path.join(inst_dir, "VideoPlayer.exe")
    who = "the current user" if mode == "currentuser" else "all users"
    log(rc == 0 and os.path.isfile(exe), f"silent install for {who}",
        f"exit {rc} in {secs:.1f} s, VideoPlayer.exe {'present' if os.path.isfile(exe) else 'missing'}")
    if not os.path.isfile(exe):
        note(text[-1500:])
        return False
    names = sorted(os.listdir(inst_dir))
    note("installed: " + ", ".join(names))
    total = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(inst_dir) for f in fs)
    note(f"install folder: {total / 1e6:.1f} MB")
    need = ["VideoPlayer.exe", "libmpv-2.dll", "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll",
            "Qt6OpenGL.dll", "Qt6OpenGLWidgets.dll", "libc++.dll", "THIRD-PARTY-NOTICES.txt",
            os.path.join("platforms", "qwindows.dll"), "unins000.exe"]
    missing = [n for n in need if not os.path.exists(os.path.join(inst_dir, n))]
    log(not missing, "installed files: app, libmpv, Qt and its Windows plugin, C++ runtime, notices, uninstaller",
        "missing: " + ", ".join(missing) if missing else f"{len(need)} checked")

    notices = os.path.join(inst_dir, "THIRD-PARTY-NOTICES.txt")
    # The notices of the engine the build took (build-and-test.sh --engine
    # own sets VP_LIBMPV_ENGINE: Video Player's own libmpv).
    own = os.environ.get("VP_LIBMPV_ENGINE") == "own"
    name = "THIRD-PARTY-NOTICES-windows-own-engine.txt" if own else "THIRD-PARTY-NOTICES-windows.txt"
    expected = os.path.join(REPO, "packaging", "third-party", name)
    same = os.path.isfile(notices) and open(notices, "rb").read() == open(expected, "rb").read()
    log(same, "installed notices are the repository's Windows notices" + (" for the own engine" if own else ""))
    rc, out, _ = run(["wine", exe, "--notices-path"], timeout=60)
    found = out.strip().splitlines()[-1].strip() if out.strip() else ""
    log(rc == 0 and found.lower() == (INSTALL_DIR_WIN + r"\THIRD-PARTY-NOTICES.txt").lower(),
        "the app finds its notices (Help menu)", f"exit {rc}, path {found!r}")

    ok, out = reg_query(REG_ROOT + r"\Software\Classes\.mp4\OpenWithProgids", "VideoPlayer.media")
    log(ok, '.mp4 lists Video Player under "Open with"')
    # Every type of cmake/FileTypes.cmake, and none other: those the Open
    # dialog offers, each played on both shipped engines.
    want = registered_file_types()
    open_with, supported, caps = open_with_types(work)
    for what, got in (('"Open with" (OpenWithProgids)', open_with), ("SupportedTypes", supported),
                      ("Default apps (Capabilities)", caps)):
        if got is None:
            log(False, f"every type of cmake/FileTypes.cmake, and no other, is in {what}", "couldn't read the registry")
            continue
        missing, extra = sorted(want - got), sorted(got - want)
        log(want and not missing and not extra,
            f"every type of cmake/FileTypes.cmake ({len(want)}), and no other, is in {what}",
            "; ".join(x for x in ("missing: " + " ".join(missing) if missing else "",
                                  "not in the list: " + " ".join(extra) if extra else "") if x)
            or f"{len(got)} types, among them .mp+ .dvr-ms .m3u8 .cue: "
               + ", ".join(e for e in ("mp+", "dvr-ms", "m3u8", "cue") if e in got))
    ok, out = reg_query(REG_ROOT + r"\Software\Classes\VideoPlayer.media\shell\open\command")
    log(ok and "VideoPlayer.exe" in out and INSTALL_DIR_WIN.lower() in out.lower(),
        "the open command points at the installed app", out.strip().splitlines()[-1].strip() if ok else "")
    ok, out = reg_query(REG_ROOT + r"\Software\Classes\VideoPlayer.media\shell\open", "MultiSelectModel")
    log(ok and "Player" in out, "Explorer may open any number of selected files with it (MultiSelectModel=Player)")
    ok, out = reg_query(REG_ROOT + r"\Software\RegisteredApplications", "Video Player")
    log(ok and r"Software\VideoPlayer.App\Capabilities" in out, "listed in Default apps (RegisteredApplications)")
    ok, out = reg_query(REG_ROOT + r"\Software\VideoPlayer.App\Capabilities\FileAssociations", ".mkv")
    log(ok and "VideoPlayer.media" in out, "Default apps can offer it for .mkv (Capabilities)")
    for ext in (".mp4", ".mkv", ".mp3"):
        ok, out = reg_query(REG_ROOT + rf"\Software\Classes\{ext}", "")
        log(not (ok and "VideoPlayer.media" in out), f"default app for {ext} left alone")
    ok, _ = reg_query(REG_ROOT + rf"\Software\Microsoft\Windows\CurrentVersion\Uninstall\{APP_ID}_is1")
    log(ok, f"listed in Apps & features (uninstall entry under {REG_ROOT})")
    return True


# ------------------------------------------------------------------ tests --
# The window tests run as real Windows windows on the X display (Wine's
# driver), with a UTF-8 locale: the big-folder and odd-names tests make
# files with non-ASCII names, which Wine passes to Linux in the locale's
# encoding (Windows itself keeps every name in Unicode). tst_odd_names also
# starts the app from the build folder, as Explorer would, with odd names on
# its command line. tst_hdr_colour measures the picture that the pinned
# Windows libmpv draws (gpu-next renderer; Linux's mpv draws with gpu and
# doesn't show the fault it guards against), so VP_REQUIRE_PIXELS=1 makes a
# window with no picture a failure, as in CI, and a skipped row fails too:
# all its rows run with this libmpv, and one that skips proves nothing.
# tst_keep_awake checks Windows' own record of the request to keep the
# screen on (SetThreadExecutionState), so none of it may skip either.
# tst_black_bars looks for bars in real clips with a second mpv core and
# trims them with video-crop: with the pinned Windows libmpv here, a newer
# mpv than Linux's.
# tst_media_keys asks for the System Media Transport Controls of a real
# (hidden) window: Wine has them only in part, so that check may skip, with
# Wine's answer; the shared rules run in full.
# tst_manifest reads the app's manifest out of the built VideoPlayer.exe
# (resource 1 of type RT_MANIFEST) and checks that Windows takes it in a
# program that carries it; none of it may skip.
UNIT_TESTS = (("tst_sizing", "offscreen"), ("tst_container_crop", "offscreen"), ("tst_vr_view", "offscreen"),
              ("tst_matroska_start", "offscreen"), ("tst_ambisonic_sound", "offscreen"),
              ("tst_ts_joins", "offscreen"), ("tst_playlist", "offscreen"),
              ("tst_player", "offscreen"),
              ("tst_playback", "offscreen"), ("tst_single_instance", "offscreen"), ("tst_startup_trace", "offscreen"),
              ("tst_keep_awake", "offscreen"), ("tst_media_keys", "windows"),
              ("tst_black_bars", "offscreen"), ("tst_manifest", "offscreen"),
              ("tst_big_folder", "windows"), ("tst_odd_names", "windows"), ("tst_hdr_colour", "windows"))
NO_SKIPS = {"tst_hdr_colour", "tst_keep_awake", "tst_black_bars", "tst_manifest"}
# How long each test program may run before the check calls it hung: 300 s,
# and 600 s for tst_player. That one is a few hundred functions, and its
# time grows with each one added (passing, under Wine 9.0 on 4 cores: 278 s
# a few merges before, 292-297 s on 17 December 2026, 306 s on
# 18 December with every row run), so 300 s, once its time with room to
# spare, became a limit it met while passing. A hang is still caught: within a
# function by Qt Test's own watchdog (QTEST_FUNCTION_TIMEOUT, below), and
# anywhere else by this limit. A function that waits on something Wine
# does differently fails in its own row (QTRY's timeout) and says so; it is
# left out under Wine only once that is shown to be Wine's doing.
PROGRAM_TIMEOUTS = {"tst_player": 600}


def phase_tests(a):
    bindir = os.path.join(a.build, "bin")
    for name, platform in UNIT_TESTS:
        env = dict(os.environ, QT_QPA_PLATFORM=platform,
                   WINEPATH=winpath(os.path.join(a.qt, "bin")) + ";" + winpath(a.runtime_bin))
        if platform == "offscreen":
            env["QTEST_FUNCTION_TIMEOUT"] = "60000"
        else:
            # as tests/CMakeLists.txt gives the window tests (Qt 6.4's
            # watchdog caps the whole run, not each function)
            env.update(QTEST_FUNCTION_TIMEOUT="240000", LANG="C.UTF-8", LC_ALL="C.UTF-8",
                       VP_REQUIRE_PIXELS="1")
        exe = os.path.join(bindir, name + ".exe")
        if not os.path.isfile(exe):
            log(False, f"unit test {name}", "not built")
            continue
        # QtTest's own log file: under Wine its console output is lost when
        # stdout is a pipe
        logf = os.path.join(a.out, f"{name}.txt")
        rc, _, secs = run(["wine", exe, "-o", winpath(logf) + ",txt"], timeout=PROGRAM_TIMEOUTS.get(name, 300), env=env,
                          log_to=os.path.join(a.out, f"{name}-wine.log"))
        out = open(logf, errors="replace").read() if os.path.exists(logf) else ""
        m = re.search(r"Totals: (\d+) passed, (\d+) failed, (\d+) skipped", out)
        ok = rc == 0 and not (name in NO_SKIPS and (not m or int(m.group(3)) > 0))
        log(ok, f"unit test {name}", (m.group(0) if m else "no totals") + f", exit {rc}, {secs:.1f} s")


# ------------------------------------------------------------------- play --
def find_window(timeout=10.0, pid_hint=None):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for line in sh("wmctrl", "-lx").splitlines():
            parts = line.split(None, 4)
            if len(parts) >= 3 and "videoplayer" in parts[2].lower():
                return str(int(parts[0], 16))
        time.sleep(0.1)
    return None


def picture_stats(png):
    img = Image.open(png).convert("L")
    w, h = img.size
    # the middle of the window: the controls fade, the picture is centred
    box = img.crop((w // 6, h // 6, w - w // 6, h - h // 6))
    st = ImageStat.Stat(box)
    hist = box.histogram()
    nonblack = 1 - sum(hist[:24]) / max(1, box.size[0] * box.size[1])
    return {"size": [w, h], "mean": round(st.mean[0], 1), "stddev": round(st.stddev[0], 1),
            "nonblack": round(nonblack, 3)}


def mpv_play_time(text):
    """Seconds from mpv's "Starting playback..." to the end of the file
    ("EOF code"), by mpv's own clock in its log; None if either is missing."""
    start = re.search(r"\[\s*([\d.]+)\]\[\w\]\[cplayer\] Starting playback", text)
    end = re.search(r"\[\s*([\d.]+)\]\[\w\]\[cplayer\] EOF code", text)
    if not start or not end:
        return None
    return max(0.0, float(end.group(1)) - float(start.group(1)))


def format_check():
    """tests/formats/play_clips.py, loaded by path: the Linux format check's
    bar for how much of a file must play (clip_bar) and how loud its sound
    must get (AUDIBLE_PEAK), so both checks judge a file alike."""
    import importlib.util
    spec = importlib.util.spec_from_file_location(
        "play_clips", os.path.join(REPO, "tests", "formats", "play_clips.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def wav_sound(path):
    """The sound mpv's ao=pcm wrote: (seconds, peak in dB of full scale, or
    None for digital silence). Read from the data chunk to the end of the
    file, so a header whose sizes were never filled in (an app that
    crashed) still counts what was written. Raises ValueError for a file
    that isn't such a WAV."""
    import array
    import math
    import struct
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("not a WAV file")
    at, fmt, body = 12, None, None
    while at + 8 <= len(data):
        cid, size = data[at:at + 4], struct.unpack("<I", data[at + 4:at + 8])[0]
        if cid == b"fmt ":
            fmt = data[at + 8:at + 8 + size]
        elif cid == b"data":
            body = data[at + 8:]
            break
        at += 8 + size + (size & 1)
    if fmt is None or body is None:
        raise ValueError("no fmt or data chunk")
    tag, channels, rate, _, align, bits = struct.unpack("<HHIIHH", fmt[:16])
    if tag == 0xFFFE and len(fmt) >= 26:
        tag = struct.unpack("<H", fmt[24:26])[0]   # WAVE_FORMAT_EXTENSIBLE: its sub-format
    if not rate or not align:
        raise ValueError("no sample rate or frame size")
    body = body[:len(body) - len(body) % align]
    seconds = len(body) / align / rate
    # mpv writes the sample formats it plays in: unsigned 8-bit (an 8-bit
    # PCM file's own), signed 16, 32 and 64-bit, float and double.
    kinds = {(3, 32): ("f", 1.0, 0), (3, 64): ("d", 1.0, 0), (1, 8): ("B", 128.0, 128),
             (1, 16): ("h", 32768.0, 0), (1, 32): ("i", 2147483648.0, 0), (1, 64): ("q", 2.0 ** 63, 0)}
    if (tag, bits) not in kinds:
        raise ValueError(f"sample format {tag}/{bits} bits, not one mpv writes")
    code, full, zero = kinds[(tag, bits)]
    samples = array.array(code)
    samples.frombytes(body)
    if sys.byteorder != "little":
        samples.byteswap()
    loudest = max((abs(max(samples) - zero), abs(min(samples) - zero))) if samples else 0
    peak = 20 * math.log10(loudest / full) if loudest > 0 else None
    return seconds, peak


def sound_problems(r, clip, wav, judge_length):
    """What is wrong with the sound the app wrote (empty: fine). It must
    peak above the Linux format check's AUDIBLE_PEAK (-60 dB) and, with
    judge_length, last at least that check's share of the clip's length
    (play_clips.clip_bar: 75%, or a file cut short's own lower share).
    A video file's sound isn't timed here: it plays twice (loop-file=1),
    and how far a second play gets after a seek back to the start differs
    between containers (NSV and THP end at once, a damaged MPEG-TS starts
    again past its gap), so its length is judged from the picture instead
    (video_play_problems). Sets r["sound_seconds"], r["sound_peak"]."""
    fc = format_check()
    if not os.path.exists(wav):
        return ["the app wrote no sound (ao=pcm made no file)"]
    try:
        seconds, peak = wav_sound(wav)
    except (OSError, ValueError) as e:
        return [f"the sound file can't be read: {e}"]
    r["sound_seconds"] = round(seconds, 2)
    r["sound_peak"] = None if peak is None else round(peak, 1)
    problems = []
    bar = fc.clip_bar(clip, fc.PLAYED_BAR)
    if judge_length and seconds < bar * float(clip.get("duration") or 0):
        problems.append(f"only {seconds:.2f} s of sound played, less than {bar:.0%} of "
                        f"{float(clip.get('duration') or 0):g} s")
    if peak is None or peak <= fc.AUDIBLE_PEAK:
        problems.append("its sound is silent: peak " + ("-inf" if peak is None else f"{peak:.1f}")
                        + f" dB, not above {fc.AUDIBLE_PEAK:g} dB")
    if not problems:
        os.remove(wav)   # up to a few MB each: only a failing file's is kept, to listen to
    return problems


def video_play_end(text):
    """How far into the file the picture got on its first play, in seconds,
    by mpv's own log: where playback started (its first "playback restart
    complete @ <position>", above 0 for a file whose first picture comes
    late, as one cut from the middle of a stream does), plus the time from
    "Starting playback" to the picture's first end ("video EOF", or the
    video filters' "filter output EOF", whichever comes first). With a
    picture to keep time with, mpv plays in real time, so the time it took
    is how much it showed. None if the log has no start or no end."""
    start = re.search(r"\[\s*([\d.]+)\]\[\w\]\[cplayer\] Starting playback", text)
    if not start:
        return None
    t0 = float(start.group(1))
    at = re.search(r"\[cplayer\] playback restart complete @ (-?[\d.]+)", text[start.end():])
    for m in re.finditer(r"\[\s*([\d.]+)\]\[\w\]\[(?:cplayer\] video EOF|vf\] filter output EOF)", text):
        if float(m.group(1)) >= t0:
            return max(0.0, float(at.group(1)) if at else 0.0) + float(m.group(1)) - t0
    return None


def video_play_problems(r, clip, text):
    """A video file's picture must play on to the Linux format check's
    share of its length (play_clips.clip_bar), as its sound must for a
    file with no picture: a copy cut short at half its length reaches its
    end at half. One-frame files have no length to judge. Sets
    r["video_played"]."""
    if clip.get("one_frame"):
        return []
    fc = format_check()
    dur = float(clip.get("duration") or 0)
    end = video_play_end(text)
    r["video_played"] = None if end is None else round(end, 2)
    if end is None:
        return ["mpv's log shows no end to the picture's first play"]
    bar = fc.clip_bar(clip, fc.PLAYED_BAR)
    if end < bar * dur:
        return [f"only {end:.2f} s of the video played, less than {bar:.0%} of {dur:g} s"]
    return []


def play_one(a, exe, clip, clips_dir, outdir):
    name = clip["name"]
    path = os.path.join(clips_dir, clip["file"])
    logf = os.path.join(outdir, "logs", name + ".log")
    # mpv's own log: in this test build Qt's warnings don't reach stderr
    # under Wine, so the app's usual "VO:"/"AO:" lines are read from here
    mpvlog = os.path.join(outdir, "logs", name + ".mpv.log")
    if os.path.exists(mpvlog):
        os.remove(mpvlog)
    shot = os.path.join(outdir, "window", name + ".png")
    dur = float(clip.get("duration") or 2.0)
    refused = clip.get("expect") == "refused"
    is_video = clip.get("kind") == "video"
    has_audio = (clip.get("audio_codec") or "(none)") not in ("(none)", "\u2014", "-")
    # The sound goes to a WAV file (ao=pcm), not to a sound card, which
    # Wine here hasn't: how long it is and how loud tell that the file
    # played to its end with sound, as the Linux format check's measures
    # do. With ao=null, an exit code of 0 and mpv's "AO:" line were all
    # there was to see, and a copy cut short at half its length, or one
    # whose sound was silent, passed (the batch 11 look, December 2026).
    # mpv writes it as fast as it decodes when there is no picture to keep
    # time with, so a sound file takes less than its length here.
    wav = os.path.join(outdir, "sound", name + ".wav")
    if os.path.exists(wav):
        os.remove(wav)
    sound_opts = (["ao=pcm", "ao-pcm-file=" + winpath(wav)] if has_audio else ["ao=null"])
    # Video files play twice (loop-file=1), so the window can be photographed
    # while it shows the picture: Wine starts slower than Windows.
    opts = sound_opts + ["log-file=" + winpath(mpvlog)] + (["loop-file=1"] if is_video else []) + a.mpv_option
    args = ["wine", exe, "--exit-on-end"]
    for o in opts:
        args += ["--mpv-option", o]
    args.append(winpath(path))
    t0 = time.monotonic()
    with open(logf, "w") as lf:
        p = subprocess.Popen(args, stdout=lf, stderr=subprocess.STDOUT, env=app_env())
    picture = None
    tries = []
    no_grab = None
    quit_before_grab = None   # s: the app had quit before the first picture was taken
    if is_video and clip.get("control") != "unplayable" and not refused:
        # wait for the first frame to reach the renderer, then photograph the
        # window; try again a few times while it plays (a 4K frame can take a
        # moment longer to appear in software)
        end = time.monotonic() + 40
        while time.monotonic() < end and p.poll() is None:
            if os.path.exists(mpvlog) and "VO: [libmpv]" in open(mpvlog, errors="replace").read():
                break
            time.sleep(0.05)
        time.sleep(min(0.6, dur * 0.4))
        w = find_window(2.0)
        sh("xdotool", "mousemove", "0", "0")
        for _ in range(8):
            if not w or p.poll() is not None:
                if p.poll() is not None and not tries:
                    quit_before_grab = time.monotonic() - t0
                break
            why = grab(w, shot + ".try.png", f"play {name}", alive=lambda: p.poll() is None)
            if why and "import failed" not in why:
                no_grab = why
                break   # it hung twice, or the app has quit: no third wait
            try:
                st = picture_stats(shot + ".try.png")
            except Exception as e:  # noqa: BLE001 - reported, not fatal
                st = {"error": str(e)}
            tries.append(st)
            if "error" not in st and (picture is None or st["nonblack"] > picture.get("nonblack", -1)):
                picture = st
                shutil.copyfile(shot + ".try.png", shot)
            if "error" not in st and st["nonblack"] >= 0.25 and st["stddev"] >= 8:
                break
            time.sleep(0.35)
        if os.path.exists(shot + ".try.png"):
            os.remove(shot + ".try.png")
        if picture is None and tries:
            picture = tries[-1]
    timeout = max(60, dur * 2 * 10 + 30)
    try:
        rc = p.wait(timeout=max(1, timeout - (time.monotonic() - t0)))
    except subprocess.TimeoutExpired:
        p.kill()
        rc = "timeout"
    secs = time.monotonic() - t0
    text = open(logf, errors="replace").read()
    if os.path.exists(mpvlog):
        text += open(mpvlog, errors="replace").read()
    r = {"name": name, "file": clip["file"], "container": clip.get("container"),
         "video": clip.get("video_codec"), "audio": clip.get("audio_codec"),
         "exit": rc, "seconds": round(secs, 1), "picture": picture, "picture_tries": len(tries),
         "problems": []}
    m = re.search(r"VO: \[libmpv\] (\d+x\d+ \S+)", text)
    r["vo"] = m.group(1) if m else None
    m = re.search(r"AO: \[(?:null|pcm)\] (.+)", text)
    r["ao"] = m.group(1).strip() if m else None
    if refused:
        return refused_verdict(r, clip, text, secs)
    if clip.get("control") == "unplayable":
        r["passed"] = rc == 1
        r["problems"] = [] if r["passed"] else [f"expected exit code 1, got {rc}"]
        return r
    if rc != 0:
        r["problems"].append(f"exit code {rc}")
    if is_video and not r["vo"]:
        r["problems"].append("no picture through libmpv's OpenGL renderer")
    if has_audio and not r["ao"]:
        r["problems"].append("no sound decoded")
    if has_audio and rc != "timeout":
        r["problems"] += sound_problems(r, clip, wav, judge_length=not is_video)
    if is_video and rc != "timeout":
        r["problems"] += video_play_problems(r, clip, text)
    if is_video:
        if no_grab and (not picture or "error" in picture):
            r["problems"].append(f"no picture of the window taken while it played: {no_grab}")
        elif not picture or "error" in picture:
            why = ""
            if quit_before_grab is not None:
                # Say why: an app that quit this early has played the file
                # for less than it lasts (video files play twice here), as
                # raw Dirac did on Windows when its own timing was dropped
                # (#303). mpv's log tells how long it played.
                why = f": the app had quit by {quit_before_grab:.1f} s after it started"
                played = mpv_play_time(text)
                if played is not None:
                    why += f", and mpv played it for {played:.1f} s (a {dur:g} s file, played twice here)"
            r["problems"].append("no picture of the window taken while it played" + why)
        elif picture["nonblack"] < 0.25 or picture["stddev"] < 8:
            r["problems"].append(f"window shows a black or flat picture ({picture})")
    if clip.get("control"):
        r["passed"] = control_caught(clip["control"], r["problems"])
        if not r["passed"]:
            r["problems"].insert(0, f"control did not fail as expected ({clip['control']})")
        return r
    r["passed"] = not r["problems"]
    return r


# What must be the only problems found with each control this check plays
# (play_one; "unplayable" is judged by its exit code alone). A control
# passes when it fails, and for that reason only, as the Linux format check
# counts its controls (tests/formats/play_clips.py).
CONTROL_PROBLEMS = {
    # the app must play it normally: only the picture check may object
    "black": lambda p: "black or flat" in p,
    # it plays to its end, decoded: only its sound's level may object
    "silent": lambda p: "is silent" in p,
    # a song cut off short of the 75% bar, its header stating the whole
    # length (generate_clips.py, CUT_SONGS): it plays to its cut, loud, and
    # only the sound's length may object (sound_problems), as on Linux,
    # where the sound decoded in all must catch it ("its sound ran out at")
    "ran_out": lambda p: p.startswith("only ") and " s of sound played, less than " in p,
}


def control_caught(control, problems):
    """Whether a control failed as it must: some problem was found, and
    every one is the kind CONTROL_PROBLEMS names for it. A control this
    check has no rule for never counts as caught, so it can't pass by
    playing cleanly."""
    rule = CONTROL_PROBLEMS.get(control)
    return bool(rule) and bool(problems) and all(rule(p) for p in problems)


# A damaged or unplayable file must be refused within this many seconds: the
# format test's limit (tests/formats/play_clips.py, 10 s) plus the time Wine
# takes to start the app.
REFUSE_WITHIN = 20.0


def refused_verdict(r, clip, text, secs):
    """A file the manifest marks expect=refused: the app must give up on its
    own, quickly, with exit code 1 (--exit-on-end), and draw no picture of
    it. Playing it, hanging on it or reporting success is a failure. The
    app's message ("Can't play <file>: <reason>") is checked when it reaches
    the log; under Wine Qt's warnings often don't, so its absence isn't one."""
    r["refused"] = True
    rc = r["exit"]
    if rc == "timeout":
        r["problems"].append("the app hung on it (killed)")
    elif rc == 0:
        r["problems"].append("the app reported success for a file it should refuse")
    elif rc != 1:
        r["problems"].append(f"expected exit code 1, got {rc}")
    elif secs > REFUSE_WITHIN:
        r["problems"].append(f"the app took {secs:.0f} s to give up")
    if r["vo"]:
        r["problems"].append(f"the app drew a picture of it ({r['vo']})")
    m = re.search(r"Can't play (.+)", text)
    r["message"] = m.group(1).strip() if m else None
    # the reason after "<file>: ": the file's own name may hold the word
    reason = r["message"].split(clip.get("file", "") + ": ", 1)[-1] if r["message"] else ""
    want = clip.get("message_has")
    if r["message"] and want and want.lower() not in reason.lower():
        r["problems"].append(f"the app's message does not mention \"{want}\": {r['message']}")
    r["passed"] = not r["problems"]
    return r


def offered_names():
    """The names of the offered types' samples, as tests/formats/
    offered_clips.py lists them today (generate_clips.py --offered makes
    them). Loaded by path, as generate_clips.py loads it."""
    import importlib.util
    here = os.path.join(REPO, "tests", "formats")
    spec = importlib.util.spec_from_file_location("generate_clips", os.path.join(here, "generate_clips.py"))
    gen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen)
    return [c["name"] for c in gen.offered_module().offered(gen)]


# Controls only the Linux format check's moving-picture test can fail
# (generate_clips.py, CONTROLS).
MOVING_PICTURE_CONTROLS = ("still", "still_late", "lost_late")
# ... and those only its tests that the sound is heard from near its start,
# still heard late, and to near its end, can fail.
LINUX_ONLY_CONTROLS = MOVING_PICTURE_CONTROLS + ("silent_late", "silent_end", "silent_start")


def clips_to_play(manifest, offered, only=None, no_offered=False):
    """The manifest's clips this phase plays, in its order, and the offered
    types' samples it should hold and doesn't. offered: the names of every
    offered type's sample (offered_names()). With `only`, just those names,
    and nothing counts as missing; with no_offered, none of the offered
    samples, and none missing either."""
    # The silent control (a WAV of digital silence) is played too: it must
    # fail by its sound's level, which play_one measures from what the app
    # wrote (sound_problems). The still one (colour bars that never change)
    # and the two that freeze or go black halfway must fail the Linux format
    # check's test that the picture moves (tests/formats/play_clips.py,
    # MOVE_GAP, move_pair), which this check doesn't take: here they would
    # play and pass, which for a control would read as "failed as expected"
    # (or, the black one, fail if its window picture fell in its black half).
    # So would the silent-late one (a tone for 1 s, then silence), made for
    # the Linux check's test that the sound is still heard late in the clip
    # (play_clips.py, LATE_SOUND), and the silent-end one (a tone for 2.1 s
    # of 3, then silence), made for its test that the sound is heard to
    # near its end (SOUND_TO_END).
    clips = [c for c in manifest["clips"] + manifest.get("controls", [])
             if c.get("control") not in LINUX_ONLY_CONTROLS]
    offered = set(offered)
    if no_offered:
        clips = [c for c in clips if not (c.get("offered") or c["name"] in offered)]
    if only:
        keep = set(only.split(","))
        return [c for c in clips if c["name"] in keep], []
    if no_offered:
        return clips, []
    # Only a sample that was made counts: one the clip maker skipped (listed
    # under "skipped") is as missing as one never tried.
    have = {c["name"] for c in manifest["clips"] + manifest.get("controls", [])}
    return clips, [n for n in sorted(offered) if n not in have]


def phase_play(a):
    exe = prefix_path(INSTALL_DIR_WIN + r"\VideoPlayer.exe")
    manifest = json.load(open(os.path.join(a.clips, "manifest.json")))
    outdir = os.path.join(a.out, "play")
    for sub in ("logs", "window", "sound"):
        os.makedirs(os.path.join(outdir, sub), exist_ok=True)
    offered = offered_names()
    clips, missing = clips_to_play(manifest, offered, a.only, a.no_offered)
    is_offered = {c["name"]: bool(c.get("offered") or c["name"] in offered) for c in clips}
    if not a.only and not a.no_offered:
        # A clips folder made without --offered would play only the main
        # list and still pass: the types that only offered_clips.py samples
        # would go unchecked on Windows.
        log(not missing, "the clips include a sample of every other file type the app offers",
            f"{len(offered) - len(missing)} of {len(offered)}"
            + (f"; missing: {' '.join(missing[:12])}{' ...' if len(missing) > 12 else ''} (make the clips "
               "with tests/formats/generate_clips.py --offered, as build-and-test.sh does)" if missing else ""))
    elif a.no_offered:
        note(f"the samples of the {len(offered)} other offered file types are left out (--no-offered)")
    rows = []
    for clip in clips:
        r = play_one(a, exe, clip, a.clips, outdir)
        r["offered"] = is_offered[clip["name"]]
        rows.append(r)
        mark = " [offered]" if r["offered"] else ""
        what = f"play {r['name']}{mark} ({r['container']}; {r['video'] or '-'} / {r['audio'] or '-'})"
        if clip.get("control"):
            what = f"control {r['name']} must fail ({clip['control']})"
        elif r.get("refused"):
            what = f"refuse {r['name']}{mark} ({r['container']}) with exit code 1"
        pic = r["picture"]
        detail = f"exit {r['exit']}, {r['seconds']} s"
        if r["vo"]:
            detail += f", VO {r['vo']}"
        if r.get("sound_seconds") is not None:
            detail += f", sound {r['sound_seconds']:g} s" + (
                f" peaking at {r['sound_peak']:g} dB" if r.get("sound_peak") is not None else ", silent")
        if r.get("video_played") is not None:
            detail += f", video to {r['video_played']:g} s"
        if pic and "nonblack" in pic:
            detail += f", window {pic['size'][0]}x{pic['size'][1]} {int(pic['nonblack'] * 100)}% lit"
            if r["picture_tries"] > 1:
                detail += f" (picture {r['picture_tries']} tries)"
        if r.get("refused"):
            detail += (f", message: {r['message']}" if r["message"]
                       else ", its message didn't reach the log (usual under Wine)")
        if r["problems"] and (not clip.get("control") or not r["passed"]):
            detail += "; " + "; ".join(r["problems"])
        log(r["passed"], what, detail)
    json.dump(rows, open(os.path.join(outdir, "results.json"), "w"), indent=1)
    by_name = {c["name"]: c for c in clips}
    to_play = [c for c in clips if not c.get("control") and c.get("expect") != "refused"]
    to_refuse = [c for c in clips if c.get("expect") == "refused"]
    played = [r for r in rows if r["passed"] and not by_name[r["name"]].get("control") and not r.get("refused")]
    refused = [r for r in rows if r["passed"] and r.get("refused")]
    note(f"{len(played)} of {len(to_play)} clips played; {len(refused)} of {len(to_refuse)} damaged or "
         "unplayable files refused as they should be")
    off_play = [c for c in to_play if is_offered[c["name"]]]
    if off_play or missing:
        off_played = [r for r in played if r["offered"]]
        note(f"of those to play: {len(played) - len(off_played)} of {len(to_play) - len(off_play)} from the main "
             f"list, {len(off_played)} of {len(off_play)} samples of other offered types"
             + (f" ({len(missing)} more offered types have no sample in the clips folder)" if missing else ""))


# ---------------------------------------------------------- window / Fit --
# The same checks as the Linux window-size review (reviews/fit-resize-repro),
# with the app started through Wine.
COLOR_CLIPS = [("color_160x90.mp4", (160, 90)), ("color_3840x2160.mp4", (3840, 2160)),
               ("color_720x1280.mp4", (720, 1280)), ("color_1920x804.mp4", (1920, 804)),
               ("color_160x90_rotated90.mp4", (90, 160)), ("color_720x480_tallpixels.mp4", (720, 540)),
               ("color_40x3200.mp4", (40, 3200))]


def geom(w):
    d = {}
    for line in sh("xwininfo", "-id", w).splitlines():
        line = line.strip()
        for k in ("Absolute upper-left X", "Absolute upper-left Y", "Width", "Height"):
            if line.startswith(k + ":"):
                d[k] = int(line.split(":")[1])
    return (d["Absolute upper-left X"], d["Absolute upper-left Y"], d["Width"], d["Height"])


def frame_extents(w):
    out = sh("xprop", "-id", w, "_NET_FRAME_EXTENTS")
    try:
        return tuple(int(x) for x in out.split("=")[1].split(","))
    except Exception:  # noqa: BLE001
        return 0, 0, 0, 0


def workarea():
    out = sh("xprop", "-root", "_NET_WORKAREA")
    return tuple(int(v) for v in out.split("=")[1].split(",")[:4])


def blue(c):
    return abs(c[0] - 0x2f) < 40 and abs(c[1] - 0x8f) < 40 and abs(c[2] - 0xd8) < 40


def black(c):
    return c[0] < 40 and c[1] < 40 and c[2] < 40


def shot(w, path, what):
    """The window `w`, cut from a screenshot of the screen. None if no
    screenshot could be taken: then the check `what` is logged as failed,
    with the reason, and the caller skips it."""
    why = grab("root", path, what)
    if why:
        log(False, what, "no screenshot: " + why)
        return None
    x, y, ww, hh = geom(w)
    img = Image.open(path).convert("RGB").crop((x, y, x + ww, y + hh))
    img.save(path)
    return img


def picture_box(img):
    w, h = img.size
    px = img.load()
    row = [blue(px[x, h // 2]) for x in range(w)]
    col = [blue(px[w // 2, y]) for y in range(h)]
    if not any(row) or not any(col):
        return None
    l = row.index(True); r = w - 1 - row[::-1].index(True)
    t = col.index(True); b = h - 1 - col[::-1].index(True)
    return l, t, r - l + 1, b - t + 1


def edge_black(img):
    w, h = img.size
    px = img.load()
    return (sum(black(px[x, 0]) for x in range(w)), sum(black(px[x, h - 1]) for x in range(w)),
            sum(black(px[0, y]) for y in range(h)), sum(black(px[w - 1, y]) for y in range(h)))


def key(w, k):
    activate(w)
    time.sleep(0.15)
    sh("xdotool", "key", k)


def title(w):
    return sh("xdotool", "getwindowname", w)


# The window's title while a file plays: "<file name> — Video Player"
# (MainWindow::updateTitle()); "Video Player" alone with nothing loaded.
APP_NAME = "Video Player"


def playing(w):
    """The file name that the window's title says plays, whole ("" if none).
    Compared whole, never by its beginning: color_160x90.mp4 is the
    beginning of color_160x90_rotated90.mp4's name. The dash before the
    app's name is cut by the space before it, not matched, so the check
    doesn't hang on how an X tool spells a character outside ASCII."""
    t = title(w)
    if not t.endswith(" " + APP_NAME):
        return ""
    head = t[:-len(APP_NAME)].rstrip()   # "<file name> —"
    return head.rsplit(" ", 1)[0] if " " in head else ""


def goto(w, name):
    """Plays the clip whose file name is exactly `name`, by the keys a user
    would press: B (Previous) to the top of the list, then N (Next). The
    order of the list doesn't matter: the app lists the biggest file first
    by default."""
    for k in ["b"] * 8 + ["n"] * 8:
        if playing(w) == name:
            return True
        key(w, k)
        time.sleep(0.9)
    return playing(w) == name


def settled(w, still=1.5, within=12.0):
    """The window's geometry once it has stopped changing for `still` s (an
    automatic Fit waits for the picture's size, then the window manager)."""
    end = time.monotonic() + within
    g = geom(w)
    since = time.monotonic()
    while time.monotonic() < end:
        time.sleep(0.25)
        g2 = geom(w)
        if g2 != g:
            g, since = g2, time.monotonic()
        elif time.monotonic() - since >= still:
            break
    return g


def quiet(t=3.0):
    sh("xdotool", "mousemove", "0", "0")
    time.sleep(t)


def onscreen(w):
    x, y, ww, hh = geom(w)
    l, r, t, b = frame_extents(w)
    wx, wy, waw, wah = workarea()
    inside = x >= wx and y - t >= wy and x + ww <= wx + waw and y + hh <= wy + wah
    return inside, f"client {x},{y} {ww}x{hh}, frame l{l} r{r} t{t} b{b}, free area {wx},{wy} {waw}x{wah}"


def check_fill(w, name, video, shots):
    quiet(2.8)
    img = shot(w, os.path.join(shots, name + ".png"), f"{name}: picture fills the window keeping its shape")
    if img is None:
        return
    box = picture_box(img)
    W, H = img.size
    if not box:
        log(False, f"{name}: picture fills the window keeping its shape", "no picture found in the window")
        return
    l, t, bw, bh = box
    va = video[0] / video[1]
    pa = bw / bh
    fills = (bw >= W - 2) or (bh >= H - 2)
    centred = abs(l - (W - l - bw)) <= 2 and abs(t - (H - t - bh)) <= 2
    aspect_ok = abs(pa - va) / va < max(0.02, 2.0 / min(bw, bh))
    log(fills and centred and aspect_ok, f"{name}: picture fills the window keeping its shape",
        f"window {W}x{H}, picture {bw}x{bh} at {l},{t}, shape {pa:.3f} (video {va:.3f})")


def start_app(a, files, logname):
    exe = prefix_path(INSTALL_DIR_WIN + r"\VideoPlayer.exe")
    args = ["wine", exe, "--mpv-option=ao=null", "--mpv-option=loop-file=inf"]
    args += [f"--mpv-option={o}" for o in a.mpv_option]
    args += [winpath(f) for f in files]
    with open(os.path.join(a.out, logname), "w") as lf:   # the app keeps its own copy
        p = subprocess.Popen(args, stdout=lf, stderr=subprocess.STDOUT, env=app_env())
    time.sleep(3.0)
    return p


def quit_app(w, p):
    """Ctrl+Q first (the app's Quit shortcut on Linux and macOS); on Windows
    Qt has no standard Quit key, so then close the window as its close button
    does. Returns the exit code."""
    key(w, "ctrl+q")
    try:
        rc = p.wait(5)
        note("Ctrl+Q quit the app")
        return rc
    except subprocess.TimeoutExpired:
        note("Ctrl+Q did nothing: Qt's standard Quit key is empty on Windows; closing the window instead")
    sh("wmctrl", "-i", "-c", hex(int(w)))
    try:
        return p.wait(20)
    except subprocess.TimeoutExpired:
        p.kill()
        return "hung"


# "Fit Every Video Automatically" (the right-click menu) is off unless the
# person turned it on; the app keeps that choice in its settings, as
# view/autoFit. The checks set it there between starts, as the menu would
# have left it: clicking a Qt menu through Wine isn't reliable enough.
def settings_ini(a):
    return os.path.join(a.out, "app-settings", "VideoPlayer", "Video Player.ini")


def set_auto_fit(a, on):
    """on: True or False saves that choice; None removes it (the default)."""
    path = settings_ini(a)
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(path) else []
    out, section, done = [], None, False
    for line in lines:
        st = line.strip()
        if st.startswith("[") and st.endswith("]"):
            if section == "view" and not done and on is not None:
                at = len(out)
                while at and not out[at - 1].strip():
                    at -= 1   # before the blank line that ends the section
                out.insert(at, f"autoFit={'true' if on else 'false'}")
                done = True
            section = st[1:-1]
        elif section == "view" and st.split("=", 1)[0].strip() == "autoFit":
            continue
        out.append(line)
    if section == "view" and not done and on is not None:
        out.append(f"autoFit={'true' if on else 'false'}")
        done = True
    if not done and on is not None:
        out += ["", "[view]", f"autoFit={'true' if on else 'false'}"]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")


def check_fitted(w, c, v, shots, what):
    """The window as Fit makes it for this video: inside the free screen
    area, as large as it allows, with no black bars (a very thin picture
    gets side bars), and pressing Fit (W) again changes nothing."""
    g = settled(w)
    ok, d = onscreen(w)
    log(ok, f"{what} {c}: window and title bar inside the free screen area", d)
    quiet(2.8)
    thin = c == "color_40x3200.mp4"
    img = shot(w, os.path.join(shots, what.replace(" ", "_").lower() + "_" + c + ".png"),
               f"{what} {c}: " + ("side bars only" if thin else "no black bars"))
    e = edge_black(img) if img is not None else None
    if thin:
        if e is not None:
            note(f"{what} {c}: very thin picture, side bars expected (edges black t{e[0]} b{e[1]} l{e[2]} "
                 f"r{e[3]}, window {g[2]}x{g[3]})")
    else:
        if e is not None:
            log(sum(e) == 0, f"{what} {c}: no black bars",
                f"black edge pixels t{e[0]} b{e[1]} l{e[2]} r{e[3]}, window {g[2]}x{g[3]}")
        l, r, t, b = frame_extents(w)
        wx2, wy2, waw2, wah2 = workarea()
        slack_w = waw2 - (g[2] + l + r)
        slack_h = wah2 - (g[3] + t + b)
        log(min(slack_w, slack_h) <= 8, f"{what} {c}: as large as the free screen area allows",
            f"spare {slack_w} px across, {slack_h} px down")
    return g


def window_auto_fit(a, shots):
    """Fit Every Video Automatically turned on, as the person can in the
    right-click menu: each video that starts resizes the window as Fit
    would, also from a size the person set, and the picture fills it
    keeping its shape."""
    set_auto_fit(a, True)   # the person's choice (off by default)
    p = start_app(a, [os.path.join(a.color_clips, c) for c, _ in COLOR_CLIPS], "window-autofit-app.log")
    w = find_window(30)
    if not w:
        log(False, "auto-fit: the app opened a window")
        p.kill()
        return
    log(True, "auto-fit: the app opened a window", f"{settled(w)}; {onscreen(w)[1]}")
    wx, wy, waw, wah = workarea()
    for c, v in COLOR_CLIPS:
        changes = playing(w) != c
        if changes:
            # The person's own size first: the automatic fit replaces it
            # when the file changes.
            sh("xdotool", "windowmove", "--sync", w, str(wx + 30), str(wy + 40))
            resize(w, waw // 2, wah // 2)
            time.sleep(1.0)
            half = geom(w)
        if not goto(w, c):
            log(False, f"auto-fit {c}: the app plays it", f"title {title(w)!r}")
            continue
        time.sleep(1.0)
        g = check_fitted(w, c, v, shots, "Auto-fit")
        if changes and c in ("color_3840x2160.mp4", "color_720x1280.mp4", "color_1920x804.mp4",
                             "color_160x90_rotated90.mp4"):
            # these shapes can't fit half the free area exactly
            log((g[2], g[3]) != (half[2], half[3]), f"auto-fit {c}: the window left the size it had to fit the video",
                f"{g[2]}x{g[3]}, before {half[2]}x{half[3]}")
        check_fill(w, "autofit_" + c, v, shots)
        key(w, "w")   # Fit by hand: already fitted, so nothing changes
        time.sleep(1.0)
        g2 = settled(w)
        log(abs(g2[2] - g[2]) <= 2 and abs(g2[3] - g[3]) <= 2,
            f"auto-fit {c}: the same size Fit gives", f"automatic {g[2]}x{g[3]}, Fit {g2[2]}x{g2[3]}")
    rc = quit_app(w, p)
    log(rc == 0, "auto-fit: closing the window quits the app cleanly", f"exit {rc}")


# Films with black bars stored in the picture (docs/sizing.md, "Bars inside
# the picture"), from tests/data: Fit trims them, and the window takes the
# shape of the picture without them (shapes as found on Linux: the bars and
# 2 rows or columns more, give or take the encoder's dim edge row), and the
# seconds to wait after the fit before the picture is checked: for the
# 10-bit HEVC clip, until the look's second round has met its uneven edge
# (2 and 1 rows more, within the margin cut beyond the bars: the trim and
# the window stay, with no thin black line at the top and bottom).
BAR_CLIPS = [("bars_letterbox.mp4", 640 / 266, 0), ("bars_pillarbox.mp4", 477 / 360, 0),
             ("bars_edge_hevc10.mkv", 640 / 266, 10)]
TEST_DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tests", "data")


def phase_window(a):
    shots = os.path.join(a.out, "window")
    os.makedirs(shots, exist_ok=True)
    window_auto_fit(a, shots)
    # As shipped, nothing saved: off, so the person's window size stays (the
    # goal's first rule).
    set_auto_fit(a, None)   # never chosen: off by default
    p = start_app(a, [os.path.join(a.color_clips, c) for c, _ in COLOR_CLIPS], "window-app.log")
    w = find_window(30)
    if not w:
        log(False, "window: the app opened a window")
        p.kill()
        return
    time.sleep(1.5)
    log(True, "window: the app opened a window", f"{geom(w)}; {onscreen(w)[1]}")
    note("Fit Every Video Automatically is off from here on (never chosen: the app's default)")
    wx, wy, waw, wah = workarea()
    sh("xdotool", "windowmove", "--sync", w, str(wx + 30), str(wy + 40))
    resize(w, waw // 2, wah // 2)
    time.sleep(1.5)
    user = geom(w)
    note(f"user's size: {user[2]}x{user[3]} at {user[0]},{user[1]} (half the free area)")
    for c, v in COLOR_CLIPS:
        played = goto(w, c)
        time.sleep(1.5)
        g = geom(w)
        log(played and g == user, f"{c}: window keeps the user's size after the file changed",
            f"{g} vs {user}" + ("" if played else f"; not playing it: title {title(w)!r}"))
        check_fill(w, c, v, shots)
    for c, v in [("color_3840x2160.mp4", (3840, 2160)), ("color_720x1280.mp4", (720, 1280)),
                 ("color_1920x804.mp4", (1920, 804)), ("color_40x3200.mp4", (40, 3200))]:
        sh("xdotool", "windowmove", "--sync", w, str(wx + 30), str(wy + 40))
        resize(w, user[2], user[3])
        time.sleep(1.0)
        goto(w, c)
        key(w, "w")   # Fit (F is fullscreen since the first-use fixes)
        time.sleep(2.0)
        check_fitted(w, c, v, shots, "Fit")
    resize(w, 700, 450)
    sh("xdotool", "windowmove", "--sync", w, str(wx + 100), str(wy + 120))
    time.sleep(2.0)
    g = geom(w)
    log((g[2], g[3]) == (700, 450), "a resize by hand after Fit is kept", str(g))
    sh("xdotool", "windowmove", "--sync", w, str(wx + 50), str(wy + 70))
    resize(w, 880, 500)
    time.sleep(1.5)
    own = geom(w)
    # Fit, then Undo (Ctrl+Z): the person's own size and place come back to
    # the pixel. At 150 % 880 px is 586.67 logical pixels, which Qt alone
    # would make 881 again.
    key(w, "w")
    time.sleep(2.0)
    fitted = geom(w)
    key(w, "ctrl+z")
    time.sleep(1.5)
    back = geom(w)
    log(fitted != own and back == own, "Undo after Fit brings back the person's size and place exactly",
        f"{back[2]}x{back[3]} at {back[0]},{back[1]}; before the Fit {own[2]}x{own[3]} at {own[0]},{own[1]}; "
        f"fitted {fitted[2]}x{fitted[3]} at {fitted[0]},{fitted[1]}")
    # What the restart phase checks: this size and place, by the person's hand.
    sh("xdotool", "windowmove", "--sync", w, str(wx + 50), str(wy + 70))
    resize(w, 880, 500)
    time.sleep(1.5)
    final = geom(w)
    rc = quit_app(w, p)
    log(rc == 0, "closing the window quits the app cleanly", f"exit {rc}")
    json.dump({"final": final}, open(os.path.join(a.out, "window-final.json"), "w"))


def phase_restart(a):
    try:
        final = json.load(open(os.path.join(a.out, "window-final.json")))["final"]
    except OSError:
        log(False, "restart: needs the window phase first")
        return
    shots = os.path.join(a.out, "window")
    p = start_app(a, [os.path.join(a.color_clips, "color_720x1280.mp4")], "restart-app.log")
    w = find_window(30)
    if not w:
        log(False, "restart: the app opened a window")
        p.kill()
        return
    time.sleep(1.5)
    g = geom(w)
    ok, d = onscreen(w)
    log((g[2], g[3]) == (final[2], final[3]), "restart: the window comes back at the size it had when it quit",
        f"now {g[2]}x{g[3]} at {g[0]},{g[1]}; before quitting {final[2]}x{final[3]} at {final[0]},{final[1]}")
    log(ok, "restart: window on screen", d)
    check_fill(w, "restart portrait", (720, 1280), shots)
    quit_app(w, p)
    check_settings_kept_apart(a)
    restart_auto_fit(a, shots, final)


def same_place(g, want, what):
    """Logs whether the window `g` has the size and place `want`."""
    log(g == tuple(want), what, f"now {g[2]}x{g[3]} at {g[0]},{g[1]}; "
        f"the person's {want[2]}x{want[3]} at {want[0]},{want[1]}")


def restart_auto_fit(a, shots, kept):
    """Restarts with "Fit Every Video Automatically" turned on, as the
    person can in the right-click menu (docs/sizing.md, rules 1 and 3): the size and place from
    before quitting come back (MainWindow restores them before any file
    plays), then a video that starts is fitted as the Fit button fits it,
    unless the window already has that size, which stays where the person
    put it. `kept` is the size and place the person gave the window last
    (the window phase's last), which the restart with it off kept."""
    set_auto_fit(a, True)   # the person's choice (off by default)
    # Nothing to play: nothing to fit, so the window is as it was.
    p = start_app(a, [], "restart-autofit-empty-app.log")
    w = find_window(30)
    if not w:
        log(False, "restart, auto-fit on, no file: the app opened a window")
        p.kill()
        return
    g = settled(w)
    same_place(g, kept, "restart, auto-fit on, no file: the window comes back at the size and place the person gave it")
    ok, d = onscreen(w)
    log(ok, "restart, auto-fit on, no file: window on screen", d)
    rc = quit_app(w, p)
    log(rc == 0, "restart, auto-fit on, no file: closing the window quits the app cleanly", f"exit {rc}")

    # A video of another shape: fitted as it starts. A tall one: a window
    # as wide as the screen can't come back exactly under Wine, whose
    # frame the app reads as 0 px at the sides, so the window manager
    # makes the new window 2 px narrower to fit its own 1 px borders, and
    # the automatic Fit fits it again, in the middle.
    c, v = "color_720x1280.mp4", (720, 1280)
    p = start_app(a, [os.path.join(a.color_clips, c)], "restart-autofit-app.log")
    w = find_window(30)
    if not w:
        log(False, "restart, auto-fit on: the app opened a window")
        p.kill()
        return
    for _ in range(20):
        if playing(w) == c:
            break
        time.sleep(0.5)
    if playing(w) != c:
        log(False, f"restart, auto-fit on: the app plays {c}", f"title {title(w)!r}")
        quit_app(w, p)
        return
    time.sleep(1.0)
    g = fitted = check_fitted(w, c, v, shots, "Restart auto-fit")
    log((g[2], g[3]) != (kept[2], kept[3]),
        f"restart, auto-fit on {c}: the window left the size it came back at, to fit the video",
        f"{g[2]}x{g[3]}, came back at {kept[2]}x{kept[3]}")
    check_fill(w, "restart_autofit_" + c, v, shots)
    # The person moves the fitted window away from the middle, where Fit
    # put it, to the edge of the free area it doesn't fill, title bar and
    # all on screen (a title bar out of reach is a lost window, which the
    # next start puts back in the middle): same size, own place.
    wx, wy, waw, wah = workarea()
    l, r, t, b = frame_extents(w)
    across = wah - (g[3] + t + b) < waw - (g[2] + l + r)   # Fit filled the height: moved across
    if across:
        to = (wx + l, g[1])   # xdotool places the client area, inside the frame
    else:
        to = (g[0], wy + t)
    sh("xdotool", "windowmove", "--sync", w, str(to[0]), str(to[1]))
    time.sleep(1.5)
    moved = settled(w)
    ok, d = onscreen(w)
    log(ok and (moved[2], moved[3]) == (g[2], g[3]) and abs(moved[1] - g[1]) + abs(moved[0] - g[0]) >= 20,
        "restart, auto-fit on: the person moved the fitted window to a place of their own, on screen",
        f"{moved[2]}x{moved[3]} at {moved[0]},{moved[1]}; fitted at {g[0]},{g[1]}; {d}")
    rc = quit_app(w, p)
    log(rc == 0, "restart, auto-fit on: closing the window quits the app cleanly", f"exit {rc}")

    # The same video again: the window comes back fitted, so it stays.
    p = start_app(a, [os.path.join(a.color_clips, c)], "restart-autofit-again-app.log")
    w = find_window(30)
    if not w:
        log(False, "restart again, auto-fit on: the app opened a window")
        p.kill()
        return
    for _ in range(20):
        if playing(w) == c:
            break
        time.sleep(0.5)
    played = playing(w) == c
    log(played, f"restart again, auto-fit on: the app plays {c}", f"title {title(w)!r}")
    time.sleep(1.0)
    g = settled(w)
    # Exactly along the side the person moved it; along the side Fit
    # filled, within the window manager's nudge: the app reads Wine's frame
    # as a 30 px title bar and no border, the real one has 20 and 5, so
    # openbox moves a new window that fills the height up by its 5 px
    # bottom border (by its side borders, one that fills the width).
    lr, rr, tr, br = frame_extents(w)
    nudge = br if across else lr + rr
    i, j = (0, 1) if across else (1, 0)
    log((g[2], g[3]) == (moved[2], moved[3]) and g[i] == moved[i] and abs(g[j] - moved[j]) <= nudge,
        f"restart again, auto-fit on {c}: the fitted window comes back at its size and where the person put it, "
        "and stays there",
        f"now {g[2]}x{g[3]} at {g[0]},{g[1]}; when it quit {moved[2]}x{moved[3]} at {moved[0]},{moved[1]} "
        f"(Fit's place {fitted[0]},{fitted[1]}; {'x' if across else 'y'} exact, the other within {nudge} px)")
    ok, d = onscreen(w)
    log(ok, "restart again, auto-fit on: window on screen", d)
    if played:
        check_fill(w, "restart_autofit_again_" + c, v, shots)
    rc = quit_app(w, p)
    log(rc == 0, "restart again, auto-fit on: closing the window quits the app cleanly", f"exit {rc}")


def phase_bars(a):
    """Fit on films with bars stored in the picture: a start of the app for
    each clip, so it plays at once (no stepping through a playlist whose
    order and Previous key are the app's own), after the restart phase, so
    the size that the window phase saved stays its own."""
    shots = os.path.join(a.out, "window")
    os.makedirs(shots, exist_ok=True)
    set_auto_fit(a, None)   # as the app starts by default: off (the restart phase left it on)
    for c, shape, settle in BAR_CLIPS:
        p = start_app(a, [os.path.join(TEST_DATA, c)], "bars-app.log")
        w = find_window(30)
        if not w:
            log(False, f"Fit {c}: the app opened a window")
            p.kill()
            continue
        for _ in range(20):
            if playing(w) == c:
                break
            time.sleep(0.5)
        if playing(w) != c:
            log(False, f"Fit {c}: the clip plays", title(w))
            quit_app(w, p)
            continue
        time.sleep(2.0)   # the clip has started (no automatic Fit: off by default)
        wx, wy, waw, wah = workarea()
        sh("xdotool", "windowmove", "--sync", w, str(wx + 30), str(wy + 40))
        resize(w, waw // 2, wah // 2)
        time.sleep(1.0)
        key(w, "w")   # the first press looks for the bars first: a moment
        g = geom(w)
        for _ in range(16):   # 8 s: a look takes up to 4 s on a busy computer
            time.sleep(0.5)
            g = geom(w)
            if abs(g[2] / g[3] - shape) / shape < 0.02:
                break
        time.sleep(0.5)
        g = geom(w)
        ok, d = onscreen(w)
        log(ok, f"Fit {c}: window and title bar inside the free screen area", d)
        quiet(2.8)
        if settle:
            time.sleep(settle)
            g2 = geom(w)
            log(g2 == g, f"Fit {c}: the window keeps its size while the look goes on", f"{g2} vs {g}")
            g = g2
        trimmed = f"Fit {c}: bars in the picture trimmed, no black edge"
        img = shot(w, os.path.join(shots, "fit_" + c + ".png"), trimmed)
        if img is not None:
            e = edge_black(img)
            got = g[2] / g[3]
            log(sum(e) == 0 and abs(got - shape) / shape < 0.02, trimmed,
                f"window {g[2]}x{g[3]} (shape {got:.3f}, picture without its bars {shape:.3f}, as stored 1.778); "
                f"black edge pixels t{e[0]} b{e[1]} l{e[2]} r{e[3]}")
        rc = quit_app(w, p)
        log(rc == 0, f"Fit {c}: closing the window quits the app cleanly", f"exit {rc}")


# The app under test keeps its settings in VP_SETTINGS_DIR (set in main), so
# a test run never changes the size, place and volume that a person's own
# player keeps in the registry.
SETTINGS_KEY = r"HKCU\Software\VideoPlayer"
registry_before = None


def settings_registry():
    rc, out, _ = run(["wine", "reg", "query", SETTINGS_KEY, "/s", "/reg:64"], timeout=60)
    return out if rc == 0 else ""


def check_settings_kept_apart(a):
    ini = os.path.join(a.out, "app-settings", "VideoPlayer", "Video Player.ini")
    text = open(ini, errors="replace").read() if os.path.exists(ini) else ""
    log("[window]" in text, "settings: the app kept its window size in its own settings file", ini)
    log(settings_registry() == registry_before, "settings: the app changed nothing in the registry",
        SETTINGS_KEY)


# -------------------------------------------------------------- uninstall --
# ------------------------------------------------------------------- open --
def played_files(path):
    """The files the app started, in order, from mpv's log (under Wine the
    app's own console output is lost when it goes to a pipe)."""
    if not os.path.exists(path):
        return []
    text = open(path, encoding="utf-8", errors="replace").read()
    return re.findall(r'\[cplayer\] Run command: loadfile, .*?args=\[url="([^"]*)"', text)


AUDIO_EXTS = {".mp3", ".flac", ".m4a", ".opus", ".ogg", ".wav", ".ra", ".aac", ".wma", ".mid", ".midi"}


def base(path):
    return os.path.basename(path.replace("\\", "/"))


def phase_open(a):
    exe = prefix_path(INSTALL_DIR_WIN + r"\VideoPlayer.exe")
    outdir = os.path.join(a.out, "open")
    os.makedirs(outdir, exist_ok=True)
    # A key of this run's own (VP_INSTANCE_KEY): the hand-off is on even
    # with --mpv-option, which otherwise marks a scripted run. A UTF-8
    # locale, so Wine can name the odd file below as Windows would.
    env = app_env({"VP_INSTANCE_KEY": f"vp-wine-{os.getpid()}", "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8"})
    first_clip = os.path.join(REPO, "tests", "data", "clip_30s.mp4")
    second = [os.path.join(REPO, "tests", "data", "tone.mp3"), os.path.join(REPO, "tests", "data", "clip_160x90.mp4")]
    mpvlog = os.path.join(outdir, "first.mpv.log")
    if os.path.exists(mpvlog):
        os.remove(mpvlog)
    opts = ["--mpv-option=ao=null", "--mpv-option=loop-file=inf", "--mpv-option=log-file=" + winpath(mpvlog)]
    opts += [f"--mpv-option={o}" for o in a.mpv_option]
    with open(os.path.join(outdir, "first.log"), "w") as lf:
        p = subprocess.Popen(["wine", exe] + opts + [winpath(first_clip)], stdout=lf, stderr=subprocess.STDOUT, env=env)
    try:
        for _ in range(60):
            if played_files(mpvlog):
                break
            time.sleep(0.5)
        log(len(played_files(mpvlog)) == 1 and base(played_files(mpvlog)[0]) == "clip_30s.mp4",
            "the first start plays its file")

        # One video opened brings its folder's other videos along (the
        # app's default): Next plays one of them.
        w = find_window(10)
        if w:
            time.sleep(1.0)
            key(w, "n")
        for _ in range(20):
            if len(played_files(mpvlog)) >= 2:
                break
            time.sleep(0.5)
        got = played_files(mpvlog)
        nxt = base(got[1]) if len(got) >= 2 else ""
        log(nxt not in ("", "clip_30s.mp4") and os.path.isfile(os.path.join(REPO, "tests", "data", nxt))
            and os.path.splitext(nxt)[1].lower() not in AUDIO_EXTS,
            "Next plays another video of the opened file's folder (its folder came along)",
            f"played: {', '.join(base(g) for g in got)}" + ("" if w else "; no window found"))

        rc, out, secs = run(["wine", exe, "--mpv-option=ao=null"] + [winpath(f) for f in second], timeout=60, env=env,
                            log_to=os.path.join(outdir, "second.log"))
        log(rc == 0 and secs < 15,
            "a second start hands its files to the open window and ends", f"exit {rc} in {secs:.1f} s")
        before = len(got)
        for _ in range(40):
            if len(played_files(mpvlog)) > before:
                break
            time.sleep(0.5)
        got = played_files(mpvlog)
        # Its files join the list where the current file plays and one of
        # them starts at once: the biggest, as the list is biggest first.
        biggest = max(second, key=os.path.getsize)
        log(len(got) > before and base(got[before]) == os.path.basename(biggest) and p.poll() is None,
            "the open window plays them at once, the biggest first",
            f"played: {', '.join(base(g) for g in got)}")

        # As Explorer opens a file: the registry's own open command.
        ok, out = reg_query(REG_ROOT + r"\Software\Classes\VideoPlayer.media\shell\open\command")
        m = re.search(r'REG_SZ\s+"([^"]+)"\s+"%1"', out) if ok else None
        if m:
            # A name as real folders have them, in a folder named so too.
            odd_name = "Café – 日本語 [1080p] #1 & 100% ✨ 🎬.mp4"
            third = os.path.join(outdir, "Ünïcødé ✨ folder #2", odd_name)
            os.makedirs(os.path.dirname(third), exist_ok=True)
            shutil.copyfile(os.path.join(REPO, "tests", "data", "color_160x90.mp4"), third)
            rc, out, secs = run(["wine", m.group(1), winpath(third)], timeout=60, env=env,
                                log_to=os.path.join(outdir, "explorer-open.log"))
            for _ in range(40):
                if any(g.endswith(odd_name) for g in played_files(mpvlog)):
                    break
                time.sleep(0.5)
            got = played_files(mpvlog)
            log(rc == 0 and any(g.endswith(odd_name) for g in got),
                "a file with an odd name opened with the registry's open command plays in the open window",
                f"exit {rc} in {secs:.1f} s; asked for: {', '.join(base(g) for g in got)}")
        else:
            log(False, "a file opened with the registry's open command plays in the open window",
                "no open command found")
    finally:
        p.terminate()
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            p.kill()
    check_emoji_starts(a, exe, outdir)
    check_copies_share_log(a, exe, outdir)


def check_copies_share_log(a, exe, outdir, copies=5):
    """Explorer starts one copy of the app per selected file, all at once,
    and each copy writes its start-up timing log (VP_STARTUP_LOG) into the
    same file. With Qt's QFile Append mode, which on Windows moves to the
    end once, at open, the copies wrote over each other's lines: five
    copies left one "Qt started" line of five. Every copy's lines must be
    there, whole (src/player/StartupTrace.cpp)."""
    work = os.path.join(outdir, "shared-log")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    names = [f"Part {n}.mp4" for n in (1, 2, 3, 10, 20)][:copies]
    for n in names:
        shutil.copyfile(os.path.join(REPO, "tests", "data", "clip_160x90.mp4"), os.path.join(work, n))
    trace = os.path.join(work, "timing.log")
    env = app_env({"VP_INSTANCE_KEY": f"vp-wine-shared-log-{os.getpid()}", "VP_STARTUP_LOG": winpath(trace),
                   "VP_SETTINGS_DIR": winpath(os.path.join(work, "settings"))})
    opts = ["--mpv-option=ao=null"] + [f"--mpv-option={o}" for o in a.mpv_option]
    procs = []
    for i, n in enumerate(reversed(names)):   # last name first, as Explorer starts them
        with open(os.path.join(work, f"copy-{i + 1}.log"), "w") as lf:
            procs.append(subprocess.Popen(["wine", exe] + opts + [winpath(os.path.join(work, n))],
                                          stdout=lf, stderr=subprocess.STDOUT, env=env))

    def lines():
        if not os.path.exists(trace):
            return []
        with open(trace, "rb") as f:
            return f.read().decode("utf-8", "replace").split("\n")

    # The copies that hand their file over end at once; the one that keeps
    # the window plays a file. Wait for that, then a little for late lines.
    end = time.monotonic() + 30
    while time.monotonic() < end and not any("picture on screen" in l for l in lines()):
        time.sleep(0.5)
    time.sleep(2)
    w = find_window(2)
    for p in procs:
        if p.poll() is None and w:
            key(w, "ctrl+q")
            break
    for p in procs:
        try:
            p.wait(15)
        except subprocess.TimeoutExpired:
            p.kill()
    got = lines()
    if got and got[-1] == "":
        got.pop()
    whole = re.compile(r"^vp\.startup: \d+\.\d ms \(\d+\): \S.*\r$")
    broken = [l for l in got if not whole.match(l)]
    started = sum(1 for l in got if l.rstrip("\r").endswith(": Qt started"))
    log(started == copies and not broken,
        f"{copies} copies started at once all keep their lines in the shared timing log",
        f"{started} \"Qt started\" line(s) of {copies}, {len(got)} lines, {len(broken)} not whole"
        + (f" (first: {broken[0][:80]!r})" if broken else ""))


def check_emoji_starts(a, exe, outdir, starts=40):
    """Drawing an emoji has crashed the app under Wine in some starts only:
    Qt 6.4.2's GDI font code with Noto Color Emoji (about half the starts;
    at start 8 and 11 of 20), and Qt 6.10.1's text drawing with that font,
    whose glyphs Wine's DirectWrite measures as nonsense (build-and-test.sh,
    emoji_font, which therefore offers Twemoji, a colour font with outlines
    like Windows' Segoe UI Emoji, in its place). Such a crash needs a fresh
    start, a straight one (no console), and a colour emoji font: so many
    starts, each playing one emoji-named file to its end. At a 5 % crash
    rate 20 starts miss it about a third of the time, 40 about one time in
    eight. Each start takes about 3.5 s."""
    colour = sh("fc-list", ":color=true", "--format", "%{family[0]}\n")
    if not colour:
        # Without such a font nothing is drawn in colour, so passing would
        # prove little: a failure, not a skip (build-and-test.sh sets one up
        # and exports FONTCONFIG_FILE).
        log(False, f"an emoji-named file plays in {starts} fresh starts, with a colour emoji font in place",
            "no colour emoji font visible (fc-list :color=true is empty): run through build-and-test.sh, "
            "which sets FONTCONFIG_FILE")
        return
    name = "Ünïcødé ✨ 🎬.mp4"
    f = os.path.join(outdir, "emoji-starts", name)
    os.makedirs(os.path.dirname(f), exist_ok=True)
    shutil.copyfile(os.path.join(REPO, "tests", "data", "clip_160x90.mp4"), f)
    bad = []
    for i in range(starts):
        # Its own instance key, so no other window takes the file; winedbg
        # off, so a crash ends the start at once instead of waiting.
        env = app_env({"VP_INSTANCE_KEY": f"vp-wine-emoji-{os.getpid()}-{i}", "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
                       "WINEDLLOVERRIDES": os.environ.get("WINEDLLOVERRIDES", "") + ";winedbg.exe=d"})
        rc, out, secs = run(["wine", exe, "--exit-on-end", "--mpv-option=ao=null"] +
                            [f"--mpv-option={o}" for o in a.mpv_option] + [winpath(f)], timeout=60, env=env,
                            log_to=os.path.join(outdir, f"emoji-start-{i + 1}.log"))
        if rc != 0 or "page fault" in out:
            crash = next((l for l in out.splitlines() if "page fault" in l), "")
            bad.append(f"start {i + 1}: exit {rc}" + (f" ({crash.strip()})" if crash else ""))
    log(not bad, f"an emoji-named file plays in {starts} fresh starts, with the colour emoji font "
        f"{colour.splitlines()[0]} in place", "; ".join(bad) or "all exit 0")


def phase_uninstall(a):
    inst_dir = prefix_path(INSTALL_DIR_WIN)
    exe = os.path.join(inst_dir, "VideoPlayer.exe")
    unins = os.path.join(inst_dir, "unins000.exe")
    rc, out, secs = run(["wine", unins, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"],
                        timeout=300, log_to=os.path.join(a.out, "uninstall-output.log"))
    # the uninstaller hands over to a copy of itself; wait for it
    for _ in range(120):
        if not os.path.exists(exe):
            break
        time.sleep(0.5)
    log(not os.path.exists(exe), "uninstall removes the app", f"exit {rc} in {secs:.1f} s")
    left = []
    for dp, _, fs in os.walk(inst_dir):
        left += [os.path.relpath(os.path.join(dp, f), inst_dir) for f in fs]
    log(not left, "nothing left in the install folder", ", ".join(left[:10]))
    ok, _ = reg_query(REG_ROOT + r"\Software\Classes\VideoPlayer.media")
    ok2, _ = reg_query(REG_ROOT + r"\Software\Classes\.mp4\OpenWithProgids", "VideoPlayer.media")
    ok3, _ = reg_query(REG_ROOT + rf"\Software\Microsoft\Windows\CurrentVersion\Uninstall\{APP_ID}_is1")
    ok4, _ = reg_query(REG_ROOT + r"\Software\Classes\Applications\VideoPlayer.exe")
    ok5, _ = reg_query(REG_ROOT + r"\Software\VideoPlayer.App")
    ok6, _ = reg_query(REG_ROOT + r"\Software\RegisteredApplications", "Video Player")
    ok7, _ = reg_query(REG_ROOT + r"\Software\Classes\.mkv\OpenWithProgids", "VideoPlayer.media")
    left = [n for n, k in (('ProgID', ok), ('.mp4 entry', ok2), ('uninstall key', ok3), ('Applications key', ok4),
                           ('Capabilities', ok5), ('RegisteredApplications value', ok6), ('.mkv entry', ok7)) if k]
    log(not left, 'uninstall removes the "Open with" and Default apps entries and the uninstall entry',
        f"left: {', '.join(left) or 'none'}")
    open_with, _, _ = open_with_types(a.out)
    log(open_with is not None and not open_with,
        'uninstall removes Video Player from every type\'s "Open with" list',
        "couldn't read the registry" if open_with is None else
        (f"still listed for: {' '.join(sorted(open_with))}" if open_with else "none left"))


PHASES = {"install": phase_install, "tests": phase_tests, "play": phase_play,
          "window": phase_window, "restart": phase_restart, "bars": phase_bars, "open": phase_open,
          "uninstall": phase_uninstall}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--setup", required=True)
    ap.add_argument("--build", required=True, help="the app's build folder (unit tests in bin/)")
    ap.add_argument("--qt", required=True, help="Qt for Windows (its bin/ holds the DLLs)")
    ap.add_argument("--runtime-bin", required=True, help="folder with libc++.dll and libunwind.dll")
    ap.add_argument("--clips", required=True, help="folder with the format test's clips and manifest.json")
    ap.add_argument("--color-clips", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--phases", default=",".join(PHASES))
    ap.add_argument("--only", help="play only these clips (names, comma-separated)")
    ap.add_argument("--no-offered", action="store_true",
                    help="leave out the samples of the other offered types (tests/formats/offered_clips.py), "
                         "and don't require them in the clips folder")
    ap.add_argument("--mpv-option", action="append", default=[],
                    help="extra mpv option for every start, e.g. gpu-dumb-mode=yes")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    # Kept for the whole run: the restart phase needs the size that the
    # window phase saved.
    os.environ["VP_SETTINGS_DIR"] = winpath(os.path.join(a.out, "app-settings"))
    global registry_before
    registry_before = settings_registry()
    timings = {}
    unknown = [ph for ph in a.phases.split(",") if ph not in PHASES]
    if unknown:
        print(f"unknown phase {', '.join(unknown)}; the phases are {','.join(PHASES)}", file=sys.stderr)
        return 2
    for ph in a.phases.split(","):
        print(f"== {ph}", flush=True)
        t0 = time.monotonic()
        try:
            ok = PHASES[ph](a) is not False
        except Exception as e:  # noqa: BLE001 - e.g. an X query that timed out and returned ""
            log(False, f"{ph} phase ran to its end", f"stopped by {type(e).__name__}: {e}")
            ok = False
        if not ok:
            print(f"== {ph} failed; the phases after it need it", flush=True)
            timings[ph] = round(time.monotonic() - t0, 1)
            break
        timings[ph] = round(time.monotonic() - t0, 1)
    json.dump({"results": results, "timings": timings}, open(os.path.join(a.out, "checks.json"), "w"), indent=1)
    failed = [r for r in results if not r["ok"]]
    print(f"SUMMARY {len(results) - len(failed)} of {len(results)} checks passed; "
          + ", ".join(f"{k} {v:.0f} s" for k, v in timings.items()), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
