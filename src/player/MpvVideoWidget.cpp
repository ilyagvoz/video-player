#include "MpvVideoWidget.h"

#include "player/MpvPlayer.h"
#include "player/PlaybackPolicy.h"
#include "player/StartupTrace.h"

#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QResizeEvent>

namespace {

void *getProcAddress(void * /*ctx*/, const char *name)
{
    QOpenGLContext *glctx = QOpenGLContext::currentContext();
    if (!glctx)
        return nullptr;
    return reinterpret_cast<void *>(glctx->getProcAddress(QByteArray(name)));
}

} // namespace

MpvVideoWidget::MpvVideoWidget(MpvPlayer *player, QWidget *parent)
    : QOpenGLWidget(parent)
    , m_player(player)
{
    Q_ASSERT(player && player->mode() == MpvPlayer::Mode::Render);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    // With the default (NoPartialUpdate) Qt 6.10 discards the old picture
    // before each paint with a GL call that fails (GL_INVALID_ENUM), and mpv's
    // gpu-next renderer logs that error as its own, once per frame. paintGL()
    // always draws the whole widget, so nothing needs discarding.
    setUpdateBehavior(QOpenGLWidget::PartialUpdate);

    // mpv stops drawing when there is no video (nothing loaded, or an audio
    // file); repaint then so the last picture does not linger.
    connect(player, &MpvPlayer::videoSizeChanged, this, qOverload<>(&QWidget::update));
    connect(player, &MpvPlayer::idleChanged, this, qOverload<>(&QWidget::update));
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
    makeCurrent();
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
    if (playback::isSoftwareGlRenderer(renderer)) {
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

    // Called from mpv's render thread whenever a new frame is due.
    mpv_render_context_set_update_callback(m_ctx, [](void *ctx) {
        auto *self = static_cast<MpvVideoWidget *>(ctx);
        self->m_framesAsked.fetch_add(1);
        QMetaObject::invokeMethod(self, [self] { self->update(); }, Qt::QueuedConnection);
    }, this);

    connect(context(), &QOpenGLContext::aboutToBeDestroyed,
            this, &MpvVideoWidget::onContextAboutToBeDestroyed, Qt::UniqueConnection);

    startuptrace::mark("video surface ready");
    emit ready();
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
        if (!m_player->isIdle() && m_player->videoSize().isValid())
            startuptrace::pictureDrawn();
    }
    if (!m_ctx || m_player->isIdle() || !m_player->videoSize().isValid()) {
        // Nothing loaded, or no video (an audio file): black, so the last
        // picture does not linger.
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
    makeCurrent();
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
