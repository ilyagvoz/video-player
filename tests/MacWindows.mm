// MacWindows.h. Compiled with ARC (tests/CMakeLists.txt).
#include "MacWindows.h"

// Windows' words, made macros for every test (tests/CMakeLists.txt), are
// Apple's headers' own here, which never go near Windows.
#undef interface
#undef near
#undef far
#undef small

#import <Foundation/Foundation.h>

namespace macwindows {

void openWithoutAnimation()
{
    // Among the arguments of this process, as "-NSAutomaticWindowAnimationsEnabled
    // NO" on its command line would be (QTest takes no arguments it doesn't
    // know): they come before the person's own settings, and are never saved.
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    NSMutableDictionary *arguments = [[defaults volatileDomainForName:NSArgumentDomain] mutableCopy]
        ?: [NSMutableDictionary dictionary];
    arguments[@"NSAutomaticWindowAnimationsEnabled"] = @NO;
    [defaults removeVolatileDomainForName:NSArgumentDomain];
    [defaults setVolatileDomain:arguments forName:NSArgumentDomain];
}

} // namespace macwindows
