#include "MpvVideoWidget.h"

#include "player/DiskHangs.h"
#include "player/MpvPlayer.h"
#include "player/PlaybackPolicy.h"
#include "player/StartupTrace.h"
#include "player/VrShader.h"

#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <QApplication>
#include <QContextMenuEvent>
#include <QDropEvent>
#include <QGraphicsOpacityEffect>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLTextureBlitter>
#include <QPainter>
#include <QPlatformSurfaceEvent>
#include <QResizeEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>
#include <QtMath>

#include <cmath>
#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

// A widget's effect turned off or on, with no repaint of the widgets around
// it (QGraphicsEffect::setEnabled() repaints the whole parent): only for a
// copy, which turns it back before Qt draws again. It drops the picture the
// effect kept too.
void setEffectQuietly(QWidget *w, bool on)
{
    QWidget *parent = w->parentWidget();
    const bool held = parent && parent->testAttribute(Qt::WA_UpdatesDisabled);
    if (parent)
        parent->setAttribute(Qt::WA_UpdatesDisabled, true);
    w->graphicsEffect()->setEnabled(on);
    if (parent)
        parent->setAttribute(Qt::WA_UpdatesDisabled, held);
}

void *getProcAddress(void * /*ctx*/, const char *name)
{
    QOpenGLContext *glctx = QOpenGLContext::currentContext();
    if (!glctx)
        return nullptr;
    return reinterpret_cast<void *>(glctx->getProcAddress(QByteArray(name)));
}

/// How long nothing must be drawn over the picture before mpv draws
/// directly: the controls' fade and a quick show again don't flip the way to
/// the screen back and forth.
constexpr int kDirectDelayMs = 250;

/// Below this, a fraction of a physical pixel is rounding, not a place
/// between two pixels (updateOverlay()).
constexpr qreal kPixelHair = 1e-4;

/// How long a change over the picture waits for the next frame to show it
/// on, while a video plays, before the picture is drawn again for it: longer
/// than a frame of a video at 10 fps and up, so those never draw a frame
/// twice for it (a heavy video late with its frames least of all).
constexpr int kPresentWaitMs = 120;

/// Whether the native window mpv draws into asks the system to let the mouse
/// through it to the widgets under it (Qt::WindowTransparentForInput).
/// Qt's macOS code passes clicks and the wheel through such a window, but
/// drops every move over it: QNSView's mouseMovedImpl returns early for a
/// view that is transparent for input, and the window's content view, which
/// would otherwise take the move, finds the native window the one under the
/// pointer (QCocoaWindow::childWindowAt() doesn't look at the flag) and
/// drops it too (Qt 6.4 to 6.10). The controls and the pointer would then
/// never come back over a playing picture. So on macOS the native window
/// takes the mouse itself, from the start, and hands it on to the video
/// widget, which shows the controls over a picture drawn in the window.
/// Windows hands the mouse of such a window to its parent
/// (qwindowscontext.cpp, qwindowspointerhandler.cpp), and X11 gives it an
/// empty input shape: there it goes through. VP_VIDEO_DIRECT=forward
/// makes any system take the macOS way (tests run it on Linux).
bool askInputThroughNativeWindow()
{
#ifdef Q_OS_MACOS
    return false;
#else
    return qgetenv("VP_VIDEO_DIRECT") != "forward";
#endif
}

// On Windows the native window is a plain child window, as mpv's own window
// is, never a layered one (WS_EX_LAYERED). Qt 6.10 makes a child window
// layered when it lets the mouse through (Qt::WindowTransparentForInput) or
// when its format has an alpha channel, and asks the desktop window manager
// to blend it by that alpha (qwindowswindow.cpp: WindowCreationData::
// initialize() calls setWindowOpacity() for every window, and
// setWindowLayered() wants a layer for either); Qt 6.9 and earlier did that
// for top-level windows alone. Windows has layered child windows only from
// Windows 8, and only for an app whose manifest declares Windows 8 support
// (Microsoft's "Window Features" and "Using Windows"; this app has no
// manifest), and how OpenGL drawn into a layered child window reaches the
// screen is up to the system and the graphics driver: through a slower
// copy, or not at all, the sound playing over a still picture. The window
// needs no layer: Qt itself hands the mouse of a child window that lets it
// through to the window under it (qwindowscontext.cpp), and the picture is
// opaque.
// So the window asks for no alpha channel (directWindowFormat()), and any
// layer Qt still puts on it is taken off (keepPlainChildWindow()).

/// The format of the native window: the widget's context's, which it is
/// drawn with. On Windows without an alpha channel: Qt's Windows OpenGL asks
/// every pixel format for 8 bits of alpha when none is named
/// (qwindowsglcontext.cpp), so the context's format always has them. The
/// window's own format doesn't choose its pixel format there (the context's
/// does, when it is first made current on the window): it only tells Qt
/// whether the window is see-through.
QSurfaceFormat directWindowFormat(QSurfaceFormat format)
{
#ifdef Q_OS_WIN
    format.setAlphaBufferSize(0);
#endif
    return format;
}

enum class Layer {
    None,       // a plain child window (and everywhere but Windows)
    TakenOff,   // Qt had made it layered: it is a plain one again
    Stays,      // still layered
};

/// Takes a layer that Qt put on the native window off it again (Windows),
/// and says whether there was one, and whether it went. None where there is
/// no native window yet.
Layer keepPlainChildWindow(QWindow *window)
{
#ifdef Q_OS_WIN
    if (!window || !window->handle())
        return Layer::None;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!(style & WS_EX_LAYERED))
        return Layer::None;
    // As Qt itself takes it off a window that no longer needs one
    // (setWindowLayered()).
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~LONG_PTR(WS_EX_LAYERED));
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) ? Layer::Stays : Layer::TakenOff;
#else
    Q_UNUSED(window);
    return Layer::None;
