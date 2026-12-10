// The owner's window-size features in the real window (docs/sizing.md):
//
//  1. Each video that starts is fitted by itself: the window becomes as large
//     as the screen allows with the video filling it, no black bar on any
//     side. With that turned off, the window keeps the size the user gave
//     it, whatever file is opened, and the picture is scaled to fill it.
//  2. The Fit button does the same when pressed.
//  3. The window comes back at its size and place after a restart.
//
// Most tests here turn the automatic Fit off, to try the rest one at a time.
//
// The picture is checked in the pixels mpv actually drew, with solid-colour
// clips: a bar is a black row or column at the picture's edge.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run, as CI does; on Windows and macOS it runs on the real
// desktop). Sound goes nowhere (ao=null). With VP_REQUIRE_PIXELS=1 in the
// environment (as on CI), a machine where mpv draws nothing fails instead of
// skipping the pixel checks.

#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "sizing/WindowMemory.h"
#include "ui/MainWindow.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTest>

#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

/// Size, as the user would set it, that matches none of the clips' shapes:
/// every clip shows bars in it before Fit.
constexpr QSize kUserSize(820, 380);

bool isBlack(QRgb c)
{
    return qRed(c) < 40 && qGreen(c) < 40 && qBlue(c) < 40;
}

/// Black pixels on the outermost rows and columns of `img`.
struct EdgeBars
{
    int top = 0, bottom = 0, left = 0, right = 0;
    int total() const { return top + bottom + left + right; }
};

EdgeBars blackEdges(const QImage &img)
{
    EdgeBars e;
    const int w = img.width(), h = img.height();
    for (int x = 0; x < w; ++x) {
        e.top += isBlack(img.pixel(x, 0));
        e.bottom += isBlack(img.pixel(x, h - 1));
    }
    for (int y = 0; y < h; ++y) {
        e.left += isBlack(img.pixel(0, y));
        e.right += isBlack(img.pixel(w - 1, y));
    }
    return e;
}

QString describe(const EdgeBars &e)
{
    return QStringLiteral("black edge pixels: top %1, bottom %2, left %3, right %4")
        .arg(e.top).arg(e.bottom).arg(e.left).arg(e.right);
}

QString describe(const QRect &r)
{
    return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

/// The window's client area plus its title bar: what Fit keeps on screen.
QRect visiblePart(const QWidget *w)
{
    const QRect g = w->geometry();
    return g.adjusted(0, -(g.top() - w->frameGeometry().top()), 0, 0);
}

bool pixelsRequired()
{
    return qEnvironmentVariableIntValue("VP_REQUIRE_PIXELS") != 0;
}

} // namespace

/// Runs a helper and ends the test function if the helper failed or skipped
/// (QVERIFY and QSKIP inside a helper only leave the helper).
#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed() || m_stopped)                                               \
            return;                                                                                \
    } while (false)

