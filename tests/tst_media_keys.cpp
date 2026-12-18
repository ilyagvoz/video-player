// The system's media controls (src/ui/MediaKeys.h): the media keys of a
// keyboard or headset with another app in front, and the system's panel of
// what plays. Here the part every system shares (when the controls are
// taken, what reaches the system, a press that comes twice) on a stand-in,
// then this system's own controls:
//   Windows: the System Media Transport Controls of a real (hidden) window,
//            read back from Windows (on the owner's PC; Wine has them only in
//            part);
//   macOS:   Now Playing, read back from MPNowPlayingInfoCenter;
//   Linux:   MPRIS on a session bus of its own (tst_media_keys_dbus), driven
//            the way the desktop and playerctl drive it.
// The player's window acting on the presses is tst_window's
// (systemMediaKeys*).

#include "FakeMediaControls.h"
#include "ui/MediaKeys.h"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

#include <thread>

#if defined(Q_OS_LINUX) && __has_include(<QDBusConnection>)
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingCall>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusVariant>
#define VP_TEST_MPRIS 1
#endif

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using mediakeys::Command;
using mediakeys::NowPlaying;

Q_DECLARE_METATYPE(mediakeys::Command)

namespace {

NowPlaying playing(const QString &title, bool hasNext = true)
{
    NowPlaying s;
    s.loaded = true;
    s.title = title;
    s.playing = true;
    s.video = true;
    s.canPlay = true;
    s.hasNext = hasNext;
    s.hasPrevious = true;
    s.duration = 30;
    s.position = 1;
    return s;
}

QList<Command> commands(const QSignalSpy &spy)
{
    QList<Command> list;
    for (const QList<QVariant> &args : spy)
        list.append(args.at(0).value<Command>());
    return list;
}

#ifdef Q_OS_WIN
bool underWine()
{
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}
#endif

/// Hears the player's PropertiesChanged and Seeked on the bus (MPRIS).
/// Made on every system: moc doesn't know which this is.
class PropertiesHeard : public QObject
{
    Q_OBJECT
public:
    QList<QVariantMap> changes;
    QList<qlonglong> seeks;   // microseconds
public slots:
    void changed(const QString &, const QVariantMap &properties, const QStringList &)
    {
        changes.append(properties);
    }
    void seeked(qlonglong position) { seeks.append(position); }
};

} // namespace

class TestMediaKeys : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { qRegisterMetaType<mediakeys::Command>(); }

    // With no session bus to be found (none named, none in the runtime
    // folder: a bare X session, ssh, a system service), the player leaves
    // D-Bus alone: Qt's first use of the session bus would start one
    // (dbus-launch, over X11), holding up the window's thread and leaving a
    // bus behind. Qt keeps its session connection, made or failed, for the
    // whole run: one that a look at the bus made here, with no bus to find,
    // would stay broken once the bus is named again. Runs first in
    // tst_media_keys_dbus, before anything else here uses the bus.
    void noSessionBusLeavesDBusAlone()
    {
#ifdef VP_TEST_MPRIS
        if (!qEnvironmentVariableIsSet("VP_DBUS_TEST"))
            QSKIP("runs in tst_media_keys_dbus, on a session bus of its own");
        mediakeys::setBackendFactoryForTests({});
        QTemporaryDir runtime;   // an empty runtime folder: no "bus" in it
        QVERIFY(runtime.isValid());
        QStringList names = {QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QStringLiteral("XDG_RUNTIME_DIR"),
                             QStringLiteral("DISPLAY"), QStringLiteral("WAYLAND_DISPLAY")};
        QHash<QString, QByteArray> saved;
        for (const QString &name : names) {
            if (qEnvironmentVariableIsSet(qPrintable(name)))
                saved.insert(name, qgetenv(qPrintable(name)));
            qunsetenv(qPrintable(name));
        }
        const auto restoreEnv = [&] {
            for (const QString &name : names) {
                if (saved.contains(name))
                    qputenv(qPrintable(name), saved.value(name));
                else
                    qunsetenv(qPrintable(name));
            }
        };
        auto restore = qScopeGuard(restoreEnv);
        QVERIFY(saved.contains(QStringLiteral("DBUS_SESSION_BUS_ADDRESS")));
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(runtime.path()));
        {
            MediaKeys keys(nullptr);
            keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
            QVERIFY(!keys.backend());
        }
        restore.dismiss();
        restoreEnv();
        // The bus is named again: Qt reaches it, as it does only if nothing
        // asked for it while there was none.
        QVERIFY2(QDBusConnection::sessionBus().isConnected(),
                 qPrintable(QStringLiteral("the session bus was looked for with none to find: ")
                            + QDBusConnection::sessionBus().lastError().message()));
