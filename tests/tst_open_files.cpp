// Files opened from outside the window (src/ui/ExternalOpen): Finder's open
// events on macOS (QFileOpenEvent, sent here as macOS sends them), files a
// later start of the app hands over, and the files of the start itself.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null).

#include "HoldMpv.h"
#include "OwnSettings.h"
#include "ShortWindow.h"
#include "player/MpvPlayer.h"
#include "player/MpvPlayerTestHooks.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/EmptyState.h"
#include "ui/ExternalOpen.h"
#include "ui/MainWindow.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileOpenEvent>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstdlib>
#include <functional>
#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

// Counts every time a widget is shown, however briefly: from Qt's own Show
// events, so nothing has to be drawn (or repainted) for it to count.
class ShowCounter : public QObject
{
public:
    explicit ShowCounter(QWidget *widget)
        : m_widget(widget)
    {
        widget->installEventFilter(this);
    }
    ~ShowCounter() override
    {
        if (m_widget)
            m_widget->removeEventFilter(this);
    }
    int shown = 0;

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Show)
            ++shown;
        return false;
    }

private:
    QPointer<QWidget> m_widget;
};

// Runs `step` once the window has started reading a folder (a FolderScan,
// created as the window's child), before the reading has handed over any
// file: the step is posted as the reader is created, before its thread
// starts, so it comes before the reader's first files. That makes "while a
// folder is still being read" exact, however fast the disk.
class OnReadingStarted : public QObject
{
public:
    OnReadingStarted(QObject *window, std::function<void()> step)
        : m_window(window)
        , m_step(std::move(step))
    {
        window->installEventFilter(this);
    }
    ~OnReadingStarted() override
    {
        if (m_window)
            m_window->removeEventFilter(this);
    }
    bool done = false;

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() != QEvent::ChildAdded || done)
            return false;
        // Not fully built yet: told apart once the posted call runs.
        const QPointer<QObject> child = static_cast<QChildEvent *>(event)->child();
        QMetaObject::invokeMethod(
            this,
            [this, child] {
                if (done || !qobject_cast<FolderScan *>(child.data()))
                    return;
                done = true;
                m_step();
            },
            Qt::QueuedConnection);
        return false;
    }

private:
    QPointer<QObject> m_window;
    std::function<void()> m_step;
};

} // namespace

class TestOpenFiles : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<MainWindow> m_window;
    ExternalOpen *m_external = nullptr;

    QString file(const char *name) const { return m_dir.filePath(QLatin1String(name)); }

    // As macOS delivers a file opened in Finder: an event to the application.
    static void finderOpens(const QString &path)
    {
        QFileOpenEvent event(path);
        QApplication::sendEvent(qApp, &event);
    }

    // The ways one double-clicked file comes to the window, the first of
    // its batch: as the start's own (its command line, or Finder's at
    // launch); handed over by a later start while the app is open
    // (Explorer); or, the app open, as Finder's open event. `external` takes
    // Finder's events before the test's own ExternalOpen (installed last,
    // its filter is asked first); deleting it uninstalls it.
    enum Came { AtStart, LaterStart, FinderLater };

    static void comes(ExternalOpen *external, int came, const QString &path)
    {
        if (came == AtStart) {
            external->addAtStart({path}, 0);
        } else if (came == LaterStart) {
            external->addFromOtherStart({path});
        } else {
            qApp->installEventFilter(external);
            finderOpens(path);
        }
    }

    static void addCameRows()
    {
        QTest::addColumn<int>("came");
        QTest::newRow("the start's own file") << int(AtStart);
        QTest::newRow("a later start's, the window empty") << int(LaterStart);
        QTest::newRow("Finder's, the window open and empty") << int(FinderLater);
    }

    void waitPlaying(const QString &path)
    {
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), path, 15000);
    }

    // The window's Mute (key M), as the person presses it.
    QAction *muteAction() const
    {
        for (QAction *action : m_window->actions())
            if (action->shortcuts().contains(QKeySequence(Qt::Key_M)))
                return action;
        return nullptr;
    }

