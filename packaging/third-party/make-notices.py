#!/usr/bin/env python3
"""Writes the third-party notices that ship with the installers.

    packaging/third-party/make-notices.py           # rewrite the files
    packaging/third-party/make-notices.py --check   # fail if they are stale

Inputs, all beside this script:
  components.json       the libraries inside each installer, hand-written
  qt-attributions.json  third-party code inside Qt (tools/import-qt.py)
  texts/                the licence texts and copyright notices, verbatim
                        from each project's sources; texts/common/ holds the
                        shared licences (GPL, LGPL, Apache, MPL) once

Outputs, committed so that a review sees exactly what ships:
  THIRD-PARTY-NOTICES-macos.txt    -> Video Player.app/Contents/Resources/
  THIRD-PARTY-NOTICES-windows.txt  -> the install folder
  THIRD-PARTY-NOTICES-windows-own-engine.txt
                                   -> the install folder instead, when the
                                      build takes Video Player's own libmpv
                                      (packaging/windows/build-libmpv.sh;
                                      cmake/Mpv.cmake picks the file)
  THIRD-PARTY-NOTICES-linux.txt    -> usr/bin/ inside the Linux AppImage,
                                      where packaging/linux/collect-libs.py
                                      adds part 4: the system libraries that
                                      are in it, with their packages' own
                                      copyright files
Each is installed as THIRD-PARTY-NOTICES.txt (cmake/Packaging.cmake,
packaging/linux/make-appimage.sh), and the app's Help menu opens it.

--check also fails when the versions named here no longer match the build:
the library versions in packaging/macos/build-libmpv.sh, the Windows libmpv
package in scripts/ci/get-libmpv-windows.ps1 and what the scripts in
packaging/linux pin. Bump them together. QT_VERSION
below must also match the Qt that the installers are built with; they are
built on the owner's own computers now (packaging/README.md), not in CI, so
CI can no longer check it.
"""
import hashlib
import json
import os
import re
import sys
import textwrap

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

QT_VERSION = "6.10.1"
WIN_LIBMPV_ASSET = "mpv-dev-x86_64-20261204-git-97f1d50712.7z"
WIN_RECIPE = "https://github.com/shinchiro/mpv-winbuild-cmake (commit 75033c1e5b207aee88d0c44a5839331ba64dfb5d, 2026-12-03)"

# Component id -> variables in build-libmpv.sh whose values its version must name.
MAC_VERSION_VARS = {
    "mpv": ["MPV_VER", "MPV_COMMIT"], "ffmpeg": ["FFMPEG_VER"], "dav1d": ["DAV1D_VER"],
    "libplacebo": ["LIBPLACEBO_VER", "LIBPLACEBO_COMMIT"], "libass": ["LIBASS_VER"],
    "harfbuzz": ["HARFBUZZ_VER"], "freetype": ["FREETYPE_VER"], "fribidi": ["FRIBIDI_VER"],
    "libopenmpt": ["LIBOPENMPT_VER"], "libogg": ["LIBOGG_VER"], "libvorbis": ["LIBVORBIS_VER"],
}

COMMON = {
    "GPL-2.0": "GNU General Public License, version 2",
    "GPL-3.0": "GNU General Public License, version 3",
    "LGPL-2.0": "GNU Library General Public License, version 2",
    "LGPL-2.1": "GNU Lesser General Public License, version 2.1",
    "LGPL-3.0": "GNU Lesser General Public License, version 3",
    "Apache-2.0": "Apache License, version 2.0",
    "MPL-2.0": "Mozilla Public License, version 2.0",
}

