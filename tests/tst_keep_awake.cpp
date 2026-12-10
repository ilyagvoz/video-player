// The screen stays on while a video plays (power/KeepAwake.h): the rule, the
// rule applied to a real player (headless) with a stand-in for the system's
// request that counts what is asked, and each system's own request: on
// Linux against a stand-in screen saver on a D-Bus session bus of the test's
// own (the test tst_keep_awake_dbus), on Windows and macOS against the
// system itself.

#include "player/MpvPlayer.h"
#include "power/KeepAwake.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <memory>

// The system's own request is checked on each system (the guards are the
// compiler's own names, which moc sees as the compiler does).
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(__APPLE__)
#  define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0
#  include <CoreFoundation/CoreFoundation.h>
#  include <IOKit/pwr_mgt/IOPMLib.h>
#  include <unistd.h>
#elif defined(VP_HAVE_QTDBUS)
#  include <QDBusConnection>
#  include <QDBusConnectionInterface>
#  include <QDBusContext>
#  include <QDBusMessage>
#  include <QSet>
#  include <QTimer>
#endif

namespace {

QString media(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}
constexpr int kTimeoutMs = 10000;

// What was asked of the stand-in for the system.
struct Requests
{
    int holds = 0;
    int releases = 0;
    int held = 0;             // holds not yet released
    int mostHeld = 0;         // the most ever held at once
    bool outOfTurn = false;   // a hold while held, or a release while not
};

// Stands in for the system's request, and counts.
class CountingBackend final : public keepawake::Backend
{
public:
    explicit CountingBackend(std::shared_ptr<Requests> r) : m_r(std::move(r)) {}
    void hold() override
    {
        ++m_r->holds;
        if (m_r->held != 0)
            m_r->outOfTurn = true;
        m_r->mostHeld = std::max(m_r->mostHeld, ++m_r->held);
    }
    void release() override
    {
        ++m_r->releases;
        if (m_r->held != 1)
            m_r->outOfTurn = true;
        --m_r->held;
    }

private:
    std::shared_ptr<Requests> m_r;
};

// A player with sound going nowhere, watched by a KeepAwake that asks the
// stand-in.
struct Watched
{
    std::shared_ptr<Requests> requests = std::make_shared<Requests>();
    std::unique_ptr<MpvPlayer> player = std::make_unique<MpvPlayer>(MpvPlayer::Mode::Headless);
    std::unique_ptr<KeepAwake> awake =
        std::make_unique<KeepAwake>(player.get(), std::make_unique<CountingBackend>(requests));

    bool playing(const char *name) const
    {
        return player->currentFile() == media(name) && !player->isIdle() && !player->isPaused()
               && player->isVideoSizeSettled() && player->position() > 0.1;
    }
};

#if defined(VP_HAVE_QTDBUS)
// A screen saver as the desktop has it, on the test's own session bus.
class FakeScreenSaver : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.ScreenSaver")
public:
    QSet<uint> active;          // cookies not yet ended
    QStringList calls;          // "Inhibit <app>", "UnInhibit <cookie>"
    int answerAfterMs = 0;      // a screen saver slow to answer
    uint nextCookie = 41;

public slots:
    uint Inhibit(const QString &app, const QString &reason)
    {
        Q_UNUSED(reason);
        calls << QStringLiteral("Inhibit ") + app;
        const uint cookie = ++nextCookie;
        active.insert(cookie);
        if (answerAfterMs > 0) {
            setDelayedReply(true);
            const QDBusMessage call = message();
            QDBusConnection bus = connection();
            QTimer::singleShot(answerAfterMs, this, [call, bus, cookie]() mutable {
                bus.send(call.createReply(QVariant::fromValue(cookie)));
            });
        }
        return cookie;
    }
    void UnInhibit(uint cookie)
    {
        calls << QStringLiteral("UnInhibit ") + QString::number(cookie);
        active.remove(cookie);
    }
};
#endif

} // namespace

