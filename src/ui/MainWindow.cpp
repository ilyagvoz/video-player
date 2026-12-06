#include "MainWindow.h"

#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"

#include <QAction>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include <utility>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_player(new MpvPlayer(MpvPlayer::Mode::Render, this))
    , m_playlist(new Playlist(this))
    , m_video(new MpvVideoWidget(m_player))
    , m_controls(new ControlBar)
    , m_hint(new QLabel(m_video))
{
    setAcceptDrops(true);

    // Hint shown over the (black) video area while nothing is playing.
    m_hint->setText(tr("Drop video or audio files here, or press %1 to open")
                        .arg(QKeySequence(QKeySequence::Open).toString(QKeySequence::NativeText)));
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setStyleSheet(QStringLiteral("color: #9a9a9a; font-size: 15px; background: transparent;"));
    m_hint->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *overlay = new QVBoxLayout(m_video);
    overlay->addWidget(m_hint);

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_video, 1);
    layout->addWidget(m_controls, 0);
    setCentralWidget(central);

    createMenus();

    connect(m_controls, &ControlBar::playPauseClicked, this, &MainWindow::togglePlayPause);
    connect(m_player, &MpvPlayer::pausedChanged, m_controls, &ControlBar::setPaused);
    connect(m_player, &MpvPlayer::idleChanged, this, [this](bool idle) {
        m_controls->setPaused(idle || m_player->isPaused());
    });
    connect(m_player, &MpvPlayer::durationChanged, m_controls, &ControlBar::setDuration);
    connect(m_player, &MpvPlayer::positionChanged, m_controls, &ControlBar::setPosition);
    connect(m_player, &MpvPlayer::idleChanged, m_hint, &QWidget::setVisible);
    connect(m_player, &MpvPlayer::idleChanged, this, &MainWindow::updateTitle);
    connect(m_player, &MpvPlayer::audioDeviceFailed, this, [this] {
        m_controls->showMessage(tr("No sound: the audio device could not be opened"));
    });
    connect(m_player, &MpvPlayer::fileLoaded, this, &MainWindow::onFileLoaded);
    connect(m_player, &MpvPlayer::endOfFile, this, &MainWindow::onEndOfFile);
    connect(m_player, &MpvPlayer::loadFailed, this, &MainWindow::onLoadFailed);
    connect(m_player, &MpvPlayer::logMessage, this, [](const QString &level, const QString &text) {
        if (level == QLatin1String("error") || level == QLatin1String("fatal") || level == QLatin1String("warn"))
            qWarning("mpv %s: %s", qPrintable(level), qPrintable(text));
        else
            qInfo("mpv %s: %s", qPrintable(level), qPrintable(text));
    });
    m_controls->setPaused(m_player->isPaused() || m_player->isIdle());
    connect(m_video, &MpvVideoWidget::ready, this, [this] {
        if (!m_pendingOpen.isEmpty())
            openFiles(std::exchange(m_pendingOpen, {}));
    });
    connect(m_video, &MpvVideoWidget::failed, this, [this](const QString &reason) {
        // Without OpenGL there is no picture, but sound can still play.
        m_player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
        m_hint->setText(tr("Video can't be shown on this computer (%1). Sound still plays.").arg(reason));
        m_controls->showMessage(tr("Video can't be shown: %1").arg(reason));
        if (!m_pendingOpen.isEmpty())
            openFiles(std::exchange(m_pendingOpen, {}));
    });

    // First-run size only. This window never resizes itself when a file
    // loads; see the class comment.
    resize(960, 600);
    updateTitle();
}

MainWindow::~MainWindow()
{
    // The render context must be freed before the mpv core is destroyed:
    // delete the video widget now, before the player (a child QObject).
    delete m_video;
    m_video = nullptr;
}

void MainWindow::createMenus()
{
    QMenu *file = menuBar()->addMenu(tr("&File"));
    QAction *open = file->addAction(tr("&Open…"), this, &MainWindow::showOpenDialog);
    open->setShortcut(QKeySequence::Open);
    file->addSeparator();
    QAction *quit = file->addAction(tr("&Quit"), qApp, &QApplication::quit);
    quit->setShortcut(QKeySequence::Quit);
    quit->setMenuRole(QAction::QuitRole);

    QMenu *playback = menuBar()->addMenu(tr("&Playback"));
    QAction *playPause = playback->addAction(tr("Play/Pause"), this, &MainWindow::togglePlayPause);
    playPause->setShortcut(Qt::Key_Space);
    // Shortcuts only fire for actions that belong to a visible widget;
    // adding it to the window keeps Space working when the menu bar is
    // hidden (e.g. full screen) too.
    addAction(playPause);

    QMenu *help = menuBar()->addMenu(tr("&Help"));
    QAction *about = help->addAction(tr("&About Video Player"), this, [this] {
        QMessageBox::about(this, tr("About Video Player"),
                           tr("<b>Video Player</b> %1<br>Plays video and audio files with "
                              "<a href=\"https://mpv.io\">libmpv</a> and Qt %2.")
                               .arg(QApplication::applicationVersion(), QString::fromLatin1(qVersion())));
    });
    about->setMenuRole(QAction::AboutRole);
}

