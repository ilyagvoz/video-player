#include "WindowSizer.h"
#include "sizing/NativePixels.h"

#include "player/MpvPlayer.h"
#include "player/PictureTrim.h"

#include <QLayout>
#include <QEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QWidget>
#include <QWindow>
#include <QWindowStateChangeEvent>

#include <algorithm>
#include <cmath>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif

namespace {

constexpr Qt::WindowStates kNotNormal = Qt::WindowMaximized | Qt::WindowFullScreen | Qt::WindowMinimized;
constexpr Qt::WindowStates kSizeStates = Qt::WindowMaximized | Qt::WindowFullScreen;
/// States the automatic Fit leaves alone: the user chose them.
constexpr Qt::WindowStates kNoAutoFit = Qt::WindowFullScreen | Qt::WindowMinimized;

} // namespace

WindowSizer::WindowSizer(QWidget *window, QWidget *videoArea, MpvPlayer *player)
    : QObject(window)
    , m_window(window)
    , m_videoArea(videoArea)
    , m_player(player)
    , m_trim(new PictureTrim(player, this))
    , m_animationLosesStates(QGuiApplication::platformName() == QLatin1String("cocoa"))
{
    // Fit's look for black bars in the picture is done: fit, if a Fit waits
    // for it; else one still waiting for the window state fits what shows now.
    connect(m_trim, &PictureTrim::ready, this, &WindowSizer::onTrimReady);
    connect(m_trim, &PictureTrim::dropped, this, [this] {
        cancelFit("the file ended, or another was opened, while looking for bars in the picture");
    });

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &WindowSizer::save);

    m_stateTimeout.setSingleShot(true);
    m_stateTimeout.setInterval(kStateChangeTimeoutMs);
    connect(&m_stateTimeout, &QTimer::timeout, this, [this] {
        // No word from the window system (Windows leaving full screen, Linux
        // without a window manager): take the change as done.
        confirmState("no word from the window system");
    });

    m_verifyTimer.setSingleShot(true);
    m_verifyTimer.setInterval(kVerifyDelayMs);
    connect(&m_verifyTimer, &QTimer::timeout, this, [this] {
        // After leaving full screen or maximised, the end of a platform
        // animation (macOS un-zooming, a window manager restoring its own
        // size) may undo the Fit's size: fit once more. Only once, and only
        // if the window has a size the system would put back: a move, or a
        // resize to any other size, is the user's.
        if (m_fitRetried || !m_lastFit.valid || !isNormal() || m_stateUnconfirmed)
            return;
        if (m_window->size() == m_lastFit.geometry.size()) {
            // The size held, but the frame may have changed since the Fit
            // measured it: a window manager that gave the window's borders
            // back only after the Fit's wait for them (kFrameWaitMs), with
            // other borders than the window had when it was last normal. The
            // window, frame included, then reaches past the screen's edges:
            // fit once more with the frame it has now. Unless the person
            // moved it meanwhile: a move is theirs, as below. A frame that
            // is still that of the state left is no news: the Fit used the
            // normal one.
            const QMargins now = measuredMargins();
            if (!now.isNull() && now != m_frameToComeFrom)
                m_frameToCome = false;   // here by this check: it decides
            if (now.isNull() || now == m_lastFit.frameMargins || isFrameOfStateLeft(now))
                return;
            if (!sizing::refitForNewFrame(m_lastFit.geometry, m_lastFit.frameMargins, m_window->geometry(), now)) {
                qInfo("Fit: the window was moved to %d,%d right after; keeping that place", m_window->x(),
                      m_window->y());
                return;
            }
            m_fitRetried = true;
            qInfo("Fit: the window's frame changed from %d,%d,%d,%d to %d,%d,%d,%d afterwards; fitting again",
                  m_lastFit.frameMargins.left(), m_lastFit.frameMargins.top(), m_lastFit.frameMargins.right(),
                  m_lastFit.frameMargins.bottom(), now.left(), now.top(), now.right(), now.bottom());
            applyFit(true);
            return;
        }
        if (!isSizeFromBeforeFit()) {
            qInfo("Fit: the window was resized to %dx%d right after; keeping that size", m_window->width(),
                  m_window->height());
            return;
        }
        m_fitRetried = true;
        qInfo("Fit: the system changed the window to %dx%d afterwards; fitting again",
              m_window->width(), m_window->height());
        applyFit(true);
    });

    // A Fit made without a normal window's frame: the window manager may
    // give it back after the check after the Fit, with no move or resize
    // of the window (X11: the client area stays where it is).
    m_frameToComeTimer.setInterval(kFrameToComePollMs);
    connect(&m_frameToComeTimer, &QTimer::timeout, this, [this] {
        if (m_frameToCome && m_frameToComeSince.elapsed() > kFrameToComeMs) {
            qInfo("Fit: the window got no other frame within %d ms of the Fit; keeping the one it fitted by",
                  kFrameToComeMs);
            m_frameToCome = false;
        }
        // The frame came, and the window wasn't fitted again with it (the
        // person's size or place, or another video, wins): check the window
        // against the screen, once the window manager is done with it.
        if (m_frameToCome && !refitForLateFrame() && m_frameCameUnfitted)
            m_screensTimer.start();
        if (!m_frameToCome)
            m_frameToComeTimer.stop();
    });

    m_frameTimer.setSingleShot(true);
    m_frameTimer.setInterval(kFrameWaitMs);
    connect(&m_frameTimer, &QTimer::timeout, this, [this] {
        if (!m_fitPending || m_stateUnconfirmed)
            return;
        // The wait is over, but the player itself may have been held up
        // through it (a busy computer drawing a 4K picture): Qt runs a
        // timer that is overdue before it reads what the window system
        // sent meanwhile, and that may be the very frame waited for, sent
        // in time. So the window system's news that is in by now is heard
        // first (onFrameMaybeBack()): two queued steps from here. In each
        // pass of its event loop Qt sends the queued calls first and reads
        // the window system's news last (Linux, glib), and only news that
        // was in when the pass began. News that came in later, as while
        // the player was held up after this timer ran, is read in the next
        // pass, after the first step: the second step comes after it.
        // (With one step, under heavy load, the frame was in, unread, when
        // the Fit went ahead without it.)
        m_frameWaitEnding = true;
        const auto afterTheNews = [this](auto then) {
            QMetaObject::invokeMethod(
                this,
                [this, then] {
                    if (m_frameWaitEnding)   // else the frame came, or the Fit was dropped or asked for again
                        then();
                },
                Qt::QueuedConnection);
        };
        afterTheNews([this, afterTheNews] {
            afterTheNews([this] {
                m_frameWaitEnding = false;
                if (!m_fitPending || m_stateUnconfirmed)
                    return;
                if (!isFrameOfStateLeft(measuredMargins())) {
                    // It came (Qt may take a new frame in without a move or
                    // a resize of the window, when the window had its new
                    // geometry already).
                    m_frameOfStateLeftValid = false;
                    qInfo("Fit: the window got a normal window's frame after %lld ms",
                          static_cast<long long>(m_waitingSince.elapsed()));
                    applyFit(true);
                    return;
                }
                // The window manager hasn't given the window a normal
                // window's frame: fit with the one it had when it was last
                // normal, which is the one it gives back.
                qInfo("Fit: the window still has the frame of the state it left after %lld ms; fitting with the "
                      "frame it had when it was last normal",
                      static_cast<long long>(m_waitingSince.elapsed()));
                m_frameWaitOver = true;
                applyFit(true);
                m_frameWaitOver = false;
            });
        });
    });

    // A Fit still waiting for the window system, or its check, was for the
    // video showing then: it is dropped when the video changes.
    connect(m_player, &MpvPlayer::videoSizeChanged, this, [this](const QSize &size) {
        // (The trim of the picture's bars changes its size on its own way
        // to the Fit: onTrimReady().)
        if (m_trim->isPreparing())
            return;
        if (size != m_fitVideo && (m_fitPending || m_verifyTimer.isActive()))
            cancelFit("the video changed");
    });

    // Fit pressed while the next file was starting: now its size is known.
    // An audio file has none, and fit() then does nothing.
    connect(m_player, &MpvPlayer::videoSizeSettled, this, [this] {
        if (!m_fitWhenSettled)
            return;
        m_fitWhenSettled = false;
        // Another file asked for since Fit was pressed (Next again): that
        // file wasn't the one showing, and a new file never resizes the
        // window by itself.
        if (m_player->loadSerial() != m_fitWhenSettledLoad) {
            qInfo("Fit: dropped, another file was opened before the picture's size was known");
            m_buttonFitOnItsWay = false;
            emit fitDropped(QStringLiteral("another file was opened before the picture's size was known"));
            return;
        }
        fitVideo(m_fitWhenSettledLooks);
    });
    connect(m_player, &MpvPlayer::videoSizeSettled, this, &WindowSizer::onVideoSizeSettled);

    // Monitors unplugged, rearranged or set to a lower resolution while the
    // player runs: keep the window where it can be seen and grabbed.
    m_screensTimer.setSingleShot(true);
    m_screensTimer.setInterval(kScreenSettleMs);
    connect(&m_screensTimer, &QTimer::timeout, this, &WindowSizer::keepOnScreen);
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [this](QScreen *screen) {
        watchScreen(screen);
        onScreensChanged();
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, &WindowSizer::onScreensChanged);
    const QList<QScreen *> screens = QGuiApplication::screens();
    for (QScreen *screen : screens)
        watchScreen(screen);

    m_widgetState = m_window->windowState();
    m_window->installEventFilter(this);
    m_videoArea->installEventFilter(this);
    m_minimumWanted = m_window->minimumSize();
    alignSizeSteps(m_window->size());
}

