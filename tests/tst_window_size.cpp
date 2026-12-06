// The owner's two window-size features in the real window (docs/sizing.md):
//
//  1. The window keeps the size the user gave it, whatever file is opened,
//     and after a restart; the picture is scaled up or down to fill it.
//  2. The Fit button makes the window as large as the screen allows with the
//     video filling it: no black bar on any side.
//
// The picture is checked in the pixels mpv actually drew, with solid-colour
// clips: a bar is a black row or column at the picture's edge.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). CI runs it on Linux, macOS and Windows. Sound goes nowhere
// (ao=null).

#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "sizing/WindowMemory.h"
#include "ui/MainWindow.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QApplication>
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

/// The window's client area plus its title bar: what Fit keeps on screen.
QRect visiblePart(const QWidget *w)
{
    const QRect g = w->geometry();
    return g.adjusted(0, -(g.top() - w->frameGeometry().top()), 0, 0);
}

} // namespace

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
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_window_size"));
        QSettings().clear();
        const QScreen *screen = QGuiApplication::primaryScreen();
        QVERIFY(screen);
        qInfo("Screen %s: %dx%d, available %d,%d %dx%d, scaling %.2f, platform %s", qPrintable(screen->name()),
              screen->geometry().width(), screen->geometry().height(), screen->availableGeometry().x(),
              screen->availableGeometry().y(), screen->availableGeometry().width(),
              screen->availableGeometry().height(), screen->devicePixelRatio(),
              qPrintable(QGuiApplication::platformName()));
    }

    void cleanup()
    {
        m_window.reset();
        QSettings().remove(QLatin1String(sizing::kSettingsGroup));
    }

    void firstStartGetsTheDefaultSize()
    {
        openWindow();
        const QRect available = m_window->screen()->availableGeometry();
        if (available.width() >= 1000 && available.height() >= 700)
            QCOMPARE(m_window->size(), WindowSizer::kDefaultSize);
        QVERIFY2(available.contains(visiblePart(m_window.get())), "the new window is on screen");
    }

    // Rule 1: opening files of other sizes and shapes never changes the
    // window; the picture is scaled to it, larger or smaller than the video.
    void loadingVideosKeepsTheWindowSize()
    {
        openWindow();
        setUserGeometry();
        const QRect before = m_window->geometry();

        struct Clip { const char *file; QSize video; bool solid; };
        const Clip clips[] = {
            {"color_3840x2160.mp4", {3840, 2160}, true},     // 4K: shrunk into the window
            {"clip_160x90.mp4", {160, 90}, false},           // tiny: enlarged
            {"color_720x1280.mp4", {720, 1280}, true},       // portrait
            {"color_1920x804.mp4", {1920, 804}, true},       // wider than the window
            {"rotated_90.mp4", {90, 160}, false},            // turned by its metadata
            {"color_720x480_tallpixels.mp4", {720, 540}, true},
        };
        for (const Clip &clip : clips) {
            play(clip.file, clip.video);
            if (QTest::currentTestFailed())
                return;
            QTest::qWait(150);   // anything that would resize has had its chance
            QCOMPARE(m_window->geometry(), before);
            // The picture is the largest one with the video's shape that fits
            // the window, centred: what mpv draws, to the pixel.
            QCOMPARE(m_video->size(), m_window->size());
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            const QRect picture = sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight());
            const double scale = double(picture.width()) / clip.video.width();
            qInfo("%s: %dx%d shown at %dx%d (x%.2f) in a %dx%d window", clip.file, clip.video.width(),
                  clip.video.height(), picture.width(), picture.height(), scale, m_window->width(),
                  m_window->height());
            QVERIFY(picture.width() == fb.width() || picture.height() == fb.height());
            if (clip.solid && m_rendering)
                checkPictureDrawnAt(picture, fb);
            if (QTest::currentTestFailed())
                return;
        }

        // The next file of a playlist, and audio, change nothing either.
        m_window->openFiles({data("color_1920x804.mp4"), data("color_3840x2160.mp4"), data("tone.opus")});
        waitForPicture("color_1920x804.mp4", {1920, 804});
        m_window->playNext();
        waitForPicture("color_3840x2160.mp4", {3840, 2160});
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
        QTest::addColumn<bool>("solid");
        QTest::newRow("4K 16:9, larger than the screen") << "color_3840x2160.mp4" << QSize(3840, 2160) << true;
        QTest::newRow("2.39:1 film") << "color_1920x804.mp4" << QSize(1920, 804) << true;
        QTest::newRow("portrait phone video") << "color_720x1280.mp4" << QSize(720, 1280) << true;
        QTest::newRow("DVD with tall pixels") << "color_720x480_tallpixels.mp4" << QSize(720, 540) << true;
        QTest::newRow("tiny 16:9, enlarged") << "clip_160x90.mp4" << QSize(160, 90) << false;
        QTest::newRow("turned by its metadata") << "rotated_90.mp4" << QSize(90, 160) << false;
    }

    void fitGivesABarFreeWindow()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        QFETCH(bool, solid);
        openWindow();
        setUserGeometry();
        play(file, video);
        if (QTest::currentTestFailed())
            return;
        if (m_window->player()->videoSize() == QSize(720, 540))
            QCOMPARE(m_window->player()->videoSourceHeight(), 480);   // tall pixels: 480 lines shown as 540

        // Before: the user's size doesn't match the video, so there are bars.
        if (solid && m_rendering) {
            const EdgeBars bars = blackEdges(grabPicture());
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
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QCOMPARE(m_video->size(), fit.videoArea);

        // As large as the screen allows: client area and title bar on the
        // screen's free area, one side reaching (nearly) across it.
        const QRect available = m_window->screen()->availableGeometry();
        const QRect visible = visiblePart(m_window.get());
        QVERIFY2(available.contains(visible),
                 qPrintable(QStringLiteral("window %1,%2 %3x%4 not inside the free area %5,%6 %7x%8")
                                .arg(visible.x()).arg(visible.y()).arg(visible.width()).arg(visible.height())
                                .arg(available.x()).arg(available.y()).arg(available.width()).arg(available.height())));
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
        if (!solid)
            return;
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
    }

    // A very thin strip of video still gets a usable window, one the window
    // system accepts (Windows refuses windows narrower than its title bar's
    // buttons); the picture then has bars at the sides.
    void fitKeepsAUsableWindowForAStrip()
    {
        openWindow();
        setUserGeometry();
        play("color_40x3200.mp4", {40, 3200});
        if (QTest::currentTestFailed())
            return;
        m_window->fitWindowToVideo();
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
        openWindow();
        setUserGeometry();
        play("color_3840x2160.mp4", {3840, 2160});
        if (QTest::currentTestFailed())
            return;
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
        openWindow();
        setUserGeometry();
        const QRect before = m_window->geometry();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(!button->isEnabled());   // nothing loaded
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
    }

    void fitFromFullScreen()
    {
        openWindow();
        setUserGeometry();
        play("color_1920x804.mp4", {1920, 804});
        if (QTest::currentTestFailed())
            return;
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

    // Rule 3: the size and place the user gave the window come back after a
    // restart, and still don't change when a file is opened.
    void userSizeIsRememberedAcrossRestarts()
    {
        openWindow();
        setUserGeometry(QPoint(37, 61), QSize(700, 430));
        const QRect chosen = m_window->geometry();
        m_window.reset();   // quit

        openWindow();
        QCOMPARE(m_window->geometry(), chosen);
        play("color_3840x2160.mp4", {3840, 2160});
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), chosen);

        // Resized again while playing: that size is the one remembered.
        setUserGeometry(QPoint(90, 75), QSize(640, 470));
        const QRect second = m_window->geometry();
        QTest::qWait(WindowSizer::kSaveDelayMs + 200);   // saved without quitting
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, second);
        m_window.reset();
        openWindow();
        QCOMPARE(m_window->geometry(), second);
    }

    // Rule 4: after Fit, the fitted size is the remembered one.
    void fitIsRememberedAcrossRestarts()
    {
        openWindow();
        setUserGeometry();
        play("color_720x1280.mp4", {720, 1280});
        if (QTest::currentTestFailed())
            return;
        m_window->fitWindowToVideo();
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        m_window.reset();

        openWindow();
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
        play("color_1920x804.mp4", {1920, 804});
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), restored);
    }