#endif
}

} // namespace

/// The native window mpv draws into directly. It sits exactly over the video
/// widget, takes no keyboard focus (the keys stay with the window's widgets,
/// though a press on it makes their window the active one, nativeEvent()),
/// and, where the system lets it, lets the mouse through to the widgets
/// under it, so the window behaves as if it weren't there. Where the system
/// hands it mouse events anyway, or it doesn't ask to let them through
/// (macOS: askInputThroughNativeWindow()), it passes them, the wheel, the
/// right-click menu and drags on to the video widget, and the video widget
/// lays no widgets over it.
class MpvVideoWidget::DirectWindow : public QWindow
{
public:
    explicit DirectWindow(MpvVideoWidget *video)
        : m_video(video)
    {
        setObjectName(QStringLiteral("DirectVideoWindow"));
        setSurfaceType(QSurface::OpenGLSurface);
        setFlag(Qt::WindowDoesNotAcceptFocus);
        // Not where the system would drop the mouse's moves over it
        // (macOS): it takes the mouse, and hands it on, below.
        if (video->m_askInputThrough)
            setFlag(Qt::WindowTransparentForInput);
    }

protected:
    void exposeEvent(QExposeEvent *) override
    {
        if (isExposed())
            m_video->renderDirect();
    }

    bool event(QEvent *e) override
    {
        switch (e->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseMove: {
            m_video->inputNotPassedThrough();
            auto *me = static_cast<QMouseEvent *>(e);
            const QPointF local = me->position();
            QMouseEvent fwd(me->type(), local, m_video->mapTo(m_video->window(), local),
                            me->globalPosition(), me->button(), me->buttons(), me->modifiers(),
                            me->pointingDevice());
            QApplication::sendEvent(m_video, &fwd);
            // QWindow's own handling makes the right button's context menu
            // event (as Qt does for the widgets' window), which comes back
            // here and goes on to the widgets as well.
            QWindow::event(e);
            e->setAccepted(fwd.isAccepted());
            return true;
        }
        case QEvent::Wheel: {
            // Qt hands a wheel event that it didn't get from the system to
            // its receiver alone, so pass it up the widgets here, as Qt
            // does with the system's own.
            m_video->inputNotPassedThrough();
            auto *we = static_cast<QWheelEvent *>(e);
            bool accepted = false;
            for (QWidget *w = m_video; w; w = w->parentWidget()) {
                QWheelEvent fwd(m_video->mapTo(w, we->position()), we->globalPosition(), we->pixelDelta(),
                                we->angleDelta(), we->buttons(), we->modifiers(), we->phase(), we->inverted(),
                                we->source(), we->pointingDevice());
                fwd.setAccepted(false);
                QApplication::sendEvent(w, &fwd);
                if (fwd.isAccepted()) {
                    accepted = true;
                    break;
                }
                if (w->isWindow())
                    break;
            }
            e->setAccepted(accepted);
            return true;
        }
        case QEvent::ContextMenu: {
            auto *ce = static_cast<QContextMenuEvent *>(e);
            QContextMenuEvent fwd(ce->reason(), ce->pos(), ce->globalPos(), ce->modifiers());
            QApplication::sendEvent(m_video, &fwd);
            e->setAccepted(fwd.isAccepted());
            return true;
        }
#if QT_CONFIG(draganddrop)
        case QEvent::DragEnter:
        case QEvent::DragMove:
        case QEvent::Drop:
        case QEvent::DragLeave:
            forwardDrag(e);
            return true;
#endif
        case QEvent::PlatformSurface:
            // Qt has just made the native window (Qt 6.10 on Windows: a
            // layered one): a plain child window, before it is first shown.
            if (static_cast<QPlatformSurfaceEvent *>(e)->surfaceEventType()
                == QPlatformSurfaceEvent::SurfaceCreated) {
                switch (keepPlainChildWindow(this)) {
                case Layer::None:
                    break;
                case Layer::TakenOff:
                    qInfo("Video: Qt made the video's own window a layered window; "
                          "it is a plain child window again");
                    break;
                case Layer::Stays:
                    // renderDirect() says so, and draws in the window instead.
                    break;
                }
            }
            break;
        default:
            break;
        }
        return QWindow::event(e);
    }

#ifdef Q_OS_WIN
    // A press on the picture of a window behind another app's makes the
    // window the active one, as a press anywhere else on it does. Windows
    // first asks the window under the pointer whether the press activates
    // (WM_MOUSEACTIVATE), and Qt answers no for a window that takes no
    // keyboard focus, as this one, without asking the windows it sits in
    // (Qt 6.10's qwindowscontext.cpp): the press reached the player, which
    // stayed behind the other app's window. Windows' own answer for a child
    // window (DefWindowProc) passes the question on to its parent, whose
    // answer counts, as with mpv's own window in plain mpv; and a child
    // window is never the one activated: the player's window is, and the
    // keyboard stays with its widgets. Pen and touch (WM_POINTERACTIVATE)
    // are left as Qt answers them.
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override
    {
        const auto *msg = static_cast<const MSG *>(message);
        if (eventType == "windows_generic_MSG" && msg->message == WM_MOUSEACTIVATE) {
            *result = DefWindowProcW(msg->hwnd, msg->message, msg->wParam, msg->lParam);
            return true;
        }
        return QWindow::nativeEvent(eventType, message, result);
    }
#endif

private:
#if QT_CONFIG(draganddrop)
    /// To the first widget under the picture that takes drops, as Qt finds
    /// one for a drag over the widgets themselves. (Where the system hands
    /// drags to the window under the pointer, as macOS does.)
    void forwardDrag(QEvent *e)
    {
        QWidget *target = m_video;
        while (target && !target->acceptDrops() && !target->isWindow())
            target = target->parentWidget();
        if (!target || !target->acceptDrops()) {
            e->ignore();
            return;
        }
        if (e->type() == QEvent::DragLeave) {
            QDragLeaveEvent fwd;
            QApplication::sendEvent(target, &fwd);
            return;
        }
        auto *de = static_cast<QDropEvent *>(e);
        const QPointF pos = m_video->mapTo(target, de->position());
        if (e->type() == QEvent::Drop) {
            QDropEvent fwd(pos, de->possibleActions(), de->mimeData(), de->buttons(), de->modifiers());
            QApplication::sendEvent(target, &fwd);
            de->setDropAction(fwd.dropAction());
            de->setAccepted(fwd.isAccepted());
            return;
        }
        auto *me = static_cast<QDragMoveEvent *>(e);
        if (e->type() == QEvent::DragEnter) {
            QDragEnterEvent fwd(pos.toPoint(), me->possibleActions(), me->mimeData(), me->buttons(), me->modifiers());
            QApplication::sendEvent(target, &fwd);
            me->setDropAction(fwd.dropAction());
            me->setAccepted(fwd.isAccepted());
        } else {
            QDragMoveEvent fwd(pos.toPoint(), me->possibleActions(), me->mimeData(), me->buttons(), me->modifiers());
            QApplication::sendEvent(target, &fwd);
            me->setDropAction(fwd.dropAction());
            me->setAccepted(fwd.isAccepted());
        }
    }
#endif

