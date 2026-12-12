#include "JumpSlider.h"

#include <QMouseEvent>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QWheelEvent>

#include <algorithm>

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

int JumpSlider::handleCentreAt(int value) const
{
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const bool across = orientation() == Qt::Horizontal;
    const int span = across ? groove.width() - handle.width() : groove.height() - handle.height();
    const int start = across ? groove.x() + handle.width() / 2 : groove.y() + handle.height() / 2;
    return start + QStyle::sliderPositionFromValue(minimum(), maximum(), value, std::max(0, span), opt.upsideDown);
}

void JumpSlider::rebaseDrag()
{
    if (!isSliderDown())
        return;
    const QPoint hand = mapFromGlobal(m_lastGlobal).toPoint();
    m_dragOffset = (orientation() == Qt::Horizontal ? hand.x() : hand.y()) - handleCentreAt(sliderPosition());
    m_rebased = true;
}

void JumpSlider::mousePressEvent(QMouseEvent *event)
{
    m_rebased = false;
    m_ownDrag = false;
    m_lastGlobal = event->globalPosition();
    if (event->button() == Qt::LeftButton && maximum() > minimum()) {
        QStyleOptionSlider opt;
        initStyleOption(&opt);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
        const QPointF at = event->position();
        const int along = qRound(orientation() == Qt::Horizontal ? at.x() : at.y());
        if (!handle.contains(event->position().toPoint())) {
            // Jump to the click first; the handle is then under the pointer,
            // so QSlider grabs it and a drag from here goes on.
            setSliderPosition(valueAt(along));   // a SliderMove action
        }
        if (style()->styleHint(QStyle::SH_Slider_AbsoluteSetButtons, &opt, this) & Qt::LeftButton) {
            // A style that jumps to a click itself (macOS's) would jump
            // again, by its own sums, a pixel or two from this one, and the
            // drag would keep that difference. The handle is held here
            // instead, from where the hand is on it, as QSlider holds it.
            event->accept();
            m_ownDrag = true;
            setSliderDown(true);
            m_dragOffset = along - handleCentreAt(sliderPosition());
            m_pressOffset = m_dragOffset;
            m_rebased = true;
            return;
        }
    }
    QSlider::mousePressEvent(event);
}

void JumpSlider::mouseMoveEvent(QMouseEvent *event)
{
    m_lastGlobal = event->globalPosition();
    if (!m_rebased || !isSliderDown()) {
        QSlider::mouseMoveEvent(event);
        return;
    }
    // As QSlider does it, from the hand's place on the handle; only that
    // place was measured anew when the slider changed (rebaseDrag()).
    event->accept();
    const QPoint at = event->position().toPoint();
    setSliderPosition(valueAt((orientation() == Qt::Horizontal ? at.x() : at.y()) - m_dragOffset));
}

void JumpSlider::mouseReleaseEvent(QMouseEvent *event)
{
    m_lastGlobal = event->globalPosition();
    if (m_ownDrag && event->button() == Qt::LeftButton) {
        event->accept();
        m_ownDrag = false;
        m_rebased = false;
        setSliderDown(false);
        return;
    }
    QSlider::mouseReleaseEvent(event);
    m_rebased = false;
}

void JumpSlider::wheelEvent(QWheelEvent *event)
{
    event->ignore();   // to the window: the volume, as over the video
}

void JumpSlider::resizeEvent(QResizeEvent *event)
{
    QSlider::resizeEvent(event);
    rebaseDrag();
}

void JumpSlider::moveEvent(QMoveEvent *event)
{
    QSlider::moveEvent(event);
    rebaseDrag();
}
