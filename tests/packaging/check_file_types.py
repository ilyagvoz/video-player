#!/usr/bin/env python3
"""Checks what the Windows and macOS installers and the Linux AppImage register
for opening files.

Writes the Inno Setup script and Info.plist exactly as a Windows or macOS
build does (cmake/FileTypes.cmake in script mode), then checks:

  Windows (VideoPlayer.iss)
    - every type the Open dialog offers is offered under "Open with": an
      OpenWithProgids value, SupportedTypes and the Default apps list
      (Capabilities, RegisteredApplications);
    - nothing takes over a type: no line writes a type's own default value
      (Software\\Classes\\.mp4 itself) or touches UserChoice, and there is
      no task that would;
    - the uninstaller removes every entry: each line is our own value
      (uninsdeletevalue) or lies under a key of ours that it deletes
      (uninsdeletekey);
    - the open command passes the file ("%1") and Explorer may open any
      number of selected files at once (MultiSelectModel=Player).
  macOS (Info.plist)
    - it is a valid property list;
    - every type the Open dialog offers is listed, by extension or by a
      type declared in the file;
    - no whole family of types is claimed (public.movie, public.audio and
      the like): macOS counts copy-protected iTunes files (.m4p) and Audible
      audiobooks (.aa, .aax) among them, which no shipped engine plays;
      each type claimed by name is one the file declares itself;
    - each document type is a Viewer, and each media type is "Alternate"
      (never the default by itself);
    - a folder dropped on the Dock icon is accepted (opens as a playlist):
      one document type for plain folders (public.folder) and those of a
      Blu-ray disc or camcorder card (public.avchd-collection, a package to
      macOS) alone, at rank "None", so the app is never a folder's default
      app;
    - each type the file declares is video or audio and is listed.
  Linux (packaging/linux/video-player.desktop)
    - it opens several files at once (%F) and names only types that a file of
      an offered type can have: no pictures, documents or folders;
    - where this computer has the desktops' own list of types
      (shared-mime-info), every offered type that the list knows as video or
      audio is named.
  Both installers, and the Open dialog
    - the installers register exactly the types the Open dialog offers and
      folders are read for (src/playlist/MediaFiles.cpp: mediaExtensions(),
      the playlists and .cue): none missing, none more;
    - every format the format test plays is offered (bar the samples
      misnamed on purpose, wrongext_...);
    - every offered type has played on both shipped engines: in the format
      test, or with a sample on both (PLAYED_ON_BOTH), or, for the few that
      no free tool can make a sample of, both engines have its decoder
      (DECODER_BY_NAME); and each of those lists names only offered types;
    - no type the shipped engines can't play (ENGINES_CANT_PLAY) is offered
      by the installers, the Open dialog or folder reading.

Exit code 0 if all hold. Run by ctest (installer_file_types) on Linux:

  python3 tests/packaging/check_file_types.py --cmake cmake --work <folder>
"""

import argparse
import os
import plistlib
import re
import subprocess
import sys

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
# Formats of the format test the app refuses on purpose (it says why):
# LC3 (Bluetooth LE Audio), which neither the Windows nor the Mac build's
# FFmpeg can decode (it needs liblc3). MIDI plays through the app's own
# synthesizer.
NOT_OFFERED = {"lc3"}
# Formats of the format test the app plays for what is inside, not by
# name: a Video CD's AVSEQ01.DAT (RIFF CDXA), as countless other programs
# save .dat files too (a folder's .dat is looked inside: mayBeMediaInside()
# in src/playlist/MediaFiles.cpp).
BY_CONTENT = {"dat"}

failures = []


def check(ok, what, detail=""):
    print(("PASS " if ok else "FAIL ") + what + (f"  -- {detail}" if detail and not ok else ""))
    if not ok:
        failures.append(what)


def format_test_extensions():
    text = open(os.path.join(REPO, "tests", "formats", "generate_clips.py"), encoding="utf-8").read()
    # A sample named wrongext_... is misnamed on purpose (an MP4 saved as
    # .txt, a Video CD's .dat): the app plays it for what is inside, so its
    # extension is no type the app offers.
    exts = {name.rsplit(".", 1)[1].lower() for name in re.findall(r'file="([^"]+\.[A-Za-z0-9]+)"', text)
            if not name.startswith("wrongext_")}
    return exts - NOT_OFFERED - BY_CONTENT


