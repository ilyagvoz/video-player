#pragma once

#include <memory>

struct mpv_handle;

namespace localstreams {
class OnLoad;
}
namespace endplace {
class Watch;
}

/// Closing the playback engine (the mpv core) without letting a drive that
/// stopped answering hold up the window or the app's exit.
///
/// mpv_terminate_destroy() waits for mpv's threads to end, and one of them
/// may be stuck in a read from a network share whose server went silent
/// (switched off, gone from the network): such a read gives up only when
/// the computer's share client does, after 20 s to minutes, and no one can
/// cancel it. Closing the player then took 16-57 s on a stand-in share
/// (tests/tst_closing.cpp has a stand-in drive of its own).
///
/// So the engine closes on a thread of its own. The caller waits a moment
/// for it, which is all it takes when nothing is stuck, so the usual close
/// is as before: everything is gone when close() returns. If it isn't done
/// by then, it is left to finish on its own, and the app's exit doesn't wait
/// for it (main.cpp: stillClosing(), then a quick exit). So too an engine
/// that can't let go of a film while the window stays open: another one
/// takes its place (DiskHangs.h).
namespace engineclose {

/// How long close() waits by default before leaving the engine to finish
/// on its own. A healthy close takes a few milliseconds (up to about 100 ms
/// on a busy computer); the window has already disappeared when the app
/// quits, so this wait only delays the end of the process.
constexpr int kWaitMs = 250;

/// The wait after a file played to its end, when mpv first plays out the
/// sound still queued (up to 0.75 s in the format checks; the size of the
/// sound device's buffer elsewhere). No read of a drive is pending then.
constexpr int kAfterEndWaitMs = 3000;

/// Stops playback, deletes `onLoad` (the app's file checks, which must go
/// before the core: LocalStreams.h) and `endPlaces` (EndPlace.h, likewise),
/// and destroys the core `mpv`, on a thread of its own. Any render context on `mpv` must already be freed,
/// and no callback of mpv's may reach an object that is about to go (clear
/// the wakeup callback first). Waits up to `waitMs` for it: true if it has
/// finished, false if it was left to finish on its own.
bool close(mpv_handle *mpv, std::unique_ptr<localstreams::OnLoad> onLoad,
           std::unique_ptr<endplace::Watch> endPlaces = nullptr, int waitMs = kWaitMs);

/// Waits up to `ms` until no engine is still closing: true if none is.
bool waitForAll(int ms);

/// How many engines are still closing.
int stillClosing();

} // namespace engineclose
