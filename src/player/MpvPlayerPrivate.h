#pragma once

#include "player/MpvPlayer.h"

#include "player/EndPlace.h"
#include "player/MediaLength.h"
#include "player/PlaybackPolicy.h"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QVariant>

#include <atomic>
#include <map>
#include <utility>

class QTimer;
struct mpv_event;
struct mpv_node;
namespace localstreams { class OnLoad; }

/// MpvPlayer's private part: its state, and the steps its own functions and
/// mpv's events take. Only MpvPlayer.cpp includes this, so a change here
/// compiles that file again and no other; MpvPlayer.h, which most of the
/// app and the longest tests include, changes only with what they can use.
///
/// Not a QObject: signals, timers and the answers that threads and mpv send
/// back belong to the player itself, `q`.
class MpvPlayer::Private
{
public:
    Private(MpvPlayer *player, Mode mode);
    ~Private();
    Private(const Private &) = delete;
    Private &operator=(const Private &) = delete;

    /// The player. Its functions work through `d`, so the constructor and
    /// destructor here, which run while it has none, call none of them.
    MpvPlayer *const q;

    /// The engine (mpv's core, with the app's streams and watches on it), in
    /// two steps: made, with the options it has from its start, and started.
    void makeEngine();
    void startEngine();
    void makeTimers();
    /// A file asked for, or a stop, and mpv still holds the file before it:
    /// a read that its disk never answers keeps mpv from closing it, and so
    /// from starting another (DiskHangs.h). That engine is left to close by
    /// itself, once the disk answers, and a new one, set as it was, plays
    /// what was asked for. For the player and the window it is as if mpv had
    /// let go of the file now. Only an engine that answers is left (mpv does,
    /// as it waits), as its picture can't be let go of otherwise.
    void leaveStuckEngine();
    void lookWhetherLetGo(int afterMs);
    void stopLetGo();
    /// The loadfile of `path`, the load() with this number.
    void sendLoad(quint64 token, const QString &path);

    // The player's functions of the same names, whose steps are nearly all
    // on the state here: it only calls them.
    bool preload(const QString &path);
    void load(const QString &path);
    void seekTo(double seconds, bool exact);
    bool setVrView(bool on, const vrview::Layout &as);
    /// The player's setVrView() with a layout, asked for the view as it is
    /// (on, or off) already: the file is laid out as `as` after all
    /// (VrFinder::decided()). mpv goes from the one view to the other in one
    /// step. One that the viewer has turned stays as it is, and one that is
    /// off stays off: then it is so when it next comes on. True if it changed
    /// what shows. (Said here, as a word more in MpvPlayer.h compiles most of
    /// the app and the long tests again.)
    bool correctVrView(const vrview::Layout &as);

