#!/usr/bin/env python3
"""Tests two guards of scripts/local/build-macos.sh on any machine (run by ctest).

The script itself only runs on a Mac. These cases run its own code under
bash with stand-ins for the Mac's tools (sysctl, arch, uname, sw_vers, brew,
curl, shasum, tar) that log every call, so they show what it would do there:

1. The Rosetta restart, at the top of the script: a shell that Rosetta
   translates (sysctl.proc_translated prints 1) starts the script again once
   as Apple Silicon code, with every option intact; it never loops, stops
   with a plain message when it can't restart, and never fires on an Intel
   Mac (0, or no such sysctl on old macOS) or in a plain x86_64 shell there.
   The real script runs from its first line; the uname stand-in says
   "Linux", so it stops at its "This script is for macOS" check, right
   after the restart and the option parsing.

2. The FFmpeg that the format test builds on an Intel Mac or macOS 13-14
   (build_clip_ffmpeg, through clip_ffmpeg): the source is downloaded and
   checked by SHA-256 before any Homebrew install, so a failed or wrong
   download stops at once, with a plain message, installing nothing. Only
   the script's CLIP_FFMPEG_* lines and these functions are run.

Usage: build_macos_guards_test.py            (exit 0 when every case holds)
"""

import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SCRIPT = os.path.join(REPO, "scripts", "local", "build-macos.sh")
BASH = shutil.which("bash") or "/bin/bash"

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("     | " + detail.rstrip("\n").replace("\n", "\n     | "))


def write_tool(folder, name, body):
    p = os.path.join(folder, name)
    with open(p, "w") as f:
        f.write("#!/bin/bash\n" + body)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except FileNotFoundError:
        return ""


# --- 1. the Rosetta restart --------------------------------------------------------------

# FAKE_TRANSLATED: what sysctl.proc_translated prints (1 under Rosetta, 0 on
# Intel or native Apple Silicon); FAKE_NO_OID=1: old macOS without it.
SYSCTL = r'''
if [[ $1 == -n && $2 == sysctl.proc_translated ]]; then
    if [[ ${FAKE_NO_OID:-} == 1 ]]; then echo "sysctl: unknown oid 'sysctl.proc_translated'" >&2; exit 1; fi
    echo "${FAKE_TRANSLATED:-0}"; exit 0
fi
exit 1
'''
# arch -arm64 CMD...: logs every argument (one per line, in <>), then runs CMD
# as Apple Silicon code (sysctl then prints FAKE_AFTER_ARCH, default 0), or
# fails like a Mac that can't (FAKE_ARM64_FAILS=1). Stops a loop at 20 calls.
ARCH = r'''
echo "arch call" >> "$GUARD_LOG"
for a in "$@"; do echo "  <$a>" >> "$GUARD_LOG"; done
n=$(grep -c '^arch call' "$GUARD_LOG")
if (( n > 20 )); then echo "LOOP: arch called $n times" >&2; exit 99; fi
[[ $1 == -arm64 ]] || exit 1
if [[ ${FAKE_ARM64_FAILS:-} == 1 ]]; then echo "arch: posix_spawnp: /usr/bin/true: Bad CPU type in executable" >&2; exit 1; fi
shift
FAKE_TRANSLATED=${FAKE_AFTER_ARCH:-0} exec "$@"
'''
# uname -s says Linux, so the script stops at its "for macOS" check; that
# call marks that the script got past the restart and its options.
UNAME = r'''
if [[ $1 == -s ]]; then echo "body reached (translated=${FAKE_TRANSLATED:-0})" >> "$GUARD_LOG"; echo Linux; exit 0; fi
if [[ $1 == -m ]]; then [[ ${FAKE_TRANSLATED:-0} == 1 || ${FAKE_INTEL:-} == 1 ]] && echo x86_64 || echo arm64; exit 0; fi
exit 0
'''

RESTART_MSG = "starting again as Apple Silicon code"
STOP_MSG = "couldn't start this script again as Apple Silicon code"
BODY_MSG = "This script is for macOS"


