#include "MatroskaStart.h"

#include "player/LocalStreams.h"

#include <QFile>
#include <QFileInfo>
#include <QIODevice>

#include <optional>

namespace mkvstart {

namespace {

// Matroska's element IDs (with their length marker, as they are written).
constexpr quint32 kEbmlHeader = 0x1A45DFA3;
constexpr quint32 kSegment = 0x18538067;
constexpr quint32 kInfo = 0x1549A966;
constexpr quint32 kTracks = 0x1654AE6B;
constexpr quint32 kTimestampScale = 0x2AD7B1;
constexpr quint32 kCluster = 0x1F43B675;
constexpr quint32 kClusterTimestamp = 0xE7;
constexpr quint32 kSimpleBlock = 0xA3;
constexpr quint32 kBlockGroup = 0xA0;
constexpr quint32 kBlock = 0xA1;

constexpr quint64 kUnknownSize = ~quint64(0);

// Bounds on what a damaged or hostile file can make the look do.
constexpr int kMaxElements = 512;   // elements looked at, in all
constexpr int kMaxBlocks = 48;      // first frames looked at
constexpr qint64 kChunk = 64 * 1024;
constexpr int kMaxReads = 8;        // 64 KiB reads, at most
constexpr qint64 kMaxJunk = 64 * 1024;   // bytes of no element passed over, at a time
constexpr qint64 kOneSecondNs = 1000000000;

// The file's bytes, read 64 KiB at a time and the last such read kept.
class Reader
{
public:
    explicit Reader(QIODevice &file) : m_file(file), m_size(qMax<qint64>(file.size(), 0)) {}

    qint64 size() const { return m_size; }

    /// The byte at `at`, or nothing past the file's end, after a failed
    /// read, or once the reads allowed are spent.
    std::optional<quint8> byteAt(qint64 at)
    {
        if (at < 0 || at >= m_size)
            return std::nullopt;
        if (at < m_heldAt || at >= m_heldAt + m_held.size()) {
            if (m_reads >= kMaxReads || !m_file.seek(at))
                return std::nullopt;
            ++m_reads;
            m_held = m_file.read(kChunk);
            m_heldAt = at;
            if (m_held.isEmpty())
                return std::nullopt;
        }
        return quint8(m_held.at(int(at - m_heldAt)));
    }

    /// An EBML variable-length number at `at` (RFC 8794 4): an element's ID
    /// with its length marker kept (`keepMarker`), or a size without it,
    /// kUnknownSize where all its bits are set. `at` moves past it.
    /// `asSize`: the number that mark is, if taken for a size.
    std::optional<quint64> vint(qint64 &at, bool keepMarker, quint64 *asSize = nullptr)
    {
        const auto first = byteAt(at);
        if (!first || *first == 0)
            return std::nullopt;
        int length = 1;
        while (!(*first & (0x80 >> (length - 1))))
            ++length;
        if (keepMarker && length > 4)
            return std::nullopt;   // IDs take at most 4 bytes
        quint64 value = keepMarker ? *first : (*first & (0xFF >> length));
        bool allOnes = value == quint64(0xFF >> length);
        for (int i = 1; i < length; ++i) {
            const auto b = byteAt(at + i);
            if (!b)
                return std::nullopt;
            value = (value << 8) | *b;
            allOnes = allOnes && *b == 0xFF;
        }
        at += length;
        if (!keepMarker && allOnes) {
            if (asSize)
                *asSize = value;
            return kUnknownSize;
        }
        return value;
    }

