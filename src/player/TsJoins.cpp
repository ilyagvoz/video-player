#include "TsJoins.h"

#include "player/CloudFiles.h"
#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QUrl>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>

namespace tsjoin {

namespace {

constexpr char kProtocol[] = "vpts";
// The times wrap at 2^33 ticks of 90 kHz (26.5 hours).
constexpr qint64 kWrap = qint64(1) << 33;
constexpr qint64 kMask = kWrap - 1;
constexpr int kTsPacket = 188;
constexpr uchar kSync = 0x47;

// A difference of two times, from -2^32 to 2^32 - 1 ticks: a time that
// wrapped past 2^33 is a little after one just before it.
qint64 signedTicks(qint64 d)
{
    d &= kMask;
    return d >= kWrap / 2 ? d - kWrap : d;
}

// Where in a packet of `size` bytes its sync byte is: after the 4 bytes of
// arrival time in M2TS.
int syncOffset(int size)
{
    return size == 192 ? 4 : 0;
}

// Where the times of a 188-byte TS packet `p` (from its sync byte) are, as
// offsets in it; -1 where it has none.
struct Stamps {
    int pcr = -1;    // the clock reference (adaptation field)
    int opcr = -1;   // the original clock reference, kept from a copy
    int pts = -1;    // the start of a PES packet: its frame's time shown
    int dts = -1;    // and decoded, where they differ
};

Stamps stampsOf(const uchar *p)
{
    Stamps s;
    const int control = (p[3] >> 4) & 3;
    int payload = 4;
    if (control & 2) {
        const int length = p[4];
        if (length > kTsPacket - 5)
            return s;   // damaged: no field that long fits
        if (length >= 1) {
            const int flags = p[5];
            int at = 6;
            if ((flags & 0x10) && length >= 7) {
                s.pcr = at;
                at += 6;
            }
            if ((flags & 0x08) && at + 6 <= 5 + length)
                s.opcr = at;
        }
        payload = 5 + length;
    }
    // A PES packet's start, with its header (ISO 13818-1 2.4.3.6): the start
    // code, the stream's id, its length, then "10" and flags, of which the
    // first two say whether a PTS, or a PTS and a DTS, follow the header's
    // length. Ids with no such header: program stream map, padding, private
    // stream 2, ECM, EMM, DSM-CC, H.222.1 type E, the directory. A scrambled
    // payload (pay TV) is left as it is: what looks like a header there is
    // none.
    if (!(control & 1) || !(p[1] & 0x40) || (p[3] & 0xC0) || payload + 9 > kTsPacket)
        return s;
    const uchar *pes = p + payload;
    if (pes[0] != 0 || pes[1] != 0 || pes[2] != 1)
        return s;
    const uchar id = pes[3];
    if (id < 0xBD || id == 0xBE || id == 0xBF || (id >= 0xF0 && id <= 0xF2) || id == 0xF8 || id == 0xFF)
        return s;
    if ((pes[6] & 0xC0) != 0x80)
        return s;
    const int timeFlags = pes[7] >> 6;
    const int headerLength = pes[8];
    if (timeFlags == 2 && headerLength >= 5 && payload + 14 <= kTsPacket) {
        s.pts = payload + 9;
    } else if (timeFlags == 3 && headerLength >= 10 && payload + 19 <= kTsPacket) {
        s.pts = payload + 9;
        s.dts = payload + 14;
    }
    return s;
}

// A clock reference: 33 bits of 90 kHz, 6 reserved, 9 bits of 27 MHz
// (only the first part moves).
qint64 readPcr(const uchar *f)
{
    return qint64(f[0]) << 25 | qint64(f[1]) << 17 | qint64(f[2]) << 9 | qint64(f[3]) << 1 | f[4] >> 7;
}

void writePcr(uchar *f, qint64 v)
{
    f[0] = uchar(v >> 25);
    f[1] = uchar(v >> 17);
    f[2] = uchar(v >> 9);
    f[3] = uchar(v >> 1);
    f[4] = uchar((f[4] & 0x7F) | ((v & 1) << 7));
}

// A PTS or DTS: 4 bits that name it, then 33 bits of 90 kHz in three
// parts, each followed by a marker bit. The naming bits and the markers
// stay as they are.
qint64 readTime(const uchar *f)
{
    return qint64((f[0] >> 1) & 7) << 30 | qint64(f[1]) << 22 | qint64(f[2] >> 1) << 15 | qint64(f[3]) << 7
           | f[4] >> 1;
}

void writeTime(uchar *f, qint64 v)
{
    f[0] = uchar((f[0] & 0xF1) | ((v >> 29) & 0x0E));
    f[1] = uchar(v >> 22);
    f[2] = uchar((f[2] & 0x01) | ((v >> 14) & 0xFE));
    f[3] = uchar(v >> 7);
    f[4] = uchar((f[4] & 0x01) | ((v << 1) & 0xFE));
}

// Moves every time in the TS packet `p` on by `shift`.
void shiftPacket(uchar *p, qint64 shift)
{
    const Stamps s = stampsOf(p);
    if (s.pcr >= 0)
        writePcr(p + s.pcr, (readPcr(p + s.pcr) + shift) & kMask);
    if (s.opcr >= 0)
        writePcr(p + s.opcr, (readPcr(p + s.opcr) + shift) & kMask);
    if (s.pts >= 0)
        writeTime(p + s.pts, (readTime(p + s.pts) + shift) & kMask);
    if (s.dts >= 0)
        writeTime(p + s.dts, (readTime(p + s.dts) + shift) & kMask);
}

// Whether packets of `size` bytes line up from `at` in `b` (`n` bytes): a
// sync byte there and at the next two packets, or at as many as `b` holds
// where it ends with the file (`last`), at least one.
bool linedUp(const uchar *b, qint64 n, qint64 at, int size, bool last)
{
    const int sync = syncOffset(size);
    int seen = 0;
    for (int k = 0; k < 3; ++k) {
        const qint64 s = at + sync + qint64(k) * size;
        if (s >= n)
            return last && seen > 0;
        if (b[s] != kSync)
            return false;
        ++seen;
    }
    return true;
}

// Calls `each` with the offset of every packet that starts in the file from
// `from` up to before `to`, and with its 188 TS bytes. Reads `chunk` bytes
// (and a few packets more) at a time. Where no packet starts at `from`, or
// none where the last one ended (damage), the packets are looked for:
// three in a row. `each` says false to stop. False if a read failed or
// `goOn` said stop.
bool forEachPacket(QIODevice &file, int size, qint64 from, qint64 to, qint64 chunk,
                   const std::function<bool()> &goOn, const std::function<bool(qint64, const uchar *)> &each)
{
    const int sync = syncOffset(size);
    const qint64 end = file.size();
    to = std::min(to, end);
    QByteArray buf;
    bool found = false;   // a packet is known to start at `at`
    for (qint64 at = from; at < to;) {
        if (goOn && !goOn())
            return false;
        const qint64 want = std::min(end - at, std::min(chunk, to - at) + 3 * qint64(size));
        if (!file.seek(at))
            return false;
        buf = file.read(want);
        if (buf.size() < std::min<qint64>(want, size))
            return buf.size() == end - at;   // the file ends here (or was cut since)
        const auto *b = reinterpret_cast<const uchar *>(buf.constData());
        const qint64 n = buf.size();
        const bool last = at + n >= end;
        const qint64 limit = std::min(n, to - at);   // packets that start before `to`
        qint64 x = 0;
        while (x < limit && x + size <= n) {
            if (b[x + sync] != kSync || (!found && !linedUp(b, n, x, size, last))) {
                found = false;
                qint64 y = x + 1;
                while (y < limit && y + size <= n && !linedUp(b, n, y, size, last))
                    ++y;
                x = y;
                continue;
            }
            found = true;
            if (!each(at + x, b + x + sync))
                return true;
            x += size;
        }
        if (x == 0)
            x = 1;   // nothing whole here: on past it
        at += std::min(x, n);
        if (last && x + size > n && at < to)
            break;   // what is left is less than a packet
    }
    return true;
}

// A time a packet holds: a clock reference, or a PES packet's times.
struct Event {
    qint64 at = 0;
    int pid = 0;
    bool pcr = false;
    qint64 time = 0;   // the PCR, or the PES packet's PTS
};

// Every time in the packets from `from` to `to`, in order. False if the
// reading failed or was stopped.
bool eventsIn(QIODevice &file, int size, qint64 from, qint64 to, const std::function<bool()> &goOn,
              std::vector<Event> &events)
{
    return forEachPacket(file, size, from, to, 1024 * 1024, goOn, [&](qint64 at, const uchar *p) {
        const Stamps s = stampsOf(p);
        const int pid = (p[1] & 0x1F) << 8 | p[2];
        if (s.pcr >= 0)
            events.push_back({at, pid, true, readPcr(p + s.pcr)});
        if (s.pts >= 0)
            events.push_back({at, pid, false, readTime(p + s.pts)});
        return true;
    });
}

// A join that eventsIn's events show: from `at` on, a piece whose first
// frame is shown at `startNew`, after one whose last frame ends at
// `endOld` (each in its own piece's times).
struct Found {
    qint64 at = 0;
    qint64 endOld = 0;
    qint64 startNew = 0;
};

// The PES times of one PID, nearest first.
using Times = std::vector<qint64>;

// Where the frames of the piece that ends at events[cut] end: for each
// PID, its latest time among its last few PES packets there, and one
// frame more (the least step between them: a video frame, or a PES packet
// of sound frames). The latest of these, against `ref` (a time of that
// piece). Events from `from` on.
qint64 endBefore(const std::vector<Event> &events, size_t from, size_t cut, qint64 ref)
{
    constexpr size_t kLook = 16;
    QHash<int, Times> byPid;
    for (size_t i = cut; i-- > from;) {
        const Event &e = events[i];
        if (!e.pcr && byPid[e.pid].size() < kLook)
            byPid[e.pid].push_back(signedTicks(e.time - ref));
    }
    std::optional<qint64> end;
    for (Times &t : byPid) {
        std::sort(t.begin(), t.end());
        qint64 step = 0;
        for (size_t k = 1; k < t.size(); ++k) {
            const qint64 d = t[k] - t[k - 1];
            if (d > 0 && (step == 0 || d < step))
                step = d;
        }
        // A step of more than a second is a gap, not a frame.
        if (step > 90000)
            step = 0;
        end = std::max(end.value_or(t.back() + step), t.back() + step);
    }
    return (ref + end.value_or(0)) & kMask;
}

// Where the frames of the piece that starts at events[cut] start: the
// earliest time among each PID's first few PES packets (with B-frames the
// first to come is not the first shown), against `ref`. Events up to `to`.
qint64 startFrom(const std::vector<Event> &events, size_t cut, size_t to, qint64 ref)
{
    constexpr size_t kLook = 8;
    QHash<int, size_t> seen;
    std::optional<qint64> start;
    for (size_t i = cut; i < to; ++i) {
        const Event &e = events[i];
        if (e.pcr || seen[e.pid]++ >= kLook)
            continue;
        const qint64 t = signedTicks(e.time - ref);
        start = std::min(start.value_or(t), t);
    }
    return (ref + start.value_or(0)) & kMask;
}

// The joins among `events`, read from one stretch of the file without a
// gap, in order.
void findJoins(const std::vector<Event> &events, std::vector<Found> &found)
{
    // Each clock reference against the one before it of its PID, or, the
    // first of a PID (the piece after a join may carry its clock in
    // another), against the clock before it.
    std::vector<std::pair<size_t, size_t>> jumps;   // the last clock of a piece, the first of the next
    QHash<int, size_t> lastOfPid;
    std::optional<size_t> last;
    for (size_t i = 0; i < events.size(); ++i) {
        const Event &e = events[i];
        if (!e.pcr)
            continue;
        const auto mine = lastOfPid.constFind(e.pid);
        const std::optional<size_t> before = mine != lastOfPid.cend() ? std::optional<size_t>(*mine) : last;
        if (before) {
            const qint64 d = signedTicks(e.time - events[*before].time);
            if (d < -kBackJump || d > kForwardJump) {
                jumps.emplace_back(*last, i);
                lastOfPid.clear();
            }
        }
        lastOfPid[e.pid] = i;
        last = i;
    }

    size_t pieceStart = 0;   // the first event of the piece before the join
    for (size_t j = 0; j < jumps.size(); ++j) {
        const auto [a, b] = jumps[j];
        const size_t nextA = j + 1 < jumps.size() ? jumps[j + 1].first + 1 : events.size();
        // The packets between the last clock of the old piece and the first
        // of the new: the new piece may start before its first clock (with
        // a frame before it), so each frame's time there is put beside its
        // PID's last before (the old piece) and first after (the new). One
        // nearer the new piece's goes with it, and so does every packet
        // after it; a PID that the old piece hasn't, goes with the new.
        QHash<int, qint64> lastOld, firstNew;
        for (size_t i = pieceStart; i <= a; ++i) {
            if (!events[i].pcr)
                lastOld[events[i].pid] = events[i].time;
        }
        for (size_t i = b; i < nextA; ++i) {
            if (!events[i].pcr && !firstNew.contains(events[i].pid))
                firstNew[events[i].pid] = events[i].time;
        }
        size_t cut = b;
        for (size_t i = b; i-- > a + 1;) {
            const Event &e = events[i];
            if (e.at <= events[a].at)
                break;   // the old piece's last clock's own packet
            const auto old = lastOld.constFind(e.pid);
            const auto next = firstNew.constFind(e.pid);
            const bool isNew = old == lastOld.cend()
                               || (next != firstNew.cend()
                                   && std::abs(signedTicks(e.time - *next)) < std::abs(signedTicks(e.time - *old)));
            if (!isNew)
                break;
            cut = i;
        }
        found.push_back({events[cut].at, endBefore(events, pieceStart, cut, events[a].time),
                         startFrom(events, cut, nextA, events[b].time)});
        pieceStart = cut;
    }
}

// What a look at one place in the file found: the first clock reference
// from there.
struct Sample {
    qint64 at = 0;
    int pid = 0;
    qint64 time = 0;
};

std::optional<Sample> sampleAt(QIODevice &file, int size, qint64 from, qint64 window, qint64 chunk,
                               const std::function<bool()> &goOn, bool &stopped)
{
    std::optional<Sample> found;
    stopped = !forEachPacket(file, size, from, from + window, chunk, goOn, [&](qint64 at, const uchar *p) {
        const Stamps s = stampsOf(p);
        if (s.pcr < 0)
            return true;
        found = Sample{at, (p[1] & 0x1F) << 8 | p[2], readPcr(p + s.pcr)};
        return false;
    });
    return found;
}

// How many programmes the file's first programme table (PAT) lists, in
// `head` from the packet at `first`; 0 if it has none there.
int programsIn(const QByteArray &head, int size, qint64 first)
{
    const int sync = syncOffset(size);
    const auto *b = reinterpret_cast<const uchar *>(head.constData());
    for (qint64 at = first; at + size <= head.size(); at += size) {
        const uchar *p = b + at + sync;
        if (p[0] != kSync)
            continue;
        const int pid = (p[1] & 0x1F) << 8 | p[2];
        const int control = (p[3] >> 4) & 3;
        if (pid != 0 || !(p[1] & 0x40) || !(control & 1))
            continue;
        int payload = 4;
        if (control & 2)
            payload = 5 + p[4];
        if (payload >= kTsPacket)
            return 0;
        const int section = payload + 1 + p[payload];   // after the pointer field
        if (section + 8 > kTsPacket || p[section] != 0x00)
            return 0;
        const int length = (p[section + 1] & 0x0F) << 8 | p[section + 2];
        // The programmes, 4 bytes each, from byte 8 to the CRC (4 bytes);
        // programme 0 is the network table's, no programme.
        const int stop = std::min(kTsPacket, section + 3 + length - 4);
        int programs = 0;
        for (int e = section + 8; e + 4 <= stop; e += 4) {
            if ((p[e] << 8 | p[e + 1]) != 0)
                ++programs;
        }
        return programs;
    }
    return 0;
}

// The packet size of the file whose first bytes are `head`, and where its
// first packet starts: the earliest place where eight packets of one of
// the sizes line up.
std::pair<int, qint64> packetsOf(const QByteArray &head)
{
    const auto *b = reinterpret_cast<const uchar *>(head.constData());
    const qint64 n = head.size();
    std::pair<int, qint64> best{0, -1};
    for (const int size : {188, 192, 204}) {
        const int sync = syncOffset(size);
        const int need = int(std::min<qint64>(8, n / size));
        if (need < 2)
            continue;
        for (qint64 at = 0; at + sync + qint64(need - 1) * size < n; ++at) {
            if (best.second >= 0 && at >= best.second)
                break;
            int k = 0;
            while (k < need && b[at + sync + qint64(k) * size] == kSync)
                ++k;
            if (k == need) {
                best = {size, at};
                break;
            }
        }
    }
    return best;
}

// The joins in the stretches of the file `ranges` (in order, apart), each
// read whole, with each piece's shift.
std::optional<std::vector<Join>> joinsIn(QIODevice &file, int size,
                                         const std::vector<std::pair<qint64, qint64>> &ranges,
                                         const std::function<bool()> &goOn)
{
    std::vector<Found> found;
    for (const auto &[from, to] : ranges) {
        std::vector<Event> events;
        if (!eventsIn(file, size, from, to, goOn, events))
            return std::nullopt;
        findJoins(events, found);
    }
    std::vector<Join> joins;
    qint64 shift = 0;
    for (const Found &f : found) {
        // The new piece's first frame is shown as the last one before it
        // ends, in the time that piece is moved to.
        shift = (shift + f.endOld - f.startNew) & kMask;
        if (joins.empty() || f.at > joins.back().at)
            joins.push_back({f.at, shift});
    }
    return joins;
}

struct Stream {
    QFile file;
    Fix fix;
    qint64 pos = 0;
    QByteArray scratch;
};

// Where the packet that holds byte `at` starts, by the packets of the piece
// it is in (a piece that ended mid-packet moves the next one's).
qint64 packetStart(const Fix &fix, qint64 at)
{
    auto it = std::upper_bound(fix.joins.begin(), fix.joins.end(), at,
                               [](qint64 v, const Join &j) { return v < j.at; });
    const qint64 base = it == fix.joins.begin() ? fix.firstPacket : std::prev(it)->at;
    if (at < base)
        return at;
    return base + (at - base) / fix.packetSize * fix.packetSize;
}

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 n = qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30));
    const qint64 got = read(s->file, s->fix, s->pos, buf, n, s->scratch);
    if (got > 0)
        s->pos += got;
    return got;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    if (offset < 0)
        return MPV_ERROR_GENERIC;
    static_cast<Stream *>(cookie)->pos = offset;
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
    const QString path = QUrl::fromPercentEncoding(url.mid(prefix.size()));
    if (!localstreams::openToRead(s->file, path)) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    // As OnLoad found it, unless the file has changed since: then looked at
    // again. With no joins it is read as it is.
    s->fix = checkFile(path);
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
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

} // namespace