# Platform "windows-own": the Windows install with Video Player's own libmpv
# (packaging/windows/build-libmpv.sh) in place of shinchiro's. Its engine is
# the components marked "windows-own" (the Mac's engine, built for Windows,
# plus zlib and ANGLE's headers); everything else is the Windows install's.
OWN_SCRIPT = os.path.join(REPO, "packaging", "windows", "build-libmpv.sh")
# Component id -> variables in packaging/windows/build-libmpv.sh whose values its version must name.
OWN_VERSION_VARS = {"own-zlib": ["ZLIB_VER"], "own-angle-headers": ["ANGLE_COMMIT"]}
# The compiler's runtime code linked into that DLL comes with the compiler,
# llvm-mingw, which build-libmpv.sh takes from the Wine check's script.
WINE_SCRIPT = os.path.join(REPO, "scripts", "wine", "build-and-test.sh")
# LLVM's runtime libraries: one entry each, as each has its own licence file;
# build-libmpv.sh names their LLVM (LLVM_VER in the version, LLVM_COMMIT in
# the source) and pins each file's SHA-256 (llvm_licence_sha256 <dir>),
# which texts/own-<dir>/LICENSE.TXT must match.
OWN_LLVM_RUNTIMES = ["libcxx", "libcxxabi", "libunwind", "compiler-rt"]
OWN_TOOLCHAIN_VARS = {"own-mingw-w64-runtime": ["LLVM_MINGW_TAG"]}
for _d in OWN_LLVM_RUNTIMES:
    OWN_TOOLCHAIN_VARS["own-" + _d] = ["LLVM_MINGW_TAG"]
    OWN_VERSION_VARS["own-" + _d] = ["LLVM_VER"]

# What only the Linux AppImage has. Component id -> (script in packaging/linux,
# the variables there whose values its version must name).
LINUX_VERSION_VARS = {
    "linux-libdrm": ("build-engine.sh", ["LIBDRM_VER"]),
    "linux-libdisplay-info": ("build-engine.sh", ["LIBDISPLAY_INFO_VER"]),
    "linux-nvcodec-headers": ("build-engine.sh", ["NVCODEC_VER", "NVCODEC_COMMIT"]),
    "linux-appimage-runtime": ("make-appimage.sh", ["RUNTIME_VER"]),
}

QT_MODULES = {
    "macos": "Qt Core, Qt GUI, Qt Widgets, Qt OpenGL, Qt OpenGL Widgets, Qt SVG, Qt Network and Qt D-Bus "
             "(frameworks in Contents/Frameworks) and their plug-ins (Contents/PlugIns)",
    "windows": "Qt Core, Qt GUI, Qt Widgets, Qt OpenGL, Qt OpenGL Widgets, Qt SVG and Qt Network "
               "(Qt6*.dll) and their plug-ins (plugins folder)",
}
QT_MODULES["windows-own"] = QT_MODULES["windows"]
QT_MODULES["linux"] = ("Qt Core, Qt GUI, Qt Widgets, Qt OpenGL, Qt OpenGL Widgets, Qt SVG, Qt Network, Qt D-Bus, Qt "
                       "Wayland Client and Qt XcbQpa (usr/lib/libQt6*.so.6) and their plug-ins (usr/plugins)")

INTRO = {
    "macos": f"""
Video Player for macOS includes software written by others. This file lists
each part, its licence and where its source code can be had (part 1), then
the copyright notices and licence texts of each part (part 2), and the full
texts of the licences that several parts share (part 3).

The video engine is one library inside the app,
Contents/Frameworks/libmpv.2.dylib: mpv, built together with FFmpeg,
libplacebo, libass and the other libraries listed under "Video engine". mpv
is built with its "gpl" option on (GNU General Public License, version 2 or
later). The library also contains FreeType, used under the FreeType License,
and glad code under the Apache License 2.0, which the GPL version 3 allows
and version 2 does not, so this library as a whole is licensed under the GNU
General Public License, version 3 or later. FFmpeg in it is built without its
GPL parts (LGPL 2.1 or later).

Each part of the video engine is built from the exact source release or
git commit named below, checked by its SHA-256 checksum or git commit, by
the script packaging/macos/build-libmpv.sh of Video Player's own source
code. Changes are made to FFmpeg and to libvorbis's configure script,
described under each below.

The user interface uses Qt {QT_VERSION}, under the GNU Lesser General Public
License, version 3. Qt's libraries are included unmodified, as separate
frameworks in the app, so they can be replaced with other builds of the same
Qt version.
""",
    "windows": f"""
Video Player for Windows includes software written by others. This file
lists each part, its licence and where its source code can be had (part 1),
then the copyright notices and licence texts of each part (part 2), and the
full texts of the licences that several parts share (part 3).

The video engine is one file in the install folder, libmpv-2.dll: a
prebuilt libmpv from the mpv-winbuild-cmake project, package
{WIN_LIBMPV_ASSET}. It contains mpv and FFmpeg
together with the libraries listed under "Video engine". FFmpeg in it is
built with --enable-gpl and --enable-version3, so libmpv-2.dll as a whole is
licensed under the GNU General Public License, version 3 or later.

That package was built by the recipe at
{WIN_RECIPE},
which takes each library from the source repository named below (from its
default branch unless a branch is named) as it stood on the day of the build
(2026-12-04), unless a version or commit is given. The package records no
commit for most of them. The list below is the recipe's set of libraries
that libmpv is built from, with the Rust code that one of them brings in.

The user interface uses Qt {QT_VERSION}, under the GNU Lesser General Public
License, version 3. Qt's libraries are included unmodified, as separate DLLs
in the install folder, so they can be replaced with other builds of the same
Qt version.
""",
}

