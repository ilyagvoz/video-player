#include "DssEnd.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QFile>
#include <QScopeGuard>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

namespace dssend {

namespace {

constexpr char kProtocol[] = "vpdss";
constexpr qint64 kBlock = 512;
constexpr qint64 kBlockHeader = 6;
constexpr qint64 kPayload = kBlock - kBlockHeader;
constexpr qint64 kCodecAt = 0x2A4;
// Blocks looked at back from the file's end for the last one that states a
// frame: 2 MB. A recording ends in its last block or close to it.
constexpr int kMaxBlocksBack = 4096;

// setReadRateForTests(): bytes a second, 0 for no limit.
std::atomic<qint64> g_readRate{0};

// The frames a block header states start in its block, as FFmpeg's newer
// reader takes them: byte 2, or where that is 0, byte 5 unless it is 0xFF
// (a recorder writes that form where it pauses or stops).
int framesStated(const unsigned char *header)
{
    if (header[2] || header[5] == 0xff)
        return header[2];
    return header[5];
}

struct Walk {
    qint64 headerSize;
    qint64 size;

    // The file position of byte `offset` of the frames that run on from
    // block `block` (0: the first after the file header), past the block
    // headers in between.
    qint64 at(qint64 block, qint64 offset) const
    {
        return headerSize + (block + offset / kPayload) * kBlock + kBlockHeader + offset % kPayload;
    }
};

// The stream mpv reads: the file up to `end`, or, for a recording that
// reframed() rewrote, those bytes from memory.
struct Stream {
    QFile file;
    qint64 end = 0;
    QByteArray rewritten;   // the whole file as served, if reframed
    qint64 pos = 0;         // in `rewritten`
    // setReadRateForTests(): bytes served since the first read, and when.
    qint64 paced = 0;
    std::chrono::steady_clock::time_point pacedFrom;
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 at = s->rewritten.isEmpty() ? s->file.pos() : s->pos;
    const qint64 left = s->end - at;
    if (left <= 0)
        return 0;
    qint64 want = std::min<qint64>(left, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    if (const qint64 rate = g_readRate.load(std::memory_order_relaxed)) {
        // Due when the drive would have given it, counted from the first
        // read: a sleep that runs long (Windows' 15.6 ms ticks) is made up.
        if (!s->paced)
            s->pacedFrom = std::chrono::steady_clock::now();
        want = std::min<qint64>(want, 4096);
        s->paced += want;
        std::this_thread::sleep_until(s->pacedFrom + std::chrono::microseconds(s->paced * 1000000 / rate));
    }
    if (!s->rewritten.isEmpty()) {
        std::memcpy(buf, s->rewritten.constData() + at, size_t(want));
        s->pos += want;
        return want;
    }
    const qint64 n = s->file.read(buf, want);
    return n < 0 ? -1 : n;
}

int64_t streamSize(void *cookie)
{
    return static_cast<Stream *>(cookie)->end;
}

void streamClose(void *cookie)
{
    delete static_cast<Stream *>(cookie);
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    if (!localstreams::openToRead(s->file, QUrl::fromPercentEncoding(url.mid(prefix.size())))) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    // Looked at again here: the file may have changed since it was looked
    // at as mpv opened it (localstreams::OnLoad). A recording whose frames
    // FFmpeg 8.0 would read out of step is served rewritten, from memory;
    // otherwise with no end found it is read whole, as it is.
    s->rewritten = reframed(s->file);
    if (!s->rewritten.isEmpty()) {
        s->end = s->rewritten.size();
        s->file.close();
    } else {
        const qint64 end = soundEnd(s->file);
        s->end = end >= 0 ? end : s->file.size();
        s->file.seek(0);
    }
    info->cookie = s;
    info->read_fn = streamRead;
    // No seek_fn: FFmpeg up to 8.0 must never seek in dictation, which
    // loses its time for good (DssEnd.h); mpv reads it straight through,
    // holds all of it, and seeks among what it holds.
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

qint64 findEnd(QIODevice &file)
{
    if (file.isSequential())
        return -1;   // a pipe: nothing to seek in, nor would the stream be
    unsigned char head[4];
    if (!file.seek(0) || file.read(reinterpret_cast<char *>(head), 4) != 4 || (head[0] != 2 && head[0] != 3)
        || std::memcmp(head + 1, "dss", 3) != 0)
        return -1;
    char codecByte = 0;
    if (!file.seek(kCodecAt) || !file.getChar(&codecByte))
        return -1;
    const int codec = static_cast<unsigned char>(codecByte);
    if (codec != kCodecSp && codec != kCodecLp)
        return -1;
    const Walk walk{head[0] * kBlock, file.size()};
    const qint64 blocks = (walk.size - walk.headerSize + kBlock - 1) / kBlock;
    if (blocks <= 0)
        return -1;

    // The last block that states a frame.
    qint64 block = blocks - 1;
    unsigned char header[kBlockHeader];
    int frames = 0;
    for (int looked = 0; block >= 0 && looked < kMaxBlocksBack; --block, ++looked) {
        const qint64 at = walk.headerSize + block * kBlock;
        if (at + kBlockHeader > walk.size)
            continue;   // a last block too short for its header
        if (!file.seek(at) || file.read(reinterpret_cast<char *>(header), kBlockHeader) != kBlockHeader)
            return -1;
        frames = framesStated(header);
        if (frames > 0)
            break;
    }
    if (frames <= 0 || block < 0)
        return -1;

    // From where its first frame starts, frame by frame.
    qint64 offset = 0;
    qint64 end = 0;
    if (codec == kCodecSp) {
        // Byte 1: where the first frame starts, in 16-bit words from the
        // block's start, less one if it is swapped (bit 7 of byte 0).
        const bool swapped = header[0] & 0x80;
        offset = 2 * qint64(header[1]) + (swapped ? 2 : 0) - kBlockHeader;
        if (offset < 0 || offset > kPayload)
            return -1;
        // A frame takes 42 bytes, or 40 swapped (the byte before it is
        // its first): pairs of 82, the two frames' 41 bytes each.
        for (int i = 0; i < frames; ++i)
            offset += (swapped != bool(i & 1)) ? 40 : 42;
        end = offset;
    } else {
        offset = 2 * qint64(header[1]) - kBlockHeader;
        if (offset < 0 || offset > kPayload)
            return -1;
        static constexpr int kLpFrameBytes[4] = {24, 20, 4, 1};
        for (int i = 0; i < frames; ++i) {
            char first = 0;
            const qint64 at = walk.at(block, offset);
            if (at >= walk.size || !file.seek(at) || !file.getChar(&first) || static_cast<unsigned char>(first) == 0xff)
                return -1;
            offset += kLpFrameBytes[static_cast<unsigned char>(first) & 3];
        }
        end = offset;
    }
    // The byte past the last frame; a frame that ends right at a block's end
    // ends before the next block's header.
    const qint64 endAt = walk.at(block, end - 1) + 1;
    if (endAt >= walk.size)
        return -1;   // nothing after it to cut, or the file is cut short
    return endAt;
}

// The frames of an SP recording as FFmpeg's newer reader takes them, each
// as where it starts in the frames' own byte order, counted in the bytes of
// the blocks' payloads run together (`payload`: the bytes past each block's
// 6-byte header). On disk the frames run on as 16-bit words with their bytes
// swapped, so byte k of a frame that starts at t lies at payload byte
// (t + k) ^ 1. A block's header gives where its first frame starts as FFmpeg
// reads it: an unswapped frame (the first of a pair) at its own first byte;
// a swapped one (the second, odd t) one byte later, past the byte it shares
// a word with, which sits two bytes before that.
struct SpWalk {
    const QByteArray &data;
    qint64 headerSize;

    // Payload bytes the file holds: whole blocks, and the start of a last
    // short one.
    qint64 payload() const
    {
        const qint64 body = data.size() - headerSize;
        const qint64 whole = body / kBlock;
        return whole * kPayload + std::max<qint64>(0, body % kBlock - kBlockHeader);
    }

    unsigned char at(qint64 p) const
    {
        return static_cast<unsigned char>(data[qsizetype(headerSize + (p / kPayload) * kBlock + kBlockHeader + p % kPayload)]);
    }

    // Where each frame starts, as above; empty if the file can't be read so.
    // Headers may state more frames than their blocks hold (the reader then
    // reads on into the next blocks, and the next block's header starts
    // afresh, so frames can be read twice); more frames than the payload
    // holds at 41 bytes each is no recording, and is left as it is rather
    // than held in memory (a file stating 255 frames a block would make
    // twenty times its size).
    std::vector<qint64> frames() const
    {
        std::vector<qint64> starts;
        const qint64 have = payload();
        const size_t most = size_t(have / 41 + 1);
        const qint64 blocks = (data.size() - headerSize) / kBlock + ((data.size() - headerSize) % kBlock >= kBlockHeader);
        for (qint64 b = 0; b < blocks; ++b) {
            const auto *header = reinterpret_cast<const unsigned char *>(data.constData() + headerSize + b * kBlock);
            const int n = framesStated(header);
            if (n == 0)
                continue;
            const bool swapped = header[0] & 0x80;
            qint64 cont = 2 * qint64(header[1]) + (swapped ? 2 : 0) - kBlockHeader;
            if (cont < 0 || cont > kPayload)
                cont = 0;   // as FFmpeg's newer reader takes a start it can't use
            const qint64 first = b * kPayload + cont - (swapped ? 1 : 0);
            for (int i = 0; i < n; ++i) {
                const qint64 t = first + 41 * i;
                // FFmpeg reads 42 bytes from an unswapped frame's start, and
                // 40 from one byte past a swapped one's: the file must hold
                // them, or the sound ends there.
                if (t + (t & 1 ? 41 : 42) > have)
                    return starts;
                // A swapped frame's first byte, two bytes before where it is
                // read from, before the first block: the newer reader leaves
                // the frame out.
                if ((t ^ 1) < 0)
                    continue;
                starts.push_back(t);
                if (starts.size() > most)
                    return {};
            }
        }
        return starts;
    }
};

// The 41 bytes of the frame that starts at t (SpWalk), in its own order.
void appendFrame(QByteArray &out, const SpWalk &walk, qint64 t)
{
    for (qint64 k = 0; k < 41; ++k)
        out.append(char(walk.at((t + k) ^ 1)));
}

} // namespace

QByteArray reframed(QIODevice &file)
{
    if (file.isSequential())
        return {};
    const qint64 start = file.pos();
    const auto restore = qScopeGuard([&] { file.seek(start); });
    const qint64 size = file.size();
    if (size > kMaxReframeBytes || size < 1024 || !file.seek(0))
        return {};
    // SP dictation, by its header, before the whole file is read.
    const QByteArray head = file.read(kCodecAt + 1);
    const auto *h = reinterpret_cast<const unsigned char *>(head.constData());
    if (head.size() != kCodecAt + 1 || (h[0] != 2 && h[0] != 3) || std::memcmp(h + 1, "dss", 3) != 0
        || h[kCodecAt] != kCodecSp || !file.seek(0))
        return {};
    const QByteArray data = file.read(size);
    if (data.size() != size)
        return {};
    const auto *u = reinterpret_cast<const unsigned char *>(data.constData());
    const SpWalk walk{data, u[0] * kBlock};
    if (walk.headerSize > size)
        return {};
    const std::vector<qint64> starts = walk.frames();
    if (starts.empty())
        return {};
    // FFmpeg 8.0 reads frame after frame from the first block's first byte:
    // frame j at 41 j. Where the stated frames are those, a cut is enough.
    bool inStep = true;
    for (size_t j = 0; j < starts.size() && inStep; ++j)
        inStep = starts[j] == qint64(41 * j);
    if (inStep)
        return {};

    // The frames, run on as one recording: in their own order, 41 bytes
    // each (and a byte to fill the last word), then each 16-bit word's bytes
    // swapped, in blocks of 506 behind a 6-byte header, as recorders write
    // them. Frame k starts at 82 (k / 2), or, the second of a pair (swapped),
    // 42 into it, past the byte it shares with the first.
    QByteArray frames;
    frames.reserve(qsizetype(starts.size()) * 41 + 1);
    for (const qint64 t : starts)
        appendFrame(frames, walk, t);
    if (frames.size() % 2)
        frames.append('\0');
    for (qsizetype i = 0; i + 1 < frames.size(); i += 2)
        std::swap(frames[i], frames[i + 1]);

    QByteArray out = data.left(qsizetype(walk.headerSize));
    const qint64 count = qint64(starts.size());
    qint64 k = 0;   // the first frame that starts in or after this block
    for (qint64 at = 0; at < frames.size(); at += kPayload) {
        const auto readFrom = [](qint64 f) { return 82 * (f / 2) + (f % 2 ? 42 : 0); };
        while (k < count && readFrom(k) < at)
            ++k;
        qint64 stated = 0;
        while (k + stated < count && readFrom(k + stated) < at + kPayload)
            ++stated;
        // Byte 1: where the first frame is read from, in words, less one if
        // it is swapped (bit 7 of byte 0); past the last frame, where the
        // sound ends.
        const bool odd = stated > 0 && (k % 2);
        const qint64 first = (stated > 0 ? readFrom(k) : frames.size()) - at;
        const char header[kBlockHeader] = {char(odd ? 0x80 : 0), char((kBlockHeader + first) / 2 - (odd ? 1 : 0)),
                                           char(stated), 0, 0, 0};
        out.append(header, kBlockHeader);
        out.append(frames.mid(at, kPayload));
    }
    return out;
}

bool needsStream(const QString &path)
{
    if (soundEndOfFile(path) >= 0)
        return true;
    QFile file;
    return localstreams::openToRead(file, path) && !reframed(file).isEmpty();
}

qint64 soundEnd(QIODevice &file)
{
    const qint64 start = file.pos();
    const qint64 end = findEnd(file);
    file.seek(start);
    return end;
}

bool isDssFile(const QString &path)
{
    if (!isDssFileName(path))
        return false;
    QFile file;
    char head[4];
    return localstreams::openToRead(file, path) && file.read(head, 4) == 4 && (head[0] == 2 || head[0] == 3)
           && std::memcmp(head + 1, "dss", 3) == 0;
}

bool isDssFileName(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("dss"), Qt::CaseInsensitive) == 0;
}

qint64 soundEndOfFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path))
        return -1;
    return soundEnd(file);
}