def app_extensions():
    """The types the Open dialog offers and folders are read for:
    mediaExtensions(), the playlists and CUE sheets (MediaFiles.cpp)."""
    text = open(os.path.join(REPO, "src", "playlist", "MediaFiles.cpp"), encoding="utf-8").read()
    text = re.sub(r"//[^\n]*", "", text)
    block = text[text.index("mediaExtensions("):text.index("nonMediaExtensions()")]
    exts = set(re.findall(r'"([a-z0-9+-]+)"', block))
    lists = text[text.index("playlistExtensions()"):]
    lists = lists[:lists.index("}")]
    exts |= set(re.findall(r'"([a-z0-9+-]+)"', lists))
    if 'QStringLiteral("*.cue")' in text:
        exts.add("cue")
    return exts


# File types the engines the app ships can't play: offered nowhere (Open
# dialog, folder reading, "Open with"). Found on 11 December 2026 by playing
# a sample of every offered type with the Windows build under Wine
# (scripts/wine/check-wine.py) and with the Mac's engine pins
# (packaging/macos/build-libmpv.sh) built on Linux.
# None today. Raw Dirac (.drc) was here: FFmpeg decodes its frames, but
# stamps them with times that mpv (0.37 to 0.42 and later) dropped them all
# for, ending the file at once. The app now plays it frame by frame at the
# rate its header states (src/player/LocalStreams.h, isRawDirac()), and the
# format test plays a sample.
ENGINES_CANT_PLAY = {}


