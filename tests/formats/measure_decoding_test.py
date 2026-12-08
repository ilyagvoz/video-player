#!/usr/bin/env python3
"""Tests the verdict of tests/formats/measure_decoding.py (run by ctest).

The 4K check of the owner's local runs (scripts/local/build-macos.sh,
build-windows.ps1) shows measure_decoding.py's summary line beside PASS or
FAIL. A run that could make no clip measured nothing, so it must not pass;
a run that measured one clip, while FFmpeg couldn't make the other, passes
and names the one not measured. The app and FFmpeg are stood in, so this
runs on any machine without either:

- FFmpeg that fails, and FFmpeg that isn't there: the script itself, as the
  local runs start it;
- one clip made and played, one not made: the script's main() with its
  make_clip and play replaced.

Usage: measure_decoding_test.py     (exit 0 when every case holds)
"""

import importlib.util
import os
import shutil
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "measure_decoding.py")

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     | " + detail.replace("\n", "\n     | "))


def run_tool(work, *extra):
    out = os.path.join(work, "out")
    p = subprocess.run([sys.executable, "-I", TOOL, "--app", os.path.join(work, "no-app"),
                        "--work", os.path.join(work, "clips"), "--out", out, "--seconds", "2", *extra],
                       capture_output=True, text=True, timeout=60)
    summary = ""
    if os.path.exists(os.path.join(out, "summary.txt")):
        with open(os.path.join(out, "summary.txt"), encoding="utf-8") as f:
            summary = f.read()
    return p.returncode, summary, p.stdout + p.stderr


def main():
    work = tempfile.mkdtemp(prefix="vp-measure-")
    try:
        # FFmpeg that runs but can make nothing (a build without libx265).
        bad = os.path.join(work, "ffmpeg-without-encoders")
        with open(bad, "w") as f:
            f.write("#!/bin/sh\necho \"Unknown encoder 'libx265'\" >&2\nexit 1\n")
        os.chmod(bad, os.stat(bad).st_mode | stat.S_IXUSR)
        if os.name != "nt":
            rc, summary, log = run_tool(work, "--ffmpeg", bad)
            expect("no clip made: the run fails (exit code 1)", rc == 1, "exit %s\n%s" % (rc, log))
            expect("no clip made: the summary says NOT MEASURED, with FFmpeg's reason",
                   summary.startswith("NOT MEASURED: no 4K clip could be made")
                   and "Unknown encoder 'libx265'" in summary and "4K AV1" in summary, summary)
            expect("no clip made: the summary never reads as a pass",
                   "PASS" not in summary and "passed" not in summary.lower(), summary)

        rc, summary, log = run_tool(work, "--ffmpeg", os.path.join(work, "no-such-ffmpeg"))
        expect("no FFmpeg there: the run fails (exit code 1), without a traceback",
               rc == 1 and "Traceback" not in log, "exit %s\n%s" % (rc, log))
        expect("no FFmpeg there: the summary says NOT MEASURED and names it",
               summary.startswith("NOT MEASURED") and "no-such-ffmpeg" in summary, summary)

        rc, summary, log = run_tool(work, "--ffmpeg", bad, "--only", "nothing")
        expect("no clip chosen: the run fails, NOT MEASURED",
               rc == 1 and summary.startswith("NOT MEASURED"), "exit %s\n%s" % (rc, summary))

        # One clip measured, the other not made: main() with stand-ins.
        spec = importlib.util.spec_from_file_location("measure_decoding", TOOL)
        md = importlib.util.module_from_spec(spec)
        sys.path.insert(0, HERE)
        spec.loader.exec_module(md)

        def run_main(make, played):
            md.make_clip = make
            md.play = lambda app, path, opts, seconds: {
                "decoder": None if opts else "videotoolbox", "played": played, "dropped": 0,
                "decoder_dropped": 0, "exit_code": 0, "wall": 20.0, "cpu": 2.0 if not opts else 30.0,
                "pixel_format": None, "problems": [], "app_said": []}
            out = os.path.join(work, "main-out")
            shutil.rmtree(out, ignore_errors=True)
            old_argv, old_out = sys.argv, sys.stdout
            sys.argv = ["measure_decoding.py", "--app", "x", "--work", os.path.join(work, "clips"),
                        "--out", out, "--seconds", "20"]
            sys.stdout = open(os.devnull, "w")
            try:
                rc = md.main()
            finally:
                sys.stdout.close()
                sys.argv, sys.stdout = old_argv, old_out
            with open(os.path.join(out, "summary.txt"), encoding="utf-8") as f:
                return rc, f.read()

        hevc_only = lambda ff, clip, w, s: (("/clips/x.mp4", None) if clip["name"] == "hevc10"
                                            else (None, "Unknown encoder 'libsvtav1'"))
        rc, summary = run_main(hevc_only, 20.0)
        expect("HEVC measured, AV1 not made: the run passes", rc == 0, "exit %s\n%s" % (rc, summary))
        expect("HEVC measured, AV1 not made: both named, AV1 as not measured",
               summary.startswith("4K HEVC 10-bit: hardware (videotoolbox) 10% CPU")
               and "4K AV1: not measured" in summary and "NOT MEASURED" not in summary, summary)

        both = lambda ff, clip, w, s: ("/clips/%s" % clip["name"], None)
        rc, summary = run_main(both, 20.0)
        expect("both measured: the run passes, nothing named as not measured",
               rc == 0 and "not measured" not in summary.lower() and "4K AV1: hardware" in summary,
               "exit %s\n%s" % (rc, summary))

        rc, summary = run_main(both, 5.0)
        expect("a clip the app stopped early: the run fails",
               rc == 1 and "could not play it to the end" in summary, "exit %s\n%s" % (rc, summary))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
