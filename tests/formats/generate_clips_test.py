#!/usr/bin/env python3
"""Tests that a stuck FFmpeg call can't stall tests/formats/generate_clips.py
(run by ctest).

Once, on a CI machine, one FFmpeg call that makes a clip hung, and the format
check sat there until its 5-minute cap cut it off, before any clip played
and without naming the clip. The generator now gives each call a time limit
(--call-limit), kills a stuck call with every process it started, names the
clip, and tries it once more; a clip still not made fails the run, and after
--max-stuck stuck calls it stops trying. FFmpeg is stood in by small shell
scripts, so this runs without FFmpeg:

- one that hangs every time: the run fails within seconds, names the clip
  and what happened, lists it as skipped, and leaves no process behind;
- one that hangs on its first try only: the retry makes the clip, and the
  run passes;
- one that hangs on every clip: the run stops after --max-stuck stuck calls
  and fails, the clips not tried listed as skipped.
- one whose child leaves its process group and holds the output pipe open:
  the run still ends within seconds, naming the clip, without a traceback
  (and the test checks that the child really escaped the kill).
- one that exits 0 with part of the file written while its child still
  holds the pipe: both tries count as stuck, and the clip is not made.

It also checks the peaks of a clip written byte by byte ("file_peaks"): a
stand-in whose level report has a channel at full scale (a click, as zero
padding made at the end of the .sds sample) fails the run, naming the clip
and the channel; one at the tone's level passes.

The stand-ins are POSIX shell scripts, so on Windows this checks nothing and
says so in a "SKIP: " line, which the PC's summary shows as not tested.

Usage: generate_clips_test.py     (exit 0 when every case holds)
"""

import hashlib
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "generate_clips.py")

FAILURES = []

# A stand-in FFmpeg. It answers -version at once (with FFVER as its version,
# if set, and FFEXIT as its exit code). For a clip it writes its
# own pid and its child's to PIDS, then either hangs (a child that sleeps and
# holds the output pipe open, as a stuck FFmpeg would) or writes the output
# file (the last argument) and exits 0. MODE: "hang" always hangs; "once"
# hangs only on its first clip call (a marker file says it has hung).
STAND_IN = r"""#!/bin/sh
case "$*" in *-version*) echo "ffmpeg version ${FFVER:-stand-in} Copyright (c) the stand-in"; exit "${FFEXIT:-0}";; esac
case "$*" in *-decoders*)
    # The decoder list (generate_clips.py, has_decoder). MODE noqoa: an
    # FFmpeg older than 7.0, with no QOA decoder.
    printf 'Decoders:\n ------\n A....D pcm_s16le   PCM signed 16-bit little-endian\n'
    [ "$MODE" = noqoa ] || printf ' A....D qoa   QOA (Quite OK Audio)\n'
    exit 0;;
esac
case "$*" in *astats*)
    # A whole clip's level report (generate_clips.py, check_file_peaks).
    # MODE click: the channel peaks at full scale. MODE noqoa: it can't
    # decode the file (as FFmpeg 6.1 can't open a .qoa).
    [ "$MODE" = noqoa ] && { echo "Error opening input: Invalid data found when processing input"; exit 1; }
    peak=-8.726098; [ "$MODE" = click ] && peak=0.000000
    printf '[Parsed_astats_0 @ 0x1] Channel: 1\n[Parsed_astats_0 @ 0x1] Peak level dB: %s\n' "$peak"
    exit 0;;
esac
for last; do :; done
if [ "$MODE" = exits0 ]; then
    # Writes part of the file and exits 0, while a child it started still
    # holds the output pipe open (and is still "writing").
    printf 'part' > "$last"
    echo "$$" >> "$PIDS"
    sleep 600 &
    echo "$!" >> "$PIDS"
    exit 0
fi
if [ "$MODE" = escape ]; then
    # A child that leaves the process group (a session of its own, by
    # Python's os.setsid: macOS has no setsid command), so the kill misses
    # it, and holds the output pipe open; it writes its pid to MARK once it
    # has left. The stand-in itself hangs too.
    "$PY" -c 'import os, sys, time
os.setsid()
open(sys.argv[1], "w").write(str(os.getpid()))
time.sleep(600)' "$MARK" &
    sleep 600
fi
if [ "$MODE" = hang ] || { [ "$MODE" = once ] && [ ! -e "$MARK" ]; }; then
    : > "$MARK"
    echo "$$" >> "$PIDS"
    sleep 600 &
    echo "$!" >> "$PIDS"
    wait
fi
printf 'clip' > "$last"
exit 0
"""


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     | " + str(detail).replace("\n", "\n     | "))


