// The remembered window and the Fit button with more than one monitor, in
// the real window on real QScreens (docs/sizing.md, rules 2 and 3):
//
//  - A window remembered on a monitor that is still there comes back there.
//  - A window remembered on a monitor that is gone (a laptop unplugged from
//    its big screen) comes back wholly on a screen that is there, at its size
//    if that fits, else shrunk to the screen.
//  - A monitor unplugged while the player runs: the window comes back onto a
//    screen that is there, also when it was maximised or full screen there
//    and is made normal again afterwards, even if that change is confirmed
//    late (as on macOS).
//  - The monitor the window is on gets smaller while the player runs (a
//    lower resolution, a larger scaling, a smaller monitor in its place):
//    a window now larger than it is shrunk onto it, as at start-up. One
//    across both monitors, wholly on them, is left alone.
//  - Fit sizes the window to the screen it is on (the one holding most of
//    it), not the primary one.
//
// Linux: runs on one virtual display split into two monitors (RandR 1.5;
// tests/tools/with-xvfb.sh with VP_XVFB_MONITORS), which the test removes and
// adds back with the build's own vp_xrandr (or xrandr). No window manager, so
// no frame or taskbar: the rules for those are checked without a display in
// tst_sizing. Elsewhere, or
// without two screens, it skips, unless VP_REQUIRE_SCREENS=1 (as on CI).

#include "FitWait.h"
#include "HoldMpv.h"
#include "OwnSettings.h"
#include "Skip.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "player/PictureTrim.h"
#include "sizing/WindowMemory.h"
#include "ui/MainWindow.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <vector>

#ifdef VP_HAVE_XCB
#include <QtGui/qguiapplication_platform.h>
#include <xcb/xcb.h>

#include <cstdlib>
#include <cstring>
#endif

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

// The monitors CMake gives this test (VP_XVFB_MONITORS): a 1600x1000 primary
// on the left, a larger 1600x1200 one on its right.
const QString kLeft = QStringLiteral("Left");
const QString kRight = QStringLiteral("Right");
const QRect kLeftGeometry(0, 0, 1600, 1000);
const QRect kRightGeometry(1600, 0, 1600, 1200);
// What takes the right-hand monitor's place when it gets smaller: a smaller
// monitor at the same corner. (Qt 6.4 on X11 doesn't report a monitor's new
// size when it is resized in place, so the test swaps it.)
const QString kSmall = QStringLiteral("Small");
const QRect kSmallGeometry(1600, 0, 1280, 800);
// A monitor that comes and goes below the left one, to change the screens
// without touching the window's.
const QString kExtra = QStringLiteral("Extra");
// A state change confirmed this late comes well after the check that follows
// it (WindowSizer::kScreenSettleMs).
constexpr int kLateConfirmMs = 1200;
static_assert(kLateConfirmMs >= WindowSizer::kScreenSettleMs + 600, "confirmation must come after the check");

