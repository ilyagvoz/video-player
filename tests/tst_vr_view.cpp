// VR videos shown as one flat picture (src/player/VrView.h, docs/vr.md):
// which files are VR and how they are laid out, from their containers
// (read with the crop: ContainerCrop.h) and their names; the flat view's
// size and its filter for mpv. No display or libmpv: tst_player plays the
// sample clips headless and looks at the pictures.

#include "player/ContainerCrop.h"
#include "player/VrFinder.h"
#include "player/VrMesh.h"
#include "player/VrShader.h"
#include "player/VrView.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTest>

#include <array>
#include <cmath>
#include <cstring>
#include <functional>

using namespace vrview;

Q_DECLARE_METATYPE(vrview::Layout)
Q_DECLARE_METATYPE(vrview::Look)

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QByteArray be32(quint32 v)
{
    QByteArray b(4, '\0');
    for (int i = 0; i < 4; ++i)
        b[i] = char(v >> (24 - 8 * i));
    return b;
}

QByteArray box(const char *type, const QByteArray &body)
{
    return be32(quint32(8 + body.size())) + QByteArray(type, 4) + body;
}

QByteArray fullBox(const char *type, const QByteArray &body)
{
    return box(type, be32(0) + body);
}

QByteArray st3d(int mode)
{
    return fullBox("st3d", QByteArray(1, char(mode)));
}

/// Google's "sv3d" with an equirectangular projection cut by `bounds`
/// (top, bottom, left, right, as fractions), or `projection`'s box.
QByteArray sv3d(const QByteArray &projection)
{
    return box("sv3d", fullBox("svhd", QByteArray("test\0", 5))
                           + box("proj", fullBox("prhd", QByteArray(12, '\0')) + projection));
}

QByteArray equi(double top, double bottom, double left, double right)
{
    const auto fixed = [](double v) { return be32(quint32(qRound64(v * 4294967296.0))); };
    return fullBox("equi", fixed(top) + fixed(bottom) + fixed(left) + fixed(right));
}

/// Apple's "vexu": projection `kind` ("equi", "hequ", "fish", "prim",
/// "rect"), packed `how` ("side", "over"; none if empty), and a field of
/// view (in thousandths of a degree; none if 0).
QByteArray vexu(const char *kind, const char *how, quint32 hfov = 0)
{
    QByteArray body = box("proj", fullBox("prji", QByteArray(kind, 4)));
    if (how[0])
        body += box("pack", fullBox("pkin", QByteArray(how, 4)));
    if (hfov)
        body += box("hfov", be32(hfov));
    return box("vexu", body);
}

/// Apple's "vexu" with no projection: rectilinear, as iPhone spatial
/// video has it (both eyes).
QByteArray vexuWithoutProjection()
{
    return box("vexu", box("eyes", fullBox("stri", QByteArray(1, '\3'))));
}

QByteArray avcC()
{
    return box("avcC", QByteArray(8, '\1'));
}

/// An MP4 with one video track of `w`x`h`, its sample entry holding
/// `entryBoxes` and its track box `trackBoxes` too.
QByteArray mp4(int w, int h, const QByteArray &entryBoxes, const QByteArray &trackBoxes = {})
{
    QByteArray fields(78, '\0');
    fields[7] = 1;   // data reference index
    fields[24] = char(w >> 8);
    fields[25] = char(w);
    fields[26] = char(h >> 8);
    fields[27] = char(h);
    const QByteArray stsd = box("stsd", be32(0) + be32(1) + box("avc1", fields + entryBoxes));
    const QByteArray hdlr = box("hdlr", be32(0) + be32(0) + QByteArray("vide", 4) + QByteArray(12, '\0'));
    const QByteArray mdia = box("mdia", hdlr + box("minf", box("stbl", stsd)));
    const QByteArray trak = box("trak", box("tkhd", QByteArray(84, '\0')) + mdia + trackBoxes);
    return box("ftyp", QByteArray("isom\0\0\0\0isom", 12)) + box("moov", box("mvhd", QByteArray(100, '\0')) + trak);
}

containercrop::Header mp4Header(QByteArray bytes)
{
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return containercrop::readMp4Header(buffer);
}

/// Google's first form of spherical video: its XML, equirectangular,
/// with `extra` elements.
QByteArray sphericalXml(const QString &extra = QString())
{
    return QStringLiteral("<?xml version=\"1.0\"?><rdf:SphericalVideo "
                          "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\" "
                          "xmlns:GSpherical=\"http://ns.google.com/videos/1.0/spherical/\">"
                          "<GSpherical:Spherical>true</GSpherical:Spherical>"
                          "<GSpherical:Stitched>true</GSpherical:Stitched>"
                          "<GSpherical:ProjectionType>equirectangular</GSpherical:ProjectionType>%1"
                          "</rdf:SphericalVideo>")
        .arg(extra)
        .toUtf8();
}

/// Where a mesh puts the place (u, v) of its picture (0 to 1, from the left
/// and from the bottom): right, up and behind.
using Surface = std::function<std::array<double, 3>(double u, double v)>;

/// A picture even in angle both ways, `across` degrees by `down`.
Surface sphere(double across, double down = 180)
{
    return [=](double u, double v) -> std::array<double, 3> {
        const double yaw = (u - 0.5) * across * M_PI / 180, pitch = (v - 0.5) * down * M_PI / 180;
        return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
    };
}

/// YouTube's cube map: left, front and right above, and below, behind and
/// above on their side. `even`: in angle; else as a plain cube is.
std::array<double, 3> cube(double u, double v, bool even)
{
    const int column = std::min(2, int(u * 3)), row = std::min(1, int(v * 2));   // row 0: the lower one
    const auto place = [even](double at) { return even ? std::tan((at - 0.5) * M_PI / 2) : 2 * at - 1; };
    const double a = place(u * 3 - column), b = place(v * 2 - row);
    switch (row * 3 + column) {
    case 0: return {b, -1, a};
    case 1: return {b, a, 1};
    case 2: return {b, 1, -a};
    case 3: return {-1, b, -a};
    case 4: return {a, b, -1};
    default: return {1, b, a};
    }
}

/// The body of a "mshp" box (Google's Spherical Video V2, "Mesh Projection"):
/// `surface` by a grid of points, inside of each of its picture's sixths and
/// `inset` from their edges. Packed as qCompress() does at `level` (0: stored
/// blocks, else whichever codes are shorter), or not at all (-2).
QByteArray meshBody(const Surface &surface, int level = -1, double inset = 0.0005, int steps = 6)
{
    std::vector<float> numbers{0};
    std::vector<int> fields;
    for (int row = 0; row < 6; ++row) {
        for (int column = 0; column < 6; ++column) {
            for (int i = 0; i < steps * steps; ++i) {
                const auto at = [&](int cell, int step) { return (cell + inset * 6 + (1 - inset * 12) * step / (steps - 1)) / 6; };
                const double u = at(column, i % steps), v = at(row, i / steps);
                const std::array<double, 3> way = surface(u, v);
                for (const double value : {way[0], way[1], way[2], u, v}) {
                    fields.push_back(int(numbers.size()));
                    numbers.push_back(float(value));
                }
            }
        }
    }
    QByteArray mesh = be32(quint32(numbers.size()));
    for (const float number : numbers) {
        quint32 bits;
        std::memcpy(&bits, &number, 4);
        mesh += be32(bits);
    }
    mesh += be32(quint32(fields.size() / 5));
    int width = 1, bit = 0;
    while ((size_t(1) << width) < 2 * numbers.size())
        ++width;
    std::array<int, 5> before{};
    for (size_t i = 0; i < fields.size(); ++i) {
        const int step = fields[i] - before[i % 5];
        before[i % 5] = fields[i];
        const quint32 stored = step < 0 ? quint32(-step) * 2 - 1 : quint32(step) * 2;
        for (int b = width - 1; b >= 0; --b, ++bit) {
            if (bit % 8 == 0)
                mesh.append('\0');
            mesh.back() = char(quint8(mesh.back()) | (stored >> b & 1) << (7 - bit % 8));
        }
    }
    const QByteArray boxes = box("mesh", mesh + be32(0));   // no lists of how they join up
    if (level == -2)
        return be32(0) + be32(0) + "raw " + boxes;
    // zlib's own: its length, two bytes of a header, and a checksum at the end.
    const QByteArray packed = qCompress(boxes, level);
    return be32(0) + be32(0) + "dfl8" + packed.mid(6, packed.size() - 10);
}

const Layout kVr180Sbs{Projection::HalfEquirect, Stereo::SideBySide, 0};
const Layout kVr180Tb{Projection::HalfEquirect, Stereo::TopBottom, 0};
const Layout k360Mono{Projection::Equirect, Stereo::Mono, 0};
const Layout k360Tb{Projection::Equirect, Stereo::TopBottom, 0};
const Layout k360Sbs{Projection::Equirect, Stereo::SideBySide, 0};

} // namespace

class TestVrView : public QObject
{
    Q_OBJECT

private slots:
    // ------------------------------------------------------------- names --

