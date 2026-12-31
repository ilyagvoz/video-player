#include "ControlBar.h"

#include "playlist/PlainToolTip.h"
#include "ui/Accessibility.h"
#include "ui/Icons.h"
#include "ui/JumpSlider.h"
#include "ui/SeekSlider.h"
#include "ui/UiTiming.h"

#include <QApplication>
#include <QCursor>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr int kGapAfterNext = 10;
constexpr int kGapAfterVolume = 10;
constexpr int kGapAfterTime = 8;
// A message takes the room that the row leaves it, in the place of what
// plays, and nothing moves for it while the volume slider shows. Where even
// the slider has no room, the bar makes up to this much room for a message by
// hiding its least needed controls for that moment (the time first), so a
// message still reads in a very narrow window (fitControlsToWidth).
constexpr int kMessageRoom = 260;
// The volume slider's width; held on a bar narrowed under the hand, it
// shrinks to the room left, down to this (fitControlsToWidth).
constexpr int kVolumeWidth = 84;
constexpr int kHeldVolumeMinWidth = 48;
// The volume pop-up of a narrow window: its height (less in a window too low
// for it), and how long it stays after the pointer has left it, so a path
// from the button that strays a little doesn't close it.
constexpr int kPopupHeight = 132;
constexpr int kPopupMinHeight = 56;
constexpr int kPopupCloseMs = 400;
// A message above the bar: its widest, the distance to the window's sides and
// to the seek bar, and the room round its text.
constexpr int kWholeMessageWidth = 640;
constexpr int kWholeMessageGap = 6;
constexpr QMargins kWholeMessagePadding(10, 6, 10, 6);

QString shortcutText(const QString &key)
{
    return QKeySequence(key).toString(QKeySequence::NativeText);
}

// The whole of what `label` may have to cut short, as its tooltip. A screen
// reader reads the tooltip out as what describes the label: where that had
// to be written as HTML (plainToolTip()), it is given the text itself.
void showWhole(QLabel *label, const QString &text)
{
    const QString tip = plainToolTip(text);
    label->setToolTip(tip);
    const QString spoken = tip == text ? QString() : text;
    if (label->accessibleDescription() != spoken)
        label->setAccessibleDescription(spoken);
}

} // namespace

