#include "DssEnd.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <cstring>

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

struct Stream {
    QFile file;
    qint64 end = 0;
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 left = s->end - s->file.pos();
    if (left <= 0)
        return 0;
    const qint64 n = s->file.read(buf, std::min<qint64>(left, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30))));
    return n < 0 ? -1 : n;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (offset < 0 || offset > s->end || !s->file.seek(offset))
        return MPV_ERROR_GENERIC;
    return offset;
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
    // at as mpv opened it (localstreams::OnLoad). With no end found it is
    // read whole, as it is.
    const qint64 end = soundEnd(s->file);
    s->end = end >= 0 ? end : s->file.size();
    s->file.seek(0);
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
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

} // namespace

qint64 soundEnd(QIODevice &file)
{
    const qint64 start = file.pos();
    const qint64 end = findEnd(file);
    file.seek(start);
    return end;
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

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://") + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

} // namespace dssend