qint64 Fix::shiftAt(qint64 at) const
{
    auto it = std::upper_bound(joins.begin(), joins.end(), at, [](qint64 v, const Join &j) { return v < j.at; });
    return it == joins.begin() ? 0 : std::prev(it)->shift;
}

Fix check(QIODevice &file, const std::function<bool()> &goOn)
{
    const qint64 start = file.pos();
    const auto done = [&](Fix fix) {
        file.seek(start);
        return fix;
    };
    const qint64 size = file.size();
    if (file.isSequential() || size <= 0 || !file.seek(0))
        return done({});
    if (goOn && !goOn())
        return done({});
    const QByteArray head = file.read(std::min<qint64>(size, 256 * 1024));
    const auto [packet, first] = packetsOf(head);
    if (packet == 0)
        return done({});
    // A whole TV multiplex: each programme has a clock of its own.
    if (programsIn(head, packet, first) > 1)
        return done({});

    Fix fix;
    fix.packetSize = packet;
    fix.firstPacket = first;
    std::vector<std::pair<qint64, qint64>> ranges;
    const qint64 span = size - first;
    if (span <= kWholeLookBytes) {
        ranges.emplace_back(first, size);
    } else {
        // How far apart the clock comes, in the first bytes: a look reads
        // twice that at a time (8 to 64 KB), and up to four times that for
        // one (64 KB to 1 MB).
        std::vector<qint64> clocks;
        forEachPacket(file, packet, first, first + qint64(head.size()), head.size(), goOn,
                      [&](qint64 at, const uchar *p) {
                          if (stampsOf(p).pcr >= 0)
                              clocks.push_back(at);
                          return clocks.size() < 9;
                      });
        constexpr qint64 kLeastWindow = 64 * 1024;
        constexpr qint64 kMostWindow = 1024 * 1024;
        constexpr qint64 kLeastRead = 8 * 1024;
        qint64 window = kMostWindow;   // (the clock is further apart than the first bytes)
        qint64 chunk = kLeastWindow;
        if (clocks.size() >= 2) {
            std::vector<qint64> gaps;
            for (size_t i = 1; i < clocks.size(); ++i)
                gaps.push_back(clocks[i] - clocks[i - 1]);
            std::nth_element(gaps.begin(), gaps.begin() + qsizetype(gaps.size() / 2), gaps.end());
            const qint64 gap = gaps[gaps.size() / 2];
            window = std::clamp<qint64>(4 * gap, kLeastWindow, kMostWindow);
            chunk = std::clamp<qint64>(2 * gap, kLeastRead, kLeastWindow);
        }

        // The clock at kSamples places spread over the file, and at its end.
        const int count = int(std::min<qint64>(kSamples, span / (64 * 1024)));
        std::vector<Sample> samples;
        for (int i = 0; i <= count; ++i) {
            const qint64 at = i < count ? first + span * i / count : std::max(first, size - window);
            bool stopped = false;
            const std::optional<Sample> s = sampleAt(file, packet, at, window, chunk, goOn, stopped);
            if (stopped)
                return done({});
            if (s && (samples.empty() || s->at > samples.back().at))
                samples.push_back(*s);
        }
        // The bytes a tick of the clock takes, as most of the stretches
        // between them say.
        std::vector<double> rates;
        for (size_t i = 1; i < samples.size(); ++i) {
            const qint64 d = signedTicks(samples[i].time - samples[i - 1].time);
            if (samples[i].pid == samples[i - 1].pid && d > 0)
                rates.push_back(double(samples[i].at - samples[i - 1].at) / double(d));
        }
        double bytesPerTick = 0;
        if (!rates.empty()) {
            std::nth_element(rates.begin(), rates.begin() + qsizetype(rates.size() / 2), rates.end());
            bytesPerTick = rates[rates.size() / 2];
        }
        // A stretch whose clock goes back, or on by much more than its bytes
        // take, or that changes the PID of its clock, holds a join (or the
        // bit rate fell there): read whole, from a little before it to a
        // little after, for the frames on each side of a join.
        constexpr qint64 kAround = 1024 * 1024;
        constexpr size_t kMostStretches = 64;
        size_t stretches = 0;
        for (size_t i = 1; i < samples.size(); ++i) {
            const Sample &a = samples[i - 1];
            const Sample &b = samples[i];
            const qint64 d = signedTicks(b.time - a.time);
            const double expected = bytesPerTick > 0 ? double(b.at - a.at) / bytesPerTick : 0;
            if (a.pid == b.pid && d >= -kBackJump && double(d) <= double(kForwardJump) + 2 * expected)
                continue;
            // More such stretches than a joined file has: an odd file, left
            // as it is rather than read through.
            if (++stretches > kMostStretches)
                return done({});
            const qint64 from = std::max(first, a.at - kAround);
            const qint64 to = std::min(size, b.at + kAround);
            if (!ranges.empty() && from <= ranges.back().second)
                ranges.back().second = std::max(ranges.back().second, to);
            else
                ranges.emplace_back(from, to);
        }
    }
    const std::optional<std::vector<Join>> joins = joinsIn(file, packet, ranges, goOn);
    if (!joins)
        return done({});
    fix.joins = *joins;
    return done(fix);
}

