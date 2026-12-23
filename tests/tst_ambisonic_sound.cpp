// Sound that turns with the view, made ordinary stereo (src/player/
// AmbisonicSound.h): what a file's own words for its channels are changed
// to, and mpv's filter that mixes them. Made-up headers in memory, and the
// samples of tests/data/make_ambisonic_sound.py. No display or libmpv:
// tst_player plays the samples and measures both sides.

#include "player/AmbisonicSound.h"
#include "player/ContainerCrop.h"

#include <QBuffer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>
#include <QtEndian>

using namespace ambisonic;

namespace {

QString sample(const char *name) { return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name); }

QByteArray be(quint32 v, int bytes)
{
    QByteArray b;
    for (int i = bytes - 1; i >= 0; --i)
        b += char(v >> (8 * i) & 0xff);
    return b;
}

QByteArray box(const char *type, const QByteArray &body) { return be(quint32(body.size()) + 8, 4) + type + body; }

/// "OpusHead": `streams` of which `pairs` are stereo, then the table or matrix.
QByteArray opusHead(int channels, int family, int streams, int pairs, const QByteArray &table)
{
    QByteArray b("OpusHead");
    b += char(1);
    b += char(channels);
    b += QByteArray(8, '\0');   // the samples to skip, the rate, the gain
    b += char(family);
    b += char(streams);
    b += char(pairs);
    return b + table;
}

QByteArray counted(int n)
{
    QByteArray b;
    for (int i = 0; i < n; ++i)
        b += char(i);
    return b;
}

QByteArray family2(int channels) { return opusHead(channels, 2, channels, 0, counted(channels)); }

/// A demixing matrix, column after column, of parts of 1.
QByteArray matrix(const QList<double> &parts)
{
    QByteArray b;
    for (const double part : parts) {
        const auto v = quint16(qint16(part * 32768));
        b += char(v & 0xff);
        b += char(v >> 8);
    }
    return b;
}

/// Google's box, for channels of these numbers.
QByteArray sa3d(const QList<int> &map, int version = 0, int kind = 0, int order = 0, int scale = 0)
{
    QByteArray b = be(version, 1) + be(kind, 1) + be(1, 4) + be(order, 1) + be(scale, 1) + be(quint32(map.size()), 4);
    for (const int channel : map)
        b += be(quint32(channel), 4);
    return box("SA3D", b);
}

/// A sound sample entry of an MP4, `extra` after its fields.
QByteArray entry(const char *format, int channels, const QByteArray &extra)
{
    return box(format, QByteArray(6, '\0') + be(1, 2) + QByteArray(8, '\0') + be(quint32(channels), 2) + be(16, 2)
                           + QByteArray(4, '\0') + be(48000u << 16, 4) + extra);
}

/// `edits` as text: "place:bytes in hex".
QString said(const QList<Edit> &edits)
{
    QStringList words;
    for (const Edit &e : edits)
        words += QStringLiteral("%1:%2").arg(e.at).arg(QString::fromLatin1(e.bytes.toHex()));
    return words.join(QLatin1Char(' '));
}

QString filterOf(const Sound &sound)
{
    return sound.tracks.size() == 1 ? QString::fromLatin1(sound.tracks.first().filter) : QString();
}

const char kFirstOrder[] = "lavfi=[pan=stereo|c0=0.5000*c0+0.5000*c1|c1=0.5000*c0-0.5000*c1]";

} // namespace

