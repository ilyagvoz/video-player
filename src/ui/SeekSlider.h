#pragma once

#include "ui/JumpSlider.h"

/// The seek bar: a horizontal slider over the file's length, in milliseconds.
///
/// A click jumps straight to the clicked time (JumpSlider, which keeps the
/// handle for dragging), hovering shows the time under the pointer, and the
/// mouse wheel is left to the window (it changes the volume there).
class SeekSlider : public JumpSlider
{
    Q_OBJECT
public:
    explicit SeekSlider(QWidget *parent = nullptr);

    /// False for a file that can't be seeked in: the bar still shows how far
    /// playback is (its played part in grey, no handle), but a click or a
    /// drag does nothing, and hovering says why.
    void setSeekable(bool seekable);
    bool isSeekable() const { return m_seekable; }

    /// Where playback is, as a screen reader says it ("1:05 of 4:30"); the
    /// bar's own value is in milliseconds. Set by the control bar with its
    /// time.
    void setSpokenTime(const QString &text) { m_spokenTime = text; }
    QString spokenTime() const { return m_spokenTime; }

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    bool m_seekable = true;
    QString m_spokenTime;
};
