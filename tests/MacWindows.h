#pragma once

namespace macwindows {

/// From now on this process's windows open at once, without macOS's short
/// zoom (macOS only). Call it before the first window opens.
///
/// While a window zooms open, macOS gives the pointer's place in it by the
/// size it is drawn at just then: a pointer put on 890,233 of a 1000 x 300
/// window was read as 894.7,234.2 (the window drawn 1.2 % too large), and,
/// as nothing moves it again, that stayed the last the window heard of it.
/// A test that sets the pointer and reads what the window makes of its
/// place then fails (seekBarTimeTipFollowsANewLength, 30 December 2026).
/// Nothing is saved: the setting ends with the process.
void openWithoutAnimation();

} // namespace macwindows
