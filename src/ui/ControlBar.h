#pragma once

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFont>
#include <QList>
#include <QWidget>

class JumpSlider;
class QHBoxLayout;
class QFontMetrics;
class QLabel;
class QSpacerItem;
class QTimer;
class QToolButton;
class SeekSlider;

/// Whether a message shows at once, as the answer to what the person did
/// must, or, coming by itself, only after why a file didn't play
/// (ControlBar::showFailure()), if that shows: it would be gone half read.
enum class SayWhen { AtOnce, AfterFailure };

/// The controls, overlaid on the bottom of the video (docs/design.md, 3):
///
///   [seek bar ───────────────────●─────────────────────────────────]
///   [⏮] [⏯] [⏭]  [🔊 ──●──]  12:41 / 33:20  2 of 8 · name  [▣ Fit] [☰] [⛶]
///
/// The spot after the time shows what plays ("2 of 8 · name", or just the
/// name for a single file); a short message (an error, the volume, "Undo")
/// takes its place for a moment. One whose words don't fit there shows whole
/// just above the bar, on as many lines as it needs, and the bar stays as it is.
///
/// In a window too narrow for the volume slider, the volume button stays, and
/// pointing at it opens the slider upright above it (the volume pop-up).
///
/// It only shows state and reports clicks; MainWindow decides what they do.
/// Every button is Qt::NoFocus, so Space and the arrow keys always reach the
/// window's shortcuts.
class ControlBar : public QWidget
{
    Q_OBJECT
public:
    explicit ControlBar(QWidget *parent = nullptr);

    void setPaused(bool paused);
    void setDuration(double seconds);
    void setPosition(double seconds);
    /// The file has played to its end and waits there, on its last frame
    /// (MainWindow::heldAtEnd()): the time reads as its whole length and the
    /// bar is full. mpv's last frame starts a little before the length
    /// (179.96 s of 180.02), which read "2:59 / 3:00" (the walk of 17
    /// December). Elsewhere the time counts whole seconds played, as ever.
    void setAtEnd(bool atEnd);
    /// A file that can't be seeked in (`seekable` false): the seek bar takes
    /// no clicks or drags (SeekSlider::setSeekable()), and a length of 0 is
    /// shown as unknown, "–:––", not as 0:00. `clockRuns` false: the file's
    /// clock stands still, so the time played is unknown too.
    void setSeekable(bool seekable, bool clockRuns = true);
    /// 0..100
    void setVolume(double volume);
    void setMuted(bool muted);
    void setHasNext(bool hasNext);
    void setHasPrevious(bool hasPrevious);
    void setFitEnabled(bool enabled);
    void setPlaylistVisible(bool visible);
    void setFullscreen(bool fullscreen);
    /// Shows a short message (e.g. how many files were added) for `ms`
    /// milliseconds, in place of what plays. If `name` (a file name) is
    /// part of `text`, a message too long for the bar shortens the name and
    /// keeps the rest whole; if even that doesn't fit, it shows above the bar
    /// (placeWholeMessage()). Shown over an Undo offer, it leaves the Undo
    /// button in place, and the offer's message returns after it.
    /// `shortText`, if given, shows instead where all of `text` doesn't fit
    /// ("75 %" for "Volume 75 %").
    void showMessage(const QString &text, int ms = kMessageMs, const QString &name = QString(),
                     const QString &shortText = QString(), SayWhen when = SayWhen::AtOnce);
    /// The same, for a message about the film on screen ("Looking 30° right"):
    /// it goes with that film (endFilmMessages()).
    void showFilmMessage(const QString &text, int ms = kMessageMs, const QString &name = QString(),
                         const QString &shortText = QString(), SayWhen when = SayWhen::AtOnce);
    /// Another film is asked for: takes away what showFilmMessage() said,
    /// showing or waiting to. Other messages stay.
    void endFilmMessages();
    /// The list was cleared: nothing said before is of use now.
    void endAllMessages();
    /// Why the file `path` didn't play, or stopped: it stands its time,
    /// whatever the next film has to say (SayWhen), unless another file fails.
    /// With no `path`, it stands also if that file plays again.
    void showFailure(const QString &path, const QString &text, const QString &name = QString());
    /// The file `path` plays after all: takes away what showFailure() said of
    /// it, showing or waiting to. Of other files, it stays.
    void endFailure(const QString &path);
    /// The volume level said briefly: "Volume 75 %" ("75 %" where that
    /// alone fits), or "Muted". The slider always leaves room for it.
    void showVolume(int level, bool muted);
    /// Takes the message `text` away now, if it shows, or waits to.
    void endMessage(const QString &text);
    /// The whole message showing now (the short one, else the Undo offer's);
    /// empty with none.
    QString message() const;
    /// A short message other than the volume's shows (showMessage()): the
    /// bar is to stay in sight for its time.
    bool hasStandingMessage() const { return !m_shown.text.isEmpty() && m_shown.kind != Message::Volume; }
    /// The text drawn for it now, in the bar or above it, its file name
    /// shortened to fit if need be.
    QString shownMessage() const;
    /// A message with an Undo button beside it, for `ms` milliseconds;
    /// undoClicked() if it is pressed. Later short messages don't hide it.
    void showUndo(const QString &text, int ms = kUndoMs);
    /// The same, until `until`: the rest of an offer's own time, shown
    /// again (a playlist cleared before a Fit whose Undo was taken).
    void showUndoUntil(const QString &text, QDeadlineTimer until);
    /// Takes the Undo button (and its message) away now.
    void hideUndo();
    bool isUndoShown() const;
    /// What plays: "2 of 8 · name", or the name alone; empty with nothing.
    /// If `name` (the file name) is part of `text`, a bar too narrow for it
    /// all shortens the name only and keeps "2 of 8 · " whole.
    void setNowPlaying(const QString &text, const QString &name = QString());
    QString nowPlaying() const { return m_nowPlayingText; }

