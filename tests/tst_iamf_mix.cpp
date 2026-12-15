// IAMF surround sound joined back from its sub-streams (src/player/
// IamfMix.h): the layout read from a file's IAMF descriptors, raw or in an
// MP4, and the mpv graph that joins the tracks. Made-up descriptors in
// memory (each loudspeaker layout, scalable layers, parameters, damage),
// the format check's real samples (tests/formats/samples, made by FFmpeg),
// and made-up track lists as mpv 0.41 and newer give them. No display or
// libmpv: tests/formats plays the samples, every channel measured.

#include "player/IamfMix.h"

#include <QBuffer>
#include <QTest>

#include <tuple>

using namespace iamfmix;

namespace {

const QString kSamples = QStringLiteral(VP_TEST_DATA_DIR "/../formats/samples");
const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QByteArray leb(quint64 v)
{
    QByteArray b;
    do {
        quint8 byte = v & 0x7F;
        v >>= 7;
        if (v)
            byte |= 0x80;
        b += char(byte);
    } while (v);
    return b;
}

QByteArray obu(int type, const QByteArray &payload)
{
    return QByteArray(1, char(type << 3)) + leb(quint64(payload.size())) + payload;
}

QByteArray sequenceHeader()
{
    return obu(31, QByteArray("iamf") + QByteArray(2, '\0'));
}

QByteArray codecConfig()
{
    // codec_config_id 0, "Opus", 960 samples a frame, roll distance -4, and
    // an Opus decoder config (never read by the player).
    return obu(0, leb(0) + QByteArray("Opus") + leb(960) + QByteArray("\xFF\xFC", 2)
                      + QByteArray("\x01\x02\x01\x38\x00\x00\xBB\x80\x00\x00\x00", 11));
}

struct Layer {
    int loudspeakerLayout;
    int substreams;
    int coupled;
    bool outputGain = false;
    int expanded = -1;
    int gainFlags = 0x3F;   // output_gain_flags: all six channels
    int gain = 256;         // output_gain, Q7.8: +1 dB
};

// A demixing parameter (one subblock) and a reconstruction gain parameter
// (two subblocks of their own lengths), as a scalable element carries them.
QByteArray parameters()
{
    QByteArray b = leb(2);
    b += leb(1) + leb(998) + leb(48000) + QByteArray(1, '\0') + leb(960) + leb(960) + QByteArray("\x20\x30", 2);
    b += leb(2) + leb(999) + leb(48000) + QByteArray(1, '\0') + leb(960) + leb(0) + leb(2) + leb(480) + leb(480);
    return b;
}

QByteArray audioElement(int id, const QList<Layer> &layers, bool withParameters = false, int type = 0)
{
    int substreams = 0;
    for (const Layer &l : layers)
        substreams += l.substreams;
    QByteArray b = leb(quint64(id)) + QByteArray(1, char(type << 5)) + leb(0) + leb(quint64(substreams));
    for (int i = 0; i < substreams; ++i)
        b += leb(quint64(id * 10 + i));
    b += withParameters ? parameters() : leb(0);
    if (type == 0) {
        b += char(layers.size() << 5);
        for (const Layer &l : layers) {
            b += char(l.loudspeakerLayout << 4 | (l.outputGain ? 0x08 : 0));
            b += char(l.substreams);
            b += char(l.coupled);
            if (l.outputGain) {
                b += char(l.gainFlags << 2);
                b += char(quint16(l.gain) >> 8);
                b += char(l.gain & 0xFF);
            }
            if (l.expanded >= 0)
                b += char(l.expanded);
        }
    } else {
        // Ambisonics, mono mode: 4 channels, each its own sub-stream.
        b += leb(0) + char(4) + char(substreams) + QByteArray("\x00\x01\x02\x03", 4);
    }
    return obu(1, b);
}

QByteArray descriptors(const QByteArray &elements)
{
    return sequenceHeader() + codecConfig() + elements;
}

QVariantMap track(int id, int channels, bool dependent, const QString &type = QStringLiteral("audio"))
{
    return {{QStringLiteral("id"), id},
            {QStringLiteral("type"), type},
            {QStringLiteral("demux-channel-count"), channels},
            {QStringLiteral("dependent"), dependent}};
}

const QStringList k51 = QStringLiteral("FL FR SL SR FC LFE").split(QLatin1Char(' '));
const QString k51Graph = QStringLiteral(
    "[aid1][aid2][aid3][aid4]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:"
    "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]");

Layout layout51()
{
    return layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}})));
}

} // namespace

