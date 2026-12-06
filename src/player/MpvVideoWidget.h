#pragma once

#include <QOpenGLWidget>

class MpvPlayer;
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
class MpvVideoWidget : public QOpenGLWidget
{
    Q_OBJECT
public:
    explicit MpvVideoWidget(MpvPlayer *player, QWidget *parent = nullptr);
    ~MpvVideoWidget() override;

    /// True once the render context exists; files loaded before this would
    /// play without a picture, so callers wait for ready() (or failed()).
    bool isReady() const { return m_ctx != nullptr; }
    /// True if the render context could not be created (no usable OpenGL).
    bool hasFailed() const { return m_failed; }

    /// Constant, so a new video's resolution never changes the layout.
    QSize sizeHint() const override { return {960, 540}; }
    QSize minimumSizeHint() const override { return {160, 90}; }

signals:
    void ready();
    /// No picture can be shown: OpenGL is missing or too old. Sound still
    /// works if the player is told not to decode video (vid=no).
    void failed(const QString &reason);

protected:
    void initializeGL() override;
    void paintGL() override;

private:
    void destroyRenderContext();
    void onContextAboutToBeDestroyed();

    MpvPlayer *m_player;
    mpv_render_context *m_ctx = nullptr;
    bool m_failed = false;
};
