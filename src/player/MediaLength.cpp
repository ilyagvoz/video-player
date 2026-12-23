#include "MediaLength.h"

#include "player/CloudFiles.h"
#include "playlist/MediaSniff.h"

#include <QFile>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <cstring>

#include <array>
#include <atomic>
#include <limits>
#include <numeric>
#include <optional>
#include <vector>

namespace medialength {

namespace {
std::atomic<int> g_scanPauseUs{0};
} // namespace

void setScanPauseForTests(int microseconds)
{
    g_scanPauseUs.store(microseconds);
}

void pauseForTests()
{
    if (const int pause = g_scanPauseUs.load(std::memory_order_relaxed); pause > 0)
        QThread::usleep(pause);
}

namespace {
std::atomic<void (*)(const QString &)> g_openedHook{nullptr};
} // namespace

void setOpenedHookForTests(void (*hook)(const QString &path))
{
    g_openedHook.store(hook);
}

namespace {

// A file's bytes for a count of its length, read a window at a time with
// QFile::read(), never mapped. A mapping's pages are read only when they
// are first looked at, and where the file has been cut shorter meanwhile (a
// camera that starts its recording again under the same name, another file
// copied over it) looking at one that is gone crashes the app (SIGBUS on
// Linux and macOS). A read that comes up short instead just says so: cut().
//
// size() is what the file held when it was opened: what a camera that still
// records it writes after that isn't looked at (mpv's own length grows past
// the count as it reads on: MpvPlayer).
class FileBytes
{
public:
    // A window, read at once. 64 KB: a whole file from the disk cache counts
    // nearly as fast as through a mapping (0.25 s a GB, where a mapping took
    // 0.14 s; 256 KB and 1 MB were no faster), and the 256 looks of
    // estimateMotionJpeg() read little past what they search.
    static constexpr qint64 kWindow = 64 * 1024;

    // `window`: less for a count that jumps over most of the file (scanAvi()
    // reads only each chunk's header).
    explicit FileBytes(const QString &path, qint64 window = kWindow)
        : m_file(path)
        , m_window(window)
    {
    }

    // Opens the file and takes its size; then calls the test hook
    // (setOpenedHookForTests()), for a count (`count`), not for a look at
    // part of the file (countRawPictureStarts()).
    bool open(bool count = true)
    {
        if (!m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
            return false;
        m_size = m_file.size();
        if (const auto hook = g_openedHook.load(); hook && count)
            hook(m_file.fileName());
        return true;
    }

    qint64 size() const { return m_size; }

    // True once a read came up short: the file holds fewer bytes than
    // size() now (or could not be read). What was counted is then no
    // count of anything, and the count gives nothing.
    bool cut() const { return m_cut; }

    // cut(), or the file holds fewer bytes than size() now: asked at the
    // end of a count, as a cut in bytes that no read reached (an estimate's
    // or an AVI chunk's, past what is looked at) shows in no read.
    bool cutNow()
    {
        if (!m_cut && m_file.size() < m_size)
            m_cut = true;
        return m_cut;
    }

    // The `n` bytes at `pos`, valid until the next call; with them, the
    // bytes after them up to the end of the window (until()). Null if they
    // lie past size(), or the file no longer holds them (cut()).
    const uchar *at(qint64 pos, qint64 n)
    {
        if (m_cut || pos < 0 || n < 0 || pos > m_size - n)
            return nullptr;
        if (pos < m_at || pos + n > m_at + m_length) {
            const qint64 want = std::min(m_size - pos, std::max(n, m_window));
            m_buffer.resize(size_t(want));
            m_at = pos;
            m_length = 0;
            if (!m_file.seek(pos)) {
                m_cut = true;
                return nullptr;
            }
            while (m_length < want) {
                const qint64 got = m_file.read(reinterpret_cast<char *>(m_buffer.data()) + m_length,
                                               want - m_length);
                if (got <= 0)
                    break;
                m_length += got;
            }
            // Short of what size() says is there: the file was cut shorter.
            if (m_length < want) {
                m_length = 0;
                m_cut = true;
                return nullptr;
            }
        }
        return m_buffer.data() + (pos - m_at);
    }

    // Where the window that at() last read ends.
    qint64 until() const { return m_at + m_length; }

private:
    QFile m_file;
    qint64 m_window;
    qint64 m_size = 0;
    std::vector<uchar> m_buffer;
    qint64 m_at = 0;
    qint64 m_length = 0;
    bool m_cut = false;
};

// Bitrates in kbit/s by [MPEG-1?][layer 1..3][index].
constexpr std::array<std::array<std::array<int, 16>, 3>, 2> kBitrates{{
    // MPEG-2 and 2.5
    {{{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0},
      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}}},
    // MPEG-1
    {{{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0},
      {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0},
      {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}}},
}};

struct Frame {
    int bytes = 0;
    int samples = 0;
    int sampleRate = 0;
};

// The frame whose 4-byte header is at `h`, or bytes == 0 if it isn't one.
Frame parseHeader(const uchar *h)
{
    Frame f;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0)
        return f;
    const int version = (h[1] >> 3) & 3;   // 0: 2.5, 2: 2, 3: 1
    const int layer = 4 - ((h[1] >> 1) & 3); // 1..3; 4 is reserved
    const int bitrateIndex = h[2] >> 4;
    const int rateIndex = (h[2] >> 2) & 3;
    const int padding = (h[2] >> 1) & 1;
    if (version == 1 || layer == 4 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3)
        return f;
    static constexpr int kRates[3] = {44100, 48000, 32000};
    const bool mpeg1 = version == 3;
    f.sampleRate = kRates[rateIndex] >> (mpeg1 ? 0 : (version == 2 ? 1 : 2));
    const int bitrate = kBitrates[mpeg1][layer - 1][bitrateIndex] * 1000;
    if (layer == 1) {
        f.samples = 384;
        f.bytes = (12 * bitrate / f.sampleRate + padding) * 4;
    } else {
        f.samples = (layer == 3 && !mpeg1) ? 576 : 1152;
        f.bytes = f.samples / 8 * bitrate / f.sampleRate + padding;
    }
    return f;
}

} // namespace

// The number of frames a Xing, Info or VBRI header in the frame at `data`
// (`f`, `available` bytes of it read) states; -1 if it has none. The
// header's own frame is not among them. `bytes` is set to the bytes of
// sound it states, counted from that frame, or -1.
static qint64 statedFrames(const uchar *data, qint64 available, const Frame &f, qint64 *bytes)
{
    auto u32 = [](const uchar *p) { return qint64(p[0]) << 24 | qint64(p[1]) << 16 | qint64(p[2]) << 8 | qint64(p[3]); };
    *bytes = -1;
    const qint64 have = std::min<qint64>(available, f.bytes);
    const bool mpeg1 = ((data[1] >> 3) & 3) == 3;
    const bool mono = (data[3] >> 6) == 3;
    // Xing and Info: after the frame's side information
    const qint64 xing = 4 + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if (xing + 12 <= have
        && (std::memcmp(data + xing, "Xing", 4) == 0 || std::memcmp(data + xing, "Info", 4) == 0)) {
        const qint64 flags = u32(data + xing + 4);
        if (!(flags & 1))   // no frame count
            return -1;
        if ((flags & 2) && xing + 16 <= have)
            *bytes = u32(data + xing + 12);
        return u32(data + xing + 8);
    }
    // VBRI (Fraunhofer's encoder): 32 bytes after the frame's header
    constexpr qint64 vbri = 4 + 32;
    if (vbri + 18 <= have && std::memcmp(data + vbri, "VBRI", 4) == 0) {
        *bytes = u32(data + vbri + 10);
        return u32(data + vbri + 14);
    }
    return -1;
}

std::optional<double> scanMpegAudio(const QString &path, const std::function<bool()> &goOn)
{
    const std::optional<MpegAudioCount> count = countMpegAudio(path, goOn);
    return count ? std::optional<double>(count->seconds) : std::nullopt;
}

