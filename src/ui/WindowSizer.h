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
///  1. Keep-size: nothing here ever resizes the window on its own. Loading a
///     file changes nothing; mpv scales the picture to the video widget.
///  2. fit() (the Fit button) makes the window the largest one whose video
///     area has the video's exact shape on its screen, so there is no bar.
///  3. Every size and position the user gives the window is remembered, and
///     restore() puts it back at the next start (clamped onto the screens).
///  4. After fit() the fitted size is the remembered one.
///
/// It watches the window's own events (move, resize, state changes, close)
/// to remember the placement, so MainWindow needs no code for that.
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
    /// Leaving full screen or maximised before a Fit: how long to wait for
    /// the system to report that the window is back to normal (macOS
    /// animates leaving full screen) before fitting anyway.
    static constexpr int kStateChangeTimeoutMs = 2000;

    /// Rule 3, before the window is first shown: sets its geometry to the
    /// remembered one (or the default size, centred on the primary screen).
    void restore();
    /// Shows the window the way restore() found it: maximised if it was.
    void showRestored();

    /// Rules 2 and 4: the Fit button. Does nothing without a picture. From
    /// maximised or full screen, the window goes back to normal first and is
    /// fitted once the system reports that it is.
    void fit();
    /// True while a Fit waits for the window to leave full screen or
    /// maximised.
    bool fitPending() const { return m_fitPending; }

    /// Writes a placement change that is still waiting for kSaveDelayMs.
    /// Call before the window is destroyed.
    void flush();

    /// The last Fit computed, applied or not (FitResult::valid). For tests
    /// and bug reports.
    const sizing::FitResult &lastFit() const { return m_lastFit; }

signals:
    /// A Fit was applied: the window now has `fit.geometry`.
    void fitted(const sizing::FitResult &fit);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void applyFit();
    void onWindowStateChanged(Qt::WindowStates oldState);
    void onSystemStateReported();
    void save();
    void checkFramebuffer();
    QMargins measuredMargins() const;
    QMargins marginsForFit() const;
    QMargins chrome() const;
    QSize minimumClientSize(const QMargins &frameMargins) const;
    bool isNormal() const;

    QWidget *m_window;
    QWidget *m_videoArea;
    MpvPlayer *m_player;

    QTimer m_saveTimer;
    QTimer m_stateTimeout;      // fallback for a Fit waiting on a state change
    QTimer m_verifyTimer;       // checks a Fit once the platform has applied it
    QElapsedTimer m_waitingSince;   // a Fit waiting for the window to be normal

    QMargins m_margins;         // frame margins last measured while normal
    bool m_marginsMeasured = false;
    bool m_restoredMaximized = false;
    bool m_maximizedBeforeFullScreen = false;
    bool m_fitPending = false;
    bool m_fitRetried = false;
    bool m_checkFramebuffer = false;
    sizing::FitResult m_lastFit;
};
