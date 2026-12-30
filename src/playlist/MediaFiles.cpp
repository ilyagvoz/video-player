#include "MediaFiles.h"

#include "MediaSniff.h"
#include "player/CloudFiles.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QStringDecoder>
#include <QSet>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

namespace media {

namespace {

// Extensions of formats libmpv (FFmpeg) plays, lower case: mediaExtensions()
// has video and audio, mediaExtensions(true) video alone.
const QSet<QString> &mediaExtensions(bool videoOnly = false)
{
    // Never destroyed: a folder scan still running on its own thread while
    // the app quits may read it after static objects are gone.
    static const QSet<QString> &video = *new QSet<QString>{
        "3g2", "3gp", "3gp2", "3gpp", "amv", "asf", "avi", "bik", "divx", "drc", "dv",
        "dvr-ms", "evo", "f4v", "flv", "h264", "h265", "hevc", "m1v", "m2t", "m2ts",
        "m2v", "m4v", "mjpeg", "mjpg", "mk3d", "mkv", "mov", "mp2v", "mp4", "mp4v",
        "mpe", "mpeg", "mpg", "mpv", "mts", "mxf", "nsv", "nut", "ogm", "ogv", "qt",
        "rm", "rmvb", "roq", "svi", "ts", "tts", "vob", "vp8", "vp9", "webm", "wmv",
        "wtv", "y4m", "av1", "ivf", "obu",
        // camcorder and recorder files under names of their own: JVC's .TOD
        // (MPEG-TS), DVD recorders' .VRO and .m2p (MPEG-PS), Topfield's .trp
        "tod", "vro", "m2p", "trp",
        // security cameras and dashcams: Dahua DVR exports (.dav), raw H.264
        // and HEVC (.264, .265); HDTV recorders' and capture cards' .tp
        // (MPEG-TS); broadcast servers' GXF
        "dav", "264", "265", "tp", "gxf",
        // 360-degree cameras' own names for their MP4 clips: Insta360's
        // .insv, GoPro MAX's .360 (each lens's picture, or both side by side)
        "insv", "360",
        // more names of the same containers: Ogg with several streams (.ogx),
        // raw DV (.dif), AVI under XviD's and Google Video's names, Smooth
        // Streaming downloads (.ismv), Windows Media (.wm), the old Mac's
        // QuickTime (.moov), Sony cameras' QuickTime (.mqv), Korean phones'
        // 3GP (.k3g, .skm)
        "ogx", "dif", "xvid", "gvi", "ismv", "wm", "moov", "mqv", "k3g", "skm",
        // Motion JPEG 2000 (archives, digital cinema masters); Linux VDR
        // recordings (MPEG-2 PES); Blu-ray 3D's .ssif (MPEG-TS); Autodesk
        // FLIC animation (.fli, .flc: DOS games' and 3D Studio's; .flic:
        // Media Player Classic's name for either)
        "mj2", "vdr", "ssif", "fli", "flc", "flic",
        // amateur astronomers' planetary cameras' SER sequences (.ser),
        // MythTV and NuppelVideo recordings (.nuv), raw H.264 under its
        // codec's own name (.avc)
        "ser", "nuv", "avc",
        // games' film scenes: RAD's Smacker (.smk), Nintendo GameCube and
        // Wii (.thp), Sega Saturn's FILM (.cpk); Topfield's and other video
        // recorders' recordings (.rec: MPEG-TS); raw H.266 / VVC under its
        // names
        "smk", "thp", "cpk", "rec", "266", "vvc", "h266",
        // games' film scenes in CRI's Sofdec2 (.usm); video recorders' and IP
        // cameras' recordings (.lvf); Amiga CDXL films (CDTV, CD32); Panic's
        // Playdate video (.pdv); raw H.261 and H.263 (video calls)
        "usm", "lvf", "cdxl", "pdv", "h261", "h263",
        // TiVo's recordings as copied off the box (.ty; .ty+ in parts);
        // Adobe's filmstrips (.flm: Premiere and After Effects); raw H.264
        // under its draft's name (.h26l)
        "ty", "ty+", "flm", "h26l",
        // cheap MP4 players' films (.mtv: raw pictures and MP3);
        // TechnoTrend's DVB cards' TV recordings (.pva: MPEG-2 and MPEG audio)
        "mtv", "pva",
        // Vision Research's Phantom high-speed cameras' films (.cine: raw
        // pictures, colour or grey)
        "cine",
        // RealVideo under the names freedesktop.org's MIME database gives it
        // (.rv, .rvx), 3GPP2 and Motion JPEG 2000 under theirs (.3gpp2,
        // .mjp2), VivoActive's web films (.viv, .vivo: H.263 and G.723.1)
        "rv", "rvx", "3gpp2", "mjp2", "viv", "vivo",
        // AVI, MP4 and ASF under the names freedesktop.org's MIME database
        // and Debian's /etc/mime.types give them (.avf, .mpg4, .lsf:
        // NetShow's streaming ASF), raw MPEG-2 video under Windows Media
        // Player's name for it (.mpv2), Annodex's films (.axv: Ogg with a
        // Skeleton stream)
        "avf", "mpg4", "lsf", "mpv2", "axv",
        // MPEG program streams, MP4, ASF, AVI and FLV under the names other
        // players give them: VLC (.mpeg1, .mpeg2, .mpeg4, .ps), Media Player
        // Classic (.mpv4, .hdmov, .wmp), SMPlayer (.vfw: Video for
        // Windows), and freedesktop.org's MIME database (.fxm: JavaFX's
        // name for FLV)
        "mpeg1", "mpeg2", "mpeg4", "ps", "mpv4", "hdmov", "wmp", "vfw", "fxm",
        // RealMedia, AVI, MP4, MPEG-TS, raw H.263 and Sega's Sofdec films
        // under the names other players give them: mpv's own list of the
        // types it opens on a Mac (.rmd: RealMedia; .hdv: HDV camcorders'
        // MPEG-2 transport streams; .263: raw H.263), DivX's players (.div:
        // DivX in AVI), RealPlayer and Nokia's video tools (.m4e: MP4),
        // MPC-BE (.sfd: Sofdec, MPEG-1 with CRI's ADX sound, games' film
        // scenes)
        "rmd", "div", "m4e", "hdv", "263", "sfd",
        // HD DVD's program streams and WebM under the names MKVToolNix's
        // mkvmerge takes them by (.evob, .webmv), Annodex's own
        // files (.anx: Ogg with a Skeleton and a CMML text stream, as
        // freedesktop.org's MIME database names them); and a format of its
        // own: SigmaTel's Motion Video (.smv: cheap MP3 and video players'
        // films, JPEG pictures after a WAV of IMA ADPCM). .anx and .smv are
        // other programs' names too (sharedExtensions()).
        "evob", "webmv", "anx", "smv",
        // Motion JPEG, MPEG program streams and MPEG-1 under the names other
        // players and lists give them: MPlayerX (.mjp: raw Motion JPEG;
        // .mpg2), Apple's macOS (.m75: its public.mpeg type); and the Bitmap
        // Brothers' JV films (.jv), their games' cut scenes, which both
        // engines read. .mjp is other programs' name too (sharedExtensions())
        "mjp", "mpg2", "m75", "jv",
        // Films of formats of their own, through readers both engines carry:
        // DVD-flavoured MPEG-2 program streams (.dvd, as FFmpeg's own muxer
        // names them), Silicon Graphics' movies (.mv, .movie), Simbiosis
        // Interactive's IMAX game films (.imx) and Youku's downloads (.kux: an FLV after its own
        // header). .dvd, .mv, .movie and .imx are other programs' names too
        // (sharedExtensions())
        "dvd", "mv", "movie", "imx", "kux",
        // CD+Graphics (.cdg): karaoke discs' pictures, as rippers save them
        // beside the song, MP3+G, played with that song as their sound
        // (isKaraokePictures())
        "cdg",
        // MPEG-1 system streams, 3GPP, MP4 and MPEG-TS under the names other
        // players and systems give them: QuickTime Player's and Windows
        // Media Player's (.m1s, .mpm: MPEG), Android's (.mpv1, .mp1v: MPEG-1),
        // Apple's (.sdv: its public.3gpp type), GOM Player's and PotPlayer's
        // (.lmp4: MP4), K-Lite's and Media Player Classic's (.tps: MPEG-TS).
        // .m1s, .mpm, .sdv, .lmp4 and .tps are other programs' names too
        // (sharedExtensions())
        "m1s", "mpm", "mpv1", "mp1v", "sdv", "lmp4", "tps",
    };
    static const QSet<QString> &audio = *new QSet<QString>{
        "aac", "ac3", "adts", "aif", "aifc", "aiff", "alac", "amr", "ape", "au", "caf",
        "dff", "dsf", "dts", "dtshd", "eac3", "flac", "m4a", "m4b", "m4r", "mka",
        "iamf", "mlp", "mp1", "mp2", "mp3", "mpa", "mpc", "oga", "ogg", "opus", "ra", "shn",
        "snd", "spx", "tak", "thd", "tta", "voc", "w64", "wav", "weba", "wma", "wv",
        "xm", "it", "s3m", "mod",
        // Samsung's voice recorder (.3ga), GSM voice memos, Musepack's old names
        "3ga", "gsm", "mpp", "mp+",
        // Android's wideband voice recordings (AMR-WB), Broadcast Wave from
        // field recorders, game music: CRI ADX and Nintendo's AST
        "awb", "bwf", "adx", "ast",
        // Dolby Digital Plus as a raw stream under its usual name (Dolby's
        // demo files, streaming downloads); .eac3 above is the same
        "ec3",
        // MIDI music: notes the app plays with its own synthesizer (player/MidiStream.h)
        "mid", "midi", "kar", "rmi", "smf",
        // MPEG audio under older names (.m1a, .m2a) and its web type's
        // (.mpga); WAV as .wave, and RF64, WAV past 4 GB (broadcast, field
        // recorders); AAC in LATM/LOAS (TV sound, as tools save it); Dolby
        // Digital's old name (.a52); Flash's MP4 sound and audiobooks (.f4a,
        // .f4b); Smooth Streaming sound (.isma)
        "m1a", "m2a", "mpga", "wave", "rf64", "latm", "loas", "a52", "f4a", "f4b", "isma",
        // more tracker music: OpenMPT's own (.mptm), Scream Tracker 2,
        // Composer 669, MultiTracker (libopenmpt reads them all)
        "mptm", "stm", "669", "mtm",
        // and older and rarer trackers': NoiseTracker, Mod's Grave, the
        // 15-sample Soundtrackers, Unreal Tournament's music packages,
        // Oktalyzer, UltraTracker, Farandole Composer, PolyTracker
        "nst", "wow", "stk", "m15", "umx", "okt", "ult", "far", "ptm",
        // phones' ringtones (Yamaha SMAF), SoX's own format, IRCAM sound
        // files (computer music), wideband phone calls (G.722), speech
        // corpora (NIST SPHERE), Atari and Mac samplers (AVR), Sony's
        // OpenMG files (.oma, .aa3)
        "mmf", "sox", "ircam", "g722", "sph", "avr", "oma", "aa3",
        // game music and sound: Nintendo's streams (Wii's .brstm, Wii U's
        // and Switch's .bfstm, 3DS's .bcstm), PlayStation's ADPCM (.vag,
        // .ss2) and PS3's .msf, Xbox's xWMA (.xwm, .xwma), Westwood's .aud
        // (Command & Conquer); Olympus and Philips dictation recorders
        // (.dss); MIDI samplers' Sample Dump Standard (.sds); OpenMG's
        // other name (.omg); Amiga and DOS trackers: Digi Booster (.digi),
        // DigiBooster Pro (.dbm), General Digital Music (.gdm)
        "brstm", "bfstm", "bcstm", "vag", "ss2", "msf", "xwm", "xwma", "aud", "dss", "sds",
        "omg", "digi", "dbm", "gdm",
        // more Amiga and DOS trackers: ProTracker 3.6 (.pt36), SoundTracker
        // 2.6 (.st26), Ice Tracker (.ice), DSIK's RIFF modules (.dsm), Imago
        // Orpheus (.imf); Japanese hi-res shops' DSD (.wsd); Minecraft's
        // ComputerCraft speakers (.dfpwm); Lego Mindstorms NXT (.rso);
        // Bluetooth sound as captured (.sbc, .msbc); raw G.722 (.722), IRCAM
        // and NIST SPHERE under other names (.sf, .nist); voice modems'
        // Portable Voice Format (.pvf); Radical Entertainment's game sound
        // (.rsd); Quite OK Audio (.qoa)
        "pt36", "st26", "ice", "dsm", "imf", "wsd", "dfpwm", "rso", "sbc", "msbc", "722", "sf",
        "nist", "pvf", "rsd", "qoa",
        // PlayStation 2 game music and sound under its most common name
        // (.ads: the same SShd/SSbd stream as .ss2); PSP and PS3 games'
        // ATRAC3 in a WAV (.at3); DTS-HD Master Audio as tools save it
        // (.dtsma: the same file as .dtshd)
        "ads", "at3", "dtsma",
        // more Amiga and DOS trackers: OctaMED (.med), Epic MegaGames MASI
        // (.psm), Jazz Jackrabbit 2's music (.j2b), X-Tracker (.dmf),
        // MadTracker 2 (.mt2), Digitrakker (.mdl), Extreme's Tracker and
        // Velvet Studio (.ams), SoundFX (.sfx), SoundTracker Pro II (.stp),
        // Digital Tracker (.dtm), Disorder Tracker 2 (.plm)
        "med", "psm", "j2b", "dmf", "mt2", "mdl", "ams", "sfx", "stp", "dtm", "plm",
        // cheap dictaphones' and MP3 players' voice recordings (.act: G.729);
        // raw AAC under the name Windows gives it (.adt); more trackers: Real
        // Tracker 2 (.rtm), DSMI's AMF (.amf: DOS games), Future Composer
        // (.fc, .fc13, .fc14, .smod: Amiga), Symphonie (.symmod: Amiga)
        "act", "adt", "rtm", "amf", "fc", "fc13", "fc14", "smod", "symmod",
        // game music and sound: Konami's PS2 .svag, Sony's .vpk (PS2) and
        // .xvag (PS3, Vita), Square's PS2 .svs, rippers' generic header
        // (.genh), Eurocom's .musx, Capcom's .mca (3DS, Switch); raw G.729
        // (VoIP call recorders); raw aptX and aptX HD (Bluetooth sound as
        // captured)
        "svag", "vpk", "xvag", "svs", "genh", "musx", "mca", "g729", "aptx", "aptxhd",
        // game sound: High Voltage Software's ALP (.tun), Marble's WADY
        // (.way: Japanese visual novels); D-Cinema sound (SMPTE 302M: .302,
        // .daud); samplers' Sample Dump eXchange (.sdx); SoundFX 2.0 (.sfx2:
        // Amiga), Scream Tracker Music Interface Kit (.stx: DOS), UNIC
        // Tracker (.unic: Amiga), Game Music Creator (.gmc: Amiga)
        "tun", "way", "302", "daud", "sdx", "sfx2", "stx", "unic", "gmc",
        // Amiga sound: IFF 8SVX under its three names (.8svx, .svx, .iff:
        // samplers', trackers' and games' sounds) and 16-bit IFF (.16sv);
        // Broadcast Wave 64 (.bw64: ITU's RF64 for Dolby Atmos and other
        // ADM masters); Psion organisers' voice notes (.wve)
        "8svx", "svx", "iff", "16sv", "bw64", "wve",
        // Monkey's Audio under its first versions' name (.mac); more
        // trackers: TCB Tracker (.tcb: Atari ST), EasyTrax (.etx: DOS),
        // Chuck Biscuits and Black Artist's (.cba: Atari Falcon), CDFM
        // Composer 670 (.c67: DOS, OPL and samples), FM Tracker (.fmt: DOS,
        // OPL), PumaTracker (.puma: Amiga), Face The Music (.ftm: Amiga),
        // Graoumf Tracker (.gtk: Atari Falcon)
        "mac", "tcb", "etx", "cba", "c67", "fmt", "puma", "ftm", "gtk",
        // RealAudio and AIFF-C under the names freedesktop.org's MIME
        // database gives them (.rax, .aiffc); more trackers: MultiMedia
        // Sound (.mms: Amiga, SoundFX 2.0's later name), ProTracker's
        // modules under libopenmpt's other name for them (.fst), Digital
        // Symphony (.dsym: Acorn Archimedes)
        "rax", "aiffc", "mms", "fst", "dsym",
        // WavPack and MP3 under the names freedesktop.org's MIME database
        // and Debian's /etc/mime.types give them (.wvp, .mpega), Annodex's
        // sound (.axa: Ogg with a Skeleton stream), Ensoniq PARIS's sound
        // files (.fap), SBaGen's binaural-beat sequences (.sbg: text that
        // FFmpeg's synthesizer plays), OggMod's modules (.oxm: XM, its
        // samples in Ogg Vorbis)
        "wvp", "mpega", "axa", "fap", "sbg", "oxm",
        // MPEG audio and MP4 sound under the names the Apache web server's
        // mime.types gives them (.mp2a, .m3a, .mp4a)
        "mp2a", "m3a", "mp4a",
        // RealAudio, NSV, FLAC, AAC and DTS under the names other players
        // give them: RealJukebox's unlocked songs (.rmj: RealMedia, in
        // mpv's and freedesktop.org's lists), Winamp's Nullsoft Streaming
        // Audio (.nsa: NSV with no picture), Nero's and some rippers' FLAC
        // (.fla), VLC's name for AAC+ streams (.aacp: ADTS), and Windows
        // Media Player's for a DTS CD's tracks as WAV (.dtswav: DTS in a
        // WAV's 16-bit samples)
        "rmj", "nsa", "fla", "aacp", "dtswav",
        // Dolby Digital Plus, Dolby TrueHD, DTS-HD and WebM sound under the
        // names MKVToolNix's mkvmerge takes them by (.eb3; .truehd,
        // .true-hd; .dts-hd; .webma)
        "eb3", "truehd", "true-hd", "dts-hd", "webma",
        // MP3, Sun audio and S/PDIF streams under the names other players and
        // lists give them: IINA (.mpg3), Apple's macOS (.ulw: its
        // public.ulaw-audio type), FFmpeg (.spdif: IEC 61937, its muxer's
        // name), VLC (.amb: ambisonic B-format WAV); and two game sound
        // formats both engines read: Sega's Dreamcast streams (.str: Yamaha
        // AICA ADPCM) and Konami's XMD. .ulw, .amb, .str and .xmd are other
        // programs' names too (sharedExtensions())
        "mpg3", "ulw", "spdif", "amb", "str", "xmd",
        // Sound formats of their own, through readers both engines carry:
        // Konami's MTAF (.mtaf), High Voltage Software's ALP (.pcm),
        // Computerized Speech Lab's speech files (.nsp), Xilam's DERF (.adp)
        // and Ensoniq PARIS under its other name (.paf, as .fap). .pcm,
        // .nsp, .adp and .paf are other programs' names too
        // (sharedExtensions())
        "mtaf", "pcm", "nsp", "adp", "paf",
        // Apple's QuickTime audio (.qta: Voice Memos on iPhone and Mac since
        // iOS 26; a QuickTime file whose stereo AAC track plays, beside
        // a spatial APAC track that neither engine decodes), and AIFF and MP3
        // under the names QuickTime Player and iTunes give them (.cdda: an
        // audio CD's tracks; .swa: Shockwave Audio). All three are other
        // programs' names too (sharedExtensions())
        "qta", "cdda", "swa",
    };
    static const QSet<QString> &all = *new QSet<QString>(video + audio);
    return videoOnly ? video : all;
}

// Extensions that are certainly not something to play, lower case.
const QSet<QString> &nonMediaExtensions()
{
    // Never destroyed: a folder scan still running on its own thread while
    // the app quits may read it after static objects are gone.
    static const QSet<QString> &set = *new QSet<QString>{
        // pictures
        "jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff", "webp", "heic", "heif",
        "svg", "ico", "icns", "psd", "raw", "cr2", "nef", "dng", "avif", "jxl",
        // subtitles and chapters
        "srt", "ass", "ssa", "sub", "idx", "vtt", "sup", "smi", "sbv", "lrc",
        // text and documents
        "txt", "nfo", "md", "rtf", "pdf", "doc", "docx", "odt", "xls", "xlsx", "ods",
        "ppt", "pptx", "odp", "csv", "json", "xml", "html", "htm", "log", "ini",
        "cfg", "conf", "yaml", "yml", "sfv", "md5", "sha1", "sha256", "par2",
        // archives and disk images of other apps
        "zip", "rar", "7z", "tar", "gz", "tgz", "bz2", "xz", "zst", "dmg", "pkg",
        // programs and links
        "exe", "dll", "so", "dylib", "app", "msi", "bat", "cmd", "sh", "ps1",
        "lnk", "url", "webloc", "desktop", "jar", "apk",
        // other apps' bookkeeping and downloads in progress
        "db", "ds_store", "localized", "torrent", "part", "crdownload", "partial",
        "opdownload", "!qb", "!ut", "tmp", "bak", "thm", "xmp",
        // a camera's or drone's small copy of each clip (GoPro, DJI): an MP4
        // beside the clip itself, which would play twice
        "lrv", "lrf",
        // cameras' raw photos, and photo apps' edit and sidecar files
        "cr3", "crw", "nrw", "arw", "srf", "sr2", "raf", "orf", "rw2", "rwl", "pef",
        "srw", "x3f", "3fr", "erf", "kdc", "mef", "mos", "mrw", "iiq", "gpr", "aae",
        "dop", "pp3", "jfif", "jpe",
        // Matroska subtitles alone (".mks"): nothing to play
        "mks",
        // a WavPack correction file: read with the .wv beside it, never alone
        "wvc",
    };
    return set;
}

QString lowerSuffix(const QString &fileName);
QString baseName(const QString &path);

// Type names of media that other programs give files of their own too, and
// that a folder of videos or songs may hold beside them: raw DV (.dif) and
// a spreadsheet in Data Interchange Format; Scream Tracker 2 music (.stm)
// and a web page with server-side includes; Korean phones' 3GP (.skm) and a
// SketchUp material; MPEG transport streams (.ts) and TypeScript sources or
// Qt translations; camcorders' AVCHD clips (.mts) and TypeScript's ES
// module sources; tracker music and camcorders' MPEG-2 (.mod) and Go's
// "go.mod"; Musepack (.mpp) and a Microsoft Project plan; PS3 game sound
// (.msf) and Thunderbird's mail folder summaries (Mork text, beside each
// mail folder); astronomy cameras' SER video (.ser) and Java's serialized
// objects. And the names whose media proves itself by its first bytes
// (media::isProvedByItsHead()): .imf (id Software's game music), .ice
// (ZeroC's and Icestudio's sources), .dsm (Visual C++ 6's macros), .wsd
// (PlantUML's diagrams), .sf (Java's signature files), .sbc (Space
// Engineers' game data), .rsd (Rosetta Stone's), .pvf (PC Stitch's
// patterns), .rso (Nintendo's game modules), .ads (Ada's package specs),
// the trackers' .med, .psm, .j2b, .dmf, .mt2, .mdl, .ams, .sfx, .stp,
// .dtm and .plm (3D models, CAD parts, terrain models, game data and
// other trackers' songs the engines don't read), .msbc (a capture
// with its radio framing), .act (Photoshop's colour tables), .adt
// (Advantage Database tables), .rec (countless programs' recordings and
// records), .cpk (CRI's game archives), .amf (3D printers' Additive
// Manufacturing Format), .fc (SELinux's file contexts, among others),
// .smod (Fortran's submodules), .vpk (Valve's game archives), .mca
// (Minecraft's region files), .svs (Aperio's microscope slide scans),
// .musx (Finale's scores), .pdv (other programs' video projects), .stx
// (other programs' templates and forms), .way (GPS programs' waypoint
// lists), .sdx (other programs' indexes and documents), .302 and .722 (the
// 302nd and 722nd parts of a split archive, which have no head of their
// own), .daud (D-Cinema sound's other name: FFmpeg plays any file under it,
// random bytes as loud noise), .iff and .svx (Amiga's and Maya's pictures
// and other IFF forms, voxel models), .wve (Wondershare's video editing
// projects), .smf (StarMath's formulas), .mac (MacPaint's pictures), .cba
// (comic books packed with ACE), .etx (Setext's text), .fmt (other
// programs' format and report files), .ftm (FamiTracker's songs, which
// neither engine reads, and Family Tree Maker's trees), .fst (FL Studio's
// plugin states), .lsf (IBM Spectrum LSF's job scripts, among others), .ps
// (PostScript's pages and Encapsulated PostScript's pictures), .wmp
// (Windows Media Photo's pictures, now JPEG XR), .fxm (Fuxoft's ZX
// Spectrum AY music, which neither engine reads), .rmd (R Markdown's
// notebooks), .nsa (NScripter's and ONScripter's game archives), .fla
// (Adobe Flash's and Animate's projects), .sfd (FontForge's fonts), .anx
// (HotDocs' answer files, IBM i2 Analyst's Notebook's charts), .smv
// (NIST Smokeview's fire simulations, NuSMV's models), .str (a name many
// programs give files of their own, and PlayStation's films, which no
// sample here proves) and .ulw (µ-law sound with no header, from which no
// rate can be read), .amb (synthesizers' preset banks, renderers' lighting
// caches), .mjp (plug-in packages, XML or INI text), .xmd (games' data
// files, disc images), .nsp (Nintendo Switch's game packages), .pcm (raw
// sound with no header, from which no rate can be read), .adp (GameCube's
// headerless ADPCM streams), .paf (Personal Ancestral File's family
// trees), .dvd, .mv, .movie and .imx (short names many programs' files
// take too), .m1s (Mach3's and Mach4's CNC macros, text), .mpm (Max
// Payne's mod packages, a Motorola browser's documents), .sdv
// (LibreOffice's gallery views), .tps (Clarion's TopSpeed databases,
// Topcon receivers' logs, TexturePacker's projects, Tinn-R's scripts),
// .lmp4 and .cdda (a driver installer, DriverPack, and a disc tool,
// UltraISO, register these names too: the disc tool's .cdda may be raw CD
// audio with no header), .qta (a "qtar" archive's name) and .swa (ACDSee's
// and Scrapbook Factory's names, and a GPS guidance program's): there a
// file is media only
// where its first bytes say so. A folder's or neighbour's file under such a name is
// looked inside (SharedNameLooks).
const QSet<QString> &sharedExtensions()
{
    static const QSet<QString> &set = *new QSet<QString>{"dif", "stm", "skm", "ts",  "mts", "mod", "mpp", "msf", "ser", "imf",
                                                         "ice", "dsm", "wsd", "sf",  "sbc", "msbc", "rsd", "pvf", "rso",
                                                         "ads", "med", "psm", "j2b", "dmf", "mt2", "mdl", "ams", "sfx", "stp",
                                                         "dtm", "plm", "act", "adt", "rec", "cpk", "amf", "fc", "smod",
                                                         "vpk", "mca", "svs", "musx", "pdv", "stx", "way",
                                                         "sdx", "302", "daud", "722", "iff", "svx", "wve", "smf",
                                                         "mac", "cba", "etx", "fmt", "ftm", "fst", "lsf",
                                                         "ps", "wmp", "fxm", "rmd", "nsa", "fla", "sfd",
                                                         "anx", "smv", "str", "ulw", "amb", "mjp", "xmd",
                                                         "dvd", "mv", "movie", "imx", "pcm", "nsp", "adp",
                                                         "paf", "m1s", "mpm", "sdv", "lmp4", "tps", "cdda", "qta",
                                                         "swa"};   // never destroyed, as above
    return set;
}

// The size from which a file under a shared name is taken at its name
// unread: the other programs' files are small (a spreadsheet, a page, a
// plan, a program's source), and a TV recording's .ts or a camcorder's
// .mts or .mod, hundreds of them on a network drive, then costs no round
// trip each: an AVCHD camcorder writes a minute of video in over 60 MB.
constexpr qint64 kOtherAppsFileMaxBytes = 16 * 1024 * 1024;

// A shared name looked inside at any size: Thunderbird's summary of a big
// mail folder (.msf) passes kOtherAppsFileMaxBytes, as it keeps a line or
// more for each mail, and the media under that name, a game's sound, comes
// a few files to a folder, not hundreds of recordings: a read each costs
// little. So too Valve's game archives (.vpk: a game's numbered parts are
// up to 200 MB each, with no head of their own), Minecraft's region files
// (.mca, past 16 MB in a big world) and Aperio's slide scans (.svs: a
// microscope slide is hundreds of megabytes), Finale's scores (.musx: a
// ZIP that can hold its sounds), other programs' video projects (.pdv),
// indexes (.sdx: a map's spatial index passes 16 MB) and split archives'
// parts (.302, .722: a part is often hundreds of megabytes; .daud, read as
// .302 is), IFF pictures (.iff: a Maya render in floating point passes
// 16 MB), comic books (.cba: a book of scans is tens of megabytes) and
// Family Tree Maker's trees (.ftm: a SQLite database, past 16 MB with a
// family's photos in it; one of 91 MB is reported), FL Studio's plugin
// states (.fst: a sampler's state can hold its sounds), PostScript (.ps: a
// print job of pictures passes 16 MB) and Windows Media Photo's pictures
// (.wmp: a camera's HDR photo can), visual novels' game archives (.nsa:
// a game's pictures and voices, hundreds of megabytes), Flash projects
// (.fla: with their pictures and sounds), Analyst's Notebook's charts
// (.anx: an investigation's chart of thousands of people and links),
// Smokeview's simulations (.smv: a case of many meshes and obstructions),
// µ-law sound with no header (.ulw: half an hour at 8 kHz passes 16 MB)
// and Dreamcast streams and the many other programs' files named .str (a
// game's whole soundtrack, a PlayStation film), ambisonic recordings and
// renderers' lighting caches (.amb: four channels of a field recording
// pass 16 MB in a minute), raw Motion JPEG (.mjp: a camera's minute is
// tens of megabytes), Konami's sound and games' data and disc images
// (.xmd), Nintendo Switch's game packages (.nsp: gigabytes), raw sound
// with no header (.pcm, .adp: an album's worth passes 16 MB), family trees
// with their photos (.paf) and the short names many programs' files take
// (.dvd, .mv, .movie, .imx), whose films are tens of megabytes too, Max
// Payne's mod packages (.mpm: tens of megabytes), TopSpeed databases and
// receivers' logs (.tps: a business's database reaches gigabytes), audio
// CDs' tracks (.cdda: a disc tool's copy of one may be raw CD audio with
// no header, which passes 16 MB in two minutes and no engine here can
// read), and .m1s, .sdv and .lmp4 with them (CNC macros are small, but a
// gallery view can pass 16 MB with its pictures, and what the driver
// installer keeps isn't known), and .qta and .swa (what the archiver,
// ACDSee, Scrapbook Factory and the GPS program keep there, and how big,
// isn't known): game sound, Playdate video,
// samplers' dumps, D-Cinema reels, G.722 calls, Amiga sounds, tracker
// songs, cheap players' films, and films and songs saved under other
// players' names come a few files to a folder too. Not R Markdown's notebooks (.rmd) or FontForge's
// fonts (.sfd), which are text and small.
bool lookedInsideAtAnySize(const QString &suffix)
{
    return suffix == QLatin1String("msf") || suffix == QLatin1String("vpk") || suffix == QLatin1String("mca")
           || suffix == QLatin1String("svs") || suffix == QLatin1String("musx") || suffix == QLatin1String("pdv")
           || suffix == QLatin1String("sdx") || suffix == QLatin1String("302") || suffix == QLatin1String("daud")
           || suffix == QLatin1String("722") || suffix == QLatin1String("iff")
           || suffix == QLatin1String("cba") || suffix == QLatin1String("ftm") || suffix == QLatin1String("fst")
           || suffix == QLatin1String("ps") || suffix == QLatin1String("wmp") || suffix == QLatin1String("nsa")
           || suffix == QLatin1String("fla") || suffix == QLatin1String("anx") || suffix == QLatin1String("smv")
           || suffix == QLatin1String("ulw") || suffix == QLatin1String("str") || suffix == QLatin1String("amb")
           || suffix == QLatin1String("mjp") || suffix == QLatin1String("xmd") || suffix == QLatin1String("dvd")
           || suffix == QLatin1String("mv") || suffix == QLatin1String("movie") || suffix == QLatin1String("imx")
           || suffix == QLatin1String("pcm") || suffix == QLatin1String("nsp") || suffix == QLatin1String("adp")
           || suffix == QLatin1String("paf") || suffix == QLatin1String("cdda")
           || suffix == QLatin1String("m1s") || suffix == QLatin1String("mpm") || suffix == QLatin1String("sdv")
           || suffix == QLatin1String("lmp4") || suffix == QLatin1String("tps") || suffix == QLatin1String("qta")
           || suffix == QLatin1String("swa");
}

// A file named as media under a shared name (sharedExtensions()) that
// may be another program's, so is worth a look inside: one under
// kOtherAppsFileMaxBytes (a .msf of any size), and not empty (nothing to
// tell by).
bool mayBeOtherAppsFile(const QFileInfo &info)
{
    const QString suffix = lowerSuffix(info.fileName());
    if (!sharedExtensions().contains(suffix))
        return false;
    const qint64 size = info.size();
    return size > 0 && (size < kOtherAppsFileMaxBytes || lookedInsideAtAnySize(suffix));
}

// The one file opened, if named as media under a shared name
// (sharedExtensions()): OtherApps where its first bytes are plainly another
// program's (looksLikeOtherAppsHead()), a .dif spreadsheet, an .stm web
// page; NotOtherApps where they were read and aren't. One read of 1084
// bytes, only for such names under kOtherAppsFileMaxBytes (a .msf of any
// size); Unread for any
// other file, an empty one or one only in the cloud, kept as before. A
// folder's, or an opened video's neighbours, are looked at through
// SharedNameLooks, which bounds the reads.
OtherAppsLook lookAtOpenedFile(const QFileInfo &info)
{
    return mayBeOtherAppsFile(info) ? lookForOtherApps(info.absoluteFilePath()) : OtherAppsLook::Unread;
}

// Playlists that name the files to play: opened or dropped, the files they
// name take their place in the list (readPlaylist()). mpv could read them
// itself, but it would then play the files in a list of its own, behind the
// app's back: the app's list would show the playlist as one item, Next and
// Previous would skip all of them, and the end of its first file would read
// as the end of the item. A folder scan doesn't read them: the files they
// name are found there anyway.
const QSet<QString> &playlistExtensions()
{
    static const QSet<QString> &set = *new QSet<QString>{"m3u", "m3u8", "pls"};   // never destroyed, as above
    return set;
}

bool isPlaylistFile(const QString &fileName)
{
    return playlistExtensions().contains(lowerSuffix(fileName));
}

// A list of the tracks of one file (a CD image's .cue sheet): mpv plays the
// file it names, with its tracks as chapters. Opened by itself it plays; a
// folder scan doesn't read it (the file it names is found there anyway).
bool isCueSheet(const QString &fileName)
{
    return lowerSuffix(fileName) == QLatin1String("cue");
}

// A file in a folder whose name plainly doesn't say what it is: no
// extension ("clip", saved from a chat app or a phone backup), a text
// file's (a video saved as "clip.txt"), a Video CD's ".DAT", or a name
// whose last dot starts no extension at all: an episode's "Show.S01E02",
// a number ("Episode.1"), or words ("Mr. Robot S01"). These are looked inside (looksLikeMedia()).
// Any other extension the app doesn't know is taken at its word, as a
// folder holds many of them as a matter of course: a camera's raw photos
// (".CR3", ".ARW") and edit files (".AAE"), a tool's backups
// ("film.mp4_original", "film.mp4~"). Reading them would cost a look each
// on a network drive and could list a backup beside its film. Not dot
// files, nor playlists and CUE sheets, which a folder scan doesn't read.
bool mayBeMediaInside(const QString &fileName)
{
    if (baseName(fileName).startsWith(QLatin1Char('.')) || hasMediaExtension(fileName))
        return false;
    const QString suffix = lowerSuffix(fileName);
    if (suffix.isEmpty() || suffix == QLatin1String("txt") || suffix == QLatin1String("dat"))
        return true;
    if (nonMediaExtensions().contains(suffix) || isPlaylistFile(fileName) || isCueSheet(fileName))
        return false;
    if (suffix.contains(QLatin1Char(' ')))
        return true;
    // "s01e02": s, 1-2 digits, e, 1-3 digits
    const auto digits = [&](qsizetype from, qsizetype most) {
        qsizetype n = 0;
        while (from + n < suffix.size() && suffix.at(from + n).isDigit())
            ++n;
        return n >= 1 && n <= most ? n : -1;
    };
    // "Episode.1", "Part.12": a number, as names have (not ".001", the
    // first piece of a split archive)
    if (digits(0, 2) == suffix.size())
        return true;
    if (!suffix.startsWith(QLatin1Char('s')))
        return false;
    const qsizetype season = digits(1, 2);
    if (season < 0 || 1 + season >= suffix.size() || suffix.at(1 + season) != QLatin1Char('e'))
        return false;
    const qsizetype episode = digits(2 + season, 3);
    return episode > 0 && 2 + season + episode == suffix.size();
}

// A file opened or dropped by name that its name says is no video or song
// (isKnownNonMedia()), but whose first bytes are a video's or a song's: a
// video saved as "clip.txt", a download still named "film.mp4.part" (it
// plays as far as it has come). Only names that may hide one
// (mayBeMediaInside()) and downloads in progress are looked inside: a
// camera's small copy (.lrv), a DVD's subtitles (.sub, built as a film
// is) or a WavPack correction file is what its name says, even dropped
// with the rest. Dot files are what they say (".DS_Store", "._clip.mp4"
// shadows). One read, on the reading thread.
bool mayHideMedia(const QString &name)
{
    const QString suffix = lowerSuffix(name);
    const bool downloading = suffix == QLatin1String("part") || suffix == QLatin1String("crdownload")
                             || suffix == QLatin1String("partial") || suffix == QLatin1String("!qb")
                             || suffix == QLatin1String("!ut") || suffix == QLatin1String("opdownload");
    return !name.startsWith(QLatin1Char('.')) && (mayBeMediaInside(name) || downloading);
}

bool isMediaNamedOtherwise(const QFileInfo &info)
{
    return mayHideMedia(info.fileName()) && looksLikeMedia(info.absoluteFilePath());
}

QString lowerSuffix(const QString &fileName)
{
    const qsizetype slash = std::max(fileName.lastIndexOf(QLatin1Char('/')),
                                     fileName.lastIndexOf(QLatin1Char('\\')));
    const QString name = fileName.mid(slash + 1);
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0)   // no extension, or a dot file like ".mp4"
        return QString();
    return name.mid(dot + 1).toLower();
}

QString baseName(const QString &path)
{
    const qsizetype slash = std::max(path.lastIndexOf(QLatin1Char('/')),
                                     path.lastIndexOf(QLatin1Char('\\')));
    return path.mid(slash + 1);
}

/// A name without its type name ("Track 01" of "Track 01.mp3"), in one
/// Unicode form and case folded: the key a karaoke track's two files are
/// paired by (karaokeSongAmong()). Empty for a name with no type name.
QString karaokeStem(const QString &fileName)
{
    const QString name = baseName(fileName);
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0)
        return {};
    return name.left(dot).normalized(QString::NormalizationForm_C).toCaseFolded();
}

