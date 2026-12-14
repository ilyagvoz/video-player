#!/usr/bin/env python3
"""Checks, under Wine, that a new Windows installer upgrades an installed copy
of Video Player safely, and that uninstalling is clean.

scripts/wine/check-upgrade.sh runs this inside an X display with a window
manager (Xvfb + openbox + tint2), after scripts/wine/build-and-test.sh has
built the app and made the Wine prefix. Each check prints one PASS or FAIL
line; the exit code is 1 if any check failed.

For each older installer given with --old (the first is usually a made-up
older build that ships two extra files, an extra DLL in the program folder
and an extra Qt plugin, which the new build doesn't ship):

  1. clean slate: no copy installed, no settings
  2. install the older build silently, with "Open with"; run it the way a
     person would (no test settings folder: it keeps its settings in the
     registry, HKCU\\Software\\VideoPlayer), give the window a size and place
     of its own, turn the volume down, quit
  3. install the new build over it, silently and without /DIR or /TASKS, as
     a double-click upgrade does: the same folder and the same choices must
     be kept by Setup itself
  4. check: Setup copies the app first; the settings are unchanged; the
     program files are exactly the new build's (no file that only the
     older build shipped); one uninstaller, one entry in Apps with the new
     version; "Open with" points at the installed app; the Start menu
     shortcut starts it, and the app comes back at the size it had
  5. uninstall silently: the program folder, the shortcut and every "Open
     with" and Apps entry are gone; the settings stay (reported)
  6. (first --old only, with --old-stage) install the older build again,
     and with it open and playing, install the new build over it: Setup
     must either upgrade completely or stop and leave the older build as it
     was, never a mix of the two
  7. (first --old only, with --small-disk) the older build installed on a
     disk with room for one copy only, so the upgrade fails half way: the
     older build must stay whole, listed in Apps and under "Open with"
  8. (first --old only) files the installer never put in the program folder
     (the person's own, and another program's, as in a shared folder such as
     D:\\Apps): an upgrade keeps every one of them, byte for byte; once they
     are gone, the next upgrade still removes the older build's files
  9. (first --old only) a setup killed half way, after it set the installed
     version aside: running it again gives the whole new build and deletes
     the set-aside copy; a folder of the same kind of name that holds other
     files is left alone
 10. (--legacy-extra / --legacy-same) upgrades from a copy installed by the
     installers made before VideoPlayer.files: with the same files as the
     new build it is set aside; with files the new build doesn't ship (it
     can't tell those from the person's own) everything stays, as with
     those installers

usage: check-upgrade.py --old NAME=SETUP.exe [--old NAME=SETUP.exe ...]
                        [--old-stage DIR] [--small-disk DIR] --new SETUP.exe --new-stage DIR
                        [--new-version X.Y.Z] --clip FILE --out DIR
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

APP_ID = "{6E0D2B3A-4F1C-4C8E-9B57-2A7D9C51E0F4}"   # packaging/windows/VideoPlayer.iss.in
INSTALL_DIR_WIN = r"C:\vp-upgrade\Video Player"
SETTINGS_KEY = r"HKCU\Software\VideoPlayer"
UNINSTALL_SUBKEY = rf"Software\Microsoft\Windows\CurrentVersion\Uninstall\{APP_ID}_is1"

results = []
MODE = {"flag": "/CURRENTUSER", "root": "HKCU"}   # all users if Wine can't do per-user


def log(ok, what, detail=""):
    results.append({"ok": bool(ok), "what": what, "detail": detail})
    print(("PASS " if ok else "FAIL ") + what + ("  -- " + detail if detail else ""), flush=True)


def note(text):
    print("     " + text, flush=True)


def winpath(p):
    return "Z:" + os.path.abspath(p).replace("/", "\\")


def prefix_path(win):
    assert win[1:3] == ":\\"
    return os.path.join(os.environ["WINEPREFIX"], "drive_" + win[0].lower(), *win[3:].split("\\"))


def run(args, timeout=120, env=None, log_to=None):
    t0 = time.monotonic()
    try:
        r = subprocess.run(args, capture_output=True, text=True, errors="replace", timeout=timeout, env=env)
        rc, out = r.returncode, r.stdout + r.stderr
    except subprocess.TimeoutExpired as e:
        rc = "timeout"
        out = "".join(x.decode(errors="replace") if isinstance(x, bytes) else (x or "")
                      for x in (e.stdout, e.stderr))
    if log_to:
        with open(log_to, "w") as f:
            f.write(out)
    return rc, out, time.monotonic() - t0


# As in check-wine.py: an X tool that never returns (xdotool's --sync waits
# for the window manager) must cost one check, not the run, and it does cost
# that check: a tool that was ended is a FAIL, so the run fails. A key press,
# resize, move or close that never happened would otherwise let a check after
# it pass without testing anything.
SH_TIMEOUT = 30.0


def sh(*a):
    """A short X tool's output; "" if it didn't return in SH_TIMEOUT s: then
    it is ended, and logged as a failed check, so the run fails."""
    p = subprocess.Popen(a, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, errors="replace",
                         start_new_session=True)
    try:
        return p.communicate(timeout=SH_TIMEOUT)[0].strip()
    except subprocess.TimeoutExpired:
        try:
            os.killpg(p.pid, signal.SIGKILL)   # with anything it started
        except ProcessLookupError:
            pass
        p.communicate()
        log(False, f"{' '.join(a)} returned",
            f"did not return within {SH_TIMEOUT:.0f} s; ended it. What it was to do may not have "
            f"happened, so the checks after it in this scenario prove nothing")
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
            + ". The checks after it in this scenario may not test what they say")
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
            + f". A key press after it went elsewhere, so the checks after it in this scenario may not test what they say")
        return False
    return True


def reg_query(key, value=None, recurse=False):
    args = ["wine", "reg", "query", key, "/reg:64"]
    if value == "":
        args.append("/ve")
    elif value is not None:
        args += ["/v", value]
    if recurse:
        args.append("/s")
    rc, out, _ = run(args, timeout=60)
    return rc == 0, out


def reg_delete(key):
    run(["wine", "reg", "delete", key, "/f", "/reg:64"], timeout=60)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def tree(root):
    """{relative path (lower case, '/'): sha256} of every file under root."""
    out = {}
    for dp, _, fs in os.walk(root):
        for f in fs:
            p = os.path.join(dp, f)
            out[os.path.relpath(p, root).replace(os.sep, "/").lower()] = sha256(p)
    return out


def inst_dir():
    return prefix_path(INSTALL_DIR_WIN)


FILE_LIST = "videoplayer.files"   # the list of the player's files that Setup keeps in the folder


def player_tree(root):
    """tree() without the uninstaller and the list of the player's files."""
    return {k: v for k, v in tree(root).items() if not k.startswith("unins000.") and k != FILE_LIST}