QString describe(const QRect &r)
{
    return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

QScreen *screenNamed(const QString &name)
{
    for (QScreen *s : QGuiApplication::screens()) {
        if (s->name() == name)
            return s;
    }
    return nullptr;
}

// Run at a display scaling (tests/tools/scaled.sh: Qt's QT_SCALE_FACTOR),
// the program sees the monitors in logical pixels, each `scale` physical
// ones. The geometry constants above are physical (the 100 % run's); only
// tests that read the screens' own geometry run scaled (CMakeLists.txt).
qreal scale()
{
    bool ok = false;
    const qreal factor = qEnvironmentVariable("QT_SCALE_FACTOR").toDouble(&ok);
    return ok && factor > 0 ? factor : 1.0;
}

// A monitor's geometry as Qt 6 shows it at scale(): its size divided and
// rounded, its corner where it is (QHighDpi keeps a screen's origin, so the
// right-hand monitor at 150 % is 1600,0 1067x800).
QRect scaled(const QRect &physical)
{
    const qreal f = scale();
    return QRect(physical.topLeft(), QSize(qRound(physical.width() / f), qRound(physical.height() / f)));
}

// The build's own vp_xrandr (tests/tools/vp_xrandr.cpp, CMake hands its path
// in VP_XRANDR), else the xrandr program.
QString xrandrTool()
{
    return qEnvironmentVariable("VP_XRANDR", QStringLiteral("xrandr"));
}

bool xrandr(const QStringList &args)
{
    QProcess p;
    p.start(xrandrTool(), args);
    return p.waitForFinished(5000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

/// Saves a window placement as the player would have on its last run.
void remember(const QRect &geometry, const QString &screen, const QMargins &frame = QMargins())
{
    sizing::WindowPlacement p;
    p.geometry = geometry;
    p.screenName = screen;
    p.frameMargins = frame;
    QSettings settings;
    sizing::savePlacement(settings, p);
}

} // namespace

#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed() || m_stopped)                                               \
            return;                                                                                \
    } while (false)

class TestScreens : public QObject
{
    Q_OBJECT
private slots:
    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void initTestCase()
    {
        QGuiApplication::setQuitOnLastWindowClosed(false);
        // Settings of this process alone, in a test folder (OwnSettings.h):
        // two runs at once must not read each other's remembered window.
        ownsettings::use(QStringLiteral("tst_screens"));

        QString why;
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            why = QStringLiteral("needs X11 (RandR monitors), here: ") + QGuiApplication::platformName();
        else if (!screenNamed(kLeft) || !screenNamed(kRight) || QGuiApplication::screens().size() != 2)
            why = QStringLiteral("needs the two monitors of tests/tools/with-xvfb.sh (VP_XVFB_MONITORS), made with \"") + xrandrTool() + QStringLiteral("\"; see its warning above if that is missing");
        else if (screenNamed(kLeft)->geometry() != scaled(kLeftGeometry)
                 || screenNamed(kRight)->geometry() != scaled(kRightGeometry))
            why = QStringLiteral("the monitors are not where the test expects them");
        else if (!xrandr({QStringLiteral("--listmonitors")}))
            why = xrandrTool() + QStringLiteral(" is missing (install x11-xserver-utils, or build tests/tools/vp_xrandr)");
        connect(qGuiApp, &QGuiApplication::screenAdded, this,
                [](QScreen *s) { qInfo("Screen added: %s", qPrintable(s->name())); });
        connect(qGuiApp, &QGuiApplication::screenRemoved, this,
                [](QScreen *s) { qInfo("Screen removed: %s", qPrintable(s->name())); });
        for (const QScreen *s : QGuiApplication::screens())
            qInfo("Screen %s: %s, available %s", qPrintable(s->name()), qPrintable(describe(s->geometry())),
                  qPrintable(describe(s->availableGeometry())));
        if (!why.isEmpty()) {
            if (qEnvironmentVariableIntValue("VP_REQUIRE_SCREENS"))
                QFAIL(qPrintable(why));
            VP_SKIP(qPrintable(why));
        }
    }

    void init()
    {
        m_stopped = false;
    }

    void cleanup()
    {
        m_window.reset();
        QSettings().remove(QLatin1String(sizing::kSettingsGroup));
        // Back to the two monitors for the next test.
        for (const QString &name : {kSmall, kExtra}) {
            if (screenNamed(name)) {
                QVERIFY(xrandr({QStringLiteral("--delmonitor"), name}));
                QTRY_VERIFY(!screenNamed(name));
            }
        }
        if (!screenNamed(kRight)) {
            QVERIFY(xrandr({QStringLiteral("--setmonitor"), kRight,
                            QStringLiteral("1600/423x1200/317+1600+0"), QStringLiteral("none")}));
            QTRY_VERIFY(screenNamed(kRight));
        }
    }

    // Remembered on the second monitor, which is still there: it comes back
    // exactly there, on that screen.
    void restoredOnTheSecondMonitor()
    {
        const QRect saved(1900, 150, 1000, 700);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        QCOMPARE(m_window->screen()->name(), kRight);
    }

    // The laptop unplugged from its second monitor: the window comes back
    // wholly on the screen that is left, at the size it had.
    void restoredAfterItsMonitorIsGone()
    {
        STEP(unplugRight());
        const QRect saved(1900, 150, 1000, 700);
        remember(saved, kRight);
        STEP(openWindow());
        STEP(checkOnScreen(kLeft));
        QCOMPARE(m_window->size(), saved.size());
    }

    // Remembered larger than the screen that is left: shrunk to it, keeping
    // its shape, and wholly on it.
    void restoredSmallerWhenTooBigForTheScreenLeft()
    {
        STEP(unplugRight());
        const QRect saved(1650, 20, 1500, 1150);
        remember(saved, kRight);
        STEP(openWindow());
        STEP(checkOnScreen(kLeft));
        const QSize got = m_window->size();
        QVERIFY2(got.height() < saved.height() && got.width() < saved.width(), qPrintable(describe(m_window->geometry())));
        // As tall as the screen allows below the title bar a start-up assumes,
        // and above the bottom border it assumes (the frame isn't known).
        QCOMPARE(got.height(), kLeftGeometry.height() - sizing::kAssumedTitleBarHeight - sizing::kAssumedBorder);
        QVERIFY(qAbs(double(got.width()) / got.height() - double(saved.width()) / saved.height()) < 0.01);
    }

    // Unplugged while the player runs: the window comes back onto the screen
    // that is left (Windows and macOS move it themselves; X11 doesn't), and
    // that place is the one remembered.
    void broughtBackWhenItsMonitorIsUnplugged()
    {
        const QRect saved(2000, 300, 900, 600);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(unplugRight());
        QTRY_VERIFY_WITH_TIMEOUT(kLeftGeometry.contains(m_window->geometry()), 5000);
        STEP(checkOnScreen(kLeft));
        QCOMPARE(m_window->size(), saved.size());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QVERIFY(kLeftGeometry.contains(sizing::loadPlacement(QSettings()).geometry));
    }

    // Unplugged while the player runs, a window too tall for the screen that
    // is left is shrunk onto it, keeping its shape, but no further than the
    // window's own minimum size; a window at that minimum comes back at it.
    // At 150 % and 175 % on X11 the window's minimum is moved onto the
    // window manager's resize steps for the size it has
    // (WindowSizer::alignSizeSteps()): kept to that moved minimum, the
    // window came back a pixel or two larger than its own. Run at 100 %,
    // 150 % and 175 % (CMakeLists.txt), on the screens' own geometry.
    void movedBackKeepsTheWindowsOwnMinimum_data()
    {
        QTest::addColumn<bool>("tall");
        QTest::newRow("at its minimum height") << false;
        QTest::newRow("too tall, shrunk to its minimum width") << true;
    }

    void movedBackKeepsTheWindowsOwnMinimum()
    {
        QFETCH(bool, tall);
        const QRect right = screenNamed(kRight)->availableGeometry();
        const QRect left = screenNamed(kLeft)->availableGeometry();
        // The window's own minimum: the moved one may only be larger.
        STEP(openWindow());
        const QSize minimum = m_window->sizer()->ownMinimum();
        QVERIFY(m_window->minimumSize().width() >= minimum.width());
        QVERIFY(m_window->minimumSize().height() >= minimum.height());
        m_window.reset();
        QSettings().remove(QLatin1String(sizing::kSettingsGroup));

        // An odd number of physical pixels across, where the minimum's own
        // width is even, or the other way round: the minimum moved onto the
        // steps for this width is then a pixel or more wider than its own.
        const qreal f = scale();
        int width = minimum.width() + (tall ? 1 : 301);
        while (f != qreal(qRound(f)) && qRound(width * f) % 2 == qRound(minimum.width() * f) % 2)
            ++width;
        // Tall: taller than the screen that is left, so shrinking it to that
        // height at its shape would make it narrower than its minimum.
        // Below the title bar a start-up assumes, which stays on screen.
        const int top = right.y() + sizing::kAssumedTitleBarHeight + 10;
        const int height = tall ? right.bottom() - top - 10 : minimum.height();
        QVERIFY(!tall || height > left.height());
        const QRect saved(right.x() + 100, top, width, height);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);

        STEP(unplugRight());
        QTRY_VERIFY_WITH_TIMEOUT(left.contains(m_window->geometry()), 5000);
        STEP(checkOnScreen(kLeft));
        if (tall) {
            QCOMPARE(m_window->width(), minimum.width());
            QVERIFY2(m_window->height() < height, qPrintable(describe(m_window->geometry())));
        } else {
            QCOMPARE(m_window->size(), saved.size());
        }
    }

    // Maximised or full screen on the monitor that is then unplugged, and
    // made normal again: the window comes back onto the screen that is left,
    // at its own size, not at its old place off every screen. Both ways a
    // window gets normal again: the player asks for it (Fit from maximised,
    // Esc from full screen), or the window manager reports it (the user's
    // click on the title bar). Without a window manager the window keeps its
    // place while maximised or full screen, as one that puts back the normal
    // place it remembered would leave it.
    //
    // "confirmed late": the player's change back to normal is confirmed only
    // after the check that follows it has run, as on macOS, whose animation
    // can take longer than kScreenSettleMs. That check skips the window,
    // still on its way; the window comes back only by the check that runs
    // once the change is confirmed.
    void broughtBackWhenUnmaximisedAfterItsMonitorIsUnplugged_data()
    {
        QTest::addColumn<bool>("byWindowManager");
        QTest::addColumn<bool>("fullScreen");
        QTest::addColumn<bool>("confirmedLate");
        QTest::newRow("the player") << false << false << false;
        QTest::newRow("the window manager") << true << false << false;
        QTest::newRow("the player, full screen") << false << true << false;
        QTest::newRow("the window manager, full screen") << true << true << false;
        QTest::newRow("the player, confirmed late") << false << false << true;
        QTest::newRow("the player, full screen, confirmed late") << false << true << true;
    }

    void broughtBackWhenUnmaximisedAfterItsMonitorIsUnplugged()
    {
        QFETCH(bool, byWindowManager);
        QFETCH(bool, fullScreen);
        QFETCH(bool, confirmedLate);
        const Qt::WindowState big = fullScreen ? Qt::WindowFullScreen : Qt::WindowMaximized;
        const QRect saved(2000, 300, 900, 600);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        if (byWindowManager)
            STEP(setStateByWindowManager(big));
        else if (fullScreen)
            m_window->showFullScreen();
        else
            m_window->showMaximized();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->windowState() == big && !m_window->sizer()->stateChangePending(), 5000);
        STEP(unplugRight());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->screenCheckPending(), 5000);
        QCOMPARE(m_window->windowState(), big);
        QCOMPARE(m_window->geometry(), saved);   // the system left it there
        if (confirmedLate)
            m_window->sizer()->setStateChangeTimeoutForTests(kLateConfirmMs);
        if (byWindowManager) {
            STEP(setStateByWindowManager(Qt::WindowNoState));
        } else {
            QElapsedTimer sinceAsked;
            sinceAsked.start();
            m_window->showNormal();
            if (confirmedLate) {
                // The check after the change runs while the change still
                // waits, and leaves the window where it is.
                QVERIFY(m_window->sizer()->stateChangePending());
                QVERIFY(m_window->sizer()->screenCheckPending());
                QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->screenCheckPending(), 5000);
                QVERIFY2(m_window->sizer()->stateChangePending(),
                         qPrintable(QStringLiteral("confirmed after %1 ms, before the check").arg(sinceAsked.elapsed())));
                QCOMPARE(m_window->geometry(), saved);
            }
        }
        QTRY_VERIFY_WITH_TIMEOUT(m_window->windowState() == Qt::WindowNoState, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(kLeftGeometry.contains(m_window->geometry()), kLateConfirmMs + 5000);
        STEP(checkOnScreen(kLeft));
        QCOMPARE(m_window->size(), saved.size());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending() && !m_window->sizer()->screenCheckPending(),
                                 WindowSizer::kSaveDelayMs + 2000);
        const sizing::WindowPlacement remembered = sizing::loadPlacement(QSettings());
        QVERIFY2(kLeftGeometry.contains(remembered.geometry), qPrintable(describe(remembered.geometry)));
        QVERIFY(!remembered.maximized);
    }

    // The monitor the window is on gets smaller while the player runs, here
    // a smaller one in its place: the window, mostly still on it and so not
    // lost, no longer fits it. It is shrunk onto it, keeping its shape, as
    // a start-up would do, rather than left sticking out past its edges
    // with its controls out of sight. As at a start-up, the size the user
    // chose stays the one remembered.
    void shrunkOntoItsMonitorWhenThatGetsSmaller()
    {
        const QRect saved(1650, 60, 1500, 1050);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        // The smaller monitor first, over the right-hand one, then that one
        // unplugged: at no moment is the window off the screens.
        STEP(plugIn(kSmall, kSmallGeometry));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        STEP(checkOnScreen(kSmall));
        const QSize got = m_window->size();
        QVERIFY2(qAbs(double(got.width()) / got.height() - double(saved.width()) / saved.height()) < 0.01,
                 qPrintable(describe(m_window->geometry())));
        // As large as that screen allows (start-up's rule: the height limits
        // here, between the title bar and the bottom border it assumes
        // without a window manager).
        QCOMPARE(got.height(), kSmallGeometry.height() - sizing::kAssumedTitleBarHeight - sizing::kAssumedBorder);
        // Mostly where it was: moved only as far as needed.
        QCOMPARE(m_window->x(), saved.x());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
    }

    // What counts is the client area with its title bar, as at start-up: a
    // window whose client area alone would still fit the smaller monitor,
    // but not with its title bar above it, is shrunk too.
    void titleBarCountsWhenItsMonitorGetsSmaller()
    {
        // No window manager draws a frame here: the one remembered from the
        // last run stands in for it (WindowSizer::marginsForFit()).
        const QMargins frame(1, 20, 1, 5);
        // 790 high, 810 with its title bar; Small is 800 high.
        const QRect saved(1650, 100, 1000, 790);
        remember(saved, kRight, frame);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(plugIn(kSmall, kSmallGeometry));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        const QRect clientAndTitle = m_window->geometry().adjusted(0, -frame.top(), 0, 0);
        QVERIFY2(kSmallGeometry.contains(clientAndTitle), qPrintable(describe(m_window->geometry())));
        QCOMPARE(m_window->height(), kSmallGeometry.height() - frame.top());
    }

    // A monitor smaller only for a while (a resolution lowered for a game
    // or a projector, then raised again): the window is shrunk onto it, but
    // the size the user chose stays the remembered one, as at start-up
    // (WindowSizer::restore()). With the larger monitor back, the next start
    // opens at that size again.
    void rememberedSizeSurvivesAMonitorSmallerForAWhile()
    {
        const QRect saved(1650, 60, 1500, 1050);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(plugIn(kSmall, kSmallGeometry));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        STEP(checkOnScreen(kSmall));
        const QRect shrunk = m_window->geometry();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
        // The larger monitor back, the smaller one gone: the window, on it
        // and smaller than it, stays as it is...
        STEP(plugIn(kRight, kRightGeometry));
        STEP(unplug(kSmall));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->screenCheckPending(), 5000);
        QCOMPARE(m_window->geometry(), shrunk);
        // ...and quitting keeps the size the user chose.
        m_window->close();
        m_window.reset();
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
    }

    // After such a shrink, a change the user makes is remembered as ever.
    void aChangeAfterTheShrinkIsRemembered()
    {
        const QRect saved(1650, 60, 1500, 1050);
        remember(saved, kRight);
        STEP(openWindow());
        STEP(plugIn(kSmall, kSmallGeometry));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        const QRect chosen(1700, 100, 900, 600);
        m_window->setGeometry(chosen);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), chosen, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, chosen);
    }

    // The same, for a window that started maximised and was then made
    // normal by the user: the shrink must not count as a change of theirs
    // (WindowSizer::keepOnScreen() forgets that it started maximised), so
    // the size they chose stays the remembered one.
    void startedMaximisedThenNormalKeepsSizeOnAShrink()
    {
        const QRect saved(1650, 60, 1500, 1050);
        {
            sizing::WindowPlacement p;
            p.geometry = saved;
            p.screenName = kRight;
            p.maximized = true;
            QSettings settings;
            sizing::savePlacement(settings, p);
        }
        STEP(openWindow());
        QTRY_VERIFY_WITH_TIMEOUT(
            m_window->windowState() == Qt::WindowMaximized && !m_window->sizer()->stateChangePending(), 5000);
        m_window->showNormal();
        QTRY_VERIFY_WITH_TIMEOUT(
            m_window->windowState() == Qt::WindowNoState && !m_window->sizer()->stateChangePending(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), saved, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending() && !m_window->sizer()->screenCheckPending(), 5000);
        QCOMPARE(sizing::loadPlacement(QSettings()).maximized, false);
        STEP(plugIn(kSmall, kSmallGeometry));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        STEP(checkOnScreen(kSmall));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QTest::qWait(600);   // a late save from the window manager's own moves
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
    }

    // A window stretched across both monitors, wholly on them, is larger
    // than either, by the user's choice: a change to the screens that
    // leaves it on them (a monitor plugged in, and out again) leaves it be.
    void windowAcrossBothMonitorsIsLeftAlone()
    {
        const QRect saved(1000, 100, 2000, 800);
        remember(saved, kLeft);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(plugIn(kExtra, QRect(0, 1000, 400, 200)));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->screenCheckPending(), 5000);
        QCOMPARE(m_window->geometry(), saved);
        STEP(unplug(kExtra));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->screenCheckPending(), 5000);
        QCOMPARE(m_window->geometry(), saved);
    }

    // Fit uses the screen the window is on: on the taller right-hand monitor
    // a 9:16 video gets all of its 1200 px height, more than the primary
    // screen has.
    void fitUsesTheScreenTheWindowIsOn()
    {
        remember(QRect(1900, 150, 800, 500), kRight);
        STEP(openWindow());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        // (A first press looks for bars in the picture first: a moment.)
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QCOMPARE(fit.screenName, kRight);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY2(kRightGeometry.contains(m_window->sizer()->visibleWindow()), qPrintable(describe(m_window->geometry())));
        QCOMPARE(m_window->height(), kRightGeometry.height());
        QCOMPARE(m_window->screen()->name(), kRight);
    }

    // A window across both monitors is fitted to the one holding most of it,
    // here the left one, though the right one is larger.
    void fitUsesTheScreenHoldingMostOfTheWindow()
    {
        remember(QRect(1000, 200, 1000, 600), kLeft);   // 600 px on the left, 400 on the right
        STEP(openWindow());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        // (A first press looks for bars in the picture first: a moment.)
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QCOMPARE(fit.screenName, kLeft);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY(kLeftGeometry.contains(m_window->sizer()->visibleWindow()));
        // As tall as that screen allows, give or take the few pixels Fit may
        // leave to avoid a bar (sizing::fitSearchRange()).
        QVERIFY2(m_window->height() >= kLeftGeometry.height() - sizing::fitSearchRange(m_window->devicePixelRatio()), qPrintable(describe(m_window->geometry())));
    }

    // After its monitor was unplugged, Fit sizes the window to the screen it
    // is on now.
    void fitAfterTheMonitorIsUnplugged()
    {
        remember(QRect(1900, 150, 800, 500), kRight);
        STEP(openWindow());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        STEP(unplugRight());
        QTRY_VERIFY_WITH_TIMEOUT(kLeftGeometry.contains(m_window->geometry()), 5000);
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        // (A first press looks for bars in the picture first: a moment.)
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QCOMPARE(fit.screenName, kLeft);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY(kLeftGeometry.contains(m_window->sizer()->visibleWindow()));
    }

    // The automatic Fit fitted the window to the next video before its first
    // picture (WindowSizer::fitAhead()), then the monitor it is on got
    // smaller while that picture was still to come: the window, shrunk onto
    // it, is fitted again once the picture comes, to the screen it is on
    // now. That size was the system's; one the person gives the window in
    // that wait stays (tst_window_size, changeBeforeTheFirstPictureStays).
    void autoFitAfterItsMonitorGotSmallerBeforeThePicture()
    {
        remember(QRect(1650, 60, 800, 500), kRight);
        STEP(openWindow());
        m_window->sizer()->setAutoFit(true);
        MpvPlayer *player = m_window->player();
        FitSpy fitted(m_window->sizer());
        {
            holdmpv::BeforeNextFile held(*player);
            m_window->openFiles({kData + QStringLiteral("/color_640x360_aspect235.mkv")});   // shown 846x360
            VP_TRY_FITS(fitted, 1, 10000);   // fitted ahead, from the header
            QVERIFY(held.reached());
            const QRect ahead = m_window->geometry();
            QCOMPARE(m_window->sizer()->lastFit().screenName, kRight);
            QVERIFY2(ahead.width() > kSmallGeometry.width(), qPrintable(describe(ahead)));
            STEP(plugIn(kSmall, kSmallGeometry));
            STEP(unplug(kRight));
            QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != ahead && !m_window->sizer()->screenCheckPending(), 5000);
            qInfo("Shrunk onto the smaller monitor: %s", qPrintable(describe(m_window->geometry())));
        }   // mpv goes on, and shows the picture
        VP_TRY_FITS(fitted, 2, 10000);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QCOMPARE(fit.screenName, kSmall);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        STEP(checkOnScreen(kSmall));
    }

    // Undo after a Fit puts the window back where the person had it, as a
    // start-up would: its monitor made smaller since the Fit (a lower
    // resolution, a smaller monitor in its place), it is shrunk onto it
    // rather than left sticking out past its edges. The Fit's window, which
    // still fits that monitor, could be undone all the while.
    void undoFitPlacesTheWindowOnTheScreensAsTheyAreNow()
    {
        const QRect saved(1650, 60, 1500, 1050);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(play("color_1920x804.mp4", {1920, 804}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        m_window->fitWindowToVideo();   // pressed twice quickly
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        const QRect fit = m_window->geometry();
        // As wide as the monitor, and shorter than the one in its place.
        const QRect shorter(kRightGeometry.topLeft(), QSize(kRightGeometry.width(), 1000));
        QVERIFY2(shorter.contains(sizer->visibleWindow()), qPrintable(describe(fit)));
        STEP(plugIn(kSmall, shorter));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), 5000);
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), fit);
        QVERIFY(sizer->canUndoFit());
        m_window->undoLast();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != fit, 5000);
        QTest::qWait(200);
        STEP(checkOnScreen(kSmall));
        const QSize got = m_window->size();
        QVERIFY2(got.height() < saved.height(), qPrintable(describe(m_window->geometry())));
        QVERIFY2(qAbs(double(got.width()) / got.height() - double(saved.width()) / saved.height()) < 0.01,
                 qPrintable(describe(m_window->geometry())));
        QCOMPARE(m_window->x(), saved.x());   // moved only as far as needed
        // As when the monitor gets smaller under the window, the size the
        // person chose is the one remembered, not the Fit's or the shrunk one.
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
    }

    // The window's monitor unplugged, and the monitor left beside it too
    // narrow for it: the window, mostly off the screens now (lost), is
    // brought back onto that one and shrunk to fit it. As when a monitor
    // only gets smaller under the window, the size the person chose stays
    // the remembered one: with the larger monitor back, the next start
    // opens at it again. (A lost window that only moves, at its own size,
    // is remembered where it now is: broughtBackWhenItsMonitorIsUnplugged.)
    void lostWindowShrunkOntoAnotherMonitorKeepsItsSize()
    {
        const QRect saved(1620, 100, 1560, 300);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        // A narrow monitor under part of the window, then the right-hand
        // one unplugged: most of the window is then off the screens.
        const QRect narrow(2052, 0, 695, 1200);
        STEP(plugIn(kSmall, narrow));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != saved && !m_window->sizer()->screenCheckPending(), 5000);
        STEP(checkOnScreen(kSmall));
        QVERIFY2(m_window->width() < saved.width(), qPrintable(describe(m_window->geometry())));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QTest::qWait(300);   // a late save would show here
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
        // A change the person makes after it is remembered as ever.
        const QRect chosen(narrow.x() + 20, 200, 600, 200);
        m_window->setGeometry(chosen);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), chosen, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, chosen);
    }

    // Started maximised on a monitor smaller than the size the person chose
    // (restore() shrinks the normal size onto it), then made normal by the
    // person: the window comes back at that shrunk size, on the monitor,
    // but the size the person chose stays the remembered one, now as a
    // normal window. Maximised again, and normal again, it stays so.
    void startedMaximisedOnASmallerMonitorThenNormalKeepsItsSize()
    {
        const QRect saved(1650, 60, 1500, 1050);
        {
            sizing::WindowPlacement p;
            p.geometry = saved;
            p.screenName = kRight;
            p.maximized = true;
            QSettings settings;
            sizing::savePlacement(settings, p);
        }
        const QRect shorter(kRightGeometry.topLeft(), QSize(kRightGeometry.width(), 1000));
        STEP(plugIn(kSmall, shorter));
        STEP(unplug(kRight));
        STEP(openWindow());
        WindowSizer *sizer = m_window->sizer();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 5000);
        for (int round = 0; round < 2; ++round) {
            m_window->showNormal();
            QTRY_VERIFY_WITH_TIMEOUT(!m_window->isMaximized() && !sizer->stateChangePending(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending() && !sizer->screenCheckPending(), 5000);
            STEP(checkOnScreen(kSmall));
            QVERIFY2(m_window->height() < saved.height(), qPrintable(describe(m_window->geometry())));
            QTest::qWait(300);   // a late save would show here
            sizing::WindowPlacement p = sizing::loadPlacement(QSettings());
            QCOMPARE(p.geometry, saved);
            QVERIFY(!p.maximized);   // the person made it normal: it starts normal
            if (round == 1)
                break;
            m_window->showMaximized();
            QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
            p = sizing::loadPlacement(QSettings());
            QCOMPARE(p.geometry, saved);
            QVERIFY(p.maximized);
        }
    }

    // Undo after a Fit, to a window of the person's that is lost now (its
    // monitor unplugged since the Fit, the one left too narrow for it): it
    // is placed on that monitor, shrunk, and the size the person chose
    // stays the remembered one, as when that happens under the window.
    void undoFitToALostWindowKeepsItsSize()
    {
        const QRect saved(1620, 100, 1560, 300);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(play("color_720x1280.mp4", {720, 1280}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        const QRect fit = m_window->geometry();
        // A narrow monitor that holds the Fit's window but only a small
        // part of the person's.
        const QRect visible = sizer->visibleWindow();
        const QRect narrow(visible.x() - 10, 0, visible.width() + 20, 1200);
        STEP(plugIn(kSmall, narrow));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), 5000);
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), fit);
        QVERIFY(sizer->canUndoFit());
        m_window->undoLast();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != fit, 5000);
        QTest::qWait(200);
        STEP(checkOnScreen(kSmall));
        QVERIFY2(m_window->width() < saved.width(), qPrintable(describe(m_window->geometry())));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, saved);
    }

    // Undo after a Fit, to a window of the person's that is lost now (its
    // monitor unplugged since the Fit) but fits the monitor left: it is
    // only moved onto it, at its own size, and remembered where it now is,
    // as a lost window that only moves under the person is
    // (broughtBackWhenItsMonitorIsUnplugged). The old place, on a monitor
    // that is gone, is not the one the next start opens at.
    void undoFitToALostWindowThatOnlyMovesIsRememberedWhereItIs()
    {
        // Mostly on the right-hand monitor: with that one gone, less than
        // half of it is on the screens.
        const QRect saved(1300, 100, 650, 300);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        STEP(play("color_720x1280.mp4", {720, 1280}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        const QRect fit = m_window->geometry();
        // A narrow monitor that holds the Fit's window, right of the
        // left-hand one, so the person's window is lost but would fit there.
        const QRect visible = sizer->visibleWindow();
        const int left = qMax(kLeftGeometry.right() + 1, visible.x() - 10);
        const QRect narrow(left, 0, visible.right() + 11 - left, 1200);
        QVERIFY2(narrow.contains(visible), qPrintable(describe(visible)));
        STEP(plugIn(kSmall, narrow));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), 5000);
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), fit);
        QVERIFY(sizer->canUndoFit());
        m_window->undoLast();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() != fit, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), 5000);
        QTest::qWait(200);
        STEP(checkOnScreen(kLeft));
        QCOMPARE(m_window->size(), saved.size());   // only moved
        QVERIFY2(m_window->geometry() != saved, qPrintable(describe(m_window->geometry())));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QTest::qWait(300);   // a late save would show here
        const sizing::WindowPlacement p = sizing::loadPlacement(QSettings());
        QCOMPARE(p.geometry, m_window->geometry());
        QVERIFY(!p.maximized);
    }

    // Undo after a Fit from maximised, the monitor made smaller since: the
    // window is maximised again, with the person's normal size shrunk onto
    // the monitor. Made normal by the person, it comes back at that shrunk
    // size, and the size they chose stays the remembered one.
    void undoFitToMaximisedOnASmallerMonitorThenNormalKeepsItsSize()
    {
        const QRect saved(1650, 60, 1500, 1050);
        remember(saved, kRight);
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), saved);
        WindowSizer *sizer = m_window->sizer();
        m_window->showMaximized();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 5000);
        STEP(play("color_1920x804.mp4", {1920, 804}));
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->stateChangePending() && !sizer->checkAfterFitPending(),
                                 WindowSizer::kStateChangeTimeoutMs + WindowSizer::kVerifyDelayMs + 2000);
        QTRY_VERIFY_WITH_TIMEOUT(sizer->canUndoFit(), 5000);
        const QRect fit = m_window->geometry();
        const QRect shorter(kRightGeometry.topLeft(), QSize(kRightGeometry.width(), 1000));
        STEP(plugIn(kSmall, shorter));
        STEP(unplug(kRight));
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), 5000);
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), fit);
        QVERIFY(sizer->canUndoFit());
        m_window->undoLast();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        sizing::WindowPlacement p = sizing::loadPlacement(QSettings());
        QCOMPARE(p.geometry, saved);
        QVERIFY(p.maximized);
        m_window->showNormal();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isMaximized() && !sizer->stateChangePending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending() && !sizer->screenCheckPending(), 5000);
        STEP(checkOnScreen(kSmall));
        QVERIFY2(m_window->height() < saved.height(), qPrintable(describe(m_window->geometry())));
        QTest::qWait(300);   // a late save would show here
        p = sizing::loadPlacement(QSettings());
        QCOMPARE(p.geometry, saved);
        QVERIFY(!p.maximized);
    }

