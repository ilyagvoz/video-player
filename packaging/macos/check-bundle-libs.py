#!/usr/bin/env python3
"""Proves that a macOS app bundle loads no library from outside itself.

An app that still points at Homebrew (/opt/homebrew, /usr/local), a build
folder or any other place on the build Mac starts fine there, and fails on
every other Mac, or on the same Mac after "brew upgrade". This script finds
that before the .dmg is made, and again after the app has run.

  check-bundle-libs.py "Video Player.app"
      Reads every Mach-O file in the bundle (each architecture of a universal
      file separately) and resolves each library it loads the way dyld does:
      @executable_path, @loader_path and @rpath (through the file's own
      LC_RPATH entries, then the main executable's). Fails, naming each file
      and path, when
        - a library resolves outside the bundle (also through a symlink), or
          is named by an absolute path that is not the system's;
        - a library named by @rpath, @loader_path or @executable_path is
          missing from the bundle (a weak link may be missing);
        - an LC_RPATH entry points outside the bundle and the system, where
          dyld would look first on the build Mac;
        - the same library is in the bundle twice (same contents, or same
          install name under two file names): both copies would be loaded.
      The system is /usr/lib and /System (dyld's shared cache; those files
      need not exist on disk).

  check-bundle-libs.py "Video Player.app" --fix-rpaths
      First deletes each LC_RPATH entry that points outside the bundle and
      the system (install_name_tool -delete_rpath), then checks as above.
      This changes the files: sign the app again afterwards. It can only
      turn a hidden dependence on the build Mac into a "missing" failure,
      never hide one.

  check-bundle-libs.py "Video Player.app" --dyld-log LOG
      Checks what the app really loaded when it ran with
      DYLD_PRINT_LIBRARIES=1 (dyld writes "dyld[<pid>]: <UUID> <path>" for
      each image to stderr): fails on any image outside the bundle and the
      system, naming it, and when the log holds no such list at all. An
      add-on that macOS itself may load into any app from this Mac's own
      add-on folders (input methods, audio and video plug-ins, camera
      plug-ins and the like, in /Library or a user's ~/Library) is not the
      app's: it is listed as a note, never a failure. A library from
      Homebrew, MacPorts, a build folder or any other place still fails.

Standard library only; runs with the Python 3.9 that comes with the Xcode
command line tools, and on Linux for the tests
(tests/packaging/check_bundle_libs_test.py).
"""

import argparse
import hashlib
import os
import plistlib
import re
import struct
import subprocess
import sys

LC_REQ_DYLD = 0x80000000
LC_LOAD_DYLIB = 0xC
LC_ID_DYLIB = 0xD
LC_LAZY_LOAD_DYLIB = 0x20
LC_LOAD_WEAK_DYLIB = 0x18 | LC_REQ_DYLD
LC_RPATH = 0x1C | LC_REQ_DYLD
LC_REEXPORT_DYLIB = 0x1F | LC_REQ_DYLD
LC_LOAD_UPWARD_DYLIB = 0x23 | LC_REQ_DYLD
LOAD_COMMANDS = {
    LC_LOAD_DYLIB: "load",
    LC_LOAD_WEAK_DYLIB: "weak",
    LC_REEXPORT_DYLIB: "reexport",
    LC_LAZY_LOAD_DYLIB: "lazy",
    LC_LOAD_UPWARD_DYLIB: "upward",
}
CPU_NAMES = {
    7: "i386",
    0x01000007: "x86_64",
    12: "arm",
    0x0100000C: "arm64",
    0x0200000C: "arm64_32",
}
FILE_TYPES = {1: "object", 2: "executable", 6: "dylib", 8: "bundle"}