    MpvVideoWidget *m_video;
};

MpvVideoWidget::MpvVideoWidget(MpvPlayer *player, QWidget *parent)
    : QOpenGLWidget(parent)
    , m_player(player)
    , m_directAllowed(qgetenv("VP_VIDEO_DIRECT") != "0")
    , m_overlaysAllowed(qgetenv("VP_VIDEO_DIRECT") != "bare")
    , m_askInputThrough(askInputThroughNativeWindow())
    // A native window that doesn't ask gets the mouse: the controls go
    // over a picture drawn in the window from the start, never over the
    // native window, where they would get no mouse.
    , m_inputNotPassed(!m_askInputThrough)
{
    Q_ASSERT(player && player->mode() == MpvPlayer::Mode::Render);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    // No cache on disk of the OpenGL programs Qt builds for this widget (the
    // window's picture put together, the controls laid over a picture drawn
    // directly). Qt would save each one it builds the first time on a
    // computer (and after a new graphics driver), on the thread that built
    // it, the window's, and sync the file to disk there: a sync waits until
    // the disk has written everything else pending on it, a tenth of a
    // second or more on a busy disk, while the window stops answering.
    // Building them again on each start takes a moment (the graphics driver
    // keeps its own cache, written on threads of its own). Qt reads this as
    // it builds the first program of each window, after this.
    QCoreApplication::setAttribute(Qt::AA_DisableShaderDiskCache);

    // With the default (NoPartialUpdate) Qt 6.10 discards the old picture
    // before each paint with a GL call that fails (GL_INVALID_ENUM), and mpv's
    // gpu-next renderer logs that error as its own, once per frame. paintGL()
    // always draws the whole widget, so nothing needs discarding.
    setUpdateBehavior(QOpenGLWidget::PartialUpdate);

    // mpv stops drawing when there is no video (nothing loaded, or an audio
    // file); repaint then so the last picture does not linger. Whether mpv
    // can draw directly depends on there being a picture too.
    connect(player, &MpvPlayer::videoSizeChanged, this, [this] {
        redraw();
        scheduleDirectCheck();
    });
    connect(player, &MpvPlayer::idleChanged, this, [this] {
        redraw();
        scheduleDirectCheck();
    });

    // The player goes on with another engine (DiskHangs.h): its picture is
    // drawn from then on, where this one's was.
    const auto drew = std::make_shared<bool>(false);   // from engineGoes() to engineCame()
    connect(DiskHangs::of(player), &DiskHangs::engineGoes, this, [this, drew] {
        *drew = m_ctx != nullptr;
        if (!m_ctx)
            return;
        makeCurrent();
        destroyRenderContext();
        doneCurrent();
    });
    connect(DiskHangs::of(player), &DiskHangs::engineCame, this, [this, drew] {
        if (!std::exchange(*drew, false))
            return;
        makeCurrent();
        initializeGL();
        doneCurrent();
        redraw();
    });

    m_enterTimer = new QTimer(this);
    m_enterTimer->setSingleShot(true);
    m_enterTimer->setInterval(kDirectDelayMs);
    connect(m_enterTimer, &QTimer::timeout, this, [this] {
        if (directPossible())
            enterDirect();
    });
    m_presentTimer = new QTimer(this);
    m_presentTimer->setSingleShot(true);
    connect(m_presentTimer, &QTimer::timeout, this, [this] {
        if (!m_overlayShown)
            renderDirect();
    });
    watchSiblings();
}

MpvVideoWidget::~MpvVideoWidget()
{
    // ~QOpenGLWidget destroys the context after this destructor has run, and
    // the context then emits aboutToBeDestroyed. Drop the connection first, so
    // the slot never runs on a half-destroyed widget (debug builds abort,
    // release builds are undefined behaviour). The render context is freed
    // below anyway.
    if (QOpenGLContext *ctx = context())
        disconnect(ctx, nullptr, this, nullptr);
    if (QWidget *p = parentWidget())
        p->removeEventFilter(this);
    // The native window goes first: nothing may draw into it once the
    // render context is gone (its container is the parent's child, and
    // would outlive this widget).
    m_direct = false;
    delete m_directContainer;
    m_directContainer = nullptr;
    m_directWindow = nullptr;
    makeCurrent();
    freeOverlayGl();
    destroyRenderContext();
    doneCurrent();
}

