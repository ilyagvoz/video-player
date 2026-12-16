#!/usr/bin/env python3
"""Wine starts after build-and-test.sh keep its fonts (run by ctest).

A Wine start without build-and-test.sh's FONTCONFIG_FILE makes Wine rebuild
its font list with Noto Color Emoji in it, and in the first app starts after
that the Windows build drew its text with that font, which Wine 9.0 measures
as nonsense, and grew to many GB (scripts/wine/fonts.sh). So every script
that starts Wine after build-and-test.sh (run.sh, stress.sh, check-upgrade.sh)
goes through fonts.sh's check_fonts before its first Wine start. This test:

  - reads each of those scripts: it sources fonts.sh and calls check_fonts
    before any line that starts wine or wineserver;
  - runs scripts/wine/run.sh with stand-ins for wine and wineserver on the
    PATH (small Python scripts that log each call and keep a stand-in
    registry), in a stand-in work folder:
      - every time: two starts that read the registry (reg.exe) before the
        program, every Wine call with the work folder's fonts.conf;
      - the registry lists a font that build-and-test.sh left out: two
        starts of cmd more, a second read, then the program;
      - it lists none: the program after the reads, no cmd start;
      - it keeps listing one: no program start, exit 1, a message naming
        the font, after two cmd starts;
      - no left-out fonts on this machine: the reads, then the program;
      - no fonts.conf (build-and-test.sh never ran): exit 1, no Wine call;
      - no arguments: the installed app;
      - on a Mac (stand-in uname and id): no /run/user folder made, the
        program still runs.

Linux and macOS only (the stand-ins start by their #! line).
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
WINE_DIR = os.path.join(REPO, "scripts", "wine")
# Scripts that start Wine after build-and-test.sh, with its work folder.
AFTER_BUILD = ["run.sh", "stress.sh", "check-upgrade.sh"]
NOTO = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf"

failures = []


def expect(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


STAND_IN_WINE = r'''#!/usr/bin/env python3
import json, os, sys
state = os.environ["FONTS_TEST_STATE"]
args = sys.argv[1:]
with open(os.path.join(state, "calls.jsonl"), "a") as f:
    f.write(json.dumps({"tool": "wine", "args": args, "fc": os.environ.get("FONTCONFIG_FILE"),
                        "prefix": os.environ.get("WINEPREFIX")}) + "\n")
reg = os.path.join(state, "registry.txt")
if args[:2] == ["reg", "query"]:
    print(args[2])
    sys.stdout.write(open(reg).read())
elif args == ["cmd", "/c", "exit"]:
    # Wine rebuilds its font list with the fonts this start sees: the work
    # folder's fonts.conf leaves Noto Color Emoji out (unless told to stick).
    if os.environ.get("FONTCONFIG_FILE") == os.environ["FONTS_TEST_CONF"] \
            and not os.path.exists(os.path.join(state, "sticks")):
        lines = [l for l in open(reg) if "NotoColorEmoji" not in l]
        open(reg, "w").writelines(lines)
else:
    print("program ran")
'''

STAND_IN_WINESERVER = r'''#!/usr/bin/env python3
import json, os, sys
with open(os.path.join(os.environ["FONTS_TEST_STATE"], "calls.jsonl"), "a") as f:
    f.write(json.dumps({"tool": "wineserver", "args": sys.argv[1:]}) + "\n")
'''


def runs_wine(line):
    """A line of a script that starts wine or wineserver (not a comment)."""
    code = line.split("#", 1)[0] if not line.lstrip().startswith("#") else ""
    return re.search(r"(^|[\s;&|(`])(wine|wineserver)\s", code) is not None


def check_scripts():
    for name in AFTER_BUILD:
        path = os.path.join(WINE_DIR, name)
        lines = open(path, encoding="utf-8").read().splitlines() if os.path.exists(path) else []
        src = next((i for i, l in enumerate(lines) if re.match(r'\s*\.\s+"\$REPO/scripts/wine/fonts\.sh"\s*$', l)), None)
        call = next((i for i, l in enumerate(lines) if re.match(r"\s*check_fonts(\s|$)", l)), None)
        first = next((i for i, l in enumerate(lines) if runs_wine(l)), None)
        expect(src is not None and call is not None and src < call and (first is None or call < first),
               f"{name} sources fonts.sh and calls check_fonts before its first Wine start "
               f"(source line {src and src + 1}, check_fonts {call and call + 1}, first Wine line {first and first + 1})")


def reg_line(path):
    win = "Z:" + path.replace("/", "\\")
    return f"    {os.path.basename(path)}    REG_SZ    {win}\n"


FAKE_UID = "4242424"


def run_case(tmp, label, registry, left_out=(NOTO,), sticks=False, conf=True, args=("prog.exe", "--x", "y z"),
             mac=False):
    case = os.path.join(tmp, label)
    work, state, bin_dir = (os.path.join(case, d) for d in ("work", "state", "bin"))
    for d in (os.path.join(work, "wineprefix"), os.path.join(work, "fontconfig"), state, bin_dir):
        os.makedirs(d)
    open(os.path.join(work, "wineprefix", "system.reg"), "w").write("WINE REGISTRY Version 2\n")
    fonts_conf = os.path.join(work, "fontconfig", "fonts.conf")
    if conf:
        open(fonts_conf, "w").write("<fontconfig/>\n")
    open(os.path.join(work, "fontconfig", "left-out.txt"), "w").write("".join(f + "\n" for f in left_out))
    open(os.path.join(state, "registry.txt"), "w").writelines(reg_line(p) for p in registry)
    if sticks:
        open(os.path.join(state, "sticks"), "w").close()
    tools = [("wine", STAND_IN_WINE), ("wineserver", STAND_IN_WINESERVER)]
    if mac:
        tools += [("uname", "#!/bin/sh\necho Darwin\n"), ("id", f"#!/bin/sh\necho {FAKE_UID}\n")]
    for tool, text in tools:
        p = os.path.join(bin_dir, tool)
        open(p, "w").write(text)
        os.chmod(p, 0o755)
    env = dict(os.environ, PATH=bin_dir + os.pathsep + os.environ.get("PATH", ""), VP_WINE_WORK=work,
               FONTS_TEST_STATE=state, FONTS_TEST_CONF=fonts_conf)
    env.pop("FONTCONFIG_FILE", None)
    p = subprocess.run(["bash", os.path.join(WINE_DIR, "run.sh"), *args], env=env, capture_output=True,
                       text=True, timeout=60)
    log = os.path.join(state, "calls.jsonl")
    calls = [json.loads(l) for l in open(log)] if os.path.exists(log) else []
    return p, calls, fonts_conf


def kinds(calls):
    out = []
    for c in calls:
        if c["tool"] == "wineserver":
            out.append("wineserver " + " ".join(c["args"]))
        elif c["args"][:2] == ["reg", "query"]:
            out.append("reg")
        elif c["args"] == ["cmd", "/c", "exit"]:
            out.append("cmd")
        else:
            out.append("program")
    return out


def check_run_sh(tmp):
    other = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    twemoji = "/work/fontconfig/fonts/Twemoji.Mozilla.ttf"

    p, calls, conf = run_case(tmp, "listed", [other, NOTO, twemoji])
    k = kinds(calls)
    wine_calls = [c for c in calls if c["tool"] == "wine"]
    expect(p.returncode == 0 and k == ["reg", "reg", "cmd", "cmd", "reg", "reg", "program"]
           and "NotoColorEmoji.ttf" in p.stderr,
           f"a registry that lists Noto Color Emoji: Wine settles first, then the program ({k}, exit {p.returncode})")
    expect(bool(wine_calls) and all(c["fc"] == conf for c in wine_calls),
           "every Wine start goes with the work folder's fonts.conf: "
           + ", ".join(sorted({str(c['fc']) for c in wine_calls})))
    expect(calls and calls[-1]["args"] == ["prog.exe", "--x", "y z"]
           and all(c["prefix"] and c["prefix"].endswith("/work/wineprefix") for c in wine_calls),
           "the program gets its arguments as given, in the work folder's prefix")

    p, calls, conf = run_case(tmp, "clean", [other, twemoji])
    k = kinds(calls)
    expect(p.returncode == 0 and k == ["reg", "reg", "program"] and not p.stderr.strip(),
           f"a registry without it: two reads (the starts that settle a switch), then the program ({k})")

    p, calls, conf = run_case(tmp, "sticks", [other, NOTO], sticks=True)
    k = kinds(calls)
    expect(p.returncode == 1 and k == ["reg", "reg", "cmd", "cmd", "reg", "reg"]
           and "still lists NotoColorEmoji.ttf" in p.stderr,
           f"a font list that won't settle: two starts, then exit 1 naming the font, no program ({k}, "
           f"exit {p.returncode}: {p.stderr.strip()[-120:]!r})")

    p, calls, conf = run_case(tmp, "no-colour-fonts", [other], left_out=())
    k = kinds(calls)
    expect(p.returncode == 0 and k == ["reg", "reg", "program"] and all(c["fc"] == conf for c in calls),
           f"a machine with no colour font to leave out: the reads, then the program, with the fonts.conf ({k})")

    p, calls, conf = run_case(tmp, "no-conf", [other, NOTO], conf=False)
    expect(p.returncode == 1 and not calls and "build-and-test.sh first" in p.stderr,
           f"no fonts.conf: exit 1, no Wine start (exit {p.returncode}, {len(calls)} calls)")

    p, calls, conf = run_case(tmp, "mac", [other], mac=True)
    expect(p.returncode == 0 and kinds(calls)[-1:] == ["program"]
           and not os.path.exists(f"/run/user/{FAKE_UID}") and not p.stderr.strip(),
           f"on a Mac: no /run/user folder made, the program runs (exit {p.returncode}, {kinds(calls)}, "
           f"{p.stderr.strip()[-100:]!r})")

    p, calls, conf = run_case(tmp, "no-args", [other], args=())
    expect(p.returncode == 0 and calls and calls[-1]["args"] == ["C:\\vp-test\\Video Player\\VideoPlayer.exe"],
           "no arguments: the installed app (" + (" ".join(calls[-1]["args"]) if calls else "nothing ran") + ")")


def main():
    if os.name == "nt" or not shutil.which("bash"):
        print("skipped: needs bash, and stand-ins that start by their #! line")
        return 0
    check_scripts()
    with tempfile.TemporaryDirectory() as tmp:
        check_run_sh(tmp)
    print(f"{len(failures)} failed" if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
