#pragma once

namespace mackey {

/// Gives the app a press of Cmd+? as the system would (macOS only): an
/// event with the key's own code, so AppKit treats it as a real press. One
/// made from its characters alone (as QTest's keys are) it treats otherwise.
/// Should the press open the menu bar's Help menu, that menu is closed again
/// after a second, so the test goes on. Returns whether it did open.
bool pressCommandQuestionMark();

} // namespace mackey