void WindowSizer::alignSizeSteps(const QSize &client)
{
    // On X11 at 150 % or 175 % the window manager makes only sizes a whole
    // number of steps (2 physical pixels) from the window's base size, or
    // from its minimum size (openbox, with Qt's own base size): any other is
    // cut by a pixel, and a fitted picture gets a bar. Both are set so the
    // steps go through `client` (sizing::stepOrigin()). Set before the
    // window is asked for that size: the window manager reads the new steps
    // first. Elsewhere this changes nothing.
    if (!sizing::usesLogicalPixelSteps(QGuiApplication::platformName()) || client.isEmpty())
        return;
    const qreal dpr = m_window->devicePixelRatioF();
    const sizing::StepOrigin origin =
        sizing::stepOrigin(client, m_minimumWanted, dpr, sizing::sizeStepFor(true, dpr));
    if (!origin.base.isValid())
        return;   // a whole scaling: every size is a whole step
    if (m_window->baseSize() != origin.base)
        m_window->setBaseSize(origin.base);
    if (!m_minimumWanted.isEmpty() && m_window->minimumSize() != origin.minimum)
        m_window->setMinimumSize(origin.minimum);
}

void WindowSizer::watchScreen(QScreen *screen)
{
    connect(screen, &QScreen::geometryChanged, this, &WindowSizer::onScreensChanged);
    connect(screen, &QScreen::availableGeometryChanged, this, &WindowSizer::onScreensChanged);
}

void WindowSizer::onScreensChanged()
{
    m_screensChanged = true;
    m_screensTimer.start();
}

void WindowSizer::keepOnScreen()
{
    // Maximised and full-screen windows follow their screen (the system
    // moves them); a state change on its way is left to finish. Both are
    // checked again once the window is normal (onWindowStateChanged(),
    // confirmState()).
    if (!m_window->isVisible() || !isNormal() || m_stateUnconfirmed)
        return;
    if (m_fitPending) {
        // So is a Fit on its way after the window left maximised or full
        // screen: it places the window on a screen itself, and while it
        // waits for the window manager to give the window a normal
        // window's frame (kFrameWaitMs), the window still has the
        // geometry of the state it left (openbox gives both back
        // together). On a busy computer this check could run in the wait
        // and shrink that maximised geometry as if a monitor had changed,
        // just before the Fit. Checked again once the Fit is done (or
        // dropped).
        m_screensTimer.start();
        return;
    }
    if (m_fitAfterTrim || m_verifyTimer.isActive()) {
        // So is a Fit waiting for the look for bars in the picture (the
        // window may still have the maximised geometry the window system
        // kept through the look: shrunk here, the Fit took that for the
        // person's resize, and was dropped), and a Fit after leaving
        // maximised or full screen until its check (kVerifyDelayMs). That
        // check fits again with the frame the window has by then, which
        // may be wider than the one the Fit used (openbox gives the
        // borders back late, and the frame remembered from when the window
        // was last normal can be narrower: from another scaling, another
        // window manager). The window with its real borders then reaches
        // past the screen. Shrunk here first, it lost the video's shape,
        // with a thin bar, and the check took that size for the person's,
        // and kept it. Checked again once the check is done: then only a
        // monitor change, or the person, can have put the window off the
        // screens.
        m_screensTimer.start();
        return;
    }
    // The frame a Fit was made without has come since its check, and
    // makes the window, frame included, too large for the screen: fitted
    // once more with it, not shrunk here out of the video's shape.
    if (refitForLateFrame()) {
        if (m_fitPending || m_fitAfterTrim)
            m_screensTimer.start();   // that Fit still on its way: checked again after it
        return;
    }
    const sizing::Screens screens = sizing::currentScreens();
    const QMargins margins = marginsForFit();
    // The frame a Fit was made without came, and the window kept another
    // size or place than the Fit's (refitForLateFrame()): placed by the
    // frame the Fit used, it may reach past the screen with this one.
    const bool frameCameUnfitted = std::exchange(m_frameCameUnfitted, false);
    const bool screensChanged = std::exchange(m_screensChanged, false);
    // Lost, or now larger than the screen it is on (that screen got
    // smaller under it): what a start-up would place anew. The client area
    // and title bar are what start-up keeps on screen. Not for the frame
    // alone, with the screens as they were: the window's size and place
    // are the person's (they moved or resized it), or the Fit's kept for
    // another video, and the new borders change them by a few pixels at
    // most. A window that a Fit to a 16:9 video made as tall as the
    // screen counts as larger than it with the new title bar, and placed
    // as after a monitor change it was pulled back from where the person
    // had just moved it, and shrunk. Only the move back below, then.
    const bool frameAlone = frameCameUnfitted && !screensChanged;
    const bool lost = !frameAlone && sizing::isWindowLost(visibleWindow(), margins.top(), screens);
    const QRect clientAndTitle = m_window->geometry().marginsAdded(QMargins(0, margins.top(), 0, 0));
    if (!lost && (frameAlone || !sizing::isWindowTooLarge(clientAndTitle, screens))) {
        // Neither, but the new borders may still put the title bar a few
        // pixels above the screen's top, where nobody can grab it, or an
        // edge just past the screen's: moved back, at the size it has (the
        // person's own, or the one it keeps for another video).
        const QMargins now = measuredMargins();
        if (!frameCameUnfitted || now.isNull() || now == m_frameCameFrom)
            return;
        const QRect placed =
            sizing::placedForNewFrame(m_window->geometry(), m_frameCameFrom, now, hiddenFrame(), screens);
        if (placed == m_window->geometry())
            return;
        qInfo("Window: its new frame %d,%d,%d,%d reached past the screen; moved from %d,%d to %d,%d at its size "
              "%dx%d",
              now.left(), now.top(), now.right(), now.bottom(), m_window->geometry().x(), m_window->geometry().y(),
              placed.x(), placed.y(), placed.width(), placed.height());
        m_window->setGeometry(placed);
        return;
    }
    // Placed as at start-up: on the screen holding most of it, else the
    // primary one; shrunk only if it is larger than that screen.
    sizing::WindowPlacement here;
    here.geometry = m_window->geometry();
    here.frameMargins = margins;
    const sizing::RestoredPlacement placed =
        sizing::restorePlacement(here, screens, kDefaultSize, ownMinimum());
    if (!placed.geometry.isValid() || placed.geometry == m_window->geometry())
        return;
    qInfo("Window: %s %s; moved from %d,%d %dx%d to %d,%d %dx%d on %s",
          lost ? "off the screens" : "larger than its screen",
          frameCameUnfitted ? "with the frame it got after a Fit" : "after a monitor change", here.geometry.x(),
          here.geometry.y(),
          here.geometry.width(), here.geometry.height(),
          placed.geometry.x(), placed.geometry.y(), placed.geometry.width(), placed.geometry.height(),
          placed.screenIndex >= 0 ? qPrintable(screens[placed.screenIndex].name) : "no screen");
    // Shrunk: the screen got smaller under the window, perhaps only for a
    // while (a resolution lowered for a game, a projector, a larger
    // scaling), or its monitor went and the one it is brought back onto is
    // smaller than it (a laptop unplugged from its big screen). As at
    // start-up (restore()), what was saved is the size the user chose, and
    // it stays until they change the window. With the larger screen back,
    // the next start opens at it again. A save still waiting is not
    // written first: it is more likely the system's own move at the change
    // (Windows moves a window whose scaling changed) than the user's, and
    // would be saved at the new scaling. A lost window brought back at its
    // own size is saved in its new place (rule 3): only where it was
    // changes, and there it can be reached.
    const bool shrunk = placed.geometry.width() < here.geometry.width()
        || placed.geometry.height() < here.geometry.height();
    if (!lost || shrunk) {
        m_keepSaved = true;
        m_restoredGeometry = placed.geometry;
        m_restoredMaximized = false;
    }
    alignSizeSteps(placed.geometry.size());
    m_aheadSize = QSize();   // a size of the system's, not the person's (onVideoSizeSettled())
    m_window->setGeometry(placed.geometry);
}

