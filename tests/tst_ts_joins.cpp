// MPEG-TS files joined from pieces whose clocks start again
// (src/player/TsJoins.h): where the joins are found, by how much each
// piece's times move, that every time in the file then runs on and nothing
// else in it changes, and that ordinary files, and the kinds of file the
// stream leaves alone, have no joins. Made-up files in memory, as a muxer
// writes them, and the joined file of the test data. No display or
// libmpv: tst_player plays and seeks in a joined file, and tests/formats
// plays one.

#include "player/CloudFiles.h"
#include "player/LocalStreams.h"
#include "player/TsJoins.h"

#include <QBuffer>
#include <QDateTime>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>

using namespace tsjoin;

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

constexpr qint64 kWrap = qint64(1) << 33;
constexpr qint64 kSecond = 90000;
constexpr qint64 kFrame = kSecond / 25;   // 3600: a frame at 25 a second

/// A made-up piece of MPEG-TS, as a muxer writes one: its tables (PAT and
/// PMT) at its start and each second, then for each frame (25 a second) a
/// video PES packet with its PTS and DTS, the clock (PCR) in its first TS
/// packet, then more of the frame's packets for the bit rate; and every
/// fourth frame a sound PES packet. Times as FFmpeg stamps them: the first
/// frame decoded at `start`, shown 2 frames later, the clock 0.7 s behind.
struct Piece {
    double seconds = 4;
    qint64 start = 126000;    ///< ticks: 1.4 s, FFmpeg's start
    int packetSize = 188;     ///< 192: M2TS, 4 bytes of arrival time first
    int clockPid = 0x100;     ///< the PID that carries the clock (PCR)
    int videoPid = 0x100;
    int audioPid = 0x101;
    int packetsPerFrame = 40; ///< 7.5 KB a frame, 188 KB a second
    int programs = 1;
    bool soundFirst = false;  ///< a sound packet before the first clock
    bool clocksOnly = false;  ///< its clock alone, no frames (no PES)
};

QByteArray timeField(int prefix, qint64 t)
{
    t &= kWrap - 1;
    QByteArray f(5, '\0');
    f[0] = char(prefix << 4 | ((t >> 30) & 7) << 1 | 1);
    f[1] = char(t >> 22);
    f[2] = char(((t >> 15) & 0x7F) << 1 | 1);
    f[3] = char(t >> 7);
    f[4] = char((t & 0x7F) << 1 | 1);
    return f;
}

/// One 188-byte TS packet: `pcr` (>= 0) in its adaptation field, then
/// `payload`, the rest of it stuffing (in the adaptation field) or filler.
QByteArray tsPacket(int pid, bool unitStart, qint64 pcr, const QByteArray &payload, int &cc)
{
    QByteArray p;
    p += char(0x47);
    p += char((unitStart ? 0x40 : 0) | (pid >> 8));
    p += char(pid & 0xFF);
    QByteArray adaptation;
    if (pcr >= 0) {
        pcr &= kWrap - 1;
        adaptation += char(0x10);
        adaptation += char(pcr >> 25);
        adaptation += char(pcr >> 17);
        adaptation += char(pcr >> 9);
        adaptation += char(pcr >> 1);
        adaptation += char((pcr & 1) << 7 | 0x7E);
        adaptation += char(0);
    }
    const int room = 184 - (adaptation.isEmpty() ? 0 : 1 + adaptation.size());
    QByteArray body = payload.left(room);
    if (body.size() < room && !unitStart && pid < 0x20) {
        body += QByteArray(room - body.size(), char(0xFF));   // a table: 0xFF after its section
    } else if (body.size() < room) {
        body += QByteArray(room - body.size(), char(0xAB));   // the frame's bytes
    }
    p += char((adaptation.isEmpty() ? 0x10 : 0x30) | (cc++ & 0x0F));
    if (!adaptation.isEmpty()) {
        p += char(adaptation.size());
        p += adaptation;
    }
    p += body;
    Q_ASSERT(p.size() == 188);
    return p;
}

QByteArray pesHeader(int streamId, qint64 pts, qint64 dts)
{
    QByteArray h("\x00\x00\x01", 3);
    h += char(streamId);
    h += QByteArray(2, '\0');   // length: unbounded (video)
    h += char(0x80);
    if (dts >= 0) {
        h += char(0xC0);
        h += char(10);
        h += timeField(3, pts);
        h += timeField(1, dts);
    } else {
        h += char(0x80);
        h += char(5);
        h += timeField(2, pts);
    }
    return h;
}

QByteArray patSection(int programs)
{
    QByteArray s;
    s += char(0);   // pointer field
    s += char(0x00);
    const int length = 5 + 4 * programs + 4;
    s += char(0xB0 | (length >> 8));
    s += char(length & 0xFF);
    s += QByteArray("\x00\x01\xC1\x00\x00", 5);
    for (int i = 0; i < programs; ++i) {
        s += char(0);
        s += char(i + 1);
        s += char(0xE0 | ((0x1000 + i) >> 8));
        s += char((0x1000 + i) & 0xFF);
    }
    return s + QByteArray(4, '\0');   // the CRC, which the stream doesn't read
}

QByteArray pmtSection(const Piece &piece)
{
    QByteArray s;
    s += char(0);
    s += char(0x02);
    const int length = 9 + 2 * 5 + 4;
    s += char(0xB0 | (length >> 8));
    s += char(length & 0xFF);
    s += QByteArray("\x00\x01\xC1\x00\x00", 5);
    s += char(0xE0 | (piece.clockPid >> 8));
    s += char(piece.clockPid & 0xFF);
    s += QByteArray("\xF0\x00", 2);
    for (const auto &[type, pid] : {std::pair{0x1B, piece.videoPid}, {0x0F, piece.audioPid}}) {
        s += char(type);
        s += char(0xE0 | (pid >> 8));
        s += char(pid & 0xFF);
        s += QByteArray("\xF0\x00", 2);
    }
    return s + QByteArray(4, '\0');
}

QByteArray makePiece(const Piece &piece)
{
    QByteArray out;
    std::map<int, int> cc;
    quint32 arrival = 0x1234;
    const auto put = [&](const QByteArray &p) {
        if (piece.packetSize == 192) {
            arrival += 1000;
            out += char(arrival >> 24);
            out += char(arrival >> 16);
            out += char(arrival >> 8);
            out += char(arrival);
        }
        out += p;
    };
    const int frames = int(piece.seconds * 25);
    for (int n = 0; n < frames; ++n) {
        const qint64 dts = piece.start + n * kFrame;
        const qint64 pts = dts + 2 * kFrame;
        if (n % 25 == 0) {
            put(tsPacket(0, true, -1, patSection(piece.programs), cc[0]));
            put(tsPacket(0x1000, true, -1, pmtSection(piece), cc[0x1000]));
        }
        const qint64 pcr = dts - 63000;
        if (piece.clocksOnly) {
            put(tsPacket(piece.clockPid, false, pcr, {}, cc[piece.clockPid]));
            continue;
        }
        if (n % 4 == 0 && (n > 0 || piece.soundFirst))
            put(tsPacket(piece.audioPid, true, -1, pesHeader(0xC0, dts + 3000, -1), cc[piece.audioPid]));
        const bool clockHere = piece.clockPid == piece.videoPid;
        if (!clockHere)
            put(tsPacket(piece.clockPid, false, pcr, {}, cc[piece.clockPid]));
        put(tsPacket(piece.videoPid, true, clockHere ? pcr : -1, pesHeader(0xE0, pts, dts), cc[piece.videoPid]));
        for (int k = 1; k < piece.packetsPerFrame; ++k)
            put(tsPacket(piece.videoPid, false, -1, {}, cc[piece.videoPid]));
        if (n == 0 && !piece.soundFirst)
            put(tsPacket(piece.audioPid, true, -1, pesHeader(0xC0, dts + 3000, -1), cc[piece.audioPid]));
    }
    return out;
}

