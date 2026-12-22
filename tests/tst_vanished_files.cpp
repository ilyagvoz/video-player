// Files go away under a playing list: the next one is deleted or renamed, a
// whole folder is moved, a USB stick or a network share goes away while a
// file on it plays. The list must go on by itself:
//   - what is gone is skipped and marked, with a short note in the control
//     bar (never a dialog), and the files after it that are there still play;
//   - a run of gone files (a moved folder, a drive pulled out) is passed over
//     in one step, with one note: mpv is not asked for each file, which cost
//     the window a full update per file (a moved folder of 2,000 files took
//     12 s at full CPU, flashing 2,000 notes);
//   - a file whose drive goes away while it plays is not called "cut short
//     (an unfinished download?)": the note says it is no longer there;
//   - a file marked as gone plays again once it is back (the stick plugged
//     in again): nothing stops for good;
//   - a file whose disk stops giving its data for a moment (its reads fail,
//     made by SlowDrive.h on Linux) waits where it stopped and plays on from
//     there; mpv takes that for the file's end.
// The window keeps the size the user gave it throughout.
//
// What goes away here is a folder in a temporary folder (renamed), so the
// test needs no special rights. Windows renames no folder with a file open
// in it: there the folder is a junction to another one, and the junction
// goes (Drive below). A file whose drive drops out while it plays
// is made by cutting the playing file short and moving its folder away: mpv
// reads that as it reads a USB stick pulled out (its data ends early,
// "partial file"), and the path is gone, as on a removed drive.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run, or with VP_TEST_OWN_DISPLAY under openbox). Sound goes
// nowhere (ao=null).

#include "OwnSettings.h"
#include "SlowDrive.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/MissingFiles.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"
#include "ui/UiTiming.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLocale>
#include <QProcess>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QThread>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

constexpr QSize kUserSize(820, 380);

QStringList names(const QList<QList<QVariant>> &reports)
{
    QStringList out;
    for (const QList<QVariant> &args : reports)
        out.append(QFileInfo(args.first().toString()).fileName());
    return out;
}

/// What the window shows while the list plays: each size other than the
/// first, each dialog (noted, then closed), and each note in the control bar.
class Watch : public QObject
{
public:
    explicit Watch(MainWindow *window)
        : m_window(window)
        , m_size(window->geometry())
    {
        connect(&m_timer, &QTimer::timeout, this, &Watch::look);
        connect(window->controls(), &ControlBar::attentionNeeded, this, &Watch::look);
        m_timer.start(10);
        look();
    }

    QStringList otherSizes;
    QStringList dialogs;
    QStringList notes;

    void look()
    {
        const QRect now = m_window->geometry();
        if (now != m_size) {
            const QString text = QStringLiteral("%1,%2 %3x%4").arg(now.x()).arg(now.y()).arg(now.width()).arg(now.height());
            if (otherSizes.isEmpty() || otherSizes.last() != text)
                otherSizes.append(text);
        }
        for (QWidget *top : QApplication::topLevelWidgets()) {
            if (top == m_window || !top->isVisible())
                continue;
            if (top->isModal() || qobject_cast<QDialog *>(top)) {
                dialogs.append(QStringLiteral("%1 \"%2\"").arg(QLatin1String(top->metaObject()->className()),
                                                                 top->windowTitle()));
                top->close();
            }
        }
        const QString note = m_window->controls()->message();
        if (!note.isEmpty() && !notes.contains(note))
            notes.append(note);
    }

    bool sawNote(const QString &text) const
    {
        for (const QString &note : notes) {
            if (note.contains(text))
                return true;
        }
        return false;
    }

    QString allNotes() const { return notes.join(QStringLiteral(" | ")); }

private:
    MainWindow *m_window;
    QRect m_size;
    QTimer m_timer;
};

bool copy(const QString &from, const QString &to)
{
    return QFile::copy(data(from), to);
}

/// `count` short clips in `folder`, named "001.mp4" and on.
QStringList makeClips(const QString &folder, int count)
{
    QStringList files;
    for (int i = 1; i <= count; ++i) {
        const QString file = folder + QStringLiteral("/%1.mp4").arg(i, 3, 10, QLatin1Char('0'));
        if (!copy(QStringLiteral("color_160x90.mp4"), file))
            return {};
        files.append(file);
    }
    return files;
}

