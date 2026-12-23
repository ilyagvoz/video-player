#pragma once

#include "sizing/BlackBars.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QVector>

struct mpv_handle;
struct mpv_event;

/// Looks for black bars burnt into a video file's picture
/// (sizing/BlackBars.h), in frames from across the file, with an mpv core
/// of its own that only decodes (no picture shown, no sound), so the film
/// playing goes on undisturbed. For the Fit button (PictureTrim.h).
///
/// First round: kFirstRound places spread evenly over the file (between 5 %
/// and 95 %), each the keyframe nearest to it: one picture decoded per
/// place, which is fast (about 20 ms a 1080p H.264 frame, 200 ms a 4K HEVC
/// one, measured). decided() comes when they are scanned (or at once when
/// a frame shows picture at every edge of it: no bar can be,
/// blackbars::barsStillPossible()), or after
/// kFirstRoundMs with the frames scanned by then (or, if those are too few
/// to be sure of any bar, as soon as there are enough, by
/// kFirstRoundLongestMs at the latest). If that trims, a second
/// round goes on, one frame at a time, to kSecondRound more places between
/// those, and revised() comes as soon as one shows picture inside a bar
/// (an IMAX scene of a film whose bars change): a smaller trim, or none.
/// The trim never grows after decided().
///
/// A short clip often has only a keyframe or three, and the first round
/// lands on the same few again and again. If it finds fewer than
/// kFirstRound different frames, and a bar is still possible, a closer look
/// plays a file of up to kClipLongestS once from start to end, as fast as
/// it decodes, and scans kClipFrames frames evenly spread over it, wherever
/// they lie between the keyframes. If the keyframes show no bar for certain,
/// decided() waits for it: bars are what kFirstRound of its frames show for
/// certain, less whatever any other frame shows picture in; none if it isn't
/// through by kFirstRoundLongestMs, or can't be sure that it saw every one of
/// its frames up to the clip's end (a file that breaks off). If the keyframes
/// do show one, decided() comes as for a film, and the closer look takes the
/// place of the second round. (Dark specks of a hard-compressed picture in a
/// bar are not counted as picture there: blackbars::Rules.)
///
/// The frames are scanned as stored: not turned, not stretched to their
/// pixel shape, not cropped (mpv's video-crop set to all of the frame), so
/// they are in the pixels mpv's video-crop takes. They must have the size
/// of the frames the player shows (MpvPlayer::videoFrameSize()), or nothing
/// is trimmed.
class BarProbe : public QObject
{
    Q_OBJECT
public:
    static constexpr int kFirstRound = 10;
    static constexpr int kSecondRound = 30;
    static constexpr int kFirstRoundMs = 2000;
    /// Frames come, but too few by kFirstRoundMs to be sure of any bar
    /// (fewer different ones showing picture than blackbars::decide() needs
    /// for a trim, kMinInformative and kMinPictures: a 4K film on a slow or
    /// busy computer): the look waits on for
    /// enough, deciding as soon as it has them, and at this at the latest.
    /// No frame at all by kFirstRoundMs (a drive slow to answer): it
    /// decides then.
    static constexpr int kFirstRoundLongestMs = 2 * kFirstRoundMs;
    /// Between two frames of the second round: it runs while the film
    /// plays, so it takes turns with it.
    static constexpr int kSecondRoundPauseMs = 150;
    /// The closer look at a clip with few keyframes (above).
    static constexpr int kClipFrames = kFirstRound + kSecondRound;
    static constexpr double kClipLongestS = 60;
    /// At so many frames a second, the closer look leaves out those that no
    /// other is made from (at 4K it takes about 0.45 s longer with them):
    /// up to three in a row, so no more than kLeftOutLongestS at a time.
    static constexpr double kManyPerSecond = 10;
    static constexpr double kLeftOutLongestS = 4 / kManyPerSecond;
    /// It is through the clip if its last frame is at most this far from the
    /// clip's end, and one part of the clip further (it takes a frame in each):
    /// the sound often lasts a little longer than the picture.
    static constexpr double kClipEndSlackS = 0.5;
    /// One frame taking longer than this (a file on a drive that stopped
    /// answering) ends the look, with the frames scanned by then.
    static constexpr int kStepTimeoutMs = 5000;

