#pragma once

#include "ui/MainWindow.h"

#include "player/MpvPlayer.h"
#include "playlist/FolderScan.h"
#include "playlist/MissingFiles.h"

#include <QDeadlineTimer>
#include <QDialog>
#include <QElapsedTimer>
#include <QHash>
#include <QPersistentModelIndex>
#include <QPoint>
#include <QPointer>

#include <deque>
#include <optional>
#include <vector>

namespace cloudfiles { class Download; }
class EmptyState;
class MpvVideoWidget;
class QAction;
class QGraphicsOpacityEffect;
class QMenu;
class QPropertyAnimation;
class QTimer;
class VrFinder;
enum class SayWhen;   // ControlBar.h
namespace mediakeys { enum class Command; }

/// MainWindow's private part: its state, and the steps its own functions and
/// the player's signals take. Only MainWindow.cpp includes this, so a change
/// here compiles that file again and no other; MainWindow.h, which the
/// longest tests include, changes only with what they can use.
///
/// Not a QObject: signals, timers and the answers that threads send back
/// belong to the window itself, `q`.
class MainWindow::Private
{
public:
    explicit Private(MainWindow *window);
    Private(const Private &) = delete;
    Private &operator=(const Private &) = delete;

    /// The window. Its functions work through `d`, so the constructor here,
    /// which runs while it has none, only makes the parts; setUp() joins
    /// them.
    MainWindow *const q;
    void setUp();

    // The window's functions of the same names, whose steps are nearly all
    // on the state here: it only calls them.
    void togglePlayPause();
    void playPrevious();
    void playPreviousItem();
    void playFromStart();
    void playNewVersion(double from);
    void startOverIfPastTheEnd(double length);
    void seekBy(double seconds);
    void setVolumeLevel(double volume);
    void toggleMute();
    void fitWindowToVideo();
    void toggleVrView();
    /// Does what V asked for before the file's picture showed, once it does.
    /// (V pressed again before then took it back: toggleVrView().)
    void toggleVrViewIfAsked();
    void dragVrView(const QMouseEvent *event);
    void showControls();
    void clearPlaylist();
    void undoClear();
    bool isReadingFolders() const { return m_scan.has_value() || !m_queue.empty(); }

    /// The volume level on the bar, briefly (ControlBar::showVolume()).
    void showVolumeMessage();
    /// The Undo command and the menu's Undo Fit: enabled, and named, for what
    /// there is to undo now.
    void updateUndo();
    void createActions();
    QMenu *buildContextMenu();
    /// The window that has the keyboard (the player, or a box of its own
    /// such as About); none when no window has, or that one is minimized.
    QWidget *windowInFront() const;
    /// Whether the Mac's Minimize can act on `front`.
    bool canMinimize(const QWidget *front) const;
    /// Greys out the Mac's Close Window and Minimize when they can't act.
    void updateWindowItems();
    void layoutOverlays();
    /// After files from another app (a file manager) are dropped on the
    /// window or its playlist: the window comes to the front with the
    /// keyboard, so Space, the arrows and M work at once, with no click on
    /// it first. Neither moves nor resizes it.
    void takeKeyboardAfterDrop();
    /// A left press on the picture now brings the window forward: another
    /// window is the active one (the system makes this one active after it
    /// hands on the click), or this one became it a moment ago (before). As
    /// in most apps that click only brings the window forward: it doesn't
    /// pause what plays, or play a finished list again. A double click is
    /// still fullscreen.
    bool pressBringsWindowForward() const;
    /// Opens or closes the playlist panel, with its button, menu item and
    /// the picture's part of the window; setPlaylistVisible() also
    /// remembers it, and moves the keyboard and the controls as a person's
    /// opening or closing does.
    void applyPlaylistVisible(bool visible);
    /// The panel is open (also before the window is first shown).
    bool panelOpen() const;
    /// Adds `paths` (files and folders) to the playlist: in place of it
    /// (`replace`), or at `insertRow` (-1: the end). With `playNow`, or if
    /// nothing plays, the first added file starts. A few files are added at
    /// once, if the disk answers at once (a network drive may not:
    /// classify()); folders, or many files, are read in the background
    /// (FolderScan) and join the list as they are found, the first file
    /// starting as soon as it is known.
    /// `skipListed`: files in the list already are not listed again; if
    /// the one that would start is among them, it plays where it is.
    void addPaths(const QStringList &paths, bool replace, int insertRow = -1, bool playNow = false,
                  FolderScan::Order order = FolderScan::Order::AsGiven, bool skipListed = false);
    /// "Play now": `paths` go right after the playing file, and the first
    /// of them plays. `skipListed`: files in the list already are not
    /// listed again; if the one to start is among them, it plays in its
    /// row (many files: the first of them in the list, if none is new).
    void playNowAfterCurrent(const QStringList &paths, FolderScan::Order order, bool skipListed);
    /// As playNowAfterCurrent(), with `paths` going in at `insertRow` (-1:
    /// the end; a drop on "Play" once the list has finished).
    void playNowAt(const QStringList &paths, int insertRow, FolderScan::Order order, bool skipListed);
    /// The row of `file` in the list (by its name: no look at the disk), or -1.
    int listedRow(const QString &file) const;
    /// The list's files, each with its row, to look many files up at once
    /// (listedKey() of each name).
    QHash<QString, int> listedRows() const;
    /// Puts `files` (all of one open or drop, or the first of a folder still
    /// being read) in place of the list or at `insertRow` (-1: the end),
    /// and starts the first if asked to or if nothing plays. Returns the row
    /// of the first; `started` tells whether it started. With `announce`, a
    /// message says how many were added if none started.
    /// `startAt`: which of `files` is the one to start.
    /// `idleStarts` false: it doesn't start just because nothing plays
    /// (something opened before it, and not found yet, plays first).
    int addFound(const QStringList &files, bool replace, int insertRow, bool playNow, bool announce,
                 bool *started = nullptr, bool idleStarts = true, int startAt = 0, bool toSort = false);

