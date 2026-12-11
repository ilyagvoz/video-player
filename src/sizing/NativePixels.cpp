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

} // namespace sizing::native
