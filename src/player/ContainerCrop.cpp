#include "ContainerCrop.h"

#include "player/LocalStreams.h"
#include "player/MatroskaStart.h"
#include "player/VrMesh.h"

#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <optional>

namespace containercrop {

namespace {

// Bounds on what a damaged or hostile file can make the readers do.
constexpr int kMaxBoxes = 4096;          // boxes or elements looked at, in all
constexpr qint64 kMaxStsdBytes = 1 << 20;   // a sample description read whole

// How the headers are read: in a few large reads, kept in memory, as each
// read from a network share can cost a round trip to its server (tens of
// ms on a slow one; the walk to a track list looks at 20-50 headers).
constexpr qint64 kFirstRead = 8 * 1024;     // from the file's start
constexpr qint64 kReadAhead = 64 * 1024;    // at least, for any later read
constexpr qint64 kWholeMoov = 2 << 20;      // a movie box read whole, at most
constexpr qint64 kMaxHeld = 4 << 20;        // kept in memory at most

// The file's bytes for the readers below, read ahead and kept in memory.
// The first read takes the file's first 8 KiB: the whole header region of
// most files (FFmpeg's, and mkvmerge's after its 4 KB of reserved space).
// Past it, a read for bytes not held takes what follows them too, up to
// the end of the region the reader walks (setRegion), and 64 KiB at most
// unless the region says more:
// - MP4: until the movie box ("moov") is found, a read takes only what is
//   asked for (a box's header), or, within the file's last 64 KiB, the
//   rest of the file: where a movie box comes last, that is the movie
//   box. Once found, the movie box is the region, and one of up to 2 MiB is
//   read whole, so a video track behind a large sound track costs no read
//   of its own; a larger one is read 64 KiB at a time.
// - Matroska: inside the track list, a read goes no further than its end.
//   Between the segment's elements, no further than the element that the
//   seek head names next after the track list (the track list ends there
//   at the latest), or the segment's end.
// So an MP4 or Matroska file's headers take one or two reads; three where
// the movie box starts past the first 8 KiB, but not in the file's last
// 64 KiB; more only where a movie box over 2 MiB holds its video track
// past its first 64 KiB. Nothing of an MP4's media past the first 8 KiB
// is read, nor of a Matroska file's but where its track list starts past
// the first 8 KiB and the seek head names nothing between it and the
// first cluster (mkvmerge's files with a long title), or comes after a
// cluster: there, up to 64 KiB of the cluster, which mpv reads next. On a
// share that goes silent part-way, the reader so waits no sooner than mpv,
// which reads the movie box or the track list whole as it opens the file.
class Reader
{
public:
    explicit Reader(QIODevice &file) : m_file(file), m_size(qMax<qint64>(file.size(), 0)) {}

    qint64 size() const { return m_size; }

    /// Later reads read ahead no further than `end`, and `ahead` bytes at
    /// most.
    void setRegion(qint64 end, qint64 ahead = kReadAhead)
    {
        m_region = qBound<qint64>(0, end, m_size);
        m_ahead = ahead;
    }

    /// Up to `len` bytes at `at`, none at or past `limit` (the end of what
    /// holds them): fewer where the file ends or a read fails.
    QByteArray read(qint64 at, qint64 len, qint64 limit)
    {
        len = qMin(len, qMin(limit, m_size) - at);
        if (at < 0 || len <= 0)
            return {};
        if (at < m_heldAt || at + len > m_heldAt + m_held.size())
            fetch(at, at + len);
        const qint64 from = at - m_heldAt;
        if (from < 0 || from >= m_held.size())
            return {};
        return m_held.mid(int(from), int(qMin(len, m_held.size() - from)));
    }

private:
    // Reads in what [at, needEnd) lacks, and what follows it, in one read.
    void fetch(qint64 at, qint64 needEnd)
    {
        const qint64 heldEnd = m_heldAt + m_held.size();
        // Go on from what is held, if this follows on from it.
        const bool append = !m_held.isEmpty() && at >= m_heldAt && at <= heldEnd;
        const qint64 from = append ? heldEnd : at;
        qint64 ahead = 0;
        if (from == 0 && m_held.isEmpty())
            ahead = kFirstRead;
        else if (m_region >= 0)
            ahead = qMin(m_ahead, m_region - from);
        else if (m_size - from <= kReadAhead)
            ahead = m_size - from;   // the file's tail
        const qint64 to = qMin(m_size, qMax(needEnd, from + ahead));
        if (to <= from || !m_file.seek(from)) {
            m_held.clear();
            m_heldAt = at;
            return;
        }
        const QByteArray got = m_file.read(to - from);
        if (append && m_held.size() + got.size() <= kMaxHeld) {
            m_held += got;
        } else if (append) {
            // Too much to keep: from `at` on alone.
            m_held = m_held.mid(int(at - m_heldAt)) + got;
            m_heldAt = at;
        } else {
            m_held = got;
            m_heldAt = at;
        }
    }

