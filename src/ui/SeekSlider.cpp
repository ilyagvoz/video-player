#include "SeekSlider.h"

#include "ui/Accessibility.h"
#include "ui/ControlBar.h"

#include <QCursor>
#include <QGuiApplication>
#include <QHideEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QScreen>
#include <QStyle>
#include <QWheelEvent>

#include <algorithm>
#include <cstdlib>

namespace {
// Between the tip's bottom and the bar's top.
constexpr int kTipGap = 4;
// One notch of an ordinary mouse wheel, in Qt's 1/8 degrees.
constexpr int kNotch = 120;
}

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
    // Another app comes forward with the pointer still on the bar: the tip,
    // a window of its own, goes, as a tooltip does.
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive)
            dropTip();
    });
}

SeekSlider::~SeekSlider()
{
    delete m_tip;   // a window of its own, not a child
}

void SeekSlider::setSeekable(bool seekable)
{
    if (seekable == m_seekable)
        return;
    m_seekable = seekable;
    if (!seekable && isSliderDown())
        setSliderDown(false);
    // Not seekable: no time under the pointer. Seekable again (the next
    // file), with the pointer still on the bar: it shows again.
    refreshTip();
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
    if (event->button() == Qt::LeftButton && !isSliderDown() && isEnabled() && maximum() > minimum()) {
        emit holdBegins();
        JumpSlider::mousePressEvent(event);
        if (!isSliderDown())
            emit sliderReleased();   // not held after all (the click made the bar unusable)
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
        m_tipWanted = true;
        const int value = isSliderDown() ? sliderPosition() : valueAt(qRound(event->position().x()));
        showTip(ControlBar::formatTime(value / 1000.0), qRound(event->globalPosition().x()));
    }
}

void SeekSlider::sliderChange(SliderChange change)
{
    JumpSlider::sliderChange(change);
    // A new length (the next song): the time under the pointer is another
    // now, though the pointer hasn't moved (the walk of 18 December: "3:36"
    // stood over a 2:30 song until the mouse moved).
    if (change == SliderRangeChange)
        refreshTip();
}

void SeekSlider::changeEvent(QEvent *event)
{
    JumpSlider::changeEvent(event);
    // Greyed while a file starts (no length yet), and back with its length.
    if (event->type() == QEvent::EnabledChange)
        refreshTip();
}

void SeekSlider::refreshTip()
{
    if (!m_tipWanted)
        return;
    if (!isVisible() || !isEnabled() || !m_seekable || maximum() <= minimum()) {
        hideTip();   // until there is a length again
        return;
    }
    if (isSliderDown()) {
        if (m_tip && m_tip->isVisible())
            showTip(ControlBar::formatTime(sliderPosition() / 1000.0), m_tip->geometry().center().x());
        return;
    }
    const QPoint hand = mapFromGlobal(QCursor::pos());
    if (!rect().contains(hand)) {
        dropTip();
        return;
    }
    if (!underMouse()) {
        // Greyed under the pointer, the bar was told the pointer left, and
        // back it isn't told it came in until the pointer moves: a tip now
        // would stay when the pointer then moves off. It comes with that
        // move.
        hideTip();
        return;
    }
    showTip(ControlBar::formatTime(valueAt(hand.x()) / 1000.0), mapToGlobal(hand).x());
}

void SeekSlider::mouseReleaseEvent(QMouseEvent *event)
{
    JumpSlider::mouseReleaseEvent(event);
    // Let go off the bar (a drag can end anywhere): the tip goes with the
    // hold. Over it, it shows the time under the pointer again with the
    // next move.
    if (!rect().contains(event->position().toPoint()))
        dropTip();
}

void SeekSlider::wheelEvent(QWheelEvent *event)
{
    // Over the bar the wheel moves through the file, a press of Right or
    // Left a notch (the window's wheel, over the video and the volume,
    // still turns the volume: JumpSlider). Away from you is forward, as on
    // the volume, also with macOS's natural scrolling (Qt turns its sign
    // round: inverted()). Sideways, as a trackpad or a tilting wheel
    // scrolls, follows the system's own scrolling, as a page does: to the
    // right is later. A trackpad's small steps add up to whole ones; a
    // movement mostly sideways counts sideways only, so a swipe along the
    // bar doesn't also count its slight up or down.
    event->accept();   // never the volume over the seek bar
    // A trackpad's glide after the fingers lift (macOS) is no step: the
    // film goes as far as the fingers moved it, and stops when they do.
    if (event->phase() == Qt::ScrollMomentum)
        return;
    const QPoint angle = event->angleDelta();
    int forward = 0;
    if (std::abs(angle.x()) > std::abs(angle.y()))
        forward = -angle.x();   // Qt: positive is to the left
    else
        forward = event->inverted() ? -angle.y() : angle.y();
    if (maximum() <= minimum()) {
        m_wheelAccum = 0;   // nothing loaded: nothing to move through
        return;
    }
    // A change of direction starts afresh, so a turn back counts at once.
    if ((forward > 0 && m_wheelAccum < 0) || (forward < 0 && m_wheelAccum > 0))
        m_wheelAccum = 0;
    m_wheelAccum += forward;
    const int steps = m_wheelAccum / kNotch;
    if (steps != 0) {
        m_wheelAccum -= steps * kNotch;
        emit wheelSteps(steps);
    }
}

void SeekSlider::leaveEvent(QEvent *event)
{
    JumpSlider::leaveEvent(event);
    if (isSliderDown())
        return;
    // Qt says the pointer left also when the bar is greyed under it (a file
    // starting): the tip is back with the bar, if the pointer still is.
    if (!isEnabled() && rect().contains(mapFromGlobal(QCursor::pos())))
        hideTip();
    else
        dropTip();
}

void SeekSlider::hideEvent(QHideEvent *event)
{
    JumpSlider::hideEvent(event);
    // Held while the window is minimised or hidden: let go here, where the
    // hand is. The release may go elsewhere and never come, and the film
    // waits at its end for as long as the bar is held.
    endLostHold();
    dropTip();
}

void SeekSlider::showTip(const QString &text, int x)
{
    // Not QToolTip: Qt puts that below the pointer, right over the bar's own
    // time and the name of what plays (the walk of 17 December). Above the
    // bar it covers only the picture, as in most players.
    if (!m_tip) {
        m_tip = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint);
        m_tip->setObjectName(QStringLiteral("SeekTimeTip"));
        m_tip->setAttribute(Qt::WA_ShowWithoutActivating);
        m_tip->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_tip->setTextFormat(Qt::PlainText);
        m_tip->setAlignment(Qt::AlignCenter);
        m_tip->setAccessibleName(tr("Time under the pointer"));
    }
    m_tip->setText(text);
    m_tip->adjustSize();
    const QPoint top = mapToGlobal(QPoint(0, 0));
    QPoint at(x - m_tip->width() / 2, top.y() - kTipGap - m_tip->height());
    // Kept on the screen: at its edges the tip slides along, still above.
    if (const QScreen *screen = this->screen()) {
        const QRect area = screen->geometry();
        at.setX(std::clamp(at.x(), area.left(), std::max(area.left(), area.right() + 1 - m_tip->width())));
        at.setY(std::max(at.y(), area.top()));
    }
    m_tip->move(at);
    if (!m_tip->isVisible())
        m_tip->show();
}

void SeekSlider::hideTip()
{
    if (m_tip)
        m_tip->hide();
}

void SeekSlider::dropTip()
{
    m_tipWanted = false;
    hideTip();
}