/// Where `fileName`'s type name comes in karaokeSongExtensions(); -1 if it
/// is no song's.
int karaokeSongRank(const QString &fileName)
{
    return int(karaokeSongExtensions().indexOf(lowerSuffix(fileName)));
}

/// The text of a playlist file. UTF-8 (an .m3u8 always is; most others are
/// too); an older .m3u that isn't valid UTF-8 was written in the computer's
/// own code page: on Windows that is what the system decodes, elsewhere
/// Latin-1 (the Western code page's letters, which most such files use).
/// Text that starts with a UTF-16 or UTF-32 byte-order mark (Windows'
/// "Unicode" text, as some CUE sheet editors save) is read as that.
QString playlistText(const QByteArray &bytes, bool utf8Only)
{
    if (const auto bom = QStringConverter::encodingForData(bytes); bom && *bom != QStringConverter::Utf8) {
        QStringDecoder decoder(*bom);   // skips the mark
        return decoder.decode(bytes);
    }
    QStringDecoder utf8(QStringConverter::Utf8);   // skips a byte-order mark
    const QString text = utf8.decode(bytes);
    if (!utf8.hasError() || utf8Only)
        return text;
#ifdef Q_OS_WIN
    QStringDecoder local(QStringConverter::System);
    return local.decode(bytes);
#else
    return QString::fromLatin1(bytes);
#endif
}

