#include "BlackBars.h"

#include <QStringList>

#include <algorithm>
#include <climits>
#include <vector>

namespace blackbars {

namespace {

/// Pixels above kBright a row or column of `length` pixels needs to show
/// clear picture.
int minBright(int length)
{
    return std::max(kMinBrightPixels, length / kBrightShare);
}

/// Leading entries of `max`/`sum` that are black for certain: a run from
/// one edge. `step` is +1 from the start, -1 from the end.
int blackRun(const std::vector<int> &max, const std::vector<int> &sum, int length, bool fromEnd)
{
    const int n = int(max.size());
    const int meanLimit = kBlackMean * length;
    int run = 0;
    for (int i = 0; i < n; ++i) {
        const int at = fromEnd ? n - 1 - i : i;
        if (max[at] > kBlackMax || sum[at] > meanLimit)
            break;
        ++run;
    }
    return run;
}

/// Entries from one edge to the first with clear picture (n if none).
int contentRun(const std::vector<int> &bright, int length, bool fromEnd)
{
    const int n = int(bright.size());
    const int need = minBright(length);
    for (int i = 0; i < n; ++i) {
        const int at = fromEnd ? n - 1 - i : i;
        if (bright[at] >= need)
            return i;
    }
    return n;
}

/// The most clear-picture pixels in the kEdgeTolerance + 1 entries from
/// `from` (counted from one edge) inwards.
int edgeBright(const std::vector<int> &bright, int from, bool fromEnd)
{
    const int n = int(bright.size());
    int most = 0;
    for (int i = from; i < std::min(n, from + kEdgeTolerance + 1); ++i)
        most = std::max(most, bright[fromEnd ? n - 1 - i : i]);
    return most;
}

int sideOf(const QMargins &m, int side)
{
    switch (side) {
    case 0: return m.left();
    case 1: return m.top();
    case 2: return m.right();
    default: return m.bottom();
    }
}

void setSide(QMargins &m, int side, int value)
{
    switch (side) {
    case 0: m.setLeft(value); break;
    case 1: m.setTop(value); break;
    case 2: m.setRight(value); break;
    default: m.setBottom(value); break;
    }
}

const char *sideName(int side)
{
    static const char *const names[] = {"left", "top", "right", "bottom"};
    return names[side];
}

} // namespace

FrameScan scanBgr0(const uchar *data, int width, int height, int stride)
{
    FrameScan scan;
    if (!data || width <= 0 || height <= 0 || stride < width * 4)
        return scan;
    scan.size = QSize(width, height);

    std::vector<int> rowMax(height, 0), rowSum(height, 0), rowBright(height, 0);
    std::vector<int> colMax(width, 0), colSum(width, 0), colBright(width, 0);
    int *const cMax = colMax.data();
    int *const cSum = colSum.data();
    int *const cBright = colBright.data();
    for (int y = 0; y < height; ++y) {
        const uchar *p = data + qsizetype(y) * stride;
        int rMax = 0, rSum = 0, rBright = 0;
        for (int x = 0; x < width; ++x, p += 4) {
            // Rec. 709 luma from blue, green, red (weights in 1/256).
            const int luma = (19 * p[0] + 183 * p[1] + 54 * p[2] + 128) >> 8;
            const int bright = luma > kBright ? 1 : 0;
            rMax = std::max(rMax, luma);
            rSum += luma;
            rBright += bright;
            cMax[x] = std::max(cMax[x], luma);
            cSum[x] += luma;
            cBright[x] += bright;
        }
        rowMax[y] = rMax;
        rowSum[y] = rSum;
        rowBright[y] = rBright;
    }

    scan.black = QMargins(blackRun(colMax, colSum, height, false), blackRun(rowMax, rowSum, width, false),
                          blackRun(colMax, colSum, height, true), blackRun(rowMax, rowSum, width, true));
    scan.content = QMargins(contentRun(colBright, height, false), contentRun(rowBright, width, false),
                            contentRun(colBright, height, true), contentRun(rowBright, width, true));
    scan.edge = QMargins(edgeBright(colBright, scan.content.left(), false),
                         edgeBright(rowBright, scan.content.top(), false),
                         edgeBright(colBright, scan.content.right(), true),
                         edgeBright(rowBright, scan.content.bottom(), true));
    scan.informative = scan.content.top() < height;

    // A fingerprint of the picture: its luma on a 16 x 16 grid (FNV-1a).
    quint64 hash = 1469598103934665603ULL;
    for (int gy = 0; gy < 16; ++gy) {
        const int y = (height - 1) * gy / 15;
        for (int gx = 0; gx < 16; ++gx) {
            const int x = (width - 1) * gx / 15;
            const uchar *p = data + qsizetype(y) * stride + qsizetype(x) * 4;
            for (int c = 0; c < 3; ++c) {
                hash ^= p[c];
                hash *= 1099511628211ULL;
            }
        }
    }
    scan.signature = hash;
    return scan;
}

Decision decide(const QVector<FrameScan> &all)
{
    Decision d;
    QVector<FrameScan> frames;
    for (const FrameScan &f : all) {
        if (!f.size.isValid())
            continue;
        const bool repeat = std::any_of(frames.cbegin(), frames.cend(), [&f](const FrameScan &g) {
            return g.signature == f.signature && g.size == f.size && g.black == f.black && g.content == f.content
                   && g.edge == f.edge && g.informative == f.informative;
        });
        if (!repeat)
            frames.append(f);
    }
    d.frames = int(frames.size());
    if (frames.isEmpty()) {
        d.why = QStringLiteral("no frames");
        return d;
    }
    d.frameSize = frames.first().size;
    for (const FrameScan &f : std::as_const(frames)) {
        if (f.size != d.frameSize) {
            d.why = QStringLiteral("frames of different sizes");
            return d;
        }
        if (f.informative)
            ++d.informative;
    }
    if (d.informative < kMinInformative) {
        d.why = QStringLiteral("only %1 of %2 different frames show clear picture").arg(d.informative).arg(d.frames);
        return d;
    }

    QStringList notes;
    for (int side = 0; side < 4; ++side) {
        int bar = INT_MAX;
        for (const FrameScan &f : std::as_const(frames))
            bar = std::min(bar, sideOf(f.black, side));
        if (bar < kMinBar) {
            notes << QStringLiteral("%1 none").arg(QLatin1String(sideName(side)));
            continue;
        }
        int touching = 0;
        bool wide = false;
        // Rows across a frame are as long as it is wide, and columns tall.
        const int length = side % 2 == 1 ? d.frameSize.width() : d.frameSize.height();
        for (const FrameScan &f : std::as_const(frames)) {
            if (f.informative && sideOf(f.content, side) <= bar + kEdgeTolerance) {
                ++touching;
                wide = wide || sideOf(f.edge, side) * kWideEdge >= length;
            }
        }
        if (touching < kMinTouching) {
            notes << QStringLiteral("%1 %2 black, picture reaches it in %3 frames: kept")
                         .arg(QLatin1String(sideName(side))).arg(bar).arg(touching);
            continue;
        }
        setSide(d.bars, side, bar);
        if (wide)
            setSide(d.trim, side, kEdgeMargin);   // added to the bar below
        notes << QStringLiteral("%1 bar %2, picture reaches it in %3 frames%4")
                     .arg(QLatin1String(sideName(side))).arg(bar).arg(touching)
                     .arg(wide ? QString() : QStringLiteral(", never straight across: no margin"));
    }

    // Bars that leave little picture: more likely a dark film than a frame.
    const int w = d.frameSize.width(), h = d.frameSize.height();
    if (d.bars.left() + d.bars.right() > w * (1.0 - kMinPictureShare)) {
        d.bars.setLeft(0);
        d.bars.setRight(0);
        notes << QStringLiteral("side bars leave too little picture: kept");
    }
    if (d.bars.top() + d.bars.bottom() > h * (1.0 - kMinPictureShare)) {
        d.bars.setTop(0);
        d.bars.setBottom(0);
        notes << QStringLiteral("top and bottom bars leave too little picture: kept");
    }
    for (int side = 0; side < 4; ++side) {
        const int bar = sideOf(d.bars, side);
        setSide(d.trim, side, bar > 0 ? bar + sideOf(d.trim, side) : 0);
    }
    d.why = QStringLiteral("%1 of %2 different frames show picture; %3")
                .arg(d.informative).arg(d.frames).arg(notes.join(QStringLiteral(", ")));
    return d;
}

Decision atMost(const Decision &later, const Decision &earlier)
{
    Decision d = later;
    if (later.frameSize != earlier.frameSize) {
        d.bars = d.trim = QMargins();
        return d;
    }
    for (int side = 0; side < 4; ++side) {
        setSide(d.bars, side, std::min(sideOf(later.bars, side), sideOf(earlier.bars, side)));
        setSide(d.trim, side, std::min(sideOf(later.trim, side), sideOf(earlier.trim, side)));
    }
    return d;
}

} // namespace blackbars