def alive(pid):
    """True while the process runs (a zombie, already dead, is not)."""
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return True


def run_tool(work, mode, *extra):
    out = os.path.join(work, "clips-" + mode)
    shutil.rmtree(out, ignore_errors=True)
    pids = os.path.join(work, "pids-" + mode)
    mark = os.path.join(work, "mark-" + mode)
    for f in (pids, mark):
        if os.path.exists(f):
            os.remove(f)
    env = dict(os.environ, MODE=mode, PIDS=pids, MARK=mark, PY=sys.executable)
    start = time.monotonic()
    try:
        p = subprocess.run([sys.executable, "-I", TOOL, out, "--ffmpeg", os.path.join(work, "ffmpeg"),
                            "--min-clips", "1", *extra],
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, env=env, timeout=60)
        rc, log = p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        rc, log = "timeout", "still running after 60 s\n%s" % (e.output or "")
    took = time.monotonic() - start
    manifest = {}
    if os.path.exists(os.path.join(out, "manifest.json")):
        with open(os.path.join(out, "manifest.json"), encoding="utf-8") as f:
            manifest = json.load(f)
    started = []
    if os.path.exists(pids):
        with open(pids) as f:
            started = [int(x) for x in f.read().split()]
    time.sleep(0.3)   # let killed processes be reaped
    left = [pid for pid in started if alive(pid)]
    return rc, log, took, manifest, started, left