# Where macOS keeps its own libraries (most only inside dyld's shared cache).
SYSTEM_PREFIXES = ("/usr/lib/", "/System/", "/Library/Apple/")
# What macOS may add to any app's process at run time, from this Mac's own
# add-on folders: input methods, Audio Units and audio drivers, QuickTime
# components, camera (CoreMediaIO) plug-ins, professional video codecs
# (/Library/Video/Professional Video Workflow Plug-Ins, loaded by
# VideoToolbox), colour pickers, Core Image units and the like. They are
# another program's, installed on this Mac, not the app's own dependencies,
# so the run-time check lists them as notes and does not fail on them. The
# same folders exist in /Library and in each user's ~/Library. Nothing the
# app ships, and no package manager (Homebrew, MacPorts) or build folder,
# puts a library here.
HOST_ADDON_FOLDERS = (
    "Input Methods/",
    "InputManagers/",
    "Audio/Plug-Ins/",
    "Audio/MIDI Drivers/",
    "Components/",
    "QuickTime/",
    "CoreMediaIO/",
    "Video/",
    "ColorPickers/",
    "Graphics/",
    "Contextual Menu Items/",
    "ScriptingAdditions/",
    "Spelling/",
)
# A user's home folder in dyld's list (dyld prints real paths). /Users/Shared
# is a folder that every user may write to, not anyone's home: macOS loads
# no add-ons from it.
_USER_LIBRARY = re.compile(r"^(?:/Users/(?!Shared/)[^/]+|/private/var/root|/var/root)/Library/")
# The data volume, where /Library, /Users, /opt and /usr/local really are
# (macOS links them into the root folder). A path through it is the same
# file as the path without it, and is judged that way: never as part of
# macOS for its /System/ start.
_DATA_VOLUME = "/System/Volumes/Data"


def _firmlinked(path):
    """The normalised path, as seen from the root folder (without the data
    volume's /System/Volumes/Data prefix)."""
    p = os.path.normpath(path)
    if p.startswith(_DATA_VOLUME + "/"):
        p = p[len(_DATA_VOLUME):]
    return p


class MachOError(Exception):
    pass


class Slice:
    """One architecture of a Mach-O file: what it loads and where it looks."""

    def __init__(self, arch, filetype):
        self.arch = arch
        self.filetype = filetype
        self.id = None          # LC_ID_DYLIB
        self.deps = []          # (kind, path) in load-command order
        self.rpaths = []        # LC_RPATH entries in order


def _cstr(blob, start):
    end = blob.find(b"\0", start)
    if end < 0:
        end = len(blob)
    return blob[start:end].decode("utf-8", "surrogateescape")


def _parse_thin(data, offset, size):
    if size < 28:
        raise MachOError("truncated header")
    magic_le = struct.unpack_from("<I", data, offset)[0]
    if magic_le in (0xFEEDFACE, 0xFEEDFACF):
        e = "<"
    elif magic_le in (0xCEFAEDFE, 0xCFFAEDFE):
        e = ">"
    else:
        raise MachOError("not a Mach-O slice")
    magic = struct.unpack_from(e + "I", data, offset)[0]
    is64 = magic == 0xFEEDFACF
    cputype, _sub, filetype, ncmds, sizeofcmds, _flags = struct.unpack_from(e + "iiIIII", data, offset + 4)
    hdr = 32 if is64 else 28
    if hdr + sizeofcmds > size:
        raise MachOError("load commands run past the end of the file")
    s = Slice(CPU_NAMES.get(cputype & 0xFFFFFFFF, "cpu%#x" % (cputype & 0xFFFFFFFF)),
              FILE_TYPES.get(filetype, "type%d" % filetype))
    pos = offset + hdr
    end = pos + sizeofcmds
    for _ in range(ncmds):
        if pos + 8 > end:
            raise MachOError("load command runs past sizeofcmds")
        cmd, cmdsize = struct.unpack_from(e + "II", data, pos)
        if cmdsize < 8 or pos + cmdsize > end:
            raise MachOError("bad load command size")
        blob = data[pos:pos + cmdsize]
        if cmd in LOAD_COMMANDS or cmd == LC_ID_DYLIB or cmd == LC_RPATH:
            name_off = struct.unpack_from(e + "I", blob, 8)[0]
            if name_off >= cmdsize:
                raise MachOError("bad string offset in load command")
            name = _cstr(blob, name_off)
            if cmd == LC_ID_DYLIB:
                s.id = name
            elif cmd == LC_RPATH:
                s.rpaths.append(name)
            else:
                s.deps.append((LOAD_COMMANDS[cmd], name))
        pos += cmdsize
    return s