bool isTsFileName(const QString &path)
{
    static const QStringList kSuffixes = {QStringLiteral("ts"),  QStringLiteral("m2ts"), QStringLiteral("mts"),
                                          QStringLiteral("m2t"), QStringLiteral("tts"),  QStringLiteral("trp"),
                                          QStringLiteral("tp"),  QStringLiteral("tod")};
    return kSuffixes.contains(QFileInfo(path).suffix().toLower());
}

Fix checkFile(const QString &path)
{
    const QFileInfo info(path);
    // Only in the cloud, a read would wait for all of it to come (the
    // window has it downloaded before it plays).
    if (!info.isFile() || cloudfiles::isCloudOnly(path))
        return {};
    const qint64 size = info.size();
    const QDateTime written = info.lastModified();
    const qint64 age = written.msecsTo(QDateTime::currentDateTimeUtc());
    if (age >= 0 && age < kStillWritingMs)
        return {};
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
    QElapsedTimer looking;
    looking.start();
    const Fix fix = check(file, [&] { return looking.elapsed() < kMostLookMs; });
    if (looking.elapsed() >= kMostLookMs)
        return fix;   // given up (a slow drive): not kept, looked at again next time
    const std::lock_guard<std::mutex> lock(g_lookedMutex);
    g_looked.erase(std::remove_if(g_looked.begin(), g_looked.end(), [&](const Looked &l) { return l.path == path; }),
                   g_looked.end());
    if (g_looked.size() >= kLookedKept)
        g_looked.erase(g_looked.begin());
    g_looked.push_back({path, size, written, fix});
    return fix;
}

