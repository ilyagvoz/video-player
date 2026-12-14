#!/usr/bin/env python3
"""The Mac check's Finder-way open (packaging/macos/finder-open-test.sh), on
any machine (run by ctest).

On the owner's Mac the smoke test opens a sample in the installed app with
macOS's open command (open -n -W -a <app> ... <file> --args ...), the way a
double-click in Finder does: LaunchServices hands the file over as an
open-documents Apple Event, never on the command line. Only a Mac can do
that for real. Here the script runs, unchanged, under bash with a stand-in
for open (it starts the app in launchd's bare environment plus --env, with
--stdout and --stderr, and hands it the file in VP_FAKE_ODOC, as the Apple
Event would) and a stand-in app (a shell script that answers as the real
app's log does). The cases show what the owner's run would report:

- the file arrives and plays: ok, and the window size went to the run's own
  settings folder;
- this Mac's open can't start the app with the run's own settings folder
  (no --env option, --env ignored, no output files, open refuses, the probe
  hangs): "not tested" with the reason, exit 0, and the file is never
  opened, so nothing could touch the person's own settings;
- the file never arrives, arrives but never finishes, can't play, the app
  quits without playing it or halfway (no "End of the list" line), no
  picture, no sound, the second start without
  the settings folder, the window size kept elsewhere: FAIL (exit 1) with an
  error: line;
- every copy of the app that the check started is gone at the end, while a
  copy of the app elsewhere (the person's own player) keeps running;
- the folder macOS reports as /private/var/... still counts;
- the script's own folder is deleted, and the copy is forgotten by
  LaunchServices (lsregister -u).

With --app <the built app's program>, the real app's probe start too:
--notices-path, with VP_SETTINGS_DIR and QT_FORCE_STDERR_LOGGING=1, prints
the "Settings: kept in <folder>" line that the probe looks for, and writes
nothing in that folder (it quits before it reads or writes a setting).

Run again with BASH_COMPAT=3.2 (the Mac's bash) and with each other awk found
here (mawk, original-awk: macOS's awk is the One True AWK), on the main cases.

Usage: finder_open_test.py [--app <VideoPlayer program>]     (exit 0 when every case holds)
"""

import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPT = os.path.join(REPO, "packaging", "macos", "finder-open-test.sh")
SAMPLE = os.path.join(REPO, "tests", "data", "clip_160x90.mp4")
BASH = shutil.which("bash") or "/bin/bash"

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("     | " + detail.rstrip("\n").replace("\n", "\n     | "))


def write_tool(path, body):
    with open(path, "w") as f:
        f.write("#!/bin/bash\n" + body)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


# Stand-in for macOS's open. Logs each call. STANDIN_MODE: ok, no-env-option
# (an open without --env: usage, exit 1), env-ignored (the app gets neither
# --env nor open's environment), env-ignored-second (only the second start),
# no-output (--stdout/--stderr go nowhere), launch-fails (open's own error).
OPEN = r'''
echo "open $*" >> "$STANDIN_CALLS"
n=$(grep -c '^open ' "$STANDIN_CALLS")
envs=(); files=(); app=""; out=/dev/null; err=/dev/null; args=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    -n|-W) shift ;;
    -a) app="$2"; shift 2 ;;
    --env) if [[ $STANDIN_MODE == no-env-option ]]; then
               echo "open: unrecognized option \`--env'"
               echo "Usage: open [-e] [-t] [-f] [-W] [-R] [-n] [-g] [-h] [-a <application>] [filenames] [--args arguments]"
               exit 1
           fi
           envs+=("$2"); shift 2 ;;
    --stdout) out="$2"; shift 2 ;;
    --stderr) err="$2"; shift 2 ;;
    --args) shift; args=("$@"); break ;;
    -*) echo "open: unrecognized option '$1'"; exit 1 ;;
    *) files+=("$1"); shift ;;
  esac
done
if [[ $STANDIN_MODE == launch-fails ]]; then
    echo "The application cannot be opened for an unexpected reason, error=Error Domain=NSOSStatusErrorDomain Code=-10827"
    exit 1
fi
[[ $STANDIN_MODE == env-ignored ]] && envs=()
[[ $STANDIN_MODE == env-ignored-second && $n == 2 ]] && envs=()
[[ $STANDIN_MODE == no-output ]] && { out=/dev/null; err=/dev/null; }
# launchd's environment, not the caller's; the file as the Apple Event.
env -i HOME="$HOME" PATH=/usr/bin:/bin FAKE_APP_MODE="$FAKE_APP_MODE" \
    FAKE_PRIVATE="${FAKE_PRIVATE:-}" ${envs[@]+"${envs[@]}"} VP_FAKE_ODOC="${files[*]}" \
    "$app/Contents/MacOS/VideoPlayer" ${args[@]+"${args[@]}"} > "$out" 2> "$err"
exit 0
'''

