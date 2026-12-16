// ComeForward.h on macOS. Compiled with ARC (src/CMakeLists.txt).
#include "ComeForward.h"

#import <AppKit/AppKit.h>

namespace comeforward {

void takeFront(QWidget *)
{
    // From macOS 14 an app asks to become the active one with activate;
    // activateIgnoringOtherApps: is outdated there (and its "ignoring"
    // part no longer honoured). The system may still say no, as it decides
    // what comes to the front; a drop on the window is the person's own
    // step towards this app.
#if defined(__MAC_14_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_14_0
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
        return;
    }
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
}

} // namespace comeforward