INTRO["windows-own"] = f"""
Video Player for Windows includes software written by others. This file
lists each part, its licence and where its source code can be had (part 1),
then the copyright notices and licence texts of each part (part 2), and the
full texts of the licences that several parts share (part 3).

The video engine is one file in the install folder, libmpv-2.dll: Video
Player's own build of mpv, built together with FFmpeg, libplacebo, libass
and the other libraries listed under "Video engine", by the script
packaging/windows/build-libmpv.sh of Video Player's own source code
(cross-compiled on Linux with llvm-mingw). mpv is built with its "gpl"
option on (GNU General Public License, version 2 or later). The library
also contains FreeType, used under the FreeType License, and glad code
under the Apache License 2.0, which the GPL version 3 allows and version 2
does not, so this library as a whole is licensed under the GNU General
Public License, version 3 or later. FFmpeg in it is built without its GPL
parts (LGPL 2.1 or later).

Each part of the video engine is built from the exact source release or
git commit named below, checked by its SHA-256 checksum or git commit. The
source of every part, exactly as built, is published beside each build of
the engine (libmpv-windows-x64-<build>-sources.tar.xz). One change is made
to FFmpeg, described under FFmpeg below.

The user interface uses Qt {QT_VERSION}, under the GNU Lesser General Public
License, version 3. Qt's libraries are included unmodified, as separate DLLs
in the install folder, so they can be replaced with other builds of the same
Qt version.
"""

INTRO["linux"] = f"""
Video Player for Linux is one file, an AppImage, that includes software
written by others. This file lists each part, its licence and where its
source code can be had (part 1), then the copyright notices and licence
texts of each part (part 2), and the full texts of the licences that several
parts share (part 3). Part 4 lists the libraries from Ubuntu's packages that
the AppImage carries for systems without them. Paths below are inside the
AppImage; running it with --appimage-extract takes its files out.

The video engine is one library, usr/lib/libmpv.so.2: mpv, built together
with FFmpeg, libplacebo, libass and the other libraries listed under "Video
engine". mpv is built with its "gpl" option on (GNU General Public License,
version 2 or later). The library also contains FreeType, used under the
FreeType License, and glad code under the Apache License 2.0, which the GPL
version 3 allows and version 2 does not, so this library as a whole is
licensed under the GNU General Public License, version 3 or later. FFmpeg in
it is built without its GPL parts (LGPL 2.1 or later).

Each part of the video engine is built from the exact source release or git
commit named below, checked by its SHA-256 checksum or git commit, by the
script packaging/linux/build-engine.sh of Video Player's own source code. One
change is made to FFmpeg, described under FFmpeg below.

The user interface uses Qt {QT_VERSION}, under the GNU Lesser General Public
License, version 3. Qt's libraries are built from its unmodified source
(packaging/linux/build-qt.sh) and included as separate files in usr/lib, so
they can be replaced with other builds of the same Qt version.
"""

MICROSOFT_FILES = """
Microsoft redistributable files, included under the terms by which
Microsoft licenses them for distribution with applications: the Visual C++
runtime (msvcp140*.dll, vcruntime140*.dll, concrt140.dll), the Direct3D
shader compiler (d3dcompiler_47.dll) and the DXIL signing library
(dxil.dll). They are not open source and carry no notice requirement.
"""