    // One open or drop. While a folder is being read, later ones wait their
    // turn, so they join the list in the order they were made.
    struct AddRequest {
        // How it joins the list (classify()).
        enum class Kind {
            Read,      // read in the background (FolderScan): folders, many files
            Quick,     // a few files, looked at: `files` join at once
            Looking,   // a few files whose look at the disk is late: it waits, as a folder being read
        };
        Kind kind = Kind::Read;
        QStringList files;   // Quick: what joins the list
        int start = 0;       // Quick: which of them starts
        bool folder = false;   // Quick: `files` are the folder of the one opened, in order (FolderScan::Look::folder)
        QStringList notMedia;   // Quick: what can't play, left out (FolderScan::Look::notMedia)
        quint64 look = 0;    // Looking: the look it waits for
        // When it was made: each open or drop counts up (m_lastOpen). Late
        // looks at the disk answer in any order, and files dropped higher
        // in the list go in above files opened before them, so neither the
        // order of answers nor the list tells which was opened first.
        quint64 open = 0;
        QStringList paths;
        FolderScan::Order order = FolderScan::Order::AsGiven;
        bool replace = false;
        bool playNow = false;
        // Files in the list already are left out (opened again from outside,
        // or dropped on "Play now", loose or in a folder: onScanFiles()).
        bool skipListed = false;
        QPersistentModelIndex before;   // insert before this entry; none: at the end
        // Files added at the same place after it, while it was still to
        // come, newest last: it goes before the first of them still there.
        // One dragged elsewhere is forgotten (onRowsAboutToMove()), so the
        // folder stays where it was opened rather than following it.
        std::vector<QPersistentModelIndex> later;
        // Undo of a Clear while a folder was being read: read it again,
        // leave out the files already back, and go on after this entry.
        int skip = 0;
        QPersistentModelIndex after;
    };
    /// Tells how a new request joins the list (its `kind`). A few files,
    /// named like media files, are looked at on the disk (is one a folder
    /// after all, what do they give) on a thread of their own, and the
    /// window waits a moment for the answer: a local disk gives it at once,
    /// and the files join the list at once, as they always did. On a
    /// network drive one look can take a second or more; then the window
    /// goes on, and the request waits for its look as a folder being read
    /// waits for its first files (onLookAnswered()). Anything else is read
    /// in the background.
    void classify(AddRequest &request);
    /// The late answer of a request's look (classify()): it joins the list
    /// as it would have at once, in the order made.
    void onLookAnswered(quint64 look, const FolderScan::Look &answer);
    /// Adds it now, starts reading its folders, or (Looking) has it wait
    /// for its look.
    void runRequest(const AddRequest &request);
    /// A few files, no folder, looked at: added at once, even while
    /// folders are being read.
    static bool isQuick(const AddRequest &request);
    /// Adds a quick request now. Opens still to come that were made before
    /// it (the folder being read, and the first `ahead` that wait) and
    /// were to go to the same place go before it; "Play now" goes before
    /// them, right after the playing file.
    void runQuick(const AddRequest &request, size_t ahead);
    /// Where a request still to come puts its files: before the first file
    /// (in the list) of those added later at its place that are still
    /// there, else at its place.
    static QPersistentModelIndex placeBefore(const AddRequest &request);
    /// Runs the quick requests that wait, once the list they join is known.
    void runQuickWaiting();
    /// Something opened before `open` (AddRequest::open) may still start,
    /// if nothing plays when its files come: a folder being read that has
    /// added nothing yet, or an open that waits (its look at the disk is
    /// late, or it waits its turn), wherever in the list it goes.
    bool openedEarlierStillToCome(quint64 open) const;
    /// The folder being read (or the files whose look is late) will replace
    /// the list, and nothing of it has come yet.
    bool replacePending() const;
    /// Runs the requests that waited, up to the next folder to read (or
    /// files whose look is late).
    void runQueue();
    bool sortsBySize() const { return m_biggestFirst && !m_exitOnEnd; }
    /// Sorts the list after `request` has joined it, unless its files were
    /// dropped on a row.
    void sortAfter(const AddRequest &request);
    /// sortAfter() sorts `request`'s files in: they join the list to be
    /// sorted (Playlist::insert()'s `toSort`).
    bool sortsIn(const AddRequest &request) const
    {
        return sortsBySize() && request.skip == 0 && (request.playNow || !request.before.isValid());
    }
    /// What is done once a reading (or a late look) has ended: the list
    /// that ran out goes on, files held back play, the black of an open
    /// from outside ends.
    void afterReading();
    void onScanFiles(const QStringList &found);
    /// Files of the folder being read that are dragged away from the rest
    /// of it no longer mark where the rest goes.
    void onRowsAboutToMove(const QList<int> &rows);
    void onScanFinished();
    /// Plays the files held back by runQuick() if what was opened before
    /// them turned out to have nothing to play: of those held, the files
    /// opened first, once nothing opened before them is still to come.
    void playHeldStart();
    /// Stops reading and forgets the requests that wait (the list is
    /// replaced or cleared).
    void stopScans();
    void updateBusyCursor();
    /// What was opened and has given nothing yet, not even whether it is
    /// there: a folder being read, or files whose look at the disk is late
    /// (classify()). If the disk is silent for kOpenWaitMs, that is said,
    /// until it answers: on one that hangs, nothing else would tell.
    const AddRequest *waitingToOpen() const;
    void watchOpening();
    void sayWaitingToOpen();
    void endOpenWaitMessage();
    /// Says nothing could be played from `asked`; `oneFolder`: it is one
    /// folder (told by whoever looked at the disk, so the window doesn't).
    void reportNothingToPlay(SayWhen when, const QStringList &asked, bool oneFolder);
    /// Says what the reading of `asked` left out at its bounds (very rare:
    /// media::kMaxFiles files or media::kMaxFolders folders at once), so
    /// nothing is cut off without a word.
    void reportLeftOut(const QStringList &asked, const media::LeftOut &leftOut, int added, bool oneFolder);
    /// Says that files were added to the list (`added`), and how many were
    /// left out as in it already (`skipped`); `name`: the one file added,
    /// or, none added, the one left out (else empty). Each message has a
    /// short form for a narrow bar ("Added Song B.mp4").
    void sayAdded(SayWhen when, int added, int skipped, const QString &name = QString());
    /// Says something of the film on screen (that it shows in its flat VR
    /// view), for `ms` milliseconds: it goes once another file is asked for
    /// (playCurrent()), whose name then shows. Everything else said in the
    /// bar outlives that: why a file didn't play or stopped, which names it
    /// and is said on the way to the next, and what is of no one film (files
    /// added or left out, the volume, the sound device).
    void sayOfFilm(SayWhen when, const QString &text, int ms, const QString &name = QString(),
                   const QString &shortText = QString());
    void sayVrViewOn(SayWhen when);
    /// The film's pictures have shown that it is stored as `layout`, and not
    /// as V showed it (VrFinder::decided()).
    void correctVrView(const vrview::Layout &layout, const QSize &frame);
    void playCurrent();
    /// The current file, `path`, is in the cloud (iCloud, OneDrive) but not on
    /// this computer: stops what plays, has the system fetch it, says so on
    /// the screen, and plays it once it is here, if it is still the one asked
    /// for (CloudFiles.h).
    void waitForDownload(const QString &path);
    /// The file waited for is no longer asked for (or is here now).
    void endDownloadWait();
    /// The screen while it is waited for.
    void showDownload();
    void advanceOrFinish();
    /// The next file of the list plays by itself, after the current one
    /// ended (playCurrent()); remembered as such until it has loaded, for
    /// kMoveOnGraceMs at most (movingOnByItself()).
    void playCurrentAfterEnd(const QString &ended, double endedAt);
    /// The list has just moved on, by itself, from a file that ended to
    /// the next, which hasn't loaded yet, and kMoveOnGraceMs haven't
    /// passed: a Next, Previous or Up pressed now was meant in the file
    /// that ended, pressed in its last moment.
    bool movingOnByItself() const;
    /// Where a move back (Previous, B, Up) starts from: the current row, and
    /// whether its file plays, or is about to, and where it stands.
    struct MoveBack;
    MoveBack moveBackFrom() const;
    /// The current file, just made current by a move back that started at
    /// `from`, plays: remembered as such until it has loaded, so a file that
    /// can't play passes the move on back (moveOnBack()), not forward.
    void playCurrentBack(MoveBack from);
    /// The file `failed` can't play. If a move back asked for it, the move
    /// goes on to the file before it; with none, back where it started, as
    /// it stood there, not from 0:00. False if no move back asked for it:
    /// the list then goes on forward, as at any file's end.
    bool moveOnBack(const QString &failed);
    /// The current file's time is at `seconds`: once that of a file a move
    /// back asked for moves on, the move is done (m_back).
    void onPlayedSince(double seconds);
    /// A scripted run (--exit-on-end) at the end of its list: says so in the
    /// log (packaging/macos/finder-open-test.sh, which can't see the exit
    /// code, looks for the line), then quits, with 1 if any file failed.
    void finishScriptedRun();
    void onFileLoaded(const QString &path);
    void onReachedEnd();
    void updateNowPlaying();
    /// Tells the system's media controls what plays (MediaKeys).
    void updateMediaKeys();
    /// A press of the system's media controls: what the window's own key
    /// for it does.
    void onMediaCommand(mediakeys::Command command);
    void showDropZone(bool show);
    void onEndOfFile(MpvPlayer::EndReason reason, const QString &path);
    void onLoadFailed(const QString &path, const QString &message);
    /// The file that played stopped short (MpvPlayer::fileIncomplete).
    void onFileIncomplete(const QString &path);
    /// The file's disk or network folder stopped giving its data at `at`
    /// seconds (ReadStops): the list waits, the place kept, while the disk is
    /// tried once a second. (`readTo` -1: it may be so, and the disk's first
    /// answer decides.) Once it answers, the file is opened again there
    /// and plays on; if it doesn't within kDiskWaitMs, that is said, and the
    /// list goes on as past a file that can't be read. The last of the list
    /// stays there, until Play or a skip has its disk tried again.
    ///
    /// mpv has ended the file by then, or holds it, the last of the list,
    /// where it can only go to its end. So from the stop on the place and
    /// the pause are the window's own (m_stopped), and the keys and the bar
    /// change those: nothing is asked of mpv until the file is opened again.
    void onReadStopped(const QString &path, double at, qint64 readTo);
    void waitForDisk(bool tryNow = true);
    /// The disk of the film that plays, or is to open, doesn't answer at all
    /// (DiskHangs): that is said until it does. mpv waits for it, and plays
    /// on from there by itself.
    void onDiskHangs(const QString &path, double at, bool opened);
    void endHangMessage();
    QString stoppedAtText(const QString &name, double at) const;
    /// The film shown is one whose disk stopped: waited for, or no longer.
    bool keepsStoppedPlace() const;
    /// Where the film is: its own place, or mpv's.
    double place() const;
    void showStoppedPlace();
    void showPaused();
    /// Its disk is waited for, or answered and the film was asked for again,
    /// but hasn't played on from its place yet.
    bool isWaitedFor() const;
    /// The disk answered, and the film is being opened again at its place.
    bool isOpeningFromStop() const;
    /// A skip there; false if the film's disk hasn't stopped.
    bool goToWhileStopped(double seconds);
    /// Pause or Play there.
    void pauseWhileStopped(bool paused);
    void tryStoppedDisk();
    void onStoppedDiskTried(bool reads);
    void playOnFromStop();
    void giveUpOnStopped();   // the wait is over
    /// The disk gives its data, and there is no more of the file to play:
    /// that was its end, and goes on as any.
    void takeStopAsEnd();
    /// The wait is of no use now (another file is asked for).
    void endStoppedWait();
    void sayStopped();
    void sayDiskStopped();   // the wait is over
    void onWaitingForDownload(bool waiting, bool atEnd);
    void showCutShort(const QString &path);
    /// The current file failed because it is not there, or stopped short
    /// (`whilePlaying`): asks the disk, off the window's thread, whether it
    /// is gone and how many of the files after it are gone too
    /// (missing::findRun()), then onGoneChecked().
    void checkGone(const QString &path, bool whilePlaying);
    /// A new list, a row picked, Play now: no file has failed in what plays
    /// from here (--exit-on-end's code), and a file before it whose failure
    /// is still being looked at isn't reported over it.
    void startAfresh();
    /// The answer: the note, the marks, and, if the list waited for it
    /// (onEndOfFile()), the files after it that are gone (`goneAfter`, if
    /// they still follow it) passed over at once.
    void onGoneChecked(const QString &path, bool whilePlaying, const QStringList &goneAfter,
                       const missing::Run &run);
    void onCurrentRemoved();
    void updateTitle();
    void updateNavigation();
    void updatePictureState();
    /// V's choice (toggleVrView()) noted for the file, once mpv has said
    /// the size of its frames (MpvPlayer::storedFrameSizeKnown()).
    void noteVrChoice();
    /// Nothing plays but the list still has files (its last file couldn't
    /// be played, say): what happened, in place of the start screen.
    void showStoppedList();
    /// The card of a file of sound alone: the name of `path` (the file
    /// playing, or the one starting), and "Audio" (or why no picture can
    /// show).
    void showSoundCard(const QString &path);
    void hideControlsIfIdle();
    void fadeControls(bool show);
    bool controlsMustStay() const;
    bool hasPicture() const;
    void saveVolume();
    /// Idle, and no file asked for: really nothing playing.
    bool nothingLoaded() const;
    /// No file is on its way any more: if mpv is idle already, the start
    /// screen shows in a moment, unless one is asked for meanwhile.
    void settleIfIdle();
    /// The last file has ended and waits on its last frame.
    bool listFinished() const;
    /// The file shown is the last, ended or paused at its very end: Play
    /// starts it again.
    bool heldAtEnd() const;
    /// At its end, and paused there by that end, not by the person.
    bool pausedByItsEnd() const;
    /// A seek to `target` (s) now plays on from there: the list's last file
    /// played to its end and waits there, and `target` is before its end.
    bool playsOnFromTheEnd(double target) const;
    bool mayMeetTheEnd(double target) const;
    /// Files opened are still to come: a folder (or many files) being read,
    /// or files kept until the video surface is ready.
    bool filesStillComing() const { return isReadingFolders() || !m_pending.empty(); }
    /// The black after a batch from outside ends once a file is asked for or
    /// nothing more comes: shows what is right then (a no-op otherwise).
    void endOutsideWaitIfDone();
    void onMouseMoved(const QPoint &globalPos);

