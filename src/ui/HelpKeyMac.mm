// HelpKey.h on macOS. Compiled with ARC (src/CMakeLists.txt).
#include "HelpKey.h"

#include <QAction>
#include <QApplication>
#include <QPointer>
#include <QWidget>
#include <QWindow>

#import <AppKit/AppKit.h>

namespace helpkey {
namespace {

// Cmd+?, by the character it types: "?" is Shift and a key that differs by
// keyboard layout (/ on a US keyboard, ß on a German one). Shift is part of
// it; with Control or Option it is another key.
bool isHelpKey(NSEvent *event)
{
    const NSEventModifierFlags flags = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    if (!(flags & NSEventModifierFlagCommand) || (flags & (NSEventModifierFlagControl | NSEventModifierFlagOption)))
        return false;
    return [event.charactersIgnoringModifiers isEqualToString:@"?"] || [event.characters isEqualToString:@"?"];
}

// Whether `nsWindow` is the player's window or a window Qt keeps with it
// (its transient parent: the list, the About box).
bool isPlayersWindow(NSWindow *nsWindow, QWidget *player)
{
    if (!nsWindow || !player)
        return false;
    const QWindow *own = player->windowHandle();
    if (!own)
        return false;
    const QList<QWindow *> windows = QGuiApplication::topLevelWindows();
    for (QWindow *w : windows) {
        // handle(): made already, so winId() makes nothing.
        if (!w->handle() || (w != own && w->transientParent() != own))
            continue;
        // A QWindow's id on macOS is its NSView.
        NSView *view = (__bridge NSView *)reinterpret_cast<void *>(w->winId());
        if (view.window == nsWindow)
            return true;
    }
    return false;
}

} // namespace

void keepForAction(QWidget *player, QAction *action)
{
    const QPointer<QWidget> window(player);
    const QPointer<QAction> keys(action);
    id monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                                       handler:^NSEvent *(NSEvent *event) {
        if (!keys || !keys->isEnabled() || !isHelpKey(event) || QApplication::activeModalWidget()
            || !isPlayersWindow(event.window, window))
            return event;
        // Held down: the list is open already, and the repeats are the
        // app's too.
        if (![event isARepeat])
            keys->trigger();
        return nil;
    }];
    QObject::connect(action, &QObject::destroyed, [monitor] { [NSEvent removeMonitor:monitor]; });
}

} // namespace helpkey
