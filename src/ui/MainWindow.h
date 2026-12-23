#pragma once

#include "playlist/FolderScan.h"

#include <QMainWindow>
#include <QStringList>

#include <memory>

class ControlBar;
class DropZone;
class KeepAwake;
class MediaKeys;
class MpvPlayer;
class Playlist;
class PlaylistPanel;
class QMenuBar;
class WindowSizer;

/// The player window (docs/design.md, 3).
///
/// The video fills the window. The controls and the empty-screen hint float
/// over it, so showing or hiding them never changes the size of the window
/// or of the video. The playlist panel, when open, stands beside the
/// picture on the right: the picture keeps to the rest of the window, so
/// none of it is under the panel, and Fit sizes that part to the video
/// (docs/sizing.md). Opening or closing the panel never resizes the window.
/// The controls fade out after 2 s without mouse movement, and the pointer
/// hides with them.
///
/// Window size rules (owner's request, docs/sizing.md): in the app each video
/// that starts gets the largest window with no black bars, as if the Fit
/// button were pressed. With that turned off (right-click menu), loading a
/// file NEVER resizes the window; the video is scaled to it. The window
/// comes back at the size and place it had last time. WindowSizer does all of
/// this; the window only calls it.
///
/// On macOS the commands also live in the global menu bar. Elsewhere there is
/// no menu bar (it would be a permanent strip above the video); the same
/// commands are in the right-click menu, and every shortcut works anyway.
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    MpvPlayer *player() const;
    Playlist *playlist() const;
    ControlBar *controls() const;
    PlaylistPanel *playlistPanel() const;
    WindowSizer *sizer() const;
    /// Keeps the screen on while a video plays (power/KeepAwake.h).
    KeepAwake *keepAwake() const;
    /// The system's media keys and its panel of what plays (ui/MediaKeys.h).
    MediaKeys *mediaKeys() const;
    DropZone *dropZone() const;

    /// Shows the window at its remembered size and place, maximised if it
    /// was (use in place of show()).
    void showRestored();
    /// Shows the window for `firstFile`, the file it opens with: at the
    /// size that file's video is fitted to, if the automatic Fit is on and
    /// its header tells the size in a moment (WindowSizer::showFittedTo()).
    void showForFile(const QString &firstFile);

    /// The menus of the Mac's menu bar, put into `bar` (on a Mac, the
    /// window's own menuBar(); tests pass one of their own on any system):
    /// File (Open Files, Open Folder, Add to Playlist, Close Window Cmd+W,
    /// Quit Cmd+Q, which Qt moves to the application menu), Playback, View,
    /// Window (Minimize Cmd+M) and Help (About, also moved to the
    /// application menu, and the third-party notices). Other systems show no
    /// menu bar: the same commands are in the right-click menu.
    void fillMenuBar(QMenuBar *bar);

    /// Quit when the playlist finishes; exit code 1 if any file failed.
    /// For scripted runs (--exit-on-end).
    void setExitOnEnd(bool on);

    /// How the app starts, and tests of the plain window don't: the
    /// automatic Fit as the person last chose it in the menu (off until
    /// they turn it on: a new video keeps the window's size), the playlist
    /// open or closed as they left it (closed at a first start; from then
    /// on each opening and closing is remembered), setFillFromFolder() and
    /// setBiggestFirst(). Call before showRestored().
    void useAppDefaults();
    /// Opening one video into an empty (or replaced) playlist also adds the
    /// other videos of its folder. Never with setExitOnEnd().
    void setFillFromFolder(bool on);
    /// What is opened or added plays from the biggest file to the smallest,
    /// the whole list sorted; files dropped on a row of the playlist stay
    /// there. Never with setExitOnEnd().
    void setBiggestFirst(bool on);

    /// True while the control bar is shown (or fading in).
    bool controlsShown() const;

    /// Seconds the previous button/key rewinds within before it goes to the
    /// previous item instead.
    static constexpr double kRestartThreshold = 3.0;

    /// Milliseconds after a file ends, and the list moves on by itself, in
    /// which a Next, Previous or Up is still meant in the file that ended
    /// (movingOnByItself()). Past that, the next file's name has long been
    /// on the control bar, and a press is meant in that file.
    static constexpr qint64 kMoveOnGraceMs = 1000;

    /// The playlist panel's width beside the picture, logical pixels; half
    /// the window in a window narrower than twice that.
    static constexpr int kPanelWidth = 300;

    /// The Open and Add dialogs' filters: "Video and audio files" (the
    /// folder reader's extensions) first, then "All files".
    static QString mediaDialogFilters();

    /// The message that says what a reading left out at its bounds
    /// (reportLeftOut()): what was left out first, so a narrow window that
    /// can't show it all still shows that; `name` (the folder opened, may be
    /// empty) last, where the bar shortens it. `added`: the files added.
    static QString leftOutMessage(const QString &name, const media::LeftOut &leftOut, int added);
    /// The words for files that were opened or dropped but are not video
    /// or audio (`notMedia`, their names), and how many files were added
    /// beside them (`added`; 0 when one of them plays now, so only what
    /// was left out is told). What was left out comes first, so a bar too
    /// narrow for all of it still shows that whole; a single name there is
    /// notMediaName(), for the bar to shorten in its middle. The added
    /// files go by their number, not their names: the list shows them.
    static QString notMediaMessage(const QStringList &notMedia, int added);
    /// The name in notMediaMessage() that the bar may shorten: the one file
    /// left out, or none for several.
    static QString notMediaName(const QStringList &notMedia);

    /// For automated tests (--test-hooks): a test client connected to mpv's
    /// IPC can send `script-message vp-test-grab <file.png>`, and the app
    /// saves what its video area shows right now (the OpenGL widget's own
    /// framebuffer) to that file, then answers `vp-test-grab-done <file>
    /// ok|failed`. Lets a test check the picture the user actually sees.
    /// `script-message vp-test-close` closes the window, as its close button
    /// does, and `script-message vp-test-quit` quits, as the Quit menu item
    /// does (tests/tools/close_with_drive_silent.py). For the flat VR
    /// view's speed (tests/formats/measure_vr.py): `script-message
    /// vp-test-frames` answers `vp-test-frames-done <n>`, the frames of
    /// mpv's drawn so far, and `script-message vp-test-vr-turn <right>
    /// <up>` turns the view as J, L, I and K do, answering
    /// `vp-test-vr-turn-done <ms>` once a frame mpv asked for after the
    /// turn shows another picture (the turned view, when paused), or
    /// "edge", "off", "timeout".
    void enableTestHooks();

    /// As openFiles() and addFiles(), for what one drop, one pick in a file
    /// dialog, one batch from Finder or a command line of several items hands
    /// over: played in the fixed order of media::orderDroppedItems(),
    /// whatever order they came in.
    void openDropped(const QStringList &paths);
    void addDropped(const QStringList &paths);

    /// Files opened from outside the window (ExternalOpen: the command line,
    /// Explorer or Finder, a later start of the app). Into an empty window
    /// they become the playlist; else they play at once, as "Play now" does:
    /// right after the current file, the rest of the list staying. With
    /// "fill from folder" on, any item from another folder than the playing
    /// file's (or a folder) makes them a new list instead, whatever their order.
    /// Files of the playing folder that are in the list already are not
    /// listed twice: the one the batch would start plays where it is.
    void openFromOutside(const QStringList &paths, FolderScan::Order order);
    /// Brings the window to the front: out of the Dock or taskbar if it was
    /// minimised, as it was (fullscreen stays fullscreen).
    void bringToFront();

    /// True while folders (or many files) opened or dropped are still being
    /// read; their files join the playlist as they are found. Also while a
    /// few files wait for a drive that is slow to answer (classify()).
    bool isReadingFolders() const;

    /// Files opened from outside (ExternalOpen) are on their way: they wait
    /// a moment for the rest of their batch. Meanwhile an empty window shows
    /// black, not its invitation to open files: the person has just opened
    /// one. When the batch is opened (false) and its files are still to
    /// come (a folder or many files being read, or files kept until the
    /// video surface is ready), the black stays until the first file is
    /// asked for, or until nothing more comes (then the invitation, or the
    /// "nothing to play" message, shows as for any open).
    void setFilesOnTheWay(bool onTheWay);

    /// A file opened from outside that is likely to play first (a
    /// double-clicked file, while its batch waits): mpv opens it now, out
    /// of sight (MpvPlayer::preload()), so its picture is ready, or nearly,
    /// when the batch is opened. Only into an empty window whose video
    /// surface is ready, and only a media file by its name. False if not.
    bool openAheadFromOutside(const QString &path);
    /// The batch is opened: a file opened ahead that it didn't play (it was
    /// another file, or its files are still being read) is thrown away
    /// unseen.
    void endOpenAhead();