std::optional<MpegAudioCount> countMpegAudio(const QString &path, const std::function<bool()> &goOn)
{
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    qint64 pos = 0;
    // An ID3v2 tag first (its size is "syncsafe": 7 bits a byte).
    if (size >= 10) {
        const uchar *data = bytes.at(0, 10);
        if (!data)
            return std::nullopt;
        if (data[0] == 'I' && data[1] == 'D' && data[2] == '3')
            pos = 10 + ((qint64(data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) | ((data[8] & 0x7F) << 7)
                        | (data[9] & 0x7F)) + ((data[5] & 0x10) ? 10 : 0);
    }
    // What is looked at in one step: a frame's header, the frame (2,881
    // bytes at most: MPEG-2 layer 2 at 160 kbit/s and 8 kHz), and the next
    // frame's header.
    constexpr qint64 kLook = 4096 + 4;

    // Asked at every frame, and every 64 KB of bytes that are none (a long
    // stretch of damage, a big tag or picture): on a slow drive reading
    // their pages takes the time.
    constexpr qint64 kAskEvery = 64 * 1024;
    qint64 askAt = pos + kAskEvery;
    double seconds = 0;
    qint64 frames = 0;
    double claimed = -1;
    qint64 wholeBytes = -1;
    int skipped = 0;
    while (pos + 4 <= size) {
        if (goOn && pos >= askAt) {
            if (!goOn())
                return std::nullopt;
            askAt = pos + kAskEvery;
        }
        const uchar *data = bytes.at(pos, std::min(size - pos, kLook));
        if (!data)
            return std::nullopt;   // cut shorter meanwhile
        const Frame f = parseHeader(data);
        // A frame counts if the next one follows it (or the file ends),
        // so stray 0xFF bytes in a tag or in damage don't.
        if (f.bytes >= 4 && f.bytes <= kLook - 4 && pos + f.bytes <= size
            && (pos + f.bytes + 4 > size || parseHeader(data + f.bytes).bytes > 0
                || std::memcmp(data + f.bytes, "TAG", 3) == 0)) {
            if (frames == 0) {
                qint64 statedBytes = -1;
                const qint64 stated = statedFrames(data, std::min(size - pos, kLook), f, &statedBytes);
                // Its own frame is one of the file's frames, and counted.
                // Told only if the file is shorter than the bytes stated
                // too (where they are): a whole file with damage inside,
                // whose broken frames aren't counted, isn't cut short.
                // Two frames' slack for how encoders count; a cut of
                // 0.5 s is far more, even at 32 kbit/s (2 KB).
                if (stated > 0 && (statedBytes <= 0 || size - pos < statedBytes - 2 * f.bytes)) {
                    claimed = double(stated + 1) * f.samples / f.sampleRate;
                    if (statedBytes > 0)
                        wholeBytes = pos + statedBytes - 2 * f.bytes;
                }
            }
            seconds += double(f.samples) / f.sampleRate;
            ++frames;
            pos += f.bytes;
            if (goOn && !goOn())
                return std::nullopt;
            askAt = pos + kAskEvery;
            pauseForTests();
            continue;
        }
        if (std::memcmp(data, "TAG", 3) == 0 && size - pos == 128)
            break;   // ID3v1 at the end
        ++pos;
        // Not MPEG audio, or not a file worth trusting: give up early.
        if (++skipped > 64 * 1024 && frames < 16)
            return std::nullopt;
    }
    if (bytes.cutNow())
        return std::nullopt;   // cut shorter meanwhile: no count of anything
    if (frames < 16)
        return std::nullopt;
    return MpegAudioCount{seconds, claimed, wholeBytes};
}

namespace {

// What a walk over an MP4 or QuickTime file's top-level boxes found.
struct Mp4Boxes
{
    bool mp4 = false;          // its first box is one such a file starts with
    bool index = false;        // a "moov" box was seen
    bool media = false;        // an "mdat" box was seen
    bool runsPastEnd = false;  // the last box seen runs past the end of the file
    bool whole = false;        // walked to the end of the file
};

// Reads 16 bytes at each top-level box, up to `maxBoxes` of them, stopping
// at the first "moov" if `toIndex`. Asks `goOn` at every 256th box.
Mp4Boxes walkMp4(const QString &path, int maxBoxes, bool toIndex, const std::function<bool()> &goOn)
{
    Mp4Boxes found;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return found;
    const qint64 size = file.size();
    auto u32 = [](const uchar *p) { return quint64(p[0]) << 24 | quint64(p[1]) << 16 | quint64(p[2]) << 8 | quint64(p[3]); };
    qint64 pos = 0;
    for (int box = 0; box < maxBoxes && pos + 8 <= size; ++box) {
        if (goOn && box % 256 == 255 && !goOn())
            return Mp4Boxes{};
        uchar head[16] = {};
        const qint64 got = file.seek(pos) ? file.read(reinterpret_cast<char *>(head), 16) : -1;
        if (got < 8)
            return Mp4Boxes{};
        const QByteArray type(reinterpret_cast<const char *>(head + 4), 4);
        if (box == 0) {
            static const QByteArray kFirst[] = {"ftyp", "moov", "mdat", "wide", "free", "skip", "pnot", "styp"};
            if (std::find(std::begin(kFirst), std::end(kFirst), type) == std::end(kFirst))
                return found;
            // A HEIC or AVIF photo is built the same way, with no index.
            if (type == "ftyp" && (got < 12 || media::isPictureBrand(QByteArray(reinterpret_cast<const char *>(head + 8), 4))))
                return found;
            found.mp4 = true;
        }
        if (type == "moov") {
            found.index = true;
            if (toIndex)
                return found;
        }
        quint64 length = u32(head);
        if (length == 1) {   // a 64-bit length follows
            if (got < 16 || pos + 16 > size) {
                found.runsPastEnd = true;
                return found;
            }
            length = u32(head + 8) << 32 | u32(head + 12);
        } else if (length == 0) {
            length = quint64(size - pos);   // to the end of the file
        }
        if (length < 8) {
            found.mp4 = false;   // damaged: no telling
            return found;
        }
        if (type == "mdat")
            found.media = true;
        if (length > quint64(size - pos)) {
            found.runsPastEnd = true;
            return found;
        }
        pos += qint64(length);
    }
    found.whole = pos >= size;
    return found;
}

} // namespace

Mp4Index mp4Index(const QString &path)
{
    if (cloudfiles::isCloudOnly(path))
        return Mp4Index::NotMp4;   // a read would download it all first
    const Mp4Boxes boxes = walkMp4(path, 64, true, {});
    if (!boxes.mp4)
        return Mp4Index::NotMp4;
    if (boxes.index)
        return Mp4Index::Present;
    if (boxes.runsPastEnd)
        return boxes.media ? Mp4Index::CutOffBefore : Mp4Index::NotMp4;
    // More boxes than looked at, or none with media data: no telling.
    return boxes.whole && boxes.media ? Mp4Index::Missing : Mp4Index::NotMp4;
}

std::optional<AviCount> countAvi(const QString &path, const std::function<bool()> &goOn)
{
    // 16 KB at a time: a chunk's header is all that is read of it, and a
    // video chunk is often bigger than that. (From the disk cache: 4 ms
    // for a minute of 720p pictures, where 64 KB took 11 ms and a mapping
    // 1.5 ms; 18 ms for 10 minutes of small ones, where 4 KB took 25 ms and
    // a mapping 7 ms.)
    FileBytes bytes(path, 16 * 1024);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    // The `n` bytes at `pos`; null past the end, or if the file was cut
    // shorter meanwhile (bytes.cut()).
    auto at = [&](qint64 pos, int n) { return bytes.at(pos, n); };
    auto u32 = [](const uchar *p) { return quint32(p[0]) | quint32(p[1]) << 8 | quint32(p[2]) << 16 | quint32(p[3]) << 24; };
    auto is = [](const uchar *p, const char *id) { return std::memcmp(p, id, 4) == 0; };

    const uchar *head = at(0, 12);
    if (!head || !is(head, "RIFF") || !(is(head + 8, "AVI ") || is(head + 8, "AMV ")))
        return std::nullopt;
    // AMV (cheap MP4 players' films): AVI's layout with every size but the
    // chunks' left 0, the main header named `amvh` (its first field the
    // same: microseconds a frame), the streams' headers empty (the video is
    // stream 0), and no padding after a chunk of an odd size. FFmpeg states
    // no length for it, and mpv's is how far it has read: a 24 s film showed
    // 1.3 s as it opened, and Right went 1.4 s (the seek sweep on main,
    // 17 December 2026).
    const bool amv = is(head + 8, "AMV ");

    // Walk the chunks in order, stepping into every list (the header's,
    // each stream's, `movi`, later `AVIX` parts of a big file): a list's own
    // size is often wrong in such a file (0xFFFFFFFF here), a chunk's is not.
    int stream = -1;        // the stream whose `strl` list this is
    int video = amv ? 0 : -1;   // the first video stream
    quint32 scale = 0, rate = 0;
    quint32 microSecPerFrame = 0;
    qint64 frames = 0;
    // What the header states: the video stream's frames (its `strh`
    // length, all of them in an OpenDML file of many parts, where the
    // main header's count is of the first part alone), and where the last
    // RIFF part (`RIFF AVI ` or `RIFF AVIX`) says it ends.
    quint32 statedFrames = 0;
    qint64 riffEnd = -1;
    if (const quint32 first = u32(head + 4); first != 0 && first != 0xFFFFFFFF)
        riffEnd = 8 + qint64(first);
    qint64 pos = 12;
    uchar c[12] = {};   // the chunk's header (at()'s answer lasts until its next call)
    while (const uchar *header = at(pos, 12 <= size - pos ? 12 : 8)) {
        std::memcpy(c, header, 12 <= size - pos ? 12 : 8);
        // At every chunk: on a slow drive reading each one's header takes
        // the time, as the chunks follow close on each other.
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const quint32 chunkBytes = u32(c + 4);
        if (is(c, "RIFF") || is(c, "LIST")) {
            if (size - pos >= 12 && is(c + 8, "strl"))
                ++stream;
            // 0 and 0xFFFFFFFF: a size never filled in (written to a pipe,
            // a capture that stopped), which states nothing.
            if (is(c, "RIFF") && chunkBytes != 0 && chunkBytes != 0xFFFFFFFF)
                riffEnd = pos + 8 + qint64(chunkBytes);
            pos += 12;
            continue;
        }
        // Chunk names are four printable characters; anything else is
        // damage or the end of what was written.
        if (!std::all_of(c, c + 4, [](uchar ch) { return ch >= 0x20 && ch <= 0x7E; }))
            break;
        if (is(c, "avih") || (amv && is(c, "amvh"))) {
            if (const uchar *h = at(pos + 8, 4))
                microSecPerFrame = u32(h);
        } else if (is(c, "strh")) {
            const uchar *h = at(pos + 8, 36);
            if (h && video < 0 && is(h, "vids") && u32(h + 20) > 0 && u32(h + 24) > 0) {
                video = stream;
                scale = u32(h + 20);
                rate = u32(h + 24);
                statedFrames = u32(h + 32);
            }
        } else if (video >= 0 && video < 100 && c[0] == '0' + video / 10 && c[1] == '0' + video % 10
                   && c[2] == 'd' && (c[3] == 'c' || c[3] == 'b')) {
            ++frames;   // one frame each, empty ones too (a repeated frame)
        }
        pos += 8 + qint64(chunkBytes) + (amv ? 0 : chunkBytes & 1);
    }
    if (bytes.cutNow())
        return std::nullopt;   // cut shorter meanwhile: no count of anything
    if (frames < 1)
        return std::nullopt;
    AviCount count;
    if (scale > 0 && rate > 0)
        count.seconds = double(frames) * scale / rate;
    else if (microSecPerFrame > 0)
        count.seconds = double(frames) * microSecPerFrame / 1e6;
    else
        return std::nullopt;
    // Cut short: the file ends before its last RIFF part says it does,
    // and the header states more frames than it holds. A header never
    // filled in claims 2^30 frames, or a size of none: that is no cut.
    if (riffEnd > size && statedFrames > frames && statedFrames < (quint32(1) << 30) && scale > 0 && rate > 0) {
        count.claimedSeconds = double(statedFrames) * scale / rate;
        count.wholeBytes = riffEnd;
    }
    return count;
}

std::optional<double> scanAvi(const QString &path, const std::function<bool()> &goOn)
{
    if (const std::optional<AviCount> count = countAvi(path, goOn))
        return count->seconds;
    return std::nullopt;
}

namespace {

// ---- Files cut short (scanCutShort()) --------------------------------------

constexpr quint64 kEbmlUnknown = ~quint64(0);

// Matroska's element IDs (with their length marker, as they are written).
constexpr quint64 kEbmlHeader = 0x1A45DFA3;
constexpr quint64 kSegment = 0x18538067;
constexpr quint64 kInfo = 0x1549A966;
constexpr quint64 kTimestampScale = 0x2AD7B1;
constexpr quint64 kCluster = 0x1F43B675;
constexpr quint64 kClusterTimestamp = 0xE7;
constexpr quint64 kClusterPosition = 0xA7;
constexpr quint64 kClusterPrevSize = 0xAB;
constexpr quint64 kSimpleBlock = 0xA3;
constexpr quint64 kBlockGroup = 0xA0;
constexpr quint64 kBlock = 0xA1;
constexpr quint64 kVoid = 0xEC;
constexpr quint64 kCrc32 = 0xBF;

// Elements looked at before the first cluster, at most (a damaged file).
constexpr int kMaxTopElements = 256;

// An EBML element's header: its ID, where its body starts, and its size
// (kEbmlUnknown where the writer left it open).
struct Ebml {
    quint64 id = 0;
    qint64 body = 0;
    quint64 size = 0;
    // Where it ends, if that is known and within `limit`.
    std::optional<qint64> end(qint64 limit) const
    {
        if (size == kEbmlUnknown || size > quint64(std::max<qint64>(0, limit - body)))
            return std::nullopt;
        return body + qint64(size);
    }
};

// An EBML variable-length number at `pos` (RFC 8794 4): an element's ID
// with its length marker kept (`keepMarker`), or a size without it,
// kEbmlUnknown where all its bits are set. `pos` moves past it.
std::optional<quint64> ebmlVint(FileBytes &bytes, qint64 &pos, bool keepMarker)
{
    const uchar *first = bytes.at(pos, 1);
    if (!first || *first == 0)
        return std::nullopt;
    int length = 1;
    while (!(*first & (0x80 >> (length - 1))))
        ++length;
    if (keepMarker && length > 4)
        return std::nullopt;   // IDs take at most 4 bytes
    const uchar *all = bytes.at(pos, length);
    if (!all)
        return std::nullopt;
    quint64 value = keepMarker ? all[0] : (all[0] & (0xFF >> length));
    bool allOnes = value == quint64(0xFF >> length);
    for (int i = 1; i < length; ++i) {
        value = (value << 8) | all[i];
        allOnes = allOnes && all[i] == 0xFF;
    }
    pos += length;
    if (!keepMarker && allOnes)
        return kEbmlUnknown;
    return value;
}

std::optional<Ebml> ebmlAt(FileBytes &bytes, qint64 at)
{
    const auto id = ebmlVint(bytes, at, true);
    if (!id)
        return std::nullopt;
    const auto size = ebmlVint(bytes, at, false);
    if (!size)
        return std::nullopt;
    return Ebml{*id, at, *size};
}

std::optional<quint64> ebmlUnsigned(FileBytes &bytes, const Ebml &e)
{
    if (e.size > 8)
        return std::nullopt;
    if (e.size == 0)
        return 0;
    const uchar *data = bytes.at(e.body, qint64(e.size));
    if (!data)
        return std::nullopt;
    quint64 value = 0;
    for (quint64 i = 0; i < e.size; ++i)
        value = (value << 8) | data[i];
    return value;
}

// The time (in the file's ticks) of a Block or SimpleBlock whose body
// starts at `at`: the cluster's time plus the block's own (an int16 after
// its track number).
std::optional<qint64> blockTicks(FileBytes &bytes, qint64 at, quint64 clusterTicks)
{
    if (!ebmlVint(bytes, at, false))   // track number
        return std::nullopt;
    const uchar *t = bytes.at(at, 2);
    if (!t)
        return std::nullopt;
    return qint64(clusterTicks) + qint16(quint16((t[0] << 8) | t[1]));
}

// The elements that cutMatroska() looks at, over all the clusters it
// tries: a real file's last two clusters hold a few thousand blocks, and an
// ID found inside a frame is no cluster at its first element. A file made
// of clusters' IDs and times hidden in padding, each looked at from there
// through the rest of the file, would take hours; it gives up instead
// (left to mpv), and asks to go on every kWalkAsk elements.
constexpr int kWalkBudget = 1 << 18;
constexpr int kWalkAsk = 256;

struct Walk {
    const std::function<bool()> &goOn;
    int elements = 0;
    bool stop = false;   // over budget, or told to stop
    qint64 ended = -1;   // where the last cluster walked through ended (lastWholeBlock()); -1: it was none
};

// The time of the latest whole block in the cluster at `at` (in ticks):
// the blocks that end within the file (`size`), up to the first that
// doesn't. Nothing if there is no cluster there (a search can find its ID
// inside a frame), or no whole block in it, or the walk has to stop.
std::optional<qint64> lastWholeBlock(FileBytes &bytes, qint64 at, qint64 size, Walk &walk)
{
    walk.ended = -1;
    const auto cluster = ebmlAt(bytes, at);
    if (!cluster || cluster->id != kCluster)
        return std::nullopt;
    const qint64 clusterEnd = cluster->end(size).value_or(size);
    qint64 p = cluster->body;
    // Its time comes first (the specification asks writers to put it
    // there; FFmpeg, mkvmerge and libwebm do). Checksums and padding may
    // come before it.
    std::optional<quint64> clusterTicks;
    std::optional<qint64> last;
    int elements = 0;
    while (p < clusterEnd && ++elements < 1 << 20) {
        if (++walk.elements > kWalkBudget
            || (walk.elements % kWalkAsk == 0 && walk.goOn && !walk.goOn())) {
            walk.stop = true;
            return std::nullopt;
        }
        const auto e = ebmlAt(bytes, p);
        if (!e)
            break;
        const std::optional<qint64> end = e->end(size);
        if (!end)
            break;   // cut here: what follows isn't whole
        if (e->id == kClusterTimestamp) {
            if (clusterTicks || e->size == 0)
                return std::nullopt;
            clusterTicks = ebmlUnsigned(bytes, *e);
            if (!clusterTicks)
                return std::nullopt;
        } else if (e->id == kCrc32 || e->id == kVoid) {
        } else if (!clusterTicks) {
            return std::nullopt;   // no cluster time first: no cluster here
        } else if (e->id == kSimpleBlock) {
            const auto t = blockTicks(bytes, e->body, *clusterTicks);
            if (!t)
                break;
            last = std::max(last.value_or(*t), *t);
        } else if (e->id == kBlockGroup) {
            for (qint64 q = e->body; q < *end;) {
                const auto child = ebmlAt(bytes, q);
                const std::optional<qint64> childEnd = child ? child->end(*end) : std::nullopt;
                if (!childEnd)
                    break;
                if (child->id == kBlock) {
                    if (const auto t = blockTicks(bytes, child->body, *clusterTicks))
                        last = std::max(last.value_or(*t), *t);
                }
                q = *childEnd;
            }
        } else if (e->id != kClusterPosition && e->id != kClusterPrevSize) {
            break;   // not a cluster's: damage, or the next cluster unannounced
        }
        p = *end;
        pauseForTests();
    }
    walk.ended = p;
    return last;
}

// The latest whole block's time in the clusters from `at` on (a cluster
// whole when an earlier look at the same file found it), going forward
// cluster by cluster by their sizes: a header read for each, where a
// search back from the end reads megabytes (a growing download is looked
// at again each second). The last two clusters with a whole block count,
// as there. `at` becomes the earlier of those two, for the next look.
// Nothing if the way isn't plain (no cluster at `at`, one of unknown size,
// damage): then the search back is made.
struct Hop {
    std::optional<qint64> ticks;
    bool stopped = false;   // the walk was told to stop, or gave up
};

std::optional<Hop> hopForward(FileBytes &bytes, qint64 &at, qint64 size, Walk &walk)
{
    std::vector<qint64> clusters;
    qint64 pos = at;
    int others = 0;
    for (;;) {
        if (int(clusters.size()) + others >= kWalkAsk)
            return std::nullopt;   // a long way since the last look: searched back instead
        if (pos >= size)
            break;
        const auto e = ebmlAt(bytes, pos);
        if (!e) {
            if (pos + 16 <= size)
                return std::nullopt;   // damage, not the cut
            break;                     // the next header is cut
        }
        if (e->id != kCluster) {
            // Between clusters (padding, a SeekHead, Cues or Tags written
            // as the file grows), or after the last: stepped over by its
            // size. Where it doesn't end within the file, the file stops in
            // it. (Ending the walk here kept a download's length where it
            // stood until the file was whole.)
            if (e->size == kEbmlUnknown)
                return std::nullopt;
            const std::optional<qint64> end = e->end(size);
            if (!end)
                break;
            ++others;
            pos = *end;
            continue;
        }
        if (e->size == kEbmlUnknown)
            return std::nullopt;
        clusters.push_back(pos);
        const std::optional<qint64> end = e->end(size);
        if (!end)
            break;   // the cluster the file stops in
        pos = *end;
    }
    if (clusters.empty() || clusters.front() != at)
        return std::nullopt;
    Hop hop;
    int found = 0;
    for (auto c = clusters.rbegin(); c != clusters.rend() && found < 2; ++c) {
        if (const auto ticks = lastWholeBlock(bytes, *c, size, walk)) {
            hop.ticks = std::max(hop.ticks.value_or(*ticks), *ticks);
            at = *c;
            ++found;
        }
        if (walk.stop) {
            hop.stopped = true;
            return hop;
        }
    }
    return hop;
}

// A Matroska file's Segment, the element that holds all the rest, right
// after the EBML header (padding may come between the two).
std::optional<Ebml> segmentOf(FileBytes &bytes)
{
    const qint64 size = bytes.size();
    const auto head = ebmlAt(bytes, 0);
    if (!head || head->id != kEbmlHeader || !head->end(size))
        return std::nullopt;
    auto segment = ebmlAt(bytes, *head->end(size));
    while (segment && segment->id == kVoid && segment->end(size))
        segment = ebmlAt(bytes, *segment->end(size));
    if (!segment || segment->id != kSegment)
        return std::nullopt;
    return segment;
}

// The latest whole block's time in all the clusters from `at` to the file's
// end, each walked through block by block: also those of a recording that
// another was joined to (scanLiveLength()), whose headers are stepped over.
// Nothing if it has no whole block, or the walk has to stop.
std::optional<qint64> lastBlockFrom(FileBytes &bytes, qint64 at, qint64 size, Walk &walk)
{
    std::optional<qint64> latest;
    for (qint64 pos = at; pos < size;) {
        const auto e = ebmlAt(bytes, pos);
        if (!e)
            break;
        if (e->id == kCluster) {
            if (const auto ticks = lastWholeBlock(bytes, pos, size, walk))
                latest = std::max(latest.value_or(*ticks), *ticks);
            if (walk.stop)
                return std::nullopt;
            if (walk.ended <= pos)
                break;
            pos = walk.ended;
            continue;
        }
        if (++walk.elements > kWalkBudget)
            return std::nullopt;
        const std::optional<qint64> end = e->id == kSegment ? e->body : e->end(size);
        if (!end)
            break;
        pos = *end;
    }
    return latest;
}

// `live`: of a file written live (scanLiveLength()), not of one cut short.
std::optional<double> cutMatroska(FileBytes &bytes, const std::function<bool()> &goOn, qint64 *clusterHint,
                                  bool live = false)
{
    const qint64 size = bytes.size();
    const auto segment = segmentOf(bytes);
    if (!segment || live != (segment->size == kEbmlUnknown))
        return std::nullopt;
    // Whole: the Segment ends within the file. Of unknown size (written
    // live, as a stream recorder does), it says nothing of where it ends.
    if (!live && segment->end(size))
        return std::nullopt;

    // The ticks' length (Info's TimestampScale), and where the clusters
    // start: the top-level elements before them, each by its size.
    quint64 scale = 1000000;   // ns, the default
    qint64 firstCluster = -1;
    qint64 pos = segment->body;
    for (int n = 0; n < kMaxTopElements && pos < size; ++n) {
        const auto e = ebmlAt(bytes, pos);
        if (!e)
            break;
        if (e->id == kCluster) {
            firstCluster = pos;
            break;
        }
        const std::optional<qint64> end = e->end(size);
        if (!end)
            break;
        if (e->id == kInfo) {
            for (qint64 p = e->body; p < *end;) {
                const auto child = ebmlAt(bytes, p);
                const std::optional<qint64> childEnd = child ? child->end(*end) : std::nullopt;
                if (!childEnd)
                    break;
                if (child->id == kTimestampScale) {
                    if (const auto v = ebmlUnsigned(bytes, *child); v && *v > 0)
                        scale = *v;
                }
                p = *childEnd;
            }
        }
        pos = *end;
    }
    if (firstCluster < 0)
        return std::nullopt;
    const auto seconds = [&](qint64 ticks) { return std::max(0.0, double(ticks) * double(scale) / 1e9); };
    Walk walk{goOn};
    if (clusterHint && *clusterHint >= firstCluster) {
        qint64 at = *clusterHint;
        if (const std::optional<Hop> hop = hopForward(bytes, at, size, walk)) {
            if (hop->stopped || bytes.cutNow())
                return std::nullopt;
            if (hop->ticks) {
                *clusterHint = at;
                return seconds(*hop->ticks);
            }
        }
        walk.elements = 0;   // the search back has its own budget
    }

    // The last two clusters with a whole block in them: their IDs,
    // searched for back from the end, a part at a time. The cut is in the
    // last cluster, or just after one; an ID found inside a frame's bytes
    // isn't followed by a cluster's time and blocks (lastWholeBlock()).
    // Blocks are stored in decoding order and carry the time they are
    // shown, so a frame shown later than the last cluster's first ones can
    // be in the cluster before (B-frames): the latest of the two counts.
    constexpr qint64 kPart = 1024 * 1024;
    const qint64 stop = std::max(firstCluster, size - kCutSearchBack);
    std::vector<uchar> part;
    std::optional<qint64> latest;
    qint64 earliest = -1;   // the earlier of the two
    int clusters = 0;
    for (qint64 end = size; end - stop >= 4 && clusters < 2;) {
        if (goOn && !goOn())
            return std::nullopt;
        const qint64 from = std::max(stop, end - kPart);
        const uchar *data = bytes.at(from, end - from);
        if (!data)
            return std::nullopt;
        part.assign(data, data + (end - from));
        for (qint64 i = qint64(part.size()) - 4; i >= 0 && clusters < 2; --i) {
            if (part[size_t(i)] != 0x1F || part[size_t(i) + 1] != 0x43 || part[size_t(i) + 2] != 0xB6
                || part[size_t(i) + 3] != 0x75)
                continue;
            if (const auto ticks = lastWholeBlock(bytes, from + i, size, walk)) {
                latest = std::max(latest.value_or(*ticks), *ticks);
                earliest = from + i;
                ++clusters;
            }
            if (walk.stop || bytes.cut())
                return std::nullopt;
        }
        if (from == stop)
            break;
        end = from + 3;   // an ID across the edge is found in the next part
    }
    if (live && latest && size <= kLiveWalkBytes) {
        walk.elements = 0;   // a budget of its own
        if (const auto ticks = lastBlockFrom(bytes, firstCluster, size, walk))
            latest = std::max(*latest, *ticks);
        else if (goOn && !goOn())
            return std::nullopt;
    }
    if (!latest || bytes.cutNow())
        return std::nullopt;
    if (clusterHint)
        *clusterHint = earliest;
    // mpv counts from the first cluster's time, the file's start: a
    // recorder that joined a stream under way may write that stream's own.
    qint64 start = 0;
    if (live) {
        const auto cluster = ebmlAt(bytes, firstCluster);
        auto first = cluster ? ebmlAt(bytes, cluster->body) : std::nullopt;
        while (first && (first->id == kCrc32 || first->id == kVoid) && first->end(size))
            first = ebmlAt(bytes, *first->end(size));
        if (first && first->id == kClusterTimestamp)
            start = qint64(ebmlUnsigned(bytes, *first).value_or(0));
    }
    return seconds(*latest - start);
}

// ---- MP4 / MOV ----

// An ISO BMFF box's header at `at`: its type, where its body starts, and
// where it ends as its size says (which may be past the file's end).
struct Box {
    quint32 type = 0;
    qint64 body = 0;
    qint64 end = 0;
};

constexpr quint32 fourcc(const char (&s)[5])
{
    return quint32(uchar(s[0])) << 24 | quint32(uchar(s[1])) << 16 | quint32(uchar(s[2])) << 8 | uchar(s[3]);
}

quint32 be32(const uchar *p)
{
    return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | p[3];
}

quint64 be64(const uchar *p)
{
    return quint64(be32(p)) << 32 | be32(p + 4);
}

std::optional<Box> boxAt(FileBytes &bytes, qint64 at, qint64 fileSize)
{
    const uchar *h = bytes.at(at, 8);
    if (!h)
        return std::nullopt;
    Box b;
    quint64 size = be32(h);
    b.type = be32(h + 4);
    b.body = at + 8;
    if (size == 1) {
        const uchar *large = bytes.at(at + 8, 8);
        if (!large)
            return std::nullopt;
        size = be64(large);
        b.body = at + 16;
    } else if (size == 0) {
        size = quint64(fileSize - at);   // to the end of the file
    }
    if (size < quint64(b.body - at) || size > quint64(std::numeric_limits<qint64>::max() - at))
        return std::nullopt;
    b.end = at + qint64(size);
    return b;
}

// The child of type `type` in [from, to), first one.
std::optional<Box> childBox(FileBytes &bytes, qint64 from, qint64 to, quint32 type, qint64 fileSize)
{
    for (int n = 0; from + 8 <= to && n < 4096; ++n) {
        const auto b = boxAt(bytes, from, fileSize);
        if (!b || b->end > to)
            return std::nullopt;
        if (b->type == type)
            return b;
        from = b->end;
    }
    return std::nullopt;
}

// A full box's table body (past version and flags), copied: at most this
// much (a sample-size table holds 4 bytes a frame: 64 MB is 16 million).
constexpr qint64 kMaxTable = 64LL * 1024 * 1024;

std::optional<std::vector<uchar>> boxBody(FileBytes &bytes, const Box &b)
{
    const qint64 n = b.end - b.body;
    if (n < 0 || n > kMaxTable)
        return std::nullopt;
    const uchar *data = bytes.at(b.body, n);
    if (!data)
        return std::nullopt;
    return std::vector<uchar>(data, data + n);
}

// Where one track's frames that the file holds whole end, in the film's
// time. `whole`: every frame is there. `unknownEdits`: an edit list this
// doesn't follow (more than one stretch of the track, an empty edit after
// one or a second one, a changed speed): the track's time can't be told
// from its frames, so the file is left to mpv.
struct TrackEnd {
    double seconds = 0;
    bool whole = false;
    bool unknownEdits = false;
};

// Every frame (sample) up to the first that ends past `fileSize`, in decode
// order, as the sample tables say: the latest end of those frames when shown
// (decode time, plus the composition offset of B-frames), moved by the
// track's edit (an edit list of one edit that starts at media time `m`
// shows the frame at media time `m` first, and lasts as long as the edit
// says; an empty edit before it shows that frame as much later in the film).
// `movieScale`: the movie's time scale (mvhd), in which edits last.
// Nothing if the tables can't be read or the track is neither pictures nor
// sound.
std::optional<TrackEnd> trackEnd(FileBytes &bytes, const Box &trak, qint64 fileSize, quint32 movieScale,
                                 const std::function<bool()> &goOn)
{
    const auto mdia = childBox(bytes, trak.body, trak.end, fourcc("mdia"), fileSize);
    if (!mdia)
        return std::nullopt;
    const auto hdlr = childBox(bytes, mdia->body, mdia->end, fourcc("hdlr"), fileSize);
    const uchar *handler = hdlr ? bytes.at(hdlr->body + 8, 4) : nullptr;
    if (!handler || (be32(handler) != fourcc("vide") && be32(handler) != fourcc("soun")))
        return std::nullopt;   // only pictures and sound are played to their end
    const auto mdhd = childBox(bytes, mdia->body, mdia->end, fourcc("mdhd"), fileSize);
    const uchar *v = mdhd ? bytes.at(mdhd->body, 1) : nullptr;
    if (!v)
        return std::nullopt;
    const uchar *ts = bytes.at(mdhd->body + (*v == 1 ? 20 : 12), 4);
    if (!ts || be32(ts) == 0)
        return std::nullopt;
    const double timescale = be32(ts);

    // The edit list: none, or one edit at normal speed from a media time
    // on, which may come after one empty edit (media time -1), a while in
    // which the film shows nothing of this track: FFmpeg writes one when it
    // copies a film with B-frames from Matroska, whose first picture is
    // shown a little after 0, and a track that starts late has one. The
    // track's frames are then shown that much later in the film. Any other
    // list (two stretches of the track, an empty edit after one, a speed
    // other than 1, a rest at one frame, a second empty edit) shows frames
    // at times that can't be told from where they lie in the file, or that
    // mpv doesn't follow as the list says: unknownEdits. (mpv opens MP4
    // with FFmpeg's advanced_editlist off: of empty edits, its reader
    // counts the first alone, and past a second one shows the track from
    // its media time 0, not from where the list says.)
    qint64 editStart = 0;                                     // media ticks
    double editSeconds = std::numeric_limits<double>::max();  // how long it lasts
    double emptySeconds = 0;                                  // shown before it, in the film
    if (const auto edts = childBox(bytes, trak.body, trak.end, fourcc("edts"), fileSize)) {
        if (const auto elstBox = childBox(bytes, edts->body, edts->end, fourcc("elst"), fileSize)) {
            const auto elst = boxBody(bytes, *elstBox);
            if (!elst || elst->size() < 8)
                return std::nullopt;
            const bool wideEdit = (*elst)[0] == 1;
            const quint32 edits = be32(elst->data() + 4);
            const size_t entry = wideEdit ? 20 : 12;
            if (quint64(edits) * entry > elst->size() - 8)
                return std::nullopt;
            bool played = false;
            for (quint32 i = 0; i < edits; ++i) {
                const uchar *e = elst->data() + 8 + entry * i;
                const quint64 lasts = wideEdit ? be64(e) : be32(e);
                const qint64 from = wideEdit ? qint64(be64(e + 8)) : qint64(qint32(be32(e + 4)));
                const quint32 rate = be32(e + (wideEdit ? 16 : 8));
                if (from == -1 && !played) {
                    // Nothing of the track shown for `lasts`, in the
                    // movie's time scale (an empty edit has no speed of its
                    // own: FFmpeg's reader, which mpv uses, looks at none).
                    // Only as the first edit.
                    if (i > 0 || movieScale == 0 || lasts > (quint64(1) << 48))
                        return TrackEnd{0, false, true};
                    emptySeconds = double(lasts) / movieScale;
                    continue;
                }
                if (played || from < 0 || rate != 0x00010000)
                    return TrackEnd{0, false, true};
                played = true;
                editStart = from;
                if (lasts > 0 && movieScale > 0)
                    editSeconds = double(lasts) / movieScale;
            }
            // Only empty edits: nothing of the track is ever shown.
            if (!played && edits > 0)
                return TrackEnd{0, false, true};
        }
    }

    const auto minf = childBox(bytes, mdia->body, mdia->end, fourcc("minf"), fileSize);
    const auto stbl = minf ? childBox(bytes, minf->body, minf->end, fourcc("stbl"), fileSize) : std::nullopt;
    if (!stbl)
        return std::nullopt;
    auto table = [&](const char (&type)[5]) -> std::optional<std::vector<uchar>> {
        const auto b = childBox(bytes, stbl->body, stbl->end, fourcc(type), fileSize);
        return b ? boxBody(bytes, *b) : std::nullopt;
    };
    const auto stts = table("stts");
    const auto stsc = table("stsc");
    auto stsz = table("stsz");
    const bool compact = !stsz;
    if (compact)
        stsz = table("stz2");
    auto stco = table("stco");
    const bool wide = !stco;
    if (wide)
        stco = table("co64");
    if (!stts || !stsc || !stsz || !stco || stts->size() < 8 || stsc->size() < 8 || stsz->size() < 12
        || stco->size() < 8)
        return std::nullopt;
    // Composition offsets (B-frames are shown later than decoded): optional.
    const auto ctts = table("ctts");
    quint32 offsetEntries = 0;
    if (ctts && ctts->size() >= 8) {
        offsetEntries = be32(ctts->data() + 4);
        if (quint64(offsetEntries) * 8 > ctts->size() - 8)
            return std::nullopt;
    }

    // Each table: 4 bytes of version and flags, a count, the entries.
    const quint32 timeEntries = be32(stts->data() + 4);
    const quint32 chunkRuns = be32(stsc->data() + 4);
    const quint32 chunks = be32(stco->data() + 4);
    if (quint64(timeEntries) * 8 > stts->size() - 8 || quint64(chunkRuns) * 12 > stsc->size() - 8
        || quint64(chunks) * (wide ? 8 : 4) > stco->size() - 8 || chunkRuns == 0)
        return std::nullopt;
    quint32 uniformSize = 0;
    quint32 samples = 0;
    int fieldBits = 32;
    if (compact) {
        fieldBits = stsz->data()[7];
        samples = be32(stsz->data() + 8);
        if ((fieldBits != 4 && fieldBits != 8 && fieldBits != 16)
            || (quint64(samples) * fieldBits + 7) / 8 > stsz->size() - 12)
            return std::nullopt;
    } else {
        uniformSize = be32(stsz->data() + 4);
        samples = be32(stsz->data() + 8);
        if (uniformSize == 0 && quint64(samples) * 4 > stsz->size() - 12)
            return std::nullopt;
    }
    auto sampleSize = [&](quint32 i) -> quint64 {
        if (!compact)
            return uniformSize ? uniformSize : be32(stsz->data() + 12 + 4 * size_t(i));
        const uchar *f = stsz->data() + 12;
        if (fieldBits == 16)
            return quint64(f[2 * i]) << 8 | f[2 * i + 1];
        if (fieldBits == 8)
            return f[i];
        return (i & 1) ? (f[i / 2] & 0x0F) : (f[i / 2] >> 4);
    };

    // A run-length table (stts, ctts): `count` frames, each `value` ticks.
    struct Runs {
        const std::vector<uchar> *table = nullptr;
        quint32 entries = 0;
        quint32 entry = 0;
        quint32 left = 0;
        bool started = false;
        qint64 next(bool isSigned)
        {
            if (!table || entries == 0)
                return 0;
            if (!started) {
                started = true;
                left = be32(table->data() + 8);
            }
            while (left == 0 && ++entry < entries)
                left = be32(table->data() + 8 + 8 * size_t(entry));
            if (left == 0)
                return 0;
            --left;
            const quint32 value = be32(table->data() + 8 + 8 * size_t(entry) + 4);
            return isSigned ? qint64(qint32(value)) : qint64(value);
        }
    };
    Runs durations{&*stts, timeEntries};
    Runs offsets{ctts ? &*ctts : nullptr, offsetEntries};

    auto shown = [&](qint64 ticks) {
        return emptySeconds + std::clamp((double(ticks) - double(editStart)) / timescale, 0.0, editSeconds);
    };
    quint32 sample = 0;
    qint64 decodedAt = 0;
    std::optional<qint64> latestEnd;
    quint32 run = 0;
    for (quint32 chunk = 1; chunk <= chunks && sample < samples; ++chunk) {
        while (run + 1 < chunkRuns && be32(stsc->data() + 8 + 12 * size_t(run + 1)) <= chunk)
            ++run;
        const quint32 perChunk = be32(stsc->data() + 8 + 12 * size_t(run) + 4);
        quint64 offset = wide ? be64(stco->data() + 8 + 8 * size_t(chunk - 1))
                              : be32(stco->data() + 8 + 4 * size_t(chunk - 1));
        for (quint32 i = 0; i < perChunk && sample < samples; ++i, ++sample) {
            offset += sampleSize(sample);
            if (offset > quint64(fileSize))   // this frame isn't whole: the track is played up to it
                return TrackEnd{latestEnd ? shown(*latestEnd) : 0.0, false, false};
            const qint64 lasts = durations.next(false);
            const qint64 end = decodedAt + offsets.next(true) + lasts;
            latestEnd = std::max(latestEnd.value_or(end), end);
            decodedAt += lasts;
            if ((sample & 0xFFFF) == 0xFFFF) {
                if (goOn && !goOn())
                    return std::nullopt;
                pauseForTests();
            }
        }
    }
    return TrackEnd{latestEnd ? shown(*latestEnd) : 0.0, true, false};   // every frame is there
}

std::optional<double> cutMp4(FileBytes &bytes, const std::function<bool()> &goOn)
{
    const qint64 size = bytes.size();
    // The top-level boxes: cut short if one of them ends past the file's end
    // (most often the media data, `mdat`).
    std::optional<Box> moov;
    bool cut = false;
    qint64 pos = 0;
    for (int n = 0; pos + 8 <= size && n < 1024; ++n) {
        const auto b = boxAt(bytes, pos, size);
        if (!b)
            return std::nullopt;
        if (n == 0) {
            static constexpr std::array<quint32, 7> kFirst{fourcc("ftyp"), fourcc("moov"), fourcc("mdat"),
                                                          fourcc("free"), fourcc("skip"), fourcc("wide"),
                                                          fourcc("pnot")};
            if (std::find(kFirst.begin(), kFirst.end(), b->type) == kFirst.end())
                return std::nullopt;   // not MP4 or MOV
        }
        if (b->type == fourcc("moov"))
            moov = b;
        if (b->end > size) {
            cut = true;
            break;
        }
        pos = b->end;
    }
    // The tables come before the cut, or nothing plays at all (mpv can't
    // open such a file).
    if (!cut || !moov || moov->end > size)
        return std::nullopt;
    // Fragments (`mvex`): the frames are described beside them, not here.
    if (childBox(bytes, moov->body, moov->end, fourcc("mvex"), size))
        return std::nullopt;
    // The movie's time scale, in which edits last.
    quint32 movieScale = 0;
    if (const auto mvhd = childBox(bytes, moov->body, moov->end, fourcc("mvhd"), size)) {
        const uchar *v = bytes.at(mvhd->body, 1);
        const uchar *ts = v ? bytes.at(mvhd->body + (*v == 1 ? 20 : 12), 4) : nullptr;
        movieScale = ts ? be32(ts) : 0;
    }
    // The film lasts as long as its longest track: one with every frame
    // there (stored before the others, not beside them) counts whole.
    std::optional<double> seconds;
    bool frameMissing = false;
    for (qint64 p = moov->body; p + 8 <= moov->end;) {
        const auto b = boxAt(bytes, p, size);
        if (!b || b->end > moov->end)
            break;
        if (b->type == fourcc("trak")) {
            if (const auto t = trackEnd(bytes, *b, size, movieScale, goOn)) {
                if (t->unknownEdits)
                    return std::nullopt;
                frameMissing = frameMissing || !t->whole;
                seconds = std::max(seconds.value_or(t->seconds), t->seconds);
            }
            if (goOn && !goOn())
                return std::nullopt;
        }
        p = b->end;
    }
    if (!frameMissing || bytes.cutNow())
        return std::nullopt;   // what is cut off holds no frame of a track that plays
    return seconds;
}

} // namespace

std::optional<double> scanCutShort(const QString &path, const std::function<bool()> &goOn, qint64 *clusterHint)
{
    // Only the bytes looked at are read (a header is a few bytes), not a
    // window of 64 KB after each: every MP4 and Matroska file gets this
    // look as it opens, and on a share whose server stopped answering
    // mid-film a read past what mpv has read would wait with it (tst_closing
    // closeWhileTheShareIsSilent). A file found cut reads its frames' places
    // a part at a time (cutMatroska(), boxBody()).
    FileBytes bytes(path, 16);
    if (!bytes.open() || bytes.size() < 16)
        return std::nullopt;
    const uchar *head = bytes.at(0, 4);
    if (!head)
        return std::nullopt;
    if (be32(head) == kEbmlHeader)
        return cutMatroska(bytes, goOn, clusterHint);
    return cutMp4(bytes, goOn);
}

bool isWrittenLive(const QString &path)
{
    FileBytes bytes(path, 16);
    if (!bytes.open(false))
        return false;
    const auto segment = segmentOf(bytes);
    return segment && segment->size == kEbmlUnknown;
}

std::optional<double> scanLiveLength(const QString &path, const std::function<bool()> &goOn)
{
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    return cutMatroska(bytes, goOn, nullptr, true);
}

std::optional<bool> statesMoreThanIsThere(const QString &path)
{
    FileBytes bytes(path, 16);
    if (!bytes.open() || bytes.size() < 16)
        return std::nullopt;
    const qint64 size = bytes.size();
    const uchar *head = bytes.at(0, 4);
    if (!head)
        return std::nullopt;
    if (be32(head) == kEbmlHeader) {
        const auto segment = segmentOf(bytes);
        if (!segment || bytes.cut())
            return std::nullopt;
        return segment->size != kEbmlUnknown && !segment->end(size);
    }
    for (qint64 pos = 0; pos + 8 <= size;) {
        const auto b = boxAt(bytes, pos, size);
        if (!b || bytes.cut())
            return std::nullopt;
        if (b->end > size)
            return true;
        pos = b->end;
    }
    return false;
}

namespace {

// The next JPEG start marker (FF D8) followed by another marker, at or
// after `from` and before `until`; -1 if none, or if the file was cut
// shorter meanwhile (bytes.cut()). Searches a window at a time.
qint64 nextPicture(FileBytes &bytes, qint64 from, qint64 until)
{
    for (qint64 p = from; p + 3 <= until;) {
        const uchar *data = bytes.at(p, 3);
        if (!data)
            return -1;
        const qint64 n = std::min(bytes.until(), until) - p;   // 3 at least
        const void *ff = std::memchr(data, 0xFF, size_t(n - 2));
        if (!ff) {
            p += n - 2;
            continue;
        }
        const qint64 i = static_cast<const uchar *>(ff) - data;   // i + 3 <= n
        if (data[i + 1] == 0xD8 && data[i + 2] == 0xFF)
            return p + i;
        p += i + 1;
    }
    return -1;
}

// Past the header of the picture that starts at `at`: its marker segments,
// each with its size (a thumbnail in one holds markers of its own), up to
// and with the first scan's header. Its coded data, which follows, holds no
// FF D8: a coded FF is followed by 00 or a restart marker.
qint64 pastHeader(FileBytes &bytes, qint64 at, qint64 size)
{
    qint64 p = at + 2;
    while (p + 4 <= size) {
        const uchar *data = bytes.at(p, 4);
        if (!data || data[0] != 0xFF)
            break;
        const uchar marker = data[1];
        if (marker == 0xFF) {   // fill
            ++p;
            continue;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD9)) {   // no size
            p += 2;
            continue;
        }
        p += 2 + ((qint64(data[2]) << 8) | data[3]);
        if (marker == 0xDA)   // start of scan
            break;
    }
    return std::min(p, size);
}

// nextPicture(), searched kMotionJpegSearchPart at a time, asking `goOn`
// between: a stretch with no picture in it (zeros left on a damaged card, a
// recording cut short in a file made big ahead) takes a slow drive's time
// to read, too. Each next part starts 2 bytes back, so a start marker
// across the edge is found. -2: told to stop.
qint64 nextPictureAsking(FileBytes &bytes, qint64 from, qint64 until, const std::function<bool()> &goOn)
{
    for (;;) {
        const qint64 end = std::min(until, from + kMotionJpegSearchPart);
        const qint64 at = nextPicture(bytes, from, end);
        if (at >= 0 || end >= until || bytes.cut())
            return at;
        if (goOn && !goOn())
            return -2;
        from = end - 2;
    }
}

// Opens the file (see FileBytes: never mapped, and only what it held when
// it was opened is looked at, though a camera may still write it); false if
// it can't be, or doesn't start with a JPEG picture.
bool openMotionJpeg(FileBytes &bytes)
{
    return bytes.open() && bytes.size() >= 4 && nextPicture(bytes, 0, 3) == 0;
}

} // namespace