bool WindowSizer::isNormal() const
{
    return !(m_window->windowState() & kNotNormal);
}

// ---------------------------------------------------------------------------
// Rule 3: remembered placement

void WindowSizer::restore()
{
    QSettings settings;
    const sizing::WindowPlacement saved = sizing::loadPlacement(settings);
    if (saved.isValid())
        m_margins = saved.frameMargins;   // until the real frame can be measured
    const sizing::Screens screens = sizing::currentScreens();
    const sizing::RestoredPlacement placed = sizing::restorePlacement(saved, screens, kDefaultSize, ownMinimum());
    // At a fractional scaling the logical geometry is the saved physical
    // one rounded: showRestored() gives the window those pixels exactly.
    m_restoredNative = sizing::exactNativeGeometry(saved, placed, screens);
    // A fitted size comes back as it was, also where it lies on other steps
    // than the default ones (alignSizeSteps()).
    alignSizeSteps(placed.geometry.isValid() ? placed.geometry.size() : kDefaultSize);
    if (placed.geometry.isValid())
        m_window->setGeometry(placed.geometry);
    else
        m_window->resize(kDefaultSize);
    m_restoredMaximized = placed.maximized;
    // Until the user changes it, a window that had to be adjusted (another
    // scaling, other screens) keeps the saved placement as it was: the next
    // start, at the old scaling or with the old screens, gets it back
    // exactly, rather than a size rounded or shrunk each time (save()).
    m_keepSaved = placed.adjusted && saved.isValid() && placed.geometry.isValid();
    m_restoredGeometry = placed.geometry;
    if (placed.adjusted && saved.isValid())
        qInfo("Window: the remembered place did not fit the screens as they are now; moved to %d,%d %dx%d",
              placed.geometry.x(), placed.geometry.y(), placed.geometry.width(), placed.geometry.height());
}

void WindowSizer::showFittedTo(const QSize &video)
{
    if (m_autoFit && video.isValid()) {
        // Not laid out until it is shown: the window lays it out first
        // (MainWindow::showForFile()), so what it holds around the video
        // area (chrome()) is measured as it will be.
        const sizing::FitResult fit = sizing::fitWindowToVideo(fitRequest(video, 0), sizing::currentScreens());
        if (fit.valid) {
            qInfo("Fit: the first video is %dx%d: the window opens at %d,%d %dx%d", video.width(), video.height(),
                  fit.geometry.x(), fit.geometry.y(), fit.geometry.width(), fit.geometry.height());
            alignSizeSteps(fit.geometry.size());
            m_window->setGeometry(fit.geometry);
            m_window->show();
            return;
        }
    }
    showRestored();
}

void WindowSizer::opensAgain()
{
    m_againLoad = m_player->loadSerial();
    m_trim->keepForOpeningAgain();
}

bool WindowSizer::hasOpenedAgain() const
{
    return m_player->loadSerial() == m_againLoad;
}

void WindowSizer::fitAhead(const QSize &video)
{
    if (hasOpenedAgain())
        return;
    // Only where the automatic Fit will fit it anyway, as it is now: a normal
    // window, no state change or Fit of the button's under way. Not after a
    // Fit that trimmed bars, which leaves the next episode where the person
    // put it (isPlacedAfterTrimmedFit(), which needs the new file's frames).
    if (!m_autoFit || !video.isValid() || !m_window->isVisible() || !isNormal() || m_stateUnconfirmed
        || m_fitPending || m_fitAfterTrim || m_trimmedFitFrames.isValid())
        return;
    const sizing::FitRequest request = fitRequest(video, 0);
    const sizing::FitResult fit = sizing::fitWindowToVideo(request, sizing::currentScreens());
    if (!fit.valid)
        return;
    // Fitted to this file from here, resized now or of that size already:
    // a change the person makes before its picture comes is theirs.
    m_aheadLoad = m_player->loadSerial();
    m_aheadSize = fit.geometry.size();
    if (fit.geometry.size() == m_window->size())
        return;
    m_lastFit = fit;
    m_lastRequest = request;
    m_undoFit = {};   // the automatic Fit's size: no way back from a Fit by the button
    qInfo("Fit: the next video is %dx%d: the window fitted before its first picture, %d,%d %dx%d", video.width(),
          video.height(), fit.geometry.x(), fit.geometry.y(), fit.geometry.width(), fit.geometry.height());
    alignSizeSteps(fit.geometry.size());
    m_window->setGeometry(fit.geometry);
    // Rule 4, as the automatic Fit would have done.
    m_keepSaved = false;
    QSettings settings;
    sizing::savePlacement(settings, withNativePixels(sizing::placementAfterFit(fit)));
    emit fitted();
    updateCanUndoFit();
}

void WindowSizer::showRestored()
{
    if (m_restoredMaximized) {
        m_window->showMaximized();
        return;
    }
    m_window->show();
    // Rule 3 at a fractional scaling: Qt placed the window at the logical
    // geometry, which can be a pixel off the physical one saved (880 px at
    // 150 % is 586.67 logical pixels, saved as 587, which Qt makes 881):
    // the window gets the saved pixels, before its first picture is drawn.
    const QRect exact = std::exchange(m_restoredNative, QRect());
    if (!exact.isValid() || !isNormal() || m_window->geometry() != m_restoredGeometry)
        return;
    QRect now;
    if (!sizing::native::windowClientPixels(m_window->winId(), &now) || now == exact)
        return;
    if (sizing::native::setWindowClientPixels(m_window->winId(), exact))
        qInfo("Window: placed at the physical pixels it was left at, %d,%d %dx%d (Qt's rounding of its logical "
              "geometry made %d,%d %dx%d)",
              exact.x(), exact.y(), exact.width(), exact.height(), now.x(), now.y(), now.width(), now.height());
}

QRect WindowSizer::nativeClientFor(const QRect &logical) const
{
#ifdef Q_OS_WIN
    const QScreen *screen = m_window->screen();
    QRect native;
    if (!m_window->isVisible() || !isNormal() || !screen
        || !sizing::native::windowClientPixels(m_window->winId(), &native))
        return QRect();
    return sizing::nativeMatchesLogical(native, logical, sizing::screenFromQt(*screen)) ? native : QRect();
#else
    // macOS scales by whole ratios, where the logical geometry is exact;
    // on Linux the app does not ask the window system.
    Q_UNUSED(logical);
    return QRect();
#endif
}

sizing::WindowPlacement WindowSizer::withNativePixels(sizing::WindowPlacement p) const
{
    p.nativeGeometry = QRect();
    if (!p.isValid())
        return p;
    if (isNormal() && m_window->geometry() == p.geometry) {
        p.nativeGeometry = nativeClientFor(p.geometry);
    } else if (const QScreen *screen = m_window->screen(); screen && m_lastNormalNative.isValid()) {
        // Maximised or full screen: its normal geometry, if that is still
        // the one the physical pixels were read for.
        if (sizing::nativeMatchesLogical(m_lastNormalNative, p.geometry, sizing::screenFromQt(*screen)))
            p.nativeGeometry = m_lastNormalNative;
    }
    return p;
}

QMargins WindowSizer::measuredMargins() const
{
    const QRect g = m_window->geometry();
    const QRect f = m_window->frameGeometry();
    return QMargins(g.left() - f.left(), g.top() - f.top(), f.right() - g.right(), f.bottom() - g.bottom());
}

bool WindowSizer::isFrameOfStateLeft(const QMargins &frame) const
{
    return m_frameOfStateLeftValid && frame == m_frameOfStateLeft;
}

bool WindowSizer::isNormalFrame(const QMargins &live) const
{
    // A frame that reads as none after one was seen is a passing moment
    // (just after leaving full screen, or before a window manager has added
    // its frame), and so is the frame of the maximised or full-screen state
    // just left, before the window manager has given the window its normal
    // borders back (openbox).
    return m_margins.isNull() || (!live.isNull() && !isFrameOfStateLeft(live));
}

void WindowSizer::onFrameMaybeBack()
{
    // The window moved or was resized: if the window manager has given it
    // another frame than the state it left, that is a normal window's, and
    // a Fit waiting for it goes ahead.
    if (!m_frameOfStateLeftValid || !isNormal() || isFrameOfStateLeft(measuredMargins()))
        return;
    m_frameOfStateLeftValid = false;
    if (!m_frameTimer.isActive() && !m_frameWaitEnding)
        return;
    m_frameTimer.stop();
    m_frameWaitEnding = false;
    qInfo("Fit: the window got a normal window's frame after %lld ms", static_cast<long long>(m_waitingSince.elapsed()));
    // Outside this move or resize, as after a state change (confirmState()).
    QTimer::singleShot(0, this, [this] {
        if (m_fitPending && !m_stateUnconfirmed)
            applyFit(true);
    });
}