# Offered types the format test has no sample of, each played to its end
# with a sample of its own on both engines the app ships, on 11 December
# 2026: with the Windows build under Wine (scripts/wine/check-wine.py) and
# with the Mac's engine pins (packaging/macos/build-libmpv.sh) built on
# Linux. The playlists and the CUE sheet played every song they name. The
# second group the same way on 12 December 2026: security cameras' and
# dashcams' .dav .264 .265, TV recorders' .tp, broadcast .gxf, Winamp's .nsv,
# Android's .awb, Broadcast Wave .bwf, game music .adx .ast. The third group
# on 15 December 2026, each with its sample from offered_clips.py: with the
# Windows build under Wine, played to the end in the installed app, and with
# the Mac's engine pins (FFmpeg 8.0 from its n8.0 tag, libopenmpt 0.8.10)
# built on Linux, decoded to the end with no error. The Mac pins' mpv
# itself was not built for this group: these files go through FFmpeg's
# demuxers and decoders alone (and libopenmpt's, for the tracker music).
# The fourth group, on 16 December 2026, the same three ways. The fifth
# group later that day the same three ways (game music and sound,
# dictation, samplers, astronomy cameras, MythTV, more trackers). The sixth
# group the same day, each with its sample from offered_clips.py: played
# to the end by the Windows build's pinned libmpv under Wine (a small
# libmpv program, every channel at its level and the start intact), by
# Ubuntu 26.04's libmpv (FFmpeg 8.0.1, libopenmpt 0.8.4), and with the Mac
# pins' FFmpeg 8.0 (its n8.0 tag) and libopenmpt 0.8.10 built on Linux,
# decoded to the end at the same levels (the PCM .rsd's last, short packet
# is flagged corrupt there and on 8.0.1, and played whole all the same).
# The seventh group, on 16 December 2026, the same three ways (PlayStation
# 2's .ads, ATRAC3's .at3, DTS-HD's .dtsma, eleven more trackers).
# The eleventh group, on 16 December 2026, the same three ways: games' cut
# scenes (Bink, Smacker, GameCube's THP, Sega FILM), recorders' .rec, raw
# H.266, TAK and Monkey's Audio (written byte by byte, so off the list
# below), dictaphones' ACT, raw AAC as .adt and four more trackers.
# The twelfth group, on 16 December 2026: games' Sofdec2 film scenes
# (.usm), recorders' LVF, Amiga CDXL, Playdate video, raw H.261 and H.263,
# game sound (.svag .vpk .xvag .svs .genh .musx .mca), raw G.729,
# aptX and aptX HD, played to the end under Wine and by Ubuntu 26.04's
# libmpv. For the Mac the FFmpeg pin was read, not built: none of the
# readers and decoders these use differ between its n8.0 tag and 8.0.1.
# The thirteenth group, on 17 December 2026: TiVo recordings (.ty .ty+),
# Adobe filmstrips (.flm), raw H.264 as .h26l, game sound (.tun .way),
# D-Cinema sound (.302 .daud), samplers' .sdx and four more trackers (.sfx2
# .stx .unic .gmc), played to the end under Wine and by Ubuntu 26.04's
# libmpv.
# The fourteenth group, on 17 December 2026: MP4 players' films (.mtv), DVB
# recordings (.pva), Amiga sound (.8svx .svx .iff .16sv),
# BW64 (.bw64), Psion voice notes (.wve) and MIDI as .smf, played to the end
# under Wine and by Ubuntu 26.04's libmpv (MIDI by the app's synthesizer).
# The fifteenth group, on 17 December 2026: Phantom's high-speed films
# (.cine), Monkey's Audio as .mac and eight more trackers (.tcb .etx .cba
# .c67 .fmt .puma .ftm .gtk), played to the end under Wine and by Ubuntu
# 26.04's libmpv.
# The sixteenth group, on 17 December 2026: RealMedia as .rv .rvx .rax,
# 3GPP2 as .3gpp2, Motion JPEG 2000 as .mjp2, AIFF-C as .aiffc, Vivo films
# (.viv .vivo) and three more trackers (.mms .fst .dsym), played to the end
# under Wine and by Ubuntu 26.04's libmpv.
# The seventeenth group, on 17 December 2026: AVI as .avf, MP4 as .mpg4,
# ASF as .lsf, raw MPEG-2 video as .mpv2, Annodex's Ogg (.axv .axa),
# WavPack as .wvp, MP3 as .mpega, Ensoniq PARIS (.fap), SBaGen's sequences
# (.sbg) and OggMod's modules (.oxm), played to the end under Wine and by
# Ubuntu 26.04's libmpv.
# The eighteenth group, on 17 December 2026: MPEG program streams as .mpeg1
# .mpeg2 .ps, MP4 as .mpeg4 .mpv4 .hdmov, ASF as .wmp, AVI as .vfw, FLV as
# .fxm, MPEG audio as .mp2a .m3a and M4A as .mp4a, played to the end under
# Wine and by Ubuntu 26.04's libmpv.
# Later the same day: FLIC under Media Player Classic's name (.flic), its
# sample and 30 s copies (Animator and Animator Pro FLIC) played to the end
# by the Windows build's pinned libmpv under Wine, exact seeks landing,
# and decoded to the end, every frame, by the Mac pins' FFmpeg 8.0 with
# the app's patches, built on Linux; the app plays its sample in Ubuntu
# 26.04.
# The nineteenth group, on 18 December 2026: RealMedia as .rmd .rmj, AVI as
# .div, MP4 as .m4e, MPEG-TS as .hdv, raw H.263 as .263, Sofdec films
# (.sfd), NSV sound as .nsa, FLAC as .fla, ADTS AAC as .aacp and DTS in WAV
# as .dtswav, played to the end under Wine and by Ubuntu 26.04's libmpv.
# The twentieth group, on 18 December 2026: MKVToolNix's names .evob (MPEG
# program streams), .webmv and .webma (WebM), .eb3 (E-AC-3), .truehd and
# .true-hd (TrueHD) and .dts-hd (DTS), Annodex's .anx and SigmaTel's Motion
# Video (.smv), played to the end, with Right and Left landing on 30 s
# copies, under Wine and by Ubuntu 26.04's libmpv.
# The twenty-first group, on 18 December 2026: raw Motion JPEG as .mjp,
# MPEG program streams as .mpg2, MPEG-1 as .m75, the Bitmap Brothers' JV
# films (.jv), MP3 as .mpg3, Sun's µ-law audio as .ulw, IEC 61937 S/PDIF
# streams (.spdif), ambisonic B-format WAV (.amb), Dreamcast streams (.str)
# and Konami's XMD (.xmd), played to the end, with Right and Left landing
# on 30 s copies, under Wine and by Ubuntu 26.04's libmpv.
# The twenty-second group, on 18 December 2026: DVD-flavoured MPEG-2
# program streams (.dvd), Silicon Graphics' movies (.mv, .movie),
# Simbiosis Interactive's IMAX films (.imx), Youku's downloads (.kux),
# Konami's MTAF (.mtaf), High Voltage's ALP (.pcm), Computerized Speech
# Lab's speech files (.nsp), Xilam's DERF (.adp) and Ensoniq PARIS under
# its other name (.paf), played to the end, with Right and Left
# landing on 30 s copies, under Wine and by Ubuntu 26.04's libmpv.
# Karaoke discs' CD+G pictures (.cdg), on 18 December 2026: the sample alone
# (silent) played to the end under Wine and by Ubuntu 26.04's libmpv (the
# format check), and a track's pictures with its MP3 beside them as their
# sound under Wine (tst_player karaokePicturesPlayWithTheirSong) and by
# Ubuntu 26.04's mpv 0.41 (--audio-files, as the app sets it).
# The twenty-third group, on 18 December 2026: names other players and
# systems give formats the app plays: MPEG-1 as .m1s, .mpm, .mpv1 and
# .mp1v, 3GPP as .sdv, MP4 as .lmp4, MPEG-TS as .tps, Apple's QuickTime
# audio (.qta: AAC beside a spatial APAC track), AIFF as .cdda and MP3 as
# .swa, played to the end, with Right and Left landing on 30 s copies,
# under Wine and by Ubuntu 26.04's libmpv.
PLAYED_ON_BOTH = set("""
    3g2 3ga 3gp2 3gpp adts aif aifc alac amr amv asf av1 divx dtshd
    dvr-ms evo f4v gsm h264 h265 hevc it ivf kar m1v m2p m2t m2v m4r m4v
    midi mjpeg mjpg mk3d mlp mp+ mp1 mp2v mp4v mpa mpc mpe mpeg mpp mpv mts
    nut obu oga ogm qt ra rmi rmvb roq s3m snd svi thd tod trp tts voc vp8
    vp9 vro wtv xm y4m
    m3u m3u8 pls cue
    dav 264 265 tp gxf nsv awb bwf adx ast
    ogx dif xvid gvi ismv wm moov mqv k3g skm
    m1a m2a mpga wave rf64 latm loas a52 f4a f4b isma mptm stm 669 mtm
    mj2 vdr ssif fli flc
    mmf sox ircam g722 sph avr oma aa3 nst wow stk m15 umx okt ult far ptm
    ser nuv avc brstm bfstm bcstm vag ss2 msf xwm xwma aud dss sds omg digi dbm gdm
    pt36 st26 ice dsm imf wsd dfpwm rso sbc msbc 722 sf nist pvf rsd qoa
    ads at3 dtsma med psm j2b dmf mt2 mdl ams sfx stp dtm plm
    bik smk thp cpk rec 266 vvc h266 tak ape act adt rtm amf fc fc13 fc14 smod symmod
    usm lvf cdxl pdv h261 h263 svag vpk xvag svs genh musx mca g729 aptx aptxhd
    ty ty+ flm h26l tun way 302 daud sdx sfx2 stx unic gmc
    mtv pva 8svx svx iff 16sv bw64 wve smf
    cine mac tcb etx cba c67 fmt puma ftm gtk
    rv rvx 3gpp2 mjp2 viv vivo rax aiffc mms fst dsym
    avf mpg4 lsf mpv2 axv wvp mpega axa fap sbg oxm
    mpeg1 mpeg2 ps mpeg4 mpv4 hdmov wmp vfw fxm mp2a m3a mp4a
    rmd div m4e hdv 263 sfd rmj nsa fla aacp dtswav
    evob webmv anx smv eb3 truehd true-hd dts-hd webma
    mjp mpg2 m75 jv mpg3 ulw spdif amb str xmd
    dvd mv movie imx kux mtaf pcm nsp adp paf
    cdg
    flic
    m1s mpm mpv1 mp1v sdv lmp4 tps qta cdda swa
""".split())

