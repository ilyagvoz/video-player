#include "MainWindow.h"
#include "MainWindowPrivate.h"

#include "player/CloudFiles.h"
#include "player/MpvVideoWidget.h"
#include "player/DiskHangs.h"
#include "player/ReadStops.h"
#include "player/VideoProbe.h"
#include "player/VrFinder.h"
#include "player/VrShader.h"
#include "player/StartupTrace.h"
#include "playlist/MediaFiles.h"
#include "playlist/MissingFiles.h"
#include "playlist/Playlist.h"
#include "playlist/ScanSteps.h"
#include "power/KeepAwake.h"
#include "sizing/WindowSizing.h"
#include "ui/Accessibility.h"
#include "ui/ComeForward.h"
#include "ui/ControlBar.h"
#include "ui/DropZone.h"
#include "ui/EmptyState.h"
#include "ui/HelpKey.h"
#include "ui/MediaKeys.h"
#include "ui/Notices.h"
#include "ui/PlaylistPanel.h"
#include "ui/UiTiming.h"
#include "ui/WindowSizer.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>

namespace {

constexpr int kHideDelayMs = 2000;
constexpr int kFadeInMs = 120;
constexpr int kFadeOutMs = 250;
constexpr double kVolumeStep = 5.0;
// Mute (button or M) at a volume of 0 brings the sound back at the level
// last left standing, and never below this (on mpv's cubic scale 25 % is
// quiet, but heard): a level passed on the way down to 0 can be 1 %.
constexpr double kComebackFloor = 25.0;
// With no level known to come back to (a start at 0): about half as loud.
constexpr double kComebackDefault = 50.0;
constexpr double kShortSeek = 5.0;
constexpr double kLongSeek = 30.0;
// Seek keys closer together than this are one burst (a key held down
// repeats every 30-90 ms; separate presses are 150 ms or more apart).
constexpr int kSeekBurstMs = 200;
// A key held down repeats within this of its last press; fingers seldom do.
constexpr int kKeyRepeatMs = 120;
// The burst is over when no seek key came for this long: land exactly.
constexpr int kSeekSettleMs = 250;
// How long "This file can't be skipped through" shows after a seek key.
constexpr int kCantSeekMessageMs = 2500;
// A press on the picture this soon after the window became the active one
// is the click that made it so, where the system makes the window active
// before it hands on the click: it only brings the window forward
// (pressBringsWindowForward()). Too short for a person to switch windows by
// the keyboard and then click.
constexpr int kBringForwardMs = 300;
// The note that playback waits for more of a download shows while it waits
// (onWaitingForDownload()), and goes as it plays on or ends: as good as for
// ever, a while that a download still growing may take.
constexpr int kWaitingForDownloadMessageMs = 60 * 60 * 1000;
// A film whose disk or network folder stopped giving its data waits this
// long for it (onReadStopped()): longer than Wi-Fi takes to come back, or a
// sleeping disk to wake.
constexpr int kDiskWaitMs = 20000;
constexpr int kDiskTryMs = 1000;
// A try that takes longer than this has found the disk not answering: a busy
// computer, or a disk that wakes, may take a second over one.
constexpr int kDiskSlowMs = 3000;
// Its note goes as the wait ends, which a skip begins anew: as good as for ever.
constexpr int kDiskWaitMessageMs = 60 * 60 * 1000;
// What was opened, and whose disk gives nothing for this long, is said to be waited for.
constexpr int kOpenWaitMs = 1000;
// Opened again, it plays on once it is this far past where it stopped. Short
// of that, it stopped there again: a damaged file can also end before the
// place it was taken to, or play up to it from its start.
constexpr double kSameStopSeconds = 1.0;
// Played this long again, it is waited for afresh.
constexpr int kPlayedAgainMs = 3000;
// How long the disk is asked whether the files after one that is gone are
// there too (only those in its own folder, which has just answered), before
// the rest is left to mpv (missing::findRun(), off the window's thread).
constexpr int kGoneLookAheadMs = 250;
const char kVolumeKey[] = "playback/volume";
// Muted, as last asked: kept over a restart, as the level is (the walk of 17
// December quit muted and came back to sound).
const char kMutedKey[] = "playback/muted";
const char kAutoFitKey[] = "view/autoFit";
/// Whether the playlist panel was open when the person last opened or
/// closed it (MainWindow::useAppDefaults(), setPlaylistVisible()).
const char kPlaylistOpenKey[] = "view/playlistOpen";
/// The owner chose "keep my size": no automatic Fit until the person turns it on.
constexpr bool kAutoFitByDefault = false;
constexpr int kMinWidth = 200;   // the window's smallest size
constexpr int kMinHeight = 150;

QStringList localPaths(const QMimeData *mime)
{
    QStringList paths;
    if (!mime || !mime->hasUrls())
        return paths;
    for (const QUrl &url : mime->urls()) {
        if (url.isLocalFile())
            paths.append(QFileInfo(url.toLocalFile()).absoluteFilePath());
    }
    return paths;
}

// A few files (no folder) are added at once, as a folder is read in the
// background. They are looked at on the disk first (is one a folder after
// all? what does a CUE sheet give?): well under a millisecond on a local
// disk, but on a network drive a round trip to the server or more, and
// seconds while a NAS wakes its disks. So the look runs on a thread of its
// own (FolderScan::look()), and the window waits this long for it at most:
// then it goes on, and the files join the list when the answer comes
// (MainWindow::classify()).
constexpr qsizetype kQuickItems = 64;
constexpr int kLookWaitMs = 100;

// File names compare as the system's file names do.
#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif

// A path as the list keeps it: no file URL, '/' between folders, no "..".
QString listPath(const QString &item)
{
    const QUrl url(item);
    return QDir::cleanPath(QDir::fromNativeSeparators(url.isLocalFile() ? url.toLocalFile() : item));
}

// The same, as a key that is equal for names the system takes as one file.
QString listedKey(const QString &item)
{
    const QString path = listPath(item);
    return kPathCase == Qt::CaseInsensitive ? path.toCaseFolded() : path;
}

// How long closing the window waits for folder reads and looks to end
// (~MainWindow). A stopped one ends at its next entry, in a few ms on a
// healthy drive; this is a moment more, so the close stays well under a
// second when a drive doesn't answer.
constexpr int kScanCloseWaitMs = 250;

// How many of the files a folder being read added last are kept track of.
constexpr size_t kRecentFiles = 256;

// Where a folder still being read puts its next files: right after the
// newest file it added that is still there (files dragged away from the
// rest of it are dropped from `recent`). So a file of it that is dragged
// elsewhere or deleted while it is read doesn't take the rest of the folder
// with it. None (invalid) if none of them is left.
QPersistentModelIndex placeAfter(const std::deque<QPersistentModelIndex> &recent)
{
    for (auto it = recent.crbegin(); it != recent.crend(); ++it) {
        if (it->isValid())
            return *it;
    }
    return {};
}

// Brings a window of the app that is open already (the player, when another
// copy hands it files; the Keyboard Shortcuts list, asked for again) to the
// front with the keyboard, on Windows, macOS and Linux alike, the way Qt has
// it done. Each step does a part that no other one does:
// - Out of the Dock or taskbar, if minimized: show() leaves a minimized
//   window there (on a Mac, a double-click on a title bar can minimize the
//   list too, by a system setting). Qt's Mac support deminiaturizes it.
// - raise(): to the top of the stack. On a Mac nothing else brings it
//   forward: Qt's Cocoa support orders the window front (NSWindow
//   orderFront:) and makes the app the active one, while activateWindow()
//   only makes it the key window (makeKeyWindow) wherever it stands, so a
//   list behind the player would take the keys and stay hidden. And on a
//   Mac a click on the player can put it in front of the list (Qt doesn't
//   tie the list to it as a child window); Windows and window managers such
//   as openbox keep a dialog in front of its own window. On Linux with no
//   window manager raise() is the only thing that stacks it either, which
//   tst_window's keyboardShortcutsListTakesTheKeys checks.
// - activateWindow(): the keyboard, so Return and Esc reach it.
// (From Qt 6.10's qcocoawindow.mm: raise(), requestActivateWindow(), and
// the panel a dialog becomes there, which moves to the Space in view, so
// it should come over the player in full screen too: unchecked on a Mac.)
void bringForward(QWidget *window)
{
    if (window->isMinimized())
        window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window->show();
    window->raise();
    window->activateWindow();
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , d(std::make_unique<Private>(this))
{
    d->setUp();
}

MainWindow::Private::Private(MainWindow *window)
    : q(window)
    , m_player(new MpvPlayer(MpvPlayer::Mode::Render, q))
    , m_playlist(new Playlist(q))
    , m_area(new QWidget(q))
    , m_video(new MpvVideoWidget(m_player, m_area))
    , m_empty(new EmptyState(m_area))
    , m_controls(new ControlBar(m_area))
    , m_panel(new PlaylistPanel(m_playlist, m_area))
    , m_dropZone(new DropZone(m_area))
    , m_hideTimer(new QTimer(q))
    , m_clickTimer(new QTimer(q))
    , m_pictureTimer(new QTimer(q))
    , m_idleTimer(new QTimer(q))
    , m_saveVolumeTimer(new QTimer(q))
    , m_fadeEffect(new QGraphicsOpacityEffect(m_controls))
    , m_fadeAnimation(new QPropertyAnimation(m_fadeEffect, "opacity", q))
{
}

void MainWindow::Private::setUp()
{
    // The screen stays on while a video plays, and sleeps as usual else.
    m_keepAwake = new KeepAwake(m_player, {}, q);
    // The keyboard's and headsets' media keys from anywhere, and the
    // system's panel of what plays (ui/MediaKeys.h). What plays is told
    // once per burst of changes, after the call that made them.
    m_mediaKeys = new MediaKeys(q, q);
    m_mediaKeysTimer = new QTimer(q);
    m_mediaKeysTimer->setSingleShot(true);
    m_mediaKeysTimer->setInterval(0);
    connect(m_mediaKeysTimer, &QTimer::timeout, q, [this] { updateMediaKeys(); });
    connect(m_mediaKeys, &MediaKeys::commandRequested, q, [this](mediakeys::Command command) {
        onMediaCommand(command);
    });
    connect(m_keepAwake, &KeepAwake::heldChanged, m_mediaKeysTimer, qOverload<>(&QTimer::start));
    q->setAcceptDrops(true);
    // The window carries the app's icon itself, so its dialogs show it (the
    // About box's picture is its window's icon). On Windows and Linux this
    // is the app-wide icon main.cpp sets anyway; on macOS main.cpp sets none
    // (it would replace the Dock's icon), and a window's own icon shows
    // nowhere else there: neither in the title bar, which shows one only
    // for a document, nor in the Dock, while the bundle has its icon.icns.
    if (QFile::exists(QStringLiteral(":/icons/app.png")))
        q->setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));

    // --- layers: video at the bottom, then the hint, controls, playlist ----
    m_area->setObjectName(QStringLiteral("centralWidget"));
    q->setCentralWidget(m_area);
    // The keyboard's resting place: the window's keys all work from here,
    // and a screen reader names it. Tab goes on to the controls, and round
    // to here again (no ring: the whole picture is it).
    m_area->setAccessibleName(tr("Video"));
    m_area->setFocusPolicy(Qt::TabFocus);
    m_empty->raise();
    m_controls->raise();
    m_dropZone->raise();
    m_panel->raise();
    m_panel->hide();
    m_area->installEventFilter(q);   // lays the overlays out on resize
    m_video->installEventFilter(q);  // clicks on the picture
    m_empty->installEventFilter(q);
    // Mouse movement anywhere in the window brings the controls back.
    for (QWidget *w : {static_cast<QWidget *>(m_area), static_cast<QWidget *>(m_video),
                       static_cast<QWidget *>(m_empty)})
        w->setMouseTracking(true);
    qApp->installEventFilter(q);

    m_fadeEffect->setOpacity(1.0);
    m_controls->setGraphicsEffect(m_fadeEffect);
    connect(m_fadeAnimation, &QPropertyAnimation::finished, q, [this] {
        if (!m_controlsShown)
            m_controls->hide();
    });
    m_hideTimer->setSingleShot(true);
    m_seekSettleTimer = new QTimer(q);
    m_seekSettleTimer->setSingleShot(true);
    m_seekSettleTimer->setInterval(kSeekSettleMs);
    connect(m_seekSettleTimer, &QTimer::timeout, q, [this] {
        if (!m_player->isIdle())
            m_player->finishSeek();
    });
    connect(m_hideTimer, &QTimer::timeout, q, [this] { hideControlsIfIdle(); });

    m_clickTimer->setSingleShot(true);
    m_clickTimer->setInterval(QApplication::doubleClickInterval());
    connect(m_clickTimer, &QTimer::timeout, q, &MainWindow::pictureClicked);

    // A video file reports its picture a moment after it starts; wait that
    // long before showing the "audio only" screen, so it doesn't flash.
    // (And, however long it takes, until mpv has said whether the file has
    // a picture: updatePictureState().)
    m_pictureTimer->setObjectName(QStringLiteral("PictureWait"));
    m_pictureTimer->setSingleShot(true);
    m_pictureTimer->setInterval(600);
    connect(m_pictureTimer, &QTimer::timeout, q, [this] { updatePictureState(); });

    // Fit pressed just after V: the new picture's size comes once mpv has
    // drawn it (a moment for an 8K VR video, longer on a busy computer), and
    // a Fit to the size before would leave bars. It waits for the size, or
    // goes with the size known after a few seconds (a view as large as the
    // picture stored, or a computer far behind).
    m_vrSizeWait = new QTimer(q);
    m_vrSizeWait->setObjectName(QStringLiteral("VrSizeWait"));
    m_vrSizeWait->setSingleShot(true);
    m_vrSizeWait->setInterval(3000);
    const auto fitAfterVrSize = [this] {
        m_vrSizeWait->stop();
        if (std::exchange(m_fitAfterVrSize, false) && m_player->loadSerial() == m_vrSizeLoad)
            fitWindowToVideo();
    };
    connect(m_vrSizeWait, &QTimer::timeout, q, fitAfterVrSize);
    connect(m_player, &MpvPlayer::videoSizeChanged, q, [this, fitAfterVrSize] {
        if (m_vrSizeWait->isActive())
            fitAfterVrSize();
    });

    // A VR video that says so nowhere, found by its pictures: shown flat, as
    // one that says it opens. The window follows as for a file that opens:
    // fitted to the view if it was fitted to the frames (the automatic Fit).
    m_vrFinder = new VrFinder(m_player, q);
    connect(m_vrFinder, &VrFinder::found, q, [this](const vrview::Layout &layout) {
        if (!m_player->setVrView(true, layout))
            return;
        m_vrSizeLoad = m_player->loadSerial();
        m_vrSizeWait->start();
        if (m_actAutoFit->isChecked() && !q->isMaximized() && !q->isFullScreen() && !q->isMinimized()
            && !m_sizer->hasOpenedAgain())
            m_fitAfterVrSize = true;
    });
    // V was pressed, and how the file is stored had to be looked at first.
    connect(m_vrFinder, &VrFinder::answered, q, &MainWindow::toggleVrView);
    // V showed the film by a guess, as that look took too long (a large film
    // on a slow computer), and it has ended since.
    connect(m_vrFinder, &VrFinder::decided, q, [this](const vrview::Layout &layout, const QSize &frame) {
        correctVrView(layout, frame);
    });
    // V pressed before the file's picture showed.
    connect(m_player, &MpvPlayer::videoSizeSettled, q, [this] { toggleVrViewIfAsked(); });
    connect(m_player, &MpvPlayer::storedFrameSizeKnown, q, [this] { toggleVrViewIfAsked(); });

    m_saveVolumeTimer->setSingleShot(true);
    m_saveVolumeTimer->setInterval(400);
    connect(m_saveVolumeTimer, &QTimer::timeout, q, [this] { saveVolume(); });

    m_idleTimer->setSingleShot(true);
    m_idleTimer->setInterval(250);
    connect(m_idleTimer, &QTimer::timeout, q, [this] {
        if (!nothingLoaded())
            return;   // the next file is on its way
        m_videoTrack.reset();   // nothing loaded: the next file comes after no song
        m_controls->setPaused(true);
        m_controls->setDuration(0);
        m_controls->setPosition(0);
        updatePictureState();
        updateNavigation();
        updateTitle();
        updateNowPlaying();
        showControls();
    });

    createActions();

    // --- controls ---------------------------------------------------------
    // Never so narrow that play, previous and next can't all show.
    q->setMinimumSize(std::max(kMinWidth, m_controls->essentialWidth()), kMinHeight);
    connect(m_controls, &ControlBar::playPauseClicked, q, &MainWindow::togglePlayPause);
    connect(m_controls, &ControlBar::previousClicked, q, &MainWindow::playPrevious);
    connect(m_controls, &ControlBar::nextClicked, q, &MainWindow::playNext);
    connect(m_controls, &ControlBar::seekRequested, q, [this](double seconds, bool exact) {
        if (goToWhileStopped(seconds) || m_player->isIdle())
            return;
        const bool playAgain = playsOnFromTheEnd(seconds), meetsEnd = mayMeetTheEnd(seconds);
        m_resumedAt = 0.0;
        m_player->seekTo(seconds, exact);
        if (playAgain || meetsEnd)
            m_player->play();
        if (playAgain)
            playNewVersion(seconds);
    });
    connect(m_controls, &ControlBar::seekBarHeld, m_player, &MpvPlayer::setSeekBarHeld);
    connect(m_controls, &ControlBar::seekBarHeld, q, [this](bool held) {
        m_seekBarHeld = held;
        if (held || !std::exchange(m_newVersionWaits, false))
            return;
        // Let go: from there, once the bar has asked for that place. Not
        // where it was let go at the end again.
        QMetaObject::invokeMethod(q, [this] {
            if (m_player->position() < m_player->duration())
                playNewVersion(m_player->position());
        }, Qt::QueuedConnection);
    });
    // The wheel over the seek bar: Right or Left, a press a notch.
    connect(m_controls, &ControlBar::seekStepsRequested, q, [this](int steps) { seekBy(steps * kShortSeek); });
    connect(m_controls, &ControlBar::volumeRequested, q, &MainWindow::setVolumeLevel);
    connect(m_controls, &ControlBar::muteClicked, q, &MainWindow::toggleMute);
    connect(m_controls, &ControlBar::fitClicked, q, &MainWindow::fitWindowToVideo);
    connect(m_controls, &ControlBar::playlistClicked, q, &MainWindow::togglePlaylist);
    connect(m_controls, &ControlBar::fullscreenClicked, q, &MainWindow::toggleFullscreen);
    connect(m_controls, &ControlBar::attentionNeeded, q, &MainWindow::showControls);

    // Tab: the video first (where the window starts), then the Open buttons
    // of an empty window, the bar, and the playlist while it is open.
    // Hidden or disabled ones are passed over.
    access::setTabChain(QList<QWidget *>{m_area} + m_empty->tabOrder() + m_controls->tabOrder()
                        + m_panel->tabOrder());
    // The keyboard rests on the video from the start, and comes back here
    // whenever the window does. Without a resting place Qt gives a window
    // that becomes active the first control Tab could reach, and on a Mac
    // with its default keyboard setting that is the open playlist alone:
    // after an app switch or a closed dialog, Up, Down and Return would
    // move in the list instead of setting the volume and going fullscreen.
    m_area->setFocus(Qt::OtherFocusReason);

    // --- playlist panel ---------------------------------------------------
    connect(m_panel, &PlaylistPanel::playRequested, q, &MainWindow::playRow);
    connect(m_panel, &PlaylistPanel::addRequested, q, &MainWindow::showAddDialog);
    connect(m_panel, &PlaylistPanel::addFolderRequested, q, &MainWindow::showAddFolderDialog);
    connect(m_panel, &PlaylistPanel::clearRequested, q, &MainWindow::clearPlaylist);
    connect(m_controls, &ControlBar::undoClicked, q, &MainWindow::undoLast);
    // The bar's timer alone ends the offer, so the button and Ctrl+Z go
    // together: two timers of the same length can end a few hundred ms
    // apart (Qt lets a timer this long fire up to 5 % early or late).
    // (Ctrl+Z still undoes a Fit while the window keeps its size: the menu's
    // Undo Fit does too.)
    connect(m_controls, &ControlBar::undoExpired, q, [this] {
        m_cleared = {};
        m_fitUndoOffered = false;
        updateUndo();
    });
    connect(m_panel, &PlaylistPanel::closeRequested, q, [this] { q->setPlaylistVisible(false); });
    connect(m_panel, &PlaylistPanel::removeRequested, m_playlist, &Playlist::remove);
    // Handled on the next turn of the loop: the file manager that started
    // the drag waits for the drop to return, so read the folders afterwards.
    // The row is kept as the entry it was dropped before, taken now: files
    // of a folder still being read can be added above it in that moment.
    connect(m_panel, &PlaylistPanel::droppedFromAnotherApp, q, [this] { takeKeyboardAfterDrop(); });
    connect(m_panel, &PlaylistPanel::pathsDropped, q, [this](const QStringList &paths, int row) {
        const bool atEnd = row < 0 || row >= m_playlist->count();
        const QPersistentModelIndex before = atEnd ? QPersistentModelIndex() : QPersistentModelIndex(m_playlist->index(row));
        QMetaObject::invokeMethod(q, [this, paths, row, atEnd, before] {
            // At the end stays at the end. If the entry was removed
            // meanwhile, the same row number, as dropped.
            const int at = atEnd ? -1 : before.isValid() ? before.row() : std::min(row, m_playlist->count());
            addPaths(paths, false, at, false, FolderScan::Order::AsDrop, true);
        }, Qt::QueuedConnection);
    });
    connect(m_playlist, &Playlist::currentRemoved, q, [this] { onCurrentRemoved(); });
    connect(m_playlist, &Playlist::rowsAboutToMove, q, [this](const QList<int> &rows) { onRowsAboutToMove(rows); });
    connect(m_playlist, &Playlist::filesChanged, q, [this] { updateNavigation(); });
    connect(m_playlist, &Playlist::currentIndexChanged, q, [this] { updateNavigation(); });
    connect(m_playlist, &Playlist::filesChanged, q, [this] { updateNowPlaying(); });
    connect(m_playlist, &Playlist::currentIndexChanged, q, [this] { updateNowPlaying(); });
    // With nothing loaded, the screen says what the list holds: the start
    // screen once it is empty, else the file that couldn't be played. A list
    // cleared, or brought back by Undo, while mpv is idle already changes
    // that with no word from mpv. Once per burst of changes, and after the
    // call that made them, so a file asked for in the same call is on its
    // way by then and nothing flashes up while it starts. (A row picked,
    // Next or Play starts a file; Undo's choice of row comes in the same
    // call as its files.)
    m_listChangedTimer = new QTimer(q);
    m_listChangedTimer->setSingleShot(true);
    m_listChangedTimer->setInterval(0);
    connect(m_listChangedTimer, &QTimer::timeout, q, [this] {
        // The file being downloaded went with the list it was in.
        if (m_download && m_playlist->current() != m_download->path()) {
            endDownloadWait();
            m_loadPending = false;
            settleIfIdle();
        }
        // So too the file whose disk is waited for.
        if (m_stopped.waiting && m_playlist->current() != m_stopped.path) {
            if (m_stopped.ended)
                m_loadPending = false;
            endStoppedWait();
            settleIfIdle();
        }
        if (nothingLoaded())
            updatePictureState();
    });
    connect(m_playlist, &Playlist::filesChanged, m_listChangedTimer, qOverload<>(&QTimer::start));

    // --- empty screen -----------------------------------------------------
    connect(m_empty, &EmptyState::openFilesClicked, q, &MainWindow::showOpenDialog);
    connect(m_empty, &EmptyState::openFolderClicked, q, &MainWindow::showOpenFolderDialog);