void MpvVideoWidget::initializeGL()
{
    // initializeGL runs again if Qt recreates the GL context (e.g. after the
    // widget moves to another top-level window); free the old one first.
    destroyRenderContext();
    startuptrace::mark("OpenGL ready");

    // On an OpenGL that draws on the CPU (no GPU driver, a virtual machine,
    // Xvfb), mpv's full renderer showed some formats black or misshapen;
    // its simple mode draws them correctly (PlaybackPolicy.h). Set before
    // the render context exists, so its first frame already uses it.
    const QByteArray renderer = reinterpret_cast<const char *>(
        context()->functions()->glGetString(GL_RENDERER));
    const bool simple = playback::isSoftwareGlRenderer(renderer);
    vrshader::setRendererSimple(simple);   // which runs no shaders
    if (simple) {
        qInfo("OpenGL renderer \"%s\" draws in software: using mpv's gpu-dumb-mode",
              renderer.constData());
        mpv_set_property_string(m_player->handle(), "gpu-dumb-mode", "yes");
    }

    mpv_opengl_init_params glInit{};
    glInit.get_proc_address = &getProcAddress;

    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &glInit},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };

    const int err = mpv_render_context_create(&m_ctx, m_player->handle(), params);
    if (err < 0) {
        m_ctx = nullptr;
        m_failed = true;
        qWarning("mpv: could not create the OpenGL render context: %s", mpv_error_string(err));
        emit failed(QString::fromUtf8(mpv_error_string(err)));
        return;
    }
    m_failed = false;

    // Called from mpv's render thread whenever a new frame is due. One
    // redraw at a time is on its way: it draws the newest frame.
    mpv_render_context_set_update_callback(m_ctx, [](void *ctx) {
        auto *self = static_cast<MpvVideoWidget *>(ctx);
        self->m_framesAsked.fetch_add(1);
        if (!self->m_redrawPosted.exchange(true)) {
            QMetaObject::invokeMethod(self, [self] {
                self->m_redrawPosted = false;
                self->redraw();
            }, Qt::QueuedConnection);
        }
    }, this);

    connect(context(), &QOpenGLContext::aboutToBeDestroyed,
            this, &MpvVideoWidget::onContextAboutToBeDestroyed, Qt::UniqueConnection);

    startuptrace::mark("video surface ready");
    emit ready();
    scheduleDirectCheck();
}

