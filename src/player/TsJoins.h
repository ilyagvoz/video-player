#pragma once

#include <QString>
#include <QtGlobal>

#include <functional>
#include <optional>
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
/// missed: its own times stay as they are. A clock that jumps only for a
/// moment is no join (kConfirmClocks): an ordinary file with a damaged
/// byte plays as it always did. A look that takes more than kMostLookMs
/// (a slow network drive) gives up. A file whose clock never
/// starts again, the usual TV recording or download, isn't read through
/// this stream. Nor is a file written to in the last kStillWritingMs (a
/// download still coming in, which mpv's own reader follows as it grows).
///
/// A file with more than one programme (a raw recording of a whole TV
/// multiplex, each channel with a clock of its own) isn't looked at for
/// joins, but may go through the same stream for another reason: FFmpeg
/// takes the earliest clock of all the channels for the file's start, and
/// the latest for its end, so the one channel that plays started at 2:45:46,
/// say, in a file of 8 s; and mpv plays the lowest-numbered channel, which
/// may have nothing in it (a channel off the air), and then the file didn't
/// open. The stream leaves out the other channels: the file is then a
/// recording of one, from 0:00 to its end (Fix::programme).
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
    /// Of a file with several programmes (channels), the number of the one
    /// that is read, the others left out; 0: all that is there. The
    /// lowest-numbered one with a picture (a radio channel's if none has).
    /// Set only where the others would do harm: their clocks are over
    /// kOwnClock from this one's, or one of a lower number would play that
    /// has no picture. A file read so has no joins.
    int programme = 0;
    int programmeMap = 0;   ///< the PID of its map (PMT)
    /// The PIDs that are the others' alone, in order: their packets are
    /// read as null packets, which every reader passes over. A PID that no
    /// programme names is left as it is, unless it holds frames on another
    /// clock.
    std::vector<int> othersPids;
    int hevcPid = -1;   ///< of its first HEVC video stream (-1: none), for keyframeGapOfFile()
    bool needed() const { return !joins.empty() || programme > 0; }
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
/// 0.1 s), or on more than kForwardJump, from the two before it (of its
/// PID), may start a new piece (kConfirmClocks says whether it does).
/// Within a piece it never goes back, and comes at least every 0.1 s (the
/// MPEG standard's most). (From both of the two: a damaged clock that
/// jumped on a little is one of them, and the next goes on from the other.
/// So a piece that starts again less than 0.1 s and a clock's step behind
/// is no join; FFmpeg plays across that much as it is.)
constexpr qint64 kBackJump = 9000;
/// 60 s: a recording that lost seconds of a broadcast, or a stream that
/// skipped a while, has a gap in its clock that FFmpeg plays across as it
/// is; a jump of more is a clock that started anew.
constexpr qint64 kForwardJump = 60LL * 90000;

/// A clock that jumps so starts a new piece only if the clock keeps to it:
/// the next this many clocks go on from it (damaged ones among them, that
/// go on from neither, passed over, up to as many again), the first of
/// them not from the clocks before the jump too. One that jumps alone, as
/// one damaged byte makes it (a reception error, a bad sector, a download
/// with a packet cut short), is passed over: the file is no joined one for
/// it. The clock comes at least every 0.1 s, so a new piece is known by its
/// first 0.3 s at most.
constexpr int kConfirmClocks = 3;

/// A frame's time (PTS) counts for where its piece starts or ends only
/// within this of the piece's clock there (10 s, in 90 kHz ticks): a muxer
/// stamps a frame a second or so ahead of the clock (the MPEG standard's
/// buffer holds about that much), and a damaged time is far off. Each piece
/// moves by its frames' times alone; where one side of a jump has none
/// that count, nothing says by how much, and there is no join there.
constexpr qint64 kNearClock = 10LL * 90000;

/// A look at a file (checkFile()) that takes longer than this, on a slow
/// network drive or a disk that has to wake, gives up: the file opens as
/// it is, as it did before, and so it does the next times it opens, with
/// no look (the answer is kept as checkFile() keeps its others), until it
/// has changed. mpv waits for the look before it opens the file, and a
/// look at a file bigger than kWholeLookBytes reads at kSamples + 1 places
/// (8-64 KB each, by how often its clock comes), each a round trip on a
/// network drive.
constexpr qint64 kMostLookMs = 2000;

/// Programmes whose first frames are shown within this of each other share a
/// clock (1 s, in 90 kHz ticks), and the file plays right as it is.
constexpr qint64 kOwnClock = 90000;

/// What each programme of a file with several holds is looked for in this
/// many bytes from its start at most, and only until each has shown a picture,
/// or this many ticks of frames have gone by (1.5 s): a broadcast names its
/// programmes at least twice a second, and sends each one's pictures all
/// the time. (8 MB: over a second of the widest TV channel.)
constexpr qint64 kProgrammeLookBytes = 8LL * 1024 * 1024;
constexpr qint64 kProgrammeLookTicks = 135000;

/// A file last written to this recently may still be being written: a
/// download or a recording still coming in. It is read as it is, through
/// the app's stream that waits for more at its end while it grows
/// (growingmkv::tsStreamUrl()), which this one doesn't. (The player's own
/// wait for a download that has stalled, kDownloadStallMs in MpvPlayer.cpp,
/// is as long.)
constexpr qint64 kStillWritingMs = 30000;

/// Finds where the clock of the TS file `file` (open, any position) starts
/// again, or which one of its programmes to read (Fix::programme). Asks
/// `goOn` before each read, and stops (no fix) when it says no. Leaves the
/// position where it was.
Fix check(QIODevice &file, const std::function<bool()> &goOn = {});