# Stand-in app: answers like the real app's log. FAKE_APP_MODE: plays,
# never-arrives (waits, file never comes), hangs (file comes, never ends),
# cant-play, nothing (quits without a Playing line), no-video, no-sound,
# probe-hangs, settings-elsewhere (plays, but saves no [window] there),
# quits-halfway (picture, sound and settings, then a crash before the end).
# FAKE_PRIVATE=1: macOS's /private/var spelling of the paths.
APP = r'''
p=""; [[ $FAKE_PRIVATE == 1 ]] && p=/private
[[ -n ${VP_SETTINGS_DIR:-} ]] && echo "Settings: kept in $p$VP_SETTINGS_DIR (VP_SETTINGS_DIR)" >&2
waitforever() { trap 'kill $! 2>/dev/null; exit 143' TERM; sleep 600 & wait $!; }
for a in "$@"; do
    if [[ $a == --notices-path ]]; then
        [[ $FAKE_APP_MODE == probe-hangs ]] && waitforever
        echo "/Applications/Video Player.app/Contents/Resources/THIRD-PARTY-NOTICES.txt"; exit 0
    fi
done
save() {
    [[ -n ${VP_SETTINGS_DIR:-} && $FAKE_APP_MODE != settings-elsewhere ]] || return 0
    mkdir -p "$VP_SETTINGS_DIR/VideoPlayer"; printf '[window]\nwidth=640\n' > "$VP_SETTINGS_DIR/VideoPlayer/Video Player.ini"
}
f="$VP_FAKE_ODOC"
case $FAKE_APP_MODE in
    never-arrives) waitforever ;;
    nothing) echo "Nothing to play in what was opened" >&2; save; exit 1 ;;
esac
echo "Playing 1/1: $p$f" >&2
case $FAKE_APP_MODE in
    hangs) waitforever ;;
    cant-play) echo "Can't play $f: unrecognized file format" >&2; save; exit 1 ;;
esac
echo "mpv info: [cplayer] (+) Video --vid=1 (*) (h264 160x90 25.000fps)" >&2
[[ $FAKE_APP_MODE == no-sound ]] || echo "mpv info: [cplayer] AO: [null] 44100Hz mono 1ch floatp" >&2
[[ $FAKE_APP_MODE == no-video ]] || echo "mpv info: [cplayer] VO: [libmpv] 160x90 yuv420p" >&2
save
[[ $FAKE_APP_MODE == quits-halfway ]] && exit 139
echo "End of the list: every file played to its end" >&2
exit 0
'''

LSREGISTER = r'''
echo "lsregister $*" >> "$STANDIN_CALLS"
'''


def processes_with(text):
    out = subprocess.run(["ps", "-A", "-ww", "-o", "pid=", "-o", "command="],
                         capture_output=True, text=True).stdout
    return [line for line in out.splitlines() if text in line]


def run_case(root, mode, open_mode="ok", private=False, extra_env=None):
    """Runs the script once; returns (exit code, output, calls, its temp folders left)."""
    app = os.path.join(root, "Applications", "Video Player.app")
    calls = os.path.join(root, "calls.txt")
    open(calls, "w").close()
    tmp = os.path.join(root, "tmp")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    env = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": root,
        "TMPDIR": tmp + "//",   # a slash too many, as macOS's TMPDIR can give mktemp
        "LC_ALL": "C",
        "VP_OPEN": os.path.join(root, "bin", "open"),
        "VP_LSREGISTER": os.path.join(root, "bin", "lsregister"),
        "VP_FINDER_OPEN_TIMEOUT": "3",
        "VP_FINDER_PROBE_TIMEOUT": "3",
        "STANDIN_CALLS": calls,
        "STANDIN_MODE": open_mode,
        "FAKE_APP_MODE": mode,
        "FAKE_PRIVATE": "1" if private else "",
    }
    env.update(extra_env or {})
    r = subprocess.run([BASH, SCRIPT, app, SAMPLE], env=env, capture_output=True, text=True, timeout=60)
    with open(calls) as f:
        called = f.read()
    return r.returncode, r.stdout + r.stderr, called, os.listdir(tmp)


