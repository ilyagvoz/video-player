#pragma once

#include <algorithm>
#include <cmath>

/// How long the window keeps things up for people to read or use: a
/// message, the Undo offer, the controls before they fade, and the fade
/// itself. Each is its own constant (ControlBar::kMessageMs, kUndoMs, ...);
/// every timer for them goes through uitiming::ms().
///
/// The app never changes the scale: it is 1. The window tests set it lower
/// for the few checks that wait for a message to go or the controls to fade,
/// so those checks don't sit through six or eight seconds of real time; the
/// order of things and each delay's length against the others stay the
/// app's own.
namespace uitiming {

inline double &scaleStorage()
{
    static double scale = 1.0;
    return scale;
}

/// For tests only: multiplies every delay above by `scale` (1 is the app's).
inline void setScaleForTests(double scale)
{
    scaleStorage() = scale;
}

/// `ms` at the current scale, at least 1 ms.
inline int ms(int ms)
{
    return std::max(1, static_cast<int>(std::lround(ms * scaleStorage())));
}

} // namespace uitiming
