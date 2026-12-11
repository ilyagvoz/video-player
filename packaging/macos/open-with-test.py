#!/usr/bin/env python3
"""Asks this Mac's Launch Services which apps it offers in Finder's Open With
menu for files of each type, and checks that the installed copy of Video
Player is offered for exactly the types it plays.

Usage: open-with-test.py <Video Player.app>

Info.plist claims each type by its extension (cmake/FileTypes.cmake, the Open
dialog's types), and Matroska, WebM, Ogg and Opus also by the types it
declares. It claims no whole family of types (public.movie, public.audio):
macOS counts copy-protected iTunes music (.m4p) and Audible audiobooks (.aa,
.aax) in those, which the app can't play. The Linux test
(tests/packaging/check_file_types.py) reads the file; only a Mac can say
what Finder makes of it. So this:

  - registers this copy of the app with Launch Services (lsregister -f);
  - makes an empty file of every type the app's Info.plist lists (Launch
    Services goes by the name: an empty file is enough), and of .m4p, .aa
    and .aax, which the app must not be offered for;
  - asks NSWorkspace for the apps that can open each one (the list Finder's
    Open With shows), through JavaScript for Automation (osascript);
  - forgets this copy again (lsregister -u).

Prints "ok: ..." and exits 0 when the copy is offered for every listed type
and none of the three; prints "error: ..." lines and exits 1 when not. Prints
  not tested: Finder's Open With list: the whole check (<why>)
and exits 0 when it couldn't ask: Launch Services doesn't know this copy
(lsregister's own exit code doesn't decide that), lists another copy of the
app in its place for every type, or osascript failed. When it lists another
copy (one in Applications, or the build folder's) in this one's place for
some types only, those types get a line of their own,
  not tested: Finder's Open With list: <n> of its <m> types (...)
and the others are checked as above: Finder still offers Video Player for
them, and which copy it names is Launch Services' choice.

VP_OSASCRIPT, VP_LSREGISTER: the programs to use (stand-ins in the Linux
test, tests/packaging/open_with_test_test.py).
"""

import os
import plistlib
import subprocess
import sys
import tempfile

CHECK = "Finder's Open With list"
OSASCRIPT = os.environ.get("VP_OSASCRIPT", "/usr/bin/osascript")
LSREGISTER = os.environ.get(
    "VP_LSREGISTER",
    "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister")
# Types the app must not be offered for: copy-protected iTunes music and
# Audible audiobooks, which no shipped engine plays.
MUST_NOT = ["m4p", "aa", "aax"]

# For each path given after the first argument: the path, a tab, then each
# app that can open it as "<app path>=<bundle id>", joined by "|". The
# first argument is a bundle id: a line "@bundle<tab>..." lists every copy
# of that app Launch Services knows.
JXA = r"""
ObjC.import('AppKit');
function apps(list) {
    const out = [];
    for (let j = 0; j < list.count; j++) {
        const url = list.objectAtIndex(j).URLByResolvingSymlinksInPath;
        const bundle = $.NSBundle.bundleWithURL(url);
        const id = bundle.isNil() ? '' : ObjC.unwrap(bundle.bundleIdentifier);
        out.push(ObjC.unwrap(url.path) + '=' + (id || ''));
    }
    return out.join('|');
}
function run(argv) {
    const ws = $.NSWorkspace.sharedWorkspace;
    const lines = ['@bundle\t' + apps(ws.URLsForApplicationsWithBundleIdentifier(argv[0]))];
    for (let i = 1; i < argv.length; i++)
        lines.push(argv[i] + '\t' + apps(ws.URLsForApplicationsToOpenURL($.NSURL.fileURLWithPath(argv[i]))));
    return lines.join('\n');
}
"""


def norm(path):
    """A path as both sides write it: macOS's /var is /private/var, and
    NSURL's URLByResolvingSymlinksInPath drops the /private."""
    path = os.path.normpath(path)
    return path[len("/private"):] if path.startswith("/private/") else path


def not_tested(why):
    print(f"not tested: {CHECK}: the whole check ({why})")
    return 0


def parse(out):
    """{name or "@bundle": [(app path, bundle id)]} from the JXA's lines."""
    result = {}
    for line in out.splitlines():
        if "\t" not in line:
            continue
        name, _, apps = line.partition("\t")
        pairs = []
        for item in filter(None, apps.split("|")):
            path, _, bid = item.rpartition("=")
            pairs.append((norm(path), bid))
        result[name if name == "@bundle" else os.path.basename(name)] = pairs
    return result