def check_inputs(work):
    """inputs.json and --check-inputs (the format check takes an earlier
    run's clips only if what they were made from is the same now), in a copy
    of the scripts and their files laid out as in the repository: a sample
    a clip was made from is listed with its SHA-256, and changing it makes
    the check fail, naming it; files nothing read (a README, a new file in
    tests/data, a sample of a clip not made) and the clips' own folder are
    not listed, and changing them changes nothing. The FFmpeg that made the
    clips is recorded by its version line, and an FFmpeg that gives another
    one, or the same one with an exit code other than 0, fails the check;
    --ffmpeg-version prints exactly the recorded line (the format check's
    cache key), and nothing, with exit code 1, for an FFmpeg that fails or
    doesn't run. A second run, with Python's byte code of the
    modules now in __pycache__, lists the same files."""
    repo = os.path.join(work, "repo")
    fmt = os.path.join(repo, "tests", "formats")
    data = os.path.join(repo, "tests", "data")
    os.makedirs(data)
    shutil.copytree(os.path.join(HERE, "samples"), os.path.join(fmt, "samples"))
    for name in ("generate_clips.py", "offered_clips.py"):
        shutil.copy(os.path.join(HERE, name), fmt)
    for name in ("make_spatial_sound.py", "make_tune_mod.py"):
        shutil.copy(os.path.join(HERE, "..", "data", name), data)
    os.makedirs(os.path.join(repo, "src", "playlist"))
    shutil.copy(os.path.join(HERE, "..", "..", "src", "playlist", "MediaFiles.cpp"), os.path.join(repo, "src", "playlist"))
    with open(os.path.join(data, "README.md"), "w") as f:
        f.write("test files\n")
    tool = os.path.join(fmt, "generate_clips.py")
    out = os.path.join(repo, "clips")       # in the repository, as on CI
    env = dict(os.environ, MODE="plain", PIDS=os.path.join(work, "pids-plain"),
               MARK=os.path.join(work, "mark-plain"), PY=sys.executable)
    # The second run below needs the byte code written next to the modules,
    # as a plain Python writes it. A shell that tells Python to write none
    # (PYTHONDONTWRITEBYTECODE), or to write it elsewhere
    # (PYTHONPYCACHEPREFIX), failed that check, not the script: the Mac's
    # 0.5.0 run, whose own shell sets the first.
    for name in ("PYTHONDONTWRITEBYTECODE", "PYTHONPYCACHEPREFIX"):
        env.pop(name, None)
    # Without -I, as the format check runs it: the script's folder is then
    # first on Python's import path, and Python lists it again once the
    # script writes offered_clips.py's __pycache__ there. That is not a
    # folder the clips are made from (it would fail every later check).
    # mp4_h264_rotated90 is made in two calls, the second reading what the
    # first wrote in the clips' folder.
    def make(out):
        p = subprocess.run([sys.executable, tool, out, "--ffmpeg", os.path.join(work, "ffmpeg"),
                            "--min-clips", "1", "--offered",
                            "--only", "mp4_vvc_aac,mp4_h264_aac,mp4_h264_rotated90,audio_mod_tracker"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env, timeout=120)
        try:
            with open(os.path.join(out, "inputs.json")) as f:
                record = json.load(f)
        except (OSError, ValueError) as e:
            record = {"files": {}, "error": str(e)}
        return p, record

    p, record = make(out)
    expect("inputs: the clips are made (stand-in FFmpeg)", p.returncode == 0, p.stdout)

    def check(ffver=None, ffexit=None):
        c = subprocess.run([sys.executable, "-I", tool, out, "--check-inputs", "--ffmpeg", os.path.join(work, "ffmpeg")],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
                           env=dict(os.environ, **({"FFVER": ffver} if ffver else {}),
                                    **({"FFEXIT": ffexit} if ffexit else {})))
        return c.returncode, c.stdout

    def version(ffmpeg="ffmpeg", ffexit=None):
        c = subprocess.run([sys.executable, "-I", tool, "--ffmpeg-version", "--ffmpeg", os.path.join(work, ffmpeg)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60,
                           env=dict(os.environ, **({"FFEXIT": ffexit} if ffexit else {})))
        return c.returncode, c.stdout, c.stderr

    files = record.get("files", {})
    with open(os.path.join(fmt, "samples", "mp4_vvc_aac.mp4"), "rb") as f:
        vvc_sha = hashlib.sha256(f.read()).hexdigest()
    expect("inputs: the sample a clip was made from is listed with its SHA-256, and so is the script",
           files.get("tests/formats/samples/mp4_vvc_aac.mp4") == vvc_sha
           and "tests/formats/generate_clips.py" in files, json.dumps(record, indent=1))
    expect("inputs: the offered types' list and their samples' script are listed (--offered)",
           "src/playlist/MediaFiles.cpp" in files and "tests/formats/offered_clips.py" in files,
           json.dumps(record, indent=1))
    expect("inputs: the modules loaded from tests/data are listed (one when the script starts, one for a clip)",
           "tests/data/make_spatial_sound.py" in files and "tests/data/make_tune_mod.py" in files,
           json.dumps(record, indent=1))
    expect("inputs: nothing else is listed: no sample of a clip not made, no README, nothing of the clips' folder",
           "tests/formats/samples/mkv_vvc_opus.mkv" not in files and "tests/data/README.md" not in files
           and not any(n.startswith("clips/") for n in files) and not record.get("folders"),
           json.dumps(record, indent=1))
    expect("inputs: the FFmpeg that made the clips is recorded by its version line",
           record.get("ffmpeg") == "ffmpeg version stand-in Copyright (c) the stand-in", json.dumps(record, indent=1))
    rc, log = check()
    expect("inputs: as made, the check passes", rc == 0, log)
    rc, log = check(ffver="stand-in-2")
    expect("inputs: another FFmpeg version fails the check, naming both versions",
           rc == 1 and "FFmpeg: made by 'ffmpeg version stand-in Copyright" in log
           and "now 'ffmpeg version stand-in-2 Copyright" in log, log)
    rc, log = check(ffver="stand-in")
    expect("inputs: the same FFmpeg version again, the check passes", rc == 0, log)
    rc, log = subprocess.run([sys.executable, "-I", tool, out, "--check-inputs", "--ffmpeg",
                              os.path.join(work, "no-such-ffmpeg")], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=60).returncode, ""
    expect("inputs: an FFmpeg that doesn't run fails the check", rc == 1)
    rc, log = check(ffexit="1")
    expect("inputs: the same version line from an FFmpeg that exits with an error fails the check",
           rc == 1 and "now '(does not run)'" in log, log)
    rc, said, err = version()
    expect("version: --ffmpeg-version prints exactly the line inputs.json records, exit code 0",
           rc == 0 and said == record.get("ffmpeg", "?") + "\n", "exit %s\n%r\n%s" % (rc, said, err))
    rc, said, err = version(ffexit="1")
    expect("version: an FFmpeg that prints its version line but exits with an error gives none (exit code 1)",
           rc == 1 and said == "", "exit %s\n%r\n%s" % (rc, said, err))
    rc, said, err = version(ffmpeg="no-such-ffmpeg")
    expect("version: an FFmpeg that doesn't run gives none (exit code 1)",
           rc == 1 and said == "", "exit %s\n%r\n%s" % (rc, said, err))

    # Made again, into another folder: offered_clips.py and the modules of
    # tests/data are now read from their byte code in __pycache__, which
    # counts as the .py file.
    caches = [os.path.join(d, "__pycache__") for d in (fmt, data)]
    p2, record2 = make(os.path.join(repo, "clips2"))
    expect("inputs: made again with the byte code in __pycache__, the same files are listed",
           p2.returncode == 0 and all(os.path.isdir(d) for d in caches)
           and record2.get("files") == files,
           "byte code folders %s\n%s\n%s" % ([os.path.isdir(d) for d in caches], p2.stdout,
                                              json.dumps(record2, indent=1)))
    shutil.rmtree(os.path.join(repo, "clips2"))

    with open(os.path.join(data, "README.md"), "a") as f:
        f.write("more\n")
    with open(os.path.join(data, "steps_99s.spx"), "wb") as f:
        f.write(b"a test file the clips don't use")
    with open(os.path.join(fmt, "samples", "mkv_vvc_opus.mkv"), "ab") as f:
        f.write(b"x")
    rc, log = check()
    expect("inputs: a changed README, a new file in tests/data, a changed sample no clip used: still passes",
           rc == 0, log)

    vvc = os.path.join(fmt, "samples", "mp4_vvc_aac.mp4")
    with open(vvc, "rb") as f:
        keep = f.read()
    with open(vvc, "ab") as f:
        f.write(b"x")
    rc, log = check()
    expect("inputs: a changed sample that a clip was made from fails the check, naming it",
           rc == 1 and "tests/formats/samples/mp4_vvc_aac.mp4: changed" in log, log)
    with open(vvc, "wb") as f:
        f.write(keep)
    os.remove(os.path.join(data, "make_tune_mod.py"))
    rc, log = check()
    expect("inputs: a module the clips were made with, gone, fails the check",
           rc == 1 and "tests/data/make_tune_mod.py: gone" in log, log)
    shutil.copy(os.path.join(HERE, "..", "data", "make_tune_mod.py"), data)
    rc, log = check()
    expect("inputs: put back as it was, the check passes again", rc == 0, log)
    os.remove(os.path.join(out, "inputs.json"))
    rc, log = check()
    expect("inputs: clips with no inputs.json fail the check", rc == 1, log)


def main():
    if os.name != "posix":
        # "SKIP: " as the local builds' summaries read it (scripts/local/test-notes.py,
        # build-macos.sh's NOTES_AWK): this test then shows as not tested, never as passed.
        print("SKIP: the FFmpeg stand-ins are POSIX shell scripts; nothing checked on this system")
        return 0
    work = tempfile.mkdtemp(prefix="vp-genclips-")
    try:
        ff = os.path.join(work, "ffmpeg")
        with open(ff, "w") as f:
            f.write(STAND_IN)
        os.chmod(ff, os.stat(ff).st_mode | stat.S_IXUSR)

        # Hangs every time: one clip, 1 s limit, two tries.
        rc, log, took, man, started, left = run_tool(work, "hang", "--only", "mp4_h264_aac", "--call-limit", "1")
        expect("stuck every time: the run fails (exit code 1)", rc == 1, "exit %s\n%s" % (rc, log))
        expect("stuck every time: it ends within seconds (two 1 s tries), not at a job's cap",
               took < 10, "%.1f s\n%s" % (took, log))
        expect("stuck every time: the message names the clip, the limit and both tries",
               "FFmpeg call for mp4_h264_aac still running after 1 s (try 1 of 2), killed" in log
               and "FFmpeg call for mp4_h264_aac still running after 1 s (try 2 of 2), killed" in log, log)
        skipped = {s["name"]: s["reason"] for s in man.get("skipped", [])}
        expect("stuck every time: the clip is listed as skipped, with why, and not as made",
               "still running after 1 s" in skipped.get("mp4_h264_aac", "")
               and not any(c["name"] == "mp4_h264_aac" for c in man.get("clips", [])),
               json.dumps(man, indent=1))
        expect("stuck every time: the final error names the clip",
               "error: could not make mp4_h264_aac" in log, log)
        expect("stuck every time: the stand-in and its child were killed (nothing left running)",
               len(started) == 4 and not left, "started %s, still running %s" % (started, left))

        # Hangs on its first try only: the retry makes the clip.
        rc, log, took, man, started, left = run_tool(work, "once", "--only", "mp4_h264_aac", "--call-limit", "1")
        expect("stuck once: the retry makes the clip and the run passes",
               rc == 0 and any(c["name"] == "mp4_h264_aac" for c in man.get("clips", []))
               and not man.get("skipped"), "exit %s\n%s" % (rc, log))
        expect("stuck once: the log says it was stuck, and made on the second try",
               "mp4_h264_aac still running after 1 s (try 1 of 2)" in log
               and "mp4_h264_aac: made on the second try" in log
               and "stuck FFmpeg calls, killed at the limit: mp4_h264_aac" in log, log)
        expect("stuck once: nothing left running", not left, "still running %s" % left)

        # Hangs on every clip: stop after 3 stuck calls.
        five = "mp4_h264_aac,mov_h264_aac,mkv_h264_flac,flv_h264_aac,ts_h264_aac"
        rc, log, took, man, started, left = run_tool(work, "hang", "--only", five, "--call-limit", "1",
                                                     "--max-stuck", "3")
        skipped = {s["name"]: s["reason"] for s in man.get("skipped", [])}
        expect("stuck on every clip: the run fails after 3 stuck calls, in seconds",
               rc == 1 and took < 10 and "error: stopped after 3 stuck FFmpeg calls" in log,
               "exit %s, %.1f s\n%s" % (rc, took, log))
        expect("stuck on every clip: the clips not tried are skipped as not tried",
               sorted(skipped) == sorted(five.split(","))
               and all(skipped[n].startswith("not tried") for n in ("flv_h264_aac", "ts_h264_aac")),
               json.dumps(skipped, indent=1))
        expect("stuck on every clip: nothing left running", not left, "still running %s" % left)

        # The same, four clips at a time (--jobs 4, as the Linux format check
        # makes them): the four first calls hang together, the run stops, the
        # clips not yet started are not tried, and every clip is listed once.
        eight = five + ",mpg_mpeg2_mp2_dvd,3gp_h263_aac,ogv_theora_vorbis"
        rc, log, took, man, started, left = run_tool(work, "hang", "--only", eight, "--call-limit", "1",
                                                     "--max-stuck", "3", "--jobs", "4")
        skipped = {s["name"]: s["reason"] for s in man.get("skipped", [])}
        expect("four at a time, stuck on every clip: the run fails in seconds",
               rc == 1 and took < 10 and "error: stopped after" in log,
               "exit %s, %.1f s\n%s" % (rc, took, log))
        expect("four at a time, stuck on every clip: each clip is skipped exactly once, the later ones not tried",
               len(man.get("skipped", [])) == 8 and sorted(skipped) == sorted(eight.split(","))
               and all(skipped[n].startswith("not tried") for n in eight.split(",")[4:]),
               json.dumps(man.get("skipped"), indent=1))
        expect("four at a time, stuck on every clip: nothing left running", not left, "still running %s" % left)

        # Exits 0 with part of the file while its child holds the pipe.
        rc, log, took, man, started, left = run_tool(work, "exits0", "--only", "mp4_h264_aac", "--call-limit", "1")
        skipped = {s["name"]: s["reason"] for s in man.get("skipped", [])}
        expect("exits 0 but its child holds the pipe: the clip is not made and the run fails",
               rc == 1 and "still running after 1 s (try 2 of 2)" in skipped.get("mp4_h264_aac", "")
               and not any(c["name"] == "mp4_h264_aac" for c in man.get("clips", []))
               and not os.path.exists(os.path.join(work, "clips-exits0", "mp4_h264_aac.mp4")),
               "exit %s\n%s\n%s" % (rc, log, json.dumps(man, indent=1)))
        expect("exits 0 but its child holds the pipe: nothing left running", not left,
               "still running %s" % left)

        # A child that escapes the kill and keeps the pipe open: one try.
        rc, log, took, man, started, left = run_tool(work, "escape", "--only", "mp4_h264_aac",
                                                     "--call-limit", "1", "--max-stuck", "1")
        mark = os.path.join(work, "mark-escape")
        escaped = None
        if os.path.exists(mark):
            with open(mark) as f:
                try:
                    escaped = int(f.read().strip())
                except ValueError:
                    pass
        # The case is real only if the child did leave the group: it outlived the kill.
        outlived = escaped is not None and alive(escaped)
        if escaped is not None:
            try:
                os.kill(escaped, 9)
            except OSError:
                pass
        expect("pipe held open by an escaped child: the child really left the process group "
               "(it outlived the kill)", outlived, "pid %s" % escaped)
        expect("pipe held open by an escaped child: the run fails within seconds, naming the clip",
               rc == 1 and took < 15 and "FFmpeg call for mp4_h264_aac still running after 1 s" in log
               and "Traceback" not in log, "exit %s, %.1f s\n%s" % (rc, took, log))

        # A clip written byte by byte is decoded whole once made: a click
        # fails it, though the file was written.
        rc, log, took, man, started, left = run_tool(work, "click", "--offered", "--only", "off_sds")
        skipped = {s["name"]: s["reason"] for s in man.get("skipped", [])}
        expect("a click in a written clip: the run fails, naming the clip and the channel's peak",
               rc == 1 and skipped.get("off_sds") == "decoded whole: FC peaks at 0.0 dB, not -8.7"
               and "error: could not make off_sds" in log
               and not os.path.exists(os.path.join(work, "clips-click", "off_sds.sds")),
               "exit %s\n%s\n%s" % (rc, log, json.dumps(man, indent=1)))
        rc, log, took, man, started, left = run_tool(work, "quiet", "--offered", "--only", "off_sds")
        expect("a written clip at the tone's level: made, and the run passes",
               rc == 0 and [c["name"] for c in man.get("clips", [])] == ["off_sds"] and not man.get("skipped"),
               "exit %s\n%s" % (rc, log))

        # A written clip whose measure needs a decoder this FFmpeg lacks
        # (QOA before FFmpeg 7.0): made, its peaks marked as not measured.
        # With the decoder, it is measured as any other (a click fails it).
        rc, log, took, man, started, left = run_tool(work, "noqoa", "--offered", "--only", "off_qoa")
        clips = man.get("clips", [])
        expect("a written QOA clip, no QOA decoder: made, peaks marked not measured, and the run passes",
               rc == 0 and [c["name"] for c in clips] == ["off_qoa"] and not man.get("skipped")
               and "no qoa decoder" in clips[0].get("file_peaks_unchecked", "")
               and "note: off_qoa: made, peaks not measured" in log,
               "exit %s\n%s\n%s" % (rc, log, json.dumps(man, indent=1)))
        rc, log, took, man, started, left = run_tool(work, "click", "--offered", "--only", "off_qoa")
        expect("a written QOA clip with the decoder: measured, so a click still fails it",
               rc == 1 and "off_qoa" in {s["name"] for s in man.get("skipped", [])},
               "exit %s\n%s" % (rc, log))

        check_inputs(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if FAILURES:
        print("%d check(s) failed" % len(FAILURES))
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
