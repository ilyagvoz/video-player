#!/usr/bin/env python3
"""The Windows check under Wine plays every offered type's sample (run by ctest).

scripts/wine/check-wine.py's play phase plays the format test's clips with
the installed app. The Linux format check also plays the sample of every
other file type the app offers (tests/formats/offered_clips.py, made by
generate_clips.py --offered); the Wine check now does too, in the same list,
each such line marked [offered], and a clips folder made without them is a
FAIL rather than a quiet pass on the main list alone. This test runs the
play phase with a stand-in for the app (play_one) on manifests as
generate_clips.py writes them, and checks:

  - with the offered samples: every main clip, control (the silent one too,
    which the check fails by its recorded sound's level; bar the still one
    and the two that freeze or go black halfway, whose picture this check
    doesn't follow, and the silent-late and silent-end ones, whose late
    sound it doesn't judge) and offered sample is played,
    once, in the manifest's order; each offered one, and only those, is marked; no FAIL;
    the counts line splits main and offered;
  - without them (a folder made without --offered): the main clips play, and
    one FAIL names the missing samples;
  - --no-offered: the offered samples are left out and not required;
  - --only: just the named clips, an offered one still marked, none required.
"""

import contextlib
import importlib.util
import io
import os
import sys
import tempfile
import types

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

failures = []


