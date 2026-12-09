#include "MediaLength.h"

#include <QFile>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <cstring>

#include <array>
#include <atomic>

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

std::optional<double> scanMpegAudio(const QString &path, const std::function<bool()> &goOn)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const qint64 size = file.size();
    const uchar *data = file.map(0, size);
    QByteArray buffer;
    if (!data) {
        // Where it can't be mapped: read whole, 1 MB at a time, asking
        // between (on a slow drive each takes a tenth of a second or more).
        constexpr qint64 kPart = 1024 * 1024;
        buffer.reserve(size);
        while (buffer.size() < size) {
            if (goOn && !goOn())
                return std::nullopt;
            const QByteArray part = file.read(std::min(kPart, size - buffer.size()));
            if (part.isEmpty())
                break;
            buffer += part;
        }
        if (buffer.size() != size)
            return std::nullopt;
        data = reinterpret_cast<const uchar *>(buffer.constData());
    }
    qint64 pos = 0;
    // An ID3v2 tag first (its size is "syncsafe": 7 bits a byte).
    if (size >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3')
        pos = 10 + ((qint64(data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) | ((data[8] & 0x7F) << 7)
                    | (data[9] & 0x7F)) + ((data[5] & 0x10) ? 10 : 0);

    // Asked at every frame, and every 64 KB of bytes that are none (a long
    // stretch of damage, a big tag or picture): on a slow drive reading
    // their pages takes the time.
    constexpr qint64 kAskEvery = 64 * 1024;
    qint64 askAt = pos + kAskEvery;
    double seconds = 0;
    qint64 frames = 0;
    int skipped = 0;
    while (pos + 4 <= size) {
        if (goOn && pos >= askAt) {
            if (!goOn())
                return std::nullopt;
            askAt = pos + kAskEvery;
        }
        const Frame f = parseHeader(data + pos);
        // A frame counts if the next one follows it (or the file ends),
        // so stray 0xFF bytes in a tag or in damage don't.
        if (f.bytes >= 4 && pos + f.bytes <= size
            && (pos + f.bytes + 4 > size || parseHeader(data + pos + f.bytes).bytes > 0
                || std::memcmp(data + pos + f.bytes, "TAG", 3) == 0)) {
            seconds += double(f.samples) / f.sampleRate;
            ++frames;
            pos += f.bytes;
            if (goOn && !goOn())
                return std::nullopt;
            askAt = pos + kAskEvery;
            pauseForTests();
            continue;
        }
        if (pos + 3 <= size && std::memcmp(data + pos, "TAG", 3) == 0 && size - pos == 128)
            break;   // ID3v1 at the end
        ++pos;
        // Not MPEG audio, or not a file worth trusting: give up early.
        if (++skipped > 64 * 1024 && frames < 16)
            return std::nullopt;
    }
    if (frames < 16)
        return std::nullopt;
    return seconds;
}

std::optional<double> scanAvi(const QString &path, const std::function<bool()> &goOn)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const qint64 size = file.size();
    const uchar *data = file.map(0, size);
    // Reads `n` bytes at `pos` (mapped, or read where mapping fails).
    uchar buf[64];
    auto at = [&](qint64 pos, int n) -> const uchar * {
        if (pos < 0 || pos + n > size)
            return nullptr;
        if (data)
            return data + pos;
        if (!file.seek(pos) || file.read(reinterpret_cast<char *>(buf), n) != n)
            return nullptr;
        return buf;
    };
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
    while (const uchar *c = at(pos, 12 <= size - pos ? 12 : 8)) {
        // At every chunk: on a slow drive reading each one's header takes
        // the time, as the chunks follow close on each other.
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
        const quint32 bytes = u32(c + 4);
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
        pos += 8 + qint64(bytes) + (bytes & 1);
    }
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
// after `from` and before `until`; -1 if none.
qint64 nextPicture(const uchar *data, qint64 from, qint64 until)
{
    for (qint64 p = from; p + 3 <= until;) {
        const void *ff = std::memchr(data + p, 0xFF, size_t(until - 2 - p));
        if (!ff)
            return -1;
        p = static_cast<const uchar *>(ff) - data;
        if (data[p + 1] == 0xD8 && data[p + 2] == 0xFF)
            return p;
        ++p;
    }
    return -1;
}

// Past the header of the picture that starts at `at`: its marker segments,
// each with its size (a thumbnail in one holds markers of its own), up to
// and with the first scan's header. Its coded data, which follows, holds no
// FF D8: a coded FF is followed by 00 or a restart marker.
qint64 pastHeader(const uchar *data, qint64 at, qint64 size)
{
    qint64 p = at + 2;
    while (p + 4 <= size && data[p] == 0xFF) {
        const uchar marker = data[p + 1];
        if (marker == 0xFF) {   // fill
            ++p;
            continue;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD9)) {   // no size
            p += 2;
            continue;
        }
        p += 2 + ((qint64(data[p + 2]) << 8) | data[p + 3]);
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
qint64 nextPictureAsking(const uchar *data, qint64 from, qint64 until, const std::function<bool()> &goOn)
{
    for (;;) {
        const qint64 end = std::min(until, from + kMotionJpegSearchPart);
        const qint64 at = nextPicture(data, from, end);
        if (at >= 0 || end >= until)
            return at;
        if (goOn && !goOn())
            return -2;
        from = end - 2;
    }
}

} // namespace

namespace {

// The file mapped (only the pages looked at are read), or, where it can't
// be, read whole up to `readUpTo` bytes; `size` is set to the bytes that
// the answer holds. Null if neither, or if it doesn't start with a JPEG
// picture.
//
// A file that a camera still writes grows meanwhile: what it held when it
// was opened is all that is looked at, never the file's size asked again
// later. The bytes past those that were mapped aren't there to read (the
// app crashed on them, SIGSEGV), and what is written after the count isn't
// in it anyway: mpv's own length grows past it as mpv reads on (MpvPlayer).
const uchar *openMotionJpeg(QFile &file, QByteArray &buffer, qint64 readUpTo, qint64 &size)
{
    size = 0;
    if (!file.open(QIODevice::ReadOnly))
        return nullptr;
    const qint64 bytes = file.size();
    if (bytes < 4)
        return nullptr;
    const uchar *data = file.map(0, bytes);
    if (const auto hook = g_openedHook.load())
        hook(file.fileName());
    if (!data) {
        if (bytes > readUpTo)
            return nullptr;
        buffer = file.read(bytes);
        if (buffer.size() != bytes)
            return nullptr;
        data = reinterpret_cast<const uchar *>(buffer.constData());
    }
    if (nextPicture(data, 0, 3) != 0)
        return nullptr;
    size = bytes;
    return data;
}

} // namespace

std::optional<double> countMotionJpeg(const QString &path, const std::function<bool()> &goOn)
{
    QFile file(path);
    QByteArray buffer;
    qint64 size = 0;
    const uchar *data = openMotionJpeg(file, buffer, kMotionJpegQuickCountBytes, size);
    if (!data)
        return std::nullopt;
    double pictures = 0;
    qint64 p = 0;
    for (; p >= 0; p = nextPictureAsking(data, pastHeader(data, p, size), size, goOn)) {
        ++pictures;
        // At each picture: on a slow drive reading its pages takes the
        // time, and the app's exit waits for this to stop.
        if (goOn && !goOn())
            return std::nullopt;
        pauseForTests();
    }
    if (p == -2)
        return std::nullopt;
    return pictures;
}

std::optional<double> estimateMotionJpeg(const QString &path, const std::function<bool()> &goOn)
{
    QFile file(path);
    QByteArray buffer;
    qint64 size = 0;
    const uchar *data = openMotionJpeg(file, buffer, kMotionJpegQuickCountBytes, size);
    if (!data)
        return std::nullopt;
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
        const qint64 place = size / kPlaces * i;
        // Up to 16 MB of damage is searched: in parts, asking between.
        qint64 p = nextPictureAsking(data, place, std::min(size, place + kLookFor), goOn);
        if (p >= 0)
            p = nextPictureAsking(data, pastHeader(data, p, size), std::min(size, p + kLookFor), goOn);
        if (p == -2)
            return std::nullopt;
        qint64 bytes = 0;
        int pictures = 0;
        for (; p >= 0 && pictures < kPicturesEach; ++pictures) {
            const qint64 next = nextPictureAsking(data, pastHeader(data, p, size), std::min(size, p + kLookFor), goOn);
            if (next == -2)
                return std::nullopt;
            if (next < 0)
                break;
            bytes += next - p;
            p = next;
        }
        if (pictures > 0) {
            perByte += double(pictures) / bytes;
            ++measured;
        }
    }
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