/// A drive that doesn't answer (a network share that has just dropped):
/// each question about a file or folder whose path has "Share" in it waits
/// until the test lets it go (or 20 s), then says it isn't there. It notes
/// whether it was asked on the window's thread, which would freeze the
/// window for as long as the drive takes.
std::atomic<int> g_heldQuestions{0};
std::atomic<int> g_onWindowThread{0};
std::atomic<bool> g_letGo{false};
std::atomic<int> g_waiting{0};   // questions held now
// Each check asks on a thread of its own; checks are let go in the order
// they first asked, up to this many (or all, with g_letGo).
std::atomic<int> g_checksAsking{0};
std::atomic<int> g_checksLetGo{0};
bool stalledShareExists(const QString &path)
{
    if (!path.contains(QStringLiteral("Share")))
        return QFileInfo::exists(path);
    if (QThread::currentThread() == QCoreApplication::instance()->thread())
        ++g_onWindowThread;
    thread_local int check = 0;
    if (check == 0)
        check = ++g_checksAsking;
    ++g_heldQuestions;
    ++g_waiting;
    QElapsedTimer clock;
    clock.start();
    while (!g_letGo && check > g_checksLetGo && clock.elapsed() < 20000)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    --g_waiting;
    return QFileInfo::exists(path);
}

/// A folder that can go away while a file in it is open, as a drive pulled
/// out does, and come back. Its files are then at `away`.
class Drive
{
public:
    explicit Drive(const QString &path, const QString &away)
        : m_path(path)
        , m_away(away)
    {
#ifdef Q_OS_WIN
        // The files are at `away` all along, and `path` is a junction to it:
        // a file opened through the junction stays open once that is gone.
        m_made = QDir().mkpath(away) && connectJunction();
#else
        m_made = QDir().mkpath(path);
#endif
    }

    bool made() const { return m_made; }

    bool goAway()
    {
#ifdef Q_OS_WIN
        return QDir().rmdir(m_path) && !QFileInfo::exists(m_path);   // the junction, not what it names
#else
        return QDir().rename(m_path, m_away);
#endif
    }

    bool comeBack()
    {
#ifdef Q_OS_WIN
        return connectJunction();
#else
        return QDir().rename(m_away, m_path);
#endif
    }

private:
#ifdef Q_OS_WIN
    bool connectJunction()
    {
        QProcess mklink;
        mklink.setProgram(QStringLiteral("cmd.exe"));
        mklink.setNativeArguments(QStringLiteral("/d /c mklink /J \"%1\" \"%2\"")
                                      .arg(QDir::toNativeSeparators(m_path), QDir::toNativeSeparators(m_away)));
        mklink.start();
        return mklink.waitForFinished(10000) && mklink.exitCode() == 0 && QFileInfo(m_path).isDir();
    }
#endif

    QString m_path, m_away;
    bool m_made = false;
};

bool truncateTo(const QString &path, qint64 bytes)
{
    QFile file(path);
    return file.resize(bytes);
}

} // namespace

// Runs a helper, and ends the test function too if it failed.
#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed())                                                            \
            return;                                                                                \
    } while (false)

