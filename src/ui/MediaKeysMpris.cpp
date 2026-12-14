#include "ui/MediaKeysSystem.h"

// Linux: MPRIS (the Media Player Remote Interfacing Specification) on the
// session bus. The desktop's media keys and its media panel (GNOME, KDE,
// and the playerctl command) find the player there, show its file and press
// its buttons. https://specifications.freedesktop.org/mpris-spec/latest/
//
// Only what the window's buttons do: play, pause, next, previous. No seek,
// volume, raise or quit from outside (Can* false), as on Windows and the Mac.

#include <QCoreApplication>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QStringList>

#include <algorithm>

namespace mediakeys {
namespace {

const QString kObjectPath = QStringLiteral("/org/mpris/MediaPlayer2");
const QString kPlayerInterface = QStringLiteral("org.mpris.MediaPlayer2.Player");

class MprisBackend;

/// org.mpris.MediaPlayer2: who the player is.
class MprisRoot : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
    Q_PROPERTY(bool CanQuit READ no)
    Q_PROPERTY(bool CanRaise READ no)
    Q_PROPERTY(bool HasTrackList READ no)
    Q_PROPERTY(QString Identity READ identity)
    Q_PROPERTY(QStringList SupportedUriSchemes READ none)
    Q_PROPERTY(QStringList SupportedMimeTypes READ none)
public:
    explicit MprisRoot(QObject *parent) : QDBusAbstractAdaptor(parent) {}
    bool no() const { return false; }
    QString identity() const { return QStringLiteral("Video Player"); }
    QStringList none() const { return {}; }
public slots:
    void Raise() {}
    void Quit() {}
};

/// org.mpris.MediaPlayer2.Player: what plays, and its buttons.
class MprisPlayer : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ playbackStatus)
    Q_PROPERTY(double Rate READ one)
    Q_PROPERTY(double MinimumRate READ one)
    Q_PROPERTY(double MaximumRate READ one)
    Q_PROPERTY(double Volume READ one)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(qlonglong Position READ position)
    Q_PROPERTY(bool CanGoNext READ canGoNext)
    Q_PROPERTY(bool CanGoPrevious READ canGoPrevious)
    Q_PROPERTY(bool CanPlay READ canPlay)
    Q_PROPERTY(bool CanPause READ canPause)
    Q_PROPERTY(bool CanSeek READ no)
    Q_PROPERTY(bool CanControl READ yes)
public:
    MprisPlayer(QObject *parent, const Backend *backend) : QDBusAbstractAdaptor(parent), m_backend(backend) {}

    NowPlaying state;

    QString playbackStatus() const
    {
        if (!state.loaded)
            return QStringLiteral("Stopped");
        return state.playing ? QStringLiteral("Playing") : QStringLiteral("Paused");
    }
    QVariantMap metadata() const
    {
        QVariantMap map;
        if (!state.loaded) {
            map.insert(QStringLiteral("mpris:trackid"),
                       QVariant::fromValue(QDBusObjectPath(QStringLiteral("/org/mpris/MediaPlayer2/TrackList/NoTrack"))));
            return map;
        }
        map.insert(QStringLiteral("mpris:trackid"),
                   QVariant::fromValue(QDBusObjectPath(QStringLiteral("/org/videoplayer/track/%1").arg(trackId))));
        map.insert(QStringLiteral("xesam:title"), state.title);
        if (state.duration > 0)
            map.insert(QStringLiteral("mpris:length"), qlonglong(state.duration * 1e6));
        return map;
    }
    /// Where it is now: from the last show(), on by the time since while
    /// it plays (MediaKeys passes on only jumps, not each tick).
    qlonglong position() const
    {
        double seconds = state.position;
        if (state.loaded && state.playing && since.isValid())
            seconds += since.elapsed() / 1000.0;
        if (state.duration > 0)
            seconds = std::min(seconds, state.duration);
        return qlonglong(seconds * 1e6);
    }
    bool canGoNext() const { return state.hasNext; }
    bool canGoPrevious() const { return state.hasPrevious; }
    bool canPlay() const { return state.canPlay; }
    bool canPause() const { return state.loaded; }
    bool no() const { return false; }
    bool yes() const { return true; }
    double one() const { return 1.0; }

    int trackId = 0;   // a new one for each file
    QElapsedTimer since;   // since the last show()