def setup(root):
    os.makedirs(os.path.join(root, "bin"))
    write_tool(os.path.join(root, "bin", "open"), OPEN)
    write_tool(os.path.join(root, "bin", "lsregister"), LSREGISTER)
    for where in ("Applications", "Own"):
        macos = os.path.join(root, where, "Video Player.app", "Contents", "MacOS")
        os.makedirs(macos)
        write_tool(os.path.join(macos, "VideoPlayer"), APP)


def real_app_probe(app):
    """The real app, started as the probe starts it: names the folder, writes nothing."""
    folder = tempfile.mkdtemp(prefix="finder-open-probe-")
    try:
        settings = os.path.join(folder, "settings")
        env = dict(os.environ, VP_SETTINGS_DIR=settings, QT_FORCE_STDERR_LOGGING="1")
        if sys.platform.startswith("linux"):
            env["QT_QPA_PLATFORM"] = "offscreen"   # no display needed: it quits before any window
        r = subprocess.run([app, "--notices-path"], env=env, capture_output=True, text=True, timeout=60)
        expect("real app's probe start: prints the line the probe looks for",
               ("Settings: kept in " + settings) in r.stderr, r.stdout + r.stderr)
        written = [os.path.join(d, f) for d, _, fs in os.walk(folder) for f in fs]
        expect("real app's probe start: writes no setting", not written, repr(written))
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def main():
    args = sys.argv[1:]
    if args[:1] == ["--app"] and len(args) == 2:
        real_app_probe(args[1])
    elif args:
        print(__doc__)
        return 2
    if not os.path.isfile(SAMPLE):
        print("no sample at " + SAMPLE)
        return 1
    root = tempfile.mkdtemp(prefix="finder-open-")
    own = None
    try:
        setup(root)
        app_bin = os.path.join(root, "Applications", "Video Player.app", "Contents", "MacOS", "VideoPlayer")
        # The person's own player, running from elsewhere: it must survive.
        own_bin = os.path.join(root, "Own", "Video Player.app", "Contents", "MacOS", "VideoPlayer")
        own = subprocess.Popen([BASH, own_bin], env={"FAKE_APP_MODE": "never-arrives", "PATH": "/usr/bin:/bin"},
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def common(label, rc, out, calls, left, want_rc):
            expect(label + ": exit code %d" % want_rc, rc == want_rc, "exit code %d\n%s" % (rc, out))
            expect(label + ": no copy of the app left running", not processes_with(app_bin),
                   "\n".join(processes_with(app_bin)))
            expect(label + ": its temporary folder is deleted", not left, repr(left))

        def fails(label, mode, want, **kw):
            rc, out, calls, left = run_case(root, mode, **kw)
            common(label, rc, out, calls, left, 1)
            expect(label + ": says why", want in out and "error: " in out, out)
            expect(label + ": no ok line at the end", "played to the end" not in out, out)
            return out

        def not_tested(label, open_mode, want, mode="plays"):
            rc, out, calls, left = run_case(root, mode, open_mode=open_mode)
            common(label, rc, out, calls, left, 0)
            lines = [l for l in out.splitlines() if l.startswith("not tested: ")]
            expect(label + ": one not-tested line with the reason",
                   len(lines) == 1 and lines[0].startswith("not tested: open from Finder (open -a): the whole check (")
                   and want in lines[0] and lines[0].endswith(")"), out)
            expect(label + ": the file is never opened (the probe alone)",
                   calls.count("open ") == 1 and "--notices-path" in calls and "Finder sample" not in calls, calls)
            expect(label + ": no error line", "error: " not in out, out)

        # --- it plays ----------------------------------------------------------------
        rc, out, calls, left = run_case(root, "plays")
        common("plays", rc, out, calls, left, 0)
        expect("plays: ok line", "ok: the file opened the Finder way reached the player and played to the end" in out, out)
        opens = [l for l in calls.splitlines() if l.startswith("open ")]
        expect("plays: two starts, both new copies that open waits for, with the settings folder and output files",
               len(opens) == 2 and all(" -n -W -a " in l and "--env VP_SETTINGS_DIR=" in l and "--stdout " in l
                                        and "--stderr " in l for l in opens), calls)
        expect("plays: the copy that plays leaves the Mac's media keys alone (VP_NO_SYSTEM_MEDIA_KEYS)",
               len(opens) == 2 and "--env VP_NO_SYSTEM_MEDIA_KEYS=1 " in opens[1], calls)
        expect("plays: the file is open's argument, before --args, never after it",
               len(opens) == 2 and "Finder sample clip_160x90.mp4 --args --exit-on-end --mpv-option ao=null" in opens[1]
               and "Finder sample" not in opens[1].split(" --args ", 1)[1], calls)
        expect("plays: the copy is forgotten by LaunchServices",
               "lsregister -u " + os.path.join(root, "Applications", "Video Player.app") in calls, calls)
        rc, out, calls, left = run_case(root, "plays", private=True)
        common("plays (/private/var paths)", rc, out, calls, left, 0)
        expect("plays (/private/var paths): ok line", "played to the end" in out, out)

        # --- not tested ----------------------------------------------------------------
        not_tested("open without --env", "no-env-option", "unrecognized option")
        not_tested("--env ignored", "env-ignored", "did not get this run's own settings folder")
        not_tested("no output files", "no-output", "wrote nothing to the files given by --stdout and --stderr")
        not_tested("open refuses", "launch-fails", "-10827")
        not_tested("probe hangs", "ok", "did not end within 3 s", mode="probe-hangs")

        # --- failures --------------------------------------------------------------------
        fails("never arrives", "never-arrives", "never reached the player within 3 s")
        fails("never finishes", "hangs", "reached the player, but it did not finish playing within 3 s")
        fails("can't play", "cant-play", "could not play the file opened the Finder way: Can't play")
        fails("quits without playing", "nothing", "the app quit without a \"Playing\" line")
        fails("no picture", "no-video", "no video was drawn")
        fails("no sound", "no-sound", "no sound was decoded")
        fails("second start without the settings folder", "plays", "did not use this run's own settings folder",
              open_mode="env-ignored-second")
        fails("window size kept elsewhere", "settings-elsewhere", "kept its window size outside")
        fails("quits halfway", "quits-halfway", "the app quit before it reached its end")

        # --- the Mac's bash and other awks, on the main cases -----------------------------------
        variants = [("bash 3.2 mode", {"BASH_COMPAT": "3.2"}, None)]
        seen = {os.path.realpath(shutil.which("awk") or "")}
        for awk in ("mawk", "original-awk", "nawk", "busybox"):
            path = shutil.which(awk)
            if path and os.path.realpath(path) not in seen:
                seen.add(os.path.realpath(path))
                variants.append(("awk = " + awk, {}, path))
        for label, extra, awk in variants:
            env = dict(extra)
            if awk:
                shim = os.path.join(root, "awk-" + os.path.basename(awk))
                os.makedirs(shim, exist_ok=True)
                body = 'exec "%s" awk "$@"\n' % awk if awk.endswith("busybox") else 'exec "%s" "$@"\n' % awk
                write_tool(os.path.join(shim, "awk"), body)
                env["PATH"] = shim + os.pathsep + os.environ.get("PATH", "/usr/bin:/bin")
            rc, out, calls, left = run_case(root, "plays", private=True, extra_env=env)
            common("plays, " + label, rc, out, calls, left, 0)
            expect("plays, %s: ok line" % label, "played to the end" in out, out)
            rc, out, calls, left = run_case(root, "never-arrives", extra_env=env)
            common("never arrives, " + label, rc, out, calls, left, 1)
            expect("never arrives, %s: says why" % label, "never reached the player" in out, out)

        expect("the person's own player (another copy) still runs", own.poll() is None)
    finally:
        if own is not None and own.poll() is None:
            own.terminate()
            try:
                own.wait(5)
            except subprocess.TimeoutExpired:
                own.kill()
        shutil.rmtree(root, ignore_errors=True)

    if FAILURES:
        print("\n%d case(s) failed: %s" % (len(FAILURES), ", ".join(FAILURES)))
        return 1
    print("\nevery case holds")
    return 0


if __name__ == "__main__":
    sys.exit(main())
