#include "VrFinder.h"

#include "player/CloudFiles.h"
#include "player/EndPlace.h"
#include "player/EngineClose.h"
#include "player/LocalStreams.h"
#include "player/MpvPlayer.h"
#include "player/PlaybackPolicy.h"

#include <mpv/client.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <clocale>
#include <cmath>
#include <cstring>
#include <vector>

namespace vrview {

namespace {

constexpr int kAcross = 8;           // blocks a side: kAcross * kAcross = EyesSeen::kBlocks
constexpr double kLeastSpread = 4;   // grey levels a block must vary by to have detail

// Two eyes' halves: the median picture's detail found again.
constexpr double kAlike = 0.70;
constexpr double kNotAlike = 0.55;
// Too little to show a file as two eyes by itself, but once the viewer says
// it is VR, more than one whole sphere's halves are (askedLayoutSeen()).
constexpr double kRatherAlike = 0.65;
// The blocks with detail that a dim or plain picture's halves are told apart
// by then, where EyesSeen::kEnoughDetail is too much to ask.
constexpr int kLittleDetail = 2;
// A block found this well beside itself, in its own half, is the same all
// along its row there, and doesn't count (eyesIn()).
constexpr double kSameBeside = 0.8;
// A picture goes on from one column to the next if that step is at most this
// many times the steps beside it. Measured on eight photographed whole
// spheres (docs/vr.md, "V on a file that doesn't say").
constexpr double kGoesOn = 1.5;
// In 16:9, a shape that most films have, the middle picture of the file goes
// on round its edges up to this much: real whole spheres came to 0.2 to 1.9,
// ordinary footage to 3.1 and more (docs/vr.md, "Widescreen frames").
constexpr double kGoesRound = 2.0;
// And its upper and lower half are two pictures from this much on, as the two
// rows of YouTube's cube map are.
constexpr double kTwoRows = 3.0;

// `frame` is `wide` times as wide as high, give or take 2 %.
bool hasShape(const QSize &frame, double wide)
{
    return frame.height() > 0 && std::abs(frame.width() / wide / frame.height() - 1) <= 0.02;
}

// The middle one of `values`; -1 with fewer than three.
double middleOf(std::vector<double> values)
{
    if (values.size() < 3)
        return -1;
    std::sort(values.begin(), values.end());
    return values[(values.size() - 1) / 2];
}

// How alike the halves of the pictures with something to compare are
// (`detail` blocks of it or more), at the middle one of them.
double alikeSeen(const QVector<EyesSeen> &seen, int detail = EyesSeen::kEnoughDetail)
{
    std::vector<double> alike;
    for (const EyesSeen &s : seen) {
        if (s.detail >= detail)
            alike.push_back(s.alike);
    }
    return middleOf(std::move(alike));
}

// The same of one of the steps in them that say something.
double stepSeen(const QVector<EyesSeen> &seen, double EyesSeen::*step)
{
    std::vector<double> steps;
    for (const EyesSeen &s : seen) {
        if (s.*step >= 0)
            steps.push_back(s.*step);
    }
    return middleOf(std::move(steps));
}

// Whether the pictures' two halves are too unlike for two eyes', by what
// little there is to compare if need be.
bool halvesDiffer(const QVector<EyesSeen> &seen)
{
    const double alike = alikeSeen(seen);
    const double little = alike < 0 ? alikeSeen(seen, kLittleDetail) : alike;
    return little >= 0 && little < kRatherAlike;
}

// A whole sphere, or two squeezed one above the other: the same scene twice.
Layout wholeSphereSeen(const QVector<EyesSeen> &seen)
{
    std::vector<double> alike;
    for (const EyesSeen &s : seen) {
        if (s.detailBelow >= EyesSeen::kEnoughDetail)
            alike.push_back(s.alikeBelow);
    }
    return {Projection::Equirect, middleOf(std::move(alike)) >= kAlike ? Stereo::TopBottom : Stereo::Mono, 0};
}

} // namespace

namespace {

// eyesIn(), but for its upper and lower half.
EyesSeen sideBySideIn(const uchar *bgr0, int half, qsizetype bytesPerLine)
{
    EyesSeen seen;
    if (!bgr0 || half < 4 * kAcross)
        return seen;
    std::vector<float> grey(size_t(half) * half * 2);
    const auto at = [&](int eye, int x, int y) -> float & { return grey[size_t(eye) * half * half + size_t(y) * half + x]; };
    // Black around each half's circle, and picture just inside it, looked
    // at along the diagonals, where the corners are.
    std::array<int, 2> corner{}, black{};
    int rim = 0, lit = 0;
    for (int y = 0; y < half; ++y) {
        const uchar *line = bgr0 + y * bytesPerLine;
        for (int x = 0; x < 2 * half; ++x) {
            const uchar *p = line + qsizetype(x) * 4;
            const int eye = x / half, ex = x % half;
            at(eye, ex, y) = 0.114f * p[0] + 0.587f * p[1] + 0.299f * p[2];
            const double u = std::abs((ex + 0.5) * 2 / half - 1), v = std::abs((y + 0.5) * 2 / half - 1);
            const double r = std::hypot(u, v);
            const bool dark = std::max({p[0], p[1], p[2]}) < 26;
            if (r > 1.12) {
                ++corner[eye];
                black[eye] += dark;
            } else if (r > 0.8 && r < 0.95 && std::min(u, v) > 0.5 * std::max(u, v)) {
                ++rim;
                lit += !dark;
            }
        }
    }
    seen.darkCorners = black[0] > 0.97 * corner[0] && black[1] > 0.97 * corner[1];
    seen.litRim = lit > 0.4 * rim;

    // A picture that goes on from one column to the next steps there as it
    // does beside it; one cut there steps more. A whole sphere goes on in the
    // middle and round its edges: at one of them by chance an edge of its own
    // may stand (a door straight ahead), hardly at both. Two eyes' halves
    // meet there right side to left side. Columns with no detail say nothing,
    // nor do dark ones where the picture fades out, as at a VR180's edges.
    const auto column = [&](int x, int y) {
        x = (x + 2 * half) % (2 * half);
        return at(x / half, x % half, y);
    };
    struct Column {
        double mean = 0, spread = 0;
    };
    const auto statsOf = [&](int x) {
        double s = 0, ss = 0;
        for (int y = 0; y < half; ++y) {
            s += column(x, y);
            ss += double(column(x, y)) * column(x, y);
        }
        return Column{s / half, std::sqrt(std::max(0.0, ss / half - s / half * s / half))};
    };
    const auto step = [&](int x) {   // from column x to the next
        double sum = 0;
        for (int y = 0; y < half; ++y)
            sum += std::abs(column(x, y) - column(x + 1, y));
        return sum / half;
    };
    for (const int last : {half - 1, 2 * half - 1}) {
        const Column a = statsOf(last), b = statsOf(last + 1);
        if (std::min(a.spread, b.spread) < kLeastSpread || a.mean < statsOf(last - 4).mean / 2
            || b.mean < statsOf(last + 5).mean / 2)
            continue;
        const double beside = std::max(0.5, (step(last - 1) + step(last + 1)) / 2);   // 0.5: rounding
        (last < half ? seen.middleStep : seen.roundStep) = step(last) / beside;
        if (step(last) <= kGoesOn * beside)
            seen.joins = EyesSeen::Joins::GoOn;
        else if (seen.joins == EyesSeen::Joins::Unsaid)
            seen.joins = EyesSeen::Joins::Cut;
    }

    // From its upper half to its lower in the same way: one picture goes on
    // there, two rows of a cube's faces don't.
    const auto rowStep = [&](int y) {   // from row y to the next
        double sum = 0;
        for (int x = 0; x < 2 * half; ++x)
            sum += std::abs(column(x, y) - column(x, y + 1));
        return sum / (2 * half);
    };
    const auto rowSpread = [&](int y) {
        double s = 0, ss = 0;
        for (int x = 0; x < 2 * half; ++x) {
            s += column(x, y);
            ss += double(column(x, y)) * column(x, y);
        }
        return std::sqrt(std::max(0.0, ss / (2 * half) - s / (2 * half) * s / (2 * half)));
    };
    if (const int last = half / 2 - 1; std::min(rowSpread(last), rowSpread(last + 1)) >= kLeastSpread)
        seen.halfwayStep = rowStep(last) / std::max(0.5, (rowStep(last - 1) + rowStep(last + 1)) / 2);

    // Each block of the left half, looked for in the right one: at the same
    // height (give or take a row or two: a lens a little off), moved by what
    // depth moves it. Two eyes see a near thing moved one way only, the same
    // way all over the picture (which way, the order of the eyes says), and
    // far: 25 degrees for one 14 cm away. So each way is looked along on its
    // own, that far, and the picture counts by the better way. As a share of
    // what the two have in common (the normalised correlation), so
    // brightness doesn't count, nor a plain sky or wall, which has no detail
    // to find.
    //
    // Only a block that can be found in one place only counts. One that is
    // found beside itself, in its own half, half a block to the search's
    // reach away (alike by kSameBeside or more), is the same all along its
    // row there: a gradient, the edge of a sky, a horizon, soft focus. It is
    // found wherever it is looked for, in any picture's other half, so
    // finding it says nothing of two eyes (a film's sky over a blurred
    // ground scored 0.73 to 0.79 as alike when such blocks counted:
    // docs/vr.md, "By its pictures"). Whether it is found in the other half
    // doesn't decide this, so a film's blocks that are not found there still
    // count, against two eyes.
    const int size = half / kAcross, reach = half * 18 / 128, slack = std::max(1, half / 64);
    const auto stats = [&](int eye, int left, int top, double &mean, double &spread) {
        double s = 0, ss = 0;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const double g = at(eye, left + x, top + y);
                s += g;
                ss += g * g;
            }
        }
        const double n = double(size) * size;
        mean = s / n;
        spread = std::sqrt(std::max(0.0, ss / n - mean * mean));
    };
    // How well the left half's block at (x0, y0), its `mean` and `spread`
    // given, is found best in `eye`'s half, moved `nearest` to `reach`
    // columns to the left (first) and to the right (second), and a row up or
    // down: -1 where it has nothing with detail to be compared with. Either
    // way takes in `slack` columns of the other: eyes a little out of line.
    struct Found {
        double left = -1, right = -1;
    };
    const auto bestFound = [&](int x0, int y0, double mean, double spread, int eye, int nearest) {
        Found best;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -reach; dx <= reach; ++dx) {
                const int left = x0 + dx, top = y0 + dy;
                if (std::abs(dx) < nearest || left < 0 || top < 0 || left + size > half || top + size > half)
                    continue;
                double otherMean = 0, otherSpread = 0;
                stats(eye, left, top, otherMean, otherSpread);
                if (otherSpread < kLeastSpread / 2)
                    continue;
                double common = 0;
                for (int y = 0; y < size; ++y) {
                    for (int x = 0; x < size; ++x)
                        common += (at(0, x0 + x, y0 + y) - mean) * (at(eye, left + x, top + y) - otherMean);
                }
                const double alike = common / (double(size) * size * spread * otherSpread);
                if (dx <= slack)
                    best.left = std::max(best.left, alike);
                if (dx >= -slack)
                    best.right = std::max(best.right, alike);
            }
        }
        return best;
    };
    double sumLeft = 0, sumRight = 0;
    for (int by = 0; by < kAcross; ++by) {
        for (int bx = 0; bx < kAcross; ++bx) {
            const int x0 = bx * size, y0 = by * size;
            double mean = 0, spread = 0;
            stats(0, x0, y0, mean, spread);
            if (spread < kLeastSpread)
                continue;
            const Found beside = bestFound(x0, y0, mean, spread, 0, size / 2);
            if (std::max(beside.left, beside.right) >= kSameBeside)
                continue;
            const Found other = bestFound(x0, y0, mean, spread, 1, 0);
            ++seen.detail;
            sumLeft += std::max(0.0, other.left);
            sumRight += std::max(0.0, other.right);
        }
    }
    if (seen.detail > 0)
        seen.alike = std::max(sumLeft, sumRight) / seen.detail;
    return seen;
}

} // namespace

