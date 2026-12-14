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
    // (setOpenedHookForTests()).
    bool open()
    {
        if (!m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
            return false;
        m_size = m_file.size();
        if (const auto hook = g_openedHook.load())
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
                if (stated > 0 && (statedBytes <= 0 || size - pos < statedBytes - 2 * f.bytes))
                    claimed = double(stated + 1) * f.samples / f.sampleRate;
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
    return MpegAudioCount{seconds, claimed};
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

std::optional<double> scanAvi(const QString &path, const std::function<bool()> &goOn)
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
    if (!head || !is(head, "RIFF") || !is(head + 8, "AVI "))
        return std::nullopt;

    // Walk the chunks in order, stepping into every list (the header's,
    // each stream's, `movi`, later `AVIX` parts of a big file): a list's own
    // size is often wrong in such a file (0xFFFFFFFF here), a chunk's is not.
    int stream = -1;        // the stream whose `strl` list this is
    int video = -1;         // the first video stream
    quint32 scale = 0, rate = 0;
    quint32 microSecPerFrame = 0;
    qint64 frames = 0;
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
            pos += 12;
            continue;
        }
        // Chunk names are four printable characters; anything else is
        // damage or the end of what was written.
        if (!std::all_of(c, c + 4, [](uchar ch) { return ch >= 0x20 && ch <= 0x7E; }))
            break;
        if (is(c, "avih")) {
            if (const uchar *h = at(pos + 8, 4))
                microSecPerFrame = u32(h);
        } else if (is(c, "strh")) {
            const uchar *h = at(pos + 8, 28);
            if (h && video < 0 && is(h, "vids") && u32(h + 20) > 0 && u32(h + 24) > 0) {
                video = stream;
                scale = u32(h + 20);
                rate = u32(h + 24);
            }
        } else if (video >= 0 && video < 100 && c[0] == '0' + video / 10 && c[1] == '0' + video % 10
                   && c[2] == 'd' && (c[3] == 'c' || c[3] == 'b')) {
            ++frames;   // one frame each, empty ones too (a repeated frame)
        }
        pos += 8 + qint64(chunkBytes) + (chunkBytes & 1);
    }
    if (bytes.cutNow())
        return std::nullopt;   // cut shorter meanwhile: no count of anything
    if (frames < 1)
        return std::nullopt;
    if (scale > 0 && rate > 0)
        return double(frames) * scale / rate;
    if (microSecPerFrame > 0)
        return double(frames) * microSecPerFrame / 1e6;
    return std::nullopt;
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
    static const QStringList kNoSeek = {QStringLiteral("h264"), QStringLiteral("hevc"),
                                        QStringLiteral("dirac"), QStringLiteral("jpeg_pipe"),
                                        QStringLiteral("swf"), QStringLiteral("roq")};
    Seeking s;
    if (kNoSeek.contains(format)) {
        s.canSeek = false;
    } else if (format == QLatin1String("rm") && !soundTimesFixed
               && (!(seconds > 0) || audioOnlyCodec == QLatin1String("ra_144"))) {
        s.canSeek = false;
        s.clockRuns = false;
    }
    return s;
}

} // namespace medialength
