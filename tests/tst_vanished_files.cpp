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

#include "KeysActive.h"
#include "OwnSettings.h"
#include "SlowDrive.h"
#include "player/DiskLooks.h"
#include "player/MpvPlayer.h"
#include "player/ReadStops.h"
#include "player/MpvVideoWidget.h"
#include "playlist/MissingFiles.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"
#include "ui/UiTiming.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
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
#include <QSlider>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QThread>
#include <QTest>
#include <QTimer>
#include <QtEndian>

#include <mpv/client.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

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

/// A recording of 25 s, its last keyframe at 20 s, last written a day ago (one
/// still being recorded has its end told apart). Its last quarter is packets
/// with nothing in them (a transport stream's PID 0x1fff). Without those, mpv,
/// which reads on past that keyframe to the file's end, can say on a busy
/// computer that it has read nearly all of it: the film is then known to have
/// ended, and its disk isn't asked, which these tests are about.
bool makeRecording(const QString &to)
{
    if (!copy(QStringLiteral("seek_gop10s.ts"), to))
        return false;
    QFile file(to);
    QByteArray empty(188, '\xff');
    empty.replace(0, 4, QByteArray::fromHex("471fff10"));
    if (!file.open(QIODevice::Append) || file.write(empty.repeated(300)) != 300 * empty.size() || !file.flush())
        return false;
    return file.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime);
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

/// Does `then` once, just before the window asks for a film again whose disk
/// answers (it says so there: MainWindow::playOnFromStop()).
class AsItOpensAgain
{
public:
    explicit AsItOpensAgain(std::function<void()> then)
    {
        s_then = std::move(then);
        s_before = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &context, const QString &text) {
            if (s_then && text.startsWith(QLatin1String("The disk answers again")))
                std::exchange(s_then, nullptr)();
            s_before(type, context, text);
        });
    }
    ~AsItOpensAgain()
    {
        qInstallMessageHandler(s_before);
        s_then = nullptr;
    }
    bool done() const { return !s_then; }

