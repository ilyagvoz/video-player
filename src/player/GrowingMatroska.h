#pragma once

#include <QString>

class QIODevice;
struct mpv_handle;
struct mpv_stream_cb_info;

/// Matroska and WebM files still being written (a download or a copy that
/// comes in as it plays), read through a stream of the app's own
/// ("vpgrowmkv://", mpv's stream_cb API) that hands mpv only whole parts of
/// the file, and waits at their end for more while the file still grows.
///
/// mpv's own reader waits 2 s at the end of a file that grows, and then
/// takes what it has for the end. A download written in pieces 2 s or more
/// apart (one every 2 s at 0.6 times the playing speed) met that end in the
/// middle of a cluster, the part of the file that holds a few seconds of
/// picture and sound: mpv's Matroska reader had read half a frame, and when
/// the rest came it read on from the middle of it, took that for damage
/// ("Corrupt file detected. Trying to resync"), and skipped to the next
/// cluster. Playback jumped seconds ahead 4-5 times a minute, its sound's
/// times jumped with it, it stood still 23 times without a word, and it
/// ended a second short, told as cut short, though the whole file had come
/// (mpv 0.37; mpv alone does the same). Pieces 0.5 s or 1 s apart never let
/// mpv's 2 s wait run out, and other formats are read on at that end
/// (MpvPlayer::onDownloadEdge()).
///
/// Through this stream mpv reads up to the end of the last whole top-level
/// element (a cluster, as written, with its size: a download of any
/// Matroska file; in a cluster of no stated size, written live, the end of
/// its last whole frame), and there the read waits while the file still
/// grows. mpv's playback meanwhile waits for it (its paused-for-cache,
/// which the player says, MpvPlayer::onPausedForCache()). Once the file has
/// not grown for kStillComingMs, all of it can be read, and its end is the
/// end: as mpv's own reader takes it, a stalled download is met as an edge
/// (MpvPlayer::onDownloadEdge()). Once its Segment is all there, its end
/// is the end at once, with no wait. A seek of the player's ends a wait at
/// once (wake()), so the seek doesn't wait for the next cluster; mpv's stop
/// ends it too (the stream's cancel).
///
/// Only a file that states more than it holds (its Segment, of a size it
/// states, ends past the file's end) and was written to within the last
/// 30 s goes through it (isStillBeingWritten()); a whole file, or one cut
/// short long ago, is read by mpv as before. The file on disk is never
/// changed.
///
/// Raw video recordings still being written (H.263, H.261, MPEG-4 Part 2,
/// MPEG-1/2 and AV1 with no container: a video call's or a camera's) go
/// through the same stream, all of the file as it is ("vpgrowraw://",
/// rawStreamUrl()), for its end alone: there the read waits only while
/// the file still grows, and once it has stopped, the end is the end at
/// once. mpv's own reader, once it has seen a file grow, waits at every
/// end it meets from then on, 10 reads of 0.2 s each ("File is apparently
/// being appended to, will keep retrying with timeouts"), for as long as
/// the file is open: in a recording that had grown and then stopped, Right
/// to its end showed the last picture 8 to 18 s later, and playback ended
/// there as late (mpv 0.37; tst_player
/// rawVideoSkipToAStoppedRecordingsEndLandsAtOnce). Its reads go through
/// the system's own file reads, not a C runtime's: under Wine, whose C
/// runtime reads nothing more of a file once a read has met its end, the
/// stream reads what came since all the same (the Windows build's
/// tst_player under Wine 9.0: the growing raw video tests, whose skips
/// waited 17.5 s each through mpv's own reader, pass with no such wait:
/// 20 rows in 28 s).
///
/// MPEG-TS recordings still being written (a TV or screen recording) go
/// through it the same way ("vpgrowts://", tsStreamUrl()), but their end
/// waits only once the stream has seen the file grow, and from when it
/// grew, as its drive dates it: FFmpeg reads to a TS file's end as it
/// opens it. In the real app a skip to the end of a 30 s recording that
/// had grown and stopped took 14 s through mpv's own reader; now 20 to
/// 30 ms (with MpvPlayer::lookForTsGrowth() for its length; tst_player
/// tsSkipToAStoppedRecordingsEndLandsAtOnce, tst_matroska_start
/// growingTsStreamWaitsOnlyOnceSeenToGrow).
namespace growingmkv {

/// How long a file still being written may go without growing and still
/// count as coming: a little more than the 2 s between the pieces of the
/// download above. Past it, the stream lets mpv read all there is, and its
/// end (a download that stopped). MpvPlayer's looks at a growing file
/// count it as still coming as long (afterGrowthLook()).
constexpr int kStillComingMs = 3000;

/// How long ago a file may last have been written to and still be in
/// the middle of being written as it opens (MpvPlayer's kDownloadStallMs).
constexpr int kWrittenWithinMs = 30000;

/// Where the whole parts of a Matroska file end, read as it grows: the
/// EBML header, the Segment's header, then its top-level elements (each
/// cluster, the cues, tags, ...) one after another, each counted once
/// all its bytes are there; in a cluster of no stated size, its frames
/// (and its other elements) one by one. update() reads on from where the
/// last call stopped, the headers alone, never the frames.
class WholeParts
{
public:
    /// Reads on in `file` (`size` bytes long now), at most `maxElements`
    /// headers, and returns where its whole part ends.
    qint64 update(QIODevice &file, qint64 size, int maxElements = 4096);

    /// Where the whole part ends, as the last update() found it.
    qint64 wholeTo() const { return m_wholeTo; }

