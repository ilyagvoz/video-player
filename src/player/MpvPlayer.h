#pragma once

#include <QObject>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <functional>
#include <memory>
#include <optional>

#include "player/VrView.h"

struct mpv_handle;

/// Thin Qt wrapper around one libmpv core.
///
/// All calls are asynchronous and non-blocking; results arrive as signals on
/// the thread that owns this object (normally the GUI thread). One MpvPlayer
/// drives at most one video surface (MpvVideoWidget).
///
/// Use Mode::Headless for tests and probing: video and audio are decoded but
/// nothing is shown or heard, and no window or GL context is needed.
class MpvPlayer : public QObject
{
    Q_OBJECT
public:
    enum class Mode {
        Render,   ///< frames go to an MpvVideoWidget (vo=libmpv)
        Headless, ///< vo=null, ao=null: decode only
    };
    Q_ENUM(Mode)

    /// Why playback of a file stopped (mirrors mpv_end_file_reason).
    enum class EndReason { Eof, Stop, Quit, Error, Redirect };
    Q_ENUM(EndReason)

    explicit MpvPlayer(Mode mode = Mode::Render, QObject *parent = nullptr);
    ~MpvPlayer() override;

    MpvPlayer(const MpvPlayer &) = delete;
    MpvPlayer &operator=(const MpvPlayer &) = delete;

    /// The raw core, for MpvVideoWidget's render context. Never null.
    mpv_handle *handle() const;
    /// The id mpv's reports of the length carry (mpv_observe_property), so
    /// a test can stop them, as when mpv reports no change.
    static constexpr quint64 kLengthReportId = 2;
    /// The same for mpv's reports of the picture's size (video-out-params),
    /// and the bit that marks the player's own reads of it, whose other
    /// bits are the fileGeneration() the read was made for: so a test can
    /// stand in for a report, or for a reply that comes late.
    static constexpr quint64 kVideoSizeReportId = 7;
    static constexpr quint64 kVideoSizeReadTag = quint64(1) << 58;
    /// Raw Motion JPEG files over `quickCountBytes` get an estimated length
    /// at once, then the counted one (medialength::countMotionJpeg()); with
    /// `count` false, the estimate alone. So a test can see an estimate,
    /// and how playback and seeks put it right, in a small file.
    void setMotionJpegCounting(qint64 quickCountBytes, bool count);
    Mode mode() const;

