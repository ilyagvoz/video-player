#!/usr/bin/env python3
"""Imports the notices of the third-party code inside the Qt modules that ship.

Qt keeps, in its sources, a qt_attribution.json for each piece of
third-party code, naming its licence, copyright and licence file. This
reads them from Qt source checkouts of the version the app is built with,
keeps the entries listed in QT_PARTS below, and writes
texts/qt/<id>.txt (copyright plus licence text, verbatim) and
qt-attributions.json, which make-notices.py reads.

    git clone --depth 1 --branch v6.10.1 https://github.com/qt/qtbase.git
    git clone --depth 1 --branch v6.10.1 https://github.com/qt/qtsvg.git
    tools/import-qt.py qtbase qtsvg

Run it after a Qt version bump, then make-notices.py.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# Attribution id -> platforms. The parts compiled into the Qt libraries and
# plugins that windeployqt / macdeployqt put in the installers (Core, Gui,
# Widgets, OpenGL, OpenGLWidgets, Svg, Network (the app's single-instance
# hand-off), and DBus on macOS and Linux,
# plus the platform, style, image-format, icon-engine and TLS plugins).
ALL = ["macos", "windows", "linux"]
QT_PARTS = {
    # Qt Core
    "blake2": ALL, "doubleconversion": ALL, "easing": ALL, "forkfd": ["macos", "linux"],
    "md4": ALL, "md5": ALL, "pcre2": ALL, "pcre2-sljit": ALL, "rfc6234": ALL,
    "sha1": ALL, "sha3_endian": ALL, "sha3_keccak": ALL, "siphash": ALL,
    "tinycbor": ALL, "zlib": ALL, "tlexpected": ALL, "tika-mimetypes": ALL,
    "unicode-character-database": ALL, "unicode-cldr": ALL,
    "qeventdispatcher_cf": ["macos"],
    # Qt GUI and its plugins
    # (On Linux, Qt uses the system's FreeType.)
    **dict.fromkeys(("freetype", "freetype-zlib", "freetype-bdf", "freetype-pcf"), ["macos", "windows"]),
    "harfbuzz-ng": ALL, "emoji-segmenter": ALL, "icc-srgb-color-profile": ALL,
    "libjpeg": ALL, "libpng": ALL, "md4c": ALL, "pixman": ["macos"],
    "opengl-headers": ALL, "opengl-es2-headers": ALL, "grayraster": ALL,
    "smooth-scaling-algorithm": ALL, "xserverhelper": ALL, "aglfn": ALL,
    "vulkan-xml-spec": ALL, "webgradients": ALL, "vulkanmemoryallocator": ALL,
    "d3d12memoryallocator": ["windows"], "rhi-miniengine-d3d12-mipmap": ["windows"],
    "wintab": ["windows"], "cocoa-platform-plugin": ["macos"],
    # Qt Network (the app uses it since its single-instance hand-off) and
    # Qt D-Bus (macOS and Linux)
    "libpsl": ALL, "psl-data": ALL,
    "libdbus-1-headers": ["macos", "linux"],
    # Qt GUI's window systems on Linux: X11 and Wayland
    "xcb-xinput": ["linux"],
    **dict.fromkeys((
        "appmenu", "fractional-scale-v1", "wayland-color-management-protocol", "wayland-fullscreen-protocol",
        "wayland-pointer-gestures-protocol", "wayland-pointer-warp-protocol", "wayland-primary-selection-protocol",
        "wayland-protocol", "wayland-tablet-protocol", "wayland-text-input-unstable-v1",
        "wayland-text-input-unstable-v2", "wayland-text-input-unstable-v3", "wayland-viewporter-protocol",
        "wayland-xdg-activation", "wayland-xdg-decoration-protocol", "wayland-xdg-output-protocol",
        "wayland-xdg-shell-protocol", "wayland-xdg-system-bell-protocol", "wayland-xdg-toplevel-icon-protocol",
        "wlr-data-control-unstable-v1-protocol", "xdg-dialog-v1", "xdg-foreign-unstable-v2"), ["linux"]),
    # Qt SVG
    "xsvg": ALL,
}


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def licence_files(module_root, attr_dir, entry):
    files = entry.get("LicenseFiles") or ([entry["LicenseFile"]] if entry.get("LicenseFile") else [])
    if files:
        return [os.path.normpath(os.path.join(attr_dir, f)) for f in files]
    # No file of its own: the SPDX text that Qt keeps in LICENSES/. For an
    # "A OR B" choice, the first one Qt has.
    ids = [p.strip("() ") for p in entry["LicenseId"].replace(" AND ", " OR ").split(" OR ")]
    for spdx in ids:
        p = os.path.join(module_root, "LICENSES", spdx + ".txt")
        if os.path.exists(p):
            return [p]
    raise SystemExit(f"no licence text for {entry['Id']} ({entry['LicenseId']})")


def main(roots):
    found = {}
    for root in roots:
        for dirpath, _, files in os.walk(root):
            rel = os.path.relpath(dirpath, root).split(os.sep)
            if "qt_attribution.json" not in files or "tests" in rel:
                continue
            data = json.loads(read(os.path.join(dirpath, "qt_attribution.json")), strict=False)
            for e in data if isinstance(data, list) else [data]:
                if e.get("Id") in QT_PARTS:
                    found[e["Id"]] = (root, dirpath, e)
    missing = sorted(set(QT_PARTS) - set(found))
    if missing:
        raise SystemExit("not found in the Qt sources: " + ", ".join(missing))

    out_dir = os.path.join(ROOT, "texts", "qt")
    os.makedirs(out_dir, exist_ok=True)
    for f in os.listdir(out_dir):
        os.remove(os.path.join(out_dir, f))
    entries = []
    for pid in sorted(found, key=lambda k: found[k][2]["Name"].lower()):
        root, attr_dir, e = found[pid]
        copyright = e.get("Copyright", "")
        if isinstance(copyright, list):
            copyright = "\n".join(copyright)
        parts = [copyright.strip(), ""] if copyright.strip() else []
        for lf in licence_files(root, attr_dir, e):
            parts += [read(lf).rstrip(), ""]
        with open(os.path.join(out_dir, pid + ".txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(parts).rstrip() + "\n")
        entries.append({
            "id": "qt-" + pid,
            "name": e["Name"],
            "what": e.get("QtUsage", "").split(". ")[0].rstrip(".").replace("\n", " ") + ".",
            "version": e.get("Version", ""),
            "licence": e["LicenseId"],
            "source": e.get("Homepage", "") or e.get("DownloadLocation", ""),
            "platforms": QT_PARTS[pid],
            "texts": ["qt/" + pid + ".txt"],
        })
    with open(os.path.join(ROOT, "qt-attributions.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(entries, f, indent=2, ensure_ascii=False)
        f.write("\n")
    print(f"{len(entries)} Qt third-party parts written")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    main(sys.argv[1:])
