#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QVariantList>

class QIODevice;
struct mpv_handle;

/// Sound that turns with the view ("ambisonic"), as 360 films carry it,
/// played as ordinary stereo.
///
/// Such a track's channels are not speakers but the sound field around the
/// camera: W, all of it, and Y, Z and X, how much of it comes from the left,
/// from above and from the front (first order, 4 channels; higher orders add
/// more), and at times an ordinary stereo pair beside them, for music that
/// stays put ("head-locked"). Two kinds of file say so:
///   - Opus with channel mapping family 2, or 3 (RFC 8486), as YouTube's 360
///     films have it, in WebM and Matroska, MP4 or Ogg;
///   - plain PCM in an MP4 or QuickTime file with Google's spatial audio box
///     ("SA3D"), as cameras and editors make them for YouTube.
/// FFmpeg gives both a channel layout of its own kind for it, which no mpv
/// takes (up to the commit the Mac and Windows builds are made from,
/// mp_chmap_from_av_layout()): "Converting libavcodec frame to mpv frame
/// failed", for every piece. A film played in silence, and its picture stood
/// still at first while mpv read up to 150 MB on for a sound it could take;
/// a sound file didn't play at all. Family 3 FFmpeg doesn't decode.
///
/// So the player reads such a file through a stream of its own
/// ("vpambi://", mpv's stream_cb API), which gives mpv the file as it is but
/// for the few bytes that say what the channels are: they come out
/// numbered, not named, and mpv takes them. A filter for that file then makes
/// stereo of them (filter()): what a listener facing the front of the film
/// hears from the left and from the right. It doesn't turn as the viewer
/// turns the flat view. The file on disk is never changed.
///
/// AAC with an SA3D box is left as it is: its own header names four
/// speakers, and it is heard, as in any player that doesn't know the box.
namespace ambisonic {

/// A sound track's own description in a film's header, and where it is in
/// the file (containercrop::Header::sounds): an Opus track's CodecPrivate in
/// Matroska, a sound track's sample entry in MP4.
struct Setup {
    qint64 track = 0;   ///< the track's number in the file, mpv's "src-id"
    qint64 at = 0;      ///< where `bytes` are in the file
    QByteArray bytes;
};

/// Bytes the file is read with in place of its own, as many as they replace.
struct Edit {
    qint64 at = 0;
    QByteArray bytes;
};

/// An ambisonic track, and mpv's filter that makes stereo of it.
struct Track {
    qint64 track = 0;   ///< as Setup::track; -1: the file's only one
    QByteArray filter;
};

/// What a file needs for its ambisonic sound; empty for any other file.
struct Sound {
    QList<Edit> edits;
    QList<Track> tracks;
    bool isEmpty() const { return tracks.isEmpty(); }
};

/// What the file whose tracks say `setups` needs.
Sound soundOf(const QList<Setup> &setups);

/// The same for Ogg sound (.opus, .ogg, .oga), read from its first page;
/// empty if it holds more than one stream or can't be read.
Sound soundOfOgg(QIODevice &file);

/// mpv's filter ("af") for one of `sound`'s tracks, if it is the one mpv is
/// to play among `tracks` (its "track-list" before it chooses); empty for
/// any other. `id` gets that track's id.
QByteArray filterFor(const Sound &sound, const QVariantList &tracks, qint64 *id);

/// Registers the "vpambi" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the file at `path`, read with `sound`'s edits.
QString streamUrl(const QString &path, const Sound &sound);

} // namespace ambisonic
