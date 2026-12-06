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

protected:
    void mouseMoveEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
};
