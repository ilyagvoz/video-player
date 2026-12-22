#!/usr/bin/env python3
"""Does the flat VR view come back once its shader's file has gone (#652)?

Where the graphics chip draws the flat VR view (docs/vr.md), mpv reads its
shader from a file in the temporary folder, which a cleaner can empty while
the player is open. mpv remembers each shader by its file's name, one it
found missing too, so the player gives the file a new name each time it
writes it again (src/player/VrShader.cpp). This plays three copies of the
project's VR180 clip in one run of the app and looks at the window's picture:

1. as it opens: the shader's file 1, one flat view;
2. mpv is made to look for file 2 before the player has written it, then the
   player writes it: still both eyes, squashed. That is the fault itself,
   made on purpose, and shows that this check can see it;
3. file 2 is removed, as a cleaner would: the player writes file 3, a name
   mpv has not looked for, and the view is flat again.

The last line is the verdict: PASS (exit code 0), "FAIL: <why>", or "NOT
CHECKED: <why>" (both 1). Not checked is a computer where the app draws the
view with FFmpeg's filter instead (software graphics, or a libmpv from before
client API 2.7), so there is no file to lose, or where this script itself
could not work. Before either, the app's last lines are printed.

It takes 5 to 15 s, with a window open and no sound. The app runs with
--test-hooks, and its settings and temporary folder in one new folder, which
is deleted at the end: the only shader files removed are in there. The app is
quit at the end, or ended by its own process id if it doesn't quit.

A tool for the PC and the Mac, not run on CI, whose software graphics never
use the shader. Needs Pillow (the local builds' deps/venv has it):

    python3 tests/formats/vr_file_again.py --app PATH/TO/VideoPlayer
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from play_clips import IS_WINDOWS, IpcError, connect_ipc, wait_for_grab  # noqa: E402

CLIP = os.path.join(os.path.dirname(HERE), "data", "vrmeta_hemi_sbs.mp4")   # 2 s, looped here
SHADER = "flat-vr-view-{}.glsl"   # VrShader.cpp's names
# The clip's scene has a disc that is red for the left eye and blue for the
# right. A colour counts from this share of the picture on: a disc takes 0.8 %
# of the flat picture and 0.09 % of the squashed one, stray pixels less.
DISC_SHARE = 0.0002
# The time, in seconds, the app has to open its player's connection, to play
# each clip, to draw what is wanted, to save a picture and to quit; and the
# whole run, past which it is ended.
CONNECT_WAIT, PLAY_WAIT, DRAW_WAIT, GRAB_WAIT, QUIT_WAIT, RUN_LIMIT = 60, 30, 10, 20, 30, 240


class Fail(Exception):
    """The player did something wrong."""


class NotChecked(Exception):
    """This computer, or this script, can't show whether it does."""


def shader_file(ipc):
    """The path of the shader's file that mpv was given, or ""."""
    return (ipc.get("glsl-shaders") or [""])[0]


def look(ipc, box, name):
    """What the window shows now: "flat" (the left eye alone), "squashed"
    (the whole frame, both eyes) or "neither"; and that in numbers."""
    from PIL import Image
    png = os.path.join(box, name + ".png")
    ipc.command("script-message", "vp-test-grab", png)
    if wait_for_grab(ipc, png, GRAB_WAIT) != "ok":
        raise NotChecked("the app could not save its window's picture")
    with Image.open(png) as im:
        colours = im.convert("RGB").getcolors(im.width * im.height)
        least = im.width * im.height * DISC_SHARE
    red = sum(n for n, (r, g, b) in colours if r > 180 and g < 110 and b < 110)
    blue = sum(n for n, (r, g, b) in colours if b > 180 and r < 110 and g < 110)
    shows = "neither" if red < least else "squashed" if blue >= least else "flat"
    return shows, f"red {red}, blue {blue} of {im.width}x{im.height} pixels"


def picture(ipc, box, name, want):
    """What the window shows, once it is `want` or DRAW_WAIT is over: a busy
    computer draws a clip's first picture some time after it plays."""
    end = time.monotonic() + DRAW_WAIT
    while True:
        time.sleep(0.5)
        shows, numbers = look(ipc, box, name)
        if shows == want or time.monotonic() > end:
            print(f"  {name}: {shows} ({numbers})", flush=True)
            return shows


def play(ipc, box, n, want):
    """Waits until clip `n` plays; its shader's file, and what it shows."""
    end = time.monotonic() + PLAY_WAIT
    while ipc.get("filename") != f"{n}.mp4" or (ipc.get("time-pos") or 0) < 0.5:
        if time.monotonic() > end:
            raise Fail(f"clip {n} did not play")
        time.sleep(0.05)
    path = shader_file(ipc)
    print(f"clip {n}: {os.path.basename(path) or 'no shader'}", flush=True)
    return path, picture(ipc, box, f"clip-{n}", want)


def remove_shader_files(box):
    """As a cleaner of the temporary folder would."""
    for path in glob.glob(os.path.join(glob.escape(box), "*", "flat-vr-view*.glsl")):
        os.remove(path)


