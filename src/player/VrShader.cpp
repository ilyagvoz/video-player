#include "VrShader.h"

#include <mpv/client.h>

#include <QDir>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>

namespace vrshader {

namespace {

std::atomic<bool> g_rendererSimple{false};   // setRendererSimple()
std::atomic<bool> g_refused{false};          // setRefused()
std::atomic<bool> g_forTest{false};          // setForTest()

// The parameters' names, also in the shader below.
constexpr char kProjection[] = "vr_projection";
constexpr char kStereo[] = "vr_stereo";
constexpr char kFov[] = "vr_fov";
constexpr char kYaw[] = "vr_yaw";
constexpr char kPitch[] = "vr_pitch";

// The projections it knows, by their number in vr_projection.
constexpr vrview::Projection kProjections[] = {
    vrview::Projection::Equirect,           vrview::Projection::HalfEquirect,
    vrview::Projection::Fisheye,            vrview::Projection::Cubemap,
    vrview::Projection::EquiAngularCubemap, vrview::Projection::TurnedEquiAngularCubemap,
};

int numberOf(vrview::Projection projection)   // -1: not known
{
    const auto *at = std::find(std::begin(kProjections), std::end(kProjections), projection);
    return at == std::end(kProjections) ? -1 : int(at - std::begin(kProjections));
}

// For each point of the view: the direction it looks in (as VrView.cpp's
// inPicture(): tilted, then turned about the up axis), where the picture of
// one eye has that direction, and the pixels around that place, weighted by
// spline36. Read within the eye's half: at its edge, never the other eye's
// pixels.
//
// Drawn at the size the window shows it (OUTPUT), so nothing scales it again
// and softens it. Where the file is coarser than the window that takes 36
// pixels; where it is finer, spline36 is widened to what one of the window's
// pixels covers of the file, or fine detail would come out as false stripes
// that crawl as the picture moves. What is averaged so is averaged as light,
// as mpv scales any video down: else small bright points go dim. (A little
// averaging, little of that: near the file's own size spline36's dips below
// zero would cut dark notches in it.)
//
// Those dips also draw a dark line round a bright thing on a dark ground (a
// sign at night), a black one where light is averaged, and a glowing one
// inside it. The file has no such lines, and they pass for a sharpened film,
// so a pixel is never darker or brighter than the file's pixels around its
// place, as far as the window's next pixel.
//
// A cube map's six faces lie side by side in the picture, but few of them are
// neighbours there as they are on the cube. So the pixels around a place near
// a face's edge are looked up on the cube: past the edge, each is the one that
// the next face has in that direction. (Read as they lie in the picture, they
// would draw the cube's edges as lines through the view.) The outermost
// pixels of a face keep their brightness only: their colour is mixed with
// that of the face beside them in the picture, so it is taken from further in.
constexpr char kShader[] = R"(//!PARAM vr_projection
//!DESC 0: whole sphere, 1: half sphere, 2: fisheye, 3: cube, 4: cube even in angle, 5: the same, turned
//!TYPE DYNAMIC int
//!MINIMUM 0
//!MAXIMUM 5
1

//!PARAM vr_stereo
//!DESC 0: one eye, 1: side by side, 2: one above the other
//!TYPE DYNAMIC int
//!MINIMUM 0
//!MAXIMUM 2
0

//!PARAM vr_fov
//!DESC degrees across a fisheye's circle, or a half sphere's picture
//!TYPE DYNAMIC float
//!MINIMUM 1.0
//!MAXIMUM 360.0
180.0

//!PARAM vr_yaw
//!DESC degrees right of straight ahead
//!TYPE DYNAMIC float
//!MINIMUM -360.0
//!MAXIMUM 360.0
0.0

//!PARAM vr_pitch
//!DESC degrees above the horizon
//!TYPE DYNAMIC float
//!MINIMUM -90.0
//!MAXIMUM 90.0
0.0

//!HOOK MAIN
//!BIND HOOKED
//!WIDTH OUTPUT.w
//!HEIGHT OUTPUT.h
//!DESC flat VR view

#define VR_PI 3.14159265358979
// Pixels read on each side of a place: 3 is spline36. 2 is spline16, for
// graphics chips that can't keep up: it reads less than half as many and
// shows fine detail a little weaker (docs/vr.md, "Measured").
#define VR_REACH 3
// At most this many of the file's pixels to one of the window's, each way: a
// whole 8K view in a window 200 wide has 15, a place near straight up or
// down in a 360 any number.
#define VR_WIDEST 16.0

// The spline's weight, `t` pixels away.
float vr_weight(float t)
{
#if VR_REACH == 3
    if (t < 1.0)
        return ((13.0 / 11.0 * t - 453.0 / 209.0) * t - 3.0 / 209.0) * t + 1.0;
    if (t < 2.0) {
        t -= 1.0;
        return ((-6.0 / 11.0 * t + 270.0 / 209.0) * t - 156.0 / 209.0) * t;
    }
    t -= 2.0;
    return t < 1.0 ? ((1.0 / 11.0 * t - 45.0 / 209.0) * t + 26.0 / 209.0) * t : 0.0;
#else
    if (t < 1.0)
        return ((t - 9.0 / 5.0) * t - 1.0 / 5.0) * t + 1.0;
    t -= 1.0;
    return t < 1.0 ? ((-1.0 / 3.0 * t + 4.0 / 5.0) * t - 7.0 / 15.0) * t : 0.0;
#endif
}

// The direction that the view looks in at `at` (0 to 1 from its top left
// corner): right, up, ahead.
vec3 vr_direction(vec2 at)
{
    float across = tan(radians(VR_ACROSS / 2.0));
    vec2 plane = vec2((at.x * 2.0 - 1.0) * across, (1.0 - at.y * 2.0) * across * VR_SHAPE);
    vec3 d = normalize(vec3(plane, 1.0));
    float yaw = radians(vr_yaw), pitch = radians(vr_pitch);
    float up = d.y * cos(pitch) + d.z * sin(pitch);
    float ahead = -d.y * sin(pitch) + d.z * cos(pitch);
    return vec3(d.x * cos(yaw) + ahead * sin(yaw), up, -d.x * sin(yaw) + ahead * cos(yaw));
}

// Where a sphere's or a lens's picture, `eye` pixels in size, has the
// direction `d`, in pixels.
vec2 vr_place(vec3 d, vec2 eye)
{
    vec2 uv;
    if (vr_projection == 2) {
        float off = length(d.xy);
        float r = atan(off, d.z) / radians(vr_fov);
        uv = off > 1e-7 ? vec2(0.5 + r * d.x / off, 0.5 - r * d.y / off) : vec2(0.5);
    } else {
        float round = vr_projection == 0 ? 2.0 * VR_PI : radians(vr_fov);
        uv = vec2(0.5 + atan(d.x, d.z) / round, 0.5 - asin(clamp(d.y, -1.0, 1.0)) / VR_PI);
    }
    return uv * eye - 0.5;
}

// The cube's face that the direction `d` goes through: which directions are
// right and down in its picture, and the one through its middle. `cell`: its
// column and row in the picture of one eye, a turned one upright. The plain
// cube has right, left, above; below, ahead, behind. YouTube's, even in
// angle, has left, ahead, right; below, behind, above, the lower row on its
// side, so that each row goes on from face to face.
mat3 vr_face(vec3 d, out vec2 cell)
{
    bool plain = vr_projection == 3;
    vec3 size = abs(d), across = vec3(1.0, 0.0, 0.0), down = vec3(0.0, -1.0, 0.0), middle;
    if (size.z >= size.x && size.z >= size.y) {
        middle = vec3(0.0, 0.0, d.z < 0.0 ? -1.0 : 1.0);
        cell = d.z < 0.0 ? (plain ? vec2(2.0, 1.0) : vec2(1.0, 1.0)) : (plain ? vec2(1.0, 1.0) : vec2(1.0, 0.0));
        across = vec3(middle.z, 0.0, 0.0);
    } else if (size.x >= size.y) {
        middle = vec3(d.x < 0.0 ? -1.0 : 1.0, 0.0, 0.0);
        cell = d.x < 0.0 ? (plain ? vec2(1.0, 0.0) : vec2(0.0, 0.0)) : (plain ? vec2(0.0, 0.0) : vec2(2.0, 0.0));
        across = vec3(0.0, 0.0, -middle.x);
    } else {
        middle = vec3(0.0, d.y < 0.0 ? -1.0 : 1.0, 0.0);
        cell = d.y < 0.0 ? vec2(0.0, 1.0) : (plain ? vec2(2.0, 0.0) : vec2(2.0, 1.0));
        down = vec3(0.0, 0.0, middle.y);
    }
    if (!plain && cell.y > 0.5) {
        across = size.z >= size.x && size.z >= size.y ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, middle.y);
        down = vec3(-1.0, 0.0, 0.0);
    }
    return mat3(across, down, middle);
}

// Where that face lies in the cube's picture, `eye` pixels in size: its left
// and top edge, its width and height. YouTube repeats two pixels round each
// row, which aren't of the cube.
vec4 vr_box(vec2 cell, vec2 eye)
{
    vec2 cells = vec2(3.0, 2.0);
    if (vr_projection == 3) {
        vec2 first = ceil(eye * cell / cells);
        return vec4(first, ceil(eye * (cell + 1.0) / cells) - first);
    }
    vec2 size = vec2((eye.x - 4.0) / 3.0, eye.y / 2.0 - 4.0);
    return vec4(2.0 + cell * vec2(size.x, eye.y / 2.0), size);
}

// Where the face has the direction `d`, in pixels; past its edge the place
// goes on evenly.
vec2 vr_on_face(vec3 d, mat3 face, vec4 box)
{
    vec3 seen = d * face;
    vec2 at = seen.xy / max(seen.z, 1e-3);
    at = vr_projection == 3 ? at / 2.0 : atan(at) * 2.0 / VR_PI;
    return box.xy + (at + 0.5) * box.zw - 0.5;
}

// The pixel that the cube has where `pixel` would be if the face went on.
// `box`: the face's, then that of the face which has the pixel.
vec2 vr_on_cube(vec2 pixel, mat3 face, inout vec4 box, vec2 eye)
{
    vec2 at = (pixel + 0.5 - box.xy) / box.zw - 0.5;
    if (max(abs(at.x), abs(at.y)) <= 0.5)
        return pixel;
    at = clamp(at, -0.95, 0.95);
    vec3 d = face * vec3(vr_projection == 3 ? at * 2.0 : tan(at * VR_PI / 2.0), 1.0);
    vec2 cell;
    face = vr_face(d, cell);
    box = vr_box(cell, eye);
    return clamp(floor(vr_on_face(d, face, box) + 0.5), ceil(box.xy - 0.5), floor(box.xy + box.zw - 0.5));
}

vec4 hook()
{
    vec2 eye = HOOKED_size;
    if (vr_stereo == 1)
        eye.x = floor(eye.x / 2.0);
    else if (vr_stereo == 2)
        eye.y = floor(eye.y / 2.0);
    bool turned = vr_projection == 5;   // a quarter to the right: read as if it were upright
    if (turned)
        eye = eye.yx;

    // How many of the file's pixels one of the window's covers, each way:
    // from here to the next one's place. Less than one counts as one.
    vec3 here = vr_direction(HOOKED_pos);
    vec3 beside = vr_direction(HOOKED_pos + vec2(1.0 / target_size.x, 0.0));
    vec3 under = vr_direction(HOOKED_pos + vec2(0.0, 1.0 / target_size.y));
    bool cube = vr_projection > 2;
    // A video has its colour at half its size, enlarged before this in the
    // picture as it lies: so many pixels inside a face's edge have some of the
    // colour of the face beside it there. YouTube's two repeated pixels keep
    // most of it out.
    float runs = vr_projection == 3 ? 3.0 : 1.0;
    mat3 face = mat3(1.0);
    vec4 box = vec4(0.0);
    vec2 place, right, below;
    if (cube) {
        vec2 cell;
        face = vr_face(here, cell);
        box = vr_box(cell, eye);
        place = vr_on_face(here, face, box);
        right = vr_on_face(beside, face, box) - place;
        below = vr_on_face(under, face, box) - place;
    } else {
        place = vr_place(here, eye);
        right = vr_place(beside, eye) - place;
        below = vr_place(under, eye) - place;
    }
    if (vr_projection == 0) {
        // Across the seam of a whole sphere, the short way.
        right.x -= eye.x * floor(right.x / eye.x + 0.5);
        below.x -= eye.x * floor(below.x / eye.x + 0.5);
    }
    vec2 wide = clamp(sqrt(right * right + below * below), 1.0, VR_WIDEST);
    float light = clamp(max(wide.x, wide.y) - 1.0, 0.0, 1.0);

    vec2 reach = float(VR_REACH) * wide;
    ivec2 first = ivec2(ceil(place - reach)), last = ivec2(floor(place + reach));
    vec4 sum = vec4(0.0), lit = vec4(0.0), low = vec4(1e6), high = vec4(-1e6);
    float all = 0.0;
    for (int j = first.y; j <= last.y; j++) {
        float y = clamp(float(j), 0.0, eye.y - 1.0);
        float wy = vr_weight(abs(float(j) - place.y) / wide.y);
        for (int i = first.x; i <= last.x; i++) {
            // A whole sphere goes on at its other side.
            vec2 inner = vec2(0.0);
            bool within = true;
            vec2 at = vec2(vr_projection == 0 ? mod(float(i) + eye.x, eye.x) : clamp(float(i), 0.0, eye.x - 1.0), y);
            if (cube) {
                vec4 on = box;
                at = vr_on_cube(vec2(i, j), face, on, eye);
                inner = clamp(at, ceil(on.xy - 0.5) + runs, floor(on.xy + on.zw - 0.5) - runs);
                within = at == inner;
                if (turned) {
                    at = vec2(at.y, eye.x - 1.0 - at.x);
                    inner = vec2(inner.y, eye.x - 1.0 - inner.x);
                }
            }
            float w = wy * vr_weight(abs(float(i) - place.x) / wide.x);
            vec4 pixel = HOOKED_tex((at + 0.5) / HOOKED_size);
            if (!within) {
                // Its own brightness, the colour of the nearest one inside.
                vec4 clean = HOOKED_tex((inner + 0.5) / HOOKED_size);
                pixel.rgb = clean.rgb + dot(pixel.rgb - clean.rgb, vec3(0.2126, 0.7152, 0.0722));
            }
            sum += w * pixel;
            if (light > 0.0)
                lit += w * linearize(pixel);
            all += w;
            if (abs(float(i) - place.x) < wide.x && abs(float(j) - place.y) < wide.y) {
                low = min(low, pixel);
                high = max(high, pixel);
            }
        }
    }
    sum /= all;
    if (light > 0.0)
        sum = mix(sum, delinearize(max(lit / all, 0.0)), light);
    return clamp(sum, low, high);
}
)";

