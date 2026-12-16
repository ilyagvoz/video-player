#include "NativePixels.h"

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sizing::native {

bool monitorPixels(const QPoint &corner, QRect *monitor, QRect *workArea)
{
#ifdef Q_OS_WIN
    // Qt makes a screen's numbers from these (qwindowsscreen.cpp); they are
    // physical pixels in a process aware of each monitor's scaling, as
    // Qt 6 makes its apps.
    if (GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) != DPI_AWARENESS_PER_MONITOR_AWARE)
        return false;
    const POINT point{corner.x(), corner.y()};
    const HMONITOR handle = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    MONITORINFO info{};
    info.cbSize = sizeof info;
    if (!handle || !GetMonitorInfoW(handle, &info))
        return false;
    const auto rect = [](const RECT &r) { return QRect(QPoint(r.left, r.top), QPoint(r.right - 1, r.bottom - 1)); };
    *monitor = rect(info.rcMonitor);
    *workArea = rect(info.rcWork);
    return true;
#else
    // macOS scales by whole ratios, where Qt's numbers are exact; Linux's
    // are left to Qt's rounding (sizing::physicalOverhang()).
    Q_UNUSED(corner);
    Q_UNUSED(monitor);
    Q_UNUSED(workArea);
    return false;
#endif
}

#ifdef Q_OS_WIN
namespace {

bool perMonitorAware()
{
    return GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == DPI_AWARENESS_PER_MONITOR_AWARE;
}

// The client area of `hwnd` on the screen, physical pixels.
bool clientOnScreen(HWND hwnd, RECT *out)
{
    RECT client{};
    if (!GetClientRect(hwnd, &client))
        return false;
    POINT topLeft{client.left, client.top};
    POINT bottomRight{client.right, client.bottom};
    if (!ClientToScreen(hwnd, &topLeft) || !ClientToScreen(hwnd, &bottomRight))
        return false;
    *out = RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
    return true;
}

} // namespace
#endif

bool windowClientPixels(WId window, QRect *client)
{
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(window);
    RECT r{};
    if (!hwnd || !perMonitorAware() || IsIconic(hwnd) || !clientOnScreen(hwnd, &r) || r.right <= r.left
        || r.bottom <= r.top)
        return false;
    *client = QRect(QPoint(r.left, r.top), QSize(r.right - r.left, r.bottom - r.top));
    return true;
#else
    Q_UNUSED(window);
    Q_UNUSED(client);
    return false;
#endif
}

bool setWindowClientPixels(WId window, const QRect &client)
{
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(window);
    RECT now{};
    RECT frame{};
    if (!hwnd || !client.isValid() || !perMonitorAware() || IsIconic(hwnd) || IsZoomed(hwnd)
        || !clientOnScreen(hwnd, &now) || !GetWindowRect(hwnd, &frame))
        return false;
    // The frame around the client area as it is now (the invisible resize
    // borders included, which SetWindowPos counts as the window's).
    const long left = now.left - frame.left, top = now.top - frame.top;
    const long right = frame.right - now.right, bottom = frame.bottom - now.bottom;
    return SetWindowPos(hwnd, nullptr, client.x() - left, client.y() - top, client.width() + left + right,
                        client.height() + top + bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER)
        != 0;
#else
    Q_UNUSED(window);
    Q_UNUSED(client);
    return false;
#endif
}

} // namespace sizing::native