    static constexpr int kMessageMs = 6000;
    static constexpr int kUndoMs = 8000;

    /// True while the user drags the seek or volume slider, the volume
    /// pop-up is open (it closes itself once the pointer has left it), or
    /// one of the bar's controls has the keyboard focus.
    bool isInteracting() const;
    /// True while one of the bar's controls has the focus (only Tab gives
    /// it one): the bar stays shown meanwhile.
    bool hasKeyboardFocus() const;
    /// The bar's controls in the order Tab walks them.
    QList<QWidget *> tabOrder() const;

    /// Whether the volume pop-up is open now.
    bool isVolumePopupShown() const;

    /// The narrowest the bar can be with play, previous, next and the volume
    /// button all shown (the controls that are never hidden). The window
    /// keeps at least this much room for the bar.
    int essentialWidth() const;

    static QString formatTime(double seconds);
    /// `text` shortened to `room` pixels in `fm`: if `name` is part of it,
    /// the name is shortened in the middle and the rest kept whole (while a
    /// few letters of the name still fit); otherwise the end is cut. For
    /// "2 of 8 · name", fewer than kNameLetters letters of the name leave
    /// "2 of 8" alone.
    /// Too little room for even that many letters (or all of a shorter
    /// text) gives an empty string, never a stub like "…" or "3 o…"; and
    /// the place in the list shows whole or not at all.
    static constexpr int kNameLetters = 6;
    static QString fitText(const QFontMetrics &fm, const QString &text, const QString &name, int room);
    /// The narrowest room in which fitText() shows `text` readably (0 for
    /// none): what the bar keeps for the label before it shows the volume
    /// slider.
    static int readableRoom(const QFontMetrics &fm, const QString &text, const QString &name);

signals:
    void playPauseClicked();
    void previousClicked();
    void nextClicked();
    /// Seek to `seconds`; `exact` is false while the handle is dragged (fast
    /// keyframe seeks) and true when it is let go or clicked.
    void seekRequested(double seconds, bool exact);
    /// The seek bar is held with the mouse, or let go again: said before the
    /// seek of the press, and before that of letting go.
    void seekBarHeld(bool held);
    /// The wheel over the seek bar: this many steps forward (back if
    /// negative), each as far as a press of Right (SeekSlider::wheelSteps()).
    void seekStepsRequested(int steps);
    /// 0..100, from the volume slider.
    void volumeRequested(double volume);
    void muteClicked();
    void fitClicked();
    void playlistClicked();
    void fullscreenClicked();
    void undoClicked();
    /// The Undo offer's time ran out (showUndo()): the button has gone.
    /// Not sent when hideUndo() or a press takes it away.
    void undoExpired();
    /// Something the user should see appeared (a message).
    void attentionNeeded();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    /// In a narrow window, hides the least needed controls first: the volume
    /// slider (as soon as it would leave what plays no readable room), then
    /// the time, Fit, the playlist button and fullscreen (each has a key).
    /// Play, previous, next and the volume button are never hidden: without
    /// the slider, the button opens the volume pop-up.
    void fitControlsToWidth();
    /// The room a volume message needs at the least (volumeMessageNeed in
    /// the .cpp): kept beside the volume slider.
    int volumeMessageNeed() const;
    /// Whether the message to show, or its short form, reads in `room` pixels
    /// of the bar: all its words, the file name shortened if need be.
    bool messageFits(int room) const;
    /// Shows the message above the bar, over the video, where the bar has no
    /// room for its words (m_messageAbove); else takes it away from there.
    void placeWholeMessage();