    MpvPlayer *m_player;
    Playlist *m_playlist;
    QWidget *m_area;            // central widget: video + overlays
    MpvVideoWidget *m_video;
    EmptyState *m_empty;
    ControlBar *m_controls;
    PlaylistPanel *m_panel;
    DropZone *m_dropZone;
    WindowSizer *m_sizer = nullptr;
    KeepAwake *m_keepAwake = nullptr;
    MediaKeys *m_mediaKeys = nullptr;
    QTimer *m_mediaKeysTimer = nullptr;   // once per burst of changes: what plays, to the system

    QTimer *m_hideTimer;        // controls fade after this much stillness
    QTimer *m_clickTimer;       // tells a single click from a double click
    // The left button is held on a flat VR view: a drag turns the view, and
    // only a press let go without one is a click (dragVrView()).
    struct {
        bool held = false;
        bool dragged = false;    // it moved far enough to be a drag
        bool clickDue = false;   // m_clickTimer ended meanwhile
        QPointF at;              // on the picture, where the view was last turned from
    } m_vrHold;
    QElapsedTimer m_activatedAt;  // since the window became the active one
    QTimer *m_pictureTimer;     // grace period before "audio only" shows
    // V asked for the other picture, whose size mpv hasn't said yet: a Fit
    // meanwhile waits for it (toggleVrView(), fitWindowToVideo()).
    VrFinder *m_vrFinder = nullptr;
    QTimer *m_vrSizeWait = nullptr;
    quint64 m_vrSizeLoad = 0;        // the file V was pressed for (loadSerial())
    bool m_fitAfterVrSize = false;   // Fit was pressed while waiting
    bool m_vrToggleAsked = false;    // V was pressed before the file's picture showed
    // V's choice, noted once mpv has said the size of the file's frames
    // (noteVrChoice()).
    vrview::Layout m_vrChoice;
    quint64 m_vrChoiceFile = 0;      // fileGeneration() it waits for; 0 if none
    QTimer *m_idleTimer;        // grace period before "stopped" shows
    QTimer *m_listChangedTimer = nullptr;  // the list changed: once, what shows with nothing loaded
    QTimer *m_saveVolumeTimer;  // writes the volume once it settles
    QTimer *m_seekSettleTimer = nullptr;   // a burst of seek keys ended: land exactly
    QElapsedTimer m_seekKeyClock;          // since the last seek key
    bool m_seekKeyBack = false;            // that one went back
    QGraphicsOpacityEffect *m_fadeEffect;
    QPropertyAnimation *m_fadeAnimation;
    bool m_controlsShown = true;
    QPoint m_lastMousePos{-1, -1};
    int m_wheelAccum = 0;
    bool m_fillFromFolder = false;
    bool m_biggestFirst = false;
    // useAppDefaults(): the playlist's open or closed state is remembered.
    bool m_rememberPanel = false;
    QString m_noVideoReason;    // set if no picture can be shown at all

