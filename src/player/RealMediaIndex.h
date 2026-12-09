#pragma once

#include <QString>

class QIODevice;

/// RealMedia files with no index, as FFmpeg writes them.
///
/// A RealMedia file names, in its header (PROP), where its index (INDX) is:
/// the time and place of each keyframe. FFmpeg's writer leaves it out (the
/// offset is 0). To find a place in such a file FFmpeg guesses from the
/// packets around it (a search that reads from the middle of a packet),
/// and it can take bytes of a picture or of the sound for a packet header:
/// then a skip lands late, or runs off the end of the file, which ends it
/// (in an 8 s film with AC-3 sound, a skip to 5.5 s; FFmpeg 6.1, mpv 0.37).
///
/// So mpv reads such a file to its end ahead of play and keeps what it has
/// read (LocalStreams.h), and finds a place among the packets it holds,
/// without FFmpeg's search. That holds as far as mpv's memory for read-ahead
/// goes: 150 MB ahead of the place played and 50 MB behind it (mpv's
/// demuxer-max-bytes and demuxer-max-back-bytes); further away FFmpeg
/// searches, as before. A file whose header names an index is opened as it
/// is: the whole of it is never read ahead.
namespace rmindex {

/// True if `file` (open, any position) is RealMedia (".RMF") whose header
/// names no index: no PROP chunk, its index offset 0, or no INDX chunk
/// there. False for anything else, a file that can't be read included.
/// Leaves the position where it was.
bool lacksIndex(QIODevice &file);

/// lacksIndex() on the file at `path`; false if it can't be read.
bool lacksIndexFile(const QString &path);

} // namespace rmindex