GROUP_TITLES = {
    "engine": {"macos": "Video engine (Contents/Frameworks/libmpv.2.dylib)",
               "windows": "Video engine (libmpv-2.dll)",
               "linux": "Video engine (usr/lib/libmpv.so.2)"},
    "qt": {"macos": f"User interface: Qt {QT_VERSION} and the third-party code inside it",
           "windows": f"User interface: Qt {QT_VERSION} and the third-party code inside it",
           "linux": f"User interface: Qt {QT_VERSION} and the third-party code inside it"},
    "midi": {"macos": "MIDI music: the synthesizer (in the app) and its instrument sounds "
                      "(Contents/Resources/TimGM6mb.sf2)",
             "windows": "MIDI music: the synthesizer (in VideoPlayer.exe) and its instrument "
                        "sounds (TimGM6mb.sf2)",
             "linux": "MIDI music: the synthesizer (in usr/bin/VideoPlayer) and its instrument "
                      "sounds (usr/bin/TimGM6mb.sf2)"},
    "windows-files": {"windows": "Other files in the install folder"},
    "linux-files": {"linux": "The AppImage file"},
}
for _titles in GROUP_TITLES.values():
    if "windows" in _titles:
        _titles["windows-own"] = _titles["windows"]

MIDI_INTRO = """
MIDI music files are played by a synthesizer compiled into the app,
TinySoundFont (MIT licence, with its MIDI file reader under the zlib
licence), with the instrument sounds of the TimGM6mb SoundFont, a separate
data file under the GNU General Public License, version 2, that the app
reads at run time.
"""

OWN_INTRO = """
Video Player's own source code is under the MIT licence, below, except for a
few files from other projects that its README lists:
https://github.com/ilyagvoz/video-player#licences. This download as a whole,
with the video engine in it, is under the GNU General Public License, version
3 or later. Its source code is at https://github.com/ilyagvoz/video-player,
and that of each part where part 1 says.
"""

RULE = "=" * 78
THIN = "-" * 78


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def wrap(label, text, indent=4):
    pad = " " * indent
    first = f"{pad}{label:<9}"
    return textwrap.fill(text, width=78, initial_indent=first,
                         subsequent_indent=pad + " " * 9, break_on_hyphens=False,
                         break_long_words=False)


def load():
    comps = json.load(open(os.path.join(HERE, "components.json"), encoding="utf-8"))
    qt = json.load(open(os.path.join(HERE, "qt-attributions.json"), encoding="utf-8"))
    for e in qt:
        e["group"] = "qt-part"
        e.setdefault("common", [])
    qt_main = {
        "id": "qt", "name": "Qt", "group": "qt", "version": QT_VERSION,
        "licence": "LGPL-3.0-only",
        "source": f"https://download.qt.io/official_releases/qt/{QT_VERSION.rsplit('.', 1)[0]}/"
                  f"{QT_VERSION}/single/qt-everywhere-src-{QT_VERSION}.tar.xz",
        "platforms": ["macos", "windows", "linux"], "texts": [], "common": ["LGPL-3.0", "GPL-3.0"],
    }
    return comps, qt_main, qt


def in_platform(c, platform):
    """Whether component c is in the install of `platform`. "windows-own" has
    its own engine and the Windows install's other parts."""
    if platform == "windows-own" and c.get("group") != "engine":
        return "windows" in c["platforms"] or platform in c["platforms"]
    return platform in c["platforms"]


def for_platform(c, platform):
    """c with the fields it has for `platform` (its "for" entry) in place."""
    over = c.get("for", {}).get(platform)
    return {**c, **over} if over else c