    QAction *m_actFit = nullptr;
    QAction *m_actAutoFit = nullptr;
    QAction *m_actVrView = nullptr;
    QList<QAction *> m_vrTurnActions;   // look left, right, up, down
    QAction *m_actFullscreen = nullptr;
    QAction *m_actPlaylist = nullptr;
    QAction *m_actNext = nullptr;
    QAction *m_actPlayPause = nullptr;
    QAction *m_actPlay = nullptr;    // the media keyboard's Play alone
    QAction *m_actPause = nullptr;   // and its Pause alone
    QAction *m_actPrevious = nullptr;
    QAction *m_actMute = nullptr;
    QAction *m_actUndo = nullptr;
    QAction *m_actUndoFit = nullptr;   // the menu's Undo Fit
    // The Undo button offers the last Fit's way back (WindowSizer::fittedByButton()).
    bool m_fitUndoOffered = false;
    // The end of the cleared playlist's own offer (ControlBar::kUndoMs from
    // the Clear): a Fit pressed within it keeps the list, which the bar
    // offers again for the rest of that time once the Fit's offer has gone.
    QDeadlineTimer m_clearedUntil;
    /// The Fit's Undo offer is over (taken, or the window resized): the
    /// cleared playlist's, if its time isn't up, takes the bar again.
    void endFitUndoOffer();
    QList<QAction *> m_fileActions;
    QList<QAction *> m_playbackActions;
    QList<QAction *> m_viewActions;
    QAction *m_actAbout = nullptr;
    QAction *m_actNotices = nullptr;   // third-party licences (Notices)
    QAction *m_actKeys = nullptr;      // Keyboard Shortcuts
    QPointer<QDialog> m_keysBox;
    QAction *m_actCloseWindow = nullptr;   // the Mac's File > Close Window
    QAction *m_actMinimize = nullptr;      // the Mac's Window > Minimize