std::optional<FrameCount> countFrames(const QString &path, const std::function<bool()> &goOn)
{
    QFile file;
    if (!localstreams::openToRead(file, path, /*unbuffered=*/true) || file.isSequential())
        return std::nullopt;
    unsigned char head[4];
    if (file.read(reinterpret_cast<char *>(head), 4) != 4 || (head[0] != 2 && head[0] != 3)
        || std::memcmp(head + 1, "dss", 3) != 0)
        return std::nullopt;
    char codecByte = 0;
    if (!file.seek(kCodecAt) || !file.getChar(&codecByte))
        return std::nullopt;
    FrameCount count;
    count.codec = static_cast<unsigned char>(codecByte);
    if (count.codec != kCodecSp && count.codec != kCodecLp)
        return std::nullopt;
    if (!file.seek(head[0] * kBlock))
        return std::nullopt;
    QByteArray chunk(int(kBlock * 128), Qt::Uninitialized);
    qint64 payload = 0;
    for (bool more = true; more;) {
        if (goOn && !goOn())
            return std::nullopt;
        // Whole blocks, so that each read starts at a block's header.
        qint64 got = 0;
        while (got < chunk.size()) {
            const qint64 n = file.read(chunk.data() + got, chunk.size() - got);
            if (n < 0)
                return std::nullopt;
            if (n == 0)
                break;
            got += n;
        }
        more = got == chunk.size();
        for (qint64 at = 0; at + kBlockHeader <= got; at += kBlock) {
            count.frames += framesStated(reinterpret_cast<const unsigned char *>(chunk.constData() + at));
            payload += std::min(kBlock, got - at) - kBlockHeader;
        }
    }
    const bool fits = count.codec == kCodecSp ? count.frames * 41 <= payload + 82 : count.frames * 4 <= payload + 24;
    if (count.frames <= 0 || !fits)
        return std::nullopt;
    return count;
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

bool isStreamUrl(const QString &url)
{
    return url.startsWith(QLatin1String(kProtocol) + QLatin1String("://"));
}

void setReadRateForTests(qint64 bytesPerSecond)
{
    g_readRate = std::max<qint64>(0, bytesPerSecond);
}

} // namespace dssend