/// The lines of a playlist's text, whichever line ends it has: Windows'
/// (CR LF), Unix's (LF) or old Macs' (CR alone).
QStringList textLines(QString text)
{
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text.split(QLatin1Char('\n'));
}

#ifndef Q_OS_WIN
/// True for "C:\..." , "C:/..." and "\\server\share": a Windows path.
bool isWindowsAbsolute(const QString &entry)
{
    return (entry.size() >= 3 && entry.at(0).isLetter() && entry.at(1) == QLatin1Char(':')
            && (entry.at(2) == QLatin1Char('\\') || entry.at(2) == QLatin1Char('/')))
           || entry.startsWith(QLatin1String("\\\\"));
}
#endif

/// One entry of a playlist as something to open: a local path (relative
/// ones are relative to the playlist's folder, with either kind of slash,
/// as Windows apps write them), or a URL as it is.
QString resolveEntry(const QString &folder, const QString &entry)
{
    if (entry.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        // A "#" written as it is belongs to the name ("Track #1.mp3"), as
        // some apps write it: a local file has no "#fragment" to cut off.
        QString encoded = entry;
        encoded.replace(QLatin1Char('#'), QLatin1String("%23"));
        const QString local = QUrl(encoded).toLocalFile();
        return local.isEmpty() ? entry : QDir::cleanPath(local);
    }
    if (entry.contains(QLatin1String("://")))
        return entry;   // a stream: the player opens it, if it is of a kind it opens (playback::mayOpen())
#ifndef Q_OS_WIN
    if (isWindowsAbsolute(entry))
        return entry;   // another computer's drive: reported as missing
#endif
    QString path = entry;
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return QDir::cleanPath(QDir::isAbsolutePath(path) ? path : QDir(folder).filePath(path));
}

/// The entries of the playlist at `path`, in order, resolved
/// (resolveEntry()). M3U and M3U8: one entry a line, "#" lines are comments
/// and extra information. PLS: the FileN= lines, by N. An HLS manifest (a
/// saved stream: "#EXT-X-" lines) is one video in pieces, not a list of
/// things to play: `isStreamManifest` is set, and nothing is returned.
QStringList readPlaylist(const QString &path, bool *isStreamManifest)
{
    *isStreamManifest = false;
    QFile file(path);
    // Even a list of 100,000 files is a few MB: anything much bigger is not a playlist.
    constexpr qint64 kMaxBytes = 16 * 1024 * 1024;
    if (file.size() > kMaxBytes || !file.open(QIODevice::ReadOnly))
        return {};
    const QString suffix = lowerSuffix(path);
    const QString text = playlistText(file.readAll(), suffix == QLatin1String("m3u8"));
    const QString folder = QFileInfo(path).absolutePath();
    QStringList entries;
    if (suffix == QLatin1String("pls")) {
        std::vector<std::pair<int, QString>> numbered;
        for (const QString &raw : textLines(text)) {
            const QString line = raw.trimmed();
            if (!line.startsWith(QLatin1String("file"), Qt::CaseInsensitive))
                continue;
            const qsizetype eq = line.indexOf(QLatin1Char('='));
            bool isNumber = false;
            const int n = line.mid(4, eq - 4).toInt(&isNumber);
            if (eq > 4 && isNumber && eq + 1 < line.size())
                numbered.emplace_back(n, line.mid(eq + 1).trimmed());
        }
        std::stable_sort(numbered.begin(), numbered.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &entry : numbered)
            entries.append(resolveEntry(folder, entry.second));
    } else {
        for (const QString &raw : textLines(text)) {
            const QString line = raw.trimmed();
            if (line.startsWith(QLatin1String("#EXT-X-"))) {
                *isStreamManifest = true;
                return {};
            }
            if (!line.isEmpty() && !line.startsWith(QLatin1Char('#')))
                entries.append(resolveEntry(folder, line));
        }
    }
    return entries;
}

std::atomic<int> g_folderDelayMs{0};
std::atomic<int> g_scanFilesForTests{0};     // 0: kMaxFiles
std::atomic<int> g_scanFoldersForTests{0};   // 0: kMaxFolders

// Tests only (see setFolderHookForTests(), setHiddenCheckForTests()). Set
// while no folder is read, so read without a lock.
std::function<void(const QString &)> &folderHook()
{
    static auto &f = *new std::function<void(const QString &)>;   // never destroyed, as above
    return f;
}
std::function<bool(const QFileInfo &)> &hiddenCheck()
{
    static auto &f = *new std::function<bool(const QFileInfo &)>;
    return f;
}
std::function<void(const QStringList &)> &handOverHook()
{
    static auto &f = *new std::function<void(const QStringList &)>;
    return f;
}

std::function<void(const QString &)> &diskLookHook()
{
    static auto &f = *new std::function<void(const QString &)>;
    return f;
}

void lookingAt(const QString &path)
{
    if (const auto &hook = diskLookHook())
        hook(path);
}

// Tests only (see setSharedNameLookHookForTests()).
std::function<void(const QString &)> &sharedNameLookHook()
{
    static auto &f = *new std::function<void(const QString &)>;   // never destroyed, as above
    return f;
}

// The shape of a file's name, to tell the pieces of one saved stream from
// files that only share their type name: lower case, with each run of
// digits, and each run of 8 or more hex digits that holds a digit (a hash),
// as one "#". A stream's pieces share one ("segment0001.ts",
// "segment0002.ts": "segment#.ts"; "3f9a0c2b7d41.ts", "a07be3d9c0f2.ts":
// "#.ts"); a program's sources mostly don't ("config.ts", "index.ts").
QString nameShape(const QString &fileName)
{
    const QString name = fileName.toLower();
    const auto isDigit = [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); };
    const auto isHex = [&](QChar c) { return isDigit(c) || (c >= QLatin1Char('a') && c <= QLatin1Char('f')); };
    QString shape;
    shape.reserve(name.size());
    for (qsizetype i = 0; i < name.size();) {
        if (!isHex(name[i])) {
            shape += name[i++];
            continue;
        }
        qsizetype end = i;
        bool digit = false;
        for (; end < name.size() && isHex(name[end]); ++end)
            digit = digit || isDigit(name[end]);
        if (digit && end - i >= 8) {
            shape += QLatin1Char('#');
        } else {
            for (qsizetype k = i; k < end;) {
                if (!isDigit(name[k])) {
                    shape += name[k++];
                    continue;
                }
                shape += QLatin1Char('#');
                while (k < end && isDigit(name[k]))
                    ++k;
            }
        }
        i = end;
    }
    return shape;
}

// A TypeScript declaration file ("index.d.ts", "global.d.ts", and an ES
// module's "index.d.mts"): a program's, by its name alone. A project's
// libraries hold thousands of them, and no video or song is named so.
bool isTypeScriptDeclaration(const QString &fileName)
{
    return fileName.endsWith(QLatin1String(".d.ts"), Qt::CaseInsensitive)
           || fileName.endsWith(QLatin1String(".d.mts"), Qt::CaseInsensitive);
}

// A script's file, or a source map, by its name: what a code project's
// folder holds beside its TypeScript sources (a package's built
// "index.js", "index.js.map"), and a folder of clips doesn't.
bool isCodeName(const QString &fileName)
{
    const QString suffix = lowerSuffix(fileName);
    return suffix == QLatin1String("js") || suffix == QLatin1String("mjs") || suffix == QLatin1String("cjs")
           || suffix == QLatin1String("jsx") || suffix == QLatin1String("tsx") || suffix == QLatin1String("map");
}

// The files of a folder, or beside an opened video, named as media under
// a shared name whose first bytes are plainly another program's
// (looksLikeOtherAppsHead()): left out there, as they would only fail to play;
// picked by hand (opened, dropped, "Open with") such a file is still
// tried. Each look is a read, a round trip on a network drive, so they
// are bounded:
//  - once kSharedNameTrustAfter files of one name shape (nameShape()) and
//    type name in a row in a folder were read and proved not to be
//    another program's (a saved web stream's .ts pieces), the rest of that
//    shape there are taken at their names. A file of another shape is
//    still looked at (a "config.ts" after "clip1.ts" to "clip8.ts"), and a
//    file that couldn't be read, or is only in the cloud, proves nothing:
//    it doesn't count toward the run. A program's file, by its first
//    bytes or its name, starts every run of its type in its folder again;
//  - the first kMaxSharedNameLooks reads go to whichever files come first
//    (a tree of program sources may take them all). Past them, reads go by
//    name shape, so a folder of clips or a stream read after a code
//    project is judged by its own files, not starved: a file is looked at
//    only while its shape's reads in its folder don't tell yet
//    (Reads::tells(): a media file's among them, or kSharedNameShapeReads
//    programs'), however many other shapes that folder read before it
//    (five clips after 40 sources of other names are each read), and
//    while all reads last (kMaxSharedNameLooksInAll). Looks that prove
//    nothing stop at kSharedNameShapeReads for a shape too, so a shape
//    takes three looks at most: two that found programs' files, one that
//    proved nothing. Once a shape's reads tell, they judge the rest of it:
//    kept unless more were programs' than not (a source "a300.ts" after
//    "a0.ts" to "a255.ts" goes, a stream's "segment0002.ts" after
//    "segment0001.ts" stays, and so do "part3.ts" to "part20.ts" after a
//    note "part1.ts" and a clip "part2.ts");
//  - a shape whose reads never told (judged()): kept at its names if a
//    look at it proved nothing, as that file was (clips only in the cloud
//    at the head of a run of local ones); else, with all reads spent, by
//    its one program's file if it had one, or by its folder's reads where
//    no look reached it: left out unread if more were programs' than not
//    (Verdict::Unread: the window says so), else kept at its name, as
//    before these looks;
//  - a folder no read of that type reached, once all reads are spent: by
//    the folders beside it (inherited()): going up from it, the first
//    folder whose branches (its subfolders, or its own files) had reads
//    of that type and tell. Where kSharedNameFoldersThatTell or more of
//    those beside its own were programs' and none media, its files under
//    kSharedNameFoldersJudgeMaxBytes are left out unread (a code tree's
//    600th package, after the first 200 were read); a branch of media
//    there keeps them at their names, as before. A folder with fewer
//    branches of programs', and none of media, doesn't tell, and the
//    folder above it judges: a package's "src" beside its "dist" of
//    declarations, by the packages beside it; a camcorder's card beside
//    one code project, by the drop's folders above, and kept where they
//    are fewer, or one of them is media. A package manager's folder of
//    packages ("node_modules") on the way up, with no branch of media,
//    tells by its name: its files are left out, however few packages
//    beside theirs were read (a second project's, after the first spent
//    the reads), and there of any size, not only small ones, but for
//    a size of whole packets (below). Only
//    .ts and .mts, the type names of code trees of thousands of files
//    (a .mod beside Go tools' "go.mod" is a tracker song), and only for
//    a name shape with fewer than kSharedNameTrustAfter files in the
//    folder: a stream's pieces, a camera's or a recorder's numbered
//    clips are a run of one shape, which a program's sources seldom are.
//    Nor a file whose size is whole transport stream packets (188 or 192
//    bytes each), where most small files of its type in its folder are
//    too and no script or declaration is beside them (packetsHere()): a
//    short stream, "intro.ts", clips named by letters. A source is such a
//    size by chance about once in a hundred.
//    This costs no read: what each folder's reads found is kept, by
//    folder, for the folders above it, and the shapes and sizes are
//    counted from the folder's listing.
// A TypeScript declaration (".d.ts", ".d.mts") is a program's by its name, unread.
// A folder's files are asked about in the order of their names, so which
// are read is the same on every system, whatever order its disk lists
// them in. One for each scan, or each look beside a video; newFolder()
// before each folder's files.
class SharedNameLooks
{
public:
    /// `allReads`: all reads it makes (kMaxSharedNameLooksInAll for a scan,
    /// kMaxSharedNameLooksBeside beside one opened video).
    explicit SharedNameLooks(int allReads = kMaxSharedNameLooksInAll) : m_allLeft(allReads) {}

    enum class Verdict {
        Keep,        ///< media, or judged by its name as before these looks
        OtherApps,   ///< another program's, by its first bytes or its name
        Unread,      ///< not read, but its shape's or folder's reads were programs': left out unread
    };

    /// Before each folder's files. `folder` is its path, for the folders
    /// below it to be judged by it, and by the folders beside them, once
    /// all reads are spent (inherited()); none, as beside one video, and
    /// its files are judged by their own folder alone. `files` are the
    /// names of its files that look() may be asked about, and their sizes,
    /// from the folder's listing: how many share each name shape, and how
    /// many of the small ones are whole transport stream packets (judged()).
    /// `code`: the listing has a program's file by its name alone (a
    /// script's, isCodeName()), so its files aren't kept for their sizes.
    void newFolder(const QString &folder = {}, const QHash<QString, qint64> &files = {}, bool code = false)
    {
        m_types.clear();
        m_shapes.clear();
        m_small.clear();
        m_packets.clear();
        m_code = code;
        m_folder = folder.isEmpty() ? QString() : QDir::cleanPath(folder);
        if (m_folder.endsWith(QLatin1Char('/')))
            m_folder.chop(1);   // "/" or "C:/": its branches are "" and "C:"
        m_packages = false;
        for (QStringView part : QStringView(m_folder).split(QLatin1Char('/')))
            m_packages = m_packages || isPackagesFolderName(part);
        if (m_folder.isEmpty())
            return;
        for (auto i = files.cbegin(); i != files.cend(); ++i) {
            const QString &name = i.key();
            const QString suffix = lowerSuffix(name);
            if (!judgedBeside(suffix))
                continue;
            ++m_shapes[suffix + QLatin1Char(':') + nameShape(name)];
            if (isTypeScriptDeclaration(name))
                m_code = true;
            else if (smallEnough(i.value())) {
                ++m_small[suffix];
                m_packets[suffix] += wholePackets(i.value());
            }
        }
    }

    /// The opened video, `name` in this folder: read already (videosBeside())
    /// and found not to be another program's. That read is proof that its
    /// name shape and type name are media, as one of these looks would be,
    /// at no read of their own; it isn't "in a row", as no look took it.
    void openedMedia(const QString &name)
    {
        Type &type = m_types[lowerSuffix(name)];
        ++type.shapes[nameShape(name)].media;
        ++type.media;
    }

    /// `path` is a file that mayBeOtherAppsFile() (that look is made while
    /// the folder is listed, which tells its size for nothing); `size` is
    /// its size, or -1 where not known.
    Verdict look(const QString &path, qint64 size = -1)
    {
        const QString name = path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
        const QString suffix = lowerSuffix(name);
        Type &type = m_types[suffix];
        if (isTypeScriptDeclaration(name)) {
            type.inARow.clear();   // a program's file, as one found by its first bytes (below)
            ++type.programs;
            found(suffix, true);
            return Verdict::OtherApps;
        }
        const QString shape = nameShape(name);
        if (type.inARow.value(shape) >= kSharedNameTrustAfter)
            return Verdict::Keep;
        if (m_left <= 0) {
            // Past the first reads: by name shape, while all reads last.
            const Reads seen = type.shapes.value(shape);
            if (m_allLeft <= 0 || !seen.worthALook())
                return judged(seen, type, suffix, shape, size);
        } else {
            --m_left;
        }
        --m_allLeft;
        if (const auto &hook = sharedNameLookHook())
            hook(path);
        // Only a shape looked at has its Reads: one with none had no look.
        Reads &seen = type.shapes[shape];
        switch (lookForOtherApps(path)) {
        case OtherAppsLook::OtherApps:
            type.inARow.clear();   // "in a row": a program's file among them starts every count of its type again
            ++type.programs;
            ++seen.programs;
            found(suffix, true);
            return Verdict::OtherApps;
        case OtherAppsLook::NotOtherApps:
            ++type.inARow[shape];
            ++seen.media;
            ++type.media;
            found(suffix, false);
            return Verdict::Keep;
        case OtherAppsLook::Unread:
            ++seen.unread;   // judged by its name, as before; proves nothing either way
            ++type.unread;
            break;
        }
        return Verdict::Keep;
    }

private:
    struct Reads
    {
        int programs = 0;   ///< read, and found to be programs'
        int media = 0;      ///< read, and not programs'
        int unread = 0;     ///< looked at, but not read: only in the cloud, or unreadable
        bool any() const { return programs > 0 || media > 0; }
        /// Whether these reads of one name shape in a folder judge the rest
        /// of it: a media file's among them does, and so do
        /// kSharedNameShapeReads programs' files (one alone may be a note at
        /// the head of a run of clips).
        bool tells() const { return media > 0 || programs >= kSharedNameShapeReads; }
        /// Past the first reads, whether the shape's next file is looked
        /// at: its reads don't tell yet, and fewer than
        /// kSharedNameShapeReads looks at it proved nothing.
        bool worthALook() const { return !tells() && unread < kSharedNameShapeReads; }
    };
    struct Type   // one type name, in the folder being read
    {
        QHash<QString, int> inARow;   // by name shape: read in a row and not programs'
        QHash<QString, Reads> shapes;  // by name shape
        int programs = 0;              // programs' files, by their first bytes or names
        int media = 0;                 // read, and not programs'
        int unread = 0;                // looked at, but not read
        int inherited = -1;            // inherited(), once asked: 1 programs', 0 not
    };
    /// What one branch below a folder (a subfolder's tree, or "" for the
    /// folder's own files) found of one type name.
    struct Found
    {
        int programs = 0;
        int media = 0;
        /// 1 programs', -1 media, 0 nothing found
        int vote() const { return programs > media ? 1 : media > 0 ? -1 : 0; }
    };
    struct Branches   // one folder's, for one type name
    {
        QHash<QString, Found> byName;   // by the branch's name: "" for the folder's own files
        int programs = 0;               // branches that vote programs'
        int media = 0;                  // branches that vote media
    };

