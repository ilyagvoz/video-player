#include "BlackBars.h"

#include <QStringList>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <numeric>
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

/// Entries from one edge to the first with `need` pixels above kBright (n
/// if none).
int brightRun(const std::vector<int> &bright, int need, bool fromEnd)
{
    const int n = int(bright.size());
    for (int i = 0; i < n; ++i) {
        const int at = fromEnd ? n - 1 - i : i;
        if (bright[at] >= need)
            return i;
    }
    return n;
}

/// Entries from one edge to the first with clear picture straight across
/// (n if none).
int wideRun(const std::vector<int> &bright, int length, bool fromEnd)
{
    const int n = int(bright.size());
    for (int i = 0; i < n; ++i) {
        if (bright[fromEnd ? n - 1 - i : i] * kWideEdge >= length)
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

/// Rows across a frame are as long as it is wide, and columns tall.
int lineLength(const QSize &size, int side)
{
    return side % 2 == 1 ? size.width() : size.height();
}

int lineCount(const QSize &size, int side)
{
    return side % 2 == 1 ? size.height() : size.width();
}

/// Where the picture's straight edge lies on `side`, in rows or columns
/// from the frame's edge: where the most frames showing picture have it
/// (within kEdgeTolerance; the fewest rows of equals), if kMinTouching
/// frames at least do. -1 if no place is shared that often.
int sharedEdge(const QVector<FrameScan> &frames, int side)
{
    std::vector<int> at;
    for (const FrameScan &f : frames) {
        if (f.informative && sideOf(f.wide, side) < lineCount(f.size, side))
            at.push_back(sideOf(f.wide, side));
    }
    std::sort(at.begin(), at.end());
    int best = -1;
    long long bestCount = kMinTouching - 1;
    for (int v : at) {
        const long long sharing =
            std::count_if(at.cbegin(), at.cend(), [v](int w) { return w >= v && w <= v + kEdgeTolerance; });
        if (sharing > bestCount) {
            best = v;
            bestCount = sharing;
        }
    }
    return best;
}

/// The rows or columns at `side` that are black in every frame. With
/// `specksAreNoPicture`, up to kSpill more that are black in more than half
/// the frames that show picture, and have no bright pixel in any.
int blackInAll(const QVector<FrameScan> &frames, int side, bool specksAreNoPicture)
{
    int always = INT_MAX, dark = INT_MAX;
    std::vector<int> black;
    for (const FrameScan &f : frames) {
        always = std::min(always, sideOf(f.black, side));
        dark = std::min(dark, sideOf(f.bright, side));
        if (f.informative)
            black.push_back(sideOf(f.black, side));
    }
    if (!specksAreNoPicture || black.empty())
        return always;
    const auto middle = black.begin() + (black.size() - 1) / 2;
    std::nth_element(black.begin(), middle, black.end());
    const int usual = std::min(*middle, dark);
    return usual - always <= std::min(kSpill, always) ? std::max(usual, always) : always;
}

/// The two bands show the same picture: their parts are less than
/// kBandChange apart on average; with `brightnessIsNoChange`, also once the
/// brighter one is dimmed to the other (a fade, a light going on).
bool sameBand(const std::array<double, kBandParts> &a, const std::array<double, kBandParts> &b,
              bool brightnessIsNoChange)
{
    const auto alike = [&](double ofA, double ofB) {
        double off = 0;
        for (int k = 0; k < kBandParts; ++k)
            off += std::abs(ofA * a[k] - ofB * b[k]);
        return off < kBandChange * kBandParts;
    };
    if (alike(1, 1))
        return true;
    if (!brightnessIsNoChange)
        return false;
    const double sumA = std::accumulate(a.cbegin(), a.cend(), 0.0);
    const double sumB = std::accumulate(b.cbegin(), b.cend(), 0.0);
    return sumA > sumB ? alike(sumB / sumA, 1) : sumB > 0 && alike(1, sumA / sumB);
}

/// How many different pictures lie next to the edge `at` rows or columns
/// in from `side`, in the frames whose picture reaches there (`seen`):
/// frames whose bands (kBandLines, in kBandParts parts) are alike
/// (sameBand()) count as one picture. A camera
/// that stands still shows one; a film, shot after shot, many.
int picturesAtEdge(const QVector<FrameScan> &frames, int side, int at, bool brightnessIsNoChange,
                   int &seen)
{
    std::vector<std::array<double, kBandParts>> looks;
    seen = 0;
    for (const FrameScan &f : frames) {
        const int lines = lineCount(f.size, side);
        if (!f.informative || sideOf(f.wide, side) > at + kEdgeTolerance)
            continue;   // dark there in this frame: shows nothing of the edge
        const QVector<quint8> &parts = side % 2 == 1 ? f.rowParts : f.colParts;
        const int last = std::min(at + kBandLines, lines / 2);
        if (parts.size() != qsizetype(lines) * kBandParts || last <= at)
            continue;
        std::array<double, kBandParts> band{};
        for (int i = at; i < last; ++i) {
            const int line = side >= 2 ? lines - 1 - i : i;
            for (int k = 0; k < kBandParts; ++k)
                band[k] += parts[line * kBandParts + k];
        }
        for (double &v : band)
            v /= last - at;
        ++seen;
        const bool known = std::any_of(looks.cbegin(), looks.cend(), [&](const auto &look) {
            return sameBand(band, look, brightnessIsNoChange);
        });
        if (!known)
            looks.push_back(band);
    }
    return int(looks.size());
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
    // The part of a row each column is in, and the part of a column each
    // row is in (kBandParts equal parts), with the parts' sizes.
    std::vector<int> partOfX(width), partOfY(height);
    std::array<int, kBandParts> xPartSize{}, yPartSize{};
    for (int x = 0; x < width; ++x)
        ++xPartSize[partOfX[x] = int(qint64(x) * kBandParts / width)];
    for (int y = 0; y < height; ++y)
        ++yPartSize[partOfY[y] = int(qint64(y) * kBandParts / height)];
    std::vector<int> colPartSum(size_t(width) * kBandParts, 0);
    scan.rowParts.resize(height * kBandParts);
    for (int y = 0; y < height; ++y) {
        const uchar *p = data + qsizetype(y) * stride;
        int rMax = 0, rSum = 0, rBright = 0;
        std::array<int, kBandParts> rowPart{};
        int *const cPart = colPartSum.data() + partOfY[y];
        for (int x = 0; x < width; ++x, p += 4) {
            // Rec. 709 luma from blue, green, red (weights in 1/256).
            const int luma = (19 * p[0] + 183 * p[1] + 54 * p[2] + 128) >> 8;
            const int bright = luma > kBright ? 1 : 0;
            rMax = std::max(rMax, luma);
            rSum += luma;
            rBright += bright;
            rowPart[partOfX[x]] += luma;
            cMax[x] = std::max(cMax[x], luma);
            cSum[x] += luma;
            cBright[x] += bright;
            cPart[x * kBandParts] += luma;
        }
        rowMax[y] = rMax;
        rowSum[y] = rSum;
        rowBright[y] = rBright;
        for (int k = 0; k < kBandParts; ++k)
            scan.rowParts[y * kBandParts + k] = quint8(xPartSize[k] ? rowPart[k] / xPartSize[k] : 0);
    }
    scan.colParts.resize(width * kBandParts);
    for (int x = 0; x < width; ++x) {
        for (int k = 0; k < kBandParts; ++k) {
            scan.colParts[x * kBandParts + k] =
                quint8(yPartSize[k] ? colPartSum[size_t(x) * kBandParts + k] / yPartSize[k] : 0);
        }
    }

    scan.black = QMargins(blackRun(colMax, colSum, height, false), blackRun(rowMax, rowSum, width, false),
                          blackRun(colMax, colSum, height, true), blackRun(rowMax, rowSum, width, true));
    const int inCol = minBright(height), inRow = minBright(width);
    scan.content = QMargins(brightRun(colBright, inCol, false), brightRun(rowBright, inRow, false),
                            brightRun(colBright, inCol, true), brightRun(rowBright, inRow, true));
    scan.bright = QMargins(brightRun(colBright, 1, false), brightRun(rowBright, 1, false),
                           brightRun(colBright, 1, true), brightRun(rowBright, 1, true));
    scan.edge = QMargins(edgeBright(colBright, scan.content.left(), false),
                         edgeBright(rowBright, scan.content.top(), false),
                         edgeBright(colBright, scan.content.right(), true),
                         edgeBright(rowBright, scan.content.bottom(), true));
    scan.wide = QMargins(wideRun(colBright, height, false), wideRun(rowBright, width, false),
                         wideRun(colBright, height, true), wideRun(rowBright, width, true));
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

Decision decide(const QVector<FrameScan> &all, const Rules &rules)
{
    Decision d;
    QVector<FrameScan> frames;
    for (const FrameScan &f : all) {
        if (!f.size.isValid())
            continue;
        const bool repeat = std::any_of(frames.cbegin(), frames.cend(), [&f](const FrameScan &g) {
            return g.signature == f.signature && g.size == f.size && g.black == f.black && g.content == f.content
                   && g.bright == f.bright && g.edge == f.edge && g.wide == f.wide && g.informative == f.informative;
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
        const int bar = blackInAll(frames, side, rules.specksAreNoPicture);
        if (bar < kMinBar) {
            notes << QStringLiteral("%1 none").arg(QLatin1String(sideName(side)));
            continue;
        }
        int touching = 0;
        bool wide = false;
        const int length = lineLength(d.frameSize, side);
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

    // Bars come in pairs, the picture's edges about as far in on both sides,
    // and the picture next to them changes from frame to frame (BlackBars.h).
    for (int first = 0; first < 2; ++first) {
        const int second = first + 2;   // left and right, top and bottom
        const char *const pair = first == 0 ? "side bars" : "top and bottom bars";
        const bool barFirst = sideOf(d.bars, first) > 0, barSecond = sideOf(d.bars, second) > 0;
        if (!barFirst && !barSecond)
            continue;
        const auto drop = [&](const QString &why) {
            setSide(d.bars, first, 0);
            setSide(d.bars, second, 0);
            setSide(d.trim, first, 0);
            setSide(d.trim, second, 0);
            notes << QStringLiteral("%1: %2: kept").arg(QLatin1String(pair), why);
        };
        if (!barFirst || !barSecond) {
            drop(QStringLiteral("a bar on the %1 only")
                     .arg(QLatin1String(sideName(barFirst ? first : second))));
            continue;
        }
        const int edgeFirst = sharedEdge(frames, first), edgeSecond = sharedEdge(frames, second);
        const int nearer = std::min(edgeFirst, edgeSecond), further = std::max(edgeFirst, edgeSecond);
        if (nearer < 0) {
            drop(QStringLiteral("the picture's edge is at one place in fewer than %1 frames").arg(kMinTouching));
            continue;
        }
        if (further - nearer > kMatchedSlack && nearer < further * kMatchedShare) {
            drop(QStringLiteral("the picture begins %1 and %2 in: unequal").arg(edgeFirst).arg(edgeSecond));
            continue;
        }
        int seenFirst = 0, seenSecond = 0;
        const int picturesFirst = picturesAtEdge(frames, first, edgeFirst, rules.brightnessIsNoChange, seenFirst);
        const int picturesSecond = picturesAtEdge(frames, second, edgeSecond, rules.brightnessIsNoChange, seenSecond);
        if (picturesFirst < kMinPictures || picturesSecond < kMinPictures) {
            drop(QStringLiteral("%1 and %2 different pictures next to them in %3 and %4 frames: a still shot")
                     .arg(picturesFirst).arg(picturesSecond).arg(seenFirst).arg(seenSecond));
            continue;
        }
        notes << QStringLiteral("%1: the picture begins %2 and %3 in, %4 and %5 different pictures next to them")
                     .arg(QLatin1String(pair)).arg(edgeFirst).arg(edgeSecond).arg(picturesFirst).arg(picturesSecond);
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

bool barsStillPossible(const QVector<FrameScan> &frames)
{
    for (int side = 0; side < 4; ++side) {
        const bool none = std::any_of(frames.cbegin(), frames.cend(), [side](const FrameScan &f) {
            return f.size.isValid() && sideOf(f.black, side) < kMinBar;
        });
        if (!none)
            return true;
    }
    return false;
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

bool withinEdgeMargin(const QMargins &later, const Decision &inForce)
{
    if (later.isNull())
        return false;
    for (int side = 0; side < 4; ++side) {
        const int cut = sideOf(later, side);
        const int bar = sideOf(inForce.bars, side);
        const int trim = sideOf(inForce.trim, side);
        if (cut > trim || (cut < trim && (cut < bar || trim - cut > kEdgeMargin)))
            return false;
    }
    return true;
}

} // namespace blackbars
