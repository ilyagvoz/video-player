#pragma once

#include <QString>
#include <QtGlobal>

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

/// True for the file names a DSS file may have (.dss, any case).
bool isDssFileName(const QString &path);

/// soundEnd() of the file at `path`; -1 if it can't be read.
qint64 soundEndOfFile(const QString &path);

/// Registers the "vpdss" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the DSS file at `path`.
QString streamUrl(const QString &path);

} // namespace dssend
