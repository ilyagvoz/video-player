#pragma once

#include <QString>

class QIODevice;

/// Where a Matroska or WebM file starts, as mpv takes it, and when that is
/// too late.
///
/// mpv takes the timestamp of a Matroska file's first cluster for the
/// file's start (its demuxer-mkv-probe-start-time, on by default), and
/// plays and counts from there: a file whose first frames are shown before
/// that time loses them. The first frame stored in a cluster is the first
/// one decoded, and the cluster's time is that frame's, so the cluster
/// starts late wherever the first frame decoded is shown after others.
/// That is what H.266 / VVC from Fraunhofer's vvenc does (FFmpeg's libvvenc,
/// the usual way such files are made today): its first frame is shown at
/// 0.92 s at 25 fps, the frames before it come after it in the file, and
/// mpv started such a file at 0.92 s, skipped its first 0.92 s of picture
/// and sound, and gave it a length 0.92 s short (mpv 0.41 and FFmpeg 8;
/// the Mac's 0.42 reads the start the same way).
///
/// For such a file alone, the player turns that look off (LocalStreams.h,
/// Route::mkvStartAtZero): mpv then starts it at 0, where Matroska files
/// start. Files whose first cluster holds no earlier frame keep mpv's look,
/// and so do those that start later than 1 s (cut from a recording with its
/// times kept): there the look comes closer to their start than 0 does.
namespace mkvstart {

/// Whether mpv's start would cut the start of the Matroska file in `file`:
/// its first cluster holds a frame shown before the cluster's time, and the
/// earliest of the first frames is shown before 1 s. Reads the headers on
/// the way to the first cluster, and that cluster's first frames' headers,
/// in 64 KiB reads (one or two for most files, a few at most), not the
/// media. False for anything that isn't Matroska or WebM.
bool startsLate(QIODevice &file);

/// What a look at a Matroska or WebM file's start finds.
struct Look {
    /// startsLate().
    bool late = false;
    /// The first cluster is of unknown size (written live, as a stream is
    /// recorded), and marks it with a number of 1 to 3 bytes: all their bits
    /// set. mpv's reader takes the mark for a size, 127 for the one-byte mark
    /// (ebml_read_length() in its demux/ebml.c, mpv 0.41 on), so each cluster
    /// ended before its frames, and the file didn't open ("possibly
    /// damaged"). FFmpeg and most recorders write the mark in 8 bytes, a
    /// number so big that the file never reaches it. FFmpeg's reader knows
    /// all of them, and reads such a file instead (LocalStreams.h,
    /// Route::matroskaByLavf). Not set where the size mpv takes from the mark
    /// is past the file's end: it reads that file right, as it does one whose
    /// Segment alone is marked so.
    bool sizesMisread = false;
};
/// Both, in one look, with startsLate()'s reads.
Look look(QIODevice &file);

/// look() on the file at `path`; nothing found if it can't be read. Can take
/// as long as the drive does: never call it on the window's thread.
Look lookAtFile(const QString &path);
/// Its Look::late alone.
bool startsLateFile(const QString &path);

/// Whether a file of this name may be Matroska or WebM (.mkv .mk3d .mka
/// .webm .weba, and mkvmerge's .webmv .webma).
bool isMatroskaFileName(const QString &path);

} // namespace mkvstart
