#include "VrView.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace vrview {

namespace {

quint64 bigEndian(const QByteArray &b, int at, int bytes)
{
    quint64 v = 0;
    for (int i = 0; i < bytes; ++i)
        v = v << 8 | quint8(b[at + i]);
    return v;
}

// One box among `bytes`: its type and its body (what follows its header).
struct Box {
    QByteArray type;
    QByteArray body;
};

// The boxes one after another in `bytes`; stops at the first that doesn't
// fit.
QList<Box> boxesIn(const QByteArray &bytes)
{
    QList<Box> boxes;
    for (int at = 0; at + 8 <= bytes.size() && boxes.size() < 64;) {
        quint64 size = bigEndian(bytes, at, 4);
        int header = 8;
        if (size == 1) {
            if (at + 16 > bytes.size())
                break;
            size = bigEndian(bytes, at + 8, 8);
            header = 16;
        } else if (size == 0) {
            size = quint64(bytes.size() - at);
        }
        if (size < quint64(header) || size > quint64(bytes.size() - at))
            break;
        boxes.append({bytes.mid(at + 4, 4), bytes.mid(at + header, int(size) - header)});
        at += int(size);
    }
    return boxes;
}

std::optional<Box> child(const QByteArray &bytes, const char *type)
{
    for (const Box &box : boxesIn(bytes)) {
        if (box.type == type)
            return box;
    }
    return std::nullopt;
}

// An equirectangular picture's bounds: the parts of the sphere cut from
// each edge, as fractions (0.32 fixed point in Google's "equi" box and in
// Matroska's ProjectionPrivate). Whole: 360 x 180; half across, the cut
// even on both sides: 180 x 180 (VR180). Anything else: a part of a sphere
// the flat view doesn't show (None).
Projection equirectBounds(double top, double bottom, double left, double right)
{
    constexpr double kNear = 0.01;
    const double across = 1.0 - left - right, down = 1.0 - top - bottom;
    if (std::abs(down - 1.0) > kNear)
        return Projection::None;
    if (std::abs(across - 1.0) <= kNear)
        return Projection::Equirect;
    if (std::abs(across - 0.5) <= kNear && std::abs(left - right) <= kNear)
        return Projection::HalfEquirect;
    return Projection::None;
}

// "equi"'s body (version and flags, then four 0.32 fixed point bounds:
// top, bottom, left, right), as both containers store it.
Projection equirectFromBody(const QByteArray &body)
{
    if (body.size() < 20)
        return Projection::Equirect;   // no bounds stated: the whole sphere
    double b[4];
    for (int i = 0; i < 4; ++i)
        b[i] = double(bigEndian(body, 4 + 4 * i, 4)) / 4294967296.0;
    return equirectBounds(b[0], b[1], b[2], b[3]);
}

QString projectionWords(Projection p)
{
    switch (p) {
    case Projection::None: return QStringLiteral("flat");
    case Projection::Equirect: return QStringLiteral("360");
    case Projection::HalfEquirect: return QStringLiteral("VR180");
    case Projection::Fisheye: return QStringLiteral("fisheye");
    case Projection::Cubemap: return QStringLiteral("cubemap");
    case Projection::EquiAngularCubemap: return QStringLiteral("equi-angular cubemap");
    }
    return {};
}

// The shape of one eye's view, wide over high, in each projection.
double eyeShape(const Layout &layout)
{
    switch (layout.projection) {
    case Projection::Equirect: return 2.0;
    case Projection::Cubemap:
    case Projection::EquiAngularCubemap: return 1.5;
    default: return 1.0;
    }
}

QSize eyeOf(const QSize &frame, Stereo stereo)
{
    switch (stereo) {
    case Stereo::SideBySide: return QSize(frame.width() / 2, frame.height());
    case Stereo::TopBottom: return QSize(frame.width(), frame.height() / 2);
    case Stereo::Mono: break;
    }
    return frame;
}

// How far `frame`'s eye in `layout` is from the shape its projection has:
// 0 for exactly that shape, ln 2 for twice as wide or high.
double shapeMiss(const Layout &layout, const QSize &frame)
{
    const QSize eye = eyeOf(frame, layout.stereo);
    if (eye.width() <= 0 || eye.height() <= 0)
        return 1e9;
    return std::abs(std::log(double(eye.width()) / eye.height() / eyeShape(layout)));
}

// With a stereo tag: within a third of the shape either way (a VR180 side
// by side squeezed into 3840x2160 has eyes 0.89:1). Without one, the shape
// alone decides the stereo, so it must fit closely: 2:1 can be a whole
// sphere or VR180 side by side, and an ordinary film of 2.00:1 is neither.
constexpr double kLooseFit = 0.29;    // ln 1.34
constexpr double kCloseFit = 0.058;   // ln 1.06

struct NameTags {
    std::optional<Layout> projection;   // projection (and fisheye fov) only
    bool conflict = false;              // two projections named
    std::optional<Stereo> stereo;
    bool stereoConflict = false;
};

// The tags VR players read in file names (DeoVR, HereSphere, SKYBOX), each
// a word of its own between separators: "_180_LR", "Trip 360.mp4",
// "clip.MKX200.sbs". Case doesn't count. A word only VR films use
// ("vr180", "mkx200", "fisheye190") counts anywhere in the name; a bare
// number or a common word ("180", "360", "fisheye", "eac") only among the
// tags that end it, as DeoVR asks for them: "The.360.Show.2160p" is a film
// whose title has a number, "trip_360" a VR video.
NameTags tagsOf(const QString &path)
{
    struct ProjectionTag {
        const char *word;
        Projection projection;
        double fov;
        bool anywhere;   // a word only VR films use
    };
    static const ProjectionTag kProjections[] = {
        {"180", Projection::HalfEquirect, 0, false},
        {"vr180", Projection::HalfEquirect, 0, true},
        {"180x180", Projection::HalfEquirect, 0, true},
        {"360", Projection::Equirect, 0, false},
        {"vr360", Projection::Equirect, 0, true},
        {"360x180", Projection::Equirect, 0, true},
        {"f180", Projection::Fisheye, 180, true},
        {"180f", Projection::Fisheye, 180, true},
        {"fisheye", Projection::Fisheye, 180, false},
        {"fisheye180", Projection::Fisheye, 180, true},
        {"fisheye190", Projection::Fisheye, 190, true},
        {"rf52", Projection::Fisheye, 190, true},
        {"mkx200", Projection::Fisheye, 200, true},
        {"fisheye200", Projection::Fisheye, 200, true},
        {"mkx220", Projection::Fisheye, 220, true},
        {"vrca220", Projection::Fisheye, 220, true},
        {"fisheye220", Projection::Fisheye, 220, true},
        {"eac", Projection::EquiAngularCubemap, 0, false},
        {"eac360", Projection::EquiAngularCubemap, 0, true},
        {"360eac", Projection::EquiAngularCubemap, 0, true},
    };
    struct StereoTag {
        const char *word;
        Stereo stereo;
    };
    static const StereoTag kStereo[] = {
        {"lr", Stereo::SideBySide},        {"rl", Stereo::SideBySide},       {"sbs", Stereo::SideBySide},
        {"3dh", Stereo::SideBySide},       {"lrf", Stereo::SideBySide},      {"sbsf", Stereo::SideBySide},
        {"sidebyside", Stereo::SideBySide}, {"tb", Stereo::TopBottom},       {"bt", Stereo::TopBottom},
        {"ou", Stereo::TopBottom},         {"overunder", Stereo::TopBottom}, {"3dv", Stereo::TopBottom},
        {"topbottom", Stereo::TopBottom},  {"mono", Stereo::Mono},           {"2d", Stereo::Mono},
    };
    const auto projectionTag = [](const QString &word) -> const ProjectionTag * {
        for (const ProjectionTag &t : kProjections) {
            if (word == QLatin1String(t.word))
                return &t;
        }
        return nullptr;
    };
    const auto stereoTag = [](const QString &word) -> const StereoTag * {
        for (const StereoTag &t : kStereo) {
            if (word == QLatin1String(t.word))
                return &t;
        }
        return nullptr;
    };
    static const QRegularExpression kSeparators(QStringLiteral("[^A-Za-z0-9]+"));
    const QStringList words =
        QFileInfo(path).completeBaseName().toLower().split(kSeparators, Qt::SkipEmptyParts);
    // Where the tags that end the name start.
    qsizetype ending = words.size();
    while (ending > 0 && (projectionTag(words.at(ending - 1)) || stereoTag(words.at(ending - 1))))
        --ending;
    NameTags tags;
    for (qsizetype i = 0; i < words.size(); ++i) {
        if (const ProjectionTag *t = projectionTag(words.at(i)); t && (t->anywhere || i >= ending)) {
            const Layout found{t->projection, Stereo::Mono, t->fov};
            if (tags.projection && *tags.projection != found)
                tags.conflict = true;
            tags.projection = found;
        }
        if (const StereoTag *t = stereoTag(words.at(i))) {
            if (tags.stereo && *tags.stereo != t->stereo)
                tags.stereoConflict = true;
            tags.stereo = t->stereo;
        }
    }
    return tags;
}

// The stereo whose eye fits `layout`'s projection best in `frame`, and by
// how much it misses.
Stereo bestStereo(Layout layout, const QSize &frame, double *miss)
{
    Stereo best = Stereo::Mono;
    double bestMiss = 1e9;
    for (const Stereo s : {Stereo::Mono, Stereo::SideBySide, Stereo::TopBottom}) {
        layout.stereo = s;
        const double m = shapeMiss(layout, frame);
        if (m < bestMiss - 1e-9) {
            bestMiss = m;
            best = s;
        }
    }
    if (miss)
        *miss = bestMiss;
    return best;
}

QString number(double v)
{
    return QString::number(v, 'f', 3);
}

} // namespace