class TestAmbisonicSound : public QObject
{
    Q_OBJECT

private slots:
    void opusFamily2_data()
    {
        QTest::addColumn<int>("channels");
        QTest::addColumn<QString>("filter");
        const QString field = QStringLiteral("lavfi=[pan=stereo|c0=0.5000*c0+0.5000*c1%1|c1=0.5000*c0-0.5000*c1%2]");
        QTest::newRow("all of it, no sides") << 1 << QStringLiteral("lavfi=[pan=stereo|c0=0.7071*c0|c1=0.7071*c0]");
        QTest::newRow("no number of an order") << 2 << QString();
        QTest::newRow("first order") << 4 << field.arg(QString(), QString());
        QTest::newRow("no number of an order, 5") << 5 << QString();
        QTest::newRow("first order and a pair")
            << 6 << field.arg(QStringLiteral("+0.7071*c4"), QStringLiteral("+0.7071*c5"));
        QTest::newRow("second order") << 9 << field.arg(QString(), QString());
        QTest::newRow("third order and a pair")
            << 18 << field.arg(QStringLiteral("+0.7071*c16"), QStringLiteral("+0.7071*c17"));
        QTest::newRow("more than mpv takes") << 81 << QString();
    }

    void opusFamily2()
    {
        QFETCH(int, channels);
        QFETCH(QString, filter);
        const Sound sound = soundOf({Setup{7, 1000, family2(channels)}});
        QCOMPARE(filterOf(sound), filter);
        QCOMPARE(sound.isEmpty(), filter.isEmpty());
        // One byte: the family.
        QCOMPARE(said(sound.edits), filter.isEmpty() ? QString() : QStringLiteral("1018:ff"));
    }

