// Closing the window while a film plays from a network share whose server
// went silent (switched off, gone from the network, no reply at all): the
// window must close at once, not when the share client gives up.
//
// A read sent to such a server waits until the computer's share client
// gives up: 20 s on Linux's smbnetfs, minutes elsewhere, and nobody can
// cancel it. mpv's thread that reads the film is stuck there, and
// mpv_terminate_destroy() waits for it: closing took 16-57 s on a stand-in
// share. Now the engine closes on a thread of its own (EngineClose.h): the
// window waits a moment for it, then leaves it.
//
// The silent server here is tools/silent_drive.cpp, loaded with LD_PRELOAD
// (ctest does it): reads of the film from a given byte on wait until the
// test lets them go on, as reads from the silent share did. Its film plays
// for a few seconds, from what was read before; then mpv's reader is stuck.
// The checks:
//   - with the reader stuck, close() and deleting the window together take
//     under a second (they took until the reads went on, which the test
//     lets happen after 8 s, so that a broken close fails rather than
//     hanging), also with Next pressed first, which leaves mpv's own
//     thread waiting for the reader too;
//   - the size the user gave the window is still saved by that close;
//   - the engine left behind finishes once the reads go on: nothing leaks
//     or crashes;
//   - files opened from the share as it goes silent: the window's look at
//     them waits, and closing doesn't wait for it (it waited up to 2 s);
//   - a file on the share that failed to open: the player's look at why
//     waits on a thread of its own, and closing doesn't wait for it, nor
//     does its late answer do anything once the player is gone; the look
//     is counted meanwhile (DiskLooks.h), so the app's end knows of it;
//   - with the window open: that the disk hangs is said (DiskHangs.h), and
//     Next, or a stop, leaves the film behind at once, engine and all;
//   - with nothing stuck, closing is as before: the engine is gone when the
//     window is (nothing left to finish), and quickly.
// The whole app's close and quit with the same silent drive:
// tools/close_with_drive_silent.py.
//
// Linux only (LD_PRELOAD). Needs a display and OpenGL, as the other window
// tests (-DVP_UI_TESTS=ON). Sound goes nowhere (ao=null).

#include "OwnSettings.h"
#include "SlowDrive.h"
#include "player/DiskHangs.h"
#include "player/DiskLooks.h"
#include "player/EngineClose.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/FolderScan.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"
#include "ui/UiTiming.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScreen>
#include <QSignalSpy>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QTest>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

constexpr QSize kUserSize(820, 380);

// The film's byte from which reads wait: about 4 s into clip_30s.mp4 (its
// header, then 2.1 KB a second), so it plays a little first.
constexpr int kSilentAfterBytes = 12000;
// About 2 s into it, the least with which it shows its first second.
constexpr int kSoonSilentAfterBytes = 10000;
// Within its header: mpv never gets it open.
constexpr int kSilentAtOnceAfterBytes = 300;

// A close slower than this fails. A close with nothing stuck takes 10-60 ms
// here; with the reader stuck, the player's wait for its engine
// (engineclose::kWaitMs) and the rest of the window's teardown.
constexpr qint64 kCloseLimitMs = 1000;

// When the silent server answers again, if the test hasn't let it before:
// a close that waits for the reader then fails with this time, not hangs.
constexpr int kServerBackAfterMs = 8000;

bool touch(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly);
}

} // namespace