/// The check of a table's section (CRC-32/MPEG-2): 0 over one that ends in
/// its own.
quint32 crcOf(const QByteArray &section)
{
    quint32 crc = 0xFFFFFFFF;
    for (const char c : section) {
        for (int bit = 7; bit >= 0; --bit) {
            const bool on = ((crc >> 31) ^ (quint8(c) >> bit)) & 1;
            crc = (crc << 1) ^ (on ? 0x04C11DB7 : 0);
        }
    }
    return crc;
}

/// A channel of a raw recording of a TV multiplex.
struct Channel {
    int number;
    int pid;                 ///< of its map; its pictures' and clock's is one more, its sound's two more
    qint64 start;            ///< its first frame's time, in ticks
    bool pictures = true;    ///< whether the frames its map names are there
    bool sound = true;
    int soundPid = 0;        ///< its sound is another channel's
    int secondSoundFrom = 0; ///< frames until its map names a second sound, sent all the time (0: none)
};

/// 3 s of all of `channels`, as they were sent: 25 frames a second, the
/// tables every third frame (the first `tablesAfter` frames in), and
/// `spare` null packets for the bit rate with each frame.
QByteArray recordingOf(const std::vector<Channel> &channels, int tablesAfter = 0, int spare = 1)
{
    const auto number = [](int n) { return QByteArray{} + char(n >> 8) + char(n); };
    const auto pidField = [&](int pid) { return number(0xE000 | pid); };
    const auto table = [&](int id, int of, const QByteArray &body, int version = 0) {
        QByteArray s = char(id) + number(0xB000 | int(5 + body.size() + 4)) + number(of)
                       + char(0xC1 | version << 1) + number(0) + body;
        const quint32 crc = crcOf(s);
        return '\0' + s + number(crc >> 16) + number(crc & 0xFFFF);
    };
    QByteArray list;
    for (const Channel &c : channels)
        list += number(c.number) + pidField(c.pid);
    const QByteArray network = number(0) + pidField(0x10);   // no channel
    QByteArray out;
    std::map<int, int> cc;
    for (int n = 0; n < 75; ++n) {
        if (n >= tablesAfter && (n - tablesAfter) % 3 == 0) {
            out += tsPacket(0, true, -1, table(0, 1, network + list), cc[0]);
            for (const Channel &c : channels) {
                const int soundPid = c.soundPid ? c.soundPid : c.pid + 2;
                const QByteArray streams = '\x1B' + pidField(c.pid + 1) + number(0xF000) + '\x03' + pidField(soundPid)
                                           + number(0xF000);
                const bool second = c.secondSoundFrom && n >= c.secondSoundFrom;
                const QByteArray map = table(2, c.number, pidField(c.pid + 1) + number(0xF000) + streams
                                                              + (second ? '\x03' + pidField(c.pid + 3) + number(0xF000)
                                                                        : QByteArray()),
                                             second);
                out += tsPacket(c.pid, true, -1, map + QByteArray(184 - map.size(), '\xFF'), cc[c.pid]);
            }
        }
        for (const Channel &c : channels) {
            const qint64 t = c.start + n * kFrame;
            out += tsPacket(c.pid + 1, c.pictures, t - 63000,
                            c.pictures ? pesHeader(0xE0, t, -1) : QByteArray(), cc[c.pid + 1]);
            if (c.sound && !c.soundPid)
                out += tsPacket(c.pid + 2, true, -1, pesHeader(0xC0, t, -1), cc[c.pid + 2]);
            if (c.secondSoundFrom)
                out += tsPacket(c.pid + 3, true, -1, pesHeader(0xC1, t, -1), cc[c.pid + 3]);
        }
        for (int i = 0; i < spare; ++i)
            out += tsPacket(0x1FFF, false, -1, {}, cc[0x1FFF]);
    }
    return out;
}

/// The times in a file, read independently of the code under test.
struct Time {
    qint64 at;
    int pid;
    char kind;   // 'c' clock, 'p' PTS, 'd' DTS
    qint64 value;
};

std::vector<Time> timesIn(const QByteArray &file, int packetSize, qint64 first = 0)
{
    std::vector<Time> times;
    const int sync = packetSize == 192 ? 4 : 0;
    const auto *b = reinterpret_cast<const uchar *>(file.constData());
    for (qint64 at = first; at + packetSize <= file.size(); at += packetSize) {
        const uchar *p = b + at + sync;
        if (p[0] != 0x47)
            continue;
        const int pid = (p[1] & 0x1F) << 8 | p[2];
        int payload = 4;
        if (p[3] & 0x20) {
            if (p[4] >= 7 && (p[5] & 0x10)) {
                const uchar *f = p + 6;
                times.push_back({at, pid, 'c',
                                 qint64(f[0]) << 25 | qint64(f[1]) << 17 | qint64(f[2]) << 9 | qint64(f[3]) << 1
                                     | f[4] >> 7});
            }
            payload = 5 + p[4];
        }
        if (!(p[1] & 0x40) || pid < 0x20 || p[payload] != 0 || p[payload + 1] != 0 || p[payload + 2] != 1)
            continue;
        const auto field = [](const uchar *f) {
            return qint64((f[0] >> 1) & 7) << 30 | qint64(f[1]) << 22 | qint64(f[2] >> 1) << 15 | qint64(f[3]) << 7
                   | f[4] >> 1;
        };
        const int flags = p[payload + 7] >> 6;
        if (flags & 2)
            times.push_back({at, pid, 'p', field(p + payload + 9)});
        if (flags == 3)
            times.push_back({at, pid, 'd', field(p + payload + 14)});
    }
    return times;
}

/// Writes `value` as the clock of the 188-byte packet at `at`, as a
/// damaged byte can change it.
void setClock(QByteArray &file, qint64 at, qint64 value)
{
    value &= kWrap - 1;
    auto *f = reinterpret_cast<uchar *>(file.data()) + at + 6;
    Q_ASSERT(f[-6] == 0x47 && (f[-3] & 0x20) && (f[-1] & 0x10));
    f[0] = uchar(value >> 25);
    f[1] = uchar(value >> 17);
    f[2] = uchar(value >> 9);
    f[3] = uchar(value >> 1);
    f[4] = uchar((f[4] & 0x7F) | ((value & 1) << 7));
}

