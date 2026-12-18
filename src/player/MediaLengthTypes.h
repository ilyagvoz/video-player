#pragma once

#include <QtGlobal>

/// The types and constants of MediaLength.h that MpvPlayer.h needs. Kept
/// apart so that a change to MediaLength.h's functions (a new kind of file
/// whose length it counts, most often) compiles again only the files that
/// use them, not every file that includes MpvPlayer.h: in CI's Debug build
/// that is about 30 files, the longest tests among them, which kept 4 cores
/// busy for 40-60 s of the job's 5 minutes.
namespace medialength {

/// What the top-level boxes of an MP4, MOV or M4A file say of its index
/// (its "moov" box: where each picture and sound is, and how to decode
/// them). A camera or phone writes it last, so a download or copy that
/// stopped part-way, or a recording that was never finished, has none, and
/// nothing in it can be played: FFmpeg only says "moov atom not found".
enum class Mp4Index {
    NotMp4,        ///< not an MP4 or QuickTime file, or it can't be read
    Present,       ///< it has its index (or another reason not to play)
    CutOffBefore,  ///< its media data runs past the end of the file, with no index before it
    Missing,       ///< its media data is whole, but no index follows it
};

/// A raw Motion JPEG file up to this size is counted at once; a bigger one
/// is estimated first, then counted (MpvPlayer).
constexpr qint64 kMotionJpegQuickCountBytes = 256LL * 1024 * 1024;

/// What a seek and the clock can do in a file (see docs/seeking.md).
struct Seeking {
    /// A seek lands where it was asked to. False: any seek, even back to
    /// the start, ends playback there and then.
    bool canSeek = true;
    /// mpv's time moves as the file plays. False: it stays where it is.
    bool clockRuns = true;
    /// A seek decodes the sound again from the file's very start, up to
    /// where it lands: each sample of it is stored as a change from the
    /// one before, with no place to start afresh, so sound decoded from
    /// anywhere else plays wrong to the end of the file.
    bool fromStart = false;
};

} // namespace medialength
