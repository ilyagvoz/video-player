#pragma once

#include "sizing/WindowMemory.h"

#include <QElapsedTimer>
#include <QMargins>
#include <QObject>
#include <QSize>
#include <QTimer>

class MpvPlayer;
class QWidget;

/// Applies the window-size rules (docs/sizing.md) to the real window, so
/// MainWindow only calls restore(), showRestored() and fit():
///
///  1. Automatic Fit (on by default, setAutoFit()): each video is fitted as
///     it starts, as if the Fit button were pressed. Between videos, and
///     with it off, nothing here resizes the window on its own; mpv scales
///     the picture to the video widget.
///  2. fit() (the Fit button) makes the window the largest one whose video
///     area has the video's exact shape on its screen, so there is no bar.
///  3. Every size and position the user gives the window is remembered, and
///     restore() puts it back at the next start (clamped onto the screens).
///  4. After fit() the fitted size is the remembered one.
///
/// It watches the window's own events (move, resize, state changes, close)
/// to remember the placement, so MainWindow needs no code for that.
///
/// Window states: when the program asks for full screen, maximised or
/// normal, Qt records the new state at once, but the window system may take
/// a while to get there (macOS animates full screen). Until the system
/// reports the state, or kStateChangeTimeoutMs passes, the change counts as
/// unconfirmed: the window's geometry is not saved, and a Fit waits.
class WindowSizer : public QObject
{
    Q_OBJECT
public:
    /// `window` is the top-level window, `videoArea` the widget the picture
    /// fills (anything around it inside the window counts as chrome for Fit).
    WindowSizer(QWidget *window, QWidget *videoArea, MpvPlayer *player);

    /// Client size on the very first start.
    static constexpr QSize kDefaultSize{960, 600};
    /// The smallest video area Fit makes, however thin a strip of video is
    /// (the video widget's own minimum). A thinner window would be useless,
    /// and Windows refuses windows narrower than its title bar's buttons.
    static constexpr QSize kMinimumVideoArea{160, 90};
    /// Changes are written this long after the window stops moving.
    static constexpr int kSaveDelayMs = 400;
    /// After a Fit that followed leaving full screen or maximised, how long
    /// before checking that the system kept the size (fit()).
    static constexpr int kVerifyDelayMs = 400;
    /// How long a state change the program asked for (full screen, maximised,
    /// normal) may take before it counts as done anyway: the window system
    /// reports most changes, but not all (Windows, leaving full screen; Linux
    /// without a window manager). macOS animates full screen, so it gets
    /// longer.
#ifdef Q_OS_MACOS
    static constexpr int kStateChangeTimeoutMs = 2000;
#else
    static constexpr int kStateChangeTimeoutMs = 300;
#endif

    /// Rule 3, before the window is first shown: sets its geometry to the
    /// remembered one (or the default size, centred on the primary screen).
    void restore();
    /// Shows the window the way restore() found it: maximised if it was.
    void showRestored();

    /// Rules 2 and 4: the Fit button, for the video showing now. Does nothing
    /// without a picture. From maximised or full screen the window goes back
    /// to normal first, and is fitted once the system has got there. If the
    /// video changes meanwhile, the Fit is dropped (it was for the old one).
    void fit();
    /// True while a Fit waits for the window to leave full screen or
    /// maximised.
    bool fitPending() const { return m_fitPending; }

    /// Rule 1: fit each video by itself as it starts (MpvPlayer::videoStarted).
    /// - A window that already has the fitted size stays where it is.
    /// - Full screen stays full screen and minimised stays minimised; the
    ///   video is fitted when the window leaves that state. A maximised
    ///   window goes back to normal.
    /// On by default. Turning it on fits the video showing now.
    void setAutoFit(bool on);
    bool autoFit() const { return m_autoFit; }

    /// Writes a placement change that is still waiting for kSaveDelayMs.
    /// Call before the window is destroyed.
    void flush();

    /// The last Fit computed, applied or not (FitResult::valid). For tests
    /// and bug reports.
    const sizing::FitResult &lastFit() const { return m_lastFit; }

signals:
    /// A Fit was applied: the window now has lastFit().geometry.
    void fitted();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void fitAutomatically();
    sizing::FitResult computeFit(const QSize &video, int sourceHeight) const;
    void applyFit(bool afterStateChange);
    void cancelFit(const char *why);
    void onWindowStateChanged(const QEvent *event);
    void onSystemStateReported();
    void confirmState(const char *how);
    void save();
    void checkFramebuffer();
    QMargins measuredMargins() const;
    QMargins marginsForFit() const;
    QMargins chrome() const;
    QSize minimumClientSize(const QMargins &frameMargins) const;
    bool isNormal() const;
    bool isSizeFromBeforeFit() const;

    QWidget *m_window;
    QWidget *m_videoArea;
    MpvPlayer *m_player;

    QTimer m_saveTimer;
    QTimer m_stateTimeout;      // ends an unconfirmed state change
    QTimer m_verifyTimer;       // checks a Fit once the platform has applied it
    QElapsedTimer m_waitingSince;   // a Fit waiting for the window to be normal

    QMargins m_margins;         // frame margins last measured while normal
    Qt::WindowStates m_requestedState;   // of an unconfirmed change
    bool m_stateUnconfirmed = false;
    bool m_restoredMaximized = false;
    bool m_maximizedBeforeFullScreen = false;
    bool m_autoFit = true;
    bool m_autoFitWaiting = false;   // for the end of full screen or minimised
    bool m_fitPending = false;
    bool m_fitRetried = false;
    bool m_checkFramebuffer = false;
    QSize m_fitVideo;           // the video Fit was pressed for
    // When Fit left full screen or maximised: the window's size then, and its
    // normal size from before. The re-check after such a Fit fits again only
    // if the system has put one of these back; any other size is the user's.
    QSize m_sizeBeforeFit;
    QSize m_normalSizeBeforeFit;
    int m_fitSourceHeight = 0;
    sizing::FitResult m_lastFit;
};