    // --- player -----------------------------------------------------------
    connect(m_player, &MpvPlayer::pausedChanged, q, [this] {
        showPaused();
        showControls();
    });
    // What the system's media panel shows: the file, playing or paused,
    // its length, and a seek's jump.
    for (const auto signal : {&MpvPlayer::pausedChanged, &MpvPlayer::idleChanged})
        connect(m_player, signal, m_mediaKeysTimer, qOverload<>(&QTimer::start));
    connect(m_player, &MpvPlayer::durationChanged, m_mediaKeysTimer, qOverload<>(&QTimer::start));
    connect(m_player, &MpvPlayer::seekingChanged, m_mediaKeysTimer, qOverload<>(&QTimer::start));
    // Each tick of the clock too: MediaKeys passes on only a jump (a seek),
    // as the panel runs its own clock.
    connect(m_player, &MpvPlayer::positionChanged, m_mediaKeysTimer, qOverload<>(&QTimer::start));
    connect(m_player, &MpvPlayer::idleChanged, q, [this](bool idle) {
        if (idle) {
            // Between two files of the playlist mpv may go idle for a
            // moment; only treat it as "stopped" if it stays that way.
            m_idleTimer->start();
            return;
        }
        // Not idle is not loaded: mpv leaves its idle state as soon as it
        // starts on a file, and opening it can take a second and more (a
        // slow network drive), while its currentFile() is still the last
        // file that loaded. The file asked for is on its way until it loads
        // or ends (onFileLoaded(), onEndOfFile()).
        m_idleTimer->stop();
        m_pictureTimer->start();
        showPaused();
        updatePictureState();
        updateNavigation();
        updateTitle();
        updateNowPlaying();
        showControls();
    });
    connect(m_player, &MpvPlayer::durationChanged, q, [this](double seconds) {
        if (!keepsStoppedPlace())
            m_controls->setDuration(seconds);
    });
    connect(m_player, &MpvPlayer::durationChanged, q, &MainWindow::startOverIfPastTheEnd);
    connect(m_player, &MpvPlayer::videoTrackKnown, q, [this] {
        // Of the file loaded, not of one before the file now asked for.
        if (m_loadPending || m_player->isStarting())
            return;
        m_videoTrack = m_player->videoTrack();
        updatePictureState();
    });
    connect(m_player, &MpvPlayer::positionChanged, q, [this](double seconds) {
        // The bar keeps the place of a film whose disk stopped. mpv's is of no
        // use then: it may have let go of the file, and holding the last of
        // the list, it goes to the file's end after a skip that found nothing
        // to show (seek_to_last_frame() in its player/playloop.c).
        if (keepsStoppedPlace())
            return;
        // Opened again, it plays on: a stop from now on is another. (Not told
        // by a time from before it was: a film held where its disk stopped
        // may stand at its end for mpv.
        // Nor by the picture it shows first, which may start past that place and
        // stand for long: ending there again, it is the same stop.)
        if (m_stopped.reopened && m_stopped.loaded.isValid() && seconds > m_stopped.at + kSameStopSeconds
            && !ReadStops::of(m_player)->skipOpen())
            m_stopped = {};
        // Whether it waits at its end first: the time then reads as all of
        // the length, from the first report there on (ControlBar::setAtEnd()).
        m_controls->setAtEnd(heldAtEnd());
        m_controls->setPosition(seconds);
    });
    // Each change of what heldAtEnd() reads that comes with no new place.
    const auto showEnd = [this] { m_controls->setAtEnd(heldAtEnd()); };
    connect(m_player, &MpvPlayer::reachedEnd, q, showEnd);
    connect(m_player, &MpvPlayer::pausedChanged, q, showEnd);
    connect(m_player, &MpvPlayer::idleChanged, q, showEnd);
    connect(m_player, &MpvPlayer::fileLoaded, q, showEnd);
    connect(m_player, &MpvPlayer::seekingChanged, q, [this] {
        m_controls->setSeekable(m_player->canSeek(), m_player->clockRuns());
    });
    // The bar and the menu's Mute show what was last asked of mpv: the
    // window sets them as it asks (setVolumeLevel(), toggleMute()). mpv's
    // report of an earlier ask, read after a quicker press, would put that
    // back for a moment (the second look at #476: M, then at once Ctrl+Up,
    // said "Muted" again while the sound came back); its report of the last
    // one, or of a change asked of the player directly, still counts.
    connect(m_player, &MpvPlayer::volumeChanged, q, [this](double volume) {
        if (std::abs(volume - m_player->volumeAsked()) < 0.001)
            m_controls->setVolume(volume);
    });
    connect(m_player, &MpvPlayer::mutedChanged, q, [this](bool muted) {
        if (muted == m_player->isMuteAsked()) {
            m_controls->setMuted(muted);
            m_actMute->setChecked(muted);
        }
    });
    connect(m_player, &MpvPlayer::videoSizeChanged, q, [this] { updatePictureState(); });
    connect(m_player, &MpvPlayer::storedFrameSizeKnown, q, [this] { noteVrChoice(); });
    connect(m_player, &MpvPlayer::vrViewChanged, q, [this](bool on) {
        m_actVrView->setChecked(on);
        for (QAction *turn : std::as_const(m_vrTurnActions))
            turn->setEnabled(on);
        // On by itself as a VR file opens (asked for: toggleVrView()).
        m_controls->endMessage(std::exchange(m_vrMessage, QString()));
        if (on)
            sayVrViewOn(SayWhen::AfterFailure);
        updateNowPlaying();
    });
    // A file found to have no picture, often with no change of size (sound
    // after sound): its card shows then (updatePictureState()).
    connect(m_player, &MpvPlayer::videoSizeSettled, q, [this] { updatePictureState(); });
    connect(m_player, &MpvPlayer::audioDeviceFailed, q, [this] {
        m_controls->showMessage(tr("No sound: the audio device could not be opened"), ControlBar::kMessageMs, QString(),
                                QString(), SayWhen::AfterFailure);
    });
    connect(m_player, &MpvPlayer::soundUndecodable, q, [this](const QString &path) {
        const QString name = QFileInfo(path).fileName();
        const QString shown = name.isEmpty() ? path : name;
        sayOfFilm(SayWhen::AfterFailure, tr("No sound: this player can't decode the sound of %1").arg(shown),
                  ControlBar::kMessageMs, shown);
    });
    connect(m_player, &MpvPlayer::fileLoaded, q, [this](const QString &path) { onFileLoaded(path); });
    connect(m_player, &MpvPlayer::endOfFile, q, [this](MpvPlayer::EndReason reason, const QString &path) {
        onEndOfFile(reason, path);
    });
    connect(m_player, &MpvPlayer::positionChanged, q, [this](double seconds) { onPlayedSince(seconds); });
    connect(m_player, &MpvPlayer::reachedEnd, q, [this] { onReachedEnd(); });
    connect(m_player, &MpvPlayer::loadFailed, q, [this](const QString &path, const QString &message) {
        onLoadFailed(path, message);
    });
    connect(m_player, &MpvPlayer::fileIncomplete, q, [this](const QString &path) { onFileIncomplete(path); });
    connect(DiskHangs::of(m_player), &DiskHangs::hangs, q, [this](const QString &path, double at, bool opened) {
        onDiskHangs(path, at, opened);
    });
    connect(DiskHangs::of(m_player), &DiskHangs::hangOver, q, [this] {
        endHangMessage();
        // Shown in place of this note, which holds again.
        if (m_player->isWaitingForDownload() && m_player->currentFile() == m_playlist->current())
            onWaitingForDownload(true, m_player->isWaitingForDownloadEnd());
    });
    m_openWaitTimer = new QTimer(q);
    connect(m_openWaitTimer, &QTimer::timeout, q, [this] { sayWaitingToOpen(); });
    connect(ReadStops::of(m_player), &ReadStops::stopped, q, [this](const QString &path, double at, qint64 readTo) {
        onReadStopped(path, at, readTo);
    });
    m_stoppedTimer = new QTimer(q);
    connect(m_stoppedTimer, &QTimer::timeout, q, [this] { tryStoppedDisk(); });
    connect(m_player, &MpvPlayer::waitingForDownloadChanged, q, [this](bool waiting, bool atEnd) {
        onWaitingForDownload(waiting, atEnd);
    });
    connect(m_player, &MpvPlayer::logMessage, q, [](const QString &level, const QString &text) {
        if (level == QLatin1String("error") || level == QLatin1String("fatal") || level == QLatin1String("warn"))
            qWarning("mpv %s: %s", qPrintable(level), qPrintable(text));
        else
            qInfo("mpv %s: %s", qPrintable(level), qPrintable(text));
    });
    showPaused();

    // Files opened before the video surface was ready: each open as it
    // came, the first in place of the list if it was to replace it.
    const auto addPending = [this] {
        const std::vector<PendingOpen> pending = std::exchange(m_pending, {});
        bool replace = m_pendingReplace;
        for (const PendingOpen &open : pending) {
            addPaths(open.paths, replace, -1, false, open.order);
            replace = false;
        }
    };
    connect(m_video, &MpvVideoWidget::ready, q, [this, addPending] {
        // A picture after all, once the widget had said there would be none
        // (Qt started OpenGL on a later try, or mpv took a new context):
        // video back on, for the file playing now too, and the card's "can't
        // be shown" goes. Without this, sound alone played until a restart.
        if (!m_noVideoReason.isEmpty()) {
            m_player->setVideoOn(true);
            m_noVideoReason.clear();
            updatePictureState();
        }
        addPending();
    });
    connect(m_video, &MpvVideoWidget::failed, q, [this, addPending](const QString &reason) {
        // Without OpenGL there is no picture, but sound can still play.
        m_player->setVideoOn(false);
        m_noVideoReason = tr("Video can't be shown on this computer (%1). Sound still plays.").arg(reason);
        m_controls->showMessage(tr("Video can't be shown: %1").arg(reason));
        updatePictureState();
        addPending();
    });

    // The volume the user last chose.
    const double volume = std::clamp(QSettings().value(QLatin1String(kVolumeKey), 100.0).toDouble(), 0.0, 100.0);
    m_volume = volume;
    m_comebackVolume = volume > 0 ? volume : kComebackDefault;
    m_player->setVolume(volume);
    m_controls->setVolume(volume);
    // And muted, if it was when the app last closed.
    if (QSettings().value(QLatin1String(kMutedKey), false).toBool()) {
        m_player->setMuted(true);
        m_controls->setMuted(true);
        m_actMute->setChecked(true);
    }

    // The size and place the window had last time (the default size on the
    // first start). This window never resizes itself when a file loads; only
    // the Fit button does (WindowSizer, docs/sizing.md).
    // The sizer measures what is around the video widget: the open playlist
    // beside it counts (setSidePanel()).
    m_sizer = new WindowSizer(q, m_video, m_player);
    // A Fit by the button can be undone: the first-use walk of 14 December
    // pressed Fit on a phone video and found no way back to the window it
    // had set on half the screen. Offered as the cleared playlist is, and
    // in the menu (Undo Fit) while the window keeps the fitted size.
    // A playlist cleared just before stays: Undo after the Fit's offers it
    // again, for the rest of its own time (endFitUndoOffer()).
    connect(m_sizer, &WindowSizer::fittedByButton, q, [this] {
        m_fitUndoOffered = true;   // the newest offer: the bar shows one
        m_controls->showUndo(tr("Window fitted to the video"));
        updateUndo();
    });
    connect(m_sizer, &WindowSizer::canUndoFitChanged, q, [this](bool can) {
        if (!can && m_fitUndoOffered) {
            // Resized or moved since: the person's own size now.
            endFitUndoOffer();
        }
        updateUndo();
    });
    m_sizer->setSidePanel(panelOpen() ? kPanelWidth : 0);
    m_sizer->restore();
    updatePictureState();
    updateNavigation();
    updateTitle();
    layoutOverlays();
}

MainWindow::~MainWindow()
{
    // The screen may sleep again at once, before the waits below.
    d->m_keepAwake->shutDown();
    // A folder being read stops between two entries: let its thread end
    // before the app's own objects go. Not longer than this: a look stuck
    // on a share whose server went silent would hold the close for as long
    // as the share client waits (20 s and more), and the threads need
    // nothing of the window's (the app's end doesn't wait for them either:
    // main.cpp).
    d->stopScans();
    FolderScan::waitForAllThreads(kScanCloseWaitMs);
    if (d->m_saveVolumeTimer->isActive())
        d->saveVolume();
    d->m_sizer->flush();
    qApp->removeEventFilter(this);
    // A window of the player's still open (the list of keys, the About box)
    // goes after this, with the other children, and the focus with it: not
    // to updateWindowItems(), whose actions may be gone by then.
    disconnect(qApp, &QGuiApplication::focusWindowChanged, this, nullptr);
    // So does a seek bar that is still held: hidden with the window, it lets
    // go, and asks for its seek (SeekSlider::hideEvent()).
    disconnect(d->m_controls, nullptr, this, nullptr);
    // The render context must be freed before the mpv core is destroyed:
    // delete the video widget now, before the player (a child QObject).
    delete d->m_video;
    d->m_video = nullptr;
}

// What the window hands on to its private part.
MpvPlayer *MainWindow::player() const { return d->m_player; }
Playlist *MainWindow::playlist() const { return d->m_playlist; }
ControlBar *MainWindow::controls() const { return d->m_controls; }
PlaylistPanel *MainWindow::playlistPanel() const { return d->m_panel; }
WindowSizer *MainWindow::sizer() const { return d->m_sizer; }
KeepAwake *MainWindow::keepAwake() const { return d->m_keepAwake; }
MediaKeys *MainWindow::mediaKeys() const { return d->m_mediaKeys; }
DropZone *MainWindow::dropZone() const { return d->m_dropZone; }
void MainWindow::setExitOnEnd(bool on) { d->m_exitOnEnd = on; }
void MainWindow::setFillFromFolder(bool on) { d->m_fillFromFolder = on; }
void MainWindow::setBiggestFirst(bool on) { d->m_biggestFirst = on; }
bool MainWindow::controlsShown() const { return d->m_controlsShown; }
bool MainWindow::isReadingFolders() const { return d->isReadingFolders(); }
void MainWindow::togglePlayPause() { d->togglePlayPause(); }
void MainWindow::playPrevious() { d->playPrevious(); }
void MainWindow::playPreviousItem() { d->playPreviousItem(); }
void MainWindow::playFromStart() { d->playFromStart(); }
void MainWindow::playNewVersion(double from) { d->playNewVersion(from); }
void MainWindow::startOverIfPastTheEnd(double length) { d->startOverIfPastTheEnd(length); }
void MainWindow::seekBy(double seconds) { d->seekBy(seconds); }
void MainWindow::setVolumeLevel(double volume) { d->setVolumeLevel(volume); }
void MainWindow::toggleMute() { d->toggleMute(); }
void MainWindow::fitWindowToVideo() { d->fitWindowToVideo(); }
void MainWindow::toggleVrView() { d->toggleVrView(); }
void MainWindow::dragVrView(const QMouseEvent *event) { d->dragVrView(event); }
void MainWindow::showControls() { d->showControls(); }
void MainWindow::clearPlaylist() { d->clearPlaylist(); }
void MainWindow::undoClear() { d->undoClear(); }

// ---------------------------------------------------------------------------
// Commands

void MainWindow::Private::createActions()
{
    const auto make = [this](const QString &text, auto slot, const QList<QKeySequence> &keys = {}) {
        auto *action = new QAction(text, q);
        action->setShortcuts(keys);
        // macOS hides keys in right-click menus unless asked.
        action->setShortcutVisibleInContextMenu(true);
        connect(action, &QAction::triggered, q, slot);
        // Shortcuts only fire for actions that belong to a visible widget;
        // adding each to the window keeps them working with no menu bar and
        // in full screen.
        q->addAction(action);
        return action;
    };

    QAction *open = make(tr("&Open Files…"), &MainWindow::showOpenDialog, {QKeySequence::Open});
    QAction *openFolder = make(tr("Open &Folder…"), &MainWindow::showOpenFolderDialog,
                               {QKeySequence(QStringLiteral("Ctrl+Shift+O"))});
    QAction *add = make(tr("&Add to Playlist…"), &MainWindow::showAddDialog);
    // A second folder into the list: Open Folder replaces the list, and the
    // first-use walk of 14 December found no way to add one but a drag.
    QAction *addFolder = make(tr("Add Folder to &Playlist…"), &MainWindow::showAddFolderDialog);
    // Qt's standard Quit key is Cmd+Q on a Mac but none at all on Windows,
    // so name Ctrl+Q there (and on Linux) explicitly.
    QAction *quit = make(tr("&Quit"), [] { QApplication::quit(); },
#ifdef Q_OS_MACOS
                         {QKeySequence::Quit});
#else
                         {QKeySequence(Qt::CTRL | Qt::Key_Q)});
#endif
    quit->setMenuRole(QAction::QuitRole);
    m_fileActions = {open, openFolder, add, addFolder, nullptr, quit};

    // The keyboard's own media keys (a laptop's Fn row, a media keyboard,
    // a headset's button) do the same as Space, N and B while the window
    // has the keys. Windows hands them to the window in front; a Mac keeps
    // them for its own Now Playing, so there they never arrive.
    QAction *playPause = make(tr("Play/Pause"), &MainWindow::togglePlayPause,
                              {Qt::Key_Space, Qt::Key_MediaTogglePlayPause});
    m_actPlayPause = playPause;
    // Some keyboards and headsets send Play and Pause apart: each does only
    // what it says. They set the state rather than switch it: the paused
    // flag comes back from mpv a moment later, so a second press before
    // then (a double tap, a busy PC) would switch it back.
    m_actPlay = make(tr("Play"), [this] {
        if (keepsStoppedPlace())
            pauseWhileStopped(false);
        else if (nothingLoaded() || heldAtEnd())
            togglePlayPause();   // start the list, or the last file again
        else
            m_player->play();
    }, {Qt::Key_MediaPlay});
    m_actPause = make(tr("Pause"), [this] {
        if (m_stopped.waiting)
            pauseWhileStopped(true);
        else if (!nothingLoaded())
            m_player->pause();
    }, {Qt::Key_MediaPause});
    m_actPrevious = make(tr("Previous"), &MainWindow::playPrevious, {Qt::Key_B, Qt::Key_MediaPrevious});
    m_actNext = make(tr("Next"), &MainWindow::playNext, {Qt::Key_N, Qt::Key_Down, Qt::Key_MediaNext});
    QAction *previousItem = make(tr("Previous Item"), &MainWindow::playPreviousItem, {Qt::Key_Up});
    // How the list of keys names them (showKeyboardShortcuts): Previous and
    // Next alone would hide that Up and B do different things.
    m_actPrevious->setProperty("keysLabel", tr("Back to the start, or the previous file"));
    m_actNext->setProperty("keysLabel", tr("Next file"));
    previousItem->setProperty("keysLabel", tr("Previous file"));
    // Holding the key down must not race through the list.
    m_actNext->setAutoRepeat(false);
    previousItem->setAutoRepeat(false);
    QAction *back = make(tr("Back 5 Seconds"), [this] { seekBy(-kShortSeek); }, {Qt::Key_Left});
    QAction *forward = make(tr("Forward 5 Seconds"), [this] { seekBy(kShortSeek); }, {Qt::Key_Right});
    QAction *backLong = make(tr("Back 30 Seconds"), [this] { seekBy(-kLongSeek); },
                             {QKeySequence(Qt::SHIFT | Qt::Key_Left)});
    QAction *forwardLong = make(tr("Forward 30 Seconds"), [this] { seekBy(kLongSeek); },
                                {QKeySequence(Qt::SHIFT | Qt::Key_Right)});
    QAction *volUp = make(tr("Volume Up"), [this] { q->changeVolume(kVolumeStep); },
                          {QKeySequence(Qt::CTRL | Qt::Key_Up)});
    QAction *volDown = make(tr("Volume Down"), [this] { q->changeVolume(-kVolumeStep); },
                            {QKeySequence(Qt::CTRL | Qt::Key_Down)});
    m_actMute = make(tr("Mute"), &MainWindow::toggleMute, {Qt::Key_M});
    m_actMute->setCheckable(true);
    m_actUndo = make(tr("Undo Clear Playlist"), &MainWindow::undoLast, {QKeySequence::Undo});
    m_actUndo->setProperty("keysLabel", tr("Undo Clear Playlist or Fit"));
    m_actUndo->setEnabled(false);
    m_playbackActions = {playPause, m_actPrevious, m_actNext, nullptr, back, forward, backLong,
                         forwardLong, nullptr, volUp, volDown, m_actMute};
    // A media key of the window's own acts through MediaKeys (eventFilter(),
    // QEvent::Shortcut, as the app's event filter sees it): the system may
    // pass the same press on too, and it counts once.

    // F is full screen, as in most players; Fit has W ("window"), which no
    // common player or system uses. F11 and Alt+Enter are Windows' usual
    // full-screen keys, Ctrl+Cmd+F the Mac's (Qt::META is the Control key
    // there). The first key of each is the one menus and tooltips show.
    m_actFit = make(tr("Fit Window to Video"), &MainWindow::fitWindowToVideo, {Qt::Key_W});
    m_actUndoFit = make(tr("Undo Fit"), &MainWindow::undoFit);
    m_actUndoFit->setEnabled(false);
    m_actAutoFit = make(tr("Fit Every Video Automatically"), &MainWindow::setAutoFit);
    m_actAutoFit->setCheckable(true);
    // V: a VR video as one eye's flat view, or as stored (docs/vr.md). On by
    // itself for a file that says it is VR; checked while it is on.
    m_actVrView = make(tr("Flat VR View"), &MainWindow::toggleVrView, {Qt::Key_V});
    m_actVrView->setCheckable(true);
    m_actVrView->setEnabled(false);
    m_actVrView->setAutoRepeat(false);
    m_actVrView->setProperty("keysLabel", tr("VR video: flat view, or as stored"));
    // J, L, I and K turn the flat view left, right, up and down, a step a
    // press, to see the rest of a VR picture (the arrow keys seek and
    // change the file); only while it is on. One row in the list of keys.
    const auto turn = [this](double right, double up) {
        return [this, right, up] { q->turnVrView(right, up); };
    };
    const double step = vrview::kTurnDegrees;
    m_vrTurnActions = {make(tr("Look Left"), turn(-step, 0), {Qt::Key_J}),
                       make(tr("Look Right"), turn(step, 0), {Qt::Key_L}),
                       make(tr("Look Up"), turn(0, step), {Qt::Key_I}),
                       make(tr("Look Down"), turn(0, -step), {Qt::Key_K})};
    for (QAction *a : std::as_const(m_vrTurnActions)) {
        a->setEnabled(false);
        // A press a step: each takes mpv a moment to draw (docs/vr.md).
        a->setAutoRepeat(false);
        a->setProperty("keysLabel", tr("Flat VR view: look left, right, up, down"));
    }
    m_actFullscreen = make(tr("Fullscreen"), &MainWindow::toggleFullscreen,
                           {Qt::Key_F, Qt::Key_F11, Qt::Key_Return, Qt::Key_Enter,
#ifdef Q_OS_MACOS
                            QKeySequence(Qt::META | Qt::CTRL | Qt::Key_F),
#else
                            QKeySequence(Qt::ALT | Qt::Key_Return), QKeySequence(Qt::ALT | Qt::Key_Enter),
#endif
                           });
    m_actFullscreen->setCheckable(true);
    m_actPlaylist = make(tr("Show Playlist"), &MainWindow::togglePlaylist, {Qt::Key_P});
    m_actPlaylist->setCheckable(true);
    make(tr("Leave Fullscreen"), &MainWindow::leaveFullscreen, {Qt::Key_Escape});
    m_viewActions = {m_actFit, m_actUndoFit, m_actAutoFit, m_actVrView, m_actFullscreen, m_actPlaylist};

    m_actAbout = make(tr("&About Video Player"), [this] {
        QMessageBox::about(q, tr("About Video Player"),
                           tr("<b>Video Player</b> %1<br>Plays video and audio files with "
                              "<a href=\"https://mpv.io\">libmpv</a> and Qt %2.<br><br>"
                              "Built on free software under the GNU GPL, the GNU LGPL and other "
                              "licences: see %3.")
                               .arg(QApplication::applicationVersion(), QString::fromLatin1(qVersion()),
#ifdef Q_OS_MACOS
                                    tr("Help &gt; Third-Party Notices")
#else
                                    tr("Third-Party Notices in the right-click menu")
#endif
                                    ));
    });
    m_actAbout->setMenuRole(QAction::AboutRole);
    m_actNotices = make(tr("Third-Party &Notices…"), [this] { Notices::show(q); });
    // NoRole keeps it in the Help menu on macOS, where Qt otherwise guesses
    // from the text whether an item belongs in the application menu.
    m_actNotices->setMenuRole(QAction::NoRole);
    // The keys were in no window of the player but a Mac's menu bar: the
    // first-use walk of 11 December pressed Up for louder and got the next
    // file, and found no list that says Up and Down change the file and
    // Ctrl+Up and Ctrl+Down the volume.
    m_actKeys = make(tr("&Keyboard Shortcuts"), &MainWindow::showKeyboardShortcuts,
                     {QKeySequence::HelpContents});
    m_actKeys->setMenuRole(QAction::NoRole);

    // The Mac's own window commands (Apple's menu conventions): Close Window
    // (Cmd+W) in the File menu, as a window's close button does, and
    // Minimize (Cmd+M) in a Window menu, as the yellow button does. Qt::CTRL
    // is the Command key there. Made on every system for the tests, but only
    // the Mac's menu bar has them: elsewhere Ctrl+W and Ctrl+M stay free.
    // Both act on the window in front, as on any Mac: with the About box in
    // front (it doesn't block the player on a Mac), Cmd+W closes the box, not
    // the player, and Cmd+M minimizes only a window that can be minimized
    // (the box can't), never the player behind it. The player itself isn't
    // minimized in full screen, where macOS offers no minimising either.
    m_actCloseWindow = new QAction(tr("Close Window"), q);
    m_actCloseWindow->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_W));
    m_actCloseWindow->setMenuRole(QAction::NoRole);
    connect(m_actCloseWindow, &QAction::triggered, q, [this] {
        if (QWidget *front = windowInFront())
            front->close();
    });
    m_actMinimize = new QAction(tr("Minimize"), q);
    m_actMinimize->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    m_actMinimize->setMenuRole(QAction::NoRole);
    connect(m_actMinimize, &QAction::triggered, q, [this] {
        QWidget *front = windowInFront();
        if (canMinimize(front))
            front->showMinimized();
    });
    // Like any Mac app, both are grey when there is nothing in front for
    // them to act on: with the player minimized (in the Dock), Close Window
    // must not quit it mid-film. Minimize is grey, too, where it can't act
    // (full screen, or the About box in front). Qt leaves a main window's
    // menu items enabled while another window is key, so the state follows
    // the window in front: its change, and the player's own minimizing,
    // full screen and restoring (changeEvent). The items are in no menu
    // elsewhere, so Windows' and Linux's menus don't change.
    connect(qApp, &QGuiApplication::focusWindowChanged, q, [this] { updateWindowItems(); });
    updateWindowItems();

