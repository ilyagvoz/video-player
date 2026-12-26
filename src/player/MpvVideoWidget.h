#pragma once

#include <QImage>
#include <QOpenGLWidget>
#include <QPointer>
#include <QRect>

#include <atomic>
#include <memory>

class MpvPlayer;
class QOpenGLTextureBlitter;
class QTimer;
class QWindow;
struct mpv_render_context;

/// Shows an MpvPlayer's video, using libmpv's render API on OpenGL.
///
/// mpv scales the picture to fit this widget with its aspect ratio kept
/// (letterboxing as needed), so the widget, and the window around it, never
/// has to change size when the video's resolution changes.
///
/// Why the render API and not "wid" embedding: libmpv's wid embedding does not
/// work on macOS (mpv's Cocoa window cannot be parented into a Qt window from
/// libmpv) and is fragile on Wayland, while the render API behaves the same on
/// Windows, macOS and Linux, keeps Qt in charge of the window (input, drag and
/// drop, overlays) and lets Qt widgets draw on top of the video.
///
/// Two ways to the screen. Drawn here, as a widget, each frame of mpv's goes
/// through Qt, which puts the whole window together from it and the widgets
/// over it (the controls, the volume pop-up, the drop zone): a second pass
/// over the whole window for every frame, on the window's own thread, after
/// mpv's, and heavy videos (4K at 60 fps, 1080p at 120 fps) drop frames for
/// it. So while there is a picture, mpv draws straight into a native window
/// of the same size that sits over this widget ("direct"), as mpv on its own
/// does, with the same OpenGL context. The widgets over the picture stay
/// where they are, and take the mouse and the keys as before: the native
/// window lets all input through to them. What they look like is copied
/// from them whenever Qt paints them, and laid over each frame in the native
/// window, so the controls show over the picture as before.
///
/// Where the system doesn't let the mouse through the native window, it
/// hands its mouse events on to this widget itself, and mpv draws directly
/// only while nothing is over the picture: the controls then show over a
/// frame drawn here. VP_VIDEO_DIRECT=bare in the environment does that
/// anyway; VP_VIDEO_DIRECT=0 always draws here.
///
/// macOS is such a system, by Qt's own code: it lets clicks and the wheel
/// through a native window that asks for it (Qt::WindowTransparentForInput),
/// but drops every mouse move over it (qnsview_mouse.mm, mouseMovedImpl), so
/// a move over a playing picture would reach nothing, and the controls and
/// the pointer would never come back. There the native window never asks:
/// it takes the mouse from the start and hands it on (forwardsInput()), as
/// VP_VIDEO_DIRECT=forward makes it do on any system. Windows hands the
/// mouse of such a window to the one under it (qwindowscontext.cpp), and
/// X11 lets it through, so they lay the controls over the picture.
///
/// On Windows the native window is a plain child window, never a layered
/// one, which Qt 6.10 would make it (MpvVideoWidget.cpp says why that
/// matters, before directWindowFormat()).
class MpvVideoWidget : public QOpenGLWidget
{
    Q_OBJECT
public:
    explicit MpvVideoWidget(MpvPlayer *player, QWidget *parent = nullptr);
    ~MpvVideoWidget() override;

    /// True once the render context exists; files loaded before this would
    /// play without a picture, so callers wait for ready() (or failed()).
    bool isReady() const { return m_ctx != nullptr; }
    /// True if no picture can be shown: Qt could not start OpenGL for this
    /// widget, or mpv could not make its render context on it.
    bool hasFailed() const { return m_failed; }

    /// How many times mpv has asked for a frame to be drawn (its update
    /// callback: a new picture, or the same one again), and how many of
    /// those asks the last call into mpv's renderer answered. When the two
    /// are equal, this widget has drawn the newest frame mpv gave it; until
    /// then, what it shows is older. tst_seek uses these to tell a seek's
    /// picture on screen from a frame that only repaints what was there.
    /// A frame drawn directly (isDirect()) counts the same, and is followed
    /// by frameSwapped() like a frame Qt put on screen.
    quint64 framesAsked() const { return m_framesAsked.load(); }
    quint64 framesAnswered() const { return m_framesAnswered; }

    /// True while mpv draws straight into the native window over this widget;
    /// false while it draws here.
    bool isDirect() const { return m_direct; }
    /// True while a look at whether to draw directly is on its way, or the
    /// switch to it is waiting out its delay (250 ms after a picture shows):
    /// isDirect() may still change without anything else happening. For
    /// tests that time something once the way to the screen has settled.
    bool directPending() const;
    /// Frames drawn in the native window (renderDirect()) since the video
    /// last moved there: 0 from the moment isDirect() turns true until the
    /// first draw there, so a test that waits on it never misses that first
    /// draw or counts a frame Qt put together around it (frameSwapped()
    /// comes for both).
    quint64 framesDrawnDirect() const { return m_framesDrawnDirect; }
    /// True where the native window takes the mouse itself and hands it on
    /// to this widget, from the start (macOS, VP_VIDEO_DIRECT=forward) or
    /// since the system gave it the mouse in spite of its asking to let it
    /// through. The widgets over the picture are then never laid over it.
    bool forwardsInput() const { return m_inputNotPassed; }
    /// True while the widgets over the picture are laid over each frame in
    /// the native window (isDirect(), and something is over the picture).
    bool hasOverlay() const { return m_direct && !m_overlay.isNull(); }
    /// The widgets over the picture as they are laid over it (for tests).
    QImage overlayImage() const { return m_overlay; }

