#include "MpvPlayer.h"
#include "MpvPlayerPrivate.h"
#include "MpvPlayerTestHooks.h"

#include "player/AmigaSound.h"
#include "player/CloudFiles.h"
#include "player/DiskHangs.h"
#include "player/DiskLooks.h"
#include "player/DssEnd.h"
#include "player/EngineClose.h"
#include "player/EndPlace.h"
#include "player/GrowingMatroska.h"
#include "player/LocalStreams.h"
#include "player/StartupTrace.h"
#include "player/MediaLength.h"
#include "player/MidiStream.h"
#include "player/MpvLogFile.h"
#include "player/Ra144TimeFix.h"
#include "player/ReadStops.h"
#include "player/RealAudio1.h"
#include "player/SoundChoice.h"
#include "player/SoundLength.h"
#include "player/TiVoClock.h"
#include "player/TsJoins.h"
#include "player/VrShader.h"
#include "player/WavHeaderFix.h"
#include "player/WindowsPaths.h"
#include "player/ContainerCrop.h"
#include "player/PlaybackPolicy.h"

#include <mpv/client.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QPointer>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QSettings>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QMetaObject>
#include <QMutex>
#include <QVariantMap>
#include <QWaitCondition>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <clocale>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

// Every seek: asked for, sent, taken by mpv, done, and where it landed. Off
// by default; QT_LOGGING_RULES="vp.seek.debug=true" turns it on (docs/
// seeking.md). Each line carries the wall clock's milliseconds mod 100000,
// as tst_seek's VP_SEEK_TRACE lines do, so the two can be read together.
Q_LOGGING_CATEGORY(lcSeek, "vp.seek", QtInfoMsg)

namespace {

qint64 seekLogClock()
{
    return QDateTime::currentMSecsSinceEpoch() % 100000;
}

// Observed property ids (reply_userdata of mpv_observe_property).
enum PropertyId : quint64 {
    PropPause = 1,
    PropDuration,
    PropTimePos,
    PropVolume,
    PropMute,
    PropIdle,
    PropVideoParams,
    PropHwdecCurrent,
    PropEofReached,
    PropVideoCrop,
    PropVideoDecParams,
    PropPausedForCache,
};
static_assert(PropDuration == MpvPlayer::kLengthReportId);
static_assert(PropVideoParams == MpvPlayer::kVideoSizeReportId);

// Command replies for loadfile carry this bit so they can be told apart;
// other commands and property writes use kOtherReply so failures get logged.
constexpr quint64 kLoadReplyTag = quint64(1) << 62;
constexpr quint64 kOtherReply = 1;
// Seek commands carry this bit and a number of their own, so the reply to
// the newest seek can be told from an older one's.
constexpr quint64 kSeekReplyTag = quint64(1) << 61;
// The word, in place of a reply, that mpv has taken a seek sent after a
// drop (sendSeekAfterADrop()), with the seek's number after it.
constexpr char kSeekTakenMessage[] = "video-player-seek-taken";
// The reply to the file-format read that checkLength() sends carries this
// bit and the file's generation, so a reply for a file already gone is
// dropped.
constexpr quint64 kFormatReplyTag = quint64(1) << 60;
// The same for the read of a new file's length when it has loaded.
constexpr quint64 kLengthReplyTag = quint64(1) << 59;
// The same for the read of its tracks that checkLength() sends.
constexpr quint64 kTracksReplyTag = quint64(1) << 57;
// The same for the read of the name mpv opened it by (a stream of the
// app's own, LocalStreams.h).
constexpr quint64 kOpenedAsReplyTag = quint64(1) << 56;
// The same for the read of a new file's picture size once its first picture
// is shown (isVideoSizeSettled()).
constexpr quint64 kVideoParamsReplyTag = MpvPlayer::kVideoSizeReadTag;
// A read by readMpvProperty() carries this bit and a number of its own.
constexpr quint64 kReadReplyTag = quint64(1) << 55;
// The reply to putting pause back as it was after a file opened ahead
// (preload()): until it comes, mpv may still say paused.
constexpr quint64 kPauseBackReply = quint64(1) << 54;
// The read of the time of the file that played as another is asked for
// (forgetLastFilesTime()), with that file's generation.
constexpr quint64 kEndLookReplyTag = quint64(1) << 53;
// The replies to a stop and to a change of keep-open (sendStop(),
// applyKeepOpen()): until they come, mpv may yet end the file it plays
// (dropReadAhead()).
constexpr quint64 kStopReply = quint64(1) << 52;
constexpr quint64 kKeepOpenReply = quint64(1) << 51;
// The replies to the window's own Play and Pause (play(), pause(),
// togglePause()): until they come, and mpv has said what pause is since,
// what was asked last is the pause to go by (isPauseAsked()).
constexpr quint64 kPauseAskReply = quint64(1) << 50;
// A reach in a file read straight through (MpvPlayer::startReach()): mpv
// held paused for it, and its pause put back at its end, whose answer ends
// the wait for it; its file opened again from the start, with that
// loadfile's number; and its steps on.
constexpr quint64 kReachPauseReply = quint64(1) << 49;
constexpr quint64 kReachPauseBackReply = quint64(1) << 48;
constexpr quint64 kReopenReplyTag = quint64(1) << 47;
constexpr quint64 kReachHopReply = quint64(1) << 46;
// The read of mpv's decoders, for a file whose sound didn't play
// (soundchoice::noSoundDecodable()), with its generation.
constexpr quint64 kDecodersReplyTag = quint64(1) << 45;

// mpv lets go of a file within milliseconds of being asked for another, or a
// disk's read later: after so long, or less where the disk is known to hang,
// it can't (leaveStuckEngine()). Looked at again as often as the third. Each
// engine left keeps what it had read of its film until its disk answers, up
// to a few hundred MB: no more than so many of them.
constexpr int kLetGoMs = 1000;
constexpr int kLetGoOfHangingMs = 100;
constexpr int kLetGoAgainMs = 500;
constexpr int kMostEnginesLeft = 4;
// It answers at once then, waiting for the disk's thread with an ear for
// questions. One that takes longer is busy with something else.
constexpr int kLetGoAnswerMs = 200;
constexpr quint64 kLetGoReplyTag = quint64(1) << 43;
// The reply to a new hr-seek-demuxer-offset (tellDemuxerOffset()): not looked at.
constexpr quint64 kOffsetReply = quint64(1) << 44;

// What mpv is given to open in place of a link of a kind that the player
// doesn't open (playback::mayOpen()): no stream of anyone's, so its load
// fails, as a copy-protected file's does (LocalStreams.cpp, kNotOpened).
constexpr char kLinkNotOpened[] = "vplinknotopened://";

// setReadDelayForTests().
std::atomic<int> g_readDelayMs{0};

#ifdef VP_TEST_HOOKS
// setFileLookDelayForTests().
std::atomic<int> g_fileLookDelayMs{0};
// setPauseAfterDropForTests().
std::atomic<int> g_pauseAfterDropMs{0};
// setPauseAfterGrowthLookForTests().
std::atomic<int> g_pauseAfterGrowthLookMs{0};
// setDownloadStallForTests(); 0: kDownloadStallMs.
std::atomic<int> g_downloadStallMs{0};
// setRawLookBytesForTests(); < 0: kRawLookBytes.
std::atomic<qint64> g_rawLookBytes{-1};
// mpvtesthooks::setReadingWaitLimit().
std::atomic<int> g_readingWaitMaxMs{0};
// mpvtesthooks::setKeyframeLookWaitLimit(); < 0: kKeyframeLookWaitMs.
std::atomic<int> g_keyframeLookWaitMs{-1};
// mpvtesthooks::setPauseBeforeDrop().
std::atomic<int> g_pauseBeforeDropMs{0};
std::atomic<bool> g_pauseBeforeDropWhileHeld{false};
std::atomic<double> g_pauseBeforeDropSpeed{0.0};
std::atomic<int> g_pausesBeforeDropThatMetTheEnd{0};
// mpvtesthooks::holdQueuedUntilADrop().
std::atomic<bool> g_queuedWaitsForADrop{false};
// mpvtesthooks::readNextEndLandingAsTarget().
std::atomic<bool> g_endLandingReadsTarget{false};
// mpvtesthooks::readNextTsLandingEarly().
std::atomic<double> g_tsLandingEarlyBy{0.0};
// mpvtesthooks::openLink().
QString g_linkOpenedInTests;
// mpvtesthooks::refusedDrops(), wakesLeftAfterRefusedDrops().
std::atomic<int> g_refusedDrops{0};
std::atomic<int> g_wakesLeftAfterRefusedDrops{0};
// mpvtesthooks::holdKeyframeLook().
QMutex g_keyframeLookHoldLock;
QWaitCondition g_keyframeLookReleased;
bool g_keyframeLookHeld = false;

void waitWhileKeyframeLookHeld()
{
    QMutexLocker locker(&g_keyframeLookHoldLock);
    while (g_keyframeLookHeld)
        g_keyframeLookReleased.wait(&g_keyframeLookHoldLock);
}

// mpvtesthooks::setPauseBeforeDrop(): waits until mpv has met the end of
// the file playing (says so, held open there, or has ended it: nothing
// plays), or the pause's longest, if this is where it is asked for.
void pauseBeforeDropForTests(mpv_handle *mpv, bool held)
{
    const int maxMs = g_pauseBeforeDropMs.load();
    if (!maxMs || held != g_pauseBeforeDropWhileHeld.load())
        return;
    if (double speed = g_pauseBeforeDropSpeed.load(); speed > 0)
        mpv_set_property(mpv, "speed", MPV_FORMAT_DOUBLE, &speed);
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < maxMs) {
        int eof = 0;
        if (mpv_get_property(mpv, "eof-reached", MPV_FORMAT_FLAG, &eof) < 0 || eof) {
            ++g_pausesBeforeDropThatMetTheEnd;
            // A moment more: mpv has done with that end (sent its word).
            QThread::msleep(100);
            return;
        }
        QThread::msleep(5);
    }
}
#endif

// Lives as long as the program, on the window's thread (made by the first
// player): the answers of the threads that look at a file on disk are
// handed to it, never to a player that may be deleted meanwhile.
QObject *fileLookPostbox()
{
    static QObject *box = new QObject;
    return box;
}

#ifdef VP_TEST_HOOKS
// The test hooks' state, test builds only (src/CMakeLists.txt), per player.
// Players live on the GUI thread, as their events and these calls do, so no
// lock.
struct TestHolds
{
    // holdReadAnswersForTests(): whether answers are held, and those held,
    // in the order mpv sent them, each ready to be passed on.
    bool holdReads = false;
    std::vector<std::function<void()>> answers;
    // holdPlaybackRestartsForTests(): whether restarts are held, and how
    // many are (this file's).
    bool holdRestarts = false;
    int heldRestarts = 0;
    // mpvtesthooks::holdPauseBack(): whether putting pause back after a file
    // opened ahead waits, and that step, while it does.
    bool holdPauseBack = false;
    std::function<void()> pauseBack;
    // mpvtesthooks::holdQueuedUntilADrop(): stops and keep-open changes,
    // each ready to be sent to mpv, in the order the window sent them.
    std::vector<std::function<void()>> sentAtADrop;
    // holdStopEndsForTests(): whether ends said as stopped wait until mpv
    // has nothing more to report, and the one waiting.
    bool holdStopEnds = false;
    std::optional<std::pair<mpv_event, mpv_event_end_file>> heldStopEnd;
    // mpvtesthooks::holdFormatAnswer(): whether mpv's answer to the
    // file-format read (checkLength()) waits, and that answer, while it does.
    bool holdFormat = false;
    std::function<void()> formatAnswer;
    // mpvtesthooks::readRendererLine(): the player's own reading of one,
    // which only the player can call (set as it is made).
    std::function<void(const char *, const char *)> readRendererLine;
};
std::map<const MpvPlayer *, TestHolds> g_testHolds;
#endif
// A read that finds no picture size, where the last file had one, is made
// again this often, this many times in all, before the file counts as one
// without video.
constexpr int kVideoParamsRetryMs = 50;
constexpr int kVideoParamsReads = 20;

// A keyframe seek that hasn't shown its picture after this long no longer
// holds back the seeks that wait for it (a picture that never comes).
constexpr qint64 kSeekWaitMaxMs = 1500;

// A seek mpv took but did nothing with (a stream that can't be seeked to
// there: a live stream, a pipe) sends no playback-restart. Once mpv has had
// this long since it took the seek and isn't seeking, the seek is over.
constexpr qint64 kSeekIgnoredMs = 1000;
constexpr int kSeekCheckMs = 250;
// A file found cut short is looked at this often while it plays or is
// paused (lookForCutGrowth()): a download still being written grows, and
// its new length shows a second later.
constexpr int kCutGrowthLookMs = 1000;
// A file written live that nothing has been written to for this long is
// taken for a finished recording (lookForLiveLength()). Twice as long as
// recorders write apart: FFmpeg's and OBS's Matroska writer starts a new
// cluster after 5 s at most. One seen to grow may be written more slowly
// (a download): it is waited for longer (growingmkv::kWrittenWithinMs).
constexpr int kLiveSettledMs = 10000;
// A file still being written that mpv has read to its old end reads on
// once playback comes this near that end (readOnIfMpvHeldAnOldEnd()): a
// few looks before it, at four times the speed too.
constexpr double kReadOnAheadSeconds = 8;
// A file still being written (found cut short, and grown since) is read
// only this far ahead of playback (mpv's cache-secs, for this file alone:
// on a network drive mpv's cache reads ahead as far as the file goes),
// until it is whole (limitReadAhead()).
constexpr double kGrowingReadAheadSeconds = 2;
// Playback that catches up with a file still being written waits at the
// end of what has come (onDownloadEdge()), as long as a look at the file
// has seen it grow within this long; then it ends there, cut short.
// Seconds without a byte are common on a slow or busy connection (a
// torrent, a share on Wi-Fi); half a minute is a download that stopped.
constexpr int kDownloadStallMs = 30000;
// Waiting there, it plays on once this much more has come (enoughCameAtEdge():
// a few seconds, not a second at a time, each read on a seek with a gap in
// its sound), once the file is whole, or, once the download stops, with
// what came.
constexpr double kDownloadResumeSeconds = 4;
// So too where playback outruns a download that still comes, slower than it
// plays, before it reaches the edge (onPausedForCache()): it waits until
// that much is in, reading this much further ahead meanwhile.
constexpr double kCacheWaitReadAheadSeconds = kDownloadResumeSeconds + 1;
// ... if this many looks at it saw it grow, none between finding it no
// bigger for growingmkv::kStillComingMs (3 s; afterGrowthLook()): one that
// has stopped (or comes in bursts, seconds apart) meets the edge
// (onDownloadEdge()) once mpv's reader has waited 2 s there (the app's
// reader of a Matroska one, 3 s), and waits there as above.
constexpr int kStillComingLooks = 2;
// mpv's own cache-pause-wait (the app sets none), set back to after that.
constexpr double kMpvCachePauseWaitSeconds = 1;
// Read on from there, playback has moved on this far from where it waited
// once it says it waits no more (applyTimePos()).
constexpr double kPlaysOnFromEdgeSeconds = 0.25;

// How many of the newest bytes of a raw video recording still being
// written rawWrittenSeconds() looks at for the pictures written since its
// count. 2 MB: a dozen pictures or more of 4K at 50 Mbit/s, read in a
// millisecond or two from the disk cache, where the recording has just
// put them.
constexpr qint64 kRawLookBytes = 2 * 1024 * 1024;

// kRawLookBytes, or a test's (setRawLookBytesForTests()).
qint64 rawLookBytes()
{
#ifdef VP_TEST_HOOKS
    if (const qint64 bytes = g_rawLookBytes.load(); bytes >= 0)
        return bytes;
#endif
    return kRawLookBytes;
}

// kDownloadStallMs, or a test's (setDownloadStallForTests()).
int downloadStallMs()
{
#ifdef VP_TEST_HOOKS
    if (const int ms = g_downloadStallMs.load())
        return ms;
#endif
    return kDownloadStallMs;
}

// A song that states no length, and that nothing has been written to for
// this long, is taken for finished, and counted (countFramesIfNeeded()).
constexpr int kSongSettledMs = 10000;

// How long ago the file was last written to, as its drive says. One
// written to within downloadStallMs() may still be being written.
qint64 msSinceWritten(const QFileInfo &info)
{
    return info.lastModified().msecsTo(QDateTime::currentDateTimeUtc());
}

// What a file whose header states its length holds of it: the count that
// fits mpv's file-format for it, MPEG audio, AVI or a song (SoundLength.h).
std::optional<soundlength::Count> countHeadersWord(const QString &format, const QString &path,
                                                   const std::function<bool()> &goOn)
{
    if (soundlength::counts(format))
        return soundlength::count(format, path, goOn);
    if (format.contains(QLatin1String("avi"))) {
        const std::optional<medialength::AviCount> count = medialength::countAvi(path, goOn);
        return count ? std::optional<soundlength::Count>({count->seconds, count->claimedSeconds, count->wholeBytes, false})
                     : std::nullopt;
    }
    const std::optional<medialength::MpegAudioCount> count = medialength::countMpegAudio(path, goOn);
    return count ? std::optional<soundlength::Count>({count->seconds, count->claimedSeconds, count->wholeBytes, false})
                 : std::nullopt;
}

// A seek in a raw Motion JPEG file waits for the file's first picture
// (seekTo()) at most this long, from the first seek that waits: a picture
// that never comes (a stalled network drive or disk) must not keep seeking
// held. Then the seek goes, as in any other file. Measured from a seek as
// the file loads to its first picture, on 4 cores: 10-30 ms idle, under
// 0.1 s beside twice as many busy processes as cores, and 1.35 s at most
// there with mpv reading 150 MB of a 1080p file before it plays (cache
// and demuxer-cache-wait, as tst_player sets them); so well over three
// times the slowest seen.
constexpr int kFirstPictureWaitMaxMs = 5000;

// A seek past what mpv has read of a file it reads straight through (a
// chained Ogg recording, LocalStreams.h) waits until mpv has read this far
// past its target, or the whole file (seekTo()), looked at this often. It
// waits kReadingWaitMaxMs at most, from the first seek that waits: a disk
// or network drive that stalls must not keep the seek held. Then it goes
// as far as mpv has read (a second short of it). Measured from a seek as the file
// loads to mpv having read that far, on 4 cores: 1.8-2.0 s for 2:13:20 in
// a 2.5-hour recording, 3.2-3.4 s for 3:43:20 in a 4-hour one (about
// 100 MB); a slow disk or network drive takes longer.
constexpr double kReadPastSeek = 1.0;
constexpr int kReadingLookMs = 50;
constexpr int kReadingWaitMaxMs = 20000;
// ... or until mpv has read nothing more for this long (checkReading()).
constexpr qint64 kReadingStillMs = 2000;
// A step on through a file longer than what mpv holds (MpvPlayer::hopOn()):
// the next one, or the seek, waits for it to land, this long at most. mpv
// reads no further once it holds this share of all it may hold ahead.
constexpr qint64 kReachHopWaitMs = 2000;
constexpr double kHoldsAllItMay = 0.9;

// In an MPEG-TS file with HEVC video, exact seeks start this much further
// back than the longest gap between its keyframes (lookForKeyframeGap()):
// FFmpeg's search lands on a picture by when it is decoded, which comes
// before when it is shown (B-frames), and up to a picture after the time
// asked.
constexpr double kKeyframeGapMargin = 1.0;
// An exact seek asked before that look has answered waits for it this long
// at most (seekTo()), from the first seek that waits. With FFmpeg 8 (the
// Windows and Mac builds') such a seek, with no offset yet, into a film's
// last stretch after its last random-access picture decoded nothing: the
// film lost its picture there, played on as sound alone, and ended (a film
// with no sound ended at once, and the next file played). The way back
// after Undo of a cleared list, or a move back, seeks as the file opens,
// before the look has even started (a file named as MPEG-TS waits for
// mpv to say what it holds first, tens of milliseconds); a slow drive
// keeps it longer. The look
// reads a few megabytes from the file's start (5 keyframes), milliseconds
// on a local disk.
constexpr int kKeyframeLookWaitMs = 3000;
// ... and then, until it answers, it and the exact seeks after it start
// this far back: further than x265's default gap between keyframes (250
// pictures, 10.4 s at 24 a second) with kKeyframeGapMargin.
constexpr double kUnknownGapOffset = 12.0;

// FLAC in Ogg (.oga): FFmpeg's Ogg reader (6.1 to 9.1 and its master)
// times only the packet that ends a page; it times the others by counting
// on from where it was asked to start. Each packet it has read goes into
// FFmpeg's list of places (its generic index) with the place of its page,
// so once a stretch has been played every entry but one per page is a
// later time paired with the start of an earlier stretch. A seek back into
// it, or forward into what mpv has read ahead, starts at the page and
// counts from the entry's time: the sound plays from the page's start,
// up to a page (1 s as FFmpeg writes them, 0.34 s as the flac tool does)
// before the place asked for, while the clock shows that place, and the
// clock steps back to the sound at the next page. Exact seeks there start
// this much earlier (mpv's hr-seek-demuxer-offset): mpv decodes that
// mis-timed page and drops it as before the target, and lands by the next
// page's own time (tst_player oggFlacSkipLandsWhereTheClockSays). Ogg
// Vorbis and Opus time a page's first packet themselves, and FLAC files
// aren't read through Ogg: neither needs it. Decoding 2 s more of FLAC
// takes about a millisecond. An exact seek asked before mpv has said the
// file's format waits for it in a file named as Ogg (seekTo()), so it
// starts earlier too.
constexpr double kOggFlacOffset = 2.0;

// Speex in Ogg (.spx, and .ogg or .oga holding Speex): the same as FLAC
// above (FFmpeg's Speex code times a page's first packet only at the very
// start of the file), but its pages are longer. A page holds up to 255
// packets of one or more 20 ms frames: 1 s as FFmpeg writes them, about 1
// to 2 s as speexenc writes ordinary speech, 5.1 s at its lowest bitrates
// and with VBR over quiet stretches, 10.2 s with two frames to a packet
// there, and 14.5 to 15.2 s with three or more, the longest it writes (its
// pages end at about 4 KB; only digital silence with VAD and DTX makes
// longer ones, and an early start there is silent). Skips landed up to a
// page early (9.8 s), and where the page held more than a few seconds the
// clock landed early too; 2 s and 6 s fell short, and 11 s with 15 s
// pages (tst_player oggSpeexSkipLandsWhereTheClockSays). Not beside a
// moving picture (useOggPageOffset()). Decoding 16 s more of Speex added
// 20 to 40 ms to an exact seek.
constexpr double kOggSpeexOffset = 16.0;

// kKeyframeLookWaitMs, or a test's (mpvtesthooks::setKeyframeLookWaitLimit()).
int keyframeLookWaitMs()
{
#ifdef VP_TEST_HOOKS
    if (const int ms = g_keyframeLookWaitMs.load(); ms >= 0)
        return ms;
#endif
    return kKeyframeLookWaitMs;
}

// A name MPEG-TS files go by (MediaFiles.cpp): TV recorders' and capture
// cards' .ts, .tp and .trp, cameras' and Blu-ray's .mts, .m2ts and .tod.
bool hasTsName(const QString &path)
{
    static const QStringList kTsSuffixes{"ts", "m2t", "m2ts", "mts", "tp", "trp", "tod", "tts"};
    return kTsSuffixes.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

// Named as an Ogg file, sound or film: FLAC or Speex in it needs an earlier
// start to its exact seeks (useOggPageOffset()), which the file's format
// and tracks tell, a moment after it opens (seekTo()).
bool hasOggName(const QString &path)
{
    static const QStringList kOggSuffixes{"ogg", "oga", "ogv", "ogx", "ogm", "opus", "spx", "axa", "axv"};
    return kOggSuffixes.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

// An exact seek that shows a picture more than this after its target landed
// on a later keyframe: the demuxer (MPEG-TS, MPEG-PS) can't find the one
// before the target. Seeks then start this much earlier (mpv's
// hr-seek-demuxer-offset), growing until they land, up to kMaxDemuxerOffset.
constexpr double kLateSeek = 0.3;
constexpr double kMaxDemuxerOffset = 60.0;
// Seeks again from further back after a late landing this many times at
// most, the offset at least doubling each time (2, 4, 8, 16, 32, 60 s), so a
// keyframe up to a minute before the target is found. From 2, 4 and 8 s only
// (three tries), a seek to 9 s in a film with a keyframe every 10 s (at 0,
// 10 and 20 s) showed 10 s each time, and stayed there, 1 s late (tst_player
// exactSeekInTransportStreamPastItsLastKeyframeLands).
constexpr int kMaxLateRetries = 6;
// A seek to before this in a file whose places FFmpeg finds by the clock
// (MpvPlayer::sendSeek()) starts from the file's first byte, so it can't land
// late, and no retry is made there.
constexpr double kNearTheStart = 1.0;
// An exact seek in MPEG-TS that showed a picture well before its target
// (MpvPlayer::endSeek()), or one to its end that showed none at all
// (MpvPlayer::checkOwnSeek()): seeks again from further back this many
// times at most, the offset doubling from 2 s (2, 4, 8, 16, 32, 60 s), so a
// last keyframe up to a minute before the end is found. Each landing that
// comes out where the one before did, within this, is the file's last
// picture (its sound goes on past it, or its length was counted long): no
// more.
constexpr int kMaxEarlyRetries = 6;
constexpr double kSameLanding = 0.02;
constexpr double kNoPictureOffset = 2.0;

// A file with nothing decoded by its end has nothing to play, also after a
// seek that landed at least this long before that end: further back than any
// last keyframe looked for (above; Private::endIfNothingPlayed()).
constexpr double kNothingPlayedSeekSeconds = 60.0;

// How long a file that may have played nothing is looked at once more
// (Private::lookOnceMore()): most say within a few hundredths of a second.
constexpr int kLookOnceMoreMs = 3000;

// mpv's own seek to the last frame after such a seek landed, which says the
// seek showed no picture: looked at this often, this long
// (MpvPlayer::checkOwnSeek()).
constexpr int kOwnSeekLookMs = 50;
constexpr qint64 kOwnSeekWatchMs = 2000;

// Paused on sound alone, mpv's time after an exact seek reads short of the
// target by the sound output's buffer: 0.2 s with ao=null (mpv's
// audio-buffer), times the speed (0.32 s at 2x). The place is the target
// (m_seekHeld) only when mpv reads at most this much short; further short,
// the seek didn't move the sound (a still picture with no sound has no
// length to clamp to: Right would count up from nothing), and the place is
// where mpv says. Well under the shortest jump (5 s).
constexpr double kHeldShortfall = 1.0;

// mpv parses string arguments the same way in every version; seconds are
// passed as text in the C locale.
QString secondsArg(double seconds)
{
    return QString::number(seconds, 'f', 3);
}

// ---- QVariant <-> mpv_node ------------------------------------------------
// Nodes built here own their memory through `NodeBuilder`; nodes returned by
// mpv are freed with mpv_free_node_contents by the caller.

class NodeBuilder
{
public:
    explicit NodeBuilder(const QVariant &v) { build(&m_root, v); }
    ~NodeBuilder() { destroy(&m_root); }
    NodeBuilder(const NodeBuilder &) = delete;
    NodeBuilder &operator=(const NodeBuilder &) = delete;
    mpv_node *node() { return &m_root; }

private:
    static char *dupString(const QString &s)
    {
        const QByteArray utf8 = s.toUtf8();
        char *out = new char[utf8.size() + 1];
        std::copy(utf8.constData(), utf8.constData() + utf8.size() + 1, out);
        return out;
    }

    static void build(mpv_node *dst, const QVariant &v)
    {
        switch (v.typeId()) {
        case QMetaType::Bool:
            dst->format = MPV_FORMAT_FLAG;
            dst->u.flag = v.toBool() ? 1 : 0;
            return;
        case QMetaType::Int:
        case QMetaType::LongLong:
        case QMetaType::UInt:
        case QMetaType::ULongLong:
            dst->format = MPV_FORMAT_INT64;
            dst->u.int64 = v.toLongLong();
            return;
        case QMetaType::Double:
        case QMetaType::Float:
            dst->format = MPV_FORMAT_DOUBLE;
            dst->u.double_ = v.toDouble();
            return;
        case QMetaType::QVariantList:
        case QMetaType::QStringList: {
            const QVariantList list = v.toList();
            auto *arr = new mpv_node_list{};
            arr->num = int(list.size());
            arr->values = new mpv_node[list.size()];
            arr->keys = nullptr;
            for (int i = 0; i < list.size(); ++i)
                build(&arr->values[i], list[i]);
            dst->format = MPV_FORMAT_NODE_ARRAY;
            dst->u.list = arr;
            return;
        }
        case QMetaType::QVariantMap: {
            const QVariantMap map = v.toMap();
            auto *m = new mpv_node_list{};
            m->num = int(map.size());
            m->values = new mpv_node[map.size()];
            m->keys = new char *[map.size()];
            int i = 0;
            for (auto it = map.cbegin(); it != map.cend(); ++it, ++i) {
                m->keys[i] = dupString(it.key());
                build(&m->values[i], it.value());
            }
            dst->format = MPV_FORMAT_NODE_MAP;
            dst->u.list = m;
            return;
        }
        default:
            if (!v.isValid()) {
                dst->format = MPV_FORMAT_NONE;
                return;
            }
            dst->format = MPV_FORMAT_STRING;
            dst->u.string = dupString(v.toString());
            return;
        }
    }

    static void destroy(mpv_node *n)
    {
        switch (n->format) {
        case MPV_FORMAT_STRING:
            delete[] n->u.string;
            break;
        case MPV_FORMAT_NODE_ARRAY:
        case MPV_FORMAT_NODE_MAP: {
            mpv_node_list *l = n->u.list;
            for (int i = 0; i < l->num; ++i) {
                destroy(&l->values[i]);
                if (l->keys)
                    delete[] l->keys[i];
            }
            delete[] l->values;
            delete[] l->keys;
            delete l;
            break;
        }
        default:
            break;
        }
        n->format = MPV_FORMAT_NONE;
    }

    mpv_node m_root{};
};

QVariant nodeToVariant(const mpv_node *n)
{
    switch (n->format) {
    case MPV_FORMAT_STRING:
    case MPV_FORMAT_OSD_STRING:
        return QString::fromUtf8(n->u.string);
    case MPV_FORMAT_FLAG:
        return bool(n->u.flag);
    case MPV_FORMAT_INT64:
        return qlonglong(n->u.int64);
    case MPV_FORMAT_DOUBLE:
        return n->u.double_;
    case MPV_FORMAT_NODE_ARRAY: {
        QVariantList list;
        for (int i = 0; i < n->u.list->num; ++i)
            list.append(nodeToVariant(&n->u.list->values[i]));
        return list;
    }
    case MPV_FORMAT_NODE_MAP: {
        QVariantMap map;
        for (int i = 0; i < n->u.list->num; ++i)
            map.insert(QString::fromUtf8(n->u.list->keys[i]),
                       nodeToVariant(&n->u.list->values[i]));
        return map;
    }
    default:
        return {};
    }
}

MpvPlayer::EndReason toEndReason(mpv_end_file_reason r)
{
    switch (r) {
    case MPV_END_FILE_REASON_EOF: return MpvPlayer::EndReason::Eof;
    case MPV_END_FILE_REASON_STOP: return MpvPlayer::EndReason::Stop;
    case MPV_END_FILE_REASON_QUIT: return MpvPlayer::EndReason::Quit;
    case MPV_END_FILE_REASON_ERROR: return MpvPlayer::EndReason::Error;
    case MPV_END_FILE_REASON_REDIRECT: return MpvPlayer::EndReason::Redirect;
    }
    return MpvPlayer::EndReason::Stop;
}

void setOption(mpv_handle *mpv, const char *name, const char *value)
{
    const int err = mpv_set_option_string(mpv, name, value);
    if (err < 0)
        qWarning("mpv: could not set option %s=%s: %s", name, value, mpv_error_string(err));
}

// Sets the first of `names` this libmpv knows (options renamed across versions).
void setOptionAnyName(mpv_handle *mpv, const QStringList &names, const char *value)
{
    for (const QString &name : names) {
        if (mpv_set_option_string(mpv, name.toUtf8().constData(), value) >= 0)
            return;
    }
    qWarning("mpv: could not set option %s=%s", qPrintable(names.join(QLatin1Char('/'))), value);
}

QString appVersion()
{
    return QCoreApplication::applicationVersion();
}

// A count of a file's length that gave no answer because it was told to
// stop: says so, and why (`live` is the generation the player is at now;
// all ones once it is closed). The checks that quit the app mid-count
// (tests/tools/quit_during_count.py, the PC check kit) look for this line:
// it shows that the count still ran at the quit, and was stopped by it.
void sayIfStopped(const QString &path, quint64 live, quint64 generation)
{
    if (live == generation)
        return;   // not stopped: the file has no length to count
    qInfo("mpv: stopped counting the length of %s: %s", qPrintable(QFileInfo(path).fileName()),
          live == ~quint64(0) ? "the player closed" : "another file started");
}

// Whether mpv opened a file by `url` (its stream-open-filename) through one
// of the app's streams that read it straight through, never seeked in by
// FFmpeg: a chained Ogg recording's, PS2 music's or xWMA's (RealAudio1.h,
// linearStreamUrl()), dictation's (DssEnd.h) or a TiVo recording's whose
// clock rolls over (TiVoClock.h). mpv seeks only among what it has read of
// it.
bool readStraightUrl(const QString &url)
{
    return realaudio1::isLinearStreamUrl(url) || growingmkv::isLinearStreamUrl(url) || dssend::isStreamUrl(url)
           || tivoclock::isStreamUrl(url);
}

// Raw aptX, aptX HD and SBC (mpv's file-format), counted as raw video is
// (medialength::countBluetoothSound()): for the log's words alone.
bool isRawBluetoothSound(const QString &format)
{
    return format == QLatin1String("aptx") || format == QLatin1String("aptx_hd") || format == QLatin1String("sbc");
}

// A link of a kind the player doesn't open that a test asks for all the
// same (mpvtesthooks::openLink()); in the app, none.
bool openedInTests([[maybe_unused]] const QString &link)
{
#ifdef VP_TEST_HOOKS
    return !g_linkOpenedInTests.isEmpty() && link == g_linkOpenedInTests;
#else
    return false;
#endif
}

} // namespace

MpvPlayer::Private::Private(MpvPlayer *player, Mode mode)
    : q(player)
    , m_mode(mode)
{
    makeEngine();
    makeTimers();
    startEngine();

    if (mode == Mode::Render) {
        // Codecs whose hardware decoder already failed on this computer go
        // straight to software (PlaybackPolicy.h, hwdecmemory).
        if (char *codecs = mpv_get_property_string(m_mpv, "hwdec-codecs")) {
            m_defaultHwdecCodecs = QString::fromUtf8(codecs);
            mpv_free(codecs);
        }
        QSettings settings;
        m_hwdecFailedCodecs = playback::hwdecmemory::load(
            settings, appVersion(), QDateTime::currentDateTimeUtc());
        m_hwdecSuspects = playback::hwdecmemory::anySuspect(settings);
        if (!m_hwdecFailedCodecs.isEmpty())
            applyHwdecCodecs();
    }
}

void MpvPlayer::Private::makeEngine()
{
    // libmpv refuses to work with a non-C numeric locale, and Qt sets the
    // locale from the environment when the application object is created.
    std::setlocale(LC_NUMERIC, "C");

    m_mpv = mpv_create();
    if (!m_mpv)
        qFatal("mpv_create() failed");
#ifdef VP_TEST_HOOKS
    g_testHolds[q].readRendererLine = [this](const char *prefix, const char *text) {
        readRendererLine(prefix, text);
    };
#endif

    if (m_mode == Mode::Render) {
        setOption(m_mpv, "vo", "libmpv");
        // A hardware decoder that fails must cost as little as possible
        // (PlaybackPolicy.h): one decoder mode on macOS, and software after
        // its first failed frame rather than its third. Frames sent to the
        // failed decoder are decoded again in software, so none are lost.
        setOption(m_mpv, "hwdec", playback::hwdecOption().toUtf8().constData());
        setOptionAnyName(m_mpv, playback::softwareFallbackOptionNames(), "yes");
        // Otherwise mpv_render_context_render() waits for each frame's
        // display time, which would stall the GUI thread it runs on
        // (render.h, mpv_render_context_render).
        setOption(m_mpv, "video-timing-offset", "0");
        // HDR video (phones film HLG, HDR10 and Dolby Vision) is fitted to
        // the screen's brightness with the BT.2390 curve on every renderer
        // (docs/hdr.md). mpv's "auto" is BT.2390 in its "gpu" renderer, which
        // older libmpv (Linux CI's) draws with, but "spline" in "gpu-next",
        // which the render API has used by default since November 2026 (the
        // Windows and macOS builds' libmpv): there HDR's white came out at
        // half the screen's brightness, and every phone video looked dim and
        // dull (tests/tst_hdr_colour.cpp measures it).
        setOption(m_mpv, "tone-mapping", "bt.2390");
#ifdef Q_OS_MACOS
        // VideoToolbox's frames reach the renderer as rectangle textures.
        // libplacebo (7.387) can't scale a 4:2:2 one's chroma: its shader
        // asks a rectangle texture's size in a way macOS's OpenGL refuses,
        // and the picture of ProRes and of cameras' 10-bit H.264 stayed
        // black. Frames in 4:2:0, 10 bits (what HDR video is anyway) have no
        // such trouble: VideoToolbox converts the rest to it as it decodes.
        setOption(m_mpv, "hwdec-image-format", "p010");
#endif
    } else {
        setOption(m_mpv, "vo", "null");
        setOption(m_mpv, "ao", "null");
    }
    setOption(m_mpv, "idle", "yes");
    setOption(m_mpv, "keep-open", "no");
    setOption(m_mpv, "terminal", "no");
    setOption(m_mpv, "config", "no");
    setOption(m_mpv, "osc", "no");
    setOption(m_mpv, "input-default-bindings", "no");
    setOption(m_mpv, "input-vo-keyboard", "no");
    setOption(m_mpv, "ytdl", "no");
    // mpv's other built-in scripts too (PlaybackPolicy.h): none can be
    // reached here, and each cost a Lua interpreter per player. A name this
    // libmpv doesn't know is left out.
    for (const QString &name : playback::builtinScriptOffOptions())
        mpv_set_option_string(m_mpv, name.toUtf8().constData(), "no");
    setOption(m_mpv, "audio-client-name", "Video Player");
    // IAMF sound (YouTube's and Android's 3D audio, raw .iamf or in an MP4)
    // reaches mpv as an IAMF audio element's sub-streams, which mpv 0.42 and
    // later (the Mac's and the Windows build's libmpv) mark as "dependent"
    // and hide, as not playable on their own: with no other track, nothing
    // played ("No video or audio streams selected"). Shown, they are chosen
    // as mpv 0.41 and older choose them: the first sub-stream plays (all of
    // a stereo IAMF, the front pair of a 5.1 one), since mpv has no IAMF
    // mixer yet. Other files keep their tracks: mpv prefers a track that
    // isn't dependent (a Dolby Vision file's base layer, which still brings
    // its enhancement layer along). Older mpv lacks the option: nothing to
    // show there.
    mpv_set_option_string(m_mpv, "show-dependent-tracks", "yes");
}

void MpvPlayer::Private::makeTimers()
{
    m_pictureTrimCheck = new QTimer(q);
    m_pictureTrimCheck->setSingleShot(true);
    m_pictureTrimCheck->setInterval(kPictureTrimCheckMs);
    connect(m_pictureTrimCheck, &QTimer::timeout, q, [this] { checkPictureTrim(); });
    // The flat view turned before its file's first picture (lookVrView()).
    connect(q, &MpvPlayer::videoSizeSettled, q, [this] {
        if (q->isVrViewOn() && m_vrShaderLayout.isVr() && m_vrLook != vrview::Look())
            writeVrLook();
    });

    m_seekWatchdog = new QTimer(q);
    m_seekWatchdog->setSingleShot(true);
    m_seekWatchdog->setInterval(int(kSeekWaitMaxMs));
    connect(m_seekWatchdog, &QTimer::timeout, q, [this] {
        if (m_seeking && m_seekPending) {
            qCDebug(lcSeek, "[%05lld] #%llu showed no picture in %lld ms: the waiting seek goes now", seekLogClock(),
                    m_seekSerial, kSeekWaitMaxMs);
            m_seekPending = false;
            startSeek(m_pendingTarget, m_pendingExact);
            if (!m_seeking)
                emit q->positionChanged(m_position);   // skipped: the picture stays
        }
    });

    m_firstPictureWait = new QTimer(q);
    m_firstPictureWait->setSingleShot(true);
    m_firstPictureWait->setInterval(kFirstPictureWaitMaxMs);
    connect(m_firstPictureWait, &QTimer::timeout, q, [this] { endFirstPictureWait(false); });

    m_keyframeWait = new QTimer(q);
    m_keyframeWait->setSingleShot(true);
    connect(m_keyframeWait, &QTimer::timeout, q, [this] { endKeyframeWait(false); });

    m_readingWait = new QTimer(q);
    m_readingWait->setObjectName(QStringLiteral("readingWait"));   // found by tst_player
    m_readingWait->setInterval(kReadingLookMs);
    connect(m_readingWait, &QTimer::timeout, q, [this] { checkReading(); });

    m_seekCheck = new QTimer(q);
    m_seekCheck->setInterval(kSeekCheckMs);
    connect(m_seekCheck, &QTimer::timeout, q, [this] { checkSeekIgnored(); });

    m_fallbackCheck = new QTimer(q);
    m_fallbackCheck->setSingleShot(true);
    m_fallbackCheck->setInterval(1500);
    connect(m_fallbackCheck, &QTimer::timeout, q, [this] { checkDecoderAfterFallback(); });

    m_bitrateTimer = new QTimer(q);
    m_bitrateTimer->setInterval(1000);
    connect(m_bitrateTimer, &QTimer::timeout, q, [this] { estimateLengthFromBitrate(); });

    m_cutGrowthTimer = new QTimer(q);
    m_cutGrowthTimer->setSingleShot(true);
    m_cutGrowthTimer->setInterval(kCutGrowthLookMs);
    connect(m_cutGrowthTimer, &QTimer::timeout, q, [this] { lookForCutGrowth(); });
    m_tsLookTimer = new QTimer(q);
    m_tsLookTimer->setSingleShot(true);
    m_tsLookTimer->setInterval(kCutGrowthLookMs);
    connect(m_tsLookTimer, &QTimer::timeout, q, [this] { lookForTsGrowth(); });
    m_liveLookTimer = new QTimer(q);
    m_liveLookTimer->setSingleShot(true);
    m_liveLookTimer->setInterval(kCutGrowthLookMs);
    connect(m_liveLookTimer, &QTimer::timeout, q, [this] { lookForLiveLength(); });
    m_ownSeekTimer = new QTimer(q);
    m_ownSeekTimer->setInterval(kOwnSeekLookMs);
    connect(m_ownSeekTimer, &QTimer::timeout, q, [this] { checkOwnSeek(); });

    m_letGoTimer = new QTimer(q);
    m_letGoTimer->setSingleShot(true);
    connect(m_letGoTimer, &QTimer::timeout, q, [this] { leaveStuckEngine(); });

    // Where mpv itself says a file ended (EndPlace.h): without it, the place
    // the window last read counts (MPV_EVENT_END_FILE).
    QObject::connect(ReadStops::of(q), &ReadStops::endTaken, q, [this] {
        if (!m_atEnd && !m_seeking && m_fileWasLoaded && mpvHoldsTheEnd())
            applyEndReached(true);
    });
}

void MpvPlayer::Private::startEngine()
{
    observeProperties();

    // VP_MPV_LOG=v (or debug, info, ...) shows more of mpv's log.
    const QByteArray logLevel = qgetenv("VP_MPV_LOG");
    mpv_request_log_messages(m_mpv, logLevel.isEmpty() ? "warn" : logLevel.constData());

    // Called from mpv's threads: hop to ours and drain the event queue there.
    mpv_set_wakeup_callback(m_mpv, [](void *ctx) {
        auto *self = static_cast<Private *>(ctx);
        QMetaObject::invokeMethod(self->q, [self] { self->onWakeup(); }, Qt::QueuedConnection);
    }, this);

    startuptrace::mark("mpv options set");
    const int err = mpv_initialize(m_mpv);
    if (err < 0)
        qFatal("mpv_initialize() failed: %s", mpv_error_string(err));
    startuptrace::mark("mpv initialized");
    mpv_get_property(m_mpv, "cache-secs", MPV_FORMAT_DOUBLE, &m_cacheSeconds);
    if (char *version = mpv_get_property_string(m_mpv, "mpv-version")) {
        m_formatFilterTakesHdrData = playback::formatFilterTakesHdrData(QString::fromUtf8(version));
        mpv_free(version);
    }

    // MIDI files play through the app's own synthesizer (MidiStream.h).
    if (!midi::registerProtocol(m_mpv))
        qWarning("mpv: could not register the MIDI stream; MIDI files won't play");
    // ADPCM WAVs whose header misstates their bytes per second, so seeks
    // land where the clock says (WavHeaderFix.h), and RealMedia videos whose
    // RealAudio 14.4 sound FFmpeg stamped 0:00, so the sound survives a skip
    // (Ra144TimeFix.h): read through streams of the app's own, chosen as
    // mpv opens a file (LocalStreams.h).
    // And RealAudio's old format (".ra" 0xfd) through one that can't seek,
    // so that mpv's first seek doesn't lose its sound (RealAudio1.h).
    // And MPEG-TS joined from pieces whose clocks start again, so that it
    // has one clock and its whole length (TsJoins.h). And a Matroska film
    // still being downloaded a whole cluster at a time, so that mpv doesn't
    // take a cluster still being written for damage (GrowingMatroska.h).
    const bool wav = wavfix::registerProtocol(m_mpv);
    const bool rm = ra144fix::registerProtocol(m_mpv);
    const bool ra1 = realaudio1::registerProtocol(m_mpv);
    const bool ts = tsjoin::registerProtocol(m_mpv);
    const bool growing = growingmkv::registerProtocol(m_mpv);
    // And Olympus dictation, read straight through, so that FFmpeg 8.0 and
    // older keep its time, and end it at its last frame, not with a burst
    // (DssEnd.h).
    const bool dss = dssend::registerProtocol(m_mpv);
    // And Amiga IFF sound, read as an AIFF, so that its clock runs and
    // skips land (AmigaSound.h).
    const bool iff = amigasound::registerProtocol(m_mpv);
    // And a TiVo recording whose clock rolls over part-way, read with its
    // times moved on, so that its clock runs on and skips land
    // (TiVoClock.h).
    const bool ty = tivoclock::registerProtocol(m_mpv);
    // And sound that turns with the view, with other words for what its
    // channels are, so that mpv takes them (AmbisonicSound.h).
    const bool ambi = ambisonic::registerProtocol(m_mpv);
    // All or none: OnLoad may send a file to any of the nine, and a file
    // sent to one that isn't there wouldn't open at all. libmpv refuses a
    // protocol only for a name that it or another stream already has
    // (mpv_stream_cb_add_ro() in its client.c), which these nine don't.
    if (wav && rm && ra1 && ts && growing && dss && iff && ty && ambi) {
        m_localStreams = std::make_unique<localstreams::OnLoad>(m_mpv);
        if (!m_localStreams->ok())
            m_localStreams.reset();
    }
    if (!m_localStreams)
        qWarning("mpv: could not set up the app's own file streams; skips in some ADPCM WAVs land late, "
                 "360 films whose sound turns with the view play silent, "
                 "some RealVideo files lose their sound on a skip, old RealAudio files may play nothing, "
                 "joined MPEG-TS files show the length of their last piece, and dictation (.dss) may end in "
                 "a burst, and Amiga sound's clock may stand still, and skips in TiVo recordings whose "
                 "clock rolls over go astray");
    m_endPlaces = std::make_unique<endplace::Watch>(m_mpv);
    if (!m_endPlaces->ok()) {
        m_endPlaces.reset();
        qWarning("mpv: could not watch where files end; on a busy computer a whole file that warns near "
                 "its end may be called cut short");
    }
}

MpvPlayer::Private::~Private()
{
    // A count of a file's length still running (Motion JPEG pictures, MPEG
    // audio frames, AVI chunks, RealAudio packets) stops at its next check
    // (countFramesIfNeeded()): the app's exit waits for it otherwise.
    m_liveGeneration->store(~quint64(0));
    mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
    if (m_endPlaces)
        m_endPlaces->stopAsking();
    // Stops playback, then the app's file checks (m_localStreams), then the
    // core, on a thread of its own: one of mpv's threads may be stuck in a
    // read from a network share whose server went silent, and closing must
    // not wait for it (EngineClose.h). A moment's wait covers every other
    // close. Nothing of mpv's reaches this object any more: the wakeup
    // callback is gone above, and the app's streams have no player of
    // their own. Any MpvVideoWidget must have freed its render context
    // before this.
    // After a file played to its end (as --exit-on-end quits), mpv first
    // plays out the sound still queued: up to 0.75 s of a short WavPack
    // clip, whose blocks are 0.5 s long, in the format checks. No read can
    // be stuck then (the file was read to its end), so the wait is longer.
    engineclose::close(m_mpv, std::move(m_localStreams), std::move(m_endPlaces),
                       m_endedAtEof ? engineclose::kAfterEndWaitMs : engineclose::kWaitMs);
    m_mpv = nullptr;
#ifdef VP_TEST_HOOKS
    g_testHolds.erase(q);   // what is still held is dropped
#endif
}

MpvPlayer::MpvPlayer(Mode mode, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this, mode))
{
}

MpvPlayer::~MpvPlayer() = default;

// --- state ------------------------------------------------------------------

mpv_handle *MpvPlayer::handle() const { return d->m_mpv; }

void MpvPlayer::setMotionJpegCounting(qint64 quickCountBytes, bool count)
{
    d->m_motionJpegQuickCountBytes = quickCountBytes;
    d->m_motionJpegCounted = count;
}

MpvPlayer::Mode MpvPlayer::mode() const { return d->m_mode; }

QString MpvPlayer::currentFile() const { return d->m_currentFile; }

QString MpvPlayer::requestedFile() const { return d->m_lastRequested; }

bool MpvPlayer::isPaused() const { return d->m_paused; }

bool MpvPlayer::isPauseAsked() const { return d->m_pauseAsked.value_or(d->m_paused); }

bool MpvPlayer::isIdle() const { return d->m_idle; }

bool MpvPlayer::isStarting() const { return d->m_starting; }

bool MpvPlayer::isAtEnd() const { return d->m_atEnd || d->m_endBySeek; }

bool MpvPlayer::playedToEnd() const { return d->m_atEnd; }

bool MpvPlayer::isWaitingForDownload() const { return d->m_saidWaiting; }

bool MpvPlayer::isWaitingForDownloadEnd() const { return d->m_saidWaiting && d->m_waitingForEnd; }

double MpvPlayer::duration() const { return d->m_duration; }

bool MpvPlayer::isLengthEstimated() const { return d->m_durationEstimated; }

double MpvPlayer::position() const
{
    return (d->m_seeking || d->m_seekHeld || d->m_resumeHeld) ? d->m_seekTarget : d->m_position;
}

double MpvPlayer::shownPosition() const { return d->m_position; }

bool MpvPlayer::isSeeking() const { return d->m_seeking; }

bool MpvPlayer::canSeek() const { return d->m_seekSupport.canSeek; }

bool MpvPlayer::clockRuns() const { return d->m_seekSupport.clockRuns; }

bool MpvPlayer::isKeyframeSeek() const { return d->m_lastSeekWasKeyframe; }

double MpvPlayer::volume() const { return d->m_volume; }

bool MpvPlayer::isMuted() const { return d->m_muted; }

double MpvPlayer::volumeAsked() const { return d->m_volumeAskedKnown ? d->m_volumeAsked : d->m_volume; }

bool MpvPlayer::isMuteAsked() const { return d->m_muteAskedKnown ? d->m_muteAsked : d->m_muted; }

QSize MpvPlayer::videoSize() const { return d->m_videoSize; }

int MpvPlayer::videoSourceHeight() const { return d->m_videoSourceHeight; }

QSize MpvPlayer::videoFrameSize() const { return d->m_videoFrameSize; }

QSize MpvPlayer::storedFrameSize() const
{
    return d->m_storedFrameFile == d->m_fileGeneration ? d->m_storedFrameSize : QSize();
}

QRect MpvPlayer::videoCrop() const { return d->m_videoCrop; }

bool MpvPlayer::isPictureTrimmed() const { return d->m_pictureTrimmed; }

bool MpvPlayer::isVideoCropSetForFile() const
{
    return !d->m_videoCropOption.isEmpty() && d->m_videoCropOption != d->m_pictureTrimValue;
}

bool MpvPlayer::isVrViewOn() const { return d->m_vrLayout.isVr(); }

vrview::Layout MpvPlayer::vrLayout() const { return d->m_vrLayout; }

vrview::Look MpvPlayer::vrLook() const { return d->m_vrLook; }

bool MpvPlayer::isVideoSizeSettled() const { return d->m_videoSizeSettled; }

std::optional<MpvPlayer::VideoTrack> MpvPlayer::videoTrack() const { return d->m_videoTrack; }

quint64 MpvPlayer::loadSerial() const { return d->m_nextLoadToken; }

quint64 MpvPlayer::fileGeneration() const { return d->m_fileGeneration; }

bool MpvPlayer::hasPreload() const { return d->m_preload.state == Private::PreloadState::Held; }

// --- generic access ---------------------------------------------------------

QVariant MpvPlayer::getMpvProperty(const QString &name) const
{
    if (const int delay = g_readDelayMs.load())
        QThread::msleep(delay);
    mpv_node node{};
    if (mpv_get_property(d->m_mpv, name.toUtf8().constData(), MPV_FORMAT_NODE, &node) < 0)
        return {};
    QVariant v = nodeToVariant(&node);
    mpv_free_node_contents(&node);
    return v;
}

void MpvPlayer::readMpvProperty(const QString &name, QObject *context, std::function<void(const QVariant &)> done)
{
    const quint64 id = ++d->m_lastRead;
    if (mpv_get_property_async(d->m_mpv, kReadReplyTag | id, name.toUtf8().constData(), MPV_FORMAT_NODE) < 0) {
        // mpv took no request (it is ending): the answer is "none", still
        // from the event loop, as always.
        if (context)
            QMetaObject::invokeMethod(context, [done = std::move(done)] { done(QVariant()); }, Qt::QueuedConnection);
        return;
    }
    d->m_reads[id] = Private::PendingRead{context, std::move(done)};
}

void MpvPlayer::setReadDelayForTests(int ms)
{
    g_readDelayMs = std::max(0, ms);
}

#ifdef VP_TEST_HOOKS
void MpvPlayer::setFileLookDelayForTests(int ms)
{
    g_fileLookDelayMs = std::max(0, ms);
}

void MpvPlayer::setPauseAfterDropForTests(int ms)
{
    g_pauseAfterDropMs = std::max(0, ms);
}

void MpvPlayer::setPauseAfterGrowthLookForTests(int ms)
{
    g_pauseAfterGrowthLookMs = std::max(0, ms);
}

void MpvPlayer::setDownloadStallForTests(int ms)
{
    g_downloadStallMs = std::max(0, ms);
}

void MpvPlayer::setRawLookBytesForTests(qint64 bytes)
{
    g_rawLookBytes = bytes;
}

bool MpvPlayer::watchesCutGrowthForTests() const
{
    return d->m_cutGrowthTimer->isActive() || d->m_cutLookRunningFor == d->m_fileGeneration;
}

bool MpvPlayer::holdsAtDownloadEdgeForTests() const
{
    return d->m_edgeHeld;
}

void MpvPlayer::readOnFromHereForTests()
{
    d->readOnFromHere();
}

void MpvPlayer::holdReadAnswersForTests(bool hold)
{
    g_testHolds[this].holdReads = hold;
    if (!hold)
        passReadAnswersForTests();
}

void MpvPlayer::passReadAnswersForTests()
{
    const auto it = g_testHolds.find(this);
    if (it == g_testHolds.end())
        return;
    // Taken out first: an answer can ask again (and be held), or end the hold.
    const auto held = std::exchange(it->second.answers, {});
    for (const auto &pass : held)
        pass();
}

int MpvPlayer::heldReadAnswersForTests() const
{
    const auto it = g_testHolds.find(this);
    return it == g_testHolds.end() ? 0 : int(it->second.answers.size());
}

void mpvtesthooks::holdPauseBack(MpvPlayer &player, bool hold)
{
    TestHolds &holds = g_testHolds[&player];
    holds.holdPauseBack = hold;
    if (hold || !holds.pauseBack)
        return;
    std::exchange(holds.pauseBack, {})();
}

bool mpvtesthooks::pauseBackHeld(const MpvPlayer &player)
{
    const auto it = g_testHolds.find(&player);
    return it != g_testHolds.end() && it->second.pauseBack;
}

void mpvtesthooks::readRendererLine(MpvPlayer &player, const char *prefix, const char *text)
{
    g_testHolds[&player].readRendererLine(prefix, text);
}

void mpvtesthooks::holdFormatAnswer(MpvPlayer &player, bool hold)
{
    TestHolds &holds = g_testHolds[&player];
    holds.holdFormat = hold;
    if (hold || !holds.formatAnswer)
        return;
    std::exchange(holds.formatAnswer, {})();
}

bool mpvtesthooks::formatAnswerHeld(const MpvPlayer &player)
{
    const auto it = g_testHolds.find(&player);
    return it != g_testHolds.end() && bool(it->second.formatAnswer);
}

void mpvtesthooks::setReadingWaitLimit(int ms)
{
    g_readingWaitMaxMs = std::max(0, ms);
}

void mpvtesthooks::setKeyframeLookWaitLimit(int ms)
{
    g_keyframeLookWaitMs = ms;
}

void mpvtesthooks::holdKeyframeLook(bool hold)
{
    QMutexLocker locker(&g_keyframeLookHoldLock);
    g_keyframeLookHeld = hold;
    if (!hold)
        g_keyframeLookReleased.wakeAll();
}

void mpvtesthooks::setPauseBeforeDrop(int maxMs, bool whileHeld, double playsOnAt)
{
    g_pauseBeforeDropMs = std::max(0, maxMs);
    g_pauseBeforeDropWhileHeld = whileHeld;
    g_pauseBeforeDropSpeed = playsOnAt;
    g_pausesBeforeDropThatMetTheEnd = 0;
}

int mpvtesthooks::pausesBeforeDropThatMetTheEnd()
{
    return g_pausesBeforeDropThatMetTheEnd.load();
}

void mpvtesthooks::holdQueuedUntilADrop(bool hold)
{
    g_queuedWaitsForADrop = hold;
}

void mpvtesthooks::readNextEndLandingAsTarget(bool read)
{
    g_endLandingReadsTarget = read;
}

bool mpvtesthooks::landingReadAsTargetLeft()
{
    return g_endLandingReadsTarget.load();
}

void mpvtesthooks::readNextTsLandingEarly(double seconds)
{
    g_tsLandingEarlyBy = std::max(0.0, seconds);
}

void mpvtesthooks::openLink(const QString &link)
{
    g_linkOpenedInTests = link;
}

void mpvtesthooks::resetRefusedDrops()
{
    g_refusedDrops = 0;
    g_wakesLeftAfterRefusedDrops = 0;
}

int mpvtesthooks::refusedDrops()
{
    return g_refusedDrops.load();
}

int mpvtesthooks::wakesLeftAfterRefusedDrops()
{
    return g_wakesLeftAfterRefusedDrops.load();
}

void MpvPlayer::holdPlaybackRestartsForTests(bool hold)
{
    TestHolds &holds = g_testHolds[this];
    holds.holdRestarts = hold;
    if (hold)
        return;
    for (; holds.heldRestarts > 0; --holds.heldRestarts)
        d->onPlaybackRestart();
}

void MpvPlayer::holdStopEndsForTests(bool hold)
{
    g_testHolds[this].holdStopEnds = hold;
}

bool MpvPlayer::countsRawVideoAgainForTests() const
{
    return d->m_rawRecounting;
}

void MpvPlayer::leaveHardwareDecodingForTests()
{
    d->m_readAhead = 0;   // read without waiting for an answer (readAheadFor())
    d->onWakeup();   // what mpv reported before is read first, as before its log line
    d->onLeftHardwareDecoding();
}
#endif

void MpvPlayer::Private::onPlaybackRestart()
{
    // The new file's first picture is shown, so mpv's video output is
    // set up for it: read its size now, without waiting for mpv's
    // report of a change, which comes late (after all its other
    // events), or never when the file has the last one's size.
    if (m_startedSinceLoad && !m_starting)
        m_shownSinceStart = true;
    if (!m_videoSizeSettled && !m_starting) {
        m_videoParamsReads = 0;
        readVideoParams();
    }
    // A raw Motion JPEG file's first picture is shown: a seek asked for
    // meanwhile goes now (seekTo()), to the place asked for, within the
    // length known by now. Its own playback-restart comes after mpv's
    // reply to it, so this one doesn't end it (onSeekDone()).
    endFirstPictureWait(true);
    onSeekDone();
    emit q->playbackRestarted();
}

void MpvPlayer::setMpvProperty(const QString &name, const QVariant &value)
{
    // Asked some other way than setVolume() or setMuted(), in words mpv
    // reads ("yes", "40"): its reports say what it made of them.
    if (name == QLatin1String("volume"))
        d->m_volumeAskedKnown = false;
    else if (name == QLatin1String("mute"))
        d->m_muteAskedKnown = false;
    // mpv's own log file can stop the app for good (MpvLogFile.h): the
    // app writes it. (Of the first engine only: leaveStuckEngine().)
    if (name == QLatin1String("log-file")) {
        mpvlogfile::start(d->m_mpv, value.toString());
        return;
    }
    if (name != QLatin1String("pause") && !name.startsWith(QLatin1String("file-local-options/")))
    {
        // Each set again adds to it ("vf-add"), or takes the last one's place.
        if (!name.endsWith(QLatin1String("-add")) && !name.endsWith(QLatin1String("-append"))
            && !name.endsWith(QLatin1String("-pre")))
            d->m_setForAll.removeIf([&name](const auto &set) { return set.first == name; });
        d->m_setForAll.append({name, value});
    }
    NodeBuilder node(value);
    mpv_set_property_async(d->m_mpv, kOtherReply, name.toUtf8().constData(), MPV_FORMAT_NODE, node.node());
}

void MpvPlayer::mpvCommand(const QVariantList &args)
{
    NodeBuilder node(args);
    mpv_command_node_async(d->m_mpv, kOtherReply, node.node());
}

// --- playback control ------------------------------------------------------

QStringList MpvPlayer::hwdecFailedCodecs() const
{
    return d->m_hwdecFailedCodecs;
}

void MpvPlayer::Private::applyHwdecCodecs()
{
    m_hwdecCodecsChanged = false;
    if (m_defaultHwdecCodecs.isEmpty())
        return;
    const QString list = playback::codecListWithout(m_defaultHwdecCodecs, m_hwdecFailedCodecs);
    // Synchronous, so it is in force before the next loadfile command.
    const int err = mpv_set_property_string(m_mpv, "hwdec-codecs", list.toUtf8().constData());
    if (err < 0)
        qWarning("mpv: could not set hwdec-codecs=%s: %s", qPrintable(list), mpv_error_string(err));
}

void MpvPlayer::Private::onHwdecCurrent(const QString &hwdec)
{
    // One line per file (and per change, e.g. a fall back to software), so a
    // run's log says which decoder played it (tests/formats/measure_decoding.py).
    const QString decoder = playback::decoderDescription(hwdec);
    if (decoder != m_loggedHwdec) {
        m_loggedHwdec = decoder;
        emit q->logMessage(QStringLiteral("info"),
                           QStringLiteral("[player] video decoder: %1").arg(decoder));
    }
    using playback::HwdecFailureDetector;
    namespace memory = playback::hwdecmemory;
    const HwdecFailureDetector::Outcome outcome = m_hwdecDetector.hwdecReported(hwdec);
    if (outcome == HwdecFailureDetector::Outcome::None)
        return;
    // The usual case, hardware works and no failure is on record: nothing
    // to look up or write.
    if (outcome == HwdecFailureDetector::Outcome::HardwareWorked && !m_hwdecSuspects)
        return;
    const QString codec = q->getMpvProperty(QStringLiteral("video-format")).toString();
    if (codec.isEmpty() || m_hwdecFailedCodecs.contains(codec))
        return;
    // One damaged file fails in hardware just like a broken decoder, so the
    // codec goes to software only once a second, different file fails too
    // (PlaybackPolicy.h, hwdecmemory). Either way this file plays: mpv has
    // already taken it over in software.
    QSettings settings;
    const memory::Result result = memory::record(settings, outcome, codec, memory::fileId(m_startedFile),
                                                 appVersion(), QDateTime::currentDateTimeUtc());
    m_hwdecSuspects = memory::anySuspect(settings);
    if (result == memory::Result::FirstFailure) {
        emit q->logMessage(QStringLiteral("warn"),
                           QStringLiteral("[player] hardware decoding of %1 failed on this file, which "
                                          "plays in software; if another %1 file fails too, %1 is decoded "
                                          "in software for %2 days")
                               .arg(codec)
                               .arg(memory::kRememberDays));
        return;
    }
    if (result != memory::Result::Remembered)
        return;
    emit q->logMessage(QStringLiteral("warn"),
                       QStringLiteral("[player] hardware decoding of %1 failed on this computer; "
                                      "%1 is decoded in software from now on (for %2 days)")
                           .arg(codec)
                           .arg(memory::kRememberDays));
    m_hwdecFailedCodecs.append(codec);
    m_hwdecFailedCodecs.sort();
    // Applied before the next file: changing it now would restart the
    // decoder of the file that is already playing in software.
    m_hwdecCodecsChanged = true;
}

void MpvPlayer::Private::observeProperties()
{
    mpv_observe_property(m_mpv, PropPause, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropDuration, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropTimePos, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropVolume, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropMute, "mute", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropIdle, "idle-active", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropVideoParams, "video-out-params", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, PropEofReached, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropVideoCrop, "video-crop", MPV_FORMAT_STRING);
    mpv_observe_property(m_mpv, PropVideoDecParams, "video-dec-params", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, PropPausedForCache, "paused-for-cache", MPV_FORMAT_FLAG);
    if (m_mode == Mode::Render)
        mpv_observe_property(m_mpv, PropHwdecCurrent, "hwdec-current", MPV_FORMAT_STRING);
}

void MpvPlayer::Private::unobserveProperties()
{
    for (quint64 id = PropPause; id <= PropPausedForCache; ++id)
        mpv_unobserve_property(m_mpv, id);
}

QString MpvPlayer::Private::targetForMpv(const QString &path) const
{
    // Every loadfile's name comes from here, so a link that isn't to be
    // opened never reaches mpv, whatever it came from. mpv gets a name in
    // its place that nothing opens, and not nothing at all: the film before
    // it then ends, and this one fails, as with any other link that can't
    // be played, and what is counted of loads and stops stays right.
    // (describeLoadError() says why. The app's own streams, below and in
    // LocalStreams.h, are put in after this.)
    if (!playback::mayOpen(path) && !openedInTests(path))
        return QString::fromLatin1(kLinkNotOpened);
    // A MIDI file is notes, not sound: mpv gets the sound of those notes from
    // the app's synthesizer (MidiStream.h). Everything reported about it
    // still names `path`.
#ifdef Q_OS_WIN
    constexpr bool kWindows = true;
#else
    constexpr bool kWindows = false;
#endif
    // An ADPCM WAV whose header misstates its bytes per second goes through
    // a stream that puts that figure right, or its seeks land late, and a
    // RealMedia video whose 14.4 sound is all stamped 0:00 through one that
    // stamps it right, or a skip silences it for good: that is decided as
    // mpv opens it, on a thread of its own, since reading the header here
    // could hold the window (LocalStreams.h, localstreams::OnLoad).
    const bool local = !path.contains(QLatin1String("://"));
    return local && midi::isMidiFileName(path) ? midi::streamUrl(path) : pathForMpv(path, kWindows);
}

// --- opening ahead (preload()) ---------------------------------------------
//
// A double-clicked file waits a moment before it is played, in case
// Explorer hands over other files selected with it (ExternalOpen): those
// would make a list whose first file, by name, may be another. Meanwhile
// mpv opens the file and decodes its first picture, paused, and the window
// reads none of mpv's events, so it sees nothing of it. If the file is the
// one played after all, load() takes it over: its events are read then, as
// if mpv had been asked just now, and its picture is ready or nearly so.
// If another file is played, this one is stopped and its events dropped as
// they are read, so nothing of it ever shows or sounds: no picture, sound,
// name, size or window fit of the wrong file. mpv reports properties as
// changes from what it last reported: those of the dropped file, never
// seen, are asked for again once it has ended (observed afresh), so the
// window's view of mpv matches mpv's own.

bool MpvPlayer::Private::preload(const QString &path)
{
    if (m_mode != Mode::Render || m_preload.state != PreloadState::None || m_eventsHeld || !m_idle || m_starting
        || !m_pendingLoads.isEmpty() || path.isEmpty())
        return false;
    if (m_hwdecCodecsChanged)
        applyHwdecCodecs();
    // Nothing here waits for mpv: a call that does would hold the window
    // while mpv is busy (opening the sound device can take 0.2 s), and mpv
    // carries out what it is asked in order. So the file starts paused: no
    // sound before it is shown.
    const quint64 token = m_nextLoadToken++;
    startuptrace::mark("file asked of mpv ahead, out of sight", path);
    m_eventsHeld = true;   // before anything is asked: nothing of it is read
    q->setMpvProperty(QStringLiteral("pause"), true);
    NodeBuilder node(QVariantList{QStringLiteral("loadfile"), targetForMpv(path), QStringLiteral("replace")});
    if (mpv_command_node_async(m_mpv, token | kLoadReplyTag, node.node()) < 0) {
        m_preload.wasPaused = m_paused;
        endPreloadHold(true);
        return false;
    }
    m_preload = Preload{};
    m_preload.state = PreloadState::Held;
    m_preload.token = token;
    m_preload.path = path;
    m_preload.wasPaused = m_paused;   // as mpv last said
    return true;
}

bool MpvPlayer::preload(const QString &path)
{
    return d->preload(path);
}

void MpvPlayer::Private::endPreloadHold(bool keepFile)
{
    // Pause as it was before preload(). Until mpv says it has done that,
    // what it says of pause is left unread (onWakeup()): mpv keeps, for the
    // window, the pause it last read, and reads it again only once its core
    // gets to this step; still busy (opening the sound device, say), it
    // reports the file paused when the window starts reading again, and the
    // window would show it paused for a moment. Seen with the newest mpv
    // about one run in two (tst_open_files
    // fileOpenedAheadNeverLooksPausedWhileMpvCatchesUp forces it).
    const int paused = m_preload.wasPaused ? 1 : 0;
    const auto pauseBack = [this, paused] {
        int value = paused;
        mpv_set_property_async(m_mpv, kPauseBackReply, "pause", MPV_FORMAT_FLAG, &value);
    };
#ifdef VP_TEST_HOOKS
    if (const auto held = g_testHolds.find(q); held != g_testHolds.end() && held->second.holdPauseBack)
        held->second.pauseBack = pauseBack;
    else
#endif
        pauseBack();
    m_pauseComingBack = true;
    if (keepFile) {
        m_preload = Preload{};
    } else {
        m_preload.state = PreloadState::Dropped;
        startuptrace::mark("file asked ahead is dropped unseen", m_preload.path);
    }
    releaseEvents();
}

void MpvPlayer::dropPreload()
{
    if (d->m_preload.state != Private::PreloadState::Held)
        return;
    // Nothing else is asked for: mpv stops it (and its own list).
    d->sendStop();
    d->endPreloadHold(false);
}

void MpvPlayer::Private::releaseEvents()
{
    m_eventsHeld = false;
    // Later, from the event loop, as mpv's own wakeups come: never inside
    // load() or the window's handling that called it.
    QMetaObject::invokeMethod(q, [this] { onWakeup(); }, Qt::QueuedConnection);
}

bool MpvPlayer::Private::swallowDroppedPreload(const mpv_event &event)
{
    if (m_preload.state != PreloadState::Dropped)
        return false;
    switch (event.event_id) {
    case MPV_EVENT_COMMAND_REPLY:
        if (event.reply_userdata != (m_preload.token | kLoadReplyTag))
            return false;
        if (event.error < 0) {
            m_preload = Preload{};   // never opened: nothing of it will come
        } else {
            const auto *reply = static_cast<const mpv_event_command *>(event.data);
            const QVariant id = nodeToVariant(&reply->result).toMap().value(QStringLiteral("playlist_entry_id"));
            m_preload.entry = id.isValid() ? id.toLongLong() : 0;
        }
        return true;
    case MPV_EVENT_START_FILE: {
        if (m_preload.after)
            return false;   // the next file: its own events pass
        const auto *sf = static_cast<const mpv_event_start_file *>(event.data);
        if (m_preload.entry >= 0 && (m_preload.entry == 0 || sf->playlist_entry_id == m_preload.entry)) {
            m_preload.inside = true;
            return true;
        }
        // Another file starts: mpv never started the dropped one (it was
        // replaced first), so nothing more of it comes.
        m_preload = Preload{};
        return false;
    }
    case MPV_EVENT_END_FILE: {
        if (m_preload.after) {
            endDroppedPreload();   // the next file ended before its picture
            return false;
        }
        if (!m_preload.inside)
            return false;
        const auto *ef = static_cast<const mpv_event_end_file *>(event.data);
        if (m_preload.entry != 0 && ef->playlist_entry_id != m_preload.entry)
            return false;
        m_preload.inside = false;
        // mpv's video output keeps its picture, and says it keeps its size,
        // until the next file has set it up for its own: the dropped file's,
        // never to be seen. So its properties stay unread until the next
        // file's first picture (or sound) is ready, or it ends.
        if (m_preload.followed)
            m_preload.after = true;
        else
            endDroppedPreload();
        return true;
    }
    case MPV_EVENT_PLAYBACK_RESTART:
        if (m_preload.after) {
            endDroppedPreload();
            return false;
        }
        return m_preload.inside;
    case MPV_EVENT_PROPERTY_CHANGE:
        return m_preload.inside || m_preload.after;
    case MPV_EVENT_GET_PROPERTY_REPLY:
    case MPV_EVENT_SET_PROPERTY_REPLY:
    case MPV_EVENT_CLIENT_MESSAGE:
    case MPV_EVENT_SHUTDOWN:
    case MPV_EVENT_QUEUE_OVERFLOW:
        return false;   // answers to the window's own asks, and mpv's own news
    default:
        // While it is mpv's file: its loading, picture, sound, size, length,
        // place and log, none of which is the window's.
        return m_preload.inside;
    }
}

void MpvPlayer::Private::endDroppedPreload()
{
    m_preload = Preload{};
    // Its properties were read and dropped; mpv reports changes only from
    // those: have it report every one afresh, as it is now.
    unobserveProperties();
    observeProperties();
}

void MpvPlayer::Private::load(const QString &path)
{
    // A seek of the last file's that is still running, or waiting behind a
    // keyframe seek's picture (two quick presses of Right), is that file's:
    // the playback-restart that ends the running one can come after this
    // load, and the waiting one would then be sent into the new file, which
    // started part way in (tst_seek nextRightAfterQuickTapsStartsAtTheStart).
    resetSeeking();
    forgetLastFilesTime();
    m_seeksBeforeFile = m_seekSerial;
    if (std::exchange(m_endLetGo, false))
        applyKeepOpen(false);   // for this file, before it can end (endIfNothingPlayed())
    lookWhetherLetGo(DiskHangs::of(q)->isHanging() ? kLetGoOfHangingMs : kLetGoMs);
    DiskHangs::of(q)->asked(path);
    if (m_preload.state == PreloadState::Held) {
        if (QDir::cleanPath(path) == QDir::cleanPath(m_preload.path)) {
            // Taken over as it is: as below, without asking mpv again.
            if (m_hwdecCodecsChanged)
                applyHwdecCodecs();
            forgetPictureTrim();
            // A number of its own, as any load(): after a fresh start
            // (forgetEarlierFailures()), whose failures are reported. mpv's
            // reply, under the number it was asked with, is read as this
            // one's (onWakeup()).
            const quint64 token = m_nextLoadToken++;
            m_adoptedReply = m_preload.token | kLoadReplyTag;
            m_adoptedToken = token;
            m_pendingLoads.insert(token, path);
            m_lastRequested = path;
            m_lastLoadToken = token;
            m_lastLoadEntry = -1;
            m_starting = true;
            m_videoSizeSettled = false;
            m_startedSinceLoad = false;
            m_shownSinceStart = false;
            startuptrace::mark("file asked of mpv (opened ahead)", path);
            endPreloadHold(true);
            return;
        }
        endPreloadHold(false);   // replaced by the file asked for below
    }
    if (m_preload.state == PreloadState::Dropped)
        m_preload.followed = true;
    if (m_hwdecCodecsChanged)
        applyHwdecCodecs();
    // The Fit button's trim was the last file's, and goes with it: the next
    // one starts as stored.
    forgetPictureTrim();
    const quint64 token = m_nextLoadToken++;
    m_lastRequested = path;
    if (const auto failing = m_failing.find(path); failing != m_failing.end())
        failing->lastLoad = token;   // asked for again while its failure is looked at
    m_lastLoadToken = token;
    m_lastLoadEntry = -1;
    m_starting = true;
    m_videoSizeSettled = false;   // the size known is the last file's
    m_startedSinceLoad = false;
    m_shownSinceStart = false;
    sendLoad(token, path);
}

void MpvPlayer::Private::sendLoad(quint64 token, const QString &path)
{
    m_pendingLoads.insert(token, path);
    const QString target = targetForMpv(path);
    startuptrace::mark("file asked of mpv", path);
    NodeBuilder node(QVariantList{QStringLiteral("loadfile"), target, QStringLiteral("replace")});
    const int err = mpv_command_node_async(m_mpv, token | kLoadReplyTag, node.node());
    if (err < 0) {
        m_pendingLoads.remove(token);
        // Report from the event loop, like every other result, so callers
        // that load the next file on failure do not recurse.
        QMetaObject::invokeMethod(q, [this, path, err, token] {
            if (token == m_lastLoadToken) {
                m_starting = false;
                stopLetGo();   // the film before it plays on
                DiskHangs::of(q)->over();
            }
            failLoad(path, err);
        }, Qt::QueuedConnection);
    }
}

void MpvPlayer::Private::lookWhetherLetGo(int afterMs)
{
    stopLetGo();
    m_letGoTimer->start(afterMs);
}

void MpvPlayer::Private::stopLetGo()
{
    ++m_letGoAsk;   // an answer still to come isn't to this
    m_coreAnswers = false;
    m_letGoTimer->stop();
}

void MpvPlayer::Private::leaveStuckEngine()
{
    if (m_entryInMpv < 0 && !m_starting)
        return;   // stopped, and gone
    // A file opened ahead and thrown away is let go of like any other, but
    // the window never knew of it. (One still held, or a file opened again
    // from its start, has mpv's events read in ways of its own: those wait,
    // as ever.)
    const bool unseen = m_preload.state == PreloadState::Dropped && m_preload.inside;
    const bool ordinary = m_preload.state == PreloadState::None || unseen || m_preload.after;
    if (m_entryInMpv < 0 || m_pendingLoads.contains(m_lastLoadToken) || m_stopsQueued > 0 || m_eventsHeld
        || m_readAhead != 0 || !ordinary || m_reopen.token != 0 || engineclose::stillClosing() >= kMostEnginesLeft) {
        lookWhetherLetGo(kLetGoAgainMs);
        return;
    }
    // It has to answer right now: its picture's end (mpv_render_context_free())
    // waits for it, and the window would with it. If it doesn't, it is stuck
    // where nothing can be done, or only busy: looked at again.
    if (!m_coreAnswers) {
        lookWhetherLetGo(kLetGoAgainMs);
        m_letGoAskedAt.start();
        mpv_get_property_async(m_mpv, kLetGoReplyTag | m_letGoAsk, "pid", MPV_FORMAT_INT64);
        return;
    }
    stopLetGo();
    const qint64 entry = std::exchange(m_entryInMpv, -1);
    qWarning("mpv can't let go of %s, whose disk doesn't answer: a new engine plays on",
             qPrintable(QFileInfo(m_entryPaths.value(entry, m_startedFile)).fileName()));

    // The old one goes, as in the destructor.
    mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
    if (m_endPlaces) {
        m_leftAt = m_endPlaces->take(entry);
        m_endPlaces->stopAsking();
    }
    emit DiskHangs::of(q)->engineGoes();
    engineclose::close(std::exchange(m_mpv, nullptr), std::move(m_localStreams), std::move(m_endPlaces), 0);

    // The new one is set as it was.
    makeEngine();
    for (const auto &[name, value] : std::as_const(m_setForAll)) {
        NodeBuilder node(value);
        mpv_set_property(m_mpv, name.toUtf8().constData(), MPV_FORMAT_NODE, node.node());
    }
    setOption(m_mpv, "pause", q->isPauseAsked() ? "yes" : "no");
    startEngine();
    if (!m_hwdecFailedCodecs.isEmpty())
        applyHwdecCodecs();

    // What the old one had still to answer, it doesn't: nothing it was
    // asked of is left. And its files' numbers say nothing of the new one's.
    m_pauseAsksQueued = 0;
    m_keepOpenChangesQueued = 0;
    m_stoppedFileMayBeThere = false;
    m_pauseComingBack = false;
    m_reachPausesUnread = false;
    m_reachPauseBacksQueued = 0;
    m_adoptedReply = 0;
    m_offsetTold = 0.0;
    m_loopEntry = -1;
    applyKeepOpen(false);
    for (auto &[id, read] : std::exchange(m_reads, {})) {
        if (read.context)
            QMetaObject::invokeMethod(read.context, [done = std::move(read.done)] { done(QVariant()); }, Qt::QueuedConnection);
    }
    emit DiskHangs::of(q)->engineCame();

    m_preload = Preload{};
    // As mpv says when it lets go of a file.
    mpv_event_end_file ended{};
    ended.reason = MPV_END_FILE_REASON_STOP;
    ended.playlist_entry_id = entry;
    mpv_event event{};
    event.event_id = MPV_EVENT_END_FILE;
    event.data = &ended;
    if (!unseen)
        handleEvent(event);
    m_leftAt.reset();
    m_entryPaths.clear();
    m_lastStop = StoppedEnd{};
    m_playingEntry = -1;
    m_lastLoadEntry = -1;
    if (m_starting)
        sendLoad(m_lastLoadToken, m_lastRequested);
}

void MpvPlayer::load(const QString &path)
{
    d->load(path);
}

QString MpvPlayer::pathForMpv(const QString &path, bool forWindows)
{
    return forWindows ? windowspaths::longPathForm(path) : path;
}

QString MpvPlayer::goneReason()
{
    return tr("the file is no longer there");
}

namespace {

/// The disk gives an error (a drive with a fault or being pulled out, a
/// network folder that drops) where the file is read as it opens: at its
/// start, or at its end, where an MP4's index can be (all of that index); and
/// up to where a song's sound begins, after its cover. A file that is only
/// short, or that can't be opened, isn't that.
bool diskFailsToRead(const QString &path)
{
    if (cloudfiles::isCloudOnly(path))
        return false;   // a read would download it all first
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        return false;
    constexpr qint64 kLook = 64 * 1024;
    const qint64 sound = ReadStops::soundBegins(file);
    return ReadStops::failsToRead(file, 0, kLook) || ReadStops::failsBeforeSound(file, sound)
           || ReadStops::failsToRead(file, sound, kLook) || ReadStops::failsInIndexAfter(file, sound)
           || ReadStops::failsToRead(file, std::max<qint64>(0, file.size() - kLook), kLook);
}

} // namespace

MpvPlayer::Private::FileLook MpvPlayer::Private::lookAtFile(const QString &path)
{
    FileLook look;
    if (path.contains(QLatin1String("://")))
        return look;   // a link: no file on a disk to look at
    look.asked = true;
    const QFileInfo info(path);
    look.exists = info.exists();
    look.isFile = look.exists && info.isFile();
    look.readable = look.isFile && info.isReadable();
    look.size = look.isFile ? info.size() : -1;
    if (look.readable && look.size > 0)
        look.mp4Index = medialength::mp4Index(path);
    if (look.mp4Index == medialength::Mp4Index::Present)
        look.copyProtected = containercrop::headerOf(path).copyProtected;
    look.diskFails = look.readable && look.size > 0 && diskFailsToRead(path);
    return look;
}

QString MpvPlayer::describeLoadError(const QString &path, int mpvError)
{
    return Private::describeLoadError(path, mpvError, Private::lookAtFile(path));
}

QString MpvPlayer::Private::describeLoadError(const QString &path, int mpvError, const FileLook &look)
{
    if (!playback::mayOpen(path))
        return tr("the player doesn't open links of this kind");
    if (look.asked) {
        if (!look.exists)
            return goneReason();
        if (look.isFile && !look.readable)
            return tr("there is no permission to read the file");
        if (look.isFile && look.size == 0)
            return tr("the file is empty (0 bytes)");
        if (look.copyProtected)
            return tr("it is copy-protected");
        // What mpv couldn't read looks to it like a file that isn't media,
        // or a damaged one; it may well be whole.
        if (look.diskFails
            && (mpvError == MPV_ERROR_UNKNOWN_FORMAT || mpvError == MPV_ERROR_LOADING_FAILED
                || mpvError == MPV_ERROR_NOTHING_TO_PLAY))
            return tr("its disk or network folder gives errors, so it can't be read");
    }
    // A local MIDI file that didn't play: either the instrument sounds are
    // missing from this installation, or the file itself is broken. (A MIDI
    // link that failed to load, a network error, keeps that reason.)
    // Other failures, like a sound device that can't be opened, keep theirs.
    if ((mpvError == MPV_ERROR_LOADING_FAILED || mpvError == MPV_ERROR_UNKNOWN_FORMAT)
        && !path.contains(QLatin1String("://")) && midi::isMidiFileName(path)) {
        if (midi::findSoundFont().isEmpty() || midi::soundFontUnusable()) {
            return tr("MIDI music needs the player's instrument sounds (%1), and they are "
                      "missing or damaged in this installation; installing the player again "
                      "brings them back")
                .arg(midi::soundFontFileName());
        }
        return tr("it is a MIDI file, but it is damaged or has no notes to play");
    }
    // An MP4 or MOV without its index: FFmpeg can't tell more than an
    // unknown format, but the file can (medialength::mp4Index()).
    if (mpvError == MPV_ERROR_UNKNOWN_FORMAT || mpvError == MPV_ERROR_LOADING_FAILED) {
        if (look.mp4Index == medialength::Mp4Index::CutOffBefore)
            return tr("the file is cut off before its index (an unfinished download or copy?), "
                      "and without the index nothing in it can be played");
        if (look.mp4Index == medialength::Mp4Index::Missing)
            return tr("its index is missing (a recording that was never finished?), "
                      "and without it nothing in the file can be played");
    }
    switch (mpvError) {
    case MPV_ERROR_UNKNOWN_FORMAT:
        return tr("it is not a video or audio file, or it is damaged or incomplete");
    case MPV_ERROR_LOADING_FAILED:
        return tr("it could not be opened; it may be damaged or incomplete");
    case MPV_ERROR_NOTHING_TO_PLAY:
        return tr("it has no picture or sound that this player can decode; it may be damaged or incomplete");
    case MPV_ERROR_AO_INIT_FAILED:
        return tr("the sound device could not be opened");
    case MPV_ERROR_VO_INIT_FAILED:
        return tr("the video output could not be started");
    default:
        return QString::fromUtf8(mpv_error_string(mpvError));
    }
}

MpvPlayer::Private::Failure MpvPlayer::Private::failureOf(const QString &path, int error) const
{
    // Is it the file asked for last (started, or failed to start), or one
    // before it whose end came late? And what has been asked since.
    const bool ofNewest = !m_starting;
    return {path, error, ofNewest, m_nextLoadToken, m_stops, ofNewest ? m_lastLoadToken : m_lastLoadToken - 1};
}

void MpvPlayer::Private::failLoad(const Failure &failure)
{
    // Why it failed, in words, takes a look at the file (is it still there,
    // can it be read, is it empty). On a network share that has just
    // dropped, that look can wait for the system's network timeout, many
    // seconds, so it is taken on a thread of its own, as checkLength()'s
    // is, and the window goes on meanwhile. loadFailed() and endOfFile()
    // follow once it answers, in that order, as before.
    if (failure.path.contains(QLatin1String("://"))) {
        // A link: nothing on a disk to look at.
        const QString path = failure.path;
        emit q->loadFailed(path, describeLoadError(path, failure.error, FileLook{}));
        emit q->endOfFile(EndReason::Error, path);
        return;
    }
    ++m_failing[failure.path].looks;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    // Counted until it ends: the app's end doesn't wait for it, nor tear
    // down beside it (DiskLooks.h).
    disklooks::start(disklooks::kFailedFileName, [self, box, failure] {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const FileLook look = lookAtFile(failure.path);
        QMetaObject::invokeMethod(box, [self, failure, look] {
            if (self)
                self->d->finishFailure(failure, look);
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::finishFailure(const Failure &failure, const FileLook &look)
{
    // Another file was asked for, or playback stopped, while the disk was
    // asked (or the file had been replaced before it failed): its end says
    // nothing of what plays now, so endOfFile() doesn't come. (It would have
    // come before that, when it was answered at once; a playlist moving on
    // now would go against the user's Next or Stop.) Its note still holds,
    // unless the same file was asked for again, before it failed or since
    // (that try reports for itself, and may have played), or a fresh start
    // came since (a new list, a row picked: forgetEarlierFailures()), whose
    // files the note says nothing of.
    quint64 loadedSince = 0;
    if (const auto failing = m_failing.find(failure.path); failing != m_failing.end()) {
        loadedSince = failing->lastLoad;
        if (--failing->looks <= 0)
            m_failing.erase(failing);
    }
    const bool askedSince = !failure.ofNewest || m_nextLoadToken != failure.loads;
    const bool forgotten = failure.ofLoad < m_freshFrom;
    const bool replaced = askedSince || m_stops != failure.stops || forgotten;
    const bool askedAgain = (askedSince && m_lastRequested == failure.path) || loadedSince >= failure.loads;
    m_failedByDisk = look.diskFails || !look.exists;
    if (!askedAgain && !forgotten)
        emit q->loadFailed(failure.path, describeLoadError(failure.path, failure.error, look));
    if (!replaced)
        emit q->endOfFile(EndReason::Error, failure.path);
}

void MpvPlayer::forgetEarlierFailures()
{
    d->m_freshFrom = d->m_nextLoadToken;
}

void MpvPlayer::stop()
{
    if (d->m_preload.state == Private::PreloadState::Held)
        d->endPreloadHold(false);   // stopped with the rest below
    d->forgetPictureTrim();
    d->resetSeeking();       // nothing waiting is sent once the file is gone (load())
    d->m_starting = false;   // nothing asked for starts now
    ++d->m_stops;            // a failure still being looked at doesn't end what was stopped (failLoad())
    d->lookWhetherLetGo(DiskHangs::of(this)->isHanging() ? kLetGoOfHangingMs : kLetGoMs);
    DiskHangs::of(this)->over();
    d->sendStop();
}

void MpvPlayer::Private::sendStop()
{
    ++m_stopsQueued;   // until mpv answers it (noteQueuedEnds())
#ifdef VP_TEST_HOOKS
    if (g_queuedWaitsForADrop.load()) {
        g_testHolds[q].sentAtADrop.push_back([mpv = m_mpv] {
            NodeBuilder node(QVariantList{QStringLiteral("stop")});
            mpv_command_node_async(mpv, kStopReply, node.node());
        });
        return;
    }
#endif
    NodeBuilder node(QVariantList{QStringLiteral("stop")});
    if (mpv_command_node_async(m_mpv, kStopReply, node.node()) < 0)
        --m_stopsQueued;   // not queued: no answer comes
}

void MpvPlayer::play()
{
    d->askPause(false);
}

void MpvPlayer::pause()
{
    d->askPause(true);
}

void MpvPlayer::togglePause()
{
    // The other way from the pause last asked for, set rather than
    // switched in mpv: a second press before mpv has said that the first
    // took (a double tap, a busy computer) switches back, and mpv ends at
    // the pause the window believes it asked for, whatever mpv said before.
    d->askPause(!isPauseAsked());
}

void MpvPlayer::Private::askPause(bool paused)
{
    m_pauseLastAsked = paused;
    m_playFromSeek = !paused && m_seeking;
    ReadStops::of(q)->pauseAsked(paused);
    if (m_reach.active) {
        // mpv is held paused for a reach, out of sight: this is the pause
        // it gets once that is over (endReach()), and the window's now.
        m_reach.paused = paused;
        m_pauseAsked = paused;
        if (paused != m_paused) {
            m_paused = paused;
            emit q->pausedChanged(paused);
        }
        return;
    }
    // Play: a film whose end a seek held while paused goes on to that end,
    // and past it, as any. (A seek running lets go as it lands, endSeek().)
    if (!paused && !m_seeking && !m_seekBarHeld)
        holdEndForSeek(false);
    int value = paused ? 1 : 0;
    if (mpv_set_property_async(m_mpv, kPauseAskReply, "pause", MPV_FORMAT_FLAG, &value) < 0)
        return;   // not queued: nothing changes, and no answer comes
    m_pauseAsked = paused;
    ++m_pauseAsksQueued;
}

void MpvPlayer::seek(double seconds)
{
    d->seekTo(seconds, true);
}

void MpvPlayer::seekRelative(double seconds, bool exact)
{
    // Forward from a place past the length that mpv is still being asked
    // about, it counts from there (askLengthForSeek()).
    const double base = d->seekBase();
    d->m_askingSkip = true;
    d->seekTo((seconds > 0 ? std::max(base, d->m_askedPastLength) : base) + seconds, exact);
}

double MpvPlayer::Private::seekBase() const
{
    return (m_seeking || m_lastSeekWasKeyframe || m_seekHeld || m_resumeHeld) ? m_seekTarget : m_position;
}

bool MpvPlayer::Private::showsMovingPicture() const
{
    // No video track (a song), or a still one (a cover, an image): the
    // clock is the sound's.
    if (m_readings)
        return m_readings->movingPicture;
    const QVariantMap video = q->getMpvProperty(QStringLiteral("current-tracks/video")).toMap();
    return !video.isEmpty() && !video.value(QStringLiteral("albumart")).toBool()
           && !video.value(QStringLiteral("image")).toBool();
}

void MpvPlayer::Private::seekTo(double seconds, bool exact)
{
    // The read on's own seek (readOnFromHere()), or another that takes the
    // place of one still waiting (behind a keyframe seek, below): that one
    // is decided as any seek is (sendSeek()), and the read on's drop goes
    // with it (m_dropWithNextSeek): mpv's reader reads on from where it
    // lands.
    m_readOnIsNext = std::exchange(m_askingReadOn, false);
    const bool skip = std::exchange(m_askingSkip, false);
    if (!std::isfinite(seconds))
        return;
    const quint64 ask = ++m_lengthAsk;   // the one before is over (askLengthForSeek())
    m_askedPastLength = -1;
    // Sound decoded again from the file's start for every seek (fromStart,
    // sendSeek()), while mpv decodes for one already sent: the new one waits
    // for it to land, and only the newest waits (endSeek() sends it then, as
    // any seek). mpv answers nothing else as it decodes a file it holds from
    // its start, so nothing is asked of it here: the window would wait for
    // the answer. Each repeat of a held key replaced the running decode
    // with one from the start again, and the window waited on mpv for each:
    // in an hour of Olympus LP dictation or Westwood's .aud, a held Left
    // left the window unanswered for up to 8 s on Linux and 9 s under Wine,
    // and skips ran on for 13 s after the key was let go (the second look at
    // #586). The place shown is the newest target meanwhile, and the next
    // skip counts from it (seekBase()).
    if (m_seekSupport.fromStart && m_seekSupport.canSeek && decodesForASeek()) {
        double target = std::max(0.0, seconds);
        if (m_duration > 0 && !m_durationEstimated)
            target = std::min(target, m_duration);   // decided again as it goes (above all, past the length)
        if (target != m_seekTarget)
            m_seekForward = target > m_seekTarget;
        qCDebug(lcSeek, "[%05lld] asked: %.3f s exact, waits for the decode from the start for %.3f s", seekLogClock(),
                target, m_seekTarget);
        m_seekTarget = target;
        m_lastSeekWasKeyframe = false;
        m_seekHeld = false;
        m_resumeHeld = false;
        m_seekPending = true;
        m_pendingTarget = std::max(0.0, seconds);
        m_pendingExact = true;
        emit q->positionChanged(q->position());
        return;
    }
    // A seek is cut to the length (below). Past the length the player has
    // heard of, mpv may hold more: in a long recording read straight
    // through (LocalStreams.h, Route::holdAll), its length grows as mpv
    // reads, and mpv tells each step of it a moment late. A seek to near
    // the end as mpv finished reading, the moment the cache said it had
    // it all, was cut to where the length stood a third of a second
    // before: 2 to 18 minutes short in a 2.5-hour recording, in 1 to 6 runs
    // of 10 (mpv 0.37, 0.41 and the Windows and Mac builds' mpv).
    // In a file not read straight through (every film) mpv is asked, and the
    // seek goes as far as the length known; should mpv have read to a later
    // end, it goes again, there (askLengthForSeek()). A held Right past the
    // end of a 4K film waited for mpv's answer at each repeat, up to 0.2 s
    // each time, with the window standing still.
    if (m_duration > 0 && !m_durationEstimated && seconds > m_duration) {
        if (readsStraightThrough())
            readLengthNow();
        else
            askLengthForSeek(seconds, exact, ask);
    }
    // Past a raw video's count (its pictures counted, H.263, MPEG-4 Part 2
    // and the like: countRawVideoLength()), a seek goes no further than
    // what is written. In a file that has grown since the count (a
    // recording still being written), that is the count and as much again
    // as the bytes written since hold (rawWrittenSeconds()): the seek goes
    // into them, not to the old end, and the file is counted again
    // (rawVideoGrew()). In one that hasn't, it is the count: a recording
    // that has stopped ends there (and Play, if more has been written by
    // then, plays on: MainWindow::togglePlayPause(), lengthGrew()).
    // Before, a seek into a grown file went as far as asked, and mpv
    // waited there for the recording to get that far, the picture
    // standing still for up to 18 s. Each skip counts from the last one's
    // place, so a held Right, or quick presses, went 5 s further each
    // time: 1:17 into a 30 s recording with 13 s written, and three
    // presses on one that had stopped at 12 s went to 0:17. The bar then
    // kept that length, and Play froze the picture (the separate check of
    // 17 December, in the real app). The window's Right, a keyframe seek
    // and then an exact one to the same place, goes to the same place
    // twice: the second is no further than what is written either.
    // Grown, the length is an estimate again (rawVideoGrew()), and the
    // seek isn't cut to the old count below.
    m_seekIntoGrowingRaw = false;
    if ((m_rawVideoCounted || m_rawRecounting) && m_rawCountSeconds > 0 && seconds > m_rawCountSeconds) {
        m_seekIntoGrowingRaw = rawVideoGrew();
        const double written = rawWrittenSeconds();
        if (seconds > written) {
            qCDebug(lcSeek, "[%05lld] asked: %.3f s, past what is written (%.3f s): cut to it",
                    seekLogClock(), seconds, written);
            seconds = written;
        }
    }
    if (!m_seekSupport.canSeek) {
        // Any seek ends playback in this file (canSeek()): it plays on.
        qCDebug(lcSeek, "[%05lld] asked: %.3f s, not made: the file can't be seeked in", seekLogClock(), seconds);
        return;
    }
    // Sound decoded again from the file's start for every seek
    // (medialength::seekingFor(), fromStart; sendSeek()): a keyframe seek
    // would decode it from where it lands, and play it wrong. Every seek
    // is exact, also a key held down (MainWindow::seekBy()).
    if (m_seekSupport.fromStart)
        exact = true;
    // Past what mpv has read of a file it reads straight through: mpv can't
    // seek there yet ("Cannot seek in this stream"), and cut to the length
    // read so far, the seek would land there. Undo of a cleared list goes
    // back into such a recording the moment it loads, when mpv has read
    // seconds of it: it came back at the start, or minutes in, not hours.
    // The seek waits until mpv has read that far (checkReading()). So does
    // one within the length in dictation (DssEnd.h), whose length FFmpeg
    // estimates from the file's size as it opens it, before mpv has read
    // that far: mpv answered a seek to 0:30 in a 40 s file as it loaded
    // "Cannot seek in this stream", and it was lost.
    // While mpv is held for a reach (startReach()), any seek waits so, and
    // goes once mpv holds its target, from the file opened again or read on
    // to it: mpv may be between files, or about to step on.
    const bool waitsForReading
        = !m_noReadingWait
          && ((m_reach.active && !m_waitedSeekGoes)
              || ((seconds > m_duration || readsStraightThrough()) && seekWaitsForReading(seconds)));
    // Past the length mpv has said, before it has said the file's format
    // (checkLength() asks for it as the file loads, after the length; on a
    // busy computer the answer comes up to half a second later). The
    // format says whether that length is one to cut a seek to: in raw
    // TrueHD and the other streams with no length of their own
    // (countFramesIfNeeded()), mpv's is how far it has read, a tenth of a
    // second of a song as it opens, and a skip to 1 s made in that moment
    // was cut to 0.1 s (tst_player rawTrueHdSkipsPastWhatIsRead, once on
    // CI). The seek waits for the answer, then goes as any seek does
    // (applyFileFormat()).
    //
    // So does an exact seek anywhere in a file named as Ogg: the format and
    // the tracks (asked just before it, so known by then) say whether it
    // is FLAC or Speex in Ogg, whose exact seeks must start earlier
    // (useOggPageOffset()). Sent before, one into what mpv had already
    // read played from up to a page before the place asked for while the
    // clock showed that place: on a busy computer mpv had read a whole
    // song before the answer came, and a skip to 5.7 s played from 5.05 s
    // (tst_player oggFlacSkipLandsWhereTheClockSays, 1 run in 5 with 24 at
    // once on 4 cores). Other seeks within the length go now: a keyframe
    // seek doesn't use that offset, and a film's way back after Undo goes
    // as it did (tst_player seekAsAFileOpensLandsThere). Such sound under
    // another name keeps the race.
    //
    // And so does any skip (seekRelative()): the format says whether the
    // file can be seeked in at all (medialength::seekingFor()), and until
    // then a Right pressed as a raw H.264 film opened ended it.
    const bool waitsForFormat
        = !waitsForReading && m_formatAsked && m_fileFormat.isEmpty()
          && (skip || (exact && hasOggName(m_currentFile))
              || (m_duration > 0 && !m_durationEstimated && seconds > m_duration));
    // An exact seek asked before the look at an MPEG-TS file's HEVC
    // keyframes has answered, or, in a file named as MPEG-TS, before mpv
    // has said what it holds: it waits (kKeyframeLookWaitMs), so it starts
    // far enough back to show the film there (lookForKeyframeGap()). A
    // keyframe seek starts at a keyframe anyway, and goes now.
    const bool waitsForKeyframes = !waitsForReading && !waitsForFormat && exact && !m_keyframeWaitOver
                                   && m_keyframeLookFor != 0 && m_keyframeLookFor == m_fileGeneration
                                   && keyframeLookWaitMs() > 0;
    bool afterWait = m_waitedSeekGoes;
    if (!waitsForReading && m_readingWait->isActive()) {
        // A seek that waited is replaced by this one, which goes now.
        m_readingWait->stop();
        m_seeking = false;
        m_seekPending = false;
        afterWait = true;
    }
    if (!waitsForFormat && std::exchange(m_seekWaitsForFormat, false) && !waitsForReading) {
        // The same for one that waited for the format.
        m_seeking = false;
        m_seekPending = false;
        afterWait = true;
    }
    if (!waitsForKeyframes && std::exchange(m_seekWaitsForKeyframes, false) && !waitsForReading
        && !waitsForFormat) {
        // And for one that waited for the look at the keyframes.
        m_keyframeWait->stop();
        m_seeking = false;
        m_seekPending = false;
        afterWait = true;
    }
    double target = std::max(0.0, seconds);
    if (m_duration > 0 && !m_durationEstimated && !waitsForReading && !waitsForFormat && !waitsForKeyframes)
        target = std::min(target, m_duration);
    // The way the seeks go (startSeek()) counts from the picture. While a
    // seek waits (for mpv's reading, or a first picture, below), each new
    // one counts from the waiting place, which mpv isn't at: the seek that
    // goes once the wait ends, or takes its place, counts from where mpv
    // is. A key held back through the wait made every keyframe seek after
    // it "back" from 2:26:40 with the sound at the start, so none was made
    // and the place shown dropped to 0:00 until the key was let go
    // (tst_player aKeyHeldBackWhileASeekWaitsForTheReadingGoesBack).
    const double from = afterWait ? m_position : seekBase();
    // Any seek ends the hold, also a keyframe seek that startSeek() doesn't
    // make: the time is then mpv's reading, as after every keyframe seek
    // paused on sound, and finishSeek() lands exactly and holds again
    // (tst_player keyframeSeekNotMadeEndsTheHold).
    m_seekHeld = false;
    m_resumeHeld = false;
    qCDebug(lcSeek, "[%05lld] asked: %.3f s %s, from %.3f s (picture at %.3f s)%s", seekLogClock(), target,
            exact ? "exact" : "keyframe", from, m_position,
            m_seeking && !m_seekExact ? ", waits for the running keyframe seek" : "");
    if (target != from)
        m_seekForward = target > from;
    m_seekTarget = target;
    m_lastSeekWasKeyframe = !exact;
    m_lateRetries = 0;
    m_earlyRetries = 0;
    m_earlyLanding = -1;
    if (m_offsetBeforeEarly >= 0) {
        // Raised for the seek before (seekAgainIfEarly()). mpv is told as the
        // next seek goes (tellDemuxerOffset()): told now, the seek before,
        // if mpv hasn't run it yet, would go without it.
        m_demuxerOffset = std::exchange(m_offsetBeforeEarly, -1);
    }

    // Raw Motion JPEG whose first picture mpv hasn't shown yet: the seek
    // goes once it has (MPV_EVENT_PLAYBACK_RESTART). FFmpeg's decoder
    // takes a first picture well under the height of the file's first one
    // (the size the file was opened with) for one field of interlaced
    // video: in a camera file whose pictures get smaller part way, a seek
    // there as it opens (the way back after Undo, or a quick key on a busy
    // computer) showed every other picture, at twice its height, with the
    // others failing ("No JPEG data found in image"), and a seek to its last
    // picture ended it with an error. mpv itself waits for the first picture
    // only within 0.3 s of its last seek.
    //
    // Nothing is sent meanwhile: a number of its own, and not taken, so a
    // late reply to the last file's seek doesn't end this one (or start
    // checkSeekIgnored(), which would send it early). The wait has a limit
    // (kFirstPictureWaitMaxMs), from the first seek that waits.
    if (m_seekWaitsForFirstPicture) {
        m_seeking = true;
        m_seekExact = exact;
        m_seekPending = true;
        m_pendingTarget = target;
        m_pendingExact = exact;
        ++m_seekSerial;
        m_seekTaken = false;
        if (!m_firstPictureWait->isActive())
            m_firstPictureWait->start();
        qCDebug(lcSeek, "[%05lld] waits for the file's first picture", seekLogClock());
        emit q->positionChanged(q->position());
        return;
    }

    // Waiting for mpv's reading, or for the file's format, the same way:
    // nothing is sent meanwhile. The place shown is the target; the sound
    // plays on from where it is until the seek goes.
    if (waitsForReading || waitsForFormat || waitsForKeyframes) {
        // A keyframe seek still running ends here: its restart is no
        // longer this seek's (m_seekTaken), and its watchdog would send
        // this one before mpv has read that far.
        m_seekWatchdog->stop();
        m_seekCheck->stop();
        m_seeking = true;
        m_seekExact = exact;
        m_seekPending = true;
        m_pendingTarget = target;
        m_pendingExact = exact;
        ++m_seekSerial;
        m_seekTaken = false;
        // A seek into a growing file still under way (sendSeek()) is
        // replaced too: no seek follows its read-on, and it no longer
        // waits for mpv to run it.
        m_seekAfterReadOn = -1;
        m_seekNotRunYet = false;
        m_reach.landing = false;   // a seek sent in a reach is replaced too
        if (waitsForFormat) {
            m_seekWaitsForFormat = true;
            qCDebug(lcSeek, "[%05lld] %s: waits for the file's format", seekLogClock(),
                    seconds > m_duration ? qPrintable(QStringLiteral("past the %1 s mpv has said").arg(m_duration, 0, 'f', 3))
                                         : skip ? "a skip" : "exact, in a file named as Ogg");
            emit q->positionChanged(q->position());
            return;
        }
        if (waitsForKeyframes) {
            m_seekWaitsForKeyframes = true;
            if (!m_keyframeWait->isActive())
                m_keyframeWait->start(keyframeLookWaitMs());
            qCDebug(lcSeek, "[%05lld] waits for the look at the file's keyframes", seekLogClock());
            emit q->positionChanged(q->position());
            return;
        }
        if (!m_readingWait->isActive()) {
            m_readingWaitClock.start();
            m_readingGrewClock.start();
            // How far mpv has read: not the length, which in dictation is
            // FFmpeg's estimate of the whole file, so that reading on would
            // never be seen and the seek would go short after
            // kReadingStillMs, on a slow drive.
            m_readingLastEnd = q->getMpvProperty(QStringLiteral("demuxer-cache-state"))
                                   .toMap()
                                   .value(QStringLiteral("cache-end"))
                                   .toDouble();
            m_readingWait->start();
        }
        qCDebug(lcSeek, "[%05lld] waits for mpv to read that far (it has read to %.3f s)", seekLogClock(),
                m_readingLastEnd);
        emit q->positionChanged(q->position());
        return;
    }

    // A keyframe seek shows its picture soon: wait for it, so a burst of
    // seeks shows pictures as it goes instead of each one cancelling the
    // last before anything is drawn (mpv itself only does this for its own
    // key repeats). An exact seek may decode for seconds: replace it now.
    if (m_seeking && !m_seekExact) {
        m_seekPending = true;
        m_pendingTarget = target;
        m_pendingExact = exact;
    } else {
        m_seekPending = false;
        startSeek(target, exact);
    }
    emit q->positionChanged(q->position());
}

void MpvPlayer::seekTo(double seconds, bool exact)
{
    d->seekTo(seconds, exact);
}

void MpvPlayer::Private::endFirstPictureWait(bool shown)
{
    m_firstPictureWait->stop();
    if (!m_seekWaitsForFirstPicture)
        return;
    // From here seeks go to mpv at once, as in any other file, and a
    // playback-restart that comes late, after the limit, is taken as for
    // any seek: one before mpv's reply to the seek doesn't end it
    // (onSeekDone()).
    m_seekWaitsForFirstPicture = false;
    if (!m_seekPending)
        return;
    if (shown)
        qCDebug(lcSeek, "[%05lld] the file's first picture is shown: the waiting seek goes", seekLogClock());
    else
        qCDebug(lcSeek, "[%05lld] no first picture in %d ms: the waiting seek goes now", seekLogClock(),
                kFirstPictureWaitMaxMs);
    m_seekPending = false;
    m_seeking = false;
    m_askingReadOn = m_readOnIsNext;   // the waiting seek, a read on or not
    m_waitedSeekGoes = true;
    seekTo(m_pendingTarget, m_pendingExact);
    m_waitedSeekGoes = false;
    if (!m_seeking)
        emit q->positionChanged(q->position());   // not made (the file can't be seeked in)
}

void MpvPlayer::finishSeek()
{
    // (To the place asked for, while mpv's answer may say that it is not
    // past the end: askLengthForSeek().)
    d->m_askedPastLengthExact = true;
    if (d->m_lastSeekWasKeyframe)
        d->seekTo(std::max(d->m_seekTarget, d->m_askedPastLength), true);
}

void MpvPlayer::Private::startSeek(double target, bool exact)
{
    // Keyframes far apart: going forward from a picture at 20 s with the
    // next keyframe at 40 s, a seek to 25 s shows 40 s, and the next one to
    // 30 s would go back to 20 s. A keyframe seek that would move the
    // picture against the way the seeks go is not made; the picture stays
    // until the seeks pass it (finishSeek() lands exactly in the end).
    // Callers clear any waiting seek before calling this, and tell the
    // position after it.
    // Not in a reach (startReach()): where mpv stands then, at the start of
    // the file opened again or a step on, is no picture of the window's.
    if (!exact && m_fileWasLoaded && !m_reach.active
        && (m_seekForward ? target <= m_position : target >= m_position)) {
        qCDebug(lcSeek, "[%05lld] keyframe seek to %.3f s not made: the picture at %.3f s is past it", seekLogClock(),
                target, m_position);
        m_seeking = false;
        m_seekWatchdog->stop();
        tellDemuxerOffset();
        holdEndForSeek(staysAtItsEnd());   // of a seek this one took the place of
        return;
    }
    // The end, asked for while mpv holds the file there (the list's last
    // file stops on its last frame, setHoldAtEnd()): there is nothing to
    // do, and the seek would undo the end. mpv pauses at an end it holds, and
    // a seek while paused stops on the last frame without mpv calling it the
    // end: the list would no longer count as finished, so a file added then
    // would wait instead of playing, and Previous would not go back a file.
    // Forward, once held at the end, came to this; and so did one seek past
    // the end on a busy computer: a key that comes during a seek goes to a
    // keyframe first, which lands on the last keyframe and plays on to the
    // end, and the exact seek that follows (finishSeek()) went once the
    // window read that landing, after mpv had played to the end
    // (tst_window seekingPastTheEndHolds). mpv is read at once: its report
    // that it reached the end comes after the landing.
    // Only with no seek running: one that mpv hasn't made yet leaves the end.
    // And not a read on (readOnFromHere(), m_dropWithNextSeek): it seeks to
    // where playback is, at the end of what mpv read of a file still being
    // written, which mpv holds as an end (eof-reached) while playback waits
    // there (onDownloadEdge()), so that its reader goes on past it. A song's
    // or an AVI's length is where playback is by then (it grows as playback
    // passes it, applyTimePos(); only a Matroska or MP4 film's is counted
    // again as it grows), so the read on was refused here at every look,
    // and a slow MP3 or AVI download waited at its edge until it was whole,
    // or, stopped part-way, ended there with more of it on disk (tst_player
    // downloadWaitsAtItsEdgeAndPlaysOnAsItComes). A read on is made only
    // short of a held end: never once the file is at its end (m_atEnd,
    // readOnIfMpvHeldAnOldEnd()). But a read on waits behind a keyframe
    // seek (seekTo()), and the file may reach its own end meanwhile, held
    // there (the last of a list, whole by then): then the guard holds as
    // for any seek, also for a seek of the person's that took the read on's
    // place, and the read on is let go (tst_player
    // aSeekToTheEndAfterAWaitingReadOnKeepsTheHeldEnd). Short of that end,
    // at the end of what came, such a seek goes, and reads on.
    // Nor where only a seek of a paused film met that end (m_seekHoldsEnd):
    // a keyframe seek past the last keyframe meets it with no picture, or
    // with one from before the end, and the exact seek that follows (the
    // bar let go, a held key let go) shows the last one (tst_player
    // pausedDragToTheEndStaysOnTheLastPicture). Once an exact seek has
    // landed there it is done, as above (m_endBySeek), and so it is where a
    // film played on to that end (m_atEnd, or not said yet as the seek bar
    // is held: setSeekBarHeld()).
    if (!m_seeking && !(m_dropWithNextSeek && !m_atEnd) && m_duration > 0 && !m_durationEstimated
        && target >= m_duration && mpvHoldsTheEnd() && (!m_seekHoldsEnd || q->isAtEnd() || !q->isPauseAsked())) {
        qCDebug(lcSeek, "[%05lld] seek to %.3f s not made: mpv holds the file at its end", seekLogClock(), target);
        m_seekWatchdog->stop();
        m_lastSeekWasKeyframe = false;   // nothing to finish (finishSeek())
        m_readOnIsNext = false;
        m_dropWithNextSeek = false;
        tellDemuxerOffset();
        return;
    }
    sendSeek(target, exact);
}

bool MpvPlayer::Private::mpvHoldsTheEnd() const
{
    // (m_endBySeek: on the last frame, paused, after a seek there.)
    return m_endBySeek || endReachedNow();
}

void MpvPlayer::Private::tellDemuxerOffset()
{
    if (m_demuxerOffset != m_offsetTold
        && mpv_set_property_async(m_mpv, kOffsetReply, "hr-seek-demuxer-offset", MPV_FORMAT_DOUBLE, &m_demuxerOffset) >= 0)
        m_offsetTold = m_demuxerOffset;
}

std::optional<double> MpvPlayer::Private::numberNow(std::optional<double> endplace::Readings::*answer,
                                                    const char *name) const
{
    if (m_readings)
        return *m_readings.*answer;
    double value = 0.0;
    if (mpv_get_property(m_mpv, name, MPV_FORMAT_DOUBLE, &value) < 0)
        return std::nullopt;
    return value;
}

std::optional<double> MpvPlayer::Private::timeNow() const
{
    return numberNow(&endplace::Readings::time, "time-pos");
}

bool MpvPlayer::Private::endReachedNow() const
{
    if (m_readings)
        return m_readings->atEnd.value_or(false);
    int eof = 0;
    return mpv_get_property(m_mpv, "eof-reached", MPV_FORMAT_FLAG, &eof) >= 0 && eof;
}

void MpvPlayer::Private::sendSeek(double target, bool exact)
{
    // A seek leaves a held end, from now: mpv says so (eof-reached off)
    // only after the seek has landed, its state changes coming last. Until
    // then the end it held would still count (setVideoOn(), and Play there
    // starting the film again, tst_no_opengl
    // aSeekBackFromAHeldEndAsThePictureComesBack). Playing on to the end,
    // it says the end again.
    m_atEnd = false;
    m_saidCutShort = false;
    m_endBySeek = false;
    m_endNotSaid = false;
    m_seeking = true;
    ReadStops::of(q)->skipSent();
    m_seekExact = exact;
    m_ownSeekWatch = false;
    m_ownSeekRan = false;
    m_ownSeekTimer->stop();
    // In a reach (startReach()): the seek asked for, whose restart is its
    // own.
    if (m_reach.active)
        m_reach.landing = true;
    // Past the end mpv read a growing file to: it reads on first, and the
    // seek goes once that has landed (endSeek()), once. A newer seek
    // replaces it.
    m_seekAfterReadOn = -1;
    m_seekNotRunYet = false;
    const bool readOnMade = std::exchange(m_seekReadOnMade, false);
    const bool readOnsDrop = std::exchange(m_dropWithNextSeek, false);
    SeekReadOn readOn;
    if (std::exchange(m_readOnIsNext, false)) {
        readOn.drop = true;   // a read on (readOnFromHere()): decided there
    } else {
        // Another seek, one of the person's that took the place of a read
        // on waiting behind a keyframe seek: decided as for any seek (a
        // step back first, past what mpv read in an MP4), and it drops
        // what mpv read ahead all the same, for the read on.
        if (!readOnMade)
            readOn = readOnForASeek(target);
        readOn.drop = readOn.drop || readOnsDrop;
    }
    if (readOn.first >= 0) {
        m_seekAfterReadOn = target;
        target = readOn.first;
    }
    if (exact)
        m_seekWatchdog->stop();
    else
        m_seekWatchdog->start();
    // An exact seek in MPEG-TS past the last keyframe of a film whose
    // keyframes are far apart (a screen recording, or a film made with
    // FFmpeg's x264 defaults: one every 250 pictures, 10 s at 25 a second):
    // FFmpeg finds a place in a TS file by its clock and reads on from
    // there to the next keyframe, and with none after it there is nothing to
    // decode. mpv met the file's end, and with nothing holding it (more
    // files after it in the list), ended the file: Undo of a cleared list
    // or a move back into its last stretch, or the bar taken there, went
    // on to the next file. Held open at its end (mpv's keep-open), mpv goes
    // back to the file's last picture instead, which comes out well before
    // the target, and the seek goes again from further back
    // (seekAgainIfEarly()), until it lands. Not paused there: mpv goes on as
    // it was. The hold is let go as the seek lands (endSeek()). Also while
    // mpv hasn't said the file's format, as it opens: the way back after
    // Undo is sought then. Not for a seek to the end or past it: the film
    // plays on to the next file there.
    // Paused, any seek in a film holds the end so, wherever it goes and
    // whatever the format, and on past its landing; and so does any while
    // the seek bar is held (staysAtItsEnd()).
    // A hold there already lasts until a seek short of the end has landed:
    // let go before it, at the end (the seek bar let go), the file could end
    // first. And with a drop it is neither taken nor let go before the seek
    // lands: a change of keep-open just queued has the drop refused
    // (dropReadAhead()).
    const bool shortOfTheEnd = m_duration <= 0 || target < m_duration;
    holdEndForSeek((shortOfTheEnd && exact && (m_fileFormat.isEmpty() || isMpegTs()))
                   || (m_seekHoldsEnd ? shortOfTheEnd || readOn.drop || staysAtItsEnd()
                                      : staysAtItsEnd() && !readOn.drop));
    // Sound whose every sample builds on the one before
    // (medialength::seekingFor(), fromStart): mpv's reader goes back to 0 s
    // exactly, as far back as the target is (mpv's hr-seek-demuxer-offset,
    // set for this seek), and the decoder decodes from there, up to the
    // target. Decoded from anywhere else, its running values start from
    // nothing and the sound plays wrong to the end of the file. 0 s
    // exactly, not further back: High Voltage's ALP reader goes back to
    // 0 s and nowhere else, and a seek before the start (mpv's offset of
    // 100000 s) landed it a packet on, the sound 16 dB too quiet (mpv
    // 0.41). The offset is this seek's: the next file's starts at 0 again
    // (MPV_EVENT_START_FILE), and each seek here sets its own. The offset
    // and the target the very same number: mpv keeps the offset as a float
    // (single precision), so the target is made one, and sent in full, not
    // to the millisecond (secondsArg()). Any difference was a seek to just
    // off 0 s, which ALP's reader refused ("Seek failed"): -0.0005 s with
    // the target a fraction of a millisecond off its text, and 0.000023 s
    // with the text's 3588.001 s against the float's 3588.0009766 (mpv
    // 0.41, 18 December 2026). A float is within 0.25 ms of the target
    // through 4096 s, and within 4 ms through 18 hours.
    QString targetText = secondsArg(target);
    if (m_seekSupport.fromStart && exact) {
        target = double(float(target));
        targetText = QString::number(target, 'f', 9);
        m_demuxerOffset = target;
    } else {
        m_seekedFromElsewhere = true;
    }
    // To the start, or within a second of it, in MPEG-TS and MPEG-PS: from
    // the file's first byte. FFmpeg finds a place there by the time each
    // picture is decoded, which in a film with B-frames comes before the
    // time it is shown: for the start's own time it finds the second or
    // third picture, past the first keyframe, and mpv shows the next
    // keyframe. B, the bar, or Play at the end started such a film 10 s in
    // where its keyframes are 10 s apart, up to 1 s in in a TV recording
    // (tst_player backToTheStartShowsTheFirstPicture). Sought before the
    // file's first time, FFmpeg gives its first byte, and mpv decodes a
    // second at most from there. As far before as an offset goes: a film of
    // one picture a second decodes its first one seconds before it shows.
    // The offset is this seek's alone (endSeek()). A keyframe seek (the bar
    // held at its start) takes no offset, so there it goes as an exact one.
    const bool fromFirstByte
        = m_seekTarget < kNearTheStart && (isMpegTs() || m_fileFormat == QLatin1String("mpeg"));
    if (fromFirstByte && m_demuxerOffset < kMaxDemuxerOffset) {
        if (m_offsetBeforeEarly < 0)
            m_offsetBeforeEarly = m_demuxerOffset;
        m_demuxerOffset = kMaxDemuxerOffset;
    }
    tellDemuxerOffset();
    // A keyframe seek goes to the keyframe at or before the target going
    // back, and at or after it going forward (mpv picks that from where the
    // picture is), so the picture always moves the way it was asked to.
    const QString flags = exact || fromFirstByte ? QStringLiteral("absolute+exact")
                                                 : QStringLiteral("absolute+keyframes");
    m_sentSeekTarget = targetText;   // sent again as it was, if mpv loses it (seekAgainAsSent())
    m_sentSeekFlags = flags;
    // Its playback-restart is the first one after mpv runs it
    // (MPV_EVENT_SEEK), once it has replied to this very command: one that
    // comes before belongs to something mpv did before it ran the seek (the
    // file's first picture, or a seek this one replaced), and must not end
    // it (onSeekTaken()).
    ++m_seekSerial;
    m_seekTaken = false;
    qCDebug(lcSeek, "[%05lld] #%llu sent: %.3f s %s%s", seekLogClock(), m_seekSerial, target,
            exact ? "exact" : "keyframe", readOn.drop ? ", what mpv read ahead dropped first" : "");
    int err;
    if (readOn.drop) {
        // The wake goes with the drop, once nothing can refuse it
        // (dropReadAhead()).
        err = sendSeekAfterADrop(targetText, flags);
    } else {
        // A Matroska download's reader that waits for its next cluster lets
        // go now, or mpv would run the seek only once that cluster has come
        // (GrowingMatroska.h).
        growingmkv::wake(m_mpv);
        NodeBuilder node(QVariantList{QStringLiteral("seek"), targetText, flags});
        err = mpv_command_node_async(m_mpv, kSeekReplyTag | m_seekSerial, node.node());
    }
    if (err < 0) {
        m_seekTaken = true;
        const quint64 serial = m_seekSerial;
        QMetaObject::invokeMethod(q, [this, serial] {
            if (m_seeking && m_seekSerial == serial)
                endSeek(false);
        }, Qt::QueuedConnection);
    }
}

void MpvPlayer::Private::onSeekDone()
{
    if (!m_seeking || !m_seekTaken || m_seekNotRunYet) {
        qCDebug(lcSeek, "[%05lld] playback-restart, not for #%llu (%s)", seekLogClock(), m_seekSerial,
                !m_seeking ? "no seek running" : m_seekTaken ? "mpv hasn't run it yet" : "mpv hasn't taken it yet");
        return;   // no seek, or a restart from before mpv took (or ran) it (sendSeek())
    }
    endSeek(true);
}

void MpvPlayer::Private::onLeftHardwareDecoding()
{
    // If that was the file's last data (a file cut short), mpv may never go
    // on: the new decoder waits for packets that were all sent before it
    // (checked on macOS 26 with VideoToolbox, mpv of 3 December 2026). A
    // seek mpv runs then never lands: it is sent again.
    m_fallbackAt = m_position;
    m_fallbackCheck->start();
    seekAgainAsSent("mpv left hardware decoding as it made the seek");
}

void MpvPlayer::Private::keepReadPlace()
{
    const std::optional<endplace::Place> place = m_endPlaces ? m_endPlaces->last(m_playingEntry) : std::nullopt;
    ReadStops::of(q)->filtersChange(place ? place->readTo : -1);
}

void MpvPlayer::Private::checkDecoderAfterFallback()
{
    if (!m_mpv || m_position != m_fallbackAt)
        return;   // gone, or decoding on
    // A paused file stands still anyway, and so does a seek's place until
    // it lands (one mpv ran as it left hardware decoding went again, from
    // the start: seekAgainAsSent()): look again. Restarting the
    // decoder in the middle of a seek would lose what mpv sent it once
    // more, with no seek of mpv's own after it to read it again.
    if (m_paused || m_seeking) {
        m_fallbackCheck->start();
        return;
    }
    // Standing still with all its data read: decoded again from here, in
    // software. For this file only (file-local-options): the next one tries
    // the hardware again. mpv starts its decoder over at the change, which
    // frees it; the file then plays on, or ends as cut short.
    if (!q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool())
        return;
    qInfo("mpv: the decoder stood still after leaving hardware decoding: this file is decoded in software");
    // At the change mpv goes again to where it is, and forgets how far it had
    // read. Of a film whose disk was away while it was paused, that is what
    // tells that it stopped there: the disk is back by now, and answers.
    keepReadPlace();
    mpv_set_property_string(m_mpv, "file-local-options/hwdec", "no");
}

void MpvPlayer::Private::seekAgainAsSent(const char *why)
{
    // Only a seek that mpv runs now: one it hasn't run yet starts the
    // decoder and the filters over when it runs, as every seek does.
    if (!m_seeking || !m_seekTaken || m_seekNotRunYet || m_sentSeekTarget.isEmpty())
        return;
    // For its filters see writeVrFilters(). As mpv leaves hardware decoding
    // (onLeftHardwareDecoding()), its new decoder gets none of what mpv sent
    // the hardware one: the pictures it had decoded and not yet handed on
    // (up to four held back by mpv itself, more by the decoder in a film
    // with B-frames), the packets, and the file's end if mpv had sent that
    // too. In a file cut
    // short the broken frame is the last, and FFmpeg's decoder, which
    // decodes in several threads, reports it only as it is emptied at the
    // end: mpv has sent all of the file by then, its new decoder waits for
    // packets that never come, and the seek never lands. Seen on a Mac
    // (VideoToolbox, mpv 0.42-248) as a skip to the last picture of a film
    // cut off half-way that was still running 5 s on (tst_window
    // wholeFilmThatWarnsIsNotCutShortAfterNext, "half missing, Next on a
    // busy computer"). On Linux, with that mpv's fallback forced, the
    // same; and there Play, the switch to software decoding
    // (checkDecoderAfterFallback()) and waiting didn't help: only another
    // seek or another file did, and the film was never said to be cut
    // short. Asked again, mpv decodes from the keyframe once more, in the
    // decoder it has now, and the seek lands where it was asked to. The
    // same command, under a number of its own: its playback-restart is the
    // first after mpv runs it (onSeekTaken()), and the lost seek's, should
    // it come all the same, is before that.
    ++m_seekSerial;
    m_seekTaken = false;
    qCDebug(lcSeek, "[%05lld] #%llu sent again: %s %s (%s)", seekLogClock(), m_seekSerial,
            qPrintable(m_sentSeekTarget), qPrintable(m_sentSeekFlags), why);
    growingmkv::wake(m_mpv);
    NodeBuilder node(QVariantList{QStringLiteral("seek"), m_sentSeekTarget, m_sentSeekFlags});
    if (mpv_command_node_async(m_mpv, kSeekReplyTag | m_seekSerial, node.node()) < 0) {
        m_seekTaken = true;
        const quint64 serial = m_seekSerial;
        QMetaObject::invokeMethod(q, [this, serial] {
            if (m_seeking && m_seekSerial == serial)
                endSeek(false);
        }, Qt::QueuedConnection);
    }
}

void MpvPlayer::Private::checkSeekIgnored()
{
    if (!m_seeking) {
        m_seekCheck->stop();
        return;
    }
    if (!m_seekTaken || m_seekTakenClock.elapsed() < kSeekIgnoredMs)
        return;
    // mpv runs a seek it took on its next turn, and is "seeking" from then
    // until the picture is there (and its playback-restart is sent). Not
    // seeking a second later: it dropped the seek ("Cannot seek in this
    // stream"), or it is done and its restart waits unread. Its answer is
    // read after all it sent before, so a seek still open then is one it
    // dropped.
    q->readMpvProperty(QStringLiteral("seeking"), q, [this, serial = m_seekSerial](const QVariant &seeking) {
        if (seeking.toBool() || !m_seeking || !m_seekTaken || m_seekSerial != serial)
            return;
        qInfo("mpv: a seek to %.1f s was not made (the file can't be seeked there)", m_seekTarget);
        endSeek(false);
    });
}

// The place in a song with a still picture (a cover) when mpv's time reads
// `time`, and it was last known at `place`. An exact seek to the song's end
// lands past its last sound: with none left to tell the time, mpv gives the
// picture's own instead, 0:00 (handle_playback_time() in its playloop.c),
// and the song stood at its beginning: Left and then Play started it over.
// That is so only once both have ended, which is what eof-reached says; a
// song without a picture keeps the time it was sent to. (A time further on
// is the sound's: the end of what has come of a download, which mpv calls an
// end too.)
double MpvPlayer::Private::placeInASongWithACover(double time, double place) const
{
    if (time > kHeldShortfall || place - time <= kHeldShortfall)
        return time;
    return endReachedNow() ? place : time;
}

void MpvPlayer::Private::endSeek(bool landed)
{
    // The wake of a drop is for the read that the drop starts, which would
    // hold up the seek: once the seek has ended, a read that waits at the
    // download's edge waits as any does. mpv may have made the seek with
    // no read of the stream (all it needed in its own buffer, 128 KB), and
    // that wake stayed until a read long after (here 1 run in 3, paused),
    // which then ended at once, as if the file had (tst_player
    // downloadInBurstsPlaysWholeAndReadsOnOnce).
    if (std::exchange(m_dropWoke, false))
        growingmkv::unwake(m_mpv);
    // mpv has read on from where it played (sendSeek()): now the seek
    // asked for, unless another one waits to replace it.
    if (m_seekAfterReadOn >= 0) {
        const double target = std::exchange(m_seekAfterReadOn, -1);
        qCDebug(lcSeek, "[%05lld] #%llu read on (%s): the seek to %.3f s goes", seekLogClock(), m_seekSerial,
                landed ? "landed" : "not made", target);
        if (!m_seekPending) {
            m_seekReadOnMade = true;
            sendSeek(target, m_seekExact);
            return;
        }
    }
    // time-pos changes that came during the seek were not passed on; this
    // is where the picture is now (it may not change again while paused).
    if (const std::optional<double> time = timeNow()) {
        double pos = *time;
#ifdef VP_TEST_HOOKS
        if (landed && m_seekExact && isMpegTs() && m_duration > 0 && m_seekTarget >= m_duration - 1.0
            && g_endLandingReadsTarget.exchange(false))
            pos = m_seekTarget;   // mpvtesthooks::readNextEndLandingAsTarget()
        else if (landed && m_seekExact && isMpegTs() && g_tsLandingEarlyBy.load() > 0)
            pos = std::max(0.0, m_seekTarget - g_tsLandingEarlyBy.exchange(0.0));   // readNextTsLandingEarly()
#endif
        if (landed && m_videoTrack == VideoTrack::Still && !m_soundCodec.isEmpty())
            pos = placeInASongWithACover(pos, m_seekTarget);
        m_position = pos;
        m_checkNextTime = true;   // mpv's report of its time may still be the seek's target
        // An estimated length a seek landed past was short, as one playback
        // passes (applyTimePos(), which mpv's report of this place, the
        // same, no longer reaches): paused on a raw MPEG-4 film estimated
        // at 4 s, the bar ended at 4 s with the picture at 8 s.
        // So too a raw video's count of what was written as a seek past it
        // was asked for (m_seekIntoGrowingRaw), where that count came first.
        // And a raw video's count that the seek landed past, though the
        // file hadn't grown when it was asked for: it has grown since (a
        // recording still being written), and mpv found the new pictures.
        // A skip cut to the count (seekTo()) landed on the first picture
        // written after it, 27 ms past it at 15 a second: the bar was
        // shorter than the place shown (tst_player
        // rawVideoSkipsStopAtWhatIsWritten, about 1 run in 100 on a busy
        // computer, where mpv took its next read after the file grew).
        const bool pastRawCount = m_rawVideoCounted && m_duration > 0 && pos > m_duration;
        if (landed && (m_durationEstimated || m_seekIntoGrowingRaw || pastRawCount)) {
            // A count of what was written came in before the skip landed,
            // short of where it landed (or kept the length an estimate for
            // that: countRawVideoLength()): the recording has gone on past
            // it, as mpv waited for more of it there. The length stays
            // open, an estimate, until a count reaches the place, not a
            // counted length that the place stands at: paused there, the
            // window took that for the end, and Play started the film again
            // from 0:00 (MainWindow::heldAtEnd(), the separate check of 17
            // December). Counted again, at a pace, if the file has grown
            // since that count took its size.
            const bool pastCount
                = (m_seekIntoGrowingRaw && m_rawVideoCounted && m_durationEstimated) || pastRawCount;
            m_estimatePassed = std::max(m_estimatePassed, pos);
            if (m_duration > 0 && pos > m_duration)
                setDurationOverride(pos);
            if (pastCount) {
                // (Not grown, mpv can't have found a picture past the
                // count: the count stands.)
                if (rawVideoGrew() || m_seekIntoGrowingRaw)
                    m_durationEstimated = true;
            }
        }
    }
    qCDebug(lcSeek, "[%05lld] #%llu %s: target %.3f s, picture at %.3f s%s", seekLogClock(), m_seekSerial,
            landed ? "done" : "not made", m_seekTarget, m_position, m_seekPending ? ", the waiting seek goes next" : "");
    // An exact seek that landed on a later keyframe: start further back and
    // seek again (see kLateSeek). The position stays the target meanwhile.
    if (landed && m_seekExact && !m_seekPending && m_position - m_seekTarget > kLateSeek
        && m_seekTarget >= kNearTheStart && m_lateRetries < kMaxLateRetries && m_demuxerOffset < kMaxDemuxerOffset
        && (m_duration <= 0 || m_seekTarget < m_duration - 1.0)) {
        const double late = m_position - m_seekTarget;
        m_demuxerOffset = std::min(kMaxDemuxerOffset, std::max(2 * m_demuxerOffset, std::ceil(late + 1.0)));
        qInfo("mpv: an exact seek landed %.1f s late; seeking from %.0f s earlier", late, m_demuxerOffset);
        ++m_lateRetries;
        // Or it landed on the file's end, with nothing to play where it went
        // (its disk just stopped): the last of a list is held there, and mpv
        // paused it by itself. From further back it can land on a picture
        // that mpv could still read, and stood there, paused, with no word
        // of the disk. So it plays on from where it lands, as it was asked
        // to: to that end again, which says what it is.
        m_playFromSeek = !m_pauseLastAsked;
        sendSeek(m_seekTarget, true);
        return;
    }
    // The same for one that showed a picture well before its target, in
    // MPEG-TS (seekAgainIfEarly()).
    if (landed && (seekAgainIfEarly() || seekAgainIfNoPicture()))
        return;
    // One to the start went from the file's first byte (sendSeek()): the
    // offset for that goes with it. mpv makes exact seeks of its own as the
    // film plays on (a filter or a track changed), which would decode a
    // minute with it.
    if (m_offsetBeforeEarly >= 0 && m_seekTarget < kNearTheStart) {
        m_demuxerOffset = std::exchange(m_offsetBeforeEarly, -1);
    }
    // At the end, the seek may have shown no picture at all, though its
    // restart said the target: mpv then seeks its last frame on its own
    // (playing, the bar to the end of a TV recording showed 0.7 s short),
    // and the player seeks again from further back (checkOwnSeek()).
    m_ownSeekWatch = landed && m_seekExact && !m_seekPending && mayMissItsPicture() && m_duration > 0
                     && m_seekTarget >= m_duration - 1.0;
    // Landed, or not made: the end is no longer held for it (sendSeek()).
    // Paused in a film, it is held until Play (askPause()), and while the
    // seek bar is held (setSeekBarHeld()). A seek waiting to go next
    // decides it itself, below: let go before it, the file could end where
    // this one landed.
    if (!m_seekPending)
        holdEndForSeek(staysAtItsEnd());
    m_seeking = false;
    m_endMayBeStale = false;
    m_seekWatchdog->stop();
    m_seekCheck->stop();
    // Paused, an exact seek to the end of a file whose end is held stops on
    // its last frame, and mpv doesn't call that the end: paused there before
    // the end and skipping past it, or back from the end and at once past it
    // again. Nothing is left to play, as at the end mpv holds: the list has
    // finished, so a file added then plays, and Previous goes back a file
    // (tst_window pausedSkipPastTheEndFinishesTheList, seekingPastTheEndHolds).
    // Playing, mpv goes on to its end, and holds it.
    // Not in a raw video still being written, past what was written when
    // the seek was asked for (seekTo()): paused on a recording, Right past
    // its written part was "held at the end" where the count of that part
    // came before the seek landed, and Play started it again from 0:00.
    // Paused is the pause asked last (isPauseAsked()), not mpv's report of
    // it: mpv sends a change of its state only once every other report is
    // read (mpv_wait_event() in its client.c), so on a busy computer, where
    // the window reads them late, a pause asked right before the seek comes
    // after its landing, though mpv had paused before it ran the seek. The
    // window took the landing as one in a playing file, which mpv takes on
    // to its end, and mpv, paused on the last frame, never said the end:
    // the list never finished (tst_window seekBackFromTheListsEndPlays, 2
    // CI runs of 18 December 2026). A play asked after the pause, not yet
    // run: mpv plays on to its end and says it there.
    const bool endLanded = landed && m_seekExact && !m_seekPending && q->isPauseAsked() && m_holdAtEnd
                           && m_duration > 0 && !m_durationEstimated && m_seekTarget >= m_duration
                           && !m_seekIntoGrowingRaw;
    // Paused on sound alone, mpv's time reads short of an exact seek that
    // landed (see m_seekHeld): the place is the target. One that landed
    // late (no more retries above) is where mpv says.
    // So too in a reach (startReach()): mpv is held paused there, whatever
    // the pause the window goes by (endReach()).
    // Paused is the pause asked last (isPauseAsked()), not mpv's report of
    // it: mpv sends a change of its state only once every other report is
    // read (mpv_wait_event() in its client.c), so on a busy computer a pause
    // asked right before the seek is said after its landing, though mpv had
    // paused before it ran the seek, and the place was mpv's short reading,
    // the next jump counted from there (tst_player
    // aPauseJustBeforeASongJumpHoldsItsTarget). A play asked before the
    // seek: mpv plays from it, and its time is where playback is.
    m_seekHeld = landed && m_seekExact && !m_seekPending && (q->isPauseAsked() || m_reach.active)
                 && m_position - m_seekTarget <= kLateSeek && m_seekTarget - m_position <= kHeldShortfall
                 && !showsMovingPicture();
    if (m_seekHeld && m_position != m_seekTarget)
        qCDebug(lcSeek, "[%05lld] paused on sound: at the target, mpv reads %.3f s", seekLogClock(), m_position);
    // A seek that wasn't made leaves the picture where it was: relative
    // seeks count from there again, and there is nothing to finish.
    if (!landed && !m_seekPending)
        m_lastSeekWasKeyframe = false;
    if (m_seekPending) {
        m_seekPending = false;
        // One that waited for a decode from the start (seekTo()): decided
        // now as any seek, mpv free to answer.
        if (m_seekSupport.fromStart)
            seekTo(m_pendingTarget, m_pendingExact);
        else
            startSeek(m_pendingTarget, m_pendingExact);
        if (!m_seeking)
            holdEndForSeek(staysAtItsEnd());   // not made, or it waits
    }
    if (!m_seeking) {
        tellDemuxerOffset();
        emit q->positionChanged(q->position());
    }
    // A reach's seek has landed (startReach()): pause goes back.
    if (!m_seeking && !m_seekPending)
        endReach();
    // Asked to play from where this seek goes (askPause()): mpv may have met
    // the end of the last of a list after that, and paused there by itself
    // (a keyframe seek back from the end of an MPEG-TS film can land on the
    // end again). Asked once more: playing already, mpv changes nothing.
    if (!m_seeking && (m_seekExact || !landed) && std::exchange(m_playFromSeek, false) && landed && m_holdAtEnd
        && m_seekTarget < m_duration - 1.0)
        askPause(false);
    if (endLanded && !m_atEnd && !m_endBySeek) {
        qCDebug(lcSeek, "[%05lld] paused at the end: held there", seekLogClock());
        m_endBySeek = true;
        emit q->reachedEnd();
    }
}

void MpvPlayer::Private::checkOwnSeek()
{
    // mpv's own seek after an exact one to the end of an MPEG-TS file
    // (endSeek()), to its last frame. mpv makes it only when the seek put
    // no picture on the screen: at a file's end, its keep-open seeks the
    // last frame if its video output has none (handle_keep_open() in mpv's
    // playloop.c, 0.37 and the Windows and Mac builds' alike). It starts
    // from about the same place (half a second further back), and mpv gives
    // it no second try. In a full-HD camcorder film (50 pictures a second,
    // a keyframe every 5 s) it showed no picture either 1 jump in 8 on a
    // quiet computer and 3 in 5 on a busy one: the screen kept the picture
    // from before the jump, and mpv's time read the end. Its time can't
    // tell a picture from none: with none it is the place sought, or the
    // sound's place, where sound came first (which alone, and only when it
    // came within this look, sent the player to seek again before). So at
    // the first look the player seeks again from further back, whatever
    // the time reads: by how far short it reads, if well short
    // (seekAgainIfEarly()), else twice as far back as the last try, 2 s at
    // least. A try that shows no picture brings mpv's own seek again, and
    // the next try, up to kMaxEarlyRetries and a minute back (tst_player
    // tsSeekToTheEndShowsTheLastPicture, a film with no sound, where the
    // time always stayed at the end). mpv says no restart for its own seek
    // and, paused, may not say its new time either (one run in 36 beside 11
    // others): with no more tries left, its time is read for
    // kOwnSeekWatchMs.
    if (!m_ownSeekRan || m_seeking || m_ownSeekClock.elapsed() > kOwnSeekWatchMs) {
        m_ownSeekRan = false;
        m_ownSeekTimer->stop();
        return;
    }
    // (Its new time may have come already, as the first report after the
    // seek: what is read now is looked at all the same.)
    q->readMpvProperty(QStringLiteral("time-pos"), q, [this, serial = m_seekSerial](const QVariant &time) {
        if (time.isValid() && m_ownSeekRan && !m_seeking && m_seekSerial == serial)
            lookAtOwnSeek(time.toDouble());
    });
}

void MpvPlayer::Private::lookAtOwnSeek(double pos)
{
    const bool moved = pos != m_position;
    m_position = pos;
    if (seekAgainIfEarly()) {
        qCDebug(lcSeek, "[%05lld] #%llu mpv's own seek showed %.3f s", seekLogClock(), m_seekSerial, pos);
        return;   // (sendSeek() ends the watch)
    }
    // Not stopped by a landing where the one before was, as an early one is
    // (seekAgainIfEarly()): with no picture, each reads the target.
    if (m_seekExact && !m_seekPending && mayMissItsPicture() && m_earlyRetries < kMaxEarlyRetries
        && m_demuxerOffset < kMaxDemuxerOffset) {
        if (m_offsetBeforeEarly < 0)
            m_offsetBeforeEarly = m_demuxerOffset;
        m_demuxerOffset = std::min(kMaxDemuxerOffset, std::max(2 * m_demuxerOffset, kNoPictureOffset));
        qInfo("mpv: an exact seek to the end showed no picture (mpv's time reads %.3f s); seeking from %.0f s earlier",
              pos, m_demuxerOffset);
        ++m_earlyRetries;
        sendSeek(m_seekTarget, true);
        return;
    }
    if (moved)
        emit q->positionChanged(q->position());
}

bool MpvPlayer::Private::isMpegTs() const
{
    return m_tsRecording || m_fileFormat == QLatin1String("mpegts");
}

bool MpvPlayer::Private::mayMissItsPicture() const
{
    // FFmpeg finds a place in an MPEG-TS film by its clock, not by its
    // keyframes: near the end, or as the film's sound runs on past its
    // picture, an exact seek may find no picture to decode, and goes again
    // from further back (seekAgainIfEarly(), seekAgainIfNoPicture(),
    // checkOwnSeek()). So it does in MPEG-PS (.mpg, .vob), and in FLV
    // without an index. Paused in one, or with the seek bar held, a skip
    // into its last second stays in the film (staysAtItsEnd()), on the
    // picture from before it: there they go again too, and only there. Also
    // with no picture shown yet: a film paused at its end as it opens (Undo
    // of a cleared list), or one that mpv has a moving picture for, skipped
    // in just as it opens.
    const bool staysThere = staysAtItsEnd() && m_duration > 0 && m_seekTarget >= m_duration - 1.0;
    if (isMpegTs())
        return m_fileHadVideo || m_videoTrack == VideoTrack::Moving || staysThere;
    return staysThere && (m_fileFormat == QLatin1String("mpeg") || m_fileFormat == QLatin1String("flv"));
}

bool MpvPlayer::Private::seekAgainIfEarly()
{
    // An exact seek in an MPEG-TS file (.ts, .m2ts, .mts; a recording
    // still being written too, lookForTsGrowth()) that showed a picture
    // well before its target. FFmpeg finds a place in one by the file's
    // clock, not by its keyframes: near the end that place can come after
    // the last keyframe, nothing can be shown from there, and mpv takes the
    // seek back to a frame before it (its "seeking to last frame", which
    // shows about the place FFmpeg found). The bar taken to the end of a
    // 2-minute TV recording, or Right there, showed 0.5-0.7 s before its
    // last picture (a keyframe every 0.5-5 s); a stopped recording 0.5 to
    // 0.8 s, and 2 s in one with B-frames read as it came (tst_player
    // tsSkipToAStoppedRecordingsEndLandsAtOnce, tsSeekToTheEndShowsTheLastPicture).
    // Seeking again from further back (mpv's hr-seek-demuxer-offset) finds
    // a keyframe before the target. Each try goes back twice as far, up to
    // a minute: from 2, 4 and 8 s only (three tries), a film with a
    // keyframe every 10 s showed 8 s before its end. A landing where the
    // one before was is the last picture there is (a film whose sound goes
    // on past its picture, or a length counted long): no more tries. The
    // offset goes back to what it was with the next seek asked for
    // (seekTo()), so seeks elsewhere in the file decode no more than before.
    if (!m_seekExact || m_seekPending || !mayMissItsPicture() || m_seekTarget - m_position <= kLateSeek
        || m_earlyRetries >= kMaxEarlyRetries || m_demuxerOffset >= kMaxDemuxerOffset
        || (m_earlyRetries > 0 && std::abs(m_position - m_earlyLanding) < kSameLanding))
        return false;
    const double early = m_seekTarget - m_position;
    if (m_offsetBeforeEarly < 0)
        m_offsetBeforeEarly = m_demuxerOffset;
    m_earlyLanding = m_position;
    m_demuxerOffset = std::min(kMaxDemuxerOffset, std::max(2 * m_demuxerOffset, std::ceil(early + 1.0)));
    qInfo("mpv: an exact seek landed %.1f s early; seeking from %.0f s earlier", early, m_demuxerOffset);
    ++m_earlyRetries;
    sendSeek(m_seekTarget, true);
    return true;
}

bool MpvPlayer::Private::seekAgainIfNoPicture()
{
    // An exact seek in an MPEG-TS film whose sound goes on past its last
    // picture (some TV and camcorder recordings), that landed where the
    // sound still plays but past the film's last keyframe. FFmpeg finds a
    // place in a TS file by its clock and reads on from there to the next
    // keyframe: past the last one there is none, so nothing is decoded,
    // and mpv lands on the sound alone. Its time reads the target, as it
    // should, but no picture came: the one from before the skip stayed on
    // the screen (paused, the bar to 20.0 s of a film whose picture ends
    // at 20 s and its sound at 23 s kept the picture of 11.5 s; Right from
    // 15 s to 20 s kept 15 s).
    //
    // mpv says no word of a seek that decoded no picture, but the rate of
    // the pictures it has shown since the seek (estimated-vf-fps) is there
    // only once it showed one. So the seek goes again from further back, as
    // one that landed early does (seekAgainIfEarly()): from a keyframe
    // before the target mpv decodes on to the target, or to the film's
    // last picture and shows that (its hr-seek past the end of the video)
    // (tst_player tsSkipIntoSoundPastThePictureShowsTheLastPicture). Twice
    // as far back each time, 2 s at least, with the same limits. Only while
    // the sound plays (mpv's audio-pts is there only then). That takes in
    // a jump to the very end of a film whose sound lasts to it (Right to
    // the end of tst_player's film with a keyframe every 10 s): with no
    // picture and the sound still playing, the player seeks again here,
    // before mpv seeks its last frame on its own, so the watch for that
    // (checkOwnSeek()) isn't reached. Where no sound plays at the landing
    // (a film with no sound, or past the sound's end), or the tries here
    // have run out, mpv seeks its last frame on its own, and the player
    // seeks again after that (checkOwnSeek()). A film whose sound ends just
    // before its picture (the TV recording, by 66 ms) can go either way,
    // as mpv does or doesn't still report audio-pts at the landing.
    if (!m_seekExact || m_seekPending || m_pictureOff || !mayMissItsPicture()
        || m_earlyRetries >= kMaxEarlyRetries || m_demuxerOffset >= kMaxDemuxerOffset)
        return false;
    if (numberNow(&endplace::Readings::pictureRate, "estimated-vf-fps").value_or(0.0) > 0)
        return false;   // a picture came
    if (!numberNow(&endplace::Readings::soundTime, "audio-pts") || !showsMovingPicture())
        return false;   // no sound playing (the file's end: mpv's own seek), or no film to show
    if (m_offsetBeforeEarly < 0)
        m_offsetBeforeEarly = m_demuxerOffset;
    m_demuxerOffset = std::min(kMaxDemuxerOffset, std::max(2 * m_demuxerOffset, kNoPictureOffset));
    qInfo("mpv: an exact seek to %.1f s landed on sound alone, with no picture; seeking from %.0f s earlier",
          m_seekTarget, m_demuxerOffset);
    ++m_earlyRetries;
    sendSeek(m_seekTarget, true);
    return true;
}

void MpvPlayer::Private::applyFileFormat(const QString &format)
{
    m_formatAsked = false;
    m_fileFormat = format;
    if (format != QLatin1String("mjpeg") && localstreams::isMotionJpegFileName(m_currentFile)
        && m_durationOverride == 0 && m_durationEstimated) {
        // Named so, but not raw Motion JPEG (an AVI, say): its own
        // length, asked for again, as at its load.
        m_durationOverride = -1;
        m_durationEstimated = false;
        mpv_get_property_async(m_mpv, kLengthReplyTag | m_fileGeneration, "duration", MPV_FORMAT_DOUBLE);
    }
    updateSeeking();
    countFramesIfNeeded(format);
    useOggPageOffset();
    // HEVC in MPEG-TS: its keyframes are looked for. Any other file's
    // place in the queue for that look (FILE_LOADED) ends here, and an
    // exact seek waiting for it goes.
    if (format == QLatin1String("mpegts") && m_hevcVideo) {
        m_hevcTsFound = true;
        lookForKeyframeGap();
        if (m_keyframeWaitOver)
            useUnknownGapOffset();
    } else if (m_keyframeLookFor == m_fileGeneration) {
        m_keyframeLookFor = 0;
        endKeyframeWait(true);
    }
    // A seek that waited for it (seekTo()) goes now, as asked: cut to the
    // length only if that is one to cut to.
    if (!std::exchange(m_seekWaitsForFormat, false) || !m_seekPending)
        return;
    qCDebug(lcSeek, "[%05lld] the file's format is %s: the waiting seek goes", seekLogClock(),
            format.isEmpty() ? "unknown" : qPrintable(format));
    m_seekPending = false;
    m_seeking = false;
    m_askingReadOn = m_readOnIsNext;   // the waiting seek, a read on or not
    m_waitedSeekGoes = true;
    seekTo(m_pendingTarget, m_pendingExact);
    m_waitedSeekGoes = false;
    if (!m_seeking)
        emit q->positionChanged(q->position());   // not made (the file can't be seeked in)
}

void MpvPlayer::Private::checkLength()
{
    if (m_currentFile.contains(QLatin1String("://")))
        return;   // a URL: no file to count, and mpv knows how to seek it
    const quint64 generation = m_fileGeneration;
    m_fileSizeAsked = true;
    // MPEG audio and AVI: count the frames, off the GUI thread (milliseconds
    // for a song, well under a second for a file of gigabytes). A VBR MP3
    // without a length header, or an AVI whose header was never filled in,
    // says a wrong length.
    //
    // The format is asked for without waiting: right after a file loads,
    // mpv's core is busy starting the decoders and the video output, and a
    // plain read waits for it, freezing the window for 0.2-0.5 s at the
    // start of every file on a slow computer. The answer comes as an event
    // (countFramesIfNeeded()). It also says whether the file can be seeked
    // in at all (medialength::seekingFor()), so it is asked at once, not
    // after the look at the disk below.
    //
    // Its tracks first, the same way: a RealMedia file with RealAudio 14.4
    // sound alone can't be seeked in, whatever length it states
    // (medialength::seekingFor()), unless it is read with its sound's times
    // put right, which the name mpv opened it by tells, asked before the
    // others (mpv answers in the order asked). That name also tells a file
    // read through the app's stream that can't seek (RealAudio1.h).
    mpv_get_property_async(m_mpv, kOpenedAsReplyTag | generation, "stream-open-filename", MPV_FORMAT_STRING);
    mpv_get_property_async(m_mpv, kTracksReplyTag | generation, "track-list", MPV_FORMAT_NODE);
    mpv_get_property_async(m_mpv, kFormatReplyTag | generation, "file-format", MPV_FORMAT_STRING);
    m_formatAsked = true;

    // Its size, asked on a thread of its own: on a network drive each look
    // at the disk is a round trip to the server, which a busy share, a slow
    // Wi-Fi or a NAS whose disks are waking up stretches to a second or
    // more, and the window must not stop answering at the start of every
    // file. Used once it comes, if the same file still plays.
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    disklooks::start(disklooks::kFileSizeName, [self, box, path = m_currentFile, generation] {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const QFileInfo info(path);
        const qint64 bytes = info.isFile() ? info.size() : -1;   // -1: gone
        QMetaObject::invokeMethod(box, [self, generation, bytes] {
            if (self && self->d->m_fileGeneration == generation)
                self->d->applyFileSize(bytes);
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::applyFileSize(qint64 bytes)
{
    m_fileSizeAsked = false;
    if (bytes >= 0)
        m_fileBytes = bytes;   // else gone: lengths go on as they are
    // A length of over a day that came meanwhile (an AVI that claims years)
    // is judged now, against the size (applyDuration()). Unless its frames
    // were counted first: then the count stands.
    const double held = std::exchange(m_heldDuration, -1.0);
    if (held >= 0 && m_durationOverride < 0)
        applyDuration(held);
}

QString MpvPlayer::Private::audioOnlyCodec(const QVariantList &tracks)
{
    QString codec;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        const QString type = track.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("video") && !track.value(QStringLiteral("albumart")).toBool()
            && !track.value(QStringLiteral("image")).toBool())
            return {};   // a picture that moves: not sound alone
        if (type == QLatin1String("audio") && track.value(QStringLiteral("selected")).toBool())
            codec = track.value(QStringLiteral("codec")).toString();
    }
    return codec;
}

void MpvPlayer::Private::sayIfSoundUndecodable()
{
    const QVariantList tracks = std::exchange(m_unplayedSound, {});
    if (m_decoderCodecs && soundchoice::noSoundDecodable(tracks, *m_decoderCodecs)) {
        qInfo("mpv: %s plays with no sound: no decoder for any of its sound tracks",
              qPrintable(QFileInfo(m_currentFile).fileName()));
        emit q->soundUndecodable(m_currentFile);
    }
}

void MpvPlayer::Private::sayIfSoundUnusable()
{
    // Both, in either order: mpv's log comes after its other events. From
    // the restart on, mpv has the sound of a file that has any it can use.
    if (m_soundFailedFile != m_fileGeneration || m_restartedFile != m_fileGeneration
        || std::exchange(m_soundFailureSeen, m_fileGeneration) == m_fileGeneration)
        return;
    q->readMpvProperty(QStringLiteral("audio-params"), q, [this, generation = m_fileGeneration](const QVariant &sound) {
        // A line of the last file's, a track that did open in its place, or
        // sound alone, which ends as a file that can't be played.
        if (sound.isValid() || generation != m_fileGeneration
            || m_videoTrack.value_or(VideoTrack::None) == VideoTrack::None)
            return;
        qInfo("mpv: %s plays with no sound: its decoder gives none that mpv can use",
              qPrintable(QFileInfo(m_currentFile).fileName()));
        emit q->soundUndecodable(m_currentFile);
    });
}

void MpvPlayer::Private::countFramesIfNeeded(const QString &format)
{
    if (format == QLatin1String("dss")) {
        countDictationLength();
        return;
    }
    if (format == QLatin1String("mpc8")) {
        countMusepackLength();
        return;
    }
    const quint64 generation = m_fileGeneration;
    const bool mpegAudio = format.contains(QLatin1String("mp3")) || format.contains(QLatin1String("mp2"));
    const bool avi = format.contains(QLatin1String("avi"));
    // RealMedia with 14.4 sound alone, read with its times put right: its
    // header states an hour (written to a pipe) or nothing, and FFmpeg
    // guesses from the bitrate. Its frames say (ra144fix::soundSeconds()).
    const bool ra144 = format == QLatin1String("rm") && m_soundTimesFixed
                       && m_audioOnlyCodec == QLatin1String("ra_144");
    // Raw Motion JPEG, as the app opens a .mjpeg/.mjpg file: mpv's length
    // is how far it has read (1.4 s at the start). Unknown until its
    // pictures are counted, or their number estimated, a moment from now.
    const bool motionJpeg = format == QLatin1String("mjpeg");
    // Matroska / WebM (mpv's own reader: "mkv"; FFmpeg's where the app
    // chose it, Route::matroskaByLavf: "matroska,webm") and MP4 / MOV: an
    // interrupted download or copy keeps a header that states the whole
    // length. Only a look at the file's top level says whether it was cut
    // (milliseconds), and only then are its frames' places read.
    const bool matroska = format == QLatin1String("mkv") || format.startsWith(QLatin1String("matroska"));
    const bool mayBeCut = matroska || format.contains(QLatin1String("mp4"))
                          || format.contains(QLatin1String("mov"));
    if (mayBeCut && !mpegAudio && !avi && !ra144 && !motionJpeg) {
        countCutShortLength();
        if (matroska) {
            m_liveLooks = true;
            lookForLiveLength();
        }
        return;
    }
    // Raw MPEG-1 and MPEG-2 video (.m1v, .m2v: pictures with no container
    // and no times, FFmpeg's "mpegvideo"): as in raw Motion JPEG, mpv's
    // length is how far it has read, a second or so ahead of playback, and
    // a seek was cut to it, so Right moved 1.7 s, not 5, in a 30 s film
    // (mpv 0.41 with FFmpeg 8.0, and 0.37 with 6.1). The same in the other
    // raw video streams FFmpeg seeks in: MPEG-4 Part 2 (.m4v), H.261,
    // H.263, AV1 (.obu), where an estimate from the bitrate showed 57 to
    // 90% of a 30 s film. Their pictures are counted, as FFmpeg times them
    // (medialength::countRawVideo()): milliseconds for a film of
    // megabytes, a disk's reading time for one of gigabytes (a DVD's),
    // estimated from the bitrate meanwhile, an estimate that grows if
    // playback or a seek passes it (startLengthEstimate()).
    const bool rawVideo = format == QLatin1String("mpegvideo") || medialength::rawWithNoLength(format);
    // Raw Dolby TrueHD and MLP sound too: their access units are counted
    // (medialength::countTrueHd()), as FLIC's frames are; and raw aptX and
    // SBC, timed by their size and frames (countBluetoothSound()).
    // Sound and films with no index or length the same way (raw LOAS; MSF,
    // MUSX, MTV, LVF, PVA): mpv's
    // length is how far it has read, and Right went 1.4 s, not 5. Not
    // counted: estimated from the bitrate, which a seek isn't cut to.
    if (medialength::lengthIsHowFarRead(format)) {
        startLengthEstimate(-1);
        return;
    }
    // Songs whose header states a length that a cut file doesn't hold, or
    // that state none (soundlength::count()).
    const bool song = soundlength::counts(format);
    if (!mpegAudio && !avi && !ra144 && !motionJpeg && !rawVideo && !song)
        return;
    if (motionJpeg) {
        setDurationOverride(0);
        m_durationEstimated = true;
    }
    if (rawVideo) {
        startLengthEstimate(-1);
        m_rawVideoFormat = format;
    }
    QPointer<MpvPlayer> self(q);
    const QString path = m_currentFile;
    // (The checks that quit mid-count read this and sayIfStopped()'s line.)
    qInfo("mpv: counting the length of %s (%s)", qPrintable(QFileInfo(path).fileName()),
          rawVideo && (format == QLatin1String("truehd") || format == QLatin1String("mlp")) ? "access units"
          : rawVideo && isRawBluetoothSound(format)                                            ? "blocks or frames"
          : motionJpeg || rawVideo                                                             ? "pictures"
          : ra144                                                                              ? "packets"
          : mpegAudio || song                                                                  ? "frames"
                                                                                               : "chunks");
    QThreadPool::globalInstance()->start([self, path, generation, mpegAudio, ra144, motionJpeg, rawVideo, song, format,
                                          live = m_liveGeneration, quick = m_motionJpegQuickCountBytes,
                                          countBig = m_motionJpegCounted, songBytes = m_songLookBytes] {
        // A pipe or a device named like a film: nothing to count, and
        // opening a pipe that nobody writes would wait for ever (and quit
        // waits for this pool).
        if (!QFileInfo(path).isFile())
            return;
        if (rawVideo) {
            countRawVideoLength(self, path, format, generation, live);
            return;
        }
        if (motionJpeg) {
            // Estimated first where counting takes a while (a big file,
            // maybe on a slow disk), then counted. Until then an estimate
            // that playback, or mpv's reading, passes was short, and grows
            // (PropTimePos, applyDuration()); a seek past the file's end
            // ends it, as at the end of any file.
            const auto tell = [&](double pictures, bool exact) {
                QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, pictures, exact] {
                    if (!self || self->d->m_fileGeneration != generation)
                        return;
                    const double s = pictures / medialength::kMotionJpegRate;
                    qInfo("mpv: raw Motion JPEG, %s %.0f pictures: %.1f s", exact ? "counted" : "estimated",
                          pictures, s);
                    if (self->d->m_endLookKept)
                        return;   // another file is asked for: the bar is that file's (forgetLastFilesTime())
                    self->d->m_durationEstimated = !exact;
                    self->d->setDurationOverride(exact ? s : std::max(s, self->d->m_position));
                }, Qt::QueuedConnection);
            };
            if (QFileInfo(path).size() > quick) {
                if (const std::optional<double> pictures = medialength::estimateMotionJpeg(
                        path, [&] { return live->load() == generation; }))
                    tell(*pictures, false);
                if (!countBig)
                    return;
            }
            const std::optional<double> pictures
                = medialength::countMotionJpeg(path, [&] { return live->load() == generation; });
            if (pictures)
                tell(*pictures, true);
            else
                sayIfStopped(path, live->load(), generation);
            return;
        }
        // (Any read of a file only in the cloud waits for all of it.)
        if (song && cloudfiles::isCloudOnly(path))
            return;
        // The same for the others: on a slow drive each reads about the
        // whole file, and stops at its next frame, chunk or packet once
        // the player is closed or the next file starts.
        const auto goOn = [&] { return live->load() == generation; };
        std::optional<double> seconds;
        double claimed = -1;   // MPEG audio and AVI: the length its own header states, if cut short
        qint64 wholeBytes = -1;   // and the size it has once whole, if stated
        const QFileInfo counted(path);
        const qint64 bytes = counted.size();   // as counted: one that grows since is counted again
        const qint64 writtenMsAgo = msSinceWritten(counted);
        // A song that states no length may still be being recorded or
        // downloaded, and nothing in it says so. One written to a moment
        // ago (or whose size has changed since the look before this one)
        // keeps mpv's length, and is looked at again once it has been left
        // alone for a while. Raw AAC never states one: not read until then.
        const bool settled = writtenMsAgo >= kSongSettledMs || bytes == songBytes;
        bool unstated = song && format == QLatin1String("aac");
        bool misstated = false;
        if (ra144) {
            seconds = ra144fix::soundSecondsFile(path, goOn);
        } else if (const std::optional<soundlength::Count> count
                   = unstated && !settled ? std::nullopt : countHeadersWord(format, path, goOn)) {
            seconds = count->seconds;
            claimed = count->claimedSeconds;
            wholeBytes = count->wholeBytes;
            unstated = count->unstated;
            misstated = count->misstated;
        }
        if (unstated && !settled) {
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, format, bytes, writtenMsAgo] {
                if (self && self->d->m_fileGeneration == generation)
                    self->d->countSongOnceSettled(format, bytes, writtenMsAgo);
            }, Qt::QueuedConnection);
            return;
        }
        if (!seconds) {
            sayIfStopped(path, live->load(), generation);
            return;
        }
        // A song that states its length and holds it all: mpv has it right.
        if (song && !unstated && !misstated && claimed < 0)
            return;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, s = *seconds, claimed, wholeBytes,
                                                                 avi = !mpegAudio && !ra144 && !song, song, unstated,
                                                                 bytes, writtenMsAgo] {
            if (!self || self->d->m_fileGeneration != generation)
                return;
            // Its header states more frames than it holds: a download or
            // copy that stopped part-way, whose sound (or AVI film) ends
            // early. (mpv takes the header's length, and says nothing at
            // the end.) Told if it ends there (fileIncomplete()), as for a
            // cut-short Matroska or MP4 file. Or one still being written
            // (a download, a copy), which mpv plays on as it grows: its end
            // is told against the length stated, not this count.
            if (claimed > 0 && claimed - s > kCutShortSeconds) {
                qInfo("mpv: the file's header states %.1f s; it holds %.1f s: it is cut short", claimed, s);
                self->d->m_soundCutStated = claimed;
                self->d->m_soundWholeBytes = wholeBytes;
                self->d->m_soundCutIsAvi = avi;
                self->d->m_soundRecounted = song && wholeBytes < 0;
                if (self->d->m_soundRecounted)
                    self->d->m_soundWholeBytes = bytes + 1;
            }
            // Another file is asked for (forgetLastFilesTime()): the bar is
            // that file's, and this length no one's.
            if (self->d->m_endLookKept)
                return;
            // Only where the header's length is off (or only estimated): a
            // file with a Xing header or an index already says it.
            // (A song's count is made only where it is.)
            self->d->m_songCounted = unstated;
            if (self->d->m_durationEstimated || song
                || std::abs(s - self->d->m_duration) > std::max(0.5, self->d->m_duration * 0.01)) {
                qInfo("mpv: the file says it lasts %.1f s; its frames last %.1f s", self->d->m_duration, s);
                self->d->m_bitrateTimer->stop();
                // An estimated length stays one: a file still being written grows.
                self->d->setDurationOverride(std::max(s, self->d->m_position));
            }
            // Looked at again as it grows, where its header states how big
            // it is once whole.
            if (self->d->m_soundCutStated >= 0 && self->d->m_soundWholeBytes > 0) {
                self->d->m_cutLookBytes = bytes;
                self->d->m_readOnBytes = bytes;
                self->d->m_grownTo = bytes;
                self->d->m_cutGrowthTimer->start();
                self->d->holdAtDownloadEdgeIfWritten(writtenMsAgo);
            }
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::countSongOnceSettled(const QString &format, qint64 bytes, qint64 writtenMsAgo)
{
    m_songLookBytes = bytes;
    const qint64 wait = writtenMsAgo < 0 ? kSongSettledMs : std::max<qint64>(kSongSettledMs - writtenMsAgo, 0) + 100;
    QTimer::singleShot(int(wait), q, [this, format, generation = m_fileGeneration] {
        if (m_fileGeneration == generation && m_fileWasLoaded && !m_endLookKept)
            countFramesIfNeeded(format);
    });
}

void MpvPlayer::Private::countDictationLength()
{
    // FFmpeg tells a dictation's length only from its bitrate, if at all:
    // up to 8.0 a guess from its size, right in SP but short in LP (27601 s
    // for 28761 in an 8-hour recording); its newer reader (the Windows
    // build's) none, 0.9 s at first, and then as far as mpv has read. mpv
    // holds an hour and a half of it at a time (LocalStreams.h,
    // kDictationHoldBytes), so a longer recording looked that long, and
    // only a seek or playback carried the length on. Its blocks say how
    // many frames it holds (dssend::countFrames()), and every reader takes
    // that many, at the rate it says (mpv's track: SP's differs). FFmpeg up
    // to 8.0 plays more of an LP recording that was paused: the length
    // grows as playback passes it (applyTimePos()).
    QPointer<MpvPlayer> self(q);
    const QString path = m_currentFile;
    const quint64 generation = m_fileGeneration;
    if (path.contains(QLatin1String("://")))
        return;
    QThreadPool::globalInstance()->start([self, path, generation, live = m_liveGeneration] {
        if (!QFileInfo(path).isFile())
            return;
        const std::optional<dssend::FrameCount> count
            = dssend::countFrames(path, [&] { return live->load() == generation; });
        if (!count) {
            sayIfStopped(path, live->load(), generation);
            return;
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, count = *count] {
            if (!self || self->d->m_fileGeneration != generation || self->d->m_endLookKept)
                return;
            const bool sp = count.codec == dssend::kCodecSp;
            double rate = self->getMpvProperty(QStringLiteral("current-tracks/audio/demux-samplerate")).toDouble();
            if (!(rate > 0))
                rate = sp ? 11025 : 8000;
            const double s = double(count.frames) * (sp ? dssend::kSpFrameSamples : dssend::kLpFrameSamples) / rate;
            if (std::abs(s - self->d->m_duration) <= std::max(0.5, self->d->m_duration * 0.01))
                return;   // mpv's length is right already
            qInfo("mpv: the dictation says it lasts %.1f s; its %lld frames last %.1f s", self->d->m_duration,
                  count.frames, s);
            self->d->m_dictationCounted = true;
            self->d->setDurationOverride(std::max(s, self->d->m_position));
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::countMusepackLength()
{
    // FFmpeg states Musepack SV8's length in whole packets of 1.67 s, up to
    // one short; its header states its samples (medialength::
    // musepackSv8Length()), and the sound plays to them, so the bar and a
    // skip near the end go that far. Within a few milliseconds of what FFmpeg
    // decodes: the last frame's padding (up to 0.036 s) is no sound.
    QPointer<MpvPlayer> self(q);
    const QString path = m_currentFile;
    const quint64 generation = m_fileGeneration;
    if (path.contains(QLatin1String("://")))
        return;
    QThreadPool::globalInstance()->start([self, path, generation] {
        if (!QFileInfo(path).isFile() || cloudfiles::isCloudOnly(path))
            return;
        const std::optional<double> seconds = medialength::musepackSv8Length(path);
        if (!seconds)
            return;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, s = *seconds] {
            if (!self || self->d->m_fileGeneration != generation || self->d->m_endLookKept)
                return;
            if (std::abs(s - self->d->m_duration) < 0.01)
                return;   // mpv's length is right already
            qInfo("mpv: the file says it lasts %.2f s; its header's samples last %.2f s", self->d->m_duration, s);
            self->d->setDurationOverride(std::max(s, self->d->m_position));
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::countCutShortLength()
{
    QPointer<MpvPlayer> self(q);
    const QString path = m_currentFile;
    const quint64 generation = m_fileGeneration;
    QThreadPool::globalInstance()->start([self, path, generation, live = m_liveGeneration] {
        // A pipe or a device named like a film; or a file only in the
        // cloud, whose reading would wait for all of it (MainWindow
        // downloads such a file before it plays).
        const QFileInfo info(path);
        if (!info.isFile() || cloudfiles::isCloudOnly(path))
            return;
        // Its size as looked at: one that grows since (a download still
        // being written) is looked at again (lookForCutGrowth()).
        const qint64 bytes = info.size();
        const qint64 writtenMsAgo = msSinceWritten(info);
        qint64 hint = -1;
        const std::optional<double> seconds
            = medialength::scanCutShort(path, [&] { return live->load() == generation; }, &hint);
        if (!seconds) {
            sayIfStopped(path, live->load(), generation);
            return;
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, s = *seconds, bytes, hint, writtenMsAgo] {
            if (!self || self->d->m_fileGeneration != generation)
                return;
            // Its length as the bar showed it: the one kept, if another file
            // is asked for already (forgetLastFilesTime()).
            const double length = self->d->lengthOfThisFile();
            // A Matroska file written live has no length but its frames'
            // (as here): a whole one isn't changed.
            if (length > 0 && std::abs(s - length) <= std::max(0.5, length * 0.01))
                return;
            qInfo("mpv: the file says it lasts %.1f s; it was cut short, and what is there lasts %.1f s", length, s);
            // Its end still comes early, against what it says: the note
            // that it is cut short shows as before (fileIncomplete()).
            self->d->m_cutShortStated = std::max(0.0, length);
            // Another file is asked for: the bar is that file's, and this
            // length no one's. Its end is still told against what it said.
            if (self->d->m_endLookKept)
                return;
            // The bar spans what can be played, so a click on it lands in
            // the film, not past its end (which ended it, or played the
            // next file). Playback that passes it grows it (applyTimePos()),
            // and so does the file growing (lookForCutGrowth()).
            self->d->setDurationOverride(std::max(s, self->d->m_position));
            self->d->m_cutLookBytes = bytes;
            self->d->m_readOnBytes = bytes;
            self->d->m_grownTo = bytes;
            self->d->m_cutLookHint = hint;
            self->d->m_cutGrowthTimer->start();
            self->d->holdAtDownloadEdgeIfWritten(writtenMsAgo);
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::lookForCutGrowth()
{
    if (m_soundCutStated >= 0) {
        lookForSoundGrowth();
        return;
    }
    // Only while the file playing is one found cut, and one look at a time:
    // on a share whose server went silent the look waits with it, and no
    // more pile up behind it.
    if (m_cutShortStated < 0 || m_cutLookRunningFor == m_fileGeneration)
        return;
    m_cutLookRunningFor = m_fileGeneration;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    // Counted until it ends: the app's end doesn't wait for it (DiskLooks.h).
    disklooks::start(disklooks::kCutGrowthName, [self, box, path = m_currentFile, generation = m_fileGeneration,
                                                 before = m_cutLookBytes, hint = m_cutLookHint,
                                                 live = m_liveGeneration]() mutable {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const QFileInfo info(path);
        const qint64 bytes = info.isFile() ? info.size() : -1;
        // Grown: looked at again, as when it opened. Nothing found now is a
        // file no longer cut only if its top level says it is whole: a read
        // that failed (a share that dropped for a moment), or a look that
        // gave up, finds nothing too, and the next look tries again.
        bool grown = bytes > before;
        std::optional<double> seconds;
        if (grown) {
            // From where the last look's clusters were (Matroska): only
            // what was added since is read, not megabytes of the end again.
            seconds = medialength::scanCutShort(path, [&] { return live->load() == generation; }, &hint);
            if (!seconds && medialength::statesMoreThanIsThere(path) != std::optional<bool>(false))
                grown = false;   // not known: as if it hadn't grown, looked at again a second later
        }
        const bool stopped = live->load() != generation;
        QMetaObject::invokeMethod(box, [self, generation, bytes, before, grown, seconds, stopped, hint] {
            if (!self)
                return;
            if (self->d->m_cutLookRunningFor == generation)
                self->d->m_cutLookRunningFor = 0;
            if (self->d->m_fileGeneration != generation || stopped || self->d->m_cutShortStated < 0)
                return;
            if (grown) {
                self->d->m_cutLookHint = hint;
                self->d->applyCutGrowth(bytes, seconds);
            }
            // Still being written: read only a little ahead from here on.
            if (bytes > before && self->d->m_cutShortStated >= 0)
                self->d->limitReadAhead(true);
            self->d->afterGrowthLook(bytes);
            if (self->d->m_cutShortStated >= 0)
                self->d->m_cutGrowthTimer->start();
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::applyCutGrowth(qint64 bytes, std::optional<double> seconds)
{
    m_cutLookBytes = bytes;
    if (!seconds) {
        // Whole now (a download or copy that was still being written as it
        // opened): its own length, asked for again, as at its load; and its
        // end is told as any file's.
        qInfo("mpv: the file has grown and is whole now: its length is the %.1f s it says", m_cutShortStated);
        m_cutShortStated = -1;
        m_durationOverride = -1;
        m_cutGrowthTimer->stop();
        noteEndMetBeforeWhole();
        limitReadAhead(false);
        m_cameWhole = true;
        readToTheEnd();
        mpv_get_property_async(m_mpv, kLengthReplyTag | m_fileGeneration, "duration", MPV_FORMAT_DOUBLE);
        return;
    }
    if (*seconds > m_duration) {
        qInfo("mpv: the file has grown: what is there lasts %.1f s", *seconds);
        setDurationOverride(*seconds);
    }
}

void MpvPlayer::Private::lookForKeyframeGap()
{
    // HEVC in MPEG-TS: FFmpeg's TS reader keeps no list of keyframes, and
    // lands a seek on whatever picture is at the place its search finds.
    // FFmpeg 6.1's HEVC decoder (Ubuntu 24.04's) makes up the pictures that
    // one refers to as flat grey, and shows every picture up to the next
    // random-access one broken: an exact seek in the middle of a 5 s gap
    // showed grey blocks where the film was, paused there until it was
    // played on to that picture. FFmpeg 8 (the Windows and Mac builds') shows
    // none of them, and the seek lands late, at that picture, so it was
    // made again from further back (kLateSeek), up to three times; after
    // the last random-access picture there is none to land on, and it
    // showed nothing at all (kKeyframeLookWaitMs). Started further back
    // than the longest gap, the decoder passes a random-access picture
    // before the target, and from there it shows the film as it is, at
    // once, with either FFmpeg (tst_player
    // exactSeekInHevcTransportStreamShowsTheFilm). Keyframe seeks, which
    // take no offset, may still show grey pictures with FFmpeg 6.1 (while
    // the seek bar is dragged); the exact seek after them shows the film.
    //
    // An exact seek asked before it has answered waits for it (seekTo()),
    // as one asked as a file named as MPEG-TS opens does for what it holds
    // (FILE_LOADED, applyFileFormat()).
    if (m_currentFile.contains(QLatin1String("://")))
        return;
    m_keyframeLookFor = m_fileGeneration;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    disklooks::start(disklooks::kKeyframesName, [self, box, path = m_currentFile, generation = m_fileGeneration,
                                                 live = m_liveGeneration] {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
        waitWhileKeyframeLookHeld();
#endif
        const std::optional<double> gap
            = tsjoin::keyframeGapOfFile(path, [&] { return live->load() == generation; });
        QMetaObject::invokeMethod(box, [self, generation, gap] {
            if (!self || self->d->m_fileGeneration != generation)
                return;
            self->d->m_keyframeLookFor = 0;
            // None found (fewer than two in the first 64 MB, or a look that
            // was stopped): the offset stays as it is.
            if (gap) {
                const double offset = std::min(kMaxDemuxerOffset, *gap + kKeyframeGapMargin);
                // One that waited for the look too long (endKeyframeWait()):
                // the look's offset takes its place, also when it is less.
                const bool provisional = std::exchange(self->d->m_offsetProvisional, false);
                // An early landing's retries (seekAgainIfEarly()) put the offset back with the next seek.
                if (self->d->m_offsetBeforeEarly >= 0)
                    self->d->m_offsetBeforeEarly
                        = provisional ? offset : std::max(self->d->m_offsetBeforeEarly, offset);
                // (During those retries, the one they raised it to stays for them.)
                const bool replace = provisional ? self->d->m_offsetBeforeEarly < 0 : offset > self->d->m_demuxerOffset;
                if (replace && offset != self->d->m_demuxerOffset) {
                    self->d->m_demuxerOffset = offset;
                    self->d->tellDemuxerOffset();
                    qInfo("mpv: HEVC in MPEG-TS with keyframes up to %.1f s apart: exact seeks start %.1f s earlier",
                          *gap, offset);
                }
            }
            self->d->endKeyframeWait(true);
        });
    });
}

void MpvPlayer::Private::endKeyframeWait(bool answered)
{
    m_keyframeWait->stop();
    if (!answered) {
        // The look is slow (a network drive): this seek, and every exact
        // one after it in this file, goes without it. In HEVC in MPEG-TS,
        // from kUnknownGapOffset back until the look answers.
        m_keyframeWaitOver = true;
        if (m_hevcTsFound)
            useUnknownGapOffset();
    }
    if (!std::exchange(m_seekWaitsForKeyframes, false) || !m_seekPending)
        return;
    qCDebug(lcSeek, "[%05lld] %s: the waiting seek goes", seekLogClock(),
            answered ? "the look at the file's keyframes has answered" : "no answer from the look at the keyframes");
    m_seekPending = false;
    m_seeking = false;
    m_askingReadOn = m_readOnIsNext;   // the waiting seek, a read on or not
    m_waitedSeekGoes = true;
    seekTo(m_pendingTarget, m_pendingExact);
    m_waitedSeekGoes = false;
    if (!m_seeking)
        emit q->positionChanged(q->position());   // not made (the file can't be seeked in)
}

void MpvPlayer::Private::useOggPageOffset()
{
    // Once both are known, the file's format (applyFileFormat()) and its
    // tracks (the track list), whichever comes last. FLAC in Ogg:
    // kOggFlacOffset. Speex in Ogg: kOggSpeexOffset, but not beside a
    // moving picture: FFmpeg then finds the place by the picture's own
    // times, and the sound lands right (Theora with Speex, 60 s).
    if (m_fileFormat != QLatin1String("ogg"))
        return;
    double offset = 0;
    if (m_soundCodec == QLatin1String("flac"))
        offset = kOggFlacOffset;
    else if (m_soundCodec == QLatin1String("speex") && m_videoTrack.value_or(VideoTrack::None) != VideoTrack::Moving)
        offset = kOggSpeexOffset;
    if (offset == 0 || m_demuxerOffset >= offset)
        return;
    m_demuxerOffset = offset;
    tellDemuxerOffset();
    qCDebug(lcSeek, "[%05lld] %s in Ogg: exact seeks start %.0f s earlier", seekLogClock(),
            qPrintable(m_soundCodec), m_demuxerOffset);
}

void MpvPlayer::Private::useUnknownGapOffset()
{
    if (m_keyframeLookFor != m_fileGeneration || m_demuxerOffset >= kUnknownGapOffset)
        return;
    m_demuxerOffset = kUnknownGapOffset;
    m_offsetProvisional = true;
    tellDemuxerOffset();
    qInfo("mpv: HEVC in MPEG-TS, its keyframes not found yet: exact seeks start %.0f s earlier", m_demuxerOffset);
}

void MpvPlayer::Private::lookForTsGrowth()
{
    // One look at a time, as lookForCutGrowth(): its size, and its length
    // (a few hundred KB of its end read) only once it has grown.
    if (!m_tsRecording || m_tsLookRunningFor == m_fileGeneration)
        return;
    m_tsLookRunningFor = m_fileGeneration;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    disklooks::start(disklooks::kCutGrowthName, [self, box, path = m_currentFile, generation = m_fileGeneration,
                                                 before = m_tsLookBytes, start = m_tsStart,
                                                 live = m_liveGeneration]() mutable {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const QFileInfo info(path);
        const qint64 bytes = info.isFile() ? info.size() : -1;
        std::optional<double> length;
        if (bytes > before)
            length = tsjoin::lengthOfFile(path, &start, [&] { return live->load() == generation; });
        QMetaObject::invokeMethod(box, [self, generation, bytes, before, length, start] {
            if (!self)
                return;
            if (self->d->m_tsLookRunningFor == generation)
                self->d->m_tsLookRunningFor = 0;
            if (self->d->m_fileGeneration != generation || !self->d->m_tsRecording)
                return;
            self->d->m_tsStart = start;
            if (bytes > before && before >= 0)
                self->d->m_tsGrewClock.restart();
            if (length) {
                self->d->m_tsLookBytes = bytes;
                // Longer than mpv's: the file's, from now on (applyDuration()
                // takes no shorter one of mpv's).
                if (*length > self->d->m_duration + 0.001) {
                    if (before >= 0)
                        qInfo("mpv: the recording has grown: it lasts %.1f s", *length);
                    else
                        qInfo("mpv: the recording lasts %.1f s by its first and last times", *length);
                    self->d->m_lengthReadNow = std::max(self->d->m_lengthReadNow, *length);
                    self->d->applyDuration(*length);
                }
            }
            // Looked at for as long as it may still be written: once it has
            // not grown for that long (growingmkv::kWrittenWithinMs), it is
            // whole.
            if (self->d->m_tsGrewClock.elapsed() < growingmkv::kWrittenWithinMs)
                self->d->m_tsLookTimer->start();
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::lookForLiveLength()
{
    // The next look starts only once this one has answered (its timer).
    if (m_currentFile.contains(QLatin1String("://")))
        return;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    disklooks::start(disklooks::kCutGrowthName, [self, box, path = m_currentFile, generation = m_fileGeneration,
                                                 before = m_liveLookBytes, counted = m_liveCountedBytes,
                                                 grew = m_liveGrew,
                                                 quietMs = m_liveLookBytes < 0 ? 0 : m_liveQuietClock.elapsed(),
                                                 live = m_liveGeneration] {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const QFileInfo info(path);
        // (Reading a file only in the cloud would wait for all of it.)
        if (before < 0 && (!info.isFile() || cloudfiles::isCloudOnly(path) || !medialength::isWrittenLive(path)))
            return;
        // One that can't be seen just now (a network drive away for a
        // moment) is looked at again.
        const qint64 bytes = info.isFile() ? info.size() : before;
        // By when its drive says it was written, or by the looks at it: a
        // drive's clock may differ from this computer's (a network drive),
        // and Windows may give a file's date late while it is written to,
        // so one seen to grow is judged by the looks alone.
        const bool same = before < 0 || bytes == before;
        const bool settled = info.isFile() && same
                             && (grew ? quietMs >= growingmkv::kWrittenWithinMs
                                      : std::max(quietMs, msSinceWritten(info)) >= kLiveSettledMs);
        std::optional<double> length;
        if (settled && bytes != counted)
            length = medialength::scanLiveLength(path, [&] { return live->load() == generation; });
        QMetaObject::invokeMethod(box, [self, generation, bytes, before, quietMs, settled, length] {
            if (!self || self->d->m_fileGeneration != generation || !self->d->m_liveLooks || self->d->m_endLookKept)
                return;
            Private *d = self->d.get();
            if (before < 0 || bytes != before)
                d->m_liveQuietClock.start();
            d->m_liveLookBytes = bytes;
            if (settled)
                d->m_liveCountedBytes = bytes;
            if (before >= 0 && bytes != before)
                d->m_liveGrew = true;
            if (before >= 0 && bytes != before && std::exchange(d->m_liveLength, false)) {
                qInfo("mpv: the recording is still being written: its length is how far mpv has read");
                d->m_durationOverride = -1;
                mpv_get_property_async(d->m_mpv, kLengthReplyTag | generation, "duration", MPV_FORMAT_DOUBLE);
            }
            // (mpv may have read all of a short one by now. FFmpeg's reader
            // says a guess from the sound's bit rate.)
            if (length && (*length > d->m_duration || d->m_fileFormat != QLatin1String("mkv"))) {
                qInfo("mpv: the file states no length; its last frame is at %.1f s", *length);
                d->m_liveLength = true;
                d->setDurationOverride(*length);
            }
            // Looked at for as long as it may still be written, as above.
            if (bytes != before || quietMs < growingmkv::kWrittenWithinMs)
                d->m_liveLookTimer->start();
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::lookForSoundGrowth()
{
    // One look at a time, as above. Its size only, until it reaches the
    // size the header states: then it is counted again (about the whole
    // file read, so not at every second of a download).
    if (m_soundCutStated < 0 || m_soundWholeBytes <= 0 || m_cutLookRunningFor == m_fileGeneration)
        return;
    m_cutLookRunningFor = m_fileGeneration;
    QPointer<MpvPlayer> self(q);
    QObject *box = fileLookPostbox();
    disklooks::start(disklooks::kCutGrowthName, [self, box, path = m_currentFile, generation = m_fileGeneration,
                                                 before = m_cutLookBytes, whole = m_soundWholeBytes,
                                                 format = m_fileFormat, live = m_liveGeneration] {
#ifdef VP_TEST_HOOKS
        if (const int ms = g_fileLookDelayMs.load())
            QThread::msleep(ms);
#endif
        const QFileInfo info(path);
        const qint64 bytes = info.isFile() ? info.size() : -1;
        const auto goOn = [&] { return live->load() == generation; };
        // Counted: its length, what its header states if still short of it
        // (-1: whole now), and the size it has once whole. Not counted
        // (seconds < 0): looked at again a second later.
        double seconds = -1, claimed = -1;
        qint64 wholeBytes = whole;
        if (bytes > before && bytes >= whole) {
            if (const std::optional<soundlength::Count> count = countHeadersWord(format, path, goOn)) {
                seconds = count->seconds;
                claimed = count->claimedSeconds;
                wholeBytes = count->wholeBytes;
            }
        }
        const bool stopped = live->load() != generation;
        QMetaObject::invokeMethod(box, [self, generation, bytes, before, seconds, claimed, wholeBytes, stopped] {
            if (!self)
                return;
            if (self->d->m_cutLookRunningFor == generation)
                self->d->m_cutLookRunningFor = 0;
            if (self->d->m_fileGeneration != generation || stopped || self->d->m_soundCutStated < 0
                || self->d->m_endLookKept)
                return;
            if (seconds >= 0)
                self->d->applySoundGrowth(bytes, seconds, claimed, wholeBytes);
            // As above.
            if (bytes > before && self->d->m_soundCutStated >= 0)
                self->d->limitReadAhead(true);
            self->d->afterGrowthLook(bytes);
            if (self->d->m_soundCutStated >= 0)
                self->d->m_cutGrowthTimer->start();
        }, Qt::QueuedConnection);
    });
}

void MpvPlayer::Private::applySoundGrowth(qint64 bytes, double seconds, double claimed, qint64 wholeBytes)
{
    m_cutLookBytes = bytes;
    // What it states. An OpenDML AVI whose copy stands right at the end of
    // one of its parts, the next part's header not written yet, states no
    // cut (no part runs past the file's end), but holds no more than that
    // part: what it stated before stands. (An MP3 that holds all the bytes
    // it states is whole: frames that don't count are damage inside.)
    const double stated = m_soundCutIsAvi ? std::max(m_soundCutStated, claimed) : claimed;
    if (stated - seconds <= kCutShortSeconds) {
        // Whole now (a download or copy that was still being written as it
        // opened): the length its frames last, and its end is told as any
        // file's.
        qInfo("mpv: the file has grown and is whole now: its frames last %.1f s", seconds);
        m_soundCutStated = -1;
        m_cutGrowthTimer->stop();
        noteEndMetBeforeWhole();
        limitReadAhead(false);
        m_cameWhole = true;
        readToTheEnd();
        // (A song looked at just before its last bytes came: not looked at
        // again, and as long as it states.)
        setDurationOverride(std::max({seconds, m_soundRecounted ? stated : 0, m_position}));
        return;
    }
    // Still short of what it states (an OpenDML AVI's next part says how
    // much more is to come). With no size stated now (at the end of a
    // part), counted again as soon as it grows.
    m_soundCutStated = stated;
    m_soundWholeBytes = wholeBytes > 0 ? wholeBytes : bytes + 1;
    if (seconds > m_duration) {
        qInfo("mpv: the file has grown: its frames last %.1f s", seconds);
        setDurationOverride(seconds);
    }
}

void MpvPlayer::Private::limitReadAhead(bool limit)
{
    if (limit == m_readAheadLimited)
        return;
    m_readAheadLimited = limit;
    // For this file only: mpv sets it back as the file ends. Where mpv's
    // cache is off (a file on a local disk), it reads a second ahead
    // (demuxer-readahead-secs) and this changes nothing.
    q->setMpvProperty(QStringLiteral("file-local-options/cache-secs"),
                      limit ? kGrowingReadAheadSeconds : m_cacheSeconds);
}

void MpvPlayer::Private::noteEndMetBeforeWhole()
{
    // Whole now: whether mpv's reader had met an end by this moment, while
    // it still read only a little ahead. Asked before its read-ahead is let
    // go (limitReadAhead(), readToTheEnd()): from there it reads on to the
    // file's own end, in a moment where the file is on a local disk. The
    // look then asks whether mpv holds an old end (readOnIfMpvHeldAnOldEnd()),
    // and an answer that came after that moment said yes for the file's own
    // end: mpv read on again for nothing, a seek where the film plays, its
    // picture and sound held a moment (on a busy computer: tst_player
    // downloadInBurstsPlaysWholeAndReadsOnOnce, on GitHub's Linux check).
    m_endMetBeforeWhole = q->getMpvProperty(QStringLiteral("demuxer-cache-state"))
                              .toMap()
                              .value(QStringLiteral("eof"))
                              .toBool();
}

void MpvPlayer::Private::holdAtDownloadEdge(bool hold)
{
    if (hold == m_edgeHeld)
        return;
    m_edgeHeld = hold;
    applyKeepOpen(false);
}

void MpvPlayer::Private::holdAtDownloadEdgeIfWritten(qint64 writtenMsAgo)
{
    // Not ended where what has come ends while it may still be written:
    // written to lately (within as long as a download may pause), or seen
    // to grow since (afterGrowthLook()). One cut short long before it
    // opened ends there at once, as mpv ends it, with nothing to wait for.
    if (writtenMsAgo < downloadStallMs())
        holdAtDownloadEdge(true);
}

void MpvPlayer::Private::afterGrowthLook(qint64 bytes)
{
#ifdef VP_TEST_HOOKS
    if (const int pause = g_pauseAfterGrowthLookMs.load())
        QThread::msleep(pause);
#endif
    // Looks that saw it grow, with none between that found it no bigger
    // for long: a download written every 2 s grows at every other look,
    // and still comes (growingmkv::kStillComingMs, as long as the reader
    // of a Matroska one waits for more, GrowingMatroska.h).
    if (bytes > m_grownTo)
        ++m_grewLooks;
    else if (!m_grewClock.isValid() || m_grewClock.elapsed() >= growingmkv::kStillComingMs)
        m_grewLooks = 0;
    if (m_grewLooks == 0)
        waitForCache(false);   // not grown for a while
    if (bytes > m_grownTo) {
        m_grownTo = bytes;
        m_grewClock.start();
        // Written to again: held at the end of what has come from now on,
        // and, waiting there already, it says so now (onDownloadEdge()).
        if (!m_atEnd)
            holdAtDownloadEdge(true);
        if (m_waitingAtEdge)
            sayWaitingForDownload(true, m_cutShortStated < 0 && m_soundCutStated < 0);   // whole: readToTheEnd()
    }
    // Waiting at the end of what had come (onDownloadEdge()), for a file
    // that has stopped growing, or never was seen to (one cut short for
    // good), or is whole now: on with what has come since mpv last read
    // on, if anything, and else it ends here.
    if (m_waitingAtEdge && (!downloadStillComing() || (m_cutShortStated < 0 && m_soundCutStated < 0))
        && (bytes <= m_readOnBytes || m_endLookKept || !m_seekSupport.canSeek)) {
        if (m_cutShortStated < 0 && m_soundCutStated < 0)
            qInfo("mpv: the file is whole, and all of it was read: it ends here");
        else if (m_grewClock.isValid())
            qInfo("mpv: the file has not grown for %.0f s: it ends where it is cut short",
                  m_grewClock.elapsed() / 1000.0);
        else
            qInfo("mpv: the file has not grown since it opened: it ends where it is cut short");
        leaveDownloadEdge();
        return;
    }
    // Standing still in its stream (onPausedForCache()) since before it was
    // found cut short: said now.
    if (m_waitsInStream && m_pausedForCache && !m_saidWaiting)
        onPausedForCache(true);
    readOnIfMpvHeldAnOldEnd(bytes);
}

bool MpvPlayer::Private::enoughCameAtEdge(qint64 bytes) const
{
    // Matroska and MP4: the length of what is there, as its looks count it
    // (applyCutGrowth()).
    // So too a song whose header doesn't say its size (m_soundRecounted).
    if (m_cutShortStated >= 0 || (m_soundCutStated >= 0 && m_soundRecounted))
        return m_duration - m_position >= kDownloadResumeSeconds;
    // MP3 and AVI: by the bytes a second its header states for all of it.
    // (Not those of what played: an MP4's index, at its start, is as big as
    // minutes of its sound.)
    if (m_soundCutStated > 0 && m_soundWholeBytes > 0)
        return bytes - m_edgeBytes >= m_soundWholeBytes / m_soundCutStated * kDownloadResumeSeconds;
    return true;
}

bool MpvPlayer::Private::downloadStillComing() const
{
    return m_grewClock.isValid() && m_grewClock.elapsed() < downloadStallMs();
}

void MpvPlayer::Private::onDownloadEdge()
{
    if (m_waitingAtEdge)
        return;
    // Whole now (its looks have ended): this is its end. So it is in a file
    // read straight through (readStraightUrl()): its stream has waited for
    // more already (growingmkv::linearStreamUrl()), and mpv can't read on.
    if ((m_cutShortStated < 0 && m_soundCutStated < 0) || m_readStraight > 0) {
        leaveDownloadEdge();
        return;
    }
    // Until the next look at the file at least, which comes within a
    // second: one cut short for good, never seen to grow, ends then
    // (afterGrowthLook()). Said once the file has been seen to grow: one
    // never seen to ends at that look with no word of waiting.
    m_waitingAtEdge = true;
    m_edgeBytes = std::max(m_grownTo, m_readOnBytes);
    qInfo("mpv: playback has reached the end of what has come of a file still being written (%.1f s): it waits "
          "there for more",
          m_position);
    if (m_grewClock.isValid())
        sayWaitingForDownload(true);
}

void MpvPlayer::Private::sayWaitingForDownload(bool waiting, bool atEnd)
{
    if (waiting)
        m_waitingSaidAt = q->position();
    // Told whenever it changes, its form too (waiting for more, or making
    // sure it ended: readToTheEnd()): else the window kept saying the first.
    const bool waitingChanged = std::exchange(m_saidWaiting, waiting) != waiting;
    const bool formChanged = std::exchange(m_waitingForEnd, waiting && atEnd) != (waiting && atEnd);
    if (waitingChanged || (waiting && formChanged))
        emit q->waitingForDownloadChanged(waiting, m_waitingForEnd);
}

void MpvPlayer::Private::readToTheEnd()
{
    // A download whole now: mpv's reader, which has seen the file grow,
    // waits 2 s at its end before it takes it as the end. Read that far
    // ahead now, it does so while playback goes on, not stopped short of
    // that end, still (as mpv found it, playing what it had read).
    q->setMpvProperty(QStringLiteral("file-local-options/demuxer-readahead-secs"), kCacheWaitReadAheadSeconds);
    // Saying it waits for more already (at the end of what had come,
    // onDownloadEdge(), or for mpv's cache, onPausedForCache()): no more
    // is to come, and what it waits for now is mpv reading on to the end
    // and taking that end as the end: said so. Before, waiting at the edge
    // as it came whole, it read on from there and stood still again less
    // than kPlaysOnFromEdgeSeconds on, until mpv's reader had waited its
    // 2 s at the end (an AVI's 4 s), still saying "Waiting for more of ...
    // to download": where the rest was as short a part of playback as the
    // pictures mpv's decoder holds back, one for each of its threads (the
    // computer's processors and one more, at most 16: 1.6 s of a film at
    // 10 pictures a second on the owner's PC; tst_player
    // aDownloadThatComesWholeAsItWaitsAtItsEdgeSaysItHasAllCome).
    if (m_saidWaiting)
        sayWaitingForDownload(true, true);
    // Standing still already, short of that end (mpv's cache met it before
    // this look found the file whole): said now (onPausedForCache()).
    if (m_pausedForCache)
        onPausedForCache(true);
}

void MpvPlayer::Private::onPausedForCache(bool paused)
{
    // mpv pauses playback that has used up what its reader read ahead
    // (paused-for-cache), until a second more is in (cache-pause-wait); its
    // reader waits at the end of a file that grows, and never reports that
    // end. A download that comes on steadily, slower than it plays, stood
    // still for 2 s every 3 s, saying nothing (1.7 s for each second of a
    // download at 0.6 times the speed). One still being written (found cut
    // short, and seen to grow at each of the last looks) waits until a
    // few seconds are in, as at the edge (waitForCache()), and says it
    // waits: fewer, longer stops, each one said. The word goes as playback
    // moves on (applyTimePos()), or now if it stands still (paused).
    //
    // A download that is whole now stands still too, short of its end, if
    // playback comes near that end within seconds of the file being whole:
    // mpv's reader, which saw it grow, waits 2 s at that end each time it
    // meets it, before it takes it as the end (an AVI's reader meets it
    // twice: 4 s), and mpv's decoders give their last moment only then.
    // Reading ahead (readToTheEnd()) can't make up for that wait, and no
    // option of mpv's ends it, so it is said: mpv makes sure the download
    // has ended (isWaitingForDownloadEnd()). The word goes as mpv plays on.
    m_pausedForCache = paused;
    if (!paused) {
        waitForCache(false);
        if (m_saidWaiting && !m_waitingAtEdge && (m_paused || m_waitingForEnd))
            sayWaitingForDownload(false);
        return;
    }
    const bool whole = m_cutShortStated < 0 && m_soundCutStated < 0;
    if (whole && m_cameWhole && !m_saidWaiting && !m_waitingAtEdge && m_duration > 0
        && m_duration - m_position <= kCacheWaitReadAheadSeconds) {
        qInfo("mpv: playback has caught up with what mpv read of a download that is whole now (%.1f s of %.1f s): "
              "it waits for mpv's reader to take the end as the end",
              m_position, m_duration);
        sayWaitingForDownload(true, true);
        return;
    }
    // A song read straight through is waited for as long as a download may
    // pause, in its stream (growingmkv::linearStreamUrl()), never at the edge
    // (onDownloadEdge()): said here, though its copy pauses, and also if no
    // look has seen it grow (opened during the pause).
    if (m_cacheWaitReadAhead >= 0 || whole || (m_grewLooks < kStillComingLooks && !m_waitsInStream))
        return;
    qInfo("mpv: playback has caught up with what mpv read of a file still being written (%.1f s): it waits until "
          "%.0f s more are in",
          m_position, kDownloadResumeSeconds);
    waitForCache(true);
    sayWaitingForDownload(true);
}

void MpvPlayer::Private::waitForCache(bool wait)
{
    // mpv plays on once that much is in, or its reader reads no further
    // (read-ahead): it reads as far as that meanwhile. As before once mpv
    // plays on, or the download is seen to stop (afterGrowthLook()): mpv
    // then meets the edge once its reader has waited 2 s there, and waits
    // there as any download that stops.
    if (wait == (m_cacheWaitReadAhead >= 0))
        return;
    if (wait)
        m_cacheWaitReadAhead = q->getMpvProperty(QStringLiteral("demuxer-readahead-secs")).toDouble();
    const bool whole = m_cutShortStated < 0 && m_soundCutStated < 0;
    q->setMpvProperty(QStringLiteral("file-local-options/cache-pause-wait"),
                      wait ? kDownloadResumeSeconds : kMpvCachePauseWaitSeconds);
    q->setMpvProperty(QStringLiteral("file-local-options/demuxer-readahead-secs"),
                      wait || whole ? kCacheWaitReadAheadSeconds : m_cacheWaitReadAhead);   // readToTheEnd()
    q->setMpvProperty(QStringLiteral("file-local-options/cache-secs"),
                      wait ? kCacheWaitReadAheadSeconds
                           : m_readAheadLimited ? kGrowingReadAheadSeconds : m_cacheSeconds);
    if (!wait)
        m_cacheWaitReadAhead = -1;
}

void MpvPlayer::Private::leaveDownloadEdge(bool fileGone)
{
    if (fileGone)
        m_cacheWaitReadAhead = -1;   // mpv sets its options back as a file ends
    const bool waited = std::exchange(m_waitingAtEdge, false);
    holdAtDownloadEdge(false);
    sayWaitingForDownload(false);   // also once read on, before it moved on
    if (!waited)
        return;
    // Held as at any end (setHoldAtEnd()): mpv already says it is at its
    // end, and says so no more; it pauses there now.
    if (m_holdAtEnd && !m_atEnd && !fileGone && !looksIfAnythingPlayed()) {
        const bool wasAtEnd = q->isAtEnd();
        m_atEnd = true;
        if (!wasAtEnd) {
            sayIfCutShort();
            emit q->reachedEnd();
        }
        endIfNothingPlayed();
    }
}

void MpvPlayer::Private::readOnIfMpvHeldAnOldEnd(qint64 bytes)
{
    // Only for what has come since mpv last read on: nothing new, nothing
    // to read (and no read of mpv's state each second).
    // Nor in one read straight through (readStraightUrl()): what mpv let go
    // of there it can't read again, and playback jumped ahead, or ended.
    if (bytes <= m_readOnBytes || m_endLookKept || m_atEnd || !m_seekSupport.canSeek || m_readStraight > 0)
        return;
    const bool whole = m_cutShortStated < 0 && m_soundCutStated < 0;
    // Waiting at the end of what had come (onDownloadEdge()): on once a few
    // seconds more have, or the download has stopped with less.
    if (m_waitingAtEdge && !whole && downloadStillComing() && !enoughCameAtEdge(bytes))
        return;
    // Whole now, and mpv's reader had met no end as this look found it so
    // (noteEndMetBeforeWhole()): it reads on to the file's own end, and an
    // end it holds by the time mpv answers below is that one.
    if (whole && !m_endMetBeforeWhole) {
        m_readOnBytes = bytes;
        return;
    }
    q->readMpvProperty(QStringLiteral("demuxer-cache-state"), q,
                    [this, bytes, whole, generation = m_fileGeneration](const QVariant &value) {
        if (m_fileGeneration != generation || m_endLookKept || m_atEnd || bytes <= m_readOnBytes)
            return;
        const QVariantMap state = value.toMap();
        // Still reading: it reads what has come as it gets there (mpv's
        // reader waits a little at the end of a file that grows), all that
        // is there by now before it meets an end: counted as read on. Else
        // a download that stopped while mpv's reader still followed it was
        // read on once more as it stalled (afterGrowthLook()), for nothing
        // new, and mpv took 5-12 s over that seek at the end of a file it
        // had seen grow (its reader waits 2 s each time it meets that end):
        // a stalled download ended that long after the stall, the picture
        // and time standing still (tst_player grownWhilePlayingIsNotCutShort,
        // 8 s before the wait at the edge, 21 s with it, 8 s again).
        if (!state.value(QStringLiteral("eof")).toBool()) {
            m_readOnBytes = bytes;
            return;
        }
        // Read to its old end: once whole, now (the looks end here); else
        // as playback nears that end, so that a download that comes in
        // ahead of playback is read on only now and then, not at each look.
        const QVariant end = state.value(QStringLiteral("cache-end"));
        if (!whole && end.isValid() && end.toDouble() - m_position > kReadOnAheadSeconds)
            return;
        m_readOnBytes = bytes;
        readOnFromHere();
    });
}

void MpvPlayer::Private::readOnFromHere()
{
    // What mpv read ahead is let go, and it seeks to where it plays (or
    // to where a seek running goes): a seek mpv makes in the file, not in
    // what it holds, which has its reader read on from there. It reads
    // again only from the keyframe before, not the file from the start.
    qInfo("mpv: the file has grown past where mpv read it to: it reads on from %.1f s", std::max(0.0, seekBase()));
    // The drop goes with the seek, in one go (sendSeekAfterADrop()): a
    // playing file whose read-ahead is dropped at the end mpv met ends
    // unless a seek waits by then. The file is held open for it there, and
    // nothing is dropped if it has ended (dropReadAhead()).
    m_dropWithNextSeek = true;
    m_askingReadOn = true;
    seekTo(seekBase(), true);
}

MpvPlayer::Private::SeekReadOn MpvPlayer::Private::readOnForASeek(double target)
{
    // Only in a file still being written (found cut short, and looked at as
    // it grows): in a whole one mpv's end is the file's.
    // Nor in one read straight through (readStraightUrl()): mpv seeks only in
    // what it holds of it, and can't read again what it lets go of.
    if ((m_cutShortStated < 0 && m_soundCutStated < 0) || m_readStraight > 0)
        return {};
    // mpv's cache, once its reader has met the end of a file (eof), takes a
    // seek anywhere past what it holds as one in what it holds: it lands at
    // that end, and the file ends there, called cut short. And a seek in
    // what it holds has its reader go on from that end, where it stopped
    // part way into what was being written then, with no seek of its own:
    // a Matroska reader took the rest of that part for damage, and skipped
    // on past it ("Corrupt file detected"), and FFmpeg's still had its end.
    // What it read ahead is let go with the seek (sendSeekAfterADrop()), so
    // the seek is one in the file, and the reader starts again where it
    // lands. This is the one place that decides it.
    const QVariantMap state = q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
    const QVariant end = state.value(QStringLiteral("cache-end"));
    if (!state.value(QStringLiteral("eof")).toBool() || !end.isValid())
        return {};
    // In what it holds, only once the file has been seen to grow (as it
    // reads only a little ahead, limitReadAhead()): before, its reader
    // goes on at the end it met, and meets that end again.
    if (target <= end.toDouble() && !m_readAheadLimited)
        return {};
    SeekReadOn readOn;
    readOn.drop = true;
    if (target <= end.toDouble()) {
        qInfo("mpv: a seek to %.1f s in what mpv read of a file still being written: it reads on from there", target);
        return readOn;
    }
    // But FFmpeg's reader (MP4, AVI, MP3) keeps the end it met until it
    // seeks back, and a seek a little way past it (into its next 64 KB or
    // so) ends the file all the same: mpv reads on from where it plays
    // first (as readOnFromHere()), back from that end, and then seeks on.
    // Not where mpv reads the file itself (Matroska): that needs no step
    // back, and one there now and then waited seconds for its picture.
    // Read now, before the drop: from the drop until the seek nothing may
    // come between (sendSeekAfterADrop()).
    if (q->getMpvProperty(QStringLiteral("current-demuxer")).toString() != QLatin1String("lavf")) {
        qInfo("mpv: a seek to %.1f s goes past where mpv read the file to (%.1f s): it reads on there", target,
              end.toDouble());
        return readOn;
    }
    readOn.first = std::clamp(m_position, 0.0, end.toDouble());
    qInfo("mpv: a seek to %.1f s goes past where mpv read the file to (%.1f s): it reads on from %.1f s first", target,
          end.toDouble(), readOn.first);
    return readOn;
}

int MpvPlayer::Private::sendSeekAfterADrop(const QString &target, const QString &flags)
{
    // What is there now is read from here on: the next look reads on only
    // for what comes after it (readOnIfMpvHeldAnOldEnd()).
    m_readOnBytes = std::max(m_readOnBytes, m_cutLookBytes);
    // The drop and the seek in one command list, which mpv's core runs in
    // one go, with the window's thread holding it: with its read-ahead
    // dropped and the file's end met, mpv ends a playing file on its next
    // turn unless a seek waits by then (handle_eof() in mpv's playloop.c),
    // so nothing may come between the two (an MP4 ended there on a busy
    // computer while two settings were read). A command list has no reply
    // of its own: its last command tells this window that mpv has taken
    // the seek, in its place (MPV_EVENT_CLIENT_MESSAGE), after all mpv sent
    // before; the seek's own playback-restart is the first after mpv runs
    // it (MPV_EVENT_SEEK, handleEvent()).
    const QString then = QStringLiteral("; seek %1 %2; script-message-to %3 %4 %5")
                             .arg(target, flags, QString::fromUtf8(mpv_client_name(m_mpv)),
                                  QLatin1String(kSeekTakenMessage), QString::number(m_seekSerial));
    // Once mpv has taken the seek it ends no file before running it (mpv's
    // handle_eof() waits for a seek): the hold ends with the list.
    holdOpenForADrop(true);
    const int err = dropReadAhead(then);
    holdOpenForADrop(false);
#ifdef VP_TEST_HOOKS
    if (err < 0) {
        ++g_refusedDrops;
        g_wakesLeftAfterRefusedDrops += growingmkv::wakesLeft(m_mpv);
    }
    if (const int pause = g_pauseAfterDropMs.load())
        QThread::msleep(pause);
#endif
    return err;
}

void MpvPlayer::Private::holdOpenForADrop(bool hold)
{
#ifdef VP_TEST_HOOKS
    if (hold && !m_dropHolds)
        pauseBeforeDropForTests(m_mpv, false);
#endif
    m_dropHolds = std::max(0, m_dropHolds + (hold ? 1 : -1));
    if (m_dropHolds == (hold ? 1 : 0))
        applyKeepOpen(true);
}

int MpvPlayer::Private::dropReadAhead(const QString &then)
{
    // mpv (0.37, Linux's) crashes, and the app with it, if it drops what it
    // read ahead with no file there: drop-buffers resets the filters of the
    // file playing (reset_playback_state() in mpv's playloop.c), which are
    // gone once the file has ended (mp_filter_reset(NULL)). A playing file
    // can end at any moment between a look at mpv and a command. So the
    // file is held open (holdOpenForADrop(), mpv's keep-open, set at once,
    // not queued: in force from here) before mpv is asked whether one is
    // there (eof-reached is there only while a file plays, its filters
    // with it): one that has ended stays ended, with nothing dropped, and
    // one there now can't end on its own before the drop has run (mpv holds
    // it at its end, handle_keep_open()). Else only this window's own asks
    // end a file: a stop, and a change of keep-open that undoes the hold.
    // It sends none meanwhile, but mpv runs what is sent at once (this look,
    // the drop) ahead of what is queued: one sent before may still wait in
    // mpv's queue, and run between the look and the drop (a stop ends the
    // file then; mpv frees its filters before it next lets the window in).
    // So nothing is dropped until mpv has answered all those, and said the
    // file a stop ended has gone (noteQueuedEnds()).
    Q_ASSERT(m_dropHolds > 0);
    int atEnd = 0;   // only whether mpv can say
    int err = mpv_get_property(m_mpv, "eof-reached", MPV_FORMAT_FLAG, &atEnd);
#ifdef VP_TEST_HOOKS
    // As if mpv ran them only now, though sent before.
    if (const auto held = g_testHolds.find(q); held != g_testHolds.end())
        for (const auto &send : std::exchange(held->second.sentAtADrop, {}))
            send();
#endif
    if (err < 0) {
        qInfo("mpv: the file ended before what mpv read ahead was dropped: nothing dropped");
        return err;
    }
#ifdef VP_TEST_HOOKS
    pauseBeforeDropForTests(m_mpv, true);
#endif
    // (As well before the look: what the window has had answered can't
    // change before it reads mpv's news again.)
    if (m_stopsQueued > 0 || m_stoppedFileMayBeThere || m_keepOpenChangesQueued > 0) {
        qInfo("mpv: a stop or a change of keep-open sent before may still end the file: nothing dropped");
        return MPV_ERROR_GENERIC;
    }
    // A Matroska download's reader that waits for its next cluster lets go
    // now, and so does the read that the drop starts, at the end it had met
    // (GrowingMatroska.h): or the seek waited for that cluster, or 3 s,
    // until the file stood still. Only here, once nothing above has refused
    // the drop: a wake set for a drop that never ran stayed set, with no
    // seek to clear it, and the next read at the download's edge ended at
    // once, as if the file had (the file had ended, or a stop or a change
    // of keep-open was still queued; tst_player
    // aRefusedDropLeavesADownloadNoWake).
    growingmkv::wake(m_mpv, true);
    m_dropWoke = true;
    err = mpv_command_string(m_mpv, (QLatin1String("drop-buffers") + then).toUtf8().constData());
    // Held at its end meanwhile, mpv may have said so: the seek after the
    // drop goes on from there (MpvPlayer::handlePropertyChange()).
    if (err >= 0) {
        m_endMayBeStale = true;
    } else {
        m_dropWoke = false;
        growingmkv::unwake(m_mpv);   // nor one mpv didn't run
    }
    return err;
}

void MpvPlayer::Private::onSeekTaken(quint64 serial, int error)
{
    if (serial != m_seekSerial)
        return;   // replaced since
    m_seekTaken = true;
    if (error < 0) {
        if (m_seeking)
            endSeek(false);
        return;
    }
    m_seekTakenClock.start();
    m_seekCheck->start();
    // mpv only notes the seek when it takes it, and runs it on a later turn
    // (MPV_EVENT_SEEK, then its playback-restart once its picture is
    // there). Meanwhile it may still say a restart of what it did before:
    // a new film's first picture above all, since mpv holds a seek that
    // comes within 0.3 s of its last one until that picture shows
    // (execute_queued_seek() in mpv's playloop.c), and with no sound to
    // wait for, says that picture before it runs the seek. Taken as the
    // seek's, it ended a keyframe seek to 0:25 there, with the picture
    // still at the film's start and then at the keyframe at 0:20: for that
    // moment the place read 0:25, and a drag step was judged from there
    // (tst_player keyframeSeekAsAFilmOpensAfterASeekEndsOnItsPicture). So
    // the seek's restart is the first after mpv says it runs it. mpv sends
    // no MPV_EVENT_SEEK for a seek it can't make, and no restart either:
    // checkSeekIgnored() ends that one.
    m_seekNotRunYet = m_seeking;
}

void MpvPlayer::Private::startLengthEstimate(double claimed)
{
    if (claimed >= 0)
        qInfo("mpv: the file says it lasts %.0f hours: estimating its length from its bitrate", claimed / 3600);
    else
        qInfo("mpv: %s says no length: estimating it from its bitrate", qPrintable(m_fileFormat));
    setDurationOverride(0);   // unknown until the first estimate, a second from now
    m_durationEstimated = true;
    m_bitrateTicks = 0;
    m_bitsSum = 0;
    m_bitSamples = 0;
    m_bitrateTimer->start();
}

void MpvPlayer::Private::countRawVideoLength(QPointer<MpvPlayer> self, const QString &path, const QString &format,
                                             quint64 generation, std::shared_ptr<std::atomic<quint64>> live)
{
    // On a counting thread. The size first: a recording still being
    // written grows past it, and is counted again (rawVideoGrew()).
    QElapsedTimer took;
    took.start();
    const qint64 bytes = QFileInfo(path).size();
    double perPicture = 0;
    const std::optional<double> seconds
        = medialength::countRawVideo(format, path, [&] { return live->load() == generation; }, &perPicture);
    if (!seconds)
        sayIfStopped(path, live->load(), generation);   // not counted: the estimate from its bitrate stands
    QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, format, seconds, bytes, perPicture,
                                                             ms = took.elapsed()] {
        if (!self || self->d->m_fileGeneration != generation)
            return;
        const bool again = std::exchange(self->d->m_rawRecounting, false);
        self->d->m_rawCountMs = ms;
        self->d->m_rawCountEnded.start();
        if (!seconds)
            return;
        const bool trueHd = format == QLatin1String("truehd") || format == QLatin1String("mlp");
        const bool bluetooth = isRawBluetoothSound(format);
        qInfo("mpv: raw %s (%s), its %s counted: %.3f s", trueHd || bluetooth ? "sound" : "video",
              qPrintable(format),
              trueHd      ? "access units"
              : bluetooth ? "blocks or frames"
                          : "pictures",
              *seconds);
        if (self->d->m_endLookKept)
            return;   // another file is asked for: the bar is that file's (forgetLastFilesTime())
        self->d->m_bitrateTimer->stop();
        self->d->m_rawVideoCounted = true;
        self->d->m_rawCountedBytes = bytes;
        self->d->m_rawCountSeconds = *seconds;
        self->d->m_rawPerPicture = perPicture;
        // Counted again as playback passed the last count: the place it
        // has reached is in the film, if this count fell short of it. Then
        // the recording has gone on past what this count read (a skip past
        // it landed first): the length stays open, an estimate, not a
        // counted end that the place stands at (endSeek()), and the file
        // is counted again, at a pace, if it has grown since.
        const bool shortOfPlace = again && self->d->m_estimatePassed > *seconds;
        self->d->m_durationEstimated = shortOfPlace;
        self->d->setDurationOverride(again ? std::max(*seconds, self->d->m_estimatePassed) : *seconds);
        if (shortOfPlace)
            self->d->rawVideoGrew();
    }, Qt::QueuedConnection);
}

bool MpvPlayer::lengthGrew()
{
    // Paused at the written edge, mpv's reader met the end of what was
    // there and holds it: played on, mpv ended the film there at once.
    if (!d->rawVideoGrew())
        return false;
    d->readOnFromHere();
    return true;
}

double MpvPlayer::Private::rawWrittenSeconds()
{
    // The count, and as much again as the bytes written since it hold, at
    // the rate of those it counted: a look at the file's size, nothing
    // read. Never short of where playback, or a skip that landed, has been
    // past the count (m_estimatePassed): a newer part that takes fewer
    // bytes a second, as a still scene after a moving one, is longer than
    // its bytes say, and Right there went back to the estimate
    // (tst_player rawVideoSkipInACheaperPartNeverGoesBack).
    double seconds = m_rawCountSeconds;
    const qint64 bytes = QFileInfo(m_currentFile).size();
    if (m_rawCountedBytes > 0 && bytes > m_rawCountedBytes) {
        const double scaled
            = m_rawCountSeconds * static_cast<double>(bytes) / static_cast<double>(m_rawCountedBytes);
        seconds = scaled;
        // A newer part that takes more bytes a second (a moving scene after
        // a still one, a better quality) is shorter than its bytes say at
        // the counted rate: a 4-hour recording of 1 GB at a low rate, 6 s
        // more written at a high one, read 61 s more, and quick Rights went
        // 24 s past what was written while it was counted again (3.3 s a
        // count, the next 3 s after it). The picture stood still, and the
        // bar kept that length (the separate check of 17 December). So the
        // pictures that start in the newest bytes are counted, each lasting
        // as long as the last ones counted: all those written since,
        // where they fit in the look (kRawLookBytes, read in a millisecond
        // or two), else the newest, at their rate, and no more than the
        // size says (an older part of what came since may take fewer bytes
        // a second). Looked at once for each size of the file.
        const qint64 look = rawLookBytes();
        if (m_rawPerPicture > 0 && look > 0) {
            if (m_rawLook.countedBytes != m_rawCountedBytes || m_rawLook.bytes != bytes) {
                m_rawLook.countedBytes = m_rawCountedBytes;
                m_rawLook.bytes = bytes;
                m_rawLook.from = std::max(m_rawCountedBytes, bytes - look);
                m_rawLook.pictures
                    = medialength::countRawPictureStarts(m_rawVideoFormat, m_currentFile, m_rawLook.from, bytes);
            }
            if (m_rawLook.pictures) {
                const bool all = m_rawLook.from == m_rawCountedBytes;
                const double pictures
                    = all ? static_cast<double>(*m_rawLook.pictures)
                          : static_cast<double>(*m_rawLook.pictures) * static_cast<double>(bytes - m_rawCountedBytes)
                                / static_cast<double>(bytes - m_rawLook.from);
                const double looked = m_rawCountSeconds + pictures * m_rawPerPicture;
                seconds = all ? looked : std::min(looked, scaled);
            }
        }
    }
    return std::max(seconds, m_estimatePassed);
}

bool MpvPlayer::Private::rawVideoGrew()
{
    if (m_rawRecounting)
        return true;
    if (!m_rawVideoCounted || m_endLookKept)
        return false;
    const qint64 bytes = QFileInfo(m_currentFile).size();
    if (bytes <= m_rawCountedBytes)
        return false;
    // A recording still being written: what was counted is short of it
    // now. An estimate again, until it is counted again (milliseconds for
    // megabytes), that a seek isn't cut to, and that playback, or a seek
    // that lands past it, makes longer (applyTimePos(), finishSeek()).
    qInfo("mpv: raw video grew from %lld to %lld bytes since its pictures were counted: counted again",
          static_cast<long long>(m_rawCountedBytes), static_cast<long long>(bytes));
    m_rawVideoCounted = false;
    m_durationEstimated = true;
    m_estimatePassed = std::max(m_estimatePassed, m_position);
    m_rawRecounting = true;
    const auto count = [this] {
        QThreadPool::globalInstance()->start([self = QPointer<MpvPlayer>(q), path = m_currentFile,
                                              format = m_rawVideoFormat, generation = m_fileGeneration,
                                              live = m_liveGeneration] {
            countRawVideoLength(self, path, format, generation, live);
        });
    };
    // Each count reads the whole file (a disk's reading time for one of
    // gigabytes), and watched close to where it is being written, playback
    // passes each count soon after it: counted back to back, a recording
    // of gigabytes would keep a core busy (1.5 s a GB for H.263). The next count waits until 4 times as
    // long as the last one took has passed since it ended (at most a fifth
    // of a core), 30 s at most; meanwhile the length is an estimate that
    // playback and seeks make longer. Milliseconds for a file of megabytes.
    const qint64 wait
        = m_rawCountEnded.isValid() ? std::min<qint64>(4 * m_rawCountMs - m_rawCountEnded.elapsed(), 30000) : 0;
    if (wait <= 0) {
        count();
        return true;
    }
    qInfo("mpv: raw video counted in %lld ms: counted again in %lld ms", static_cast<long long>(m_rawCountMs),
          static_cast<long long>(wait));
    QTimer::singleShot(wait, q, [this, count, generation = m_fileGeneration] {
        if (m_fileGeneration == generation && m_rawRecounting && !m_endLookKept)
            count();
        else if (m_fileGeneration == generation)
            m_rawRecounting = false;
    });
    return true;
}

void MpvPlayer::Private::applyDuration(double seconds)
{
    // A report from before readLengthNow() read more: the file has not
    // got shorter since. Left in, a seek made past it would count as one
    // to the end once it landed, paused on the last file (endSeek()).
    if (seconds > 0 && seconds < m_lengthReadNow)
        seconds = m_lengthReadNow;
    // A song that states no length (countFramesIfNeeded()), written to again
    // since it was counted: mpv has read past that. (Not raw AAC: mpv's
    // length of it is a guess.)
    if (m_songCounted && m_fileFormat != QLatin1String("aac") && seconds > m_durationOverride)
        setDurationOverride(seconds);
    if (m_cutShortStated >= 0)
        m_cutShortStated = std::max(m_cutShortStated, seconds);   // what it says, if it said it after the look
    if (m_durationOverride >= 0) {
        // The file's own length is wrong (checkLength()). In raw Motion
        // JPEG mpv's is how far it has read: past an estimate, the
        // estimate was short; past a count, the file has grown since (a
        // camera still writes it). The last picture read lasts 1/25 s.
        const double read = seconds + 1 / medialength::kMotionJpegRate;
        if (m_durationOverride > 0 && m_fileFormat == QLatin1String("mjpeg")
            && read > m_durationOverride + 1e-6)
            setDurationOverride(read);
        // Written live: mpv has read a later frame than its last ones, in a
        // big file of joined recordings (medialength::scanLiveLength()).
        // (FFmpeg's reader's is a guess: Route::matroskaByLavf.)
        if (m_liveLength && seconds > m_durationOverride && m_fileFormat == QLatin1String("mkv"))
            setDurationOverride(seconds);
        return;
    }
    if (m_fileSizeAsked && seconds > 24 * 3600) {
        // Over a day, while the file's size is still being looked at
        // (checkLength()): the size tells whether it can be true, so it
        // waits for it (applyFileSize()), and isn't shown meanwhile.
        m_heldDuration = seconds;
        return;
    }
    m_heldDuration = -1;
    if (m_fileWasLoaded && medialength::implausibleVideoLength(seconds, m_fileBytes)) {
        startLengthEstimate(seconds);
        return;
    }
    if (seconds != m_duration) {
        m_duration = seconds;
        emit q->durationChanged(seconds);
        updateSeeking();
    }
}

bool MpvPlayer::Private::lengthIsMpvs() const
{
    // Only mpv's own length: one the player found (counted frames, an
    // estimate, a file cut short) stands. And only for the file asked
    // for, once it has loaded: until then mpv's length is the last
    // file's, or none.
    return m_mpv && m_durationOverride < 0 && m_fileWasLoaded && !m_starting;
}

void MpvPlayer::Private::askLengthForSeek(double seconds, bool exact, quint64 ask)
{
    if (!lengthIsMpvs())
        return;
    m_askedPastLength = seconds;
    m_askedPastLengthExact = exact;
    q->readMpvProperty(QStringLiteral("demuxer-cache-state"), q,
                       [this, seconds, ask, cutTo = m_duration, generation = m_fileGeneration,
                        loads = m_nextLoadToken, stops = m_stops](const QVariant &cache) {
        if (ask == m_lengthAsk)
            m_askedPastLength = -1;
        // Another file, or none, has been asked for since.
        if (generation != m_fileGeneration || loads != m_nextLoadToken || stops != m_stops || !lengthIsMpvs())
            return;
        // Also for a seek another has taken the place of: the next one, of a
        // key held down, goes by this length.
        applyReadLength(cache.toMap());
        if (ask != m_lengthAsk)
            return;
        // (mpv may have told the longer length itself meanwhile.) mpv
        // answers before it runs the seek sent after the question, so that
        // one hasn't landed yet, and this one takes its place.
        if (m_duration > cutTo)
            seekTo(seconds, m_askedPastLengthExact);
    });
}

void MpvPlayer::Private::readLengthNow()
{
    if (!lengthIsMpvs())
        return;
    // The time of the last packet mpv's reader holds, once it has read to
    // the end: read under the reader's own lock, it is current, and never
    // past mpv's length (one stream's last packet, counted from the file's
    // start). Not mpv's "duration": mpv takes that from its reader at the
    // start of each of its turns, and answers reads between turns, more
    // than one in the same pause, so right after a look that saw the cache
    // hold the whole file it could still be the last turn's, short of the
    // end (1 seek in 40 with the Windows and Mac builds' mpv). Before the
    // end, mpv can't yet seek past what it has read: a seek goes no further
    // than the length heard, or in a file read straight through, waits for
    // the reading (seekWaitsForReading()). A plain read, made only for a
    // seek past the length: it waits for mpv's turn to end, as endSeek()'s
    // look at the picture does.
    applyReadLength(q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap());
}

void MpvPlayer::Private::applyReadLength(const QVariantMap &cache)
{
    if (!cache.value(QStringLiteral("eof")).toBool())
        return;
    const double seconds = cache.value(QStringLiteral("cache-end")).toDouble();
    if (!(seconds > m_duration))
        return;
    qCDebug(lcSeek, "[%05lld] mpv has read to %.3f s, not %.3f s", seekLogClock(), seconds, m_duration);
    // mpv's report of a length it had before this read may still be on its
    // way: the file is no shorter than this (applyDuration()).
    m_lengthReadNow = seconds;
    applyDuration(seconds);
}

bool MpvPlayer::Private::seekWaitsForReading(double seconds)
{
    // As readLengthNow(): mpv's own length, of the file asked for, loaded.
    // Or a dictation's, counted (countDictationLength()), or a TiVo
    // recording's (countRawVideoLength(), medialength::countTiVo()): mpv
    // still seeks only among what it has read of it. In a 12-minute
    // recording of 1.2 GB, a click at 90% of the bar 7 s in, and one back
    // to 10% from 6 minutes, weren't made ("Cannot seek in this stream").
    if (!m_mpv || (m_durationOverride >= 0 && !m_dictationCounted && !m_rawVideoCounted) || m_durationEstimated
        || !m_fileWasLoaded
        || m_starting || !readsStraightThrough())
        return false;
    const QVariantMap cache = q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
    // Before what mpv still holds of the file's start, once it has let go
    // of that (a file longer than it holds): the file is opened again from
    // its start first (checkReading(), startReach()). mpv itself would
    // answer "Cannot seek in this stream", and leave the sound where it was.
    // Sound decoded again from its start for every seek (Seeking::fromStart:
    // Olympus dictation in LP mode, Westwood's .aud) needs the start held
    // whatever the place: mpv's seek goes there, and its decoder decodes on
    // to the place. It still waits for the reading below: sent before mpv
    // has read that far, the seek went to the length the file's header
    // claims, short of the one counted as it read (CI, 18 December 2026).
    if (seekNeedsReopen(m_seekSupport.fromStart ? 0.0 : seconds, cache))
        return true;
    const double readTo = cache.value(QStringLiteral("cache-end")).toDouble();
    if (cache.value(QStringLiteral("eof")).toBool()) {
        readLengthNow();   // all of it read: the length is all of it
        return false;
    }
    // What mpv has read so far is there to seek to: the length, until it
    // reads more (heard a moment late, as readLengthNow() says).
    if (readTo > m_duration) {
        m_lengthReadNow = readTo;
        applyDuration(readTo);
    }
    // Decoded from the start, in a file longer than all mpv may hold of it
    // (dictation past about an hour and a half, LocalStreams.h,
    // kDictationHoldBytes): mpv reads on through the file as it decodes up to
    // the place, so the seek goes once it holds all it may, from the start.
    // Not stepping on to the place (startReach(), hopOn()), which would let
    // go of the start.
    if (m_seekSupport.fromStart && readsNoFurther(cache))
        return false;
    return seconds + kReadPastSeek > readTo;
}

bool MpvPlayer::Private::decodesForASeek() const
{
    // In a reach (startReach()), once its seek has been sent (Reach::landing).
    return m_seeking && !m_readingWait->isActive() && !m_seekWaitsForFormat && !m_seekWaitsForKeyframes
           && !m_seekWaitsForFirstPicture && (!m_reach.active || m_reach.landing);
}

bool MpvPlayer::Private::readsStraightThrough()
{
    // Only a file on this computer named as one read so (localstreams::
    // routeFor(): an Ogg sound file, PS2 music, xWMA, dictation) may be: no
    // other file's seek waits for the read below.
    if (m_currentFile.contains(QLatin1String("://")) || !localstreams::mayBeReadStraight(m_currentFile))
        return false;
    // The name mpv opened it by, as asked when it loaded (checkLength());
    // a seek as it loads comes before the answer.
    if (m_readStraight < 0)
        m_readStraight = readStraightUrl(q->getMpvProperty(QStringLiteral("stream-open-filename")).toString()) ? 1 : 0;
    return m_readStraight > 0;
}

void MpvPlayer::Private::checkReading()
{
    if (!m_seeking || !m_seekPending) {
        m_readingWait->stop();
        return;
    }
    // The file opened again from its start (reopenFromStart()): mpv reads
    // it from there once it has loaded. Until then its reading is the last
    // one's, or none.
    if (m_reopen.token != 0 && !m_reopen.loaded)
        return;
    const QVariantMap cache = q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
    const bool all = cache.value(QStringLiteral("eof")).toBool();
    const double readTo = cache.value(QStringLiteral("cache-end")).toDouble();
    int limitMs = kReadingWaitMaxMs;
#ifdef VP_TEST_HOOKS
    if (const int ms = g_readingWaitMaxMs.load())
        limitMs = ms;
#endif
    // Before what mpv still holds of the file's start: it is opened again
    // from there, out of sight (startReach()). For sound decoded again from
    // its start, the start itself (seekWaitsForReading()).
    const bool fromStart = m_seekSupport.fromStart;
    if (seekNeedsReopen(fromStart ? 0.0 : m_pendingTarget, cache)) {
        startReach();
        if (reopenFromStart())
            return;
        // mpv can't be asked: the seek isn't made, and the sound stays.
        qInfo("mpv: a seek to %.1f s was not made (the file can't be opened again from its start)",
              m_pendingTarget);
        m_readingWait->stop();
        m_seekPending = false;
        m_seeking = false;
        endReach();
        emit q->positionChanged(q->position());
        return;
    }
    const bool reached = all || m_pendingTarget + kReadPastSeek <= readTo || (fromStart && readsNoFurther(cache));
    if (readTo > m_readingLastEnd) {
        m_readingLastEnd = readTo;
        m_readingGrewClock.start();
    }
    // A step on (hopOn()) still to land: the next one, and the seek, wait
    // for it, so that what mpv holds is read after it.
    if (m_reach.hopSent && m_reach.hopClock.elapsed() < kReachHopWaitMs)
        return;
    // mpv reads no further once it holds all it may of the file ahead
    // (LocalStreams.h, Route::holdAll): in a longer file, it steps on
    // through it, out of sight, letting go of what lies behind, until it
    // holds the place (startReach()). Each step reads on by all it may
    // hold. One that read nothing new isn't made again: the seek goes as
    // far as mpv has read, below. Not for sound decoded again from its
    // start, whose start mpv must keep: its seek goes once mpv holds all it
    // may (reached, above), and mpv reads on as it decodes.
    if (!reached && !fromStart && readsNoFurther(cache) && readTo > m_reach.lastHop + kReadPastSeek) {
        startReach();
        hopOn(readTo);
        return;
    }
    // Or while a drive stalls: the seek goes as far as it has read once
    // nothing more has come for kReadingStillMs. (Its cache says "idle" for
    // a moment after a seek among what it holds, too: no sign.)
    const bool readingOn = m_readingGrewClock.elapsed() < kReadingStillMs;
    if (!reached && readingOn && m_readingWaitClock.elapsed() < limitMs)
        return;
    m_readingWait->stop();
    m_seekPending = false;
    m_seeking = false;
    m_waitedSeekGoes = true;
    if (reached) {
        qCDebug(lcSeek, "[%05lld] mpv has read to %.3f s%s in %lld ms: the waiting seek goes", seekLogClock(), readTo,
                all ? ", the whole file," : "", m_readingWaitClock.elapsed());
        seekTo(m_pendingTarget, m_pendingExact);
    } else {
        // As far as mpv has read now, not to the length heard last, which
        // lags behind it (readLengthNow()); a second short of its end, as
        // a seek that waited goes a second short of what mpv has read.
        qCDebug(lcSeek, "[%05lld] mpv has read only to %.3f s in %lld ms%s: the waiting seek goes there",
                seekLogClock(), readTo, m_readingWaitClock.elapsed(), readingOn ? "" : ", and reads no more");
        if (readTo > m_duration && m_durationOverride < 0 && !m_durationEstimated) {
            m_lengthReadNow = readTo;
            applyDuration(readTo);
        }
        m_noReadingWait = true;
        seekTo(std::max(0.0, readTo - kReadPastSeek), m_pendingExact);
        m_noReadingWait = false;
    }
    m_waitedSeekGoes = false;
    if (!m_seeking) {
        endReach();   // not made: nothing lands, pause goes back now
        emit q->positionChanged(q->position());
    }
}

bool MpvPlayer::Private::seekNeedsReopen(double seconds, const QVariantMap &cache)
{
    // mpv seeks among what it holds from the first packet it still holds
    // of a stream, or anywhere before it if that is the file's first
    // (find_cache_seek_range() in mpv's demux.c). A second's margin: mpv
    // may let go of a little more before it runs the seek.
    if (cache.value(QStringLiteral("bof-cached")).toBool())
        return false;
    const QVariantList ranges = cache.value(QStringLiteral("seekable-ranges")).toList();
    if (ranges.isEmpty())
        return false;   // nothing held yet (a file just opened): it reads from its start
    double start = std::numeric_limits<double>::infinity();
    for (const QVariant &range : ranges)
        start = std::min(start, range.toMap().value(QStringLiteral("start")).toDouble());
    return seconds < start + kReadPastSeek;
}

bool MpvPlayer::Private::readsNoFurther(const QVariantMap &cache) const
{
    // mpv's reader stops once what it holds ahead reaches demuxer-max-bytes
    // (read_packet() in its demux.c), and its cache says idle then.
    if (!cache.value(QStringLiteral("idle")).toBool() || cache.value(QStringLiteral("eof")).toBool())
        return false;
    qint64 most = 0;
    if (mpv_get_property(m_mpv, "demuxer-max-bytes", MPV_FORMAT_INT64, &most) < 0 || most <= 0)
        return false;
    return cache.value(QStringLiteral("fw-bytes")).toDouble() >= kHoldsAllItMay * double(most);
}

// --- reaching a place mpv doesn't hold (startReach()) -----------------------
//
// mpv reads a file read straight through (LocalStreams.h, Route::readWhole)
// from its start to its end, and seeks only among what it holds of it,
// which has a limit (Route::holdAll). Olympus dictation is read so for its
// time (DssEnd.h), and a long recording is more than mpv holds: an 8-hour
// SP recording held 6.2 hours with 512 MiB. A seek past that went no
// further, and once mpv had let go of the start, a seek back to it did
// nothing at all: the sound stayed where it was, and the time stood still.

void MpvPlayer::Private::startReach()
{
    if (m_reach.active)
        return;
    m_reach = Reach{};
    m_reach.active = true;
    m_reach.paused = q->isPauseAsked();
    m_reach.clock.start();
    // mpv is held paused out of sight: no sound from the start of the file
    // opened again, or from the steps on, and the seek lands paused, read
    // where it is (endSeek(), m_seekHeld). What mpv says of pause is not
    // read meanwhile: the window goes by the pause last asked for, also
    // one mpv hasn't said yet.
    m_reachPausesUnread = true;
    int value = 1;
    mpv_set_property_async(m_mpv, kReachPauseReply, "pause", MPV_FORMAT_FLAG, &value);
    m_pauseAsked = m_reach.paused;
    if (m_paused != m_reach.paused) {
        m_paused = m_reach.paused;
        emit q->pausedChanged(m_paused);
    }
    qCDebug(lcSeek, "[%05lld] a seek to %.3f s, where mpv doesn't hold the file: mpv is held paused for it",
            seekLogClock(), m_pendingTarget);
}

bool MpvPlayer::Private::reopenFromStart()
{
    // One on its way: mpv reads from the start once it has loaded. One that
    // has loaded is the file now, and is opened again in turn (a seek back
    // to the start as mpv stepped on through it for another).
    if (m_reopen.token != 0 && !m_reopen.loaded)
        return true;
    // Opened again as it was, through the app's own stream (localstreams::
    // OnLoad picks it again), paused: mpv's pause holds across files.
    const quint64 token = ++m_reopenSerial;
    NodeBuilder node(QVariantList{QStringLiteral("loadfile"), targetForMpv(m_currentFile), QStringLiteral("replace")});
    if (mpv_command_node_async(m_mpv, kReopenReplyTag | token, node.node()) < 0)
        return false;
    m_reopen = Reopen{};
    m_reopen.token = token;
    m_reopen.oldEntry = m_playingEntry;
    // mpv reads the file again from its start: the steps on so far went
    // through the file before, and a seek past what it reads now steps on
    // afresh (checkReading()). Left as they were, a seek back sent while it
    // stepped on toward the end landed where the reading stopped (2:54 for
    // 10:00, an hour and a half into an 8-hour recording): no step went
    // past the last one, nor did one wait for the old file's answer.
    m_reach.lastHop = -1;
    m_reach.hopSent = false;
    // mpv says the length again, from none: unread until the reach is over
    // (endReach()). And in a file whose length grows as mpv reads it (a
    // chained Ogg recording), it is no shorter than known now
    // (applyDuration()).
    m_reopen.hidesLength = true;
    m_lengthReadNow = std::max(m_lengthReadNow, m_duration);
    m_readingLastEnd = 0;
    m_readingGrewClock.start();
    qCDebug(lcSeek, "[%05lld] %.3f s is before what mpv still holds: the file is opened again from its start",
            seekLogClock(), m_pendingTarget);
    return true;
}

void MpvPlayer::Private::hopOn(double readTo)
{
    // To a second short of what mpv has read, as a keyframe seek: no
    // picture or sound to decode exactly, and mpv's cache lets go of what
    // lies behind as its reader reads on from there.
    const double to = std::max(0.0, readTo - kReadPastSeek);
    m_reach.lastHop = readTo;
    m_reach.hopSent = true;
    m_reach.hopClock.start();
    ++m_reach.hops;
    m_readingGrewClock.start();
    qCDebug(lcSeek, "[%05lld] mpv holds all it may, to %.3f s: it steps on to there out of sight", seekLogClock(),
            readTo);
    NodeBuilder node(QVariantList{QStringLiteral("seek"), secondsArg(to), QStringLiteral("absolute+keyframes")});
    if (mpv_command_node_async(m_mpv, kReachHopReply, node.node()) < 0)
        m_reach.hopSent = false;
}

void MpvPlayer::Private::endReach()
{
    if (!m_reach.active)
        return;
    const bool paused = m_reach.paused;
    qCDebug(lcSeek, "[%05lld] the reach is over in %lld ms, %d steps on: pause goes back (%s)", seekLogClock(),
            m_reach.clock.elapsed(), m_reach.hops, paused ? "paused" : "playing");
    m_reach = Reach{};
    int value = paused ? 1 : 0;
    if (mpv_set_property_async(m_mpv, kReachPauseBackReply, "pause", MPV_FORMAT_FLAG, &value) >= 0) {
        ++m_reachPauseBacksQueued;
    } else if (m_reachPauseBacksQueued <= 0) {
        m_reachPausesUnread = false;   // as its answer would (onWakeup())
        mpv_unobserve_property(m_mpv, PropPause);
        mpv_observe_property(m_mpv, PropPause, "pause", MPV_FORMAT_FLAG);
    }
    // Played on from a seek that landed with mpv paused: as when pause goes
    // off after one (PropPause), the place is the target until mpv's time
    // gets there.
    if (!paused && m_seekHeld) {
        m_seekHeld = false;
        m_resumeHeld = true;
    }
    // The length, as mpv has it now: its reports were unread meanwhile.
    if (std::exchange(m_reopen.hidesLength, false))
        mpv_get_property_async(m_mpv, kLengthReplyTag | m_fileGeneration, "duration", MPV_FORMAT_DOUBLE);
    // The file opened again is the file now. One not loaded yet was given up
    // for another file or a stop (load(), stop()): it is passed over as it
    // comes, to its end (swallowForReach()).
    if (m_reopen.loaded)
        m_reopen = Reopen{};
    else if (m_reopen.token != 0)
        m_reopen.ghost = true;
}

void MpvPlayer::Private::sayHeldEnd()
{
    const Reopen::End end = *std::exchange(m_reopen.oldEnd, std::nullopt);
    mpv_event_end_file ef{};
    ef.reason = static_cast<mpv_end_file_reason>(end.reason);
    ef.error = end.error;
    ef.playlist_entry_id = end.entry;
    mpv_event event{};
    event.event_id = MPV_EVENT_END_FILE;
    event.data = &ef;
    handleEvent(event);
}

bool MpvPlayer::Private::swallowForReach(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_COMMAND_REPLY:
        if (event.reply_userdata == kReachHopReply) {
            if (event.error < 0) {
                m_reach.hopSent = false;   // not made: what mpv holds says what next (checkReading())
                qCDebug(lcSeek, "[%05lld] a step on was refused by mpv", seekLogClock());
            }
            return true;
        }
        if (!(event.reply_userdata & kReopenReplyTag))
            return false;
        if (m_reopen.token != 0 && event.reply_userdata == (kReopenReplyTag | m_reopen.token)) {
            if (event.error < 0) {
                // Not opened again: nothing of it comes, the file plays on
                // as it was, and the seek isn't made.
                qInfo("mpv: the file could not be opened again from its start: %s", mpv_error_string(event.error));
                m_reopen = Reopen{};
                if (m_reach.active && m_seekPending) {
                    m_readingWait->stop();
                    m_seekPending = false;
                    m_seeking = false;
                    endReach();
                    emit q->positionChanged(q->position());
                }
                return true;
            }
            const auto *reply = static_cast<const mpv_event_command *>(event.data);
            const QVariant id = nodeToVariant(&reply->result).toMap().value(QStringLiteral("playlist_entry_id"));
            m_reopen.entry = id.isValid() ? id.toLongLong() : 0;
            if (id.isValid())
                m_entryPaths.insert(m_reopen.entry, m_currentFile);
        }
        return true;
    case MPV_EVENT_START_FILE: {
        if (m_reopen.token == 0 || m_reopen.entry < 0)
            return false;
        const auto *sf = static_cast<const mpv_event_start_file *>(event.data);
        if (m_reopen.entry == 0 || sf->playlist_entry_id == m_reopen.entry) {
            // The same file, from its start: the window has it already.
            m_reopen.inside = true;
            m_playingEntry = sf->playlist_entry_id;
            if (m_reopen.oldEnd) {
                m_reopen.oldEnd.reset();
                if (m_endPlaces)
                    m_endPlaces->take(m_reopen.oldEntry);
            }
            m_reopen.oldEntry = -1;
            return true;
        }
        // Another file starts: mpv never started the one opened again (a
        // file asked for, or a stop, came first). The end of the one before
        // is said now, as it would have been.
        if (m_reopen.oldEnd)
            sayHeldEnd();
        m_reopen = Reopen{};
        return false;
    }
    case MPV_EVENT_FILE_LOADED:
        if (!m_reopen.inside)
            return false;
        m_reopen.loaded = true;
        // Its reading starts over from here (checkReading()).
        m_readingLastEnd = 0;
        m_readingGrewClock.start();
        m_readingWaitClock.start();
        qCDebug(lcSeek, "[%05lld] the file opened again has loaded", seekLogClock());
        return true;
    case MPV_EVENT_END_FILE: {
        const auto *ef = static_cast<const mpv_event_end_file *>(event.data);
        if (m_reopen.oldEntry >= 0 && ef->playlist_entry_id == m_reopen.oldEntry) {
            // The file replaced by the one opened again: unsaid while the
            // reach goes on, and once it has started, for good. A reach
            // given up by then (another file, a stop) lets it pass, and
            // the end of the file opened again is then not said.
            m_reopen.oldEntry = -1;
            if (!m_reach.active) {
                m_reopen.endSaid = true;
                return false;
            }
            m_reopen.oldEnd = Reopen::End{ef->playlist_entry_id, int(ef->reason), ef->error};
            m_entryPaths.remove(ef->playlist_entry_id);
            return true;
        }
        if (m_reopen.inside && ef->playlist_entry_id == m_reopen.entry) {
            // The file opened again ends: said as the file's own end, once.
            const bool said = m_reopen.endSaid;
            m_reopen = Reopen{};
            return said;
        }
        return false;
    }
    case MPV_EVENT_PLAYBACK_RESTART:
        if (m_reopen.ghost && m_reopen.inside)
            return true;   // given up: no one's start
        // The file opened again shows its start, or a step on has landed:
        // not the seek's (m_reach.landing).
        if (!m_reach.active || m_reach.landing)
            return false;
        m_reach.hopSent = false;
        return true;
    case MPV_EVENT_PROPERTY_CHANGE: {
        if (event.reply_userdata == PropPause && m_reachPausesUnread)
            return true;
        if (event.reply_userdata == PropDuration && m_reopen.hidesLength)
            return true;
        // Stopped before the file opened again started: mpv is idle, and
        // the end of the one before is said now.
        const auto *prop = static_cast<const mpv_event_property *>(event.data);
        if (event.reply_userdata == PropIdle && m_reopen.token != 0 && !m_reopen.inside && prop->data
            && prop->format == MPV_FORMAT_FLAG && *static_cast<int *>(prop->data)) {
            if (m_reopen.oldEnd)
                sayHeldEnd();
            m_reopen = Reopen{};
        }
        return false;
    }
    default:
        return false;
    }
}

void MpvPlayer::Private::setDurationOverride(double seconds)
{
    m_durationOverride = seconds;
    if (seconds != m_duration) {
        m_duration = seconds;
        emit q->durationChanged(seconds);
        updateSeeking();
    }
}

void MpvPlayer::Private::updateSeeking()
{
    // Until mpv has said the format (a moment after the file loads), and
    // between files: a seek is allowed, as before the format was asked.
    medialength::Seeking now
        = m_fileFormat.isEmpty() ? medialength::Seeking{}
                                 : medialength::seekingFor(m_fileFormat, m_duration, m_audioOnlyCodec,
                                                           m_soundTimesFixed);
    // Read through the app's stream that can't seek (RealAudio's old
    // format, of any sound: 28.8 and Cook get times, so their clock runs
    // and they state a length, but FFmpeg can't seek in them either): mpv
    // answers any seek "Cannot seek in this stream", and Play after the end
    // must open the file again (MainWindow::playFromStart()).
    if (m_noSeekStream)
        now.canSeek = false;
    if (!now.clockRuns && m_duration > 0) {
        // Where the clock stands still, a length stated in the header (an
        // hour, in a RealAudio file written to a pipe) is no place on it
        // either: the length is unknown, as in the same file written to a
        // file. setDurationOverride() comes back here with it.
        qInfo("mpv: the file says it lasts %.0f s, but its clock doesn't run: its length is unknown", m_duration);
        setDurationOverride(0);
        return;
    }
    // A Vivo film's sound has no times (localstreams::isVivo()): its clock
    // is its pictures' (Route::picturesOwnClock). Played as sound alone, the
    // picture off, mpv's clock stood at 0:00 to the end (mpv 0.37 and 0.41):
    // the time played is unknown, not 0:00. The length it states holds.
    if (m_pictureOff && m_fileFormat == QLatin1String("vivo"))
        now.clockRuns = false;
    if (now.canSeek == m_seekSupport.canSeek && now.clockRuns == m_seekSupport.clockRuns
        && now.fromStart == m_seekSupport.fromStart)
        return;
    const bool fromStartNow = now.fromStart && !m_seekSupport.fromStart;
    m_seekSupport = now;
    if (!now.canSeek)
        qInfo("mpv: %s can't be seeked in: the seek bar and keys leave it playing",
              m_noSeekStream ? "a file read through the app's stream that can't seek"
                             : qPrintable(m_fileFormat + QLatin1String(" files")));
    if (fromStartNow) {
        qInfo("mpv: %s files: each seek decodes the sound again from the start", qPrintable(m_fileFormat));
        // A seek made before mpv said the format (Undo's way back, as the
        // file loads: MainWindow::onFileLoaded()) decoded from where it
        // landed, and its sound plays wrong to the end: it goes again, the
        // same way as any seek now, to where it was asked to go.
        if (m_seekedFromElsewhere)
            seekTo(seekBase(), true);
    }
    emit q->seekingChanged();
}

bool MpvPlayer::Private::rawStreamLength() const
{
    return m_fileFormat == QLatin1String("mpegvideo") || medialength::rawWithNoLength(m_fileFormat)
           || medialength::lengthIsHowFarRead(m_fileFormat);
}

void MpvPlayer::Private::estimateLengthFromBitrate()
{
    // Ten seconds of measuring make a fair estimate, which then stands
    // unless playback passes it (PropTimePos).
    if (++m_bitrateTicks > 10) {
        m_bitrateTimer->stop();
        if (!(m_duration > 0) && rawStreamLength()) {
            // Nothing to estimate by (no size: a pipe; no bitrate): a raw
            // stream's length is then mpv's own, how far it has read,
            // still not one to cut a seek to (m_durationEstimated).
            qInfo("mpv: no length to estimate: how far mpv has read");
            m_durationOverride = -1;
            mpv_get_property_async(m_mpv, kLengthReplyTag | m_fileGeneration, "duration", MPV_FORMAT_DOUBLE);
            return;
        }
        qInfo("mpv: estimated length %.0f s", m_duration);
        return;
    }
    if (m_fileBytes <= 0)
        return;   // its size isn't known yet (a slow drive): counts as a tick
    // The bytes mpv has read ahead, over the seconds they hold: the file's
    // own rate, whatever is in it (mpv's video-bitrate is missing for some
    // AVI codecs). The bitrates mpv reports are the fallback.
    if (m_seeking)
        return;   // the cache is being refilled: this tick doesn't count
    double bits = 0;
    const QVariantMap cache = q->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap();
    const double ahead = q->getMpvProperty(QStringLiteral("demuxer-cache-duration")).toDouble();
    const double aheadBytes = cache.value(QStringLiteral("fw-bytes")).toDouble();
    if (ahead >= 0.5 && aheadBytes > 0)
        bits = aheadBytes * 8 / ahead;
    else
        bits = q->getMpvProperty(QStringLiteral("video-bitrate")).toDouble()
               + q->getMpvProperty(QStringLiteral("audio-bitrate")).toDouble();
    if (bits <= 0)
        return;   // nothing measured yet: this tick doesn't count
    m_bitsSum += bits;
    ++m_bitSamples;
    // Never short of a place already shown: a skip past an estimate grew
    // it (endSeek()), and a skip back from there didn't make it shorter.
    const double seconds = std::max(double(m_fileBytes) * 8 / (m_bitsSum / m_bitSamples),
                                    std::max(m_position, m_estimatePassed));
    if (std::abs(seconds - m_duration) > m_duration * 0.01)
        setDurationOverride(seconds);
}

void MpvPlayer::Private::resetSeeking()
{
    ++m_lengthAsk;   // what the last file's seeks asked is over (askLengthForSeek())
    m_askedPastLength = -1;
    m_seekWatchdog->stop();
    m_seekCheck->stop();
    m_firstPictureWait->stop();
    m_readingWait->stop();
    m_seeking = false;
    m_seekPending = false;
    m_playFromSeek = false;
    m_seekAfterReadOn = -1;
    m_seekReadOnMade = false;
    m_dropWithNextSeek = false;
    m_readOnIsNext = false;
    m_seekNotRunYet = false;
    m_endMayBeStale = false;
    if (std::exchange(m_dropWoke, false))
        growingmkv::unwake(m_mpv);   // as when a seek ends (endSeek())
    m_lastSeekWasKeyframe = false;
    m_seekHeld = false;
    m_resumeHeld = false;
    m_checkNextTime = false;
    m_ownSeekWatch = false;   // else its look, answered later, sought in the next file (checkOwnSeek())
    m_ownSeekRan = false;
    m_ownSeekTimer->stop();
    m_seekWaitsForFirstPicture = false;
    m_seekWaitsForFormat = false;
    m_seekWaitsForKeyframes = false;
    m_keyframeWait->stop();
    m_endBySeek = false;
    m_endNotSaid = false;
    holdEndForSeek(false);
    endReach();   // pause back as the window asked, before what comes next
}

void MpvPlayer::Private::applyTimePos(double v)
{
    if (v == m_position)
        return;
    m_position = v;
    if (!m_seeking)
        ReadStops::of(q)->playedAt(v, m_seekTarget, m_duration);
    // Read on from the end of what had come of a download (onDownloadEdge()):
    // it plays again, or a seek has taken it elsewhere.
    if (m_saidWaiting && !m_waitingAtEdge && std::abs(q->position() - m_waitingSaidAt) > kPlaysOnFromEdgeSeconds)
        sayWaitingForDownload(false);
    // Played past the count of a song that states no length: it has been
    // written to since.
    if (m_songCounted && v > m_duration)
        setDurationOverride(v);
    // An estimated length that playback passes was too short; so was the
    // length of a file found cut short, which has grown since (a download
    // still being written; lookForCutGrowth() says how far). And a
    // dictation's counted length (countDictationLength()), where FFmpeg
    // plays more than its blocks state: up to 8.0, it reads on through the
    // rest of the block where an LP recording was paused, and out of step
    // after it (DssEnd.h), 3 minutes of it with two pauses playing 8.7 s
    // longer, the time running on past the end of the bar.
    // And a raw video's counted length, where the file has grown since
    // (rawVideoGrew()): a recording still being written.
    if (m_rawVideoCounted && v > m_duration && m_duration > 0)
        rawVideoGrew();
    if (m_durationEstimated)
        m_estimatePassed = std::max(m_estimatePassed, v);
    if ((m_durationEstimated || m_dictationCounted || m_liveLength || m_cutShortStated >= 0 || m_soundCutStated >= 0)
        && v > m_duration && m_duration > 0)
        setDurationOverride(v);
    // Played on from a held seek: mpv's time is the place once it
    // reaches the target, or turns out to be elsewhere.
    if (m_resumeHeld && (v >= m_seekTarget || m_seekTarget - v > kHeldShortfall))
        m_resumeHeld = false;
    // While a seek runs, position() is where it goes (see there),
    // and so it is paused on sound after one (m_seekHeld); played
    // from there, it is the target until mpv's time gets there
    // (m_resumeHeld).
    if (!m_seeking && !m_seekHeld)
        emit q->positionChanged(q->position());
}

void MpvPlayer::Private::forgetLastFilesTime()
{
    // Another file is asked for: the place and length known are the last
    // file's. mpv may take a while yet to take that file down (a network
    // drive slow to let go of it), and the control bar names the new file
    // at once. Until then the film's time stood beside that name, and a
    // Previous pressed right after Next read the film's place as more than
    // 3 s in and was lost, where it means to go back to the film (tst_window
    // previousRightAfterNextOnASlowDriveGoesBack). As mpv says once the new
    // file starts: no place, no length (MPV_EVENT_START_FILE). What mpv
    // reports of the time until then is the last file's (PropTimePos).
    // Whether that file stopped short is still to be seen as it ends, by
    // the place and length it had now (MPV_EVENT_END_FILE): mpv's word
    // that it ended at its end may be on its way, unread (a busy computer).
    if (m_fileWasLoaded && !m_endLookKept) {
        m_endLookKept = true;
        m_endLookPlace = m_position;
        m_endLookLength = m_duration;
        // Whether mpv had stopped playing it on its own by then: at its end
        // (or on an error), it takes the file down, and its time goes, a
        // while before it says the file ended. Taking it down waits for the
        // drive to close the file (a network drive can take seconds), and
        // mpv takes a Next that comes meanwhile then: it says the file was
        // stopped, not that it ended, and a file cut short would get no
        // word (tst_window wholeFilmThatWarnsIsNotCutShortAfterNext, "half
        // missing, Next on a slow drive"). mpv carries out what it is asked
        // in order, so this read is answered just before it takes the Next
        // asked for next (load()): no time then means it had stopped the
        // file itself. The window may not have read yet that the time went
        // (a busy computer): mpv's answer is the word that counts.
        m_endLookEnded = false;
        mpv_get_property_async(m_mpv, kEndLookReplyTag | m_fileGeneration, "time-pos", MPV_FORMAT_DOUBLE);
    }
    m_timeGoneBeforeEnd = false;
    // An estimate of that file's length still being made would show on the
    // bar beside the new one's name (estimateLengthFromBitrate()).
    m_bitrateTimer->stop();
    if (m_duration != 0.0) {
        m_duration = 0.0;
        emit q->durationChanged(0.0);
    }
    if (m_position != 0.0) {
        m_position = 0.0;
        emit q->positionChanged(0.0);
    }
}

void MpvPlayer::Private::forgetTimeAfterEnd()
{
    // As if mpv's word that the time is gone had come right after
    // END_FILE, where it comes when the window reads mpv's reports in time.
    if (std::exchange(m_timeGoneBeforeEnd, false))
        applyTimePos(0.0);
}

void MpvPlayer::setVolume(double volume)
{
    setMpvProperty(QStringLiteral("volume"), volume);
    d->m_volumeAsked = volume;
    d->m_volumeAskedKnown = true;
}

void MpvPlayer::setMuted(bool muted)
{
    setMpvProperty(QStringLiteral("mute"), muted);
    d->m_muteAsked = muted;
    d->m_muteAskedKnown = true;
}

void MpvPlayer::setHoldAtEnd(bool hold)
{
    if (hold == d->m_holdAtEnd)
        return;
    d->m_holdAtEnd = hold;
    d->applyKeepOpen(false);
}

void MpvPlayer::setSeekBarHeld(bool held)
{
    d->m_seekBarHeld = held;
    // Held from the press on: the film may play to its end with the hand
    // still. (Not at once in a file still being written: a change of
    // keep-open just queued has the drop of the click's seek refused,
    // dropReadAhead(). There the first seek takes it, sendSeek().)
    if (held) {
        if (d->m_cutShortStated < 0 && d->m_soundCutStated < 0)
            d->holdEndForSeek(true);
        return;
    }
    // Let go, the seek of letting go comes first, and decides (sendSeek(),
    // endSeek()): at the file's end, with no hold, mpv could end the file
    // before it ran.
    QMetaObject::invokeMethod(this, [this] {
        if (!d->m_seekBarHeld && !d->m_seeking)
            d->holdEndForSeek(d->staysAtItsEnd());
    }, Qt::QueuedConnection);
}

bool MpvPlayer::Private::staysAtItsEnd() const
{
    // While the seek bar is held, any file stays, playing or paused, as the
    // hand may still go back into it: dragged to the end and held there, a
    // film ended, and the way back went through the next one. Let go there,
    // it ends (or, paused, stays) as after any seek to its end.
    if (m_seekBarHeld)
        return true;
    // Paused in a film, a seek near its end or to it shows its last picture
    // and stays there, as someone who paused to look at the end wants. mpv
    // stays by itself only while it has a picture on the screen
    // (handle_eof() in its playloop.c): in MPEG-TS and MPEG-PS, and some
    // FLV and AVI files, FFmpeg can find a place after the last keyframe,
    // from which nothing decodes, and mpv ended the film there and the next
    // file came. Held (keep-open), mpv seeks its last picture itself.
    // Not a song: it ends as ever, the next file waiting paused. Nor a file
    // still being written, which has holds of its own (holdAtDownloadEdge()).
    // A file whose tracks mpv hasn't said yet, as it opens, counts as a film
    // until it does (on a busy computer a skip can come first; the answer
    // lets go of a song).
    return q->isPauseAsked() && m_videoTrack.value_or(VideoTrack::Moving) == VideoTrack::Moving && m_cutShortStated < 0
           && m_soundCutStated < 0;
}

void MpvPlayer::Private::holdEndForSeek(bool hold)
{
    if (hold == m_seekHoldsEnd)
        return;
    m_seekHoldsEnd = hold;
    // Let go with nothing else holding the file's end (the last of a list,
    // a download's edge, a drop): an end mpv says from now on, in this file,
    // is one it ends the file at, keep-open no longer held, and says so
    // (END_FILE), as it did before the seek's hold (applyEndReached()).
    m_seekHoldLetGo = !hold && !m_holdAtEnd && !m_edgeHeld && m_dropHolds == 0;
    // Queued, as the seek is: mpv takes it before the seek sent after it.
    applyKeepOpen(false);
    // An end met meanwhile, held by something else now: mpv says it no
    // more, so it is said here, once what let go is done, unless a seek has
    // left it by then (sendSeek()).
    if (!hold && m_endNotSaid) {
        QMetaObject::invokeMethod(q, [this] {
            if (!m_seekHoldsEnd && std::exchange(m_endNotSaid, false) && !q->isAtEnd())
                lookForAnEndNotSaid();
        }, Qt::QueuedConnection);
    }
}

void MpvPlayer::Private::applyKeepOpen(bool now)
{
    // Only one file is ever in mpv's own playlist (load() replaces it), so
    // "yes" holds every file that ends. mpv reads it when the file ends, so
    // a change counts for the file that is playing. Set as a whole, not as
    // a file's own option: mpv would put a file's own back as it was when
    // the file ends, over a change made since (setHoldAtEnd()).
    // Held at the end of what has come of a file still being written
    // (holdAtDownloadEdge()), or only for a drop (holdOpenForADrop()), mpv
    // plays on (not paused there): more read is played as it comes, or it
    // plays on from where the seek after the drop lands, with no press of
    // Play, and Play and Pause stay the person's.
    // In an order that never has mpv hold that end paused, should playback
    // reach it between the two (mpv's core runs between them): taking the
    // hold, no pause first; letting it go, the hold first (as the last of a
    // list, held as at any end, it holds on; paused there once the second
    // is set).
    // Held for a seek (holdEndForSeek()), not paused there either, the last
    // of a list too: mpv plays on as it was, from where the seek lands, and
    // is paused at the end only if it is still there as that hold is let go.
    const bool hold = (m_holdAtEnd && !m_endLetGo) || m_edgeHeld || m_dropHolds > 0 || m_seekHoldsEnd;
    const bool pause = !m_edgeHeld && m_dropHolds == 0 && !m_seekHoldsEnd;
    const char *keepOpen = hold ? "yes" : "no";
    const char *keepOpenPause = pause ? "yes" : "no";
    const auto set = [this, now](const char *name, const char *value) {
        if (now)
            return mpv_set_property_string(m_mpv, name, value);
        // Queued, as all the window asks of mpv (the window never waits for
        // it): counted until mpv answers, as mpv runs a change sent at once
        // ahead of queued ones, and one still queued could undo a hold for
        // a drop (dropReadAhead()).
        ++m_keepOpenChangesQueued;
#ifdef VP_TEST_HOOKS
        if (g_queuedWaitsForADrop.load()) {
            g_testHolds[q].sentAtADrop.push_back([mpv = m_mpv, name, value] {
                mpv_set_property_async(mpv, kKeepOpenReply, name, MPV_FORMAT_STRING, const_cast<char **>(&value));
            });
            return 0;
        }
#endif
        const int err = mpv_set_property_async(m_mpv, kKeepOpenReply, name, MPV_FORMAT_STRING,
                                               const_cast<char **>(&value));
        if (err < 0)
            --m_keepOpenChangesQueued;   // not queued: no answer comes
        return err;
    };
    // For a hold for a drop, at once (`now`): in force before mpv is asked
    // whether a file is there (dropReadAhead()).
    int err = 0;
    if (!pause)
        err = set("keep-open-pause", keepOpenPause);
    if (err >= 0)
        err = set("keep-open", keepOpen);
    if (err >= 0 && pause)
        err = set("keep-open-pause", keepOpenPause);
    if (err < 0)
        qWarning("mpv: could not set keep-open: %s", mpv_error_string(err));
}

void MpvPlayer::Private::noteQueuedEnds(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_COMMAND_REPLY:
        if (event.reply_userdata == kStopReply) {
            --m_stopsQueued;
            // mpv has run it: a file there then ends, and mpv says so
            // before it says anything of a file after it (END_FILE, then
            // START_FILE); what it said before this answer was before it.
            m_stoppedFileMayBeThere = true;
        }
        break;
    case MPV_EVENT_SET_PROPERTY_REPLY:
        if (event.reply_userdata == kKeepOpenReply)
            --m_keepOpenChangesQueued;
        break;
    case MPV_EVENT_START_FILE:
    case MPV_EVENT_END_FILE:
        m_entryInMpv = event.event_id == MPV_EVENT_START_FILE
                           ? static_cast<const mpv_event_start_file *>(event.data)->playlist_entry_id
                           : -1;
        if (m_stopsQueued == 0)
            m_stoppedFileMayBeThere = false;
        break;
    default:
        break;
    }
}

void MpvPlayer::setVideoOn(bool on)
{
    // At a held end, video on or off makes mpv decode the picture again:
    // a seek of its own to where it is, which takes it a frame or so back
    // and off its end (eof-reached) until it reaches the end again, some
    // milliseconds later. Paused there, mpv may never say that it did: it
    // reports eof-reached again only with a seek, its restart or a change
    // of core-idle, and on a busy computer the end can come after all of
    // them (tst_no_opengl aPictureAfterAllAtAHeldEndReplaysNothing, once on
    // CI). Nothing is left to play there, as after a seek to the end, so
    // the file stays at its end, as then (m_endBySeek): it isn't said to
    // end again, and the list stays finished, until the next seek or file.
    // Not while a seek goes (sendSeek()): that leaves the end.
    if (isAtEnd() && !d->m_seeking && !d->m_seekPending)
        d->m_endBySeek = true;
    setMpvProperty(QStringLiteral("vid"), on ? QStringLiteral("auto") : QStringLiteral("no"));
    d->m_pictureOff = !on;
    d->updateSeeking();
}

// --- events ----------------------------------------------------------------

bool MpvPlayer::Private::readAheadFor(const mpv_event &event)
{
    const bool landing
        = event.event_id == MPV_EVENT_PLAYBACK_RESTART && m_seeking && m_seekTaken && !m_seekNotRunYet;
    const bool firstTimeSince = event.event_id == MPV_EVENT_PROPERTY_CHANGE && event.reply_userdata == PropTimePos
                                && m_checkNextTime
                                && static_cast<const mpv_event_property *>(event.data)->format != MPV_FORMAT_NONE;
    // Or one mpv didn't take, as the file it was for is closed for the next.
    const bool refused = event.event_id == MPV_EVENT_COMMAND_REPLY && event.error < 0 && m_seeking
                         && event.reply_userdata == (kSeekReplyTag | m_seekSerial);
    if (!m_endPlaces || !(landing || firstTimeSince || refused))
        return false;
    const quint64 ask = ++m_lastReadAhead;
    if (!m_endPlaces->ask([this, ask](const endplace::Readings &readings) {   // on its thread
            QMetaObject::invokeMethod(q, [this, ask, readings] {
                if (ask != m_readAhead)
                    return;
                m_readAhead = 0;
                m_readings = readings;
                onWakeup();
            }, Qt::QueuedConnection);
        }))
        return false;
    m_readAhead = ask;
    m_eventRead = &event;
    return true;
}

void MpvPlayer::Private::onWakeup()
{
    // Not while a file is opened ahead (preload()), or mpv is being read for
    // the event that comes next (readAheadFor()).
    while (m_mpv && !m_eventsHeld && m_readAhead == 0) {
        const mpv_event *event = std::exchange(m_eventRead, nullptr);
        if (!event) {
            m_readings.reset();   // an event of its own, should the last one's handling have come here
            event = mpv_wait_event(m_mpv, 0);
            if (readAheadFor(*event))
                return;
        }
        const auto handled = qScopeGuard([this] { m_readings.reset(); });
#ifdef VP_TEST_HOOKS
        // holdStopEndsForTests(): an end said as stopped is read once mpv
        // has nothing more to report now, its log included.
        if (const auto held = g_testHolds.find(q); held != g_testHolds.end() && held->second.holdStopEnds) {
            if (event->event_id == MPV_EVENT_END_FILE
                && static_cast<const mpv_event_end_file *>(event->data)->reason == MPV_END_FILE_REASON_STOP) {
                held->second.heldStopEnd.emplace(*event, *static_cast<const mpv_event_end_file *>(event->data));
                continue;
            }
            if (event->event_id == MPV_EVENT_NONE && held->second.heldStopEnd) {
                auto [late, end] = *std::exchange(held->second.heldStopEnd, std::nullopt);
                late.data = &end;
                noteQueuedEnds(late);
                handleEvent(late);
                continue;
            }
        }
#endif
        if (event->event_id == MPV_EVENT_NONE)
            break;
        noteQueuedEnds(*event);
        if (event->event_id == MPV_EVENT_SET_PROPERTY_REPLY && event->reply_userdata == kPauseAskReply) {
            --m_pauseAsksQueued;   // mpv has set it: what it says of pause from now on is after it
            // Played with its end reached while paused (there is nothing in it
            // to play): mpv holds that end, paused again at once, and says
            // neither.
            if (m_pauseAsksQueued == 0 && m_paused && !m_pauseLastAsked)
                lookForAnEndNotSaid();
        }
        if (m_pauseComingBack && event->event_id == MPV_EVENT_PROPERTY_CHANGE && event->reply_userdata == PropPause)
            continue;   // as it was while a file was opened ahead (endPreloadHold())
        if (event->event_id == MPV_EVENT_SET_PROPERTY_REPLY && event->reply_userdata == kPauseBackReply) {
            // Pause is back as it was: have mpv say what it is now.
            m_pauseComingBack = false;
            mpv_unobserve_property(m_mpv, PropPause);
            mpv_observe_property(m_mpv, PropPause, "pause", MPV_FORMAT_FLAG);
            if (!m_pauseLastAsked)
                lookForAnEndNotSaid();   // reached while it was held paused, as above
            continue;
        }
        if (event->event_id == MPV_EVENT_SET_PROPERTY_REPLY && event->reply_userdata == kReachPauseBackReply) {
            // The same after a reach (endReach()), once mpv has taken the
            // last pause put back, and no other reach holds it since.
            if (--m_reachPauseBacksQueued <= 0 && !m_reach.active) {
                m_reachPauseBacksQueued = 0;
                m_reachPausesUnread = false;
                mpv_unobserve_property(m_mpv, PropPause);
                mpv_observe_property(m_mpv, PropPause, "pause", MPV_FORMAT_FLAG);
            }
            continue;
        }
        if (swallowDroppedPreload(*event))
            continue;
        if (swallowForReach(*event))
            continue;
        if (event->event_id == MPV_EVENT_COMMAND_REPLY && m_adoptedReply != 0
            && event->reply_userdata == m_adoptedReply) {
            // The reply to a file opened ahead and taken over by load().
            mpv_event reply = *event;
            reply.reply_userdata = m_adoptedToken | kLoadReplyTag;
            m_adoptedReply = 0;
            handleEvent(reply);
            continue;
        }
        handleEvent(*event);
    }
}

void MpvPlayer::Private::handleEvent(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_PROPERTY_CHANGE:
        handlePropertyChange(event);
        break;

    case MPV_EVENT_GET_PROPERTY_REPLY:
        if (event.reply_userdata & kReadReplyTag) {
            const auto it = m_reads.find(event.reply_userdata & ~kReadReplyTag);
            if (it == m_reads.end())
                break;
            const PendingRead read = std::move(it->second);
            m_reads.erase(it);
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            QVariant value;
            if (event.error >= 0 && prop && prop->format == MPV_FORMAT_NODE && prop->data)
                value = nodeToVariant(static_cast<mpv_node *>(prop->data));
            if (!read.context)
                break;
#ifdef VP_TEST_HOOKS
            if (const auto held = g_testHolds.find(q);
                held != g_testHolds.end() && held->second.holdReads) {
                held->second.answers.push_back([read, value] {
                    if (read.context)
                        read.done(value);
                });
                break;
            }
#endif
            read.done(value);
        } else if (event.reply_userdata & kLetGoReplyTag) {
            if ((event.reply_userdata & ~kLetGoReplyTag) == m_letGoAsk && m_letGoAskedAt.elapsed() < kLetGoAnswerMs) {
                m_coreAnswers = true;
                m_letGoTimer->start(0);   // not from here, where that engine's events are read
            }
        } else if ((event.reply_userdata & kEndLookReplyTag)
                   && (event.reply_userdata & ~kEndLookReplyTag) == m_fileGeneration) {
            // forgetLastFilesTime(): answered before mpv says the file ended.
            if (m_endLookKept)
                m_endLookEnded = event.error == MPV_ERROR_PROPERTY_UNAVAILABLE;
        } else if ((event.reply_userdata & kLengthReplyTag)
            && (event.reply_userdata & ~kLengthReplyTag) == m_fileGeneration) {
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            if (event.error >= 0 && prop->format == MPV_FORMAT_DOUBLE && prop->data)
                applyDuration(*static_cast<double *>(prop->data));
        } else if ((event.reply_userdata & kVideoParamsReplyTag)
                   && (event.reply_userdata & ~kVideoParamsReplyTag) == m_fileGeneration) {
            // A reply for this file, unless a newer one was asked for since:
            // a read made at a seek's playback-restart can be answered after
            // load(), with this generation still (tst_player
            // sizeReplyAfterNextIsNotTheNextFilesSize).
            if (m_videoSizeSettled || m_starting)
                break;
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            const bool has = event.error >= 0 && prop->format == MPV_FORMAT_NODE && prop->data && !isCoverUnread();
            if (!has && !isCoverUnread() && m_videoSize.isValid() && ++m_videoParamsReads < kVideoParamsReads) {
                // No picture size although the last file had one: a file
                // without video, or mpv's video output between two setups.
                // Never wipe the size on one read: mpv reports a real loss
                // of the picture itself (the observer above), and the size
                // it then reports again would look unchanged to it. Ask
                // again shortly; after that, it is a file without video.
                const quint64 generation = m_fileGeneration;
                QTimer::singleShot(kVideoParamsRetryMs, q, [this, generation] {
                    if (generation == m_fileGeneration && !m_videoSizeSettled && !m_starting)
                        readVideoParams();
                });
                break;
            }
            applyVideoParams(has ? static_cast<mpv_node *>(prop->data) : nullptr);
            m_videoSizeSettled = true;
            m_storedFrameReads = 0;
            readStoredFrame();
            leaveVrShader();
            emit q->videoSizeSettled();
        } else if ((event.reply_userdata & kOpenedAsReplyTag)
                   && (event.reply_userdata & ~kOpenedAsReplyTag) == m_fileGeneration) {
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            const QString openedAs = event.error >= 0 && prop->format == MPV_FORMAT_STRING && prop->data
                                         ? QString::fromUtf8(*static_cast<char **>(prop->data))
                                         : QString();
            m_soundTimesFixed = ra144fix::isStreamUrl(openedAs);
            m_noSeekStream = realaudio1::isStreamUrl(openedAs);
            m_readStraight = readStraightUrl(openedAs) ? 1 : 0;
            m_waitsInStream = growingmkv::isLinearStreamUrl(openedAs);
            updateSeeking();
            if (growingmkv::isTsStreamUrl(openedAs)) {
                m_tsRecording = true;
                m_tsGrewClock.start();
                lookForTsGrowth();
            }
        } else if ((event.reply_userdata & kTracksReplyTag)
                   && (event.reply_userdata & ~kTracksReplyTag) == m_fileGeneration) {
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            QVariantList tracks;
            if (event.error >= 0 && prop->format == MPV_FORMAT_NODE && prop->data) {
                tracks = nodeToVariant(static_cast<mpv_node *>(prop->data)).toList();
                m_audioOnlyCodec = audioOnlyCodec(tracks);
                m_videoTrack = VideoTrack::None;
                for (const QVariant &t : tracks) {
                    const QVariantMap track = t.toMap();
                    if (track.value(QStringLiteral("type")).toString() != QLatin1String("video")
                        || !track.value(QStringLiteral("selected")).toBool())
                        continue;
                    m_videoTrack = track.value(QStringLiteral("albumart")).toBool()
                                           || track.value(QStringLiteral("image")).toBool()
                                       ? VideoTrack::Still
                                       : VideoTrack::Moving;
                }
                if (m_seekHoldsEnd && !m_seeking && !staysAtItsEnd())
                    holdEndForSeek(false);   // held by a seek before this answer, and it is no film
                m_hevcVideo = std::any_of(tracks.begin(), tracks.end(), [](const QVariant &t) {
                    const QVariantMap track = t.toMap();
                    return track.value(QStringLiteral("type")).toString() == QLatin1String("video")
                           && track.value(QStringLiteral("selected")).toBool()
                           && track.value(QStringLiteral("codec")).toString() == QLatin1String("hevc");
                });
                m_soundCodec.clear();
                for (const QVariant &t : tracks) {
                    const QVariantMap track = t.toMap();
                    if (track.value(QStringLiteral("type")).toString() == QLatin1String("audio")
                        && track.value(QStringLiteral("selected")).toBool())
                        m_soundCodec = track.value(QStringLiteral("codec")).toString();
                }
                useOggPageOffset();
            }
            updateSeeking();
            if (m_videoTrack)
                emit q->videoTrackKnown();
            // A picture whose sound didn't play: if no sound track can be
            // decoded, the window says so (the decoders, read once, the
            // first time, without waiting).
            if (m_videoTrack.value_or(VideoTrack::None) != VideoTrack::None && soundchoice::soundUnplayed(tracks)) {
                m_unplayedSound = tracks;
                if (m_decoderCodecs)
                    sayIfSoundUndecodable();
                else
                    mpv_get_property_async(m_mpv, kDecodersReplyTag | m_fileGeneration, "decoder-list",
                                           MPV_FORMAT_NODE);
            }
        } else if (event.reply_userdata & kDecodersReplyTag) {
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            if (event.error >= 0 && prop->format == MPV_FORMAT_NODE && prop->data)
                m_decoderCodecs = soundchoice::decoderCodecs(
                    nodeToVariant(static_cast<mpv_node *>(prop->data)).toList());
            if ((event.reply_userdata & ~kDecodersReplyTag) == m_fileGeneration && m_decoderCodecs)
                sayIfSoundUndecodable();
        } else if ((event.reply_userdata & kFormatReplyTag)
            && (event.reply_userdata & ~kFormatReplyTag) == m_fileGeneration) {
            const auto *prop = static_cast<const mpv_event_property *>(event.data);
            QString format;
            if (event.error >= 0 && prop->format == MPV_FORMAT_STRING && prop->data)
                format = QString::fromUtf8(*static_cast<char **>(prop->data));
#ifdef VP_TEST_HOOKS
            if (const auto held = g_testHolds.find(q); held != g_testHolds.end() && held->second.holdFormat) {
                held->second.formatAnswer = [this, format, generation = m_fileGeneration] {
                    if (generation == m_fileGeneration)
                        applyFileFormat(format);
                };
                break;
            }
#endif
            applyFileFormat(format);
        }
        break;

    case MPV_EVENT_SET_PROPERTY_REPLY:
        if (event.error < 0)
            emit q->logMessage(QStringLiteral("error"),
                               QStringLiteral("setting a property failed: %1")
                                   .arg(QString::fromUtf8(mpv_error_string(event.error))));
        break;

    case MPV_EVENT_COMMAND_REPLY:
        if (event.reply_userdata & kSeekReplyTag) {
            // Only the newest seek's reply counts. A seek that mpv refused
            // (nothing to seek in, say) ends here; one that it took ends
            // with the playback-restart that follows this reply.
            qCDebug(lcSeek, "[%05lld] #%llu %s by mpv%s", seekLogClock(), event.reply_userdata & ~kSeekReplyTag,
                    event.error < 0 ? "refused" : "taken",
                    (event.reply_userdata & ~kSeekReplyTag) != m_seekSerial ? " (replaced since)" : "");
            onSeekTaken(event.reply_userdata & ~kSeekReplyTag, event.error);
        } else if (!(event.reply_userdata & kLoadReplyTag)) {
            if (event.error < 0)
                emit q->logMessage(QStringLiteral("error"),
                                   QStringLiteral("command failed: %1")
                                       .arg(QString::fromUtf8(mpv_error_string(event.error))));
        } else {
            const quint64 token = event.reply_userdata & ~kLoadReplyTag;
            const bool last = token == m_lastLoadToken;
            const QString path = m_pendingLoads.take(token);
            if (event.error < 0) {
                if (last) {
                    m_starting = false;
                    stopLetGo();
                    DiskHangs::of(q)->over();
                }
                failLoad(path.isEmpty() ? m_lastRequested : path, event.error);
                break;
            }
            const auto *reply = static_cast<const mpv_event_command *>(event.data);
            const QVariantMap result = nodeToVariant(&reply->result).toMap();
            const QVariant id = result.value(QStringLiteral("playlist_entry_id"));
            if (id.isValid())
                m_entryPaths.insert(id.toLongLong(), path);
            // mpv starts a file only after its reply: the next start of
            // that entry (of any, without an id) is the file asked for last.
            if (last)
                m_lastLoadEntry = id.isValid() ? id.toLongLong() : 0;
            // mpv has dropped the file before it. If that one's headers are
            // still being read (a drive that doesn't answer), this one
            // doesn't wait for them.
            if (last && m_localStreams && !path.isEmpty())
                m_localStreams->abandonAllBut(targetForMpv(path));
        }
        break;

    case MPV_EVENT_START_FILE: {
        startuptrace::mark("mpv: file starts");
        m_timeGoneBeforeEnd = false;   // the place is reset below
        const auto *sf = static_cast<const mpv_event_start_file *>(event.data);
        m_fallbackCheck->stop();
        m_endedAtEof = false;
        if (m_lastLoadEntry == 0 || m_lastLoadEntry == sf->playlist_entry_id)
            m_starting = false;
        if (!m_starting)
            stopLetGo();
        m_startedFile = m_entryPaths.value(sf->playlist_entry_id, m_lastRequested);
        m_playingEntry = sf->playlist_entry_id;
        m_loopEntry = -1;   // the last file's (MPV_EVENT_LOG_MESSAGE)
        m_lastStop = StoppedEnd{};
        resetSeeking();
        ReadStops::of(q)->forgetSkip();
        m_seekHoldLetGo = false;   // the last file's (holdEndForSeek())
#ifdef VP_TEST_HOOKS
        if (const auto held = g_testHolds.find(q); held != g_testHolds.end())
            held->second.heldRestarts = 0;   // the last file's (holdPlaybackRestartsForTests())
#endif
        ++m_fileGeneration;
        m_lengthReadNow = -1;   // the last file's (readLengthNow())
        m_liveGeneration->store(m_fileGeneration);
        m_bitrateTimer->stop();
        m_durationOverride = -1;
        m_durationEstimated = false;
        m_estimatePassed = 0;
        m_dictationCounted = false;
        m_rawVideoCounted = false;
        m_rawCountedBytes = 0;
        m_rawCountSeconds = 0;
        m_rawPerPicture = 0;
        m_rawLook = {};
        m_rawRecounting = false;
        m_rawCountMs = 0;
        m_rawCountEnded.invalidate();
        m_seekIntoGrowingRaw = false;
        // A .mjpeg/.mjpg name: raw Motion JPEG, most likely, whose length
        // as mpv says it is how far it has read (1 s or so at the start).
        // None until its pictures are counted (countFramesIfNeeded()); its
        // format, a moment after it loads, says if it isn't one after all.
        // And a seek waits for its first picture (seekTo()).
        if (localstreams::isMotionJpegFileName(m_startedFile)) {
            m_durationOverride = 0;
            m_durationEstimated = true;
            m_seekWaitsForFirstPicture = true;
        }
        m_fileBytes = 0;
        m_fileSizeAsked = false;
        m_heldDuration = -1;
        m_formatAsked = false;
        m_fileFormat.clear();
        m_audioOnlyCodec.clear();
        m_videoTrack.reset();
        m_hevcVideo = false;
        m_soundCodec.clear();
        m_soundTimesFixed = false;
        m_noSeekStream = false;
        m_readStraight = -1;
        m_waitsInStream = false;
        updateSeeking();
        m_offsetBeforeEarly = -1;
        m_keyframeLookFor = 0;
        m_hevcTsFound = false;
        m_keyframeWaitOver = false;
        m_offsetProvisional = false;
        m_ownSeekWatch = false;
        m_ownSeekRan = false;
        m_ownSeekTimer->stop();
        m_demuxerOffset = 0.0;
        tellDemuxerOffset();
        m_seekedFromElsewhere = false;
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        // The picture's size stays the last file's until mpv has set up
        // its video output for this one (isVideoSizeSettled()).
        m_videoSizeSettled = false;
        m_startedSinceLoad = true;
        m_shownSinceStart = false;
        // The new file's length and place are not known yet. mpv reports
        // them as gone and then as the new file's, but on a busy computer
        // only once all its other events are read, well after "file
        // loaded": the last file's would stand until then, and a seek made
        // at once (the previous item, then a key) would be cut to the last
        // file's length. As mpv says when it reports in time: no length, at
        // the start. (The length is read again once the file has loaded.)
        if (m_duration != 0.0) {
            m_duration = 0.0;
            emit q->durationChanged(0.0);
        }
        if (m_position != 0.0) {
            m_position = 0.0;
            emit q->positionChanged(0.0);
        }
        m_hwdecDetector.fileStarted();
        m_loggedHwdec.clear();
        m_fileCutShort = false;
        m_soundCutStated = -1;
        m_songCounted = false;
        m_songLookBytes = -1;
        m_cutShortStated = -1;
        // mpv sets a limit of the last file's back as that file ends
        // (limitReadAhead()). But one sent after load() and before mpv
        // started this file (a look at the last file answered in between)
        // reached this one: set back here too, after it in mpv's queue.
        limitReadAhead(false);
        leaveDownloadEdge(true);   // the last file's, if it still held
        m_grownTo = 0;
        m_grewLooks = 0;
        m_grewClock.invalidate();
        m_pausedForCache = false;
        m_cameWhole = false;
        m_endMetBeforeWhole = true;
        m_cutGrowthTimer->stop();
        m_tsRecording = false;
        m_tsLookTimer->stop();
        m_liveLooks = false;
        m_liveLookTimer->stop();
        m_liveLookBytes = -1;
        m_liveCountedBytes = -1;
        m_liveLength = false;
        m_liveGrew = false;
        m_tsLookBytes = -1;
        m_tsStart = -1;
        m_endLookKept = false;   // the last file's (forgetLastFilesTime())
        m_endLookEnded = false;
        // The flat VR view was the last file's: mpv put its filters back as
        // that file ended. This one's, if it opens with one, is read as it
        // loads (readVrView()).
        m_vrEntry.clear();
        m_vrShaderLayout = {};
        m_vrShaderLeft = false;
        m_vrFrame = {};
        m_vrCorrected = {};
        m_vrLook = {};
        setVrLayout({});
        break;
    }

    case MPV_EVENT_FILE_LOADED:
        startuptrace::mark("mpv: file opened");
        m_currentFile = m_startedFile;
        m_fileWasLoaded = true;
        if (!m_starting)
            DiskHangs::of(q)->opened();
        // A file that has loaded plays from its start: it is neither idle
        // nor at its end. mpv says so too, but only once all its other
        // events are read (it sends property changes last), and on a busy
        // computer some time after this one. Until then the file would look
        // idle, or held at the end of the one before, and a file added in
        // that moment would take over instead of joining the list.
        m_atEnd = false;
        m_saidCutShort = false;
        if (m_idle) {
            m_idle = false;
            emit q->idleChanged(false);
        }
        // Before the window hears of it: the way back after Undo of a
        // cleared list (and a move back) seeks as it does, before mpv has
        // said what the file holds. In a file named as MPEG-TS, an exact
        // seek waits for that (applyFileFormat()), and, in HEVC, for the
        // look at its keyframes (seekTo()). Files under other names go on
        // at once: an MPEG-TS file named so is one whose seek goes as it
        // did before that look.
        if (hasTsName(m_currentFile) && !m_currentFile.contains(QLatin1String("://")))
            m_keyframeLookFor = m_fileGeneration;
        // Its length, asked for without waiting (see checkLength()). mpv
        // reports only changes: a file as long as the one before, whose
        // report of no length in between came too late to be seen, would
        // get no report at all and keep the length of none set above.
        mpv_get_property_async(m_mpv, kLengthReplyTag | m_fileGeneration, "duration", MPV_FORMAT_DOUBLE);
        // Asked before the format (checkLength()), so its answer comes first:
        // a RealMedia file can be seeked in only if it has a length. Both
        // before the window hears of the file, so that the way back's exact
        // seek in a file named as Ogg waits for the format (seekTo()): FLAC
        // or Speex in Ogg.
        checkLength();
        emit q->fileLoaded(m_currentFile);
        readVrView();
        break;

    case MPV_EVENT_END_FILE: {
        const auto *ef = static_cast<const mpv_event_end_file *>(event.data);
        const std::optional<double> skippedTo = m_seeking || ReadStops::of(q)->skipOpen()
                                                    ? std::optional<double>(ReadStops::of(q)->skippedTo(m_seekTarget))
                                                    : std::nullopt;
        resetSeeking();
        const bool letGo = std::exchange(m_endLetGo, false);
        if (letGo)
            applyKeepOpen(false);   // the next one's end is held again (letGoAsFailed())
        QString path = m_entryPaths.take(ef->playlist_entry_id);
        if (path.isEmpty())
            path = m_startedFile;
        EndReason reason = toEndReason(mpv_end_file_reason(ef->reason));
        int error = ef->error;
        // A file that mpv reads as a list of other files (a playlist, or an
        // archive: a ZIP under a media name, as some programs' own files
        // are) ends as a "redirect", and mpv plays what it found in its
        // place. A damaged one, in which it found nothing ("libarchive could
        // not read archive entry", "Empty playlist!"), leaves mpv idle with
        // nothing more to say: the file can't be played, and is said to
        // have failed, as any other that can't, so a list goes on past it
        // and --exit-on-end ends. (mpv 0.37's loadfile.c, transfer_playlist().)
        if (reason == EndReason::Redirect && ef->playlist_insert_num_entries <= 0) {
            reason = EndReason::Error;
            error = MPV_ERROR_UNKNOWN_FORMAT;
        }
        // (What mpv found in it plays in its place: watched as the same.)
        if (!m_starting && reason != EndReason::Redirect)
            DiskHangs::of(q)->over();
        // A playlist that names itself (a text list under a media name, or
        // two that name each other): mpv plays the file named in its place,
        // finds the same list again, and stops it as an endless loop. It
        // says that only in its log, and ends the file as stopped, as when
        // another file is asked for; it then waits, idle. The file can't be
        // played, as above. Its log line comes before this end or, read
        // later, after it (MPV_EVENT_LOG_MESSAGE). A stop that came after
        // another file or a stop was asked for is that ask's.
        if (reason == EndReason::Stop && m_loopEntry >= 0 && m_loopEntry == ef->playlist_entry_id
            && m_loopLoads == m_nextLoadToken && m_loopStops == m_stops) {
            reason = EndReason::Error;
            error = MPV_ERROR_UNKNOWN_FORMAT;
        }
        m_loopEntry = -1;
        // mpv flags a video whose audio device could not be opened as an
        // error when it ends, although the picture played to the end. That
        // is a device problem, not a file that can't be played. (For an
        // audio-only file it stays an error: nothing played.)
        if (reason == EndReason::Error && error == MPV_ERROR_AO_INIT_FAILED
            && m_fileWasLoaded && m_fileHadVideo) {
            emit q->audioDeviceFailed();
            reason = EndReason::Eof;
        }
        // A file cut short (an interrupted download) plays up to the cut and
        // then ends like any other. mpv's demuxer says so in its log
        // ("partial file", "incomplete file?"); only if playback also
        // stopped short of the stated length is the user told, so a
        // warning about a file that played in full says nothing. An MP3 or
        // AVI whose header states more frames than it holds is told of
        // without a word from mpv (m_soundCutStated), if it ended short of
        // what the header states: one still being written as it opened (a
        // download, a copy) plays on as it grows, and may end whole. Where
        // another file was asked for before this word was read, the place
        // and length are those it had then, or any of its own read since
        // (forgetLastFilesTime()): the new file's none would call a film
        // that played to its end cut short (tst_window
        // wholeFilmThatWarnsIsNotCutShortAfterNext). A file that mpv had
        // stopped on its own by then ended, although mpv says it was
        // stopped (a drive slow to close it).
        // And the last time mpv gave of it, read on a thread that is never
        // busy (EndPlace.h): on a busy computer the window may have read
        // none of mpv's time for the last seconds of a film, mpv's last time
        // and its word that the time is gone coming together, and the
        // second alone seen. The film looked stopped where the window last
        // read it, and a whole film was called cut short.
        const bool kept = std::exchange(m_endLookKept, false);
        const bool endedBeforeNext = std::exchange(m_endLookEnded, false) && kept && reason == EndReason::Stop;
        std::optional<endplace::Place> mpvEnd = m_leftAt      ? std::exchange(m_leftAt, std::nullopt)
                                                : m_endPlaces ? m_endPlaces->take(ef->playlist_entry_id)
                                                              : std::nullopt;
        const double endedAt = std::max(kept ? std::max(m_endLookPlace, m_position) : m_position,
                                        mpvEnd ? mpvEnd->time : 0.0);
        // A file found cut short (countCutShortLength()) has the length of
        // what is there; its end is early against the length it states. So
        // is an MP3's or AVI's whose count found less than its header states.
        const bool foundCut = m_cutShortStated >= 0;
        const double length = foundCut ? std::max(m_cutShortStated, m_duration)
                              : kept && m_duration <= 0.0 ? m_endLookLength : m_duration;
        const bool cutShort = (reason == EndReason::Eof || endedBeforeNext) && endedEarly(endedAt, length)
                              && !std::exchange(m_saidCutShort, false);
        // Its disk stopped giving its data (ReadStops.h): at the place a skip
        // went to, if it hasn't played on from there. Not of a file found cut short or
        // still being written, whose end is told as above, nor of one whose
        // length is a guess, or played as sound alone, whose sound may be
        // shorter than its picture.
        // (With nothing played, mpv's last time may be that of its end.)
        const bool maybeNothing = reason == EndReason::Eof && (letGo || mayHavePlayedNothing(path, mpvEnd));
        const double stoppedAt = skippedTo.value_or(maybeNothing ? 0.0 : endedAt);
        const bool mayBeStopped = reason == EndReason::Eof && m_fileWasLoaded && !kept && !foundCut && m_soundCutStated < 0
                                  && !m_tsRecording && !m_pictureOff
                                  && (!m_durationEstimated || ReadStops::of(q)->hasOpenedAgain(path));
        ReadStops *stops = ReadStops::of(q);
        const ReadStops::End howEnded = mayBeStopped ? stops->howItEndedNow(stoppedAt, stops->lengthOf(path, length), mpvEnd,
                                                                            skippedTo.has_value())
                                                     : ReadStops::End::Whole;
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        m_fileCutShort = false;
        m_cutShortStated = -1;
        m_soundCutStated = -1;
        m_cutGrowthTimer->stop();
        m_tsRecording = false;
        m_tsLookTimer->stop();
        m_liveLooks = false;
        m_liveLookTimer->stop();
        leaveDownloadEdge(true);
        const auto ended = [this, path, reason, howEnded, stoppedAt, length, cutShort, entry = ef->playlist_entry_id,
                            readTo = howEnded == ReadStops::End::Stopped ? mpvEnd->readTo : -1] {
            if (howEnded != ReadStops::End::Whole) {
                // (Gone by now, if the file was looked at once more.)
                const QScopedValueRollback wasLong(m_duration, length);
                emit ReadStops::of(q)->stopped(path, stoppedAt, readTo);
            }
            if (cutShort && howEnded != ReadStops::End::Stopped)
                emit q->fileIncomplete(path);
            m_endedAtEof = reason == EndReason::Eof;
            m_lastStop = reason == EndReason::Stop ? StoppedEnd{entry, path} : StoppedEnd{};
            emit q->endOfFile(reason, path);   // position(): where it ended (0, once looked at)
        };
        if (reason == EndReason::Error) {
            failLoad(path, error);   // loadFailed(), endOfFile() once the disk has said why
        } else if (maybeNothing) {
            const Failure failure = failureOf(path, MPV_ERROR_NOTHING_TO_PLAY);
            if (letGo) {
                failLoad(failure);   // looked at already (looksIfAnythingPlayed())
            } else {
                lookOnceMore(path, [this, ended, failure, stopped = howEnded != ReadStops::End::Whole](Found found) {
                    if (found == Found::Nothing || (found == Found::DiskFails && !stopped))
                        failLoad(failure);
                    else if (failure.loads == m_nextLoadToken && failure.stops == m_stops)
                        ended();
                });
            }
        } else {
            ended();
        }
        forgetTimeAfterEnd();
        break;
    }

    case MPV_EVENT_SEEK:
        // mpv runs a seek now. A seek it has taken waits for this
        // (onSeekTaken()): any seek mpv runs after its word that it took
        // that one is that one, the newest it has (mpv runs only the last
        // of the seeks it holds).
        if (!m_seeking)
            ReadStops::of(q)->mpvGoesAgain(m_position);
        if (std::exchange(m_seekNotRunYet, false))
            qCDebug(lcSeek, "[%05lld] #%llu run by mpv", seekLogClock(), m_seekSerial);
        else if (!m_seeking && std::exchange(m_ownSeekWatch, false)) {
            qCDebug(lcSeek, "[%05lld] #%llu landed, and mpv seeks again on its own", seekLogClock(), m_seekSerial);
            m_ownSeekRan = true;   // mpv's own, after one that landed (checkOwnSeek())
            m_ownSeekClock.start();
            m_ownSeekTimer->start();
        }
        break;

    case MPV_EVENT_PLAYBACK_RESTART:
        startuptrace::mark("mpv: first picture ready");
        startuptrace::awaitPicture();
#ifdef VP_TEST_HOOKS
        if (const auto held = g_testHolds.find(q); held != g_testHolds.end() && held->second.holdRestarts) {
            ++held->second.heldRestarts;   // holdPlaybackRestartsForTests()
            break;
        }
#endif
        onPlaybackRestart();
        m_restartedFile = m_fileGeneration;
        sayIfSoundUnusable();
        break;

    case MPV_EVENT_LOG_MESSAGE: {
        const auto *msg = static_cast<const mpv_event_log_message *>(event.data);
        m_hwdecDetector.logLine(QString::fromUtf8(msg->prefix), QString::fromUtf8(msg->text));
        // FFmpeg's MP4 reader: "stream 0, offset 0x9543: partial file";
        // mpv's Matroska reader: "mkv metadata beyond end of file -
        // incomplete file?".
        if (std::strstr(msg->text, "partial file") || std::strstr(msg->text, "incomplete file"))
            m_fileCutShort = true;
        // mpv dropped the seek it took last: a stream it can't seek in to
        // there (a live stream, a pipe). No playback-restart follows; the
        // picture stays and plays on. checkSeekIgnored() catches this too,
        // a second later, should mpv's words change.
        if (m_seeking && m_seekTaken && std::strstr(msg->text, "Cannot seek in this stream"))
            endSeek(false);
        // mpv's hardware decoder failed on a broken frame and it moves on to
        // the next decoder (in the end FFmpeg's own).
        if (std::strstr(msg->text, "Attempting next decoding method"))
            onLeftHardwareDecoding();
        readRendererLine(msg->prefix, msg->text);
        // mpv stopped the file it plays as a playlist that names itself
        // (MPV_EVENT_END_FILE). mpv hands out its log after its other
        // events: the file's end may have come already, said as a stop and
        // so passed over. It is a file that can't be played, said now.
        // Else its end is still to come, and is said so then, unless
        // another file or a stop is asked for first: the file playing now
        // may be one asked for after the loop, whose start mpv had
        // reported ahead of this line, and a stop of it is no loop.
        if (std::strcmp(msg->prefix, "cplayer") == 0
            && std::strstr(msg->text, "Infinite playlist loading loop detected")) {
            if (m_lastStop.entry >= 0 && m_lastStop.entry == m_playingEntry) {
                failLoad(std::exchange(m_lastStop, StoppedEnd{}).path, MPV_ERROR_UNKNOWN_FORMAT);
            } else {
                m_loopEntry = m_playingEntry;
                m_loopLoads = m_nextLoadToken;
                m_loopStops = m_stops;
            }
        }
        // Its sound's decoder didn't open, or gives sound with channels that
        // mpv has no use for, a line for each piece of it.
        if (std::strcmp(msg->prefix, "ad") == 0 && m_soundFailedFile != m_fileGeneration
            && (std::strstr(msg->text, "Could not open codec")
                || std::strstr(msg->text, "Converting libavcodec frame to mpv frame failed"))) {
            m_soundFailedFile = m_fileGeneration;
            sayIfSoundUnusable();
        }
        const QString text = QStringLiteral("[%1] %2")
                                 .arg(QString::fromUtf8(msg->prefix),
                                      QString::fromUtf8(msg->text).trimmed());
        emit q->logMessage(QString::fromUtf8(msg->level), text);
        break;
    }

    case MPV_EVENT_CLIENT_MESSAGE: {
        // "script-message" sent by any mpv client, e.g. a test over IPC.
        const auto *msg = static_cast<const mpv_event_client_message *>(event.data);
        QStringList args;
        for (int i = 0; i < msg->num_args; ++i)
            args.append(QString::fromUtf8(msg->args[i]));
        if (args.size() == 2 && args.first() == QLatin1String(kSeekTakenMessage)) {
            // A seek sent after a drop (sendSeekAfterADrop()): in place of
            // mpv's reply, the word that it has taken it.
            qCDebug(lcSeek, "[%05lld] #%s taken by mpv (after a drop)%s", seekLogClock(), qPrintable(args.at(1)),
                    args.at(1).toULongLong() != m_seekSerial ? " (replaced since)" : "");
            // mpv may hold the seek a moment before it runs it (within
            // 0.3 s of the last one, until a picture shows), and meanwhile
            // say the drop's own restart: its decoders, started again, met
            // the end it had read to. The seek's restart is the first after
            // mpv says it runs it (MPV_EVENT_SEEK, onSeekTaken()).
            onSeekTaken(args.at(1).toULongLong(), 0);
            break;
        }
        emit q->clientMessage(args);
        break;
    }

    case MPV_EVENT_SHUTDOWN:
        // Only happens if something sent "quit"; the core is unusable now.
        qWarning("mpv core shut down");
        break;

    default:
        break;
    }
}

void MpvPlayer::Private::handlePropertyChange(const mpv_event &event)
{
    const auto *prop = static_cast<const mpv_event_property *>(event.data);
    const bool has = prop->format != MPV_FORMAT_NONE && prop->data;

    switch (event.reply_userdata) {
    case PropPause: {
        const bool v = has && *static_cast<int *>(prop->data);
        // Said after mpv took all the window asked: it is what pause is.
        if (m_pauseAsksQueued == 0)
            m_pauseAsked.reset();
        if (v != m_paused) {
            m_paused = v;
            // Playing again: from here on mpv's time is where playback is,
            // once it has reached the target (m_resumeHeld): its first
            // reading is still the short one.
            if (!v && m_seekHeld) {
                m_seekHeld = false;
                m_resumeHeld = true;
            }
            if (!m_seeking && !staysAtItsEnd())
                holdEndForSeek(false);   // played by other than play() (askPause())

            emit q->pausedChanged(v);
            if (!v && !m_paused)
                lookForAnEndNotSaid();
        }
        break;
    }
    case PropDuration:
        applyDuration(has ? *static_cast<double *>(prop->data) : 0.0);
        break;
    case PropTimePos: {
        // mpv takes a file down before it says the file ended: it stops
        // playback, then waits for the file's reading thread to close it,
        // and only then sends END_FILE (loadfile.c, play_current_file()).
        // While it waits, longer on a busy computer or a network drive slow
        // to let go of the file, it reports the time gone, so the window
        // read 0 s as the place a film ended at, and a Previous pressed
        // then went to the file before it (tst_window
        // previousAsAFilmEndsOnASlowDriveRestartsIt). A file that loaded
        // stays where it ended until mpv says it ended; its time goes then
        // (MPV_EVENT_END_FILE, forgetTimeAfterEnd()).
        // Not so once another file is asked for: the film's place is no
        // one's then (load(), forgetLastFilesTime()), and a report of mpv's
        // time that was on its way at the press goes with mpv's word that
        // the time is gone, however long the drive takes.
        if (!has && m_fileWasLoaded && !m_starting) {
            m_timeGoneBeforeEnd = true;
            break;
        }
        m_timeGoneBeforeEnd = false;
        double v = has ? *static_cast<double *>(prop->data) : 0.0;
        // The first report of the time after a seek ended may be one mpv
        // took while it was seeking (see m_checkNextTime): where mpv is now
        // goes. Paused on a song after an exact seek, that report said the
        // target while mpv read 0.2 s short of it, until its next time came
        // (tst_player seekEndsAtMpvsOwnTime).
        if (m_checkNextTime) {
            m_checkNextTime = false;
            const std::optional<double> now = has ? timeNow() : std::nullopt;
            if (now && *now != v) {
                qCDebug(lcSeek, "[%05lld] mpv's report of its time, %.3f s, is from before the seek ended: it is at %.3f s",
                        seekLogClock(), v, *now);
                v = *now;
            }
        }
        if (has && m_videoTrack == VideoTrack::Still && !m_soundCodec.isEmpty())
            v = placeInASongWithACover(v, m_position);
        applyTimePos(v);
        break;
    }
    case PropVolume:
        if (has) {
            m_volume = *static_cast<double *>(prop->data);
            emit q->volumeChanged(m_volume);
        }
        break;
    case PropMute: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_muted) {
            m_muted = v;
            emit q->mutedChanged(v);
        }
        break;
    }
    case PropIdle: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_idle) {
            m_idle = v;
            if (v) {
                m_fileFormat.clear();   // nothing plays: nothing to seek in
                m_audioOnlyCodec.clear();
                m_soundTimesFixed = false;
                m_noSeekStream = false;
                m_readStraight = -1;
                m_waitsInStream = false;
                updateSeeking();
            }
            emit q->idleChanged(v);
        }
        break;
    }
    case PropVideoParams:
        // Of the film before (isCoverUnread()): the read after the song's
        // first sound says what its cover gave.
        if (has && isCoverUnread())
            break;
        applyVideoParams(has ? static_cast<mpv_node *>(prop->data) : nullptr);
        // A picture size reported once the file has shown its first
        // picture, with no newer file asked for, is this file's. Not one
        // reported after it started but before that: mpv sends a change
        // only once its other events are read (player/client.c), so the
        // last file's final size, drawn just before the next file was
        // asked for, can come after the next file's start (a flat VR view
        // whose filter's first picture came as the file was left:
        // tst_window_size's theViewersChoiceStandsWhenTheFileOpensAgain on
        // GitHub's Linux check, 21 December 2026: the view then made for
        // the next file was cut from those frames).
        // Once this file's first picture shows, its video output is set
        // up, and a report of the last file's is stale to mpv and never
        // sent. (A file of the same size, or one without video, gets no
        // such report; the read after its first picture settles it.)
        if (!m_videoSizeSettled && !m_starting && m_videoSize.isValid() && m_shownSinceStart) {
            m_videoSizeSettled = true;
            m_storedFrameReads = 0;
            readStoredFrame();
            leaveVrShader();
            emit q->videoSizeSettled();
        }
        break;
    case PropVideoDecParams: {
        const QVariantMap params = has ? nodeToVariant(static_cast<mpv_node *>(prop->data)).toMap() : QVariantMap();
        // Once the file has started: before, it is the last file's.
        if (!m_starting)
            noteStoredFrame(params, m_fileGeneration);
        if (has && m_colourCheckedGeneration != m_fileGeneration)
            checkUntaggedHdr(params);
        break;
    }
    case PropEofReached: {
        applyEndReached(has && *static_cast<int *>(prop->data));
        break;
    }
    case PropPausedForCache:
        onPausedForCache(has && *static_cast<int *>(prop->data));
        break;
    case PropHwdecCurrent:
        if (prop->format == MPV_FORMAT_STRING && prop->data)
            onHwdecCurrent(QString::fromUtf8(*static_cast<char **>(prop->data)));
        break;
    case PropVideoCrop:
        m_videoCropOption = prop->format == MPV_FORMAT_STRING && prop->data
                                ? QString::fromUtf8(*static_cast<char **>(prop->data))
                                : QString();
        break;
    default:
        break;
    }
}

bool MpvPlayer::Private::saysDiskStopped()
{
    // (Nor of an end mpv said before a seek ran, after a drop: that seek
    // decides, applyEndReached().)
    if (m_atEnd || !m_fileWasLoaded || m_endLookKept || m_cutShortStated >= 0 || m_soundCutStated >= 0 || m_tsRecording
        || (m_durationEstimated && !ReadStops::of(q)->hasOpenedAgain(m_currentFile)) || m_pictureOff || !m_endPlaces
        || (m_endMayBeStale && m_seeking))
        return false;
    std::optional<endplace::Place> place = m_endPlaces->last(m_playingEntry);
    // The newest of the time the window has read and mpv's own, as there.
    ReadStops *stops = ReadStops::of(q);
    const bool skipped = m_seeking || stops->skipOpen();
    const double at = skipped ? stops->skippedTo(m_seekTarget) : std::max(q->position(), place ? place->time : 0.0);
    const ReadStops::End how = stops->howItEndedNow(at, stops->lengthOf(m_currentFile, m_duration), place, skipped);
    if (how == ReadStops::End::Whole || stops->takenAsEnd() || !stops->isHeard())
        return false;
    emit stops->stopped(m_currentFile, at, how == ReadStops::End::Stopped ? place->readTo : -1);
    // A link has no disk that could be tried: that is said, and it ends there.
    return !m_currentFile.contains(QLatin1String("://"));
}

void MpvPlayer::Private::applyEndReached(bool v)
{
    // The end of a file that another has been asked for since (load()), said
    // late: a film opened again as its disk answers (ReadStops.h) had a skip
    // of before that end there.
    if (v && m_endLookKept)
        return;
    // Said while the seek after a drop of what mpv read ahead runs
    // (dropReadAhead()): of before the seek ran, which decides. mpv held
    // the file open at its end for the drop, or, its read-ahead gone,
    // its decoders met that end again while the seek waited. Where the
    // seek lands mpv says the end again, if it is there. (Else, with
    // more files in the list, the next would start, in place of it.)
    // So too the end an exact seek met, the file held open for it
    // (holdEndForSeek()): mpv goes back to its last picture, and the seek
    // goes again from further back. Where the seek lands decides; at the
    // file's end, its hold let go, mpv ends the file.
    if (!v)
        m_endNotSaid = false;
    if (v && m_seekHoldsEnd && !m_holdAtEnd && m_seeking) {
        qCDebug(lcSeek, "[%05lld] #%llu met the file's end, held for the seek: the seek decides", seekLogClock(),
                m_seekSerial);
        m_endNotSaid = true;
        return;
    }
    // The end an exact seek met, its hold let go as it landed, or met as
    // it landed: mpv ends the file there, the hold no longer in force,
    // and says so (endOfFile), as with no hold at all. Not said as an end
    // held, too: in the window, with more files after it, that went on to
    // the next as at a film played to its end, and played it, the Pause
    // lost (paused, the bar into the last second of a recording with
    // keyframes 10 s apart, past its last keyframe: the next files played,
    // a short one on into the one after it; tst_window
    // reviewPausedJumpIntoTheLastSecondKeepsThePause, tst_player
    // exactSeekIntoTheLastSecondOfATransportStream). Said as
    // ever where something else holds the end now (the last of a list).
    // Nor is it said while the file stays there (staysAtItsEnd()), the last
    // of a list too: Play, or the seek bar let go, lets go of the hold, and
    // mpv ends the file then, or the end is said (holdEndForSeek()). Said
    // at once, the last film of a list counted as played to its end though
    // paused by the person, and the bar dragged on from there played it.
    const bool stays = m_seekHoldsEnd && staysAtItsEnd();
    if (v && (stays || (m_seekHoldLetGo && !m_seekHoldsEnd && !m_holdAtEnd)) && !m_edgeHeld && m_dropHolds == 0) {
        // Nor is this its end, if its disk stopped: as below.
        if (saysDiskStopped())
            return;
        qCDebug(lcSeek, "[%05lld] #%llu met the file's end, %s", seekLogClock(), m_seekSerial,
                stays ? "paused or the seek bar held: it stays there"
                      : "its hold for the seek let go: mpv ends the file");
        m_endNotSaid = stays;
        // Paused, but by mpv as it held an end it met before that seek ran:
        // no Play comes to let go of a file with nothing in it to play.
        if (stays && !m_pauseLastAsked && !m_seekBarHeld)
            endIfNothingPlayed();
        return;
    }
    if (v && m_endMayBeStale && m_seeking) {
        qCDebug(lcSeek, "[%05lld] an end mpv said before #%llu ran, after a drop: the seek decides",
                seekLogClock(), m_seekSerial);
        return;
    }
    // At the end of what has come of a file still being written, held
    // there (holdAtDownloadEdge()): not its end. It waits there for
    // more, or, stopped growing or whole, mpv ends it now, or holds it
    // as at any end (setHoldAtEnd()).
    if (v && m_edgeHeld && !m_atEnd) {
        onDownloadEdge();
        if (m_waitingAtEdge || !m_holdAtEnd)
            return;
    }
    // Read on: it plays again once more has been read, and says so as
    // playback moves on from there (applyTimePos()). Until then the
    // picture and time stand still, as they did waiting: mpv may take
    // seconds over the read at the end of a file it has seen grow (its
    // reader waits 2 s each time it meets that end), and over a read
    // on as the download stopped (afterGrowthLook()) that finds nothing
    // new, before it ends there. Paused, it waits for no download.
    if (!v && std::exchange(m_waitingAtEdge, false) && m_paused)
        sayWaitingForDownload(false);
    // Not its end: its disk stopped giving its data (ReadStops.h; as at
    // MPV_EVENT_END_FILE). mpv holds it there, paused; the place stays where
    // it is.
    if (v && (looksIfAnythingPlayed() || saysDiskStopped()))
        return;
    if (v != m_atEnd) {
        // Held there already (m_endBySeek): said once.
        const bool wasAtEnd = q->isAtEnd();
        m_atEnd = v;
        if (v && !wasAtEnd) {
            if (m_holdAtEnd)
                sayIfCutShort();
            emit q->reachedEnd();
        }
        if (v)
            endIfNothingPlayed();
    }
}

bool MpvPlayer::Private::endedEarly(double endedAt, double length) const
{
    return m_fileWasLoaded
           && (((m_fileCutShort || m_cutShortStated >= 0) && (length <= 0.0 || endedAt < length - kCutShortSeconds))
               || (m_soundCutStated > 0 && endedAt < m_soundCutStated - kCutShortSeconds));
}

void MpvPlayer::Private::sayIfCutShort()
{
    // Held at its end, the last file of a list, or the only one, doesn't end
    // for mpv: told here, by the same rule as where it does
    // (MPV_EVENT_END_FILE), and not again there. (Another file asked for by
    // now, this one isn't held, and its place and length are gone: told as it
    // ends.)
    if (m_endLookKept)
        return;
    const std::optional<endplace::Place> place = m_endPlaces ? m_endPlaces->last(m_playingEntry) : std::nullopt;
    m_saidCutShort = endedEarly(std::max(m_position, place ? place->time : 0.0), std::max(m_cutShortStated, m_duration));
    if (m_saidCutShort)
        emit q->fileIncomplete(m_currentFile);
}

void MpvPlayer::Private::endIfNothingPlayed()
{
    // The last file of a list stays open at its end (setHoldAtEnd()), so mpv
    // never said of one in which it found nothing to play that it failed: a
    // film whose index is whole but whose pictures are all zeros, as an
    // unfinished download can be, stood there as "Audio" at its end, with no
    // word of why. With a file after it nothing holds it, and mpv ends it
    // with MPV_ERROR_NOTHING_TO_PLAY. So it does here, once let go of.
    // Asked of mpv (without waiting), not told by what it has reported: on a
    // busy computer the report of a very short film's picture can come after
    // the one of its end. Not after a seek to near the end: sent as the file
    // opened, it can leave a good one with nothing decoded. (A skip to a
    // place well before it can't: such a film of some gigabytes takes
    // seconds and more to read through, and someone presses Right.)
    const bool soughtNearTheEnd = m_seekSerial != m_seeksBeforeFile
                                  && !(m_duration > 0 && m_seekTarget <= m_duration - kNothingPlayedSeekSeconds);
    if (!m_holdAtEnd || m_pictureOff || m_starting || soughtNearTheEnd)
        return;
    const auto stillThere = [this, generation = m_fileGeneration, loads = m_nextLoadToken, stops = m_stops,
                             seeks = m_seekSerial] {
        return generation == m_fileGeneration && loads == m_nextLoadToken && stops == m_stops && !m_starting
               && (m_atEnd || m_endNotSaid) && m_fileWasLoaded && seeks == m_seekSerial;
    };
    // The decoders' own words: mpv has neither until a first picture, or a
    // first piece of sound, has been decoded in this file.
    q->readMpvProperty(QStringLiteral("video-dec-params"), q, [this, stillThere](const QVariant &picture) {
        if (picture.isValid() || !stillThere())
            return;
        q->readMpvProperty(QStringLiteral("audio-params"), q, [this, stillThere](const QVariant &sound) {
            if (sound.isValid() || !stillThere())
                return;
            // Or its disk stopped as it opened. The disk is asked, once: if
            // it gives the file's data, there is nothing in it to play.
            if (std::exchange(m_nothingPlayedAskedOf, m_fileGeneration) != m_fileGeneration && saysDiskStoppedAsItOpened())
                return;
            letGoAsFailed();
        });
    });
}

bool MpvPlayer::Private::saysDiskStoppedAsItOpened()
{
    // mpv gives the time of its end then too, so saysDiskStopped() takes it
    // for a film played to its end (ReadStops.h).
    ReadStops *stops = ReadStops::of(q);
    std::optional<endplace::Place> place = m_endPlaces ? m_endPlaces->last(m_playingEntry) : std::nullopt;
    const double at = stops->skipOpen() ? stops->skippedTo(m_seekTarget) : 0.0;
    const ReadStops::End how = stops->howItEndedNow(at, stops->lengthOf(m_currentFile, m_duration), place, stops->skipOpen());
    if (how == ReadStops::End::Whole || !stops->isHeard() || m_currentFile.contains(QLatin1String("://")))
        return false;
    m_atEnd = false;
    emit stops->stopped(m_currentFile, at, how == ReadStops::End::Stopped ? place->readTo : -1);
    return true;
}

void MpvPlayer::Private::letGoAsFailed()
{
    qInfo("mpv: at the file's end with no picture or sound decoded: let go of, to end as failed");
    m_endLetGo = true;
    applyKeepOpen(false);
    // mpv paused as it held that end. That is no pause of the
    // person's, for which the list would wait (MainWindow,
    // onEndOfFile()), unless one was asked for before. (Not isPauseAsked():
    // paused again at once as it played, mpv said nothing of it.)
    if (!m_pauseLastAsked)
        askPause(false);
}

bool MpvPlayer::Private::mayHavePlayedNothing(const QString &path, const std::optional<endplace::Place> &place) const
{
    // (Known to have no video track, it may still have a cover: a picture
    // beside the song joins it after mpv was asked.)
    return m_mode == Mode::Render && m_endPlaces && !(place && (place->sound || place->playedOn())) && m_fileWasLoaded
           && !m_pictureOff && m_videoTrack != VideoTrack::Moving
           && !path.contains(QLatin1String("://"));
}

void MpvPlayer::Private::lookOnceMore(const QString &path, std::function<void(Found)> looked)
{
    qInfo("mpv: over at once with no sound of it known: looked at once more: %s", qPrintable(QFileInfo(path).fileName()));
    auto *other = new MpvPlayer(Mode::Headless, q);
    other->setMpvProperty(QStringLiteral("audio-display"), QStringLiteral("no"));
    other->setMpvProperty(QStringLiteral("ao-null-untimed"), true);
    other->setMpvProperty(QStringLiteral("image-display-duration"), 0.0);   // a film of one picture
    auto *limit = new QTimer(other);
    limit->setSingleShot(true);
    const auto say = [other, limit, looked = std::move(looked)](Found found) {
        other->disconnect();   // said once
        limit->stop();
        other->deleteLater();
        looked(found);
    };
    connect(other, &MpvPlayer::loadFailed, q, [say, other] { say(other->d->m_failedByDisk ? Found::DiskFails : Found::Nothing); });
    connect(other, &MpvPlayer::endOfFile, q, [say](EndReason reason) {
        if (reason != EndReason::Redirect)   // what it names plays next
            say(Found::MayPlay);
    });
    connect(limit, &QTimer::timeout, q, [say, other, limit, longer = true]() mutable {
        // It played nothing, and its disk is still asked why: from a slow
        // network folder a song's cover takes its time once more.
        if (!other->d->m_failing.isEmpty() && std::exchange(longer, false))
            limit->start(kLookOnceMoreMs);
        else
            say(Found::MayPlay);
    });
    limit->start(kLookOnceMoreMs);
    other->load(path);
}

bool MpvPlayer::Private::looksIfAnythingPlayed()
{
    if (m_lookedOnceMoreAt == m_fileGeneration)
        return m_looksOnceMore || m_endLetGo;
    if (m_atEnd || m_starting || m_endLookKept || !m_endPlaces
        || !mayHavePlayedNothing(m_currentFile, m_endPlaces->last(m_playingEntry)))
        return false;
    m_lookedOnceMoreAt = m_fileGeneration;
    m_looksOnceMore = true;
    lookOnceMore(m_currentFile, [this, generation = m_fileGeneration, loads = m_nextLoadToken, stops = m_stops,
                                 seeks = m_seekSerial](Found found) {
        if (generation != m_fileGeneration)
            return;
        m_looksOnceMore = false;
        if (loads != m_nextLoadToken || stops != m_stops || !m_fileWasLoaded)
            return;
        if (found == Found::DiskFails && saysDiskStoppedAsItOpened())
            return;
        if (found != Found::MayPlay)
            letGoAsFailed();
        else if (seeks == m_seekSerial)
            applyEndReached(true);
        else
            lookForAnEndNotSaid();   // sought meanwhile: is it at its end again?
    });
    return true;
}

void MpvPlayer::Private::lookForAnEndNotSaid()
{
    // mpv says that it reached the end (eof-reached) only with a change of
    // its core-idle (mpv 0.37 to 0.41), a seek or its restart; and its core
    // is idle while paused, and at an end. A song paused in its last moment
    // with its end still to be read reaches that end while paused: the
    // sound of a download that came whole since it opened, whose end mpv's
    // reader meets seconds late (it waits 2 s each time it meets the end of
    // a file it has seen grow). Played again, mpv is still idle, at that
    // end, so it never says so. Held there at the edge of what had come
    // (holdAtDownloadEdge()), the song was never let go: it stood at its
    // end for good, and the next in the list never started. Held as the
    // last of a list (setHoldAtEnd()), the list never finished. So mpv is
    // asked as it plays again. Not while a seek runs: mpv says where it
    // lands, and an end it held before the seek is no longer one.
    // (tst_player aSongWhoseDownloadEndsWhilePausedEndsAsItPlaysAgain)
    if (m_atEnd || !m_fileWasLoaded || m_endLookKept || m_seeking || m_seekPending)
        return;
    q->readMpvProperty(QStringLiteral("eof-reached"), q, [this, generation = m_fileGeneration, loads = m_nextLoadToken,
                                                        stops = m_stops](const QVariant &eof) {
        // (Nor once another file, or a stop, has been asked for.)
        if (!eof.toBool() || generation != m_fileGeneration || loads != m_nextLoadToken || stops != m_stops || m_atEnd || !m_fileWasLoaded || m_endLookKept
            || m_seeking || m_seekPending)
            return;
        qInfo("mpv: the file reached its end while paused or held, at %.1f s", m_position);
        applyEndReached(true);
    });
}

void MpvPlayer::Private::checkUntaggedHdr(const QVariantMap &decoderParams)
{
    // HDR10 that lost its colour tags (playback::untaggedHdr10Filter()):
    // once per file, as soon as the decoder says what the file declares.
    if (decoderParams.isEmpty())
        return;
    const quint64 generation = m_fileGeneration;
    m_colourCheckedGeneration = generation;
    // An mpv that refuses the filter (before 0.41) shows the same picture
    // without it, and 0.37 crashed on the next file after a refused one
    // (playback::formatFilterTakesHdrData()).
    if (!m_formatFilterTakesHdrData || playback::untaggedHdr10Filter(decoderParams, false).isEmpty())
        return;
    // Dolby Vision decides its own colours: ask without waiting (mpv 0.38
    // and newer name its profile; older ones have no such property).
    // mpv answers before it reports the next file's start, so a file asked
    // for (Next) or a stop (Clear) after this question, and before the
    // window reads the answer, leaves the generation as it is: the answer is
    // then about a file mpv has already left, and is dropped (as failLoad()
    // does with its own look).
    const quint64 loads = m_nextLoadToken, stops = m_stops;
    const auto stillThisFile = [this, generation, loads, stops] {
        return generation == m_fileGeneration && loads == m_nextLoadToken && stops == m_stops;
    };
    // Everything the decision needs is asked for at once, and the filter is
    // written when the last answer is in: one look at the file, with no
    // later question whose answer could come after mpv has moved on. The
    // file may have filters of its own already (a container's crop, set
    // before it opened: LocalStreams.cpp), and the picture's shape is
    // mpv's own (`video-params`: the container's pixel shape and crop mark
    // on top of the decoder's).
    struct Answers {
        QVariant dolbyVision, filters, videoParams, videoCrop;
        int waiting = 4;
    };
    const auto answers = std::make_shared<Answers>();
    const auto decide = [this, stillThisFile, decoderParams, answers] {
        if (--answers->waiting > 0 || !stillThisFile())
            return;
        const QString filter = playback::untaggedHdr10Filter(decoderParams, answers->dolbyVision.isValid());
        if (filter.isEmpty())
            return;
        // Before the first frame mpv gives only a size here: the decoder's
        // report is then the best there is.
        QVariantMap shapeParams = answers->videoParams.toMap();
        if (!shapeParams.contains(QStringLiteral("dw")))
            shapeParams = decoderParams;
        QVariantList filters = answers->filters.toList();
        // The colours go after the file's own filters, so they see the frame
        // as cut, and state the shape shown (playback::untaggedHdr10Shape()).
        const QString withShape =
            filter + playback::untaggedHdr10Shape(shapeParams, filters, answers->videoCrop.toString());
        emit q->logMessage(QStringLiteral("info"),
                           QStringLiteral("[player] colours: HDR10 data but no colour tags; shown as HDR10 (%1)")
                               .arg(withShape));
        // For this file only: mpv applies the file-local option at once,
        // puts the filter list back when the file ends, and refuses the
        // write when no file is playing, so the filter never outlives it.
        // Before the flat VR view, if any: the colours of the frames it
        // is made from (VrView.h), whose shape the decoder's report gives.
        const auto vr = std::find_if(filters.begin(), filters.end(), vrview::isFlatViewEntry);
        filters.insert(vr, playback::mpvFilterEntry(withShape));
        q->setMpvProperty(QStringLiteral("file-local-options/vf"), filters);
    };
    const auto keep = [answers, decide](QVariant Answers::*slot) {
        return [answers, decide, slot](const QVariant &value) {
            (*answers).*slot = value;
            decide();
        };
    };
    q->readMpvProperty(QStringLiteral("current-tracks/video/dolby-vision-profile"), q, keep(&Answers::dolbyVision));
    q->readMpvProperty(QStringLiteral("vf"), q, keep(&Answers::filters));
    q->readMpvProperty(QStringLiteral("video-params"), q, keep(&Answers::videoParams));
    q->readMpvProperty(QStringLiteral("video-crop"), q, keep(&Answers::videoCrop));
}

void MpvPlayer::Private::readVrView()
{
    // The filters it opened with (LocalStreams.cpp): the flat view's entry
    // among them, if any. mpv answers after it has set them, as it does
    // before the file loads.
    const quint64 generation = m_fileGeneration, asks = m_vrAsks;
    // Drawn by mpv's renderer, it is among the shader's parameters, set
    // only where it is (LocalStreams.cpp, applyPicture()). Not asked of
    // vrshader::usedBy(): its reads would wait here, on the window's
    // thread, for mpv's core, busy starting the file.
    // Where the renderer has refused the shader, this file may still have
    // opened with it, a moment before that was known.
    if (vrshader::rendererHasIt() || vrshader::refused()) {
        q->readMpvProperty(QStringLiteral("glsl-shader-opts"), q, [this, generation, asks](const QVariant &value) {
            const vrview::Layout layout = vrshader::layoutOf(value.toMap());
            if (generation != m_fileGeneration || asks != m_vrAsks || !layout.isVr())
                return;
            m_vrShaderLayout = layout;
            m_vrLook = {};
            setVrLayout(layout);
            emit q->logMessage(QStringLiteral("info"),
                               QStringLiteral("[player] VR: the file opened in its flat view (%1), drawn by the renderer")
                                   .arg(vrview::describe(m_vrLayout)));
            leaveVrShader();
        });
    }
    q->readMpvProperty(QStringLiteral("vf"), q, [this, generation, asks](const QVariant &value) {
        // Another file since, or setVrView() asked meanwhile: its ask
        // stands.
        if (generation != m_fileGeneration || asks != m_vrAsks)
            return;
        const QVariantList filters = value.toList();
        const auto entry = std::find_if(filters.begin(), filters.end(), vrview::isFlatViewEntry);
        if (entry == filters.end())
            return;
        m_vrEntry = entry->toMap();
        m_vrLook = vrview::lookOfFilters(filters);
        setVrLayout(vrview::layoutOfFilters(filters));
        emit q->logMessage(QStringLiteral("info"), QStringLiteral("[player] VR: the file opened in its flat view (%1)")
                                                       .arg(vrview::describe(m_vrLayout)));
    });
}

void MpvPlayer::Private::setVrLayout(const vrview::Layout &layout)
{
    if (layout == m_vrLayout)
        return;
    const bool wasOn = m_vrLayout.isVr();
    m_vrLayout = layout;
    if (wasOn != layout.isVr())
        emit q->vrViewChanged(layout.isVr());
}

bool MpvPlayer::Private::setVrView(bool on, const vrview::Layout &as)
{
    // Until this file's first picture shows, the sizes known are the last
    // file's: a view made from them would be of its shape, and stay so.
    if (!m_fileWasLoaded || m_starting || !m_videoSizeSettled || !m_videoFrameSize.isValid() || !m_videoSize.isValid())
        return false;
    const vrview::Layout corrected = on ? std::exchange(m_vrCorrected, {}) : vrview::Layout();
    if (on == q->isVrViewOn() && !corrected.isVr())
        return true;
    if (corrected.isVr()) {
        m_vrEntry.clear();
        m_vrShaderLayout = {};
    }
    if (on && m_vrEntry.isEmpty() && !m_vrShaderLayout.isVr()) {
        // Not VR as it opened: the frames shown now are what the view is
        // made from.
        const QSize frame = corrected.isVr() ? m_vrCorrectedFrame : m_videoFrameSize;
        const vrview::Layout layout = corrected.isVr() ? corrected
                                      : as.isVr()      ? as
                                                       : vrview::forFlatView(m_currentFile, frame);
        if (vrshader::knows(layout.projection) && vrshader::usedBy(m_mpv))
            m_vrShaderLayout = layout;
        else
            m_vrEntry = vrview::filterEntryFor(layout, frame);
        if (m_vrEntry.isEmpty() && !m_vrShaderLayout.isVr())
            return false;
        m_vrFrame = frame;
    }
    // Straight ahead each time it comes on: V off and on again is the way
    // back from a view turned round (turnVrView()).
    if (on)
        m_vrLook = {};
    if (on && !m_vrEntry.isEmpty())
        m_vrEntry = vrview::entryLooking(m_vrEntry, m_vrLook);
    ++m_vrAsks;
    // The Fit button's trim was of the other picture, and video-crop is the
    // view's now: off, as for another file (PictureTrim forgets it too).
    const bool wasTrimmed = m_pictureTrimmed;
    forgetPictureTrim();
    m_pictureTrimValue.clear();
    if (m_vrShaderLayout.isVr()) {
        // The shader needs the whole frame, and sets no video-crop of its
        // own. (A trim is only ever made where the container names no crop,
        // so what is taken off here is the trim: setPictureTrim().)
        if (wasTrimmed)
            q->setMpvProperty(QStringLiteral("file-local-options/video-crop"), QString());
        setVrLayout(on ? m_vrShaderLayout : vrview::Layout());
        emit q->logMessage(QStringLiteral("info"),
                           on ? QStringLiteral("[player] VR: flat view on (%1), drawn by the renderer")
                                    .arg(vrview::describe(m_vrLayout))
                              : QStringLiteral("[player] VR: flat view off, shown as stored"));
        writeVrShader(on);
        return true;
    }
    writeVrFilterView(on, corrected.isVr());
    return true;
}

void MpvPlayer::Private::writeVrFilterView(bool on, bool another)
{
    setVrLayout(on ? vrview::layoutOfFilters({m_vrEntry}) : vrview::Layout());
    // Written to the filters as mpv has them then (an HDR10 file's colours
    // may have joined them), for this file alone: mpv puts them back as it
    // ends. mpv makes the new picture at once, paused too (it shows the
    // frame again), and says its size. The filters work on frames in
    // memory: a decoder on the graphics chip copies them back for it
    // (playback::copyBackHwdec(), as LocalStreams.cpp does).
    const quint64 generation = m_fileGeneration, asks = m_vrAsks;
    struct Answers {
        QVariant filters, hwdec;
        int waiting = 2;
    };
    const auto answers = std::make_shared<Answers>();
    const auto write = [this, generation, asks, on, answers, another] {
        // Not once the next file is asked for: mpv would take the write
        // as that file's, which starts with its own view (or none).
        if (--answers->waiting > 0 || generation != m_fileGeneration || asks != m_vrAsks || m_starting)
            return;
        QVariantList filters = answers->filters.toList();
        filters.removeIf(vrview::isFlatViewEntry);
        if (on) {
            // (A list in newer mpv, one text in older. Read as a text, a list
            // is empty: the frames stayed on the graphics chip, FFmpeg's
            // filter takes none from there, and mpv switched it off.)
            const QString hwdec = answers->hwdec.toStringList().join(QLatin1Char(','));
            const QString copyBack = playback::copyBackHwdec(hwdec);
            if (!hwdec.isEmpty() && copyBack != hwdec) {
                keepReadPlace();   // before mpv goes again for it; writeVrFilters() may come too late
                q->setMpvProperty(QStringLiteral("file-local-options/hwdec"), copyBack);
            }
            filters.append(m_vrEntry);
        }
        // The view shown whole; off, as the file opened: its container's
        // crop's frames whole, or none (ContainerCrop.h).
        const QString videoCrop =
            on ? vrview::videoCropForFilters(filters) : containercrop::videoCropForFilters(filters);
        emit q->logMessage(QStringLiteral("info"),
                           on ? QStringLiteral("[player] VR: flat view on (%1)").arg(vrview::describe(m_vrLayout))
                              : QStringLiteral("[player] VR: flat view off, shown as stored"));
        // mpv cuts the picture showing to a new video-crop at once, and the
        // filters' next one comes up to half a second later on a slow
        // computer. So a view that takes another's place has none, if its
        // container names no crop to keep off it: never a corner of either.
        const bool uncut = another && containercrop::videoCropForFilters(filters).isEmpty();
        if (uncut)
            q->setMpvProperty(QStringLiteral("file-local-options/video-crop"), QString());
        writeVrFilters(filters);
        if (!uncut)
            q->setMpvProperty(QStringLiteral("file-local-options/video-crop"), videoCrop);
        // After the filter, so the picture keeps its shape between the two.
        if (std::exchange(m_vrShaderLeft, false))
            writeVrShader(false);
    };
    q->readMpvProperty(QStringLiteral("vf"), q, [answers, write](const QVariant &v) {
        answers->filters = v;
        write();
    });
    q->readMpvProperty(QStringLiteral("hwdec"), q, [answers, write](const QVariant &v) {
        answers->hwdec = v;
        write();
    });
}

void MpvPlayer::Private::readRendererLine(const char *prefix, const char *text)
{
    if (vrshader::refused() || !vrshader::saysItWontDraw(prefix, text))
        return;
    vrshader::setRefused();
    emit q->logMessage(QStringLiteral("warn"),
                       QStringLiteral("[player] VR: the graphics chip refused to draw the flat view; "
                                      "the processor makes it from now on"));
    leaveVrShader();
}

void MpvPlayer::Private::leaveVrShader()
{
    // A file that is just opening says its frames' size a little later,
    // and comes here again then.
    if (!vrshader::refused() || !m_vrShaderLayout.isVr() || m_starting || !m_videoSizeSettled
        || !m_videoFrameSize.isValid())
        return;
    m_vrFrame = m_videoFrameSize;
    m_vrEntry = vrview::filterEntryFor(std::exchange(m_vrShaderLayout, {}), m_vrFrame, m_vrLook);
    if (!q->isVrViewOn())
        return;   // V makes it with the filter
    m_vrShaderLeft = true;
    ++m_vrAsks;
    forgetPictureTrim();   // as in setVrView()
    m_pictureTrimValue.clear();
    writeVrFilterView(true);
}

bool MpvPlayer::setVrView(bool on, const vrview::Layout &as)
{
    if (as.isVr() && on == isVrViewOn())
        return d->correctVrView(as);
    return d->setVrView(on, as);
}

bool MpvPlayer::Private::correctVrView(const vrview::Layout &as)
{
    m_vrCorrected = as;
    // (If the view's filter draws it, m_videoFrameSize is the view's.)
    m_vrCorrectedFrame = m_vrFrame.isValid()                                   ? m_vrFrame
                         : m_vrEntry.isEmpty() || q->storedFrameSize().isEmpty() ? m_videoFrameSize
                                                                               : q->storedFrameSize();
    return q->isVrViewOn() && q->vrLook() == vrview::Look() && setVrView(true, as);
}

void MpvPlayer::Private::writeVrShader(bool on)
{
    // For this file alone: mpv puts them back as it ends. The parameters
    // first, so the view is never drawn with another's.
    if (on) {
        q->setMpvProperty(QStringLiteral("file-local-options/glsl-shader-opts"),
                          vrshader::options(m_vrLayout, m_videoFrameSize, m_vrLook));
        q->setMpvProperty(QStringLiteral("file-local-options/glsl-shaders"), QStringList{vrshader::file()});
        q->setMpvProperty(QStringLiteral("file-local-options/video-aspect-override"), vrshader::aspect());
    } else {
        q->setMpvProperty(QStringLiteral("file-local-options/glsl-shaders"), QStringList());
        q->setMpvProperty(QStringLiteral("file-local-options/video-aspect-override"), QStringLiteral("-1"));
    }
}

bool MpvPlayer::turnVrView(double right, double up)
{
    if (!d->lookVrView(vrview::turned(d->m_vrLayout, d->m_vrLook, right, up)))
        return false;
    if (d->m_vrShaderLayout.isVr())   // the filter's write says so itself
        emit logMessage(QStringLiteral("info"),
                        QStringLiteral("[player] VR: the flat view looks %1").arg(vrview::describe(d->m_vrLook)));
    return true;
}

bool MpvPlayer::dragVrView(const QPointF &from, const QPointF &to, const QSizeF &area)
{
    return d->lookVrView(vrview::dragged(d->m_vrLayout, d->m_vrLook, from, to, area));
}

void MpvPlayer::Private::writeVrLook()
{
    // One write on its way at a time: a mouse can move a thousand times a
    // second, and each write has mpv draw again. The last look always goes.
    if (m_vrTurnAsked)
        return;
    m_vrTurnAsked = true;
    const vrview::Look written = m_vrLook;
    const quint64 generation = m_fileGeneration;
    q->setMpvProperty(QStringLiteral("file-local-options/glsl-shader-opts"),
                      vrshader::options(m_vrLayout, m_videoFrameSize, written));
    // Answered after the write, in turn.
    q->readMpvProperty(QStringLiteral("glsl-shader-opts"), q, [this, generation, written](const QVariant &) {
        m_vrTurnAsked = false;
        if (generation == m_fileGeneration && !m_starting && q->isVrViewOn() && m_vrShaderLayout.isVr()
            && m_vrLook != written)
            writeVrLook();
    });
}

bool MpvPlayer::Private::lookVrView(const vrview::Look &look)
{
    const bool byShader = m_vrShaderLayout.isVr();
    if (!q->isVrViewOn() || (!byShader && m_vrEntry.isEmpty()) || (byShader && !m_videoFrameSize.isValid()))
        return false;
    if (look == m_vrLook)
        return false;
    m_vrLook = look;
    if (byShader) {
        // Two numbers of the shader's: the next drawing has them. They go
        // with the view's size, made from the frames' (writeVrLook()): once
        // that is this file's, as its first picture shows.
        if (!m_starting && m_videoSizeSettled)
            writeVrLook();
        return true;
    }
    m_vrEntry = vrview::entryLooking(m_vrEntry, look);
    // Written to the filters as mpv has them then, for this file alone, as
    // setVrView() writes them; mpv shows the new view at once, paused too.
    // One write on its way at a time: a turn asked meanwhile goes with it,
    // as m_vrEntry is when mpv answers. Each write makes v360 build its
    // tables again (about half a second for an 8K VR180: docs/vr.md), and
    // mpv answers no read while it does, so a quick run of turns makes one
    // or two of them, not one each.
    if (m_vrTurnAsked)
        return true;
    m_vrTurnAsked = true;
    const quint64 generation = m_fileGeneration;
    q->readMpvProperty(QStringLiteral("vf"), q, [this, generation](const QVariant &value) {
        m_vrTurnAsked = false;
        // Another file since or asked for (mpv would take the write as its
        // own), or the view off: nothing to turn. On, but not among the
        // filters yet: setVrView()'s write, still to come, writes it as it
        // is then.
        if (generation != m_fileGeneration || m_starting || !q->isVrViewOn())
            return;
        QVariantList filters = value.toList();
        const auto entry = std::find_if(filters.begin(), filters.end(), vrview::isFlatViewEntry);
        if (entry == filters.end() || *entry == QVariant(m_vrEntry))
            return;
        *entry = m_vrEntry;
        emit q->logMessage(QStringLiteral("info"),
                           QStringLiteral("[player] VR: the flat view looks %1").arg(vrview::describe(m_vrLook)));
        writeVrFilters(filters);
    });
    return true;
}

void MpvPlayer::Private::writeVrFilters(const QVariantList &filters)
{
    keepReadPlace();
    q->setMpvProperty(QStringLiteral("file-local-options/vf"), filters);
    // mpv makes a new filter for each entry that changed (a turned view is
    // a new v360) and frees the one it replaces or takes away, with what it
    // held (filters/f_output_chain.c, in mpv 0.37 and in the Windows and
    // Mac builds' mpv alike). A new v360 takes the decoder's next output at
    // once, before anything asks for it: a frame, which playing skips, or,
    // once the decoder has sent all the file's frames, the file's end. A
    // second write before the player asks again frees that end, and the
    // file stands still for good, "playing": it never ends or goes on to
    // the next, and shows what it showed then (the flat view after V had
    // turned it off: tst_window_size's flatVrViewFitsAndVTurnsItOff on
    // GitHub's Linux check, 21 December 2026; tst_player's
    // aTurnedViewStillEnds). Paused, or with the next frame half a second
    // or more away, mpv shows the frame again itself, with a seek that
    // starts the decoder over (mp_force_video_refresh()); playing, it waits
    // for the next frame, which never comes. So that seek here, once mpv
    // has read the file to its end: its decoder can send the end only
    // after. Asked after the write: an end not read by then was not sent
    // before it. Whether mpv was paused is asked of mpv too, after the
    // write and in turn with it: the window's own pause (m_paused) is what
    // mpv last reported, later than it answers a read (mpv sends a
    // change only once nothing else waits: player/client.c), so just
    // after a press of play it can still say paused while mpv plays.
    // So too with a seek that mpv had run before the write, and that finds
    // nothing to play where it goes: its disk just stopped, say. The file's
    // end is then the first thing the filters get, the one replaced or taken
    // away can hold it, and the seek never lands: V and a skip at once, as
    // the disk stopped, and the film stood at the skip's place for good,
    // with no word of the disk, the next one never starting (tst_vanished_files
    // aDiskThatStopsForAMomentDoesNotEndTheFilm, now and then on a busy
    // computer, 31 December 2026). mpv is asked for that seek again, as it
    // was sent. One it runs after the write starts the new filters over, and
    // loses nothing. (Paused, mpv makes the running seek again itself.)
    const quint64 generation = m_fileGeneration;
    const auto paused = std::make_shared<bool>(false);
    q->readMpvProperty(QStringLiteral("pause"), q, [paused](const QVariant &value) { *paused = value.toBool(); });
    q->readMpvProperty(QStringLiteral("demuxer-cache-state"), q, [this, generation, paused](const QVariant &state) {
        if (generation != m_fileGeneration || m_starting || *paused
            || !state.toMap().value(QStringLiteral("eof")).toBool())
            return;
        if (m_seeking)
            seekAgainAsSent("its filters changed as mpv made the seek");
        else
            showFrameAgain();
    });
}

void MpvPlayer::Private::noteStoredFrame(const QVariantMap &decoderParams, quint64 generation)
{
    const QSize stored(decoderParams.value(QStringLiteral("w")).toInt(), decoderParams.value(QStringLiteral("h")).toInt());
    // None (the decoder between two setups) changes nothing: what it had
    // stays the file's.
    if (stored.isEmpty() || generation != m_fileGeneration || q->storedFrameSize() == stored)
        return;
    m_storedFrameSize = stored;
    m_storedFrameFile = generation;
    emit q->storedFrameSizeKnown();
}

void MpvPlayer::Private::readStoredFrame()
{
    // mpv reports video-dec-params only when it changes: a file whose
    // frames are the last one's size gets no report. So it is read once the
    // file's picture has settled, without waiting, and again shortly while
    // the decoder has none to give.
    if (!q->storedFrameSize().isEmpty())
        return;
    const quint64 generation = m_fileGeneration;
    q->readMpvProperty(QStringLiteral("video-dec-params"), q, [this, generation](const QVariant &value) {
        if (generation != m_fileGeneration)
            return;
        noteStoredFrame(value.toMap(), generation);
        if (q->storedFrameSize().isEmpty() && ++m_storedFrameReads < kVideoParamsReads)
            QTimer::singleShot(kVideoParamsRetryMs, q, [this, generation] {
                if (generation == m_fileGeneration)
                    readStoredFrame();
            });
    });
}

bool MpvPlayer::Private::isCoverUnread() const
{
    return m_videoTrack == VideoTrack::Still && q->storedFrameSize().isEmpty();
}

void MpvPlayer::Private::readVideoParams()
{
    // First what the decoder gave, for a cover (or where mpv hasn't said yet
    // whether it is one): a damaged or empty one gives no picture, and mpv's
    // video output then stays as the last film left it, and says that film's
    // size of this song.
    if (m_videoTrack.value_or(VideoTrack::Still) == VideoTrack::Still && q->storedFrameSize().isEmpty()) {
        q->readMpvProperty(QStringLiteral("video-dec-params"), q, [this, generation = m_fileGeneration](const QVariant &value) {
            noteStoredFrame(value.toMap(), generation);
        });
    }
    // Without blocking, like the length: the reply settles the size.
    mpv_get_property_async(m_mpv, kVideoParamsReplyTag | m_fileGeneration, "video-out-params", MPV_FORMAT_NODE);
}

void MpvPlayer::Private::applyVideoParams(const mpv_node *params)
{
    // mpv's video-out-params: the picture as the video output shows it.
    QSize size;
    int sourceHeight = 0;
    QSize frame;
    QRect crop;
    if (params) {
        const QVariantMap p = nodeToVariant(params).toMap();
        int w = p.value(QStringLiteral("dw")).toInt();
        int h = p.value(QStringLiteral("dh")).toInt();
        int storedW = p.value(QStringLiteral("w")).toInt();
        int storedH = p.value(QStringLiteral("h")).toInt();
        if (storedW > 0 && storedH > 0) {
            frame = QSize(storedW, storedH);
            // mpv says crop-x... only when it crops (a crop in the file,
            // or video-crop): else all of the frame shows.
            crop = QRect(QPoint(0, 0), frame);
            const QVariant cw = p.value(QStringLiteral("crop-w"));
            const QVariant ch = p.value(QStringLiteral("crop-h"));
            if (cw.isValid() && ch.isValid() && cw.toInt() > 0 && ch.toInt() > 0)
                crop = QRect(p.value(QStringLiteral("crop-x")).toInt(), p.value(QStringLiteral("crop-y")).toInt(),
                             cw.toInt(), ch.toInt());
        }
        const int rotate = p.value(QStringLiteral("rotate")).toInt();
        if (((rotate % 180) + 180) % 180 == 90) {
            std::swap(w, h);
            std::swap(storedW, storedH);
        }
        if (w > 0 && h > 0) {
            size = QSize(w, h);
            sourceHeight = std::max(storedH, 0);
        }
    }
    m_videoSourceHeight = sourceHeight;   // before the signal, so it is current
    m_videoFrameSize = size.isValid() ? frame : QSize();
    m_videoCrop = size.isValid() ? crop : QRect();
    updateVideoSize(size);
}

bool MpvPlayer::setPictureTrim(const QRect &crop)
{
    // mpv's video-crop: "WxH+X+Y" in the frame's pixels; empty is none, so
    // a crop of the file's own applies again.
    const QString value = crop.isValid()
                              ? QStringLiteral("%1x%2+%3+%4").arg(crop.width()).arg(crop.height()).arg(crop.x()).arg(crop.y())
                              : QString();
    if (value.isEmpty() && !d->m_pictureTrimmed)
        return true;
    // A crop set for the file as it opened (its container's) stays: the
    // trim would take its place, and taken off, leave the file uncropped.
    if (!value.isEmpty() && !d->m_pictureTrimmed && isVideoCropSetForFile())
        return false;
    d->m_pictureTrimmed = !value.isEmpty();
    if (d->m_pictureTrimmed)
        d->m_pictureTrimValue = value;
    // For this file alone, as everything that shapes its picture is: mpv
    // takes it off as the file ends, whatever came between (docs/sizing.md,
    // "Bars inside the picture").
    setMpvProperty(QStringLiteral("file-local-options/video-crop"), value);
    d->m_pictureTrimAsked = crop.isValid() ? crop : QRect();
    d->m_pictureTrimFile = d->m_fileGeneration;
    d->m_pictureTrimChecked = 0;
    d->m_pictureTrimCheck->start();
    return true;
}

void MpvPlayer::Private::forgetPictureTrim()
{
    m_pictureTrimmed = false;
    m_pictureTrimAsked = QRect();
    m_pictureTrimCheck->stop();
}

void MpvPlayer::Private::checkPictureTrim()
{
    // mpv applies a new video-crop to the picture showing, paused too, by
    // showing that frame again; but it takes the crop from its video
    // output's copy of its settings, which that output's thread updates by
    // itself. When that thread is late (a busy computer), the frame is shown
    // again with the crop before, and stays so while paused: no other
    // showing comes (mpv 0.37; seen about once in 40 changes on two busy
    // cores). So see what mpv shows, and while paused show the frame again,
    // as mpv itself does: an exact seek to where it is.
    if (m_fileGeneration != m_pictureTrimFile || !m_videoFrameSize.isValid() || m_starting)
        return;   // another file, or no picture
    const QRect wanted = m_pictureTrimAsked.isValid() ? m_pictureTrimAsked : QRect(QPoint(0, 0), m_videoFrameSize);
    if (m_videoCrop == wanted)
        return;
    if (++m_pictureTrimChecked > kPictureTrimChecks) {
        qWarning("mpv shows %dx%d+%d+%d of the frames, not the %dx%d+%d+%d asked for", m_videoCrop.width(),
                 m_videoCrop.height(), m_videoCrop.x(), m_videoCrop.y(), wanted.width(), wanted.height(), wanted.x(),
                 wanted.y());
        return;
    }
    // Playing, the next frames take the new crop; a seek shows a new frame.
    if (m_paused && !m_seeking) {
        qInfo("mpv shows %dx%d+%d+%d of the frames, not the %dx%d+%d+%d asked for: showing the frame again",
              m_videoCrop.width(), m_videoCrop.height(), m_videoCrop.x(), m_videoCrop.y(), wanted.width(),
              wanted.height(), wanted.x(), wanted.y());
        showFrameAgain();
    }
    m_pictureTrimCheck->start();
}

void MpvPlayer::Private::showFrameAgain()
{
    m_ownSeekWatch = false;    // the player's seek, not mpv's own (checkOwnSeek())
    growingmkv::wake(m_mpv);   // as for any seek (sendSeek())
    q->mpvCommand({QStringLiteral("seek"), QStringLiteral("0"), QStringLiteral("relative+exact")});
}

void MpvPlayer::Private::updateVideoSize(const QSize &size)
{
    if (size.isValid())
        m_fileHadVideo = true;
    if (size == m_videoSize)
        return;
    m_videoSize = size;
    emit q->videoSizeChanged(size);
}
