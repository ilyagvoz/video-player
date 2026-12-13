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
#include <QThread>
#include <QTimer>

#include <memory>

namespace {
// Full paths, as the player names its files: the PC check kit builds this
// test with a data folder relative to its working folder ("data").
const QString kClip = QFileInfo(QStringLiteral(VP_TEST_DATA_DIR "/chirp_30s.mp4")).absoluteFilePath();   // a picture and sound
const QString kTone = QFileInfo(QStringLiteral(VP_TEST_DATA_DIR "/tone.flac")).absoluteFilePath();       // sound alone
const QString kCover = QFileInfo(QStringLiteral(VP_TEST_DATA_DIR "/tone_cover.mp3")).absoluteFilePath(); // sound and cover art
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

    // The cases below are the same late success at other moments, each
    // one a way the fix could be broken later. Without the fix (the
    // ready() handler in MainWindow) all of them fail but the last, which
    // shows what the cover-art case should look like.

    // While a film is paused: it stays paused where it was, and gets its
    // picture back. (mpv 0.37, Linux's, moves a paused film about a tenth
    // of a second on as the picture comes back: no exact position here.)
    // It must stay paused, not just be paused at the moment the picture is
    // back: any change of pause from here on fails, even one that is put
    // right again, and the test watches a second more for a late un-pause.
    void aPictureAfterAllWhilePausedKeepsItPaused()
    {
        startFailed({kClip});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->currentFile() == kClip && m_window->player()->position() > 1.0,
                                 10000);
        m_window->player()->pause();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isPaused(), 5000);
        const double before = m_window->player()->position();
        const int opened = loaded.count();
        QSignalSpy pauses(m_window->player(), &MpvPlayer::pausedChanged);   // sent only when pause changes

        lateReady();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
        QTest::qWait(1000);   // a second with nothing happening: a late un-pause shows here
        QVERIFY2(pauses.isEmpty(), qPrintable(QStringLiteral("pause changed %1 time(s), first to %2")
                                                   .arg(pauses.count())
                                                   .arg(pauses.isEmpty() || pauses.first().first().toBool()
                                                            ? QStringLiteral("paused")
                                                            : QStringLiteral("playing"))));
        QVERIFY(m_window->player()->isPaused());
        QVERIFY(m_window->player()->getMpvProperty(QStringLiteral("pause")).toBool());
        QVERIFY2(qAbs(m_window->player()->position() - before) < 0.5,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(m_window->player()->position())));
        QCOMPARE(loaded.count(), opened);   // the same film, not opened again
    }

    // While the next file, a film, is still opening: it opens with its picture.
    void aPictureAfterAllWhileAFilmOpensShowsIt()
    {
        startFailed({kTone, kClip});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->player()->currentFile(), kTone);

        m_window->playRow(1);
        lateReady();   // before the film has loaded
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
    }

    // While the next file, sound alone, is still opening: it says "Audio".
    void aPictureAfterAllWhileASoundFileOpensSaysAudio()
    {
        startFailed({kClip, kTone});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);

        m_window->playRow(1);
        lateReady();   // before the sound file has loaded
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QCOMPARE(m_window->player()->currentFile(), kTone);
        expectAudioCard();
        QVERIFY(!m_window->player()->videoSize().isValid());
    }

    // During a sound file, then a film next: the film has its picture.
    void aPictureAfterAllThenAFilmNextShowsIt()
    {
        startFailed({kTone, kClip});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->player()->currentFile(), kTone);

        lateReady();
        expectAudioCard();
        m_window->playRow(1);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
    }

    // Ready said twice, then the picture lost again, then back again: each
    // time the window says the right thing, and the film plays on.
    void thePictureLostAgainAndBackAgain()
    {
        startFailed({kClip});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);

        lateReady();
        emit video()->ready();   // said twice
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);

        emit video()->failed(QStringLiteral("OpenGL could not be started"));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->videoSize().isValid(), 10000);
        expectNoPictureCard();

        emit video()->ready();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        QCOMPARE(m_window->playlist()->count(), 1);
        QCOMPARE(loaded.count(), 1);
    }

    // When the last film is held at its end: video comes back on, the film
    // stays there, and nothing plays again. Turning video on makes mpv seek
    // to where it is, which takes it a frame back and off its end for some
    // milliseconds, and on a busy computer for good (twice on Linux CI).
    // The film is at its end all the while, and isn't said to end again:
    // watched on each turn of the event loop. Nothing is sent when nothing
    // happens, so this one then waits a fixed while.
    void aPictureAfterAllAtAHeldEndReplaysNothing()
    {
        startFailed({kClip});
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy endOfFile(player, &MpvPlayer::endOfFile);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && player->duration() > 0, 10000);
        player->seek(player->duration() - 0.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        const double position = player->position();
        const int ends = endOfFile.count();

        QSignalSpy reached(player, &MpvPlayer::reachedEnd);
        int offTheEnd = 0;
        QTimer watch;
        watch.setInterval(0);
        connect(&watch, &QTimer::timeout, this, [&] { offTheEnd += !player->isAtEnd(); });
        watch.start();
        lateReady();
        QTRY_COMPARE_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("vid")).toString(), QStringLiteral("1"), 10000);
        // mpv is not waited for to be at its end again: on a busy computer
        // it stays a frame short of it, its own eof-reached off (2 of 96
        // runs here, 12 at once on 2 busy cores).
        QTest::qWait(2000);
        watch.stop();
        QCOMPARE(loaded.count(), 1);
        QCOMPARE(endOfFile.count(), ends);
        QVERIFY(player->isAtEnd());
        QCOMPARE(offTheEnd, 0);
        QCOMPARE(reached.count(), 0);   // said once, when it ended
        QVERIFY2(qAbs(player->position() - position) < 0.6,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(position).arg(player->position())));
    }

    // The same the other way: the picture lost at a held end. mpv 0.37
    // (Linux's) drops the video there without leaving its end, and newer
    // ones (the PC's and Mac's) may not: the film stays at its end either
    // way, and isn't said to end again.
    void thePictureLostAtAHeldEndKeepsIt()
    {
        startFailed({kClip});
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy endOfFile(player, &MpvPlayer::endOfFile);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && player->duration() > 0, 10000);
        lateReady();
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        player->seek(player->duration() - 0.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        const int ends = endOfFile.count();

        QSignalSpy reached(player, &MpvPlayer::reachedEnd);
        int offTheEnd = 0;
        QTimer watch;
        watch.setInterval(0);
        connect(&watch, &QTimer::timeout, this, [&] { offTheEnd += !player->isAtEnd(); });
        watch.start();
        emit video()->failed(QStringLiteral("OpenGL could not be started"));
        QTRY_VERIFY_WITH_TIMEOUT(!player->videoSize().isValid(), 10000);   // video off (vid=no)
        expectNoPictureCard();
        QTest::qWait(1000);
        watch.stop();
        QVERIFY(player->isAtEnd());
        QCOMPARE(offTheEnd, 0);
        QCOMPARE(reached.count(), 0);
        QCOMPARE(endOfFile.count(), ends);
        QCOMPARE(loaded.count(), 1);
    }

    // A seek back from a held end, and the picture comes back or goes in
    // that same moment, before mpv says it left the end: the film is where
    // it was sought to, not at its end, so Play plays on from there (not
    // the film again from its start), and a file added joins the list.
    void aSeekBackFromAHeldEndAsThePictureComesBack() { seekBackFromAHeldEnd(Moment::WithTheSeek, true); }
    void aSeekBackFromAHeldEndAsThePictureGoes() { seekBackFromAHeldEnd(Moment::WithTheSeek, false); }
    // The same once the seek has landed, before mpv's word that the end
    // is gone is read: on a busy computer its reports wait unread, and its
    // state changes come after all the others, after the landing.
    void aSeekBackFromAHeldEndThenThePictureAsItLands() { seekBackFromAHeldEnd(Moment::AsItLands, true); }

    // Play/Pause pressed as the seek back from a held end goes, before mpv
    // says it left the end: it plays or pauses where it was sought to, as
    // anywhere in the film, not the film again from its start.
    void aSeekBackFromAHeldEndThenPlayAtOnce()
    {
        startFailed({kClip});
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && player->duration() > 0, 10000);
        player->seek(player->duration() - 0.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(300);
        QVERIFY(player->isAtEnd());

        player->seek(5.0);
        m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking(), 10000);
        QTest::qWait(500);
        QVERIFY2(player->position() > 4.5 && player->position() < 8.0,
                 qPrintable(QStringLiteral("sought to 5 s; then at %1 s").arg(player->position())));
        QVERIFY(!player->isAtEnd());
    }

    // With nothing open: the window no longer says video can't be shown,
    // and a film opened next has its picture.
    void aPictureAfterAllWithNothingOpenThenAFilm()
    {
        startFailed({});
        lateReady();
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->text().startsWith(QStringLiteral("Video can't be shown")),
                                  qPrintable(card()->text()), 10000);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->openFiles({kClip});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QCOMPARE(m_window->player()->currentFile(), kClip);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
    }

    // A sound file with cover art: once the picture comes, its cover shows,
    // as it does where the picture worked from the start (the next case).
    void coverArtAfterAllShowsAsNormal()
    {
        startFailed({kCover});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        expectNoPictureCard();

        lateReady();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
        QCOMPARE(m_window->player()->currentFile(), kCover);
    }

    // The same file in a window whose picture never failed: the cover shows
    // (mpv draws nowhere, vo=null, as in the cases above).
    void coverArtShowsWhereThePictureNeverFailed()
    {
        makeWindow();
        m_window->player()->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->playlist()->insert(0, {kCover});
        m_window->playRow(0);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!card()->isVisibleTo(m_window.get()), qPrintable(card()->text()), 10000);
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
    enum class Moment { WithTheSeek, AsItLands };

    // Held at the end of the film (its picture already back, for the
    // picture to go), then a seek back to 5 s, and the picture comes back
    // (on) or goes at `moment`.
    void seekBackFromAHeldEnd(Moment moment, bool on)
    {
        startFailed({kClip});
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && player->duration() > 0, 10000);
        if (!on) {
            lateReady();
            QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        }
        player->seek(player->duration() - 0.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(300);   // mpv's word on the end read, nothing waiting
        QVERIFY(player->isAtEnd());

        const auto picture = [this, on] {
            if (on)
                lateReady();
            else
                emit video()->failed(QStringLiteral("OpenGL could not be started"));
        };
        int changed = 0;
        const QMetaObject::Connection landing = connect(player, &MpvPlayer::playbackRestarted, this, [&] {
            if (moment == Moment::AsItLands && changed++ == 0)
                picture();   // the landing's own report, read before what follows it
        });
        player->seek(5.0);
        if (moment == Moment::WithTheSeek)
            picture();
        else
            QThread::msleep(500);   // a busy computer: mpv lands meanwhile, its reports read later, its state last
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && qAbs(player->position() - 5.0) < 0.6, 10000);
        disconnect(landing);
        if (moment == Moment::AsItLands)
            QVERIFY(changed >= 1);   // the picture changed at the landing
        QTest::qWait(1000);
        QVERIFY2(!player->isAtEnd(), qPrintable(QStringLiteral("at %1 s, still said to be at its end").arg(player->position())));

        // Play: on from there.
        const double sought = player->position();
        if (player->isPaused())
            m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused(), 5000);
        QTest::qWait(300);
        QVERIFY2(player->position() >= sought - 0.3,
                 qPrintable(QStringLiteral("paused at %1 s; after Play at %2 s").arg(sought).arg(player->position())));
    }

    void makeWindow()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        m_window->setAttribute(Qt::WA_DontShowOnScreen);
        QVERIFY(video());
        QVERIFY(!video()->isReady() && !video()->hasFailed());
    }

    MpvVideoWidget *video() const { return m_window->findChild<MpvVideoWidget *>(); }

    // Where the picture would be: the card that says why there is none.
    QLabel *card() const { return m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText")); }

    // Shown, with no OpenGL: the widget says it can't show a picture; then
    // the files given are opened.
    void startFailed(const QStringList &files)
    {
        makeWindow();
        QSignalSpy failed(video(), &MpvVideoWidget::failed);
        m_window->show();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        if (!files.isEmpty())
            m_window->openFiles(files);
    }

    // The stand-in for Qt starting OpenGL after all, as in
    // aPictureAfterAllTurnsVideoBackOn(): mpv decodes video to nowhere.
    void lateReady()
    {
        m_window->player()->setMpvProperty(QStringLiteral("vo"), QStringLiteral("null"));
        emit video()->ready();
    }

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

    void expectAudioCard()
    {
        QVERIFY(card());
        QTRY_VERIFY2_WITH_TIMEOUT(card()->isVisibleTo(m_window.get()) && card()->text() == QStringLiteral("Audio"),
                                  qPrintable(card()->text()), 10000);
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
