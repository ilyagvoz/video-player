#!/usr/bin/env python3
"""Wine starts after build-and-test.sh keep its fonts (run by ctest).

Wine rebuilds its font list in the first program of each Wine session, and a
rebuild that sees the same fonts under other files than the session before
leaves a few fonts in it: in such a session the Windows build drew its text
with Noto Color Emoji and grew to many GB, or drew empty boxes, or crashed
(scripts/wine/fonts.sh). So every script that starts Wine after
build-and-test.sh (run.sh, stress.sh, check-upgrade.sh) goes through
fonts.sh's check_fonts before its first Wine start. This test:

  - reads each of those scripts: it sources fonts.sh and calls check_fonts
    before any line that starts wine or wineserver;
  - runs scripts/wine/run.sh with stand-ins for wine and wineserver on the
    PATH (small Python scripts that log each call), in a stand-in work
    folder. The stand-ins keep a registry and Wine sessions as Wine 9.0
    does: back-to-back calls share a session until a wineserver call ends
    it (Wine's server ends 3 s after its last program), and the first
    program of a session rebuilds the font list from the fonts in view (the
    work folder's, with FONTCONFIG_FILE; the machine's without), as
    update_external_font_keys does: it writes each font in view, then
    deletes every name that it found under another file and every bitmap
    font (Noto Color Emoji) that it found. A program started by run.sh must
    see the work folder's fonts, all of them, and no Noto Color Emoji:
      - from a settled list: so it does, after one read once a read has
        saved the settled list, and with no wait for a session that another
        program keeps up;
      - after 1, 2 or 3 plain starts (2 and 3 left a8f09b9's check with
        5 fonts, and the app with empty boxes or a crash), and while the
        session of a plain start is still up: so it does too;
      - a session that another program keeps up, with another list: exit 1
        after VP_WINE_SESSION_WAIT seconds, no program;
      - a list that never settles (Wine shown the machine's fonts whatever
        FONTCONFIG_FILE says): exit 1 after 5 reads, no program;
      - no left-out fonts on this machine; no fonts.conf (exit 1, no Wine
        call); no arguments (the installed app); a Mac (stand-in uname and
        id: no /run/user folder made).

Linux and macOS only (the stand-ins start by their #! line).
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
WINE_DIR = os.path.join(REPO, "scripts", "wine")
# Scripts that start Wine after build-and-test.sh, with its work folder.
AFTER_BUILD = ["run.sh", "stress.sh", "check-upgrade.sh"]
NOTO = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf"
INSTALLED_APP = "C:\\vp-test\\Video Player\\VideoPlayer.exe"

failures = []


def expect(cond, what):
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures.append(what)


# Wine 9.0's rebuild of its font list (dlls/win32u/font.c: load_registry_fonts,
# then update_external_font_keys), in the first program of a session. A name
# in the registry counts as found when the font in view by that name has the
# same file, or no font in view has that name (Wine loads it from the file
# the registry names), unless it is a bitmap font (Noto Color Emoji: never
# found). Every font in view that wasn't found is written, then every name
# that wasn't found is deleted, the ones just written among them.
MODEL = r'''
def rebuild(reg, view, bitmap):
    found = {n for n, p in reg.items() if n not in bitmap and view.get(n, p) == p}
    new = dict(reg)
    for n, p in view.items():
        if n not in found:
            new[n] = p
    for n in reg:
        if n not in found:
            new.pop(n, None)
    return new
'''
model = {}
exec(MODEL, model)
rebuild = model["rebuild"]

STAND_IN_WINE = r'''#!/usr/bin/env python3
import json, os, sys
''' + MODEL + r'''
state = os.environ["FONTS_TEST_STATE"]
args = sys.argv[1:]
reg_file = os.path.join(state, "registry.json")
reg = json.load(open(reg_file))
session = os.path.join(state, "session")
rebuilt = not os.path.exists(session)
if rebuilt:
    views = json.load(open(os.path.join(state, "views.json")))
    ours = os.environ.get("FONTCONFIG_FILE") == os.environ["FONTS_TEST_CONF"] \
        and not os.path.exists(os.path.join(state, "ignores-fontconfig"))
    reg = rebuild(reg, views["build" if ours else "machine"], set(views["bitmap"]))
    json.dump(reg, open(reg_file, "w"))
    open(session, "w").close()
with open(os.path.join(state, "calls.jsonl"), "a") as f:
    f.write(json.dumps({"tool": "wine", "args": args, "fc": os.environ.get("FONTCONFIG_FILE"),
                        "prefix": os.environ.get("WINEPREFIX"), "rebuilt": rebuilt, "fonts": reg}) + "\n")
if args[:2] == ["reg", "query"]:
    out = [args[2]] + ["    %s (TrueType)    REG_SZ    %s" % (n, f) for n, f in
                       [("Tahoma", "tahoma.ttf"), ("Wingdings", "wingding.ttf")]]
    out += ["    %s (TrueType)    REG_SZ    Z:%s" % (n, p.replace("/", "\\")) for n, p in reg.items()]
    sys.stdout.write("\r\n".join(out) + "\r\n")
'''

# -k0: is a session up (exit 0)? One whose last program has gone has ended
# by then (Wine's waits 3 s; this one doesn't keep the test waiting), unless
# "busy": a program keeps it up. -w waits for it to end; -k ends it.
STAND_IN_WINESERVER = r'''#!/usr/bin/env python3
import json, os, sys, time
state = os.environ["FONTS_TEST_STATE"]
args = sys.argv[1:]
with open(os.path.join(state, "calls.jsonl"), "a") as f:
    f.write(json.dumps({"tool": "wineserver", "args": args}) + "\n")
session, busy = os.path.join(state, "session"), os.path.join(state, "busy")
if args == ["-k0"]:
    if os.path.exists(session) and not os.path.exists(busy):
        os.remove(session)
    sys.exit(0 if os.path.exists(session) else 1)
if args == ["-w"] and os.path.exists(busy):
    time.sleep(30)
if args in (["-w"], ["-k"]) and os.path.exists(session) and (args == ["-k"] or not os.path.exists(busy)):
    os.remove(session)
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


FAKE_UID = "4242424"
NAMES = ["DejaVu Sans", "DejaVu Serif", "Liberation Mono", "Noto Sans", "Ubuntu"]


def views(work, colour=True):
    """The fonts in view: the work folder's links (and its Twemoji), or the machine's own files."""
    build = {n: f"{work}/fontconfig/system/{i}-font{i}.ttf" for i, n in enumerate(NAMES, 1)}
    build["Twemoji Mozilla"] = f"{work}/fontconfig/fonts/Twemoji.Mozilla.ttf"
    machine = {n: f"/usr/share/fonts/truetype/test/font{i}.ttf" for i, n in enumerate(NAMES, 1)}
    if colour:
        machine["Noto Color Emoji"] = NOTO
    return {"build": build, "machine": machine, "bitmap": ["Noto Color Emoji"]}


def after_plain_starts(v, n):
    """The registry after build-and-test.sh, then n plain `wine` starts, each in a session of its own."""
    reg = dict(v["build"])
    for _ in range(n):
        reg = rebuild(reg, v["machine"], set(v["bitmap"]))
    return reg


def run_case(tmp, label, plain=0, session=False, busy=False, saved_from=None, colour=True, conf=True,
             ignores_fontconfig=False, args=("prog.exe", "--x", "y z"), mac=False, env_add=None):
    case = os.path.join(tmp, label)
    work, state, bin_dir = (os.path.join(case, d) for d in ("work", "state", "bin"))
    fc = os.path.join(work, "fontconfig")
    for d in (os.path.join(work, "wineprefix"), os.path.join(fc, "fonts"), state, bin_dir):
        os.makedirs(d)
    open(os.path.join(work, "wineprefix", "system.reg"), "w").write("WINE REGISTRY Version 2\n")
    open(os.path.join(fc, "fonts", "Twemoji.Mozilla.ttf"), "w").close()
    fonts_conf = os.path.join(fc, "fonts.conf")
    if conf:
        open(fonts_conf, "w").write("<fontconfig/>\n")
    open(os.path.join(fc, "left-out.txt"), "w").write(NOTO + "\n" if colour else "")
    v = views(work, colour)
    json.dump(v, open(os.path.join(state, "views.json"), "w"))
    json.dump(after_plain_starts(v, plain), open(os.path.join(state, "registry.json"), "w"))
    for flag, on in (("session", session or busy), ("busy", busy), ("ignores-fontconfig", ignores_fontconfig)):
        if on:
            open(os.path.join(state, flag), "w").close()
    src = saved_from and os.path.join(tmp, saved_from, "work", "fontconfig", "wine-fonts.txt")
    if src and os.path.exists(src):   # the list that an earlier settled read saved, in another case's work folder
        text = open(src).read()
        open(os.path.join(fc, "wine-fonts.txt"), "w").write(
            text.replace(os.path.join(tmp, saved_from).replace("/", "\\"), case.replace("/", "\\")))
    tools = [("wine", STAND_IN_WINE), ("wineserver", STAND_IN_WINESERVER)]
    if mac:
        tools += [("uname", "#!/bin/sh\necho Darwin\n"), ("id", f"#!/bin/sh\necho {FAKE_UID}\n")]
    for tool, text in tools:
        p = os.path.join(bin_dir, tool)
        open(p, "w").write(text)
        os.chmod(p, 0o755)
    env = dict(os.environ, PATH=bin_dir + os.pathsep + os.environ.get("PATH", ""), VP_WINE_WORK=work,
               FONTS_TEST_STATE=state, FONTS_TEST_CONF=fonts_conf, **(env_add or {}))
    env.pop("FONTCONFIG_FILE", None)
    t0 = time.monotonic()
    p = subprocess.run(["bash", os.path.join(WINE_DIR, "run.sh"), *args], env=env, capture_output=True,
                       text=True, timeout=50)
    p.secs = time.monotonic() - t0
    log = os.path.join(state, "calls.jsonl")
    calls = [json.loads(l) for l in open(log)] if os.path.exists(log) else []
    return p, calls, v, fonts_conf


def kinds(calls):
    out = []
    for c in calls:
        if c["tool"] == "wineserver":
            out.append("wineserver " + " ".join(c["args"]))
        elif c["args"][:2] == ["reg", "query"]:
            out.append("reg")
        else:
            out.append("program")
    return out


def program_saw(calls, v):
    """What the program found in Wine's font list: 'all' of the work folder's fonts and nothing else, or what not."""
    prog = [c for c in calls if c["tool"] == "wine" and c["args"][:2] != ["reg", "query"]]
    if not prog:
        return "no program"
    fonts = prog[-1]["fonts"]
    if fonts == v["build"]:
        return "all"
    return f"{len(fonts)} fonts: " + ", ".join(sorted(fonts)) + (" (Noto Color Emoji)" if NOTO in fonts.values() else "")


def check_model():
    v = views("/w")
    two, three = after_plain_starts(v, 2), after_plain_starts(v, 3)
    old = rebuild(two, v["build"], set(v["bitmap"]))   # a8f09b9's reads, in one session
    expect(sorted(after_plain_starts(v, 1)) == ["Noto Color Emoji", "Twemoji Mozilla"]
           and "Noto Color Emoji" not in two and len(two) == len(v["build"]) and "Noto Color Emoji" in three
           and sorted(old) == ["Twemoji Mozilla"] and rebuild(old, v["build"], set(v["bitmap"])) == v["build"],
           "the stand-in Wine does as Wine 9.0 did here: a plain start after the work folder's fonts leaves "
           "Twemoji and Noto Color Emoji, the next fills the list, Noto comes and goes; the work folder's fonts "
           "after 2 plain starts leave Twemoji alone, and fill the list in the next session")


def check_run_sh(tmp):
    p, calls, v, conf = run_case(tmp, "settled")
    k = kinds(calls)
    wine_calls = [c for c in calls if c["tool"] == "wine"]
    saved = os.path.join(tmp, "settled", "work", "fontconfig", "wine-fonts.txt")
    expect(p.returncode == 0 and program_saw(calls, v) == "all" and k[0] == "reg" and k[-2:] == ["reg", "program"]
           and k.count("reg") == 2 and "wineserver -k0" in k and os.path.exists(saved)
           and "Twemoji.Mozilla.ttf" in open(saved).read() and not p.stderr.strip(),
           f"a settled list, the first time: two reads, a session apart, save it; the program sees all the "
           f"fonts ({k}, exit {p.returncode}, {program_saw(calls, v)})")
    expect(bool(wine_calls) and all(c["fc"] == conf for c in wine_calls),
           "every Wine start goes with the work folder's fonts.conf: "
           + ", ".join(sorted({str(c['fc']) for c in wine_calls})))
    expect(calls and calls[-1]["args"] == ["prog.exe", "--x", "y z"]
           and all(c["prefix"] and c["prefix"].endswith("/work/wineprefix") for c in wine_calls),
           "the program gets its arguments as given, in the work folder's prefix")

    p, calls, v, conf = run_case(tmp, "settled-saved", saved_from="settled")
    k = kinds(calls)
    expect(p.returncode == 0 and k == ["reg", "program"] and program_saw(calls, v) == "all" and not p.stderr.strip(),
           f"a settled list that a read saved: one read, then the program ({k})")

    p, calls, v, conf = run_case(tmp, "busy-settled", busy=True, saved_from="settled")
    k = kinds(calls)
    expect(p.returncode == 0 and k == ["reg", "program"] and program_saw(calls, v) == "all",
           f"another program keeps the session up, with the saved list: no wait, the program joins it ({k})")

    for n, label in ((1, "1 plain start"), (2, "2 plain starts"), (3, "3 plain starts")):
        for saved in (None, "settled"):
            case = f"plain{n}" + ("-saved" if saved else "")
            p, calls, v, conf = run_case(tmp, case, plain=n, saved_from=saved)
            k = kinds(calls)
            expect(p.returncode == 0 and program_saw(calls, v) == "all"
                   and all(c["rebuilt"] for c in calls if c["tool"] == "wine" and c is not calls[-1]),
                   f"after {label}{', with a saved list' if saved else ''}: each read in a session of its own, "
                   f"until it settles; the program sees all the fonts ({k}, exit {p.returncode}, "
                   f"{program_saw(calls, v)}: {p.stderr.strip()[-160:]!r})")

    for n in (2, 3):
        p, calls, v, conf = run_case(tmp, f"plain{n}-up", plain=n, session=True)
        k = kinds(calls)
        expect(p.returncode == 0 and program_saw(calls, v) == "all",
               f"right after {n} plain starts, their session still up: the program sees all the fonts "
               f"({k}, exit {p.returncode}, {program_saw(calls, v)})")

    p, calls, v, conf = run_case(tmp, "busy", plain=3, busy=True, saved_from="settled",
                                 env_add={"VP_WINE_SESSION_WAIT": "1"})
    k = kinds(calls)
    expect(p.returncode == 1 and "program" not in k and "keeps a session up" in p.stderr and p.secs < 20,
           f"another program keeps the session up, with another list: exit 1, no program, after the wait it was "
           f"given ({k[:3]}..., exit {p.returncode}, {p.secs:.1f} s: {p.stderr.strip()[-160:]!r})")

    p, calls, v, conf = run_case(tmp, "never-settles", plain=0, ignores_fontconfig=True)
    k = kinds(calls)
    expect(p.returncode == 1 and "program" not in k and k.count("reg") == 5 and "didn't settle" in p.stderr,
           f"a list that never settles (Wine shown the machine's fonts): exit 1 after 5 reads, no program "
           f"({k.count('reg')} reads, exit {p.returncode}: {p.stderr.strip()[-160:]!r})")

    p, calls, v, conf = run_case(tmp, "no-colour-fonts", plain=2, colour=False)
    expect(p.returncode == 0 and program_saw(calls, v) == "all" and all(c["fc"] == conf for c in calls if c["tool"] == "wine"),
           f"a machine with no colour font to leave out, after 2 plain starts: the program sees all the fonts "
           f"({kinds(calls)}, {program_saw(calls, v)})")

    p, calls, v, conf = run_case(tmp, "no-conf", plain=1, conf=False)
    expect(p.returncode == 1 and not calls and "build-and-test.sh first" in p.stderr,
           f"no fonts.conf: exit 1, no Wine start (exit {p.returncode}, {len(calls)} calls)")

    p, calls, v, conf = run_case(tmp, "mac", mac=True)
    expect(p.returncode == 0 and kinds(calls)[-1:] == ["program"]
           and not os.path.exists(f"/run/user/{FAKE_UID}") and not p.stderr.strip(),
           f"on a Mac: no /run/user folder made, the program runs (exit {p.returncode}, {kinds(calls)}, "
           f"{p.stderr.strip()[-100:]!r})")

    p, calls, v, conf = run_case(tmp, "no-args", args=())
    expect(p.returncode == 0 and calls and calls[-1]["args"] == [INSTALLED_APP],
           "no arguments: the installed app (" + (" ".join(calls[-1]["args"]) if calls else "nothing ran") + ")")


def main():
    if os.name == "nt" or not shutil.which("bash"):
        print("skipped: needs bash, and stand-ins that start by their #! line")
        return 0
    check_scripts()
    check_model()
    with tempfile.TemporaryDirectory() as tmp:
        check_run_sh(tmp)
    print(f"{len(failures)} failed" if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
