#!/usr/bin/env python3
"""A dropped folder of one song and other programs' files plays the song and ends cleanly.

Some sound types share their names with other programs' files: id
Software's game music (.imf, which neither engine plays) with Imago
Orpheus' tracker music, Java's signature files (.sf) with IRCAM sound,
PlantUML's diagrams (.wsd) with WSD's DSD, Space Engineers' game data
(.sbc) with Bluetooth SBC, Visual C++ 6's macros (.dsm) with DSIK
modules, ZeroC's interfaces (.ice) with Ice Tracker songs, and more.
The player lists such a file from a folder only where its first bytes
are the media's (media::headProvesMedia(), src/playlist/MediaSniff.cpp):
else the list would stop on it with "a file failed to play".

The real app, given a folder as Explorer or Finder gives a dropped one,
with --exit-on-end: it must exit 0, having loaded the song and nothing
else (mpv's log: one loadfile). With the folder's strangers listed, it
exits 1. About 2 s.

  others_files_folder.py --app VideoPlayer --song tone.flac
"""

import argparse
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

# Other programs' files, as they start, under names the player offers for
# sound. Each would fail to play.
STRANGERS = {
    # id Software's music (Wolfenstein 3D, Commander Keen): a length, then
    # AdLib register writes with delays. Binary, so no look for text tells it.
    "WONDERIN.imf": bytes([0x40, 0x01]) + bytes([0x00, 0x00, 0x00, 0x00, 0x20, 0x01, 0x05, 0x00,
                                                 0x40, 0x10, 0x00, 0x00, 0xa0, 0x98, 0x10, 0x00]) * 20,
    # Java's signature file, inside a signed JAR's META-INF.
    "CERT.SF": b"Signature-Version: 1.0\r\nSHA-256-Digest-Manifest: 2xV1nqv1cU2bQ0eF6K3n+Wq3pQ8s5fZr9b1dXyWcA0k=\r\n"
               b"Created-By: 17.0.9 (Eclipse Adoptium)\r\n\r\nName: com/example/Main.class\r\n"
               b"SHA-256-Digest: kq0yP2J3f8X8m9bZ4Gq1r2s3t4u5v6w7x8y9z0A1B2C=\r\n\r\n",
    # A PlantUML diagram.
    "sequence.wsd": b"@startuml\nAlice -> Bob: Authentication Request\nBob --> Alice: Authentication Response\n@enduml\n",
    # Space Engineers' block definitions.
    "CubeBlocks.sbc": b'<?xml version="1.0"?>\n<Definitions xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">\n'
                      b"  <CubeBlocks>\n    <Definition>\n      <Id>\n        <TypeId>CubeBlock</TypeId>\n"
                      b"      </Id>\n    </Definition>\n  </CubeBlocks>\n</Definitions>\n",
    # A Visual C++ 6 macro file (VBScript).
    "Sample.dsm": b"'------------------------------------------------------------------------------\r\n"
                  b"'FILE DESCRIPTION: Sample macros\r\n"
                  b"'------------------------------------------------------------------------------\r\n"
                  b"Sub AddRevisionMarks()\r\n    ActiveDocument.Selection.StartOfLine\r\nEnd Sub\r\n",
    # A ZeroC Ice interface.
    "Hello.ice": b"#pragma once\n\nmodule Demo\n{\n    interface Hello\n    {\n        void sayHello(int delay);\n"
                 b"        void shutdown();\n    }\n}\n",
    # A Nintendo GameCube or Wii game module: a header of offsets, zeros first.
    "boot.rso": bytes(16) + bytes([0x00, 0x00, 0x00, 0x14]) + bytes(108),
    # Bluetooth wideband speech that keeps its radio's H2 framing: plays nothing.
    "call.msbc": (bytes([0x01, 0x08, 0xad, 0x00, 0x00]) + bytes(55)) * 4,
    # NeXT sound under IRCAM's name, and IRCAM's 64 a3 04 00, which FFmpeg refuses.
    "next.sf": b".snd" + bytes([0, 0, 0, 24, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 3, 0, 0, 0x1f, 0x40, 0, 0, 0, 1]) + bytes(800),
    "vax.sf": bytes([0x64, 0xa3, 0x04, 0x00]) + bytes(1020),
    # An Ada package spec.
    "Spec.ads": b"package Spec is\n   procedure Run (Delay_Seconds : Natural);\nend Spec;\n",
    # A Quake model and a Half-Life one: binary, a magic of their own.
    "player.mdl": b"IDPO" + bytes([6, 0, 0, 0]) + bytes(400),
    "scientist.mdl": b"IDST" + bytes([10, 0, 0, 0]) + b"models/scientist.mdl" + bytes(380),
    # A STEP CAD part.
    "bracket.stp": b"ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('bracket'),'2;1');\nFILE_NAME('bracket.stp');\n"
                   b"ENDSEC;\nDATA;\n#1=CARTESIAN_POINT('',(0.,0.,0.));\nENDSEC;\nEND-ISO-10303-21;\n",
    # A terrain model's grid of heights, and a self-extracting archive's module.
    "hill.dtm": bytes([0x00, 0x00, 0xc8, 0x42, 0x00, 0x00, 0x48, 0x43]) * 64,
    "setup.sfx": b"MZ\x90\x00" + bytes(60) + b"This program cannot be run in DOS mode.\r\n" + bytes(300),
    # A Photoshop colour table: 256 colours, a count and a transparent index.
    "Swatches.act": bytes([0xc0, 0x39, 0x2b]) * 256 + bytes([0x01, 0x00, 0xff, 0xff]),
    # A database table's header, binary, under Advantage Database's name.
    "customers.adt": bytes([0, 0, 0, 0, 0x14, 0, 0, 0]) + bytes(392),
    # A GNU recutils database: plain text records.
    "books.rec": b"%rec: Book\n%key: Id\n\nId: 1\nTitle: GNU Emacs Manual\nAuthor: Richard M. Stallman\n\n"
                 b"Id: 2\nTitle: The Colour of Magic\nAuthor: Terry Pratchett\n",
    # A CRI game archive (CRIWARE's CPK).
    "data.cpk": b"CPK \xff\x00\x00\x00" + bytes(2040),
    # A 3D printer's model in Additive Manufacturing Format (XML).
    "cube.amf": b'<?xml version="1.0" encoding="UTF-8"?>\n<amf unit="millimeter" version="1.1">\n'
                b'  <object id="0">\n    <mesh>\n      <vertices/>\n    </mesh>\n  </object>\n</amf>\n',
    # SELinux's file contexts.
    "file_contexts.fc": b"/usr/sbin/httpd\t--\tgen_context(system_u:object_r:httpd_exec_t,s0)\n"
                        b"/var/www(/.*)?\t\tgen_context(system_u:object_r:httpd_sys_content_t,s0)\n",
    # A Fortran submodule's interface, as gfortran writes it: gzip.
    "geometry@impl.smod": bytes([0x1f, 0x8b, 0x08, 0x00]) + bytes(200),
    # A Source game's archive directory (Valve's VPK, version 2).
    "pak01_dir.vpk": bytes([0x34, 0x12, 0xaa, 0x55, 0x02, 0x00, 0x00, 0x00]) + bytes(400),
    # A Minecraft region file: a table of its chunks' offsets, then their times.
    "r.0.0.mca": bytes([0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x03, 0x01]) * 16 + bytes(8064),
    # An Aperio microscope slide scan (a TIFF file).
    "slide.svs": b"II*\x00\x08\x00\x00\x00" + bytes(600),
    # A Finale score (Finale 2014 and later: a ZIP, its mimetype first).
    "Prelude in C.musx": b"PK\x03\x04\x14\x00\x00\x00\x00\x00" + bytes(16) + b"mimetype"
                         + b"application/vnd.makemusic.notation" + bytes(400),
    # Another program's .pdv: most start "BMDT".
    "Wedding edit.pdv": b"BMDT\x01\x00\x00\x00" + bytes(600),
    # A text form under .stx, GPS waypoints (.way) and another program's
    # index (.sdx).
    "Return 2025.stx": b"STX-TAX 2.1\r\nFORM=1040\r\nNAME=Sample\r\n",
    "Hike.way": b"W  WPT001 S33.86 E151.21 Start\nW  WPT002 S33.87 E151.22 Summit\n",
    "catalog.sdx": bytes.fromhex("53445849000100000000000000000000") + bytes(400),
    # The 302nd part of a split archive (7-Zip, HJSplit): no head of its own,
    # bytes as random as compressed data. Played as D-Cinema sound, it is
    # loud white noise.
    "backup.7z.302": random.Random(302).randbytes(256 * 1024),
    # Random bytes under D-Cinema sound's other name, which FFmpeg's same
    # reader takes: as loud.
    "backup.7z.daud": random.Random(1302).randbytes(256 * 1024),
    # The 722nd part: FFmpeg takes any file named .722 as raw G.722, which
    # has no header, and plays it as loud white noise too.
    "backup.7z.722": random.Random(722).randbytes(256 * 1024),
    # An Amiga picture (IFF ILBM: 16 x 16, 1 bit plane, a black and white
    # palette, checkered), which FFmpeg shows as a one-frame video, under
    # .iff; a voxel model (Simple Voxels: a ZIP) under .svx; another
    # program's project under .wve (XML); a StarMath formula under .smf
    # (StarOffice's compound file).
    "Boing.iff": (lambda body: b"FORM" + struct.pack(">I", 4 + len(body)) + b"ILBM" + body)(
        b"BMHD" + struct.pack(">IHHhhBBBBHBBhh", 20, 16, 16, 0, 0, 1, 0, 0, 0, 0, 1, 1, 320, 200)
        + b"CMAP" + struct.pack(">I", 6) + bytes([0, 0, 0, 255, 255, 255])
        + b"BODY" + struct.pack(">I", 32) + bytes([0xAA, 0xAA, 0x55, 0x55]) * 8),
    "teapot.svx": b"PK\x03\x04\x14\x00\x00\x00\x08\x00" + bytes(16) + b"manifest.xml" + bytes(300),
    "Holiday.wve": b'<?xml version="1.0" encoding="UTF-8"?>\n<Project version="3.1">\n  <Timeline/>\n</Project>\n',
    "formula.smf": bytes.fromhex("d0cf11e0a1b11ae1") + bytes(504),
    # A MacPaint picture (.mac: version 2, then its patterns), a comic book
    # packed with ACE (.cba), a Setext text (.etx), another program's format
    # file (.fmt) and a FamiTracker song (.ftm), which neither engine reads.
    "Portrait.mac": b"\x00\x00\x00\x02" + bytes([0xff, 0x00]) * 150 + bytes(212),
    "Issue 1.cba": bytes.fromhex("3a6d3100000090") + b"**ACE**" + bytes([0x14, 0x0a]) + bytes(500),
    "Notes.etx": b"Title\n=====\n\n  A paragraph of Setext, with **bold** and ~italic~ words.\n",
    "report.fmt": b"FORMAT REPORT\n  WIDTH 80\n  LINES 60\nEND\n",
    "Theme.ftm": b"FamiTracker Module" + bytes([0x40, 0x04, 0, 0]) + b"PARAMS" + bytes(400),
    # An FL Studio plugin state (.fst: "FLhd" and "FLdt" chunks, as its
    # projects are), long enough to reach where a module's tag would be.
    "Lead synth.fst": b"FLhd" + struct.pack("<IHHH", 6, 0x10, 1, 96) + b"FLdt" + struct.pack("<I", 1500) + bytes(1500),
    # An IBM Spectrum LSF job script (.lsf).
    "render.lsf": b"#!/bin/bash\n#BSUB -J render\n#BSUB -n 4\n#BSUB -o render.%J.out\n\n./render --frames 1-240\n",
    # A PostScript page (.ps) and an Encapsulated PostScript picture with
    # its binary header (C5 D0 D3 C6) under the same name; a Windows Media
    # Photo picture (.wmp: JPEG XR, "II" BC 01).
    "Poster.ps": b"%!PS-Adobe-3.0\n%%Pages: 1\n%%EndComments\n/Helvetica findfont 24 scalefont setfont\n"
                 b"72 720 moveto (Hello) show showpage\n%%EOF\n",
    "Logo.ps": bytes.fromhex("c5d0d3c6") + struct.pack("<IIIIII", 30, 200, 0, 0, 0, 0) + b"\xff\xff" + bytes(200),
    "Snapshot.wmp": b"II\xbc\x01" + struct.pack("<I", 8) + bytes(400),
    # Fuxoft's ZX Spectrum AY music (.fxm), as his fxmasm.lua compiles it:
    # "FXSM", the load address less 6, the three voices' addresses, then
    # their bytes. Neither engine reads it.
    "Axel F.fxm": b"FXSM" + struct.pack("<HHHH", 0x8000, 0x8006, 0x8040, 0x8080) + bytes([0x84, 0x30, 0x0c]) * 600,
    # An R Markdown notebook (.rmd), an NScripter game archive (.nsa: its
    # count of files, where the data starts, then each name and size), an
    # Adobe Flash project (.fla: an Office compound file, CS4 and older)
    # and a FontForge font (.sfd).
    "analysis.Rmd": b'---\ntitle: "Survey"\noutput: html_document\n---\n\n```{r}\nsummary(cars)\n```\n',
    "arc.nsa": struct.pack(">HI", 2, 64) + b"bg\\title.png\0" + bytes(9) + b"voice\\01.ogg\0" + bytes(300),
    "Banner.fla": bytes.fromhex("d0cf11e0a1b11ae1") + bytes(504),
    "Sans.sfd": b"SplineFontDB: 3.2\nFontName: Sans\nFullName: Sans\nFamilyName: Sans\nWeight: Regular\n",
    # A HotDocs answer file and an IBM i2 Analyst's Notebook chart (.anx,
    # both XML), a NIST Smokeview case as FDS writes it and a NuSMV model
    # (.smv, both text).
    "Client intake.anx": b'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\r\n'
                         b'<AnswerSet title="Client intake" version="1.1">\r\n'
                         b'<Answer name="Client Name TE"><TextValue>Jane Example</TextValue></Answer>\r\n'
                         b"</AnswerSet>\r\n",
    "Network chart.anx": b'<?xml version="1.0" encoding="UTF-8"?>\n<Chart IdReferenceLinking="true">\n'
                         b'<ChartItemCollection><ChartItem Label="Person A"><End><Entity EntityId="E1" '
                         b'Identity="Person A"/></End></ChartItem></ChartItemCollection>\n</Chart>\n',
    "room_fire.smv": b"TITLE\n Room fire test\n\nFDSVERSION\n FDS6.9.1-0-g889da6ae0-release\n\nENDF\n room_fire.end\n\n"
                     b"INPF\n room_fire.fds\n\nNMESHES\n     1\n\nGRID   MESH1\n   40    20    20     0\n" * 20,
    "mutex.smv": b"MODULE main\nVAR\n  s0 : {noncritical, trying, critical};\n  turn : boolean;\nASSIGN\n"
                 b"  init(s0) := noncritical;\nLTLSPEC G !(s0 = critical & turn)\n",
    # Two programs' string tables (.str): one as text, one binary (a count,
    # each string's offset, then the strings in UTF-16); and µ-law sound
    # with no header (.ulw), from which no rate can be read: a slow wave
    # around its silence, FF.
    "Menu.str": b'STRINGTABLE\r\nBEGIN\r\n  IDS_OPEN "Open"\r\n  IDS_SAVE "Save"\r\nEND\r\n',
    "english.str": struct.pack("<I", 3) + struct.pack("<3I", 16, 28, 40)
                   + "New game".encode("utf-16-le")[:12] + "Load".encode("utf-16-le") + bytes(4)
                   + "Options".encode("utf-16-le"),
    "Beep.ulw": bytes([0xff, 0xf0, 0xe8, 0xf0, 0xff, 0x70, 0x68, 0x70]) * 500,
    # A synthesizer's preset bank (a RIFF of its own, no WAV) and a
    # renderer's lighting cache (.amb, both binary); plug-in packages as XML
    # and as INI text (.mjp); a game's data file, a disc image (ISO 9660's
    # "CD001" at 32 KB) and one whose "xmd" has no channels (.xmd).
    "Pads.amb": b"RIFF" + struct.pack("<I", 616) + b"PBNKhead" + bytes([0x40]) * 600,
    "Scene.amb": struct.pack("<II", 2, 256) + struct.pack("<ff", 1.0, 0.2) * 80,
    "Reverb.mjp": b'<?xml version="1.0"?>\r\n<package name="Reverb" version="2.1">\r\n'
                  b'  <file src="reverb.dll"/>\r\n</package>\r\n',
    "Delay.mjp": b"[Package]\r\nName=Delay\r\nVersion=2.1\r\nFiles=delay.dll\r\n",
    "level1.xmd": b"KON\0" + struct.pack("<I", 16) + bytes([0x5a]) * 900,
    "Disc.xmd": bytes(0x8000) + b"\x01CD001\x01\0" + b" " * 2040,
    "Empty.xmd": b"xmd\0" + struct.pack("<HI", 44100, 0x15000) + bytes([0x11]) * 600,
    # Under the twenty-second group's names: a Nintendo Switch package
    # (.nsp: "PFS0", its file count and string table), raw 16-bit sound
    # with no header (.pcm), a headerless GameCube ADPCM stream and a DERF
    # with no channels (.adp), a disc's own data (.dvd), a list of shell
    # renames (.mv), a screenplay (.movie), a "MOVI" of a version FFmpeg
    # doesn't read (.mv), another program's binary data (.imx) and Personal
    # Ancestral File's family tree (.paf): each would fail.
    "Game.nsp": b"PFS0" + struct.pack("<III", 2, 0x40, 0) + bytes(0x30) + b"main\0main.npdm\0" + bytes(0x200),
    "Voice.pcm": b"".join(struct.pack("<h", int(8000 * math.sin(i / 7))) for i in range(4000)),
    "Track.adp": bytes([0x22, 0x00, 0x22, 0x00]) + bytes([0x31, 0x13, 0x0f, 0xf0] * 2000),
    "Silent.adp": b"DERF" + struct.pack("<II", 0, 4096) + bytes([0x81, 0x01]) * 600,
    "Menu.dvd": b"DVDVIDEO-VMG" + bytes(0x2000),
    "rename.mv": b"mv old_name.txt new_name.txt\nmv draft.doc final.doc\n",
    "Scene.movie": b"INT. KITCHEN - NIGHT\n\nA kettle boils. ANNA reads at the table.\n",
    "Old.mv": b"MOVI" + struct.pack(">H", 3) + bytes(600),
    "Level.imx": b"IMX\x01" + struct.pack("<IIH", 7, 512, 0x0201) + bytes([0x5a]) * 900,
    "Family.paf": b"PAF5" + struct.pack("<I", 0x200) + b" " * 1200,
    # Under the twenty-third group's names: a Mach3 CNC macro (.m1s, text),
    # a Max Payne mod package (.mpm: "RAS") and a web page (.mpm), a
    # LibreOffice gallery view (.sdv: OLE2) and settings (.sdv, XML), a
    # TopSpeed database (.tps: "tOpS" at 14), a Topcon receiver's log, a
    # TexturePacker project (XML) and a Tinn-R script (.tps), and an audio
    # CD's track copied as raw CD audio with no header (.cdda: a slow wave).
    "M6Start.m1s": b"' M6 tool change\r\nSub Main()\r\n  DoSpinStop()\r\n  Code \"G00 Z1.0\"\r\nEnd Sub\r\nMain\r\n",
    "Small mod.mpm": b"RAS\0" + struct.pack("<I", 0x15a) + bytes([0x33]) * 600,
    "Gallery.sdv": bytes.fromhex("d0cf11e0a1b11ae1") + bytes(16) + struct.pack("<HHHH", 0x3e, 3, 0xfffe, 9) + bytes(600),
    "Customers.tps": bytes(4) + struct.pack("<H", 0x200) + bytes(8) + b"tOpS\0\0" + bytes([0x47]) * 600,
    "log0612a.tps": b"JP055RLOGF JPS 0612 " + bytes([0x47]) * 600,
    "sprites.tps": b'<?xml version="1.0" encoding="UTF-8"?>\n<data version="1.0">\n<struct type="Settings">\n'
                   b"</struct>\n</data>\n",
    "Start.mpm": b"<html>\r\n<head><title>Start</title></head>\r\n<body>Welcome</body>\r\n</html>\r\n",
    "Setup.sdv": b'<?xml version="1.0" encoding="UTF-8"?>\n'
                 b'<oor:items xmlns:oor="http://openoffice.org/2001/registry">\n</oor:items>\n',
    "analysis.tps": b"# Tinn-R\nlibrary(stats)\nx <- rnorm(100)\nsummary(x)\n",
    "Track 03.cdda": struct.pack("<8h", 0, 2000, 4000, 2000, 0, -2000, -4000, -2000) * 2000,
    # Under .swa: Director's Shockwave Audio head with no MP3 after it, and
    # another program's binary (ACDSee's and Scrapbook Factory's albums and
    # a GPS guidance program's files use the name); under .qta, a "qtar"
    # archive (tar).
    "loop.swa": bytes.fromhex("0000014000000003") + b"\0\0MACRZ" + random.Random(1401).randbytes(4096),
    "album.swa": random.Random(1402).randbytes(4096),
    "Backup.qta": (b"Recording.m4a".ljust(100, b"\0") + b"0000644\0" + bytes(148) + b"ustar\x0000"
                   + bytes(255) + random.Random(1403).randbytes(1024)),
}

