#pragma once

#include "sizing/WindowMemory.h"

#include <QElapsedTimer>
#include <algorithm>
#include <QMargins>
#include <QObject>
#include <QSize>
#include <QTimer>

class MpvPlayer;
class PictureTrim;
class QScreen;
class QWidget;

/// Applies the window-size rules (docs/sizing.md) to the real window, so
/// MainWindow only calls restore(), showRestored() and fit():
///
///  1. Keep-size: with the automatic Fit off, nothing here resizes the window
///     on its own; mpv scales the picture to the video widget. With it on
///     (setAutoFit(), when the person ticks it in the menu; off by default),
///     each video is fitted as it starts,
///     as if the Fit button were pressed, but with the picture as stored:
///     only the button trims bars burnt into it.
///  2. fit() (the Fit button) makes the window the largest one whose video
///     area has the video's exact shape on its screen, so there is no bar,
///     with the whole window, frame included, on the screen. Black bars
///     burnt into the picture itself are trimmed first (PictureTrim), so
///     the window fits the picture, not the frame around it.
///  3. Every size and position the user gives the window is remembered, and
///     restore() puts it back at the next start (clamped onto the screens).
///  4. After fit() the fitted size is the remembered one.
///
/// When the monitors change while it runs (one unplugged, a resolution
/// lowered), a window left mostly off the screens, or with its title bar out
/// of reach (sizing::isWindowLost()), or now larger than the screen it is on
/// (sizing::isWindowTooLarge()), is placed on a screen the way restore()
/// would place it. A window shrunk so (too large, or lost and brought back
/// onto a smaller screen) keeps the size the user chose as the remembered
/// one, as restore() does, until they move or resize the window: maximised
/// or made normal again, only that is saved. A lost window brought back at
/// its own size is remembered in its new place. A maximised, full-screen or
/// minimised window is
/// checked when it becomes normal again: the system puts back the place it
/// had, which may be on the monitor that went.
///
/// It watches the window's own events (move, resize, state changes, close)
/// to remember the placement, so MainWindow needs no code for that.
///
/// Window states: when the program asks for full screen, maximised or
/// normal, Qt records the new state at once, but the window system may take
/// a while to get there (macOS animates full screen). Until the system
/// reports the state, or kStateChangeTimeoutMs passes, the change counts as
/// unconfirmed: the window's geometry is not saved, and a Fit waits.
/// On a Mac, a state asked for while full screen animates is lost: Qt never
/// passes it on. It is asked for again once the animation has ended
/// (askAgainForLostState()), so the window ends as the person asked last.
///
/// Frames: the system may report the state before the window has the
/// frame of that state. Leaving maximised, an X11 window manager (openbox)
/// reports normal first, and gives back the side and bottom borders it
/// leaves off a maximised window only with the window's normal geometry,
/// which came 0.1 s later on a busy computer. Until then the window still
/// reads as having the maximised frame. A Fit right after leaving
/// maximised or full screen waits for a normal window's frame (for at most
/// kFrameWaitMs), and otherwise uses the frame the window had when it was
/// last normal. That state's frame counts as a normal window's (a window
/// manager may draw both alike) only once the window system has placed
/// the normal window, and it has kept still for kSaveDelayMs since: never
/// on the time alone, which a busy computer can let run out before the
/// window manager's answer is heard.
class WindowSizer : public QObject
{
    Q_OBJECT
public:
    /// `window` is the top-level window, `videoArea` the widget the picture
    /// fills (anything around it inside the window counts as chrome for Fit;
    /// see setSidePanel() for a panel beside it).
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
    /// before checking that the system kept the size, and the frame the
    /// Fit measured (fit()).
    static constexpr int kVerifyDelayMs = 400;
    /// After the monitors change, how long to wait for the system to finish
    /// (it reports a change in several steps, and Windows and macOS move
    /// windows off a removed monitor themselves) before checking that the
    /// window is still on a screen. A Fit on its way, from its look for bars
    /// in the picture to its check (kVerifyDelayMs), goes first: the check
    /// waits as long again until it is done.
    static constexpr int kScreenSettleMs = 300;
    /// How long after a Fit the video area is compared with the size asked
    /// for (a warning in the log if the window system made another), unless
    /// the playlist was opened or closed meanwhile.
    static constexpr int kSettleCheckMs = 1000;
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
    /// After leaving maximised or full screen, how long a Fit waits for the
    /// window manager to give the window a normal window's frame, when it
    /// still has the frame of the state it left (openbox: no side or bottom
    /// border on a maximised window). openbox gives it back together with
    /// the window's normal geometry, right after reporting the state, or up
    /// to about 0.1 s later when the computer is busy (0.12 s seen under
    /// Xvfb while a 4K video started). Past this, and once the player has
    /// heard what the window system sent meanwhile (the player itself may
    /// have been held up through the wait, and the frame be in already),
    /// the Fit uses the frame the window had when it was last normal, which
    /// is the one the window manager gives back. Short, so a Fit never
    /// waits long, and well before the check after a monitor change
    /// (kScreenSettleMs) and the check after a Fit (kVerifyDelayMs).
    static constexpr int kFrameWaitMs = 200;
    /// After a Fit made without a normal window's frame (its wait ran out),
    /// how often, and how long, the player looks whether the window has
    /// got it since (refitForLateFrame()). The window manager may give it
    /// back with the window's geometry unchanged, so no move or resize says
    /// so; on a busy computer the player heard openbox's 0.6-0.8 s after it
    /// was sent, well after the check after the Fit.
    static constexpr int kFrameToComePollMs = 100;
    static constexpr int kFrameToComeMs = 10000;

