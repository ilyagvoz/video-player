#pragma once

#include "player/VrView.h"

#include <QSize>
#include <QString>
#include <QVariantMap>

struct mpv_handle;

/// The flat VR view (VrView.h) drawn by the graphics chip, in mpv's renderer,
/// with a shader of the player's own (docs/vr.md, "On the graphics chip").
///
/// The filter (vrview::filterFor()) makes each view in the processor, from
/// frames copied back to memory: 8K at 60 frames a second, as VR films are,
/// came to about 7 a second on a fast PC. The shader reads the decoded frame
/// where it is, and a turn only changes two numbers of it.
///
/// It needs mpv's gpu-next renderer behind the render API (client API 2.7
/// on: the Windows and macOS builds). An older libmpv (Linux's), and a
/// player that draws nothing (tests), use the filter.
///
/// mpv shows the shader's picture where it would show the frame: the frame's
/// size stays what the decoder says, and video-aspect-override gives it the
/// view's shape (kShapeW:kShapeH).
namespace vrshader {

/// Whether this libmpv's render API draws with gpu-next, and in full: its
/// simple mode (gpu-dumb-mode, setRendererSimple()) runs no shaders.
bool rendererHasIt();
/// The window draws with mpv's gpu-dumb-mode, as it does where OpenGL is
/// made in software (MpvVideoWidget): the filter makes the view.
void setRendererSimple(bool simple);
/// Whether `client`'s core draws the flat view this way: its video output
/// is the render API's, not in its simple mode, and rendererHasIt().
bool usedBy(mpv_handle *client);
/// Whether the shader knows `projection` (the cube maps are the filter's).
bool knows(vrview::Projection projection);

/// The shader's file, for mpv's glsl-shaders, in a temporary folder that
/// goes as the app ends: written there again, under a new name, whenever it
/// has gone (a cleaner emptied the folder). Empty if it couldn't be.
QString file();
/// Its parameters for `layout` from frames of `frame`, looking `look`: mpv's
/// glsl-shader-opts, whole.
QString options(const vrview::Layout &layout, const QSize &frame, const vrview::Look &look = {});
/// mpv's video-aspect-override while the view is on.
QString aspect();

/// Read back from glsl-shader-opts as mpv gives it (name to value); None if
/// the view's parameters aren't there.
vrview::Layout layoutOf(const QVariantMap &options);

/// The size mpv says the view has (video-out-params' dw x dh): the frame's,
/// in the view's shape.
QSize shownSize(const QSize &frame);
/// The size the player shows the flat view at (MpvPlayer::videoSize()) for
/// `layout`, from frames of `frame`: shownSize() where the renderer draws
/// it, else the filter's (vrview::flatSize()). Invalid if `layout` isn't VR.
QSize viewSize(const vrview::Layout &layout, const QSize &frame);

} // namespace vrshader
