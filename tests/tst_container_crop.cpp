// "Show only this part" as a file's container says it (src/player/
// ContainerCrop.h): the clean aperture of MP4 and QuickTime files, and the
// PixelCrop fields of Matroska files, read before mpv opens the file, and
// the settings that make mpv show that part alone. No display or libmpv:
// tst_player plays the same files headless, and tst_window_size shows them.
// And which files the same read calls copy-protected
// (Header::copyProtected; tst_mixed_folder opens some in the window).

#include "LockedClip.h"
#include "player/ContainerCrop.h"

#include <QBuffer>
#include <QDir>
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
    qint64 largest = 0;    // the most bytes one read took

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        const qint64 got = QBuffer::readData(data, maxSize);
        ++reads;
        furthest = qMax(furthest, pos() + qMax<qint64>(got, 0));
        largest = qMax(largest, got);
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


/// The MP4 of mp4() with a sound track of `soundTables` bytes of sample
/// tables before its video track, as an hour-long file with its sound
/// first has them; its movie box last (after `media` bytes) or first.
QByteArray mp4SoundFirst(const QByteArray &clapBody, int soundTables, int media, bool moovFirst)
{
    const QByteArray last = mp4(640, 480, clapBody);
    const QByteArray videoTrak = last.mid(20 + 108 + 8 + 108);   // after mvhd
    const QByteArray hdlr = box("hdlr", be32(0) + be32(0) + QByteArray("soun", 4) + QByteArray(12, '\0'));
    const QByteArray stbl = box("stbl", box("stsd", be32(0) + be32(0)) + box("stsz", QByteArray(soundTables, '\0')));
    const QByteArray soundTrak = box("trak", box("tkhd", QByteArray(84, '\0'))
                                                 + box("mdia", box("mdhd", QByteArray(24, '\0')) + hdlr
                                                                   + box("minf", box("smhd", QByteArray(8, '\0')) + stbl)));
    const QByteArray moov = box("moov", box("mvhd", QByteArray(100, '\0')) + soundTrak + videoTrak);
    const QByteArray mdat = box("mdat", QByteArray(media, '\0'));
    const QByteArray ftyp = last.left(20);
    return moovFirst ? ftyp + moov + mdat : ftyp + mdat + moov;
}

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
    return element(id, be32(v));
}

