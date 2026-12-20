#!/usr/bin/env python3
"""Makes a clip with a libmpv's own encoding mode, for a computer that has
the app's libmpv but no FFmpeg program.

mpv can write what it plays to a file instead of the screen (its --o
option, "encoding mode"), with FFmpeg's encoders built into its libmpv.
The Windows libmpv the app ships (shinchiro's mpv-dev package, pinned in
scripts/ci/get-libmpv-windows.ps1) has libx265 and FFmpeg's lavfi input
(av://lavfi:...), so it can make the VR speed check's 8K clip from a test
pattern with nothing more installed (tests/formats/measure_vr.py, which
runs this when no FFmpeg is found).

The libmpv is loaded with ctypes into this Python, which must be built for
the same processor (64-bit Python for the 64-bit Windows DLL). Runs in a
process of its own, so the caller can end it after a time limit and the
library is unloaded with it.

    python3 libmpv_encode.py --libmpv PATH/TO/libmpv-2.dll --out OUT.mp4 \\
        --source 'av://lavfi:testsrc2=size=640x320:rate=60:duration=2[out0]' \\
        --option of=mp4 --option ovc=libx265 ...

Exit 0 once libmpv has played the source to its end and closed the file;
1, with the reason as the last line, if it couldn't. What it wrote is not
checked here: the caller checks the file (a missing encoder leaves mpv
playing on without a video track).
"""

import argparse
import ctypes
import os
import sys

# mpv/client.h
MPV_EVENT_SHUTDOWN = 1
MPV_EVENT_LOG_MESSAGE = 2
MPV_EVENT_END_FILE = 7
MPV_END_FILE_REASON_EOF = 0
MPV_ERROR_OPTION_NOT_FOUND = -5
END_REASONS = {0: "end of file", 2: "stopped", 3: "quit", 4: "error", 5: "redirect"}
# Each wait for an event, in seconds; the caller's time limit ends a run
# that never ends.
WAIT = 1.0


class Event(ctypes.Structure):
    _fields_ = [("event_id", ctypes.c_int), ("error", ctypes.c_int),
                ("reply_userdata", ctypes.c_uint64), ("data", ctypes.c_void_p)]


class LogMessage(ctypes.Structure):
    _fields_ = [("prefix", ctypes.c_char_p), ("level", ctypes.c_char_p),
                ("text", ctypes.c_char_p), ("log_level", ctypes.c_int)]


class EndFile(ctypes.Structure):
    _fields_ = [("reason", ctypes.c_int), ("error", ctypes.c_int)]


def load(path):
    # A path, or a bare name the system finds (ctypes.util.find_library's).
    lib = ctypes.CDLL(os.path.abspath(path) if os.path.exists(path) else path)
    lib.mpv_create.restype = ctypes.c_void_p
    lib.mpv_set_option_string.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.mpv_initialize.argtypes = [ctypes.c_void_p]
    lib.mpv_request_log_messages.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    lib.mpv_command.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_char_p)]
    lib.mpv_wait_event.argtypes = [ctypes.c_void_p, ctypes.c_double]
    lib.mpv_wait_event.restype = ctypes.POINTER(Event)
    lib.mpv_error_string.argtypes = [ctypes.c_int]
    lib.mpv_error_string.restype = ctypes.c_char_p
    lib.mpv_terminate_destroy.argtypes = [ctypes.c_void_p]
    return lib


def encode(lib, source, out, options):
    """Plays `source` into `out` with `options` (name, value); None when it
    played to its end, else why not."""
    def err(code):
        return (lib.mpv_error_string(code) or b"?").decode(errors="replace")

    mpv = lib.mpv_create()
    if not mpv:
        return "mpv_create failed"
    errors = []   # libmpv's own error lines, for the reason
    try:
        # Nothing of a person's own mpv set-up, and nothing but the source.
        # A libmpv built without scripts (no Lua) has no "ytdl" option, and
        # nothing to turn off there.
        quiet = [("config", "no"), ("terminal", "no"), ("load-scripts", "no"),
                 ("ytdl", "no"), ("input-default-bindings", "no")]
        for name, value in quiet + [*options, ("o", out)]:
            r = lib.mpv_set_option_string(mpv, name.encode(), value.encode())
            if r == MPV_ERROR_OPTION_NOT_FOUND and (name, value) in quiet:
                continue
            if r < 0:
                return f"libmpv refused the option {name}={value}: {err(r)}"
        lib.mpv_request_log_messages(mpv, b"error")
        r = lib.mpv_initialize(mpv)
        if r < 0:
            return f"libmpv did not start: {err(r)}"
        args = (ctypes.c_char_p * 3)(b"loadfile", source.encode(), None)
        r = lib.mpv_command(mpv, args)
        if r < 0:
            return f"libmpv did not open the source: {err(r)}"
        while True:
            ev = lib.mpv_wait_event(mpv, WAIT).contents
            if ev.event_id == MPV_EVENT_LOG_MESSAGE:
                m = ctypes.cast(ev.data, ctypes.POINTER(LogMessage)).contents
                line = f"[{(m.prefix or b'').decode(errors='replace')}] " \
                       f"{(m.text or b'').decode(errors='replace').rstrip()}"
                errors.append(line)
                print(line, flush=True)
            elif ev.event_id == MPV_EVENT_END_FILE:
                end = ctypes.cast(ev.data, ctypes.POINTER(EndFile)).contents
                if end.reason != MPV_END_FILE_REASON_EOF:
                    why = END_REASONS.get(end.reason, str(end.reason))
                    detail = err(end.error) if end.error else ""
                    last = errors[-1] if errors else ""
                    return "libmpv did not play the source to its end (" + \
                        "; ".join(x for x in (why, detail, last) if x) + ")"
                return None
            elif ev.event_id == MPV_EVENT_SHUTDOWN:
                return "libmpv shut down before the end"
    finally:
        # Closes the file: mpv writes the MP4's index (its movie box) here.
        lib.mpv_terminate_destroy(mpv)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--libmpv", required=True, help="the libmpv library (libmpv-2.dll, libmpv.so.2)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--source", required=True, help="what to play, e.g. av://lavfi:<filter graph>")
    ap.add_argument("--option", action="append", default=[], metavar="NAME=VALUE",
                    help="an mpv option, such as ovc=libx265 (repeatable)")
    args = ap.parse_args()
    sys.stdout.reconfigure(errors="replace")
    options = []
    for o in args.option:
        name, sep, value = o.partition("=")
        if not sep or not name:
            ap.error(f"--option needs NAME=VALUE, not {o!r}")
        options.append((name, value))
    try:
        lib = load(args.libmpv)
    except OSError as e:
        print(f"could not load {args.libmpv}: {e}")
        return 1
    why = encode(lib, args.source, os.path.abspath(args.out), options)
    if why:
        print(why)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