QByteArray shader()
{
    QByteArray text(kShader);
    text.replace("VR_ACROSS", QByteArray::number(vrview::kAcrossDegrees, 'f', 3));
    text.replace("VR_SHAPE", QByteArray::number(double(vrview::kShapeH) / vrview::kShapeW, 'f', 9));
    return text;
}

} // namespace

bool rendererHasIt()
{
    return (g_forTest || (mpv_client_api_version() >= MPV_MAKE_VERSION(2, 7) && !g_rendererSimple)) && !g_refused;
}

void setRendererSimple(bool simple)
{
    g_rendererSimple = simple;
}

bool saysItWontDraw(const char *prefix, const char *text)
{
    // The renderer is libplacebo, whose own words these are (renderer.c,
    // v7.387.0, that the Windows and macOS builds have): the first two as it
    // turns a shader off, the others as it turns all of them off, for want
    // of a texture to draw them into. Each once, as it does; then it leaves
    // them out and says no more.
    if (!std::strstr(prefix, "libplacebo"))
        return false;
    constexpr const char *kWords[] = {
        "Failed executing hook, disabling",
        "Failed dispatching shader prior to hook!",
        "Found no renderable FBO format!",
        "Failed creating FBO texture! Disabling advanced rendering",
        "Failed dispatching plane merging shader, disabling FBOs!",
    };
    return std::any_of(std::begin(kWords), std::end(kWords),
                       [text](const char *words) { return std::strstr(text, words) != nullptr; });
}

