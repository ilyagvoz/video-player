// Opening a big folder: 2,000 files in subfolders, with the other things
// such folders hold (tests/BigFolder.h). Times how long it takes until the
// list shows and the first file plays, and how long the window stops
// answering meanwhile. Fails on a clear slowdown; the limits leave room for
// a slow CI machine.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null). Set VP_BIG_FOLDER_REPORT=1
// to print the times.

#include "BigFolder.h"

#include "playlist/MediaFiles.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"

#include <QApplication>
#include <QFile>
#include <QElapsedTimer>
#include <QMimeData>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

/// Longest time the event loop went without running, while it is watched.
class StallMeter : public QObject
{
public:
    StallMeter()
    {
        m_timer.setInterval(2);
        connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
    }
    void start()
    {
        m_longest = 0;
        m_clock.start();
        m_last = 0;
        m_timer.start();
    }
    /// Counts the time since the last tick too (a call that has just
    /// returned without letting the loop run).
    void tick()
    {
        const qint64 now = m_clock.elapsed();
        m_longest = std::max(m_longest, now - m_last);
        m_last = now;
    }
    qint64 longest() const { return m_longest; }
    void stop() { m_timer.stop(); }

private:
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_last = 0;
    qint64 m_longest = 0;
};

struct Times
{
    qint64 call = -1;        // the open or drop call itself
    qint64 firstRow = -1;    // the first file is in the list
    qint64 allRows = -1;     // all of them
    qint64 playing = -1;     // the first file plays
    qint64 longestStall = -1;
};

} // namespace

