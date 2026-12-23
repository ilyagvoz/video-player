#include "JumpSlider.h"

#include <QApplication>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPaintEvent>
#include <QRegion>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>

JumpSlider::JumpSlider(QWidget *parent)
    : JumpSlider(Qt::Horizontal, parent)
{
}

JumpSlider::JumpSlider(Qt::Orientation orientation, QWidget *parent)
    : QSlider(orientation, parent)
{
    // However the hold ends (a release, endLostHold(), disabled, the seek
    // bar made unseekable), the app's mouse is no longer watched for it.
    connect(this, &QAbstractSlider::sliderReleased, this, [this] {
        qApp->removeEventFilter(this);
        m_holdButton = Qt::NoButton;
        m_rebased = false;
    });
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

void JumpSlider::sliderChange(SliderChange change)
{
    if (change == SliderValueChange) {
        if (handleCentreAt(value()) == m_paintedHandle)
            return;   // nothing on screen changes
        const qint64 since = m_sincePaint.isValid() ? m_sincePaint.elapsed() : m_minRepaintMs;
        if (m_minRepaintMs > 0 && !isSliderDown() && since < m_minRepaintMs) {
            if (!m_repaintLater) {
                m_repaintLater = new QTimer(this);
                m_repaintLater->setSingleShot(true);
                connect(m_repaintLater, &QTimer::timeout, this, qOverload<>(&QWidget::update));
            }
            if (!m_repaintLater->isActive())
                m_repaintLater->start(int(m_minRepaintMs - since));
            return;
        }
    }
    QSlider::sliderChange(change);
}

void JumpSlider::paintEvent(QPaintEvent *event)
{
    // Only a drawing of all of it puts the handle where the level is: one of
    // a part (the hover's, around the handle) may leave it where it was.
    if ((QRegion(rect()) - event->region()).isEmpty()) {
        m_paintedHandle = handleCentreAt(value());
        m_sincePaint.restart();
        if (m_repaintLater)
            m_repaintLater->stop();
    }
    QSlider::paintEvent(event);
}

qreal JumpSlider::along(const QPointF &global) const
{
    return orientation() == Qt::Horizontal ? global.x() : global.y();
}

void JumpSlider::rebaseDrag()
{
    if (isSliderDown())
        m_rebased = true;
}

void JumpSlider::beginHold(const QMouseEvent *event)
{
    // Held: by which button, from where, at what level, and a pixel's worth
    // now (the slider may change under the hand; rebaseDrag()).
    m_holdButton = event->button();
    m_rebased = false;
    m_pressValue = sliderPosition();
    m_pressHand = along(event->globalPosition());
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const int span = orientation() == Qt::Horizontal ? groove.width() - handle.width() : groove.height() - handle.height();
    // A vertical slider has its maximum at the top: Qt sets upsideDown so.
    m_valuePerPixel = span > 0 ? double(maximum() - minimum()) / span * (opt.upsideDown ? -1 : 1) : 0;
    qApp->installEventFilter(this);   // for a release that never comes
}

void JumpSlider::endLostHold()
{
    if (!isSliderDown())
        return;
    QMouseEvent release(QEvent::MouseButtonRelease, mapFromGlobal(m_lastGlobal), m_lastGlobal, m_holdButton,
                        Qt::NoButton, Qt::NoModifier);
    mouseReleaseEvent(&release);   // the slider's own way to let go: sliderReleased
}

bool JumpSlider::eventFilter(QObject *watched, QEvent *event)
{
    // Installed on the app from press to release. Widgets only: the window
    // sees each mouse event before the widget it goes to, the release too.
    const QEvent::Type type = event->type();
    if ((type == QEvent::MouseButtonPress || type == QEvent::MouseMove || type == QEvent::MouseButtonRelease)
        && isSliderDown() && watched->isWidgetType()) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        // Its own release is the hold's ordinary end. Any other mouse event
        // with the button up, wherever it goes, says the release was lost.
        // (Not yet a press elsewhere with the button: Qt sends the pointer's
        // way there first, with the button as it really is. A press on this
        // slider again simply goes on with the hold.)
        const bool ownRelease = watched == this && type == QEvent::MouseButtonRelease;
        if (!ownRelease && !(mouse->buttons() & m_holdButton))
            endLostHold();
    }
    return QSlider::eventFilter(watched, event);
}

void JumpSlider::mousePressEvent(QMouseEvent *event)
{
    if (isSliderDown() && m_holdButton != Qt::NoButton && event->button() != m_holdButton) {
        // Another button pressed while held: the hold goes on as it is
        // (QSlider ignores such a press).
        QSlider::mousePressEvent(event);
        return;
    }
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
            const int clicked = valueAt(along);
            setSliderPosition(clicked);   // a SliderMove action
            // What that did may have moved the handle on: paused, a short
            // clip's last 0.25 s count as its end, and the seek bar then
            // stands at its right end. A click there found no handle, and
            // QSlider took it for a page back, to the clip's start.
            const QSignalBlocker block(this);
            setValue(clicked);
        }
        if (style()->styleHint(QStyle::SH_Slider_AbsoluteSetButtons, &opt, this) & Qt::LeftButton) {
            // A style that jumps to a click itself (macOS's) would jump
            // again, by its own sums, a pixel or two from this one, and the
            // drag would keep that difference. The handle is held here
            // instead, from where the hand is on it, as QSlider holds it.
            event->accept();
            m_ownDrag = true;
            setSliderDown(true);
            m_pressOffset = along - handleCentreAt(sliderPosition());
            beginHold(event);
            return;
        }
    }
    QSlider::mousePressEvent(event);
    if (isSliderDown())
        beginHold(event);
}

void JumpSlider::mouseMoveEvent(QMouseEvent *event)
{
    m_lastGlobal = event->globalPosition();
    if (!isSliderDown() || (!m_rebased && !m_ownDrag)) {
        QSlider::mouseMoveEvent(event);
        return;
    }
    event->accept();
    if (!m_rebased) {
        // Held here (m_ownDrag), as QSlider does it: from the hand's place
        // on the handle.
        const QPoint at = event->position().toPoint();
        setSliderPosition(valueAt((orientation() == Qt::Horizontal ? at.x() : at.y()) - m_pressOffset));
        return;
    }
    // The slider changed under the hand (rebaseDrag()): from the press, by
    // as much as the hand moved since. The slider's own place and size don't
    // count, so the hand back where it pressed is the level it pressed at.
    const double level = m_pressValue + (along(event->globalPosition()) - m_pressHand) * m_valuePerPixel;
    setSliderPosition(qRound(std::clamp(level, double(minimum()), double(maximum()))));
}

void JumpSlider::mouseReleaseEvent(QMouseEvent *event)
{
    m_lastGlobal = event->globalPosition();
    if (m_ownDrag && event->button() == Qt::LeftButton) {
        event->accept();
        m_ownDrag = false;
        setSliderDown(false);
        return;
    }
    QSlider::mouseReleaseEvent(event);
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