/// Writes `value` as the PTS of the PES packet that starts in the 188-byte
/// packet at `at`.
void setShown(QByteArray &file, qint64 at, qint64 value)
{
    value &= kWrap - 1;
    auto *p = reinterpret_cast<uchar *>(file.data()) + at;
    const int payload = (p[3] & 0x20) ? 5 + p[4] : 4;
    uchar *f = p + payload + 9;
    Q_ASSERT(f[-9] == 0 && f[-8] == 0 && f[-7] == 1 && (f[-2] & 0x80));
    f[0] = uchar((f[0] & 0xF1) | ((value >> 29) & 0x0E));
    f[1] = uchar(value >> 22);
    f[2] = uchar((f[2] & 0x01) | ((value >> 14) & 0xFE));
    f[3] = uchar(value >> 7);
    f[4] = uchar((f[4] & 0x01) | ((value << 1) & 0xFE));
}

/// The times of one kind ('c', 'p') of `file` (188-byte packets) from byte
/// `from` on, of `pid` (any where it is -1).
std::vector<Time> timesOf(const QByteArray &file, char kind, qint64 from = 0, int pid = -1)
{
    std::vector<Time> out;
    for (const Time &t : timesIn(file, 188)) {
        if (t.kind == kind && t.at >= from && (pid < 0 || t.pid == pid))
            out.push_back(t);
    }
    return out;
}

qint64 ticks(qint64 d)
{
    d &= kWrap - 1;
    return d >= kWrap / 2 ? d - kWrap : d;
}

/// The whole of `file` read through the stream's read, `step` bytes at a
/// time from `from` (and the bytes before `from` as they are).
QByteArray readMoved(const QByteArray &file, const Fix &fix, qint64 step, qint64 from = 0)
{
    QByteArray copy = file;
    QBuffer device(&copy);
    device.open(QIODevice::ReadOnly);
    QByteArray out = file.left(from);
    QByteArray scratch;
    QByteArray buf(int(step), '\0');
    for (qint64 at = from; at < file.size();) {
        const qint64 got = tsjoin::read(device, fix, at, buf.data(), step, scratch);
        if (got <= 0)
            break;
        out += buf.left(int(got));
        at += got;
    }
    return out;
}

Fix fixOf(const QByteArray &file)
{
    QByteArray copy = file;
    QBuffer device(&copy);
    device.open(QIODevice::ReadOnly);
    return check(device);
}

/// A QBuffer that counts the bytes read from it.
class CountingBuffer : public QBuffer
{
public:
    using QBuffer::QBuffer;
    qint64 bytesRead = 0;

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 got = QBuffer::readData(data, maxSize);
        if (got > 0)
            bytesRead += got;
        return got;
    }
};

} // namespace

class TstTsJoins : public QObject
{
    Q_OBJECT

    /// Every time in `moved` that comes after the times before it: each
    /// PID's clock and DTS (PTS where there is none) never go back, nor on
    /// by more than a second (the made-up pieces' frames are 1/25 s apart).
    void checkRunsOn(const QByteArray &moved, int packetSize, qint64 first = 0)
    {
        std::map<std::pair<int, char>, qint64> last;
        for (const Time &t : timesIn(moved, packetSize, first)) {
            if (t.kind == 'p' && last.count({t.pid, 'd'}))
                continue;   // a frame shown out of decoding order can go back
            const auto key = std::make_pair(t.pid, t.kind);
            if (last.count(key)) {
                const qint64 d = ticks(t.value - last[key]);
                QVERIFY2(d >= 0 && d <= kSecond,
                         qPrintable(QStringLiteral("PID %1 %2 at byte %3: %4 ticks on")
                                        .arg(t.pid).arg(t.kind).arg(t.at).arg(d)));
            }
            last[key] = t.value;
        }
    }

    /// `moved` is `file` with the times from each join on moved by its
    /// shift, and not a byte else changed.
    void checkMovedBy(const QByteArray &file, const QByteArray &moved, const Fix &fix, qint64 first = 0)
    {
        QCOMPARE(moved.size(), file.size());
        const std::vector<Time> before = timesIn(file, fix.packetSize, first);
        const std::vector<Time> after = timesIn(moved, fix.packetSize, first);
        QCOMPARE(after.size(), before.size());
        for (size_t i = 0; i < before.size(); ++i) {
            const qint64 shift = fix.shiftAt(before[i].at);
            QVERIFY2(after[i].value == ((before[i].value + shift) & (kWrap - 1)),
                     qPrintable(QStringLiteral("byte %1").arg(before[i].at)));
        }
        // Each changed byte is one of a time's, in a packet after a join.
        qint64 changed = 0;
        for (qsizetype i = 0; i < file.size(); ++i) {
            if (file[i] != moved[i]) {
                ++changed;
                QVERIFY2(fix.shiftAt(i - fix.packetSize) != 0 || fix.shiftAt(i) != 0,
                         qPrintable(QStringLiteral("byte %1 changed before any join").arg(i)));
            }
        }
        QVERIFY(changed > 0);
    }

private slots:
    void tsFileNames()
    {
        for (const char *name : {"a.ts", "B.TS", "c.m2ts", "d.MTS", "e.m2t", "f.tts", "g.trp", "h.tp", "i.tod"})
            QVERIFY2(isTsFileName(QString::fromLatin1(name)), name);
        for (const char *name : {"a.mp4", "b.mkv", "c.vob", "d.mpg", "e.ts.part", "ts"})
            QVERIFY2(!isTsFileName(QString::fromLatin1(name)), name);
    }

    // One piece, as any muxer writes a TS file: no join.
    void anOrdinaryFileHasNoJoins_data()
    {
        QTest::addColumn<int>("packetSize");
        QTest::newRow("TS") << 188;
        QTest::newRow("M2TS") << 192;
    }
    void anOrdinaryFileHasNoJoins()
    {
        QFETCH(int, packetSize);
        Piece piece;
        piece.packetSize = packetSize;
        const Fix fix = fixOf(makePiece(piece));
        QCOMPARE(fix.packetSize, packetSize);
        QCOMPARE(fix.firstPacket, 0);
        QVERIFY(!fix.needed());
    }