    /// Rule 3, before the window is first shown: sets its geometry to the
    /// remembered one (or the default size, centred on the primary screen).
    void restore();
    /// Shows the window the way restore() found it: maximised if it was.
    void showRestored();
    /// Shows the window for the first video, whose picture is `video` (from
    /// its header: videoprobe::displaySize()): fitted to it at once if the
    /// automatic Fit is on, rather than at the last video's size, then
    /// resized, black, once the video starts. Else, or for no size, as
    /// showRestored().
    void showFittedTo(const QSize &video);
    /// The next video, asked for in the window shown, has a picture of
    /// `video` (from its header: videoprobe::displaySizeLater()): fits the
    /// window to it now, before its first picture shows at the last video's
    /// size, if the automatic Fit would fit it then. When it shows, the
    /// automatic Fit finds the window fitted already, and leaves it; for a
    /// header that was wrong, it fits again.
    void fitAhead(const QSize &video);
    /// The file showing was just asked for once more, to play on from where
    /// its disk stopped (ReadStops.h): it comes back as it was, less the
    /// bars that Fit trimmed, in the window as it is.
    void opensAgain();
    bool hasOpenedAgain() const;   // the file asked for last is that one

    /// Rules 2 and 4: the Fit button, for the video showing now. Does nothing
    /// without a picture. From maximised or full screen the window goes back
    /// to normal first, and is fitted once the system has got there. If the
    /// video changes meanwhile, the Fit is dropped (a new file never resizes
    /// the window). Pressed while the next file is starting, before mpv has
    /// said how large its picture is, it waits for that and fits the new
    /// file's picture, not the last one's (MpvPlayer::isVideoSizeSettled()),
    /// unless yet another file is opened first. The first press for a file
    /// looks for black bars burnt into its picture (PictureTrim::prepare()),
    /// while the window leaves full screen or maximised, and the window is
    /// fitted once that is done, to the picture less its bars, unless the
    /// window is resized, moved or maximised meanwhile (or made full screen,
    /// or minimised): then it keeps that size, place and state.
    void fit();
    /// True from a Fit by the button (fit()) until the window leaves the
    /// size and place that Fit gave it (a resize or move by the person, a
    /// state change, the automatic Fit) or undoFit(): there is a size to go
    /// back to. Several Fits in a row, each for the video showing then, go
    /// back to the window from before the first of them, the person's own.
    /// A pixel or two of slack, for a window manager that rounds or nudges
    /// the window (openbox). Not while a Fit is on its way.
    bool canUndoFit() const;
    /// Puts the window back as it was before that Fit: its normal size and
    /// place, maximised again if it was (full screen is not put back, as
    /// at a restart). That is then the remembered placement (rule 3). A
    /// picture trimmed of its bars shows whole again.
    /// Nothing if !canUndoFit(). The first-use walk of 14 December: one
    /// Fit on a phone video left a narrow window for every film after it,
    /// and after a restart, with no way back but dragging its edges.
    void undoFit();
    /// True while a Fit waits for the look for bars in the picture.
    bool fitWaitsForTrim() const { return m_fitAfterTrim; }
    /// The Fit button's trim of black bars in the picture.
    PictureTrim *trim() const { return m_trim; }
    /// True while a Fit waits for the window to leave full screen or
    /// maximised, and then for the frame of a normal window (kFrameWaitMs).
    bool fitPending() const { return m_fitPending; }
    /// True while a Fit after leaving full screen or maximised waits for the
    /// window manager to give the window a normal window's frame.
    bool fitWaitsForFrame() const { return m_frameTimer.isActive() || m_frameWaitEnding; }
    /// True once that wait has run out, until the Fit goes ahead: the
    /// window system's news that is in by then is heard first. For tests.
    bool frameWaitRanOut() const { return m_frameWaitEnding; }
    /// True after a Fit made without a normal window's frame, while the
    /// player still looks for that frame to fit once more with it
    /// (refitForLateFrame(), kFrameToComeMs). For tests.
    bool looksForLateFrame() const { return m_frameToCome; }

