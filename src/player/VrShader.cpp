#include "VrShader.h"

#include <mpv/client.h>

#include <QDir>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>

#include <atomic>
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
constexpr char kWidth[] = "vr_width";
constexpr char kHeight[] = "vr_height";

// For each point of the view: the direction it looks in (as VrView.cpp's
// inPicture(): tilted, then turned about the up axis), where the picture of
// one eye has that direction, and the sixteen pixels around that place,
// weighted by spline16, the filter's interpolation too (docs/vr.md).
// Read within the eye's half: at its edge, never the other eye's pixels.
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
//!DESC degrees across a fisheye's circle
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

//!PARAM vr_width
//!TYPE DYNAMIC int
//!MINIMUM 2
//!MAXIMUM 16384
1920

//!PARAM vr_height
//!TYPE DYNAMIC int
//!MINIMUM 2
//!MAXIMUM 16384
1080

//!HOOK MAIN
//!BIND HOOKED
//!WIDTH vr_width
//!HEIGHT vr_height
//!DESC flat VR view

#define VR_PI 3.14159265358979

vec4 vr_weights(float t)
{
    // spline16, at 1+t, t, 1-t and 2-t from the pixels around.
    float s = 1.0 - t;
    return vec4(((-1.0 / 3.0 * t + 4.0 / 5.0) * t - 7.0 / 15.0) * t,
                ((t - 9.0 / 5.0) * t - 1.0 / 5.0) * t + 1.0,
                ((s - 9.0 / 5.0) * s - 1.0 / 5.0) * s + 1.0,
                ((-1.0 / 3.0 * s + 4.0 / 5.0) * s - 7.0 / 15.0) * s);
}

vec4 hook()
{
    vec2 at = HOOKED_pos;
    float across = tan(radians(VR_ACROSS / 2.0));
    vec2 plane = vec2((at.x * 2.0 - 1.0) * across, (1.0 - at.y * 2.0) * across * VR_SHAPE);
    vec3 d = normalize(vec3(plane, 1.0));
    float yaw = radians(vr_yaw), pitch = radians(vr_pitch);
    float up = d.y * cos(pitch) + d.z * sin(pitch);
    float ahead = -d.y * sin(pitch) + d.z * cos(pitch);
    d = vec3(d.x * cos(yaw) + ahead * sin(yaw), up, -d.x * sin(yaw) + ahead * cos(yaw));

    // Where one eye's picture has it, 0 to 1 from its top left corner.
    vec2 uv;
    if (vr_projection == 2) {
        float off = length(d.xy);
        float r = atan(off, d.z) / radians(vr_fov);
        uv = off > 1e-7 ? vec2(0.5 + r * d.x / off, 0.5 - r * d.y / off) : vec2(0.5);
    } else {
        float round = vr_projection == 0 ? 2.0 * VR_PI : VR_PI;
        uv = vec2(0.5 + atan(d.x, d.z) / round, 0.5 - asin(clamp(d.y, -1.0, 1.0)) / VR_PI);
    }

    vec2 eye = HOOKED_size;
    if (vr_stereo == 1)
        eye.x = floor(eye.x / 2.0);
    else if (vr_stereo == 2)
        eye.y = floor(eye.y / 2.0);

    vec2 place = uv * eye - 0.5;
    vec2 base = floor(place);
    vec4 wx = vr_weights(place.x - base.x), wy = vr_weights(place.y - base.y);
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; j++) {
        float y = clamp(base.y + float(j - 1), 0.0, eye.y - 1.0);
        vec4 row = vec4(0.0);
        for (int i = 0; i < 4; i++) {
            float x = base.x + float(i - 1);
            // A whole sphere goes on at its other side.
            x = vr_projection == 0 ? mod(x + eye.x, eye.x) : clamp(x, 0.0, eye.x - 1.0);
            row += wx[i] * HOOKED_tex((vec2(x, y) + 0.5) / HOOKED_size);
        }
        sum += wy[j] * row;
    }
    return sum;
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
    const QSize view = vrview::flatSize(layout, frame);
    if (!view.isValid() || !knows(layout.projection))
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
                       one(kFov, number(layout.projection == vrview::Projection::Fisheye ? layout.fov : 180.0)),
                       one(kYaw, number(look.yaw)),
                       one(kPitch, number(look.pitch)),
                       one(kWidth, QString::number(view.width())),
                       one(kHeight, QString::number(view.height()))}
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
    if (layout.projection == vrview::Projection::Fisheye)
        layout.fov = options.value(QLatin1String(kFov)).toDouble();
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