    // The folder being read, and where its files go.
    struct ScanJob {
        FolderScan *scan = nullptr;
        AddRequest request;
        int added = 0;               // files added so far
        int skipped = 0;             // files found in the list already, left out (AddRequest::skipListed)
        bool playing = false;        // its first file was started
        // The last files it added, newest last: the next go after the
        // newest still there. One dragged away from the others is
        // forgotten (onRowsAboutToMove()).
        std::deque<QPersistentModelIndex> recent;
    };
    std::optional<ScanJob> m_scan;
    std::deque<AddRequest> m_queue;   // opens and drops waiting for it
    bool m_busyCursor = false;
    QTimer *m_openWaitTimer = nullptr;   // sayWaitingToOpen(), while something is waited for:
    quint64 m_openWaited = 0;            // ... that open (AddRequest::open); 0: none
    int m_openWaitSteps = 0;             // what its reading had done at the last look (FolderScan::steps()),
    QElapsedTimer m_openWaitSilent;      // ... and since when no more
    std::optional<bool> m_openWaitSaid;  // it was said; true: nothing has played since
    QString m_openWaitMessage;           // while it shows
    // The list ran out while folders were still being read: the next file
    // found after the last one plays (and --exit-on-end waits for it).
    bool m_waitingForMore = false;
    // The current file ended while paused (onEndOfFile()): the file the
    // list moves on to opens paused too (playCurrentAfterEnd()).
    bool m_endedPaused = false;
    // Files added while something opened before them was still to come, and
    // not started for that reason, with when each was opened: the first
    // opened of them plays if all opened before it turns out empty
    // (playHeldStart()). Late looks can answer in any order, so more than
    // one can be held; one taken out of the list meanwhile is passed over.
    // Once anything is asked to play (playCurrent()), none is held.
    struct HeldStart {
        QPersistentModelIndex first;   // the first of its files
        quint64 open = 0;              // AddRequest::open
    };
    std::vector<HeldStart> m_heldStarts;
    quint64 m_lastOpen = 0;   // the last open or drop (AddRequest::open)

