// A computer where Qt can't start OpenGL for the picture (no graphics
// driver, a broken one): the video widget says so (MpvVideoWidget::failed()),
// the window says plainly that video can't be shown, and the files opened
// play their sound, those opened before the window came up too. Before,
// QOpenGLWidget only printed "Failed to create context", nothing reported
// it, and files opened at the start waited for a picture for ever.
//
// Qt's offscreen platform has no OpenGL with no X display to borrow it from
// (Linux, as on CI; a Mac and Windows have none there at all): the real
// QOpenGLWidget fails to start its context, as on such a computer. The
// window is shown with WA_DontShowOnScreen: shown to every widget in it
// (resize, show and paint events), but never put on a screen, so Qt 6.4's
// offscreen platform (Linux CI's) doesn't crash flushing a window it has no
// OpenGL for. Sound goes nowhere (ao=null).

#include "OwnSettings.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QFileInfo>
#include <QLabel>
#include <QOpenGLContext>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>

#include <memory>

namespace {
// Full paths, as the player names its files: the PC check kit builds this
// test with a data folder relative to its working folder ("data").
const QString kClip = QFileInfo(QStringLiteral(VP_TEST_DATA_DIR "/chirp_30s.mp4")).absoluteFilePath();   // a picture and sound
const QString kTone = QFileInfo(QStringLiteral(VP_TEST_DATA_DIR "/tone.flac")).absoluteFilePath();       // sound alone
} // namespace

