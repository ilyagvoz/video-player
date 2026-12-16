#include "WindowMemory.h"

#include <QRegion>
#include <QSettings>
#include <QVariant>

#include <algorithm>
#include <cmath>

namespace sizing {

WindowPlacement placementAfterFit(const FitResult &fit)
{
    WindowPlacement p;
    if (!fit.valid)
        return p;
    p.geometry = fit.geometry;
    p.frameMargins = fit.frameMargins;
    p.screenName = fit.screenName;
    p.maximized = false;
    p.scale = fit.devicePixelRatio;
    p.screenOrigin = fit.screenOrigin;
    p.hasScreenOrigin = true;
    return p;
}

WindowPlacement followedScreen(const WindowPlacement &saved, const Screens &screens)
{
    if (!saved.isValid() || !saved.hasScreenOrigin || saved.screenName.isEmpty())
        return saved;
    const Screen *screen = nullptr;
    for (const Screen &s : screens) {
        if (s.name != saved.screenName)
            continue;
        if (screen)
            return saved;   // two screens of that name: which one is unknown
        screen = &s;
    }
    if (!screen || screen->geometry.topLeft() == saved.screenOrigin)
        return saved;
    WindowPlacement out = saved;
    out.geometry.translate(screen->geometry.topLeft() - saved.screenOrigin);
    out.screenOrigin = screen->geometry.topLeft();
    return out;
}

WindowPlacement rescaledPlacement(const WindowPlacement &saved, const Screens &screens)
{
    if (!saved.isValid() || !(saved.scale > 0) || saved.screenName.isEmpty())
        return saved;
    const Screen *screen = nullptr;
    for (const Screen &s : screens) {
        if (s.name == saved.screenName) {
            screen = &s;
            break;
        }
    }
    if (!screen || !(screen->devicePixelRatio > 0) || qFuzzyCompare(screen->devicePixelRatio, saved.scale))
        return saved;
    const qreal factor = saved.scale / screen->devicePixelRatio;
    const auto scaled = [factor](int v) { return int(std::lround(v * factor)); };
    // Positions relative to the screen's corner, which keeps its place in
    // logical coordinates when its own scaling changes (Windows, macOS, X11).
    const QPoint origin = screen->geometry.topLeft();
    const QPoint offset = saved.geometry.topLeft() - origin;
    WindowPlacement out = saved;
    out.geometry = QRect(origin + QPoint(scaled(offset.x()), scaled(offset.y())),
                         QSize(std::max(1, scaled(saved.geometry.width())),
                               std::max(1, scaled(saved.geometry.height()))));
    const QMargins &m = saved.frameMargins;
    out.frameMargins = QMargins(scaled(m.left()), scaled(m.top()), scaled(m.right()), scaled(m.bottom()));
    out.scale = screen->devicePixelRatio;
    return out;
}

namespace {

qint64 rectArea(const QRect &r)
{
    return r.isEmpty() ? 0 : qint64(r.width()) * r.height();
}

int primaryIndex(const Screens &screens)
{
    for (int i = 0; i < screens.size(); ++i) {
        if (screens[i].primary)
            return i;
    }
    return 0;
}

int clampStart(int start, int length, int areaStart, int areaLength)
{
    // Too large to fit: keep the top/left edge (title bar, window buttons) visible.
    if (length >= areaLength)
        return areaStart;
    return std::clamp(start, areaStart, areaStart + areaLength - length);
}

} // namespace

RestoredPlacement restorePlacement(const WindowPlacement &savedAtItsScale, const Screens &screens,
                                   const QSize &defaultSize, const QSize &minimumSize)
{
    const WindowPlacement saved = rescaledPlacement(followedScreen(savedAtItsScale, screens), screens);
    RestoredPlacement out;
    const bool haveSaved = saved.isValid();
    const QSize fallbackSize = defaultSize.isValid() ? defaultSize : QSize(960, 600);
    QSize client = (haveSaved ? saved.geometry.size() : fallbackSize).expandedTo(minimumSize);
    out.maximized = haveSaved && saved.maximized;
    out.adjusted = !haveSaved || client != saved.geometry.size() || saved.geometry != savedAtItsScale.geometry;

    if (screens.isEmpty()) {
        // Nothing to check against (no GUI yet?): use what we have.
        out.geometry = QRect(haveSaved ? saved.geometry.topLeft() : QPoint(0, 0), client);
        return out;
    }

    // Only the client area and title bar must be on screen (visiblePart()).
    // Margins unknown (first start, or saved while full screen): assume a
    // title bar.
    const bool frameKnown = haveSaved && !saved.frameMargins.isNull();
    const int titleBar = frameKnown ? saved.frameMargins.top() : kAssumedTitleBarHeight;
    const QMargins titleOnly(0, titleBar, 0, 0);
    const QRect savedVisible = QRect(saved.geometry.topLeft(), client).marginsAdded(titleOnly);
    // What a window that has to be shrunk or moved keeps room for: its title
    // bar, and, while its frame is unknown, borders too, so the frame the
    // window system then draws (a Linux window manager's bottom grip, Windows'
    // 1 px line) lies on the screen as well. A known frame's borders may
    // be mostly invisible (Windows), so there the title bar alone counts.
    const QMargins room = frameKnown ? titleOnly
                                     : QMargins(kAssumedBorder, kAssumedTitleBarHeight, kAssumedBorder, kAssumedBorder);

    // 1. Wholly on the screens as they are now: exactly as saved. This also
    //    keeps a window snapped to half a screen, or across two monitors.
    if (haveSaved) {
        QRegion available;
        for (const Screen &s : screens)
            available += s.available;
        if (QRegion(savedVisible).subtracted(available).isEmpty()) {
            out.geometry = QRect(saved.geometry.topLeft(), client);
            out.screenIndex = screenIndexFor(savedVisible, screens);
            return out;
        }
    }

    // 2. Which screen it goes to, and whether it stays roughly where it was
    //    (at least half of it still on that screen) or is centred there.
    int target = -1;
    bool stayNearby = false;
    if (haveSaved) {
        qint64 bestOverlap = 0;
        for (int i = 0; i < screens.size(); ++i) {
            const qint64 overlap = rectArea(savedVisible.intersected(screens[i].geometry));
            if (overlap > bestOverlap) {
                bestOverlap = overlap;
                target = i;
            }
        }
        stayNearby = target >= 0 && 2 * bestOverlap >= rectArea(savedVisible);
        if (target < 0 && !saved.screenName.isEmpty()) {
            for (int i = 0; i < screens.size(); ++i) {
                if (screens[i].name == saved.screenName) {
                    target = i;
                    break;
                }
            }
        }
    }
    if (target < 0)
        target = primaryIndex(screens);
    const QRect avail = screens[target].available;

    // 3. Shrink to the available area, keeping the window's proportions.
    const int maxW = avail.width() - room.left() - room.right();
    const int maxH = avail.height() - room.top() - room.bottom();
    if (maxW > 0 && maxH > 0 && (client.width() > maxW || client.height() > maxH)) {
        // Integer arithmetic, so the limiting side lands exactly on the edge.
        const qint64 cw = client.width(), ch = client.height();
        if (qint64(maxH) * cw <= qint64(maxW) * ch)   // height limits
            client = QSize(int(std::max<qint64>(1, cw * maxH / ch)), maxH);
        else
            client = QSize(maxW, int(std::max<qint64>(1, ch * maxW / cw)));
        client = client.expandedTo(minimumSize);
    }
    const QSize visibleSize = client.grownBy(room);

    // 4. Move as little as needed, or centre on the screen.
    int x = 0, y = 0;
    if (stayNearby) {
        x = clampStart(saved.geometry.x() - room.left(), visibleSize.width(), avail.x(), avail.width());
        y = clampStart(saved.geometry.y() - room.top(), visibleSize.height(), avail.y(), avail.height());
    } else {
        x = clampStart(avail.x() + (avail.width() - visibleSize.width()) / 2,
                       visibleSize.width(), avail.x(), avail.width());
        y = clampStart(avail.y() + (avail.height() - visibleSize.height()) / 2,
                       visibleSize.height(), avail.y(), avail.height());
    }

    out.geometry = QRect(QPoint(x + room.left(), y + room.top()), client);
    out.screenIndex = target;
    out.adjusted = true;
    return out;
}

bool nativeMatchesLogical(const QRect &native, const QRect &logical, const Screen &screen)
{
    const qreal dpr = screen.devicePixelRatio;
    if (!(dpr > 0) || !native.isValid() || !logical.isValid())
        return false;
    const QPoint origin = screen.geometry.topLeft();
    const auto roundsTo = [dpr](qreal physical, int logicalValue) {
        return std::abs(physical / dpr - logicalValue) <= 0.5 + 1e-9;
    };
    return roundsTo(native.x() - origin.x(), logical.x() - origin.x())
        && roundsTo(native.y() - origin.y(), logical.y() - origin.y())
        && roundsTo(native.width(), logical.width()) && roundsTo(native.height(), logical.height());
}

QRect exactNativeGeometry(const WindowPlacement &saved, const RestoredPlacement &placed, const Screens &screens)
{
    if (!saved.isValid() || !saved.nativeGeometry.isValid() || placed.adjusted || placed.maximized
        || placed.geometry != saved.geometry || saved.screenName.isEmpty() || !(saved.scale > 0))
        return QRect();
    const Screen *screen = nullptr;
    for (const Screen &s : screens) {
        if (s.name != saved.screenName)
            continue;
        if (screen)
            return QRect();   // two screens of that name: which one is unknown
        screen = &s;
    }
    if (!screen || !qFuzzyCompare(screen->devicePixelRatio, saved.scale)
        || (saved.hasScreenOrigin && screen->geometry.topLeft() != saved.screenOrigin)
        || !nativeMatchesLogical(saved.nativeGeometry, saved.geometry, *screen))
        return QRect();
    return saved.nativeGeometry;
}

QRect nativeForUndo(const QRect &native, const QRect &before, const QRect &back, const Screen &screen)
{
    if (back != before || !nativeMatchesLogical(native, back, screen))
        return QRect();
    return native;
}

bool isWindowLost(const QRect &visible, int titleBarHeight, const Screens &screens)
{
    if (screens.isEmpty() || visible.isEmpty())
        return false;
    QRegion available;
    for (const Screen &s : screens)
        available += s.available;
    const auto areaOn = [&available](const QRect &r) {
        qint64 a = 0;
        for (const QRect &part : QRegion(r).intersected(available))
            a += rectArea(part);
        return a;
    };
    if (2 * areaOn(visible) < rectArea(visible))
        return true;
    const int stripHeight = std::clamp(titleBarHeight, 1, visible.height());
    const QRect strip(visible.topLeft(), QSize(visible.width(), stripHeight));
    const qint64 grabbable = qint64(std::min(kGrabbableTitleBar, visible.width())) * stripHeight;
    return areaOn(strip) < grabbable;
}

bool isWindowTooLarge(const QRect &window, const Screens &screens)
{
    if (screens.isEmpty() || window.isEmpty())
        return false;
    QRegion available;
    for (const Screen &s : screens)
        available += s.available;
    if (QRegion(window).subtracted(available).isEmpty())
        return false;   // wholly on the screens: across two monitors, say
    const QRect &avail = screens[screenIndexFor(window, screens)].available;
    return window.width() > avail.width() || window.height() > avail.height();
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

namespace {

QString key(const char *name)
{
    return QLatin1String(kSettingsGroup) + QLatin1Char('/') + QLatin1String(name);
}

// Reads an int in [lo, hi]; false if missing or not a number in range.
bool readInt(const QSettings &settings, const char *name, int lo, int hi, int *out)
{
    const QVariant v = settings.value(key(name));
    if (!v.isValid())
        return false;
    bool ok = false;
    const int value = v.toInt(&ok);
    if (!ok || value < lo || value > hi)
        return false;
    *out = value;
    return true;
}

constexpr int kMaxCoordinate = 1000000;
constexpr int kMaxSize = 100000;
constexpr int kMaxMargin = 1000;
constexpr int kFormatVersion = 1;
constexpr double kMinScale = 0.25;
constexpr double kMaxScale = 8.0;

} // namespace

void savePlacement(QSettings &settings, const WindowPlacement &placement)
{
    settings.setValue(key("version"), kFormatVersion);
    settings.setValue(key("x"), placement.geometry.x());
    settings.setValue(key("y"), placement.geometry.y());
    settings.setValue(key("width"), placement.geometry.width());
    settings.setValue(key("height"), placement.geometry.height());
    settings.setValue(key("frameLeft"), placement.frameMargins.left());
    settings.setValue(key("frameTop"), placement.frameMargins.top());
    settings.setValue(key("frameRight"), placement.frameMargins.right());
    settings.setValue(key("frameBottom"), placement.frameMargins.bottom());
    settings.setValue(key("screen"), placement.screenName);
    settings.setValue(key("maximized"), placement.maximized);
    if (placement.scale > 0)
        settings.setValue(key("scale"), placement.scale);
    else
        settings.remove(key("scale"));
    if (placement.hasScreenOrigin) {
        settings.setValue(key("screenX"), placement.screenOrigin.x());
        settings.setValue(key("screenY"), placement.screenOrigin.y());
    } else {
        settings.remove(key("screenX"));
        settings.remove(key("screenY"));
    }
    if (placement.nativeGeometry.isValid()) {
        settings.setValue(key("nativeX"), placement.nativeGeometry.x());
        settings.setValue(key("nativeY"), placement.nativeGeometry.y());
        settings.setValue(key("nativeWidth"), placement.nativeGeometry.width());
        settings.setValue(key("nativeHeight"), placement.nativeGeometry.height());
    } else {
        for (const char *name : {"nativeX", "nativeY", "nativeWidth", "nativeHeight"})
            settings.remove(key(name));
    }
}

WindowPlacement loadPlacement(const QSettings &settings)
{
    WindowPlacement p;
    int x = 0, y = 0, w = 0, h = 0;
    if (!readInt(settings, "x", -kMaxCoordinate, kMaxCoordinate, &x)
        || !readInt(settings, "y", -kMaxCoordinate, kMaxCoordinate, &y)
        || !readInt(settings, "width", 1, kMaxSize, &w)
        || !readInt(settings, "height", 1, kMaxSize, &h)) {
        return p;
    }
    // Frame margins are a hint: unreadable ones count as none.
    int l = 0, t = 0, r = 0, b = 0;
    if (!readInt(settings, "frameLeft", 0, kMaxMargin, &l)
        || !readInt(settings, "frameTop", 0, kMaxMargin, &t)
        || !readInt(settings, "frameRight", 0, kMaxMargin, &r)
        || !readInt(settings, "frameBottom", 0, kMaxMargin, &b)) {
        l = t = r = b = 0;
    }
    p.geometry = QRect(x, y, w, h);
    p.frameMargins = QMargins(l, t, r, b);
    p.screenName = settings.value(key("screen")).toString();
    // Strictly true or false: anything else counts as not maximised.
    const QVariant maximized = settings.value(key("maximized"));
    if (maximized.typeId() == QMetaType::Bool)
        p.maximized = maximized.toBool();
    else
        p.maximized = maximized.toString().trimmed().toLower() == QLatin1String("true");
    // The scale is a hint too: missing, unreadable or absurd counts as unknown.
    bool scaleOk = false;
    const double scale = settings.value(key("scale")).toDouble(&scaleOk);
    p.scale = scaleOk && scale >= kMinScale && scale <= kMaxScale ? scale : 0.0;
    // So is the screen's corner: missing or unreadable counts as unknown.
    int sx = 0, sy = 0;
    if (readInt(settings, "screenX", -kMaxCoordinate, kMaxCoordinate, &sx)
        && readInt(settings, "screenY", -kMaxCoordinate, kMaxCoordinate, &sy)) {
        p.screenOrigin = QPoint(sx, sy);
        p.hasScreenOrigin = true;
    }
    // And the physical pixels: all four, or unknown.
    int nx = 0, ny = 0, nw = 0, nh = 0;
    if (readInt(settings, "nativeX", -kMaxCoordinate, kMaxCoordinate, &nx)
        && readInt(settings, "nativeY", -kMaxCoordinate, kMaxCoordinate, &ny)
        && readInt(settings, "nativeWidth", 1, kMaxSize, &nw)
        && readInt(settings, "nativeHeight", 1, kMaxSize, &nh))
        p.nativeGeometry = QRect(nx, ny, nw, nh);
    return p;
}

} // namespace sizing
