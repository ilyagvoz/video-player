#pragma once

#include "player/ContainerCrop.h"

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
/// play, for skips to land (Route::readWhole, RealMediaIndex.h). And MP4,
/// QuickTime and Matroska files whose container says to show only a part
/// of the picture show that part alone (Route::crop, ContainerCrop.h). And
/// Matroska files whose first frames come before their first cluster's time
/// start at 0 (Route::mkvStartAtZero, MatroskaStart.h).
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
    /// FFmpeg's reader to open it with (mpv's demuxer-lavf-format); empty:
    /// FFmpeg's own guess. "mjpeg" for raw Motion JPEG (isRawMotionJpeg()).
    QString lavfFormat;
    /// The part of the picture its container says to show (ContainerCrop.h);
    /// invalid: all of it, or as mpv reads it itself.
    containercrop::Crop crop;
    /// Start it at 0, not where mpv reads its start from its first cluster
    /// (mpv's demuxer-mkv-probe-start-time off): a Matroska file whose first
    /// frames are shown before that (MatroskaStart.h).
    bool mkvStartAtZero = false;
};

/// Whether `path` is named as a raw IAMF file (.iamf: Immersive Audio Model
/// and Formats, the sound of AV1 streaming, outside an MP4). FFmpeg reads
/// it with no times and can't seek in it, and mpv's seek to the start, as it
/// turns the sound on (RealAudio1.h), landed past the file's end: it ended
/// at once with nothing heard, on mpv 0.41 with FFmpeg 8. Such a file goes
/// through the stream that reads a file as it is and can't seek
/// (RealAudio1.h), and plays whole. (mpv 0.42 and later, the Mac's and the
/// Windows build's, play IAMF only with its tracks shown: MpvPlayer.cpp,
/// show-dependent-tracks.)
bool isIamfFileName(const QString &path);

/// Whether `path` is named as raw Motion JPEG: .mjpeg or .mjpg, as webcams,
/// IP cameras and old digital cameras save it.
bool isMotionJpegFileName(const QString &path);

/// Whether the file at `path` is raw Motion JPEG: JPEG pictures one after
/// another, with nothing around them (it starts with a JPEG picture's
/// first bytes, FF D8 FF). FFmpeg takes such a file for a single JPEG
/// picture ("jpeg_pipe", one of its image readers) when its pictures are
/// over about 2 KB, and finds no format at all in smaller ones. Ubuntu's
/// mpv 0.37 still plays every picture of a "jpeg_pipe" file; a newer mpv
/// (the Windows build's libmpv, and the Mac's 0.42) shows its first picture
/// alone, and the video ends there. Read with FFmpeg's raw Motion JPEG
/// reader ("mjpeg"), each picture is a frame at 25 a second, on every mpv.
/// An AVI, QuickTime or multipart (camera stream) file named .mjpeg starts
/// otherwise and keeps FFmpeg's own guess. Reads the file's first bytes.
bool isRawMotionJpeg(const QString &path);

/// Whether the file at `path` is an id RoQ file (.roq, the game video
/// format) with sound alone: its first chunks are all sound, with no
/// picture. FFmpeg can't seek in RoQ, and a newer mpv than Ubuntu's 0.37
/// (the Windows build's libmpv, and the Mac's 0.42) seeks to the start as
/// it turns a file's sound on, unless the file has a picture: the seek
/// failed and dropped what FFmpeg had read to tell the format, the first
/// sound chunk (0.27 s of a 4 s file and of a 60 s one). Such a file goes
/// through the stream that reads a file as it is and can't seek
/// (RealAudio1.h), and plays whole on every mpv. Reads its first chunks.
bool isSoundOnlyRoq(const QString &path);

/// Whether the file at `path` (a local path, as the player hands it to
/// mpv) goes through one of the streams. Reads its headers, which can take
/// as long as the drive does: never call it on the window's thread.
Route routeFor(const QString &path);

/// Opens `path` to read. On Windows not with QFile's own open, which lets
/// others read and write the file but not rename, move or delete it: with
/// FILE_SHARE_DELETE too, as mpv opens files itself.
/// `unbuffered`: each read asks the drive for what it reads alone, not a
/// buffer's worth more (QIODevice::Unbuffered), for a reader that skips
/// about a file and must not wait on parts of it it never needs.
bool openToRead(QFile &file, const QString &path, bool unbuffered = false);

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
