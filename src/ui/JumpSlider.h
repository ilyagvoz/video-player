#pragma once

#include <QSlider>

/// A slider where a click jumps straight to the clicked value, and the
/// handle is then under the pointer, so a drag from there goes on smoothly.
/// The mouse wheel over it is left to the window, which turns the volume by
/// 5 % a notch and says the level, wherever the pointer is: a plain QSlider
/// took it itself, 10 % a notch on the volume slider, with no level shown.
/// A plain QSlider instead steps a page toward the click on Windows and
/// Linux. Used by the seek bar and the volume (horizontal), and the volume
/// pop-up of a narrow window (vertical).
///
/// Resized or moved while its handle is held (the bar it is in narrowed
/// under the hand), it goes on from the level it has: from then on to the
/// release, the level is the one it was pressed at, turned by as much as the
/// hand has moved since, at the slider's size when pressed. Never to the
/// level that happens to be under the pointer now (a plain QSlider jumped
/// there, as loud as that is), and back where it was pressed, the hand finds
/// the level it pressed at, however often the slider changed meanwhile
/// (measured anew at each change, the rounding added up: 50 % went to 62 %).
///
/// A hold ends with the release. If that never comes (the pointer let go
/// outside the window and the system lost it, a dialog or menu took it),
/// the hold ends once the mouse is seen anywhere in the app with its button
/// up: a plain QSlider stayed held until the next press on it, the seek bar
/// seeking wherever the pointer went meanwhile.
class JumpSlider : public QSlider
{
    Q_OBJECT
public:
    explicit JumpSlider(QWidget *parent = nullptr);
    JumpSlider(Qt::Orientation orientation, QWidget *parent);

    /// Slider value under the coordinate `pos` of this widget along its
    /// length: x for a horizontal slider, y for a vertical one.
    int valueAt(int pos) const;

protected:
    /// The handle is held by this class rather than by QSlider (a style
    /// that jumps to a click itself: mousePressEvent()), with the hand this
    /// far from the handle's middle when it was pressed.
    bool holdsDrag() const { return m_ownDrag; }
    int pressOffset() const { return m_pressOffset; }
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void moveEvent(QMoveEvent *event) override;

private:
    /// Where along its length the handle's middle is at `value`.
    int handleCentreAt(int value) const;
    /// Where along its length (x, or y for a vertical slider) `global` is.
    qreal along(const QPointF &global) const;
    /// Pressed, and so held: notes the press (m_pressValue, m_pressHand) and
    /// watches the app's mouse for a release that never comes.
    void beginHold(const QMouseEvent *event);
    /// Held while the slider changed size or place: from now on the drag
    /// counts from the press.
    void rebaseDrag();
    /// The hold ended without a release reaching the slider: let go, as a
    /// release where the hand last was would.
    void endLostHold();

    QPointF m_lastGlobal;     // the hand, at the last press or move
    Qt::MouseButton m_holdButton = Qt::NoButton;   // the button that holds it
    bool m_rebased = false;   // changed under the hand: the drag counts from the press
    int m_pressValue = 0;     // the level when pressed
    qreal m_pressHand = 0;    // the hand, along the slider, when pressed
    double m_valuePerPixel = 0;   // a pixel's worth when pressed, signed
    bool m_ownDrag = false;   // held by this class, not QSlider (mousePressEvent())
    int m_pressOffset = 0;    // the hand's distance from the handle's middle at the press
};