    /// True once the file is all there (its Segment, of a size it states,
    /// ends within it), or isn't Matroska as this reads it (not EBML, a
    /// top-level element it doesn't know, a size that can't be): all of it
    /// counts as whole then, as mpv's own reader takes a file.
    bool allCounts() const { return m_state == State::Done || m_state == State::Lost; }

    /// True once the file is all there, as allCounts() says: its end is
    /// the end, though it grew a moment ago (not so a file this can't read).
    bool isAllThere() const { return m_state == State::Done; }

private:
    enum class State { Header, Segment, Top, InCluster, Done, Lost };
    State m_state = State::Header;
    qint64 m_next = 0;          // where the next element to look at starts
    qint64 m_wholeTo = 0;       // where the last whole one ends
    qint64 m_segmentEnd = -1;   // where the Segment ends; -1: no size stated
};

/// Whether the Matroska or WebM file at `path` is still being written:
/// its Segment, of a size it states, ends past the file's end, and the
/// file was written to within kWrittenWithinMs. Reads its first headers,
/// a few bytes each, itself: not as a look of MediaLength.h's, which a
/// test may hold up (tst_player cutShortLengthFoundAfterNextIsNotShown).
/// Never call it on the window's thread (a slow drive).
bool isStillBeingWritten(const QString &path);

/// Whether `path` is named as raw video that may be a recording still
/// being written: .h263 and .263, .h261, .m4v and .mp4v, .m1v, .m2v, .mp2v and
/// .mpv, .obu.
bool isRawVideoFileName(const QString &path);

/// Whether the file at `path`, named as raw video (isRawVideoFileName()),
/// is raw video still being written: written to within kWrittenWithinMs,
/// and not an MP4 (Apple's films are named .m4v too). Never call it on the
/// window's thread (a slow drive).
bool isRawVideoStillBeingWritten(const QString &path);

/// Whether the MPEG-TS file at `path` (named so: tsjoin::isTsFileName())
/// may be a recording still being written: written to within
/// kWrittenWithinMs. Read through the stream all of it as it is, as raw
/// video (tsStreamUrl()). Never call it on the window's thread (a slow
/// drive).
bool isTsStillBeingWritten(const QString &path);

/// Registers the "vpgrowmkv", "vpgrowraw", "vpgrowts" and "vpgrowline"
/// protocols on this mpv core (call once). False if libmpv refused any.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv's loadfile for the Matroska file at `path`; and for
/// the raw video recording at `path`, read as it is (rawStreamUrl()).
QString streamUrl(const QString &path);
QString rawStreamUrl(const QString &path);
/// ... and for the MPEG-TS recording at `path`, read as it is, as raw
/// video; but its end waits for more only once the stream has seen the
/// file grow since it opened (FFmpeg reads to a TS file's end as it opens
/// it, for its length).
QString tsStreamUrl(const QString &path);
/// ... and for a song at `path` that mpv is to read straight through, and
/// seeks in only among what it holds of it (localstreams::
/// isFlacOfBigFrames()): the same, but the stream can't seek, and a seek of
/// the player's ends no wait at its end (wake()). Nor can mpv read on once it
/// has met that end, so it waits there until the song is all there, or the
/// file has not grown for kWrittenWithinMs.
QString linearStreamUrl(const QString &path);
bool isLinearStreamUrl(const QString &url);

/// True if mpv opened `url` through this stream as an MPEG-TS recording
/// (tsStreamUrl()): its length is looked at again as it grows (MpvPlayer).
bool isTsStreamUrl(const QString &url);

/// True if mpv opened `url` (its stream-open-filename) through this stream,
/// either kind.
bool isStreamUrl(const QString &url);

/// A seek of the player's on this mpv core is coming: a read of its
/// stream that waits for more of the file returns now, at the end of a
/// whole part (mpv's reader takes that as an end, which the seek then
/// clears), so the seek doesn't wait for the next cluster to come.
/// `afterADrop`: what mpv read ahead is dropped first, which starts its
/// reader again where it stood, at the end it had met: the next read that
/// would wait returns too, if none waits now (that seek waited 3 s, until
/// the file stood still). Only right before the drop runs, once nothing
/// can refuse it (MpvPlayer::dropReadAhead()): that wake stays until a
/// read takes it, and one set for a drop that never ran ended the next
/// read at the download's edge at once, with no seek to clear that end.
/// Not so for another seek, which may run in what mpv holds, with no
/// read: the next read would meet the end too early, and a seek ahead of
/// it land at the end.
void wake(mpv_handle *mpv, bool afterADrop = false);

/// The drop that wake(mpv, true) was for didn't run: a wake of this mpv
/// core's streams that no read has taken yet goes.
void unwake(mpv_handle *mpv);

/// For tests (tst_player, tst_matroska_start): how many of this mpv core's
/// open streams (every core's: nullptr) hold a wake that no read has taken
/// yet (none once a read has run since the last wake(), or unwake());
/// how many times wake() was called with `afterADrop`, all cores, since
/// the program started; and the stream opened at `uri` (streamUrl()) as
/// mpv core `owner` opens it, with no libmpv: `info` gets its calls (mpv's
/// stream_cb API; 0, or an mpv error).
int wakesLeft(mpv_handle *mpv = nullptr);
int dropWakes();
int openForTests(mpv_handle *owner, const QString &uri, mpv_stream_cb_info *info);

/// For tests: how long the stream's file may go without growing and still
/// count as coming, in place of kStillComingMs (so that a test of a
/// recording that has stopped needn't wait 3 s); 0 puts that back.
void setStillComingForTests(int ms);

} // namespace growingmkv
