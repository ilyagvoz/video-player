#include "TiVoClock.h"

#include "player/CloudFiles.h"
#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QUrl>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace tivoclock {

namespace {

constexpr char kProtocol[] = "vpty";
// The times roll over at 2^33 ticks of 90 kHz (26.5 hours).
constexpr qint64 kWrap = qint64(1) << 33;
constexpr qint64 kMask = kWrap - 1;
// A recording's times span no more than this: more is no one clock.
constexpr qint64 kMostSpan = qint64(24) * 3600 * 90000;
// The earliest time read counts as one just after the clock rolled over if
// it is less than this (0.5 s): sound read later may still come from before.
constexpr qint64 kNearStart = 45000;
// The chunks looked through at each end of a recording (4 MB), as
// medialength::countTiVo() does.
constexpr int kLookChunks = 32;

// A part header: a chunk of its own, which FFmpeg skips (ty.c).
constexpr quint32 kPartHeader = 0xF5467ABDu;
const uchar kVideoHeader[4] = {0x00, 0x00, 0x01, 0xE0};
const uchar kMpegAudioHeader[4] = {0x00, 0x00, 0x01, 0xC0};
const uchar kAc3AudioHeader[4] = {0x00, 0x00, 0x01, 0xBD};

quint32 be32(const uchar *p)
{
    return quint32(p[0]) << 24 | quint32(p[1]) << 16 | quint32(p[2]) << 8 | p[3];
}

// A record's size, as FFmpeg reads it (parse_chunk_headers()): 0 for one of
// extended data, which has no bytes of its own.
qint64 recordSize(const uchar *h)
{
    if (h[0] & 0x80)
        return 0;
    return (qint64(h[0]) << 12) | (qint64(h[1]) << 4) | (h[2] >> 4);
}

// FFmpeg's find_es_header(): where `header` starts among the first 5 bytes
// of `bytes` (`n` of them; bytes past those read as 0), or -1.
int findHeader(const uchar *bytes, qint64 n, const uchar header[4])
{
    const auto at = [&](qint64 i) -> uchar { return i < n ? bytes[i] : 0; };
    for (int count = 0; count < 5; ++count) {
        if (at(count) == header[0] && at(count + 1) == header[1] && at(count + 2) == header[2]
            && at(count + 3) == header[3])
            return count;
    }
    return -1;
}

// A time: 4 bits that name it, then 33 bits of 90 kHz in three parts, each
// followed by a marker bit (ff_parse_pes_pts()). The naming bits and the
// markers stay as they are.
qint64 readTime(const uchar f[5])
{
    return qint64((f[0] >> 1) & 7) << 30 | qint64(f[1]) << 22 | qint64(f[2] >> 1) << 15 | qint64(f[3]) << 7
           | f[4] >> 1;
}

void writeTime(uchar f[5], qint64 v)
{
    f[0] = uchar((f[0] & 0xF1) | ((v >> 29) & 0x0E));
    f[1] = uchar(v >> 22);
    f[2] = uchar((f[2] & 0x01) | ((v >> 14) & 0xFE));
    f[3] = uchar(v >> 7);
    f[4] = uchar((f[4] & 0x01) | ((v << 1) & 0xFE));
}

// A difference of two times, from -2^32 to 2^32 - 1 ticks: a time that
// rolled over past 2^33 is a little after one just before it.
qint64 signedTicks(qint64 d)
{
    d &= kMask;
    return d >= (kWrap >> 1) ? d - kWrap : d;
}

// A difference of two times, a later one's from an earlier one's, from
// -(2^33 - kMostSpan) to kMostSpan ticks: up to 24 hours on, past a roll
// over too, as a recording's last times are from its first. Read as
// signedTicks() does, a last time more than 13.25 hours on (half the
// clock) would come before the first, and a long recording whose clock
// never rolls over would look like one that started just after it did.
qint64 forwardTicks(qint64 d)
{
    d &= kMask;
    return d <= kMostSpan ? d : d - kWrap;
}

// What FFmpeg's look at the first chunks finds (TYDemuxContext).
struct Look {
    enum { Unknown, Series1, Series2 } series = Unknown;
    enum { NoSound, Ac3, Mpeg } audio = NoSound;
    enum { NoType, StandAlone, DirecTv } type = NoType;
    int pesLength = 0;
    int ptsOffset = 0;
    bool known() const { return series != Unknown && audio != NoSound && type != NoType; }
};

// ty.c, analyze_chunk(), on one chunk of 128 KB.
void analyze(const uchar *chunk, Look &look)
{
    if (be32(chunk) == kPartHeader)
        return;
    // Its 8-bit count of records alone; fewer than 5: a dead chunk.
    const int records = chunk[0];
    if (records < 5)
        return;
    const uchar *heads = chunk + 4;
    int n6e0 = 0, nbe0 = 0, n9c0 = 0, n3c0 = 0;
    for (int i = 0; i < records; ++i) {
        const uchar *h = heads + 16 * i;
        switch ((h[2] & 0x0F) << 8 | h[3]) {
        case 0x6E0: ++n6e0; break;
        case 0xBE0: ++nbe0; break;
        case 0x3C0: ++n3c0; break;
        case 0x9C0: ++n9c0; break;
        default: break;
        }
    }
    if (n6e0 > 0) {
        look.series = Look::Series1;
        look.pesLength = 11;
    } else if (nbe0 > 0) {
        look.series = Look::Series2;
        look.pesLength = 16;
    }
    if (n9c0 > 0) {
        look.audio = Look::Ac3;
        look.type = Look::DirecTv;
        look.ptsOffset = 9;
        look.pesLength = 14;
    } else if (n3c0 > 0) {
        look.audio = Look::Mpeg;
    }
    if (look.type != Look::NoType)
        return;
    // Where an MPEG sound record's time is: its PES header's sixth byte
    // with its top bit set (MPEG-2's) on a stand-alone box, else DirecTV's.
    qint64 dataOffset = 16 * qint64(records);
    for (int i = 0; i < records; ++i) {
        const uchar *h = heads + 16 * i;
        const qint64 size = recordSize(h);
        if (dataOffset + size > kChunk)
            break;
        if (((h[2] & 0x0F) << 8 | h[3]) == 0x3C0 && size > 15) {
            const qint64 left = kChunk - 4 - dataOffset;
            const int pes = findHeader(heads + dataOffset, left, kMpegAudioHeader);
            if (pes >= 0) {
                const qint64 sixth = dataOffset + 6 + pes;
                if (sixth < kChunk - 4 && (heads[sixth] & 0x80)) {
                    look.type = Look::StandAlone;
                    look.ptsOffset = 9;
                } else {
                    look.type = Look::DirecTv;
                    look.ptsOffset = 6;
                }
                break;
            }
        }
        dataOffset += size;
    }
}

// checkFile()'s last answers.
struct Looked {
    QString path;
    qint64 size = 0;
    QDateTime written;
    Fix fix;
};
std::mutex g_lookedMutex;
std::vector<Looked> g_looked;   // newest last
constexpr size_t kLookedKept = 4;

// Reads up to `n` bytes at `at`: fewer at the file's end; empty if a read
// failed.
std::optional<QByteArray> readAt(QIODevice &file, qint64 at, qint64 n)
{
    if (!file.seek(at))
        return std::nullopt;
    QByteArray b(n, Qt::Uninitialized);
    qint64 got = 0;
    while (got < n) {
        const qint64 r = file.read(b.data() + got, n - got);
        if (r < 0)
            return std::nullopt;
        if (r == 0)
            break;
        got += r;
    }
    b.resize(got);
    return b;
}

struct Stream {
    explicit Stream(const Fix &fix) : shifter(fix) {}
    QFile file;
    Shifter shifter;
    QByteArray ready;      // bytes given back by the shifter, not yet read
    qsizetype from = 0;    // how much of `ready` mpv has read
    bool ended = false;    // the file's last bytes went to the shifter
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    while (s->from >= s->ready.size()) {
        if (s->ended)
            return 0;
        s->ready.clear();
        s->from = 0;
        QByteArray chunk(kChunk, Qt::Uninitialized);
        qint64 got = 0;
        while (got < kChunk) {
            const qint64 r = s->file.read(chunk.data() + got, kChunk - got);
            if (r < 0)
                return -1;
            if (r == 0)
                break;
            got += r;
        }
        chunk.resize(got);
        const bool last = got < kChunk;
        s->shifter.push(std::move(chunk), last, s->ready);
        s->ended = last;
    }
    const qsizetype n = qsizetype(std::min<uint64_t>(nbytes, uint64_t(s->ready.size() - s->from)));
    std::memcpy(buf, s->ready.constData() + s->from, size_t(n));
    s->from += n;
    return n;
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
    const QString path = QUrl::fromPercentEncoding(url.mid(prefix.size()));
    // As OnLoad found it, unless the file has changed since: then looked at
    // again. With no fix it is read as it is.
    auto *s = new Stream(checkFile(path));
    if (!localstreams::openToRead(s->file, path)) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    info->cookie = s;
    info->read_fn = streamRead;
    // No seek_fn: read straight through, as every TiVo recording is
    // (LocalStreams.h, isTiVoRecording()); mpv holds it whole and seeks
    // among what it holds. FFmpeg's one look back, to the file's start
    // after its look at the first chunks, is within mpv's stream buffer
    // (Route::streamBuffer).
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

Kind kindOf(const QByteArray &firstChunks)
{
    // ty_read_header(): up to 3 chunks into one buffer, each read over the
    // last (a short read leaves the rest of the one before), until all is
    // known.
    std::vector<uchar> chunk(size_t(kChunk), 0);
    Look look;
    for (int i = 0; i < 3; ++i) {
        const qint64 at = i * kChunk;
        const qint64 n = std::min<qint64>(kChunk, firstChunks.size() - at);
        if (n > 0)
            std::memcpy(chunk.data(), firstChunks.constData() + at, size_t(n));
        analyze(chunk.data(), look);
        if (look.known())
            break;
    }
    Kind kind;
    if (!look.known())
        return kind;
    kind.pesLength = look.pesLength;
    kind.ptsOffset = look.ptsOffset;
    kind.ac3 = look.audio == Look::Ac3;
    return kind;
}

Reader::Reader(const Kind &kind) : m_kind(kind)
{
    std::fill(std::begin(m_pesAt), std::end(m_pesAt), qint64(-1));
}

bool Reader::chunk(const uchar *c, qint64 n, qint64 at, const TimeFound &found)
{
    if (m_ended)
        return false;
    // get_chunk(): a chunk of nothing (its first 4 bytes 0) ends FFmpeg's
    // reading, and so does a short one, the file's last: its read reached
    // the end, and FFmpeg reads none of its records (avio_feof()).
    if (n < kChunk || be32(c) == 0) {
        m_ended = true;
        return false;
    }
    if (be32(c) == kPartHeader)
        return true;
    // Its count of records: 8 bits, or 16 if its fourth byte's top bit is
    // set. Too many, or none: FFmpeg reads no more.
    const int records = (c[3] & 0x80) ? (c[1] << 8 | c[0]) : c[0];
    if (records <= 0 || qint64(records) * 16 >= kChunk - 4) {
        m_ended = true;
        return false;
    }
    qint64 pos = 4 + 16 * qint64(records);
    for (int r = 0; r < records; ++r) {
        const uchar *h = c + 4 + 16 * r;
        const qint64 size = recordSize(h);
        if (size <= 0)
            continue;
        // Past the chunk's end (damage): FFmpeg says so and mpv asks again,
        // and FFmpeg goes on with the next record from where this one
        // would have begun.
        if (pos + size > kChunk)
            continue;
        if (h[3] == 0xE0)
            video(c + pos, size, h[2] & 0x0F, at + pos, found);
        else if (h[3] == 0xC0)
            audio(c + pos, size, h[2] & 0x0F, at + pos, found);
        pos += size;
    }
    return true;
}

void Reader::video(const uchar *rec, qint64 size, int kind, qint64 at, const TimeFound &found)
{
    // demux_video(): a record that isn't a continued block (02), or of
    // kinds 0C and 08, may start with a PES header (among its first
    // bytes); FFmpeg takes the time 9 bytes into it for the picture's.
    // FFmpeg reads those bytes even past the record's end (into the next
    // record's): those aren't this time's, and stay as they are.
    if (kind == 0x02 || kind == 0x0C || kind == 0x08 || size <= 4)
        return;
    const int o = findHeader(rec, size, kVideoHeader);
    if (o < 0 || o + 9 + 5 > size)
        return;
    Place place;
    for (int k = 0; k < 5; ++k)
        place[size_t(k)] = at + o + 9 + k;
    found(place, true);
}

void Reader::audio(const uchar *rec, qint64 size, int kind, qint64 at, const TimeFound &found)
{
    // demux_audio().
    const uchar *header = m_kind.ac3 ? kAc3AudioHeader : kMpegAudioHeader;
    if (kind == 0x02) {
        // A continued block: the rest of a header begun in the record
        // before, if one was.
        if (m_pesCount <= 0)
            return;
        const int need = m_kind.pesLength - m_pesCount;
        const qint64 take = need >= size ? size : need;
        for (qint64 i = 0; i < take; ++i) {
            m_pes[m_pesCount + i] = rec[i];
            m_pesAt[m_pesCount + i] = at + i;
        }
        m_pesCount += int(take);
        if (need >= size)
            return;   // still not whole
        const int es = findHeader(m_pes, sizeof m_pes, header);
        if (es >= 0) {
            Place place;
            bool all = true;
            for (int k = 0; k < 5; ++k) {
                place[size_t(k)] = m_pesAt[es + m_kind.ptsOffset + k];
                all = all && place[size_t(k)] >= 0;
            }
            if (all)
                found(place, false);
        }
        m_pesCount = 0;
        return;
    }
    if (kind == 0x03) {
        // MPEG sound with a PES header. A record of that header alone (16
        // bytes, a stand-alone box's) gives the time of the sound records
        // after it.
        const int es = findHeader(rec, size, kMpegAudioHeader);
        if (es == 0 && size == 16) {
            Place place;
            for (int k = 0; k < 5; ++k)
                place[size_t(k)] = at + 9 + k;
            found(place, false);
            return;
        }
        syncPes(rec, size, es, at, found);
    } else if (kind == 0x09) {
        // AC-3 sound with a PES header (a DirecTV box's).
        syncPes(rec, size, findHeader(rec, size, kAc3AudioHeader), at, found);
    }
}

void Reader::syncPes(const uchar *rec, qint64 size, int offset, qint64 at, const TimeFound &found)
{
    // check_sync_pes(): a header not whole in its record is kept, to be
    // ended by the next continued block; one not found at all is taken
    // for one whose first 4 bytes were lost (FFmpeg's own zeros).
    if (offset < 0 || offset + m_kind.pesLength > size) {
        std::fill(std::begin(m_pesAt), std::end(m_pesAt), qint64(-1));
        if (offset < 0) {
            std::memset(m_pes, 0, 4);
            m_pesCount = 4;
            return;
        }
        m_pesCount = int(size - offset);
        for (int i = 0; i < m_pesCount; ++i) {
            m_pes[i] = rec[offset + i];
            m_pesAt[i] = at + offset + i;
        }
        return;
    }
    // Whole: its time, where it lies within the record (past it FFmpeg
    // reads its own zeros).
    if (offset + m_kind.ptsOffset + 5 > size)
        return;
    Place place;
    for (int k = 0; k < 5; ++k)
        place[size_t(k)] = at + offset + m_kind.ptsOffset + k;
    found(place, false);
}

qint64 Reader::pendingFrom() const
{
    qint64 from = -1;
    for (int i = 0; i < m_pesCount && i < int(std::size(m_pesAt)); ++i) {
        if (m_pesAt[i] >= 0 && (from < 0 || m_pesAt[i] < from))
            from = m_pesAt[i];
    }
    return from;
}

void Reader::forgetBefore(qint64 at)
{
    for (qint64 &p : m_pesAt) {
        if (p >= 0 && p < at)
            p = -1;
    }
}

Shifter::Shifter(const Fix &fix) : m_fix(fix), m_reader(fix.kind) {}

void Shifter::push(QByteArray chunk, bool last, QByteArray &out)
{
    const qint64 at = m_next;
    m_next += chunk.size();
    if (!m_fix.needed()) {
        out.append(chunk);
        return;
    }
    m_held.push_back({at, std::move(chunk)});
    Held &now = m_held.back();
    // Its own copy, written in place below (and never shared after).
    const auto *c = reinterpret_cast<const uchar *>(now.bytes.data());
    m_reader.chunk(c, now.bytes.size(), at, [&](const Reader::Place &place, bool) {
        uchar *bytes[5];
        for (size_t k = 0; k < place.size(); ++k) {
            bytes[k] = nullptr;
            if (place[k] < 0)
                return;   // a byte that isn't the file's: left as it is
            for (Held &h : m_held) {
                if (place[k] >= h.at && place[k] < h.at + h.bytes.size()) {
                    bytes[k] = reinterpret_cast<uchar *>(h.bytes.data()) + (place[k] - h.at);
                    break;
                }
            }
            if (!bytes[k])
                return;   // already given back
        }
        uchar t[5];
        for (int k = 0; k < 5; ++k)
            t[k] = *bytes[k];
        writeTime(t, (readTime(t) + m_fix.shift) & kMask);
        for (int k = 0; k < 5; ++k)
            *bytes[k] = t[k];
    });
    if (last || m_reader.ended()) {
        release(m_next, out);
        return;
    }
    // Held back from where a sound header begun isn't whole yet.
    const qint64 pending = m_reader.pendingFrom();
    release(pending < 0 ? m_next : pending, out);
    while (int(m_held.size()) > kMostHeld) {
        const Held &front = m_held.front();
        m_reader.forgetBefore(front.at + front.bytes.size());
        release(front.at + front.bytes.size(), out);
    }
}

void Shifter::release(qint64 upTo, QByteArray &out)
{
    while (!m_held.empty() && m_held.front().at + m_held.front().bytes.size() <= upTo) {
        out.append(m_held.front().bytes.constData(), m_held.front().bytes.size());
        m_held.pop_front();
    }
}

Fix check(QIODevice &file, const std::function<bool()> &goOn)
{
    const qint64 start = file.pos();
    const auto done = [&](Fix fix) {
        file.seek(start);
        return fix;
    };
    const auto stop = [&] { return goOn && !goOn(); };
    if (stop())
        return done({});
    const std::optional<QByteArray> first = readAt(file, 0, 3 * kChunk);
    if (!first)
        return done({});
    const Kind kind = kindOf(*first);
    if (!kind.known())
        return done({});
    // The times read, against the first one: in the first chunks, a little
    // before or after it (signedTicks()); in the last, on from it
    // (forwardTicks()).
    std::optional<qint64> t0;
    qint64 least = 0, most = 0;
    bool picture = false, sound = false;
    const auto timesIn = [&](const QByteArray &bytes, qint64 at, Reader &reader, bool last) {
        const auto *c = reinterpret_cast<const uchar *>(bytes.constData());
        bool any = false;
        reader.chunk(c, bytes.size(), at, [&](const Reader::Place &place, bool isPicture) {
            // A sound header split over two chunks: its first bytes aren't
            // at hand here, and its time is left out.
            uchar t[5];
            for (int k = 0; k < 5; ++k) {
                const qint64 i = place[size_t(k)] - at;
                if (place[size_t(k)] < 0 || i < 0 || i >= bytes.size())
                    return;
                t[k] = c[i];
            }
            const qint64 v = readTime(t);
            if (!t0)
                t0 = v;
            const qint64 d = last ? forwardTicks(v - *t0) : signedTicks(v - *t0);
            least = std::min(least, d);
            most = std::max(most, d);
            (isPicture ? picture : sound) = true;
            any = true;
        });
        return any;
    };
    const qint64 chunks = file.size() / kChunk;   // FFmpeg reads no short last chunk
    {
        Reader reader(kind);
        for (qint64 i = 0; i < std::min<qint64>(chunks, kLookChunks) && !(picture && sound); ++i) {
            if (stop())
                return done({});
            const std::optional<QByteArray> bytes = i < 3 ? std::optional<QByteArray>(first->mid(i * kChunk, kChunk))
                                                          : readAt(file, i * kChunk, kChunk);
            if (!bytes)
                return done({});
            timesIn(*bytes, i * kChunk, reader, false);
            if (reader.ended())
                break;
        }
    }
    if (!t0)
        return done({});
    const qint64 firstLeast = least;
    // The last chunk with a time, read by itself (FFmpeg's state there
    // unknown: a sound header split into it is left out).
    for (qint64 i = chunks - 1; i >= std::max<qint64>(0, chunks - kLookChunks); --i) {
        if (stop())
            return done({});
        const std::optional<QByteArray> bytes = readAt(file, i * kChunk, kChunk);
        if (!bytes)
            return done({});
        Reader reader(kind);
        if (timesIn(*bytes, i * kChunk, reader, true))
            break;
    }
    Fix fix;
    fix.kind = kind;
    least = std::min(least, firstLeast);
    if (most - least > kMostSpan)
        return done(fix);   // not one clock: a recording joined from two
    const qint64 earliest = *t0 + least;
    const qint64 latest = *t0 + most;
    if (earliest < kNearStart || latest >= kWrap - kNearRollover)
        fix.shift = (kStartTicks - earliest) & kMask;
    return done(fix);
}

Fix checkFile(const QString &path, const std::function<bool()> &goOn)
{
    const QFileInfo info(path);
    // Only in the cloud, a read would wait for all of it to come (the
    // window has it downloaded before it plays).
    if (!info.isFile() || cloudfiles::isCloudOnly(path))
        return {};
    const qint64 size = info.size();
    const QDateTime written = info.lastModified();
    {
        const std::lock_guard<std::mutex> lock(g_lookedMutex);
        for (const Looked &l : g_looked) {
            if (l.path == path && l.size == size && l.written == written)
                return l.fix;
        }
    }
    QFile file;
    if (!localstreams::openToRead(file, path))
        return {};
    bool stopped = false;
    const Fix fix = check(file, [&] {
        if (goOn && !goOn()) {
            stopped = true;
            return false;
        }
        return true;
    });
    if (stopped)
        return {};   // nobody waits for it: not kept, looked at again next time
    const std::lock_guard<std::mutex> lock(g_lookedMutex);
    g_looked.erase(std::remove_if(g_looked.begin(), g_looked.end(), [&](const Looked &l) { return l.path == path; }),
                   g_looked.end());
    if (g_looked.size() >= kLookedKept)
        g_looked.erase(g_looked.begin());
    g_looked.push_back({path, size, written, fix});
    return fix;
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

} // namespace tivoclock