    /// Past the first reads, a file not looked at: by its shape's reads,
    /// where they tell or (all reads spent) are all there is; kept at its
    /// name where a look at its shape proved nothing, as that file was;
    /// else, where no look reached its shape, by its folder's reads; and
    /// where its folder had none, by the folders beside it (inherited()):
    /// a small .ts or .mts file of a shape that isn't a run in its folder.
    Verdict judged(const Reads &seen, Type &type, const QString &suffix, const QString &shape, qint64 size)
    {
        bool programs = false;
        if (seen.tells() || (seen.any() && seen.unread == 0))
            programs = seen.programs > seen.media;
        else if (seen.unread == 0) {
            if (type.programs > 0 || type.media > 0)
                programs = type.programs > type.media;
            else if (type.unread == 0 && judgedBeside(suffix)
                     && m_shapes.value(suffix + QLatin1Char(':') + shape) < kSharedNameTrustAfter
                     && (smallEnough(size) ? !packetsHere(suffix, size) : m_packages && size > 0 && !wholePackets(size)))
                programs = inherited(type, suffix);
        }
        return programs ? Verdict::Unread : Verdict::Keep;
    }

    /// A package manager's folder of installed packages, by its name
    /// ("node_modules"): what is under it is programs' (inherited()).
    static bool isPackagesFolderName(QStringView name)
    {
        return name.compare(QLatin1String("node_modules"), Qt::CaseInsensitive) == 0;
    }

    /// Small enough to be judged by the folders beside its own; inside a
    /// package manager's tree (m_packages) a file of any size is, unless
    /// its size is whole packets (judged()).
    static bool smallEnough(qint64 size) { return size > 0 && size < kSharedNameFoldersJudgeMaxBytes; }

    /// A size of whole transport stream packets: 188 bytes each (.ts), or
    /// 192 (a camera's or a Blu-ray's .mts and .m2ts, and some .ts). A
    /// saved stream's pieces and a recorder's clips are written in whole
    /// packets; a program's source is text of any length, so about one in
    /// a hundred is such a size by chance.
    static bool wholePackets(qint64 size) { return size > 0 && (size % 188 == 0 || size % 192 == 0); }

    /// Whether a small file of `size` is kept at its name, though the
    /// folders beside its own are code: its size is whole packets, and so
    /// are more than half of the small files of its type in its folder,
    /// which has no program's file by its name (newFolder()), all from the
    /// listing, at no read. One source of a project's few in a folder is
    /// such a size by chance, seldom most of them; a package's folder
    /// mostly has its scripts or declarations beside them.
    bool packetsHere(const QString &suffix, qint64 size) const
    {
        return !m_code && wholePackets(size) && 2 * m_packets.value(suffix) > m_small.value(suffix);
    }

    /// The type names whose files may be judged by the folders beside
    /// theirs: TypeScript's, whose code trees hold thousands of sources.
    static bool judgedBeside(const QString &suffix)
    {
        return suffix == QLatin1String("ts") || suffix == QLatin1String("mts");
    }

    /// Records what a look (or a declaration's name) found in this folder,
    /// for it and each folder above it, as a branch of theirs.
    void found(const QString &suffix, bool programs)
    {
        if (m_folder.isEmpty())
            return;
        QString folder = m_folder;
        QString branch;   // the folder's own files
        for (;;) {
            Branches &branches = m_below[suffix + QLatin1Char(':') + folder];
            Found &f = branches.byName[branch];
            const int before = f.vote();
            ++(programs ? f.programs : f.media);
            const int after = f.vote();
            if (before != after) {
                (before > 0 ? branches.programs : branches.media) -= before != 0;
                (after > 0 ? branches.programs : branches.media) += after != 0;
            }
            const qsizetype slash = folder.lastIndexOf(QLatin1Char('/'));
            if (slash < 0)
                return;
            branch = folder.mid(slash + 1);
            folder.truncate(slash);
        }
    }

    /// Whether the folders beside this one say its files of `type` are
    /// programs': going up from it, the first folder whose branches found
    /// anything of that type and tell, by kSharedNameFoldersThatTell or
    /// more branches beside its own that found programs', and none
    /// media. A folder with a branch of media stops the walk, and its
    /// files are kept; one with fewer branches of programs' and none of
    /// media doesn't tell, so the folder above it judges: a package's
    /// "src" beside its "dist" of declarations is judged by the packages
    /// beside it. A package manager's folder of installed packages
    /// ("node_modules") on the way up tells by its name, where no branch
    /// below it found media: what is under it is programs', however few
    /// packages beside this one were read. A project's packages read after
    /// another project spent the reads ("z-proj/node_modules/@trpc/server/
    /// src") are judged so, as no branch higher up would tell (the drop
    /// holds two projects, not three). Asked once for each type in a folder.
    bool inherited(Type &type, const QString &suffix)
    {
        if (type.inherited < 0) {
            type.inherited = 0;
            QString folder = m_folder;
            // The first folder up with reads: its branch that holds this
            // one found nothing, as its files are read before its
            // subfolders, and it read none of this type. Higher up, that
            // branch found programs' alone, so it doesn't count among
            // those beside it.
            for (qsizetype slash; (slash = folder.lastIndexOf(QLatin1Char('/'))) >= 0;) {
                const QString branch = folder.mid(slash + 1);
                folder.truncate(slash);
                const auto it = m_below.constFind(suffix + QLatin1Char(':') + folder);
                const bool reads = it != m_below.constEnd() && it->programs + it->media > 0;
                if (reads && it->media > 0)
                    break;
                if (reads && it->programs - (it->byName.value(branch).vote() > 0 ? 1 : 0) >= kSharedNameFoldersThatTell) {
                    type.inherited = 1;
                    break;
                }
                if (isPackagesFolderName(QStringView(folder).mid(folder.lastIndexOf(QLatin1Char('/')) + 1))) {
                    type.inherited = 1;
                    break;
                }
            }
        }
        return type.inherited == 1;
    }

    int m_left = kMaxSharedNameLooks;            // the first reads, for any folder
    int m_allLeft = kMaxSharedNameLooksInAll;    // all reads
    QHash<QString, Type> m_types;                // by type name, in this folder
    QString m_folder;                            // this folder's path, "" if none
    QHash<QString, int> m_shapes;                // files in this folder, by type name and name shape ("ts:seg#")
    QHash<QString, int> m_small;                 // small files in this folder (smallEnough()), by type name; no declarations
    QHash<QString, int> m_packets;               // of those, the ones of whole packets (wholePackets())
    bool m_code = false;                         // a program's file in this folder by its name (newFolder())
    bool m_packages = false;                     // this folder is in a package manager's tree ("node_modules")
    // What each folder's branches found, by type name and folder
    // ("ts:/a/b"): only folders above one where something was found.
    QHash<QString, Branches> m_below;
};

bool isHidden(const QFileInfo &entry)
{
    const auto &check = hiddenCheck();
    return check ? check(entry) : entry.isHidden();
}

/// True for a folder that macOS shows as one thing, an app or an app's
/// library (iMovie, Final Cut): what is in it isn't the user's to play.
/// (No other system has such folders.) A Blu-ray disc's or a camcorder
/// card's folders are the user's films, though macOS counts them as one
/// thing too (its type public.avchd-collection): a BDMV with its index file
/// in it, an AVCHD around one, and any folder named .avchd. By the name
/// alone: no look at the disk, and an app that holds a BDMV stays an app.
bool isAppsPackage(const QFileInfo &folder)
{
    if (!folder.isBundle())
        return false;
    const QString name = folder.fileName();
    return name.compare(QLatin1String("BDMV"), Qt::CaseInsensitive) != 0
           && name.compare(QLatin1String("AVCHD"), Qt::CaseInsensitive) != 0
           && !name.endsWith(QLatin1String(".avchd"), Qt::CaseInsensitive);
}

/// One folder to read: its path and how far below the opened folder it is.
struct Folder
{
    QString path;
    int depth = 0;
};

/// How deep playlists that name other playlists are followed.
constexpr int kMaxPlaylistDepth = 8;

/// A key for "the same file" between a path that was picked and one that
/// a playlist or CUE sheet names: cleaned, in one Unicode form (macOS may
/// store "é" as "e" and a mark, a playlist as one letter), and on Windows
/// and macOS, whose drives ignore case, without case.
QString fileKey(const QString &absolutePath)
{
    QString key = QDir::cleanPath(absolutePath).normalized(QString::NormalizationForm_C);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    key = key.toCaseFolded();
#endif
    return key;
}

/// `path` without its extension, as a key (fileKey()).
QString stemKey(const QString &absolutePath)
{
    const QString key = fileKey(absolutePath);
    const QString suffix = lowerSuffix(key);
    return suffix.isEmpty() ? key : key.left(key.size() - suffix.size() - 1);
}

/// A key for a karaoke track (MP3+G) at `absolutePath`, either of its two
/// files: its folder (fileKey()) and its name without the type name, case
/// and Unicode form aside, as karaokeSongAmong() pairs them.
QString karaokeKey(const QString &absolutePath)
{
    const QFileInfo info(absolutePath);
    return fileKey(info.absolutePath()) + QLatin1Char('/') + karaokeStem(info.fileName());
}

/// True for the word a CUE sheet's FILE line ends with: the file's type.
/// The standard ones, and those some rippers write.
bool isCueFileType(const QString &word)
{
    static const QSet<QString> &types = *new QSet<QString>{   // never destroyed, as above
        "binary", "motorola", "aiff", "wave", "mp3", "wav", "flac", "ogg", "ape", "wv"};
    return types.contains(word.toLower());
}

/// The files a CUE sheet names (its FILE lines), resolved like a
/// playlist's entries, each once, in order.
QStringList cueSheetFiles(const QString &path)
{
    QFile file(path);
    constexpr qint64 kMaxBytes = 1024 * 1024;   // a CD's sheet is a few KB
    if (file.size() > kMaxBytes || !file.open(QIODevice::ReadOnly))
        return {};
    const QString text = playlistText(file.readAll(), false);
    const QString folder = QFileInfo(path).absolutePath();
    QStringList files;
    for (const QString &raw : textLines(text)) {
        const QString line = raw.trimmed();
        // "FILE", then a space or a tab
        if (line.size() < 6 || !line.startsWith(QLatin1String("FILE"), Qt::CaseInsensitive) || !line.at(4).isSpace())
            continue;
        QString name = line.mid(5).trimmed();
        if (name.startsWith(QLatin1Char('"'))) {
            const qsizetype end = name.indexOf(QLatin1Char('"'), 1);
            name = end > 0 ? name.mid(1, end - 1) : name.mid(1);
        } else {
            // FILE name.wav WAVE: the last word is the type, when it is one
            // ("FILE my song.flac", with no type, is all name).
            qsizetype space = name.size() - 1;
            while (space > 0 && !name.at(space).isSpace())
                --space;
            if (space > 0 && isCueFileType(name.mid(space + 1)))
                name = name.left(space).trimmed();
        }
        if (name.isEmpty())
            continue;
        const QString file = resolveEntry(folder, name);
        if (!files.contains(file))   // a sheet names a file again for each track of it
            files.append(file);
    }
    return files;
}

