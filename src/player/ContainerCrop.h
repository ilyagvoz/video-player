#pragma once

#include <QRect>
#include <QSize>
#include <QString>

class QIODevice;

/// "Show only this part of the picture", as a file's container says it,
/// read before mpv opens the file (LocalStreams.h, OnLoad), so that the
/// player shows that part alone and the Fit button sizes the window to it.
///
/// Two kinds of file say it in their container rather than in the video
/// itself:
///   - MP4 and QuickTime files with a clean aperture box ("clap" in the
///     video's sample description; some cameras and ProRes files). FFmpeg 8
///     reads it, but no mpv up to 0.42 does: the whole stored frame shows,
///     bars and all, and Fit sized the window to it.
///   - Matroska and WebM files with PixelCrop fields. mpv applies them, in
///     its renderer, which reads the stored rows next to the part shown as
///     it scales: the picture's top and bottom rows came out darker, a faint
///     line along each cropped edge.
/// The player crops such a file's frames in a video filter instead
/// (filterFor()), before the renderer sees them: both kinds show their part
/// alone, with clean edges, on every mpv (docs/crop.md).
///
/// A crop in the video stream itself (an H.264 or HEVC stream's own
/// cropping, as 1080p's 1088 stored lines) is FFmpeg's, and needs nothing
/// here. Nor are black bars inside the picture a crop: they are its pixels.
namespace containercrop {

/// The part of the stored frame to show, in stored pixels (before any
/// rotation or non-square pixels).
struct Crop {
    QSize frame;   ///< the stored frame, as the container gives it
    QRect rect;    ///< the part to show, inside frame
    /// A crop that shows less than the whole frame, and fits inside it.
    bool isValid() const;
};

/// Whether a file of this name may hold a crop: MP4, QuickTime and their
/// kin, Matroska and WebM. Anything else is opened without a look inside.
bool mayHaveCrop(const QString &path);

/// The crop of the first video track of an MP4 or QuickTime file (its
/// clean aperture), or an invalid Crop. Reads the box headers on the way
/// to the video's sample description, not the media.
Crop readMp4(QIODevice &file);

/// The crop of the first video track of a Matroska or WebM file (its
/// PixelCrop fields), or an invalid Crop. Reads the elements on the way to
/// the track list, not the clusters.
Crop readMatroska(QIODevice &file);

/// The crop of the file at `path` (readMp4() or readMatroska(), as its
/// first bytes say), or an invalid Crop. Reads the file's headers, which
/// can take as long as the drive does: never call it on the window's
/// thread.
Crop cropOf(const QString &path);

/// What the first video track of a Matroska or WebM file says of its
/// picture, for its size before mpv has opened it (VideoProbe.h).
struct MatroskaPicture {
    QSize frame;          ///< PixelWidth x PixelHeight; empty if not read
    QRect shown;          ///< the frame less its PixelCrop fields
    QSize display;        ///< DisplayWidth x DisplayHeight; 0 where not given
    quint64 displayUnit = 0;   ///< DisplayUnit: 0 pixels, 3 an aspect ratio
    double roll = 0;      ///< ProjectionPoseRoll, in degrees
};
/// The picture of the file at `path`, if it is a Matroska or WebM file
/// (else an empty frame). Reads its headers, as cropOf() does: never on the
/// window's thread.
MatroskaPicture matroskaPictureOf(const QString &path);
/// mpv's video filter that cuts `crop` out of each frame (its "vf"
/// option): FFmpeg's crop filter, exact to the pixel even where the colour
/// is stored at half size. Empty for an invalid Crop.
QString filterFor(const Crop &crop);

/// mpv's "video-crop" for the filtered frames: the whole of them. A
/// Matroska crop that mpv read itself stays on each frame as it leaves the
/// filter, and would be cut out of the cut frame a second time; this puts
/// the whole cut frame back on view. Empty for an invalid Crop.
QString videoCropFor(const Crop &crop);

} // namespace containercrop
