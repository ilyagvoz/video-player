#!/usr/bin/env python3
"""Every FAIL line of the local build summaries says why (run by ctest).

The owner pastes the summary of scripts/local/build-macos.sh (their Mac) or
scripts/local/build-windows.ps1 (their PC) back as it is, and isn't around
to answer questions. So under each FAIL line the summary carries "why:"
lines: the one to three lines of the failed step's own output that say why,
chosen by the rules in scripts/local/failure-causes.txt, which both scripts
read. This test fails if a FAIL line loses them.

1. The rules file: plain ASCII; each rule's kind is known; each pattern is
   one that POSIX awk and .NET read alike (no \\d \\s \\w, {n}, lookaround,
   lazy quantifier or backreference) and that Python compiles.

2. The Mac script's own code, run under bash: its record, run_logged, step,
   step_cause (the awk program) and its whole summary section are cut out of
   build-macos.sh and run with steps that fail in known ways (the rehearsal
   runs' add-ons, busy disk image and window-test crash; ctest, with a
   failed test's Actual and Expected values; a CMake error whose message is
   under its heading; five failed compiles, two on one shared header; a step
   that prints nothing; colour codes and the home folder; a very long line; a
   line the result already shows; a program left running; the PC's marker
   where it left out the middle of a long step, right after a CMake heading,
   a list and a FAIL! line whose Actual/Expected lines it cut off, and
   between more errors than fit). The summary file
   must have "why:" lines under every FAIL line, none elsewhere, and the
   lines that say why. Run again with BASH_COMPAT=3.2 (bash's own 3.2 rules,
   the Mac's bash), with mkfifo failing (the plain-pipe way), and with each
   other awk found here (mawk, gawk --posix, busybox), since macOS's awk is
   neither GNU awk nor mawk. bash 3.2 itself and macOS's awk are not run.

3. The PC script, by reading (no PowerShell here): a failed Step keeps its
   message and its programs' lines as the step's cause (a long step's first
   5000 and last 15000 lines, with a marker between them when it left lines
   out, the very line the Mac runs above read); Get-StepCause has the awk
   program's joins and order, and its handling of that marker; every FAIL that the script sets outside Step sets a cause
   beside it; both summaries (screen and file) print the why: lines under
   each line; it reads the same rules file. Whether Get-StepCause chooses as
   the awk program does is not run. Its line cut (Limit-CauseLine) runs here,
   statement by statement in a twin that knows each of its lines, on text as
   .NET holds it (UTF-16 units): a cut never leaves half an emoji, or of
   any other letter outside the BMP, as the Mac's never splits a UTF-8
   letter. Windows PowerShell itself is not run.

Usage: failure_causes_test.py            (exit 0 when every case holds)
"""

import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
MAC = os.path.join(REPO, "scripts", "local", "build-macos.sh")
PC = os.path.join(REPO, "scripts", "local", "build-windows.ps1")
RULES = os.path.join(REPO, "scripts", "local", "failure-causes.txt")
BASH = shutil.which("bash") or "/bin/bash"
# The line that build-windows.ps1's Step puts where it left out the middle of
# a long step's output (here for 25002 lines left out). No join or list may
# reach across it: else a CMake heading or a list whose first line falls just
# before the cut takes an unrelated line from the end of the output.
CUT_MARKER = "[... 25002 lines left out here: the log has them ...]"

FAILURES = []


def expect(name, ok, detail=""):
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        if detail:
            print("     | " + detail.rstrip("\n").replace("\n", "\n     | "))


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


# --- 1. the rules file ---------------------------------------------------------------

def test_rules():
    data = open(RULES, "rb").read()
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError as e:
        expect("rules: plain ASCII", False, str(e))
        return
    expect("rules: plain ASCII", True)
    bad, kinds = [], set()
    for n, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        m = re.match(r"^(\S+)[ \t]+(.+)$", line)
        if not m:
            bad.append("%d: not '<kind> <pattern>': %s" % (n, line))
            continue
        kind, pat = m.groups()
        kinds.add(kind)
        if kind not in ("skip", "list", "item", "1", "2", "2+", "3"):
            bad.append("%d: unknown kind %s" % (n, kind))
        if pat != pat.rstrip():
            bad.append("%d: the pattern ends in a space" % n)
        if re.search(r"\\[dswDSWbB]|\{|\(\?|[*+?]\?|\\[1-9]", pat):
            bad.append("%d: a pattern awk and .NET don't read alike: %s" % (n, pat))
        if kind == "3" and pat != pat.lower():
            bad.append("%d: a kind-3 pattern is matched against the line in lower case: %s" % (n, pat))
        try:
            re.compile(pat)
        except re.error as e:
            bad.append("%d: %s (%s)" % (n, pat, e))
    expect("rules: each line a known kind and a portable pattern", not bad, "\n".join(bad))
    expect("rules: every kind is used", kinds == {"skip", "list", "item", "1", "2", "2+", "3"}, str(sorted(kinds)))


# --- 2. the Mac script's own code, under bash ---------------------------------------------

