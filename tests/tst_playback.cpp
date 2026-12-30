// Decoder and drawing choices (src/player/PlaybackPolicy.h): a hardware
// decoder that fails falls back quickly and is remembered; software OpenGL
// gets mpv's simple drawing mode. No media or display needed, except the last
// test, which checks the options reach a real (headless) libmpv.

#include "OwnSettings.h"
#include "player/EndPlace.h"
#include "player/MpvPlayer.h"
#include "player/PlaybackPolicy.h"
#include "player/ReadStops.h"
#include "player/SoundChoice.h"
#include "player/WindowsPaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QTimeZone>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <mpv/client.h>

#ifdef Q_OS_WIN
#include <windows.h>

#include <string>
#endif
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

using namespace playback;
using Outcome = HwdecFailureDetector::Outcome;

namespace {

enum Decoder { Fails, Works, Software };

// Plays files as the app does: a fresh detector per file, mpv's log line for
// a failed hardware frame, mpv's hwdec-current, then hwdecmemory::record()
// with the file's id. The settings file is the only thing kept between plays,
// as between two starts of the app.
struct Plays
{
    QTemporaryDir dir;
    QSettings s{dir.filePath(QStringLiteral("t.ini")), QSettings::IniFormat};
    QString version = QStringLiteral("0.1.0");
    const QDateTime t0 = QDateTime(QDate(2026, 12, 6), QTime(6, 0), QTimeZone::utc());

    hwdecmemory::Result play(const QString &path, Decoder decoder, int day,
                             const QString &codec = QStringLiteral("h264"))
    {
        HwdecFailureDetector d;
        d.fileStarted();
        if (decoder == Fails)
            d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        const Outcome o = d.hwdecReported(decoder == Works ? QStringLiteral("vaapi") : QStringLiteral("no"));
        return hwdecmemory::record(s, o, codec, hwdecmemory::fileId(path), version, t0.addDays(day));
    }

