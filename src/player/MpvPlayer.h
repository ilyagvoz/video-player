#pragma once

#include <QHash>
#include <QObject>
#include <QSize>
#include <QString>
#include <QVariant>

struct mpv_handle;
struct mpv_event;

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
    mpv_handle *handle() const { return m_mpv; }
    Mode mode() const { return m_mode; }

    // --- state (last values reported by mpv) --------------------------------
    QString currentFile() const { return m_currentFile; }
    bool isPaused() const { return m_paused; }
    bool isIdle() const { return m_idle; }
    double duration() const { return m_duration; }  ///< seconds, 0 if unknown
    double position() const { return m_position; }  ///< seconds
    double volume() const { return m_volume; }      ///< 0..100 (mpv allows up to 130)
    bool isMuted() const { return m_muted; }
    /// Display size of the current video: aspect ratio corrected and rotated
    /// the way it is shown. Invalid (QSize()) for audio-only files or before a
    /// video frame is decoded.
    QSize videoSize() const { return m_videoSize; }
    /// Height of the decoded frames as stored, before any crop, turned like
    /// the picture (mpv's video-out-params h, or w when rotated by 90 or 270
    /// degrees); 0 without video. It differs from videoSize().height() for
    /// tall-pixel and cropped video, and the Fit button needs it to predict
    /// mpv's picture to the pixel (sizing::mpvPictureRect()).
    int videoSourceHeight() const { return m_videoSourceHeight; }
    /// A video is showing: videoStarted() was emitted for the current file.
    /// False for audio files, also while their cover art shows.
    bool isVideoStarted() const { return m_videoStarted; }

    /// Generic escape hatch for mpv properties and commands not wrapped here
    /// (see https://mpv.io/manual/stable/#properties). getMpvProperty() blocks
    /// briefly on the core; the others are asynchronous.
    QVariant getMpvProperty(const QString &name) const;
    void setMpvProperty(const QString &name, const QVariant &value);
    void mpvCommand(const QVariantList &args);

public slots:
    /// Replaces whatever is playing with `path` (a local file or URL).
    void load(const QString &path);
    void stop();
    void play();
    void pause();
    void togglePause();
    /// Absolute seek, in seconds.
    void seek(double seconds);
    /// Relative seek, in seconds (negative goes back). By default it lands on
    /// the nearest keyframe (fast); `exact` lands on the precise time.
    void seekRelative(double seconds, bool exact = false);
    void setVolume(double volume);
    void setMuted(bool muted);

signals:
    void fileLoaded(const QString &path);
    /// Playback of `path` stopped. Only Eof and Error mean the file ended on
    /// its own; Stop means it was replaced or stopped.
    void endOfFile(MpvPlayer::EndReason reason, const QString &path);
    /// Playback of `path` failed; `message` is mpv's reason.
    void loadFailed(const QString &path, const QString &message);
    void videoSizeChanged(const QSize &size);
    /// The current file's video is showing, at this size. Once for each file,
    /// also when its size is the last file's (videoSizeChanged() is silent
    /// then), and again if the size changes while it plays. Not for audio
    /// files or their cover art.
    void videoStarted(const QSize &size);
    void durationChanged(double seconds);
    void positionChanged(double seconds);
    void pausedChanged(bool paused);
    void idleChanged(bool idle);
    void volumeChanged(double volume);
    void mutedChanged(bool muted);
    /// The file played without sound because no audio device could be opened.
    void audioDeviceFailed();
    /// mpv log lines at warning level or worse (VP_MPV_LOG changes the level).
    void logMessage(const QString &level, const QString &text);

private:
    void onWakeup();
    void handleEvent(const mpv_event &event);
    void handlePropertyChange(const mpv_event &event);
    void handleStartReply(const mpv_event &event);
    void updateVideoParams(const QVariantMap &params);
    void updateVideoSize(const QSize &size);
    void failLoad(const QString &path, int error);

    mpv_handle *m_mpv = nullptr;
    Mode m_mode;

    // libmpv identifies files by playlist entry id; these map ids to the
    // paths given to load() so events can name the file they belong to.
    quint64 m_nextLoadToken = 1;
    QHash<quint64, QString> m_pendingLoads;   // command token -> path
    QHash<qint64, QString> m_entryPaths;      // playlist entry id -> path
    QString m_lastRequested;                  // fallback if ids are missing
    QString m_startedFile;                    // file of the last START_FILE
    bool m_fileWasLoaded = false;             // FILE_LOADED seen for it
    bool m_fileHadVideo = false;              // a video size seen for it
    bool m_startAsked = false;                // it started; asked mpv what it shows
    bool m_coverArt = false;                  // its picture is only cover art
    bool m_videoStarted = false;              // videoStarted() emitted for it

    QString m_currentFile;
    bool m_paused = false;
    bool m_idle = true;
    double m_duration = 0.0;
    double m_position = 0.0;
    double m_volume = 100.0;
    bool m_muted = false;
    QSize m_videoSize;
    int m_videoSourceHeight = 0;
};
