#include "Accessibility.h"

#include "ui/SeekSlider.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QAccessibleWidget>
#include <QKeyEvent>
#include <QSlider>
#include <QWidget>

#include <cmath>

namespace {

bool plain(const QKeyEvent *key)
{
    return !(key->modifiers() & ~Qt::KeypadModifier);
}

/// Space, Return and Enter press the focused button. The window's shortcuts
/// see a key before the focused widget does, unless that widget claims it
/// (ShortcutOverride); a tool button handles Space itself (pressed on the
/// key, clicked on its release, as with a mouse) but not Return or Enter.
class KeyboardButton final : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress)
            return false;
        auto *button = qobject_cast<QAbstractButton *>(watched);
        if (!button)
            return false;
        auto *key = static_cast<QKeyEvent *>(event);
        const bool pressKey = key->key() == Qt::Key_Space || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
        if (!pressKey || !plain(key) || !button->hasFocus())
            return false;
        if (event->type() == QEvent::ShortcutOverride) {
            event->accept();   // the key goes to the button, not the window's shortcut
            return true;
        }
        if (key->key() == Qt::Key_Space)
            return false;   // QAbstractButton's own Space handling
        if (!key->isAutoRepeat() && button->isEnabled())
            button->animateClick();
        return true;
    }
};

/// The arrow keys move the focused slider (the volume), not the film.
class KeyboardSlider final : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::ShortcutOverride)
            return false;
        auto *slider = qobject_cast<QSlider *>(watched);
        if (!slider)
            return false;
        auto *key = static_cast<QKeyEvent *>(event);
        if (!plain(key) || !slider->hasFocus())
            return false;
        if (key->key() == Qt::Key_Left || key->key() == Qt::Key_Right) {
            event->accept();
            return true;
        }
        return false;
    }
};

/// The seek bar as a screen reader reads it. Qt's own slider interface gives
/// its value in milliseconds ("83000"), and a value set through it would
/// move the handle without seeking.
class SeekSliderAccessible final : public QAccessibleWidget, public QAccessibleValueInterface
{
public:
    explicit SeekSliderAccessible(SeekSlider *slider)
        : QAccessibleWidget(slider, QAccessible::Slider)
    {
    }

    void *interface_cast(QAccessible::InterfaceType type) override
    {
        if (type == QAccessible::ValueInterface)
            return static_cast<QAccessibleValueInterface *>(this);
        return QAccessibleWidget::interface_cast(type);
    }

    QString text(QAccessible::Text type) const override
    {
        if (type == QAccessible::Value)
            return slider()->spokenTime();
        return QAccessibleWidget::text(type);
    }

    QAccessible::State state() const override
    {
        QAccessible::State state = QAccessibleWidget::state();
        if (!slider()->isSeekable())
            state.readOnly = true;
        return state;
    }

    // Whole seconds: a screen reader that says the number itself (VoiceOver,
    // Orca) says a time in seconds.
    QVariant currentValue() const override { return slider()->sliderPosition() / 1000; }
    QVariant maximumValue() const override { return slider()->maximum() / 1000; }
    QVariant minimumValue() const override { return slider()->minimum() / 1000; }
    QVariant minimumStepSize() const override { return slider()->singleStep() / 1000; }

    void setCurrentValue(const QVariant &value) override
    {
        SeekSlider *s = slider();
        if (!s->isEnabled() || !s->isSeekable() || s->isSliderDown())
            return;
        // As a click beside the handle does: the handle moves there, and the
        // bar asks for an exact seek (ControlBar, actionTriggered).
        s->setSliderPosition(int(std::lround(value.toDouble() * 1000.0)));
    }

private:
    SeekSlider *slider() const { return static_cast<SeekSlider *>(widget()); }
};

QAccessibleInterface *factory(const QString &className, QObject *object)
{
    if (className == QLatin1String("SeekSlider"))
        if (auto *slider = qobject_cast<SeekSlider *>(object))
            return new SeekSliderAccessible(slider);
    return nullptr;
}

} // namespace

namespace access {

void makeKeyboardButton(QAbstractButton *button)
{
    button->setFocusPolicy(Qt::TabFocus);
    button->installEventFilter(new KeyboardButton(button));
}

void makeKeyboardSlider(QSlider *slider, bool ownArrows)
{
    slider->setFocusPolicy(Qt::TabFocus);
    if (ownArrows)
        slider->installEventFilter(new KeyboardSlider(slider));
}

void setTabChain(const QList<QWidget *> &chain)
{
    for (qsizetype i = 0; i + 1 < chain.size(); ++i)
        QWidget::setTabOrder(chain.at(i), chain.at(i + 1));
}

void installFactory()
{
    static const bool installed = [] {
        QAccessible::installFactory(factory);
        return true;
    }();
    Q_UNUSED(installed);
}

} // namespace access
