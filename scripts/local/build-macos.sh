#!/usr/bin/env bash
# shellcheck disable=SC2329  # the step functions are called by name, through step()
# One command on your own Mac: builds Video Player (for Apple Silicon Macs,
# macOS 13 and later), makes the .dmg, installs the app from it the way a
# person would, plays sample files with it, runs the window-size test on this
# Mac's desktop, and prints PASS or FAIL.
#
# Runs the same steps, tools and pins as the macOS job that GitHub Actions ran
# before this repository's checks became Linux-only (the owner's rule: no
# macOS or Windows runners; see docs/ci.md and packaging/README.md):
#
#   1. Check the tools (Xcode command line tools, Homebrew, Python 3), and
#      install the Homebrew build tools the job installed (meson ninja
#      pkgconf nasm) if they are missing.
#   2. A private Python environment in deps/venv with pinned aqtinstall and
#      CMake (and Pillow for the format test).
#   3. Qt $QT_VERSION for macOS into deps/Qt, like install-qt-action.
#   4. libmpv built from source for macOS 13+ by
#      packaging/macos/build-libmpv.sh (every source checked by SHA-256,
#      libplacebo pinned to a commit), for arm64, into deps/macos.
#      Only the first run builds it (5-10 minutes); later runs reuse it
#      until a version in that script changes.
#   5. Configure (with the window tests), build, run the tests (ctest). A
#      failure listed in tests/known-failures-macos.txt (the code has it on
#      the owner's Mac without any change) is named but not counted.
#   6. cmake --install into stage/, then packaging/macos/make-dmg.sh:
#      dist/VideoPlayer-<version>-macos.dmg (bundle checked for macOS 13, and
#      that every library it loads is inside it or part of macOS: nothing
#      from Homebrew or this folder).
#   7. packaging/macos/smoke-test.sh: mounts the .dmg, copies the app out,
#      checks its signature, libraries and notices, plays five sample files
#      (one MIDI, one tracker tune) to the end, failing if it loaded any
#      library from outside the app and macOS. Then it opens the first sample in
#      that app the way Finder does (open -a: macOS's open-documents Apple
#      Event, not the command line), with the run's own settings folder, and
#      fails unless it plays; when this Mac's open can't start it that way,
#      the summary says "not tested" under the step, with the reason.
#   8. Checks that an ordinary H.264 clip uses Apple's hardware decoder, and
#      times a 1-second ProRes clip in the app, twice, once more with
#      hardware decoding off (GitHub's Mac took ~30 s to start one), and as
#      a third file, to show whether the app remembered a failing decoder.
#   8b. Quits the app while it still counts an MP3's length (made slow on
#      purpose), and fails unless it exits within 5 s and says it stopped the
#      count (tests/tools/quit_during_count.py).
#   9. The window-size test (when the code has it) in real windows on this
#      Mac's desktop; on a crash, the crash report and an lldb backtrace.
#  10. 4K decoding (when the code has it): makes a 4K HEVC 10-bit and a 4K
#      AV1 clip with FFmpeg (once; installed with Homebrew if missing), plays
#      each for 20 s with the app's settings and again with hardware
#      decoding off, and reports the decoder mpv used, the processor time
#      and the dropped frames of each (tests/formats/measure_decoding.py).
#      Then the two heaviest videos for drawing, 4K at 60 frames a second
#      (HEVC 10-bit) and 1080p at 120 (H.264), 10 s each, played once with
#      the app's settings: their dropped frames out of all their frames,
#      beside the screen's refresh rate (60 or 120 Hz).
#  10b. VR flat view: speed (when the code has it): makes an 8K VR180 clip of
#      the project's own with FFmpeg (once, a few minutes), plays it in the app
#      with the flat VR view on, and reports the layout the app found, the
#      decoder, the frames drawn a second of the clip's 60, the dropped
#      frames, and how long a turn of the view (J, L, I, K) takes, paused and
#      while playing (tests/formats/measure_vr.py).
#  11. The format test (when the code has it): makes ~100 short clips in many
#      video and audio formats with FFmpeg and plays each one in the app.
#      The clips need encoders that Homebrew's plain ffmpeg leaves out
#      (Vorbis, Theora, Speex), so this step uses an FFmpeg that has them
#      all: Homebrew's ffmpeg-full (installed if missing on an Apple Silicon
#      Mac with macOS 15 or later, where Homebrew has it ready-made), else
#      FFmpeg built once by this script into deps/ffmpeg-clips (see
#      clip_ffmpeg below).
#
# The tests of step 5 and steps 7 to 11 are checks: one failing doesn't stop
# the others.
#
# Usage:  scripts/local/build-macos.sh [--branch NAME] [--clean] [--skip-formats]
#   --branch NAME    build that branch of the GitHub repository (for example
#                    main, or a pull request's branch) in work/NAME, instead
#                    of the code in this folder. This script, its pins and,
#                    where the branch lacks them, its packaging scripts and
#                    test clips come from this folder.
#   --clean          delete the build, stage and dist folders first (deps/ is kept)
#   --skip-formats   don't run the format test
#
# The summary is saved to dist/local-build-summary.txt: under each FAIL line,
# one to three "why:" lines from that step's own output say why it failed
# (scripts/local/failure-causes.txt). Under the test steps, "not tested:"
# lines name each test that didn't run on this Mac, and why (a step can pass
# with some not run: those were not tested), and "note:" lines say how a
# test measured or pressed keys.
# Everything it downloads or builds stays in this folder (deps/, build/,
# stage/, work/, dist/). The log is saved to dist/local-build-log.txt.
set -uo pipefail

# --- pins (the values the former macOS CI job used) -----------------------------
QT_VERSION=6.10.1                 # the installers' Qt (BUILDING.md)
QT_ARCH=clang_64                  # Qt's universal macOS build
MIN_MACOS=13.0                    # oldest macOS the app promises (packaging/README.md)
MAC_ARCHS=(arm64)                 # Apple Silicon only: macOS is ending support for Intel apps
# Pillow 12 needs Python 3.10+; Apple's own python3 is 3.9.
PIP_PACKAGES=(pip==25.2 aqtinstall==3.3.0 cmake==3.31.10 "pillow==11.3.0; python_version<'3.10'" "pillow==12.1.1; python_version>='3.10'")
BREW_TOOLS=(meson ninja pkgconf nasm)
SMOKE_MEDIA=(tests/data/clip_160x90.mp4 tests/data/tone.opus tests/data/rotated_90.mp4 tests/data/tune.mid
             tests/data/tune.mod)   # tracker music: libopenmpt is in libmpv
PRORES_CLIP=tests/data/prores_1s.mov

# A shell that Rosetta translates runs as Intel code on an Apple Silicon Mac
# (Terminal or Claude Code set to "Open using Rosetta", or started from an
# Intel program): uname -m says x86_64, so this script would take the Intel
# Mac's way (build its own FFmpeg for the format test), and Homebrew in
# /opt/homebrew refuses to run as Intel code. So the script starts itself
# again as Apple Silicon code; if that can't be done, it stops and says how.
# (sysctl.proc_translated is 1 only under Rosetta; Intel Macs don't have it.)
if [[ $(sysctl -n sysctl.proc_translated 2>/dev/null) == 1 ]]; then
    if [[ -z ${VP_ROSETTA_RESTARTED:-} ]] && arch -arm64 /usr/bin/true 2>/dev/null; then
        echo "This shell runs under Rosetta (as Intel code) on an Apple Silicon Mac: starting again as Apple Silicon code."
        VP_ROSETTA_RESTARTED=1 exec arch -arm64 /bin/bash "$0" ${1+"$@"}
    fi
    echo "error: this shell runs under Rosetta (as Intel code) on an Apple Silicon Mac, and" >&2
    echo "  couldn't start this script again as Apple Silicon code. Homebrew and the build need that." >&2
    echo "  Fix: run it as  arch -arm64 /bin/bash scripts/local/build-macos.sh  (with the same options)," >&2
    echo "  or open Terminal without Rosetta (Finder > Applications > Utilities > Terminal > Get Info:" >&2
    echo "  untick \"Open using Rosetta\") and run it from there." >&2
    exit 2
fi

CLEAN=0
FORMATS=1
BRANCH=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --branch) BRANCH="${2:?--branch needs a name}"; shift 2 ;;
        --clean) CLEAN=1; shift ;;
        --skip-formats) FORMATS=0; shift ;;
        -h|--help) sed -n '3,/^# stage\//p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1 (try --help)" >&2; exit 2 ;;
    esac
done

if [[ $(uname -s) != Darwin ]]; then
    echo "This script is for macOS. On Windows use scripts/local/build-windows.ps1." >&2
    exit 2
fi
if [[ $(uname -m) != arm64 ]]; then
    echo "This Mac has an Intel processor. The Mac app is for Apple Silicon only, so it can't be built and tested here." >&2
    exit 2
fi

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"   # this script's checkout: tools, deps, results
cd "$ROOT" || exit 1
DEPS="$ROOT/deps"
DIST="$ROOT/dist"
SRC="$ROOT"                                   # the code that is built
if [[ -n $BRANCH ]]; then
    SRC="$ROOT/work/${BRANCH//\//-}"
fi
BUILD="$SRC/build"
STAGE="$SRC/stage"