class TestIamfMix : public QObject
{
    Q_OBJECT

private slots:
    // Each loudspeaker layout's channels, in its sub-streams' order: the
    // pairs (front, side, back, top front, top back), then centre and LFE.
    void layoutsInSubstreamOrder_data()
    {
        QTest::addColumn<int>("loudspeakerLayout");
        QTest::addColumn<int>("substreams");
        QTest::addColumn<int>("coupled");
        QTest::addColumn<QString>("channels");
        QTest::newRow("5.1") << 2 << 4 << 2 << "FL FR SL SR FC LFE";
        QTest::newRow("5.1.2") << 3 << 5 << 3 << "FL FR SL SR TFL TFR FC LFE";
        QTest::newRow("5.1.4") << 4 << 6 << 4 << "FL FR SL SR TFL TFR TBL TBR FC LFE";
        QTest::newRow("7.1") << 5 << 5 << 3 << "FL FR SL SR BL BR FC LFE";
        QTest::newRow("7.1.2") << 6 << 6 << 4 << "FL FR SL SR BL BR TFL TFR FC LFE";
        QTest::newRow("7.1.4") << 7 << 7 << 5 << "FL FR SL SR BL BR TFL TFR TBL TBR FC LFE";
        QTest::newRow("3.1.2") << 8 << 4 << 2 << "FL FR TFL TFR FC LFE";
        // The pairs coded as single channels after the coupled ones: the
        // centre and the LFE first, then the rest in turn.
        QTest::newRow("5.1, one pair") << 2 << 5 << 1 << "FL FR FC LFE SL SR";
    }
    void layoutsInSubstreamOrder()
    {
        QFETCH(int, loudspeakerLayout);
        QFETCH(int, substreams);
        QFETCH(int, coupled);
        QFETCH(QString, channels);
        const Layout l = layoutOfDescriptors(descriptors(audioElement(1, {{loudspeakerLayout, substreams, coupled}})));
        QCOMPARE(l.channels.join(QLatin1Char(' ')), channels);
        QCOMPARE(l.substreams, substreams);
        QCOMPARE(l.coupled, coupled);
        QCOMPARE(l.total, substreams);
    }