EyesSeen eyesIn(const uchar *bgr0, int half, qsizetype bytesPerLine)
{
    EyesSeen seen = sideBySideIn(bgr0, half, bytesPerLine);
    if (!bgr0)
        return seen;
    // Its upper and lower half, side by side, each squeezed into a square.
    const int small = half / 2;
    std::vector<uchar> stacked(size_t(small) * small * 2 * 4);
    for (int y = 0; y < small; ++y) {
        for (int x = 0; x < 2 * small; ++x) {
            const uchar *four = bgr0 + (x < small ? y : y + small) * bytesPerLine + qsizetype(x % small) * 4 * 4;
            for (int c = 0; c < 3; ++c)
                stacked[(size_t(y) * 2 * small + x) * 4 + c] = uchar((four[c] + four[4 + c] + four[8 + c] + four[12 + c] + 2) / 4);
        }
    }
    const EyesSeen below = sideBySideIn(stacked.data(), small, qsizetype(small) * 2 * 4);
    seen.alikeBelow = below.alike;
    seen.detailBelow = below.detail;
    return seen;
}

namespace {
QMutex g_spokenMutex;
QSet<QString> g_spoken;   // files whose container says what the picture is
QHash<QString, Layout> g_own;   // noteOwnLayout()
struct Choice {
    QSize stored;
    Layout shown;
};
QHash<QString, Choice> g_chosen;   // noteViewersChoice(), under g_spokenMutex too

// One spelling of a path: mpv is given another than the window has (Windows'
// own separators, a prefix for long ones).
QString spelled(const QString &path)
{
    QString p = QDir::fromNativeSeparators(path);
    if (p.startsWith(QLatin1String("//?/UNC/")))
        p = QLatin1String("//") + p.mid(8);
    else if (p.startsWith(QLatin1String("//?/")))
        p = p.mid(4);
    return p;
}
} // namespace