std::optional<double> countMotionJpeg(const QString &path, const std::function<bool()> &goOn)
{
    FileBytes bytes(path);
    if (!openMotionJpeg(bytes))
        return std::nullopt;
    const qint64 size = bytes.size();
    double pictures = 0;
    qint64 p = 0;
    for (; p >= 0; p = nextPictureAsking(bytes, pastHeader(bytes, p, size), size, goOn)) {
        ++pictures;
        // At each picture: on a slow drive reading its pages takes the
        // time, and the app's exit waits for this to stop.
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
    }
    // Told to stop, or the file was cut shorter meanwhile (a camera that
    // started its recording again under the same name): what was counted
    // is no count of the file as it is.
    if (p == -2 || bytes.cutNow())
        return std::nullopt;
    return pictures;
}

std::optional<double> estimateMotionJpeg(const QString &path, const std::function<bool()> &goOn)
{
    FileBytes bytes(path);
    if (!openMotionJpeg(bytes))
        return std::nullopt;
    const qint64 size = bytes.size();
    // At each of 256 places spread evenly over the bytes, the pictures a
    // byte holds there: from the first picture that starts after the
    // place, the next two pictures over the bytes they take (a picture's
    // bytes run from its start to the next one's). The file holds its size
    // times their mean. (Not all the pictures measured over all their
    // bytes: the places fall where the bytes are, in the big pictures of a
    // busy scene, so a still scene's small ones would hardly count.) The
    // first start found may be a thumbnail inside a picture: measuring
    // starts at the start after it.
    constexpr int kPlaces = 256;
    constexpr int kPicturesEach = 2;
    constexpr qint64 kLookFor = 16LL * 1024 * 1024;   // past damage, at most
    double perByte = 0;
    int measured = 0;
    for (int i = 0; i < kPlaces; ++i) {
        if (goOn && !goOn())
            return std::nullopt;
        if (bytes.cut())
            return std::nullopt;   // cut shorter meanwhile
        const qint64 place = size / kPlaces * i;
        // Up to 16 MB of damage is searched: in parts, asking between.
        qint64 p = nextPictureAsking(bytes, place, std::min(size, place + kLookFor), goOn);
        if (p >= 0)
            p = nextPictureAsking(bytes, pastHeader(bytes, p, size), std::min(size, p + kLookFor), goOn);
        if (p == -2)
            return std::nullopt;
        qint64 pictureBytes = 0;
        int pictures = 0;
        for (; p >= 0 && pictures < kPicturesEach; ++pictures) {
            const qint64 next
                = nextPictureAsking(bytes, pastHeader(bytes, p, size), std::min(size, p + kLookFor), goOn);
            if (next == -2)
                return std::nullopt;
            if (next < 0)
                break;
            pictureBytes += next - p;
            p = next;
        }
        if (pictures > 0) {
            perByte += double(pictures) / pictureBytes;
            ++measured;
        }
    }
    if (bytes.cutNow())
        return std::nullopt;   // cut shorter meanwhile
    if (measured < kPlaces / 2)
        return std::nullopt;   // hardly any pictures where they were looked for
    return double(size) * perByte / measured;
}

