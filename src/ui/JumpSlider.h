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
    void mousePressEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
};
