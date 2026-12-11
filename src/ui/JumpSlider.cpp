#include "JumpSlider.h"

#include <QMouseEvent>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QWheelEvent>

JumpSlider::JumpSlider(QWidget *parent)
    : JumpSlider(Qt::Horizontal, parent)
{
}

JumpSlider::JumpSlider(Qt::Orientation orientation, QWidget *parent)
    : QSlider(orientation, parent)
{
}

int JumpSlider::valueAt(int pos) const
{
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const bool across = orientation() == Qt::Horizontal;
    const int span = across ? groove.width() - handle.width() : groove.height() - handle.height();
    const int at = across ? pos - groove.x() - handle.width() / 2 : pos - groove.y() - handle.height() / 2;
    if (span <= 0)
        return minimum();
    // A vertical slider has its maximum at the top: Qt sets upsideDown so.
    return QStyle::sliderValueFromPosition(minimum(), maximum(), at, span, opt.upsideDown);
}

void JumpSlider::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && maximum() > minimum()) {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
        if (!handle.contains(event->position().toPoint())) {
            // Jump to the click first; the handle is then under the pointer,
            // so QSlider grabs it and a drag from here goes on.
            const QPointF at = event->position();
            setSliderPosition(valueAt(qRound(orientation() == Qt::Horizontal ? at.x() : at.y())));   // a SliderMove action
        }
    }
    QSlider::mousePressEvent(event);
}

void JumpSlider::wheelEvent(QWheelEvent *event)
{
    event->ignore();   // to the window: the volume, as over the video
}
