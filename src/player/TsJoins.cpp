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
#include <QMap>
#include <QUrl>

#include <algorithm>
#include <atomic>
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
    int streamId = -1;   // the PES packet's stream id, where it has a time (0xE0-0xEF: video)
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
    s.streamId = id;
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

// Two clocks of a piece next to each other, where it ends or starts: the
// last and the one before it, or the first and the one after it. One of
// them may be damaged, taken for one of the piece as it jumped on a
// little.
struct Near {
    qint64 clock = 0;
    qint64 other = 0;
};

// Whether the frame time `t` is one of the piece whose clock reads `clock`
// near it: within kNearClock of it. A damaged one, far off, isn't.
bool nearClock(qint64 t, qint64 clock)
{
    return std::abs(signedTicks(t - clock)) <= kNearClock;
}

bool nearClock(qint64 t, const Near &near)
{
    return nearClock(t, near.clock) || nearClock(t, near.other);
}

// Where the frames of the piece that ends at events[cut] end: for each
// PID, its latest time among its last few PES packets there, and one
// frame more (the least step between them: a video frame, or a PES packet
// of sound frames). The latest of these, against the piece's last clock.
// Events from `from` on; only times near its last clocks. None if the
// piece has none there.
std::optional<qint64> endBefore(const std::vector<Event> &events, size_t from, size_t cut, const Near &near)
{
    constexpr size_t kLook = 16;
    const qint64 ref = near.clock;
    QHash<int, Times> byPid;
    for (size_t i = cut; i-- > from;) {
        const Event &e = events[i];
        if (!e.pcr && nearClock(e.time, near) && byPid[e.pid].size() < kLook)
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
    if (!end)
        return std::nullopt;
    return (ref + *end) & kMask;
}

// Where the frames of the piece that starts at events[cut] start: the
// earliest time among each PID's first few PES packets (with B-frames the
// first to come is not the first shown), against the piece's first clock.
// Events up to `to`; only times near its first clocks. None if the piece
// has none there.
std::optional<qint64> startFrom(const std::vector<Event> &events, size_t cut, size_t to, const Near &near)
{
    constexpr size_t kLook = 8;
    const qint64 ref = near.clock;
    QHash<int, size_t> seen;
    std::optional<qint64> start;
    for (size_t i = cut; i < to; ++i) {
        const Event &e = events[i];
        if (e.pcr || !nearClock(e.time, near) || seen[e.pid]++ >= kLook)
            continue;
        const qint64 t = signedTicks(e.time - ref);
        start = std::min(start.value_or(t), t);
    }
    if (!start)
        return std::nullopt;
    return (ref + *start) & kMask;
}

// The clocks of one piece as they come: each PID's last two, and the last
// two of all.
struct Clocks {
    // Two, so that a damaged clock that jumped on a little (within
    // kForwardJump), taken for one of the piece, hides nothing: the clocks
    // after it go on from the one before it. (A clock that starts again a
    // little behind, by under kBackJump and a clock's step, is then no
    // join; FFmpeg plays across that much as it is.)
    static constexpr size_t kKept = 2;
    QHash<int, std::vector<qint64>> ofPid;
    std::vector<qint64> all;

    // Whether the clock `e` goes on from one of these: of its PID, or, the
    // first of its PID (the piece after a join may carry its clock in
    // another), of all. The first of all does.
    bool goOn(const Event &e) const
    {
        const auto mine = ofPid.constFind(e.pid);
        const std::vector<qint64> &before = mine != ofPid.cend() ? *mine : all;
        if (before.empty())
            return true;
        return std::any_of(before.begin(), before.end(), [&](qint64 t) {
            const qint64 d = signedTicks(e.time - t);
            return d >= -kBackJump && d <= kForwardJump;
        });
    }
    void add(const Event &e)
    {
        for (std::vector<qint64> *kept : {&ofPid[e.pid], &all}) {
            if (kept->size() == kKept)
                kept->erase(kept->begin());
            kept->push_back(e.time);
        }
    }
};

// The joins among `events`, read from one stretch of the file without a
// gap, in order.
void findJoins(const std::vector<Event> &events, std::vector<Found> &found)
{
    std::vector<size_t> clocks;
    for (size_t i = 0; i < events.size(); ++i) {
        if (events[i].pcr)
            clocks.push_back(i);
    }
    // A clock that doesn't go on from the ones before it starts a new piece
    // if the clock keeps to it: the next kConfirmClocks clocks go on from
    // it, the first of them from it alone. Else it is a damaged one (a byte
    // changed by a reception error or a bad sector, a packet cut short),
    // passed over: the clock after it goes on from the old ones, or from
    // neither (another damaged one, passed over too). (After the first,
    // the new piece's clocks may reach the old ones' times, and go on from
    // both.)
    struct Jump {
        size_t before = 0;   // the clock before the piece's last
        size_t last = 0;     // the piece's last clock
        size_t first = 0;    // the next piece's first
        size_t second = 0;   // and the one after it
    };
    std::vector<Jump> jumps;
    Clocks piece;
    std::optional<size_t> last;   // the piece's last clock
    size_t before = 0;            // the one before it
    for (size_t k = 0; k < clocks.size(); ++k) {
        const Event &e = events[clocks[k]];
        if (piece.goOn(e)) {
            piece.add(e);
            before = last.value_or(clocks[k]);
            last = clocks[k];
            continue;
        }
        Clocks next;
        next.add(e);
        int keptTo = 0;
        size_t second = clocks[k];
        for (size_t m = k + 1; m < clocks.size() && keptTo < kConfirmClocks && m <= k + 2 * kConfirmClocks; ++m) {
            const Event &f = events[clocks[m]];
            const bool old = piece.goOn(f);
            const bool fresh = next.goOn(f);
            if (!old && !fresh)
                continue;   // damaged
            if (!fresh || (old && keptTo == 0))
                break;      // the old clock goes on
            if (keptTo == 0)
                second = clocks[m];
            next.add(f);
            ++keptTo;
        }
        if (keptTo < kConfirmClocks)
            continue;
        jumps.push_back({before, *last, clocks[k], second});
        piece = Clocks();
        piece.add(e);
        before = clocks[k];
        last = clocks[k];
    }

    size_t pieceStart = 0;   // the first event of the piece before the join
    for (size_t j = 0; j < jumps.size(); ++j) {
        const size_t a = jumps[j].last;
        const size_t b = jumps[j].first;
        const Near oldEnd{events[a].time, events[jumps[j].before].time};
        const Near newStart{events[b].time, events[jumps[j].second].time};
        const size_t nextA = j + 1 < jumps.size() ? jumps[j + 1].last + 1 : events.size();
        // The packets between the clock before the old piece's last (which
        // may be a damaged clock of the new piece, taken for one of the old
        // as it jumped on a little) and the first clock of the new: the new
        // piece may start before its first clock (with a frame before it),
        // so each frame's time there is put beside its PID's last before
        // (the old piece) and first after (the new). One nearer the new
        // piece's goes with it, and so does every packet after it; a PID
        // that the old piece hasn't, goes with the new. (The other clocks
        // there are damaged ones, passed over, and so are times far from
        // both pieces' clocks.)
        const size_t before = jumps[j].before;
        QHash<int, qint64> lastOld, firstNew;
        for (size_t i = pieceStart; i <= before; ++i) {
            if (!events[i].pcr && nearClock(events[i].time, oldEnd))
                lastOld[events[i].pid] = events[i].time;
        }
        for (size_t i = b; i < nextA; ++i) {
            if (!events[i].pcr && nearClock(events[i].time, newStart) && !firstNew.contains(events[i].pid))
                firstNew[events[i].pid] = events[i].time;
        }
        size_t cut = b;
        for (size_t i = b; i-- > before + 1;) {
            const Event &e = events[i];
            if (e.at <= events[before].at)
                break;   // that clock's own packet
            if (e.pcr || (!nearClock(e.time, oldEnd) && !nearClock(e.time, newStart)))
                continue;   // a damaged time says nothing
            const auto old = lastOld.constFind(e.pid);
            const auto next = firstNew.constFind(e.pid);
            const bool isNew = old == lastOld.cend()
                               || (next != firstNew.cend()
                                   && std::abs(signedTicks(e.time - *next)) < std::abs(signedTicks(e.time - *old)));
            if (!isNew)
                break;
            cut = i;
        }
        // Each piece moves by its frames' times. Where a side has none
        // (only clocks, or damage), nothing says by how much: no join, and
        // the next join's old piece reaches back over it.
        const std::optional<qint64> endOld = endBefore(events, pieceStart, cut, oldEnd);
        const std::optional<qint64> startNew = startFrom(events, cut, nextA, newStart);
        if (!endOld || !startNew)
            continue;
        found.push_back({events[cut].at, *endOld, *startNew});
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

// Where the table section that starts in the TS packet `p` (a packet of a
// table's PID) begins, after its pointer field: -1 if none starts there,
// or the packet is scrambled or damaged.
int sectionStart(const uchar *p)
{
    const int control = (p[3] >> 4) & 3;
    if (!(p[1] & 0x40) || !(control & 1) || (p[3] & 0xC0))
        return -1;
    int payload = 4;
    if (control & 2)
        payload = 5 + p[4];
    if (payload >= kTsPacket)
        return -1;
    const int section = payload + 1 + p[payload];
    return section + 3 <= kTsPacket ? section : -1;
}

// The PID of the first HEVC video stream (stream type 0x24) of the first
// programme of the file whose first bytes are `head` (packets of `size`
// from `first`): its programme table (PAT) names the programme's map
// (PMT), whose list of streams names it. -1 if the map that comes first
// lists none, or no table is there. (A table longer than one packet, as no
// TV programme's is, is read as far as its first packet goes.)
int hevcPidIn(const QByteArray &head, int size, qint64 first)
{
    const int sync = syncOffset(size);
    const auto *b = reinterpret_cast<const uchar *>(head.constData());
    const auto pidOf = [](const uchar *p) { return (p[1] & 0x1F) << 8 | p[2]; };
    int mapPid = -1;
    for (qint64 at = first; mapPid < 0 && at + size <= head.size(); at += size) {
        const uchar *p = b + at + sync;
        if (p[0] != kSync || pidOf(p) != 0)
            continue;
        const int s = sectionStart(p);
        if (s < 0 || s + 8 > kTsPacket || p[s] != 0x00)
            continue;
        const int length = (p[s + 1] & 0x0F) << 8 | p[s + 2];
        const int stop = std::min(kTsPacket, s + 3 + length - 4);
        // The programmes, 4 bytes each (programme 0 is the network's).
        for (int e = s + 8; e + 4 <= stop; e += 4) {
            if ((p[e] << 8 | p[e + 1]) != 0) {
                mapPid = (p[e + 2] & 0x1F) << 8 | p[e + 3];
                break;
            }
        }
    }
    if (mapPid < 0)
        return -1;
    for (qint64 at = first; at + size <= head.size(); at += size) {
        const uchar *p = b + at + sync;
        if (p[0] != kSync || pidOf(p) != mapPid)
            continue;
        const int s = sectionStart(p);
        if (s < 0 || s + 12 > kTsPacket || p[s] != 0x02)
            continue;
        const int length = (p[s + 1] & 0x0F) << 8 | p[s + 2];
        const int stop = std::min(kTsPacket, s + 3 + length - 4);
        // After the programme's own descriptors, each stream: its type,
        // its PID and its descriptors.
        const int info = (p[s + 10] & 0x0F) << 8 | p[s + 11];
        for (int e = s + 12 + info; e + 5 <= stop;) {
            if (p[e] == 0x24)
                return (p[e + 1] & 0x1F) << 8 | p[e + 2];
            e += 5 + ((p[e + 3] & 0x0F) << 8 | p[e + 4]);
        }
        return -1;
    }
    return -1;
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

// The check at the end of a table's section (ISO 13818-1 annex A): 0 over a
// section with its check.
quint32 sectionCheck(const uchar *b, int n)
{
    quint32 crc = 0xFFFFFFFF;
    for (int i = 0; i < n; ++i) {
        crc ^= quint32(b[i]) << 24;
        for (int k = 0; k < 8; ++k)
            crc = crc & 0x80000000 ? crc << 1 ^ 0x04C11DB7 : crc << 1;
    }
    return crc;
}

// The sections of one PID's tables, put together from its packets (a long
// one takes several, and one packet can hold several short ones).
class Sections
{
public:
    /// Takes the PID's next packet; `each` gets every section that it
    /// completes, if its check is right.
    void add(const uchar *p, const std::function<void(const uchar *, int)> &each)
    {
        const int control = (p[3] >> 4) & 3;
        int at = control & 2 ? 5 + p[4] : 4;
        if (!(control & 1) || (p[3] & 0xC0) || at >= kTsPacket)
            return;
        if (p[1] & 0x40) {
            // A section starts here, after the rest of the one before it.
            const int start = at + 1 + p[at];
            if (start > kTsPacket) {
                m_held.clear();
                return;
            }
            if (!m_held.isEmpty())
                take(p + at + 1, start - at - 1, each);
            m_held.clear();
            at = start;
        } else if (m_held.isEmpty()) {
            return;   // the rest of one whose start wasn't seen
        }
        take(p + at, kTsPacket - at, each);
    }

private:
    void take(const uchar *b, int n, const std::function<void(const uchar *, int)> &each)
    {
        m_held.append(reinterpret_cast<const char *>(b), n);
        while (m_held.size() >= 3 && uchar(m_held[0]) != 0xFF) {
            const auto *s = reinterpret_cast<const uchar *>(m_held.constData());
            const int size = 3 + ((s[1] & 0x0F) << 8 | s[2]);
            if (m_held.size() < size)
                return;
            if (size >= 12 && sectionCheck(s, size) == 0)
                each(s, size);
            m_held.remove(0, size);
        }
        if (!m_held.isEmpty() && uchar(m_held[0]) == 0xFF)
            m_held.clear();   // stuffing, to the packet's end
    }

    QByteArray m_held;
};

// A programme of the file, by its tables.
struct Programme {
    int map = 0;               // the PID of its map (PMT)
    QByteArray versions;       // of its map, that were read
    std::vector<int> clocks;   // the PIDs of its clock by those (0x1FFF: none)
    std::vector<int> pids;     // of its streams, in the map's order
    int hevcPid = -1;
};

// What the frames of a PID are.
struct Frames {
    bool picture = false;
    bool sound = false;    // sound for sure; neither: AC-3 and its like, subtitles or teletext
    qint64 first = -1;     // the time of the first one seen; -1: scrambled
};

// How many programmes the file has, and which one of several to read, the
// others left out, in `fix` (Fix::programme): nothing in it where the file
// plays right as it is, or has no programme that can be played. 0 if its
// tables name none; -1 if the look was stopped.
int chooseProgramme(QIODevice &file, const std::function<bool()> &goOn, Fix &fix)
{
    QHash<int, Sections> tables;
    QMap<int, Programme> programmes;   // by their numbers
    QHash<int, Frames> frames;
    const auto pidAt = [](const uchar *b) { return (b[0] & 0x1F) << 8 | b[1]; };
    const auto isMap = [&](int pid) {
        return std::any_of(programmes.cbegin(), programmes.cend(), [&](const Programme &p) { return p.map == pid; });
    };
    const auto readTable = [&](const uchar *s, int size) {
        if (!(s[5] & 1))
            return;   // the next table, not yet in use
        const int number = s[3] << 8 | s[4];
        if (s[0] == 0x00) {
            for (int e = 8; e + 4 <= size - 4; e += 4) {
                if (const int listed = s[e] << 8 | s[e + 1]; listed != 0 && !programmes.contains(listed))
                    programmes[listed].map = pidAt(s + e + 2);
            }
        } else if (s[0] == 0x02 && programmes.contains(number)) {
            // (Its streams can change as the look goes on: another version.)
            Programme &p = programmes[number];
            if (p.versions.contains(s[5]))
                return;
            p.versions.append(char(s[5]));
            p.clocks.push_back(pidAt(s + 8));
            for (int e = 12 + ((s[10] & 0x0F) << 8 | s[11]); e + 5 <= size - 4;
                 e += 5 + ((s[e + 3] & 0x0F) << 8 | s[e + 4])) {
                p.pids.push_back(pidAt(s + e + 1));
                if (s[e] == 0x24 && p.hevcPid < 0)
                    p.hevcPid = p.pids.back();
            }
        }
    };
    // Whether a programme has shown a frame of its pictures: all there is to
    // know of it. (A radio channel never does: kProgrammeLookTicks.)
    const auto known = [&](const Programme &p) {
        return !p.versions.isEmpty() && std::any_of(p.pids.begin(), p.pids.end(), [&](int pid) {
                   return frames.value(pid).picture;
               });
    };
    bool enough = false;
    int late = 0;   // frames that came kProgrammeLookTicks after their PID's first: two, as a time can be damaged
    if (!forEachPacket(file, fix.packetSize, fix.firstPacket, fix.firstPacket + kProgrammeLookBytes, 512 * 1024, goOn,
                       [&](qint64, const uchar *p) {
                           const int pid = pidAt(p + 1);
                           if (pid == 0 || isMap(pid)) {
                               tables[pid].add(p, readTable);
                               return programmes.size() != 1;   // one alone: nothing to choose
                           }
                           if (!(p[1] & 0x40))
                               return true;
                           if (p[3] & 0xC0) {
                               if (!frames.contains(pid))
                                   frames.insert(pid, {});
                               return true;
                           }
                           const Stamps s = stampsOf(p);
                           if (s.pts < 0)
                               return true;
                           const qint64 time = readTime(p + s.pts);
                           Frames &f = frames[pid];
                           if (f.first < 0) {
                               f.first = time;
                               f.picture = (s.streamId >= 0xE0 && s.streamId <= 0xEF) || s.streamId == 0xFD;
                               f.sound = s.streamId >= 0xC0 && s.streamId <= 0xDF;
                               enough = programmes.size() > 1
                                        && std::all_of(programmes.cbegin(), programmes.cend(), known);
                           } else if (const qint64 d = signedTicks(time - f.first);
                                      (f.picture || f.sound) && d >= kProgrammeLookTicks && d < kForwardJump) {
                               enough = ++late > 1;
                           }
                           return !enough;
                       }))
        return -1;
    const int count = int(programmes.size());
    if (count < 2)
        return count;

    // The first with pictures, or else with sound, or with what may be sound.
    const auto firstWith = [&](const std::function<bool(const Frames &)> &is) {
        return std::find_if(programmes.cbegin(), programmes.cend(), [&](const Programme &p) {
            return !p.versions.isEmpty() && std::any_of(p.pids.begin(), p.pids.end(), [&](int pid) {
                       const Frames f = frames.value(pid);
                       return f.first >= 0 && is(f);
                   });
        });
    };
    auto chosen = firstWith([](const Frames &f) { return f.picture; });
    if (chosen == programmes.cend())
        chosen = firstWith([](const Frames &f) { return f.sound; });
    if (chosen == programmes.cend())
        chosen = firstWith([](const Frames &) { return true; });
    if (chosen == programmes.cend())
        return count;

    const auto startOf = [&](const Programme &p) {
        std::optional<qint64> start;
        for (const int pid : p.pids) {
            const qint64 t = frames.value(pid).first;
            if (t >= 0 && (!start || signedTicks(t - *start) < 0))
                start = t;
        }
        return start;
    };
    const qint64 start = *startOf(*chosen);
    bool harm = false;
    for (auto p = programmes.cbegin(); p != programmes.cend(); ++p) {
        if (p == chosen)
            continue;
        if (p->map == chosen->map)
            return count;   // one map's packets for both: they can't be told apart
        const std::optional<qint64> other = startOf(*p);
        harm = harm || (p.key() < chosen.key() && !p->versions.isEmpty() && !p->pids.empty())
               || (other && std::abs(signedTicks(*other - start)) > kOwnClock);
    }
    if (!harm)
        return count;

    const auto isChosens = [&](int pid) {
        const auto among = [pid](const std::vector<int> &pids) {
            return std::find(pids.begin(), pids.end(), pid) != pids.end();
        };
        return pid == 0 || pid == chosen->map || among(chosen->clocks) || among(chosen->pids);
    };
    std::vector<int> others;
    for (const Programme &p : std::as_const(programmes)) {
        others.push_back(p.map);
        others.insert(others.end(), p.clocks.begin(), p.clocks.end());
        others.insert(others.end(), p.pids.begin(), p.pids.end());
    }
    // And frames that no map names (one that wasn't seen): FFmpeg would take
    // them for streams of the file. (On the chosen one's clock they do no
    // harm, and may be its own, named by a later map; they can begin as late
    // as the look ends.)
    for (auto f = frames.cbegin(); f != frames.cend(); ++f) {
        if (f->first >= 0 && std::abs(signedTicks(f->first - start)) > kOwnClock + kProgrammeLookTicks)
            others.push_back(f.key());
    }
    others.erase(std::remove_if(others.begin(), others.end(), isChosens), others.end());
    std::sort(others.begin(), others.end());
    others.erase(std::unique(others.begin(), others.end()), others.end());
    fix.programme = chosen.key();
    fix.programmeMap = chosen->map;
    fix.othersPids = std::move(others);
    fix.hevcPid = chosen->hevcPid;
    return count;
}

// Makes the TS packet `p` one that every reader passes over.
void makeNull(uchar *p)
{
    p[1] = 0x1F;
    p[2] = 0xFF;
    p[3] = 0x10;
}

// Leaves the programmes that `fix` leaves out, out of the packet `p`: the
// table of programmes (PAT) names the one alone.
void keepProgramme(uchar *p, const Fix &fix)
{
    const int pid = (p[1] & 0x1F) << 8 | p[2];
    if (std::binary_search(fix.othersPids.begin(), fix.othersPids.end(), pid)) {
        makeNull(p);
        return;
    }
    if (pid != 0)
        return;
    const int control = (p[3] >> 4) & 3;
    const int payload = control & 2 ? 5 + p[4] : 4;
    constexpr int kTable = 16;   // one programme: 8 bytes, 4 for it, and the check
    const int section = sectionStart(p);
    // The rest of a table that takes several packets, or one with no room.
    if (section < 0 || p[section] != 0x00 || section + 8 > kTsPacket || payload + 1 + kTable > kTsPacket) {
        makeNull(p);
        return;
    }
    const uchar table[kTable - 4] = {0x00, 0xB0, kTable - 3, p[section + 3], p[section + 4], p[section + 5], 0, 0,
                                     uchar(fix.programme >> 8), uchar(fix.programme),
                                     uchar(0xE0 | fix.programmeMap >> 8), uchar(fix.programmeMap)};
    const quint32 check = sectionCheck(table, sizeof table);
    std::memset(p + payload, 0xFF, size_t(kTsPacket - payload));
    p[payload] = 0;
    std::memcpy(p + payload + 1, table, sizeof table);
    for (int i = 0; i < 4; ++i)
        p[payload + 1 + int(sizeof table) + i] = uchar(check >> (24 - 8 * i));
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

// kMostLookMs, or a test's (setMostLookMsForTest()).
std::atomic<qint64> g_mostLookMs{kMostLookMs};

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
    Fix fix;
    fix.packetSize = packet;
    fix.firstPacket = first;
    // A whole TV multiplex: each programme has a clock of its own. (Its
    // table of them may come after the first bytes: it is sent every 0.1 s
    // or so, 700 KB apart in the widest.)
    if (const int listed = programsIn(head, packet, first); listed != 1) {
        const int programmes = chooseProgramme(file, goOn, fix);
        if (listed > 1 || programmes > 1 || programmes < 0)
            return done(fix.needed() ? fix : Fix());
    }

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
                                          QStringLiteral("tp"),  QStringLiteral("tod"),
                                          // HDV camcorders' captures, as mpv names them
                                          QStringLiteral("hdv")};
    return kSuffixes.contains(QFileInfo(path).suffix().toLower());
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
    bool stopped = false;
    const Fix fix = check(file, [&] {
        if (goOn && !goOn()) {
            stopped = true;
            return false;
        }
        // Given up (a slow drive): no fix, kept as an answer, so that the
        // next open doesn't wait again.
        return looking.elapsed() < g_mostLookMs.load();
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

std::optional<double> lengthOfFile(const QString &path, qint64 *start, const std::function<bool()> &goOn)
{
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return std::nullopt;
    const QByteArray head = file.read(64 * 1024);
    const auto [size, first] = packetsOf(head);
    if (size == 0 || first < 0)
        return std::nullopt;
    qint64 from = start && *start >= 0 ? *start : -1;
    if (from < 0) {
        // The first time of each stream (its PID): the earliest of them.
        std::vector<int> pids;
        const bool read = forEachPacket(file, size, first, first + kLengthLookBytes, 256 * 1024, goOn,
                                        [&](qint64, const uchar *p) {
                                            const Stamps st = stampsOf(p);
                                            const int pid = (p[1] & 0x1F) << 8 | p[2];
                                            if (st.pts < 0 || std::find(pids.begin(), pids.end(), pid) != pids.end())
                                                return true;
                                            pids.push_back(pid);
                                            const qint64 t = readTime(p + st.pts);
                                            if (from < 0 || signedTicks(t - from) < 0)
                                                from = t;
                                            return true;
                                        });
        if (!read || from < 0)
            return std::nullopt;
        if (start)
            *start = from;
    }
    // The latest time near the end, of each stream, from the start
    // (B-frames come shown out of order, and a stream's last frame may come
    // before another's), and in video the one before it: its last picture
    // lasts as long as the step between them, as FFmpeg counts a stream's
    // end. (A PES packet of sound holds a number of frames: the step
    // between two is no frame's length.)
    struct Last {
        int pid;
        bool video = false;
        qint64 last = -1, before = -1;
    };
    std::vector<Last> lasts;
    const qint64 end = file.size();
    const bool read = forEachPacket(file, size, std::max(first, end - kLengthLookBytes), end, 256 * 1024, goOn,
                                    [&](qint64, const uchar *p) {
                                        const Stamps st = stampsOf(p);
                                        if (st.pts < 0)
                                            return true;
                                        const int pid = (p[1] & 0x1F) << 8 | p[2];
                                        auto it = std::find_if(lasts.begin(), lasts.end(),
                                                               [pid](const Last &l) { return l.pid == pid; });
                                        if (it == lasts.end())
                                            it = lasts.insert(lasts.end(), Last{pid});
                                        it->video = st.streamId >= 0xE0 && st.streamId <= 0xEF;
                                        const qint64 t = signedTicks(readTime(p + st.pts) - from);
                                        if (t > it->last) {
                                            it->before = it->last;
                                            it->last = t;
                                        } else if (t < it->last && t > it->before) {
                                            it->before = t;
                                        }
                                        return true;
                                    });
    qint64 latest = -1;
    for (const Last &l : lasts) {
        // A step of up to a second (a damaged time, far off, adds nothing).
        const qint64 step = l.video && l.before >= 0 && l.last - l.before <= 90000 ? l.last - l.before : 0;
        latest = std::max(latest, l.last + step);
    }
    if (!read || latest < 0)
        return std::nullopt;
    return double(latest) / 90000.0;
}

std::optional<double> keyframeGap(QIODevice &file, const std::function<bool()> &goOn, int pid)
{
    const qint64 start = file.pos();
    const auto done = [&](std::optional<double> gap) {
        file.seek(start);
        return gap;
    };
    const qint64 size = file.size();
    if (file.isSequential() || size <= 0 || !file.seek(0))
        return done(std::nullopt);
    if (goOn && !goOn())
        return done(std::nullopt);
    const QByteArray head = file.read(std::min<qint64>(size, 256 * 1024));
    const auto [packet, first] = packetsOf(head);
    if (packet == 0 || first < 0)
        return done(std::nullopt);
    if (pid < 0)
        pid = hevcPidIn(head, packet, first);
    if (pid < 0)
        return done(std::nullopt);

    // The time of each random-access picture, in the order they come. A
    // picture is known by its first slice (a NAL unit of type 0-31; before
    // it come the access unit delimiter, the parameter sets and SEI), which
    // may lie in a later TS packet than its PES header, and a start code
    // (00 00 01) across two packets.
    std::vector<qint64> keys;
    qint64 time = -1;        // the PTS of the picture being read; -1: none
    bool open = false;       // its first slice is still to come
    quint32 recent = ~0u;    // its last bytes read, for start codes
    bool nalHeader = false;  // the next byte is a NAL unit's header
    forEachPacket(file, packet, first, first + kKeyframeLookBytes, 1024 * 1024, goOn,
                  [&](qint64, const uchar *p) {
                      const int control = (p[3] >> 4) & 3;
                      if (((p[1] & 0x1F) << 8 | p[2]) != pid || (p[3] & 0xC0) || !(control & 1))
                          return true;
                      int at = control & 2 ? 5 + p[4] : 4;
                      if (p[1] & 0x40) {
                          // A PES packet starts: a picture, after its header.
                          open = false;
                          if (at + 9 > kTsPacket || p[at] != 0 || p[at + 1] != 0 || p[at + 2] != 1
                              || (p[at + 6] & 0xC0) != 0x80)
                              return true;
                          const Stamps s = stampsOf(p);
                          time = s.pts >= 0 ? readTime(p + s.pts) : -1;
                          at += 9 + p[at + 8];
                          open = true;
                          recent = ~0u;
                          nalHeader = false;
                      }
                      for (; open && at < kTsPacket; ++at) {
                          const uchar c = p[at];
                          if (nalHeader) {
                              nalHeader = false;
                              const int type = (c >> 1) & 0x3F;
                              if (type < 32) {
                                  open = false;
                                  // 16-23: BLA, IDR, CRA, and the reserved IRAP types.
                                  if (type >= 16 && type <= 23 && time >= 0) {
                                      keys.push_back(time);
                                      return keys.size() < size_t(kKeyframesLooked);
                                  }
                              }
                          }
                          recent = recent << 8 | c;
                          if ((recent & 0xFFFFFF) == 0x000001)
                              nalHeader = true;
                      }
                      return true;
                  });
    qint64 longest = 0;
    for (size_t i = 1; i < keys.size(); ++i) {
        const qint64 d = signedTicks(keys[i] - keys[i - 1]);
        if (d > 0 && d <= kForwardJump)
            longest = std::max(longest, d);
    }
    if (longest <= 0)
        return done(std::nullopt);
    return done(double(longest) / 90000.0);
}

std::optional<double> keyframeGapOfFile(const QString &path, const std::function<bool()> &goOn)
{
    if (cloudfiles::isCloudOnly(path))
        return std::nullopt;
    QFile file;
    if (!localstreams::openToRead(file, path))
        return std::nullopt;
    // (Of several programmes, the one that plays, as OnLoad found it.)
    return keyframeGap(file, goOn, checkFile(path, goOn).hevcPid);
}

void setMostLookMsForTest(qint64 ms)
{
    g_mostLookMs = ms;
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
        if (fix.programme > 0)
            keepProgramme(b + x + sync, fix);
        else if (const qint64 shift = fix.shiftAt(at + x))
            shiftPacket(b + x + sync, shift);
        x += size;
    }
}

qint64 read(QIODevice &file, const Fix &fix, qint64 at, char *buf, qint64 n, QByteArray &scratch)
{
    if (at < 0 || n < 0)
        return -1;
    if (!fix.needed() || (fix.programme == 0 && at + n <= fix.joins.front().at)) {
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
