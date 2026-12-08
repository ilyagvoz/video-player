#pragma once

#include <QString>
#include <QtGlobal>

#include <memory>
#include <thread>

class QIODevice;
struct mpv_handle;

/// ADPCM WAV files (the kind dictaphones and old voice recorders make) whose
/// header states the wrong number of bytes per second.
///
/// The header's "average bytes per second" is all FFmpeg's WAV reader goes
/// by when it seeks: a skip to 20 s reads from byte 20 × that figure. Every
/// released FFmpeg up to 8.1 writes 16000 there for IMA ADPCM and Microsoft
/// ADPCM (its default bit rate, 128 kb/s, not the codec's), so in a 30-s
/// IMA ADPCM WAV it made, a skip to 20 s read from 29 s while the clock
/// showed 20 s, and the file ended 0.7 s later. Its length is right (it
/// comes from the sample count), only the seeks are wrong.
///
/// For these two codecs the true figure follows from the header alone
/// (bytes per block, samples per block, sample rate), so the app hands mpv
/// such a file through a stream of its own ("vpwav://", mpv's stream_cb
/// API) that reads the file as it is, with only those four bytes of the
/// header put right. Files whose header is right, and all other WAVs, are
/// opened as before. The file on disk is never changed.
///
/// Which WAVs need it is decided on a thread of its own (OnLoad), never on
/// the window's: reading a header can wait, as on a stalled network drive.
/// And on Windows the stream opens the file the way mpv opens files, so
/// that it can still be renamed, moved or deleted while it plays.
namespace wavfix {

/// Where the header's bytes-per-second figure is and what it should say.
struct Fix {
    qint64 offset = -1;   ///< of the 4-byte little-endian field; -1: no fix
    quint32 stated = 0;   ///< what the header says
    quint32 right = 0;    ///< what the codec's blocks make it
    bool needed() const { return offset >= 0; }
};

/// Reads the RIFF chunks before the sound data of `file` (open, any
/// position) and says whether its bytes-per-second figure needs putting
/// right: only for IMA ADPCM (0x0011) and Microsoft ADPCM (0x0002), and
/// only when it is more than 2% off. Reads at most a few chunk headers;
/// leaves the position where it was.
Fix check(QIODevice &file);

/// True for the file names that may be such a WAV (.wav, .wave).
bool isWavFileName(const QString &path);

/// check() on the file at `path`; no fix if it can't be read.
Fix checkFile(const QString &path);

/// Registers the "vpwav" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the WAV at `path`.
QString streamUrl(const QString &path);

/// Decides, for each file mpv is about to open, whether it goes through the
/// stream, on a thread of this object's own: mpv's "on_load" hook, on a
/// client of its own, with checkFile() there. The player hands mpv a WAV
/// by its path; mpv waits for this before it opens the file, while the
/// window goes on. Delete it before the mpv core (mpv_terminate_destroy),
/// after stopping playback: a check that still waits (a stalled drive) is
/// then left behind, not waited for, and mpv, stopped, doesn't open the file.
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
    // checkFile(path).needed() on a thread of its own; false if OnLoad
    // closes first.
    bool needsFix(const QString &path);

    mpv_handle *m_client = nullptr;
    std::shared_ptr<Shared> m_shared;
    bool m_ok = false;
    std::thread m_thread;
};

} // namespace wavfix
