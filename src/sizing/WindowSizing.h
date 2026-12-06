#pragma once

#include <QMargins>
#include <QRect>
#include <QSize>

/// Window-size rules, kept free of widgets so they can be unit-tested.
///
/// STATUS: placeholder. The interface below is a proposal for the
/// "window-size lock and fit button" task, which owns this module and may
/// change it freely. Nothing calls these functions yet.
///
/// The owner's two rules:
///  1. Lock (default): when a new file loads, the window keeps the size the
///     user gave it, and the picture is scaled up or down to fill that window
///     with its aspect ratio kept. MpvVideoWidget already scales mpv's picture
///     to the widget, and nothing in the app resizes the window on load, so
///     the core already behaves this way; remembering the size across
///     launches is still to do.
///  2. Fit: one button resizes the window so the video fills as much of the
///     screen's available area as possible, with no black bars.
namespace sizing {

/// Where a video of display size `video` is drawn inside `area` when scaled
/// to fit with its aspect ratio kept, centred. Invalid if `video` is.
QRect fittedVideoRect(const QSize &video, const QRect &area);

/// Frame geometry the window should take for the Fit button.
///
/// @param video      display size of the video (MpvPlayer::videoSize()).
/// @param available  QScreen::availableGeometry() of the window's screen.
/// @param chrome     space the window adds around the video area: window
///                   frame, menu bar, control bar (frame geometry minus the
///                   video widget's geometry).
/// @param current    the window's current frame geometry, so the result can
///                   stay centred on where the window is now.
/// @return the new frame geometry, inside `available`; invalid if `video` is.
QRect fitWindowToVideo(const QSize &video, const QRect &available,
                       const QMargins &chrome, const QRect &current);

} // namespace sizing