def mac_parts():
    """The pieces of build-macos.sh that keep a step's output and print the
    summary, as text to source; or (None, why)."""
    text = read(MAC)
    out = []

    def grab(rx, what):
        m = re.search(rx, text, re.M | re.S)
        if not m:
            raise LookupError("no %s in %s" % (what, MAC))
        out.append(m.group(0))

    try:
        grab(r"^STEPS=\(\)$.*?^STARTED_ALL=\$SECONDS$", "STEPS=() ... STARTED_ALL block")
        for fn in ("record", "set_last"):
            grab(r"^%s\(\) \{[^\n]*\}$" % fn, fn + "()")
        for fn in ("run_logged", "step", "step_cause"):
            grab(r"^%s\(\) \{\n.*?^\}$" % fn, fn + "()")
        grab(r"^CAUSE_RULES=[^\n]*$", "CAUSE_RULES=")
        grab(r"^CAUSE_AWK='\n.*?^\}'$", "CAUSE_AWK='...'")
        # The summary's functions (defined before the steps run, so that a
        # run that stops early still gets its summary), then the script's end.
        m = re.search(r"^# --- summary -+\n.*?^# --- end of summary -+\n", text, re.M | re.S)
        end = re.search(r"^# --- the end -+\n.*\Z", text, re.M | re.S)
        if not m or not end:
            raise LookupError("no summary section, or no end section, in " + MAC)
        summary = m.group(0) + end.group(0)
    except LookupError as e:
        return None, None, str(e)
    for name in ("OUTPUTS=()", "CODES=()"):
        if name not in out[0]:
            return None, None, "the STEPS block has no %s" % name
    return "\n\n".join(out) + "\n", summary, ""


