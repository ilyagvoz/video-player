// Where a Matroska file starts (src/player/MatroskaStart.h): the files that
// mpv would start late, at their first cluster's time, past frames shown
// before it, and only those. Made-up files in memory, and real ones: the
// VVC sample of tests/formats, whose first 0.92 s mpv skipped, and
// FFmpeg-made Matroska files of the test data, which start right. No
// display or libmpv: tests/formats plays the VVC file.
// And how much of a Matroska file still being written is whole
// (src/player/GrowingMatroska.h), at each length it grows to, and how the
// app's stream for such a file wakes a read that waits at its edge
// (growingmkv::wake()), its calls made here as mpv makes them.

#include "player/GrowingMatroska.h"
#include "player/MatroskaStart.h"

#include <mpv/stream_cb.h>

#include <QBuffer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QTest>

#include <atomic>
#include <thread>

using namespace mkvstart;

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QByteArray vintSize(quint64 size)
{
    QByteArray b(8, '\0');
    b[0] = char(0x01);
    for (int i = 1; i < 8; ++i)
        b[i] = char(size >> (8 * (7 - i)));
    return b;
}

QByteArray element(quint32 id, const QByteArray &body)
{
    QByteArray b;
    for (int shift = 24; shift >= 0; shift -= 8) {
        if ((id >> shift) || !b.isEmpty())
            b += char(id >> shift);
    }
    return b + vintSize(quint64(body.size())) + body;
}

QByteArray uintElement(quint32 id, quint32 v)
{
    QByteArray b(4, '\0');
    for (int i = 0; i < 4; ++i)
        b[i] = char(v >> (24 - 8 * i));
    return element(id, b);
}

/// A block's body: track 1, `time` against its cluster, and some bytes.
QByteArray blockBody(qint16 time)
{
    QByteArray b;
    b += char(0x81);   // track 1
    b += char(quint16(time) >> 8);
    b += char(quint16(time) & 0xFF);
    b += char(0x80);   // flags
    return b + QByteArray(30, '\x55');
}

enum class Blocks { Simple, Group };