    void onWakeup();
    /// A seek's landing, and mpv's first word of its time after it, are
    /// handled by what mpv says at that moment (timeNow()). Read there, the
    /// window stood still until mpv answered, up to 0.2 s in a 4K film. So
    /// mpv is asked first: true if `event`, mpv's last, is such a one, and
    /// waits, with all events after it, for the answer (onWakeup() then).
    /// Any seek or file asked for meanwhile finds the player as if mpv's
    /// event had come later.
    bool readAheadFor(const mpv_event &event);
    /// mpv's time, whether it is at the file's end, and the like: as read
    /// for the event being handled (readAheadFor()), else read now, waiting
    /// for mpv.
    std::optional<double> timeNow() const;
    bool endReachedNow() const;
    std::optional<double> numberNow(std::optional<double> endplace::Readings::*answer, const char *name) const;
    void handleEvent(const mpv_event &event);
    // preload(): which events belong to a file thrown away unseen.
    bool swallowDroppedPreload(const mpv_event &event);
    void releaseEvents();
    void endPreloadHold(bool keepFile);
    void endDroppedPreload();
    void observeProperties();
    void unobserveProperties();
    QString targetForMpv(const QString &path) const;
    void handlePropertyChange(const mpv_event &event);
    /// mpv's eof-reached is now `reached`, as it says or as read
    /// (lookForAnEndNotSaid()).
    void applyEndReached(bool reached);
    /// At an end mpv says: true, and said (ReadStops::stopped()), if the
    /// file's disk stopped giving its data there, or may have.
    bool saysDiskStopped();
    /// The file, whose length is `length`, is cut short, and ended for that
    /// at `endedAt`.
    bool endedEarly(double endedAt, double length) const;
    /// fileIncomplete(), at an end that is held (setHoldAtEnd()), if so.
    void sayIfCutShort();
    /// Playing again, or a hold on the file's end let go: whether mpv
    /// reached that end meanwhile, which it doesn't say on its own, or not
    /// again (applyEndReached()).
    void lookForAnEndNotSaid();
    /// At an end that is held (setHoldAtEnd()): if mpv decoded no picture
    /// and no sound of the file, lets go of it, so that mpv ends it, and
    /// says that it failed.
    void endIfNothingPlayed();
    /// The file is held at its end with nothing of it played. True if its
    /// disk may have stopped before that: then ReadStops is told.
    bool saysDiskStoppedAsItOpened();
    void letGoAsFailed();
    /// mpv takes a song's cover for a picture played: a song whose sound it
    /// can't decode (a kind of TAK that FFmpeg doesn't know) ends as if
    /// played to its end, at once. Whether a file that has ended may be one:
    /// neither did its time run nor did mpv say that it had sound of it
    /// (`place`). A song of a moment can look so too, so this asks for a
    /// look (lookOnceMore()), and says nothing yet.
    bool mayHavePlayedNothing(const QString &path, const std::optional<endplace::Place> &place) const;
    /// Opens `path` in a player of its own, unheard and without its cover,
    /// for which mpv says itself whether there is anything in it to play.
    enum class Found {
        MayPlay,     ///< or no answer within kLookOnceMoreMs
        Nothing,
        DiskFails,   ///< it couldn't be read, or is gone
    };
    void lookOnceMore(const QString &path, std::function<void(Found)> looked);
    /// The list's last file is at its end, held there, and may have played
    /// nothing: true while that is looked at. Then its end is said
    /// (applyEndReached()), or it is let go of, to end as failed.
    bool looksIfAnythingPlayed();
    void updateVideoSize(const QSize &size);
    void applyVideoParams(const mpv_node *params);
    void checkUntaggedHdr(const QVariantMap &decoderParams);
    /// The flat VR view the file opened with (its filters, as it loaded).
    void readVrView();
    void setVrLayout(const vrview::Layout &layout);
    /// The flat view set to `m_vrLayout`, or off, in mpv's renderer
    /// (VrShader.h), for the file playing now.
    void writeVrShader(bool on);
    /// The flat view on or off by its filter, m_vrEntry (setVrView(),
    /// leaveVrShader()).
    /// `another`: in place of a view that shows now (correctVrView()).
    void writeVrFilterView(bool on, bool another = false);
    /// Before the filters or the decoder change, and mpv goes again to where
    /// it is: how far it has read the file (ReadStops::filtersChange()).
    void keepReadPlace();
    /// A line of mpv's log: if it says that the renderer won't draw the
    /// flat view (vrshader::saysItWontDraw()), the filter does from here on.
    void readRendererLine(const char *prefix, const char *text);
    /// The renderer won't draw the flat view, and this file has it from
    /// there: its filter takes over, looking the same way. Not before the
    /// file's frame size is known, which the filter is made from.
    void leaveVrShader();
    /// The flat view looks `look` from now on.
    bool lookVrView(const vrview::Look &look);
    /// m_vrLook, to the renderer's shader.
    void writeVrLook();
    /// The flat view's filters, to mpv's for this file (setVrView(),
    /// lookVrView()), with the file's end kept where mpv may lose it with
    /// the filter it replaces.
    void writeVrFilters(const QVariantList &filters);
    void readVideoParams();
    /// The file playing now is a song with a cover, of which mpv's decoder
    /// has given no picture (yet, or ever: a damaged one).
    bool isCoverUnread() const;
    void readStoredFrame();
    void noteStoredFrame(const QVariantMap &decoderParams, quint64 generation);
    void checkPictureTrim();
    /// The file it was set for ends, or shows another picture: no trim of
    /// the player's is in force any more. Writes nothing to mpv.
    void forgetPictureTrim();
    /// The frame shown now again, as mpv shows it after a change of its
    /// settings while paused: an exact seek to where it is.
    void showFrameAgain();
    /// What describeLoadError() needs to know of a local file, from the disk.
    struct FileLook
    {
        bool asked = false;   // false: a link, nothing on a disk was asked
        bool exists = false;
        bool isFile = false;
        bool readable = false;
        qint64 size = -1;
        medialength::Mp4Index mp4Index = medialength::Mp4Index::NotMp4;
        bool copyProtected = false;   // containercrop::Header::copyProtected
        bool diskFails = false;       // the disk gives an error where it is read
    };
    /// Looks at `path` on the disk (any thread): one question, which on a
    /// network share that has dropped can wait for the network timeout.
    static FileLook lookAtFile(const QString &path);
    static QString describeLoadError(const QString &path, int mpvError, const FileLook &look);
    /// A file that failed, while the disk is asked why (failLoad()).
    struct Failure
    {
        QString path;
        int error = 0;
        bool ofNewest = false;   // of the file asked for last, not one before it
        quint64 loads = 0;       // m_nextLoadToken then
        quint64 stops = 0;       // m_stops then
        quint64 ofLoad = 0;      // the load() it came of, or one before it (any earlier one)
    };
    /// As things stand now.
    Failure failureOf(const QString &path, int error) const;
    /// `path` failed with mpv's `error`: reports it with loadFailed() and
    /// endOfFile(), once a look at the file, on a thread of its own, has
    /// said why (finishFailure()).
    void failLoad(const Failure &failure);
    void failLoad(const QString &path, int error) { failLoad(failureOf(path, error)); }
    void finishFailure(const Failure &failure, const FileLook &look);
    void onHwdecCurrent(const QString &hwdec);
    void startSeek(double target, bool exact);
    /// mpv holds the file at its end now (its eof-reached, read at once).
    bool mpvHoldsTheEnd() const;
    /// Has mpv's hr-seek-demuxer-offset be m_demuxerOffset, for the seeks
    /// sent from now on. Queued, and the window doesn't wait: mpv runs all
    /// that is queued before it makes a seek it has taken, also one sent
    /// ahead of the queue (sendSeekAfterADrop()), so the offset is there for
    /// the very next one (mp_dispatch_queue_process() in mpv's dispatch.c).
    void tellDemuxerOffset();
    double placeInASongWithACover(double time, double place) const;
    void checkLength();
    void applyFileSize(qint64 bytes);
    /// The length mpv reports for the file playing (0: not known).
    void applyDuration(double seconds);
    /// A seek past the length the player knows (seekTo()): the length mpv
    /// has read, once it has read the whole file, where the length is
    /// mpv's own and the file loaded is the one asked for. mpv tells a
    /// length that grows as it reads the file (one read straight through,
    /// as a chained Ogg recording is, LocalStreams.h) a moment late, and
    /// the player hears it later still.
    void readLengthNow();
    /// The same without waiting, for a seek to `seconds`, the `ask`th
    /// (m_lengthAsk): made again if mpv answers with a longer length before
    /// another seek is asked for.
    void askLengthForSeek(double seconds, bool exact, quint64 ask);
    bool lengthIsMpvs() const;
    /// The length by mpv's demuxer-cache-state.
    void applyReadLength(const QVariantMap &cache);
    /// A seek to `seconds`, past the length the player knows, in a file
    /// mpv reads straight through (readsStraightThrough()) and hasn't read
    /// that far yet: true if it is to wait until mpv has (seekTo()). The
    /// length is then how far mpv has read.
    bool seekWaitsForReading(double seconds);
    /// A seek sent to mpv is running, not one waiting to be sent (for mpv's
    /// reading, the file's format, its keyframes or first picture, or a
    /// reach not yet at its seek).
    bool decodesForASeek() const;
    /// The file playing is read straight through, never seeked in by
    /// FFmpeg (a chained Ogg recording, PS2 music, xWMA or Olympus
    /// dictation, LocalStreams.h): mpv seeks only among what it has read of it.
    bool readsStraightThrough();
    /// While a seek waits for mpv's reading: it goes once mpv has read to
    /// its target, or the whole file, or after kReadingWaitMaxMs.
    void checkReading();
    /// A seek in a file read straight through, to a place mpv doesn't hold:
    /// before what it still holds of the file's start, or past what it
    /// has read, where it reads no further because it holds all it may
    /// (LocalStreams.h, Route::holdAll). mpv can't seek there: FFmpeg never
    /// seeks in such a file. So mpv is held paused out of sight (the window
    /// goes by the pause it asks for, askPause()), the file is opened again
    /// from its start if the place is before what mpv holds
    /// (reopenFromStart()), and mpv steps on through it, a seek to the end
    /// of what it has read at a time, letting go of what lies behind, until
    /// it has read past the place (hopOn()); then the seek goes as any
    /// does, and once it has landed, pause is put back (endReach()).
    /// Nothing of it shows: the place shown is the seek's target all along,
    /// and the reopened file's start, load and end of the one it replaces
    /// are not reported (swallowForReach()).
    void startReach();
    /// The file opened again from its start, through the same stream, as
    /// mpv reads it from there (startReach()); false if mpv can't be asked.
    bool reopenFromStart();
    /// The end of the file a reopen replaced (Reopen::oldEnd), said after
    /// all: mpv never started the reopened one.
    void sayHeldEnd();
    /// A step on (startReach()): mpv, which has read to `readTo` and holds
    /// all it may ahead, goes to the end of that, and reads on.
    void hopOn(double readTo);
    /// The reach is over: the seek has landed, or something else took its
    /// place (another file, a stop). Pause goes back to what the window
    /// asked for.
    void endReach();
    /// mpv's events that belong to a reach and say nothing to the window
    /// (startReach()): true if `event` is one, and is dropped.
    bool swallowForReach(const mpv_event &event);
    /// Whether a seek to `seconds` lies before what mpv still holds of a
    /// file read straight through (`cache`: its demuxer-cache-state), and
    /// needs it opened again from its start.
    static bool seekNeedsReopen(double seconds, const QVariantMap &cache);
    /// Whether mpv reads no further as it holds all it may ahead
    /// (demuxer-max-bytes), short of the file's end.
    bool readsNoFurther(const QVariantMap &cache) const;
    /// mpv's answer to the file-format read (checkLength()): what can be
    /// seeked in and how, and the length counted or estimated where mpv's
    /// own is wrong (countFramesIfNeeded()).
    void applyFileFormat(const QString &format);
    void countFramesIfNeeded(const QString &format);
    /// Counts a song that states no length (soundlength::count()) once
    /// nothing has been written to it for a while: it was `writtenMsAgo`
    /// ago, and `bytes` big then.
    void countSongOnceSettled(const QString &format, qint64 bytes, qint64 writtenMsAgo);
    /// Raw video's pictures counted (medialength::countRawVideo()), on a
    /// counting thread: as it opens (countFramesIfNeeded()), and again once
    /// the file has grown (rawVideoGrew()). The length is then that count.
    static void countRawVideoLength(QPointer<MpvPlayer> self, const QString &path, const QString &format,
                                    quint64 generation, std::shared_ptr<std::atomic<quint64>> live);
    /// Whether a raw video whose pictures were counted is bigger now than
    /// then (a recording still being written): its length is an estimate
    /// again, until it is counted again. True while that count runs.
    bool rawVideoGrew();
    /// Seconds of a raw video whose pictures were counted that are written
    /// now: the count, and on from it the pictures that start in the bytes
    /// written since (a look at the newest of them, kRawLookBytes at most),
    /// or as much as those bytes hold at the rate of those it counted. A
    /// seek goes no further (seekTo()).
    double rawWrittenSeconds();
    /// A Matroska or MP4 file cut short (an interrupted download): its
    /// length is what is there (medialength::scanCutShort()), looked at in
    /// the background.
    void countCutShortLength();
    /// A dictation's length, from the frames its blocks state, counted in
    /// the background: it overrides mpv's where that is off.
    void countDictationLength();
    void countMusepackLength();
    /// Such a file still being written as it opened (a download, a copy)
    /// grows: looked at again (its size, then its frames), its length
    /// grows with it, and once it is whole, it has the length it states.
    void lookForCutGrowth();
    void applyCutGrowth(qint64 bytes, std::optional<double> seconds);
    /// An MPEG-TS recording read through the app's stream as it grows
    /// (growingmkv::tsStreamUrl()): mpv's length is FFmpeg's from its first
    /// and last times as it opened, and grows only as mpv reads past it,
    /// so a skip into what was written since went no further than that
    /// (and held there, as at an end). Looked at again as it grows, its
    /// length is the file's (tsjoin::lengthOfFile()).
    void lookForTsGrowth();
    /// A Matroska or WebM file written live, as a browser saves a recording
    /// (medialength::isWrittenLive()): it states no length, and mpv's is
    /// how far it has read, 1 to 4 s as it opens, which a seek was cut to.
    /// Once nothing has been written to it for kLiveSettledMs, its length is
    /// its last frame's time (medialength::scanLiveLength()). Until then it
    /// may still be being recorded, and its length is mpv's, as it is again
    /// if a look sees it grow after all.
    void lookForLiveLength();
    /// An MPEG-TS file with HEVC video (applyFileFormat()): FFmpeg finds no keyframe in it to start a seek from, and
    /// Ubuntu's HEVC decoder (FFmpeg 6.1) shows the pictures before the
    /// next one as grey blocks (tsjoin::keyframeGap()). Its keyframes are
    /// looked for on a thread, and exact seeks then start further back
    /// than the longest gap between them (hr-seek-demuxer-offset,
    /// kKeyframeGapMargin more). An exact seek asked before the look has
    /// answered waits for it (seekTo(), endKeyframeWait()).
    void lookForKeyframeGap();
    /// The look at the keyframes has answered (`answered`), or the seek
    /// waiting for it has waited long enough: that seek goes now.
    void endKeyframeWait(bool answered);
    /// FLAC or Speex in Ogg: exact seeks start kOggFlacOffset or
    /// kOggSpeexOffset earlier (FFmpeg's index of such a file pairs pages
    /// with later times).
    void useOggPageOffset();
    /// No answer from that look yet, and no seek may wait for it longer:
    /// exact seeks start kUnknownGapOffset back until it answers.
    void useUnknownGapOffset();
    /// The same for an MP3 or AVI found cut short (countFramesIfNeeded()):
    /// counted again once its size reaches the bytes its header states.
    void lookForSoundGrowth();
    void applySoundGrowth(qint64 bytes, double seconds, double claimed, qint64 wholeBytes);
    /// After a look at such a file (`bytes` big now): if mpv has read it to
    /// an end that it has grown past since, mpv reads on from where it
    /// plays (readOnFromHere()), once the file is whole, or when playback
    /// nears what mpv has read. mpv's reader keeps an end it has met (its
    /// cache, on for files on network drives, reads to it as the file
    /// opens), and would end the file there.
    void readOnIfMpvHeldAnOldEnd(qint64 bytes);
    void readOnFromHere();
    /// While the file playing is still being written (found cut short, and
    /// seen to grow since: one cut short for good is read as any other),
    /// mpv reads it only a little ahead of playback (`limit`): its cache
    /// would read on to the end of what is there, and wait there, at the
    /// part being written, which mpv takes as all there is once it has
    /// waited 2 s (a download that comes in bursts). It ended reading
    /// there: a Matroska film skipped on past that part (mpv took the rest
    /// of it for damage), and each MP4 read on had a gap in its sound
    /// (readOnFromHere()). Only as far as the cache reads for any file once
    /// it is whole (not `limit`).
    void limitReadAhead(bool limit);
    /// As a file still being written is found whole, before mpv may read on
    /// to its end: whether mpv's reader had met an end by then, an old one
    /// that mpv is to read on from (readOnIfMpvHeldAnOldEnd()).
    void noteEndMetBeforeWhole();
    /// Before a seek to `target` in such a file: if mpv holds an end it
    /// read to, what mpv read ahead is let go with the seek (drop), so that
    /// the seek is one in the file, and mpv reads on from where it lands.
    /// If the target lies past that end (in what has come since), for
    /// FFmpeg's reader mpv reads on from where it plays first (first); the
    /// seek follows once that has landed (endSeek()). Decides only: it
    /// reads mpv, and sends nothing.
    struct SeekReadOn {
        bool drop = false;   // what mpv read ahead is let go with the seek
        double first = -1;   // where to seek first (< 0: straight to the target)
    };
    SeekReadOn readOnForASeek(double target);
    /// mpv holds a file still being written (found cut short, and looked
    /// at as it grows) at the end of what it reads of it, where it would
    /// end it (mpv's keep-open, not paused there): `hold`. Off as the file
    /// ends, and for the next one.
    void holdAtDownloadEdge(bool hold);
    /// That hold, for a file found cut short, if it was written to within
    /// downloadStallMs() (`writtenMsAgo`, as its count found it).
    void holdAtDownloadEdgeIfWritten(qint64 writtenMsAgo);
    /// Playback has reached the end of what mpv read of such a file (mpv's
    /// eof-reached, held there): it waits there while the file grows, and
    /// plays on as more comes (readOnIfMpvHeldAnOldEnd()). One that has
    /// stopped growing, or is whole, ends there, as without the hold.
    void onDownloadEdge();
    /// isWaitingForDownload(), and waitingForDownloadChanged() if it changes.
    void sayWaitingForDownload(bool waiting, bool atEnd = false);
    /// mpv's paused-for-cache: playback of such a file outran a download
    /// that still comes, slower than it plays, short of its edge.
    void onPausedForCache(bool paused);
    /// Playback waits there until a few seconds are in (`wait`), or as mpv
    /// waits for any file.
    void waitForCache(bool wait);
    /// Such a file whole now: mpv reads on to its end ahead of playback.
    void readToTheEnd();
    /// A look at the file (lookForCutGrowth()) found it `bytes` big (< 0:
    /// not there): whether it grows; waiting at that end, whether it still
    /// does; and mpv reads on if there is more to read
    /// (readOnIfMpvHeldAnOldEnd()).
    void afterGrowthLook(qint64 bytes);
    /// Waiting at that end: a few seconds more have come (`bytes` now).
    bool enoughCameAtEdge(qint64 bytes) const;
    /// The file has grown within downloadStallMs().
    bool downloadStillComing() const;
    /// Waiting at that end no longer: mpv ends the file there, or holds it
    /// there as at any end (setHoldAtEnd()); or the file has ended or
    /// another started (`fileGone`), and nothing is held.
    void leaveDownloadEdge(bool fileGone = false);
    /// Sends the seek with a drop of what mpv read ahead before it, in one
    /// go (nothing of mpv's comes between): mpv's error, or 0.
    int sendSeekAfterADrop(const QString &target, const QString &flags);
    /// mpv holds the file playing open at its end, not paused there, while
    /// `hold` (counted: holds within a hold are kept): a file there can't
    /// end on its own meanwhile (dropReadAhead()).
    void holdOpenForADrop(bool hold);
    /// mpv holds the file open at its end while an exact seek that may find
    /// no keyframe to decode from runs (sendSeek(), m_seekHoldsEnd), and
    /// for as long as staysAtItsEnd().
    void holdEndForSeek(bool hold);
    /// The file stays where a seek or playback meets its end, nothing said
    /// of that end: while the seek bar is held, and, paused in a film, from
    /// any seek until Play.
    bool staysAtItsEnd() const;
    /// Drops what mpv read ahead (mpv's drop-buffers, then the commands in
    /// `then`, "; ..." in one list), only if a file is there, and nothing
    /// this window queued for mpv can still end it: within a hold
    /// (holdOpenForADrop()). mpv's error; one < 0 if no file was there, or
    /// it may yet end, and nothing was sent.
    int dropReadAhead(const QString &then = {});
    /// mpv's keep-open and keep-open-pause, as setHoldAtEnd(),
    /// holdAtDownloadEdge() and holdOpenForADrop() want them: queued, or at
    /// once (`now`, for a hold for a drop).
    void applyKeepOpen(bool now);
    /// mpv stops (and clears its list): queued, counted until it is run
    /// (dropReadAhead()).
    void sendStop();
    /// Counts what mpv answered or reported of the stops and keep-open
    /// changes queued for it (sendStop(), applyKeepOpen()): any event, read
    /// before anything else looks at it.
    void noteQueuedEnds(const mpv_event &event);
    /// Asks mpv for this pause, and keeps it as asked (isPauseAsked()).
    void askPause(bool paused);
    /// mpv has taken seek number `serial` (`error` < 0: refused it).
    void onSeekTaken(quint64 serial, int error);
    /// The length the file playing has, as the bar showed it: the last
    /// file's, kept, once another is asked for (forgetLastFilesTime()).
    double lengthOfThisFile() const { return m_endLookKept ? m_endLookLength : m_duration; }
    /// FFmpeg's codec of the sound playing, in mpv's `track-list`, if no
    /// track is a moving picture (a cover is none); else empty.
    static QString audioOnlyCodec(const QVariantList &tracks);
    /// soundUndecodable() if no track of m_unplayedSound can be decoded.
    void sayIfSoundUndecodable();
    /// The same once the file's picture is there, if there is a decoder for
    /// its sound, and mpv said that this one failed, and has no sound of it.
    void sayIfSoundUnusable();
    void startLengthEstimate(double claimed);
    void setDurationOverride(double seconds);
    /// Works out canSeek() and clockRuns() for this file again.
    void updateSeeking();
    void estimateLengthFromBitrate();
    /// The file is a raw video stream with no length of its own, whose
    /// length mpv says is how far it has read (countFramesIfNeeded()).
    bool rawStreamLength() const;
    void sendSeek(double target, bool exact);
    void onSeekDone();
    void endSeek(bool landed);
    bool isMpegTs() const;
    /// An exact seek here may land with no picture, or one well before its
    /// target, and goes again from further back then.
    bool mayMissItsPicture() const;
    void checkOwnSeek();
    void lookAtOwnSeek(double pos);   // ... with mpv's time then
    bool seekAgainIfEarly();   // in MPEG-TS, an exact seek that landed well short: again from further back
    bool seekAgainIfNoPicture();   // in MPEG-TS, an exact seek into sound alone that decoded no picture: again
    double seekBase() const;    // where a relative seek counts from
    bool showsMovingPicture() const;
    void checkSeekIgnored();
    /// mpv left hardware decoding for a file it has read to its end (a
    /// broken frame in a file cut short): sees whether it decodes on.
    void checkDecoderAfterFallback();
    /// mpv's log says that it left hardware decoding for the next decoder.
    void onLeftHardwareDecoding();
    /// mpv leaves hardware decoding, or has its filters changed: a seek it
    /// runs now is sent again, as it was sent (m_sentSeekTarget), or it may
    /// never land. `why`: for the log.
    void seekAgainAsSent(const char *why);
    void resetSeeking();
    /// mpv's time, `v` seconds (its time-pos): position() and positionChanged().
    void applyTimePos(double v);
    /// mpv said the time is gone before it said the file ended: now it is
    /// (handlePropertyChange()).
    void forgetTimeAfterEnd();
    /// Another file is asked for (load()): the last file's place and length go.
    void forgetLastFilesTime();
    // The wait of seekTo() for a raw Motion JPEG file's first picture ends:
    // it is shown (`shown`), or it took too long. A seek that waited goes.
    void endFirstPictureWait(bool shown);
    // MPV_EVENT_PLAYBACK_RESTART.
    void onPlaybackRestart();
    void applyHwdecCodecs();

