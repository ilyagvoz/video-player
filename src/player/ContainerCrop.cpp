#include "ContainerCrop.h"

#include "player/LocalStreams.h"

#include <QFile>
#include <QFileInfo>
#include <QIODevice>

#include <cmath>
#include <optional>

namespace containercrop {

namespace {

// Bounds on what a damaged or hostile file can make the readers do.
constexpr int kMaxBoxes = 4096;          // boxes or elements looked at, in all
constexpr qint64 kMaxStsdBytes = 1 << 20;   // a sample description read whole

quint64 bigEndian(const QByteArray &b, int at, int bytes)
{
    quint64 v = 0;
    for (int i = 0; i < bytes; ++i)
        v = v << 8 | quint8(b[at + i]);
    return v;
}

// ---------------------------------------------------------------- MP4 ----

struct Box {
    QByteArray type;   // four letters
    qint64 start = 0;  // of the header
    qint64 body = 0;   // of what follows the header
    qint64 end = 0;    // one past the box
};

// The box whose header starts at `at`, inside [.., limit); nullopt at the
// end or where the header can't be read.
std::optional<Box> boxAt(QIODevice &file, qint64 at, qint64 limit)
{
    if (at + 8 > limit || !file.seek(at))
        return std::nullopt;
    const QByteArray head = file.read(16);
    if (head.size() < 8)
        return std::nullopt;
    Box box;
    box.type = head.mid(4, 4);
    box.start = at;
    quint64 size = bigEndian(head, 0, 4);
    box.body = at + 8;
    if (size == 1) {   // a 64-bit size follows the type
        if (head.size() < 16)
            return std::nullopt;
        size = bigEndian(head, 8, 8);
        box.body = at + 16;
    } else if (size == 0) {   // to the end of what holds it
        size = quint64(limit - at);
    }
    if (size < quint64(box.body - at) || size > quint64(limit - at))
        return std::nullopt;
    box.end = at + qint64(size);
    return box;
}

// The first child of type `type` among the boxes in [from, to).
std::optional<Box> findChild(QIODevice &file, qint64 from, qint64 to, const char *type, int &budget)
{
    for (qint64 at = from; budget-- > 0;) {
        const std::optional<Box> box = boxAt(file, at, to);
        if (!box)
            return std::nullopt;
        if (box->type == type)
            return box;
        at = box->end;
    }
    return std::nullopt;
}

// The clean aperture of one sample description entry (a "visual sample
// entry", QuickTime's "image description": 78 bytes of fields, then boxes).
Crop cropOfSampleEntry(const QByteArray &entry)
{
    Crop crop;
    constexpr int kFields = 8 + 78;
    if (entry.size() < kFields)
        return crop;
    crop.frame = QSize(int(bigEndian(entry, 8 + 24, 2)), int(bigEndian(entry, 8 + 26, 2)));
    for (int at = kFields; at + 8 <= entry.size();) {
        const quint64 size = bigEndian(entry, at, 4);
        if (size < 8 || size > quint64(entry.size() - at))
            break;
        if (entry.mid(at + 4, 4) == "clap" && size >= 8 + 32) {
            // ISO/IEC 14496-12 12.1.4: the aperture's width and height, and
            // its centre's offset from the frame's centre, as fractions
            // (numerator, denominator); the offsets may be negative.
            double v[4];
            for (int i = 0; i < 4; ++i) {
                const auto n = qint32(quint32(bigEndian(entry, at + 8 + 8 * i, 4)));
                const auto d = qint32(quint32(bigEndian(entry, at + 12 + 8 * i, 4)));
                if (d <= 0 || (i < 2 && n <= 0))
                    return crop;
                v[i] = double(n) / double(d);
            }
            // As FFmpeg's mov reader takes it (mov_read_clap): the
            // aperture's centre is the frame's, (w - 1) / 2 across and
            // (h - 1) / 2 down, moved by the offsets; each edge is that
            // centre less or plus (size - 1) / 2, cut to a whole pixel (the
            // part after the point dropped), and must lie in the frame.
            const int w = crop.frame.width(), h = crop.frame.height();
            const double cx = v[2] + (w - 1) / 2.0, cy = v[3] + (h - 1) / 2.0;
            const double edges[4] = {cx - (v[0] - 1) / 2.0, cx + (v[0] - 1) / 2.0, cy - (v[1] - 1) / 2.0,
                                     cy + (v[1] - 1) / 2.0};
            for (const double e : edges) {
                if (!(e > -1.0 && e < 65536.0))
                    return crop;
            }
            const int left = int(edges[0]), right = int(edges[1]), top = int(edges[2]), bottom = int(edges[3]);
            if (right > w - 1 || bottom > h - 1 || right < left || bottom < top)
                return crop;
            crop.rect = QRect(QPoint(left, top), QPoint(right, bottom));
            return crop;
        }
        at += int(size);
    }
    return crop;
}

// ----------------------------------------------------------- Matroska ----

constexpr quint32 kEbmlHeader = 0x1A45DFA3;
constexpr quint32 kSegment = 0x18538067;
constexpr quint32 kSeekHead = 0x114D9B74;
constexpr quint32 kSeek = 0x4DBB;
constexpr quint32 kSeekId = 0x53AB;
constexpr quint32 kSeekPosition = 0x53AC;
constexpr quint32 kTracks = 0x1654AE6B;
constexpr quint32 kTrackEntry = 0xAE;
constexpr quint32 kTrackType = 0x83;
constexpr quint32 kVideo = 0xE0;
constexpr quint32 kPixelWidth = 0xB0;
constexpr quint32 kPixelHeight = 0xBA;
constexpr quint32 kPixelCropBottom = 0x54AA;
constexpr quint32 kPixelCropTop = 0x54BB;
constexpr quint32 kPixelCropLeft = 0x54CC;
constexpr quint32 kPixelCropRight = 0x54DD;
constexpr quint32 kCluster = 0x1F43B675;
constexpr quint64 kUnknownSize = ~quint64(0);

struct Element {
    quint32 id = 0;
    qint64 body = 0;           // of its data
    quint64 size = 0;          // of its data; kUnknownSize if not stated
    qint64 end(qint64 limit) const { return size == kUnknownSize ? limit : body + qint64(size); }
};

// One EBML variable-size integer at `at` of `b`: its length in bytes, and
// its value with (`keepMarker`, for IDs) or without the length marker.
int readVint(const QByteArray &b, int at, bool keepMarker, quint64 &value)
{
    if (at >= b.size())
        return 0;
    const quint8 first = quint8(b[at]);
    int length = 1;
    while (length <= 8 && !(first & (0x80 >> (length - 1))))
        ++length;
    if (length > 8 || at + length > b.size())
        return 0;
    quint64 v = keepMarker ? first : first & (0xFF >> length);
    bool allOnes = v == quint64(0xFF >> length);
    for (int i = 1; i < length; ++i) {
        const quint8 byte = quint8(b[at + i]);
        v = v << 8 | byte;
        allOnes = allOnes && byte == 0xFF;
    }
    value = (!keepMarker && allOnes) ? kUnknownSize : v;
    return length;
}

// The element whose ID starts at `at`, inside [.., limit); nullopt at the
// end, where its header can't be read, or where it runs past `limit`
// (unless `mayBeCut`: then it ends at `limit`, as a file still being
// downloaded or copied ends before its segment does).
std::optional<Element> elementAt(QIODevice &file, qint64 at, qint64 limit, bool mayBeCut = false)
{
    if (at >= limit || !file.seek(at))
        return std::nullopt;
    const QByteArray head = file.read(12);
    quint64 id = 0, size = 0;
    const int idLength = readVint(head, 0, true, id);
    if (idLength == 0 || idLength > 4)
        return std::nullopt;
    const int sizeLength = readVint(head, idLength, false, size);
    if (sizeLength == 0)
        return std::nullopt;
    Element e;
    e.id = quint32(id);
    e.body = at + idLength + sizeLength;
    e.size = size;
    if (e.body > limit)
        return std::nullopt;   // the header runs past what holds it
    if (size != kUnknownSize && (size > quint64(limit - e.body))) {
        if (!mayBeCut)
            return std::nullopt;
        e.size = quint64(limit - e.body);
    }
    return e;
}

std::optional<quint64> readUnsigned(QIODevice &file, const Element &e)
{
    if (e.size == 0 || e.size > 8 || !file.seek(e.body))
        return e.size == 0 ? std::optional<quint64>(0) : std::nullopt;
    const QByteArray b = file.read(qint64(e.size));
    if (b.size() != int(e.size))
        return std::nullopt;
    return bigEndian(b, 0, b.size());
}

// The crop of the first video track among the TrackEntry elements in
// [from, to).
Crop matroskaTracks(QIODevice &file, qint64 from, qint64 to, int &budget)
{
    for (qint64 at = from; budget-- > 0;) {
        const std::optional<Element> entry = elementAt(file, at, to);
        if (!entry || entry->size == kUnknownSize)
            return {};
        at = entry->end(to);
        if (entry->id != kTrackEntry)
            continue;
        bool video = false;
        std::optional<Element> videoElement;
        for (qint64 in = entry->body; in < at && budget-- > 0;) {
            const std::optional<Element> e = elementAt(file, in, at);
            if (!e || e->size == kUnknownSize)
                break;
            if (e->id == kTrackType)
                video = readUnsigned(file, *e).value_or(0) == 1;
            else if (e->id == kVideo)
                videoElement = e;
            in = e->end(at);
        }
        if (!video)
            continue;
        if (!videoElement)
            return {};   // the first video track says nothing of its size
        quint64 width = 0, height = 0, top = 0, bottom = 0, left = 0, right = 0;
        const qint64 end = videoElement->end(at);
        for (qint64 in = videoElement->body; in < end && budget-- > 0;) {
            const std::optional<Element> e = elementAt(file, in, end);
            if (!e || e->size == kUnknownSize)
                break;
            quint64 *field = nullptr;
            switch (e->id) {
            case kPixelWidth: field = &width; break;
            case kPixelHeight: field = &height; break;
            case kPixelCropTop: field = &top; break;
            case kPixelCropBottom: field = &bottom; break;
            case kPixelCropLeft: field = &left; break;
            case kPixelCropRight: field = &right; break;
            default: break;
            }
            if (field)
                *field = readUnsigned(file, *e).value_or(0);
            in = e->end(end);
        }
        Crop crop;
        if (width > 0 && height > 0 && width <= 1 << 16 && height <= 1 << 16 && left < width && right < width
            && top < height && bottom < height && left + right < width && top + bottom < height) {
            crop.frame = QSize(int(width), int(height));
            crop.rect = QRect(int(left), int(top), int(width - left - right), int(height - top - bottom));
        }
        return crop;   // the first video track's, crop or none
    }
    return {};
}

} // namespace

bool Crop::isValid() const
{
    return frame.width() > 0 && frame.height() > 0 && !rect.isEmpty() && QRect(QPoint(), frame).contains(rect)
           && rect.size() != frame;
}

bool mayHaveCrop(const QString &path)
{
    static const char *const kSuffixes[] = {"mp4", "m4v", "mov", "qt", "3gp", "3g2", "mkv", "mk3d", "webm"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const char *s : kSuffixes) {
        if (suffix == QLatin1String(s))
            return true;
    }
    return false;
}

Crop readMp4(QIODevice &file)
{
    int budget = kMaxBoxes;
    const qint64 size = file.size();
    const std::optional<Box> moov = findChild(file, 0, size, "moov", budget);
    if (!moov)
        return {};
    for (qint64 at = moov->body; budget-- > 0;) {
        const std::optional<Box> trak = findChild(file, at, moov->end, "trak", budget);
        if (!trak)
            return {};
        at = trak->end;
        const std::optional<Box> mdia = findChild(file, trak->body, trak->end, "mdia", budget);
        if (!mdia)
            continue;
        const std::optional<Box> hdlr = findChild(file, mdia->body, mdia->end, "hdlr", budget);
        if (!hdlr || hdlr->end - hdlr->body < 12 || !file.seek(hdlr->body + 8) || file.read(4) != "vide")
            continue;   // not a video track
        std::optional<Box> box = findChild(file, mdia->body, mdia->end, "minf", budget);
        if (box)
            box = findChild(file, box->body, box->end, "stbl", budget);
        if (box)
            box = findChild(file, box->body, box->end, "stsd", budget);
        if (!box || box->end - box->body > kMaxStsdBytes || !file.seek(box->body))
            return {};
        const QByteArray stsd = file.read(box->end - box->body);
        // Version and flags (4 bytes), the number of entries (4), then the
        // entries: the first describes the video.
        if (stsd.size() < 16 || bigEndian(stsd, 4, 4) == 0)
            return {};
        const quint64 entrySize = bigEndian(stsd, 8, 4);
        if (entrySize < 8 || entrySize > quint64(stsd.size() - 8))
            return {};
        return cropOfSampleEntry(stsd.mid(8, int(entrySize)));   // the first video track's
    }
    return {};
}

Crop readMatroska(QIODevice &file)
{
    int budget = kMaxBoxes;
    const qint64 size = file.size();
    const std::optional<Element> header = elementAt(file, 0, size);
    if (!header || header->id != kEbmlHeader || header->size == kUnknownSize)
        return {};
    const std::optional<Element> segment = elementAt(file, header->end(size), size, true);
    if (!segment || segment->id != kSegment)
        return {};
    const qint64 end = segment->end(size);
    std::optional<qint64> tracksAt;   // as the seek head gives it
    for (qint64 at = segment->body; budget-- > 0;) {
        const std::optional<Element> e = elementAt(file, at, end);
        if (!e)
            break;
        if (e->id == kTracks) {
            if (e->size == kUnknownSize)
                return {};
            return matroskaTracks(file, e->body, e->end(end), budget);
        }
        if (e->id == kSeekHead && e->size != kUnknownSize && !tracksAt) {
            // Seek entries: an element's ID and where it starts in the segment.
            for (qint64 in = e->body; in < e->end(end) && budget-- > 0;) {
                const std::optional<Element> seek = elementAt(file, in, e->end(end));
                if (!seek || seek->size == kUnknownSize)
                    break;
                in = seek->end(e->end(end));
                if (seek->id != kSeek)
                    continue;
                quint64 id = 0;
                std::optional<quint64> position;
                for (qint64 s = seek->body; s < in && budget-- > 0;) {
                    const std::optional<Element> f = elementAt(file, s, in);
                    if (!f || f->size == kUnknownSize)
                        break;
                    if (f->id == kSeekId)
                        id = readUnsigned(file, *f).value_or(0);
                    else if (f->id == kSeekPosition)
                        position = readUnsigned(file, *f);
                    s = f->end(in);
                }
                if (id == kTracks && position && *position < quint64(end - segment->body))
                    tracksAt = segment->body + qint64(*position);
            }
        }
        if (e->id == kCluster || e->size == kUnknownSize) {
            // The media starts: the track list, if any, is where the seek
            // head says.
            if (!tracksAt || *tracksAt <= at)
                return {};
            at = *tracksAt;
            continue;
        }
        at = e->end(end);
    }
    return {};
}

Crop cropOf(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return {};
    const QByteArray head = file.read(8);
    Crop crop;
    if (head.startsWith(QByteArray("\x1A\x45\xDF\xA3", 4)))
        crop = readMatroska(file);
    else if (head.size() == 8)
        crop = readMp4(file);
    return crop.isValid() ? crop : Crop();
}

QString filterFor(const Crop &crop)
{
    if (!crop.isValid())
        return {};
    // The size no larger than the frame that arrives ([...] passes the
    // commas to FFmpeg): a frame smaller than the container said (a stream
    // that changes size) is cut as far as it goes rather than failing the
    // filter, which mpv would then drop and show the frame uncut.
    return QStringLiteral("lavfi-crop=w=[min(%1,iw)]:h=[min(%2,ih)]:x=%3:y=%4:exact=1")
        .arg(crop.rect.width())
        .arg(crop.rect.height())
        .arg(crop.rect.x())
        .arg(crop.rect.y());
}

QString videoCropFor(const Crop &crop)
{
    if (!crop.isValid())
        return {};
    return QStringLiteral("%1x%2+0+0").arg(crop.rect.width()).arg(crop.rect.height());
}

} // namespace containercrop