class TestKeepAwake : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qRegisterMetaType<MpvPlayer::EndReason>();
    }

    // Only a moving picture that plays keeps the screen on.
    void rule()
    {
        for (int bits = 0; bits < 8; ++bits) {
            keepawake::PlayState s;
            s.loaded = bits & 1;
            s.paused = bits & 2;
            s.movingPicture = bits & 4;
            QCOMPARE(keepawake::wanted(s), bits == (1 | 4));
        }
    }

    // Held while a video plays; let go on pause, held again on play, let go
    // when stopped.
    void heldWhileAVideoPlays()
    {
        Watched w;
        QSignalSpy changed(w.awake.get(), &KeepAwake::heldChanged);
        QVERIFY(!w.awake->isHeld());
        w.player->load(media("clip_30s.mp4"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->held, 1);
        QVERIFY(!changed.isEmpty() && changed.last().at(0).toBool());

        w.player->pause();
        QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->held, 0);

        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
        // A seek is no pause: the screen stays on through it.
        const int releases = w.requests->releases;
        w.player->seekTo(20, true);
        QTRY_VERIFY_WITH_TIMEOUT(w.player->position() > 19.5 && !w.player->isSeeking(), kTimeoutMs);
        QCOMPARE(w.requests->releases, releases);
        QVERIFY(w.awake->isHeld());

        w.player->stop();
        QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->held, 0);
        QCOMPARE(w.requests->mostHeld, 1);
        QVERIFY(!w.requests->outOfTurn);
    }

    // Sound alone, also with a cover picture, lets the screen sleep.
    void soundAloneIsNotHeld_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("song") << QStringLiteral("tone.opus");
        QTest::newRow("song with a cover (mp3)") << QStringLiteral("tone_cover.mp3");
        QTest::newRow("song with a cover (flac)") << QStringLiteral("tone_cover.flac");
    }
    void soundAloneIsNotHeld()
    {
        QFETCH(QString, file);
        Watched w;
        w.player->load(media(file.toUtf8().constData()));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.playing(file.toUtf8().constData()), kTimeoutMs);
        QTest::qWait(200);
        QVERIFY(!w.awake->isHeld());
        QCOMPARE(w.requests->holds, 0);
        QVERIFY(!w.awake->state().movingPicture);
    }

    // A list that goes from a film to a song and back: let go for the song,
    // held again for the film; from one film to the next with no gap.
    void playlistFromFilmToSongAndBack()
    {
        Watched w;
        w.player->load(media("clip_30s.mp4"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("clip_30s.mp4") && w.awake->isHeld(), kTimeoutMs);

        w.player->load(media("h264_640x360.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("h264_640x360.mp4"), kTimeoutMs);
        QVERIFY(w.awake->isHeld());
        QCOMPARE(w.requests->holds, 1);      // never let go between the two films
        QCOMPARE(w.requests->releases, 0);

        // The song (2 s, with a cover) plays at a quarter speed, so it is
        // still playing when the screen is let go: let go because it is
        // sound alone, not because it, or the film before, ended.
        QSignalSpy idled(w.player.get(), &MpvPlayer::idleChanged);
        w.player->setMpvProperty(QStringLiteral("speed"), 0.25);
        w.player->load(media("tone_cover.m4a"));
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("tone_cover.m4a"), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
        QVERIFY2(!w.player->isIdle() && !w.player->isPaused() && !w.player->isAtEnd()
                     && w.player->position() < 1.8,
                 qPrintable(QStringLiteral("let go only at %1 s of the song").arg(w.player->position())));
        for (const QList<QVariant> &args : idled)
            QVERIFY2(!args.at(0).toBool(), "went idle between the film and the song");
        w.player->setMpvProperty(QStringLiteral("speed"), 1.0);

        w.player->load(media("clip_30s.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("clip_30s.mp4") && w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->holds, 2);
        QCOMPARE(w.requests->releases, 1);
        QCOMPARE(w.requests->mostHeld, 1);
        QVERIFY(!w.requests->outOfTurn);
    }

    // The watcher never waits for mpv. It reads the picture as a file's
    // first picture is shown, when mpv's core is still busy starting the
    // decoders and the video output: a plain read (getMpvProperty()) waits
    // for it then, 0.2-0.5 s on a busy computer, and the window stops
    // answering meanwhile (tst_big_folder's bar is 250 ms). Here every plain
    // read waits 500 ms, as on such a computer: the watcher's own work at
    // each report of the picture stays far below that, from a film to a
    // song and back, and the screen is still held and let go as before.
    void neverWaitsForMpv()
    {
        MpvPlayer::setReadDelayForTests(500);
        const auto undo = qScopeGuard([] { MpvPlayer::setReadDelayForTests(0); });
        auto requests = std::make_shared<Requests>();
        MpvPlayer player(MpvPlayer::Mode::Headless);
        // Slots run in the order they were connected: these two go around
        // the watcher's own.
        QElapsedTimer clock;
        qint64 longest = 0;
        int reports = 0;
        const auto before = [&] { clock.start(); };
        const auto after = [&] {
            longest = std::max(longest, clock.elapsed());
            ++reports;
        };
        connect(&player, &MpvPlayer::videoSizeSettled, this, before);
        connect(&player, &MpvPlayer::videoSizeChanged, this, before);
        KeepAwake awake(&player, std::make_unique<CountingBackend>(requests));
        connect(&player, &MpvPlayer::videoSizeSettled, this, after);
        connect(&player, &MpvPlayer::videoSizeChanged, this, after);
        const auto playing = [&](const char *name) {
            return player.currentFile() == media(name) && !player.isIdle() && !player.isPaused()
                   && player.isVideoSizeSettled() && player.position() > 0.1;
        };

        player.load(media("clip_30s.mp4"));
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(playing("clip_30s.mp4") && awake.isHeld(), kTimeoutMs);

        // The song (with a cover) at a quarter speed: let go while it still
        // plays, by the answer about its picture.
        player.setMpvProperty(QStringLiteral("speed"), 0.25);
        player.load(media("tone_cover.m4a"));
        QTRY_VERIFY_WITH_TIMEOUT(playing("tone_cover.m4a"), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(!awake.isHeld(), kTimeoutMs);
        QVERIFY2(!player.isIdle() && !player.isPaused() && !player.isAtEnd() && player.position() < 1.8,
                 qPrintable(QStringLiteral("let go only at %1 s of the song").arg(player.position())));
        player.setMpvProperty(QStringLiteral("speed"), 1.0);

        player.load(media("clip_30s.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(playing("clip_30s.mp4") && awake.isHeld(), kTimeoutMs);
        QCOMPARE(requests->holds, 2);
        QCOMPARE(requests->releases, 1);
        QVERIFY(!requests->outOfTurn);

        QVERIFY(reports >= 3);
        QVERIFY2(longest < 100, qPrintable(QStringLiteral("the watcher held the window for %1 ms at a report of the "
                                                          "picture: it waited for mpv").arg(longest)));
    }

    // An answer about the picture that comes only after its file has gone, or
    // after it was stopped, is dropped (KeepAwake::readPicture()). The answers
    // are held back (MpvPlayer::holdReadAnswersForTests()), as mpv can be that
    // late on a busy computer: the film's answer ("a moving picture") comes
    // only once a song (with a cover) has started after it, or right as the
    // film is stopped, before a song starts. Either way it must not keep the
    // screen on, not even for a moment, while the song plays. Each row fails
    // if its half of the check is taken out: the file's generation, or idle.
    // The holding needs a test build (MpvPlayer.h, vp_add_test's HOOKS).
    void lateAnswerForAFileGoneIsDropped_data()
    {
        QTest::addColumn<bool>("stopFirst");
        QTest::newRow("a song next") << false;
        QTest::newRow("stopped, then a song") << true;
    }
    void lateAnswerForAFileGoneIsDropped()
    {
        QFETCH(bool, stopFirst);
        Watched w;
        const auto undo = qScopeGuard([&] { w.player->holdReadAnswersForTests(false); });
        w.player->holdReadAnswersForTests(true);

        // The film plays; its answer waits, so the screen isn't held yet.
        w.player->load(media("clip_30s.mp4"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("clip_30s.mp4") && w.player->heldReadAnswersForTests() >= 1,
                                 kTimeoutMs);
        QVERIFY(!w.awake->isHeld());

        if (stopFirst) {
            // The film's answer comes as the player reports it has stopped,
            // right after the watcher's own slot (slots run in the order
            // they were connected), while the film's picture size is still
            // reported (mpv drops it a moment later). The watcher asks again
            // when the size goes: that answer is held back until the song
            // has started, so it can't put things right before then.
            // The row fails if the answer wasn't passed at the stop, or the
            // size was gone by then: a moving picture needs a picture size
            // (KeepAwake::readPicture()), so the answer would count as none
            // with or without the check on stopping, and the row would test
            // nothing.
            bool passedAtStop = false;
            bool sizeAtStop = false;
            const QMetaObject::Connection atStop =
                connect(w.player.get(), &MpvPlayer::idleChanged, this, [&](bool idle) {
                    if (idle && w.player->heldReadAnswersForTests() > 0) {
                        passedAtStop = true;
                        sizeAtStop = w.player->videoSize().isValid();
                        w.player->passReadAnswersForTests();
                    }
                });
            // Only this stop: passedAtStop and sizeAtStop are gone after this block.
            const auto disconnectAtStop = qScopeGuard([&] { disconnect(atStop); });
            w.player->stop();
            QTRY_VERIFY_WITH_TIMEOUT(w.player->isIdle() && !w.player->videoSize().isValid(), kTimeoutMs);
            QVERIFY(!w.awake->isHeld());
            QVERIFY2(!w.awake->state().movingPicture,
                     "the answer about the film, come after it stopped, counts as a moving picture");
            QVERIFY2(passedAtStop, "no answer about the film was waiting when it stopped: the check on stopping "
                                   "was not put to the test");
            QVERIFY2(sizeAtStop, "the film's picture size was gone when it stopped: the check on stopping "
                                 "was not put to the test");
        }

        // The song starts and plays; the film's answer (and the song's own,
        // if still held) comes only now, the film's first. Its cover is a
        // picture, so the song has a picture size, as the film had.
        w.player->load(media("tone_cover.m4a"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.playing("tone_cover.m4a"), kTimeoutMs);
        QVERIFY2(!w.awake->isHeld() && w.requests->holds == 0,
                 "the screen was kept on as the song started, by the answer about the film before it");
        w.player->holdReadAnswersForTests(false);
        QTest::qWait(200);

        QVERIFY2(w.requests->holds == 0,
                 "the screen was kept on during the song by the answer about the film before it");
        QVERIFY(!w.awake->isHeld());
        QVERIFY(!w.awake->state().movingPicture);
        QVERIFY(!w.requests->outOfTurn);
    }

    // The end: held on the last frame (as the last file of a list is), and
    // played to its end with nothing after it.
    void endLetsGo()
    {
        {
            Watched w;
            w.player->setHoldAtEnd(true);
            w.player->setMpvProperty(QStringLiteral("speed"), 4.0);
            QSignalSpy reached(w.player.get(), &MpvPlayer::reachedEnd);
            w.player->load(media("clip_160x90.mp4"));
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            QVERIFY(reached.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
            QVERIFY(!w.player->isIdle());   // still on its last frame
            // Played again from there: held again.
            w.player->seek(0.2);
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            QVERIFY(reached.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
            QVERIFY(!w.requests->outOfTurn);
        }
        {
            Watched w;
            w.player->setMpvProperty(QStringLiteral("speed"), 4.0);
            QSignalSpy ended(w.player.get(), &MpvPlayer::endOfFile);
            w.player->load(media("clip_160x90.mp4"));
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            QVERIFY(ended.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
            QCOMPARE(w.requests->held, 0);
        }
    }

    // A file that can't be played after a film: nothing plays, let go.
    void unplayableFileLetsGo()
    {
        Watched w;
        w.player->load(media("clip_30s.mp4"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
        QSignalSpy failed(w.player.get(), &MpvPlayer::loadFailed);
        w.player->load(media("not_media.txt"));
        QVERIFY(failed.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->held, 0);
    }

    // Many pauses and plays in a row: one request at most, and it matches
    // the player at the end.
    void quickPausesHoldOneAtMost()
    {
        Watched w;
        w.player->load(media("clip_30s.mp4"));
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
        for (int i = 0; i < 25; ++i) {
            w.player->togglePause();
            QTest::qWait(i % 3 == 0 ? 0 : 15);
        }
        w.player->play();
        QTRY_VERIFY_WITH_TIMEOUT(!w.player->isPaused() && w.awake->isHeld(), kTimeoutMs);
        QCOMPARE(w.requests->held, 1);
        QCOMPARE(w.requests->mostHeld, 1);
        QVERIFY(!w.requests->outOfTurn);
        QCOMPARE(w.requests->holds, w.requests->releases + 1);
    }

    // The window closes while a film plays: let go. Whichever goes first,
    // the watcher (shutDown(), then its end) or the player (a window's
    // children go in the order they were made).
    void closingLetsGo()
    {
        {
            Watched w;
            w.player->load(media("clip_30s.mp4"));
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            w.awake->shutDown();
            QVERIFY(!w.awake->isHeld());
            QCOMPARE(w.requests->held, 0);
            QTest::qWait(100);   // and stays let go while it still plays
            QCOMPARE(w.requests->holds, 1);
            w.awake.reset();
            QCOMPARE(w.requests->held, 0);
            QVERIFY(!w.requests->outOfTurn);
        }
        {
            Watched w;
            w.player->load(media("clip_30s.mp4"));
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            w.awake.reset();
            QCOMPARE(w.requests->held, 0);
        }
        {
            Watched w;
            w.player->load(media("clip_30s.mp4"));
            w.player->play();
            QTRY_VERIFY_WITH_TIMEOUT(w.awake->isHeld(), kTimeoutMs);
            w.player.reset();
            QVERIFY(!w.awake->isHeld());
            QCOMPARE(w.requests->held, 0);
            w.awake.reset();
            QCOMPARE(w.requests->releases, 1);
            QVERIFY(!w.requests->outOfTurn);
        }
    }

    // A test can stand in for the system's request (the window test does).
    void testsCanStandIn()
    {
        auto requests = std::make_shared<Requests>();
        keepawake::setBackendFactoryForTests([requests] { return std::make_unique<CountingBackend>(requests); });
        {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            KeepAwake awake(&player);
            QCOMPARE(keepawake::systemBackendName(), "test");
            player.load(media("clip_30s.mp4"));
            player.play();
            QTRY_VERIFY_WITH_TIMEOUT(awake.isHeld(), kTimeoutMs);
            QCOMPARE(requests->held, 1);
        }
        QCOMPARE(requests->held, 0);
        keepawake::setBackendFactoryForTests({});
        QVERIFY(qstrcmp(keepawake::systemBackendName(), "test") != 0);
    }

    // --- the system's own request ------------------------------------------

#if defined(_WIN32)
    // SetThreadExecutionState gives back the state it replaces: setting the
    // held state again shows what was in force, and changes nothing.
    void windowsKeepsTheDisplayOn()
    {
        const EXECUTION_STATE heldFlags = ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED;
        auto inForce = [&] {
            const EXECUTION_STATE was = SetThreadExecutionState(heldFlags);
            SetThreadExecutionState(was & ES_CONTINUOUS ? was : ES_CONTINUOUS);   // as it was
            return was;
        };
        SetThreadExecutionState(ES_CONTINUOUS);
        auto backend = keepawake::systemBackend();
        QCOMPARE(keepawake::systemBackendName(), "windows");
        backend->hold();
        QCOMPARE(inForce() & heldFlags, heldFlags);
        backend->release();
        QCOMPARE(inForce(), EXECUTION_STATE(ES_CONTINUOUS));
        backend->hold();
        backend.reset();   // let go when it goes
        QCOMPARE(inForce(), EXECUTION_STATE(ES_CONTINUOUS));
    }
#elif defined(__APPLE__)
    // The assertions macOS lists for this process (as `pmset -g assertions`
    // shows them) that keep the display from sleeping.
    static int displayAssertions()
    {
        CFDictionaryRef byProcess = nullptr;
        if (IOPMCopyAssertionsByProcess(&byProcess) != kIOReturnSuccess)
            return -1;
        // No dictionary: nobody on the Mac holds any assertion (powerd
        // gives none for an empty list).
        if (!byProcess)
            return 0;
        int count = 0;
        const int pid = int(getpid());
        CFNumberRef key = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
        const auto list = static_cast<CFArrayRef>(CFDictionaryGetValue(byProcess, key));
        for (CFIndex i = 0; list && i < CFArrayGetCount(list); ++i) {
            const auto a = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, i));
            const auto type = static_cast<CFStringRef>(CFDictionaryGetValue(a, CFSTR("AssertType")));
            if (type && CFStringCompare(type, CFSTR("PreventUserIdleDisplaySleep"), 0) == kCFCompareEqualTo)
                ++count;
        }
        CFRelease(key);
        CFRelease(byProcess);
        return count;
    }
    void macKeepsTheDisplayOn()
    {
        const int before = displayAssertions();
        QVERIFY(before >= 0);
        auto backend = keepawake::systemBackend();
        QCOMPARE(keepawake::systemBackendName(), "macos");
        backend->hold();
        QCOMPARE(displayAssertions(), before + 1);
        backend->release();
        QCOMPARE(displayAssertions(), before);
        backend->hold();
        backend.reset();   // let go when it goes
        QCOMPARE(displayAssertions(), before);
    }
#elif defined(VP_HAVE_QTDBUS)
    // Runs under a session bus of the test's own (tst_keep_awake_dbus, which
    // sets VP_DBUS_TEST): never on the desktop's, whose screen saver it would
    // stand in for.
    void dbusAsksTheScreenSaver()
    {
        if (!qEnvironmentVariableIsSet("VP_DBUS_TEST"))
            QSKIP("runs in tst_keep_awake_dbus, on a session bus of its own");
        FakeScreenSaver fake;
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus,
                                                           QStringLiteral("fake-screensaver"));
        QVERIFY2(bus.isConnected(), qPrintable(bus.lastError().message()));
        QVERIFY(bus.registerObject(QStringLiteral("/org/freedesktop/ScreenSaver"), &fake,
                                   QDBusConnection::ExportAllSlots));
        QVERIFY2(bus.registerService(QStringLiteral("org.freedesktop.ScreenSaver")),
                 qPrintable(bus.lastError().message()));
        auto backend = keepawake::systemBackend();
        QCOMPARE(keepawake::systemBackendName(), "dbus");

        backend->hold();
        QTRY_COMPARE_WITH_TIMEOUT(fake.active.size(), 1, kTimeoutMs);
        QCOMPARE(fake.calls, QStringList({QStringLiteral("Inhibit Video Player")}));
        const uint cookie = *fake.active.cbegin();
        backend->release();
        QTRY_VERIFY_WITH_TIMEOUT(fake.active.isEmpty(), kTimeoutMs);
        QCOMPARE(fake.calls.last(), QStringLiteral("UnInhibit ") + QString::number(cookie));

        // Let go while the screen saver's answer is on its way: the request
        // it then answers is ended at once.
        fake.answerAfterMs = 300;
        backend->hold();
        QTRY_COMPARE_WITH_TIMEOUT(fake.calls.size(), 3, kTimeoutMs);
        backend->release();
        QTRY_COMPARE_WITH_TIMEOUT(fake.calls.size(), 4, kTimeoutMs);
        QVERIFY(fake.active.isEmpty());

        // Held, let go and held again before the answer: one request, kept.
        backend->hold();
        backend->release();
        backend->hold();
        QTest::qWait(600);
        QCOMPARE(fake.active.size(), 1);
        QCOMPARE(fake.calls.size(), 5);

        // Ended when it goes.
        backend.reset();
        QTRY_VERIFY_WITH_TIMEOUT(fake.active.isEmpty(), kTimeoutMs);
        bus.unregisterService(QStringLiteral("org.freedesktop.ScreenSaver"));
        QDBusConnection::disconnectFromBus(bus.name());
    }

    // No screen saver to ask: nothing breaks, and playing goes on.
    void dbusWithoutScreenSaverIsHarmless()
    {
        if (!qEnvironmentVariableIsSet("VP_DBUS_TEST"))
            QSKIP("runs in tst_keep_awake_dbus, on a session bus of its own");
        auto backend = keepawake::systemBackend();
        backend->hold();
        QTest::qWait(200);
        backend->release();
        backend->hold();
        backend.reset();
    }
#endif

};

QTEST_GUILESS_MAIN(TestKeepAwake)
#include "tst_keep_awake.moc"
