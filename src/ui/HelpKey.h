#pragma once

class QAction;
class QWidget;

namespace helpkey {

/// Keeps Cmd+? for `action`, the player's Keyboard Shortcuts list, on a Mac,
/// while `player` (the main window) or a window of its own (the list, the
/// About box) has the keyboard and no modal window is open.
///
/// - macOS: Cmd+? is Shift+Cmd+/ on most keyboards, and that is also
///   macOS's own "Show Help menu" key (System Settings > Keyboard >
///   Keyboard Shortcuts > App Shortcuts), which opens the menu bar's Help
///   menu with its search field. AppKit offers a key with Cmd to the menu
///   bar and its own keys before the window sees it, and Qt's menu bar
///   claims none with Shift for an item whose key has none of its own (Qt
///   6.10's QCocoaNSMenuDelegate matches the modifiers exactly). After a
///   fresh start the key opened macOS's Help search, not the list (the
///   Mac's 0.5.0 check, 4 times of 4,
///   docs/handoff/2026-12-19-mac-check-0.5.0.md). So the app takes the key
///   first, with a local event monitor (NSEvent), which AppKit runs as it
///   dispatches the event (NSApplication sendEvent:), before any window or
///   menu has it. The key stays macOS's in other apps, in a modal window
///   (a file dialog) and in a window that isn't the player's; the Help
///   menu, clicked, still has its search field.
/// - Elsewhere nothing: F1 is the key there, and no system key is on it.
void keepForAction(QWidget *player, QAction *action);

} // namespace helpkey