private:
    void openWindow()
    {
        m_window = std::make_unique<MainWindow>();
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
        if (!m_video->isReady())
            QSKIP("No OpenGL here: the window can't show video, so its size rules can't be tried");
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
        QTRY_VERIFY(button->isEnabled());
        // Is anything drawn? A solid-colour picture is not black in the middle.
        if (!m_renderChecked && file.startsWith(QLatin1String("color_"))) {
            m_renderChecked = true;
            m_rendering = QTest::qWaitFor([&] {
                const QImage img = grabPicture();
                return !img.isNull() && !isBlack(img.pixel(img.width() / 2, img.height() / 2));
            }, 5000);
            if (!m_rendering)
                qWarning("mpv draws no picture here (software OpenGL?): pixel checks are skipped");
        }
    }

    QImage grabPicture()
    {
        return m_video->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
    }

    /// The solid-colour picture is drawn exactly in `picture`, with black
    /// around it.
    void checkPictureDrawnAt(const QRect &picture, const QSize &framebuffer)
    {
        QImage img;
        const auto matches = [&] {
            img = grabPicture();
            if (img.size() != framebuffer)
                return false;
            const int inset = 3;
            const QRect in = picture.adjusted(inset, inset, -inset, -inset);
            for (const QPoint p : {in.topLeft(), in.topRight(), in.bottomLeft(), in.bottomRight(), in.center()}) {
                if (isBlack(img.pixel(p)))
                    return false;
            }
            const QRect out = picture.adjusted(-inset, -inset, inset, inset);
            const QPoint mid = picture.center();
            for (const QPoint p : {QPoint(out.left(), mid.y()), QPoint(out.right(), mid.y()),
                                   QPoint(mid.x(), out.top()), QPoint(mid.x(), out.bottom())}) {
                if (img.rect().contains(p) && !isBlack(img.pixel(p)))
                    return false;
            }
            return true;
        };
        QVERIFY2(QTest::qWaitFor(matches, 3000),
                 qPrintable(QStringLiteral("picture not drawn at %1,%2 %3x%4 in a %5x%6 frame")
                                .arg(picture.x()).arg(picture.y()).arg(picture.width()).arg(picture.height())
                                .arg(img.width()).arg(img.height())));
    }

    std::unique_ptr<MainWindow> m_window;
    MpvVideoWidget *m_video = nullptr;
    bool m_renderChecked = false;
    bool m_rendering = false;
};

QTEST_MAIN(TestWindowSize)
#include "tst_window_size.moc"