    mpv_handle *m_mpv = nullptr;
    Mode m_mode;
    // Picks the files that go through the app's own streams (the WAV header
    // fix, the RealMedia sound times fix), off this thread (LocalStreams.h).
    std::unique_ptr<localstreams::OnLoad> m_localStreams;
    // Where mpv says a file was as it took it down, read off this thread
    // (EndPlace.h): whether a file that warns it is cut short ended early.
    std::unique_ptr<endplace::Watch> m_endPlaces;

    // leaveStuckEngine(): the file mpv has started and not yet ended (its
    // playlist entry; -1: none), when to look whether it has let go of it,
    // the question whether its core answers at that moment (its number, and
    // when it was asked, or that it was answered), where that file was, for
    // its end, and what was set of mpv for all files (setMpvProperty()), in
    // that order, for the next engine.
    qint64 m_entryInMpv = -1;
    QTimer *m_letGoTimer = nullptr;
    quint64 m_letGoAsk = 0;
    QElapsedTimer m_letGoAskedAt;
    bool m_coreAnswers = false;
    std::optional<endplace::Place> m_leftAt;
    QList<std::pair<QString, QVariant>> m_setForAll;

    // libmpv identifies files by playlist entry id; these map ids to the
    // paths given to load() so events can name the file they belong to.
    quint64 m_nextLoadToken = 1;
    // preload(): a file opened ahead of load(), out of sight.
    enum class PreloadState {
        None,
        Held,      // opened, paused, mpv's events unread: load() may take it over
        Dropped,   // thrown away: its events are read and dropped (swallowDroppedPreload())
    };
    struct Preload {
        PreloadState state = PreloadState::None;
        quint64 token = 0;        // its loadfile's
        QString path;
        qint64 entry = -1;        // mpv's playlist entry, once its reply says (-1: not yet)
        bool inside = false;      // Dropped: mpv has started it and not yet ended it
        bool followed = false;    // Dropped: load() asked for another file after it
        bool after = false;       // Dropped, ended: the next file's picture is still to come
        bool wasPaused = false;   // pause before preload() set it
    } m_preload;
    bool m_eventsHeld = false;    // preload(): mpv's events wait unread
    // readAheadFor(): the question mpv hasn't answered yet (0: none), the
    // event that waits for it, and the answer while that event is handled.
    quint64 m_lastReadAhead = 0;
    quint64 m_readAhead = 0;
    const mpv_event *m_eventRead = nullptr;   // valid until the next mpv_wait_event()
    std::optional<endplace::Readings> m_readings;
    quint64 m_adoptedReply = 0;   // load() took a preload over: mpv's reply comes under this
    quint64 m_adoptedToken = 0;   // ... and is that load's
    bool m_pauseComingBack = false;   // endPreloadHold(): mpv still to say pause is back
    QHash<quint64, QString> m_pendingLoads;   // command token -> path
    QHash<qint64, QString> m_entryPaths;      // playlist entry id -> path
    QString m_lastRequested;                  // fallback if ids are missing
    quint64 m_lastLoadToken = 0;              // the last load() asked for
    qint64 m_lastLoadEntry = -1;              // its entry id (-1: mpv hasn't said, 0: any)
    bool m_starting = false;                  // isStarting()
    quint64 m_stops = 0;                      // stop() calls (failLoad())
    quint64 m_freshFrom = 0;                  // the first load() of the latest fresh start (forgetEarlierFailures())
    // Files that failed, whose look at the disk is still to answer: how many
    // looks, and the last load() of that file (0: none since it failed), so
    // a late answer leaves out a file asked for again (finishFailure()).
    struct Failing
    {
        int looks = 0;
        quint64 lastLoad = 0;
    };
    QHash<QString, Failing> m_failing;
    QString m_startedFile;                    // file of the last START_FILE
    bool m_fileWasLoaded = false;             // FILE_LOADED seen for it
    bool m_fileHadVideo = false;              // a video size seen for it
    bool m_fileCutShort = false;              // mpv's demuxer said "partial/incomplete file"
    // MPEG audio, an AVI or a song whose header states more than it holds
    // (countFramesIfNeeded()): the length the header states, which its end
    // is told against (fileIncomplete()); < 0: none. And the size it has
    // once whole (-1: not stated), and whether it is an AVI.
    double m_soundCutStated = -1;
    qint64 m_soundWholeBytes = -1;
    bool m_soundCutIsAvi = false;
    // It is a song whose header doesn't say that size: counted again at each
    // look that finds it bigger (its end alone is read: SoundLength.h).
    bool m_soundRecounted = false;
    bool m_songCounted = false;      // m_durationOverride is the count of a song that states no length
    qint64 m_songLookBytes = -1;     // its size at the last look, where it wasn't counted yet
    /// A file that ends this much or more before the length it states ended
    /// early: it is cut short.
    static constexpr double kCutShortSeconds = 0.5;

