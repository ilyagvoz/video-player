#include "JumpSlider.h"

#include <QMouseEvent>
#include <QStyle>
#include <QStyleOptionSlider>

JumpSlider::JumpSlider(QWidget *parent)
    : QSlider(Qt::Horizontal, parent)
{
}

int JumpSlider::valueAt(int x) const
{
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const int span = groove.width() - handle.width();
    const int pos = x - groove.x() - handle.width() / 2;
    if (span <= 0)
        return minimum();
    return QStyle::sliderValueFromPosition(minimum(), maximum(), pos, span, opt.upsideDown);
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
            setSliderPosition(valueAt(qRound(event->position().x())));   // a SliderMove action
        }
    }
    QSlider::mousePressEvent(event);
}