// ------------------------------------------------- reading the metadata --

Metadata fromSampleEntryBoxes(const QByteArray &boxes)
{
    Metadata meta;
    std::optional<Stereo> stereo;
    QString stereoWhat;
    // Google's stereo box: FullBox, then the mode (0 mono, 1 top-bottom, 2
    // left-right, 3 set by meshes, 4 right-left).
    if (const std::optional<Box> st3d = child(boxes, "st3d"); st3d && st3d->body.size() >= 5) {
        const int mode = int(quint8(st3d->body[4]));
        stereo = mode == 1 ? Stereo::TopBottom : (mode == 2 || mode == 4) ? Stereo::SideBySide : Stereo::Mono;
        stereoWhat = QStringLiteral("st3d %1").arg(mode);
    }
    // Google's spherical video box: "proj" holds the projection.
    if (const std::optional<Box> sv3d = child(boxes, "sv3d")) {
        meta.marked = true;
        Projection projection = Projection::None;
        QString what = QStringLiteral("sv3d");
        if (const std::optional<Box> proj = child(sv3d->body, "proj")) {
            if (const std::optional<Box> equi = child(proj->body, "equi")) {
                projection = equirectFromBody(equi->body);
                what += QStringLiteral(" equi ") + projectionWords(projection);
            } else if (const std::optional<Box> cbmp = child(proj->body, "cbmp")) {
                // Layout 0, the only one defined: 3 x 2 faces.
                if (cbmp->body.size() >= 8 && bigEndian(cbmp->body, 4, 4) == 0)
                    projection = Projection::Cubemap;
                what += QStringLiteral(" cbmp");
            } else if (child(proj->body, "mshp")) {
                what += QStringLiteral(" mshp (a mesh: not shown flat)");
            }
        }
        meta.layout = {projection, stereo.value_or(Stereo::Mono), 0};
        if (!stereoWhat.isEmpty())
            what += QStringLiteral(", ") + stereoWhat;
        meta.what = what;
        if (!meta.layout.isVr())
            meta.layout = Layout();
        return meta;
    }
    // Apple's (visionOS): "vexu" holds the projection ("proj", "prji": its
    // kind) and how the views are packed ("pack", "pkin"); "hfov" the
    // field of view, in thousandths of a degree. A rectilinear projection
    // ("rect", or no "proj" at all: Apple's default) is a flat film, as
    // iPhone spatial video is, its second view in a layer of its own that
    // FFmpeg leaves aside.
    if (const std::optional<Box> vexu = child(boxes, "vexu")) {
        QByteArray kind;
        const std::optional<Box> proj = child(vexu->body, "proj");
        if (proj) {
            if (const std::optional<Box> prji = child(proj->body, "prji"); prji && prji->body.size() >= 8)
                kind = prji->body.mid(4, 4);
        }
        if (kind == "rect" || !proj) {
            meta.flat = true;
            meta.what = proj ? QStringLiteral("vexu rect") : QStringLiteral("vexu, no proj (rectilinear)");
        }
        if (kind != "equi" && kind != "hequ" && kind != "fish" && kind != "prim")
            return meta;
        meta.marked = true;
        Stereo packed = Stereo::Mono;
        if (const std::optional<Box> pack = child(vexu->body, "pack")) {
            if (const std::optional<Box> pkin = child(pack->body, "pkin"); pkin && pkin->body.size() >= 8) {
                const QByteArray how = pkin->body.mid(4, 4);
                packed = how == "side" ? Stereo::SideBySide : how == "over" ? Stereo::TopBottom : Stereo::Mono;
            }
        }
        double fov = 180;
        std::optional<Box> hfov = child(vexu->body, "hfov");
        if (!hfov)
            hfov = child(boxes, "hfov");
        if (hfov && hfov->body.size() >= 4) {
            const double degrees = double(bigEndian(hfov->body, 0, 4)) / 1000.0;
            if (degrees >= 90 && degrees <= 360)
                fov = degrees;
        }
        const Projection projection = kind == "equi"   ? Projection::Equirect
                                      : kind == "hequ" ? Projection::HalfEquirect
                                      : kind == "fish" ? Projection::Fisheye
                                                       : Projection::None;   // "prim": its lens needs its own model
        meta.layout = projection == Projection::None
                          ? Layout()
                          : Layout{projection, packed, projection == Projection::Fisheye ? fov : 0};
        meta.what = QStringLiteral("vexu %1%2").arg(QString::fromLatin1(kind),
                                                     packed == Stereo::SideBySide  ? QStringLiteral(" side")
                                                     : packed == Stereo::TopBottom ? QStringLiteral(" over")
                                                                                   : QString());
        return meta;
    }
    return meta;
}

