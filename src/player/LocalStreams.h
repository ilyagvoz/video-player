#pragma once

#include <QString>

#include <memory>
#include <thread>

class QFile;
struct mpv_handle;

/// The app's own streams that some local files are read through so that
/// they play right: ADPCM WAVs whose header misstates their bytes per
/// second ("vpwav://", WavHeaderFix.h), RealMedia videos whose RealAudio
/// 14.4 sound FFmpeg stamped 0:00 ("vpra144://", Ra144TimeFix.h), and
/// RealAudio's old format, read with no seek ("vpra1://", RealAudio1.h). And
/// RealMedia files with no index, those included, are read whole ahead of
/// play, for skips to land (Route::readWhole, RealMediaIndex.h).
///
/// Which files go through one is decided on a thread of its own (OnLoad),
/// never on the window's: reading a header can wait, as on a stalled
/// network drive. The player hands mpv every file by its path, and mpv
/// still reports it by that name. And on Windows the streams open a file
/// the way mpv opens files (openToRead()), so that it can still be renamed,
/// moved or deleted while it plays.
namespace localstreams {

/// How mpv is to open a local file.
struct Route {
    QString url;              ///< the stream to read it through; empty: as it is
    bool readWhole = false;   ///< read it to its end ahead of play, seek among what was read
};

/// Whether the file at `path` (a local path, as the player hands it to
/// mpv) goes through one of the streams. Reads its headers, which can take
/// as long as the drive does: never call it on the window's thread.
Route routeFor(const QString &path);

/// Opens `path` to read. On Windows not with QFile's own open, which lets
/// others read and write the file but not rename, move or delete it: with
/// FILE_SHARE_DELETE too, as mpv opens files itself.
bool openToRead(QFile &file, const QString &path);

/// Decides, for each file mpv is about to open, how it is opened, on a
/// thread of this object's own: mpv's "on_load" hook, on a client of its
/// own, with routeFor() there. mpv waits for this before it opens the
/// file, while the window goes on. Delete it before the mpv core
/// (mpv_terminate_destroy), after stopping playback: a check that still
/// waits (a stalled drive) is then left behind, not waited for, and mpv,
/// stopped, doesn't open the file.
class OnLoad
{
public:
    explicit OnLoad(mpv_handle *mpv);
    ~OnLoad();
    OnLoad(const OnLoad &) = delete;
    OnLoad &operator=(const OnLoad &) = delete;

    /// False if libmpv refused the client or the hook.
    bool ok() const { return m_ok; }

private:
    struct Shared;
    void run();
    // routeFor(path) on a thread of its own; as it is if OnLoad closes
    // first.
    Route routeOf(const QString &path);

    mpv_handle *m_client = nullptr;
    std::shared_ptr<Shared> m_shared;
    bool m_ok = false;
    std::thread m_thread;
};

} // namespace localstreams
