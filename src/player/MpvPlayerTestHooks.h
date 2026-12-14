#pragma once

// More of MpvPlayer's test-only hooks (as those in MpvPlayer.h: compiled only
// into vp_core_test_hooks, VP_TEST_HOOKS, src/CMakeLists.txt; the app links
// vp_core, which has none of them, so a call from the app fails to link).
// Kept out of MpvPlayer.h, which most of the app and its tests include: a
// hook added there changes that header, and CI's compiler cache then
// compiles all of those again (about 20 s of its 4-minute run).

class MpvPlayer;

namespace mpvtesthooks {

/// While held, putting pause back as it was, once a file opened ahead
/// (MpvPlayer::preload()) is taken over or dropped, waits here, not yet
/// asked of mpv, until the hold ends: as on a computer where mpv is still
/// busy (opening the sound device) when the window reads its reports again,
/// and still says the file is paused, out of sight. pauseBackHeld() says
/// whether it waits.
void holdPauseBack(MpvPlayer &player, bool hold);
bool pauseBackHeld(const MpvPlayer &player);

/// The longest a seek waits for mpv's reading (MpvPlayer::seekTo(),
/// kReadingWaitMaxMs), for all players; 0: as the app has it.
void setReadingWaitLimit(int ms);

} // namespace mpvtesthooks