#ifdef Q_OS_MACOS
    // macOS keeps its global menu bar: it costs no room in the window.
    // Their keys work in full screen too, with the menu bar hidden.
    q->addAction(m_actCloseWindow);
    q->addAction(m_actMinimize);
    q->fillMenuBar(q->menuBar());
    // The Keyboard Shortcuts item shows Cmd+?, but macOS answers that key
    // with its own Help search (HelpKey.h).
    helpkey::takeCommandQuestionMark(q, [this] { m_actKeys->trigger(); });
#endif
}

void MainWindow::showKeyboardShortcuts()
{
    if (d->m_keysBox) {
        // Open already, maybe behind the player or minimized: the same list
        // comes to the front.
        bringForward(d->m_keysBox);
        return;
    }
    // Media keys (a keyboard's own play and next keys) need no list.
    const auto isMediaKey = [](const QKeySequence &key) {
        switch (key[0].key()) {
        case Qt::Key_MediaTogglePlayPause:
        case Qt::Key_MediaPlay:
        case Qt::Key_MediaPause:
        case Qt::Key_MediaPrevious:
        case Qt::Key_MediaNext:
            return true;
        default:
            return false;
        }
    };
    QStringList rows;
    const auto row = [&rows](const QString &what, const QString &keys) {
        rows += QStringLiteral("<tr><td style=\"padding-right:18px\">%1</td><td><b>%2</b></td></tr>")
                    .arg(what.toHtmlEscaped(), keys.toHtmlEscaped());
    };
    // Every command of the window that has a key, in the order they were
    // made (open, play, seek, volume, view), Quit last.
    QList<QAction *> commands = actions();
    const QAction *quit = d->m_fileActions.last();
    commands.removeAll(const_cast<QAction *>(quit));
    commands.append(const_cast<QAction *>(quit));
    QString lastWhat;
    QStringList lastKeys;
    for (const QAction *action : std::as_const(commands)) {
        QStringList keys;
        for (const QKeySequence &key : action->shortcuts()) {
            if (!key.isEmpty() && !isMediaKey(key))
                keys.append(key.toString(QKeySequence::NativeText));
        }
        if (keys.isEmpty())
            continue;
        QString what = action->property("keysLabel").toString();
        if (what.isEmpty()) {
            what = action->text();
            what.remove(QLatin1Char('&'));
            what.remove(QChar(0x2026));   // "…"
        }
        // Commands one after another with the same words share a row
        // (the flat VR view's four turns).
        if (what == lastWhat) {
            lastKeys += keys;
            rows.removeLast();
        } else {
            lastWhat = what;
            lastKeys = keys;
        }
        row(what, lastKeys.join(QStringLiteral(", ")));
    }
    // What the mouse does over the video.
    row(tr("Click the video"), tr("Play/Pause"));
    row(tr("Double-click the video"), tr("Fullscreen"));
    row(tr("Drag the video"), tr("Flat VR view: look around"));
    // One row for the wheel: the list just fits a 1366x768 screen at 125 %
    // in one column, and two would be wider than it.
    row(tr("Mouse wheel"), tr("Volume; over the seek bar, back / forward 5 s"));
    // The playlist's own keys, while it has the keyboard (a click in it,
    // or Tab), from the table that drives them. Its heading row is marked,
    // so a column never ends on it.
    const QString heading = QStringLiteral("<tr><td colspan=\"2\" style=\"padding-top:8px\"><b>%1</b></td></tr>")
                                .arg(tr("In the playlist").toHtmlEscaped());
    rows += heading;
    for (const PlaylistView::KeyHelp &help : PlaylistView::keyHelp()) {
        QStringList keys;
        for (const QKeySequence &key : help.keys)
            keys.append(key.toString(QKeySequence::NativeText));
        row(help.what, keys.join(QStringLiteral(", ")));
    }

    auto *box = new QDialog(this);
    box->setObjectName(QStringLiteral("KeyboardShortcuts"));
    box->setWindowTitle(tr("Keyboard Shortcuts"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    // Not modal: the player goes on taking clicks and keys with the list open.
    box->setWindowModality(Qt::NonModal);
    auto *page = new QWidget;
    auto *columns = new QHBoxLayout(page);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(box->fontMetrics().height() * 2);
    auto *scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("KeyboardShortcutsScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, box, &QDialog::reject);
    // Return closes it, as it did when the list was a message box.
    QPushButton *close = buttons->button(QDialogButtonBox::Close);
    close->setDefault(true);
    auto *layout = new QVBoxLayout(box);
    layout->addWidget(scroll, 1);
    layout->addWidget(buttons);

    // The list is about 780 px tall in one column: taller than a 1366x768
    // laptop screen at 125 % (614 logical px, less the taskbar), where the
    // check of #252 saw Close fall off the bottom. So it takes as many
    // columns (up to three) as it needs to fit the screen it opens on, all
    // of it in view; only a screen too small even for that scrolls it, and
    // Close stays in reach below the scrolling part.
    const auto fill = [&](int count) {
        while (QLayoutItem *item = columns->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        const int perColumn = (int(rows.size()) + count - 1) / count;
        int from = 0;
        for (int c = 0; c < count && from < rows.size(); ++c) {
            int to = c == count - 1 ? int(rows.size()) : std::min(int(rows.size()), from + perColumn);
            if (to < rows.size() && rows.at(to - 1) == heading)
                --to;   // the heading goes with its rows
            auto *label = new QLabel(QStringLiteral("<table>%1</table>").arg(rows.mid(from, to - from).join(QString())));
            label->setObjectName(QStringLiteral("KeyboardShortcutsColumn"));
            label->setTextFormat(Qt::RichText);
            label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            columns->addWidget(label, 0, Qt::AlignTop);
            from = to;
        }
        columns->addStretch(1);
        page->adjustSize();
        layout->activate();
    };
    // The room on the screen the player is on, less the list's own title
    // bar and edges (not known before it is shown: the player's, or a
    // usual title bar's, whichever is more).
    const QScreen *screen = this->screen() ? this->screen() : QGuiApplication::primaryScreen();
    const QSize frame(std::max(frameGeometry().width() - width(), 16),
                      std::max(frameGeometry().height() - height(), 48));
    const QSize room = screen ? screen->availableGeometry().size() - frame : QSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    const QMargins margins = layout->contentsMargins();
    // What is around the list (the edges, Close and the room above it), as
    // the dialog's own layout makes it: its spacing is the style's (on a
    // Mac, -1 from spacing(), and more between a list and buttons than
    // elsewhere), and a Mac button's layout size isn't its sizeHint().
    const auto needed = [&] {
        const QSize content = page->sizeHint();
        layout->invalidate();
        const int around = layout->sizeHint().height() - scroll->sizeHint().height();
        return QSize(content.width() + margins.left() + margins.right(), content.height() + around);
    };
    QSize size;
    for (int count = 1; count <= 3; ++count) {
        fill(count);
        size = needed();
        if (size.height() <= room.height() || count == 3)
            break;
        // Wider than the screen with one more column: stay at this many.
        fill(count + 1);
        if (needed().width() > room.width()) {
            fill(count);
            break;
        }
        fill(count);
    }
    size = needed();
    if (size.height() > room.height())   // scrolls: room for its bar
        size.rwidth() += scroll->style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    if (size.width() > room.width())
        size.rheight() += scroll->style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    box->resize(size.boundedTo(room));
    d->m_keysBox = box;
    // In front, with the keyboard, so Return and Esc reach it and not the
    // player behind (where Return is Fullscreen).
    bringForward(box);
    close->setFocus();
}

QWidget *MainWindow::Private::windowInFront() const
{
    // A minimized window isn't in front, whatever Qt still calls active.
    QWidget *front = QApplication::activeWindow();
    return front && front->isVisible() && !front->isMinimized() ? front : nullptr;
}

bool MainWindow::Private::canMinimize(const QWidget *front) const
{
    // The player, unless in full screen; another window (the About box)
    // only if it has a minimize button.
    if (!front)
        return false;
    return front == q ? !q->isFullScreen() : front->windowFlags().testFlag(Qt::WindowMinimizeButtonHint);
}

void MainWindow::Private::updateWindowItems()
{
    QWidget *front = windowInFront();
    m_actCloseWindow->setEnabled(front != nullptr);
    m_actMinimize->setEnabled(canMinimize(front));
}

void MainWindow::fillMenuBar(QMenuBar *bar)
{
    const auto fill = [](QMenu *menu, const QList<QAction *> &actions) {
        for (QAction *a : actions) {
            if (a)
                menu->addAction(a);
            else
                menu->addSeparator();
        }
    };
    // Quit stays last in the File menu's list (the right-click menu takes it
    // from there); Qt moves it to the application menu anyway.
    QList<QAction *> file = d->m_fileActions;
    file.insert(file.size() - 1, d->m_actCloseWindow);
    fill(bar->addMenu(tr("&File")), file);
    fill(bar->addMenu(tr("&Playback")), d->m_playbackActions);
    fill(bar->addMenu(tr("&View")), d->m_viewActions);
    bar->addMenu(tr("&Window"))->addAction(d->m_actMinimize);
    QMenu *help = bar->addMenu(tr("&Help"));
    help->addAction(d->m_actKeys);
    help->addAction(d->m_actAbout);
    help->addAction(d->m_actNotices);
}

QMenu *MainWindow::Private::buildContextMenu()
{
    auto *menu = new QMenu(q);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (QAction *a : {m_fileActions.at(0), m_fileActions.at(1), m_fileActions.at(2), m_fileActions.at(3)})
        menu->addAction(a);
    menu->addSeparator();
    for (QAction *a : {m_playbackActions.at(0), m_actPrevious, m_actNext, m_actMute})
        menu->addAction(a);
    menu->addSeparator();
    for (QAction *a : m_viewActions)
        menu->addAction(a);
    menu->addSeparator();
    menu->addAction(m_actKeys);
    menu->addAction(m_actAbout);
    menu->addAction(m_actNotices);
#ifndef Q_OS_MACOS
    menu->addAction(m_fileActions.last());   // Quit
#endif
    return menu;
}

void MainWindow::enableTestHooks()
{
    // The flat VR view's speed (tests/formats/measure_vr.py): the frames of
    // mpv's this window has drawn, and how long a turn takes to show.
    struct Drawn {
        quint64 answered = 0;   // m_video->framesAnswered() at the last draw
        quint64 frames = 0;     // draws that showed a newer frame of mpv's
        quint64 turn = 0;       // turns asked, ever
        bool turnWaits = false; // the last turn's picture isn't drawn yet
        quint64 turnAsked = 0;  // m_video->framesAsked() when last looked at
        QImage turnFrom;        // what the view showed as it was asked (small)
        bool looking = false;   // in grabFramebuffer(), below
        QElapsedTimer turnClock;
    };
    const auto drawn = std::make_shared<Drawn>();
    // The picture shown now, small and grey: enough to tell one view from
    // another, and quick to compare.
    const auto shownNow = [this] {
        return d->m_video->grabFramebuffer()
            .convertToFormat(QImage::Format_Grayscale8)
            .scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    };
    const auto answer = [this](const QStringList &args) {
        QVariantList command{QStringLiteral("script-message")};
        for (const QString &a : args)
            command.append(a);
        d->m_player->mpvCommand(command);
    };
    connect(d->m_video, &QOpenGLWidget::frameSwapped, this, [this, drawn, answer, shownNow] {
        // A draw that answered an ask of mpv's made since the one before
        // showed a frame it hadn't: a new picture (or, rarely, the same
        // one again at mpv's asking). Qt's own repaints don't count.
        const quint64 answered = d->m_video->framesAnswered();
        if (answered == drawn->answered || drawn->looking)
            return;
        drawn->answered = answered;
        ++drawn->frames;
        // A frame mpv asked for after the turn, drawn: the turned view once
        // the picture differs from the one before. mpv also asks to draw
        // the old picture again as it starts on the new view (seen 0.2 s
        // after a turn, paused), so the first ask alone says nothing.
        if (drawn->turnWaits && answered > drawn->turnAsked) {
            // On screen by now (the look below takes a moment of its own).
            const double ms = drawn->turnClock.nsecsElapsed() / 1e6;
            drawn->turnAsked = answered;
            drawn->looking = true;
            const QImage now = shownNow();
            drawn->looking = false;
            if (now.size() != drawn->turnFrom.size())
                return;
            qint64 difference = 0;
            for (int y = 0; y < now.height(); ++y) {
                const uchar *a = now.constScanLine(y), *b = drawn->turnFrom.constScanLine(y);
                for (int x = 0; x < now.width(); ++x)
                    difference += std::abs(int(a[x]) - int(b[x]));
            }
            // The same frame drawn again differs by nothing; a turn of a
            // third of the view, by far more than this on average.
            if (difference <= 2 * qint64(now.width()) * now.height())
                return;
            drawn->turnWaits = false;
            answer({QStringLiteral("vp-test-vr-turn-done"), QString::number(ms, 'f', 1)});
        }
    });
    connect(d->m_player, &MpvPlayer::clientMessage, this, [this, drawn, answer, shownNow](const QStringList &args) {
        if (args.size() == 1 && args.at(0) == QLatin1String("vp-test-frames")) {
            // Answered in the order asked, after what came before it.
            QMetaObject::invokeMethod(this, [drawn, answer] {
                answer({QStringLiteral("vp-test-frames-done"), QString::number(drawn->frames)});
            }, Qt::QueuedConnection);
            return;
        }
        if (args.size() == 3 && args.at(0) == QLatin1String("vp-test-vr-turn")) {
            // As a press of J, L, I or K, `right` and `up` degrees; answers
            // `vp-test-vr-turn-done <ms>` once a frame that mpv asked to be
            // drawn after the turn shows another picture than before it
            // (the turned view, when paused), "edge" when the view turns no
            // further that way, "off" with the view off, or "timeout" after
            // 60 s. Measured paused: while it plays, every frame differs.
            bool okRight = false, okUp = false;
            const double right = args.at(1).toDouble(&okRight), up = args.at(2).toDouble(&okUp);
            if (!okRight || !okUp)
                return;
            QMetaObject::invokeMethod(this, [this, drawn, answer, shownNow, right, up] {
                const QString done = QStringLiteral("vp-test-vr-turn-done");
                if (!d->m_player->isVrViewOn()) {
                    answer({done, QStringLiteral("off")});
                    return;
                }
                const vrview::Look before = d->m_player->vrLook();
                const quint64 turn = ++drawn->turn;
                drawn->looking = true;
                drawn->turnFrom = shownNow();
                drawn->looking = false;
                drawn->turnAsked = d->m_video->framesAsked();
                drawn->turnClock.start();
                drawn->turnWaits = true;
                turnVrView(right, up);
                if (d->m_player->vrLook() == before) {
                    drawn->turnWaits = false;
                    answer({done, QStringLiteral("edge")});
                    return;
                }
                QTimer::singleShot(60000, this, [drawn, answer, turn, done] {
                    if (drawn->turnWaits && drawn->turn == turn) {
                        drawn->turnWaits = false;
                        answer({done, QStringLiteral("timeout")});
                    }
                });
            }, Qt::QueuedConnection);
            return;
        }
        // Later, from the event loop, as a click would come: never inside
        // the player's own handling of mpv's events.
        if (args.size() == 1 && args.at(0) == QLatin1String("vp-test-close")) {
            QMetaObject::invokeMethod(this, &QWidget::close, Qt::QueuedConnection);
            return;
        }
        if (args.size() == 1 && args.at(0) == QLatin1String("vp-test-next")) {
            // As a press of Next (scripts/timing/first-picture.py).
            QMetaObject::invokeMethod(d->m_actNext, &QAction::trigger, Qt::QueuedConnection);
            return;
        }
        if (args.size() == 1 && args.at(0) == QLatin1String("vp-test-quit")) {
            QMetaObject::invokeMethod(d->m_fileActions.last(), &QAction::trigger, Qt::QueuedConnection);
            return;
        }
        if (args.size() == 2 && args.at(0) == QLatin1String("vp-test-skip")) {
            // As a press of Right or Left, by this many seconds
            // (tests/formats/skip_sound.py).
            bool ok = false;
            const double seconds = args.at(1).toDouble(&ok);
            if (ok)
                QMetaObject::invokeMethod(this, [this, seconds] { seekBy(seconds); }, Qt::QueuedConnection);
            return;
        }
        if (args.size() < 2 || args.at(0) != QLatin1String("vp-test-grab"))
            return;
        const QString path = args.at(1);
        const QString tmp = path + QStringLiteral(".part");
        bool ok = false;
        if (d->m_video) {
            const QImage image = d->m_video->grabFramebuffer();
            ok = !image.isNull() && image.save(tmp, "PNG");
            if (ok) {
                QFile::remove(path);
                ok = QFile::rename(tmp, path);
            }
        }
        d->m_player->mpvCommand({QStringLiteral("script-message"), QStringLiteral("vp-test-grab-done"),
                              path, ok ? QStringLiteral("ok") : QStringLiteral("failed")});
    });
}

void MainWindow::useAppDefaults()
{
    d->m_fillFromFolder = true;
    d->m_biggestFirst = true;
    // Off unless the person ticked "Fit Every Video Automatically": a new
    // video keeps the window's size (docs/sizing.md, rule 1). Only that
    // menu item writes the setting (setAutoFit()), so a saved value is
    // always the person's own choice and is kept as it is.
    const bool autoFit = QSettings().value(QLatin1String(kAutoFitKey), kAutoFitByDefault).toBool();
    d->m_actAutoFit->setChecked(autoFit);
    d->m_sizer->setAutoFit(autoFit);
    // The playlist open or closed as the person left it (closed at a first
    // start). The open panel takes its part of the window beside the
    // picture, so with it back as it was, the window's remembered size
    // (WindowSizer::restore()) gives the picture its size of last time too.
    // Only where the picture ends changes: nothing resizes or fits the
    // window, and the keyboard stays on the video.
    d->m_rememberPanel = true;
    const bool open = QSettings().value(QLatin1String(kPlaylistOpenKey), false).toBool();
    if (open != d->panelOpen())
        d->applyPlaylistVisible(open);
}

void MainWindow::openFiles(const QStringList &paths)
{
    d->addPaths(paths, true);
}

void MainWindow::addFiles(const QStringList &paths)
{
    d->addPaths(paths, false);
}

void MainWindow::openDropped(const QStringList &paths)
{
    d->addPaths(paths, true, -1, false, FolderScan::Order::AsDrop);
}

void MainWindow::addDropped(const QStringList &paths)
{
    // Files in the list already are not listed again (a folder added a
    // second time; the Add dialogs open in the playing file's folder).
    d->addPaths(paths, false, -1, false, FolderScan::Order::AsDrop, true);
}

void MainWindow::openFromOutside(const QStringList &paths, FolderScan::Order order)
{
    if (paths.isEmpty())
        return;
    const bool empty = d->m_playlist->count() == 0 && d->m_pending.empty() && !isReadingFolders();
    const int current = d->m_playlist->currentIndex();
    bool elsewhere = false;   // in another folder than what plays
    if (d->m_fillFromFolder && !d->m_exitOnEnd && !empty) {
        constexpr Qt::CaseSensitivity cs = kPathCase;
        const auto clean = listPath;
        // One file that is in the list already (its folder came with the
        // first): play it there rather than list it twice.
        if (paths.size() == 1) {
            const int row = d->listedRow(paths.first());
            if (row >= 0) {
                playRow(row);
                return;
            }
        }
        // A video of another folder, or a folder: a new list. By the names
        // alone, as the drive may be slow to answer. Every item counts, not
        // the first handed over: a batch's order is only set once it is
        // sorted (a drop's order, biggest first), after a look at the disk,
        // and the files of several starts come in no set order. So a batch
        // that holds anything from elsewhere is a new list, whatever its
        // order (Explorer's search results can mix folders).
        const auto folderOf = [](const QString &file) { return file.left(file.lastIndexOf(QLatin1Char('/'))); };
        const QString here = current < 0 ? QString() : folderOf(QDir::cleanPath(d->m_playlist->fileAt(current)));
        elsewhere = current < 0 || std::any_of(paths.cbegin(), paths.cend(), [&](const QString &item) {
            const QString path = clean(item);
            return !media::hasMediaExtension(path) || here.compare(folderOf(path), cs) != 0;
        });
    }
    if (empty || elsewhere) {
        d->addPaths(paths, true, -1, false, order);
        return;
    }
    // Files of the playing folder join the list, but not a second time:
    // its folder came with the first file, so most are in it already
    // (Explorer or Finder opened on a few of them again). Which one starts
    // is only known once the batch is sorted, after a look at the disk
    // (runQuick()). Too many to look at at once are read in the
    // background: those in the list are left out by their names, and if
    // that leaves none, the first of them in the list plays.
    d->playNowAfterCurrent(paths, order, d->m_fillFromFolder && !d->m_exitOnEnd);
}

void MainWindow::Private::playNowAfterCurrent(const QStringList &paths, FolderScan::Order order, bool skipListed)
{
    const int current = m_playlist->currentIndex();
    playNowAt(paths, current >= 0 ? current + 1 : -1, order, skipListed);
}

void MainWindow::Private::playNowAt(const QStringList &paths, int insertRow, FolderScan::Order order, bool skipListed)
{
    if (skipListed && paths.size() > kQuickItems) {
        const QHash<QString, int> listed = listedRows();
        QStringList fresh;
        int firstListed = -1;
        for (const QString &path : paths) {
            const int row = listed.value(listedKey(path), -1);
            if (row < 0)
                fresh.append(path);
            else if (firstListed < 0 || row < firstListed)
                firstListed = row;
        }
        if (fresh.isEmpty()) {
            q->playRow(firstListed);
            return;
        }
        // The folders among them are read in the background: their files
        // in the list already are left out there (onScanFiles()).
        addPaths(fresh, false, insertRow, true, order, true);
        return;
    }
    addPaths(paths, false, insertRow, true, order, skipListed);
}

int MainWindow::Private::listedRow(const QString &file) const
{
    const QString path = listPath(file);
    for (int row = 0; row < m_playlist->count(); ++row) {
        if (m_playlist->fileAt(row).compare(path, kPathCase) == 0)
            return row;
    }
    return -1;
}

QHash<QString, int> MainWindow::Private::listedRows() const
{
    QHash<QString, int> rows;
    rows.reserve(m_playlist->count());
    for (int row = m_playlist->count() - 1; row >= 0; --row)
        rows.insert(listedKey(m_playlist->fileAt(row)), row);   // the first of a name listed twice
    return rows;
}

void MainWindow::setFilesOnTheWay(bool onTheWay)
{
    if (d->m_filesOnTheWay == onTheWay)
        return;
    d->m_filesOnTheWay = onTheWay;
    // The batch was just opened, and its files are still to come (a folder
    // is read first; or the video surface isn't ready): nothing is asked
    // for yet, so keep the black rather than flash the invitation to open
    // files until the first one starts.
    if (!onTheWay)
        d->m_outsideStillComing = d->nothingLoaded() && d->filesStillComing();
    d->updatePictureState();
}

bool MainWindow::openAheadFromOutside(const QString &path)
{
    // Where its own open would ask for it at once: an empty window whose
    // video surface is up, nothing else on its way, and by its name a file
    // to play (not a folder, a playlist or a stream; no look at the disk,
    // which may be slow).
    if (!d->m_video->isReady() || d->m_video->hasFailed() || d->m_playlist->count() != 0 || !d->m_pending.empty()
        || isReadingFolders() || path.contains(QLatin1String("://")) || !media::hasMediaExtension(path)
        || cloudfiles::isCloudOnly(path))
        return false;
    return d->m_player->preload(path);
}

void MainWindow::endOpenAhead()
{
    d->m_player->dropPreload();
}

void MainWindow::Private::endOutsideWaitIfDone()
{
    if (m_outsideStillComing && !(nothingLoaded() && filesStillComing()))
        updatePictureState();
}

void MainWindow::bringToFront()
{
    if (!isVisible())
        return;   // not shown yet: it comes up in front anyway
    bringForward(this);
}

void MainWindow::Private::addPaths(const QStringList &paths, bool replace, int insertRow, bool playNow,
                          FolderScan::Order order, bool skipListed)
{
    if (paths.isEmpty())
        return;
    startuptrace::mark("open", QString::number(paths.size()) + QStringLiteral(" item(s)"));
    if (!m_video->isReady() && !m_video->hasFailed()) {
        // Files loaded before the video surface exists would play without a
        // picture; keep them until it is ready (a moment after the start).
        // As they came: put in order and looked at then (a drop's order
        // takes a look at the disk too, which can be slow).
        if (replace || m_pending.empty()) {
            m_pendingReplace = replace;
            m_pending.clear();
        }
        m_pending.push_back({paths, order});
        return;
    }
    AddRequest request;
    request.open = ++m_lastOpen;
    request.paths = paths;
    request.order = order;
    request.replace = replace;
    request.playNow = playNow;
    request.skipListed = skipListed && !replace;
    if (!replace && insertRow >= 0 && insertRow < m_playlist->count())
        request.before = QPersistentModelIndex(m_playlist->index(insertRow));
    if (replace)
        stopScans();   // what they would still add belongs to the old list
    classify(request);
    if (isReadingFolders()) {
        // A few files join the list at once, in the place they would have
        // had ("Play now" plays them now): what was opened before them and
        // is still being read goes before them. Not into a list about to be
        // replaced: they wait for its first files.
        if (isQuick(request) && !replacePending()) {
            runQuick(request, m_queue.size());
            return;
        }
        // Folders join the list after what was opened before them, wherever
        // they were dropped (their place follows that entry if rows move
        // meanwhile). So do files whose look at the disk is late.
        m_queue.push_back(request);
        return;
    }
    runRequest(request);
    // A drop or open that replaced a folder still being read, and has
    // nothing to play: the black of an open from outside ends.
    endOutsideWaitIfDone();
}

void MainWindow::Private::classify(AddRequest &request)
{
    request.kind = AddRequest::Kind::Read;
    request.files.clear();
    // Folders, playlists, and many files (a whole folder selected and
    // dragged), by their names: read in the background.
    if (request.skip != 0 || request.paths.size() > kQuickItems || !media::namesOnlyFiles(request.paths))
        return;
    const quint64 look = ++m_lastLook;
    FolderScan::LookOptions options;
    options.folder = m_fillFromFolder && !m_exitOnEnd && request.paths.size() == 1
                     && (request.replace || (m_playlist->isEmpty() && !isReadingFolders()));
    options.biggestFirst = sortsBySize();
    const std::optional<FolderScan::Look> answer =
        FolderScan::look(request.paths, request.order, options, kLookWaitMs, q,
                         [this, look](const FolderScan::Look &late) { onLookAnswered(look, late); });
    startuptrace::mark("files looked at", answer ? QString::number(answer->files.size()) + QStringLiteral(" file(s)")
                                                : QStringLiteral("late"));
    if (!answer) {
        qInfo("The disk is slow to answer for %s: it joins the list when it does",
              qPrintable(request.paths.first()));
        request.kind = AddRequest::Kind::Looking;
        request.look = look;
        return;
    }
    // A folder named like a file ("Film.mkv") is read as a folder.
    if (!answer->read) {
        request.kind = AddRequest::Kind::Quick;
        request.files = answer->files;
        request.start = answer->start;
        request.folder = answer->folder;
        request.notMedia = answer->notMedia;
    }
}

void MainWindow::Private::onLookAnswered(quint64 look, const FolderScan::Look &answer)
{
    const auto it = std::find_if(m_queue.begin(), m_queue.end(), [look](const AddRequest &request) {
        return request.kind == AddRequest::Kind::Looking && request.look == look;
    });
    if (it == m_queue.end())
        return;   // replaced or cleared meanwhile
    it->kind = answer.read ? AddRequest::Kind::Read : AddRequest::Kind::Quick;
    it->files = answer.files;
    it->start = answer.start;
    it->folder = answer.folder;
    it->notMedia = answer.notMedia;
    // Files join the list now, where they would have at once: before files
    // opened after them at the same place, after what was opened before
    // them and is still to come. Not into a list about to be replaced by
    // something opened before them: they wait for it (runQuickWaiting()).
    // What replaces the list replaces it now, and files opened after it
    // join it. A folder named like a file waits its turn to be read.
    if (it->kind == AddRequest::Kind::Quick && (it->replace || !replacePending())) {
        const size_t ahead = size_t(it - m_queue.begin());
        const AddRequest request = *it;
        m_queue.erase(it);
        runQuick(request, ahead);
        if (request.replace)
            runQuickWaiting();
    }
    runQueue();
    afterReading();
}

bool MainWindow::Private::isQuick(const AddRequest &request)
{
    return request.kind == AddRequest::Kind::Quick;
}

bool MainWindow::Private::replacePending() const
{
    if (m_scan)
        return m_scan->request.replace && m_scan->added == 0;
    // Files to replace the list with, whose look at the disk is late: what
    // replaces the list stops everything before it, so it comes first.
    return !m_queue.empty() && m_queue.front().replace;
}

void MainWindow::Private::runRequest(const AddRequest &request)
{
    // A few files: added at once. Folders, playlists, and many files (a
    // whole folder selected and dragged), are read on a thread of their own so the
    // window keeps answering; their files join the list as they are found
    // and the first plays at once.
    if (isQuick(request)) {
        runQuick(request, 0);
        return;
    }
    // A few files whose look at the disk is late: they wait for it as a
    // folder being read would, and what comes after them waits its turn.
    if (request.kind == AddRequest::Kind::Looking) {
        m_queue.push_back(request);
        updateBusyCursor();
        return;
    }

    startuptrace::mark("folder reading starts");
    auto *scan = new FolderScan(request.paths, request.order, request.skip, q);
    scan->setBiggestFirst(sortsBySize());
    ScanJob job;
    job.scan = scan;
    job.request = request;
    if (request.skip > 0) {
        // Undo of a Clear: the files read before are back; the rest go
        // after them, quietly.
        job.added = request.skip;
        job.playing = true;
        if (request.after.isValid())
            job.recent.push_back(request.after);
    }
    m_scan = job;
    connect(scan, &FolderScan::filesFound, q, [this](const QStringList &found) { onScanFiles(found); });
    connect(scan, &FolderScan::finished, q, [this] { onScanFinished(); });
    updateBusyCursor();
    scan->start();
}

void MainWindow::Private::runQuick(const AddRequest &request, size_t ahead)
{
    QStringList files = request.files;
    if (files.isEmpty()) {
        reportNothingToPlay(SayWhen::AtOnce, request.paths, false);   // a folder is no quick request
        return;
    }
    int start = request.start;
    bool playNow = request.playNow;
    // With nothing playing, what was opened before it and is still to come
    // plays first, wherever in the list it goes (it would end up past the
    // end of the list otherwise).
    const bool earlierFirst = openedEarlierStillToCome(request.open) || m_waitingForMore;
    // Files in the list already are left out; if the one to start is among
    // them, it plays where it is ("Play now", or an add with nothing
    // playing), and the others join the list.
    QPersistentModelIndex playThere;
    const bool idleStart = !playNow && !earlierFirst && (nothingLoaded() || listFinished());
    int skipped = 0;
    QString skippedName;
    if (request.skipListed) {
        const QHash<QString, int> listed = listedRows();
        QStringList fresh;
        int freshStart = 0;
        for (int i = 0; i < files.size(); ++i) {
            const QString &file = files.at(i);
            const int row = listed.value(listedKey(file), -1);
            const int inBatch = row < 0 ? int(fresh.indexOf(file)) : -1;
            if (i == start) {
                if (row >= 0)
                    playThere = QPersistentModelIndex(m_playlist->index(row));
                freshStart = inBatch >= 0 ? inBatch : int(fresh.size());
            }
            if (row >= 0 && skipped++ == 0)
                skippedName = QFileInfo(file).fileName();
            if (row < 0 && inBatch < 0)
                fresh.append(file);
        }
        if (fresh.isEmpty()) {
            if ((playNow || idleStart) && playThere.isValid())
                q->playRow(playThere.row());
            else if (!playNow)
                sayAdded(SayWhen::AtOnce, 0, skipped, skipped == 1 ? skippedName : QString());
            return;
        }
        files = fresh;
        start = playThere.isValid() ? 0 : freshStart;
        if (playThere.isValid())
            playNow = false;
    }
    ahead = std::min(ahead, m_queue.size());
    // Its place, or before files added there after it while its look at
    // the disk was late (classify()).
    const QPersistentModelIndex before = placeBefore(request);
    const int row = before.isValid() ? before.row() : -1;
    bool started = false;
    // Of what was opened or dropped, the files certainly not video or audio
    // (a photo, a text file): the list leaves them out, and says so
    // (notMediaMessage()). Files of a folder are not counted: a folder
    // holds such files as a matter of course. Told by the look at the disk,
    // on its own thread (a look here would hold up the window on a slow
    // network drive): a video saved as "clip.txt" plays, and isn't told
    // of. None of these is a folder: the look found none (a folder named
    // like such a file, "Trip.bak", is read in the background, and the
    // reading tells, FolderScan::namedNotMedia()).
    const QStringList &notMedia = request.notMedia;
    // One file opened on an empty list with its folder around it: the
    // folder comes in the list's order already, biggest first with the one
    // opened in its place, and joins as listed. Sorted in, the files above
    // the one that starts would go after it (Playlist::sortBySize() moves
    // only what is to come).
    const bool toSort = sortsIn(request) && !(request.folder && m_playlist->isEmpty());
    const int first = addFound(files, request.replace, row, playNow, notMedia.isEmpty() && skipped == 0, &started,
                               !earlierFirst && !playThere.isValid(), start, toSort);
    if (playThere.isValid() && (request.playNow || idleStart)) {
        q->playRow(playThere.row());
        started = true;
    }
    if (!notMedia.isEmpty())
        m_controls->showMessage(notMediaMessage(notMedia, started ? 0 : int(files.size())),
                                2 * ControlBar::kMessageMs, notMediaName(notMedia));
    else if (skipped > 0 && !started)
        sayAdded(SayWhen::AtOnce, int(files.size()), skipped,
                 files.size() == 1 ? QFileInfo(files.first()).fileName() : QString());
    // The start waits for what was opened before (playHeldStart()). A late
    // look at the disk may answer after one opened later (fewer files to
    // look at), so each held start keeps when it was opened, and the first
    // opened plays.
    if (!started && earlierFirst && nothingLoaded())
        m_heldStarts.push_back({QPersistentModelIndex(m_playlist->index(first + start)), request.open});
    // "Play now" goes right after the playing file, ahead of anything still
    // to come, as it does once a folder's first files show.
    if (request.replace || request.playNow) {
        sortAfter(request);
        return;
    }
    // Opens made before it that are still to come, and were to go to the
    // same place (the end, or the same row), go before it, as they would
    // have had they come first.
    const QPersistentModelIndex at(m_playlist->index(first));
    const auto goesAfter = [&](AddRequest &earlier) {
        if (earlier.before == request.before)
            earlier.later.push_back(at);
    };
    if (m_scan)
        goesAfter(m_scan->request);
    for (size_t i = 0; i < ahead; ++i)
        goesAfter(m_queue[i]);
    sortAfter(request);
}

void MainWindow::Private::sortAfter(const AddRequest &request)
{
    if (sortsIn(request))
        m_playlist->sortBySize();
}

QPersistentModelIndex MainWindow::Private::placeBefore(const AddRequest &request)
{
    // The first in the list: they went to the same place one after the
    // other, each after those before it, so that is the first added still
    // there, unless files whose look at the disk was late went before them
    // since (onLookAnswered()).
    QPersistentModelIndex first;
    for (const QPersistentModelIndex &index : request.later) {
        if (index.isValid() && (!first.isValid() || index.row() < first.row()))
            first = index;
    }
    return first.isValid() ? first : request.before;
}

bool MainWindow::Private::openedEarlierStillToCome(quint64 open) const
{
    // A folder read again after Undo of a Clear (`skip`) starts nothing.
    const auto mayStart = [open](const AddRequest &request) { return request.open < open && request.skip == 0; };
    if (m_scan && m_scan->added == 0 && mayStart(m_scan->request))
        return true;
    return std::any_of(m_queue.cbegin(), m_queue.cend(), mayStart);
}

void MainWindow::Private::runQuickWaiting()
{
    if (replacePending())
        return;
    for (size_t i = 0; i < m_queue.size();) {
        if (!isQuick(m_queue[i])) {
            ++i;
            continue;
        }
        const AddRequest request = m_queue[i];
        m_queue.erase(m_queue.begin() + qsizetype(i));
        runQuick(request, i);
    }
    updateBusyCursor();
}

void MainWindow::Private::runQueue()
{
    // Files whose look at the disk is late hold back what was opened after
    // them, as a folder being read does.
    while (!m_scan && !m_queue.empty() && m_queue.front().kind != AddRequest::Kind::Looking) {
        const AddRequest request = m_queue.front();
        m_queue.pop_front();
        runRequest(request);
    }
    updateBusyCursor();
}

int MainWindow::Private::addFound(const QStringList &files, bool replace, int insertRow, bool playNow, bool announce,
                         bool *started, bool idleStarts, int startAt, bool toSort)
{
    if (replace) {
        startAfresh();
        m_playlist->setFiles(files);
        m_playlist->setCurrentIndex(startAt);
        playCurrent();
        if (started)
            *started = true;
        return 0;
    }

    // "Nothing playing" includes the moment between asking for a file and
    // mpv starting it, so a drop right after opening doesn't take over. A
    // file held on its last frame has finished: what is added plays.
    const bool nothingPlaying = nothingLoaded() || listFinished();
    const int first = m_playlist->insert(insertRow, files, toSort);
    const bool start = (nothingPlaying && idleStarts) || playNow;
    if (start) {
        startAfresh();
        m_playlist->setCurrentIndex(first + startAt);
        playCurrent();
    } else if (announce) {
        sayAdded(SayWhen::AtOnce, int(files.size()), 0,
                 files.size() == 1 ? QFileInfo(files.first()).fileName() : QString());
    }
    if (started)
        *started = start;
    return first;
}

void MainWindow::Private::onScanFiles(const QStringList &found)
{
    if (!m_scan || q->sender() != m_scan->scan || found.isEmpty())
        return;
    ScanJob &job = *m_scan;
    int firstRow = 0;
    const bool firstFiles = job.added == 0 && job.skipped == 0;
    startuptrace::mark("folder files found", QString::number(found.size()));
    // Files in the list already are left out (a folder dropped on "Play
    // now" whose files are listed), as runQuick() does for loose files: if
    // the one the folder starts with is among them, it plays where it is,
    // and only the new ones join the list.
    QStringList files = found;
    QPersistentModelIndex playThere;
    if (job.request.skipListed) {
        const QHash<QString, int> listed = listedRows();
        QStringList fresh;
        for (int i = 0; i < found.size(); ++i) {
            const int row = listed.value(listedKey(found.at(i)), -1);
            if (row < 0)
                fresh.append(found.at(i));
            else if (i == 0 && firstFiles)
                playThere = QPersistentModelIndex(m_playlist->index(row));
        }
        job.skipped += int(found.size() - fresh.size());
        files = fresh;
    }
    // "Play now", or an add with nothing playing: the listed one plays.
    const bool playListed =
        playThere.isValid()
        && (job.request.playNow
            || (!openedEarlierStillToCome(job.request.open) && !m_waitingForMore && (nothingLoaded() || listFinished())));
    if (files.isEmpty()) {
        if (playListed) {
            q->playRow(playThere.row());
            job.playing = true;
        }
        if (firstFiles)
            runQuickWaiting();
        return;
    }
    if (firstFiles) {
        // The first files: in place of the list, or where they were
        // dropped; the first one starts if nothing plays (or "Play now").
        // How many were added is said once all are read.
        const QPersistentModelIndex before = placeBefore(job.request);
        const int row = before.isValid() ? before.row() : -1;
        firstRow = addFound(files, job.request.replace, row, job.request.playNow && !playThere.isValid(), false,
                            &job.playing, !playThere.isValid(), 0, sortsIn(job.request));
        if (playListed) {
            q->playRow(playThere.row());
            job.playing = true;
        }
    } else {
        // The rest go right after what it added so far (where it was to go
        // if all of that was removed meanwhile).
        const QPersistentModelIndex after = placeAfter(job.recent);
        const QPersistentModelIndex before = placeBefore(job.request);
        firstRow = after.isValid()    ? after.row() + 1
                   : before.isValid() ? before.row()
                                      : m_playlist->count();
        // The list may have run out before these were found (a very short
        // or broken file): go on with the next one.
        const bool goOn = m_waitingForMore && m_playlist->currentIndex() == firstRow - 1;
        m_playlist->insert(firstRow, files, sortsIn(job.request));
        const QString ended = m_playlist->current();
        const double endedAt = m_player->position();
        if (goOn && m_playlist->next())
            playCurrentAfterEnd(ended, endedAt);
    }
    const int n = int(files.size());
    job.added += n;
    for (int row = std::max(firstRow, firstRow + n - int(kRecentFiles)); row < firstRow + n; ++row)
        job.recent.emplace_back(m_playlist->index(row));
    while (job.recent.size() > kRecentFiles)
        job.recent.pop_front();
    // Files that waited for this list's first files can join it now.
    if (firstFiles)
        runQuickWaiting();
}

void MainWindow::Private::onRowsAboutToMove(const QList<int> &rows)
{
    // A file added after an open still to come, and dragged away, no
    // longer marks where that open goes: it stays where it was opened.
    const auto moved = [&rows](const QPersistentModelIndex &index) {
        return index.isValid() && std::binary_search(rows.cbegin(), rows.cend(), index.row());
    };
    const auto forgetMoved = [&](AddRequest &request) {
        request.later.erase(std::remove_if(request.later.begin(), request.later.end(), moved), request.later.end());
    };
    for (AddRequest &request : m_queue)
        forgetMoved(request);
    if (!m_scan)
        return;
    forgetMoved(m_scan->request);
    std::deque<QPersistentModelIndex> &recent = m_scan->recent;
    std::deque<QPersistentModelIndex> staying;
    size_t valid = 0;
    for (const QPersistentModelIndex &index : recent) {
        if (!index.isValid())
            continue;
        ++valid;
        if (!std::binary_search(rows.cbegin(), rows.cend(), index.row()))
            staying.push_back(index);
    }
    // All of them moved together: the folder moved, and its place with it.
    if (staying.empty())
        return;
    if (staying.size() < valid)
        recent = std::move(staying);
}

void MainWindow::Private::onScanFinished()
{
    if (!m_scan || q->sender() != m_scan->scan)
        return;
    const ScanJob job = *m_scan;
    m_scan.reset();
    job.scan->deleteLater();
    startuptrace::mark("folder read to its end");
    if (job.added > 0)
        sortAfter(job.request);

    // Told by the reading, which looked at the disk: a folder named like a
    // file that can't play ("Trip.bak") was read, and isn't left out.
    const QStringList notMedia = job.scan->namedNotMedia();
    if (job.scan->leftOut().any())
        reportLeftOut(job.request.paths, job.scan->leftOut(), job.added, job.scan->askedOneFolder());
    else if (job.added == 0 && job.skipped == 0)
        reportNothingToPlay(SayWhen::AfterFailure, job.request.paths, job.scan->askedOneFolder());
    else if (!notMedia.isEmpty())
        m_controls->showMessage(notMediaMessage(notMedia, job.playing ? 0 : job.added), 2 * ControlBar::kMessageMs,
                                notMediaName(notMedia), QString(), SayWhen::AfterFailure);
    else if (!job.playing)
        sayAdded(SayWhen::AfterFailure, job.added, job.skipped);

    runQueue();
    afterReading();
}

void MainWindow::Private::afterReading()
{
    if (m_waitingForMore && !isReadingFolders()) {
        // Nothing more came after the end: finish as without the reading.
        m_waitingForMore = false;
        advanceOrFinish();
    }
    playHeldStart();
    // All read: if nothing of an open from outside plays, its black ends.
    endOutsideWaitIfDone();
    updateBusyCursor();
}

void MainWindow::Private::playHeldStart()
{
    // Files taken out of the list meanwhile no longer start.
    m_heldStarts.erase(std::remove_if(m_heldStarts.begin(), m_heldStarts.end(),
                                      [](const HeldStart &held) { return !held.first.isValid(); }),
                       m_heldStarts.end());
    if (m_heldStarts.empty())
        return;
    if (!nothingLoaded()) {
        m_heldStarts.clear();   // something plays
        return;
    }
    if (replacePending())
        return;
    // The files opened first play, once nothing opened before them is still
    // to come that may play first (a folder being read that has added
    // nothing yet, files whose look at the disk is late), wherever in the
    // list that goes: as on a local disk, where each open joins the list
    // at once, in the order made.
    const auto firstOpened = std::min_element(m_heldStarts.cbegin(), m_heldStarts.cend(),
                                              [](const HeldStart &a, const HeldStart &b) { return a.open < b.open; });
    if (openedEarlierStillToCome(firstOpened->open))
        return;
    const int row = firstOpened->first.row();
    m_heldStarts.clear();
    startAfresh();
    m_playlist->setCurrentIndex(row);
    playCurrent();
}

void MainWindow::Private::stopScans()
{
    if (m_scan) {
        m_scan->scan->stop();
        m_scan->scan->deleteLater();
        m_scan.reset();
    }
    m_queue.clear();
    m_waitingForMore = false;
    m_heldStarts.clear();
    updateBusyCursor();
}

const MainWindow::Private::AddRequest *MainWindow::Private::waitingToOpen() const
{
    // (Undo of a Clear reads the rest of a folder quietly.)
    if (m_scan)
        return m_scan->added == 0 && m_scan->skipped == 0 && m_scan->request.skip == 0 ? &m_scan->request : nullptr;
    return !m_queue.empty() && m_queue.front().kind == AddRequest::Kind::Looking ? &m_queue.front() : nullptr;
}

void MainWindow::Private::watchOpening()
{
    const AddRequest *request = waitingToOpen();
    const quint64 open = request ? request->open : 0;
    if (open == std::exchange(m_openWaited, open))
        return;
    endOpenWaitMessage();
    m_openWaitSaid.reset();
    m_openWaitSteps = folderScanSteps();
    m_openWaitSilent.start();
    if (request)
        m_openWaitTimer->start(uitiming::ms(kOpenWaitMs / 4));
    else
        m_openWaitTimer->stop();
}

void MainWindow::Private::sayWaitingToOpen()
{
    const AddRequest *request = waitingToOpen();
    if (!request)
        return;
    if (const int steps = folderScanSteps(); steps != std::exchange(m_openWaitSteps, steps)) {
        endOpenWaitMessage();   // a big folder: the disk gives it
        m_openWaitSaid.reset();
        m_openWaitSilent.start();
        return;
    }
    if (m_openWaitSilent.elapsed() < uitiming::ms(kOpenWaitMs))
        return;
    // With nothing playing there is nothing more to say, and it stands until
    // the disk answers. Over a film that plays it shows for a while, and
    // once more after that film; not over one started from the list since.
    const bool idle = nothingLoaded() || listFinished();
    const std::optional<bool> before = std::exchange(m_openWaitSaid, idle);
    if (before == idle)
        return;
    endOpenWaitMessage();
    if (before && !idle)
        return;
    const int count = int(request->paths.size());
    QString name;
    if (count == 1) {
        const QFileInfo file(request->paths.first());
        name = file.fileName().isEmpty() ? QDir::toNativeSeparators(file.filePath()) : file.fileName();
    }
    m_openWaitMessage =
        count == 1 ? tr("Waiting for the disk or network folder of %1. It opens once that answers").arg(name)
                   : tr("Waiting for the disk or network folder of %1 files. They open once that answers")
                         .arg(QLocale().toString(count));
    m_controls->showMessage(m_openWaitMessage, idle ? kDiskWaitMessageMs : 2 * ControlBar::kMessageMs, name, QString(),
                            SayWhen::AfterFailure);
    showControls();
}

void MainWindow::Private::endOpenWaitMessage()
{
    if (!m_openWaitMessage.isEmpty())
        m_controls->endMessage(std::exchange(m_openWaitMessage, QString()));
}

void MainWindow::Private::updateBusyCursor()
{
    watchOpening();
    // The pointer with a small hourglass: busy, but the window still works.
    const bool busy = isReadingFolders();
    if (busy == m_busyCursor)
        return;
    m_busyCursor = busy;
    if (busy)
        QApplication::setOverrideCursor(Qt::BusyCursor);
    else
        QApplication::restoreOverrideCursor();
}

void MainWindow::Private::reportLeftOut(const QStringList &asked, const media::LeftOut &leftOut, int added, bool oneFolder)
{
    // The folder's name when one folder was opened ("Music"), else no name.
    QString name;
    if (asked.size() == 1 && oneFolder) {
        QString first = asked.first();
        if (const QUrl url(first); url.isLocalFile())
            first = url.toLocalFile();
        const QFileInfo one(first);
        name = one.fileName().isEmpty() ? QDir::toNativeSeparators(one.absoluteFilePath()) : one.fileName();
    }
    const QString text = leftOutMessage(name, leftOut, added);
    // Longer than other messages: it says something is missing.
    m_controls->showMessage(text, 2 * ControlBar::kMessageMs, name, QString(), SayWhen::AfterFailure);
}

void MainWindow::Private::sayAdded(SayWhen when, int added, int skipped, const QString &name)
{
    // Each with a short form for a narrow bar, so what happened still reads
    // whole there ("Added Song B.mp4", not "Added So…"; the walk of 17
    // December). The name, where there is one, is what the bar shortens.
    const QLocale locale;
    const QString files = added == 1 ? tr("1 file") : tr("%1 files").arg(locale.toString(added));
    const QString what = added == 1 && !name.isEmpty() ? name : files;
    QString text;
    QString shortText;
    if (added <= 0) {
        if (skipped <= 0)
            return;
        if (skipped == 1 && !name.isEmpty()) {
            text = tr("%1 is in the playlist already").arg(name);
            shortText = tr("Listed already: %1").arg(name);
        } else if (skipped == 1) {
            text = tr("That file is in the playlist already");
            shortText = tr("Listed already");
        } else {
            text = tr("All %1 files are in the playlist already").arg(locale.toString(skipped));
            shortText = tr("All %1 listed already").arg(locale.toString(skipped));
        }
    } else if (skipped <= 0) {
        text = tr("Added %1 to the playlist").arg(what);
        shortText = tr("Added %1").arg(what);
    } else {
        const QString n = locale.toString(skipped);
        text = skipped == 1 ? tr("Added %1 · 1 was in the playlist already").arg(what)
                            : tr("Added %1 · %2 were in the playlist already").arg(what, n);
        // As short as it reads: "3 added, 1 already listed".
        shortText = added == 1 && !name.isEmpty() ? tr("%1 added, %2 already listed").arg(name, n)
                                                  : tr("%1 added, %2 already listed").arg(locale.toString(added), n);
    }
    m_controls->showMessage(text, ControlBar::kMessageMs, name, shortText, when);
}

QString MainWindow::notMediaMessage(const QStringList &notMedia, int added)
{
    const QLocale locale;
    // "Left out" first, whole, even in a window of the first-run size (the
    // review of #355: "Added <a long film name> · l…" said nothing of it).
    const QString left = notMedia.size() == 1
                             ? tr("Left out %1: not a video or audio file").arg(notMedia.first())
                             : tr("Left out %1 files: not video or audio").arg(locale.toString(notMedia.size()));
    if (added <= 0)
        return left;   // what was dropped plays: only what was left out needs saying
    return left + QStringLiteral(" · ")
           + (added == 1 ? tr("added 1 file") : tr("added %1 files").arg(locale.toString(added)));
}

QString MainWindow::notMediaName(const QStringList &notMedia)
{
    return notMedia.size() == 1 ? notMedia.first() : QString();
}

QString MainWindow::leftOutMessage(const QString &name, const media::LeftOut &leftOut, int added)
{
    const QLocale locale;
    if (leftOut.files) {
        const QString n = locale.toString(added);
        return name.isEmpty() ? tr("Some files were left out: added the first %1").arg(n)
                              : tr("Some files were left out: added the first %1 of %2").arg(n, name);
    }
    if (leftOut.folders) {
        const QString n = locale.toString(media::scanFolderLimit());
        return name.isEmpty() ? tr("Some folders were left out: read the first %1").arg(n)
                              : tr("Some folders were left out: read the first %1 of %2").arg(n, name);
    }
    if (leftOut.unread && !leftOut.deep) {
        return name.isEmpty() ? tr("Some files whose names don't say what they are were not looked inside")
                              : tr("Some files in %1 whose names don't say what they are were not looked inside").arg(name);
    }
    if (leftOut.programs && !leftOut.deep) {
        // .ts or .mts files beside a program's sources, judged by them unread
        return name.isEmpty() ? tr("Some files named like videos were left out as program files")
                              : tr("Some files named like videos in %1 were left out as program files").arg(name);
    }
    const QString n = locale.toString(media::kMaxFolderDepth);
    return name.isEmpty() ? tr("Some folders were left out: more than %1 levels deep").arg(n)
                          : tr("Some folders were left out: more than %1 levels deep in %2").arg(n, name);
}

void MainWindow::Private::reportNothingToPlay(SayWhen when, const QStringList &asked, bool oneFolder)
{
    QString first = asked.first();
    if (const QUrl url(first); url.isLocalFile())
        first = url.toLocalFile();
    const QFileInfo one(first);
    const QString name = one.fileName().isEmpty() ? QDir::toNativeSeparators(one.absoluteFilePath()) : one.fileName();
    // Told by the reading that has just finished (onScanFinished()).
    if (oneFolder && q->sender() && q->sender()->property("refused").toBool())
        m_controls->showMessage(tr("Can't open %1: there is no permission to read the folder").arg(name),
                                ControlBar::kMessageMs, name, QString(), when);
    else if (asked.size() == 1 && oneFolder)
        m_controls->showMessage(tr("No video or audio files in %1").arg(name), ControlBar::kMessageMs, name,
                                QString(), when);
    else
        m_controls->showMessage(tr("Nothing to play: no video or audio files"), ControlBar::kMessageMs, QString(),
                                QString(), when);
    // A scripted run (--exit-on-end) with nothing to play must not wait
    // forever: quit as failed.
    if (m_exitOnEnd && nothingLoaded() && m_playlist->isEmpty() && !isReadingFolders()) {
        qWarning("Nothing to play in what was opened");
        QTimer::singleShot(0, qApp, [] { QApplication::exit(1); });
    }
}

QString MainWindow::mediaDialogFilters()
{
    // Video and audio first, from the folder reader's own list, so the
    // dialog shows what plays; "All files" second, for a rare format with an
    // unusual extension. Windows and macOS match the patterns in any case;
    // elsewhere Qt's own dialog does not, so upper case is added there.
    QStringList patterns = media::mediaNamePatterns();
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    const QStringList lower = patterns;
    for (const QString &pattern : lower)
        patterns.append(pattern.toUpper());
#endif
    return tr("Video and audio files (%1)").arg(patterns.join(QLatin1Char(' ')))
           + QStringLiteral(";;") + tr("All files (*)");
}

void MainWindow::showOpenDialog()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (!d->m_player->currentFile().isEmpty())
        dir = QFileInfo(d->m_player->currentFile()).absolutePath();
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Open Media Files"), dir, mediaDialogFilters(),
                                                            nullptr, QFileDialog::HideNameFilterDetails);
    // Several picked files play in name order, first by name first, as a
    // drop of the same files does: the system windows hand them over in an
    // order of their own (Windows can put the file clicked last first),
    // so the order of the clicks is lost anyway. Cancel hands over none:
    // nothing changes.
    openDropped(files);
}

void MainWindow::showOpenFolderDialog()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (!d->m_player->currentFile().isEmpty())
        dir = QFileInfo(d->m_player->currentFile()).absolutePath();
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Open Folder"), dir);
    if (!folder.isEmpty())
        openFiles({folder});
}

void MainWindow::showAddDialog()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (!d->m_player->currentFile().isEmpty())
        dir = QFileInfo(d->m_player->currentFile()).absolutePath();
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Add to Playlist"), dir, mediaDialogFilters(),
                                                            nullptr, QFileDialog::HideNameFilterDetails);
    addDropped(files);
}