    // Two pieces each stamped from FFmpeg's start, 1.4 s, as two pieces
    // of a stream download put one after another: the second piece's
    // times move on to follow the first's last frame, and every time then
    // runs on, read whole or in reads of any size.
    void aSecondPieceStartingAgainFollowsTheFirst_data()
    {
        QTest::addColumn<int>("packetSize");
        QTest::addColumn<bool>("soundFirst");
        QTest::newRow("TS") << 188 << false;
        QTest::newRow("M2TS") << 192 << false;
        QTest::newRow("a sound packet before the first clock") << 188 << true;
    }
    void aSecondPieceStartingAgainFollowsTheFirst()
    {
        QFETCH(int, packetSize);
        QFETCH(bool, soundFirst);
        Piece one;
        one.packetSize = packetSize;
        Piece two = one;
        two.soundFirst = soundFirst;
        const QByteArray first = makePiece(one);
        const QByteArray file = first + makePiece(two);
        const Fix fix = fixOf(file);
        QCOMPARE(fix.packetSize, packetSize);
        QCOMPARE(fix.joins.size(), size_t(1));
        // At the second piece's first packet with a time: its tables
        // before it have none, and may go with either piece.
        const qint64 tables = 2 * packetSize;
        QCOMPARE(fix.joins[0].at, first.size() + tables);
        // The first piece's last frame is shown at 1.4 s + 99 frames + 2,
        // and lasts a frame; its sound ends earlier. The second piece's
        // first frame shown is its sound, at 1.4 s + 3000 ticks: it now
        // comes as the first piece's last frame ends.
        const qint64 endOld = one.start + 99 * kFrame + 2 * kFrame + kFrame;
        const qint64 startNew = two.start + 3000;
        QCOMPARE(fix.joins[0].shift, endOld - startNew);
        QCOMPARE(fix.shiftAt(0), 0);
        QCOMPARE(fix.shiftAt(fix.joins[0].at - 1), 0);
        QCOMPARE(fix.shiftAt(fix.joins[0].at), endOld - startNew);

        for (const qint64 step : {qint64(1) << 20, qint64(65536), qint64(4096), qint64(1000), qint64(187), qint64(7)}) {
            const QByteArray moved = readMoved(file, fix, step);
            checkMovedBy(file, moved, fix);
            if (QTest::currentTestFailed())
                QFAIL(qPrintable(QStringLiteral("read %1 bytes at a time").arg(step)));
            checkRunsOn(moved, packetSize);
            if (QTest::currentTestFailed())
                QFAIL(qPrintable(QStringLiteral("read %1 bytes at a time").arg(step)));
        }
        // Reads that start anywhere, as a seek's do.
        for (const qint64 from : {first.size() - 1000, first.size() + 5, first.size() + 3 * qint64(packetSize) + 17})
            QCOMPARE(readMoved(file, fix, 4096, from).mid(from), readMoved(file, fix, 1 << 20).mid(from));
    }

    // Three pieces: each moves on by the time of all before it.
    void everyLaterPieceFollowsOn()
    {
        Piece a;
        Piece b;
        b.start = 500 * kSecond;   // a clock far ahead, then one behind
        Piece c;
        c.start = 2 * kSecond;
        c.seconds = 3;
        const QByteArray file = makePiece(a) + makePiece(b) + makePiece(c);
        const Fix fix = fixOf(file);
        QCOMPARE(fix.joins.size(), size_t(2));
        const QByteArray moved = readMoved(file, fix, 65536);
        checkMovedBy(file, moved, fix);
        checkRunsOn(moved, 188);
        // The last frame is shown the length of all three after the first:
        // their 275 frames, and each later piece's first picture as long
        // after its sound starts as in the piece (4200 ticks).
        const std::vector<Time> times = timesIn(moved, 188);
        qint64 lastShown = 0;
        for (const Time &t : times) {
            if (t.kind == 'p')
                lastShown = std::max(lastShown, t.value);
        }
        QCOMPARE(lastShown, a.start + (275 - 1) * kFrame + 2 * kFrame + 2 * (2 * kFrame - 3000));
    }

    // A clock that starts again far ahead (an hour on), or one that wraps
    // past 2^33 ticks within a piece, as a broadcast's does every 26.5 h:
    // the first is a join, the second isn't.
    void aClockFarAheadIsAJoinButAWrapIsNot()
    {
        Piece a;
        Piece ahead;
        ahead.start = a.start + 3600 * kSecond;
        QCOMPARE(fixOf(makePiece(a) + makePiece(ahead)).joins.size(), size_t(1));

        Piece wrapping;
        wrapping.start = kWrap - 2 * kSecond;
        QVERIFY(!fixOf(makePiece(wrapping)).needed());
        // And a join into a piece that wraps: its times move, and still wrap.
        const QByteArray file = makePiece(a) + makePiece(wrapping);
        const Fix fix = fixOf(file);
        QCOMPARE(fix.joins.size(), size_t(1));
        checkRunsOn(readMoved(file, fix, 65536), 188);
    }

    // A recording with a gap in its clock (seconds of a broadcast lost),
    // and a clock a little behind (a frame's jitter): no joins. FFmpeg plays
    // across a gap as it is.
    void aGapOrJitterIsNoJoin()
    {
        Piece a;
        Piece later;
        later.start = a.start + 4 * kSecond + 30 * kSecond;   // 30 s lost
        QVERIFY(!fixOf(makePiece(a) + makePiece(later)).needed());
        Piece behind;
        behind.start = a.start + 4 * kSecond - 2 * kFrame;   // a frame behind
        QVERIFY(!fixOf(makePiece(a) + makePiece(behind)).needed());
    }

    // The second piece carries its clock in another PID (another source,
    // as an ad from another server): still a join.
    void aClockInAnotherPidStillJoins()
    {
        Piece a;
        Piece other;
        other.clockPid = 0x1FF;
        other.videoPid = 0x200;
        other.audioPid = 0x201;
        const QByteArray file = makePiece(a) + makePiece(other);
        const Fix fix = fixOf(file);
        QCOMPARE(fix.joins.size(), size_t(1));
        // Its first frame shown, its sound, as the first piece's last ends.
        QCOMPARE(fix.joins[0].shift, (a.start + 102 * kFrame) - (other.start + 3000));
        checkRunsOn(readMoved(file, fix, 65536), 188);
    }

    // A file cut mid-packet at its start (a recording that joined late), or
    // a piece that ends mid-packet (a download cut short before the next
    // piece): the packets are found where they are.
    void piecesCutMidPacket()
    {
        Piece a;
        const QByteArray one = makePiece(a);
        const QByteArray two = makePiece(a);
        const QByteArray cutStart = one.mid(100) + two;
        Fix fix = fixOf(cutStart);
        QCOMPARE(fix.firstPacket, 188 - 100);
        QCOMPARE(fix.joins.size(), size_t(1));
        checkRunsOn(readMoved(cutStart, fix, 4096), 188, fix.firstPacket);

        const QByteArray cutEnd = one.left(one.size() - 100) + two;
        fix = fixOf(cutEnd);
        QCOMPARE(fix.joins.size(), size_t(1));
        QCOMPARE(fix.joins[0].at, one.size() - 100 + 2 * 188);
        const QByteArray moved = readMoved(cutEnd, fix, 4096);
        // The times after the join, on its own packets.
        std::vector<Time> times = timesIn(moved.mid(fix.joins[0].at), 188);
        QVERIFY(!times.empty());
        QCOMPARE(times.front().value, (a.start - 63000 + fix.joins[0].shift) & (kWrap - 1));
        checkRunsOn(moved.mid(fix.joins[0].at), 188);
    }

