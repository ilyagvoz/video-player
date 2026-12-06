// The real player window: playlist building (folders, drops), the controls,
// the keyboard, fading, the remembered volume, and the look (the app's own
// stylesheet is loaded, as in main.cpp).
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null).

#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QScrollBar>
#include <QTreeView>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <cmath>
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

/// WCAG contrast ratio of two colours (1 to 21; 4.5 is the usual minimum
/// for text).
double contrast(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &c) {
        const auto channel = [](double v) {
            return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.redF()) + 0.7152 * channel(c.greenF()) + 0.0722 * channel(c.blueF());
    };
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

/// Text of the visible labels, buttons, fields and lists in `dialog` whose
/// colour is too close to the colour it is drawn on, e.g. light text on a
/// light dialog. Empty when everything reads.
QStringList unreadable(QWidget *dialog)
{
    QStringList bad;
    const auto check = [&](QWidget *w, QPalette::ColorRole fg, QPalette::ColorRole bg, const QString &what) {
        if (!w->isVisibleTo(dialog))
            return;
        const QPalette p = w->palette();
        const double ratio = contrast(p.color(fg), p.color(bg));
        if (ratio < 4.5)
            bad.append(QStringLiteral("%1 \"%2\" %3 on %4 (%5:1)")
                           .arg(QLatin1String(w->metaObject()->className()), what.left(30),
                                p.color(fg).name(), p.color(bg).name())
                           .arg(ratio, 0, 'f', 1));
    };
    // A label is drawn on the dialog's own background.
    const QColor window = dialog->palette().color(QPalette::Window);
    for (QLabel *l : dialog->findChildren<QLabel *>()) {
        if (l->isVisibleTo(dialog) && !l->text().isEmpty()) {
            const QColor text = l->palette().color(l->foregroundRole());
            const double ratio = contrast(text, window);
            if (ratio < 4.5)
                bad.append(QStringLiteral("QLabel \"%1\" %2 on %3 (%4:1)")
                               .arg(l->text().left(30), text.name(), window.name()).arg(ratio, 0, 'f', 1));
        }
    }
    for (QPushButton *b : dialog->findChildren<QPushButton *>())
        check(b, QPalette::ButtonText, QPalette::Button, b->text());
    for (QLineEdit *e : dialog->findChildren<QLineEdit *>())
        check(e, QPalette::Text, QPalette::Base, e->objectName());
    for (QAbstractItemView *v : dialog->findChildren<QAbstractItemView *>())
        check(v, QPalette::Text, QPalette::Base, v->objectName());
    return bad;
}