# Offered types no free tool can make a sample of: untested, but both
# engines' FFmpeg has the decoder, found by name in the Windows build's
# libmpv-2.dll and in the Mac pins' libavcodec and libavformat. Shorten has
# had a sample in the Linux format check since 14 December 2026 (written
# bit by bit: tests/formats/offered_clips.py), not yet played on both.
DECODER_BY_NAME = {
    "shn": "Shorten",
}

# Families of types: claiming one claims every type macOS counts in it,
# among them copy-protected iTunes music (.m4p) and Audible audiobooks
# (.aa, .aax), which no shipped engine plays.
MAC_FAMILIES = {"public.movie", "public.audio", "public.audiovisual-content", "public.video",
                "public.content", "public.data", "public.item", "public.playlist"}


# ------------------------------------------------------------------ Windows --
def parse_iss_registry(text):
    """The [Registry] lines as dicts: Root, Subkey, ValueName, Flags, Tasks..."""
    entries = []
    section = None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith(";"):
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1]
            continue
        if section != "Registry":
            continue
        entry = {}
        for m in re.finditer(r'(\w+):\s*("(?:[^"]|"")*"|[^;]*)', line):
            value = m.group(2).strip()
            if value.startswith('"') and value.endswith('"'):
                value = value[1:-1].replace('""', '"')
            entry[m.group(1)] = value
        entry["Flags"] = set(entry.get("Flags", "").split())
        entry["_line"] = line
        entries.append(entry)
    return entries