QByteArray sphericalUuid()
{
    return QByteArray::fromHex("ffcc8263f8554a938814587a02521fdd");
}

Metadata fromSphericalXml(const QByteArray &xml)
{
    Metadata meta;
    const QString text = QString::fromUtf8(xml);
    const auto tag = [&](const char *name) {
        const QRegularExpression re(QStringLiteral("<GSpherical:%1>\\s*([^<]*?)\\s*</GSpherical:%1>")
                                        .arg(QLatin1String(name)),
                                    QRegularExpression::CaseInsensitiveOption);
        return re.match(text).captured(1);
    };
    if (tag("Spherical").compare(QLatin1String("true"), Qt::CaseInsensitive) != 0)
        return meta;
    meta.marked = true;
    const QString projectionType = tag("ProjectionType");
    if (!projectionType.isEmpty() && projectionType.compare(QLatin1String("equirectangular"), Qt::CaseInsensitive) != 0) {
        meta.what = QStringLiteral("spherical v1 %1 (not shown flat)").arg(projectionType);
        return meta;
    }
    // A part of the panorama, if it says so: VR180 is half of its width.
    Projection projection = Projection::Equirect;
    const double cropW = tag("CroppedAreaImageWidthPixels").toDouble(), fullW = tag("FullPanoWidthPixels").toDouble();
    const double cropH = tag("CroppedAreaImageHeightPixels").toDouble(), fullH = tag("FullPanoHeightPixels").toDouble();
    if (cropW > 0 && fullW > 0 && cropH > 0 && fullH > 0) {
        const double left = tag("CroppedAreaLeftPixels").toDouble() / fullW;
        const double top = tag("CroppedAreaTopPixels").toDouble() / fullH;
        projection = equirectBounds(top, 1.0 - top - cropH / fullH, left, 1.0 - left - cropW / fullW);
    }
    const QString mode = tag("StereoMode").toLower();
    const Stereo stereo = mode == QLatin1String("left-right")   ? Stereo::SideBySide
                          : mode == QLatin1String("top-bottom") ? Stereo::TopBottom
                                                                : Stereo::Mono;
    meta.layout = projection == Projection::None ? Layout() : Layout{projection, stereo, 0};
    meta.what = QStringLiteral("spherical v1 %1%2").arg(projectionWords(projection), mode.isEmpty() ? QString() : QStringLiteral(" ") + mode);
    return meta;
}

