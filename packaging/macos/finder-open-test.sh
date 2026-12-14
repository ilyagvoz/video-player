#!/usr/bin/env bash
# Opens one media file in the installed app the way Finder does, and fails
# unless the player plays it to the end.
#
# A double-click in Finder, "Open With" and a drop on the Dock icon all go
# through LaunchServices: macOS starts the app and hands it the file as an
# open-documents Apple Event (Qt: application:openFiles:, then a
# QFileOpenEvent that src/ui/ExternalOpen.h takes), never on the command
# line. smoke-test.sh plays its files from the command line, so only this
# check shows that such a file reaches the player on a real Mac. It uses
# macOS's own open command, which takes the same way:
#
#   open -n -W -a <app> --env ... --stdout <file> --stderr <file> <file> --args ...
#
#   -n         a new copy of this app, even if the person's own Video Player
#              runs: the file must not go to theirs.
#   -W         wait until that copy quits.
#   --env      this run's own settings folder (VP_SETTINGS_DIR), so the
#              window size, place and volume that the person's own player
#              remembers stay as they are; the Mac's media keys and Now
#              Playing left to the app you listen with
#              (VP_NO_SYSTEM_MEDIA_KEYS); and the log to stderr. (open's
#              manual also says the app inherits open's own environment, so
#              they are set there too.)
#   --stdout, --stderr
#              where the app's output goes (else nowhere), as open drops the
#              app's exit code: the log says whether the file played.
#   --args     only options (--exit-on-end, sound to mpv's null output); the
#              file itself is not among them, so it can only arrive by the
#              Apple Event.
#
# First a probe start (--notices-path: prints a path and quits before it
# reads or writes a setting) shows that this Mac's open passes the settings
# folder and the output files. If it doesn't, the file is not opened, so
# nothing can change the person's own settings, and the check says
# "not tested" with the reason, never FAIL: open's options are the test's,
# not the player's. Once the probe works, a file that doesn't arrive, play
# or finish in time is a FAIL.
#
# Usage: finder-open-test.sh <Video Player.app> <media file with picture and sound>
#
# Prints "ok: ..." and exits 0 when the file played; prints a line
#   not tested: open from Finder (open -a): the whole check (<why>)
# and exits 0 when it couldn't be tested; prints "error: ..." and exits 1 on
# a failure. The copy of the app it started is always gone at the end.
#
# VP_OPEN: the open command (default /usr/bin/open). VP_LSREGISTER: Apple's
# lsregister, to forget this copy of the app again (default: its place in
# macOS). VP_FINDER_OPEN_TIMEOUT: seconds the file may take (default 120);
# VP_FINDER_PROBE_TIMEOUT: the probe start (default 30).
# Plain bash 3.2 and POSIX awk, as on every Mac.
set -euo pipefail

APP="${1:?usage: finder-open-test.sh <app> <media file>}"
MEDIA="${2:?usage: finder-open-test.sh <app> <media file>}"
OPEN="${VP_OPEN:-/usr/bin/open}"
LSREGISTER="${VP_LSREGISTER:-/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister}"
TIMEOUT="${VP_FINDER_OPEN_TIMEOUT:-120}"
PROBE_TIMEOUT="${VP_FINDER_PROBE_TIMEOUT:-30}"
CHECK="open from Finder (open -a)"

[[ -d "$APP/Contents/MacOS" ]] || { echo "error: no app at $APP" >&2; exit 1; }
[[ -f "$MEDIA" ]] || { echo "error: no media file at $MEDIA" >&2; exit 1; }
APP="$(cd "$APP" && pwd)"
# The path macOS gives the app's processes: /var is /private/var.
APP_REAL="$(cd -P "$APP" && pwd -P)"

# Written as the app writes it (Qt's absolutePath: no "//", which macOS's
# mktemp can give when TMPDIR ends in a slash), so the log's line matches.
WORK="$(mktemp -d)"
WORK="$(cd "$WORK" && pwd)"
SETTINGS="$WORK/settings"
mkdir -p "$SETTINGS"
# A name with spaces, as files in Finder often have: the Apple Event
# carries it as a URL.
SAMPLE_DIR="$WORK/Opened from Finder"
mkdir -p "$SAMPLE_DIR"
SAMPLE="$SAMPLE_DIR/Finder sample $(basename "$MEDIA")"
cp "$MEDIA" "$SAMPLE"
SAMPLE_NAME="$(basename "$SAMPLE")"

