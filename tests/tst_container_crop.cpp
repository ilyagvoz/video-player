// "Show only this part" as a file's container says it (src/player/
// ContainerCrop.h): the clean aperture of MP4 and QuickTime files, and the
// PixelCrop fields of Matroska files, read before mpv opens the file, and
// the settings that make mpv show that part alone. No display or libmpv:
// tst_player plays the same files headless, and tst_window_size shows them.

#include "player/ContainerCrop.h"

#include <QBuffer>
#include <QFile>
#include <QTest>

using namespace containercrop;

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const char *name)
{
    return kData + QLatin1Char('/') + QLatin1String(name);
}

QByteArray be32(quint32 v)
{
    QByteArray b(4, '\0');
    for (int i = 0; i < 4; ++i)
        b[i] = char(v >> (24 - 8 * i));
    return b;
}

QByteArray box(const char *type, const QByteArray &body)
{
    return be32(quint32(8 + body.size())) + QByteArray(type, 4) + body;
}

/// An MP4 with one video track of `w`x`h` whose sample entry holds
/// `clap` (a clean aperture box's body) when given.
QByteArray mp4(int w, int h, const QByteArray &clap, const char *handler = "vide")
{
    QByteArray entryFields(78, '\0');
    entryFields[6 + 1] = 1;   // data reference index
    entryFields[24] = char(w >> 8);
    entryFields[25] = char(w);
    entryFields[26] = char(h >> 8);
    entryFields[27] = char(h);
    QByteArray children = box("avcC", QByteArray(8, '\1'));
    if (!clap.isEmpty())
        children += box("clap", clap);
    children += box("pasp", be32(1) + be32(1));
    const QByteArray entry = box("avc1", entryFields + children);
    const QByteArray stsd = box("stsd", be32(0) + be32(1) + entry);
    const QByteArray hdlr = box("hdlr", be32(0) + be32(0) + QByteArray(handler, 4) + QByteArray(12, '\0'));
    const QByteArray mdia = box("mdia", box("mdhd", QByteArray(24, '\0')) + hdlr
                                            + box("minf", box("vmhd", QByteArray(12, '\0')) + box("stbl", stsd)));
    const QByteArray trak = box("trak", box("tkhd", QByteArray(84, '\0')) + mdia);
    return box("ftyp", QByteArray("isom\0\0\0\0isom", 12)) + box("mdat", QByteArray(100, '\0'))
           + box("moov", box("mvhd", QByteArray(100, '\0')) + trak);
}

QByteArray clap(qint32 wN, quint32 wD, qint32 hN, quint32 hD, qint32 xN, quint32 xD, qint32 yN, quint32 yD)
{
    return be32(quint32(wN)) + be32(wD) + be32(quint32(hN)) + be32(hD) + be32(quint32(xN)) + be32(xD)
           + be32(quint32(yN)) + be32(yD);
}

Crop readBytes(QByteArray bytes, bool matroska = false)
{
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return matroska ? readMatroska(buffer) : readMp4(buffer);
}

/// A file that counts the reads asked of it, as a network share would
/// answer each with a round trip to its server, and the furthest byte read.
class CountingFile : public QBuffer
{
public:
    explicit CountingFile(QByteArray bytes) : m_bytes(std::move(bytes))
    {
        setBuffer(&m_bytes);
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    }
    int reads = 0;
    qint64 furthest = 0;   // one past the last byte read

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 got = QBuffer::readData(data, maxSize);
        ++reads;
        furthest = qMax(furthest, pos() + qMax<qint64>(got, 0));
        return got;
    }

private:
    QByteArray m_bytes;
};

/// The MP4 of mp4() with its movie box first, its media last, as
/// "faststart" files have them: `moovPadding` bytes of a free box in the
/// movie box before its track, `media` bytes of media after it.
QByteArray mp4MoovFirst(const QByteArray &clapBody, int moovPadding, int media)
{
    const QByteArray last = mp4(640, 480, clapBody);
    // mp4(): ftyp (20), mdat (108), then moov.
    const QByteArray ftyp = last.left(20);
    QByteArray moovBody = last.mid(20 + 108 + 8);
    moovBody.prepend(box("free", QByteArray(moovPadding, '\0')));
    return ftyp + box("moov", moovBody) + box("mdat", QByteArray(media, '\0'));
}

} // namespace