    QIODevice &m_file;
    const qint64 m_size;
    qint64 m_region = -1;  // where read-ahead ends; -1: not known yet
    qint64 m_ahead = kReadAhead;   // how far it goes at most
    QByteArray m_held;     // the file's bytes from m_heldAt on
    qint64 m_heldAt = 0;
};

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
std::optional<Box> boxAt(Reader &file, qint64 at, qint64 limit)
{
    if (at + 8 > limit)
        return std::nullopt;
    const QByteArray head = file.read(at, 16, limit);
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
std::optional<Box> findChild(Reader &file, qint64 from, qint64 to, const char *type, int &budget)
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
// entry", QuickTime's "image description": 78 bytes of fields, then boxes),
// and, given `header`, its frame and what its boxes say of a VR picture.
Crop cropOfSampleEntry(const QByteArray &entry, Header *header = nullptr)
{
    Crop crop;
    constexpr int kFields = 8 + 78;
    if (entry.size() < kFields)
        return crop;
    crop.frame = QSize(int(bigEndian(entry, 8 + 24, 2)), int(bigEndian(entry, 8 + 26, 2)));
    if (header) {
        header->frame = crop.frame;
        header->vr = vrview::fromSampleEntryBoxes(entry.mid(kFields));
    }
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
constexpr quint32 kDisplayWidth = 0x54B0;
constexpr quint32 kDisplayHeight = 0x54BA;
constexpr quint32 kDisplayUnit = 0x54B2;
constexpr quint32 kStereoMode = 0x53B8;
constexpr quint32 kProjection = 0x7670;
constexpr quint32 kProjectionType = 0x7671;
constexpr quint32 kProjectionPrivate = 0x7672;
constexpr quint32 kProjectionPoseRoll = 0x7675;
constexpr quint64 kMaxProjectionPrivate = vrview::kMostPackedMeshBytes;   // a mesh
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
std::optional<Element> elementAt(Reader &file, qint64 at, qint64 limit, bool mayBeCut = false)
{
    if (at >= limit)
        return std::nullopt;
    const QByteArray head = file.read(at, 12, limit);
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

std::optional<quint64> readUnsigned(Reader &file, const Element &e)
{
    if (e.size == 0 || e.size > 8)
        return e.size == 0 ? std::optional<quint64>(0) : std::nullopt;
    const QByteArray b = file.read(e.body, qint64(e.size), e.body + qint64(e.size));
    if (b.size() != int(e.size))
        return std::nullopt;
    return bigEndian(b, 0, b.size());
}

std::optional<double> readFloat(Reader &file, const Element &e)
{
    if (e.size != 4 && e.size != 8)
        return std::nullopt;
    const QByteArray b = file.read(e.body, qint64(e.size), e.body + qint64(e.size));
    if (b.size() != int(e.size))
        return std::nullopt;
    const quint64 bits = bigEndian(b, 0, b.size());
    if (e.size == 4) {
        float f;
        const auto u = quint32(bits);
        std::memcpy(&f, &u, 4);
        return double(f);
    }
    double d;
    std::memcpy(&d, &bits, 8);
    return d;
}

// The crop of the first video track among the TrackEntry elements in
// [from, to), and, given `picture`, all it says of its picture.
Crop matroskaTracks(Reader &file, qint64 from, qint64 to, int &budget, MatroskaPicture *picture = nullptr)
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
        quint64 displayWidth = 0, displayHeight = 0, displayUnit = 0;
        double roll = 0;
        std::optional<quint64> stereoMode, projectionType;
        QByteArray projectionPrivate;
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
            case kDisplayWidth: field = &displayWidth; break;
            case kDisplayHeight: field = &displayHeight; break;
            case kDisplayUnit: field = &displayUnit; break;
            case kProjection:
                for (qint64 p = e->body; p < e->end(end) && budget-- > 0;) {
                    const std::optional<Element> f = elementAt(file, p, e->end(end));
                    if (!f || f->size == kUnknownSize)
                        break;
                    if (f->id == kProjectionPoseRoll)
                        roll = readFloat(file, *f).value_or(0.0);
                    else if (f->id == kProjectionType)
                        projectionType = readUnsigned(file, *f);
                    else if (f->id == kProjectionPrivate && f->size <= kMaxProjectionPrivate)
                        projectionPrivate = file.read(f->body, qint64(f->size), f->body + qint64(f->size));
                    p = f->end(e->end(end));
                }
                break;
            case kStereoMode: stereoMode = readUnsigned(file, *e); break;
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
        if (picture && width > 0 && height > 0 && width <= 1 << 16 && height <= 1 << 16) {
            picture->frame = QSize(int(width), int(height));
            picture->shown = crop.frame.isValid() ? crop.rect : QRect(QPoint(), picture->frame);
            if (displayWidth <= 1 << 20 && displayHeight <= 1 << 20)
                picture->display = QSize(int(displayWidth), int(displayHeight));
            picture->displayUnit = displayUnit;
            picture->roll = std::isfinite(roll) ? roll : 0.0;
            picture->vr = vrview::fromMatroska(projectionType, projectionPrivate, stereoMode);
        }
        return crop;   // the first video track's, crop or none
    }
    return {};
}

// Google's first form of spherical video: an XML document in a "uuid" box
// of the track (sphericalUuid()), read up to 64 KiB.
vrview::Metadata sphericalXmlOf(Reader &file, const Box &trak, int &budget)
{
    const QByteArray uuid = vrview::sphericalUuid();
    for (qint64 at = trak.body; budget-- > 0;) {
        const std::optional<Box> box = findChild(file, at, trak.end, "uuid", budget);
        if (!box)
            break;
        at = box->end;
        if (box->end - box->body < 16 || file.read(box->body, 16, box->end) != uuid)
            continue;
        const qint64 length = qMin<qint64>(box->end - box->body - 16, 64 * 1024);
        return vrview::fromSphericalXml(file.read(box->body + 16, length, box->end));
    }
    return {};
}


// Header::sounds of a track list, its TrackEntry elements in [from, to).
QList<ambisonic::Setup> matroskaSounds(Reader &file, qint64 from, qint64 to, int &budget)
{
    constexpr quint32 kTrackNumber = 0xD7;
    constexpr quint32 kCodecId = 0x86;
    constexpr quint32 kCodecPrivate = 0x63A2;
    constexpr quint64 kMostPrivate = 64 * 1024;
    QList<ambisonic::Setup> sounds;
    for (qint64 at = from; budget-- > 0;) {
        const std::optional<Element> entry = elementAt(file, at, to);
        if (!entry || entry->size == kUnknownSize)
            break;
        at = entry->end(to);
        if (entry->id != kTrackEntry)
            continue;
        bool opus = false;
        ambisonic::Setup sound;
        for (qint64 in = entry->body; in < at && budget-- > 0;) {
            const std::optional<Element> e = elementAt(file, in, at);
            if (!e || e->size == kUnknownSize)
                break;
            if (e->id == kTrackNumber) {
                sound.track = qint64(readUnsigned(file, *e).value_or(0));
            } else if (e->id == kCodecId) {
                opus = file.read(e->body, 6, e->end(at)) == "A_OPUS";
            } else if (e->id == kCodecPrivate && e->size <= kMostPrivate) {
                sound.at = e->body;
                sound.bytes = file.read(e->body, qint64(e->size), e->end(at));
            }
            in = e->end(at);
        }
        if (opus && !sound.bytes.isEmpty())
            sounds.append(sound);
    }
    return sounds;
}

// A movie box of up to 2 MiB is read whole: mpv reads all of it as it
// opens the file, and the video track may lie behind a large sound
// track's tables.
void readInMovieBox(Reader &file, const Box &moov)
{
    file.setRegion(moov.end, moov.end - moov.start <= kWholeMoov ? kWholeMoov : kReadAhead);
}

// One entry of a track's sample description says that its samples are
// encrypted; `records` becomes true where the file must then hold a record
// for each of them (hasEncryptionRecords()). Its boxes are looked for by
// name: how many fields come before them differs between pictures, sound,
// and QuickTime's versions of sound.
bool entrySaysEncrypted(const QByteArray &entry, bool *records)
{
    const QByteArray format = entry.mid(4, 4);
    // iTunes' films and songs, and Audible's books: a format of their own.
    if (format == "drmi" || format == "drms" || format == "aavd")
        return true;
    if (format != "encv" && format != "enca")
        return false;
    // Common encryption (ISO/IEC 23001-7 8.2), as streaming services use:
    // after the "tenc" box's version, flags and two more bytes, 1 if the
    // samples are encrypted, 0 if they aren't. (Records are asked for also
    // where the samples share one start value, and sound may do without:
    // nothing else tells such a file from one that was unlocked and kept
    // its header. Better no message on a locked one than a false one.)
    const qsizetype tenc = entry.indexOf("tenc");
    if (tenc < 0 || tenc + 10 >= entry.size() || entry[tenc + 10] != 1)
        return false;
    *records = true;
    return true;
}

// The records of how samples are encrypted ("senc", "saiz"), in the track
// or in one of the file's first fragments (a film can start with some
// seconds unlocked). Whoever unlocks a film's fragments drops them, but may
// leave its header as it was: such a film plays.
bool hasEncryptionRecords(Reader &file, const Box &trak, const Box &stbl, const Box &moov, int &budget)
{
    if (findChild(file, stbl.body, stbl.end, "saiz", budget) || findChild(file, stbl.body, stbl.end, "senc", budget)
        || findChild(file, trak.body, trak.end, "senc", budget))
        return true;
    constexpr int kFragments = 64;
    file.setRegion(file.size(), 16 * 1024);
    qint64 at = moov.end;
    for (int n = 0; n < kFragments; ++n) {
        const std::optional<Box> moof = findChild(file, at, file.size(), "moof", budget);
        if (!moof)
            return false;
        const QByteArray fragment = file.read(moof->body, qMin(moof->end - moof->body, kMaxStsdBytes), moof->end);
        if (fragment.contains("senc") || fragment.contains("saiz"))
            return true;
        at = moof->end;
    }
    return false;
}

// The sound of the track with this sample table is AAC as an encoder
// writes it, whatever its description says: a file that was unlocked, its
// old description kept, plays. The first 3 bits of each piece of AAC name
// its first element, and no encoder starts one with a coupling channel (2)
// or the end (7), while an encrypted piece does so one time in four: none
// in 64 is chance once in 100 million. Fewer, in a short clip or one cut
// off, are taken at their word too: better no message on a locked one than a
// false one. Pieces under 16 bytes (silence) say nothing: Apple's encryption
// leaves those as they are. False where no piece is listed (a film in
// fragments) or there.
bool soundReadsAsPlainAac(Reader &file, const Box &stbl, int &budget)
{
    constexpr int kPieces = 64;
    constexpr int kMostPieces = 4096;   // looked at to find those
    const auto table = [&](const char *type, qint64 most) {
        const std::optional<Box> box = findChild(file, stbl.body, stbl.end, type, budget);
        return box ? file.read(box->body, most, box->end) : QByteArray();
    };
    const QByteArray sizes = table("stsz", 12 + 4 * kMostPieces);
    const QByteArray runs = table("stsc", 8 + 12 * kMostPieces);
    QByteArray places = table("stco", 8 + 4 * kMostPieces);
    const int width = places.isEmpty() ? 8 : 4;
    if (places.isEmpty())
        places = table("co64", 8 + 8 * kMostPieces);
    if (sizes.size() < 12 || bigEndian(sizes, 4, 4) != 0 || runs.size() < 20)
        return false;   // all of one size: not AAC
    const quint64 listed = qMin(bigEndian(sizes, 8, 4), quint64(sizes.size() - 12) / 4);
    file.setRegion(file.size(), 16 * 1024);
    int plain = 0, piece = 0, run = 8;
    for (int chunk = 1; 8 + chunk * width <= places.size(); ++chunk) {
        while (run + 24 <= runs.size() && bigEndian(runs, run + 12, 4) <= quint64(chunk))
            run += 12;
        qint64 at = qint64(bigEndian(places, 8 + (chunk - 1) * width, width));
        for (quint64 n = bigEndian(runs, run + 4, 4); n > 0; --n, ++piece) {
            if (quint64(piece) >= listed)
                return piece > 0;
            const qint64 size = qint64(bigEndian(sizes, 12 + 4 * piece, 4));
            if (size >= 16) {
                const QByteArray first = file.read(at, 1, file.size());
                if (first.isEmpty())
                    return piece > 0;   // the file is cut off here
                const int element = quint8(first[0]) >> 5;
                if (element == 2 || element == 7)
                    return false;
                if (++plain == kPieces)
                    return true;
            }
            at += size;
        }
    }
    return piece > 0;
}

// The track's number, as other tracks name it.
quint64 trackId(Reader &file, const Box &trak, int &budget)
{
    const std::optional<Box> tkhd = findChild(file, trak.body, trak.end, "tkhd", budget);
    const QByteArray head = tkhd ? file.read(tkhd->body, 24, tkhd->end) : QByteArray();
    const int at = !head.isEmpty() && head[0] == 1 ? 20 : 12;   // after two times, of 8 bytes or 4
    return at + 4 <= head.size() ? bigEndian(head, at, 4) : 0;
}

// The numbers of the tracks that hold this one's chapters: their names and
// their pictures, which FFmpeg doesn't play as a film's.
QList<quint64> chapterTracks(Reader &file, const Box &trak, int &budget)
{
    QList<quint64> ids;
    const std::optional<Box> tref = findChild(file, trak.body, trak.end, "tref", budget);
    const std::optional<Box> chap = tref ? findChild(file, tref->body, tref->end, "chap", budget) : std::nullopt;
    const QByteArray named = chap ? file.read(chap->body, qMin<qint64>(chap->end - chap->body, 64), chap->end)
                                  : QByteArray();
    for (int at = 0; at + 4 <= named.size(); at += 4)
        ids += bigEndian(named, at, 4);
    return ids;
}

// Header::copyProtected of an MP4 or QuickTime file with this movie box,
// whose first track is at `tracks`. Of a file that isn't, its first picture
// or sound track alone is read.
bool mp4CopyProtected(Reader &file, const Box &moov, qint64 tracks)
{
    int budget = kMaxBoxes;
    bool found = false;
    QList<quint64> pictures, chapters;
    for (qint64 at = tracks; budget > 0;) {
        readInMovieBox(file, moov);
        const std::optional<Box> trak = findChild(file, at, moov.end, "trak", budget);
        if (!trak) {
            return found && budget > 0 && std::all_of(pictures.cbegin(), pictures.cend(), [&](quint64 id) {
                       return chapters.contains(id);
                   });
        }
        at = trak->end;
        const std::optional<Box> mdia = findChild(file, trak->body, trak->end, "mdia", budget);
        const std::optional<Box> hdlr = mdia ? findChild(file, mdia->body, mdia->end, "hdlr", budget) : std::nullopt;
        const QByteArray kind = hdlr ? file.read(hdlr->body + 8, 4, hdlr->end) : QByteArray();
        if (kind != "vide" && kind != "soun")
            continue;
        std::optional<Box> stbl = findChild(file, mdia->body, mdia->end, "minf", budget);
        if (stbl)
            stbl = findChild(file, stbl->body, stbl->end, "stbl", budget);
        const std::optional<Box> box = stbl ? findChild(file, stbl->body, stbl->end, "stsd", budget) : std::nullopt;
        if (!box || box->end - box->body > kMaxStsdBytes)
            return false;
        const QByteArray stsd = file.read(box->body, box->end - box->body, box->end);
        // An iTunes film's pictures for its chapters aren't locked. Those of
        // a film of such pictures (Motion JPEG) play: a locked track has to
        // name them as its chapters'.
        if (kind == "vide" && (stsd.mid(12, 4) == "jpeg" || stsd.mid(12, 4) == "png ")) {
            pictures += trackId(file, *trak, budget);
            continue;
        }
        // More than one entry: a film can start unlocked, each part with
        // its own.
        const quint64 entries = stsd.size() < 16 ? 0 : bigEndian(stsd, 4, 4);
        if (entries == 0)
            return false;
        int entryAt = 8;
        bool records = false;
        for (quint64 n = 0; n < entries; ++n) {
            const quint64 size = entryAt + 8 <= stsd.size() ? bigEndian(stsd, entryAt, 4) : 0;
            if (size < 8 || size > quint64(stsd.size() - entryAt)
                || !entrySaysEncrypted(stsd.mid(entryAt, int(size)), &records))
                return false;
            entryAt += int(size);
        }
        if (records && !hasEncryptionRecords(file, *trak, *stbl, moov, budget))
            return false;
        chapters += chapterTracks(file, *trak, budget);
        if (kind == "soun" && soundReadsAsPlainAac(file, *stbl, budget))
            return false;
        found = true;
    }
    return false;
}

// One of Header::sounds: the first sample entry of a sound track, where it
// is Opus or holds Google's box.
void readSound(Reader &file, const Box &trak, const Box &mdia, int &budget, QList<ambisonic::Setup> &sounds)
{
    std::optional<Box> box = findChild(file, mdia.body, mdia.end, "minf", budget);
    if (box)
        box = findChild(file, box->body, box->end, "stbl", budget);
    if (box)
        box = findChild(file, box->body, box->end, "stsd", budget);
    if (!box || box->end - box->body > kMaxStsdBytes)
        return;
    const QByteArray stsd = file.read(box->body, box->end - box->body, box->end);
    const quint64 size = stsd.size() < 16 || bigEndian(stsd, 4, 4) == 0 ? 0 : bigEndian(stsd, 8, 4);
    if (size < 8 || size > quint64(stsd.size() - 8))
        return;
    const QByteArray entry = stsd.mid(8, int(size));
    if (entry.mid(4, 4) == "Opus" || entry.contains("SA3D"))
        sounds.append({qint64(trackId(file, trak, budget)), box->body + 8, entry});
}

// The rest of Header::sounds: the tracks from `at` on.
void readSoundsFrom(Reader &file, qint64 at, const Box &moov, QList<ambisonic::Setup> &sounds)
{
    for (int budget = kMaxBoxes; budget > 0;) {
        const std::optional<Box> trak = findChild(file, at, moov.end, "trak", budget);
        if (!trak)
            return;
        at = trak->end;
        const std::optional<Box> mdia = findChild(file, trak->body, trak->end, "mdia", budget);
        const std::optional<Box> hdlr = mdia ? findChild(file, mdia->body, mdia->end, "hdlr", budget) : std::nullopt;
        if (hdlr && file.read(hdlr->body + 8, 4, hdlr->end) == "soun")
            readSound(file, *trak, *mdia, budget, sounds);
    }
}

// Header::startsAt of the file with this movie box, whose first track is at
// `tracks`. A file with a track that starts at once is told at that track,
// its first one mostly.
double mp4StartsAt(Reader &file, const Box &moov, qint64 tracks)
{
    int budget = kMaxBoxes;
    std::optional<double> shortest;
    quint64 movieScale = 0;
    for (qint64 at = tracks; budget > 0;) {
        const std::optional<Box> trak = findChild(file, at, moov.end, "trak", budget);
        if (!trak)
            return budget > 0 ? shortest.value_or(0) : 0;
        at = trak->end;
        const std::optional<Box> mdia = findChild(file, trak->body, trak->end, "mdia", budget);
        const std::optional<Box> hdlr = mdia ? findChild(file, mdia->body, mdia->end, "hdlr", budget) : std::nullopt;
        const QByteArray kind = hdlr ? file.read(hdlr->body + 8, 4, hdlr->end) : QByteArray();
        if (kind != "vide" && kind != "soun")
            continue;
        // The first edit: empty if its media time is -1.
        const std::optional<Box> edts = findChild(file, trak->body, trak->end, "edts", budget);
        const std::optional<Box> elst = edts ? findChild(file, edts->body, edts->end, "elst", budget) : std::nullopt;
        constexpr int kMaxEdits = 64;   // more: left as it is
        const QByteArray list = elst ? file.read(elst->body, std::min<qint64>(8 + kMaxEdits * 20, elst->end - elst->body),
                                                 elst->end)
                                     : QByteArray();
        const int wide = !list.isEmpty() && list[0] == 1 ? 8 : 4;   // bytes of a time
        const int editBytes = 2 * wide + 4;
        const quint64 edits = list.size() >= 8 ? bigEndian(list, 4, 4) : 0;
        if (edits == 0 || edits > quint64((list.size() - 8) / editBytes)
            || bigEndian(list, 8 + wide, wide) != (wide == 8 ? ~quint64(0) : 0xFFFFFFFFu))
            return 0;
        // Edits last in the movie's time scale.
        if (movieScale == 0) {
            const std::optional<Box> mvhd = findChild(file, moov.body, moov.end, "mvhd", budget);
            const QByteArray fields = mvhd ? file.read(mvhd->body, 24, mvhd->end) : QByteArray();
            const int scaleAt = !fields.isEmpty() && fields[0] == 1 ? 20 : 12;
            if (fields.size() >= scaleAt + 4)
                movieScale = bigEndian(fields, scaleAt, 4);
            if (movieScale == 0)
                return 0;
        }
        const double lasts = double(bigEndian(list, 8, wide)) / double(movieScale);
        if (lasts < kLateStart)
            return 0;
        // Frames that the edits after it leave out: FFmpeg's length of such a
        // track is that of all its frames, up to the wait and the edits
        // together, so with the wait gone the bar would be that much too
        // long, with nothing at its end. Such a clip is left as it is.
        double shown = 0;
        for (quint64 i = 1; i < edits; ++i)
            shown += double(bigEndian(list, 8 + int(i) * editBytes, wide)) / double(movieScale);
        const std::optional<Box> mdhd = findChild(file, mdia->body, mdia->end, "mdhd", budget);
        const QByteArray fields = mdhd ? file.read(mdhd->body, 32, mdhd->end) : QByteArray();
        const int timeWide = !fields.isEmpty() && fields[0] == 1 ? 8 : 4;
        const int scaleAt = 4 + 2 * timeWide;
        if (fields.size() < scaleAt + 4 + timeWide || bigEndian(fields, scaleAt, 4) == 0)
            return 0;
        const quint64 ticks = bigEndian(fields, scaleAt + 4, timeWide);
        const double frames = ticks == (timeWide == 8 ? ~quint64(0) : 0xFFFFFFFFu)   // not known
                                  ? lasts + shown
                                  : double(ticks) / double(bigEndian(fields, scaleAt, 4));
        constexpr double kLeftOut = 0.25;
        if (shown > 0 && std::min(frames, lasts + shown) - shown > kLeftOut)
            return 0;
        shortest = std::min(shortest.value_or(lasts), lasts);
    }
    return 0;
}

Crop mp4(Reader &file, Header *header = nullptr)
{
    int budget = kMaxBoxes;
    const qint64 size = file.size();
    const std::optional<Box> moov = findChild(file, 0, size, "moov", budget);
    if (!moov)
        return {};
    readInMovieBox(file, *moov);
    // Both looks start here, not at the movie box's start, which a large box
    // before the tracks may have put out of what is held (a read more).
    const std::optional<Box> first = findChild(file, moov->body, moov->end, "trak", budget);
    if (!first)
        return {};
    if (header) {
        header->copyProtected = mp4CopyProtected(file, *moov, first->start);
        readInMovieBox(file, *moov);
        header->startsAt = mp4StartsAt(file, *moov, first->start);
        readInMovieBox(file, *moov);
    }
    for (qint64 at = first->start; budget-- > 0;) {
        const std::optional<Box> trak = findChild(file, at, moov->end, "trak", budget);
        if (!trak)
            return {};
        at = trak->end;
        const std::optional<Box> mdia = findChild(file, trak->body, trak->end, "mdia", budget);
        if (!mdia)
            continue;
        const std::optional<Box> hdlr = findChild(file, mdia->body, mdia->end, "hdlr", budget);
        const QByteArray kind = hdlr ? file.read(hdlr->body + 8, 4, hdlr->end) : QByteArray();
        if (kind == "soun" && header)
            readSound(file, *trak, *mdia, budget, header->sounds);
        if (kind != "vide")
            continue;
        std::optional<Box> box = findChild(file, mdia->body, mdia->end, "minf", budget);
        if (box)
            box = findChild(file, box->body, box->end, "stbl", budget);
        if (box)
            box = findChild(file, box->body, box->end, "stsd", budget);
        if (!box || box->end - box->body > kMaxStsdBytes)
            return {};
        const QByteArray stsd = file.read(box->body, box->end - box->body, box->end);
        // Version and flags (4 bytes), the number of entries (4), then the
        // entries: the first describes the video.
        if (stsd.size() < 16 || bigEndian(stsd, 4, 4) == 0)
            return {};
        const quint64 entrySize = bigEndian(stsd, 8, 4);
        if (entrySize < 8 || entrySize > quint64(stsd.size() - 8))
            return {};
        const Crop crop = cropOfSampleEntry(stsd.mid(8, int(entrySize)), header);   // the first video track's
        // Google's first form, where the sample entry says nothing of a
        // sphere; one that says the picture is flat (Apple's) is kept unless
        // the XML says it is VR.
        if (header && !header->vr.marked) {
            const vrview::Metadata xml = sphericalXmlOf(file, *trak, budget);
            if (xml.marked)
                header->vr = xml;
        }
        // Its sound, which mostly comes after the picture: walked in the
        // file's order, for the fewest reads.
        if (header)
            readSoundsFrom(file, at, *moov, header->sounds);
        return crop;
    }
    return {};
}

Crop matroska(Reader &file, MatroskaPicture *picture = nullptr, QList<ambisonic::Setup> *sounds = nullptr)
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
    qint64 afterTracks = end;         // the next element it names after that
    for (qint64 at = segment->body; budget-- > 0;) {
        // Between the segment's elements, read ahead no further than the
        // element that the seek head names next after the track list: the
        // track list ends there at the latest, and the media comes later.
        const qint64 upTo = tracksAt && at <= *tracksAt ? afterTracks : end;
        file.setRegion(upTo);
        const std::optional<Element> e = elementAt(file, at, end);
        if (!e)
            break;
        if (e->id == kTracks) {
            if (e->size == kUnknownSize)
                return {};
            // Its track entries, and no further. Not bounded by the seek
            // head's next element too: a damaged one that names a place
            // inside the track list would leave each element a read of its
            // own.
            file.setRegion(e->end(end));
            if (sounds) {
                int soundBudget = kMaxBoxes;
                *sounds = matroskaSounds(file, e->body, e->end(end), soundBudget);
            }
            return matroskaTracks(file, e->body, e->end(end), budget, picture);
        }
        if (e->id == kSeekHead && e->size != kUnknownSize && !tracksAt) {
            // Seek entries: an element's ID and where it starts in the segment.
            QList<qint64> named;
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
                if (position && *position < quint64(end - segment->body)) {
                    named.append(segment->body + qint64(*position));
                    if (id == kTracks)
                        tracksAt = named.last();
                }
            }
            for (const qint64 p : std::as_const(named)) {
                if (tracksAt && p > *tracksAt)
                    afterTracks = qMin(afterTracks, p);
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

} // namespace

bool Crop::isValid() const
{
    return frame.width() > 0 && frame.height() > 0 && !rect.isEmpty() && QRect(QPoint(), frame).contains(rect)
           && rect.size() != frame;
}

bool mayHaveCrop(const QString &path)
{
    static const char *const kSuffixes[] = {"mp4", "m4v", "mov", "qt", "3gp", "3g2", "mkv", "mk3d", "webm", "webmv"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const char *s : kSuffixes) {
        if (suffix == QLatin1String(s))
            return true;
    }
    return false;
}

bool mayBeCopyProtected(const QString &path)
{
    static const char *const kSuffixes[] = {"mp4", "m4v", "mov", "m4a", "m4b", "m4p", "aax", "ismv", "isma", "cmfv", "cmfa"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    return std::any_of(std::begin(kSuffixes), std::end(kSuffixes),
                       [&](const char *s) { return suffix == QLatin1String(s); });
}

bool mayStartLate(const QString &path)
{
    // MP4's other names: phones', cameras' (Insta360, GoPro, Sony), Flash's,
    // ringtones and Motion JPEG 2000.
    static const char *const kSuffixes[] = {"mp4v", "lmp4", "3gpp", "3gp2", "3gpp2", "k3g", "skm", "sdv", "insv",
                                            "360",  "lrv",  "moov", "mqv",  "f4v",   "f4a", "f4b", "m4r", "mj2",
                                            "mjp2"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    return mayHaveCrop(path) || mayBeCopyProtected(path) || mkvstart::isMatroskaFileName(path)
           || std::any_of(std::begin(kSuffixes), std::end(kSuffixes),
                          [&](const char *s) { return suffix == QLatin1String(s); });
}

Crop readMp4(QIODevice &file)
{
    Reader reader(file);
    return mp4(reader);
}

Crop readMatroska(QIODevice &file)
{
    Reader reader(file);
    return matroska(reader);
}

Header readMp4Header(QIODevice &file)
{
    Reader reader(file);
    Header header;
    header.crop = mp4(reader, &header);
    if (!header.crop.isValid())
        header.crop = Crop();
    return header;
}

Header readMatroskaHeader(QIODevice &file)
{
    Reader reader(file);
    MatroskaPicture picture;
    Header header;
    header.crop = matroska(reader, &picture, &header.sounds);
    if (!header.crop.isValid())
        header.crop = Crop();
    header.frame = picture.frame;
    header.vr = picture.vr;
    return header;
}

Header headerOf(const QString &path)
{
    // Unbuffered: the file is read only as Reader asks, in its few reads
    // (QFile's own buffer would read 16 KB at a time, past what is needed).
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return {};
    Reader reader(file);
    const QByteArray head = reader.read(0, 8, reader.size());
    Header header;
    if (head.startsWith(QByteArray("\x1A\x45\xDF\xA3", 4))) {
        MatroskaPicture picture;
        header.crop = matroska(reader, &picture, &header.sounds);
        header.frame = picture.frame;
        header.vr = picture.vr;
    } else if (head.size() == 8) {
        header.crop = mp4(reader, &header);
    }
    if (!header.crop.isValid())
        header.crop = Crop();
    return header;
}

Crop cropOf(const QString &path)
{
    return headerOf(path).crop;
}

MatroskaPicture matroskaPictureOf(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return {};
    Reader reader(file);
    MatroskaPicture picture;
    if (reader.read(0, 4, reader.size()).startsWith(QByteArray("\x1A\x45\xDF\xA3", 4)))
        matroska(reader, &picture);
    return picture;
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

QString videoCropForFilters(const QVariantList &filters)
{
    // filterFor()'s entry, as mpv gives it back: "lavfi-crop" with
    // w "[min(W,iw)]" and h "[min(H,ih)]" (the brackets may be gone).
    static const QRegularExpression kFirstNumber(QStringLiteral("(\\d+)"));
    for (const QVariant &entry : filters) {
        const QVariantMap map = entry.toMap();
        if (map.value(QStringLiteral("name")).toString() != QLatin1String("lavfi-crop"))
            continue;
        const QVariantMap params = map.value(QStringLiteral("params")).toMap();
        const QRegularExpressionMatch w = kFirstNumber.match(params.value(QStringLiteral("w")).toString());
        const QRegularExpressionMatch h = kFirstNumber.match(params.value(QStringLiteral("h")).toString());
        if (w.hasMatch() && h.hasMatch())
            return QStringLiteral("%1x%2+0+0").arg(w.captured(1), h.captured(1));
    }
    return {};
}

} // namespace containercrop