# The rehearsal runs whose cause the last 60 log lines missed, as their steps printed it.
ADDONS = r'''
addons_fn() {
    echo 'Rosetta is installed: the app is played again as Intel code.'
    echo "FAIL: the app loaded $HOME/Library/Input Methods/Squirrel.app/Contents/MacOS/Squirrel, outside the app and the system"
    echo 'FAIL: the app loaded /Library/Video/Professional Video Workflow Plug-Ins/AppleProResRAW.bundle/Contents/MacOS/AppleProResRAW, outside the app and the system'
    echo 'FAIL: the app loaded /Library/CoreMediaIO/Plug-Ins/DAL/VirtualCam.plugin/Contents/MacOS/VirtualCam, outside the app and the system'
    echo "FAIL: the app loaded $HOME/Library/Audio/Plug-Ins/Components/Reverb.component/Contents/MacOS/Reverb, outside the app and the system"
    echo 'error: the app is not self-contained: 4 problem(s) above. On another Mac (or after brew upgrade) it would not start, or would load other copies.' >&2
    exit 1
}
busy_fn() {
    printf 'ProductName:\t\tmacOS\nProductVersion:\t\t15.5\n'
    printf '/dev/disk4          \tGUID_partition_scheme          \t\n'
    echo 'drwxr-xr-x 3 root root 4096 Dec  8 04:34 Video Player.app'
    echo 'hdiutil: couldn'"'"'t unmount "disk4" - Resource busy' >&2
    false
    echo 'never printed'
}
crash_fn() {
    echo 'Windows open, play short clips and resize themselves for about half a minute.'
    echo '********* Start testing of TestWindowSize *********'
    echo 'warning: unable to read the symbols of libqcocoa.dylib'
    echo 'QFATAL'
    echo 'scripts/local/build-macos.sh: line 473: 16778 Segmentation fault      VP_REQUIRE_PIXELS=1 QTEST_FUNCTION_TIMEOUT=60000 "$bin"'
    echo 'error: tst_window_size exited with code 139'
    echo "== crash report: $HOME/Library/Logs/DiagnosticReports/tst_window_size-2026-12-08-043000.ips"
    echo '(If macOS asks for your password to let lldb attach, type it: developer'
    echo ' mode is off on this Mac. Or press Cancel: then only the backtrace is missing.)'
    return 1
}
'''
OTHERS = r'''
ok_fn() { echo 'all fine'; }
ctest_fn() {
    echo '3/12 Test  #3: tst_seek .........................***Failed    2.31 sec'
    echo 'FAIL!  : TestSeek::seekWhilePaused() Compared values are not the same'
    echo '   Actual   (player.position()): 12'
    echo '   Expected (5)                : 5'
    echo '   Loc: [/Users/x/video-player/tests/tst_seek.cpp(212)]'
    echo 'Totals: 20 passed, 1 failed, 0 skipped, 0 blacklisted, 2345ms'
    echo '92% tests passed, 2 tests failed out of 12'
    echo 'The following tests FAILED:'
    printf '\t  3 - tst_seek (Failed)\n\t  6 - tst_launch (SEGFAULT)\n'
    echo 'Errors while running CTest'
    return 8
}
ctestv_fn() {
    echo '3: ********* Start testing of TestWindowSize *********'
    echo '3: FAIL!  : TestWindowSize::fitGivesABarFreeWindow() Compared values are not the same'
    echo '3:    Actual   (area.height()): 708'
    echo '3:    Expected (720)          : 720'
    echo '3:    Loc: [/Users/x/video-player/tests/tst_window_size.cpp(904)]'
    echo '3: Totals: 5 passed, 1 failed, 0 skipped, 0 blacklisted, 31000ms'
    return 8
}
longtest_fn() {
    echo "FAIL!  : TestWindowSize::fitKeepsTheWholePicture(4K portrait on a small screen) $(printf 'y%.0s' $(seq 1 150))"
    echo '   Actual   (shown.height()): 1012'
    echo '   Expected (screen.height()): 1080'
    return 1
}
orphan_fn() { echo '   Actual   (a): 1'; echo 'step done'; return 5; }
silent_fn() { return 3; }
noise_fn() { echo 'step one'; echo 'step   two done'; echo 'step three'; return 4; }
colour_fn() { printf '\033[31merror:   colour   %s/private/file\033[0m\n' "$HOME"; return 1; }
long_fn() { echo "error: $(printf 'x%.0s' $(seq 1 300))"; return 1; }
letters_fn() { echo "error: $(printf '漢%.0s' $(seq 1 100))"; return 1; }
fourk_fn() {
    echo '4K HEVC 10-bit, 20 s:'
    echo '  skipped: stand-in ffmpeg: can'"'"'t encode here'
    echo '4K AV1, 20 s:'
    echo '  skipped: stand-in ffmpeg: can'"'"'t encode here'
    echo 'NOT MEASURED: no 4K clip could be made, so the app played nothing (stand-in)'
    return 1
}
linger_fn() {
    ( sleep 41; echo late ) &
    echo $! > "$STATE/linger.pid"
    echo 'error: left a program running'
    return 1
}
cmake_fn() {
    echo '-- The CXX compiler identification is AppleClang 16.0.0'
    echo 'CMake Error at CMakeLists.txt:24 (find_package):' >&2
    echo '  Could not find a package configuration file provided by "Qt6" with any' >&2
    echo '  of the following names:' >&2
    echo '' >&2
    echo '    Qt6Config.cmake' >&2
    echo '-- Configuring incomplete, errors occurred!'
    return 1
}
compile_fn() {
    # Two files fail on one shared header (the same error line twice, kept
    # once), three more on their own lines: four errors, one per line.
    local f
    echo '[1/80] Building CXX object src/CMakeFiles/vp.dir/main.cpp.o'
    for f in a b c d e; do
        echo "FAILED: src/CMakeFiles/vp.dir/ui/$f.cpp.o"
        echo "/usr/bin/clang++ -O2 -c $HOME/video-player/src/ui/$f.cpp -o src/CMakeFiles/vp.dir/ui/$f.cpp.o"
        case $f in
            a|b) echo "In file included from $HOME/video-player/src/ui/$f.cpp:3:"
                 echo "$HOME/video-player/src/ui/Shared.h:12:5: error: unknown type name 'QWidgte'" ;;
            *) echo "$HOME/video-player/src/ui/$f.cpp:40:9: error: use of undeclared identifier 'm_$f'" ;;
        esac
    done
    echo 'ninja: build stopped: subcommand failed.'
    return 1
}
block_fn() { echo 'error: the build broke'; return 2; }
'''
# Steps whose output has the PC's cut marker in it (the Mac never cuts, but
# reads the marker as the PC does).
CUTS = r'''
cut_heading_fn() {
    echo '-- Detecting CXX compile features'
    echo 'CMake Error at CMakeLists.txt:24 (find_package):'
    echo '%(cut)s'
    echo '  [12/80] Building CXX object src/CMakeFiles/vp.dir/main.cpp.obj'
    echo 'ninja: build stopped: subcommand failed.'
    return 1
}
cut_list_fn() {
    echo 'The following tests FAILED:'
    echo '%(cut)s'
    printf '\t  9 - copied from a test log (Passed)\n'
    echo 'error: tests failed'
    return 8
}
cut_item_fn() {
    echo 'FAIL!  : TestSeek::seekNearTheEnd() Compared values are not the same'
    echo '%(cut)s'
    echo '   Actual   (copied.position()): 99'
    echo '   Expected (7)                : 7'
    return 8
}
cut_count_fn() {
    echo 'error: first'; echo 'error: second'
    echo '%(cut)s'
    echo 'error: third'; echo 'error: fourth'
    return 1
}
'''.replace("%(cut)s", CUT_MARKER)
RUN = r'''
step "Good step" ok_fn
step "Smoke test (add-ons)" addons_fn check
step "Smoke test (busy disk image)" busy_fn check
step "Window-size test on the desktop" crash_fn check
step "Tests (ctest)" ctest_fn check
step "Window-size test (ctest -V)" ctestv_fn check
step "Long test failure" longtest_fn check
step "Values with no FAIL! line" orphan_fn check
step "Prints nothing" silent_fn check
step "Prints no reason" noise_fn check
step "Colour and home" colour_fn check
step "Very long line" long_fn check
step "Line of letters" letters_fn check
step "4K decoding: decoder and processor use" fourk_fn check
set_last "${RESULTS[${#RESULTS[@]} - 1]}: NOT MEASURED: no 4K clip could be made, so the app played nothing (stand-in) (details: dist/decoding-4k/decoding.md)"
if [[ -z ${SKIP_LINGER:-} ]]; then
    t0=$SECONDS
    step "Leaves a program running" linger_fn check
    echo "linger took $((SECONDS - t0)) s" > "$STATE/linger.txt"
    kill "$(cat "$STATE/linger.pid")" 2>/dev/null
fi
step "Configure (CMake)" cmake_fn check
step "Compile" compile_fn check
step "Cut after a CMake heading" cut_heading_fn check
step "Cut after a list's head" cut_list_fn check
step "Cut after a FAIL! line" cut_item_fn check
step "Cut between errors" cut_count_fn check
step "Build" block_fn
step "After the build" ok_fn
'''