def render(platform, comps, qt_main, qt_parts):
    mine = [for_platform(c, platform) for c in comps if in_platform(c, platform)]
    parts_here = [q for q in qt_parts if in_platform(q, platform)]
    out = []
    system = {"macos": "macOS", "linux": "Linux"}.get(platform, "Windows")
    title = f"Video Player for {system}: third-party software notices"
    out += [RULE, title, RULE, INTRO[platform].strip("\n"), "", MIDI_INTRO.strip("\n"), ""]
    out += [OWN_INTRO.strip("\n"), "", read(os.path.join(REPO, "LICENSE")).strip("\n"), ""]

    # Part 1: the list.
    out += [RULE, "PART 1. WHAT IS INCLUDED", RULE, ""]
    n = 0

    def entry(c, what=None):
        nonlocal n
        n += 1
        head = f"{n:>3}. {c['name']}"
        if c.get("version"):
            head += f" {c['version']}" if not c["version"].startswith("as ") else f" ({c['version']})"
        lines = [head]
        if what or c.get("what"):
            lines.append(wrap("What:", " ".join((what or c["what"]).split())))
        lines.append(wrap("Licence:", c["licence"]))
        if c.get("source"):
            lines.append(wrap("Source:", c["source"]))
        if c.get("note"):
            lines.append(wrap("Note:", c["note"]))
        return lines + [""]

    for group in ("engine", "midi", "qt", "windows-files", "linux-files"):
        if platform not in GROUP_TITLES[group]:
            continue
        out += [GROUP_TITLES[group][platform], THIN, ""]
        if group == "qt":
            out += entry(qt_main, QT_MODULES[platform] + ".")
            out += ["     Third-party code inside these Qt libraries and plug-ins:", ""]
            for q in parts_here:
                out += entry(q)
        else:
            for c in mine:
                if c["group"] == group:
                    out += entry(c)
            if group == "windows-files":
                out += [textwrap.fill(MICROSOFT_FILES.strip().replace("\n", " "), width=78), ""]

    # Part 2: per-component texts.
    out += [RULE, "PART 2. COPYRIGHT NOTICES AND LICENCE TEXTS, BY PART", RULE, ""]
    used_common = []
    ordered = [c for c in mine if c["group"] == "engine"] + \
              [c for c in mine if c["group"] == "midi"] + [qt_main] + parts_here + \
              [c for c in mine if c["group"] in ("windows-files", "linux-files")]
    for c in ordered:
        name = c["name"] + (f" {c['version']}" if c.get("version") and not c["version"].startswith("as ") else "")
        out += [THIN, name, THIN, ""]
        if c.get("note"):
            out += [textwrap.fill(c["note"], width=78), ""]
        for t in c["texts"]:
            out += [read(os.path.join(HERE, "texts", t)).rstrip("\n").expandtabs(8), ""]
        refs = []
        for k in c.get("common", []):
            if k not in used_common:
                used_common.append(k)
            refs.append(COMMON[k])
        if refs:
            out += [textwrap.fill("Licensed under the terms of: " + "; ".join(refs) +
                                  ". Full text" + ("s" if len(refs) > 1 else "") + " in part 3.", width=78), ""]

    # Part 3: shared licence texts.
    out += [RULE, "PART 3. FULL TEXTS OF SHARED LICENCES", RULE, ""]
    for k in COMMON:
        if k in used_common:
            out += [THIN, COMMON[k], THIN, "",
                    read(os.path.join(HERE, "texts", "common", k + ".txt")).rstrip("\n").expandtabs(8), ""]
    text = "\n".join(line.rstrip() for line in "\n".join(out).split("\n")).rstrip("\n") + "\n"
    return text