def file_list(root):
    """The paths on the folder's VideoPlayer.files (lower case, '/'), or None."""
    path = os.path.join(root, "VideoPlayer.files")
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8", errors="replace") as f:
        return {line.strip().replace("\\", "/").lower() for line in f if line.strip()}


def beside():
    """Folders next to the program folder whose names start like its own."""
    parent = os.path.dirname(inst_dir())
    base = os.path.basename(inst_dir()).lower() + "."
    return sorted(d for d in os.listdir(parent) if d.lower().startswith(base)) if os.path.isdir(parent) else []


def upgrade_notes(text, prefix="setup log: "):
    for line in text.splitlines():
        if "Upgrade:" in line:
            note(prefix + line.split(" ", 2)[-1])


def uninstall_key():
    return MODE["root"] + "\\" + UNINSTALL_SUBKEY


def start_menu_lnk():
    if MODE["root"] == "HKLM":
        return prefix_path(r"C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Video Player.lnk")
    users = os.path.join(os.environ["WINEPREFIX"], "drive_c", "users")
    me = os.environ.get("USER") or "root"
    return os.path.join(users, me, "AppData", "Roaming", "Microsoft", "Windows", "Start Menu", "Programs",
                        "Video Player.lnk")


def settings_text():
    ok, out = reg_query(SETTINGS_KEY, recurse=True)
    return out.strip() if ok else ""


def settings_values(text):
    """name -> value lines of the app's settings, from `reg query /s`."""
    vals = {}
    for line in text.splitlines():
        m = re.match(r"\s+(\S+)\s+(REG_\w+)\s*(.*)$", line)
        if m:
            vals[m.group(1)] = m.group(3).strip()
    return vals


