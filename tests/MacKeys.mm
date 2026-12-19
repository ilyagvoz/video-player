// MacKeys.h. Compiled with ARC (tests/CMakeLists.txt).
#include "MacKeys.h"

#include <QString>

#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>

namespace mackeys {
namespace {

bool s_menuOpened = false;
id s_menuWatch = nil;

// A menu of the menu bar opens in a loop of its own (menu tracking): it is
// noted, and closed again after a moment from the main queue, which runs in
// that loop too.
void watchMenus()
{
    if (s_menuWatch)
        return;
    s_menuWatch = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSMenuDidBeginTrackingNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification *note) {
                    s_menuOpened = true;
                    NSMenu *menu = note.object;
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
                        [menu cancelTrackingWithoutAnimation];
                        [NSApp.mainMenu cancelTrackingWithoutAnimation];
                    });
                }];
}

NSEvent *helpKey(NSEventType type, NSWindow *window)
{
    // kVK_ANSI_Slash, the / and ? key of a US keyboard.
    const unsigned short slashKey = 0x2C;
    return [NSEvent keyEventWithType:type
                            location:NSZeroPoint
                       modifierFlags:NSEventModifierFlagCommand | NSEventModifierFlagShift
                           timestamp:[NSProcessInfo processInfo].systemUptime
                        windowNumber:window.windowNumber
                             context:nil
                          characters:@"?"
         charactersIgnoringModifiers:@"?"
                           isARepeat:NO
                             keyCode:slashKey];
}

} // namespace

bool pressHelpKey(QString *where)
{
    NSWindow *window = NSApp.keyWindow;
    if (!window) {
        *where = QStringLiteral("no window of this program is the key window");
        return false;
    }
    watchMenus();
    *where = QStringLiteral("the key window, \"%1\"").arg(QString::fromNSString(window.title));
    [NSApp postEvent:helpKey(NSEventTypeKeyDown, window) atStart:NO];
    [NSApp postEvent:helpKey(NSEventTypeKeyUp, window) atStart:NO];
    return true;
}

bool menuOpened()
{
    const bool opened = s_menuOpened;
    s_menuOpened = false;
    return opened;
}

} // namespace mackeys
