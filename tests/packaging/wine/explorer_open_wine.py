#!/usr/bin/env python3
"""The PC check's Explorer step under Wine, as far as Wine allows.

Windows PowerShell and its C# compiler don't run under Wine, so this runs
the step's shell call through its C twin (explorer-open-twin.c: the same
calls and flags), and the step's own log reader (the script's C#, run by
Mono, as explorer_open_test.py does) on the app's timing log:

  1. installs the Wine build's installer (for all users: Wine has no
     per-user Programs folder), with its "Open with" entry;
  2. asks Wine what opens .mp4 (AssocQueryString), as the step does;
  3. the probe: a .cmd file opened through the shell's Open must write
     the environment it got (the run's own single-instance key);
  4. opens the five files, last name first, through the shell's Open:
     with Video Player's own entry (SHCreateDefaultContextMenu on
     VideoPlayer.media), and, for comparison, the folder's own menu for
     the selection (GetUIObjectOf: Wine's default app for .mp4);
  5. reads each timing log with the step's reader, and keeps it.

Needs: a Wine prefix with nothing of Video Player installed (the one
scripts/wine/build-and-test.sh makes, after its run), an X display, Mono.

Usage: explorer_open_wine.py --setup <installer.exe> --twin <explorer-open-twin.exe> --out <folder>
"""

import argparse
import os
import shutil
import subprocess
import sys
import time
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import explorer_open_test as eot  # noqa: E402


def lines_of(work):
    trace = os.path.join(work, "timing.log")
    if not os.path.exists(trace):
        return []
    with open(trace, encoding="utf-8", errors="replace", newline="") as f:
        return f.read().split("\n")


