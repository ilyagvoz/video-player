#pragma once

#include "player/MpvPlayer.h"

#include <QMainWindow>
#include <QStringList>

class ControlBar;
class MpvVideoWidget;
class Playlist;
class QLabel;

/// The player window: video on top, controls below, menus, drag and drop.
///
/// Window size rule (owner's request): loading a file NEVER resizes the
/// window. The video is scaled to the window instead. Only an explicit user
/// action (the Fit button, to come) may resize it.
class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    MpvPlayer *player() const { return m_player; }
    Playlist *playlist() const { return m_playlist; }

    /// Quit when the playlist finishes; exit code 1 if any file failed.
    /// For scripted runs (--exit-on-end).
    void setExitOnEnd(bool on) { m_exitOnEnd = on; }

    /// For automated tests (--test-hooks): a test client connected to mpv's
    /// IPC can send `script-message vp-test-grab <file.png>`, and the app
    /// saves what its video area shows right now (the OpenGL widget's own
    /// framebuffer) to that file, then answers `vp-test-grab-done <file>
    /// ok|failed`. Lets a test check the picture the user actually sees.
    void enableTestHooks();

public slots:
    /// Replaces the playlist with `paths` and starts playing the first one.
    void openFiles(const QStringList &paths);
    void showOpenDialog();
    /// Pauses or resumes; when nothing is loaded, restarts the playlist (or
    /// asks for files if there is none).
    void togglePlayPause();

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void createMenus();
    void playCurrent();
    void advanceOrFinish();
    void onFileLoaded(const QString &path);
    void onEndOfFile(MpvPlayer::EndReason reason, const QString &path);
    void onLoadFailed(const QString &path, const QString &message);
    void updateTitle();
    static QStringList localFiles(const QList<QUrl> &urls);

    MpvPlayer *m_player;
    Playlist *m_playlist;
    MpvVideoWidget *m_video;
    ControlBar *m_controls;
    QLabel *m_hint;
    QStringList m_pendingOpen;   // opened before the video surface was ready
    bool m_exitOnEnd = false;
    bool m_anyFailed = false;
};
