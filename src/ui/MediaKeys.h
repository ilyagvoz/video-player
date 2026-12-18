#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <qwindowdefs.h>

#include <functional>
#include <limits>
#include <memory>
#include <vector>

class MediaKeys;
class QWidget;

/// The system's own media controls: the play/pause, next and previous keys
/// of a keyboard, a Mac's Touch Bar and Bluetooth headphones, wherever the
/// person is (another app in front too), and the system's panel of what
/// plays, which shows the file's name and has the same buttons. See
/// docs/media-keys.md.
///   Windows: the System Media Transport Controls of the player's window
///            (the volume and media pop-up, and the media keys).
///   macOS:   MPRemoteCommandCenter and MPNowPlayingInfoCenter (Now Playing
///            in Control Center and the menu bar, the media keys, the Touch
///            Bar, AirPods).
///   Linux:   MPRIS over D-Bus, where Qt has D-Bus (the desktop's media
///            keys and its media panel).
/// The window's own keys (Space, N, B and the media keys while the window
/// has the keys) are MainWindow's; the system's presses come here and do
/// the same.
namespace mediakeys {

/// What a press asks for. Play and Pause set the state (a headset's two
/// buttons, the panel's Play when paused); PlayPause switches it.
enum class Command { Play, Pause, PlayPause, Next, Previous };

/// What the system's panel shows.
struct NowPlaying
{
    bool loaded = false;      ///< a file is open or on its way; else nothing to show
    QString title;            ///< the file's name
    bool playing = false;     ///< playing (not paused)
    bool video = false;       ///< it has a moving picture (else sound)
    bool canPlay = false;     ///< Play does something: a file open, or a list to start
    bool hasNext = false;     ///< Next does something
    bool hasPrevious = false; ///< Previous does something
    double duration = 0;      ///< seconds; 0 when not known
    double position = 0;      ///< seconds into the file

    /// The same, but for where it is in the file.
    bool sameShow(const NowPlaying &o) const
    {
        return loaded == o.loaded && title == o.title && playing == o.playing && video == o.video
            && canPlay == o.canPlay && hasNext == o.hasNext && hasPrevious == o.hasPrevious
            && duration == o.duration;
    }
};

class Link;

/// One system's media controls. Made on the app's main thread, used and
/// ended there.
class Backend
{
public:
    virtual ~Backend();
    /// Shows `state` in the system's panel, and enables its buttons to match.
    virtual void show(const NowPlaying &state) = 0;
    /// Tests: what the system now holds, read back from it (keys: "title",
    /// "status" (playing, paused, stopped), "next", "previous", "play",
    /// "pause"; and "error" with the first call it refused, if any).
    virtual QVariantMap systemView() const { return {}; }

    /// A press of the system's: from any thread. MediaKeys acts on it on its
    /// own thread, after this returns; never once MediaKeys has gone.
    void pressed(Command command) const;

private:
    friend class ::MediaKeys;
    std::shared_ptr<Link> m_link;   // set by MediaKeys
};

/// The controls this system has, for the player's window (`window`: its
/// native window; Windows ties the controls to it). Empty where the system
/// has none, or refused them (logged).
std::unique_ptr<Backend> systemBackend(WId window);
/// Which this build has, for the log: "windows", "macos", "mpris" or "none".
const char *systemBackendName();

/// Tests: what systemBackend() returns from now on (an empty function: the
/// system's own again).
using BackendFactory = std::function<std::unique_ptr<Backend>(WId window)>;
void setBackendFactoryForTests(BackendFactory factory);

} // namespace mediakeys

/// Ties the system's media controls to the player: shows what plays, and
/// passes the system's presses on as commandRequested(). The controls are
/// taken only once something has played (a player that has only started
/// leaves the keys to the music app the person was listening to), and let
/// go when this object goes (the window closes).
///
/// A press can reach the player twice: as a key of the window, while it has
/// the keys, and from the system, which may pass the same press on too.
/// Each press counts once: a press of the other way for the same thing
/// within kTwinMs is its twin, and is dropped.
///
/// The time between the two is counted from when the app was done acting
/// on the first (a file switched, the pause asked for) to when the second
/// reached the app: the system's press when the system passed it on
/// (Backend::pressed(): Windows calls it from a thread of its own as the
/// press comes; MPRIS and macOS on the app's thread, as it gets to them),
/// the window's key when the window's thread gets it. On a busy computer
/// the app can take longer than kTwinMs to act on the first, or to get
/// round to the second, which waits meanwhile; counted from when each was
/// handled, the second would count anew, and one press of Next skip two
/// files.
class MediaKeys : public QObject
{
    Q_OBJECT
public:
    /// Two reports of one press come this close together, the time the app
    /// was busy acting on the first left out; two presses of the same key
    /// by a person hardly ever do.
    static constexpr int kTwinMs = 500;

    /// `window`: the player's window (its native window is made when the
    /// controls are first taken, by then shown).
    explicit MediaKeys(QWidget *window, QObject *parent = nullptr);
    ~MediaKeys() override;

    /// What plays now. Cheap: the system hears only of a change (and of a
    /// jump in the file, a seek).
    void setNowPlaying(const mediakeys::NowPlaying &state);
    const mediakeys::NowPlaying &nowPlaying() const { return m_state; }

    /// A media key of the window's own (a key event): does `act` (what the
    /// key does), unless it is the twin of a press the system passed on
    /// just before, which has acted; then false, and `act` isn't called.
    bool windowKey(mediakeys::Command command, const std::function<void()> &act = {});

    /// The system's controls, once taken; else null.
    mediakeys::Backend *backend() const { return m_backend.get(); }

signals:
    /// The system asks for this: do what the same key of the window does.
    void commandRequested(mediakeys::Command command);

private:
    friend class mediakeys::Link;
    /// `arrived`: when the system passed the press on (clockMs()).
    void systemPress(mediakeys::Command command, qint64 arrived);
    /// Unless `command`, from this way, arrived at `arrived` (clockMs()),
    /// is the twin of a press of the other way just before (which is then
    /// used up): notes it, calls `act`, and returns true.
    bool press(mediakeys::Command command, bool fromSystem, qint64 arrived, const std::function<void()> &act);
    /// Milliseconds on a clock that every thread reads alike.
    static qint64 clockMs();

    QWidget *m_window = nullptr;
    std::unique_ptr<mediakeys::Backend> m_backend;
    std::shared_ptr<mediakeys::Link> m_link;
    bool m_tried = false;   // systemBackend() asked already (it may have none)
    mediakeys::NowPlaying m_state;
    mediakeys::NowPlaying m_shown;
    QElapsedTimer m_shownAt;

    struct Press
    {
        int family;   // play/pause, next or previous
        bool fromSystem;
        quint64 serial;
        qint64 done;   // when the app was done acting on it; kActing until then
    };
    static constexpr qint64 kActing = std::numeric_limits<qint64>::max();
    /// How long a press is kept for a twin that arrived in time but waits
    /// for the app's thread (which may be busy, or handle other input first).
    static constexpr qint64 kKeepMs = 10000;
    std::vector<Press> m_presses;
    quint64 m_serial = 0;
};