    QString m_currentFile;
    bool m_paused = false;
    // isPauseAsked(): the pause last asked for (askPause()), until mpv says
    // what pause is after all that was asked was set (m_pauseAsksQueued, the
    // asks it hasn't answered yet, is 0 then).
    std::optional<bool> m_pauseAsked;
    int m_pauseAsksQueued = 0;
    bool m_pauseLastAsked = false;   // by the window: never mpv's own pause at a held end
    bool m_playFromSeek = false;     // asked to play as a seek ran: from where it lands (endSeek())
    bool m_idle = true;
    bool m_atEnd = false;
    bool m_saidCutShort = false;   // there (sayIfCutShort()), and not left since
    // Paused, with the end held (setHoldAtEnd()), an exact seek to the
    // file's end landed: mpv stops on the last frame without calling it the
    // end (eof-reached stays off until it plays again), but there is nothing
    // left to play, as at the end it holds. Until the next seek or file
    // (resetSeeking()); Play there starts the file again (MainWindow).
    // So too once video is turned on or off at a held end (setVideoOn()).
    bool m_endBySeek = false;
    bool m_endedAtEof = false;   // the last file ended at its end; none started since (~Private)
    bool m_holdAtEnd = false;
    bool m_endLetGo = false;   // though m_holdAtEnd, until this file ends (letGoAsFailed())
    quint64 m_lookedOnceMoreAt = 0;     // the file (m_fileGeneration) looksIfAnythingPlayed() asked about
    bool m_looksOnceMore = false;       // it is still being looked at
    bool m_failedByDisk = false;        // the last failure was for the disk's errors, or the file gone (finishFailure())
    quint64 m_nothingPlayedAskedOf = 0;   // the file (m_fileGeneration) whose disk was asked there
    int m_dropHolds = 0;   // holdOpenForADrop()
    // An exact seek in MPEG-TS (or a file whose format mpv hasn't said yet)
    // runs: mpv holds the file open at its end, not paused there, until it
    // lands (holdEndForSeek()). Past the last keyframe of a film whose
    // keyframes are far apart, FFmpeg's seek finds none to decode from,
    // and mpv met the file's end: with nothing to hold it, the file ended,
    // and the list went on to the next one. Paused in a film, from any
    // seek until Play, and while the seek bar is held (staysAtItsEnd()):
    // it stays on its last picture.
    bool m_seekHoldsEnd = false;
    bool m_seekBarHeld = false;   // setSeekBarHeld()
    // mpv met the end during that hold, and it wasn't said: it is as the
    // hold is let go, if mpv is still there and something else holds it
    // (holdEndForSeek()). Until the next seek or file.
    bool m_endNotSaid = false;
    // That hold let go, with nothing else holding the end, in this file:
    // mpv ends the file at an end it says from now on (applyEndReached()).
    bool m_seekHoldLetGo = false;
    // Stops and keep-open changes queued for mpv that it hasn't run yet;
    // and whether, a stop run, the file it ends may still be there (until
    // mpv says that a file ended, or started): no drop meanwhile
    // (dropReadAhead(), noteQueuedEnds()).
    int m_stopsQueued = 0;
    int m_keepOpenChangesQueued = 0;
    bool m_stoppedFileMayBeThere = false;
    // What mpv read ahead was dropped for the seek running, and mpv may have
    // said, just before, that the file had reached its end (held open for
    // the drop): an end mpv says counts only if it still holds it (it moved
    // on with the seek). Until the seek ends.
    bool m_endMayBeStale = false;
    // A Matroska download's stream was woken for the drop of the seek
    // running (dropReadAhead()): what wake is left once that seek ends is
    // let go (endSeek()).
    bool m_dropWoke = false;
    double m_duration = 0.0;
    double m_position = 0.0;   // mpv's time-pos
    // mpv said the time is gone before it said the file ended (handlePropertyChange()).
    bool m_timeGoneBeforeEnd = false;
    // The place and length of the file that played when another was asked
    // for (forgetLastFilesTime()), for the look, as it ends, at whether it
    // stopped short (MPV_EVENT_END_FILE). Until it ends, or another starts.
    bool m_endLookKept = false;
    bool m_endLookEnded = false;   // mpv had stopped it on its own by then (its time was gone)
    double m_endLookPlace = 0.0;
    double m_endLookLength = 0.0;