bool WindowSizer::refitForLateFrame()
{
    // Left to the check after the Fit while it waits (it fits again with
    // the frame there by then), and to a Fit on its way.
    if (!m_frameToCome || !m_lastFit.valid || !isNormal() || m_stateUnconfirmed || m_fitPending || m_fitAfterTrim
        || m_verifyTimer.isActive() || !m_window->isVisible())
        return false;
    const QMargins now = measuredMargins();
    if (now.isNull() || now == m_frameToComeFrom)
        return false;   // still to come
    m_frameToCome = false;
    if (now == m_lastFit.frameMargins)
        return false;   // the one the Fit used
    // Not fitted again below: the window was placed by the frame the Fit
    // used, and the check of the window against the screen (keepOnScreen())
    // looks whether it is still on it with this one. The caller starts it,
    // or is it.
    m_frameCameUnfitted = true;
    m_frameCameFrom = m_lastFit.frameMargins;
    // Moved or resized meanwhile (refitForNewFrame() allows the move by
    // the border's change that X11 makes): the person's.
    if (!sizing::refitForNewFrame(m_lastFit.geometry, m_lastFit.frameMargins, m_window->geometry(), now)) {
        qInfo("Fit: the window got a normal window's frame once moved or resized to %d,%d %dx%d; keeping that",
              m_window->x(), m_window->y(), m_window->width(), m_window->height());
        return false;
    }
    // Another video started since, and the window keeps its size for it
    // (Keep my size): nothing to fit again.
    if (m_player->videoSize() != m_fitVideo || !m_fitVideo.isValid()) {
        qInfo("Fit: the window got a normal window's frame after another video started; not fitting again");
        return false;
    }
    m_frameCameUnfitted = false;
    qInfo("Fit: the window's frame changed from %d,%d,%d,%d to %d,%d,%d,%d after the check after the Fit; fitting "
          "again",
          m_lastFit.frameMargins.left(), m_lastFit.frameMargins.top(), m_lastFit.frameMargins.right(),
          m_lastFit.frameMargins.bottom(), now.left(), now.top(), now.right(), now.bottom());
    m_fitRetried = true;
    return applyFit(true);
}

void WindowSizer::save()
{
    m_saveTimer.stop();
    // A minimised window has no useful geometry (Windows moves it far off
    // screen), and during a state change the window system has not got there
    // yet: keep what was saved before. (A confirmed change saves again.)
    if (!m_window->isVisible() || m_window->isMinimized() || m_stateUnconfirmed)
        return;

    sizing::WindowPlacement p;
    // Maximised or full screen: the size it comes back to.
    p.geometry = m_window->normalGeometry();
    if (isNormal()) {
        // Only a normal window has its real frame (none in full screen).
        // The window has kept still for kSaveDelayMs since the window
        // system placed it: a frame that still reads as that of the state
        // left is the one the window manager draws on this normal window.
        // Not before the window system has placed it at all since the
        // state change: on a busy computer its answer can be heard well
        // after kSaveDelayMs (0.8 s after a Fit on GitHub's machines).
        // Taken as a normal window's then, the frame of the state left
        // became the remembered one, and the check after the Fit
        // (m_verifyTimer) fitted again with it: the window with its real
        // borders reached past the screen's bottom.
        const QMargins live = measuredMargins();
        if (isFrameOfStateLeft(live) && m_placedSinceStateLeft && !m_stateUnconfirmed && !m_fitPending)
            m_frameOfStateLeftValid = false;
        if (isNormalFrame(live))
            m_margins = live;
    }
    p.frameMargins = m_margins;
    // Full screen is not restored: the window comes back as it was before.
    p.maximized = m_window->isFullScreen() ? m_maximizedBeforeFullScreen : m_window->isMaximized();
    if (const QScreen *screen = m_window->screen()) {
        p.screenName = screen->name();
        p.scale = screen->devicePixelRatio();
        p.screenOrigin = screen->geometry().topLeft();
        p.hasScreenOrigin = true;
    }
    if (!p.isValid())
        return;
    p = withNativePixels(p);
    if (isNormal())
        m_lastNormalNative = p.nativeGeometry;
    if (m_keepSaved) {
        // Still where restore() put it: what was saved stands. A pixel or
        // two of slack for a window manager that rounds the size to its own
        // steps (X11 at 150 %); nobody drags a window by so little.
        const auto nearly = [](int a, int b) { return std::abs(a - b) <= 2; };
        const QRect &r = m_restoredGeometry;
        if (nearly(p.geometry.x(), r.x()) && nearly(p.geometry.y(), r.y()) && nearly(p.geometry.width(), r.width())
            && nearly(p.geometry.height(), r.height())) {
            if (p.maximized == m_restoredMaximized)
                return;
            // Maximised, or made normal again, with the same normal place:
            // only that is the person's change. The normal size saved stays
            // (a maximised window started on a smaller screen than the size
            // the user chose, then made normal: restore() shrank that size
            // onto it; Undo after a Fit to such a window), and so does the
            // rest of what was saved.
            QSettings settings;
            sizing::WindowPlacement kept = sizing::loadPlacement(settings);
            if (kept.isValid()) {
                kept.maximized = p.maximized;
                sizing::savePlacement(settings, kept);
                m_restoredMaximized = p.maximized;
                return;
            }
        }
        m_keepSaved = false;
    }
    QSettings settings;
    sizing::savePlacement(settings, p);
}

void WindowSizer::flush()
{
    if (m_saveTimer.isActive())
        save();
}

// ---------------------------------------------------------------------------
// Window states

void WindowSizer::onWindowStateChanged(const QEvent *event)
{
    const Qt::WindowStates oldState = static_cast<const QWindowStateChangeEvent *>(event)->oldState();
    const Qt::WindowStates state = m_window->windowState();
    if ((state & Qt::WindowFullScreen) && !(oldState & Qt::WindowFullScreen))
        m_maximizedBeforeFullScreen = oldState & Qt::WindowMaximized;
    // The program asked for it (showNormal(), showFullScreen()...): Qt has
    // recorded the new state, the window system may still be on its way.
    // Unless it is there already: macOS un-zooms a maximised window at once,
    // and Qt reports that before this event (onSystemStateReported()).
    const bool reportedEarly = m_reportedEarly && m_reportedEarlyState == (state & kSizeStates);
    m_reportedEarly = false;
    m_widgetState = state;
    // Asked to leave maximised or full screen: the window still has the
    // frame of that state, and an X11 window manager may report the new
    // state before it gives the window its normal frame back (openbox
    // draws no side or bottom border on a maximised window). Until then,
    // that frame is not a normal window's (isNormalFrame(), applyFit()).
    // Where the two are the same (Windows, macOS, most window managers),
    // there is nothing to tell apart.
    if (state & kNotNormal) {
        m_frameOfStateLeftValid = false;
        m_frameToCome = false;
        m_frameCameUnfitted = false;
    } else if (!event->spontaneous() && (oldState & kSizeStates) && m_window->isVisible()) {
        m_frameOfStateLeft = measuredMargins();
        m_frameOfStateLeftValid = !m_margins.isNull() && m_frameOfStateLeft != m_margins;
        m_placedSinceStateLeft = false;
    }
    if (!event->spontaneous() && ((oldState ^ state) & kSizeStates) && m_window->windowHandle()) {
        if (reportedEarly) {
            // Nothing to wait for. One asked for earlier and still waiting
            // is over too (a Fit waiting for it goes ahead).
            confirmState("the window system reported it at once");
        } else {
            m_stateUnconfirmed = true;
            m_requestedState = state & kSizeStates;
            m_stateTimeout.start();
        }
    }
    // Normal again after maximised, full screen or minimised: the system puts
    // back the normal place it remembered, which may be on a monitor that
    // went meanwhile (keepOnScreen() leaves those states alone). Check it
    // once that place has arrived.
    if ((oldState & kNotNormal) && !(state & kNotNormal))
        m_screensTimer.start();
    m_saveTimer.start();
    // Out of full screen, or no longer minimised: fit the video that started
    // meanwhile. When the system changed the state (restored from the
    // taskbar), only once it has put the window back in its place.
    if (m_autoFitWaiting && !(state & kNoAutoFit))
        QTimer::singleShot(event->spontaneous() ? kStateChangeTimeoutMs : 0, this, &WindowSizer::fitAutomatically);
}

