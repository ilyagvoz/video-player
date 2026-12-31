#include "WindowSizing.h"

#include "NativePixels.h"

#include <QGuiApplication>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace sizing {

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------

Screen withNativePixels(const Screen &screen, const QRect &nativeGeometry, const QRect &nativeAvailable)
{
    const qreal dpr = screen.devicePixelRatio;
    if (!(dpr > 0) || nativeGeometry.isEmpty() || nativeAvailable.isEmpty()
        || !nativeGeometry.contains(nativeAvailable) || nativeGeometry.topLeft() != screen.geometry.topLeft())
        return screen;
    // Qt's logical size of a side is the physical one scaled and rounded.
    const auto roundsTo = [dpr](int physical, int logical) {
        return std::abs(physical / dpr - logical) <= 0.5 + 1e-9;
    };
    if (!roundsTo(nativeGeometry.width(), screen.geometry.width())
        || !roundsTo(nativeGeometry.height(), screen.geometry.height())
        || !roundsTo(nativeAvailable.width(), screen.available.width())
        || !roundsTo(nativeAvailable.height(), screen.available.height()))
        return screen;
    // The free area's corner as a window's place is scaled: from the
    // screen's corner (QHighDpi::scale()).
    const QPoint origin = nativeGeometry.topLeft();
    const QPoint corner = origin + (nativeAvailable.topLeft() - origin) * (qreal(1) / dpr);
    if (screen.available.topLeft() != corner && screen.available.topLeft() != nativeAvailable.topLeft())
        return screen;
    Screen out = screen;
    out.nativeGeometry = nativeGeometry;
    out.nativeAvailable = nativeAvailable;
    out.available = QRect(corner, screen.available.size());
    return out;
}

bool hasNativePixels(const Screen &screen)
{
    return !screen.nativeGeometry.isEmpty() && !screen.nativeAvailable.isEmpty();
}

namespace {

// The window system's physical pixels for the screen, where it tells them.
Screen addNativePixels(const Screen &screen)
{
    QRect monitor, workArea;
    if (!native::monitorPixels(screen.geometry.topLeft(), &monitor, &workArea))
        return screen;
    return withNativePixels(screen, monitor, workArea);
}

} // namespace

Screen screenFromQt(const QScreen &screen, bool primary)
{
    Screen s;
    s.name = screen.name();
    s.geometry = screen.geometry();
    s.available = screen.availableGeometry();
    s.devicePixelRatio = screen.devicePixelRatio();
    s.primary = primary;
    return addNativePixels(s);
}

Screens currentScreens()
{
    Screens out;
    const QScreen *primary = QGuiApplication::primaryScreen();
    const QList<QScreen *> screens = QGuiApplication::screens();
    for (const QScreen *screen : screens)
        out.append(screenFromQt(*screen, screen == primary));
    return out;
}

namespace {

qint64 rectArea(const QRect &r)
{
    return r.isEmpty() ? 0 : qint64(r.width()) * r.height();
}

// Squared distance from point (x2/2, y2/2) to rectangle r, in doubled
// coordinates so a rectangle's exact centre stays an integer.
qint64 distance2(qint64 x2, qint64 y2, const QRect &r)
{
    const qint64 l = 2 * qint64(r.x()), t = 2 * qint64(r.y());
    const qint64 rr = l + 2 * qint64(r.width()), b = t + 2 * qint64(r.height());
    const qint64 dx = x2 < l ? l - x2 : (x2 > rr ? x2 - rr : 0);
    const qint64 dy = y2 < t ? t - y2 : (y2 > b ? y2 - b : 0);
    return dx * dx + dy * dy;
}

} // namespace

