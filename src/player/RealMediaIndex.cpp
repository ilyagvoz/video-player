#include "RealMediaIndex.h"

#include "player/LocalStreams.h"

#include <QFile>

#include <cstring>

namespace rmindex {

namespace {

// Header chunks looked at before giving up (.RMF comes first, PROP right
// after it in every file FFmpeg or RealProducer writes).
constexpr int kMaxChunks = 64;
// In PROP, from the chunk's start: id, length, version (10 bytes), then
// seven 32-bit figures (bit rates, packet sizes, packet count, length,
// preroll), then the index's offset.
constexpr qint64 kIndexOffsetInProp = 10 + 7 * 4;

quint32 be32(const char *p)
{
    return quint32(quint8(p[0])) << 24 | quint32(quint8(p[1])) << 16 | quint32(quint8(p[2])) << 8
           | quint32(quint8(p[3]));
}

bool readAt(QIODevice &file, qint64 at, char *buf, qint64 n)
{
    return file.seek(at) && file.read(buf, n) == n;
}

} // namespace

bool lacksIndex(QIODevice &file)
{
    const qint64 start = file.pos();
    const auto done = [&](bool lacks) {
        file.seek(start);
        return lacks;
    };
    char head[8];
    if (!readAt(file, 0, head, 8) || std::memcmp(head, ".RMF", 4) != 0)
        return done(false);
    const qint64 size = file.size();
    qint64 at = be32(head + 4);   // the .RMF chunk's own length (18)
    for (int i = 0; i < kMaxChunks && at >= 8 && at + 10 <= size; ++i) {
        char chunk[8];
        if (!readAt(file, at, chunk, 8))
            return done(false);
        if (std::memcmp(chunk, "DATA", 4) == 0)
            break;   // the packets: no PROP before them
        const qint64 length = be32(chunk + 4);
        if (std::memcmp(chunk, "PROP", 4) == 0) {
            char offset[4];
            if (length < kIndexOffsetInProp + 4 || !readAt(file, at + kIndexOffsetInProp, offset, 4))
                return done(true);
            // FFmpeg reads an index only where the offset points at one.
            const qint64 index = be32(offset);
            char tag[4];
            return done(index == 0 || index + 4 > size || !readAt(file, index, tag, 4)
                        || std::memcmp(tag, "INDX", 4) != 0);
        }
        if (length < 8)
            break;
        at += length;
    }
    return done(true);
}

bool lacksIndexFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path))
        return false;
    return lacksIndex(file);
}

} // namespace rmindex
