#!/usr/bin/env python3
"""Tests the pins of Video Player's own Windows libmpv on any machine (run by ctest).

packaging/windows/build-libmpv.sh builds the engine on Linux, in about ten
minutes, so CI never runs it. These cases run its pin reading alone
(--print-pins, which builds nothing and needs no build tools):

1. On this checkout, every pin resolves: the versions read from the Mac's
   script (packaging/macos/build-libmpv.sh), the commit of each version's
   release tag, the SHA-256s, the compiler from the Wine check's script, the
   patches' id and the package's name.
2. When the Mac's script moves a version (here FFmpeg, in a copy of the
   files involved), the Windows script stops, naming the version and
   TAG_COMMIT, instead of building another FFmpeg than the Mac's.
3. The own engine's pin in scripts/ci/get-libmpv-windows.ps1 ($OwnAsset,
   $OwnUrl, $OwnSha256) is all empty or all set (a file name of the script's
   kind, an https address, 64 hex digits), and reads with the same patterns
   that scripts/wine/build-and-test.sh uses.
4. What --print-pins runs uses nothing that bash 3.2 lacks (associative
   arrays, mapfile, ${x,,}, namerefs, |&, ;;&, &>>): this test is in the
   Mac's test list, and the Mac's bash is 3.2, so there case 1 fails on any
   of them ("declare: -A: invalid option"). Linux's bash has them all, so
   case 1 alone passes here.
5. --print-pins runs with only the tools a stock Mac has on the PATH (no
   nproc, sha256sum, timeout or other GNU tools), and prints the same.

Usage: windows_engine_pins_test.py            (exit 0 when every case holds)
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPT = os.path.join(REPO, "packaging", "windows", "build-libmpv.sh")
BASH = shutil.which("bash") or "/bin/bash"
FAILURES = []


def check(ok, what, detail=""):
    print(("ok   " if ok else "FAIL ") + what + (f": {detail}" if detail and not ok else ""))
    if not ok:
        FAILURES.append(what)


def pins(script):
    r = subprocess.run([BASH, script, "--print-pins"], capture_output=True, text=True, timeout=60)
    values = dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line)
    return r.returncode, values, r.stderr


# 1. This checkout.
rc, v, err = pins(SCRIPT)
check(rc == 0, "--print-pins succeeds on this checkout", err.strip())
for name in ("FFMPEG_COMMIT", "MPV_COMMIT", "LIBPLACEBO_COMMIT", "DAV1D_COMMIT", "LIBOPENMPT_COMMIT",
             "FREETYPE_COMMIT", "ANGLE_COMMIT"):
    check(re.fullmatch(r"[0-9a-f]{40}", v.get(name, "")) is not None, f"{name} is a whole commit id", v.get(name))
for name in ("FRIBIDI_SHA256", "HARFBUZZ_SHA256", "LIBASS_SHA256", "ZLIB_SHA256", "LLVM_MINGW_SHA256"):
    check(re.fullmatch(r"[0-9a-f]{64}", v.get(name, "")) is not None, f"{name} is a SHA-256", v.get(name))
mac = open(os.path.join(REPO, "packaging", "macos", "build-libmpv.sh")).read()
for name in ("FFMPEG_VER", "MPV_COMMIT", "LIBPLACEBO_COMMIT", "DAV1D_VER", "LIBOPENMPT_VER", "FREETYPE_VER",
             "FRIBIDI_SHA256", "HARFBUZZ_SHA256", "LIBASS_SHA256"):
    m = re.search(rf"^{name}=(\S+)", mac, re.M)
    check(m is not None and v.get(name) == m.group(1), f"{name} is the Mac's", f"{v.get(name)} vs {m and m.group(1)}")
check(v.get("NAME", "").startswith("libmpv-windows-x64-mpv-"), "the package name", v.get("NAME"))

# 2. A Mac version that the Windows script has no commit for.
with tempfile.TemporaryDirectory() as tmp:
    for rel in ("packaging/windows/build-libmpv.sh", "packaging/macos/build-libmpv.sh",
                "scripts/wine/build-and-test.sh"):
        os.makedirs(os.path.dirname(os.path.join(tmp, rel)), exist_ok=True)
        shutil.copy(os.path.join(REPO, rel), os.path.join(tmp, rel))
    shutil.copytree(os.path.join(REPO, "packaging", "ffmpeg-patches"), os.path.join(tmp, "packaging", "ffmpeg-patches"))
    macp = os.path.join(tmp, "packaging", "macos", "build-libmpv.sh")
    text = open(macp).read()
    open(macp, "w").write(re.sub(r"^FFMPEG_VER=\S+", "FFMPEG_VER=99.9", text, count=1, flags=re.M))
    rc, v2, err = pins(os.path.join(tmp, "packaging", "windows", "build-libmpv.sh"))
    check(rc != 0 and "99.9" in err and "TAG_COMMIT" in err,
          "a Mac FFmpeg version without a pinned commit stops the Windows script", f"exit {rc}: {err.strip()}")

# 3. The getter's own-engine pin.
ps1 = open(os.path.join(REPO, "scripts", "ci", "get-libmpv-windows.ps1")).read()
own = {}
for name in ("OwnAsset", "OwnUrl", "OwnSha256"):
    # The pattern build-and-test.sh reads it with: ^$Name *= *'...'
    m = re.search(rf"^\${name} *= *'(.*)'", ps1, re.M)
    check(m is not None, f"${name} is in get-libmpv-windows.ps1 as build-and-test.sh reads it")
    own[name] = m.group(1) if m else ""
wine = open(os.path.join(REPO, "scripts", "wine", "build-and-test.sh")).read()
for name in ("OwnAsset", "OwnUrl", "OwnSha256"):
    check(f"^\\${name} *= *" in wine, f"build-and-test.sh reads ${name}")
if any(own.values()):
    check(re.fullmatch(r"libmpv-windows-x64-.+\.7z", own["OwnAsset"]) is not None, "$OwnAsset names a package")
    check(own["OwnUrl"].startswith("https://") and own["OwnUrl"].endswith("/" + own["OwnAsset"]),
          "$OwnUrl is the package's https address", own["OwnUrl"])
    check(re.fullmatch(r"[0-9a-f]{64}", own["OwnSha256"]) is not None, "$OwnSha256 is a SHA-256")
else:
    check(True, "the own engine isn't published yet: its three pin lines are empty together")

# 4. bash 3.2: the script up to where --print-pins exits, comments left out.
text = open(SCRIPT).read()
end = text.find("if [[ $PRINT_PINS == 1 ]]")
check(end > 0, "the script has its --print-pins exit")
code = "\n".join(re.sub(r"(^|\s)#.*", "", line) for line in text[:end].splitlines())
BASH4 = [
    (r"\b(declare|local|typeset)\s+-[a-zA-Z]*A", "associative array (declare -A)"),
    (r"\b(mapfile|readarray)\b", "mapfile"),
    (r"\$\{[^}]*(,,?|\^\^?)\}", "case change (${x,,})"),
    (r"\b(declare|local|typeset)\s+-[a-zA-Z]*n\b", "nameref (declare -n)"),
    (r"\|&", "|&"),
    (r";;&", ";;&"),
    (r"&>>", "&>>"),
]
for pattern, what in BASH4:
    m = re.search(pattern, code)
    check(m is None, f"what --print-pins runs has no {what}: the Mac's bash 3.2 lacks it",
          m and f"line {code[:m.start()].count(chr(10)) + 1}: {m.group(0)}")

# 5. Only tools a stock Mac has: --print-pins with nothing else on the PATH.
# Linux has GNU tools that macOS lacks (nproc, sha256sum, timeout, ...), so
# case 1 can pass here and fail on the Mac.
MAC_TOOLS = ("awk basename cat chmod cmp cp cut date diff dirname echo env expr false find grep head ln ls "
             "mkdir mktemp mv od printf pwd readlink rm sed seq shasum sleep sort stat tail tar tee test touch "
             "tr true uname uniq wc which xargs").split()
with tempfile.TemporaryDirectory() as tmp:
    for tool in MAC_TOOLS:
        found = shutil.which(tool)
        if found:
            os.symlink(found, os.path.join(tmp, tool))
    os.symlink(BASH, os.path.join(tmp, "bash"))
    r = subprocess.run([BASH, SCRIPT, "--print-pins"], capture_output=True, text=True, timeout=60,
                       env=dict(os.environ, PATH=tmp))
    v5 = dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line)
    check(r.returncode == 0 and "not found" not in r.stderr and v5 == v,
          "--print-pins needs only tools a stock Mac has, and prints the same",
          f"exit {r.returncode}: {r.stderr.strip()}")

print("PASS" if not FAILURES else f"FAILED: {len(FAILURES)}")
sys.exit(1 if FAILURES else 0)