    // --- state (last values reported by mpv) --------------------------------
    QString currentFile() const;
    /// The file most recently asked for with load(). Differs from
    /// currentFile() while a newer load is on its way: then mpv's events
    /// about the earlier file arrive late, after mpv has moved on.
    QString requestedFile() const;
    bool isPaused() const;
    /// The pause last asked for with play(), pause() or togglePause(), until
    /// mpv has taken it and said what pause is since; then, as isPaused(),
    /// what mpv said. mpv says that pause changed only once all its other
    /// reports are read: a Play pressed as a file ends is still paused by
    /// isPaused() when the end is read, and here it is not.
    bool isPauseAsked() const;
    bool isIdle() const;
    /// A file asked for with load() that mpv hasn't started yet (nor
    /// refused). Whatever mpv reports meanwhile, like a file that stopped
    /// or ended, is about a file before it, even one of the same name
    /// asked for again: mpv may report a file's end some time after it.
    bool isStarting() const;
    /// The file played to its end and is held there, paused on its last
    /// frame (only with setHoldAtEnd(true); mpv's eof-reached), or, paused,
    /// a seek to its end landed there (m_endBySeek).
    bool isAtEnd() const;
    /// At its end as isAtEnd() is, by playing there (mpv's eof-reached, and
    /// its hold paused it), not by a seek that landed there while paused.
    bool playedToEnd() const;
    /// Playback has caught up with a file still being written (a download,
    /// a copy), seen to grow, and waits at the end of what has come, for
    /// more: not at its end (onDownloadEdge()). Read on from there, until
    /// playback moves on, or the file ends.
    bool isWaitingForDownload() const;
    /// ... for the end of one that is whole now, short of its end: mpv's
    /// reader, which saw the file grow, waits 2 s at its end each time it
    /// meets it (an AVI's twice), before it takes it as the end and plays
    /// the last moment (onPausedForCache()).
    bool isWaitingForDownloadEnd() const;
    /// Seconds, 0 if unknown. Where the file's own header is wrong, the
    /// length counted from its frames (VBR MP3 without a length header) or
    /// estimated from its bitrate (an AVI that claims years), see
    /// MediaLength.h.
    double duration() const;
    /// duration() is an estimate (from the bitrate, or how far mpv has
    /// read), which grows if playback or a seek passes it: no place near
    /// it is known to be the end.
    bool isLengthEstimated() const;
    /// A raw video film whose pictures were counted (H.263, MPEG-4 Part 2
    /// and the like) that has grown since: a recording still being
    /// written. Its length is an estimate again, from here on, it is
    /// counted again (rawVideoGrew()), and mpv, which may have read to the
    /// old end and met it, reads on from where it stands into what has been
    /// written since (readOnFromHere()). False for any other film, or one
    /// that hasn't grown: a look at the file's size, nothing read.
    bool lengthGrew();
    /// Seconds. While a seek runs, the place it goes to (so the seek bar and
    /// the time don't jump back to where the picture was before it); after,
    /// where the picture is. Paused on sound alone, after an exact seek: the
    /// place it went to (see m_seekHeld), and, played from there, that place
    /// until mpv's time reaches it (m_resumeHeld).
    double position() const;
    /// Where the picture is, even while a seek runs (then: where it was
    /// before). Read once a seek is done, it is where the seek landed.
    double shownPosition() const;
    /// A seek asked for has not finished yet (mpv's playback-restart).
    bool isSeeking() const;
    /// The file playing now can be seeked in. False for formats where any
    /// seek ends playback (medialength::seekingFor()), and for a file read
    /// through the app's stream that can't seek (RealAudio's old format, of
    /// any sound; RealAudio1.h); seeks asked for in them are then not made. True until the file's format is known, a
    /// moment after it loads, and while nothing plays.
    bool canSeek() const;
    /// position() follows playback. False for a file whose clock stands
    /// still while it plays (RealAudio 1.0): position() is then no place.
    bool clockRuns() const;
    /// The newest seek asked for goes to a keyframe near its target (within
    /// a burst: a key held down, a drag), and finishSeek() would land it
    /// exactly.
    bool isKeyframeSeek() const;
    /// The level (0..100; mpv allows up to 130) and mute as mpv last
    /// reported them: a moment after it was asked, and on a busy computer
    /// later still.
    double volume() const;
    bool isMuted() const;
    /// The level and mute last asked of mpv (setVolume(), setMuted()), which
    /// mpv will be at once it has done all it was asked. Until then its
    /// reports (volume(), isMuted() and their signals) can still tell of an
    /// earlier ask: a press that follows another within a few milliseconds
    /// goes by these (M, then at once the volume slider, unmuted only if it
    /// knew of the M). Set some other way (setMpvProperty(), as by
    /// --mpv-option mute=yes), they are mpv's last report until the next
    /// setVolume() or setMuted().
    double volumeAsked() const;
    bool isMuteAsked() const;
    /// Display size of the current video: aspect ratio corrected and rotated
    /// the way it is shown. Invalid (QSize()) for audio-only files or before a
    /// video frame is decoded.
    QSize videoSize() const;
    /// Height of the decoded frames as stored, before any crop, turned like
    /// the picture (mpv's video-out-params h, or w when rotated by 90 or 270
    /// degrees); 0 without video. It differs from videoSize().height() for
    /// tall-pixel and cropped video, and the Fit button needs it to predict
    /// mpv's picture to the pixel (sizing::mpvPictureRect()).
    int videoSourceHeight() const;
    /// The frames as mpv's video output gets them, before any crop and
    /// not turned (mpv's video-out-params w x h); invalid without video.
    QSize videoFrameSize() const;
    /// The file's frames as it keeps them: before any video filter (its
    /// crop, the flat VR view's), not turned (mpv's video-dec-params w x h).
    /// Invalid until mpv has said it for the file playing now (then
    /// storedFrameSizeKnown()), and without video. Never waits for mpv.
    QSize storedFrameSize() const;
    /// The part of those frames shown, in their pixels: a crop the file
    /// asks for (an MKV's PixelCrop), or the Fit button's trim
    /// (setPictureTrim()); all of the frame if none. Null without video.
    QRect videoCrop() const;
    /// The Fit button's trim of black bars burnt into the picture
    /// (PictureTrim.h): shows only `crop` of each frame (in the frame's
    /// pixels, as videoCrop()) of the file playing now, with mpv's
    /// video-crop. Only for a file shown whole: video-crop takes the place
    /// of a crop of the file's own. mpv shows the next picture so cropped at
    /// once, paused too, and reports the new size (videoSizeChanged()). A
    /// null `crop` shows the frames whole again. The trim is set for that
    /// file alone (mpv's file-local-options), so mpv itself takes it off
    /// as the file ends: it never reaches another file.
    /// Returns false, and changes nothing, for a trim of a file whose crop
    /// is set otherwise (isVideoCropSetForFile()).
    /// kPictureTrimCheckMs later, and again up to kPictureTrimChecks times,
    /// it checks that mpv shows the crop asked for (videoCrop()), and while
    /// paused shows the frame again if not (checkPictureTrim()).
    bool setPictureTrim(const QRect &crop);
    static constexpr int kPictureTrimCheckMs = 400;
    static constexpr int kPictureTrimChecks = 5;
    /// A trim set by setPictureTrim() is in force.
    bool isPictureTrimmed() const;
    /// mpv's video-crop was set for the file playing now by something other
    /// than setPictureTrim(): a crop that the file's container names, set
    /// as the file opens (with a video filter that cuts the frames first).
    /// The trim leaves such a file alone: it neither replaces nor clears
    /// that crop.
    bool isVideoCropSetForFile() const;
    /// The flat VR view (VrView.h, docs/vr.md): a VR video's one eye shown
    /// as an ordinary camera would have filmed it, straight lines straight.
    /// On by itself for a file whose container or name says it is VR (set
    /// as it opens: LocalStreams.h), known once it has loaded; and by
    /// setVrView() for the file playing now. Off again with the next file.
    /// vrViewChanged() says each change.
    bool isVrViewOn() const;
    /// How the flat view reads the frames; None while it is off.
    vrview::Layout vrLayout() const;
    /// Shows the file playing now as its flat VR view (`on`), or as stored.
    /// The layout it opened with, if it had one; else as its name and its
    /// frames' shape suggest (vrview::forFlatView()). Needs a picture
    /// shown: false, and nothing changed, without one (or while the next
    /// file starts). mpv shows the new picture at once, paused too, and says
    /// its size (videoSizeChanged()); the Fit button's trim
    /// (setPictureTrim()) comes off, being of the other picture.
    /// `as`: the layout to show a file in that didn't open with one (what
    /// its pictures showed: VrFinder.h), in place of that guess.
    bool setVrView(bool on, const vrview::Layout &as = {});
    /// The file playing now, seen in its flat view, is laid out as `as` after
    /// all, its frames of `frame` (VrFinder::decided()). mpv goes from the one
    /// view to the other in one step. One that the viewer has turned stays as
    /// it is, and one that is off stays off: then it is so when it next comes
    /// on. True if it changed what shows.
    bool correctVrView(const vrview::Layout &as, const QSize &frame);
    /// Where the flat view looks (vrview::Look); straight ahead as it
    /// comes on, and as the next file starts.
    vrview::Look vrLook() const;
    /// Turns the flat view `right` and `up` degrees (vrview::turned(): no
    /// further than the picture goes), to see what is beside, above or
    /// below the view ahead. mpv shows it at once, paused too; the view's
    /// size stays. False, and nothing changed, with the view off or turned
    /// as far as it goes that way already.
    bool turnVrView(double right, double up);
    /// Turns the flat view with a hand that drags the picture from `from`
    /// to `to` in the `area` it is drawn in (vrview::dragged()). False if it
    /// changed nothing.
    bool dragVrView(const QPointF &from, const QPointF &to, const QSizeF &area);
    /// videoSize() is the size of the file playing now. False from load(),
    /// and from the start of each next file, until that file's first picture
    /// is shown (or it turns out to have none), when videoSizeSettled()
    /// comes. Until then videoSize() may still be the last file's: mpv
    /// reports a picture's size only once its video output is set up for it.
    bool isVideoSizeSettled() const;
    /// The video of the file playing now, as mpv picked its tracks: none (a
    /// song, or video turned off), a still picture (a cover, an image), or
    /// one that moves. Not known (empty) from the start of each file until
    /// mpv's answer on its tracks, asked as it loads, comes
    /// (videoTrackKnown()): long before its picture, if any, is shown
    /// (isVideoSizeSettled()). Asked without waiting, as a read would wait
    /// for mpv's core, busy starting the file.
    enum class VideoTrack { None, Still, Moving };
    std::optional<VideoTrack> videoTrack() const;
    /// Changes with each load(): tells whether another file was asked for
    /// since a moment.
    quint64 loadSerial() const;
    /// Changes with each file mpv starts (its START_FILE).
    quint64 fileGeneration() const;
    /// Render mode: codecs whose hardware decoder failed on this computer and
    /// that are decoded in software for now (PlaybackPolicy.h). Sorted.
    QStringList hwdecFailedCodecs() const;