Metadata fromMatroska(std::optional<quint64> projectionType, const QByteArray &projectionPrivate,
                      std::optional<quint64> stereoMode)
{
    Metadata meta;
    if (!projectionType)
        return meta;
    if (*projectionType == 0) {
        // Rectangular, said so: a flat film (perhaps flat 3D).
        meta.flat = true;
        meta.what = QStringLiteral("Matroska rectangular");
        return meta;
    }
    meta.marked = true;
    // StereoMode: 1 and 11 side by side (left, right eye first), 2 and 3
    // top-bottom (right, left first); the rest (interleaved, anaglyph,
    // both eyes in one block) hold one eye's view to a frame, or none apart.
    Stereo stereo = Stereo::Mono;
    if (stereoMode && (*stereoMode == 1 || *stereoMode == 11))
        stereo = Stereo::SideBySide;
    else if (stereoMode && (*stereoMode == 2 || *stereoMode == 3))
        stereo = Stereo::TopBottom;
    Projection projection = Projection::None;
    QString what;
    switch (*projectionType) {
    case 1:
        // ProjectionPrivate: the "equi" box's body (version, flags, bounds).
        projection = equirectFromBody(projectionPrivate);
        what = QStringLiteral("equirectangular ") + projectionWords(projection);
        break;
    case 2:
        // The "cbmp" box's body: version, flags, layout (0: 3 x 2), padding.
        if (projectionPrivate.size() < 8 || bigEndian(projectionPrivate, 4, 4) == 0)
            projection = Projection::Cubemap;
        what = QStringLiteral("cubemap");
        break;
    case 3: what = QStringLiteral("mesh (not shown flat)"); break;
    default: what = QStringLiteral("projection %1 (not shown flat)").arg(*projectionType); break;
    }
    meta.layout = projection == Projection::None ? Layout() : Layout{projection, stereo, 0};
    meta.what = QStringLiteral("Matroska %1%2").arg(what, stereoMode ? QStringLiteral(", StereoMode %1").arg(*stereoMode) : QString());
    return meta;
}