void MainWindow::showAddFolderDialog()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (!d->m_player->currentFile().isEmpty())
        dir = QFileInfo(d->m_player->currentFile()).absolutePath();
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Add Folder to Playlist"), dir);
    if (!folder.isEmpty())
        addDropped({folder});
}

bool MainWindow::Private::playsOnFromTheEnd(double target) const
{
    // The list's last file played to its end and waits there, paused on its
    // last frame by the end, not by the person: a seek back into it plays
    // from there, as a seek in a playing file goes on playing. (It stayed
    // paused until Space: the walk of 17 December.) A file paused by the
    // person and then taken to its end stays paused, as any paused seek
    // does, also while the hand drags the handle past the end and back.
    return heldAtEnd() && pausedByItsEnd() && target < m_player->duration();
}

bool MainWindow::Private::mayMeetTheEnd(double target) const
{
    // Playing, in the last moments of the list's last file, or on the way to
    // its end (Right, and Left at once): mpv may have paused at that end by
    // now, or do so before it runs the seek back, and the window hasn't heard
    // of it. So Play goes with the seek, as from the end itself.
    constexpr double kLastMoments = 1.0;
    return !m_playlist->hasNext() && !keepsStoppedPlace() && !ReadStops::of(m_player)->wasPauseAsked()
           && m_player->duration() - m_player->position() < kLastMoments && target < m_player->duration();
}