STAND_INS = {
    "sw_vers": 'echo 15.5\n',
    "sysctl": '[[ $2 == machdep.cpu.brand_string ]] && echo "Apple M2"; exit 0\n',
    "uname": '[[ $1 == -m ]] && echo arm64 || echo Darwin\n',
}


def write_tool(folder, name, body):
    p = os.path.join(folder, name)
    with open(p, "w") as f:
        f.write("#!/bin/bash\n" + body)
    os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def run_mac(tmp, label, parts, summary, env_extra=None, awk=None, no_fifo=False, linger=False):
    work = tempfile.mkdtemp(prefix="mac-", dir=tmp)
    bin_dir = os.path.join(work, "bin")
    home = os.path.join(work, "home")
    for d in (bin_dir, home, os.path.join(work, "state"), os.path.join(work, "dist")):
        os.makedirs(d)
    for name, body in STAND_INS.items():
        write_tool(bin_dir, name, body)
    if awk:
        write_tool(bin_dir, "awk", 'exec %s "$@"\n' % awk)
    if no_fifo:
        write_tool(bin_dir, "mkfifo", 'echo "mkfifo: not here" >&2; exit 1\n')
    head = "\n".join([
        "set -uo pipefail",
        "ROOT=%s" % sh_quote(REPO),
        "SRC=\"$ROOT\"",
        "BRANCH=''",
        "STATE=%s" % sh_quote(os.path.join(work, "state")),
        "DIST=%s" % sh_quote(os.path.join(work, "dist")),
        "LOG=\"$DIST/local-build-log.txt\"",
        "C_CYAN='' C_GREEN='' C_RED='' C_YELLOW='' C_OFF=''",
    ]) + "\n"
    script = os.path.join(work, "harness.sh")
    with open(script, "w", encoding="utf-8") as f:
        f.write(head + parts + ADDONS + OTHERS + CUTS + RUN + summary)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("VP_", "BASH_COMPAT", "SKIP_LINGER"))}
    env.update(PATH=bin_dir + os.pathsep + env.get("PATH", "/usr/bin:/bin"), HOME=home, LC_ALL="C")
    if not linger:
        env["SKIP_LINGER"] = "1"
    env.update(env_extra or {})
    t0 = time.time()
    r = subprocess.run([BASH, script], cwd=work, env=env, capture_output=True, text=True, errors="replace", timeout=50)
    took = time.time() - t0
    summary_file = os.path.join(work, "dist", "local-build-summary.txt")
    text = read(summary_file) if os.path.exists(summary_file) else ""
    lt = os.path.join(work, "state", "linger.txt")
    linger_txt = read(lt) if linger and os.path.exists(lt) else ""
    detail = "exit %d after %.1f s\n--- summary\n%s--- output\n%s%s" % (r.returncode, took, text, r.stdout, r.stderr)
    return r, text, linger_txt, detail


def sh_quote(s):
    return "'" + s.replace("'", "'\"'\"'") + "'"


def summary_blocks(text):
    """[(step line, status, [why lines])] of a summary file."""
    blocks = []
    for line in text.splitlines():
        if line.startswith("    why: "):
            if blocks:
                blocks[-1][2].append(line[len("    why: "):])
            else:
                blocks.append(("(before any step)", "?", [line]))
            continue
        m = re.match(r"^(.+?)\s{2,}(PASS|FAIL|NOT RUN|SKIPPED|SLOW)\b", line)
        if m:
            blocks.append((m.group(1).strip(), m.group(2), []))
    return blocks