    // A raw recording of several TV channels, each with a clock of its own,
    // is read as one of the channel that plays: the lowest-numbered one with
    // pictures. Its own packets are as they were, and at their places.
    void aRecordingOfSeveralChannelsIsReadAsOne()
    {
        QCOMPARE(crcOf("123456789"), 0x0376E6E7u);   // the check of the check
        const Channel news{301, 0x200, 9946 * kSecond}, films{257, 0x300, 50 * kSecond}, sport{900, 0x400, 77 * kSecond};
        const auto packetsOfPid = [](const QByteArray &file, int pid) {
            std::vector<std::pair<qsizetype, QByteArray>> out;
            for (qsizetype at = 0; at < file.size(); at += 188) {
                if (((file[at + 1] & 0x1F) << 8 | quint8(file[at + 2])) == pid)
                    out.push_back({at, file.mid(at, 188)});
            }
            return out;
        };
        const auto checkIsOnly = [&](const QByteArray &file, const Channel &one) {
            const Fix fix = fixOf(file);
            QVERIFY(fix.needed());
            QVERIFY(fix.joins.empty());
            QCOMPARE(fix.programme, one.number);
            const QByteArray read = readMoved(file, fix, 188 * 100);
            QCOMPARE(read.size(), file.size());
            for (const qint64 step : {qint64(100), qint64(4096)})
                QCOMPARE(readMoved(file, fix, step), read);
            const int sound = one.soundPid ? one.soundPid : one.pid + 2;
            for (const int pid : {one.pid, one.pid + 1, sound, one.pid + 3})
                QVERIFY(packetsOfPid(read, pid) == packetsOfPid(file, pid));
            const auto lists = packetsOfPid(read, 0);
            QCOMPARE(lists.size(), packetsOfPid(file, 0).size());
            for (const auto &[at, p] : lists) {
                const QByteArray s = p.mid(5, 16);   // one channel, and its map
                QCOMPARE(crcOf(s), 0u);
                QCOMPARE(quint8(s[2]), 13);
                QCOMPARE(quint8(s[8]) << 8 | quint8(s[9]), one.number);
                QCOMPARE((s[10] & 0x1F) << 8 | quint8(s[11]), one.pid);
                QCOMPARE(p.mid(21), QByteArray(167, '\xFF'));
            }
            // Nothing of the others, and so nothing to do for the file it is now.
            for (const Time &t : timesIn(read, 188))
                QVERIFY(t.pid == one.pid + 1 || t.pid == sound || (one.secondSoundFrom && t.pid == one.pid + 3));
            QVERIFY(!fixOf(read).needed());
        };
        checkIsOnly(recordingOf({news, films, sport}), films);
        checkIsOnly(recordingOf({news, sport}), news);
        // The list of them comes after 390 KB, as in a wide multiplex.
        checkIsOnly(recordingOf({news, films, sport}, 20, 100), films);
        // The first is off the air: its map names streams that have nothing.
        // (It didn't open: on the same clock too.)
        Channel empty{1, 0x500, 0, false, false};
        checkIsOnly(recordingOf({empty, news, sport}), news);
        empty.start = news.start;
        checkIsOnly(recordingOf({empty, news}), news);
        // A radio channel comes after one with pictures, and plays if there
        // is no other.
        const Channel radio{2, 0x600, 5 * kSecond, false}, music{3, 0x700, 8000 * kSecond, false};
        checkIsOnly(recordingOf({radio, news}), news);
        checkIsOnly(recordingOf({radio, music}), radio);
        // Its map changes, soon or long after the look: a sound that was
        // there all the time.
        for (const int from : {6, 60}) {
            Channel changing = films;
            changing.secondSoundFrom = from;
            checkIsOnly(recordingOf({news, changing, sport}), changing);
        }
        // Its sound is another channel's too.
        Channel shared = films;
        shared.soundPid = sport.pid + 2;
        checkIsOnly(recordingOf({shared, sport, news}), shared);

        // A damaged time in the first channel's sound, before its first
        // picture: the look goes on to that.
        {
            QByteArray file = recordingOf({films, news}, 3);
            const std::vector<Time> sound = timesOf(file, 'p', 0, films.pid + 2);
            for (qint64 at = 0; at < sound[3].at; at += 188) {
                if (((file[at + 1] & 0x1F) << 8 | quint8(file[at + 2])) == films.pid + 1)
                    file[at + 1] = file[at + 1] & ~0x40;   // no frame starts here
            }
            setShown(file, sound[1].at, sound[1].value + 5 * kSecond);
            checkIsOnly(file, films);
        }

        // Channels on one clock play right as they are, and so does one alone.
        Channel second = news;
        second.number = 302;
        second.pid = 0x300;
        second.start += kSecond / 2;
        QVERIFY(!fixOf(recordingOf({news, second})).needed());
        QVERIFY(!fixOf(recordingOf({news})).needed());
        // None has anything in it; or the look is stopped.
        QVERIFY(!fixOf(recordingOf({empty, Channel{4, 0x100, 0, false, false}})).needed());
        QByteArray file = recordingOf({news, films});
        QBuffer device(&file);
        QVERIFY(device.open(QIODevice::ReadOnly));
        int asked = 0;
        QVERIFY(!check(device, [&] { return ++asked < 2; }).needed());
        QCOMPARE(asked, 2);
    }

    // A whole TV multiplex whose tables can't be read, and files that aren't
    // TS: left as they are.
    void otherFilesAreLeftAlone()
    {
        Piece multiplex;
        multiplex.programs = 3;
        Piece other;
        other.start = 0;
        QVERIFY(!fixOf(makePiece(multiplex) + makePiece(other)).needed());
        QCOMPARE(fixOf(QByteArray(100000, char(0x47))).joins.size(), size_t(0));
        QCOMPARE(fixOf(QByteArray(100000, '\0')).packetSize, 0);
        QCOMPARE(fixOf(QByteArray()).packetSize, 0);
        QFile mp4(kData + QStringLiteral("/clip_30s.mp4"));
        QVERIFY(mp4.open(QIODevice::ReadOnly));
        QCOMPARE(check(mp4).packetSize, 0);
    }

    // A file bigger than kWholeLookBytes is looked at in places: an
    // ordinary one is read in a small part of it, and the joins of a joined
    // one are found as in a small one, also a piece of 3 s among long ones
    // (an ad), whose clock goes back and then on again.
    void aBigFileIsLookedAtInPlaces()
    {
        Piece long1;
        long1.seconds = 400;
        long1.packetsPerFrame = 10;   // 51 KB a second
        long1.start = 1000 * kSecond;
        const QByteArray ordinary = makePiece(long1);
        QVERIFY(ordinary.size() > kWholeLookBytes);
        {
            QByteArray copy = ordinary;
            CountingBuffer device(&copy);
            QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
            QVERIFY(!check(device).needed());
            QVERIFY2(device.bytesRead < ordinary.size() / 4,
                     qPrintable(QStringLiteral("read %1 of %2 bytes").arg(device.bytesRead).arg(ordinary.size())));
        }
        // The film, an ad with its own clock, and the film again, its clock
        // on from where it stopped.
        Piece ad;
        ad.seconds = 3;
        ad.packetsPerFrame = 10;
        ad.start = 10 * kSecond;
        Piece long2 = long1;
        long2.start = long1.start + 400 * kSecond;
        const QByteArray joined = ordinary + makePiece(ad) + makePiece(long2);
        QByteArray copy = joined;
        CountingBuffer device(&copy);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        const Fix fix = check(device);
        QVERIFY2(device.bytesRead < joined.size() / 4,
                 qPrintable(QStringLiteral("read %1 of %2 bytes").arg(device.bytesRead).arg(joined.size())));
        QCOMPARE(fix.joins.size(), size_t(2));
        QCOMPARE(fix.joins[0].at, ordinary.size() + 2 * 188);
        const QByteArray moved = readMoved(joined, fix, 1 << 20);
        checkMovedBy(joined, moved, fix);
        checkRunsOn(moved, 188);
    }

