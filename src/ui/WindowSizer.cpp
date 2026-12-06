#include "WindowSizer.h"

#include "player/MpvPlayer.h"

#include <QEvent>
#include <QScreen>
#include <QSettings>
#include <QWidget>
#include <QWindow>
#include <QWindowStateChangeEvent>

#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

constexpr Qt::WindowStates kNotNormal = Qt::WindowMaximized | Qt::WindowFullScreen | Qt::WindowMinimized;

/// After a Fit, how long before checking that the platform kept the size.
constexpr int kVerifyDelayMs = 400;

} // namespace

WindowSizer::WindowSizer(QWidget *window, QWidget *videoArea, MpvPlayer *player)
    : QObject(window)
    , m_window(window)
    , m_videoArea(videoArea)
    , m_player(player)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &WindowSizer::save);

    m_stateTimeout.setSingleShot(true);
    m_stateTimeout.setInterval(kStateChangeTimeoutMs);
    connect(&m_stateTimeout, &QTimer::timeout, this, [this] {
        // The system never said the window is normal again (some Linux
        // window managers, or none): fit if it is normal by now.
        if (m_fitPending) {
            qInfo("Fit: no word from the window system after %d ms; fitting now", kStateChangeTimeoutMs);
            applyFit();
        }
    });

    m_verifyTimer.setSingleShot(true);
    m_verifyTimer.setInterval(kVerifyDelayMs);
    connect(&m_verifyTimer, &QTimer::timeout, this, [this] {
        // A platform animation (macOS un-zooming, a window manager restoring
        // its own size) may have finished after the Fit and undone it: fit
        // once more. Only once, so the user's own moves always win.
        if (!m_fitRetried && m_lastFit.valid && isNormal() && m_window->geometry() != m_lastFit.geometry) {
            m_fitRetried = true;
            qInfo("Fit: the system changed the window to %dx%d afterwards; fitting again",
                  m_window->width(), m_window->height());
            applyFit();
        }
    });

    m_window->installEventFilter(this);
    m_videoArea->installEventFilter(this);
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
    const sizing::RestoredPlacement placed = sizing::restorePlacement(
        saved, sizing::currentScreens(), kDefaultSize, m_window->minimumSize());
    if (placed.geometry.isValid())
        m_window->setGeometry(placed.geometry);
    else
        m_window->resize(kDefaultSize);
    m_restoredMaximized = placed.maximized;
    if (placed.adjusted && saved.isValid())
        qInfo("Window: the remembered place did not fit the screens as they are now; moved to %d,%d %dx%d",
              placed.geometry.x(), placed.geometry.y(), placed.geometry.width(), placed.geometry.height());
}

void WindowSizer::showRestored()
{
    if (m_restoredMaximized)
        m_window->showMaximized();
    else
        m_window->show();
}

QMargins WindowSizer::measuredMargins() const
{
    const QRect g = m_window->geometry();
    const QRect f = m_window->frameGeometry();
    return QMargins(g.left() - f.left(), g.top() - f.top(), f.right() - g.right(), f.bottom() - g.bottom());
}

void WindowSizer::save()
{
    m_saveTimer.stop();
    // A minimised window has no useful geometry (Windows moves it far off
    // screen): keep what was saved before.
    if (!m_window->isVisible() || m_window->isMinimized())
        return;

    sizing::WindowPlacement p;
    // Maximised or full screen: the size it comes back to.
    p.geometry = m_window->normalGeometry();
    if (isNormal()) {
        // Only a normal window has its real frame (none in full screen).
        m_margins = measuredMargins();
        m_marginsMeasured = true;
    }
    p.frameMargins = m_margins;
    // Full screen is not restored: the window comes back as it was before.
    p.maximized = m_window->isFullScreen() ? m_maximizedBeforeFullScreen : m_window->isMaximized();
    if (const QScreen *screen = m_window->screen())
        p.screenName = screen->name();
    if (!p.isValid())
        return;
    QSettings settings;
    sizing::savePlacement(settings, p);
}

void WindowSizer::flush()
{
    if (m_saveTimer.isActive())
        save();
}

// ---------------------------------------------------------------------------
// Rules 2 and 4: the Fit button