#else
        QSKIP("MPRIS (Linux) only");
#endif
    }

    void init()
    {
        m_record = std::make_shared<FakeMediaControls::Record>();
        mediakeys::setBackendFactoryForTests(FakeMediaControls::factory(m_record));
    }
    void cleanup() { mediakeys::setBackendFactoryForTests({}); }

    // A player that has only started leaves the keys to the app the person
    // was listening to: the controls are taken at the first file that
    // plays, once, and the system hears of a change, not of each call.
    void theControlsAreTakenOnlyOnceSomethingPlays()
    {
        MediaKeys keys(nullptr);
        NowPlaying list;   // files in the list, none started
        list.canPlay = true;
        keys.setNowPlaying(list);
        keys.setNowPlaying(NowPlaying());
        QCOMPARE(m_record->made, 0);

        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        QCOMPARE(m_record->made, 1);
        QCOMPARE(m_record->shown.size(), 1);
        QCOMPARE(m_record->shown.last().title, QStringLiteral("Film.mp4"));
        QVERIFY(m_record->shown.last().playing);

        // The same again, and its clock running on as the panel's does:
        // nothing new.
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        QCOMPARE(m_record->shown.size(), 1);
        // A seek: the panel's clock jumps.
        NowPlaying seeked = playing(QStringLiteral("Film.mp4"));
        seeked.position = 20;
        keys.setNowPlaying(seeked);
        QCOMPARE(m_record->shown.size(), 2);
        QCOMPARE(m_record->shown.last().position, 20.0);
        // Paused, the next file, the last file, the end of the list.
        NowPlaying paused = seeked;
        paused.playing = false;
        keys.setNowPlaying(paused);
        QCOMPARE(m_record->shown.size(), 3);
        QVERIFY(!m_record->shown.last().playing);
        keys.setNowPlaying(playing(QStringLiteral("Next.mkv"), false));
        QCOMPARE(m_record->shown.size(), 4);
        QCOMPARE(m_record->shown.last().title, QStringLiteral("Next.mkv"));
        QVERIFY(!m_record->shown.last().hasNext);
        keys.setNowPlaying(list);
        QCOMPARE(m_record->shown.size(), 5);
        QVERIFY(!m_record->shown.last().loaded);
        QCOMPARE(m_record->made, 1);
    }

    // A system without controls (or that refused them) is asked once.
    void aSystemWithNoControlsIsAskedOnce()
    {
        int asked = 0;
        mediakeys::setBackendFactoryForTests([&asked](WId) {
            ++asked;
            return std::unique_ptr<mediakeys::Backend>();
        });
        MediaKeys keys(nullptr);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        keys.setNowPlaying(playing(QStringLiteral("Next.mkv")));
        QCOMPARE(asked, 1);
        QVERIFY(!keys.backend());
        // The window's own keys still count.
        QVERIFY(keys.windowKey(Command::Next));
    }

    // The system's press comes out as commandRequested(), on the app's own
    // thread, also when the system pressed on a thread of its own (Windows
    // does).
    void aPressOfTheSystemsIsPassedOn()
    {
        MediaKeys keys(nullptr);
        QSignalSpy asked(&keys, &MediaKeys::commandRequested);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        QVERIFY(m_record->current);
        m_record->current->press(Command::Pause);
        QCOMPARE(asked.size(), 0);   // after the press returns, never inside it
        QTRY_COMPARE(asked.size(), 1);
        QThread *mine = QThread::currentThread();
        QThread *seen = nullptr;
        connect(&keys, &MediaKeys::commandRequested, this, [&seen] { seen = QThread::currentThread(); });
        std::thread other([fake = m_record->current] { fake->press(Command::Next); });
        other.join();
        QTRY_COMPARE(asked.size(), 2);
        QCOMPARE(seen, mine);
        QCOMPARE(commands(asked), QList<Command>({Command::Pause, Command::Next}));
    }

    // Pressed as the window closes: the press goes with it.
    void aPressAsTheWindowClosesIsDropped()
    {
        auto keys = std::make_unique<MediaKeys>(nullptr);
        int heard = 0;
        connect(keys.get(), &MediaKeys::commandRequested, this, [&heard] { ++heard; });
        keys->setNowPlaying(playing(QStringLiteral("Film.mp4")));
        m_record->current->press(Command::Next);
        keys.reset();
        QVERIFY(!m_record->current);   // the controls went with it
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QCOMPARE(heard, 0);
    }

    // One press can reach the player twice: as a key of the window, which
    // has the keys, and from the system, which passes it on too. It counts
    // once, which way first; a press of another key, or a second press,
    // counts.
    void aPressThatComesBothWaysCountsOnce()
    {
        MediaKeys keys(nullptr);
        QSignalSpy asked(&keys, &MediaKeys::commandRequested);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        FakeMediaControls *system = m_record->current;

        // The window's key first: the system's Next after it is its twin.
        QVERIFY(keys.windowKey(Command::Next));
        system->press(Command::Next);
        QTest::qWait(50);
        QCOMPARE(asked.size(), 0);

        // The system's first: the window's key after it is the twin.
        system->press(Command::Previous);
        QTRY_COMPARE(asked.size(), 1);
        QVERIFY(!keys.windowKey(Command::Previous));

        // Windows sends the play/pause key as Play or Pause, the window
        // sees it as Play/Pause: one press still.
        QVERIFY(keys.windowKey(Command::PlayPause));
        system->press(Command::Pause);
        QTest::qWait(50);
        QCOMPARE(asked.size(), 1);

        // Another key is no twin.
        QVERIFY(keys.windowKey(Command::Next));
        system->press(Command::Previous);
        QTRY_COMPARE(asked.size(), 2);
        // Two presses from the same way are two presses, and each finds
        // its own twin.
        system->press(Command::Next);
        system->press(Command::Next);
        QTRY_COMPARE(asked.size(), 3);   // the first was the twin of the window's Next above
        QVERIFY(!keys.windowKey(Command::Next));
        QVERIFY(keys.windowKey(Command::Next));
        QCOMPARE(commands(asked), QList<Command>({Command::Previous, Command::Previous, Command::Next}));
    }

    // A busy computer, where the app's thread gets to the second report of
    // a press only after kTwinMs: it is still the twin.
    void aPressThatWaitedOnABusyComputerIsStillATwin()
    {
        MediaKeys keys(nullptr);
        QSignalSpy asked(&keys, &MediaKeys::commandRequested);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        FakeMediaControls *system = m_record->current;
        const auto busy = [] { QThread::msleep(MediaKeys::kTwinMs + 100); };

        // The system passed the press on as the window's key came (Windows,
        // from a thread of its own), and the app's thread was busy with other
        // work before it got to it: it counts from when the system passed it
        // on.
        // Meanwhile another key of the window's came, and was handled first
        // (Windows hands the window its input ahead of the app's queue): it
        // leaves the waiting twin its press.
        QVERIFY(keys.windowKey(Command::Next));
        std::thread([system] { system->press(Command::Next); }).join();
        busy();
        QVERIFY(keys.windowKey(Command::PlayPause));
        QTest::qWait(50);
        QCOMPARE(asked.size(), 0);

        // The system's first, and the app slow to act on it: the window's
        // key, which waited meanwhile, counts from when the app was done. It
        // doesn't act.
        const auto slow = connect(&keys, &MediaKeys::commandRequested, this, busy);
        system->press(Command::Previous);
        QTRY_COMPARE(asked.size(), 1);
        disconnect(slow);
        bool acted = false;
        QVERIFY(!keys.windowKey(Command::Previous, [&acted] { acted = true; }));
        QVERIFY(!acted);
        // A key that counts acts, once.
        int acts = 0;
        QVERIFY(keys.windowKey(Command::PlayPause, [&acts] { ++acts; }));
        QCOMPARE(acts, 1);
    }

    // A press of the other way after kTwinMs is a new press.
    void aLaterPressIsNoTwin()
    {
        MediaKeys keys(nullptr);
        QSignalSpy asked(&keys, &MediaKeys::commandRequested);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        QVERIFY(keys.windowKey(Command::Next));
        QTest::qWait(MediaKeys::kTwinMs + 100);
        m_record->current->press(Command::Next);
        QTRY_COMPARE(asked.size(), 1);
    }

    // This system's own controls, with the real window of a player: they
    // take what plays and show it, as the system itself reads it back.
    void theSystemsControlsShowWhatPlays()
    {
        mediakeys::setBackendFactoryForTests({});
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // A window of the system's own (Windows ties the controls to it),
        // never shown: nothing comes up on screen in a lite run.
        QWidget window;
        window.setAttribute(Qt::WA_NativeWindow);
        QVERIFY(window.winId());
        MediaKeys keys(&window);
        keys.setNowPlaying(playing(QStringLiteral("Film.mp4")));
        mediakeys::Backend *backend = keys.backend();
#ifdef Q_OS_WIN
        QCOMPARE(mediakeys::systemBackendName(), "windows");
        if (!backend && underWine())
            QSKIP("Wine refused the System Media Transport Controls (logged above); the owner's PC checks them");
#else
        QCOMPARE(mediakeys::systemBackendName(), "macos");
#endif
        QVERIFY(backend);
        QVariantMap view = backend->systemView();
#ifdef Q_OS_WIN
        if (underWine() && view.contains(QStringLiteral("error")))
            QSKIP(qPrintable(QStringLiteral("Wine has the controls only in part: ") + view.value("error").toString()));
#endif
        QVERIFY2(!view.contains(QStringLiteral("error")), qPrintable(view.value("error").toString()));
        QCOMPARE(view.value("title").toString(), QStringLiteral("Film.mp4"));
        QCOMPARE(view.value("status").toString(), QStringLiteral("playing"));
        QCOMPARE(view.value("next").toBool(), true);
        QCOMPARE(view.value("previous").toBool(), true);
        QCOMPARE(view.value("play").toBool(), true);
        QCOMPARE(view.value("pause").toBool(), true);

        NowPlaying last = playing(QStringLiteral("Last.flac"), false);
        last.playing = false;
        last.video = false;
        keys.setNowPlaying(last);
        view = backend->systemView();
        QCOMPARE(view.value("title").toString(), QStringLiteral("Last.flac"));
        QCOMPARE(view.value("status").toString(), QStringLiteral("paused"));
        QCOMPARE(view.value("next").toBool(), false);

        NowPlaying ended;   // the list played out
        ended.canPlay = true;
        keys.setNowPlaying(ended);
        view = backend->systemView();
        QCOMPARE(view.value("status").toString(), QStringLiteral("stopped"));
        QCOMPARE(view.value("pause").toBool(), false);
        QCOMPARE(view.value("play").toBool(), true);
        QVERIFY2(!view.contains(QStringLiteral("error")), qPrintable(view.value("error").toString()));
#elif defined(VP_TEST_MPRIS)
        if (!qEnvironmentVariableIsSet("VP_DBUS_TEST"))
            QSKIP("runs in tst_media_keys_dbus, on a session bus of its own");
        QCOMPARE(mediakeys::systemBackendName(), "mpris");
        auto keys = std::make_unique<MediaKeys>(nullptr);
        QSignalSpy asked(keys.get(), &MediaKeys::commandRequested);
        keys->setNowPlaying(playing(QStringLiteral("Film.mp4")));
        QVERIFY(keys->backend());
        const QString service = keys->backend()->systemView().value(QStringLiteral("service")).toString();
        QVERIFY2(service.startsWith(QStringLiteral("org.mpris.MediaPlayer2.")), qPrintable(service));

        // The desktop's side: a connection of its own.
        QDBusConnection desktop = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("desktop"));
        QVERIFY2(desktop.isConnected(), qPrintable(desktop.lastError().message()));
        QVERIFY(desktop.interface()->isServiceRegistered(service));
        const QString path = QStringLiteral("/org/mpris/MediaPlayer2");
        const QString player = QStringLiteral("org.mpris.MediaPlayer2.Player");
        // The player answers on this thread: a call that waited here would
        // wait for itself.
        const auto ask = [&](const QDBusMessage &call) {
            QDBusPendingCall pending = desktop.asyncCall(call);
            if (!QTest::qWaitFor([&pending] { return pending.isFinished(); }, 5000))
                return QDBusMessage();
            return pending.reply();
        };
        const auto get = [&](const QString &interface, const QString &name) {
            QDBusMessage call = QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"),
                                                               QStringLiteral("Get"));
            call << interface << name;
            const QDBusMessage reply = ask(call);
            if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
                return QVariant();
            return reply.arguments().first().value<QDBusVariant>().variant();
        };
        const auto metadata = [&] {
            return qdbus_cast<QVariantMap>(get(player, QStringLiteral("Metadata")).value<QDBusArgument>());
        };
        QCOMPARE(get(QStringLiteral("org.mpris.MediaPlayer2"), QStringLiteral("Identity")).toString(),
                 QStringLiteral("Video Player"));
        QCOMPARE(get(player, QStringLiteral("PlaybackStatus")).toString(), QStringLiteral("Playing"));
        QCOMPARE(metadata().value(QStringLiteral("xesam:title")).toString(), QStringLiteral("Film.mp4"));
        QCOMPARE(metadata().value(QStringLiteral("mpris:length")).toLongLong(), 30000000LL);
        QCOMPARE(get(player, QStringLiteral("CanGoNext")).toBool(), true);
        QCOMPARE(get(player, QStringLiteral("CanPause")).toBool(), true);
        QCOMPARE(get(player, QStringLiteral("CanSeek")).toBool(), false);
        // Where it is runs on while it plays, as the panel asks now and then.
        const qlonglong at = get(player, QStringLiteral("Position")).toLongLong();
        QVERIFY2(at >= 1000000, qPrintable(QString::number(at)));
        QTest::qWait(400);
        const qlonglong later = get(player, QStringLiteral("Position")).toLongLong();
        QVERIFY2(later >= at + 300000, qPrintable(QStringLiteral("%1 then %2").arg(at).arg(later)));

        // A jump in the file (a seek) is one the panel can't guess from its
        // own clock: it hears Seeked, with where the file is now.
        PropertiesHeard heard;
        QVERIFY(desktop.connect(service, path, player, QStringLiteral("Seeked"), &heard, SLOT(seeked(qlonglong))));
        NowPlaying seeked = playing(QStringLiteral("Film.mp4"));
        seeked.position = 20;
        keys->setNowPlaying(seeked);
        QTRY_COMPARE(heard.seeks.size(), 1);
        QVERIFY2(heard.seeks.first() >= 20000000 && heard.seeks.first() < 21000000,
                 qPrintable(QString::number(heard.seeks.first())));
        QVERIFY(get(player, QStringLiteral("Position")).toLongLong() >= 20000000);

        // The desktop's media keys (and playerctl) call these.
        for (const char *method : {"Next", "Previous", "PlayPause", "Pause", "Play", "Stop"}) {
            const QDBusMessage reply = ask(QDBusMessage::createMethodCall(service, path, player, QString::fromLatin1(method)));
            QVERIFY2(reply.type() == QDBusMessage::ReplyMessage, qPrintable(QString::fromLatin1(method) + reply.errorMessage()));
        }
        QTRY_COMPARE(asked.size(), 6);
        QCOMPARE(commands(asked), QList<Command>({Command::Next, Command::Previous, Command::PlayPause, Command::Pause,
                                                  Command::Play, Command::Pause}));

        // A change is told to the panel as it happens, each property that
        // changed in the news itself: the panel shows what it hears, it
        // doesn't ask again.
        QVERIFY(desktop.connect(service, path, QStringLiteral("org.freedesktop.DBus.Properties"),
                                QStringLiteral("PropertiesChanged"), &heard,
                                SLOT(changed(QString, QVariantMap, QStringList))));
        NowPlaying last = playing(QStringLiteral("Last.flac"), false);
        last.playing = false;
        keys->setNowPlaying(last);
        QTRY_VERIFY(!heard.changes.isEmpty());
        // Paused, it stays put.
        const qlonglong paused = get(player, QStringLiteral("Position")).toLongLong();
        QTest::qWait(300);
        QCOMPARE(get(player, QStringLiteral("Position")).toLongLong(), paused);
        const QVariantMap news = heard.changes.last();
        QCOMPARE(news.value(QStringLiteral("PlaybackStatus")).toString(), QStringLiteral("Paused"));
        QVERIFY2(news.contains(QStringLiteral("CanGoNext")), qPrintable(news.keys().join(QLatin1Char(' '))));
        QCOMPARE(news.value(QStringLiteral("CanGoNext")).toBool(), false);
        QVERIFY2(news.contains(QStringLiteral("Metadata")), qPrintable(news.keys().join(QLatin1Char(' '))));
        QCOMPARE(qdbus_cast<QVariantMap>(news.value(QStringLiteral("Metadata")).value<QDBusArgument>())
                     .value(QStringLiteral("xesam:title")).toString(),
                 QStringLiteral("Last.flac"));
        QCOMPARE(heard.seeks.size(), 1);   // a new file is no seek
        QCOMPARE(metadata().value(QStringLiteral("xesam:title")).toString(), QStringLiteral("Last.flac"));
        QCOMPARE(get(player, QStringLiteral("CanGoNext")).toBool(), false);

        NowPlaying ended;
        ended.canPlay = true;
        keys->setNowPlaying(ended);
        QTRY_COMPARE(get(player, QStringLiteral("PlaybackStatus")).toString(), QStringLiteral("Stopped"));
        QCOMPARE(get(player, QStringLiteral("CanPause")).toBool(), false);

        // The window closes: the player leaves the panel.
        keys.reset();
        QTRY_VERIFY(!desktop.interface()->isServiceRegistered(service));
#else
        QSKIP("no system media controls in this build");
#endif
    }

private:
    std::shared_ptr<FakeMediaControls::Record> m_record;
};

QTEST_MAIN(TestMediaKeys)
#include "tst_media_keys.moc"
