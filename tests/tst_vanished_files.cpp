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
//   - a file that changes while the player has it open (saved over, still
//     being recorded, deleted, emptied) plays as it now is, once it is
//     played again from its end.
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
#include "player/DiskLooks.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/MissingFiles.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QSlider>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QThread>
#include <QTest>
#include <QTimer>

#include <atomic>
#include <memory>
#include <thread>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

constexpr QSize kUserSize(820, 220);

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

/// The looks at the disk so far have ended, and the window has their answers.
bool looksAnswered()
{
    const bool ended = disklooks::waitForAll(10000);
    QCoreApplication::processEvents();
    return ended;
}

/// `path` written over in place, as an export saved once more does.
bool writeOver(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray bytesOf(const QString &name)
{
    QFile file(data(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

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

    // The file changes while the player has it open, and is played again
    // from its end: it plays as it now is, or says why it can't, in the
    // window as it was. (Before, one written over in place stood still at
    // its end, whatever was pressed, and one still being recorded played
    // only what there was of it as it was opened.) One that is as it was
    // plays again as ever, not opened again.
    void fileChangesUnderThePlayer_data()
    {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("now");   // null: deleted
        QTest::addColumn<int>("height");       // of the picture then; 0: it can't play
        QTest::addColumn<double>("length");
        QTest::addColumn<QString>("why");
        const QByteArray wide = bytesOf(QStringLiteral("color_160x90.mp4"));
        const QByteArray tall = bytesOf(QStringLiteral("color_720x1280.mp4"));
        const QByteArray recording = bytesOf(QStringLiteral("fragmented_6s.mp4"));
        QTest::newRow("saved over") << wide << tall << 1280 << 2.0 << QString();
        QTest::newRow("still being recorded") << recording.left(5121) << recording << 90 << 6.0 << QString();
        QTest::newRow("deleted") << wide << QByteArray() << 0 << 0.0
                                 << QStringLiteral("the file is no longer there");
        QTest::newRow("emptied") << wide << QByteArray("") << 0 << 0.0
                                 << QStringLiteral("the file is empty (0 bytes)");
        QTest::newRow("as it was") << wide << wide << 90 << 2.0 << QString();
    }
    void fileChangesUnderThePlayer()
    {
        QFETCH(QByteArray, before);
        QFETCH(QByteArray, now);
        QFETCH(int, height);
        QFETCH(double, length);
        QFETCH(QString, why);
        STEP(newDir());
        const QString file = m_dir->path() + QStringLiteral("/export.mp4");
        QVERIFY(writeOver(file, before));
        STEP(openWindow());
        STEP(takeTheKeys());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({file});
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 15000);
        QVERIFY(looksAnswered());
        if (now != before && !(now.isNull() ? QFile::remove(file) : writeOver(file, now))) {
#ifdef Q_OS_WIN
            QSKIP("Windows keeps a file that is open from being changed");
#endif
            QFAIL("the file couldn't be changed");
        }

        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QVERIFY(looksAnswered());
        if (height == 0) {
            QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
            QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->failureOf(file), why, 5000);
            QCOMPARE(loaded.count(), 1);
        } else {
            const int loads = now == before ? 1 : 2;
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), loads, 10000);
            QTRY_COMPARE_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("video-params/h")).toInt(), height, 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd() && !player->isPaused(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 10000);
            QVERIFY2(qAbs(player->duration() - length) < 0.3, qPrintable(QString::number(player->duration())));
            // From its end again: it is as it was opened now.
            QTest::keyClick(m_window.get(), Qt::Key_Space);
            QVERIFY(looksAnswered());
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd(), 5000);
            QCOMPARE(loaded.count(), loads);
            QVERIFY2(failed.isEmpty(), qPrintable(names(failed).join(QStringLiteral(", "))));
        }
        STEP(checkCalm(watch));
    }

    // Played again from a place in it (Left, the seek bar), the new version
    // plays from there: also where Left is pressed again while it opens. A
    // seek bar still held isn't taken out of the hand. A place that the new
    // version doesn't have, as it is shorter: from its start.
    void newVersionPlaysFromThePlaceAskedFor_data()
    {
        QTest::addColumn<QString>("now");
        QTest::addColumn<int>("lefts");     // 0: the seek bar, dragged
        QTest::addColumn<double>("from");
        QTest::newRow("Left twice") << QStringLiteral("clip_30s_sound.mp4") << 2 << 20.0;
        QTest::newRow("Left, and it is shorter") << QStringLiteral("clip_211f_30fps.mp4") << 1 << 0.0;
        QTest::newRow("the seek bar dragged") << QStringLiteral("clip_30s_sound.mp4") << 0 << 15.0;
    }
    void newVersionPlaysFromThePlaceAskedFor()
    {
        QFETCH(QString, now);
        QFETCH(int, lefts);
        QFETCH(double, from);
        STEP(newDir());
        const QString file = m_dir->path() + QStringLiteral("/export.mp4");
        QVERIFY(copy(QStringLiteral("clip_30s.mp4"), file));
        STEP(openWindow());
        STEP(takeTheKeys());
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({file});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 15000);
        player->seek(29.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 15000);
        QVERIFY(looksAnswered());
        if (!writeOver(file, bytesOf(now))) {
#ifdef Q_OS_WIN
            QSKIP("Windows keeps a file that is open from being changed");
#endif
            QFAIL("the file couldn't be changed");
        }

        for (int i = 0; i < lefts; ++i) {
            QTest::keyClick(m_window.get(), Qt::Key_Left);
            QVERIFY(looksAnswered());
        }
        if (lefts == 0) {
            m_window->showControls();
            auto *bar = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
            QVERIFY(bar && bar->isVisible());
            const int y = bar->height() / 2;
            const int right = bar->width() - bar->height() / 2;
            QTest::mousePress(bar, Qt::LeftButton, {}, QPoint(right, y));
            for (int x = right - 5; x > bar->width() / 2; x -= bar->width() / 10) {
                QTest::mouseMove(bar, QPoint(x, y));
                QVERIFY(looksAnswered());
                QVERIFY(bar->isSliderDown());
            }
            QTest::mouseMove(bar, QPoint(bar->width() / 2, y));
            QCOMPARE(loaded.count(), 1);
            QTest::mouseRelease(bar, Qt::LeftButton, {}, QPoint(bar->width() / 2, y));
        }
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 0 && !player->isSeeking() && !player->isPaused()
                                     && player->position() > 0,
                                 5000);
        QVERIFY2(player->position() > from - 1 && player->position() < from + 2,
                 qPrintable(QString::number(player->position())));
        QVERIFY(!player->playedToEnd());
        QCOMPARE(loaded.count(), 2);
    }

    // The disk takes its time to say that the file has changed: the window
    // doesn't wait, the one it has plays meanwhile, and Space pressed twice
    // opens the new one once.
    void slowDiskSaysLateThatTheFileChanged()
    {
        if (!slowdrive::available())
            QSKIP("no slow drive can be made here (it takes Linux with glibc)");
        STEP(newDir());
        const QString file = m_dir->path() + QStringLiteral("/export.mp4");
        QVERIFY(writeOver(file, bytesOf(QStringLiteral("clip_160x90.mp4"))));
        STEP(openWindow());
        STEP(takeTheKeys());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({file});
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 15000);
        QVERIFY(looksAnswered());
        // Saved as a new file in place of the old, which plays on.
        if (!QFile::remove(file) || !writeOver(file, bytesOf(QStringLiteral("clip_30s.mp4")))) {
#ifdef Q_OS_WIN
            QSKIP("Windows keeps a file that is open from being changed");
#endif
            QFAIL("the file couldn't be changed");
        }

        slowdrive::Scope back;
        slowdrive::hold(m_dir->path(), 20000);
        for (int press = 1; press <= 2; ++press) {
            QTest::keyClick(m_window.get(), Qt::Key_Space);
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd() && player->position() > 0, 5000);
            QTRY_COMPARE_WITH_TIMEOUT(slowdrive::looks(), press, 5000);
            QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 5000);
        }
        QCOMPARE(loaded.count(), 1);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 29, 10000);
        QVERIFY(looksAnswered());
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1, 5000);
        QCOMPARE(loaded.count(), 2);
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

    void takeTheKeys()
    {
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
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