// ------------------------------------------------------------- deciding --

Layout fromFileName(const QString &path, const QSize &frame)
{
    const NameTags tags = tagsOf(path);
    if (!tags.projection || tags.conflict || frame.width() <= 0 || frame.height() <= 0)
        return {};
    Layout layout = *tags.projection;
    if (tags.stereo && !tags.stereoConflict) {
        layout.stereo = *tags.stereo;
        return shapeMiss(layout, frame) <= kLooseFit ? layout : Layout();
    }
    // A fisheye tag without a stereo tag: two lenses side by side, as the
    // players read it (and as Canon's dual fisheye films), if its shape
    // fits that.
    if (layout.projection == Projection::Fisheye) {
        layout.stereo = Stereo::SideBySide;
        if (shapeMiss(layout, frame) <= kLooseFit)
            return layout;
    }
    double miss = 0;
    layout.stereo = bestStereo(layout, frame, &miss);
    return miss <= kCloseFit ? layout : Layout();
}

Layout decide(const Metadata &metadata, const QString &path, const QSize &frame)
{
    if (metadata.marked && metadata.layout.isVr())
        return metadata.layout;
    if (metadata.flat)
        return {};   // said to be flat: its name's tags are words of its title
    return fromFileName(path, frame);
}

Layout forFlatView(const QString &path, const QSize &frame)
{
    if (frame.width() <= 0 || frame.height() <= 0)
        return {};
    const NameTags tags = tagsOf(path);
    if (tags.projection && !tags.conflict) {
        Layout layout = *tags.projection;
        if (tags.stereo && !tags.stereoConflict)
            layout.stereo = *tags.stereo;
        else
            layout.stereo = bestStereo(layout, frame, nullptr);
        return layout;
    }
    // By its shape alone: the layout of these four whose frame it is
    // nearest to.
    static const Layout kGuesses[] = {
        {Projection::HalfEquirect, Stereo::SideBySide, 0},   // 2:1
        {Projection::Equirect, Stereo::TopBottom, 0},        // 1:1
        {Projection::HalfEquirect, Stereo::TopBottom, 0},    // 1:2
        {Projection::Equirect, Stereo::SideBySide, 0},       // 4:1
    };
    Layout best;
    double bestMiss = 1e9;
    for (const Layout &l : kGuesses) {
        const double m = shapeMiss(l, frame);
        if (m < bestMiss) {
            bestMiss = m;
            best = l;
        }
    }
    return best;
}