void apply(const Fix &fix, qint64 at, char *bytes, qint64 n)
{
    if (!fix.needed() || n <= 0)
        return;
    const int size = fix.packetSize;
    const int sync = syncOffset(size);
    auto *b = reinterpret_cast<uchar *>(bytes);
    qint64 x = 0;
    while (x + size <= n) {
        if (b[x + sync] != kSync) {
            // Not a packet here (damage, or a piece cut mid-packet): the next
            // place packets line up.
            qint64 y = x + 1;
            while (y + size <= n && !linedUp(b, n, y, size, true))
                ++y;
            x = y;
            continue;
        }
        if (const qint64 shift = fix.shiftAt(at + x))
            shiftPacket(b + x + sync, shift);
        x += size;
    }
}

qint64 read(QIODevice &file, const Fix &fix, qint64 at, char *buf, qint64 n, QByteArray &scratch)
{
    if (at < 0 || n < 0)
        return -1;
    if (!fix.needed() || at + n <= fix.joins.front().at) {
        // Before the first join: as it is.
        if (file.pos() != at && !file.seek(at))
            return -1;
        return file.read(buf, n);
    }
    const int size = fix.packetSize;
    const qint64 start = packetStart(fix, at);
    const qint64 want = (at + n - start + size - 1) / size * size + size;
    scratch.resize(want);
    if (!file.seek(start))
        return -1;
    qint64 got = 0;
    while (got < want) {
        const qint64 r = file.read(scratch.data() + got, want - got);
        if (r < 0)
            return -1;
        if (r == 0)
            break;
        got += r;
    }
    apply(fix, start, scratch.data(), got);
    const qint64 avail = std::min(n, got - (at - start));
    if (avail <= 0)
        return 0;
    std::memcpy(buf, scratch.constData() + (at - start), size_t(avail));
    return avail;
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

} // namespace tsjoin
