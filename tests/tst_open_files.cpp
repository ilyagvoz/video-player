// Files opened from outside the window (src/ui/ExternalOpen): Finder's open
// events on macOS (QFileOpenEvent, sent here as macOS sends them), files a
// later start of the app hands over, and the files of the start itself.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null).

#include "OwnSettings.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/EmptyState.h"
#include "ui/ExternalOpen.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileOpenEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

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

    void waitPlaying(const QString &path)
    {
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), path, 15000);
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
    }

    // Files given at launch become the playlist in the order given, and the
    // first plays.
    void launchFilesPlayInOrderGiven()
    {
        const QStringList files{file("c-third.mp4"), file("a-first.mp4"), file("b-second.mp4")};
        m_external->add(files);
        waitPlaying(file("c-third.mp4"));
        QCOMPARE(m_window->playlist()->files(), files);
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

    // The same for a later start of the app (double-click in Explorer while
    // the player is open), with several files in the order it gives them.
    void laterStartWhilePlayingPlaysNow()
    {
        m_external->add({file("a-first.mp4"), file("b-second.mp4")});
        waitPlaying(file("a-first.mp4"));
        m_external->addFromOtherStart({file("d-fourth.mp4"), file("c-third.mp4")});
        waitPlaying(file("d-fourth.mp4"));
        QCOMPARE(m_window->playlist()->files(),
                 (QStringList{file("a-first.mp4"), file("d-fourth.mp4"), file("c-third.mp4"), file("b-second.mp4")}));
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