class TestClosing : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        ownsettings::use(QStringLiteral("tst_closing"));
        if (!qEnvironmentVariableIsSet("LD_PRELOAD"))
            QSKIP("needs the silent drive (tools/silent_drive.cpp) loaded with LD_PRELOAD, as ctest does");
    }

    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void cleanup()
    {
        serverBack();
        DiskHangs::setTimesForTests(1000, 3000);   // as the app has it
        m_window.reset();
        if (m_timer.joinable())
            m_timer.join();
        // What a close left behind ends now that the reads go on.
        QVERIFY2(engineclose::waitForAll(30000), "an engine left to close never finished");
        QVERIFY2(disklooks::waitForAll(30000), "a look at a file never ended");
        for (const char *name :
             {"VP_SILENT_FILE", "VP_SILENT_AFTER", "VP_SILENT_MARKER", "VP_SILENT_RELEASE", "VP_SILENT_THREAD"})
            qunsetenv(name);
        m_marker.clear();
        m_release.clear();
        m_dir.reset();
    }

    // The film's reads wait (the server went silent) while it plays; the
    // window is closed, as with its close button, then deleted, as the app
    // does once its event loop ends.
    void closeWhileTheShareIsSilent_data()
    {
        QTest::addColumn<bool>("pressNext");
        QTest::newRow("while it plays") << false;
        QTest::newRow("after Next") << true;
    }
    void closeWhileTheShareIsSilent()
    {
        QFETCH(bool, pressNext);
        const QString film = shareWithFilm();
        QVERIFY(!film.isEmpty());

        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({film, QFileInfo(film).absolutePath() + QStringLiteral("/2 next.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        // Played up to the silent byte: mpv's reader waits there now.
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_marker), 30000);
        if (pressNext) {
            m_window->playNext();   // mpv's own thread now waits for the reader too
            QTest::qWait(300);
        }
        const QSize given = m_window->size();
        serverBackLater();

        QElapsedTimer clock;
        clock.start();
        m_window->close();
        m_window.reset();
        const qint64 ms = clock.elapsed();
        qInfo("closed in %lld ms, %d engine(s) left to finish", ms, engineclose::stillClosing());
        QVERIFY2(ms < kCloseLimitMs,
                 qPrintable(QStringLiteral("closing took %1 ms with the share silent (limit %2 ms)")
                                .arg(ms)
                                .arg(kCloseLimitMs)));
        QCOMPARE(engineclose::stillClosing(), 1);   // the stuck one, left to finish

        // The size the user gave it was saved all the same.
        serverBack();
        QVERIFY2(engineclose::waitForAll(30000), "the engine left behind never finished");
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), given, 5000);
    }

    // Files from the share are opened just as its server goes silent: the
    // window's look at them (is one a folder? FolderScan::look()) waits on
    // a thread of its own. Closing must not wait for it either (it waited
    // up to 2 s). The silent server here is the slow drive of
    // tst_big_folder (SlowDrive.h), holding every look under the share.
    void closeWhileALookWaits()
    {
        if (!slowdrive::available())
            QSKIP("the stand-in for a slow network drive doesn't work in this build");
        const QString film = shareWithFilm();
        QVERIFY(!film.isEmpty());
        for (const char *name : {"VP_SILENT_FILE", "VP_SILENT_AFTER", "VP_SILENT_MARKER", "VP_SILENT_RELEASE"})
            qunsetenv(name);   // only the look waits here
        openWindow();
        if (QTest::currentTestFailed())
            return;
        slowdrive::Scope drive;
        slowdrive::hold(QFileInfo(film).absolutePath(), kServerBackAfterMs);
        m_window->openFiles({film, QFileInfo(film).absolutePath() + QStringLiteral("/2 next.mp4")});
        QVERIFY(slowdrive::waitUntilHeld());
        QTest::qWait(200);   // the window has gone on without the answer

        QElapsedTimer clock;
        clock.start();
        m_window->close();
        m_window.reset();
        const qint64 ms = clock.elapsed();
        qInfo("closed in %lld ms", ms);
        QVERIFY2(ms < kCloseLimitMs,
                 qPrintable(QStringLiteral("closing took %1 ms with a look waiting on the share (limit %2 ms)")
                                .arg(ms)
                                .arg(kCloseLimitMs)));
        slowdrive::letGo();
        QVERIFY2(FolderScan::waitForAllThreads(10000), "the look never ended");
    }

    // A file on the share fails to open just as its server slows down: the
    // player's look at why (is it still there?) waits on a thread of its
    // own (MpvPlayer::failLoad()). The window is closed meanwhile: the
    // close doesn't wait for that look, the engine (idle, the file failed)
    // closes at once, and the look's late answer, once it comes, finds no
    // player to report to and does nothing.
    void closeWhileAFailedFileIsLookedAt()
    {
        if (!slowdrive::available())
            QSKIP("the stand-in for a slow network drive doesn't work in this build");
        for (const char *name : {"VP_SILENT_FILE", "VP_SILENT_AFTER", "VP_SILENT_MARKER", "VP_SILENT_RELEASE"})
            qunsetenv(name);   // only the looks are slow here
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        QVERIFY(QDir().mkpath(share));
        const QString gone = share + QStringLiteral("/gone.mp4");
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        std::atomic<bool> mpvFailed{false};
        connect(player, &MpvPlayer::logMessage, this, [&mpvFailed](const QString &, const QString &text) {
            if (text.contains(QLatin1String("Failed to open")))
                mpvFailed = true;
        });

        constexpr int kLookMs = 2000;
        slowdrive::Scope drive;
        slowdrive::slowDown(share, kLookMs);
        DiskHangs::setTimesForTests(-1, 0);   // its looks are of another kind: that one alone is counted here
        player->load(gone);
        // mpv's own try (its look at the path waits too), then its word
        // that it couldn't open it, just before the player's look starts.
        QTRY_VERIFY_WITH_TIMEOUT(mpvFailed.load(), 6 * kLookMs);
        QTest::qWait(200);
        QCOMPARE(failed.count(), 0);   // the look hasn't answered yet

        QElapsedTimer clock;
        clock.start();
        m_window->close();
        m_window.reset();
        const qint64 ms = clock.elapsed();
        qInfo("closed in %lld ms", ms);
        QVERIFY2(ms < kCloseLimitMs,
                 qPrintable(QStringLiteral("closing took %1 ms with a failed file's look waiting (limit %2 ms)")
                                .arg(ms)
                                .arg(kCloseLimitMs)));
        QCOMPARE(engineclose::stillClosing(), 0);   // nothing stuck in the engine
        // But the look is still running, and counted: the app's end knows
        // of it (main.cpp: finish(), which then ends the app at once).
        QCOMPARE(disklooks::stillRunning(), 1);
        QVERIFY(!disklooks::waitForAll(0));
        // The look answers now, to no player: nothing happens.
        QTest::qWait(kLookMs + 300);
        QVERIFY2(disklooks::waitForAll(10000), "the look never ended");
        QCOMPARE(disklooks::stillRunning(), 0);
    }

    // The film's reads wait as it plays, and the window stays open. That is
    // said, and Next plays the next film while they still wait: mpv, which
    // can't let go of the film before its read ends, is left to it with its
    // engine, and another one plays on, set as that was. (Next played only
    // once the server was back.) The film is there again then.
    void nextLeavesAFilmWhoseDiskHangs()
    {
        const QString film = shareWithFilm(kSoonSilentAfterBytes);
        QVERIFY(!film.isEmpty());
        const QString next = QFileInfo(film).absolutePath() + QStringLiteral("/2 next.mp4");
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        auto *controls = m_window->findChild<ControlBar *>();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy hangs(DiskHangs::of(player), &DiskHangs::hangs);
        DiskHangs::setTimesForTests(-1, 0);
        player->setMpvProperty(QStringLiteral("speed"), 8.0);   // to the silent byte soon
        player->setVolume(40);
        player->setMuted(true);
        m_window->openFiles({film, next});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        waitUntilItStands(player);
        if (QTest::currentTestFailed())
            return;
        DiskHangs::setTimesForTests(300, 300);
        QTRY_COMPARE_WITH_TIMEOUT(hangs.count(), 1, 15000);
        const QString said = controls->message();
        // (0:01 or 0:02: how much of what was read is still to be shown goes
        // by the computer's cores.)
        QVERIFY2(said.startsWith(QLatin1String("1 film.mp4 stopped at 0:0"))
                     && said.contains(QLatin1String(": its disk or network folder doesn't answer")),
                 qPrintable(said));
        const QSize size = m_window->size();
        // The next film is 2 s long: at 8 times its speed it could reach its
        // end, and pause there, before what follows is looked at.
        player->setMpvProperty(QStringLiteral("speed"), 0.5);

        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 2 && player->position() > 0, 5000);
        QCOMPARE(player->currentFile(), next);
        QCOMPARE(engineclose::stillClosing(), 1);   // still at its read
        QVERIFY(!controls->message().contains(QLatin1String("answer")));
        QCOMPARE(player->volume(), 40.0);
        QVERIFY(player->isMuted());
        QVERIFY(!player->isPaused());
        QCOMPARE(player->getMpvProperty(QStringLiteral("speed")).toDouble(), 0.5);
        QCOMPARE(m_window->size(), size);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 5000);
        const QImage shown = video->grabFramebuffer();
        QVERIFY2(shown.pixelColor(shown.rect().center()).value() > 0, "the new engine's picture isn't drawn");

        serverBack();
        QVERIFY2(engineclose::waitForAll(10000), "the engine left behind never finished");
        m_window->playPrevious();
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 3 && player->position() > 0, 5000);
        QCOMPARE(player->currentFile(), film);
        QCOMPARE(engineclose::stillClosing(), 0);   // a file let go of as ever: the same engine
    }

    // A disk that hangs, and answers after all, has the film play on from its
    // place, in the same engine, and the message go: not before, as at a
    // pause meanwhile, nor is it said twice, or the disk asked twice.
    void aFilmPlaysOnAsItsDiskAnswers()
    {
        const QString film = shareWithFilm(kSoonSilentAfterBytes);
        QVERIFY(!film.isEmpty());
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy hangs(DiskHangs::of(player), &DiskHangs::hangs);
        QSignalSpy over(DiskHangs::of(player), &DiskHangs::hangOver);
        DiskHangs::setTimesForTests(-1, 0);
        player->setMpvProperty(QStringLiteral("speed"), 8.0);
        m_window->openFiles({film});
        waitUntilItStands(player);
        if (QTest::currentTestFailed())
            return;
        const double stoodAt = player->position();
        DiskHangs::setTimesForTests(100, 100);
        QTRY_COMPARE_WITH_TIMEOUT(hangs.count(), 1, 5000);
        const int looks = disklooks::stillRunning();
        player->pause();
        QTest::qWait(600);   // two of its looks at the film, one every 250 ms
        QCOMPARE(over.count(), 0);
        player->play();
        QTest::qWait(600);
        QCOMPARE(over.count(), 0);
        QCOMPARE(hangs.count(), 1);
        QCOMPARE(disklooks::stillRunning(), looks);
        QCOMPARE(player->position(), stoodAt);
        serverBack();
        QTRY_COMPARE_WITH_TIMEOUT(over.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > stoodAt, 5000);
        QVERIFY(player->position() < stoodAt + 10);   // not elsewhere
        QCOMPARE(m_window->findChild<ControlBar *>()->message(), QString());
        QCOMPARE(loaded.count(), 1);
        QCOMPARE(engineclose::stillClosing(), 0);
    }

    // The list cleared while the film's reads wait: it goes, too. (It stood
    // there until the server was back.)
    void aStopLeavesAFilmWhoseDiskHangs()
    {
        const QString film = shareWithFilm(kSoonSilentAfterBytes);
        QVERIFY(!film.isEmpty());
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy ended(player, &MpvPlayer::endOfFile);
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_marker), 15000);
        QVERIFY(!player->isIdle());
        player->stop();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QCOMPARE(ended.count(), 1);
        QCOMPARE(ended.at(0).at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
        QCOMPARE(engineclose::stillClosing(), 1);
    }

    // It hangs before it shows a picture, just after a file that was opened
    // ahead and thrown away.
    void nextLeavesAFilmThatHangsAsItOpens()
    {
        const QString film = shareWithFilm(kSilentAtOnceAfterBytes);
        QVERIFY(!film.isEmpty());
        const QString next = QFileInfo(film).absolutePath() + QStringLiteral("/2 next.mp4");
        qputenv("VP_SILENT_THREAD", "opener");   // mpv's, not the looks the app has at the film before
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QVERIFY(player->preload(next));
        m_window->openFiles({film, next});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_marker), 15000);
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(player->currentFile() == next && player->position() > 0, 5000);
        QCOMPARE(loaded.last().at(0).toString(), next);
        QCOMPARE(engineclose::stillClosing(), 1);
    }

    // A film is opened whose folder doesn't answer: that is said until it
    // does, and then the film plays. (The window stood there with no word.)
    void aFilmWhoseFolderIsSilentIsWaitedFor()
    {
        if (!slowdrive::available())
            QSKIP("the stand-in for a slow network drive doesn't work in this build");
        const QString film = shareWithFilm();
        QVERIFY(!film.isEmpty());
        qunsetenv("VP_SILENT_FILE");   // only the looks wait here
        openWindow();
        if (QTest::currentTestFailed())
            return;
        auto *controls = m_window->findChild<ControlBar *>();
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        slowdrive::Scope drive;
        slowdrive::hold(QFileInfo(film).absolutePath(), kServerBackAfterMs);
        uitiming::setScaleForTests(0.2);
        const auto asEver = qScopeGuard([] { uitiming::setScaleForTests(1); });
        m_window->openFiles({film});
        QTRY_COMPARE_WITH_TIMEOUT(controls->message(),
                                  QStringLiteral("Waiting for the disk or network folder of 1 film.mp4. It opens once that answers"),
                                  5000);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
        QVERIFY(m_window->player()->isIdle());
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
        QCOMPARE(loaded.at(0).at(0).toString(), film);
        QCOMPARE(controls->message(), QString());
    }

    // The next film's folder can't be listed, though the film itself is
    // there. mpv lists it for subtitles as it opens any film, and answered
    // nothing meanwhile: nothing was said, and Next waited with it.
    void nextLeavesAFilmWhoseFolderCantBeListed()
    {
        if (!slowdrive::available())
            QSKIP("the stand-in for a slow network drive doesn't work in this build");
        const QString film = shareWithFilm();
        QVERIFY(!film.isEmpty());
        qunsetenv("VP_SILENT_FILE");
        const QString share = QFileInfo(film).absolutePath();
        const QString silent = share + QStringLiteral("/Silent");
        const QString second = silent + QStringLiteral("/2 film.avi");
        const QString third = share + QStringLiteral("/2 next.mp4");
        QVERIFY(QDir().mkpath(silent) && QFile::copy(film, second));
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({film, second, third});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        slowdrive::Scope drive;
        slowdrive::hold(silent, kServerBackAfterMs);
        slowdrive::letGo(second);
        DiskHangs::setTimesForTests(100, 100);
        m_window->playNext();
        auto *controls = m_window->findChild<ControlBar *>();
        QTRY_VERIFY2_WITH_TIMEOUT(controls->message().startsWith(QLatin1String("2 film.avi can't open yet")),
                                  qPrintable(controls->message()), 5000);
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(player->currentFile() == third && player->position() > 0, 5000);
        QCOMPARE(controls->message(), QString());
        QCOMPARE(engineclose::stillClosing(), 0);   // the same engine
    }

    // Nothing waits: the close is as it always was, the engine gone with
    // the window, nothing left behind.
    void closeWhenNothingWaits()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        openWindow();
        if (QTest::currentTestFailed())
            return;
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({data(QStringLiteral("clip_30s.mp4"))});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.5, 10000);

        QElapsedTimer clock;
        clock.start();
        m_window->close();
        m_window.reset();
        const qint64 ms = clock.elapsed();
        qInfo("closed in %lld ms", ms);
        QCOMPARE(engineclose::stillClosing(), 0);
        QVERIFY2(ms < kCloseLimitMs, qPrintable(QStringLiteral("closing took %1 ms").arg(ms)));
        // No look at a file is left either (its size, as it started, took a
        // moment): the app's end would be the usual one.
        QVERIFY(disklooks::waitForAll(0));
    }

