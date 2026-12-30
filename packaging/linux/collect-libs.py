#!/usr/bin/env python3
"""Fills an AppDir with the libraries its programs need, and proves that it
then needs nothing of the computer but what every desktop has.

    collect-libs.py AppDir --qt <Qt's lib folder> [--report FILE] [--notices FILE]
    collect-libs.py AppDir --check

Every library named by a program or library in the AppDir (its NEEDED
entries, all the way down) is one of three kinds:

  EVERYWHERE  part of the C library or the graphics driver's OpenGL: never
              copied, must be the computer's own;
  Qt, libmpv  in usr/lib, and always used from there;
  the rest    copied from the build container (Ubuntu 22.04's packages) to
              usr/lib/if-missing/<name>/<name>: used only on a computer that
              hasn't got that library (launcher.c says why). Libraries that
              use each other's insides (FAMILIES) share a folder, and are
              used together or not at all: the computer's libxkbcommon with
              this libxkbcommon-x11 crashed. A library of a package's own,
              which it looks for in a folder of its own (PulseAudio's
              libpulsecommon), goes beside the one that needs it.

It fails on a library that is nowhere, on one with an RPATH that points out
of the AppDir, and when anything needs a newer C or C++ library than
MAX_GLIBC and MAX_GLIBCXX: the oldest distributions the README names have
those.

--notices adds part 4 to the third-party notices: the third kind, each with
its Ubuntu package, where that package's source is, and the package's own
copyright file. (Parts 1 to 3 are make-notices.py's; this part follows from
what was copied, so it is written here.)
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

EVERYWHERE = {
    "ld-linux-x86-64.so.2", "libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1",
    "libresolv.so.2", "libutil.so.1",
    "libGL.so.1", "libEGL.so.1", "libGLX.so.0", "libGLdispatch.so.0",
}
MAX_GLIBC = (2, 35)          # Ubuntu 22.04, Debian 12, Fedora 36
MAX_GLIBCXX = (3, 4, 30)     # GCC 12: the same ones
SNAPSHOT = "https://snapshot.ubuntu.com/ubuntu/20261215T000000Z"   # as in the Dockerfile
DOC, SHARED = "/usr/share/doc", "/usr/share/common-licenses"
# Built together, and with no promise that one works with another version's
# other. Not here: libwayland-client with -cursor, and libX11 with -xcb, whose
# seconds ask nothing private that ever changed. The graphics driver uses the
# firsts, and an old one in place of the computer's own leaves it without OpenGL.
FAMILIES = [
    ("libxkbcommon.so.0", "libxkbcommon-x11.so.0"),
    ("libva.so.2", "libva-drm.so.2"),
    ("libvorbis.so.0", "libvorbisenc.so.2", "libvorbisfile.so.3"),
    ("libbrotlicommon.so.1", "libbrotlidec.so.1", "libbrotlienc.so.1"),
    ("libICE.so.6", "libSM.so.6"),
]
LENT = os.path.join("usr", "lib", "if-missing")


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def is_elf(path):
    if os.path.islink(path) or not os.path.isfile(path):
        return False
    with open(path, "rb") as f:
        return f.read(4) == b"\x7fELF"


def elves(root):
    return sorted(p for d, _, fs in os.walk(root) for p in (os.path.join(d, f) for f in fs) if is_elf(p))


def dynamic(path):
    """(the libraries it names, its RPATH or RUNPATH entries)"""
    text = run("readelf", "-dW", path)
    needed = re.findall(r"\(NEEDED\).*\[(.*)\]", text)
    rpath = [e for r in re.findall(r"\((?:RPATH|RUNPATH)\).*\[(.*)\]", text) for e in r.split(":") if e]
    return needed, rpath


def system_libraries():
    """name -> path, of the build container's own libraries."""
    found = {}
    for line in run("ldconfig", "-p").splitlines():
        m = re.match(r"\s*(\S+) \(libc6,x86-64.*\) => (\S+)", line)
        if m:
            found.setdefault(m.group(1), os.path.realpath(m.group(2)))
    return found


def folder_of(name):
    """The folder in if-missing that a library goes in."""
    return next((f[0] for f in FAMILIES if name in f), name)


def package_of(path):
    for p in (path, path.replace("/usr/lib/", "/lib/", 1)):
        r = subprocess.run(["dpkg", "-S", p], capture_output=True, text=True)
        if r.returncode == 0:
            name = r.stdout.split(": ")[0]
            return name.split(":")[0], run("dpkg-query", "-W", "-f", "${Version}", name)
    return "?", "?"


