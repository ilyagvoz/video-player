// Where a Matroska file starts (src/player/MatroskaStart.h): the files that
// mpv would start late, at their first cluster's time, past frames shown
// before it, and only those. Made-up files in memory, and real ones: the
// VVC sample of tests/formats, whose first 0.92 s mpv skipped, and
// FFmpeg-made Matroska files of the test data, which start right. No
// display or libmpv: tests/formats plays the VVC file.

#include "player/MatroskaStart.h"

#include <QBuffer>
#include <QTest>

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
        for (const char *name : {"a.mkv", "a.MKV", "b.webm", "c.mka", "d.mk3d", "e.weba"})
            QVERIFY2(isMatroskaFileName(QLatin1String(name)), name);
        for (const char *name : {"a.mp4", "b.mkv.part", "mkv"})
            QVERIFY2(!isMatroskaFileName(QLatin1String(name)), name);
    }
};

QTEST_GUILESS_MAIN(TestMatroskaStart)
#include "tst_matroska_start.moc"
