#pragma once

class QString;

/// Keys pressed on a Mac as macOS delivers the keyboard's (tst_window).
namespace mackeys {

/// Presses Cmd+? (Shift+Cmd+/ on a US keyboard) for the key window as macOS
/// delivers a key of the keyboard: a key-down and a key-up NSEvent put on
/// the app's event queue, which AppKit dispatches (NSApplication
/// sendEvent:) through the menu bar's keys and its own before Qt sees the
/// key. QTest's keys go to the widget straight, past all of that: the Mac's
/// 0.5.0 check found Cmd+? opened macOS's Help search while every test
/// passed. A menu of the menu bar that opens (that search) is closed again
/// after a moment, as nothing in a test could close it, and menuOpened()
/// says so. False, with why in `where`, when no window of the app is the
/// key window; else `where` names it.
bool pressHelpKey(QString *where);

/// Whether a menu of the menu bar opened since the last call.
bool menuOpened();

} // namespace mackeys