    // Seek pacing (seekTo()).
    bool m_seeking = false;          // a seek was sent and hasn't finished
    bool m_seekExact = false;        // ... and it is an exact one
    double m_seekTarget = 0.0;       // where the newest seek asked for goes
    bool m_seekPending = false;      // a seek waits for the running one
    double m_seekAfterReadOn = -1;   // where the seek running goes once it lands (< 0: nowhere)
    bool m_seekReadOnMade = false;   // ... and this one goes there, read on already
    bool m_dropWithNextSeek = false; // readOnFromHere(): the next seek goes with a drop
    bool m_askingReadOn = false;     // readOnFromHere() calls seekTo()
    bool m_askingSkip = false;       // seekRelative() does
    bool m_readOnIsNext = false;     // the seek asked last is a read on's own (seekTo(), startSeek())
    bool m_seekNotRunYet = false;    // the seek running is taken, not run yet (MPV_EVENT_SEEK, onSeekTaken())
    double m_pendingTarget = 0.0;
    bool m_pendingExact = false;
    quint64 m_seekSerial = 0;        // numbers each seek command sent
    quint64 m_seeksBeforeFile = 0;   // m_seekSerial as this file was asked for
    bool m_seekTaken = true;         // mpv has replied to the newest one
    bool m_lastSeekWasKeyframe = false;   // finishSeek() has work to do
    bool m_seekForward = true;       // the way the newest seek moves
    // A raw Motion JPEG file (.mjpeg/.mjpg) has started, and mpv hasn't
    // shown its first picture yet: a seek waits for it, as the pending one
    // (seekTo()), and goes with the first playback-restart, or after
    // kFirstPictureWaitMaxMs (m_firstPictureWait).
    bool m_seekWaitsForFirstPicture = false;
    // A seek past the length mpv has said waits, as the pending one, for
    // mpv's answer to the read of the file's format (seekTo(),
    // applyFileFormat()).
    bool m_seekWaitsForFormat = false;
    // An exact seek landed while paused on sound alone (no picture, or a
    // still one like a cover), and nothing has played since. mpv's time-pos
    // there reads short of where the seek went by the sound output's buffer
    // (0.2 s with ao=null; its size on a real device is unknown), while
    // playback resumes at the target: so position() and relative seeks go
    // by the target until playback or the next seek. Only where mpv reads
    // a little short (kHeldShortfall): a seek that didn't move the sound,
    // like one on a still picture with no sound and no length, is where mpv
    // says.
    bool m_seekHeld = false;
    // Played again from m_seekHeld: mpv's first time is still the short
    // one, and the next is the target, so the bar would flick back once.
    // The place stays the target until mpv's time reaches it (or turns out
    // to be elsewhere, kHeldShortfall short of it or more), or the next
    // seek or file.
    bool m_resumeHeld = false;
    // mpv's time was read at once as a seek ended (endSeek()), and its next
    // report of the time hasn't come yet. That report can be one mpv took
    // while it was still seeking (its time then: the seek's target), as mpv
    // sends changed properties only once all its other reports are read,
    // and so after the seek's playback-restart; mpv's next time follows
    // about 50 ms later, on a busy computer much later. So the time in that
    // report is checked against mpv's time now. Not across files
    // (resetSeeking()): the next file's first time would be read while mpv
    // starts its decoders, and that read waits for them.
    bool m_checkNextTime = false;
    QTimer *m_seekWatchdog = nullptr;   // a keyframe seek's picture that never comes
    QTimer *m_seekCheck = nullptr;      // a seek mpv took but didn't make (checkSeekIgnored())
    QTimer *m_fallbackCheck = nullptr;  // checkDecoderAfterFallback()
    double m_fallbackAt = -1;           // the position as mpv left hardware decoding
    QString m_sentSeekTarget;           // the last seek sent to mpv, as sent (sendSeek())
    QString m_sentSeekFlags;
    QTimer *m_firstPictureWait = nullptr;   // the limit on m_seekWaitsForFirstPicture
    QTimer *m_readingWait = nullptr;    // checkReading(), while a seek waits for mpv's reading
    QElapsedTimer m_readingWaitClock;   // since the first seek that waits for it
    QElapsedTimer m_readingGrewClock;   // since mpv's reading last grew, while a seek waits
    double m_readingLastEnd = 0.0;      // how far mpv had read then
    bool m_noReadingWait = false;       // the seek going now has waited its limit
    // startReach(): mpv held paused out of sight while a place in a file
    // read straight through is brought into what it holds.
    struct Reach {
        bool active = false;      // mpv is held paused for it
        bool paused = false;      // the pause the window goes by meanwhile (askPause())
        bool landing = false;     // the seek asked for has been sent: its restart is its own
        bool hopSent = false;     // a step on was sent, its restart still to come
        double lastHop = -1;      // how far mpv had read at the last step on
        int hops = 0;
        QElapsedTimer clock;      // since it started
        QElapsedTimer hopClock;   // since the last step on was sent
    } m_reach;
    // mpv's reports of pause are left unread from a reach's start until mpv
    // has taken the pause put back at its end (endReach()), each of them if
    // more than one is on its way.
    bool m_reachPausesUnread = false;
    int m_reachPauseBacksQueued = 0;
    // The file opened again from its start (reopenFromStart()), as mpv's
    // events about it come (swallowForReach()).
    struct Reopen {
        quint64 token = 0;        // its loadfile's number (0: none)
        qint64 entry = -1;        // its playlist entry (-1: mpv hasn't said yet)
        qint64 oldEntry = -1;     // the file it replaces, whose end is not said
        bool inside = false;      // mpv has started it, and not ended it
        bool loaded = false;      // ... and it has loaded
        bool hidesLength = false; // mpv's reports of the length are left unread
        bool ghost = false;       // the reach was given up first (another file, a stop): its file is no one's
        bool endSaid = false;     // the end of the file it replaces was said: its own isn't
        // The end of the file it replaces, held back until mpv starts this
        // one; said after all if it never does (swallowForReach()).
        struct End {
            qint64 entry = -1;
            int reason = 0;
            int error = 0;
        };
        std::optional<End> oldEnd;
    } m_reopen;
    quint64 m_reopenSerial = 0;
    qint64 m_playingEntry = -1;   // mpv's playlist entry of the file it started last
    // A playlist that names itself, or two that name each other: mpv stops
    // it ("Infinite playlist loading loop detected", MPV_EVENT_END_FILE).
    qint64 m_loopEntry = -1;          // the entry mpv said so of, before its end came
    quint64 m_loopLoads = 0;          // m_nextLoadToken and m_stops when it said so
    quint64 m_loopStops = 0;
    struct StoppedEnd {
        qint64 entry = -1;
        QString path;
    } m_lastStop;                     // the last end said as a stop, until the next start
    bool m_waitedSeekGoes = false;      // the seek going now has waited (seekTo())
    QElapsedTimer m_seekTakenClock;     // since mpv took the newest seek
    double m_demuxerOffset = 0.0;    // hr-seek-demuxer-offset for this file
    double m_offsetTold = 0.0;       // ... as mpv was last told (tellDemuxerOffset())
    // A seek in this file decoded its sound from where it landed, not from
    // the start (Seeking::fromStart): made before mpv said the format.
    bool m_seekedFromElsewhere = false;
    int m_lateRetries = 0;           // seeks again to this target after landing late
    int m_earlyRetries = 0;          // seeks again to this target after landing early (endSeek())
    double m_earlyLanding = -1;      // where the last of those landed
    double m_offsetBeforeEarly = -1; // m_demuxerOffset before them, set back with the next seek asked for
    // The look at an MPEG-TS file's HEVC keyframes (lookForKeyframeGap()):
    // the file it runs for, or, in a file named as MPEG-TS, may run for
    // once mpv says what the file holds (m_fileGeneration; 0: none),
    // whether the file is HEVC video in MPEG-TS, and whether an exact seek waits for it
    // (seekTo(), m_keyframeWait the limit) or has waited for it as long as
    // one may in this file. A seek that waited that long starts
    // kUnknownGapOffset back until the look answers (m_offsetProvisional).
    quint64 m_keyframeLookFor = 0;
    bool m_hevcTsFound = false;
    bool m_seekWaitsForKeyframes = false;
    bool m_keyframeWaitOver = false;
    bool m_offsetProvisional = false;
    QTimer *m_keyframeWait = nullptr;
    bool m_ownSeekWatch = false;     // an exact seek to an MPEG-TS file's end landed: mpv may seek on its own
    bool m_ownSeekRan = false;       // ... and has
    QElapsedTimer m_ownSeekClock;    // since it did
    QTimer *m_ownSeekTimer = nullptr; // checkOwnSeek(), while it runs