void MainWindow::enableTestHooks()
{
    connect(m_player, &MpvPlayer::clientMessage, this, [this](const QStringList &args) {
        if (args.size() < 2 || args.at(0) != QLatin1String("vp-test-grab"))
            return;
        const QString path = args.at(1);
        const QString tmp = path + QStringLiteral(".part");
        bool ok = false;
        if (m_video) {
            const QImage image = m_video->grabFramebuffer();
            ok = !image.isNull() && image.save(tmp, "PNG");
            if (ok) {
                QFile::remove(path);
                ok = QFile::rename(tmp, path);
            }
        }
        m_player->mpvCommand({QStringLiteral("script-message"), QStringLiteral("vp-test-grab-done"),
                              path, ok ? QStringLiteral("ok") : QStringLiteral("failed")});
    });
}

void MainWindow::openFiles(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    if (!m_video->isReady() && !m_video->hasFailed()) {
        m_pendingOpen = paths;
        return;
    }
    m_anyFailed = false;
    m_playlist->setFiles(paths);
    playCurrent();
}

void MainWindow::showOpenDialog()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (!m_player->currentFile().isEmpty())
        dir = QFileInfo(m_player->currentFile()).absolutePath();
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Open Media Files"), dir,
        tr("All files (*)"));
    openFiles(files);
}

void MainWindow::togglePlayPause()
{
    if (!m_player->isIdle()) {
        m_player->togglePause();
        return;
    }
    // Nothing loaded: after the last file ended, start the list again;
    // with no list yet, ask for files.
    if (m_playlist->isEmpty()) {
        showOpenDialog();
        return;
    }
    m_anyFailed = false;
    m_playlist->setCurrentIndex(0);
    playCurrent();
}

void MainWindow::playCurrent()
{
    const QString path = m_playlist->current();
    if (path.isEmpty())
        return;
    m_player->load(path);
    m_player->play();
}

void MainWindow::advanceOrFinish()
{
    if (m_playlist->next()) {
        playCurrent();
        return;
    }
    if (m_exitOnEnd)
        QApplication::exit(m_anyFailed ? 1 : 0);
}

void MainWindow::onFileLoaded(const QString & /*path*/)
{
    updateTitle();
}

void MainWindow::onEndOfFile(MpvPlayer::EndReason reason, const QString &path)
{
    updateTitle();
    // Stop/Redirect happen when we replace the file ourselves; only a file
    // that ran to its end (or failed) moves the playlist on, and only if it
    // is still the current entry (not one from a list just replaced).
    if (reason != MpvPlayer::EndReason::Eof && reason != MpvPlayer::EndReason::Error)
        return;
    if (path != m_playlist->current())
        return;
    advanceOrFinish();
}

void MainWindow::onLoadFailed(const QString &path, const QString &message)
{
    m_anyFailed = true;
    const QString name = QFileInfo(path).fileName();
    m_controls->showMessage(tr("Can't play %1: %2").arg(name.isEmpty() ? path : name, message));
    qWarning("Can't play %s: %s", qPrintable(path), qPrintable(message));
}

void MainWindow::updateTitle()
{
    const QString file = m_player->isIdle() ? QString() : m_player->currentFile();
    setWindowTitle(file.isEmpty() ? tr("Video Player")
                                  : tr("%1 — Video Player").arg(QFileInfo(file).fileName()));
}

QStringList MainWindow::localFiles(const QList<QUrl> &urls)
{
    QStringList files;
    for (const QUrl &url : urls) {
        if (!url.isLocalFile())
            continue;
        const QFileInfo info(url.toLocalFile());
        // Folders are left to the playlist work (play a whole folder).
        if (info.isFile())
            files.append(info.absoluteFilePath());
    }
    return files;
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls() && !localFiles(event->mimeData()->urls()).isEmpty())
        event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event)
{
    const QStringList files = localFiles(event->mimeData()->urls());
    if (files.isEmpty())
        return;
    event->acceptProposedAction();
    openFiles(files);
    activateWindow();
}