if [[ $CLEAN == 1 ]]; then rm -rf "${BUILD:?}" "${STAGE:?}" "${DIST:?}"; fi
mkdir -p "$DIST" "$DEPS"
# Results of an earlier run must not show up as this run's.
rm -rf "${DIST:?}/format-results" "$DIST"/VideoPlayer-*-macos.dmg "$DIST"/prores-*.log "$DIST"/hwdec-*.log "$DIST/decoding-4k" "$DIST/vr-speed"
LOG="$DIST/local-build-log.txt"
# Colours only for a person at a terminal: decided before the output goes
# through tee, so a run started by another program (Claude Code, a CI job)
# keeps escape codes out of the log it reads back.
ON_TERMINAL=0
[[ -t 1 ]] && ON_TERMINAL=1
# fd 8 keeps the screen this script started with: a stop of the whole run
# stops tee too, and a run that stops early still shows its summary there
# (stop_run). The steps' programs don't get it (run_logged). tee ignores
# Ctrl+C, so that what this script prints after one still reaches the screen
# and the log; it ends when this script does. It appends, as stop_run and
# on_exit add to the log beside it.
exec 8>&1
: > "$LOG"
exec > >(trap '' INT; exec tee -a "$LOG") 2>&1

export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1 HOMEBREW_NO_INSTALLED_DEPENDENTS_CHECK=1

STEPS=()
RESULTS=()
OUTPUTS=()  # a failed step's output file, else empty
CODES=()    # a failed step's exit code, else empty
NOTES=()    # a step's "not tested:" and "note:" lines (test_notes), else empty
FAILED=0    # any step or check failed: the verdict is FAIL
BLOCKED=0   # a build step failed: later steps can't run
STARTED_ALL=$SECONDS

if [[ $ON_TERMINAL == 1 && ${TERM:-dumb} != dumb ]]; then
    C_CYAN=$'\e[36m' C_GREEN=$'\e[32m' C_RED=$'\e[31m' C_YELLOW=$'\e[33m' C_OFF=$'\e[0m'
else
    C_CYAN='' C_GREEN='' C_RED='' C_YELLOW='' C_OFF=''
fi

# record "<name>" "<result>" [<output file> <exit code>]: one line of the
# summary; a failed step also keeps its output, for the "why:" lines.
record() { STEPS+=("$1"); RESULTS+=("$2"); OUTPUTS+=("${3:-}"); CODES+=("${4:-}"); }

# run_logged <file> <function>: runs the function in a subshell with -e; its
# output goes to the screen and the log as before, and into <file> too, so
# that a failed step's summary line can say why (step_cause). Returns the
# function's exit code.
run_logged() {
    local out="$1" fn="$2" fifo="$STATE/step-output.fifo" tpid rc waited=0
    rm -f "$fifo" "$out"
    : > "$out"
    if mkfifo "$fifo" 2>/dev/null; then
        tee "$out" < "$fifo" &
        tpid=$!
        # A plain command, not part of "if", "||" or "&&": bash ignores set -e
        # inside those, even in a subshell.
        ( set -e; "$fn" ) > "$fifo" 2>&1 8>&-
        rc=$?
        # tee ends once nothing writes to the pipe any more. A program the
        # step left running (none should) could hold it open: then tee is
        # stopped after 5 s, and only that program's later output is lost.
        while kill -0 "$tpid" 2>/dev/null && (( waited < 50 )); do sleep 0.1; waited=$((waited + 1)); done
        kill "$tpid" 2>/dev/null
        wait "$tpid" 2>/dev/null
        rm -f "$fifo"
        return "$rc"
    fi
    ( set -e; "$fn" ) 2>&1 8>&- | tee "$out"
    return "${PIPESTATUS[0]}"
}

# step "<name>" <function> [check]: runs the function in a subshell with -e.
# A failed step blocks every later one; a failed check is recorded and the
# other checks still run.
step() {
    local name="$1" fn="$2" kind="${3:-step}"
    if [[ $BLOCKED == 1 ]]; then record "$name" "NOT RUN"; return; fi
    printf '\n%s=== %s%s\n' "$C_CYAN" "$name" "$C_OFF"
    local t=$SECONDS rc out="$STATE/step-output-${#STEPS[@]}.txt"
    CURRENT_STEP="$name" STEP_START=$SECONDS   # for a run that stops in this step (finish_run)
    run_logged "$out" "$fn"
    rc=$?
    CURRENT_STEP=""
    if [[ $rc == 0 ]]; then
        rm -f "$out"
        record "$name" "PASS ($((SECONDS - t)) s)"
    else
        printf '%sFAILED: %s%s\n' "$C_RED" "$name" "$C_OFF"
        record "$name" "FAIL" "$out" "$rc"
        FAILED=1
        [[ $kind == check ]] || BLOCKED=1
    fi
}

