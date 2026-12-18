#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>

#include <functional>
#include <optional>
#include <utility>
#include <vector>

class QIODevice;
struct mpv_handle;

/// RealMedia files whose sound is RealAudio 14.4, as FFmpeg writes them:
/// videos, and sound alone (.rm, or .ra as FFmpeg names it).
///
/// FFmpeg's RealMedia writer stamps every 14.4 sound packet with the time
/// 0:00 (it works out a packet's time from the codec's frame length, which
/// it gets as 0 for 14.4: FFmpeg 6.1, and its code as of December 2026). mpv
/// then sees the sound stand still at the start while the picture moves:
/// the picture falls about half a second behind until mpv gives up keeping
/// them in step, and after any skip mpv throws away every sound packet as
/// "before the place skipped to", so the sound is gone for good. The
/// packets themselves are fine and in order: each 14.4 frame is 20 bytes
/// and 20 ms of sound.
///
/// So the app hands mpv such a file through a stream of its own
/// ("vpra144://", mpv's stream_cb API) that reads the file as it is, with
/// only the 14.4 packets' times put right: 20 ms for every 20-byte frame
/// before them in that track. With sound alone mpv's clock then runs, and a
/// skip lands where it was asked to (before, the clock stood still and any
/// skip ended the file, so medialength::seekingFor() kept such a file from
/// seeking; it still does when the times weren't put right). Files whose
/// sound packets carry their times, as the format means them to, other
/// sound are opened as before, and RealAudio 1.0 (".ra" 0xfd, an older
/// format with no packets, which FFmpeg can't write) through a stream of its
/// own (RealAudio1.h). The file on disk is never changed.
///
/// Which files need it is decided as mpv opens them, on a thread of its
/// own, never on the window's (LocalStreams.h), and such a file is read to
/// its end ahead of play: FFmpeg wrote it with no index, and finds a place
/// in it right only once it has seen the packets before that place.
namespace ra144fix {

/// Where the packets are, and which tracks' times need putting right.
struct Fix {
    qint64 dataStart = -1;    ///< offset of the first packet; -1: no fix
    qint64 dataEnd = 0;       ///< where the packets end
    QList<quint16> streams;   ///< RealMedia stream numbers of 14.4 sound stamped 0
    bool needed() const { return dataStart >= 0; }
};

/// Reads the RealMedia headers of `file` (open, any position) and the
/// first packets' headers, and says whether the times of its 14.4 sound
/// need putting right: only when at least 5 packets (100 ms) of that sound
/// in its first 256 packets all say 0:00. Leaves the position where it was.
Fix check(QIODevice &file);

/// How long the sound lasts in a file that check() says needs its times
/// put right, in seconds: 20 ms a 14.4 frame, in its longest such track. Its
/// header doesn't say: written to a pipe it states an hour, and written to
/// a file FFmpeg states none. Reads every packet's header (12 bytes for
/// each 20 ms of sound alone: on a slow drive, about as long as reading
/// the file), so call it off the window's thread. Asks `goOn` at every
/// packet, and stops (nothing) when it says no: the app's exit waits for
/// it otherwise. Nothing if the file needs no fix. Leaves the position
/// where it was.
std::optional<double> soundSeconds(QIODevice &file, const std::function<bool()> &goOn = {});

/// soundSeconds() on the file at `path`; nothing if it can't be read.
std::optional<double> soundSecondsFile(const QString &path, const std::function<bool()> &goOn = {});

/// True for the file names that may be RealMedia (.rm, .rmvb, .ra, and
/// .rv, .rvx, .rax: the names freedesktop.org's MIME database gives it;
/// .rmd and .rmj: mpv's).
bool isRealMediaFileName(const QString &path);

/// check() on the file at `path`; no fix if it can't be read.
Fix checkFile(const QString &path);

/// Puts the times right in bytes read from a file that check() said needs
/// it. Finds the packets as reads ask for them: a read far ahead first
/// steps through the packet headers before it (on mpv's demuxer thread).
class Times
{
public:
    /// `packets` reads the same file as the reads to put right; Times moves
    /// its position.
    Times(QIODevice &packets, const Fix &fix);

    /// Puts right the packet times among `n` bytes read from offset `at`
    /// into `buf`.
    void apply(qint64 at, char *buf, qint64 n);

private:
    void findPacketsTo(qint64 end);

    QIODevice &m_packets;
    Fix m_fix;
    qint64 m_next;                                   // the next packet header not looked at
    std::vector<std::pair<quint16, qint64>> m_frames; // frames so far, per stream
    std::vector<std::pair<qint64, quint32>> m_times; // header offset, its right time (ms)
};

/// Registers the "vpra144" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv's loadfile for the file at `path`.
QString streamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this stream:
/// the file's 14.4 sound times were put right.
bool isStreamUrl(const QString &url);

} // namespace ra144fix
