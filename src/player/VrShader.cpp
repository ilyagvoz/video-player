#include "VrShader.h"

#include <mpv/client.h>

#include <QDir>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>

#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

namespace vrshader {

namespace {

std::atomic<bool> g_rendererSimple{false};   // setRendererSimple()

// The parameters' names, also in the shader below.
constexpr char kProjection[] = "vr_projection";
constexpr char kStereo[] = "vr_stereo";
constexpr char kFov[] = "vr_fov";
constexpr char kYaw[] = "vr_yaw";
constexpr char kPitch[] = "vr_pitch";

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
constexpr char kShader[] = R"(//!PARAM vr_projection
//!DESC 0: whole sphere, 1: half sphere, 2: fisheye
//!TYPE DYNAMIC int
//!MINIMUM 0
//!MAXIMUM 2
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

// Where the picture of one eye, `eye` pixels in size, has what the view
// shows at `at` (0 to 1 from its top left corner), in pixels.
vec2 vr_place(vec2 at, vec2 eye)
{
    float across = tan(radians(VR_ACROSS / 2.0));
    vec2 plane = vec2((at.x * 2.0 - 1.0) * across, (1.0 - at.y * 2.0) * across * VR_SHAPE);
    vec3 d = normalize(vec3(plane, 1.0));
    float yaw = radians(vr_yaw), pitch = radians(vr_pitch);
    float up = d.y * cos(pitch) + d.z * sin(pitch);
    float ahead = -d.y * sin(pitch) + d.z * cos(pitch);
    d = vec3(d.x * cos(yaw) + ahead * sin(yaw), up, -d.x * sin(yaw) + ahead * cos(yaw));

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

vec4 hook()
{
    vec2 eye = HOOKED_size;
    if (vr_stereo == 1)
        eye.x = floor(eye.x / 2.0);
    else if (vr_stereo == 2)
        eye.y = floor(eye.y / 2.0);

    // How many of the file's pixels one of the window's covers, each way:
    // from here to the next one's place. Less than one counts as one.
    vec2 place = vr_place(HOOKED_pos, eye);
    vec2 right = vr_place(HOOKED_pos + vec2(1.0 / target_size.x, 0.0), eye) - place;
    vec2 below = vr_place(HOOKED_pos + vec2(0.0, 1.0 / target_size.y), eye) - place;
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
            float x = vr_projection == 0 ? mod(float(i) + eye.x, eye.x) : clamp(float(i), 0.0, eye.x - 1.0);
            float w = wy * vr_weight(abs(float(i) - place.x) / wide.x);
            vec4 pixel = HOOKED_tex((vec2(x, y) + 0.5) / HOOKED_size);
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
    return mpv_client_api_version() >= MPV_MAKE_VERSION(2, 7) && !g_rendererSimple;
}

void setRendererSimple(bool simple)
{
    g_rendererSimple = simple;
}

bool usedBy(mpv_handle *client)
{
    if (!rendererHasIt())
        return false;
    char *vo = mpv_get_property_string(client, "vo");
    char *simple = mpv_get_property_string(client, "gpu-dumb-mode");
    const bool renders = vo && std::strncmp(vo, "libmpv", 6) == 0 && !(simple && std::strcmp(simple, "yes") == 0);
    mpv_free(vo);
    mpv_free(simple);
    return renders && !file().isEmpty();
}

bool knows(vrview::Projection projection)
{
    return projection == vrview::Projection::Equirect || projection == vrview::Projection::HalfEquirect
           || projection == vrview::Projection::Fisheye;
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
    const int projection = layout.projection == vrview::Projection::Equirect       ? 0
                           : layout.projection == vrview::Projection::HalfEquirect ? 1
                                                                                   : 2;
    const int stereo = layout.stereo == vrview::Stereo::SideBySide  ? 1
                       : layout.stereo == vrview::Stereo::TopBottom ? 2
                                                                    : 0;
    const auto number = [](double v) { return QString::number(v, 'f', 3); };
    const auto one = [](const char *name, const QString &value) {
        return QLatin1String(name) + QLatin1Char('=') + value;
    };
    return QStringList{one(kProjection, QString::number(projection)),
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
    if (!ok)
        return {};
    vrview::Layout layout;
    layout.projection = projection == 0   ? vrview::Projection::Equirect
                        : projection == 1 ? vrview::Projection::HalfEquirect
                                          : vrview::Projection::Fisheye;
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
