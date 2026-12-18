#include "WavHeaderFix.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wavfix {

namespace {

constexpr char kProtocol[] = "vpwav";
constexpr quint16 kMsAdpcm = 0x0002;
constexpr quint16 kImaAdpcm = 0x0011;
// Chunks looked at before giving up (a WAV has a handful: fmt, fact, LIST,
// bext, JUNK... before data).
constexpr int kMaxChunks = 64;

quint16 le16(const char *p)
{
    return quint16(quint8(p[0]) | quint8(p[1]) << 8);
}

quint32 le32(const char *p)
{
    return quint32(quint8(p[0])) | quint32(quint8(p[1])) << 8 | quint32(quint8(p[2])) << 16
           | quint32(quint8(p[3])) << 24;
}

// The bytes per second the codec's blocks make, or 0 if the format chunk
// (`fmt`, `size` bytes) is not one of the two codecs or doesn't add up.
quint32 rightByteRate(const char *fmt, qint64 size)
{
    if (size < 16)
        return 0;
    const quint16 tag = le16(fmt);
    const quint16 channels = le16(fmt + 2);
    const quint32 rate = le32(fmt + 4);
    const quint16 blockAlign = le16(fmt + 12);
    const quint16 bits = le16(fmt + 14);
    if (channels < 1 || channels > 8 || rate < 1 || rate > 384000 || bits != 4)
        return 0;
    // Samples per block, from the block size (the layout both codecs use),
    // and as the header's extension states it, if it does.
    qint64 perBlock = 0;
    if (tag == kImaAdpcm) {
        if (blockAlign <= 4 * channels)
            return 0;
        perBlock = qint64(blockAlign - 4 * channels) * 8 / (4 * channels) + 1;
    } else if (tag == kMsAdpcm) {
        if (blockAlign <= 7 * channels)
            return 0;
        perBlock = qint64(blockAlign - 7 * channels) * 2 / channels + 2;
    } else {
        return 0;
    }
    if (size >= 20 && le16(fmt + 16) >= 2 && le16(fmt + 18) != perBlock)
        return 0;   // a layout other than the usual one: leave it alone
    return quint32(std::llround(double(blockAlign) * rate / double(perBlock)));
}

struct Stream {
    QFile file;
    Fix fix;
    char right[4] = {};
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 at = s->file.pos();
    const qint64 n = s->file.read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    if (n < 0)
        return -1;
    // The part of the bytes-per-second field that this read holds.
    const qint64 from = std::max(at, s->fix.offset);
    const qint64 to = std::min(at + n, s->fix.offset + 4);
    if (s->fix.needed() && from < to)
        std::memcpy(buf + (from - at), s->right + (from - s->fix.offset), size_t(to - from));
    return n;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (offset < 0 || !s->file.seek(offset))
        return MPV_ERROR_GENERIC;
    return offset;
}

int64_t streamSize(void *cookie)
{
    return static_cast<Stream *>(cookie)->file.size();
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
    // at as mpv opened it (localstreams::OnLoad).
    // With no fix it is read as it is.
    s->fix = check(s->file);
    for (int i = 0; i < 4; ++i)
        s->right[i] = char((s->fix.right >> (8 * i)) & 0xff);
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

Fix check(QIODevice &file)
{
    Fix fix;
    if (file.isSequential())
        return fix;   // a pipe: nothing to seek in, nor would the stream be
    const qint64 start = file.pos();
    char head[12];
    if (!file.seek(0) || file.read(head, 12) != 12 || std::memcmp(head, "RIFF", 4) != 0
        || std::memcmp(head + 8, "WAVE", 4) != 0) {
        file.seek(start);
        return fix;
    }
    const qint64 size = file.size();
    qint64 at = 12;
    for (int i = 0; i < kMaxChunks && at + 8 <= size; ++i) {
        char chunk[8];
        if (!file.seek(at) || file.read(chunk, 8) != 8)
            break;
        const qint64 length = le32(chunk + 4);
        if (std::memcmp(chunk, "data", 4) == 0)
            break;   // the format comes before the sound, or there is none
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            char fmt[20] = {};
            const qint64 want = std::min<qint64>(length, sizeof fmt);
            if (file.read(fmt, want) != want)
                break;
            const quint32 right = rightByteRate(fmt, want);
            const quint32 stated = le32(fmt + 8);
            if (right > 0 && std::abs(double(stated) - double(right)) > 0.02 * right) {
                fix.offset = at + 8 + 8;
                fix.stated = stated;
                fix.right = right;
            }
            break;
        }
        at += 8 + length + (length & 1);
    }
    file.seek(start);
    return fix;
}

bool isWavFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    // .dtswav: a DTS CD's track as WAV, Windows Media Player's name.
    return suffix == QLatin1String("wav") || suffix == QLatin1String("wave") || suffix == QLatin1String("dtswav");
}

Fix checkFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path))
        return {};
    return check(file);
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

} // namespace wavfix
