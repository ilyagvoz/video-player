#pragma once

#include <QString>
#include <QtGlobal>

#include <functional>
#include <vector>

class QIODevice;
struct mpv_handle;

/// MPEG-TS files joined byte-wise from pieces whose clocks don't follow on:
/// a stream (HLS) download whose pieces were put one after another into one
/// .ts file, where the stream's clock started again part-way (an ad break,
/// a stream that restarted), or recordings joined with "copy /b" or "cat".
///
/// FFmpeg reads such a file as one stream, with the times each piece was
/// stamped with: in two 1 s pieces each stamped from 1.4 s, the clock went
/// from 2.4 s back to 1.4 s at the join. FFmpeg takes a TS file's length
/// from the times at its start and at its end, so the seek bar spanned the
/// last piece alone (1 s of the 2), and mpv ended the file at the join
/// (0.98 s of the 2 played); FFmpeg finds a place by those times too, so a
/// seek past the end of the last piece's times was impossible, and one into
/// times that both pieces have landed in whichever piece the search met
/// first. (mpv's own way out,
/// demuxer-lavf-linearize-timestamps, mends such a file as it plays it, but
/// doesn't reset what it has seen when it seeks: in mpv 0.41 a seek back in
/// any TS file shifted every later frame, and the length and the seeks stay
/// wrong.)
///
/// So the app hands mpv such a file through a stream of its own ("vpts://",
/// mpv's stream_cb API) that reads the file as it is, with every time in
/// each later piece moved on to follow the piece before it: its clock
/// references (PCR, OPCR) and its frames' times (PTS, DTS), the same
/// amount for every time in a piece, so each piece plays as it did. The
/// file then has one clock from its start to its end: its whole length,
/// a clock that runs on through every join, and seeks that land, both ways.
/// The file on disk is never changed.
///
/// Where the clock starts again is found as mpv opens the file, on a thread
/// of its own (LocalStreams.h): a file of up to kWholeLookBytes is read
/// whole; a bigger one is looked at in kSamples places spread over it (a
/// few dozen KB each), and only the stretches between two places whose
/// clocks don't follow on are read whole, to find the join's very packet.
/// A piece that lies wholly between two places (under 1/256 of the file),
/// after which the clock goes on from before it (an ad in a film), can be
/// missed: its own times stay as they are. A look that takes more than
/// kMostLookMs (a slow network drive) gives up. A file whose clock never
/// starts again, the usual TV recording or download, isn't read through
/// this stream. Nor are a file with more than one programme (a whole TV
/// multiplex, each programme with a clock of its own), and a file written
/// to in the last kStillWritingMs (a download still coming in, which mpv's
/// own reader follows as it grows).
namespace tsjoin {

/// From byte `at` on, every time in the file is moved on by `shift`.
struct Join {
    qint64 at = 0;      ///< where the first packet of the piece starts
    qint64 shift = 0;   ///< in 90 kHz ticks, 0 to 2^33 - 1 (the times wrap at 2^33)
};

/// The pieces of a file, as check() finds them.
struct Fix {
    /// 188 (TS), 192 (M2TS: each packet after 4 bytes of arrival time, as
    /// AVCHD cameras and Blu-ray write it) or 204 (16 check bytes after each
    /// packet); 0: not a TS file that could be read.
    int packetSize = 0;
    qint64 firstPacket = 0;    ///< where the first whole packet starts
    std::vector<Join> joins;   ///< in the order of `at`, each up to the next
    bool needed() const { return !joins.empty(); }
    /// The shift of the packet that starts at `at`: 0 before the first join.
    qint64 shiftAt(qint64 at) const;
};

/// A file of up to this many bytes is read whole to find its joins.
/// (Up to this, reading it whole takes no longer than the looks at
/// kSamples places would, on a disk that turns: 0.1-0.2 s.)
constexpr qint64 kWholeLookBytes = 16LL * 1024 * 1024;

/// A bigger one is looked at in this many places, evenly spread, and at its
/// end (as medialength::estimateMotionJpeg() looks at a raw Motion JPEG
/// file).
constexpr int kSamples = 256;

/// A clock reference (PCR) that goes back more than this (in 90 kHz ticks:
/// 0.1 s), or on more than kForwardJump, from the one before it, starts a
/// new piece. Within a piece it never goes back, and comes at least every
/// 0.1 s (the MPEG standard's most).
constexpr qint64 kBackJump = 9000;
/// 60 s: a recording that lost seconds of a broadcast, or a stream that
/// skipped a while, has a gap in its clock that FFmpeg plays across as it
/// is; a jump of more is a clock that started anew.
constexpr qint64 kForwardJump = 60LL * 90000;

/// A look at a file (checkFile()) that takes longer than this, on a slow
/// network drive or a disk that has to wake, gives up: the file opens as
/// it is, as it did before, and is looked at again the next time it opens.
/// mpv waits for the look before it opens the file, and a look at a file
/// bigger than kWholeLookBytes reads at kSamples + 1 places (8-64 KB each,
/// by how often its clock comes), each a round trip on a network drive.
constexpr qint64 kMostLookMs = 2000;

/// A file last written to this recently may still be being written: a
/// download still coming in. It is read as it is: mpv's own reader waits
/// for more at its end, which the app's stream doesn't.
constexpr qint64 kStillWritingMs = 10000;

/// Finds where the clock of the TS file `file` (open, any position) starts
/// again. Asks `goOn` before each read, and stops (no fix) when it says no.
/// Leaves the position where it was.
Fix check(QIODevice &file, const std::function<bool()> &goOn = {});

/// True for the file names that may be MPEG-TS: .ts, .m2ts, .mts, .m2t,
/// .tts, .trp, .tp, .tod.
bool isTsFileName(const QString &path);

/// check() on the file at `path`; no fix if it can't be read, is only in
/// the cloud (CloudFiles.h), was written to within kStillWritingMs (a time
/// of writing in the future, as a camera with its clock wrong sets it, is
/// no recent one), or the look took more than kMostLookMs. The last
/// answers for files of the same size and time of writing are kept, so
/// that the stream, opening the file right after OnLoad looked at it,
/// doesn't look again.
Fix checkFile(const QString &path);

/// Moves the times in `n` bytes read from the file at offset `at`, as `fix`
/// says. The bytes hold whole packets from `at` on, where a packet starts
/// by `fix` (a packet that isn't where it should be, after damage, is
/// looked for); the times of a packet cut by the end of the bytes are left.
void apply(const Fix &fix, qint64 at, char *bytes, qint64 n);

/// Reads `n` bytes of `file` from offset `at` into `buf`, with their times
/// moved as `fix` says: the stream's read. A time may lie across the place
/// a read starts or ends, so the whole packets the bytes are in are read
/// (into `scratch`, kept for the next read) and moved, and the part asked
/// for copied. Before the first join, or with no fix, the bytes are read
/// as they are. The bytes read (fewer at the end of the file), or -1 if a
/// read failed.
qint64 read(QIODevice &file, const Fix &fix, qint64 at, char *buf, qint64 n, QByteArray &scratch);

/// Registers the "vpts" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the file at `path`.
QString streamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this stream.
bool isStreamUrl(const QString &url);

} // namespace tsjoin
