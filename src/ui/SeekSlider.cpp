#include "SeekSlider.h"

#include "ui/ControlBar.h"

#include <QMouseEvent>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QToolTip>

SeekSlider::SeekSlider(QWidget *parent)
    : QSlider(Qt::Horizontal, parent)
{
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);   // for the hover time
    setRange(0, 0);
    setSingleStep(5000);
    setPageStep(30000);
}

int SeekSlider::valueAt(int x) const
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

void SeekSlider::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && maximum() > minimum()) {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
        if (!handle.contains(event->position().toPoint())) {
            // Jump to the click first; the handle is then under the pointer,
            // so QSlider grabs it and a drag from here scrubs.
            const int value = valueAt(qRound(event->position().x()));
            setSliderPosition(value);   // reported as a SliderMove action
        }
    }
    QSlider::mousePressEvent(event);
}

void SeekSlider::mouseMoveEvent(QMouseEvent *event)
{
    if (maximum() > minimum()) {
        const int value = isSliderDown() ? sliderPosition() : valueAt(qRound(event->position().x()));
        QToolTip::showText(event->globalPosition().toPoint(), ControlBar::formatTime(value / 1000.0), this);
    }
    QSlider::mouseMoveEvent(event);
}

void SeekSlider::wheelEvent(QWheelEvent *event)
{
    event->ignore();   // let the window use it for the volume
}