void noteContainersWord(const QString &path, bool spoke)
{
    const QMutexLocker lock(&g_spokenMutex);
    if (spoke)
        g_spoken.insert(spelled(path));
    else
        g_spoken.remove(spelled(path));
}

bool containerSpoke(const QString &path)
{
    const QMutexLocker lock(&g_spokenMutex);
    return g_spoken.contains(spelled(path));
}

void noteOwnLayout(const QString &path, const Layout &own)
{
    const QMutexLocker lock(&g_spokenMutex);
    if (own.isVr())
        g_own.insert(spelled(path), own);
    else
        g_own.remove(spelled(path));
}

Layout ownLayout(const QString &path)
{
    const QMutexLocker lock(&g_spokenMutex);
    return g_own.value(spelled(path));
}

void noteViewersChoice(const QString &path, const QSize &stored, const Layout &shown)
{
    const QMutexLocker lock(&g_spokenMutex);
    g_chosen.insert(spelled(path), {stored, shown});
}

bool viewerChose(const QString &path)
{
    const QMutexLocker lock(&g_spokenMutex);
    return g_chosen.contains(spelled(path));
}

bool viewersChoice(const QString &path, const QSize &stored, Layout *shown)
{
    const QMutexLocker lock(&g_spokenMutex);
    const auto chosen = g_chosen.constFind(spelled(path));
    if (chosen == g_chosen.cend() || stored.isEmpty() || chosen->stored != stored)
        return false;
    *shown = chosen->shown;
    return true;
}