void WindowSizer::onSystemStateReported(const QEvent *event)
{
    // The state the window system has reached (QWindow keeps the reported
    // one; the widget may still show the one asked for).
    const QWindow *handle = m_window->windowHandle();
    if (!handle)
        return;
    if ((m_window->windowState() ^ m_widgetState) & kSizeStates) {
        // The widget has recorded a state the program asked for, and its
        // event saying so (onWindowStateChanged()) is still to come: the
        // window system reported while the change was being made. Qt on
        // macOS does this when it un-zooms a maximised window (showNormal()),
        // which happens at once. Without this, the change would wait for
        // kStateChangeTimeoutMs, and a Fit from maximised with it.
        m_reportedEarly = true;
        m_reportedEarlyState = handle->windowStates() & kSizeStates;
        return;
    }
    if (!m_stateUnconfirmed)
        return;
    const Qt::WindowStates reached = handle->windowStates() & kSizeStates;
    if (reached == m_requestedState) {
        confirmState("the window system reported it");
        return;
    }
    // Else a step on the way (macOS can go through maximised when leaving
    // full screen): keep waiting. Unless full screen has just ended, or
    // begun, against what was asked for since.
    const Qt::WindowStates before = static_cast<const QWindowStateChangeEvent *>(event)->oldState();
    if (m_animationLosesStates && ((before ^ reached) & Qt::WindowFullScreen)
        && ((reached ^ m_requestedState) & Qt::WindowFullScreen))
        askAgainForLostState();
}

void WindowSizer::askAgainForLostState()
{
    // macOS animates into and out of full screen. Until the animation ends,
    // Qt goes by the state the window had before it, and takes a request for
    // that state as met: macOS never hears of it (Qt 6.10.1,
    // QCocoaWindow::applyWindowState()). As the animation ends, Qt reports
    // the state reached and drops the request. So Fit pressed in full
    // screen, then full screen again at once, left a normal window, which
    // the Fit then resized; and Fit pressed as the window went into full
    // screen was dropped (the Mac's check of 0.7.0, 22 December 2026).
    // Asked for once more, after the report: the window takes it in first.
    QTimer::singleShot(0, this, [this, asked = m_requestedState] {
        const Qt::WindowStates state = m_window->windowState();
        if (!m_stateUnconfirmed || m_requestedState != asked || (state & kSizeStates) == asked
            || (state & Qt::WindowMinimized))
            return;   // another change since
        qInfo("Window: asked to %s full screen during the system's animation; asking again now that it has ended",
              asked & Qt::WindowFullScreen ? "go into" : "leave");
        m_window->setWindowState((state & ~kSizeStates) | asked);
    });
}

void WindowSizer::confirmState(const char *how)
{
    if (!m_stateUnconfirmed)
        return;
    m_stateUnconfirmed = false;
    m_stateTimeout.stop();
    m_saveTimer.start();
    // A check after a monitor change skips a window on its way to another
    // state: now that it is there, check again if it is normal.
    if (isNormal())
        m_screensTimer.start();
    updateCanUndoFit();
    if (!m_fitPending)
        return;
    qInfo("Fit: window state changed after %lld ms (%s)", static_cast<long long>(m_waitingSince.elapsed()), how);
    // Let the system apply the normal geometry first, then fit.
    QTimer::singleShot(0, this, [this] {
        if (m_fitPending && !m_stateUnconfirmed)
            applyFit(true);
    });
}

// ---------------------------------------------------------------------------
// The automatic Fit

void WindowSizer::setAutoFit(bool on)
{
    if (m_autoFit == on)
        return;
    m_autoFit = on;
    m_autoFitWaiting = false;
    fitAutomatically();
}

void WindowSizer::onVideoSizeSettled()
{
    m_videoShowing = false;
    if (!m_player->videoSize().isValid())
        return;   // audio only
    // The window is fitted to this video already (before its first picture,
    // fitAhead(), or the next episode). If it then has another size as the
    // answer below comes, that is the person's (resized or maximised), and
    // stays: it was undone (the Mac's check of 0.5.0, tst_window_size).
    const QSize video = m_player->videoSize();
    const QSize size = m_window->size();
    const bool settled = m_autoFit && isNormal() && !m_stateUnconfirmed;
    const bool fittedNow = settled && hasFittedSize();
    // Or the last Fit gave it this size for this video, and the screen's
    // free area has changed since (a Mac's Dock shown or hidden).
    const bool byLastFit = settled && !fittedNow && m_lastFit.valid && m_lastRequest.video == video
        && m_lastFit.geometry.size() == size;
    const bool fitted = fittedNow || byLastFit;
    // So too if fitAhead() fitted it to this file before mpv had said this
    // size, whatever its header said: a change since is the person's, made
    // while the picture was still to come (a film slow to start).
    const QSize ahead = m_aheadLoad == m_player->loadSerial() ? m_aheadSize : QSize();
    m_aheadSize = QSize();
    // An audio file's cover art is a picture, but no video to fit.
    const quint64 file = m_player->fileGeneration();
    m_player->readMpvProperty(QStringLiteral("current-tracks/video/albumart"), this,
                              [this, fitted, byLastFit, ahead, video, size, file](const QVariant &coverArt) {
                                  if (file != m_player->fileGeneration())
                                      return;   // the next file has started
                                  m_videoShowing = !coverArt.toBool();
                                  const QSize now = m_window->size();
                                  const bool changed = fitted && (!isNormal() || now != size);
                                  if (m_player->videoSize() == video
                                      && (changed || (ahead.isValid() && (!isNormal() || now != ahead)))
                                      && !(m_window->windowState() & kNoAutoFit)) {
                                      m_autoFitWaiting = false;
                                      // So a log shows when this fired, and on which grounds.
                                      const QString how = isNormal()
                                          ? QStringLiteral("resized to %1x%2").arg(now.width()).arg(now.height())
                                          : QStringLiteral("maximised");
                                      qInfo("Fit: the window, fitted to this %dx%d video %s, was %s since; keeping "
                                            "that, not fitted automatically",
                                            video.width(), video.height(),
                                            !changed       ? "before its first picture"
                                            : byLastFit    ? "by the last Fit, to a free area of the screen that has changed"
                                                           : "already",
                                            qPrintable(how));
                                      return;
                                  }
                                  if (!hasOpenedAgain())
                                      fitAutomatically();
                              });
}

bool WindowSizer::hasFittedSize() const
{
    if (!isNormal() || m_stateUnconfirmed)
        return false;
    const sizing::FitResult fit = sizing::fitWindowToVideo(
        fitRequest(m_player->videoSize(), m_player->videoSourceHeight()), sizing::currentScreens());
    return fit.valid && fit.geometry.size() == m_window->size();
}

void WindowSizer::fitAutomatically()
{
    if (!m_autoFit || !m_videoShowing || !m_player->isVideoSizeSettled() || !m_player->videoSize().isValid())
        return;
    if (m_window->windowState() & kNoAutoFit) {
        m_autoFitWaiting = true;   // onWindowStateChanged()
        return;
    }
    m_autoFitWaiting = false;
    if (isNormal() && !m_stateUnconfirmed) {
        // Already the right size (the next episode): leave it where it is.
        if (hasFittedSize())
            return;
        if (isPlacedAfterTrimmedFit()) {
            qInfo("Fit: the window keeps the place the person gave it after the last Fit trimmed bars; "
                  "not fitted automatically");
            return;
        }
    }
    // Never a look for bars in the picture: only the Fit button trims them.
    fitVideo(false);
}

bool WindowSizer::isPlacedAfterTrimmedFit() const
{
    // The last Fit trimmed the bars of a picture stored in frames of the
    // size this file's are (the next episode), the window still has the
    // size it gave, and the person has moved it since: the picture shows
    // untrimmed, and fitting it would move the window back.
    if (!m_trimmedFitFrames.isValid() || m_player->videoFrameSize() != m_trimmedFitFrames
        || m_window->size() != m_trimmedFitGeometry.size())
        return false;
    const QPoint moved = m_window->geometry().topLeft() - m_trimmedFitGeometry.topLeft();
    return std::abs(moved.x()) > 2 || std::abs(moved.y()) > 2;
}

// ---------------------------------------------------------------------------
// Rules 2 and 4: the Fit button

void WindowSizer::fit()
{
    // The window to go back to: as the person has it now, unless it still
    // has the size a Fit gave it (the next video, fitted too), whose own
    // way back is the person's window from before. A press while the last
    // one is still on its way (leaving maximised or full screen, or the
    // look for bars) keeps the window noted then: the window has already
    // left that state, and its size may be one on the way.
    if (m_buttonFitOnItsWay) {
        // as noted at the first press
    } else if (canUndoFit()) {
        m_beforeButtonFit = m_undoFit;
    } else {
        m_beforeButtonFit.normal = m_window->normalGeometry();
        m_beforeButtonFit.maximized =
            m_window->isFullScreen() ? m_maximizedBeforeFullScreen : m_window->isMaximized();
        sizing::WindowPlacement here;
        here.geometry = m_beforeButtonFit.normal;
        m_beforeButtonFit.native = withNativePixels(here).nativeGeometry;
    }
    m_buttonFitOnItsWay = true;
    fitVideo(true);
    // Applied at once (applyFit() took it), or nothing to fit (no picture):
    // nothing on its way.
    if (!m_fitPending && !m_fitAfterTrim && !m_fitWhenSettled)
        m_buttonFitOnItsWay = false;
    updateCanUndoFit();
}