private:
    void stop() { m_stopped = true; }

    void unplugRight()
    {
        if (!xrandr({QStringLiteral("--delmonitor"), kRight})) {
            stop();
            QFAIL("xrandr could not remove the right-hand monitor");
        }
        QTRY_VERIFY(!screenNamed(kRight));
        QCOMPARE(QGuiApplication::screens().size(), 1);
    }

    void unplug(const QString &name)
    {
        if (!xrandr({QStringLiteral("--delmonitor"), name})) {
            stop();
            QFAIL(qPrintable(QStringLiteral("xrandr could not remove the monitor ") + name));
        }
        QTRY_VERIFY(!screenNamed(name));
    }

    /// Adds a monitor `name` at `geometry` (96 dpi, as with-xvfb.sh's).
    void plugIn(const QString &name, const QRect &geometry)
    {
        const QString arg = QStringLiteral("%1/%2x%3/%4+%5+%6")
                                .arg(geometry.width()).arg(geometry.width() * 254 / 960)
                                .arg(geometry.height()).arg(geometry.height() * 254 / 960)
                                .arg(geometry.x()).arg(geometry.y());
        if (!xrandr({QStringLiteral("--setmonitor"), name, arg, QStringLiteral("none")})) {
            stop();
            QFAIL(qPrintable(QStringLiteral("xrandr could not add the monitor ") + name));
        }
        QTRY_VERIFY(screenNamed(name));
        QCOMPARE(screenNamed(name)->geometry(), geometry);
    }

    /// Does what a window manager does when the user maximises the window,
    /// puts it in full screen or makes it normal again: sets the window's
    /// _NET_WM_STATE, which Qt reports as a state change from the system (not
    /// one the player asked for).
    void setStateByWindowManager(Qt::WindowState state)
    {
#ifdef VP_HAVE_XCB
        auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
        QVERIFY(x11);
        xcb_connection_t *c = x11->connection();
        const auto atom = [c](const char *name) {
            xcb_intern_atom_reply_t *reply =
                xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, uint16_t(strlen(name)), name), nullptr);
            const xcb_atom_t a = reply ? reply->atom : xcb_atom_t(XCB_ATOM_NONE);
            free(reply);
            return a;
        };
        std::vector<xcb_atom_t> states;
        if (state == Qt::WindowMaximized)
            states = {atom("_NET_WM_STATE_MAXIMIZED_VERT"), atom("_NET_WM_STATE_MAXIMIZED_HORZ")};
        else if (state == Qt::WindowFullScreen)
            states = {atom("_NET_WM_STATE_FULLSCREEN")};
        else
            QVERIFY2(state == Qt::WindowNoState, "only maximised, full screen or normal");
        xcb_change_property(c, XCB_PROP_MODE_REPLACE, xcb_window_t(m_window->winId()), atom("_NET_WM_STATE"),
                            XCB_ATOM_ATOM, 32, uint32_t(states.size()), states.data());
        xcb_flush(c);
#else
        Q_UNUSED(state);
        stop();
        QFAIL("built without libxcb: cannot act as the window manager");
#endif
    }

    void openWindow()
    {
        m_window = std::make_unique<MainWindow>();
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        qInfo("Window opened at %s on %s", qPrintable(describe(m_window->geometry())),
              qPrintable(m_window->screen()->name()));
    }

    /// The whole window, title bar included, lies on the screen `name`.
    void checkOnScreen(const QString &name)
    {
        const QScreen *screen = screenNamed(name);
        QVERIFY(screen);
        const QRect visible = m_window->sizer()->visibleWindow();
        QVERIFY2(screen->availableGeometry().contains(visible),
                 qPrintable(QStringLiteral("window %1 is not on %2 (%3)")
                                .arg(describe(visible), name, describe(screen->availableGeometry()))));
    }

    void play(const QString &file, QSize video)
    {
        m_window->openFiles({kData + QLatin1Char('/') + file});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), file, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->videoSize(), video, 10000);
    }

    std::unique_ptr<MainWindow> m_window;
    bool m_stopped = false;
};

QTEST_MAIN(TestScreens)
#include "tst_screens.moc"