/// Sorts a folder's entries (name, path) in natural order of their names,
/// each name's naturalSortKey() worked out once: the same order as sorting
/// by naturalLess(), at a fraction of the cost for a big folder.
void sortByName(std::vector<std::pair<QString, QString>> &entries)
{
    if (entries.size() < 2)
        return;
    std::vector<std::u32string> keys;
    keys.reserve(entries.size());
    for (const auto &entry : entries)
        keys.push_back(naturalSortKey(entry.first));
    // The positions are sorted, not the entries: moving three strings at
    // each step costs more than the comparisons themselves.
    std::vector<quint32> order(entries.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = quint32(i);
    std::sort(order.begin(), order.end(), [&](quint32 a, quint32 b) {
        const int byKey = keys[a].compare(keys[b]);
        return byKey != 0 ? byKey < 0 : naturalTieCompare(entries[a].first, entries[b].first) < 0;
    });
    std::vector<std::pair<QString, QString>> sorted;
    sorted.reserve(entries.size());
    for (const quint32 i : order)
        sorted.push_back(std::move(entries[i]));
    entries = std::move(sorted);
}

struct Scan
{
    const std::function<void(QStringList)> &deliver;
    const std::function<bool()> &keepGoing;
    QSet<QString> seenDirs;   // canonical paths
    QSet<QString> seenPlaylists;   // canonical paths: a list that names itself is read once
    int left = 0;             // files still wanted
    int foldersLeft = 0;      // also bounds a huge tree with few media files
    // Files picked by name, together with what is read (fileKey(), of the
    // path as given and of the real one): a playlist picked with them
    // doesn't play them again.
    QSet<QString> picked;
    QSet<QString> pickedStems;   // the same without extensions (CUE sheets)
    // Folders picked (fileKey() with a "/" at the end, of the path as given
    // and of the real one): a CUE sheet whose files are in one of them is
    // for files the folder gives (cueIsForPickedFolder()).
    QSet<QString> pickedFolders;
    // Every file given so far (fileKey()), and what gave it, so that each
    // plays once in whatever order a pick comes (a folder picked with its
    // own playlist and songs, a command line that names the folder first):
    // a folder gives none that anything gave before; a file picked by name
    // isn't given if a folder or a list gave it; a list's entry isn't if a
    // folder or a pick gave it. Lists still play as written against each
    // other, and a file picked twice plays twice.
    enum Source { ByFolder = 1, ByList = 2, ByPick = 4 };
    QHash<QString, int> given;
    QSet<QString> givenFolders;   // fileKey() of the folders of `given`'s files
    // True while the last thing picked is read: what a folder gives then
    // needn't be kept, as nothing comes after it (a big folder costs no keys).
    bool readingLastPick = false;

    void keep(const QString &key, Source source)
    {
        const qsizetype slash = key.lastIndexOf(QLatin1Char('/'));
        // "/a" and "C:/a" are in "/" and "C:/", as fileKey() writes those
        const bool top = slash == 0 || (slash == 2 && key.at(1) == QLatin1Char(':'));
        if (slash >= 0)
            givenFolders.insert(key.left(top ? slash + 1 : slash));
        given[key] |= source;
    }

    /// True if `key` was given by something that keeps `source` from
    /// giving it again (see `given`).
    bool givenBefore(const QString &key, Source source) const
    {
        const auto it = given.constFind(key);
        if (it == given.constEnd())
            return false;
        const int others = source == ByList ? (ByFolder | ByPick) : source == ByPick ? (ByFolder | ByList) : ~0;
        return (*it & others) != 0;
    }
    // The real paths of folders (canonical, "" if gone), each looked up
    // once: whether a playlist's entry is a picked file through a link
    // then costs one look at the entry, not one at each folder of its path
    // (on a network drive each look is a round trip).
    QHash<QString, QString> realFolders;
    LeftOut leftOut;   // what a bound left out, for the person to be told
    // Files in folders whose names don't tell (mayBeMediaInside()) still to
    // be looked inside: each look is a read, a round trip on a network
    // drive, so a tree of thousands of such files (a dropped home folder)
    // costs a bounded time. Past it they are left out, as before.
    int looksInsideLeft = kMaxLooksInside;
    // Files under type names that other programs share, looked inside to
    // leave theirs out (SharedNameLooks): bounded too.
    SharedNameLooks sharedNameLooks{};
    // A Blu-ray 3D disc holds each 3D film twice: BDMV/STREAM/00001.m2ts,
    // the film as a 2D player plays it, and BDMV/STREAM/SSIF/00001.ssif, the
    // same film with the second eye's picture woven in, which the app plays
    // in 2D too. Folders read that hold .m2ts files and subfolders, by
    // their real paths, with those files' names, lower case, without
    // ".m2ts": a .ssif in a subfolder under such a name is left out
    // (leaveOutTwins()).
    QHash<QString, QSet<QString>> m2tsStems{};
    // Karaoke pictures picked by name (.cdg, MP3+G: isKaraokePictures()),
    // by karaokeKey(), with their paths: the song beside them, picked too,
    // plays with them, not as a row of its own (named()).
    QHash<QString, QString> pickedPictures{};

    QString realFolder(const QString &folder)
    {
        const auto it = realFolders.constFind(folder);
        if (it != realFolders.constEnd())
            return *it;
        lookingAt(folder);
        const QString real = QFileInfo(folder).canonicalFilePath();
        realFolders.insert(folder, real);
        return real;
    }

    /// The path of `info` through links, like canonicalFilePath(), but
    /// with its folder's real path looked up once (realFolder()). For a
    /// file that isn't there, the path it would have.
    QString realPath(const QFileInfo &info)
    {
        lookingAt(info.filePath());
        // Asked first, one look tells all the rest too (isFile(), isDir()):
        // Qt looks at the entry itself, and for one that is no link that
        // is all it needs.
        if (info.isSymLink())
            return info.canonicalFilePath();
        const QString folder = realFolder(info.absolutePath());
        if (folder.isEmpty())
            return {};
        return folder.endsWith(QLatin1Char('/')) ? folder + info.fileName()
                                                 : folder + QLatin1Char('/') + info.fileName();
    }

    void pick(const QFileInfo &info)
    {
        picked.insert(fileKey(info.absoluteFilePath()));
        pickedStems.insert(stemKey(info.absoluteFilePath()));
        const QString real = info.canonicalFilePath();
        if (!real.isEmpty()) {
            picked.insert(fileKey(real));
            pickedStems.insert(stemKey(real));
        }
    }

    void pickFolder(const QFileInfo &info)
    {
        const auto withSlash = [](const QString &key) {
            return key.endsWith(QLatin1Char('/')) ? key : key + QLatin1Char('/');
        };
        pickedFolders.insert(withSlash(fileKey(info.absoluteFilePath())));
        const QString real = info.canonicalFilePath();
        if (!real.isEmpty())
            pickedFolders.insert(withSlash(fileKey(real)));
    }

    /// True if a picked folder gives the file at `path` when it is read
    /// (read()): the file is in that folder or below it, within
    /// kMaxFolderDepth, with no hidden file or folder on the way, nor an
    /// app's package. By the path as written or through links.
    bool pickedFolderGives(const QString &path)
    {
        if (folderGivesFrom(path))
            return true;
        const QString real = realPath(QFileInfo(path));
        return !real.isEmpty() && real != path && folderGivesFrom(real);
    }

    bool folderGivesFrom(const QString &path)
    {
        const QFileInfo file(path);
        if (file.fileName().startsWith(QLatin1Char('.')) || isHidden(file))
            return false;
        QString folder = file.absolutePath();
        for (int depth = 0; depth <= kMaxFolderDepth; ++depth) {
            QString key = fileKey(folder);
            if (!key.endsWith(QLatin1Char('/')))
                key += QLatin1Char('/');
            if (pickedFolders.contains(key))
                return true;
            const QFileInfo dir(folder);
            const QString parent = dir.absolutePath();
            if (parent == folder || dir.fileName().startsWith(QLatin1Char('.')) || isHidden(dir) || isAppsPackage(dir))
                return false;   // the top of the drive, or a folder that no folder scan enters
            folder = parent;
        }
        return false;   // deeper than a folder scan reads
    }

    bool isPicked(const QFileInfo &info)
    {
        if (picked.isEmpty())
            return false;
        if (picked.contains(fileKey(info.absoluteFilePath())))
            return true;
        const QString real = realPath(info);
        return !real.isEmpty() && picked.contains(fileKey(real));
    }

    bool isPickedStem(const QString &path)
    {
        if (pickedStems.contains(stemKey(path)))
            return true;
        const QString real = realPath(QFileInfo(path));   // through a link
        return !real.isEmpty() && pickedStems.contains(stemKey(real));
    }

    /// True if the CUE sheet is for a file that was picked: one of the
    /// files it names (`files`), or one of the same name with another
    /// extension (a sheet written for "album.wav" beside "album.flac", or
    /// with no FILE line mpv can find, named like the sheet).
    bool cueIsForPicked(const QFileInfo &cue, const QStringList &files)
    {
        if (pickedStems.isEmpty())
            return false;
        if (pickedStems.contains(stemKey(cue.absoluteFilePath())))
            return true;
        return std::any_of(files.cbegin(), files.cend(), [this](const QString &f) { return isPickedStem(f); });
    }

    /// True if the CUE sheet is for files that a folder picked with it
    /// gives: one of its media files (`tracks`) is in a picked folder, where
    /// the folder's scan finds it (the album's folder, picked with its own
    /// sheet). A sheet for a CD image (.bin), or for a file in a hidden
    /// folder, which no folder gives, isn't.
    bool cueIsForPickedFolder(const QStringList &tracks)
    {
        if (pickedFolders.isEmpty())
            return false;
        return std::any_of(tracks.cbegin(), tracks.cend(),
                           [this](const QString &t) { return hasMediaExtension(t) && pickedFolderGives(t); });
    }

    /// The files a CUE sheet's tracks are in: each file it names (`files`)
    /// that is there and may be media, or the media file of that name with
    /// another extension in its folder (written for "02.wav", ripped to
    /// "02.flac"). A sheet with no FILE line: the media file named like
    /// the sheet. Empty if stopped.
    QStringList cueTracks(const QFileInfo &cue, const QStringList &files)
    {
        QStringList tracks;
        QHash<QString, QString> byStem;   // stemKey() -> media file, of folders listed
        QSet<QString> listed;
        const QStringList names = files.isEmpty() ? QStringList{cue.absoluteFilePath()} : files;
        for (const QString &file : names) {
            if (!keepGoing())
                return {};
            const QFileInfo track(file);
            if (!files.isEmpty() && track.isFile()) {
                if (!isKnownNonMedia(track.fileName()))
                    tracks.append(track.absoluteFilePath());
                continue;
            }
            const QString folder = track.absolutePath();
            if (!listed.contains(folder)) {
                listed.insert(folder);
                QDirIterator it(folder, QDir::Files);
                while (it.hasNext()) {
                    if (!keepGoing())
                        return {};   // stopped: don't finish a big listing on a slow drive
                    const QString found = it.next();
                    if (hasMediaExtension(found)) {
                        const QString key = stemKey(found);
                        const auto known = byStem.constFind(key);
                        if (known == byStem.constEnd() || naturalLess(found, *known))
                            byStem.insert(key, found);   // the same choice whatever the listing's order
                    }
                }
            }
            const auto found = byStem.constFind(stemKey(track.absoluteFilePath()));
            if (found != byStem.constEnd())
                tracks.append(*found);
        }
        return tracks;
    }

    /// True if one of a playlist's entries names a picked file. First by
    /// the paths as written, all of them, which costs no look at the disk
    /// (an album's list and its songs; a stale list's gone entries don't
    /// count towards the limit, so the picked song may come late), then
    /// through links (realPath()), only as far as files can still play.
    /// Stops when the scan is stopped.
    ///
    /// The entries looked at through links go in `looked`, in order, so
    /// the scan reads none of them twice: all but the last are known not
    /// to be picked, and the last is too unless this returns true.
    bool namesPicked(const QStringList &entries, std::vector<QFileInfo> *looked)
    {
        for (qsizetype i = 0; i < entries.size(); ++i) {
            if (i % 256 == 0 && !keepGoing())
                return false;
            const QString &entry = entries.at(i);
            if (QDir::isAbsolutePath(entry) && picked.contains(fileKey(entry)))
                return true;
        }
        const qsizetype n = std::min<qsizetype>(entries.size(), std::max(left, 0));
        for (qsizetype i = 0; i < n; ++i) {
            if (!keepGoing())
                return false;
            const QString &entry = entries.at(i);
            looked->emplace_back();
            if (!QDir::isAbsolutePath(entry))
                continue;   // a stream's URL
            looked->back() = QFileInfo(entry);
            const QString real = realPath(looked->back());
            if (!real.isEmpty() && picked.contains(fileKey(real)))
                return true;
        }
        return false;
    }

    bool full() const { return left <= 0; }
    /// Full, and something more that would have been added was found: the
    /// reading ends. Full alone isn't the end: what is still to read may
    /// hold nothing more to add (an empty folder, a duplicate, a picked
    /// .txt), and then nothing was left out. So the reading goes on past
    /// the limit, adding nothing, until it finds the first thing it would
    /// have added (leftOut.files) or runs out. Each thing is read as it
    /// would be without the limit, so this costs no more than that would.
    bool over() const { return full() && leftOut.files; }

    void give(QStringList files)
    {
        if (files.size() > left) {
            files.resize(left);
            leftOut.files = true;
        }
        left -= int(files.size());
        if (files.isEmpty())
            return;
        if (const auto &hook = handOverHook())
            hook(files);
        deliver(std::move(files));
    }

    /// Gives a file that was picked (ByPick) or that a playlist or CUE
    /// sheet named (ByList), unless it was given before (see `given`). A
    /// file picked together with a playlist or CUE sheet counts by its real
    /// path too (`info`: picked through a link, it is the file the list
    /// names), and so does a CUE sheet's track (`byRealPath`: the sheet or
    /// the folder of its files picked through a link, the folder gives the
    /// same file by another path; a sheet names few files, so the look at
    /// the disk is cheap, unlike for each entry of a big playlist).
    void giveNamed(const QString &absolutePath, Source source, const QFileInfo *info = nullptr,
                   bool byRealPath = false)
    {
        const QString key = fileKey(absolutePath);
        if (givenBefore(key, source))
            return;
        QString realKey;
        if ((source == ByPick && info && !picked.isEmpty()) || byRealPath) {
            const QString real = realPath(info ? *info : QFileInfo(absolutePath));
            if (!real.isEmpty())
                realKey = fileKey(real);
            if (realKey == key)
                realKey.clear();
            else if (!realKey.isEmpty() && givenBefore(realKey, source))
                return;
        }
        if (full()) {
            leftOut.files = true;   // it would have been added
            return;
        }
        keep(key, source);
        if (!realKey.isEmpty())
            keep(realKey, source);
        give({absolutePath});
    }

    /// One thing opened by name, or named by a playlist: a folder is read
    /// (tree()), a playlist gives the files it names (playlist()), a CUE
    /// sheet plays (cue()), a file is kept unless it is known not to be
    /// media, and anything else (a URL, a path that has gone) is kept as it
    /// is, for mpv to open or report.
    ///
    /// `playlistDepth` is 0 for what was picked, and how many playlists deep
    /// an entry is otherwise. A file that was picked is not given again by
    /// a playlist. With `quiet`, an entry that names a local file that has
    /// gone from a folder that is there is left out without a word (see
    /// playlist()).
    ///
    /// `looked`, if not null, is the entry already looked at (namesPicked()),
    /// and `notPicked` says it is known not to be a picked file.
    void named(const QString &raw, int playlistDepth, bool quiet = false, const QFileInfo *looked = nullptr,
               bool notPicked = false)
    {
        if (raw.isEmpty())
            return;
        QString path = raw;
        const QUrl url(raw);
        if (url.isLocalFile())
            path = url.toLocalFile();
        const QFileInfo info = looked && !looked->filePath().isEmpty() ? *looked : QFileInfo(path);
        if (info.isDir()) {
            tree(info.absoluteFilePath(), !(readingLastPick && playlistDepth == 0));
        } else if (info.isFile()) {
            if (isPlaylistFile(info.fileName()))
                playlist(info, playlistDepth, quiet);
            else if (isCueSheet(info.fileName()))
                cue(info, playlistDepth);
            else if ((isKnownNonMedia(info.fileName()) && !isMediaNamedOtherwise(info))
                     || (playlistDepth > 0 && !notPicked && isPicked(info))
                     || (playlistDepth == 0 && isSongOfPickedPictures(info)))
                return;
            else
                giveNamed(info.absoluteFilePath(), playlistDepth > 0 ? ByList : ByPick, &info);
        } else if (!(quiet && isGoneFromItsFolder(url.isLocalFile() || !raw.contains(QLatin1String("://")), path))) {
            give({raw});
        }
    }

    /// True if `info` is the song of karaoke pictures picked with it (a
    /// track's .mp3 and .cdg dropped together): the pictures play with it
    /// as their sound (karaokeSongBeside()), so it isn't listed by itself.
    /// A song that isn't the one the pictures play with (a .wav beside
    /// the .mp3 that is) is.
    bool isSongOfPickedPictures(const QFileInfo &info)
    {
        if (pickedPictures.isEmpty() || karaokeSongRank(info.fileName()) < 0)
            return false;
        const auto pictures = pickedPictures.constFind(karaokeKey(info.absoluteFilePath()));
        if (pictures == pickedPictures.constEnd())
            return false;
        const QString song = karaokeSongBeside(*pictures);
        return !song.isEmpty() && fileKey(song) == fileKey(info.absoluteFilePath());
    }

    /// The songs of the karaoke pictures (.cdg) among `files`, the media
    /// files of one folder, left out: each pair is one track, played as
    /// its pictures with the song as their sound (karaokeSongAmong(), as
    /// the player chooses it). Pictures with no song stay, and so does a
    /// song with no pictures. Looks at no disk.
    static void leaveOutKaraokeSongs(std::vector<std::pair<QString, QString>> &files)
    {
        QStringList pictures;
        for (const auto &f : files) {
            if (isKaraokePictures(f.first))
                pictures.append(f.first);
        }
        if (pictures.isEmpty())
            return;
        QStringList names;
        names.reserve(qsizetype(files.size()));
        for (const auto &f : files)
            names.append(f.first);
        // One pass over the folder's names, however many tracks it holds.
        const QHash<QString, QString> songsByName = karaokeSongsByName(names);
        QSet<QString> songs;
        for (const QString &name : std::as_const(pictures)) {
            const QString song = songsByName.value(karaokeStem(name));
            if (!song.isEmpty())
                songs.insert(song);
        }
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [&](const std::pair<QString, QString> &f) { return songs.contains(f.first); }),
                    files.end());
    }

    /// True for a local file that isn't there in a folder that is: gone
    /// from an out-of-date list. One on a drive that is unplugged, or a
    /// share that is offline, is not: mpv reports it when it comes up.
    bool isGoneFromItsFolder(bool local, const QString &path)
    {
        return local && QDir::isAbsolutePath(path) && !realFolder(QFileInfo(path).absolutePath()).isEmpty();
    }

    /// A playlist picked together with files that it names is the "select
    /// all" of an album (its songs and its .m3u): what it names beyond
    /// them (files in other folders, say) still plays, but those files
    /// don't play twice, and its entries for files that have gone (a list
    /// that is out of date) are left out quietly, since what was picked
    /// plays. A playlist that names none of the picked files plays as if
    /// opened by itself.
    void playlist(const QFileInfo &info, int depth, bool quiet = false)
    {
        const QString canonical = info.canonicalFilePath();
        if (depth >= kMaxPlaylistDepth || canonical.isEmpty() || seenPlaylists.contains(canonical))
            return;
        seenPlaylists.insert(canonical);
        bool streamManifest = false;
        const QStringList entries = readPlaylist(info.absoluteFilePath(), &streamManifest);
        if (streamManifest) {
            give({info.absoluteFilePath()});   // mpv plays it as one video
            return;
        }
        std::vector<QFileInfo> looked;
        if (depth == 0 && !picked.isEmpty())
            quiet = namesPicked(entries, &looked);
        const qsizetype notPicked = qsizetype(looked.size()) - (quiet ? 1 : 0);
        for (qsizetype i = 0; i < entries.size(); ++i) {
            if (over() || !keepGoing())
                return;
            named(entries.at(i), depth + 1, quiet, i < qsizetype(looked.size()) ? &looked[size_t(i)] : nullptr,
                  i < notPicked);
        }
    }

    /// A CUE sheet: mpv plays it whole, the files it names with its tracks
    /// as chapters. One for a picked file, or for files of a folder picked
    /// with it (the album's folder and its own sheet), is left out, so each
    /// track plays once, in any order of picking: those files play as
    /// files, as they would without the sheet. A sheet for files of a
    /// picked folder gives them where the sheet is, as a playlist would,
    /// each once (giveNamed(): a track plays where it comes first, from the
    /// sheet, the folder or a pick), both a sheet with a file for each
    /// track and a one-file rip (album.flac and album.cue): dropped with a
    /// big folder, the album plays first, as the sheet did, and isn't lost
    /// past the limit. A one-file sheet for a picked file gives nothing:
    /// that file plays where it was picked.
    void cue(const QFileInfo &info, int playlistDepth)
    {
        const Source source = playlistDepth > 0 ? ByList : ByPick;
        if (pickedStems.isEmpty() && pickedFolders.isEmpty()) {
            giveNamed(info.absoluteFilePath(), source);   // nothing it could be for: no need to read it
            return;
        }
        const QStringList files = cueSheetFiles(info.absoluteFilePath());
        const bool forPicked = cueIsForPicked(info, files);
        if (forPicked && files.size() < 2)
            return;
        const QStringList tracks = cueTracks(info, files);
        if (!keepGoing())
            return;
        if (!forPicked && !cueIsForPickedFolder(tracks)) {
            giveNamed(info.absoluteFilePath(), source);
            return;
        }
        for (const QString &track : tracks) {
            if (over() || !keepGoing())
                return;
            giveNamed(track, ByList, nullptr, true);
        }
    }

    /// Reads `top` and everything below it, depth first: a folder's own
    /// files (by name), then each subfolder (by name) in the same way. A
    /// stack, not recursion, so a very deep tree can't overflow a thread's
    /// stack (512 KB on macOS). See read() for the files left out.
    void tree(const QString &top, bool keepKeys)
    {
        std::vector<Folder> stack{{top, 0}};
        // Past the limit (full()) the folders that wait are still read, until
        // one holds a file that would have been added (over()): only then
        // was something left out.
        while (!stack.empty() && !over() && !leftOut.folders && keepGoing()) {
            const Folder folder = std::move(stack.back());
            stack.pop_back();
            std::vector<Folder> subfolders = read(folder, keepKeys);
            // Pushed last first, so the first by name is read next.
            for (auto it = subfolders.rbegin(); it != subfolders.rend(); ++it)
                stack.push_back(std::move(*it));
        }
    }

    /// A Blu-ray 3D film's second copy (see m2tsStems) left out of
    /// `files`, the media files of the folder read at `canonical`: a .ssif
    /// whose .m2ts of the same name is in the folder above, when this scan
    /// read that folder too (it is read before its subfolders). Dropped by
    /// itself, the SSIF folder plays: that copy is what was asked for. A
    /// .ssif with no such .m2ts plays too. Also keeps `m2ts`, the names
    /// of the folder's own .m2ts files (picked ones too, which play where
    /// they were picked), if it has `subfolders`. Looks at no disk.
    void leaveOutTwins(const QString &canonical, std::vector<std::pair<QString, QString>> &files,
                       QSet<QString> &&m2ts, bool subfolders)
    {
        const auto stemOf = [](const QString &name) { return name.left(name.lastIndexOf(QLatin1Char('.'))).toLower(); };
        if (subfolders && !m2ts.isEmpty()) {
            QSet<QString> stems;
            for (const QString &name : std::as_const(m2ts))
                stems.insert(stemOf(name));
            m2tsStems.insert(canonical, std::move(stems));
        }
        if (m2tsStems.isEmpty())
            return;
        const auto above = m2tsStems.constFind(QFileInfo(canonical).absolutePath());
        if (above == m2tsStems.constEnd())
            return;
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [&](const std::pair<QString, QString> &f) {
                                       return lowerSuffix(f.first) == QLatin1String("ssif")
                                              && above->contains(stemOf(f.first));
                                   }),
                    files.end());
    }

    /// Hands over the media files of one folder and returns its subfolders,
    /// both in natural order of their names. Files given before (by a
    /// pick, a list or a folder, `given`), and files picked by name, which
    /// play where they were picked, are left out.
    std::vector<Folder> read(const Folder &folder, bool keepKeys)
    {
        const QString canonical = QFileInfo(folder.path).canonicalFilePath();
        if (canonical.isEmpty() || seenDirs.contains(canonical))
            return {};   // gone, or reached again through a link (a loop)
        if (foldersLeft <= 0) {
            leftOut.folders = true;   // a folder not read before, past the bound
            return {};
        }
        seenDirs.insert(canonical);
        --foldersLeft;
        if (const int ms = g_folderDelayMs.load())
            QThread::msleep(ms);
        if (const auto &hook = folderHook())
            hook(folder.path);

        // Names are judged first, so a subtitle, picture or .nfo costs no
        // look at the disk beyond the folder listing itself (on a network
        // drive each look is a round trip). Hidden and package checks, which
        // may ask the disk, are made only for what would be kept.
        using Named = std::pair<QString, QString>;   // name, absolute path
        std::vector<Named> files;
        std::vector<Named> dirs;
        QHash<QString, qint64> sharedNamed;   // files that may be another program's, and their sizes: looked at once sorted
        bool codeNamed = false;               // a script's or source map's file here (isCodeName())
        QSet<QString> m2ts;                   // names of the .m2ts files here (leaveOutTwins())
        QDirIterator it(folder.path, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        while (it.hasNext()) {
            if (!keepGoing())
                return {};   // stopped: don't finish a big listing on a slow drive
            it.next();
            const QFileInfo entry = it.fileInfo();
            const QString name = entry.fileName();
            if (name.startsWith(QLatin1Char('.')))
                continue;   // ".DS_Store", "._x.mp4", ".git", ...
            codeNamed = codeNamed || (isCodeName(name) && entry.isFile());
            if (hasMediaExtension(name) && entry.isFile()) {
                if (lowerSuffix(name) == QLatin1String("m2ts"))
                    m2ts.insert(name);
                if (!isHidden(entry) && !isPicked(entry)) {
                    files.emplace_back(name, entry.absoluteFilePath());
                    if (mayBeOtherAppsFile(entry))
                        sharedNamed.insert(entry.absoluteFilePath(), entry.size());
                }
            } else if (mayBeMediaInside(name) && entry.isFile()) {
                // No extension, one the app doesn't know, or a text file's:
                // a video or song saved under such a name plays all the same.
                // Past the bound, the rest aren't looked inside, and the
                // window says so.
                if (looksInsideLeft <= 0)
                    leftOut.unread = true;
                else if (!isHidden(entry) && !isPicked(entry)) {
                    --looksInsideLeft;
                    if (looksLikeMedia(entry.absoluteFilePath()))
                        files.emplace_back(name, entry.absoluteFilePath());
                }
            } else if (entry.isDir() && !isHidden(entry)
                       // An iMovie or Final Cut library is a folder full of
                       // render files, not the user's.
                       && !isAppsPackage(entry)) {
                dirs.emplace_back(name, entry.absoluteFilePath());
            }
        }
        sortByName(files);
        sortByName(dirs);
        leaveOutTwins(canonical, files, std::move(m2ts), !dirs.empty());
        leaveOutKaraokeSongs(files);
        // A spreadsheet or web page under a type name of media (budget.dif,
        // page.stm) is left out by its first bytes.
        if (!sharedNamed.isEmpty()) {
            QHash<QString, qint64> sharedNames;   // by name, with sizes
            sharedNames.reserve(sharedNamed.size());
            for (auto i = sharedNamed.cbegin(); i != sharedNamed.cend(); ++i)
                sharedNames.insert(i.key().mid(i.key().lastIndexOf(QLatin1Char('/')) + 1), i.value());
            sharedNameLooks.newFolder(folder.path, sharedNames, codeNamed);
            std::vector<Named> kept;
            kept.reserve(files.size());
            for (Named &f : files) {
                const auto shared = sharedNamed.constFind(f.second);
                const bool looked = shared != sharedNamed.constEnd();
                if (looked && !keepGoing())
                    return {};   // stopped: each look is a round trip on a slow drive
                const SharedNameLooks::Verdict verdict =
                    looked ? sharedNameLooks.look(f.second, *shared) : SharedNameLooks::Verdict::Keep;
                if (verdict == SharedNameLooks::Verdict::Keep)
                    kept.push_back(std::move(f));
                else if (verdict == SharedNameLooks::Verdict::Unread)
                    leftOut.programs = true;
            }
            files = std::move(kept);
        }

        QStringList out;
        out.reserve(qsizetype(std::min<size_t>(files.size(), size_t(std::max(left, 0)))));
        // Read through a link (the folder, or one above it), its files are
        // known by their real paths too: a CUE sheet picked by the other
        // path gives the same files (giveNamed()'s `byRealPath`).
        const QString realDir = canonical.endsWith(QLatin1Char('/')) ? canonical : canonical + QLatin1Char('/');
        const bool linked = fileKey(canonical) != fileKey(QFileInfo(folder.path).absoluteFilePath());
        const bool keyed = keepKeys || givenFolders.contains(fileKey(folder.path))
                           || (linked && givenFolders.contains(fileKey(canonical)));
        std::vector<QString> keys;   // kept once the folder is read (below)
        for (Named &f : files) {
            QString key;
            QString realKey;
            if (keyed) {
                key = fileKey(f.second);
                if (given.contains(key))   // by anything
                    continue;
                if (linked) {
                    realKey = fileKey(realDir + f.first);
                    if (given.contains(realKey))
                        continue;
                }
            }
            // Past the limit with a file that would have been added (one
            // given before wouldn't have been, above).
            if (out.size() >= left) {
                leftOut.files = true;
                break;   // the rest wouldn't play: no keys for them
            }
            if (keepKeys) {
                keys.push_back(std::move(key));
                if (!realKey.isEmpty())
                    keys.push_back(std::move(realKey));
            }
            out.append(std::move(f.second));
        }
        // Two of the folder's own files are two files, even if their names
        // differ only in case (a drive of a Mac formatted to tell case
        // apart): its keys count only for what comes after it.
        for (QString &key : keys)
            keep(key, ByFolder);
        give(std::move(out));

        std::vector<Folder> subfolders;
        if (folder.depth < kMaxFolderDepth) {
            subfolders.reserve(dirs.size());
            for (Named &d : dirs)
                subfolders.push_back({std::move(d.second), folder.depth + 1});
        } else if (!dirs.empty()) {
            leftOut.deep = true;
        }
        return subfolders;
    }
};

} // namespace