# Other programs' files past 16 MB, the size up to which the player reads
# every file under a shared name: each as it starts, the rest left empty
# (sparse, so they cost no disk). A Max Payne mod package (.mpm: about
# 25 MB), a TopSpeed database (.tps: up to gigabytes), raw CD audio
# (.cdda: 40 MB, four minutes), and an album and an archive under .swa and
# .qta, whose sizes aren't known. A dropped folder can play its biggest file
# first, so a stranger here would be the first to fail.
BIG_STRANGERS = {
    "Mod.mpm": (b"RAS\0" + struct.pack("<I", 0x15a), 25 * 1024 * 1024),
    "Orders.tps": (bytes(4) + struct.pack("<H", 0x200) + bytes(8) + b"tOpS\0\0", 40 * 1024 * 1024),
    "Track 05.cdda": (struct.pack("<8h", 0, 2000, 4000, 2000, 0, -2000, -4000, -2000) * 64, 40 * 1024 * 1024),
    "Big album.swa": (random.Random(1404).randbytes(4096), 20 * 1024 * 1024),
    "Big backup.qta": (b"Recording.m4a".ljust(100, b"\0") + b"0000644\0" + bytes(148) + b"ustar\x0000" + bytes(255),
                       20 * 1024 * 1024),
}

LOADFILE = re.compile(r'Run command: loadfile, .*?args=\[url="((?:[^"\\]|\\.)*)"')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--song", required=True)
    ap.add_argument("--mpv-option", action="append", default=[])
    args = ap.parse_args()

    root = tempfile.mkdtemp(prefix="vp-others-")
    try:
        folder = os.path.join(root, "Music and more")
        os.mkdir(folder)
        song = os.path.join(folder, "01 Song" + os.path.splitext(args.song)[1])
        shutil.copyfile(args.song, song)
        for name, data in STRANGERS.items():
            with open(os.path.join(folder, name), "wb") as f:
                f.write(data)
        for name, (head, size) in BIG_STRANGERS.items():
            with open(os.path.join(folder, name), "wb") as f:
                f.write(head)
                f.truncate(size)
        log = os.path.join(root, "mpv.log")
        env = dict(os.environ, VP_SETTINGS_DIR=os.path.join(root, "settings"), VP_NO_SYSTEM_MEDIA_KEYS="1")
        command = [args.app, "--exit-on-end", "--mpv-option", "ao=null", "--mpv-option", "log-file=" + log]
        for option in args.mpv_option:
            command += ["--mpv-option", option]
        try:
            run = subprocess.run(command + [folder], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, errors="replace", timeout=90)
        except subprocess.TimeoutExpired as e:
            output = e.output.decode(errors="replace") if isinstance(e.output, bytes) else (e.output or "")
            print("The app didn't end within 90 s:\n" + output)
            return 1
        with open(log, encoding="utf-8", errors="replace") as f:
            loaded = [m.group(1).replace("\\\\", "\\") for m in LOADFILE.finditer(f.read())]
        names = [os.path.basename(path) for path in loaded]
        print(f"exit code {run.returncode}; loaded: {names}")
        if run.returncode != 0 or names != [os.path.basename(song)]:
            print("Expected exit code 0 and the song alone. The app said:\n" + run.stdout)
            return 1
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