def rosetta(tmp, name, args, env_extra):
    work = tempfile.mkdtemp(prefix="rosetta-", dir=tmp)
    bin_dir = os.path.join(work, "bin")
    os.mkdir(bin_dir)
    write_tool(bin_dir, "sysctl", SYSCTL)
    write_tool(bin_dir, "arch", ARCH)
    write_tool(bin_dir, "uname", UNAME)
    log = os.path.join(work, "calls.log")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("FAKE_", "VP_"))}
    env.update(PATH=bin_dir + os.pathsep + env.get("PATH", "/usr/bin:/bin"), GUARD_LOG=log)
    env.update(env_extra)
    r = subprocess.run([BASH, SCRIPT] + list(args), cwd=work, env=env, capture_output=True,
                       text=True, timeout=30)
    calls = read(log)
    out = r.stdout + r.stderr
    detail = "exit %d\n%s--- calls\n%s" % (r.returncode, out, calls)
    return r.returncode, out, calls, detail


def arch_calls(calls):
    """The argument lists of each arch call, in order."""
    lists = []
    for line in calls.splitlines():
        if line == "arch call":
            lists.append([])
        elif line.startswith("  <") and line.endswith(">") and lists:
            lists[-1].append(line[3:-1])
    return lists


def test_rosetta(tmp):
    opts = ["--branch", "a b", "--skip-formats"]

    # Rosetta on Apple Silicon: restarts once, natively, every option intact.
    rc, out, calls, d = rosetta(tmp, "restart", opts, {"FAKE_TRANSLATED": "1"})
    a = arch_calls(calls)
    expect("Rosetta: restarts once as Apple Silicon code",
           out.count(RESTART_MSG) == 1 and len(a) == 2 and a[0] == ["-arm64", "/usr/bin/true"]
           and a[1][:3] == ["-arm64", "/bin/bash", SCRIPT], d)
    expect("Rosetta: the restart keeps every option, spaces too",
           len(a) == 2 and a[1][3:] == opts, d)
    expect("Rosetta: the restarted script runs on, natively, with its options parsed",
           calls.count("body reached") == 1 and "body reached (translated=0)" in calls
           and BODY_MSG in out and STOP_MSG not in out and rc == 2, d)

    # An empty option and no options at all (set -u, ${1+"$@"}).
    odd = ["", "--skip-formats", "x  y"]
    rc, out, calls, d = rosetta(tmp, "odd", odd, {"FAKE_TRANSLATED": "1"})
    a = arch_calls(calls)
    expect("Rosetta: an empty option is kept too", len(a) == 2 and a[1][3:] == odd, d)
    expect("Rosetta: the restarted script sees the empty option",
           "unknown argument: " in out and "unbound variable" not in out and out.count(RESTART_MSG) == 1, d)
    rc, out, calls, d = rosetta(tmp, "noargs", [], {"FAKE_TRANSLATED": "1"})
    a = arch_calls(calls)
    expect("Rosetta: no options at all restarts once, set -u holds",
           len(a) == 2 and a[1] == ["-arm64", "/bin/bash", SCRIPT] and calls.count("body reached") == 1
           and "unbound variable" not in out and rc == 2, d)

    # Still translated after the restart: stops with the message, no loop.
    rc, out, calls, d = rosetta(tmp, "still", opts, {"FAKE_TRANSLATED": "1", "FAKE_AFTER_ARCH": "1"})
    a = arch_calls(calls)
    expect("Rosetta: a restart that is still translated stops, no loop",
           len(a) == 2 and out.count(RESTART_MSG) == 1 and STOP_MSG in out and rc == 2
           and "body reached" not in calls and "LOOP" not in out, d)

    # arch -arm64 can't run here: the plain message, no restart attempt.
    rc, out, calls, d = rosetta(tmp, "noarch", opts, {"FAKE_TRANSLATED": "1", "FAKE_ARM64_FAILS": "1"})
    a = arch_calls(calls)
    expect("Rosetta: arch -arm64 failing stops with the message, no restart",
           len(a) == 1 and a[0] == ["-arm64", "/usr/bin/true"] and RESTART_MSG not in out
           and STOP_MSG in out and "arch -arm64 /bin/bash scripts/local/build-macos.sh" in out
           and rc == 2 and "body reached" not in calls, d)

    # Never on an Intel Mac, a native shell, or old macOS without the sysctl.
    for name, env in (("Intel Mac (sysctl prints 0)", {"FAKE_TRANSLATED": "0", "FAKE_INTEL": "1"}),
                      ("Intel Mac, old macOS (no such sysctl)", {"FAKE_NO_OID": "1", "FAKE_INTEL": "1"}),
                      ("plain x86_64 shell on an Intel Mac", {"FAKE_INTEL": "1", "FAKE_TRANSLATED": "0"}),
                      ("native Apple Silicon shell", {"FAKE_TRANSLATED": "0"})):
        rc, out, calls, d = rosetta(tmp, "native", opts, env)
        expect("no restart: " + name,
               arch_calls(calls) == [] and RESTART_MSG not in out and STOP_MSG not in out
               and calls.count("body reached") == 1 and BODY_MSG in out and rc == 2, d)