bool MainWindow::Private::pausedByItsEnd() const
{
    // Played on to its end; or a skip there landed once mpv had paused at
    // that end, as it often does in a .ts or .mpg film (its last picture is
    // sought again), and the person's own last word was Play.
    return m_player->playedToEnd() || (heldAtEnd() && !ReadStops::of(m_player)->wasPauseAsked());
}

bool MainWindow::Private::heldAtEnd() const
{
    if (keepsStoppedPlace())
        return false;   // its disk stopped, whatever mpv calls it
    // Within this of the end, paused, Play starts the file again: a seek
    // past the end while paused stops on the last frame without mpv calling
    // it the end, and there is nothing left to play.
    // Only the last file is held there: paused this close to the end of any
    // other, Play plays on and the next file follows. Nor near a length
    // that is an estimate, which grows to the place as playback or a skip
    // passes it (a raw MPEG-4 film's, estimated short): paused there, Play
    // started the film again (mpv says where the true end is: isAtEnd()).
    constexpr double kEndSlack = 0.25;
    const bool atEnd = m_player->isAtEnd()
        || (!m_playlist->hasNext() && m_player->isPaused() && m_player->duration() > 0
            && !m_player->isLengthEstimated() && m_player->duration() - m_player->position() < kEndSlack);
    return !m_player->isIdle() && atEnd;
}

void MainWindow::Private::togglePlayPause()
{
    if (keepsStoppedPlace()) {
        pauseWhileStopped(m_stopped.waiting && !m_stopped.paused);
        return;
    }
    // Paused near the counted end of a recording that has been written past
    // since (a raw video film, its length counted from what was there):
    // not its end. The length is an estimate again, and Play plays on.
    // Before, paused at the written edge of a recording, Play started it
    // again from 0:00. So too where a skip there landed on that end and
    // held it (a held Right, or quick presses, cut to what was written:
    // MpvPlayer::seekTo()), not where mpv played to its end.
    if (heldAtEnd() && !m_player->playedToEnd() && m_player->lengthGrew())
        m_controls->setAtEnd(heldAtEnd());
    if (heldAtEnd()) {
        // The last file ended and waits on its last frame: play it again.
        playFromStart();
        return;
    }
    if (m_download)
        return;   // it plays once it is here; a pause now would show nowhere
    if (!nothingLoaded()) {
        m_player->togglePause();
        return;
    }
    // Nothing loaded: after the last file ended, start the list again;
    // with no list yet, ask for files.
    if (m_playlist->isEmpty()) {
        // Not while a folder just opened is still being read (a slow network
        // drive): its first film plays by itself once it is found, and a
        // pause now would show nowhere, as for a download above. (If the
        // list was emptied by hand meanwhile, Play works once more is in.)
        if (!filesStillComing() && !m_filesOnTheWay)
            q->showOpenDialog();
        return;
    }
    if (m_stopped.over && m_playlist->current() == m_stopped.path) {
        // The last of the list, whose disk stopped again as it opened there,
        // so that mpv no longer holds it: Play tries again, from its place.
        m_stopped.ended = true;
        m_loadPending = true;
        pauseWhileStopped(false);
        return;
    }
    startAfresh();
    m_playlist->setCurrentIndex(0);
    playCurrent();
}

void MainWindow::playNext()
{
    startuptrace::mark("next pressed");
    showControls();
    if (d->movingOnByItself()) {
        // Pressed as the file ended, while the list was already on its way
        // to the next one (the file that ended still on screen): this Next
        // is that same move, not one more. Pressed again now, it is.
        d->m_afterEnd = {};
        return;
    }
    if (d->m_playlist->next())
        d->playCurrent();
}

void MainWindow::Private::playPrevious()
{
    showControls();
    if (movingOnByItself()) {
        // Pressed as the file ended, while the list was already on its way
        // to the next one: meant in the file that ended, at its end. As in
        // that file below: more than 3 s in, it plays again from its start;
        // else the file before it, if there is one.
        const double endedAt = m_afterEnd.fromAt;
        const MoveBack from = moveBackFrom();
        m_afterEnd = {};
        if (!m_playlist->previous())
            return;
        if (endedAt <= kRestartThreshold)
            m_playlist->previous();
        playCurrentBack(from);
        return;
    }
    m_skippedAsItOpens = 0.0;   // still opening, and the first: from its start
    // A film whose disk stopped: as while it played, from its place.
    if ((place() > kRestartThreshold || !m_playlist->hasPrevious()) && goToWhileStopped(0))
        return;
    const bool loaded = !m_player->isIdle();
    if (listFinished()) {
        // The list has finished on the last file's last frame: Previous
        // plays the file before it at once, as it would have while that
        // file played its last seconds. A single file plays again.
        const MoveBack from = moveBackFrom();
        if (m_playlist->previous())
            playCurrentBack(from);
        else
            playFromStart();
        return;
    }
    if (loaded && place() > kRestartThreshold) {
        if (m_player->canSeek())
            m_player->seek(0);
        else
            playFromStart();
        return;
    }
    const MoveBack from = moveBackFrom();
    if (m_playlist->previous()) {
        playCurrentBack(from);
        return;
    }
    if (loaded) {
        if (m_player->canSeek())
            m_player->seek(0);
        else
            playFromStart();
    }
}

void MainWindow::Private::playPreviousItem()
{
    showControls();
    if (movingOnByItself()) {
        // Meant in the file that just ended: the item before that one. With
        // none, the list goes on as it was.
        const MoveBack from = moveBackFrom();
        m_afterEnd = {};
        const int ended = m_playlist->currentIndex() - 1;
        if (ended > 0 && m_playlist->setCurrentIndex(ended - 1))
            playCurrentBack(from);
        return;
    }
    const MoveBack from = moveBackFrom();
    if (m_playlist->previous())
        playCurrentBack(from);
}

void MainWindow::Private::playFromStart()
{
    if (m_player->canSeek()) {
        m_resumedAt = 0.0;
        m_player->seek(0);
        m_player->play();
        playNewVersion(0);
        return;
    }
    // In a file that can't be seeked in, a seek to the start would end it
    // (MpvPlayer::canSeek()): open it again.
    playCurrent();
}

void MainWindow::Private::playNewVersion(double from)
{
    const QString path = m_playlist->current();
    missing::versionLater(q, path, [this, path, from, load = m_player->loadSerial()](
                                          const std::optional<missing::Version> &now) {
        // Another file asked for since, or this one opened again already
        // (Space pressed twice).
        if (m_playlist->current() != path || m_player->loadSerial() != load)
            return;
        if (!now || !m_openedVersion || *now == *m_openedVersion)
            return;
        if (m_seekBarHeld) {
            // Opening it would take the bar out of the hand that drags it.
            m_newVersionWaits = true;
            return;
        }
        if (keepsStoppedPlace())
            return;   // its disk stopped: opened again as that answers (playOnFromStop())
        qInfo("Changed since it was opened, so it is opened again: %s", qPrintable(path));
        // On a slow disk the old one may have played on from there by now, or
        // be at its end again, or have failed there.
        const double at = heldAtEnd() || m_player->isIdle() ? from : m_player->position();
        const bool paused = m_player->isPauseAsked() && !pausedByItsEnd();
        playCurrent();
        m_resumeAt = std::max(0.0, at);
        m_resumePath = path;
        m_resumeInNewVersion = true;
        if (paused)
            m_player->pause();
    });
}

void MainWindow::Private::startOverIfPastTheEnd(double length)
{
    if (length <= 0 || m_player->isStarting() || m_player->isLengthEstimated())
        return;   // not said yet
    const double at = std::exchange(m_resumedAt, 0.0);
    if (at > 0 && m_stopped.reopened) {
        // A stop from now on is one of this version, with its own length.
        ReadStops::of(m_player)->opensAgain({}, 0.0);
        m_stopped.length = length;
        if (at >= length)
            m_stopped = {};
    }
    if (at < length)
        return;
    // Shorter than the version before, which ended, or was at that place:
    // there is no such place in it.
    const bool paused = m_player->isPauseAsked() && !pausedByItsEnd();
    m_player->seek(0);
    if (!paused)
        m_player->play();
}

void MainWindow::playRow(int row)
{
    if (d->m_playlist->setCurrentIndex(row)) {
        d->startAfresh();
        d->playCurrent();
    }
}

void MainWindow::Private::seekBy(double seconds)
{
    if (goToWhileStopped(place() + seconds)) {
        showControls();
        return;
    }
    if (m_loadPending && m_resumeAt >= 0 && m_resumePath == m_playlist->current()) {
        // The file is being opened again, to play on from a place of its own
        // (Left twice at the end of one that changed): from that place.
        m_resumeAt = std::max(0.0, m_resumeAt + seconds);
        showControls();
        return;
    }
    if (m_loadPending && !m_download) {
        // The film asked for is still opening (a slow drive takes seconds),
        // and mpv takes no seek in it yet: it goes once the film has loaded
        // (onFileLoaded()). Not one meant in the film that just ended, nor
        // the repeats of a key held down (also from that film on): nothing
        // shows how far they go, and the film would start minutes in.
        // (Left right after Right is another key.)
        const bool held = m_seekKeyClock.isValid() && m_seekKeyClock.elapsed() < kKeyRepeatMs
                          && (seconds < 0) == m_seekKeyBack;
        m_seekKeyBack = seconds < 0;
        m_seekKeyClock.start();
        if (!held && !movingOnByItself())
            m_skippedAsItOpens = std::max(0.0, m_skippedAsItOpens + seconds);
        showControls();
        return;
    }
    if (m_player->isIdle())
        return;
    if (!m_player->canSeek()) {
        // Any seek would end playback in this file: it plays on, and says why.
        sayOfFilm(SayWhen::AtOnce, tr("This file can't be skipped through"), kCantSeekMessageMs);
        showControls();
        return;
    }
    // Exact, so 5 seconds is 5 seconds: a keyframe seek can jump 10 s or
    // more on ordinary movie files, or not move at all. But a key held down
    // repeats every 30-90 ms, faster than an exact seek can finish on big
    // files, so within a burst the seeks go to keyframes (a picture at each
    // step, docs/seeking.md), and once the key is let go the last one lands
    // exactly: holding Right for ten repeats goes exactly 50 s.
    const bool repeat = m_seekKeyClock.isValid() && m_seekKeyClock.elapsed() < kSeekBurstMs;
    // A separate press that comes before the last seek is done (a 4K file
    // with keyframes far apart: an exact seek takes half a second to
    // seconds) goes to a keyframe first, which shows at once, and the exact
    // seek follows as soon as that picture is there (MpvPlayer paces them).
    // As exact seeks alone, each press replaced the one before before it
    // showed anything, and the picture stood still for as long as the taps
    // went on (docs/seeking.md). On ordinary files a seek is done well
    // before the next press, and every press is just exact.
    const bool overtakes = !repeat && m_player->isSeeking();
    const double target = m_player->position() + seconds;
    const bool playAgain = seconds < 0 && playsOnFromTheEnd(target), meetsEnd = seconds < 0 && mayMeetTheEnd(target);
    m_seekKeyClock.start();
    m_seekKeyBack = seconds < 0;
    m_resumedAt = 0.0;
    m_player->seekRelative(seconds, !repeat && !overtakes);
    if (playAgain || meetsEnd)
        m_player->play();
    if (playAgain)
        playNewVersion(target);
    if (repeat) {
        m_seekSettleTimer->start();
    } else if (overtakes) {
        m_seekSettleTimer->stop();
        m_player->finishSeek();
    }
    showControls();
}

void MainWindow::Private::setVolumeLevel(double volume)
{
    volume = std::clamp(volume, 0.0, 100.0);
    m_volume = volume;
    // Muted as last asked, not as mpv last reported: an M a moment before
    // isn't reported yet, and the sound stayed off after the slider moved
    // (the second look at #476).
    if (m_player->isMuteAsked() && volume > 0) {
        m_player->setMuted(false);
        m_controls->setMuted(false);
        m_actMute->setChecked(false);
        QSettings().setValue(QLatin1String(kMutedKey), false);
    }
    m_player->setVolume(volume);
    m_controls->setVolume(volume);
    m_saveVolumeTimer->start();   // saved once the slider settles
}

void MainWindow::Private::saveVolume()
{
    QSettings().setValue(QLatin1String(kVolumeKey), m_volume);
    // A level that stood (the save waits for the slider to settle), not one
    // passed on the way down to 0: Mute brings it back from 0.
    if (m_volume > 0)
        m_comebackVolume = m_volume;
}

void MainWindow::Private::showVolumeMessage()
{
    m_controls->showVolume(int(std::lround(m_volume)), false);
}

void MainWindow::changeVolume(double delta)
{
    // From the level last asked for, not the one mpv last reported, so quick
    // repeated steps all count.
    setVolumeLevel(d->m_volume + delta);
    d->showVolumeMessage();
    showControls();
}

void MainWindow::Private::toggleMute()
{
    if (m_volume <= 0) {
        // At 0 the button shows a muted speaker, and muting or unmuting
        // alone left it silent and unchanged, however often it was pressed:
        // it brings the sound back instead, as a speaker that shows muted
        // promises (and unmutes, if mpv was muted too). The menu's Mute,
        // ticked by this press, goes back to mpv's word: not muted.
        setVolumeLevel(std::max(m_comebackVolume, kComebackFloor));
        m_actMute->setChecked(false);
        showVolumeMessage();
        showControls();
        return;
    }
    // The other way from the last ask, not from mpv's last report: M twice
    // within its report's time muted twice (the second look at #476).
    const bool mute = !m_player->isMuteAsked();
    m_player->setMuted(mute);
    m_controls->setMuted(mute);
    m_actMute->setChecked(mute);
    QSettings().setValue(QLatin1String(kMutedKey), mute);   // for the next start
    m_controls->showVolume(int(std::lround(m_volume)), mute);
    showControls();
}

void MainWindow::toggleFullscreen()
{
    if (isFullScreen()) {
        leaveFullscreen();
        return;
    }
    d->m_wasMaximized = isMaximized();
    showFullScreen();
}

void MainWindow::leaveFullscreen()
{
    if (!isFullScreen())
        return;
    if (d->m_wasMaximized)
        showMaximized();
    else
        showNormal();
}

void MainWindow::setPlaylistVisible(bool visible)
{
    const bool hadFocus = d->m_panel->isAncestorOf(QApplication::focusWidget());
    d->applyPlaylistVisible(visible);
    // Remembered for the next start, as the app starts (useAppDefaults()).
    if (d->m_rememberPanel)
        QSettings().setValue(QLatin1String(kPlaylistOpenKey), visible);
    if (visible)
        d->m_panel->revealCurrent();
    else if (hadFocus)
        d->m_area->setFocus();
    showControls();
}

void MainWindow::Private::applyPlaylistVisible(bool visible)
{
    m_panel->setVisible(visible);
    if (m_sizer)
        m_sizer->setSidePanel(visible ? kPanelWidth : 0);
    m_controls->setPlaylistVisible(visible);
    m_actPlaylist->setChecked(visible);
    layoutOverlays();
}

bool MainWindow::Private::panelOpen() const
{
    // Not isVisible(): before the window is first shown nothing in it is
    // visible, and the panel restored open (useAppDefaults()) must take its
    // part from the first layout on.
    return !m_panel->isHidden();
}

void MainWindow::togglePlaylist()
{
    setPlaylistVisible(!d->panelOpen());
}

void MainWindow::Private::clearPlaylist()
{
    // A folder still being read adds nothing more; Undo reads it again.
    std::vector<ClearedList::Resume> resume;
    if (m_scan) {
        ClearedList::Resume r;
        r.request = m_scan->request;
        const QPersistentModelIndex before = placeBefore(r.request);
        r.beforeRow = before.isValid() ? before.row() : -1;
        if (m_scan->added > 0) {
            r.request.skip = m_scan->added;
            const QPersistentModelIndex after = placeAfter(m_scan->recent);
            r.afterRow = after.isValid() ? after.row() : -1;
        }
        resume.push_back(r);
    }
    for (const AddRequest &request : m_queue) {
        ClearedList::Resume r;
        r.request = request;
        // Files whose look at the disk is late: that answer is dropped with
        // the rest (stopScans()); Undo reads them in the background, as a
        // folder.
        if (r.request.kind == AddRequest::Kind::Looking)
            r.request.kind = AddRequest::Kind::Read;
        const QPersistentModelIndex before = placeBefore(request);
        r.beforeRow = before.isValid() ? before.row() : -1;
        resume.push_back(r);
    }
    stopScans();
    // A folder opened from outside cleared before its first file: no more
    // black.
    endOutsideWaitIfDone();
    if (m_playlist->isEmpty())
        return;
    const bool loaded = !nothingLoaded();
    m_cleared.resume = std::move(resume);
    m_cleared.files = m_playlist->files();
    m_cleared.current = m_playlist->currentIndex();
    m_cleared.loaded = loaded;
    m_cleared.position = loaded && (keepsStoppedPlace() || !m_player->isIdle()) ? place() : 0.0;
    m_cleared.paused = loaded && (keepsStoppedPlace() ? m_stopped.paused : m_player->isPaused());
    m_clearedUntil = QDeadlineTimer(uitiming::ms(ControlBar::kUndoMs), Qt::PreciseTimer);
    m_loadPending = false;
    endDownloadWait();
    m_playlist->clear();
    m_player->stop();
    settleIfIdle();
    m_fitUndoOffered = false;   // the newest offer: the bar shows one
    m_controls->endAllMessages();
    m_controls->showUndo(tr("Playlist cleared"));
    updateUndo();
}

void MainWindow::undoFit()
{
    // The bar's offer goes only if it is the Fit's: a cleared playlist's
    // stays, with its own time and its undo.
    // A playlist cleared just before the Fit takes the bar again.
    const bool offered = std::exchange(d->m_fitUndoOffered, false);
    d->m_sizer->undoFit();
    if (offered)
        d->endFitUndoOffer();
    d->updateUndo();
}

void MainWindow::Private::endFitUndoOffer()
{
    m_fitUndoOffered = false;
    if (!m_cleared.files.isEmpty() && !m_clearedUntil.hasExpired()) {
        m_controls->showUndoUntil(tr("Playlist cleared"), m_clearedUntil);
    } else {
        // Its time ran out under the Fit's offer.
        m_cleared = {};
        m_controls->hideUndo();
    }
}

void MainWindow::undoLast()
{
    // The bar's offer first (the newer of the two), so the button and
    // Ctrl+Z undo the same: a Fit after the Clear, before the list; the
    // list cleared after a Fit, before the Fit.
    if (d->m_fitUndoOffered && d->m_sizer->canUndoFit())
        undoFit();
    else if (!d->m_cleared.files.isEmpty())
        undoClear();
    else
        undoFit();
}

