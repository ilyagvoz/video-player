#pragma once

#include <QString>

#include <functional>

/// Looks at a file on disk taken on a thread of their own, so that a drive
/// that is slow to answer never holds up the window: why a file failed to
/// open (MpvPlayer::failLoad()), its size as it starts (checkLength()),
/// whether it and the files after it are gone (missing::checkLater()),
/// whether it is still the file that was opened (missing::versionLater()), and
/// how the app's own streams read it (LocalStreams.h), whether a file
/// found cut short has grown since (MpvPlayer::lookForCutGrowth()), and
/// how far apart an MPEG-TS file's HEVC keyframes are
/// (MpvPlayer::lookForKeyframeGap()), and whether its disk hangs
/// (DiskHangs.h).
///
/// On a network share whose server went silent such a look waits until
/// the computer's share client gives up: 20 s to minutes. Nobody waits for
/// it, so it may still run when the app quits; and if the share answers
/// while the app tears down what the look reports to, the look could touch
/// what is already gone. So every such look is counted, as long as its
/// thread runs, and the app's end asks for the count (main.cpp: finish()):
/// with a look still running, it ends at once, without the rest of its
/// teardown, as it does for a playback engine or a folder's reading left
/// behind.
namespace disklooks {

/// Runs `work` on a thread of its own, counted from now until it has ended.
/// `name` names the thread where the system lets a program do so (Linux,
/// macOS; 15 characters at most), for debuggers, crash reports and the
/// tests' stand-in for a silent drive (tests/tools/silent_drive.cpp).
/// What `work` holds is let go of before the count goes down.
void start(const char *name, std::function<void()> work);

/// For `work`: waits until the folder of `path` gives its first entry, or
/// says that it can't. mpv lists that folder as it opens the file, for
/// subtitles beside it, and answers nothing until it has.
void askFolderOf(const QString &path);

/// The looks started that haven't ended yet.
int stillRunning();

/// Waits up to `ms` for every look to end. True if none is left.
bool waitForAll(int ms);

/// The threads' names.
inline constexpr const char kFailedFileName[] = "look:failed";
inline constexpr const char kFileSizeName[] = "look:size";
inline constexpr const char kGoneFilesName[] = "look:gone";
inline constexpr const char kVersionName[] = "look:version";
inline constexpr const char kStreamRouteName[] = "look:route";
inline constexpr const char kPictureSizeName[] = "look:picture";
inline constexpr const char kCutGrowthName[] = "look:grown";
inline constexpr const char kKeyframesName[] = "look:keyframes";
inline constexpr const char kStoppedReadName[] = "look:stopped";
inline constexpr const char kHangingName[] = "look:hanging";

} // namespace disklooks
