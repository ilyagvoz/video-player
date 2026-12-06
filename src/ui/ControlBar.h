#pragma once

#include <QWidget>

class QLabel;
class QTimer;
class QToolButton;

/// The strip of controls under the video.
///
/// STATUS: minimal (play/pause, time, messages). The "playlists and controls"
/// task owns this widget and adds the seek bar, volume and playlist buttons;
/// the window-size task adds the Fit button. Its height is part of the
/// window "chrome" the Fit rule accounts for.
class ControlBar : public QWidget
{
    Q_OBJECT
public:
    explicit ControlBar(QWidget *parent = nullptr);

    void setPaused(bool paused);
    void setDuration(double seconds);
    void setPosition(double seconds);
    /// Shows a short message (e.g. a file that could not be played) for a
    /// few seconds.
    void showMessage(const QString &text);

    static QString formatTime(double seconds);

signals:
    void playPauseClicked();

private:
    void updateTime();

    QToolButton *m_playPause;
    QLabel *m_time;
    QLabel *m_message;
    QTimer *m_messageTimer;
    double m_duration = 0.0;
    double m_position = 0.0;
};
