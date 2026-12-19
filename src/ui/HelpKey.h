#pragma once

#include <functional>

class QObject;

namespace helpkey {

/// Calls `pressed` for each press of Cmd+? on macOS while `owner` lives, and
/// keeps the press from the system.
///
/// macOS keeps Cmd+? for itself: it opens the menu bar's Help menu at its
/// search field, in every app, and until the app's menus have changed after
/// a first key press, AppKit passes over a menu item of the app's own with
/// that key (seen on macOS 26.6, in a plain AppKit app too). So the menu
/// item alone doesn't answer the key it shows. The press does come to the
/// app first, and this takes it there.
///
/// Not while a dialog blocks the player (an Open dialog, a sheet): the
/// system has the key then, as before. macOS only (HelpKeyMac.mm).
void takeCommandQuestionMark(QObject *owner, std::function<void()> pressed);

} // namespace helpkey