QStringList mediaNamePatterns()
{
    QStringList patterns;
    patterns.reserve(mediaExtensions().size());
    for (const QString &ext : mediaExtensions())
        patterns.append(QStringLiteral("*.") + ext);
    for (const QString &ext : playlistExtensions())
        patterns.append(QStringLiteral("*.") + ext);
    patterns.append(QStringLiteral("*.cue"));
    patterns.sort();
    return patterns;
}

namespace {

// A Linux VDR recording (VDR before 1.7, MPEG-2 packets) is a folder of
// pieces of one film, 001.vdr to 255.vdr, beside the recorder's own files
// under the same type name: index.vdr and resume.vdr (binary), info.vdr and
// marks.vdr (text), and before VDR 1.3.25 summary.vdr. Only the pieces are
// video. True for a piece's name (no folder), in any case.
bool isVdrPiece(const QString &name)
{
    if (name.size() != 7 || name.mid(3).compare(QLatin1String(".vdr"), Qt::CaseInsensitive) != 0)
        return false;
    int number = 0;
    for (qsizetype i = 0; i < 3; ++i) {
        const char16_t c = name.at(i).unicode();
        if (c < u'0' || c > u'9')
            return false;
        number = number * 10 + (c - u'0');
    }
    return number >= 1 && number <= 255;
}

// A file under VDR's type name that is not one of a recording's pieces:
// one of the recorder's own (isVdrPiece()).
bool isVdrsOwnFile(const QString &fileName)
{
    return lowerSuffix(fileName) == QLatin1String("vdr") && !isVdrPiece(baseName(fileName));
}

} // namespace

bool hasMediaExtension(const QString &fileName)
{
    if (baseName(fileName).startsWith(QLatin1String("._")))
        return false;
    return mediaExtensions().contains(lowerSuffix(fileName)) && !isVdrsOwnFile(fileName);
}

bool namesOnlyFiles(const QStringList &paths)
{
    return std::all_of(paths.cbegin(), paths.cend(), [](const QString &raw) {
        const QUrl url(raw);
        if (!url.isLocalFile() && raw.contains(QLatin1String("://")))
            return true;   // a stream: mpv opens it
        const QString path = url.isLocalFile() ? url.toLocalFile() : raw;
        if (isPlaylistFile(path))
            return false;
        return hasMediaExtension(path) || isCueSheet(path) || isKnownNonMedia(path);
    });
}

bool anyFolder(const QStringList &paths)
{
    return std::any_of(paths.cbegin(), paths.cend(), [](const QString &raw) {
        const QUrl url(raw);
        if (!url.isLocalFile() && raw.contains(QLatin1String("://")))
            return false;   // a stream
        return QFileInfo(url.isLocalFile() ? url.toLocalFile() : raw).isDir();
    });
}

bool isKnownNonMedia(const QString &fileName)
{
    // Dot files: ".DS_Store", "._name" resource-fork shadows and the like.
    if (baseName(fileName).startsWith(QLatin1Char('.')))
        return true;
    return nonMediaExtensions().contains(lowerSuffix(fileName)) || isVdrsOwnFile(fileName);
}

QStringList namedNotMedia(const QStringList &paths, const std::function<bool(const QString &path)> &isFolder,
                          const std::function<bool(const QString &path)> &isMedia)
{
    QStringList names;
    for (const QString &raw : paths) {
        const QUrl url(raw);
        if (!url.isLocalFile() && raw.contains(QLatin1String("://")))
            continue;   // a stream
        const QString path = url.isLocalFile() ? url.toLocalFile() : raw;
        const QString name = QFileInfo(path).fileName();
        if (name.startsWith(QLatin1Char('.')) || !isKnownNonMedia(name))
            continue;
        if (isFolder && isFolder(path))
            continue;   // read as a folder is: its files joined the list
        if (isMedia && mayHideMedia(name) && isMedia(path))
            continue;   // a video or song under such a name: it joined the list
        names.append(name);
    }
    return names;
}