bool WindowSizer::canUndoFit() const
{
    if (!m_undoFit.valid() || !m_lastFit.valid || !isNormal() || m_stateUnconfirmed || m_fitPending
        || m_fitAfterTrim || m_fitWhenSettled)
        return false;
    const QRect now = m_window->geometry();
    const QRect &fitted = m_lastFit.geometry;
    return std::abs(now.x() - fitted.x()) <= 2 && std::abs(now.y() - fitted.y()) <= 2
        && std::abs(now.width() - fitted.width()) <= 2 && std::abs(now.height() - fitted.height()) <= 2;
}

void WindowSizer::updateCanUndoFit()
{
    // Read from the window as it is: right after a Fit the window system
    // may still be on its way to the fitted size, so a window that isn't
    // there yet (or no longer: the person's resize or move) only can't
    // undo for now.
    const bool can = canUndoFit();
    if (can == m_couldUndoFit)
        return;
    m_couldUndoFit = can;
    emit canUndoFitChanged(can);
}

void WindowSizer::undoFit()
{
    if (!canUndoFit())
        return;
    const BeforeFit before = std::exchange(m_undoFit, {});
    // The check a second after the Fit (kSettleCheckMs) would take the
    // person's own size for one the window system made instead of the Fit's.
    ++m_fitsUndone;
    // The check after a Fit from maximised or full screen would take the
    // size from before for the system's and fit again: it is the person's.
    m_verifyTimer.stop();
    m_fitRetried = true;
    // The bars it trimmed off the picture are back, and whatever was
    // trimmed with them.
    m_trim->takeOff();
    // That window may no longer be on a screen (its monitor unplugged, or
    // made smaller, since the Fit): placed as at start-up then (restore()).
    // One the person left hanging partly off a screen's edge stays as it was.
    QRect back = before.normal;
    const sizing::Screens screens = sizing::currentScreens();
    const QMargins margins = marginsForFit();
    const QRect clientAndTitle = back.marginsAdded(QMargins(0, margins.top(), 0, 0));
    const bool lost = sizing::isWindowLost(sizing::visiblePart(back, margins, hiddenFrame()), margins.top(), screens);
    bool shrunk = false;
    if (lost || sizing::isWindowTooLarge(clientAndTitle, screens)) {
        sizing::WindowPlacement there;
        there.geometry = back;
        there.frameMargins = margins;
        const sizing::RestoredPlacement placed = sizing::restorePlacement(there, screens, kDefaultSize, ownMinimum());
        if (placed.geometry.isValid() && placed.geometry != back) {
            // Too large, or lost and shrunk onto a screen smaller than it;
            // a lost window that only moves keeps its new place, as in
            // keepOnScreen().
            shrunk = !lost || placed.geometry.width() < back.width() || placed.geometry.height() < back.height();
            back = placed.geometry;
        }
    }
    qInfo("Fit: undone, back to %d,%d %dx%d%s%s", back.x(), back.y(), back.width(), back.height(),
          before.maximized ? ", maximised" : "", back != before.normal ? " (placed on a screen)" : "");
    alignSizeSteps(back.size());
    m_window->setGeometry(back);
    if (before.maximized) {
        m_window->showMaximized();
    } else if (before.native.isValid() && isNormal()) {
        // At a fractional scaling, the person's own pixels, not Qt's
        // rounding of the logical geometry (as showRestored()). Only while
        // they are still that geometry's, on the screen the window is on
        // now: after a change of scaling or a move of the screens since the
        // Fit, they are another size or place, and Qt's stands
        // (sizing::nativeForUndo(), whose checks tst_sizing tests).
        const QScreen *screen = m_window->screen();
        const QRect exact = screen ? sizing::nativeForUndo(before.native, before.normal, back,
                                                           sizing::screenFromQt(*screen))
                                   : QRect();
        QRect now;
        if (exact.isValid() && sizing::native::windowClientPixels(m_window->winId(), &now) && now != exact)
            sizing::native::setWindowClientPixels(m_window->winId(), exact);
    }
    // Rule 3: that is the remembered placement again (the move and resize
    // save it too, once the window keeps still).
    m_keepSaved = false;
    if (shrunk) {
        // Shrunk onto a screen that got smaller since, or onto another one
        // smaller than it, its own monitor unplugged: as when that happens
        // under the window (keepOnScreen()), the size the person chose is
        // the one remembered, until they change the window. With the larger
        // screen back, the next start opens at it again.
        sizing::WindowPlacement own;
        own.geometry = before.normal;
        own.frameMargins = m_margins;
        own.maximized = before.maximized;
        if (const QScreen *screen = QGuiApplication::screenAt(back.center())) {
            own.screenName = screen->name();
            own.scale = screen->devicePixelRatio();
            own.screenOrigin = screen->geometry().topLeft();
            own.hasScreenOrigin = true;
        }
        QSettings settings;
        sizing::savePlacement(settings, own);
        m_keepSaved = true;
        m_restoredGeometry = back;
        m_restoredMaximized = before.maximized;
    }
    m_saveTimer.start();
    updateCanUndoFit();
}

void WindowSizer::fitVideo(bool lookForBars)
{
    m_autoFitWaiting = false;
    // The automatic Fit sizes the window for each video: no way back from
    // a Fit by the button after it.
    if (!lookForBars) {
        m_buttonFitOnItsWay = false;
        m_undoFit = {};
    }
    const QSize video = m_player->videoSize();
    if (!video.isValid())
        return;   // audio only, or nothing loaded: nothing to fit
    if (!m_player->isVideoSizeSettled()) {
        // The next file is starting and the size known is still the last
        // file's (mpv reports a picture's size once it is shown, which takes
        // a moment, longer for large files): fit the new one once it is known.
        m_fitWhenSettled = true;
        m_fitWhenSettledLooks = lookForBars;
        m_fitWhenSettledLoad = m_player->loadSerial();
        qInfo("Fit: waiting for the new file's picture size (%dx%d is the last file's)", video.width(),
              video.height());
        return;
    }
    m_fitWhenSettled = false;
    // Black bars in the picture: looked for once per file, for the Fit
    // button only, while the window leaves full screen or maximised;
    // applyFit() waits for that.
    if (lookForBars)
        m_trim->prepare();
    m_fitVideo = m_player->videoSize();
    m_fitSourceHeight = m_player->videoSourceHeight();
    m_fitRetried = false;
    m_frameToCome = false;
    m_frameCameUnfitted = false;
    m_verifyTimer.stop();
    m_frameTimer.stop();
    m_frameWaitEnding = false;
    if (!isNormal() || m_stateUnconfirmed) {
        // The sizes the window system may still put back once the window is
        // normal again: the normal size it had before, and the full-screen
        // or maximised size it has now.
        m_sizeBeforeFit = m_window->size();
        m_normalSizeBeforeFit = m_window->normalGeometry().size();
    } else {
        m_sizeBeforeFit = m_normalSizeBeforeFit = QSize();
    }
    if (!isNormal()) {
        // Back to a normal window first; the state change is unconfirmed
        // until the window system has got there (the event filter).
        m_fitPending = true;
        m_waitingSince.start();
        m_window->showNormal();
        if (!m_stateUnconfirmed) {
            QTimer::singleShot(0, this, [this] {
                if (m_fitPending && !m_stateUnconfirmed)
                    applyFit(true);
            });
        }
        return;
    }
    if (m_stateUnconfirmed) {
        // Still on its way to normal (e.g. Esc, then F during macOS's
        // animation): fit once it is there.
        if (!m_fitPending)
            m_waitingSince.start();
        m_fitPending = true;
        return;
    }
    applyFit(false);
}

void WindowSizer::cancelFit(const char *why)
{
    if (m_fitPending || m_verifyTimer.isActive() || m_fitAfterTrim)
        qInfo("Fit: dropped, %s", why);
    // Only the check after a Fit already made (m_verifyTimer): the window
    // has its Fit.
    const bool notMade = m_fitPending || m_fitAfterTrim;
    m_fitPending = false;
    m_fitAfterTrim = false;
    m_frameToCome = false;
    m_verifyTimer.stop();
    m_frameTimer.stop();
    m_frameWaitEnding = false;
    m_buttonFitOnItsWay = false;
    if (notMade)
        emit fitDropped(QString::fromUtf8(why));
    updateCanUndoFit();
}

