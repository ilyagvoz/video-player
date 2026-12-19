#pragma once

#include <QByteArray>
#include <QString>

class QIODevice;

/// Telling a video or song by what is inside it, for files whose names
/// don't say: no extension ("clip", saved from a chat app or a phone
/// backup), one the app doesn't know ("Show.S01E02", "AVSEQ01.DAT"), or a
/// wrong one (a video saved as "clip.txt", a download still named
/// "film.mp4.part"). No widgets, so it is unit-tested headless.
namespace media {

/// How much of a file looksLikeMedia() reads: one read, enough for an
/// MPEG transport stream's first three packets (3 x 192 bytes) and the
/// second frame of a 320 kbit/s MP3.
constexpr int kSniffBytes = 4096;

/// True if `head`, the start of a file, is that of a video or audio file
/// FFmpeg plays: MP4, MOV, M4A and 3GP (but not HEIC or AVIF pictures,
/// which are built the same way), Matroska and WebM, AVI, WAV, AIFF, MPEG
/// program and transport streams, MP3, AAC, FLAC, Ogg, Windows Media, FLV,
/// RealMedia, WavPack, Monkey's Audio, TTA, Musepack, CAF, Sun AU, AMR,
/// DSD, IVF and DV. Not pictures, text, documents, archives or programs,
/// whatever they hold after their first bytes, nor anything whose first
/// 64 bytes are all text (a note that starts "caffeine" or "MAC address"). Looks at no disk.
bool looksLikeMediaHead(const QByteArray &head);

/// True for the brand of an ISO file (its "ftyp" box) that is a picture's:
/// HEIC, HEIF, AVIF, a Canon raw, JPEG 2000. Such a file is built as an
/// MP4 is, so its brand alone tells it from one.
bool isPictureBrand(const QByteArray &brand);

/// How much of a file looksLikeOtherAppsFile() reads: one read, through a
/// ProTracker song's tag (bytes 1080 to 1083).
constexpr int kOtherAppsSniffBytes = 1084;

/// True if `head`, the start of a file, is plainly another program's: text
/// (a spreadsheet saved as DIF, a web page, a program's source, in UTF-8 or
/// UTF-16), a ZIP (a SketchUp material, an Office document), an Office
/// compound file (a Microsoft Project plan) or Java's serialized objects (a
/// .ser a Java program saved). No video or song starts so, of
/// the formats whose type names those programs use too. Text in UTF-8 is
/// text through all of `head`, without a tracker song's tag: a tracker
/// song (.mod) can start with 64 bytes of text, its title and a first
/// instrument's name. False for an empty head: nothing to tell by. Looks
/// at no disk.
bool looksLikeOtherAppsHead(const QByteArray &head);

/// How much of a file is read under a name its media proves by its first
/// bytes (isProvedByItsHead()): through an Ice Tracker song's tag (bytes
/// 1464 to 1467).
constexpr int kProvedNameSniffBytes = 1468;

/// True for a type name that other programs' files share, whose media
/// always starts with marks of its own that the player's engines look
/// for: Imago Orpheus music and id Software's game music (.imf), Ice
/// Tracker and ZeroC or Icestudio sources (.ice), DSIK modules and old
/// Visual C++ macros (.dsm), WSD's DSD and PlantUML diagrams (.wsd), IRCAM
/// sound and Java's signature files (.sf), Bluetooth SBC and Space
/// Engineers' game data (.sbc), Radical's game sound and Rosetta Stone's
/// (.rsd), voice modems' PVF and PC Stitch patterns (.pvf), Lego
/// Mindstorms' sound and Nintendo's game modules (.rso), PlayStation 2
/// sound and Ada's package specs (.ads), eleven trackers' songs and 3D
/// models, CAD parts, terrain models and game data (.med, .psm, .j2b,
/// .dmf, .mt2, .mdl, .ams, .sfx, .stp, .dtm, .plm); dictaphones' ACT and
/// Photoshop's colour tables (.act), raw AAC and Advantage Database's
/// tables (.adt), video recorders' recordings and other programs' records
/// (.rec), Sega FILM and CRI's game archives (.cpk), DSMI's tracker music
/// and 3D printers' models (.amf), Future Composer's and SELinux's file
/// contexts or Fortran's submodules (.fc, .smod); Bluetooth mSBC
/// (.msbc), as captures that keep their radio framing play nothing; and
/// raw G.722 and the 722nd part of a split archive (.722); D-Cinema
/// sound under its other name, which random bytes get too (.daud);
/// ProTracker's modules under another name and FL Studio's plugin states
/// (.fst); NetShow's streaming ASF and IBM Spectrum LSF's job scripts
/// (.lsf); MPEG program streams and PostScript (.ps); Windows Media and
/// Windows Media Photo's pictures (.wmp); Flash Video and Fuxoft's ZX
/// Spectrum AY music (.fxm); RealMedia and R Markdown's notebooks (.rmd);
/// Nullsoft Streaming Audio and NScripter's game archives (.nsa); FLAC
/// and Flash's projects (.fla); Sofdec films and FontForge's fonts (.sfd);
/// Annodex and HotDocs' answer files or IBM i2 Analyst's Notebook's charts
/// (.anx); SigmaTel's Motion Video and NIST Smokeview's or NuSMV's models
/// (.smv); Dreamcast streams and many programs' own files (.str); Sun's
/// audio and µ-law with no header (.ulw); ambisonic WAV and synthesizers'
/// preset banks or renderers' lighting caches (.amb), raw Motion JPEG and
/// plug-in packages (.mjp), Konami's XMD and games' data or disc images
/// (.xmd); DVD-flavoured program streams (.dvd), Silicon Graphics' movies
/// (.mv, .movie), Simbiosis's IMAX films (.imx): short names many programs'
/// files take too; High Voltage's ALP and
/// raw sound with no header (.pcm), Computerized Speech Lab's files and
/// Nintendo Switch's packages (.nsp), Xilam's DERF and GameCube's
/// headerless ADPCM (.adp), Ensoniq PARIS and Personal Ancestral File's
/// family trees (.paf); MPEG and Mach3's CNC macros (.m1s), MPEG, Max
/// Payne's mod packages and a Motorola browser's documents (.mpm), 3GPP and
/// LibreOffice's gallery views (.sdv), MP4 (.lmp4), MPEG-TS, TopSpeed
/// databases and other programs' files (.tps), AIFF and raw CD audio
/// (.cdda), QuickTime audio and a "qtar" archive (.qta), MP3 or Shockwave
/// Audio and ACDSee's, Scrapbook Factory's and a GPS program's files
/// (.swa): names other programs register too.
/// Such a file is media only if its first bytes say so
/// (headProvesMedia()): another program's file under the name may be
/// binary, as id's music is, so no look for text or archives tells it.
/// `suffix` is in lower case, without the dot.
bool isProvedByItsHead(const QString &suffix);

/// True if `head`, the start of a file named `suffix`
/// (isProvedByItsHead()), carries the marks of the media under that name
/// that the engines play: "IM10" at byte 60 (.imf), "IT10" or "MTN" at
/// 1464 (.ice), a DSIK "DSMF" or Dynamic Studio's "DSm" (.dsm), "1bit"
/// (.wsd), one of the seven IRCAM magics FFmpeg reads (.sf), an SBC or mSBC
/// frame's sync (.sbc, .msbc), "RSD2" to "RSD6" (.rsd), "PVF1" (.pvf),
/// 8-bit PCM's tag (.rso: FFmpeg plays no ADPCM one), "SShd" and "SSbd"
/// (.ads), and the marks libopenmpt's loaders check first for the
/// trackers' names ("MMD0" for .med, "DMDL" for .mdl, "STP3" for .stp...),
/// ACT's RIFF header with 0x84 at byte 256 (.act), an ADTS sync or ID3 tag
/// (.adt), Topfield's "TFrc" or MPEG-TS packets (.rec), "FILM" and "FDSC"
/// (.cpk), "AMF", "DMF" or ASYLUM's (.amf), "SMOD" or "FC14" (.fc, .smod),
/// D-Cinema sound's first block header (.302, .daud: with the blocks after
/// it, laterBlocksProveMedia()), for raw G.722, which has no header (.722),
/// bytes that are all codes its encoders write, and no text (with the
/// bytes further in, laterBlocksProveMedia()), an IFF "FORM" of 8SVX, 16SV
/// or MAUD (.iff, .svx), Psion's "ALawSoundFile**" header (.wve),
/// "MThd" (.smf), "MAC " with a version from 3.80 to 3.99 (.mac), and the
/// tracker songs' "CBA" F9 (.cba), "EASYTRAX 1.0" (.etx), "FMTracker"
/// (.fmt), "FTMN" version 3 (.ftm), and ProTracker's or its kin's tag at
/// 1080 after a song length of 1 to 128 at 950 (.fst), ASF's header
/// object's GUID (.lsf, .wmp), and a pack header's start code with MPEG-1's
/// or MPEG-2's marker bits after it (.ps, .sfd, .dvd, .m1s, .mpm; for .m1s
/// and .mpm also MPEG video's sequence header, 00 00 01 B3), and "FLV", a version from 0 to
/// 4 and a data offset past its header (.fxm), ".RMF" or ".RMP" and two
/// zeros, or ".ra" FD (.rmd), "NSVf" or "NSVs" (.nsa), "fLaC" or an
/// ID3v2 tag of version 2 to 4 (.fla), an Ogg page's "OggS", version 0 and
/// flags of 7 or less (.anx), "RIFF" with "WAVE" at byte 8 (.smv), "Sega
/// Stream" at byte 213 (.str), ".snd" (.ulw), a WAV's "RIFF" or "RIFX" and
/// "WAVE" at byte 8, or "RF64" or "BW64" with "WAVE" and "ds64" (.amb), FF D8
/// FF (.mjp), "xmd" with 1 or 2 channels, a rate and a size that aren't
/// 0 (.xmd), "MOVI" and a version below 3 (.mv, .movie), "IMAX", a frame
/// count and rate that aren't 0 and 02 01 (.imx), "ALP ", a header size of
/// 8 or 12 and "ADPCM" (.pcm), "FORMDS16" (.nsp), "DERF" with 1 or 2
/// channels (.adp), "fap " with 1 or " paf" with 0 at byte 8, a zero
/// at 4, a rate and a channel count that aren't 0 (.paf), "ftyp" at byte 4
/// with a brand that isn't a photo's (.sdv, .lmp4), three MPEG-TS packets'
/// sync bytes, 188 or 192 bytes apart (.tps), "FORM" with "AIFF" or
/// "AIFC" at byte 8 (.cdda), "ftyp" at byte 4 with a brand that isn't a
/// photo's (.qta), and an ID3v2 tag, MPEG audio frames from the start, or
/// Director's head 00 00 01 40 00 00 00 03 with MPEG audio frames after
/// it (.swa). True for any head under another
/// name. Looks at no disk.
bool headProvesMedia(const QString &suffix, const QByteArray &head);

/// For a name whose media is told by more than its first bytes, the rest
/// of what tells it, read from `file` (open, any position): D-Cinema
/// sound (.302, .daud) is a chain of blocks, each after its size, and a
/// split archive's part or random bytes under those names have no head
/// that could tell it, so the first few blocks' sizes are read, each past
/// the one before. Raw G.722 (.722) has no header at all, so its codes are
/// read in 31 more stretches too, evenly spread to its end. Flash Video
/// (.fxm) has more than 100 bytes past its data offset, within the 10 MB
/// mpv probes, as FFmpeg's probe wants. True for any other name
/// (headProvesMedia() alone tells those), with no read.
/// `suffix` is in lower case, without the dot. Not on the window's thread.
bool laterBlocksProveMedia(const QString &suffix, QIODevice &file);

/// looksLikeOtherAppsHead() of the first kOtherAppsSniffBytes of the file at
/// `path`: one read. Under a name its media proves by its first bytes
/// (isProvedByItsHead()), the first kProvedNameSniffBytes, and another
/// program's where they don't prove it (headProvesMedia()). False if it can't be read, or is only in the cloud
/// (cloudfiles::isCloudOnly()): such a file is judged by its name. Not on
/// the window's thread (a network drive's round trip).
bool looksLikeOtherAppsFile(const QString &path);

/// What one look inside a file (lookForOtherApps()) found.
enum class OtherAppsLook {
    Unread,         ///< not read: only in the cloud, can't be opened, or empty
    OtherApps,      ///< read, and plainly another program's (looksLikeOtherAppsHead()), or not the media its name proves by its first bytes (headProvesMedia())
    NotOtherApps,   ///< read, and not another program's: media, as far as its name and first bytes tell
};

/// looksLikeOtherAppsFile(), telling a file that was read and found not to
/// be another program's from one that wasn't read at all: only the first
/// is any proof that the files named like it are media. One read, as there.
OtherAppsLook lookForOtherApps(const QString &path);

/// looksLikeMediaHead() of the first kSniffBytes of the file at `path`:
/// one read. False if it can't be read, or is only in the cloud (iCloud
/// Drive, OneDrive: cloudfiles::isCloudOnly()), where a read would download
/// the whole file first. On a network drive that read is a round trip to
/// the server, so never call it on the window's thread.
bool looksLikeMedia(const QString &path);

} // namespace media