    /// Generic escape hatch for mpv properties and commands not wrapped here
    /// (see https://mpv.io/manual/stable/#properties). getMpvProperty() waits
    /// for mpv's core: briefly when it is idle, but 0.2-0.5 s on a busy
    /// computer while mpv starts a file (its decoders and video output), so
    /// the window freezes if it reads then: readMpvProperty() asks without
    /// waiting. The others are asynchronous.
    QVariant getMpvProperty(const QString &name) const;
    /// Reads mpv's property `name` without waiting: `done` gets its value
    /// (invalid if mpv has none) later, on this object's thread, from the
    /// event loop, unless `context` is gone by then. mpv answers reads in the
    /// order they were asked, after the reports it sent before.
    void readMpvProperty(const QString &name, QObject *context, std::function<void(const QVariant &)> done);
    /// Tests: each getMpvProperty() call waits `ms` first, as a read waits
    /// for mpv's core while it starts a file on a busy computer, so a test
    /// can tell whether a part of the app reads that way at such a moment.
    /// 0 (the default) waits for nothing.
    static void setReadDelayForTests(int ms);
    /// Tests: while held, the answers to readMpvProperty() wait here, in the
    /// order mpv sent them, and are passed on (still unless their `context`
    /// is gone) when the hold ends, or by passReadAnswersForTests(), which
    /// keeps holding the answers after them: so a test can have an answer
    /// arrive after the next file has started, or at a moment of its
    /// choice. heldReadAnswersForTests() counts those waiting.
    void holdReadAnswersForTests(bool hold);
    void passReadAnswersForTests();
    int heldReadAnswersForTests() const;
    /// Tests: while held, mpv's playback-restarts (a file's first picture
    /// shown, a seek done) wait here, unread, as if mpv hadn't sent them
    /// (a file whose first picture never comes, from a stalled drive), and
    /// are passed on, in order, when the hold ends; those of a file that
    /// has ended are dropped as the next one starts.
    void holdPlaybackRestartsForTests(bool hold);
    /// Tests: each look at a file that has loaded, on disk (whether it is
    /// still there, and its size: checkLength(); whether one found cut
    /// short has grown: lookForCutGrowth()), or that failed (why:
    /// failLoad()), waits `ms` first, as on a network drive that is slow to
    /// answer, so a test can tell whether the window waits for that look.
    /// 0 (the default) waits for nothing.
    static void setFileLookDelayForTests(int ms);
    /// Tests: right after what mpv read ahead is dropped for a seek into
    /// what a growing file got since (sendSeekAfterADrop()), the window's
    /// thread waits `ms`, as on a busy computer, while mpv's core runs on.
    /// 0 (the default) waits for nothing.
    static void setPauseAfterDropForTests(int ms);
    /// Tests: once a look at a file still being written has taken in what
    /// came (lookForCutGrowth(): its new length, or that it is whole now
    /// and mpv may read on to its end), the window's thread waits `ms`
    /// before it decides whether mpv reads on (afterGrowthLook()), as on a
    /// busy computer, while mpv's reader runs on. 0 (the default) waits for
    /// nothing.
    static void setPauseAfterGrowthLookForTests(int ms);
    /// Tests: playback that has caught up with a file still being written
    /// waits at the end of what has come as long as the file has been seen
    /// to grow within `ms` (onDownloadEdge()). 0: as the app does (half a
    /// minute).
    static void setDownloadStallForTests(int ms);
    /// Tests: how many of the newest bytes of a raw video recording still
    /// being written are looked at for the pictures it got since its count
    /// (rawWrittenSeconds()). 0: none, its size alone, as for AV1 and FLIC,
    /// which have no look. < 0: as the app does (kRawLookBytes).
    static void setRawLookBytesForTests(qint64 bytes);
    /// Tests: a file found cut short is looked at for growth (lookForCutGrowth()):
    /// the next look is due or runs.
    bool watchesCutGrowthForTests() const;
    /// Tests: mpv is to hold the file playing at the end of what has come of
    /// it, a download still being written (holdAtDownloadEdge()).
    bool holdsAtDownloadEdgeForTests() const;
    /// Tests: mpv reads on from where it plays, as when a file still being
    /// written has grown past where mpv read it to (readOnFromHere()).
    void readOnFromHereForTests();
    /// Tests: while held, an end of a file that mpv says was stopped waits,
    /// unread, until mpv has nothing more to report for now, its log
    /// included, and is read then: as on a busy computer, where the window
    /// can read mpv's log lines written before that end ahead of it.
    void holdStopEndsForTests(bool hold);
    /// Tests: a raw video film whose pictures are being counted again, as
    /// it grew (rawVideoGrew()): the count runs, or waits its turn.
    bool countsRawVideoAgainForTests() const;
    /// Tests: the player reads what mpv has reported, then does what it
    /// does when mpv's log says that mpv left hardware decoding for the
    /// next decoder ("Attempting next decoding method",
    /// onLeftHardwareDecoding()), which no computer without a hardware
    /// decoder says. mpv itself decodes on as it was.
    void leaveHardwareDecodingForTests();
    /// Test builds only: the fifteen functions above (holdReadAnswersForTests()
    /// to leaveHardwareDecodingForTests()) are compiled only into
    /// vp_core_test_hooks (VP_TEST_HOOKS, src/CMakeLists.txt), which a test
    /// links with vp_add_test(... HOOKS). The app links vp_core, which has
    /// none of them, so a call from the app fails to link.
    void setMpvProperty(const QString &name, const QVariant &value);
    void mpvCommand(const QVariantList &args);