ControlBar::ControlBar(QWidget *parent)
    : QWidget(parent)
    , m_seek(new SeekSlider(this))
    , m_volume(new JumpSlider(this))
    , m_time(new QLabel(this))
    , m_message(new QLabel(this))
    , m_wholeMessage(new QLabel(parent ? parent : this))
    , m_nowPlaying(new QLabel(this))
    , m_messageTimer(new QTimer(this))
    , m_undoTimer(new QTimer(this))
{
    setObjectName(QStringLiteral("ControlBar"));
    setAttribute(Qt::WA_StyledBackground);   // paints the stylesheet's gradient

    // Past its first 3 seconds Previous starts the file again, as in most
    // players: say so, or the first press looks like it did nothing.
    m_previous = addButton(QStringLiteral("PreviousButton"),
                           tr("Back to the start, or the previous file (%1)").arg(shortcutText("B")));
    m_playPause = addButton(QStringLiteral("PlayPauseButton"), tr("Play/Pause (%1)").arg(shortcutText("Space")));
    m_next = addButton(QStringLiteral("NextButton"), tr("Next (%1)").arg(shortcutText("N")));
    m_mute = addButton(QStringLiteral("MuteButton"), tr("Mute (%1)").arg(shortcutText("M")));
    m_fit = addButton(QStringLiteral("FitButton"), tr("Fit window to video (%1)").arg(shortcutText("W")));
    m_playlist = addButton(QStringLiteral("PlaylistButton"), tr("Playlist (%1)").arg(shortcutText("P")));
    m_fullscreen = addButton(QStringLiteral("FullscreenButton"), tr("Fullscreen (%1)").arg(shortcutText("F")));
    m_undo = addButton(QStringLiteral("UndoButton"), tr("Undo (%1)").arg(QKeySequence(QKeySequence::Undo).toString(QKeySequence::NativeText)));
    m_undo->setText(tr("Undo"));
    // What a screen reader says for each (an icon has no words); the tooltip
    // with its key is read as the description. Play/Pause, Mute and
    // Fullscreen say what a press does now (setPaused(), ...).
    m_previous->setAccessibleName(tr("Previous"));
    m_next->setAccessibleName(tr("Next"));
    m_playlist->setAccessibleName(tr("Playlist"));
    m_undo->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_undo->hide();

    m_previous->setIcon(vpIcon(QStringLiteral("previous"), QStyle::SP_MediaSkipBackward));
    m_next->setIcon(vpIcon(QStringLiteral("next"), QStyle::SP_MediaSkipForward));
    m_fit->setIcon(vpIcon(QStringLiteral("fit"), QStyle::SP_TitleBarNormalButton));
    // A word beside the icon: Fit is one of the player's two main features,
    // and an icon alone did not say what it does.
    m_fit->setText(tr("Fit"));
    m_fit->setAccessibleName(tr("Fit window to video"));
    m_fit->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_playlist->setIcon(vpIcon(QStringLiteral("playlist"), QStyle::SP_FileDialogListView));
    m_playlist->setCheckable(true);

    connect(m_playPause, &QToolButton::clicked, this, &ControlBar::playPauseClicked);
    connect(m_previous, &QToolButton::clicked, this, &ControlBar::previousClicked);
    connect(m_next, &QToolButton::clicked, this, &ControlBar::nextClicked);
    connect(m_mute, &QToolButton::clicked, this, &ControlBar::muteClicked);
    connect(m_fit, &QToolButton::clicked, this, &ControlBar::fitClicked);
    // The window decides whether the panel is open; keep the button in step
    // with it rather than with the click.
    connect(m_playlist, &QToolButton::clicked, this, [this] {
        m_playlist->setChecked(!m_playlist->isChecked());
        emit playlistClicked();
    });
    connect(m_fullscreen, &QToolButton::clicked, this, &ControlBar::fullscreenClicked);
    connect(m_undo, &QToolButton::clicked, this, [this] {
        // One press, one Undo: the second click of a double click lands
        // on the offer shown in the first one's place (a playlist cleared
        // before a Fit whose Undo was the first click), and would undo that
        // too.
        if (m_undoPressed.isValid() && m_undoPressed.elapsed() < QApplication::doubleClickInterval())
            return;
        m_undoPressed.start();
        hideUndo();
        emit undoClicked();
    });

    // Seek bar: drag scrubs with fast seeks, letting go lands exactly.
    m_seek->setObjectName(QStringLiteral("SeekSlider"));
    m_seek->setAccessibleName(tr("Position"));
    access::makeKeyboardSlider(m_seek, false);   // Left and Right seek anyway
    // A click beside the handle seeks once, on the press; letting go seeks
    // again only if the handle was dragged (a second exact seek to the same
    // place would decode it all over again), or is at the end: held, the
    // file stays there, and only let go does a seek to the end end it.
    connect(m_seek, &SeekSlider::holdBegins, this, [this] { emit seekBarHeld(true); });
    connect(m_seek, &QSlider::sliderPressed, this, [this] { m_seekDragged = false; });
    connect(m_seek, &QSlider::sliderMoved, this, [this](int ms) {
        m_seekDragged = true;
        m_position = seekBarSeconds(ms);
        updateTime();
        emit seekRequested(m_position, false);
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] {
        emit seekBarHeld(false);
        const bool atTheEnd = m_seek->maximum() > 0 && m_seek->sliderPosition() == m_seek->maximum();
        if (m_seekDragged || atTheEnd)
            emit seekRequested(seekBarSeconds(m_seek->sliderPosition()), true);
        m_seekDragged = false;
    });
    connect(m_seek, &SeekSlider::wheelSteps, this, &ControlBar::seekStepsRequested);
    connect(m_seek, &QSlider::actionTriggered, this, [this](int action) {
        // A click beside the handle (SeekSlider moves it there first), a key
        // on the focused bar (Home, End, Page Up, Page Down), or a screen
        // reader setting its value: the handle is where it is to go.
        // (On a Mac JumpSlider holds a click itself, so it moves the handle
        // once, as elsewhere: macOS's style no longer jumps it again.)
        if (action != QAbstractSlider::SliderNoAction && !m_seek->isSliderDown())
            emit seekRequested(seekBarSeconds(m_seek->sliderPosition()), true);
    });

    m_volume->setObjectName(QStringLiteral("VolumeSlider"));
    m_volume->setAccessibleName(tr("Volume"));
    access::makeKeyboardSlider(m_volume, true);
    m_volume->setRange(0, 100);
    m_volume->setSingleStep(5);
    m_volume->setPageStep(10);
    m_volume->setFixedWidth(kVolumeWidth);
    // A click jumps to the clicked level, like the seek bar (JumpSlider).
    connect(m_volume, &QSlider::valueChanged, this, [this](int value) {
        emit volumeRequested(value);
    });
    // Held, the slider stays through a message that leaves it no room
    // (fitControlsToWidth); let go, the row makes room as it would have.
    connect(m_volume, &QSlider::sliderReleased, this, [this] {
        fitControlsToWidth();
        updateInfo();
    });

    // The volume pop-up, for a window too narrow for the slider: the same
    // slider, upright, above the volume button. A sibling of the bar, so it
    // can rise above it over the video (a child would be cut off at the
    // bar's top edge).
    auto *popup = new QFrame(parentWidget() ? parentWidget() : this);
    m_volumePopup = popup;
    popup->setObjectName(QStringLiteral("VolumePopup"));
    popup->setAttribute(Qt::WA_StyledBackground);
    popup->hide();
    m_popupVolume = new JumpSlider(Qt::Vertical, popup);
    m_popupVolume->setObjectName(QStringLiteral("VolumePopupSlider"));
    m_popupVolume->setAccessibleName(tr("Volume"));
    // Shown only while pointed at: the Up and Down keys do its job.
    m_popupVolume->setFocusPolicy(Qt::NoFocus);
    m_popupVolume->setRange(0, 100);
    m_popupVolume->setSingleStep(5);
    m_popupVolume->setPageStep(10);
    m_popupVolume->setMinimumHeight(kPopupMinHeight - 20);
    auto *popupLayout = new QVBoxLayout(popup);
    popupLayout->setContentsMargins(4, 10, 4, 10);
    popupLayout->addWidget(m_popupVolume, 1, Qt::AlignHCenter);
    connect(m_popupVolume, &QSlider::valueChanged, this, [this](int value) {
        emit volumeRequested(value);
    });
    m_popupCloseTimer = new QTimer(this);
    m_popupCloseTimer->setSingleShot(true);
    m_popupCloseTimer->setInterval(kPopupCloseMs);
    // Checked again and again while it is open, not only on a Leave event:
    // one may never come (on macOS while another app is in front). The
    // pointer gets the whole delay to come back however its leaving is
    // seen: the first look that finds it away waits one more round. That
    // look can come before the Leave event, which restarts the timer (a
    // busy app reads the system's events late), and closing there cut the
    // delay to anything from 0 to 0.4 s.
    connect(m_popupCloseTimer, &QTimer::timeout, this, [this] {
        if (m_popupVolume->isSliderDown()) {
            m_popupPointerAway = false;   // being dragged: never closed under the pointer
            m_popupCloseTimer->start();
        } else if (m_volume->isVisibleTo(this)) {
            hideVolumePopup();            // the slider has room in the bar again
        } else if (pointerOnVolume()) {
            m_popupPointerAway = false;   // still in use
            m_popupCloseTimer->start();
        } else if (!m_popupPointerAway) {
            m_popupPointerAway = true;    // just seen away: its full delay to come back
            m_popupCloseTimer->start();
        } else {
            hideVolumePopup();
        }
    });
    popup->installEventFilter(this);
    m_mute->installEventFilter(this);   // opens the pop-up when pointed at
    // Let go of the handle outside the pop-up: it closes once the pointer
    // is away.
    connect(m_popupVolume, &QSlider::sliderReleased, m_popupCloseTimer, qOverload<>(&QTimer::start));

    m_time->setObjectName(QStringLiteral("TimeLabel"));
    m_time->setTextFormat(Qt::PlainText);
    // Room for "h:mm:ss / h:mm:ss" from the start, so the buttons never move
    // when a long file loads.
    m_time->setMinimumWidth(m_time->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00 / 00:00:00")) + 12);

    m_message->setObjectName(QStringLiteral("MessageLabel"));
    // Long messages must never widen the window: let the label be clipped.
    m_message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_message->setTextFormat(Qt::PlainText);
    m_message->hide();
    m_messageTimer->setSingleShot(true);
    connect(m_messageTimer, &QTimer::timeout, this, &ControlBar::clearMessage);
    m_message->installEventFilter(this);   // fits the message on resize
    m_wholeMessage->setObjectName(QStringLiteral("WholeMessageLabel"));
    m_wholeMessage->setTextFormat(Qt::PlainText);
    m_wholeMessage->setWordWrap(true);
    m_wholeMessage->setContentsMargins(kWholeMessagePadding);
    m_wholeMessage->setIndent(0);   // its border would bring one
    m_wholeMessage->setAttribute(Qt::WA_TransparentForMouseEvents);   // a click there is one on the video
    m_wholeMessage->hide();
    m_undoTimer->setSingleShot(true);
    connect(m_undoTimer, &QTimer::timeout, this, [this] {
        hideUndo();
        emit undoExpired();
    });

    m_nowPlaying->setObjectName(QStringLiteral("NowPlayingLabel"));
    m_nowPlaying->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_nowPlaying->setTextFormat(Qt::PlainText);
    m_nowPlaying->installEventFilter(this);   // elides the name on resize

    auto *buttons = m_buttons = new QHBoxLayout;
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(2);
    buttons->addWidget(m_previous);
    buttons->addWidget(m_playPause);
    buttons->addWidget(m_next);
    // Gaps between the groups; they close up when a narrow window hides the
    // group beside them (fitControlsToWidth).
    m_gapAfterNext = new QSpacerItem(kGapAfterNext, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    m_gapAfterVolume = new QSpacerItem(kGapAfterVolume, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    m_gapAfterTime = new QSpacerItem(kGapAfterTime, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    buttons->addItem(m_gapAfterNext);
    buttons->addWidget(m_mute);
    buttons->addWidget(m_volume);
    buttons->addItem(m_gapAfterVolume);
    buttons->addWidget(m_time);
    buttons->addItem(m_gapAfterTime);
    buttons->addWidget(m_nowPlaying, 1);
    buttons->addWidget(m_message, 1);
    buttons->addWidget(m_undo);
    buttons->addWidget(m_fit);
    buttons->addWidget(m_playlist);
    buttons->addWidget(m_fullscreen);

    auto *layout = new QVBoxLayout(this);
    // The top margin is the transparent part of the gradient, so the bar
    // reads on bright video.
    layout->setContentsMargins(12, 26, 12, 8);
    layout->setSpacing(2);
    layout->addWidget(m_seek);
    layout->addLayout(buttons);

    setPaused(true);
    setMuted(false);
    setVolume(100);
    setHasNext(false);
    setHasPrevious(false);
    setFitEnabled(false);
    setFullscreen(false);
    updateTime();
}

QToolButton *ControlBar::addButton(const QString &objectName, const QString &toolTip)
{
    auto *button = new QToolButton(this);
    button->setObjectName(objectName);
    button->setToolTip(toolTip);
    access::makeKeyboardButton(button);
    button->setAutoRaise(true);
    button->setIconSize(QSize(24, 24));
    return button;
}

void ControlBar::setPaused(bool paused)
{
    m_playPause->setIcon(paused ? vpIcon(QStringLiteral("play"), QStyle::SP_MediaPlay)
                                : vpIcon(QStringLiteral("pause"), QStyle::SP_MediaPause));
    m_playPause->setProperty("paused", paused);
    m_playPause->setAccessibleName(paused ? tr("Play") : tr("Pause"));
}

void ControlBar::setDuration(double seconds)
{
    m_duration = std::isfinite(seconds) && seconds > 0 ? seconds : 0.0;
    // Milliseconds; an int holds ~596 hours.
    const int maxMs = int(std::min(m_duration * 1000.0, 2.0e9));
    m_seek->setRange(0, maxMs);
    m_seek->setEnabled(maxMs > 0);
    updateTime();
}

double ControlBar::seekBarSeconds(int ms) const
{
    // The bar counts whole milliseconds, and most films don't last a whole
    // number of them (211 frames at 30 a second last 7.0333 s): its right
    // end, 7033, would ask for a place just short of the end. Paused there,
    // or held on the last frame once the list has played, mpv stops on the
    // last frame without calling it the end, and the list would no longer
    // count as finished (tst_window seekBarToTheEndFinishesTheList).
    if (m_duration > 0 && ms >= m_seek->maximum())
        return m_duration;
    return ms / 1000.0;
}

void ControlBar::setPosition(double seconds)
{
    if (m_seek->isSliderDown())
        return;   // the user is scrubbing: don't fight the pointer
    m_position = std::isfinite(seconds) && seconds > 0 ? seconds : 0.0;
    const QSignalBlocker block(m_seek);
    // At the end, all of the bar: mpv's last frame starts short of the
    // length, by as much as a frame lasts (a tenth of a 0.4-s sound's bar).
    m_seek->setValue(m_atEnd ? m_seek->maximum() : int(std::min(m_position * 1000.0, 2.0e9)));
    updateTime();
}

void ControlBar::setAtEnd(bool atEnd)
{
    if (atEnd == m_atEnd)
        return;
    m_atEnd = atEnd;
    if (!m_seek->isSliderDown()) {
        const QSignalBlocker block(m_seek);
        m_seek->setValue(m_atEnd ? m_seek->maximum() : int(std::min(m_position * 1000.0, 2.0e9)));
    }
    updateTime();
}

void ControlBar::setSeekable(bool seekable, bool clockRuns)
{
    m_seekable = seekable;
    m_clockRuns = clockRuns;
    m_seek->setSeekable(seekable);
    updateTime();
}

void ControlBar::setVolume(double volume)
{
    m_volumeLevel = volume;
    sayVolumeAgain();
    for (JumpSlider *slider : {m_volume, m_popupVolume}) {
        if (!slider->isSliderDown()) {
            const QSignalBlocker block(slider);
            slider->setValue(int(std::lround(volume)));
        }
        slider->setToolTip(tr("Volume: %1 %").arg(std::lround(volume)));
    }
    updateVolumeIcon();
}

void ControlBar::setMuted(bool muted)
{
    m_muted = muted;
    sayVolumeAgain();
    updateVolumeIcon();
}

void ControlBar::sayVolumeAgain()
{
    // A volume message still showing says the level as it is now, not as it
    // was: dragging or clicking the slider right after M or Ctrl+Up left
    // "Muted" or "Volume 75 %" on the bar while the sound played at 20 %
    // (the Windows walk of 16 December). It keeps the time it has left.
    const int level = int(std::lround(m_volumeLevel));
    const QString text = m_muted ? tr("Muted") : tr("Volume %1 %").arg(level);
    const QString shortText = m_muted ? tr("Muted") : tr("%1 %").arg(level);
    for (Message &waiting : m_waiting) {
        if (waiting.kind == Message::Volume) {
            waiting.text = text;
            waiting.shortText = shortText;
        }
    }
    if (m_shown.kind == Message::Volume) {
        m_shown.text = text;
        m_shown.shortText = shortText;
        updateInfo();
    }
}

void ControlBar::updateVolumeIcon()
{
    if (m_muted || m_volumeLevel <= 0)
        m_mute->setIcon(vpIcon(QStringLiteral("volume-muted"), QStyle::SP_MediaVolumeMuted));
    else if (m_volumeLevel < 50)
        m_mute->setIcon(vpIcon(QStringLiteral("volume-low"), QStyle::SP_MediaVolume));
    else
        m_mute->setIcon(vpIcon(QStringLiteral("volume-high"), QStyle::SP_MediaVolume));
    m_mute->setToolTip(m_muted ? tr("Unmute (%1)").arg(shortcutText("M"))
                               : tr("Mute (%1)").arg(shortcutText("M")));
    m_mute->setAccessibleName(m_muted ? tr("Unmute") : tr("Mute"));
}

void ControlBar::setHasNext(bool hasNext)
{
    m_next->setEnabled(hasNext);
}

void ControlBar::setHasPrevious(bool hasPrevious)
{
    m_previous->setEnabled(hasPrevious);
}

void ControlBar::setFitEnabled(bool enabled)
{
    m_fit->setEnabled(enabled);
}

void ControlBar::setPlaylistVisible(bool visible)
{
    m_playlist->setChecked(visible);
}

void ControlBar::setFullscreen(bool fullscreen)
{
    m_fullscreen->setIcon(fullscreen ? vpIcon(QStringLiteral("fullscreen-exit"), QStyle::SP_TitleBarNormalButton)
                                     : vpIcon(QStringLiteral("fullscreen"), QStyle::SP_TitleBarMaxButton));
    m_fullscreen->setToolTip(fullscreen ? tr("Leave fullscreen (%1)").arg(shortcutText("Esc"))
                                        : tr("Fullscreen (%1)").arg(shortcutText("F")));
    m_fullscreen->setAccessibleName(fullscreen ? tr("Leave fullscreen") : tr("Fullscreen"));
}

void ControlBar::showMessage(const QString &text, int ms, const QString &name, const QString &shortText, SayWhen when)
{
    say({Message::Note, text, name, shortText, {}, ms}, when);
}

void ControlBar::showFilmMessage(const QString &text, int ms, const QString &name, const QString &shortText, SayWhen when)
{
    say({Message::Film, text, name, shortText, {}, ms}, when);
}

void ControlBar::showFailure(const QString &path, const QString &text, const QString &name)
{
    say({Message::Failure, text, name, {}, path, kMessageMs}, SayWhen::AtOnce);
}

void ControlBar::showVolume(int level, bool muted)
{
    // Each with a short form (for "Muted", itself): where the slider has no
    // room, a volume message makes only the room of that.
    if (muted)
        say({Message::Volume, tr("Muted"), {}, tr("Muted"), {}, 1000}, SayWhen::AtOnce);
    else
        say({Message::Volume, tr("Volume %1 %").arg(level), {}, tr("%1 %").arg(level), {}, 1000}, SayWhen::AtOnce);
}

void ControlBar::say(Message message, SayWhen when)
{
    // A short message shows over an Undo offer without taking it away: the
    // Undo button stays, and its message comes back when this one ends.
    // A brief message (the volume) over a longer one (a file that can't be
    // played) doesn't cut it short: the longer one comes back for the rest
    // of its time.
    message.ms = uitiming::ms(message.ms);
    // (Not the timer's own word, which Qt may round up: a message said a
    // moment ago then counted as longer than this one, and came back.)
    const qint64 left = m_shown.until.remainingTime();
    m_waiting.removeIf([&message](const Message &waiting) { return waiting.text == message.text; });
    if (when == SayWhen::AfterFailure) {
        const auto failure = [](const Message &said) {
            return said.kind == Message::Failure && !said.until.hasExpired();
        };
        if (failure(m_shown) || std::any_of(m_waiting.cbegin(), m_waiting.cend(), failure)) {
            // Under that and all that waits already, for its whole time: also
            // under a longer message that the failure covers ("Left out
            // notes.txt"), whose time runs on meanwhile.
            message.until = QDeadlineTimer(QDeadlineTimer::Forever);
            m_waiting.prepend(message);
            return;
        }
    }
    // Those that would be over before this one.
    m_waiting.removeIf([&message](const Message &waiting) {
        return !waiting.until.isForever() && waiting.until.remainingTime() <= message.ms;
    });
    if (!m_shown.text.isEmpty() && m_shown.text != message.text && left > message.ms)
        m_waiting.append(m_shown);
    m_shown = std::move(message);
    m_shown.until.setRemainingTime(m_shown.ms);
    m_messageTimer->start(m_shown.ms);
    updateInfo();
    emit attentionNeeded();
}

int ControlBar::volumeMessageNeed() const
{
    // The most a volume message needs to read in its shortest form, at any
    // level: what the bar keeps beside the volume slider, so that changing
    // the volume never moves it (fitControlsToWidth).
    const QFontMetrics fm = m_message->fontMetrics();
    return std::max(fm.horizontalAdvance(tr("%1 %").arg(100)), fm.horizontalAdvance(tr("Muted")));
}

void ControlBar::endMessage(const QString &text)
{
    endMessages([&text](const Message &message) { return message.text == text; });
}

void ControlBar::endFilmMessages()
{
    endMessages([](const Message &message) { return message.kind == Message::Film; });
}

void ControlBar::endFailure(const QString &path)
{
    endMessages([&path](const Message &message) { return message.kind == Message::Failure && message.path == path; });
}

void ControlBar::endAllMessages()
{
    m_waiting.clear();
    clearMessage();
}

template<typename Which>
void ControlBar::endMessages(Which which)
{
    // Those waiting first: one would come back in place of the one showing.
    m_waiting.removeIf(which);
    if (!m_shown.text.isEmpty() && which(m_shown))
        clearMessage();
}

void ControlBar::showUndo(const QString &text, int ms)
{
    showUndoUntil(text, QDeadlineTimer(uitiming::ms(ms), Qt::PreciseTimer));
}

void ControlBar::showUndoUntil(const QString &text, QDeadlineTimer until)
{
    // The newest message: what shows makes way for it, and comes back once the
    // offer is over if it stands for longer, as under any message (say()).
    // So does what waits and hasn't shown yet (SayWhen::AfterFailure).
    const auto overBefore = [&until](const Message &message) {
        return !message.until.isForever() && message.until.remainingTime() <= until.remainingTime();
    };
    m_waiting.removeIf(overBefore);
    if (!m_shown.text.isEmpty() && !overBefore(m_shown))
        m_waiting.append(m_shown);
    for (Message &waiting : m_waiting)
        waiting.underUndo = true;
    m_messageTimer->stop();
    m_shown = {};
    m_undoText = text;
    m_undoTimer->start(static_cast<int>(std::max<qint64>(1, until.remainingTime())));
    updateInfo();
    emit attentionNeeded();
}

void ControlBar::hideUndo()
{
    if (m_undoText.isEmpty())
        return;
    m_undoTimer->stop();
    m_undoText.clear();
    for (Message &waiting : m_waiting)
        waiting.underUndo = false;
    if (m_shown.text.isEmpty())
        clearMessage();   // what waited under it shows
    else
        updateInfo();
}

bool ControlBar::isUndoShown() const
{
    return m_undo->isVisibleTo(this);
}

void ControlBar::clearMessage()
{
    m_messageTimer->stop();
    m_shown = {};
    // An Undo offer over those waiting comes back first.
    while (m_shown.text.isEmpty() && !m_waiting.isEmpty() && !m_waiting.last().underUndo) {
        Message next = m_waiting.takeLast();
        if (next.until.isForever())   // it hasn't shown yet
            next.until.setRemainingTime(next.ms);
        if (next.until.hasExpired())
            continue;
        m_shown = std::move(next);
        m_messageTimer->start(int(m_shown.until.remainingTime()));
    }
    updateInfo();
    // The bar may have faded meanwhile, under an Undo offer.
    if (!m_shown.text.isEmpty())
        emit attentionNeeded();
}

void ControlBar::setNowPlaying(const QString &text, const QString &name)
{
    m_nowPlayingText = text;
    m_nowPlayingName = name;
    showWhole(m_nowPlaying, text);
    // The room the label needs may have changed ("9 of 12" to "10 of 12",
    // or a list loaded into an empty window): weigh the volume slider
    // again now, not at the next resize.
    fitControlsToWidth();
    m_buttons->activate();
    updateInfo();
}

void ControlBar::updateInfo()
{
    // A message takes the spot of what plays while it shows; a short one
    // shows over the Undo offer's, which comes back after it.
    const bool shortMessage = !m_shown.text.isEmpty();
    const QString text = shortMessage ? m_shown.text : m_undoText;
    const QString name = shortMessage ? m_shown.name : QString();
    const bool message = !text.isEmpty();
    m_undo->setVisible(!m_undoText.isEmpty());
    showWhole(m_message, text);
    const QString shortText = shortMessage ? m_shown.shortText : QString();
    // Room for the message: what it needs, up to kMessageRoom. A message with
    // a short form asks only for that (the volume's: the time stays as long
    // as "75 %" fits beside it).
    const QString asked = shortText.isEmpty() ? text : shortText;
    const int room = message ? std::min(kMessageRoom, m_message->fontMetrics().horizontalAdvance(asked) + 4) : 0;
    const QString fitted = text + QChar(0x1f) + name + QChar(0x1f) + shortText;
    if (room != m_messageRoom || fitted != m_messageFitted) {
        m_messageRoom = room;
        m_messageFitted = fitted;
        fitControlsToWidth();   // it also says where the message shows (m_messageAbove)
    }
    // Above the bar, the message leaves the bar as it is, with what plays.
    m_message->setVisible(message && !m_messageAbove);
    m_nowPlaying->setVisible(!message || m_messageAbove);
    m_buttons->activate();   // the label gets its new width now
    placeWholeMessage();
    // A message with a short form ("75 %" for "Volume 75 %") shows that
    // where the whole doesn't fit: a cut one ("Volume 7…") would say a
    // wrong level. The tooltip has the whole of it.
    const int messageWidth = std::max(0, m_message->contentsRect().width());
    const bool useShort = !shortText.isEmpty() && messageWidth > 0
                          && m_message->fontMetrics().horizontalAdvance(text) > messageWidth;
    m_message->setText(useShort ? fitText(m_message->fontMetrics(), shortText, name, messageWidth)
                                : fitText(m_message->fontMetrics(), text, name, messageWidth));
    // "5 of 6 · name": the place in the list stays whole, the name shortens.
    // A label the row squeezed to nothing shows nothing (fitText() keeps
    // the whole text for a label not laid out yet).
    const int labelRoom = m_nowPlaying->contentsRect().width();
    m_nowPlaying->setText(labelRoom > 0 ? fitText(m_nowPlaying->fontMetrics(), m_nowPlayingText, m_nowPlayingName, labelRoom)
                                        : QString());
}

namespace {

// Letters shown, not counting the ellipsis.
qsizetype lettersIn(const QString &s)
{
    return s.size() - s.count(QChar(0x2026));
}

// Where the file name `name` stands in a message, -1 for nowhere. One at the
// end is that one ("5 of 6 · 6" has a "6" before it too).
qsizetype placeOfName(const QString &text, const QString &name)
{
    return name.isEmpty()         ? -1
           : text.endsWith(name) ? text.size() - name.size()
                                 : text.indexOf(name);
}

} // namespace

bool ControlBar::messageFits(int room) const
{
    const QFontMetrics fm = m_message->fontMetrics();
    if (!m_shown.shortText.isEmpty() && fm.horizontalAdvance(m_shown.shortText) <= room)
        return true;
    const QString &text = m_shown.text.isEmpty() ? m_undoText : m_shown.text;
    if (fm.horizontalAdvance(text) <= room)
        return true;
    const qsizetype at = placeOfName(text, m_shown.name);
    if (at < 0 || room <= 0)
        return false;
    // Shortened, with nothing but the name cut, and a few letters of that left?
    const QString before = text.left(at);
    const QString after = text.mid(at + m_shown.name.size());
    const QString shown = fitText(fm, text, m_shown.name, room);
    return shown.startsWith(before) && shown.endsWith(after)
           && lettersIn(shown) - lettersIn(before) - lettersIn(after) >= std::min<qsizetype>(kNameLetters, lettersIn(m_shown.name));
}

void ControlBar::placeWholeMessage()
{
    if (!m_messageAbove) {
        m_wholeMessage->hide();
        return;
    }
    const QString &text = m_shown.text.isEmpty() ? m_undoText : m_shown.text;
    const QString &name = m_shown.name;
    const qsizetype at = placeOfName(text, name);
    m_wholeMessage->ensurePolished();   // its own font
    const QFontMetrics fm = m_wholeMessage->fontMetrics();
    const int around = kWholeMessagePadding.left() + kWholeMessagePadding.right() + 2;   // and its border
    const int widest = std::min(kWholeMessageWidth, width() - 2 * kWholeMessageGap);
    // Over the top of the bar, which is empty.
    const int bottom = y() + layout()->contentsMargins().top() - kWholeMessageGap;
    int wide = widest;
    int high = 0;
    // The words always show whole; a file name takes a line at most (one with
    // no spaces can't be broken), or less in a window too low for that.
    for (const int part : {1, 2, 4}) {
        QString shown = text;
        if (at >= 0) {
            const int room = (widest - around - fm.horizontalAdvance(QStringLiteral("M:"))) / part;
            shown.replace(at, name.size(), fm.elidedText(name, Qt::ElideMiddle, room));
        }
        m_wholeMessage->setText(shown);
        high = m_wholeMessage->heightForWidth(widest);
        // No wider than its lines (2: rounding).
        wide = fm.boundingRect(QRect(0, 0, widest - around, QWIDGETSIZE_MAX), Qt::TextWordWrap, shown).width() + around + 2;
        if (wide > widest || m_wholeMessage->heightForWidth(wide) != high)
            wide = widest;
        if (at < 0 || high <= bottom)
            break;
    }
    // In the lowest windows the longest one reaches down over the bar.
    m_wholeMessage->setGeometry(x() + (width() - wide) / 2, std::max(0, bottom - high), wide, high);
    m_wholeMessage->setVisible(isVisible());
    m_wholeMessage->raise();
    if (m_volumePopup->isVisible())
        m_volumePopup->raise();   // in use
}

QString ControlBar::fitText(const QFontMetrics &fm, const QString &text, const QString &name, int room)
{
    // Before the first layout the label has no width yet: the resize that
    // follows fits the text.
    if (room <= 0 || fm.horizontalAdvance(text) <= room)
        return text;
    // elidedText() never shortens a text of one character (a file named "a").
    if (text.size() == 1)
        return QString();
    // Too little room for even a few letters ("…", "3 o…") says nothing,
    // and "3 o…" can mislead: show nothing then; the tooltip has it all
    // (the review of the third first-use walk).
    const qsizetype fewest = std::min<qsizetype>(kNameLetters, lettersIn(text));
    const auto readable = [fewest](const QString &shown) {
        return lettersIn(shown) >= fewest ? shown : QString();
    };
    // Text about a file ("Added <name> to the playlist", "5 of 6 · <name>")
    // keeps its words whole and shortens the name in the middle, so it
    // still reads as a sentence and the extension shows; the tooltip has it
    // all.
    const qsizetype at = placeOfName(text, name);
    if (at >= 0) {
        const QString before = text.left(at);
        const QString after = text.mid(at + name.size());
        const int rest = fm.horizontalAdvance(before) + fm.horizontalAdvance(after);
        QString shortName = fm.elidedText(name, Qt::ElideMiddle, room - rest);
        // The parts measured apart can come to a pixel or two less than
        // together (kerning across the joins, rounding; seen on macOS 26):
        // shorter, until the whole fits. With no room left the name goes: one
        // of one character comes back whole at any width, and waiting for it
        // to get shorter froze the window.
        for (int less = 1; lettersIn(shortName) > 0 && fm.horizontalAdvance(before + shortName + after) > room; ++less) {
            const int left = room - rest - less;
            shortName = left > 0 ? fm.elidedText(name, Qt::ElideMiddle, left) : QString();
        }
        if (lettersIn(shortName) >= kNameLetters)
            return before + shortName + after;
        // "3 of 8 · E…4" says nothing of the file (the first-use walk of
        // 7 December): the place in the list alone, "3 of 8", reads better.
        // A place that doesn't fit whole shows not at all: "148 of 12…"
        // would give a wrong number.
        const QString dot = QStringLiteral(" · ");
        if (after.isEmpty() && before.endsWith(dot)) {
            const QString place = before.chopped(dot.size());
            return fm.horizontalAdvance(place) <= room ? place : QString();
        }
        // Elsewhere at least a letter or two of the name besides the ellipsis.
        if (shortName.size() >= 3)
            return readable(before + shortName + after);
    }
    return readable(fm.elidedText(text, Qt::ElideRight, room));
}

int ControlBar::readableRoom(const QFontMetrics &fm, const QString &text, const QString &name)
{
    if (text.isEmpty())
        return 0;
    // The narrowest room at which fitText() shows something. Its rules
    // decide, so the two never disagree; a few dozen short measurements.
    const int whole = fm.horizontalAdvance(text);
    for (int room = 1; room < whole; ++room) {
        if (!fitText(fm, text, name, room).isEmpty())
            return room;
    }
    return whole;
}

bool ControlBar::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == m_nowPlaying || watched == m_message) && event->type() == QEvent::Resize)
        updateInfo();
    if (watched == m_mute || watched == m_volumePopup) {
        switch (event->type()) {
        case QEvent::Enter:
            if (watched == m_mute && !m_volume->isVisibleTo(this))
                showVolumePopup();
            // Back on the pop-up: an earlier leaving no longer counts. With
            // the mark left set, the next leaving got only what was left of
            // that one's delay when its own Leave came late.
            else if (watched == m_volumePopup)
                m_popupPointerAway = false;
            break;
        case QEvent::Leave:
            if (m_volumePopup->isVisible()) {
                m_popupPointerAway = true;
                m_popupCloseTimer->start();
            }
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ControlBar::showVolumePopup()
{
    if (!isVisible() || m_volume->isVisibleTo(this))
        return;
    placeVolumePopup();
    m_volumePopup->show();
    m_volumePopup->raise();
    m_popupPointerAway = false;
    m_popupCloseTimer->start();
}

void ControlBar::placeVolumePopup()
{
    QWidget *area = m_volumePopup->parentWidget();
    // Centred over the volume button, its bottom on the button's top, inside
    // the window; lower in a window too low for all of it.
    const QPoint buttonTop = m_mute->mapTo(area, QPoint(m_mute->width() / 2, 0));
    const int width = std::max(m_mute->width(), m_volumePopup->minimumSizeHint().width());
    const int height = std::clamp(buttonTop.y(), std::min(kPopupMinHeight, kPopupHeight), kPopupHeight);
    const int x = std::clamp(buttonTop.x() - width / 2, 0, std::max(0, area->width() - width));
    const int y = std::max(0, buttonTop.y() - height);
    m_volumePopup->setGeometry(x, y, width, height);
}

void ControlBar::hideVolumePopup()
{
    m_popupCloseTimer->stop();
    m_popupPointerAway = false;
    m_volumePopup->hide();
}

bool ControlBar::isVolumePopupShown() const
{
    return m_volumePopup->isVisible();
}

bool ControlBar::pointerOnVolume() const
{
    const QPoint global = QCursor::pos();
    return m_volumePopup->rect().contains(m_volumePopup->mapFromGlobal(global))
           || m_mute->rect().contains(m_mute->mapFromGlobal(global));
}

QString ControlBar::message() const
{
    return m_shown.text.isEmpty() ? m_undoText : m_shown.text;
}

QString ControlBar::shownMessage() const
{
    if (m_messageAbove)
        return m_wholeMessage->text();
    return m_message->isVisibleTo(this) ? m_message->text() : QString();
}

bool ControlBar::isInteracting() const
{
    return m_seek->isSliderDown() || m_volume->isSliderDown() || m_volumePopup->isVisible() || hasKeyboardFocus();
}

bool ControlBar::hasKeyboardFocus() const
{
    // Only Tab focuses the bar's controls (ui/Accessibility.h).
    return isAncestorOf(QApplication::focusWidget());
}

QList<QWidget *> ControlBar::tabOrder() const
{
    // As they read: the seek bar above, then the row from left to right.
    return {m_seek, m_previous, m_playPause, m_next, m_mute, m_volume, m_undo, m_fit, m_playlist, m_fullscreen};
}

void ControlBar::mousePressEvent(QMouseEvent *event)
{
    event->accept();   // a click on the bar's background is not a click on the video
}

void ControlBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    event->accept();
}

void ControlBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    fitControlsToWidth();
    if (!message().isEmpty())
        updateInfo();   // it may have, or lack, the room now
}

void ControlBar::moveEvent(QMoveEvent *event)
{
    QWidget::moveEvent(event);
    if (m_volumePopup->isVisible())
        placeVolumePopup();
    placeWholeMessage();
}

void ControlBar::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    placeWholeMessage();
}

void ControlBar::hideEvent(QHideEvent *event)
{
    m_wholeMessage->hide();
    hideVolumePopup();   // the controls faded out, or went with fullscreen
    QWidget::hideEvent(event);
}

int ControlBar::essentialWidth() const
{
    // What the button row needs with every optional control hidden (and so
    // the gaps beside them closed): the never-hidden buttons and the row's
    // spacing between them (counted generously, so never too small).
    const QList<const QWidget *> optional = {m_volume, m_time, m_fit, m_playlist, m_fullscreen};
    int row = 0;
    int items = 0;
    for (int i = 0; i < m_buttons->count(); ++i) {
        QLayoutItem *item = m_buttons->itemAt(i);
        if (item->spacerItem() || (item->widget() && optional.contains(item->widget())))
            continue;
        // Previous and next count also while a held volume slider has them
        // aside (fitControlsToWidth): the window keeps their room.
        QWidget *w = item->widget();
        if ((w == m_previous || w == m_next) && w->isHidden())
            row += w->sizeHint().expandedTo(w->minimumSize()).boundedTo(w->maximumSize()).width();
        else
            row += item->minimumSize().width();
        ++items;
    }
    row += std::max(0, items - 1) * std::max(0, m_buttons->spacing()) + kGapAfterNext;
    const QMargins m = layout()->contentsMargins();
    return std::max(row, m_seek->minimumSizeHint().width()) + m.left() + m.right();
}

void ControlBar::fitControlsToWidth()
{
    // Most needed first; the first one that doesn't fit is hidden with all
    // after it, so the order of what goes is always the same. A message
    // showing takes the place of what plays. Where the volume slider shows,
    // nothing else moves for the message, which takes the room left, its
    // file name shortened if need be (updateInfo). Where it doesn't, the
    // message counts as wanting m_messageRoom more, and the next controls
    // make way for its moment. A message whose words don't fit even so shows
    // above the bar instead (m_messageAbove), and nothing moves for it.
    // The slider always leaves room for a volume message
    // (volumeMessageNeed()), so changing the volume never hides it or moves
    // the time. (A message used to want m_messageRoom at every width:
    // changing the volume on a 660 px bar, a 960 px window with the
    // playlist open, hid the very slider in use, and the time moved into
    // its place; the walk of 15 December.)
    // The volume button is not among them: it always shows, and opens the
    // volume pop-up when the slider is hidden.
    const QList<QWidget *> optional = {m_fullscreen, m_playlist, m_fit, m_time, m_volume};
    // A held slider squeezed onto a narrow bar (at the end) is weighed at its
    // full width again, with previous and next back: the bar may have
    // widened, or the slider been let go.
    const bool held = m_volume->isSliderDown() && m_volume->isVisibleTo(this);
    m_volume->setFixedWidth(kVolumeWidth);
    m_previous->setVisible(true);
    m_next->setVisible(true);
    m_gapAfterNext->changeSize(kGapAfterNext, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
    const auto updateGaps = [this] {
        m_gapAfterVolume->changeSize(m_time->isVisibleTo(this) ? kGapAfterVolume : 0, 0,
                                     QSizePolicy::Fixed, QSizePolicy::Minimum);
        m_gapAfterTime->changeSize(m_time->isVisibleTo(this) ? kGapAfterTime : 0, 0,
                                   QSizePolicy::Fixed, QSizePolicy::Minimum);
        // A spacer's new size counts once the row that holds it is
        // invalidated (Qt does not do it for changeSize); the bar's own
        // layout then recomputes from the row on the next minimumSize().
        m_buttons->invalidate();
        layout()->invalidate();
    };
    // What plays outranks the volume slider (the Up and Down keys and the
    // mute button stand in for it): the slider shows only with room left for
    // the label to read ("2 of 5", or a few letters of a lone file's name).
    // At 590-620 px the slider used to fit and leave the label nothing.
    // A message takes the label's place, and its own room counts instead.
    // Measured once per text and font: resizing calls this often.
    const QFont font = m_nowPlaying->font();
    if (m_labelNeedFont != font || m_labelNeedText != m_nowPlayingText || m_labelNeedName != m_nowPlayingName) {
        m_labelNeedFont = font;
        m_labelNeedText = m_nowPlayingText;
        m_labelNeedName = m_nowPlayingName;
        m_labelNeed = readableRoom(m_nowPlaying->fontMetrics(), m_nowPlayingText, m_nowPlayingName);
    }
    // A control that stays is never hidden and shown again on the way:
    // hiding the volume slider let go of the pointer, so a message or a new
    // file's label arriving mid-drag ended the drag where it was. So, from
    // what shows now: the last shown goes while the row is too wide, then
    // the next one comes while it fits (each fits, or doesn't, the same
    // with fewer or more shown before it, so the outcome is the same as
    // trying them all from none).
    // While the volume slider is dragged it is the most needed: it stays,
    // and the others make room for a message around it; let go, the row is
    // fitted again (in the constructor).
    QList<QWidget *> order = optional;
    if (held)
        order.move(order.indexOf(m_volume), 0);
    // The room asked beside the controls: for the slider, what the label
    // needs to read, and a volume message; then, without the slider, a
    // message's whole (below). (With a message, what plays still counts: a
    // message never brings a control that wasn't there without it.)
    const int sliderNeed = std::max(m_labelNeed, volumeMessageNeed());
    int messageRoom = 0;
    const auto fits = [&](QWidget *w) {
        const int extra = messageRoom > 0 ? messageRoom : (w == m_volume ? sliderNeed : 0);
        return layout()->minimumSize().width() + extra <= width();
    };
    // What shows is the first few, the rest hidden (a dragged slider let go
    // may leave a gap before it).
    qsizetype shown = 0;
    while (shown < order.size() && order.at(shown)->isVisibleTo(this))
        ++shown;
    for (qsizetype i = shown; i < order.size(); ++i)
        order.at(i)->setVisible(false);
    updateGaps();
    const qsizetype kept = order.first() == m_volume ? 1 : 0;   // a dragged slider
    while (shown > kept && !fits(order.at(shown - 1))) {
        order.at(--shown)->setVisible(false);
        updateGaps();
    }
    while (shown < order.size()) {
        QWidget *w = order.at(shown);
        w->setVisible(true);
        updateGaps();
        if (!fits(w)) {
            w->setVisible(false);
            updateGaps();
            break;
        }
        ++shown;
    }
    // What a message other than the volume's can have at the most: the room
    // left; where that is less than it asks, the slider's too, and, without a
    // slider, what the next controls can make. With less than its words need
    // it shows above the bar. (A stopped disk's broke off at "…doesn't
    // answ…" in half a 1920 px screen.) While the slider is dragged, only the
    // room left.
    const bool volumeSaid = m_shown.kind == Message::Volume;   // (none and an Undo offer aren't)
    const int roomLeft = width() - layout()->minimumSize().width();
    const bool sliderShows = m_volume->isVisibleTo(this);
    const bool sliderCanGo = kept == 0 && sliderShows && roomLeft < m_messageRoom;
    m_messageAbove = false;
    if (m_messageRoom > 0 && !volumeSaid) {
        const int most = sliderCanGo   ? roomLeft + kVolumeWidth
                         : sliderShows ? roomLeft
                                       : std::max(roomLeft, std::min(m_messageRoom, width() - essentialWidth()));
        m_messageAbove = !messageFits(most);
    }
    // In the bar it reads whole, or in its short form, where the slider's
    // room makes that possible: the slider makes way for it (the volume
    // button stays, and opens the volume pop-up), and comes back when it
    // ends. Nothing else moves for it: the time and the buttons stay (the
    // walk of 15 December). Not while the slider is dragged, nor for a
    // volume message, which the slider shows.
    bool sliderMadeWay = false;
    if (sliderCanGo && !volumeSaid && !m_messageAbove) {
        m_volume->setVisible(false);
        updateGaps();
        --shown;
        sliderMadeWay = true;
    }
    // No room for the slider beside the message: the message makes room by
    // hiding the next controls in the same order (the time first), never
    // showing one that wasn't. While the slider is dragged it stays, and
    // the others make room around it.
    if (m_messageRoom > 0 && !m_messageAbove && !sliderMadeWay && (!m_volume->isVisibleTo(this) || kept > 0)) {
        messageRoom = m_messageRoom;
        while (shown > kept && !fits(order.at(shown - 1))) {
            order.at(--shown)->setVisible(false);
            updateGaps();
        }
    }
    // Held, the slider stays whole and in use also on a bar that narrows
    // mid-drag (auto-fit to a narrow video, the playlist open):
    // it shrinks to the room left, and where even kHeldVolumeMinWidth
    // doesn't fit, previous and next step aside until it is let go (the
    // pointer is busy on the slider, and B and N still work). JumpSlider
    // goes on from the level it has, so the sound doesn't jump.
    if (held) {
        const auto over = [this] { return layout()->minimumSize().width() - width(); };
        if (kVolumeWidth - over() < kHeldVolumeMinWidth) {
            m_previous->setVisible(false);
            m_next->setVisible(false);
            m_gapAfterNext->changeSize(0, 0, QSizePolicy::Fixed, QSizePolicy::Minimum);
            updateGaps();
        }
        const int squeeze = std::clamp(over(), 0, kVolumeWidth - kHeldVolumeMinWidth);
        if (squeeze > 0) {
            m_volume->setFixedWidth(kVolumeWidth - squeeze);
            updateGaps();
        }
    }
    // The slider is back (a message ended, or the window widened): no
    // pop-up beside it, unless its slider is being dragged; it closes when
    // let go. Still hidden: the pop-up follows the button.
    if (m_volume->isVisibleTo(this) && !m_popupVolume->isSliderDown())
        hideVolumePopup();
    else if (m_volumePopup->isVisible())
        placeVolumePopup();
}

QString ControlBar::formatTime(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0)
        seconds = 0;
    const qint64 total = qint64(seconds);
    const qint64 h = total / 3600;
    const qint64 m = (total / 60) % 60;
    const qint64 s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

void ControlBar::updateTime()
{
    // Unknown, in a file that can't be seeked in: a length of 0 (raw video
    // streams, RealAudio), and the time played where the clock stands still.
    const QString unknown = QStringLiteral("\u2013:\u2013\u2013");
    // A length under a second reads as one: "0:00" said there was nothing.
    const double shownLength = m_duration > 0 && m_duration < 1 ? 1.0 : m_duration;
    // Whole seconds played, never more than the length shows; at the end
    // (setAtEnd()), all of it: "3:00 / 3:00", not "2:59 / 3:00".
    const double shownPlayed = m_atEnd && shownLength > 0 ? shownLength
                               : shownLength > 0      ? std::min(m_position, shownLength)
                                                      : m_position;
    const QString played = m_clockRuns ? formatTime(shownPlayed) : unknown;
    const QString length = (!m_seekable && m_duration <= 0) ? unknown : formatTime(shownLength);
    m_time->setText(played + QStringLiteral(" / ") + length);
    // For a screen reader, words in place of the "–:––" of an unknown time.
    if (!m_clockRuns)
        m_seek->setSpokenTime(tr("Time unknown"));
    else if (!m_seekable && m_duration <= 0)
        m_seek->setSpokenTime(tr("%1, length unknown").arg(played));
    else
        m_seek->setSpokenTime(tr("%1 of %2").arg(played, length));
}