/// A light and a dark system palette, as the two modes of Windows and macOS.
QList<QPair<QString, QPalette>> lightAndDark()
{
    QPalette light;
    light.setColor(QPalette::Window, QColor(0xF0, 0xF0, 0xF0));
    light.setColor(QPalette::WindowText, Qt::black);
    light.setColor(QPalette::Base, Qt::white);
    light.setColor(QPalette::Text, Qt::black);
    light.setColor(QPalette::Button, QColor(0xF0, 0xF0, 0xF0));
    light.setColor(QPalette::ButtonText, Qt::black);
    QPalette dark;
    dark.setColor(QPalette::Window, QColor(0x2B, 0x2B, 0x2B));
    dark.setColor(QPalette::WindowText, Qt::white);
    dark.setColor(QPalette::Base, QColor(0x1E, 0x1E, 0x1E));
    dark.setColor(QPalette::Text, Qt::white);
    dark.setColor(QPalette::Button, QColor(0x3C, 0x3C, 0x3C));
    dark.setColor(QPalette::ButtonText, Qt::white);
    return {{QStringLiteral("light"), light}, {QStringLiteral("dark"), dark}};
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
        // The look, as main.cpp loads it.
        QFile qss(QStringLiteral(":/style/style.qss"));
        QVERIFY(qss.open(QIODevice::ReadOnly));
        qApp->setStyleSheet(QString::fromUtf8(qss.readAll()));
        m_systemPalette = QApplication::palette();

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
        QApplication::setPalette(m_systemPalette);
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

    void droppedFilesPlayInNameOrder()
    {
        // As Windows Explorer sends them when "Ep 2" is the file grabbed.
        drop(m_window.get(), {m_show + QStringLiteral("/Ep 2.mp4"), m_show + QStringLiteral("/Ep 10.mp4"),
                              m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Extras")});
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "theme.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
    }

    void filesDroppedOnPanelGoInNameOrder()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 10.mp4")),
                      QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 1.mp4")),
                      QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 2.mp4"))});
        // Below the last row: added at the end.
        const QPoint pos(view->viewport()->width() / 2, view->viewport()->height() - 4);
        QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"clip_30s.mp4", "Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4"}));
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

        // Up / Down: volume 5 % a step; M mutes.
        m_window->setVolumeLevel(50);
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTRY_COMPARE(player->volume(), 55.0);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE(player->volume(), 45.0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(!player->isMuted());

        // N / P: next and previous item.
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);

        // P more than 3 s into a file starts it again.
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 10, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < 1, 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // L: playlist panel. Return: fullscreen, Esc leaves it.
        QTest::keyClick(m_window.get(), Qt::Key_L);
        QVERIFY(m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_L);
        QVERIFY(!m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_Return);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Escape);
        QTRY_VERIFY(!m_window->isFullScreen());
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

    void volumeBarClickJumps()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setVolumeLevel(100);
        auto *volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        m_window->showControls();
        QTRY_VERIFY(volume->isVisible());
        QTRY_COMPARE(volume->value(), 100);
        // A click a quarter of the way along sets about 25 %, not 100 - 10.
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() / 4, volume->height() / 2));
        QVERIFY2(volume->value() >= 15 && volume->value() <= 35, qPrintable(QString::number(volume->value())));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(m_window->player()->volume() - volume->value()) < 1, 5000);
        // And near the right end, about 90 %.
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() * 9 / 10, volume->height() / 2));
        QVERIFY2(volume->value() >= 80, qPrintable(QString::number(volume->value())));
        // Dragging from the clicked place goes on from there.
        QTest::mousePress(volume, Qt::LeftButton, {}, QPoint(volume->width() / 2, volume->height() / 2));
        QTest::mouseMove(volume, QPoint(volume->width() / 5, volume->height() / 2));
        QTest::mouseRelease(volume, Qt::LeftButton, {}, QPoint(volume->width() / 5, volume->height() / 2));
        QVERIFY2(volume->value() <= 30, qPrintable(QString::number(volume->value())));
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
        // Up/Down move in the list while it has focus (not the volume).
        const double volume = m_window->player()->volume();
        QTest::keyClick(view, Qt::Key_Down);
        QCOMPARE(view->currentIndex().row(), 1);
        QCOMPARE(m_window->player()->volume(), volume);
        // Return plays the selected row.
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
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QVERIFY(m_window->controlsShown());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        // ... and so does moving the mouse.
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2 + 40, 80));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controlsShown(), 2000);
        QVERIFY(m_window->controls()->isVisible());
    }

    void narrowWindowKeepsTheMainControls()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        m_window->playNext();   // so previous and next both have somewhere to go
        m_window->setPlaylistVisible(true);
        ControlBar *bar = m_window->controls();
        const auto mainControlsReachable = [&](const char *where) {
            for (const char *name : {"PreviousButton", "PlayPauseButton", "NextButton"}) {
                auto *w = bar->findChild<QWidget *>(QLatin1String(name));
                const QByteArray what = QByteArray(name) + " at " + where;
                QVERIFY2(w && w->isVisible(), what.constData());
                // Inside the bar, so neither clipped nor under the playlist panel.
                QVERIFY2(bar->rect().contains(w->geometry()), what.constData());
            }
            const QRect panel = m_window->playlistPanel()->geometry();
            QVERIFY2(!panel.intersects(bar->geometry()), where);
        };

        m_window->resize(420, 320);
        QTRY_COMPARE(m_window->width(), 420);
        QTest::qWait(100);
        mainControlsReachable("420 px");

        // The smallest window there is: play, previous and next still fit.
        QVERIFY(m_window->minimumWidth() >= bar->essentialWidth());
        m_window->resize(100, 100);
        QTRY_COMPARE(m_window->width(), m_window->minimumWidth());
        QTest::qWait(100);
        mainControlsReachable("the minimum size");

        // Wide again: everything comes back.
        m_window->setPlaylistVisible(false);
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        for (const char *name : {"VolumeSlider", "TimeLabel", "FitButton", "MuteButton", "PlaylistButton", "FullscreenButton"})
            QTRY_VERIFY2(bar->findChild<QWidget *>(QLatin1String(name))->isVisible(), name);
    }

    void controlsGoLeastNeededFirst()
    {
        // A bar of its own, so each width applies at once.
        QWidget host;
        host.resize(1000, 200);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        const QStringList order = {"FullscreenButton", "PlaylistButton", "MuteButton", "FitButton", "TimeLabel", "VolumeSlider"};
        int previouslyShown = order.size();
        for (int width = 1000; width >= bar->essentialWidth(); width -= 10) {
            bar->setGeometry(0, 0, width, bar->sizeHint().height());
            const QByteArray at = QByteArray::number(width) + " px";
            for (const char *name : {"PreviousButton", "PlayPauseButton", "NextButton"}) {
                auto *w = bar->findChild<QWidget *>(QLatin1String(name));
                QVERIFY2(w->isVisible() && bar->rect().contains(w->geometry()), (QByteArray(name) + " at " + at).constData());
            }
            // What shows is always the most needed few, never a gap.
            int shown = 0;
            while (shown < order.size() && bar->findChild<QWidget *>(order.at(shown))->isVisible())
                ++shown;
            for (int i = shown; i < order.size(); ++i)
                QVERIFY2(!bar->findChild<QWidget *>(order.at(i))->isVisible(),
                         qPrintable(order.at(i) + QStringLiteral(" shown without ") + order.at(shown) + " at " + at));
            QVERIFY2(shown <= previouslyShown, at.constData());   // narrower never shows more
            previouslyShown = shown;
            for (int i = 0; i < shown; ++i) {
                auto *w = bar->findChild<QWidget *>(order.at(i));
                QVERIFY2(bar->rect().contains(w->geometry()), qPrintable(order.at(i) + " clipped at " + at));
            }
        }
        QCOMPARE(previouslyShown, 0);   // at the narrowest, only play, previous and next
    }

    void aboutBoxReadsInLightAndDarkMode()
    {
        QAction *about = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->menuRole() == QAction::AboutRole)
                about = a;
        }
        QVERIFY(about);
        for (const auto &modeAndPalette : lightAndDark()) {
            const QString mode = modeAndPalette.first;   // captured below: no structured binding
            QApplication::setPalette(modeAndPalette.second);
            QStringList bad;
            bool seen = false;
            QTimer poll;
            connect(&poll, &QTimer::timeout, this, [&] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!box || !box->isVisible())
                    return;
                poll.stop();
                seen = true;
                bad = unreadable(box);
                if (qEnvironmentVariableIsSet("VP_SHOT_DIR"))
                    box->grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/about-" + mode + ".png");
                box->accept();
            });
            poll.start(20);
            about->trigger();   // runs the box until the timer closes it
            QVERIFY2(seen, qPrintable(mode));
            QVERIFY2(bad.isEmpty(), qPrintable(mode + QStringLiteral(": ") + bad.join(QStringLiteral("; "))));
        }
    }

    void qtFileDialogReadsInLightAndDarkMode()
    {
        // Linux uses Qt's own file dialog; Windows and macOS the system's.
        for (const auto &[mode, palette] : lightAndDark()) {
            QApplication::setPalette(palette);
            QFileDialog dialog(m_window.get(), QStringLiteral("Open"), m_show);
            dialog.setOption(QFileDialog::DontUseNativeDialog);
            dialog.show();
            QVERIFY(QTest::qWaitForWindowExposed(&dialog));
            const QStringList bad = unreadable(&dialog);
            if (qEnvironmentVariableIsSet("VP_SHOT_DIR"))
                dialog.grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/filedialog-" + mode + ".png");
            QVERIFY2(bad.isEmpty(), qPrintable(mode + QStringLiteral(": ") + bad.join(QStringLiteral("; "))));
            dialog.reject();
        }
    }

    void longPlaylistKeepsTheSlimDarkScrollBar()
    {
        // 30 entries: more than the panel shows, so the scroll bar appears.
        QStringList files;
        for (int i = 0; i < 30; ++i)
            files.append(data("tone.opus"));
        m_window->openFiles(files);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QScrollBar *bar = view->verticalScrollBar();
        QTRY_VERIFY(bar->isVisible());
        // The stylesheet's 8 px bar, not the system's (16 px or more).
        QVERIFY2(bar->width() <= 10, qPrintable(QString::number(bar->width())));
        // Drawn dark: the handle is a faint light shade on the dark panel,
        // never a light system bar.
        QWidget *panel = m_window->playlistPanel();
        const QImage shot = panel->grab().toImage();
        const QRect strip(bar->mapTo(panel, QPoint(0, 0)), bar->size());
        int lightest = 0;
        int darkest = 255;
        for (int y = strip.top(); y <= strip.bottom(); ++y) {
            for (int x = strip.left(); x <= strip.right(); ++x) {
                const int l = QColor(shot.pixel(x, y)).lightness();
                lightest = std::max(lightest, l);
                darkest = std::min(darkest, l);
            }
        }
        QVERIFY2(lightest < 140, qPrintable(QStringLiteral("light scroll bar: %1").arg(lightest)));
        QVERIFY2(lightest - darkest >= 15, qPrintable(QStringLiteral("no handle to see: %1..%2").arg(darkest).arg(lightest)));
    }

    void playerKeepsItsDarkLookInLightMode()
    {
        // Scoping the sheet to the player's own widgets must not lose it.
        QApplication::setPalette(lightAndDark().first().second);
        m_window->openFiles({data("clip_30s.mp4")});
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        QCOMPARE(time->palette().color(time->foregroundRole()), QColor(0xEC, 0xEC, 0xEC));
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QCOMPARE(view->palette().color(QPalette::Text), QColor(0xC9, 0xCD, 0xD4));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("PlaylistTitle"));
        QVERIFY(title);
        QCOMPARE(title->palette().color(title->foregroundRole()), QColor(0xEC, 0xEC, 0xEC));
    }

    void loadingNeverResizesTheWindow()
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
    QPalette m_systemPalette;
    QTemporaryDir m_dir;
    QString m_show;
    std::unique_ptr<MainWindow> m_window;
    bool m_hasVideo = false;
};

QTEST_MAIN(TestWindow)
#include "tst_window.moc"
