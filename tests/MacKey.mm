// MacKey.h. Compiled with ARC (tests/CMakeLists.txt).
#include "MacKey.h"

// Windows' words, made macros for every test (tests/CMakeLists.txt), are
// Apple's headers' own here, which never go near Windows.
#undef interface
#undef near
#undef far
#undef small

#import <AppKit/AppKit.h>

namespace mackey {

bool pressCommandQuestionMark()
{
    __block bool opened = false;
    id seen = [NSNotificationCenter.defaultCenter addObserverForName:NSMenuDidBeginTrackingNotification
                                                              object:nil
                                                               queue:nil
                                                          usingBlock:^(NSNotification *) { opened = true; }];
    NSTimer *close = [NSTimer timerWithTimeInterval:1 repeats:NO block:^(NSTimer *) { [NSApp.mainMenu cancelTracking]; }];
    [NSRunLoop.currentRunLoop addTimer:close forMode:NSRunLoopCommonModes];
    // The key that has "?" in this Mac's keyboard layout: on a US one the
    // one with "/", on a German one the one right of 0.
    NSEvent *press = nil;
    for (CGKeyCode key = 0; key < 128 && !press; ++key) {
        CGEventRef made = CGEventCreateKeyboardEvent(nullptr, key, true);
        CGEventSetFlags(made, CGEventFlags(kCGEventFlagMaskCommand | kCGEventFlagMaskShift));
        NSEvent *event = [NSEvent eventWithCGEvent:made];
        CFRelease(made);
        if ([event.charactersIgnoringModifiers isEqualToString:@"?"])
            press = event;
    }
    if (press)
        [NSApp sendEvent:press];
    [close invalidate];
    [NSNotificationCenter.defaultCenter removeObserver:seen];
    return opened;
}

} // namespace mackey