// --------------------------------------------------------- showing it --

QSize flatSize(const Layout &layout, const QSize &frame)
{
    const QSize eye = eyeOf(frame, layout.stereo);
    if (!layout.isVr() || eye.width() <= 0 || eye.height() <= 0)
        return {};
    // Pixels per radian of view in the middle of the eye's picture.
    const double w = eye.width(), h = eye.height();
    double density = 0;
    switch (layout.projection) {
    case Projection::Equirect: density = std::max(w / (2 * M_PI), h / M_PI); break;
    case Projection::HalfEquirect: density = std::max(w, h) / M_PI; break;
    case Projection::Fisheye: density = std::max(w, h) / (layout.fov * M_PI / 180.0); break;
    // A face, a third of the eye across, spans 90 degrees: on a cube face
    // half its width is one radian's tangent in the middle; even in angle,
    // 90 degrees are its width.
    case Projection::Cubemap: density = w / 3 / 2; break;
    case Projection::EquiAngularCubemap: density = w / 3 / (M_PI / 2); break;
    case Projection::None: break;
    }
    // A view kAcrossDegrees wide is 2 tan(half of it) radians' tangents
    // across, its height in the screen's shape: whole even numbers, as
    // the colour is stored at half size.
    double across = 2 * density * std::tan(kAcrossDegrees / 2 * M_PI / 180.0);
    across = std::min(across, double(kMaxWidth));
    const int width = std::max(2, 2 * int(std::lround(across / 2)));
    const int height = std::max(2, 2 * int(std::lround(double(width) * kShapeH / kShapeW / 2)));
    return QSize(width, height);
}

namespace {

// The view's half height in degrees: the tangent per pixel the same as
// across, in the screen's shape.
double halfDown()
{
    return std::atan(std::tan(kAcrossDegrees / 2 * M_PI / 180.0) * kShapeH / kShapeW) * 180.0 / M_PI;
}

// `graph` (graphFor()'s) with v360's direction `look`: none written for
// straight ahead, as v360 looks by default.
QString withLook(QString graph, const Look &look)
{
    static const QRegularExpression kTurn(QStringLiteral(":(yaw|pitch)=[-0-9.]+"));
    graph.remove(kTurn);
    if (look == Look())
        return graph;
    // At the end of v360's options: before the next filter, if any.
    qsizetype end = graph.indexOf(QLatin1Char(','));
    if (end < 0)
        end = graph.size();
    graph.insert(end, QStringLiteral(":yaw=%1:pitch=%2").arg(number(look.yaw), number(look.pitch)));
    return graph;
}

} // namespace