/// A Matroska file: a seek head, a segment information element with a
/// `title` bytes long title, a track list whose first track is subtitles
/// with a `subtitleHeader` bytes long header, then `soundTracks` sound
/// tracks, then a video track of 640x480 cut 60 lines top and bottom, then
/// `tagsAfterTracks` (a tags element the seek head names), then a cluster
/// of 200 KB. With `tagsInTracks` of 0 or more, the seek head names the
/// tags that many bytes into the track list instead, as a damaged one may.
QByteArray matroskaFile(int title, int subtitleHeader, bool tagsAfterTracks, int soundTracks = 0, int tagsInTracks = -1)
{
    const QByteArray ebml = element(0x1A45DFA3, element(0x4282, "matroska"));
    const QByteArray info = element(0x1549A966, uintElement(0x2AD7B1, 1000000) + element(0x7BA9, QByteArray(title, 't')));
    const QByteArray subtitles = element(0xAE, uintElement(0xD7, 1) + uintElement(0x83, 17) + element(0x86, "S_TEXT/ASS")
                                                   + element(0x63A2, QByteArray(subtitleHeader, ';')));
    const QByteArray video = element(0xAE, uintElement(0xD7, 2) + uintElement(0x83, 1) + element(0x86, "V_MPEG4/ISO/AVC")
                                               + element(0xE0, uintElement(0xB0, 640) + uintElement(0xBA, 480)
                                                                   + uintElement(0x54BB, 60) + uintElement(0x54AA, 60)));
    QByteArray sound;
    for (int i = 0; i < soundTracks; ++i) {
        sound += element(0xAE, uintElement(0xD7, quint32(3 + i)) + uintElement(0x83, 2) + element(0x86, "A_AAC")
                                   + element(0xE1, uintElement(0xB5, 48000) + uintElement(0x9F, 2)));
    }
    const QByteArray tracks = element(0x1654AE6B, subtitles + sound + video);
    const QByteArray tags = tagsAfterTracks ? element(0x1254C367, QByteArray(100, '\0')) : QByteArray();
    const QByteArray cluster = element(0x1F43B675, uintElement(0xE7, 0) + element(0xA3, QByteArray(200000, '\x55')));
    // The seek head, its size fixed: where the info, tracks and tags start.
    const auto seek = [](quint32 id, quint32 at) { return element(0x4DBB, element(0x53AB, be32(id)) + uintElement(0x53AC, at)); };
    const int seekHeadSize = element(0x114D9B74, seek(0, 0) + seek(0, 0) + seek(0, 0)).size();
    const quint32 infoAt = quint32(seekHeadSize), tracksAt = infoAt + quint32(info.size());
    const quint32 tagsAt = tagsInTracks >= 0 ? tracksAt + quint32(tagsInTracks) : tracksAt + quint32(tracks.size());
    const QByteArray seekHead = element(0x114D9B74, seek(0x1549A966, infoAt) + seek(0x1654AE6B, tracksAt)
                                                        + (tagsAfterTracks || tagsInTracks >= 0 ? seek(0x1254C367, tagsAt)
                                                                                                : seek(0xEC, 0)));
    return ebml + element(0x18538067, seekHead + info + tracks + tags + cluster);
}
QByteArray bytesOf(const char *name)
{
    QFile file(data(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool saysProtected(QByteArray bytes)
{
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return readMp4Header(buffer).copyProtected;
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
        for (const char *name : {"a.mp4", "a.MOV", "a.m4v", "a.qt", "a.3gp", "a.mkv", "a.webm", "a.mk3d", "a.webmv"})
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

    // A clip with nothing at its start (an empty edit first in every track):
    // how long that lasts, in the movie's time scale. Not where a track
    // starts at once, nor for a wait too short to see.
    void waitsAtTheStart()
    {
        const auto be64 = [](quint64 v) { return be32(quint32(v >> 32)) + be32(quint32(v)); };
        // One track with `edits` (its edit list's body; empty: no list), of
        // `frames` ms in all.
        const auto track = [](const char *kind, const QByteArray &edits, quint32 frames = 30000) {
            const QByteArray hdlr = box("hdlr", be32(0) + be32(0) + QByteArray(kind, 4) + QByteArray(12, '\0'));
            return box("trak", box("tkhd", QByteArray(84, '\0'))
                                   + (edits.isEmpty() ? QByteArray() : box("edts", box("elst", edits)))
                                   + box("mdia", box("mdhd", QByteArray(12, '\0') + be32(1000) + be32(frames) + be32(0))
                                                     + hdlr));
        };
        const auto edits = [](std::initializer_list<QByteArray> list) {
            QByteArray all = be32(0) + be32(quint32(list.size()));
            for (const QByteArray &e : list)
                all += e;
            return all;
        };
        const auto empty = [](quint32 lasts) { return be32(lasts) + be32(0xFFFFFFFF) + be32(0x10000); };
        const QByteArray shown = be32(30000) + be32(1024) + be32(0x10000);
        const auto startsAt = [](const QByteArray &tracks) {
            const QByteArray mvhd = box("mvhd", QByteArray(12, '\0') + be32(1000) + QByteArray(84, '\0'));
            QByteArray file = box("ftyp", QByteArray("isom\0\0\0\0isom", 12)) + box("moov", mvhd + tracks);
            QBuffer buffer(&file);
            buffer.open(QIODevice::ReadOnly);
            return readMp4Header(buffer).startsAt;
        };
        const QByteArray late = track("vide", edits({empty(4218), shown}));
        QCOMPARE(startsAt(late), 4.218);
        QCOMPARE(startsAt(late + track("soun", edits({empty(2762), shown}))), 2.762);
        QCOMPARE(startsAt(late + track("text", {})), 4.218);
        // Frames left out by the edit after it: its end would show too late.
        QCOMPARE(startsAt(track("vide", edits({empty(4218), shown}), 60000)), 0.0);
        QCOMPARE(startsAt(track("vide", edits({empty(4218), shown}), 30200)), 4.218);
        QCOMPARE(startsAt(track("vide", edits({empty(4218), be32(0) + shown.mid(4)}))), 4.218);   // "all the rest"
        QCOMPARE(startsAt(track("vide", edits({empty(4218), shown}), 0xFFFFFFFF)), 0.0);   // not known
        const QByteArray wide = be32(0x01000000) + be32(2) + be64(10000) + be64(~quint64(0)) + be32(0x10000)
                                + be64(30000) + be64(0) + be32(0x10000);
        QCOMPARE(startsAt(track("vide", wide)), 10.0);
        for (const QByteArray &tracks : {
                 track("vide", {}), track("vide", edits({shown})), track("vide", edits({empty(999), shown})),
                 track("vide", edits({shown, empty(4218)})), track("vide", edits({})), track("vide", be32(0)),
                 late + track("soun", {}), late + track("soun", edits({shown})), track("text", edits({empty(4218)}))})
            QCOMPARE(startsAt(tracks), 0.0);
        QCOMPARE(headerOf(data("clip_30s_sound_late.mp4")).startsAt, 0.0);      // its sound starts at once
        QCOMPARE(headerOf(data("clip_30s_sound_remuxed.mp4")).startsAt, 0.0);
    }

    // The headers are read in one or two large reads, not one per box or
    // element (on a slow network share each read waits for the server),
    // and nothing past what mpv reads as it opens the file: in an MP4 with
    // its movie box first, nothing of the media after the file's first
    // 8 KiB, so that on a share gone silent part-way the reader waits no
    // sooner than mpv would. (By readMp4Header(), as the player asks: with
    // the look for a copy protection.)
    void fewReads()
    {
        const QByteArray aperture = clap(640, 1, 360, 1, 0, 1, 0, 1);
        // Movie box first: within the first read, then past it.
        for (const int padding : {100, 40000, 300000}) {
            const QByteArray bytes = mp4MoovFirst(aperture, padding, 2000000);
            const qint64 moovEnd = 20 + 8 + padding + 8 + (mp4(640, 480, aperture).size() - 136);
            CountingFile file(bytes);
            const Crop crop = readMp4Header(file).crop;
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
            QCOMPARE(readMp4Header(file).crop.rect, QRect(0, 60, 640, 360));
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
            QCOMPARE(readMp4Header(file).crop.rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
        }
        // The clips, MP4 and Matroska, by cropOf() too.
        for (const char *name : {"crop_mp4_clap.mp4", "crop_mkv_pixelcrop.mkv", "clap_offcentre_320x240.mp4",
                                 "pixelcrop_uneven_320x240.mkv", "prores_1s.mov", "hevc10_160x90.mkv"}) {
            QFile f(data(name));
            QVERIFY(f.open(QIODevice::ReadOnly));
            CountingFile file(f.readAll());
            const bool matroska = QByteArray(name).endsWith(".mkv");
            const Crop crop = matroska ? readMatroska(file) : readMp4Header(file).crop;
            QCOMPARE(crop.isValid(), cropOf(data(name)).isValid());
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1: %2 reads").arg(name).arg(file.reads)));
        }
    }

    // Rarer layouts: one or two reads more at most, and nothing of the
    // media. An MP4 whose video track lies behind a large sound track (an
    // hour-long file with its sound first): the movie box is read whole,
    // up to 2 MiB, so the video track costs no read of its own; a larger
    // one is read 64 KiB at a time, never in one huge read.
    void rarerLayouts()
    {
        const QByteArray aperture = clap(640, 1, 360, 1, 0, 1, 0, 1);
        for (const bool moovFirst : {false, true}) {
            const QByteArray bytes = mp4SoundFirst(aperture, 800000, 3000000, moovFirst);
            const qint64 moovEnd = moovFirst ? bytes.size() - 3000008 : bytes.size();
            CountingFile file(bytes);
            QCOMPARE(readMp4Header(file).crop.rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= (moovFirst ? 2 : 3), qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
            QVERIFY2(file.furthest <= moovEnd,
                     qPrintable(QStringLiteral("read to %1, the movie box ends at %2").arg(file.furthest).arg(moovEnd)));
        }
        {
            CountingFile file(mp4SoundFirst(aperture, 3000000, 100000, false));
            QCOMPARE(readMp4Header(file).crop.rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.largest <= 64 * 1024, qPrintable(QStringLiteral("a read of %1 bytes").arg(file.largest)));
        }
        // Matroska whose track list runs past the first 8 KiB, behind a
        // large subtitle header: the rest of the track list, not the
        // cluster after it.
        {
            const QByteArray bytes = matroskaFile(10, 26000, false);
            const qint64 clusterAt = bytes.indexOf(QByteArray("\x1F\x43\xB6\x75", 4));
            CountingFile file(bytes);
            QCOMPARE(readMatroska(file).rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
            QVERIFY2(file.furthest <= clusterAt,
                     qPrintable(QStringLiteral("read to %1, the cluster starts at %2").arg(file.furthest).arg(clusterAt)));
        }
        // Whose track list starts past the first 8 KiB, behind a long
        // title: with an element named after it by the seek head, up to
        // there; without, up to 64 KiB, as mpv reads it next.
        for (const bool tags : {true, false}) {
            const QByteArray bytes = matroskaFile(20000, 100, tags);
            const qint64 clusterAt = bytes.indexOf(QByteArray("\x1F\x43\xB6\x75", 4));
            CountingFile file(bytes);
            QCOMPARE(readMatroska(file).rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("%1 reads").arg(file.reads)));
            if (tags) {
                QVERIFY2(file.furthest <= clusterAt,
                         qPrintable(QStringLiteral("read to %1, the cluster starts at %2").arg(file.furthest).arg(clusterAt)));
            }
            QVERIFY(file.largest <= 64 * 1024 + 12);
        }
        // A damaged seek head that names an element inside the track list,
        // before 100 sound tracks and the video: the track list is still
        // read to its end, in as few reads as without the seek head's
        // bound, not one read for each of its elements.
        for (const int into : {1, 40, 3000}) {
            CountingFile file(matroskaFile(10, 100, false, 100, into));
            QCOMPARE(readMatroska(file).rect, QRect(0, 60, 640, 360));
            QVERIFY2(file.reads <= 2, qPrintable(QStringLiteral("named %1 bytes in: %2 reads").arg(into).arg(file.reads)));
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
        QCOMPARE(readMp4Header(file).crop.rect, QRect(0, 60, 640, 360));
    }

    // Every picture and sound track is locked, as streaming services,
    // iTunes and Audible do it: said to be copy-protected. (Stand-ins:
    // LockedClip.h.)
    void copyProtectedFiles_data()
    {
        QTest::addColumn<QByteArray>("file");
        const QByteArray film = bytesOf("clip_30s_sound.mp4"), song = bytesOf("tone.m4a");
        QVERIFY(!film.isEmpty() && !song.isEmpty());
        const auto cenc = [](const QByteArray &kind, const QByteArray &entry) { return lockedclip::streaming(kind, entry); };
        QTest::newRow("streaming film") << lockedclip::make(film, {cenc, lockedclip::records()});
        QTest::newRow("streaming song") << lockedclip::make(song, {cenc, lockedclip::records()});
        // In fragments, the first of them not locked.
        QTest::newRow("streaming film in fragments")
            << lockedclip::make(film, {cenc, {}, {}, box("moof", box("traf", {})) + box("mdat", {})
                                                         + box("moof", box("traf", box("senc", be32(0) + be32(0))))});
        // One start value for all samples: its pictures' records are there.
        QTest::newRow("streaming film, one start value")
            << lockedclip::make(film, {[](const QByteArray &kind, const QByteArray &entry) {
                                           return lockedclip::streaming(kind, entry, 1, 0);
                                       },
                                       {}, {}, box("moof", box("traf", box("senc", be32(0) + be32(0))))});
        // Its chapters' pictures aren't locked.
        const QByteArray stsd = box("stsd", be32(0) + be32(1) + box("jpeg", QByteArray(78, '\0')));
        const QByteArray chapters = box("trak", box("tkhd", QByteArray(12, '\0') + be32(9) + QByteArray(68, '\0'))
                                                    + box("mdia", box("hdlr", be32(0) + be32(0) + "vide" + be32(0))
                                                                + box("minf", box("stbl", stsd))));
        QTest::newRow("iTunes film")
            << lockedclip::make(film, {lockedclip::iTunes, {}, chapters, {}, true, box("tref", box("chap", be32(8) + be32(9)))});
        QTest::newRow("iTunes song") << lockedclip::make(song, {lockedclip::iTunes});
        // As in a film in fragments: its movie box lists no pieces of sound.
        const qsizetype pieces = song.indexOf("stsz") + 12;   // how many it lists
        QTest::newRow("song with no pieces listed")
            << lockedclip::make(QByteArray(song).replace(pieces, 4, be32(0)), {lockedclip::iTunes, {}, {}, {}, false});
        QTest::newRow("Audible book") << lockedclip::make(song, {[](const QByteArray &, const QByteArray &entry) {
            return lockedclip::renamed(entry, "aavd");
        }});
    }

    void copyProtectedFiles()
    {
        QFETCH(QByteArray, file);
        QVERIFY(saysProtected(file));
        // Cut off anywhere: not sure any more, and no read past the end.
        for (qsizetype n = 0; n < file.size(); n += 997)
            saysProtected(file.left(n));
    }

    // Files that play, or of which something does, are never called
    // copy-protected, whatever traces of a protection they carry.
    void filesThatPlayAreNotCopyProtected_data()
    {
        QTest::addColumn<QByteArray>("file");
        const QByteArray film = bytesOf("clip_30s_sound.mp4"), song = bytesOf("tone.m4a");
        const QByteArray noSound = bytesOf("clip_30s.mp4");
        QVERIFY(!film.isEmpty() && !song.isEmpty() && !noSound.isEmpty() && !noSound.contains("soun"));
        const auto cenc = [](const QByteArray &kind, const QByteArray &entry) { return lockedclip::streaming(kind, entry); };
        QTest::newRow("the film the others are made from") << lockedclip::make(film, {{}, {}, {}, {}, false});
        QTest::newRow("a key's box left in an unlocked film")
            << lockedclip::make(film, {{}, {}, box("pssh", QByteArray(24, '\1')), {}, false});
        QTest::newRow("a description that says: not encrypted")
            << lockedclip::make(noSound, {[](const QByteArray &kind, const QByteArray &entry) {
                                           return lockedclip::streaming(kind, entry, 0);
                                       },
                                       lockedclip::records(), {}, {}, false});
        for (const char *only : {"vide", "soun"}) {
            for (const auto &lock : {std::function(cenc), std::function(lockedclip::iTunes)}) {
                QTest::addRow("only its %s track locked, %s", only, lock("vide", box("avc1", {})).mid(4, 4).constData())
                    << lockedclip::make(film, {[only, lock](const QByteArray &kind, const QByteArray &entry) {
                                                   return kind == only ? lock(kind, entry) : entry;
                                               },
                                               lockedclip::records()});
            }
        }
        QTest::newRow("some parts of each track not locked")
            << lockedclip::make(film, {[cenc](const QByteArray &kind, const QByteArray &entry) {
                                           return cenc(kind, entry) + entry;
                                       },
                                       lockedclip::records()});
        // Unlocked, the old description kept: what is there plays.
        QTest::newRow("unlocked streaming film, no records") << lockedclip::make(noSound, {cenc, {}, {}, {}, false});
        // The same where all samples share one start value: records or none,
        // nothing else tells it from a locked one.
        const auto oneStart = [](const QByteArray &kind, const QByteArray &entry) {
            return lockedclip::streaming(kind, entry, 1, 0);
        };
        const QByteArray fragments = box("moof", box("traf", {})) + box("mdat", {}) + box("moof", box("traf", {}));
        QTest::newRow("unlocked streaming film, one start value, no records")
            << lockedclip::make(noSound, {oneStart, {}, {}, {}, false});
        QTest::newRow("unlocked streaming film in fragments, one start value, no records")
            << lockedclip::make(noSound, {oneStart, {}, {}, fragments, false});
        // Its movie box lists no pieces of sound.
        const qsizetype listed = song.indexOf("stsz") + 12;   // how many
        QTest::newRow("unlocked streaming song in fragments, one start value, no records")
            << lockedclip::make(QByteArray(song).replace(listed, 4, be32(0)), {oneStart, {}, {}, fragments, false});
        QTest::newRow("unlocked streaming film, records kept")
            << lockedclip::make(film, {cenc, lockedclip::records(), {}, {}, false});
        QTest::newRow("unlocked iTunes song") << lockedclip::make(song, {lockedclip::iTunes, {}, {}, {}, false});
        // 20 pieces of sound: a second's part.
        QTest::newRow("unlocked iTunes song, a short one")
            << lockedclip::make(QByteArray(song).replace(listed, 4, be32(20)), {lockedclip::iTunes, {}, {}, {}, false});
        // Motion JPEG with its sound locked. The chapters are another track's.
        QTest::newRow("only its sound locked, its pictures JPEG")
            << lockedclip::make(film, {[](const QByteArray &kind, const QByteArray &entry) {
                                           return kind == "vide" ? lockedclip::renamed(entry, "jpeg")
                                                                 : lockedclip::iTunes(kind, entry);
                                       },
                                       {}, {}, {}, true, box("tref", box("chap", be32(9)))});
    }

    void filesThatPlayAreNotCopyProtected()
    {
        QFETCH(QByteArray, file);
        QVERIFY(!saysProtected(file));
    }

    // Nor is any of the tests' own films and songs.
    void noSampleIsCopyProtected()
    {
        int seen = 0;
        const QDir samples(kData);
        for (const QString &name : samples.entryList(QDir::Files)) {
            if (mayBeCopyProtected(name)) {
                ++seen;
                QVERIFY2(!headerOf(samples.filePath(name)).copyProtected, qPrintable(name));
            }
        }
        QVERIFY(seen > 20);
        for (const char *name : {"a.mp4", "a.M4V", "a.m4a", "a.m4p", "a.m4b", "a.aax", "a.mov"})
            QVERIFY2(mayBeCopyProtected(QLatin1String(name)), name);
        for (const char *name : {"a.mkv", "a.mp3", "a.vob", "mp4"})
            QVERIFY2(!mayBeCopyProtected(QLatin1String(name)), name);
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