    // Opened before the video surface was ready, each open as it came.
    struct PendingOpen {
        QStringList paths;
        FolderScan::Order order = FolderScan::Order::AsGiven;
    };
    std::vector<PendingOpen> m_pending;
    quint64 m_lastLook = 0;   // the last look classify() started
    bool m_filesOnTheWay = false; // setFilesOnTheWay()
    // A batch from outside is opened, and its files are still to come
    // (setFilesOnTheWay()): black, until a file is asked for or none comes.
    bool m_outsideStillComing = false;
    bool m_pendingReplace = true;
    bool m_exitOnEnd = false;
    bool m_anyFailed = false;
    // checkGone(): the latest check (a newer one, or a new file, makes an
    // older answer of no use), the file it is of, and whether the list
    // waits for it to go on.
    quint64 m_goneCheck = 0;
    QString m_goneCheckPath;
    QString m_hangMessage;      // onDiskHangs(), while it shows
    QString m_waitingMessage;   // onWaitingForDownload()'s note, while it shows
    QString m_vrMessage;        // sayVrViewOn()'s, until the view changes
    bool m_goneCheckWaits = false;
    // onReadStopped(): the file whose disk stopped giving its data, until
    // another file is asked for.
    struct StoppedRead
    {
        QString path;             // empty: none
        double at = 0.0;          // where it goes on: where it stopped, or was asked for since
        double stoppedAt = 0.0;
        double length = 0.0;
        qint64 readTo = 0;        // how many bytes into it that is: -1, not known
        bool unsure = false;      // it may have ended there: the disk's first answer decides
        bool cutShort = false;    // unsure, and mpv calls it cut short (onFileIncomplete())
        bool paused = false;      // by the person, as it stopped or since
        bool waiting = false;     // the disk is being tried
        bool ended = false;       // mpv has ended the file: the list waits too
        bool skippedOn = false;   // unsure, and a skip further on came as its disk was asked
        bool diskFailed = false;  // a try found the disk not answering
        bool reopened = false;    // opened again at `at` since
        bool waitedAfresh = false;   // it played there for a while, and the wait began anew: once
        bool over = false;        // no longer waited for (giveUpOnStopped())
        QString message;          // the note while it waits
        // The file as it was opened, and whether it has been written since
        // (the last try): how long it was says nothing of it then.
        std::optional<missing::Version> version;
        bool changed = false;
        QElapsedTimer since;      // since it stopped, or the person's last press
        QElapsedTimer loaded;     // since it loaded, opened again
    };
    StoppedRead m_stopped;
    QTimer *m_stoppedTimer = nullptr;   // tries the disk again
    quint64 m_diskTry = 0;              // the newest try: an older one's answer is of no use
    bool m_diskTryRuns = false;
    QElapsedTimer m_diskTrySince;
    bool m_loadPending = false;   // a file was asked for and hasn't loaded (nor ended) yet
    double m_skippedAsItOpens = 0.0;   // how far skips asked meanwhile go from its start (seekBy())
    // The card of a file of sound alone (its name, "Audio") is what shows:
    // it stays up while the next file starts, with that file's name, until
    // that one turns out to have a picture (showSoundCard()).
    bool m_soundCard = false;
    // The video of the file loaded, read as it loaded (onFileLoaded()):
    // none known yet until then.
    std::optional<MpvPlayer::VideoTrack> m_videoTrack;
    // The file starting, or loaded, came after a song (playCurrent()).
    bool m_afterSong = false;
    // The current file's, while it is fetched before it can play
    // (waitForDownload()); m_loadPending is true meanwhile.
    cloudfiles::Download *m_download = nullptr;

