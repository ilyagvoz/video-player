// LaunchKind.h on macOS. Compiled with ARC (src/CMakeLists.txt).
#include "LaunchKind.h"

#include <QMetaObject>
#include <QObject>
#include <QPointer>

#import <AppKit/AppKit.h>

namespace launchkind {

void whenLaunched(QObject *context, std::function<void(bool toOpenFiles)> done)
{
    QPointer<QObject> guard(context);
    if (NSRunningApplication.currentApplication.finishedLaunching) {
        QMetaObject::invokeMethod(context, [done] { done(true); }, Qt::QueuedConnection);
        return;
    }
    __block id observer = [NSNotificationCenter.defaultCenter
        addObserverForName:NSApplicationDidFinishLaunchingNotification
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification *note) {
                    [NSNotificationCenter.defaultCenter removeObserver:observer];
                    observer = nil;
                    // NO for a launch to open files (or one that restores
                    // saved windows, which this app has none of).
                    NSNumber *isDefault = note.userInfo[NSApplicationLaunchIsDefaultLaunchKey];
                    const bool toOpenFiles = isDefault && !isDefault.boolValue;
                    if (guard)
                        QMetaObject::invokeMethod(guard.data(), [done, toOpenFiles] { done(toOpenFiles); },
                                                  Qt::QueuedConnection);
                }];
}

} // namespace launchkind