namespace {

// Start codes of MPEG-1 and MPEG-2 video (ISO/IEC 13818-2, 6.2).
constexpr int kPicture = 0x00;
constexpr int kSliceFirst = 0x01;
constexpr int kSliceLast = 0xAF;
constexpr int kSequenceHeader = 0xB3;
constexpr int kExtension = 0xB5;
constexpr int kSequenceEnd = 0xB7;

// FFmpeg's ff_mpeg12_frame_rate_tab: the sequence header's frame rate
// code, with the unofficial ones FFmpeg also reads (9-13). 0 and 14-15
// state none.
constexpr std::array<std::array<int, 2>, 16> kMpegVideoRates{{{0, 0},
                                                              {24000, 1001},
                                                              {24, 1},
                                                              {25, 1},
                                                              {30000, 1001},
                                                              {30, 1},
                                                              {50, 1},
                                                              {60000, 1001},
                                                              {60, 1},
                                                              {15, 1},
                                                              {5, 1},
                                                              {10, 1},
                                                              {12, 1},
                                                              {15, 1},
                                                              {0, 0},
                                                              {0, 0}}};

// The next start code (00 00 01 xx) at or after `from`: where its 00 00 01
// starts, or -1 if none is left, the file was cut shorter meanwhile
// (bytes.cut()) or goOn says to stop. Searches a window at a time for the
// 01, then looks back, and asks goOn at each window: a long stretch with
// no start code, like a preallocated file's zeros, takes a while to read.
qint64 nextStartCode(FileBytes &bytes, qint64 from, qint64 size, const std::function<bool()> &goOn)
{
    for (qint64 p = from; p + 4 <= size;) {
        if (goOn && !goOn())
            return -1;
        const uchar *data = bytes.at(p, 4);
        if (!data)
            return -1;
        const qint64 n = std::min(bytes.until(), size) - p;   // 4 at least
        // A 01 at i (2 <= i < n - 1) with 00 00 before it.
        const void *one = std::memchr(data + 2, 0x01, size_t(n - 3));
        if (!one) {
            p += n - 3;
            continue;
        }
        const qint64 i = static_cast<const uchar *>(one) - data;
        if (data[i - 1] == 0 && data[i - 2] == 0)
            return p + i - 2;
        p += i - 1;
    }
    return -1;
}

} // namespace