namespace {

// An accent or other mark written as a character of its own: it doesn't
// decide the order. So too the half-width kana's voiced and semi-voiced
// marks ("ｶﾞ" is "ガ"), which Unicode counts as letters but Explorer and
// Finder both read as the marks they are.
bool isMark(QChar c)
{
    return c.category() == QChar::Mark_NonSpacing || c.unicode() == 0xff9e || c.unicode() == 0xff9f;
}

// Malayalam's fraction signs, from 1/160 to 3/16 ("൘" ... "൞", "൶" ... "൸"),
// count for nothing in the order, as Windows passes over them ("൘ Part"
// before "( Part", "൘x" with "x"). ICU puts them first among the number
// signs. Any place among the units breaks some pair the two agree on;
// passing over them breaks the fewest (none with a space or a letter after
// the sign).
bool isIgnoredSign(QChar c)
{
    const char16_t u = c.unicode();
    return (u >= 0x0d58 && u <= 0x0d5e) || (u >= 0x0d76 && u <= 0x0d78);
}

// What naturalCompare() passes over at the end of a name, as the key gives
// it no unit: a mark or an ignored sign ("x" and "X൘" differ only in text).
bool countsForNothing(QChar c)
{
    return isMark(c) || isIgnoredSign(c);
}

// The letter that `c` sorts as, the way Explorer and Finder sort names: a
// letter with accents sorts with its plain letter ("Élan" between "Echo"
// and "Fall", not after "Zoo"), case aside. Only accents come off: a
// letter whose decomposition is more than a letter and marks (a Hangul
// syllable, a ligature) stays as it is.
QChar sortLetter(QChar c)
{
    if (c.unicode() < 0x80)
        return c.toCaseFolded();
    if (c.decompositionTag() == QChar::Canonical) {
        const QString parts = c.decomposition();
        if (!parts.isEmpty() && std::all_of(parts.cbegin() + 1, parts.cend(), isMark))
            return sortLetter(parts.front());
    }
    return c.toCaseFolded();
}

// Names sort as Explorer and Finder list them, by four kinds of
// character: spaces, punctuation and symbols first, then numbers, then
// numbers written as one sign ("½", "²", "①"), then letters (and all
// else). Windows' sort tables (CompareStringEx with SORT_DIGITSASNUMBERS)
// and ICU's (which Finder's sort uses) agree on that: "_Extras", "[Bonus]"
// and "(2019) Film" before "01 Intro", "Movie 2" before "Movie2", "10 Ten"
// before "½ Time" before "Apple". Not the system's language, though: the
// order is the same on every computer.
//
// Each character outside a number is one unit of naturalSortKey(), and
// naturalCompare() compares the same units: a symbol's below every number,
// a number's below every number sign's, a number sign's below every
// letter's. (A compatibility form that stands for several characters, "‼"
// for "!!", gives one unit for each of them.)
constexpr char32_t kSymbolUnit = 2;                  // + the symbol's rank
constexpr char32_t kNumberUnit = 0x1000000;          // then the number's length and digits
constexpr char32_t kNumberSignUnit = 0x1000001;      // + the sign's numberSignRank()
constexpr char32_t kLetterUnit = 0x1010001;          // + the letter's sortLetter()
constexpr char32_t kHanUnit = kLetterUnit + 0x10000;   // + a Chinese character's code

// Letters sort by their code, all but the Chinese characters (Han), which
// Chinese, Japanese and Korean names share: Explorer and Finder both list
// them after every other letter, so Korean (Hangul, "기생충") comes before
// them, as do Yi, Javanese, the letters of Hebrew's and Arabic's
// presentation forms, and those outside the BMP (Gothic, Deseret).
// Among themselves they keep the order of their codes: Extension A, the
// main block, those outside the BMP (by their first UTF-16 unit, planes 2
// and 3), its compatibility block. Kana stay before Hangul, as Windows'
// tables put them; ICU's put Hangul first, so neither order is both
// systems'. (Measured with Windows' sort tables under Wine and with ICU's;
// see koreanNamesComeBeforeChineseAndJapanese in tst_playlist.)
bool isHan(char16_t u)
{
    return (u >= 0x3400 && u <= 0x4dbf)    // Extension A
           || (u >= 0x4e00 && u <= 0x9fff) // the main block
           || (u >= 0xd840 && u <= 0xd8bf) // planes 2 and 3 (Extension B on), first unit
           || (u >= 0xf900 && u <= 0xfaff); // compatibility characters that don't fold
}

// Japanese kana sort as one set of sounds, as Explorer and Finder list
// them: katakana with hiragana ("アニメ" before "ひらがな"), a small kana with
// its full-size one ("ッ" with "ツ"), and the half-width forms, which
// plainForm() makes katakana, with them too. A voiced kana ("が", "ガ")
// sorts with its plain one already: sortLetter() takes the mark off, and
// isMark() passes over a half-width one ("ｶﾞ"). Which name comes first when
// they tie on that is naturalTieCompare()'s to say.
//
// The iteration marks "ゝ" and "ヽ" and the prolonged sound mark "ー" sort
// just before every kana, "ゝ", then "ー", then "ヽ": Windows' tables read
// each as the kana before it (or that kana's vowel), and ICU's put them
// before all letters, in that order, so both put "ラーメン" before "ラメ"
// and "コヽロ" before "コサメ". The digraphs "ゟ" and "ヿ" sort as the kana
// they stand for, "より" and "コト" (sortUnits()), as ICU's tables do;
// Windows' put them first, so both put "ゟ" before "ら".
// (Measured with both: Windows' tables under Wine, ICU 74; see
// kanaNamesSortAsOneSetOfSounds in tst_playlist.)
constexpr char16_t kKatakanaToHiragana = 0x30a1 - 0x3041;
// Codes no letter sorts as: "〽", "〾" and "〿" are symbols, U+3040 is no
// character. They sit just below "ぁ".
constexpr char16_t kIterationMark = 0x303e;          // ゝ ゞ
constexpr char16_t kProlongedSoundMark = 0x303f;     // ー
constexpr char16_t kKatakanaIterationMark = 0x3040;  // ヽ ヾ

// The full-size hiragana that a hiragana or katakana sorts as ("ッ": "つ"),
// or the place of a mark above; any other character as it is.
char16_t kanaLetter(char16_t u)
{
    // The small katakana of the phonetic extensions block: ku, shi, su,
    // to, nu, ha, hi, fu, he, ho, mu, ra, ri, ru, re, ro.
    static constexpr char16_t kSmallExtension[16] = {
        0x304f, 0x3057, 0x3059, 0x3068, 0x306c, 0x306f, 0x3072, 0x3075,
        0x3078, 0x307b, 0x3080, 0x3089, 0x308a, 0x308b, 0x308c, 0x308d};
    if (u >= 0x31f0 && u <= 0x31ff)
        return kSmallExtension[u - 0x31f0];
    switch (u) {
    case 0x309d: case 0x309e: return kIterationMark;
    case 0x30fc: return kProlongedSoundMark;
    case 0x30fd: case 0x30fe: return kKatakanaIterationMark;
    default: break;
    }
    if (u >= 0x30a1 && u <= 0x30f6)
        u = char16_t(u - kKatakanaToHiragana);
    else if (u < 0x3041 || u > 0x3096)
        return u;
    switch (u) {
    case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049:   // ぁ ぃ ぅ ぇ ぉ
    case 0x3063: case 0x3083: case 0x3085: case 0x3087: case 0x308e:   // っ ゃ ゅ ょ ゎ
        return char16_t(u + 1);   // each one's code is one below its full-size kana's
    case 0x3095: return 0x304b;   // ゕ: か
    case 0x3096: return 0x3051;   // ゖ: け
    default: return u;
    }
}

// The katakana that a half-width kana is ("ｶ" is "カ"); any other
// character as it is.
char16_t halfWidthKana(char16_t u)
{
    if (u < 0xff66 || u > 0xff9d)
        return u;
    const QString plain = QChar(u).decomposition();
    return plain.size() == 1 ? plain.front().unicode() : u;
}

// How voiced a voicing mark is: 1 for U+3099 and the half-width "ﾞ", 2
// for U+309A and "ﾟ", 0 for any other character.
int markVoicing(char16_t u)
{
    if (u == 0x3099 || u == 0xff9e)
        return 1;
    return u == 0x309a || u == 0xff9f ? 2 : 0;
}

// Whether `u`, made katakana if half-width, is a kana or a kana mark that
// kanaLetter() places, or else a voicing mark.
bool isKanaOrVoicing(char16_t u)
{
    return (u >= 0x3041 && u <= 0x3096) || (u >= 0x3099 && u <= 0x309a) || (u >= 0x309d && u <= 0x309f)
           || (u >= 0x30a1 && u <= 0x30fa) || (u >= 0x30fc && u <= 0x30ff) || (u >= 0x31f0 && u <= 0x31ff)
           || u == 0xff9e || u == 0xff9f;
}

// How voiced the kana at s[i] is, with the voicing marks written after
// it: 0 plain ("か"), 1 voiced ("が", or "ｶﾞ", or "か" and U+3099), 2
// semi-voiced ("ぱ"). A voicing mark after no kana counts on its own.
// Moves i past the kana and its marks.
int kanaVoicing(const QString &s, qsizetype &i)
{
    const char16_t u = s.at(i).unicode();
    int voicing = markVoicing(u);
    if (voicing == 0) {
        const QString parts = QChar(u).decomposition();
        if (parts.size() == 2)
            voicing = markVoicing(parts.at(1).unicode());
    }
    for (++i; i < s.size() && markVoicing(s.at(i).unicode()) != 0; ++i)
        voicing = markVoicing(s.at(i).unicode());
    return voicing;
}

// The unit of a letter (or other character) that isn't ASCII.
char32_t letterUnit(char16_t u)
{
    if (isHan(u))
        return kHanUnit + u;
    return kLetterUnit + kanaLetter(u);
}

// The symbols of ASCII and those common in names, in an order that keeps
// every pair on which Explorer and Finder agree (each of "+<=>" after "(",
// "[", "^" and "_", curly quotes before them, say); where they don't ("_"
// is first in Finder, late in Explorer; "$" and "€" last in Finder, early
// in Explorer), character code decides. Explorer passes over the hyphen,
// the dashes and the apostrophe, so Finder alone places those. Measured
// with Windows' sort tables (under Wine) and ICU's.
constexpr char16_t kSymbolOrder[] =
    u" _-\u2013\u2014!,.:;?\u00a1\u00bf\u00b7\u2026'\"#$%&()*/@[\\]^`{|}~\u2018\u2019\u201c\u201d+<=>"
    u"\u00a3\u00a5\u00ab\u00bb\u00a7\u00a9\u00ae\u00b0\u00b6\u2022\u20ac";
constexpr size_t kListed = std::size(kSymbolOrder) - 1;

// A symbol's rank: control characters (in no file name one sees) below
// 0x21; the k-th symbol above at (k + 1) << 17; a symbol placed after it
// (below) 0x10000 + its code above that, so such symbols keep the order
// of their codes among themselves; all other symbols after the last
// listed, by their code too.
constexpr char32_t kRankStep = 1 << 17;
constexpr char32_t listedRank(size_t k) { return char32_t(k + 1) * kRankStep; }
constexpr char32_t afterListed(size_t k, char16_t u) { return listedRank(k) + 0x10000 + u; }

size_t listedIndex(char16_t u)
{
    const auto end = std::begin(kSymbolOrder) + kListed;
    return size_t(std::find(std::begin(kSymbolOrder), end, u) - std::begin(kSymbolOrder));
}

// Where a symbol that kSymbolOrder doesn't name goes: next to the one of
// its own kind there, as both Explorer and Finder put it (measured on
// 3,800 symbols with Windows' tables under Wine and with ICU's; see
// symbolsOfEveryKindSortWithTheirKin in tst_playlist):
//  - a few that both sort as a plain sign: the CJK comma and full stop
//    with "," and ".", the katakana middle dot with "·", the low quotes
//    with "’", the primes with the quotes, the broken bar after "~";
//  - other spaces after the space, dashes after "—", connectors ("‿")
//    after "_";
//  - brackets and quotes ("「", "【", "《", "‹") after the curly quotes,
//    before "+";
//  - accents written on their own ("¨", "´") after "}";
//  - other punctuation ("†", "‰", "※") after "¶";
//  - a currency sign with the listed ones (£ ¥ €) by its code: "¢" before
//    "£", "₩" between "¥" and "€", "₽" after "€";
//  - math and other symbols, arrows, shapes, emoji: after them all, by
//    their code (as "★" before "♪" before "✨" in both).
char32_t unlistedRank(char16_t u)
{
    switch (u) {
    case 0x3001: return afterListed(listedIndex(u','), u);      // 、
    case 0x3002: return afterListed(listedIndex(u'.'), u);      // 。
    case 0x30fb: return afterListed(listedIndex(u'\u00b7'), u); // ・
    case 0x201a: return afterListed(listedIndex(u'\u2019'), u); // ‚
    case 0x2032:                                               // ′
    case 0x2035: return afterListed(listedIndex(u'\u201d'), u); // ‵
    case 0x00a6: return afterListed(listedIndex(u'~'), u);      // ¦
    default: break;
    }
    switch (QChar::category(char32_t(u))) {
    case QChar::Separator_Space:
    case QChar::Separator_Line:
    case QChar::Separator_Paragraph:
        return afterListed(listedIndex(u' '), u);
    case QChar::Punctuation_Dash:
        // The hyphens ("‐", its no-break twin "‑", the Armenian "֊",
        // Canadian "᐀" and Mongolian "᠆") and the figure dash ("‒")
        // go after the hyphen-minus and before the en dash, as in both
        // ("A-B", "A‐B", "A‒B", "A–B"), by their code. All other
        // dashes ("―", "⸺", "〜") after "—".
        switch (u) {
        case 0x058a:
        case 0x1400:
        case 0x1806:
        case 0x2010:
        case 0x2011:   // as a symbol, plainForm() gives "‐"
        case 0x2012:
            return afterListed(listedIndex(u'-'), u);
        default:
            return afterListed(listedIndex(u'\u2014'), u);
        }
    case QChar::Punctuation_Connector:
        return afterListed(listedIndex(u'_'), u);
    case QChar::Punctuation_Open:
    case QChar::Punctuation_Close:
    case QChar::Punctuation_InitialQuote:
    case QChar::Punctuation_FinalQuote:
        return afterListed(listedIndex(u'\u201d'), u);
    case QChar::Symbol_Modifier:
        return afterListed(listedIndex(u'}'), u);
    case QChar::Punctuation_Other:
        return afterListed(listedIndex(u'\u00b6'), u);
    case QChar::Symbol_Currency:
        if (u < 0x00a3)
            return afterListed(listedIndex(u'>'), u);
        if (u < 0x00a5)
            return afterListed(listedIndex(u'\u00a3'), u);
        if (u < 0x20ac)
            return afterListed(listedIndex(u'\u00a5'), u);
        return afterListed(listedIndex(u'\u20ac'), u);
    default:
        return listedRank(kListed) + u;
    }
}

char32_t symbolRank(char16_t u)
{
    static const std::array<char32_t, 0x80> ascii = [] {
        std::array<char32_t, 0x80> rank{};
        for (char16_t c = 0; c < 0x80; ++c)
            rank[c] = c < 0x20 ? c : 0x7f;   // control characters; letters and digits never ask
        rank[0x7f] = 0x20;
        for (size_t k = 0; k < kListed; ++k) {
            if (kSymbolOrder[k] < 0x80)
                rank[kSymbolOrder[k]] = listedRank(k);
        }
        return rank;
    }();
    if (u < 0x80)
        return ascii[u];
    if (QChar::isSurrogate(u))   // an emoji: with the other symbols, by its code
        return listedRank(kListed) + u;
    const size_t k = listedIndex(u);
    return k < kListed ? listedRank(k) : unlistedRank(u);
}

bool isSymbolCategory(QChar::Category category)
{
    switch (category) {
    case QChar::Separator_Space:
    case QChar::Separator_Line:
    case QChar::Separator_Paragraph:
    case QChar::Other_Control:
    case QChar::Punctuation_Connector:
    case QChar::Punctuation_Dash:
    case QChar::Punctuation_Open:
    case QChar::Punctuation_Close:
    case QChar::Punctuation_InitialQuote:
    case QChar::Punctuation_FinalQuote:
    case QChar::Punctuation_Other:
    case QChar::Symbol_Math:
    case QChar::Symbol_Currency:
    case QChar::Symbol_Modifier:
    case QChar::Symbol_Other:
        return true;
    default:
        return false;
    }
}

// Whether s[i] is a space, punctuation or a symbol. A character outside the
// BMP (an emoji) is two UTF-16 units: either is looked up as the whole.
bool isSymbolAt(const QString &s, qsizetype i)
{
    const QChar c = s.at(i);
    if (c.isHighSurrogate() && i + 1 < s.size() && s.at(i + 1).isLowSurrogate())
        return isSymbolCategory(QChar::category(QChar::surrogateToUcs4(c, s.at(i + 1))));
    if (c.isLowSurrogate() && i > 0 && s.at(i - 1).isHighSurrogate())
        return isSymbolCategory(QChar::category(QChar::surrogateToUcs4(s.at(i - 1), c)));
    return isSymbolCategory(c.category());
}

// A compatibility form's plain character: "！" (full-width) is "!", "﹙"
// (small) and "︵" (vertical) are "(", "Ａ" is "A", "ｶ" (half-width) is
// "カ"; for a symbol also a form that is the same sign ("‑", the hyphen
// that doesn't break, is "‐"). Explorer and Finder both sort them as the
// plain character. Never a digit or an accent: "²" stays, as "¨" does.
QChar plainForm(QChar c, bool symbol)
{
    for (int depth = 0; depth < 4; ++depth) {
        switch (c.decompositionTag()) {
        case QChar::Wide:
        case QChar::Narrow:
        case QChar::Small:
        case QChar::Vertical:
            break;
        case QChar::Compat:
        case QChar::NoBreak:
        case QChar::Super:
        case QChar::Font:
            if (symbol)
                break;
            return c;
        default:
            return c;
        }
        const QString parts = c.decomposition();
        if (parts.size() != 1)
            return c;
        const QChar plain = parts.front();
        if (plain.isDigit() || plain.isMark() || (symbol && !isSymbolCategory(plain.category())))
            return c;
        c = plain;
    }
    return c;
}

// The characters a symbol that is a compatibility form of several sorts
// as, as Explorer and Finder sort it: "‼" as "!!", "™" as "TM", "℃" as
// "°C", "∬" as "∫∫". Empty for any other, and for a symbol that
// kSymbolOrder places itself ("…").
constexpr qsizetype kMaxUnits = 6;
QString expansion(QChar c)
{
    switch (c.decompositionTag()) {
    case QChar::Compat:
    case QChar::Super:
    case QChar::Font:
        break;
    default:
        return {};
    }
    if (listedIndex(c.unicode()) < kListed)
        return {};
    QString parts = c.decomposition();
    if (parts.size() < 2 || parts.size() > kMaxUnits)
        return {};
    for (const QChar p : std::as_const(parts)) {
        if (p.isDigit() || p.isMark() || p.isSurrogate() || !expansion(p).isEmpty())
            return {};
    }
    return parts;
}

char32_t asciiUnit(char16_t u)
{
    // Case folding only lowers A-Z.
    if (u >= u'A' && u <= u'Z')
        return kLetterUnit + u + 32;
    if (u >= u'a' && u <= u'z')
        return kLetterUnit + u;
    return kSymbolUnit + symbolRank(u);
}

// The unit of the single character c, the plain form of a symbol if
// `symbol`, or else of a letter (or other character).
char32_t unitOf(QChar c, bool symbol)
{
    const char16_t u = c.unicode();
    if (u < 0x80)
        return asciiUnit(u);
    const char16_t folded = sortLetter(c).unicode();
    if (!symbol)
        return folded < 0x80 ? asciiUnit(folded) : letterUnit(folded);
    // "≠" sorts as "=", as its accent comes off; an ASCII letter or digit
    // never stands for a symbol.
    const bool asciiAlnum = folded < 0x80 && QChar(folded).isLetterOrNumber();
    return kSymbolUnit + symbolRank(asciiAlnum ? u : folded);
}

// A number written as one sign: a fraction ("¼", "⅓"), a superscript or
// subscript ("²", "₃"), a circled, parenthesised or dotted number ("①",
// "⑴", "⒈", "❶"), and the like in other scripts ("፲", Ethiopic ten).
// Explorer and Finder both list a name led by one after the numbers and
// before the letters, and among themselves roughly by value: "¼" before
// "½" before "¹" before "②" before "⑩". Measured on each such sign of
// the BMP followed by "x" with Windows' sort tables (under Wine) and
// ICU's: the order below keeps every pair of the 19,557 on which the two
// agree. Where they don't (Windows puts "¹" before "⑴" and "⑩" after
// "⑨"; ICU, reading "⑴" as "(1)" and "⑩" as "1" "0", the other way
// round), it goes by value, as Windows does.
//
// Roman numerals written as one sign ("Ⅰ" ... "Ⅻ") too, by value, as
// Windows lists them: "Episode Ⅰ" to "Episode Ⅻ" play in order. ICU
// reads "Ⅸ" as the letters "IX", before "Ⅴ" and after "Apple"; the two
// agree only that "Ⅱ Part" comes before "Show".
//
// Not every number sign: those that Explorer or Finder file with the
// letters of their script stay letters, as before ("ᛮ", a runic numeral,
// "㊀", a circled CJK one; "〸", Hangzhou thirty, and Bamum and Khmer
// numerals, where the two differ). Malayalam's fraction signs ("൘", 1/160)
// count for nothing, as in Windows (sortUnits()).
//
// The value of a sign whose value Qt doesn't give (digitValue() is the
// value of a single digit alone, and "⑩" decomposes to "10" but "❿" to
// nothing), from Unicode's tables. `late` puts a sign after the others of
// the same value (Tibetan's half digits, as in Windows); `tier` after all
// signs of a lower one, as Windows lists them: the Bengali currency
// numerators, then "⅟", then the Roman numerals ("Ⅰ" ... "Ⅿ", "ↀ").
struct SignRun
{
    char16_t first;
    char16_t last;
    int numerator;     // of the first's value
    int denominator;
    int step;          // numerator to add for each next sign
    int late = 0;
    int tier = 0;
};
constexpr SignRun kSignValues[] = {
    {0x09f4, 0x09f9, 0, 1, 0, 0, 1},       // ৴ - ৹ Bengali currency numerators
    {0x0b72, 0x0b74, 1, 4, 1},             // ୲ - ୴ Oriya ¼ ½ ¾
    {0x0b75, 0x0b77, 1, 16, 1},            // ୵ - ୷ Oriya 1/16 1/8 3/16
    {0x0bf0, 0x0bf0, 10, 1, 0},            // ௰ ௱ ௲ Tamil 10 100 1000
    {0x0bf1, 0x0bf1, 100, 1, 0},
    {0x0bf2, 0x0bf2, 1000, 1, 0},
    {0x0c78, 0x0c78, 0, 1, 0},             // ౸ - ౾ Telugu fraction digits
    {0x0c79, 0x0c7b, 1, 1, 1},
    {0x0c7c, 0x0c7e, 1, 1, 1},
    {0x0d70, 0x0d70, 10, 1, 0},            // ൰ ൱ ൲ Malayalam 10 100 1000
    {0x0d71, 0x0d71, 100, 1, 0},
    {0x0d72, 0x0d72, 1000, 1, 0},
    {0x0d73, 0x0d75, 1, 4, 1},             // ൳ - ൵ Malayalam ¼ ½ ¾
    {0x0f2a, 0x0f32, 1, 2, 2, 1},          // ༪ - ༲ Tibetan ½ 1½ ... 8½
    {0x0f33, 0x0f33, -1, 2, 0},            // ༳ Tibetan -½
    {0x1372, 0x137a, 10, 1, 10},           // ፲ - ፺ Ethiopic 10 - 90
    {0x137b, 0x137b, 100, 1, 0},           // ፻ ፼ Ethiopic 100 10000
    {0x137c, 0x137c, 10000, 1, 0},
    {0x2160, 0x216b, 1, 1, 1, 0, 3},       // Ⅰ - Ⅻ Roman 1 - 12
    {0x216c, 0x216c, 50, 1, 0, 0, 3},      // Ⅼ Ⅽ Ⅾ Ⅿ Roman 50 100 500 1000
    {0x216d, 0x216d, 100, 1, 0, 0, 3},
    {0x216e, 0x216e, 500, 1, 0, 0, 3},
    {0x216f, 0x216f, 1000, 1, 0, 0, 3},
    {0x2170, 0x217b, 1, 1, 1, 0, 3},       // ⅰ - ⅻ
    {0x217c, 0x217c, 50, 1, 0, 0, 3},      // ⅼ ⅽ ⅾ ⅿ
    {0x217d, 0x217d, 100, 1, 0, 0, 3},
    {0x217e, 0x217e, 500, 1, 0, 0, 3},
    {0x217f, 0x217f, 1000, 1, 0, 0, 3},
    {0x2180, 0x2180, 1000, 1, 0, 0, 3},    // ↀ ↁ ↂ Roman 1000 5000 10000
    {0x2181, 0x2181, 5000, 1, 0, 0, 3},
    {0x2182, 0x2182, 10000, 1, 0, 0, 3},
    {0x2185, 0x2185, 6, 1, 0},             // ↅ ↆ Roman 6, 50
    {0x2186, 0x2186, 50, 1, 0},
    {0x2187, 0x2187, 50000, 1, 0, 0, 3},   // ↇ ↈ Roman 50000 100000
    {0x2188, 0x2188, 100000, 1, 0, 0, 3},
    {0x24eb, 0x24f4, 11, 1, 1},            // ⓫ - ⓴ 11 - 20
    {0x24fe, 0x24fe, 10, 1, 0},            // ⓾ ❿ ➉ ➓ 10
    {0x277f, 0x277f, 10, 1, 0},
    {0x2789, 0x2789, 10, 1, 0},
    {0x2793, 0x2793, 10, 1, 0},
    {0x2cfd, 0x2cfd, 1, 2, 0},             // ⳽ Coptic ½
    {0x3007, 0x3007, 0, 1, 0},             // 〇 ideographic zero
    {0x3021, 0x3029, 1, 1, 1},             // 〡 - 〩 Hangzhou 1 - 9
    {0x3248, 0x324f, 10, 1, 10},           // ㉈ - ㉏ 10 - 80 on a square
    {0xa830, 0xa832, 1, 4, 1},             // ꠰ - ꠲ North Indic ¼ ½ ¾
    {0xa833, 0xa835, 1, 16, 1},            // ꠳ - ꠵ North Indic 1/16 1/8 3/16
};

struct SignOrder
{
    int tier = -1;     // -1: not a number sign
    double value = 0;
    int late = 0;
    char16_t code = 0;
    bool operator<(const SignOrder &o) const
    {
        return std::tie(tier, value, late, code) < std::tie(o.tier, o.value, o.late, o.code);
    }
};

// Where the number sign u sorts among the others; tier -1 for any other
// character.
SignOrder signOrder(char16_t u)
{
    const QChar c(u);
    if (c.category() != QChar::Number_Other && c.category() != QChar::Number_Letter)
        return {};
    for (const SignRun &run : kSignValues) {
        if (u >= run.first && u <= run.last)
            return {run.tier, double(run.numerator + (u - run.first) * run.step) / run.denominator, run.late, u};
    }
    if (c.digitValue() >= 0)   // "²", "①", "₃", "❶", "፩"
        return {0, double(c.digitValue()), 0, u};
    switch (c.decompositionTag()) {
    case QChar::Super:
    case QChar::Sub:
    case QChar::Circle:
    case QChar::Compat:
    case QChar::Fraction:
        break;
    default:
        return {};
    }
    // "⑩" is "10", "⑴" "(1)", "⒈" "1.", "¼" "1⁄4", "⅟" "1⁄".
    QString parts = c.decomposition();
    if (parts.startsWith(u'(') && parts.endsWith(u')'))
        parts = parts.mid(1, parts.size() - 2);
    else if (parts.endsWith(u'.'))
        parts.chop(1);
    const qsizetype slash = parts.indexOf(QChar(0x2044));
    const auto number = [](QStringView digits) {
        int n = 0;
        for (const QChar d : digits) {
            if (d.unicode() < u'0' || d.unicode() > u'9' || n > 100000)
                return -1;
            n = n * 10 + (d.unicode() - u'0');
        }
        return digits.isEmpty() ? -1 : n;
    };
    if (slash < 0) {
        const int n = number(parts);
        return n < 0 ? SignOrder{} : SignOrder{0, double(n), 0, u};
    }
    const int above = number(QStringView(parts).left(slash));
    if (above < 0)
        return {};
    if (slash + 1 == parts.size())   // "⅟", after every value
        return {2, 0, 0, u};
    const int below = number(QStringView(parts).mid(slash + 1));
    return below <= 0 ? SignOrder{} : SignOrder{0, double(above) / below, 0, u};
}

// The number sign u's place among them, from 1; 0 for any other character.
char32_t numberSignRank(char16_t u)
{
    const QChar::Category category = QChar::category(char32_t(u));
    if (category != QChar::Number_Other && category != QChar::Number_Letter)
        return 0;
    // Built once: every number sign of the BMP, by code, with its place.
    static const std::vector<std::pair<char16_t, char32_t>> ranks = [] {
        std::vector<SignOrder> signs;
        for (char32_t v = 0x80; v < 0x10000; ++v) {
            const SignOrder order = signOrder(char16_t(v));
            if (order.tier >= 0)
                signs.push_back(order);
        }
        std::sort(signs.begin(), signs.end());
        std::vector<std::pair<char16_t, char32_t>> byCode;
        for (size_t k = 0; k < signs.size(); ++k)
            byCode.emplace_back(signs[k].code, char32_t(k + 1));
        std::sort(byCode.begin(), byCode.end());
        return byCode;
    }();
    const auto it = std::lower_bound(ranks.cbegin(), ranks.cend(), std::make_pair(u, char32_t(0)));
    return it != ranks.cend() && it->first == u ? it->second : 0;
}

// The units that s[i], neither a digit nor a mark, sorts as, written to
// `out`: one, or one for each character of a compatibility form of
// several ("‼"), or none for a sign that counts for nothing. Returns how
// many.
qsizetype sortUnits(const QString &s, qsizetype i, char32_t *out)
{
    const QChar c = s.at(i);
    const char16_t u = c.unicode();
    if (u < 0x80) {   // most names: plain ASCII
        out[0] = asciiUnit(u);
        return 1;
    }
    const bool symbol = isSymbolAt(s, i);
    if (c.isSurrogate()) {   // outside the BMP: an emoji, a bold "A"
        out[0] = symbol ? kSymbolUnit + symbolRank(u) : letterUnit(u);
        return 1;
    }
    if (u == 0x309f || u == 0x30ff) {   // ゟ, ヿ: as "より", "コト"
        const QString parts = c.decomposition();
        out[0] = letterUnit(parts.at(0).unicode());
        out[1] = letterUnit(parts.at(1).unicode());
        return 2;
    }
    if (!symbol) {
        if (const char32_t rank = numberSignRank(u)) {
            out[0] = kNumberSignUnit + rank;
            return 1;
        }
        // Malayalam's fraction signs: no unit (see isIgnoredSign()).
        if (isIgnoredSign(c))
            return 0;
    }
    const QChar plain = plainForm(c, symbol);
    if (symbol) {
        const QString parts = expansion(plain);
        if (!parts.isEmpty()) {
            for (qsizetype k = 0; k < parts.size(); ++k)
                out[k] = unitOf(parts.at(k), isSymbolCategory(parts.at(k).category()));
            return parts.size();
        }
    }
    out[0] = unitOf(plain, symbol);
    return 1;
}

} // namespace