    /// Black in place of any picture, while `on`: what shows over it (a
    /// song's card) stands for a file that has no picture, or none yet, and
    /// the picture before it (the last song's cover) must not show through
    /// until mpv draws one of the new file's.
    void setBlanked(bool on);
    bool isBlanked() const { return m_blanked; }

    /// Constant, so a new video's resolution never changes the layout.
    QSize sizeHint() const override { return {960, 540}; }
    QSize minimumSizeHint() const override { return {160, 90}; }

signals:
    void ready();
    /// No picture can be shown: OpenGL is missing, broken or too old. Sound
    /// still works if the player is told not to decode video (vid=no).
    void failed(const QString &reason);
    /// The way to the screen changed (isDirect()).
    void directChanged(bool direct);

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    class DirectWindow;
    friend class DirectWindow;

    void destroyRenderContext();
    void onContextAboutToBeDestroyed();
    void failIfNoContext();

    /// A frame is due (mpv's update callback), or the picture must be drawn
    /// again (a new video size, nothing loaded any more).
    void redraw();
    /// Draws mpv's frame into the native window, and shows it.
    void renderDirect();
    /// Looks again, soon, at whether mpv can draw directly.
    void scheduleDirectCheck();
    void updateDirect();
    bool directPossible() const;
    bool coveredBySibling() const;
    /// Whether the widgets over the picture can stay up while mpv draws
    /// directly: the native window lets their input through.
    bool overlaysOnTop() const;
    /// The native window had a mouse event: the system doesn't let them
    /// through to the widgets under it.
    void inputNotPassedThrough();
    /// The visible widgets beside this one, above it, over the picture.
    QList<QWidget *> overlays() const;
    void scheduleOverlayUpdate();
    /// Copies what the widgets over the picture look like, for the next
    /// frame drawn directly.
    void updateOverlay();
    /// Draws the picture again soon if no new frame comes first, so a change
    /// over the picture shows while paused or on a slow video too.
    void presentSoon();
    void drawOverlay(QOpenGLContext *ctx, int fbWidth, int fbHeight);
    /// This widget's corner in the window's physical pixels (whole ones).
    QPointF overlayOrigin(qreal dpr) const;
    void freeOverlayGl();
    void watchTree(QObject *o);
    void enterDirect();
    /// Back to drawing here; `drawHereFirst`: the current frame is drawn
    /// here before the native window goes, so no old picture shows.
    void leaveDirect(bool drawHereFirst = true);
    void watchSiblings();
    void placeDirectWindow();

    MpvPlayer *m_player;
    mpv_render_context *m_ctx = nullptr;
    bool m_failed = false;
    bool m_takeNextEngine = false;   // DiskHangs::engineGoes() to engineCame()
    std::atomic<quint64> m_framesAsked{0};   // counted on a thread of mpv's
    std::atomic<bool> m_redrawPosted{false}; // a redraw() is on its way
    quint64 m_framesAnswered = 0;
    quint64 m_framesDrawnDirect = 0;         // framesDrawnDirect()

    const bool m_directAllowed;               // not VP_VIDEO_DIRECT=0
    const bool m_overlaysAllowed;             // not VP_VIDEO_DIRECT=bare
    const bool m_askInputThrough;             // the native window asks to let the mouse through
    bool m_inputNotPassed;                    // the native window gets the mouse
    bool m_directBroken = false;              // the native window failed: not again
    bool m_direct = false;
    bool m_blanked = false;                    // setBlanked()
    bool m_checkPosted = false;
    QPointer<DirectWindow> m_directWindow;    // owned by m_directContainer
    QPointer<QWidget> m_directContainer;      // the parent's child, beside this one
    QTimer *m_enterTimer = nullptr;

    // What the widgets over the picture look like, for the native window.
    QImage m_overlay;                         // none: nothing over the picture
    QRect m_overlayPixels;                    // where, in this widget's framebuffer's pixels
    bool m_overlayUploaded = false;
    bool m_overlayPosted = false;
    bool m_overlayShown = true;               // the newest copy is on screen
    bool m_copyingOverlay = false;            // their paints are ours
    unsigned m_overlayTexture = 0;
    std::unique_ptr<QOpenGLTextureBlitter> m_blitter;
    QTimer *m_presentTimer = nullptr;
};