    /// Fit each video by itself as it starts (not an audio file's cover art).
    /// - A window that already has the fitted size stays where it is.
    /// - The picture is fitted as stored: no look for bars burnt into it,
    ///   which only the Fit button trims. A window that the Fit button
    ///   fitted to a picture less its bars, and that the person has moved
    ///   since, stays where it is for the next file of the same frames
    ///   (the next episode), as a window of the fitted size would.
    /// - Full screen stays full screen and minimised stays minimised; the
    ///   video is fitted when the window leaves that state. A maximised
    ///   window goes back to normal.
    /// Off until asked for. Turning it on fits the video showing now.
    void setAutoFit(bool on);
    bool autoFit() const { return m_autoFit; }

    /// A panel beside the video area on its right (the playlist), `width`
    /// logical pixels wide in a window at least twice as wide, and half the
    /// window in a narrower one; 0 when there is none. Fit counts it as
    /// chrome at its full width and makes the window at least twice as
    /// wide, so the panel has that width at the fitted size, whatever it
    /// has now: the picture's part of the window gets the video's shape,
    /// with no bars. It stands in for whatever the video area has on its
    /// right now.
    void setSidePanel(int width) { m_sidePanel = std::max(0, width); }
    int sidePanel() const { return m_sidePanel; }

    /// True while a state change the program asked for waits for the window
    /// system (or for kStateChangeTimeoutMs), while the check after a Fit
    /// from full screen or maximised waits for kVerifyDelayMs, and while a
    /// placement change waits for kSaveDelayMs. For tests, which wait for
    /// these rather than sleep for as long as they could take.
    bool stateChangePending() const { return m_stateUnconfirmed; }
    bool checkAfterFitPending() const { return m_verifyTimer.isActive(); }
    bool savePending() const { return m_saveTimer.isActive(); }
    /// True while a check after a monitor change waits for kScreenSettleMs.
    bool screenCheckPending() const { return m_screensTimer.isActive(); }
    /// For tests only: how long a state change the program asked for may
    /// take, in place of kStateChangeTimeoutMs, for changes asked for from
    /// now on. On Linux without a window manager the timeout is what
    /// confirms a change, so a test can make confirmation slower than the
    /// check after a monitor change, as macOS's animations are.
    void setStateChangeTimeoutForTests(int ms) { m_stateTimeout.setInterval(ms); }
    /// For tests only: on Linux, treats a state change as on a Mac, where
    /// one asked for during full screen's animation is lost.
    void setFullScreenAnimationLosesStatesForTests(bool loses) { m_animationLosesStates = loses; }

