#pragma once

#include <QObject>
#include <QPointer>

#include <functional>
#include <memory>

class MpvPlayer;

/// Keeps the screen on while a video plays: no dimming, screen saver, lock
/// or sleep in the middle of a film. The player draws its pictures into the
/// app's own window (libmpv's render API), where mpv's own stop-screensaver
/// option does nothing (only mpv's own video windows act on it), so the app
/// asks the system itself. See docs/keep-awake.md.
namespace keepawake {

/// What the rule looks at.
struct PlayState
{
    bool loaded = false;         ///< a file is open (mpv is not idle)
    bool paused = true;          ///< paused, or held on the last frame at the end
    bool movingPicture = false;  ///< it has a picture that moves: not a song, nor a song's cover
};

/// The rule: the screen stays on only while a moving picture plays. Paused,
/// stopped, at the end, nothing open, or sound alone (music, also with a
/// cover picture): the screen sleeps as the system's settings say.
constexpr bool wanted(const PlayState &s)
{
    return s.loaded && !s.paused && s.movingPicture;
}

/// One request to the system to keep the screen on. KeepAwake calls hold()
/// and release() in turn, never twice in a row, on the thread it lives on.
class Backend
{
public:
    virtual ~Backend() = default;
    virtual void hold() = 0;
    virtual void release() = 0;
};

/// The request this system knows (SystemKeepAwake.cpp):
///   Windows: SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED |
///            ES_SYSTEM_REQUIRED) on the app's main thread, and
///            ES_CONTINUOUS alone to let go.
///   macOS:   an IOKit power assertion, PreventUserIdleDisplaySleep.
///   Linux:   org.freedesktop.ScreenSaver Inhibit / UnInhibit over D-Bus,
///            where Qt was built with D-Bus; else nothing.
/// The system lets go of each of these itself when the app ends, also when it
/// crashes.
std::unique_ptr<Backend> systemBackend();
/// Which of those this build has, for the log: "windows", "macos",
/// "dbus" or "none".
const char *systemBackendName();

/// Tests: what systemBackend() returns from now on (an empty function: the
/// system's own again). Lets a test watch the requests without the system.
using BackendFactory = std::function<std::unique_ptr<Backend>()>;
void setBackendFactoryForTests(BackendFactory factory);

} // namespace keepawake

/// Applies keepawake::wanted() to an MpvPlayer as it plays: holds one
/// request while a video plays and lets go of it on pause, stop, the end,
/// a file that fails, a file that is sound alone, and when this object or
/// the player goes (the window closes). At most one request is held,
/// whatever the order of those.
class KeepAwake : public QObject
{
    Q_OBJECT
public:
    /// `backend`: empty for keepawake::systemBackend().
    explicit KeepAwake(MpvPlayer *player, std::unique_ptr<keepawake::Backend> backend = {},
                       QObject *parent = nullptr);
    ~KeepAwake() override;

    /// The request is held now.
    bool isHeld() const { return m_held; }
    /// What the rule saw last.
    keepawake::PlayState state() const;
    /// Lets go for good, before the app's slower teardown (a window that
    /// closes): nothing is held again.
    void shutDown();

signals:
    void heldChanged(bool held);

private:
    void update();
    /// Asks whether the file playing has a moving picture (once its
    /// picture is known: MpvPlayer::videoSizeSettled()), without waiting
    /// for mpv; the answer updates the request.
    void readPicture();

    QPointer<MpvPlayer> m_player;
    std::unique_ptr<keepawake::Backend> m_backend;
    // The file playing has a moving picture. Kept from the file before
    // while the next one starts, until its picture is known: from one film
    // to the next the screen stays on without a gap, and a song after a
    // film lets go once it is known to be sound alone.
    bool m_movingPicture = false;
    bool m_held = false;
    bool m_shutDown = false;
};