/// A Matroska file whose first cluster is at `clusterTime` ticks of
/// `scale` ns and holds blocks at `times` against it; `unknownSize`: the
/// cluster's size is unknown, as in a live stream.
QByteArray matroska(quint32 clusterTime, const QList<qint16> &times, quint32 scale = 1000000,
                    Blocks kind = Blocks::Simple, bool unknownSize = false)
{
    const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
    const QByteArray info = element(0x1549A966, uintElement(0x2AD7B1, scale) + element(0x4D80, "test"));
    const QByteArray tracks = element(0x1654AE6B, element(0xAE, uintElement(0xD7, 1) + uintElement(0x83, 1)
                                                                + element(0x86, "V_MPEGH/ISO/VVC")));
    QByteArray clusterBody = element(0xBF, QByteArray(4, '\0'))   // CRC-32 first, as mkvmerge writes it
                             + uintElement(0xE7, clusterTime);
    for (qint16 t : times) {
        clusterBody += kind == Blocks::Simple
                           ? element(0xA3, blockBody(t))
                           : element(0xA0, uintElement(0xFB, 0) + element(0xA1, blockBody(t)));
    }
    QByteArray cluster = element(0x1F43B675, clusterBody);
    if (unknownSize)
        cluster = QByteArray("\x1F\x43\xB6\x75\x01\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 12) + clusterBody;
    const QByteArray next = element(0x1F43B675, uintElement(0xE7, clusterTime + 1000) + element(0xA3, blockBody(-500)));
    return ebml + element(0x18538067, info + tracks + cluster + next);
}

/// An element of no stated size (a Segment or cluster written live): its
/// header alone, its body following.
QByteArray openElement(quint32 id)
{
    QByteArray b;
    for (int shift = 24; shift >= 0; shift -= 8)
        b += char(id >> shift);
    return b + QByteArray("\x01\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 8);
}

/// growingmkv::WholeParts on `file` cut to each length, looked at afresh,
/// and on the file growing a byte at a time, read on from where the last
/// look stopped: each gives the last of `ends` that the length reaches (0
/// before the first). Then the whole file: all of it, and allCounts()
/// and isAllThere() as `whole` says.
void checkWholeParts(const QByteArray &file, const QList<qint64> &ends, bool whole)
{
    QBuffer buffer;
    buffer.setData(file);
    QVERIFY(buffer.open(QIODevice::ReadOnly));
    growingmkv::WholeParts growing;
    for (qint64 size = 0; size < file.size(); ++size) {
        qint64 expected = 0;
        for (qint64 end : ends) {
            if (end <= size)
                expected = end;
        }
        growingmkv::WholeParts fresh;
        const QByteArray at = QByteArray::number(size);
        QVERIFY2(fresh.update(buffer, size) == expected, at.constData());
        QVERIFY2(!fresh.allCounts(), at.constData());
        QVERIFY2(growing.update(buffer, size) == expected, at.constData());
        QVERIFY2(!growing.allCounts(), at.constData());
    }
    QCOMPARE(growing.update(buffer, file.size()), qint64(file.size()));
    QCOMPARE(growing.allCounts(), whole);
    QCOMPARE(growing.isAllThere(), whole);
}

bool late(const QByteArray &bytes)
{
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    return startsLate(buffer);
}

} // namespace

class TestMatroskaStart : public QObject
{
    Q_OBJECT

private slots:
    void firstFramesBeforeTheCluster_data()
    {
        QTest::addColumn<QByteArray>("file");
        QTest::addColumn<bool>("late");
        // vvenc's: the first frame decoded is shown at 0.92 s, the 23
        // before it follow it.
        QTest::newRow("vvenc, 0.92 s") << matroska(920, {0, -920, -880, -840}) << true;
        QTest::newRow("in block groups") << matroska(920, {0, -920, -880}, 1000000, Blocks::Group) << true;
        QTest::newRow("cluster of unknown size") << matroska(920, {0, -920}, 1000000, Blocks::Simple, true) << true;
        QTest::newRow("ticks of 0.1 ms") << matroska(9200, {0, -9200, -8800}, 100000) << true;
        // The tick counts: 8200 ticks of 0.1 ms is 0.82 s (8.2 s in ms);
        // 110 ticks of 10 ms is 1.1 s (0.11 s in ms).
        QTest::newRow("ticks of 0.1 ms, first frame at 0.82 s") << matroska(9200, {0, -1000, -900}, 100000) << true;
        QTest::newRow("ticks of 10 ms, first frame at 1.1 s") << matroska(150, {0, -40, -20}, 10000000) << false;
        QTest::newRow("sound before the picture") << matroska(40, {0, -40}) << true;
        // Files mpv starts right: no frame before the cluster's time.
        QTest::newRow("in order") << matroska(0, {0, 40, 80, 120}) << false;
        QTest::newRow("B-frames after the first") << matroska(0, {0, 120, 40, 80}) << false;
        QTest::newRow("cut from a recording, at 10 s") << matroska(10000, {0, 40, 80}) << false;
        // Starts late, but past 1 s: mpv's start (9.98 s) is closer than 0.
        QTest::newRow("cut from a recording, frames before 9.98 s") << matroska(9980, {0, -40, -20}) << false;
        QTest::newRow("only later clusters' frames come first") << matroska(0, {0, 40}) << false;
    }
    void firstFramesBeforeTheCluster()
    {
        QFETCH(QByteArray, file);
        QFETCH(bool, late);
        QCOMPARE(::late(file), late);
    }

    // Clusters whose mark of unknown size mpv takes for a size
    // (Look::sizesMisread): of 1 to 3 bytes, where the file goes on past what
    // they would say. The segment's does no harm.
    void shortMarksOfUnknownSize()
    {
        const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
        const QByteArray info = element(0x1549A966, uintElement(0x2AD7B1, 1000000));
        const QByteArray frames = uintElement(0xE7, 0) + element(0xA3, blockBody(0)) + element(0xA3, blockBody(40));
        const QByteArray segment("\x18\x53\x80\x67", 4), cluster("\x1F\x43\xB6\x75", 4);
        const auto mark = [](int bytes) { return char(0xFF >> (bytes - 1)) + QByteArray(bytes - 1, '\xFF'); };
        const auto misread = [&](const QByteArray &ofSegment, const QByteArray &ofCluster, qsizetype more,
                                 const QByteArray &junk = {}) {
            QByteArray file = ebml + segment + ofSegment + junk + info + cluster + ofCluster + frames
                              + element(0xEC, QByteArray(more, '\0'));
            QBuffer buffer(&file);
            buffer.open(QIODevice::ReadOnly);
            return look(buffer).sizesMisread;
        };
        QVERIFY(misread(mark(1), mark(1), 200));
        QVERIFY(misread(mark(8), mark(1), 200));
        QVERIFY(misread(mark(8), mark(2), 20000));
        QVERIFY(misread(mark(8), mark(3), 3 << 20));
        // Bytes of nothing before the tracks: passed over, up to a point.
        QVERIFY(misread(mark(1), mark(1), 200, QByteArray(38, '\x0A')));
        QVERIFY(misread(mark(8), mark(1), 200, QByteArray(60000, '\0')));
        QVERIFY(!misread(mark(8), mark(1), 200, QByteArray(70000, '\0')));
        QVERIFY(!misread(mark(1), mark(8), 200));
        QVERIFY(!misread(mark(3), mark(8), 3 << 20));
        QVERIFY(!misread(mark(8), mark(8), 3 << 20));
        QVERIFY(!misread(mark(5), mark(4), 3 << 20));
        QVERIFY(!misread(mark(2), mark(2), 200));   // the file ends before the size they would be
        // The size of a whole cluster is no mark: 126 bytes in one byte.
        QVERIFY(!misread(mark(8), QByteArray("\xFE", 1), 200));
    }

    void notMatroska()
    {
        QVERIFY(!late(QByteArray()));
        QVERIFY(!late(QByteArray("RIFF\0\0\0\0WAVEfmt ", 16)));
        // Cut anywhere, it answers and doesn't read past the end.
        const QByteArray whole = matroska(920, {0, -920, -880});
        for (int n = 0; n < whole.size(); n += 7)
            late(whole.left(n));
        // A cluster's size that runs past the file.
        QByteArray bad = whole;
        bad.replace(QByteArray("\x1F\x43\xB6\x75", 4), QByteArray("\x1F\x43\xB6\x75\x08", 5));
        late(bad);
    }

    // A Matroska file still being written (GrowingMatroska.h): at each
    // length, mpv may read up to the end of the last top-level element that
    // is all there (the EBML header, the Segment's header, each element in
    // it), and in a cluster of no stated size (written live), up to the end
    // of its last whole frame. Not into a part still being written: mpv's
    // Matroska reader took the rest of one for damage, as it came, and
    // skipped to the next cluster.
    void growingFileWholeParts()
    {
        const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
        const QByteArray info = element(0x1549A966, uintElement(0x2AD7B1, 1000000));
        const QByteArray tracks = element(0x1654AE6B, element(0xAE, uintElement(0xD7, 1) + uintElement(0x83, 1)));
        const QByteArray first = element(0x1F43B675, uintElement(0xE7, 0) + element(0xA3, blockBody(0))
                                                         + element(0xA3, blockBody(40)));
        const QByteArray second = element(0x1F43B675, uintElement(0xE7, 1000) + element(0xA3, blockBody(0)));
        const QByteArray cues = element(0x1C53BB6B, QByteArray(20, '\x11'));
        const QByteArray voids = element(0xEC, QByteArray(6, '\0'));
        // A download of a whole file: each element's size stated. All of it
        // once whole, and allCounts().
        {
            const QList<QByteArray> parts{info, tracks, voids, first, second, cues};
            const QByteArray file = ebml + element(0x18538067, parts.join());
            QList<qint64> ends{ebml.size(), ebml.size() + 12};
            for (const QByteArray &p : parts)
                ends << ends.last() + p.size();
            checkWholeParts(file, ends, true);
        }
        // Written live: the Segment and a cluster of no stated size, then a
        // cluster of a size it states. Each frame of the open cluster on its
        // own, and the next cluster only whole; never allCounts(): its end
        // isn't known.
        {
            const QByteArray stamp = uintElement(0xE7, 0);
            const QByteArray a = element(0xA3, blockBody(0));
            const QByteArray b = element(0xA0, uintElement(0xFB, 0) + element(0xA1, blockBody(40)));
            const QByteArray file = ebml + openElement(0x18538067) + info + tracks + openElement(0x1F43B675) + stamp
                                    + a + b + second;
            QList<qint64> ends{ebml.size(), ebml.size() + 12};
            for (const QByteArray &p : {info, tracks, QByteArray(12, ' '), stamp, a, b, second})
                ends << ends.last() + p.size();
            checkWholeParts(file, ends, false);
        }
        // Not Matroska as it reads, past the first cluster: what came
        // before, then all of it (as mpv's own reader takes a file), however
        // it grows.
        {
            const QByteArray head = ebml + element(0x18538067, info + tracks + first + second);
            for (const QByteArray &junk : {QByteArray(16, '\0'),   // an ID can't start with a zero byte
                                           element(0x4282, "x"),     // not a top-level element
                                           ebml}) {                  // a second file's start
                QByteArray file = head;
                file.insert(ebml.size() + 12 + info.size() + tracks.size() + first.size(), junk);
                QBuffer buffer;
                buffer.setData(file);
                QVERIFY(buffer.open(QIODevice::ReadOnly));
                growingmkv::WholeParts parts;
                const qint64 whole = ebml.size() + 12 + info.size() + tracks.size() + first.size();
                QCOMPARE(parts.update(buffer, whole + junk.size()), whole);
                QVERIFY(parts.allCounts());
            }
            // A cluster that runs past the Segment's end.
            QByteArray file = head;
            file.replace(ebml.size() + 12 + info.size() + tracks.size() + 4, 8, vintSize(1000000));
            QBuffer buffer;
            buffer.setData(file);
            QVERIFY(buffer.open(QIODevice::ReadOnly));
            growingmkv::WholeParts parts;
            QCOMPARE(parts.update(buffer, file.size()), qint64(ebml.size() + 12 + info.size() + tracks.size()));
            QVERIFY(parts.allCounts());
            QVERIFY(!parts.isAllThere());
            // Not Matroska at all.
            buffer.close();
            buffer.setData(QByteArray("RIFF\0\0\0\0WAVEfmt ", 16));
            QVERIFY(buffer.open(QIODevice::ReadOnly));
            growingmkv::WholeParts wav;
            QCOMPARE(wav.update(buffer, 16), qint64(0));
            QVERIFY(wav.allCounts());
            QVERIFY(!wav.isAllThere());
        }
    }

    // Which files go through the stream: Matroska still being written (its
    // Segment states more than the file holds, and it was written to
    // within the last 30 s). Not a whole file, a live recording (a Segment
    // of no stated size: its end can't be told), one cut long ago, or
    // another format.
    void stillBeingWritten()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto file = [&](const QString &name, const QByteArray &bytes) {
            const QString path = dir.filePath(name);
            QFile out(path);
            if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size())
                return QString();
            return path;
        };
        const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
        const QByteArray body = element(0x1549A966, uintElement(0x2AD7B1, 1000000))
                                + element(0x1F43B675, uintElement(0xE7, 0) + element(0xA3, blockBody(0)));
        const QByteArray whole = ebml + element(0x18538067, body);
        const QByteArray voids = element(0xEC, QByteArray(6, '\0'));
        const QString cut = file(QStringLiteral("cut.mkv"), whole.left(whole.size() - 3));
        QVERIFY(growingmkv::isStillBeingWritten(cut));
        QVERIFY(growingmkv::isStillBeingWritten(
            file(QStringLiteral("void.webm"), ebml + voids + element(0x18538067, body).chopped(3))));
        QVERIFY(!growingmkv::isStillBeingWritten(file(QStringLiteral("whole.mkv"), whole)));
        QVERIFY(!growingmkv::isStillBeingWritten(file(QStringLiteral("live.mkv"), ebml + openElement(0x18538067) + body)));
        QVERIFY(!growingmkv::isStillBeingWritten(file(QStringLiteral("wav.mkv"), QByteArray("RIFF\0\0\0\0WAVEfmt ", 16))));
        QVERIFY(!growingmkv::isStillBeingWritten(file(QStringLiteral("header.mkv"), ebml.left(ebml.size() - 2))));
        QVERIFY(!growingmkv::isStillBeingWritten(dir.filePath(QStringLiteral("none.mkv"))));
        // The same cut file, last written a minute ago: a download that
        // stopped, or a copy cut short, read by mpv as any file.
        {
            QFile old(cut);
            QVERIFY(old.open(QIODevice::ReadWrite));
            QVERIFY(old.setFileTime(QDateTime::currentDateTime().addSecs(-60), QFileDevice::FileModificationTime));
        }
        QVERIFY(!growingmkv::isStillBeingWritten(cut));
    }

    // The stream that mpv reads a Matroska download through waits at the
    // end of what has come while the file still comes, and a seek of the
    // player's wakes it (growingmkv::wake()), each wake for one read:
    // - a seek's wake ends the read that waits, at once;
    // - a drop's wake (what mpv read ahead dropped before the seek), with
    //   no read waiting, ends the next read at once: the drop starts mpv's
    //   reader again at the end it had met, and that read held up the
    //   seek 3 s, until the file stood still (of #411's review, plant W2);
    // - the read after that waits again: a wake that stayed set ended
    //   every later read at the edge at once, as if the file had ended
    //   there (plant W4);
    // - a seek's wake with no read waiting leaves the next read waiting
    //   (the seek may run in what mpv holds, with no read of the file);
    // - unwake() takes back a drop's wake that no read has taken (a drop
    //   that didn't run, or its seek over), and one mpv core's wake
    //   reaches none of another's streams.
    // A read that waits is ended by a seek's wake once the check is made.
    // The file grows by a byte before each, never to a whole cluster: a
    // read there waits 3 s from then (growingmkv::kStillComingMs).
    void growingStreamWakesOneReadAtATime()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
        const QByteArray info = element(0x1549A966, uintElement(0x2AD7B1, 1000000));
        const QByteArray cluster
            = element(0x1F43B675, uintElement(0xE7, 0) + element(0xA3, blockBody(0) + QByteArray(2000, '\x33')));
        const QByteArray whole = ebml + element(0x18538067, info + cluster);
        qsizetype written = whole.size() - 1000;   // the cluster's first half
        const QString path = dir.filePath(QStringLiteral("download.mkv"));
        {
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(whole.left(written)), written);
        }
        const auto grow = [&] {
            QFile out(path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Append) || out.write(whole.mid(written, 1)) != 1)
                return false;
            ++written;
            return true;
        };
        QVERIFY(growingmkv::isStillBeingWritten(path));
        // Cores of their own (never dereferenced): mpv's handle is only a key.
        auto *const core = reinterpret_cast<mpv_handle *>(quintptr(0x5ee1));
        auto *const other = reinterpret_cast<mpv_handle *>(quintptr(0x5ee2));
        mpv_stream_cb_info stream{};
        QCOMPARE(growingmkv::openForTests(core, growingmkv::streamUrl(path), &stream), 0);
        const auto close = qScopeGuard([&stream] { stream.close_fn(stream.cookie); });
        // All that is whole, up to the cluster still being written.
        char buf[65536];
        QCOMPARE(stream.read_fn(stream.cookie, buf, sizeof buf), int64_t(whole.size() - cluster.size()));
        QCOMPARE(growingmkv::wakesLeft(core), 0);

        // A read at the edge on a thread of its own, as mpv's reader: whether
        // it waits `ms`, then a seek's wake ends it, at once and at that
        // end (0); its time to return.
        const auto waitsThenWakes = [&](int ms, qint64 *took) {
            std::atomic<int64_t> got{-2};
            QElapsedTimer clock;
            clock.start();
            std::thread reader([&] { got = stream.read_fn(stream.cookie, buf, sizeof buf); });
            QThread::msleep(ms);
            const bool waited = got.load() == -2;
            growingmkv::wake(core);
            reader.join();
            *took = clock.elapsed();
            return waited && got.load() == 0;
        };
        // A read the next one is; its time, and what it returned.
        const auto timedRead = [&](qint64 *took) {
            QElapsedTimer clock;
            clock.start();
            const int64_t got = stream.read_fn(stream.cookie, buf, sizeof buf);
            *took = clock.elapsed();
            return got;
        };
        qint64 took = 0;

        // A seek's wake ends the read that waits.
        QVERIFY(grow());
        QVERIFY2(waitsThenWakes(500, &took), qPrintable(QStringLiteral("returned after %1 ms").arg(took)));
        QVERIFY2(took < 1500, qPrintable(QString::number(took)));
        QCOMPARE(growingmkv::wakesLeft(core), 0);

        // A drop's wake with no read waiting: the next read ends at once.
        QVERIFY(grow());
        const int dropWakes = growingmkv::dropWakes();
        growingmkv::wake(core, true);
        QCOMPARE(growingmkv::dropWakes(), dropWakes + 1);
        QCOMPARE(growingmkv::wakesLeft(core), 1);
        QCOMPARE(growingmkv::wakesLeft(other), 0);
        QCOMPARE(timedRead(&took), int64_t(0));
        QVERIFY2(took < 1000, qPrintable(QStringLiteral("the read after a drop's wake took %1 ms").arg(took)));
        QCOMPARE(growingmkv::wakesLeft(core), 0);

        // That one only: the read after it waits again.
        QVERIFY(grow());
        QVERIFY2(waitsThenWakes(500, &took),
                 qPrintable(QStringLiteral("the read after the woken one returned within %1 ms").arg(took)));

        // A seek's wake with no read waiting: the next read waits.
        QVERIFY(grow());
        growingmkv::wake(core);
        QCOMPARE(growingmkv::wakesLeft(core), 0);
        QVERIFY2(waitsThenWakes(500, &took),
                 qPrintable(QStringLiteral("the read after a seek's wake returned within %1 ms").arg(took)));

        // A drop's wake taken back, or another core's: the next read waits.
        QVERIFY(grow());
        growingmkv::wake(core, true);
        growingmkv::unwake(core);
        QCOMPARE(growingmkv::wakesLeft(core), 0);
        growingmkv::wake(other, true);
        QCOMPARE(growingmkv::wakesLeft(core), 0);
        QVERIFY2(waitsThenWakes(500, &took),
                 qPrintable(QStringLiteral("the read after an undone wake returned within %1 ms").arg(took)));
        QCOMPARE(growingmkv::wakesLeft(), 0);
    }

    // The same stream reads an MPEG-TS recording ("vpgrowts", raw: all of
    // it as it is), but its end waits for more only once the stream has
    // seen the file grow since it opened, and from when the file grew, as
    // its drive dates it:
    // - just written as it opens, a read at its end returns at once
    //   (FFmpeg reads to a TS file's end as it opens it, for its length: a
    //   wait there made a fresh recording's first picture 2.9 s late);
    // - grown while nobody read it, its writing dated seconds ago, the
    //   reads take what came and its end at once (a recording stopped
    //   while mpv read none of it: the skip to its end waited there);
    // - grown, its date of writing unchanged (a share that keeps a file's
    //   details a while), it counts as grown now: the read at its end
    //   waits, until a seek's wake;
    // - grown just now, the same.
    void growingTsStreamWaitsOnlyOnceSeenToGrow()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("recording.ts"));
        const QByteArray packet = QByteArray("\x47\x1f\xff\x10", 4) + QByteArray(184, '\xff');
        const auto append = [&](int packets, const QDateTime &dated) {
            QFile out(path);
            if (!out.open(QIODevice::ReadWrite | QIODevice::Append) || out.write(packet.repeated(packets)) != packet.size() * packets)
                return false;
            return out.flush() && (!dated.isValid() || out.setFileTime(dated, QFileDevice::FileModificationTime));
        };
        QVERIFY(append(10, {}));
        QVERIFY(growingmkv::isTsStillBeingWritten(path));
        QVERIFY(growingmkv::isTsStreamUrl(growingmkv::tsStreamUrl(path)));
        QVERIFY(growingmkv::isStreamUrl(growingmkv::tsStreamUrl(path)));
        QVERIFY(!growingmkv::isTsStreamUrl(growingmkv::rawStreamUrl(path)));
        auto *const core = reinterpret_cast<mpv_handle *>(quintptr(0x5ee3));
        mpv_stream_cb_info stream{};
        QCOMPARE(growingmkv::openForTests(core, growingmkv::tsStreamUrl(path), &stream), 0);
        const auto close = qScopeGuard([&stream] { stream.close_fn(stream.cookie); });
        char buf[65536];
        QElapsedTimer clock;
        const auto readAll = [&](qint64 bytes) {
            for (qint64 got = 0; got < bytes;) {
                const int64_t n = stream.read_fn(stream.cookie, buf, sizeof buf);
                if (n <= 0)
                    return false;
                got += n;
            }
            return true;
        };

        // Written just now: all of it, then its end at once.
        QVERIFY(readAll(packet.size() * 10));
        clock.start();
        QCOMPARE(stream.read_fn(stream.cookie, buf, sizeof buf), int64_t(0));
        QVERIFY2(clock.elapsed() < 1000, qPrintable(QStringLiteral("the end took %1 ms").arg(clock.elapsed())));

        // Grown while nobody read it, dated 10 s ago.
        const QDateTime tenAgo = QDateTime::currentDateTime().addSecs(-10);
        QVERIFY(append(5, tenAgo));
        QVERIFY(readAll(packet.size() * 5));
        clock.restart();
        QCOMPARE(stream.read_fn(stream.cookie, buf, sizeof buf), int64_t(0));
        QVERIFY2(clock.elapsed() < 1000, qPrintable(QStringLiteral("the end took %1 ms").arg(clock.elapsed())));

        // A read at the end on a thread of its own, as mpv's reader: whether
        // it still waits after 500 ms, until a seek's wake.
        const auto waits = [&] {
            std::atomic<int64_t> got{-2};
            std::thread reader([&] { got = stream.read_fn(stream.cookie, buf, sizeof buf); });
            QThread::msleep(500);
            const bool waited = got.load() == -2;
            growingmkv::wake(core);
            reader.join();
            return waited && got.load() == 0;
        };
        // Grown, dated as before (10 s ago).
        QVERIFY(append(5, tenAgo));
        QVERIFY(readAll(packet.size() * 5));
        QVERIFY(waits());
        // Grown just now.
        QVERIFY(append(5, {}));
        QVERIFY(readAll(packet.size() * 5));
        QVERIFY(waits());
        QCOMPARE(growingmkv::wakesLeft(), 0);
    }

    void realFiles()
    {
        const QString vvc = kData + QStringLiteral("/../formats/samples/mkv_vvc_opus.mkv");
        QVERIFY2(QFile::exists(vvc), qPrintable(vvc));
        QVERIFY(startsLateFile(vvc));
        for (const char *name : {"hevc10_160x90.mkv", "crop_mkv_pixelcrop.mkv", "bars_size_change.mkv"}) {
            const QString path = kData + QLatin1Char('/') + QLatin1String(name);
            QVERIFY2(QFile::exists(path), name);
            QVERIFY2(!startsLateFile(path), name);
        }
        QVERIFY(!startsLateFile(kData + QStringLiteral("/no_such_file.mkv")));
    }

    void names()
    {
        for (const char *name : {"a.mkv", "a.MKV", "b.webm", "c.mka", "d.mk3d", "e.weba", "f.webmv", "g.webma"})
            QVERIFY2(isMatroskaFileName(QLatin1String(name)), name);
        for (const char *name : {"a.mp4", "b.mkv.part", "mkv"})
            QVERIFY2(!isMatroskaFileName(QLatin1String(name)), name);
    }
};

QTEST_GUILESS_MAIN(TestMatroskaStart)
#include "tst_matroska_start.moc"
