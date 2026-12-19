#include "MediaSniff.h"

#include "player/CloudFiles.h"

#include <QFile>

#include <cstring>

namespace media {

namespace {

bool at(const QByteArray &head, qsizetype offset, const char *magic, qsizetype length)
{
    return head.size() >= offset + length && std::memcmp(head.constData() + offset, magic, size_t(length)) == 0;
}

bool at(const QByteArray &head, qsizetype offset, const char *magic)
{
    return at(head, offset, magic, qsizetype(std::strlen(magic)));
}

unsigned byte(const QByteArray &head, qsizetype i)
{
    return i < head.size() ? unsigned(static_cast<unsigned char>(head.at(i))) : 0u;
}

// FLV's header as FFmpeg's flvdec.c probes it (probe(), the same in
// FFmpeg 6.1, 8.0 and its master of 17 December 2026): "FLV", a version
// below 5 (every encoder writes 1, but FFmpeg reads 0 to 4 alike), then
// at byte 5 a 32-bit big-endian data offset whose first byte is 0, past
// the 9-byte header. The offset, or -1 if `head` doesn't start so.
qint64 flvDataOffset(const QByteArray &head)
{
    if (head.size() < 9 || !at(head, 0, "FLV") || byte(head, 3) >= 5 || byte(head, 5) != 0)
        return -1;
    const qint64 offset = qint64((byte(head, 6) << 16) | (byte(head, 7) << 8) | byte(head, 8));
    return offset > 8 ? offset : -1;
}

// How much of a file mpv hands FFmpeg to probe at most
// (demux_lavf.c's PROBE_BUF_SIZE): FFmpeg's FLV probe wants 100 bytes
// past the data offset within it.
constexpr qint64 kMpvProbeBytes = 10 * 1024 * 1024;

// D-Cinema sound's block at `offset` (FFmpeg's dauddec.c): its size,
// big-endian, then two bytes (FFmpeg's muxer writes 80 10), then that many
// bytes of 24-bit 5.1 PCM: a whole number of 18-byte frames. The block's
// size, or 0 if the four bytes there aren't such a header (or, with
// `mark` not 0, their last two aren't `mark`, the first block's).
int daudBlockAt(const QByteArray &head, qsizetype offset, unsigned mark)
{
    if (head.size() < offset + 4)
        return 0;
    const int length = int((byte(head, offset) << 8) | byte(head, offset + 1));
    if (length == 0 || length % 18 != 0)
        return 0;
    if (mark && ((byte(head, offset + 2) << 8) | byte(head, offset + 3)) != mark)
        return 0;
    return length;
}

// Raw G.722 at 64 kbit/s (FFmpeg's g722dec.c): a byte for each pair of
// samples, the high band's 2-bit code in its top bits and the low band's
// 6-bit code below. The low band's quantizer has 60 levels, and no
// encoder writes the four codes 0 to 3 (ITU-T G.722's tables; FFmpeg's
// and spandsp's encoders), whatever the sound: tones, noise, silence or
// clipping. In random or compressed bytes (a split archive's part) one
// byte in 16 has them. True if `bytes` has some, and at most one in 256
// has them: room for a damaged byte or two, none for an archive's.
bool fitsG722(const QByteArray &bytes)
{
    if (bytes.isEmpty())
        return false;
    qsizetype unused = 0;
    for (const char c : bytes) {
        if ((static_cast<unsigned char>(c) & 0x3f) < 4)
            ++unused;
    }
    return unused * 256 <= bytes.size();
}

// How many stretches of kProvedNameSniffBytes raw G.722 (.722) is read
// in, its head and evenly further in (laterBlocksProveMedia()): a split
// archive's part that is a raw film's or a screenshot's bytes can fit the
// codes in long flat stretches (a colour whose bytes all have low codes of
// 4 or more), but not everywhere. Of 1 to 8 MB parts of raw test pictures
// (testsrc2 and SMPTE bars, 640x360 YUV 4:2:0), 4 stretches kept 190 in
// 3,000, 16 kept 10, 32 kept none: 47 kB read, once a file.
constexpr int kG722Stretches = 32;

// Text in ASCII through all of `head`: letters, digits, punctuation, tabs
// and line ends, no byte past 0x7f. Raw G.722 never is: each byte's top
// two bits are the high band's code, and its silence and steady tones are
// bytes past 0x7f (F8, FA, FB...), which isPlainText() takes for a code
// page's letters.
bool isAsciiText(const QByteArray &head)
{
    for (const char c : head) {
        const unsigned u = static_cast<unsigned char>(c);
        if (u < 0x09 || (u > 0x0d && u < 0x20) || u > 0x7e)
            return false;
    }
    return !head.isEmpty();
}

// ISO base media (MP4, MOV, M4A, 3GP): its first box is "ftyp", naming
// the file's brand. HEIC and AVIF photos are built the same way, and only
// their brand tells them from a video. QuickTime files from before "ftyp"
// start with another box of their own.
bool isIsoMedia(const QByteArray &head)
{
    if (at(head, 4, "ftyp"))
        return head.size() >= 12 && !isPictureBrand(head.mid(8, 4));
    for (const char *box : {"moov", "mdat", "wide", "free", "skip", "pnot"}) {
        if (!at(head, 4, box))
            continue;
        // A box's size: 1 (a 64-bit size follows) or at least its own 8 bytes.
        const quint32 size = (byte(head, 0) << 24) | (byte(head, 1) << 16) | (byte(head, 2) << 8) | byte(head, 3);
        return size == 1 || size >= 8;
    }
    return false;
}

// Text, as people write it: nothing but letters, digits, punctuation, tabs
// and line ends in its first `length` bytes (64 unless asked). Every format
// looked for here has a byte of another kind there (a size, a version, a
// count), so a note that happens to start "caffeine", "MAC address" or
// "Get free tickets" is no song or film.
bool isPlainText(const QByteArray &head, qsizetype length = 64)
{
    for (qsizetype i = 0; i < std::min<qsizetype>(head.size(), length); ++i) {
        const unsigned c = byte(head, i);
        if (c < 0x09 || (c > 0x0d && c < 0x20) || c == 0x7f)
            return false;
    }
    return true;
}

// Text in UTF-16 with its byte-order mark (Windows' "Unicode" text, as
// Notepad and some web editors save): the code units after the mark are
// text by isPlainText()'s rule, or letters past ASCII.
bool isUtf16Text(const QByteArray &head)
{
    const bool little = at(head, 0, "\xff\xfe", 2);
    if (!little && !at(head, 0, "\xfe\xff", 2))
        return false;
    const qsizetype end = std::min<qsizetype>(head.size(), 64) & ~qsizetype(1);
    if (end < 4)
        return false;
    for (qsizetype i = 2; i < end; i += 2) {
        const unsigned unit = little ? (byte(head, i + 1) << 8) | byte(head, i) : (byte(head, i) << 8) | byte(head, i + 1);
        if (unit < 0x09 || (unit > 0x0d && unit < 0x20) || unit == 0x7f)
            return false;
    }
    return true;
}

// A ProTracker-family song's tag, at byte 1080 after its title, 31 sample
// headers, length and order list: "M.K." and its kin from other trackers
// ("FLT4", "8CHN", "16CH"...). With the song's length (1 to 128 orders) at
// byte 950, as a tracker writes it. A song may start with 64 bytes of text
// (a title and a first sample's name with no padding, a looped sample, a
// fine-tune), so its tag tells it from a text file that starts the same.
bool hasTrackerTag(const QByteArray &head)
{
    if (head.size() < 1084 || byte(head, 950) < 1 || byte(head, 950) > 128)
        return false;
    for (const char *tag : {"M.K.", "M!K!", "M&K!", "N.T.", "FLT4", "FLT8", "EXO4", "EXO8", "CD61", "CD81", "OKTA",
                            "OCTA", "FA04", "FA06", "FA08", "FEST", "NSMS", "LARD", "PATT"}) {
        if (at(head, 1080, tag))
            return true;
    }
    const auto digit = [&](qsizetype i) { return byte(head, i) >= '0' && byte(head, i) <= '9'; };
    return (digit(1080) && at(head, 1081, "CHN"))                                    // "6CHN"
           || (digit(1080) && digit(1081) && (at(head, 1082, "CH") || at(head, 1082, "CN")))   // "16CH"
           || (at(head, 1080, "TDZ") && digit(1083));
}

// One MPEG audio frame header (MP3, MP2, MP1) at `i`: its length in bytes,
// 0 if there is none.
int mpegAudioFrame(const QByteArray &head, qsizetype i, unsigned *key)
{
    const unsigned b1 = byte(head, i + 1), b2 = byte(head, i + 2);
    if (head.size() < i + 4 || byte(head, i) != 0xff || (b1 & 0xe0) != 0xe0)
        return 0;
    const unsigned version = (b1 >> 3) & 3;   // 0: MPEG 2.5, 2: MPEG 2, 3: MPEG 1
    const unsigned layer = (b1 >> 1) & 3;     // 1: III, 2: II, 3: I
    const unsigned rateIndex = b2 >> 4;
    const unsigned freqIndex = (b2 >> 2) & 3;
    if (version == 1 || layer == 0 || rateIndex == 0 || rateIndex == 15 || freqIndex == 3)
        return 0;
    static const int kbps[2][3][15] = {
        // MPEG 1: layer I, II, III
        {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
         {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
         {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}},
        // MPEG 2 and 2.5
        {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}},
    };
    static const int hz[3] = {44100, 48000, 32000};
    const bool mpeg1 = version == 3;
    const int bitrate = kbps[mpeg1 ? 0 : 1][3 - layer][rateIndex] * 1000;
    const int rate = hz[freqIndex] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
    const int padding = (b2 >> 1) & 1;
    int length = 0;
    if (layer == 3)
        length = (12 * bitrate / rate + padding) * 4;
    else if (layer == 1 && !mpeg1)
        length = 72 * bitrate / rate + padding;
    else
        length = 144 * bitrate / rate + padding;
    *key = (b1 << 8) | (b2 & 0x0c);   // version, layer, sample rate: the same in every frame
    return length;
}

// An AAC frame in an ADTS header at `i`: its length in bytes, 0 if none.
int adtsFrame(const QByteArray &head, qsizetype i, unsigned *key)
{
    const unsigned b1 = byte(head, i + 1), b2 = byte(head, i + 2);
    if (head.size() < i + 7 || byte(head, i) != 0xff || (b1 & 0xf6) != 0xf0 || ((b2 >> 2) & 0x0f) > 12)
        return 0;
    *key = (b1 << 8) | (b2 & 0xfc);
    return int(((byte(head, i + 3) & 3) << 11) | (byte(head, i + 4) << 3) | (byte(head, i + 5) >> 5));
}

// Frames of MP3 or AAC with no tag before them: one frame is two bytes of
// pattern any file can hold, so the next must start where the first ends,
// alike, and the one after that too where the head reaches it.
bool isFramedAudio(const QByteArray &head, int (*frame)(const QByteArray &, qsizetype, unsigned *))
{
    unsigned first = 0;
    const int length = frame(head, 0, &first);
    if (length < 7)
        return false;
    qsizetype next = length;
    for (int seen = 1; seen < 3; ++seen) {
        if (next + 7 > head.size())   // too near the end of the head for a header
            return seen >= 2;
        unsigned key = 0;
        const int more = frame(head, next, &key);
        if (more < 7 || key != first)
            return false;
        next += more;
    }
    return true;
}

// MPEG transport stream packets, 188 bytes each (TV recordings, .ts), or
// 192 with a 4-byte time before each (Blu-ray and AVCHD .m2ts).
bool isTransportStream(const QByteArray &head)
{
    for (const auto &[start, packet] : {std::pair<int, int>{0, 188}, {4, 192}}) {
        if (head.size() > start + 2 * packet && byte(head, start) == 0x47 && byte(head, start + packet) == 0x47
            && byte(head, start + 2 * packet) == 0x47)
            return true;
    }
    return false;
}

// Raw H.264 or HEVC from a security camera or dashcam: a start code, then
// the stream's first unit (its settings, or an access unit delimiter).
bool isRawVideoStream(const QByteArray &head)
{
    if (!at(head, 0, "\x00\x00\x00\x01", 4) || head.size() < 6)
        return false;
    const unsigned nal = byte(head, 4);
    if ((nal & 0x80) == 0 && ((nal & 0x1f) == 7 || (nal & 0x1f) == 9))
        return true;   // H.264: sequence parameter set, access unit delimiter
    const unsigned hevcType = (nal >> 1) & 0x3f;
    return (nal & 0x80) == 0 && byte(head, 5) == 0x01 && (hevcType == 32 || hevcType == 35);   // HEVC: VPS, AUD
}

} // namespace

bool isPictureBrand(const QByteArray &brand)
{
    static const char *const pictures[] = {"heic", "heix", "hevc", "hevx", "heim", "heis", "mif1",
                                           "msf1", "avif", "avis", "avci", "crx ", "jpx ", "jp2 "};
    for (const char *picture : pictures) {
        if (brand == QByteArray(picture))
            return true;
    }
    return false;
}

bool looksLikeMediaHead(const QByteArray &head)
{
    if (head.size() < 12 || isPlainText(head))
        return false;
    if (isIsoMedia(head))
        return true;
    if (at(head, 0, "\x1a\x45\xdf\xa3", 4))   // Matroska, WebM
        return true;
    if (at(head, 0, "RIFF")) {
        for (const char *form : {"AVI ", "AVIX", "WAVE", "CDXA"}) {   // CDXA: a Video CD's AVSEQ01.DAT
            if (at(head, 8, form))
                return true;
        }
        return false;   // WebP pictures, Windows cursors, and more
    }
    if ((at(head, 0, "RF64") || at(head, 0, "BW64")) && at(head, 8, "WAVE"))
        return true;
    if (at(head, 0, "FORM") && (at(head, 8, "AIFF") || at(head, 8, "AIFC")))
        return true;
    if (at(head, 0, "FRM8") && at(head, 12, "DSD "))   // DSDIFF
        return true;
    if (at(head, 0, "ID3") && byte(head, 3) >= 2 && byte(head, 3) <= 4)   // an MP3 (or AAC) with tags first
        return true;
    for (const char *magic : {"OggS", "fLaC", "FLV\x01", ".RMF", "wvpk", "MAC ", "TTA1", "MPCK", "MP+", "caff",
                              ".snd", "#!AMR", "DSD ", "DKIF"}) {
        if (at(head, 0, magic))
            return true;
    }
    // Windows Media (ASF): WMV, WMA
    if (at(head, 0, "\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c", 16))
        return true;
    // MPEG program stream (DVD, VOB, .mpg) and MPEG video
    if (at(head, 0, "\x00\x00\x01\xba", 4) || at(head, 0, "\x00\x00\x01\xb3", 4))
        return true;
    // DV from a camcorder tape: its first block's header
    if (at(head, 0, "\x1f\x07\x00", 3) && (byte(head, 3) == 0x3f || byte(head, 3) == 0xbf))
        return true;
    return isTransportStream(head) || isRawVideoStream(head) || isFramedAudio(head, mpegAudioFrame)
           || isFramedAudio(head, adtsFrame);
}

bool looksLikeOtherAppsHead(const QByteArray &head)
{
    if (head.isEmpty())
        return false;
    if (isUtf16Text(head))
        return true;
    // Text through all of the head, not only its first 64 bytes: a tracker
    // song can start with a title and an instrument's name, but has bytes
    // of another kind before its first kilobyte ends (a sample's length, an
    // unused sample's zeros, its order list, its first pattern), and if it
    // doesn't, its tag still tells. (Soundtracker's 15-sample songs have no
    // tag, but can't start with text: their first instrument's fine-tune,
    // byte 44, is zero.)
    if (isPlainText(head))
        return isPlainText(head, head.size()) && !hasTrackerTag(head);
    // ZIP: a local file header, or an empty archive's end record
    if (at(head, 0, "PK\x03\x04", 4) || at(head, 0, "PK\x05\x06", 4))
        return true;
    // Java's serialized objects (a .ser a Java program saved)
    if (at(head, 0, "\xac\xed\x00\x05", 4))
        return true;
    // An Office compound file (Microsoft Project's .mpp, old Office files)
    return at(head, 0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8);
}

bool isProvedByItsHead(const QString &suffix)
{
    static const char *const names[] = {"imf", "ice", "dsm", "wsd", "sf", "sbc", "msbc", "rsd", "pvf", "rso", "ads",
                                        "med", "psm", "j2b", "dmf", "mt2", "mdl", "ams", "sfx", "stp", "dtm", "plm",
                                        "act", "adt", "rec", "cpk", "amf", "fc", "smod", "vpk", "mca", "svs",
                                        "musx", "pdv", "stx", "way", "sdx", "302", "daud", "722",
                                        "iff", "svx", "wve", "smf", "mac", "cba", "etx", "fmt", "ftm", "fst", "lsf",
                                        "ps", "wmp", "fxm", "rmd", "nsa", "fla", "sfd", "anx", "smv", "str", "ulw",
                                        "amb", "mjp", "xmd", "dvd", "mv", "movie", "imx", "pcm", "nsp", "adp",
                                        "paf", "m1s", "mpm", "sdv", "lmp4", "tps", "cdda", "qta", "swa"};
    for (const char *name : names) {
        if (suffix == QLatin1String(name))
            return true;
    }
    return false;
}

bool headProvesMedia(const QString &suffix, const QByteArray &head)
{
    if (!isProvedByItsHead(suffix))
        return true;
    // Imago Orpheus (libopenmpt's Load_imf.cpp): "IM10" after the title,
    // counts and tempo. id Software's music, far more common under the
    // name, is AdLib events from its first byte, and neither engine plays it.
    if (suffix == QLatin1String("imf"))
        return at(head, 60, "IM10");
    // Ice Tracker and SoundTracker 2.6 (Load_ice.cpp): a tag after the
    // 31 samples and the order list. ZeroC's and Icestudio's are text.
    if (suffix == QLatin1String("ice"))
        return at(head, 1464, "IT10") || at(head, 1464, "MTN\0", 4);
    // DSIK (Load_dsm.cpp): RIFF "DSMF", or "DSMF" first; Dynamic Studio's
    // "DSm\x1a". Visual C++ 6's macros are text.
    if (suffix == QLatin1String("dsm"))
        return (at(head, 0, "RIFF") && at(head, 8, "DSMF")) || at(head, 0, "DSMF") || at(head, 0, "DSm\x1a");
    // WSD (FFmpeg's wsddec.c). PlantUML's diagrams are text.
    if (suffix == QLatin1String("wsd"))
        return at(head, 0, "1bit");
    // IRCAM: the magics of FFmpeg's ircamdec.c table, either way round
    // (64 a3 04 00 is none of them, and FFmpeg refuses it). Java's
    // signature files (META-INF/CERT.SF) are text, NeXT's sound ".snd".
    if (suffix == QLatin1String("sf")) {
        for (const char *magic : {"\x00\x01\xa3\x64", "\x00\x02\xa3\x64", "\x00\x03\xa3\x64", "\x00\x04\xa3\x64",
                                  "\x64\xa3\x01\x00", "\x64\xa3\x02\x00", "\x64\xa3\x03\x00"}) {
            if (at(head, 0, magic, 4))
                return true;
        }
        return false;
    }
    // Raw SBC and mSBC, as FFmpeg's parser (sbc_parser.c) finds a frame:
    // SBC's sync byte, or mSBC's and two zero bytes. A capture that keeps
    // its radio's H2 framing (01 08, 01 38...) plays nothing. Space
    // Engineers' .sbc are XML.
    if (suffix == QLatin1String("sbc") || suffix == QLatin1String("msbc"))
        return byte(head, 0) == 0x9c || (byte(head, 0) == 0xad && head.size() >= 3 && byte(head, 1) == 0 && byte(head, 2) == 0);
    // Radical's RSD (FFmpeg's rsd.c): "RSD" and a version from 2 to 6.
    if (suffix == QLatin1String("rsd"))
        return at(head, 0, "RSD") && byte(head, 3) >= '2' && byte(head, 3) <= '6';
    // PVF (FFmpeg's pvfdec.c): "PVF1" and a line end.
    if (suffix == QLatin1String("pvf"))
        return at(head, 0, "PVF1\n");
    // PlayStation 2 sound (FFmpeg's ads.c): "SShd", and "SSbd" where its
    // header ends. Ada's package specs are text.
    if (suffix == QLatin1String("ads"))
        return at(head, 0, "SShd") && at(head, 32, "SSbd");
    // Trackers, by the marks libopenmpt's loaders check first. Under these
    // names come Quake's and Half-Life's models and Simulink's (.mdl), STEP
    // CAD parts (.stp), terrain models (.dtm), DefleMask's songs (.dmf),
    // self-extracting archives' modules and games' sound banks (.sfx).
    // OctaMED (Load_med.cpp): "MMD0" to "MMD3".
    if (suffix == QLatin1String("med"))
        return at(head, 0, "MMD") && byte(head, 3) >= '0' && byte(head, 3) <= '3';
    // Epic MegaGames MASI (Load_psm.cpp): "PSM " and "FILE", or PSM16's
    // "PSM\xfe".
    if (suffix == QLatin1String("psm"))
        return (at(head, 0, "PSM ") && at(head, 8, "FILE")) || at(head, 0, "PSM\xfe");
    // Jazz Jackrabbit 2 (load_j2b.cpp): "MUSE" and DE AD BE AF or DE AD BA BE,
    // or the RIFF AM and AMFF songs it packs.
    if (suffix == QLatin1String("j2b"))
        return (at(head, 0, "MUSE") && (at(head, 4, "\xde\xad\xbe\xaf", 4) || at(head, 4, "\xde\xad\xba\xbe", 4)))
               || (at(head, 0, "RIFF") && (at(head, 8, "AM  ") || at(head, 8, "AMFF")));
    // X-Tracker (Load_dmf.cpp): "DDMF". DefleMask's songs are zlib streams.
    if (suffix == QLatin1String("dmf"))
        return at(head, 0, "DDMF");
    // MadTracker 2 (Load_mt2.cpp): "MT20".
    if (suffix == QLatin1String("mt2"))
        return at(head, 0, "MT20");
    // Digitrakker (Load_mdl.cpp): "DMDL". Quake's models start "IDPO",
    // Half-Life's "IDST", Simulink's are text.
    if (suffix == QLatin1String("mdl"))
        return at(head, 0, "DMDL");
    // Extreme's Tracker (Load_ams.cpp): "Extreme" and version 1.x; Velvet
    // Studio: "AMShdr\x1a".
    if (suffix == QLatin1String("ams"))
        return (at(head, 0, "Extreme") && byte(head, 8) == 1) || at(head, 0, "AMShdr\x1a");
    // SoundFX (Load_sfx.cpp): "SONG" after 15 sample sizes, or "SO31"
    // after 31.
    if (suffix == QLatin1String("sfx"))
        return at(head, 60, "SONG") || at(head, 124, "SO31");
    // SoundTracker Pro II (Load_stp.cpp): "STP3". STEP parts are text.
    if (suffix == QLatin1String("stp"))
        return at(head, 0, "STP3");
    // Digital Tracker (Load_dtm.cpp): "D.T.".
    if (suffix == QLatin1String("dtm"))
        return at(head, 0, "D.T.");
    // Disorder Tracker 2 (Load_plm.cpp): "PLM\x1a".
    if (suffix == QLatin1String("plm"))
        return at(head, 0, "PLM\x1a");
    // ACT voice recordings (FFmpeg's act.c): a RIFF WAVE with a 16-byte
    // "fmt " chunk, zeros from byte 44 to 255, 0x84 at 256 and zeros from
    // 264 to 511. Photoshop's colour tables are 768 or 772 bytes of colours.
    if (suffix == QLatin1String("act")) {
        if (head.size() < 512 || !at(head, 0, "RIFF") || !at(head, 8, "WAVE") || !at(head, 16, "\x10\0\0\0", 4)
            || byte(head, 256) != 0x84)
            return false;
        for (int i = 44; i < 512; ++i) {
            if ((i < 256 || i >= 264) && byte(head, i) != 0)
                return false;
        }
        return true;
    }
    // Raw AAC (ADTS) as Windows names it: an ADTS frame's sync (12 one
    // bits, layer 0), or an ID3 tag before it. Advantage Database's tables
    // start with their header.
    if (suffix == QLatin1String("adt"))
        return at(head, 0, "ID3") || (byte(head, 0) == 0xff && (byte(head, 1) & 0xf6) == 0xf0);
    // Video recorders' .rec: Topfield's header ("TFrc", a zero at byte 6,
    // as VLC's ts.c checks), or an MPEG transport stream from its first
    // byte, in 188-byte packets or 192-byte ones (a time stamp before each).
    if (suffix == QLatin1String("rec")) {
        if (at(head, 0, "TFrc") && head.size() > 6 && byte(head, 6) == 0)
            return true;
        return (byte(head, 0) == 0x47 && byte(head, 188) == 0x47 && byte(head, 376) == 0x47)
               || (byte(head, 4) == 0x47 && byte(head, 196) == 0x47 && byte(head, 388) == 0x47);
    }
    // Sega FILM (FFmpeg's segafilm.c): "FILM", then "FDSC" where its header
    // says. CRI's game archives start "CPK ".
    if (suffix == QLatin1String("cpk"))
        return at(head, 0, "FILM") && head.size() >= 20 && at(head, 16, "FDSC");
    // DSMI's AMF (libopenmpt's Load_amf.cpp): "AMF" and a version (1, or 8
    // to 14), its "DMF" form (10 to 14), or ASYLUM's. 3D printers' AMF is
    // XML, or a zip of it.
    if (suffix == QLatin1String("amf")) {
        const int version = byte(head, 3);
        return (at(head, 0, "AMF") && (version == 1 || (version >= 8 && version <= 14)))
               || (at(head, 0, "DMF") && version >= 10 && version <= 14) || at(head, 0, "ASYLUM Music Format V1.0");
    }
    // Future Composer (libopenmpt's Load_fc.cpp): "SMOD" (1.0 to 1.3) or
    // "FC14". Fortran's submodules are gzip files; SELinux's file contexts
    // are text.
    if (suffix == QLatin1String("fc") || suffix == QLatin1String("smod"))
        return at(head, 0, "SMOD") || at(head, 0, "FC14");
    // Sony's VPK (FFmpeg's vpk.c): " KPV". Valve's game archives start
    // 34 12 AA 55, their numbered parts with whatever they hold.
    if (suffix == QLatin1String("vpk"))
        return at(head, 0, " KPV");
    // Capcom's MCA (FFmpeg's mca.c): "MADP" and a version up to 5. Minecraft's
    // region files start with a table of their chunks' offsets.
    if (suffix == QLatin1String("mca"))
        return at(head, 0, "MADP") && byte(head, 4) <= 5 && byte(head, 5) == 0;
    // Square's SVS (FFmpeg's svs.c): "SVS", a zero and a pitch. Aperio's
    // microscope slide scans are TIFF files.
    if (suffix == QLatin1String("svs"))
        return at(head, 0, "SVS\0", 4) && head.size() >= 32
               && (byte(head, 16) | byte(head, 17) | byte(head, 18) | byte(head, 19));
    // Eurocom's MUSX (FFmpeg's musx.c): "MUSX" and a version it reads (4,
    // 5, 6, 10 or 201, little-endian at 8). Finale's scores are ZIP files.
    if (suffix == QLatin1String("musx")) {
        const quint32 version = byte(head, 8) | (byte(head, 9) << 8) | (byte(head, 10) << 16) | (byte(head, 11) << 24);
        return at(head, 0, "MUSX") && head.size() >= 12
               && (version == 4 || version == 5 || version == 6 || version == 10 || version == 201);
    }
    // Panic's Playdate video (FFmpeg's pdvdec.c): "Playdate VID". Other
    // programs' .pdv files (most start "BMDT") have heads of their own.
    if (suffix == QLatin1String("pdv"))
        return at(head, 0, "Playdate VID");
    // Scream Tracker Music Interface Kit (libopenmpt's Load_stm.cpp): S3M's
    // "SCRM" at 60. Other programs' .stx files (templates, tax forms, mail)
    // don't have it.
    if (suffix == QLatin1String("stx"))
        return at(head, 60, "SCRM");
    // Marble's WADY (FFmpeg's wady.c): "WADY", a zero, a scale, one or two
    // channels. GPS programs' waypoint lists (.way) are text.
    if (suffix == QLatin1String("way"))
        return at(head, 0, "WADY") && head.size() >= 8 && byte(head, 4) == 0 && byte(head, 5) != 0
               && (byte(head, 6) == 1 || byte(head, 6) == 2) && byte(head, 7) == 0;
    // Sample Dump eXchange (FFmpeg's sdxdec.c): "SDX:". Other programs'
    // .sdx files (indexes, sandboxes, documents) have heads of their own.
    if (suffix == QLatin1String("sdx"))
        return at(head, 0, "SDX:");
    // D-Cinema sound (FFmpeg's dauddec.c, which takes any file by this
    // name): blocks of 24-bit 5.1 PCM, each after its size (big-endian) and
    // two more bytes. The first block's size here; the blocks after it,
    // past the first bytes, laterBlocksProveMedia().
    if (suffix == QLatin1String("302") || suffix == QLatin1String("daud"))
        return daudBlockAt(head, 0, 0) > 0;
    // Raw G.722 (FFmpeg's g722 reader takes any file by this name): no
    // header at all, so its codes (fitsG722()), here and further in
    // (laterBlocksProveMedia()); and no text in ASCII, in which only "@ABC"
    // make the codes it never writes (not looksLikeOtherAppsHead(): a call
    // that starts quiet is text to that).
    if (suffix == QLatin1String("722"))
        return fitsG722(head) && !isAsciiText(head);
    // Amiga sound (FFmpeg's iff.c): an IFF "FORM" of 8SVX, 16SV or MAUD.
    // The other forms under these names are pictures (ILBM, Maya's FOR4
    // renders, which FFmpeg reads as a one-frame video or not at all),
    // animations and documents; Simple Voxels' models (.svx) are ZIP files.
    if (suffix == QLatin1String("iff") || suffix == QLatin1String("svx"))
        return at(head, 0, "FORM") && (at(head, 8, "8SVX") || at(head, 8, "16SV") || at(head, 8, "MAUD"));
    // Psion's voice notes (FFmpeg's wvedec.c): "ALawSoundFile**", a zero,
    // 0F 10, then after the sample count 00 00 00 01 and six zeros.
    // Wondershare's video editing projects have heads of their own.
    if (suffix == QLatin1String("wve"))
        return at(head, 0, "ALawSoundFile**\0\x0f\x10", 18) && at(head, 22, "\0\0\0\x01\0\0\0\0\0\0", 10);
    // A Standard MIDI File (the app's synthesizer, player/MidiStream.h):
    // "MThd". StarMath's formulas (StarOffice) have heads of their own.
    if (suffix == QLatin1String("smf"))
        return at(head, 0, "MThd");
    // Monkey's Audio (FFmpeg's ape.c): "MAC " and a version FFmpeg reads,
    // 3.80 to 3.99. MacPaint's pictures have heads of their own.
    if (suffix == QLatin1String("mac")) {
        const unsigned version = byte(head, 4) | byte(head, 5) << 8;
        return at(head, 0, "MAC ") && version >= 3800 && version <= 3990;
    }
    // Tracker songs, as libopenmpt checks them: Chuck Biscuits and Black
    // Artist's "CBA", F9, then 1A after the title (comic books packed with
    // ACE say "**ACE**"); EasyTrax's "EASYTRAX 1.0", 01 00 (Setext's text
    // is text); FM Tracker's "FMTracker", 01 01; Face The Music's "FTMN"
    // and version 3 (FamiTracker's songs say "FamiTracker Module", and
    // neither engine reads them).
    if (suffix == QLatin1String("cba"))
        return at(head, 0, "CBA\xf9") && at(head, 36, "\x1a", 1);
    if (suffix == QLatin1String("etx"))
        return at(head, 0, "EASYTRAX 1.0\x01\0", 14);
    if (suffix == QLatin1String("fmt"))
        return at(head, 0, "FMTracker\x01\x01");
    if (suffix == QLatin1String("ftm"))
        return at(head, 0, "FTMN\x03", 5);
    // ProTracker's modules under libopenmpt's other name for them (its
    // Load_mod.cpp): ProTracker's tag or one of its kin's at 1080, after
    // the song's length at 950 (hasTrackerTag()). FL Studio's plugin states
    // start "FLhd".
    if (suffix == QLatin1String("fst"))
        return hasTrackerTag(head);
    // NetShow's streaming ASF under its own name (.lsf): ASF's header
    // object, its whole GUID, as FFmpeg's asfdec_f.c probes it. IBM
    // Spectrum LSF's job scripts are text.
    // Windows Media under Media Player Classic's name (.wmp) too: Windows
    // Media Photo's pictures (JPEG XR) start "II" BC.
    if (suffix == QLatin1String("lsf") || suffix == QLatin1String("wmp"))
        return at(head, 0, "\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c", 16);
    // Flash Video under JavaFX's name (.fxm): FLV's header as FFmpeg's
    // flvdec.c probes it (flvDataOffset()), any version FFmpeg takes, 0 to
    // 4; and 100 bytes past its data offset (laterBlocksProveMedia()).
    // Fuxoft's ZX Spectrum AY music starts "FXSM" and its load address
    // (Fuxoft's own fxmasm.lua writes and checks it), and neither engine
    // reads it.
    if (suffix == QLatin1String("fxm"))
        return flvDataOffset(head) > 0;
    // An MPEG program stream under VLC's name (.ps): a pack header's start
    // code, 00 00 01 BA, then the MPEG-2 pack's marker bits ('01') or
    // MPEG-1's ('0010'), as FFmpeg's mpeg.c reads the pack. PostScript
    // starts "%!", Encapsulated PostScript with a binary header C5 D0 D3 C6.
    // Sega's Sofdec films under MPC-BE's name for them (.sfd) the same:
    // MPEG-1 system streams. FontForge's fonts start "SplineFontDB:". And
    // DVD-flavoured program streams under FFmpeg's name for them (.dvd).
    // QuickTime Player's and Windows Media Player's names for MPEG (.m1s,
    // .mpm) the same, or MPEG video alone: its sequence header's start
    // code, 00 00 01 B3, as FFmpeg's mpegvideodec.c looks for it. Mach3's
    // CNC macros (.m1s) are text; Max Payne's mod packages (.mpm) start
    // "RAS".
    if (suffix == QLatin1String("ps") || suffix == QLatin1String("sfd") || suffix == QLatin1String("dvd")
        || suffix == QLatin1String("m1s") || suffix == QLatin1String("mpm"))
        return (at(head, 0, "\x00\x00\x01\xba", 4) && head.size() > 4
                && ((uchar(head[4]) & 0xc0) == 0x40 || (uchar(head[4]) & 0xf0) == 0x20))
               || ((suffix == QLatin1String("m1s") || suffix == QLatin1String("mpm"))
                   && at(head, 0, "\x00\x00\x01\xb3", 4));
    // RealMedia under mpv's other name for it (.rmd): ".RMF" or ".RMP"
    // and two zeros, or RealAudio 1.0's ".ra" FD, as FFmpeg's rmdec.c
    // probes them. R Markdown's notebooks are text, most starting "---".
    if (suffix == QLatin1String("rmd"))
        return ((at(head, 0, ".RMF\0\0", 6) || at(head, 0, ".RMP\0\0", 6)) || at(head, 0, ".ra\xfd", 4));
    // Nullsoft Streaming Audio (.nsa): NSV's file header "NSVf", or a
    // stream that starts with a sync chunk, "NSVs", as FFmpeg's nsvdec.c
    // probes them. NScripter's and ONScripter's game archives start with
    // their count of files.
    if (suffix == QLatin1String("nsa"))
        return at(head, 0, "NSVf", 4) || at(head, 0, "NSVs", 4);
    // FLAC under Nero's and some rippers' name (.fla): "fLaC", or an ID3v2
    // tag before it (a version from 2 to 4), as FFmpeg skips the tag before
    // its flacdec.c probes. Flash's and Animate's projects are Office
    // compound files (D0 CF 11 E0) or ZIP files ("PK").
    if (suffix == QLatin1String("fla"))
        return at(head, 0, "fLaC", 4)
               || (at(head, 0, "ID3", 3) && head.size() >= 10 && uchar(head[3]) >= 2 && uchar(head[3]) <= 4);
    // Annodex (.anx): Ogg, its first page "OggS", version 0 and header
    // flags of 7 or less, as FFmpeg's oggdec.c probes it. HotDocs' answer
    // files and IBM i2 Analyst's Notebook's charts under the name are XML.
    if (suffix == QLatin1String("anx"))
        return at(head, 0, "OggS\0", 5) && head.size() > 5 && byte(head, 5) <= 7;
    // SigmaTel's Motion Video (.smv): a WAV first, "RIFF" and "WAVE" at
    // byte 8, as FFmpeg's wavdec.c probes it (its pictures follow the WAV's
    // data). NIST Smokeview's fire simulations and NuSMV's models are text.
    if (suffix == QLatin1String("smv"))
        return at(head, 0, "RIFF", 4) && at(head, 8, "WAVE", 4);
    // Sega's Dreamcast streams (.str): "Sega Stream" at byte 213, after
    // the header's counts, as FFmpeg's dcstr.c probes them. The many other
    // programs' .str files (string tables, text or binary, and PlayStation
    // films of CD sectors, which FFmpeg reads but no sample here proves)
    // have no such mark there.
    if (suffix == QLatin1String("str"))
        return head.size() >= 224 && at(head, 213, "Sega Stream", 11);
    // Sun's audio under Apple's name for µ-law sound (.ulw): ".snd", as
    // FFmpeg's au.c probes it. Raw µ-law with no header has no rate to play
    // it at, and nothing that tells it from any other bytes.
    if (suffix == QLatin1String("ulw"))
        return at(head, 0, ".snd", 4);
    // Ambisonic B-format sound (.amb): a WAV, as FFmpeg's wavdec.c probes
    // it: "RIFF" or "RIFX" with "WAVE" at byte 8, or, past 4 GB, "RF64" or
    // "BW64" with "WAVE" and its "ds64" chunk at 12. Synthesizers' preset
    // banks and renderers' lighting caches under the name are no WAV.
    if (suffix == QLatin1String("amb")) {
        if (head.size() <= 32 || !at(head, 8, "WAVE", 4))
            return false;
        return at(head, 0, "RIFF", 4) || at(head, 0, "RIFX", 4)
               || ((at(head, 0, "RF64", 4) || at(head, 0, "BW64", 4)) && at(head, 12, "ds64", 4));
    }
    // Raw Motion JPEG under MPlayerX's name (.mjp): a JPEG's start of image
    // and the marker after it, FF D8 FF, as the player reads it
    // (localstreams::isRawMotionJpeg()). Plug-in packages under the name
    // are XML or INI text.
    if (suffix == QLatin1String("mjp"))
        return at(head, 0, "\xff\xd8\xff", 3);
    // Konami's XMD (FFmpeg's xmd.c probes it so): "xmd", 1 or 2 channels,
    // a rate and a data size that aren't 0. Games' data files and disc
    // images under the name have no such head.
    if (suffix == QLatin1String("xmd"))
        return head.size() >= 10 && at(head, 0, "xmd", 3) && (byte(head, 3) == 1 || byte(head, 3) == 2)
               && (byte(head, 4) | byte(head, 5)) != 0
               && (byte(head, 6) | byte(head, 7) | byte(head, 8) | byte(head, 9)) != 0;
    // Silicon Graphics' movies (.mv, .movie), as FFmpeg's mvdec.c probes
    // them: "MOVI" and a version below 3.
    if (suffix == QLatin1String("mv") || suffix == QLatin1String("movie"))
        return head.size() >= 6 && at(head, 0, "MOVI") && byte(head, 4) == 0 && byte(head, 5) < 3;
    // Simbiosis Interactive's IMAX films (.imx), as FFmpeg's imx.c probes
    // them: "IMAX", a frame count and a rate that aren't 0, then 02 01.
    if (suffix == QLatin1String("imx"))
        return at(head, 0, "IMAX") && (byte(head, 4) | byte(head, 5) | byte(head, 6) | byte(head, 7)) != 0
               && (byte(head, 8) | byte(head, 9)) != 0 && at(head, 10, "\x02\x01", 2);
    // High Voltage Software's ALP (.pcm), as FFmpeg's alp.c probes it:
    // "ALP ", a header of 8 or 12 bytes, "ADPCM" and its zero. Raw sound
    // with no header has no rate to play it at.
    if (suffix == QLatin1String("pcm"))
        return at(head, 0, "ALP ") && (byte(head, 4) == 8 || byte(head, 4) == 12)
               && at(head, 5, "\0\0\0", 3) && at(head, 8, "ADPCM\0", 6);
    // Computerized Speech Lab's speech files (.nsp), as FFmpeg's nspdec.c
    // probes them: "FORMDS16". Nintendo Switch's packages start "PFS0".
    if (suffix == QLatin1String("nsp"))
        return at(head, 0, "FORMDS16");
    // Xilam's DERF (.adp), as FFmpeg's derf.c probes it: "DERF" and 1 or 2
    // channels. GameCube's .adp has no header.
    if (suffix == QLatin1String("adp"))
        return at(head, 0, "DERF") && (byte(head, 4) == 1 || byte(head, 4) == 2) && at(head, 5, "\0\0\0", 3);
    // Ensoniq PARIS under its other name (.paf, as .fap), as FFmpeg's
    // epafdec.c probes it: "fap " with 1 (little-endian) at byte 8, or
    // " paf" with 0 (big-endian), a zero at 4, and a rate and a channel
    // count that aren't 0. Personal Ancestral File's family trees are a
    // database of their own.
    if (suffix == QLatin1String("paf")) {
        const bool little = at(head, 0, "fap ") && at(head, 8, "\x01\0\0\0", 4);
        const bool big = at(head, 0, " paf") && at(head, 8, "\0\0\0\0", 4);
        return (little || big) && at(head, 4, "\0\0\0\0", 4) && head.size() >= 24
               && (byte(head, 12) | byte(head, 13) | byte(head, 14) | byte(head, 15)) != 0
               && (byte(head, 20) | byte(head, 21) | byte(head, 22) | byte(head, 23)) != 0;
    }
    // 3GPP under Apple's name for it (.sdv) and MP4 under GOM Player's and
    // PotPlayer's (.lmp4): ISO base media, its first box "ftyp" with a
    // brand that isn't a photo's (isIsoMedia(), which also takes the boxes
    // QuickTime files from before "ftyp" start with; no 3GPP or MP4 file
    // does). LibreOffice's gallery views under .sdv are OLE2 files.
    if (suffix == QLatin1String("sdv") || suffix == QLatin1String("lmp4"))
        return at(head, 4, "ftyp") && isIsoMedia(head);
    // MPEG-TS under K-Lite's and Media Player Classic's name (.tps): three
    // packets' sync bytes, 188 or 192 bytes apart (isTransportStream()), as
    // for a TV recording's .ts. Clarion's TopSpeed databases ("tOpS" at
    // byte 14), Topcon receivers' logs, TexturePacker's projects and
    // Tinn-R's scripts under the name hold no such packets.
    if (suffix == QLatin1String("tps"))
        return isTransportStream(head);
    // Apple's QuickTime audio (.qta): Voice Memos' recordings start with
    // "ftyp" and the brand "qt  " (isIsoMedia()). A "qtar" archive is tar.
    if (suffix == QLatin1String("qta"))
        return at(head, 4, "ftyp") && isIsoMedia(head);
    // MP3 under QuickTime's name for Shockwave Audio (.swa): an ID3v2 tag,
    // or MPEG audio frames from the start (isFramedAudio()), or Director's
    // own head, 00 00 01 40 00 00 00 03, with MPEG audio frames after it
    // (searched for: where its head ends isn't documented). ACDSee's,
    // Scrapbook Factory's and a GPS guidance program's files under the
    // name are neither; Director's head with no frames after it is no
    // sound either engine can play.
    if (suffix == QLatin1String("swa")) {
        if ((at(head, 0, "ID3") && head.size() >= 10 && byte(head, 3) >= 2 && byte(head, 3) <= 4)
            || isFramedAudio(head, mpegAudioFrame))
            return true;
        if (!at(head, 0, "\x00\x00\x01\x40\x00\x00\x00\x03", 8))
            return false;
        for (qsizetype i = 8; i + 4 <= head.size(); ++i) {
            if (byte(head, i) == 0xff && isFramedAudio(head.mid(i), mpegAudioFrame))
                return true;
        }
        return false;
    }
    // AIFF under QuickTime's and iTunes' name for an audio CD's tracks
    // (.cdda): "FORM", then "AIFF" or "AIFC" at byte 8, as FFmpeg's
    // aiffdec.c probes it.
    if (suffix == QLatin1String("cdda"))
        return at(head, 0, "FORM") && (at(head, 8, "AIFF") || at(head, 8, "AIFC"));
    // Lego Mindstorms' RSO (FFmpeg's rso.c): 01 00, 8-bit PCM (01 01, its
    // ADPCM, FFmpeg refuses). Nintendo's game modules start with zeros.
    return at(head, 0, "\x01\x00", 2) && head.size() >= 8;
}

bool laterBlocksProveMedia(const QString &suffix, QIODevice &file)
{
    if (suffix == QLatin1String("722")) {
        // Raw G.722 (.722): its codes (fitsG722()) in kG722Stretches - 1
        // more stretches, evenly spread from the head to the end. A split
        // archive's part can start in a stretch of bytes that fits by
        // chance (a disk image's FF padding, a raw film's flat colour);
        // its compressed, zeroed or other-coloured bytes further in don't.
        const qint64 size = file.size();
        for (int stretch = 1; stretch < kG722Stretches; ++stretch) {
            if (!file.seek(size * stretch / kG722Stretches))
                return false;
            if (!fitsG722(file.read(kProvedNameSniffBytes)))
                return false;
        }
        return true;
    }
    // Flash Video (.fxm): FFmpeg's FLV probe also wants more than 100
    // bytes past the data offset in what it probes: the whole file, up to
    // the 10 MB mpv hands it. A header with nothing after it, or an offset
    // past where mpv probes, FFmpeg doesn't open.
    if (suffix == QLatin1String("fxm")) {
        if (!file.seek(0))
            return false;
        const qint64 offset = flvDataOffset(file.read(9));
        return offset > 0 && offset + 100 < qMin(file.size(), kMpvProbeBytes);
    }
    // D-Cinema sound (.302, .daud: FFmpeg's one reader takes both names):
    // a chain of blocks from the start, each size a whole number of 5.1
    // frames of 24 bits (18 bytes), each pair of bytes after it the same
    // as the first block's. A part of a split archive named .302 (the
    // 302nd piece that 7-Zip, HJSplit and the like cut a download into),
    // or random bytes under either name, has no head of its own: by chance
    // its first size may fit (1 in 18), but not the next ones. The first
    // few blocks, or all of a shorter file, are read: one seek and 4 bytes
    // each.
    if (suffix != QLatin1String("302") && suffix != QLatin1String("daud"))
        return true;
    const qint64 size = file.size();
    qint64 pos = 0;
    int blocks = 0;
    unsigned mark = 0;
    while (blocks < 4 && pos + 4 <= size) {
        if (!file.seek(pos))
            return false;
        const QByteArray header = file.read(4);
        const int length = daudBlockAt(header, 0, blocks ? mark : 0);
        if (length <= 0)
            return false;
        mark = (byte(header, 2) << 8) | byte(header, 3);
        pos += 4 + length;
        ++blocks;
    }
    // Two blocks or more; or one, the whole file.
    return blocks >= 2 || (blocks == 1 && pos == size);
}

OtherAppsLook lookForOtherApps(const QString &path)
{
    if (cloudfiles::isCloudOnly(path))   // a read would download all of it first
        return OtherAppsLook::Unread;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return OtherAppsLook::Unread;
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    const QString suffix = dot > slash + 1 ? path.mid(dot + 1).toLower() : QString();
    const bool proved = isProvedByItsHead(suffix);
    const QByteArray head = file.read(proved ? kProvedNameSniffBytes : kOtherAppsSniffBytes);
    if (head.isEmpty())
        return OtherAppsLook::Unread;   // nothing to tell by (or a read that failed)
    if (proved)
        return headProvesMedia(suffix, head) && laterBlocksProveMedia(suffix, file) ? OtherAppsLook::NotOtherApps
                                                                                   : OtherAppsLook::OtherApps;
    return looksLikeOtherAppsHead(head) ? OtherAppsLook::OtherApps : OtherAppsLook::NotOtherApps;
}

bool looksLikeOtherAppsFile(const QString &path)
{
    return lookForOtherApps(path) == OtherAppsLook::OtherApps;
}

bool looksLikeMedia(const QString &path)
{
    // Only in the cloud (iCloud Drive, OneDrive): reading its first bytes
    // would download all of it, and wait. Not looked inside: such a file is
    // judged by its name, as before.
    if (cloudfiles::isCloudOnly(path))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    return looksLikeMediaHead(file.read(kSniffBytes));
}

} // namespace media
