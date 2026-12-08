#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>

#include <utility>
#include <vector>

class QIODevice;
struct mpv_handle;

/// RealMedia videos whose sound is RealAudio 14.4, as FFmpeg writes them.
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
/// before them in that track. Files whose sound packets carry their times,
/// as the format means them to, other sound, and 14.4 sound with no
/// picture (RealAudio, which medialength::seekingFor() keeps from
/// seeking) are opened as before. The file on disk is never changed.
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
/// need putting right: only in a file with a picture track, and only when
/// at least 5 packets (100 ms) of that sound in its first 256 packets all
/// say 0:00. Leaves the position where it was.
Fix check(QIODevice &file);

/// True for the file names that may be RealMedia (.rm, .rmvb, .ra).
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

} // namespace ra144fix
