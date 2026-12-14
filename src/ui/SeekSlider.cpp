#include "SeekSlider.h"

#include "ui/Accessibility.h"
#include "ui/ControlBar.h"

#include <QMouseEvent>
#include <QStyle>
#include <QToolTip>

SeekSlider::SeekSlider(QWidget *parent)
    : JumpSlider(parent)
{
    // Screen readers get its value as a time (ui/Accessibility.h); Tab
    // reaches it (ControlBar).
    access::installFactory();
    setMouseTracking(true);   // for the hover time
    setRange(0, 0);
    setSingleStep(5000);
    setPageStep(30000);
    // Playing, the handle moves ten times a second at most, however many
    // frames the video has (JumpSlider).
    setMinRepaintInterval(100);
}

void SeekSlider::setSeekable(bool seekable)
{
    if (seekable == m_seekable)
        return;
    m_seekable = seekable;
    if (!seekable && isSliderDown())
        setSliderDown(false);
    setToolTip(seekable ? QString() : tr("This file can't be skipped through"));
    // The style sheet draws it by this property (SeekSlider[seekable="false"]).
    setProperty("seekable", seekable);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

void SeekSlider::mousePressEvent(QMouseEvent *event)
{
    if (!m_seekable) {
        event->accept();   // taken, so it doesn't reach the window (a click there pauses)
        return;
    }
    JumpSlider::mousePressEvent(event);
}

void SeekSlider::mouseMoveEvent(QMouseEvent *event)
{
    // First, so a drag's tip shows where the handle is now. QSlider's, not
    // JumpSlider's: narrowed under the hand, the seek bar still goes to the
    // time under the pointer (only a volume must not jump).
    if (holdsDrag() && isSliderDown()) {
        event->accept();
        setSliderPosition(valueAt(qRound(event->position().x()) - pressOffset()));
    } else {
        QSlider::mouseMoveEvent(event);
    }
    if (m_seekable && maximum() > minimum()) {
        const int value = isSliderDown() ? sliderPosition() : valueAt(qRound(event->position().x()));
        QToolTip::showText(event->globalPosition().toPoint(), ControlBar::formatTime(value / 1000.0), this);
    }
}