private:
    static inline std::function<void()> s_then;
    static inline QtMessageHandler s_before = nullptr;
};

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
            // (No picture shows meanwhile, but for the last of the list: V
            // waits for one, and was greyed out.)
            const bool v = player->isIdle();
            QCOMPARE(v, name.startsWith(QLatin1Char('1')));
            if (v)
                press(Qt::Key_V);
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
            QTRY_COMPARE_WITH_TIMEOUT(player->isVrViewOn(), v, 5000);
            if (v)
                press(Qt::Key_V);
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

    // The last film of a list plays, V turns the flat view off, and the person
    // skips at once, just as its disk stops: a note says that it stopped, at
    // the place skipped to. mpv found nothing to play there and held the
    // film's end, paused; the skip, asked for again from further back
    // (MpvPlayer::Private::endSeek()), landed on the last picture mpv could
    // still read, and the film stood there with no word, in about a third of
    // these rounds.
    void aSkipRightAfterVAsTheLastFilmsDiskStopsSaysSo()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.01);
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        const auto filters = [player] { return player->getMpvProperty(QStringLiteral("vf")).toList().size(); };
        const vrview::Layout asSuggested;
        for (int round = 0; round < 6; ++round) {
            QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
            QSignalSpy stopped(ReadStops::of(player), &ReadStops::stopped);
            m_window->openFiles({film});
            QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && player->videoSize().isValid(), 8000);
            QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.3, 8000);
            QVERIFY(player->setVrView(true, asSuggested));
            QTRY_COMPARE_WITH_TIMEOUT(filters(), 1, 5000);
            QTest::qWait(100 + 7 * round);
            QVERIFY(player->setVrView(false, asSuggested));
            slowdrive::failReads(m_dir->path(), 16 * 1024);   // of 130 KB: a few seconds in
            player->seek(20);
            QVERIFY2(QTest::qWaitFor([&] { return !stopped.isEmpty(); }, 5000),
                     qPrintable(QStringLiteral("round %1: it stands at %2 s").arg(round).arg(player->position())));
            QCOMPARE(stopped.first().at(1).toDouble(), 20.0);
            slowdrive::letGo();
            player->stop();
            QTest::qWait(100);   // the disk's tries of before, answered
        }
    }

    // A film is paused, its disk stops giving its data, and the person skips:
    // the film stays at the place skipped to, a note says why, and it opens
    // there again, paused, once the disk answers. It went to its end, 0:30 /
    // 0:30, with no word: a skip in a paused film holds the film's end
    // (MpvPlayer::Private::staysAtItsEnd()), and the end that mpv says of a
    // failed read was held as the film's own. A skip pressed while it opens
    // again counts too, a stop after one more skip is a stop of its own, at
    // its own place, and the window keeps the size the person gave it, also
    // with "Fit Every Video Automatically" on.
    void aPausedSkipAsTheDiskStopsKeepsItsPlace_data()
    {
        QTest::addColumn<bool>("filmAfterIt");
        QTest::newRow("the last film") << false;
        QTest::newRow("with a film after it") << true;
    }
    void aPausedSkipAsTheDiskStopsKeepsItsPlace()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        QFETCH(bool, filmAfterIt);
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.mkv");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy atEnd(player, &MpvPlayer::reachedEnd);
        const auto *time = m_window->controls()->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        Watch watch(m_window.get());
        m_window->openFiles(filmAfterIt ? QStringList{film, next} : QStringList{film});
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1 && player->videoSize().isValid(), 10000);
        player->pause();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        const auto fitOff = qScopeGuard([this] { m_window->setAutoFit(false); });
        const QRect asGiven = m_window->geometry();
        m_window->setAutoFit(true);   // fits it at once
        QTRY_VERIFY_WITH_TIMEOUT(m_window->size() != asGiven.size(), 5000);
        m_window->setGeometry(asGiven);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), asGiven, 5000);
        watch.otherSizes.clear();

        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(15, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 film.mkv stopped at 0:15")),
                                  qPrintable(watch.allNotes() + time->text()), 5000);
        QTest::qWait(100);   // what mpv makes of its end
        QCOMPARE(time->text(), QStringLiteral("0:15 / 0:30"));
        QCOMPARE(loaded.count(), 1);
        const AsItOpensAgain skip([this, player] {
            // One more skip met the end where the disk had stopped, and the
            // window hears of that once it has asked for the film again: it
            // isn't the film's end (reachedEnd() below).
            slowdrive::failReads(m_dir->path(), 0);
            player->seekTo(15, true);
            QThread::msleep(100);
            slowdrive::letGo();
            QTimer::singleShot(0, m_window.get(), [this] { emit m_window->controls()->seekRequested(12, true); });
        });
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("1 film.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->isPaused(), 5000);
        QCOMPARE(time->text(), QStringLiteral("0:12 / 0:30"));
        QCOMPARE(m_window->controls()->message(), QString());

        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(9, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 film.mkv stopped at 0:09")),
                                  qPrintable(watch.allNotes() + time->text()), 5000);
        QCOMPARE(atEnd.count(), 0);
        STEP(checkCalm(watch));
    }

    // V is pressed as the film's disk stops giving its data. Where the
    // processor makes the flat view, mpv goes to the picture showing once
    // more, finds nothing to read, and gives the file's end as its time: the
    // last film of the list, or a paused one, went to its end with no word. It
    // is a stop where it played, and it plays on from there, as V has it.
    void vAsTheDiskStopsKeepsTheFilmsPlace_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::newRow("playing") << false;
        QTest::newRow("paused") << true;
    }
    void vAsTheDiskStopsKeepsTheFilmsPlace()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        QFETCH(bool, paused);
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy atEnd(player, &MpvPlayer::reachedEnd);
        Watch watch(m_window.get());
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 10000);
        m_window->toggleVrView();
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);   // (its pictures are looked at first)
        const double from = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > from + 1, 5000);
        if (paused) {
            player->pause();
            QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        }

        slowdrive::failReads(m_dir->path(), 0);
        // (Playing, once mpv has met the failed read, which it takes for the
        // file's end, and before it has played what it had read.)
        const auto metIt = [player] {
            return player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool();
        };
        if (!paused)
            QTRY_VERIFY_WITH_TIMEOUT(metIt(), 5000);
        m_window->toggleVrView();
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("film.mkv stopped at 0:0")),
                                  qPrintable(watch.allNotes()), 5000);
        QCOMPARE(loaded.count(), 1);
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && !player->isSeeking() && player->position() > from + 0.5, 5000);
        QVERIFY2(player->position() < from + 6, qPrintable(QString::number(player->position())));
        QVERIFY(!player->isVrViewOn());
        QCOMPARE(player->isPauseAsked(), paused);
        QCOMPARE(atEnd.count(), 0);
        STEP(checkCalm(watch));
    }

    // The same where the disk fails for a moment only, in the film's last
    // minute: it answers again by the time it is asked. That was taken for the
    // film's end, as after a skip past its last keyframe, and 10 s into a film
    // of 30 s it was over.
    void vAsTheDiskFailsForAMomentIsNoEnd_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::newRow("playing") << false;
        QTest::newRow("paused") << true;
    }
    void vAsTheDiskFailsForAMomentIsNoEnd()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        QFETCH(bool, paused);
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy atEnd(player, &MpvPlayer::reachedEnd);
        QSignalSpy stopped(ReadStops::of(player), &ReadStops::stopped);
        // The disk answers from the moment that the player says it stopped:
        // the window's first try of it comes after (tryStoppedDisk()).
        connect(ReadStops::of(player), &ReadStops::stopped, player, [] { slowdrive::letGo(); });
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 10000);
        m_window->toggleVrView();
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);
        // (On from there, for mpv to have said how far into the file it reads:
        // it is asked a few times a second.)
        const double from = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > from + 0.6, 5000);
        if (paused) {
            m_window->togglePlayPause();
            QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        }

        slowdrive::failReads(m_dir->path(), 0);
        const auto eof = [player] {
            return player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool();
        };
        if (!paused)
            QTRY_VERIFY_WITH_TIMEOUT(eof(), 5000);
        m_window->toggleVrView();
        QTRY_VERIFY_WITH_TIMEOUT(!stopped.isEmpty(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QCOMPARE(player->isPauseAsked(), paused);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && !player->isSeeking() && player->position() > from + 0.3, 5000);
        QVERIFY2(player->position() < from + 6, qPrintable(QString::number(player->position())));
        QCOMPARE(atEnd.count(), 0);
    }

    // The bar dragged in a paused film goes from keyframe to keyframe, and is
    // let go as the film's disk stops: the film stays there. The way from the
    // hand to the keyframe it showed, 9 s here, was taken for the time that
    // the film's pictures stand for, and any place within two and a half of
    // those before its end for the end: the bar went to 0:25 / 0:25, with no
    // word. (Seldom, a plain skip did the same, wherever it went:
    // aPausedSkipAsTheDiskStopsKeepsItsPlace().)
    void theBarLetGoAsTheDiskStopsKeepsItsPlace()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.ts");
        QVERIFY(makeRecording(film));   // a keyframe every 10 s, and a skip shows the next one
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        Watch watch(m_window.get());
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.1 && player->videoSize().isValid(), 10000);
        player->pause();
        emit m_window->controls()->seekRequested(11, false);   // as the bar says while it moves
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > 19, 5000);
        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(11, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("film.ts stopped at 0:11")),
                                  qPrintable(watch.allNotes() + QString::number(player->position())), 5000);
        const auto *time = m_window->controls()->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        QCOMPARE(time->text(), QStringLiteral("0:11 / 0:25"));
        STEP(checkCalm(watch));
    }

    // A slide show without sound, skipped to its last picture from more than a
    // minute before its end: it ends there, and the next file plays. It was
    // taken for one whose disk had stopped, and opened again at that place,
    // again and again. The second one's last picture stands for far longer
    // than those before it, which nothing tells beforehand: that one may be
    // opened again, once.
    void aSlideShowSkippedToItsLastPictureEnds()
    {
        if (!slowdrive::available())
            QSKIP("a drive that answers slowly can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QStringList files{m_dir->path() + QStringLiteral("/1.mp4"), m_dir->path() + QStringLiteral("/2.mp4"),
                                m_dir->path() + QStringLiteral("/3.mkv")};
        QVERIFY(copy(QStringLiteral("slides_80s.mp4"), files.at(0)));         // at 0:00 and 1:20
        QVERIFY(copy(QStringLiteral("slides_last_long.mp4"), files.at(1)));   // five in half a second, and at 1:20
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), files.at(2)));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk asked after 0.1 s
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));   // not all read as it opens
        // The last picture comes that late after the skip that mpv says, with
        // it, how far it has read: most of the file is left then.
        QString loaded;
        connect(player, &MpvPlayer::fileLoaded, this, [this, &loaded](const QString &path) {
            loaded += QFileInfo(path).baseName();
            slowdrive::stallReads(m_dir->path(), 30000, 300);
        });
        connect(player, &MpvPlayer::endOfFile, this, [] { slowdrive::letGo(); });
        Watch watch(m_window.get());
        m_window->openFiles(files);
        QTRY_COMPARE_WITH_TIMEOUT(loaded, QStringLiteral("1"), 10000);
        emit m_window->controls()->seekRequested(0.5, true);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.size() > 1, 5000);
        QCOMPARE(loaded, QStringLiteral("12"));
        emit m_window->controls()->seekRequested(0.5, true);
        QTRY_VERIFY2_WITH_TIMEOUT(loaded.endsWith(QLatin1Char('3')) || loaded.size() > 3, qPrintable(loaded), 5000);
        QVERIFY2(loaded == QStringLiteral("1223") || loaded == QStringLiteral("123"), qPrintable(loaded));
        QVERIFY2(watch.allNotes().isEmpty(), qPrintable(watch.allNotes()));
    }

    // The disk gives errors as the film opens: that is said, and not that the
    // film is damaged, as it was. A file that is, or is no film, or is empty,
    // is still called so.
    void aDiskThatFailsAsAFilmOpensIsSaid()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mkv");
        const QString mp4 = m_dir->path() + QStringLiteral("/index last.mp4");
        const QString noise = m_dir->path() + QStringLiteral("/noise.mkv");
        const QString empty = m_dir->path() + QStringLiteral("/empty.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film) && copy(QStringLiteral("clip_160x90.mp4"), mp4));
        QFile file(noise);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(QByteArray(100000, 'n')) == 100000);
        file.close();
        QFile none(empty);
        QVERIFY(none.open(QIODevice::WriteOnly));
        none.close();
        const QString disk = QStringLiteral("its disk or network folder gives errors, so it can't be read");
        const QString damaged = QStringLiteral("it is not a video or audio file, or it is damaged or incomplete");
        const auto why = [](const QString &path) { return MpvPlayer::describeLoadError(path, MPV_ERROR_UNKNOWN_FORMAT); };

        STEP(openWindow());
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        slowdrive::failReads(m_dir->path(), 0);
        m_window->openFiles({film});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->failureOf(film), disk, 10000);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Can't play film.mkv: ") + disk);
        // At its end alone, where an MP4's index can be.
        slowdrive::failReads(m_dir->path(), QFileInfo(mp4).size() - 1000);
        QCOMPARE(why(mp4), disk);
        // Where a song's sound begins alone, after a tag of 100,010 bytes with
        // its cover.
        const QString song = m_dir->path() + QStringLiteral("/song.mp3");
        QFile tagged(song);
        QVERIFY(tagged.open(QIODevice::WriteOnly));
        tagged.write(QByteArray::fromHex("4944330300000006" "0d20") + QByteArray(200000, '\0'));
        tagged.close();
        slowdrive::failReads(m_dir->path(), 100010, 110000);
        QCOMPARE(why(song), disk);
        // So in the other kinds of song, after 200,000 bytes of cover and more
        // (a FLAC block, an MP4 box, Ogg pages); and in the cover itself.
        const QByteArray cover(200000, '\0');
        const QByteArray page = QByteArrayLiteral("OggS") + QByteArray(2, '\0') + QByteArray(8, '\xff') + QByteArray(12, '\0')
                                + QByteArray(1, '\xff') + QByteArray(255, '\xff') + QByteArray(255 * 255, '\0');
        const QList<std::pair<QString, QByteArray>> songs = {
            {QStringLiteral("/song.flac"), QByteArrayLiteral("fLaC") + QByteArray::fromHex("86030d40") + cover},
            {QStringLiteral("/song.m4a"), QByteArray::fromHex("0000000866747970" "00030d48") + "free" + cover},
            {QStringLiteral("/song.opus"), page + page + page + page}};
        for (const auto &[name, head] : songs) {
            const QString covered = m_dir->path() + name;
            QFile out(covered);
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write(head + (name.endsWith(QLatin1String("opus")) ? QByteArrayLiteral("OggS") + QByteArray(4, '\1')
                                                                   : QByteArray::fromHex("7fffffff") + "mdat")
                      + cover);
            out.close();
            slowdrive::failReads(m_dir->path(), head.size() + 8, head.size() + 9000);
            QVERIFY2(why(covered) == disk, qPrintable(name));
            slowdrive::failReads(m_dir->path(), 90000, 100000);
            QVERIFY2(why(covered) == disk, qPrintable(name));
        }
        // An MP4's index after its sound, longer than a look at the file's end
        // (a song's cover, a long film): where it begins alone.
        const QString late = m_dir->path() + QStringLiteral("/late.m4a");
        QFile lateFile(late);
        QVERIFY(lateFile.open(QIODevice::WriteOnly));
        lateFile.write(QByteArray::fromHex("0000000866747970" "00030d48") + "mdat" + cover + QByteArray::fromHex("00030d48") + "moov" + cover);
        lateFile.close();
        slowdrive::failReads(m_dir->path(), 200016, 210000);
        QCOMPARE(why(late), disk);
        slowdrive::letGo();
        for (const QString &path : {film, mp4, noise, song, late, m_dir->path() + songs.at(0).first})
            QCOMPARE(why(path), damaged);
        QCOMPARE(why(empty), QStringLiteral("the file is empty (0 bytes)"));
        // The disk answers again: the film plays.
        m_window->openFiles({film});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
    }

    // The disk answers for a moment, and stops again before the film has
    // opened: the same wait goes on, the film isn't marked, and it plays on
    // from its place in the end. It was called damaged, and the next one
    // played. And if the disk never comes back, the next film is paused, as
    // the person had left this one.
    void aDiskThatStopsAgainAsTheFilmOpensIsWaitedForStill()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString share = m_dir->path() + QStringLiteral("/Share");
        QVERIFY(QDir().mkpath(share));
        const QString film = share + QStringLiteral("/1 film.mkv");
        const QString aside = share + QStringLiteral("/aside");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        STEP(openWindow());
        uitiming::setScaleForTests(0.2);   // the disk tried every 0.2 s, for 4 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        const auto *time = m_window->controls()->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        Watch watch(m_window.get());
        m_window->openFiles({film, next});
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1 && player->videoSize().isValid(), 10000);
        player->pause();
        slowdrive::failReads(share, 0);
        emit m_window->controls()->seekRequested(15, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 film.mkv stopped at 0:15")),
                                  qPrintable(watch.allNotes()), 5000);
        uitiming::setScaleForTests(0.5);   // time enough for what follows: 10 s
        // It can be read there, and not opened.
        QVERIFY(QFile::rename(film, aside));
        QFile unreadable(film);
        QVERIFY(unreadable.open(QIODevice::WriteOnly) && unreadable.resize(QFileInfo(aside).size()));
        unreadable.close();
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(failed.count() > 0, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(time->text(), QStringLiteral("0:15 / 0:30"), 5000);
        QVERIFY(QFile::remove(film) && QFile::rename(aside, film));
        // A skip meanwhile moves the place, as before.
        emit m_window->controls()->seekRequested(12, true);
        QCOMPARE(time->text(), QStringLiteral("0:12 / 0:30"));
        m_window->toggleVrView();   // V counts once its picture shows
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("1 film.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->isPaused(), 5000);
        QCOMPARE(time->text(), QStringLiteral("0:12 / 0:30"));
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 5000);
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
        QVERIFY2(!watch.sawNote(QStringLiteral("Can't play")), qPrintable(watch.allNotes()));

        uitiming::setScaleForTests(0.01);   // waited for 0.2 s
        slowdrive::failReads(share, 0);
        emit m_window->controls()->seekRequested(20, true);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 5000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("2 next.mkv"));
        QVERIFY(m_window->playlist()->failureOf(film).startsWith(QStringLiteral("it stopped at 0:20")));
        QVERIFY(player->isPauseAsked());
        STEP(checkCalm(watch));
    }

    // The disk answers, and stops again as the film has just opened, before
    // its first picture or, of a transport stream, its length are known: the
    // same wait goes on. It was said to have no picture, and the next one
    // played, or, the last of the list, stood paused with no word.
    void aDiskThatStopsAgainAsTheFilmHasOpenedIsWaitedForStill_data()
    {
        QTest::addColumn<bool>("filmAfterIt");
        QTest::newRow("the last film") << false;
        QTest::newRow("with a film after it") << true;
    }
    void aDiskThatStopsAgainAsTheFilmHasOpenedIsWaitedForStill()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        QFETCH(bool, filmAfterIt);
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.ts");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(copy(QStringLiteral("screen_recording_gop10s.ts"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        {   // Not one still being recorded, whose end is told apart.
            QFile old(film);
            QVERIFY(old.open(QIODevice::ReadWrite)
                    && old.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime));
        }
        STEP(openWindow());
        uitiming::setScaleForTests(0.2);   // the disk tried every 0.2 s, for 4 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        Watch watch(m_window.get());
        m_window->openFiles(filmAfterIt ? QStringList{film, next} : QStringList{film});
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1 && player->videoSize().isValid(), 10000);
        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(15, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 film.ts stopped at 0:15")),
                                  qPrintable(watch.allNotes()), 5000);
        // Just before the film is asked for again (playOnFromStop() says so):
        // its start can be read, and no more. (Seen a moment later, by a
        // timer, all of so small a file has been read on a busy computer.)
        const AsItOpensAgain failing([this] { slowdrive::failReads(m_dir->path(), 16 * 1024); });
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(failing.done() && slowdrive::readsFailed() > 0, 5000);
        // Said again: it is waited for still.
        QTRY_VERIFY2_WITH_TIMEOUT(m_window->controls()->message().startsWith(QStringLiteral("1 film.ts stopped at 0:15")),
                                  qPrintable(watch.allNotes()), 5000);
        slowdrive::letGo();
        QTRY_VERIFY2_WITH_TIMEOUT(player->position() > 16 && !player->isPaused(), qPrintable(watch.allNotes()), 8000);
        QVERIFY2(player->position() < 20, qPrintable(QString::number(player->position())));
        for (int i = 0; i < loaded.count(); ++i)
            QCOMPARE(QFileInfo(loaded.at(i).first().toString()).fileName(), QStringLiteral("1 film.ts"));
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
        QVERIFY2(!watch.sawNote(QStringLiteral("Can't play")), qPrintable(watch.allNotes()));
        STEP(checkCalm(watch));
    }

    // The last film of a list has opened, and its disk stops before its first
    // picture: an MP4 tells its length and tracks by its index, at its start,
    // and none of what that lists can be read. Its end was then held as one
    // with nothing in it to play (MpvPlayer::Private::endIfNothingPlayed()),
    // and the film called damaged at once. It waits, and plays once the disk
    // answers.
    void aDiskThatStopsBeforeTheFirstPictureIsWaitedFor()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mp4");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mp4"), film));
        QFile file(film);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const qint64 indexEnds = file.readAll().indexOf("mdat") + 4;
        file.close();
        QVERIFY(indexEnds > 4 && indexEnds < 16 * 1024);
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        slowdrive::failReads(m_dir->path(), indexEnds);
        m_window->openFiles({film});
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("film.mp4 stopped at 0:00")) || failed.count() > 0,
                                  qPrintable(watch.allNotes()), 10000);
        QVERIFY2(failed.isEmpty(), qPrintable(watch.allNotes()));
        QCOMPARE(loaded.count(), 1);
        slowdrive::letGo();
        QTRY_VERIFY2_WITH_TIMEOUT(player->position() > 0.5 && !player->isPaused(), qPrintable(watch.allNotes()), 5000);
        QCOMPARE(loaded.count(), 2);
        QVERIFY(failed.isEmpty() && m_window->playlist()->failureOf(film).isEmpty());
        STEP(checkCalm(watch));
    }

    // A song with a cover, and a disk with errors only where its sound begins:
    // its start and its end can be read, so it was called damaged, and the
    // next song played. It waits, and plays once the disk answers.
    void aDiskThatFailsWhereASongsSoundBeginsIsWaitedFor()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        // The sound further in than a try of the disk reads (1,200,000 bytes
        // of FLAC's own padding, as a big cover), and more after it. It says
        // it is 30 s long: a song of 2 s is over where it begins.
        QFile tone(data(QStringLiteral("tone_cover.flac")));
        QVERIFY(tone.open(QIODevice::ReadOnly));
        QByteArray bytes = tone.readAll();
        bytes.replace(22, 4, QByteArray::fromHex("00142ff8"));   // samples, 44,100 a second
        bytes.insert(4 + 4 + 34, QByteArray::fromHex("01124f80") + QByteArray(1200000, '\0'));   // after "fLaC" and the first block
        qint64 sound = 4;
        for (bool last = false; !last; sound += 4 + (qFromBigEndian<quint32>(bytes.constData() + sound) & 0xffffff))
            last = bytes.at(sound) & 0x80;
        const qint64 soundEnds = bytes.size();
        bytes.append(QByteArray(70000, '\0'));
        const QString song = m_dir->path() + QStringLiteral("/1 song.flac");
        const QString next = m_dir->path() + QStringLiteral("/2 next.flac");
        QFile file(song);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        QVERIFY(copy(QStringLiteral("tone.flac"), next));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        slowdrive::failReads(song, sound, soundEnds);
        m_window->openFiles({song, next});
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 song.flac stopped at 0:00")) || failed.count() > 0,
                                  qPrintable(watch.allNotes()), 10000);
        QVERIFY2(failed.isEmpty(), qPrintable(m_window->playlist()->failureOf(song)));
        slowdrive::letGo();
        QTRY_VERIFY2_WITH_TIMEOUT(player->position() > 0.05, qPrintable(watch.allNotes()), 5000);
        QCOMPARE(player->currentFile(), song);
        QVERIFY(failed.isEmpty() && m_window->playlist()->failureOf(song).isEmpty());
    }

    // The bar held past the last keyframe of a recording finds nothing to
    // play there: its disk is asked whether it stopped. Moved on before the
    // disk has answered, that is the film's end still. It was taken for a
    // stop, and the whole film opened again under the hand that held the bar.
    void aFilmHeldNearItsEndIsNotOpenedAgainAsItsDiskIsAsked()
    {
        if (!slowdrive::available())
            QSKIP("a drive that answers slowly can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.ts");
        QVERIFY(makeRecording(film));
        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);   // four times as fast, 22.5 s is near its end
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy asked(ReadStops::of(player), &ReadStops::stopped);
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 20 && player->position() > 0.1, 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        // As the bar says while it moves (ControlBar): to a keyframe.
        const auto dragTo = [&](double seconds) { emit m_window->controls()->seekRequested(seconds, false); };
        slowdrive::hold(m_dir->path(), 5000);   // what is open can be read
        dragTo(22.7);
        QTRY_VERIFY_WITH_TIMEOUT(asked.count() == 1, 5000);
        QVERIFY(slowdrive::waitUntilHeld());
        dragTo(24);
        QTest::qWait(50);
        slowdrive::letGo();
        QTest::qWait(400);   // for a film opened again
        QCOMPARE(loaded.count(), 1);
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());

        // And back: it goes there, paused.
        dragTo(7.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() < 11, 5000);
        QVERIFY(player->isPaused());
        QCOMPARE(loaded.count(), 1);
    }

    // What the person presses while a film's disk is asked whether it stopped
    // (above) counts once that has answered, as it would have at once: the
    // bar let go further on has the film go there, not end, and Pause and
    // Play hold for what comes next. On a network folder the answer can take
    // seconds: the film's last part was passed over, and Play was lost.
    void whatIsPressedAsTheDiskIsAskedCounts_data()
    {
        QTest::addColumn<bool>("paused");       // before
        QTest::addColumn<QString>("pressed");   // as the disk is asked
        QTest::addColumn<bool>("last");         // of the list: mpv holds it at its end, paused
        QTest::newRow("the bar let go, playing") << false << QStringLiteral("bar") << false;
        QTest::newRow("the bar let go, paused") << true << QStringLiteral("bar") << false;
        QTest::newRow("the bar let go, playing, the last film") << false << QStringLiteral("bar") << true;
        QTest::newRow("the bar let go, paused, the last film") << true << QStringLiteral("bar") << true;
        QTest::newRow("Pause") << false << QStringLiteral("pause") << false;
        QTest::newRow("Play") << true << QStringLiteral("play") << false;
    }
    void whatIsPressedAsTheDiskIsAskedCounts()
    {
        if (!slowdrive::available())
            QSKIP("a drive that answers slowly can't be had here (SlowDrive.h)");
        QFETCH(bool, paused);
        QFETCH(QString, pressed);
        QFETCH(bool, last);
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.ts");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(makeRecording(film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);   // four times as fast, 22.5 s is near its end
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy asked(ReadStops::of(player), &ReadStops::stopped);
        m_window->openFiles(last ? QStringList{film} : QStringList{film, next});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 20 && player->position() > 0.1, 10000);
        if (paused) {
            player->pause();
            QTRY_VERIFY(player->isPaused());
        }
        slowdrive::hold(m_dir->path(), 5000);   // what is open can be read
        emit m_window->controls()->seekRequested(22.7, false);   // the bar moves
        QTRY_VERIFY_WITH_TIMEOUT(asked.count() == 1, 5000);
        QVERIFY(slowdrive::waitUntilHeld());
        QTest::qWait(100);   // for mpv to end it, where it does
        if (pressed == QLatin1String("bar")) {
            emit m_window->controls()->seekRequested(22.8, true);
        } else {
            for (QAction *action : m_window->findChildren<QAction *>()) {
                if (action->shortcuts().contains(QKeySequence(pressed == QLatin1String("play") ? Qt::Key_MediaPlay
                                                                                                : Qt::Key_MediaPause)))
                    action->trigger();
            }
        }
        slowdrive::letGo();
        if (pressed == QLatin1String("bar")) {
            QTRY_VERIFY2_WITH_TIMEOUT(!player->isStarting() && !player->isSeeking() && player->position() > 22.5
                                          && player->position() < 24.5,
                                      qPrintable(QString::number(player->position())), 5000);
            QCOMPARE(player->isPauseAsked(), paused);
            QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("1 film.ts"));
            if (last && !paused)
                QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && player->position() > 24, 5000);   // it plays on
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("2 next.mkv"));
        QCOMPARE(player->isPauseAsked(), pressed == QLatin1String("pause"));
    }

    // A damaged film, with little of it to play, on a disk so slow that each
    // look at it counts as one not answered: the list goes on once the wait
    // is over. It was opened again, and ended there again, without end.
    void aDamagedFilmOnASlowDiskIsNotOpenedWithoutEnd()
    {
        if (!slowdrive::available())
            QSKIP("a drive that answers slowly can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.mkv");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        constexpr int kPlaysToByte = 8 * 1024;
        QFile rest(film);
        QVERIFY(rest.open(QIODevice::ReadWrite) && rest.seek(kPlaysToByte));
        QVERIFY(rest.write(QByteArray(rest.size() - kPlaysToByte, '\0')) > 0);
        rest.close();
        STEP(openWindow());
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        uitiming::setScaleForTests(0.005);   // waited for 0.1 s; a look of 15 ms is one not answered
        slowdrive::slowDown(m_dir->path(), 25);
        m_window->openFiles({film, next});
        const auto playing = [&loaded] {
            return loaded.isEmpty() ? QString() : QFileInfo(loaded.last().first().toString()).fileName();
        };
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("2 next.mkv"), 12000);
        QVERIFY2(loaded.count() <= 5, qPrintable(QString::number(loaded.count())));
    }

    // A time mpv gave before the film was opened again, heard only then,
    // doesn't end the wait: held where its disk stopped, a film may stand at
    // its end for mpv. If the disk stops once more as it opens, it is waited
    // for still. It was called damaged, and the next one played.
    void aTimeHeardLateDoesNotEndTheWait()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/1 film.mkv");
        const QString next = m_dir->path() + QStringLiteral("/2 next.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), next));
        STEP(openWindow());
        uitiming::setScaleForTests(0.2);   // the disk tried every 0.2 s, for 4 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({film, next});
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1 && player->videoSize().isValid(), 10000);
        player->pause();
        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(15, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("1 film.mkv stopped at 0:15")),
                                  qPrintable(watch.allNotes()), 5000);
        const AsItOpensAgain late([this, player] {
            slowdrive::failReads(m_dir->path(), 0);
            QTimer::singleShot(0, player, [player] { emit player->positionChanged(30); });
        });
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(late.done() && failed.count() > 0, 5000);
        QTest::qWait(100);   // what the window makes of it
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("1 film.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->isPaused(), 5000);
        QVERIFY2(player->position() > 14 && player->position() < 16, qPrintable(QString::number(player->position())));
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
    }

    // The last film of a list, whose disk answered only for a moment, too
    // short to open it again, and then not until the wait was over: mpv no
    // longer holds it. Play tries again, from its place. It started the list
    // again, from its first film.
    void playTriesAgainAFilmThatCouldNotOpenAgain()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString first = m_dir->path() + QStringLiteral("/1 first.mkv");
        const QString film = m_dir->path() + QStringLiteral("/2 film.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), first));
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.05);   // the disk tried every 0.05 s, for 1 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        Watch watch(m_window.get());
        m_window->openFiles({first, film});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        m_window->playRow(1);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1 && player->videoSize().isValid(), 10000);
        const AsItOpensAgain failing([this] { slowdrive::failReads(m_dir->path(), 0); });
        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(15, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("2 film.mkv stopped at 0:15")),
                                  qPrintable(watch.allNotes()), 5000);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(failing.done() && !m_window->playlist()->failureOf(film).isEmpty(), 10000);
        QVERIFY(player->isIdle());
        slowdrive::letGo();
        for (QAction *action : m_window->findChildren<QAction *>()) {
            if (action->shortcuts().contains(QKeySequence(Qt::Key_MediaPlay)))
                action->trigger();
        }
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 5000);
        QCOMPARE(QFileInfo(loaded.last().first().toString()).fileName(), QStringLiteral("2 film.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > 14 && !player->isPaused(), 5000);
    }

    // A link whose data stops coming has no disk to wait for: it is said to
    // be cut short, and that is its end.
    void aLinkThatStopsEndsAsCutShort()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy atEnd(player, &MpvPlayer::reachedEnd);
        Watch watch(m_window.get());
        slowdrive::failReads(m_dir->path(), 16 * 1024);
        m_window->playlist()->append({QStringLiteral("file://") + film});
        m_window->playRow(0);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("cut short")), qPrintable(watch.allNotes()), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(atEnd.count(), 1, 1000);
        QVERIFY2(!watch.sawNote(QStringLiteral("stopped at")), qPrintable(watch.allNotes()));
    }

    // Fit has trimmed a film's black bars, and its disk stops for a moment.
    // Opened again, the film is trimmed as it was: it came back with its
    // bars, and with more at its sides, in the window fitted to it without.
    void aFilmThatFitTrimmedIsTrimmedAfterItsDiskStopped()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/film.mkv");
        QVERIFY(copy(QStringLiteral("bars_edge_hevc10.mkv"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.1);   // the disk tried every 0.1 s, for 2 s
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);   // 6 s long: 3 s from its end must not be near it
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        player->pause();
        const QSize stored = player->videoSize();
        emit m_window->controls()->fitClicked();
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().height() < stored.height(), 15000);
        const QSize trimmed = player->videoSize();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controls()->message().contains(QStringLiteral("fitted")), 5000);
        Watch watch(m_window.get());
        slowdrive::failReads(m_dir->path(), 0);
        emit m_window->controls()->seekRequested(3, true);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("film.mkv stopped at 0:03")),
                                  qPrintable(watch.allNotes()), 5000);
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), trimmed, 5000);
        QVERIFY(player->isPictureTrimmed());
        STEP(checkCalm(watch));   // the window as it was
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
#ifdef Q_OS_WIN
        if (now.isNull() && QFileInfo::exists(file)) {
            // Windows may keep a deleted file under its name for as long as a
            // program has it open, and then nobody can tell that it is gone.
            // Here that must be the player alone, with the film that it plays:
            // the name goes as the player lets go of it.
            STEP(keepTheKeys());
            QTest::keyClick(m_window.get(), Qt::Key_Space);
            QVERIFY(looksAnswered());
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd() || failed.count() == 1, 10000);
            m_window->clearPlaylist();
            QTRY_VERIFY2_WITH_TIMEOUT(!QFileInfo::exists(file), "the player still holds the deleted file", 10000);
            STEP(checkCalm(watch));
            QSKIP("Windows kept the deleted file's name until the player closed it: nothing told the player");
        }