    /// The volume pop-up: opened by pointing at the volume button while the
    /// slider beside it is hidden; closed a moment after the pointer has
    /// left both, or at once when the slider shows again.
    void showVolumePopup();
    void sayVolumeAgain();
    void placeVolumePopup();
    void hideVolumePopup();
    bool pointerOnVolume() const;

    QToolButton *addButton(const QString &objectName, const QString &toolTip);
    /// The place the seek bar's `ms` stands for: the file's whole length at
    /// the bar's right end, else the milliseconds (see setDuration()).
    double seekBarSeconds(int ms) const;
    void updateTime();
    void updateVolumeIcon();
    void updateInfo();

    struct Message
    {
        enum Kind { Note, Volume, Film, Failure };
        Kind kind = Note;
        QString text;             // empty: none
        QString name;             // the file name in it, shortened first
        QString shortText;        // shown in its place where it doesn't fit
        QString path;             // a Failure's file
        int ms = 0;               // how long it shows
        QDeadlineTimer until {};  // when it ends; Forever: it waits for a Failure, not shown yet
        bool underUndo = false;   // it waits for an Undo offer (showUndoUntil())
    };
    void say(Message message, SayWhen when);
    /// Ends the message showing: the next one waiting shows.
    void clearMessage();
    /// Ends those that `which` picks, showing or waiting.
    template<typename Which>
    void endMessages(Which which);

    SeekSlider *m_seek;
    QToolButton *m_previous;
    QToolButton *m_playPause;
    QToolButton *m_next;
    QToolButton *m_mute;
    JumpSlider *m_volume;
    QWidget *m_volumePopup = nullptr;      // a sibling of the bar, over the video
    JumpSlider *m_popupVolume = nullptr;   // the upright slider in it
    QTimer *m_popupCloseTimer = nullptr;
    // The pointer was seen away from the volume (by a Leave, or by the close
    // timer's own look): the pop-up closes at the timer's next timeout, so
    // it always gets the full close delay to come back first.
    bool m_popupPointerAway = false;
    QLabel *m_time;
    QLabel *m_message;
    QLabel *m_wholeMessage;     // a sibling of the bar, over the video
    bool m_messageAbove = false;   // the message shows there, not in the bar
    QLabel *m_nowPlaying;
    QToolButton *m_undo;
    QString m_nowPlayingText;
    QString m_nowPlayingName;   // the file name within it
    QToolButton *m_fit;
    QToolButton *m_playlist;
    QToolButton *m_fullscreen;
    QHBoxLayout *m_buttons = nullptr;
    QSpacerItem *m_gapAfterNext = nullptr;   // before mute and volume
    QSpacerItem *m_gapAfterVolume = nullptr; // before the time
    QSpacerItem *m_gapAfterTime = nullptr;
    QTimer *m_messageTimer;
    QTimer *m_undoTimer;
    Message m_shown;            // the short message, while it shows
    // Longer ones that briefer ones interrupted, and what waits for a
    // Failure to be read: the last one shows next.
    QList<Message> m_waiting;
    QString m_undoText;         // the Undo offer's message, while offered
    QElapsedTimer m_undoPressed;   // the Undo button's last press taken
    int m_messageRoom = 0;      // room made for the message showing:
    QString m_messageFitted;    // that one, as fitControlsToWidth() last saw it
    int m_labelNeed = 0;        // readableRoom() of what plays, for:
    QString m_labelNeedText;
    QString m_labelNeedName;
    QFont m_labelNeedFont;
    double m_duration = 0.0;
    double m_position = 0.0;
    bool m_seekable = true;
    bool m_clockRuns = true;
    bool m_atEnd = false;         // setAtEnd()
    bool m_seekDragged = false;   // the handle moved since it was grabbed
    double m_volumeLevel = 100.0;
    bool m_muted = false;
};