class TestWindowSize : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        // As in main.cpp: mpv's renderer needs a 3.2 core profile on macOS.
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        QGuiApplication::setQuitOnLastWindowClosed(false);   // a test closes the window
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_window_size"));
        QSettings().clear();
        const QScreen *screen = QGuiApplication::primaryScreen();
        QVERIFY(screen);
        qInfo("Screen %s: %dx%d, available %s, scaling %.2f, platform %s", qPrintable(screen->name()),
              screen->geometry().width(), screen->geometry().height(),
              qPrintable(describe(screen->availableGeometry())), screen->devicePixelRatio(),
              qPrintable(QGuiApplication::platformName()));
    }

    void init()
    {
        m_stopped = false;
    }

    void cleanup()
    {
        m_video = nullptr;
        m_window.reset();
        QSettings().remove(QLatin1String(sizing::kSettingsGroup));
    }

    void firstStartGetsTheDefaultSize()
    {
        STEP(openWindow());
        const QRect available = m_window->screen()->availableGeometry();
        if (available.width() >= 1000 && available.height() >= 700)
            QCOMPARE(m_window->size(), WindowSizer::kDefaultSize);
        QVERIFY2(available.contains(visiblePart(m_window.get())), "the new window is on screen");
    }

    // Rule 1: every video is fitted as it starts, whatever its shape and
    // however the window was left.
    void everyVideoIsFittedAsItStarts()
    {
        STEP(openWindow(true));
        STEP(setUserGeometry());
        struct Clip { const char *file; QSize video; };
        const Clip clips[] = {
            {"color_3840x2160.mp4", {3840, 2160}},
            {"color_720x1280.mp4", {720, 1280}},
            {"color_1920x804.mp4", {1920, 804}},
            {"color_160x90.mp4", {160, 90}},
            {"color_160x90_rotated90.mp4", {90, 160}},
            {"color_720x480_tallpixels.mp4", {720, 540}},
        };
        for (const Clip &clip : clips) {
            STEP(play(clip.file, clip.video));
            STEP(checkFittedByItself(clip.file, clip.video));
        }

        // Moving through a playlist too; audio leaves the window alone.
        m_window->openFiles({data("color_1920x804.mp4"), data("color_3840x2160.mp4"), data("tone.opus")});
        STEP(waitForPicture("color_1920x804.mp4", {1920, 804}));
        STEP(checkFittedByItself("color_1920x804.mp4", {1920, 804}));
        m_window->playNext();
        STEP(waitForPicture("color_3840x2160.mp4", {3840, 2160}));
        STEP(checkFittedByItself("color_3840x2160.mp4", {3840, 2160}));
        const QRect before = m_window->geometry();
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
        QTest::qWait(700);
        QCOMPARE(m_window->geometry(), before);
    }

    // The user's own size and place last until the next video. One of the
    // same size is fitted again, unless the window was only moved.
    void userChangesLastUntilTheNextVideo()
    {
        STEP(openWindow(true));
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(checkFittedByItself("color_1920x804.mp4", {1920, 804}));
        const QSize fittedSize = m_window->size();

        STEP(setUserGeometry());
        const QRect mine = m_window->geometry();
        QTest::qWait(WindowSizer::kVerifyDelayMs + 200);
        QCOMPARE(m_window->geometry(), mine);   // kept while it plays

        QSignalSpy started(m_window->player(), &MpvPlayer::videoStarted);
        STEP(play("color_1920x804.mp4", {1920, 804}));   // the same size
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), fittedSize, 5000);

        const QPoint moved = m_window->pos() + QPoint(-30, 20);
        m_window->move(moved);
        QTRY_COMPARE(m_window->pos(), moved);
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, 10000);
        QTest::qWait(300);
        QCOMPARE(m_window->pos(), moved);
        QCOMPARE(m_window->size(), fittedSize);
    }

    // Full screen is the user's choice: the next video stays in it, and is
    // fitted when the user leaves.
    void fullScreenStaysAndIsFittedOnLeaving()
    {
        STEP(openWindow(true));
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(checkFittedByItself("color_1920x804.mp4", {1920, 804}));
        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::qWait(WindowSizer::kStateChangeTimeoutMs + 100);
        QSignalSpy started(m_window->player(), &MpvPlayer::videoStarted);
        STEP(play("color_720x1280.mp4", {720, 1280}));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, 10000);
        QTest::qWait(WindowSizer::kStateChangeTimeoutMs + 300);
        QVERIFY(m_window->isFullScreen());

        m_window->leaveFullscreen();
        STEP(checkFittedByItself("color_720x1280.mp4", {720, 1280}));
        QVERIFY(!m_window->isFullScreen());
    }

    // A maximised window has bars beside most videos: back to normal.
    void maximizedIsFitted()
    {
        STEP(openWindow(true));
        STEP(enterState(false));
        STEP(play("color_3840x2160.mp4", {3840, 2160}));
        STEP(checkFittedByItself("color_3840x2160.mp4", {3840, 2160}));
        QVERIFY(!m_window->isMaximized());
    }

    // On unless the user turned it off, which is remembered; turning it on
    // fits the video showing.
    void autoFitCanBeTurnedOff()
    {
        QSettings().remove(QStringLiteral("view"));
        m_window = std::make_unique<MainWindow>();
        QVERIFY(m_window->sizer()->autoFit());
        m_window->setAutoFit(false);
        cleanupWindow();
        m_window = std::make_unique<MainWindow>();
        QVERIFY(!m_window->sizer()->autoFit());
        cleanupWindow();

        STEP(openWindow());
        STEP(setUserGeometry());
        QSignalSpy started(m_window->player(), &MpvPlayer::videoStarted);
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, 10000);
        m_window->setAutoFit(true);
        STEP(checkFittedByItself("color_1920x804.mp4", {1920, 804}));
        QSettings().remove(QStringLiteral("view"));
    }

    // With the automatic Fit off, opening files of other sizes and shapes
    // never changes the window; the picture is scaled to it, larger or
    // smaller than the video.
    void loadingVideosKeepsTheWindowSize()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();

        struct Clip { const char *file; QSize video; };
        const Clip clips[] = {
            {"color_3840x2160.mp4", {3840, 2160}},          // 4K: shrunk into the window
            {"color_160x90.mp4", {160, 90}},                // tiny: enlarged
            {"color_720x1280.mp4", {720, 1280}},            // portrait
            {"color_1920x804.mp4", {1920, 804}},            // wider than the window
            {"color_160x90_rotated90.mp4", {90, 160}},      // turned by its metadata
            {"color_720x480_tallpixels.mp4", {720, 540}},   // 480 lines shown as 540
        };
        for (const Clip &clip : clips) {
            STEP(play(clip.file, clip.video));
            QTest::qWait(150);   // anything that would resize has had its chance
            QCOMPARE(m_window->geometry(), before);
            // The picture is the largest one with the video's shape that fits
            // the window, centred: what mpv draws, to the pixel.
            QCOMPARE(m_video->size(), m_window->size());
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            const QRect picture = sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight());
            qInfo("%s: %dx%d shown at %dx%d (x%.2f) in a %dx%d window", clip.file, clip.video.width(),
                  clip.video.height(), picture.width(), picture.height(),
                  double(picture.width()) / clip.video.width(), m_window->width(), m_window->height());
            if (m_rendering)
                STEP(checkPictureDrawnAt(picture, fb));
        }

        // The next file of a playlist, and audio, change nothing either.
        m_window->openFiles({data("color_1920x804.mp4"), data("color_3840x2160.mp4"), data("tone.opus")});
        STEP(waitForPicture("color_1920x804.mp4", {1920, 804}));
        m_window->playNext();
        STEP(waitForPicture("color_3840x2160.mp4", {3840, 2160}));
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
        QTest::qWait(700);
        QCOMPARE(m_window->geometry(), before);
    }

    // Rule 2: the Fit button.
    void fitGivesABarFreeWindow_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("video");
        QTest::newRow("4K 16:9, larger than the screen") << "color_3840x2160.mp4" << QSize(3840, 2160);
        QTest::newRow("2.39:1 film") << "color_1920x804.mp4" << QSize(1920, 804);
        QTest::newRow("portrait phone video") << "color_720x1280.mp4" << QSize(720, 1280);
        QTest::newRow("DVD with tall pixels") << "color_720x480_tallpixels.mp4" << QSize(720, 540);
        QTest::newRow("tiny 16:9, enlarged") << "color_160x90.mp4" << QSize(160, 90);
        QTest::newRow("turned by its metadata") << "color_160x90_rotated90.mp4" << QSize(90, 160);
    }

    void fitGivesABarFreeWindow()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(file, video));
        if (video == QSize(720, 540))
            QCOMPARE(m_window->player()->videoSourceHeight(), 480);   // tall pixels: 480 lines shown as 540

        // Before: the user's size doesn't match the video, so there are bars
        // around a picture.
        if (m_rendering) {
            const QImage before = grabPicture();
            const EdgeBars bars = blackEdges(before);
            QVERIFY2(!isBlack(before.pixel(before.width() / 2, before.height() / 2)), "a picture before Fit");
            QVERIFY2(bars.total() > 0, qPrintable(QStringLiteral("expected bars before Fit; ") + describe(bars)));
        }

        // Press Fit.
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QVERIFY(button->isEnabled());
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        m_window->showControls();
        if (button->isVisible())
            QTest::mouseClick(button, Qt::LeftButton);
        else
            button->click();   // hidden in a narrow window; same signal
        QTRY_COMPARE(fitted.count(), 1);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        // Rule 4: remembered at once, not only when the window next moves.
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, fit.geometry);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QCOMPARE(m_video->size(), fit.videoArea);

        // As large as the screen allows: client area and title bar on the
        // screen's free area, one side reaching (nearly) across it.
        const QRect available = m_window->screen()->availableGeometry();
        const QRect visible = visiblePart(m_window.get());
        QVERIFY2(available.contains(visible),
                 qPrintable(QStringLiteral("window %1 not inside the free area %2")
                                .arg(describe(visible), describe(available))));
        const int slackW = available.width() - visible.width();
        const int slackH = available.height() - visible.height();
        QVERIFY2(std::min(slackW, slackH) <= sizing::kFitSearchRange,
                 qPrintable(QStringLiteral("not as large as the screen allows: %1 px spare across, %2 down")
                                .arg(slackW).arg(slackH)));

        // No bar, by mpv's own arithmetic at the real pixel size...
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        QVERIFY(fit.exact);
        QVERIFY(sizing::mpvFillsFramebuffer(video, fb, m_window->player()->videoSourceHeight()));
        qInfo("Fit %s: window %dx%d, video area %dx%d physical", qPrintable(file), m_window->width(),
              m_window->height(), fb.width(), fb.height());

        // ... and in the pixels mpv drew: no black row or column at any edge.
        if (!m_rendering)
            QSKIP("No OpenGL picture on this machine: the window checks passed, the pixel check can't run");
        QImage img;
        EdgeBars bars;
        // Give mpv a few frames to draw at the new size.
        const bool clean = QTest::qWaitFor([&] {
            img = grabPicture();
            bars = blackEdges(img);
            return img.size() == fb && bars.total() == 0;
        }, 3000);
        QVERIFY2(img.size() == fb, "the drawn picture has the fitted size");
        QVERIFY2(clean, qPrintable(describe(bars)));
        QVERIFY2(!isBlack(img.pixel(img.width() / 2, img.height() / 2)), "a picture after Fit");
    }

    // A very thin strip of video still gets a usable window, one the window
    // system accepts (Windows refuses windows narrower than its title bar's
    // buttons); the picture then has bars at the sides.
    void fitKeepsAUsableWindowForAStrip()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_40x3200.mp4", {40, 3200}));
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        m_window->fitWindowToVideo();
        QTRY_COMPARE(fitted.count(), 1);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QVERIFY(!fit.exact);
        QVERIFY(fit.videoArea.width() >= WindowSizer::kMinimumVideoArea.width());
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QTest::qWait(600);   // the window system leaves it that way
        QCOMPARE(m_window->geometry(), fit.geometry);
        QVERIFY(m_window->screen()->availableGeometry().contains(visiblePart(m_window.get())));
    }

    void fitKeyFitsToo()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_3840x2160.mp4", {3840, 2160}));
        m_window->activateWindow();
        if (!QTest::qWaitForWindowActive(m_window.get()))
            QSKIP("The window can't be made active here, so window shortcuts don't fire");
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        QTest::keyClick(m_window.get(), Qt::Key_F);
        QTRY_COMPARE(fitted.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), m_window->sizer()->lastFit().geometry, 5000);
    }

    void fitDoesNothingWithoutAPicture()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QVERIFY(!button->isEnabled());   // nothing loaded
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        m_window->fitWindowToVideo();
        m_window->sizer()->fit();
        QTest::qWait(100);
        QCOMPARE(m_window->geometry(), before);

        m_window->openFiles({data("tone.opus")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTest::qWait(800);   // past the moment a picture could still appear
        QVERIFY(!button->isEnabled());
        m_window->fitWindowToVideo();
        m_window->sizer()->fit();
        QTest::qWait(100);
        QCOMPARE(m_window->geometry(), before);
        QCOMPARE(fitted.count(), 0);
    }

    void fitFromFullScreen()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen());
        // Let a full-screen animation (macOS) finish; without a window
        // manager (Xvfb) the size doesn't change at all.
        const bool covers = QTest::qWaitFor([&] { return m_window->geometry() == m_window->screen()->geometry(); }, 3000);
        qInfo("Full screen covers the screen: %s", covers ? "yes" : "no (no window manager)");
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        m_window->fitWindowToVideo();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isFullScreen(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(fitted.count(), 1, WindowSizer::kStateChangeTimeoutMs + 5000);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY(!m_window->sizer()->fitPending());
    }

    // After Fit from full screen or maximised, the program checks the size
    // once more WindowSizer::kVerifyDelayMs later, in case the system put its
    // own size back. A resize the user makes before that check is kept...
    void resizeRightAfterFitIsKept_data() { stateRows(); }
    void resizeRightAfterFitIsKept()
    {
        QFETCH(bool, fullScreen);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(enterState(fullScreen));
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        QElapsedTimer sinceFit;
        connect(m_window->sizer(), &WindowSizer::fitted, this, [&] { sinceFit.start(); });
        m_window->fitWindowToVideo();
        QTRY_COMPARE_WITH_TIMEOUT(fitted.count(), 1, WindowSizer::kStateChangeTimeoutMs + 5000);
        QCOMPARE(m_window->geometry(), m_window->sizer()->lastFit().geometry);

        // The user resizes at once, to a size of neither the window's past
        // nor the fit. (A window manager may round it: at 150 % on Linux
        // to even physical pixels.)
        const QSize asked(600, 350);
        m_window->resize(asked);
        const auto closeTo = [](QSize a, QSize b) {
            return qAbs(a.width() - b.width()) <= 2 && qAbs(a.height() - b.height()) <= 2;
        };
        QTRY_VERIFY_WITH_TIMEOUT(closeTo(m_window->size(), asked), WindowSizer::kVerifyDelayMs);
        const qint64 resizedAfter = sinceFit.elapsed();
        qInfo("Resized %lld ms after the Fit", static_cast<long long>(resizedAfter));
        QVERIFY2(resizedAfter < WindowSizer::kVerifyDelayMs - 50, "the resize came too late to test the check");

        QTest::qWait(WindowSizer::kVerifyDelayMs + 500);
        const QSize mine = m_window->size();
        QVERIFY2(closeTo(mine, asked), qPrintable(QStringLiteral("%1x%2").arg(mine.width()).arg(mine.height())));
        QCOMPARE(fitted.count(), 1);   // not fitted again
        QVERIFY(!m_window->isFullScreen() && !m_window->isMaximized());
        QTest::qWait(WindowSizer::kSaveDelayMs + 200);
        QCOMPARE(m_window->size(), mine);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry.size(), mine);   // and remembered
    }

    // ...while the normal size from before the Fit, put back late by the
    // system (a window manager restoring its own size, an animation ending),
    // is fitted again: the window still ends bar-free.
    void lateRestoreIsFittedAgain_data() { stateRows(); }
    void lateRestoreIsFittedAgain()
    {
        QFETCH(bool, fullScreen);
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect normalBefore = m_window->geometry();
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(enterState(fullScreen));
        QSignalSpy fitted(m_window->sizer(), &WindowSizer::fitted);
        m_window->fitWindowToVideo();
        QTRY_COMPARE_WITH_TIMEOUT(fitted.count(), 1, WindowSizer::kStateChangeTimeoutMs + 5000);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QCOMPARE(m_window->geometry(), fit.geometry);

        m_window->setGeometry(normalBefore);   // as the system would, late
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), normalBefore.size(), WindowSizer::kVerifyDelayMs);
        QTRY_COMPARE_WITH_TIMEOUT(fitted.count(), 2, WindowSizer::kVerifyDelayMs + 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        if (m_rendering) {
            QTRY_COMPARE_WITH_TIMEOUT(grabPicture().size(), fit.framebuffer, 3000);
            const EdgeBars e = blackEdges(grabPicture());
            QVERIFY2(e.total() == 0, qPrintable(describe(e)));
        }
    }

    // Rule 3: the size and place the user gave the window come back after a
    // restart, and still don't change when a file is opened.
    void userSizeIsRememberedAcrossRestarts()
    {
        STEP(openWindow());
        STEP(setUserGeometry(QPoint(37, 61), QSize(700, 430)));
        const QRect chosen = m_window->geometry();
        // Closed before the save delay has passed: closing saves it.
        m_window->close();
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, chosen);
        cleanupWindow();   // quit

        STEP(openWindow());
        QCOMPARE(m_window->geometry(), chosen);
        STEP(play("color_3840x2160.mp4", {3840, 2160}));
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), chosen);

        // Resized again while playing: that size is the one remembered.
        STEP(setUserGeometry(QPoint(90, 75), QSize(640, 470)));
        const QRect second = m_window->geometry();
        QTest::qWait(WindowSizer::kSaveDelayMs + 200);   // saved without quitting
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, second);
        cleanupWindow();
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), second);
    }

    // Rule 4: after Fit, the fitted size is the remembered one.
    void fitIsRememberedAcrossRestarts()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        m_window->fitWindowToVideo();
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        cleanupWindow();

        STEP(openWindow());
        const QRect restored = m_window->geometry();
        if (fit.frameMargins.isNull()) {
            // No window manager (a bare virtual display): the window had no
            // title bar to measure, and a start-up without one assumes a
            // title bar (docs/sizing.md, rule 3), so a window filling the
            // screen's height comes back that much smaller. It keeps the
            // fitted shape. Real desktops always have a frame.
            qInfo("No window frame here: checking the shape only (%dx%d after %dx%d)", restored.width(),
                  restored.height(), fit.geometry.width(), fit.geometry.height());
            QVERIFY(restored.height() >= fit.geometry.height() - sizing::kAssumedTitleBarHeight);
            QVERIFY(qAbs(double(restored.width()) / restored.height()
                         - double(fit.geometry.width()) / fit.geometry.height()) < 0.01);
        } else {
            QCOMPARE(restored, fit.geometry);
        }
        // And the next video, of another shape, keeps it (rule 1 again).
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), restored);
    }