    /// A big-endian unsigned number of `length` bytes at `at`.
    std::optional<quint64> unsignedAt(qint64 at, quint64 length)
    {
        if (length > 8)
            return std::nullopt;
        quint64 value = 0;
        for (quint64 i = 0; i < length; ++i) {
            const auto b = byteAt(at + qint64(i));
            if (!b)
                return std::nullopt;
            value = (value << 8) | *b;
        }
        return value;
    }

private:
    QIODevice &m_file;
    qint64 m_size;
    QByteArray m_held;
    qint64 m_heldAt = 0;
    int m_reads = 0;
};

// An element's header: its ID, where its body starts, and where it ends
// (`limit`, the end of what holds it, where its size is unknown).
struct Element {
    quint64 id = 0;
    qint64 body = 0;
    qint64 end = 0;
    quint64 mark = 0;   // of unknown size: what that mark is as a number
};

std::optional<Element> elementAt(Reader &reader, qint64 at, qint64 limit)
{
    Element e;
    const auto id = reader.vint(at, true);
    if (!id)
        return std::nullopt;
    const auto size = reader.vint(at, false, &e.mark);
    if (!size)
        return std::nullopt;
    e.id = *id;
    e.body = at;
    e.end = (*size == kUnknownSize || *size > quint64(limit - at)) ? limit : at + qint64(*size);
    return e;
}

// The relative time (Block's int16 after its track number) of the block
// whose body starts at `at`.
std::optional<qint64> blockTime(Reader &reader, qint64 at)
{
    if (!reader.vint(at, false))   // track number
        return std::nullopt;
    const auto t = reader.unsignedAt(at, 2);
    if (!t)
        return std::nullopt;
    return qint64(qint16(quint16(*t)));
}

// The first ID of a segment's info, tracks or cluster from `at` on, before
// `limit`.
std::optional<qint64> nextOfSegment(Reader &reader, qint64 at, qint64 limit)
{
    quint32 id = 0;
    for (qint64 i = at; i < limit; ++i) {
        const auto b = reader.byteAt(i);
        if (!b)
            return std::nullopt;
        id = id << 8 | *b;
        if (id == kInfo || id == kTracks || id == kCluster)
            return i - 3;
    }
    return std::nullopt;
}

// look(), its `sizesMisread` in `found` as soon as it is known; returns
// `late`.
bool walk(QIODevice &file, Look *found)
{
    Reader reader(file);
    const qint64 fileEnd = reader.size();
    int budget = kMaxElements;

    const auto header = elementAt(reader, 0, fileEnd);
    if (!header || header->id != kEbmlHeader)
        return false;
    const auto segment = elementAt(reader, header->end, fileEnd);
    if (!segment || segment->id != kSegment)
        return false;

    // The segment's elements, up to its first cluster: the timestamp scale
    // (ns per tick; 1 ms where the file names none) is in the segment's info.
    quint64 scale = 1000000;
    qint64 at = segment->body;
    std::optional<Element> cluster;
    while (at < segment->end && budget-- > 0) {
        const auto e = elementAt(reader, at, segment->end);
        if (!e) {
            // Bytes of no element, as a live stream may have before its
            // tracks: readers go on at the next one they know.
            const auto next = nextOfSegment(reader, at + 1, std::min(at + kMaxJunk, segment->end));
            if (!next)
                return false;
            at = *next;
            continue;
        }
        if (e->id == kCluster) {
            cluster = e;
            break;
        }
        if (e->id == kInfo) {
            for (qint64 in = e->body; in < e->end && budget-- > 0;) {
                const auto c = elementAt(reader, in, e->end);
                if (!c)
                    break;
                if (c->id == kTimestampScale) {
                    const auto v = reader.unsignedAt(c->body, quint64(c->end - c->body));
                    if (v && *v > 0)
                        scale = *v;
                }
                in = c->end;
            }
        }
        if (e->end <= at)
            return false;
        at = e->end;
    }
    if (!cluster)
        return false;
    // Look::sizesMisread. (3 bytes: 2 MB. 4 bytes, 268 MB: no cluster is as
    // long as that.)
    found->sizesMisread = cluster->mark > 0 && cluster->mark < quint64(1) << 21
                          && cluster->mark < quint64(fileEnd - cluster->body);

    // The cluster's timestamp, and its first frames' times against it.
    std::optional<quint64> clusterTime;
    std::optional<qint64> earliest;
    int blocks = 0;
    for (qint64 in = cluster->body; in < cluster->end && blocks < kMaxBlocks && budget-- > 0;) {
        const auto c = elementAt(reader, in, cluster->end);
        if (!c)
            break;
        if (c->id == kCluster || c->id == kSegment)
            break;   // the next cluster, where this one's size is unknown
        if (c->id == kClusterTimestamp) {
            clusterTime = reader.unsignedAt(c->body, quint64(c->end - c->body));
        } else if (c->id == kSimpleBlock || c->id == kBlockGroup) {
            qint64 blockBody = c->body;
            bool found = c->id == kSimpleBlock;
            for (qint64 g = c->body; !found && g < c->end && budget-- > 0;) {
                const auto b = elementAt(reader, g, c->end);
                if (!b)
                    break;
                if (b->id == kBlock) {
                    blockBody = b->body;
                    found = true;
                }
                g = b->end;
            }
            if (found) {
                ++blocks;
                if (const auto t = blockTime(reader, blockBody))
                    earliest = earliest ? qMin(*earliest, *t) : *t;
            }
        }
        if (c->end <= in)
            break;
        in = c->end;
    }
    if (!clusterTime || !earliest || *earliest >= 0)
        return false;
    // Where the earliest of those frames is shown, in ns from 0.
    const double firstNs = (double(*clusterTime) + double(*earliest)) * double(scale);
    return firstNs < double(kOneSecondNs);
}

} // namespace

Look look(QIODevice &file)
{
    Look found;
    found.late = walk(file, &found);
    return found;
}

bool startsLate(QIODevice &file)
{
    return look(file).late;
}

Look lookAtFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return {};
    return look(file);
}

bool startsLateFile(const QString &path)
{
    return lookAtFile(path).late;
}

bool isMatroskaFileName(const QString &path)
{
    static const char *const kSuffixes[] = {"mkv", "mk3d", "mka", "webm", "weba", "webmv", "webma"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const char *s : kSuffixes) {
        if (suffix == QLatin1String(s))
            return true;
    }
    return false;
}

} // namespace mkvstart