class TestBigFolder : public QObject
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
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_big_folder"));
        QSettings().clear();

        QVERIFY(m_dir.isValid());
        QElapsedTimer made;
        made.start();
        m_tree = bigfolder::make(m_dir.path(), kData + QStringLiteral("/clip_160x90.mp4"));
        QVERIFY(m_tree.ok);
        report(QStringLiteral("made the folder: %1 media files, %2 other entries, %3 ms")
                   .arg(m_tree.expected.size()).arg(m_tree.otherEntries).arg(made.elapsed()));
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
    }

    void cleanup() { m_window.reset(); }

    void openBigFolder()
    {
        const Times t = measure([this] { m_window->openFiles({m_tree.root}); });
        check(t, QStringLiteral("open"));
    }

    void dropBigFolder()
    {
        const Times t = measure([this] {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(m_tree.root)});
            const QPoint pos(m_window->width() / 2, m_window->height() / 2);
            QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &enter);
            QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &drop);
        });
        check(t, QStringLiteral("drop"));
    }

    void bigFolderOnASlowDrive()
    {
        // As on a network drive: each folder takes 50 ms to list, 0.8 s for
        // the 16 folders. The window must keep answering all the while, and
        // the list must start filling (and the first file playing) long
        // before the last folder is read.
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        const Times t = measure([this] { m_window->openFiles({m_tree.root}); });
        check(t, QStringLiteral("open, slow drive"));
        QVERIFY2(t.allRows >= 16 * 50, "the slow drive was not slow");
        QVERIFY2(t.firstRow < t.allRows / 2, "the list did not fill as the folders were read");
        // Read on the window's own thread, the window would stop for 800 ms
        // or more; read in the background, it stops for a few ms at a time
        // (adding rows, starting the file). 400 ms leaves room for a slow
        // CI machine.
        QVERIFY2(t.longestStall < 400, "the window stopped answering while the folder was read");
    }

    void clearWhileReadingStopsIt()
    {
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        m_window->openFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        QVERIFY(!m_window->isReadingFolders());
        QTest::qWait(300);
        QVERIFY(m_window->playlist()->isEmpty());
    }

    void openingSomethingElseWhileReadingReplacesIt()
    {
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        m_window->openFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 0, 10000);
        const QString clip = kData + QStringLiteral("/clip_30s.mp4");
        m_window->openFiles({clip});
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}));
        QTest::qWait(300);
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}));
        QVERIFY(!m_window->isReadingFolders());
    }

    void dropOnAPlayingVideoAddsAfterIt()
    {
        // Something plays; a big folder dropped on "Add to playlist" goes
        // after it, in order, without interrupting it.
        const QString clip = kData + QStringLiteral("/clip_30s.mp4");
        m_window->openFiles({clip});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), clip, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->addFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}) + m_tree.expected);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(m_window->player()->currentFile(), clip);
    }

    // --- while a folder is still being read (slow drive) -------------------

    void movingRowsWhileReadingKeepsTheFolderTogether()
    {
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        // Dropped on the panel between A and B.
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 2, 10000);
        QVERIFY(m_window->isReadingFolders());
        // A dragged to the end while the folder is still being read.
        m_window->playlist()->move({0}, m_window->playlist()->count());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected + QStringList({b, a}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void dropsJoinInTheOrderMade()
    {
        // A slow folder, then two files right after: they come after the
        // whole folder, as they were dropped after it.
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        m_window->addFiles({m_tree.root});
        m_window->addFiles({b});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + QStringList({b}));
        QCOMPARE(m_window->player()->currentFile(), a);
    }

    void replaceThenAddKeepsBoth()
    {
        // Open (replace) a slow folder, then add a file before its first
        // files are found: the file is not lost.
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        const QString b = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({m_tree.root});
        m_window->addFiles({b});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected + QStringList({b}));
    }

    void undoAfterClearWhileReadingBringsBackTheWholeFolder()
    {
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        m_window->openFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        QVERIFY(m_window->playlist()->isEmpty());
        m_window->undoClear();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected);
    }

    void playingGoesOnWhenTheListRanOutWhileReading()
    {
        // The top folder holds one file that can't play; the real one is
        // in a subfolder that takes a while to read. When the first fails
        // the list has run out, and the next file found must still play.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Mix");
        QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
        QFile broken(root + QStringLiteral("/a broken.mp4"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("not a video");
        broken.close();
        const QString good = root + QStringLiteral("/sub/clip.mp4");
        QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), good));
        media::setFolderDelayForTests(1500);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        m_window->openFiles({root});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), good, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
    }

    void closingWhileReadingDoesNotWait()
    {
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        m_window->openFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        QElapsedTimer clock;
        clock.start();
        m_window.reset();
        QVERIFY2(clock.elapsed() < 1500, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(FolderScan::waitForAllThreads(2000));
        init();   // a window for cleanup()
    }

private:
    Times measure(const std::function<void()> &act)
    {
        Times t;
        Playlist *list = m_window->playlist();
        MpvPlayer *player = m_window->player();
        StallMeter stall;
        QElapsedTimer clock;
        bool loaded = false;
        auto conn = connect(player, &MpvPlayer::fileLoaded, this, [&] {
            if (player->currentFile() == m_tree.expected.first() && t.playing < 0)
                t.playing = clock.elapsed();
            loaded = true;
        });
        const auto look = [&] {
            const int n = list->count();
            if (n > 0 && t.firstRow < 0)
                t.firstRow = clock.elapsed();
            if (n >= int(m_tree.expected.size()) && t.allRows < 0)
                t.allRows = clock.elapsed();
        };
        auto rows = connect(list, &Playlist::rowsInserted, this, look);
        auto reset = connect(list, &Playlist::modelReset, this, look);

        stall.start();
        clock.start();
        act();
        t.call = clock.elapsed();
        stall.tick();
        QElapsedTimer limit;
        limit.start();
        while ((t.allRows < 0 || t.playing < 0) && limit.elapsed() < 60000)
            QTest::qWait(5);
        look();
        stall.stop();
        t.longestStall = stall.longest();
        disconnect(conn);
        disconnect(rows);
        disconnect(reset);
        return t;
    }

    void check(const Times &t, const QString &how)
    {
        report(QStringLiteral("%1: call returned %2 ms, first row %3 ms, all %4 rows %5 ms, first file plays %6 ms, "
                              "longest the window stopped answering %7 ms")
                   .arg(how).arg(t.call).arg(t.firstRow).arg(m_tree.expected.size()).arg(t.allRows)
                   .arg(t.playing).arg(t.longestStall));
        // The whole list, in natural order, and the first file plays.
        QCOMPARE(m_window->playlist()->files(), m_tree.expected);
        QVERIFY2(t.playing >= 0, "the first file never played");
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // Generous limits, for a slow CI machine; on a laptop each takes a
        // small fraction (VP_BIG_FOLDER_REPORT=1 prints them).
        QVERIFY2(t.call < 500, "opening blocked the window");
        QVERIFY2(t.allRows < 10000, "the list took more than 10 s");
        QVERIFY2(t.playing < 10000, "the first file took more than 10 s to start");
    }

    static void report(const QString &line)
    {
        if (qEnvironmentVariableIsSet("VP_BIG_FOLDER_REPORT"))
            qInfo("%s", qPrintable(line));
    }

    QTemporaryDir m_dir;
    bigfolder::Tree m_tree;
    std::unique_ptr<MainWindow> m_window;
};

QTEST_MAIN(TestBigFolder)
#include "tst_big_folder.moc"