    explicit BarProbe(QObject *parent = nullptr);
    ~BarProbe() override;

    /// Starts on `path` (a local file, named as mpv is given it:
    /// MpvPlayer::pathForMpv()). `frameSize`: the size of the frames the
    /// player shows. `videoFilters`: the player's mpv "vf" chain, if it has
    /// one, so the frames are the same. Stops a look still running.
    void start(const QString &path, const QSize &frameSize, const QString &videoFilters = QString());
    /// Stops: no signal comes after this.
    void stop();
    bool isRunning() const { return m_mpv != nullptr; }
    /// The newest decision (decided(), revised()).
    const blackbars::Decision &decision() const { return m_decision; }
    /// Frames scanned so far (each place once, and the closer look's).
    int framesScanned() const { return int(m_scans.size()); }
    /// The pause between two frames after decided()
    /// (kSecondRoundPauseMs): tests make it shorter.
    void setSecondRoundPause(int ms) { m_pauseTimer.setInterval(ms); }
    /// For the looks started from now on, mpv pauses when a drive falls
    /// behind, as it does by default: mpv 0.37 then plays on past frames of a
    /// closer look.
    void setPausesForTheDriveForTests(bool pauses) { m_pausesForTheDrive = pauses; }

signals:
    void decided(const blackbars::Decision &decision);
    /// After decided(): later frames found picture inside a bar.
    void revised(const blackbars::Decision &decision);
    /// All rounds over (not after stop()).
    void finished();

private:
    enum class Step { Opening, FirstFrame, Seeking, Stepping, Shooting, Pausing, Ending };

    void drain();
    void handle(const mpv_event &event);
    void next();
    void shoot();
    void scanReply(const mpv_event &event);
    /// Starts the closer look, if the first round's frames call for it.
    bool lookCloser();
    void propertyChanged(const mpv_event &event);
    /// The closer look shows a frame at `position`: scans it, or notes that
    /// frames were missed.
    void moved(double position);
    /// Where mpv says that the clip ended.
    void endReply(const mpv_event &event);
    /// Which of the closer look's frames is at `position` (0 the first).
    static int frameNumber(double position);
    /// Its time in the clip, in seconds.
    static double ownTime(double position);
    /// The closer look scanned every one of its frames, up to the clip's end.
    bool sawAllOfTheClip() const;
    void decideFirst();
    /// The frames scanned are enough to be sure of a bar, if there is one.
    bool enoughToBeSure() const;
    void finish(const char *why);
    void failToStart();
    void close();

    mpv_handle *m_mpv = nullptr;
    Step m_step = Step::Opening;
    QSize m_frameSize;
    QVector<double> m_places;      // percent of the file, in the order looked at
    int m_nextPlace = 0;
    QVector<blackbars::FrameScan> m_scans;
    blackbars::Decision m_decision;
    bool m_decided = false;
    QString m_file;
    QByteArray m_filters;          // mpv's "vf" chain for this look
    double m_duration = 0;         // seconds; 0 if not known
    double m_rate = 0;             // frames a second, as the file says; 0 if it doesn't
    bool m_leavesOut = false;      // the closer look leaves frames out
    bool m_closer = false;         // the closer look runs, or is over
    int m_keyframeScans = 0;       // of m_scans, those from before it
    double m_position = -1;        // of the closer look's frame: its number, and its time as a fraction
    bool m_atEnd = false;          // mpv says that the clip ended
    bool m_missed = false;         // it ran on past frames of the closer look
    bool m_waitingOn = false;      // past kFirstRoundMs, for enough frames
    bool m_noBarCanBe = false;     // blackbars::barsStillPossible() said no
    bool m_wrongSize = false;
    quint64 m_serial = 0;          // tells this look's mpv replies from an earlier one's
    QElapsedTimer m_clock;
    QTimer m_firstRoundTimer;
    QTimer m_stepTimer;
    bool m_pausesForTheDrive = false;
    QTimer m_pauseTimer;
};