void MainWindow::Private::updateUndo()
{
    const bool cleared = !m_cleared.files.isEmpty();
    const bool fit = m_sizer->canUndoFit();
    const bool fitFirst = fit && (m_fitUndoOffered || !cleared);
    m_actUndoFit->setEnabled(fit);
    m_actUndo->setEnabled(cleared || fit);
    m_actUndo->setText(fitFirst ? tr("Undo Fit") : tr("Undo Clear Playlist"));
}

void MainWindow::Private::undoClear()
{
    if (m_cleared.files.isEmpty())
        return;
    const ClearedList cleared = std::exchange(m_cleared, {});
    m_fitUndoOffered = false;   // the bar's offer goes, whichever it was
    m_controls->hideUndo();
    updateUndo();
    // Whatever was opened since goes after the list that comes back.
    const bool sincePlaying = !nothingLoaded();
    const int sinceCurrent = m_playlist->currentIndex();
    // A folder opened since whose first files haven't come yet would
    // replace the list that comes back: it is read again, after it (and
    // after the rest of what was being read when it was cleared), as an
    // add. Nothing of it was added, so nothing is read twice but its first
    // folder.
    std::optional<AddRequest> openedSince;
    if (replacePending()) {
        if (m_scan) {
            openedSince = m_scan->request;
            m_scan->scan->stop();
            m_scan->scan->deleteLater();
            m_scan.reset();
        } else {
            // Files whose look at the disk is late: they still wait for it,
            // after the list that comes back.
            openedSince = m_queue.front();
            m_queue.pop_front();
        }
        openedSince->replace = false;
    }
    // Put back in front of what was opened since, rather than replacing
    // it all: a folder opened since and still being read keeps its place
    // (the files it added, files added after it), so it stays whole.
    m_playlist->insert(0, cleared.files);
    // A folder that was still being read when the list was cleared: read
    // the rest of it (and what waited for it), before anything opened since.
    std::deque<AddRequest> resume;
    for (const ClearedList::Resume &r : cleared.resume) {
        AddRequest request = r.request;
        request.replace = false;
        request.before = r.beforeRow >= 0 ? QPersistentModelIndex(m_playlist->index(r.beforeRow)) : QPersistentModelIndex();
        request.later.clear();
        request.after = r.afterRow >= 0 ? QPersistentModelIndex(m_playlist->index(r.afterRow)) : QPersistentModelIndex();
        request.playNow = false;   // Undo brings back what played, below
        resume.push_back(request);
    }
    if (openedSince)
        resume.push_back(*openedSince);
    if (!resume.empty()) {
        // Next in turn (after a folder opened since, if one is being read).
        m_queue.insert(m_queue.begin(), resume.begin(), resume.end());
        QTimer::singleShot(0, q, [this] {
            runQueue();
            runQuickWaiting();
        });
        updateBusyCursor();
    }
    if (sincePlaying && sinceCurrent >= 0) {
        // Something new plays already: leave it playing.
        m_playlist->setCurrentIndex(int(cleared.files.size()) + sinceCurrent);
        return;
    }
    m_playlist->setCurrentIndex(std::max(0, cleared.current));
    if (!cleared.loaded)
        return;
    startAfresh();
    playCurrent();
    // Set after playCurrent(), which drops any earlier way back: this one is
    // for the load it has just asked for.
    m_resumeAt = cleared.position;
    m_resumePath = m_playlist->current();
    if (cleared.paused)
        m_player->pause();
}

void MainWindow::showRestored()
{
    d->m_sizer->showRestored();
}

void MainWindow::showForFile(const QString &firstFile)
{
    // The header of a file on a fast disk is read in a few ms; the window
    // doesn't wait longer than this for a slow one.
    constexpr int kProbeMs = 250;
    QSize video;
    if (media::hasMediaExtension(firstFile)) {
        startuptrace::mark("first video's size looked up");
        video = videoprobe::displaySize(firstFile, kProbeMs);
        startuptrace::mark("first video's size known",
                           video.isValid() ? QStringLiteral("%1x%2").arg(video.width()).arg(video.height())
                                           : QStringLiteral("unknown"));
    }
    // Not laid out until it is shown: laid out now, the picture's widget
    // (placed by layoutOverlays(), not by a layout) included, so that Fit
    // measures what is around it as it will be.
    if (QLayout *l = layout())
        l->activate();
    d->layoutOverlays();
    d->m_sizer->showFittedTo(video);
}

void MainWindow::Private::fitWindowToVideo()
{
    if (!hasPicture())
        return;
    if (m_vrToggleAsked || m_vrFinder->isAsked()
        || (m_vrSizeWait->isActive() && m_player->loadSerial() == m_vrSizeLoad)) {
        m_fitAfterVrSize = true;   // once the view's size is known
        showControls();
        return;
    }
    // The controls and the playlist float over the video, so the video area
    // is the whole client area: Fit counts only the window's frame.
    m_sizer->fit();
    showControls();
}

void MainWindow::setAutoFit(bool on)
{
    d->m_actAutoFit->setChecked(on);
    QSettings().setValue(QLatin1String(kAutoFitKey), on);
    d->m_sizer->setAutoFit(on);
}

void MainWindow::Private::toggleVrViewIfAsked()
{
    // (No picture: a song, or a film whose disk stopped before its first one,
    // which is opened again: playOnFromStop().)
    if (!m_vrToggleAsked || !m_player->isVideoSizeSettled() || !hasPicture())
        return;
    // What the file opened as comes first, so V is the other picture, as it
    // is a moment later. The player asks mpv that as the file loads
    // (MpvPlayer::readVrView()), and on a busy computer hears it after the
    // picture's size: mpv answers in turn, so it is known once this is.
    m_player->readMpvProperty(QStringLiteral("vf"), q, [this, file = m_player->fileGeneration()](const QVariant &) {
        if (!m_vrToggleAsked || !m_player->isVideoSizeSettled() || !hasPicture() || file != m_player->fileGeneration())
            return;
        // The viewer's own choice for it from before waits for the size of
        // its frames (VrFinder::consider()): storedFrameSizeKnown().
        if (m_player->storedFrameSize().isEmpty() && vrview::viewerChose(m_player->currentFile()))
            return;
        m_vrToggleAsked = false;
        toggleVrView();
        // Fit pressed meanwhile: once the view's size is known, or now if
        // there is no view to wait for.
        if (!m_vrSizeWait->isActive() && std::exchange(m_fitAfterVrSize, false))
            fitWindowToVideo();
    });
}

void MainWindow::Private::toggleVrView()
{
    // The menu item has checked itself already: what it shows is the
    // player's, which says each change (vrViewChanged()).
    if (nothingLoaded()) {   // the list was cleared as the look for V went on (VrFinder::answered())
        m_actVrView->setChecked(false);
        return;
    }
    if (m_vrToggleAsked || !m_player->isVideoSizeSettled() || m_player->isIdle()) {
        // The file asked for (Next), or to be opened again once its disk
        // answers, shows no picture yet: the view is made from its frames,
        // whose size isn't known, so the press waits.
        m_actVrView->setChecked(m_player->isVrViewOn());
        m_vrToggleAsked = !m_vrToggleAsked;
        // (Of the film asked for: it goes as another is.)
        m_controls->showFilmMessage(m_vrToggleAsked ? tr("VR view: changes as the video appears")
                                                    : tr("VR view: left as the video opens"));
        if (!m_vrToggleAsked && std::exchange(m_fitAfterVrSize, false))
            fitWindowToVideo();
        return;
    }
    const bool on = !m_player->isVrViewOn();
    vrview::Layout as;
    if (m_vrFinder->isAsked()) {   // pressed again before it came on
        m_vrFinder->forgetAsked();
        m_actVrView->setChecked(false);
        m_controls->showMessage(tr("VR view off: shown as stored"));
        if (std::exchange(m_fitAfterVrSize, false))
            fitWindowToVideo();
        return;
    }
    if (on && !m_vrFinder->flatView(&as)) {
        m_actVrView->setChecked(false);   // until it is: VrFinder::answered() comes here again
        m_controls->showMessage(tr("VR view: looking at how this file is stored"));
        return;
    }
    if (!m_player->setVrView(on, as)) {
        m_actVrView->setChecked(m_player->isVrViewOn());
        return;
    }
    m_actVrView->setChecked(on);
    m_vrChoice = m_player->vrLayout();
    m_vrChoiceFile = m_player->fileGeneration();
    noteVrChoice();
    m_vrSizeLoad = m_player->loadSerial();
    m_vrSizeWait->start();
    // The window keeps its size, as for any change of picture (rule 1 of
    // docs/sizing.md); Fit fits it to the view.
    if (on)
        sayVrViewOn(SayWhen::AtOnce);
    else
        sayOfFilm(SayWhen::AtOnce, tr("VR view off: shown as stored"), ControlBar::kMessageMs);
}

void MainWindow::Private::correctVrView(const vrview::Layout &layout, const QSize &frame)
{
    if (m_player->isVrViewOn()) {   // how it opens again, too
        m_vrChoice = layout;
        m_vrChoiceFile = m_player->fileGeneration();
        noteVrChoice();
    }
    // By the button, for the view shown, and left so since.
    const bool fitted = m_sizer->canUndoFit()
                        && sizing::mpvFillsFramebuffer(m_player->videoSize(), m_sizer->lastFit().framebuffer,
                                                       m_player->videoSourceHeight());
    // (Asked for as it is, on or off, the player only puts the layout right.)
    if (!m_player->setVrView(m_player->isVrViewOn(), layout))
        return;
    m_controls->endMessage(std::exchange(m_vrMessage, QString()));
    sayVrViewOn(SayWhen::AfterFailure);
    // The window keeps its size here too; one that Fit gave its size fits
    // the new view, if that is of another size.
    if (vrshader::viewSize(layout, frame) == m_player->videoSize())
        return;
    m_vrSizeLoad = m_player->loadSerial();
    m_vrSizeWait->start();
    if (fitted)
        m_fitAfterVrSize = true;
}

void MainWindow::Private::sayVrViewOn(SayWhen when)
{
    // What it shows, and how to look round it.
    m_vrMessage = tr("Flat VR view: %1. Drag to look around; V shows it as stored")
                      .arg(vrview::describe(m_player->vrLayout()));
    sayOfFilm(when, m_vrMessage, ControlBar::kMessageMs, QString(), tr("Flat VR view: drag to look around"));
}

void MainWindow::Private::noteVrChoice()
{
    // Seen so each time this file opens again while the player runs, with
    // frames of this size (a file put in its place is another): once mpv
    // has said that size, which it does as the file's picture settles.
    const QSize stored = m_player->storedFrameSize();
    if (m_vrChoiceFile != m_player->fileGeneration() || stored.isEmpty())
        return;
    vrview::noteViewersChoice(m_player->currentFile(), stored, m_vrChoice);
    m_vrChoiceFile = 0;
}

void MainWindow::turnVrView(double right, double up)
{
    if (!d->m_player->isVrViewOn())
        return;
    const bool turned = d->m_player->turnVrView(right, up);
    const QString where = vrview::describe(d->m_player->vrLook());
    d->sayOfFilm(SayWhen::AtOnce,
              turned ? tr("Looking %1").arg(where) : tr("Looking %1: the picture goes no further").arg(where),
              ControlBar::kMessageMs);
}

void MainWindow::Private::dragVrView(const QMouseEvent *event)
{
    // Each event comes twice (the filter on the picture and the one on the
    // whole app): the second finds nothing left to do.
    switch (event->type()) {
    case QEvent::MouseButtonPress:
        if (event->button() == Qt::LeftButton) {
            m_vrHold = {};
            m_vrHold.held = m_player->isVrViewOn();
            m_vrHold.at = event->position();
        }
        break;
    case QEvent::MouseMove:
        if (!m_vrHold.held)
            break;
        if (!(event->buttons() & Qt::LeftButton)) {   // let go where nobody said so
            m_vrHold = {};
            break;
        }
        if (!m_vrHold.dragged) {
            if ((event->position() - m_vrHold.at).manhattanLength() < QApplication::startDragDistance())
                break;   // a hand that clicks isn't quite still
            m_vrHold.dragged = true;
            m_vrHold.clickDue = false;
            m_clickTimer->stop();
        }
        m_player->dragVrView(m_vrHold.at, event->position(), m_video->size());
        m_vrHold.at = event->position();
        break;
    case QEvent::MouseButtonRelease:
        if (event->button() == Qt::LeftButton && std::exchange(m_vrHold, {}).clickDue)
            togglePlayPause();
        break;
    default:
        break;
    }
}

void MainWindow::pictureClicked()
{
    // Still held on a flat VR view, it may yet become a drag.
    if (d->m_vrHold.held)
        d->m_vrHold.clickDue = true;
    else
        togglePlayPause();
}

// ---------------------------------------------------------------------------
// Playback flow

void MainWindow::Private::sayOfFilm(SayWhen when, const QString &text, int ms, const QString &name, const QString &shortText)
{
    // Another film was asked for since, or the list was cleared: mpv's word
    // on the one before (that it opened as a VR video) can come after that.
    if (m_loadPending || m_player->currentFile() != m_playlist->current())
        return;
    m_controls->showFilmMessage(text, ms, name, shortText, when);
}

void MainWindow::Private::playCurrent()
{
    const QString path = m_playlist->current();
    if (path.isEmpty())
        return;
    // What was said of the film before goes with it, and this one's name
    // shows.
    m_controls->endFilmMessages();
    // Whatever asks for a file now, it is not the list moving on by itself
    // (playCurrentAfterEnd() says so again after this).
    m_afterEnd = {};
    // Nor a move back (playCurrentBack() says so again after this).
    m_back = {};
    // A check on the file before is of no use now.
    ++m_goneCheck;
    m_goneCheckPath.clear();
    m_goneCheckWaits = false;
    endStoppedWait();
    ++m_versionLook;
    m_openedVersion.reset();
    m_waitingForMore = false;
    m_endedPaused = false;
    // Something plays now (a row picked, Play, Next, a new list): files that
    // were waiting to start no longer do, so none starts by itself later,
    // after the person's own Stop.
    m_heldStarts.clear();
    // Another file asked for (Next pressed before the file Undo brought back
    // had loaded): Undo's way back is for that file's own load, so a late
    // report that it loaded must not seek this one.
    m_resumeAt = -1;
    m_resumePath.clear();
    m_resumeInNewVersion = false;
    m_newVersionWaits = false;
    m_resumedAt = 0.0;
    m_skippedAsItOpens = 0.0;
    // One line per file, for scripted runs (--exit-on-end) and bug reports.
    qInfo("Playing %d/%d: %s", m_playlist->currentIndex() + 1, m_playlist->count(), qPrintable(path));
    // A song follows a song (its card or its cover shows, or one was on
    // its way): updatePictureState() keeps a card up across the change.
    m_afterSong = m_soundCard || m_videoTrack == MpvPlayer::VideoTrack::Still || (m_loadPending && m_afterSong);
    m_loadPending = true;
    m_videoTrack.reset();   // known once it loads
    m_pictureTimer->start();   // the new file's picture is a moment away
    // Seek keys pressed in the last file: their exact landing was for it
    // (MpvPlayer::load() drops its seeks), and the first press in this one
    // is a press of its own, not part of their burst.
    m_seekSettleTimer->stop();
    m_seekKeyClock.invalidate();
    endDownloadWait();
    m_vrToggleAsked = false;   // V, and a Fit after it, were for the last file
    m_vrFinder->forgetAsked();   // else its answer turns the view on for this one
    m_fitAfterVrSize = false;
    m_vrSizeWait->stop();   // else it ends as this one's size comes, and takes a Fit pressed for it
    if (cloudfiles::isCloudOnly(path)) {
        waitForDownload(path);
        return;
    }
    missing::versionLater(q, path, [this, look = m_versionLook, asked = QDateTime::currentMSecsSinceEpoch()](
                                          std::optional<missing::Version> version) {
        if (look != m_versionLook)
            return;
        // Written since it was asked for: mpv may have opened it before that
        // or after. Taken for another, it is opened once more at most.
        if (version && version->modified >= asked && version->modified <= QDateTime::currentMSecsSinceEpoch())
            version->size = -1;
        m_openedVersion = version;
    });
    m_player->load(path);
    m_player->play();
    // The window fitted to the new video before its first picture shows,
    // rather than that picture shown at the last one's size, then the
    // window resized, black, to fit it (WindowSizer::fitAhead()).
    if (q->isVisible() && media::hasMediaExtension(path)) {
        videoprobe::displaySizeLater(path, q, [this, path, load = m_player->loadSerial()](const QSize &video) {
            if (video.isValid() && m_player->loadSerial() == load && !m_player->isVideoSizeSettled()
                && m_playlist->current() == path)
                m_sizer->fitAhead(video);
        });
    }
    updatePictureState();   // a sound file's card goes with it
    updateNavigation();
    updateNowPlaying();
}

void MainWindow::Private::waitForDownload(const QString &path)
{
    qInfo("Not on this computer yet, being downloaded: %s", qPrintable(path));
    m_player->stop();
    m_player->play();   // not paused once it is here, whatever the last file was
    m_download = new cloudfiles::Download(path, q);
    connect(m_download, &cloudfiles::Download::progressed, q, [this] { showDownload(); });
    connect(m_download, &cloudfiles::Download::finished, q, [this, path] {
        qInfo("Downloaded: %s", qPrintable(path));
        if (m_playlist->current() != path) {
            endDownloadWait();   // the list was replaced, and its new files are still to come
            return;
        }
        // Undo's way back into it (undoClear()), and a move back that asked
        // for it (playCurrentBack()), which playCurrent() drops: it may
        // still turn out not to play.
        const double resumeAt = m_resumeAt;
        const QString resumePath = m_resumePath;
        MoveBack back = m_back;
        const bool paused = m_player->isPaused();
        playCurrent();
        m_resumeAt = resumeAt;
        m_resumePath = resumePath;
        m_back = std::move(back);
        if (paused)
            m_player->pause();
    });
    connect(m_download, &cloudfiles::Download::failed, q, [this, path](const QString &why) {
        endDownloadWait();
        m_loadPending = false;
        m_stopped = {};   // opened again after its disk stopped: no longer waited for
        onLoadFailed(path, tr("it couldn't be downloaded (%1)").arg(why));
        settleIfIdle();
        if (!moveOnBack(path))
            advanceOrFinish();
    });
    const QString name = QFileInfo(path).fileName();
    q->setWindowTitle(tr("%1 — Video Player").arg(name));
    m_controls->setDuration(0);
    m_controls->setPosition(0);
    updatePictureState();
    updateNavigation();
    updateNowPlaying();
    showControls();
}

void MainWindow::Private::endDownloadWait()
{
    if (!m_download)
        return;
    // Later: this may be its own signal's doing.
    m_download->disconnect(q);
    m_download->deleteLater();
    m_download = nullptr;
}

void MainWindow::Private::showDownload()
{
    if (!m_download)
        return;
    const QString path = m_download->path();
    const QString service = cloudfiles::serviceName(path);
    const double fraction = m_download->fraction();
    const qint64 size = QFileInfo(path).size();   // known without its contents
    QString detail = fraction < 0
        ? tr("%1 to download").arg(QLocale().formattedDataSize(size, 1, QLocale::DataSizeTraditionalFormat))
        : tr("%1 % of %2").arg(int(fraction * 100))
              .arg(QLocale().formattedDataSize(size, 1, QLocale::DataSizeTraditionalFormat));
    detail += QLatin1Char('\n');
    if (m_download->isStalled())
#ifdef Q_OS_MACOS
        detail += tr("Nothing has come for a while: is this Mac online?");
#else
        detail += tr("Nothing has come for a while: is this computer online?");
#endif
    else if (m_playlist->count() > 1)
        detail += tr("It plays when it's here. You can pick another file meanwhile.");
    else
        detail += tr("It plays when it's here.");
    m_empty->showFetching(service.isEmpty() ? tr("Downloading %1").arg(QFileInfo(path).fileName())
                                            : tr("Downloading %1 from %2").arg(QFileInfo(path).fileName(), service),
                          detail, fraction);
}

void MainWindow::Private::playCurrentAfterEnd(const QString &ended, double endedAt)
{
    // Paused as the file ended, the person's Pause holds: the next file
    // waits at its start, as a film paused at its end waits on its last
    // frame. A song ends while paused where a film doesn't: mpv ends a
    // sound's file once its last sound is queued for the output, so a seek
    // while paused into its last fifth of a second or so (the bar clicked
    // or dragged to the end, Right or End near it), or a Pause pressed as
    // the last sound was queued, ended it, and the next file played.
    const bool paused = m_endedPaused;
    playCurrent();
    if (!m_loadPending)
        return;   // nothing was asked for
    if (paused)
        m_player->pause();
    m_afterEnd = {m_playlist->current(), ended, endedAt, {}};
    m_afterEnd.since.start();
}

bool MainWindow::Private::movingOnByItself() const
{
    // The control bar names the file it moved on to at once, while the
    // picture of the file that ended stays until the new one has loaded.
    // A press in the first moment was meant in the file that ended: too
    // quick to be an answer to the new name. Later, on a slow drive or
    // share where the new file takes seconds to load, it answers that
    // name (a Next skips that file), and once the file has loaded it is
    // meant in it anyway. Only while that file is still the one asked
    // for, and the one that ended is still right before it.
    if (m_afterEnd.to.isEmpty() || !m_loadPending || !m_afterEnd.since.isValid()
        || m_afterEnd.since.elapsed() > kMoveOnGraceMs)
        return false;
    const int row = m_playlist->currentIndex();
    return m_playlist->current() == m_afterEnd.to && m_player->requestedFile() == m_afterEnd.to
           && row > 0 && m_playlist->fileAt(row - 1) == m_afterEnd.from;
}

MainWindow::Private::MoveBack MainWindow::Private::moveBackFrom() const
{
    MoveBack from;
    from.fromRow = m_playlist->currentIndex();
    from.from = m_playlist->current();
    if (!m_back.to.isEmpty() && m_back.to == from.from && m_loadPending) {
        // A move back still on its way (Up pressed twice in a row): where
        // that one started, if it has to go back there.
        from = m_back;
        from.to.clear();
        return from;
    }
    // Its file plays, or is asked for and on its way (the list moving on by
    // itself, a Next just pressed): back there, it plays again. Not one
    // that is stopped, or that couldn't play: that stays so.
    if (m_player->requestedFile() == from.from && (m_loadPending || !m_player->isIdle())) {
        from.playing = true;
        from.paused = keepsStoppedPlace() ? m_stopped.paused : m_player->isPaused();
        // Where it stands, once it has loaded (until then the place is
        // the last file's).
        if (keepsStoppedPlace() || (!m_loadPending && m_player->currentFile() == from.from))
            from.fromAt = place();
    }
    return from;
}

void MainWindow::Private::playCurrentBack(MoveBack from)
{
    playCurrent();
    if (!m_loadPending)
        return;   // nothing was asked for (waiting for a download is asked)
    from.to = m_playlist->current();
    from.firstAt = 0.0;   // that of a file before it, passed already
    m_back = std::move(from);
}

bool MainWindow::Private::moveOnBack(const QString &failed)
{
    if (m_back.to.isEmpty() || m_back.to != failed || m_playlist->current() != failed)
        return false;
    const MoveBack back = std::exchange(m_back, {});
    if (m_playlist->previous()) {
        // The file before it: the move goes on, from the same start, past
        // as many in a row as can't play.
        qInfo("Going back past %s, which can't play", qPrintable(failed));
        playCurrentBack(back);
        return true;
    }
    // The first file of the list: back where the move started. Rows may
    // have moved meanwhile: the same file, where it is now.
    int row = back.fromRow;
    if (m_playlist->fileAt(row) != back.from)
        row = int(m_playlist->files().indexOf(back.from));
    if (row < 0 || row == m_playlist->currentIndex())
        return false;   // gone from the list: on from here, as ever
    qInfo("Nothing before %s, which can't play: back to %s", qPrintable(failed), qPrintable(back.from));
    m_playlist->setCurrentIndex(row);
    if (!back.playing) {
        // It was stopped there, and stays so: the screen says of it again.
        updateTitle();
        updatePictureState();
        return true;
    }
    playCurrent();
    // Set after playCurrent(), which drops any earlier way back: where it
    // stood, as Undo does (onFileLoaded()), and paused if it was.
    if (back.fromAt > 0) {
        m_resumeAt = back.fromAt;
        m_resumePath = back.from;
    }
    if (back.paused)
        m_player->pause();
    return true;
}

void MainWindow::Private::onPlayedSince(double seconds)
{
    // The file a move back asked for plays: its time moves on. Any end of
    // it from now on, even a failure part way in, moves forward, as at any
    // file's end. (Only its own time: until it has loaded, the time said
    // may still be the last file's.)
    if (m_back.to.isEmpty() || seconds <= 0 || m_loadPending || m_player->isStarting()
        || m_player->currentFile() != m_back.to)
        return;
    // One time alone may be no playing. A download cut off a moment ago is
    // held at its end, in case more of it comes; with nothing in it to play,
    // mpv looks for a last picture there, and its time says the film's whole
    // length, and stays. That was taken for playing, and when the file then
    // failed, the list went forward again (where mpv met the end only after
    // that hold: a busy computer).
    if (m_back.firstAt <= 0)
        m_back.firstAt = seconds;
    else if (seconds != m_back.firstAt)
        m_back = {};
}