class TestContainerCrop : public QObject
{
    Q_OBJECT

private slots:
    // The test clips (tests/data/README.md) as the files' own makers wrote
    // them: MP4Box's clean aperture, mkvmerge's --cropping.
    void readsTheClips_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<QRect>("rect");
        QTest::newRow("MP4 clean aperture, centred") << "crop_mp4_clap.mp4" << QSize(640, 480) << QRect(0, 60, 640, 360);
        QTest::newRow("MKV PixelCrop 60 top and bottom") << "crop_mkv_pixelcrop.mkv" << QSize(640, 480)
                                                         << QRect(0, 60, 640, 360);
        QTest::newRow("MP4 clean aperture, solid colour") << "color_640x480_clap352.mp4" << QSize(640, 480)
                                                          << QRect(0, 64, 640, 352);
        QTest::newRow("MKV PixelCrop, solid colour") << "color_640x480_pixelcrop352.mkv" << QSize(640, 480)
                                                     << QRect(0, 64, 640, 352);
        // Half the frame across and down, its centre moved 40 right and 30
        // down from the frame's.
        QTest::newRow("MP4 clean aperture off the centre") << "clap_offcentre_320x240.mp4" << QSize(320, 240)
                                                           << QRect(120, 90, 160, 120);
        // Left 10, top 20, right 30, bottom 40.
        QTest::newRow("MKV PixelCrop, four sides") << "pixelcrop_uneven_320x240.mkv" << QSize(320, 240)
                                                   << QRect(10, 20, 280, 180);
    }

    void readsTheClips()
    {
        QFETCH(QString, file);
        QFETCH(QSize, frame);
        QFETCH(QRect, rect);
        const QString path = kData + QLatin1Char('/') + file;
        QVERIFY(mayHaveCrop(path));
        const Crop crop = cropOf(path);
        QVERIFY(crop.isValid());
        QCOMPARE(crop.frame, frame);
        QCOMPARE(crop.rect, rect);
    }

    // Files with no crop in their container, or none that cuts anything,
    // are played as they are: no settings of their own.
    void noCropWhereNoneIsSaid_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("MP4") << "color_160x90.mp4";
        QTest::newRow("MP4 whose stream crops itself (804 of 816 lines)") << "color_1920x804.mp4";
        QTest::newRow("QuickTime ProRes") << "prores_1s.mov";
        QTest::newRow("QuickTime HLG") << "hdr_hlg.mov";
        QTest::newRow("Matroska HEVC") << "hevc10_160x90.mkv";
        QTest::newRow("MP4 sound with cover art") << "tone_cover.m4a";
        QTest::newRow("not media") << "not_media.txt";
    }

    void noCropWhereNoneIsSaid()
    {
        QFETCH(QString, file);
        const Crop crop = cropOf(kData + QLatin1Char('/') + file);
        QVERIFY(!crop.isValid());
        QVERIFY(filterFor(crop).isEmpty());
        QVERIFY(videoCropFor(crop).isEmpty());
    }

    void mayHaveCropByName()
    {
        for (const char *name : {"a.mp4", "a.MOV", "a.m4v", "a.qt", "a.3gp", "a.mkv", "a.webm", "a.mk3d"})
            QVERIFY2(mayHaveCrop(QLatin1String(name)), name);
        for (const char *name : {"a.avi", "a.ts", "a.mp3", "a.m4a", "a.flac", "a", "mp4"})
            QVERIFY2(!mayHaveCrop(QLatin1String(name)), name);
    }

    // The clean aperture's arithmetic, as FFmpeg's mov reader does it, and
    // what isn't a crop: the whole frame, a damaged box, another track.
    void cleanApertureBoxes()
    {
        // Centred: 1920x1080 inside 1920x1088.
        Crop c = readBytes(mp4(1920, 1088, clap(1920, 1, 1080, 1, 0, 1, 0, 1)));
        QVERIFY(c.isValid());
        QCOMPARE(c.rect, QRect(0, 4, 1920, 1080));
        // Fractions, and an offset to the right and up.
        c = readBytes(mp4(720, 576, clap(1404, 2, 5640, 10, 4, 2, -2, 1)));
        QCOMPARE(c.rect, QRect(11, 4, 702, 564));
        // Edges cut to whole pixels as FFmpeg cuts them: an odd margin
        // leaves its spare pixel on the right, half a pixel past the edge
        // is still in.
        QCOMPARE(readBytes(mp4(721, 480, clap(720, 1, 360, 1, 0, 1, 0, 1))).rect, QRect(0, 60, 720, 360));
        QCOMPARE(readBytes(mp4(720, 480, clap(1439, 2, 360, 1, 0, 1, 0, 1))).rect, QRect(0, 60, 719, 360));
        QCOMPARE(readBytes(mp4(640, 480, clap(640, 1, 360, 1, -1, 2, 0, 1))).rect, QRect(0, 60, 639, 360));
        // A negative denominator is broken, as FFmpeg takes it.
        QVERIFY(!readBytes(mp4(640, 480, clap(640, 1, 360, 1, 0, quint32(0x80000000), 0, 1))).isValid());
        // The whole frame: nothing to cut.
        QVERIFY(!readBytes(mp4(640, 480, clap(640, 1, 480, 1, 0, 1, 0, 1))).isValid());
        // No clap box.
        QVERIFY(!readBytes(mp4(640, 480, {})).isValid());
        // Out of the frame, zero denominators, a zero or negative size.
        QVERIFY(!readBytes(mp4(640, 480, clap(640, 1, 360, 1, 10, 1, 0, 1))).isValid());
        QVERIFY(!readBytes(mp4(640, 480, clap(640, 0, 360, 1, 0, 1, 0, 1))).isValid());
        QVERIFY(!readBytes(mp4(640, 480, clap(0, 1, 360, 1, 0, 1, 0, 1))).isValid());
        QVERIFY(!readBytes(mp4(640, 480, clap(-640, 1, 360, 1, 0, 1, 0, 1))).isValid());
        // A sound track's sample entry is not looked at.
        QVERIFY(!readBytes(mp4(640, 480, clap(640, 1, 360, 1, 0, 1, 0, 1), "soun")).isValid());
        // Cut short anywhere: no crop, and no read past the end.
        const QByteArray whole = mp4(640, 480, clap(640, 1, 360, 1, 0, 1, 0, 1));
        QVERIFY(readBytes(whole).isValid());
        for (int n = 0; n < whole.size(); n += 7)
            QVERIFY(!readBytes(whole.left(n)).isValid());
    }

    // Damaged Matroska files: cut short anywhere, no crop and no hang.
    void damagedMatroska()
    {
        QFile file(data("crop_mkv_pixelcrop.mkv"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray whole = file.readAll();
        QVERIFY(readBytes(whole, true).isValid());
        int found = 0;
        for (int n = 0; n < whole.size(); n += 13) {
            const Crop c = readBytes(whole.left(n), true);
            if (c.isValid()) {
                QCOMPARE(c.rect, QRect(0, 60, 640, 360));   // the tracks were all there
                ++found;
            }
        }
        QVERIFY(found > 0);
        QVERIFY(!readBytes(QByteArray("\x1A\x45\xDF\xA3\xFF\xFF\xFF", 7), true).isValid());
        QVERIFY(!readBytes(QByteArray(64, '\xFF'), true).isValid());
    }

    // The headers are read in one or two large reads, not one per box or
    // element (on a slow network share each read waits for the server),
    // and nothing past what mpv reads as it opens the file: in an MP4 with
    // its movie box first, nothing of the media after the file's first
    // 8 KiB, so that on a share gone silent part-way the reader waits no
    // sooner than mpv would.
    void fewReads()
    {
        const QByteArray aperture = clap(640, 1, 360, 1, 0, 1, 0, 1);
        // Movie box first: within the first read, then past it.
        for (const int padding : {100, 40000, 300000}) {
            const QByteArray bytes = mp4MoovFirst(aperture, padding, 2000000);
            const qint64 moovEnd = 20 + 8 + padding + 8 + (mp4(640, 480, aperture).size() - 136);
            CountingFile file(bytes);
            const Crop crop = readMp4(file);
            QCOMPARE(crop.rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
            QVERIFY2(file.furthest <= qMax<qint64>(8192, moovEnd),
                     qPrintable(QStringLiteral("read to %1, the movie box ends at %2").arg(file.furthest).arg(moovEnd)));
        }
        // Movie box past the first read, behind a large free box, media
        // after it: the movie box is read, nothing of the media.
        {
            QByteArray bytes = mp4MoovFirst(aperture, 100, 2000000);
            bytes.insert(20, box("free", QByteArray(16000, '\0')));
            const qint64 moovEnd = 20 + 16008 + 8 + 108 + (mp4(640, 480, aperture).size() - 136);
            CountingFile file(bytes);
            QCOMPARE(readMp4(file).rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 3, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
            QVERIFY2(file.furthest <= moovEnd,
                     qPrintable(QStringLiteral("read to %1, the movie box ends at %2").arg(file.furthest).arg(moovEnd)));
        }
        // Movie box last, after 3 MB of media: the file's start, then the
        // movie box.
        {
            QByteArray bytes = mp4(640, 480, aperture);
            bytes.replace(20, 108, box("mdat", QByteArray(3000000, '\0')));
            CountingFile file(bytes);
            QCOMPARE(readMp4(file).rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
        }
        // The clips, MP4 and Matroska, by cropOf() too.
        for (const char *name : {"crop_mp4_clap.mp4", "crop_mkv_pixelcrop.mkv", "clap_offcentre_320x240.mp4",
                                 "pixelcrop_uneven_320x240.mkv", "prores_1s.mov", "hevc10_160x90.mkv"}) {
            QFile f(data(name));
            QVERIFY(f.open(QIODevice::ReadOnly));
            CountingFile file(f.readAll());
            const bool matroska = QByteArray(name).endsWith(".mkv");
            const Crop crop = matroska ? readMatroska(file) : readMp4(file);
            QCOMPARE(crop.isValid(), cropOf(data(name)).isValid());
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1: %2 reads").arg(name).arg(file.reads)));
        }
    }

    // A movie box whose track lies past more than the reader keeps in
    // memory (4 MiB) of boxes it walks over: still found.
    void longWalk()
    {
        QByteArray last = mp4(640, 480, clap(640, 1, 360, 1, 0, 1, 0, 1));
        QByteArray moovBody = last.mid(20 + 108 + 8);
        QByteArray frees;
        for (int i = 0; i < 120; ++i)
            frees += box("free", QByteArray(50000, '\0'));
        moovBody.prepend(frees);
        CountingFile file(last.left(20) + box("moov", moovBody) + box("mdat", QByteArray(1000, '\0')));
        QCOMPARE(readMp4(file).rect, QRect(0, 60, 640, 360));
    }

    // What mpv is told for a crop: cut the part out of each frame, exact to
    // the pixel, then show all of what is left.
    void mpvSettings()
    {
        Crop crop;
        crop.frame = QSize(640, 480);
        crop.rect = QRect(10, 61, 600, 357);
        QCOMPARE(filterFor(crop), QStringLiteral("lavfi-crop=w=[min(600,iw)]:h=[min(357,ih)]:x=10:y=61:exact=1"));
        QCOMPARE(videoCropFor(crop), QStringLiteral("600x357+0+0"));
        crop.rect = QRect(0, 0, 640, 480);   // the whole frame
        QVERIFY(!crop.isValid());
        QVERIFY(filterFor(crop).isEmpty());
        crop.rect = QRect(0, 0, 640, 481);   // past the frame
        QVERIFY(!crop.isValid());
    }
};

QTEST_GUILESS_MAIN(TestContainerCrop)
#include "tst_container_crop.moc"
