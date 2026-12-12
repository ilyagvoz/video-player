// Files that are in iCloud but not on this Mac (CloudFiles.h), in the app's
// window: reading one waits for all of it to download, so one is never
// handed to mpv. The window says that it downloads, any other file picked
// meanwhile plays at once, and the file plays once it has come.
//
// Which files are "in the cloud" is made up here (cloudfiles::setForTest()),
// so this runs on every system and downloads nothing. No display needed: the
// window is told that it can't show video, so the files play their sound
// alone, into nowhere (ao=null). On Linux it runs on a virtual X display all
// the same, with the video's renderer kept off as offscreen
// (MpvVideoWidget::setNoRendererForTest()): Qt 6.4, Linux CI's, crashes
// drawing such a window offscreen (tests/CMakeLists.txt).

#include "OwnSettings.h"
#include "player/CloudFiles.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/EmptyState.h"
#include "ui/MainWindow.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QProgressBar>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {
QSet<QString> g_inCloud;
double g_fraction = -1;
} // namespace

class TestCloudFiles : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        ownsettings::use(QStringLiteral("tst_cloud_files"));
        MpvVideoWidget::setNoRendererForTest(true);   // as offscreen, also on a display
    }
    void cleanupTestCase() { ownsettings::remove(); }

    void init()
    {
        g_inCloud.clear();
        g_fraction = -1;
        cloudfiles::setForTest([](const QString &path) { return g_inCloud.contains(path); },
                               [] { return g_fraction; });
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_files.clear();
        for (const char *name : {"1 here.mp4", "2 cloud.mp4", "3 here.mp4"}) {
            const QString file = m_dir->filePath(QLatin1String(name));
            QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/chirp_30s.mp4"), file));
            m_files.append(file);
        }
    }

    void cleanup()
    {
        m_window.reset();
        cloudfiles::setForTest(nullptr);
        m_dir.reset();
    }

    // Next onto a file in the cloud: the one before stops, the screen says
    // what is going on and how far it is, and the file plays once it is here.
    void aCloudFileIsWaitedForThenPlays()
    {
        g_inCloud = {m_files.at(1)};
        open(m_files);
        if (QTest::currentTestFailed())
            return;
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QSignalSpy failed(m_window->player(), &MpvPlayer::loadFailed);
        pick(1);
        QTRY_VERIFY(m_window->player()->isIdle());
        QVERIFY2(title().contains(QStringLiteral("2 cloud.mp4")) && title().contains(QStringLiteral("Downloading")),
                 qPrintable(title()));
        QVERIFY(card()->isVisibleTo(m_window.get()));
        QVERIFY(m_window->windowTitle().contains(QStringLiteral("2 cloud.mp4")));
        auto *bar = card()->findChild<QProgressBar *>();
        QVERIFY(bar && bar->isVisibleTo(card()));
        QCOMPARE(bar->maximum(), 0);   // how far isn't known yet
        g_fraction = 0.42;
        QTRY_VERIFY2(text().contains(QStringLiteral("42 %")), qPrintable(text()));
        QCOMPARE(bar->value() * 100 / bar->maximum(), 42);
        // Longer than the idle screen takes to show: it doesn't.
        QTest::qWait(600);
        QVERIFY(title().contains(QStringLiteral("Downloading")));
        QCOMPARE(loaded.count(), 0);
        // Space meanwhile doesn't leave it paused when it comes. (Space is
        // the window's shortcut: it acts only once the window is active,
        // at once offscreen, a moment later on an X display.)
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QTest::keyClick(m_window.get(), Qt::Key_Space);

        g_inCloud.clear();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
        QCOMPARE(loaded.first().first().toString(), m_files.at(1));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->position() > 0.2, 5000);
        QVERIFY(!m_window->player()->isPaused());
        QTRY_VERIFY(!title().contains(QStringLiteral("Downloading")));
        QVERIFY(!bar->isVisibleTo(card()));
        QCOMPARE(failed.count(), 0);
    }

    // Another file picked while one downloads plays at once, and the one
    // that downloads doesn't break in on it when it comes.
    void anotherFilePlaysMeanwhile()
    {
        g_inCloud = {m_files.at(1)};
        open(m_files);
        if (QTest::currentTestFailed())
            return;
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        for (int round = 0; round < 3; ++round) {
            for (const int row : {2, 0}) {
                pick(1);
                QTRY_VERIFY(title().contains(QStringLiteral("Downloading")));
                loaded.clear();
                pick(row);
                QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 3000);
                QCOMPARE(loaded.first().first().toString(), m_files.at(row));
                QTRY_VERIFY(!title().contains(QStringLiteral("Downloading")));
            }
        }
        loaded.clear();
        g_inCloud.clear();
        QTest::qWait(4 * cloudfiles::Download::kLookMs);
        QCOMPARE(loaded.count(), 0);
        QCOMPARE(m_window->playlist()->current(), m_files.at(0));
    }

    // The first file opened is in the cloud.
    void theFirstFileIsInTheCloud()
    {
        g_inCloud = {m_files.at(0)};
        open(m_files, false);
        if (QTest::currentTestFailed())
            return;
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_VERIFY(title().contains(QStringLiteral("Downloading")));
        g_inCloud.clear();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
        QCOMPARE(loaded.first().first().toString(), m_files.at(0));
    }

    // The file that downloads is taken out of the list, or the list is
    // cleared: nothing of it is left on the screen, and it doesn't play.
    void theWaitEndsWithTheFile()
    {
        g_inCloud = {m_files.at(2)};
        open(m_files);
        if (QTest::currentTestFailed())
            return;
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        pick(2);
        QTRY_VERIFY(title().contains(QStringLiteral("Downloading")));
        m_window->playlist()->clear();
        QTRY_VERIFY_WITH_TIMEOUT(!title().contains(QStringLiteral("Downloading")), 3000);
        g_inCloud.clear();
        QTest::qWait(4 * cloudfiles::Download::kLookMs);
        QCOMPARE(loaded.count(), 0);
        QVERIFY(m_window->player()->isIdle());
    }

private:
    void open(const QStringList &files, bool waitForFirst = true)
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_window->show();
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        if (!video->isReady() && !video->hasFailed())
            emit video->failed(QStringLiteral("no display"));
        // Straight into the list: the window takes no files before its video
        // surface is up, and here it never is.
        m_window->playlist()->insert(0, files);
        pick(0);
        if (waitForFirst)
            QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 5000);
    }

    /// As a double-click in the list, or Up and Down, picks a file.
    void pick(int row)
    {
        m_window->playRow(row);
    }

    EmptyState *card() const { return m_window->findChild<EmptyState *>(); }
    QString title() const { return label("EmptyHintTitle"); }
    QString text() const { return label("EmptyHintText"); }
    QString label(const char *name) const
    {
        auto *label = card()->findChild<QLabel *>(QLatin1String(name));
        return label ? label->text() : QString();
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    QStringList m_files;
    std::unique_ptr<MainWindow> m_window;
};

QTEST_MAIN(TestCloudFiles)
#include "tst_cloud_files.moc"