Layout opensWith(const Metadata &metadata, const QString &path, const QSize &stored, const QSize &frame)
{
    Layout chosen;
    return viewersChoice(path, stored, &chosen) ? chosen : decide(metadata, path, frame);
}

void forgetViewersChoices()
{
    const QMutexLocker lock(&g_spokenMutex);
    g_chosen.clear();
}

Layout layoutSeen(const QVector<EyesSeen> &seen, const QSize &frame, bool *sure)
{
    std::vector<double> alike;
    int dark = 0, lit = 0;
    for (const EyesSeen &s : seen) {
        if (!s.informative())
            continue;
        alike.push_back(s.alike);
        dark += s.darkCorners;
        lit += s.litRim;
    }
    if (sure)
        *sure = false;
    if (alike.size() < 3)
        return {};
    std::sort(alike.begin(), alike.end());
    if (sure)
        *sure = alike.front() >= kAlike
                || (alike.back() < kNotAlike
                    // In 16:9 what is round its edges counts as well.
                    && (!hasShape(frame, 16.0 / 9) || stepSeen(seen, &EyesSeen::roundStep) >= 0));
    if (alikeSeen(seen) < kAlike)
        return {};
    // A lens's circles: black corners in every picture, with picture up to
    // the circle's edge in some (a dark room's corners are black as well).
    if (dark == int(alike.size()) && lit * 3 >= int(alike.size())) {
        // How wide the lens saw isn't in the picture. 5800x2900 is what
        // the 200-degree lens's videos are sold at; else the common 190.
        return {Projection::Fisheye, Stereo::SideBySide, frame.height() == 2900 ? 200.0 : 190.0};
    }
    return {Projection::HalfEquirect, Stereo::SideBySide, 0};
}

Layout askedLayoutSeen(const QVector<EyesSeen> &seen, const QSize &frame)
{
    const Layout found = layoutSeen(seen, frame);
    if (hasShape(frame, 1)) {
        if (found.isVr())
            return {Projection::Equirect, Stereo::TopBottom, 0};
        const double alike = alikeSeen(seen);
        return alike >= 0 && alike < kNotAlike ? Layout{Projection::HalfEquirect, Stereo::Mono, 0} : Layout();
    }
    // YouTube's VR180, whose picture fades to black at a lens's edge.
    if (hasShape(frame, 4.0 / 3))
        return found.isVr() ? Layout{Projection::HalfEquirect, Stereo::SideBySide, kYouTubesAcross} : Layout();
    if (found.isVr())
        return found;
    if (hasShape(frame, 16.0 / 9)) {
        // It may as well be an ordinary film, which goes on across its
        // middle too: so a whole sphere is told by going on round its edges,
        // and a cube map by being in two rows. If neither, they don't say.
        const double round = stepSeen(seen, &EyesSeen::roundStep), middle = stepSeen(seen, &EyesSeen::middleStep);
        if (round >= 0 && round <= kGoesRound)
            return halvesDiffer(seen) ? wholeSphereSeen(seen) : Layout();
        if (middle >= 0 && middle <= kGoesRound && stepSeen(seen, &EyesSeen::halfwayStep) >= kTwoRows)
            return {Projection::EquiAngularCubemap, Stereo::Mono, 0};
        return {};
    }
    int goOn = 0, cut = 0;
    for (const EyesSeen &s : seen) {
        goOn += s.joins == EyesSeen::Joins::GoOn;
        cut += s.joins == EyesSeen::Joins::Cut;
    }
    if (goOn > cut) {
        // Two eyes in a plain room or at dusk seem to go on into each other
        // too, one side being like the other. So a whole sphere's halves have
        // to be seen to differ, by what little there is to compare if need
        // be. If they aren't, so little says nothing: the name or the shape
        // decides.
        if (halvesDiffer(seen))
            return wholeSphereSeen(seen);
        if (alikeSeen(seen) < 0)
            return {};
    }
    return goOn + cut > 0 ? Layout{Projection::HalfEquirect, Stereo::SideBySide, 0} : Layout();
}

} // namespace vrview

