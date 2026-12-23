#pragma once

#include <QByteArray>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <optional>

/// VR videos shown as one flat picture (docs/vr.md).
///
/// A VR video stores each eye's view of the world bent onto a rectangle: a
/// sphere unrolled (equirectangular: 360 degrees across, or 180 for VR180),
/// a round fisheye lens picture, or the faces of a cube; most often two of
/// them, one per eye, side by side or one above the other. Played as it is,
/// a player shows two bent pictures side by side. The flat view shows one
/// eye's forward view as an ordinary camera would have filmed it: straight
/// lines straight, at the file's own sharpness, through FFmpeg's v360
/// filter in mpv's filter chain (filterFor()).
///
/// Which files are VR, and how they are laid out, comes from what their
/// container says (Metadata, read with the crop: ContainerCrop.h) or else
/// from the tags in their names that VR players read ("_180_LR",
/// "_MKX200"), and only where the frame's shape fits the tags
/// (fromFileName()): an ordinary wide film taken for VR would be worse than
/// a VR file missed, which the V key turns flat (forFlatView()).
namespace vrview {

/// How one eye's view is stored.
enum class Projection {
    None,                 ///< a flat picture: not VR
    Equirect,             ///< a whole sphere, 360 x 180 degrees
    HalfEquirect,         ///< the half in front, 180 x 180 degrees (VR180)
    Fisheye,              ///< a round lens picture, Layout::fov across
    Cubemap,              ///< six cube faces, 3 x 2 (Google's layout)
    EquiAngularCubemap,   ///< six cube faces, 3 x 2, even in angle (YouTube's)
    TurnedEquiAngularCubemap,   ///< the same a quarter turn to the right, 2 x 3 (YouTube's, for two eyes)
};

/// Where the two eyes' views are in the frame. The flat view shows the
/// first: the left or top half.
enum class Stereo { Mono, SideBySide, TopBottom };

struct Layout {
    Projection projection = Projection::None;
    Stereo stereo = Stereo::Mono;
    /// Fisheye: degrees across the lens's circle. HalfEquirect: degrees
    /// across the picture where they aren't 180, which is 0 here (YouTube's
    /// VR180: kYouTubesAcross); from kLeastHalfAcross to kMostHalfAcross.
    double fov = 0;
    bool isVr() const { return projection != Projection::None; }
    bool operator==(const Layout &o) const
    {
        return projection == o.projection && stereo == o.stereo && fov == o.fov;
    }
    bool operator!=(const Layout &o) const { return !(*this == o); }
};

constexpr double kLeastHalfAcross = 120, kMostHalfAcross = 240;
/// The one real VR180 film from YouTube measured so far has this many
/// degrees in each eye's picture, which is 2:3 (docs/vr.md, "A mesh").
constexpr double kYouTubesAcross = 207.479;

/// What a file's container says of a VR picture.
struct Metadata {
    /// The container says the picture is VR (spherical, or a lens's), in
    /// a form the flat view can show (layout) or not (a mesh of a shape of
    /// its own, Apple's immersive lens: layout is None).
    bool marked = false;
    /// The container says the picture is flat (Matroska's rectangular
    /// projection, Apple's rectilinear one): no name makes it VR.
    bool flat = false;
    Layout layout;
    /// For the log: what was found ("sv3d equi 180, st3d left-right").
    QString what;
};

// ------------------------------------------------- reading the metadata --

/// The boxes of an MP4 or QuickTime visual sample entry, after its fixed
/// fields (`boxes`: the entry's bytes from its first child box on): Google's
/// spherical video boxes ("st3d", "sv3d") and Apple's ("vexu", "hfov").
Metadata fromSampleEntryBoxes(const QByteArray &boxes);
/// The XML of Google's first spherical video form (a "uuid" box in the
/// track, ffcc8263-f855-4a93-8814-587a02521fdd).
Metadata fromSphericalXml(const QByteArray &xml);
/// The UUID that box carries.
QByteArray sphericalUuid();
/// A Matroska video track's ProjectionType, ProjectionPrivate and
/// StereoMode, each if present.
Metadata fromMatroska(std::optional<quint64> projectionType, const QByteArray &projectionPrivate,
                      std::optional<quint64> stereoMode);

// ------------------------------------------------------------- deciding --

/// The layout the file names (its tags, as VR players read them: "_180",
/// "_360", "_LR", "_TB", "_MKX200"...), if the stored frame's shape fits
/// it; else None. A projection tag is needed: "_LR" alone is a flat 3D
/// film. A bare "180" or "360" counts only among the tags that end the
/// name ("trip_360", not "The.360.Show.2160p"); "vr180", "mkx200" and
/// the like anywhere. Without a stereo tag the frame's shape decides it,
/// and must fit one closely; with one, roughly (a VR180 squeezed into
/// 3840x2160). A bare number with no stereo tag and no word for VR beside
/// it may be a title's even there ("Skate 360"): it counts only where the
/// shape is exact and an eye has 1500 lines or more, unless the file is
/// `knownVr` otherwise (its container says so, or the viewer).
Layout fromFileName(const QString &path, const QSize &frame, bool knownVr = false);

/// The flat view for a file as it opens: what its container says (if it
/// says something the flat view can show, and that the frame's shape can
/// be, or its name says no better), else its name's tags (unless the
/// container says it is flat); None if neither makes it VR. `frame`:
/// the stored frame (after a container's crop).
Layout decide(const Metadata &metadata, const QString &path, const QSize &frame);

/// The layout to show a file flat in when asked to (the V key), whatever
/// it says: its name's projection (a "360" anywhere in it too) and stereo,
/// or the stereo its shape fits best; else a guess from its shape (2:1 VR180
/// side by side, 1:1 360 top-bottom, 1:2 VR180 top-bottom, 4:1 360 side by side,
/// 2:3 one eye of YouTube's VR180).
Layout forFlatView(const QString &path, const QSize &frame);

// --------------------------------------------------------- showing it --

/// Degrees across the flat view, and its shape: about what a headset shows
/// at once, on a screen's shape.
constexpr double kAcrossDegrees = 100.0;
constexpr int kShapeW = 16, kShapeH = 9;
/// The flat view is at most this wide: a frame denser than that (past
/// 12K VR180) is shown at 4K.
constexpr int kMaxWidth = 3840;

/// The flat view's size for a stored `frame` (after a container's crop) in
/// `layout`: as many pixels per degree in its middle as the file has there,
/// so the view keeps all its sharpness (mpv then scales it to the window as
/// any video), and never taller than kShapeW:kShapeH (turned() keeps a view
/// of that shape in the picture). Invalid if `layout` isn't VR or the frame
/// is empty.
QSize flatSize(const Layout &layout, const QSize &frame);

/// Where the flat view looks: degrees to the right of straight ahead (to
/// the left below 0), and above the horizon (below it below 0). The
/// horizon stays level: the view turns about the up axis, then tilts.
struct Look {
    double yaw = 0;
    double pitch = 0;
    bool operator==(const Look &o) const { return yaw == o.yaw && pitch == o.pitch; }
    bool operator!=(const Look &o) const { return !(*this == o); }
};

/// How far one turn of the view goes (the keys J, L, I and K): about a
/// third of the view, so each turn shows something new and keeps some of
/// what was in view.
constexpr double kTurnDegrees = 30.0;

/// `look` turned `right` and `up` degrees, as far as the picture in
/// `layout` goes: round and round a whole sphere (and up to straight up or
/// down); on a half sphere or a lens's picture, as far as all of the view
/// stays in it, its corners and edges included (past the edge FFmpeg
/// stretches the edge's pixels), to a thousandth of a degree. The same
/// `look` if it can turn no further that way.
Look turned(const Layout &layout, const Look &look, double right, double up);

/// `look` after a drag of the picture from `from` to `to`, places in the
/// `area` the view is drawn in (the largest kShapeW:kShapeH in its middle):
/// the picture goes with the hand, so a drag to the left looks right (near
/// straight up or down, where no level view can follow, it turns round). Where
/// the picture ends the view slides along its edge, a little nearer straight
/// ahead, in place of stopping as turned() does: a hand never moves quite
/// straight, and one at the side can still look up.
Look dragged(const Layout &layout, const Look &look, const QPointF &from, const QPointF &to, const QSizeF &area);

/// The label of the flat view's entry in mpv's filter list.
inline constexpr char kFilterLabel[] = "vr";
/// FFmpeg's filters for the flat view of `frame` in `layout`, looking
/// `look`: v360, to flatSize(), with spline16 (the sharpest of its
/// interpolations on fine detail: docs/vr.md), then square pixels. Empty
/// if `layout` isn't VR.
QString graphFor(const Layout &layout, const QSize &frame, const Look &look = {});
/// The same as mpv's "vf" option writes it, labelled kFilterLabel:
/// "@vr:lavfi=[...]".
QString filterFor(const Layout &layout, const QSize &frame, const Look &look = {});
/// The same as an entry of mpv's "vf" property, as mpv gives and takes
/// them ({name, label, params}).
QVariantMap filterEntryFor(const Layout &layout, const QSize &frame, const Look &look = {});
/// The flat view's `entry` (of mpv's "vf" property) looking `look`
/// instead, all else as it was.
QVariantMap entryLooking(const QVariantMap &entry, const Look &look);
/// Whether `entry`, of mpv's "vf" property, is the flat view's.
bool isFlatViewEntry(const QVariant &entry);
/// The layout the flat view's entry among `filters` (mpv's "vf" property)
/// shows, read back from its v360 options; None if there is none.
Layout layoutOfFilters(const QVariantList &filters);
/// Where the flat view's entry among `filters` looks; straight ahead if
/// there is none.
Look lookOfFilters(const QVariantList &filters);
/// mpv's "video-crop" with the flat view on: all of it. A crop the
/// container named, which mpv marks on the frames itself, would otherwise
/// cut the view.
QString videoCropFor(const Layout &layout, const QSize &frame);
/// The same for the flat view's entry among `filters` (mpv's "vf"
/// property), read back from its size; empty if there is none.
QString videoCropForFilters(const QVariantList &filters);

/// For the log: "VR180 side by side", "360 top-bottom", "fisheye 200
/// side by side".
QString describe(const Layout &layout);
/// For the log and the window: "straight ahead", "30° right", "40° left,
/// 30° up".
QString describe(const Look &look);

} // namespace vrview