bool refused()
{
    return g_refused;
}

void setRefused(bool refused)
{
    g_refused = refused;
}

void setForTest(bool draws)
{
    g_forTest = draws;
}

bool usedBy(mpv_handle *client)
{
    if (!rendererHasIt())
        return false;
    if (g_forTest)
        return !file().isEmpty();
    char *vo = mpv_get_property_string(client, "vo");
    char *simple = mpv_get_property_string(client, "gpu-dumb-mode");
    const bool renders = vo && std::strncmp(vo, "libmpv", 6) == 0 && !(simple && std::strcmp(simple, "yes") == 0);
    mpv_free(vo);
    mpv_free(simple);
    return renders && !file().isEmpty();
}

bool knows(vrview::Projection projection)
{
    return numberOf(projection) >= 0;
}

QString file()
{
    // Looked for at each use, and written again if it has gone: a cleaner
    // can empty the temporary folder while the player stays open for days,
    // as macOS's and Windows' own do with files left there that long. mpv
    // would then show the frame in the view's shape, squashed, with the view
    // said to be on. mpv's renderer keeps each shader it read, by its path,
    // while it lives, and one it found missing too: so it is there before
    // each use, and under a new name each time it is written, should mpv
    // have looked for the last one just after it went. (That one is gone by
    // then: the folder never holds more than one.)
    static std::mutex mutex;
    static std::unique_ptr<QTemporaryDir> dir;
    static QString path;   // the last one written
    static int number = 0;
    const std::lock_guard<std::mutex> lock(mutex);
    if (!dir)
        dir = std::make_unique<QTemporaryDir>();
    if (QFile::exists(path))
        return path;
    QFile out(dir->filePath(QStringLiteral("flat-vr-view-%1.glsl").arg(++number)));
    const QByteArray text = shader();
    if (dir->isValid() && QDir().mkpath(dir->path()) && out.open(QIODevice::WriteOnly) && out.write(text) == text.size()
        && out.flush()) {
        path = out.fileName();
        return path;
    }
    qWarning("VR: could not write the flat view's shader (%s): drawn by the filter", qPrintable(out.errorString()));
    out.remove();   // not a part of it, for mpv to read
    return {};
}

