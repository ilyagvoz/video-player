#pragma once

#include <QPoint>
#include <QRect>
#include <qwindowdefs.h>

/// The window system's own physical pixels for a monitor, where the app can
/// ask it: kept out of WindowSizing.cpp, as <windows.h> defines words like
/// `near` and `far` as macros.
namespace sizing::native {

/// On Windows, GetMonitorInfo's monitor and work area of the monitor whose
/// top-left corner is `corner` (Qt's QScreen::geometry().topLeft(), which
/// is the system's own), in physical pixels: what Qt makes its numbers
/// from. False where there is no such monitor, the process isn't aware of
/// each monitor's scaling (the numbers would be scaled by the system), or
/// on another platform.
bool monitorPixels(const QPoint &corner, QRect *monitor, QRect *workArea);

/// On Windows, the client area of the top-level window `window` in the
/// system's own physical pixels, on the screen (GetClientRect and
/// ClientToScreen): what Qt rounds to the window's logical geometry. At
/// 150 % a client area 880 px wide is 586.67 logical pixels, which Qt
/// reports as 587, and 587 set back is 881: the logical geometry can't
/// hold it, this can. False where the process isn't aware of each
/// monitor's scaling, the window is minimised, or on another platform.
bool windowClientPixels(WId window, QRect *client);

/// On Windows, moves and sizes the top-level window `window` so that its
/// client area is `client`, in the system's physical pixels, keeping the
/// frame it has around it (SetWindowPos). For a window just placed by Qt
/// at the logical geometry that `client` rounds to: it moves by a pixel or
/// so. False where windowClientPixels() would be, or the system refused.
bool setWindowClientPixels(WId window, const QRect &client);

} // namespace sizing::native