std::optional<double> countMpegVideo(const QString &path, const std::function<bool()> &goOn, double *perPicture)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;   // a read would download it all first
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    // FFmpeg's raw MPEG video reader looks at the start of a file for its
    // sequence header: one must come before any picture, near the start.
    const qint64 first = nextStartCode(bytes, 0, std::min(size, qint64(64 * 1024)), goOn);
    {
        const uchar *code = first >= 0 ? bytes.at(first, 4) : nullptr;
        if (!code || code[3] != kSequenceHeader)
            return std::nullopt;
    }
    // How FFmpeg times them (libavcodec/mpegvideo_parser.c, the same in
    // FFmpeg 6.1 to 8.0): its parser cuts the stream into packets, each
    // one picture's or one pair of fields' (mpeg1_find_frame_end()), and
    // gives each one (1 + repeat_pict) fields' time at the frame rate the
    // sequence header last said (libavformat compute_frame_duration()), so
    // a film with no times of its own gets them from its pictures. A
    // packet's repeat_pict is its first picture coding extension's before
    // its first slice (mpegvideo_extract_headers()), or the last packet's
    // if it has none there: 1, a frame's two fields; 2, three, where the
    // first field is shown again (3:2 pulldown on interlaced video); 3 or
    // 5, two or three frames, in a progressive sequence. MPEG-1, and a
    // packet of two fields, has 1.
    double seconds = 0;
    qint64 pictureCodes = 0;  // picture start codes, as countRawPictureStarts() finds them
    int rate = 0;             // the sequence header's frame rate code
    int rateN = 1, rateD = 1; // and its extension's (MPEG-2)
    bool mpeg2 = false;
    bool progressiveSequence = false;
    int repeatPict = 0;       // FFmpeg's parser starts with none
    // The packet being read: FFmpeg's frame_start_found (0: its start, up
    // to its first slice; 1 and 3: in a picture coding extension's bytes;
    // 2: after the first of two fields' extension; 4: past its first
    // slice, looking for its end), whether it has any start code yet, and
    // whether its headers are still read (up to its first slice).
    int found = 0;
    bool open = false;
    bool reading = true;
    int pictureExtensions = 0;
    bool unknownRate = false;
    // Fields counted at one rate, added up once the rate changes, so that
    // 750 pictures at 25 a second come to 30 s, not a hair under it.
    qint64 fields = 0;
    std::array<int, 3> fieldsRate{0, 1, 1};
    const auto addFields = [&] {
        if (fields > 0) {
            const auto &[num, den] = kMpegVideoRates[fieldsRate[0]];
            seconds += double(fields) * den * fieldsRate[2] / (2.0 * num * fieldsRate[1]);
        }
        fields = 0;
    };
    const auto finish = [&] {
        if (!open)
            return;
        if (!mpeg2 || pictureExtensions > 1)
            repeatPict = 1;
        if (rate == 0) {
            unknownRate = true;
        } else {
            if (fieldsRate != std::array<int, 3>{rate, rateN, rateD}) {
                addFields();
                fieldsRate = {rate, rateN, rateD};
            }
            fields += 1 + repeatPict;
        }
        open = false;
        reading = true;
        pictureExtensions = 0;
        found = 0;
    };
    for (qint64 at = first; at >= 0; at = nextStartCode(bytes, at + 3, size, goOn)) {
        // At each start code: on a slow drive reading its pages takes the
        // time, and the app's exit waits for this to stop.
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        // The start code, and the 7 bytes after it that a header needs
        // (fewer at the end of the file).
        const qint64 n = std::min<qint64>(11, size - at);
        const uchar *c = bytes.at(at, n);
        if (!c)
            break;
        const int code = c[3];
        const uchar *b = c + 4;
        const qint64 left = n - 4;
        if (code == kPicture)
            ++pictureCodes;
        const bool slice = code >= kSliceFirst && code <= kSliceLast;
        // Where the packet ends (mpeg1_find_frame_end()): at the end of a
        // sequence, which is its last code (or alone, a packet of its own);
        // else at the first start code past its first slice that isn't a
        // slice's, which starts the next one.
        if (code == kSequenceEnd) {
            open = true;
            finish();
            // Any bytes after it, even with no start code in them, like a
            // file's zeros at its end, are a packet FFmpeg times too.
            open = at + 4 < size;
            continue;
        }
        if (found == 4 && !slice)
            finish();
        open = true;
        if (found == 0 && slice)
            found = 4;
        if (found == 2 && code == kSequenceHeader)
            found = 0;
        if (found < 4 && code == kExtension && left >= 3) {
            ++found;   // 1 or 3
            if ((b[0] >> 4) != 8)
                --found;   // not a picture's
            else if ((b[2] & 3) == 3)
                found = 0;   // a frame's
            else
                found = (found + 1) & 3;   // a field's: the first (2) or the second (0)
        }
        // The packet's headers, up to its first slice
        // (mpegvideo_extract_headers()).
        if (!reading)
            continue;
        if (slice) {
            reading = false;
            continue;
        }
        // FFmpeg reads no header cut short by the end of the file
        // (mpegvideo_extract_headers()), so neither does this.
        if (code == kSequenceHeader && left >= 7) {
            rate = b[3] & 0xF;
            if (kMpegVideoRates[rate][0] == 0)
                rate = 0;
            rateN = rateD = 1;
            mpeg2 = false;
        } else if (code == kExtension && left >= 1) {
            const int type = b[0] >> 4;
            if (type == 1 && left >= 6) {   // sequence extension
                progressiveSequence = b[1] & 0x08;
                rateN = ((b[5] >> 5) & 3) + 1;
                rateD = (b[5] & 0x1F) + 1;
                mpeg2 = true;
            } else if (type == 8 && left >= 5) {   // picture coding extension
                const bool topFirst = b[3] & 0x80;
                const bool repeatFirst = b[3] & 0x02;
                const bool progressiveFrame = b[4] & 0x80;
                repeatPict = 1;
                if (repeatFirst) {
                    if (progressiveSequence)
                        repeatPict = topFirst ? 5 : 3;
                    else if (progressiveFrame)
                        repeatPict = 2;
                }
                ++pictureExtensions;
            }
        }
    }
    finish();
    addFields();
    // Told to stop, or the file was cut shorter meanwhile: what was counted
    // is no count of the file as it is. A rate FFmpeg doesn't know gives it
    // no time to count by.
    if (bytes.cutNow() || unknownRate || !(seconds > 0))
        return std::nullopt;
    if (goOn && !goOn())
        return std::nullopt;
    if (perPicture)
        *perPicture = pictureCodes > 0 ? seconds / double(pictureCodes) : 0;
    return seconds;
}

namespace {

// The bits of a header, most significant first, as FFmpeg's bit reader
// reads them: past the bytes there are, zeros (FFmpeg pads what it reads
// with them), so a header cut off by the end of a file reads as FFmpeg
// reads it.
class HeaderBits
{
public:
    HeaderBits(const uchar *data, qint64 size)
        : m_data(data)
        , m_bits(size * 8)
    {
    }

    quint32 get(int n)
    {
        quint32 v = 0;
        for (int i = 0; i < n; ++i, ++m_at)
            v = (v << 1) | (m_at < m_bits ? (m_data[m_at >> 3] >> (7 - (m_at & 7))) & 1 : 0);
        return v;
    }
    bool get1() { return get(1) != 0; }
    quint32 show(int n)
    {
        const qint64 at = m_at;
        const quint32 v = get(n);
        m_at = at;
        return v;
    }
    void skip(int n) { m_at += n; }
    // True once the bits read run past the bytes there are.
    bool past() const { return m_at > m_bits; }

private:
    const uchar *m_data;
    qint64 m_bits;
    qint64 m_at = 0;
};

// FFmpeg's raw video readers (libavformat rawdec.c, av1dec.c) time their
// packets in 1/1200000 s.
constexpr qint64 kRawTicks = 1200000;
// What they read at once (rawdec.c's raw_packet_size).
constexpr qint64 kRawChunk = 1024;
// A packet's time at `num`/`den` frames a second, in those ticks, as
// libavformat's compute_frame_duration() gives it (rounded down): none at
// 1000 frames a second or more, where it gives none.
qint64 rawTicks(qint64 num, qint64 den)
{
    if (num <= 0 || den <= 0 || den * 1000 <= num)
        return 0;
    return den * kRawTicks / num;
}

// Reads a file from its start a window at a time, for a count that looks
// at every byte, asking goOn at each window (and the count at each picture
// it finds): nullptr once told to stop, or the file was cut shorter
// meanwhile. `n` is the window's size.
const uchar *nextWindow(FileBytes &bytes, qint64 pos, qint64 *n, const std::function<bool()> &goOn)
{
    if (goOn && !goOn())
        return nullptr;
    *n = std::min(FileBytes::kWindow, bytes.size() - pos);
    return bytes.at(pos, *n);
}

// The frame rate an H.263 picture header states, as FFmpeg's decoder
// reads it (libavcodec/ituh263dec.c, ff_h263_decode_picture_header(), the
// same in FFmpeg 6.1 to 9.1): 30000/1001 (H.263's own), or an H.263+
// custom picture clock. Nothing where the header is broken, or an H.263+
// header that doesn't update the picture format (it keeps the rate before).
std::optional<std::pair<qint64, qint64>> h263Rate(FileBytes &bytes, qint64 at)
{
    const qint64 n = std::min<qint64>(16, bytes.size() - at);
    const uchar *data = bytes.at(at, n);
    if (!data)
        return std::nullopt;
    HeaderBits b(data, n);
    if (b.get(22) != 0x20)
        return std::nullopt;
    b.skip(8);   // temporal reference
    if (!b.get1() || b.get1())
        return std::nullopt;   // PTYPE's first bits, 1 then 0
    b.skip(3);
    // ff_h263_format: sub-QCIF to 16CIF; 0, 6 and 7 state no size.
    static constexpr std::array<bool, 8> kSized{false, true, true, true, true, true, false, false};
    int format = int(b.get(3));
    if (format != 7 && format != 6) {
        b.skip(2);
        if (!kSized[size_t(format)] || b.get1())
            return std::nullopt;   // no size, or arithmetic coding (FFmpeg reads neither)
        return std::pair<qint64, qint64>{30000, 1001};
    }
    const int ufep = int(b.get(3));
    bool customClock = false;
    if (ufep == 1) {
        format = int(b.get(3));
        customClock = b.get1();
        b.skip(10 + 1 + 3);   // the other options, then two reserved fields
    } else if (ufep != 0) {
        return std::nullopt;
    }
    const int type = int(b.get(3));
    if (type > 3 && type != 7)
        return std::nullopt;
    b.skip(2 + 1 + 4);
    if (ufep == 0)
        return std::nullopt;   // the rate before stands
    if (format == 6) {
        const int aspect = int(b.get(4));
        const quint32 width = (b.get(9) + 1) * 4;
        b.skip(1);
        const quint32 height = b.get(9) * 4;
        if (aspect == 15)
            b.skip(16);
        if (!width || !height)
            return std::nullopt;
    } else if (!kSized[size_t(format)]) {
        return std::nullopt;
    }
    if (!customClock)
        return std::pair<qint64, qint64>{30000, 1001};
    const qint64 den = (1000 + b.get(1)) * qint64(b.get(7));
    if (den == 0)
        return std::nullopt;
    const qint64 g = std::gcd(den, qint64(1800000));
    return std::pair<qint64, qint64>{1800000 / g, den / g};
}

} // namespace

std::optional<double> countH261Video(const QString &path, const std::function<bool()> &goOn, double *perPicture)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    // FFmpeg's H.261 parser (libavcodec/h261_parser.c, the same in FFmpeg
    // 6.1 to 9.1) makes a packet of each picture: it starts at a picture
    // start code (20 bits, 0000 0000 0000 0001 0000, at any bit: H.261
    // isn't aligned to bytes) and ends at the next. Its state starts at 0,
    // as here. Bytes before the first belong to the first picture.
    quint32 state = 0;
    qint64 pictures = 0;
    for (qint64 pos = 0, n = 0; pos < bytes.size(); pos += n) {
        const uchar *data = nextWindow(bytes, pos, &n, goOn);
        if (!data)
            return std::nullopt;
        for (qint64 i = 0; i < n; ++i) {
            state = (state << 8) | data[i];
            // 15 zero bits, at whatever bit they start, hold this byte's
            // low 7.
            if ((state >> 16) & 0x7F)
                continue;
            for (int j = 0; j < 8; ++j) {
                if (((state >> j) & 0xFFFFF0) == 0x000100) {
                    ++pictures;
                    // At each picture too: a slow drive's reading.
                    if (goOn && !goOn())
                        return std::nullopt;
                    pauseForTests();
                    break;
                }
            }
        }
    }
    if (bytes.cutNow() || pictures == 0 || (goOn && !goOn()))
        return std::nullopt;
    // H.261 states no rate: FFmpeg's decoder gives it 30000/1001, the
    // rate its cameras film at, from the start in FFmpeg 8.0 and 9.1 (6.1
    // only once the first picture is decoded, so the first packets are
    // timed at the raw reader's 25 a second: 7 ms more for each).
    if (perPicture)
        *perPicture = double(rawTicks(30000, 1001)) / kRawTicks;
    return double(pictures * rawTicks(30000, 1001)) / kRawTicks;
}

std::optional<double> countH263Video(const QString &path, const std::function<bool()> &goOn, double *perPicture)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    // FFmpeg's H.263 parser (libavcodec/h263_parser.c, the same in FFmpeg
    // 6.1 to 9.1) makes a packet of each picture, from a picture start
    // code (22 bits, aligned to a byte: 00 00 80 to 00 00 83) to the next;
    // its state starts at 0, as here.
    quint32 state = 0;
    qint64 pictures = 0;
    // The packets that FFmpeg's parser ends in the same read of 1024 bytes
    // (rawdec.c's raw_packet_size) as it ends the first one: their end,
    // the next start code, is found in it. `firstRead`: that read, by its
    // start (none until a second picture starts).
    qint64 early = 0;
    qint64 firstRead = -1;
    // Where the first pictures' start codes are, for their headers.
    std::vector<qint64> starts;
    for (qint64 pos = 0, n = 0; pos < bytes.size(); pos += n) {
        const uchar *data = nextWindow(bytes, pos, &n, goOn);
        if (!data)
            return std::nullopt;
        for (qint64 i = 0; i < n; ++i) {
            state = (state << 8) | data[i];
            if ((state >> 10) != 0x20)
                continue;
            ++pictures;
            if (goOn && !goOn())
                return std::nullopt;
            pauseForTests();
            if (pictures == 2)
                firstRead = (pos + i) / kRawChunk;
            if (pictures > 1 && (pos + i) / kRawChunk == firstRead)
                ++early;
            if (starts.size() < 16 && pos + i >= 3)
                starts.push_back(pos + i - 3);
        }
    }
    if (bytes.cutNow() || pictures == 0 || (goOn && !goOn()))
        return std::nullopt;
    // Each packet lasts a frame at the rate FFmpeg's decoder last read in
    // a picture header as FFmpeg first looked at the file (the first
    // pictures). FFmpeg times a packet as its parser finds its end, before
    // its decoder has read any header: the first packet, and those that end
    // in the same read as it (libavformat's parse_packet() and
    // compute_pkt_fields()), get the raw reader's 25 a second. Where the
    // first picture is bigger than a read, that is the first two or more:
    // a first picture of 4184 bytes, at 12 a second, with the next ending
    // in the same read, read 0.03 s long by one (FFmpeg 6.1 and 8.0).
    std::pair<qint64, qint64> rate{25, 1};
    for (const qint64 at : starts) {
        if (const auto stated = h263Rate(bytes, at)) {
            rate = *stated;
            break;
        }
    }
    const qint64 ticks = rawTicks(rate.first, rate.second);
    if (ticks == 0 || bytes.cut())
        return std::nullopt;   // a rate FFmpeg times nothing at
    early = std::max<qint64>(early, 1);
    if (perPicture)
        *perPicture = double(ticks) / kRawTicks;
    return double(early * rawTicks(25, 1) + (pictures - early) * ticks) / kRawTicks;
}