namespace {

constexpr quint64 kSeekReply = quint64(1) << 60;
constexpr quint64 kShotReply = quint64(2) << 60;
constexpr quint64 kKindMask = quint64(0xf) << 60;

// In percent of the file: from its middle outwards, away from the titles.
constexpr std::array<double, VrFinder::kPictures> kPlaces{50, 30, 70, 20, 60, 40, 80};

void setOption(mpv_handle *mpv, const char *name, const char *value)
{
    const int err = mpv_set_option_string(mpv, name, value);
    if (err < 0)
        qWarning("VR: the look for two eyes: could not set mpv's %s=%s: %s", name, value, mpv_error_string(err));
}

const mpv_node *mapValue(const mpv_node &map, const char *key)
{
    if (map.format != MPV_FORMAT_NODE_MAP || !map.u.list)
        return nullptr;
    for (int i = 0; i < map.u.list->num; ++i) {
        if (std::strcmp(map.u.list->keys[i], key) == 0)
            return &map.u.list->values[i];
    }
    return nullptr;
}

qint64 intValue(const mpv_node &map, const char *key)
{
    const mpv_node *v = mapValue(map, key);
    return v && v->format == MPV_FORMAT_INT64 ? v->u.int64 : -1;
}

} // namespace

VrFinder::VrFinder(MpvPlayer *player, QObject *parent)
    : QObject(parent)
    , m_player(player)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &VrFinder::timeIsUp);
    connect(player, &MpvPlayer::videoSizeChanged, this, &VrFinder::consider);
    connect(player, &MpvPlayer::videoSizeSettled, this, &VrFinder::consider);
    connect(player, &MpvPlayer::storedFrameSizeKnown, this, &VrFinder::consider);
    // Asked for, or known after all: nothing to look for.
    connect(player, &MpvPlayer::vrViewChanged, this, [this](bool on) {
        if (!on)
            return;
        m_viewed = m_player->fileGeneration();
        if (!m_late)
            close();
    });
    // (Asked for, the look goes on: the last file's last picture stays.)
    connect(player, &MpvPlayer::endOfFile, this, [this] {
        if (!m_asked)
            close();
    });
}

VrFinder::~VrFinder()
{
    close();
}

void VrFinder::consider()
{
    if (m_player->fileGeneration() == m_generation || !m_player->isVideoSizeSettled())
        return;
    const QSize frame = m_player->videoFrameSize();
    if (!frame.isValid())
        return;
    const QString path = m_player->currentFile();
    // The viewer chose how to see this file before (V): that stands, if its
    // frames are still that size (else it is another file, put in its
    // place). Until mpv has said that size, nothing is decided: this comes
    // again once it has (storedFrameSizeKnown()).
    const bool chose = !path.isEmpty() && vrview::viewerChose(path);
    if (chose && m_player->storedFrameSize().isEmpty())
        return;
    m_generation = m_player->fileGeneration();
    close();
    // A file to see flat that didn't open so is shown so now (one the flat
    // view opens with is: LocalStreams.cpp). Its pictures are looked at
    // again if that was a guess still (decided()).
    vrview::Layout chosen;
    const bool stands = chose && vrview::viewersChoice(path, m_player->storedFrameSize(), &chosen);
    if (chosen.isVr()) {
        if (!m_player->isVrViewOn())
            emit found(chosen);
        lookOn(path);
        return;
    }
    if (const auto known = m_known.constFind(path); known != m_known.cend() && known->cutShort)
        m_known.erase(known);   // a guess is for the flat view it was made for
    if (stands)
        return;
    // Two square pictures side by side, give or take 2 %; from a disk; and
    // all of it here (a look at a file still in the cloud would fetch it).
    if (m_player->isVrViewOn() || frame.height() < m_leastHeight || !vrview::hasShape(frame, 2) || path.isEmpty()
        || path.contains(QLatin1String("://")) || cloudfiles::isCloudOnly(path) || vrview::containerSpoke(path))
        return;
    m_frame = frame;
    m_path = path;
    if (const auto known = m_known.constFind(path); known != m_known.cend() && known->frame == frame) {
        if (known->layout.isVr()) {
            const vrview::Layout layout = known->layout;
            emit found(layout);
        }
        return;
    }
    start(path);
}