int naturalCompare(const QString &a, const QString &b)
{
    qsizetype i = 0;
    qsizetype j = 0;
    while (i < a.size() && j < b.size()) {
        // Accents written as marks of their own (as macOS may store "é")
        // don't decide the order either.
        if (isMark(a.at(i))) {
            ++i;
            continue;
        }
        if (isMark(b.at(j))) {
            ++j;
            continue;
        }
        const bool da = a.at(i).isDigit();
        const bool db = b.at(j).isDigit();
        if (da && db) {
            // Compare the two numbers: skip leading zeros (a zero of any
            // script: "０" in "Ｅｐ ０１" too), then the longer run is the
            // bigger number; equal lengths compare digit by digit.
            qsizetype ei = i;
            while (ei < a.size() && a.at(ei).isDigit())
                ++ei;
            qsizetype ej = j;
            while (ej < b.size() && b.at(ej).isDigit())
                ++ej;
            qsizetype si = i;
            while (si + 1 < ei && a.at(si).digitValue() == 0)
                ++si;
            qsizetype sj = j;
            while (sj + 1 < ej && b.at(sj).digitValue() == 0)
                ++sj;
            const qsizetype la = ei - si;
            const qsizetype lb = ej - sj;
            if (la != lb)
                return la < lb ? -1 : 1;
            for (qsizetype k = 0; k < la; ++k) {
                const int ca = a.at(si + k).digitValue();
                const int cb = b.at(sj + k).digitValue();
                if (ca != cb)
                    return ca < cb ? -1 : 1;
            }
            i = ei;
            j = ej;
            continue;
        }
        // A number sorts after a space or symbol, before a number sign
        // ("½") or a letter.
        char32_t ua[kMaxUnits] = {kNumberUnit};
        char32_t ub[kMaxUnits] = {kNumberUnit};
        const qsizetype na = da ? 1 : sortUnits(a, i, ua);
        const qsizetype nb = db ? 1 : sortUnits(b, j, ub);
        if (na != 1 || nb != 1) {
            // A form of several characters ("‼", "™"), or a sign that
            // counts for nothing ("൘"): rare enough to compare the two
            // names' keys whole.
            const int byKey = naturalSortKey(a).compare(naturalSortKey(b));
            return byKey != 0 ? (byKey < 0 ? -1 : 1) : naturalTieCompare(a, b);
        }
        if (ua[0] != ub[0])
            return ua[0] < ub[0] ? -1 : 1;
        ++i;
        ++j;
    }
    // What is left of the longer name counts only if the key gives it a
    // unit: an accent or an ignored sign at the end doesn't ("X൘" and "x"
    // differ only in text, as their keys are the same).
    while (i < a.size() && countsForNothing(a.at(i)))
        ++i;
    while (j < b.size() && countsForNothing(b.at(j)))
        ++j;
    if (i < a.size())
        return 1;
    if (j < b.size())
        return -1;
    // Same "natural" value ("ep01" and "ep1", "A" and "a"): fall back to the
    // exact text so the order stays total.
    return naturalTieCompare(a, b);
}

int naturalTieCompare(const QString &a, const QString &b)
{
    // A voiced kana decides before the kind or size of kana does, as both
    // Explorer and Finder have it: "カッコウ" before "がっこう", "ボク"
    // before "ぽく", "ｶｶﾞ" before "がか". So the kana of the two names are
    // compared first by how voiced they are, in turn, then the text
    // decides. Where only the kind or size of kana differs, the code
    // decides: "あ" before "ア", as ICU's tables have it (Windows' put
    // katakana first). Names with no kana compare as plain text.
    qsizetype i = 0;
    qsizetype j = 0;
    for (;;) {
        while (i < a.size() && !isKanaOrVoicing(halfWidthKana(a.at(i).unicode())))
            ++i;
        while (j < b.size() && !isKanaOrVoicing(halfWidthKana(b.at(j).unicode())))
            ++j;
        if (i == a.size() && j == b.size())
            break;
        // Only a voicing mark after no kana ("aﾞ" against "a") can be
        // left over: the name with it is the more voiced.
        const int va = i < a.size() ? kanaVoicing(a, i) : 0;
        const int vb = j < b.size() ? kanaVoicing(b, j) : 0;
        if (va != vb)
            return va < vb ? -1 : 1;
    }
    const int byText = a.compare(b);
    return byText != 0 ? (byText < 0 ? -1 : 1) : 0;
}

bool naturalLess(const QString &a, const QString &b)
{
    return naturalCompare(a, b) < 0;
}

// The key is the name as naturalCompare() walks it, one token after another:
//  - a mark (an accent written as a character of its own) gives nothing;
//  - a run of digits gives kNumberUnit, the number's length without its
//    leading zeros (one digit at least; a zero is one of any script, "0",
//    "０" or "٠"), then each digit's value (0-9);
//  - any other character gives its sortUnits() (one, or one for each
//    character a form like "‼" stands for): a space's or symbol's are
//    below kNumberUnit, a number sign's ("½") and a letter's above it.
// Keys equal up to a token start the same kind of token, so a number's
// length meets the other number's length, a digit meets a digit, and a
// number comes after any symbol and before any number sign or letter, as in
// naturalCompare(). A name whose tokens run out first is the smaller, as
// there. Each unit is a char32_t, so a letter never meets a number's
// marker or length by accident.
std::u32string naturalSortKey(const QString &name)
{
    std::u32string key;
    key.reserve(size_t(name.size()) + 4);
    const qsizetype n = name.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = name.at(i);
        const char16_t u = c.unicode();
        // Most names are plain ASCII: no marks, and digits 0-9.
        const bool ascii = u < 0x80;
        const bool digit = ascii ? (u >= u'0' && u <= u'9') : c.isDigit();
        if (!ascii && !digit && isMark(c)) {
            ++i;
            continue;
        }
        if (digit) {
            qsizetype end = i;
            while (end < n && name.at(end).isDigit())
                ++end;
            qsizetype start = i;
            while (start + 1 < end && name.at(start).digitValue() == 0)
                ++start;
            key.push_back(kNumberUnit);
            key.push_back(char32_t(end - start));
            for (qsizetype k = start; k < end; ++k)
                key.push_back(char32_t(name.at(k).digitValue()));
            i = end;
            continue;
        }
        char32_t units[kMaxUnits];
        const qsizetype count = sortUnits(name, i, units);
        key.append(units, size_t(count));
        ++i;
    }
    return key;
}

LeftOut scanPaths(const QStringList &paths, const std::function<void(QStringList)> &deliver,
                  const std::function<bool()> &keepGoing, int limit, int maxFolders)
{
    Scan scan{deliver, keepGoing, {}, {}, limit, maxFolders, {}, {}, {}, {}, {}, false, {}, {}};
    // The files picked by name (all of an album's files selected and
    // dropped, say): a playlist or CUE sheet picked with them doesn't play
    // them twice (Scan::playlist(), Scan::cueIsForPicked()). Only those
    // that play: a cover picture or subtitle beside them plays nothing.
    // And the folders picked: a CUE sheet picked with the folder of its
    // files doesn't play them twice either (Scan::cueIsForPickedFolder()).
    // Looked up only when a playlist or CUE sheet was picked too.
    const auto localInfo = [](const QString &raw) {
        const QUrl url(raw);
        return QFileInfo(url.isLocalFile() ? url.toLocalFile() : raw);
    };
    const bool listPicked = std::any_of(paths.cbegin(), paths.cend(), [](const QString &raw) {
        return isPlaylistFile(raw) || isCueSheet(raw);
    });
    if (listPicked) {
        for (const QString &raw : paths) {
            const QFileInfo info = localInfo(raw);
            if (info.isDir())
                scan.pickFolder(info);
            else if (info.isFile() && !isPlaylistFile(info.fileName()) && !isCueSheet(info.fileName())
                     && !isKnownNonMedia(info.fileName()))
                scan.pick(info);
        }
    }
    // Karaoke pictures picked (.cdg): by their names alone, no look at the
    // disk unless their song is picked with them (Scan::isSongOfPickedPictures()).
    for (const QString &raw : paths) {
        if (isKaraokePictures(raw)) {
            const QString path = localInfo(raw).absoluteFilePath();
            scan.pickedPictures.insert(karaokeKey(path), path);
        }
    }
    for (qsizetype i = 0; i < paths.size(); ++i) {
        // Past the limit the picks that follow are still looked at, adding
        // nothing, until one would have added a file (see Scan::over()).
        if (scan.over() || !keepGoing())
            break;
        scan.readingLastPick = i + 1 == paths.size();
        scan.named(paths.at(i), 0);
    }
    return scan.leftOut;
}

QStringList expandPaths(const QStringList &paths, int limit, int maxFolders, LeftOut *leftOut)
{
    QStringList out;
    const LeftOut cut = scanPaths(
        paths, [&out](QStringList files) { out += files; }, [] { return true; }, limit, maxFolders);
    if (leftOut)
        *leftOut = cut;
    return out;
}

void setScanLimitsForTests(int files, int folders)
{
    g_scanFilesForTests.store(files);
    g_scanFoldersForTests.store(folders);
}

int scanFileLimit()
{
    const int n = g_scanFilesForTests.load();
    return n > 0 ? n : kMaxFiles;
}

int scanFolderLimit()
{
    const int n = g_scanFoldersForTests.load();
    return n > 0 ? n : kMaxFolders;
}

void setFolderDelayForTests(int ms)
{
    g_folderDelayMs.store(ms);
}

void setFolderHookForTests(std::function<void(const QString &folder)> hook)
{
    folderHook() = std::move(hook);
}

void setHandOverHookForTests(std::function<void(const QStringList &files)> hook)
{
    handOverHook() = std::move(hook);
}

void setHiddenCheckForTests(std::function<bool(const QFileInfo &entry)> isHidden)
{
    hiddenCheck() = std::move(isHidden);
}

void setDiskLookHookForTests(std::function<void(const QString &path)> hook)
{
    diskLookHook() = std::move(hook);
}

void setSharedNameLookHookForTests(std::function<void(const QString &path)> hook)
{
    sharedNameLookHook() = std::move(hook);
}

QStringList orderDroppedItems(const QStringList &paths)
{
    enum class Kind { File, Folder, Other };   // the order the groups play in
    struct Item
    {
        QString entry;   // as given
        Kind kind;
        QString name;    // file or folder name (the text for Other): the sort key
        QString path;    // absolute path (the text for Other): breaks ties
    };
    QList<Item> items;
    items.reserve(paths.size());
    for (const QString &raw : paths) {
        if (raw.isEmpty())
            continue;
        const QUrl url(raw);
        const QFileInfo info(url.isLocalFile() ? url.toLocalFile() : raw);
        if (info.isFile())
            items.append({raw, Kind::File, info.fileName(), info.absoluteFilePath()});
        else if (info.isDir())
            items.append({raw, Kind::Folder, QDir(info.absoluteFilePath()).dirName(), info.absoluteFilePath()});
        else
            items.append({raw, Kind::Other, raw, raw});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        const int byName = naturalCompare(a.name, b.name);
        if (byName != 0)
            return byName < 0;
        const int byPath = naturalCompare(a.path, b.path);
        return byPath != 0 ? byPath < 0 : a.entry < b.entry;
    });
    QStringList out;
    out.reserve(items.size());
    for (const Item &item : items)
        out.append(item.entry);
    return out;
}

bool hasVideoExtension(const QString &fileName)
{
    return hasMediaExtension(fileName) && mediaExtensions(true).contains(lowerSuffix(fileName));
}

bool isKaraokePictures(const QString &fileName)
{
    return lowerSuffix(fileName) == QLatin1String("cdg");
}

const QStringList &karaokeSongExtensions()
{
    static const QStringList &list = *new QStringList{   // never destroyed, as above
        "mp3", "ogg", "wav", "flac", "m4a", "opus", "wma", "aac"};
    return list;
}

QHash<QString, QString> karaokeSongsByName(const QStringList &names)
{
    QHash<QString, QString> songs;
    QHash<QString, int> ranks;
    for (const QString &name : names) {
        const int rank = karaokeSongRank(name);
        if (rank < 0)
            continue;
        const QString stem = karaokeStem(name);
        if (stem.isEmpty())
            continue;
        auto best = ranks.find(stem);
        // The same choice whatever the listing's order: by type name, then
        // by the name's text ("Song.MP3" before "Song.mp3", two files on a
        // drive that tells case apart).
        if (best == ranks.end()) {
            ranks.insert(stem, rank);
            songs.insert(stem, name);
        } else if (rank < *best || (rank == *best && name < songs.value(stem))) {
            *best = rank;
            songs.insert(stem, name);
        }
    }
    return songs;
}

QString karaokeSongAmong(const QString &picturesName, const QStringList &names)
{
    const QString stem = karaokeStem(picturesName);
    return stem.isEmpty() ? QString() : karaokeSongsByName(names).value(stem);
}

QString karaokeSongBeside(const QString &picturesPath)
{
    if (!isKaraokePictures(picturesPath))
        return {};
    // The folder as written, so the song is spelled as the pictures were
    // (a Windows long path with its prefix and backslashes too).
    const qsizetype slash = std::max(picturesPath.lastIndexOf(QLatin1Char('/')),
                                     picturesPath.lastIndexOf(QLatin1Char('\\')));
    if (slash < 0)
        return {};
    const QString folder = picturesPath.left(slash + 1);
    const QString name = picturesPath.mid(slash + 1);
    const QString stem = name.left(name.lastIndexOf(QLatin1Char('.')));
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // One look per type name, in karaokeSongAmong()'s order: these drives
    // find "TRACK 01.Mp3" by "Track 01.mp3" (fileKey()), and hold one of
    // the two, so the first found is the one the folder's list leaves out.
    // A whole karaoke folder holds thousands of files, and on a network
    // drive its listing takes long.
    for (const QString &ext : karaokeSongExtensions()) {
        const QString path = folder + stem + QLatin1Char('.') + ext;
        if (QFileInfo(path).isFile())
            return path;
    }
#endif
    // A drive that tells case apart can hold "track 01.mp3" beside "Track
    // 01.wav": the listing tells which karaokeSongAmong() chooses, as the
    // folder's list does. (On the drives above, a name in another Unicode
    // form, which no look found.)
    QStringList names;
    QDirIterator it(folder, QDir::Files);
    while (it.hasNext())
        names.append(it.nextFileInfo().fileName());
    const QString chosen = karaokeSongAmong(name, names);
    return chosen.isEmpty() ? QString() : folder + chosen;
}

namespace {

// An SD camcorder's .MOD (JVC Everio, Panasonic, Canon, 2005-2010) is an
// MPEG-2 program stream, a video, under the type name of tracker music
// (ProTracker .mod, sound alone). Its first bytes tell them apart: a
// program stream starts with a pack header, 00 00 01 BA; a module starts
// with its title. Only a .mod is read, and never one that is only in the
// cloud (CloudFiles.h): reading it would fetch the whole file first. Such a
// .mod is left out, as before this look.
bool isCamcorderMod(const QFileInfo &info)
{
    if (lowerSuffix(info.fileName()) != QLatin1String("mod")
        || cloudfiles::isCloudOnly(info.absoluteFilePath()))
        return false;
    QFile f(info.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return false;
    return f.read(4) == QByteArray::fromRawData("\x00\x00\x01\xBA", 4);
}

bool isVideoFile(const QFileInfo &info)
{
    return hasVideoExtension(info.fileName()) || isCamcorderMod(info);
}

} // namespace

QStringList videosBeside(const QString &file)
{
    const QFileInfo info(file);
    if (!info.isFile() || !isVideoFile(info))
        return {file};
    // A spreadsheet opened under a video's type name (budget.dif) brings
    // no videos with it.
    const OtherAppsLook openedLook = lookAtOpenedFile(info);
    if (openedLook == OtherAppsLook::OtherApps)
        return {file};
    const QDir dir = info.absoluteDir();
    QStringList names{info.fileName()};
    QSet<QString> sharedNamed;   // names of files that may be another program's
    const QFileInfoList entries = dir.entryInfoList(QDir::Files, QDir::NoSort);
    for (const QFileInfo &entry : entries) {
        // `file` itself is there already, spelled the way it was given (which
        // may differ in case from the folder's listing).
        if (entry.fileName().startsWith(QLatin1Char('.')) || !isVideoFile(entry) || isHidden(entry)
            || (entry.fileName().compare(info.fileName(), Qt::CaseInsensitive) == 0 && entry == info))
            continue;
        names.append(entry.fileName());
        if (mayBeOtherAppsFile(entry))
            sharedNamed.insert(entry.fileName());
    }
    std::sort(names.begin(), names.end(), naturalLess);
    // A spreadsheet or a material under a video's type name is left out
    // by its first bytes, looked at in the order of the names. The opened
    // video waits for these reads, so they are fewer than a drop's.
    SharedNameLooks sharedNameLooks{kMaxSharedNameLooksBeside};
    // The opened one, read above and media, counts as one read of its
    // shape: past the reads, a numbered stream behind many small programs'
    // files of other names is then judged by it, not by those files.
    if (openedLook == OtherAppsLook::NotOtherApps)
        sharedNameLooks.openedMedia(info.fileName());
    QStringList files;
    for (const QString &name : std::as_const(names)) {
        const QString path = name == info.fileName() ? file : dir.absoluteFilePath(name);
        if (sharedNamed.contains(name) && sharedNameLooks.look(path) != SharedNameLooks::Verdict::Keep)
            continue;
        files.append(path);
    }
    return files;
}

namespace {

// Never destroyed, as a reading thread may outlive static objects.
std::mutex &sizesLock()
{
    static std::mutex &m = *new std::mutex;
    return m;
}
QHash<QString, qint64> &sizes()   // under sizesLock()
{
    static QHash<QString, qint64> &s = *new QHash<QString, qint64>;
    return s;
}

} // namespace

QStringList biggestFirst(const QStringList &files)
{
    // On a network drive each look at one file is a round trip to the
    // server; a folder's listing has all its sizes at once. So a folder with
    // many of the files is listed.
    constexpr int kListFrom = 16;
    const auto localPath = [](const QString &file) {
        const QUrl url(file);
        return url.isLocalFile() ? url.toLocalFile() : file;
    };
    const auto folderOf = [](const QString &path) { return path.left(path.lastIndexOf(QLatin1Char('/')) + 1); };
    QHash<QString, int> inFolder;
    for (const QString &file : files)
        ++inFolder[folderOf(localPath(file))];
    QHash<QString, qint64> listed;
    for (auto it = inFolder.cbegin(); it != inFolder.cend(); ++it) {
        if (it.value() < kListFrom || it.key().contains(QLatin1String("://")))
            continue;
        const QFileInfoList entries = QDir(it.key()).entryInfoList(QDir::Files | QDir::Hidden, QDir::NoSort);
        for (const QFileInfo &entry : entries)
            listed.insert(it.key() + entry.fileName(), entry.size());
    }

    std::vector<std::pair<qint64, QString>> sized;
    sized.reserve(size_t(files.size()));
    for (const QString &file : files) {
        const QString path = localPath(file);
        qint64 size = listed.value(path, -1);
        if (size < 0 && !path.contains(QLatin1String("://"))) {
            const QFileInfo info(path);
            size = info.isFile() ? info.size() : -1;
        }
        sized.emplace_back(size, file);
    }
    {
        const std::lock_guard<std::mutex> lock(sizesLock());
        for (const auto &entry : sized)
            sizes().insert(entry.second, entry.first);
    }
    std::stable_sort(sized.begin(), sized.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QStringList out;
    out.reserve(files.size());
    for (const auto &entry : sized)
        out.append(entry.second);
    return out;
}

int sameSizeCompare(const QString &a, const QString &b)
{
    const auto split = [](const QString &file) {
        const QUrl url(file);
        const QString path = url.isLocalFile() ? url.toLocalFile() : file;
        const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
        return std::make_pair(path.left(slash + 1), path.mid(slash + 1));
    };
    const auto [folderA, nameA] = split(a);
    const auto [folderB, nameB] = split(b);
    if (folderA != folderB) {
        const int byFolder = naturalCompare(folderA, folderB);
        if (byFolder != 0)
            return byFolder;
    }
    return naturalCompare(nameA, nameB);
}

qint64 knownSize(const QString &path)
{
    const std::lock_guard<std::mutex> lock(sizesLock());
    return sizes().value(path, -1);
}

} // namespace media
