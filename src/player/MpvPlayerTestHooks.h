#pragma once

// More of MpvPlayer's test-only hooks (as those in MpvPlayer.h: compiled only
// into vp_core_test_hooks, VP_TEST_HOOKS, src/CMakeLists.txt; the app links
// vp_core, which has none of them, so a call from the app fails to link).
// Kept out of MpvPlayer.h, which most of the app and its tests include: a
// hook added there changes that header, and CI's compiler cache then
// compiles all of those again (about 20 s of its 4-minute run).

class MpvPlayer;
class QString;

namespace mpvtesthooks {

/// While held, putting pause back as it was, once a file opened ahead
/// (MpvPlayer::preload()) is taken over or dropped, waits here, not yet
/// asked of mpv, until the hold ends: as on a computer where mpv is still
/// busy (opening the sound device) when the window reads its reports again,
/// and still says the file is paused, out of sight. pauseBackHeld() says
/// whether it waits.
void holdPauseBack(MpvPlayer &player, bool hold);
bool pauseBackHeld(const MpvPlayer &player);

/// While held, mpv's answer to the read of a file's format, asked as the
/// file loads (MpvPlayer::checkLength()), waits here until the hold ends:
/// as on a busy computer, where mpv's core answers it up to half a second
/// after it has said the file's length. formatAnswerHeld() says whether an
/// answer waits. One of the last file's is dropped once another has loaded.
void holdFormatAnswer(MpvPlayer &player, bool hold);
bool formatAnswerHeld(const MpvPlayer &player);

/// mpv's log has this line, from its module `prefix`, of its renderer: one
/// that no libmpv says without a window and gpu-next.
void readRendererLine(MpvPlayer &player, const char *prefix, const char *text);

/// The longest a seek waits for mpv's reading (MpvPlayer::seekTo(),
/// kReadingWaitMaxMs), for all players; 0: as the app has it.
void setReadingWaitLimit(int ms);

/// The longest an exact seek waits for the look at an MPEG-TS file's HEVC
/// keyframes (MpvPlayer::seekTo(), kKeyframeLookWaitMs), for all players;
/// 0: it goes at once, as before the look; < 0: as the app has it.
void setKeyframeLookWaitLimit(int ms);

/// While held, the look at an MPEG-TS file's HEVC keyframes
/// (MpvPlayer::lookForKeyframeGap()) waits on its thread, before it reads
/// the file, until the hold ends: as on a slow drive, for as long as the
/// test needs, however slow the machine (setFileLookDelayForTests() is a
/// fixed time, which a busy machine's seek can outlast). For all players.
/// A test that holds it ends the hold before it ends, or the look's thread
/// waits on.
void holdKeyframeLook(bool hold);

/// Right before what mpv read ahead is dropped (MpvPlayer::dropReadAhead():
/// a jump into what a growing file got since, or reading on in it), the
/// window's thread waits, as on a busy computer, until mpv has met the
/// file's end (said so, or ended the file), `maxMs` at most: before mpv
/// holds the file open for the drop, or while it does (`whileHeld`). For
/// all players; 0: no wait. pausesBeforeDropThatMetTheEnd() counts the
/// waits that met the end. `playsOnAt` > 0: the wait first sets mpv's speed
/// to it, so that a film a test crawls up to the jump plays on to its end
/// in the wait, and can't meet that end before the jump, however late the
/// window's thread asks for it.
void setPauseBeforeDrop(int maxMs, bool whileHeld, double playsOnAt = 0);
int pausesBeforeDropThatMetTheEnd();

/// While held, a stop or a change of keep-open that a player sends
/// (MpvPlayer::stop(), setHoldAtEnd()) reaches mpv only as the next drop of
/// what mpv read ahead is about to run, right after the window has asked
/// whether a file is there (MpvPlayer::dropReadAhead()): as one that waited
/// in mpv's queue meanwhile would run. For all players.
void holdQueuedUntilADrop(bool hold);
/// Drops of what mpv read ahead that were refused (MpvPlayer::dropReadAhead():
/// the file had ended, or a stop or a change of keep-open was still queued),
/// and the wakes of a Matroska download's stream (growingmkv::wake()) left
/// set right after each, summed: none should be. For all players; counted
/// from the last resetRefusedDrops().
void resetRefusedDrops();
int refusedDrops();
int wakesLeftAfterRefusedDrops();

/// With `read`, the next exact seek to the end of an MPEG-TS film that
/// lands (for all players) reads mpv's time there as the target: as when mpv answers the
/// read before it seeks its last frame on its own and shows a picture well
/// before it (MpvPlayer::endSeek(), a race that went either way in about
/// one run in two). landingReadAsTargetLeft() says whether it is still to
/// come.
void readNextEndLandingAsTarget(bool read);
bool landingReadAsTargetLeft();

/// With `seconds` > 0, the next exact seek in an MPEG-TS file that lands
/// (for all players) reads mpv's time there as that much before the
/// target: as a landing short of it, which the player seeks again from
/// further back (MpvPlayer::seekAgainIfEarly()). 0: none.
void readNextTsLandingEarly(double seconds);

/// Has mpv open `link` too, for all players, though it is of a kind the
/// player doesn't open (playback::mayOpen()): a test's pipe ("fdclose://4").
/// Empty: none, as in the app.
void openLink(const QString &link);

} // namespace mpvtesthooks