not_tested() {
    echo "not tested: $CHECK: the whole check ($1)"
    exit 0
}

# The processes of this copy of the app: those whose command line holds its
# program's path (never another copy: the person's own player runs from
# elsewhere; open's own command line names the app, not its program).
# ps -ww: whole command lines.
app_pids() {
    ps -A -ww -o pid= -o command= 2>/dev/null | \
        A="$APP/Contents/MacOS/" B="$APP_REAL/Contents/MacOS/" awk '{
            pid = $1; sub(/^[ \t]*[0-9]+[ \t]+/, "")
            if (index($0, ENVIRON["A"]) || index($0, ENVIRON["B"])) print pid
        }'
}

# Stops what is left of this check: this copy of the app (asked to quit,
# then made to after 5 s), and an open command still waiting for it.
OPEN_PID=""
stop_all() {
    local pids waited=0
    pids="$(app_pids)"
    if [[ -n $pids ]]; then
        # shellcheck disable=SC2086  # one pid a word
        kill $pids 2>/dev/null || true
        while [[ -n "$(app_pids)" ]] && (( waited < 25 )); do sleep 0.2; waited=$((waited + 1)); done
        pids="$(app_pids)"
        # shellcheck disable=SC2086
        [[ -z $pids ]] || kill -9 $pids 2>/dev/null || true
    fi
    if [[ -n $OPEN_PID ]] && kill -0 "$OPEN_PID" 2>/dev/null; then
        kill "$OPEN_PID" 2>/dev/null || true
    fi
    if [[ -n $OPEN_PID ]]; then wait "$OPEN_PID" 2>/dev/null || true; fi
    OPEN_PID=""
}
cleanup() {
    stop_all
    # open registered this copy with LaunchServices: forget it, so that
    # "Open With" never lists a copy that is about to be deleted.
    if [[ -x $LSREGISTER ]]; then "$LSREGISTER" -u "$APP" >/dev/null 2>&1 || true; fi
    rm -rf "${WORK:?}"
}
trap cleanup EXIT

# start_open <seconds> <out> <err> <open's arguments>...: runs open (it
# waits for the app, -W) and waits for it, at most <seconds>, looking every
# 0.2 s. Sets WAITED (whole seconds), OPEN_RC (open's own exit code, or
# "timeout") and keeps open's own output in $WORK/open-said.txt.
start_open() {
    local limit="$1" out="$2" err="$3"; shift 3
    : > "$out"; : > "$err"
    VP_SETTINGS_DIR="$SETTINGS" QT_FORCE_STDERR_LOGGING=1 VP_NO_SYSTEM_MEDIA_KEYS=1 \
        "$OPEN" "$@" > "$WORK/open-said.txt" 2>&1 &
    OPEN_PID=$!
    local ticks=0
    WAITED=0
    while kill -0 "$OPEN_PID" 2>/dev/null; do
        if (( ticks >= limit * 5 )); then OPEN_RC=timeout; return 0; fi
        sleep 0.2; ticks=$((ticks + 1)); WAITED=$((ticks / 5))
    done
    OPEN_RC=0
    wait "$OPEN_PID" || OPEN_RC=$?
    OPEN_PID=""
}

# What open said, on one line (its usage text when it doesn't know an option).
open_said() { tr '\n' ' ' < "$WORK/open-said.txt" | cut -c1-160 | sed 's/ *$//'; }

echo "== opening $SAMPLE_NAME the way Finder does (open -a: LaunchServices, an open-documents Apple Event)"
[[ -x $OPEN ]] || not_tested "no $OPEN on this Mac"

# --- the probe -----------------------------------------------------------------------
PROBE_OUT="$WORK/probe-stdout.txt"
PROBE_ERR="$WORK/probe-stderr.txt"
start_open "$PROBE_TIMEOUT" "$PROBE_OUT" "$PROBE_ERR" \
    -n -W -a "$APP" \
    --env "VP_SETTINGS_DIR=$SETTINGS" --env QT_FORCE_STDERR_LOGGING=1 \
    --stdout "$PROBE_OUT" --stderr "$PROBE_ERR" \
    --args --notices-path
if [[ $OPEN_RC == timeout ]]; then
    stop_all
    not_tested "a probe start of the app by open did not end within $PROBE_TIMEOUT s"
fi
if [[ $OPEN_RC != 0 ]]; then
    said="$(open_said)"
    not_tested "this Mac's open did not start the app with its own settings folder and output files (--env, --stdout, --stderr): exit code $OPEN_RC${said:+, it said: $said}"