    // What the app's next start would leave out of hardware decoding.
    QStringList remembered(int day) { return hwdecmemory::load(s, version, t0.addDays(day)); }
};

// A stand-in for the disk's answer about case (hwdecmemory::mac::CaseQuery):
// says `fakeAnswer` and keeps each path it was asked about.
long fakeAnswer = 0;
QStringList fakeAsked;
long fakeCaseQuery(const QString &path)
{
    fakeAsked << path;
    return fakeAnswer;
}

// A stand-in for Windows opening a file by name (windowspaths::FinalPathQuery),
// as strict as a real Windows PC without long paths turned on: a name of
// 260 characters or more (MAX_PATH with its ending zero) is refused unless
// it has the "\\?\" prefix, and a prefixed name is refused unless it is
// whole, with backslashes and no "." or "..", since Windows takes it as it
// is. Wine doesn't refuse long names, so a run there can't show this. Keeps
// each name it was asked about. Answers as GetFinalPathNameByHandleW does
// ("\\?\C:\..." or "\\?\UNC\server\share\..."): with `strictOnSystem`
// Windows's own answer (windowspaths::systemFinalPath()), else the name
// itself, prefixed.
QStringList strictAsked;
bool strictOnSystem = false;

// strictOpen() asks the real system while one of these lives, and goes
// back to its own answers when it ends, also when a check fails midway.
struct StrictOnSystem
{
    StrictOnSystem() { strictOnSystem = true; }
    ~StrictOnSystem() { strictOnSystem = false; }
    StrictOnSystem(const StrictOnSystem &) = delete;
    StrictOnSystem &operator=(const StrictOnSystem &) = delete;
};
QString strictOpen(const QString &name)
{
    strictAsked << name;
    const bool prefixed = name.startsWith(QLatin1String("\\\\?\\"));
    if (!prefixed && name.size() >= 260)
        return {};   // ERROR_PATH_NOT_FOUND / ERROR_FILENAME_EXCED_RANGE
    if (prefixed && (name.contains(QLatin1Char('/')) || name.contains(QLatin1String("\\..\\"))
                     || name.contains(QLatin1String("\\.\\")) || name.size() < 7))
        return {};
    if (strictOnSystem)
        return windowspaths::systemFinalPath(name);
    if (prefixed)
        return name;
    if (name.startsWith(QLatin1String("\\\\")))
        return QLatin1String("\\\\?\\UNC\\") + name.mid(2);
    return QLatin1String("\\\\?\\") + name;
}

[[maybe_unused]] bool writeFile(const QString &path)   // unused on Windows
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("not really a film") > 0;
}

} // namespace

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

    // A file whose disk stopped giving its data (ReadStops.h) has much of its
    // bytes left as of its time; one that played to its end, or to the end
    // of what there is of it, was read to its last bytes.
    void aFileThatEndsWithMuchOfItUnreadWasStopped_data()
    {
        QTest::addColumn<double>("endedAt");
        QTest::addColumn<double>("length");
        QTest::addColumn<qlonglong>("readTo");
        QTest::addColumn<qlonglong>("size");
        QTest::addColumn<double>("step");
        QTest::addColumn<ReadStops::End>("end");
        using End = ReadStops::End;
        QTest::newRow("disk gone at 0:08") << 8.0 << 40.0 << 220LL << 1000LL << 0.04 << End::Stopped;
        QTest::newRow("a quiet end left, of few bytes") << 6600.0 << 7200.0 << 960000LL << 1000000LL << 0.04 << End::Stopped;
        QTest::newRow("played to its end") << 40.0 << 40.0 << 1000LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("at its end, its index after it") << 39.9 << 40.0 << 900LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("states a few seconds too many") << 7190.0 << 7200.0 << 985000LL << 1000000LL << 0.04 << End::Whole;
        QTest::newRow("cut short") << 8.0 << 40.0 << 1000LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("states twice its length") << 40.0 << 80.0 << 985LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("still being written") << 8.0 << 40.0 << 1000LL << 990LL << 0.04 << End::Whole;
        QTest::newRow("no length") << 8.0 << 0.0 << 220LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("no size") << 8.0 << 40.0 << 220LL << -1LL << 0.04 << End::Unsure;
        QTest::newRow("a skip near its end") << 39.0 << 40.0 << -1LL << 1000LL << 0.04 << End::Whole;
        QTest::newRow("place not known") << 8.0 << 40.0 << -1LL << 1000LL << 0.04 << End::Unsure;
        QTest::newRow("the last minutes of a big film") << 7000.0 << 7200.0 << 3900000000LL << 4000000000LL << 0.04 << End::Stopped;
        QTest::newRow("a slide show, its last picture") << 12.0 << 15.0 << 780LL << 1000LL << 3.0 << End::Whole;
        QTest::newRow("a slide show, ended as that came") << 9.0 << 15.0 << 780LL << 1000LL << 3.0 << End::Whole;
        QTest::newRow("a slide show, disk gone at 0:03") << 3.0 << 15.0 << 380LL << 1000LL << 3.0 << End::Stopped;
    }
    void aFileThatEndsWithMuchOfItUnreadWasStopped()
    {
        QFETCH(double, endedAt);
        QFETCH(double, length);
        QFETCH(qlonglong, readTo);
        QFETCH(qlonglong, size);
        QFETCH(double, step);
        QTEST(ReadStops::howItEnded(endedAt, length, endplace::Place{endedAt, readTo, size, 1.0, step}, false), "end");
    }

    // After a skip past a film's last keyframe mpv reads on to its end, and
    // may last have said how far on the way there: that is no word of its
    // disk. It was taken for one on a busy computer, and the film opened
    // again in place of the next one.
    void aSkipNearTheEndDoesNotSayThatTheDiskStopped()
    {
        using End = ReadStops::End;
        const auto ended = [](double at, double length, qlonglong readTo, qlonglong size) {
            return ReadStops::howItEnded(at, length, endplace::Place{at, readTo, size, 1.0, 0.04}, true);
        };
        QCOMPARE(ended(22.7, 25.0, 148520, 161116), End::Unsure);   // seen: tst_vanished_files' film
        QCOMPARE(ended(22.7, 25.0, 160364, 161116), End::Whole);    // read to its end
        QCOMPARE(ended(22.7, 25.0, -1, 161116), End::Unsure);
        QCOMPARE(ended(7150.0, 7200.0, 3800000000LL, 4000000000LL), End::Unsure);
        // Not where mpv went again to the picture that showed (V).
        QCOMPARE(ReadStops::howItEnded(22.7, 25.0, endplace::Place{22.7, 100000, 161116, 1.0, 0.04}, true, true), End::Stopped);
        QCOMPARE(ReadStops::howItEnded(22.7, 25.0, endplace::Place{22.7, 160364, 161116, 1.0, 0.04}, true, true), End::Whole);
        // Further back there is a keyframe to come.
        QCOMPARE(ended(6000.0, 7200.0, 3300000000LL, 4000000000LL), End::Stopped);
        // A slide show's pictures count here too, and one more of them: it
        // shows the next one from where the skip went. 40 s each, six of them.
        const auto slides = [](double at, bool skipped, double seen, double stated, bool sound = false) {
            return ReadStops::howItEnded(at, 240.0, endplace::Place{200.0, 3000000, 16000000, 1.0, seen, stated, sound}, skipped);
        };
        QCOMPARE(slides(164.0, true, 40.0, 0.0), End::Unsure);
        QCOMPARE(slides(121.0, true, 40.0, 0.0), End::Unsure);
        QCOMPARE(slides(121.0, false, 40.0, 0.0), End::Stopped);
        QCOMPARE(slides(90.0, true, 40.0, 0.0), End::Stopped);
        // Skipped before two of them were seen: by what the file states, but
        // not where it has sound, whose time goes on under a picture.
        QCOMPARE(slides(164.0, true, 0.0, 40.0), End::Unsure);
        QCOMPARE(slides(164.0, true, 0.04, 40.0), End::Stopped);
        QCOMPARE(slides(164.0, true, 0.0, 40.0, true), End::Stopped);
    }

    // As a film's filters change (V), mpv goes again to the picture that
    // shows, and hasn't said yet how far into the file it reads: as far as
    // before that counts, through a second press of V too, until a skip or
    // the next file.
    void whatWasReadBeforeMpvWentAgainCounts()
    {
        using End = ReadStops::End;
        QObject player;
        ReadStops *stops = ReadStops::of(&player);
        std::optional<endplace::Place> place;
        const auto now = [&] {
            place = endplace::Place{22.7, -1, 161116, 1.0, 0.04};
            return stops->howItEndedNow(22.7, 25.0, place, true);
        };
        stops->filtersChange(100000);
        QCOMPARE(now(), End::Unsure);   // mpv didn't go there again
        stops->mpvGoesAgain(22.7);
        QCOMPARE(now(), End::Stopped);
        QCOMPARE(place->readTo, 100000);
        stops->filtersChange(-1);
        QCOMPARE(now(), End::Stopped);
        stops->skipSent();
        QCOMPARE(now(), End::Unsure);
        QCOMPARE(place->readTo, -1);
        stops->forgetSkip();
        stops->filtersChange(160364);   // all read by then
        stops->mpvGoesAgain(22.7);
        QCOMPARE(now(), End::Unsure);
    }

    // A file whose frames a filter cuts (ContainerCrop.h) is decoded the
    // same way, its frames copied back to memory for the filter.
    void copyBackHwdecHandsFramesOverInMemory()
    {
        QCOMPARE(copyBackHwdec(hwdecOption()),
                 hwdecOption() == QLatin1String("auto-safe") ? QStringLiteral("auto-copy-safe")
                                                             : QStringLiteral("videotoolbox-copy"));
        QCOMPARE(copyBackHwdec(QStringLiteral("auto-safe")), QStringLiteral("auto-copy-safe"));
        QCOMPARE(copyBackHwdec(QStringLiteral("auto")), QStringLiteral("auto-copy"));
        QCOMPARE(copyBackHwdec(QStringLiteral("yes")), QStringLiteral("auto-copy"));
        QCOMPARE(copyBackHwdec(QStringLiteral("d3d11va")), QStringLiteral("d3d11va-copy"));
        QCOMPARE(copyBackHwdec(QStringLiteral("videotoolbox")), QStringLiteral("videotoolbox-copy"));
        // As they are: software, a copy mode already.
        QCOMPARE(copyBackHwdec(QStringLiteral("no")), QStringLiteral("no"));
        QCOMPARE(copyBackHwdec(QString()), QString());
        QCOMPARE(copyBackHwdec(QStringLiteral("auto-copy-safe")), QStringLiteral("auto-copy-safe"));
        QCOMPARE(copyBackHwdec(QStringLiteral("vaapi-copy")), QStringLiteral("vaapi-copy"));
        QCOMPARE(copyBackHwdec(QStringLiteral("auto-unsafe")), QStringLiteral("auto-copy-unsafe"));
        // A list: each entry.
        QCOMPARE(copyBackHwdec(QStringLiteral("vaapi,vdpau-copy,no")), QStringLiteral("vaapi-copy,vdpau-copy,no"));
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

    // HDR10 that lost its colour tags is shown as HDR10; everything else as
    // mpv shows it. The maps are mpv's video-dec-params as libmpv 0.37 and
    // 0.42 report them (gamma etc. "auto" when the file says nothing).
    void untaggedHdr10_data()
    {
        QTest::addColumn<QVariantMap>("params");
        QTest::addColumn<bool>("dolbyVision");
        QTest::addColumn<QString>("filter");
        const auto params = [](const char *gamma, const char *primaries, const char *matrix, double maxLuma,
                               double maxCll) {
            QVariantMap m{{QStringLiteral("pixelformat"), QStringLiteral("yuv420p10")},
                          {QStringLiteral("gamma"), QLatin1String(gamma)},
                          {QStringLiteral("primaries"), QLatin1String(primaries)},
                          {QStringLiteral("colormatrix"), QLatin1String(matrix)},
                          {QStringLiteral("colorlevels"), QStringLiteral("limited")}};
            if (maxLuma > 0)
                m.insert(QStringLiteral("max-luma"), maxLuma);
            if (maxCll > 0)
                m.insert(QStringLiteral("max-cll"), maxCll);
            return m;
        };
        // The brightness data goes into the filter too: mpv drops a file's HDR
        // data when a filter changes its transfer, and without it tone mapping
        // assumes the brightest possible master and shows the picture too dark.
        const QString all = QStringLiteral("format=gamma=pq:primaries=bt.2020:colormatrix=bt.2020-ncl");
        QVariantMap full = params("auto", "auto", "auto", 1000, 1000);
        full.insert(QStringLiteral("min-luma"), 0.005);
        full.insert(QStringLiteral("max-fall"), 400.0);
        QTest::newRow("HDR10, tags lost, all HDR data kept")
            << full << false << all + QStringLiteral(":min-luma=0.005:max-luma=1000:max_cll=1000:max_fall=400");
        QTest::newRow("HDR10, tags lost, mastering peak and brightest pixel")
            << params("auto", "auto", "auto", 1000, 1000) << false
            << all + QStringLiteral(":max-luma=1000:max_cll=1000");
        QTest::newRow("HDR10, tags lost, only content light level")
            << params("auto", "auto", "auto", 0, 400) << false << all + QStringLiteral(":max_cll=400");
        QTest::newRow("HDR10, tags lost, only the mastering display")
            << params("auto", "auto", "auto", 4000, 0) << false << all + QStringLiteral(":max-luma=4000");
        QTest::newRow("HDR10, tags lost, fractional values")
            << params("auto", "auto", "auto", 1000.5, 0) << false << all + QStringLiteral(":max-luma=1000.5");
        // mpv's filter takes 0 to 10000 nits, and refuses the whole filter
        // past that; files with bogus light levels (65535) exist.
        QTest::newRow("HDR10, tags lost, light level past what mpv takes")
            << params("auto", "auto", "auto", 1000, 65535) << false
            << all + QStringLiteral(":max-luma=1000:max_cll=10000");
        QTest::newRow("transfer lost, primaries and matrix kept")
            << params("auto", "bt.2020", "bt.2020-ncl", 1000, 0) << false
            << QStringLiteral("format=gamma=pq:max-luma=1000");
        QTest::newRow("tagged HDR10") << params("pq", "bt.2020", "bt.2020-ncl", 1000, 1000) << false << QString();
        QTest::newRow("tagged HLG with metadata") << params("hlg", "bt.2020", "bt.2020-ncl", 1000, 0) << false
                                                  << QString();
        QTest::newRow("tagged SDR with metadata") << params("bt.1886", "bt.709", "bt.709", 100, 0) << false
                                                  << QString();
        QTest::newRow("10-bit SDR, no tags, no HDR data") << params("auto", "auto", "auto", 0, 0) << false
                                                          << QString();
        QTest::newRow("Dolby Vision, tags lost") << params("auto", "auto", "auto", 1000, 1000) << true << QString();
        QTest::newRow("nothing reported") << QVariantMap() << false << QString();
        QVariantMap noKeys{{QStringLiteral("max-luma"), 1000.0}};
        QTest::newRow("older mpv without colour keys") << noKeys << false
                                                       << all + QStringLiteral(":max-luma=1000");
    }
    void untaggedHdr10()
    {
        QFETCH(QVariantMap, params);
        QFETCH(bool, dolbyVision);
        QFETCH(QString, filter);
        QCOMPARE(untaggedHdr10Filter(params, dolbyVision), filter);
    }

    // mpv's format filter takes the HDR data from 0.41 on; older mpv
    // refuses the colour filter (0.38-0.40 with an error line per file),
    // and 0.37 crashed after it.
    void formatFilterTakesHdrData_data()
    {
        QTest::addColumn<QString>("version");
        QTest::addColumn<bool>("takes");
        QTest::newRow("Ubuntu 24.04") << QStringLiteral("mpv 0.37.0") << false;
        QTest::newRow("older") << QStringLiteral("mpv 0.34.1") << false;
        QTest::newRow("0.38") << QStringLiteral("mpv v0.38.0") << false;
        QTest::newRow("0.40") << QStringLiteral("mpv 0.40.0") << false;
        QTest::newRow("a 0.40 git build") << QStringLiteral("mpv v0.40.0-123-gabcdef12") << false;
        QTest::newRow("0.41") << QStringLiteral("mpv v0.41.0") << true;
        QTest::newRow("the Windows and macOS builds") << QStringLiteral("mpv v0.42.0-248-g97f1d5071") << true;
        QTest::newRow("a later 1.x") << QStringLiteral("mpv 1.2.0") << true;
        QTest::newRow("unknown") << QString() << true;
    }
    void formatFilterTakesHdrData()
    {
        QFETCH(QString, version);
        QFETCH(bool, takes);
        QCOMPARE(playback::formatFilterTakesHdrData(version), takes);
    }

    // The colour filter as one more entry of a file's filter list.
    void mpvFilterEntry_data()
    {
        QTest::addColumn<QString>("filter");
        QTest::addColumn<QVariantMap>("entry");
        const auto entry = [](const char *name, const QVariantMap &params) {
            return QVariantMap{{QStringLiteral("name"), QLatin1String(name)}, {QStringLiteral("params"), params}};
        };
        QTest::newRow("colours with HDR data and a shape")
            << QStringLiteral("format=gamma=pq:primaries=bt.2020:max-luma=1000:max_cll=400:dw=320:dh=140")
            << entry("format", {{QStringLiteral("gamma"), QStringLiteral("pq")},
                                {QStringLiteral("primaries"), QStringLiteral("bt.2020")},
                                {QStringLiteral("max-luma"), QStringLiteral("1000")},
                                {QStringLiteral("max_cll"), QStringLiteral("400")},
                                {QStringLiteral("dw"), QStringLiteral("320")},
                                {QStringLiteral("dh"), QStringLiteral("140")}});
        QTest::newRow("a name alone") << QStringLiteral("format") << entry("format", {});
        QTest::newRow("nothing") << QString() << QVariantMap();
    }
    void mpvFilterEntry()
    {
        QFETCH(QString, filter);
        QFETCH(QVariantMap, entry);
        QCOMPARE(playback::mpvFilterEntry(filter), entry);
    }

    // The shape the colour filter must keep after a container's crop: the
    // part shown, in the decoder's pixel shape.
    void keepCroppedShape_data()
    {
        QTest::addColumn<QVariantMap>("params");
        QTest::addColumn<QString>("videoCrop");
        QTest::addColumn<QString>("options");
        const auto params = [](int w, int h, int dw, int dh, int cropW, int cropH) {
            QVariantMap m{{QStringLiteral("w"), w}, {QStringLiteral("h"), h},
                          {QStringLiteral("dw"), dw}, {QStringLiteral("dh"), dh}};
            if (cropW > 0) {
                m.insert(QStringLiteral("crop-w"), cropW);
                m.insert(QStringLiteral("crop-h"), cropH);
            }
            return m;
        };
        // mpv's own Matroska mark (20 rows off top and bottom) on a square
        // pixel 320x180 file: the reviewed case, 411 or 448 wide before.
        QTest::newRow("Matroska crop, square pixels")
            << params(320, 180, 320, 140, 320, 140) << QStringLiteral("320x140+0+0")
            << QStringLiteral(":dw=320:dh=140");
        QTest::newRow("wide pixels (16:9 PAL DVD, bars cut)")
            << params(720, 576, 1024, 432, 720, 432) << QStringLiteral("720x432+0+0")
            << QStringLiteral(":dw=1024:dh=432");
        QTest::newRow("tall pixels (4:3 NTSC DVD, sides cut)")
            << params(720, 480, 626, 480, 704, 480) << QStringLiteral("704x480+0+0")
            << QStringLiteral(":dw=704:dh=540");
        QTest::newRow("an MP4 crop: no mark on the frames")
            << params(1920, 1080, 1920, 1080, 0, 0) << QStringLiteral("1920x800+0+0")
            << QStringLiteral(":dw=1920:dh=800");
        QTest::newRow("no crop shown") << params(320, 180, 320, 140, 320, 140) << QString() << QString();
        QTest::newRow("an offset alone") << params(320, 180, 320, 140, 320, 140) << QStringLiteral("+0+0")
                                         << QString();
        QTest::newRow("nothing from the decoder") << QVariantMap() << QStringLiteral("320x140+0+0") << QString();
    }
    void keepCroppedShape()
    {
        QFETCH(QVariantMap, params);
        QFETCH(QString, videoCrop);
        QFETCH(QString, options);
        QCOMPARE(playback::keepCroppedShapeOptions(params, videoCrop), options);
    }

    // The shape the colour filter states for an untagged HDR10 file, from
    // mpv's own picture details (video-params) and the file's filters.
    void untaggedHdr10Shape_data()
    {
        QTest::addColumn<QVariantMap>("videoParams");
        QTest::addColumn<QVariantList>("filters");
        QTest::addColumn<QString>("videoCrop");
        QTest::addColumn<QString>("options");
        const auto params = [](int w, int h, int dw, int dh, int cropW, int cropH) {
            QVariantMap m{{QStringLiteral("w"), w}, {QStringLiteral("h"), h},
                          {QStringLiteral("dw"), dw}, {QStringLiteral("dh"), dh}};
            if (cropW > 0) {
                m.insert(QStringLiteral("crop-w"), cropW);
                m.insert(QStringLiteral("crop-h"), cropH);
            }
            return m;
        };
        // The container's crop filter, as mpv reports it back.
        const auto cut = [](int w, int h) {
            return QVariantList{QVariantMap{
                {QStringLiteral("name"), QStringLiteral("lavfi-crop")},
                {QStringLiteral("params"),
                 QVariantMap{{QStringLiteral("w"), QStringLiteral("min(%1,iw)").arg(w)},
                             {QStringLiteral("h"), QStringLiteral("min(%1,ih)").arg(h)},
                             {QStringLiteral("x"), QStringLiteral("0")},
                             {QStringLiteral("y"), QStringLiteral("20")},
                             {QStringLiteral("exact"), QStringLiteral("1")}}}}};
        };
        QTest::newRow("Matroska crop, square pixels")
            << params(320, 180, 320, 140, 320, 140) << cut(320, 140) << QStringLiteral("320x140+0+0")
            << QStringLiteral(":dw=320:dh=140");
        // The display size makes the pixels 3:2 (480 over the 320 shown).
        QTest::newRow("Matroska crop, wide pixels from the display size")
            << params(320, 180, 480, 140, 320, 140) << cut(320, 140) << QStringLiteral("320x140+0+0")
            << QStringLiteral(":dw=480:dh=140");
        // MP4: no mark on the frames, 3:2 pixels from the container.
        QTest::newRow("MP4 pixel shape and clean aperture")
            << params(320, 180, 480, 180, 0, 0) << cut(280, 140) << QStringLiteral("280x140+0+0")
            << QStringLiteral(":dw=420:dh=140");
        QTest::newRow("crop filter's size unreadable: the part shown")
            << params(320, 180, 480, 180, 0, 0)
            << QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("lavfi-crop")}}}
            << QStringLiteral("280x140+0+0") << QStringLiteral(":dw=420:dh=140");
        QTest::newRow("crop filter larger than the frame") << params(320, 180, 320, 180, 0, 0) << cut(400, 140)
                                                           << QString() << QStringLiteral(":dw=320:dh=140");
        // No cut: the whole frame's shape, for mpv to crop by its mark.
        QTest::newRow("crop left to mpv's mark") << params(320, 180, 320, 140, 320, 140) << QVariantList()
                                                 << QString() << QStringLiteral(":dw=320:dh=180");
        QTest::newRow("crop left to mpv's mark, wide pixels") << params(320, 180, 480, 140, 320, 140)
                                                              << QVariantList() << QString()
                                                              << QStringLiteral(":dw=480:dh=180");
        // Nothing for mpv to get wrong: left to it.
        QTest::newRow("no crop, square pixels") << params(320, 180, 320, 180, 320, 180) << QVariantList()
                                                << QString() << QString();
        QTest::newRow("no crop, wide pixels") << params(320, 180, 480, 180, 0, 0) << QVariantList() << QString()
                                              << QString();
        QTest::newRow("nothing from mpv") << QVariantMap() << cut(320, 140) << QStringLiteral("320x140+0+0")
                                          << QString();
    }
    void untaggedHdr10Shape()
    {
        QFETCH(QVariantMap, videoParams);
        QFETCH(QVariantList, filters);
        QFETCH(QString, videoCrop);
        QFETCH(QString, options);
        QCOMPARE(playback::untaggedHdr10Shape(videoParams, filters, videoCrop), options);
    }

    // The ProRes log from GitHub's macOS machine, shortened.
    void detectorCountsFailureBeforeFirstFrame()
    {
        HwdecFailureDetector d;
        d.fileStarted();
        d.logLine(QStringLiteral("ffmpeg/video"),
                  QStringLiteral("prores: vt decoder cb: output image buffer is null: -19092, reconfig 1"));
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::HardwareFailed);
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::None);   // once per file
    }

    void detectorIgnoresWorkingHardware()
    {
        HwdecFailureDetector d;
        d.fileStarted();
        QCOMPARE(d.hwdecReported(QStringLiteral("videotoolbox")), Outcome::HardwareWorked);
        // A damaged frame later in the file is not the decoder's fault.
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::None);
    }

    void detectorIgnoresSoftwareWithoutHardwareError()
    {
        HwdecFailureDetector d;
        d.fileStarted();   // e.g. VP8: no hardware decoder, or hwdec=no
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame!"));
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::None);
    }

    void detectorAcceptsAnotherHardwareDecoder()
    {
        HwdecFailureDetector d;   // Windows: d3d11va fails, nvdec works
        d.fileStarted();
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        QCOMPARE(d.hwdecReported(QStringLiteral("nvdec")), Outcome::HardwareWorked);
    }

    void detectorResetsPerFile()
    {
        HwdecFailureDetector d;
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::None);   // before any file
        d.fileStarted();
        d.logLine(QStringLiteral("vd"), QStringLiteral("Error while decoding frame (hardware decoding)!"));
        d.fileStarted();   // that file was replaced before its first frame
        QCOMPARE(d.hwdecReported(QStringLiteral("no")), Outcome::None);
    }

    // --- one damaged file against a broken decoder (hwdecmemory::record) ---
    // Each play goes through the detector with mpv's own log line, as in the
    // app (MpvPlayer::onHwdecCurrent), then into the settings.

    // One damaged file, opened again and again over days (and the app
    // restarted in between: the settings are the only memory), never sends
    // its codec to software. Each time, that file itself plays in software.
    void damagedFileAloneNeverRemembered()
    {
        Plays p;
        for (int day = 0; day < 5; ++day) {
            QCOMPARE(p.play(QStringLiteral("/films/damaged.mp4"), Fails, day),
                     hwdecmemory::Result::FirstFailure);
            QCOMPARE(p.remembered(day), QStringList());
        }
    }

    // A broken decoder fails on every file: the second, different file sends
    // the codec to software, and the app's next start leaves it out.
    void brokenDecoderRememberedOnSecondFile()
    {
        Plays p;
        QCOMPARE(p.play(QStringLiteral("/films/a.mp4"), Fails, 0), hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.remembered(0), QStringList());
        QCOMPARE(p.play(QStringLiteral("/films/b.mp4"), Fails, 1), hwdecmemory::Result::Remembered);
        QCOMPARE(p.remembered(1), QStringList{QStringLiteral("h264")});
        // The lone failure it started from is gone: no second trip later.
        QVERIFY(!hwdecmemory::anySuspect(p.s));
        // Still for 14 days from the second failure, as before.
        QCOMPARE(p.remembered(1 + hwdecmemory::kRememberDays - 1), QStringList{QStringLiteral("h264")});
        QCOMPARE(p.remembered(1 + hwdecmemory::kRememberDays), QStringList());
    }

    // A file the hardware decoder showed fine in between: the earlier
    // failure was that file's, so it is forgotten, and a later damaged file
    // starts again from one.
    void hardwareSuccessForgetsLoneFailure()
    {
        Plays p;
        QCOMPARE(p.play(QStringLiteral("/films/damaged.mp4"), Fails, 0), hwdecmemory::Result::FirstFailure);
        QVERIFY(hwdecmemory::anySuspect(p.s));
        QCOMPARE(p.play(QStringLiteral("/films/good.mp4"), Works, 0), hwdecmemory::Result::Cleared);
        QVERIFY(!hwdecmemory::anySuspect(p.s));
        QCOMPARE(p.play(QStringLiteral("/films/other-damaged.mp4"), Fails, 1),
                 hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.remembered(1), QStringList());
        // A success with nothing on record writes nothing.
        QCOMPARE(p.play(QStringLiteral("/films/good.mp4"), Works, 1), hwdecmemory::Result::Cleared);
        QCOMPARE(p.play(QStringLiteral("/films/good.mp4"), Works, 1), hwdecmemory::Result::Nothing);
    }

    // Codecs are counted apart: an H.264 failure and an HEVC failure are
    // one each, and a file with no hardware decoder at all counts for nothing.
    void failuresCountPerCodec()
    {
        Plays p;
        QCOMPARE(p.play(QStringLiteral("/films/a.mp4"), Fails, 0, QStringLiteral("h264")),
                 hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.play(QStringLiteral("/films/b.mkv"), Fails, 0, QStringLiteral("hevc")),
                 hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.play(QStringLiteral("/films/c.webm"), Software, 0, QStringLiteral("vp8")),
                 hwdecmemory::Result::Nothing);
        QCOMPARE(p.remembered(0), QStringList());
        QCOMPARE(p.play(QStringLiteral("/films/d.mkv"), Fails, 0, QStringLiteral("hevc")),
                 hwdecmemory::Result::Remembered);
        QCOMPARE(p.remembered(0), QStringList{QStringLiteral("hevc")});
    }

    // A lone failure keeps the same rules as a remembered codec: 14 days,
    // and only for the app version that saw it.
    void loneFailureExpires()
    {
        Plays p;
        QCOMPARE(p.play(QStringLiteral("/films/a.mp4"), Fails, 0), hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.play(QStringLiteral("/films/b.mp4"), Fails, hwdecmemory::kRememberDays),
                 hwdecmemory::Result::FirstFailure);
        p.version = QStringLiteral("0.2.0");
        QCOMPARE(p.play(QStringLiteral("/films/c.mp4"), Fails, hwdecmemory::kRememberDays),
                 hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.remembered(hwdecmemory::kRememberDays), QStringList());
    }

    void fileIdsTellFilesApart()
    {
        const QString a = hwdecmemory::fileId(QStringLiteral("/films/a.mp4"));
        QCOMPARE(a, hwdecmemory::fileId(QStringLiteral("/films/a.mp4")));
        QVERIFY(a != hwdecmemory::fileId(QStringLiteral("/films/b.mp4")));
        QVERIFY(!a.contains(QLatin1Char(' ')) && !a.isEmpty());
        QVERIFY(!a.contains(QStringLiteral("films")));   // no file names in the settings
    }

    // What mpv may be given to open: files, and links to a file or a web
    // stream, however they are written. Links of any other kind aren't
    // opened, nor those of the player's own streams, nor what only looks
    // like a web link.
    void filesAndWebStreamsMayOpen()
    {
        for (const char *path : {"/films/a.mp4", "C:/films/a.mp4", "\\\\server\\share\\a.mp4", "a.mp4", "-", "",
                                 "/films/http:/a.mp4", "/films/Part 1: The start.mkv", "av%3A//lavfi.mkv"})
            QVERIFY2(playback::mayOpen(QString::fromUtf8(path)), path);
        for (const char *scheme : {"file", "http", "https", "rtsp", "rtsps", "rtmp", "rtmps", "rtmpt", "rtmpe", "rtp", "srtp", "mms",
                                   "mmsh", "mmst", "srt", "HTTP", "Https", "FILE"})
            QVERIFY2(playback::mayOpen(QLatin1String(scheme) + QLatin1String("://example.com/live")), scheme);
        QVERIFY(playback::mayOpen(QStringLiteral("https://example.com/watch?next=av://other")));
        for (const char *scheme : {"av", "AV", "edl", "lavf", "ffmpeg", "memory", "archive", "fd", "vpwav", "VPWAV", "vpmidi",
                                   "vplinknotopened", "ftp", "smb", "", " http", "\thttp", "%68ttp", "xhttp", "httpx",
                                   "file:av", "file:http", "http:av", "http%"})
            QVERIFY2(!playback::mayOpen(QLatin1String(scheme) + QLatin1String("://example.com/live")), scheme);
    }

    // One file reached by another spelling of its path is still one file:
    // a damaged file opened through a link must not count as the second
    // failure. A copy is a second file (the Mac check relies on that).
    void fileIdsSameFileByAnyPath()
    {
        QTemporaryDir dir;
        const QString films = dir.filePath(QStringLiteral("films"));
        QVERIFY(QDir().mkpath(films));
        const QString a = films + QStringLiteral("/Damaged.mp4");
        const QString copy = films + QStringLiteral("/Copy.mp4");
        for (const QString &f : {a, copy}) {
            QFile file(f);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("not really a film");
        }
        const QString id = hwdecmemory::fileId(a);
        QCOMPARE(hwdecmemory::fileId(films + QStringLiteral("/../films/./Damaged.mp4")), id);
        QCOMPARE(hwdecmemory::fileId(QUrl::fromLocalFile(a).toString()), id);
        QVERIFY(hwdecmemory::fileId(copy) != id);
        // A URL is taken as written.
        QVERIFY(hwdecmemory::fileId(QStringLiteral("https://example.com/Damaged.mp4"))
                != hwdecmemory::fileId(QStringLiteral("https://example.com/damaged.mp4")));
#ifdef Q_OS_UNIX
        // A symbolic link to the file, and the file through a linked folder.
        const QString link = dir.filePath(QStringLiteral("link.mp4"));
        const QString shortcut = dir.filePath(QStringLiteral("shortcut"));
        QVERIFY(QFile::link(a, link));
        QVERIFY(QFile::link(films, shortcut));
        QCOMPARE(hwdecmemory::fileId(link), id);
        QCOMPARE(hwdecmemory::fileId(shortcut + QStringLiteral("/Damaged.mp4")), id);
        QCOMPARE(hwdecmemory::fileId(QUrl::fromLocalFile(link).toString()), id);

        // The rule end to end: the file fails, then fails again through the
        // link (no second file yet), then a different file fails.
        Plays p;
        QCOMPARE(p.play(a, Fails, 0), hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.play(link, Fails, 1), hwdecmemory::Result::FirstFailure);
        QCOMPARE(p.remembered(1), QStringList());
        QCOMPARE(p.play(copy, Fails, 2), hwdecmemory::Result::Remembered);
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // Their usual disks ignore case (a Mac disk formatted case-sensitive
        // has no such second spelling, so there is nothing to compare, and
        // there the app keeps case).
        for (const QString &other : {films + QStringLiteral("/DAMAGED.MP4"),
                                     dir.filePath(QStringLiteral("FILMS/damaged.mp4"))}) {
            if (QFileInfo::exists(other))
                QCOMPARE(hwdecmemory::fileId(other), id);
            else
                qInfo("case-sensitive disk: %s is no file", qPrintable(other));
        }
#else
        QVERIFY(hwdecmemory::fileId(films + QStringLiteral("/DAMAGED.MP4")) != id);
#endif
#ifdef Q_OS_WIN
        // Its 8.3 short name, where the disk keeps them.
        std::wstring shortName(MAX_PATH + 1, L'\0');
        const DWORD n = GetShortPathNameW(QDir::toNativeSeparators(a).toStdWString().c_str(), shortName.data(),
                                          DWORD(shortName.size()));
        if (n > 0 && n < shortName.size()) {
            const QString shortPath = QString::fromWCharArray(shortName.data(), int(n));
            qInfo("short name: %s", qPrintable(shortPath));
            QCOMPARE(hwdecmemory::fileId(shortPath), id);
        }
#endif
    }

    // The macOS rule on its own, on every computer, with each answer a Mac
    // disk can give: one Unicode form and case-folded, unless the disk keeps
    // case. (On a usual Mac disk the real-path lookup already gives back the
    // stored capitals and accents, so the test above can't see this rule.)
    void macPathKeyFoldsUnlessDiskKeepsCase()
    {
        // "Café" with the accent as a second character (NFD, as old Mac
        // disks store it) and as one character (NFC).
        const QString nfd = QStringLiteral("/Films/Cafe\u0301 DAMAGED.mp4");
        const QString nfc = QStringLiteral("/Films/Caf\u00e9 DAMAGED.mp4");
        const QString folded = QStringLiteral("/films/caf\u00e9 damaged.mp4");
        QVERIFY(nfd != nfc);
        for (const long answer : {0L, -1L}) {   // ignores case; can't tell
            QCOMPARE(hwdecmemory::mac::pathKey(nfd, answer), folded);
            QCOMPARE(hwdecmemory::mac::pathKey(nfc, answer), folded);
            QCOMPARE(hwdecmemory::mac::pathKey(folded, answer), folded);
        }
        // A case-sensitive disk: the path exactly as given.
        QCOMPARE(hwdecmemory::mac::pathKey(nfd, 1), nfd);
        QCOMPARE(hwdecmemory::mac::pathKey(nfc, 1), nfc);
        QCOMPARE(hwdecmemory::mac::pathKey(folded, 1), folded);
    }

    // The macOS step asks the disk about the path as the system spells it,
    // before any folding, and follows the answer.
    void macKeyAsksTheDiskAboutTheRealPath()
    {
        const QString path = QStringLiteral("/Films/Cafe\u0301 DAMAGED.mp4");   // no such file
        const QString folded = QStringLiteral("/films/caf\u00e9 damaged.mp4");
        const struct { long answer; QString key; } cases[] = {{1, path}, {0, folded}, {-1, folded}};
        for (const auto &c : cases) {
            fakeAnswer = c.answer;
            fakeAsked.clear();
            QCOMPARE(hwdecmemory::mac::key(path, &fakeCaseQuery), c.key);
            QCOMPARE(fakeAsked, QStringList{path});
        }
    }

    // A path through the Mac's own way to its data disk
    // (/System/Volumes/Data/Users/... for /Users/...) is the usual path when
    // both are the very same file, and only then. Here two folders stand in
    // for the two roots, and a hard link for the second way to one file.
    void macDataVolumePathIsTheSameFile()
    {
#ifdef Q_OS_UNIX
        using hwdecmemory::mac::withoutDataVolume;
        QTemporaryDir dir;
        const QString top = QFileInfo(dir.path()).canonicalFilePath();
        const QString data = top + QStringLiteral("/Data");
        const QString root = top + QStringLiteral("/root");
        QVERIFY(QDir().mkpath(data + QStringLiteral("/Users/me")));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/Users/me")));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/DataX/Users/me")));
        const QString same = QStringLiteral("/Users/me/Damaged.mp4");
        const QString other = QStringLiteral("/Users/me/Copy.mp4");
        const QString alone = QStringLiteral("/Users/me/Alone.mp4");
        QVERIFY(writeFile(data + same));
        QVERIFY(::link(QFile::encodeName(data + same).constData(), QFile::encodeName(root + same).constData()) == 0);
        QVERIFY(writeFile(data + other));
        QVERIFY(writeFile(root + other));   // same name, another file
        QVERIFY(writeFile(data + alone));
        QVERIFY(writeFile(top + QStringLiteral("/DataX") + same));
        // A folder whose name only starts like the data folder's.
        QVERIFY(QDir().mkpath(top + QStringLiteral("/rootX/Users/me")));
        QVERIFY(::link(QFile::encodeName(top + QStringLiteral("/DataX") + same).constData(),
                       QFile::encodeName(top + QStringLiteral("/rootX") + same).constData()) == 0);

        QCOMPARE(withoutDataVolume(data + same, data, root), root + same);
        QCOMPARE(withoutDataVolume(data + other, data, root), data + other);
        QCOMPARE(withoutDataVolume(data + alone, data, root), data + alone);
        QCOMPARE(withoutDataVolume(data + QStringLiteral("/Users/me/Gone.mp4"), data, root),
                 data + QStringLiteral("/Users/me/Gone.mp4"));
        QCOMPARE(withoutDataVolume(top + QStringLiteral("/DataX") + same, data, root),
                 top + QStringLiteral("/DataX") + same);   // only the whole folder name
        QCOMPARE(withoutDataVolume(root + same, data, root), root + same);
        // Nothing to do on this computer's own paths (no such data folder
        // here, or the path isn't under it).
        QCOMPARE(withoutDataVolume(data + same), data + same);