    // A name's tags make a file VR only where the frame's shape fits them:
    // a projection tag is needed, a bare number only among the tags that
    // end the name, "fisheye" alone only with a tag for two eyes, and
    // without a stereo tag the shape must fit closely; a bare number alone
    // counts only in exactly the shape, at a VR film's size.
    void fromFileName_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        QTest::newRow("VR180 side by side") << "trip_180_LR.mp4" << QSize(5760, 2880) << kVr180Sbs;
        QTest::newRow("upper case, dots") << "Trip.180.SBS.mp4" << QSize(5760, 2880) << kVr180Sbs;
        QTest::newRow("squeezed into 3840x2160") << "trip_180_LR.mp4" << QSize(3840, 2160) << kVr180Sbs;
        QTest::newRow("VR180 top-bottom") << "trip_180_TB.mp4" << QSize(2880, 5760) << kVr180Tb;
        QTest::newRow("360, its shape for mono") << "walk_360.mp4" << QSize(3840, 1920) << k360Mono;
        QTest::newRow("360 top-bottom by its shape") << "walk 360.mkv" << QSize(3840, 3840) << k360Tb;
        QTest::newRow("360 top-bottom tag") << "walk_360_TB.mp4" << QSize(4096, 4096) << k360Tb;
        QTest::newRow("180 without stereo tag, 2:1") << "trip_180.mp4" << QSize(4096, 2048) << kVr180Sbs;
        QTest::newRow("vr180 anywhere") << "VR180 trip to the sea.mp4" << QSize(4096, 2048) << kVr180Sbs;
        QTest::newRow("MKX200 alone: two lenses side by side")
            << "lens_MKX200.mp4" << QSize(4096, 2048) << Layout{Projection::Fisheye, Stereo::SideBySide, 200};
        QTest::newRow("fisheye190") << "lens.fisheye190.sbs.mkv" << QSize(4096, 2048)
                                    << Layout{Projection::Fisheye, Stereo::SideBySide, 190};
        QTest::newRow("RF52 (Canon dual fisheye)") << "canon_RF52.mp4" << QSize(8192, 4096)
                                                    << Layout{Projection::Fisheye, Stereo::SideBySide, 190};
        // Canon's own frames: eyes 0.95:1, within the close fit.
        QTest::newRow("RF52 at 8192x4320") << "canon_RF52.mp4" << QSize(8192, 4320)
                                           << Layout{Projection::Fisheye, Stereo::SideBySide, 190};
        QTest::newRow("RF52 at 4096x2160") << "canon_RF52.mp4" << QSize(4096, 2160)
                                           << Layout{Projection::Fisheye, Stereo::SideBySide, 190};
        QTest::newRow("fisheye with a tag for two eyes") << "clip_fisheye_LR.mp4" << QSize(3840, 1920)
                                                         << Layout{Projection::Fisheye, Stereo::SideBySide, 180};
        QTest::newRow("MKX200 squeezed into 16:9, with its stereo tag")
            << "lens_MKX200_SBS.mp4" << QSize(3840, 2160) << Layout{Projection::Fisheye, Stereo::SideBySide, 200};
        QTest::newRow("EAC") << "yt_360_EAC.mp4" << QSize(3072, 2048) << Layout{};   // two projections named
        QTest::newRow("EAC alone") << "yt_EAC.mp4" << QSize(3072, 2048)
                                   << Layout{Projection::EquiAngularCubemap, Stereo::Mono, 0};
        QTest::newRow("mono360 anywhere") << "site_mono360_5.7K.mp4" << QSize(5760, 2880) << k360Mono;
        // Not VR.
        QTest::newRow("360 before other words: V's to say") << "Title_360_4K.mp4" << QSize(3840, 1920) << Layout{};
        QTest::newRow("no tag") << "holiday.mp4" << QSize(3840, 1920) << Layout{};
        QTest::newRow("stereo tag alone: flat 3D") << "film_LR.mp4" << QSize(3840, 1080) << Layout{};
        QTest::newRow("180 on a 16:9 film") << "match_180.mp4" << QSize(1920, 1080) << Layout{};
        QTest::newRow("360 on a 16:9 film") << "walk_360.mp4" << QSize(1920, 1080) << Layout{};
        QTest::newRow("360 on a 2.39:1 film") << "walk_360.mp4" << QSize(1920, 804) << Layout{};
        QTest::newRow("number in the title") << "The.360.Show.S01E01.2160p.mkv" << QSize(3840, 1920) << Layout{};
        QTest::newRow("number in a title, words after") << "Top 180 Moments.mp4" << QSize(4096, 2048) << Layout{};
        QTest::newRow("a number inside a word") << "VID_20231225_180512.mp4" << QSize(4096, 2048) << Layout{};
        QTest::newRow("stereo tag the shape doesn't fit") << "trip_180_TB.mp4" << QSize(5760, 2880) << Layout{};
        QTest::newRow("two projections") << "trip_180_360.mp4" << QSize(4096, 2048) << Layout{};
        // "fisheye" alone: an action camera's, a dashcam's, a doorbell's.
        QTest::newRow("fisheye alone, 16:9") << "GoPro_fisheye.mp4" << QSize(1920, 1080) << Layout{};
        QTest::newRow("fisheye alone, square") << "front_door_fisheye.mp4" << QSize(1536, 1536) << Layout{};
        QTest::newRow("fisheye, mono tag") << "front_door_fisheye_mono.mp4" << QSize(1536, 1536) << Layout{};
        // A lens's tag without a stereo tag: 16:9 fits no stereo closely.
        QTest::newRow("f180 on a 16:9 film") << "f180.mp4" << QSize(1920, 1080) << Layout{};
        QTest::newRow("MKX200 alone, 16:9") << "lens_MKX200.mp4" << QSize(3840, 2160) << Layout{};
        QTest::newRow("no frame") << "trip_180_LR.mp4" << QSize() << Layout{};
        // A bare number and nothing else for VR: an ordinary film's title or
        // quality, in the shapes near a VR film's.
        QTest::newRow("2:1 series in 1080p") << "Skate 360.mkv" << QSize(1920, 960) << Layout{};
        QTest::newRow("2:1 series in 720p") << "Turn.180.mp4" << QSize(1280, 640) << Layout{};
        QTest::newRow("2:1 on YouTube in 1440p") << "Skate 360.webm" << QSize(2560, 1280) << Layout{};
        QTest::newRow("360 for the quality") << "video_360.ts" << QSize(720, 360) << Layout{};
        QTest::newRow("Super Video CD") << "One Piece - 360.mpg" << QSize(480, 480) << Layout{};
        QTest::newRow("2:1 phone") << "Turn 180.mp4" << QSize(2160, 1080) << Layout{};
        QTest::newRow("2:1 phone, its sharpest screen") << "Turn 180.mp4" << QSize(2880, 1440) << Layout{};
        QTest::newRow("the same upright") << "Turn 180.mp4" << QSize(1440, 2880) << Layout{};
        QTest::newRow("IMAX in 1080p") << "Skate 360.mkv" << QSize(1920, 1012) << Layout{};
        QTest::newRow("IMAX in 4K") << "Skate 360.mkv" << QSize(3840, 2024) << Layout{};
        QTest::newRow("cinema 4K, drones") << "Turn 180.mov" << QSize(4096, 2160) << Layout{};
        QTest::newRow("drone in 5.1K") << "Skate 360.mp4" << QSize(5120, 2700) << Layout{};
        QTest::newRow("cinema camera in 8K") << "Skate 360.mov" << QSize(8192, 4320) << Layout{};
        QTest::newRow("square, for a phone") << "Skate 360.mp4" << QSize(1080, 1080) << Layout{};
        QTest::newRow("square 4K") << "Skate 360.mp4" << QSize(2160, 2160) << Layout{};
        // The same number at the sizes VR cameras write, or with a word for
        // VR beside it at any size.
        QTest::newRow("360 camera in 3K") << "trip_360.mp4" << QSize(3008, 1504) << k360Mono;
        QTest::newRow("360 camera, a few lines more") << "trip_360.mp4" << QSize(3000, 1504) << k360Mono;
        QTest::newRow("360 camera in 5.7K") << "Trip 360.mp4" << QSize(5760, 2880) << k360Mono;
        QTest::newRow("180 camera in 4K") << "trip_180.mp4" << QSize(3840, 1920) << kVr180Sbs;
        QTest::newRow("small, one eye said") << "trip_360_mono.mp4" << QSize(1920, 960) << k360Mono;
        QTest::newRow("small, two eyes said") << "trip_180_LR.mp4" << QSize(1920, 960) << kVr180Sbs;
        QTest::newRow("small, VR said") << "VR Trip 360.mp4" << QSize(1920, 960) << k360Mono;
        QTest::newRow("small, VR said before the number") << "trip_VR_180.mp4" << QSize(2560, 1280) << kVr180Sbs;
        QTest::newRow("small, as Plex names it") << "Trip - Proj-360.mp4" << QSize(1920, 960) << k360Mono;
        QTest::newRow("small, VR180 in one word") << "trip_vr180.mp4" << QSize(1920, 960) << kVr180Sbs;
    }

    void fromFileName()
    {
        QFETCH(QString, name);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        const Layout found = vrview::fromFileName(QStringLiteral("/videos/") + name, frame);
        QVERIFY2(found == layout, qPrintable(describe(found)));
    }

    // The V key on a file that isn't VR as it opened: its name's
    // projection, else a guess from the shape alone.
    void forFlatView_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        QTest::newRow("2:1: VR180 side by side") << "a.mp4" << QSize(4096, 2048) << kVr180Sbs;
        QTest::newRow("16:9: VR180 side by side, squeezed") << "a.mp4" << QSize(3840, 2160) << kVr180Sbs;
        QTest::newRow("1:1: 360 top-bottom") << "a.mp4" << QSize(4096, 4096) << k360Tb;
        QTest::newRow("1:2: VR180 top-bottom") << "a.mp4" << QSize(2048, 4096) << kVr180Tb;
        QTest::newRow("4:1: 360 side by side") << "a.mp4" << QSize(8192, 2048) << k360Sbs;
        QTest::newRow("named 360, 2:1: mono") << "walk_360.mp4" << QSize(4096, 2048) << k360Mono;
        // A number anywhere in it counts now: the viewer says it is VR.
        QTest::newRow("360 before other words") << "Title 360 VR 4K.mp4" << QSize(4096, 2048) << k360Mono;
        QTest::newRow("360 before a copy's number") << "Title_360 (1).mp4" << QSize(4096, 2048) << k360Mono;
        QTest::newRow("360 before other words, two eyes") << "Title_360_TB_4K.mp4" << QSize(4096, 4096) << k360Tb;
        QTest::newRow("180 before other words, one eye") << "Title_180_4K.mp4" << QSize(4096, 4096)
                                                         << Layout{Projection::HalfEquirect, Stereo::Mono, 0};
        QTest::newRow("360 and 180: its shape") << "Title 360 180 4K.mp4" << QSize(4096, 2048) << kVr180Sbs;
        const Layout eac{Projection::EquiAngularCubemap, Stereo::Mono, 0};
        QTest::newRow("360 in 16:9: YouTube's cube map") << "Title 360 [abc123].mp4" << QSize(3840, 2160) << eac;
        QTest::newRow("tagged 360 in 16:9: squeezed") << "Title_360.mp4" << QSize(1920, 1080) << k360Mono;
        QTest::newRow("360 in 16:9, two eyes") << "Title_360_TB.mp4" << QSize(3840, 2160) << k360Tb;
        // YouTube's VR180: eyes of 2:3, 207 degrees across.
        const Layout youTubes{Projection::HalfEquirect, Stereo::SideBySide, kYouTubesAcross};
        const Layout oneEye{Projection::HalfEquirect, Stereo::Mono, kYouTubesAcross};
        QTest::newRow("180 in 4:3: YouTube's VR180") << "Title 180 [abc123].mp4" << QSize(1920, 1440) << youTubes;
        QTest::newRow("tagged 180 LR in 4:3") << "Title_180_LR.mp4" << QSize(3840, 2880) << youTubes;
        QTest::newRow("180 in 2:3: one eye of it") << "Title_180_left.mp4" << QSize(960, 1440) << oneEye;
        QTest::newRow("2:3: one eye of it") << "a.mp4" << QSize(960, 1440) << oneEye;
        QTest::newRow("4:3: 360 top-bottom, squeezed") << "a.mp4" << QSize(1440, 1080) << k360Tb;
        QTest::newRow("no picture") << "a.mp4" << QSize() << Layout{};
    }

    void forFlatView()
    {
        QFETCH(QString, name);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        const Layout found = vrview::forFlatView(QStringLiteral("/videos/") + name, frame);
        QVERIFY2(found == layout, qPrintable(describe(found)));
    }

    // ------------------------------------------------------------ meshes --

    // A mesh that puts a layout the flat view knows into words is read as
    // that; any other is left alone (docs/vr.md, "A mesh").
    void layoutOfMesh_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<Layout>("layout");
        const auto half = [](double fov) { return Layout{Projection::HalfEquirect, Stereo::Mono, fov}; };
        const Layout cubeMap{Projection::EquiAngularCubemap, Stereo::Mono, 0};
        const Layout turnedCube{Projection::TurnedEquiAngularCubemap, Stereo::Mono, 0};
        const Surface upright = [](double u, double v) { return cube(u, v, true); };
        const Surface turned = [](double u, double v) { return cube(v, 1 - u, true); };
        QTest::newRow("YouTube's VR180") << meshBody(sphere(207.479)) << half(207.479);
        QTest::newRow("the same in stored blocks") << meshBody(sphere(207.479), 0) << half(207.479);
        QTest::newRow("the same not packed") << meshBody(sphere(207.479), -2) << half(207.479);
        QTest::newRow("half a sphere") << meshBody(sphere(180)) << half(0);
        QTest::newRow("narrower") << meshBody(sphere(150)) << half(150);
        QTest::newRow("all round") << meshBody(sphere(360)) << k360Mono;
        QTest::newRow("YouTube's cube map") << meshBody(upright) << cubeMap;
        // YouTube leaves out a pixel or two along each face's edges: a
        // hundredth of the face, in a small file.
        const Surface trimmed = [](double u, double v) {
            const auto in = [](double at, int faces) {
                const int face = std::min(faces - 1, int(at * faces));
                return (face + std::clamp((at * faces - face - 0.01) / 0.98, 0.0, 0.9999)) / faces;
            };
            return cube(in(u, 3), in(v, 2), true);
        };
        QTest::newRow("a small one, its edges left out") << meshBody(trimmed) << cubeMap;
        QTest::newRow("turned, as for two eyes") << meshBody(turned) << turnedCube;
        // Blocks with nothing in them before the mesh's own: they unpack to
        // nothing, however many, but each takes time to read.
        const QByteArray whole = meshBody(sphere(207.479)), none("\x00\x00\x00\xff\xff", 5);
        const auto padded = [&](qsizetype size) { return whole.left(12) + none.repeated((size - whole.size()) / 5) + whole.mid(12); };
        QTest::newRow("as large as it may be packed") << padded(vrview::kMostPackedMeshBytes) << half(207.479);
        QTest::newRow("larger, packed") << padded(vrview::kMostPackedMeshBytes + 5) << Layout{};
        // Surfaces that it would show wrong.
        QTest::newRow("too narrow for the view") << meshBody(sphere(100)) << Layout{};
        QTest::newRow("not all the way up") << meshBody(sphere(207.479, 160)) << Layout{};
        QTest::newRow("a plain cube") << meshBody([](double u, double v) { return cube(u, v, false); }) << Layout{};
        QTest::newRow("turned the other way") << meshBody([](double u, double v) { return cube(1 - v, u, true); }) << Layout{};
        QTest::newRow("mirrored") << meshBody([](double u, double v) { return sphere(207.479)(1 - u, v); }) << Layout{};
        QTest::newRow("part of the picture") << meshBody([](double u, double v) { return sphere(207.479)(u, v); }, -1, 0.04) << Layout{};
        QTest::newRow("a lens's, bent") << meshBody([](double u, double v) {
            return sphere(207.479)(u + 0.02 * std::sin(2 * M_PI * u), v);
        }) << Layout{};
        QTest::newRow("no two points apart") << meshBody([](double, double) { return std::array<double, 3>{0, 0, 0}; }) << Layout{};
        QTest::newRow("packed some other way") << QByteArray(8, '\0') + "lzma" + meshBody(sphere(180)).mid(12) << Layout{};
        QTest::newRow("nothing") << QByteArray() << Layout{};
    }
    void layoutOfMesh()
    {
        QFETCH(QByteArray, body);
        QFETCH(Layout, layout);
        Layout found = vrview::layoutOfMesh(body);
        found.fov = std::round(found.fov * 100) / 100;   // as near as its numbers say it
        layout.fov = std::round(layout.fov * 100) / 100;
        QVERIFY2(found == layout, qPrintable(QStringLiteral("%1, %2").arg(describe(found)).arg(found.fov)));
        QVERIFY(!vrview::layoutOfMesh(body.left(body.size() * 2 / 3)).isVr());   // cut short
    }

    // It comes from the file: whatever its numbers say, no more is read than
    // is there, and no more unpacked than kMostMeshBytes. (Damage is only
    // noticed if it reads past its end or crashes; the sanitizers see more.)
    void aDamagedMeshIsSafe()
    {
        QRandomGenerator random(3);
        for (const QByteArray &whole : {meshBody(sphere(180), -2, 0.0005, 2), meshBody(sphere(180), -1, 0.0005, 2)}) {
            for (int i = 0; i < 150; ++i) {
                QByteArray body = whole;
                for (int n = 1 + random.bounded(3); n > 0; --n)
                    body[12 + random.bounded(i % 2 ? 24 : int(body.size()) - 12)] = char(random.bounded(256));
                vrview::layoutOfMesh(body);
            }
            // How many numbers, and how many points: more than there are.
            for (const quint32 count : {0u, 0x7fffffffu, 0xffffffffu, 0x40000000u}) {
                QVERIFY(!vrview::layoutOfMesh(be32(0) + be32(0) + "raw " + box("mesh", be32(count) + QByteArray(64, '\0'))).isVr());
                QVERIFY(!vrview::layoutOfMesh(be32(0) + be32(0) + "raw " + box("mesh", be32(1) + be32(0) + be32(count) + QByteArray(64, '\0'))).isVr());
            }
        }
        const QByteArray bomb = qCompress(QByteArray(2 << 20, 'a'), 9);
        QVERIFY(inflated(bomb.mid(6), 1 << 20).isEmpty());
        QCOMPARE(inflated(bomb.mid(6), 2 << 20), QByteArray(2 << 20, 'a'));
        // In the codes that every reader knows, a "a" as deflate writes it.
        QCOMPARE(inflated(QByteArray::fromHex("4b0400"), 10), QByteArray("a"));
        QVERIFY(inflated(QByteArray::fromHex("4b04"), 10).isEmpty());
        QVERIFY(inflated(QByteArray::fromHex("07"), 10).isEmpty());   // no such kind of block
    }

    // ---------------------------------------------------------- metadata --

    void fromSampleEntryBoxes_data()
    {
        QTest::addColumn<QByteArray>("boxes");
        QTest::addColumn<bool>("marked");
        QTest::addColumn<bool>("flat");
        QTest::addColumn<Layout>("layout");
        QTest::newRow("none") << avcC() << false << false << Layout{};
        QTest::newRow("whole sphere, mono") << avcC() + sv3d(equi(0, 0, 0, 0)) << true << false << k360Mono;
        QTest::newRow("whole sphere, no bounds") << avcC() + sv3d(fullBox("equi", {})) << true << false << k360Mono;
        QTest::newRow("whole sphere, top-bottom") << avcC() + st3d(1) + sv3d(equi(0, 0, 0, 0)) << true << false
                                                  << k360Tb;
        QTest::newRow("VR180 left-right") << avcC() + st3d(2) + sv3d(equi(0, 0, 0.25, 0.25)) << true << false
                                          << kVr180Sbs;
        QTest::newRow("VR180 right-left") << avcC() + sv3d(equi(0, 0, 0.25, 0.25)) + st3d(4) << true << false
                                          << kVr180Sbs;
        // A part of the sphere the flat view doesn't show: marked, no layout.
        QTest::newRow("part of a sphere") << avcC() + st3d(2) + sv3d(equi(0.1, 0.1, 0.25, 0.25)) << true << false
                                          << Layout{};
        QTest::newRow("uneven sides") << avcC() + sv3d(equi(0, 0, 0.1, 0.4)) << true << false << Layout{};
        QTest::newRow("cubemap") << avcC() + sv3d(fullBox("cbmp", be32(0) + be32(0))) << true << false
                                 << Layout{Projection::Cubemap, Stereo::Mono, 0};
        QTest::newRow("mesh") << avcC() + sv3d(box("mshp", QByteArray(16, '\0'))) << true << false << Layout{};
        QTest::newRow("a mesh of half a sphere") << avcC() + sv3d(box("mshp", meshBody(sphere(180)))) + st3d(2) << true << false
                                                 << kVr180Sbs;
        QTest::newRow("YouTube's box for it, wider") << avcC() + st3d(2) + sv3d(box("ytmp", meshBody(sphere(200)))) << true << false
                                                     << Layout{Projection::HalfEquirect, Stereo::SideBySide, 200};
        QTest::newRow("stereo box alone (flat 3D)") << avcC() + st3d(2) << false << false << Layout{};
        QTest::newRow("Apple half sphere side by side") << avcC() + vexu("hequ", "side") << true << false
                                                        << kVr180Sbs;
        QTest::newRow("Apple whole sphere") << avcC() + vexu("equi", "") << true << false << k360Mono;
        QTest::newRow("Apple fisheye, 190 degrees, over-under")
            << avcC() + vexu("fish", "over", 190000) << true << false
            << Layout{Projection::Fisheye, Stereo::TopBottom, 190};
        QTest::newRow("Apple immersive lens: marked, not shown flat") << avcC() + vexu("prim", "side") << true
                                                                      << false << Layout{};
        QTest::newRow("Apple spatial video: flat") << avcC() + vexu("rect", "") << false << true << Layout{};
        QTest::newRow("Apple, no projection: flat") << avcC() + vexuWithoutProjection() << false << true
                                                    << Layout{};
        QTest::newRow("cut short") << avcC() + sv3d(equi(0, 0, 0, 0)).left(30) << false << false << Layout{};
    }

    void fromSampleEntryBoxes()
    {
        QFETCH(QByteArray, boxes);
        QFETCH(bool, marked);
        QFETCH(bool, flat);
        QFETCH(Layout, layout);
        const Metadata meta = vrview::fromSampleEntryBoxes(boxes);
        QCOMPARE(meta.marked, marked);
        QCOMPARE(meta.flat, flat);
        QVERIFY2(meta.layout == layout, qPrintable(describe(meta.layout) + QStringLiteral(": ") + meta.what));
    }

    // Google's first form: XML in a "uuid" box of the track.
    void fromSphericalXml()
    {
        const auto xml = [](const QString &extra) { return sphericalXml(extra); };
        Metadata meta = vrview::fromSphericalXml(xml(QString()));
        QVERIFY(meta.marked);
        QVERIFY(meta.layout == k360Mono);
        meta = vrview::fromSphericalXml(xml(QStringLiteral("<GSpherical:StereoMode>top-bottom</GSpherical:StereoMode>")));
        QVERIFY(meta.layout == k360Tb);
        // VR180 as a part of the panorama: half its width, in the middle.
        meta = vrview::fromSphericalXml(
            xml(QStringLiteral("<GSpherical:StereoMode>left-right</GSpherical:StereoMode>"
                               "<GSpherical:CroppedAreaImageWidthPixels>2048</GSpherical:CroppedAreaImageWidthPixels>"
                               "<GSpherical:CroppedAreaImageHeightPixels>2048</GSpherical:CroppedAreaImageHeightPixels>"
                               "<GSpherical:FullPanoWidthPixels>4096</GSpherical:FullPanoWidthPixels>"
                               "<GSpherical:FullPanoHeightPixels>2048</GSpherical:FullPanoHeightPixels>"
                               "<GSpherical:CroppedAreaLeftPixels>1024</GSpherical:CroppedAreaLeftPixels>"
                               "<GSpherical:CroppedAreaTopPixels>0</GSpherical:CroppedAreaTopPixels>")));
        QVERIFY2(meta.layout == kVr180Sbs, qPrintable(describe(meta.layout)));
        QVERIFY(!vrview::fromSphericalXml(QByteArray("<GSpherical:Spherical>false</GSpherical:Spherical>")).marked);
        QVERIFY(!vrview::fromSphericalXml(QByteArray("nothing")).marked);
    }

    void fromMatroska()
    {
        // ProjectionPrivate of an equirectangular projection: the "equi"
        // box's body.
        const QByteArray whole = be32(0) + be32(0) + be32(0) + be32(0) + be32(0);
        const QByteArray half = be32(0) + be32(0) + be32(0) + be32(0x40000000) + be32(0x40000000);
        QVERIFY(vrview::fromMatroska(1, whole, std::nullopt).layout == k360Mono);
        QVERIFY(vrview::fromMatroska(1, {}, 3).layout == k360Tb);   // top-bottom, left eye first
        QVERIFY(vrview::fromMatroska(1, {}, 2).layout == k360Tb);   // the right eye first
        QVERIFY(vrview::fromMatroska(1, half, 1).layout == kVr180Sbs);
        QVERIFY(vrview::fromMatroska(1, half, 11).layout == kVr180Sbs);
        QVERIFY((vrview::fromMatroska(2, be32(0) + be32(0) + be32(0), std::nullopt).layout
                 == Layout{Projection::Cubemap, Stereo::Mono, 0}));
        const Metadata mesh = vrview::fromMatroska(3, {}, 1);
        QVERIFY(mesh.marked && !mesh.layout.isVr());
        QVERIFY(vrview::fromMatroska(3, meshBody(sphere(180)), 1).layout == kVr180Sbs);
        // In a file: a mesh is far longer than the other bodies (YouTube's
        // have 10 KB), and all of it is read.
        const auto element = [](const QByteArray &id, const QByteArray &body) {
            return QByteArray::fromHex(id) + QByteArray::fromHex("01000000") + be32(quint32(body.size())) + body;
        };
        const QByteArray longBody = meshBody(sphere(180), -2);
        QVERIFY(longBody.size() > 20000);
        const QByteArray video = element("e0", element("b0", be32(1920)) + element("ba", be32(1080)) + element("53b8", be32(1))
                                                   + element("7670", element("7671", be32(3)) + element("7672", longBody)));
        QByteArray file = element("1a45dfa3", element("4282", "webm"))
                          + element("18538067", element("1654ae6b", element("ae", element("d7", be32(1)) + element("83", be32(1)) + video)));
        QBuffer buffer(&file);
        QVERIFY(buffer.open(QIODevice::ReadOnly));
        const containercrop::Header header = containercrop::readMatroskaHeader(buffer);
        QCOMPARE(header.frame, QSize(1920, 1080));
        QVERIFY2(header.vr.layout == kVr180Sbs, qPrintable(header.vr.what));
        const Metadata rectangular = vrview::fromMatroska(0, {}, 1);
        QVERIFY(!rectangular.marked && rectangular.flat);
        QVERIFY(!vrview::fromMatroska(std::nullopt, {}, 1).marked);
    }

    // What the container says wins; a form the flat view can't show falls
    // back to the name; a container that says flat keeps it flat.
    void decide()
    {
        const QString named = QStringLiteral("/v/trip_360.mp4");
        Metadata meta;
        meta.marked = true;
        meta.layout = kVr180Sbs;
        QVERIFY(vrview::decide(meta, named, QSize(4096, 2048)) == kVr180Sbs);
        meta.layout = Layout();   // a mesh
        QVERIFY(vrview::decide(meta, named, QSize(4096, 2048)) == k360Mono);
        meta = Metadata();
        meta.flat = true;
        QVERIFY(!vrview::decide(meta, named, QSize(4096, 2048)).isVr());
        QVERIFY(vrview::decide(Metadata(), named, QSize(4096, 2048)) == k360Mono);
        // A small file under a bare number: not VR by its name alone, but
        // once its container has said that it is VR, the number says how: for
        // a mesh, and where the frame can't be what the container says.
        const QSize little(1920, 960);
        QVERIFY(!vrview::decide(Metadata(), named, little).isVr());
        meta = Metadata();
        meta.marked = true;
        QVERIFY(vrview::decide(meta, named, little) == k360Mono);
        meta.layout = k360Sbs;
        QVERIFY(vrview::decide(meta, QStringLiteral("/v/trip_180.mp4"), little) == kVr180Sbs);
        // Or once the viewer has (V).
        QVERIFY(vrview::fromFileName(QStringLiteral("/v/trip_180.mp4"), little, true) == kVr180Sbs);
    }

    // An MP4 whose sample entry says the picture is flat stays flat,
    // whatever its name and shape say, with or without Google's first form
    // (XML in the track) to look for; that XML still makes one VR.
    void flatInAnMp4()
    {
        const QString named = QStringLiteral("/v/trip_180_LR.mp4");
        const QSize frame(5760, 2880);
        const containercrop::Header plain = mp4Header(mp4(frame.width(), frame.height(), avcC()));
        QCOMPARE(plain.frame, frame);
        QVERIFY(vrview::decide(plain.vr, named, frame) == kVr180Sbs);   // by its name
        for (const QByteArray &apple : {vexu("rect", ""), vexuWithoutProjection()}) {
            const containercrop::Header header = mp4Header(mp4(frame.width(), frame.height(), avcC() + apple));
            QVERIFY2(header.vr.flat && !header.vr.marked, qPrintable(header.vr.what));
            QVERIFY(!vrview::decide(header.vr, named, frame).isVr());
        }
        const QByteArray google = box("uuid", vrview::sphericalUuid() + sphericalXml());
        const containercrop::Header xml = mp4Header(mp4(frame.width(), frame.height(), avcC(), google));
        QVERIFY2(xml.vr.marked && xml.vr.layout == k360Mono, qPrintable(xml.vr.what));
    }

    // The sample clips, read as the player reads them as they open: by
    // their containers or by their names.
    void sampleClips_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("marked");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        QTest::addColumn<QSize>("flat");
        QTest::newRow("MP4, Google's boxes, VR180") << "vrmeta_hemi_sbs.mp4" << true << QSize(1024, 512)
                                                    << kVr180Sbs << QSize(388, 218);
        QTest::newRow("Matroska, its Projection, 360") << "vrmeta_sphere_tb.mkv" << true << QSize(1024, 1024)
                                                       << k360Tb << QSize(388, 218);
        QTest::newRow("named MKX200") << "vrname_lens_MKX200.mp4" << false << QSize(1024, 512)
                                      << Layout{Projection::Fisheye, Stereo::SideBySide, 200} << QSize(350, 196);
        QTest::newRow("named 360 and no more, small: not VR") << "vrname_walk_360.mp4" << false << QSize(1024, 512)
                                                              << Layout{} << QSize();
        QTest::newRow("named 180, 16:9: not VR") << "notvr_match_180.mp4" << false << QSize(640, 360) << Layout{}
                                                 << QSize();
        QTest::newRow("ordinary clip") << "clip_160x90.mp4" << false << QSize(160, 90) << Layout{} << QSize();
    }

    void sampleClips()
    {
        QFETCH(QString, file);
        QFETCH(bool, marked);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        QFETCH(QSize, flat);
        const QString path = kData + QLatin1Char('/') + file;
        const containercrop::Header header = containercrop::headerOf(path);
        QCOMPARE(header.vr.marked, marked);
        QCOMPARE(header.shown(), frame);
        const Layout found = vrview::decide(header.vr, path, header.shown());
        QVERIFY2(found == layout, qPrintable(describe(found) + QStringLiteral(": ") + header.vr.what));
        QCOMPARE(vrview::flatSize(found, frame), flat);
    }

    // ------------------------------------------------------- the view --

    // As many pixels per degree in the view's middle as the file has
    // there, 100 degrees across, 16:9; at most 3840 across.
    // A VR180 whose container says it is a whole sphere, which eyes as
    // high as they are wide can't be, and whose name says what it is.
    void nameCorrectsAnImpossibleContainer()
    {
        Metadata sphere;
        sphere.marked = true;
        sphere.layout = {Projection::Equirect, Stereo::SideBySide, 0};
        const Layout vr180{Projection::HalfEquirect, Stereo::SideBySide, 0};
        QVERIFY(vrview::decide(sphere, QStringLiteral("clip 180 180x180 3dh LR.mp4"), QSize(3840, 1920)) == vr180);
        // Nothing better said, or a shape the container's word fits: that.
        QVERIFY(vrview::decide(sphere, QStringLiteral("clip.mp4"), QSize(3840, 1920)) == sphere.layout);
        QVERIFY(vrview::decide(sphere, QStringLiteral("clip_180_LR.mp4"), QSize(7680, 1920)) == sphere.layout);
    }

    // A VR180 or a lens's film marked as one picture of a whole sphere, as
    // tools that know no other VR mark it, and named as what it is: its name
    // wins, only where it says two eyes or a lens; any other mark stands.
    void nameCorrectsAWholeSphere_data()
    {
        QTest::addColumn<Layout>("marked");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        const Layout lens{Projection::Fisheye, Stereo::SideBySide, 200};
        const Layout lens190{Projection::Fisheye, Stereo::SideBySide, 190};
        const QSize wide(5760, 2880);
        QTest::newRow("180 and LR") << k360Mono << "Title_180_LR.mp4" << wide << kVr180Sbs;
        QTest::newRow("180 and LR in 16:9") << k360Mono << "Title_180_LR.mp4" << QSize(3840, 2160) << kVr180Sbs;
        QTest::newRow("a lens") << k360Mono << "Title_MKX200.mp4" << wide << lens;
        QTest::newRow("180 alone, a title's") << k360Mono << "Turn 180.mp4" << wide << k360Mono;
        QTest::newRow("LR alone") << k360Mono << "Title_LR.mp4" << wide << k360Mono;
        QTest::newRow("two eyes the frame can't hold") << k360Mono << "Title_180_TB.mp4" << wide << k360Mono;
        QTest::newRow("a lens's film made a VR180") << kVr180Sbs << "Title_MKX200.mp4" << wide << kVr180Sbs;
        QTest::newRow("a lens marked, named 180") << lens190 << "Title_180_LR.mp4" << wide << lens190;
    }
    void nameCorrectsAWholeSphere()
    {
        QFETCH(Layout, marked);
        QFETCH(QString, name);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        Metadata meta;
        meta.marked = true;
        meta.layout = marked;
        const Layout found = vrview::decide(meta, name, frame);
        QVERIFY2(found == layout, qPrintable(describe(found)));
    }

    // Once the viewer says a file is VR, its pictures say which kind
    // (askedLayoutSeen()): a whole sphere goes on in its middle and round
    // its edges, two eyes' halves are cut there, also where they are too
    // unlike to be found by themselves. An edge of the scene just in the
    // middle doesn't make a sphere two; pictures that fade out say nothing.
    void askedForThePicturesSayWhichVr_data()
    {
        QTest::addColumn<QString>("picture");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        const QSize wide(3840, 1920), square(2880, 2880), film(1920, 1080), tall(1920, 1440);
        const Layout oneEye{Projection::HalfEquirect, Stereo::Mono, 0};
        QTest::newRow("a whole sphere") << "sphere" << wide << k360Mono;
        QTest::newRow("a whole sphere, an edge in the middle") << "door" << wide << k360Mono;
        QTest::newRow("two halves") << "halves" << wide << kVr180Sbs;
        QTest::newRow("two halves that fade out") << "faded" << wide << Layout{};
        QTest::newRow("a square of one eye") << "halves" << square << oneEye;
        QTest::newRow("a square of two spheres") << "twice" << square << k360Tb;
        QTest::newRow("two spheres, squeezed") << "stacked" << wide << k360Tb;
        // 16:9, as most films are: a sphere goes on round its edges, YouTube's
        // cube map has two rows. An ordinary picture says nothing.
        QTest::newRow("16:9, a whole sphere") << "sphere" << film << k360Mono;
        QTest::newRow("16:9, a whole sphere, an edge in the middle") << "door" << film << k360Mono;
        QTest::newRow("16:9, two spheres") << "stacked" << film << k360Tb;
        QTest::newRow("16:9, two eyes") << "twice" << film << kVr180Sbs;
        QTest::newRow("16:9, a cube map") << "rows" << film << Layout{Projection::EquiAngularCubemap, Stereo::Mono, 0};
        QTest::newRow("16:9, a film") << "film" << film << Layout{};
        QTest::newRow("16:9, two halves") << "halves" << film << Layout{};
        QTest::newRow("4:3, YouTube's VR180") << "twice" << tall
                                              << Layout{Projection::HalfEquirect, Stereo::SideBySide, kYouTubesAcross};
        QTest::newRow("4:3, a film") << "film" << tall << Layout{};
    }
    void askedForThePicturesSayWhichVr()
    {
        QFETCH(QString, picture);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        constexpr int half = 128;
        // Soft shapes that go on round the whole width; or a half's own in
        // each half, or one half's in both.
        const bool sphere = picture == QLatin1String("sphere") || picture == QLatin1String("door") || picture == QLatin1String("stacked");
        const bool one = sphere || picture == QLatin1String("film") || picture == QLatin1String("rows");
        const int width = one ? 2 * half : half;
        QRandomGenerator random(7);
        const auto scene = [&] {
            std::vector<double> s(size_t(width) * half, 128);
            for (int blob = 0; blob < width * 3 / 2; ++blob) {
                const int cx = random.bounded(width), cy = random.bounded(half), r = 3 + random.bounded(9);
                const double shade = random.bounded(120) - 60;
                for (int y = std::max(0, cy - 2 * r); y < std::min(half, cy + 2 * r); ++y) {
                    for (int dx = -2 * r; dx <= 2 * r; ++dx) {
                        const int x = sphere ? (cx + dx + width) % width : cx + dx;
                        if (x >= 0 && x < width)
                            s[size_t(y) * width + x] += shade * std::exp(-double(dx * dx + (y - cy) * (y - cy)) / (r * r));
                    }
                }
            }
            return s;
        };
        const std::vector<double> left = scene();
        const std::vector<double> right = one || picture == QLatin1String("twice") ? left : scene();
        const std::vector<double> below = picture == QLatin1String("rows") ? scene() : left;
        QByteArray bgr0(2 * half * half * 4, '\0');
        for (int y = 0; y < half; ++y) {
            for (int x = 0; x < 2 * half; ++x) {
                double level = (x < half ? left : right)[size_t(y) * width + x % width];
                if (picture == QLatin1String("rows") && y >= half / 2)
                    level = below[size_t(y) * width + x];
                if (picture == QLatin1String("stacked"))
                    level = left[size_t(y * 2 % half) * width + x];
                if (picture == QLatin1String("door") && x >= half && x < half + 20)
                    level -= 70;
                const double fromMiddle = std::abs(x + 0.5 - half);
                if (picture == QLatin1String("faded"))
                    level *= std::min({1.0, fromMiddle / 10, (half - fromMiddle) / 10});
                for (int c = 0; c < 3; ++c)
                    bgr0[(y * 2 * half + x) * 4 + c] = char(int(std::clamp(level, 0.0, 255.0)));
            }
        }
        const EyesSeen seen = eyesIn(reinterpret_cast<const uchar *>(bgr0.constData()), half, 2 * half * 4);
        qInfo("alike %.2f, detail %d, joins %d", seen.alike, seen.detail, int(seen.joins));
        const Layout found = askedLayoutSeen({seen, seen, seen}, frame);
        QVERIFY2(found == layout, qPrintable(describe(found)));
        QVERIFY(!askedLayoutSeen({}, frame).isVr());
        // A sphere's halves are hardly ever as alike as 0.65.
        EyesSeen alike = seen;
        alike.alike = 0.66;
        if (layout == k360Mono)
            QVERIFY(askedLayoutSeen({alike, alike, alike}, frame) == (frame == QSize(1920, 1080) ? Layout{} : kVr180Sbs));
    }

    // V on dim or plain pictures, that seem to go on across their middle as a
    // whole sphere does: two eyes' do so too when one side is like the other.
    // Too little detail to tell, and the name or the shape decides.
    void aDimPictureIsAWholeSphereOnlyIfItsHalvesDiffer_data()
    {
        QTest::addColumn<int>("detail");
        QTest::addColumn<double>("alike");
        QTest::addColumn<Layout>("layout");
        QTest::newRow("two eyes at dusk") << 7 << 0.95 << Layout{};
        QTest::newRow("two eyes, somebody close") << 7 << 0.75 << Layout{};
        QTest::newRow("a whole sphere at dusk") << 7 << 0.35 << k360Mono;
        QTest::newRow("next to nothing to compare") << 1 << 0.0 << Layout{};
        QTest::newRow("nothing") << 0 << 0.0 << Layout{};
        QTest::newRow("enough, and alike") << 12 << 0.66 << kVr180Sbs;
    }
    void aDimPictureIsAWholeSphereOnlyIfItsHalvesDiffer()
    {
        QFETCH(int, detail);
        QFETCH(double, alike);
        QFETCH(Layout, layout);
        EyesSeen seen;
        seen.detail = detail;
        seen.alike = alike;
        seen.joins = EyesSeen::Joins::GoOn;
        const Layout found = askedLayoutSeen({seen, seen, seen, seen}, QSize(3840, 1920));
        QVERIFY2(found == layout, qPrintable(describe(found)));
    }

    // Two eyes' pictures side by side, told by the pictures alone
    // (VrFinder.h): the same detail in both halves, moved by its depth.
    void twoEyesAreSeenInThePictures_data()
    {
        QTest::addColumn<bool>("sameScene");
        QTest::addColumn<bool>("round");
        QTest::addColumn<int>("moved");
        QTest::addColumn<int>("movedBelow");   // from row `below` of 128 down: somebody close
        QTest::addColumn<int>("below");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<Layout>("layout");
        const Layout vr180{Projection::HalfEquirect, Stereo::SideBySide, 0};
        const int third = 128 / 3;
        QTest::newRow("two eyes") << true << false << 0 << 0 << third << QSize(6144, 3072) << vr180;
        QTest::newRow("two eyes, things near") << true << false << 6 << 6 << third << QSize(4096, 2048) << vr180;
        // Moved further than any distant scene is (15 columns are 21 degrees,
        // a thing 17 cm away), whichever eye comes first.
        QTest::newRow("two eyes, a close-up") << true << false << 1 << 15 << third << QSize(7680, 3840) << vr180;
        QTest::newRow("two eyes, a close-up, right eye first") << true << false << -1 << -15 << third
                                                                << QSize(7680, 3840) << vr180;
        QTest::newRow("two lenses") << true << true << 3 << 3 << third << QSize(4096, 2048)
                                    << Layout{Projection::Fisheye, Stereo::SideBySide, 190};
        QTest::newRow("two lenses of 200 degrees") << true << true << 3 << 3 << third << QSize(5800, 2900)
                                                   << Layout{Projection::Fisheye, Stereo::SideBySide, 200};
        // A film: a sky over a ground, in both halves alike, and all else not.
        QTest::newRow("a wide film") << false << false << 0 << 0 << third << QSize(3840, 1920) << Layout();
        // Not two eyes: the same scene in both halves, but its top half moved
        // one way and its bottom half the other. Two eyes see near things
        // moved one way only, so each way is looked along on its own
        // (eyesIn()). A block let to pick its own way finds all of this, as
        // it finds a film's blocks in whichever way happens to fit each best
        // (0.87 to 0.92 alike here, 0.62 to 0.70 one way at a time).
        QTest::newRow("both ways at once") << true << false << 16 << -16 << 128 / 2 << QSize(3840, 1920) << Layout();
    }
    void twoEyesAreSeenInThePictures()
    {
        QFETCH(bool, sameScene);
        QFETCH(bool, round);
        QFETCH(int, moved);
        QFETCH(int, movedBelow);
        QFETCH(int, below);
        QFETCH(QSize, frame);
        QFETCH(Layout, layout);
        constexpr int half = 128;
        QRandomGenerator random(7);
        QVector<EyesSeen> seen;
        for (int picture = 0; picture < 3; ++picture) {
            // Soft blobs over a gradient from top to bottom; `noise` a grain.
            const auto scene = [&] {
                std::vector<double> s(size_t(half) * half);
                for (int y = 0; y < half; ++y) {
                    for (int x = 0; x < half; ++x)
                        s[size_t(y) * half + x] = 190 - y;
                }
                for (int blob = 0; blob < 150; ++blob) {
                    const double cx = random.bounded(half), cy = random.bounded(half), r = 3 + random.bounded(9);
                    const double level = random.bounded(120) - 60;
                    // A blob is one curve across times one down, so it takes
                    // 256 exponentials, not one for each of 16,384 pixels.
                    std::array<double, half> across, down;
                    for (int i = 0; i < half; ++i) {
                        across[size_t(i)] = std::exp(-(i - cx) * (i - cx) / (r * r));
                        down[size_t(i)] = std::exp(-(i - cy) * (i - cy) / (r * r));
                    }
                    double *pixel = s.data();
                    for (const double rowLevel : down) {
                        for (const double columnLevel : across)
                            *pixel++ += level * rowLevel * columnLevel;
                    }
                }
                return s;
            };
            const std::vector<double> left = scene(), right = sameScene ? left : scene();
            QByteArray bgr0(half * 2 * half * 4, '\0');
            for (int y = 0; y < half; ++y) {
                for (int x = 0; x < 2 * half; ++x) {
                    const bool second = x >= half;
                    const int ex = x % half;
                    const double u = (ex + 0.5) * 2 / half - 1, v = (y + 0.5) * 2 / half - 1;
                    double level = second ? right[size_t(y) * half + std::clamp(ex + (y < below ? moved : movedBelow), 0, half - 1)]
                                          : left[size_t(y) * half + ex];
                    level = std::clamp(level + random.bounded(7) - 3, 30.0, 255.0);
                    if (round && std::hypot(u, v) > 1)
                        level = 2;
                    for (int c = 0; c < 3; ++c)
                        bgr0[(y * 2 * half + x) * 4 + c] = char(int(level));
                }
            }
            seen.append(eyesIn(reinterpret_cast<const uchar *>(bgr0.constData()), half, half * 2 * 4));
            const EyesSeen &s = seen.last();
            qInfo("alike %.2f, detail %d, corners %d, rim %d", s.alike, s.detail, s.darkCorners, s.litRim);
        }
        QVERIFY2(layoutSeen(seen, frame) == layout, qPrintable(describe(layoutSeen(seen, frame))));
        // Two pictures are too few to say, and plain ones say nothing.
        QVERIFY(!layoutSeen(seen.mid(1), frame).isVr());
        const QByteArray plain(half * 2 * half * 4, '\x60');
        const EyesSeen nothing = eyesIn(reinterpret_cast<const uchar *>(plain.constData()), half, half * 2 * 4);
        QVERIFY(!nothing.informative());
        QVERIFY(!layoutSeen({nothing, nothing, nothing, nothing}, frame).isVr());
    }

    // Two eyes from 0.70 alike, at the median of the pictures with enough
    // detail: the limit docs/vr.md gives, with what it was measured on.
    void twoEyesFromSeventyHundredthsAlike()
    {
        const QSize frame(3840, 1920);
        const auto pictures = [](double alike) {
            EyesSeen seen;
            seen.alike = alike;
            seen.detail = EyesSeen::kEnoughDetail;
            return QVector<EyesSeen>{seen, seen, seen};
        };
        QVERIFY(layoutSeen(pictures(0.70), frame).isVr());
        QVERIFY(!layoutSeen(pictures(0.69), frame).isVr());
    }

    // A film's plain sky over a soft ground, its two halves two parts of
    // one wide picture: the sky, its edge and soft shapes are found beside
    // themselves, so in any other half as well, and say nothing of two eyes
    // (counted, they made such a film 0.73 to 0.79 alike, and VR). The same
    // scene twice, as two eyes see it, still is.
    void aSkyOverSoftGroundIsNoTwoEyes_data()
    {
        QTest::addColumn<bool>("twoEyes");
        QTest::newRow("a film") << false;
        QTest::newRow("two eyes") << true;
    }
    void aSkyOverSoftGroundIsNoTwoEyes()
    {
        QFETCH(bool, twoEyes);
        constexpr int half = 128, skyRows = 80;
        const QSize frame(3840, 1920);
        QRandomGenerator random(11);
        QVector<EyesSeen> seen;
        for (int picture = 0; picture < 5; ++picture) {
            // Sky: lighter towards the horizon, the same all along a row.
            // Ground: soft shapes, two eyes' width of them.
            const int width = 2 * half;
            std::vector<double> scene(size_t(width) * half);
            for (int y = 0; y < half; ++y) {
                for (int x = 0; x < width; ++x)
                    scene[size_t(y) * width + x] = y < skyRows ? 200 - y : 110;
            }
            for (int blob = 0; blob < 60; ++blob) {
                const double cx = random.bounded(width), cy = skyRows + random.bounded(half - skyRows);
                const double r = 6 + random.bounded(8.0), level = random.bounded(100.0) - 50;
                for (int y = skyRows; y < half; ++y) {
                    for (int x = 0; x < width; ++x)
                        scene[size_t(y) * width + x] += level * std::exp(-((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (r * r));
                }
            }
            QByteArray bgr0(width * half * 4, '\0');
            for (int y = 0; y < half; ++y) {
                for (int x = 0; x < width; ++x) {
                    // Two eyes: the left half's scene again on the right,
                    // moved by its depth.
                    const int from = twoEyes && x >= half ? std::max(0, x - half - 3) : x;
                    const int level = int(std::clamp(scene[size_t(y) * width + from], 0.0, 255.0));
                    for (int c = 0; c < 3; ++c)
                        bgr0[(y * width + x) * 4 + c] = char(level);
                }
            }
            seen.append(eyesIn(reinterpret_cast<const uchar *>(bgr0.constData()), half, width * 4));
            const EyesSeen &s = seen.last();
            qInfo("alike %.2f, detail %d", s.alike, s.detail);
        }
        if (twoEyes)
            QVERIFY2(layoutSeen(seen, frame) == (Layout{Projection::HalfEquirect, Stereo::SideBySide, 0}),
                     qPrintable(describe(layoutSeen(seen, frame))));
        else
            QVERIFY2(!layoutSeen(seen, frame).isVr(), qPrintable(describe(layoutSeen(seen, frame))));
    }

    void flatSize_data()
    {
        QTest::addColumn<Layout>("layout");
        QTest::addColumn<QSize>("frame");
        QTest::addColumn<QSize>("size");
        // 4096 per eye over 180 degrees: 1303.8 a radian; 2 tan 50 of them.
        // An eye squeezed across keeps the detail it has down.
        QTest::newRow("8K VR180") << kVr180Sbs << QSize(8192, 4096) << QSize(3108, 1748);
        // The height rounded down: never taller than 16:9.
        QTest::newRow("5.7K VR180") << kVr180Sbs << QSize(5760, 2880) << QSize(2186, 1228);
        QTest::newRow("VR180 squeezed into 4K") << kVr180Sbs << QSize(3840, 2160) << QSize(1638, 920);
        QTest::newRow("4K 360 mono") << k360Mono << QSize(3840, 1920) << QSize(1456, 818);
        QTest::newRow("12K VR180: at most 3840") << kVr180Sbs << QSize(16384, 8192) << QSize(3840, 2160);
        QTest::newRow("fisheye 200") << Layout{Projection::Fisheye, Stereo::SideBySide, 200} << QSize(8192, 4096)
                                     << QSize(2796, 1572);
        // As sharp as its height, the most of the two: 458.4 a radian.
        QTest::newRow("YouTube's VR180") << Layout{Projection::HalfEquirect, Stereo::SideBySide, kYouTubesAcross}
                                         << QSize(1920, 1440) << QSize(1092, 614);
        // A face, 360 pixels for 90 degrees: 229.2 a radian.
        QTest::newRow("YouTube's cube map for two eyes")
            << Layout{Projection::TurnedEquiAngularCubemap, Stereo::SideBySide, 0} << QSize(1920, 1080) << QSize(546, 306);
        QTest::newRow("not VR") << Layout{} << QSize(1920, 1080) << QSize();
        QTest::newRow("no frame") << kVr180Sbs << QSize() << QSize();
    }

    void flatSize()
    {
        QFETCH(Layout, layout);
        QFETCH(QSize, frame);
        QFETCH(QSize, size);
        QCOMPARE(vrview::flatSize(layout, frame), size);
    }

    // The filter mpv gets, and the layout read back from mpv's list.
    void filters()
    {
        const QSize frame(8192, 4096);
        QCOMPARE(filterFor(kVr180Sbs, frame),
                 QStringLiteral("@vr:lavfi=[v360=input=hequirect:output=flat:in_stereo=sbs:out_stereo=2d:"
                                "h_fov=100.000:v_fov=67.665:w=3108:h=1748:interp=spline16,setsar=1]"));
        QCOMPARE(videoCropFor(kVr180Sbs, frame), QStringLiteral("3108x1748+0+0"));
        const Layout fisheye{Projection::Fisheye, Stereo::TopBottom, 190};
        QVERIFY(filterFor(fisheye, frame).contains(QLatin1String("input=fisheye:ih_fov=190.000:iv_fov=190.000:")));
        QVERIFY(filterFor(fisheye, frame).contains(QLatin1String("in_stereo=tb")));
        QVERIFY(filterFor(Layout{}, frame).isEmpty());
        QVERIFY(filterEntryFor(Layout{}, frame).isEmpty());
        for (const Layout &layout : {kVr180Sbs, kVr180Tb, k360Mono, k360Tb, k360Sbs, fisheye,
                                     Layout{Projection::Cubemap, Stereo::Mono, 0},
                                     Layout{Projection::EquiAngularCubemap, Stereo::SideBySide, 0},
                                     Layout{Projection::TurnedEquiAngularCubemap, Stereo::SideBySide, 0},
                                     Layout{Projection::HalfEquirect, Stereo::SideBySide, kYouTubesAcross}}) {
            const QVariantMap entry = filterEntryFor(layout, frame);
            QVERIFY(isFlatViewEntry(entry));
            // Among other filters, as mpv lists them (the crop first).
            const QVariantList list{QVariantMap{{QStringLiteral("name"), QStringLiteral("lavfi-crop")}}, entry};
            QVERIFY2(layoutOfFilters(list) == layout, qPrintable(describe(layout)));
            QCOMPARE(vrview::videoCropForFilters(list), videoCropFor(layout, frame));
            // And from the shader's options, where it draws the view.
            QVariantMap options;
            for (const QString &one : vrshader::options(layout, frame).split(QLatin1Char(','), Qt::SkipEmptyParts))
                options.insert(one.section(QLatin1Char('='), 0, 0), one.section(QLatin1Char('='), 1));
            QCOMPARE(vrshader::layoutOf(options) == layout, vrshader::knows(layout.projection));
        }
        QVERIFY(!layoutOfFilters({}).isVr());
        QVERIFY(vrview::videoCropForFilters({}).isEmpty());
    }

    // J, L, I and K turn the view, as far as the picture goes: round and
    // round a whole sphere, up to straight up or down; a half sphere's and
    // a lens's view stop where their edges would come into view. The view
    // is 100 degrees across, and about 67.7 down (16:9).
    void turning_data()
    {
        QTest::addColumn<Layout>("layout");
        QTest::addColumn<Look>("from");
        QTest::addColumn<double>("right");
        QTest::addColumn<double>("up");
        QTest::addColumn<Look>("to");
        // Where the view's top or bottom edge meets the picture's: 90 (a
        // half sphere's edge) less the view's half height, atan(tan 50 x
        // 9/16) = 33.836 degrees, to the thousandth inside.
        QTest::newRow("VR180 right") << kVr180Sbs << Look{} << 30.0 << 0.0 << Look{30, 0};
        QTest::newRow("VR180 right to its edge") << kVr180Sbs << Look{30, 0} << 30.0 << 0.0 << Look{40, 0};
        QTest::newRow("VR180 at its edge") << kVr180Sbs << Look{40, 0} << 30.0 << 0.0 << Look{40, 0};
        // A picture that ends sooner or later than a half sphere: the view
        // ends with it, but never past the half in front.
        QTest::newRow("150 degrees, right to its edge") << Layout{Projection::HalfEquirect, Stereo::Mono, 150} << Look{} << 30.0
                                                        << 0.0 << Look{25, 0};
        QTest::newRow("207 degrees, right to its edge") << Layout{Projection::HalfEquirect, Stereo::Mono, 207.479} << Look{30, 0}
                                                        << 30.0 << 0.0 << Look{40, 0};
        QTest::newRow("VR180 left") << kVr180Sbs << Look{} << -30.0 << 0.0 << Look{-30, 0};
        QTest::newRow("VR180 up") << kVr180Sbs << Look{} << 0.0 << 30.0 << Look{0, 30};
        QTest::newRow("VR180 up to the top") << kVr180Tb << Look{0, 30} << 0.0 << 30.0 << Look{0, 56.163};
        QTest::newRow("VR180 down to the bottom") << kVr180Sbs << Look{0, -50} << 0.0 << -30.0 << Look{0, -56.163};
        // Turned and tilted: as far as the view's corners stay in.
        QTest::newRow("VR180 at its side edge: not up") << kVr180Sbs << Look{40, 0} << 0.0 << 30.0 << Look{40, 0};
        QTest::newRow("VR180 turned right, then up") << kVr180Sbs << Look{30, 0} << 0.0 << 30.0 << Look{30, 21.307};
        QTest::newRow("VR180 turned left, then down") << kVr180Sbs << Look{-30, 0} << 0.0 << -30.0
                                                      << Look{-30, -21.307};
        QTest::newRow("VR180 tilted up, then right") << kVr180Sbs << Look{0, 30} << 30.0 << 0.0 << Look{24.009, 30};
        QTest::newRow("VR180 high up, then right") << kVr180Sbs << Look{0, 56.163} << 30.0 << 0.0 << Look{0, 56.163};
        QTest::newRow("360 right") << k360Mono << Look{150, 0} << 30.0 << 0.0 << Look{180, 0};
        QTest::newRow("360 right, round past the back") << k360Mono << Look{180, 0} << 30.0 << 0.0 << Look{-150, 0};
        QTest::newRow("360 left, round past the back") << k360Tb << Look{-150, 0} << -30.0 << 0.0 << Look{180, 0};
        QTest::newRow("360 straight up") << k360Sbs << Look{0, 60} << 0.0 << 30.0 << Look{0, 90};
        QTest::newRow("360 no further up") << k360Sbs << Look{0, 90} << 0.0 << 30.0 << Look{0, 90};
        QTest::newRow("cubes round") << Layout{Projection::EquiAngularCubemap, Stereo::Mono, 0} << Look{-180 + 1, 0}
                                     << -31.0 << 0.0 << Look{150, 0};
        const Layout lens200{Projection::Fisheye, Stereo::SideBySide, 200};
        QTest::newRow("fisheye 200 right") << lens200 << Look{30, 0} << 30.0 << 0.0 << Look{50, 0};
        QTest::newRow("fisheye 200 up") << lens200 << Look{0, 60} << 0.0 << 30.0 << Look{0, 66.163};
        QTest::newRow("fisheye 200 turned right, then up") << lens200 << Look{40, 0} << 0.0 << 30.0
                                                           << Look{40, 25.388};
        // A lens narrower than the view's corners: as it is.
        const Layout lens100{Projection::Fisheye, Stereo::Mono, 100};
        QTest::newRow("fisheye 100 across") << lens100 << Look{} << 30.0 << 0.0 << Look{};
        QTest::newRow("fisheye 100 up") << lens100 << Look{} << 0.0 << 30.0 << Look{};
        QTest::newRow("not VR") << Layout{} << Look{} << 30.0 << 30.0 << Look{};
    }

    void turning()
    {
        QFETCH(Layout, layout);
        QFETCH(Look, from);
        QFETCH(double, right);
        QFETCH(double, up);
        QFETCH(Look, to);
        const Look got = turned(layout, from, right, up);
        QVERIFY2(std::abs(got.yaw - to.yaw) < 1e-4 && std::abs(got.pitch - to.pitch) < 1e-4,
                 qPrintable(QStringLiteral("%1, %2").arg(got.yaw).arg(got.pitch)));
        // Never -0, which v360 would be told.
        QVERIFY(!std::signbit(got.yaw) || got.yaw != 0);
        QVERIFY(!std::signbit(got.pitch) || got.pitch != 0);
    }

    // A drag of the picture: what was under the hand stays under it, in a
    // view with bars beside it or above it too; at the picture's edge the
    // view slides along it, always all in the picture.
    void dragging()
    {
        const QSizeF wide(1600, 900);
        const double f = 800 / std::tan(50.0 * M_PI / 180.0);
        const auto degrees = [f](double x) { return std::atan(x / f) * 180.0 / M_PI; };
        const auto isNear = [](const Look &a, double yaw, double pitch) {
            return std::abs(a.yaw - yaw) < 0.002 && std::abs(a.pitch - pitch) < 0.002;
        };
        // From the middle, 200 to the left: looks right, by what those 200 show.
        QVERIFY(isNear(dragged(k360Mono, {}, {800, 450}, {600, 450}, wide), degrees(200), 0));
        QVERIFY(isNear(dragged(k360Mono, {}, {800, 450}, {1000, 450}, wide), -degrees(200), 0));
        QVERIFY(isNear(dragged(k360Mono, {}, {800, 450}, {800, 600}, wide), 0, degrees(150)));
        QVERIFY(isNear(dragged(k360Mono, {}, {800, 450}, {800, 300}, wide), 0, -degrees(150)));
        // Bars above and below, or beside: the same picture, elsewhere.
        const Look plain = dragged(k360Mono, {}, {800, 450}, {600, 600}, wide);
        QVERIFY2(plain.yaw > 10 && plain.pitch > 8, qPrintable(describe(plain)));
        QVERIFY(isNear(dragged(k360Mono, {}, {800, 850}, {600, 1000}, {1600, 1700}), plain.yaw, plain.pitch));
        QVERIFY(isNear(dragged(k360Mono, {}, {1300, 450}, {1100, 600}, {2600, 900}), plain.yaw, plain.pitch));
        // Tilted or turned already, and held anywhere: what was held is where
        // the hand went, in one move or many.
        const auto direction = [f](const Look &l, const QPointF &p) {   // in the picture, as the view looks
            const double x = (p.x() - 800) / f, y = (450 - p.y()) / f, n = std::sqrt(x * x + y * y + 1);
            const double tilt = l.pitch * M_PI / 180.0, turn = l.yaw * M_PI / 180.0;
            const double up = y * std::cos(tilt) + std::sin(tilt), ahead = std::cos(tilt) - y * std::sin(tilt);
            return std::array<double, 3>{(x * std::cos(turn) + ahead * std::sin(turn)) / n, up / n,
                                         (ahead * std::cos(turn) - x * std::sin(turn)) / n};
        };
        for (const Look &start : {Look{}, Look{70, 20}, Look{-100, -45}, Look{170, 45}}) {
            for (const QPointF &from : {QPointF(800, 450), QPointF(500, 300), QPointF(1200, 700)}) {
                for (const QPointF &by : {QPointF(-150, 0), QPointF(150, 0), QPointF(0, 60), QPointF(90, -60)}) {
                    Look now = start;
                    for (int i = 0; i < 20; ++i)
                        now = dragged(k360Mono, now, from + by * i / 20, from + by * (i + 1) / 20, wide);
                    for (const Look &end : {now, dragged(k360Mono, start, from, from + by, wide)}) {
                        const auto held = direction(start, from), there = direction(end, from + by);
                        const double off = std::hypot(held[0] - there[0], held[1] - there[1], held[2] - there[2]);
                        QVERIFY2(off < 0.002, qPrintable(QStringLiteral("from %1, held at %2,%3, by %4,%5: off by %6")
                                                             .arg(describe(start)).arg(from.x()).arg(from.y())
                                                             .arg(by.x()).arg(by.y()).arg(off)));
                    }
                }
            }
        }
        // Straight up, where a level view can't hold what is there: round,
        // and by no leaps.
        const Look round = dragged(k360Mono, {0, 90}, {800, 450}, {600, 450}, wide);
        QVERIFY2(round.yaw > 5 && round.yaw < 60, qPrintable(describe(round)));
        for (int px = -40; px <= 40; ++px) {
            const Look a = dragged(k360Mono, {0, 88}, {800.0 + px, 430}, {801.0 + px, 431}, wide);
            QVERIFY2(std::abs(a.yaw) < 2, qPrintable(describe(a)));
        }
        // In a hundred small moves as in one.
        Look look;
        for (int i = 0; i < 100; ++i)
            look = dragged(k360Mono, look, {800.0 - 2 * i, 450}, {798.0 - 2 * i, 450}, wide);
        QVERIFY2(std::abs(look.yaw - degrees(200)) < 0.06, qPrintable(QString::number(look.yaw)));
        // A whole sphere goes round, and up to straight up.
        QVERIFY(isNear(dragged(k360Mono, {179, 0}, {800, 450}, {600, 450}, wide), 179 + degrees(200) - 360, 0));
        QCOMPARE(dragged(k360Mono, {0, 85}, {800, 450}, {800, 600}, wide).pitch, 90.0);
        // VR180, at the edge on the right, where turned() goes no way up:
        // the drag does, a little back to the middle as it goes.
        look = {40, 0};
        double last = 0;
        for (int i = 0; i < 60; ++i) {
            const Look next = dragged(kVr180Sbs, look, {800, 450}, {800, 455}, wide);
            QVERIFY2(next.pitch > last, qPrintable(describe(next)));
            QVERIFY(next.yaw <= look.yaw);
            // In the picture: turned() goes from there, and stops at once.
            const Look out = turned(kVr180Sbs, next, 0, 30);
            QVERIFY(out.pitch >= next.pitch);
            last = next.pitch;
            look = next;
        }
        QVERIFY2(look.pitch > 15 && look.yaw > 20, qPrintable(describe(look)));
        // Past the edge and back: turns back at once.
        look = dragged(kVr180Sbs, {40, 0}, {800, 450}, {300, 450}, wide);
        QVERIFY(isNear(look, 40, 0));
        QVERIFY(dragged(kVr180Sbs, look, {300, 450}, {320, 450}, wide).yaw < 39.8);
        // Nothing to turn, or nowhere to drag.
        QVERIFY(dragged({}, {}, {800, 450}, {600, 450}, wide) == Look());
        QVERIFY(dragged(k360Mono, {}, {0, 0}, {5, 5}, {}) == Look());
    }

    // The views the keys reach from straight ahead, on a half sphere and
    // on lenses of each width: all of each view's edge is in the picture
    // as the filter draws it (at most 90 degrees from straight ahead on a
    // half sphere, half the lens's angle on a lens; past that FFmpeg
    // stretches the picture's edge pixels), and each key that went less
    // than a full turn stopped at the edge: a tenth of a degree more would
    // pass it. Eight presses: turns cut short at an edge start new ways
    // round, with no end of them (thousands in a dozen presses); each is
    // turned()'s, from a view in the picture.
    void turnsStayInThePicture_data()
    {
        QTest::addColumn<Layout>("layout");
        QTest::addColumn<QSize>("frame");
        QTest::newRow("VR180") << kVr180Sbs << QSize(3840, 1920);
        QTest::newRow("VR180 top-bottom") << kVr180Tb << QSize(2880, 5760);
        QTest::newRow("fisheye 180, Canon's frame") << Layout{Projection::Fisheye, Stereo::SideBySide, 180}
                                                    << QSize(8192, 4320);
        QTest::newRow("fisheye 190") << Layout{Projection::Fisheye, Stereo::SideBySide, 190} << QSize(8192, 4096);
        QTest::newRow("fisheye 200") << Layout{Projection::Fisheye, Stereo::SideBySide, 200} << QSize(4096, 2048);
        QTest::newRow("fisheye 220") << Layout{Projection::Fisheye, Stereo::TopBottom, 220} << QSize(2880, 5760);
    }

    void turnsStayInThePicture()
    {
        QFETCH(Layout, layout);
        QFETCH(QSize, frame);
        const double edge = layout.projection == Projection::HalfEquirect ? 90 : layout.fov / 2;
        const auto tangent = [](double degrees) { return std::tan(degrees / 2 * M_PI / 180); };
        // The view as the filter draws it, and the 16:9 one turned() keeps
        // in the picture (the drawn one is never taller: flatSize()).
        static const QRegularExpression kFov(QStringLiteral(":h_fov=([0-9.]+):v_fov=([0-9.]+):"));
        const QRegularExpressionMatch fov = kFov.match(graphFor(layout, frame));
        QVERIFY(fov.hasMatch());
        const double across = tangent(fov.captured(1).toDouble()), drawnDown = tangent(fov.captured(2).toDouble());
        const double down = across * 9 / 16;
        QVERIFY(drawnDown <= down);
        // How far from straight ahead in the picture the edge of a view
        // `down` high reaches, looking `look`, in degrees: 256 points a
        // side, corners included, tilted up then turned right (v360's
        // pitch, then yaw about the up axis).
        const auto reach = [&](const Look &look, double down) {
            const double yaw = look.yaw * M_PI / 180, pitch = look.pitch * M_PI / 180;
            const double sinYaw = std::sin(yaw), cosYaw = std::cos(yaw);
            const double sinPitch = std::sin(pitch), cosPitch = std::cos(pitch);
            constexpr int kSteps = 256;
            double leastAhead = 1;
            for (int i = 0; i < 4 * kSteps; ++i) {
                const double t = double(i % kSteps) / kSteps * 2 - 1;
                const int side = i / kSteps;   // bottom, right, top, left
                const double x = side == 0 ? t * across : side == 1 ? across : side == 2 ? -t * across : -across;
                const double y = side == 0 ? -down : side == 1 ? t * down : side == 2 ? down : -t * down;
                const double tilted = -y * sinPitch + cosPitch;
                leastAhead = std::min(leastAhead, (-x * sinYaw + tilted * cosYaw) / std::sqrt(x * x + y * y + 1));
            }
            return std::acos(std::clamp(leastAhead, -1.0, 1.0)) * 180 / M_PI;
        };
        const Look keys[] = {{kTurnDegrees, 0}, {-kTurnDegrees, 0}, {0, kTurnDegrees}, {0, -kTurnDegrees}};
        QList<Look> reached{Look{}}, last{Look{}};
        int cutShort = 0;
        for (int press = 0; press < 8; ++press) {
            QList<Look> next;
            for (const Look &from : last) {
                for (const Look &key : keys) {
                    const Look to = turned(layout, from, key.yaw, key.pitch);
                    const double went = std::abs(to.yaw - from.yaw) + std::abs(to.pitch - from.pitch);
                    if (went < kTurnDegrees - 1e-9) {
                        ++cutShort;
                        const Look further{to.yaw + key.yaw / kTurnDegrees * 0.1, to.pitch + key.pitch / kTurnDegrees * 0.1};
                        QVERIFY2(reach(further, down) > edge,
                                 qPrintable(QStringLiteral("from %1, stopped at %2 short of the edge")
                                                .arg(describe(from), describe(to))));
                    }
                    if (!reached.contains(to)) {
                        reached << to;
                        next << to;
                    }
                }
            }
            last = next;
        }
        for (const Look &look : reached) {
            const double drawn = reach(look, drawnDown);
            QVERIFY2(drawn <= edge + 1e-5, qPrintable(QStringLiteral("looking %1 (%2, %3): %4 degrees from straight ahead")
                                                          .arg(describe(look))
                                                          .arg(look.yaw)
                                                          .arg(look.pitch)
                                                          .arg(drawn)));
        }
        // Many views, many of them at an edge; as far as the edge across,
        // and up and down, as each goes alone.
        QVERIFY2(reached.size() > 100 && cutShort > 100, qPrintable(QString::number(reached.size())));
        QVERIFY(reached.contains(Look{edge - 50, 0}));
        QVERIFY(reached.contains(Look{-(edge - 50), 0}));
        const double top = std::floor((edge - std::atan(down) * 180 / M_PI) * 1000) / 1000;
        QVERIFY(reached.contains(Look{0, top}));
        QVERIFY(reached.contains(Look{0, -top}));
    }

    // Where the view looks is in v360's options, read back from mpv's
    // list; straight ahead says nothing, as before any turn.
    void lookInTheFilter()
    {
        const QSize frame(8192, 4096);
        QCOMPARE(filterFor(kVr180Sbs, frame, Look{30, -20}),
                 QStringLiteral("@vr:lavfi=[v360=input=hequirect:output=flat:in_stereo=sbs:out_stereo=2d:"
                                "h_fov=100.000:v_fov=67.665:w=3108:h=1748:interp=spline16:yaw=30.000:pitch=-20.000,"
                                "setsar=1]"));
        const QVariantMap ahead = filterEntryFor(kVr180Sbs, frame);
        const QVariantMap turnedOnce = entryLooking(ahead, Look{-30, 0});
        QCOMPARE(turnedOnce, filterEntryFor(kVr180Sbs, frame, Look{-30, 0}));
        const QVariantMap turnedTwice = entryLooking(turnedOnce, Look{40, 56.5});
        QCOMPARE(turnedTwice, filterEntryFor(kVr180Sbs, frame, Look{40, 56.5}));
        QCOMPARE(entryLooking(turnedTwice, Look{}), ahead);
        const QVariantList list{QVariantMap{{QStringLiteral("name"), QStringLiteral("format")}}, turnedTwice};
        QVERIFY(lookOfFilters(list) == (Look{40, 56.5}));
        QVERIFY(lookOfFilters({ahead}) == Look{});
        QVERIFY(lookOfFilters({}) == Look{});
        // The rest as it was.
        QVERIFY(layoutOfFilters(list) == kVr180Sbs);
        QCOMPARE(vrview::videoCropForFilters(list), QStringLiteral("3108x1748+0+0"));
        // An entry of mpv's own, with what mpv adds, keeps it.
        QVariantMap fromMpv = ahead;
        fromMpv.insert(QStringLiteral("enabled"), true);
        QCOMPARE(entryLooking(fromMpv, Look{30, 0}).value(QStringLiteral("enabled")), QVariant(true));
        QVERIFY(entryLooking(QVariantMap(), Look{30, 0}).isEmpty());

        QCOMPARE(describe(Look{}), QStringLiteral("straight ahead"));
        QCOMPARE(describe(Look{30, 0}), QStringLiteral("30\u00b0 right"));
        QCOMPARE(describe(Look{-40, 56.16}), QStringLiteral("40\u00b0 left, 56\u00b0 up"));
        QCOMPARE(describe(Look{0, -30}), QStringLiteral("30\u00b0 down"));
    }

    // As the view goes off, video-crop goes back to the container's crop's
    // (its frames whole), or none.
    void videoCropWithoutTheView()
    {
        const QVariantMap crop{{QStringLiteral("name"), QStringLiteral("lavfi-crop")},
                               {QStringLiteral("params"),
                                QVariantMap{{QStringLiteral("w"), QStringLiteral("[min(640,iw)]")},
                                            {QStringLiteral("h"), QStringLiteral("min(360,ih)")}}}};
        QCOMPARE(containercrop::videoCropForFilters({crop}), QStringLiteral("640x360+0+0"));
        QVERIFY(containercrop::videoCropForFilters({filterEntryFor(kVr180Sbs, QSize(1024, 512))}).isEmpty());
        QVERIFY(containercrop::videoCropForFilters({}).isEmpty());
    }

    // What the renderer of the Windows and macOS builds says once it draws
    // the flat view no more, as mpv's log has it, and what it says of other
    // things (its words before the first of them, and a scaler's).
    void theRenderersRefusalIsKnown_data()
    {
        QTest::addColumn<QByteArray>("prefix");
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<bool>("refuses");
        const QByteArray renderer("libmpv_render/libplacebo");
        QTest::newRow("the shader's code") << renderer << QByteArray("Failed executing hook, disabling\n") << true;
        QTest::newRow("a drawing before it") << renderer << QByteArray("Failed dispatching shader prior to hook!\n") << true;
        QTest::newRow("no kind of texture to draw it into")
            << renderer << QByteArray("Found no renderable FBO format! Most features disabled\n") << true;
        QTest::newRow("no texture to draw it into")
            << renderer << QByteArray("Failed creating FBO texture! Disabling advanced rendering..\n") << true;
        QTest::newRow("the planes together")
            << renderer << QByteArray("Failed dispatching plane merging shader, disabling FBOs!\n") << true;
        QTest::newRow("a pass, of whatever kind") << renderer << QByteArray("Failed creating pass\n") << false;
        QTest::newRow("a scaler") << renderer << QByteArray("Failed dispatching scaler.. disabling\n") << false;
        QTest::newRow("another module") << QByteArray("cplayer") << QByteArray("Failed executing hook, disabling\n") << false;
    }
    void theRenderersRefusalIsKnown()
    {
        QFETCH(QByteArray, prefix);
        QFETCH(QByteArray, text);
        QTEST(vrshader::saysItWontDraw(prefix.constData(), text.constData()), "refuses");
    }

    // The shader's file for mpv's renderer (VrShader.h) lives in a
    // temporary folder, which a cleaner may empty while the player stays
    // open: each use finds it there again, the same, under a name not used
    // before (mpv keeps a shader by its path, one it found missing too), and
    // alone in the folder. Linux's libmpv draws the view with the filter,
    // but the file is the same everywhere.
    void shaderFileComesBackOnceCleanedAway()
    {
        const QString path = vrshader::file();
        QVERIFY(!path.isEmpty());
        QFile first(path);
        QVERIFY(first.open(QIODevice::ReadOnly));
        const QByteArray text = first.readAll();
        first.close();
        QVERIFY(text.startsWith("//!PARAM vr_projection"));
        QVERIFY(text.contains("//!HOOK MAIN"));

        QCOMPARE(vrshader::file(), path);   // still there: the same one

        const QString folder = QFileInfo(path).path();
        QStringList used{path};
        const auto anew = [&] {
            const QString again = vrshader::file();
            QFile file(again);
            const bool isNew = !used.contains(again);
            used << again;
            return isNew && vrshader::file() == again && file.open(QIODevice::ReadOnly) && file.readAll() == text
                   && QDir(folder).entryList(QDir::Files) == QStringList{QFileInfo(again).fileName()};
        };
        QVERIFY(QFile::remove(path));   // the file alone
        QVERIFY(anew());
        QVERIFY(QDir(folder).removeRecursively());   // its folder too
        QVERIFY(anew());
    }
};

QTEST_GUILESS_MAIN(TestVrView)
#include "tst_vr_view.moc"
