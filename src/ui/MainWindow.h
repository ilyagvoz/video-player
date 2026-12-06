#pragma once

#include "player/MpvPlayer.h"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QPoint>
#include <QStringList>

class ControlBar;
class DropZone;
class EmptyState;
class MpvVideoWidget;
class Playlist;
class PlaylistPanel;
class QAction;
class QGraphicsOpacityEffect;
class QMenu;
class QPropertyAnimation;
class QTimer;
class WindowSizer;

/// The player window (docs/design.md, 3).
///
/// The video fills the window. The controls, the playlist panel and the
/// empty-screen hint float over it, so showing or hiding them never changes
/// the size of the window or of the video. The controls fade out after 2 s
/// without mouse movement, and the pointer hides with them.
///
/// Window size rules (owner's request, docs/sizing.md): loading a file NEVER
/// resizes the window; the video is scaled to the window instead. Only an
/// explicit user action (the Fit button, fullscreen) resizes it. The window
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

    MpvPlayer *player() const { return m_player; }
    Playlist *playlist() const { return m_playlist; }
    ControlBar *controls() const { return m_controls; }
    PlaylistPanel *playlistPanel() const { return m_panel; }
    WindowSizer *sizer() const { return m_sizer; }
    DropZone *dropZone() const { return m_dropZone; }

    /// Shows the window at its remembered size and place, maximised if it
    /// was (use in place of show()).
    void showRestored();

    /// Quit when the playlist finishes; exit code 1 if any file failed.
    /// For scripted runs (--exit-on-end).
    void setExitOnEnd(bool on) { m_exitOnEnd = on; }

    /// True while the control bar is shown (or fading in).
    bool controlsShown() const { return m_controlsShown; }

    /// Seconds the previous button/key rewinds within before it goes to the
    /// previous item instead.
    static constexpr double kRestartThreshold = 3.0;

    /// For automated tests (--test-hooks): a test client connected to mpv's
    /// IPC can send `script-message vp-test-grab <file.png>`, and the app
    /// saves what its video area shows right now (the OpenGL widget's own
    /// framebuffer) to that file, then answers `vp-test-grab-done <file>
    /// ok|failed`. Lets a test check the picture the user actually sees.
    void enableTestHooks();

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
    /// Pauses or resumes. Held at the end of the last file: plays that file
    /// again from the start. With nothing loaded, restarts the playlist (or
    /// asks for files if there is none).
    void togglePlayPause();
    void playNext();
    /// Back to the start of the file if more than 3 s in, else the previous
    /// item.
    void playPrevious();
    void playRow(int row);
    void seekBy(double seconds);
    /// 0..100; remembered for the next start.
    void setVolumeLevel(double volume);
    void changeVolume(double delta);
    void toggleMute();
    void toggleFullscreen();
    void leaveFullscreen();
    void setPlaylistVisible(bool visible);
    void togglePlaylist();
    /// Fit button: resizes the window so the video fills it with no bars,
    /// as large as the screen allows; the new size is remembered.
    void fitWindowToVideo();
    /// Shows the controls now; they fade again after 2 s without movement.
    void showControls();
    /// Empties the playlist and stops; Undo (button or Ctrl+Z) brings the
    /// list back, at the same file and time, for a few seconds.
    void clearPlaylist();
    /// Undoes the last clearPlaylist(), while it is offered.
    void undoClear();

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
    void createActions();
    QMenu *buildContextMenu();
    void layoutOverlays();
    /// Adds `paths` (files and folders) to the playlist: in place of it
    /// (`replace`), or at `insertRow` (-1: the end). With `playNow`, or if
    /// nothing plays, the first added file starts.
    void addPaths(const QStringList &paths, bool replace, int insertRow = -1, bool playNow = false);
    void playCurrent();
    void advanceOrFinish();
    void onFileLoaded(const QString &path);
    void onReachedEnd();
    void updateNowPlaying();
    void showDropZone(bool show);
    void onEndOfFile(MpvPlayer::EndReason reason, const QString &path);
    void onLoadFailed(const QString &path, const QString &message);
    void onCurrentRemoved();
    void updateTitle();
    void updateNavigation();
    void updatePictureState();
    void hideControlsIfIdle();
    void fadeControls(bool show);
    bool controlsMustStay() const;
    bool hasPicture() const;
    void saveVolume();
    /// Idle, and no file asked for: really nothing playing.
    bool nothingLoaded() const;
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

    QTimer *m_hideTimer;        // controls fade after this much stillness
    QTimer *m_clickTimer;       // tells a single click from a double click
    QTimer *m_pictureTimer;     // grace period before "audio only" shows
    QTimer *m_idleTimer;        // grace period before "stopped" shows
    QTimer *m_saveVolumeTimer;  // writes the volume once it settles
    QTimer *m_seekSettleTimer = nullptr;   // a burst of seek keys ended: land exactly
    QElapsedTimer m_seekKeyClock;          // since the last seek key
    QGraphicsOpacityEffect *m_fadeEffect;
    QPropertyAnimation *m_fadeAnimation;
    bool m_controlsShown = true;
    QPoint m_lastMousePos{-1, -1};
    int m_wheelAccum = 0;
    QString m_noVideoReason;    // set if no picture can be shown at all

    QAction *m_actFit = nullptr;
    QAction *m_actFullscreen = nullptr;
    QAction *m_actPlaylist = nullptr;
    QAction *m_actNext = nullptr;
    QAction *m_actPrevious = nullptr;
    QAction *m_actMute = nullptr;
    QAction *m_actUndo = nullptr;
    QList<QAction *> m_fileActions;
    QList<QAction *> m_playbackActions;
    QList<QAction *> m_viewActions;
    QAction *m_actAbout = nullptr;
    QAction *m_actNotices = nullptr;   // third-party licences (Notices)

    QStringList m_pendingPaths;   // opened before the video surface was ready
    bool m_pendingReplace = true;
    bool m_exitOnEnd = false;
    bool m_anyFailed = false;
    bool m_loadPending = false;   // a file was asked for and hasn't started yet
    double m_volume = 100.0;      // the level asked for (mpv reports it later)
    bool m_wasMaximized = false;

    // What Undo brings back after the playlist was cleared.
    struct ClearedList {
        QStringList files;
        int current = -1;
        double position = 0.0;
        bool paused = false;
        bool loaded = false;    // a file was playing (not stopped)
    };
    ClearedList m_cleared;
    QTimer *m_undoTimer;          // Undo is offered this long
    double m_resumeAt = -1;       // seek here once the next file loads (Undo)
};