bool WindowSizer::isSizeFromBeforeFit() const
{
    // A window manager restores the size exactly; a pixel or two of slack
    // for one that rounds it (Linux at 150 %: steps of 2 physical pixels).
    // Nobody drags a window to within 2 pixels of one of these by chance.
    const auto closeTo = [this](const QSize &size) {
        return size.isValid() && std::abs(m_window->width() - size.width()) <= 2
            && std::abs(m_window->height() - size.height()) <= 2;
    };
    if (closeTo(m_normalSizeBeforeFit) || closeTo(m_sizeBeforeFit))
        return true;
    // Still the size of a maximised window (some systems drop the maximised
    // state before they shrink the window).
    if (const QScreen *screen = m_window->screen()) {
        const QSize frame = m_window->frameGeometry().size();
        const QSize available = screen->availableGeometry().size();
        return std::abs(frame.width() - available.width()) <= 2 && std::abs(frame.height() - available.height()) <= 2;
    }
    return false;
}

QMargins WindowSizer::hiddenFrame() const
{
#ifdef Q_OS_WIN
    // Windows 10 and 11 draw a 1 px line of the side and bottom borders; the
    // rest of the frame Qt reports there is invisible resize area. The
    // desktop window manager knows where the visible window ends (its
    // extended frame bounds): everything between that and the client area
    // shows, the rest of Qt's frame doesn't. Without an answer, the last one
    // stands; with none ever, all of Qt's frame counts as shown. (Wine gives
    // none, and reports no side borders: the frame its Linux window manager
    // draws is unknown to the app there.)
    if (!m_window->isVisible() || !isNormal())
        return m_hidden;
    const HWND hwnd = reinterpret_cast<HWND>(m_window->winId());
    RECT bounds{};
    RECT client{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof bounds))
        || !GetClientRect(hwnd, &client))
        return m_hidden;
    POINT topLeft{client.left, client.top};
    POINT bottomRight{client.right, client.bottom};
    if (!ClientToScreen(hwnd, &topLeft) || !ClientToScreen(hwnd, &bottomRight))
        return m_hidden;
    const qreal dpr = m_window->devicePixelRatioF() > 0 ? m_window->devicePixelRatioF() : 1.0;
    // Physical pixels of frame that show on each side, in logical pixels,
    // rounded up: a part pixel that shows counts.
    const auto logical = [dpr](long physical) { return int(std::ceil(std::max(0L, physical) / dpr)); };
    const QMargins shown(logical(topLeft.x - bounds.left), logical(topLeft.y - bounds.top),
                         logical(bounds.right - bottomRight.x), logical(bounds.bottom - bottomRight.y));
    const QMargins frame = measuredMargins();
    const QMargins hidden(std::max(0, frame.left() - shown.left()), std::max(0, frame.top() - shown.top()),
                          std::max(0, frame.right() - shown.right()), std::max(0, frame.bottom() - shown.bottom()));
    // Like the frame itself, a reading of none just after a state change is
    // a passing moment: keep the one measured before.
    if (frame.isNull())
        return m_hidden;
    m_hidden = hidden;
    // Fit keeps these physical pixels on the screen, not the whole logical
    // ones they are rounded up to: Windows' 1 px line is 1 physical pixel at
    // 250 %, not 2.5 (sizing::physicalOverhang()).
    m_shownPixels = QMargins(std::max(0L, topLeft.x - bounds.left), std::max(0L, topLeft.y - bounds.top),
                             std::max(0L, bounds.right - bottomRight.x), std::max(0L, bounds.bottom - bottomRight.y));
    m_shownPixelsRatio = dpr;
    return hidden;
#else
    // Linux window managers draw all of the frame they report, and macOS
    // has only its title bar: all of it shows.
    return QMargins();
#endif
}

QRect WindowSizer::visibleWindow() const
{
    return sizing::visiblePart(m_window->geometry(), measuredMargins(), hiddenFrame());
}

QMargins WindowSizer::marginsForFit() const
{
    if (isNormal() && m_window->isVisible()) {
        // Just after leaving full screen or maximised, or before a window
        // manager has added its frame, the frame can read as none, or as
        // that state's, for a moment: use the one measured before.
        const QMargins live = measuredMargins();
        if (isNormalFrame(live))
            return live;
    }
    return m_margins;
}

QMargins WindowSizer::chrome() const
{
    // Whatever inside the window is not video area: a menu bar or a docked
    // control bar would count. With the controls floating over the video
    // (docs/design.md), there is none.
    const QPoint topLeft = m_videoArea->mapTo(m_window, QPoint(0, 0));
    const QSize client = m_window->size();
    return QMargins(std::max(0, topLeft.x()), std::max(0, topLeft.y()),
                    std::max(0, client.width() - topLeft.x() - m_videoArea->width()),
                    std::max(0, client.height() - topLeft.y() - m_videoArea->height()));
}

QMargins WindowSizer::fitChrome() const
{
    // Without the side panel, which Fit places itself (FitRequest::
    // sidePanel) at the width it has in the fitted window, not the one it
    // has now: in a narrow window it is half the window, and a Fit that
    // counted that would leave the picture wider than fitted once the
    // panel grows back, with bars above and below. It stands in for all
    // there is on the video area's right.
    QMargins margins = chrome();
    if (m_sidePanel > 0)
        margins.setRight(0);
    return margins;
}

QSize WindowSizer::ownMinimum() const
{
    // The window's own minimum, not the one moved onto the window manager's
    // steps for the size it has now (alignSizeSteps()): Fit, the restore at
    // start-up and a move back onto the screens keep to this one, and the
    // steps are then moved to the size they pick. Kept to the moved one, a
    // window fitted at its minimum height (150, an odd number of physical
    // pixels at 150 % and 175 %) came back a pixel or two taller.
    return m_minimumWanted.isEmpty() ? m_window->minimumSize() : m_minimumWanted;
}

QSize WindowSizer::minimumClientSize(const QMargins &frameMargins) const
{
    // With a side panel, the picture beside it at least the smallest video
    // area, and as wide as the panel: at its full width the panel is half
    // the window at most, and a narrower one is as wide as the picture.
    const int panel = m_sidePanel > 0 ? kMinimumVideoArea.width() : 0;
    QSize min = ownMinimum().expandedTo(kMinimumVideoArea.grownBy(fitChrome() + QMargins(0, 0, panel, 0)));
#ifdef Q_OS_WIN
    // Windows makes no window smaller than its minimum tracking size (about
    // the width of the title bar's buttons); asked for less, it would widen
    // the window and the picture would get bars after all.
    const HWND hwnd = reinterpret_cast<HWND>(m_window->winId());
    const UINT dpi = GetDpiForWindow(hwnd);
    const qreal dpr = m_window->devicePixelRatioF();
    if (dpi > 0 && dpr > 0) {
        const int frameW = int(std::ceil(GetSystemMetricsForDpi(SM_CXMINTRACK, dpi) / dpr));
        const int frameH = int(std::ceil(GetSystemMetricsForDpi(SM_CYMINTRACK, dpi) / dpr));
        min = min.expandedTo(QSize(frameW - frameMargins.left() - frameMargins.right(),
                                   frameH - frameMargins.top() - frameMargins.bottom()));
    }
#else
    Q_UNUSED(frameMargins);
#endif
    return min;
}

void WindowSizer::onTrimReady()
{
    // The picture shows as it will be fitted: trimmed of its bars, or as
    // stored. Its size may have changed with the trim.
    m_fitVideo = m_player->videoSize();
    m_fitSourceHeight = m_player->videoSourceHeight();
    if (!m_fitAfterTrim)
        return;   // a Fit still waiting for the window state fits this
    // The person maximised the window (or made it full screen, or
    // minimised it) while the look ran: that state is theirs, as it is for
    // the automatic Fit (onVideoSizeSettled()). The Fit is dropped, and
    // says so.
    if (m_window->windowState() & kNotNormal) {
        cancelFit(m_window->isFullScreen()  ? "the window was made full screen while looking for bars in the picture"
                  : m_window->isMinimized() ? "the window was minimised while looking for bars in the picture"
                                            : "the window was maximised while looking for bars in the picture");
        return;
    }
    if (m_geometryAtLook.isValid() && !m_stateUnconfirmed && m_window->geometry() != m_geometryAtLook) {
        // The person resized or moved the window while the look ran (up to
        // a few seconds on a slow drive): their size and place win, as they
        // do after any Fit (m_verifyTimer). A size the window system puts
        // back after leaving full screen or maximised, or a move it makes
        // then, is not theirs.
        const bool resized = m_window->size() != m_geometryAtLook.size();
        if (resized ? !isSizeFromBeforeFit() : !m_fitAfterTrimState) {
            cancelFit(resized ? "the window was resized while looking for bars in the picture"
                              : "the window was moved while looking for bars in the picture");
            return;
        }
    }
    m_fitAfterTrim = false;
    applyFit(m_fitAfterTrimState);
}