int screenIndexFor(const QRect &frame, const Screens &screens)
{
    if (screens.isEmpty())
        return -1;
    const qint64 cx2 = 2 * qint64(frame.x()) + frame.width();
    const qint64 cy2 = 2 * qint64(frame.y()) + frame.height();

    int best = -1;
    qint64 bestArea = 0;
    bool bestHoldsCentre = false;
    for (int i = 0; i < screens.size(); ++i) {
        const qint64 a = rectArea(frame.intersected(screens[i].geometry));
        if (a == 0)
            continue;
        const bool holdsCentre = distance2(cx2, cy2, screens[i].geometry) == 0;
        if (a > bestArea || (a == bestArea && holdsCentre && !bestHoldsCentre)) {
            best = i;
            bestArea = a;
            bestHoldsCentre = holdsCentre;
        }
    }
    if (best >= 0)
        return best;

    // Overlaps nothing (off-screen, or an empty rectangle): nearest screen.
    qint64 bestDist = std::numeric_limits<qint64>::max();
    for (int i = 0; i < screens.size(); ++i) {
        const qint64 d = distance2(cx2, cy2, screens[i].geometry);
        if (d < bestDist) {
            best = i;
            bestDist = d;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// Rule 1
// ---------------------------------------------------------------------------

double fittedScale(const QSize &video, const QSize &area)
{
    if (video.isEmpty() || area.isEmpty())
        return 0.0;
    return std::min(double(area.width()) / video.width(),
                    double(area.height()) / video.height());
}

QRect fittedVideoRect(const QSize &video, const QRect &area)
{
    const double scale = fittedScale(video, area.size());
    if (scale <= 0.0)
        return {};
    const int w = std::clamp(int(std::lround(video.width() * scale)), 1, area.width());
    const int h = std::clamp(int(std::lround(video.height() * scale)), 1, area.height());
    return QRect(area.x() + (area.width() - w) / 2, area.y() + (area.height() - h) / 2, w, h);
}

// ---------------------------------------------------------------------------
// mpv's picture
// ---------------------------------------------------------------------------

QSize framebufferSize(const QSize &logical, qreal dpr)
{
    return QSize(qRound(logical.width() * dpr), qRound(logical.height() * dpr));
}

namespace {

// aspect_calc_panscan() from mpv's video/out/aspect.c with panscan 0,
// unscaled off and monitor_par 1. mpv computes in float and truncates; the
// named float locals keep every step rounded to float, as in mpv's build.
//
// Licence: mpvScaledSize() and mpvPlace() are adapted from that file, part of
// mpv, and stay under its licence, the GNU Lesser General Public License,
// version 2.1 or later (packaging/third-party/texts/common/LGPL-2.1.txt), not
// the MIT licence of the rest of this file. mpv: https://mpv.io, its authors
// in its git history.
QSize mpvScaledSize(int dw, int dh, int sourceHeight, int winW, int winH)
{
    int fwidth = winW;
    const float wq = float(winW) / float(dw);
    const float wh = wq * float(dh);
    int fheight = int(double(wh));
    if (fheight > winH || fheight < sourceHeight) {
        const float hq = float(winH) / float(dh);
        const float hw = hq * float(dw);
        const int tmpw = int(double(hw));
        if (tmpw <= winW) {
            fheight = winH;
            fwidth = tmpw;
        }
    }
    return {fwidth, fheight};
}

// mpv's src_dst_split_scaling() (same file, same licence) along one axis with
// zoom 0, scale 1, pan 0, align centre, recenter off: returns [start, end)
// clipped to [0, size).
std::pair<int, int> mpvPlace(int size, int scaled)
{
    scaled = std::max(scaled, 1);
    int start = int(float(size - scaled) * 0.5f);
    int end = start + scaled;
    start = std::max(start, 0);
    end = std::min(end, size);
    if (start >= end) {
        start = 0;
        end = 1;
    }
    return {start, end};
}

// The picture size mpv computes for the framebuffer, before clipping to it
// (src_dst_split_scaling() makes each side at least 1).
QSize mpvPictureSize(const QSize &video, const QSize &framebuffer, int sourceHeight)
{
    const int srcH = sourceHeight > 0 ? sourceHeight : video.height();
    const QSize scaled = mpvScaledSize(video.width(), video.height(), srcH,
                                       framebuffer.width(), framebuffer.height());
    return QSize(std::max(scaled.width(), 1), std::max(scaled.height(), 1));
}

bool validInput(const QSize &video, const QSize &framebuffer)
{
    return !video.isEmpty() && !framebuffer.isEmpty();
}

} // namespace

QRect mpvPictureRect(const QSize &video, const QSize &framebuffer, int sourceHeight)
{
    if (!validInput(video, framebuffer))
        return {};
    const QSize scaled = mpvPictureSize(video, framebuffer, sourceHeight);
    const auto [left, right] = mpvPlace(framebuffer.width(), scaled.width());
    const auto [top, bottom] = mpvPlace(framebuffer.height(), scaled.height());
    return QRect(left, top, right - left, bottom - top);
}

bool mpvFillsFramebuffer(const QSize &video, const QSize &framebuffer, int sourceHeight)
{
    return validInput(video, framebuffer)
        && mpvPictureSize(video, framebuffer, sourceHeight) == framebuffer;
}

// ---------------------------------------------------------------------------
// Rule 2
// ---------------------------------------------------------------------------

namespace {

struct AreaSearch
{
    QSize area;
    bool exact = false;
};

// The bar-free logical video area for the Fit button, within `max`.
//
// One side (the "limiting" side) is limited by `max`; the other follows from
// the aspect ratio. The limiting side is made as long as possible, walking
// down from its maximum by at most fitSearchRange(dpr). At each length, mpv fills
// a small range of other-side sizes (it stretches the picture by up to one
// physical pixel); of those, the one closest to the video's true shape wins,
// the larger on a tie.
// Whether the window system makes a client area of logical size `client`
// at exactly that physical size (FitRequest::logicalPixelSteps).
bool reachable(const QSize &client, qreal dpr, int step)
{
    if (step <= 1)
        return true;
    const QSize physical = framebufferSize(client, dpr);
    return physical.width() % step == 0 && physical.height() % step == 0;
}

AreaSearch largestFilledArea(const QSize &video, int sourceHeight, const QSize &max, qreal dpr,
                             const QMargins &chrome, int step)
{
    const double aspect = double(video.width()) / video.height();
    // The free area is relatively wider than the video: height limits.
    const bool heightBound = double(max.width()) / max.height() >= aspect;
    const int boundMax = heightBound ? max.height() : max.width();
    const int otherMax = heightBound ? max.width() : max.height();
    // With size steps only every other size or so is made: look as far in
    // steps as without them in pixels.
    const int boundMin = std::max(1, boundMax - fitSearchRange(dpr) * step);
    // How far (logical px) from the ideal other side mpv may still fill:
    // up to one physical pixel of the limiting side, times the aspect ratio,
    // plus rounding to physical pixels. Generous; the check below is exact.
    const double factor = heightBound ? aspect : 1.0 / aspect;
    const double spread = (2.0 * factor + 2.0) / dpr + 2.0;

    AreaSearch best;
    for (int b = boundMax; b >= boundMin; --b) {
        const double ideal = heightBound ? b * aspect : b / aspect;
        const int lo = std::max(1, int(std::floor(ideal - spread)));
        const int hi = std::min(otherMax, int(std::ceil(ideal + spread)));
        double bestDeviation = std::numeric_limits<double>::infinity();
        for (int o = hi; o >= lo; --o) {
            const double deviation = std::abs(o - ideal);
            if (deviation >= bestDeviation)
                continue;
            const QSize candidate = heightBound ? QSize(o, b) : QSize(b, o);
            if (reachable(candidate.grownBy(chrome), dpr, step)
                && mpvFillsFramebuffer(video, framebufferSize(candidate, dpr), sourceHeight)) {
                best = {candidate, true};
                bestDeviation = deviation;
            }
        }
        if (best.exact)
            return best;
    }

    // No bar-free size this close (some videos at 200 % or 300 % scaling,
    // where only every other physical size exists). Take the full size and,
    // of the sizes around the ideal shape, the one whose bar is thinnest.
    // With a size step (X11), a size the window system makes exactly comes
    // first: one it would cut down gets a thicker bar than planned. So the
    // length goes down by at most a step to find one.
    int thinnest = std::numeric_limits<int>::max();
    for (int b = boundMax; b >= std::max(1, boundMax - step + 1); --b) {
        const double ideal = heightBound ? b * aspect : b / aspect;
        for (int o = std::min(otherMax, int(std::ceil(ideal)) + 1);
             o >= std::max(1, int(std::floor(ideal)) - 1); --o) {
            const QSize candidate = heightBound ? QSize(o, b) : QSize(b, o);
            const QSize fb = framebufferSize(candidate, dpr);
            const QSize picture = mpvPictureSize(video, fb, sourceHeight);
            const int bar = std::abs(fb.width() - picture.width()) + std::abs(fb.height() - picture.height())
                + (reachable(candidate.grownBy(chrome), dpr, step) ? 0 : 1000);
            if (bar < thinnest) {
                thinnest = bar;
                best.area = candidate;
            }
        }
        if (thinnest < 1000)
            break;
    }
    best.exact = false;
    return best;
}

int clampStart(int start, int length, int areaStart, int areaLength)
{
    // Too large to fit: keep the top/left edge (title bar, window buttons) visible.
    if (length >= areaLength)
        return areaStart;
    return std::clamp(start, areaStart, areaStart + areaLength - length);
}

// v / 2 rounded down (C++ division rounds toward zero).
qint64 floorHalf(qint64 v)
{
    return v >= 0 ? v / 2 : -((-v + 1) / 2);
}

} // namespace

int fitSearchRange(qreal dpr)
{
    // Qt reports the scaling as set (1.75 exactly at 175 %), so a whole
    // ratio compares equal to its rounding.
    return qFuzzyCompare(dpr, qreal(qRound(dpr))) ? kFitSearchRange : kFitSearchRangeFractional;
}

QMargins visibleFrame(const QMargins &frameMargins, const QMargins &hiddenFrame)
{
    return QMargins(std::max(0, frameMargins.left() - hiddenFrame.left()),
                    std::max(0, frameMargins.top() - hiddenFrame.top()),
                    std::max(0, frameMargins.right() - hiddenFrame.right()),
                    std::max(0, frameMargins.bottom() - hiddenFrame.bottom()));
}

QRect visiblePart(const QRect &geometry, const QMargins &frameMargins, const QMargins &hiddenFrame)
{
    return geometry.marginsAdded(visibleFrame(frameMargins, hiddenFrame));
}

namespace {

bool wholeRatio(qreal dpr)
{
    return qFuzzyCompare(dpr, qreal(qRound(dpr)));
}

// A hair under the boundary, so a product that floating point puts a
// rounding error above a whole number still counts as that number.
constexpr double kHair = 1e-9;

} // namespace

int fewestPhysical(int logical, qreal dpr)
{
    if (!(dpr > 0))
        return logical;
    if (logical < 0 || wholeRatio(dpr))
        return qRound(logical * dpr);
    // Qt's qRound takes a half up: (logical - 0.5) x dpr itself counts.
    return std::max(0, int(std::ceil((logical - 0.5) * dpr - kHair)));
}

int mostPhysical(int logical, qreal dpr)
{
    if (!(dpr > 0))
        return logical;
    if (logical < 0 || wholeRatio(dpr))
        return qRound(logical * dpr);
    return int(std::ceil((logical + 0.5) * dpr - kHair)) - 1;
}

int mostFramePhysical(int logical, qreal dpr)
{
    if (!(dpr > 0))
        return logical;
    if (logical < 0)
        return qRound(logical * dpr);
    // qRound takes a half up: (logical + 0.5) x dpr itself is reported as
    // the next logical pixel.
    return std::max(0, int(std::ceil((logical + 0.5) * dpr - kHair)) - 1);
}

QMargins physicalOverhang(const QRect &geometry, const QMargins &shownFrame, const Screen &screen,
                          const QMargins &shownFramePixels)
{
    const qreal dpr = screen.devicePixelRatio > 0 ? screen.devicePixelRatio : 1.0;
    // From the screen's corner, where Qt's scaling starts.
    const QPoint origin = screen.geometry.topLeft();
    const QRect &a = screen.available;
    // The client area as Qt asks the window system for it: its corner and
    // its size, each rounded on its own.
    const int left = qRound((geometry.x() - origin.x()) * dpr);
    const int top = qRound((geometry.y() - origin.y()) * dpr);
    const int right = left + qRound(geometry.width() * dpr);
    const int bottom = top + qRound(geometry.height() * dpr);
    int availLeft, availTop, availRight, availBottom;
    if (hasNativePixels(screen)) {
        // The available area as the window system has it. (The screen's
        // corner is the same in physical and logical pixels.)
        const QRect &n = screen.nativeAvailable;
        availLeft = n.x() - origin.x();
        availTop = n.y() - origin.y();
        availRight = availLeft + n.width();
        availBottom = availTop + n.height();
    } else {
        // As far in as Qt's numbers for it allow. One that starts at the
        // screen's own edge starts there.
        const auto inFrom = [dpr](int offset) { return offset == 0 ? 0 : mostPhysical(offset, dpr); };
        availLeft = inFrom(a.x() - origin.x());
        availTop = inFrom(a.y() - origin.y());
        availRight = fewestPhysical(a.x() - origin.x(), dpr) + fewestPhysical(a.width(), dpr);
        availBottom = fewestPhysical(a.y() - origin.y(), dpr) + fewestPhysical(a.height(), dpr);
    }
    // The frame's physical pixels: as measured, else the most its logical
    // margins can stand for, as Qt rounds them.
    const auto frame = [dpr](int logical, int pixels) {
        return pixels >= 0 ? pixels : mostFramePhysical(logical, dpr);
    };
    return QMargins(std::max(0, availLeft - (left - frame(shownFrame.left(), shownFramePixels.left()))),
                    std::max(0, availTop - (top - frame(shownFrame.top(), shownFramePixels.top()))),
                    std::max(0, right + frame(shownFrame.right(), shownFramePixels.right()) - availRight),
                    std::max(0, bottom + frame(shownFrame.bottom(), shownFramePixels.bottom()) - availBottom));
}

namespace {

FitResult fitArea(const FitRequest &request, const Screens &screens)
{
    FitResult out;
    out.frameMargins = request.frameMargins;
    out.hiddenFrame = request.hiddenFrame;
    if (request.video.isEmpty() || screens.isEmpty())
        return out;

    const int index = screenIndexFor(request.frameGeometry, screens);
    const Screen &screen = screens[index];
    const QRect avail = screen.available;
    const qreal dpr = screen.devicePixelRatio > 0 ? screen.devicePixelRatio : 1.0;
    const QMargins &frame = request.frameMargins;
    const QMargins &chrome = request.chrome;
    // The window as it shows, frame included, lies on the available area;
    // only an invisible border may reach past it (visiblePart()).
    const QMargins shown = visibleFrame(frame, request.hiddenFrame);
    // Its physical pixels, if measured at this screen's scaling, on each
    // side where they fit in the logical margin as Qt rounds it, at a whole
    // ratio too (a title bar of 94 px at 300 % is Qt's 31): more would mean
    // the window system's frame and Qt's disagree (Wine's, for one), and
    // Qt's margins count, as without a measure.
    QMargins shownPixels(-1, -1, -1, -1);
    if (request.shownFramePixelRatio > 0 && qFuzzyCompare(request.shownFramePixelRatio, dpr)) {
        const auto side = [dpr](int pixels, int logical) {
            return pixels >= 0 && pixels <= mostFramePhysical(logical, dpr) ? pixels : -1;
        };
        const QMargins &m = request.shownFramePixels;
        shownPixels = QMargins(side(m.left(), shown.left()), side(m.top(), shown.top()),
                               side(m.right(), shown.right()), side(m.bottom(), shown.bottom()));
    }

    const QSize maxArea(avail.width() - shown.left() - shown.right() - chrome.left() - chrome.right(),
                        avail.height() - shown.top() - shown.bottom() - chrome.top() - chrome.bottom());
    if (maxArea.width() < 1 || maxArea.height() < 1)
        return out;

    const int step = sizeStepFor(request.logicalPixelSteps, dpr);
    // The video area's limit, and a shift of the window towards the middle:
    // both start as the logical numbers say, and change only if the window
    // would then reach a physical pixel past the available area (below).
    QSize limit = maxArea;
    QPoint nudge;
    QSize videoArea;
    bool exact = false;
    QSize client;
    int x = 0, y = 0;
    // Each round moves the window a logical pixel along a side, or makes
    // that side shorter. A side needs a few: a frame side Qt's numbers leave
    // a pixel or two open is counted at its most (physicalOverhang()).
    constexpr int kRounds = 12;
    for (int round = 0;; ++round) {
        const AreaSearch found = largestFilledArea(request.video, request.sourceHeight, limit, dpr, chrome, step);
        videoArea = found.area;
        exact = found.exact;

        // The window cannot be smaller than its minimum size (a very tall or
        // very wide video). Bars are then unavoidable: give the picture the
        // whole limiting side and widen (or heighten) the area to the minimum.
        const QSize minArea(std::max(1, request.minimumSize.width() - chrome.left() - chrome.right()),
                            std::max(1, request.minimumSize.height() - chrome.top() - chrome.bottom()));
        if (videoArea.width() < minArea.width() || videoArea.height() < minArea.height()) {
            videoArea = fittedVideoRect(request.video, QRect(QPoint(0, 0), limit)).size().expandedTo(minArea);
            // With size steps (X11), a pixel more or less on a side the minimum
            // doesn't hold, so the window manager makes the size as asked.
            if (!reachable(videoArea.grownBy(chrome), dpr, step)) {
                // Each logical pixel adds at least one physical one, so a few
                // pixels either way hold one; the closest wins, smaller first.
                QSize near;
                for (int distance = 1; distance <= 2 * step && !near.isValid(); ++distance) {
                    for (int dx = -distance; dx <= distance && !near.isValid(); ++dx) {
                        for (const int dy : {std::abs(dx) - distance, distance - std::abs(dx)}) {
                            const QSize candidate = videoArea + QSize(dx, dy);
                            if (candidate.width() >= minArea.width() && candidate.height() >= minArea.height()
                                && candidate.width() <= std::max(limit.width(), minArea.width())
                                && candidate.height() <= std::max(limit.height(), minArea.height())
                                && reachable(candidate.grownBy(chrome), dpr, step)) {
                                near = candidate;
                                break;
                            }
                        }
                    }
                }
                if (near.isValid())
                    videoArea = near;
            }
            exact = mpvFillsFramebuffer(request.video, framebufferSize(videoArea, dpr),
                                        request.sourceHeight);
        }

        client = videoArea.grownBy(chrome);
        const QSize visibleSize = client.grownBy(shown);

        if (request.placement == FitPlacement::KeepCenter && request.frameGeometry.isValid()) {
            const QRect cur = visiblePart(request.frameGeometry.marginsRemoved(frame), frame, request.hiddenFrame);
            // Centres in doubled coordinates, halved rounding down, so odd sizes
            // shift the same way on every screen, left of the primary too.
            x = int(floorHalf(2 * qint64(cur.x()) + cur.width() - visibleSize.width()));
            y = int(floorHalf(2 * qint64(cur.y()) + cur.height() - visibleSize.height()));
        } else {
            x = avail.x() + (avail.width() - visibleSize.width()) / 2;
            y = avail.y() + (avail.height() - visibleSize.height()) / 2;
        }
        // The shift is made after the window is placed on the free area,
        // and only into room it has there (below).
        x = clampStart(x, visibleSize.width(), avail.x(), avail.width()) + nudge.x();
        y = clampStart(y, visibleSize.height(), avail.y(), avail.height()) + nudge.y();

        // Larger than the available area (the minimum size): it can't be
        // inside, and its top-left stays in view (clampStart()).
        if (round == kRounds || visibleSize.width() > avail.width() || visibleSize.height() > avail.height())
            break;
        const QMargins over =
            physicalOverhang(QRect(QPoint(x + shown.left(), y + shown.top()), client), shown, screen, shownPixels);
        if (over.isNull())
            break;
        // The window moves a logical pixel away from the edge it passes, if
        // the free area has room on the other side and that doesn't take it
        // back past the other edge; else that side is too long, and the
        // video area loses a logical pixel there: its limit goes below the
        // size it has now (the limit may be above it, where the search for a
        // bar-free size stopped short of it, and a pixel off the limit alone
        // would give the same area again).
        const auto fix = [](int before, int after, int start, int length, int areaStart, int areaLength,
                            int current, int &limitSide, int &shift) {
            if (before == 0 && after == 0)
                return;
            const int away = before > 0 ? 1 : -1;
            const bool room = away > 0 ? start + length < areaStart + areaLength : start > areaStart;
            if (room && !(before > 0 && after > 0) && shift * away >= 0) {
                shift += away;
            } else {
                limitSide = std::max(1, std::min(limitSide, current) - 1);
                shift = 0;
            }
        };
        fix(over.left(), over.right(), x, visibleSize.width(), avail.x(), avail.width(), videoArea.width(),
            limit.rwidth(), nudge.rx());
        fix(over.top(), over.bottom(), y, visibleSize.height(), avail.y(), avail.height(), videoArea.height(),
            limit.rheight(), nudge.ry());
    }

    out.valid = true;
    out.geometry = QRect(QPoint(x + shown.left(), y + shown.top()), client);
    out.frameGeometry = out.geometry.marginsAdded(frame);
    out.videoArea = videoArea;
    out.framebuffer = framebufferSize(videoArea, dpr);
    out.exact = exact;
    out.screenIndex = index;
    out.screenName = screen.name;
    out.screenOrigin = screen.geometry.topLeft();
    out.devicePixelRatio = dpr;
    return out;
}

/// `request` with a side panel `panel` wide counted as chrome on the right,
/// and no side panel left to place.
FitRequest withPanel(const FitRequest &request, int panel)
{
    FitRequest r = request;
    r.sidePanel = 0;
    r.chrome.setRight(r.chrome.right() + panel);
    return r;
}

} // namespace

int sidePanelWidth(int clientWidth, int panel)
{
    return panel > 0 ? std::max(0, std::min(panel, clientWidth / 2)) : 0;
}

FitResult fitWindowToVideo(const FitRequest &request, const Screens &screens)
{
    const int panel = request.sidePanel;
    if (panel <= 0)
        return fitArea(request, screens);

    // The panel at its full width, in a window at least twice as wide, so
    // that it keeps that width there.
    FitRequest wide = withPanel(request, panel);
    wide.minimumSize.setWidth(std::max(request.minimumSize.width(), 2 * panel));
    const FitResult full = fitArea(wide, screens);
    if (!full.valid || full.exact)
        return full;

    // A picture narrower than the panel (a tall video on a small screen):
    // that window would be wider than the picture and panel need, with bars
    // beside the picture. In a window under twice the panel's width the
    // panel is half of it: as wide as the picture and the other chrome
    // across, or a pixel narrower (an odd width). Try both, from the
    // picture the screen allows without the panel; the picture's width
    // depends on the screen's height then, not on the panel.
    const QMargins &chrome = request.chrome;
    const int across = chrome.left() + chrome.right();
    FitRequest bare = request;
    bare.sidePanel = 0;
    const FitResult alone = fitArea(bare, screens);
    if (!alone.valid)
        return full;
    for (int width = alone.videoArea.width() + across, tries = 0; tries < 4; ++tries) {
        for (const int p : {width, width - 1}) {
            if (p < 1 || p >= panel)
                continue;
            const FitResult half = fitArea(withPanel(request, p), screens);
            if (half.valid && half.exact && sidePanelWidth(half.geometry.width(), panel) == p)
                return half;
        }
        // The picture came out another width beside the panel (its own
        // height limited by the frame or minimum): try that one.
        const FitResult again = fitArea(withPanel(request, width), screens);
        if (!again.valid || again.videoArea.width() + across == width)
            break;
        width = again.videoArea.width() + across;
    }
    return full;
}

bool refitForNewFrame(const QRect &fitted, const QMargins &fitFrame, const QRect &now, const QMargins &nowFrame)
{
    if (nowFrame.isNull() || nowFrame == fitFrame || now.size() != fitted.size())
        return false;
    // The frame's top-left corner stays, or the client area does (X11's
    // gravity): the client moves by at most the left and top border's change.
    const QPoint moved = now.topLeft() - fitted.topLeft();
    return std::abs(moved.x()) <= 1 + std::abs(nowFrame.left() - fitFrame.left())
        && std::abs(moved.y()) <= 1 + std::abs(nowFrame.top() - fitFrame.top());
}

QRect placedForNewFrame(const QRect &geometry, const QMargins &before, const QMargins &after,
                        const QMargins &hiddenFrame, const Screens &screens)
{
    const QRect was = visiblePart(geometry, before, hiddenFrame);
    const int index = screenIndexFor(was, screens);
    if (index < 0 || !geometry.isValid())
        return geometry;
    const QRect &area = screens[index].available;
    const QRect now = visiblePart(geometry, after, hiddenFrame);
    // How far to move along one axis: the near edge (top, left) first.
    const auto shift = [](int wasNear, int wasFar, int nowNear, int nowFar, int areaNear, int areaFar) {
        if (wasNear >= areaNear && nowNear < areaNear)
            return areaNear - nowNear;
        if (wasFar <= areaFar && nowFar > areaFar)
            return std::max(areaFar - nowFar, std::min(0, areaNear - nowNear));   // never the near edge out
        return 0;
    };
    const int dx = shift(was.left(), was.right(), now.left(), now.right(), area.left(), area.right());
    const int dy = shift(was.top(), was.bottom(), now.top(), now.bottom(), area.top(), area.bottom());
    return geometry.translated(dx, dy);
}

bool usesLogicalPixelSteps(const QString &platformName)
{
    return platformName == QLatin1String("xcb");
}

int sizeStepFor(bool logicalPixelSteps, qreal dpr)
{
    return logicalPixelSteps && dpr > 0 ? std::max(1, qRound(dpr)) : 1;
}

QSize steppedMinimum(const QSize &minimum, qreal dpr, int step)
{
    return alignedSize(minimum, QSize(0, 0), dpr, step);
}

namespace {

// The remainder by `step` of a side's physical size.
int stepRemainder(int logical, qreal dpr, int step)
{
    const int physical = qRound(logical * dpr);
    return ((physical % step) + step) % step;
}

} // namespace

QSize alignedSize(const QSize &size, const QSize &like, qreal dpr, int step)
{
    constexpr int kMaxStepSearch = 64;
    if (step <= 1 || !(dpr > 0) || size.isEmpty())
        return size;
    const auto side = [dpr, step](int logical, int remainder) {
        // At 150 % or 175 % the next logical pixel or two has one. Just
        // below a whole ratio (190 %: 1.9, 3.8, 5.7...) a run of sizes all
        // miss the remainder, up to about 1 / (step - dpr) of them: look that
        // far, but give up past kMaxStepSearch (beyond 198 %), where the
        // window manager's step may then cost Fit a pixel (WindowSizer warns).
        for (int v = logical; v <= logical + kMaxStepSearch; ++v) {
            if (stepRemainder(v, dpr, step) == remainder)
                return v;
        }
        return logical;
    };
    return QSize(side(size.width(), stepRemainder(like.width(), dpr, step)),
                 side(size.height(), stepRemainder(like.height(), dpr, step)));
}

StepOrigin stepOrigin(const QSize &client, const QSize &wantedMinimum, qreal dpr, int step)
{
    StepOrigin out{QSize(), wantedMinimum};
    if (step <= 1 || !(dpr > 0) || client.isEmpty())
        return out;
    // A base of 0 x 0 would read as none set: start at one logical pixel.
    out.base = alignedSize(QSize(1, 1), client, dpr, step);
    if (!wantedMinimum.isEmpty())
        out.minimum = alignedSize(wantedMinimum, client, dpr, step);
    return out;
}

} // namespace sizing
