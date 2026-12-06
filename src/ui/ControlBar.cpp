#include "ControlBar.h"

#include "ui/Icons.h"
#include "ui/SeekSlider.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

QString shortcutText(const QString &key)
{
    return QKeySequence(key).toString(QKeySequence::NativeText);
}

} // namespace

ControlBar::ControlBar(QWidget *parent)
    : QWidget(parent)
    , m_seek(new SeekSlider(this))
    , m_volume(new QSlider(Qt::Horizontal, this))
    , m_time(new QLabel(this))
    , m_message(new QLabel(this))
    , m_messageTimer(new QTimer(this))
{
    setObjectName(QStringLiteral("ControlBar"));
    setAttribute(Qt::WA_StyledBackground);   // paints the stylesheet's gradient

    m_previous = addButton(QStringLiteral("PreviousButton"), tr("Previous (%1)").arg(shortcutText("P")));
    m_playPause = addButton(QStringLiteral("PlayPauseButton"), tr("Play/Pause (%1)").arg(shortcutText("Space")));
    m_next = addButton(QStringLiteral("NextButton"), tr("Next (%1)").arg(shortcutText("N")));
    m_mute = addButton(QStringLiteral("MuteButton"), tr("Mute (%1)").arg(shortcutText("M")));
    m_fit = addButton(QStringLiteral("FitButton"), tr("Fit window to video (%1)").arg(shortcutText("F")));
    m_playlist = addButton(QStringLiteral("PlaylistButton"), tr("Playlist (%1)").arg(shortcutText("L")));
    m_fullscreen = addButton(QStringLiteral("FullscreenButton"), tr("Fullscreen (%1)").arg(shortcutText("Return")));

    m_previous->setIcon(vpIcon(QStringLiteral("previous"), QStyle::SP_MediaSkipBackward));
    m_next->setIcon(vpIcon(QStringLiteral("next"), QStyle::SP_MediaSkipForward));
    m_fit->setIcon(vpIcon(QStringLiteral("fit"), QStyle::SP_TitleBarNormalButton));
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

    // Seek bar: drag scrubs with fast seeks, letting go lands exactly.
    m_seek->setObjectName(QStringLiteral("SeekSlider"));
    connect(m_seek, &QSlider::sliderMoved, this, [this](int ms) {
        m_position = ms / 1000.0;
        updateTime();
        emit seekRequested(ms / 1000.0, false);
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] {
        emit seekRequested(m_seek->sliderPosition() / 1000.0, true);
    });
    connect(m_seek, &QSlider::actionTriggered, this, [this](int action) {
        // A click beside the handle (SeekSlider moves it there first).
        if (action == QAbstractSlider::SliderMove && !m_seek->isSliderDown())
            emit seekRequested(m_seek->sliderPosition() / 1000.0, true);
    });

    m_volume->setObjectName(QStringLiteral("VolumeSlider"));
    m_volume->setFocusPolicy(Qt::NoFocus);
    m_volume->setRange(0, 100);
    m_volume->setSingleStep(5);
    m_volume->setPageStep(10);
    m_volume->setFixedWidth(84);
    connect(m_volume, &QSlider::valueChanged, this, [this](int value) {
        emit volumeRequested(value);
    });

    m_time->setObjectName(QStringLiteral("TimeLabel"));
    m_time->setTextFormat(Qt::PlainText);
    // Room for "h:mm:ss / h:mm:ss" from the start, so the buttons never move
    // when a long file loads.
    m_time->setMinimumWidth(m_time->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00 / 00:00:00")) + 12);

    m_message->setObjectName(QStringLiteral("MessageLabel"));
    // Long messages must never widen the window: let the label be clipped.
    m_message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_message->setTextFormat(Qt::PlainText);
    m_messageTimer->setSingleShot(true);
    m_messageTimer->setInterval(6000);
    connect(m_messageTimer, &QTimer::timeout, m_message, &QLabel::clear);

    auto *buttons = new QHBoxLayout;
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(2);
    buttons->addWidget(m_previous);
    buttons->addWidget(m_playPause);
    buttons->addWidget(m_next);
    buttons->addSpacing(10);
    buttons->addWidget(m_mute);
    buttons->addWidget(m_volume);
    buttons->addSpacing(10);
    buttons->addWidget(m_time);
    buttons->addSpacing(8);
    buttons->addWidget(m_message, 1);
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
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    button->setIconSize(QSize(24, 24));
    return button;
}

void ControlBar::setPaused(bool paused)
{
    m_playPause->setIcon(paused ? vpIcon(QStringLiteral("play"), QStyle::SP_MediaPlay)
                                : vpIcon(QStringLiteral("pause"), QStyle::SP_MediaPause));
    m_playPause->setProperty("paused", paused);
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

void ControlBar::setPosition(double seconds)
{
    if (m_seek->isSliderDown())
        return;   // the user is scrubbing: don't fight the pointer
    m_position = std::isfinite(seconds) && seconds > 0 ? seconds : 0.0;
    const QSignalBlocker block(m_seek);
    m_seek->setValue(int(std::min(m_position * 1000.0, 2.0e9)));
    updateTime();
}

void ControlBar::setVolume(double volume)
{
    m_volumeLevel = volume;
    if (!m_volume->isSliderDown()) {
        const QSignalBlocker block(m_volume);
        m_volume->setValue(int(std::lround(volume)));
    }
    m_volume->setToolTip(tr("Volume: %1 %").arg(std::lround(volume)));
    updateVolumeIcon();
}

void ControlBar::setMuted(bool muted)
{
    m_muted = muted;
    updateVolumeIcon();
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
                                        : tr("Fullscreen (%1)").arg(shortcutText("Return")));
}

void ControlBar::showMessage(const QString &text)
{
    m_message->setText(text);
    m_message->setToolTip(text);
    m_messageTimer->start();
    emit attentionNeeded();
}

QString ControlBar::message() const
{
    return m_message->text();
}

bool ControlBar::isInteracting() const
{
    return m_seek->isSliderDown() || m_volume->isSliderDown();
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
}

void ControlBar::fitControlsToWidth()
{
    // Least needed first.
    const QList<QWidget *> optional = {m_volume, m_time, m_fit, m_previous, m_next};
    for (QWidget *w : optional)
        w->setVisible(true);
    for (QWidget *w : optional) {
        layout()->invalidate();
        if (layout()->minimumSize().width() <= width())
            break;
        w->setVisible(false);
    }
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
    m_time->setText(formatTime(m_position) + QStringLiteral(" / ") + formatTime(m_duration));
}
