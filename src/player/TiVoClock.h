#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <array>
#include <deque>
#include <functional>

class QIODevice;
struct mpv_handle;

/// TiVo recordings (.ty, .ty+) whose clock rolls over part-way.
///
/// A TiVo stamps each picture and each piece of sound with the broadcast's
/// own clock: 33 bits of 90 kHz, which roll over to 0 every 26.5 hours of
/// that clock, at any moment of a recording (about one hour-long recording
/// in 25). FFmpeg's reader (libavformat/ty.c) hands those times on as they
/// are, and tells FFmpeg they never roll over (64 bits), so nothing unrolls
/// them: in a 24 s recording whose clock rolled over 10 s in, FFmpeg's
/// times ran from 95433.7 s to 95443.7 s and then from 0 s. mpv took the
/// fall for a new start ("Invalid audio PTS 10.008 -> -95433.7", "Reset
/// playback due to audio timestamp reset") and couldn't find a place past
/// it: Right just after such a recording opened landed at its start, and
/// Right 6 s in went back to 1.5 s ("Cannot seek in this stream"; mpv 0.41
/// with FFmpeg 8.0.1, 17 December 2026). No option of FFmpeg's or mpv's
/// unrolls them (FFmpeg's own unrolling, correct_ts_overflow, acts only on
/// clocks said to have fewer than 63 bits), and the Linux build plays with
/// the system's FFmpeg, so the fix is the app's, the same on every system.
///
/// So the app hands mpv such a recording through a stream of its own
/// ("vpty://", mpv's stream_cb API) that reads it straight through, as
/// every TiVo recording is read (LocalStreams.h, isTiVoRecording()), with
/// every time FFmpeg reads in it moved on by one amount, so that its
/// earliest time is kStartTicks: the clock then runs on from the start of
/// the recording to its end, and every skip lands. Which bytes are times is
/// FFmpeg's reader's own walk through the records (Reader): a picture's
/// time in its record's PES header, a piece of sound's in its own, or in
/// one that a DirecTV TiVo split over two records, even two chunks, which
/// the stream holds back until the header is whole. Nothing else in the
/// file changes, and the file on disk is never changed.
///
/// Whether a recording's clock rolls over is found as mpv opens it
/// (check()): from the times in its first chunks and in its last. A
/// recording whose clock doesn't come within kNearRollover of rolling
/// over, the usual one, isn't read through this stream, and plays as it
/// did, byte for byte.
namespace tivoclock {

/// FFmpeg's TiVo chunks: 128 KB each.
constexpr qint64 kChunk = 128 * 1024;

/// The times run on from here once moved: 10 s of 90 kHz, so that a
/// sound that starts a little before the first picture whose time was
/// read has room before it.
constexpr qint64 kStartTicks = 10 * 90000;

/// A clock that comes this close to rolling over, at the start or the end
/// of a recording, counts as one that does: past the last time read, the
/// pictures still to show (a Series 1 recording stamps one picture in 15
/// or so) and the sound that runs ahead of them. 5 s of 90 kHz.
constexpr qint64 kNearRollover = 5 * 90000;

/// What FFmpeg's reader takes from a recording's first chunks (ty.c,
/// analyze_chunk()): how long a sound PES header is, how far into it its
/// time is, and whether the sound is AC-3 (a DirecTV box's). Unknown where
/// FFmpeg can't open the recording.
struct Kind {
    int pesLength = 0;   ///< 11 (Series 1), 16 (Series 2) or 14 (AC-3); 0: unknown
    int ptsOffset = 0;   ///< 9 (a stand-alone box, or AC-3) or 6 (DirecTV's MPEG sound)
    bool ac3 = false;
    bool known() const { return pesLength > 0; }
};

/// How a recording is read.
struct Fix {
    Kind kind;
    /// Every time moves on by this many ticks of 90 kHz (and rolls over at
    /// 2^33); 0: none, the recording is read as it is.
    qint64 shift = 0;
    bool needed() const { return shift != 0 && kind.known(); }
};

/// FFmpeg's look at the first chunks of a recording (the file's first
/// bytes, up to 3 chunks: ty_read_header()).
Kind kindOf(const QByteArray &firstChunks);

/// FFmpeg's walk through a recording's records (ty.c, ty_read_packet(),
/// demux_video(), demux_audio()), chunk by chunk from the file's start, to
/// find each time it reads. A chunk where FFmpeg stops reading (a short
/// last one, one of nothing, a part header beyond) ends it.
class Reader {
public:
    /// Where a time's 5 bytes are in the file, in order; -1 for a byte
    /// that isn't the file's (FFmpeg's own zeros, where a sound header was
    /// lost).
    using Place = std::array<qint64, 5>;
    using TimeFound = std::function<void(const Place &place, bool picture)>;