    /// Writes a placement change that is still waiting for kSaveDelayMs.
    /// Call before the window is destroyed.
    void flush();

    /// The frame a Fit would size the window with now: the one it has, or,
    /// while it still has the frame of the maximised or full-screen state
    /// it left, the one it had when it was last normal. For tests.
    QMargins frameForFit() const { return marginsForFit(); }

    /// The last Fit computed, applied or not (FitResult::valid). For tests
    /// and bug reports.
    const sizing::FitResult &lastFit() const { return m_lastFit; }
    /// What that Fit was computed from. For tests.
    const sizing::FitRequest &lastFitRequest() const { return m_lastRequest; }

    /// The window's own minimum size (MainWindow's), not the one moved onto
    /// an X11 window manager's resize steps for the size it has now: Fit,
    /// the restore at start-up and a move back onto the screens keep to
    /// this one.
    QSize ownMinimum() const;

    /// The window as the user sees it, frame included, without the frame's
    /// invisible part (sizing::visiblePart()). After a Fit it lies on the
    /// screen's available area.
    QRect visibleWindow() const;
    /// The part of the window's frame that is drawn with nothing: Windows 10
    /// and 11's invisible resize borders, none elsewhere.
    QMargins hiddenFrame() const;

signals:
    /// A Fit was applied: the window now has lastFit().geometry.
    void fitted();
    /// A Fit after leaving full screen or maximised has started to wait for
    /// the window manager to give the window a normal window's frame
    /// (kFrameWaitMs): tests hook it, rather than poll fitWaitsForFrame().
    void waitingForFrame();
    /// The check after a Fit (kSettleCheckMs) has run, whatever it found.
    /// Its timer may fire late on a busy computer (half a second and more
    /// seen beside a second test suite on 2 processors): tests wait for this
    /// rather than for a time.
    void settleChecked();
    /// A Fit that was asked for (the button, or the automatic Fit) was
    /// dropped before it resized the window, for `why` (also in the log as
    /// "Fit: dropped, ..."): the video changed, another file was opened, or
    /// the person resized, moved or maximised the window (or made it full
    /// screen, or minimised it) while it looked for bars, or maximised it
    /// (or made it full screen, or minimised it) again while it waited for
    /// the window to leave that state. It will not come. Tests that wait
    /// for a Fit hook it, to fail there and then rather than wait out their
    /// time.
    void fitDropped(const QString &why);
    /// A Fit by the button was applied, and can be undone (canUndoFit()).
    void fittedByButton();
    /// canUndoFit() changed.
    void canUndoFitChanged(bool can);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void onVideoSizeSettled();
    /// Whether the window, normal, has the size a Fit to the video showing gives.
    bool hasFittedSize() const;
    void fitAutomatically();
    bool isPlacedAfterTrimmedFit() const;
    /// fit(), and the automatic Fit with `lookForBars` false.
    void fitVideo(bool lookForBars);
    sizing::FitRequest fitRequest(const QSize &video, int sourceHeight) const;
    /// True if it fitted the window, or left a Fit on its way (waiting for
    /// a normal window's frame, or for the look for bars); false if there
    /// was nothing to fit (another video, no fit), or the window isn't
    /// normal (the Fit is dropped: cancelFit()).
    bool applyFit(bool afterStateChange);
    void onTrimReady();
    void cancelFit(const char *why);
    void onWindowStateChanged(const QEvent *event);
    void onSystemStateReported(const QEvent *event);
    void askAgainForLostState();
    void confirmState(const char *how);
    void save();
    void checkFramebuffer();
    void watchScreen(QScreen *screen);
    void onScreensChanged();
    void keepOnScreen();
    void alignSizeSteps(const QSize &client);
    QMargins measuredMargins() const;
    // The client area of the normal window in the window system's physical
    // pixels, if it is what Qt reports as `logical` on the window's screen
    // (sizing::nativeMatchesLogical()); else invalid. Windows only.
    QRect nativeClientFor(const QRect &logical) const;
    // `p` with the normal window's physical pixels (nativeClientFor()).
    sizing::WindowPlacement withNativePixels(sizing::WindowPlacement p) const;
    bool isFrameOfStateLeft(const QMargins &frame) const;
    bool isNormalFrame(const QMargins &live) const;
    void onFrameMaybeBack();
    /// After a Fit made without a normal window's frame (m_frameToCome),
    /// once the window has one: fits once more with it if the window keeps
    /// the Fit's size and place, so that it, frame included, is as large
    /// as the screen allows and on it. True if it did, or left that Fit on
    /// its way (applyFit()).
    bool refitForLateFrame();
    QMargins marginsForFit() const;
    QMargins chrome() const;
    QMargins fitChrome() const;
    QSize minimumClientSize(const QMargins &frameMargins) const;
    bool isNormal() const;
    bool isSizeFromBeforeFit() const;
    void updateCanUndoFit();

