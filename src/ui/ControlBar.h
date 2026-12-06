#pragma once

#include <QWidget>

class QLabel;
class QSlider;
class QTimer;
class QToolButton;
class SeekSlider;

/// The controls, overlaid on the bottom of the video (docs/design.md, 3):
///
///   [seek bar ───────────────────●─────────────────────────────────]
///   [⏮] [⏯] [⏭]  [🔊 ──●──]  12:41 / 33:20   message    [Fit] [☰] [⛶]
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
    /// 0..100
    void setVolume(double volume);
    void setMuted(bool muted);
    void setHasNext(bool hasNext);
    void setHasPrevious(bool hasPrevious);
    void setFitEnabled(bool enabled);
    void setPlaylistVisible(bool visible);
    void setFullscreen(bool fullscreen);
    /// Shows a short message (e.g. a file that could not be played) for a
    /// few seconds.
    void showMessage(const QString &text);
    QString message() const;

    /// True while the user drags the seek or volume slider.
    bool isInteracting() const;

    static QString formatTime(double seconds);

signals:
    void playPauseClicked();
    void previousClicked();
    void nextClicked();
    /// Seek to `seconds`; `exact` is false while the handle is dragged (fast
    /// keyframe seeks) and true when it is let go or clicked.
    void seekRequested(double seconds, bool exact);
    /// 0..100, from the volume slider.
    void volumeRequested(double volume);
    void muteClicked();
    void fitClicked();
    void playlistClicked();
    void fullscreenClicked();
    /// Something the user should see appeared (a message).
    void attentionNeeded();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    /// In a narrow window, hides the least needed controls (volume slider,
    /// time, Fit, previous/next) so the rest, fullscreen and playlist
    /// included, stay usable.
    void fitControlsToWidth();

    QToolButton *addButton(const QString &objectName, const QString &toolTip);
    void updateTime();
    void updateVolumeIcon();

    SeekSlider *m_seek;
    QToolButton *m_previous;
    QToolButton *m_playPause;
    QToolButton *m_next;
    QToolButton *m_mute;
    QSlider *m_volume;
    QLabel *m_time;
    QLabel *m_message;
    QToolButton *m_fit;
    QToolButton *m_playlist;
    QToolButton *m_fullscreen;
    QTimer *m_messageTimer;
    double m_duration = 0.0;
    double m_position = 0.0;
    double m_volumeLevel = 100.0;
    bool m_muted = false;
};