    /// Opens `path` ahead of time, out of sight and paused, while the
    /// window still waits to know what it will play (ExternalOpen: a
    /// double-clicked file, while Explorer may still hand over the other
    /// files selected with it). mpv opens the file and decodes its first
    /// picture meanwhile; nothing of it reaches the window, and none of
    /// mpv's events for anything else is read, until one of these:
    ///  - load() of the same path takes the file over as it stands: its
    ///    events come as if load() had just asked for it, sooner;
    ///  - load() of another path, stop(), or dropPreload() throws it away:
    ///    nothing of it is reported, ever, so no other file's picture,
    ///    sound, name or size shows for a moment.
    /// Only into an idle player with nothing asked for. False if it isn't
    /// opened (then load() works as always). docs/startup-time.md.
    bool preload(const QString &path);
    /// Throws away a file opened by preload() that load() didn't take over.
    void dropPreload();
    /// A file opened by preload() waits for load() to take it over.
    bool hasPreload() const;

public slots:
    /// Replaces whatever is playing with `path` (a local file or URL).
    void load(const QString &path);
    void stop();
    /// What is asked for from now on is a fresh start (a new list, a row
    /// picked, Play now): a file asked for before it that failed, and whose
    /// look at the disk is still to answer (failLoad()), is no longer
    /// reported, with loadFailed() or endOfFile(), when that look answers.
    void forgetEarlierFailures();
    void play();
    void pause();
    void togglePause();
    /// Absolute seek to the exact time, in seconds.
    void seek(double seconds);
    /// Absolute seek. `exact` lands on that very frame, which can mean
    /// decoding many frames from the keyframe before it; otherwise it lands
    /// on a keyframe near it (forward of the picture shown when going
    /// forward), which shows a picture fast however far apart keyframes are.
    ///
    /// Seeks are paced so a burst of them (a key held down, a drag of the
    /// seek bar) shows pictures as it goes: while a keyframe seek runs, a new
    /// one waits for it to show its picture, and only the newest waiting
    /// seek is kept. An exact seek, which can take long, is replaced at once
    /// by the next one (see docs/seeking.md).
    void seekTo(double seconds, bool exact);
    /// Relative seek, in seconds (negative goes back), from where the last
    /// seek asked to go if one is still running or was a keyframe seek (so
    /// five presses of +5 s go 25 s, however fast they come), or if it was
    /// an exact seek on sound alone with nothing played since (mpv's time
    /// reads short there, see m_seekHeld; or played since, but mpv's time
    /// hasn't reached that place yet, m_resumeHeld); else from the picture
    /// shown. By default it lands on a keyframe near it (fast); `exact`
    /// lands on the precise time.
    void seekRelative(double seconds, bool exact = false);
    /// If the last seek was a keyframe seek, lands exactly where it was
    /// asked to go (the end of a burst of keyframe seeks).
    void finishSeek();
    /// While the seek bar is held with the mouse, the file stays, also at
    /// its end (staysAtItsEnd()): nothing is said of an end met there until
    /// the bar is let go. Told before the seek of the press, and before that
    /// of letting go: a seek to the end then ends the file, as any does.
    void setSeekBarHeld(bool held);
    void setVolume(double volume);
    void setMuted(bool muted);
    /// When on, a file that plays to its end stays loaded, paused on its
    /// last frame, and reachedEnd() is emitted in place of endOfFile(Eof)
    /// (mpv's keep-open). The seek bar keeps working there. Off by default.
    void setHoldAtEnd(bool hold);
    /// Video on (mpv's vid=auto) or off (vid=no), as the video surface
    /// comes or goes (MainWindow). A file held at its end stays there. A
    /// Vivo film played with its picture off has no clock (clockRuns()).
    void setVideoOn(bool on);

public:
    /// Why `path` can't be played, in words for the user, from mpv's error
    /// code and what can be seen of the file: missing, unreadable, empty,
    /// a MIDI file that is damaged or whose instrument sounds are missing,
    /// not a media file or damaged.
    static QString describeLoadError(const QString &path, int mpvError);
    /// describeLoadError()'s words for a local file that is not there.
    static QString goneReason();