    // Family 3: its decoded channels as they are, and its matrix taken into
    // the mix.
    void opusFamily3()
    {
        // W and Y swapped, Z and X left out; four decoded channels.
        const QByteArray m = matrix({0, .5, 0, 0, .5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        const Sound sound = soundOf({Setup{1, 100, opusHead(4, 3, 2, 2, m)}});
        QCOMPARE(filterOf(sound),
                 QStringLiteral("lavfi=[pan=stereo|c0=0.2500*c0+0.2500*c1|c1=-0.2500*c0+0.2500*c1]"));
        QCOMPARE(said(sound.edits), QStringLiteral("109:04 118:ff 121:00010203"));
        // A matrix cut short.
        QVERIFY(soundOf({Setup{1, 100, opusHead(4, 3, 2, 2, m.left(31))}}).isEmpty());
        // Nothing for one side.
        QVERIFY(soundOf({Setup{1, 100, opusHead(4, 3, 2, 2, QByteArray(32, '\0'))}}).isEmpty());
    }

    // Everything else is left as it is: stereo, surround, channels with no
    // names, families to come, and headers cut short.
    void otherOpusIsLeftAlone()
    {
        const QByteArray stereo = opusHead(2, 0, 0, 0, {}).left(19);
        for (const QByteArray &head : {stereo, opusHead(6, 1, 4, 2, counted(6)), opusHead(4, 255, 4, 0, counted(4)),
                                       opusHead(4, 4, 4, 0, counted(4)), family2(4).left(24), family2(4).left(18),
                                       QByteArray("OpusHead"), QByteArray()})
            QVERIFY2(soundOf({Setup{1, 0, head}}).isEmpty(), head.toHex().constData());
    }

    // In an MP4 the same words are in the "dOps" box; a matrix there isn't
    // read (nothing says how it would be written).
    void opusInAnMp4()
    {
        const auto dops = [](int family, const QByteArray &table) {
            return entry("Opus", 4, box("dOps", be(0, 1) + be(4, 1) + QByteArray(8, '\0') + be(quint32(family), 1)
                                                    + be(4, 1) + be(0, 1) + table));
        };
        const Sound sound = soundOf({Setup{1, 500, dops(2, counted(4))}});
        QCOMPARE(filterOf(sound), QLatin1String(kFirstOrder));
        QCOMPARE(said(sound.edits), QStringLiteral("%1:ff").arg(500 + 36 + 8 + 10));
        QVERIFY(soundOf({Setup{1, 500, dops(1, counted(4))}}).isEmpty());
        QVERIFY(soundOf({Setup{1, 500, dops(3, QByteArray(32, '\0'))}}).isEmpty());
        QVERIFY(soundOf({Setup{1, 500, entry("Opus", 4, {})}}).isEmpty());
    }

    void pcmWithGooglesBox()
    {
        const Sound sound = soundOf({Setup{1, 500, entry("sowt", 4, sa3d({0, 1, 2, 3}))}});
        QCOMPARE(filterOf(sound), QLatin1String(kFirstOrder));
        QCOMPARE(said(sound.edits), QStringLiteral("%1:66726565").arg(500 + 36 + 4));   // "free"
        // Stored in another order, with a pair, and a box that names speakers.
        const Sound other = soundOf({Setup{1, 0, entry("in24", 6, sa3d({4, 1, 0, 5, 2, 3}, 0, 0x80)
                                                                      + box("chan", QByteArray(12, '\0')))}});
        QCOMPARE(filterOf(other), QStringLiteral("lavfi=[pan=stereo|c0=0.7071*c0+0.5000*c1+0.5000*c2"
                                                 "|c1=-0.5000*c1+0.5000*c2+0.7071*c3]"));
        QCOMPARE(said(other.edits), QStringLiteral("40:66726565 84:66726565"));
        // Not PCM; no box; a version, a kind, an order or a scale of another
        // kind; other channels than the entry has; a number there is none of.
        for (const QByteArray &e :
             {entry("mp4a", 4, sa3d({0, 1, 2, 3})), entry("sowt", 4, {}), entry("sowt", 4, sa3d({0, 1, 2, 3}, 1)),
              entry("sowt", 4, sa3d({0, 1, 2, 3}, 0, 1)), entry("sowt", 4, sa3d({0, 1, 2, 3}, 0, 0, 1)),
              entry("sowt", 4, sa3d({0, 1, 2, 3}, 0, 0, 0, 1)), entry("sowt", 2, sa3d({0, 1, 2, 3})),
              entry("sowt", 4, sa3d({0, 1, 2, 4})), entry("sowt", 4, sa3d({0, 1, 2, 3}).left(20))})
            QVERIFY2(soundOf({Setup{1, 0, e}}).isEmpty(), e.toHex().constData());
    }

    // The first page of an Ogg file, its checksum put right.
    void oggPage()
    {
        QFile file(sample("sound_ambisonic_3.opus"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const Sound sound = soundOfOgg(file);
        QCOMPARE(sound.tracks.size(), 1);
        QCOMPARE(sound.tracks.first().track, qint64(-1));
        QVERIFY(file.seek(0));
        QByteArray page = file.read(27 + 1 + 53);
        for (const Edit &e : sound.edits)
            page.replace(e.at, e.bytes.size(), e.bytes);
        QCOMPARE(page.mid(28, 8), QByteArray("OpusHead"));
        QCOMPARE(quint8(page[28 + 18]), 255);
        // The checksum of RFC 3533 over the page as it is now read: with the
        // sum itself behind it, highest byte first, it comes to 0.
        QByteArray whole = page;
        whole.replace(22, 4, QByteArray(4, '\0'));
        for (int i = 3; i >= 0; --i)
            whole += page[22 + i];
        quint32 crc = 0;
        for (const char c : whole) {
            for (int bit = 7; bit >= 0; --bit) {
                const bool out = (crc >> 31) != quint32(quint8(c) >> bit & 1);
                crc = crc << 1 ^ (out ? 0x04c11db7u : 0u);
            }
        }
        QCOMPARE(crc, 0u);

        QFile chained(sample("chained.opus"));
        QVERIFY(chained.open(QIODevice::ReadOnly));
        QVERIFY(soundOfOgg(chained).isEmpty());
        QBuffer nothing;
        QVERIFY(nothing.open(QIODevice::ReadOnly));
        QVERIFY(soundOfOgg(nothing).isEmpty());
    }

    // What a film's header says of its sound tracks, and nothing for others.
    void tracksOfAFilm()
    {
        const auto soundsOf = [](const char *name) { return containercrop::headerOf(sample(name)).sounds; };
        const QList<Setup> webm = soundsOf("film_ambisonic.webm");
        QCOMPARE(webm.size(), 1);
        QCOMPARE(webm.first().track, qint64(2));
        QFile file(sample("film_ambisonic.webm"));
        QVERIFY(file.open(QIODevice::ReadOnly) && file.seek(webm.first().at));
        QCOMPARE(file.read(webm.first().bytes.size()), webm.first().bytes);
        QCOMPARE(filterOf(soundOf(webm)), QLatin1String(kFirstOrder));

        const QList<Setup> mov = soundsOf("sound_ambisonic_pcm.mov");
        QCOMPARE(mov.size(), 1);
        QCOMPARE(mov.first().track, qint64(1));
        QCOMPARE(filterOf(soundOf(mov)), QLatin1String(kFirstOrder));

        for (const char *name : {"clip_160x90.mp4", "clip_30s_sound.mkv", "sound_two_tracks.mov"})
            QVERIFY2(soundsOf(name).isEmpty(), name);
    }

    // The sound track behind the picture's, as nearly every film's MP4 has it.
    void soundOfAnMp4AfterItsPicture()
    {
        QFile film(sample("clip_160x90.mp4"));
        QVERIFY(film.open(QIODevice::ReadOnly));
        const QByteArray whole = film.readAll();
        const qsizetype at = whole.indexOf("moov") - 4;
        QVERIFY(at >= 0 && whole.indexOf("vide", at) > 0);
        const qsizetype size = qFromBigEndian<quint32>(whole.constData() + at);
        const QByteArray opus = entry("Opus", 4, box("dOps", QByteArray::fromHex("0004000000000000000002") + be(4, 1)
                                                                 + be(0, 1) + counted(4)));
        const QByteArray sound = box("trak", box("tkhd", QByteArray(12, '\0') + be(9, 4) + QByteArray(68, '\0'))
            + box("mdia", box("hdlr", QByteArray(8, '\0') + "soun" + QByteArray(13, '\0'))
                              + box("minf", box("stbl", box("stsd", be(0, 4) + be(1, 4) + opus)))));
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("film.mp4"));
        QFile made(path);
        QVERIFY(made.open(QIODevice::WriteOnly));
        made.write(whole.left(at) + box("moov", whole.mid(at + 8, size - 8) + sound) + whole.mid(at + size));
        made.close();
        const QList<Setup> sounds = containercrop::headerOf(path).sounds;
        QCOMPARE(sounds.size(), 1);
        QCOMPARE(sounds.first().track, qint64(9));
        QCOMPARE(filterOf(soundOf(sounds)), QLatin1String(kFirstOrder));
    }

    // The filter is only for the track that mpv is to play.
    void filterForTheTrackThatPlays()
    {
        const auto track = [](const char *type, int id, int number, bool isDefault) {
            return QVariant(QVariantMap{{QStringLiteral("type"), QLatin1String(type)},
                                        {QStringLiteral("id"), id},
                                        {QStringLiteral("src-id"), number},
                                        {QStringLiteral("default"), isDefault}});
        };
        const Sound sound = soundOf({Setup{3, 0, family2(4)}});
        qint64 id = 0;
        QVERIFY(!filterFor(sound, {track("video", 1, 1, true), track("audio", 1, 2, false), track("audio", 2, 3, true)},
                           &id).isEmpty());
        QCOMPARE(id, 2);
        QVERIFY(filterFor(sound, {track("audio", 1, 2, true), track("audio", 2, 3, false)}, &id).isEmpty());
        QVERIFY(filterFor(sound, {track("video", 1, 3, true)}, &id).isEmpty());
        QVERIFY(filterFor(sound, {}, &id).isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestAmbisonicSound)
#include "tst_ambisonic_sound.moc"