    // A length that corrects the file's own (duration()).
    quint64 m_fileGeneration = 0;    // changes with each file started
    // m_fileGeneration as a counting thread reads it, to stop when the
    // file it counts is no longer the one playing.
    std::shared_ptr<std::atomic<quint64>> m_liveGeneration = std::make_shared<std::atomic<quint64>>(0);
    qint64 m_motionJpegQuickCountBytes = medialength::kMotionJpegQuickCountBytes;
    bool m_motionJpegCounted = true;
    double m_durationOverride = -1;  // < 0: none, mpv's duration stands
    bool m_dictationCounted = false;  // m_durationOverride is a dictation's frames (countDictationLength())
    bool m_rawVideoCounted = false;   // m_durationOverride is raw video's pictures counted (countRawVideoLength())
    qint64 m_rawCountedBytes = 0;     // ... the file's size as they were counted
    double m_rawCountSeconds = 0;     // ... and the seconds that count read
    double m_rawPerPicture = 0;       // ... and how long each of its last pictures lasts (0: not known)
    // The last look at the pictures written since that count
    // (rawWrittenSeconds()): for the file's size then, from that count.
    struct RawLook {
        qint64 countedBytes = -1;
        qint64 bytes = -1;
        qint64 from = 0;
        std::optional<qint64> pictures;
    } m_rawLook;
    bool m_rawRecounting = false;     // ... counted again, as the file grew (rawVideoGrew())
    QString m_rawVideoFormat;         // ... its format, as FFmpeg names it
    qint64 m_rawCountMs = 0;          // ... how long the last count took
    QElapsedTimer m_rawCountEnded;    // ... since it ended (rawVideoGrew() paces the next)
    bool m_seekIntoGrowingRaw = false;   // the last seek asked for went past it, in a file grown since (seekTo())
    // A file cut short (countCutShortLength()): the length its header
    // states, which its end is told against (fileIncomplete()); < 0: none.
    double m_cutShortStated = -1;
    QTimer *m_cutGrowthTimer = nullptr;   // lookForCutGrowth()
    qint64 m_cutLookBytes = 0;            // its size when last looked at
    qint64 m_cutLookHint = -1;            // where its clusters last counted start (scanCutShort())
    quint64 m_cutLookRunningFor = 0;      // the file generation whose look runs; 0: none
    QTimer *m_tsLookTimer = nullptr;      // lookForTsGrowth()
    bool m_tsRecording = false;           // the file playing is read so (growingmkv::tsStreamUrl())
    qint64 m_tsLookBytes = -1;            // its size at the last look that found its length
    qint64 m_tsStart = -1;                // its earliest time, once found (tsjoin::lengthOfFile())
    quint64 m_tsLookRunningFor = 0;       // the file generation whose look runs; 0: none
    QElapsedTimer m_tsGrewClock;          // since a look found it bigger (or it opened)
    QTimer *m_liveLookTimer = nullptr;    // lookForLiveLength()
    bool m_liveLooks = false;             // it is looked at, for the file playing
    qint64 m_liveLookBytes = -1;          // its size at the last look; -1: none yet
    qint64 m_liveCountedBytes = -1;       // ... and when its last frame was looked for
    bool m_liveGrew = false;              // a look found it bigger
    bool m_liveLength = false;            // m_durationOverride is that frame's time
    QElapsedTimer m_liveQuietClock;       // since the first look, or one that found it bigger
    qint64 m_readOnBytes = 0;             // its size when mpv last read on (readOnIfMpvHeldAnOldEnd())
    bool m_readAheadLimited = false;      // limitReadAhead(), for the file playing
    bool m_edgeHeld = false;              // holdAtDownloadEdge(), for the file playing
    bool m_waitingAtEdge = false;         // ... and playback waits there (onDownloadEdge())
    bool m_saidWaiting = false;           // ... and says so (sayWaitingForDownload())
    double m_waitingSaidAt = 0;           // ... where playback stood then
    bool m_waitingForEnd = false;         // ... for the end of one that is whole now (isWaitingForDownloadEnd())
    bool m_pausedForCache = false;        // mpv's paused-for-cache, as last told (onPausedForCache())
    bool m_cameWhole = false;             // found cut short as it opened, and whole since: mpv's reader saw it grow
    bool m_endMetBeforeWhole = true;      // ... and mpv's reader had met an end then (noteEndMetBeforeWhole())
    double m_cacheWaitReadAhead = -1;     // waiting for mpv's cache (onPausedForCache()): its read-ahead before; < 0: not
    qint64 m_edgeBytes = 0;               // the file's size, as far as known, when it began to wait
    qint64 m_grownTo = 0;                 // the biggest a look found the file (afterGrowthLook())
    int m_grewLooks = 0;                  // looks that found it bigger, none not for long between (afterGrowthLook())
    QElapsedTimer m_grewClock;            // since a look found it bigger (invalid: none has)
    double m_cacheSeconds = 3600000;      // mpv's cache-secs, as for any file
    bool m_durationEstimated = false;
    qint64 m_fileBytes = 0;
    bool m_fileSizeAsked = false;    // checkLength()'s look at the size hasn't answered yet
    double m_heldDuration = -1;      // a length of over a day that waits for that answer (< 0: none)
    quint64 m_lengthAsk = 0;         // the newest seek asked for (askLengthForSeek())
    double m_askedPastLength = -1;   // its place, past the length, until mpv answers (< 0: none)
    bool m_askedPastLengthExact = false;   // ... to be reached exactly (also: finishSeek() asked since)
    double m_lengthReadNow = -1;     // mpv's length as readLengthNow() read it for this file (< 0: none)
    QString m_fileFormat;            // FFmpeg's name for it, once mpv has said
    bool m_formatAsked = false;      // checkLength() has asked for it, and mpv hasn't answered yet
    std::optional<VideoTrack> m_videoTrack;   // videoTrack()
    bool m_hevcVideo = false;        // its video track is HEVC (lookForKeyframeGap())
    QString m_soundCodec;            // its selected sound track's codec (useOggPageOffset())
    QVariantList m_unplayedSound;    // its tracks, if none of its sound played (sayIfSoundUndecodable())
    // The files (m_fileGeneration) whose sound's decoder mpv said had failed,
    // whose start is done, and that sayIfSoundUnusable() has asked about.
    quint64 m_soundFailedFile = 0;
    quint64 m_restartedFile = 0;
    quint64 m_soundFailureSeen = 0;
    std::optional<QSet<QString>> m_decoderCodecs;   // mpv's decoders' codecs, once read
    QString m_audioOnlyCodec;        // its sound's codec, in a file without video (audioOnlyCodec())
    bool m_soundTimesFixed = false;  // read with its 14.4 sound's times put right (Ra144TimeFix.h)
    bool m_noSeekStream = false;     // read through the app's stream that can't seek (RealAudio1.h)
    bool m_pictureOff = false;       // setVideoOn(false): files play as sound alone
    int m_readStraight = -1;         // readsStraightThrough(): 1 yes, 0 no, -1 not known yet
    bool m_waitsInStream = false;    // read through the stream that waits at its end itself (growingmkv::linearStreamUrl())
    medialength::Seeking m_seekSupport; // canSeek(), clockRuns()
    QTimer *m_bitrateTimer = nullptr;
    int m_bitrateTicks = 0;
    double m_bitsSum = 0;            // bit/s measured at each tick, summed
    int m_bitSamples = 0;            // ticks that measured something
    double m_estimatePassed = 0;     // the furthest place shown while the length was an estimate
    double m_volume = 100.0;
    bool m_muted = false;
    double m_volumeAsked = 100.0;
    bool m_muteAsked = false;
    bool m_volumeAskedKnown = false;   // false: mpv's report is the last word
    bool m_muteAskedKnown = false;
    QSize m_videoSize;
    int m_videoSourceHeight = 0;
    QSize m_videoFrameSize;            // videoFrameSize()
    QSize m_storedFrameSize;           // storedFrameSize(), of the file m_storedFrameFile
    quint64 m_storedFrameFile = 0;
    int m_storedFrameReads = 0;        // readStoredFrame() for this file
    QRect m_videoCrop;                 // videoCrop()
    vrview::Layout m_vrLayout;         // isVrViewOn(), vrLayout()
    vrview::Layout m_vrShaderLayout;   // the flat view drawn by the renderer (VrShader.h), kept while it is off
    QVariantMap m_vrEntry;             // the flat view's filter for this file, kept while it is off
    QSize m_vrFrame;                   // the file's frames that either was made from; none: made as the file opened
    bool m_vrShaderLeft = false;       // leaveVrShader(): the shader is still among mpv's options for this file
    vrview::Layout m_vrCorrected;      // correctVrView(): in place of those two when the view next comes on
    QSize m_vrCorrectedFrame;          // the file's frames then
    vrview::Look m_vrLook;             // vrLook()
    bool m_vrTurnAsked = false;        // lookVrView()'s write is on its way to mpv
    quint64 m_vrAsks = 0;              // setVrView() calls, ever
    bool m_pictureTrimmed = false;     // setPictureTrim() is in force
    QString m_videoCropOption;         // mpv's video-crop, as last reported
    QString m_pictureTrimValue;        // the last video-crop setPictureTrim() set
    // The crop setPictureTrim() last asked for (null: all of the frame), for
    // the file of this generation, and its checks (checkPictureTrim()).
    QRect m_pictureTrimAsked;
    quint64 m_pictureTrimFile = 0;
    int m_pictureTrimChecked = 0;
    QTimer *m_pictureTrimCheck = nullptr;
    bool m_videoSizeSettled = false;   // isVideoSizeSettled()
    bool m_startedSinceLoad = false;   // a START_FILE came after the last load()
    bool m_shownSinceStart = false;    // and a playback-restart after it: the file's first picture
    int m_videoParamsReads = 0;        // reads of the size since this file's first picture
    quint64 m_colourCheckedGeneration = 0;   // file whose colour tags were checked (checkUntaggedHdr())
    bool m_formatFilterTakesHdrData = true;   // playback::formatFilterTakesHdrData() of this mpv

    // Reads asked by readMpvProperty(), by their number, until mpv answers.
    struct PendingRead
    {
        QPointer<QObject> context;
        std::function<void(const QVariant &)> done;
    };
    std::map<quint64, PendingRead> m_reads;
    quint64 m_lastRead = 0;

    // Hardware decoders that fail (Render mode only).
    playback::HwdecFailureDetector m_hwdecDetector;
    QString m_defaultHwdecCodecs;      // mpv's hwdec-codecs before any change
    QStringList m_hwdecFailedCodecs;   // removed from it
    bool m_hwdecCodecsChanged = false; // apply before the next load()
    bool m_hwdecSuspects = false;      // a lone failure is on record (hwdecmemory)
    QString m_loggedHwdec;             // this file's decoder, as last logged
};
