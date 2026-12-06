#include "ControlBar.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QStyle>
#include <QTimer>
#include <QToolButton>

#include <cmath>

ControlBar::ControlBar(QWidget *parent)
    : QWidget(parent)
    , m_playPause(new QToolButton(this))
    , m_time(new QLabel(this))
    , m_message(new QLabel(this))
    , m_messageTimer(new QTimer(this))
{
    // Buttons never take keyboard focus, so Space always reaches the
    // window's Play/Pause shortcut instead of "clicking" a focused button.
    m_playPause->setFocusPolicy(Qt::NoFocus);
    m_playPause->setAutoRaise(true);
    m_playPause->setToolTip(tr("Play/Pause (Space)"));
    connect(m_playPause, &QToolButton::clicked, this, &ControlBar::playPauseClicked);

    // Long messages must never widen the window: let the label be clipped.
    m_message->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_message->setTextFormat(Qt::PlainText);

    m_time->setTextFormat(Qt::PlainText);
    // Room for "h:mm:ss / h:mm:ss" from the start, so a long file never
    // widens the window when it loads.
    m_time->setMinimumWidth(m_time->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00 / 00:00:00")));

    m_messageTimer->setSingleShot(true);
    m_messageTimer->setInterval(6000);
    connect(m_messageTimer, &QTimer::timeout, m_message, &QLabel::clear);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(6, 4, 10, 4);
    layout->addWidget(m_playPause);
    layout->addWidget(m_time);
    layout->addSpacing(12);
    layout->addWidget(m_message, 1);

    setPaused(true);
    updateTime();
}

void ControlBar::setPaused(bool paused)
{
    m_playPause->setIcon(style()->standardIcon(paused ? QStyle::SP_MediaPlay
                                                      : QStyle::SP_MediaPause));
}

void ControlBar::setDuration(double seconds)
{
    m_duration = seconds;
    updateTime();
}

void ControlBar::setPosition(double seconds)
{
    m_position = seconds;
    updateTime();
}

void ControlBar::showMessage(const QString &text)
{
    m_message->setText(text);
    m_messageTimer->start();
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