def read_macho(path):
    """Returns the file's slices, or None when it is not a Mach-O file."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 8:
        return None
    magic_be = struct.unpack_from(">I", data, 0)[0]
    if magic_be in (0xCAFEBABE, 0xCAFEBABF):
        nfat = struct.unpack_from(">I", data, 4)[0]
        # 0xCAFEBABE is also a Java class file, whose "count" is its version (45+).
        if nfat == 0 or nfat > 20:
            return None
        is64 = magic_be == 0xCAFEBABF
        slices = []
        for i in range(nfat):
            if is64:
                _cpu, _sub, off, size, _align, _res = struct.unpack_from(">iiQQII", data, 8 + i * 32)
            else:
                _cpu, _sub, off, size, _align = struct.unpack_from(">iiIII", data, 8 + i * 20)
            if off + size > len(data):
                raise MachOError("universal file: slice %d runs past the end" % i)
            slices.append(_parse_thin(data, off, size))
        return slices
    magic_le = struct.unpack_from("<I", data, 0)[0]
    if magic_le in (0xFEEDFACE, 0xFEEDFACF, 0xCEFAEDFE, 0xCFFAEDFE):
        return [_parse_thin(data, 0, len(data))]
    return None


# --- the bundle -----------------------------------------------------------------

def _under(path, root):
    return path == root or path.startswith(root + os.sep)


def is_system(path):
    return _firmlinked(path).startswith(SYSTEM_PREFIXES)


_CACHE_LOOKUP = []


def system_has(path):
    """Whether macOS provides this system library, so that an @rpath search
    stops there. On a Mac: the file, or dyld's shared cache (most system
    libraries exist only there). Elsewhere (the tests): only the Swift
    runtime, the one kind of system library that apps load by @rpath."""
    if os.path.exists(path):
        return True
    if sys.platform == "darwin":
        if not _CACHE_LOOKUP:
            fn = None
            try:
                import ctypes
                fn = ctypes.CDLL(None)._dyld_shared_cache_contains_path
                fn.argtypes = [ctypes.c_char_p]
                fn.restype = ctypes.c_bool
            except (OSError, AttributeError):
                fn = None
            _CACHE_LOOKUP.append(fn)
        if _CACHE_LOOKUP[0] is not None:
            return bool(_CACHE_LOOKUP[0](os.fsencode(path)))
    p = os.path.normpath(path)
    return p.startswith("/usr/lib/swift/") and os.path.basename(p).startswith("libswift")


class Bundle:
    def __init__(self, app):
        self.app = os.path.abspath(app)
        self.real = os.path.realpath(self.app)
        self.files = {}   # path -> [Slice]
        self.bad = []     # (path, why) unreadable Mach-O files
        for dirpath, dirnames, filenames in os.walk(self.app):
            dirnames.sort()
            for name in sorted(filenames):
                p = os.path.join(dirpath, name)
                if os.path.islink(p) or not os.path.isfile(p):
                    continue
                try:
                    slices = read_macho(p)
                except (MachOError, struct.error) as e:
                    self.bad.append((p, str(e)))
                    continue
                if slices:
                    self.files[p] = slices
        self.exe = self._main_executable()

    def _main_executable(self):
        macos = os.path.join(self.app, "Contents", "MacOS")
        name = None
        info = os.path.join(self.app, "Contents", "Info.plist")
        try:
            with open(info, "rb") as f:
                name = plistlib.load(f).get("CFBundleExecutable")
        except Exception:   # unreadable or not a dictionary: found below by its type
            pass
        if not isinstance(name, str):   # a number, a list...: found below by its type
            name = None
        if name and os.path.join(macos, name) in self.files:
            return os.path.join(macos, name)
        exes = [p for p, sl in self.files.items()
                if os.path.dirname(p) == macos and any(s.filetype == "executable" for s in sl)]
        if len(exes) == 1:
            return exes[0]
        return None

    def rel(self, path):
        for root in (self.app, self.real):
            if _under(path, root):
                return os.path.relpath(path, root)
        return path

    def inside(self, path):
        """True when the path, followed through symlinks, stays in the bundle."""
        return _under(os.path.realpath(path), self.real)

    def lexically_inside(self, path):
        p = os.path.normpath(path)
        return _under(p, os.path.normpath(self.app)) or _under(p, self.real)

    def expand(self, path, loader):
        """@loader_path / @executable_path to a real path; None if impossible."""
        if path.startswith("@loader_path"):
            return os.path.normpath(os.path.dirname(loader) + path[len("@loader_path"):])
        if path.startswith("@executable_path"):
            if self.exe is None:
                return None
            return os.path.normpath(os.path.dirname(self.exe) + path[len("@executable_path"):])
        if path.startswith("/"):
            return os.path.normpath(path)
        return None   # relative to the current directory, or an unknown @ token


def _slice_of(slices, arch):
    for s in slices:
        if s.arch == arch:
            return s
    return None


def check_bundle(bundle, out):
    problems = []
    notes = []

    def problem(path, arch, text):
        problems.append("%s (%s): %s" % (bundle.rel(path), arch, text))

    if not os.path.isdir(bundle.app):
        return ["%s is not a folder" % bundle.app], notes
    for p, why in bundle.bad:
        problems.append("%s: unreadable Mach-O file (%s)" % (bundle.rel(p), why))
    if bundle.exe is None:
        problems.append("no main executable found in Contents/MacOS")
        return problems, notes
    exe_slices = bundle.files[bundle.exe]

    # Every LC_RPATH entry must point into the bundle or the system.
    for p, slices in bundle.files.items():
        for s in slices:
            for r in s.rpaths:
                where = bundle.expand(r, p)
                if where is None:
                    problem(p, s.arch, "LC_RPATH %s is not an absolute, @loader_path or "
                                       "@executable_path path" % r)
                elif is_system(where) or bundle.lexically_inside(where):
                    continue
                else:
                    problem(p, s.arch, "LC_RPATH %s points outside the app: dyld looks for "
                                       "@rpath libraries there first" % r)

    # Walk the load graph the way dyld does, one architecture at a time.
    # dyld resolves @rpath through the loading image's LC_RPATH entries, then
    # those of each image in the chain that loaded it, back to the main
    # executable. Images nothing loads at start (Qt's plug-ins, opened with
    # dlopen) are walked afterwards as if the main executable opened them.
    loaded = set()   # real paths of bundled libraries that something loads
    by_real = {}
    for p in bundle.files:
        by_real.setdefault(os.path.realpath(p), p)
    reported = set()

    def report(path, arch, text):
        if (path, arch, text) not in reported:
            reported.add((path, arch, text))
            problem(path, arch, text)

    def resolve(p, s, chain, kind, dep):
        """Returns the bundled file the dependency loads, or None."""
        weak = kind == "weak"
        if dep.startswith("/") and is_system(dep):
            return None
        if dep.startswith("@rpath/"):
            tail = dep[len("@rpath/"):]
            stack = [(p, r) for r in s.rpaths]
            for owner, os_ in reversed(chain):
                stack += [(owner, r) for r in os_.rpaths]
            for owner, r in stack:
                base = bundle.expand(r, owner)
                if base is None:
                    continue
                cand = os.path.normpath(os.path.join(base, tail))
                if is_system(cand):
                    if system_has(cand):
                        return None
                    continue
                if os.path.isfile(cand):
                    if bundle.inside(cand):
                        return cand
                    report(p, s.arch, "loads %s from %s, outside the app"
                           % (dep, os.path.realpath(cand)))
                    return None
            if weak:
                notes.append("%s (%s): weak link %s is not in the app (dyld skips it)"
                             % (bundle.rel(p), s.arch, dep))
            else:
                report(p, s.arch, "loads %s, which is not in the app (no LC_RPATH entry "
                                  "of it or of what loads it leads to it)" % dep)
            return None
        if dep.startswith("/"):
            report(p, s.arch, "loads %s by an absolute path outside the system: another "
                              "Mac does not have it" % dep)
            return None
        target = bundle.expand(dep, p)
        if target is None:
            report(p, s.arch, "loads %s: not an absolute, @rpath, @loader_path or "
                              "@executable_path path" % dep)
            return None
        if is_system(target):
            return None
        if not os.path.exists(target):
            if weak:
                notes.append("%s (%s): weak link %s is not in the app (dyld skips it)"
                             % (bundle.rel(p), s.arch, dep))
            else:
                report(p, s.arch, "loads %s, which is not in the app" % dep)
            return None
        if bundle.inside(target):
            return target
        report(p, s.arch, "loads %s from %s, outside the app" % (dep, os.path.realpath(target)))
        return None

    archs = [s.arch for s in exe_slices]
    for arch in archs:
        visited = set()
        exe_slice = _slice_of(exe_slices, arch)
        queue = [(bundle.exe, exe_slice, [])]
        roots_done = False
        while True:
            while queue:
                p, s, chain = queue.pop(0)
                if p in visited:
                    continue
                visited.add(p)
                for kind, dep in s.deps:
                    if dep == s.id:
                        continue
                    target = resolve(p, s, chain, kind, dep)
                    if target is None:
                        continue
                    real = os.path.realpath(target)
                    loaded.add(real)
                    tp = by_real.get(real)
                    if tp is None:
                        report(p, s.arch, "loads %s, which is not a Mach-O file" % dep)
                        continue
                    ts = _slice_of(bundle.files[tp], arch)
                    if ts is None:
                        report(p, s.arch, "loads %s, which has no %s code" % (dep, arch))
                        continue
                    queue.append((tp, ts, chain + [(p, s)]))
            if roots_done:
                break
            roots_done = True
            # What nothing loads at start: as if the main executable opened it.
            for p in sorted(bundle.files):
                if p not in visited:
                    ps = _slice_of(bundle.files[p], arch)
                    if ps is not None:
                        queue.append((p, ps, [(bundle.exe, exe_slice)]))
    for p, slices in bundle.files.items():
        for s in slices:
            if s.id and s.id.startswith("/") and not is_system(s.id):
                notes.append("%s (%s): install name is the absolute path %s (harmless at run "
                             "time; nothing in the app links to it)" % (bundle.rel(p), s.arch, s.id))
            if s.arch not in archs:
                # A slice the app never runs (e.g. an extra architecture of a
                # library): still check where it points.
                for kind, dep in s.deps:
                    if dep != s.id:
                        resolve(p, s, [(bundle.exe, exe_slices[0])], kind, dep)

    # The same library twice: two copies would both be loaded (two FFmpegs,
    # two Qt cores), which breaks in odd ways.
    by_hash = {}
    by_id = {}
    for p, slices in bundle.files.items():
        if not any(s.filetype == "dylib" for s in slices):
            continue
        with open(p, "rb") as f:
            by_hash.setdefault(hashlib.sha256(f.read()).hexdigest(), []).append(p)
        ids = set(os.path.basename(s.id) for s in slices if s.id)
        for i in ids:
            by_id.setdefault(i, []).append(p)
    for paths in by_hash.values():
        if len(paths) > 1:
            problems.append("the same library is in the app twice: %s"
                            % ", ".join(bundle.rel(x) for x in paths))
    for name, paths in sorted(by_id.items()):
        if len(paths) > 1:
            problems.append("two libraries have the install name %s: %s"
                            % (name, ", ".join(bundle.rel(x) for x in paths)))

    nslices = sum(len(sl) for sl in bundle.files.values())
    out.write("Checked %d Mach-O files (%d architecture slices) in %s; main executable %s; "
              "%d bundled libraries are loaded by something in the app.\n"
              % (len(bundle.files), nslices, bundle.app, bundle.rel(bundle.exe), len(loaded)))
    return problems, notes


def fix_rpaths(bundle, out, tool):
    """Deletes LC_RPATH entries that point outside the bundle and the system."""
    changed = 0
    failed = []
    for p, slices in bundle.files.items():
        outside = []
        for s in slices:
            for r in s.rpaths:
                where = bundle.expand(r, p)
                if where is not None and (is_system(where) or bundle.lexically_inside(where)):
                    continue
                if r not in outside:
                    outside.append(r)
        for r in outside:
            # install_name_tool changes every slice of a universal file, and
            # refuses when one of them lacks the entry: leave that to the check.
            archs = [s.arch for s in slices if r in s.rpaths]
            if len(archs) < len(slices):
                failed.append("%s: LC_RPATH %s is in only some architectures (%s); not removed"
                              % (bundle.rel(p), r, ", ".join(archs)))
                continue
            for _ in range(8):   # one entry per call; a file may repeat one
                res = subprocess.run([tool, "-delete_rpath", r, p], stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, universal_newlines=True)
                if res.returncode != 0:
                    failed.append("%s: install_name_tool -delete_rpath %s failed: %s"
                                  % (bundle.rel(p), r, res.stdout.strip()))
                    break
                out.write("removed LC_RPATH %s from %s\n" % (r, bundle.rel(p)))
                changed += 1
                if not any(r in s.rpaths for s in read_macho(p)):
                    break
    return changed, failed


# --- what dyld really loaded ------------------------------------------------------

# dyld 4 (Loader::logLoad): "<%s> %s" after the "dyld[<pid>]: " prefix, the
# image's UUID, or "no uuid" for an image without one.
DYLD_LINE = re.compile(r"^(?:dyld\[\d+\]: )?<(?:[0-9A-Fa-f-]*|no uuid)> (/.*)$")


def _home_libraries():
    """This user's ~/Library, as given and as dyld prints it (real path)."""
    out = []
    home = os.path.expanduser("~")
    if home and home != "~" and home != "/":
        for h in (home, os.path.realpath(home)):
            p = h.rstrip("/") + "/Library/"
            if p not in out:
                out.append(p)
    return out