def check_mac(label, r, text, detail, linger_txt=None):
    blocks = summary_blocks(text)
    by = {name: (status, why) for name, status, why in blocks}
    expect("%s: the summary was written" % label, r.returncode == 1 and text.startswith("Video Player local build: FAIL"),
           detail)
    if not blocks:
        return
    lost = [n for n, st, why in blocks if st == "FAIL" and not why]
    stray = [n for n, st, why in blocks if st != "FAIL" and why]
    expect("%s: every FAIL line has why: lines" % label, not lost, "no why: under " + ", ".join(lost) + "\n" + detail)
    expect("%s: no why: lines under other lines" % label, not stray, ", ".join(stray) + "\n" + detail)
    expect("%s: at most three why: lines each, each at most 300 characters plus its note" % label,
           all(len(w) <= 3 and all(len(x) <= 300 + len(" [+99 more like these, and 99999 lines unread, in the log]") for x in w)
               for _, _, w in blocks), detail)

    def why(name):
        return by.get(name, ("missing", []))[1]

    w = why("Smoke test (add-ons)")
    expect("%s: add-ons: the first two FAIL lines and the error line, with the count of the rest" % label,
           len(w) == 3 and "Input Methods/Squirrel.app" in w[0] and w[0].startswith("FAIL: the app loaded ~/Library/")
           and "AppleProResRAW" in w[1] and w[2].startswith("error: the app is not self-contained: 4 problem(s)")
           and w[2].endswith("[+2 more like these in the log]"), "\n".join(w) + "\n" + detail)
    w = why("Smoke test (busy disk image)")
    expect("%s: busy disk image: hdiutil's own line" % label,
           w == ['hdiutil: couldn\'t unmount "disk4" - Resource busy'], "\n".join(w) + "\n" + detail)
    w = why("Window-size test on the desktop")
    expect("%s: window-test crash: the exit code, the signal, QFATAL; not the weaker words" % label,
           len(w) == 3 and w[0] == "QFATAL" and "Segmentation fault" in w[1]
           and w[2] == "error: tst_window_size exited with code 139" and "missing" not in " ".join(w),
           "\n".join(w) + "\n" + detail)
    w = why("Tests (ctest)")
    expect("%s: ctest: the FAIL! line with its values, the totals, the failed tests on one line" % label,
           len(w) == 3 and w[0] == "FAIL! : TestSeek::seekWhilePaused() Compared values are not the same;"
                                   " Actual (player.position()): 12; Expected (5) : 5"
           and w[1].startswith("Totals: 20 passed, 1 failed")
           and w[2] == "The following tests FAILED: tst_seek (Failed); tst_launch (SEGFAULT)",
           "\n".join(w) + "\n" + detail)
    w = why("Window-size test (ctest -V)")
    expect("%s: ctest -V's test number in front of a line is dropped; the values under FAIL! joined" % label,
           w == ["FAIL! : TestWindowSize::fitGivesABarFreeWindow() Compared values are not the same;"
                 " Actual (area.height()): 708; Expected (720) : 720",
                 "Totals: 5 passed, 1 failed, 0 skipped, 0 blacklisted, 31000ms"], "\n".join(w) + "\n" + detail)
    w = why("Long test failure")
    expect("%s: a long FAIL! line keeps its values: a joined line is cut at 300, not 200" % label,
           len(w) == 1 and 200 < len(w[0]) <= 300
           and w[0].endswith("; Actual (shown.height()): 1012; Expected (screen.height()): 1080"),
           "\n".join(w) + "\n" + detail)
    w = why("Values with no FAIL! line")
    expect("%s: an Actual line under no chosen line is no cause by itself" % label,
           w == ["Actual (a): 1", "step done [exit code 5]"], "\n".join(w) + "\n" + detail)
    w = why("Prints nothing")
    expect("%s: a step that prints nothing says so, with its exit code" % label,
           w == ["the step printed nothing (exit code 3)"], "\n".join(w) + "\n" + detail)
    w = why("Prints no reason")
    expect("%s: a step whose lines name no reason: its last two lines and exit code" % label,
           w == ["step two done", "step three [exit code 4]"], "\n".join(w) + "\n" + detail)
    w = why("Colour and home")
    expect("%s: colour codes dropped, spaces made one, the home folder as ~" % label,
           w == ["error: colour ~/private/file"], "\n".join(w) + "\n" + detail)
    w = why("Very long line")
    expect("%s: a very long line cut to 200 characters" % label,
           len(w) == 1 and len(w[0]) == 200 and w[0].endswith("..."), "\n".join(w) + "\n" + detail)
    w = why("Line of letters")
    expect("%s: a long line of letters (three bytes each) is cut before a letter, not inside one" % label,
           w == ["error: " + "\u6f22" * 63 + "..."], "\n".join(w) + "\n" + detail)
    w = why("4K decoding: decoder and processor use")
    expect("%s: a line the result already shows is left out; repeated lines once" % label,
           w == ["skipped: stand-in ffmpeg: can't encode here"], "\n".join(w) + "\n" + detail)
    w = why("Configure (CMake)")
    expect("%s: CMake: the line under its 'CMake Error at' heading is joined onto it" % label,
           w == ['CMake Error at CMakeLists.txt:24 (find_package): Could not find a package configuration file'
                 ' provided by "Qt6" with any'], "\n".join(w) + "\n" + detail)
    w = why("Compile")
    expect("%s: failed compiles: the compiler's error lines, each once, not ninja's bare FAILED lines" % label,
           w == ["~/video-player/src/ui/Shared.h:12:5: error: unknown type name 'QWidgte'",
                 "~/video-player/src/ui/c.cpp:40:9: error: use of undeclared identifier 'm_c'",
                 "~/video-player/src/ui/e.cpp:40:9: error: use of undeclared identifier 'm_e'"
                 " [+1 more like these in the log]"], "\n".join(w) + "\n" + detail)
    w = why("Cut after a CMake heading")
    expect("%s: the PC's cut marker: the line after it is not joined onto a CMake heading just before it" % label,
           w == ["CMake Error at CMakeLists.txt:24 (find_package):"], "\n".join(w) + "\n" + detail)
    w = why("Cut after a list's head")
    expect("%s: the PC's cut marker: a list's head just before it takes no item after it" % label,
           w == ["The following tests FAILED:", "error: tests failed"], "\n".join(w) + "\n" + detail)
    w = why("Cut after a FAIL! line")
    expect("%s: the PC's cut marker: Actual/Expected lines after it are not joined onto a FAIL! line just before it"
           % label,
           w == ["FAIL! : TestSeek::seekNearTheEnd() Compared values are not the same"], "\n".join(w) + "\n" + detail)
    w = why("Cut between errors")
    expect("%s: the PC's cut marker is no cause, and the count says how many lines were not read" % label,
           w == ["error: first", "error: second",
                 "error: fourth [+1 more like these, and 25002 lines unread, in the log]"], "\n".join(w) + "\n" + detail)
    w = why("Build")
    st_after = by.get("After the build", ("missing", []))[0]
    expect("%s: a failed build step: its why:, and the next step NOT RUN without one" % label,
           w == ["error: the build broke"] and st_after == "NOT RUN", detail)
    if linger_txt is not None:
        m = re.search(r"linger took (\d+) s", linger_txt)
        w = why("Leaves a program running")
        expect("%s: a program left running holds the step up 5 s at most, and its why: is kept" % label,
               bool(m) and int(m.group(1)) <= 8 and w == ["error: left a program running"],
               linger_txt + "\n".join(w) + "\n" + detail)