    /// The name mpv is given for the local file `path`. On Windows
    /// (`forWindows`) a path of 248 characters or more gets the "\\?\"
    /// prefix: mpv opens files with plain CreateFileW, which refuses paths
    /// over 259 characters without it (unless long paths are turned on in
    /// the registry and the program says it can use them), and a folder over
    /// 247. Everything else, links included, is given as it is
    /// (windowspaths::longPathForm(), which the file's id uses too).
    static QString pathForMpv(const QString &path, bool forWindows);

signals:
    void fileLoaded(const QString &path);
    /// videoTrack() is known for the file playing now.
    void videoTrackKnown();
    /// Playback of `path` stopped. Only Eof and Error mean the file ended on
    /// its own; Stop means it was replaced or stopped.
    ///
    /// An Error comes right after loadFailed(), once a look at the file, on
    /// a thread of its own, has said why it failed: a moment later, or, on a
    /// network share that has just dropped, after its network timeout. If
    /// another file is asked for (load()), or playback stopped (stop()),
    /// meanwhile, or the file had already been replaced when it failed, it
    /// doesn't come: it would say nothing of what plays now.
    void endOfFile(MpvPlayer::EndReason reason, const QString &path);
    /// Playback of `path` failed; `message` says why in plain words
    /// (describeLoadError()). Comes also for a file replaced meanwhile (see
    /// endOfFile()), unless that same file was asked for again.
    void loadFailed(const QString &path, const QString &message);
    /// `path` played to its end, but the end came early: the file is cut
    /// short (an unfinished download or copy). What was there played.
    void fileIncomplete(const QString &path);
    void videoSizeChanged(const QSize &size);
    /// isVrViewOn() changed: set as the file opened (known as it has
    /// loaded), asked for (setVrView()), or the next file started.
    void vrViewChanged(bool on);
    /// isVideoSizeSettled() has become true: videoSize() is the new file's.
    void videoSizeSettled();
    /// storedFrameSize() is known for the file playing now, or changed.
    void storedFrameSizeKnown();
    void durationChanged(double seconds);
    void positionChanged(double seconds);
    void pausedChanged(bool paused);
    void idleChanged(bool idle);
    /// The file reached its end and is held there (see setHoldAtEnd()).
    void reachedEnd();
    /// isWaitingForDownload() changed; `atEnd`: isWaitingForDownloadEnd().
    void waitingForDownloadChanged(bool waiting, bool atEnd = false);
    /// canSeek() or clockRuns() changed.
    void seekingChanged();
    /// mpv finished a seek (or the start of a file): the picture and sound
    /// at the new place are ready and playback goes on from there (mpv's
    /// playback-restart).
    void playbackRestarted();
    void volumeChanged(double volume);
    void mutedChanged(bool muted);
    /// The file played without sound because no audio device could be opened.
    void audioDeviceFailed();
    /// `path` plays its picture with no sound: it has sound tracks, but
    /// this player has no decoder for any of them (an iPhone's spatial
    /// sound alone, say: SoundChoice.h).
    void soundUndecodable(const QString &path);
    /// mpv log lines at warning level or worse (VP_MPV_LOG changes the level).
    void logMessage(const QString &level, const QString &text);
    /// A "script-message" from another mpv client (e.g. a test over IPC).
    void clientMessage(const QStringList &args);

private:
    /// Its state and private functions: MpvPlayerPrivate.h, so that a change
    /// to them doesn't compile again every file that includes this one.
    class Private;
    std::unique_ptr<Private> d;
};
