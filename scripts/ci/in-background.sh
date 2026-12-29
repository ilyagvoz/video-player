#!/usr/bin/env bash
# Runs a command beside the workflow's next steps, and waits for it later.
#
#   bash scripts/ci/in-background.sh start NAME COMMAND...
#   bash scripts/ci/in-background.sh wait NAME
#
# GitHub's steps run one after another, and one that restores a cache is
# mostly a download. CI configures the build beside those (ci.yml).
# "wait" prints what the command printed and ends as it did; it fails if the
# command was never started, went without a word, or is still running after
# 60 s (VP_WAIT_SECONDS). Its files are in RUNNER_TEMP.
set -u
mode=${1:-} name=${2:-}
[ -n "$name" ] || { echo "usage: $0 start NAME COMMAND... | wait NAME" >&2; exit 2; }
at="${RUNNER_TEMP:-/tmp}/background-$name"

case $mode in
    start)
        shift 2
        rm -f "$at.log" "$at.pid" "$at.exit"
        # A session of its own: the runner ends a step with the step's shell,
        # not with what that started.
        setsid bash -c 'at=$1; shift; "$@"; echo $? > "$at.part"; mv "$at.part" "$at.exit"' \
            background "$at" "$@" > "$at.log" 2>&1 < /dev/null &
        echo $! > "$at.pid"
        ;;
    wait)
        [ -f "$at.pid" ] || { echo "::error::$name was never started." >&2; exit 1; }
        pid=$(cat "$at.pid") began=$SECONDS
        while [ ! -f "$at.exit" ]; do
            if ! kill -0 "$pid" 2> /dev/null && sleep 0.2 && [ ! -f "$at.exit" ]; then
                cat "$at.log"; echo "::error::$name ended without saying how." >&2; exit 1
            fi
            if [ $((SECONDS - began)) -ge "${VP_WAIT_SECONDS:-60}" ]; then
                cat "$at.log"; echo "::error::$name still runs after ${VP_WAIT_SECONDS:-60} s." >&2
                kill -- "-$pid" 2> /dev/null; exit 1
            fi
            sleep 0.1
        done
        cat "$at.log"
        exit "$(cat "$at.exit")"
        ;;
    *) echo "usage: $0 start NAME COMMAND... | wait NAME" >&2; exit 2 ;;
esac
