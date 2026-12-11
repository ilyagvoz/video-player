#pragma once

#include <QPoint>
#include <QRect>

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

} // namespace sizing::native