# --- 2. FFmpeg for the format test: checksum before any Homebrew install ----------------

BREW = r'''
echo "brew $*" >> "$GUARD_LOG"
case "$1" in
    --prefix) if [[ -n ${2:-} ]]; then exit 1; fi; echo "$FAKE_PREFIX"; exit 0 ;;
    list) exit 1 ;;            # nothing installed yet
    shellenv) exit 0 ;;
    install) exit 0 ;;
esac
exit 0
'''
# curl ... -o FILE URL: writes FAKE_BODY to FILE, or fails like a 404.
CURL = r'''
echo "curl $*" >> "$GUARD_LOG"
if [[ ${FAKE_CURL_FAIL:-} == 1 ]]; then echo "curl: (22) The requested URL returned error: 404" >&2; exit 22; fi
while [[ $# -gt 0 ]]; do
    if [[ $1 == -o ]]; then printf '%s' "$FAKE_BODY" > "$2"; fi
    shift
done
exit 0
'''
# shasum -a 256 [-b|-t|--] FILE...: the SHA-256 lines that shasum prints,
# by this test's own Python (GUARD_PYTHON), so it needs no sha256sum: a
# stock Mac has none before macOS 15. Any other call is named on stderr, so
# a case that it breaks says why.
SHASUM = r'''
algo="" files=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        -a) algo="${2:-}"; shift 2; continue ;;
        -a256) algo=256 ;;
        -b|-t|--binary|--text) ;;
        --) shift; files+=("$@"); break ;;
        -*) echo "shasum stand-in: unexpected option $1" >&2; exit 2 ;;
        *) files+=("$1") ;;
    esac
    shift
done
if [[ $algo != 256 || ${#files[@]} -eq 0 ]]; then
    echo "shasum stand-in: expected shasum -a 256 FILE" >&2; exit 2
fi
exec "$GUARD_PYTHON" -I -c '
import hashlib, sys
for p in sys.argv[1:]:
    with open(p, "rb") as f:
        print(hashlib.sha256(f.read()).hexdigest() + "  " + p)
' "${files[@]}"
'''
TAR = r'''
echo "tar $*" >> "$GUARD_LOG"; exit 1   # the build itself is not part of the test
'''
SW_VERS = r'''
[[ $1 == -productVersion ]] && echo "$FAKE_MACOS"
'''
# The venv's python, asked by has_clip_encoders: no FFmpeg anywhere has them all.
PYTHON = r'''
echo "missing encoders: libvorbis libtheora libspeex"; exit 1
'''


def script_parts():
    """The script's CLIP_FFMPEG_* lines and the functions that find or build
    the format test's FFmpeg, as a file to source."""
    with open(SCRIPT, encoding="utf-8") as f:
        text = f.read()
    parts = [m.group(0) for m in re.finditer(r"(?m)^CLIP_FFMPEG_[A-Z0-9_]+=.*$", text)]
    for fn in ("has_clip_encoders", "ffmpeg_full_ready_made", "build_clip_ffmpeg", "clip_ffmpeg"):
        m = re.search(r"(?ms)^%s\(\) \{.*?^\}$" % fn, text)          # a multi-line function
        if not m or m.group(0).count("\n") == 0:
            m = re.search(r"(?m)^%s\(\) \{.*\}$" % fn, text)          # or a one-line one
        if not m:
            return None, "no %s() in %s" % (fn, SCRIPT)
        parts.append(m.group(0))
    return "\n".join(parts) + "\n", ""


