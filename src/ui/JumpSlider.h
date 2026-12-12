#pragma once

#include <QSlider>

/// A slider where a click jumps straight to the clicked value, and the
/// handle is then under the pointer, so a drag from there goes on smoothly.
/// The mouse wheel over it is left to the window, which turns the volume by
/// 5 % a notch and says the level, wherever the pointer is: a plain QSlider
/// took it itself, 10 % a notch on the volume slider, with no level shown.
/// A plain QSlider instead steps a page toward the click on Windows and
/// Linux. Used by the seek bar and the volume (horizontal), and the volume
/// pop-up of a narrow window (vertical).
///
/// Resized or moved while its handle is held (the bar it is in narrowed
/// under the hand), it goes on from the level it has: the next move turns it
/// up or down by as much as the hand moved, never to the level that happens
/// to be under the pointer now (a plain QSlider jumped there, as loud as
/// that is).
class JumpSlider : public QSlider
{
    Q_OBJECT
public:
    explicit JumpSlider(QWidget *parent = nullptr);
    JumpSlider(Qt::Orientation orientation, QWidget *parent);

    /// Slider value under the coordinate `pos` of this widget along its
    /// length: x for a horizontal slider, y for a vertical one.
    int valueAt(int pos) const;

protected:
    /// The handle is held by this class rather than by QSlider (a style
    /// that jumps to a click itself: mousePressEvent()), with the hand this
    /// far from the handle's middle when it was pressed.
    bool holdsDrag() const { return m_ownDrag; }
    int pressOffset() const { return m_pressOffset; }
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void moveEvent(QMoveEvent *event) override;

private:
    /// Where along its length the handle's middle is at `value`.
    int handleCentreAt(int value) const;
    /// Held while the slider changed size or place: from now on the drag
    /// counts from where the hand is and the level it has.
    void rebaseDrag();

    QPointF m_lastGlobal;     // the hand, at the last press or move
    bool m_rebased = false;   // the drag counts from m_dragOffset
    int m_dragOffset = 0;     // the hand's distance from the handle's middle
    bool m_ownDrag = false;   // held by this class, not QSlider (mousePressEvent())
    int m_pressOffset = 0;    // m_dragOffset as it was at the press
};