def check_versions(comps):
    problems = []
    sh = read(os.path.join(REPO, "packaging", "macos", "build-libmpv.sh"))
    by_id = {c["id"]: c for c in comps}
    for cid, names in MAC_VERSION_VARS.items():
        if cid not in by_id:
            problems.append(f"components.json has no entry {cid!r} (named in MAC_VERSION_VARS)")
            continue
        for var in names:
            m = re.search(rf"^{var}=(\S+)", sh, re.M)
            if not m:
                problems.append(f"build-libmpv.sh has no {var}")
            elif m.group(1) not in by_id[cid]["version"]:
                problems.append(f"{cid}: build-libmpv.sh has {var}={m.group(1)}, "
                                f"components.json says {by_id[cid]['version']!r}")
    own = read(OWN_SCRIPT)
    for cid, names in OWN_VERSION_VARS.items():
        if cid not in by_id:
            problems.append(f"components.json has no entry {cid!r} (named in OWN_VERSION_VARS)")
            continue
        for var in names:
            m = re.search(rf"^{var}=(\S+)", own, re.M)
            if not m:
                problems.append(f"packaging/windows/build-libmpv.sh has no {var}")
            elif m.group(1) not in by_id[cid]["version"]:
                problems.append(f"{cid}: packaging/windows/build-libmpv.sh has {var}={m.group(1)}, "
                                f"components.json says {by_id[cid]['version']!r}")
    wine = read(WINE_SCRIPT)
    for cid, names in OWN_TOOLCHAIN_VARS.items():
        if cid not in by_id:
            problems.append(f"components.json has no entry {cid!r} (named in OWN_TOOLCHAIN_VARS)")
            continue
        for var in names:
            m = re.search(rf"^{var}=(\S+)", wine, re.M)
            if not m:
                problems.append(f"scripts/wine/build-and-test.sh has no {var}")
            elif m.group(1) not in by_id[cid]["version"]:
                problems.append(f"{cid}: scripts/wine/build-and-test.sh has {var}={m.group(1)}, "
                                f"components.json says {by_id[cid]['version']!r}")
    mc = re.search(r"^LLVM_COMMIT=([0-9a-f]{40})\b", own, re.M)
    for d in OWN_LLVM_RUNTIMES:
        if "own-" + d in by_id and (not mc or mc.group(1) not in by_id["own-" + d]["source"]):
            problems.append(f"own-{d}: packaging/windows/build-libmpv.sh has LLVM_COMMIT="
                            f"{mc.group(1) if mc else '?'}, components.json's source doesn't name it")
        m = re.search(rf"^\s*{re.escape(d)}\)\s+echo\s+([0-9a-f]{{64}})\s*;;", own, re.M)
        path = os.path.join(HERE, "texts", "own-" + d, "LICENSE.TXT")
        if not m:
            problems.append(f"packaging/windows/build-libmpv.sh pins no SHA-256 for {d}'s LICENSE.TXT")
        elif not os.path.exists(path):
            problems.append(f"texts/own-{d}/LICENSE.TXT is missing")
        else:
            with open(path, "rb") as f:
                got = hashlib.sha256(f.read()).hexdigest()
            if got != m.group(1):
                problems.append(f"texts/own-{d}/LICENSE.TXT has SHA-256 {got}, "
                                f"build-libmpv.sh pins {m.group(1)} (LLVM's file the package ships)")
    for cid, (script, names) in LINUX_VERSION_VARS.items():
        text = read(os.path.join(REPO, "packaging", "linux", script))
        for var in names:
            m = re.search(rf"^{var}=(\S+)", text, re.M)
            if cid not in by_id or not m or m.group(1) not in by_id[cid]["version"]:
                problems.append(f"{cid}: packaging/linux/{script} has {var}={m.group(1) if m else '?'}, "
                                f"components.json says {by_id.get(cid, {}).get('version')!r}")
    m = re.search(r"^QT_VERSION=(\S+)", read(os.path.join(REPO, "packaging", "linux", "build-qt.sh")), re.M)
    if not m or m.group(1) != QT_VERSION:
        problems.append(f"packaging/linux/build-qt.sh builds Qt {m.group(1) if m else '?'}, not {QT_VERSION}")
    ps1 = read(os.path.join(REPO, "scripts", "ci", "get-libmpv-windows.ps1"))
    m = re.search(r"^\$PinnedAsset\s*=\s*'([^']+)'", ps1, re.M)
    if not m or m.group(1) != WIN_LIBMPV_ASSET:
        problems.append(f"get-libmpv-windows.ps1 pins {m.group(1) if m else '?'}, "
                        f"make-notices.py describes {WIN_LIBMPV_ASSET}")
    return problems


def main():
    check = "--check" in sys.argv[1:]
    comps, qt_main, qt_parts = load()
    problems = check_versions(comps)
    for platform in ("macos", "windows", "windows-own", "linux"):
        name = "windows-own-engine" if platform == "windows-own" else platform
        path = os.path.join(HERE, f"THIRD-PARTY-NOTICES-{name}.txt")
        text = render(platform, comps, qt_main, qt_parts)
        if check:
            if not os.path.exists(path) or read(path) != text:
                problems.append(f"{os.path.basename(path)} is out of date: run make-notices.py")
        else:
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            print(f"wrote {path} ({len(text) // 1024} KiB)")
    for p in problems:
        print("error:", p, file=sys.stderr)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