class TestVanishedFiles : public QObject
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
        ownsettings::use(QStringLiteral("tst_vanished_files"));
    }

    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void cleanup()
    {
        g_letGo = true;   // holdTheShare()
        missing::setExistsForTest(nullptr);
        slowdrive::reset();
        uitiming::setScaleForTests(1.0);
        m_window.reset();
        m_dir.reset();
    }

    // The next file is deleted, or renamed, while the one before plays: it
    // is skipped with a note and marked, and the one after it plays.
    void nextFileGoes_data()
    {
        QTest::addColumn<bool>("rename");
        QTest::newRow("deleted") << false;
        QTest::newRow("renamed") << true;
    }
    void nextFileGoes()
    {
        QFETCH(bool, rename);
        STEP(newDir());
        const QString folder = m_dir->path() + QStringLiteral("/Shows");
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), folder + QStringLiteral("/1 first.mp4")));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), folder + QStringLiteral("/2 next.mp4")));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), folder + QStringLiteral("/3 after.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({folder});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 15000);

        const QString next = folder + QStringLiteral("/2 next.mp4");
        if (rename)
            QVERIFY(QFile::rename(next, folder + QStringLiteral("/2 renamed.mp4")));
        else
            QVERIFY(QFile::remove(next));
        player->seekTo(28.0, true);   // on to the end of the first

        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("3 after.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        watch.look();
        QCOMPARE(names(failed), QStringList({"2 next.mp4"}));
        QVERIFY2(watch.sawNote(QStringLiteral("Can't play 2 next.mp4: the file is no longer there")),
                 qPrintable(watch.allNotes()));
        QCOMPARE(m_window->playlist()->failureOf(next), QStringLiteral("the file is no longer there"));
        QVERIFY2(m_window->playlist()->failureOf(folder + QStringLiteral("/3 after.mp4")).isEmpty(), "3 after.mp4 marked");
        STEP(checkCalm(watch));
    }

    // A folder of the list goes away while a file of it plays (moved, or the
    // USB stick it is on pulled out, with the whole drive): the file playing
    // plays on (it is open), and the rest of that folder, subfolders too, is
    // passed over in one step, with one note, after one try. The files after
    // it, elsewhere, play. When the folder is back, its files play again.
    void goneFolderIsSkippedInOneStep_data()
    {
        QTest::addColumn<bool>("nested");
        QTest::addColumn<bool>("anythingAfter");
        QTest::newRow("folder moved") << false << true;
        QTest::newRow("drive with subfolders removed") << true << true;
        QTest::newRow("folder moved, nothing after it") << false << false;
    }
    void goneFolderIsSkippedInOneStep()
    {
        QFETCH(bool, nested);
        QFETCH(bool, anythingAfter);
        STEP(newDir());
        // "Stick" plays first; "Disk" holds a file that stays.
        const QString stick = m_dir->path() + QStringLiteral("/Stick");
        const QString away = m_dir->path() + QStringLiteral("/Stick, unplugged");
        Drive drive(stick, away);
        QVERIFY(drive.made());
        const QString first = nested ? stick + QStringLiteral("/Season 1") : stick;
        QVERIFY(QDir().mkpath(first));
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), first + QStringLiteral("/000 playing.mp4")));
        QStringList gone = makeClips(first, 150);
        QCOMPARE(gone.size(), 150);
        if (nested) {
            const QString second = stick + QStringLiteral("/Season 2");
            QVERIFY(QDir().mkpath(second));
            const QStringList more = makeClips(second, 150);
            QCOMPARE(more.size(), 150);
            gone += more;
        }
        const QString disk = m_dir->path() + QStringLiteral("/Disk");
        QVERIFY(QDir().mkpath(disk));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QSignalSpy ended(player, &MpvPlayer::endOfFile);
        Watch watch(m_window.get());
        QStringList open{stick};
        if (anythingAfter)
            open.append(disk);
        m_window->openFiles(open);
        const int total = 1 + int(gone.size()) + (anythingAfter ? 1 : 0);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), total, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 15000);

        QVERIFY(drive.goAway());
        player->seekTo(28.0, true);

        if (anythingAfter) {
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 30000);
            QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("stays.mp4"));
            QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(failed.count() >= 1 && player->isIdle() && !player->isStarting(), 30000);
        }
        QTest::qWait(500);   // a late try of another gone file would show by now
        watch.look();

        // The file that was playing ran to its own end.
        QVERIFY(!ended.isEmpty());
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        // mpv was asked for one gone file only: the first, which showed that
        // its folder is gone. (Before: once per file, 150 or 300 tries.)
        QVERIFY2(failed.count() == 1, qPrintable(QStringLiteral("%1 gone files were tried: %2 ...")
                                                     .arg(failed.count())
                                                     .arg(names(failed.mid(0, 5)).join(QStringLiteral(", ")))));
        QCOMPARE(names(failed).first(), QStringLiteral("001.mp4"));
        // One note says it, with how many more.
        const QString note = QStringLiteral("Can't play 001.mp4 or %1 more: they are no longer there")
                                 .arg(QLocale().toString(int(gone.size()) - 1));
        QVERIFY2(watch.sawNote(note), qPrintable(watch.allNotes()));
        QVERIFY2(watch.notes.size() <= 2, qPrintable(watch.allNotes()));
        // Every gone file is marked; the one that played and the one that
        // stays are not.
        for (const QString &file : gone) {
            QVERIFY2(m_window->playlist()->failureOf(file) == QStringLiteral("the file is no longer there"),
                     qPrintable(file));
        }
        QVERIFY(m_window->playlist()->failureOf(first + QStringLiteral("/000 playing.mp4")).isEmpty());
        if (anythingAfter)
            QVERIFY(m_window->playlist()->failureOf(disk + QStringLiteral("/stays.mp4")).isEmpty());
        QCOMPARE(m_window->playlist()->currentIndex(), total - 1);
        STEP(checkCalm(watch));

        // The stick is back: its files play again when asked for, and their
        // marks go.
        QVERIFY(drive.comeBack());
        const int loadsBefore = int(loaded.count());
        // (With nothing after it, the list has stopped: Play starts it again.)
        if (anythingAfter)
            m_window->playPrevious();
        else
            m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() > loadsBefore, 15000);
        const QString again = loaded.last().first().toString();
        QVERIFY2(gone.contains(again) || again.endsWith(QStringLiteral("000 playing.mp4")), qPrintable(again));
        QVERIFY(m_window->playlist()->failureOf(again).isEmpty());
    }

    // The share a folder is on has dropped, and the disk doesn't answer
    // questions about it for a while. Those questions are never asked on the
    // window's thread: the window goes on (its timers run) while they wait,
    // and the list goes on once they are answered.
    void stalledDriveDoesntHoldTheWindow()
    {
        STEP(newDir());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        Drive drive(share, m_dir->path() + QStringLiteral("/Share, dropped"));
        QVERIFY(drive.made());
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), share + QStringLiteral("/000 playing.mp4")));
        const QStringList gone = makeClips(share, 20);
        QCOMPARE(gone.size(), 20);
        const QString disk = m_dir->path() + QStringLiteral("/Disk");
        QVERIFY(QDir().mkpath(disk));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({share, disk});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 22, 15000);

        QVERIFY(drive.goAway());
        STEP(holdTheShare());
        player->seekTo(28.0, true);
        // The share is asked about once its first file after the one playing
        // fails...
        QTRY_VERIFY_WITH_TIMEOUT(g_heldQuestions > 0, 30000);
        // ...and while that question waits, the window goes on: its timers
        // run, and nothing else is tried.
        bool ran = false;
        QTimer::singleShot(0, this, [&ran] { ran = true; });
        QTRY_VERIFY_WITH_TIMEOUT(ran, 5000);
        QVERIFY2(g_waiting > 0, "the question was answered before the window was seen to go on");
        QCOMPARE(g_onWindowThread.load(), 0);
        QCOMPARE(loaded.count(), 1);
        QCOMPARE(failed.count(), 1);
        // The drive answers: the list goes on, past the rest of the share.
        g_letGo = true;
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 30000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("stays.mp4"));
        QCOMPARE(g_onWindowThread.load(), 0);
        QCOMPARE(failed.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        watch.look();
        QVERIFY2(watch.sawNote(QStringLiteral("Can't play 001.mp4 or 19 more: they are no longer there")),
                 qPrintable(watch.allNotes()));
        STEP(checkCalm(watch));
    }

    // Many files of a folder that stays are deleted while the list plays
    // (watched episodes cleared out): they are passed over at once too,
    // after one try, and the file after them plays.
    void deletedRunInAFolderThatStays()
    {
        STEP(newDir());
        const QString folder = m_dir->path() + QStringLiteral("/Episodes");
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), folder + QStringLiteral("/000 playing.mp4")));
        const QStringList gone = makeClips(folder, 200);
        QCOMPARE(gone.size(), 200);
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), folder + QStringLiteral("/999 stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({folder});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 202, 15000);
        for (const QString &file : gone)
            QVERIFY(QFile::remove(file));
        player->seekTo(28.0, true);

        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 30000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("999 stays.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        watch.look();
        // The disk is asked about the files after it for 250 ms at most at a
        // time (about 1 ms for these 200 on an idle machine), so on a very
        // busy machine a few more runs may be left to mpv; never one per
        // file, as before (200 tries).
        QVERIFY2(failed.count() >= 1 && failed.count() <= 5,
                 qPrintable(QStringLiteral("%1 deleted files were tried").arg(failed.count())));
        QCOMPARE(names(failed).first(), QStringLiteral("001.mp4"));
        QVERIFY2(watch.sawNote(QStringLiteral("Can't play 001.mp4 or ")), qPrintable(watch.allNotes()));
        QVERIFY2(watch.sawNote(QStringLiteral(" more: they are no longer there")), qPrintable(watch.allNotes()));
        for (const QString &file : gone)
            QVERIFY2(!m_window->playlist()->failureOf(file).isEmpty(), qPrintable(file));
        STEP(checkCalm(watch));
    }

    // The drive goes away while a file on it plays: mpv's data ends early.
    // The note says the file is no longer there, not that it is an
    // unfinished download; the rest of that drive is passed over without a
    // try; the next file elsewhere plays. mpv says the data ended early for
    // an MP4 ("partial file"), but not for a transport stream (TV
    // recordings), whose data can end anywhere; and mpv hands out its log
    // after its other news, so on a busy computer its word can come after
    // the end. Without it, the file it stopped in isn't named, but the rest
    // of the drive still goes in one step after one try, and nothing is
    // called cut short.
    void driveGoesWhileAFilePlays_data()
    {
        QTest::addColumn<QString>("clip");
        QTest::addColumn<int>("cutAt");        // bytes left of it
        QTest::addColumn<bool>("mpvSaysSo");   // mpv's word that its data ended early
        // 16 KB of 64: about 6 s in. 40 KB of 157: about 6 s in.
        QTest::newRow("MP4: mpv says the data ended") << QStringLiteral("clip_30s.mp4") << 16 * 1024 << true;
        QTest::newRow("transport stream: mpv says nothing") << QStringLiteral("seek_gop10s.ts") << 40 * 1024
                                                           << false;
    }

    void driveGoesWhileAFilePlays()
    {
        QFETCH(QString, clip);
        QFETCH(int, cutAt);
        QFETCH(bool, mpvSaysSo);
        const QString playing = QStringLiteral("1 playing.") + QFileInfo(clip).suffix();
        STEP(newDir());
        const QString stick = m_dir->path() + QStringLiteral("/Stick");
        const QString away = m_dir->path() + QStringLiteral("/Stick, unplugged");
        Drive drive(stick, away);
        QVERIFY(drive.made());
        QVERIFY(copy(clip, stick + QLatin1Char('/') + playing));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), stick + QStringLiteral("/2 next.mp4")));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), stick + QStringLiteral("/3 after.mp4")));
        const QString disk = m_dir->path() + QStringLiteral("/Disk");
        QVERIFY(QDir().mkpath(disk));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/4 stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        // Read as a USB stick is read: a little at a time (a 30 s clip of
        // 64 KB would otherwise be read whole at once), so the cut is met
        // while it plays.
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QSignalSpy ended(player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(player, &MpvPlayer::fileIncomplete);
        Watch watch(m_window.get());
        // Paused as it starts, so it has read only its start when the drive goes.
        QObject scope;
        connect(player, &MpvPlayer::fileLoaded, &scope, [player, playing](const QString &path) {
            if (path.endsWith(playing))
                player->pause();
        });
        m_window->openFiles({stick + QLatin1Char('/') + playing, stick + QStringLiteral("/2 next.mp4"),
                             stick + QStringLiteral("/3 after.mp4"), disk + QStringLiteral("/4 stays.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        QTest::qWait(300);
        // The drive goes: what is not read yet can't be, and its path is gone.
        QVERIFY(drive.goAway());
        QVERIFY(truncateTo(away + QLatin1Char('/') + playing, cutAt));
        player->play();

        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 30000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("4 stays.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        watch.look();
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY2(!watch.sawNote(QStringLiteral("cut short")), qPrintable(watch.allNotes()));
        QCOMPARE(m_window->playlist()->failureOf(stick + QStringLiteral("/3 after.mp4")),
                 QStringLiteral("the file is no longer there"));
        if (!mpvSaysSo)
            QCOMPARE(incomplete.count(), 0);
        // On a busy computer mpv's word can come late for the MP4 too: then
        // that row is checked as the other.
        if (incomplete.count() == 1) {
            // It stopped short, as mpv reads a drive that went away, and is
            // said to be gone, with the two after it, which aren't tried.
            QVERIFY2(watch.sawNote(playing + QStringLiteral(" stopped, and 2 more were skipped: they are no longer there")),
                     qPrintable(watch.allNotes()));
            QVERIFY2(failed.isEmpty(), qPrintable(names(failed).join(QStringLiteral(", "))));
            QCOMPARE(m_window->playlist()->failureOf(stick + QLatin1Char('/') + playing),
                     QStringLiteral("it stopped: the file is no longer there"));
        } else {
            // The next file is tried, once, and the one after it goes with it.
            QVERIFY2(watch.sawNote(QStringLiteral("Can't play 2 next.mp4 or 1 more: they are no longer there")),
                     qPrintable(watch.allNotes()));
            QCOMPARE(names(failed), QStringList{QStringLiteral("2 next.mp4")});
        }
        STEP(checkCalm(watch));
    }

    // The list is edited while the window waits for the share's answer
    // (which can take a dropped share's network timeout): a file added
    // above the current one, a row above it removed, the current row
    // dragged to the top, or a file added right after it. Once the answer
    // comes, the list goes on by itself, from where the file is now: past
    // the gone files that still follow it, after one try, or to the file
    // that follows it now.
    void listEditedWhileCheckWaits_data()
    {
        QTest::addColumn<int>("edit");
        QTest::addColumn<QString>("playsNext");
        QTest::addColumn<int>("tries");   // of gone files, in all
        QTest::newRow("file added above") << 0 << QStringLiteral("stays.mp4") << 1;
        QTest::newRow("row above removed") << 1 << QStringLiteral("stays.mp4") << 1;
        QTest::newRow("current row dragged to the top") << 2 << QStringLiteral("above.mp4") << 1;
        QTest::newRow("file added right after it") << 3 << QStringLiteral("added.mp4") << 1;
        QTest::newRow("no edit") << 4 << QStringLiteral("stays.mp4") << 1;
    }

    void listEditedWhileCheckWaits()
    {
        QFETCH(int, edit);
        QFETCH(QString, playsNext);
        QFETCH(int, tries);
        STEP(newDir());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        Drive drive(share, m_dir->path() + QStringLiteral("/Share, dropped"));
        QVERIFY(drive.made());
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), share + QStringLiteral("/000 playing.mp4")));
        QCOMPARE(makeClips(share, 20).size(), 20);
        const QString disk = m_dir->path() + QStringLiteral("/Disk");
        QVERIFY(QDir().mkpath(disk));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/above.mp4")));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/added.mp4")));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        // above.mp4, 000 playing.mp4, 001.mp4 to 020.mp4, stays.mp4
        m_window->openFiles({disk + QStringLiteral("/above.mp4"), share, disk + QStringLiteral("/stays.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 23, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("000 playing.mp4"));

        QVERIFY(drive.goAway());
        STEP(holdTheShare());
        player->seekTo(28.0, true);
        // 001.mp4 fails, and the list waits for the share's answer.
        QTRY_VERIFY_WITH_TIMEOUT(g_heldQuestions > 0, 30000);
        QCOMPARE(list->current(), share + QStringLiteral("/001.mp4"));
        const int row = list->currentIndex();
        QCOMPARE(row, 2);
        if (edit == 0)
            list->insert(0, {disk + QStringLiteral("/stays.mp4")});
        else if (edit == 1)
            list->remove({0});
        else if (edit == 2)
            list->move({row}, 0);
        else if (edit == 3)
            list->insert(row + 1, {disk + QStringLiteral("/added.mp4")});
        QCOMPARE(list->current(), share + QStringLiteral("/001.mp4"));
        g_letGo = true;
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 20000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), playsNext);
        QCOMPARE(failed.count(), tries);
    }

    // An answer that comes after the list has moved on is left out, also
    // while the list waits for a newer one: Next was pressed while the
    // share's answer about 001.mp4 was out, 002.mp4 failed too, and the
    // answer about 001.mp4 comes first. The list goes on once the answer
    // about 002.mp4 comes, past the rest of the share.
    void oldAnswerIsLeftOut()
    {
        STEP(newDir());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        Drive drive(share, m_dir->path() + QStringLiteral("/Share, dropped"));
        QVERIFY(drive.made());
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), share + QStringLiteral("/000 playing.mp4")));
        QCOMPARE(makeClips(share, 20).size(), 20);
        const QString disk = m_dir->path() + QStringLiteral("/Disk");
        QVERIFY(QDir().mkpath(disk));
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), disk + QStringLiteral("/stays.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        m_window->openFiles({share, disk + QStringLiteral("/stays.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 22, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);

        QVERIFY(drive.goAway());
        STEP(holdTheShare());
        player->seekTo(28.0, true);
        QTRY_COMPARE_WITH_TIMEOUT(g_checksAsking.load(), 1, 30000);   // about 001.mp4
        QCOMPARE(failed.count(), 1);
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 2, 15000);
        QCOMPARE(list->current(), share + QStringLiteral("/002.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(g_checksAsking.load(), 2, 15000);   // about 002.mp4
        // The answer about 001.mp4 comes, and is left out: nothing moves.
        g_checksLetGo = 1;
        QTRY_VERIFY_WITH_TIMEOUT(g_waiting == 1, 15000);
        QTest::qWait(500);
        QCOMPARE(list->current(), share + QStringLiteral("/002.mp4"));
        QCOMPARE(loaded.count(), 1);
        // The answer about 002.mp4: the list goes on, past the rest.
        g_checksLetGo = 2;
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 20000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("stays.mp4"));
        QCOMPARE(failed.count(), 2);
    }

    // A file cut short that is still there keeps its own note: it is an
    // unfinished download or copy, and the next file plays.
    void cutShortFileThatIsThereKeepsItsNote()
    {
        STEP(newDir());
        const QString folder = m_dir->path() + QStringLiteral("/Downloads");
        QVERIFY(QDir().mkpath(folder));
        QFile src(data(QStringLiteral("clip_30s.mp4")));
        QVERIFY(src.open(QIODevice::ReadOnly));
        QFile cut(folder + QStringLiteral("/1 cut short.mp4"));
        QVERIFY(cut.open(QIODevice::WriteOnly));
        QVERIFY(cut.write(src.read(8 * 1024)) == 8 * 1024);
        cut.close();
        QVERIFY(copy(QStringLiteral("clip_160x90.mp4"), folder + QStringLiteral("/2 next.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        Watch watch(m_window.get());
        m_window->openFiles({folder});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        watch.look();
        QVERIFY2(watch.sawNote(QStringLiteral("1 cut short.mp4 ended early: the file is cut short")),
                 qPrintable(watch.allNotes()));
        QVERIFY2(!watch.sawNote(QStringLiteral("no longer there")), qPrintable(watch.allNotes()));
        QVERIFY(m_window->playlist()->failureOf(folder + QStringLiteral("/1 cut short.mp4")).isEmpty());
    }

    // A disk or network folder stops giving its data while a film on it
    // plays, and gives it again a moment later. mpv takes the failed read for
    // the film's end, and says nothing. The film waits where it stopped, the
    // bar on that place and a note saying why, and plays on from there: with
    // a film after it, which doesn't start, and as the last of the list, held
    // there, which isn't at its end. If the disk doesn't answer in time, the
    // film is marked, with where it stopped, and the list goes on.
    void aDiskThatStopsForAMomentDoesNotEndTheFilm()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        QVERIFY(QDir().mkpath(share));
        const QString film = share + QStringLiteral("/1 film.mkv");
        const QString last = share + QStringLiteral("/2 last.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), last));
        constexpr int kStopsAtByte = 16 * 1024;   // of 130 KB: a few seconds in
        // And one with little to play, on a disk that answers.
        constexpr int kPlaysToByte = 8 * 1024;
        const QString noMore = m_dir->path() + QStringLiteral("/0 no more.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), noMore));
        QFile rest(noMore);
        QVERIFY(rest.open(QIODevice::ReadWrite) && rest.seek(kPlaysToByte));
        QVERIFY(rest.write(QByteArray(rest.size() - kPlaysToByte, '\0')) > 0);
        rest.close();

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy atEnd(player, &MpvPlayer::reachedEnd);
        const auto playing = [&loaded] { return QFileInfo(loaded.last().first().toString()).fileName(); };
        const auto *time = m_window->controls()->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        Watch watch(m_window.get());
        // What the key does, whether or not the window is the active one.
        const auto press = [this](Qt::Key key) {
            for (QAction *action : m_window->findChildren<QAction *>()) {
                if (action->shortcuts().contains(QKeySequence(key)))
                    action->trigger();
            }
        };
        // The film `name`, opened as the `load`th, stops where the disk does,
        // and plays on from there once that answers. A skip to `skipTo` while
        // it waits has it play on from there, and Pause pressed then has it
        // wait there, paused.
        const auto stopsAndPlaysOn = [&](const QString &name, int load, int skipTo = 0) {
            QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(name + QStringLiteral(" stopped at 0:0")),
                                      qPrintable(watch.allNotes()), 8000);
            QCOMPARE(loaded.count(), load);   // no other film has started
            QCOMPARE(playing(), name);
            QVERIFY2(!player->isAtEnd(), qPrintable(name));
            QVERIFY2(time->text().startsWith(QStringLiteral("0:0")) && time->text().endsWith(QStringLiteral("0:30")),
                     qPrintable(time->text()));
            const double stoppedAt = time->text().mid(2, 2).toDouble();
            QVERIFY2(stoppedAt >= 1, qPrintable(time->text()));
            if (skipTo > 0) {
                emit m_window->controls()->seekRequested(skipTo, true);
                QTest::qWait(100);   // what mpv makes of it, if it was asked
                QCOMPARE(time->text(), QStringLiteral("0:%1 / 0:30").arg(skipTo));
                QVERIFY2(!player->isAtEnd(), qPrintable(name));
                press(Qt::Key_MediaPause);
            }
            slowdrive::letGo();
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), load + 1, 5000);
            if (skipTo > 0) {
                QVERIFY(player->isPauseAsked());
                press(Qt::Key_MediaPlay);
            }
            QCOMPARE(playing(), name);
            const double from = skipTo > 0 ? skipTo : stoppedAt;
            QTRY_VERIFY_WITH_TIMEOUT(player->position() > from + 1.5, 5000);
            QVERIFY2(player->position() < from + 6, qPrintable(QString::number(player->position())));
            QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused(), 5000);   // mpv says so a moment after the skip
            QVERIFY2(!m_window->controls()->message().contains(QStringLiteral("stopped at")),
                     qPrintable(m_window->controls()->message()));
            QVERIFY(m_window->playlist()->failureOf(share + QLatin1Char('/') + name).isEmpty());
        };
        // Opened again where it ended, it ends there again: the list goes on,
        // with no word of a disk or of damage (it may be a whole file).
        slowdrive::failReads(share, kStopsAtByte);
        m_window->openFiles({noMore, film, last});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 8000);
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        QCOMPARE(QFileInfo(loaded.at(1).first().toString()).fileName(), QStringLiteral("0 no more.mkv"));
        QVERIFY2(!watch.sawNote(QStringLiteral("0 no more.mkv")), qPrintable(watch.allNotes()));
        STEP(stopsAndPlaysOn(QStringLiteral("1 film.mkv"), 3));

        // It stops again, for longer than it is waited for, as the person
        // skips to 0:20: the film is marked, with where it stopped, and the
        // next one comes.
        uitiming::setScaleForTests(0.01);
        slowdrive::failReads(share, kStopsAtByte);
        player->seek(20);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 5, 10000);
        QCOMPARE(playing(), QStringLiteral("2 last.mkv"));
        uitiming::setScaleForTests(0.1);
        const QString why = m_window->playlist()->failureOf(film);
        QVERIFY2(why.startsWith(QStringLiteral("it stopped at 0:20"))
                     && why.endsWith(QStringLiteral("its disk or network folder stopped answering")),
                 qPrintable(why));

        STEP(stopsAndPlaysOn(QStringLiteral("2 last.mkv"), 5, 15));

        // And again, on a disk that no longer answers at all, not even
        // whether the file is there: said when the wait is over. Play then
        // tries again, and it plays on from there.
        uitiming::setScaleForTests(0.01);
        slowdrive::failReads(share, kStopsAtByte);
        slowdrive::hold(share, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->playlist()->failureOf(last).isEmpty(), 10000);
        slowdrive::letGo();
        QCOMPARE(loaded.count(), 6);
        uitiming::setScaleForTests(0.1);
        press(Qt::Key_MediaPlay);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 7, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 16 && !player->isPaused(), 5000);
        QCOMPARE(atEnd.count(), 0);
        QVERIFY2(!watch.sawNote(QStringLiteral("cut short")), qPrintable(watch.allNotes()));
        STEP(checkCalm(watch));
    }

