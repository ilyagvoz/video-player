#include "player/EngineClose.h"

#include "player/EndPlace.h"
#include "player/LocalStreams.h"

#include <QtGlobal>

#include <mpv/client.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>

namespace engineclose {

namespace {

// Shared with closing threads that may outlive everything else, the app's
// own static objects included: never destroyed (a quick exit doesn't run
// destructors anyway, and a normal one runs only once none is left).
struct State
{
    std::mutex mutex;
    std::condition_variable changed;
    int closing = 0;
};

State &state()
{
    static State &s = *new State;
    return s;
}

// The engine's own close. mpv's calls may wait here as long as a drive does.
void closeNow(mpv_handle *mpv, std::unique_ptr<localstreams::OnLoad> onLoad,
              std::unique_ptr<endplace::Watch> endPlaces)
{
    if (onLoad) {
        // A file mpv holds while its header is checked (on a stalled drive
        // that can take long) is not opened after all: stopped first, mpv
        // drops it when the check is left behind (localstreams::OnLoad).
        const char *stop[] = {"stop", nullptr};
        mpv_command(mpv, stop);
        onLoad.reset();   // its client and thread go before the core
    }
    endPlaces.reset();    // so too this one's
    mpv_terminate_destroy(mpv);
}

} // namespace

bool close(mpv_handle *mpv, std::unique_ptr<localstreams::OnLoad> onLoad,
           std::unique_ptr<endplace::Watch> endPlaces, int waitMs)
{
    if (!mpv)
        return true;
    State &s = state();
    // This close's own end, apart from any other still going.
    auto done = std::make_shared<bool>(false);
    {
        const std::lock_guard<std::mutex> lock(s.mutex);
        ++s.closing;
    }
    // The thread owns the OnLoad and the Watch from here; if it can't start,
    // the close happens right here, as it did before there was a thread.
    localstreams::OnLoad *checks = onLoad.release();
    endplace::Watch *ends = endPlaces.release();
    std::thread thread;
    try {
        thread = std::thread([mpv, checks, ends, done] {
            closeNow(mpv, std::unique_ptr<localstreams::OnLoad>(checks), std::unique_ptr<endplace::Watch>(ends));
            State &s = state();
            {
                const std::lock_guard<std::mutex> lock(s.mutex);
                *done = true;
                --s.closing;
            }
            s.changed.notify_all();
        });
    } catch (const std::system_error &) {
        closeNow(mpv, std::unique_ptr<localstreams::OnLoad>(checks), std::unique_ptr<endplace::Watch>(ends));
        const std::lock_guard<std::mutex> lock(s.mutex);
        --s.closing;
        return true;
    }

    bool finished;
    {
        std::unique_lock<std::mutex> lock(s.mutex);
        finished = s.changed.wait_for(lock, std::chrono::milliseconds(qMax(0, waitMs)), [&] { return *done; });
    }
    if (finished) {
        thread.join();
        return true;
    }
    thread.detach();
    qWarning("mpv: the player goes on without waiting for its engine to close, which waits for a drive "
             "that doesn't answer (a network share whose server went silent?)");
    return false;
}

bool waitForAll(int ms)
{
    State &s = state();
    std::unique_lock<std::mutex> lock(s.mutex);
    return s.changed.wait_for(lock, std::chrono::milliseconds(qMax(0, ms)), [&] { return s.closing == 0; });
}

int stillClosing()
{
    State &s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    return s.closing;
}

} // namespace engineclose