def fill(app, qt):
    lib, system = os.path.join(app, "usr", "lib"), system_libraries()
    lent, home = {}, {}   # home: a lent library's file here -> where it came from
    todo, seen = elves(app), set()
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        needed, rpath = dynamic(path)
        for name in needed:
            if name in EVERYWHERE or os.path.exists(os.path.join(lib, name)) or name in lent \
                    or os.path.exists(os.path.join(os.path.dirname(path), name)):
                continue
            own = [os.path.join(d.replace("$ORIGIN", os.path.dirname(home[path])), name) for d in rpath] if path in home else []
            own = [p for p in own if os.path.exists(p)]
            if os.path.exists(os.path.join(qt, name)):
                to = os.path.join(lib, name)
                shutil.copy2(os.path.realpath(os.path.join(qt, name)), to)
            elif name in system:
                folder = os.path.join(app, LENT, folder_of(name))
                os.makedirs(folder, exist_ok=True)
                to = os.path.join(folder, name)
                shutil.copy2(system[name], to)
                lent[name] = package_of(system[name])
                home[to] = system[name]
            elif own:
                to = os.path.join(os.path.dirname(path), name)
                shutil.copy2(os.path.realpath(own[0]), to)
                lent[name] = package_of(own[0])
                home[to] = own[0]
            else:
                sys.exit(f"error: {os.path.relpath(path, app)} needs {name}, which is nowhere")
            os.chmod(to, 0o755)
            todo.append(to)
    # Each finds the AppDir's own libraries from where it is itself, and
    # those of if-missing by the launcher's search path alone.
    for path in elves(app):
        rel = os.path.relpath(path, app)
        if rel == "AppRun" or rel.startswith(LENT):
            subprocess.run(["patchelf", "--remove-rpath", path], check=True)
        else:
            origin = os.path.relpath(lib, os.path.dirname(path))
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN" if origin == "." else f"$ORIGIN/{origin}", path], check=True)
    return lent


def part4(lent):
    """The notices' part 4, as text."""
    rule, thin, packages = "=" * 78, "-" * 78, {}
    for name, (pkg, ver) in sorted(lent.items()):
        packages.setdefault((pkg, ver), []).append(name)
    out = ["", rule, "PART 4. LIBRARIES FROM UBUNTU 22.04'S PACKAGES", rule, "",
           "These are in usr/lib/if-missing, and each is used only on a computer that lacks",
           "it, or one that it belongs with. They are unmodified copies from the",
           "packages named here. Each package's source code is published by Ubuntu:",
           f"{SNAPSHOT}/pool, and https://launchpad.net/ubuntu/+source/<source package>.", ""]
    texts, shared = [], set()
    for (pkg, ver), names in packages.items():
        source = run("dpkg-query", "-W", "-f", "${source:Package} ${source:Version}", pkg)
        out += [f"  {pkg} {ver} (source package {source})", f"    {', '.join(names)}"]
        with open(os.path.join(DOC, pkg, "copyright"), encoding="utf-8", errors="replace") as f:
            text = f.read().rstrip("\n")
        shared |= set(re.findall(SHARED + r"/([A-Za-z0-9]+(?:[-.][A-Za-z0-9]+)*)", text))
        texts += [thin, f"{pkg} {ver}: its copyright file", thin, "", text, ""]
    out += [""] + texts
    for name in sorted(shared):
        with open(os.path.join(SHARED, name), encoding="utf-8", errors="replace") as f:
            out += [thin, f"{SHARED}/{name}, which some of the above refer to", thin, "", f.read().rstrip("\n"), ""]
    return "\n".join(line.rstrip() for line in "\n".join(out).expandtabs(8).split("\n")) + "\n"


def check(app):
    lib, problems, outside = os.path.join(app, "usr", "lib"), [], set()
    worst = {"GLIBC": ((0,), ""), "GLIBCXX": ((0,), "")}
    for path in elves(app):
        rel = os.path.relpath(path, app)
        needed, rpath = dynamic(path)
        for entry in rpath:
            real = os.path.normpath(entry.replace("$ORIGIN", os.path.dirname(os.path.abspath(path))))
            if os.path.commonpath([real, os.path.abspath(app)]) != os.path.abspath(app):
                problems.append(f"{rel}: looks for libraries outside the AppImage, in {entry}")
        for name in needed:
            if name in EVERYWHERE:
                outside.add(name)
            elif not any(os.path.exists(p) for p in (os.path.join(lib, name), os.path.join(app, LENT, folder_of(name), name),
                                                     os.path.join(os.path.dirname(path), name))):
                problems.append(f"{rel}: needs {name}, which isn't in the AppImage")
        for kind, number in re.findall(r"\b(GLIBC|GLIBCXX)_([0-9.]+)", run("readelf", "-VW", path).split("Version needs", 1)[-1]):
            v = tuple(int(n) for n in number.split("."))
            worst[kind] = max(worst[kind], (v, rel))
    for kind, most in (("GLIBC", MAX_GLIBC), ("GLIBCXX", MAX_GLIBCXX)):
        if worst[kind][0] > most:
            problems.append(f"{worst[kind][1]}: needs {kind} {'.'.join(map(str, worst[kind][0]))}, "
                            f"more than {'.'.join(map(str, most))}")
    return problems, outside, worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("app")
    ap.add_argument("--qt")
    ap.add_argument("--report")
    ap.add_argument("--notices")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    lent = {} if a.check else fill(a.app, a.qt)
    problems, outside, worst = check(a.app)
    lines = [f"needs of the computer: {' '.join(sorted(outside))}"]
    lines += [f"newest {k} used: {'.'.join(map(str, v))} ({where})" for k, (v, where) in worst.items()]
    lines += ["always used from the AppImage: " + " ".join(sorted(f for f in os.listdir(os.path.join(a.app, "usr", "lib"))
                                                               if ".so" in f))]
    if lent:
        lines += ["lent to a computer that hasn't got them (Ubuntu 22.04's packages):"]
        lines += [f"  {name}  {pkg} {ver}" for name, (pkg, ver) in sorted(lent.items())]
    print("\n".join(lines))
    if a.report:
        with open(a.report, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
    if a.notices and lent:
        with open(a.notices, "a", encoding="utf-8") as f:
            f.write(part4(lent))
    for p in problems:
        print("error:", p, file=sys.stderr)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
