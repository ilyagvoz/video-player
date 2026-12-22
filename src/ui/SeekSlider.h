#pragma once

#include "ui/JumpSlider.h"

class QLabel;

/// The seek bar: a horizontal slider over the file's length, in milliseconds.
///
/// A click jumps straight to the clicked time (JumpSlider, which keeps the
/// handle for dragging), and hovering or dragging shows the time under the
/// pointer in a tip above the bar, clear of the time and the name below it.
/// The mouse wheel over it moves through the file: wheelSteps().
class SeekSlider : public JumpSlider
{
    Q_OBJECT
public:
    explicit SeekSlider(QWidget *parent = nullptr);
    ~SeekSlider() override;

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

    /// The time tip shown while the pointer is over the bar (null until it
    /// first shows).
    QLabel *timeTip() const { return m_tip; }

signals:
    /// The wheel over the bar: this many steps forward (back if negative),
    /// each one as far as a press of Right (Left).
    void wheelSteps(int steps);
    /// The mouse button goes down on the bar: it is held from here to
    /// sliderReleased(). Said before the handle jumps to the click, and so
    /// before the seek there (sliderPressed() comes after both).
    void holdBegins();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void sliderChange(SliderChange change) override;
    void changeEvent(QEvent *event) override;

private:
    /// Shows `text` in the tip above the bar, its middle at the global `x`.
    void showTip(const QString &text, int x);
    /// Hides the tip for now: it comes back with refreshTip(), if the
    /// pointer is still on the bar.
    void hideTip();
    /// Hides the tip until the pointer moves over the bar again.
    void dropTip();
    /// Shows the tip again for where the pointer is now, if it showed
    /// (m_tipWanted): the length, or whether the bar can be used, changed.
    void refreshTip();

    bool m_seekable = true;
    QString m_spokenTime;
    QLabel *m_tip = nullptr;
    bool m_tipWanted = false;   // the pointer is on the bar, its tip up (or back once it can be)
    int m_wheelAccum = 0;   // wheel movement short of a whole step, in 1/8 degrees
};
