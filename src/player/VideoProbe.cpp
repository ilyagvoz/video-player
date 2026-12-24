// VideoProbe.h: Matroska and WebM here; QuickTime and MP4 through
// AVFoundation (VideoProbe.mm, macOS).
#include "VideoProbe.h"

#include "CloudFiles.h"
#include "ContainerCrop.h"
#include "DiskLooks.h"
#include "VrFinder.h"
#include "VrShader.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMetaObject>
#include <QObject>
#include <QPointer>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace videoprobe {

#ifdef Q_OS_MACOS
struct QuickTimeTrack {
    QSize stored;
    qint64 across = 0;
    qint64 down = 0;
    bool sideways = false;
};
QuickTimeTrack quickTimeTrack(const QString &path);   // VideoProbe.mm
#endif

namespace {

std::function<QSize(const QString &)> g_forTest;

/// Turned, then its pixels made square by widening wide ones and heightening
/// tall ones, in whole pixels cut down: as mpv counts them
/// (mp_image_params_get_dsize()). `across` over `down`: the pixels' shape,
/// wide over high (0: square).
QSize asMpvShows(QSize size, bool sideways, qint64 across, qint64 down)
{
    if (sideways)
        size.transpose();
    if (across > 0 && down > 0 && across > down)
        size.setWidth(int(size.width() * across / down));
    else if (across > 0 && down > 0 && across < down)
        size.setHeight(int(size.height() * down / across));
    return size.width() > 0 && size.height() > 0 ? size : QSize();
}

/// mpv's way with a Matroska file (demux_mkv.c): the pixels' shape is the
/// display size over the whole stored frame, the part shown is the frame
/// less its PixelCrop, and ProjectionPoseRoll turns it.
QSize matroskaSize(const QString &path)
{
    const containercrop::MatroskaPicture p = containercrop::matroskaPictureOf(path);
    if (!p.frame.isValid() || !p.shown.isValid())
        return {};
    const bool sideways = std::lround(p.roll / 90.0) % 2 != 0;
    // A VR picture shows as its flat view, in square pixels (VrView.h),
    // unless the viewer chose to see it as stored (VrFinder.h).
    if (const QSize flat = vrshader::viewSize(vrview::opensWith(p.vr, path, p.frame, p.shown.size()), p.shown.size());
        flat.isValid())
        return asMpvShows(flat, sideways, 0, 0);
    // DisplayUnit 0 is pixels and 3 an aspect ratio: the same shape either
    // way. The others (centimetres, inches, unknown) aren't read for one.
    const bool usable = p.displayUnit == 0 || p.displayUnit == 3;
    const qint64 dw = usable && p.display.width() > 0 ? p.display.width() : p.frame.width();
    const qint64 dh = usable && p.display.height() > 0 ? p.display.height() : p.frame.height();
    return asMpvShows(p.shown.size(), sideways, dw * p.frame.height(), dh * p.frame.width());
}

#ifdef Q_OS_MACOS
QSize quickTimeSize(const QString &path)
{
    const QuickTimeTrack track = quickTimeTrack(path);
    if (!track.stored.isValid())
        return {};
    // The part shown, as the player cuts it: AVFoundation doesn't apply a
    // clean aperture to the size it gives (ContainerCrop.h).
    const containercrop::Header header = containercrop::headerOf(path);
    const containercrop::Crop &crop = header.crop;
    const QSize shown = crop.isValid() && crop.frame == track.stored ? crop.rect.size() : track.stored;
    // A VR picture shows as its flat view, in square pixels (VrView.h),
    // unless the viewer chose to see it as stored (VrFinder.h).
    if (const QSize flat = vrshader::viewSize(vrview::opensWith(header.vr, path, header.frame, shown), shown); flat.isValid())
        return asMpvShows(flat, track.sideways, 0, 0);
    return asMpvShows(shown, track.sideways, track.across, track.down);
}
#endif

/// The header read, on the look's own thread.
QSize readHeader(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("mkv") || suffix == QLatin1String("webm") || suffix == QLatin1String("mk3d")
        || suffix == QLatin1String("webmv"))
        return matroskaSize(path);
#ifdef Q_OS_MACOS
    static const QStringList kQuickTime = {QStringLiteral("mov"), QStringLiteral("mp4"), QStringLiteral("m4v"),
                                           QStringLiteral("qt"),  QStringLiteral("3gp"), QStringLiteral("3g2")};
    if (kQuickTime.contains(suffix))
        return quickTimeSize(path);
#endif
    return {};
}

bool mayRead(const QString &path)
{
    return !path.isEmpty() && !path.contains(QLatin1String("://"));
}

} // namespace

QSize displaySize(const QString &path, int timeoutMs)
{
    if (g_forTest)
        return g_forTest(path);
    if (!mayRead(path))
        return {};
    struct Answer {
        std::mutex mutex;
        std::condition_variable done;
        bool ready = false;
        QSize size;
    };
    const auto answer = std::make_shared<Answer>();
    disklooks::start(disklooks::kPictureSizeName, [answer, path] {
        const QSize size = cloudfiles::isCloudOnly(path) ? QSize() : readHeader(path);
        {
            const std::lock_guard<std::mutex> lock(answer->mutex);
            answer->ready = true;
            answer->size = size;
        }
        answer->done.notify_all();
    });
    std::unique_lock<std::mutex> lock(answer->mutex);
    if (!answer->done.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return answer->ready; }))
        return {};
    return answer->size;
}

void displaySizeLater(const QString &path, QObject *context, std::function<void(const QSize &)> done)
{
    if (g_forTest || !mayRead(path)) {
        const QSize size = g_forTest ? g_forTest(path) : QSize();
        QMetaObject::invokeMethod(context, [done, size] { done(size); }, Qt::QueuedConnection);
        return;
    }
    QPointer<QObject> guard(context);
    disklooks::start(disklooks::kPictureSizeName, [guard, path, done] {
        const QSize size = cloudfiles::isCloudOnly(path) ? QSize() : readHeader(path);
        // Through the application object, which outlives any window:
        // `context` may be gone by now.
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [guard, done, size] {
                if (guard)
                    done(size);
            },
            Qt::QueuedConnection);
    });
}

void setForTest(std::function<QSize(const QString &)> displaySize)
{
    g_forTest = std::move(displaySize);
}

} // namespace videoprobe