namespace {

// MPEG-4 Part 2 start codes (ISO/IEC 14496-2, 6.2.1).
constexpr int kVolFirst = 0x20;
constexpr int kVolLast = 0x2F;
constexpr int kVisualObjectSequence = 0xB0;
constexpr int kGroupOfVops = 0xB3;
constexpr int kVop = 0xB6;

// What FFmpeg's MPEG-4 parser keeps from one header to the next
// (libavcodec/mpeg4videodec.c: decode_vol_header(), decode_vop_header()).
struct Mpeg4Clock {
    qint64 resolution = 0;    // vop_time_increment_resolution: ticks a second
    qint64 fixedIncrement = 1;   // fixed_vop_time_increment, or 1
    int incrementBits = 0;
    int spriteUsage = 0;
    qint64 timeBase = 0;      // whole seconds
    qint64 lastTimeBase = 0;
    qint64 time = 0;
};

enum class Mpeg4Header { Read, Broken, Studio };

Mpeg4Header readVol(HeaderBits &b, Mpeg4Clock &c)
{
    b.skip(1);   // random_accessible_vol
    const int objectType = int(b.get(8));
    if (objectType == 14 || objectType == 15)
        return Mpeg4Header::Studio;   // studio profile: another syntax
    int verId = 1;
    if (b.get1()) {
        verId = int(b.get(4));
        b.skip(3);
    }
    if (b.get(4) == 15)
        b.skip(16);   // pixel aspect ratio
    if (b.get1()) {   // vol_control_parameters
        b.skip(3);
        if (b.get1())
            b.skip(79);   // vbv_parameters
    }
    const int shape = int(b.get(2));
    if (shape == 3 && verId != 1)
        b.skip(4);
    b.skip(1);
    const qint64 resolution = b.get(16);
    if (resolution == 0)
        return Mpeg4Header::Broken;   // FFmpeg reads no picture after it
    c.resolution = resolution;
    c.incrementBits = 1;
    while ((qint64(1) << c.incrementBits) < resolution)
        ++c.incrementBits;   // av_log2(resolution - 1) + 1, at least 1
    b.skip(1);
    c.fixedIncrement = b.get1() ? b.get(c.incrementBits) : 1;
    if (shape != 2) {   // not binary only
        if (shape == 0)
            b.skip(1 + 13 + 1 + 13 + 1);   // width, height
        b.skip(2);   // interlaced, obmc_disable
        c.spriteUsage = int(verId == 1 ? b.get(1) : b.get(2));
    }
    return Mpeg4Header::Read;
}

// The time a picture (VOP) states, in the resolution's ticks, as
// decode_vop_header() reads it, up to its time increment.
void readVopTime(HeaderBits &b, Mpeg4Clock &c)
{
    const int type = int(b.get(2));   // I, P, B, S
    qint64 seconds = 0;
    while (b.get1() && !b.past())
        ++seconds;   // modulo_time_base
    b.skip(1);
    if (c.incrementBits == 0 || !(b.show(c.incrementBits + 1) & 1)) {
        // FFmpeg's guess where the bits don't fit (no VOL header before):
        // the bits after the increment that look like what follows it.
        for (c.incrementBits = 1; c.incrementBits < 16; ++c.incrementBits) {
            if (type == 1 || (type == 3 && c.spriteUsage == 2)) {
                if ((b.show(c.incrementBits + 6) & 0x37) == 0x30)
                    break;
            } else if ((b.show(c.incrementBits + 5) & 0x1F) == 0x18) {
                break;
            }
        }
    }
    const qint64 increment = b.get(c.incrementBits);
    if (type != 2) {
        c.lastTimeBase = c.timeBase;
        c.timeBase += seconds;
        c.time = c.timeBase * c.resolution + increment;
    } else {
        c.time = (c.lastTimeBase + seconds) * c.resolution + increment;
    }
}

} // namespace

std::optional<double> countMpeg4Video(const QString &path, const std::function<bool()> &goOn, double *perPicture)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    // FFmpeg's MPEG-4 parser (libavcodec/mpeg4video_parser.c, the same in
    // FFmpeg 6.1 to 9.1) makes a packet of each picture (VOP) with the
    // headers before it, and, for a raw stream, stamps it with the time
    // its header states (modulo_time_base and vop_time_increment, from the
    // last GOV header's time code, at the VOL header's resolution): such a
    // stream keeps its own times, gaps and all. The length is from the
    // first picture's time to the end of the last picture shown, which
    // lasts a frame at the VOL header's fixed rate. (With no fixed rate,
    // the clock's ticks a second are FFmpeg's frame rate, and at 1000 or
    // more, as 30000 for 29.97, it gives the picture no time: then its
    // frame is the shortest gap between the last pictures' times. Not the
    // gap before the last time shown: a film cut after a P picture, before
    // the B pictures that come before it, read that P's gap, two frames
    // more, 0.1 s at 29.97 with two B pictures.)
    Mpeg4Clock clock;
    bool volInPacket = false;   // FFmpeg reads one VOL header a packet
    bool broken = false;        // and no picture after a broken one
    bool any = false;
    qint64 first = 0, last = 0, lastTicks = 0;
    // The last pictures' times, in the file's order: enough to hold the
    // last P picture's and the B pictures' before it.
    std::array<qint64, 16> recent{};
    size_t recentCount = 0;
    for (qint64 at = nextStartCode(bytes, 0, size, goOn); at >= 0; at = nextStartCode(bytes, at + 3, size, goOn)) {
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const qint64 n = std::min<qint64>(48, size - at);
        const uchar *c = bytes.at(at, n);
        if (!c)
            break;
        const int code = c[3];
        HeaderBits b(c + 4, n - 4);
        if (code == kVop) {
            if (!broken && clock.resolution > 0) {
                readVopTime(b, clock);
                // av_rescale_q() to FFmpeg's ticks, rounded to the nearest.
                const qint64 pts = (clock.time * kRawTicks + clock.resolution / 2) / clock.resolution;
                // FFmpeg's start: the first picture's time, in the file's
                // order. B pictures before it (an open GOP's, where the film
                // was cut) can't be decoded: their time isn't shown.
                if (!any)
                    first = pts;
                if (!any || pts > last) {
                    last = pts;
                    lastTicks = rawTicks(clock.resolution, clock.fixedIncrement);
                }
                recent[recentCount++ % recent.size()] = pts;
                any = true;
            }
            volInPacket = false;
            broken = false;
            continue;
        }
        if (broken)
            continue;
        if (code >= kVolFirst && code <= kVolLast && !volInPacket) {
            volInPacket = true;
            const Mpeg4Header read = readVol(b, clock);
            if (read == Mpeg4Header::Studio)
                return std::nullopt;
            broken = read == Mpeg4Header::Broken;
        } else if (code == kGroupOfVops && b.show(23) != 0) {
            const qint64 hours = b.get(5);
            const qint64 minutes = b.get(6);
            b.skip(1);
            clock.timeBase = b.get(6) + 60 * (minutes + 60 * hours);
        } else if (code == kVisualObjectSequence && b.show(4) == 14) {
            const int level = int(b.show(8) & 0xF);
            if (level > 0 && level < 9)
                return std::nullopt;   // studio profile
        }
    }
    if (bytes.cutNow() || !any || (goOn && !goOn()))
        return std::nullopt;
    qint64 lastFrame = lastTicks;
    if (lastFrame <= 0) {
        std::vector<qint64> times(recent.begin(), recent.begin() + std::min(recentCount, recent.size()));
        std::sort(times.begin(), times.end());
        for (size_t i = 1; i < times.size(); ++i) {
            const qint64 gap = times[i] - times[i - 1];
            if (gap > 0 && (lastFrame <= 0 || gap < lastFrame))
                lastFrame = gap;
        }
        lastFrame = std::max<qint64>(lastFrame, 0);
    }
    const double seconds = double(last + lastFrame - first) / kRawTicks;
    if (!(seconds > 0))
        return std::nullopt;
    if (perPicture)
        *perPicture = double(lastFrame) / kRawTicks;
    return seconds;
}

std::optional<double> countAv1Obu(const QString &path, const std::function<bool()> &goOn)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    // Jumps from one OBU's header to the next: a small window.
    FileBytes bytes(path, 16 * 1024);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    // FFmpeg's OBU reader (libavformat/av1dec.c, with the av1_frame_merge
    // filter; the same in FFmpeg 6.1 to 9.1) makes a packet of each
    // temporal unit: a temporal delimiter OBU and the OBUs up to the next,
    // hidden frames and frames shown again by show_existing_frame with
    // them. Each lasts a frame: at the rate the last sequence header's
    // timing info stated (FFmpeg's AV1 parser, ff_av1_framerate()), and
    // with none stated yet, at the reader's 25 a second. An OBU it can't
    // read, or one cut off by the file's end, ends its reading: the
    // temporal unit it is in is never played.
    constexpr int kTemporalDelimiter = 2;
    constexpr int kSequenceHeader = 1;
    qint64 ticks = 0;
    qint64 units = 0;
    bool open = false;
    std::optional<std::pair<qint64, qint64>> rate;
    const auto close = [&] {
        if (open) {
            ticks += rate ? rawTicks(rate->first, rate->second) : rawTicks(25, 1);
            ++units;
        }
    };
    qint64 pos = 0;
    while (pos < size) {
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const qint64 n = std::min<qint64>(10, size - pos);
        const uchar *h = bytes.at(pos, n);
        if (!h)
            break;
        // The OBU header (read_obu_with_size()): a size field is needed.
        if ((h[0] & 0x80) || !(h[0] & 0x02))
            break;
        const int type = (h[0] >> 3) & 0xF;
        qint64 at = (h[0] & 0x04) ? 2 : 1;
        quint64 obuSize = 0;
        for (int i = 0; i < 8; ++i, ++at) {
            const int byte = at < n ? h[at] : 0;
            obuSize |= quint64(byte & 0x7F) << (i * 7);
            if (!(byte & 0x80)) {
                ++at;
                break;
            }
        }
        if (at > n || obuSize > quint64(std::numeric_limits<int>::max()))
            break;
        const qint64 length = at + qint64(obuSize);
        if (length > size - pos)
            break;   // cut off by the end of the file
        if (type == kTemporalDelimiter) {
            if (pos == 0 && obuSize != 0)
                return std::nullopt;   // not what FFmpeg reads as OBUs
            close();
            open = true;
        } else if (!open) {
            return std::nullopt;   // FFmpeg's reader wants a delimiter first
        } else if (type == kSequenceHeader) {
            const qint64 m = std::min<qint64>(qint64(obuSize), 24);
            const uchar *s = bytes.at(pos + at, m);
            if (!s)
                break;
            HeaderBits b(s, m);
            b.skip(3 + 1);   // seq_profile, still_picture
            if (!b.get1() && b.get1()) {   // not reduced_still_picture_header: timing_info_present_flag
                const quint64 unitsInTick = b.get(32);
                const quint64 timeScale = b.get(32);
                quint64 ticksPerPicture = 1;
                if (b.get1()) {   // equal_picture_interval: num_ticks_per_picture_minus_1 as uvlc
                    int zeros = 0;
                    while (!b.get1() && zeros < 32 && !b.past())
                        ++zeros;
                    ticksPerPicture = zeros >= 32 ? (quint64(1) << 32) : b.get(zeros) + (quint64(1) << zeros);
                }
                // ff_av1_framerate(): none where it can't be told exactly,
                // and FFmpeg then goes by 25 a second again.
                rate.reset();
                if (unitsInTick && timeScale) {
                    const quint64 num = timeScale;
                    const quint64 den = unitsInTick * ticksPerPicture;
                    const quint64 g = std::gcd(num, den);
                    if (num / g <= quint64(std::numeric_limits<int>::max())
                        && den / g <= quint64(std::numeric_limits<int>::max()))
                        rate = std::pair<qint64, qint64>{qint64(num / g), qint64(den / g)};
                }
            }
        }
        pos += length;
    }
    // At the end of the file, the last temporal unit is played too.
    if (pos == size)
        close();
    if (bytes.cutNow() || units == 0 || (goOn && !goOn()))
        return std::nullopt;
    if (rate && rawTicks(rate->first, rate->second) == 0)
        return std::nullopt;   // a rate FFmpeg times nothing at
    return double(ticks) / kRawTicks;
}

std::optional<double> musepackSv8Length(const QString &path)
{
    // As FFmpeg's reader takes it (libavformat/mpc8.c): "MPCK", then chunks
    // of a two-letter key, their size (with the key and the size) in 7 bits
    // a byte, the top bit set on all but the last, and their data. The
    // stream header ("SH") holds a CRC (4 bytes), the version (8), the
    // samples (the encoder's silence at the start among them: FFmpeg plays
    // it), that silence's count, then the rate's index in the top 3 bits
    // of the next byte.
    FileBytes bytes(path);
    if (!bytes.open(false) || bytes.size() < 10)
        return std::nullopt;
    // An ID3v2 tag first (its size is "syncsafe": 7 bits a byte), as FFmpeg
    // skips one before any reader.
    qint64 start = 0;
    if (const uchar *t = bytes.at(0, 10); t && t[0] == 'I' && t[1] == 'D' && t[2] == '3')
        start = 10 + ((qint64(t[6] & 0x7F) << 21) | ((t[7] & 0x7F) << 14) | ((t[8] & 0x7F) << 7) | (t[9] & 0x7F))
                + ((t[5] & 0x10) ? 10 : 0);
    const qint64 look = std::min<qint64>(bytes.size() - start, FileBytes::kWindow);
    const uchar *d = look >= 4 ? bytes.at(start, look) : nullptr;
    if (!d || std::memcmp(d, "MPCK", 4) != 0)
        return std::nullopt;
    qint64 pos = 4;
    const auto varlen = [&](qint64 &at) -> std::optional<qint64> {
        qint64 v = 0;
        for (int i = 0; i < 9 && at < look; ++i) {
            const uchar c = d[at++];
            v = (v << 7) | (c & 0x7F);
            if (!(c & 0x80))
                return v;
        }
        return std::nullopt;
    };
    while (pos + 2 < look) {
        const qint64 chunk = pos;
        const bool header = d[pos] == 'S' && d[pos + 1] == 'H';
        qint64 at = pos + 2;
        const std::optional<qint64> size = varlen(at);
        if (!size || *size < at - chunk)
            return std::nullopt;
        if (header) {
            at += 5;   // CRC, version
            const std::optional<qint64> samples = varlen(at);
            if (!samples || !varlen(at) || at >= look || *samples <= 0)
                return std::nullopt;
            static constexpr int kRates[4] = {44100, 48000, 37800, 32000};
            const int index = d[at] >> 5;
            if (index > 3)
                return std::nullopt;
            return double(*samples) / kRates[index];
        }
        if (d[pos] < 'A' || d[pos] > 'Z' || d[pos + 1] < 'A' || d[pos + 1] > 'Z')
            return std::nullopt;   // not a chunk's key: not SV8 as FFmpeg reads it
        // A chunk that runs past what was read is refused before its size
        // (up to 2^63 - 1) is added to its place, where it could overflow:
        // the stream header can't come after it anyway.
        if (*size > look - chunk)
            return std::nullopt;
        pos = chunk + *size;
    }
    return std::nullopt;
}

