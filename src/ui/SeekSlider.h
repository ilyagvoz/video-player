#pragma once

#include <QSlider>

/// The seek bar: a horizontal slider over the file's length, in milliseconds.
///
/// Unlike a plain QSlider, a click jumps straight to the clicked time (and
/// keeps the handle for dragging), hovering shows the time under the pointer,
/// and the mouse wheel is left to the window (it changes the volume there).
class SeekSlider : public QSlider
{
    Q_OBJECT
public:
    explicit SeekSlider(QWidget *parent = nullptr);

    /// Slider value (ms) under the x coordinate `x` of this widget.
    int valueAt(int x) const;

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
};