private:
    // The share's questions wait from now on (stalledShareExists()), until
    // the test lets them go; they are let go when the test function ends.
    void holdTheShare()
    {
        g_heldQuestions = 0;
        g_onWindowThread = 0;
        g_checksAsking = 0;
        g_checksLetGo = 0;
        g_letGo = false;
        missing::setExistsForTest(&stalledShareExists);
    }

    void newDir()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    /// A new window at a size of the user's, which the window system has made.
    void openWindow()
    {
        m_window = std::make_unique<MainWindow>();
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Software OpenGL (CI machines) draws black frames without it.
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        // Four times as fast: the same ends and starts, sooner.
        player->setMpvProperty(QStringLiteral("speed"), 4.0);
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

    /// No dialog stood in the way, and the window kept its size and place.
    void checkCalm(const Watch &watch)
    {
        QVERIFY2(watch.dialogs.isEmpty(), qPrintable(watch.dialogs.join(QStringLiteral(", "))));
        QVERIFY2(watch.otherSizes.isEmpty(), qPrintable(QStringLiteral("the window changed to ")
                                                            + watch.otherSizes.join(QStringLiteral(", "))));
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<MainWindow> m_window;
};

QTEST_MAIN(TestVanishedFiles)
#include "tst_vanished_files.moc"
