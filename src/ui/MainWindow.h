#pragma once

#include "player/MpvPlayer.h"

#include <QMainWindow>
#include <QPoint>
#include <QStringList>

class ControlBar;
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
/// Window size rules (owner's request, docs/sizing.md): each video that
/// starts gets the largest window with no black bars, as if the Fit button
/// were pressed. With that turned off (right-click menu), loading a file
/// NEVER resizes the window; the video is scaled to the window instead. The
/// window comes back at the size and place it had last time. WindowSizer does
/// all of this; the window only calls it.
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

    /// Shows the window at its remembered size and place, maximised if it
    /// was (use in place of show()).
    void showRestored();

    /// Quit when the playlist finishes; exit code 1 if any file failed.
    /// For scripted runs (--exit-on-end).
    void setExitOnEnd(bool on) { m_exitOnEnd = on; }

    /// Opening one video into an empty (or replaced) playlist also adds the
    /// other videos of its folder, so next and previous go through them. On
    /// by default; never with setExitOnEnd().
    void setFillFromFolder(bool on) { m_fillFromFolder = on; }
    /// What is opened or added plays from the biggest file to the smallest;
    /// files dropped on a row of the playlist stay there. On by default; never
    /// with setExitOnEnd().
    void setBiggestFirst(bool on) { m_biggestFirst = on; }

    /// True while the control bar is shown (or fading in).
    bool controlsShown() const { return m_controlsShown; }

    /// Seconds the previous button/key rewinds within before it goes to the
    /// previous item instead.
    static constexpr double kRestartThreshold = 3.0;

public slots:
    /// Replaces the playlist with `paths` (files and folders; folders add
    /// their media files, recursively) and starts playing the first one. One
    /// video on its own brings its folder's (setFillFromFolder()).
    void openFiles(const QStringList &paths);
    /// Adds `paths` to the end of the playlist without interrupting what
    /// plays; if nothing is playing, starts the first added file.
    void addFiles(const QStringList &paths);
    void showOpenDialog();
    void showOpenFolderDialog();
    void showAddDialog();
    /// Pauses or resumes; when nothing is loaded, restarts the playlist (or
    /// asks for files if there is none).
    void togglePlayPause();
    void playNext();
    /// Back to the start of the file if more than 3 s in, else the previous
    /// item.
    void playPrevious();
    /// The previous item, wherever the current one is (the Up key).
    void playPreviousItem();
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
    /// Fit every video by itself as it starts (on by default); remembered.
    void setAutoFit(bool on);
    /// Shows the controls now; they fade again after 2 s without movement.
    void showControls();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void createActions();
    QMenu *buildContextMenu();
    void layoutOverlays();
    void addPaths(const QStringList &paths, bool replace, int insertRow = -1);
    void playCurrent();
    void advanceOrFinish();
    void onFileLoaded(const QString &path);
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
    WindowSizer *m_sizer = nullptr;

    QTimer *m_hideTimer;        // controls fade after this much stillness
    QTimer *m_clickTimer;       // tells a single click from a double click
    QTimer *m_pictureTimer;     // grace period before "audio only" shows
    QTimer *m_idleTimer;        // grace period before "stopped" shows
    QTimer *m_saveVolumeTimer;  // writes the volume once it settles
    QGraphicsOpacityEffect *m_fadeEffect;
    QPropertyAnimation *m_fadeAnimation;
    bool m_controlsShown = true;
    QPoint m_lastMousePos{-1, -1};
    int m_wheelAccum = 0;
    bool m_fillFromFolder = true;
    bool m_biggestFirst = true;
    QString m_noVideoReason;    // set if no picture can be shown at all

    QAction *m_actFit = nullptr;
    QAction *m_actAutoFit = nullptr;
    QAction *m_actFullscreen = nullptr;
    QAction *m_actPlaylist = nullptr;
    QAction *m_actNext = nullptr;
    QAction *m_actPrevious = nullptr;
    QAction *m_actMute = nullptr;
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
};