def test_mac(tmp):
    parts, summary, why = mac_parts()
    expect("Mac: the summary code is found in build-macos.sh", parts is not None, why)
    if parts is None:
        return
    r, text, linger_txt, d = run_mac(tmp, "bash", parts, summary, linger=True)
    check_mac("Mac", r, text, d, linger_txt)
    out = r.stdout
    expect("Mac: the screen's summary has the why: lines too",
           "\n      why: error: tst_window_size exited with code 139\n" in out, out[-3000:])
    r, text, _, d = run_mac(tmp, "compat", parts, summary, env_extra={"BASH_COMPAT": "3.2"})
    check_mac("Mac, BASH_COMPAT=3.2", r, text, d)
    r, text, _, d = run_mac(tmp, "nofifo", parts, summary, no_fifo=True)
    check_mac("Mac, mkfifo failing", r, text, d)
    awks = []
    for name, cmd in (("mawk", "mawk"), ("gawk --posix", "gawk --posix"), ("busybox awk", "busybox awk"),
                      ("original-awk", "original-awk")):
        if shutil.which(cmd.split()[0]):
            awks.append((name, cmd))
    for name, cmd in awks:
        r, text, _, d = run_mac(tmp, name, parts, summary, awk=shutil.which(cmd.split()[0]) + cmd[len(cmd.split()[0]):])
        check_mac("Mac, %s" % name, r, text, d)
    print("     (awks run: the default awk%s)" % "".join(", " + n for n, _ in awks))


def test_help():
    """--help prints the header up to its "# stage/" line: the why: lines'
    note must be inside it, and it must end on a whole sentence."""
    p = subprocess.run([BASH, MAC, "--help"], capture_output=True, text=True, timeout=30)
    out = p.stdout.rstrip("\n")
    expect("Mac: --help says where the summary is and that it has why: lines, and ends on a whole sentence",
           p.returncode == 0 and "local-build-summary.txt" in out and '"why:"' in out
           and out.endswith("."), out[-600:])


# --- 3. the PC script, by reading -------------------------------------------------------

