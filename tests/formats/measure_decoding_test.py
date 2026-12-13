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
  make_clip and play replaced;
- the heavy clips (4K at 60 frames a second, 1080p at 120): each played
  once, at most 10 s, with its frame rate, its dropped frames out of its
  frames, the screen's refresh rate and the decoding path in the report,
  while the 24 fps rows and their summary stay as they were.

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
                   summary.startswith("NOT MEASURED: no clip could be made")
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

        calls = []

        def stand_in_play(played, decoder="videotoolbox", display_fps=None, dropped=None):
            def play(app, path, opts, seconds):
                calls.append((path, tuple(opts), seconds))
                return {
                    "decoder": "no" if opts else decoder,
                    "played": played(path, seconds) if callable(played) else played,
                    "dropped": dropped(path) if dropped else 0,
                    "decoder_dropped": 0, "display_fps": display_fps, "exit_code": 0,
                    "wall": 20.0, "cpu": 2.0 if not opts else 30.0,
                    "pixel_format": None, "problems": [], "app_said": []}
            return play

        def run_main(make, played, **kw):
            md.make_clip = make
            md.play = stand_in_play(played, **kw)
            del calls[:]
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
                summary = f.read()
            with open(os.path.join(out, "decoding.md"), encoding="utf-8") as f:
                run_main.report = f.read()
            return rc, summary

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

        # The heavy clips. Each played to its end (its own length), 3 frames
        # dropped of the 4K60 one and 650 of the 1080p120 one, on a 60 Hz screen.
        to_end = lambda path, seconds: float(seconds)
        drops = lambda path: 3 if "4k60" in path else 650 if "1080p120" in path else 0
        rc, summary = run_main(both, to_end, display_fps=60.0, dropped=drops)
        report = run_main.report
        heavy = [c for c in calls if "4k60" in c[0] or "1080p120" in c[0]]
        film = [c for c in calls if c not in heavy]
        expect("heavy clips: the run passes", rc == 0, "exit %s\n%s" % (rc, summary))
        expect("heavy clips: each played once, 10 s, with the app's settings",
               sorted(c[0] for c in heavy) == ["/clips/h264_1080p120", "/clips/hevc10_4k60"]
               and all(c[1:] == ((), 10) for c in heavy), repr(calls))
        expect("24 fps clips: still played twice each, 20 s, the second with hardware decoding off",
               len(film) == 4 and all(c[2] == 20 for c in film)
               and sorted(c[1] for c in film) == [(), (), ("hwdec=no",), ("hwdec=no",)], repr(calls))
        expect("summary: the 24 fps parts keep their form, first",
               summary.startswith("4K HEVC 10-bit: hardware (videotoolbox) 10% CPU, 0 dropped "
                                  "(software 150%, 0 dropped); 4K AV1: hardware (videotoolbox)"), summary)
        expect("summary: the 4K60 clip's drops out of its 600 frames",
               "4K 60 fps HEVC 10-bit: hardware (videotoolbox) 10% CPU, 3 of 600 frames dropped;" in summary,
               summary)
        expect("summary: the 1080p120 clip's drops out of its 1200 frames, beside the 60 Hz screen",
               summary.rstrip().endswith("1080p 120 fps H.264: hardware (videotoolbox) 10% CPU, "
                                         "650 of 1200 frames dropped on a 60 Hz screen"), summary)
        expect("summary: one line", summary.count("\n") == 1, summary)
        rows = [ln for ln in report.splitlines() if ln.startswith("| 4K") or ln.startswith("| 1080p")]
        expect("report: a row per run (2 + 2 + 1 + 1)", len(rows) == 6, report)
        expect("report: each row names its frame rate and length",
               any(ln.startswith("| 4K HEVC 10-bit | 3840x2160 | 24 | 20 s | app settings") for ln in rows)
               and any(ln.startswith("| 4K 60 fps HEVC 10-bit | 3840x2160 | 60 | 10 s | app settings")
                       for ln in rows)
               and any(ln.startswith("| 1080p 120 fps H.264 | 1920x1080 | 120 | 10 s | app settings")
                       for ln in rows), report)
        expect("report: drops out of the clip's frames",
               "| 3 of 600 (0.5%) |" in report and "| 650 of 1200 (54.2%) |" in report
               and "| 0 of 480 (0.0%) |" in report, report)
        expect("report: the screen's refresh rate, and the 120 fps clip's frames no player can show",
               "Screen refresh: 60 Hz, as the player saw it." in report
               and "about 720 of its 1200 frames can't be shown in any player" not in report
               and "1080p 120 fps H.264 (app settings): 120 frames a second on a 60 Hz screen, "
                   "so about 600 of its 1200 frames can't be shown in any player" in report
               and "4K 60 fps HEVC 10-bit (app settings): 60 frames" not in report, report)
        expect("report: decoding path, hardware straight to drawing, and software with it off",
               "| hardware (videotoolbox) | hardware, straight to drawing |" in report
               and "| software | software |" in report, report)

        # Windows with AMD or Intel graphics: d3d11va-copy copies each picture back.
        rc, summary = run_main(both, to_end, decoder="d3d11va-copy")
        report = run_main.report
        expect("copy-back decoding: named as such in the report",
               "| hardware (d3d11va-copy) | hardware, each picture copied back to memory |" in report, report)
        expect("screen refresh not known: said so, and no line on frames no player can show",
               "Screen refresh: not known" in report and "can't be shown in any player" not in report
               and "on a 60 Hz screen" not in summary, report + summary)
        expect("decoder not known: path not known",
               md.decoding_path(None) == "not known" and md.decoding_path("no") == "software"
               and md.decoding_path("hardware (vaapi-copy)").endswith("copied back to memory")
               and md.decoding_path("nvdec") == "hardware, straight to drawing", "")

        # A heavy clip the app stopped early fails the run; the others still pass.
        stops = lambda path, seconds: 4.0 if "1080p120" in path else float(seconds)
        rc, summary = run_main(both, stops)
        expect("a heavy clip the app stopped early: the run fails and names it",
               rc == 1 and "1080p 120 fps H.264: the app could not play it to the end" in summary
               and "4K 60 fps HEVC 10-bit: hardware" in summary, "exit %s\n%s" % (rc, summary))

        # --seconds below 10 makes the heavy clips that short too.
        md.make_clip, md.play = both, stand_in_play(to_end)
        del calls[:]
        old_argv, old_out = sys.argv, sys.stdout
        sys.argv = ["measure_decoding.py", "--app", "x", "--work", os.path.join(work, "clips"),
                    "--out", os.path.join(work, "short-out"), "--seconds", "4", "--only", "hevc10_4k60"]
        sys.stdout = open(os.devnull, "w")
        try:
            rc = md.main()
        finally:
            sys.stdout.close()
            sys.argv, sys.stdout = old_argv, old_out
        expect("--seconds 4 --only hevc10_4k60: that clip alone, 4 s",
               rc == 0 and calls == [("/clips/hevc10_4k60", (), 4)], repr(calls))

        # Clip file names: the 24 fps ones keep theirs (an earlier run's clips are reused).
        names = [os.path.basename(md.clip_path(c, "w", md.clip_seconds(c, 20))) for c in md.CLIPS]
        expect("clip file names: 24 fps ones unchanged, heavy ones of their own",
               names == ["hevc10_4k_20s.mp4", "av1_4k_20s.mkv", "hevc10_4k60_10s.mp4",
                         "h264_1080p120_10s.mp4"], repr(names))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
