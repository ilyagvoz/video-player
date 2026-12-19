// HelpKey.h on macOS. Compiled with ARC (src/CMakeLists.txt).
#include "HelpKey.h"

#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QObject>

#import <AppKit/AppKit.h>

#include <utility>

namespace helpkey {

namespace {

class Filter : public QObject, public QAbstractNativeEventFilter
{
public:
    Filter(QObject *owner, std::function<void()> pressed) : QObject(owner), m_pressed(std::move(pressed))
    {
        qApp->installNativeEventFilter(this);   // its destructor takes it out
    }

    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *) override
    {
        if (type != "mac_generic_NSEvent")
            return false;
        NSEvent *event = (__bridge NSEvent *)message;
        if (event.type != NSEventTypeKeyDown)
            return false;
        const NSEventModifierFlags held = event.modifierFlags
            & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption);
        // The character with Shift counted and Command not: "?" wherever
        // the keyboard's layout has it.
        if (held != NSEventModifierFlagCommand || ![event.charactersIgnoringModifiers isEqualToString:@"?"])
            return false;
        if (QApplication::activeModalWidget() || NSApp.modalWindow || NSApp.keyWindow.attachedSheet)
            return false;
        if (!event.isARepeat)
            m_pressed();
        return true;
    }

private:
    std::function<void()> m_pressed;
};

} // namespace

void takeCommandQuestionMark(QObject *owner, std::function<void()> pressed)
{
    new Filter(owner, std::move(pressed));
}

} // namespace helpkey