QString options(const vrview::Layout &layout, const QSize &frame, const vrview::Look &look)
{
    if (frame.isEmpty() || !knows(layout.projection))
        return {};
    const int stereo = layout.stereo == vrview::Stereo::SideBySide  ? 1
                       : layout.stereo == vrview::Stereo::TopBottom ? 2
                                                                    : 0;
    const auto number = [](double v) { return QString::number(v, 'f', 3); };
    const auto one = [](const char *name, const QString &value) {
        return QLatin1String(name) + QLatin1Char('=') + value;
    };
    return QStringList{one(kProjection, QString::number(numberOf(layout.projection))),
                       one(kStereo, QString::number(stereo)),
                       one(kFov, number(layout.fov > 0 ? layout.fov : 180.0)),
                       one(kYaw, number(look.yaw)),
                       one(kPitch, number(look.pitch))}
        .join(QLatin1Char(','));
}

QString aspect()
{
    return QStringLiteral("%1:%2").arg(vrview::kShapeW).arg(vrview::kShapeH);
}

vrview::Layout layoutOf(const QVariantMap &options)
{
    bool ok = false;
    const int projection = options.value(QLatin1String(kProjection)).toInt(&ok);
    if (!ok || projection < 0 || projection >= int(std::size(kProjections)))
        return {};
    vrview::Layout layout;
    layout.projection = kProjections[projection];
    const int stereo = options.value(QLatin1String(kStereo)).toInt();
    layout.stereo = stereo == 1 ? vrview::Stereo::SideBySide : stereo == 2 ? vrview::Stereo::TopBottom : vrview::Stereo::Mono;
    // In thousandths, as options() wrote it.
    const double fov = std::round(options.value(QLatin1String(kFov)).toDouble() * 1000) / 1000;
    if (layout.projection == vrview::Projection::Fisheye || (layout.projection == vrview::Projection::HalfEquirect && fov != 180))
        layout.fov = fov;
    return layout;
}

QSize shownSize(const QSize &frame)
{
    if (frame.width() <= 0 || frame.height() <= 0)
        return {};
    // As mpv counts it: the pixels' shape that gives the frame the view's,
    // then the wide ones wider or the tall ones taller, cut down to whole
    // pixels (mp_image_params_get_dsize()).
    const qint64 across = qint64(vrview::kShapeW) * frame.height(), down = qint64(vrview::kShapeH) * frame.width();
    return across > down ? QSize(int(frame.width() * across / down), frame.height())
                         : QSize(frame.width(), int(frame.height() * down / across));
}

QSize viewSize(const vrview::Layout &layout, const QSize &frame)
{
    const QSize flat = vrview::flatSize(layout, frame);
    return flat.isValid() && rendererHasIt() && knows(layout.projection) ? shownSize(frame) : flat;
}

} // namespace vrshader