def check_windows(iss_text, exts):
    reg = parse_iss_registry(iss_text)
    check(len(reg) > 0, "Windows: the installer script has registry entries")

    def has(pred):
        return any(pred(e) for e in reg)

    missing = {"OpenWithProgids": [], "SupportedTypes": [], "Default apps list": []}
    for ext in sorted(exts):
        if not has(lambda e: e["Subkey"].lower() == rf"software\classes\.{ext}\openwithprogids"
                   and e.get("ValueName") == "VideoPlayer.media" and "uninsdeletevalue" in e["Flags"]):
            missing["OpenWithProgids"].append(ext)
        if not has(lambda e: e["Subkey"] == r"Software\Classes\Applications\VideoPlayer.exe\SupportedTypes"
                   and e.get("ValueName") == "." + ext):
            missing["SupportedTypes"].append(ext)
        if not has(lambda e: e["Subkey"] == r"Software\VideoPlayer.App\Capabilities\FileAssociations"
                   and e.get("ValueName") == "." + ext and e.get("ValueData") == "VideoPlayer.media"):
            missing["Default apps list"].append(ext)
    for what, lst in missing.items():
        check(not lst, f'Windows: every type the Open dialog offers is in "Open with" ({what})',
              "missing: " + " ".join(lst))
    check(has(lambda e: e["Subkey"] == r"Software\RegisteredApplications" and e.get("ValueName") == "Video Player"
              and e.get("ValueData") == r"Software\VideoPlayer.App\Capabilities"),
          "Windows: listed in Settings > Apps > Default apps (RegisteredApplications)")

    # No takeover.
    takeover = [e["_line"] for e in reg
                if re.fullmatch(r"software\\classes\\\.[^\\]+", e["Subkey"].lower()) and not e.get("ValueName")]
    check(not takeover, "Windows: no file type's default app is changed", "; ".join(takeover[:3]))
    check(not any("userchoice" in e["Subkey"].lower() for e in reg), "Windows: UserChoice is never touched")
    tasks = re.search(r"^\[Tasks\](.*?)^\[", iss_text, re.S | re.M)
    names = set(re.findall(r'^Name:\s*"([^"]+)"', tasks.group(1), re.M)) if tasks else set()
    check(names == {"openwith", "desktopicon"},
          "Windows: the installer's options are \"Open with\" and a desktop icon (none makes it the default app)",
          "options: " + " ".join(sorted(names)))

    # The uninstaller removes everything.
    deleted_keys = [e["Subkey"].lower() for e in reg if "uninsdeletekey" in e["Flags"]]

    def removed(e):
        if "uninsdeletevalue" in e["Flags"] and e.get("ValueName"):
            return True
        key = e["Subkey"].lower()
        return any(key == k or key.startswith(k + "\\") for k in deleted_keys)

    left = [e["_line"] for e in reg if not removed(e)]
    check(not left, "Windows: the uninstaller removes every registry entry", "; ".join(left[:3]))
    shared = [e["_line"] for e in reg if "uninsdeletekey" in e["Flags"]
              and (re.fullmatch(r"software\\classes\\\.[^\\]+(\\openwithprogids)?", e["Subkey"].lower())
                   or e["Subkey"].lower() in (r"software\registeredapplications", r"software\classes", "software"))]
    check(not shared, "Windows: the uninstaller deletes no key shared with other apps", "; ".join(shared[:3]))

    # Opening files.
    for key in (r"Software\Classes\VideoPlayer.media\shell\open", r"Software\Classes\Applications\VideoPlayer.exe\shell\open"):
        cmd = [e for e in reg if e["Subkey"] == key + r"\command"]
        check(len(cmd) == 1 and r'\VideoPlayer.exe" "%1"' in cmd[0].get("ValueData", ""),
              f"Windows: {key.split(chr(92))[2]} opens the file with VideoPlayer.exe \"%1\"")
        check(has(lambda e: e["Subkey"] == key and e.get("ValueName") == "MultiSelectModel"
                  and e.get("ValueData") == "Player"),
              f"Windows: {key.split(chr(92))[2]} opens any number of selected files (MultiSelectModel=Player)")
    check(re.search(r"^ChangesAssociations=yes", iss_text, re.M) is not None,
          "Windows: Explorer is told that the associations changed")