RIGHT = "the ffmpeg source"
RIGHT_SHA = hashlib.sha256(RIGHT.encode()).hexdigest()


def clip_ffmpeg(tmp, env_extra, cached=None):
    work = tempfile.mkdtemp(prefix="ffmpeg-", dir=tmp)
    bin_dir = os.path.join(work, "bin")
    os.mkdir(bin_dir)
    for name, body in (("brew", BREW), ("curl", CURL), ("shasum", SHASUM), ("tar", TAR),
                       ("sw_vers", SW_VERS), ("uname", UNAME)):
        write_tool(bin_dir, name, body)
    deps = os.path.join(work, "deps")
    venv_bin = os.path.join(deps, "venv", "bin")
    state = os.path.join(deps, ".local-build")
    os.makedirs(venv_bin)
    os.makedirs(state)
    write_tool(venv_bin, "python", PYTHON)
    with open(os.path.join(state, "brew"), "w") as f:
        f.write(os.path.join(bin_dir, "brew") + "\n")
    src = os.path.join(deps, "ffmpeg-clips-src")
    if cached is not None:
        os.makedirs(src)
        with open(os.path.join(src, "ffmpeg-9.1.tar.xz"), "w") as f:
            f.write(cached)
    parts, why = script_parts()
    if parts is None:
        return 1, why, "", why, src
    lib = os.path.join(work, "parts.sh")
    with open(lib, "w") as f:
        f.write(parts)
    # The test's own pin, so that the right file is one it can make (the
    # real pin is for ffmpeg.org's 9.1 tarball); sets the tarball's name too.
    driver = ('set -uo pipefail\nDEPS="$1"; STATE="$DEPS/.local-build"; VENV="$DEPS/venv"\n'
              'source "$2"\n'
              '[[ -n ${PIN:-} ]] && CLIP_FFMPEG_SHA256=$PIN\n'
              'echo "pin: $CLIP_FFMPEG_SHA256"\n'
              'clip_ffmpeg "$3"; echo "clip_ffmpeg returned $?"\n')
    env = {k: v for k, v in os.environ.items() if not k.startswith(("FAKE_", "VP_"))}
    log = os.path.join(work, "calls.log")
    env.update(PATH=bin_dir + os.pathsep + env.get("PATH", "/usr/bin:/bin"), GUARD_LOG=log,
               GUARD_PYTHON=sys.executable, FAKE_PREFIX="/fakeprefix", PIN=RIGHT_SHA)
    env.update(env_extra)
    r = subprocess.run([BASH, "-c", driver, "driver", deps, lib, os.path.join(work, "generate_clips.py")],
                       cwd=work, env=env, capture_output=True, text=True, timeout=30)
    calls = read(log)
    out = r.stdout + r.stderr
    return r.returncode, out, calls, "%s--- calls\n%s" % (out, calls), src


def first(calls, prefix):
    """The index of the first logged call that starts with prefix, else None."""
    for i, line in enumerate(calls.splitlines()):
        if line.startswith(prefix):
            return i
    return None


def plain(out):
    """One error from the download step and one from clip_ffmpeg, nothing
    from a step that should not have run after it (a missing file, mv...)."""
    errors = [l for l in out.splitlines() if l.startswith("error:")]
    return (len(errors) == 2 and "No such file" not in out and "cannot stat" not in out
            and not ("could not download" in out and "is not the file" in out))


