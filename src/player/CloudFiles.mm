// CloudFiles.h on macOS: asks for a file in iCloud Drive (or in another
// service's cloud folder), and reads how far it has come, as Finder shows it.
// Compiled with ARC (src/CMakeLists.txt).
#include "CloudFiles.h"

#import <Foundation/Foundation.h>

/// What macOS tells of one file: written on the main thread (the progress)
/// and on the coordinator's (the error), read on the main thread.
@interface VPCloudFile : NSObject
@property(atomic, strong) NSProgress *progress;
@property(atomic, strong) NSError *error;
@end
@implementation VPCloudFile
@end

namespace cloudfiles {

struct Download::Native
{
    NSURL *url = nil;
    VPCloudFile *file = nil;
    id subscriber = nil;
    NSFileCoordinator *coordinator = nil;   // not in iCloud Drive: what asks for it

    ~Native()
    {
        if (subscriber)
            [NSProgress removeSubscriber:subscriber];
        [coordinator cancel];
    }
};

Download::~Download() = default;

std::shared_ptr<Download::Native> Download::startNative(const QString &path)
{
    @autoreleasepool {
        auto native = std::make_shared<Native>();
        native->url = [NSURL fileURLWithPath:path.toNSString() isDirectory:NO];
        native->file = [[VPCloudFile alloc] init];
        __weak VPCloudFile *file = native->file;
        native->subscriber = [NSProgress
            addSubscriberForFileURL:native->url
              withPublishingHandler:^NSProgressUnpublishingHandler(NSProgress *progress) {
                  file.progress = progress;
                  return ^{
                      file.progress = nil;
                  };
              }];
        if ([NSFileManager.defaultManager startDownloadingUbiquitousItemAtURL:native->url error:nil])
            return native;
        // Another service's: a coordinated read has it fetched, and waits
        // for that, so on a thread of its own.
        NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
        native->coordinator = coordinator;
        NSURL *url = native->url;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSError *error = nil;
            [coordinator coordinateReadingItemAtURL:url
                                            options:0
                                              error:&error
                                         byAccessor:^(NSURL *) {
                                         }];
            file.error = error;
        });
        return native;
    }
}

double Download::nativeFraction(const Native &native)
{
    NSProgress *progress = native.file.progress;
    return progress && !progress.indeterminate ? progress.fractionCompleted : -1.0;
}

QString Download::nativeError(const Native &native)
{
    @autoreleasepool {
        NSError *error = native.file.error;
        if (!error && !native.coordinator) {
            // A fresh URL each time: one keeps the answers it got.
            NSURL *url = [NSURL fileURLWithPath:native.url.path isDirectory:NO];
            NSDictionary *values = [url resourceValuesForKeys:@[
                NSURLUbiquitousItemDownloadingErrorKey, NSURLUbiquitousItemIsDownloadingKey
            ]
                                                        error:nil];
            if (![values[NSURLUbiquitousItemIsDownloadingKey] boolValue])
                error = values[NSURLUbiquitousItemDownloadingErrorKey];
        }
        return error ? QString::fromNSString(error.localizedDescription) : QString();
    }
}

} // namespace cloudfiles