std::optional<double> countTiVo(const QString &path, const std::function<bool()> &goOn)
{
    // As FFmpeg reads it (libavformat/ty.c): 128 KB chunks. A part header
    // (F5 46 7A BD) fills a chunk of its own; any other starts with its
    // record count (8 bits, or 16 if its fourth byte's top bit is set),
    // then 16 bytes for each record (its size in 20 bits, its kind in 4, its
    // type: E0 video, C0 or BD sound; an extended record has no data), then
    // the records' data in that order. A video record that isn't a
    // continued block (kinds 02, 08, 0C) has its PES header within its
    // first bytes, and FFmpeg stamps the picture with its PTS.
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;   // a read of its end would download it first
    constexpr qint64 kChunk = 128 * 1024;
    constexpr int kLook = 32;   // chunks looked through at each end: 4 MB
    FileBytes bytes(path, kChunk);
    if (!bytes.open())
        return std::nullopt;
    const qint64 chunks = (bytes.size() + kChunk - 1) / kChunk;
    struct Times {
        std::optional<qint64> first, last;   // in the chunk's order; `last` the latest
        double frame = 0;                    // a picture's seconds, from a sequence header
    };
    const auto look = [&](qint64 index) -> std::optional<Times> {
        const qint64 at = index * kChunk;
        const qint64 n = std::min(kChunk, bytes.size() - at);
        const uchar *c = bytes.at(at, n);
        if (!c || n < 4)
            return std::nullopt;
        Times t;
        if ((quint32(c[0]) << 24 | quint32(c[1]) << 16 | quint32(c[2]) << 8 | c[3]) == 0xF5467ABDu)
            return t;   // a part header
        const int records = (c[3] & 0x80) ? (c[1] << 8 | c[0]) : c[0];
        qint64 data = 4 + qint64(records) * 16;
        if (data > n)
            return std::nullopt;
        for (int r = 0; r < records; ++r) {
            const uchar *h = c + 4 + r * 16;
            if (h[0] & 0x80)
                continue;   // extended data, no bytes of its own
            const qint64 size = (qint64(h[0]) << 12) | (qint64(h[1]) << 4) | (h[2] >> 4);
            const int kind = h[2] & 0x0F;
            if (data + size > n)
                break;
            if (h[3] == 0xE0 && kind != 0x02 && kind != 0x08 && kind != 0x0C && size > 4) {
                const uchar *rec = c + data;
                for (int o = 0; o < 5 && o + 14 <= size; ++o) {
                    if (rec[o] || rec[o + 1] || rec[o + 2] != 1 || rec[o + 3] != 0xE0)
                        continue;
                    const uchar *p = rec + o + 9;   // the PES header's PTS
                    const qint64 pts = (qint64((p[0] >> 1) & 7) << 30) | (qint64((p[1] << 8 | p[2]) >> 1) << 15)
                                       | ((p[3] << 8 | p[4]) >> 1);
                    if (!t.first)
                        t.first = pts;
                    // The latest, across the 33 bits' wrap.
                    if (!t.last || ((pts - *t.last) & ((qint64(1) << 33) - 1)) < (qint64(1) << 32))
                        t.last = pts;
                    break;
                }
                // A sequence header among the picture's bytes: its frame
                // rate code (MPEG-2's table).
                if (t.frame <= 0) {
                    static const double kRates[] = {0, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 50,
                                                    60000.0 / 1001, 60};
                    for (qint64 i = 0; i + 8 <= std::min<qint64>(size, 64); ++i) {
                        const uchar *q = c + data + i;
                        if (q[0] == 0 && q[1] == 0 && q[2] == 1 && q[3] == 0xB3) {
                            const int code = q[7] & 0x0F;
                            if (code >= 1 && code <= 8)
                                t.frame = 1.0 / kRates[code];
                            break;
                        }
                    }
                }
            }
            data += size;
        }
        return t;
    };
    std::optional<qint64> first, last;
    double frame = 0;
    for (qint64 i = 0; i < std::min<qint64>(chunks, kLook) && !first; ++i) {
        if (goOn && !goOn())
            return std::nullopt;
        if (const std::optional<Times> t = look(i)) {
            first = t->first;
            frame = t->frame;
        }
    }
    for (qint64 i = chunks - 1; i >= std::max<qint64>(0, chunks - kLook) && !last; --i) {
        if (goOn && !goOn())
            return std::nullopt;
        if (const std::optional<Times> t = look(i))
            last = t->last;
    }
    if (bytes.cutNow() || !first || !last)
        return std::nullopt;
    const qint64 ticks = (*last - *first) & ((qint64(1) << 33) - 1);
    // Its last picture shows for a picture's time too. A span past a day
    // is no recording's: times that start again part-way (a recording
    // joined from two), not counted.
    const double seconds = double(ticks) / 90000 + frame;
    if (!(seconds > 0) || seconds > 24 * 3600)
        return std::nullopt;
    return seconds;
}

std::optional<double> countFlic(const QString &path, const std::function<bool()> &goOn)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    // Jumps from one chunk's header to the next: a small window.
    FileBytes bytes(path, 16 * 1024);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    // As FFmpeg's FLIC reader reads it (libavformat/flic.c, the same in
    // FFmpeg 6.1 to 8.0 and on its master, 17 December 2026): a 128-byte
    // header, then chunks of a 6-byte preamble (a size, which counts the
    // preamble, and a type). Each frame chunk (0xF1FA, or 0xF5FA) is a
    // picture, numbered from 0 as read; the clock's tick is one of:
    //   - X-COM: Terror from the Deep (the first chunk is sound, 0xAAAA):
    //     the size of that sound chunk, at 22050 samples a second;
    //   - Magic Carpet (a frame chunk's type at byte 0x10, where the speed
    //     would be): 5/70 s, its chunks from byte 12;
    //   - an Autodesk Animator .fli (0xAF11): the speed at 0x10 (5 if 0)
    //     in 1/70 s;
    //   - a .flc (0xAF12) or .flx (0xAF44): the speed in ms.
    // The header's own count of frames (at 6) leaves out the "ring" frame
    // Animator adds at the end, back to the first picture, which FFmpeg
    // plays as one more picture: the frames are counted as FFmpeg reads
    // them instead.
    const uchar *h = bytes.at(0, 128 + 6);
    if (!h)
        return std::nullopt;
    const auto le16 = [](const uchar *p) { return quint32(p[0]) | quint32(p[1]) << 8; };
    const auto le32 = [&](const uchar *p) { return le16(p) | le16(p + 2) << 16; };
    const quint32 magic = le16(h + 4);
    quint32 speed = le32(h + 0x10);
    if (speed == 0)
        speed = 5;
    double tick = 0;
    qint64 pos = 128;
    if (le16(h + 128 + 4) == 0xAAAA) {
        tick = double(le32(h + 128)) / 22050;
    } else if (le16(h + 0x10) == 0xF1FA) {
        tick = 5.0 / 70;
        pos = 12;
    } else if (magic == 0xAF11) {
        tick = speed / 70.0;
    } else if (magic == 0xAF12 || magic == 0xAF44) {
        tick = speed / 1000.0;
    } else {
        return std::nullopt;
    }
    if (!(tick > 0))
        return std::nullopt;
    qint64 frames = 0;
    while (pos + 6 <= size) {
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const uchar *c = bytes.at(pos, 6);
        if (!c)
            return std::nullopt;
        const qint64 chunk = le32(c);
        const quint32 type = le16(c + 4);
        if (chunk < 6)
            break;   // FFmpeg would read it over and over: no further chunk is reached
        if (type == 0xF1FA || type == 0xF5FA) {
            if (chunk > size - pos)
                break;   // a frame cut off by the file's end: not played
            ++frames;
            pos += chunk;
        } else if (type == 0xAAAA) {
            pos += 6 + 10 + chunk;   // FFmpeg's sound chunk: a 10-byte header its size leaves out
        } else {
            pos += chunk;
        }
    }
    if (bytes.cutNow() || frames == 0 || (goOn && !goOn()))
        return std::nullopt;
    return frames * tick;
}

std::optional<double> countTrueHd(const QString &path, const std::function<bool()> &goOn)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    // As FFmpeg reads it (libavformat/mlpdec.c, libavcodec/mlp_parser.c and
    // mlp_parse.c, the same in FFmpeg 6.1 to 8.0 and on its master, 18
    // December 2026): access units one after another, each starting with
    // 4 bytes, a parity nibble and its length in 16-bit words (12 bits),
    // then its input timing (16 bits). Some (one in 16, as FFmpeg writes
    // them; one in 128 at most) hold a major sync next: F8 72 6F BA
    // (TrueHD) or BB (MLP), the stream's rate and the number of its
    // substreams, ending in a CRC. FFmpeg's parser starts at the first
    // major sync, and each access unit after it is a packet that lasts
    // 40 << (rate bits & 7) samples (1/1200 s at 48, 96 or 192 kHz,
    // 1/1102.5 s at 44.1, 88.2 or 176.4 kHz), in the time of the stream's
    // first rate. It drops an access unit that fails its check (a major
    // sync's CRC, another's parity nibble over its header and its
    // substreams' headers, a length of 0) and searches for the next major
    // sync from the byte after that unit's start, and a last unit the file
    // cuts off. Counted as FFmpeg's packets were, in 30 s files cut, with
    // a junk start, a broken CRC, a broken parity and a length of 0 (ffprobe
    // with FFmpeg 6.1, 18 December 2026).
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    const auto be16 = [](const uchar *p) { return quint32(p[0]) << 8 | p[1]; };
    const auto be32 = [&](const uchar *p) { return be16(p) << 16 | be16(p + 2); };
    const auto isSync = [&](const uchar *p) { return (be32(p) & 0xFFFFFFFE) == 0xF8726FBA; };
    // FFmpeg's CRC-16 of a major sync (ff_mlp_checksum16()): polynomial
    // 0x2D, from 0, as av_crc() gives it, its two bytes swapped.
    const auto crc = [](const uchar *p, qint64 n) {
        quint32 c = 0;
        for (qint64 i = 0; i < n; ++i) {
            c ^= quint32(p[i]) << 8;
            for (int b = 0; b < 8; ++b)
                c = (c & 0x8000) ? (c << 1) ^ 0x2D : c << 1;
        }
        c &= 0xFFFF;
        return quint32((c >> 8) | (c << 8)) & 0xFFFF;
    };
    const auto le16 = [](const uchar *p) { return quint32(p[0]) | quint32(p[1]) << 8; };
    // Each unit's samples, and the first rate (FFmpeg's time base).
    quint64 samples = 0;
    quint32 unitSamples = 0;
    int firstRate = 0;
    int substreams = 0;
    bool inSync = false;
    qint64 pos = 0;
    while (pos < size) {
        if (goOn && !goOn())
            return std::nullopt;
        if (!inSync) {
            // The next major sync, 4 bytes into a unit: a unit starts 4
            // bytes before it.
            quint32 state = 0;
            qint64 found = -1;
            for (qint64 at = pos, n = 0; at < size && found < 0; at += n) {
                const uchar *data = nextWindow(bytes, at, &n, goOn);
                if (!data)
                    return std::nullopt;
                for (qint64 i = 0; i < n; ++i) {
                    state = state << 8 | data[i];
                    const qint64 unit = at + i - 7;
                    if ((state & 0xFFFFFFFE) == 0xF8726FBA && unit >= pos) {
                        found = unit;
                        break;
                    }
                }
            }
            if (found < 0)
                break;
            pos = found;
            inSync = true;
        }
        pauseForTests();
        const uchar *head = bytes.at(pos, 4);
        if (!head)
            break;   // the file ends inside the unit's header
        const qint64 length = qint64(be16(head) & 0xFFF) * 2;
        if (length == 0) {
            inSync = false;   // FFmpeg's guard against an endless loop
            ++pos;
            continue;
        }
        if (length > size - pos)
            break;   // a unit cut off by the file's end: not played
        // A major sync, after the unit's header, is at most 28 + 2 + 15 * 2
        // bytes; the unit's header and 15 substreams' at most 4 + 15 * 4.
        const qint64 have = std::min<qint64>(length, 4 + 64);
        const uchar *u = bytes.at(pos, have);
        if (!u)
            return std::nullopt;
        bool ok = true;
        if (have >= 8 && isSync(u + 4)) {
            const uchar *m = u + 4;
            qint64 headerSize = 28;
            if (have - 4 >= 28 && m[3] == 0xBA && (m[25] & 1))
                headerSize += 2 + (m[26] >> 4) * 2;
            if (have - 4 < headerSize) {
                ok = false;
            } else if ((crc(m, headerSize - 4) ^ le16(m + headerSize - 4)) != le16(m + headerSize - 2)) {
                ok = false;
            } else {
                const int rateBits = m[3] == 0xBA ? m[4] >> 4 : m[5] >> 4;
                if (rateBits != 0xF && firstRate == 0)
                    firstRate = ((rateBits & 8) ? 44100 : 48000) << (rateBits & 7);
                unitSamples = 40u << (rateBits & 7);
                substreams = m[16] >> 4;
            }
        } else {
            // The parity nibble, over the unit's header and each
            // substream's (2 bytes, or 4 where its top bit is set).
            quint32 parity = 0;
            qint64 p = 0;
            for (int i = -1; i < substreams && ok; ++i) {
                const bool four = i < 0 || (p + 2 <= have && (u[p] & 0x80));
                const qint64 n = four ? 4 : 2;
                if (p + n > have) {
                    ok = false;   // FFmpeg reads into its padding: not a unit it plays
                    break;
                }
                for (qint64 k = 0; k < n; ++k)
                    parity ^= u[p + k];
                p += n;
            }
            if (ok && (((parity >> 4) ^ parity) & 0xF) != 0xF)
                ok = false;
        }
        if (!ok) {
            inSync = false;
            ++pos;
            continue;
        }
        samples += unitSamples;
        pos += length;
    }
    if (bytes.cutNow() || samples == 0 || firstRate == 0 || (goOn && !goOn()))
        return std::nullopt;
    return double(samples) / firstRate;
}