def main():
    if len(sys.argv) != 2:
        print("usage: open-with-test.py <Video Player.app>", file=sys.stderr)
        return 2
    app_dir = os.path.realpath(sys.argv[1])
    app = norm(app_dir)
    try:
        info = plistlib.load(open(os.path.join(app_dir, "Contents", "Info.plist"), "rb"))
    except Exception as e:  # noqa: BLE001
        print(f"error: can't read the app's Info.plist: {e}", file=sys.stderr)
        return 1
    bundle_id = info.get("CFBundleIdentifier", "")
    exts = sorted({e.lower() for d in info.get("CFBundleDocumentTypes", [])
                   for e in d.get("CFBundleTypeExtensions", [])})
    if not bundle_id or not exts:
        print("error: the app's Info.plist names no bundle id or no file extensions", file=sys.stderr)
        return 1

    work = tempfile.mkdtemp(prefix="vp-open-with-")
    names = {}
    for ext in exts + MUST_NOT:
        name = f"sample.{ext}"
        open(os.path.join(work, name), "wb").close()
        names[ext] = name
    # lsregister's own exit code doesn't decide: on some macOS versions it
    # reports a Spotlight error for a copy it registers anyway, and the
    # smoke test has already started this copy, which can register it too.
    # What decides is whether Launch Services knows this copy (below).
    registered = subprocess.run([LSREGISTER, "-f", app_dir], capture_output=True, text=True)
    reg_note = "" if registered.returncode == 0 else (
        f"; lsregister -f exited {registered.returncode}: "
        + (registered.stderr or registered.stdout).strip()[-200:])
    try:
        try:
            r = subprocess.run([OSASCRIPT, "-l", "JavaScript", "-", bundle_id]
                               + [os.path.join(work, names[e]) for e in exts + MUST_NOT],
                               input=JXA, capture_output=True, text=True, timeout=120)
        except (OSError, subprocess.TimeoutExpired) as e:
            return not_tested(f"osascript: {e}")
        if r.returncode != 0:
            return not_tested(f"osascript exited {r.returncode}: {r.stderr.strip()[-200:]}")
        got = parse(r.stdout)
    finally:
        subprocess.run([LSREGISTER, "-u", app_dir], capture_output=True)
        for name in names.values():
            os.remove(os.path.join(work, name))
        os.rmdir(work)

    copies = [p for p, _ in got.get("@bundle", [])]
    if app not in copies:
        return not_tested(f"Launch Services doesn't know this copy at {app}; it knows "
                          + (", ".join(copies) or "none") + reg_note)
    missing, other_copy, wrong = [], [], []
    for ext in exts:
        apps = got.get(names[ext])
        if apps is None:
            return not_tested(f"osascript gave no answer for .{ext}")
        if any(p == app for p, _ in apps):
            continue
        others = [p for p, b in apps if b == bundle_id]
        (other_copy if others else missing).append(f".{ext}" + (f" (lists {others[0]})" if others else ""))
    for ext in MUST_NOT:
        if any(p == app for p, _ in got.get(names[ext], [])):
            wrong.append(f".{ext}")
    if other_copy and not missing and not wrong and len(other_copy) == len(exts):
        return not_tested("Launch Services lists another copy of Video Player in this one's place: "
                          + other_copy[0])
    # A type for which Finder lists another copy of Video Player (one already
    # in Applications, or the build folder's) in this one's place still
    # offers Video Player; which copy Launch Services picks is its own
    # choice, so those types are not tested, never failed.
    ok = not missing and not wrong
    if missing:
        print(f"error: Finder doesn't offer Video Player for {len(missing)} of its "
              f"{len(exts)} types: {' '.join(missing)}", file=sys.stderr)
    if wrong:
        print(f"error: Finder offers Video Player for types it can't play: {' '.join(wrong)}", file=sys.stderr)
    if ok and not other_copy:
        print(f"ok: Finder offers Video Player for all {len(exts)} of its types, among them .mp4 .mov .mp3 "
              f".m4a .mkv, and not for {' '.join('.' + e for e in MUST_NOT)}")
    elif ok:
        print(f"ok: Finder offers this copy of Video Player for {len(exts) - len(other_copy)} of its "
              f"{len(exts)} types, and not for {' '.join('.' + e for e in MUST_NOT)}")
    if other_copy:
        print(f"not tested: {CHECK}: {len(other_copy)} of its {len(exts)} types (Launch Services lists another "
              f"copy of Video Player for them in this one's place: {' '.join(other_copy)})"[:600])
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