# step_cause <output file> <exit code> <result>: the one to three lines of a
# failed step's output that say why it failed, chosen by the rules in
# scripts/local/failure-causes.txt (the PC's build script reads the same
# file), tidied and cut to 200 bytes (300 with joined lines, as a failed
# test's values), never inside a letter. The summary prints them as "why:"
# lines under the step's FAIL line, so the summary alone says what went
# wrong. A line that the result itself already shows (the 4K step's) is left
# out. Plain POSIX awk: macOS's awk is not GNU awk. In the C locale, as its
# test runs it (see test_notes).
CAUSE_RULES="$ROOT/scripts/local/failure-causes.txt"
step_cause() {
    CAUSE_RESULT="$3" CAUSE_HOME="$HOME" LC_ALL=C awk -v rules="$CAUSE_RULES" -v rc="$2" -v max=3 \
        -v esc="$(printf '\033')" "$CAUSE_AWK" "$1"
}
CAUSE_AWK='
function tidy(s,   i, h) {
    gsub(/\r/, "", s)
    gsub(esc "\\[[0-9;?]*[A-Za-z]", "", s)
    gsub(/[ \t]+/, " ", s); sub(/^ /, "", s); sub(/ $/, "", s)
    sub(/^[0-9]+: /, "", s)
    h = ENVIRON["CAUSE_HOME"]
    if (h != "" && h != "/") { while ((i = index(s, h "/")) > 0) s = substr(s, 1, i - 1) "~/" substr(s, i + length(h) + 1) }
    return s
}
# head(s, n): the first n bytes of s, less a UTF-8 letter that the cut would split.
function head(s, n,   i, c, need) {
    s = substr(s, 1, n); i = length(s)
    while (i > 0 && (c = substr(s, i, 1)) >= "\200" && c < "\300") i--
    if (i == 0 || (c = substr(s, i, 1)) < "\300") return s
    need = c >= "\360" ? 4 : c >= "\340" ? 3 : 2
    return length(s) - i + 1 < need ? substr(s, 1, i - 1) : s
}
function cut(s, lim) { return length(s) > lim ? head(s, lim - 3) "..." : s }
function take(a, c,   j) {
    if (c <= max) { for (j = 1; j <= c; j++) { pick[a[j]] = 1; shown++ } return }
    for (j = 1; j < max; j++) { pick[a[j]] = 1; shown++ }
    pick[a[c]] = 1; shown++; more = c - max
}
BEGIN {
    while ((getline l < rules) > 0) {
        if (l ~ /^#/ || l !~ /[^ \t]/) continue
        k = l; sub(/[ \t].*/, "", k)
        re = l; sub(/^[^ \t]+[ \t]+/, "", re)
        nr++; kind[nr] = k; rx[nr] = re
    }
    close(rules)
    result = ENVIRON["CAUSE_RESULT"]
}
{
    s = tidy($0)
    if (s == "") next
    if (s ~ /^\[\.\.\. [0-9]+ lines left out here/) {
        u = s; sub(/^\[\.\.\. /, "", u); unread += u + 0
        joinnext = 0; inlist = 0; itemat = 0
        next
    }
    prev = last; last = s
    if (joinnext) { txt[joinnext] = txt[joinnext] " " s; joined[joinnext] = 1; joinnext = 0; next }
    if (inlist) {
        if (s ~ /^([0-9]+ )?- /) {
            item = s; sub(/^([0-9]+ )?- /, "", item)
            txt[listat] = txt[listat] (listn++ ? "; " : " ") item
            joined[listat] = 1
            next
        }
        inlist = 0
    }
    if (itemat) {
        for (r = 1; r <= nr; r++) if (kind[r] == "item" && s ~ rx[r]) break
        if (r <= nr) { txt[itemat] = txt[itemat] "; " s; joined[itemat] = 1; next }
        itemat = 0
    }
    t = ""; lo = tolower(s)
    for (r = 1; r <= nr; r++) {
        if (kind[r] == "item") continue
        if (kind[r] == "3") { if (lo ~ rx[r]) { t = "3"; break } }
        else if (s ~ rx[r]) { t = kind[r]; break }
    }
    if (t == "" || t == "skip") next
    if (length(s) > 15 && index(result, s) > 0) next
    if (s in seen) next
    seen[s] = 1
    if (t ~ /[+]$/) { joinnext = n + 1; sub(/[+]$/, "", t) }
    n++; txt[n] = s; tier[n] = (t == "list") ? 1 : t + 0
    if (t == "list") { inlist = 1; listat = n; listn = 0 }
    else itemat = n
}
END {
    for (i = 1; i <= n; i++) {
        if (tier[i] == 1) a1[++c1] = i; else if (tier[i] == 2) a2[++c2] = i; else a3[++c3] = i
    }
    if (c1 > 0) {
        take(a1, c1)
        for (j = 1; j <= c2 && shown < max; j++) { pick[a2[j]] = 1; shown++ }
    } else if (c2 > 0) take(a2, c2)
    else if (c3 > 0) take(a3, c3)
    if (shown == 0) {
        if (last == "") { print "the step printed nothing (exit code " rc ")"; exit }
        if (prev != "") print cut(prev, 200)
        print cut(last, 200) " [exit code " rc "]"
        exit
    }
    for (i = 1; i <= n; i++) {
        if (!(i in pick)) continue
        line = cut(txt[i], (i in joined) ? 300 : 200)
        if (--shown == 0 && more > 0) {
            if (unread > 0) line = line " [+" more " more like these, and " unread " lines unread, in the log]"
            else line = line " [+" more " more like these in the log]"
        }
        print line
    }
}'
skip() {   # skip "<name>" "<why>": recorded as NOT RUN when blocked
    if [[ $BLOCKED == 1 ]]; then record "$1" "NOT RUN"; else record "$1" "SKIPPED ($2)"; fi
}
set_last() { RESULTS[${#RESULTS[@]} - 1]="$1"; }

# test_notes <ctest log> <ctest output>  or  test_notes <output> --name <test>:
# the lines that the summary shows under a test step, so that a test that
# didn't run reads "not tested", never as a pass:
#   not tested: <test>: <part>, <part> (<why>)
#       one line per test and reason: QtTest's "SKIP   :" lines (a skip in
#       initTestCase means the whole test), a Python test's "SKIP:" lines,
#       and the tests ctest itself didn't run (Skipped, Disabled), with the
#       test's last output line as the reason (never a row of dashes);
#   note: <test>: <line>
#       how a test measured or pressed keys, when that can differ from Mac
#       to Mac: its "Measuring ..." line (tst_hdr_colour: the screen's
#       pixels, or mpv's own without Screen Recording access) and its
#       "Keys: ..." line (tst_seek, tst_window_size: made active by macOS,
#       or in Qt alone; tests/KeysActive.h).
# The ctest log is ctest's own Testing/Temporary/LastTest.log, which keeps
# every test's whole output, a passed one's too; each block names its test
# ("3/45 Test: tst_seek"). The ctest output is what ctest printed, for its
# "The following tests did not run:" list. With --name, <output> is one test
# program's own output. Each line is cut to 300 bytes, before a letter that
# takes more than one (head), never inside it. Plain POSIX awk:
# macOS's awk is not GNU awk. In the C locale, as its test runs it: in
# Terminal's UTF-8 one, macOS's awk can stop at a byte that isn't UTF-8 in
# some test's output, and the lines would be missing without a word.
test_notes() {
    local name=""
    [[ ${2:-} == --name ]] && { name="$3"; set -- "$1"; }
    [[ -f $1 ]] || return 0
    LC_ALL=C awk -v name="$name" "$NOTES_AWK" "$@" 2>/dev/null
}
NOTES_AWK='
function head(s, n,   i, c, need) {
    s = substr(s, 1, n); i = length(s)
    while (i > 0 && (c = substr(s, i, 1)) >= "\200" && c < "\300") i--
    if (i == 0 || (c = substr(s, i, 1)) < "\300") return s
    need = c >= "\360" ? 4 : c >= "\340" ? 3 : 2
    return length(s) - i + 1 < need ? substr(s, 1, i - 1) : s
}
function cut(s) { return length(s) > 300 ? head(s, 297) "..." : s }
function tidy(s) { gsub(/\r/, "", s); gsub(/[ \t]+/, " ", s); sub(/^ /, "", s); sub(/ $/, "", s); return s }
function skipped(test, part, why,   k) {
    if (why == "") why = "no reason given"
    k = test SUBSEP why
    if (!(k in parts)) { order[++n] = k; tests[k] = test; whys[k] = why; parts[k] = "" }
    if ((k SUBSEP part) in rows) { rows[k SUBSEP part]++; return }
    rows[k SUBSEP part] = 1
    seq[k, ++cnt[k]] = part
}
function note(test, line,   k) {
    k = test SUBSEP line
    if (k in noted) return
    noted[k] = 1; notes[++m] = "note: " test ": " line
}
BEGIN { cur = name }
name == "" && /^[0-9]+\/[0-9]+ Test: / { cur = $0; sub(/^[0-9]+\/[0-9]+ Test: /, "", cur); cur = tidy(cur); inout = 0; next }
name == "" && /^Output:/ { inout = 1; next }
name == "" && /^<end of output>/ { inout = 0; next }
name == "" && /^The following tests did not run:/ { notrun = 1; next }
notrun {
    if ($0 !~ /^[ \t]+[0-9]+ - .* \([A-Za-z ]+\)[ \t\r]*$/) { notrun = 0; next }
    t = tidy($0); sub(/^[0-9]+ - /, "", t)
    how = t; sub(/^.* \(/, "", how); sub(/\)$/, "", how)
    sub(/ \([A-Za-z ]+\)$/, "", t)
    why = (t in lastline) ? lastline[t] : ""
    skipped(t, "the whole test, " tolower(how) " by ctest", why)
    next
}
{
    s = tidy($0)
    if (s == "" || cur == "") next
    if (name == "" && !inout) next
    # A test that printed nothing has no reason: not the row of dashes that
    # LastTest.log puts right under "Output:".
    if (s != "<end of output>" && s !~ /^-+$/) lastline[cur] = s
    if (s ~ /^SKIP: /) { sub(/^SKIP: /, "", s); skipped(cur, "a part", s); next }
    if (s ~ /^(SKIP|QINFO) *: [^ ]+::[^ (]+\(/) {
        kind = s; sub(/ *:.*/, "", kind)
        rest = s; sub(/^[A-Z]+ *: [^ ]+::/, "", rest)
        fn = rest; sub(/\(.*/, "", fn)
        msg = rest; i = index(msg, ") ")
        msg = i ? substr(msg, i + 2) : ""
        if (kind == "SKIP") skipped(cur, fn == "initTestCase" ? "the whole test" : fn, msg)
        else if (msg ~ /^(Measuring |Keys: )/) note(cur, msg)
    }
}
END {
    for (i = 1; i <= n; i++) {
        k = order[i]; line = ""
        for (j = 1; j <= cnt[k]; j++) {
            p = seq[k, j]; r = rows[k SUBSEP p]
            line = line (j > 1 ? ", " : "") p (r > 1 ? " (" r " rows)" : "")
        }
        print cut("not tested: " tests[k] ": " line " (" whys[k] ")")
    }
    for (i = 1; i <= m; i++) print cut(notes[i])
}'

# A file of the code being built, else this checkout's copy.
from_src() { if [[ -e "$SRC/$1" ]]; then echo "$SRC/$1"; else echo "$ROOT/$1"; fi; }

# State that later steps need goes in files, as each step runs in a subshell.
STATE="$DEPS/.local-build"
mkdir -p "$STATE"
rm -f "$STATE"/step-output-*.txt

# --- 0. the code -----------------------------------------------------------------
get_branch() {
    git -C "$ROOT" worktree prune   # forgets work/ folders deleted by hand
    git -C "$ROOT" fetch origin "+refs/heads/$BRANCH:refs/remotes/origin/$BRANCH"
    if [[ -d "$SRC/.git" || -f "$SRC/.git" ]]; then
        git -C "$SRC" checkout --quiet --detach "origin/$BRANCH"
    else
        mkdir -p "$ROOT/work"
        git -C "$ROOT" worktree add --quiet --detach "$SRC" "origin/$BRANCH"
    fi
    git -C "$SRC" log -1 --format='%h %s'
}

# --- 1. tools ------------------------------------------------------------------
check_tools() {
    local missing=()
    if ! xcode-select -p >/dev/null 2>&1 || ! xcrun --find clang >/dev/null 2>&1; then
        missing+=("Xcode command line tools:  xcode-select --install")
    else
        echo "Xcode tools: $(xcode-select -p)"
        xcrun --find swiftc >/dev/null 2>&1 || missing+=("Swift compiler (part of the Xcode command line tools):  xcode-select --install")
    fi
    local brew=""
    # On Apple Silicon, Homebrew's own place first: an Intel Homebrew in
    # /usr/local, earlier on the PATH, can't install Apple Silicon packages.
    if [[ $(uname -m) == arm64 && -x /opt/homebrew/bin/brew ]]; then brew=/opt/homebrew/bin/brew
    elif command -v brew >/dev/null 2>&1; then brew="$(command -v brew)"
    elif [[ -x /opt/homebrew/bin/brew ]]; then brew=/opt/homebrew/bin/brew
    elif [[ -x /usr/local/bin/brew ]]; then brew=/usr/local/bin/brew
    fi
    if [[ -z $brew ]]; then
        missing+=("Homebrew:  see https://brew.sh (one command, then follow what it prints)")
    else
        echo "Homebrew: $brew"
        echo "$brew" > "$STATE/brew"
    fi
    local py=""
    for c in python3 /usr/bin/python3; do
        if command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys; sys.exit(sys.version_info < (3, 9))' 2>/dev/null; then
            py="$(command -v "$c")"; break
        fi
    done
    if [[ -z $py ]]; then
        missing+=("Python 3.9 or newer:  comes with the Xcode command line tools (xcode-select --install), or brew install python")
    else
        echo "Python: $py ($("$py" --version 2>&1))"
        echo "$py" > "$STATE/python"
    fi
    if [[ ${#missing[@]} -gt 0 ]]; then
        echo
        echo "${C_YELLOW}Install these first, then run this again:${C_OFF}"
        for m in "${missing[@]}"; do echo "${C_YELLOW}  - $m${C_OFF}"; done
        return 1
    fi

    # The build tools the CI job installed with Homebrew.
    eval "$("$brew" shellenv)"
    local need=()
    for t in "${BREW_TOOLS[@]}"; do
        "$brew" list --formula "$t" >/dev/null 2>&1 || need+=("$t")
    done
    if [[ ${#need[@]} -gt 0 ]]; then
        echo "Installing with Homebrew: ${need[*]}"
        "$brew" install "${need[@]}"
    fi
    for t in meson ninja pkg-config nasm git curl; do
        command -v "$t" >/dev/null || { echo "error: $t not found after installing" >&2; return 1; }
    done
    echo "meson $(meson --version), ninja $(ninja --version), nasm $(nasm -v | awk '{print $3}')"
}

with_brew() {   # puts Homebrew's tools on PATH (each step is a fresh subshell)
    [[ -s "$STATE/brew" ]] && eval "$("$(cat "$STATE/brew")" shellenv)"
    return 0
}

# --- 2. Python tools -------------------------------------------------------------
VENV="$DEPS/venv"
python_tools() {
    local want="${PIP_PACKAGES[*]}"
    if [[ -x "$VENV/bin/python" && -f "$VENV/.packages" && "$(cat "$VENV/.packages")" == "$want" ]]; then
        echo "Up to date: $want"
    else
        rm -rf "${VENV:?}"
        "$(cat "$STATE/python")" -m venv "$VENV"
        "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check "${PIP_PACKAGES[0]}"   # pinned pip first
        "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check "${PIP_PACKAGES[@]}"
        echo "$want" > "$VENV/.packages"
    fi
    "$VENV/bin/cmake" --version | head -n1
}

# --- 3. Qt -------------------------------------------------------------------------
find_qt() {
    local d
    for d in "$DEPS/Qt/$QT_VERSION"/*/; do
        [[ -f "$d/lib/cmake/Qt6/Qt6Config.cmake" ]] && { echo "${d%/}"; return 0; }
    done
    return 1
}
qt() {
    if ! find_qt >/dev/null; then
        echo "Downloading Qt (about 1 GB unpacked; this takes a while once)..."
        # From deps/: aqt writes its log (aqtinstall.log) where it runs.
        (cd "$DEPS" && "$VENV/bin/aqt" install-qt --outputdir "$DEPS/Qt" mac desktop "$QT_VERSION" "$QT_ARCH")
    fi
    local dir
    dir="$(find_qt)" || { echo "error: no Qt6Config.cmake under $DEPS/Qt/$QT_VERSION" >&2; return 1; }
    echo "Qt: $dir"
    lipo -archs "$dir/lib/QtCore.framework/QtCore"
}

# --- 4. libmpv ---------------------------------------------------------------------
libmpv() {
    with_brew
    local archs=()
    for a in "${MAC_ARCHS[@]}"; do archs+=(--arch "$a"); done
    "$(from_src packaging/macos/build-libmpv.sh)" --out "$DEPS/macos" --min-macos "$MIN_MACOS" "${archs[@]}"
}

# --- 5. build and test ---------------------------------------------------------------
configure() {
    with_brew
    local archlist="${MAC_ARCHS[*]}"
    # Apple's command line tools are enough, without the Xcode app: Qt's
    # CMake files run xcodebuild (the "Can't determine Xcode version" stop)
    # only when Qt itself is built, never when an app like this one is
    # configured against an installed Qt (qtbase 6.10.1:
    # cmake/QtPublicAppleHelpers.cmake, called from QtBuildHelpers.cmake and
    # QtAutoDetectHelpers.cmake alone). So no switch for it here.
    "$VENV/bin/cmake" -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="$(find_qt)" \
        -DCMAKE_OSX_ARCHITECTURES="${archlist// /;}" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_MACOS" \
        -DMPV_DIR="$DEPS/macos/universal" \
        -DVP_UI_TESTS=ON
}
build() { with_brew; "$VENV/bin/cmake" --build "$BUILD"; }
# tst_window depends on keyboard focus, so it runs on Linux only (as in CI);
# the window-size test has its own step.
# ctest's own log (LastTest.log) and what it printed are kept for the
# summary's "not tested:" and "note:" lines (test_notes); old ones are
# deleted first, so they can never stand in for this run's. A run that
# failed only where the code fails on the owner's Mac without any change
# too passes (only_known_failures), and each of those failures is a note.
run_tests() {
    with_brew
    rm -f "$BUILD/Testing/Temporary/LastTest.log" "$STATE/ctest-output.txt" "$STATE/known-failures.txt"
    local rc=0
    "$VENV/bin/ctest" --test-dir "$BUILD" --output-on-failure -E '^tst_window' 2>&1 | tee "$STATE/ctest-output.txt" || rc=$?
    [[ $rc == 0 ]] || only_known_failures || return "$rc"
}
# only_known_failures: whether the ctest run that just failed failed only
# where the code fails on the owner's Mac without any change too
# (tests/known-failures-macos.txt, as the PC's build script does with its
# own list). scripts/local/known-failures.py, beside this script, decides
# from ctest's own log and what it printed, and writes one "known:" or
# "new:" line a failure into $STATE/known-failures.txt. A crash, a timeout, a
# test that ended early, and any failure not on the list count; so does a
# missing list or Python.
only_known_failures() {
    local list rc=0
    list="$(from_src tests/known-failures-macos.txt)"
    [[ -f $list && -x "$VENV/bin/python" ]] || return 1
    "$VENV/bin/python" -I "$ROOT/scripts/local/known-failures.py" --out "$STATE/known-failures.txt" "$list" \
        "$BUILD/Testing/Temporary/LastTest.log" "$STATE/ctest-output.txt" || rc=$?
    [[ -f "$STATE/known-failures.txt" ]] && cat "$STATE/known-failures.txt"
    [[ $rc == 0 ]] || return 1
    echo "Only failures that the code has on this Mac without any change too (tests/known-failures-macos.txt): not counted."
}

# --- 6. .dmg -------------------------------------------------------------------------
make_dmg() {
    with_brew
    local version
    version=$(sed -nE 's/^ +VERSION ([0-9.]+)$/\1/p' "$SRC/CMakeLists.txt" | head -n1)
    rm -rf "${STAGE:?}"
    rm -f "$DIST"/VideoPlayer-*-macos.dmg
    "$VENV/bin/cmake" --install "$BUILD" --prefix "$STAGE"
    VP_PYTHON="$(cat "$STATE/python")" \
        "$SRC/packaging/macos/make-dmg.sh" "$STAGE" "$DIST/VideoPlayer-$version-macos.dmg" \
        --min-macos "$MIN_MACOS" 2>&1 | tee "$DIST/macos-bundle-report.txt"
    return "${PIPESTATUS[0]}"
}

# --- 7. smoke test -------------------------------------------------------------------
# Its output is kept for the summary's "not tested:" line of the Finder-way
# open (packaging/macos/finder-open-test.sh), when it couldn't run. Code
# (--branch) whose smoke test doesn't have that check yet gets a line that
# says so.
smoke() {
    local dmgs=("$DIST"/VideoPlayer-*-macos.dmg) media=() m rc=0
    for m in "${SMOKE_MEDIA[@]}"; do media+=("$(from_src "$m")"); done
    rm -f "$STATE/smoke-output.txt"
    VP_PYTHON="$(cat "$STATE/python")" "$SRC/packaging/macos/smoke-test.sh" "${dmgs[0]}" "${media[@]}" 2>&1 | \
        tee "$STATE/smoke-output.txt" || rc=$?
    if [[ ! -f "$SRC/packaging/macos/finder-open-test.sh" ]]; then
        echo "not tested: open from Finder (open -a): the whole check (not in this code yet: the Finder-way open pull request)" | \
            tee -a "$STATE/smoke-output.txt"
    fi
    return "$rc"
}

# The app the checks below run: the one from the .dmg's bundle when this
# code makes one, else the app in the build folder.
app_bin() {
    if [[ -x "$STAGE/Video Player.app/Contents/MacOS/VideoPlayer" ]]; then
        echo "$STAGE/Video Player.app/Contents/MacOS/VideoPlayer"
    elif [[ -x "$BUILD/bin/VideoPlayer.app/Contents/MacOS/VideoPlayer" ]]; then
        echo "$BUILD/bin/VideoPlayer.app/Contents/MacOS/VideoPlayer"
    else
        echo "$BUILD/bin/VideoPlayer"   # (a build without an app bundle)
    fi
}

# run_app <seconds> <log> <app arguments...>: runs the app with mpv's log on,
# killed after <seconds>; prints how long it took; returns its exit code
# (124 when it was killed).
run_app() {
    local limit="$1" log="$2" py t0 pid waited=0 rc=0
    shift 2
    py="$(cat "$STATE/python")"
    t0=$("$py" -c 'import time; print(time.time())')
    # VP_SETTINGS_DIR: settings of its own, never those of your own copy.
    # VP_NO_SYSTEM_MEDIA_KEYS: the Mac's media keys and Now Playing stay with
    # the app you listen with (src/main.cpp).
    QT_FORCE_STDERR_LOGGING=1 VP_MPV_LOG=v VP_SETTINGS_DIR="$BUILD/decoding-settings" VP_NO_SYSTEM_MEDIA_KEYS=1 \
        "$(app_bin)" --exit-on-end --mpv-option ao=null "$@" >"$log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        if (( waited >= limit )); then
            kill -9 "$pid" 2>/dev/null || true
            echo "error: the app did not finish within $limit s" >> "$log"
            break
        fi
        sleep 1; waited=$((waited + 1))
    done
    wait "$pid" || rc=$?
    (( waited >= limit )) && rc=124
    "$py" -c "import time; print('%.1f' % (time.time() - $t0))"
    return "$rc"
}

# --- 8. hardware decoding and ProRes start-up time ------------------------------------
# Is Apple's hardware decoder (VideoToolbox) used for an ordinary H.264
# clip? Then a 1-second ProRes clip, timed from launch to the app's exit at
# the end. On GitHub's Mac that took about 30 s with the app's default
# hardware decoding: Apple's decoder failed twice before mpv fell back to
# software. Played twice, as two different files (a copy, then the clip
# itself): the app remembers a format whose hardware decoder failed only once
# two different files have failed, so "again" is the worst case a person
# meets. Then once with hardware decoding off, for comparison, and last a
# third file (a second copy), which should go straight to software if the
# app remembered ProRes. Each play's decoder and the app's own "hardware
# decoding of ..." lines go in the summary. Reported, not failed, unless the
# app can't play a clip; SLOW when the second or third play is over 6 s.
H264_CLIP=tests/data/h264_640x360.mp4
decoding() {
    local secs log label rc
    : > "$STATE/decoding"
    rm -rf "${BUILD:?}/decoding-settings"   # nothing remembered from an earlier run

    log="$DIST/hwdec-h264.log"
    rc=0; secs="$(run_app 120 "$log" "$(from_src "$H264_CLIP")")" || rc=$?
    grep -iE 'Using (software|hardware) decoding|Trying hardware' "$log" | head -n 4 || true
    [[ $rc == 0 ]] || { echo "error: the app could not play the H.264 clip (exit code $rc); log: $log" >&2; return 1; }
    local hw
    hw="$(grep -oE 'Using hardware decoding \([a-z0-9_-]+\)' "$log" | head -n1 | sed -E 's/.*\((.*)\)/\1/' || true)"
    echo "H.264: ${hw:-software} decoding, ${secs} s"
    echo "hw ${hw:-none}" >> "$STATE/decoding"

    # Copies are other files to the app (it tells files apart by their real
    # path, so a link to the clip would not do).
    local prores_copy="$BUILD/decoding-prores-copy.mov" prores_third="$BUILD/decoding-prores-third.mov"
    cp "$(from_src "$PRORES_CLIP")" "$prores_copy"
    cp "$(from_src "$PRORES_CLIP")" "$prores_third"
    local said=""
    # hwdec-off before the third file: with hardware decoding off the app
    # notes nothing, so the third file still meets what the first two left.
    for label in first again hwdec-off third; do
        log="$DIST/prores-$label.log"
        rc=0
        if [[ $label == hwdec-off ]]; then
            secs="$(run_app 120 "$log" --mpv-option hwdec=no "$(from_src "$PRORES_CLIP")")" || rc=$?
        elif [[ $label == first ]]; then
            secs="$(run_app 120 "$log" "$prores_copy")" || rc=$?
        elif [[ $label == third ]]; then
            secs="$(run_app 120 "$log" "$prores_third")" || rc=$?
        else
            secs="$(run_app 120 "$log" "$(from_src "$PRORES_CLIP")")" || rc=$?
        fi
        grep -iE 'Using (software|hardware) decoding|Trying hardware|Looking at hwdec|vt decoder|videotoolbox.*(fail|error)|fall(ing)? ?back|\[player\] (hardware decoding|video decoder)' "$log" | head -n 10 || true
        echo "ProRes 1 s clip, $label: ${secs} s (exit code $rc)"
        [[ $label == third ]] || echo "$label $secs" >> "$STATE/decoding"
        [[ $rc == 0 ]] || { echo "error: the app could not play the ProRes clip ($label); log: $log" >&2; return 1; }
        [[ $label == hwdec-off ]] && continue
        said="$said${said:+; }$label: $(prores_said "$log")"
    done
    # After the four lines above, which the summary reads in that order.
    echo "third $secs" >> "$STATE/decoding"
    echo "player $said" >> "$STATE/decoding"
}

# prores_said <log>: the decoder the app named, then what its own "hardware
# decoding of ..." line said, if any, and whether mpv tried hardware at all.
prores_said() {
    local log="$1" decoder note
    decoder="$(grep -oE '\[player\] video decoder: .*' "$log" | head -n1 | sed -E 's/.*video decoder: //' || true)"
    if grep -q '\[player\] hardware decoding of .* failed on this computer' "$log"; then
        note="remembered, software from now on"
    elif grep -q '\[player\] hardware decoding of .* failed on this file' "$log"; then
        note="first failure noted"
    elif grep -q 'Looking at hwdec' "$log"; then
        note="hardware tried"
    else
        note="hardware not tried"
    fi
    echo "${decoder:-no decoder line}, $note"
}

# --- 8b. quitting while a file's length is still counted -----------------------------
# The app from the .dmg's bundle plays an MP3 whose frames take 23 s to count
# (VP_TEST_COUNT_PAUSE_US makes each of its 462 frames wait 50 ms, as a slow
# drive would), the file ends after 5 s, and the app quits. It must exit
# within 5 s of the file's end, with exit code 0, and say that it stopped the
# count because the player closed. Before pull request #124 its exit waited
# for the count (about 17 s here). tests/tools/quit_during_count.py does it
# and explains the limit; Linux CI runs the same script (app_quit_during_count).
# An app from before pull request #134 (a stale bundle) has no such pause: the
# script names that first ("this app is too old for this step"), before the
# exit code and the timing, so such a run never reads as a broken quit.
QUIT_CLIP=tests/data/vbr_noxing.mp3
quit_during_count() {
    rm -rf "${BUILD:?}/quit-during-count"
    "$(cat "$STATE/python")" -I "$(from_src tests/tools/quit_during_count.py)" --app "$(app_bin)" \
        --file "$(from_src "$QUIT_CLIP")" --work "$BUILD/quit-during-count"
}

# --- 9. window-size test -------------------------------------------------------------
# The window-size rules (kept size, Fit button) in real windows on this Mac's
# desktop, with the menu bar and the Dock. It crashed once on GitHub's Mac
# and the cause was never found, so a crash here prints the crash report and
# a backtrace from a second run under lldb, and keeps both in dist/.
LLDB_LIMIT=${VP_LLDB_LIMIT:-600}   # seconds for the run under lldb
window_size() {
    local bin="$BUILD/bin/tst_window_size" status=0 started f
    echo "${C_YELLOW}Windows open, play short clips and resize themselves for about half a minute.${C_OFF}"
    echo "${C_YELLOW}Please don't touch the mouse or keyboard until it ends.${C_OFF}"
    started="$(date +%s)"
    # Its output is kept for the summary's "not tested:" lines (test_notes).
    rm -f "$STATE/window-size-output.txt"
    VP_REQUIRE_PIXELS=1 QTEST_FUNCTION_TIMEOUT=60000 "$bin" 2>&1 | tee "$STATE/window-size-output.txt" || status=$?
    [[ $status -eq 0 ]] && return 0
    echo "error: tst_window_size exited with code $status"
    sleep 5   # macOS writes its crash report shortly after
    for f in "$HOME"/Library/Logs/DiagnosticReports/tst_window_size*; do
        [[ -e $f ]] || continue
        [[ $(stat -f %m "$f") -ge $started ]] || continue
        echo "== crash report: $f"
        cat "$f"
        cp "$f" "$DIST/"
    done
    echo "== again under lldb (backtrace of every thread if it crashes)"
    echo "(If macOS asks for your password to let lldb attach, type it: developer"
    echo " mode is off on this Mac. Or press Cancel: then only the backtrace is missing.)"
    # With a time limit: if nobody answers macOS's password box for the
    # debugger, the run must still end and write its summary.
    local lldb_out="$DIST/tst_window_size-lldb.txt" lpid waited=0
    VP_REQUIRE_PIXELS=1 QTEST_FUNCTION_TIMEOUT=60000 \
        lldb --batch -o run -k "thread backtrace all" -k "quit 1" -- "$bin" >"$lldb_out" 2>&1 </dev/null &
    lpid=$!
    while kill -0 "$lpid" 2>/dev/null; do
        if (( waited >= LLDB_LIMIT )); then
            kill -9 "$lpid" 2>/dev/null || true
            pkill -9 -x tst_window_size 2>/dev/null || true
            echo "error: lldb did not finish within $LLDB_LIMIT s (a password box for the debugger may have been waiting); stopped it" >> "$lldb_out"
            break
        fi
        sleep 1; waited=$((waited + 1))
    done
    wait "$lpid" 2>/dev/null || true
    cat "$lldb_out"
    return 1
}

# --- 10. 4K decoding: which decoder, how much processor ---------------------------------
# Big 4K films must play smoothly without the processor running flat out:
# Apple's hardware decoder should take them. Two 4K clips (HEVC 10-bit, AV1),
# 20 s each, made once and kept in build/decoding-clips; each played with
# the app's settings, then with hardware decoding off, for comparison. Then
# 4K at 60 frames a second (HEVC 10-bit) and 1080p at 120 (H.264), 10 s
# each, played once: do the heaviest videos play without dropped frames (a
# MacBook Pro's 120 Hz screen shows all 120)? Reported, not judged, unless
# the app can't play a clip to the end. (AV1 needs an M3 or newer chip for
# hardware decoding.)
need_ffmpeg() {
    with_brew
    if ! command -v ffmpeg >/dev/null; then
        echo "Installing FFmpeg with Homebrew (for making the sample clips)..."
        "$(cat "$STATE/brew")" install ffmpeg
    fi
}
decoding_4k() {
    need_ffmpeg
    echo "${C_YELLOW}Video windows open and play 4K and 120 fps clips for about four minutes.${C_OFF}"
    "$VENV/bin/python" "$SRC/tests/formats/measure_decoding.py" --app "$(app_bin)" \
        --work "$BUILD/decoding-clips" --out "$DIST/decoding-4k" --seconds 20 \
        --label "macOS (this Mac)"
}

# --- 10b. VR flat view: speed ------------------------------------------------------------
# The flat VR view (docs/vr.md) makes each frame again in the processor, and
# each turn (J, L, I, K) builds its tables again. The heaviest VR film there
# is, the project's own clip (8K VR180 side by side, 60 fps HEVC 10-bit, made
# once and kept in build/vr-clips), played with the view on: the layout the
# app found, the decoder, frames drawn a second, dropped frames, and the time
# a turn takes. Reported, not judged, unless the app can't play it in its
# flat view. The tool plays only its own clip: never one of the owner's
# videos. Its player has quit, or been ended by its process id, and is gone
# before the tool exits.
vr_speed() {
    need_ffmpeg
    echo "${C_YELLOW}A video window opens and plays an 8K VR clip for about a minute (making the clip first takes a few minutes, once).${C_OFF}"
    "$VENV/bin/python" "$SRC/tests/formats/measure_vr.py" --app "$(app_bin)" \
        --work "$BUILD/vr-clips" --out "$DIST/vr-speed" --label "macOS (this Mac)"
}

# --- 11. format test -----------------------------------------------------------------
# The clips ask for some encoders by name that Homebrew's plain ffmpeg leaves
# out (libvorbis, libtheora and libspeex, in ffmpeg 9.1): with it, 4 formats
# can't be made and the format test fails. Those 4 formats stay in the test:
# this step finds, or makes, an FFmpeg that has every encoder the clips need
# (generate_clips.py --check-encoders says which), the first of:
#   1. $VP_FFMPEG, when it is set (then that one only);
#   2. ffmpeg on the PATH;
#   3. Homebrew's ffmpeg-full (keg-only, so never on the PATH by itself);
#   4. deps/ffmpeg-clips, which an earlier run of this script built.
# With none of them: on an Apple Silicon Mac with macOS 15 or later, where
# Homebrew has ffmpeg-full and every package it needs ready-made (about 100
# packages), it installs ffmpeg-full. On macOS 13/14, where
# Homebrew would compile most of those packages from source (hours), it
# builds FFmpeg (CLIP_FFMPEG_VER) itself, once, into deps/ffmpeg-clips: the
# same source as Homebrew's ffmpeg (checked by SHA-256), the same codec
# libraries from Homebrew, plus libvorbis, theora and speex (small, and
# ready-made for those Macs too). 5-20 minutes, once.
CLIP_FFMPEG_VER=9.1
CLIP_FFMPEG_SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433   # = homebrew-core's ffmpeg.rb 9.1
CLIP_FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-$CLIP_FFMPEG_VER.tar.xz"
CLIP_FFMPEG_LIBS=(x264 x265 libvpx svt-av1 opus lame libvorbis theora speex)
CLIP_FFMPEG_DIR="$DEPS/ffmpeg-clips"

# has_clip_encoders <generate_clips.py> <ffmpeg>: 0 when that FFmpeg has every
# encoder the clips need; else prints what is missing.
has_clip_encoders() { "$VENV/bin/python" "$1" --check-encoders --ffmpeg "$2" 2>&1; }

# Does Homebrew have ffmpeg-full ready-made for this Mac? Its bottles (and
# those of its ~100 dependencies) are made for Apple Silicon on macOS 15 and
# later only.
ffmpeg_full_ready_made() {
    local major
    major="$(sw_vers -productVersion 2>/dev/null | cut -d. -f1)"
    [[ $(uname -m) == arm64 && ${major:-0} -ge 15 ]]
}

build_clip_ffmpeg() {
    local brew prefix f need=() tarball src="$DEPS/ffmpeg-clips-src" work="$DEPS/ffmpeg-clips-build" jobs got
    brew="$(cat "$STATE/brew")"
    prefix="$("$brew" --prefix)"
    # The source first, checked by its SHA-256 before anything is installed
    # or built: a wrong download, or a wrong pin, stops here at once.
    mkdir -p "$src" || return 1
    tarball="$src/ffmpeg-$CLIP_FFMPEG_VER.tar.xz"
    if [[ ! -f $tarball || "$(shasum -a 256 "$tarball" | cut -d' ' -f1)" != "$CLIP_FFMPEG_SHA256" ]]; then
        echo "Downloading $CLIP_FFMPEG_URL"
        if ! curl -fL --retry 4 --retry-delay 5 -o "$tarball.part" "$CLIP_FFMPEG_URL"; then
            rm -f "$tarball.part"
            echo "error: could not download $CLIP_FFMPEG_URL (see curl's message above); nothing was built" >&2
            return 1
        fi
        got="$(shasum -a 256 "$tarball.part" | cut -d' ' -f1)"
        if [[ $got != "$CLIP_FFMPEG_SHA256" ]]; then
            rm -f "$tarball.part"
            echo "error: the downloaded ffmpeg-$CLIP_FFMPEG_VER.tar.xz is not the file this script expects, so nothing was built." >&2
            echo "  Its SHA-256 is $got;" >&2
            echo "  the pin (CLIP_FFMPEG_SHA256 in scripts/local/build-macos.sh, the same as Homebrew's ffmpeg $CLIP_FFMPEG_VER) is $CLIP_FFMPEG_SHA256." >&2
            echo "  The download was cut or changed on the way, or the pin is wrong. Run this script again once;" >&2
            echo "  if it says this again, don't change the pin yourself: show this message to whoever maintains the project." >&2
            return 1
        fi
        mv "$tarball.part" "$tarball" || return 1
    fi
    for f in "${CLIP_FFMPEG_LIBS[@]}"; do
        "$brew" list --formula "$f" >/dev/null 2>&1 || need+=("$f")
    done
    if [[ ${#need[@]} -gt 0 ]]; then
        echo "Installing with Homebrew (codec libraries for FFmpeg): ${need[*]}"
        "$brew" install "${need[@]}" || return 1
    fi
    # (Called where set -e is off, so each step says itself when it fails.)
    rm -rf "${work:?}" "${CLIP_FFMPEG_DIR:?}"
    mkdir -p "$work" || return 1
    tar -xJf "$tarball" -C "$work" --strip-components 1 || return 1
    jobs="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
    echo "Building FFmpeg $CLIP_FFMPEG_VER for the sample clips (once; 5-20 minutes)..."
    # Homebrew's ffmpeg formula's options, plus the three encoders. FFmpeg's
    # own headers and libraries come before Homebrew's (its build puts its
    # own folders first), so an installed Homebrew FFmpeg doesn't mix in.
    (cd "$work" && PKG_CONFIG_PATH="$prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}" ./configure \
        --prefix="$CLIP_FFMPEG_DIR" --enable-gpl --enable-version3 \
        --disable-doc --disable-ffplay --disable-ffprobe --disable-debug \
        --disable-libxcb --disable-xlib \
        --extra-cflags="-I$prefix/include" --extra-ldflags="-L$prefix/lib" \
        --enable-libx264 --enable-libx265 --enable-libvpx --enable-libsvtav1 \
        --enable-libopus --enable-libmp3lame \
        --enable-libvorbis --enable-libtheora --enable-libspeex) || { tail -n 40 "$work/ffbuild/config.log" 2>/dev/null; return 1; }
    make -C "$work" -j "$jobs" >"$work/make.log" 2>&1 || { tail -n 40 "$work/make.log"; return 1; }
    make -C "$work" install >/dev/null || return 1
    rm -rf "${work:?}"
}

# clip_ffmpeg <generate_clips.py>: prints the path of an FFmpeg that can make
# every clip (everything else goes to stderr); fails, naming the fix, if
# there is none and none could be installed or built.
clip_ffmpeg() {
    local gen="$1" brew c out=""
    brew="$(cat "$STATE/brew")"
    if [[ -n ${VP_FFMPEG:-} ]]; then
        if out="$(has_clip_encoders "$gen" "$VP_FFMPEG")"; then echo "$VP_FFMPEG"; return 0; fi
        echo "error: VP_FFMPEG=$VP_FFMPEG can't make every sample clip: $out" >&2
        return 1
    fi
    local cands=()
    c="$(command -v ffmpeg || true)"
    [[ -n $c ]] && cands+=("$c")
    c="$("$brew" --prefix ffmpeg-full 2>/dev/null || true)"
    [[ -n $c ]] && cands+=("$c/bin/ffmpeg")
    cands+=("$CLIP_FFMPEG_DIR/bin/ffmpeg")
    for c in "${cands[@]}"; do
        [[ -x $c ]] || continue
        if out="$(has_clip_encoders "$gen" "$c")"; then echo "$c"; return 0; fi
        echo "Not this FFmpeg for the sample clips: $c ($out)" >&2
    done
    if ffmpeg_full_ready_made; then
        echo "Installing Homebrew's ffmpeg-full (ready-made for this Mac; plain ffmpeg has no Vorbis, Theora or Speex encoder)..." >&2
        "$brew" install ffmpeg-full >&2 || true   # judged by the check below
        c="$("$brew" --prefix ffmpeg-full)/bin/ffmpeg"
    else
        build_clip_ffmpeg >&2 || true             # judged by the check below
        c="$CLIP_FFMPEG_DIR/bin/ffmpeg"
    fi
    if [[ -x $c ]] && out="$(has_clip_encoders "$gen" "$c")"; then echo "$c"; return 0; fi
    [[ -x $c ]] || out="$c is not there"
    {
        echo "error: no FFmpeg on this Mac can make every sample clip of the format test ($out)."
        echo "  Homebrew's plain ffmpeg has no Vorbis, Theora or Speex encoder, and the format test needs all three."
        if ffmpeg_full_ready_made; then
            echo "  Fix: run  $brew install ffmpeg-full  and look at what it says, then run this script again."
        else
            echo "  On this Mac the script builds such an FFmpeg itself, into deps/ffmpeg-clips; the lines above"
            echo "  show where that stopped. It needs  $brew install ${CLIP_FFMPEG_LIBS[*]}"
            echo "  and a download from ffmpeg.org. Fix what stopped it, then run this script again."
            echo "  Or: $brew install ffmpeg-full (on this Mac Homebrew compiles it and ~60-100 packages: hours)."
        fi
    } >&2
    return 1
}

formats() {
    with_brew
    local clips="$BUILD/format-clips" gen="$SRC/tests/formats/generate_clips.py" check ff stamp
    # The check needs a generate_clips.py that knows --check-encoders: a
    # branch from before it is checked with this folder's copy.
    check="$gen"
    grep -q -- '--check-encoders' "$check" || check="$ROOT/tests/formats/generate_clips.py"
    ff="$(clip_ffmpeg "$check")"
    echo "FFmpeg for the sample clips: $ff"
    # The clips are made again when the clip maker or the FFmpeg changes, so
    # a set made by another FFmpeg (or one that stopped half-way) is never kept.
    stamp="$(shasum -a 256 "$gen" | cut -d' ' -f1) $ff $("$ff" -hide_banner -version 2>&1 | sed -n 1p)"
    if [[ ! -f "$clips/manifest.json" || "$(cat "$clips/.generator" 2>/dev/null)" != "$stamp" ]]; then
        rm -rf "${clips:?}"
        "$VENV/bin/python" "$gen" "$clips" --ffmpeg "$ff"
        echo "$stamp" > "$clips/.generator"
    fi
    rm -rf "${DIST:?}/format-results"
    "$VENV/bin/python" "$SRC/tests/formats/play_clips.py" --app "$(app_bin)" \
        --clips "$clips" --out "$DIST/format-results" --label "macOS (this Mac)"
    echo "Results: $DIST/format-results"
}

# --- summary -------------------------------------------------------------------------
# The run ends in a summary: on the screen, in dist/local-build-summary.txt
# beside the log, and on the clipboard, so the person pastes it back in one
# go. It is defined here, before the steps run, so that a run that stops
# early (Ctrl+C, its Terminal window closed, a stop from the program that
# started it, an error in this script) still saves, copies and shows what it
# has, and says plainly that it stopped and where (the traps under "# --- run").
SUMMARY="$DIST/local-build-summary.txt"
CURRENT_STEP=""   # the step running now (step), for a run that stops in it
STEP_START=0
FINISHED=0        # finish_run has run

# why_lines <i>: the "why:" lines under step i's FAIL line, from what the step
# printed (step_cause); every FAIL line gets at least one.
why_lines() {
    local i="$1" why=""
    [[ ${RESULTS[$i]} == FAIL* ]] || return 0
    if [[ -n ${OUTPUTS[$i]} && -f ${OUTPUTS[$i]} ]]; then
        why="$(step_cause "${OUTPUTS[$i]}" "${CODES[$i]}" "${RESULTS[$i]}" 2>/dev/null)"
    fi
    [[ -n $why ]] || why="no reason found (exit code ${CODES[$i]:-?}): see the lines above 'FAILED: ${STEPS[$i]}' in $LOG"
    printf '%s\n' "$why" | sed 's/^/    why: /'
}
# note_lines <i>: step i's "not tested:" and "note:" lines (test_notes),
# indented like the why: lines.
note_lines() { [[ -n ${NOTES[$1]:-} ]] && printf '%s\n' "${NOTES[$1]}" | sed 's/^/    /'; return 0; }

# forget_stage_app: the copy of the app in stage/ has the installed app's ID
# (the build folder's has its own: src/CMakeLists.txt), and macOS took note
# of it as the checks opened it: Finder's "Open With" listed it, and a video
# could open in it rather than in the installed app. Out of macOS's list
# again, also when the run stops early.
forget_stage_app() {
    local lsregister=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
    [[ -x $lsregister && -n ${STAGE:-} && -d "$STAGE/Video Player.app" ]] && "$lsregister" -u "$STAGE/Video Player.app" 2>/dev/null
    return 0
}

# wait_at_most <seconds> <pid>: waits for that background process, and
# stops it after that long; returns its exit code, or 124 if it was stopped.
wait_at_most() {
    local n=0
    while kill -0 "$2" 2>/dev/null; do
        # KILL: on a stopped run its TERM is ignored (stop_run), and inherited so
        if (( n >= $1 * 10 )); then kill -KILL "$2" 2>/dev/null; wait "$2" 2>/dev/null; return 124; fi
        sleep 0.1
        n=$((n + 1))
    done
    wait "$2"
}

# copy_summary <file>: puts the file's text on the clipboard (pbcopy, as
# UTF-8 text) and reads it back (pbpaste) to be sure. Each gets 5 s, as
# either can wait for ever where no window server answers. Prints why not
# and returns 1 when the clipboard doesn't hold the text; a failed copy
# never fails the run.
copy_summary() {
    local back="$STATE/clipboard-check.txt"
    if ! command -v pbcopy >/dev/null 2>&1 || ! command -v pbpaste >/dev/null 2>&1; then
        echo "no pbcopy or pbpaste here"; return 1
    fi
    LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 pbcopy < "$1" > /dev/null 2>&1 8>&- &
    wait_at_most 5 $! || { echo "pbcopy failed or didn't answer"; return 1; }
    LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 pbpaste > "$back" 2>/dev/null 8>&- &
    wait_at_most 5 $! || { echo "pbpaste failed or didn't answer"; return 1; }
    cmp -s "$1" "$back" || { echo "the clipboard didn't hold the summary when read back"; return 1; }
    rm -f "$back"
}

# finish_run [<how the run stopped>]: shows the summary, saves it beside the
# log and copies it, and says so. With a reason, the run stopped before its
# end: the verdict is FAIL, the first line says why, and the step it stopped
# in shows as STOPPED.
finish_run() {
    # From here on Ctrl+C or a stop can't cut the summary short: it ends on
    # its own within seconds (the clipboard tools get 5 s each). Its programs
    # ignore them too, so wait_at_most ends them with KILL.
    trap '' INT TERM HUP
    set +u   # bash 3.2 calls an empty array unbound, and a run can stop before its first step ends
    FINISHED=1
    local stopped="${1:-}" i r c s w=0 verdict=PASS shown_log="$LOG"
    forget_stage_app
    [[ -n $stopped ]] && FAILED=1
    [[ $FAILED == 1 ]] && verdict=FAIL
    local head="$verdict"
    [[ -n $stopped ]] && head="FAIL (the run stopped before its end: $stopped)"
    local stop_line=""
    # The log's path with the home folder as ~ (no user name in a pasted summary).
    [[ -n ${HOME:-} && $HOME != / && $LOG == "${HOME%/}"/* ]] && shown_log="~/${LOG#"${HOME%/}"/}"
    if [[ -n $stopped && -n $CURRENT_STEP ]]; then
        stop_line="$CURRENT_STEP"
        (( ${#stop_line} > w )) && w=${#stop_line}
    fi
    WHY=()
    for i in "${!STEPS[@]}"; do WHY[$i]="$(why_lines "$i")"; done
    # UNTESTED: some test didn't run.
    UNTESTED=0
    for i in "${!STEPS[@]}"; do [[ ${NOTES[$i]:-} == *"not tested: "* ]] && UNTESTED=1; done
    for s in "${STEPS[@]}"; do (( ${#s} > w )) && w=${#s}; done
    local stopped_result="STOPPED after $((SECONDS - STEP_START)) s: the steps after it did not run"

    # The file first: on a run that stops, it matters most.
    {
        echo "Video Player local build: $head"
        [[ $UNTESTED == 1 ]] && echo "Some tests did not run on this Mac: see the \"not tested:\" lines below. They were not tested, not passed."
        echo "macOS: $(sw_vers -productVersion) ($(uname -m)), $(sysctl -n machdep.cpu.brand_string 2>/dev/null)"
        if [[ -n $BRANCH ]]; then
            echo "Code: branch $BRANCH, $(git -C "$SRC" log -1 --format='%h %s' 2>/dev/null)"
        else
            echo "Code: $(git -C "$SRC" rev-parse --abbrev-ref HEAD 2>/dev/null), $(git -C "$SRC" log -1 --format='%h %s' 2>/dev/null)"
        fi
        echo "Version: $(sed -n 's/^ *VERSION \([0-9][0-9.]*\).*/\1/p' "$SRC/CMakeLists.txt" 2>/dev/null | head -n1)"
        echo "Date: $(date '+%Y-%m-%d %H:%M')"
        echo
        for i in "${!STEPS[@]}"; do
            printf '%-*s  %s\n' "$w" "${STEPS[$i]}" "${RESULTS[$i]}"
            [[ -n ${WHY[$i]} ]] && printf '%s\n' "${WHY[$i]}"
            note_lines "$i"
        done
        [[ -n $stop_line ]] && printf '%-*s  %s\n' "$w" "$stop_line" "$stopped_result"
        echo "Total time: $(( (SECONDS - STARTED_ALL + 30) / 60 )) min"
        echo "Full log: $shown_log"
    } > "$SUMMARY"
    local copied=ok why
    if ! why="$(copy_summary "$SUMMARY")"; then copied="${why:-no reason given}"; fi

    printf '\n%s=== Summary%s\n' "$C_CYAN" "$C_OFF"
    for i in "${!STEPS[@]}"; do
        r="${RESULTS[$i]}"
        case "$r" in PASS*) c=$C_GREEN ;; FAIL*) c=$C_RED ;; *) c=$C_YELLOW ;; esac
        printf '  %s%-*s  %s%s\n' "$c" "$w" "${STEPS[$i]}" "$r" "$C_OFF"
        [[ -n ${WHY[$i]} ]] && printf '%s\n' "${WHY[$i]}" | sed 's/^/  /'
        [[ -n ${NOTES[$i]:-} ]] && note_lines "$i" | sed 's/^/  /'
    done
    [[ -n $stop_line ]] && printf '  %s%-*s  %s%s\n' "$C_RED" "$w" "$stop_line" "$stopped_result" "$C_OFF"
    echo "  Total time: $(( (SECONDS - STARTED_ALL + 30) / 60 )) min"
    local -a dmgs
    dmgs=("$DIST"/VideoPlayer-*-macos.dmg)
    [[ -f ${dmgs[0]} ]] && echo "  Disk image: ${dmgs[0]}"
    echo "  Log:        $LOG"
    echo
    if [[ $FAILED == 1 ]]; then echo "${C_RED}${head}${C_OFF}"; else echo "${C_GREEN}PASS${C_OFF}"; fi
    [[ $UNTESTED == 1 ]] && echo "${C_YELLOW}Some tests did not run on this Mac: see the \"not tested:\" lines above. They were not tested, not passed.${C_OFF}"
    echo "Summary to paste: $SUMMARY"
    if [[ $copied == ok ]]; then
        echo "The summary is on the clipboard: paste it into your message (it is in the file above too)."
    else
        echo "${C_YELLOW}The summary could not be put on the clipboard ($copied): copy it from the file above.${C_OFF}"
    fi
    return 0
}

# stop_run <how it stopped> <exit code>: a signal's trap (see "# --- run").
# What this script prints goes through tee into the log, and Ctrl+C stops
# tee too, so the summary goes to the screen this script started with (fd 8)
# and is added to the log by a tee of its own.
stop_run() {
    trap '' INT TERM HUP PIPE
    if [[ $FINISHED != 1 ]]; then
        FINISHED=1   # finish_run runs in a pipeline's subshell here
        printf '\n%sSTOPPED: %s%s\n' "$C_RED" "$1" "$C_OFF" >> "$LOG" 2>/dev/null
        finish_run "$1" 2>&1 | tee -a "$LOG" >&8 2>/dev/null
    fi
    exit "$2"
}
# on_exit <exit code>: the run ended without its summary (an error in this
# script, as an unset variable under set -u): it still gets one.
on_exit() {
    [[ $FINISHED == 1 ]] && return
    FINISHED=1
    trap '' INT TERM HUP PIPE
    finish_run "this script stopped on an error (exit code $1): see the end of the log" 2>&1 | tee -a "$LOG" >&8 2>/dev/null
}
# --- end of summary ------------------------------------------------------------------

# --- run ---------------------------------------------------------------------------
# A run that stops early still saves, copies and shows its summary
# (finish_run): on Ctrl+C, its Terminal window closed, a stop from the
# program that started it, or an error in this script. (A TERM sent to this
# script alone, not to its whole group, takes effect when the step's running
# command ends: bash runs a trap only between commands.)
trap 'stop_run "interrupted (Ctrl+C)" 130' INT
trap 'stop_run "stopped by the program that started it (TERM)" 143' TERM
trap 'stop_run "its Terminal window was closed" 129' HUP
trap 'on_exit $?' EXIT
# Ctrl+C or a stop of the whole run also stops tee: then this script's own
# next line to the screen (bash's "Terminated" note, say) would end it at
# once, by SIGPIPE, before its trap. A trap that does nothing lets it go on
# (only this shell: its programs get SIGPIPE as usual).
trap ':' PIPE
[[ -n $BRANCH ]] && step "Get branch $BRANCH" get_branch
step "Check the tools" check_tools
step "Python tools (aqtinstall, CMake)" python_tools
step "Qt $QT_VERSION ($QT_ARCH)" qt
step "libmpv for macOS $MIN_MACOS+ (${MAC_ARCHS[*]}, from source)" libmpv
step "Configure (CMake)" configure
step "Build" build
# A check, not a step: one test that fails on this desktop (a macOS
# permission box left unanswered, a busy machine) must not stop the disk
# image, the smoke test and the other checks from running.
step "Tests (ctest)" run_tests check
# Whatever it gave: each test that didn't run, and why, as "not tested:".
# tst_window and the window-size test's runs at Linux's display scalings
# never run here (run_tests' -E '^tst_window' leaves them out, and ctest
# doesn't list what -E left out), so they are named too. And each known
# failure that was not counted, as a "note:".
if [[ ${RESULTS[${#RESULTS[@]} - 1]} != "NOT RUN" ]]; then
    NOTES[${#STEPS[@]} - 1]="$(printf '%s\n' "not tested: tst_window: the whole test (left out on a Mac: it needs the keyboard's focus; Linux CI runs it)" \
        "not tested: tst_window_size_at_1.25x, 1.5x, 1.75x, 2x: the whole test (left out on a Mac: they set Qt's scaling and read the screen's pixels; Linux CI runs them, and the window-size step runs the test at this Mac's own scaling)"
        test_notes "$BUILD/Testing/Temporary/LastTest.log" "$STATE/ctest-output.txt"
        if [[ ${RESULTS[${#RESULTS[@]} - 1]} == PASS* && -f "$STATE/known-failures.txt" ]]; then
            sed -n 's/^known: \([^ ]*\) \(.*\)$/note: \1: \2 failed, a known failure on this Mac (not counted)/p' "$STATE/known-failures.txt"
        fi)"
fi

if [[ -x "$SRC/packaging/macos/make-dmg.sh" && -f "$SRC/cmake/Packaging.cmake" ]]; then
    step "Make the .dmg" make_dmg
    step "Smoke test (install the .dmg, play 5 files, open one as Finder)" smoke check
    # The Finder-way open's "not tested:" line, when it couldn't run.
    [[ ${RESULTS[${#RESULTS[@]} - 1]} == "NOT RUN" ]] || \
        NOTES[${#STEPS[@]} - 1]="$(grep '^not tested: ' "$STATE/smoke-output.txt" 2>/dev/null)"
else
    rm -rf "${STAGE:?}"   # no app from an earlier run may stand in for this one
    skip "Make the .dmg" "this code has no Mac packaging yet"
    skip "Smoke test (install the .dmg, play 5 files, open one as Finder)" "no .dmg"
fi

step "Decoding: hardware, ProRes start-up time" decoding check
if [[ ${RESULTS[${#RESULTS[@]} - 1]} == PASS* && -s "$STATE/decoding" ]]; then
    { read -r _ hw; read -r _ t_first; read -r _ t_again; read -r _ t_nohw; read -r _ t_third; read -r _ said; } < "$STATE/decoding"
    if [[ $hw == none ]]; then hwtext="H.264 in software (no hardware decoding)"; else hwtext="H.264 in hardware ($hw)"; fi
    times="ProRes 1 s clip: first $t_first s, again $t_again s, hardware decoding off $t_nohw s, third file $t_third s; app said: $said"
    if awk -v a="$t_again" -v b="$t_third" 'BEGIN { exit !(a > 6 || b > 6) }'; then
        set_last "SLOW: $hwtext; $times"
    else
        set_last "PASS: $hwtext; $times"
    fi
fi

# Only code that has the count's test pause (VP_TEST_COUNT_PAUSE_US): without
# it the small sample counts too fast to quit during.
if grep -q VP_TEST_COUNT_PAUSE_US "$SRC/src/main.cpp" 2>/dev/null; then
    step "Quit at once while it still counts a file's length" quit_during_count check
else
    skip "Quit at once while it still counts a file's length" "not in this code yet: the quit-during-count pull request"
fi

if [[ -x "$BUILD/bin/tst_window_size" ]]; then
    step "Window-size test on the desktop" window_size check
    [[ ${RESULTS[${#RESULTS[@]} - 1]} == "NOT RUN" ]] || \
        NOTES[${#STEPS[@]} - 1]="$(test_notes "$STATE/window-size-output.txt" --name tst_window_size)"
else
    skip "Window-size test on the desktop" "not in this code yet: the window-size pull request"
fi

if [[ -f "$SRC/tests/formats/measure_decoding.py" ]]; then
    step "4K decoding: decoder and processor use" decoding_4k check
    [[ -s "$DIST/decoding-4k/summary.txt" ]] && \
        set_last "${RESULTS[${#RESULTS[@]} - 1]}: $(head -n1 "$DIST/decoding-4k/summary.txt") (details: dist/decoding-4k/decoding.md)"
else
    skip "4K decoding: decoder and processor use" "not in this code yet: the hardware decoding pull request"
fi

if [[ -f "$SRC/tests/formats/measure_vr.py" ]]; then
    step "VR flat view: speed" vr_speed check
    [[ -s "$DIST/vr-speed/summary.txt" ]] && \
        set_last "${RESULTS[${#RESULTS[@]} - 1]}: $(head -n1 "$DIST/vr-speed/summary.txt") (details: dist/vr-speed/vr-speed.md)"
else
    skip "VR flat view: speed" "not in this code yet: the VR speed pull request"
fi

if [[ $FORMATS == 0 ]]; then
    skip "Format test (~100 clips)" "--skip-formats"
elif [[ ! -f "$SRC/tests/formats/play_clips.py" ]]; then
    skip "Format test (~100 clips)" "not in this code yet: the format test pull request"
else
    step "Format test (~100 clips)" formats check
    tally="$(grep -oE '[0-9]+ of [0-9]+ formats passed' "$DIST/format-results/results.md" 2>/dev/null | head -n1)"
    [[ -n $tally ]] && set_last "${RESULTS[${#RESULTS[@]} - 1]}: $tally (details: dist/format-results/results.md)"
fi

# --- the end ---------------------------------------------------------------------
finish_run
[[ $FAILED == 1 ]] && exit 1
exit 0