private:
    /// Until the film stands at the byte that the drive gives no more from.
    void waitUntilItStands(MpvPlayer *player)
    {
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_marker), 15000);
        double at = -1;
        const auto stands = [&] {
            const double was = std::exchange(at, player->position());
            return at == was && at > 0;
        };
        QTRY_VERIFY2_WITH_TIMEOUT((QTest::qWait(400), stands()), "the film doesn't stand still", 15000);
    }

    /// A temporary "share" with the film whose reads will wait, and a
    /// second file after it; the silent drive set to that film. Its path.
    QString shareWithFilm(int silentAfter = kSilentAfterBytes)
    {
        m_dir = std::make_unique<QTemporaryDir>();
        if (!m_dir->isValid())
            return {};
        const QString share = m_dir->path() + QStringLiteral("/Share");
        const QString film = share + QStringLiteral("/1 film.mp4");
        if (!QDir().mkpath(share) || !QFile::copy(data(QStringLiteral("clip_30s.mp4")), film)
            || !QFile::copy(data(QStringLiteral("clip_160x90.mp4")), share + QStringLiteral("/2 next.mp4")))
            return {};
        m_marker = m_dir->path() + QStringLiteral("/reads-wait");
        m_release = m_dir->path() + QStringLiteral("/server-back");
        // Read by the silent drive at the film's first read.
        qputenv("VP_SILENT_FILE", QFile::encodeName(film));
        qputenv("VP_SILENT_AFTER", QByteArray::number(silentAfter));
        qputenv("VP_SILENT_MARKER", QFile::encodeName(m_marker));
        qputenv("VP_SILENT_RELEASE", QFile::encodeName(m_release));
        return film;
    }

    /// The server answers again: the reads that wait go on.
    void serverBack()
    {
        if (!m_release.isEmpty() && !QFileInfo::exists(m_release))
            QVERIFY(touch(m_release));
    }

    /// ... in kServerBackAfterMs, unless serverBack() comes first.
    void serverBackLater()
    {
        const QString release = m_release;
        m_timer = std::thread([release] {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(kServerBackAfterMs);
            while (std::chrono::steady_clock::now() < end && !QFileInfo::exists(release))
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            touch(release);
        });
    }

    /// A new window at a size of the user's, which the window system has made.
    void openWindow()
    {
        m_window = std::make_unique<MainWindow>();
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Software OpenGL (CI machines) draws black frames without it.
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        // Twice as fast: the film reaches the silent byte sooner.
        player->setMpvProperty(QStringLiteral("speed"), 2.0);
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
        const QRect available = m_window->screen()->availableGeometry();
        const QSize size = kUserSize.boundedTo(available.size() - QSize(80, 120));
        m_window->setGeometry(QRect(available.topLeft() + QPoint(40, 60), size));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), size, 5000);
        QTest::qWait(150);   // a window manager may still move it a little
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<MainWindow> m_window;
    QString m_marker;
    QString m_release;
    std::thread m_timer;
};

QTEST_MAIN(TestClosing)
#include "tst_closing.moc"
