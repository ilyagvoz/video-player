#pragma once

#include <QString>
#include <QtGlobal>

class QIODevice;
struct mpv_handle;

/// RealAudio files in the old format, with no packets: ".ra" 0xfd at the
/// start, then RealAudio's own header (version 3 is RealAudio 1.0, 14.4
/// sound; versions 4 and 5 came with RealAudio 2 to 5), then the sound's
/// bytes. FFmpeg reads them all one way (its rm demuxer, "old format"): the
/// sound has no times, and FFmpeg can't seek in them at all.
///
/// mpv newer than 0.37 (the Windows and Mac builds' libmpv) seeks to the
/// start when it turns on a file's sound track, as it does for a sound
/// track switched on later (mpv's "demux: allow refresh seek for non-video
/// streams"). In such a file that seek fails, and FFmpeg has then dropped
/// the sound it read while it looked at the file (its first 32 KB, or all
/// of a short file): a short file ended at once with nothing heard, and a
/// longer one lost its first seconds (8 s of 14.4 sound; seen under Wine
/// with the Windows build's libmpv; Ubuntu's mpv 0.37 plays them whole).
///
/// So the app hands mpv such a file through a stream of its own ("vpra1://",
/// mpv's stream_cb API) that reads the file as it is, from its start to its
/// end, and can't seek: mpv then calls the file not seekable and seeks in
/// it no more. Nor does the app: a file read through this stream can't be
/// seeked in (MpvPlayer::canSeek()), whatever its sound, 28.8 or Cook as
/// well as 14.4. The file on disk is never changed.
/// RoQ game files with sound alone go through the same stream, for the same
/// reason (LocalStreams.h, isSoundOnlyRoq()), and so do raw IAMF files
/// (LocalStreams.h, isIamfFileName()).
namespace realaudio1 {

/// True if `file` (open, any position) starts with ".ra" 0xfd: RealAudio's
/// old format. Leaves the position where it was.
bool isOldFormat(QIODevice &file);

/// isOldFormat() on the file at `path`; false if it can't be read.
bool isOldFormatFile(const QString &path);

/// Registers the "vpra1" protocol, and "vpline" (linearStreamUrl()), on
/// this mpv core (call once). False if libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv's loadfile for the file at `path`.
QString streamUrl(const QString &path);

/// The same stream, which reads the file from its start to its end and
/// can't seek, under another name: for a file FFmpeg must never seek in,
/// but that mpv, holding all of it as it plays (LocalStreams.h,
/// Route::readWhole), seeks in among what it has read. Unlike streamUrl(),
/// it leaves the seek bar working (isStreamUrl() is false for it): chained
/// Ogg files (LocalStreams.h, isChainedOgg()), PlayStation 2 music
/// (isPs2Stream()) and xWMA game sound (isXwma()).
QString linearStreamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this stream:
/// the file can't be seeked in, whatever its sound (MpvPlayer::canSeek()).
bool isStreamUrl(const QString &url);

/// True if mpv opened `url` (its stream-open-filename) through
/// linearStreamUrl(): mpv can seek only among what it has read of it.
bool isLinearStreamUrl(const QString &url);

/// For tests: from now on both streams serve at most `bytesPerSecond`, in
/// pieces of 4 KB, as a slow drive does, so that how far mpv has read as a
/// file loads is the test's to set, not the computer's (tst_player
/// longPs2AndXwmaSeekAsTheyLoadWaitForTheReading: a fast computer read all
/// of an hour of xWMA before its length came). For all players; 0, as the
/// app has it: as fast as the file reads.
void setReadRateForTests(qint64 bytesPerSecond);

} // namespace realaudio1