# ------------------------------------------------------------- the X side --
def find_window(timeout=30.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for line in sh("wmctrl", "-lx").splitlines():
            parts = line.split(None, 4)
            if len(parts) >= 3 and "videoplayer" in parts[2].lower():
                return str(int(parts[0], 16))
        time.sleep(0.2)
    return None


def geom(w):
    d = {}
    for line in sh("xwininfo", "-id", w).splitlines():
        line = line.strip()
        for k in ("Absolute upper-left X", "Absolute upper-left Y", "Width", "Height"):
            if line.startswith(k + ":"):
                d[k] = int(line.split(":")[1])
    keys = ("Absolute upper-left X", "Absolute upper-left Y", "Width", "Height")
    return tuple(d.get(k, 0) for k in keys)   # all 0: the window is gone


def key(w, k):
    activate(w)
    time.sleep(0.15)
    sh("xdotool", "key", k)


def app_running():
    return any("videoplayer" in line.lower() for line in sh("wmctrl", "-lx").splitlines())


def start_app(clip, logname, out):
    """The installed app as a person starts it: no test settings folder, so
    it reads and writes its settings in the registry."""
    exe = os.path.join(inst_dir(), "VideoPlayer.exe")
    env = dict(os.environ, QT_FORCE_STDERR_LOGGING="1")
    env.pop("VP_SETTINGS_DIR", None)
    with open(os.path.join(out, logname), "w") as lf:
        p = subprocess.Popen(["wine", exe, "--mpv-option=ao=null", "--mpv-option=loop-file=inf", winpath(clip)],
                             stdout=lf, stderr=subprocess.STDOUT, env=env)
    return p


def close_app(w, p):
    """Closes the window as its close button does; returns the exit code."""
    sh("wmctrl", "-i", "-c", hex(int(w)))
    try:
        return p.wait(20)
    except subprocess.TimeoutExpired:
        p.kill()
        return "hung"


def wait_gone(path, seconds=60):
    end = time.monotonic() + seconds
    while time.monotonic() < end and os.path.exists(path):
        time.sleep(0.5)
    return not os.path.exists(path)


# ---------------------------------------------------------------- setup ---
def run_setup(setup, out, name, extra=()):
    logpath = os.path.join(out, f"setup-{name}.log")
    args = ["wine", winpath(setup), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", MODE["flag"],
            "/LOG=" + winpath(logpath)] + list(extra)
    rc, _, secs = run(args, timeout=600, log_to=os.path.join(out, f"setup-{name}-output.log"))
    text = open(logpath, encoding="utf-8-sig", errors="replace").read() if os.path.exists(logpath) else ""
    return rc, secs, text


def run_uninstaller(out, name):
    unins = os.path.join(inst_dir(), "unins000.exe")
    if not os.path.exists(unins):
        return "missing", 0.0
    rc, _, secs = run(["wine", unins, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"],
                      timeout=300, log_to=os.path.join(out, f"uninstall-{name}-output.log"))
    wait_gone(unins, 30)   # it hands over to a copy of itself, which deletes it last
    return rc, secs


def clean_slate(out):
    if app_running():
        run(["wine", "taskkill", "/F", "/IM", "VideoPlayer.exe"], timeout=30)
        time.sleep(1)
    if os.path.exists(os.path.join(inst_dir(), "unins000.exe")):
        run_uninstaller(out, "leftover")
    if os.path.exists(os.path.dirname(inst_dir())):
        shutil.rmtree(os.path.dirname(inst_dir()))
    for root in ("HKCU", "HKLM"):
        for k in (UNINSTALL_SUBKEY, r"Software\Classes\VideoPlayer.media", r"Software\Classes\Applications\VideoPlayer.exe",
                  r"Software\VideoPlayer.App"):
            reg_delete(root + "\\" + k)
        run(["wine", "reg", "delete", root + r"\Software\RegisteredApplications", "/v", "Video Player", "/f", "/reg:64"])
    reg_delete(SETTINGS_KEY)
    lnk = start_menu_lnk()
    if os.path.exists(lnk):
        os.remove(lnk)


def install_old(setup, out, name):
    """Installs an older build; picks the install mode Wine can do."""
    rc, secs, text = run_setup(setup, out, f"{name}-install", [f"/DIR={INSTALL_DIR_WIN}", "/TASKS=openwith"])
    if rc != 0 and MODE["flag"] == "/CURRENTUSER" and 'shell folder constant "autopf"' in text:
        note("per-user install: Wine has no per-user Programs folder, so Inno Setup stops "
             "(\"Failed to expand shell folder constant autopf\"); Windows has it. Installing for all users instead.")
        MODE.update(flag="/ALLUSERS", root="HKLM")
        rc, secs, text = run_setup(setup, out, f"{name}-install", [f"/DIR={INSTALL_DIR_WIN}", "/TASKS=openwith"])
    exe = os.path.join(inst_dir(), "VideoPlayer.exe")
    log(rc == 0 and os.path.isfile(exe), f"{name}: the older build installs",
        f"exit {rc} in {secs:.1f} s, {MODE['flag'][1:].lower()}")
    return rc == 0 and os.path.isfile(exe)


def open_with_state():
    root = MODE["root"]
    ok1, cmd = reg_query(root + r"\Software\Classes\VideoPlayer.media\shell\open\command", "")
    ok2, _ = reg_query(root + r"\Software\Classes\.mp4\OpenWithProgids", "VideoPlayer.media")
    ok3, _ = reg_query(root + r"\Software\Classes\.mkv\OpenWithProgids", "VideoPlayer.media")
    ok4, _ = reg_query(root + r"\Software\RegisteredApplications", "Video Player")
    ok5, app_cmd = reg_query(root + r"\Software\Classes\Applications\VideoPlayer.exe\shell\open\command", "")
    m = re.search(r'REG_SZ\s+"([^"]+)"', cmd) if ok1 else None
    m2 = re.search(r'REG_SZ\s+"([^"]+)"', app_cmd) if ok5 else None
    return {"command": m.group(1) if m else None, "app_command": m2.group(1) if m2 else None,
            "mp4": ok2, "mkv": ok3, "registered": ok4}


# -------------------------------------------------------------- scenario --
def scenario(a, name, old_setup):
    out = os.path.join(a.out, name)
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: {os.path.basename(old_setup)} -> {os.path.basename(a.new)}", flush=True)
    clean_slate(out)
    if not install_old(old_setup, out, name):
        return
    old_files = tree(inst_dir())
    old_listed = file_list(inst_dir())
    note(f"older build: {len(old_files)} files; list of the player's files: "
         f"{'none (an installer made before it)' if old_listed is None else len(old_listed)}")
    ow = open_with_state()
    log(ow["command"] and ow["command"].lower() == (INSTALL_DIR_WIN + r"\VideoPlayer.exe").lower() and ow["mp4"],
        f'{name}: the older build is under "Open with"', str(ow))

    # Run it as a person would: a size and place of their own, quieter.
    p = start_app(a.clip, "old-app.log", out)
    w = find_window()
    if not w:
        log(False, f"{name}: the older build opens a window")
        p.kill()
        return
    time.sleep(2.0)
    resize(w, 701, 433)
    sh("xdotool", "windowmove", "--sync", w, "143", "121")
    time.sleep(1.0)
    # Quieter by the mouse wheel, over the picture: every build takes it.
    # (Plain Down was Volume Down until the new keys; it now plays the next
    # file, and Ctrl+Down, the new Volume Down, does nothing in older builds.)
    gx, gy, gw, gh = geom(w)
    sh("xdotool", "mousemove", str(gx + gw // 2), str(gy + gh // 3))
    time.sleep(0.3)
    for _ in range(3):
        sh("xdotool", "click", "5")
        time.sleep(0.3)
    time.sleep(1.0)
    size_set = geom(w)
    rc = close_app(w, p)
    note(f"older build: window {size_set[2]}x{size_set[3]} at {size_set[0]},{size_set[1]}; closed, exit {rc}")
    before = settings_text()
    vals = settings_values(before)
    vol = vals.get("volume")
    log(bool(before) and vol is not None and not vol.startswith("100") and any("geometry" in k.lower() or "width" in k.lower() for k in vals),
        f"{name}: the older build kept its window and volume in the registry",
        f"{len(vals)} values under {SETTINGS_KEY}, volume {vol}")
    (open(os.path.join(out, "settings-before.txt"), "w")).write(before)

    # Upgrade, as a double-click does: no /DIR, no /TASKS.
    rc, secs, text = run_setup(a.new, out, "upgrade")
    for line in text.splitlines():
        if "Upgrade:" in line or "RestartManager" in line:
            note("setup log: " + line.split(" ", 2)[-1])
    exe = os.path.join(inst_dir(), "VideoPlayer.exe")
    log(rc == 0 and os.path.isfile(exe), f"{name}: the new build installs over it", f"exit {rc} in {secs:.1f} s")
    # The order Setup copies in: the app must come first, so that an app
    # still open stops Setup before any other file is replaced.
    copied = [m.split("\\")[-1] for m in re.findall(r"Dest filename: (.+)", text)
              if not m.strip().lower().endswith("unins000.exe")]
    log(bool(copied) and copied[0].strip().lower() == "videoplayer.exe",
        f"{name}: Setup replaces the app first (an app still open stops it before any other file changes)",
        "first: " + (copied[0].strip() if copied else "none"))

    after = settings_text()
    open(os.path.join(out, "settings-after.txt"), "w").write(after)
    log(after == before and after != "", f"{name}: settings unchanged by the upgrade (window size and place, volume)",
        "same" if after == before else "differ: see settings-before.txt and settings-after.txt")

    new_files = tree(inst_dir())
    stage = {k: v for k, v in tree(a.new_stage).items()}
    own = {"unins000.exe", "unins000.dat", FILE_LIST}
    extra = sorted(set(new_files) - set(stage) - own)
    missing = sorted(set(stage) - set(new_files))
    differ = sorted(k for k in stage if k in new_files and new_files[k] != stage[k])
    stale = sorted(k for k in extra if k in old_files)
    unknown = sorted(set(old_files) - set(stage) - own) if old_listed is None else []
    if unknown:
        # Installed by an installer made before the list of the player's
        # files: Setup can't tell these from the person's own, so it keeps
        # them (see scenario_legacy).
        log(not missing and not differ and all(k in new_files for k in unknown),
            f"{name}: every file of the new build installed; the older copy's {len(unknown)} other file(s) kept "
            "(installed before the list of the player's files)",
            f"kept: {', '.join(unknown[:5])}; missing: {', '.join(missing) or 'none'}; "
            f"not the new build's copy: {', '.join(differ[:5]) or 'none'}")
    else:
        log(not extra and not missing and not differ,
            f"{name}: the program folder holds exactly the new build's files",
            f"{len(new_files)} files; only from the older build: {', '.join(stale) or 'none'}; "
            f"other extra: {', '.join(k for k in extra if k not in old_files) or 'none'}; "
            f"missing: {', '.join(missing) or 'none'}; not the new build's copy: {', '.join(differ[:5]) or 'none'}")
    listed = file_list(inst_dir())
    log(listed == set(stage), f"{name}: Setup lists exactly the new build's files as the player's (VideoPlayer.files)",
        "no list" if listed is None else f"{len(listed)} listed; not in the build: "
        f"{', '.join(sorted(listed - set(stage))) or 'none'}; missing: {', '.join(sorted(set(stage) - listed)) or 'none'}")
    aside = beside()
    log(not aside, f"{name}: nothing of the older build left beside the program folder", ", ".join(aside) or "nothing")
    unins = sorted(k for k in new_files if k.startswith("unins"))
    log(unins == ["unins000.dat", "unins000.exe"], f"{name}: one uninstaller", ", ".join(unins))
    ok, out_ver = reg_query(uninstall_key(), "DisplayVersion")
    m = re.search(r"REG_SZ\s+(\S+)", out_ver) if ok else None
    log(m and m.group(1) == a.new_version, f"{name}: Apps lists the new version",
        f"DisplayVersion {m.group(1) if m else 'missing'}, want {a.new_version}")
    other = "HKLM" if MODE["root"] == "HKCU" else "HKCU"
    ok2, _ = reg_query(other + "\\" + UNINSTALL_SUBKEY)
    log(not ok2, f"{name}: one entry in Apps (none in {other})")

    ow = open_with_state()
    want = (INSTALL_DIR_WIN + r"\VideoPlayer.exe").lower()
    log(ow["command"] and ow["command"].lower() == want and ow["app_command"] and ow["app_command"].lower() == want
        and ow["mp4"] and ow["mkv"] and ow["registered"],
        f'{name}: "Open with" still offers it, pointing at the new app (choice kept without /TASKS)', str(ow))

    lnk = start_menu_lnk()
    log(os.path.isfile(lnk), f"{name}: Start menu shortcut there", lnk)
    if os.path.isfile(lnk):
        data = open(lnk, "rb").read()
        target_ok = INSTALL_DIR_WIN.lower().encode() in data.lower() or \
            INSTALL_DIR_WIN.lower().encode("utf-16-le") in data.lower()
        log(target_ok, f"{name}: the shortcut points into the program folder")
        rc, _, _ = run(["wine", "start", "/wait", "/min", "cmd", "/c", "exit"], timeout=30)   # warms up start
        env = dict(os.environ)
        env.pop("VP_SETTINGS_DIR", None)
        sp = subprocess.Popen(["wine", "start", "/unix", lnk], env=env,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        w = find_window(40)
        if w:
            time.sleep(2.0)
            g = geom(w)
            log(abs(g[2] - size_set[2]) <= 2 and abs(g[3] - size_set[3]) <= 2,
                f"{name}: started from the shortcut, the new app comes back at the size set before the upgrade",
                f"now {g[2]}x{g[3]} at {g[0]},{g[1]}; set {size_set[2]}x{size_set[3]} at {size_set[0]},{size_set[1]}")
            sh("wmctrl", "-i", "-c", hex(int(w)))
            wait_closed = time.monotonic() + 20
            while app_running() and time.monotonic() < wait_closed:
                time.sleep(0.5)
        else:
            log(False, f"{name}: the Start menu shortcut starts the app", "no window in 40 s")
        try:
            sp.wait(20)
        except subprocess.TimeoutExpired:
            sp.kill()

    # Uninstall.
    print(f"== {name}: uninstall", flush=True)
    settings_pre = settings_text()
    rc, secs = run_uninstaller(out, "final")
    left = []
    for dp, _, fs in os.walk(inst_dir()):
        left += [os.path.relpath(os.path.join(dp, f), inst_dir()) for f in fs]
    log(rc == 0 and not os.path.exists(inst_dir()),
        f"{name}: uninstall removes the program folder",
        f"exit {rc} in {secs:.1f} s; left: {', '.join(left[:8]) or 'nothing'}")
    ow = open_with_state()
    ok_key, _ = reg_query(uninstall_key())
    ok_app, _ = reg_query(MODE["root"] + r"\Software\VideoPlayer.App")
    ok_apps, _ = reg_query(MODE["root"] + r"\Software\Classes\Applications\VideoPlayer.exe")
    gone = not any([ow["command"], ow["app_command"], ow["mp4"], ow["mkv"], ow["registered"], ok_key, ok_app, ok_apps])
    log(gone, f'{name}: uninstall removes "Open with", Default apps and the Apps entry',
        str({**ow, "uninstall entry": ok_key, "Capabilities": ok_app, "Applications key": ok_apps}))
    log(not os.path.exists(start_menu_lnk()), f"{name}: uninstall removes the Start menu shortcut")
    kept = settings_text()
    log(kept == settings_pre and kept != "",
        f"{name}: uninstall keeps the settings (window size and place, volume) under {SETTINGS_KEY}",
        "kept" if kept else "removed")


def scenario_running(a, name, old_setup):
    """The older build open and playing while the new build is installed over
    it. Setup must either upgrade completely, or stop and leave the older
    build exactly as it was: never a mix of the two."""
    out = os.path.join(a.out, name + "-while-open")
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: install the new build while the older one is open", flush=True)
    clean_slate(out)
    if not install_old(old_setup, out, name + " (again)"):
        return
    old = tree(a.old_stage)
    new = tree(a.new_stage)
    p = start_app(a.clip, "older-app.log", out)
    w = find_window()
    time.sleep(2.0)
    log(bool(w), f"{name}: the older build is open and playing")
    rc, secs, text = run_setup(a.new, out, "while-open")
    for line in text.splitlines():
        if "Upgrade:" in line or "RestartManager found" in line or "in use" in line.lower():
            note("setup log: " + line.split(" ", 2)[-1])
    still = p.poll() is None
    note(f"setup exit {rc} in {secs:.1f} s; the older app is {'still open' if still else 'closed'}")
    if still and w:
        close_app(w, p)
    elif still:
        p.kill()
    files = player_tree(inst_dir())
    if files == new:
        state = "the new build, complete"
    elif files == old:
        state = "the older build, unchanged"
    else:
        n_new = sum(1 for k, v in files.items() if new.get(k) == v and old.get(k) != v)
        n_old = sum(1 for k, v in files.items() if old.get(k) == v and new.get(k) != v)
        state = f"a mix: {n_new} file(s) of the new build, {n_old} of the older one, {len(files)} in all"
    ok_key, _ = reg_query(uninstall_key())
    unins_ok = os.path.exists(os.path.join(inst_dir(), "unins000.exe"))
    whole = (rc == 0 and files == new) or (rc != 0 and files == old)
    log(whole and ok_key and unins_ok,
        f"{name}: installing over the open app leaves one whole version, still listed in Apps",
        f"setup exit {rc}; program folder: {state}; Apps entry {'there' if ok_key else 'missing'}; "
        f"uninstaller {'there' if unins_ok else 'missing'}")
    p = start_app(a.clip, "after.log", out)
    w = find_window()
    log(bool(w), f"{name}: the installed app starts afterwards")
    if w:
        close_app(w, p)
    else:
        p.kill()
    run_uninstaller(out, "final")


def scenario_failed(a, name, old_setup):
    """An upgrade that fails half way (the disk fills up): the installed
    version must stay whole, still listed in Apps, still under "Open with",
    and start. a.small_disk: a folder of the Wine prefix's drive C: on a
    small file system, with room for one copy of the app and not two."""
    global INSTALL_DIR_WIN
    out = os.path.join(a.out, name + "-disk-full")
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: an upgrade that fails half way (disk full)", flush=True)
    clean_slate(out)
    saved = INSTALL_DIR_WIN
    INSTALL_DIR_WIN = "C:\\" + os.path.basename(a.small_disk.rstrip("/")) + "\\Video Player"
    try:
        if not install_old(old_setup, out, name + " (small disk)"):
            return
        old = player_tree(inst_dir())
        st = os.statvfs(a.small_disk)
        note(f"older build installed; {st.f_bavail * st.f_frsize / 1e6:.0f} MB free on the small disk")
        rc, secs, text = run_setup(a.new, out, "disk-full")
        for line in text.splitlines():
            if "Upgrade:" in line or "Rolling back" in line or "space" in line.lower():
                note("setup log: " + line.split(" ", 2)[-1])
        files = player_tree(inst_dir()) if os.path.isdir(inst_dir()) else {}
        new = tree(a.new_stage)
        if files == old:
            state = "the older build, unchanged"
        elif files == new:
            state = "the new build, complete (the upgrade did not fail)"
        elif not files:
            state = "empty: no player"
        else:
            n_new = sum(1 for k, v in files.items() if new.get(k) == v and old.get(k) != v)
            state = f"{len(files)} files, {n_new} of them the new build's"
        aside = beside()
        ok_key, _ = reg_query(uninstall_key())
        ow = open_with_state()
        whole = files == old if rc != 0 else state.startswith("the new build")
        log(whole and ok_key and ow["command"] and not aside,
            f"{name}: an upgrade that runs out of disk space leaves one whole version, listed",
            f"setup exit {rc}; program folder: {state}; Apps entry {'there' if ok_key else 'missing'}; "
            f"Open with {'there' if ow['command'] else 'missing'}; left beside it: {', '.join(aside) or 'nothing'}")
        p = start_app(a.clip, "after.log", out)
        w = find_window()
        log(bool(w), f"{name}: the older build still starts after the failed upgrade")
        if w:
            close_app(w, p)
        else:
            p.kill()
        run_uninstaller(out, "final")
    finally:
        INSTALL_DIR_WIN = saved


# Files the installer never put there: the person's own, and another
# program's, as when a shared folder (D:\Apps) was chosen at the first install.
FOREIGN = {
    "my-notes.txt": b"the person's own notes\r\n",
    "Saved/playlist.m3u": b"#EXTM3U\r\nC:\\clips\\a.mp4\r\n",
    "imageformats/README-mine.txt": b"a file of the person's in a folder of the player's\r\n",
    "other-tool.exe": b"MZ another program, not the player",
    "other-tool.dll": b"MZ another program's library",
    "OtherApp/other.exe": b"MZ another program in its own folder",
}


def scenario_foreign(a, name, old_setup):
    """The person's own files, and another program's, in the program folder:
    an upgrade keeps every one of them as it was, and still installs the
    whole new build. Once they are gone, the next upgrade sets the folder
    aside again and removes the older build's files that the new one
    doesn't ship (the list of the player's files kept them known)."""
    out = os.path.join(a.out, name + "-foreign-files")
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: files in the program folder that the installer never put there", flush=True)
    clean_slate(out)
    if not install_old(old_setup, out, name + " (foreign files)"):
        return
    d = inst_dir()
    for rel, data in FOREIGN.items():
        path = os.path.join(d, *rel.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
    rc, secs, text = run_setup(a.new, out, "upgrade-foreign")
    upgrade_notes(text)
    kept, lost, changed = [], [], []
    for rel, data in FOREIGN.items():
        path = os.path.join(d, *rel.split("/"))
        if not os.path.isfile(path):
            lost.append(rel)
        elif open(path, "rb").read() != data:
            changed.append(rel)
        else:
            kept.append(rel)
    log(rc == 0 and not lost and not changed,
        f"{name}: an upgrade keeps every file the installer never put in the program folder, byte for byte",
        f"exit {rc}; kept {len(kept)} of {len(FOREIGN)}; deleted: {', '.join(lost) or 'none'}; "
        f"changed: {', '.join(changed) or 'none'}")
    new = tree(a.new_stage)
    files = player_tree(d)
    wrong = sorted(k for k in new if files.get(k) != new[k])
    log(rc == 0 and not wrong, f"{name}: ... and still installs every file of the new build",
        f"not the new build's copy or missing: {', '.join(wrong[:5]) or 'none'}")
    aside = beside()
    log(not aside, f"{name}: ... and leaves nothing beside the program folder", ", ".join(aside) or "nothing")
    stale = sorted(k for k in files if k not in new and k not in {f.lower() for f in FOREIGN})
    note(f"replaced in place, as the installers before this change do: the older build's "
         f"{', '.join(stale) or 'no'} file(s) stay while the person's files are there")
    listed = file_list(d) or set()
    log(set(new) <= listed and set(stale) <= listed and not listed & {f.lower() for f in FOREIGN},
        f"{name}: the list of the player's files keeps the older build's files and none of the person's",
        f"{len(listed)} listed")

    # The person moves their files away; the next upgrade cleans up.
    for rel in FOREIGN:
        path = os.path.join(d, *rel.split("/"))
        if os.path.exists(path):
            os.remove(path)
    for sub in ("Saved", "OtherApp"):
        shutil.rmtree(os.path.join(d, sub), ignore_errors=True)
    rc, secs, text = run_setup(a.new, out, "upgrade-after")
    upgrade_notes(text)
    files = player_tree(d)
    log(rc == 0 and files == new and "set the previous version aside" in text,
        f"{name}: once they are gone, the next upgrade sets the folder aside and removes the older build's files",
        f"exit {rc}; {len(files)} files vs {len(new)}; left from the older build: "
        f"{', '.join(sorted(set(files) - set(new))) or 'none'}")
    rc, secs = run_uninstaller(out, "final")
    log(rc == 0 and not os.path.exists(d), f"{name}: ... and uninstall then removes the program folder",
        f"exit {rc}; folder {'still there' if os.path.exists(d) else 'gone'}")


def scenario_killed(a, name, old_setup):
    """Setup killed half way (a power cut, the task ended), after it set the
    installed version aside: running it again must give the whole new build
    and delete the set-aside copy. A folder with a name of that kind that
    holds other files (no list of the player's files) is left alone."""
    out = os.path.join(a.out, name + "-killed")
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: setup killed half way, then run again", flush=True)
    clean_slate(out)
    if not install_old(old_setup, out, name + " (killed setup)"):
        return
    d = inst_dir()
    parent = os.path.dirname(d)
    decoy = os.path.join(parent, os.path.basename(d) + ".previous7")
    os.makedirs(decoy, exist_ok=True)
    with open(os.path.join(decoy, "my-notes.txt"), "wb") as f:
        f.write(b"the person's own folder, with a name like a set-aside one\r\n")
    logpath = os.path.join(out, "setup-killed.log")
    p = subprocess.Popen(["wine", winpath(a.new), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", MODE["flag"],
                          "/LOG=" + winpath(logpath)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.monotonic()
    killed = False
    while time.monotonic() - t0 < 300 and p.poll() is None:
        n = sum(len(fs) for _, _, fs in os.walk(d)) if os.path.isdir(d) else 0
        if os.path.isdir(d + ".previous") and n >= 2:
            subprocess.run("pkill -9 -f 'setup.tmp'; pkill -9 -f 'setup.exe'", shell=True)
            killed = True
            break
        time.sleep(0.05)
    time.sleep(2)
    subprocess.run(["wineserver", "-k"])
    time.sleep(1)
    n = sum(len(fs) for _, _, fs in os.walk(d)) if os.path.isdir(d) else 0
    log(killed and os.path.isdir(d + ".previous"),
        f"{name}: setup stopped half way, with the installed version set aside",
        f"killed: {killed}; {n} files in the program folder; beside it: {', '.join(beside()) or 'nothing'}")
    rc, secs, text = run_setup(a.new, out, "rerun")
    upgrade_notes(text, "rerun setup log: ")
    new = tree(a.new_stage)
    files = player_tree(d)
    log(rc == 0 and files == new, f"{name}: running setup again gives the whole new build",
        f"exit {rc}; {len(files)} files vs {len(new)}")
    left = [x for x in beside() if x.lower() != os.path.basename(decoy).lower()]
    log(not left, f"{name}: ... and deletes the set-aside copy the stopped setup left", ", ".join(left) or "nothing left")
    kept = os.path.isfile(os.path.join(decoy, "my-notes.txt"))
    log(kept, f"{name}: ... and leaves alone a folder of that kind of name that holds other files",
        f"{os.path.basename(decoy)}: {'kept' if kept else 'deleted'}")
    rc, secs = run_uninstaller(out, "final")
    left = [x for x in beside() if x.lower() != os.path.basename(decoy).lower()]
    log(rc == 0 and not os.path.exists(d) and not left,
        f"{name}: ... and after uninstall nothing of the player is left on disk",
        f"exit {rc}; folder {'still there' if os.path.exists(d) else 'gone'}; beside it: {', '.join(left) or 'nothing'}")
    shutil.rmtree(decoy, ignore_errors=True)


def scenario_legacy(a, name, old_setup, same_files):
    """An upgrade over a copy installed by an installer made before the list
    of the player's files (VideoPlayer.files) existed, as on a PC today.
    same_files: that copy has exactly the new build's file names, so Setup
    can tell they are all the player's and sets the folder aside. Otherwise
    it has files the new build doesn't ship, which Setup can't tell from the
    person's own: it replaces files in place and keeps them all, as those
    installers do."""
    out = os.path.join(a.out, name)
    os.makedirs(out, exist_ok=True)
    print(f"== {name}: {os.path.basename(old_setup)} (made before the list of the player's files) -> "
          f"{os.path.basename(a.new)}", flush=True)
    clean_slate(out)
    if not install_old(old_setup, out, name):
        return
    d = inst_dir()
    before = tree(d)
    log(file_list(d) is None, f"{name}: the older copy has no list of the player's files")
    rc, secs, text = run_setup(a.new, out, "upgrade")
    upgrade_notes(text)
    new = tree(a.new_stage)
    files = player_tree(d)
    wrong = sorted(k for k in new if files.get(k) != new[k])
    extra = sorted(set(files) - set(new))
    if same_files:
        log(rc == 0 and not wrong and not extra and "set the previous version aside" in text and not beside(),
            f"{name}: the copy is set aside and replaced by exactly the new build",
            f"exit {rc}; wrong or missing: {', '.join(wrong[:5]) or 'none'}; extra: {', '.join(extra) or 'none'}; "
            f"beside it: {', '.join(beside()) or 'nothing'}")
    else:
        kept = all(k in files or k.startswith("unins000.") for k in before)
        log(rc == 0 and not wrong and kept and "replacing files in place" in text and not beside(),
            f"{name}: the new build replaces files in place and every other file stays, as with the older installers",
            f"exit {rc}; wrong or missing: {', '.join(wrong[:5]) or 'none'}; kept from the older copy: "
            f"{', '.join(extra) or 'none'}")
    listed = file_list(d) or set()
    log(set(new) <= listed, f"{name}: the new build's files are now listed as the player's", f"{len(listed)} listed")
    rc, secs = run_uninstaller(out, "final")
    log(rc == 0, f"{name}: uninstall runs", f"exit {rc}")


def project_version():
    """project(VERSION) in the checkout's top CMakeLists.txt, as check-upgrade.sh reads it."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "CMakeLists.txt")
    with open(path, encoding="utf-8") as f:
        m = re.search(r"^ +VERSION ([0-9.]+)$", f.read(), re.M)
    return m.group(1) if m else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--old", action="append", required=True, help="NAME=older installer (.exe)")
    ap.add_argument("--new", required=True, help="the new installer")
    ap.add_argument("--new-stage", required=True, help="the folder the new installer was made from")
    ap.add_argument("--new-version", default=project_version(),
                    help="the version the new installer must show (default: project(VERSION) in CMakeLists.txt)")
    ap.add_argument("--old-stage", help="the folder the first --old installer was made from")
    ap.add_argument("--small-disk", help="a folder in the prefix's drive C: on a file system with room "
                    "for one copy of the app only (the failed-upgrade check)")
    ap.add_argument("--legacy-extra", help="an older installer made before VideoPlayer.files, of a build with "
                    "files the new build doesn't ship")
    ap.add_argument("--legacy-same", help="an older installer made before VideoPlayer.files, of a build with "
                    "the new build's file names")
    ap.add_argument("--clip", required=True, help="a short video for the app to play")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    os.environ.pop("VP_SETTINGS_DIR", None)
    t0 = time.monotonic()
    for i, spec in enumerate(a.old):
        name, _, setup = spec.partition("=")
        scenario(a, name, setup)
        if i == 0 and a.old_stage:
            scenario_running(a, name, setup)
        if i == 0 and a.small_disk:
            scenario_failed(a, name, setup)
        if i == 0:
            scenario_foreign(a, name, setup)
            scenario_killed(a, name, setup)
    if a.legacy_same:
        scenario_legacy(a, "legacy-same-files", a.legacy_same, True)
    if a.legacy_extra:
        scenario_legacy(a, "legacy-extra-files", a.legacy_extra, False)
    json.dump({"results": results, "seconds": round(time.monotonic() - t0)},
              open(os.path.join(a.out, "upgrade-checks.json"), "w"), indent=1)
    failed = [r for r in results if not r["ok"]]
    print(f"SUMMARY {len(results) - len(failed)} of {len(results)} checks passed in "
          f"{time.monotonic() - t0:.0f} s", flush=True)
    for r in failed:
        print("  FAIL " + r["what"], flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