public slots:
    /// Replaces the playlist with `paths` (files and folders; folders add
    /// their media files, recursively) and starts playing the first one.
    void openFiles(const QStringList &paths);
    /// Adds `paths` to the end of the playlist without interrupting what
    /// plays; if nothing is playing, starts the first added file.
    void addFiles(const QStringList &paths);
    void showOpenDialog();
    void showOpenFolderDialog();
    void showAddDialog();
    /// Add Folder to Playlist: a folder picked in the system's window joins
    /// the playlist as a drop on "Add to playlist" does; what plays goes on.
    void showAddFolderDialog();
    /// Pauses or resumes. Held at the end of the last file: plays that file
    /// again from the start. With nothing loaded, restarts the playlist (or
    /// asks for files if there is none, and none are on their way).
    void togglePlayPause();
    void playNext();
    /// Back to the start of the file if more than 3 s in, else the previous
    /// item.
    void playPrevious();
    /// The previous item, wherever the current one is (the Up key).
    void playPreviousItem();
    void playRow(int row);
    /// The file playing now, from its start, playing (Play after the end,
    /// Previous): a seek to 0, or in a file that can't be seeked in, the
    /// file opened again.
    void playFromStart();
    /// The file played again from its end plays from `from` on. If it was
    /// written over, has grown or was deleted since it was opened, it is
    /// opened again: mpv holds on to the one it opened, and a file written
    /// over in place is stuck at its end. The disk is asked off the window's
    /// thread, and the old one plays until it answers.
    void playNewVersion(double from);
    /// A new version, `length` seconds long, that was to play on from a place
    /// past that plays from its start.
    void startOverIfPastTheEnd(double length);
    void seekBy(double seconds);
    /// 0..100; remembered for the next start.
    void setVolumeLevel(double volume);
    void changeVolume(double delta);
    void toggleMute();
    void toggleFullscreen();
    void leaveFullscreen();
    /// A small window that lists every key the player knows (and what the
    /// mouse does), made from the window's own commands so it never goes
    /// out of date. F1 on Windows and Linux, Cmd+? on a Mac.
    void showKeyboardShortcuts();
    void setPlaylistVisible(bool visible);
    void togglePlaylist();
    /// Fit button: resizes the window so the video fills it with no bars,
    /// as large as the screen allows; the new size is remembered.
    void fitWindowToVideo();
    /// Fit every video by itself as it starts; remembered. The menu item
    /// is the only caller, so the setting holds only the person's choice.
    void setAutoFit(bool on);
    /// V: the video playing now shown as a VR video's flat view, or as
    /// stored (MpvPlayer::setVrView(), docs/vr.md).
    void toggleVrView();
    /// Turns the flat VR view (J, L, I, K) and says where it looks.
    void turnVrView(double right, double up);
    /// The mouse on the flat VR view, pressed, moved or let go: a drag
    /// looks around (MpvPlayer::dragVrView()).
    void dragVrView(const QMouseEvent *event);
    /// The picture was clicked once, and no second click came in time.
    void pictureClicked();
    /// Shows the controls now; they fade again after 2 s without movement.
    void showControls();
    /// Empties the playlist and stops; Undo (button or Ctrl+Z) brings the
    /// list back, at the same file and time, for a few seconds.
    void clearPlaylist();
    /// Undoes the last clearPlaylist(), while it is offered.
    void undoClear();
    /// Undo Fit: the window as it was before the last Fit by the button,
    /// while it still has that Fit's size (WindowSizer::undoFit()).
    void undoFit();
    /// The Undo button and Ctrl+Z: what the bar offers (the newer of a
    /// cleared playlist and a Fit by the button), else the cleared playlist
    /// while it can come back, else the last Fit.
    void undoLast();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    /// Its state and private functions: MainWindowPrivate.h, so that a change
    /// to them doesn't compile again every file that includes this one.
    class Private;
    std::unique_ptr<Private> d;
};
