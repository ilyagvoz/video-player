// Decoder and drawing choices (src/player/PlaybackPolicy.h): a hardware
// decoder that fails falls back quickly and is remembered; software OpenGL
// gets mpv's simple drawing mode. No media or display needed, except the last
// test, which checks the options reach a real (headless) libmpv.

#include "player/MpvPlayer.h"
#include "player/PlaybackPolicy.h"

#include <QSettings>
#include <QStandardPaths>
#include <QTimeZone>
#include <QTemporaryDir>
#include <QTest>

#include <mpv/client.h>

using namespace playback;

class TestPlayback : public QObject
{
    Q_OBJECT
private slots:
    void hwdecOptionPerPlatform()
    {
#ifdef Q_OS_MACOS
        QCOMPARE(hwdecOption(), QStringLiteral("videotoolbox"));
#else
        QCOMPARE(hwdecOption(), QStringLiteral("auto-safe"));
#endif
    }

    // The app's log line, which the owner's local checks read.
    void decoderDescriptionNamesTheDecoder()
    {
        QCOMPARE(decoderDescription(QStringLiteral("no")), QStringLiteral("software"));
        QCOMPARE(decoderDescription(QString()), QStringLiteral("software"));
        QCOMPARE(decoderDescription(QStringLiteral("d3d11va-copy")), QStringLiteral("hardware (d3d11va-copy)"));
        QCOMPARE(decoderDescription(QStringLiteral("videotoolbox")), QStringLiteral("hardware (videotoolbox)"));
    }

    void codecListWithout_data()
    {
        QTest::addColumn<QString>("codecs");
        QTest::addColumn<QStringList>("remove");
        QTest::addColumn<QString>("expected");
        const QString def = QStringLiteral("h264,vc1,hevc,vp8,vp9,av1,prores");
        QTest::newRow("nothing removed") << def << QStringList{} << def;
        QTest::newRow("prores") << def << QStringList{QStringLiteral("prores")}
                                << QStringLiteral("h264,vc1,hevc,vp8,vp9,av1");
        QTest::newRow("two, order kept") << def
                                         << QStringList{QStringLiteral("vp9"), QStringLiteral("h264")}
                                         << QStringLiteral("vc1,hevc,vp8,av1,prores");
        QTest::newRow("prores but not prores_raw")
            << QStringLiteral("prores,prores_raw,ffv1") << QStringList{QStringLiteral("prores")}
            << QStringLiteral("prores_raw,ffv1");
        QTest::newRow("spaces and empties") << QStringLiteral(" h264, ,prores ")
                                            << QStringList{QStringLiteral("prores")}
                                            << QStringLiteral("h264");
        QTest::newRow("all stays all") << QStringLiteral("all") << QStringList{QStringLiteral("h264")}
                                       << QStringLiteral("all");
        QTest::newRow("everything removed") << QStringLiteral("prores")
                                            << QStringList{QStringLiteral("prores")} << QString();
    }
    void codecListWithout()
    {
        QFETCH(QString, codecs);
        QFETCH(QStringList, remove);
        QFETCH(QString, expected);
        QCOMPARE(playback::codecListWithout(codecs, remove), expected);
    }

    void softwareRenderers_data()
    {
        QTest::addColumn<QByteArray>("renderer");
        QTest::addColumn<bool>("software");
        QTest::newRow("llvmpipe") << QByteArray("llvmpipe (LLVM 17.0.6, 256 bits)") << true;
        QTest::newRow("softpipe") << QByteArray("softpipe") << true;
        QTest::newRow("swrast") << QByteArray("Software Rasterizer") << true;
        QTest::newRow("mac vm") << QByteArray("Apple Software Renderer") << true;
        QTest::newRow("gdi") << QByteArray("GDI Generic") << true;
        QTest::newRow("basic render") << QByteArray("Microsoft Basic Render Driver") << true;
        QTest::newRow("swiftshader") << QByteArray("Google SwiftShader") << true;
        QTest::newRow("apple m2") << QByteArray("Apple M2") << false;
        QTest::newRow("intel mac") << QByteArray("Intel(R) Iris(TM) Plus Graphics 655") << false;
        QTest::newRow("nvidia") << QByteArray("NVIDIA GeForce RTX 3060/PCIe/SSE2") << false;
        QTest::newRow("amd") << QByteArray("AMD Radeon RX 6600 (radeonsi, navi23, LLVM 15.0.7)") << false;
        QTest::newRow("empty") << QByteArray() << false;
    }
    void softwareRenderers()
    {
        QFETCH(QByteArray, renderer);
        QFETCH(bool, software);
        QCOMPARE(isSoftwareGlRenderer(renderer), software);
    }

    // The ProRes log from GitHub's macOS machine, shortened.
    void detectorCountsFailureBeforeFirstFrame()
    {
        HwdecFailureDetector d;
        d.fileStarted();
        d.logLine(QStringLiteral("ffmpeg/video"),
                  QStringLiteral("prores: vt decoder cb: output image buffer is null: -19092, reconfig 1"));
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QVERIFY(d.hwdecReported(QStringLiteral("no")));
        QVERIFY(!d.hwdecReported(QStringLiteral("no")));   // once per file
    }

    void detectorIgnoresWorkingHardware()
    {
        HwdecFailureDetector d;
        d.fileStarted();
        QVERIFY(!d.hwdecReported(QStringLiteral("videotoolbox")));
        // A damaged frame later in the file is not the decoder's fault.
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QVERIFY(!d.hwdecReported(QStringLiteral("no")));
    }