private slots:
    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void initTestCase()
    {
#ifdef Q_OS_MACOS
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        // Settings of this process alone, in a test folder (OwnSettings.h).
        ownsettings::use(QStringLiteral("tst_open_files"));
        // Long enough clips that the first is still playing when the next
        // ones arrive, under names that sort differently from how they come.
        QVERIFY(m_dir.isValid());
        for (const char *name : {"b-second.mp4", "a-first.mp4", "c-third.mp4", "d-fourth.mp4"})
            QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), file(name)));
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // As main.cpp sets it up.
        m_external = new ExternalOpen(m_window.get());
        qApp->installEventFilter(m_external);
        // Shorter on Linux CI, at the same width: half the pixels to draw
        // in software (ShortWindow.h).
        shortwindow::apply(m_window.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
    }

    void cleanup()
    {
        qApp->removeEventFilter(m_external);
        m_window.reset();
        m_external = nullptr;   // was the window's child
    }

    // Several files given at launch, on one command line (files dropped on
    // the app's shortcut: Explorer starts it once with all of them, the
    // grabbed one first) become the playlist in a drop's order, by name,
    // and the first of that order plays.
    void launchFilesPlayInDropOrder()
    {
        m_external->add({file("c-third.mp4"), file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("b-second.mp4"), file("c-third.mp4")}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
    }

    // Explorer starts the app once per selected file: the launch's own file
    // and the ones the other starts hand over a moment later are one
    // playlist, in name order (they arrive in no particular order).
    void filesFromSeveralStartsAreOnePlaylist()
    {
        m_external->add({file("c-third.mp4")});
        m_external->addFromOtherStart({file("a-first.mp4")});
        m_external->addFromOtherStart({file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("b-second.mp4"), file("c-third.mp4")}));
    }

    // The app's own files, given at its start (a double-click, "Open
    // with"): they wait for the rest of their batch (other selected files,
    // whose starts Explorer made with this one) only until 0.3 s after the
    // start, and at least ExternalOpen::kSettleMs once the window takes
    // others' files; not the whole 0.3 s more after the window is up,
    // which was half the time to a double-clicked file's first picture
    // (docs/startup-time.md). Files another start hands over still wait
    // the whole moment, as more may follow, and the batch is one list in
    // name order. The waits checked are the ones planned, not timed, so a
    // busy machine can't trip them.
    void filesOfTheStartWaitFromTheStart_data()
    {
        QTest::addColumn<qint64>("sinceStart");
        QTest::addColumn<int>("most");   // the longest the batch may still wait
        QTest::newRow("window up 0.25 s after the start") << qint64(250) << ExternalOpen::kSettleMs;
        QTest::newRow("window up 0.1 s after the start") << qint64(100) << 200;
        QTest::newRow("a slow start, 3 s") << qint64(3000) << ExternalOpen::kSettleMs;
    }

    void filesOfTheStartWaitFromTheStart()
    {
        QFETCH(qint64, sinceStart);
        QFETCH(int, most);
        m_external->addAtStart({file("c-third.mp4")}, sinceStart);
        QVERIFY(m_external->hasPending());
        const int planned = m_external->remainingMs();
        // (A coarse timer may say a few ms more than it was given.)
        QVERIFY2(planned <= most + 10 && planned > most - 50,
                 qPrintable(QStringLiteral("waits %1 ms (most: %2)").arg(planned).arg(most)));
        // Another start's files: the whole moment again.
        m_external->addFromOtherStart({file("a-first.mp4")});
        QVERIFY2(m_external->remainingMs() > 250, qPrintable(QString::number(m_external->remainingMs())));
        // Files that count from the start (Finder's at launch) don't cut
        // that wait short.
        m_external->addAtStart({file("b-second.mp4")}, sinceStart);
        QVERIFY2(m_external->remainingMs() > 200, qPrintable(QString::number(m_external->remainingMs())));
        waitPlaying(file("a-first.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("b-second.mp4"), file("c-third.mp4")}));
    }

    // macOS: Finder's files at launch come as QFileOpenEvents once the
    // window is up; they count from the start too. Once a batch was opened,
    // Finder's next files wait the whole moment, as before.
    void finderFilesAtLaunchWaitFromTheStart()
    {
        QElapsedTimer started;
        started.start();
        m_external->setStartClock(started);
        QTest::qSleep(250);   // the window took this long to come up (at least)
        finderOpens(file("b-second.mp4"));
        QVERIFY(m_external->hasPending());
        QVERIFY2(m_external->remainingMs() <= ExternalOpen::kSettleMs + 10,
                 qPrintable(QString::number(m_external->remainingMs())));
        waitPlaying(file("b-second.mp4"));
        finderOpens(file("d-fourth.mp4"));
        QVERIFY2(m_external->remainingMs() > 250, qPrintable(QString::number(m_external->remainingMs())));
        waitPlaying(file("d-fourth.mp4"));
    }

    // A double-click on a file, with the window empty: the file waits a
    // moment for the rest of its batch (other selected files), then plays.
    // Meanwhile the window shows black, never its "Drop videos here"
    // invitation (it did for that whole moment), and the file's first
    // picture is on screen soon after. The time allowed is far above what
    // it takes (about 0.45 s on Linux CI, under 1 s on a loaded computer),
    // so a busy test machine never trips it; a new wait of a second or
    // more on this path does.
    void launchFileShowsBlackThenPictureSoon()
    {
        constexpr qint64 kFirstPictureMs = 2000;
        auto *empty = m_window->findChild<EmptyState *>();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(empty && video);
        QTRY_VERIFY(empty->isVisible());   // the invitation, before any open
        // Every time it shows again, however briefly.
        int shown = 0;
        struct ShowCounter : QObject {
            int *count;
            explicit ShowCounter(int *c) : count(c) {}
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Show)
                    ++*count;
                return false;
            }
        } counter(&shown);
        empty->installEventFilter(&counter);

        const QString path = file("b-second.mp4");
        const quint64 answeredBefore = video->framesAnswered();
        qint64 pictureAt = -1;
        QElapsedTimer clock;
        // The first frame the widget draws for mpv once the new video's size
        // is known: that file's picture (nothing played before it). The
        // connection lives as long as `watch`, a local: a check that fails
        // and returns early leaves no slot behind that reads this frame's
        // variables.
        QObject watch;
        connect(video, &QOpenGLWidget::frameSwapped, &watch, [&] {
            if (pictureAt < 0 && video->framesAnswered() > answeredBefore
                && m_window->player()->videoSize().isValid())
                pictureAt = clock.elapsed();
        });
        clock.start();
        m_external->add({path});
        QVERIFY2(!empty->isVisible(), "the invitation to open files stays while the opened file waits");
        QTRY_VERIFY_WITH_TIMEOUT(pictureAt >= 0, 15000);
        empty->removeEventFilter(&counter);   // (also undone if `counter` goes first)
        qInfo("first picture %lld ms after the file was handed over", pictureAt);
        QCOMPARE(m_window->player()->currentFile(), path);
        QCOMPARE(shown, 0);
        QVERIFY(!empty->isVisible());
        QVERIFY2(pictureAt <= kFirstPictureMs,
                 qPrintable(QStringLiteral("first picture after %1 ms (allowed: %2)").arg(pictureAt).arg(kFirstPictureMs)));
    }

    // A file that can't be played, opened the same way: once its batch is
    // in, the invitation to open files comes back (nothing plays).
    void launchOfNothingPlayableShowsInvitationAgain()
    {
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        const QString text = m_dir.filePath(QStringLiteral("notes.txt"));
        QFile f(text);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("not a video");
        f.close();
        m_external->add({text});
        QVERIFY(!empty->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!m_external->hasPending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 5000);
        QVERIFY(m_window->player()->isIdle());
    }

    // A folder opened from outside (dropped on the Dock icon, given on the
    // command line), or more than 64 files (read the same way, on a thread
    // of their own): black from the hand-over to the first picture, and
    // never "Drop videos here" in between, not even for the moment between
    // the batch being opened and the folder's first files (it showed there
    // for about 10 ms, longer on a slow disk).
    void launchFolderShowsBlackThenPicture_data()
    {
        QTest::addColumn<bool>("manyFiles");
        QTest::newRow("folder") << false;
        QTest::newRow("70 files") << true;
    }

    void launchFolderShowsBlackThenPicture()
    {
        QFETCH(bool, manyFiles);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("Show"));
        QVERIFY(QDir().mkpath(folder));
        QStringList files;
        for (int i = 1; i <= (manyFiles ? 70 : 3); ++i) {
            const QString path = folder + QStringLiteral("/Ep %1.mp4").arg(i, 2, 10, QLatin1Char('0'));
            QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), path));
            files << path;
        }
        auto *empty = m_window->findChild<EmptyState *>();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(empty && video);
        QTRY_VERIFY(empty->isVisible());   // the invitation, before any open
        ShowCounter welcome(empty);
        const quint64 answeredBefore = video->framesAnswered();
        bool picture = false;
        QObject watch;
        connect(video, &QOpenGLWidget::frameSwapped, &watch, [&] {
            if (video->framesAnswered() > answeredBefore && m_window->player()->videoSize().isValid())
                picture = true;
        });

        m_external->add(manyFiles ? files : QStringList{folder});
        QVERIFY(!empty->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!m_external->hasPending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(picture, 15000);
        QCOMPARE(welcome.shown, 0);
        QVERIFY(!empty->isVisible());
        QTRY_COMPARE(m_window->playlist()->files(), files);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
    }

    // The black after an open from outside never outlasts it: a folder with
    // nothing that plays, broken videos, or many files of which none plays,
    // end on the invitation to open files, as any such open does.
    void launchFolderOfNothingPlayableShowsInvitationAgain_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("no media in the folder") << QStringLiteral("none");
        QTest::newRow("only broken videos") << QStringLiteral("broken");
        QTest::newRow("70 text files") << QStringLiteral("many");
    }

    void launchFolderOfNothingPlayableShowsInvitationAgain()
    {
        QFETCH(QString, kind);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("Nothing"));
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/Empty")));
        QStringList given{folder};
        const auto write = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write("not a video") > 0;
        };
        if (kind == QLatin1String("none")) {
            QVERIFY(write(folder + QStringLiteral("/notes.txt")));
        } else if (kind == QLatin1String("broken")) {
            QVERIFY(write(folder + QStringLiteral("/a.mp4")));
            QVERIFY(write(folder + QStringLiteral("/b.mkv")));
        } else {
            given.clear();
            for (int i = 1; i <= 70; ++i) {
                given << folder + QStringLiteral("/note %1.txt").arg(i);
                QVERIFY(write(given.last()));
            }
        }
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        m_external->add(given);
        QVERIFY(!empty->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!m_external->hasPending(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 10000);
        QVERIFY(m_window->player()->isIdle());
    }

    // A folder opened from outside, still being read (nothing of it plays
    // yet, the window is black) when something else ends that reading: each
    // ends on the right screen, never on a black window that waits for
    // files no longer coming.
    void readingStoppedEndsTheBlack_data()
    {
        QTest::addColumn<QString>("action");
        QTest::newRow("playlist cleared") << QStringLiteral("clear");
        QTest::newRow("drop of nothing playable") << QStringLiteral("dropText");
        QTest::newRow("drop of an empty folder") << QStringLiteral("dropEmpty");
        QTest::newRow("drop of a video") << QStringLiteral("dropVideo");
    }

    void readingStoppedEndsTheBlack()
    {
        QFETCH(QString, action);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("Show"));
        const QString emptyFolder = dir.filePath(QStringLiteral("Empty"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(QDir().mkpath(emptyFolder));
        for (const char *name : {"Ep 1.mp4", "Ep 2.mp4"})
            QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), folder + QLatin1Char('/') + QLatin1String(name)));
        const QString text = dir.filePath(QStringLiteral("notes.txt"));
        QVERIFY(QFile::copy(kData + QStringLiteral("/not_media.txt"), text));
        const QString dropped = file("d-fourth.mp4");

        auto *empty = m_window->findChild<EmptyState *>();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(empty && video);
        QTRY_VERIFY(empty->isVisible());
        ShowCounter welcome(empty);
        bool stillReading = false;
        bool blackThen = false;
        OnReadingStarted whileReading(m_window.get(), [&] {
            stillReading = m_window->isReadingFolders() && m_window->playlist()->isEmpty()
                && m_window->player()->isIdle();
            blackThen = !empty->isVisible();
            if (action == QLatin1String("clear"))
                m_window->clearPlaylist();
            else if (action == QLatin1String("dropText"))
                m_window->openDropped({text});
            else if (action == QLatin1String("dropEmpty"))
                m_window->openDropped({emptyFolder});
            else
                m_window->openDropped({dropped});
        });

        m_external->add({folder});
        QTRY_VERIFY_WITH_TIMEOUT(whileReading.done, 5000);
        QVERIFY2(stillReading, "the step ran after the folder's first files came");
        QVERIFY2(blackThen, "the window was not black while the folder opened from outside was read");
        if (action == QLatin1String("dropVideo")) {
            waitPlaying(dropped);
            QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 15000);
            QCOMPARE(m_window->playlist()->files(), QStringList{dropped});
            QCOMPARE(welcome.shown, 0);
            QVERIFY(!empty->isVisible());
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 5000);
        QVERIFY(m_window->player()->isIdle());
        QVERIFY(m_window->playlist()->isEmpty());
    }

    // Files opened from outside before the video surface is ready (a slow
    // computer at launch) are kept until it is. Meanwhile, too, the window
    // stays black: no "Drop videos here" as it appears, before the picture.
    // If nothing of it plays, the invitation comes back.
    void launchBeforeVideoReadyShowsNoInvitation_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("file") << QStringLiteral("file");
        QTest::newRow("folder") << QStringLiteral("folder");
        QTest::newRow("nothing playable") << QStringLiteral("text");
    }

    void launchBeforeVideoReadyShowsNoInvitation()
    {
        QFETCH(QString, kind);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("Show"));
        QVERIFY(QDir().mkpath(folder));
        const QString inFolder = folder + QStringLiteral("/Ep 1.mp4");
        QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), inFolder));
        const QString text = dir.filePath(QStringLiteral("notes.txt"));
        QVERIFY(QFile::copy(kData + QStringLiteral("/not_media.txt"), text));

        // A window not shown yet: its video surface isn't ready.
        qApp->removeEventFilter(m_external);
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_external = new ExternalOpen(m_window.get());
        qApp->installEventFilter(m_external);
        auto *empty = m_window->findChild<EmptyState *>();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(empty && video);
        QVERIFY(!video->isReady() && !video->hasFailed());
        ShowCounter welcome(empty);

        const QString given = kind == QLatin1String("file")     ? file("b-second.mp4")
                              : kind == QLatin1String("folder") ? folder
                                                                : text;
        m_external->add({given});
        QTRY_VERIFY_WITH_TIMEOUT(!m_external->hasPending(), 5000);
        QVERIFY(m_window->playlist()->isEmpty());   // kept until the surface is ready
        QVERIFY(!video->isReady());

        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        if (kind == QLatin1String("text")) {
            QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 10000);
            QVERIFY(m_window->player()->isIdle());
            return;
        }
        waitPlaying(kind == QLatin1String("file") ? given : inFolder);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 15000);
        QCOMPARE(welcome.shown, 0);
        QVERIFY(!empty->isVisible());
    }

    // macOS: files opened in Finder (or dropped on the Dock icon) while the
    // window is empty become the playlist and play.
    void finderOpenIntoEmptyWindow()
    {
        finderOpens(file("b-second.mp4"));
        finderOpens(file("a-first.mp4"));
        waitPlaying(file("a-first.mp4"));
        QCOMPARE(m_window->playlist()->files(), (QStringList{file("a-first.mp4"), file("b-second.mp4")}));
    }

    // macOS: a folder dropped on the Dock icon (Info.plist declares folders
    // for that) arrives as an open event for the folder itself. It becomes
    // the playlist, as Open Folder does: its media files in natural order
    // (a subfolder's after them), nothing else.
    void finderOpenOfAFolderPlaysIt()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString show = dir.filePath(QStringLiteral("Show"));
        QVERIFY(QDir().mkpath(show + QStringLiteral("/Extras")));
        for (const char *name : {"Ep 10.mp4", "Ep 2.mp4", "Ep 1.mp4"})
            QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), show + QLatin1Char('/') + QLatin1String(name)));
        QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), show + QStringLiteral("/Extras/Bonus.mp4")));
        QVERIFY(QFile::copy(kData + QStringLiteral("/not_media.txt"), show + QStringLiteral("/notes.txt")));

        finderOpens(show);
        // The list, and the first file chosen to play (not waiting for its
        // picture keeps this test quick).
        QTRY_COMPARE(m_window->playlist()->files(),
                     (QStringList{show + QStringLiteral("/Ep 1.mp4"), show + QStringLiteral("/Ep 2.mp4"),
                                  show + QStringLiteral("/Ep 10.mp4"), show + QStringLiteral("/Extras/Bonus.mp4")}));
        QTRY_COMPARE(m_window->playlist()->currentIndex(), 0);
    }

    // macOS, a start from Finder (a double-click, "Open With" on several
    // files, a drop on the Dock icon while the app isn't running): the open
    // events may come before the window shows. Qt hands them over once
    // NSApplication has finished launching, at app.exec() or at the first
    // events processed before it, and at once, to whatever filter is
    // installed then: main.cpp installs ExternalOpen before the window is
    // shown. Several files from one start all land in the playlist, in the
    // fixed order of a drop (by name), and the first plays.
    void finderOpensBeforeTheWindowShows()
    {
        cleanup();   // a window of this test's own, made as main.cpp makes it
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_external = new ExternalOpen(m_window.get());
        qApp->installEventFilter(m_external);
        QVERIFY(!m_window->isVisible());
        for (const char *name : {"c-third.mp4", "a-first.mp4", "b-second.mp4"})
            finderOpens(file(name));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        waitPlaying(file("a-first.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("b-second.mp4"), file("c-third.mp4")}));
    }

    // A file opened in Finder while the player runs keeps the window at the
    // size the person gave it, whatever the new video's shape (the player's
    // first rule): here a tall portrait video after a wide one. Also when
    // the window comes back out of the Dock for it.
    void finderOpenKeepsTheWindowSize()
    {
        const QString tall = m_dir.filePath(QStringLiteral("tall.mp4"));
        if (!QFile::exists(tall))
            QVERIFY(QFile::copy(kData + QStringLiteral("/color_720x1280.mp4"), tall));
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        m_window->resize(700, 420);
        QTRY_COMPARE(m_window->size(), QSize(700, 420));
        QTest::qWait(300);   // anything the resize sets off has settled
        const QSize given = m_window->size();

        finderOpens(tall);
        waitPlaying(tall);
        QTest::qWait(500);
        QCOMPARE(m_window->size(), given);

        m_window->showMinimized();
        QTRY_VERIFY(m_window->isMinimized());
        finderOpens(file("c-third.mp4"));
        QTRY_VERIFY(!m_window->isMinimized());
        waitPlaying(file("c-third.mp4"));
        QTest::qWait(500);
        QCOMPARE(m_window->size(), given);
    }

    // A file opened while something plays plays at once, as "Play now" does:
    // right after the current file, and the rest of the list stays.
    void finderOpenWhilePlayingPlaysNow()
    {
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        finderOpens(file("d-fourth.mp4"));
        waitPlaying(file("d-fourth.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("d-fourth.mp4"), file("b-second.mp4")}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    // The same for a later start of the app (files dropped on its shortcut
    // while the player is open), with several files: in a drop's order, by
    // name, whatever order it gives them in.
    void laterStartWhilePlayingPlaysNow()
    {
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        m_external->addFromOtherStart({file("d-fourth.mp4"), file("c-third.mp4")});
        waitPlaying(file("c-third.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("c-third.mp4"), file("d-fourth.mp4"), file("b-second.mp4")}));
    }

    // ... and the file that plays goes on playing while that batch waits:
    // a window with a list opens nothing ahead (that is for an empty
    // window, below), and plays the files handed over once their batch is
    // complete. Here it waits past its moment, as another start's files are
    // still on their way (read by SingleInstance, not yet in the window: a
    // busy window, under load, took that long). They join the same batch,
    // in name order, and its first plays: not one file and then, cutting
    // in, the late one.
    void laterStartWhilePlayingLetsItPlayOnMeanwhile()
    {
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.1, 10000);
        auto *external = new ExternalOpen(m_window.get(), 300);
        // Shared: the batch may still look after a failed check returns.
        const auto onTheirWay = std::make_shared<bool>(true);
        external->setHandOffsUnderWay([onTheirWay] { return *onTheirWay; });
        external->addFromOtherStart({file("d-fourth.mp4")});
        QVERIFY(external->hasPending());
        QVERIFY2(!player->hasPreload(), "a window with a list must open nothing ahead");
        const double from = player->position();
        QTest::qWait(600);   // twice the batch's moment
        QVERIFY2(external->hasPending(), "a batch must wait for files still on their way");
        QCOMPARE(player->currentFile(), file("a-first.mp4"));
        QCOMPARE(QFileInfo(player->getMpvProperty(QStringLiteral("path")).toString()).fileName(),
                 QStringLiteral("a-first.mp4"));
        QVERIFY(!player->isPaused());
        QVERIFY(player->position() > from);
        external->addFromOtherStart({file("c-third.mp4")});
        *onTheirWay = false;
        waitPlaying(file("c-third.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("c-third.mp4"), file("d-fourth.mp4"), file("b-second.mp4")}));
        delete external;
    }

    // A window whose list was cleared is empty again: a file a later start
    // hands over is opened ahead there too, and plays as it was opened.
    void laterStartAfterClearOpensAhead()
    {
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        MpvPlayer *player = m_window->player();
        m_window->clearPlaylist();
        QTRY_VERIFY(player->isIdle());
        QTRY_VERIFY(player->getMpvProperty(QStringLiteral("idle-active")).toBool());
        auto *external = new ExternalOpen(m_window.get(), 3000);
        const QString path = file("c-third.mp4");
        external->addFromOtherStart({path});
        QVERIFY2(player->hasPreload(), "mpv must be asked for the file while its batch waits");
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 2500);
        const qint64 entry = player->getMpvProperty(QStringLiteral("playlist/0/id")).toLongLong();
        QVERIFY(entry > 0);
        QVERIFY2(external->hasPending(), "the first picture took longer than the test's wait");
        // Nothing of it in the window yet.
        QVERIFY(player->isIdle());
        QVERIFY(player->currentFile() != path);
        QVERIFY(m_window->playlist()->isEmpty());
        waitPlaying(path);
        QCOMPARE(player->getMpvProperty(QStringLiteral("playlist/0/id")).toLongLong(), entry);
        QTRY_VERIFY(!player->getMpvProperty(QStringLiteral("pause")).toBool());
        QCOMPARE(m_window->playlist()->files(), QStringList{path});
        delete external;
    }

    // A double-clicked file (the start's own, alone): mpv is asked for it
    // at once, out of sight, while its batch still waits for other files
    // selected with it, and has its first picture ready by the time the
    // batch is opened. Until then the window shows nothing of it (black,
    // no name, no size, no sound: paused). When the batch turns out to be
    // that file alone, it plays as it was opened, not opened again
    // (docs/startup-time.md). The same for a file double-clicked while the
    // app is open with nothing in it (started with no file): handed over by
    // a later start, or sent by Finder.
    void launchFileOpensAheadWhileItsBatchWaits_data() { addCameRows(); }

    void launchFileOpensAheadWhileItsBatchWaits()
    {
        QFETCH(int, came);
        // A long wait, so the first picture is surely decoded before it ends.
        auto *external = new ExternalOpen(m_window.get(), 3000);
        MpvPlayer *player = m_window->player();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        const QString path = file("c-third.mp4");
        // The window is never told it was paused (it was, out of sight).
        int pausedTold = 0;
        QObject watch;
        connect(player, &MpvPlayer::pausedChanged, &watch, [&](bool paused) { pausedTold += paused; });
        comes(external, came, path);
        QVERIFY(external->hasPending());
        QVERIFY2(player->hasPreload(), "mpv must be asked for the file while its batch waits");
        // mpv's own word (read from it, not from the window's view): the
        // file is open and its first picture decoded and handed over, while
        // the batch still waits.
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 2500);
        QVERIFY(player->getMpvProperty(QStringLiteral("pause")).toBool());   // no sound yet
        const qint64 entry = player->getMpvProperty(QStringLiteral("playlist/0/id")).toLongLong();
        QVERIFY(entry > 0);
        QVERIFY2(external->hasPending(), "the first picture took longer than the test's wait");
        // Nothing of it in the window yet.
        QVERIFY(player->isIdle());
        QVERIFY(player->currentFile().isEmpty());
        QVERIFY(!player->videoSize().isValid());
        QVERIFY(m_window->playlist()->isEmpty());
        const QImage held = video->grabFramebuffer();
        QVERIFY(!held.isNull());
        int lit = 0;
        for (int y = 0; y < held.height(); y += 4)
            for (int x = 0; x < held.width(); x += 4)
                lit += qGray(held.pixel(x, y)) > 16;
        QVERIFY2(lit == 0, qPrintable(QStringLiteral("%1 lit pixels before the batch is opened").arg(lit)));

        waitPlaying(path);
        QVERIFY(!player->hasPreload());
        // Taken over as it was: the same entry of mpv's list, not opened again.
        QCOMPARE(player->getMpvProperty(QStringLiteral("playlist/0/id")).toLongLong(), entry);
        QTRY_VERIFY(!player->getMpvProperty(QStringLiteral("pause")).toBool());
        QVERIFY(!player->isPaused());
        QTRY_COMPARE(player->videoSize(), QSize(160, 90));
        QCOMPARE(m_window->playlist()->files(), QStringList{path});
        QTest::qWait(200);
        QCOMPARE(pausedTold, 0);
        delete external;
    }

    // Several files selected and opened together, the double-clicked one
    // not first by name: mpv had it open ahead (above), but the list's first
    // file plays, and nothing of the other ever shows. Checked on every
    // frame the window draws, and on everything the window is told: no
    // picture of it (all blue here), no name, no size (2.39:1 here), no
    // start, end or failure; and afterwards the window's view of mpv is
    // mpv's own (playing, the right size, length and place). The same for
    // the first file of a later start, or of Finder, to an empty window.
    void filesOpenedTogetherNeverShowTheFileOpenedAhead_data() { addCameRows(); }

    void filesOpenedTogetherNeverShowTheFileOpenedAhead()
    {
        QFETCH(int, came);
        if (!QFile::exists(file("z-blue.mp4")))
            QVERIFY(QFile::copy(kData + QStringLiteral("/color_1920x804.mp4"), file("z-blue.mp4")));
        auto *external = new ExternalOpen(m_window.get(), 1500);
        MpvPlayer *player = m_window->player();
        auto *video = m_window->findChild<MpvVideoWidget *>();
        const QString ahead = file("z-blue.mp4");
        const QString first = file("a-first.mp4");

        QStringList told;   // what the window was told, of any file
        QObject watch;
        const auto of = [&](const QString &what, const QString &p) {
            if (p != first)
                told << what + p;
        };
        connect(player, &MpvPlayer::fileLoaded, &watch, [&](const QString &p) { of(QStringLiteral("loaded "), p); });
        connect(player, &MpvPlayer::endOfFile, &watch,
                [&](MpvPlayer::EndReason, const QString &p) { of(QStringLiteral("ended "), p); });
        connect(player, &MpvPlayer::loadFailed, &watch,
                [&](const QString &p, const QString &) { of(QStringLiteral("failed "), p); });
        connect(player, &MpvPlayer::videoSizeChanged, &watch, [&](const QSize &size) {
            if (size.isValid() && size != QSize(160, 90))
                told << QStringLiteral("size %1x%2").arg(size.width()).arg(size.height());
        });
        connect(m_window.get(), &QWidget::windowTitleChanged, &watch, [&](const QString &title) {
            if (title.contains(QStringLiteral("z-blue")))
                told << QStringLiteral("title ") + title;
        });
        // Every frame drawn: none mostly the blue of the file opened ahead
        // (checked at the end to find that file's own picture).
        const auto isBlue = [](const QImage &image) {
            int blue = 0;
            int all = 0;
            for (int y = 0; y < image.height(); y += 4) {
                for (int x = 0; x < image.width(); x += 4) {
                    const QRgb c = image.pixel(x, y);
                    blue += std::abs(qRed(c) - 38) < 40 && std::abs(qGreen(c) - 137) < 40 && std::abs(qBlue(c) - 219) < 40;
                    ++all;
                }
            }
            return all > 0 && blue * 5 > all;
        };
        int frames = 0;
        int blueFrames = 0;
        connect(video, &QOpenGLWidget::frameSwapped, &watch, [&] {
            QMetaObject::invokeMethod(&watch, [&] {
                ++frames;
                blueFrames += isBlue(video->grabFramebuffer());
            }, Qt::QueuedConnection);
        });

        comes(external, came, ahead);
        QVERIFY(player->hasPreload());
        // Its picture decoded and handed over, out of sight...
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 1200);
        QVERIFY2(external->hasPending(), "the first picture took longer than the test's wait");
        // ... when the other selected file comes.
        external->addFromOtherStart({first});
        waitPlaying(first);
        QTRY_COMPARE(player->videoSize(), QSize(160, 90));
        QTest::qWait(300);   // a few frames of it
        QVERIFY2(told.isEmpty(), qPrintable(told.join(QStringLiteral("; "))));
        QVERIFY2(frames > 0, "no frame was drawn");
        QCOMPARE(blueFrames, 0);
        QCOMPARE(m_window->playlist()->files(), (QStringList{first, ahead}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY(!player->hasPreload());
        QVERIFY(!player->isIdle());
        QVERIFY(!player->isPaused());
        QVERIFY(!player->getMpvProperty(QStringLiteral("pause")).toBool());
        QTRY_COMPARE(player->duration(), 30.0);
        QTRY_VERIFY(player->position() > 0.0);   // it plays
        delete external;
        // The check above finds that file's picture when it does show.
        QObject::disconnect(video, nullptr, &watch, nullptr);
        m_window->openFiles({ahead});
        waitPlaying(ahead);
        QTRY_VERIFY_WITH_TIMEOUT(isBlue(video->grabFramebuffer()), 5000);
    }

    // The file opened ahead and taken over while mpv is busy (here with a
    // picture to save, as with a sound device slow to open): mpv still
    // says it is paused, out of sight, when the window starts reading it
    // again. The window is never told so.
    void fileOpenedAheadNeverLooksPaused()
    {
        QVERIFY(QFile::exists(file("z-blue.mp4")) || QFile::copy(kData + QStringLiteral("/color_1920x804.mp4"), file("z-blue.mp4")));
        MpvPlayer *player = m_window->player();
        int pausedTold = 0;
        QObject watch;
        connect(player, &MpvPlayer::pausedChanged, &watch, [&](bool paused) { pausedTold += paused; });
        const QString path = file("z-blue.mp4");
        QVERIFY(player->preload(path));
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 5000);
        QTemporaryDir shots;
        for (int i = 0; i < 3; ++i)
            player->mpvCommand({QStringLiteral("screenshot-to-file"), shots.filePath(QStringLiteral("%1.png").arg(i)),
                                QStringLiteral("video")});
        player->load(path);
        player->play();
        waitPlaying(path);
        QTRY_VERIFY(player->position() > 0.0);
        QCOMPARE(pausedTold, 0);
        QVERIFY(!player->isPaused());
    }

    // The same, made to happen every time: mpv has not yet put pause back
    // (still busy, as while it opens the sound device) when the window
    // reads it again, so it still says paused, out of sight. mpv keeps,
    // for the window, the last pause it read, and reads it again only once
    // its core gets to it: with the newest mpv the window read "paused"
    // about one run in two, never seen with Ubuntu's, as it hangs on how
    // busy mpv is. Held here (mpvtesthooks::holdPauseBack()), it happens with
    // any mpv. The window is never told the file is paused: not while mpv
    // still says so, nor once it plays.
    void fileOpenedAheadNeverLooksPausedWhileMpvCatchesUp()
    {
        QVERIFY(QFile::exists(file("z-blue.mp4")) || QFile::copy(kData + QStringLiteral("/color_1920x804.mp4"), file("z-blue.mp4")));
        MpvPlayer *player = m_window->player();
        int pausedTold = 0;
        QObject watch;
        connect(player, &MpvPlayer::pausedChanged, &watch, [&](bool paused) { pausedTold += paused; });
        const QString path = file("z-blue.mp4");
        QVERIFY(player->preload(path));
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 5000);
        mpvtesthooks::holdPauseBack(*player, true);
        player->load(path);
        QVERIFY(mpvtesthooks::pauseBackHeld(*player));
        waitPlaying(path);    // the window reads mpv again...
        QTest::qWait(200);    // ... all it has to say by now
        QVERIFY2(player->getMpvProperty(QStringLiteral("pause")).toBool(),
                 "mpv no longer says paused: the test shows nothing");
        QCOMPARE(pausedTold, 0);
        QVERIFY(!player->isPaused());
        mpvtesthooks::holdPauseBack(*player, false);
        QTRY_VERIFY(!player->getMpvProperty(QStringLiteral("pause")).toBool());
        QTRY_VERIFY(player->position() > 0.0);   // it plays
        QCOMPARE(pausedTold, 0);
        QVERIFY(!player->isPaused());
    }

    // A link of a kind the player doesn't open is not given to mpv ahead
    // either; asked for, it fails with the reason, as any other.
    void linkOfAnotherKindIsNotOpenedAhead()
    {
        MpvPlayer *player = m_window->player();
        const QString link = QStringLiteral("av://lavfi:testsrc");
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QVERIFY(player->preload(link));
        QString given;   // what mpv was asked to open, once it has been
        QTRY_VERIFY_WITH_TIMEOUT(
            !(given = player->getMpvProperty(QStringLiteral("playlist/0/filename")).toString()).isEmpty(), 5000);
        QVERIFY2(given != link, qPrintable(given));
        player->load(link);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5000);
        QCOMPARE(failed.first().at(0).toString(), link);
        QVERIFY2(failed.first().at(1).toString().contains(QLatin1String("links of this kind")),
                 qPrintable(failed.first().at(1).toString()));
        QVERIFY(player->isIdle());
    }

    // A double-clicked file that can't be played, opened ahead: its
    // failure is reported as any file's is (why, in the window; the list
    // goes on), not taken for one of a list replaced since.
    void fileOpenedAheadThatFailsIsReported()
    {
        QVERIFY(QFile::exists(file("broken.mp4")) || QFile::copy(kData + QStringLiteral("/not_media.txt"), file("broken.mp4")));
        auto *external = new ExternalOpen(m_window.get(), 300);
        MpvPlayer *player = m_window->player();
        QStringList failed;
        int ended = 0;
        QObject watch;
        connect(player, &MpvPlayer::loadFailed, &watch, [&](const QString &p, const QString &) { failed << p; });
        connect(player, &MpvPlayer::endOfFile, &watch, [&](MpvPlayer::EndReason reason, const QString &) {
            ended += reason == MpvPlayer::EndReason::Error;
        });
        external->addAtStart({file("broken.mp4")}, 0);
        QVERIFY(player->hasPreload());
        QTRY_COMPARE_WITH_TIMEOUT(failed, QStringList{file("broken.mp4")}, 10000);
        QTRY_COMPARE(ended, 1);
        delete external;
    }

    // A file opened ahead and then not played at all (its batch's files
    // were still being read, say) leaves no trace: the window is told
    // nothing of it, mpv is idle and not paused, and the next file opened
    // plays as usual.
    void fileOpenedAheadAndDroppedLeavesNoTrace()
    {
        MpvPlayer *player = m_window->player();
        QStringList told;
        QObject watch;
        connect(player, &MpvPlayer::fileLoaded, &watch, [&](const QString &p) { told << QStringLiteral("loaded ") + p; });
        connect(player, &MpvPlayer::endOfFile, &watch,
                [&](MpvPlayer::EndReason, const QString &p) { told << QStringLiteral("ended ") + p; });
        connect(player, &MpvPlayer::loadFailed, &watch,
                [&](const QString &p, const QString &) { told << QStringLiteral("failed ") + p; });
        connect(player, &MpvPlayer::idleChanged, &watch, [&](bool idle) { told << QStringLiteral("idle %1").arg(idle); });
        connect(player, &MpvPlayer::videoSizeChanged, &watch, [&](const QSize &size) {
            told << QStringLiteral("size %1x%2").arg(size.width()).arg(size.height());
        });
        connect(player, &MpvPlayer::pausedChanged, &watch, [&](bool p) { told << QStringLiteral("paused %1").arg(p); });

        QVERIFY(player->preload(file("c-third.mp4")));
        QVERIFY(!player->preload(file("b-second.mp4")));   // one at a time
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 5000);
        player->dropPreload();
        QVERIFY(!player->hasPreload());
        QTRY_VERIFY(player->getMpvProperty(QStringLiteral("idle-active")).toBool());
        QTest::qWait(300);   // every event of mpv's read by now
        QVERIFY2(told.isEmpty(), qPrintable(told.join(QStringLiteral("; "))));
        QVERIFY(player->isIdle());
        QVERIFY(player->currentFile().isEmpty());
        QVERIFY(!player->getMpvProperty(QStringLiteral("pause")).toBool());

        m_window->openFiles({file("a-first.mp4")});
        waitPlaying(file("a-first.mp4"));
        QTRY_VERIFY(player->position() > 0.0);
        QVERIFY(!player->isPaused());
    }

    // M pressed while a double-clicked file waits for the rest of its
    // batch: mpv mutes, and says so while the window reads the file opened
    // ahead out of sight, so that report goes with the file's own when it
    // is dropped (another file of the batch is first). mpv says a change
    // only once: the window asks it afresh once that file is gone, and so
    // shows muted, and M again brings the sound back. Here mpv waits before
    // it starts the batch's first file, as a busy computer can, while the
    // window reads all mpv said before; so the report is dropped every
    // time.
    void muteWhileAFileWaitsForItsBatchIsKept()
    {
        QVERIFY(QFile::exists(file("z-blue.mp4")) || QFile::copy(kData + QStringLiteral("/color_1920x804.mp4"), file("z-blue.mp4")));
        auto *external = new ExternalOpen(m_window.get(), 1500);
        MpvPlayer *player = m_window->player();
        QAction *mute = muteAction();
        QVERIFY(mute);
        const QString ahead = file("z-blue.mp4");
        const QString first = file("a-first.mp4");
        external->addAtStart({ahead}, 0);
        QVERIFY(player->hasPreload());
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vo-configured")).toBool(), 1200);
        QVERIFY2(external->hasPending(), "the first picture took longer than the test's wait");
        mute->trigger();
        // mpv mutes (asked without waiting); its report of it waits unread.
        QTRY_VERIFY(player->getMpvProperty(QStringLiteral("mute")).toBool());
        QVERIFY(player->hasPreload());
        QVERIFY(!player->isMuted());
        {
            holdmpv::BeforeNextFile hold(*player);
            external->addFromOtherStart({first});
            QTRY_VERIFY_WITH_TIMEOUT(!external->hasPending(), 5000);
            QVERIFY(hold.reached());
            QTest::qWait(200);   // the window reads what mpv said before
        }
        waitPlaying(first);
        QTRY_COMPARE(player->videoSize(), QSize(160, 90));   // its first picture
        QTRY_VERIFY2(player->isMuted(), "the window doesn't know mpv is muted");
        QVERIFY(mute->isChecked());
        mute->trigger();
        QTRY_VERIFY(!player->getMpvProperty(QStringLiteral("mute")).toBool());
        QTRY_VERIFY(!player->isMuted());
        QVERIFY(!mute->isChecked());
        delete external;
    }

    // A double-clicked file opened ahead, and a folder among the files
    // selected with it: the folder is read in the background once the
    // batch is opened, which on a network drive can take seconds. The file
    // opened ahead is let go as the batch is opened, not kept until the
    // folder's files come, so mpv's reports are read again at once, not
    // held back for as long as the reading takes; and the list then plays
    // from its first file.
    void folderAmongFilesOpenedTogetherHoldsNothingBack()
    {
        QVERIFY(QFile::exists(file("z-blue.mp4")) || QFile::copy(kData + QStringLiteral("/color_1920x804.mp4"), file("z-blue.mp4")));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("Show"));
        QVERIFY(QDir().mkpath(folder));
        for (const char *name : {"Ep 1.mp4", "Ep 2.mp4"})
            QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), folder + QLatin1Char('/') + QLatin1String(name)));
        auto *external = new ExternalOpen(m_window.get(), 1000);
        MpvPlayer *player = m_window->player();
        const QString ahead = file("z-blue.mp4");
        bool stillReading = false;
        bool heldWhileReading = true;
        OnReadingStarted whileReading(m_window.get(), [&] {
            stillReading = m_window->isReadingFolders() && m_window->playlist()->isEmpty();
            heldWhileReading = player->hasPreload();
        });
        external->addAtStart({ahead}, 0);
        QVERIFY(player->hasPreload());
        external->addFromOtherStart({folder});
        QTRY_VERIFY_WITH_TIMEOUT(whileReading.done, 5000);
        QVERIFY2(stillReading, "the step ran after the folder's first files came");
        QVERIFY2(!heldWhileReading, "mpv's reports are held back while the folder is read");
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 5000);
        const QString firstOfList = m_window->playlist()->files().first();
        waitPlaying(firstOfList);
        QTRY_VERIFY(player->position() > 0.0);   // it plays
        QVERIFY(!player->hasPreload());
        QVERIFY(!player->isPaused());
        delete external;
    }

    // A later start brings the window back from the Dock or taskbar.
    void laterStartBringsWindowBack()
    {
        m_window->showMinimized();
        QTRY_VERIFY(m_window->isMinimized());
        m_external->addFromOtherStart({});
        QTRY_VERIFY(!m_window->isMinimized());
        QVERIFY(m_window->isVisible());
        QVERIFY(m_window->playlist()->isEmpty());   // nothing was opened
    }

    // So does a file opened in Finder while the window is in the Dock:
    // macOS brings the app forward, not the window, and the file would play
    // unseen.
    void finderOpenBringsWindowBack()
    {
        m_window->showMinimized();
        QTRY_VERIFY(m_window->isMinimized());
        finderOpens(file("a-first.mp4"));
        QTRY_VERIFY(!m_window->isMinimized());
        QVERIFY(m_window->isVisible());
        waitPlaying(file("a-first.mp4"));
    }
};

QTEST_MAIN(TestOpenFiles)
#include "tst_open_files.moc"