sizing::FitRequest WindowSizer::fitRequest(const QSize &video, int sourceHeight) const
{
    sizing::FitRequest request;
    request.video = video;
    request.sourceHeight = sourceHeight;
    request.frameGeometry = m_window->frameGeometry();
    request.frameMargins = marginsForFit();
    request.hiddenFrame = hiddenFrame();
    // Measured with the hidden part (Windows), at the window's scaling: Fit
    // uses them only on a screen of that scaling.
    request.shownFramePixels = m_shownPixels;
    request.shownFramePixelRatio = m_shownPixelsRatio;
    request.chrome = fitChrome();
    request.sidePanel = m_sidePanel;
    request.minimumSize = minimumClientSize(request.frameMargins);
    // On X11 the window manager's steps are moved to the size picked
    // (alignSizeSteps()), so any size is made exactly, as on Windows and
    // macOS: Fit needn't keep to the default steps, which at 175 % left some
    // shapes no bar-free size near the screen's edge.
    request.logicalPixelSteps = false;
    return request;
}

bool WindowSizer::applyFit(bool afterStateChange)
{
    if (!isNormal()) {
        // Here only from a Fit that waited for the window to leave full
        // screen or maximised (up to 2 s on a Mac), or for a normal window's
        // frame: the other callers look first. The person made the window
        // full screen, maximised or minimised again meanwhile: that state is
        // theirs, as during the look for bars (onTrimReady()). The Fit is
        // dropped, and says so.
        cancelFit(m_window->isFullScreen()
                      ? "the window was made full screen while waiting for it to be a normal window"
                      : m_window->isMinimized() ? "the window was minimised while waiting for it to be a normal window"
                                                : "the window was maximised while waiting for it to be a normal window");
        return false;
    }
    m_fitPending = false;
    if (m_trim->isPreparing()) {
        // Still looking for bars in the picture: fit once that is done,
        // unless the person resizes or moves the window meanwhile.
        m_fitAfterTrim = true;
        m_fitAfterTrimState = afterStateChange;
        m_geometryAtLook = !m_stateUnconfirmed ? m_window->geometry() : QRect();
        return true;
    }
    if (m_player->videoSize() != m_fitVideo || !m_fitVideo.isValid())
        return false;
    if (afterStateChange && !m_frameWaitOver && m_window->isVisible() && isFrameOfStateLeft(measuredMargins())) {
        // Normal again, but the window still has the frame of the state it
        // left: openbox reports the state first and gives the side and
        // bottom borders back with the window's normal geometry, which may
        // come later (0.12 s on a busy computer). Fitted with the maximised
        // frame, the window with its real borders would reach past the
        // screen's edges, and the check after a monitor change would shrink
        // it, with a bar. Wait for a normal window's frame
        // (onFrameMaybeBack()), at most kFrameWaitMs: then the frame the
        // window had when it was last normal (marginsForFit()).
        m_fitPending = true;
        if (!m_frameTimer.isActive()) {
            m_frameTimer.start();
            qInfo("Fit: waiting for the window manager to give the window a normal window's frame (it has %d,%d,%d,%d,"
                  " the frame of the state it left)",
                  m_frameOfStateLeft.left(), m_frameOfStateLeft.top(), m_frameOfStateLeft.right(),
                  m_frameOfStateLeft.bottom());
            emit waitingForFrame();
        }
        return true;
    }

    const sizing::FitRequest request = fitRequest(m_fitVideo, m_fitSourceHeight);
    const sizing::FitResult fit = sizing::fitWindowToVideo(request, sizing::currentScreens());
    m_lastFit = fit;
    m_lastRequest = request;
    // Made while the window still has the frame of the state it left (the
    // wait for a normal window's frame ran out): the frame may come later.
    const QMargins frameNow = measuredMargins();
    m_frameToCome = fit.valid && afterStateChange && m_window->isVisible() && isFrameOfStateLeft(frameNow);
    m_frameToComeFrom = frameNow;
    if (m_frameToCome) {
        m_frameToComeSince.start();
        m_frameToComeTimer.start();
    }
    if (!fit.valid) {
        qInfo("Fit: nothing to do for a %dx%d video on this screen", m_fitVideo.width(), m_fitVideo.height());
        m_buttonFitOnItsWay = false;
        return false;
    }

    const QMargins shown = sizing::visibleFrame(request.frameMargins, request.hiddenFrame);
    qInfo("Fit: %dx%d video -> window %d,%d %dx%d on %s (picture %dx%d physical pixels, %s; frame shown "
          "%d,%d,%d,%d)",
          m_fitVideo.width(), m_fitVideo.height(), fit.geometry.x(), fit.geometry.y(), fit.geometry.width(),
          fit.geometry.height(), qPrintable(fit.screenName), fit.framebuffer.width(), fit.framebuffer.height(),
          fit.exact ? "no bars" : "with a thin bar or, for a very thin video, bars at the sides", shown.left(),
          shown.top(), shown.right(), shown.bottom());
    m_checkFramebuffer = true;
    alignSizeSteps(fit.geometry.size());
    m_window->setGeometry(fit.geometry);
    // A Fit to a picture less its bars: the next file of the same frames
    // shows untrimmed, and the automatic Fit leaves this window where the
    // person moves it (isPlacedAfterTrimmedFit()).
    const bool trimmed = !m_trim->trim().isNull();
    m_trimmedFitFrames = trimmed ? m_player->videoFrameSize() : QSize();
    m_trimmedFitGeometry = trimmed ? fit.geometry : QRect();
    // The window system may make another size than asked (a window manager
    // with its own resize steps, a screen edge): then the picture may get a
    // bar after all. Say so, for bug reports and tests. Only while the
    // window has the layout this Fit sized: the playlist opened or closed
    // since gives the picture another part of the window by the person's
    // hand, not the window system's (closed within the second, it was said
    // to be the window system's doing). Nor once the person has undone the
    // Fit in that second (undoFit()): the window then has their own size
    // again, not one the window system made instead of the Fit's.
    QTimer::singleShot(kSettleCheckMs, this,
                       [this, asked = fit.videoArea, panel = m_sidePanel, undos = m_fitsUndone] {
        if (m_lastFit.valid && m_lastFit.videoArea == asked && m_sidePanel == panel && m_fitsUndone == undos
            && m_videoArea->size() != asked && isNormal())
            qWarning("Fit: the window system made the video area %dx%d, not the %dx%d asked for",
                     m_videoArea->width(), m_videoArea->height(), asked.width(), asked.height());
        emit settleChecked();
    });
    // Rule 4: the fitted size is the one remembered. (The move and resize
    // that follow save the window's actual geometry again.)
    m_keepSaved = false;
    QSettings settings;
    sizing::savePlacement(settings, withNativePixels(sizing::placementAfterFit(fit)));
    if (afterStateChange)
        m_verifyTimer.start();
    emit fitted();
    if (m_buttonFitOnItsWay) {
        m_buttonFitOnItsWay = false;
        m_undoFit = m_beforeButtonFit;
        emit fittedByButton();
    }
    updateCanUndoFit();
    return true;
}

void WindowSizer::checkFramebuffer()
{
    // FitResult::framebuffer is the physical size the fit was computed for;
    // if a platform rounds the widget's size differently, say so (docs/sizing.md).
    if (!m_lastFit.valid || m_videoArea->size() != m_lastFit.videoArea)
        return;   // not there yet
    m_checkFramebuffer = false;
    const QSize actual = sizing::framebufferSize(m_videoArea->size(), m_videoArea->devicePixelRatioF());
    if (actual != m_lastFit.framebuffer)
        qWarning("Fit: the video area is %dx%d physical pixels, %dx%d expected",
                 actual.width(), actual.height(), m_lastFit.framebuffer.width(), m_lastFit.framebuffer.height());
}

// ---------------------------------------------------------------------------
// Events

bool WindowSizer::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_window) {
        switch (event->type()) {
        case QEvent::Move:
        case QEvent::Resize:
            if (m_window->isVisible())
                m_saveTimer.start();
            // From the window system, not the program's own setGeometry().
            if (event->spontaneous())
                m_placedSinceStateLeft = true;
            onFrameMaybeBack();
            updateCanUndoFit();
            break;
        case QEvent::Show:
            // From now on there is a QWindow: hear what the window system
            // reports about its state. (Installing twice is harmless; Qt
            // keeps one.)
            if (QWindow *handle = m_window->windowHandle())
                handle->installEventFilter(this);
            m_saveTimer.start();   // measures the real frame once it is there
            break;
        case QEvent::WindowStateChange:
            onWindowStateChanged(event);
            updateCanUndoFit();
            break;
        case QEvent::ScreenChangeInternal:
            alignSizeSteps(m_window->size());   // another scaling, other steps
            break;
        case QEvent::Close:
            save();
            break;
        default:
            break;
        }
    } else if (watched == m_videoArea) {
        if (event->type() == QEvent::Resize && m_checkFramebuffer)
            checkFramebuffer();
    } else if (event->type() == QEvent::WindowStateChange && watched == m_window->windowHandle()) {
        onSystemStateReported(event);
    }
    return QObject::eventFilter(watched, event);
}