void MainWindow::Private::advanceOrFinish()
{
    const QString ended = m_playlist->current();
    const double endedAt = m_player->position();
    if (m_playlist->next()) {
        playCurrentAfterEnd(ended, endedAt);
        return;
    }
    if (isReadingFolders()) {
        m_waitingForMore = true;   // the next file found plays
        return;
    }
    if (m_exitOnEnd)
        finishScriptedRun();
}

void MainWindow::Private::finishScriptedRun()
{
    qInfo("End of the list: %s", m_anyFailed ? "a file failed to play" : "every file played to its end");
    QApplication::exit(m_anyFailed ? 1 : 0);
}

void MainWindow::Private::onFileLoaded(const QString &path)
{
    // A file before the one asked for has loaded, even the same file (see
    // onEndOfFile()): the one asked for, and Undo's way back to where it
    // was, are still to come.
    if (m_player->isStarting())
        return;
    m_loadPending = false;
    // A move back that asked for it holds on (onPlayedSince()): a file can
    // open and still hold nothing to play, as a download cut off after its
    // index, which then fails.
    m_playlist->clearFailed(path);   // it plays after all
    m_controls->endFailure(path);
    // Undo of a cleared list: back where it was, in that file only (not in
    // the next one, if it failed to load or Next was pressed meanwhile).
    // This event can arrive after Next has already asked mpv for the next
    // file; a seek sent then would land in that file, so only seek while
    // this file is still the one asked for.
    if (m_resumeAt > 0 && path == m_resumePath && m_player->requestedFile() == path) {
        m_player->seek(m_resumeAt);
        if (m_resumeInNewVersion)
            m_resumedAt = m_resumeAt;
        startOverIfPastTheEnd(m_player->duration());
    }
    m_resumeAt = -1;
    m_resumePath.clear();
    const double skipped = std::exchange(m_skippedAsItOpens, 0.0);
    if (skipped > 0 && m_player->requestedFile() == path)
        m_player->seekRelative(skipped, true);
    if (m_stopped.reopened && path == m_stopped.path)
        m_stopped.loaded.start();
    // Whether a picture is to come at all, if mpv has said yet (else
    // videoTrackKnown(), a moment later): a song shows its card at once
    // (updatePictureState()).
    m_videoTrack = m_player->videoTrack();
    m_pictureTimer->start();
    updateTitle();
    updatePictureState();
    updateNowPlaying();
    // The controls, with the new file's name, show for a moment: in full
    // screen that is the only place the name appears.
    showControls();
}

void MainWindow::Private::onReachedEnd()
{
    // The file played to its end and stays on its last frame (MpvPlayer's
    // hold at end, set for the last file of the list): files may have been
    // added after it since.
    if (keepsStoppedPlace())
        return;   // its disk stopped, and a skip had mpv go to the end (onStoppedDiskTried())
    if (m_playlist->hasNext() && m_player->currentFile() == m_playlist->current()) {
        advanceOrFinish();
        return;
    }
    updateNavigation();
    showControls();
    if (isReadingFolders()) {
        m_waitingForMore = true;   // the next file found plays
        return;
    }
    if (m_exitOnEnd)
        finishScriptedRun();
}

void MainWindow::Private::updateNowPlaying()
{
    m_mediaKeysTimer->start();
    if (nothingLoaded() || m_playlist->currentIndex() < 0) {
        m_controls->setNowPlaying(QString());
        return;
    }
    const QString path = m_playlist->current();
    const QString name = QFileInfo(path).fileName().isEmpty() ? path : QFileInfo(path).fileName();
    QString text = m_playlist->count() > 1
                       ? tr("%1 of %2 · %3").arg(m_playlist->currentIndex() + 1).arg(m_playlist->count()).arg(name)
                       : name;
    // A VR video shown flat says so, beside its name (V shows it as stored).
    if (m_player->isVrViewOn() && m_player->currentFile() == path)
        text = tr("%1 · flat VR view").arg(text);
    m_controls->setNowPlaying(text, name);
}

void MainWindow::Private::updateMediaKeys()
{
    mediakeys::NowPlaying now;
    now.loaded = !nothingLoaded() && m_playlist->currentIndex() >= 0;
    if (now.loaded) {
        const QString path = m_playlist->current();
        const QString name = QFileInfo(path).fileName();
        now.title = name.isEmpty() ? path : name;
        now.playing = m_stopped.waiting ? !m_stopped.paused : !m_player->isPaused();
        now.video = m_keepAwake->state().movingPicture;
        now.duration = keepsStoppedPlace() ? m_stopped.length : m_player->duration();
        now.position = place();
    }
    now.canPlay = now.loaded || !m_playlist->isEmpty();
    now.hasNext = m_actNext->isEnabled();
    now.hasPrevious = m_actPrevious->isEnabled();
    m_mediaKeys->setNowPlaying(now);
}

void MainWindow::Private::onMediaCommand(mediakeys::Command command)
{
    using mediakeys::Command;
    // With nothing to play, the window's Space asks for files; a key
    // pressed in another app must not put up a file dialog.
    if (nothingLoaded() && m_playlist->isEmpty())
        return;
    // The same as the window's own key for it: the same rules, and a
    // disabled Next (the last file) does nothing here either. Nothing
    // here changes the window's size.
    switch (command) {
    case Command::Play: m_actPlay->trigger(); break;
    case Command::Pause: m_actPause->trigger(); break;
    case Command::PlayPause: m_actPlayPause->trigger(); break;
    case Command::Next: m_actNext->trigger(); break;
    case Command::Previous: m_actPrevious->trigger(); break;
    }
}

void MainWindow::Private::onEndOfFile(MpvPlayer::EndReason reason, const QString &path)
{
    // While the file asked for last hasn't started, an end is of a file
    // before it, even of the same file: Undo of a Clear asks for the file
    // that was stopped again, and on a busy computer mpv's word that it
    // stopped can come after that. It says nothing of the file asked for.
    const bool ofCurrent = path == m_playlist->current() && !m_player->isStarting();
    if (ofCurrent && reason == MpvPlayer::EndReason::Eof && m_stopped.waiting && m_stopped.path == path) {
        // Its disk stopped giving its data: nothing moves on until that
        // answers, or the wait is over (onReadStopped()). A file is on its
        // way meanwhile, as far as the window shows.
        m_stopped.ended = true;
        m_loadPending = true;
        return;
    }
    if (ofCurrent && reason == MpvPlayer::EndReason::Error && isWaitedFor()) {
        // The disk answered, and stopped again before the film had opened,
        // or before it had a picture or sound to play (its stop may have
        // been said already, onReadStopped()): the same wait goes on, from
        // the next try.
        qInfo("It could not be opened again yet: %s", qPrintable(path));
        if (!m_stopped.waiting)
            m_stopped.paused = m_player->isPauseAsked();
        m_stopped.ended = true;
        m_stopped.diskFailed = true;
        m_loadPending = true;
        waitForDisk(false);
        return;
    }
    if (ofCurrent) {
        m_loadPending = false;
        settleIfIdle();
    }
    updateTitle();
    // Stop/Redirect happen when we replace the file ourselves; only a file
    // that ran to its end (or failed) moves the playlist on, and only if it
    // is still the current entry (not one from a list just replaced).
    if (reason != MpvPlayer::EndReason::Eof && reason != MpvPlayer::EndReason::Error)
        return;
    if (!ofCurrent)
        return;
    // Kept until a file is asked for (playCurrent()): the list may go on
    // later, once the disk has said whether the files after it are there,
    // or once a folder still being read gives the next file.
    // By the pause last asked for, not mpv's last word: a Play pressed in
    // the moment the file ended (a paused song taken to its end) reaches
    // mpv, or is said by it, only after the end, and is the person's last
    // word.
    m_endedPaused = m_player->isPauseAsked();
    // Opened by a move back and can't play: the move goes on back, past it
    // (the files after it that may be gone too say nothing of that way).
    if (reason == MpvPlayer::EndReason::Error && moveOnBack(path))
        return;
    if (!m_goneCheckPath.isEmpty() && m_goneCheckPath == path) {
        // It may be no longer there, and the files after it with it: the
        // list goes on once the disk has said (onGoneChecked()), passing
        // over in one step, with one note, those that are gone too.
        m_goneCheckWaits = true;
        return;
    }
    advanceOrFinish();
}

void MainWindow::Private::onLoadFailed(const QString &path, const QString &message)
{
    // Its disk stopped again as it opened: it waits on (onEndOfFile()).
    if (isWaitedFor() && path == m_stopped.path && !m_player->isStarting())
        return;
    m_anyFailed = true;
    const QString name = QFileInfo(path).fileName();
    const QString shown = name.isEmpty() ? path : name;
    m_controls->showFailure(path, tr("Can't play %1: %2").arg(shown, message), shown);
    // The list's last film: no other one's start takes away what was still to
    // be said of it. (Of a film before it, a slow drive can say so late.)
    // Only now: ended first, one that shows gave way to what waits under it
    // ("Added 3 files"), which this failure then replaced before it was read.
    if (path == m_playlist->current())
        m_controls->endFilmMessages();
    m_playlist->setFailed(path, message);   // marked in the playlist, with why
    qWarning("Can't play %s: %s", qPrintable(path), qPrintable(message));
    // Gone, not just unreadable: the files after it may be gone with it (a
    // folder moved, a drive pulled out).
    if (path == m_playlist->current() && !m_player->isStarting() && missing::isLocal(path)
        && message == MpvPlayer::goneReason())
        checkGone(path, false);
}

void MainWindow::Private::onFileIncomplete(const QString &path)
{
    // Its data ended early: a file cut short, or one whose drive or folder
    // went away while it played (a USB stick pulled out, a network share
    // that dropped, the folder moved), which mpv sees the same way. The
    // disk says which (onGoneChecked()).
    if (m_stopped.waiting && m_stopped.path == path) {
        m_stopped.cutShort = true;   // or its disk stopped: that is asked first
        return;
    }
    m_stopped = {};   // an earlier stop's words are not for this
    if (path == m_playlist->current() && !m_player->isStarting() && missing::isLocal(path)) {
        checkGone(path, true);
        return;
    }
    showCutShort(path);
}

void MainWindow::Private::onReadStopped(const QString &path, double at, qint64 readTo)
{
    if (!missing::isLocal(path)) {
        // No disk to try: a link ends there (saysDiskStopped()).
        if (readTo >= 0)
            showCutShort(path);
        return;
    }
    if (path != m_playlist->current() || m_player->isStarting() || keepsStoppedPlace())
        return;
    // Opened again and stopped before it played on, the tries go on as
    // before; else it is a stop of its own.
    if (!m_stopped.reopened || m_stopped.path != path || at > m_stopped.at + kSameStopSeconds) {
        m_stopped = {};
        m_stopped.path = path;
        m_stopped.length = m_player->duration();
        m_stopped.version = m_openedVersion;
        m_stopped.since.start();
    } else if (m_stopped.loaded.isValid() && m_stopped.loaded.elapsed() > uitiming::ms(kPlayedAgainMs)
               && !std::exchange(m_stopped.waitedAfresh, true)) {
        // Once: on a disk so slow that only opening it takes that long, a
        // damaged film would be opened again without end.
        m_stopped.since.start();
    }
    // mpv pauses the last of the list, held where it ends, by itself.
    m_stopped.paused = m_player->isPauseAsked()
                       && (m_playlist->hasNext() || ReadStops::of(m_player)->wasPauseAsked());
    // (Opened again and stopped before its place: that place stays. mpv takes
    // it to an earlier one if the disk stopped before its length was read.)
    m_stopped.at = m_stopped.reopened ? std::max(at, m_stopped.at) : at;
    m_stopped.stoppedAt = m_stopped.at;
    m_stopped.readTo = readTo;
    m_stopped.unsure = readTo < 0;
    m_stopped.cutShort = false;
    m_stopped.ended = false;   // until mpv says so (onEndOfFile())
    qWarning("Stopped at %.1f s of %.1f s, its data no longer given: %s", at, m_stopped.length, qPrintable(path));
    waitForDisk();
}

void MainWindow::Private::onDiskHangs(const QString &path, double at, bool opened)
{
    if (path != m_playlist->current() || keepsStoppedPlace())
        return;
    const QString name = QFileInfo(path).fileName();
    endHangMessage();
    m_hangMessage = opened ? stoppedAtText(name, at)
                           : tr("%1 can't open yet: its disk or network folder doesn't answer. It opens once that does")
                                 .arg(name);
    m_controls->showFilmMessage(m_hangMessage, kDiskWaitMessageMs, name);
    showControls();
}

void MainWindow::Private::endHangMessage()
{
    if (!m_hangMessage.isEmpty())
        m_controls->endMessage(std::exchange(m_hangMessage, QString()));
}

QString MainWindow::Private::stoppedAtText(const QString &name, double at) const
{
    return tr("%1 stopped at %2: its disk or network folder doesn't answer. It plays on once that does")
        .arg(name, ControlBar::formatTime(at));
}

void MainWindow::Private::waitForDisk(bool tryNow)
{
    endHangMessage();   // it answered, with an error: its own message says so
    m_stopped.waiting = true;
    m_stopped.over = false;
    // Neither a try still on its way nor the look after the last wait
    // (giveUpOnStopped()) says anything of this one.
    m_diskTryRuns = false;
    ++m_goneCheck;
    m_goneCheckPath.clear();
    m_goneCheckWaits = false;
    showPaused();
    showStoppedPlace();
    m_stoppedTimer->start(uitiming::ms(kDiskTryMs));
    if (tryNow)
        tryStoppedDisk();
    else
        sayStopped();
}

bool MainWindow::Private::keepsStoppedPlace() const
{
    return m_stopped.waiting
           || (m_stopped.over && !m_player->isIdle() && !m_loadPending && m_playlist->current() == m_stopped.path);
}

double MainWindow::Private::place() const
{
    return keepsStoppedPlace() || isOpeningFromStop() ? m_stopped.at : m_player->position();
}

void MainWindow::Private::showStoppedPlace()
{
    m_controls->setAtEnd(false);
    m_controls->setDuration(m_stopped.length);
    m_controls->setPosition(m_stopped.at);
    m_mediaKeysTimer->start();
}

void MainWindow::Private::showPaused()
{
    m_controls->setPaused(m_stopped.waiting ? m_stopped.paused : m_player->isPaused() || m_player->isIdle());
}

bool MainWindow::Private::isWaitedFor() const
{
    return (m_stopped.waiting || m_stopped.reopened) && m_playlist->current() == m_stopped.path;
}

bool MainWindow::Private::isOpeningFromStop() const
{
    return m_stopped.reopened && !m_stopped.waiting && !m_stopped.loaded.isValid()
           && m_playlist->current() == m_stopped.path;
}

bool MainWindow::Private::goToWhileStopped(double seconds)
{
    if (isOpeningFromStop()) {
        // On its way: it plays on from there instead (onFileLoaded()).
        m_stopped.at = std::clamp(seconds, 0.0, std::max(0.0, m_stopped.length));
        m_resumeAt = m_stopped.at;
        return true;
    }
    if (!keepsStoppedPlace()) {
        // Opened again, and skipped in: wherever it stops now, that is
        // another stop.
        if (m_stopped.reopened)
            m_stopped = {};
        return false;
    }
    const double from = m_stopped.at;
    m_stopped.at = std::clamp(seconds, 0.0, std::max(0.0, m_stopped.length));
    m_stopped.readTo = -1;   // the disk is tried about there
    // Not known to have stopped, its disk still asked, and nothing to play
    // was found there: nor is there further on. So if the disk answers, that
    // is its end still, and a whole film isn't opened again for it (the bar
    // dragged on, past the last keyframe of a recording).
    if (m_stopped.waiting && m_stopped.unsure && !m_stopped.diskFailed && m_stopped.at >= from) {
        m_stopped.skippedOn = true;
        showStoppedPlace();
        return true;
    }
    // Wherever it ended, it is to play from there.
    m_stopped.unsure = false;
    m_stopped.reopened = false;
    m_stopped.since.start();
    if (m_stopped.waiting)
        showStoppedPlace();
    else
        waitForDisk();
    return true;
}

void MainWindow::Private::pauseWhileStopped(bool paused)
{
    m_stopped.paused = paused;
    if (m_stopped.waiting) {
        showPaused();
        m_mediaKeysTimer->start();
    } else if (!paused) {
        m_stopped.since.start();
        waitForDisk();
    }
    showControls();
}

void MainWindow::Private::tryStoppedDisk()
{
    if (!m_stopped.waiting)
        return;
    if (m_stopped.since.elapsed() > uitiming::ms(kDiskWaitMs)) {
        giveUpOnStopped();
        return;
    }
    // Said once a try has failed, or hasn't answered for a while: a film that
    // plays on at once needs no word.
    if (m_diskTryRuns) {
        if (m_diskTrySince.elapsed() > uitiming::ms(kDiskSlowMs)) {
            m_stopped.diskFailed = true;
            sayStopped();
        }
        return;
    }
    m_diskTryRuns = true;
    m_diskTrySince.start();
    m_stopped.changed = false;   // until it says so
    missing::versionLater(q, m_stopped.path, [this, number = ++m_diskTry](const std::optional<missing::Version> &now) {
        if (number != m_diskTry)
            return;
        m_stopped.changed = now && now->there && m_stopped.version && !(*now == *m_stopped.version);
        const double part = m_stopped.length > 0 ? m_stopped.at / m_stopped.length : 0.0;
        ReadStops::tryLater(q, m_stopped.path, m_stopped.readTo, part, [this, number](bool reads) {
            if (number == m_diskTry)
                onStoppedDiskTried(reads);
        });
    });
}

void MainWindow::Private::onStoppedDiskTried(bool reads)
{
    m_diskTryRuns = false;
    if (!m_stopped.waiting || m_playlist->current() != m_stopped.path)
        return;
    if (!reads) {
        m_stopped.diskFailed = true;
        sayStopped();
        return;
    }
    // It may have ended there; or, opened again there, with the disk answering
    // all along, it ended there again: there is no more of it to play. (One
    // that is damaged, or whose last picture stands for longer than those
    // before it.) Not where the file was written over: what was opened ends
    // anywhere then, and the new version plays on (but not out of the hand
    // that drags the bar: playNewVersion()).
    const bool newVersion = m_stopped.changed && !m_stopped.reopened && !m_seekBarHeld;
    if ((m_stopped.unsure || m_stopped.reopened) && !m_stopped.diskFailed && !newVersion)
        takeStopAsEnd();
    else
        playOnFromStop();
}

void MainWindow::Private::sayStopped()
{
    const QString name = QFileInfo(m_stopped.path).fileName();
    if (!m_stopped.message.isEmpty())
        return;
    m_stopped.message = (m_stopped.changed
                             ? tr("%1 stopped at %2: its file has changed and can't be played yet. It plays on once it can")
                                   .arg(name, ControlBar::formatTime(m_stopped.stoppedAt))
                             : stoppedAtText(name, m_stopped.stoppedAt));
    // Until it plays on or the wait is over (endStoppedWait()).
    m_controls->showMessage(m_stopped.message, kDiskWaitMessageMs, name);
    showControls();
}

void MainWindow::Private::playOnFromStop()
{
    // Opened again, not only sought in: the system's hold on a file of a
    // network folder that dropped can be dead for good.
    StoppedRead stopped = m_stopped;
    qInfo("The disk answers again: %s plays on from %.1f s", qPrintable(stopped.path), stopped.at);
    // V pressed as it was opened before, and a Fit after it, still count: it
    // couldn't be opened then (toggleVrView()).
    const bool vrAsked = m_vrToggleAsked, fitAsked = m_vrToggleAsked && m_fitAfterVrSize;
    playCurrent();   // ends the wait
    m_vrToggleAsked = vrAsked;
    m_fitAfterVrSize = fitAsked;
    m_sizer->opensAgain();
    ReadStops::of(m_player)->opensAgain(stopped.path, stopped.length);
    m_resumeAt = stopped.at;
    m_resumePath = stopped.path;
    m_resumeInNewVersion = stopped.changed;
    if (stopped.paused)
        m_player->pause();
    stopped.waiting = false;
    stopped.ended = false;
    stopped.reopened = true;
    stopped.loaded.invalidate();
    stopped.message.clear();
    m_stopped = std::move(stopped);
    // If it stops there again, by whether the disk fails again.
    m_stopped.diskFailed = false;
}

void MainWindow::Private::sayDiskStopped()
{
    const QString name = QFileInfo(m_stopped.path).fileName();
    const QString at = ControlBar::formatTime(m_stopped.stoppedAt);
    m_anyFailed = true;
    const QString why = m_stopped.changed ? tr("its file has changed and can't be played as it is now")
                                          : tr("its disk or network folder stopped answering");
    m_playlist->setFailed(m_stopped.path, tr("it stopped at %1: %2").arg(at, why));
    m_controls->showFailure(m_stopped.path, tr("%1 stopped at %2: %3").arg(name, at, why), name);
    qWarning("Stopped at %.1f s, %s: %s", m_stopped.stoppedAt,
             m_stopped.changed ? "changed, and not to be played" : "its disk no longer answers", qPrintable(m_stopped.path));
}

void MainWindow::Private::giveUpOnStopped()
{
    StoppedRead stopped = m_stopped;
    const bool noAnswer = m_diskTryRuns;   // the last try, a second ago or more, still waits for the disk
    endStoppedWait();
    m_endedPaused = stopped.paused;   // as in onEndOfFile()
    if (stopped.ended) {
        m_loadPending = false;
        settleIfIdle();
    }
    // (Held as the last of the list, it goes on to what came after it since,
    // as at its end: onReachedEnd().)
    const bool advance = std::exchange(stopped.ended, false) || m_playlist->hasNext() || isReadingFolders() || m_exitOnEnd;
    stopped.waiting = false;
    stopped.over = true;
    stopped.reopened = false;
    stopped.diskFailed = true;
    stopped.message.clear();
    m_stopped = std::move(stopped);
    showPaused();
    if (noAnswer) {
        // Nor would it say whether the file is still there.
        sayDiskStopped();
        if (advance)
            advanceOrFinish();
        return;
    }
    // The disk may be gone, and the files after this one with it.
    checkGone(m_stopped.path, true);
    m_goneCheckWaits = advance;
}

void MainWindow::Private::takeStopAsEnd()
{
    // The bar let go further on as its disk was asked, and mpv, its hold on
    // the film's end gone with it, has ended the film: opened again, it goes
    // there, as it would have at once.
    if (m_stopped.ended && m_stopped.skippedOn && !m_stopped.reopened) {
        playOnFromStop();
        return;
    }
    const StoppedRead stopped = m_stopped;
    endStoppedWait();
    // Pause or Play pressed while its disk was asked holds, as at any end.
    // Play lets go of an end that is held, so it comes once that is said.
    const bool pausedBefore = ReadStops::of(m_player)->wasPauseAsked();
    if (stopped.paused && !pausedBefore)
        m_player->pause();
    const auto playIfAsked = [this, play = !stopped.paused && pausedBefore] {
        if (play)
            m_player->play();
    };
    showPaused();
    m_controls->setDuration(m_player->duration());
    if (!stopped.ended && stopped.skippedOn) {
        // Nor is a skip further on lost (the bar let go there): mpv, which
        // still holds the film, goes where it would have gone at once, and
        // plays on from there unless the person paused it (the last of the
        // list was paused by mpv, as it held its end).
        m_player->seekTo(stopped.at, true);
        if (!stopped.paused)
            m_player->play();
        return;
    }
    if (!stopped.ended) {
        m_controls->setPosition(m_player->position());
        if (m_player->isAtEnd()) {
            m_controls->setAtEnd(heldAtEnd());
            if (stopped.cutShort)
                onFileIncomplete(stopped.path);
            onReachedEnd();   // said while its disk was asked
        } else {
            ReadStops::of(m_player)->takeAsEnd();   // onReachedEnd()
        }
        playIfAsked();
        return;
    }
    playIfAsked();
    m_controls->setPosition(m_player->position());
    if (stopped.cutShort)
        onFileIncomplete(stopped.path);
    onEndOfFile(MpvPlayer::EndReason::Eof, stopped.path);
}

void MainWindow::Private::endStoppedWait()
{
    m_stoppedTimer->stop();
    ++m_diskTry;
    m_diskTryRuns = false;
    if (!m_stopped.message.isEmpty())
        m_controls->endMessage(m_stopped.message);
    m_stopped = {};
}

void MainWindow::Private::onWaitingForDownload(bool waiting, bool atEnd)
{
    // Playback has caught up with a file still being written (a download
    // or a copy): it waits for more, picture and time standing still, and
    // plays on as more comes (MpvPlayer::isWaitingForDownload()). Said for
    // as long as it waits; once it stops growing, it ends there as cut
    // short (onFileIncomplete()). Or, short of the end of one that has
    // just come whole, mpv makes sure it has ended (atEnd), for a moment.
    if (!waiting) {
        m_controls->endMessage(std::exchange(m_waitingMessage, QString()));
        return;
    }
    const QString name = QFileInfo(m_player->currentFile()).fileName();
    const QString text = atEnd ? tr("Making sure %1 has finished downloading").arg(name)
                               : tr("Waiting for more of %1 to download").arg(name);
    // From one to the other (a download that came whole as it waited for
    // more: MpvPlayer::readToTheEnd()): the first goes. Shown over it, it
    // was kept under the second, whose time a long timer can count as
    // shorter than the first's time left (Qt rounds a timer of 20 s or more
    // to whole seconds), and came back once the second had gone.
    if (text != m_waitingMessage)
        m_controls->endMessage(std::exchange(m_waitingMessage, text));
    sayOfFilm(SayWhen::AfterFailure, m_waitingMessage, kWaitingForDownloadMessageMs, name);
}