    QWidget *m_window;
    QWidget *m_videoArea;
    MpvPlayer *m_player;
    PictureTrim *m_trim;
    quint64 m_againLoad = 0;    // opensAgain(): that load, never fitted automatically

    QTimer m_saveTimer;
    QTimer m_stateTimeout;      // ends an unconfirmed state change
    QTimer m_verifyTimer;       // checks a Fit once the platform has applied it
    QTimer m_screensTimer;      // checks the window is on a screen after the monitors change
    QTimer m_frameTimer;        // ends a Fit's wait for a normal window's frame (kFrameWaitMs)
    QElapsedTimer m_waitingSince;   // a Fit waiting for the window to be normal

    QSize m_minimumWanted;      // the window's own minimum size (MainWindow's)
    QMargins m_margins;         // frame margins last measured while normal
    // The frame the window had in the maximised or full-screen state the
    // program has just asked it to leave, while it differs from m_margins:
    // until the window manager gives the window another frame (or the
    // window has kept still for kSaveDelayMs after the window system
    // placed it), a frame that reads as this one is that state's, not a
    // normal window's (isFrameOfStateLeft()).
    QMargins m_frameOfStateLeft;
    bool m_frameOfStateLeftValid = false;
    // The window system has moved or resized the window (a spontaneous
    // Move or Resize event) since the program asked it to leave that
    // state: the window manager has given its answer, frame included.
    bool m_placedSinceStateLeft = false;
    bool m_frameWaitOver = false;   // the Fit's wait for the frame ran out
    // The last Fit was made while the window still had the frame of the
    // state it left (m_frameToComeFrom): its wait for a normal window's
    // frame ran out. The window manager may give that frame only after
    // the check after the Fit (kVerifyDelayMs). Until another frame
    // comes, or another Fit, state change or drop, its arrival fits once
    // more (refitForLateFrame()).
    bool m_frameToCome = false;
    QMargins m_frameToComeFrom;
    QTimer m_frameToComeTimer;          // looks for it (kFrameToComePollMs)
    // It came, and the window wasn't fitted again with it (the person's
    // resize or move, or another video): the window, placed by the frame
    // the Fit used (m_frameCameFrom), is checked against the screen with
    // the new one (keepOnScreen()), once.
    bool m_frameCameUnfitted = false;
    QMargins m_frameCameFrom;
    // A monitor was added, removed or changed since the last check of the
    // window against the screens (keepOnScreen()).
    bool m_screensChanged = false;
    QElapsedTimer m_frameToComeSince;   // ... up to kFrameToComeMs after the Fit
    // The wait ran out; the window system's news that came meanwhile is
    // heard before the Fit goes ahead without the frame (m_frameTimer).
    bool m_frameWaitEnding = false;
    mutable QMargins m_hidden;  // their invisible part, last measured (Windows)
    // The part that shows, in physical pixels, measured with m_hidden at
    // m_shownPixelsRatio (0: never measured).
    mutable QMargins m_shownPixels{-1, -1, -1, -1};
    mutable qreal m_shownPixelsRatio = 0;
    Qt::WindowStates m_requestedState;   // of an unconfirmed change
    bool m_stateUnconfirmed = false;
    bool m_animationLosesStates;         // macOS (askAgainForLostState())
    // The window's state as its last WindowStateChange event gave it. The
    // widget records a state the program asks for before it tells anyone;
    // macOS can report reaching it in between (onSystemStateReported()).
    Qt::WindowStates m_widgetState;
    bool m_reportedEarly = false;        // such a report came
    Qt::WindowStates m_reportedEarlyState;
    bool m_restoredMaximized = false;
    // restore() adjusted the saved placement (another scaling, other
    // screens), or keepOnScreen() or undoFit() shrank the window onto a
    // smaller screen: keep the saved one until the window leaves
    // m_restoredGeometry (a change of m_restoredMaximized alone is saved as
    // that alone).
    bool m_keepSaved = false;
    QRect m_restoredGeometry;
    // restore()'s exact client area in physical pixels, for showRestored()
    // to give the window once it is there (sizing::exactNativeGeometry()).
    QRect m_restoredNative;
    // The normal window's physical pixels when last saved, for a save while
    // it is maximised or full screen (its normal geometry is that one then).
    QRect m_lastNormalNative;
    bool m_maximizedBeforeFullScreen = false;
    bool m_autoFit = false;
    int m_sidePanel = 0;             // setSidePanel()
    bool m_autoFitWaiting = false;   // for the end of full screen or minimised
    // fitAhead() fitted the window to the next file before its first
    // picture, or found it fitted already: that file's
    // MpvPlayer::loadSerial(), and the fitted size. Another size or state
    // the person gives the window after it stays once the picture comes
    // (onVideoSizeSettled()). Not one the window got when it was placed
    // anew on the screens meanwhile (keepOnScreen()): that is the system's.
    quint64 m_aheadLoad = 0;
    QSize m_aheadSize;
    bool m_videoShowing = false;     // the picture settled last is a video, not cover art
    bool m_fitPending = false;
    bool m_fitWhenSettled = false;   // Fit pressed while the next file starts
    quint64 m_fitWhenSettledLoad = 0;   // ... for the file of this MpvPlayer::loadSerial()
    bool m_fitWhenSettledLooks = true;  // ... by the Fit button: looks for bars
    bool m_fitRetried = false;
    bool m_checkFramebuffer = false;
    QSize m_fitVideo;           // the video Fit was pressed for
    // When Fit left full screen or maximised: the window's size then, and its
    // normal size from before. The re-check after such a Fit fits again only
    // if the system has put one of these back; any other size is the user's.
    QSize m_sizeBeforeFit;
    QSize m_normalSizeBeforeFit;
    int m_fitSourceHeight = 0;
    // A Fit that reached applyFit() while the look for bars still ran: it
    // goes on once the picture is ready (onTrimReady()).
    bool m_fitAfterTrim = false;
    bool m_fitAfterTrimState = false;   // ... and was after a state change
    QRect m_geometryAtLook;             // ... and the window then, if normal
    // The last Fit applied, if it was to a picture less its bars: the size
    // of that file's frames, and the window's geometry it asked for.
    QSize m_trimmedFitFrames;
    QRect m_trimmedFitGeometry;
    sizing::FitResult m_lastFit;
    sizing::FitRequest m_lastRequest;
    // The window as the person had it, to go back to after a Fit by the
    // button (undoFit()): taken as Fit is pressed, and kept once that Fit
    // is applied. Its normal geometry, and whether it was maximised.
    struct BeforeFit
    {
        QRect normal;
        bool maximized = false;
        // `normal` in the window system's physical pixels, where known
        // (nativeClientFor()): Undo brings those back exactly.
        QRect native;
        bool valid() const { return normal.isValid(); }
    };
    BeforeFit m_beforeButtonFit;   // taken at the press
    BeforeFit m_undoFit;           // the applied Fit's, while canUndoFit()
    bool m_buttonFitOnItsWay = false;
    bool m_couldUndoFit = false;   // canUndoFit() when last told
    // Fits undone so far: the check after a Fit (kSettleCheckMs) says
    // nothing once that Fit was undone.
    int m_fitsUndone = 0;
};