private:
    /// Called by a helper just before its QFAIL or QSKIP: STEP then ends the
    /// test function too.
    void stop() { m_stopped = true; }

    void cleanupWindow()
    {
        m_video = nullptr;
        m_window.reset();
    }

    void openWindow(bool autoFit = false)
    {
        m_window = std::make_unique<MainWindow>();
        m_window->sizer()->setAutoFit(autoFit);
        m_window->setFillFromFolder(false);   // only the clips each test opens
        m_window->setBiggestFirst(false);     // in the order it gives them
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Software OpenGL (CI machines) draws black frames without it.
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        // Keep each short clip on screen as long as a check needs it.
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        m_video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(m_video);
        QTRY_VERIFY_WITH_TIMEOUT(m_video->isReady() || m_video->hasFailed(), 10000);
        if (!m_video->isReady()) {
            stop();
            if (pixelsRequired())
                QFAIL("No OpenGL here, and VP_REQUIRE_PIXELS is set");
            QSKIP("No OpenGL here: the window can't show video, so its size rules can't be tried");
        }
    }

    static void stateRows()
    {
        QTest::addColumn<bool>("fullScreen");
        QTest::newRow("from full screen") << true;
        QTest::newRow("from maximised") << false;
    }

    /// Full screen or maximised, and waits until the window system is there
    /// (without a window manager the size doesn't change at all).
    void enterState(bool fullScreen)
    {
        const QSize before = m_window->size();
        if (fullScreen)
            m_window->toggleFullscreen();
        else
            m_window->showMaximized();
        QTRY_VERIFY(fullScreen ? m_window->isFullScreen() : m_window->isMaximized());
        const bool resized = QTest::qWaitFor([&] { return m_window->size() != before; }, 2000);
        QTest::qWait(WindowSizer::kStateChangeTimeoutMs + 100);   // the state change confirmed
        qInfo("%s: %s", fullScreen ? "Full screen" : "Maximised",
              resized ? qPrintable(describe(m_window->geometry())) : "same size (no window manager)");
    }

    /// Moves and resizes the window as a user would, and waits until the
    /// window system has done it.
    void setUserGeometry(QPoint offset = QPoint(40, 60), QSize size = kUserSize)
    {
        const QRect available = m_window->screen()->availableGeometry();
        // On a small screen (or at high scaling), smaller, so the window
        // with its frame stays on the screen.
        size = size.boundedTo(available.size() - QSize(offset.x() + 40, offset.y() + 60));
        const QRect wanted(available.topLeft() + offset, size);
        m_window->setGeometry(wanted);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), size, 5000);
        QTest::qWait(100);   // a window manager may still move it a little
    }

    /// Opens `file` and waits until its picture shows.
    void play(const QString &file, QSize video)
    {
        m_window->openFiles({data(file)});
        waitForPicture(file, video);
    }

    /// Waits until `file` plays and its picture shows.
    void waitForPicture(const QString &file, QSize video)
    {
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), file, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->videoSize(), video, 10000);
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QTRY_VERIFY(button->isEnabled());
        // Is anything drawn? A solid-colour picture is not black in the middle.
        if (!m_renderChecked) {
            m_renderChecked = true;
            m_rendering = QTest::qWaitFor([&] {
                const QImage img = grabPicture();
                return !img.isNull() && !isBlack(img.pixel(img.width() / 2, img.height() / 2));
            }, 5000);
            if (!m_rendering) {
                if (pixelsRequired()) {
                    stop();
                    QFAIL("mpv draws no picture here, and VP_REQUIRE_PIXELS is set");
                }
                qWarning("mpv draws no picture here (software OpenGL?): pixel checks are skipped");
            }
        }
    }

    /// Without a press on Fit, the window ends up fitted to `video`: the size
    /// Fit computes, on the screen, and no black edge in the pixels drawn.
    void checkFittedByItself(const QString &file, QSize video)
    {
        const auto fits = [&] {
            const sizing::FitResult &fit = m_window->sizer()->lastFit();
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            return fit.valid && fit.exact && m_window->size() == fit.geometry.size() && m_video->size() == fit.videoArea
                && sizing::mpvFillsFramebuffer(video, fb, m_window->player()->videoSourceHeight());
        };
        bool ok = QTest::qWaitFor(fits, WindowSizer::kStateChangeTimeoutMs + 5000);
        QTest::qWait(WindowSizer::kVerifyDelayMs + 200);   // and stays that way
        ok = ok && fits();
        if (!ok)
            stop();
        QVERIFY2(ok, qPrintable(QStringLiteral("%1 was not fitted: window %2").arg(file, describe(m_window->geometry()))));

        const QRect available = m_window->screen()->availableGeometry();
        const QRect visible = visiblePart(m_window.get());
        const int slack = std::min(available.width() - visible.width(), available.height() - visible.height());
        ok = available.contains(visible) && slack <= sizing::kFitSearchRange;
        if (!ok)
            stop();
        QVERIFY2(ok, qPrintable(QStringLiteral("%1: window %2 in the free area %3")
                                    .arg(file, describe(visible), describe(available))));
        qInfo("%s fitted by itself: window %dx%d", qPrintable(file), m_window->width(), m_window->height());
        if (!m_rendering)
            return;
        const QSize fb = m_window->sizer()->lastFit().framebuffer;
        QImage img;
        EdgeBars bars;
        ok = QTest::qWaitFor([&] {
            img = grabPicture();
            bars = blackEdges(img);
            return img.size() == fb && bars.total() == 0;
        }, 3000);
        if (!ok)
            stop();
        QVERIFY2(ok, qPrintable(file + QStringLiteral(": ") + describe(bars)));
    }

    QImage grabPicture()
    {
        return m_video->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
    }

    /// The solid-colour picture is drawn exactly in `picture`, in physical
    /// pixels: at the middle of each side, the edge pixel is the picture's
    /// and the next one out is black (unless that is outside the frame).
    void checkPictureDrawnAt(const QRect &picture, const QSize &framebuffer)
    {
        QImage img;
        QString why;
        const auto matches = [&] {
            img = grabPicture();
            if (img.size() != framebuffer) {
                why = QStringLiteral("frame is %1x%2").arg(img.width()).arg(img.height());
                return false;
            }
            const QPoint mid = picture.center();
            const struct { QPoint edge, out; const char *side; } sides[] = {
                {{picture.left(), mid.y()}, {picture.left() - 1, mid.y()}, "left"},
                {{picture.right(), mid.y()}, {picture.right() + 1, mid.y()}, "right"},
                {{mid.x(), picture.top()}, {mid.x(), picture.top() - 1}, "top"},
                {{mid.x(), picture.bottom()}, {mid.x(), picture.bottom() + 1}, "bottom"},
            };
            if (isBlack(img.pixel(mid))) {
                why = QStringLiteral("no picture in the middle");
                return false;
            }
            for (const auto &s : sides) {
                if (isBlack(img.pixel(s.edge))) {
                    why = QStringLiteral("%1 edge pixel is black").arg(QLatin1String(s.side));
                    return false;
                }
                if (img.rect().contains(s.out) && !isBlack(img.pixel(s.out))) {
                    why = QStringLiteral("picture goes past its %1 edge").arg(QLatin1String(s.side));
                    return false;
                }
            }
            return true;
        };
        const bool ok = QTest::qWaitFor(matches, 3000);
        if (!ok)
            stop();
        QVERIFY2(ok, qPrintable(QStringLiteral("picture not drawn at %1 in a %2x%3 frame: %4")
                                    .arg(describe(picture)).arg(framebuffer.width())
                                    .arg(framebuffer.height()).arg(why)));
    }

    std::unique_ptr<MainWindow> m_window;
    MpvVideoWidget *m_video = nullptr;
    bool m_renderChecked = false;
    bool m_rendering = false;
    bool m_stopped = false;
};

QTEST_MAIN(TestWindowSize)
#include "tst_window_size.moc"