void MpvVideoWidget::paintGL()
{
    if (m_ctx) {
        // The asks made before this call are the ones it answers: mpv hands
        // over each frame before it asks for it to be drawn.
        const quint64 asked = m_framesAsked.load();
        // Always let mpv draw the frame it has ready, even when it is cleared
        // away below: mpv waits for each frame it hands over to be drawn (up
        // to 200 ms, "mpv_render_context_render() not being called"), and
        // holds up playback, pausing and seeking meanwhile. The first frame
        // of a file often comes before its size is known here.
        const qreal dpr = devicePixelRatioF();
        mpv_opengl_fbo fbo{};
        fbo.fbo = int(defaultFramebufferObject());
        fbo.w = qRound(width() * dpr);
        fbo.h = qRound(height() * dpr);
        int flipY = 1;

        mpv_render_param params[] = {
            {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
            {MPV_RENDER_PARAM_FLIP_Y, &flipY},
            {MPV_RENDER_PARAM_INVALID, nullptr},
        };
        mpv_render_context_render(m_ctx, params);
        m_framesAnswered = asked;
        if (!m_player->isIdle() && m_player->videoSize().isValid() && !m_blanked)
            startuptrace::pictureDrawn();
    }
    if (!m_ctx || m_player->isIdle() || !m_player->videoSize().isValid() || m_blanked) {
        // Nothing loaded, or no video (an audio file), or a song's card over
        // it (setBlanked()): black, so the last picture does not linger.
        QOpenGLFunctions *f = context()->functions();
        // On this widget's own framebuffer, whole: mpv's drawing above may
        // leave another bound, or a scissor on (a picture it drew of a file
        // opened ahead, MpvPlayer::preload(), is cleared away here).
        f->glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
        f->glDisable(GL_SCISSOR_TEST);
        f->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        f->glClearColor(0.f, 0.f, 0.f, 1.f);
        f->glClear(GL_COLOR_BUFFER_BIT);
    }
}

// QOpenGLWidget starts its OpenGL context when it is shown: on its first
// resize to a size that isn't empty, and again on each paint until that
// works. Only once it does does it call initializeGL(); if it can't (no
// OpenGL driver, a broken one, or a window drawn with another graphics API)
// it prints "QOpenGLWidget: Failed to create context" and tells nobody. With
// no word from here, MainWindow would hold the files opened meanwhile for
// ever, and nothing would play. So right after each of those tries, a
// widget whose context still isn't valid reports that no picture can be
// shown, as when mpv refuses the context (initializeGL()).
void MpvVideoWidget::resizeEvent(QResizeEvent *event)
{
    QOpenGLWidget::resizeEvent(event);
    if (!event->size().isEmpty())   // an empty size isn't tried
        failIfNoContext();
}

void MpvVideoWidget::paintEvent(QPaintEvent *event)
{
    QOpenGLWidget::paintEvent(event);
    failIfNoContext();
}

void MpvVideoWidget::failIfNoContext()
{
    if (m_failed || isValid())
        return;
    // Reported from the event loop, not from inside the resize or paint
    // (one comes in the middle of the window's show()): MainWindow then
    // starts the files it held. Until then hasFailed() stays false, so a
    // file opened meanwhile waits with them, for vid=no to be set first.
    // (Tries again before then queue reports of their own: the first one
    // reports, the rest find it done.)
    QMetaObject::invokeMethod(this, [this] {
        if (m_failed || isValid())
            return;   // reported already, or a later paint started it after all
        m_failed = true;
        qWarning("No OpenGL context for the video: no picture can be shown");
        emit failed(tr("OpenGL could not be started"));
    }, Qt::QueuedConnection);
}

// Note: freeing the render context while a file plays makes mpv drop that
// file's video for good (render.h); the next file shows video again. This
// only happens if the widget is moved to another top-level window.
void MpvVideoWidget::onContextAboutToBeDestroyed()
{
    // The native window draws with this context: not any more.
    m_enterTimer->stop();
    leaveDirect(false);
    makeCurrent();
    freeOverlayGl();
    destroyRenderContext();
    doneCurrent();
}

void MpvVideoWidget::destroyRenderContext()
{
    if (!m_ctx)
        return;
    mpv_render_context_set_update_callback(m_ctx, nullptr, nullptr);
    mpv_render_context_free(m_ctx);
    m_ctx = nullptr;
}

// ---------------------------------------------------------------------------
// Drawing directly into a native window

void MpvVideoWidget::redraw()
{
    if (m_direct)
        renderDirect();
    else
        update();
}

void MpvVideoWidget::setBlanked(bool on)
{
    if (on == m_blanked)
        return;
    m_blanked = on;
    if (on && m_direct) {
        // The native window over this widget still shows the last picture:
        // black here first, then it goes.
        m_enterTimer->stop();
        leaveDirect();
        return;
    }
    update();
    scheduleDirectCheck();
}

void MpvVideoWidget::renderDirect()
{
    if (!m_direct || !m_ctx || !m_directWindow || !m_directWindow->isExposed())
        return;
    // Never into a layered window (Windows): its picture might not reach
    // the screen, and nothing here would tell (the note before
    // directWindowFormat()).
    if (keepPlainChildWindow(m_directWindow) == Layer::Stays) {
        qWarning("Video: the video's own window stays a layered window; drawing in the window as before");
        m_directBroken = true;
        leaveDirect(false);
        return;
    }
    QOpenGLContext *ctx = context();
    // The widget's own context, made current on the native window: mpv's
    // render context belongs to it, with its textures and shaders.
    if (!ctx || !ctx->makeCurrent(m_directWindow)) {
        qWarning("Video: could not draw into the video's own window; drawing in the window as before");
        m_directBroken = true;
        leaveDirect(false);
        return;
    }
    const quint64 asked = m_framesAsked.load();
    const qreal dpr = m_directWindow->devicePixelRatio();
    mpv_opengl_fbo fbo{};
    fbo.fbo = int(ctx->defaultFramebufferObject());
    fbo.w = qRound(m_directWindow->width() * dpr);
    fbo.h = qRound(m_directWindow->height() * dpr);
    int flipY = 1;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
        {MPV_RENDER_PARAM_FLIP_Y, &flipY},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    mpv_render_context_render(m_ctx, params);
    m_framesAnswered = asked;
    const bool picture = !m_player->isIdle() && m_player->videoSize().isValid();
    if (picture) {
        startuptrace::pictureDrawn();
    } else {
        // As paintGL(): black, so no picture lingers (only for a moment: no
        // picture is no reason to draw directly).
        QOpenGLFunctions *f = ctx->functions();
        f->glBindFramebuffer(GL_FRAMEBUFFER, ctx->defaultFramebufferObject());
        f->glDisable(GL_SCISSOR_TEST);
        f->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        f->glClearColor(0.f, 0.f, 0.f, 1.f);
        f->glClear(GL_COLOR_BUFFER_BIT);
    }
    if (!m_overlay.isNull())
        drawOverlay(ctx, fbo.w, fbo.h);
    m_overlayShown = true;
    ctx->swapBuffers(m_directWindow);
    ++m_framesDrawnDirect;
    // A frame on screen, as after Qt puts the window together: whoever
    // counts frames by this signal counts these too.
    emit frameSwapped();
}

bool MpvVideoWidget::coveredBySibling() const
{
    const QWidget *p = parentWidget();
    if (!p)
        return false;
    const QRect mine = geometry();
    for (QObject *o : p->children()) {
        auto *w = qobject_cast<QWidget *>(o);
        if (!w || w == this || w == m_directContainer || w->isWindow())
            continue;
        if (w->isVisible() && w->geometry().intersects(mine))
            return true;
    }
    return false;
}

bool MpvVideoWidget::directPending() const
{
    return m_checkPosted || (m_enterTimer && m_enterTimer->isActive());
}

bool MpvVideoWidget::directPossible() const
{
    if (!m_directAllowed || m_directBroken || !m_ctx || !context())
        return false;
    if (!isVisible() || width() <= 0 || height() <= 0)
        return false;
    if (m_player->isIdle() || !m_player->videoSize().isValid() || m_blanked)
        return false;
    return overlaysOnTop() || !coveredBySibling();
}

bool MpvVideoWidget::overlaysOnTop() const
{
    return m_overlaysAllowed && !m_inputNotPassed;
}

void MpvVideoWidget::inputNotPassedThrough()
{
    if (m_inputNotPassed || !m_overlaysAllowed)
        return;
    m_inputNotPassed = true;
    qInfo("Video: the system gives the mouse to the video's own window; "
          "the controls show over a picture drawn in the window");
    // The widgets over the picture would get no mouse: away from the
    // native window while there are any.
    m_overlay = QImage();
    if (m_direct && coveredBySibling()) {
        m_enterTimer->stop();
        leaveDirect();
    }
}

void MpvVideoWidget::scheduleDirectCheck()
{
    if (m_checkPosted)
        return;
    m_checkPosted = true;
    QMetaObject::invokeMethod(this, [this] {
        m_checkPosted = false;
        updateDirect();
    }, Qt::QueuedConnection);
}

void MpvVideoWidget::updateDirect()
{
    if (directPossible()) {
        if (!m_direct && !m_enterTimer->isActive())
            m_enterTimer->start();
    } else {
        m_enterTimer->stop();
        if (m_direct)
            leaveDirect();
    }
}

void MpvVideoWidget::placeDirectWindow()
{
    if (m_directContainer)
        m_directContainer->setGeometry(geometry());
}

void MpvVideoWidget::enterDirect()
{
    if (m_direct)
        return;
    if (!m_directContainer) {
        m_directWindow = new DirectWindow(this);
        m_directWindow->setFormat(directWindowFormat(context()->format()));
        m_directContainer = QWidget::createWindowContainer(m_directWindow, parentWidget());
        m_directContainer->setObjectName(QStringLiteral("DirectVideo"));
        // Drags over the picture go to the widgets under it, as without it.
        m_directContainer->setAcceptDrops(false);
        m_directContainer->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_directContainer->setFocusPolicy(Qt::NoFocus);
        m_directContainer->hide();
    }
    // Just above this widget among the widgets beside it, under those over
    // the picture: on screen a native window is above them all anyway, but
    // Qt goes on painting them (and copying them, updateOverlay()) only
    // while nothing it counts above them covers them.
    {
        const QObjectList siblings = parentWidget()->children();
        for (qsizetype i = siblings.indexOf(this) + 1; i < siblings.size(); ++i) {
            auto *w = qobject_cast<QWidget *>(siblings.at(i));
            if (w && w != m_directContainer && !w->isWindow()) {
                m_directContainer->stackUnder(w);
                break;
            }
        }
    }
    placeDirectWindow();
    m_directWindow->setCursor(cursor());
    m_framesDrawnDirect = 0;
    m_direct = true;
    updateOverlay();
    m_directContainer->show();
    renderDirect();   // if not exposed yet, its expose event draws
    emit directChanged(true);
}

void MpvVideoWidget::leaveDirect(bool drawHereFirst)
{
    if (!m_direct)
        return;
    m_direct = false;
    m_overlay = QImage();
    m_presentTimer->stop();
    // This widget still holds the picture from before the switch: draw the
    // current frame here first, and only then take the native window away,
    // so no old picture shows for a moment.
    if (drawHereFirst && m_ctx && isVisible())
        repaint();
    else
        update();
    if (m_directContainer)
        m_directContainer->hide();
    emit directChanged(false);
}

void MpvVideoWidget::watchSiblings()
{
    QWidget *p = parentWidget();
    if (!p)
        return;
    p->installEventFilter(this);
    for (QObject *o : p->children())
        if (o != this)
            watchTree(o);
}

void MpvVideoWidget::watchTree(QObject *o)
{
    if (!o->isWidgetType() || o == m_directContainer)
        return;
    o->installEventFilter(this);   // once, however often it is called
    for (QObject *child : o->children())
        watchTree(child);
}

bool MpvVideoWidget::event(QEvent *e)
{
    switch (e->type()) {
    case QEvent::Move:
    case QEvent::Resize:
        placeDirectWindow();
        scheduleDirectCheck();
        break;
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::ZOrderChange:
        scheduleDirectCheck();
        break;
    case QEvent::CursorChange:
        if (m_directWindow)
            m_directWindow->setCursor(cursor());
        break;
    case QEvent::ParentAboutToChange:
        if (QWidget *p = parentWidget())
            p->removeEventFilter(this);
        m_enterTimer->stop();
        leaveDirect(false);
        delete m_directContainer;
        m_directContainer = nullptr;
        m_directWindow = nullptr;
        break;
    case QEvent::ParentChange:
        watchSiblings();
        scheduleDirectCheck();
        break;
    default:
        break;
    }
    return QOpenGLWidget::event(e);
}

bool MpvVideoWidget::eventFilter(QObject *watched, QEvent *e)
{
    if (watched == parentWidget()) {
        switch (e->type()) {
        case QEvent::ChildAdded:
            if (QObject *child = static_cast<QChildEvent *>(e)->child(); child != this)
                watchTree(child);
            scheduleDirectCheck();
            scheduleOverlayUpdate();
            break;
        case QEvent::ChildRemoved:
            scheduleDirectCheck();
            scheduleOverlayUpdate();
            break;
        case QEvent::CursorChange:
            if (m_directWindow)
                m_directWindow->setCursor(cursor());
            break;
        default:
            break;
        }
        return false;
    }
    if (watched == m_directContainer)
        return false;
    // A widget beside this one, or one inside it.
    const bool sibling = watched->parent() == parentWidget();
    switch (e->type()) {
    case QEvent::Paint:
        // Qt drew it anew, under the native window: copy it for there (if
        // it is over the picture: not the playlist beside it).
        if (m_direct && !m_copyingOverlay && !m_overlayPosted) {
            QObject *top = watched;
            while (top->parent() && top->parent() != parentWidget())
                top = top->parent();
            if (top->isWidgetType() && static_cast<QWidget *>(top)->geometry().intersects(geometry()))
                scheduleOverlayUpdate();
        }
        break;
    case QEvent::ChildAdded:
        watchTree(static_cast<QChildEvent *>(e)->child());
        break;
    case QEvent::Show:
        if (sibling && m_direct && !overlaysOnTop()) {
            // A widget over the picture is about to be drawn, and it can't
            // be laid over the native window: away from it now, before the
            // window is put together with the widget.
            auto *w = static_cast<QWidget *>(watched);
            if (!w->isWindow() && w->geometry().intersects(geometry())) {
                m_enterTimer->stop();
                leaveDirect();
                break;
            }
        }
        if (sibling)
            scheduleDirectCheck();
        scheduleOverlayUpdate();
        break;
    case QEvent::Hide:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::ZOrderChange:
        if (sibling)
            scheduleDirectCheck();
        scheduleOverlayUpdate();
        break;
    default:
        break;
    }
    return false;
}

// ---------------------------------------------------------------------------
// The widgets over the picture, laid over it in the native window

QList<QWidget *> MpvVideoWidget::overlays() const
{
    QList<QWidget *> out;
    const QWidget *p = parentWidget();
    if (!p)
        return out;
    const QRect mine = geometry();
    const QObjectList siblings = p->children();
    for (qsizetype i = siblings.indexOf(const_cast<MpvVideoWidget *>(this)) + 1; i < siblings.size(); ++i) {
        auto *w = qobject_cast<QWidget *>(siblings.at(i));
        if (w && w != m_directContainer && !w->isWindow() && w->isVisible() && w->geometry().intersects(mine))
            out.append(w);
    }
    return out;
}

void MpvVideoWidget::scheduleOverlayUpdate()
{
    if (!m_direct || !overlaysOnTop() || m_overlayPosted)
        return;
    m_overlayPosted = true;
    QMetaObject::invokeMethod(this, [this] { updateOverlay(); }, Qt::QueuedConnection);
}

void MpvVideoWidget::updateOverlay()
{
    m_overlayPosted = false;
    if (!m_direct || !overlaysOnTop()) {
        m_overlay = QImage();
        return;
    }
    const QList<QWidget *> over = overlays();
    const QRect mine = geometry();
    QRect box;
    for (const QWidget *w : over)
        box |= w->geometry() & mine;
    if (box.isEmpty()) {
        if (!m_overlay.isNull()) {
            m_overlay = QImage();
            presentSoon();
        }
        return;
    }
    // Laid over the frame pixel for pixel, each widget drawn as Qt draws it
    // in the window. Qt draws a widget at its place in the window's logical
    // pixels times the scaling: at 125 %, 150 % or 175 %, often between two
    // physical pixels. The copy starts at a logical place whose physical
    // one is a whole pixel (a multiple of 4 logical pixels at 125 % and
    // 175 %, of 2 at 150 %), and each widget sits in it a whole number of
    // logical pixels in: every line, letter and icon falls on the copy's
    // pixels as on the window's, and the copy covers whole pixels of the
    // frame. A copy made from the widgets' own corner and laid over their
    // logical box times the scaling (not whole pixels) was stretched and
    // shifted by a fraction of a pixel: the controls looked soft, up to a
    // pixel away from where Qt draws them (tst_window_size,
    // controlsOverThePictureLookAsQtDrawsThem).
    const qreal dpr = devicePixelRatioF();
    QRect logical;   // in the window
    const QRect mineInWindow(mapTo(window(), QPoint(0, 0)), size());
    for (const QWidget *w : over)
        logical |= QRect(w->mapTo(window(), QPoint(0, 0)), w->size()) & mineInWindow;
    int step = 1;   // logical pixels from one whole physical pixel to the next
    for (int n = 1; n <= 8; ++n) {
        if (qAbs(n * dpr - qRound(n * dpr)) < kPixelHair) {
            step = n;
            break;
        }
    }
    const auto down = [step](int v) { return int(std::floor(double(v) / step)) * step; };
    const QPoint start(down(logical.left()), down(logical.top()));
    const QPointF origin = overlayOrigin(dpr);
    const QPoint first(qRound(start.x() * dpr - origin.x()), qRound(start.y() * dpr - origin.y()));
    const QPoint end(qCeil((logical.right() + 1) * dpr - origin.x() - kPixelHair),
                     qCeil((logical.bottom() + 1) * dpr - origin.y() - kPixelHair));
    const QRect pixels(first, QSize(end.x() - first.x(), end.y() - first.y()));
    if (pixels.isEmpty()) {
        if (!m_overlay.isNull()) {
            m_overlay = QImage();
            presentSoon();
        }
        return;
    }
    const auto canvas = [&] {
        QImage image(pixels.size(), QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        return image;
    };
    // Where `w` starts in the copy: whole logical pixels.
    const auto at = [&](const QWidget *w) { return w->mapTo(window(), QPoint(0, 0)) - start; };
    QImage image = canvas();
    // Each as Qt draws it in the window, bottom one first. Their paint
    // events meanwhile are this copy's, not Qt's.
    m_copyingOverlay = true;
    for (QWidget *w : over) {
        auto *fade = qobject_cast<QGraphicsOpacityEffect *>(w->graphicsEffect());
        if (!fade || !fade->isEnabled()) {
            w->render(&image, at(w), QRegion(), QWidget::DrawChildren);
            continue;
        }
        // A fade (the controls' opacity effect): copied without it and laid
        // on here. Through the effect, a copy showed the picture the effect
        // kept from the window (drawn elsewhere: nothing in the copy) until
        // something inside changed; paused, nothing does, and the controls
        // never came over the picture. A step of the fade is no paint event
        // either: each is copied as it comes.
        connect(fade, &QGraphicsOpacityEffect::opacityChanged, this,
                &MpvVideoWidget::scheduleOverlayUpdate, Qt::UniqueConnection);
        if (fade->opacity() <= 0.0)
            continue;
        if (fade->opacity() >= 1.0) {
            // Whole: Qt draws it as if it had no effect
            // (QGraphicsOpacityEffect::draw()). (Until anything in it
            // changes, Qt may still lay the picture of it that the fade
            // made, as below: as sharp, its letters and icons maybe a pixel
            // apart.)
            setEffectQuietly(w, false);
            w->render(&image, at(w), QRegion(), QWidget::DrawChildren);
            setEffectQuietly(w, true);
            continue;
        }
        // As Qt draws a widget through its effect: into a picture of its
        // own, from its own corner, then laid in the window at its place
        // there rounded to a whole physical pixel
        // (QGraphicsOpacityEffect::draw()).
        QImage layer(QSize(w->size()) * dpr, QImage::Format_ARGB32_Premultiplied);
        layer.setDevicePixelRatio(dpr);
        layer.fill(Qt::transparent);
        setEffectQuietly(w, false);
        w->render(&layer, QPoint(), QRegion(), QWidget::DrawChildren);
        setEffectQuietly(w, true);
        const QPointF place = QPointF(w->mapTo(window(), QPoint(0, 0))) * dpr - origin;
        // Both on physical pixels for this: no scaling in between.
        layer.setDevicePixelRatio(1);
        image.setDevicePixelRatio(1);
        {
            QPainter painter(&image);
            painter.setOpacity(fade->opacity());
            painter.drawImage(QPoint(qRound(place.x()), qRound(place.y())) - pixels.topLeft(), layer);
        }
        image.setDevicePixelRatio(dpr);
    }
    m_copyingOverlay = false;
    m_overlay = std::move(image);
    m_overlayPixels = pixels;
    m_overlayUploaded = false;
    presentSoon();
}

QPointF MpvVideoWidget::overlayOrigin(qreal dpr) const
{
    // This widget's corner on the window's physical pixels, where Qt puts
    // the native window, as it rounds a child window's place
    // (QHighDpi::toNativeLocalPosition()); a whole pixel.
    const QPoint corner = mapTo(window(), QPoint(0, 0));
    return QPointF(qRound(corner.x() * dpr), qRound(corner.y() * dpr));
}

void MpvVideoWidget::presentSoon()
{
    m_overlayShown = false;
    if (!m_direct)
        return;
    // Playing, the next frame shows it; paused, or on a slow video, the
    // picture is drawn again for it.
    const bool waitForFrame = !m_player->isPaused() && !m_player->isIdle();
    if (!waitForFrame) {
        m_presentTimer->start(0);
    } else if (!m_presentTimer->isActive()) {
        m_presentTimer->start(kPresentWaitMs);
    }
}

void MpvVideoWidget::drawOverlay(QOpenGLContext *ctx, int fbWidth, int fbHeight)
{
    QOpenGLFunctions *f = ctx->functions();
    if (!m_blitter) {
        m_blitter = std::make_unique<QOpenGLTextureBlitter>();
        if (!m_blitter->create()) {
            qWarning("Video: could not draw the controls over the video's own window; drawing in the window as before");
            m_blitter.reset();
            m_overlay = QImage();
            m_directBroken = true;
            scheduleDirectCheck();
            return;
        }
    }
    if (!m_overlayTexture) {
        f->glGenTextures(1, &m_overlayTexture);
        m_overlayUploaded = false;
    }
    // On the unit the blitter reads, whichever mpv left active.
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, m_overlayTexture);
    if (!m_overlayUploaded) {
        const QImage rgba = m_overlay.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
#ifdef GL_PIXEL_UNPACK_BUFFER
        // From memory, not from a pixel buffer of mpv's left bound.
        if (ctx->isOpenGLES() ? ctx->format().majorVersion() >= 3 : ctx->format().version() >= qMakePair(2, 1))
            f->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
#endif
        f->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
#ifdef GL_UNPACK_ROW_LENGTH
        if (!ctx->isOpenGLES() || ctx->format().majorVersion() >= 3)
            f->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
        f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                        rgba.constBits());
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_overlayUploaded = true;
    }
    // Over mpv's frame, whatever state mpv left: the whole window, blended
    // (the copy's colours are premultiplied by its alpha).
    f->glBindFramebuffer(GL_FRAMEBUFFER, ctx->defaultFramebufferObject());
    f->glViewport(0, 0, fbWidth, fbHeight);
    f->glDisable(GL_SCISSOR_TEST);
    f->glDisable(GL_DEPTH_TEST);
    f->glDisable(GL_STENCIL_TEST);
    f->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    f->glEnable(GL_BLEND);
    f->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    // Pixel for pixel (updateOverlay()), unless the native window's
    // framebuffer isn't the size the copy was made for.
    const qreal dpr = devicePixelRatioF();
    const qreal sx = qreal(fbWidth) / qMax(1, qRound(width() * dpr));
    const qreal sy = qreal(fbHeight) / qMax(1, qRound(height() * dpr));
    const QRectF target(m_overlayPixels.x() * sx, m_overlayPixels.y() * sy,
                        m_overlayPixels.width() * sx, m_overlayPixels.height() * sy);
    m_blitter->bind();
    m_blitter->blit(m_overlayTexture, QOpenGLTextureBlitter::targetTransform(target, QRect(0, 0, fbWidth, fbHeight)),
                    QOpenGLTextureBlitter::OriginTopLeft);
    m_blitter->release();
    f->glDisable(GL_BLEND);
    f->glBindTexture(GL_TEXTURE_2D, 0);
}

void MpvVideoWidget::freeOverlayGl()
{
    // With this widget's context current.
    if (m_blitter) {
        m_blitter->destroy();
        m_blitter.reset();
    }
    if (m_overlayTexture) {
        if (QOpenGLContext *ctx = QOpenGLContext::currentContext())
            ctx->functions()->glDeleteTextures(1, &m_overlayTexture);
        m_overlayTexture = 0;
    }
    m_overlayUploaded = false;
}