fi
if ! grep -qF "Settings: kept in $SETTINGS" "$PROBE_ERR" && \
   ! grep -qF "Settings: kept in /private$SETTINGS" "$PROBE_ERR"; then
    if [[ ! -s $PROBE_ERR && ! -s $PROBE_OUT ]]; then
        not_tested "the app that open started wrote nothing to the files given by --stdout and --stderr"
    fi
    not_tested "the app that open started did not get this run's own settings folder (open --env), so no file was opened: your player's remembered window size stays as it is"
fi
echo "ok: open starts the app with this run's own settings folder ($WAITED s)"

# --- the file, as Finder opens it -------------------------------------------------------------
LOG="$WORK/finder-open.log"
start_open "$TIMEOUT" "$WORK/finder-open-stdout.txt" "$LOG" \
    -n -W -a "$APP" \
    --env "VP_SETTINGS_DIR=$SETTINGS" --env QT_FORCE_STDERR_LOGGING=1 --env VP_MPV_LOG=info \
    --env VP_NO_SYSTEM_MEDIA_KEYS=1 \
    --stdout "$WORK/finder-open-stdout.txt" --stderr "$LOG" \
    "$SAMPLE" \
    --args --exit-on-end --mpv-option ao=null
timed_out=0
if [[ $OPEN_RC == timeout ]]; then
    timed_out=1
    stop_all
fi
echo "-- the app's log"
cat "$LOG"
cat "$WORK/finder-open-stdout.txt"

# "Playing 1/1: <path>": the app's own line when a file starts, here the
# sample's (macOS may write its folder as /private/var/...).
arrived=0
if LC_ALL=C awk -v name="/$SAMPLE_NAME" '
        index($0, "Playing ") && $0 ~ /Playing [0-9]+\/[0-9]+: / &&
        substr($0, length($0) - length(name) + 1) == name { found = 1 }
        END { exit !found }' "$LOG"; then
    arrived=1
fi

if [[ $timed_out == 1 ]]; then
    if [[ $arrived == 1 ]]; then
        echo "error: the file opened the Finder way reached the player, but it did not finish playing within $TIMEOUT s" >&2
    elif [[ -s $LOG ]]; then
        echo "error: the file opened the Finder way never reached the player within $TIMEOUT s (the app started, with no \"Playing\" line for it)" >&2
    else
        echo "error: the app that open started for the file wrote nothing within $TIMEOUT s" >&2
    fi
    exit 1
fi
if [[ $OPEN_RC != 0 ]]; then
    said="$(open_said)"
    echo "error: open failed to open the file in the app: exit code $OPEN_RC${said:+, it said: $said}" >&2
    exit 1
fi
if ! grep -qF "Settings: kept in " "$LOG"; then
    echo "error: the app opened with the file did not use this run's own settings folder" >&2
    exit 1
fi
if [[ $arrived == 0 ]]; then
    echo "error: the file opened the Finder way never reached the player: the app quit without a \"Playing\" line for $SAMPLE_NAME" >&2
    exit 1
fi
if grep -Eq "Can't play |Nothing to play" "$LOG"; then
    echo "error: the player could not play the file opened the Finder way: $(grep -E "Can't play |Nothing to play" "$LOG" | head -n1)" >&2
    exit 1
fi
if ! grep -Eq 'VO: \[libmpv\] [0-9]+x[0-9]+' "$LOG"; then
    echo "error: no video was drawn for the file opened the Finder way" >&2
    exit 1
fi
if ! grep -Eq 'AO: \[null\]' "$LOG"; then
    echo "error: no sound was decoded for the file opened the Finder way" >&2
    exit 1
fi
# The app's own line at the end of its list (--exit-on-end), as it quits by
# itself: the file played to its end, not just started. (A quit or crash
# halfway has no such line.)
if ! grep -qF "End of the list: every file played to its end" "$LOG"; then
    echo "error: the file opened the Finder way started, but the app quit before it reached its end" >&2
    exit 1
fi
# The window's size and place, saved as the app quit, went to this run's
# own settings: the person's own were not touched.
if ! grep -rqsF "[window]" "$SETTINGS"; then
    echo "error: the app opened with the file kept its window size outside this run's own settings folder" >&2
    exit 1
fi
echo "ok: the file opened the Finder way reached the player and played to the end in $WAITED s; its window size went to this run's own settings"
