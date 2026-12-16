#pragma once

class QWidget;

namespace comeforward {

/// Makes this app the one in front, with `window` (a top-level window of
/// it) as the window that has the keyboard, where the system leaves that to
/// the app's own asking only: after files are dropped on the window from
/// another app (MainWindow::takeKeyboardAfterDrop()). The window is neither
/// moved nor resized. Call it only for a step of the person's that asks for
/// the window, never at other times: it takes the front from whatever app
/// the person was using.
///
/// - Windows: the app that started the drag (Explorer) is the one in front,
///   and Windows lets only that app give the front away (the foreground
///   lock: SetForegroundWindow from another app only flashes its taskbar
///   button). So, as Qt's own "always activate" does (Qt 6.10's
///   QWindowsWindow::requestActivateWindow(), AlwaysActivateWindow), the
///   app shares that app's input state for the moment of the call
///   (AttachThreadInput), and brings the window to the top
///   (BringWindowToTop) and in front (SetForegroundWindow) from there.
/// - macOS: a drop from another app leaves that app the active one, and
///   Qt's activateWindow() only makes the window the key window of an app
///   in the background. The app asks to become the active one
///   (NSApplication activate from macOS 14, activateIgnoringOtherApps:
///   before).
/// - Elsewhere nothing: on Linux, Qt's raise() and activateWindow() ask the
///   window manager (_NET_ACTIVE_WINDOW) or the X server, which is all an
///   app can do there.
void takeFront(QWidget *window);

} // namespace comeforward
