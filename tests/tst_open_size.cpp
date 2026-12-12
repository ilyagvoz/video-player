// The window opens at the size its first video is fitted to, rather than at
// the last video's, to jump to the new size, black, a moment later
// (MainWindow::showForFile(), WindowSizer::showFittedTo()). And the size
// read from a file's header (videoprobe::displaySize()) is the size mpv
// shows the picture at: turned, its pixels made square, its clean aperture
// cut out, as the automatic Fit will see it once the video plays.
//
// No display needed: the window is never drawn into (offscreen). On Linux
// it runs on a virtual X display all the same, with no picture either
// (MpvVideoWidget::setNoRendererForTest()): Qt 6.4, Linux CI's, crashes
// drawing such a window offscreen (tests/CMakeLists.txt).

#include "OwnSettings.h"
#include "player/MpvVideoWidget.h"
#include "player/VideoProbe.h"
#include "sizing/WindowSizing.h"
#include "player/MpvPlayer.h"
#include "playlist/Playlist.h"
#include "ui/MainWindow.h"
#include "ui/WindowSizer.h"

#include <QSettings>
#include <QTest>

#include <cmath>

#include <memory>

namespace {
QString data(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}
} // namespace

class TestOpenSize : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        ownsettings::use(QStringLiteral("tst_open_size"));
        MpvVideoWidget::setNoRendererForTest(true);   // as offscreen, also on a display
    }
    void cleanupTestCase() { ownsettings::remove(); }
    void cleanup()
    {
        videoprobe::setForTest(nullptr);
        QSettings().clear();
    }

    // Sizes as mpv reports them for these clips (MpvPlayer::videoSize()).
    void headerSizeIsMpvs_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("size");
        // Matroska and WebM: read on every system.
        QTest::newRow("Matroska") << data("hevc10_160x90.mkv") << QSize(160, 90);
        QTest::newRow("Matroska, cropped") << data("color_640x480_pixelcrop352.mkv") << QSize(640, 352);
        QTest::newRow("Matroska, cropped unevenly") << data("pixelcrop_uneven_320x240.mkv") << QSize(280, 180);
        QTest::newRow("Matroska, letterbox cropped") << data("bars_letterbox_pixelcrop.mkv") << QSize(640, 340);
        QTest::newRow("Matroska, plain") << data("color_640x360.mkv") << QSize(640, 360);
        QTest::newRow("Matroska, 4:3 display size") << data("color_640x360_aspect43.mkv") << QSize(640, 480);
        QTest::newRow("Matroska, 2.35:1 display size") << data("color_640x360_aspect235.mkv") << QSize(846, 360);
        QTest::newRow("Matroska, turned 90") << data("color_640x360_rotated90.mkv") << QSize(360, 640);
        QTest::newRow("Matroska, tall pixels") << data("color_720x480_tallpixels.mkv") << QSize(720, 540);
        QTest::newRow("Matroska, wide pixels") << data("color_720x480_widepixels.mkv") << QSize(853, 480);
        QTest::newRow("Matroska, wide pixels, turned 270") << data("color_720x480_widepixels_rotated270.mkv") << QSize(568, 720);
        QTest::newRow("WebM") << data("color_640x360.webm") << QSize(640, 360);
        QTest::newRow("Matroska, wide pixels, cropped") << data("hdr_pq_untagged_wide_pixelcrop.mkv") << QSize(480, 140);
        // QuickTime and MP4: macOS only (AVFoundation).
        QTest::newRow("plain") << data("clip_160x90.mp4") << QSize(160, 90);
        QTest::newRow("turned 270") << data("color_1280x720_rotated270.mp4") << QSize(720, 1280);
        QTest::newRow("turned 90") << data("color_160x90_rotated90.mp4") << QSize(90, 160);
        QTest::newRow("upright") << data("color_720x1280.mp4") << QSize(720, 1280);
        QTest::newRow("anamorphic") << data("color_1440x1080_anamorphic.mp4") << QSize(1920, 1080);
        QTest::newRow("wide pixels") << data("color_720x480_widepixels.mp4") << QSize(853, 480);
        QTest::newRow("tall pixels") << data("color_720x480_tallpixels.mp4") << QSize(720, 540);
        QTest::newRow("wide pixels, turned") << data("color_720x480_widepixels_rotated90.mp4") << QSize(568, 720);
        QTest::newRow("4:3 pixels") << data("color_720x576_43pixels.mp4") << QSize(768, 576);
        QTest::newRow("clean aperture") << data("color_640x480_clap352.mp4") << QSize(640, 352);
        QTest::newRow("pixel shape and aperture") << data("hdr_pq_untagged_pasp_clap.mp4") << QSize(420, 140);
        QTest::newRow("QuickTime") << data("hdr_hlg.mov") << QSize(320, 180);
        QTest::newRow("ProRes") << data("prores_1s.mov") << QSize(160, 90);
        QTest::newRow("4K") << data("color_3840x2160.mp4") << QSize(3840, 2160);
    }
    void headerSizeIsMpvs()
    {
        QFETCH(QString, file);
        QFETCH(QSize, size);
#ifndef Q_OS_MACOS
        if (!file.endsWith(QLatin1String(".mkv")) && !file.endsWith(QLatin1String(".webm")))
            QSKIP("only macOS reads an MP4 or QuickTime file's size from its header (AVFoundation)");
#endif
        QCOMPARE(videoprobe::displaySize(file, 2000), size);
        // And without waiting, as the window asks while it plays.
        QSize later;
        QObject context;
        videoprobe::displaySizeLater(file, &context, [&later](const QSize &s) { later = s.isValid() ? s : QSize(0, 0); });
        QTRY_VERIFY(!later.isEmpty() || later == QSize(0, 0));
        QCOMPARE(later, size);
    }

    // Formats it doesn't read, sound alone, no file: no size, so the
    // window opens as it was.
    void noSizeForTheRest()
    {
        QCOMPARE(videoprobe::displaySize(data("tone.mp3"), 2000), QSize());
        QCOMPARE(videoprobe::displaySize(data("does-not-exist.mp4"), 2000), QSize());
        QCOMPARE(videoprobe::displaySize(QStringLiteral("https://example.com/a.mp4"), 2000), QSize());
    }

    // Opened with a tall video after a wide one: the window opens tall,
    // its video area the video's shape, at the size the Fit button makes.
    void opensAtTheFittedSize()
    {
        videoprobe::setForTest([](const QString &) { return QSize(720, 1280); });
        MainWindow window;
        window.useAppDefaults();
        window.setAutoFit(true);   // ticked in the menu: off by default
        const QSize before = window.size();
        QVERIFY(before.width() > before.height());   // as last time: wide
        window.showForFile(data("color_720x1280.mp4"));
        QVERIFY(window.isVisible());
        const QSize area = window.size();
        QVERIFY2(area.height() > area.width(), qPrintable(QStringLiteral("%1x%2").arg(area.width()).arg(area.height())));
        // Near 9:16 (the offscreen screen's frame and steps leave Fit a
        // pixel's choice or a few; the exact size is Fit's, tst_sizing).
        const double shape = double(area.width()) / area.height();
        QVERIFY2(std::abs(shape - 720.0 / 1280.0) < 0.03,
                 qPrintable(QStringLiteral("%1x%2 isn't 9:16").arg(area.width()).arg(area.height())));
    }

    // A tall video picked in a wide window that is already open: the window
    // is fitted to it as it is asked for, from its header, before its first
    // picture. (No picture here: the window's video can't be shown
    // offscreen, so the automatic Fit, which waits for one, never comes.)
    void fitsAheadWhenOpen()
    {
        videoprobe::setForTest([](const QString &path) {
            return path.endsWith(QLatin1String("tall.mp4")) ? QSize(720, 1280) : QSize(1280, 720);
        });
        MainWindow window;
        window.useAppDefaults();
        window.setAutoFit(true);
        window.showForFile(data("wide.mp4"));
        QVERIFY(window.width() > window.height());
        window.player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        window.openFiles({data("chirp_30s.mp4")});   // anything, as the tall one stands in for it
        QTest::qWait(50);
        // As a pick in the list: the file is the tall one, by its name.
        window.playlist()->insert(0, {data("tall.mp4")});
        window.playRow(0);
        QTRY_VERIFY2(window.height() > window.width(),
                     qPrintable(QStringLiteral("%1x%2").arg(window.width()).arg(window.height())));
    }

    // With the automatic Fit off, or no size known, it opens as it was.
    void opensAsItWasOtherwise_data()
    {
        QTest::addColumn<bool>("autoFit");
        QTest::addColumn<QSize>("video");
        QTest::newRow("automatic Fit off") << false << QSize(720, 1280);
        QTest::newRow("size unknown") << true << QSize();
    }
    void opensAsItWasOtherwise()
    {
        QFETCH(bool, autoFit);
        QFETCH(QSize, video);
        QSettings().setValue(QStringLiteral("view/autoFit"), autoFit);
        videoprobe::setForTest([video](const QString &) { return video; });
        MainWindow window;
        window.useAppDefaults();
        const QSize before = window.size();
        window.showForFile(data("color_720x1280.mp4"));
        QVERIFY(window.isVisible());
        QCOMPARE(window.size(), before);
    }
};

QTEST_MAIN(TestOpenSize)
#include "tst_open_size.moc"