def test_checksum_first(tmp):
    parts, why = script_parts()
    expect("build-macos.sh has the format test's FFmpeg functions", parts is not None, why)
    if parts is None:
        return
    intel13 = {"FAKE_INTEL": "1", "FAKE_MACOS": "13.6"}

    # The download fails: a plain message, nothing installed, no .part left.
    rc, out, calls, d, src = clip_ffmpeg(tmp, dict(intel13, FAKE_CURL_FAIL="1"))
    expect("FFmpeg: a failed download installs nothing",
           first(calls, "curl ") is not None and first(calls, "brew install") is None
           and first(calls, "brew list") is None and first(calls, "tar ") is None, d)
    expect("FFmpeg: a failed download says so plainly, and leaves no part file",
           "error: could not download https://ffmpeg.org/releases/ffmpeg-" in out
           and "nothing was built" in out and "clip_ffmpeg returned 1" in out and plain(out)
           and not os.path.exists(os.path.join(src, "ffmpeg-9.1.tar.xz.part")), d)

    # A wrong file: stops before any install, names both hashes, keeps nothing.
    wrong = "a cut-off download"
    wrong_sha = hashlib.sha256(wrong.encode()).hexdigest()
    rc, out, calls, d, src = clip_ffmpeg(tmp, dict(intel13, FAKE_BODY=wrong))
    expect("FFmpeg: a wrong download installs nothing",
           first(calls, "curl ") is not None and first(calls, "brew install") is None
           and first(calls, "brew list") is None and first(calls, "tar ") is None, d)
    expect("FFmpeg: a wrong download says so plainly, with its hash and the pin",
           "is not the file this script expects, so nothing was built" in out
           and wrong_sha in out and RIGHT_SHA in out and "clip_ffmpeg returned 1" in out
           and plain(out), d)
    expect("FFmpeg: a wrong download is not kept",
           os.listdir(src) == [] if os.path.isdir(src) else False, d)

    # The right file: downloaded and checked first, then the Homebrew libraries.
    rc, out, calls, d, src = clip_ffmpeg(tmp, dict(intel13, FAKE_BODY=RIGHT))
    c, li, ins, t = first(calls, "curl "), first(calls, "brew list"), first(calls, "brew install"), first(calls, "tar ")
    expect("FFmpeg: the right file is downloaded before any Homebrew install, then built",
           None not in (c, li, ins, t) and c < li < ins < t, d)
    expect("FFmpeg: the right file is kept for the next run",
           read(os.path.join(src, "ffmpeg-9.1.tar.xz")) == RIGHT, d)

    # A kept file: the right one isn't downloaded again; a stale one is, first.
    rc, out, calls, d, src = clip_ffmpeg(tmp, dict(intel13, FAKE_BODY=RIGHT), cached=RIGHT)
    expect("FFmpeg: a kept right file is not downloaded again",
           first(calls, "curl ") is None and first(calls, "brew install") is not None, d)
    rc, out, calls, d, src = clip_ffmpeg(tmp, dict(intel13, FAKE_BODY=wrong), cached="stale")
    expect("FFmpeg: a kept stale file is downloaded again, and a wrong one still installs nothing",
           first(calls, "curl ") is not None and first(calls, "brew install") is None
           and "is not the file this script expects" in out, d)

    # Which Macs build it: Intel, or macOS 13-14; Apple Silicon on 15+ installs ffmpeg-full.
    for name, env, builds in (("Intel Mac, macOS 15", {"FAKE_INTEL": "1", "FAKE_MACOS": "15.1"}, True),
                              ("Apple Silicon, macOS 14", {"FAKE_MACOS": "14.7"}, True),
                              ("Apple Silicon, macOS 15", {"FAKE_MACOS": "15.1"}, False)):
        rc, out, calls, d, src = clip_ffmpeg(tmp, dict(env, FAKE_CURL_FAIL="1"))
        if builds:
            ok = first(calls, "curl ") is not None and first(calls, "brew install") is None
        else:
            ok = first(calls, "curl ") is None and "brew install ffmpeg-full" in calls
        expect("FFmpeg: %s %s" % (name, "builds it, checksum first" if builds else "installs ffmpeg-full"), ok, d)


def main():
    if not os.path.exists(BASH):
        print("SKIP: no bash")
        return 0
    tmp = tempfile.mkdtemp(prefix="build-macos-guards-")
    try:
        test_rosetta(tmp)
        test_checksum_first(tmp)
    finally:
        shutil.rmtree(tmp)
    rc = subprocess.call([BASH, "-n", SCRIPT])
    expect("bash -n build-macos.sh", rc == 0)
    if FAILURES:
        print("\n%d case(s) failed: %s" % (len(FAILURES), ", ".join(FAILURES)))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
