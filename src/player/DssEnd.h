#pragma once

#include <QString>
#include <QtGlobal>

#include <functional>
#include <optional>

class QIODevice;
struct mpv_handle;

/// Olympus and Philips dictation (.dss) that FFmpeg 8.0 and older read past
/// its last frame.
///
/// A DSS file is a header and then 512-byte blocks, each a 6-byte header
/// (where the block's first frame starts, and how many frames start in
/// it) and 506 bytes of frames that run on from block to block. A recorder
/// writes whole blocks: after a recording's last frame, the rest of its
/// last block is padding. Olympus' software fills it with zeros in LP mode
/// (13 of its files, in FFmpeg's notes of November 2026), SP recordings
/// carry up to a block of it too (5 and 8 frames' worth in two that FFmpeg
/// measured), and FFmpeg's own LP sample fills it with 0xFF. Blocks that
/// state no frame after the last one are cut too.
///
/// FFmpeg up to 8.0 (the Mac build's engine, and Linux's) reads frame after
/// frame to the end of the file, the block headers' counts ignored, so it
/// plays that padding as sound. In SP mode (standard play, Olympus' own
/// codec, the recorders' usual mode) a frame of zeros decodes to a burst at
/// full scale: a recording padded so ended in a loud click, about 0.2 s
/// of it (FFmpeg 8.0.1: a 3.0 s recording played 3.23 s, peaking at 0 dB,
/// where its sound peaks at -12.7 dB). In LP mode (G.723.1) zeros decode
/// to near silence, which still made the file longer than it is. FFmpeg's
/// newer reader (in the Windows build's libmpv, from November 2026) stops at
/// the count each block states; older ones don't.
///
/// So the app hands mpv such a file through a stream of its own
/// ("vpdss://", mpv's stream_cb API) that reads it as it is but ends right
/// after the recording's last frame, as the block headers state it: every
/// FFmpeg stops there, a newer one exactly as it would anyway. A file that
/// ends at its last frame already, or whose headers can't be followed
/// (another codec, a file cut short, a count past the file's end), is opened
/// as before. The file on disk is never changed.
///
/// SP recordings that were paused, resumed or edited on the recorder need
/// more than a cut. Where a recording resumes, the recorder starts the frames
/// afresh at a new block and says so in that block's header (where its first
/// frame starts, and whether it is swapped); the block before ends early,
/// the rest of it padding. FFmpeg up to 8.0 reads straight on from the
/// frame before, so from that block on it reads every frame out of step:
/// noise to the end, at full scale in places (FFmpeg's notes of November
/// 2026 found it in 3 of 7 real Olympus and Philips recordings; on a paused
/// recording made here, FFmpeg 6.1 and 8.0 decode what follows the pause
/// with a correlation of 0.005 to its sound). FFmpeg's newer reader takes
/// each block's frames from its header (libavformat/dss.c, from
/// November 2026: no release has it yet). For such a file the stream serves
/// the same frames, taken out as that reader takes them, written again as
/// one unbroken recording, as the recorder writes one: the file's own
/// header, then blocks whose headers state where the frames start, as they
/// run on (reframed()). FFmpeg 8.0 reads that frame by frame as the newer
/// reader reads the file itself, and so does the newer reader, so every
/// engine plays the same samples. A file is rewritten only where its
/// frames, as its headers state them, are not the ones FFmpeg 8.0 would read
/// anyway; it is read whole into memory to do it (6 MB an hour of SP), up
/// to kMaxReframeBytes.
///
/// And FFmpeg up to 8.0 loses a dictation's time once it seeks in it: its
/// reader stamps no time on the frames it reads, so FFmpeg counts them on
/// from the start, and a seek leaves it nothing to count from. Every frame
/// after one has no time, and mpv's clock has nothing to run by: in the
/// window a click on the seek bar past the second or so mpv had read ahead
/// stopped there, at the time clicked, with nothing heard, until a click
/// back into what mpv still held (FFmpeg 6.1 and 8.0.1, SP and LP alike;
/// small skips within what it held went on). FFmpeg's newer reader stamps
/// each frame, counted from the file's start. So every DSS file is read
/// through this stream, which can't seek: FFmpeg reads it from start to end
/// once, stamping each frame as it goes, and mpv holds all of it, as it
/// does a chained Ogg recording (LocalStreams.h, Route::holdAll), and
/// seeks among what it holds, every frame with its time. A seek as the file
/// loads, past what mpv has read, waits until it has
/// (MpvPlayer::readsStraightThrough()). mpv holds up to an hour and a half
/// of it at a time (LocalStreams.h, kDictationHoldBytes: an hour of SP, a
/// 6 MB file, took 82 MB in mpv 0.37's cache, as mpv keeps about 500 bytes
/// with each frame of 24 ms). In a longer recording, a seek past what it
/// holds has mpv step on through the file to it, and one back to before
/// what it still holds opens the file again from its start, both out of
/// sight (MpvPlayer::startReach()): with all of a recording of up to 6
/// hours held, a seek back to the start of an 8-hour one after a seek near
/// its end did nothing at all, the sound stuck where it was. Its length is
/// counted from its blocks (countFrames()), as mpv knows it only once it
/// has read it through.
///
/// Which files need it is decided as mpv opens them, on a thread of its own,
/// never on the window's (LocalStreams.h). On Windows the stream opens the
/// file the way mpv does (localstreams::openToRead()).
namespace dssend {

/// The codecs a DSS file's header names at 0x2A4.
constexpr int kCodecSp = 0;   ///< SP: standard play, 41-byte frames
constexpr int kCodecLp = 2;   ///< LP: long play, G.723.1 frames of 24, 20, 4 or 1 bytes

/// Where the sound in a DSS file ends: the byte just past its last frame,
/// as its block headers state that frame, or -1 if the file needs no cut
/// (it ends there already) or can't be read so: not a DSS file (version 2
/// or 3, "dss"), a codec other than SP or LP, no block that states a
/// frame, or a last frame that runs past the file's end. Reads the file's
/// header, the 6-byte headers of its last blocks back to the last one that
/// states a frame, and in LP the first byte of each of that block's frames;
/// leaves the position where it was. A frame's bytes are counted as FFmpeg
/// up to 8.0 reads them: in SP a frame whose bytes are not swapped (its
/// block's swap bit, then every other frame) takes 42 bytes, its last one
/// the byte the next frame starts with, and a swapped one 40.
qint64 soundEnd(QIODevice &file);

/// The largest file reframed() rewrites: 256 MB, about 40 hours of SP.
constexpr qint64 kMaxReframeBytes = qint64(256) << 20;

/// An SP recording whose frames, as its block headers state them, are not
/// the ones FFmpeg 8.0 reads (a recording paused, resumed or edited on the
/// recorder; a file cut out of a longer one): the whole file rewritten with
/// those frames running on unbroken from its first block, its header as it
/// was, and ending right after its last frame. Empty where nothing needs
/// rewriting (the frames FFmpeg 8.0 reads begin with the ones the headers
/// state, as in an undisturbed recording: soundEnd() is then enough), and
/// for LP, other codecs, files that aren't DSS, files over
/// kMaxReframeBytes and files whose headers state no frame. The frames are
/// taken as FFmpeg's newer reader takes them: each block's from where its
/// header says the first starts (byte 1, in 16-bit words, and whether it
/// is swapped, bit 7 of byte 0), as many as it states (byte 2, or the pause
/// form, byte 5), running on into the next block when they straddle; a
/// frame whose bytes run past the file's end ends the sound there, and a
/// swapped first frame whose first byte comes before the first block is
/// left out. Leaves the position where it was.
QByteArray reframed(QIODevice &file);

/// True if the stream serves the DSS file at `path` changed:
/// soundEndOfFile() finds an end to cut at, or reframed() rewrites it.
/// (Every DSS file is read through the stream, for its time; one that
/// needs neither is served as it is.)
bool needsStream(const QString &path);

/// True for the file names a DSS file may have (.dss, any case).
bool isDssFileName(const QString &path);

/// True if the file at `path` has a DSS file's name and starts as one
/// ("dss" after version 2 or 3): it is read through the stream.
bool isDssFile(const QString &path);

/// soundEnd() of the file at `path`; -1 if it can't be read.
qint64 soundEndOfFile(const QString &path);

/// The frames of a DSS recording, as its block headers state them: as many
/// as FFmpeg's newer reader takes from each block, and as the stream serves
/// the older ones (soundEnd(), reframed()).
struct FrameCount {
    qint64 frames = 0;
    int codec = kCodecSp;   ///< kCodecSp or kCodecLp
};

/// Samples in a frame: 264 in SP, 240 in LP (G.723.1). A frame lasts that
/// over the rate FFmpeg's reader gives (SP: 11025 Hz up to 8.0, 11000 in the
/// newer reader, so 23.9 or 24 ms; LP: 8000 Hz, 30 ms).
constexpr int kSpFrameSamples = 264;
constexpr int kLpFrameSamples = 240;

/// The frames of the DSS file at `path`, every block header's count added
/// up (framesStated()): the whole file is read, 64 KB at a time (6 MB an
/// hour of SP, 3 MB of LP). Nothing if it isn't a DSS file of SP or LP,
/// states no frame, states more than its blocks can hold (in SP, frames of
/// 41 bytes; in LP, 4 bytes each on average), can't be read, or `goOn`
/// said to stop (asked before each read). For the length mpv can't tell
/// until it has read the file through (MpvPlayer::countDictationLength()).
std::optional<FrameCount> countFrames(const QString &path, const std::function<bool()> &goOn);

/// Registers the "vpdss" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the DSS file at `path`.
QString streamUrl(const QString &path);

/// True if mpv opened `url` (its stream-open-filename) through this
/// stream: mpv seeks only among what it has read of it.
bool isStreamUrl(const QString &url);

/// For tests: from now on the stream serves at most `bytesPerSecond`, in
/// pieces of 4 KB, as a slow drive does (a NAS over busy Wi-Fi), so that a
/// seek as a recording loads waits for the reading (tst_player
/// aDictationSeekAsItLoadsWaitsForASlowDrive). For all players; 0, as the
/// app has it: as fast as the file reads.
void setReadRateForTests(qint64 bytesPerSecond);

} // namespace dssend