std::optional<double> countBluetoothSound(const QString &format, const QString &path,
                                          const std::function<bool()> &goOn)
{
    const bool aptX = format == QLatin1String("aptx");
    const bool aptXHd = format == QLatin1String("aptx_hd");
    if ((!aptX && !aptXHd && format != QLatin1String("sbc")) || cloudfiles::isCloudOnly(path))
        return std::nullopt;
    FileBytes bytes(path);
    if (!bytes.open())
        return std::nullopt;
    const qint64 size = bytes.size();
    if (aptX || aptXHd) {
        // As FFmpeg reads it (libavformat/aptxdec.c, libavcodec/aptxdec.c,
        // the same in FFmpeg 6.1 to 8.0): no header and no sync, blocks of 4
        // bytes (aptX HD: 6) one after another, each 4 stereo samples at
        // 48 kHz, the reader's own rate, as no byte of the file says one
        // (a capture made at 44.1 kHz plays faster, in FFmpeg as here).
        // Its length is its size: a 30 s file, 1,440,000 bytes (aptX HD
        // 2,160,000), decoded to 30 s (FFmpeg 6.1, 18 December 2026). The
        // whole blocks of a last packet the file's end cuts short are
        // played too. A block that fails aptX's sync check drops its
        // packet's sound (1,024 samples) but not its place in the file.
        const qint64 block = aptX ? 4 : 6;
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        if (bytes.cutNow() || size < block)
            return std::nullopt;
        return double(size / block * 4) / 48000;
    }
    // SBC and mSBC as FFmpeg reads them (libavformat/sbcdec.c,
    // libavcodec/sbc_parser.c, the same in FFmpeg 6.1 to 8.0): frames one
    // after another, each one's header saying its length and samples.
    // SBC's: 9C, then the rate (16, 32, 44.1 or 48 kHz), the blocks (4 to
    // 16), the channel mode and the subbands (4 or 8) in one byte, and the
    // bitpool in the next; each frame lasts blocks × subbands samples.
    // mSBC's (Bluetooth calls' wideband sound): AD 00 00, 57 bytes, 120
    // samples at 16 kHz. FFmpeg's parser times each frame as its header
    // says, whatever its CRC (the decoder drops its sound, not its time),
    // and stops at the first byte where no frame starts: no frame after it
    // is played (junk in the middle of a 30 s file ended it there; junk
    // before its first frame, nothing played). A last frame the file's end
    // cuts off isn't played. Counted as FFmpeg's packets were, in 30 s
    // files cut, with junk at the start and in the middle, and a broken
    // CRC (ffprobe with FFmpeg 6.1, 18 December 2026).
    static constexpr int kRates[4] = {16000, 32000, 44100, 48000};
    // Samples at each rate, timed at the end: 60,000 frames of 0.5 ms
    // added one by one came to under 30 s, shown as 0:29.
    qint64 samplesAt[4] = {};
    qint64 frames = 0;
    for (qint64 pos = 0; pos < size;) {
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const uchar *h = bytes.at(pos, std::min<qint64>(3, size - pos));
        if (!h || size - pos < 3)
            break;   // the file ends inside a frame's header
        qint64 length = 0;
        int samples = 0;
        int rate = 0;   // kRates' index
        if (h[0] == 0xAD && h[1] == 0 && h[2] == 0) {
            length = 57;
            samples = 120;
            rate = 0;   // 16 kHz
        } else if (h[0] == 0x9C) {
            const int blocks = (((h[1] >> 4) & 3) + 1) * 4;
            const int mode = (h[1] >> 2) & 3;   // mono, dual channel, stereo, joint stereo
            const int subbands = ((h[1] & 1) + 1) * 4;
            const int bitpool = h[2];
            const int channels = mode == 0 ? 1 : 2;
            length = 4 + subbands * channels / 2
                     + (((mode == 1) + 1) * blocks * bitpool + (mode == 3) * subbands + 7) / 8;
            samples = blocks * subbands;
            rate = h[1] >> 6;
        } else {
            break;   // no frame starts here: FFmpeg's parser reads no further
        }
        if (length > size - pos)
            break;   // a frame cut off by the file's end: not played
        samplesAt[rate] += samples;
        ++frames;
        pos += length;
    }
    if (bytes.cutNow() || frames == 0 || (goOn && !goOn()))
        return std::nullopt;
    double seconds = 0;
    for (int i = 0; i < 4; ++i)
        seconds += double(samplesAt[i]) / kRates[i];
    return seconds;
}

std::optional<double> countRawVideo(const QString &format, const QString &path, const std::function<bool()> &goOn,
                                    double *perPicture)
{
    if (perPicture)
        *perPicture = 0;   // not known (AV1, FLIC, TiVo, sound)
    if (format == QLatin1String("ty"))
        return countTiVo(path, goOn);
    if (format == QLatin1String("mpegvideo"))
        return countMpegVideo(path, goOn, perPicture);
    if (format == QLatin1String("m4v"))
        return countMpeg4Video(path, goOn, perPicture);
    if (format == QLatin1String("h261"))
        return countH261Video(path, goOn, perPicture);
    if (format == QLatin1String("h263"))
        return countH263Video(path, goOn, perPicture);
    if (format == QLatin1String("obu"))
        return countAv1Obu(path, goOn);
    if (format == QLatin1String("flic"))
        return countFlic(path, goOn);
    if (format == QLatin1String("truehd") || format == QLatin1String("mlp"))
        return countTrueHd(path, goOn);
    if (format == QLatin1String("aptx") || format == QLatin1String("aptx_hd") || format == QLatin1String("sbc"))
        return countBluetoothSound(format, path, goOn);
    return std::nullopt;
}

std::optional<qint64> countRawPictureStarts(const QString &format, const QString &path, qint64 from, qint64 until)
{
    // The start codes the counts above count, by the byte that ends them
    // (H.261's, at any bit, by the byte that holds its last bit).
    enum class Code { H263, H261, Mpeg4, Mpeg12 };
    Code kind;
    if (format == QLatin1String("h263"))
        kind = Code::H263;
    else if (format == QLatin1String("h261"))
        kind = Code::H261;
    else if (format == QLatin1String("m4v"))
        kind = Code::Mpeg4;
    else if (format == QLatin1String("mpegvideo"))
        kind = Code::Mpeg12;
    else
        return std::nullopt;
    if (from < 0 || until < from || cloudfiles::isCloudOnly(path))
        return std::nullopt;
    FileBytes bytes(path);
    if (!bytes.open(false))
        return std::nullopt;
    until = std::min(until, bytes.size());
    // The bytes before `from` that a code ending at it starts in: 3 for
    // 00 00 01 xx and 00 00 8x's 22 bits, 3 for H.261's 20 at any bit.
    const qint64 start = std::max<qint64>(0, from - 3);
    quint32 state = 0;
    qint64 found = 0;
    for (qint64 pos = start, n = 0; pos < until; pos += n) {
        const uchar *data = nextWindow(bytes, pos, &n, {});
        if (!data)
            return std::nullopt;
        n = std::min(n, until - pos);
        for (qint64 i = 0; i < n; ++i) {
            state = (state << 8) | data[i];
            if (pos + i < from)
                continue;
            switch (kind) {
            case Code::H263:
                if ((state >> 10) == 0x20)
                    ++found;
                break;
            case Code::H261:
                if (((state >> 16) & 0x7F) == 0) {
                    for (int j = 0; j < 8; ++j) {
                        if (((state >> j) & 0xFFFFF0) == 0x000100) {
                            ++found;
                            break;
                        }
                    }
                }
                break;
            case Code::Mpeg4:
                if (state == 0x000001B6)
                    ++found;
                break;
            case Code::Mpeg12:
                if (state == 0x00000100)
                    ++found;
                break;
            }
        }
    }
    if (bytes.cut())
        return std::nullopt;
    return found;
}

bool rawWithNoLength(const QString &format)
{
    // Each measured with mpv 0.37 (FFmpeg 6.1) and 0.41 (8.0), 30 s films:
    // the length read 1.04 to 1.2 s as each opened, and grew to 1 s past
    // the place played or seeked to. Not raw H.266 ("vvc"): FFmpeg 8.0
    // gave it no length at all, so no seek was cut short.
    // FLIC ("flic": .fli, .flc) the same: its reader states no length and
    // keeps no place but its first picture's, so mpv's length was how far
    // it had read, and a skip was cut to it: a 30 s film showed 1.04 s as
    // it opened (mpv 0.41 with FFmpeg 8.0.1, and the Windows build's
    // libmpv under Wine, 17 December 2026), and Right at 3 s landed at
    // 4.3 s (mpv 0.41).
    // And TiVo's recordings ("ty"), which FFmpeg can't seek in at all
    // (read straight through: LocalStreams.h, isTiVoRecording()): their
    // length is read from the times of their first and last pictures
    // (countTiVo()). With an estimate from the bitrate alone, a 24 s
    // recording showed 27 s, its 128 KB chunks' padding counted as film.
    // And raw Dolby TrueHD and MLP ("truehd", "mlp": .thd, .truehd,
    // .mlp): estimated from their bitrate, a 30 s song showed 0:03 of
    // 0:03 at 3.9 s in, its bar only as long as what had played (mpv's
    // length 5.2 s; the app under Wine and on Ubuntu, 17 December 2026):
    // their access units are counted (countTrueHd()).
    // And raw aptX and aptX HD, SBC and mSBC (Bluetooth captures: "aptx",
    // "aptx_hd", "sbc"): estimated from their bitrate, 30 s showed 0:19
    // (aptX) and 0:02, then 0:09 (SBC) on main (the TrueHD review, 18
    // December 2026): aptX is timed by its size, SBC's frames are counted
    // (countBluetoothSound()).
    static const QStringList kRaw = {QStringLiteral("m4v"),    QStringLiteral("h261"), QStringLiteral("h263"),
                                     QStringLiteral("obu"),    QStringLiteral("flic"), QStringLiteral("ty"),
                                     QStringLiteral("truehd"), QStringLiteral("mlp"),  QStringLiteral("aptx"),
                                     QStringLiteral("aptx_hd"), QStringLiteral("sbc")};
    return kRaw.contains(format);
}

bool lengthIsHowFarRead(const QString &format)
{
    // Sound with no index or length: AAC in LATM/LOAS, Sony's MSF and
    // Eurocom's MUSX (game music); and films: MTV and LVF
    // (cheap players' and recorders'), TechnoTrend's PVA (and TiVo's .ty,
    // read whole and counted now, as Dolby TrueHD and MLP, aptX and SBC
    // are: rawWithNoLength()).
    // 24 s samples showed 0.6 to 1.5 s as they opened and
    // 4.1 to 4.5 s three seconds in, and Right then went 0.4 to 1.5 s, not
    // 5; the bar's end kept a second or so ahead of playback (mpv 0.41 with
    // FFmpeg 8.0.1, the seek sweep on main, 17 December 2026). With the
    // estimate every skip landed. Not Adobe's Filmstrip (.flm), the same so
    // far, where a skip past what mpv had read ended it: it is read by
    // mpv's own reader of raw pictures, which knows its length
    // (localstreams::filmstripOf()). Nor Autodesk's FLIC, the same too: its
    // frames are counted (countFlic(), rawWithNoLength()), and this check
    // comes first, so with it here a 30 s film showed about 1.6 s.
    static const QStringList kRead = {QStringLiteral("loas"), QStringLiteral("msf"), QStringLiteral("musx"),
                                      QStringLiteral("mtv"),  QStringLiteral("lvf"), QStringLiteral("pva")};
    return kRead.contains(format);
}

bool soundFromStart(const QString &format, const QString &audioOnlyCodec)
{
    // Sound whose every sample is stored as a change from the one before,
    // carried from packet to packet, with nothing in the file to start
    // afresh from: FFmpeg's decoder starts those running values from zero
    // after a seek, so the sound after it is wrong to the end of the file,
    // though the seek lands where it was asked to. In the app, a skip in
    // each offered sample against the same stretch played straight through
    // (tests/formats/skip_sound.py: 3 s clips, 20 s, 10-minute and 1-hour
    // copies; mpv 0.41 with FFmpeg 8.0.1, 18 December 2026): High Voltage's
    // ALP (.tun, and .pcm, "alp", IMA ADPCM) 21 to 24 dB too quiet;
    // Capcom's MCA ("mca", Nintendo DSP ADPCM) an offset of 0.02 to 0.32 of
    // full scale; Yamaha's SMAF (.mmf, "mmf") 5 to 9 dB too loud with an
    // offset of 0.15 to 0.24; Dreamcast streams (.str, "dcstr", AICA ADPCM)
    // 2.5 to 4.6 dB too loud, an offset of 0.05 to 0.09; Olympus dictation
    // in LP mode (.dss, "dss", G.723.1) 3 dB too loud, and 4 s on a
    // full-scale offset, a loud noise (in SP mode, "dss_sp", right: not
    // here); Xilam's DERF (.adp,
    // "derf", DPCM) 5 dB too loud, an offset of 0.09; Westwood's AUD (.aud,
    // "wsaud", IMA ADPCM) is read straight through for its start
    // (localstreams::isWestwoodAud()), and a seek in what mpv holds of it
    // was wrong the same way. Decoded again from the file's start, every
    // one matched the sound played straight through (mpv's
    // hr-seek-demuxer-offset as long as the target: its reader seeks to
    // 0 s exactly, the one place ALP's reader can go back to;
    // MpvPlayer::sendSeek()). A skip to 10 s before the end of an hour's
    // file then took 0.35 s (.mmf), 0.38 s (.aud), 0.55 s (.tun) and 1.3 s
    // (.dss); of 10 minutes, 0.31 s (.str) and 0.71 s (.mca), on 4 cores.
    // Each file of the other offered types came back right after a seek,
    // or right within half a second as speech decoders settle (Speex, AMR,
    // GSM). Not G.729 (.g729, .act): its sound after a seek is as loud,
    // within 0.4 dB from 2 s on, its wave a little off, as in any player;
    // and it decodes slowly enough that a skip near the end of an hour's
    // call would take many seconds.
    static const QStringList kFromStart = {QStringLiteral("alp"),   QStringLiteral("mca"),
                                           QStringLiteral("mmf"),   QStringLiteral("dcstr"),
                                           QStringLiteral("wsaud"), QStringLiteral("dss"),
                                           QStringLiteral("derf")};
    if (format == QLatin1String("dss"))
        return audioOnlyCodec == QLatin1String("g723_1");
    return kFromStart.contains(format);
}

bool implausibleVideoLength(double seconds, qint64 bytes)
{
    return seconds > 24 * 3600 && bytes > 0 && double(bytes) / seconds < 2000;
}

Seeking seekingFor(const QString &format, double seconds, const QString &audioOnlyCodec, bool soundTimesFixed)
{
    // Measured with mpv 0.37 and FFmpeg 6.1 on 30-second files: a seek to
    // the middle, to 1 s or to the start stops the file at once (raw H.264
    // and HEVC, Dirac, MJPEG as "jpeg_pipe") or jumps to the end of what has been read so
    // far (.swf, .roq, .ra). A list, not a test seek: a failed seek can't be
    // undone, the file has to be opened again. RealAudio 14.4 alone fails
    // with or without the length in its header (a .ra written to a file
    // states none, one written to a pipe an hour); with RealVideo it seeks.
    // Both are FFmpeg's RealMedia (".RMF"), with every 14.4 packet stamped
    // 0:00: read with those times put right, 14.4 alone seeks too, landing
    // where it was asked to (a skip to 1, 2, 3 and 5.5 s in an 8 s file,
    // written to a pipe and to a file). RealAudio 1.0 (".ra" 0xfd) has no
    // packets to put right, and still fails.
    // Raw MJPEG is "jpeg_pipe" as FFmpeg guesses it (any seek stops it), and
    // "mjpeg" as the app opens a .mjpeg/.mjpg file (LocalStreams.h,
    // isRawMotionJpeg()). FFmpeg's raw Motion JPEG reader numbers the
    // pictures as it reads them, 25 a second, and finds a place by reading
    // on to it (once: it keeps the places it has read): with mpv 0.37 and
    // 0.42, a seek forward or back lands on the picture FFmpeg decodes at
    // that time, in 0.1 s through 150 MB, 1.2 s through 1.5 GB read from
    // the disk cache.
    // Vivo films ("vivo": .viv, .vivo) end at once with any seek (FFmpeg 6.1
    // to 8.0 and master: its reader has no seek of its own), though mpv
    // calls them seekable. The app reads them through its stream that can't
    // seek (LocalStreams.h, isVivo()); one read straight, under another
    // name, is held here.
    // Raw VVC / H.266 (".266", ".h266", ".vvc": "vvc") is raw H.264's and
    // HEVC's like: no index, no times, and the first skip ended the film.
    // Shorten (.shn: "shn") has neither either: the first skip ended the
    // song; nor can mpv find a place among what it has read, its packets
    // have no times (mpv 0.41 with FFmpeg 8.0.1, and the Windows build's
    // libmpv under Wine, 17 December 2026).
    static const QStringList kNoSeek = {QStringLiteral("h264"), QStringLiteral("hevc"),
                                        QStringLiteral("dirac"), QStringLiteral("jpeg_pipe"),
                                        QStringLiteral("swf"), QStringLiteral("roq"),
                                        QStringLiteral("vivo"), QStringLiteral("vvc"),
                                        QStringLiteral("shn")};
    Seeking s;
    if (kNoSeek.contains(format)) {
        s.canSeek = false;
    } else if (format == QLatin1String("rm") && !soundTimesFixed
               && (!(seconds > 0) || audioOnlyCodec == QLatin1String("ra_144"))) {
        s.canSeek = false;
        s.clockRuns = false;
    }
    s.fromStart = s.canSeek && soundFromStart(format, audioOnlyCodec);
    return s;
}

} // namespace medialength
