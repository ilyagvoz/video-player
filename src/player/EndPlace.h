#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

struct mpv_handle;

/// Where a file was when mpv stopped playing it, by mpv's own time, read on
/// a thread that is never busy.
///
/// The window learns mpv's time from mpv's reports of changes, and mpv
/// keeps only the newest value of each for a reader that is behind: on a
/// busy computer the window may read none of mpv's time for the last
/// seconds of a film, and then only mpv's word that the time is gone (it
/// goes as mpv takes the file down, before mpv says the file ended). A film
/// the window last read at 28 s of 30 s then looked as if it had stopped
/// there, and a whole film whose reader warns near its end (a download
/// missing only its last few bytes) was called cut short (tst_window
/// wholeFilmThatWarnsIsNotCutShortAfterNext, "on a busy computer").
///
/// So mpv's time is watched on a client and thread of their own as well,
/// which wait for nothing but mpv's reports: each one wakes the thread, and
/// it keeps the newest time of each file. A report it reads late is still
/// mpv's newest time, so all it takes is one read in the half second
/// before the time goes. (mpv's own last word on a file's place, at its
/// "on_unload" hook, can't be had without harm: while any hook is held
/// there, mpv cancels the file's reader, and then closes the file on its
/// main thread, which a drive slow to close it holds, Next and all;
/// process_hooks() and kill_demuxers_reentrant() in mpv's
/// player/loadfile.c, 0.37 and 0.41 alike.)
///
/// The same client reads mpv ahead for the window as a seek lands (ask()).
namespace endplace {

/// What mpv says at one moment. None where mpv has no such value then.
struct Readings
{
    std::optional<double> time;          // time-pos
    std::optional<bool> atEnd;           // eof-reached
    std::optional<double> pictureRate;   // estimated-vf-fps
    std::optional<double> soundTime;     // audio-pts
    bool movingPicture = false;          // current-tracks/video: one, not a cover or an image
};

class Watch
{
public:
    explicit Watch(mpv_handle *mpv);
    ~Watch();   // must go before the core (EngineClose.h)
    Watch(const Watch &) = delete;
    Watch &operator=(const Watch &) = delete;

    bool ok() const { return m_ok; }

    /// The last time mpv gave of the file of its playlist entry `entryId`
    /// (mpv_event_end_file's playlist_entry_id), and forgets it. None if it
    /// gave none (a file that didn't open).
    std::optional<double> take(int64_t entryId);

    /// Asks mpv for its Readings as they are now, without waiting: `answered`
    /// is called with them on this object's thread, once mpv has said. False
    /// if mpv can't be asked; then no answer comes. One question at a time.
    ///
    /// A plain read (mpv_get_property()) waits until mpv's core ends its
    /// turn, and the core may be waiting for its video output, which waits up
    /// to 200 ms for the window to draw a picture: a window that reads mpv
    /// then stands still for all of it.
    bool ask(std::function<void(const Readings &)> answered);
    /// No answer comes after this returns.
    void stopAsking();

private:
    void run();

    mpv_handle *m_client = nullptr;
    bool m_ok = false;
    std::thread m_thread;
    std::mutex m_mutex;
    bool m_stop = false;
    std::map<int64_t, double> m_times;   // by playlist entry
    std::function<void(const Readings &)> m_answered;   // ask(): none, nothing is asked
};

} // namespace endplace