/// True for the file names that may be MPEG-TS: .ts, .m2ts, .mts, .m2t,
/// .tts, .trp, .tp, .tod, .hdv.
bool isTsFileName(const QString &path);

/// check() on the file at `path`; no fix if it can't be read, is only in
/// the cloud (CloudFiles.h), was written to within kStillWritingMs (a time
/// of writing in the future, as a camera with its clock wrong sets it, is
/// no recent one), the look took more than kMostLookMs, or `goOn` said no
/// (asked before each read: mpv no longer waits for the look, as the
/// person went on to another file or the app quits). The last answers for
/// files of the same size and time of writing are kept, so that the
/// stream, opening the file right after OnLoad looked at it, doesn't look
/// again; so is a look that gave up, but not one that `goOn` stopped.
Fix checkFile(const QString &path, const std::function<bool()> &goOn = {});

/// For tests: the time a look may take, in place of kMostLookMs (set
/// kMostLookMs again when done).
void setMostLookMsForTest(qint64 ms);

/// Moves the times in `n` bytes read from the file at offset `at`, as `fix`
/// says, and leaves out the programmes it says. The bytes hold whole
/// packets from `at` on, where a packet starts by `fix` (a packet that isn't
/// where it should be, after damage, is looked for); a packet cut by the end
/// of the bytes is left as it is.
void apply(const Fix &fix, qint64 at, char *bytes, qint64 n);

/// Reads `n` bytes of `file` from offset `at` into `buf`, with their times
/// moved as `fix` says: the stream's read. A time may lie across the place
/// a read starts or ends, so the whole packets the bytes are in are read
/// (into `scratch`, kept for the next read) and moved, and the part asked
/// for copied. Before the first join, or with no fix, the bytes are read
/// as they are. The bytes read (fewer at the end of the file), or -1 if a
/// read failed.
qint64 read(QIODevice &file, const Fix &fix, qint64 at, char *buf, qint64 n, QByteArray &scratch);

/// How far the file must read from its start, and back from its end, for
/// lengthOfFile(): FFmpeg reads 250 KB back from a TS file's end for its
/// length.
constexpr qint64 kLengthLookBytes = 512 * 1024;

/// The length of the TS file at `path` as FFmpeg finds it as it opens it,
/// in seconds: from its earliest time (the first PTS of each stream, in
/// its first kLengthLookBytes) to the end of the latest frame in its last
/// kLengthLookBytes (wrapped times followed on; a video stream's last
/// picture lasts as long as the step from the one before it). For a recording that grew
/// after it opened, whose length mpv takes from where it has read (an
/// estimate, the length at its opening, that mpv's reader moves on only as
/// it reads past it: MpvPlayer::lookForTsGrowth()). `start`, if not null,
/// holds the earliest time once found (in 90 kHz ticks; < 0: not yet): a
/// file that grows keeps its start, and isn't read there again. Nothing if
/// it can't be read, holds no TS, no time is found, or `goOn` said no
/// (asked before each read). Call it off the window's thread.
std::optional<double> lengthOfFile(const QString &path, qint64 *start = nullptr,
                                   const std::function<bool()> &goOn = {});

/// HEVC video in MPEG-TS (DVB-T2 broadcasts, TV recorders, x265's own TS
/// output): FFmpeg's TS reader has no list of where its keyframes are, so a
/// seek lands on whatever picture is there, and FFmpeg 6.1's HEVC decoder
/// (Ubuntu 24.04's) shows the pictures it can't make from the ones before
/// as grey blocks, up to the next random-access picture (FFmpeg 8 shows
/// none of them, and the seek lands late). An exact seek is started from
/// further back than the longest gap between two random-access pictures,
/// so it passes one before its target (MpvPlayer::lookForKeyframeGap()).
/// keyframeGap() looks for this many of them from the file's start ...
constexpr int kKeyframesLooked = 5;
/// ... in this many bytes from its start at most (4 gaps of 10 s, x265's
/// own default, at 10 Mbit/s).
constexpr qint64 kKeyframeLookBytes = 64LL * 1024 * 1024;

/// The longest time between two random-access pictures (IDR, CRA or BLA:
/// where a decoder can start) of the HEVC video in the TS file `file`
/// (open, any position), in seconds: among the first kKeyframesLooked of
/// them in the file's first kKeyframeLookBytes, of the first HEVC stream
/// (stream type 0x24) of the first programme its programme tables list.
/// Each PES packet of the stream is taken as one picture (as TS video
/// carries them), known by its first slice. A gap where the time goes
/// back, or on by more than a minute (a join, a damaged time), counts for
/// nothing. None if the file holds no HEVC video by its tables in its first
/// 256 KB, fewer than two such pictures are found, or `goOn` said no before
/// two were (asked before each read). Leaves the position where it was.
/// `pid`: the stream to look at, if it is known (Fix::hevcPid).
std::optional<double> keyframeGap(QIODevice &file, const std::function<bool()> &goOn = {}, int pid = -1);

/// keyframeGap() on the file at `path`; none if it can't be read or is
/// only in the cloud (CloudFiles.h: a read would wait for all of it). Call
/// it off the window's thread.
std::optional<double> keyframeGapOfFile(const QString &path, const std::function<bool()> &goOn = {});

/// Registers the "vpts" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the file at `path`.
QString streamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this stream.
bool isStreamUrl(const QString &url);

} // namespace tsjoin