# -------------------------------------------------------------------- macOS --
def check_macos(plist_text, exts):
    filled = re.sub(r"\$\{MACOSX_BUNDLE_[A-Z_]+\}", "x", plist_text)
    try:
        info = plistlib.loads(filled.encode("utf-8"))
    except Exception as e:  # noqa: BLE001
        check(False, "macOS: Info.plist is a valid property list", str(e))
        return
    check(True, "macOS: Info.plist is a valid property list")
    all_docs = info.get("CFBundleDocumentTypes", [])
    check(len(all_docs) > 0, "macOS: Info.plist declares document types")
    check(all(d.get("CFBundleTypeRole") == "Viewer" for d in all_docs), "macOS: the app opens them as a Viewer")

    # Folders: accepted on the Dock icon, never opened by default.
    folder_kinds = {"public.folder", "public.directory", "com.apple.package"}
    folders = [d for d in all_docs if set(d.get("LSItemContentTypes", [])) & folder_kinds]
    check(len(folders) == 1 and folders[0].get("LSItemContentTypes") == ["public.folder", "public.avchd-collection"]
          and not folders[0].get("CFBundleTypeExtensions"),
          "macOS: one document type for plain folders and a disc's or card's alone (a folder dropped on the Dock icon opens)")
    check(all(d.get("LSHandlerRank") == "None" for d in folders),
          'macOS: folders are at rank "None" (never the default app for a folder)')

    docs = [d for d in all_docs if d not in folders]
    check(len(docs) > 0 and all(d.get("LSHandlerRank") == "Alternate" for d in docs),
          'macOS: every media document type is "Alternate" (never the default app by itself)')

    by_ext = {e.lower() for d in docs for e in d.get("CFBundleTypeExtensions", [])}
    content_types = {t for d in docs for t in d.get("LSItemContentTypes", [])}
    families = sorted(content_types & MAC_FAMILIES)
    check(not families, "macOS: no whole family of types is claimed (it would take in .m4p, .aa and .aax)",
          "claimed: " + " ".join(families))
    imported = info.get("UTImportedTypeDeclarations", [])
    declared = {d.get("UTTypeIdentifier", "") for d in imported}
    undeclared = sorted(content_types - declared)
    check(not undeclared, "macOS: each type claimed by name is declared in the file, with its extensions",
          "not declared: " + " ".join(undeclared))
    by_uti = set()
    for decl in imported:
        uti = decl.get("UTTypeIdentifier", "")
        conforms = set(decl.get("UTTypeConformsTo", []))
        check(bool(conforms & {"public.movie", "public.audio", "public.audiovisual-content"}),
              f"macOS: declared type {uti} is video or audio")
        check(uti in content_types, f"macOS: declared type {uti} is listed in the document types")
        by_uti |= {e.lower() for e in decl.get("UTTypeTagSpecification", {}).get("public.filename-extension", [])}
    missing = sorted(exts - by_ext - by_uti)
    check(not missing, "macOS: every type the Open dialog offers is in Finder's Open With",
          "missing: " + " ".join(missing))
    return by_ext | by_uti