void MainWindow::Private::showCutShort(const QString &path)
{
    // Still so if it plays again.
    m_controls->showFailure(QString(), tr("%1 ended early: the file is cut short "
                                          "(an unfinished download or copy?)")
                                           .arg(QFileInfo(path).fileName()));
    qWarning("Ended early, the file is cut short: %s", qPrintable(path));
}

void MainWindow::Private::startAfresh()
{
    m_anyFailed = false;
    m_player->forgetEarlierFailures();
}

void MainWindow::Private::checkGone(const QString &path, bool whilePlaying)
{
    // Asked on a thread of its own: on a network share that has just
    // dropped, the answer can take as long as the system's network
    // timeout, and the window must not wait for it.
    const int row = m_playlist->currentIndex();
    const quint64 check = ++m_goneCheck;
    m_goneCheckPath = path;
    m_goneCheckWaits = false;
    const QStringList following = m_playlist->files().mid(row + 1);
    missing::checkLater(q, path, whilePlaying, following, kGoneLookAheadMs,
                        [this, check, path, whilePlaying, following](const missing::Run &run) {
                            if (check == m_goneCheck)
                                onGoneChecked(path, whilePlaying, following.mid(0, run.following), run);
                        });
}

void MainWindow::Private::onGoneChecked(const QString &path, bool whilePlaying, const QStringList &goneAfter,
                               const missing::Run &run)
{
    const bool advance = std::exchange(m_goneCheckWaits, false);
    m_goneCheckPath.clear();
    // Another entry is current now (the list was replaced or cleared): the
    // file's end says nothing of it, as onEndOfFile() would say.
    if (m_playlist->current() != path)
        return;
    // Rows above it may have been added, removed or moved meanwhile (the
    // answer can take a dropped share's network timeout): it is where it
    // is now. The files after it are those that still follow it.
    const int row = m_playlist->currentIndex();
    const QString name = QFileInfo(path).fileName();
    const bool diskStopped = whilePlaying && m_stopped.path == path && m_stopped.over;   // giveUpOnStopped()
    if (diskStopped && !run.gone) {
        sayDiskStopped();
    } else if (whilePlaying && !run.gone) {
        showCutShort(path);
    }
    if (whilePlaying && run.gone) {
        m_playlist->setFailed(path, tr("it stopped: the file is no longer there"));
        qWarning("Stopped, the file is no longer there: %s", qPrintable(path));
    }
    // The files after it that are gone too, as long as they are still the
    // ones right after it (files may have been added or moved meanwhile).
    QStringList skipped;
    if (advance && run.gone) {
        for (int i = 0; i < goneAfter.size() && m_playlist->fileAt(row + 1 + i) == goneAfter.at(i); ++i)
            skipped.append(goneAfter.at(i));
    }
    if (!skipped.isEmpty()) {
        m_anyFailed = true;
        m_playlist->setFailed(skipped, MpvPlayer::goneReason());
        m_playlist->setCurrentIndex(row + int(skipped.size()));   // the list goes on after them
        qWarning("Skipped %d files after %s: no longer there (%s to %s)", int(skipped.size()), qPrintable(path),
                 qPrintable(skipped.first()), qPrintable(skipped.last()));
    }
    if (run.gone) {
        const int more = int(skipped.size());
        QString note;
        if (whilePlaying && more > 0)
            note = tr("%1 stopped, and %Ln more were skipped: they are no longer there", nullptr, more).arg(name);
        else if (whilePlaying)
            note = tr("%1 stopped: the file is no longer there").arg(name);
        else if (more > 0)
            note = tr("Can't play %1 or %Ln more: they are no longer there", nullptr, more).arg(name);
        if (!note.isEmpty())
            m_controls->showFailure(path, note, name);
    }
    if (advance)
        advanceOrFinish();
}

void MainWindow::Private::onCurrentRemoved()
{
    // The playing entry was deleted from the list: go on with the one that
    // followed it, or stop if it was the last.
    if (nothingLoaded())
        return;
    if (m_playlist->currentIndex() >= 0) {
        playCurrent();
    } else {
        m_loadPending = false;
        endDownloadWait();
        m_controls->endFilmMessages();
        m_player->stop();
        settleIfIdle();
    }
}

void MainWindow::Private::settleIfIdle()
{
    // Nothing is on its way now. If mpv went idle while a file was still
    // on its way (one that failed, while the disk was asked why: that can
    // take a dropped share's network timeout), no idleChanged() comes to
    // start the idle timer: start it here, so the start screen shows if
    // nothing else is asked for meanwhile.
    if (m_player->isIdle())
        m_idleTimer->start();
}

void MainWindow::Private::updateTitle()
{
    // The next file is starting: keep the title until it does. mpv need
    // not be idle meanwhile, and its currentFile() is still the last file
    // that loaded, even one stopped before the list did.
    if (m_loadPending)
        return;
    const QString file = m_player->isIdle() ? QString() : m_player->currentFile();
    q->setWindowTitle(file.isEmpty() ? tr("Video Player")
                                  : tr("%1 — Video Player").arg(QFileInfo(file).fileName()));
}

void MainWindow::Private::updateNavigation()
{
    const bool loaded = !m_player->isIdle() || keepsStoppedPlace();
    m_controls->setHasNext(m_playlist->hasNext());
    m_controls->setHasPrevious(loaded || m_playlist->hasPrevious());
    m_actNext->setEnabled(m_playlist->hasNext());
    m_actPrevious->setEnabled(loaded || m_playlist->hasPrevious());
    // The last file of the list stops on its last frame instead of going
    // back to the start screen, so the ending can be seen again. Scripted
    // runs (--exit-on-end) let mpv finish it as before.
    m_player->setHoldAtEnd(!m_exitOnEnd && !m_playlist->hasNext());
    m_mediaKeysTimer->start();
}

bool MainWindow::Private::nothingLoaded() const
{
    return m_player->isIdle() && !m_loadPending;
}

bool MainWindow::Private::listFinished() const
{
    // The last file played to its end and is held on its last frame, or
    // where its disk stopped, no longer waited for.
    return !m_player->isIdle() && !m_loadPending && !m_stopped.waiting && (m_player->isAtEnd() || keepsStoppedPlace());
}

bool MainWindow::Private::hasPicture() const
{
    return !m_player->isIdle() && m_player->videoSize().isValid();
}

void MainWindow::Private::updatePictureState()
{
    // An Open button the keyboard is on may hide below (a file starts): the
    // keyboard then goes back to the video, not on to the seek bar, which
    // would hold the bar up for the whole film.
    const bool emptyHadFocus = m_empty->isAncestorOf(q->focusWidget());
    const bool picture = hasPicture();
    m_controls->setFitEnabled(picture);
    m_actFit->setEnabled(picture);
    // V counts from the moment a file is asked for, after a song too, which
    // leaves no picture meanwhile (toggleVrView()).
    m_actVrView->setEnabled(picture || (!nothingLoaded() && !m_download && (!m_player->isVideoSizeSettled() || m_player->isIdle())));
    // The black after a batch from outside lasts until a file is asked for
    // (then a file starting keeps it), or until nothing more is to come.
    if (m_outsideStillComing && !(nothingLoaded() && filesStillComing()))
        m_outsideStillComing = false;
    // Whatever shows below that is not the card of a file of sound alone
    // says so (showSoundCard() sets it again).
    const bool soundCardBefore = std::exchange(m_soundCard, false);
    if (m_download) {
        // The file asked for is not on this computer yet (waitForDownload()).
        showDownload();
        m_empty->show();
    } else if (nothingLoaded() && (m_filesOnTheWay || m_outsideStillComing)) {
        // Files opened from outside wait a moment for the rest of their
        // batch (ExternalOpen), or a folder of them is still being read:
        // black, as while a file starts, rather than a moment of "Drop
        // videos here" right after a double-click.
        m_empty->hide();
    } else if (nothingLoaded() && !m_playlist->isEmpty()) {
        // The list stopped with files in it (its last file couldn't be
        // played): the start screen would look as if the list were gone.
        showStoppedList();
        m_empty->show();
    } else if (nothingLoaded()) {
        m_empty->showWelcome();
        m_empty->show();
    } else if (m_player->isIdle() || m_loadPending) {
        // A file is starting: keep what is shown until it does. mpv need
        // not be idle meanwhile: Next stops the file before, and while the
        // next one opens (a second and more on a slow network drive) mpv
        // isn't idle, and the file before has no picture if its own hadn't
        // come yet.
        // After a song (its card, or its cover) the card shows, with the
        // name of the file now starting, if that is a song by its name: a
        // folder of songs goes from one name to the next, not through a
        // moment of black (the walk of 18 December). Not the old name: it
        // would stand for a file it isn't, a second and more on a slow
        // drive. A film by its name starts in black, as any film does, not
        // under "Audio"; what mpv finds as it loads settles it (below).
        // Any other card from before goes once mpv is on its way (not
        // idle): a stopped list's "Can't play", a download's. Black, as
        // while any file starts.
        const QString asked = m_player->requestedFile().isEmpty() ? m_player->currentFile()
                                                                  : m_player->requestedFile();
        if ((soundCardBefore || m_afterSong) && !media::hasVideoExtension(asked)) {
            showSoundCard(asked);
        } else if (!m_player->isIdle()) {
            m_empty->hide();
        }
    } else if (picture && m_player->isVideoSizeSettled()) {
        // This file's own picture (a film, a cover) shows.
        m_empty->hide();
    } else if ((soundCardBefore && m_videoTrack != MpvPlayer::VideoTrack::Moving)
               || (m_afterSong && m_videoTrack && *m_videoTrack != MpvPlayer::VideoTrack::Moving)) {
        // A song after a song (its card, or its cover): no picture that
        // moves, as mpv picked its tracks when it loaded. Its card shows
        // with no wait for a picture, until its cover, if it has one, shows:
        // at once if its card was up as it started, else once mpv has said
        // so. (A film after a song: black until its picture, as any film
        // starts. The first file, and one after a film, keep that wait too:
        // a picture that mpv finds only after the load would show the card
        // over the film's start.)
        showSoundCard(m_player->currentFile());
    } else if (picture || m_pictureTimer->isActive() || !m_player->isVideoSizeSettled()) {
        // A picture, or one still to come: until mpv has shown the file's
        // first picture, or found it has none (isVideoSizeSettled()), black,
        // as while any file starts. The 0.6 s wait alone was too short on a
        // busy computer: a film's first picture came 0.7 s after it loaded,
        // and the card of a file of sound alone, "Audio", flashed up over
        // the film until it did.
        m_empty->hide();
    } else {
        // Audio only (or no picture possible): show what plays.
        showSoundCard(m_player->currentFile());
    }
    // Under a song's card nothing of a picture shows: the last song's cover
    // would linger there until the next file's own picture, if any, came.
    m_video->setBlanked(m_soundCard);
    layoutOverlays();
    if (emptyHadFocus) {
        QWidget *f = q->focusWidget();
        if (!f || !f->isVisible() || !m_empty->isAncestorOf(f))
            m_area->setFocus(Qt::OtherFocusReason);
    }
}

void MainWindow::Private::showSoundCard(const QString &path)
{
    const QString name = QFileInfo(path).fileName();
    m_empty->showNowPlaying(name.isEmpty() ? path : name,
                            m_noVideoReason.isEmpty() ? tr("Audio") : m_noVideoReason);
    m_empty->show();
    m_soundCard = true;
    showControls();   // with no picture the controls stay up
}

void MainWindow::Private::showStoppedList()
{
    const int count = m_playlist->count();
    const QString path = m_playlist->current();
    const QString why = path.isEmpty() ? QString() : m_playlist->failureOf(path);
    // Space (and Play) starts the list from its first file (togglePlayPause()).
    const QString again = count > 1 ? tr("Space plays the playlist from the start") : tr("Space tries it again");
    // One file alone: Open is the likely next step, as on the start screen.
    const bool openButtons = count == 1;
    if (why.isEmpty()) {
        // No file is current (the playing last row was deleted), or it
        // stopped without a word of why.
        m_empty->showStoppedList(count == 1 ? tr("1 file in the playlist") : tr("%L1 files in the playlist").arg(count),
                                 again, openButtons);
        return;
    }
    const QString name = QFileInfo(path).fileName().isEmpty() ? path : QFileInfo(path).fileName();
    bool allFailed = count > 1;
    for (int row = 0; allFailed && row < count; ++row)
        allFailed = !m_playlist->failureOf(m_playlist->fileAt(row)).isEmpty();
    if (allFailed) {
        m_empty->showStoppedList(tr("Can't play any file in the playlist"),
                                 tr("%1: %2").arg(name, why) + QLatin1Char('\n') + again, openButtons);
        return;
    }
    // The reason reads as a sentence of its own here: "The file is no
    // longer there".
    QString sentence = why;
    sentence[0] = sentence.at(0).toUpper();
    m_empty->showStoppedList(tr("Can't play %1").arg(name), sentence + QLatin1Char('\n') + again, openButtons);
}

// ---------------------------------------------------------------------------
// Overlays: layout and fading

void MainWindow::Private::layoutOverlays()
{
    const QRect r = m_area->rect();
    // The open playlist stands beside the picture, not over it: the video
    // widget ends where the panel starts, so the whole picture shows, and
    // Fit sizes the picture's part of the window to the video
    // (WindowSizer::setSidePanel()).
    const int panelWidth = panelOpen() ? sizing::sidePanelWidth(r.width(), kPanelWidth) : 0;
    m_video->setGeometry(0, 0, r.width() - panelWidth, r.height());
    const int barHeight = m_controls->sizeHint().height();
    // In a narrow window the controls keep the full width, and the panel
    // stops above them, so play, previous and next stay in reach.
    const bool barUnderPanel = r.width() - panelWidth < m_controls->essentialWidth();
    if (panelOpen())
        m_panel->setGeometry(r.width() - panelWidth, 0, panelWidth,
                             barUnderPanel ? std::max(0, r.height() - barHeight) : r.height());
    m_controls->setGeometry(0, r.height() - barHeight, barUnderPanel ? r.width() : r.width() - panelWidth, barHeight);
    m_empty->setGeometry(0, 0, r.width() - panelWidth, std::max(0, r.height() - barHeight));
    m_dropZone->setGeometry(0, 0, r.width() - panelWidth, r.height());
}

void MainWindow::Private::showControls()
{
    m_area->unsetCursor();
    if (!m_controlsShown)
        fadeControls(true);
    m_hideTimer->start(uitiming::ms(kHideDelayMs));
}

bool MainWindow::Private::controlsMustStay() const
{
    if (m_player->isIdle() || m_player->isPaused() || !hasPicture())
        return true;
    if (m_controls->isInteracting())
        return true;
    // A message stands its time ("Left out notes.txt", "Added ..."): the
    // bar faded with it after 2 s (the walk of 17 December).
    if (m_controls->hasStandingMessage())
        return true;
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget())
        return true;
    const QPoint pos = m_area->mapFromGlobal(QCursor::pos());
    if (m_controls->isVisible() && m_controls->geometry().contains(pos))
        return true;
    if (m_panel->isVisible() && m_panel->geometry().contains(pos))
        return true;
    return false;
}

void MainWindow::Private::hideControlsIfIdle()
{
    if (controlsMustStay()) {
        m_hideTimer->start(uitiming::ms(kHideDelayMs));
        return;
    }
    fadeControls(false);
    // Hide the pointer too while it rests on the picture.
    if (m_area->rect().contains(m_area->mapFromGlobal(QCursor::pos())) && q->isActiveWindow())
        m_area->setCursor(Qt::BlankCursor);
}

void MainWindow::Private::fadeControls(bool show)
{
    m_controlsShown = show;
    m_fadeAnimation->stop();
    if (show)
        m_controls->show();
    m_fadeAnimation->setStartValue(m_fadeEffect->opacity());
    m_fadeAnimation->setEndValue(show ? 1.0 : 0.0);
    m_fadeAnimation->setDuration(uitiming::ms(show ? kFadeInMs : kFadeOutMs));
    m_fadeAnimation->start();
}

void MainWindow::Private::onMouseMoved(const QPoint &globalPos)
{
    if (globalPos == m_lastMousePos)
        return;   // some systems repeat a move without movement
    m_lastMousePos = globalPos;
    showControls();
}

// ---------------------------------------------------------------------------
// Events

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::Shortcut:
        // A media key of the window's (a key, not Space or N): acts here,
        // as the action itself would, unless it is the twin of the same
        // press the system passed on just before. MediaKeys knows when the
        // action is done: the twin that comes after counts from then.
        if (auto *action = qobject_cast<QAction *>(watched);
            action && !static_cast<QShortcutEvent *>(event)->isAmbiguous()
            && (action == d->m_actPlayPause || action == d->m_actPlay || action == d->m_actPause
                || action == d->m_actPrevious || action == d->m_actNext)) {
            using mediakeys::Command;
            std::optional<Command> command;
            switch (static_cast<QShortcutEvent *>(event)->key()[0].key()) {
            case Qt::Key_MediaTogglePlayPause: command = Command::PlayPause; break;
            case Qt::Key_MediaPlay: command = Command::Play; break;
            case Qt::Key_MediaPause: command = Command::Pause; break;
            case Qt::Key_MediaNext: command = Command::Next; break;
            case Qt::Key_MediaPrevious: command = Command::Previous; break;
            default: break;
            }
            if (command) {
                d->m_mediaKeys->windowKey(*command, [action] { action->activate(QAction::Trigger); });
                return true;
            }
        }
        break;
    case QEvent::MouseMove:
    case QEvent::HoverMove:
        if (auto *w = qobject_cast<QWidget *>(watched); w && w->window() == this)
            d->onMouseMoved(QCursor::pos());
        if (watched == d->m_video && event->type() == QEvent::MouseMove)
            dragVrView(static_cast<QMouseEvent *>(event));
        break;
    case QEvent::MouseButtonRelease:
        if (watched == d->m_video)
            dragVrView(static_cast<QMouseEvent *>(event));
        break;
    case QEvent::Resize:
        if (watched == d->m_area)
            d->layoutOverlays();
        break;
    case QEvent::KeyPress:
        // Tab with the controls faded out: back first, so Tab reaches them.
        if (auto *key = static_cast<QKeyEvent *>(event);
            (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)
            && qobject_cast<QWidget *>(watched) && static_cast<QWidget *>(watched)->window() == this)
            showControls();
        break;
    case QEvent::MouseButtonPress:
        // A click on the picture ends the keyboard's stay on the bar (which
        // keeps the bar from fading).
        if ((watched == d->m_video || watched == d->m_empty) && d->m_controls->hasKeyboardFocus())
            d->m_area->setFocus(Qt::MouseFocusReason);
        if ((watched == d->m_video || watched == d->m_empty)
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton && !d->m_player->isIdle()
            && !d->pressBringsWindowForward()) {
            // Wait to see whether it becomes a double click (fullscreen).
            d->m_clickTimer->start();
        }
        if (watched == d->m_video)
            dragVrView(static_cast<QMouseEvent *>(event));
        break;
    case QEvent::MouseButtonDblClick:
        if ((watched == d->m_video || watched == d->m_empty)
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            d->m_clickTimer->stop();
            d->m_vrHold = {};
            toggleFullscreen();
            return true;
        }
        break;
    default:
        break;
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::Private::pressBringsWindowForward() const
{
    // Asked twice for one press (the filter on the picture and the one on
    // the whole app): it changes nothing, so both get the same answer.
    return !q->isActiveWindow() || (m_activatedAt.isValid() && m_activatedAt.elapsed() < kBringForwardMs);
}

void MainWindow::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::WindowStateChange) {
        d->m_controls->setFullscreen(isFullScreen());
        d->m_actFullscreen->setChecked(isFullScreen());
        d->updateWindowItems();
    } else if (event->type() == QEvent::ActivationChange) {
        if (isActiveWindow())
            d->m_activatedAt.start();
        else
            d->m_activatedAt.invalidate();
    }
    QMainWindow::changeEvent(event);
}

void MainWindow::contextMenuEvent(QContextMenuEvent *event)
{
    d->m_clickTimer->stop();
    d->m_vrHold = {};
    QMenu *menu = d->buildContextMenu();
    menu->popup(event->globalPos());
    event->accept();
}

void MainWindow::wheelEvent(QWheelEvent *event)
{
    // Over the video: volume, 5 % per notch (trackpads add up small steps).
    // Moving the wheel or fingers away from you turns it up, as on the volume
    // slider: with macOS's natural scrolling the delta comes inverted.
    const int dy = event->angleDelta().y();
    d->m_wheelAccum += event->inverted() ? -dy : dy;
    const int notches = d->m_wheelAccum / 120;
    if (notches != 0) {
        d->m_wheelAccum -= notches * 120;
        changeVolume(notches * kVolumeStep);
    }
    event->accept();
}

void MainWindow::Private::showDropZone(bool show)
{
    m_dropZone->setVisible(show);
    if (show)
        m_dropZone->raise();
    m_panel->raise();   // the panel takes its own drops
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (localPaths(event->mimeData()).isEmpty())
        return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
    if (d->nothingLoaded()) {
        // Nothing to choose: the files will play.
        d->m_empty->setDragHighlight(true);
        return;
    }
    // Over a video: "Play now" or "Add to playlist", by where it is dropped.
    // Once the list has finished, what is dropped plays whichever half it
    // lands on (addPaths()): one panel then, "Play".
    d->m_dropZone->setSingle(d->listFinished());
    d->m_dropZone->setSortsBySize(d->sortsBySize());
    d->m_dropZone->setPointer(d->m_dropZone->mapFrom(this, event->position().toPoint()));
    d->showDropZone(true);
}

void MainWindow::dragMoveEvent(QDragMoveEvent *event)
{
    if (localPaths(event->mimeData()).isEmpty())
        return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
    if (d->m_dropZone->isVisible())
        d->m_dropZone->setPointer(d->m_dropZone->mapFrom(this, event->position().toPoint()));
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent *event)
{
    d->m_empty->setDragHighlight(false);
    d->showDropZone(false);
    QMainWindow::dragLeaveEvent(event);
}

void MainWindow::Private::takeKeyboardAfterDrop()
{
    // The keyboard on its resting place, the video, unless the person put
    // it on the bar or in the list: an Open button of the empty window
    // would take Space as its own click.
    QWidget *focus = q->focusWidget();
    if (!focus || !focus->isVisible() || m_empty->isAncestorOf(focus))
        m_area->setFocus(Qt::OtherFocusReason);
    // The app that started the drag is the one in front, with the keyboard:
    // the system hands neither to the window that takes a drop (Windows
    // doesn't; macOS doesn't when the drag came from another app). So the
    // window takes them, once the drop has returned to that app (Explorer
    // waits in its drag until then). raise(): the top of the stack (on a
    // Mac, in front of the other app's windows; on Linux without a window
    // manager nothing else restacks it). activateWindow(): the keyboard.
    // takeFront(): what the system asks more of an app in the background
    // (ui/ComeForward.h). Not while minimized: no drop lands there.
    QTimer::singleShot(0, q, [this] {
        if (!q->isVisible() || q->isMinimized())
            return;
        comeforward::takeFront(q);
        q->raise();
        q->activateWindow();
    });
}

void MainWindow::dropEvent(QDropEvent *event)
{
    const bool zone = d->m_dropZone->isVisible();
    const DropZone::Choice choice = d->m_dropZone->choiceAt(d->m_dropZone->mapFrom(this, event->position().toPoint()));
    d->m_empty->setDragHighlight(false);
    d->showDropZone(false);
    const QStringList paths = localPaths(event->mimeData());
    if (paths.isEmpty())
        return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
    // With nothing playing the files play. Over a video, the half it lands
    // on decides: "Play now" puts them right after the current file and
    // plays the first (the rest of the list stays), "Add to playlist" sorts
    // them in among the files still to come (Playlist::sortBySize()); files
    // in the list already are not listed again. Holding Shift (or Option
    // on a Mac) replaces the playlist, as before.
    const bool replace = event->modifiers() & (Qt::ShiftModifier | Qt::AltModifier);
    const bool playNow = zone && choice == DropZone::Choice::PlayNow;
    // The list has finished: one panel, "Play" (dragEnterEvent()).
    const bool play = zone && choice == DropZone::Choice::Play;
    // A drag from within the window (a row of the list) leaves it in front.
    if (!event->source())
        d->takeKeyboardAfterDrop();
    // The file manager that started the drag waits for the drop to return
    // (Windows): read the folders afterwards. The drop plays in a fixed order
    // (loose files, then folders, each by name), whichever item the drag
    // started from.
    QTimer::singleShot(0, this, [this, paths, replace, playNow, play] {
        const FolderScan::Order order = FolderScan::Order::AsDrop;
        // A file in the list already plays in its row, as one opened from
        // outside does (openFromOutside()), not as a second row of it.
        if (playNow && !replace && d->m_playlist->currentIndex() >= 0)
            d->playNowAfterCurrent(paths, order, true);
        else if (play && !replace)
            d->playNowAt(paths, -1, order, true);   // at the end of the list, as before
        else
            d->addPaths(paths, replace, -1, false, order, true);   // none listed twice
    });
}