class TestNoOpenGL : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        ownsettings::use(QStringLiteral("tst_no_opengl"));
        // The test is only as good as this: no OpenGL context can be made.
        QOpenGLContext probe;
        if (probe.create())
            QSKIP("This platform can make an OpenGL context: nothing here can fail");
    }
    void cleanupTestCase() { ownsettings::remove(); }
    void cleanup()
    {
        m_window.reset();
        QSettings().clear();
    }

    // Opened before the window is up (a double-clicked file, files given
    // at launch): held until the video widget is ready or fails. It fails:
    // they play their sound, and the window says why there is no picture.
    void filesOpenedBeforeTheWindowPlay()
    {
        makeWindow();
        QSignalSpy failed(video(), &MpvVideoWidget::failed);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->openFiles({kClip});
        QVERIFY(m_window->playlist()->isEmpty());   // held: no surface yet

        m_window->show();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QVERIFY(video()->hasFailed());
        QVERIFY(!video()->isReady());
        QVERIFY2(m_window->controls()->message().startsWith(QStringLiteral("Video can't be shown")),
                 qPrintable(m_window->controls()->message()));

        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->playlist()->count(), 1);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        expectNoPictureCard();
        QCOMPARE(failed.count(), 1);   // said once, however often Qt tries again
    }

    // Opened once the window is up and has said there is no picture: they
    // play at once.
    void filesOpenedAfterTheFailurePlay()
    {
        makeWindow();
        QSignalSpy failed(video(), &MpvVideoWidget::failed);
        m_window->show();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);

        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->openFiles({kClip});
        QCOMPARE(m_window->playlist()->count(), 1);   // not held
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        expectNoPictureCard();
    }

    // Qt may start OpenGL on a later try after all, once the widget has
    // said there is no picture (or mpv takes a new context after refusing
    // one): the widget then says ready(). Video comes back on, for the
    // file playing then too, and the card no longer says it can't be
    // shown. Before, video stayed off (vid=no) until the app restarted.
    void aPictureAfterAllTurnsVideoBackOn()
    {
        makeWindow();
        QSignalSpy failed(video(), &MpvVideoWidget::failed);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->show();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        m_window->openFiles({kClip, kTone});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        expectNoPictureCard();
        QVERIFY(!m_window->player()->videoSize().isValid());   // video off

        // A stand-in for the picture Qt now has: there is still no OpenGL
        // here, so mpv draws nowhere (vo=null), but decodes the video as it
        // would for the screen. Then the word Qt's late success brings.
        m_window->player()->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        emit video()->ready();

        // The film playing now has its video again: a picture, no card.
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 5000);
        auto *text = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(text);
        QTRY_VERIFY2_WITH_TIMEOUT(!text->isVisibleTo(m_window.get()), qPrintable(text->text()), 5000);

        // A file of sound alone is that again, not "can't be shown".
        m_window->playRow(1);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QCOMPARE(m_window->player()->currentFile(), kTone);
        QTRY_VERIFY2_WITH_TIMEOUT(text->isVisibleTo(m_window.get()) && text->text() == QStringLiteral("Audio"),
                                  qPrintable(text->text()), 5000);
        QCOMPARE(failed.count(), 1);
    }

    // The same while a file of sound alone plays: nothing about it changes,
    // so the card must be put right by the word itself, at once.
    void aPictureAfterAllPutsTheCardRightAtOnce()
    {
        makeWindow();
        QSignalSpy failed(video(), &MpvVideoWidget::failed);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->show();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        m_window->openFiles({kTone});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        expectNoPictureCard();

        emit video()->ready();
        auto *text = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(text);
        QVERIFY(text->isVisibleTo(m_window.get()));
        QCOMPARE(text->text(), QStringLiteral("Audio"));   // not a moment later: now
    }

    // The widget alone: Qt tries to start OpenGL on a resize to a real
    // size, and again on each paint; either try failing is reported, once.
    // A resize to nothing is no try (Qt waits for a real size).
    void eachFailedTryIsReported_data()
    {
        QTest::addColumn<QString>("event");
        QTest::addColumn<bool>("reported");
        QTest::newRow("resize") << QStringLiteral("resize") << true;
        QTest::newRow("paint") << QStringLiteral("paint") << true;
        QTest::newRow("resize to nothing") << QStringLiteral("empty resize") << false;
    }
    void eachFailedTryIsReported()
    {
        QFETCH(QString, event);
        QFETCH(bool, reported);
        MpvPlayer player(MpvPlayer::Mode::Render);
        auto video = std::make_unique<MpvVideoWidget>(&player);
        QSignalSpy failed(video.get(), &MpvVideoWidget::failed);
        QSignalSpy ready(video.get(), &MpvVideoWidget::ready);
        const QSize size = event == QLatin1String("empty resize") ? QSize(0, 0) : QSize(320, 180);
        for (int i = 0; i < 3; ++i) {   // Qt tries again each time
            if (event == QLatin1String("paint")) {
                QPaintEvent paint(QRect(QPoint(), QSize(320, 180)));
                QCoreApplication::sendEvent(video.get(), &paint);
            } else {
                QResizeEvent resize(size, QSize(size.width() + 1, size.height() + 1));
                QCoreApplication::sendEvent(video.get(), &resize);
            }
        }
        QVERIFY(!video->hasFailed());   // reported from the event loop, not from inside the event
        if (reported) {
            QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
            QVERIFY(video->hasFailed());
            QCOMPARE(failed.first().first().toString(), QStringLiteral("OpenGL could not be started"));
        }
        QTest::qWait(200);
        QCOMPARE(failed.count(), reported ? 1 : 0);
        QCOMPARE(ready.count(), 0);
        QCOMPARE(video->hasFailed(), reported);
    }

private:
    void makeWindow()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_window->setAttribute(Qt::WA_DontShowOnScreen);
        QVERIFY(video());
        QVERIFY(!video()->isReady() && !video()->hasFailed());
    }

    MpvVideoWidget *video() const { return m_window->findChild<MpvVideoWidget *>(); }

    // Where the picture would be: the file's name, and why there is no
    // picture, in words, not "Audio".
    void expectNoPictureCard()
    {
        auto *text = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(text);
        QTRY_VERIFY2_WITH_TIMEOUT(text->isVisibleTo(m_window.get())
                                      && text->text().startsWith(QStringLiteral("Video can't be shown on this computer")),
                                  qPrintable(text->text()), 5000);
        QVERIFY2(text->text().contains(QStringLiteral("Sound still plays")), qPrintable(text->text()));
    }

    std::unique_ptr<MainWindow> m_window;
};

int main(int argc, char **argv)
{
    // Offscreen, and on Linux with no X display: Qt's offscreen platform
    // there makes OpenGL contexts through a display when one is set.
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestNoOpenGL test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}

#include "tst_no_opengl.moc"