def test_pc():
    text = read(PC)
    try:
        open(PC, "rb").read().decode("ascii")
        ascii_ok = True
    except UnicodeDecodeError:
        ascii_ok = False
    expect("PC: build-windows.ps1 is plain ASCII (Windows PowerShell 5.1 reads it in the PC's code page)", ascii_ok)
    m = re.search(r"^function Step\(.*?^\}$", text, re.M | re.S)
    step = m.group(0) if m else ""
    expect("PC: a failed Step keeps its message and its programs' lines as its cause, a marker where it left lines out",
           bool(re.search(r"catch \{.*\$script:Causes\[\$name\] = Get-StepCause \$msg "
                          r"\(@\(\$script:StepOutput\) \+ \$cut \+ @\(\$script:StepTail\)\)", step, re.S))
           and "$cut = @(if ($script:StepDropped -gt 0) { \"%s\" })"
               % CUT_MARKER.replace("25002", "$($script:StepDropped)") in step
           and "$script:StepOutput = New-Object System.Collections.Generic.List[string]" in step
           and "$script:StepTail = New-Object 'System.Collections.Generic.Queue[string]'" in step
           and "$script:StepDropped = 0" in step, step)
    m = re.search(r"^function Native\(.*?^\}$", text, re.M | re.S)
    native = m.group(0) if m else ""
    expect("PC: Native keeps each line its program prints while a step runs, its error output too",
           "Add-StepOutput ([string]$line)" in native and "| Out-Host" in native
           and "& $cmd 2>&1 |" in native, native)
    m = re.search(r"^function Add-StepOutput\(.*?^\}$", text, re.M | re.S)
    add = m.group(0) if m else ""
    heads = re.search(r"^\$script:StepHeadMax = ([0-9]+)$", text, re.M)
    tails = re.search(r"^\$script:StepTailMax = ([0-9]+)$", text, re.M)
    expect("PC: a long step keeps its first lines and its last ones, where it failed, not only its first",
           bool(heads and tails) and int(tails.group(1)) >= int(heads.group(1)) > 0
           and "$script:StepOutput.Count -lt $script:StepHeadMax" in add
           and "$script:StepTail.Enqueue($line)" in add
           and re.search(r"if \(\$script:StepTail\.Count -gt \$script:StepTailMax\) "
                         r"\{ \[void\]\$script:StepTail\.Dequeue\(\); \$script:StepDropped\+\+ \}", add) is not None, add)
    m = re.search(r"^function Get-StepCause\(.*?^\}$", text, re.M | re.S)
    gsc = m.group(0) if m else ""
    expect("PC: Get-StepCause joins Actual/Expected lines (item) and the line under a 2+ heading, as the Mac's awk does",
           "$r.Kind -eq 'item' -and $s -cmatch $r.Re" in gsc and "if ($r.Kind -eq 'item') { continue }" in gsc
           and "$itemOf.Text = $itemOf.Text + '; ' + $s" in gsc
           and "$joinNext.Text = $joinNext.Text + ' ' + $s" in gsc
           and "if ($kind.EndsWith('+')) { $joinNext = $c }" in gsc
           and "[int]($kind.TrimEnd('+'))" in gsc, gsc)
    marker = gsc.find("if ($s -cmatch '^\\[\\.\\.\\. ([0-9]+) lines left out here') {")
    expect("PC: Get-StepCause reads Step's cut marker as the Mac's awk does: no cause, it ends every join, "
           "and the count says how many lines were not read",
           re.match(r"^\[\.\.\. ([0-9]+) lines left out here", CUT_MARKER) is not None
           and 0 <= marker < gsc.find("$prev = $last") < gsc.find("if ($joinNext) {")
           and "$joinNext = $null; $inList = $null; $itemOf = $null\n            continue" in gsc[marker:marker + 300]
           and '" [+$more more like these, and $unread lines unread, in the log]"' in gsc, gsc)
    expect("PC: Get-StepCause takes the 2s alone when there is no 1, and cuts a joined line at 300",
           "$from = if ($t1.Count -gt 0) { $t1 } elseif ($t2.Count -gt 0) { $t2 } else { $t3 }" in gsc
           and "if ($t1.Count -gt 0) {\n        foreach ($c in $t2)" in gsc
           and "Limit-CauseLine $shown[$i].Text $(if ($shown[$i].Joined) { 300 } else { 200 })" in gsc, gsc)
    expect("PC: Native's error output can't stop the step early on 5.1, and other errors still throw",
           "$ErrorActionPreference = 'Continue'" in native
           and "-notlike 'NativeCommandError*'" in native and "throw $other" in native
           and native.index("throw $other") < native.index("Exec $what"), native)
    m = re.search(r"^function Format-CauseLine\(.*?^\}$", text, re.M | re.S)
    fmt = m.group(0) if m else ""
    expect("PC: a cause stays on one line, with the home folder as ~ in both slash forms",
           "-replace '\\s+', ' '" in fmt and "'~\\'" in fmt and "'~/'" in fmt, fmt)
    # Every FAIL the script sets outside Step sets a cause within the next 3 lines.
    lines = text.splitlines()
    lost = []
    for i, ln in enumerate(lines):
        if re.search(r"\$(script:)?Results\[[^\]]+\]\s*=\s*['\"]FAIL", ln) and "$script:Results[$name] = 'FAIL'" not in ln:
            if not any(re.search(r"\$(script:)?Causes\[", x) for x in lines[i:i + 4]):
                lost.append("%d: %s" % (i + 1, ln.strip()))
    expect("PC: every FAIL set outside Step sets its cause beside it", not lost, "\n".join(lost))
    m = re.search(r"^# --- summary -+\n(.*)\Z", text, re.M | re.S)
    summ = m.group(1) if m else ""
    screen = re.search(r"foreach \(\$k in \$Results\.Keys\) \{\n(.*?)\n\}", summ, re.S)
    filed = re.search(r"foreach \(\$k in \$Results\.Keys\) \{\n(    \$summary \+=.*?)\n\}", summ, re.S)
    expect("PC: the screen's summary prints the why: lines under each line",
           bool(screen) and "Get-WhyLines $k" in screen.group(1), summ[:1500])
    expect("PC: the summary file has the why: lines under each line",
           bool(filed) and "$summary += @(Get-WhyLines $k)" in filed.group(1), summ[:1500])
    m = re.search(r"^function Get-WhyLines\(.*?^\}$", text, re.M | re.S)
    gw = m.group(0) if m else ""
    expect("PC: every FAIL line gets a why: line, a fallback when no cause was kept",
           "notlike 'FAIL*'" in gw and "no reason found" in gw and '"    why: $_"' in gw, gw)
    expect("PC: it reads the same rules file as the Mac script",
           "Join-Path $PSScriptRoot 'failure-causes.txt'" in text
           and '"$ROOT/scripts/local/failure-causes.txt"' in read(MAC))


# --- 3a. the PC's line cut, run by a twin ---------------------------------------------