public slots:
    void Play() { m_backend->pressed(Command::Play); }
    void Pause() { m_backend->pressed(Command::Pause); }
    void PlayPause() { m_backend->pressed(Command::PlayPause); }
    // Stop as Pause: the window has no Stop, and a stopped list would lose
    // its place.
    void Stop() { m_backend->pressed(Command::Pause); }
    void Next() { m_backend->pressed(Command::Next); }
    void Previous() { m_backend->pressed(Command::Previous); }
    void Seek(qlonglong) {}
    void SetPosition(const QDBusObjectPath &, qlonglong) {}
    void OpenUri(const QString &) {}

signals:
    void Seeked(qlonglong position);

private:
    const Backend *m_backend;
};

class MprisBackend : public Backend
{
public:
    MprisBackend() : m_bus(QDBusConnection::sessionBus()) {}
    ~MprisBackend() override
    {
        if (!m_service.isEmpty()) {
            m_bus.unregisterObject(kObjectPath);
            m_bus.unregisterService(m_service);
        }
    }

    bool start()
    {
        if (!m_bus.isConnected())
            return false;
        new MprisRoot(&m_object);
        m_player = new MprisPlayer(&m_object, this);
        if (!m_bus.registerObject(kObjectPath, &m_object, QDBusConnection::ExportAdaptors)) {
            qWarning("Media keys: MPRIS object refused: %s", qPrintable(m_bus.lastError().message()));
            return false;
        }
        // One name per running copy, as the specification asks.
        const QString service = QStringLiteral("org.mpris.MediaPlayer2.VideoPlayer.instance%1")
                                    .arg(QCoreApplication::applicationPid());
        if (!m_bus.registerService(service)) {
            qWarning("Media keys: MPRIS name refused: %s", qPrintable(m_bus.lastError().message()));
            m_bus.unregisterObject(kObjectPath);
            return false;
        }
        m_service = service;
        return true;
    }

    void show(const NowPlaying &state) override
    {
        const NowPlaying before = m_player->state;
        if (state.loaded && (state.title != before.title || !before.loaded))
            ++m_player->trackId;
        m_player->state = state;
        m_player->since.start();
        QVariantMap changed;
        if (state.loaded != before.loaded || state.playing != before.playing)
            changed.insert(QStringLiteral("PlaybackStatus"), m_player->playbackStatus());
        if (state.loaded != before.loaded || state.title != before.title || state.duration != before.duration)
            changed.insert(QStringLiteral("Metadata"), m_player->metadata());
        if (state.hasNext != before.hasNext)
            changed.insert(QStringLiteral("CanGoNext"), state.hasNext);
        if (state.hasPrevious != before.hasPrevious)
            changed.insert(QStringLiteral("CanGoPrevious"), state.hasPrevious);
        if (state.canPlay != before.canPlay)
            changed.insert(QStringLiteral("CanPlay"), state.canPlay);
        if (state.loaded != before.loaded)
            changed.insert(QStringLiteral("CanPause"), state.loaded);
        if (!changed.isEmpty()) {
            QDBusMessage signal = QDBusMessage::createSignal(
                kObjectPath, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
            signal << kPlayerInterface << changed << QStringList();
            m_bus.send(signal);
        }
        // Nothing else changed: MediaKeys passes that on only for a jump
        // in the file (a seek), which the panel can't guess.
        if (state.loaded && state.sameShow(before))
            emit m_player->Seeked(m_player->position());
    }

    QVariantMap systemView() const override
    {
        return {{QStringLiteral("service"), m_service}};
    }

private:
    QDBusConnection m_bus;
    QObject m_object;
    MprisPlayer *m_player = nullptr;
    QString m_service;
};

} // namespace

std::unique_ptr<Backend> makeSystemBackend(WId)
{
    // Only a session bus that is there already: with none, Qt's first use of
    // the session bus starts one (dbus-launch, over X11), which takes the
    // window's thread for a moment and leaves a bus behind for nothing.
    if (qEnvironmentVariableIsEmpty("DBUS_SESSION_BUS_ADDRESS")
        && !QFileInfo::exists(qEnvironmentVariable("XDG_RUNTIME_DIR") + QStringLiteral("/bus")))
        return {};
    auto backend = std::make_unique<MprisBackend>();
    if (!backend->start())
        return {};
    return backend;
}

const char *systemName()
{
    return "mpris";
}

} // namespace mediakeys

#include "MediaKeysMpris.moc"