Look turned(const Layout &layout, const Look &look, double right, double up)
{
    if (!layout.isVr())
        return look;
    // How far the picture goes from straight ahead, each way, in degrees:
    // across and up and down; a whole sphere all round.
    double side = 0, top = 0;
    bool round = false;
    switch (layout.projection) {
    case Projection::Equirect:
    case Projection::Cubemap:
    case Projection::EquiAngularCubemap: round = true; break;
    case Projection::HalfEquirect: side = top = 90; break;
    case Projection::Fisheye: side = top = layout.fov / 2; break;
    case Projection::None: break;
    }
    Look to = look;
    if (round) {
        // Back in -180..180, where 360 more is the same way.
        to.yaw = std::remainder(look.yaw + right, 360.0);
        if (to.yaw <= -180)
            to.yaw += 360;
        // Straight up is as far as up goes.
        to.pitch = std::clamp(look.pitch + up, -90.0, 90.0);
    } else {
        // The view's middle stops where its edge meets the picture's.
        const double sideways = std::max(0.0, side - kAcrossDegrees / 2);
        const double upDown = std::max(0.0, top - halfDown());
        to.yaw = std::clamp(look.yaw + right, -sideways, sideways);
        to.pitch = std::clamp(look.pitch + up, -upDown, upDown);
    }
    // Not -0, which v360 would be told as such.
    to.yaw += 0.0;
    to.pitch += 0.0;
    return to;
}

QString graphFor(const Layout &layout, const QSize &frame, const Look &look)
{
    const QSize size = flatSize(layout, frame);
    if (!size.isValid())
        return {};
    QString input;
    switch (layout.projection) {
    case Projection::Equirect: input = QStringLiteral("equirect"); break;
    case Projection::HalfEquirect: input = QStringLiteral("hequirect"); break;
    case Projection::Fisheye:
        input = QStringLiteral("fisheye:ih_fov=%1:iv_fov=%1").arg(number(layout.fov));
        break;
    case Projection::Cubemap: input = QStringLiteral("c3x2"); break;
    case Projection::EquiAngularCubemap: input = QStringLiteral("eac"); break;
    case Projection::None: return {};
    }
    const QString stereo = layout.stereo == Stereo::SideBySide  ? QStringLiteral("sbs")
                           : layout.stereo == Stereo::TopBottom ? QStringLiteral("tb")
                                                                : QStringLiteral("2d");
    // The height's angle for the view's shape: the same tangent per pixel
    // as across.
    const double across = kAcrossDegrees;
    const double down = 2 * std::atan(std::tan(across / 2 * M_PI / 180.0) * size.height() / size.width()) * 180.0 / M_PI;
    // setsar: square pixels, whatever the file's were (the view is drawn
    // square).
    return withLook(QStringLiteral("v360=input=%1:output=flat:in_stereo=%2:out_stereo=2d:h_fov=%3:v_fov=%4:"
                                   "w=%5:h=%6:interp=spline16,setsar=1")
                        .arg(input, stereo, number(across), number(down))
                        .arg(size.width())
                        .arg(size.height()),
                    look);
}

QString filterFor(const Layout &layout, const QSize &frame, const Look &look)
{
    const QString graph = graphFor(layout, frame, look);
    // [...] keeps the colons and commas inside for FFmpeg.
    return graph.isEmpty() ? QString() : QStringLiteral("@%1:lavfi=[%2]").arg(QLatin1String(kFilterLabel), graph);
}

QVariantMap filterEntryFor(const Layout &layout, const QSize &frame, const Look &look)
{
    const QString graph = graphFor(layout, frame, look);
    if (graph.isEmpty())
        return {};
    return {{QStringLiteral("name"), QStringLiteral("lavfi")},
            {QStringLiteral("label"), QLatin1String(kFilterLabel)},
            {QStringLiteral("params"), QVariantMap{{QStringLiteral("graph"), graph}}}};
}

QVariantMap entryLooking(const QVariantMap &entry, const Look &look)
{
    QVariantMap turned = entry;
    QVariantMap params = entry.value(QStringLiteral("params")).toMap();
    const QString graph = params.value(QStringLiteral("graph")).toString();
    if (graph.isEmpty())
        return entry;
    params.insert(QStringLiteral("graph"), withLook(graph, look));
    turned.insert(QStringLiteral("params"), params);
    return turned;
}

bool isFlatViewEntry(const QVariant &entry)
{
    return entry.toMap().value(QStringLiteral("label")).toString() == QLatin1String(kFilterLabel);
}

