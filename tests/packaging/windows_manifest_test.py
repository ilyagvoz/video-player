"""The Windows manifest's text (resources/windows/VideoPlayer.manifest), on
any machine: Linux CI reads it before any Windows build does.

Windows refuses to start a program whose manifest it can't read ("side-by-side
configuration is incorrect"), so a slip in this file would stop the app on
every PC. tests/tst_manifest.cpp checks the built .exe on Windows itself.

Checks: it is XML that reads, with the assembly root of manifestVersion 1.0;
it names Windows 8, 8.1 and 10/11 as supported; it holds no DPI awareness
(Qt sets that as it starts, and a manifest's would win over Qt's) and no UAC
part (Microsoft's linker adds its own "asInvoker" one and merges this file
into it: two would clash). Exit 0 when all hold; each failure is printed.
"""
import os
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
MANIFEST = os.path.join(HERE, "..", "..", "resources", "windows", "VideoPlayer.manifest")

ASM = "urn:schemas-microsoft-com:asm.v1"
COMPAT = "urn:schemas-microsoft-com:compatibility.v1"
SUPPORTED = {
    "{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}": "Windows 8",
    "{1f676c76-80e1-4239-95bb-83d0f6d0da78}": "Windows 8.1",
    "{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}": "Windows 10 and 11",
}


def problems(path):
    out = []
    raw = open(path, "rb").read()
    try:
        root = ET.fromstring(raw)
    except ET.ParseError as e:
        return out + [f"not XML that reads: {e}"]
    if root.tag != f"{{{ASM}}}assembly":
        out.append(f"root is {root.tag}, not assembly in {ASM}")
    if root.get("manifestVersion") != "1.0":
        out.append(f"manifestVersion is {root.get('manifestVersion')!r}, not '1.0'")
    ids = {e.get("Id", "").lower() for e in root.iter(f"{{{COMPAT}}}supportedOS")}
    for guid, name in SUPPORTED.items():
        if guid not in ids:
            out.append(f"no supportedOS for {name} ({guid})")
    for unknown in sorted(ids - set(SUPPORTED)):
        out.append(f"supportedOS {unknown} isn't one of the ids this check knows")
    local = {e.tag.split("}")[-1] for e in root.iter()}
    for name in ("dpiAware", "dpiAwareness"):
        if name in local:
            out.append(f"{name} is set: Qt sets the DPI awareness itself")
    for name in ("trustInfo", "requestedExecutionLevel"):
        if name in local:
            out.append(f"{name} is set: Microsoft's linker adds the UAC part")
    return out


def main():
    found = problems(MANIFEST)
    for p in found:
        print("FAIL:", p)
    if not found:
        print("ok:", os.path.normpath(MANIFEST))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