    // playCurrentAfterEnd(): the file the list moved on to by itself, the
    // file that ended, where that one stood when it ended, and the time
    // since the list moved on (a steady clock, not the time of day).
    struct MoveAfterEnd
    {
        QString to;
        QString from;
        double fromAt = 0.0;
        QElapsedTimer since;
    };
    MoveAfterEnd m_afterEnd;
    // playCurrentBack(): the file a move back asked for, and where the move
    // started (moveBackFrom()). A file the list moved past, or that has
    // played (its time moves on: onPlayedSince()), ends it: an end after that
    // moves forward as ever.
    struct MoveBack
    {
        QString to;
        QString from;        // the file it started on, and its row then
        int fromRow = -1;
        bool playing = false;   // that file played, or was asked for
        double fromAt = 0.0;    // where it stood
        bool paused = false;
        double firstAt = 0.0;   // the first time past 0:00 that `to` said (onPlayedSince())
    };
    MoveBack m_back;
    // The current file as it was when it was opened (playNewVersion()):
    // nothing until the disk has said, and the look at it that counts.
    std::optional<missing::Version> m_openedVersion;
    quint64 m_versionLook = 0;
    bool m_seekBarHeld = false;
    bool m_newVersionWaits = false;   // until the seek bar is let go
    double m_volume = 100.0;      // the level asked for (mpv reports it later)
    double m_comebackVolume = 100.0;   // the last level above 0 that stood (toggleMute())
    bool m_wasMaximized = false;

    // What Undo brings back after the playlist was cleared.
    struct ClearedList {
        QStringList files;
        int current = -1;
        double position = 0.0;
        bool paused = false;
        bool loaded = false;    // a file was playing (not stopped)
        // A folder that was still being read, and opens waiting for it: read
        // again on Undo. Rows, as the list comes back the same.
        struct Resume {
            AddRequest request;   // its rows in beforeRow and afterRow
            int beforeRow = -1;
            int afterRow = -1;
        };
        std::vector<Resume> resume;
    };
    ClearedList m_cleared;
    double m_resumeAt = -1;       // seek here once m_resumePath loads (Undo)
    QString m_resumePath;
    bool m_resumeInNewVersion = false;   // playNewVersion(): it may be shorter
    // That place, until the length is known or the person goes elsewhere
    // (startOverIfPastTheEnd()).
    double m_resumedAt = 0.0;
};
