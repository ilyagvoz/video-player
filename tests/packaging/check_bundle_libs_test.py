#!/usr/bin/env python3
"""Tests packaging/macos/check-bundle-libs.py on any machine (run by ctest).

Builds small app bundles of Mach-O files here (headers and load commands, as
dyld reads them; universal files too), breaks each one a single way, and
checks that the checker fails, naming the culprit, and passes the clean one.
Also checks the run-time half on dyld logs in the format macOS writes
("dyld[<pid>]: <UUID> <path>", dyld's Loader::logLoad), and that make-dmg.sh
signs the app only after the checker may have changed it.

Usage: check_bundle_libs_test.py            (exit 0 when every case holds)
"""

import importlib.util
import io
import os
import plistlib
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
CHECKER = os.path.join(REPO, "packaging", "macos", "check-bundle-libs.py")

_spec = importlib.util.spec_from_file_location("check_bundle_libs", CHECKER)
cbl = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(cbl)

CPU = {"arm64": 0x0100000C, "x86_64": 0x01000007}
MH = {"executable": 2, "dylib": 6, "bundle": 8}
KIND = {"load": 0xC, "weak": 0x80000018, "reexport": 0x8000001F}


# --- writing Mach-O files -----------------------------------------------------------

def _str_cmd(cmd, fixed, text):
    raw = text.encode() + b"\0"
    size = (fixed + len(raw) + 7) // 8 * 8
    return cmd, size, raw


def _slice(arch, filetype, ident=None, deps=(), rpaths=()):
    cmds = b""
    n = 0
    if ident is not None:
        c, size, raw = _str_cmd(0xD, 24, ident)
        cmds += struct.pack("<IIIIII", c, size, 24, 2, 0x10000, 0x10000) + raw.ljust(size - 24, b"\0")
        n += 1
    for kind, name in deps:
        c, size, raw = _str_cmd(KIND[kind], 24, name)
        cmds += struct.pack("<IIIIII", c, size, 24, 2, 0x10000, 0x10000) + raw.ljust(size - 24, b"\0")
        n += 1
    for r in rpaths:
        c, size, raw = _str_cmd(0x8000001C, 12, r)
        cmds += struct.pack("<III", c, size, 12) + raw.ljust(size - 12, b"\0")
        n += 1
    hdr = struct.pack("<IiiIIIII", 0xFEEDFACF, CPU[arch], 0, MH[filetype], n, len(cmds), 0x85, 0)
    return hdr + cmds + b"\0" * 64