    // The test data's joined file (tests/data/README.md: 2 s at 640x360,
    // then 20 s at 480x360, each from FFmpeg's start), and an ordinary one.
    void theTestDatasJoinedFile()
    {
        QFile joined(kData + QStringLiteral("/color_640x360_then_480x360.ts"));
        QVERIFY(joined.open(QIODevice::ReadOnly));
        const Fix fix = check(joined);
        QCOMPARE(fix.joins.size(), size_t(1));
        joined.seek(0);
        const QByteArray file = joined.readAll();
        const QByteArray moved = readMoved(file, fix, 32768);
        checkMovedBy(file, moved, fix);
        // Its pictures: 2 s at 5 a second, then 20 s at 2 a second, the
        // second part's first shown 0.2 s (a frame) after the first part's
        // last.
        qint64 firstShown = -1, lastShown = 0;
        for (const Time &t : timesIn(moved, 188)) {
            if (t.kind != 'p')
                continue;
            if (firstShown < 0)
                firstShown = t.value;
            lastShown = std::max(lastShown, t.value);
        }
        QCOMPARE(lastShown - firstShown, 2 * kSecond + 20 * kSecond - kSecond / 2);

        QFile seek(kData + QStringLiteral("/seek_gop10s.ts"));
        QVERIFY(seek.open(QIODevice::ReadOnly));
        const Fix none = check(seek);
        QCOMPARE(none.packetSize, 188);
        QVERIFY(!none.needed());
    }

    // The length of a TS file as FFmpeg finds it as it opens it, from its
    // first time to the end of its latest frame: for a recording that grew since it opened (the player's
    // length, MpvPlayer::lookForTsGrowth()). Its start is found once, and
    // a look given it reads only the end.
    void aRecordingsLengthIsItsTimesSpan()
    {
        // 12 s, 25 fps: FFmpeg says 12.01 s, its sound starting 10 ms
        // before its first picture.
        const QString path = kData + QStringLiteral("/tv_recording_12s.ts");
        qint64 start = -1;
        const std::optional<double> whole = lengthOfFile(path, &start);
        QVERIFY(whole);
        QVERIFY2(std::abs(*whole - 12.01) < 0.005, qPrintable(QString::number(*whole)));
        QVERIFY(start >= 0);
        const std::optional<double> again = lengthOfFile(path, &start);
        QVERIFY(again && *again == *whole);

        // Its first half: shorter, from the same start.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile in(path);
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray bytes = in.readAll();
        const QString half = dir.filePath(QStringLiteral("half.ts"));
        {
            QFile out(half);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QVERIFY(out.write(bytes.left(bytes.size() / 2 / 188 * 188)) > 0);
        }
        qint64 halfStart = -1;
        const std::optional<double> first = lengthOfFile(half, &halfStart);
        QVERIFY(first);
        QCOMPARE(halfStart, start);
        QVERIFY2(*first > 4 && *first < 8, qPrintable(QString::number(*first)));

        // No TS, or none there.
        QVERIFY(!lengthOfFile(kData + QStringLiteral("/not_media.txt")));
        QVERIFY(!lengthOfFile(dir.filePath(QStringLiteral("gone.ts"))));
    }