Layout layoutOfFilters(const QVariantList &filters)
{
    for (const QVariant &entry : filters) {
        if (!isFlatViewEntry(entry))
            continue;
        const QString graph =
            entry.toMap().value(QStringLiteral("params")).toMap().value(QStringLiteral("graph")).toString();
        const auto option = [&](const char *name) {
            const QRegularExpression re(QStringLiteral("[=:]%1=([A-Za-z0-9.]+)").arg(QLatin1String(name)));
            return re.match(graph).captured(1);
        };
        static const QRegularExpression kInput(QStringLiteral("v360=input=([a-z0-9]+)"));
        const QString input = kInput.match(graph).captured(1);
        Layout layout;
        if (input == QLatin1String("equirect"))
            layout.projection = Projection::Equirect;
        else if (input == QLatin1String("hequirect"))
            layout.projection = Projection::HalfEquirect;
        else if (input == QLatin1String("fisheye"))
            layout.projection = Projection::Fisheye;
        else if (input == QLatin1String("c3x2"))
            layout.projection = Projection::Cubemap;
        else if (input == QLatin1String("eac"))
            layout.projection = Projection::EquiAngularCubemap;
        else
            return {};
        const QString stereo = option("in_stereo");
        layout.stereo = stereo == QLatin1String("sbs")  ? Stereo::SideBySide
                        : stereo == QLatin1String("tb") ? Stereo::TopBottom
                                                        : Stereo::Mono;
        if (layout.projection == Projection::Fisheye)
            layout.fov = option("ih_fov").toDouble();
        return layout;
    }
    return {};
}

Look lookOfFilters(const QVariantList &filters)
{
    for (const QVariant &entry : filters) {
        if (!isFlatViewEntry(entry))
            continue;
        const QString graph =
            entry.toMap().value(QStringLiteral("params")).toMap().value(QStringLiteral("graph")).toString();
        static const QRegularExpression kYaw(QStringLiteral(":yaw=([-0-9.]+)"));
        static const QRegularExpression kPitch(QStringLiteral(":pitch=([-0-9.]+)"));
        return {kYaw.match(graph).captured(1).toDouble(), kPitch.match(graph).captured(1).toDouble()};
    }
    return {};
}

QString videoCropFor(const Layout &layout, const QSize &frame)
{
    const QSize size = flatSize(layout, frame);
    return size.isValid() ? QStringLiteral("%1x%2+0+0").arg(size.width()).arg(size.height()) : QString();
}

QString videoCropForFilters(const QVariantList &filters)
{
    static const QRegularExpression kSize(QStringLiteral(":w=(\\d+):h=(\\d+)"));
    for (const QVariant &entry : filters) {
        if (!isFlatViewEntry(entry))
            continue;
        const QString graph =
            entry.toMap().value(QStringLiteral("params")).toMap().value(QStringLiteral("graph")).toString();
        const QRegularExpressionMatch m = kSize.match(graph);
        return m.hasMatch() ? QStringLiteral("%1x%2+0+0").arg(m.captured(1), m.captured(2)) : QString();
    }
    return {};
}

QString describe(const Layout &layout)
{
    if (!layout.isVr())
        return QStringLiteral("not VR");
    QString words = projectionWords(layout.projection);
    if (layout.projection == Projection::Fisheye)
        words += QStringLiteral(" %1").arg(layout.fov);
    switch (layout.stereo) {
    case Stereo::SideBySide: return words + QStringLiteral(" side by side");
    case Stereo::TopBottom: return words + QStringLiteral(" top-bottom");
    case Stereo::Mono: break;
    }
    return words + QStringLiteral(" mono");
}

QString describe(const Look &look)
{
    const auto degrees = [](double v, const char *plus, const char *minus) {
        return QStringLiteral("%1%2 %3")
            .arg(std::lround(std::abs(v)))
            .arg(QChar(0x00B0))
            .arg(QLatin1String(v > 0 ? plus : minus));
    };
    QStringList parts;
    if (std::lround(look.yaw) != 0)
        parts += degrees(look.yaw, "right", "left");
    if (std::lround(look.pitch) != 0)
        parts += degrees(look.pitch, "up", "down");
    return parts.isEmpty() ? QStringLiteral("straight ahead") : parts.join(QStringLiteral(", "));
}

} // namespace vrview
