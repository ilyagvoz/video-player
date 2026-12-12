// VideoProbe.h on macOS: what a QuickTime or MP4 file's video track says of
// its picture, through AVFoundation. Compiled with ARC (src/CMakeLists.txt).
#include "VideoProbe.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>

#include <cmath>

namespace videoprobe {

struct QuickTimeTrack {
    QSize stored;            // the frame as stored
    qint64 across = 0;       // its pixels' shape, wide over high (0: square)
    qint64 down = 0;
    bool sideways = false;   // turned by 90 or 270 degrees
};

// Waits for the file, as long as its drive takes: on a look's own thread
// (VideoProbe.cpp).
QuickTimeTrack quickTimeTrack(const QString &path)
{
    QuickTimeTrack track;
    @autoreleasepool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        // The synchronous calls, on the look's thread: the asynchronous ones
        // answer on yet another.
        NSURL *url = [NSURL fileURLWithPath:path.toNSString() isDirectory:NO];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack *video = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
        id description = video.formatDescriptions.firstObject;
        if (!description)
            return track;
        const auto format = (__bridge CMVideoFormatDescriptionRef)description;
        const CMVideoDimensions stored = CMVideoFormatDescriptionGetDimensions(format);
        track.stored = QSize(stored.width, stored.height);
        NSDictionary *pasp = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(
            format, kCMFormatDescriptionExtension_PixelAspectRatio);
        const double across = [pasp[(__bridge NSString *)kCMFormatDescriptionKey_PixelAspectRatioHorizontalSpacing] doubleValue];
        const double down = [pasp[(__bridge NSString *)kCMFormatDescriptionKey_PixelAspectRatioVerticalSpacing] doubleValue];
        if (across >= 1 && down >= 1) {
            track.across = std::llround(across);
            track.down = std::llround(down);
        }
        const CGAffineTransform turn = video.preferredTransform;
        track.sideways = std::lround(std::atan2(turn.b, turn.a) / (M_PI / 2)) % 2 != 0;
#pragma clang diagnostic pop
    }
    return track;
}

} // namespace videoprobe