    explicit Reader(const Kind &kind);

    /// The chunk of `n` bytes at file offset `at` (128 KB; less at the end
    /// of the file): calls `found` for each time in it, in FFmpeg's order,
    /// with its place; the time of a sound header split over two records
    /// with the record that ends it, a byte of it maybe in an earlier
    /// chunk. False once FFmpeg reads no more of the file.
    bool chunk(const uchar *c, qint64 n, qint64 at, const TimeFound &found);

    /// The earliest file offset a sound header begun but not yet whole
    /// still needs: -1 if none.
    qint64 pendingFrom() const;

    /// Forgets the bytes of such a header before `at`: its time can't be
    /// moved.
    void forgetBefore(qint64 at);

    bool ended() const { return m_ended; }

private:
    void video(const uchar *rec, qint64 size, int kind, qint64 at, const TimeFound &found);
    void audio(const uchar *rec, qint64 size, int kind, qint64 at, const TimeFound &found);
    void syncPes(const uchar *rec, qint64 size, int offset, qint64 at, const TimeFound &found);

    Kind m_kind;
    // FFmpeg's pes_buffer: a sound header begun in one record, to be ended
    // by the next; and where each of its bytes is in the file.
    uchar m_pes[20] = {};
    qint64 m_pesAt[20];
    int m_pesCount = 0;
    bool m_ended = false;
};

/// Moves every time FFmpeg reads in a recording on by `fix.shift`: given
/// the file's bytes from its start, a chunk at a time, gives them back with
/// the times moved, holding a chunk back while a sound header begun in it
/// isn't whole (at most kMostHeld chunks: past those, that header's time is
/// left as it is).
class Shifter {
public:
    static constexpr int kMostHeld = 8;

    explicit Shifter(const Fix &fix);

    /// The file's next chunk, 128 KB (`last`: the file's last bytes, any
    /// size): appends to `out` the bytes now final, in order.
    void push(QByteArray chunk, bool last, QByteArray &out);

private:
    void release(qint64 upTo, QByteArray &out);

    Fix m_fix;
    Reader m_reader;
    struct Held {
        qint64 at;
        QByteArray bytes;
    };
    std::deque<Held> m_held;
    qint64 m_next = 0;   // the file offset of the next chunk
};

/// Whether the times read at the start and at the end of a recording roll
/// over, and the Fix that moves them if so: its earliest time and its
/// latest, from the first chunks (up to 32, until a picture's time and a
/// sound's have been read) and the last chunk that holds a time (up to 32
/// from the end). The last chunk's times count as up to a day on from the
/// first time read, so a recording of 14 hours whose clock never rolls
/// over is read as it is, however far it runs past half the clock (13.25
/// hours). No fix if FFmpeg can't read it, or its times span more than a
/// day (a recording joined from two, its clock started again: not one
/// clock). Asks `goOn` before each read, and stops (no fix) if it says
/// no. Leaves the position where it was.
Fix check(QIODevice &file, const std::function<bool()> &goOn = {});

/// check() on the file at `path`; no fix if it can't be read, is only in
/// the cloud (CloudFiles.h), or `goOn` said no. The last answers for files
/// of the same size and time of writing are kept, so that the stream,
/// opening the file right after OnLoad looked at it, doesn't look again.
Fix checkFile(const QString &path, const std::function<bool()> &goOn = {});

/// Registers the "vpty" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the file at `path`.
QString streamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this
/// stream: mpv seeks only among what it has read of it, as in other
/// files read straight through.
bool isStreamUrl(const QString &url);

} // namespace tivoclock