namespace {

// What a "360" joined to letters in the name of `path` says of it, as if it
// stood by itself: "Insta360 beach", "Kyoto360 [abc]". None without one, or
// where it says no more than the frame's shape does. Only a hint, for V: a
// camera's or a channel's name, whose films may be VR180 too. Not a picture's
// lines or a rate ("360p", "720x360", "360fps").
vrview::Layout byJoined360(const QString &path, const QSize &frame)
{
    static const QRegularExpression kJoined(
        QStringLiteral("(?<![0-9])(?<![0-9]x)(?:(?<=[a-z])360|360(?=[a-z]))(?![0-9])"
                       "(?!(?:[pik]|fps|kbps|hz|x[0-9]+)(?![a-z0-9]))"));
    QString name = QFileInfo(path).completeBaseName().toLower();
    if (!name.contains(kJoined))
        return {};
    name.replace(kJoined, QStringLiteral(" 360 "));
    // Two eyes: the shape's own guess is as good, and fits the frame.
    const vrview::Layout layout = vrview::forFlatView(name + QStringLiteral(".mp4"), frame);
    return layout.stereo == vrview::Stereo::Mono ? layout : vrview::Layout();
}

// The frames' shapes that V asks the pictures about (askedLayoutSeen()):
// more than one kind of VR comes in them, and in most ordinary films' too.
bool picturesCanTell(const QSize &frame)
{
    return vrview::hasShape(frame, 2) || vrview::hasShape(frame, 1) || vrview::hasShape(frame, 16.0 / 9)
           || vrview::hasShape(frame, 4.0 / 3);
}

} // namespace

bool VrFinder::flatView(vrview::Layout *layout)
{
    *layout = {};
    // What the file says itself comes before any guess. It opened as stored
    // all the same: the viewer turned its flat view off the last time.
    if (m_viewed != m_player->fileGeneration()) {
        *layout = vrview::ownLayout(m_player->currentFile());
        if (layout->isVr())
            return true;
    }
    // Another file is on its way: nothing is known of its frames yet.
    if (m_player->fileGeneration() != m_generation || !m_player->isVideoSizeSettled())
        return true;
    const QString path = m_player->currentFile();
    // It has been in its flat view, which comes back as it was.
    if (m_viewed == m_generation) {
        lookOn(path);
        return true;
    }
    const QSize frame = m_player->videoFrameSize();
    if (layoutKnown(path, frame, layout) || m_late)
        return true;
    // Not looked at yet, or not to the end. A file that isn't all here isn't
    // fetched for this.
    if (path.isEmpty() || path.contains(QLatin1String("://")) || cloudfiles::isCloudOnly(path))
        return true;
    if (!m_mpv) {
        m_frame = frame;
        m_path = path;
        start(path);
        if (!m_mpv)
            return true;
    }
    m_asked = true;
    m_timer.start(m_longestAskedMs);
    return false;
}

// How the viewer's word that `path`, in frames of `frame`, is VR shows it:
// by its name, by what its pictures showed, by its shape. False if they have
// still to be looked at: then so without them.
bool VrFinder::layoutKnown(const QString &path, const QSize &frame, vrview::Layout *layout) const
{
    using namespace vrview;
    *layout = forFlatView(path, frame);
    const Layout byShape = forFlatView({}, frame);
    // A "360" in its name on 16:9 frames: a whole sphere squeezed into them,
    // or YouTube's cube map, for one eye or for two. Its pictures know better.
    const bool a360 = hasShape(frame, 16.0 / 9)
                      && (layout->projection == Projection::Equirect || layout->projection == Projection::EquiAngularCubemap);
    // By its name's tags (the viewer says that it is VR, so a bare number
    // will do); or its shape says all there is to say.
    const bool named = fromFileName(path, frame, true).isVr();
    // Where neither its name's own words nor its pictures say.
    const Layout joined = !named && *layout == byShape ? byJoined360(path, frame) : Layout();
    const bool numbered = *layout != byShape && !a360;   // a "360" or "180" that leaves no doubt
    if (joined.isVr())
        *layout = joined;
    if (named || !picturesCanTell(frame))
        return true;
    // By its pictures.
    const auto known = m_known.constFind(path);
    if (known == m_known.cend() || known->frame != frame)
        return numbered;
    if (known->asked.isVr()) {
        *layout = known->asked;
        if (a360 && layout->stereo == Stereo::SideBySide)   // two eyes', but no VR180's
            *layout = {Projection::TurnedEquiAngularCubemap, Stereo::SideBySide, 0};
    }
    return !known->cutShort || numbered;
}

bool VrFinder::isAsked() const
{
    return m_asked && m_player->fileGeneration() == m_generation;
}