void WindowSizer::fit()
{
    if (!m_player->videoSize().isValid())
        return;   // audio only, or nothing loaded: nothing to fit
    m_fitRetried = false;
    if (isNormal()) {
        applyFit();
        return;
    }
    // Back to a normal window first. Listen to the window system: on macOS
    // leaving full screen is an animation, and the window only takes a new
    // size once it has finished.
    if (QWindow *handle = m_window->windowHandle())
        handle->installEventFilter(this);
    m_fitPending = true;
    m_waitingSince.start();
    m_stateTimeout.start();
    m_window->showNormal();
}

void WindowSizer::onSystemStateReported()
{
    if (!m_fitPending || !isNormal())
        return;
    if (const QWindow *handle = m_window->windowHandle(); handle && (handle->windowStates() & kNotNormal))
        return;   // the system has not finished yet
    // Let the system apply the normal geometry first, then fit.
    QTimer::singleShot(0, this, [this] {
        if (!m_fitPending)
            return;
        qInfo("Fit: the window is normal again after %lld ms", static_cast<long long>(m_waitingSince.elapsed()));
        applyFit();
    });
}

QMargins WindowSizer::marginsForFit() const
{
    if (isNormal() && m_window->isVisible()) {
        const QMargins live = measuredMargins();
        // Just after leaving full screen, or before a window manager has
        // added its frame, the frame can read as none for a moment: use the
        // one measured before.
        if (!live.isNull() || !m_marginsMeasured || m_margins.isNull())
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

QSize WindowSizer::minimumClientSize(const QMargins &frameMargins) const
{
    QSize min = m_window->minimumSize().expandedTo(kMinimumVideoArea.grownBy(chrome()));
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

void WindowSizer::applyFit()
{
    m_fitPending = false;
    m_stateTimeout.stop();
    const QSize video = m_player->videoSize();
    if (!video.isValid() || !isNormal())
        return;

    sizing::FitRequest request;
    request.video = video;
    request.sourceHeight = m_player->videoSourceHeight();
    request.frameGeometry = m_window->frameGeometry();
    request.frameMargins = marginsForFit();
    request.chrome = chrome();
    request.minimumSize = minimumClientSize(request.frameMargins);
    const sizing::FitResult fit = sizing::fitWindowToVideo(request, sizing::currentScreens());
    m_lastFit = fit;
    if (!fit.valid) {
        qInfo("Fit: nothing to do for a %dx%d video on this screen", video.width(), video.height());
        return;
    }

    qInfo("Fit: %dx%d video -> window %d,%d %dx%d on %s (picture %dx%d physical pixels, %s)",
          video.width(), video.height(), fit.geometry.x(), fit.geometry.y(), fit.geometry.width(),
          fit.geometry.height(), qPrintable(fit.screenName), fit.framebuffer.width(), fit.framebuffer.height(),
          fit.exact ? "no bars" : "with a thin bar or, for a very thin video, bars at the sides");
    m_checkFramebuffer = true;
    m_window->setGeometry(fit.geometry);
    // Rule 4: the fitted size is the one remembered. (The move and resize
    // that follow save the window's actual geometry again.)
    QSettings settings;
    sizing::savePlacement(settings, sizing::placementAfterFit(fit));
    m_verifyTimer.start();
    emit fitted(fit);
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

void WindowSizer::onWindowStateChanged(Qt::WindowStates oldState)
{
    const Qt::WindowStates state = m_window->windowState();
    if ((state & Qt::WindowFullScreen) && !(oldState & Qt::WindowFullScreen))
        m_maximizedBeforeFullScreen = oldState & Qt::WindowMaximized;
    m_saveTimer.start();
}

bool WindowSizer::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_window) {
        switch (event->type()) {
        case QEvent::Move:
        case QEvent::Resize:
            if (m_window->isVisible())
                m_saveTimer.start();
            break;
        case QEvent::Show:
            m_saveTimer.start();   // measures the real frame once it is there
            break;
        case QEvent::WindowStateChange:
            onWindowStateChanged(static_cast<QWindowStateChangeEvent *>(event)->oldState());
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
        // The window system reports a state it has finished changing to.
        onSystemStateReported();
    }
    return QObject::eventFilter(watched, event);
}
