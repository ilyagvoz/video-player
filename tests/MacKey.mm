// MacKey.h. Compiled with ARC (tests/CMakeLists.txt).
#include "MacKey.h"

// Windows' words, made macros for every test (tests/CMakeLists.txt), are
// Apple's headers' own here, which never go near Windows.
#undef interface
#undef near
#undef far
#undef small

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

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
    // The key that has "/" and "?" on a US keyboard.
    CGEventRef press = CGEventCreateKeyboardEvent(nullptr, kVK_ANSI_Slash, true);
    CGEventSetFlags(press, CGEventFlags(kCGEventFlagMaskCommand | kCGEventFlagMaskShift));
    [NSApp sendEvent:[NSEvent eventWithCGEvent:press]];
    CFRelease(press);
    [close invalidate];
    [NSNotificationCenter.defaultCenter removeObserver:seen];
    return opened;
}

} // namespace mackey
