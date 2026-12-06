#include "SeekSlider.h"

#include "ui/ControlBar.h"

#include <QMouseEvent>
#include <QToolTip>

SeekSlider::SeekSlider(QWidget *parent)
    : JumpSlider(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);   // for the hover time
    setRange(0, 0);
    setSingleStep(5000);
    setPageStep(30000);
}

void SeekSlider::mouseMoveEvent(QMouseEvent *event)
{
    QSlider::mouseMoveEvent(event);   // first, so a drag's tip shows where the handle is now
    if (maximum() > minimum()) {
        const int value = isSliderDown() ? sliderPosition() : valueAt(qRound(event->position().x()));
        QToolTip::showText(event->globalPosition().toPoint(), ControlBar::formatTime(value / 1000.0), this);
    }
}

void SeekSlider::wheelEvent(QWheelEvent *event)
{
    event->ignore();   // let the window use it for the volume
}
