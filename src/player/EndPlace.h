#pragma once

#include <cstdint>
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
namespace endplace {

/// Where a file was when mpv last gave its time.
struct Place
{
    double time = 0.0;
    /// How far into the file mpv had played, in bytes, and the file's size,
    /// as mpv has them (its stream-pos and file-size), read a few times a
    /// second: -1 if mpv hasn't said, since the last seek too. A file whose
    /// disk stops giving its data ends for mpv as one played to its end
    /// does, with no word of why (stream_file.c takes a failed read for the
    /// end): these tell the two apart (ReadStops.h).
    int64_t readTo = -1;
    int64_t size = -1;
    double speed = 1.0;   // its time runs this much faster than the clock
    double step = 0.0;    // its last time was this long after the one before (a picture's, without sound)
};

class Watch
{
public:
    explicit Watch(mpv_handle *mpv);
    ~Watch();   // must go before the core (EngineClose.h)
    Watch(const Watch &) = delete;
    Watch &operator=(const Watch &) = delete;

    bool ok() const { return m_ok; }

    /// The last place mpv gave of the file of its playlist entry `entryId`
    /// (mpv_event_end_file's playlist_entry_id), and forgets it. None if it
    /// gave none (a file that didn't open).
    std::optional<Place> take(int64_t entryId);
    /// The same, kept: of a file that hasn't ended (one held at its end).
    std::optional<Place> last(int64_t entryId);

private:
    void run();

    mpv_handle *m_client = nullptr;
    bool m_ok = false;
    std::thread m_thread;
    std::mutex m_mutex;
    bool m_stop = false;
    std::map<int64_t, Place> m_places;   // by playlist entry
};

} // namespace endplace