// Looks (again) at the pictures of `path`, whose flat view is a guess.
void VrFinder::lookOn(const QString &path)
{
    const auto known = m_known.constFind(path);
    if (m_mpv || known == m_known.cend() || !known->cutShort || cloudfiles::isCloudOnly(path))
        return;
    m_frame = known->frame;
    m_path = path;
    start(path);
    m_late = m_mpv;
}

void VrFinder::start(const QString &path)
{
    ++m_serial;
    m_place = 0;
    m_seen.clear();
    m_step = Step::Opening;
    m_startedMs = QDateTime::currentMSecsSinceEpoch();
    std::setlocale(LC_NUMERIC, "C");   // as libmpv needs (MpvPlayer)
    m_mpv = mpv_create();
    if (!m_mpv)
        return;
    // Decode only, a keyframe at a time, as BarProbe does.
    for (const auto &[name, value] : std::initializer_list<std::pair<const char *, const char *>>{
             {"vo", "null"}, {"ao", "null"}, {"aid", "no"}, {"sid", "no"}, {"audio-display", "no"}, {"pause", "yes"},
             {"hr-seek", "no"}, {"hwdec", "auto-copy-safe"}, {"cache", "no"}, {"keep-open", "always"}, {"idle", "yes"},
             {"config", "no"}, {"terminal", "no"}, {"osc", "no"}, {"ytdl", "no"}, {"load-scripts", "no"},
             {"input-default-bindings", "no"}, {"video-rotate", "no"}})
        setOption(m_mpv, name, value);
    for (const QString &name : playback::builtinScriptOffOptions())
        mpv_set_option_string(m_mpv, name.toUtf8().constData(), "no");
    // (A square frame's two halves are its upper and its lower one: put side
    // by side here.)
    const QByteArray filter =
        (vrview::hasShape(m_frame, 1)
             ? QStringLiteral("lavfi=[scale=%1:%2:flags=area,setsar=1,split[a][b];[a]crop=%1:%1:0:0[c];"
                              "[b]crop=%1:%1:0:%1[d];[c][d]hstack]").arg(kHalf).arg(2 * kHalf)
             : QStringLiteral("lavfi=[scale=%1:%2:flags=area,setsar=1]").arg(2 * kHalf).arg(kHalf)).toUtf8();
    setOption(m_mpv, "vf", filter.constData());
    mpv_set_wakeup_callback(m_mpv, [](void *ctx) {
        QMetaObject::invokeMethod(static_cast<VrFinder *>(ctx), &VrFinder::drain, Qt::QueuedConnection);
    }, this);
    if (mpv_initialize(m_mpv) < 0) {
        close();
        return;
    }
#ifdef Q_OS_WIN
    const QByteArray file = MpvPlayer::pathForMpv(path, true).toUtf8();
#else
    const QByteArray file = MpvPlayer::pathForMpv(path, false).toUtf8();
#endif
    const char *load[] = {"loadfile", file.constData(), nullptr};
    mpv_command_async(m_mpv, 0, load);
    m_timer.start(kLongestMs);
}

void VrFinder::close()
{
    m_timer.stop();
    m_asked = m_late = false;
    if (!m_mpv)
        return;
    mpv_handle *mpv = m_mpv;
    m_mpv = nullptr;
    mpv_set_wakeup_callback(mpv, nullptr, nullptr);
    engineclose::close(mpv, nullptr);   // never holds the window (EngineClose.h)
}

void VrFinder::drain()
{
    while (m_mpv) {
        const mpv_event *event = mpv_wait_event(m_mpv, 0);
        if (event->event_id == MPV_EVENT_NONE)
            break;
        handle(*event);
    }
}

void VrFinder::handle(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_FILE_LOADED:
        m_step = Step::FirstFrame;
        break;
    case MPV_EVENT_PLAYBACK_RESTART:
        if (m_step == Step::FirstFrame) {
            next();
        } else if (m_step == Step::Seeking) {
            const char *shot[] = {"screenshot-raw", "video", nullptr};
            m_step = Step::Shooting;
            if (mpv_command_async(m_mpv, kShotReply | m_serial, shot) < 0)
                finish("mpv refused a picture");
        }
        break;
    case MPV_EVENT_END_FILE:
        if (const auto *end = static_cast<const mpv_event_end_file *>(event.data);
            end && end->reason == MPV_END_FILE_REASON_ERROR)
            finish("mpv could not open the file");
        break;
    case MPV_EVENT_COMMAND_REPLY:
        if ((event.reply_userdata & ~kKindMask) != m_serial)
            break;
        if ((event.reply_userdata & kKindMask) == kSeekReply && event.error < 0 && m_step == Step::Seeking) {
            next();
        } else if ((event.reply_userdata & kKindMask) == kShotReply && m_step == Step::Shooting) {
            read(event);
            bool sure = false;
            vrview::layoutSeen(m_seen, m_frame, &sure);
            if (sure)
                finish("sure");
            else
                next();
        }
        break;
    case MPV_EVENT_SHUTDOWN:
        finish("mpv ended");
        break;
    default:
        break;
    }
}

