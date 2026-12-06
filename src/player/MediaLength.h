#pragma once

#include <QString>

#include <optional>

/// Lengths of files whose own headers don't say, or say it wrong, so the
/// seek bar can be honest about them (see docs/seeking.md).
namespace medialength {

/// The exact length of an MP3 (or other MPEG audio) file, in seconds, by
/// counting its frames: a VBR MP3 without a Xing or VBRI header doesn't say
/// how long it is, and FFmpeg guesses from the bitrate of its first frames,
/// which can be off by half or more. Reads the whole file, which takes
/// milliseconds for a song and well under a second for hours of audio, so
/// call it off the GUI thread. Nothing if `path` isn't MPEG audio.
std::optional<double> scanMpegAudio(const QString &path);

/// The length of an AVI file, in seconds, by counting its video frames:
/// an AVI whose header was never filled in (written to a pipe, or by a
/// capture that stopped) claims 2^30 frames, and has no index to count.
/// Reads each chunk's 8-byte header, so call it off the GUI thread. Nothing
/// if `path` isn't an AVI with a video stream.
std::optional<double> scanAvi(const QString &path);

/// True if `seconds` can't be the length of a video file of `bytes` bytes:
/// over a day at under 2 KB a second. An AVI written where the writer
/// couldn't go back to fill in its header (a capture to a pipe, say) claims
/// 2^30 frames, about 1.4 years at 25 frames a second.
bool implausibleVideoLength(double seconds, qint64 bytes);

} // namespace medialength