def check_linux(exts, globs="/usr/share/mime/globs2"):
    text = open(os.path.join(REPO, "packaging", "linux", "video-player.desktop"), encoding="utf-8").read()
    keys = dict(line.split("=", 1) for line in text.splitlines() if "=" in line)
    check(keys.get("Exec", "").endswith("%F"), "Linux: several files open together (Exec=... %F)", keys.get("Exec", "none"))
    named = [m for m in keys.get("MimeType", "").split(";") if m]
    check(len(named) == len(set(named)), "Linux: no type is named twice")
    odd = [m for m in named if not re.match(r"(video|audio)/|application/(annodex|mxf|ogg|vnd\.apple\.mpegurl|vnd\.ms-asf|"
                                            r"vnd\.rn-realmedia|vnd\.smaf|x-cue|x-shorten)$", m)]
    check(not odd, "Linux: names video, audio and playlist types alone", " ".join(odd))
    if not os.path.exists(globs):
        print("     not checked: the types' own list (shared-mime-info) isn't here")
        return
    of_ext = {}
    for line in open(globs, encoding="utf-8"):
        m = re.match(r"\d+:([^:]+):\*\.([^:*?\[]+)$", line.strip().removesuffix(":cs"))
        if m and m.group(2).lower() in exts:
            of_ext.setdefault(m.group(1), set()).add(m.group(2).lower())
    missing = sorted(f"{t} ({', '.join(sorted(e))})" for t, e in of_ext.items()
                     if t.startswith(("video/", "audio/")) and t not in named)
    check(not missing, f"Linux: names every offered type ({len(named)})", "not named: " + "; ".join(missing))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--work", required=True, help="folder for the generated files")
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    subprocess.run([a.cmake, f"-DVP_SOURCE_DIR={REPO}", f"-DVP_OUT_DIR={os.path.abspath(a.work)}",
                    "-DVP_VERSION=0.0.0", "-P", os.path.join(REPO, "cmake", "FileTypes.cmake")], check=True)
    iss = open(os.path.join(a.work, "VideoPlayer.iss"), encoding="utf-8").read()
    plist = open(os.path.join(a.work, "Info.plist.in"), encoding="utf-8").read()

    offered = app_extensions()
    print(f"     the Open dialog offers {len(offered)} file types: {' '.join(sorted(offered))}")
    fmt = format_test_extensions()
    print(f"     the format test plays {len(fmt)} of them")
    check(fmt <= offered, "every format the format test plays is offered by the Open dialog",
          "not offered: " + " ".join(sorted(fmt - offered)))
    check_windows(iss, offered)
    mac_exts = check_macos(plist, offered) or set()
    check_linux(offered)

    win_exts = {m.lower() for m in re.findall(r'Subkey: "Software\\Classes\\\.([^\\"]+)\\OpenWithProgids"', iss)}
    for label, registered in (("Windows", win_exts), ("macOS", mac_exts)):
        odd = sorted(registered - offered)
        check(not odd, f"{label}: registers no type the Open dialog doesn't offer",
              "not in MediaFiles.cpp: " + " ".join(odd))

    # What played: every offered type, and nothing else, is accounted for.
    unproven = sorted(offered - fmt - PLAYED_ON_BOTH - set(DECODER_BY_NAME))
    check(not unproven, "every offered type has played on both shipped engines (format test, PLAYED_ON_BOTH) "
          "or has its decoder in both (DECODER_BY_NAME)", "no record of playing: " + " ".join(unproven))
    stale = sorted((PLAYED_ON_BOTH | set(DECODER_BY_NAME)) - offered)
    check(not stale, "PLAYED_ON_BOTH and DECODER_BY_NAME name only offered types",
          "not offered: " + " ".join(stale))
    for label, types in (("Open dialog and folders", offered), ("Windows", win_exts), ("macOS", mac_exts),
                         ("PLAYED_ON_BOTH and DECODER_BY_NAME", PLAYED_ON_BOTH | set(DECODER_BY_NAME))):
        bad = sorted(types & set(ENGINES_CANT_PLAY))
        check(not bad, f"{label}: no type the shipped engines can't play is offered",
              "; ".join(f".{e} ({ENGINES_CANT_PLAY[e]})" for e in bad))

    print(f"{'FAILED' if failures else 'OK'}: {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