def check(ipc, box):
    path, shows = play(ipc, box, 1, "flat")
    if not path:
        if any(isinstance(f, dict) and f.get("label") == "vr" for f in ipc.get("vf") or []):
            raise NotChecked("the app draws the view with the filter on this computer, not the shader")
        raise Fail("clip 1 did not open in its flat view")
    if shows != "flat":
        raise Fail(f"clip 1 shows {shows}, not flat")
    if os.path.basename(path) != SHADER.format(1):
        raise Fail(f"the shader's file is not named {SHADER.format(1)}: code from before #652?")

    # mpv looks for a file as it draws with it. The path in the app's own
    # spelling (with / on Windows too), as mpv remembers it by that.
    ipc.command("set_property", "file-local-options/glsl-shaders",
                [path.replace(SHADER.format(1), SHADER.format(2))])
    if picture(ipc, box, "clip-1-without-its-file", "squashed") != "squashed":
        raise NotChecked("the fault could not be made: the picture is not squashed without the shader's file")

    for n, want in ((2, "squashed"), (3, "flat")):
        remove_shader_files(box)
        ipc.command("script-message", "vp-test-next")
        path, shows = play(ipc, box, n, want)
        if os.path.basename(path) != SHADER.format(n):
            raise Fail(f"clip {n} does not have the shader's file under a new name, {SHADER.format(n)}")
        if n == 2 and shows == "flat":
            raise NotChecked("the fault could not be made: mpv read a file that it had found missing")
        if shows != want:
            raise Fail(f"clip {n} shows {shows}, not {want}")


def end(app, ipc):
    """Quits the app, or ends it by its process id; whether it quit itself.
    It is gone when this returns."""
    if ipc and app.poll() is None:
        try:
            ipc.command("script-message", "vp-test-quit")
        except IpcError:
            pass
    if ipc:
        ipc.close()
    try:
        app.wait(timeout=QUIT_WAIT if ipc else 0)
        return True
    except subprocess.TimeoutExpired:
        app.kill()
        app.wait()
        return False


def last_lines(log_path, box):
    """The app's last lines, without the names of the person's folders."""
    with open(log_path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    for folder, short in ((box, "<temp>"), (os.path.expanduser("~"), "~")):
        text = text.replace(folder, short).replace(folder.replace("\\", "/"), short)
    return text.splitlines()[-15:]


def run(app_path, box):
    """Plays the clips; raises Fail or NotChecked."""
    clips = [os.path.join(box, "clips", f"{n}.mp4") for n in (1, 2, 3)]   # alone in their folder
    os.mkdir(os.path.dirname(clips[0]))
    for clip in clips:
        shutil.copyfile(CLIP, clip)
    pipe = rf"\\.\pipe\{os.path.basename(box)}" if IS_WINDOWS else os.path.join(box, "ipc")
    env = dict(os.environ, TMPDIR=box, TEMP=box, TMP=box, QT_FORCE_STDERR_LOGGING="1",
               VP_NO_SYSTEM_MEDIA_KEYS="1", VP_SETTINGS_DIR=os.path.join(box, "settings"))
    log_path = os.path.join(box, "app.log")
    with open(log_path, "wb") as log:
        app = subprocess.Popen([app_path, "--test-hooks", "--mpv-option", "ao=null", "--mpv-option", "loop-file=inf",
                                "--mpv-option", "input-ipc-server=" + pipe, *clips],
                               stdout=log, stderr=subprocess.STDOUT, env=env)
    too_long = threading.Event()

    def stop():
        too_long.set()
        app.kill()   # an app that hangs never answers: its connection closes
    limit = threading.Timer(RUN_LIMIT, stop)
    limit.daemon = True
    limit.start()
    ipc = None
    quit_itself = True
    try:
        try:
            ipc = connect_ipc(pipe, app, time.monotonic() + CONNECT_WAIT)
            check(ipc, box)
        finally:
            quit_itself = end(app, ipc)
            limit.cancel()
        if not quit_itself:
            raise Fail(f"the app did not quit within {QUIT_WAIT} s of being asked")
    except (IpcError, Fail, NotChecked) as e:
        print("\n".join(["The app's last lines:"] + last_lines(log_path, box)))
        if too_long.is_set():
            raise Fail(f"the app did not finish within {RUN_LIMIT} s (stopped)")
        if isinstance(e, IpcError):
            raise Fail(f"lost the player, exit code {app.returncode}: {e}")
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    args = ap.parse_args()
    # A Windows console can't print every character of the app's log.
    sys.stdout.reconfigure(errors="replace")
    box = tempfile.mkdtemp(prefix="vpvr-")
    try:
        run(args.app, box)
        verdict = "PASS"
    except Fail as e:
        verdict = f"FAIL: {e}"
    except (NotChecked, ImportError, OSError) as e:
        verdict = f"NOT CHECKED: {e}"
    finally:
        shutil.rmtree(box, ignore_errors=True)
    print(verdict)
    return 0 if verdict == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
