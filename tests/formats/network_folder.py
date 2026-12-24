#!/usr/bin/env python3
"""Does the app go on when a network folder stops answering?

A tool for the PC and the Mac, not run on CI: the tests' hanging disk
(tests/SlowDrive.h) needs Linux. It needs nobody at the computer. The
network folder is this script's own: a small WebDAV server that only this
computer can reach (127.0.0.1), put in as any network folder is (Windows: a
drive letter that is free; the Mac: a folder in the temporary one), and it
holds its answers back when told to. Neither needs an administrator. Three
parts, about a minute and a half in all, in windows of their own, without sound:

- start: the app is opened with a film from the folder, which is silent
  already. The window must be there and answer all the same, and the film must
  play once the folder answers.
- next: Next to a film in the silent folder. The app must say that its disk
  or network folder doesn't answer, and Next must then play the film after
  it, which is on this computer.
- midway: the folder falls silent as its film plays. The app must say so, and
  play on to the end once the folder answers. Windows fetches a WebDAV file
  whole before it opens it: there the film must only play once the folder
  answers, and this part says "not possible here". A Mac should hand it on as
  it comes, so there a film that shows only then is NOT CHECKED.

The last line is the verdict: "PASS", "FAIL: <why>" or "NOT CHECKED: <why>".

    python3 tests/formats/network_folder.py --app PATH/TO/VideoPlayer
    python3 tests/formats/network_folder.py --clean-up

It touches only what it made itself, and works as hold_and_unplug.py does: a
folder of its own for each run, in --work; everything is cleaned up at the
end, also after Ctrl+C or a polite kill; and what a run leaves that was killed
outright (its network folder, which nothing answers for any more, and on a Mac
its player) is found by a note in that folder, and cleaned up by the next run
or by --clean-up, which does nothing else. On Windows the drive letter is one
that is neither in use nor kept for a network drive of the person's that is
away just now; Windows is told not to remember it, and it is taken out only
while it still stands for this script's own address. What Windows does by itself
stays: its WebClient service, started if it was off (it is said), runs until the
next restart; that service's own cache may keep copies of the grey films (up to
35 MB); and Explorer may keep a note of an address that is gone.

For a trial on Linux: --port-file FILE writes the server's port there, and
--folder FOLDER is where you then mount it within 6 s (`rclone mount :webdav:
FOLDER --webdav-url http://127.0.0.1:PORT --webdav-vendor other --read-only`).
"""
import argparse
import contextlib
import os
import re
import string
import subprocess
import sys
import tempfile
import threading
import time
from email.utils import formatdate
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import hold_and_unplug as h  # noqa: E402

FRAME = 160 * 90 * 3 // 2 + 6
FPS, SECONDS, STOPS = 25, 20, 6   # the films; STOPS: the second at which "midway" hangs


def film(width, seconds=SECONDS):
    """20 s of grey. The player's log says how wide the film is that it shows."""
    size = width * 90 * 3 // 2
    head = b"YUV4MPEG2 W%d H90 F%d:1 Ip A1:1 C420mpeg2\n" % (width, FPS)
    return head + b"".join(b"FRAME\n" + bytes([40 + n % 160]) * size for n in range(FPS * seconds))


class NotHere(Exception):
    """A case that this system can't have: said, and no more."""


class Folder(ThreadingHTTPServer):
    daemon_threads, block_on_close = True, False

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Answer)
        self.films = {}                       # "/start/START.y4m": its bytes
        self.free = threading.Event()         # not set: it answers nothing
        self.free.set()
        self.stops_at = {}                    # a film: the byte before which it falls silent
        self.held = 0
        self.mark = f'"{os.getpid()}-{time.time():.0f}"'   # no other run's films, kept by the computer, are taken for these
        self.date = formatdate(usegmt=True)
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def handle_error(self, request, address):
        pass   # the computer hung up

    def silent(self):
        self.held = 0
        self.free.clear()

    def wait(self):
        if not self.free.is_set():
            self.held += 1
            self.free.wait(120)


