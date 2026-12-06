#pragma once

#include <QSlider>

/// A horizontal slider where a click jumps straight to the clicked value,
/// and the handle is then under the pointer, so a drag from there goes on
/// smoothly. A plain QSlider instead steps a page toward the click on
/// Windows and Linux. Used by the seek bar and the volume.
class JumpSlider : public QSlider
{
    Q_OBJECT
public:
    explicit JumpSlider(QWidget *parent = nullptr);

    /// Slider value under the x coordinate `x` of this widget.
    int valueAt(int x) const;

protected:
    void mousePressEvent(QMouseEvent *event) override;
};
