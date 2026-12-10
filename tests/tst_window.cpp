// The real player window: playlist building (folders, drops), the controls,
// the keyboard, fading, and the remembered volume.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null).

#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/WindowSizer.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QMimeData>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const char *name)
{
    return kData + QLatin1Char('/') + QLatin1String(name);
}

/// Sends `paths` to `target` as a drag and drop from a file manager.
void drop(QWidget *target, const QStringList &paths, Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QMimeData mime;
    QList<QUrl> urls;
    for (const QString &p : paths)
        urls.append(QUrl::fromLocalFile(p));
    mime.setUrls(urls);
    const QPointF pos(target->width() / 2.0, target->height() / 2.0);
    QDragEnterEvent enter(pos.toPoint(), Qt::CopyAction, &mime, Qt::NoButton, mods);
    QApplication::sendEvent(target, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, mods);
    QApplication::sendEvent(target, &dropEvent);
    QVERIFY(dropEvent.isAccepted());
}

QStringList names(const Playlist *p)
{
    QStringList out;
    for (const QString &f : p->files())
        out.append(QFileInfo(f).fileName());
    return out;
}

} // namespace

class TestWindow : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        // As in main.cpp: mpv's renderer needs a 3.2 core profile on macOS.
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        QStandardPaths::setTestModeEnabled(true);   // settings go to a test folder
        QCoreApplication::setOrganizationName(QStringLiteral("VideoPlayerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_window"));
        QSettings().clear();

        // A folder as a user would have it: out of order names, a subfolder,
        // and files that are not media.
        QVERIFY(m_dir.isValid());
        const QString root = m_dir.path() + QStringLiteral("/Show");
        QDir().mkpath(root + QStringLiteral("/Extras"));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 10.mp4")));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 2.mp4")));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 1.mp4")));
        QVERIFY(QFile::copy(data("tone.opus"), root + QStringLiteral("/Extras/theme.opus")));
        QVERIFY(QFile::copy(data("not_media.txt"), root + QStringLiteral("/notes.txt")));
        m_show = root;
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Keep the window the size each test gives it (tst_window_size tests
        // the automatic Fit).
        m_window->sizer()->setAutoFit(false);
        // Only the files each test opens, not all the clips in their folder.
        m_window->setFillFromFolder(false);
        m_window->setBiggestFirst(false);   // in the order they are opened
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        // Window shortcuts only fire in the active window.
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
        m_hasVideo = video->isReady();
    }

    void cleanup()
    {
        m_window.reset();
    }

    void emptyWindowInvitesToOpen()
    {
        QVERIFY(m_window->playlist()->isEmpty());
        QVERIFY(m_window->controlsShown());
        QVERIFY(!m_window->playlistPanel()->isVisible());
        auto *hint = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        QVERIFY(hint && hint->isVisible());
        QVERIFY(!m_window->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());
    }

    void openFolderPlaysMediaInNaturalOrder()
    {
        m_window->openFiles({m_show});
        QCOMPARE(names(m_window->playlist()),
                 QStringList({"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "theme.opus"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
        QVERIFY(m_window->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());
    }

    void autoAdvanceToTheEnd()
    {
        // Short files, played through: each one starts the next.
        m_window->openFiles({data("clip_160x90.mp4"), data("tone.opus"), data("rotated_90.mp4")});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 20000);
        QCOMPARE(QFileInfo(loaded.at(0).at(0).toString()).fileName(), QStringLiteral("clip_160x90.mp4"));
        QCOMPARE(QFileInfo(loaded.at(1).at(0).toString()).fileName(), QStringLiteral("tone.opus"));
        QCOMPARE(QFileInfo(loaded.at(2).at(0).toString()).fileName(), QStringLiteral("rotated_90.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
    }

    void noWelcomeScreenBetweenFiles()
    {
        // mpv may go idle for a moment between two files; the "drop files
        // here" screen must not flash up then.
        auto *hint = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        m_window->openFiles({data("clip_160x90.mp4"), data("rotated_90.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!hint->isVisible(), 3000);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        int flashes = 0;
        QTimer poll;
        connect(&poll, &QTimer::timeout, this, [&] {
            if (hint->isVisible() && loaded.count() < 2)
                ++flashes;
        });
        poll.start(10);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
        poll.stop();
        QCOMPARE(flashes, 0);
    }

    void clearWhileStartingThenDropPlays()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        emit m_window->playlistPanel()->clearRequested();   // before mpv even starts it
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QTest::qWait(400);
        drop(m_window.get(), {data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QVERIFY(!m_window->player()->isIdle());
    }

    void dropWhilePlayingAppends()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        drop(m_window.get(), {m_show + QStringLiteral("/Extras"), data("tone.opus"), data("not_media.txt")});
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"clip_30s.mp4", "theme.opus", "tone.opus"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY(m_window->controls()->message().contains(QStringLiteral("2 files")));
        QTest::qWait(300);
        QCOMPARE(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"));
    }

    void dropWithShiftReplaces()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        drop(m_window.get(), {data("tone.opus")}, Qt::ShiftModifier);
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"tone.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
    }

    void dropOnEmptyPlayerStartsPlaying()
    {
        drop(m_window.get(), {m_show});
        QTRY_COMPARE(m_window->playlist()->count(), 4);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
    }

    void dropOnPanelInsertsWhereDropped()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        // Drop at the top of the first row: before it.
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(data("tone.opus"))});
        const QRect first = view->visualRect(m_window->playlist()->index(0));
        const QPoint pos(first.center().x(), first.top() + 1);
        QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"tone.opus", "clip_30s.mp4", "clip_160x90.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);   // still the same file
        // Nothing was removed by the drag machinery afterwards.
        QTest::qWait(100);
        QCOMPARE(m_window->playlist()->count(), 3);
    }

    void keyboard()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());

        // Right / Shift+Right: 5 s and 30 s; Left goes back.
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() >= 4.0 && player->position() <= 6.5, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() >= 9.0, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() >= 3.5 && player->position() <= 6.5, 5000);

        // Space: play/pause.
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(!player->isPaused());
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(player->isPaused());

        // Ctrl+Up / Ctrl+Down: volume 5 % a step; M mutes.
        m_window->setVolumeLevel(50);
        QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
        QTRY_COMPARE(player->volume(), 55.0);
        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QTRY_COMPARE(player->volume(), 45.0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(!player->isMuted());

        // N / P: next and previous item.
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);

        // B more than 3 s into a file starts it again.
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 10, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < 1, 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // P: playlist panel. Return: fullscreen, Esc leaves it.
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QVERIFY(m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QVERIFY(!m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_Return);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Escape);
        QTRY_VERIFY(!m_window->isFullScreen());
    }

    // Down and Up: next and previous item, also deep into a file, in full
    // screen, and while the playlist has focus.
    void arrowKeysGoThroughThePlaylist()
    {
        m_window->openFiles({m_show});   // Ep 1, Ep 2, Ep 10, Extras/theme
        MpvPlayer *player = m_window->player();
        const auto playing = [&] { return QFileInfo(player->currentFile()).fileName(); };
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 1.mp4"), 10000);
        const double volume = player->volume();
        QTest::keyClick(m_window.get(), Qt::Key_Up);   // nothing before it
        QTest::qWait(200);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 2.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25, 10000);
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 10, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 1.mp4"), 10000);

        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        view->setFocus();
        QTest::keyClick(view, Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 2.mp4"), 10000);
        QTest::keyClick(view, Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 1.mp4"), 10000);
        m_window->setPlaylistVisible(false);

        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 2.mp4"), 10000);
        QVERIFY(m_window->isFullScreen());
        QCOMPARE(player->volume(), volume);
    }

    void mouseWheelChangesTheVolume()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->setVolumeLevel(50);
        QTRY_COMPARE(player->volume(), 50.0);
        const auto scroll = [](QWidget *w, int delta) {
            const QPoint pos = w->rect().center();
            QWheelEvent e(pos, w->mapToGlobal(pos), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
            // As from the window system: Qt passes only those on from the
            // widget under the mouse to the window.
            QSpontaneKeyEvent::setSpontaneous(&e);
            qApp->notify(w, &e);
        };
        auto *video = m_window->findChild<MpvVideoWidget *>();
        scroll(video, 120);
        QTRY_COMPARE(player->volume(), 55.0);
        scroll(video, -240);
        QTRY_COMPARE(player->volume(), 45.0);
        scroll(m_window->controls(), 120);   // over the control bar too
        QTRY_COMPARE(player->volume(), 50.0);
        scroll(m_window->findChild<QWidget *>(QStringLiteral("SeekSlider")), 120);
        QTRY_COMPARE(player->volume(), 55.0);
    }

    // One video on its own brings the other videos of its folder.
    void openingOneVideoAddsItsFolder()
    {
        m_window->setFillFromFolder(true);
        const QStringList episodes = {"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4"};
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->openFiles({m_show + QStringLiteral("/Ep 2.mp4")});
        QCOMPARE(names(m_window->playlist()), episodes);   // not the subfolder's audio
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 2.mp4"), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 10.mp4"), 10000);

        // Added to a list that has something: only itself.
        m_window->addFiles({data("clip_160x90.mp4")});
        QCOMPARE(names(m_window->playlist()), episodes + QStringList{"clip_160x90.mp4"});
        // Two files, or audio: only those.
        m_window->openFiles({m_show + QStringLiteral("/Ep 10.mp4"), m_show + QStringLiteral("/Ep 1.mp4")});
        QCOMPARE(names(m_window->playlist()), QStringList({"Ep 10.mp4", "Ep 1.mp4"}));
        m_window->openFiles({data("tone.opus")});
        QCOMPARE(names(m_window->playlist()), QStringList{"tone.opus"});

        // Dropped on an empty player (addFiles is what a drop does).
        m_window.reset();
        init();
        m_window->setFillFromFolder(true);
        m_window->addFiles({m_show + QStringLiteral("/Ep 10.mp4")});
        QCOMPARE(names(m_window->playlist()), episodes);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 10.mp4"), 10000);

        // A scripted run plays what it was given.
        m_window->setExitOnEnd(true);
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4")});
        QCOMPARE(names(m_window->playlist()), QStringList{"Ep 1.mp4"});
        m_window->setExitOnEnd(false);
    }

    // A folder starts with its biggest file; one video starts with itself and
    // goes on to the smaller ones.
    void playsBiggestFirst()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20));
        const QStringList sorted = {"b big.mp4", "c middle.mp4", "a small.mp4"};
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setBiggestFirst(true);
        m_window->openFiles({dir.path()});
        QCOMPARE(names(m_window->playlist()), sorted);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(0), 10000);

        m_window->setFillFromFolder(true);
        m_window->openFiles({dir.filePath("c middle.mp4")});
        QCOMPARE(names(m_window->playlist()), sorted);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(1), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(2), 10000);

        // Added while one plays: sorted in, and the same one plays on.
        QVERIFY(make("d huge.mp4", 5 << 20));
        m_window->addFiles({dir.filePath("d huge.mp4")});
        QCOMPARE(names(m_window->playlist()), QStringList{"d huge.mp4"} + sorted);
        QCOMPARE(m_window->playlist()->currentIndex(), 3);
        QCOMPARE(playing(), sorted.at(2));

        QTest::keyClick(m_window.get(), Qt::Key_P);
        const QString shot = qEnvironmentVariable("VP_PLAYLIST_SHOT");
        if (!shot.isEmpty()) {
            QTest::qWait(300);
            m_window->playlistPanel()->grab().save(shot);
        }
    }

    void volumeIsRemembered()
    {
        m_window->setVolumeLevel(35);
        m_window.reset();
        init();
        QTRY_COMPARE(m_window->player()->volume(), 35.0);
        auto *slider = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QCOMPARE(slider->value(), 35);
        m_window->setVolumeLevel(100);
    }

    void seekBarClickJumps()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek && seek->isEnabled());
        QTRY_VERIFY(seek->maximum() > 25000);
        m_window->showControls();
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() * 3 / 4, seek->height() / 2));
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 19 && player->position() < 26, 5000);
    }

    void deleteInPanelRemovesAndMovesOn()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        view->setFocus();
        view->setCurrentIndex(m_window->playlist()->index(0));   // the playing one
        QTest::keyClick(view, Qt::Key_Delete);
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_160x90.mp4", "tone.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        // Return plays the selected row.
        view->setCurrentIndex(m_window->playlist()->index(1));
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
    }

    void controlsFadeAndReturn()
    {
        if (!m_hasVideo)
            QSKIP("No OpenGL video here: the controls rightly stay up without a picture");
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        // Paused: they stay.
        m_window->player()->pause();
        QTest::qWait(2600);
        QVERIFY(m_window->controlsShown());
        // Playing and the mouse still: they fade after 2 s.
        m_window->player()->play();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controls()->isVisible(), 2000);
        // A key that changes something brings them back...
        QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
        QVERIFY(m_window->controlsShown());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        // ... and so does moving the mouse.
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2 + 40, 80));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controlsShown(), 2000);
        QVERIFY(m_window->controls()->isVisible());
    }

    void narrowWindowKeepsTheMainControls()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        m_window->setPlaylistVisible(true);
        m_window->resize(420, 320);
        QTRY_COMPARE(m_window->width(), 420);
        QTest::qWait(100);
        ControlBar *bar = m_window->controls();
        for (const char *name : {"PlayPauseButton", "MuteButton", "PlaylistButton", "FullscreenButton"}) {
            auto *w = bar->findChild<QWidget *>(QLatin1String(name));
            QVERIFY2(w && w->isVisible(), name);
            // Inside the bar, so neither clipped nor under the playlist panel.
            QVERIFY2(bar->rect().contains(w->geometry()), name);
        }
        QVERIFY(bar->geometry().right() < m_window->playlistPanel()->geometry().left());
        // Wide again: everything comes back.
        m_window->setPlaylistVisible(false);
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        QTRY_VERIFY(bar->findChild<QWidget *>(QStringLiteral("VolumeSlider"))->isVisible());
        QVERIFY(bar->findChild<QWidget *>(QStringLiteral("TimeLabel"))->isVisible());
    }

    void loadingNeverResizesTheWindowWithoutAutoFit()
    {
        m_window->resize(700, 500);
        QTRY_COMPARE(m_window->size(), QSize(700, 500));
        m_window->openFiles({data("clip_160x90.mp4"), data("rotated_90.mp4")});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
        m_window->setPlaylistVisible(true);
        m_window->setPlaylistVisible(false);
        QCOMPARE(m_window->size(), QSize(700, 500));
    }

private:
    QTemporaryDir m_dir;
    QString m_show;
    std::unique_ptr<MainWindow> m_window;
    bool m_hasVideo = false;
};

QTEST_MAIN(TestWindow)
#include "tst_window.moc"