def expect(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def check_wine():
    # Pillow reads screenshots, which the stand-in play_one doesn't take.
    pil = types.ModuleType("PIL")
    pil.Image = pil.ImageStat = None
    sys.modules.setdefault("PIL", pil)
    return load("check_wine", os.path.join(REPO, "scripts", "wine", "check-wine.py"))


def entry(c, **more):
    e = {"name": c["name"], "file": c["file"], "kind": c.get("kind", "video"), "container": c["container"],
         "video_codec": c.get("vc", ""), "audio_codec": c.get("ac", ""), "duration": c.get("dur", 2.0)}
    if c.get("offered"):
        e["offered"] = True
    if c.get("expect") == "refused":
        e["expect"] = "refused"
    e.update(more)
    return e


def run_play(cw, manifest, tmp, only=None, no_offered=False):
    """The play phase with the app stood in for: returns (names played,
    logged results, printed text)."""
    import json
    clips_dir = os.path.join(tmp, "clips")
    os.makedirs(clips_dir, exist_ok=True)
    json.dump(manifest, open(os.path.join(clips_dir, "manifest.json"), "w"))
    played = []

    def play_one(a, exe, clip, clips_dir, outdir):
        played.append(clip["name"])
        r = {"name": clip["name"], "file": clip["file"], "container": clip.get("container"),
             "video": clip.get("video_codec"), "audio": clip.get("audio_codec"), "exit": 0, "seconds": 1.0,
             "picture": None, "picture_tries": 0, "vo": None, "ao": None, "problems": []}
        if clip.get("control"):
            r["problems"] = ["exit code 1"]   # a control fails, as it should
        if clip.get("expect") == "refused":
            r.update(refused=True, message=None)   # as refused_verdict marks it
        r["passed"] = True
        return r

    cw.play_one = play_one
    cw.results.clear()
    os.environ["WINEPREFIX"] = os.path.join(tmp, "prefix")
    a = types.SimpleNamespace(clips=clips_dir, out=os.path.join(tmp, "out"), only=only, no_offered=no_offered,
                              mpv_option=[])
    text = io.StringIO()
    with contextlib.redirect_stdout(text):
        cw.phase_play(a)
    return played, list(cw.results), text.getvalue()


def main():
    gen = load("generate_clips", os.path.join(REPO, "tests", "formats", "generate_clips.py"))
    offered = gen.offered_module().offered(gen)
    cw = check_wine()
    names = cw.offered_names()
    expect(names == [c["name"] for c in offered] and len(names) > 100,
           f"check-wine.py knows the {len(offered)} offered types' samples of offered_clips.py ({len(names)})")

    main_clips = [entry(c) for c in gen.CLIPS]
    controls = [entry(c, control=c["expect"]) for c in gen.CONTROLS]
    off = [entry(c) for c in offered]
    with tempfile.TemporaryDirectory(prefix="wine-offered-test-") as tmp:
        # As generate_clips.py --offered writes it: main list, then offered, then controls.
        full = {"clips": main_clips + off, "controls": controls, "skipped": []}
        # Not the controls whose picture only the Linux format check follows:
        # colour bars that never change, and a picture that freezes or goes
        # black halfway; nor the ones whose sound starts late, goes silent
        # late or stops before the end, which only that check judges.
        want = [c["name"] for c in main_clips + off + controls
                if c.get("control") not in ("still", "still_late", "lost_late", "silent_late",
                                                            "silent_end", "silent_start")]
        played, results, text = run_play(cw, full, tmp)
        expect(played == want, f"with the offered samples, all {len(want)} clips play once, in order ({len(played)})")
        expect(all(r["ok"] for r in results), "no FAIL when every offered sample is there: "
               + "; ".join(r["what"] for r in results if not r["ok"])[:300])
        marked = {r["what"].split()[1] for r in results if "[offered]" in r["what"]}
        expect(marked == set(names), f"every offered sample's line, and only those, is marked [offered] "
               f"({len(marked)} of {len(names)})")
        expect(any(r["what"].startswith("the clips include a sample of every other file type") and r["ok"]
                   for r in results), "the line that the offered samples are all there passes")
        n_main = sum(c.get("expect") != "refused" for c in main_clips)
        n_off = sum(c.get("expect") != "refused" for c in off)
        expect(f"{n_main} of {n_main} from the main list, {n_off} of {n_off} samples of other offered types" in text,
               "the counts line splits main and offered clips: "
               + next((ln.strip() for ln in text.splitlines() if "from the main list" in ln), "none"))

        # As generate_clips.py without --offered writes it.
        bare = {"clips": main_clips, "controls": controls, "skipped": []}
        played, results, text = run_play(cw, bare, tmp)
        expect(played == [n for n in want if n not in set(names)], "without them, the main clips still play")
        bad = [r for r in results if not r["ok"]]
        expect(len(bad) == 1 and f"0 of {len(names)}" in bad[0]["detail"] and names[0] in bad[0]["detail"]
               and "--offered" in bad[0]["detail"],
               "one FAIL names the missing offered samples and how to make them: "
               + (bad[0]["what"] + " -- " + bad[0]["detail"][:160] if bad else "none"))

        # A folder whose maker skipped an offered sample (it failed): missing too.
        part = {"clips": main_clips + off[1:], "controls": controls,
                "skipped": [{"name": names[0], "reason": "stand-in"}]}
        played, results, text = run_play(cw, part, tmp)
        bad = [r for r in results if not r["ok"]]
        expect(len(bad) == 1 and f"{len(names) - 1} of {len(names)}; missing: {names[0]} " in bad[0]["detail"] + " ",
               "an offered sample the clip maker skipped counts as missing: "
               + (bad[0]["detail"][:120] if bad else "no FAIL"))

        played, results, text = run_play(cw, full, tmp, no_offered=True)
        expect(not set(played) & set(names) and all(r["ok"] for r in results)
               and "left out (--no-offered)" in text,
               "--no-offered leaves the offered samples out, says so, and fails nothing")
        played, results, text = run_play(cw, bare, tmp, no_offered=True)
        expect(all(r["ok"] for r in results), "--no-offered doesn't need them in the folder")

        pick = f"{main_clips[0]['name']},{names[0]}"
        played, results, text = run_play(cw, full, tmp, only=pick)
        expect(played == pick.split(",") and all(r["ok"] for r in results)
               and sum("[offered]" in r["what"] for r in results) == 1,
               "--only plays just those, the offered one marked, and requires no other")
    print(f"{len(failures)} failed" if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