def finish(case, work, lines, results, args, say):
    say("timing log: %d lines" % len([l for l in lines if l.strip()]))
    for l in lines:
        if any(k in l for k in ("Qt started", "single-instance", "batch complete", "open: ", "file asked", "wait for the rest")):
            say("  " + l.strip())
    settings = os.path.join(work, "settings")
    say("settings written to the run's own folder: %s" % (os.path.isdir(settings) and any(os.scandir(settings))))
    results.append((case, lines))
    # Kept as written, Windows line ends and all.
    with open(os.path.join(args.out, "wine-%s.log" % case), "w", encoding="utf-8", newline="") as f:
        f.write("\n".join(l for l in lines if l.strip()) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--setup", required=True)
    ap.add_argument("--twin", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    prefix = os.environ["WINEPREFIX"]
    drive_c = os.path.join(prefix, "drive_c")
    root_w = "C:\\vp-explorer"
    root = os.path.join(drive_c, "vp-explorer")
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    os.makedirs(args.out, exist_ok=True)
    report = []

    def say(line):
        print(line, flush=True)
        report.append(line)

    def wine(*cmd, env=None, timeout=120):
        r = subprocess.run(["wine"] + list(cmd), capture_output=True, text=True, env=env, timeout=timeout)
        return r.returncode, (r.stdout + r.stderr).strip()

    shutil.copyfile(args.twin, os.path.join(root, "twin.exe"))
    twin = root_w + "\\twin.exe"
    say("== install (all users, with \"Open with\")")
    rc, out = wine(args.setup, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/ALLUSERS",
                   "/DIR=" + root_w + "\\Video Player", "/TASKS=openwith", timeout=600)
    exe = os.path.join(root, "Video Player", "VideoPlayer.exe")
    say("installer exit %d; VideoPlayer.exe there: %s" % (rc, os.path.exists(exe)))
    if not os.path.exists(exe):
        return 1
    rc, out = wine("reg", "query", "HKEY_CLASSES_ROOT\\VideoPlayer.media\\shell\\open", "/s")
    say("HKCR\\VideoPlayer.media\\shell\\open:\n" + out)

    say("== what opens .mp4 (AssocQueryString)")
    rc, out = wine(twin, "assoc", ".mp4")
    say(out)

    results = []
    # The step's two ways through the shell, then the five copies started
    # directly, all at once, as Explorer would start them: no shell call, so
    # it shows what the Windows build's own log looks like for a selection.
    cases = [("progid", "VideoPlayer.media"), ("default", ""), ("direct", None)]
    how = os.environ.get("EXPLORER_TWIN_HOW", "")
    for case, route in cases:
        if how and route is not None:
            case += "-" + how
        work_w = root_w + "\\" + case
        work = os.path.join(root, case)
        sel = os.path.join(work, "Selected files")
        os.makedirs(sel)
        for name in ["Part 3.mp4", "Part 10.mp4", "Part 1.mp4", "Part 20.mp4", "Part 2.mp4"]:
            shutil.copyfile(eot.CLIP, os.path.join(sel, name))
        os.makedirs(os.path.join(work, "probe"))
        with open(os.path.join(work, "probe", "probe.cmd"), "w", newline="\r\n") as f:
            f.write("@echo off\n>\"%~dp0probe-said.txt\" echo %VP_EXPLORER_PROBE% %VP_INSTANCE_KEY%\n")
        env = dict(os.environ)
        key = "vp-explorer-check-" + uuid.uuid4().hex
        token = uuid.uuid4().hex
        env.update(VP_STARTUP_LOG=work_w + "\\timing.log", VP_INSTANCE_KEY=key,
                   VP_SETTINGS_DIR=work_w + "\\settings", VP_EXPLORER_PROBE=token,
                   VP_NO_SYSTEM_MEDIA_KEYS="1")
        env.pop("VP_PLAIN_OPEN", None)

        files = [work_w + "\\Selected files\\" + n for n in reversed(eot.NAMES)]
        if route is None:
            say("== direct: five copies of the app started at once, one file each, last name first")
            exe_w = root_w + "\\Video Player\\VideoPlayer.exe"
            procs = [subprocess.Popen(["wine", exe_w, f], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                     for f in files]
            time.sleep(15)
            for p in procs:
                if p.poll() is None:
                    p.terminate()
            wine("taskkill", "/F", "/IM", "VideoPlayer.exe")
            time.sleep(1)
            finish(case, work, lines_of(work), results, args, say)
            continue
        say("== %s: the probe (.cmd through the shell's Open)" % case)
        rc, out = wine(twin, "open", "", work_w + "\\probe\\probe.cmd", env=env)
        said = ""
        for _ in range(150):
            p = os.path.join(work, "probe", "probe-said.txt")
            if os.path.exists(p):
                said = open(p, errors="replace").read().strip()
                if said:
                    break
            time.sleep(0.1)
        say(out)
        say("probe wrote: %r (want %r): %s" % (said, token + " " + key, "PASS" if said == token + " " + key else "FAIL"))

        say("== %s: the five files, last name first, through the shell's Open%s" % (
            case, " with " + route if route else " (the folder's own menu)"))
        t0 = time.monotonic()
        rc, out = wine(twin, "open", route, *files, env=env)
        say(out)
        say("twin exit %d after %.1f s" % (rc, time.monotonic() - t0))
        time.sleep(12)
        wine("taskkill", "/F", "/IM", "VideoPlayer.exe")
        time.sleep(1)
        finish(case, work, lines_of(work), results, args, say)

    work = os.path.join(args.out, "reader")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    reader = eot.Reader(work)
    got = reader.read([(eot.NAMES, None, lines) for _, lines in results])
    say("== the step's reader")
    for (case, _), (v, detail, _, _) in zip(results, got):
        say("%s: %s -- %s" % (case, v or "(no verdict)", detail))

    say("== uninstall")
    rc, out = wine(root_w + "\\Video Player\\unins000.exe", "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", timeout=300)
    say("uninstaller exit %d" % rc)
    with open(os.path.join(args.out, "wine-run.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(report) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