    // What plays whole as its first sub-stream, or can't be joined
    // exactly, is left as it is: no layout.
    void nothingToJoin()
    {
        // Stereo, mono, binaural: one sub-stream.
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{1, 1, 1}}))).isEmpty());
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{0, 1, 0}}))).isEmpty());
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{9, 1, 1}}))).isEmpty());
        // Scalable, stereo first: the base layer is one sub-stream, a whole
        // stereo mix, which plays now.
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{1, 1, 1}, {2, 3, 1}}, true))).isEmpty());
        // Ambisonics (a scene element).
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{0, 4, 0}}, false, 1))).isEmpty());
        // Two audio elements: mixed as a mix presentation says.
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}}) + audioElement(2, {{1, 1, 1}})))
                    .isEmpty());
        // An expanded layout (IAMF 1.1), whose order isn't taken on trust.
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{15, 2, 1, false, 7}}))).isEmpty());
        // Counts that don't fit the layout: 5.1 as 3 sub-streams.
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {{2, 3, 2}}))).isEmpty());
        // No sequence header first: not IAMF.
        QVERIFY(layoutOfDescriptors(codecConfig() + audioElement(1, {{2, 4, 2}})).isEmpty());
        QVERIFY(layoutOfDescriptors({}).isEmpty());
    }

    // A scalable element's base layer is a whole mix at its layout: that
    // is what is joined (the next layers need demixing). Its parameters and
    // output gain are read past.
    void scalableBaseLayer()
    {
        const Layout l = layoutOfDescriptors(
            descriptors(audioElement(1, {{2, 4, 2, true}, {7, 3, 3}}, true)));
        QCOMPARE(l.channels, k51);
        QCOMPARE(l.substreams, 4);
        QCOMPARE(l.total, 7);   // the 7.1.4 layer's three pairs too
    }

    // Redundant copies of a descriptor (bit 2 of the header) don't count as
    // a second element; the descriptors end where the sound starts.
    void redundantCopiesAndTheEnd()
    {
        QByteArray copy = audioElement(1, {{2, 4, 2}});
        copy[0] = char(quint8(copy[0]) | 0x04);
        QCOMPARE(layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}}) + copy)).channels, k51);
        // A temporal delimiter, then what looks like another element: the
        // sound, not a descriptor.
        QCOMPARE(layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}}) + obu(4, {})
                                                 + audioElement(2, {{1, 1, 1}})))
                     .channels,
                 k51);
    }

    // Damage anywhere: no layout, and no read past the bytes.
    void damagedDescriptors()
    {
        const QByteArray whole = descriptors(audioElement(1, {{4, 6, 4}}, true));
        QVERIFY(!layoutOfDescriptors(whole).isEmpty());
        for (int cut = 0; cut < whole.size(); ++cut) {
            // Cut short: either no layout, or (cut after the element) the
            // whole one.
            const Layout l = layoutOfDescriptors(whole.left(cut));
            QVERIFY2(l.isEmpty(), qPrintable(QString::number(cut)));
        }
        // Every byte flipped in turn: never a crash; a layout only of
        // channels the layouts have.
        for (int at = 0; at < whole.size(); ++at) {
            QByteArray bad = whole;
            bad[at] = char(~quint8(bad[at]));
            const Layout l = layoutOfDescriptors(bad);
            QVERIFY(l.isEmpty() || l.channels.size() == l.substreams + l.coupled);
        }
        // A leb128 of more than 8 bytes.
        QVERIFY(layoutOfDescriptors(sequenceHeader() + QByteArray(1, char(1 << 3)) + QByteArray(9, '\x80')).isEmpty());
    }

    // The format check's samples, made by FFmpeg 8: raw, in an MP4, and in
    // an MP4 beside a picture; stereo in an MP4 has nothing to join; an MP4
    // without IAMF has nothing.
    void realFiles()
    {
        for (const char *name : {"audio_iamf.iamf", "audio_iamf51_mp4.mp4", "mp4_h264_iamf51.mp4"}) {
            const Layout l = layoutOfFile(kSamples + QLatin1Char('/') + QLatin1String(name));
            QVERIFY2(l.channels == k51, name);
            QCOMPARE(l.coupled, 2);
        }
        // Scalable: a 5.1 base layer, then a 7.1.4 layer of three pairs.
        const Layout scalable = layoutOfFile(kSamples + QStringLiteral("/audio_iamf_scalable_mp4.mp4"));
        QCOMPARE(scalable.channels, k51);
        QCOMPARE(scalable.substreams, 4);
        QCOMPARE(scalable.total, 7);
        QVERIFY(layoutOfFile(kSamples + QStringLiteral("/audio_iamf_mp4.mp4")).isEmpty());
        QVERIFY(layoutOfFile(kData + QStringLiteral("/clip_30s_sound.mp4")).isEmpty());
        QVERIFY(layoutOfFile(kData + QStringLiteral("/no such file.iamf")).isEmpty());
    }

    // A raw file whose descriptors are all the file holds, and an MP4 whose
    // movie box comes last, after its media.
    void readFromDevices()
    {
        QByteArray raw = descriptors(audioElement(1, {{2, 4, 2}}));
        QBuffer rawFile(&raw);
        rawFile.open(QIODevice::ReadOnly);
        QCOMPARE(layoutOf(rawFile).channels, k51);

        const auto box = [](const char *type, const QByteArray &body) {
            QByteArray b(4, '\0');
            const quint32 size = quint32(body.size() + 8);
            for (int i = 0; i < 4; ++i)
                b[i] = char(size >> (24 - 8 * i));
            return b + QByteArray(type) + body;
        };
        const QByteArray iacb = box("iacb", QByteArray(1, '\x01') + leb(quint64(raw.size())) + raw);
        const QByteArray entry = box("iamf", QByteArray(28, '\0') + iacb);
        const QByteArray stsd = box("stsd", QByteArray(4, '\0') + QByteArray("\x00\x00\x00\x01", 4) + entry);
        const QByteArray moov = box("moov", box("trak", box("mdia", box("minf", box("stbl", stsd)))));
        QByteArray mp4 = box("ftyp", QByteArray("iso6") + QByteArray(4, '\0')) + box("mdat", QByteArray(5000, 'x'))
                         + moov;
        QBuffer mp4File(&mp4);
        mp4File.open(QIODevice::ReadOnly);
        QCOMPARE(layoutOf(mp4File).channels, k51);
        // The same with the sample entry of another codec: nothing.
        QByteArray other = mp4;
        other.replace("iamf", "Opus");
        QBuffer otherFile(&other);
        otherFile.open(QIODevice::ReadOnly);
        QVERIFY(layoutOf(otherFile).isEmpty());
    }

    void namesThatMayHoldIamf()
    {
        for (const char *name : {"a.iamf", "a.IAMF", "a.mp4", "a.m4a", "a.mov"})
            QVERIFY2(mayHoldIamf(QLatin1String(name)), name);
        for (const char *name : {"a.mkv", "a.opus", "a.wav", "iamf"})
            QVERIFY2(!mayHoldIamf(QLatin1String(name)), name);
    }

    // Sound split among tracks, some marked dependent: IAMF's sub-streams.
    // A Dolby Vision file's dependent picture layer, or plain sound, isn't.
    void splitSound()
    {
        QVERIFY(hasSplitSound({track(1, 2, false), track(2, 2, true)}));
        QVERIFY(!hasSplitSound({track(1, 2, false), track(2, 2, false)}));
        QVERIFY(!hasSplitSound({track(1, 2, true)}));
        QVERIFY(!hasSplitSound({track(1, 0, false, QStringLiteral("video")), track(2, 0, true, QStringLiteral("video")),
                                track(1, 2, false)}));
    }

    // The graph: the one run of sound tracks that fits the layout and holds
    // every dependent one.
    void graphForTracks()
    {
        const Layout l = layout51();
        // Raw IAMF, mpv 0.41: every sub-stream dependent.
        QCOMPARE(graphFor(l, {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true)}), k51Graph);
        // In an MP4, as FFmpeg marks it: all but the first; with a picture.
        QCOMPARE(graphFor(l, {track(1, 0, false, QStringLiteral("video")), track(1, 2, false), track(2, 2, true),
                              track(3, 1, true), track(4, 1, true)}),
                 k51Graph);
        // Another sound track before it (a commentary): the run after it.
        QCOMPARE(graphFor(l, {track(1, 2, false), track(2, 2, false), track(3, 2, true), track(4, 1, true),
                              track(5, 1, true)}),
                 QStringLiteral("[aid2][aid3][aid4][aid5]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]"));
        // ... or after it.
        QCOMPARE(graphFor(l, {track(1, 2, false), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                              track(5, 2, false)}),
                 k51Graph);
        // Other sound tracks before it with the same channels (four of
        // another language, say): the run that holds the dependent ones.
        QCOMPARE(graphFor(l, {track(1, 2, false), track(2, 2, false), track(3, 1, false), track(4, 1, false),
                              track(5, 2, false), track(6, 2, true), track(7, 1, true), track(8, 1, true)}),
                 QStringLiteral("[aid5][aid6][aid7][aid8]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]"));
        // No marks (an mpv without them) and only its tracks: all of them.
        QCOMPARE(graphFor(l, {track(1, 2, false), track(2, 2, false), track(3, 1, false), track(4, 1, false)}),
                 k51Graph);
        // Nothing where the tracks don't fit: too few, other channels, or
        // more than one run that would do.
        QVERIFY(graphFor(l, {track(1, 2, true), track(2, 2, true), track(3, 1, true)}).isEmpty());
        QVERIFY(graphFor(l, {track(1, 2, true), track(2, 1, true), track(3, 1, true), track(4, 1, true)}).isEmpty());
        QVERIFY(graphFor(l, {track(1, 2, false), track(2, 2, false), track(3, 1, false), track(4, 1, false),
                             track(5, 2, false), track(6, 2, false), track(7, 1, false), track(8, 1, false)})
                    .isEmpty());
        QVERIFY(graphFor(Layout(), {track(1, 2, true), track(2, 2, true)}).isEmpty());
    }

    // A scalable element whose base layer is 5.1, with a further layer (to
    // 7.1.4: three more pairs). FFmpeg makes a track of every sub-stream,
    // the further layer's after the base layer's, and mpv marks them
    // dependent too: the run is all seven, and the base layer's four are
    // joined, all six of their channels. The further layer's are left out
    // (they must be demixed from the base layer's).
    void graphForScalableTracks()
    {
        const Layout l = layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}, {7, 3, 3}}, true)));
        const QVariantList further = {track(5, 2, true), track(6, 2, true), track(7, 2, true)};
        // Raw IAMF: every sub-stream dependent.
        QCOMPARE(graphFor(l, QVariantList{track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true)}
                                 + further),
                 k51Graph);
        // In an MP4: all but the first; with a picture, and a commentary
        // after it.
        QCOMPARE(graphFor(l, QVariantList{track(1, 0, false, QStringLiteral("video")), track(1, 2, false),
                                          track(2, 2, true), track(3, 1, true), track(4, 1, true)}
                                 + further + QVariantList{track(8, 2, false)}),
                 k51Graph);
        // A commentary before it: the run after it.
        QCOMPARE(graphFor(l, QVariantList{track(1, 2, false), track(2, 2, false), track(3, 2, true),
                                          track(4, 1, true), track(5, 1, true), track(6, 2, true),
                                          track(7, 2, true), track(8, 2, true)}),
                 QStringLiteral("[aid2][aid3][aid4][aid5]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]"));
        // No marks (an mpv without them) and only its tracks: the first four.
        QCOMPARE(graphFor(l, {track(1, 2, false), track(2, 2, false), track(3, 1, false), track(4, 1, false),
                              track(5, 2, false), track(6, 2, false), track(7, 2, false)}),
                 k51Graph);
        // A further layer of single channels (5.1 to 5.1.2 as two singles):
        // only the base layer's channels are checked.
        const Layout l512 = layoutOfDescriptors(descriptors(audioElement(1, {{2, 4, 2}, {3, 2, 0}}, true)));
        QCOMPARE(l512.total, 6);
        QCOMPARE(graphFor(l512, {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                                 track(5, 1, true), track(6, 1, true)}),
                 k51Graph);
        // Nothing where the tracks don't fit: a further layer's track
        // missing, the base layer's channels not the layout's, or a
        // dependent track outside the run.
        QVERIFY(graphFor(l, {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                             track(5, 2, true), track(6, 2, true)})
                    .isEmpty());
        QVERIFY(graphFor(l, {track(1, 2, true), track(2, 1, true), track(3, 1, true), track(4, 1, true),
                             track(5, 2, true), track(6, 2, true), track(7, 2, true)})
                    .isEmpty());
        QVERIFY(graphFor(l, {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                             track(5, 2, true), track(6, 2, true), track(7, 2, true), track(8, 2, false),
                             track(9, 2, true)})
                    .isEmpty());
    }

    // The base layer's output gain: which channels take it, for each
    // layout, as the reference decoder (AOM's libiamf) reads the flags (L,
    // R, Ls, Rs, Ltf, Rtf from the top bit), and how much.
    void outputGainChannels_data()
    {
        QTest::addColumn<int>("loudspeakerLayout");
        QTest::addColumn<int>("substreams");
        QTest::addColumn<int>("coupled");
        QTest::addColumn<int>("flags");
        QTest::addColumn<QString>("gained");
        // AOM's test_000225 and test_000228: 3.1.2, flags 51 (L R Ltf Rtf).
        QTest::newRow("3.1.2, L R Ltf Rtf") << 8 << 4 << 2 << 51 << "FL FR TFL TFR";
        // test_000226 and test_000229: 5.1.2, flags 15 (Ls Rs Ltf Rtf).
        QTest::newRow("5.1.2, Ls Rs Ltf Rtf") << 3 << 5 << 3 << 15 << "SL SR TFL TFR";
        // L and R name no channel of a layout with a surround pair; Ltf and
        // Rtf none of one without a top pair.
        QTest::newRow("5.1, all") << 2 << 4 << 2 << 63 << "SL SR";
        QTest::newRow("5.1, L R Ltf Rtf") << 2 << 4 << 2 << 51 << "";
        // Ls and Rs: only a 5-channel layout's surround pair.
        QTest::newRow("7.1.4, all") << 7 << 7 << 5 << 63 << "TFL TFR";
        QTest::newRow("3.1.2, Ls Rs") << 8 << 4 << 2 << 12 << "";
        QTest::newRow("5.1.4, Rs alone") << 4 << 6 << 4 << 4 << "SR";
        QTest::newRow("none flagged") << 2 << 4 << 2 << 0 << "";
    }
    void outputGainChannels()
    {
        QFETCH(int, loudspeakerLayout);
        QFETCH(int, substreams);
        QFETCH(int, coupled);
        QFETCH(int, flags);
        QFETCH(QString, gained);
        Layer layer{loudspeakerLayout, substreams, coupled, true};
        layer.gainFlags = flags;
        layer.gain = 359;
        const Layout l = layoutOfDescriptors(descriptors(audioElement(1, {layer, {7, 1, 1}}, true)));
        QVERIFY(!l.isEmpty());
        QCOMPARE(l.gainChannels.join(QLatin1Char(' ')), gained);
        QCOMPARE(l.gainDb, gained.isEmpty() ? 0.0 : 1.40234375);
        // Only the base layer's counts: a gain on a further layer alone is
        // nothing to the base layer's mix.
        Layer plain{loudspeakerLayout, substreams, coupled};
        Layer further{7, 1, 1, true};
        further.gainFlags = flags;
        QVERIFY(layoutOfDescriptors(descriptors(audioElement(1, {plain, further}, true))).gainChannels.isEmpty());
    }

    // How much: Q7.8 dB, high byte first, negative too; 0 is no gain; past
    // +12 dB, 12. Every row's two bytes differ, so a read of them in the
    // other order gives another value (+0.5 dB, 0x0080, as -128 dB).
    void outputGainAmount_data()
    {
        QTest::addColumn<int>("gain");
        QTest::addColumn<double>("dB");
        QTest::addColumn<bool>("any");
        QTest::newRow("+1.4") << 359 << 1.40234375 << true;
        QTest::newRow("+0.5") << 128 << 0.5 << true;
        QTest::newRow("-3") << -768 << -3.0 << true;
        QTest::newRow("0") << 0 << 0.0 << false;
        QTest::newRow("+12") << 3072 << 12.0 << true;
        QTest::newRow("+127.99") << 32767 << 12.0 << true;
        QTest::newRow("-128") << -32768 << -128.0 << true;
    }
    void outputGainAmount()
    {
        QFETCH(int, gain);
        QFETCH(double, dB);
        QFETCH(bool, any);
        Layer layer{2, 4, 2, true};
        layer.gain = gain;
        const Layout l = layoutOfDescriptors(descriptors(audioElement(1, {layer, {7, 1, 1}}, true)));
        QCOMPARE(l.channels, k51);
        QCOMPARE(l.gainDb, dB);
        QCOMPARE(l.gainChannels, any ? QStringList({QStringLiteral("SL"), QStringLiteral("SR")}) : QStringList());
    }

    // A single-layer element takes no output gain: the spec forbids one
    // there, and AOM's libiamf plays such a file as if it had none.
    void outputGainSingleLayer()
    {
        Layer layer{8, 4, 2, true};
        layer.gainFlags = 35;   // L Ltf Rtf, as the format check's sample
        layer.gain = 1152;      // +4.5 dB
        const Layout one = layoutOfDescriptors(descriptors(audioElement(1, {layer})));
        QVERIFY(!one.isEmpty());
        QVERIFY(one.gainChannels.isEmpty());
        QCOMPARE(one.gainDb, 0.0);
        const Layout two = layoutOfDescriptors(descriptors(audioElement(1, {layer, {3, 1, 1}}, true)));
        QCOMPARE(two.gainChannels.join(QLatin1Char(' ')), QStringLiteral("FL TFL TFR"));
        QCOMPARE(two.gainDb, 4.5);
    }

    // The graph gives the gain to the sub-streams that carry its channels,
    // in floating point, before the join: "volume" for a whole one, "pan"
    // for one of a pair; the others go to the join as they are.
    void graphWithOutputGain()
    {
        // test_000225: 3.1.2 base (FL FR, TFL TFR, FC, LFE), the front and
        // top pairs +1.4 dB; a 5.1.2 and a 7.1.4 layer after it.
        Layer base{8, 4, 2, true};
        base.gainFlags = 51;
        base.gain = 359;
        const Layout l312 = layoutOfDescriptors(descriptors(audioElement(1, {base, {3, 1, 1}, {7, 2, 2}}, true)));
        QVariantList tracks = {track(1, 2, false), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                               track(5, 2, true), track(6, 2, true), track(7, 2, true)};
        QCOMPARE(graphFor(l312, tracks),
                 QStringLiteral("[aid1]volume=volume=1.40234375dB:precision=float[iamfgain0];"
                                "[aid2]volume=volume=1.40234375dB:precision=float[iamfgain1];"
                                "[iamfgain0][iamfgain1][aid3][aid4]join=inputs=4:channel_layout=FL+FR+FC+LFE+TFL+TFR:"
                                "map=0.0-FL|0.1-FR|1.0-TFL|1.1-TFR|2.0-FC|3.0-LFE[ao]"));

        // test_000226: 5.1.2 base, the surround and top pairs; the front
        // pair, centre and LFE as they are.
        base = {3, 5, 3, true};
        base.gainFlags = 15;
        base.gain = 359;
        const Layout l512 = layoutOfDescriptors(descriptors(audioElement(1, {base, {7, 2, 2}}, true)));
        tracks = {track(1, 2, true), track(2, 2, true), track(3, 2, true), track(4, 1, true), track(5, 1, true),
                  track(6, 2, true), track(7, 2, true)};
        QCOMPARE(graphFor(l512, tracks),
                 QStringLiteral("[aid2]volume=volume=1.40234375dB:precision=float[iamfgain1];"
                                "[aid3]volume=volume=1.40234375dB:precision=float[iamfgain2];"
                                "[aid1][iamfgain1][iamfgain2][aid4][aid5]join=inputs=5:"
                                "channel_layout=FL+FR+FC+LFE+SL+SR+TFL+TFR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-TFL|2.1-TFR|3.0-FC|4.0-LFE[ao]"));

        // One of a pair: "pan" on it, after a change to floating point;
        // -6 dB is 0.5011872336 of the level.
        base = {2, 4, 2, true};
        base.gainFlags = 4;   // Rs
        base.gain = -1536;
        const Layout rs = layoutOfDescriptors(descriptors(audioElement(1, {base, {7, 1, 1}}, true)));
        QCOMPARE(graphFor(rs, {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true),
                               track(5, 2, true)}),
                 QStringLiteral("[aid2]aformat=sample_fmts=fltp,pan=stereo|c0=c0|c1=0.5011872336*c1[iamfgain1];"
                                "[aid1][iamfgain1][aid3][aid4]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]"));

        // A gain of 0, flags for none of the layout's channels, or a single
        // layer (which takes no gain): the graph as without it, to the byte.
        for (const auto &[flags, gain, layers] :
             {std::tuple{63, 0, 2}, std::tuple{51, 359, 2}, std::tuple{0, 359, 2}, std::tuple{63, 359, 1}}) {
            base = {2, 4, 2, true};
            base.gainFlags = flags;
            base.gain = gain;
            QList<Layer> element = {base};
            QVariantList tracks = {track(1, 2, true), track(2, 2, true), track(3, 1, true), track(4, 1, true)};
            if (layers == 2) {
                element << Layer{7, 1, 1};
                tracks << track(5, 2, true);
            }
            QCOMPARE(graphFor(layoutOfDescriptors(descriptors(audioElement(1, element, true))), tracks), k51Graph);
        }
    }

    // The output's channels are named in FFmpeg's own order, whatever the
    // sub-streams' order: in another, FFmpeg makes a "custom" layout, which
    // mpv can't take (no sound at all).
    void graphLayoutInFfmpegOrder()
    {
        const Layout l = layoutOfDescriptors(descriptors(audioElement(1, {{7, 7, 5}})));
        QVariantList tracks;
        for (int i = 1; i <= 7; ++i)
            tracks << track(i, i <= 5 ? 2 : 1, true);
        QCOMPARE(graphFor(l, tracks),
                 QStringLiteral("[aid1][aid2][aid3][aid4][aid5][aid6][aid7]join=inputs=7:"
                                "channel_layout=FL+FR+FC+LFE+BL+BR+SL+SR+TFL+TFR+TBL+TBR:"
                                "map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-BL|2.1-BR|3.0-TFL|3.1-TFR|4.0-TBL|4.1-TBR|"
                                "5.0-FC|6.0-LFE[ao]"));
    }
};

QTEST_GUILESS_MAIN(TestIamfMix)
#include "tst_iamf_mix.moc"