def host_addon(path):
    """True for an add-on that macOS loads into apps from this Mac's own
    add-on folders (/Library/<folder>/, ~/Library/<folder>/)."""
    p = _firmlinked(path)
    lib = None
    if p.startswith("/Library/"):
        lib = "/Library/"
    else:
        m = _USER_LIBRARY.match(p)
        if m:
            lib = m.group(0)
        else:
            for h in _home_libraries():
                if p.startswith(h):
                    lib = h
                    break
    if lib is None:
        return False
    return p[len(lib):].startswith(HOST_ADDON_FOLDERS)


def check_dyld_log(bundle, log_path, out):
    problems = []
    notes = []
    images = []
    with open(log_path, "r", encoding="utf-8", errors="surrogateescape") as f:
        for line in f:
            m = DYLD_LINE.match(line.rstrip("\r\n"))
            if m:
                images.append(m.group(1))
    seen = set()
    inside = 0
    system = 0
    addons = 0
    for img in images:
        if img in seen:
            continue
        seen.add(img)
        if _under(img, bundle.app) or _under(img, bundle.real) or bundle.inside(img):
            inside += 1
        elif is_system(img):
            system += 1
        elif host_addon(img):
            addons += 1
            notes.append("loaded %s: an add-on from this Mac's own add-on folders, which macOS "
                         "may load into any app; not part of the app, so not a failure" % img)
        else:
            problems.append("the app loaded %s, outside the app and the system" % img)
    out.write("dyld listed %d images: %d from the app, %d from the system (macOS), "
              "%d add-ons from this Mac's add-on folders.\n"
              % (len(seen), inside, system, addons))
    if inside == 0 or system == 0:
        problems.append("dyld's list of loaded libraries is missing or incomplete (%d from the "
                        "app, %d from the system): run the app with DYLD_PRINT_LIBRARIES=1 and "
                        "pass its stderr" % (inside, system))
    return problems, notes


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("app", help="the .app bundle")
    ap.add_argument("--fix-rpaths", action="store_true",
                    help="first delete LC_RPATH entries that point outside the app and the system")
    ap.add_argument("--dyld-log", metavar="LOG",
                    help="check the images in this DYLD_PRINT_LIBRARIES log instead of the files")
    ap.add_argument("--install-name-tool", default=os.environ.get("INSTALL_NAME_TOOL", "install_name_tool"),
                    help=argparse.SUPPRESS)
    args = ap.parse_args(argv)
    out = sys.stdout

    bundle = Bundle(args.app)
    if args.dyld_log:
        problems, notes = check_dyld_log(bundle, args.dyld_log, out)
    else:
        fix_failed = []
        if args.fix_rpaths:
            changed, fix_failed = fix_rpaths(bundle, out, args.install_name_tool)
            if changed:
                bundle = Bundle(args.app)
                out.write("removed %d LC_RPATH entries: sign the app again\n" % changed)
        problems, notes = check_bundle(bundle, out)
        problems = fix_failed + problems
    for n in notes:
        out.write("note: %s\n" % n)
    if problems:
        for p in problems:
            out.write("FAIL: %s\n" % p)
        out.write("error: the app is not self-contained: %d problem(s) above. On another Mac "
                  "(or after brew upgrade) it would not start, or would load other copies.\n"
                  % len(problems))
        out.flush()
        return 1
    out.write("ok: every library the app loads is inside it or part of macOS\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