# No PowerShell runs here, so Limit-CauseLine in build-windows.ps1 is run
# statement by statement by limit_cause_line below: each line of its body
# must be one that PC_STATEMENTS knows, and does what that line does in .NET,
# on a string as .NET holds it (UTF-16 units, where a letter outside the BMP,
# like an emoji, takes two: a high surrogate, then a low one). Both the cut
# before the fix (by units alone) and the one after it are known, so a case
# fails on the old line, not only on a line the twin doesn't know.
PC_STATEMENTS = {
    # each: f(vars) -> the value it returns, or None to go on
    "if ($s.Length -gt $limit) { return $s.Substring(0, $limit - 3) + '...' }":
        lambda v: v["s"][:v["limit"] - 3] + utf16("...") if len(v["s"]) > v["limit"] else None,
    "if ($s.Length -le $limit) { return $s }":
        lambda v: v["s"] if len(v["s"]) <= v["limit"] else None,
    "$n = $limit - 3":
        lambda v: v.__setitem__("n", v["limit"] - 3),
    "if ($n -gt 0 -and [char]::IsHighSurrogate($s, $n - 1)) { $n-- }":
        lambda v: v.__setitem__("n", v["n"] - 1) if v["n"] > 0 and 0xD800 <= v["s"][v["n"] - 1] <= 0xDBFF else None,
    "return $s.Substring(0, $n) + '...'":
        lambda v: v["s"][:v["n"]] + utf16("..."),
    "return $s":
        lambda v: v["s"],
}
PC_LIMIT_HEAD = "function Limit-CauseLine([string]$s, [int]$limit = 200) {"


def utf16(s):
    b = s.encode("utf-16-le")
    return [int.from_bytes(b[i:i + 2], "little") for i in range(0, len(b), 2)]


def from_utf16(units):
    """The text, or None if it holds half a surrogate pair (a broken character)."""
    try:
        return b"".join(u.to_bytes(2, "little") for u in units).decode("utf-16-le")
    except UnicodeDecodeError:
        return None


def pc_limit_body():
    """Limit-CauseLine's statements, and the lines that the twin doesn't know."""
    m = re.search(r"^function Limit-CauseLine\(.*?^\}$", read(PC), re.M | re.S)
    lines = [ln.strip() for ln in (m.group(0) if m else "").splitlines()]
    lines = [ln for ln in lines if ln and not ln.startswith("#")]
    if len(lines) < 3 or lines[0] != PC_LIMIT_HEAD or lines[-1] != "}":
        return [], ["(no function Limit-CauseLine([string]$s, [int]$limit = 200) found)"]
    body = lines[1:-1]
    return body, [ln for ln in body if ln not in PC_STATEMENTS]


def limit_cause_line(body, units, limit=200):
    v = {"s": units, "limit": limit}
    for ln in body:
        r = PC_STATEMENTS[ln](v)
        if isinstance(r, list):
            return r
    raise AssertionError("Limit-CauseLine returned nothing")


def test_pc_cut():
    body, unknown = pc_limit_body()
    expect("PC: every line of Limit-CauseLine is one that the twin here runs", bool(body) and not unknown,
           "\n".join(unknown))
    if unknown or not body:
        return
    cases = [
        # (what, text, limit, what it must print)
        ("an emoji across the cut at 200 is left out whole", "a" * 196 + "\U0001F3AC" + "b" * 20, 200,
         "a" * 196 + "..."),
        ("an emoji across the cut at 300 (a joined line) is left out whole", "x" * 296 + "\U0001F600" + "y" * 9, 300,
         "x" * 296 + "..."),
        ("an emoji just before the cut stays whole", "a" * 195 + "\U0001F3AC" + "b" * 20, 200,
         "a" * 195 + "\U0001F3AC" + "..."),
        ("a letter outside the BMP in a user name (not an emoji) is left out whole",
         "C:\\Users\\" + "\U00020BB7" * 120, 200, "C:\\Users\\" + "\U00020BB7" * 94 + "..."),
        ("a line of BMP letters is cut at 197 and '...'", "\u6f22" * 250, 200, "\u6f22" * 197 + "..."),
        ("a line of exactly 200 units is kept", "a" * 198 + "\U0001F3AC", 200, "a" * 198 + "\U0001F3AC"),
        ("a short line is kept", "error: \U0001F3AC film", 200, "error: \U0001F3AC film"),
    ]
    for what, s, limit, want in cases:
        out = from_utf16(limit_cause_line(body, utf16(s), limit))
        expect("PC: Limit-CauseLine: " + what,
               out == want and len(utf16(out)) <= limit, "got %r" % (out,))
    # Every place a cut can fall, in a line of emoji and letters mixed.
    s = "".join("\U0001F3AC" if i % 3 == 0 else "e" for i in range(400))
    bad = [lim for lim in range(4, 400) if from_utf16(limit_cause_line(body, utf16(s), lim)) is None
           or len(limit_cause_line(body, utf16(s), lim)) > lim]
    expect("PC: Limit-CauseLine: no limit from 4 to 399 leaves a broken character or a line too long",
           not bad, "limits: %s" % bad[:10])


def main():
    test_rules()
    # The Mac parts run the script's own code under bash with stand-in tools
    # (#!/bin/bash files): not on Windows, where this test also runs in
    # build-windows.ps1's ctest step, nor without bash.
    if os.name == "nt" or not os.path.exists(BASH):
        print("SKIP: the Mac script's runs (%s)" % ("Windows" if os.name == "nt" else "no bash"))
    else:
        tmp = tempfile.mkdtemp(prefix="failure-causes-")
        try:
            test_mac(tmp)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        test_help()
    test_pc()
    test_pc_cut()
    if FAILURES:
        print("\n%d case(s) failed" % len(FAILURES))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