def write_macho(path, filetype, ident=None, deps=(), rpaths=(), archs=("arm64",), per_arch=None):
    """per_arch: {arch: {"deps": ..., "rpaths": ...}} overrides for one slice."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    slices = []
    for a in archs:
        o = (per_arch or {}).get(a, {})
        slices.append((a, _slice(a, filetype, ident, o.get("deps", deps), o.get("rpaths", rpaths))))
    if len(slices) == 1:
        data = slices[0][1]
    else:
        data = struct.pack(">II", 0xCAFEBABE, len(slices))
        off = 4096
        body = b""
        for a, blob in slices:
            data += struct.pack(">iiIII", CPU[a], 0, off, len(blob), 12)
            body += blob.ljust(4096, b"\0")
            off += 4096
        data = data.ljust(4096, b"\0") + body
    with open(path, "wb") as f:
        f.write(data)


def fake_install_name_tool(argv):
    """install_name_tool -delete_rpath <path> <file>, for the files above."""
    if len(argv) != 3 or argv[0] != "-delete_rpath":
        print("fake install_name_tool: unsupported %r" % (argv,))
        return 2
    rpath, path = argv[1], argv[2]
    slices = cbl.read_macho(path)
    if not all(rpath in s.rpaths for s in slices):
        print("no LC_RPATH load command with path: %s" % rpath)
        return 1
    archs = [s.arch for s in slices]
    per = {}
    for s in slices:
        rp = list(s.rpaths)
        rp.remove(rpath)
        per[s.arch] = {"deps": s.deps, "rpaths": rp}
    write_macho(path, slices[0].filetype, slices[0].id, archs=archs, per_arch=per)
    return 0


# --- a clean app, as macdeployqt leaves it --------------------------------------------

UNIVERSAL = ("arm64", "x86_64")


def make_app(root):
    app = os.path.join(root, "Video Player.app")
    c = os.path.join(app, "Contents")
    os.makedirs(os.path.join(c, "MacOS"))
    with open(os.path.join(c, "Info.plist"), "wb") as f:
        plistlib.dump({"CFBundleExecutable": "VideoPlayer"}, f)
    fw = os.path.join(c, "Frameworks")
    qt = lambda n: "@rpath/%s.framework/Versions/A/%s" % (n, n)
    write_macho(os.path.join(c, "MacOS", "VideoPlayer"), "executable", archs=UNIVERSAL,
                deps=[("load", "/usr/lib/libSystem.B.dylib"),
                      ("load", "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"),
                      ("load", qt("QtCore")), ("load", qt("QtGui")), ("load", qt("QtWidgets")),
                      ("load", "@executable_path/../Frameworks/libmpv.2.dylib")],
                rpaths=["@executable_path/../Frameworks"])
    write_macho(os.path.join(fw, "libmpv.2.dylib"), "dylib", archs=UNIVERSAL,
                ident="@executable_path/../Frameworks/libmpv.2.dylib",
                deps=[("load", "/usr/lib/libSystem.B.dylib"), ("load", "/usr/lib/libc++.1.dylib"),
                      ("load", "/usr/lib/swift/libswiftCore.dylib"),
                      ("load", "@rpath/libswift_Concurrency.dylib"),
                      ("weak", "/System/Library/Frameworks/Metal.framework/Versions/A/Metal")],
                rpaths=["/usr/lib/swift"])
    for name, needs in (("QtCore", []), ("QtDBus", ["QtCore"]), ("QtGui", ["QtCore", "QtDBus"]),
                        ("QtWidgets", ["QtCore", "QtGui"])):
        d = os.path.join(fw, "%s.framework" % name)
        write_macho(os.path.join(d, "Versions", "A", name), "dylib", archs=UNIVERSAL, ident=qt(name),
                    deps=[("load", "/usr/lib/libSystem.B.dylib")] + [("load", qt(n)) for n in needs],
                    rpaths=["@loader_path/../../../"])
        os.symlink("A", os.path.join(d, "Versions", "Current"))
        os.symlink("Versions/Current/" + name, os.path.join(d, name))
    # A plug-in: its own rpath leads nowhere after deployment; dyld finds Qt
    # through the executable's rpath.
    write_macho(os.path.join(c, "PlugIns", "platforms", "libqcocoa.dylib"), "dylib", archs=UNIVERSAL,
                ident="libqcocoa.dylib",
                deps=[("load", qt("QtGui")), ("load", qt("QtCore")), ("load", "/usr/lib/libobjc.A.dylib")],
                rpaths=["@loader_path/../../lib"])
    os.makedirs(os.path.join(c, "Resources"))
    with open(os.path.join(c, "Resources", "qt.conf"), "w") as f:
        f.write("[Paths]\nPlugins = PlugIns\n")
    return app


def run_check(app, *extra):
    out = io.StringIO()
    old = sys.stdout
    sys.stdout = out
    try:
        rc = cbl.main([app] + list(extra))
    finally:
        sys.stdout = old
    return rc, out.getvalue()


# --- the cases ---------------------------------------------------------------------

FAILURES = []


def expect(name, rc, out, want_rc, *must_contain):
    ok = rc == want_rc and all(m in out for m in must_contain)
    print("%-4s %s" % ("ok" if ok else "FAIL", name))
    if not ok:
        FAILURES.append(name)
        print("     exit %s, wanted %s; must contain %r\n%s" % (rc, want_rc, must_contain,
                                                              "     | " + out.replace("\n", "\n     | ")))


def case(name, want_rc, must, breaker, *extra):
    root = tempfile.mkdtemp(prefix="cbl-")
    try:
        app = make_app(root)
        breaker(app, root)
        try:
            rc, out = run_check(app, *extra)
        except Exception as e:   # the checker must end in its own verdict, never a traceback
            rc, out = "exception", "%s: %s" % (type(e).__name__, e)
        expect(name, rc, out, want_rc, *must)
    finally:
        shutil.rmtree(root)


def C(app, *p):
    return os.path.join(app, "Contents", *p)


def exe(app):
    return C(app, "MacOS", "VideoPlayer")


def rewrite(path, **changes):
    slices = cbl.read_macho(path)
    per = {}
    for s in slices:
        deps = changes["deps"](list(s.deps)) if "deps" in changes else s.deps
        rp = changes["rpaths"](list(s.rpaths)) if "rpaths" in changes else s.rpaths
        if changes.get("only") and s.arch != changes["only"]:
            deps, rp = s.deps, s.rpaths
        per[s.arch] = {"deps": deps, "rpaths": rp}
    write_macho(path, slices[0].filetype, slices[0].id, archs=[s.arch for s in slices], per_arch=per)


def swap(old, new):
    return lambda deps: [(k, new if d == old else d) for k, d in deps]


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--fake-install-name-tool":
        return fake_install_name_tool(sys.argv[2:])
    # The checker's fixes go through this file's stand-in for Apple's tool.
    tool_dir = tempfile.mkdtemp(prefix="cbl-tool-")
    tool = os.path.join(tool_dir, "install_name_tool")
    with open(tool, "w") as f:
        f.write("#!/bin/sh\nexec %s -I %s --fake-install-name-tool \"$@\"\n"
                % (shlex.quote(sys.executable), shlex.quote(os.path.abspath(__file__))))
    os.chmod(tool, 0o755)
    os.environ["INSTALL_NAME_TOOL"] = tool

    mpv = "@executable_path/../Frameworks/libmpv.2.dylib"
    qtgui = "@rpath/QtGui.framework/Versions/A/QtGui"

    case("clean app passes", 0, ["ok: every library"], lambda a, r: None)
    case("clean app passes --fix-rpaths unchanged", 0, ["ok: every library"], lambda a, r: None,
         "--fix-rpaths")

    case("absolute Homebrew path fails", 1,
         ["FAIL: Contents/MacOS/VideoPlayer (arm64): loads /opt/homebrew/lib/libmpv.2.dylib"],
         lambda a, r: rewrite(exe(a), deps=swap(mpv, "/opt/homebrew/lib/libmpv.2.dylib")))
    case("Homebrew path through the data volume fails (not macOS for its /System/ start)", 1,
         ["loads /System/Volumes/Data/opt/homebrew/lib/libmpv.2.dylib"],
         lambda a, r: rewrite(exe(a), deps=swap(mpv, "/System/Volumes/Data/opt/homebrew/lib/libmpv.2.dylib")))

    case("absolute Homebrew path in one slice only fails, naming that slice", 1,
         ["(x86_64): loads /usr/local/opt/zlib/lib/libz.1.dylib"],
         lambda a, r: rewrite(C(a, "Frameworks", "libmpv.2.dylib"), only="x86_64",
                              deps=swap("/usr/lib/libc++.1.dylib", "/usr/local/opt/zlib/lib/libz.1.dylib")))

    case("absolute path into the bundle itself fails (breaks once moved)", 1,
         ["by an absolute path outside the system"],
         lambda a, r: rewrite(exe(a), deps=swap(mpv, C(a, "Frameworks", "libmpv.2.dylib"))))

    def rpath_to_build_folder(a, r):
        build = os.path.join(r, "deps", "Qt", "lib")
        os.makedirs(build)
        shutil.move(C(a, "Frameworks", "QtGui.framework"), build)
        rewrite(exe(a), rpaths=lambda rp: [build] + rp)
    case("@rpath that resolves into the build folder fails", 1,
         ["LC_RPATH", "points outside the app",
          "loads @rpath/QtGui.framework/Versions/A/QtGui from", "deps/Qt/lib/QtGui.framework"],
         rpath_to_build_folder)
    case("--fix-rpaths turns a build-folder rpath into a missing library, never a pass", 1,
         ["removed LC_RPATH", "loads @rpath/QtGui.framework/Versions/A/QtGui, which is not in the app"],
         rpath_to_build_folder, "--fix-rpaths")

    case("an unused rpath to /opt/homebrew/lib fails", 1,
         ["LC_RPATH /opt/homebrew/lib points outside the app"],
         lambda a, r: rewrite(exe(a), rpaths=lambda rp: rp + ["/opt/homebrew/lib"]))
    case("--fix-rpaths removes an unused rpath to /opt/homebrew/lib, then passes", 0,
         ["removed LC_RPATH /opt/homebrew/lib from Contents/MacOS/VideoPlayer", "ok: every library"],
         lambda a, r: rewrite(exe(a), rpaths=lambda rp: rp + ["/opt/homebrew/lib"]), "--fix-rpaths")
    case("--fix-rpaths leaves an rpath that only one slice has, and fails", 1,
         ["is in only some architectures"],
         lambda a, r: rewrite(exe(a), only="arm64", rpaths=lambda rp: rp + ["/opt/homebrew/lib"]),
         "--fix-rpaths")

    case("missing @rpath target fails", 1,
         ["Contents/Frameworks/QtGui.framework/Versions/A/QtGui (arm64): loads "
          "@rpath/QtDBus.framework/Versions/A/QtDBus, which is not in the app"],
         lambda a, r: shutil.rmtree(C(a, "Frameworks", "QtDBus.framework")))

    case("missing @executable_path target fails", 1,
         ["loads @executable_path/../Frameworks/libmpv.2.dylib, which is not in the app"],
         lambda a, r: os.remove(C(a, "Frameworks", "libmpv.2.dylib")))

    def symlink_out(a, r):
        lib = C(a, "Frameworks", "libmpv.2.dylib")
        shutil.move(lib, os.path.join(r, "libmpv.2.dylib"))
        os.symlink(os.path.join(r, "libmpv.2.dylib"), lib)
    case("library that is a symlink to outside the app fails", 1,
         ["loads @executable_path/../Frameworks/libmpv.2.dylib from", "outside the app"], symlink_out)

    def copied_twice(a, r):
        shutil.copy(C(a, "Frameworks", "libmpv.2.dylib"), C(a, "Frameworks", "libmpv.dylib"))
        rewrite(C(a, "Frameworks", "QtCore.framework", "Versions", "A", "QtCore"),
                deps=lambda d: d + [("load", "@loader_path/../../../libmpv.dylib")])
    case("same library copied twice under two names fails", 1,
         ["the same library is in the app twice: Contents/Frameworks/libmpv.2.dylib, "
          "Contents/Frameworks/libmpv.dylib",
          "two libraries have the install name libmpv.2.dylib"], copied_twice)

    case("plug-in loading Qt from Homebrew fails", 1,
         ["Contents/PlugIns/platforms/libqcocoa.dylib (arm64): loads "
          "/opt/homebrew/opt/qt/lib/QtGui.framework/Versions/A/QtGui"],
         lambda a, r: rewrite(C(a, "PlugIns", "platforms", "libqcocoa.dylib"),
                              deps=swap(qtgui, "/opt/homebrew/opt/qt/lib/QtGui.framework/Versions/A/QtGui")))

    def unrelated_rpath(a, r):
        write_macho(C(a, "Private", "libonly.dylib"), "dylib", archs=UNIVERSAL,
                    ident="@rpath/libonly.dylib", deps=[("load", "/usr/lib/libSystem.B.dylib")])
        rewrite(exe(a), deps=lambda d: d + [("load", "@rpath/libonly.dylib")])
        rewrite(C(a, "PlugIns", "platforms", "libqcocoa.dylib"),
                rpaths=lambda rp: rp + ["@loader_path/../../Private"])
    case("an rpath of an image that doesn't load the library doesn't count", 1,
         ["Contents/MacOS/VideoPlayer (arm64): loads @rpath/libonly.dylib, which is not in the app"],
         unrelated_rpath)

    def chain_rpath(a, r):
        # libmpv -> @rpath/libA (its own rpath) -> @rpath/libB: libA has no
        # rpath, so dyld finds libB through libmpv's, the image that loaded libA.
        write_macho(C(a, "Frameworks", "private", "libA.dylib"), "dylib", archs=UNIVERSAL,
                    ident="@rpath/libA.dylib", deps=[("load", "@rpath/libB.dylib")])
        write_macho(C(a, "Frameworks", "private", "libB.dylib"), "dylib", archs=UNIVERSAL,
                    ident="@rpath/libB.dylib", deps=[("load", "/usr/lib/libSystem.B.dylib")])
        rewrite(C(a, "Frameworks", "libmpv.2.dylib"), deps=lambda d: d + [("load", "@rpath/libA.dylib")],
                rpaths=lambda rp: rp + ["@loader_path/private"])
    case("an rpath of the image that loaded this one counts (dyld's load chain)", 0,
         ["ok: every library", "7 bundled libraries are loaded"], chain_rpath)

    case("an @rpath library under a system rpath that macOS doesn't have fails", 1,
         ["Contents/Frameworks/libmpv.2.dylib (x86_64): loads @rpath/libMissingNonSystemLibrary.1.dylib, "
          "which is not in the app"],
         lambda a, r: rewrite(C(a, "Frameworks", "libmpv.2.dylib"), only="x86_64",
                              deps=lambda d: d + [("load", "@rpath/libMissingNonSystemLibrary.1.dylib")]))

    def one_arch_lib(a, r):
        s = cbl.read_macho(C(a, "Frameworks", "libmpv.2.dylib"))[0]
        write_macho(C(a, "Frameworks", "libmpv.2.dylib"), "dylib", ident=s.id, deps=s.deps,
                    rpaths=s.rpaths, archs=("arm64",))
    case("a library without the app's Intel code fails", 1,
         ["Contents/MacOS/VideoPlayer (x86_64): loads @executable_path/../Frameworks/libmpv.2.dylib, "
          "which has no x86_64 code"], one_arch_lib)

    case("relative library path fails", 1, ["loads libfoo.dylib: not an absolute"],
         lambda a, r: rewrite(exe(a), deps=lambda d: d + [("load", "libfoo.dylib")]))

    case("missing weak link passes with a note", 0, ["note:", "weak link @rpath/libextra.dylib"],
         lambda a, r: rewrite(exe(a), deps=lambda d: d + [("weak", "@rpath/libextra.dylib")]))

    case("weak link found outside the app still fails", 1,
         ["loads /opt/homebrew/lib/libextra.dylib"],
         lambda a, r: rewrite(exe(a), deps=lambda d: d + [("weak", "/opt/homebrew/lib/libextra.dylib")]))

    def java_class(a, r):
        with open(C(a, "Resources", "Thing.class"), "wb") as f:
            f.write(struct.pack(">IHH", 0xCAFEBABE, 0, 52) + b"\0" * 32)
    case("a Java class file (same magic as a universal file) is not read as Mach-O", 0,
         ["Checked 7 Mach-O files"], java_class)

    def truncated(a, r):
        with open(C(a, "Frameworks", "libbroken.dylib"), "wb") as f:
            f.write(struct.pack("<IiiIIIII", 0xFEEDFACF, CPU["arm64"], 0, 6, 3, 4096, 0, 0))
    case("an unreadable Mach-O file fails", 1, ["libbroken.dylib: unreadable Mach-O file"], truncated)

    # An Info.plist the checker can't use: it finds the executable by its
    # type instead, never stopping in a traceback.
    def info_plist(content):
        def breaker(a, r):
            with open(C(a, "Info.plist"), "wb") as f:
                f.write(content)
        return breaker
    for what, content in (
            ("a list, not a dictionary", plistlib.dumps(["VideoPlayer"])),
            ("a string, not a dictionary", plistlib.dumps("VideoPlayer")),
            ("CFBundleExecutable a number", plistlib.dumps({"CFBundleExecutable": 7})),
            ("CFBundleExecutable a list", plistlib.dumps({"CFBundleExecutable": ["VideoPlayer"]})),
            ("broken XML", b"<?xml version='1.0'?><plist><dict><key>CFBundleExecutable</key>"),
            ("not a plist", b"\x00\x01 not a plist")):
        case("Info.plist %s: the executable is found by its type" % what, 0,
             ["ok: every library", "Checked 7 Mach-O files"], info_plist(content))
    def no_exe(a, r):
        info_plist(plistlib.dumps(["x"]))(a, r)
        os.remove(exe(a))
    case("Info.plist a list and no executable: the checker's own failure", 1,
         ["no main executable"], no_exe)

    # --- the run-time half: dyld's own list -------------------------------------------
    root = tempfile.mkdtemp(prefix="cbl-")
    try:
        app = make_app(root)
        real = os.path.realpath(app)

        def log(name, lines, want_rc, *must):
            p = os.path.join(root, "dyld-%d.log" % len(os.listdir(root)))
            with open(p, "w") as f:
                f.write("\n".join(lines) + "\n")
            rc, out = run_check(app, "--dyld-log", p)
            expect("dyld log: " + name, rc, out, want_rc, *must)

        uuid = "<4C4C44D3-5555-3144-A1B2-0123456789AB>"
        clean = [
            "dyld[4242]: %s /usr/lib/libSystem.B.dylib" % uuid,
            "dyld[4242]: %s /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" % uuid,
            "dyld[4242]: %s %s/Contents/Frameworks/QtCore.framework/Versions/A/QtCore" % (uuid, real),
            "dyld[4242]: %s %s/Contents/Frameworks/libmpv.2.dylib" % (uuid, real),
            "[ffmpeg] VO: [libmpv] 160x90 yuv420p",
            "dyld[4242]: move delayed to loaded: QtDBus",
            "dyld[4242]: %s %s/Contents/PlugIns/platforms/libqcocoa.dylib" % (uuid, real),
            "dyld[4242]: %s /System/Volumes/Preboot/Cryptexes/OS/System/Library/Frameworks/WebKit.framework/WebKit" % uuid,
        ]
        log("clean run passes", clean, 0, "ok: every library", "3 from the app")
        log("Homebrew library at run time fails", clean + [
            "dyld[4242]: %s /opt/homebrew/Cellar/libass/0.17.3/lib/libass.9.dylib" % uuid], 1,
            "FAIL: the app loaded /opt/homebrew/Cellar/libass/0.17.3/lib/libass.9.dylib")
        log("plug-in from the build folder at run time fails", clean + [
            "dyld[4242]: %s /Users/me/video-player/deps/Qt/plugins/imageformats/libqjpeg.dylib" % uuid], 1,
            "FAIL: the app loaded /Users/me/video-player/deps/Qt/plugins/imageformats/libqjpeg.dylib")
        log("/usr/local (Intel Homebrew) fallback at run time fails", clean + [
            "%s /usr/local/lib/libfreetype.6.dylib" % uuid], 1, "/usr/local/lib/libfreetype.6.dylib")
        log("this Mac's audio plug-in is a note, not a failure", clean + [
            "dyld[4242]: %s /Library/Audio/Plug-Ins/HAL/BlackHole.driver/Contents/MacOS/BlackHole" % uuid],
            0, "note: loaded /Library/Audio/Plug-Ins/HAL/BlackHole.driver")
        # Add-ons macOS may load into any app from this Mac's own folders
        # (/Library and each user's ~/Library): notes, never failures.
        addons = [
            "/Users/me/Library/Input Methods/Squirrel.app/Contents/MacOS/Squirrel",
            "/Library/Input Methods/GoogleJapaneseInput.app/Contents/MacOS/GoogleJapaneseInput",
            "/Users/me/Library/Audio/Plug-Ins/Components/Reverb.component/Contents/MacOS/Reverb",
            "/Library/Audio/Plug-Ins/Components/Synth.component/Contents/MacOS/Synth",
            "/Library/Audio/Plug-Ins/HAL/Loopback.driver/Contents/MacOS/Loopback",
            "/Library/CoreMediaIO/Plug-Ins/DAL/VirtualCam.plugin/Contents/MacOS/VirtualCam",
            "/Library/Video/Professional Video Workflow Plug-Ins/AppleProResRAW.bundle/Contents/MacOS/AppleProResRAW",
            "/Users/me/Library/Components/Old.component/Contents/MacOS/Old",
            "/Library/QuickTime/Codec.component/Contents/MacOS/Codec",
            "/Library/ColorPickers/Picker.colorPicker/Contents/MacOS/Picker",
            # The same folders seen through the data volume.
            "/System/Volumes/Data/Library/Input Methods/Kotoeri.app/Contents/MacOS/Kotoeri",
            "/System/Volumes/Data/Users/me/Library/Audio/Plug-Ins/Components/Delay.component/Contents/MacOS/Delay",
        ]
        for a in addons:
            log("add-on " + a.split("/")[-1] + " is a note, not a failure", clean + [
                "dyld[4242]: %s %s" % (uuid, a)], 0, "note: loaded " + a, "an add-on", "ok: every library")
        log("every kind of add-on at once passes, each listed", clean + [
            "dyld[4242]: %s %s" % (uuid, a) for a in addons], 0,
            "%d add-ons from this Mac's add-on folders" % len(addons), *["note: loaded " + a for a in addons])
        old_home = os.environ.get("HOME")
        os.environ["HOME"] = "/Volumes/Data/home/me"   # a home folder outside /Users
        try:
            log("an add-on in this user's own ~/Library, wherever home is, is a note", clean + [
                "dyld[4242]: %s /Volumes/Data/home/me/Library/Input Methods/X.app/Contents/MacOS/X" % uuid],
                0, "note: loaded /Volumes/Data/home/me/Library/Input Methods/X.app")
        finally:
            if old_home is None:
                del os.environ["HOME"]
            else:
                os.environ["HOME"] = old_home
        log("an image with no UUID is read too (dyld prints <no uuid>)", clean + [
            "dyld[4242]: <no uuid> /opt/homebrew/lib/libnouuid.dylib"], 1,
            "FAIL: the app loaded /opt/homebrew/lib/libnouuid.dylib")

        # Still failures, naming the file: the app's own kind of library from
        # anywhere but the app and macOS, also beside a harmless add-on.
        outside = [
            "/opt/homebrew/Cellar/mpv/0.42.0/lib/libmpv.2.dylib",
            "/opt/homebrew/opt/qt/lib/QtCore.framework/Versions/A/QtCore",
            "/usr/local/Cellar/ffmpeg/8.0/lib/libavcodec.62.dylib",
            "/opt/local/lib/libavformat.62.dylib",                       # MacPorts
            "/opt/homebrew/Library/Input Methods/x.dylib",               # Homebrew's own Library folder
            "/Library/Frameworks/Vendor.framework/Versions/A/Vendor",    # not an add-on folder
            "/Users/me/Library/Python/3.9/lib/libfoo.dylib",             # ~/Library, not an add-on folder
            "/Users/me/video-player/deps/Library/Input Methods/libqjpeg.dylib",  # a build folder
            "/Users/me/Qt/6.10.1/macos/plugins/platforms/libqcocoa.dylib",
            "/Library/Input Methods/../../opt/homebrew/lib/libass.9.dylib",
            "/Library/Developer/CommandLineTools/usr/lib/swift/macosx/libswiftCore.dylib",
            # A folder whose name only starts like an add-on folder's.
            "/Library/VideoX/libfoo.dylib",
            "/Library/Input MethodsX/libfoo.dylib",
            "/Users/me/Library/ComponentsOld/libfoo.dylib",
            "/Users/me/Library/QuickTimeX/libfoo.dylib",
            # A home folder's Library is one only at the start of the path.
            "/opt/homebrew/Users/me/Library/Input Methods/libfoo.dylib",
            "/Volumes/Ext/Users/me/Library/Components/libfoo.dylib",
            # The two above fail even with the anchor gone, as the add-on
            # folder is looked for at the matched length from the path's
            # start. These two are lined up so that, without the anchor,
            # that length lands on "Video/" and "Components/": only the
            # anchor fails them.
            "/opt/homebrew1/Users/xVideo/Library/libfoo.dylib",
            "/Volumes/Ext/abcdef/Users/xComponents/Library/libfoo.dylib",
            # /Users/Shared is not a home: macOS loads no add-ons from it.
            "/Users/Shared/Library/Input Methods/libfoo.dylib",
            # Through the data volume: still Homebrew, not macOS.
            "/System/Volumes/Data/opt/homebrew/lib/libmpv.2.dylib",
            "/System/Volumes/Data/usr/local/lib/libavcodec.62.dylib",
            "/System/Volumes/Data/Library/Frameworks/Vendor.framework/Vendor",
        ]
        for o in outside:
            log("outside library fails: " + o, clean + [
                "dyld[4242]: %s %s" % (uuid, addons[0]), "dyld[4242]: %s %s" % (uuid, o)], 1,
                "FAIL: the app loaded " + o, "note: loaded " + addons[0])
        log("no dyld list at all fails", ["[ffmpeg] VO: [libmpv] 160x90 yuv420p"], 1,
            "missing or incomplete")
        log("a list with no system library fails", clean[2:4], 1, "missing or incomplete")
    finally:
        shutil.rmtree(root)

    # --- make-dmg.sh signs after the checker may have changed the files ----------------
    with open(os.path.join(REPO, "packaging", "macos", "make-dmg.sh")) as f:
        text = f.read()
    at_check = text.find("check-bundle-libs.py\" \"$APP\" --fix-rpaths")
    at_sign = text.find("codesign --force")
    expect("make-dmg.sh runs the checker with --fix-rpaths before it signs", 0 if 0 <= at_check < at_sign else 1,
           "", 0)
    with open(os.path.join(REPO, "packaging", "macos", "smoke-test.sh")) as f:
        text = f.read()
    ok = ("DYLD_PRINT_LIBRARIES=1" in text and "--dyld-log" in text
          and '"$PY" -I "$CHECK_LIBS" "$APP"\n' in text)
    expect("smoke-test.sh checks the installed app's files and what dyld loaded", 0 if ok else 1, "", 0)
    for script in ("make-dmg.sh", "smoke-test.sh"):
        rc = subprocess.call(["bash", "-n", os.path.join(REPO, "packaging", "macos", script)])
        expect("bash -n " + script, rc, "", 0)

    shutil.rmtree(tool_dir)
    if FAILURES:
        print("\n%d case(s) failed: %s" % (len(FAILURES), ", ".join(FAILURES)))
        return 1
    print("\nall cases hold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