    // A file still being written to (a download coming in) is read as it
    // is; the same file, written to a minute ago, is looked at, and the
    // answer kept for the stream's own look as mpv opens it.
    void aFileStillBeingWrittenIsReadAsItIs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("joined.ts"));
        Piece a;
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(makePiece(a) + makePiece(a)) > 0);
        }
        QVERIFY(!checkFile(path).needed());
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-60), QFileDevice::FileModificationTime));
        }
        QCOMPARE(checkFile(path).joins.size(), size_t(1));
        QCOMPARE(checkFile(path).joins.size(), size_t(1));
        // Dated in the future, as a camera with its clock wrong dates it.
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addDays(2), QFileDevice::FileModificationTime));
        }
        QCOMPARE(checkFile(path).joins.size(), size_t(1));
        QVERIFY(!checkFile(dir.filePath(QStringLiteral("gone.ts"))).needed());
    }

    // A file only in the cloud (iCloud Drive, OneDrive) isn't read: a read
    // would wait for all of it to come. Once it has come, it is looked at.
    void aFileOnlyInTheCloudIsNotRead()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("in-the-cloud.ts"));
        Piece a;
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(makePiece(a) + makePiece(a)) > 0);
            QVERIFY(f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-60), QFileDevice::FileModificationTime));
        }
        int asked = 0;
        cloudfiles::setForTest([&](const QString &p) {
            ++asked;
            return p == path;
        });
        const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
        QVERIFY(!checkFile(path).needed());
        QVERIFY(asked > 0);
        cloudfiles::setForTest(nullptr);
        QCOMPARE(checkFile(path).joins.size(), size_t(1));
    }

    // A look that is told to stop (it took too long: a slow network drive)
    // stops, with no fix: the file plays as it is. Its reading stops at the
    // next read, and the file is left where it was.
    void aLookToldToStopStops_data()
    {
        QTest::addColumn<double>("seconds");
        QTest::addColumn<int>("readsLet");
        QTest::newRow("read whole, stopped at once") << 60.0 << 0;
        QTest::newRow("read whole, stopped part-way") << 60.0 << 3;
        QTest::newRow("looked at in places, stopped part-way") << 400.0 << 40;
    }
    void aLookToldToStopStops()
    {
        QFETCH(double, seconds);
        QFETCH(int, readsLet);
        Piece one;
        one.seconds = seconds;
        one.packetsPerFrame = 10;
        Piece two = one;
        const QByteArray file = makePiece(one) + makePiece(two);
        QCOMPARE(fixOf(file).joins.size(), size_t(1));   // let go on
        QByteArray copy = file;
        CountingBuffer device(&copy);
        QVERIFY(device.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        QVERIFY(device.seek(1000));
        int asked = 0;
        const Fix fix = check(device, [&] { return ++asked <= readsLet; });
        QVERIFY(!fix.needed());
        QCOMPARE(asked, readsLet + 1);   // none after the no
        QCOMPARE(device.pos(), qint64(1000));
    }

    // An ordinary file with a damaged clock (a byte changed by a reception
    // error or a bad sector): a clock that jumps and comes back is no join,
    // and the file is read as it is. Read whole, and looked at in places
    // with the damage at a place looked at. (The review of #409 found such
    // a file shown 26 hours long.)
    void aDamagedClockIsNoJoin_data()
    {
        QTest::addColumn<QList<qint64>>("changes");   // to the clocks one after another
        QTest::addColumn<double>("seconds");
        QTest::addColumn<int>("packetsPerFrame");
        QTest::addColumn<double>("where");             // the first clock from there, as a part of the file
        const qint64 zeroed = std::numeric_limits<qint64>::min();
        QTest::newRow("a bit flipped: 373 s on") << QList<qint64>{qint64(1) << 25} << 20.0 << 40 << 0.4;
        QTest::newRow("0.4 s on") << QList<qint64>{36000} << 20.0 << 40 << 0.4;
        QTest::newRow("0.3 s back") << QList<qint64>{-27000} << 20.0 << 40 << 0.4;
        QTest::newRow("an hour back") << QList<qint64>{-3600 * kSecond} << 20.0 << 40 << 0.4;
        QTest::newRow("zeroed") << QList<qint64>{zeroed} << 20.0 << 40 << 0.4;
        QTest::newRow("two in a row") << QList<qint64>{qint64(1) << 25, -(qint64(1) << 30)} << 20.0 << 40 << 0.4;
        QTest::newRow("in the first second") << QList<qint64>{qint64(1) << 25} << 20.0 << 40 << 0.01;
        QTest::newRow("in the last second") << QList<qint64>{qint64(1) << 25} << 20.0 << 40 << 0.99;
        QTest::newRow("looked at in places, damaged where looked at")
            << QList<qint64>{qint64(1) << 25} << 400.0 << 10 << 0.5;
    }
    void aDamagedClockIsNoJoin()
    {
        QFETCH(QList<qint64>, changes);
        QFETCH(double, seconds);
        QFETCH(int, packetsPerFrame);
        QFETCH(double, where);
        Piece piece;
        piece.seconds = seconds;
        piece.packetsPerFrame = packetsPerFrame;
        QByteArray file = makePiece(piece);
        QVERIFY(!fixOf(file).needed());
        const std::vector<Time> clocks = timesOf(file, 'c', qint64(double(file.size()) * where));
        QVERIFY(clocks.size() > size_t(changes.size()));
        for (qsizetype i = 0; i < changes.size(); ++i) {
            const qint64 value =
                changes[i] == std::numeric_limits<qint64>::min() ? 0 : clocks[size_t(i)].value + changes[i];
            setClock(file, clocks[size_t(i)].at, value);
            QCOMPARE(timesOf(file, 'c', clocks[size_t(i)].at).front().value, value & (kWrap - 1));
        }
        const Fix fix = fixOf(file);
        QCOMPARE(fix.packetSize, 188);
        QCOMPARE(fix.joins.size(), size_t(0));
    }

    // The test data's ordinary file, with one bit of a clock 40% in flipped
    // (373 s on), as the review of #409 made it: no join.
    void theTestDatasOrdinaryFileWithADamagedClock()
    {
        QFile seek(kData + QStringLiteral("/seek_gop10s.ts"));
        QVERIFY(seek.open(QIODevice::ReadOnly));
        QByteArray file = seek.readAll();
        const std::vector<Time> clocks = timesOf(file, 'c', file.size() * 2 / 5);
        QVERIFY(!clocks.empty());
        file[clocks.front().at + 6] = char(file[clocks.front().at + 6] ^ 0x01);
        QCOMPARE(timesOf(file, 'c', clocks.front().at).front().value, clocks.front().value + (qint64(1) << 25));
        QVERIFY(!fixOf(file).needed());
    }

    // A joined file with a damaged clock or frame time (PTS) near its join:
    // the join is where it was, and moves the second piece as much.
    void aDamagedTimeNearAJoinLeavesItRight_data()
    {
        QTest::addColumn<char>("kind");     // 'c' a clock, 'p' a video frame's time
        QTest::addColumn<bool>("after");    // in the second piece, else the first
        QTest::addColumn<int>("nth");       // from the join: 1 the nearest
        QTest::addColumn<qint64>("change");
        QTest::newRow("a clock before: 373 s on") << 'c' << false << 3 << (qint64(1) << 25);
        QTest::newRow("the clock before last: 0.4 s on") << 'c' << false << 2 << qint64(36000);
        QTest::newRow("the last clock: 0.3 s back") << 'c' << false << 1 << qint64(-27000);
        QTest::newRow("a clock after: 373 s on") << 'c' << true << 2 << (qint64(1) << 25);
        QTest::newRow("the first clock after: 0.3 s back") << 'c' << true << 1 << qint64(-27000);
        // 50 s past the first piece's last clock: taken for one of the first
        // piece, with the frames before it 50 s behind it.
        QTest::newRow("the first clock after: on from the last before")
            << 'c' << true << 1 << qint64(50 * kSecond + 99 * kFrame);
        QTest::newRow("a frame before: 373 s on") << 'p' << false << 5 << (qint64(1) << 25);
        QTest::newRow("a frame after: 373 s back") << 'p' << true << 3 << -(qint64(1) << 25);
    }
    void aDamagedTimeNearAJoinLeavesItRight()
    {
        QFETCH(char, kind);
        QFETCH(bool, after);
        QFETCH(int, nth);
        QFETCH(qint64, change);
        Piece one;
        const QByteArray first = makePiece(one);
        QByteArray file = first + makePiece(one);
        const Fix whole = fixOf(file);
        QCOMPARE(whole.joins.size(), size_t(1));
        const std::vector<Time> times = timesOf(file, kind, 0, one.videoPid);
        const auto join = std::find_if(times.begin(), times.end(), [&](const Time &t) { return t.at >= first.size(); });
        QVERIFY(join - times.begin() >= nth && times.end() - join >= nth);
        const Time t = after ? *(join + (nth - 1)) : *(join - nth);
        if (kind == 'c')
            setClock(file, t.at, t.value + change);
        else
            setShown(file, t.at, t.value + change);
        QCOMPARE(timesOf(file, kind, t.at, one.videoPid).front().value, (t.value + change) & (kWrap - 1));
        const Fix fix = fixOf(file);
        QCOMPARE(fix.joins.size(), size_t(1));
        QCOMPARE(fix.joins[0].at, whole.joins[0].at);
        QCOMPARE(fix.joins[0].shift, whole.joins[0].shift);
    }

    // A piece with its clock alone and no frames: nothing says how far to
    // move it, so no join there. A piece with frames after it still
    // follows the last frames before it.
    void aPieceWithNoFramesIsNoJoin()
    {
        Piece one;
        Piece clocks;
        clocks.clocksOnly = true;
        clocks.seconds = 1;
        const QByteArray file = makePiece(one) + makePiece(clocks);
        QVERIFY(!fixOf(file).needed());

        Piece three;
        const QByteArray before = makePiece(one) + makePiece(clocks);
        const QByteArray joined = before + makePiece(three);
        const Fix fix = fixOf(joined);
        QCOMPARE(fix.joins.size(), size_t(1));
        QCOMPARE(fix.joins[0].at, before.size() + 2 * 188);
        QCOMPARE(fix.joins[0].shift, (one.start + 102 * kFrame) - (three.start + 3000));
    }

    // A look that gives up (a slow drive: here, given no time at all) is
    // kept, so that the next open doesn't wait for it again, until the
    // file changes; one stopped as nobody waits for it any more (the person
    // went on to another file, the app quits) isn't kept, and stops at
    // once, also as routeFor() looks.
    void aLookThatGivesUpIsKeptButOneStoppedIsNot()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("joined.ts"));
        Piece a;
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.write(makePiece(a) + makePiece(a)) > 0);
        }
        const auto writtenAgo = [&](int seconds) {
            QFile f(path);
            return f.open(QIODevice::ReadWrite)
                   && f.setFileTime(QDateTime::currentDateTimeUtc().addSecs(-seconds), QFileDevice::FileModificationTime);
        };
        QVERIFY(writtenAgo(60));
        const auto back = qScopeGuard([] { setMostLookMsForTest(kMostLookMs); });
        setMostLookMsForTest(0);
        QVERIFY(!checkFile(path).needed());
        setMostLookMsForTest(kMostLookMs);
        QVERIFY(!checkFile(path).needed());   // kept
        QVERIFY(writtenAgo(120));
        QCOMPARE(checkFile(path).joins.size(), size_t(1));

        QVERIFY(writtenAgo(180));
        int asked = 0;
        QVERIFY(!checkFile(path, [&] { return ++asked > 1; }).needed());
        QVERIFY(asked >= 1);
        QCOMPARE(checkFile(path).joins.size(), size_t(1));   // not kept

        QVERIFY(writtenAgo(240));
        QVERIFY(localstreams::routeFor(path, [] { return false; }).url.isEmpty());
        QCOMPARE(localstreams::routeFor(path).url, streamUrl(path));
    }

    // A pay-TV packet whose payload is scrambled holds no PES header that
    // can be read, whatever its bytes look like: it is left as it is. The
    // clock in its adaptation field, which is never scrambled, still moves.
    void aScrambledPayloadIsLeftAsItIs()
    {
        Piece one;
        const QByteArray first = makePiece(one);
        QByteArray file = first + makePiece(one);
        // The second piece's first sound packet, and a video packet with
        // its clock, marked scrambled (their bytes as they were).
        const auto *b = reinterpret_cast<const uchar *>(file.constData());
        qint64 sound = -1;
        qint64 clocked = -1;
        for (qint64 at = first.size() + 3 * 188; at + 188 <= file.size() && (sound < 0 || clocked < 0); at += 188) {
            const int pid = (b[at + 1] & 0x1F) << 8 | b[at + 2];
            if (sound < 0 && pid == one.audioPid && (b[at + 1] & 0x40))
                sound = at;
            if (clocked < 0 && pid == one.videoPid && (b[at + 3] & 0x20) && (b[at + 5] & 0x10))
                clocked = at;
        }
        QVERIFY(sound > 0 && clocked > 0);
        file[sound + 3] = char(file[sound + 3] | 0x80);
        file[clocked + 3] = char(file[clocked + 3] | 0x80);
        const Fix fix = fixOf(file);
        QCOMPARE(fix.joins.size(), size_t(1));
        QVERIFY(fix.joins[0].at < clocked && fix.joins[0].at < sound);
        const QByteArray moved = readMoved(file, fix, 65536);
        QCOMPARE(moved.mid(sound, 188), file.mid(sound, 188));
        // The clock moved; the rest of that packet, from its payload on, not.
        const std::vector<Time> before = timesIn(file.mid(clocked, 188), 188);
        const std::vector<Time> after = timesIn(moved.mid(clocked, 188), 188);
        QVERIFY(!before.empty() && before.front().kind == 'c');
        QCOMPARE(after.front().value, (before.front().value + fix.joins[0].shift) & (kWrap - 1));
        const int payload = 5 + uchar(file[clocked + 4]);
        QCOMPARE(moved.mid(clocked + payload, 188 - payload), file.mid(clocked + payload, 188 - payload));
    }

    // HEVC in TS: the longest gap between its random-access pictures, for
    // where an exact seek starts (keyframeGap(), MpvPlayer::
    // lookForKeyframeGap()). The test data's clip (x265, open GOPs: an IDR
    // picture, then a CRA picture every 2 s) has 2 s, found from its
    // tables and its pictures' first slices, wherever the file was read
    // to; the file is left there. With every other CRA picture's first
    // slice made a trailing picture's (NAL type 1), its pictures as they
    // were, the gap is 4 s: a picture counts by its first slice's kind,
    // not by where its PES packet is. None in H.264, in a file that is no
    // TS, or in a look stopped at once.
    void hevcKeyframesAreKnownByTheirFirstSlice()
    {
        const QString path = kData + QStringLiteral("/seek_hevc_opengop2s.ts");
        QFile clip(path);
        QVERIFY(clip.open(QIODevice::ReadOnly));
        QVERIFY(clip.seek(1000));
        const std::optional<double> gap = keyframeGap(clip);
        QVERIFY(gap);
        QVERIFY2(std::abs(*gap - 2.0) < 0.001, qPrintable(QString::number(*gap)));
        QCOMPARE(clip.pos(), qint64(1000));
        QCOMPARE(keyframeGapOfFile(path), gap);
        QVERIFY(!keyframeGap(clip, [] { return false; }));

        QVERIFY(clip.seek(0));
        QByteArray bytes = clip.readAll();
        const QByteArray cra("\x00\x00\x01\x2A\x01", 5);   // CRA_NUT (21), layer 0, temporal id 0
        qsizetype at = -1;
        int cras = 0;
        while ((at = bytes.indexOf(cra, at + 1)) >= 0) {
            if (cras++ % 2 == 0)
                bytes[at + 3] = char(1 << 1);   // TRAIL_R
        }
        QCOMPARE(cras, 5);
        QBuffer every4s(&bytes);
        QVERIFY(every4s.open(QIODevice::ReadOnly));
        const std::optional<double> longer = keyframeGap(every4s);
        QVERIFY(longer);
        QVERIFY2(std::abs(*longer - 4.0) < 0.001, qPrintable(QString::number(*longer)));

        QFile h264(kData + QStringLiteral("/seek_gop10s.ts"));
        QVERIFY(h264.open(QIODevice::ReadOnly));
        QVERIFY(!keyframeGap(h264));
        QVERIFY(!keyframeGapOfFile(kData + QStringLiteral("/clip_30s.mp4")));
        QVERIFY(!keyframeGapOfFile(kData + QStringLiteral("/not_media.txt")));
    }
};

QTEST_GUILESS_MAIN(TstTsJoins)
#include "tst_ts_joins.moc"