void VrFinder::next()
{
    if (m_place >= int(kPlaces.size())) {
        finish("all looked at");
        return;
    }
    const QByteArray place = QByteArray::number(kPlaces[size_t(m_place++)], 'f', 1);
    const char *seek[] = {"seek", place.constData(), "absolute-percent+keyframes", nullptr};
    m_step = Step::Seeking;
    if (mpv_command_async(m_mpv, kSeekReply | m_serial, seek) < 0)
        finish("mpv refused a seek");
}

void VrFinder::read(const mpv_event &event)
{
    const auto *reply = static_cast<const mpv_event_command *>(event.data);
    if (event.error < 0 || !reply)
        return;
    const mpv_node *format = mapValue(reply->result, "format");
    const mpv_node *data = mapValue(reply->result, "data");
    const qint64 stride = intValue(reply->result, "stride");
    if (!format || format->format != MPV_FORMAT_STRING || std::strcmp(format->u.string, "bgr0") != 0 || !data
        || data->format != MPV_FORMAT_BYTE_ARRAY || intValue(reply->result, "w") != 2 * kHalf
        || intValue(reply->result, "h") != kHalf || stride < 2 * kHalf * 4
        || qint64(data->u.ba->size) < stride * kHalf)
        return;
    m_seen.append(vrview::eyesIn(static_cast<const uchar *>(data->u.ba->data), kHalf, stride));
}

// What the pictures looked at so far say: logged, and kept for `m_path`.
// Returns the layout it is shown in by itself.
vrview::Layout VrFinder::note(const char *why, bool cutShort)
{
    const vrview::Layout shown = vrview::askedLayoutSeen(m_seen, m_frame);
    // Other shapes than 2:1 are looked at only when asked for.
    const vrview::Layout layout = vrview::hasShape(m_frame, 2) ? vrview::layoutSeen(m_seen, m_frame) : shown;
    QStringList pictures;
    for (const vrview::EyesSeen &s : std::as_const(m_seen))
        pictures << QStringLiteral("%1 of %2%3%4").arg(s.alike, 0, 'f', 2).arg(s.detail).arg(
            s.darkCorners ? QStringLiteral(" round") : QString(),
            s.joins == vrview::EyesSeen::Joins::GoOn ? QStringLiteral(" whole") : QString());
    qInfo("VR: a %s file that doesn't say it is VR (%dx%d): its pictures show %s (V: %s; %s; %d ms, %s)",
          vrview::hasShape(m_frame, 2)         ? "2:1"
          : vrview::hasShape(m_frame, 1)       ? "1:1"
          : vrview::hasShape(m_frame, 4.0 / 3) ? "4:3"
                                               : "16:9",
          m_frame.width(), m_frame.height(),
          layout.isVr() ? qPrintable(vrview::describe(layout)) : "no two eyes",
          shown.isVr() ? qPrintable(vrview::describe(shown)) : "not said",
          qPrintable(pictures.join(QStringLiteral(", "))), int(QDateTime::currentMSecsSinceEpoch() - m_startedMs), why);
    // A guess stays one until more was seen than it was made from: not if
    // the file couldn't be opened again, or its disk failed since.
    const auto guess = m_known.constFind(m_path);
    if (m_late && guess != m_known.cend() && guess->seen >= m_seen.size())
        return layout;
    // Asked, what was seen has to do.
    if (m_seen.size() >= 3 || m_asked || m_late)
        m_known.insert(m_path, {m_frame, layout, shown, cutShort, m_seen.size()});
    return layout;
}

void VrFinder::timeIsUp()
{
    if (!isAsked()) {
        finish("it took too long");
        return;
    }
    // V is answered with what was seen so far, and the look goes on, unless
    // the film is gone (the list was cleared, say).
    note("it took too long", true);
    if (m_player->isIdle()) {
        close();
    } else {
        m_asked = false;
        m_late = true;
        const qint64 left = m_startedMs + kLongestMs - QDateTime::currentMSecsSinceEpoch();
        m_timer.start(int(std::clamp<qint64>(left, 0, kLongestMs)));
    }
    emit answered();
}

void VrFinder::finish(const char *why)
{
    if (!m_mpv)
        return;
    vrview::Layout guess, now;
    layoutKnown(m_path, m_frame, &guess);
    const vrview::Layout layout = note(why, false);
    layoutKnown(m_path, m_frame, &now);
    const bool asked = m_asked, late = m_late;
    close();
    if (m_player->fileGeneration() != m_generation)
        return;
    if (late) {
        if (now != guess)
            emit decided(now, m_frame);
        return;
    }
    if (m_player->isVrViewOn())
        return;
    if (asked)
        emit answered();
    else if (layout.isVr())
        emit found(layout);
}