#endif

        STEP(keepTheKeys());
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
            STEP(keepTheKeys());
            QTest::keyClick(m_window.get(), Qt::Key_Space);
            QVERIFY(looksAnswered());
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd(), 5000);
            QCOMPARE(loaded.count(), loads);
            QVERIFY2(failed.isEmpty(), qPrintable(names(failed).join(QStringLiteral(", "))));
        }
        STEP(checkCalm(watch));
    }

    // Written just as it is opened: the look at the file may find the new
    // version where mpv opened the old one. It counts as changed, so it is
    // opened again as it is played from its end: once, not each time.
    void fileWrittenAsItOpensIsOpenedAgainOnce()
    {
        STEP(newDir());
        const QString file = m_dir->path() + QStringLiteral("/export.mp4");
        QVERIFY(writeOver(file, bytesOf(QStringLiteral("color_160x90.mp4"))));
        STEP(openWindow());
        STEP(takeTheKeys());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({file});
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 15000);
        QVERIFY(looksAnswered());
        QCOMPARE(loaded.count(), 1);

        // Its date falls between the opening and the look's answer.
        {
            QFile touched(file);
            QVERIFY(touched.open(QIODevice::ReadWrite));
            if (!touched.setFileTime(QDateTime::currentDateTime().addMSecs(1000), QFileDevice::FileModificationTime))
                QSKIP("a file's date can't be set here");
        }
        m_window->playRow(0);
        QThread::msleep(1500);   // the window's thread: the answer comes after it
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 15000);
        QVERIFY(looksAnswered());
        for (int press = 1; press <= 2; ++press) {
            STEP(keepTheKeys());
            QTest::keyClick(m_window.get(), Qt::Key_Space);
            QVERIFY(looksAnswered());
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!player->playedToEnd(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 10000);
        }
        QCOMPARE(loaded.count(), 3);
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
            STEP(keepTheKeys());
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

    // Saved over while it plays, as by a program that exports it once more:
    // empty at first, which ends the film as a disk that stops does. It waits
    // for the new version, and no disk is blamed; if that takes too long, it
    // is marked, and Play tries again. That version is shorter than the place
    // it had come to: it plays from its start, with its own length in the
    // bar. (It was opened past its end, and stood there at the length of the
    // old one, 0:30 / 0:30.)
    void aFilmSavedOverAsItPlaysWaitsForItsNewVersion()
    {
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/export.mp4");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mp4"), film));
        STEP(openWindow());
        uitiming::setScaleForTests(0.01);   // waited for for 0.2 s
        MpvPlayer *player = m_window->player();
        // A little read at a time, as in driveGoesWhileAFilePlays().
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        const auto *time = m_window->controls()->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        Watch watch(m_window.get());
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 29 && player->position() > 0, 10000);
        QVERIFY(looksAnswered());
        player->seek(9);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > 9, 5000);
        if (!writeOver(film, QByteArray())) {
#ifdef Q_OS_WIN
            QSKIP("Windows keeps a file that is open from being changed");
#endif
            QFAIL("the file couldn't be changed");
        }
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->playlist()->failureOf(film).isEmpty(), 10000);
        const QString why = m_window->playlist()->failureOf(film);
        QVERIFY2(why.startsWith(QStringLiteral("it stopped at 0:"))
                     && why.endsWith(QStringLiteral("its file has changed and can't be played as it is now")),
                 qPrintable(why));
        QVERIFY2(watch.sawNote(QStringLiteral("its file has changed and can't be played yet")), qPrintable(watch.allNotes()));
        QVERIFY2(!watch.sawNote(QStringLiteral("disk")), qPrintable(watch.allNotes()));

        QVERIFY(writeOver(film, bytesOf(QStringLiteral("tv_mpeg2_8s.ts"))));   // too much to be read at once
        player->setMpvProperty(QStringLiteral("speed"), 1.0);
        m_window->togglePlayPause();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QTRY_VERIFY2_WITH_TIMEOUT(time->text().startsWith(QStringLiteral("0:00 / 0:08")), qPrintable(time->text()), 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && !player->isPaused() && player->position() > 0
                                     && player->position() < 3,
                                 2000);
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
        QCOMPARE(loaded.count(), 2);
        STEP(checkCalm(watch));

        // If its disk stops now, it does at its own place and length, not at
        // those of the version before.
        if (!slowdrive::available())
            return;
        slowdrive::Scope back;
        slowdrive::failReads(m_dir->path(), 0);
        player->seek(5);
        QTRY_VERIFY2_WITH_TIMEOUT(watch.sawNote(QStringLiteral("export.mp4 stopped at 0:05: its disk")),
                                  qPrintable(watch.allNotes()), 5000);
        QCOMPARE(time->text(), QStringLiteral("0:05 / 0:08"));
    }

    // Left at the end of a film that was saved over, and its disk stops just
    // then: the new version plays once it answers, opened once. It stood
    // paused, as mpv pauses by itself a film whose disk stopped.
    void leftAtTheEndOfAChangedFilmAsItsDiskStopsPlaysIt()
    {
        if (!slowdrive::available())
            QSKIP("reads that fail can't be had here (SlowDrive.h)");
        STEP(newDir());
        const QString film = m_dir->path() + QStringLiteral("/export.mkv");
        QVERIFY(copy(QStringLiteral("clip_30s_sound.mkv"), film));
        STEP(openWindow());
        STEP(takeTheKeys());
        uitiming::setScaleForTests(0.1);
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);
        player->setMpvProperty(QStringLiteral("stream-buffer-size"), QStringLiteral("4KiB"));
        player->setMpvProperty(QStringLiteral("demuxer-readahead-secs"), 0.5);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy stopped(ReadStops::of(player), &ReadStops::stopped);
        m_window->openFiles({film});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 29 && player->position() > 0, 10000);
        player->seek(29.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->playedToEnd(), 5000);
        QVERIFY(looksAnswered());
        QVERIFY(writeOver(film, bytesOf(QStringLiteral("clip_211f_30fps.mp4"))));
        slowdrive::Scope back;
        slowdrive::failReads(m_dir->path(), 0);   // first: it looks at the folder
        slowdrive::hold(m_dir->path(), 20000);
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(stopped.count() > 0 && slowdrive::looks() > 1, 5000);
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.3 && !player->isPaused(), 5000);
        QVERIFY2(player->position() < 3, qPrintable(QString::number(player->position())));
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
        keysactive::prepare(m_window.get());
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
        QVERIFY2(keysactive::activate(m_window.get()) != keysactive::How::None,
                 "the system does not let the window have the keyboard");
    }

    /// Right before a key that is pressed much later: another program's window
    /// can have taken the keyboard meanwhile. Asks only then: where macOS
    /// leaves Terminal in front, each ask takes 5 s (KeysActive.h), and a film
    /// that is playing plays on.
    void keepTheKeys()
    {
        if (QApplication::activeWindow() != m_window.get())
            takeTheKeys();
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