#else
        QSKIP("needs hard links and file numbers; only macOS calls it");
#endif
    }

    // On a Mac only: the app's real path through the Mac branch, with the
    // real disk's answer. Fails if that branch is left out, asks nothing,
    // ignores the answer, or doesn't fold a name the disk can't vouch for.
    void macFileKeyGoesThroughTheMacBranch()
    {
#ifdef Q_OS_MACOS
        QTemporaryDir dir;
        const QString films = dir.filePath(QStringLiteral("films"));
        QVERIFY(QDir().mkpath(films));
        const QString a = films + QStringLiteral("/Damaged Cafe\u0301.mp4");
        QVERIFY(writeFile(a));
        const QString canonical = QFileInfo(a).canonicalFilePath();
        QVERIFY(!canonical.isEmpty());

        // The real disk answers (0: ignores case, the usual Mac disk; 1:
        // formatted case-sensitive), and can't for a file that isn't there.
        const long answer = hwdecmemory::mac::caseSensitivity(canonical);
        qInfo("this Mac's disk %s case", answer == 1 ? "keeps" : answer == 0 ? "ignores" : "can't tell");
        QVERIFY2(answer == 0 || answer == 1, qPrintable(QString::number(answer)));
        QCOMPARE(hwdecmemory::mac::caseSensitivity(films + QStringLiteral("/Gone.mp4")), -1L);

        // The app's key is the Mac step's, folded unless the disk keeps case.
        const QString key = hwdecmemory::localFileKey(a);
        QCOMPARE(key, hwdecmemory::mac::key(canonical, &hwdecmemory::mac::caseSensitivity));
        QCOMPARE(key, answer == 1 ? canonical
                                  : canonical.normalized(QString::NormalizationForm_C).toCaseFolded());
        // It asks the disk about the real path, and follows the answer,
        // whichever kind of disk this Mac has.
        const struct { long answer; QString key; } cases[] = {
            {1, canonical},
            {0, canonical.normalized(QString::NormalizationForm_C).toCaseFolded()},
            {-1, canonical.normalized(QString::NormalizationForm_C).toCaseFolded()}};
        for (const auto &c : cases) {
            fakeAnswer = c.answer;
            fakeAsked.clear();
            QCOMPARE(hwdecmemory::localFileKey(a, &fakeCaseQuery), c.key);
            QCOMPARE(hwdecmemory::localFileKey(QUrl::fromLocalFile(a).toLocalFile(), &fakeCaseQuery), c.key);
            QCOMPARE(fakeAsked, (QStringList{canonical, canonical}));
        }

        // A file that is gone gets no help from the real-path lookup: only
        // the Mac branch makes these two spellings one file.
        const QString gone = films + QStringLiteral("/GONE Cafe\u0301.MP4");
        const QString goneOther = films + QStringLiteral("/gone caf\u00e9.mp4");
        QVERIFY(!QFileInfo::exists(gone) && !QFileInfo::exists(goneOther));
        QCOMPARE(hwdecmemory::localFileKey(gone),
                 QDir::cleanPath(gone).normalized(QString::NormalizationForm_C).toCaseFolded());
        QCOMPARE(hwdecmemory::fileId(gone), hwdecmemory::fileId(goneOther));

        // The same file through the system's path to the data disk (macOS
        // 10.15 and later).
        const QString viaData = QStringLiteral("/System/Volumes/Data") + canonical;
        if (QFileInfo::exists(viaData)) {
            QCOMPARE(hwdecmemory::fileId(viaData), hwdecmemory::fileId(a));
            QCOMPARE(hwdecmemory::fileId(QUrl::fromLocalFile(viaData).toString()), hwdecmemory::fileId(a));
        } else {
            qInfo("no %s here: nothing to compare", qPrintable(viaData));
        }
#else
        QCOMPARE(hwdecmemory::mac::caseSensitivity(QDir::tempPath()), -1L);
        QSKIP("macOS only: the Mac branch isn't built here");
#endif
    }

    // On Windows a file is named by the path the system gives for the open
    // file (windowspaths::finalPath()). It is opened by its long-path form,
    // so a path of 260 characters or more is found too, where plain
    // CreateFileW refuses it; shorter paths go as before. Runs everywhere,
    // with a stand-in as strict as a real PC.
    void windowsFinalPathOpensLongPaths()
    {
        using windowspaths::finalPath;
        const QString dir = QStringLiteral("C:/Users/me/Videos/Ünï ✨ ") + QString(120, QLatin1Char('x'))
                            + QLatin1Char('/') + QString(120, QLatin1Char('y'));
        const QString film = dir + QStringLiteral("/Film #1.mp4");
        QVERIFY(film.size() > 260);
        QString winFilm = film;
        winFilm.replace(QLatin1Char('/'), QLatin1Char('\\'));

        strictAsked.clear();
        QCOMPARE(finalPath(film, &strictOpen), film);
        QCOMPARE(strictAsked, QStringList{QStringLiteral("\\\\?\\") + winFilm});
        // Backslashes, "." and ".." in what it is given: the same file.
        QCOMPARE(finalPath(winFilm, &strictOpen), film);
        QCOMPARE(finalPath(dir + QStringLiteral("/sub/../Film #1.mp4"), &strictOpen), film);
        QCOMPARE(finalPath(dir + QStringLiteral("/./Film #1.mp4"), &strictOpen), film);
        // Already a device path.
        QCOMPARE(finalPath(QStringLiteral("\\\\?\\") + winFilm, &strictOpen), film);
        // Just at the limit: 260 characters.
        const QString at260 = QStringLiteral("C:/") + QString(253, QLatin1Char('z')) + QStringLiteral(".mp4");
        QCOMPARE(at260.size(), 260);
        QCOMPARE(finalPath(at260, &strictOpen), at260);
        // A long path on a network share.
        const QString share = QStringLiteral("//server/share/") + QString(150, QLatin1Char('s'))
                              + QLatin1Char('/') + QString(150, QLatin1Char('t')) + QStringLiteral("/a.mp4");
        strictAsked.clear();
        QCOMPARE(finalPath(share, &strictOpen), share);
        QCOMPARE(strictAsked.size(), 1);
        QVERIFY2(strictAsked.first().startsWith(QLatin1String("\\\\?\\UNC\\server\\share\\")),
                 qPrintable(strictAsked.first()));

        // Short paths are asked about as before: backslashes, no prefix.
        strictAsked.clear();
        QCOMPARE(finalPath(QStringLiteral("C:/Users/me/Videos/Café #1.mp4"), &strictOpen),
                 QStringLiteral("C:/Users/me/Videos/Café #1.mp4"));
        QCOMPARE(strictAsked, QStringList{QStringLiteral("C:\\Users\\me\\Videos\\Café #1.mp4")});
        QCOMPARE(finalPath(QStringLiteral("//server/share/a.mp4"), &strictOpen),
                 QStringLiteral("//server/share/a.mp4"));
        QCOMPARE(strictAsked.last(), QStringLiteral("\\\\server\\share\\a.mp4"));

        // A file that can't be opened has no such path.
        QCOMPARE(finalPath(film, [](const QString &) { return QString(); }), QString());
#ifndef Q_OS_WIN
        QCOMPARE(windowspaths::systemFinalPath(QStringLiteral("C:\\a.mp4")), QString());
#endif
    }

    // On Windows only: the file's id really goes through finalPath() with
    // the long-path form, on a real file whose path is over 260 characters,
    // with the strict stand-in in front of the real system. Fails if
    // localFileKey() leaves it out or asks for the long file without the
    // prefix (a real PC refuses that; Wine doesn't, hence the stand-in).
    void windowsFileKeyFindsLongPaths()
    {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString folder = dir.path();
        for (int i = 0; folder.size() < 300; ++i)
            folder += QLatin1Char('/') + QString::number(i) + QStringLiteral(" Ünï ✨ ")
                      + QString(90, QLatin1Char('d'));
        QVERIFY(QDir().mkpath(folder));
        const QString film = folder + QStringLiteral("/Damaged #1.mp4");
        const QString shortFilm = dir.filePath(QStringLiteral("Short #1.mp4"));
        QVERIFY(film.size() > 300);
        for (const QString &f : {film, shortFilm}) {
            QFile file(f);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("not really a film");
        }
        const StrictOnSystem onSystem;
        // A short path: the system's own answer, through the stand-in.
        const QString shortAnswer = windowspaths::finalPath(shortFilm, &strictOpen);
        QVERIFY2(!shortAnswer.isEmpty(), "the system didn't give the path of a short one");
        QCOMPARE(hwdecmemory::localFileKey(shortFilm, &hwdecmemory::mac::caseSensitivity, &strictOpen),
                 shortAnswer.toCaseFolded());
        // The long one: asked for by its long-path form.
        strictAsked.clear();
        const QString key = hwdecmemory::localFileKey(film, &hwdecmemory::mac::caseSensitivity, &strictOpen);
        QCOMPARE(strictAsked.size(), 1);
        QVERIFY2(strictAsked.first().startsWith(QLatin1String("\\\\?\\")), qPrintable(strictAsked.first()));
        const QString answered = windowspaths::finalPath(film, &strictOpen);
        // Wine (9.0) opens the long file, but its GetFinalPathNameByHandleW
        // can't give a path over MAX_PATH (ERROR_MORE_DATA, whatever the
        // buffer); Windows itself can. There the id falls back to the real
        // path, as for a file that can't be opened.
        const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
        if (answered.isEmpty() && wine) {
            qInfo("Wine gives no final path over MAX_PATH: the id uses the real path");
            QCOMPARE(key, QFileInfo(film).canonicalFilePath().toCaseFolded());
        } else {
            QVERIFY2(!answered.isEmpty(), "the system didn't give the path of the long one");
            QCOMPARE(key, answered.toCaseFolded());
        }
        QCOMPARE(key, hwdecmemory::localFileKey(film));
        QCOMPARE(hwdecmemory::fileId(film), hwdecmemory::fileId(QUrl::fromLocalFile(film).toString()));
#else
        QSKIP("Windows only: the Windows branch isn't built here");
#endif
    }

    // The list the app kept before this rule (one failure was enough, maybe
    // one damaged file) is dropped: those codecs try hardware again.
    void oldOneFailureListDropped()
    {
        QTemporaryDir dir;
        QSettings s(dir.filePath(QStringLiteral("t.ini")), QSettings::IniFormat);
        const QDateTime now = QDateTime(QDate(2026, 12, 6), QTime(6, 0), QTimeZone::utc());
        s.setValue(QLatin1String(hwdecmemory::kLegacyGroup) + QStringLiteral("/h264"),
                   QStringLiteral("2026-12-06T00:00:00Z 0.1.0"));
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), now).isEmpty());
        QVERIFY(!s.childGroups().contains(QLatin1String(hwdecmemory::kLegacyGroup)));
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
        const QString group = QLatin1String(hwdecmemory::kSettingsGroup) + QLatin1Char('/');
        s.setValue(group + QStringLiteral("h264"), QStringLiteral("not a date"));
        s.setValue(group + QStringLiteral("vp9"), 42);
        // From the future (clock was wrong): not trusted.
        s.setValue(group + QStringLiteral("av1"), QStringLiteral("2030-01-01T00:00:00Z 0.1.0"));
        // Lone failures likewise.
        const QString suspects = QLatin1String(hwdecmemory::kSuspectGroup) + QLatin1Char('/');
        s.setValue(suspects + QStringLiteral("hevc"), QStringLiteral("2030-01-01T00:00:00Z 0.1.0 abc"));
        s.setValue(suspects + QStringLiteral("vp9"), QStringLiteral("junk"));
        const QDateTime now = QDateTime(QDate(2026, 12, 6), QTime(6, 0), QTimeZone::utc());
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), now).isEmpty());
        hwdecmemory::remember(s, QString(), QStringLiteral("0.1.0"), now);
        hwdecmemory::remember(s, QStringLiteral("a/b"), QStringLiteral("0.1.0"), now);
        QVERIFY(hwdecmemory::load(s, QStringLiteral("0.1.0"), now).isEmpty());
        QVERIFY(!hwdecmemory::anySuspect(s));
        // A future-dated lone failure is no first failure: the next one is.
        QCOMPARE(hwdecmemory::record(s, Outcome::HardwareFailed, QStringLiteral("hevc"),
                                     hwdecmemory::fileId(QStringLiteral("/x.mkv")), QStringLiteral("0.1.0"), now),
                 hwdecmemory::Result::FirstFailure);
        QCOMPARE(hwdecmemory::record(s, Outcome::HardwareFailed, QStringLiteral("a/b"),
                                     hwdecmemory::fileId(QStringLiteral("/y.mkv")), QStringLiteral("0.1.0"), now),
                 hwdecmemory::Result::Nothing);
    }

    // A sound track mpv has no decoder for gives way to one it has
    // (src/player/SoundChoice.h), chosen in mpv's own order; every other
    // file is left as mpv chooses.
    void soundChoicePassesOverTracksWithNoDecoder()
    {
        using soundchoice::playableInstead;
        const QSet<QString> decoders{QStringLiteral("aac"), QStringLiteral("opus"), QStringLiteral("h264")};
        const auto sound = [](int id, const QString &codec, bool isDefault = false) {
            QVariantMap t{{QStringLiteral("type"), QStringLiteral("audio")}, {QStringLiteral("id"), id},
                          {QStringLiteral("default"), isDefault}};
            if (!codec.isNull())
                t.insert(QStringLiteral("codec"), codec);
            return t;
        };
        const QVariantMap video{{QStringLiteral("type"), QStringLiteral("video")}, {QStringLiteral("id"), 1},
                                {QStringLiteral("codec"), QStringLiteral("h264")}};

        // An iPhone's: APAC first and default (a codec FFmpeg 8.0 can't
        // name, or that newer FFmpeg names and can't decode), stereo after.
        QCOMPARE(playableInstead({video, sound(1, QString(), true), sound(2, QStringLiteral("aac"))}, decoders), 2);
        QCOMPARE(playableInstead({video, sound(1, QStringLiteral(""), true), sound(2, QStringLiteral("aac"))}, decoders), 2);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac"), true), sound(2, QStringLiteral("aac"))}, decoders), 2);
        // Neither default: the lowest id would be chosen, so the next.
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac")), sound(2, QStringLiteral("aac"))}, decoders), 2);
        // Among those that can be decoded, mpv's choice: the default one,
        // then one not marked dependent, then the lowest id.
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac"), true), sound(2, QStringLiteral("aac")),
                                  sound(3, QStringLiteral("opus"), true)}, decoders), 3);
        QVariantMap dependent = sound(2, QStringLiteral("aac"));
        dependent.insert(QStringLiteral("dependent"), true);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac")), dependent, sound(3, QStringLiteral("opus"))},
                                 decoders), 3);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac")), sound(3, QStringLiteral("opus")),
                                  sound(2, QStringLiteral("aac"))}, decoders), 2);
        // A song from a file of its own comes first, as in mpv.
        QVariantMap external = sound(3, QStringLiteral("apple_apac"));
        external.insert(QStringLiteral("external"), true);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("aac"), true), external, sound(2, QStringLiteral("opus"))},
                                 decoders), 1);

        // Left to mpv: the track it would choose can be decoded (Apple's
        // own layout, stereo enabled first), or none can, or there is no
        // sound, or the decoders aren't known, or tracks belong to programs.
        QCOMPARE(playableInstead({video, sound(1, QStringLiteral("aac"), true), sound(2, QStringLiteral("apple_apac"))},
                                 decoders), 0);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac")), sound(2, QStringLiteral("aac"), true)}, decoders), 0);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac"), true), sound(2, QString())}, decoders), 0);
        QCOMPARE(playableInstead({video}, decoders), 0);
        QCOMPARE(playableInstead({}, decoders), 0);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac"), true), sound(2, QStringLiteral("aac"))}, {}), 0);
        QVariantMap inProgram = sound(2, QStringLiteral("aac"));
        inProgram.insert(QStringLiteral("program-id"), 1);
        QCOMPARE(playableInstead({sound(1, QStringLiteral("apple_apac"), true), inProgram}, decoders), 0);

        // mpv's decoder list, as it gives it.
        const QVariantList list{QVariantMap{{QStringLiteral("codec"), QStringLiteral("aac")},
                                            {QStringLiteral("driver"), QStringLiteral("aac_fixed")}},
                                QVariantMap{{QStringLiteral("codec"), QStringLiteral("aac")},
                                            {QStringLiteral("driver"), QStringLiteral("aac")}},
                                QVariantMap{{QStringLiteral("codec"), QStringLiteral("opus")}}};
        QCOMPARE(soundchoice::decoderCodecs(list), (QSet<QString>{QStringLiteral("aac"), QStringLiteral("opus")}));

        // Languages asked for (--mpv-option=alang=…) are mpv's to weigh, where
        // another track has one of them that counts as much, or more.
        const auto spoken = [&](int id, const char *language) {
            QVariantMap t = sound(id, QStringLiteral("opus"));
            t.insert(QStringLiteral("lang"), QLatin1String(language));
            return t;
        };
        const QVariantList two{video, spoken(1, "eng"), spoken(2, "jpn")};
        using soundchoice::languageAllows;
        QVERIFY(languageAllows(two, 1, QString()));
        QVERIFY(languageAllows(two, 1, QStringLiteral("eng,jpn")));
        QVERIFY(!languageAllows(two, 1, QStringLiteral("jpn,eng")));
        QVERIFY(!languageAllows(two, 1, QStringLiteral("ja")));
        QVERIFY(languageAllows(two, 1, QStringLiteral("en-GB")));
        QVERIFY(languageAllows(two, 1, QStringLiteral("fr")));
        QVERIFY(languageAllows({video, spoken(1, "eng"), spoken(2, "eng")}, 1, QStringLiteral("en")));
        QVERIFY(!languageAllows({video, spoken(1, "en-US"), spoken(2, "en-GB")}, 1, QStringLiteral("en-GB")));
        QVERIFY(!languageAllows({video, sound(1, QStringLiteral("opus")), spoken(2, "eng")}, 1, QStringLiteral("en")));
        QVERIFY(languageAllows({video, spoken(1, "eng")}, 1, QStringLiteral("jpn")));

        // Once mpv has chosen: no sound played, and none could be decoded.
        const auto selected = [](QVariantMap t) {
            t.insert(QStringLiteral("selected"), true);
            return t;
        };
        using soundchoice::noSoundDecodable;
        QVERIFY(noSoundDecodable({video, sound(1, QString(), true)}, decoders));
        QVERIFY(noSoundDecodable({video, sound(1, QStringLiteral("apple_apac")), sound(2, QString())}, decoders));
        QVERIFY(!noSoundDecodable({video, selected(sound(1, QStringLiteral("aac")))}, decoders));
        // Its sound could be decoded but didn't play (the device failed).
        QVERIFY(!noSoundDecodable({video, sound(1, QStringLiteral("aac"))}, decoders));
        QVERIFY(!noSoundDecodable({video, sound(1, QStringLiteral("apple_apac")), sound(2, QStringLiteral("aac"))},
                                  decoders));
        QVERIFY(!noSoundDecodable({video}, decoders));
        QVERIFY(!noSoundDecodable({video, sound(1, QString())}, {}));
        QVERIFY(soundchoice::soundUnplayed({video, sound(1, QStringLiteral("aac"))}));
        QVERIFY(!soundchoice::soundUnplayed({video, selected(sound(1, QStringLiteral("aac")))}));
        QVERIFY(!soundchoice::soundUnplayed({video}));
    }

    // The options reach libmpv (Render mode needs no window until a file
    // plays): one failed hardware frame is enough, and a remembered codec is
    // left out of hwdec-codecs.
    void renderPlayerSetsOptions()
    {
        // Settings of this process alone, in a test folder (OwnSettings.h).
        ownsettings::use(QStringLiteral("tst_playback"));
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

        // An entry of the old one-failure list (maybe one damaged file) no
        // longer keeps a codec from hardware, and is deleted.
        settings.clear();
        settings.setValue(QLatin1String(hwdecmemory::kLegacyGroup) + QStringLiteral("/hevc"),
                          QDateTime::currentDateTimeUtc().toString(Qt::ISODate) + QLatin1Char(' ')
                              + QCoreApplication::applicationVersion());
        settings.sync();
        {
            MpvPlayer player(MpvPlayer::Mode::Render);
            QVERIFY(player.hwdecFailedCodecs().isEmpty());
            QVERIFY(player.getMpvProperty(QStringLiteral("hwdec-codecs")).toString()
                        .split(QLatin1Char(',')).contains(QStringLiteral("hevc")));
        }
        settings.sync();
        QVERIFY(!settings.childGroups().contains(QLatin1String(hwdecmemory::kLegacyGroup)));
        ownsettings::remove();
    }
};

QTEST_GUILESS_MAIN(TestPlayback)
#include "tst_playback.moc"