    void detectorIgnoresSoftwareWithoutHardwareError()
    {
        HwdecFailureDetector d;
        d.fileStarted();   // e.g. VP8: no hardware decoder, or hwdec=no
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame!"));
        QVERIFY(!d.hwdecReported(QStringLiteral("no")));
    }

    void detectorAcceptsAnotherHardwareDecoder()
    {
        HwdecFailureDetector d;   // Windows: d3d11va fails, nvdec works
        d.fileStarted();
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QVERIFY(!d.hwdecReported(QStringLiteral("nvdec")));
    }

    void detectorResetsPerFile()
    {
        HwdecFailureDetector d;
        QVERIFY(!d.hwdecReported(QStringLiteral("no")));   // before any file
        d.fileStarted();
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        d.fileStarted();   // that file was replaced before its first frame
        QVERIFY(!d.hwdecReported(QStringLiteral("no")));
    }

    void memoryRoundTripAndExpiry()
    {
        QTemporaryDir dir;
        QSettings s(dir.filePath(QStringLiteral("t.ini")), QSettings::IniFormat);
        const QDateTime t0 = QDateTime(QDate(2026, 12, 6), QTime(6, 0), QTimeZone::utc());
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), t0).isEmpty());

        hwdecmemory::remember(s, QStringLiteral("prores"), QStringLiteral("0.1.0"), t0);
        hwdecmemory::remember(s, QStringLiteral("hevc"), QStringLiteral("0.1.0"), t0.addDays(1));
        QCOMPARE(hwdecmemory::load(s, QStringLiteral("0.1.0"), t0.addDays(2)),
                 (QStringList{QStringLiteral("hevc"), QStringLiteral("prores")}));

        // Expires after kRememberDays days: prores is tried in hardware again.
        const QDateTime later = t0.addDays(hwdecmemory::kRememberDays);
        QCOMPARE(hwdecmemory::load(s, QStringLiteral("0.1.0"), later),
                 QStringList{QStringLiteral("hevc")});
        // ...and the stale entry is gone from the settings.
        s.beginGroup(QLatin1String(hwdecmemory::kSettingsGroup));
        QCOMPARE(s.childKeys(), QStringList{QStringLiteral("hevc")});
        s.endGroup();

        // A new app version (maybe a newer libmpv) tries everything again.
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.2.0"), t0.addDays(2)).isEmpty());
    }

    void memoryIgnoresGarbage()
    {
        QTemporaryDir dir;
        QSettings s(dir.filePath(QStringLiteral("t.ini")), QSettings::IniFormat);
        s.setValue(QStringLiteral("hwdecFailed/h264"), QStringLiteral("not a date"));
        s.setValue(QStringLiteral("hwdecFailed/vp9"), 42);
        // From the future (clock was wrong): not trusted.
        s.setValue(QStringLiteral("hwdecFailed/av1"), QStringLiteral("2030-01-01T00:00:00Z 0.1.0"));
        const QDateTime now = QDateTime(QDate(2026, 12, 6), QTime(6, 0), QTimeZone::utc());
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), now).isEmpty());
        hwdecmemory::remember(s, QString(), QStringLiteral("0.1.0"), now);
        hwdecmemory::remember(s, QStringLiteral("a/b"), QStringLiteral("0.1.0"), now);
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), now).isEmpty());
    }

    // The options reach libmpv (Render mode needs no window until a file
    // plays): one failed hardware frame is enough, and a remembered codec is
    // left out of hwdec-codecs.
    void renderPlayerSetsOptions()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_playback"));
        QSettings().clear();
        {
            MpvPlayer player(MpvPlayer::Mode::Render);
            // A string list in mpv 0.36 and later, a string before.
            const QVariant hwdec = player.getMpvProperty(QStringLiteral("hwdec"));
            QCOMPARE(hwdec.typeId() == QMetaType::QVariantList ? hwdec.toStringList().join(QLatin1Char(','))
                                                               : hwdec.toString(),
                     hwdecOption());
            // mpv reports the choice "yes" as 1 failed frame.
            const QVariant fallback = player.getMpvProperty(QStringLiteral("hwdec-software-fallback")).isValid()
                ? player.getMpvProperty(QStringLiteral("hwdec-software-fallback"))
                : player.getMpvProperty(QStringLiteral("vd-lavc-software-fallback"));
            QVERIFY2(fallback.toString() == QLatin1String("yes") || fallback.toLongLong() == 1,
                     qPrintable(fallback.toString()));
            QVERIFY(player.hwdecFailedCodecs().isEmpty());
            QVERIFY(player.getMpvProperty(QStringLiteral("hwdec-codecs")).toString()
                        .split(QLatin1Char(',')).contains(QStringLiteral("h264")));
        }

        QSettings settings;
        hwdecmemory::remember(settings, QStringLiteral("h264"), QCoreApplication::applicationVersion(),
                              QDateTime::currentDateTimeUtc());
        settings.sync();
        {
            MpvPlayer player(MpvPlayer::Mode::Render);
            QCOMPARE(player.hwdecFailedCodecs(), QStringList{QStringLiteral("h264")});
            const QStringList codecs = player.getMpvProperty(QStringLiteral("hwdec-codecs"))
                                           .toString().split(QLatin1Char(','));
            QVERIFY2(!codecs.contains(QStringLiteral("h264")), qPrintable(codecs.join(',')));
            QVERIFY(codecs.contains(QStringLiteral("hevc")));
        }
        QSettings().clear();
    }
};

QTEST_GUILESS_MAIN(TestPlayback)
#include "tst_playback.moc"