class Answer(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def reply(self, code, body=b"", **more):
        self.send_response(code)
        for name, value in {"DAV": "1", "MS-Author-Via": "DAV", "Content-Length": str(len(body)), **more}.items():
            self.send_header(name.replace("_", "-"), value)
        self.end_headers()
        self.wfile.write(body)

    def begin(self):
        self.rfile.read(int(self.headers.get("Content-Length") or 0))
        self.server.wait()
        path = unquote(self.path.split("?")[0])
        path = re.sub("^https?://[^/]*", "", path).rstrip("/") or "/"
        folders = {"/"} | {os.path.dirname(f) for f in self.server.films}
        return path, path in folders

    def do_OPTIONS(self):
        self.begin()
        self.reply(200, Allow="OPTIONS, GET, HEAD, PROPFIND", Public="OPTIONS, GET, HEAD, PROPFIND")

    def do_PROPFIND(self):
        path, folder = self.begin()
        films = self.server.films
        if not folder and path not in films:
            return self.reply(404)
        paths = [path]
        if folder and self.headers.get("Depth", "1") != "0":
            inside = {os.path.dirname(f) for f in films} | set(films)
            paths += sorted(p for p in inside if os.path.dirname(p) == path and p != path)
        out = ['<?xml version="1.0" encoding="utf-8"?><D:multistatus xmlns:D="DAV:">']
        for p in paths:
            kind = "<D:resourcetype/><D:getcontentlength>%d</D:getcontentlength><D:getcontenttype>video/x-yuv4mpeg" \
                   "</D:getcontenttype><D:getetag>%s</D:getetag>" % (len(films[p]), self.server.mark) if p in films \
                else "<D:resourcetype><D:collection/></D:resourcetype>"
            out.append(f"<D:response><D:href>{p if p in films or p == '/' else p + '/'}</D:href><D:propstat><D:prop>"
                       f"<D:displayname>{os.path.basename(p)}</D:displayname>{kind}<D:creationdate>2026-01-01T00:00:00Z"
                       f"</D:creationdate><D:getlastmodified>{self.server.date}</D:getlastmodified>"
                       "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>")
        self.reply(207, ("".join(out) + "</D:multistatus>").encode(), Content_Type='text/xml; charset="utf-8"')

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path, folder = self.begin()
        data = self.server.films.get(path)
        if data is None:
            return self.reply(200 if folder else 404)
        first, end = 0, len(data)
        asked = re.match(r"bytes=(\d+)-(\d*)$", self.headers.get("Range") or "")
        if asked:
            first, end = int(asked[1]), min(end, int(asked[2] or end) + 1)
            if first >= end:
                return self.reply(416)
        self.send_response(206 if asked else 200)
        for name, value in (("Content-Length", end - first), ("Content-Type", "video/x-yuv4mpeg"), ("Accept-Ranges", "bytes"),
                            ("ETag", self.server.mark), ("Last-Modified", self.server.date)):
            self.send_header(name, str(value))
        if asked:
            self.send_header("Content-Range", f"bytes {first}-{end - 1}/{len(data)}")
        self.end_headers()
        if self.command == "HEAD":
            return
        while first < end:
            stop = self.server.stops_at.get(path)
            if stop is not None and first >= stop:
                self.server.stops_at.pop(path, None)   # (another reader may have been first)
                self.server.silent()          # from now on nothing here answers
            self.server.wait()
            part = data[first:min(first + 16384, end)]
            self.wfile.write(part)
            first += len(part)


# Run by a Python of its own, which can be given a time limit. Not `net use`:
# with /persistent:no it also makes Windows forget the drives that the person
# puts in later (it is kept as the setting for them all), and its /delete also
# takes away what Windows remembers of a drive of theirs with that letter.
# DISK is the kind, 4 is CONNECT_TEMPORARY; with neither a name nor a window
# given, Windows asks for no password. The errors: 2250, no network folder has
# this letter; 1201, one that is remembered has it, and is away.
WINDOWS = """
import ctypes, re, sys
from ctypes import wintypes
class Resource(ctypes.Structure):
    _fields_ = [(n, wintypes.DWORD) for n in ("scope", "kind", "shown", "usage")] + [
                (n, wintypes.LPWSTR) for n in ("local", "remote", "comment", "provider")]
DISK = 1
what, letter, url = sys.argv[1:]
mpr = ctypes.WinDLL("mpr")

def check(error):
    if error:
        sys.exit(f"Windows error {error}: {ctypes.FormatError(error)}")

def stands_for():
    name, size = ctypes.create_unicode_buffer(1024), wintypes.DWORD(1024)
    error = mpr.WNetGetConnectionW(letter, name, ctypes.byref(size))
    if error not in (0, 1201, 2250) and ctypes.windll.kernel32.GetLogicalDrives() >> ord(letter[0]) - 65 & 1:
        check(error)   # (such as 1222, no network, where nothing has the letter: nothing is in)
    return "" if error else name.value

def take_out():
    check(mpr.WNetCancelConnection2W(letter, 0, True))   # 0: what Windows remembers stays as it is

# As http://127.0.0.1:PORT/ or as \\\\127.0.0.1@PORT\\DavWWWRoot.
ours = re.compile(r"127\\.0\\.0\\.1[:@]" + url.strip("/").rsplit(":", 1)[1] + r"(?!\\d)")
if what == "put-in":
    check(mpr.WNetAddConnection2W(ctypes.byref(Resource(kind=DISK, local=letter, remote=url)), None, None, 4))
    if not ours.search(stands_for()):   # it couldn't be found again
        name = stands_for()
        take_out()
        sys.exit(f"Windows calls the folder {name!r}")
elif ours.search(stands_for()):
    take_out()
"""


def web_client_runs():
    """Windows' own service for such folders, which it starts by itself when it is needed; None: it doesn't say."""
    with contextlib.suppress(h.NotChecked):
        return "RUNNING" in h.run_tool("sc", "query", "WebClient", limit=20)


def free_letter():
    """A drive letter that nothing has, and that no network drive of the
    person's comes back to: Windows doesn't count one that is away as in use."""
    import ctypes
    import winreg
    used = ctypes.windll.kernel32.GetLogicalDrives()
    remembered = set()
    with contextlib.suppress(FileNotFoundError), winreg.OpenKey(winreg.HKEY_CURRENT_USER, "Network") as drives:
        remembered = {winreg.EnumKey(drives, n).upper() for n in range(winreg.QueryInfoKey(drives)[0])}
    for letter in reversed(string.ascii_uppercase[7:]):
        if not used >> ord(letter) - 65 & 1 and letter not in remembered:
            return letter
    raise h.NotChecked("no free drive letter")


class Run(h.Run):
    """What one run makes. Not under the name of hold_and_unplug.py's: each script cleans up after its own only."""
    NAME = "network-run-"


class Mount:
    """The folder, as this computer shows one of the network."""
    NOTE = "network-folder.txt"   # in the run's folder: where the folder is, and its address

    def __init__(self, port, box, temporary, given):
        self.url, self.box, self.at, self.at_hand = f"http://127.0.0.1:{port}/", box, given, bool(given)
        if given:
            return
        if h.IS_WINDOWS:
            self.at = free_letter() + ":"
        elif h.IS_MAC:
            # Not in the home folder: there the app asks the disk itself whether a file is only
            # in iCloud (CloudFiles.cpp), and never in /Volumes, where people's folders come in.
            self.at = os.path.join(os.path.realpath(temporary), "folder")
        else:
            raise h.NotChecked("this script can't put a network folder in here: see --folder")

    def put_in(self):
        if self.at_hand:
            return
        # Said and written down first: whoever cuts this script off finds it.
        h.say(f"  folder: {self.at} from {self.url}")
        with h.STOP.after_this():   # cut off halfway, it could come in after the clean-up
            with open(os.path.join(self.box, self.NOTE), "w", encoding="utf-8") as f:
                f.write(f"{self.at}\n{self.url}")
            try:
                if h.IS_WINDOWS:
                    ran = web_client_runs()
                    try:
                        h.run_tool(sys.executable, "-I", "-c", WINDOWS, "put-in", self.at, self.url, limit=60)
                    finally:   # also where the folder did not come in
                        if ran is False and web_client_runs():
                            h.say("  note: Windows started its WebClient service for this. It stays on until the next restart")
                else:
                    self.mount_webdav()
                    if not self.is_in(self.at):   # it couldn't be found again
                        h.run_tool("/sbin/umount", "-f", self.at, limit=60)
                        raise h.NotChecked("it is not in the system's list")
            except h.NotChecked as e:
                raise h.NotChecked(f"{'Windows' if h.IS_WINDOWS else 'macOS'} could not open the test's network "
                                   f"folder: {e}") from e

    def mount_webdav(self):
        """Not by run_tool(), which waits until nobody holds the output any more: a part of it stays, to serve the folder."""
        os.mkdir(self.at)
        with open(os.path.join(self.box, "mount.log"), "w+", encoding="utf-8", errors="replace") as log:
            try:
                done = subprocess.run(["/sbin/mount_webdav", "-S", "-o", "rdonly,nobrowse", self.url, self.at], timeout=60,
                                      stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
            except (OSError, subprocess.TimeoutExpired) as e:
                raise h.NotChecked(str(e)) from e
            if done.returncode:
                log.seek(0)
                raise h.NotChecked(" ".join(log.read().split())[:300] or f"exit code {done.returncode}")

    @classmethod
    def take_out_of(cls, folder):
        """Takes the network folder out that the run of this folder put in, if it is in."""
        try:
            with open(os.path.join(folder, cls.NOTE), encoding="utf-8") as f:
                at, url = f.read().split("\n")
        except (FileNotFoundError, ValueError):   # ValueError: cut off as it was written, before the folder came in
            return
        if h.IS_WINDOWS:
            h.run_tool(sys.executable, "-I", "-c", WINDOWS, "take-out", at, url, limit=60)
        elif cls.is_in(at):
            h.run_tool("/sbin/umount", "-f", at, limit=60)
            if cls.is_in(at):
                raise h.NotChecked(f"the test's network folder {at} is still there")

    @staticmethod
    def is_in(at):
        """Asks the system for its list: a folder that nothing answers for isn't to be touched."""
        return f" on {at} (" in h.run_tool("/sbin/mount", limit=20)

    def path(self, name):
        return self.at + ("\\" if h.IS_WINDOWS else "/") + name.replace("/", "\\" if h.IS_WINDOWS else "/")


class Player(h.App):
    """The app. The folder answers again before it is ended, however that comes:
    a program can't be ended while it waits for a folder."""

    def __init__(self, args, files, share):
        self.share = share
        super().__init__(args, files)

    def end(self):
        self.share.stops_at.clear()   # else it could fall silent just now
        self.share.free.set()
        return super().end()


class Watch:
    """The player, followed by its log: the engine that waits for the folder answers no question."""

    def __init__(self, args, files, share):
        self.began, self.over = time.monotonic(), False
        os.environ["VP_MPV_LOG"] = "info"
        self.app = Player(args, ["--exit-on-end", *files], share)

    def __enter__(self):
        return self.app

    def __exit__(self, *error):
        if self.over:
            self.app.end()
        else:
            self.app.__exit__(*error)

    def ends(self):
        """The list is through, and the player closes by itself (--exit-on-end)."""
        self.app.until("the player did not close after its last film", lambda: self.app.proc.poll() is not None, 40)
        self.over = True
        if self.app.proc.returncode:
            raise h.Fail(f"the player ended with exit code {self.app.proc.returncode}")

    def said(self, words, since=0):
        found = re.compile(words).search(self.app.said(), since)
        return found.end() if found else 0

    def until(self, what, words, limit, since=0):
        began = time.monotonic()
        end = self.app.until(what, lambda: self.said(words, since), limit)
        return end, time.monotonic() - began


HANGS = r"The disk of {} doesn't answer"
SHOWS = r"VO: \[libmpv\] {}x90"


def still_answers(app):
    """The window goes on while the folder is silent. Timed here: one question can wait longer than until() does."""
    asked = time.monotonic()
    app.seen = len(app.ipc.events)
    app.send("vp-test-frames")
    app.until("the window stood still while the folder was silent", app.answered, 5)
    if time.monotonic() - asked > 5:
        raise h.Fail(f"the window stood still for {time.monotonic() - asked:.1f} s while the folder was silent")


def start(args, share, mount):
    """Opened from a folder that is silent already."""
    share.silent()
    watch = Watch(args, [mount.path("start/START.y4m")], share)
    with watch as app:
        app.seen = len(app.ipc.events)
        app.send("vp-test-frames")
        app.until("the window did not answer", app.answered, 10)
        up = time.monotonic() - watch.began
        for _ in range(4):   # it can also stand still only once it asks for the film
            time.sleep(1)
            still_answers(app)
        if not share.held:
            raise h.NotChecked("the folder was asked nothing: this computer knew the answer")
        if watch.said(SHOWS.format(160)):
            raise h.NotChecked("the film came though the folder was silent")
        share.free.set()
        _, took = watch.until("the film did not play once its folder answered", SHOWS.format(160), 40)
        if up > 10:
            raise h.Fail(f"the window came up only after {up:.1f} s")
        return f"the window was there after {up:.1f} s, and the film came {took:.1f} s after its folder answered"


def after_next(args, share, mount):
    """Next to a film whose folder is silent, and Next again to one on this computer."""
    here = [os.path.join(args.box, name) for name in ("A.y4m", "C.y4m")]
    for path, width, seconds in zip(here, (224, 160), (SECONDS, 6)):
        with open(path, "wb") as f:
            f.write(film(width, seconds))
    watch = Watch(args, [here[0], mount.path("next/B.y4m"), here[1]], share)
    with watch as app:
        app.plays("A.y4m", 1, 60)
        at = len(app.said())
        share.silent()
        pressed = time.monotonic()
        app.send("vp-test-next")
        at, _ = watch.until("Next did not ask for the film in the network folder", r"Playing 2/3", 10, at)
        came = SHOWS.format(192) + "|" + HANGS.format("B.y4m")
        end, _ = watch.until("nothing was said of the folder that doesn't answer", came, 25, at)
        said = time.monotonic() - pressed
        if not share.held:
            raise h.NotChecked("the folder was asked nothing: this computer knew the answer")
        if not watch.said(HANGS.format("B.y4m"), at):
            raise h.NotChecked("the film came though the folder was silent")
        pressed = time.monotonic()
        app.send("vp-test-next")
        at, _ = watch.until("the second Next did nothing", r"Playing 3/3", 25, end)
        watch.until("the film on this computer did not play", SHOWS.format(160), 25, at)
        took = time.monotonic() - pressed
        share.free.set()
        watch.ends()
        if said > 15 or took > 8:
            raise h.Fail(f"it was said {said:.1f} s after Next, and the second Next took {took:.1f} s")
        return f"it was said {said:.1f} s after Next, and the next film showed {took:.1f} s after the second"


def midway(args, share, mount):
    """The folder falls silent as the film plays, and answers again later."""
    name = "/midway/MIDWAY.y4m"
    share.held, share.stops_at[name] = 0, STOPS * FPS * FRAME
    watch = Watch(args, [mount.path(name[1:])], share)
    with watch as app:
        end = time.monotonic() + 15
        while not watch.said(SHOWS.format(160)):
            if time.monotonic() > end:
                share.stops_at.pop(name, None)
                if share.held:
                    share.free.set()
                    watch.until("the film did not play once its folder answered", SHOWS.format(160), 40)
                    if h.IS_MAC:   # it should hand a film on as it comes: this may be the app or macOS
                        raise h.NotChecked("the film did not show before its folder answered again")
                    raise NotHere("this system fetches a whole film before it opens it; "
                                  "it played once its folder answered")
                raise h.NotChecked("the film did not play from the network folder")
            time.sleep(.05)
        while not share.held:
            if app.proc.poll() is not None or time.monotonic() > end + 25:
                watch.over = app.proc.poll() == 0
                raise h.NotChecked("the film came whole before its folder fell silent")
            time.sleep(.05)
        watch.until("nothing was said of the folder that doesn't answer", HANGS.format("MIDWAY.y4m"), 40)
        still_answers(app)
        share.free.set()
        app.plays("MIDWAY.y4m", STOPS + 3, 40)
        watch.ends()
        return "it was said, and the film played on to its end"


def part(case, args, share, mount):
    still_in(mount)
    try:
        return case(args, share, mount)
    except (h.Fail, h.IpcError):
        still_in(mount)
        raise


def still_in(mount):
    """macOS may take a folder out whose server is silent (that is what -S
    does, instead of a window that asks the person): the parts then say
    nothing of the app."""
    if h.IS_MAC and not mount.at_hand and not mount.is_in(mount.at):
        raise h.NotChecked("macOS took the test's network folder out while it was silent")


def first_look(path):
    """What a file in the folder holds. On a thread, as macOS may first ask the
    person whether network folders may be read, and nobody is there to answer."""
    got = []

    def read():
        try:
            with open(path, "rb") as f:
                got.append(f.read())
        except OSError as e:
            got.append(e)
    thread = threading.Thread(target=read, daemon=True)
    thread.start()
    thread.join(30)
    if not got or isinstance(got[0], OSError):
        raise h.NotChecked("the test's network folder can't be read: "
                           + (str(got[0]) if got else "no answer within 30 s (the system may be asking for a permission)"))
    return got[0]


def check(args, faults, unchecked):
    """Runs the parts, and adds what the player did wrong and what could not be checked: a stop loses neither."""
    share, same = Folder(), film(160)
    share.films = {"/look/LOOK.y4m": same[:200000], "/start/START.y4m": same, "/next/B.y4m": film(192), "/midway/MIDWAY.y4m": same}
    args.run = None
    try:
        with h.STOP.after_this():
            args.run = Run.new(args.work)
        args.box = tempfile.mkdtemp(dir=args.run.app_folder)
        if args.port_file:
            with open(args.port_file, "w") as f:
                f.write(str(share.server_port))
            time.sleep(6)
        mount = Mount(share.server_port, args.run.folder, args.run.app_folder, args.folder)
        mount.put_in()
        if first_look(mount.path("look/LOOK.y4m")) != same[:200000]:
            raise h.NotChecked("the test's network folder gives other bytes than it has")
        for name, case in (("start", start), ("next", after_next), ("midway", midway)):
            try:
                h.say(f"  {name}: {part(case, args, share, mount)}")
            except (h.Fail, h.IpcError) as e:
                faults.append(f"{name}: {e}")
                h.say(f"  {name}: FAIL: {e}")
            except NotHere as e:
                h.say(f"  {name}: not possible here: {e}")
            except h.NotChecked as e:
                unchecked.append(f"{name}: {e}")
                h.say(f"  {name}: NOT CHECKED: {e}")
            finally:
                share.free.set()
    except (h.NotChecked, h.Stopped, OSError) as e:
        unchecked.append(str(e))
    finally:
        if args.run:
            try:
                h.clean_up(args.run, unchecked)
            except h.Stopped as e:   # stopped just before it, or in it: it is said once only, so this one is whole
                unchecked.append(str(e))
                h.clean_up(args.run, unchecked)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    what = p.add_mutually_exclusive_group(required=True)
    what.add_argument("--app")
    what.add_argument("--clean-up", action="store_true", help="only clean up after a run that was killed")
    p.add_argument("--work", default=os.path.join(h.ROOT, "build", "network-folder"), help="where the runs' folders are made")
    p.add_argument("--port-file", help="for a trial: write the port here, and use --folder")
    p.add_argument("--folder", help="for a trial: where the test's folder is mounted already")
    args = p.parse_args()
    args.work = os.path.abspath(args.work)
    sys.stdout.reconfigure(errors="replace")
    h.STOP.listen()
    h.DISKS[:] = [Mount]   # what Run.clean_up() takes out
    faults, unchecked = [], []
    free_children = h.end_children_with_me() if h.IS_WINDOWS else lambda: None
    try:
        os.makedirs(args.work, exist_ok=True)
        with h.only_one(args.work):
            for run in Run.left_behind(args.work):
                h.say("cleaning up after a run that was killed")
                with contextlib.suppress(h.NotChecked), h.STOP.after_this():
                    Mount.take_out_of(run.folder)   # first: its player may still wait for the folder
                h.clean_up(run, unchecked)
            if args.app:
                if not os.path.isfile(args.app):
                    raise h.NotChecked(f"no app at {args.app}")
                check(args, faults, unchecked)
    except (h.NotChecked, h.Stopped, OSError) as e:
        unchecked.append(str(e))
    free_children()
    h.say("FAIL: " + "; ".join(faults + unchecked) if faults
          else "NOT CHECKED: " + "; ".join(unchecked) if unchecked else "PASS")
    return 1 if faults or unchecked else 0


if __name__ == "__main__":
    sys.exit(main())
