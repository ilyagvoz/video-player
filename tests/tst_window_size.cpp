// The owner's two window-size features in the real window (docs/sizing.md):
//
//  1. The window keeps the size the user gave it, whatever file is opened,
//     and after a restart; the picture is scaled up or down to fill it.
//  2. The Fit button makes the window as large as the screen allows with the
//     video filling it: no black bar on any side.
//
// The picture is checked in the pixels mpv actually drew, with solid-colour
// clips: a bar is a black row or column at the picture's edge.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run, as CI does; on Windows and macOS it runs on the real
// desktop). Sound goes nowhere (ao=null). With VP_REQUIRE_PIXELS=1 in the
// environment (as on CI), a machine where mpv draws nothing fails instead of
// skipping the pixel checks.

#include "VrScene.h"
#include "player/VrFinder.h"
#include "player/VrShader.h"
#include "FitWait.h"
#include "HoldMpv.h"
#include "KeysActive.h"
#include "OwnSettings.h"
#include "SignalWait.h"
#include "Skip.h"
#include "SlowDrive.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "player/PictureTrim.h"
#include "player/VideoProbe.h"
#include "playlist/Playlist.h"
#include "sizing/BlackBars.h"
#include "sizing/WindowMemory.h"
#include "ui/ControlBar.h"
#include "ui/EmptyState.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/UiTiming.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QMap>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QStringList>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QVector2D>
#include <QtMath>
#include <QTest>
#include <QTimer>
#include <QWindow>
#include <QWindowStateChangeEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#ifdef VP_HAVE_XCB
#include <QAbstractNativeEventFilter>
#include <QtGui/qguiapplication_platform.h>
#include <xcb/xcb.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <cstdlib>
#include <cstring>
#include <sys/syscall.h>
#endif

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

/// Size, as the user would set it, that matches none of the clips' shapes:
/// every clip shows bars in it before Fit.
constexpr QSize kUserSize(820, 380);

/// The flat VR view's size of a VR180 side by side clip of 1024x512
/// (vrmeta_hemi_sbs.mp4): 388x218 as the filter makes it, the frame in 16:9
/// where mpv's renderer draws it (VrShader.h).
QSize vrViewSize()
{
    return vrshader::viewSize({vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0}, QSize(1024, 512));
}

/// The Windows build running under Wine on Linux (scripts/wine), not on
/// Windows itself.
bool runsUnderWine()
{
#ifdef Q_OS_WIN
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
#else
    return false;
#endif
}

/// Under Wine, Linux's window manager draws the frame, which Windows programs
/// can't see, and it keeps a window that places itself wholly inside the
/// screen's free area when it first appears (openbox: client_find_onscreen()
/// for a window without USPosition; Wine never sets that). So a window whose
/// client area ends at the free area's edge, as Fit makes it, comes back
/// moved inside by the width of that frame there (openbox: 5 px at the
/// bottom). Windows itself puts a new window exactly where it is asked.
/// True if `restored` is `asked` moved so, by at most kSlack, and only away
/// from an edge of `available` that `asked` came that close to.
bool movedInsideByHiddenFrame(const QRect &asked, const QRect &restored, const QRect &available)
{
    constexpr int kSlack = 10;
    if (restored.size() != asked.size() || restored == asked)
        return false;
    const int dx = restored.x() - asked.x();
    const int dy = restored.y() - asked.y();
    const auto ok = [](int d, int roomBefore, int roomAfter) {
        if (d == 0)
            return true;
        if (std::abs(d) > kSlack)
            return false;
        // Moved left/up: it was near the right/bottom edge; right/down: the left/top one.
        return d < 0 ? roomAfter <= kSlack : roomBefore <= kSlack;
    };
    // Room between the client area and each edge of the free area.
    return ok(dx, asked.left() - available.left(), available.right() - asked.right())
        && ok(dy, asked.top() - available.top(), available.bottom() - asked.bottom());
}

/// Under Wine, as movedInsideByHiddenFrame() says, but for a window as wide
/// as the free area: moving it can't get its side borders, unseen by the
/// app, inside, so the window manager makes the new window narrower by
/// them instead (openbox: 1 px each side). Each side moves in only by what
/// its border lacks: a side with a pixel of room before the edge keeps its
/// place (openbox, after a Fit with the playlist open on a 1920-wide
/// screen: QRect(0,201 1919x678) came back as QRect(1,201 1918x678); a
/// window the whole 1920 wide came back 1 px in on both sides).
/// True if `restored` is `asked` made narrower so: each side moved in by
/// exactly what a kBorder-wide border lacks between `asked` and that side's
/// edge of the free area (none where it has the room), at least one side
/// moved, and its top and bottom stay put. So a slip of ours of 2 px or
/// more, or of 1 px on a side that had room, fails.
bool shrunkAcrossByHiddenFrame(const QRect &asked, const QRect &restored, const QRect &available)
{
    static constexpr int kBorder = 1;   // openbox's side borders; every squeeze seen under Wine is 1 px a side
    // What the border lacks where `room` pixels lie between the window and the edge.
    const auto lacks = [](int room) { return room >= kBorder ? 0 : room <= 0 ? kBorder : kBorder - room; };
    const int inLeft = restored.left() - asked.left();
    const int inRight = asked.right() - restored.right();
    return inLeft + inRight >= 1
        && inLeft == lacks(asked.left() - available.left())
        && inRight == lacks(available.right() - asked.right())
        && restored.top() == asked.top() && restored.bottom() == asked.bottom();
}

/// Under Wine, as shrunkAcrossByHiddenFrame() says, but for a window that is
/// already up and is made wider in place: when one side of a window grows
/// and the other stays where it was, openbox keeps the side that grew,
/// border included, inside the free area (client_find_onscreen() for a
/// ConfigureRequest is "rude" on that side only). A window made as wide as
/// the free area can't have its 1 px side borders, unseen by the app,
/// inside it, so openbox puts its frame's left edge on the free area's and
/// the window 1 px right: on a 1366-wide screen the automatic Fit made
/// QRect(0,161 1365x446) into QRect(0,84 1366x600), and openbox granted it
/// at QRect(1,84 1366x600). A bare X window asking the same does the same
/// under openbox; with no window manager it stays where it asked.
/// True if `placed` is `asked` moved sideways, same size and height, to
/// exactly where that rule puts it, with kBorder-wide side borders, for a
/// window that was at `before`: the left border pulled inside if the left
/// side grew and the right one stayed, then the right border pulled inside,
/// but the frame's left edge no further left than the free area's, if the
/// right side grew and the left one stayed. So a slip of ours of any size
/// where the rule doesn't apply, of a pixel more or less than it gives, or
/// up or down, fails.
bool movedAcrossByHiddenBorders(const QRect &before, const QRect &asked, const QRect &placed, const QRect &available)
{
    static constexpr int kBorder = 1;   // openbox's side borders, as in shrunkAcrossByHiddenFrame()
    if (!before.isValid() || placed == asked || placed.size() != asked.size() || placed.y() != asked.y())
        return false;
    const bool leftGrew = asked.right() == before.right() && asked.left() < before.left();
    const bool rightGrew = asked.left() == before.left() && asked.right() > before.right();
    // The frame's left edge and width, as openbox counts them.
    int frameLeft = asked.left() - kBorder;
    const int frameWidth = asked.width() + 2 * kBorder;
    if (leftGrew && frameLeft < available.left())
        frameLeft = available.left();
    if (rightGrew && frameLeft + frameWidth > available.left() + available.width())
        frameLeft = available.left() + std::max(0, available.width() - frameWidth);
    return frameLeft + kBorder != asked.left() && placed.x() == frameLeft + kBorder;
}

/// Under Wine with a Linux window manager running (the Wine runners'
/// openbox), whose frame the Windows program can't see. The program can't
/// see the window manager either, so whoever starts one beside Wine says so
/// by setting VP_WINE_WINDOW_MANAGER to its name (scripts/wine). Unset or
/// empty: no window manager, and Wine puts every window exactly where it is
/// asked, so the allowances for that frame (movedInsideByHiddenFrame(),
/// shrunkAcrossByHiddenFrame()) are off. Never on a real PC, nor on Linux
/// or the Mac (runsUnderWine()).
bool wineWindowManagerRuns()
{
    return runsUnderWine() && !qEnvironmentVariable("VP_WINE_WINDOW_MANAGER").isEmpty();
}

/// For a failure message under Wine with VP_WINE_WINDOW_MANAGER unset: the
/// test then wants every window exactly where it was asked, which a Linux
/// window manager started beside Wine doesn't do. Empty elsewhere.
QString wineWindowManagerHint()
{
    if (!runsUnderWine() || wineWindowManagerRuns())
        return QString();
    return QStringLiteral(" (under Wine with VP_WINE_WINDOW_MANAGER unset, so no window manager is expected: if one"
                          " runs beside Wine, set it to its name, as scripts/wine/build-and-test.sh does)");
}

bool isBlack(QRgb c)
{
    return qRed(c) < 40 && qGreen(c) < 40 && qBlue(c) < 40;
}

/// Black pixels on the outermost rows and columns of `img`. With `seam`, so
/// many pixels either side of each edge's middle are passed over: where a
/// picture made of quarters has its own colour seam, which the drawing can
/// darken there (fitAndCheckNoBars()). A bar, a whole row or column, still
/// counts.
struct EdgeBars
{
    int top = 0, bottom = 0, left = 0, right = 0;
    int total() const { return top + bottom + left + right; }
};

EdgeBars blackEdges(const QImage &img, int seam = 0)
{
    EdgeBars e;
    const int w = img.width(), h = img.height();
    // Pixel i of n has its centre at i + 0.5: within `seam` of n / 2.
    const auto nearMiddle = [seam](int i, int n) { return seam > 0 && std::abs(2 * i + 1 - n) <= 2 * seam; };
    for (int x = 0; x < w; ++x) {
        if (nearMiddle(x, w))
            continue;
        e.top += isBlack(img.pixel(x, 0));
        e.bottom += isBlack(img.pixel(x, h - 1));
    }
    for (int y = 0; y < h; ++y) {
        if (nearMiddle(y, h))
            continue;
        e.left += isBlack(img.pixel(0, y));
        e.right += isBlack(img.pixel(w - 1, y));
    }
    return e;
}

QString describe(const EdgeBars &e)
{
    return QStringLiteral("black edge pixels: top %1, bottom %2, left %3, right %4")
        .arg(e.top).arg(e.bottom).arg(e.left).arg(e.right);
}

/// Luma of a pixel (Rec. 709, 0-255).
int lumaOf(QRgb c)
{
    return (54 * qRed(c) + 183 * qGreen(c) + 19 * qBlue(c) + 128) >> 8;
}

/// The median luma of row `y` (or column `x` if `y` < 0) of `img`.
int medianLuma(const QImage &img, int x, int y)
{
    QVector<int> v;
    if (y >= 0) {
        for (int i = 0; i < img.width(); ++i)
            v << lumaOf(img.pixel(i, y));
    } else {
        for (int i = 0; i < img.height(); ++i)
            v << lumaOf(img.pixel(x, i));
    }
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

/// Edge rows and columns of `img` darker than the picture 6 pixels inside
/// them (by their median, so a light thing near one edge doesn't count):
/// what a crop right at a black bar's edge leaves. Empty if none.
QString darkerEdges(const QImage &img)
{
    constexpr int kIn = 6;
    constexpr double kAtLeast = 0.9;
    const int w = img.width(), h = img.height();
    if (w <= 2 * kIn || h <= 2 * kIn)
        return QString();
    const struct { const char *side; int edge, inside; } rows[] = {
        {"top", medianLuma(img, 0, 0), medianLuma(img, 0, kIn)},
        {"bottom", medianLuma(img, 0, h - 1), medianLuma(img, 0, h - 1 - kIn)},
        {"left", medianLuma(img, 0, -1), medianLuma(img, kIn, -1)},
        {"right", medianLuma(img, w - 1, -1), medianLuma(img, w - 1 - kIn, -1)},
    };
    QStringList dark;
    for (const auto &r : rows) {
        if (r.edge < kAtLeast * r.inside)
            dark << QStringLiteral("%1 edge luma %2, %3 inside").arg(QLatin1String(r.side)).arg(r.edge).arg(r.inside);
    }
    return dark.join(QStringLiteral("; "));
}

/// The mean colour of `rect` in `img`.
std::array<double, 3> meanColour(const QImage &img, const QRect &rect)
{
    std::array<double, 3> sum{};
    int n = 0;
    const QRect r = rect & img.rect();
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) {
            const QRgb c = img.pixel(x, y);
            sum[0] += qRed(c);
            sum[1] += qGreen(c);
            sum[2] += qBlue(c);
            ++n;
        }
    }
    for (double &v : sum)
        v /= std::max(n, 1);
    return sum;
}

/// How far a solid-colour picture's edge row or column may be from its
/// middle, in 0-255 levels of any one colour: mpv's renderer crop drew the
/// cut edge rows darker by more than this, a cut frame draws them within it.
constexpr double kEdgeColourSlack = 6;

/// Which of the `sides` ("top", "bottom", "left", "right") of `img`, a
/// solid-colour picture whose picture reaches those sides, has its
/// outermost row or column darker or lighter than the picture's middle,
/// along the middle half of that side; empty if none.
QString uncleanEdges(const QImage &img, const QStringList &sides)
{
    const int w = img.width(), h = img.height();
    if (w < 8 || h < 8)
        return QStringLiteral("no picture");
    const auto middle = meanColour(img, QRect(w * 3 / 8, h * 3 / 8, w / 4, h / 4));
    QStringList bad;
    for (const QString &side : sides) {
        QRect edge;
        if (side == QLatin1String("top"))
            edge = QRect(w / 4, 0, w / 2, 1);
        else if (side == QLatin1String("bottom"))
            edge = QRect(w / 4, h - 1, w / 2, 1);
        else if (side == QLatin1String("left"))
            edge = QRect(0, h / 4, 1, h / 2);
        else
            edge = QRect(w - 1, h / 4, 1, h / 2);
        const auto c = meanColour(img, edge);
        double off = 0;
        for (int i = 0; i < 3; ++i)
            off = std::max(off, std::abs(c[i] - middle[i]));
        if (off > kEdgeColourSlack)
            bad << QStringLiteral("%1 edge %2,%3,%4 against the middle's %5,%6,%7")
                       .arg(side)
                       .arg(c[0], 0, 'f', 0).arg(c[1], 0, 'f', 0).arg(c[2], 0, 'f', 0)
                       .arg(middle[0], 0, 'f', 0).arg(middle[1], 0, 'f', 0).arg(middle[2], 0, 'f', 0);
    }
    return bad.join(QStringLiteral("; "));
}

QString describe(const QRect &r)
{
    return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

[[maybe_unused]] QString describeFrame(const QMargins &m)   // the openbox tests only (not on a Mac)
{
    return QStringLiteral("%1,%2,%3,%4").arg(m.left()).arg(m.top()).arg(m.right()).arg(m.bottom());
}

/// The window as the user sees it, its whole frame included (on Windows
/// 10/11 less the invisible resize border): what Fit keeps on screen.
QRect visiblePart(const MainWindow *w)
{
    return w->sizer()->visibleWindow();
}

bool pixelsRequired()
{
    return qEnvironmentVariableIntValue("VP_REQUIRE_PIXELS") != 0;
}

/// Calls `then` after each `type` event `watched` gets (and lets it through).
class EventWatch : public QObject
{
public:
    EventWatch(QObject *watched, QEvent::Type type, std::function<void()> then)
        : m_type(type)
        , m_then(std::move(then))
    {
        watched->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == m_type)
            m_then();
        return false;
    }

private:
    QEvent::Type m_type;
    std::function<void()> m_then;
};

/// Plays macOS's animated full screen for a window that no window manager
/// answers for, as Qt's own code for macOS tells it to the window (6.10.1,
/// qcocoawindow.mm):
///  - it goes by the state of the last animation that ended, so a state asked
///    for during one is taken for the state the window has, and never reaches
///    macOS (applyWindowState());
///  - as the animation ends, the window is told the state it has got to, also
///    when full screen was asked for meanwhile (windowDidExitFullScreen()),
///    or left (windowDidEnterFullScreen()).
/// Only full screen and normal: a window maximised after full screen isn't
/// played.
class PlaysMacFullScreen : public QObject
{
public:
    static constexpr int kAnimationMs = 100;

    explicit PlaysMacFullScreen(QWindow *window)
        : m_window(window)
        , m_fullScreen(window->windowStates() & Qt::WindowFullScreen)
    {
        m_animation.setSingleShot(true);
        m_animation.setInterval(kAnimationMs);
        connect(window, &QWindow::windowStateChanged, this, [this](Qt::WindowState asked) {
            if (!m_reporting && !m_animation.isActive() && (asked == Qt::WindowFullScreen) != m_fullScreen)
                m_animation.start();
        });
        connect(&m_animation, &QTimer::timeout, this, [this] {
            const Qt::WindowStates before = m_fullScreen ? Qt::WindowFullScreen : Qt::WindowNoState;
            m_fullScreen = !m_fullScreen;
            m_reporting = true;
            m_window->setWindowStates(m_fullScreen ? Qt::WindowFullScreen : Qt::WindowNoState);
            m_reporting = false;
            QWindowStateChangeEvent event(before);
            QSpontaneKeyEvent::setSpontaneous(&event);
            QApplication::instance()->notify(m_window, &event);
        });
    }

    /// The state of the last animation that ended: what is on the screen.
    bool isFullScreen() const { return m_fullScreen; }

private:
    QWindow *m_window;
    QTimer m_animation;
    bool m_fullScreen;
    bool m_reporting = false;
};

/// The sizes the player itself gives `window` (setGeometry(), resize()):
/// its Resize events that don't come from the window system.
class OwnResizes : public QObject
{
public:
    explicit OwnResizes(QWidget *window) { window->installEventFilter(this); }
    const QList<QSize> &sizes() const { return m_sizes; }

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Resize && !event->spontaneous())
            m_sizes << static_cast<const QResizeEvent *>(event)->size();
        return false;
    }

private:
    QList<QSize> m_sizes;
};

/// The lines the program logs while this lives (qInfo() and the rest),
/// each passed on as before, to the test's own log.
class LogLines
{
public:
    LogLines()
    {
        s_self = this;
        m_previous = qInstallMessageHandler(&LogLines::handle);
    }
    ~LogLines()
    {
        qInstallMessageHandler(m_previous);
        const std::lock_guard<std::mutex> lock(s_mutex);
        s_self = nullptr;
    }
    /// The lines so far that `pattern` matches.
    QStringList matching(const QRegularExpression &pattern) const
    {
        const std::lock_guard<std::mutex> lock(s_mutex);
        QStringList found;
        for (const QString &line : m_lines)
            if (pattern.match(line).hasMatch())
                found << line;
        return found;
    }

private:
    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message)
    {
        QtMessageHandler previous = nullptr;
        {
            const std::lock_guard<std::mutex> lock(s_mutex);
            if (s_self) {
                s_self->m_lines << message;
                previous = s_self->m_previous;
            }
        }
        if (previous)
            previous(type, context, message);
    }
    inline static std::mutex s_mutex;
    inline static LogLines *s_self = nullptr;
    QtMessageHandler m_previous = nullptr;
    QStringList m_lines;
};

#ifdef VP_HAVE_XCB
/// Plays a window manager that reports a window normal again before it
/// gives the window its normal frame and geometry, as openbox did on a
/// busy computer (0.12 s later): from its making on, the X events that tell
/// Qt the window's frame or geometry changed (ConfigureNotify, and the
/// PropertyNotify of _NET_FRAME_EXTENTS) are held back, while those of its
/// state (_NET_WM_STATE) go through. release() then tells Qt the window's
/// frame and geometry as they are by then, in one ConfigureNotify, as a
/// window manager may send one (Qt reads the frame again on each), and lets
/// later events through. With `afterStateMs` >= 0 that happens by itself so
/// many ms after the player has heard that the window's state is no longer
/// maximised. Not from the first notice of its state: on a busy computer
/// one came while the window was still maximised (after the test had seen
/// it so, before the Fit), and the frame, given back from that one, came
/// before the window even left maximised: the Fit had nothing to wait for
/// (once in 30 runs). A window manager is a program of its own: it sends
/// the frame from a thread and an X connection of its own, so a player held
/// up meanwhile (a busy computer drawing a 4K picture in software) doesn't
/// hold it up too, and finds the frame in once it goes on.
///
/// The geometry it gives back is the X server's when Qt hears it, not when
/// release() read it: read while openbox was still placing the window the
/// Fit had just sized (its frame moved, the window inside not yet made
/// bigger: 22,20 820x380 for 22,20 1875x1055), and heard after openbox's own
/// news of the new size, the old size had the last word, and the player took
/// the window for 820x380 (automaticFitWaitsForTheNormalFrame under openbox
/// on a loaded computer, once in a full run). A real window manager never
/// tells a window an older place after a newer one.
class LateFrame : public QAbstractNativeEventFilter
{
public:
    LateFrame(QWidget *window, int afterStateMs)
        : m_window(xcb_window_t(window->winId()))
        , m_afterStateMs(afterStateMs)
    {
        xcb_connection_t *qt = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        m_frameExtents = atom(qt, "_NET_FRAME_EXTENTS");
        m_state = atom(qt, "_NET_WM_STATE");
        m_maximisedVert = atom(qt, "_NET_WM_STATE_MAXIMIZED_VERT");
        m_maximisedHorz = atom(qt, "_NET_WM_STATE_MAXIMIZED_HORZ");
        m_own = xcb_connect(nullptr, nullptr);   // DISPLAY, Qt's display
        if (xcb_connection_has_error(m_own))
            qWarning("A window manager slow to give the frame back: could not open an X connection of its own");
        if (afterStateMs >= 0)
            m_thread = std::thread([this] { releaseInTime(); });
        qGuiApp->installNativeEventFilter(this);
    }
    ~LateFrame() override
    {
        qGuiApp->removeNativeEventFilter(this);
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_quit = true;
        }
        m_wake.notify_all();
        if (m_thread.joinable())
            m_thread.join();
        xcb_disconnect(m_own);
    }

    /// Events held back so far.
    int held() const { return m_held; }
    bool released() const { return m_released; }

    /// The window's geometry as the X server has it now, whatever Qt has
    /// heard (invalid without a connection of its own).
    QRect geometryNow() const
    {
        if (xcb_connection_has_error(m_own))
            return QRect();
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(m_own)).data->root;
        xcb_get_geometry_reply_t *size = xcb_get_geometry_reply(m_own, xcb_get_geometry(m_own, m_window), nullptr);
        xcb_translate_coordinates_reply_t *place =
            xcb_translate_coordinates_reply(m_own, xcb_translate_coordinates(m_own, m_window, root, 0, 0), nullptr);
        const QRect r = size && place ? QRect(place->dst_x, place->dst_y, size->width, size->height) : QRect();
        free(size);
        free(place);
        return r;
    }

    /// release() gives the window `frame` (_NET_FRAME_EXTENTS) along with
    /// its geometry, in place of the one the window manager set: a window
    /// manager that draws a normal window with this frame. Call before
    /// release().
    void giveBackFrame(const QMargins &frame)
    {
        m_frameGivenBack = frame;
        m_givesBackFrame = true;
    }

    /// The twin of that loaded computer: release() gives back `before`,
    /// the window's place before the window manager placed it where the
    /// player asked, and sends it only once the window manager has placed
    /// the window at `asked()` and told Qt so.
    void readBeforeTheWindowManagerPlacesIt(const QRect &before, std::function<QRect()> asked)
    {
        m_earlyRead = before;
        m_asked = std::move(asked);
    }

    /// From any thread.
    void release()
    {
        if (m_released.exchange(true))
            return;
        if (xcb_connection_has_error(m_own))
            return;   // no setup to read (said when it was made): the frame never comes back
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(m_own)).data->root;
        xcb_get_geometry_reply_t *size = xcb_get_geometry_reply(m_own, xcb_get_geometry(m_own, m_window), nullptr);
        xcb_translate_coordinates_reply_t *place =
            xcb_translate_coordinates_reply(m_own, xcb_translate_coordinates(m_own, m_window, root, 0, 0), nullptr);
        if (m_asked && size && place) {
            // The twin: what was read before, sent once the window manager
            // has moved on (Qt's request flushed, so it can).
            xcb_flush(qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection());
            const QRect asked = m_asked();
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (geometryNow() != asked && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (geometryNow() != asked)
                qWarning("The window manager did not place the window at %d,%d %dx%d within 3 s", asked.x(), asked.y(),
                         asked.width(), asked.height());
            // Its own news of the new place sent too.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            place->dst_x = int16_t(m_earlyRead.x());
            place->dst_y = int16_t(m_earlyRead.y());
            size->width = uint16_t(m_earlyRead.width());
            size->height = uint16_t(m_earlyRead.height());
        }
        {
            const std::lock_guard<std::mutex> lock(m_mutex);
            m_releasedAt = std::chrono::steady_clock::now();
            m_gaveBack = size && place ? QRect(place->dst_x, place->dst_y, size->width, size->height) : QRect();
        }
        if (m_givesBackFrame) {
            // Before the geometry, on the same connection: Qt hears the
            // frame's change first, and reads it again with the geometry.
            const uint32_t extents[4] = {uint32_t(m_frameGivenBack.left()), uint32_t(m_frameGivenBack.right()),
                                         uint32_t(m_frameGivenBack.top()), uint32_t(m_frameGivenBack.bottom())};
            xcb_change_property(m_own, XCB_PROP_MODE_REPLACE, m_window, m_frameExtents, XCB_ATOM_CARDINAL, 32, 4,
                                extents);
        }
        if (size && place) {
            // Sent, so in the root window's coordinates (ICCCM 4.1.5).
            xcb_configure_notify_event_t event{};
            event.response_type = XCB_CONFIGURE_NOTIFY;
            event.event = m_window;
            event.window = m_window;
            event.x = place->dst_x;
            event.y = place->dst_y;
            event.width = size->width;
            event.height = size->height;
            event.border_width = size->border_width;
            event.pad1 = kOurs;
            xcb_send_event(m_own, 0, m_window, XCB_EVENT_MASK_STRUCTURE_NOTIFY,
                           reinterpret_cast<const char *>(&event));
            xcb_flush(m_own);
        }
        free(size);
        free(place);
    }

    bool nativeEventFilter(const QByteArray &, void *message, qintptr *) override
    {
        const auto *event = static_cast<const xcb_generic_event_t *>(message);
        if (m_released) {
            auto *configure = reinterpret_cast<xcb_configure_notify_event_t *>(message);
            if ((event->response_type & 0x7f) == XCB_CONFIGURE_NOTIFY && configure->window == m_window
                && configure->pad1 == kOurs && !m_reported) {
                // The geometry given back, as the X server has it now: what
                // the window manager did since release() read it comes to
                // Qt before this, so this must not undo it. Whatever it does
                // from now on comes after.
                const QRect now = geometryNow();
                if (now.isValid()) {
                    configure->x = int16_t(now.x());
                    configure->y = int16_t(now.y());
                    configure->width = uint16_t(now.width());
                    configure->height = uint16_t(now.height());
                }
                // The frame given back reaches the player: say when (on
                // Qt's thread, as the test's log wants).
                report(now);
            }
            return false;
        }
        switch (event->response_type & 0x7f) {
        case XCB_CONFIGURE_NOTIFY:
            if (reinterpret_cast<const xcb_configure_notify_event_t *>(event)->window != m_window)
                return false;
            ++m_held;
            return true;
        case XCB_PROPERTY_NOTIFY: {
            const auto *change = reinterpret_cast<const xcb_property_notify_event_t *>(event);
            if (change->window != m_window)
                return false;
            if (change->atom == m_frameExtents) {
                ++m_held;
                return true;
            }
            if (change->atom == m_state && !maximisedNow()) {
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_stateSeen) {
                    m_stateSeen = true;
                    m_stateAt = std::chrono::steady_clock::now();
                    m_wake.notify_all();
                }
            }
            return false;
        }
        default:
            return false;
        }
    }

private:
    /// The window's state as the window manager has it now
    /// (_NET_WM_STATE): maximised either way. Read on the window manager's
    /// own connection, which nothing holds back; without one, never.
    bool maximisedNow() const
    {
        if (xcb_connection_has_error(m_own))
            return false;
        xcb_get_property_reply_t *reply = xcb_get_property_reply(
            m_own, xcb_get_property(m_own, 0, m_window, m_state, XCB_ATOM_ATOM, 0, 32), nullptr);
        bool maximised = false;
        if (reply) {
            const auto *states = static_cast<const xcb_atom_t *>(xcb_get_property_value(reply));
            const int count = xcb_get_property_value_length(reply) / int(sizeof(xcb_atom_t));
            for (int i = 0; i < count; ++i)
                maximised = maximised || states[i] == m_maximisedVert || states[i] == m_maximisedHorz;
            free(reply);
        }
        return maximised;
    }

    static xcb_atom_t atom(xcb_connection_t *connection, const char *name)
    {
        xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(
            connection, xcb_intern_atom(connection, 0, uint16_t(strlen(name)), name), nullptr);
        const xcb_atom_t a = reply ? reply->atom : xcb_atom_t(XCB_ATOM_NONE);
        free(reply);
        return a;
    }

    /// The window manager's own thread: the frame goes back `m_afterStateMs`
    /// after the state, however busy the player is.
    void releaseInTime()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_wake.wait(lock, [this] { return m_quit || m_stateSeen; });
        if (m_quit)
            return;
        if (m_wake.wait_until(lock, m_stateAt + std::chrono::milliseconds(m_afterStateMs), [this] { return m_quit; }))
            return;
        lock.unlock();
        release();
    }

    void report(const QRect &heard)
    {
        m_reported = true;
        const std::lock_guard<std::mutex> lock(m_mutex);
        const auto ms = [](std::chrono::steady_clock::duration d) {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
        };
        const auto now = std::chrono::steady_clock::now();
        if (!m_gaveBack.isValid()) {
            qWarning("Could not read the window's geometry to give it back");
            return;
        }
        qInfo("A window manager slow to give the frame back: %d events held, the window at %d,%d %dx%d given back "
              "%lld ms after the state was heard, heard %lld ms later",
              int(m_held), m_gaveBack.x(), m_gaveBack.y(), m_gaveBack.width(), m_gaveBack.height(),
              m_stateSeen ? ms(m_releasedAt - m_stateAt) : -1LL, ms(now - m_releasedAt));
        if (heard.isValid() && heard != m_gaveBack)
            qInfo("The window manager placed the window meanwhile: given back at %d,%d %dx%d, its place when heard",
                  heard.x(), heard.y(), heard.width(), heard.height());
    }

    static constexpr uint8_t kOurs = 0x56;   // in the ConfigureNotify release() sends (a pad byte)
    xcb_connection_t *m_own = nullptr;   // the window manager's
    xcb_window_t m_window;
    int m_afterStateMs;
    xcb_atom_t m_frameExtents = XCB_ATOM_NONE;
    xcb_atom_t m_state = XCB_ATOM_NONE;
    xcb_atom_t m_maximisedVert = XCB_ATOM_NONE;
    xcb_atom_t m_maximisedHorz = XCB_ATOM_NONE;
    std::atomic<int> m_held{0};
    std::atomic<bool> m_released{false};
    bool m_reported = false;
    QMargins m_frameGivenBack;            // giveBackFrame()
    bool m_givesBackFrame = false;
    QRect m_earlyRead;                    // readBeforeTheWindowManagerPlacesIt()
    std::function<QRect()> m_asked;
    std::mutex m_mutex;                   // guards what follows
    std::condition_variable m_wake;
    bool m_stateSeen = false;
    bool m_quit = false;
    std::chrono::steady_clock::time_point m_stateAt;
    std::chrono::steady_clock::time_point m_releasedAt;
    QRect m_gaveBack;
    std::thread m_thread;
};

/// Calls `then` once, as Qt is about to handle the first news of
/// `window`'s geometry (its ConfigureNotify) once `armed()`: with a
/// LateFrame, the first since it gave the frame back. Not necessarily the
/// one it sent: given back as openbox was placing the window, Qt handled
/// only openbox's own that followed it (it seems to keep the last of
/// several in its queue for a window). Either way Qt reads the window's
/// frame again with it.
class ConfigureHeard : public QAbstractNativeEventFilter
{
public:
    ConfigureHeard(QWidget *window, std::function<bool()> armed, std::function<void()> then)
        : m_window(xcb_window_t(window->winId()))
        , m_armed(std::move(armed))
        , m_then(std::move(then))
    {
        qGuiApp->installNativeEventFilter(this);
    }
    ~ConfigureHeard() override { qGuiApp->removeNativeEventFilter(this); }

    bool nativeEventFilter(const QByteArray &, void *message, qintptr *) override
    {
        const auto *configure = static_cast<const xcb_configure_notify_event_t *>(message);
        if (!m_heard && (configure->response_type & 0x7f) == XCB_CONFIGURE_NOTIFY && configure->window == m_window
            && m_armed()) {
            m_heard = true;
            m_then();
        }
        return false;
    }

private:
    xcb_window_t m_window;
    std::function<bool()> m_armed;
    std::function<void()> m_then;
    bool m_heard = false;
};

/// Qt's own thread that reads what the X server sends the player and hands
/// it on (QXcbEventQueue, Qt's X11 plugin): the player hears an event only
/// once this thread has taken it in, however long ago the X server sent it,
/// and on a computer too busy to run that thread at once, the player may go
/// on before it has.
class XEventReader
{
public:
    XEventReader()
    {
        // QThread names its thread after its class.
        const QDir tasks(QStringLiteral("/proc/self/task"));
        const QStringList ids = tasks.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &id : ids) {
            QFile comm(tasks.filePath(id + QStringLiteral("/comm")));
            if (comm.open(QIODevice::ReadOnly) && comm.readAll().trimmed() == "QXcbEventQueue")
                m_tid = id.toInt();
        }
    }

    bool found() const { return m_tid > 0; }

    /// Waiting for the X server (in poll()), so it has handed on all it
    /// took in: libxcb waits there only once its own queue is empty.
    bool waitsForTheServer() const
    {
        QFile call(QStringLiteral("/proc/self/task/%1/syscall").arg(m_tid));
        if (!call.open(QIODevice::ReadOnly))
            return false;
        bool number = false;
        const long id = call.readAll().split(' ').value(0).trimmed().toLong(&number);   // or "running"
        if (!number)
            return false;
#ifdef SYS_poll
        if (id == SYS_poll)
            return true;
#endif
#ifdef SYS_ppoll
        if (id == SYS_ppoll)
            return true;
#endif
        return false;
    }

    /// Until what the X server has sent the player so far is in Qt's queue,
    /// with this (the player's) thread held up meanwhile, outside the event
    /// loop: a round trip to the server on Qt's connection, whose answer
    /// comes after all of it, then until the reader waits for the server
    /// again. False if it doesn't within `timeoutMs`.
    bool waitUntilTakenIn(int timeoutMs) const
    {
        xcb_connection_t *qt = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        free(xcb_get_input_focus_reply(qt, xcb_get_input_focus(qt), nullptr));
        QElapsedTimer waited;
        waited.start();
        while (!waitsForTheServer()) {
            if (waited.elapsed() > timeoutMs)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }

private:
    int m_tid = 0;
};
#endif

// The renderer's shader for the flat VR view (VrShader.h) without mpv: drawn
// by OpenGL 3.2 alone, with stand-ins for what mpv gives it.
class ShaderAlone
{
public:
    /// False if this machine has no OpenGL 3.2.
    bool hasOpenGl()
    {
        QSurfaceFormat format;
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        m_context.setFormat(format);
        m_surface.setFormat(format);
        m_surface.create();
        if (!m_context.create() || !m_context.makeCurrent(&m_surface) || m_context.format().version() < qMakePair(3, 2))
            return false;
        m_gl = m_context.extraFunctions();
        return true;
    }
    /// `text` as mpv would read it, looking straight ahead with one eye until
    /// program() is told otherwise.
    bool compile(const QByteArray &text)
    {
        if (!m_none.create())
            return false;
        m_none.bind();
        const bool ok = m_program.addShaderFromSourceCode(QOpenGLShader::Vertex,
            "#version 150\nout vec2 at;\nvoid main() { at = vec2(gl_VertexID / 2, gl_VertexID % 2) * 2.0;"
            " gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0); }")
            && m_program.addShaderFromSourceCode(QOpenGLShader::Fragment,
            "#version 150\nin vec2 at;\nout vec4 colour;\nuniform sampler2D frame;\nuniform vec2 target_size;\n"
            "#define HOOKED_pos at\n#define HOOKED_size vec2(textureSize(frame, 0))\n"
            "#define HOOKED_tex(p) textureLod(frame, p, 0.0)\n"
            "vec4 linearize(vec4 c) { return pow(max(c, 0.0), vec4(2.4)); }\n"
            "vec4 delinearize(vec4 c) { return pow(max(c, 0.0), vec4(1.0 / 2.4)); }\n"
            "uniform int vr_projection;\nuniform int vr_stereo;\nuniform float vr_fov;\nuniform float vr_yaw;\n"
            "uniform float vr_pitch;\n" + text.mid(text.indexOf("#define VR_PI")) + "void main() { colour = hook(); }")
            && m_program.link() && m_program.bind();
        return ok;
    }
    QOpenGLShaderProgram &program() { return m_program; }
    /// The view of `frame` (four numbers a pixel, row by row from the top),
    /// `view` in size, in the same form.
    QList<float> draw(const QList<float> &frame, const QSize &size, const QSize &view)
    {
        GLuint textures[2], target = 0;
        m_gl->glGenTextures(2, textures);
        for (int i = 0; i < 2; ++i) {
            const QSize is = i ? view : size;
            m_gl->glBindTexture(GL_TEXTURE_2D, textures[i]);
            m_gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, is.width(), is.height(), 0, GL_RGBA, GL_FLOAT,
                               i ? nullptr : frame.constData());
            m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            m_gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        m_gl->glGenFramebuffers(1, &target);
        m_gl->glBindFramebuffer(GL_FRAMEBUFFER, target);
        m_gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
        m_gl->glBindTexture(GL_TEXTURE_2D, textures[0]);
        m_gl->glViewport(0, 0, view.width(), view.height());
        m_program.setUniformValue("frame", 0);
        m_program.setUniformValue("target_size", QVector2D(view.width(), view.height()));
        m_gl->glDrawArrays(GL_TRIANGLES, 0, 3);
        QList<float> shown(view.width() * view.height() * 4);
        m_gl->glReadPixels(0, 0, view.width(), view.height(), GL_RGBA, GL_FLOAT, shown.data());
        m_gl->glDeleteFramebuffers(1, &target);
        m_gl->glDeleteTextures(2, textures);
        return shown;
    }
    GLenum error() { return m_gl->glGetError(); }

private:
    QOffscreenSurface m_surface;
    QOpenGLContext m_context;
    QOpenGLExtraFunctions *m_gl = nullptr;
    QOpenGLVertexArrayObject m_none;
    QOpenGLShaderProgram m_program;
};

} // namespace

/// Runs a helper and ends the test function if the helper failed or skipped
/// (QVERIFY and QSKIP inside a helper only leave the helper).
#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed() || m_stopped)                                               \
            return;                                                                                \
    } while (false)

class TestWindowSize : public QObject
{
    Q_OBJECT
private slots:
    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void initTestCase()
    {
#ifdef Q_OS_MACOS
        // As in main.cpp: mpv's renderer needs a 3.2 core profile on macOS.
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        QGuiApplication::setQuitOnLastWindowClosed(false);   // a test closes the window
        // Settings of this process alone, in a test folder (OwnSettings.h).
        ownsettings::use(QStringLiteral("tst_window_size"));
        const QScreen *screen = QGuiApplication::primaryScreen();
        QVERIFY(screen);
        qInfo("Screen %s: %dx%d, available %s, scaling %.2f, platform %s", qPrintable(screen->name()),
              screen->geometry().width(), screen->geometry().height(),
              qPrintable(describe(screen->availableGeometry())), screen->devicePixelRatio(),
              qPrintable(QGuiApplication::platformName()));
    }

    void init()
    {
        m_stopped = false;
        vrview::forgetViewersChoices();   // V pressed in another test, for one of the same clips
    }

    void cleanup()
    {
        m_settleChecks.reset();
        m_video = nullptr;
        m_window.reset();
        m_alone.reset();
        QSettings().remove(QLatin1String(sizing::kSettingsGroup));
        QSettings().remove(QStringLiteral("view/autoFit"));   // a test that turned it on and failed
        QSettings().remove(QStringLiteral("view/playlistOpen"));   // a window as the app starts left it
    }

    // The controls over a playing picture look as Qt draws them, at any
    // display scaling. While a video plays, mpv draws into a window of its
    // own (MpvVideoWidget, "direct"), and a copy of the controls is laid
    // over each frame there. At 125 %, 150 % and 175 % that copy was laid
    // over the frame stretched by a fraction of a pixel and up to a pixel
    // away: the buttons, their edges and the text looked soft (worst pixel
    // 17-90 levels off on Linux, 64 under Wine at 120 dpi). Compared, pixel
    // for pixel, with the same window drawn by Qt alone (VP_VIDEO_DIRECT=0):
    // the buttons at the bar's right end, which nothing playing changes.
    // Runs at 1.25x and 1.5x (CMakeLists.txt). Not at 1.75x: there two
    // windows asked for the same size can come out a logical pixel apart
    // under openbox, and the buttons then aren't in the same place.
    void controlsOverThePictureLookAsQtDrawsThem()
    {
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            VP_SKIP("Needs X11: the screen's own pixels, mpv's window among them");
        bool scaled = false;
        const double scale = qEnvironmentVariable("QT_SCALE_FACTOR").toDouble(&scaled);
        if (!scaled || scale == std::round(scale))
            VP_SKIP("Runs at 125 % and 150 % (tst_window_size_at_1.25x, _1.5x): at a whole scaling every "
                    "place is a whole pixel, and the copy is drawn exactly anyway");
        QImage direct, drawnByQt;
        QSize size;
        const qreal dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
        STEP(controlsOnScreen(true, direct, size));
        const QSize directSize = size;
        STEP(controlsOnScreen(false, drawnByQt, size));
        QVERIFY2(size == directSize && drawnByQt.size() == direct.size(),
                 qPrintable(QStringLiteral("window %1x%2 drawn directly, %3x%4 by Qt; buttons %5x%6 and %7x%8 px")
                                .arg(directSize.width()).arg(directSize.height()).arg(size.width())
                                .arg(size.height()).arg(direct.width()).arg(direct.height())
                                .arg(drawnByQt.width()).arg(drawnByQt.height())));
        // Qt's own drawing and the native window can be a row apart where
        // the window's physical size isn't its logical one times the
        // scaling: each loses the row past the window's edge at its own
        // side. So the best of the shifts by up to a pixel.
        int best = 256;
        QPoint shift;
        const int m = 1;
        for (int dy = -m; dy <= m; ++dy) {
            for (int dx = -m; dx <= m; ++dx) {
                int worst = 0;
                for (int y = m; y < direct.height() - m; ++y)
                    for (int x = m; x < direct.width() - m; ++x) {
                        const QRgb a = direct.pixel(x, y), b = drawnByQt.pixel(x + dx, y + dy);
                        worst = std::max({worst, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)),
                                          std::abs(qBlue(a) - qBlue(b))});
                    }
                if (worst < best) {
                    best = worst;
                    shift = QPoint(dx, dy);
                }
            }
        }
        qInfo("Controls over the picture at %.2fx, window %dx%d: worst pixel %d levels from Qt's own drawing "
              "(shifted %d,%d)", dpr, size.width(), size.height(), best,
              shift.x(), shift.y());
        if (best > 2) {
            const QString dir = QDir::tempPath();
            direct.save(dir + QStringLiteral("/controls-direct.png"));
            drawnByQt.save(dir + QStringLiteral("/controls-qt.png"));
        }
        QVERIFY2(best <= 2, qPrintable(QStringLiteral("the controls laid over mpv's own window are %1 levels off "
                                                      "from Qt's own drawing of them at the worst pixel (shifted "
                                                      "%2,%3; both pictures in %4)")
                                           .arg(best).arg(shift.x()).arg(shift.y()).arg(QDir::tempPath())));
    }

    void firstStartGetsTheDefaultSize()
    {
        STEP(openWindow());
        const QRect available = m_window->screen()->availableGeometry();
        if (available.width() >= 1000 && available.height() >= 700)
            QCOMPARE(m_window->size(), WindowSizer::kDefaultSize);
        QVERIFY2(available.contains(visiblePart(m_window.get())),
                 qPrintable(QStringLiteral("the new window is on screen: it shows at %1 (client area %2), free area %3")
                                .arg(describe(visiblePart(m_window.get())), describe(m_window->geometry()),
                                     describe(available))));
    }

    // With the automatic Fit on (the menu item): each video is fitted as it
    // starts; audio, and a full-screen window, are left alone.
    void automaticFit()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->setAutoFit(true);
        FitSpy fitted(m_window->sizer());
        int fits = 0;
        struct Clip { const char *file; QSize video; };
        for (const Clip &clip : {Clip{"color_3840x2160.mp4", {3840, 2160}}, Clip{"color_720x1280.mp4", {720, 1280}},
                                 Clip{"color_1920x804.mp4", {1920, 804}}}) {
            STEP(play(clip.file, clip.video));
            ++fits;
            VP_TRY_FITS(fitted, fits, 5000);
            QTRY_COMPARE(m_window->size(), m_window->sizer()->lastFit().geometry.size());
            QVERIFY(m_window->sizer()->lastFit().exact);
        }
        // The same shape again: the window, already right, stays put.
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTest::qWait(500);
        QCOMPARE(fitted.count(), fits);
        // Audio: no change.
        const QRect before = m_window->geometry();
        m_window->openFiles({data("tone.opus")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
        QTest::qWait(500);
        QCOMPARE(m_window->geometry(), before);
        // Full screen stays; the video is fitted when it ends.
        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen() && !m_window->sizer()->stateChangePending());
        m_window->openFiles({data("color_3840x2160.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->videoSize(), QSize(3840, 2160), 10000);
        QTest::qWait(500);
        QVERIFY(m_window->isFullScreen());
        QCOMPARE(fitted.count(), fits);
        m_window->leaveFullscreen();
        ++fits;
        VP_TRY_FITS(fitted, fits, WindowSizer::kStateChangeTimeoutMs + 5000);
        // Turned off: the window keeps its size.
        m_window->setAutoFit(false);
        STEP(play("color_720x1280.mp4", {720, 1280}));
        QTest::qWait(500);
        QCOMPARE(fitted.count(), fits);
        QSettings().remove(QStringLiteral("view/autoFit"));
    }

    // Rule 1: opening files of other sizes and shapes never changes the
    // window; the picture is scaled to it, larger or smaller than the video.
    void loadingVideosKeepsTheWindowSize()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();

        struct Clip { const char *file; QSize video; };
        const Clip clips[] = {
            {"color_3840x2160.mp4", {3840, 2160}},          // 4K: shrunk into the window
            {"color_160x90.mp4", {160, 90}},                // tiny: enlarged
            {"color_720x1280.mp4", {720, 1280}},            // portrait
            {"color_1920x804.mp4", {1920, 804}},            // wider than the window
            {"color_160x90_rotated90.mp4", {90, 160}},      // turned by its metadata
            {"color_720x480_tallpixels.mp4", {720, 540}},   // 480 lines shown as 540
            // Phone video: stored landscape, shown portrait by its metadata.
            {"color_1280x720_rotated270.mp4", {720, 1280}},
            {"color_160x90_rotated180.mp4", {160, 90}},     // upside down: same shape
            {"color_720x480_widepixels.mp4", {853, 480}},   // 16:9 DVD: 720 columns shown as 853
            {"color_720x576_widepixels.mp4", {1024, 576}},  // 16:9 PAL DVD
            {"color_720x480_widepixels_rotated90.mp4", {480, 853}},   // both at once
            {"color_720x576_43pixels.mp4", {768, 576}},     // 4:3 PAL DVD: 720 columns shown as 768
            {"color_1440x1080_anamorphic.mp4", {1920, 1080}},   // HDV camcorder: 1440 shown as 1920
            // A phone's full HD video, stored 1920x1080 with a note to turn
            // it either way (the back and the front camera): shown upright.
            {"color_1920x1080_rotated90.mp4", {1080, 1920}},
            {"color_1920x1080_rotated270.mp4", {1080, 1920}},
            // The shape from the container alone: a 4:3 picture an MP4's
            // pasp box says is 16:9, and a 16:9 picture a Matroska display
            // size says is 4:3.
            {"color_640x480_flagged169.mp4", {853, 480}},
            {"color_640x360_aspect43.mkv", {640, 480}},
            // Audio with cover art: the cover is the picture.
            {"tone_cover.mp3", {300, 300}},
            {"tone_cover.m4a", {320, 240}},
            {"tone_cover.flac", {500, 500}},
        };
        for (const Clip &clip : clips) {
            STEP(play(clip.file, clip.video));
            QTest::qWait(150);   // anything that would resize has had its chance
            QCOMPARE(m_window->geometry(), before);
            // The picture is the largest one with the video's shape that fits
            // the window, centred: what mpv draws, to the pixel.
            QCOMPARE(m_video->size(), m_window->size());
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            const QRect picture = sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight());
            qInfo("%s: %dx%d shown at %dx%d (x%.2f) in a %dx%d window", clip.file, clip.video.width(),
                  clip.video.height(), picture.width(), picture.height(),
                  double(picture.width()) / clip.video.width(), m_window->width(), m_window->height());
            if (m_rendering)
                STEP(checkPictureDrawnAt(picture, fb));
        }

        // The next file of a playlist, and audio, change nothing either.
        m_window->openFiles({data("color_1920x804.mp4"), data("color_3840x2160.mp4"), data("tone.opus")});
        STEP(waitForPicture("color_1920x804.mp4", {1920, 804}));
        m_window->playNext();
        STEP(waitForPicture("color_3840x2160.mp4", {3840, 2160}));
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
        QTest::qWait(700);
        QCOMPARE(m_window->geometry(), before);
    }

    // Rule 2: the Fit button.
    void fitGivesABarFreeWindow_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("video");
        QTest::newRow("4K 16:9, larger than the screen") << "color_3840x2160.mp4" << QSize(3840, 2160);
        QTest::newRow("2.39:1 film") << "color_1920x804.mp4" << QSize(1920, 804);
        QTest::newRow("portrait phone video") << "color_720x1280.mp4" << QSize(720, 1280);
        QTest::newRow("DVD with tall pixels") << "color_720x480_tallpixels.mp4" << QSize(720, 540);
        QTest::newRow("tiny 16:9, enlarged") << "color_160x90.mp4" << QSize(160, 90);
        QTest::newRow("turned by its metadata") << "color_160x90_rotated90.mp4" << QSize(90, 160);
        QTest::newRow("phone video, turned 270 degrees") << "color_1280x720_rotated270.mp4" << QSize(720, 1280);
        QTest::newRow("upside down") << "color_160x90_rotated180.mp4" << QSize(160, 90);
        QTest::newRow("16:9 DVD with wide pixels") << "color_720x480_widepixels.mp4" << QSize(853, 480);
        QTest::newRow("16:9 PAL DVD with wide pixels") << "color_720x576_widepixels.mp4" << QSize(1024, 576);
        QTest::newRow("wide pixels and turned") << "color_720x480_widepixels_rotated90.mp4" << QSize(480, 853);
        QTest::newRow("4:3 PAL DVD with wide pixels") << "color_720x576_43pixels.mp4" << QSize(768, 576);
        QTest::newRow("HDV 1440x1080 shown 16:9") << "color_1440x1080_anamorphic.mp4" << QSize(1920, 1080);
        QTest::newRow("phone full HD, turned 90 degrees") << "color_1920x1080_rotated90.mp4" << QSize(1080, 1920);
        QTest::newRow("phone full HD, turned 270 degrees") << "color_1920x1080_rotated270.mp4" << QSize(1080, 1920);
        QTest::newRow("4:3 picture an MP4 says is 16:9") << "color_640x480_flagged169.mp4" << QSize(853, 480);
        QTest::newRow("16:9 picture a Matroska file says is 4:3") << "color_640x360_aspect43.mkv" << QSize(640, 480);
        QTest::newRow("mp3 with square cover art") << "tone_cover.mp3" << QSize(300, 300);
        QTest::newRow("m4a with 4:3 cover art") << "tone_cover.m4a" << QSize(320, 240);
        QTest::newRow("flac with cover art") << "tone_cover.flac" << QSize(500, 500);
    }

    void fitGivesABarFreeWindow()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(file, video));
        if (video == QSize(720, 540) || video == QSize(853, 480))
            QCOMPARE(m_window->player()->videoSourceHeight(), 480);   // DVD: 480 lines, shown 540 or 853 wide
        if (file == QLatin1String("color_1280x720_rotated270.mp4"))
            QCOMPARE(m_window->player()->videoSourceHeight(), 1280);   // stored 1280 wide, turned upright
        if (video == QSize(1080, 1920))
            QCOMPARE(m_window->player()->videoSourceHeight(), 1920);
        if (video == QSize(480, 853))
            QCOMPARE(m_window->player()->videoSourceHeight(), 720);
        if (video == QSize(768, 576))
            QCOMPARE(m_window->player()->videoSourceHeight(), 576);
        if (video == QSize(1920, 1080))
            QCOMPARE(m_window->player()->videoSourceHeight(), 1080);

        // Before: the user's size doesn't match the video, so there are bars
        // around a picture.
        if (m_rendering) {
            // A song's cover is drawn a moment after its size is known (a
            // still picture: one frame, once the sound has started).
            QImage before;
            const auto pictureShows = [&] {
                before = grabPicture();
                return !before.isNull() && !isBlack(before.pixel(before.width() / 2, before.height() / 2));
            };
            QTRY_VERIFY2_WITH_TIMEOUT(pictureShows(), "a picture before Fit", 3000);
            const EdgeBars bars = blackEdges(before);
            QVERIFY2(bars.total() > 0, qPrintable(QStringLiteral("expected bars before Fit; ") + describe(bars)));
        }

        // Press Fit.
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QVERIFY(button->isEnabled());
        FitSpy fitted(m_window->sizer());
        m_window->showControls();
        if (button->isVisible())
            QTest::mouseClick(button, Qt::LeftButton);
        else
            button->click();   // hidden in a narrow window; same signal
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        // Rule 4: remembered at once, not only when the window next moves.
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, fit.geometry);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QCOMPARE(m_video->size(), fit.videoArea);

        // As large as the screen allows: the whole window, frame included,
        // on the screen's free area, one side reaching (nearly) across it.
        const QRect available = m_window->screen()->availableGeometry();
        const QRect visible = visiblePart(m_window.get());
        QVERIFY2(available.contains(visible),
                 qPrintable(QStringLiteral("window %1 not inside the free area %2")
                                .arg(describe(visible), describe(available))));
#ifndef Q_OS_WIN
        // Elsewhere nothing of the frame is invisible: all of it is on screen.
        QVERIFY2(available.contains(m_window->frameGeometry()),
                 qPrintable(QStringLiteral("frame %1 not inside the free area %2")
                                .arg(describe(m_window->frameGeometry()), describe(available))));
#endif
        const int slackW = available.width() - visible.width();
        const int slackH = available.height() - visible.height();
        QVERIFY2(std::min(slackW, slackH) <= sizing::fitSearchRange(m_window->devicePixelRatio()),
                 qPrintable(QStringLiteral("not as large as the screen allows: %1 px spare across, %2 down")
                                .arg(slackW).arg(slackH)));

        // No bar, by mpv's own arithmetic at the real pixel size...
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        QVERIFY(fit.exact);
        QVERIFY(sizing::mpvFillsFramebuffer(video, fb, m_window->player()->videoSourceHeight()));
        // ... and as large as on Windows and macOS, which make any size: on
        // X11 at 150 % and 175 % the window manager's resize steps are moved
        // to the size Fit picks, so they cost it nothing. (Fit once kept to
        // the default steps: a smaller window at 150 %, and at 175 % on a
        // 1920 x 1080 screen no bar-free 2.39:1 size within reach at all.)
        sizing::FitRequest anySize = m_window->sizer()->lastFitRequest();
        anySize.logicalPixelSteps = false;
        QCOMPARE(fit.videoArea, sizing::fitWindowToVideo(anySize, sizing::currentScreens()).videoArea);
        qInfo("Fit %s: window %dx%d, video area %dx%d physical", qPrintable(file), m_window->width(),
              m_window->height(), fb.width(), fb.height());

        // ... and in the pixels mpv drew: no black row or column at any edge.
        if (!m_rendering)
            VP_SKIP("No OpenGL picture on this machine: the window checks passed, the pixel check can't run");
        QImage img;
        EdgeBars bars;
        // Give mpv a few frames to draw at the new size.
        const bool clean = QTest::qWaitFor([&] {
            img = grabPicture();
            bars = blackEdges(img);
            return img.size() == fb && bars.total() == 0;
        }, 3000);
        QVERIFY2(img.size() == fb, "the drawn picture has the fitted size");
        QVERIFY2(clean, qPrintable(describe(bars)));
        QVERIFY2(!isBlack(img.pixel(img.width() / 2, img.height() / 2)), "a picture after Fit");

        // The scaled runs (tests/CMakeLists.txt) also read the pixels on the
        // screen itself: what the window system made of the window, not only
        // what mpv drew.
        if (qEnvironmentVariableIntValue("VP_SCREEN_PIXELS"))
            STEP(checkScreenHasNoBars(fb));
    }

    // Files whose container says to show only a part of the picture
    // (src/player/ContainerCrop.h): that part alone shows, with no bar of
    // the stored frame around it, Fit sizes the window to it, and its edges
    // are as clean as its middle. Each clip stores 640x480: a picture with
    // a black bar above and below, which the container cuts off.
    // Solid-colour clips (64-line bars, on the codec's 16-line blocks, so
    // the codec keeps the edge sharp): each edge row and column of the
    // picture is its colour, not darker. mpv's own crop (MKV, in its
    // renderer) read the bar's rows next to the edge as it drew, and the top
    // and bottom rows came out darker. Four-colour clips (60-line bars): the
    // right part, the right way round.
    void containerCropShowsOnlyItsPart_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("video");
        QTest::addColumn<bool>("solid");
        QTest::newRow("MP4 clean aperture, solid colour") << "color_640x480_clap352.mp4" << QSize(640, 352) << true;
        QTest::newRow("MKV PixelCrop, solid colour") << "color_640x480_pixelcrop352.mkv" << QSize(640, 352) << true;
        QTest::newRow("MP4 clean aperture, four colours") << "crop_mp4_clap.mp4" << QSize(640, 360) << false;
        QTest::newRow("MKV PixelCrop, four colours") << "crop_mkv_pixelcrop.mkv" << QSize(640, 360) << false;
    }

    void containerCropShowsOnlyItsPart()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        QFETCH(bool, solid);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(file, video));
        // The frames are cut to the part shown (not marked for the
        // renderer to cut): as high as it.
        QCOMPARE(m_window->player()->videoSourceHeight(), video.height());

        // At the user's size (wider than the picture): the picture's top and
        // bottom rows are the window's, and as clean as its middle.
        if (m_rendering && solid) {
            QImage img;
            QString why;
            const bool clean = QTest::qWaitFor([&] {
                img = grabPicture();
                why = uncleanEdges(img, {QStringLiteral("top"), QStringLiteral("bottom")});
                return why.isEmpty();
            }, 3000);
            QVERIFY2(clean, qPrintable(QStringLiteral("at the user's size: ") + why));
        }

        // The four colours meet in the middle of each edge. Where blue meets
        // yellow, or red blue, the colour, stored at half the picture's
        // resolution (4:2:0), and the scaling draw a seam a pixel or two
        // wide that at some sizes is darker than the black check's limit:
        // (20,22,26) after Fit on 1920x1080 and 1728x1117 screens, and at 2x
        // on Retina-sized ones (Xvfb), but not on CI's 1600x1000. That is
        // the picture's own, not a bar, so the bar check passes over 4 of
        // the clip's pixels either side of the middle.
        STEP(fitAndCheckNoBars(video, solid ? 0 : 4));
        if (!m_rendering)
            VP_SKIP("No OpenGL picture on this machine: the size checks passed, the pixel checks can't run");
        QImage img = grabPicture();
        if (solid) {
            QString why;
            const bool clean = QTest::qWaitFor([&] {
                img = grabPicture();
                why = uncleanEdges(img, {QStringLiteral("top"), QStringLiteral("bottom"), QStringLiteral("left"),
                                         QStringLiteral("right")});
                return why.isEmpty();
            }, 3000);
            QVERIFY2(clean, qPrintable(QStringLiteral("after Fit: ") + why));
        } else {
            // Red, green / blue, yellow, by quarters (the clips' maker,
            // tests/data/README.md).
            const struct { double x, y; QRgb colour; const char *name; } quarters[] = {
                {0.25, 0.25, qRgb(191, 0, 0), "top left, red"},
                {0.75, 0.25, qRgb(0, 191, 0), "top right, green"},
                {0.25, 0.75, qRgb(0, 0, 191), "bottom left, blue"},
                {0.75, 0.75, qRgb(191, 191, 0), "bottom right, yellow"},
            };
            // Each quarter's colour is nearest to its own of the four (and
            // to none of the others, nor black): renderers and colour
            // settings shift the exact values a little.
            const auto distance = [](QRgb a, QRgb b) {
                return std::abs(qRed(a) - qRed(b)) + std::abs(qGreen(a) - qGreen(b)) + std::abs(qBlue(a) - qBlue(b));
            };
            for (const auto &q : quarters) {
                const QRgb c = img.pixel(int(q.x * img.width()), int(q.y * img.height()));
                bool nearest = distance(c, q.colour) < distance(c, qRgb(0, 0, 0));
                for (const auto &other : quarters)
                    nearest = nearest && (&other == &q || distance(c, q.colour) < distance(c, other.colour));
                QVERIFY2(nearest, qPrintable(QStringLiteral("%1 is %2,%3,%4").arg(QLatin1String(q.name))
                                                 .arg(qRed(c)).arg(qGreen(c)).arg(qBlue(c))));
            }
        }
    }

    // A VR video (src/player/VrView.h, docs/vr.md) opens in its flat view,
    // as a 16:9 camera would have filmed it: Fit sizes the window to the
    // view, with no bar. V shows the stored frames (two eyes, 2:1): the
    // window keeps its size (rule 1), the menu item is no longer checked and
    // the bar no longer says "flat VR view"; Fit then fits the stored
    // frames. V again: the view.
    void flatVrViewFitsAndVTurnsItOff()
    {
        STEP(openWindow(false, true));
        STEP(setUserGeometry());
        STEP(play(QStringLiteral("vrmeta_hemi_sbs.mp4"), vrViewSize()));
        MpvPlayer *player = m_window->player();
        QAction *item = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Flat VR View"))
                item = a;
        }
        QVERIFY(item);
        QTRY_VERIFY(player->isVrViewOn());
        QVERIFY(item->isEnabled());
        QVERIFY(item->isChecked());
        QTRY_VERIFY(m_window->controls()->nowPlaying().endsWith(QStringLiteral(" · flat VR view")));
        STEP(fitAndCheckNoBars(vrViewSize()));
        const QRect fitted = m_window->geometry();

        // By the system, else on a Mac in Qt alone (KeysActive.h).
        if (keysactive::activate(m_window.get()) == keysactive::How::None)
            VP_SKIP("The window can't be made active here, so window shortcuts don't fire");
        QTest::keyClick(m_window.get(), Qt::Key_V);
        QVERIFY(!player->isVrViewOn());
        QVERIFY(!item->isChecked());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("VR view off: shown as stored"));
        QTRY_COMPARE(player->videoSize(), QSize(1024, 512));
        QVERIFY(!m_window->controls()->nowPlaying().contains(QLatin1String("VR")));
        QCOMPARE(m_window->geometry(), fitted);
        STEP(fitAndCheckNoBars(QSize(1024, 512)));
        const QRect fittedStored = m_window->geometry();

        // A trim of black bars is the stored picture's: the view is made of
        // the whole frame, and the trim stays off as the view goes off.
        QVERIFY(player->setPictureTrim(QRect(0, 64, 1024, 384)));
        QTRY_COMPARE(player->videoSize(), QSize(1024, 384));
        QVERIFY(player->setVrView(true));
        QTRY_COMPARE(player->videoSize(), vrViewSize());
        QVERIFY(player->setVrView(false));
        QTRY_COMPARE(player->videoSize(), QSize(1024, 512));
        QTest::qWait(300);
        QCOMPARE(m_window->geometry(), fittedStored);

        // J, L, I and K look around while the view is on, and only then;
        // the window keeps its size.
        QTest::keyClick(m_window.get(), Qt::Key_L);
        QVERIFY(player->vrLook() == vrview::Look{});
        QTest::keyClick(m_window.get(), Qt::Key_V);
        QVERIFY(player->isVrViewOn());
        QVERIFY(item->isChecked());
        QCOMPARE(m_window->controls()->message(),
                 QStringLiteral("Flat VR view: VR180 side by side. Drag to look around; V shows it as stored"));
        // Fit at once, before mpv has said the view's size: it waits for
        // it, and fits the view, not the picture before.
        QCOMPARE(player->videoSize(), QSize(1024, 512));
        STEP(fitAndCheckNoBars(vrViewSize()));
        QCOMPARE(player->videoSize(), vrViewSize());
        const QRect fittedView = m_window->geometry();
        QVERIFY(fittedView != fittedStored);
        QTest::keyClick(m_window.get(), Qt::Key_L);
        QVERIFY((player->vrLook() == vrview::Look{30, 0}));
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Looking 30\u00b0 right"));
        // Up as far as the view's corners stay in the picture, and then
        // no further right.
        QTest::keyClick(m_window.get(), Qt::Key_I);
        QVERIFY((player->vrLook() == vrview::Look{30, 21.307}));
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Looking 30\u00b0 right, 21\u00b0 up"));
        QTest::keyClick(m_window.get(), Qt::Key_L);
        QCOMPARE(m_window->controls()->message(),
                 QStringLiteral("Looking 30\u00b0 right, 21\u00b0 up: the picture goes no further"));
        QTest::keyClick(m_window.get(), Qt::Key_J);
        QTest::keyClick(m_window.get(), Qt::Key_K);
        QVERIFY((player->vrLook() == vrview::Look{0, -8.693}));
        QTest::qWait(300);   // mpv draws the turned view
        QCOMPARE(player->videoSize(), vrViewSize());
        QCOMPARE(m_window->geometry(), fittedView);
    }

    // The flat view as the window draws it, by mpv's renderer or the filter
    // (VrShader.h): the clips' scene as an ordinary camera sees it, straight
    // squares and the left eye's disc in place, ahead and turned.
    void flatVrViewIsDrawnStraight_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<vrview::Layout>("layout");
        using vrview::Projection;
        using vrview::Stereo;
        QTest::newRow("VR180 side by side") << "vrmeta_hemi_sbs.mp4"
                                            << vrview::Layout{Projection::HalfEquirect, Stereo::SideBySide, 0};
        QTest::newRow("360 top-bottom") << "vrmeta_sphere_tb.mkv"
                                        << vrview::Layout{Projection::Equirect, Stereo::TopBottom, 0};
        QTest::newRow("fisheye 200 side by side") << "vrname_lens_MKX200.mp4"
                                                  << vrview::Layout{Projection::Fisheye, Stereo::SideBySide, 200};
        QTest::newRow("360 one eye") << "walk_VR_360.mp4"
                                     << vrview::Layout{Projection::Equirect, Stereo::Mono, 0};
    }
    void flatVrViewIsDrawnStraight()
    {
        QFETCH(QString, file);
        QFETCH(vrview::Layout, layout);
        // The 360 clip is too small to be VR by the number in its own name.
        QTemporaryDir dir;
        QString path = data(file);
        if (file == QLatin1String("walk_VR_360.mp4")) {
            path = dir.filePath(file);
            QVERIFY(QFile::copy(data("vrname_walk_360.mp4"), path));
        }
        STEP(openWindow(false, true));
        MpvPlayer *player = m_window->player();
        m_window->openFiles({path});
        const QSize stored(1024, layout.stereo == vrview::Stereo::TopBottom ? 1024 : 512);
        STEP(waitForPicture(file, vrshader::viewSize(layout, stored)));
        QTRY_VERIFY(player->isVrViewOn());
        QVERIFY2(player->vrLayout() == layout, qPrintable(vrview::describe(player->vrLayout())));
        player->pause();
        // A 16:9 view: Fit leaves no bar, so the window is all picture.
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        if (!m_rendering)
            VP_SKIP("No OpenGL picture on this machine: the pixel checks can't run");
        const auto matches = [&](const vrview::Look &look, VrSceneMatch &match) {
            return QTest::qWaitFor([&] {
                const QImage shown = grabPicture();
                match = matchVrScene(shown.constBits(), shown.width(), shown.height(), shown.bytesPerLine(), look);
                // VP_VR_SHOTS=<folder>: keep the last picture looked at there.
                if (qEnvironmentVariableIsSet("VP_VR_SHOTS"))
                    shown.save(qEnvironmentVariable("VP_VR_SHOTS") + QLatin1Char('/') + file + QStringLiteral(".png"));
                return match.difference < 8 && match.red > 0.8 && match.blue == 0;
            }, 5000);
        };
        const auto off = [](const VrSceneMatch &match) {
            return QStringLiteral("off by %1, the disc %2 red, %3 blue").arg(match.difference).arg(match.red).arg(match.blue);
        };
        VrSceneMatch match;
        QVERIFY2(matches({}, match), qPrintable(off(match)));
        qInfo("ahead: %s", qPrintable(off(match)));
        QVERIFY(player->turnVrView(20, 10));
        QVERIFY2(matches(player->vrLook(), match), qPrintable(off(match)));
        qInfo("turned: %s", qPrintable(off(match)));
        player->stop();   // so the copy can go
    }

    // Where the renderer draws the flat view and the graphics chip's driver
    // won't take the shader, the filter makes the view: here with a mistake
    // in the shader's file, so this libmpv's own words are what the player
    // goes by (vrshader::saysItWontDraw()). tst_player's
    // aRefusedFlatVrViewGoesToTheFilter has the rest, on Linux too.
    void aShaderTheChipRefusesGivesWayToTheFilter()
    {
        STEP(openWindow(false, true));
        if (!vrshader::rendererHasIt())
            VP_SKIP("This libmpv, or this OpenGL, draws the flat view with the filter anyway");
        QFile::remove(vrshader::file());   // one of its own, under a new name
        QFile file(vrshader::file());
        const auto back = qScopeGuard([&] {
            file.remove();
            vrshader::setRefused(false);
        });
        QVERIFY(file.open(QIODevice::ReadWrite));
        QByteArray text = file.readAll();
        text.replace("vec4 hook()\n{", "vec4 hook()\n{\n    no_chip_knows_this();");
        QVERIFY(text.contains("no_chip_knows_this") && file.resize(0) && file.seek(0));
        QCOMPARE(file.write(text), text.size());
        file.close();

        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("vrmeta_hemi_sbs.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(vrshader::refused(), 10000);
        QTRY_COMPARE(player->videoSize(), vrViewSize());
        QVERIFY(player->isVrViewOn());
        player->pause();
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        VrSceneMatch match;
        QVERIFY2(QTest::qWaitFor([&] {
            const QImage shown = grabPicture();
            match = matchVrScene(shown.constBits(), shown.width(), shown.height(), shown.bytesPerLine());
            return match.difference < 8 && match.red > 0.8 && match.blue == 0;
        }, 5000), qPrintable(QStringLiteral("off by %1").arg(match.difference)));
    }

    // The renderer's shader alone, drawn here by OpenGL with stand-ins for
    // what mpv gives it (so also where mpv draws the view with the filter,
    // as on Linux): one eye of a VR180 with fine upright stripes, in views
    // smaller and larger than the file's own size. It keeps the stripes a
    // view can show; those too fine for it come out as an even grey as
    // bright as they are, not as false stripes. And bright bars on a dark
    // ground get no darker line beside them, and no brighter one inside.
    // Both ways that VR_REACH gives: the app has one, compare_vr_view.py
    // tries the other. 0.4 s.
    void flatVrViewKeepsFineDetailAndMakesNoneUp_data()
    {
        QTest::addColumn<QByteArray>("reach");
        QTest::newRow("spline36") << QByteArray("3");
        QTest::newRow("spline16, the lighter one") << QByteArray("2");
    }
    void flatVrViewKeepsFineDetailAndMakesNoneUp()
    {
        QFETCH(QByteArray, reach);
        QFile file(vrshader::file());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray text = file.readAll();
        const QByteArray line("#define VR_REACH ");
        QCOMPARE(text.count(line), 1);
        text.replace(text.indexOf(line) + line.size(), 1, reach);
        // At the window's size: mpv has nothing left to scale.
        QVERIFY(text.contains("\n//!WIDTH OUTPUT.w\n//!HEIGHT OUTPUT.h\n"));

        ShaderAlone alone;
        if (!alone.hasOpenGl())
            VP_SKIP("No OpenGL 3.2 on this machine");
        QVERIFY2(alone.compile(text), qPrintable(alone.program().log()));
        alone.program().setUniformValue("vr_projection", 1);

        constexpr int kEye = 512;
        // The middle row's middle third in a view `width` wide, of stripes
        // `fine` times as fine as the file can hold, `high` above and below
        // the middle grey: their mean and their height (of even waves), and
        // the darkest and brightest place there. With `fine` 0, of bars; below
        // 0, bright from column 296 on. `across`: the file's degrees.
        constexpr float kDark = 0.15f, kBright = 0.9f;
        struct Shown {
            double mean, height, darkest, brightest;
        };
        const auto draw = [&](int width, double fine, double high, float across = 180) {
            const int height = width * vrview::kShapeH / vrview::kShapeW;
            QList<float> pixels(kEye * kEye * 4, 1.0f);
            for (int i = 0; i < kEye * kEye; ++i)
                std::fill_n(pixels.begin() + 4 * i, 3, fine > 0 ? float(0.5 + high * std::sin(M_PI * fine * (i % kEye)))
                                                       : (fine < 0 ? i % kEye >= 296 : i % kEye / 20 % 2) ? kBright : kDark);
            alone.program().setUniformValue("vr_fov", across);
            const QList<float> row = alone.draw(pixels, QSize(kEye, kEye), QSize(width, height)).mid(height / 2 * width * 4, width * 4);
            double sum = 0, squares = 0, darkest = 1, brightest = 0;
            const int from = width / 3, count = width - 2 * from;
            for (int x = from; x < from + count; ++x) {
                sum += row[4 * x];
                squares += double(row[4 * x]) * row[4 * x];
                darkest = std::min(darkest, double(row[4 * x]));
                brightest = std::max(brightest, double(row[4 * x]));
            }
            const double mean = sum / count;
            return Shown{mean, std::sqrt(2 * std::max(0.0, squares / count - mean * mean)), darkest, brightest};
        };
        const auto says = [](const Shown &shown) {
            return QStringLiteral("mean %1, stripes %2 high, %3 to %4")
                .arg(shown.mean).arg(shown.height).arg(shown.darkest).arg(shown.brightest);
        };
        // The file's own size is a view 388 wide.
        const auto larger = draw(800, 0.6, 0.2);
        QVERIFY2(larger.height > 0.17, qPrintable(says(larger)));
        const auto smaller = draw(320, 0.6, 0.2);
        QVERIFY2(smaller.height > 0.15, qPrintable(says(smaller)));
        // A third as large: a view with a pixel for each three of the file's.
        // (Stripes three of its pixels wide: finer ones as strong as these
        // beat with the file's own pixels, and as light that is really there.)
        const auto third = draw(120, 2.0 / 3.0, 0.5);
        QVERIFY2(third.height < 0.05, qPrintable(says(third)));
        double light = 0;
        for (int i = 0; i < 3; ++i)
            light += std::pow(0.5 + 0.5 * std::sin(2 * M_PI * i / 3), 2.4) / 3;
        QVERIFY2(std::abs(third.mean - std::pow(light, 1 / 2.4)) < 0.03, qPrintable(says(third)));
        // Bars, in views smaller than the file, about its own size and larger.
        for (int width : {120, 240, 320, 400, 800}) {
            const auto bars = draw(width, 0, 0);
            QVERIFY2(bars.darkest < 0.2 && bars.brightest > 0.8, qPrintable(says(bars)));
            QVERIFY2(bars.darkest > kDark - 0.005 && bars.brightest < kBright + 0.005,
                     qPrintable(QStringLiteral("%1 wide: %2").arg(width).arg(says(bars))));
        }
        // Where the file's column 296 comes out: further from the middle, the
        // more degrees the file has across (YouTube's VR180 has 207).
        for (const float across : {150.0f, 180.0f, 207.479f}) {
            const double place = std::tan((296.0 / kEye - 0.5) * across * M_PI / 180) / std::tan(50 * M_PI / 180);
            const double bright = (1.0 / 3 - place) * 1.5;   // of the middle third
            const auto edge = draw(800, -1, 0, across);
            QVERIFY2(std::abs(edge.mean - (kDark + (kBright - kDark) * bright)) < 0.01, qPrintable(says(edge)));
        }
        QCOMPARE(alone.error(), GLenum(GL_NO_ERROR));
        qInfo("larger: %s; smaller: %s; a third: %s", qPrintable(says(larger)), qPrintable(says(smaller)),
              qPrintable(says(third)));
    }

    // The renderer's shader alone again, on cube maps: a scene of soft waves,
    // known in every direction, stored in each kind of cube. The view is that
    // scene wherever it looks, also where the cube's faces meet: no line, and
    // nothing turned, mirrored or moved, and none of the colour that runs
    // over a face's edge from its neighbour in the picture. What isn't of the
    // cube is black, the other eye and the two pixels that YouTube repeats
    // round each row of faces: none of that may be seen. In a view about as
    // fine as the file and in a coarser one, which averages. 0.5 s.
    //
    // How far off a place may be: little away from the faces' edges, more
    // near them, where the next face's pixels don't lie quite in line. The
    // worst seen with exact sines and cosines (Mesa's), and the worst that
    // the shader's can make it, each wrong either way by 1/8192, as Metal
    // lets a graphics chip's be, or by four times that (other pixels are then
    // the nearest past an edge; no chip here is known to be that far off):
    //                               exact     1/8192   1/2048   limit
    //   away from the edges        0.0019     0.0031   0.0066   0.006
    //   near them, plain cube      0.0062     0.0072   0.0102   0.012
    //   near them, even in angle   0.0088     0.0112   0.0139   0.021
    // A fifth of a pixel off everywhere gives 0.0138 and more away from the
    // edges, a seam 0.22 and more near them, and so does the colour that
    // runs over.
    void flatVrViewOfACubeHasNoSeams()
    {
        QFile file(vrshader::file());
        QVERIFY(file.open(QIODevice::ReadOnly));
        ShaderAlone alone;
        if (!alone.hasOpenGl())
            VP_SKIP("No OpenGL 3.2 on this machine");
        QVERIFY2(alone.compile(file.readAll()), qPrintable(alone.program().log()));

        using Way = std::array<double, 3>;   // right, up, ahead
        const auto scene = [](const Way &way) {   // a grey
            const double length = std::hypot(way[0], way[1], way[2]);
            const auto at = [&](int i) { return way[size_t(i)] / length; };
            return 0.5 + 0.1 * at(0) - 0.07 * at(1) + 0.2 * std::sin(14 * at(1) + 9 * at(0) - 5 * at(2) + 1);
        };
        // The colour that runs over from the face beside it in the picture,
        // where a video's colour was enlarged: as bright as grey is.
        constexpr double kRunOver[3] = {0.2, -0.2 * 0.2126 / 0.7152, 0};
        using vrview::Projection;
        using vrview::Stereo;
        for (const vrview::Layout &layout : {vrview::Layout{Projection::Cubemap, Stereo::Mono, 0},
                                             vrview::Layout{Projection::EquiAngularCubemap, Stereo::Mono, 0},
                                             vrview::Layout{Projection::EquiAngularCubemap, Stereo::TopBottom, 0},
                                             vrview::Layout{Projection::TurnedEquiAngularCubemap, Stereo::SideBySide, 0}}) {
            // Each face's directions, `a` to the right and `b` down from its
            // middle to its edges at 1, as its picture is stored.
            const bool plain = layout.projection == Projection::Cubemap;
            const bool turned = layout.projection == Projection::TurnedEquiAngularCubemap;
            const auto way = [plain](int face, double a, double b) {
                return plain ? std::array<Way, 6>{{{1, -b, -a}, {-1, -b, a}, {a, 1, b}, {a, -1, -b}, {a, -b, 1}, {-a, -b, -1}}}[size_t(face)]
                             : std::array<Way, 6>{{{-1, -b, a}, {a, -b, 1}, {1, -b, -a}, {-b, -1, -a}, {-b, a, -1}, {-b, 1, a}}}[size_t(face)];
            };
            const QSize eye(288, 192);   // upright
            const QSize one = turned ? eye.transposed() : eye;
            const QSize frame(one.width() * (layout.stereo == Stereo::SideBySide ? 2 : 1),
                              one.height() * (layout.stereo == Stereo::TopBottom ? 2 : 1));
            QList<float> pixels(frame.width() * frame.height() * 4, 0.0f);
            const double edge = plain ? 0 : 2, wide = (eye.width() - 2 * edge) / 3, high = eye.height() / 2 - 2 * edge;
            for (int y = 0; y < eye.height(); ++y) {
                for (int x = 0; x < eye.width(); ++x) {
                    const int row = y / (eye.height() / 2), column = int(std::floor((x + 0.5 - edge) / wide));
                    double a = (x + 0.5 - edge) / wide - column - 0.5, b = (y + 0.5 - edge - row * eye.height() / 2) / high - 0.5;
                    if (column < 0 || column > 2 || std::abs(b) > 0.5)
                        continue;
                    const double inside = std::min((0.5 - std::abs(a)) * wide, (0.5 - std::abs(b)) * high);
                    a = plain ? 2 * a : std::tan(a * M_PI / 2);
                    b = plain ? 2 * b : std::tan(b * M_PI / 2);
                    // A turned one's left is the frame's bottom.
                    const int at = 4 * (turned ? (one.height() - 1 - x) * frame.width() + y : y * frame.width() + x);
                    for (int colour = 0; colour < 3; ++colour)
                        pixels[at + colour] = float(scene(way(row * 3 + column, a, b)) + (inside < (plain ? 3 : 1) ? kRunOver[colour] : 0));
                }
            }

            // (113 x 63 has a pixel in the very middle, so one on a cube's corner.)
            for (const QSize &view : {QSize(113, 63), QSize(48, 27)}) {
                // Ahead, at an edge upright in the middle, at two of the cube's
                // corners, behind, and up and down where three edges are in view.
                for (const vrview::Look &look : {vrview::Look{0, 0}, vrview::Look{45, 0}, vrview::Look{-45, -35}, vrview::Look{135, 35},
                                                 vrview::Look{180, 0}, vrview::Look{30, 90}, vrview::Look{-60, -70}}) {
                    for (const QString &option : vrshader::options(layout, frame, look).split(QLatin1Char(','))) {
                        const QByteArray name = option.section(QLatin1Char('='), 0, 0).toLatin1();
                        const QString value = option.section(QLatin1Char('='), 1);
                        if (name == "vr_projection" || name == "vr_stereo")
                            alone.program().setUniformValue(name.constData(), value.toInt());
                        else
                            alone.program().setUniformValue(name.constData(), value.toFloat());
                    }
                    const QList<float> shown = alone.draw(pixels, frame, view);
                    const double yaw = qDegreesToRadians(look.yaw), pitch = qDegreesToRadians(look.pitch), side = std::tan(50 * M_PI / 180);
                    struct Worst {
                        double limit, off = 0;
                        QPoint at = {};
                    } away{0.006}, atEdges{plain ? 0.012 : 0.021};
                    for (int y = 0; y < view.height(); ++y) {
                        for (int x = 0; x < view.width(); ++x) {
                            const double right = ((x + 0.5) / view.width() * 2 - 1) * side;
                            const double above = (1 - (y + 0.5) / view.height() * 2) * side * vrview::kShapeH / vrview::kShapeW;
                            const double up = above * std::cos(pitch) + std::sin(pitch), ahead = std::cos(pitch) - above * std::sin(pitch);
                            const Way is{right * std::cos(yaw) + ahead * std::sin(yaw), up, ahead * std::cos(yaw) - right * std::sin(yaw)};
                            // The longest is its face's; at an edge the next is as long.
                            Way sizes{std::abs(is[0]), std::abs(is[1]), std::abs(is[2])};
                            std::sort(sizes.begin(), sizes.end());
                            Worst &here = sizes[1] < 0.7 * sizes[2] ? away : atEdges;
                            double &worst = here.off;
                            QPoint &where = here.at;
                            for (int colour = 0; colour < 3; ++colour) {
                                const double off = std::abs(shown[4 * (y * view.width() + x) + colour] - scene(is));
                                if (off > worst) {
                                    worst = off;
                                    where = {x, y};
                                }
                            }
                        }
                    }
                    for (const Worst &one : {away, atEdges}) {
                        QVERIFY2(one.off < one.limit, qPrintable(QStringLiteral("%1, %2 wide, %3: off by %4 at %5, %6, more than %7")
                            .arg(vrview::describe(layout)).arg(view.width()).arg(vrview::describe(look)).arg(one.off)
                            .arg(one.at.x()).arg(one.at.y()).arg(one.limit)));
                    }
                }
            }
        }
        QCOMPARE(alone.error(), GLenum(GL_NO_ERROR));
    }

    // The mouse on the flat view: a drag turns it, the picture going with
    // the hand, and never pauses, however long the button is held; a click
    // pauses and plays as ever, a slow one as it is let go. On the picture
    // as stored a drag is what it always was: a click.
    void aDragLooksRoundTheFlatVrView()
    {
        STEP(openWindow(false, true));
        STEP(play(QStringLiteral("vrmeta_hemi_sbs.mp4"), vrViewSize()));
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        QTRY_VERIFY(player->isVrViewOn());
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        if (keysactive::activate(m_window.get()) == keysactive::How::None)
            VP_SKIP("The window can't be made active here, so a click only brings it forward");
        QTest::qWait(500);   // past the click that brings a window forward
        auto *picture = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(picture);
        const int clickWait = QApplication::doubleClickInterval() + 300;
        const QPoint middle = picture->rect().center();
        const int step = picture->width() / 10;
        // To the window, as the system says them: Qt finds the widget.
        QWindow *window = m_window->windowHandle();
        const auto inWindow = [&](const QPoint &at) { return picture->mapTo(m_window.get(), at); };
        const auto press = [&](const QPoint &at) { QTest::mousePress(window, Qt::LeftButton, {}, inWindow(at)); };
        const auto move = [&](const QPoint &at) { QTest::mouseMove(window, inWindow(at)); };
        const auto release = [&](const QPoint &at) { QTest::mouseRelease(window, Qt::LeftButton, {}, inWindow(at)); };

        // Held for longer than a click waits, before the drag and in it.
        QVERIFY(!player->isPaused());
        press(middle);
        QTest::qWait(clickWait);
        QVERIFY2(!player->isPaused(), "paused while the button was held");
        for (int i = 1; i <= 100; ++i)   // as fast as a mouse can say it
            move(middle + QPoint(-step * i / 100, step * i / 200));
        const vrview::Look look = player->vrLook();
        QVERIFY2(look.yaw > 10 && look.yaw < 14 && look.pitch > 5 && look.pitch < 8, qPrintable(vrview::describe(look)));
        QTest::qWait(clickWait);
        release(middle + QPoint(-step, step / 2));
        QTest::qWait(clickWait);
        QVERIFY2(!player->isPaused(), "the drag paused the video");
        QVERIFY(player->vrLook() == look);
        // Moves with no button down turn nothing.
        move(middle);
        QVERIFY(player->vrLook() == look);

        // A quick click, by a hand that isn't quite still: pauses.
        press(middle);
        move(middle + QPoint(2, 1));
        release(middle + QPoint(2, 1));
        QTRY_VERIFY(player->isPaused());
        QVERIFY(player->vrLook() == look);
        // Paused, a drag turns it as well, and it stays paused.
        QTest::qWait(clickWait);
        press(middle);
        move(middle + QPoint(step, 0));
        release(middle + QPoint(step, 0));
        QVERIFY(player->vrLook().yaw < look.yaw - 10);
        QTest::qWait(clickWait);
        QVERIFY(player->isPaused());
        if (m_rendering) {
            // What is drawn is the last place the hand went.
            VrSceneMatch match;
            const bool drawn = QTest::qWaitFor([&] {
                const QImage shown = grabPicture();
                match = matchVrScene(shown.constBits(), shown.width(), shown.height(), shown.bytesPerLine(),
                                     player->vrLook());
                return match.difference < 8;
            }, 5000);
            QVERIFY2(drawn, qPrintable(QStringLiteral("off by %1").arg(match.difference)));
        }
        // A slow click plays as it is let go, once.
        press(middle);
        QTest::qWait(clickWait);
        QVERIFY(player->isPaused());
        release(middle);
        QTRY_VERIFY(!player->isPaused());
        QTest::qWait(clickWait);
        QVERIFY(!player->isPaused());

        // As stored: held, it pauses as every video does, and turns nothing.
        QVERIFY(player->setVrView(false));
        QTRY_COMPARE(player->videoSize(), QSize(1024, 512));
        press(middle);
        move(middle + QPoint(step, 0));
        QTRY_VERIFY(player->isPaused());
        release(middle + QPoint(step, 0));
        QTest::qWait(clickWait);
        QVERIFY(player->isPaused());
    }

    // A VR video that says so neither in its container nor in its name is
    // found by its pictures and shown flat (VrFinder.h); a 2:1 picture that
    // isn't two eyes' stays as stored.
    void unlabelledVrIsFoundByItsPictures_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<vrview::Layout>("layout");
        QTest::newRow("VR180") << "vrmeta_hemi_sbs.mp4"
                               << vrview::Layout{vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0};
        QTest::newRow("a lens's") << "vrname_lens_MKX200.mp4"
                                  << vrview::Layout{vrview::Projection::Fisheye, vrview::Stereo::SideBySide, 190};
        // Said to be a mesh, which the flat view can't show: left as stored.
        QTest::newRow("a mesh") << "vrmeta_hemi_sbs.mp4" << vrview::Layout();
        QTest::newRow("one wide picture") << "vrname_walk_360.mp4" << vrview::Layout();
    }
    void unlabelledVrIsFoundByItsPictures()
    {
        QFETCH(QString, file);
        QFETCH(vrview::Layout, layout);
        // The clip under a plain name, its VR boxes made ones that say nothing.
        QTemporaryDir dir;
        QFile clip(data(file));
        QVERIFY(clip.open(QIODevice::ReadOnly));
        QByteArray bytes = clip.readAll();
        const bool mesh = QByteArray(QTest::currentDataTag()) == "a mesh";
        if (mesh)
            bytes.replace("equi", "mshp");
        else
            bytes.replace("sv3d", "free").replace("st3d", "free");
        const QString plain = dir.filePath(QStringLiteral("plain.mp4"));
        QFile copy(plain);
        QVERIFY(copy.open(QIODevice::WriteOnly) && copy.write(bytes) == bytes.size());
        copy.close();

        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        QVERIFY(finder);
        finder->setLeastHeight(512);   // the clips are small
        MpvPlayer *player = m_window->player();
        if (!layout.isVr() && !mesh)   // seen to the end, not cut short
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral(
                                                "its pictures show no two eyes .* ms, (sure|all looked at)\\)$")));
        m_window->openFiles({plain});
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), QSize(1024, 512), 10000);
        if (!layout.isVr()) {
            if (mesh) {
                QTest::qWait(3000);
            } else {
                // However long the look takes on this machine.
                QTRY_VERIFY(player->isVideoSizeSettled());
                QVERIFY(QTest::qWaitFor([&] { return !finder->isLooking(); }, VrFinder::kLongestMs));
            }
            QVERIFY(!player->isVrViewOn());
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);
        QVERIFY2(player->vrLayout() == layout, qPrintable(vrview::describe(player->vrLayout())));
        QTRY_COMPARE(player->videoSize(), vrshader::viewSize(layout, QSize(1024, 512)));
        player->stop();   // so the copy can go
    }

    // V on a file that says nothing and wasn't looked at as it opened (a
    // small one): its pictures are looked at then, and it comes on as they
    // are stored (VrFinder::flatView()). V again before that: it stays off.
    // The look has 3 s in the app, and so has Fit's wait for the view's size
    // after it. A slow machine can need longer for these small pictures: here
    // both have all the time they need, so what is shown is what the look
    // saw. In the last row V doesn't wait, and the file is shown as its
    // shape alone says: 2:1 as VR180, also one that is a whole sphere. What
    // the look sees then puts that right.
    void vLooksAtAFileNotLookedAtYet_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<vrview::Layout>("layout");
        QTest::addColumn<bool>("inTime");
        using vrview::Projection, vrview::Stereo;
        const vrview::Layout vr180{Projection::HalfEquirect, Stereo::SideBySide, 0};
        QTest::newRow("one whole sphere") << "vrname_walk_360.mp4" << vrview::Layout{Projection::Equirect, Stereo::Mono, 0} << true;
        QTest::newRow("VR180") << "vrmeta_hemi_sbs.mp4" << vr180 << true;
        QTest::newRow("one eye's VR180") << "square.y4m" << vrview::Layout{Projection::HalfEquirect, Stereo::Mono, 0} << true;
        // 16:9 and named 360, but not which: the name alone says YouTube's
        // cube map for one eye (a film of two eyes is stored turned).
        QTest::newRow("a 360 in 16:9, a sphere") << "Title 360 [round].y4m"
                                                 << vrview::Layout{Projection::Equirect, Stereo::Mono, 0} << true;
        QTest::newRow("a 360 in 16:9, two eyes") << "Title 360 [twice].y4m"
                                                 << vrview::Layout{Projection::TurnedEquiAngularCubemap, Stereo::SideBySide, 0} << true;
        QTest::newRow("one whole sphere, out of time") << "vrname_walk_360.mp4" << vrview::Layout{Projection::Equirect, Stereo::Mono, 0} << false;
    }
    void vLooksAtAFileNotLookedAtYet()
    {
        QFETCH(QString, file);
        QFETCH(vrview::Layout, layout);
        QFETCH(bool, inTime);
        QTemporaryDir dir;
        const bool wide = file.startsWith(QLatin1String("Title"));
        const QString path = dir.filePath(wide ? file : file.endsWith(QLatin1String(".y4m")) ? "plain.y4m" : "plain.mp4");
        QFile copy(path);
        QVERIFY(copy.open(QIODevice::WriteOnly));
        if (wide) {
            // Shades in squares, going on round its edges, or the same in
            // both halves.
            const int across = file.contains(QLatin1String("round")) ? 640 : 320;
            copy.write("YUV4MPEG2 W640 H360 F1:1 Ip A1:1 C420jpeg\n");
            QByteArray luma(640 * 360, '\0');
            for (int y = 0; y < 360; ++y) {
                for (int x = 0; x < 640; ++x) {
                    const int column = (x + 20) % across / 40;
                    luma[y * 640 + x] = char(40 + (column * 7 + (y / 40) * 3 + column * (y / 40)) % 5 * 40);
                }
            }
            for (int frame = 0; frame < 5; ++frame)
                copy.write("FRAME\n" + luma + QByteArray(2 * 320 * 180, '\x80'));
        } else if (file.endsWith(QLatin1String(".y4m"))) {
            // Shades in squares, the lower half's others than the upper's.
            copy.write("YUV4MPEG2 W512 H512 F1:1 Ip A1:1 C420jpeg\n");
            QByteArray luma(512 * 512, '\0');
            for (int y = 0; y < 512; ++y) {
                for (int x = 0; x < 512; ++x)
                    luma[y * 512 + x] = char(40 + ((x / 40) * 7 + (y / 40) * 3 + (x / 40) * (y / 40)) % 5 * 40);
            }
            for (int frame = 0; frame < 5; ++frame)
                copy.write("FRAME\n" + luma + QByteArray(2 * 256 * 256, '\x80'));
        } else {
            QFile clip(data(file));
            QVERIFY(clip.open(QIODevice::ReadOnly));
            copy.write(clip.readAll().replace("sv3d", "free").replace("st3d", "free"));
        }
        copy.close();

        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        MpvPlayer *player = m_window->player();
        QAction *item = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Flat VR View"))
                item = a;
        }
        QVERIFY(finder && item);
        QCOMPARE(finder->longestAsked(), 3000);   // the app's
        constexpr int kAllItNeedsMs = 60000;
        finder->setLongestAsked(inTime ? kAllItNeedsMs : 1);
        auto *sizeWait = m_window->findChild<QTimer *>(QStringLiteral("VrSizeWait"));
        QVERIFY(sizeWait);
        // What decided: the pictures, or the clock. (A VR180 comes on either way.)
        if (!inTime)
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("\\(V: not said; .* ms, it took too long\\)$")));
        QTest::ignoreMessage(QtInfoMsg, QRegularExpression(
            QStringLiteral("\\(V: %1; .* ms, (sure|all looked at)\\)$")
                .arg(layout.projection == vrview::Projection::TurnedEquiAngularCubemap ? QStringLiteral("VR180 side by side")   // its pictures'
                                                                                       : vrview::describe(layout))));
        vrview::Layout first;   // as V's answer showed it
        connect(finder, &VrFinder::answered, this, [&] { first = player->vrLayout(); });
        m_window->openFiles({path});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == path, 10000);
        QTRY_VERIFY(item->isEnabled());
        QVERIFY(!finder->isLooking());
        item->trigger();   // V, and again before it came on
        QVERIFY(finder->isAsked() && !item->isChecked());
        item->trigger();
        QVERIFY(!finder->isAsked() && !finder->isLooking() && !item->isChecked());
        const QSize stored = player->videoSize();
        // A new size ends Fit's wait for the view, however slow the machine.
        // Where mpv's renderer draws the view, a 16:9 file's is as large as
        // its frames: then no size comes, and the app's own time ends it.
        const QSize view = vrshader::viewSize(layout, stored);
        QVERIFY(view != stored || (wide && vrshader::rendererHasIt()));
        if (view != stored)
            sizeWait->setInterval(kAllItNeedsMs);
        FitSpy fitted(m_window->sizer());
        item->trigger();
        m_window->fitWindowToVideo();   // Fit at once waits for the view, and fits that
        QVERIFY(QTest::qWaitFor([&] { return !finder->isLooking(); }, kAllItNeedsMs + 5000));
        QVERIFY(player->isVrViewOn());
        const vrview::Layout byShape{vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0};
        QVERIFY2(first == (inTime ? layout : byShape), qPrintable(vrview::describe(first)));
        VP_TRY_FITS(fitted, 1, kAllItNeedsMs + 5000);
        QCOMPARE(player->videoSize(), view);
        QVERIFY(sizing::mpvFillsFramebuffer(player->videoSize(), m_window->sizer()->lastFit().framebuffer,
                                            player->videoSourceHeight()));
        QVERIFY2(player->vrLayout() == layout, qPrintable(vrview::describe(player->vrLayout())));
        QVERIFY(item->isChecked());
        item->trigger();   // off at once, and on at once
        QVERIFY(!player->isVrViewOn() && !item->isChecked());
        item->trigger();
        QVERIFY(player->isVrViewOn() && player->vrLayout() == layout);
        player->stop();   // so the copy can go
    }

    // On a slow computer the look at a large film's pictures takes longer
    // than V waits for it: V shows a guess then (a whole sphere as VR180),
    // the look goes on, and the view is put right by itself once the
    // pictures have said how the film is stored. Only as V left it: a view
    // turned since, or taken off, stays so, and is right the next time it
    // comes on. The look ends with the film, and with Next; a film gone back
    // to is put right then. Here V waits for no time at all.
    void aViewShownByAGuessIsPutRightOnceThePicturesSay()
    {
        const vrview::Layout guess{vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0};
        const vrview::Layout right{vrview::Projection::Equirect, vrview::Stereo::Mono, 0};
        QTemporaryDir dir;
        const auto film = [&dir](const char *name) { return dir.filePath(QLatin1String(name)); };
        const QStringList spheres{film("left.mp4"), film("turned.mp4"), film("off.mp4"), film("next.mp4"), film("ended.mp4")};
        for (const QString &path : spheres)
            QVERIFY(QFile::copy(data("vrname_walk_360.mp4"), path));
        const QString plain = film("plain.y4m"), ordinary = data("h264_640x360.mp4");   // plain: grey, says nothing
        QFile raw(plain);
        QVERIFY(raw.open(QIODevice::WriteOnly));
        raw.write("YUV4MPEG2 W1024 H512 F1:1 Ip A1:1 C420jpeg\n");
        for (int frame = 0; frame < 3; ++frame)
            raw.write("FRAME\n" + QByteArray(1024 * 512 * 3 / 2, '\x80'));
        raw.close();

        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        QVERIFY(finder);
        finder->setLongestAsked(1);
        MpvPlayer *player = m_window->player();
        // What the person does right after V has shown the guess, before the
        // look can say more (it does through the event loop).
        std::function<void()> then;
        bool answered = false, guessed = false;
        connect(finder, &VrFinder::answered, this, [&] {
            answered = true;
            guessed = player->vrLayout() == guess && finder->isLooking();
            if (then)
                then();
        });
        QSignalSpy decided(finder, &VrFinder::decided);
        const auto open = [&](const QString &path) {
            m_window->playRow(int(m_window->playlist()->files().indexOf(path)));
            return QTest::qWaitFor([&] { return player->currentFile() == path && player->isVideoSizeSettled(); }, 10000);
        };
        const auto guessedAfterV = [&](const std::function<void()> &next) {
            then = next;
            answered = guessed = false;
            m_window->toggleVrView();
            return QTest::qWaitFor([&] { return answered; }, 10000) && guessed;
        };
        // (However long the look takes on this machine.)
        const auto lookEnds = [&] { return QTest::qWaitFor([&] { return !finder->isLooking(); }, VrFinder::kLongestMs); };
        const auto offAndOn = [&] {
            m_window->toggleVrView();
            const bool off = !player->isVrViewOn();
            m_window->toggleVrView();
            return off;
        };
        m_window->openFiles(spheres + QStringList{plain, ordinary});
        QTRY_COMPARE(m_window->playlist()->count(), 7);

        QVERIFY(open(spheres[0]));
        const QRect window = m_window->geometry();
        QVERIFY(guessedAfterV({}));
        QVERIFY(lookEnds());
        QVERIFY2(player->vrLayout() == right, qPrintable(vrview::describe(player->vrLayout())));
        QVERIFY2(m_window->controls()->message().contains(vrview::describe(right)), qPrintable(m_window->controls()->message()));
        QCOMPARE(decided.count(), 1);
        QTRY_COMPARE(player->videoSize(), vrshader::viewSize(right, QSize(1024, 512)));
        QCOMPARE(m_window->geometry(), window);
        // mpv has it too, in the other's place.
        vrview::Layout mpvs;
        const auto readBack = [&](const vrview::Layout &layout) {
            if (layout.isVr())
                mpvs = layout;
        };
        QObject reading;
        const auto asMpvHasIt = [&] {
            player->readMpvProperty(QStringLiteral("glsl-shader-opts"), &reading,
                                    [&](const QVariant &v) { readBack(vrshader::layoutOf(v.toMap())); });
            player->readMpvProperty(QStringLiteral("vf"), &reading,
                                    [&](const QVariant &v) { readBack(vrview::layoutOfFilters(v.toList())); });
            return mpvs;
        };
        QTRY_VERIFY2(asMpvHasIt() == right, qPrintable(vrview::describe(mpvs)));
        QVERIFY(offAndOn() && player->vrLayout() == right);

        QVERIFY(open(spheres[1]));
        QVERIFY(guessedAfterV([&] { m_window->turnVrView(vrview::kTurnDegrees, 0); }));
        QVERIFY(lookEnds());
        QCOMPARE(decided.count(), 2);
        QVERIFY(player->vrLayout() == guess);
        QCOMPARE(player->vrLook().yaw, vrview::kTurnDegrees);
        QVERIFY(offAndOn() && player->vrLayout() == right);

        QVERIFY(open(spheres[2]));
        QVERIFY(guessedAfterV([&] { m_window->toggleVrView(); }));
        QVERIFY(lookEnds());
        QCOMPARE(decided.count(), 3);
        QVERIFY(!player->isVrViewOn());
        m_window->toggleVrView();
        QVERIFY(player->vrLayout() == right);

        QVERIFY(open(spheres[3]));
        bool stopped = false;
        QVERIFY(guessedAfterV([&] {
            m_window->playRow(int(m_window->playlist()->files().indexOf(ordinary)));
            stopped = !finder->isLooking();
        }));
        QVERIFY(stopped);
        QTRY_VERIFY_WITH_TIMEOUT(player->currentFile() == ordinary && player->isVideoSizeSettled(), 10000);
        QVERIFY(!player->isVrViewOn());
        QCOMPARE(decided.count(), 3);
        QVERIFY(open(spheres[3]));
        QTRY_VERIFY_WITH_TIMEOUT(player->vrLayout() == right, VrFinder::kLongestMs);
        QCOMPARE(decided.count(), 4);

        QVERIFY(open(spheres[4]));
        QVERIFY(guessedAfterV([&] {
            emit player->endOfFile(MpvPlayer::EndReason::Stop, spheres[4]);   // the window goes on to no other film
            stopped = !finder->isLooking();
        }));
        QVERIFY(stopped && player->vrLayout() == guess);
        // Looked at again; and again, if it couldn't be opened then.
        const QString away = film("away.mp4");
        QVERIFY(QFile::rename(spheres[4], away));
        QVERIFY(offAndOn() && player->vrLayout() == guess && finder->isLooking());
        QVERIFY(lookEnds());
        QVERIFY(QFile::rename(away, spheres[4]));
        QCOMPARE(decided.count(), 4);
        QVERIFY(offAndOn() && player->vrLayout() == guess && finder->isLooking());
        m_window->turnVrView(vrview::kTurnDegrees, 0);
        QVERIFY(lookEnds());
        QCOMPARE(decided.count(), 5);
        QVERIFY(player->vrLayout() == guess);

        // Gone before V could be answered: no more looking.
        QVERIFY(open(plain));
        then = {};
        answered = false;
        m_window->toggleVrView();
        player->stop();
        for (int i = 0; i < 1000 && !player->isIdle(); ++i) {
            QTest::qSleep(5);
            QCoreApplication::sendPostedEvents(player);   // the look hears nothing yet
        }
        QVERIFY(player->isIdle() && finder->isLooking() && !answered);
        QTRY_VERIFY(answered);
        QVERIFY(!finder->isLooking());

        // Nothing to tell it by: the guess stands. (What the last film was
        // to be put right to is not for this one.)
        QVERIFY(open(plain));
        QVERIFY(guessedAfterV({}));
        QVERIFY(lookEnds());
        QCOMPARE(decided.count(), 5);
        QVERIFY(player->vrLayout() == guess);

        // One put right opens so again.
        QVERIFY(open(spheres[4]));
        QTRY_VERIFY2(player->vrLayout() == right, qPrintable(vrview::describe(player->vrLayout())));
        QCOMPARE(decided.count(), 5);
        player->stop();   // so the copies can go
    }

    // A view put right can be of another size. The window keeps its own,
    // unless Fit gave it that for the view and it was left so: then it fits
    // the new one.
    void aViewPutRightKeepsTheWindowOrItsFit()
    {
        const QSize frame(1024, 512);
        const vrview::Layout first{vrview::Projection::Equirect, vrview::Stereo::Mono, 0};
        const vrview::Layout lens{vrview::Projection::Fisheye, vrview::Stereo::SideBySide, 190};
        vrview::Layout other{vrview::Projection::Fisheye, vrview::Stereo::SideBySide, 200};
        STEP(openWindow(false, true));
        STEP(play(QStringLiteral("vrname_walk_360.mp4"), frame));
        MpvPlayer *player = m_window->player();
        auto *finder = m_window->findChild<VrFinder *>();
        auto *sizeWait = m_window->findChild<QTimer *>(QStringLiteral("VrSizeWait"));
        QVERIFY(finder && sizeWait);
        const auto shows = [&](const vrview::Layout &layout) {
            return QTest::qWaitFor([&] {
                return player->vrLayout() == layout && player->videoSize() == vrshader::viewSize(layout, frame) && !sizeWait->isActive();
            }, 10000);
        };
        m_window->toggleVrView();
        QVERIFY(QTest::qWaitFor([&] { return player->isVrViewOn(); }, 10000));
        QVERIFY(shows(first));
        const QRect window = m_window->geometry();
        emit finder->decided(lens, frame);
        QVERIFY(shows(lens));
        QCOMPARE(m_window->geometry(), window);
        // Nothing cuts it, or cut the one before to its size meanwhile.
        QObject reading;
        QVariant crop;
        player->readMpvProperty(QStringLiteral("video-crop"), &reading, [&](const QVariant &value) { crop = value; });
        QTRY_VERIFY(crop.isValid());
        QCOMPARE(crop.toString(), QString());

        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const auto fills = [&](const vrview::Layout &layout) {
            return sizing::mpvFillsFramebuffer(vrshader::viewSize(layout, frame), m_window->sizer()->lastFit().framebuffer,
                                               player->videoSourceHeight());
        };
        // (All of one size where mpv's renderer draws them: nothing to fit.)
        const bool sameSize = vrshader::viewSize(lens, frame) == vrshader::viewSize(first, frame);
        while (!sameSize && fills(other) && other.fov < 230)   // which do depends on the screen
            ++other.fov;
        QVERIFY(fills(lens) && fills(other) == sameSize);
        emit finder->decided(other, frame);
        QVERIFY(shows(other));
        VP_TRY_FITS(fitted, sameSize ? 1 : 2, fitwait::kButtonMs);
        QVERIFY(fills(other));
    }

    // What the viewer chose with V for a file stands when it opens again
    // while the player runs: shown as stored after V turned its flat view
    // off, whether its container or its pictures turned that on; flat after
    // V turned it on.
    void theViewersChoiceStandsWhenTheFileOpensAgain_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("plain");   // under a plain name, its VR boxes made ones that say nothing
        QTest::addColumn<bool>("openedFlat");
        QTest::newRow("said by its container, turned off") << "vrmeta_hemi_sbs.mp4" << false << true;
        QTest::newRow("found by its pictures, turned off") << "vrmeta_hemi_sbs.mp4" << true << true;
        QTest::newRow("one wide picture, turned on") << "vrname_walk_360.mp4" << true << false;
        // A kind of file whose boxes the player doesn't read as it opens.
        QTest::newRow("raw frames, turned on") << "plain.y4m" << true << false;
    }
    void theViewersChoiceStandsWhenTheFileOpensAgain()
    {
        QFETCH(QString, file);
        QFETCH(bool, plain);
        QFETCH(bool, openedFlat);
        QTemporaryDir dir;
        QString path = data(file);
        if (file.endsWith(QLatin1String(".y4m"))) {
            // Five frames of 1024x512: shades in squares that don't line
            // up with the look's blocks, unlike in each half.
            path = dir.filePath(file);
            QFile raw(path);
            QVERIFY(raw.open(QIODevice::WriteOnly));
            raw.write("YUV4MPEG2 W1024 H512 F1:1 Ip A1:1 C420jpeg\n");
            QByteArray luma(1024 * 512, '\0');
            for (int y = 0; y < 512; ++y) {
                for (int x = 0; x < 1024; ++x)
                    luma[y * 1024 + x] = char(40 + ((x / 40) * 7 + (y / 40) * 3) % 5 * 40);
            }
            const QByteArray chroma(2 * 512 * 256, '\x80');
            for (int frame = 0; frame < 5; ++frame)
                raw.write("FRAME\n" + luma + chroma);
        } else if (plain) {
            QFile clip(path);
            QVERIFY(clip.open(QIODevice::ReadOnly));
            QByteArray bytes = clip.readAll();
            bytes.replace("sv3d", "free").replace("st3d", "free");
            path = dir.filePath(QStringLiteral("plain.mp4"));
            QFile copy(path);
            QVERIFY(copy.open(QIODevice::WriteOnly) && copy.write(bytes) == bytes.size());
        }

        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        QVERIFY(finder);
        finder->setLeastHeight(512);   // the clips are small
        MpvPlayer *player = m_window->player();
        QAction *item = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Flat VR View"))
                item = a;
        }
        QVERIFY(item);
        if (!openedFlat)
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("its pictures show no two eyes")));
        m_window->openFiles({path});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == path, 10000);
        if (openedFlat) {
            QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);
        } else {
            // The look at its pictures has ended, and found no two eyes.
            QTRY_VERIFY_WITH_TIMEOUT(!finder->isLooking(), 10000);
            QVERIFY(!player->isVrViewOn());
        }
        QTRY_VERIFY(item->isEnabled());
        item->trigger();   // V
        QCOMPARE(player->isVrViewOn(), !openedFlat);
        const vrview::Layout chosen = player->vrLayout();
        if (file == QLatin1String("vrname_walk_360.mp4"))   // one picture, not a VR180's two eyes
            QVERIFY2(chosen == (vrview::Layout{vrview::Projection::Equirect, vrview::Stereo::Mono, 0}),
                     qPrintable(vrview::describe(chosen)));
        const QSize shown = openedFlat ? QSize(1024, 512) : vrshader::viewSize(chosen, QSize(1024, 512));
        QTRY_COMPARE(player->videoSize(), shown);

        // Again, as from the playlist: a file of its own, as the next one is.
        // Never waiting for mpv, as its first picture settles (the size of
        // its frames is what mpv has reported: MpvPlayer::storedFrameSize()):
        // with each plain read of mpv made 2 s slow, the window never stops
        // that long.
        MpvPlayer::setReadDelayForTests(2000);
        auto quick = qScopeGuard([] { MpvPlayer::setReadDelayForTests(0); });
        QElapsedTimer sinceTick;
        qint64 longest = 0;
        QTimer tick;
        tick.setInterval(10);
        connect(&tick, &QTimer::timeout, this, [&] { longest = std::max(longest, sinceTick.restart()); });
        sinceTick.start();
        tick.start();
        const quint64 generation = player->fileGeneration();
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(player->fileGeneration() != generation && player->isVideoSizeSettled(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), shown, 10000);
        // The view opened with is read from mpv's filters as the file loads
        // (MpvPlayer::readVrView()): on a busy computer its answer can come
        // after the picture's size.
        QTRY_VERIFY2(player->vrLayout() == chosen, qPrintable(vrview::describe(player->vrLayout())));
        // Nothing turns it back: not the container's word as mpv sets it
        // up, nor a look at its pictures.
        QTest::qWait(1000);
        tick.stop();
        quick.dismiss();
        MpvPlayer::setReadDelayForTests(0);
        QVERIFY2(longest < 1500, qPrintable(QStringLiteral("the window waited %1 ms").arg(longest)));
        QVERIFY2(player->vrLayout() == chosen, qPrintable(vrview::describe(player->vrLayout())));
        QCOMPARE(player->videoSize(), shown);
        QCOMPARE(item->isChecked(), chosen.isVr());
        player->stop();   // so the copy can go
    }

    // V turned off a film that says itself what kind of VR it is, only inside
    // the file; then another film, and back. It opens as stored, as the viewer
    // left it, and V shows it as it says again, not as its pictures or its
    // shape would have it: until the player was closed, a whole sphere showed
    // its left half as a VR180. The clip's pictures are two eyes', so that a
    // guess is seen as one. And a file put in its place that says nothing, its
    // frames as large, is guessed at: not shown as the first one said.
    void aFilmThatSaysItsKindIsNotGuessedAtAfterItWasLeftAsStored()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("plain.mp4")), next = data("h264_640x360.mp4");
        QFile clip(data("vrmeta_hemi_sbs.mp4")), copy(path);
        QVERIFY(clip.open(QIODevice::ReadOnly) && copy.open(QIODevice::WriteOnly));
        QByteArray bytes = clip.readAll();
        // Its boxes made a whole sphere's, in one picture: no eyes, no bounds.
        const qsizetype eyes = bytes.indexOf("st3d"), ball = bytes.indexOf("equi");
        QVERIFY(eyes > 0 && ball > 0);
        bytes[eyes + 8] = 0;
        bytes.replace(ball + 8, 16, QByteArray(16, '\0'));
        QCOMPARE(copy.write(bytes), bytes.size());
        copy.close();
        const vrview::Layout says{vrview::Projection::Equirect, vrview::Stereo::Mono, 0};
        const vrview::Layout looks{vrview::Projection::HalfEquirect, vrview::Stereo::SideBySide, 0};

        STEP(openWindow(false, true));
        MpvPlayer *player = m_window->player();
        m_window->openFiles({path, next});
        const auto goTo = [&](const QString &file, const QSize &size) {
            m_window->playRow(int(m_window->playlist()->files().indexOf(file)));
            return QTest::qWaitFor([&] {
                return player->currentFile() == file && player->isVideoSizeSettled() && player->videoSize() == size;
            }, 10000);
        };
        QTRY_COMPARE(m_window->playlist()->count(), 2);
        const QSize stored(1024, 512), flat = vrshader::viewSize(says, stored);
        QVERIFY(goTo(path, flat));
        QTRY_VERIFY2(player->vrLayout() == says, qPrintable(vrview::describe(player->vrLayout())));
        // V, then the other film.
        const auto offAndAway = [&] {
            m_window->toggleVrView();
            return !player->isVrViewOn() && goTo(next, QSize(640, 360));
        };
        // Back, and V: the view it comes on in.
        const auto backAndOn = [&](vrview::Layout *shown) {
            if (!goTo(path, stored))
                return false;
            QTest::qWait(300);   // longer than an answer of mpv's takes
            if (player->isVrViewOn())
                return false;
            m_window->toggleVrView();
            const bool on = QTest::qWaitFor([&] { return player->isVrViewOn(); }, 10000);
            *shown = player->vrLayout();
            return on;
        };
        vrview::Layout shown;
        QVERIFY(offAndAway());
        QVERIFY(backAndOn(&shown));
        QVERIFY2(shown == says, qPrintable(vrview::describe(shown)));
        // And it opens so, now that this is the viewer's choice.
        QVERIFY(goTo(next, QSize(640, 360)));
        QVERIFY(goTo(path, flat));
        QTRY_VERIFY2(player->vrLayout() == says, qPrintable(vrview::describe(player->vrLayout())));

        // The file in its place: the same pictures, and nothing said of them.
        QVERIFY(offAndAway());
        bytes.replace("st3d", "free");
        bytes.replace("sv3d", "free");
        QVERIFY(copy.open(QIODevice::WriteOnly));
        QCOMPARE(copy.write(bytes), bytes.size());
        copy.close();
        QVERIFY(backAndOn(&shown));
        QVERIFY2(shown == looks, qPrintable(vrview::describe(shown)));
        player->stop();   // so the copy can go
    }

    // V pressed after the next film was asked for and before its picture
    // shows is for that film, and waits for it: its view is made from its
    // own frames, not in the last film's shape and size, which it kept (an
    // 8K film drawn at 820x460). Fit pressed then waits too, a second V
    // takes the first one back, and a film seen flat before is shown as
    // stored, as by a V a moment later.
    void vRightAfterNextIsForTheNextFilm()
    {
        QTemporaryDir dir;
        const auto film = [&dir](int i) { return dir.filePath(QStringLiteral("film%1.mp4").arg(i)); };
        for (int i = 0; i < 3; ++i)
            QVERIFY(QFile::copy(data("vrname_walk_360.mp4"), film(i)));
        const QString before = data("h264_640x360.mp4");
        STEP(openWindow(false, true));
        MpvPlayer *player = m_window->player();
        QAction *item = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Flat VR View"))
                item = a;
        }
        QVERIFY(item);
        m_window->openFiles({before, film(0), film(1), film(2)});
        const auto shows = [&](const QString &path, const QSize &size) {
            return QTest::qWaitFor([&] {
                return player->currentFile() == path && player->isVideoSizeSettled() && player->videoSize() == size;
            }, 10000);
        };
        const auto goTo = [&](const QString &path) { m_window->playRow(int(m_window->playlist()->files().indexOf(path))); };
        QTRY_COMPARE(m_window->playlist()->count(), 4);
        goTo(before);
        QVERIFY(shows(before, QSize(640, 360)));

        // As the film is asked for; mpv still plays the last one.
        goTo(film(0));
        QVERIFY(item->isEnabled());
        item->trigger();
        QVERIFY(!item->isChecked());
        QVERIFY(shows(film(0), vrViewSize()));
        QVERIFY(player->isVrViewOn());
        QVERIFY(item->isChecked());

        // As it has loaded, before its first picture, with Fit.
        FitSpy fitted(m_window->sizer());
        bool early = false;
        const auto loaded = connect(player, &MpvPlayer::fileLoaded, this, [&] {
            early = !player->isVideoSizeSettled() && !player->setVrView(true);
            item->trigger();
            m_window->fitWindowToVideo();
        });
        item->trigger();   // and V on the one before, seen flat: its wait for its new size still runs
        const auto *sizeWait = m_window->findChild<QTimer *>(QStringLiteral("VrSizeWait"));
        QVERIFY(sizeWait && sizeWait->isActive());
        goTo(film(1));
        QVERIFY(shows(film(1), vrViewSize()));
        disconnect(loaded);
        QVERIFY(early);
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && sizing::mpvFillsFramebuffer(vrViewSize(), fit.framebuffer, player->videoSourceHeight()));

        // Then on to another before that one shows: V was for it alone.
        goTo(film(2));
        item->trigger();
        goTo(film(1));
        QVERIFY(shows(film(1), vrViewSize()));
        QTest::qWait(300);   // longer than a V that waited for its picture takes
        QVERIFY(player->isVrViewOn());

        // Twice: as the film opens.
        goTo(film(2));
        item->trigger();
        item->trigger();
        QVERIFY(shows(film(2), QSize(1024, 512)));
        QVERIFY(!player->isVrViewOn());

        // Back to one seen flat.
        goTo(film(1));
        item->trigger();
        QVERIFY(shows(film(1), QSize(1024, 512)));
        QTRY_VERIFY(!player->isVrViewOn());
        QVERIFY(!item->isChecked());
        player->stop();   // so the copies can go
    }

    // V on a film whose pictures are still looked at for how it is stored
    // (VrFinder), then Next: the answer was for that film. It turned the
    // flat view on for the next one, an ordinary film, if it came before
    // that one had begun to load.
    void vStillLookingIsNotForTheNextFilm()
    {
        QTemporaryDir dir;
        const QString plain = dir.filePath(QStringLiteral("plain.mp4"));
        QFile copy(plain), clip(data("vrname_walk_360.mp4"));
        QVERIFY(copy.open(QIODevice::WriteOnly) && clip.open(QIODevice::ReadOnly));
        copy.write(clip.readAll().replace("sv3d", "free").replace("st3d", "free"));
        copy.close();
        const QString next = data("h264_640x360.mp4");
        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        MpvPlayer *player = m_window->player();
        QVERIFY(finder);
        m_window->openFiles({plain, next});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == plain, 10000);
        QTRY_VERIFY(!finder->isLooking());
        m_window->toggleVrView();
        QVERIFY(finder->isAsked());
        m_window->playRow(1);
        QVERIFY(!finder->isAsked());
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == next, 10000);
        QTest::qWait(1000);   // longer than a look takes
        QVERIFY(!player->isVrViewOn());
        QCOMPARE(player->videoSize(), QSize(640, 360));
        // Nor for an empty list, which says that it was cleared.
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == plain, 10000);
        QTRY_VERIFY(!finder->isLooking());
        m_window->toggleVrView();
        QVERIFY(finder->isAsked());
        m_window->clearPlaylist();
        QSignalSpy answered(finder, &VrFinder::answered);
        QVERIFY(answered.wait(10000));
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
    }

    // V's choice is for the file it was made for: another put in its place
    // under the same name while the player runs, with frames of another
    // size, opens as it says itself. An ordinary 16:9 film over a file the
    // viewer chose to see flat: shown as stored, not as a flat view
    // distorted out of it, in an MP4 (LocalStreams.cpp) and in raw frames
    // (VrFinder). And an ordinary 2:1 film over a file found by its pictures
    // that the viewer chose to see as stored: its own pictures are looked
    // at, not the last file's taken for its.
    void theViewersChoiceIsNotForAnotherFilePutInItsPlace_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("openedFlat");
        QTest::addColumn<QSize>("then");   // the frames of the file put in its place
        QTest::newRow("MP4 turned on, then a 16:9 film") << "clip.mp4" << false << QSize(640, 360);
        QTest::newRow("raw frames turned on, then a 16:9 film") << "clip.y4m" << false << QSize(640, 360);
        QTest::newRow("raw frames found VR, turned off, then a 2:1 film") << "clip.y4m" << true << QSize(1280, 640);
    }
    void theViewersChoiceIsNotForAnotherFilePutInItsPlace()
    {
        QFETCH(QString, name);
        QFETCH(bool, openedFlat);
        QFETCH(QSize, then);
        const bool raw = name.endsWith(QLatin1String(".y4m"));
        QTemporaryDir dir;
        const QString path = dir.filePath(name);
        // Five frames of raw video: cells of shades that don't repeat, the
        // same in each half as two eyes' (as a film of the same picture twice
        // side by side), or across the whole frame as a film's.
        const auto writeRaw = [&path](int width, int height, bool twoEyes) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly))
                return false;
            file.write(QStringLiteral("YUV4MPEG2 W%1 H%2 F1:1 Ip A1:1 C420jpeg\n").arg(width).arg(height).toLatin1());
            QByteArray luma(width * height, '\0');
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    quint32 h = quint32((y / 16) * 256 + (twoEyes ? x % (width / 2) : x) / 16);
                    h = (h ^ (h >> 16)) * 0x45d9f3bu;   // mixed, so no cell's shade follows another's
                    h = (h ^ (h >> 16)) * 0x45d9f3bu;
                    luma[y * width + x] = char(30 + (h ^ (h >> 16)) % 190);
                }
            }
            const QByteArray chroma(2 * (width / 2) * (height / 2), '\x80');
            for (int frame = 0; frame < 5; ++frame)
                file.write("FRAME\n" + luma + chroma);
            return true;
        };
        // Opened as stored: one wide picture, under a plain name, or a 2:1
        // film's. Opened flat: two eyes, found by its pictures.
        if (raw)
            QVERIFY(writeRaw(1024, 512, openedFlat));
        else
            QVERIFY(QFile::copy(data("vrname_walk_360.mp4"), path));

        STEP(openWindow(false, true));
        auto *finder = m_window->findChild<VrFinder *>();
        QVERIFY(finder);
        finder->setLeastHeight(512);   // the clips are small
        MpvPlayer *player = m_window->player();
        QAction *item = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Flat VR View"))
                item = a;
        }
        QVERIFY(item);
        if (!openedFlat)
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("its pictures show no two eyes")));
        m_window->openFiles({path});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->currentFile() == path, 10000);
        if (openedFlat) {
            QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(!finder->isLooking(), 10000);
            QVERIFY(!player->isVrViewOn());
        }
        QTRY_VERIFY(item->isEnabled());
        item->trigger();   // V
        QCOMPARE(player->isVrViewOn(), !openedFlat);
        QTRY_COMPARE(player->videoSize(), openedFlat ? QSize(1024, 512)
                                                     : vrshader::viewSize(player->vrLayout(), QSize(1024, 512)));

        // A film in its place, under the same name, once mpv has let go of
        // this one: Windows can keep the name of a file removed while open.
        player->stop();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 10000);
        QVERIFY(QFile::remove(path));
        if (raw)
            QVERIFY(writeRaw(then.width(), then.height(), false));
        else
            QVERIFY(QFile::copy(data("h264_640x360.mp4"), path));
        // 2:1: its own pictures are looked at.
        if (then.width() == 2 * then.height())
            QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("its pictures show no two eyes")));
        const quint64 generation = player->fileGeneration();
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(player->fileGeneration() != generation && player->isVideoSizeSettled(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), then, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!finder->isLooking(), 10000);
        QTest::qWait(1000);
        QVERIFY2(!player->isVrViewOn(), qPrintable(vrview::describe(player->vrLayout())));
        QCOMPARE(player->videoSize(), then);
        QVERIFY(!item->isChecked());
        player->stop();   // so the copy can go
    }

    // The scaling changed since the window was last closed (Windows' display
    // settings, a Mac's other screen mode): it comes back at the same
    // physical size and place, not a logical size that is now larger or
    // smaller. And what was saved stays until the user changes the window,
    // so a start at the old scaling gets it back exactly.
    void restoreAtAnotherScalingKeepsPhysicalSize()
    {
        QScreen *screen = QGuiApplication::primaryScreen();
        const qreal dpr = screen->devicePixelRatio();
        const qreal before = qFuzzyCompare(dpr, 1.0) ? 2.0 : 1.0;
        const QSize physical(900, 540);
        // Far enough down that the title bar clears a Mac's menu bar (37
        // points under a notch: 100 physical px at 2x put the window under
        // it, and macOS moved it down).
        const QPoint physicalOffset(120, 200);
        sizing::WindowPlacement saved;
        const QPoint origin = screen->geometry().topLeft();
        saved.geometry = QRect(origin + QPoint(qRound(physicalOffset.x() / before), qRound(physicalOffset.y() / before)),
                               QSize(qRound(physical.width() / before), qRound(physical.height() / before)));
        saved.screenName = screen->name();
        saved.scale = before;
        {
            QSettings settings;
            sizing::savePlacement(settings, saved);
        }

        STEP(openWindow());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QSize shown = sizing::framebufferSize(m_window->size(), dpr);
        const int slack = sizeStep() + 1;   // rounding, and a window manager's steps
        QVERIFY2(std::abs(shown.width() - physical.width()) <= slack
                     && std::abs(shown.height() - physical.height()) <= slack,
                 qPrintable(QStringLiteral("saved %1x%2 physical px at %3x, shown %4x%5 at %6x")
                                .arg(physical.width()).arg(physical.height()).arg(before)
                                .arg(shown.width()).arg(shown.height()).arg(dpr)));
        const QPoint offset = (m_window->geometry().topLeft() - origin) * dpr;
        QVERIFY2((offset - physicalOffset).manhattanLength() <= 2 * slack + 2,
                 qPrintable(QStringLiteral("placed %1,%2 physical px from the corner").arg(offset.x()).arg(offset.y())));

        // Nothing written over what was saved: it is still the size at the
        // old scaling.
        sizing::WindowPlacement now = sizing::loadPlacement(QSettings());
        QCOMPARE(now.geometry, saved.geometry);
        QCOMPARE(now.scale, before);

        // The user resizes it: from now on that size, at this scaling, is
        // the one remembered.
        STEP(setUserGeometry(QPoint(40, 60), QSize(700, 430)));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        now = sizing::loadPlacement(QSettings());
        QCOMPARE(now.geometry, m_window->normalGeometry());
        QCOMPARE(now.scale, dpr);
    }

    // With the playlist open, Fit sizes the picture's part of the window,
    // beside the panel, to the video: the whole picture shows, none of it
    // under the panel, with no bar. (Before, Fit sized the whole window to
    // the video and the panel covered about a sixth of a 16:9 picture.) The
    // panel has its full width at the fitted size, also when the window was
    // too narrow for it before; the window, panel included, stays on the
    // screen's free area, and is as large as that allows.
    void fitWithThePlaylistOpen_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("video");
        QTest::addColumn<QSize>("start");
        QTest::newRow("4K 16:9, larger than the screen") << "color_3840x2160.mp4" << QSize(3840, 2160) << kUserSize;
        QTest::newRow("2.39:1 film") << "color_1920x804.mp4" << QSize(1920, 804) << kUserSize;
        QTest::newRow("4:3 PAL DVD with wide pixels") << "color_720x576_43pixels.mp4" << QSize(768, 576) << kUserSize;
        QTest::newRow("portrait phone video") << "color_720x1280.mp4" << QSize(720, 1280) << kUserSize;
        QTest::newRow("tiny 16:9, enlarged") << "color_160x90.mp4" << QSize(160, 90) << kUserSize;
        QTest::newRow("16:9 from a narrow window, half of it panel")
            << "color_3840x2160.mp4" << QSize(3840, 2160) << QSize(420, 300);
        QTest::newRow("2.39:1 from a narrow window") << "color_1920x804.mp4" << QSize(1920, 804) << QSize(420, 300);
        QTest::newRow("4:3 from a narrow window") << "color_720x576_43pixels.mp4" << QSize(768, 576) << QSize(420, 300);
    }

    void fitWithThePlaylistOpen()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        QFETCH(QSize, start);
        // The sizer checks the video widget, beside the panel, against the
        // size Fit asked for: no warning that the window system made
        // another.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^Fit: the (window system|video area)")));
        STEP(openWindow());
        STEP(setUserGeometry(QPoint(40, 60), start));
        STEP(play(file, video));
        m_window->setPlaylistVisible(true);
        PlaylistPanel *panel = m_window->playlistPanel();
        QVERIFY(panel->isVisible());

        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QVERIFY(fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        if (QByteArray(QTest::currentDataTag()) == "2.39:1 film")
            QTest::qWait(WindowSizer::kSettleCheckMs + 200);   // once: the check after a Fit
        // openbox may nudge a window by a pixel: a second Fit puts it right
        // and changes nothing else.
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 2, fitwait::kButtonMs);
        QCOMPARE(m_window->sizer()->lastFit().geometry, fit.geometry);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);

        // The picture's part is the video area Fit made, and the panel takes
        // the rest: side by side, not on top. The panel has its full width,
        // or, beside a picture narrower than that (a tall video on a small
        // screen), is half the window, as wide as the picture.
        if (m_video->width() >= MainWindow::kPanelWidth)
            QCOMPARE(panel->width(), MainWindow::kPanelWidth);
        else
            QVERIFY2(panel->width() == m_video->width() || panel->width() == m_video->width() - 1,
                     qPrintable(QStringLiteral("panel %1 px beside a picture %2 px across")
                                    .arg(panel->width()).arg(m_video->width())));
        QCOMPARE(m_video->size(), fit.videoArea);
        QCOMPARE(m_video->width() + panel->width(), m_window->width());
        QVERIFY2(!m_video->geometry().intersects(panel->geometry()),
                 qPrintable(QStringLiteral("picture %1 under the panel %2")
                                .arg(describe(m_video->geometry()), describe(panel->geometry()))));
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        QVERIFY(sizing::mpvFillsFramebuffer(video, fb, m_window->player()->videoSourceHeight()));

        // On the screen, as large as it allows.
        const QRect available = m_window->screen()->availableGeometry();
        const QRect visible = visiblePart(m_window.get());
        QVERIFY2(available.contains(visible), qPrintable(QStringLiteral("window %1 not inside the free area %2")
                                                             .arg(describe(visible), describe(available))));
        const int slackW = available.width() - visible.width();
        const int slackH = available.height() - visible.height();
        QVERIFY2(std::min(slackW, slackH) <= sizing::fitSearchRange(m_window->devicePixelRatio()),
                 qPrintable(QStringLiteral("not as large as the screen allows: %1 px spare across, %2 down")
                                .arg(slackW).arg(slackH)));

        // And in the pixels mpv drew: no black row or column at any edge.
        checkNoBarsDrawn(video, fb);
        if (QTest::currentTestFailed())
            return;

        // Closing the panel leaves the window as it is (rule 1): the
        // picture gets the whole window again, with bars at its sides.
        const QRect fittedGeometry = m_window->geometry();
        m_window->setPlaylistVisible(false);
        QTest::qWait(100);
        QCOMPARE(m_window->geometry(), fittedGeometry);
        QCOMPARE(m_video->size(), m_window->size());

        // Fit with it closed is the plain Fit, as it was before the panel.
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 3, fitwait::kButtonMs);
        const sizing::FitResult closed = m_window->sizer()->lastFit();
        QVERIFY(closed.valid && closed.exact);
        QCOMPARE(m_window->sizer()->lastFitRequest().chrome, QMargins());
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), closed.geometry, 5000);
        QCOMPARE(m_video->size(), m_window->size());
        QCOMPARE(m_video->size(), closed.videoArea);
    }

    // A second after a Fit the sizer checks that the window system made the
    // video area Fit asked for, and says so in the log if not. The playlist
    // opened or closed in that second gives the picture another part of the
    // window by the person's hand: no mismatch to report. (Closed within the
    // second, it was reported as the window system's: "made the video area
    // 1599x731, not the 1299x731 asked for", when fitWithThePlaylistOpen's
    // look at a 4K picture took long enough on a busy CI machine.)
    void playlistToggledRightAfterAFitIsNoMismatch_data()
    {
        QTest::addColumn<bool>("openAtFit");
        QTest::newRow("closed right after a Fit beside it") << true;
        QTest::newRow("opened right after a Fit without it") << false;
    }

    void playlistToggledRightAfterAFitIsNoMismatch()
    {
        QFETCH(bool, openAtFit);
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^Fit: the (window system|video area)")));
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(QStringLiteral("color_1920x804.mp4"), QSize(1920, 804)));
        m_window->setPlaylistVisible(openAtFit);
        // The playlist changes as the Fit is made, with the video area at the
        // size Fit asked for: so always before the check, however busy the
        // computer. (Changed once the window had settled, it came too late to
        // prove anything in 4 of 45 runs beside a second test suite on 2
        // processors: 0.9-1.25 s after the Fit.)
        sizing::FitResult fit;
        QSize areaAtFit;
        STEP(fitAndAtOnce(fit, [&] {
            areaAtFit = m_video->size();
            m_window->setPlaylistVisible(!openAtFit);
        }));
        QCOMPARE(areaAtFit, fit.videoArea);
        // The window stays as Fit made it (rule 1); only the picture's part
        // of it changed.
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        const int panelWidth = openAtFit ? 0 : m_window->playlistPanel()->width();
        QTRY_COMPARE_WITH_TIMEOUT(m_video->width() + panelWidth, m_window->width(), 5000);
        QVERIFY(m_video->size() != fit.videoArea);
        STEP(waitForSettleCheck());
        QCOMPARE(m_window->geometry(), fit.geometry);
        QCOMPARE(m_video->width() + panelWidth, m_window->width());
    }

    // ... and a video area that is not what Fit asked for, with the playlist
    // as it was, is still said: here the window is made narrower right after
    // the Fit, as a window manager's resize steps or a screen's edge would.
    void anotherSizeRightAfterAFitIsSaid_data()
    {
        QTest::addColumn<bool>("panelOpen");
        QTest::newRow("with the playlist open") << true;
        QTest::newRow("without the playlist") << false;
    }

    void anotherSizeRightAfterAFitIsSaid()
    {
        QFETCH(bool, panelOpen);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(QStringLiteral("color_1920x804.mp4"), QSize(1920, 804)));
        m_window->setPlaylistVisible(panelOpen);
        // Made narrower as the Fit is made, so always before the check; and
        // the test waits for the check itself, not for a time (a busy
        // computer ran it after the test's fixed wait had ended: "Did not
        // receive message").
        sizing::FitResult fit;
        QSize areaAtFit;
        QSize other;
        QSize area;
        STEP(fitAndAtOnce(fit, [&] {
            const sizing::FitResult made = m_window->sizer()->lastFit();
            areaAtFit = m_video->size();
            other = made.geometry.size() - QSize(40, 0);
            area = made.videoArea - QSize(40, 0);
            QTest::ignoreMessage(QtWarningMsg,
                                 qPrintable(QStringLiteral("Fit: the window system made the video area %1x%2, not "
                                                           "the %3x%4 asked for")
                                                .arg(area.width()).arg(area.height())
                                                .arg(made.videoArea.width()).arg(made.videoArea.height())));
            m_window->resize(other);
        }));
        QCOMPARE(areaAtFit, fit.videoArea);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), other, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_video->size(), area, 2000);
        STEP(waitForSettleCheck());   // the warning, once
    }

    // ... nor is an Undo within that second (Ctrl+Z, the bar's Undo): the
    // window has the person's own size again, not one the window system
    // made instead of the Fit's. (It was said to be: "the window system made
    // the video area 820x380, not the 1600x670 asked for".) A Fit after the
    // Undo is checked as any other: another size right after it is said.
    void undoRightAfterAFitIsNoMismatch()
    {
        const QRegularExpression mismatch(QStringLiteral("^Fit: the window system made"));
        QTest::failOnWarning(mismatch);
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        STEP(play(QStringLiteral("color_1920x804.mp4"), QSize(1920, 804)));
        WindowSizer *sizer = m_window->sizer();
        // Undone as soon as it can be: the window has the Fit's geometry,
        // with the video area Fit asked for. So always before the check,
        // unless the window system took over a second to give that size.
        int checksAtUndo = -1;
        QObject scope;   // ends the connection with this function
        connect(sizer, &WindowSizer::canUndoFitChanged, &scope, [&](bool can) {
            if (!can || checksAtUndo >= 0)
                return;
            checksAtUndo = m_settleChecks->count();
            m_window->undoLast();
        });
        sizing::FitResult fit;
        STEP(fitAndAtOnce(fit, [] {}));
        QTRY_VERIFY_WITH_TIMEOUT(checksAtUndo >= 0, 5000);
        QCOMPARE(checksAtUndo, 0);   // the Undo came before the check
        QVERIFY(!sizer->canUndoFit());
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(m_video->size() != fit.videoArea, 5000);
        STEP(waitForSettleCheck());   // and no warning from it
        QCOMPARE(m_window->geometry(), own);

        // The next Fit, made narrower right after, is still said.
        QSize other;
        QSize area;
        STEP(fitAndAtOnce(fit, [&] {
            const sizing::FitResult made = sizer->lastFit();
            other = made.geometry.size() - QSize(40, 0);
            area = made.videoArea - QSize(40, 0);
            QTest::ignoreMessage(QtWarningMsg,
                                 qPrintable(QStringLiteral("Fit: the window system made the video area %1x%2, not "
                                                           "the %3x%4 asked for")
                                                .arg(area.width()).arg(area.height())
                                                .arg(made.videoArea.width()).arg(made.videoArea.height())));
            m_window->resize(other);
        }));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), other, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_video->size(), area, 2000);
        STEP(waitForSettleCheck());   // the warning, once
    }

    // The automatic Fit, turned on, with the playlist open: each video gets
    // the picture's part beside the panel in its shape, as the Fit button
    // gives it.
    void automaticFitWithThePlaylistOpen()
    {
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        STEP(setUserGeometry());
        m_window->setPlaylistVisible(true);
        PlaylistPanel *panel = m_window->playlistPanel();
        FitSpy fitted(m_window->sizer());
        // Where the window is before each Fit: on a screen 1366 wide, the
        // second Fit makes the first one's window wider in place, which
        // openbox under Wine answers in its own way (movedAcrossByHiddenBorders()).
        QRect before = m_window->geometry();
        STEP(playAlone("color_1920x804.mp4", {1920, 804}));
        STEP(checkFittedAutomatically(fitted, 1, {1920, 804}, before));
        QCOMPARE(m_video->width() + panel->width(), m_window->width());
        QVERIFY(!m_video->geometry().intersects(panel->geometry()));
        before = m_window->geometry();
        STEP(playAlone("color_3840x2160.mp4", {3840, 2160}));
        STEP(checkFittedAutomatically(fitted, 2, {3840, 2160}, before));
        QCOMPARE(m_video->width() + panel->width(), m_window->width());
        QVERIFY(!m_video->geometry().intersects(panel->geometry()));
        before = m_window->geometry();
        STEP(playAlone("color_720x576_43pixels.mp4", {768, 576}));
        STEP(checkFittedAutomatically(fitted, 3, {768, 576}, before));
        QCOMPARE(m_video->width() + panel->width(), m_window->width());
        QVERIFY(!m_video->geometry().intersects(panel->geometry()));
    }

    // Keep my size with the playlist open: a new file keeps the window, and
    // its picture keeps to the part beside the panel, scaled to fit there,
    // none of it under the panel.
    void keepSizeWithThePlaylistOpen()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        m_window->setPlaylistVisible(true);
        PlaylistPanel *panel = m_window->playlistPanel();
        const QRect before = m_window->geometry();
        QTRY_COMPARE(m_video->width(), m_window->width() - panel->width());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), before);
        QCOMPARE(m_video->geometry(), QRect(0, 0, m_window->width() - panel->width(), m_window->height()));
        QVERIFY(!m_video->geometry().intersects(panel->geometry()));
        if (!m_rendering)
            return;
        // The tall picture is centred in the part beside the panel: its
        // middle column has the picture's colour, not black.
        const QImage img = grabPicture();
        QVERIFY(!isBlack(img.pixel(img.width() / 2, img.height() / 2)));
    }

    // A very thin strip of video still gets a usable window, one the window
    // system accepts (Windows refuses windows narrower than its title bar's
    // buttons); the picture then has bars at the sides.
    void fitKeepsAUsableWindowForAStrip()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_40x3200.mp4", {40, 3200}));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QVERIFY(!fit.exact);
        QVERIFY(fit.videoArea.width() >= WindowSizer::kMinimumVideoArea.width());
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QTest::qWait(600);   // the window system leaves it that way
        QCOMPARE(m_window->geometry(), fit.geometry);
        QVERIFY(m_window->screen()->availableGeometry().contains(visiblePart(m_window.get())));
    }

    /// Empty if the real pointer can point at `global` in this window, else
    /// why not, for the pop-up's skip on a Mac. The pop-up opens when the
    /// pointer comes onto the volume button and closes when it is away
    /// (ControlBar reads QCursor::pos()), so only the real pointer tests it.
    /// On a Mac two things can stop it, neither of them the app's fault:
    /// - Qt's Cocoa support passes pointer moves on only while macOS has made
    ///   the program the active app (qnsview_mouse.mm: "if (!NSApp.active)
    ///   return;"); started from Terminal, macOS 14 and later leave Terminal
    ///   active (the keys' way round that is KeysActive.h; the pointer has
    ///   none).
    /// - QCursor::setPos posts a system event, which macOS drops unless
    ///   Terminal may control this computer (the guide says Don't Allow is
    ///   fine); the pointer then stays where it was.
    /// A person's own pointer has neither problem: their click makes the app
    /// active. So on a Mac this skips, saying why; elsewhere it goes on.
    static QByteArray whyThePointerCantPoint(const QPoint &global)
    {
        const auto there = [&] { return (QCursor::pos() - global).manhattanLength() <= 2; };
        const bool moved = QTest::qWaitFor(there, 1000);
        QByteArray why;
        if (QGuiApplication::applicationState() != Qt::ApplicationActive)
            why = "the system left the window inactive (on a Mac: Terminal stayed in front), and Qt passes pointer "
                  "moves only to the active app";
        else if (!moved)
            why = "the pointer can't be moved here (on a Mac: Terminal may not control this computer)";
        if (!why.isEmpty())
            why += "; Fit's checks passed, the volume pop-up was not tested by pointer";
        return why;
    }

    // The everyday walks: after Fit on a phone video the window is too
    // narrow for the volume slider (about 540 px here, 573 px on a 1080p
    // screen), so the volume could only be changed by keys, the wheel or
    // muting, just when Fit had done its job. The volume button stays, and
    // pointing at it with the real pointer opens the slider above it, inside
    // the window, where a click sets the player's volume. Fit's own rules
    // stay as they were: no bars, as large as the screen allows.
    void fitOnAPhoneVideoKeepsVolumeInReach()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        m_window->setVolumeLevel(100);
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QCOMPARE(m_video->size(), fit.videoArea);

        ControlBar *bar = m_window->controls();
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *slider = bar->findChild<QWidget *>(QStringLiteral("VolumeSlider"));
        QVERIFY(button && slider);
        m_window->showControls();
        QTRY_VERIFY(bar->isVisible());
        QTest::qWait(100);   // the bar laid out at the fitted width
        qInfo("Fitted phone video: window %d px wide, volume slider %s", m_window->width(),
              slider->isVisible() ? "shown" : "hidden");
        if (slider->isVisible())
            VP_SKIP("This screen is wide enough for the slider beside a fitted phone video");
        QVERIFY2(button->isVisible() && bar->rect().contains(button->geometry()), "no volume button after Fit");

        // The real pointer onto the volume button.
        QTest::mouseMove(button, QPoint(button->width() / 2, button->height() / 2));
        auto *popup = m_window->findChild<QWidget *>(QStringLiteral("VolumePopup"));
        auto *upright = m_window->findChild<QSlider *>(QStringLiteral("VolumePopupSlider"));
        QVERIFY2(popup && upright, "no volume pop-up");
        // On a Mac the rest can only be done where the real pointer reaches
        // the window; elsewhere it always does here.
        const QByteArray noPointer = whyThePointerCantPoint(button->mapToGlobal(button->rect().center()));
#ifdef Q_OS_MACOS
        if (!noPointer.isEmpty())
            VP_SKIP(noPointer.constData());
#endif
        QTRY_VERIFY2_WITH_TIMEOUT(popup->isVisible(), "pointing at the volume button opened nothing", 3000);
        const QRect inWindow(popup->mapTo(m_window.get(), QPoint(0, 0)), popup->size());
        QVERIFY2(m_window->rect().contains(inWindow), "the pop-up is cut off by the window's edge");
        QCOMPARE(upright->value(), 100);

        // Up into it, and a click a quarter of the way up: about 25 %.
        QTest::mouseMove(upright, QPoint(upright->width() / 2, upright->height() / 2));
        QTest::mouseClick(upright, Qt::LeftButton, {}, QPoint(upright->width() / 2, upright->height() * 3 / 4));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(m_window->player()->volume() - upright->value()) < 1
                                      && upright->value() >= 15 && upright->value() <= 35,
                                  qPrintable(QStringLiteral("slider %1, player %2")
                                                 .arg(upright->value()).arg(m_window->player()->volume())),
                                  5000);
        // The controls stay up while the pointer is on it.
        QTest::qWait(300);
        QVERIFY(m_window->controlsShown());
        // It stays open under the resting pointer, well past its close delay
        // (0.4 s, kPopupCloseMs in ControlBar.cpp).
        QTest::qWait(700);
        QVERIFY2(popup->isVisible(), "closed under the pointer");

        // A drag that strays out of it for a while: it stays open and the
        // handle stays held; let go out there, it closes and nothing is held.
        // The real pointer goes out first: it can't hold a button here, and
        // a move of it with the button up would end the drag (JumpSlider:
        // the release was lost). Its leaving arrives before the press does.
        const QPoint away(m_window->width() / 2, m_window->height() / 3);
        QCursor::setPos(m_window->mapToGlobal(away));
        QTRY_VERIFY_WITH_TIMEOUT(!upright->underMouse(), 3000);
        // Its close delay starts only now, however its timer first saw the
        // pointer away: under load it could look before the Leave came, and
        // closed at once (4 of 20 full runs on 4 cores, 12 Dec).
        QVERIFY2(popup->isVisible(), "closed the moment the pointer left, without its delay");
        QTest::mousePress(upright, Qt::LeftButton, {}, QPoint(upright->width() / 2, upright->height() / 2));
        QVERIFY2(popup->isVisible() && upright->isSliderDown(), "closed before the drag began");
        QTest::mouseMove(m_window.get(), away);        // the drag's move, with the button held
        QTest::qWait(700);
        QVERIFY2(popup->isVisible() && upright->isSliderDown(), "closed in the middle of a drag");
        QTest::mouseRelease(upright, Qt::LeftButton, {}, upright->mapFrom(m_window.get(), away));
        QVERIFY(!upright->isSliderDown());
        QTRY_VERIFY_WITH_TIMEOUT(!popup->isVisible(), 3000);

        // Back to the button and up into the pop-up with the real pointer:
        // the path from one to the other keeps it open.
        QTest::mouseMove(button, QPoint(button->width() / 2, button->height() / 2));
        QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible(), 3000);
        QTest::mouseMove(upright, QPoint(upright->width() / 2, upright->height() - 2));
        QTest::mouseMove(upright, QPoint(upright->width() / 2, upright->height() / 2));
        QTest::qWait(700);
        QVERIFY2(popup->isVisible(), "closed on the way from the button into it");

        // Away onto the picture: it closes.
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, m_window->height() / 3));
        QTRY_VERIFY_WITH_TIMEOUT(!popup->isVisible(), 3000);
        // Fit's window is untouched by it all.
        QCOMPARE(m_window->geometry(), fit.geometry);
        m_window->setVolumeLevel(100);
    }

    void fitKeyFitsToo()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_3840x2160.mp4", {3840, 2160}));
        // By the system, else on a Mac in Qt alone (KeysActive.h).
        if (keysactive::activate(m_window.get()) == keysactive::How::None)
            VP_SKIP("The window can't be made active here, so window shortcuts don't fire");
        FitSpy fitted(m_window->sizer());
        QTest::keyClick(m_window.get(), Qt::Key_W);   // Fit's key (F is fullscreen)
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), m_window->sizer()->lastFit().geometry, 5000);
    }

    void fitDoesNothingWithoutAPicture()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QVERIFY(!button->isEnabled());   // nothing loaded
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        m_window->sizer()->fit();
        QTest::qWait(100);
        QCOMPARE(m_window->geometry(), before);

        m_window->openFiles({data("tone.opus")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTest::qWait(800);   // past the moment a picture could still appear
        QVERIFY(!button->isEnabled());
        m_window->fitWindowToVideo();
        m_window->sizer()->fit();
        QTest::qWait(100);
        QCOMPARE(m_window->geometry(), before);
        QCOMPARE(fitted.count(), 0);
    }

    void fitFromFullScreen()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        const bool manager = hasWindowManager();
        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen());
        // Let a full-screen animation (macOS) finish; without a window
        // manager (Xvfb) the size doesn't change at all.
        const bool covers = manager
                            && QTest::qWaitFor([&] { return m_window->geometry() == m_window->screen()->geometry(); }, 3000);
        qInfo("Full screen covers the screen: %s", covers ? "yes" : "no (no window manager)");
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, !m_window->isFullScreen(), 5000);
        VP_TRY_FITS(fitted, 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY(!m_window->sizer()->fitPending());
    }

    // macOS un-zooms a maximised window at once, inside showNormal(), and Qt
    // reports that before the window's own state event. Fit from maximised
    // then must not wait for the time limit of an unconfirmed change: here
    // made 10 s, so only the early report can confirm the change in time.
    void fitFromMaximisedReportedAtOnce()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(enterState(false));
        QWindow *handle = m_window->windowHandle();
        QVERIFY(handle);
        WindowSizer *sizer = m_window->sizer();
        sizer->setStateChangeTimeoutForTests(10000);
        // As Qt's macOS code does: while QWindow::setWindowStates() runs,
        // tell the window it has reached the normal state.
        QObject scope;
        bool reported = false;
        connect(handle, &QWindow::windowStateChanged, &scope, [&](Qt::WindowState state) {
            if (reported || state != Qt::WindowNoState)
                return;
            reported = true;
            QWindowStateChangeEvent event(Qt::WindowMaximized);
            QCoreApplication::sendEvent(handle, &event);
        }, Qt::DirectConnection);
        FitSpy fitted(sizer);
        QElapsedTimer clock;
        clock.start();
        m_window->fitWindowToVideo();
        QVERIFY(reported);
        QVERIFY(!sizer->stateChangePending());
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        qInfo("Fitted %lld ms after Fit was pressed", static_cast<long long>(clock.elapsed()));
        const sizing::FitResult fit = sizer->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY(!m_window->isMaximized());
    }

    // After Fit from full screen or maximised, the program checks the size
    // once more WindowSizer::kVerifyDelayMs later, in case the system put its
    // own size back. A resize the user makes before that check is kept...
    void resizeRightAfterFitIsKept_data() { stateRows(); }
    void resizeRightAfterFitIsKept()
    {
        QFETCH(bool, fullScreen);
        // The resize must reach the window while the check still waits, or
        // there is nothing to test. It is asked for on the turn of the event
        // loop right after the Fit, and what decides is whether the check
        // was still waiting when the window got the new size, not how many
        // ms the wall clock says: on a busy machine the window system can
        // still be too slow for that once, so it gets another go. A resize
        // that was in time and not kept fails at once.
        constexpr int kTries = 3;
        for (int attempt = 1; attempt <= kTries; ++attempt) {
            bool inTime = false;
            STEP(resizeRightAfterFit(fullScreen, &inTime));
            if (inTime)
                return;
            qInfo("Try %d: the resize reached the window after the check; trying again", attempt);
            cleanup();
        }
        QFAIL("the resize never reached the window before the check after the Fit");
    }

    // ...while the normal size from before the Fit, put back late by the
    // system (a window manager restoring its own size, an animation ending),
    // is fitted again: the window still ends bar-free.
    void lateRestoreIsFittedAgain_data() { stateRows(); }
    void lateRestoreIsFittedAgain()
    {
        QFETCH(bool, fullScreen);
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect normalBefore = m_window->geometry();
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(enterState(fullScreen));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        // On a busy machine the window manager's own news of the old size
        // (openbox, leaving full screen or maximised) can reach Qt after the
        // Fit asked for its size, and for a moment the window reads as the
        // old size; the Fit's own size follows. Waited for here, but only
        // while the program's own check (kVerifyDelayMs) still waits, so
        // what is tested below is that check.
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, WindowSizer::kVerifyDelayMs - 100);
        QCOMPARE(fitted.count(), 1);

        m_window->setGeometry(normalBefore);   // as the system would, late
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), normalBefore.size(), WindowSizer::kVerifyDelayMs);
        VP_TRY_FITS(fitted, 2, WindowSizer::kVerifyDelayMs + 5000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        if (m_rendering) {
            QTRY_COMPARE_WITH_TIMEOUT(grabPicture().size(), fit.framebuffer, 3000);
            const EdgeBars e = blackEdges(grabPicture());
            QVERIFY2(e.total() == 0, qPrintable(describe(e)));
        }
    }

    // Audio with no picture: the window keeps its size, shows the file's name
    // in place of a picture, and Fit is off and does nothing if called.
    void audioOnlyKeepsTheWindowAndFitDoesNothing_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("mp3") << "tone.mp3";
        QTest::newRow("flac") << "tone.flac";
        QTest::newRow("m4a (AAC)") << "tone.m4a";
        QTest::newRow("opus") << "tone.opus";
    }

    void audioOnlyKeepsTheWindowAndFitDoesNothing()
    {
        QFETCH(QString, file);
        STEP(openWindow());
        STEP(setUserGeometry());
        // After a video, so a picture was there to lose.
        STEP(play("color_1920x804.mp4", {1920, 804}));
        const QRect before = m_window->geometry();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        FitSpy fitted(m_window->sizer());

        m_window->openFiles({data(file)});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), file, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->videoSize().isValid(), 5000);
        QTest::qWait(900);   // past the moment a picture could still appear
        QVERIFY(!m_window->player()->videoSize().isValid());
        QCOMPARE(m_window->geometry(), before);

        // In place of a picture: the file's name, across the video area
        // above the controls (which stay up when there is no picture).
        auto *placeholder = m_window->findChild<EmptyState *>();
        QVERIFY(placeholder);
        QTRY_VERIFY(placeholder->isVisible());
        QCOMPARE(placeholder->width(), m_video->width());
        QVERIFY(placeholder->height() > m_video->height() / 2);
        bool named = false;
        for (const QLabel *label : placeholder->findChildren<QLabel *>())
            named = named || (label->isVisible() && label->text().contains(file));
        QVERIFY2(named, "the placeholder names the file playing");

        QVERIFY(!button->isEnabled());
        m_window->fitWindowToVideo();
        m_window->sizer()->fit();
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), before);
        QCOMPARE(fitted.count(), 0);
        QVERIFY(!m_window->sizer()->fitPending());

        // A video after it: the picture is back, in the same window.
        STEP(play("color_720x1280.mp4", {720, 1280}));
        QVERIFY(!placeholder->isVisible());
        QCOMPARE(m_window->geometry(), before);
    }

    // Cover art is a picture of one frame: seeking or starting the song again
    // must not lose it (the audio screen would flash, Fit would turn off).
    void coverArtStaysThroughSeeksAndLoops()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("tone_cover.mp3", {300, 300}));
        const QRect before = m_window->geometry();
        auto *placeholder = m_window->findChild<EmptyState *>();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(placeholder && button);
        QSignalSpy sizes(m_window->player(), &MpvPlayer::videoSizeChanged);
        bool lost = false;
        QElapsedTimer watch;
        watch.start();
        int seeks = 0;
        // The song is 2 s and loops: watch it start again after the seeks
        // (the last one, at 0.9 s, goes to 0.2 s, so it loops at about 2.7 s),
        // and a moment more.
        double last = 0;
        qint64 lastSeekAt = 0;
        qint64 loopedAt = -1;
        while (watch.elapsed() < 6000 && (loopedAt < 0 || watch.elapsed() < loopedAt + 300)) {
            if (seeks < 3 && watch.elapsed() > 300 * (seeks + 1)) {
                m_window->player()->seek(seeks == 1 ? 1.5 : 0.2);
                ++seeks;
                lastSeekAt = watch.elapsed();
            }
            QTest::qWait(20);
            lost = lost || placeholder->isVisible() || !button->isEnabled();
            // Back to the start well after the last seek (which takes 1.8 s
            // to play out): the loop.
            const double position = m_window->player()->position();
            if (seeks == 3 && loopedAt < 0 && watch.elapsed() > lastSeekAt + 1200 && position < last - 1.0)
                loopedAt = watch.elapsed();
            last = position;
        }
        QVERIFY2(loopedAt > 0, "the song did not start again");
        QVERIFY2(!lost, "the audio screen showed, or Fit turned off, during a seek or loop");
        for (const QList<QVariant> &signal : sizes)
            QVERIFY2(signal.at(0).toSize().isValid(), "the cover's size was lost for a moment");
        QCOMPARE(m_window->geometry(), before);
    }

    // A stream whose picture changes size part-way (a TV recording, a
    // stream switching quality): the window keeps its size, the new picture
    // fills it with its own shape, and Fit fits the new shape.
    void resolutionChangeMidFile()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_640x360_then_480x360.ts", {640, 360}));
        const QRect before = m_window->geometry();
        QSignalSpy sizes(m_window->player(), &MpvPlayer::videoSizeChanged);
        // The change comes 2 s in: four times normal speed gets there sooner.
        m_window->player()->setMpvProperty(QStringLiteral("speed"), 4.0);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->videoSize(), QSize(480, 360), 10000);
        QTest::qWait(300);
        QCOMPARE(m_window->geometry(), before);
        for (const QList<QVariant> &signal : sizes) {
            // No moment without a picture (which would flash the audio screen).
            QVERIFY2(signal.at(0).toSize().isValid(), "the picture's size was lost during the change");
        }
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        if (m_rendering)
            STEP(checkPictureDrawnAt(sizing::mpvPictureRect({480, 360}, fb, 360), fb));

        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QVERIFY(sizing::mpvFillsFramebuffer({480, 360}, fit.framebuffer, 360));   // the new shape
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        if (m_rendering) {
            QImage img;
            EdgeBars bars;
            const bool clean = QTest::qWaitFor([&] {
                img = grabPicture();
                bars = blackEdges(img);
                return img.size() == fit.framebuffer && bars.total() == 0;
            }, 3000);
            QVERIFY2(clean, qPrintable(describe(bars)));
        }
    }

    // A playlist that mixes phone video (stored landscape, turned upright by
    // its metadata) with plain and non-square-pixel video. Each next file
    // keeps the window as it is, also right after a Fit (rule 1), and draws
    // its own shape in it; Fit then fits the shape that file is shown in, not
    // its stored size (rule 2): a portrait window for the phone video, a
    // landscape one for the next, and each time no bar.
    void playlistOfTurnedAndPlainVideo()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        struct Clip { const char *file; QSize video; bool portrait; };
        const Clip clips[] = {
            {"color_1280x720_rotated270.mp4", {720, 1280}, true},     // stored 1280x720
            {"color_1440x1080_anamorphic.mp4", {1920, 1080}, false},  // stored 1440x1080
            {"color_160x90_rotated90.mp4", {90, 160}, true},          // stored 160x90
            {"color_720x576_43pixels.mp4", {768, 576}, false},        // stored 720x576
        };
        QStringList files;
        for (const Clip &clip : clips)
            files << data(QLatin1String(clip.file));
        m_window->openFiles(files);
        // Slowed down, so the list doesn't move on by itself while the test
        // looks (the clips last 2 s); still playing, so the controls fade
        // for the scaled runs' look at the screen.
        m_window->player()->setMpvProperty(QStringLiteral("speed"), 0.05);
        QRect kept = m_window->geometry();
        bool first = true;
        for (const Clip &clip : clips) {
            if (!first)
                m_window->playNext();
            first = false;
            STEP(waitForPicture(QLatin1String(clip.file), clip.video));
            QTest::qWait(150);   // anything that would resize has had its chance
            QVERIFY2(m_window->geometry() == kept,
                     qPrintable(QStringLiteral("%1 changed the window from %2 to %3")
                                    .arg(QLatin1String(clip.file), describe(kept), describe(m_window->geometry()))));
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            if (m_rendering)
                STEP(checkPictureDrawnAt(
                    sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight()), fb));

            // Fits that fill the screen's height end at its bottom edge, where
            // openbox's frame, unseen under Wine, gets the window moved up.
            STEP(fitAndCheckNoBars(clip.video, 0, true));
            QVERIFY2((m_window->height() > m_window->width()) == clip.portrait,
                     qPrintable(QStringLiteral("%1: Fit made a %2x%3 window for a %4x%5 picture")
                                    .arg(QLatin1String(clip.file)).arg(m_window->width()).arg(m_window->height())
                                    .arg(clip.video.width()).arg(clip.video.height())));
            kept = m_window->geometry();
            // Rule 4: the fitted window is the remembered one (under Wine,
            // where the window manager moved it, once the move is saved).
            if (kept == m_window->sizer()->lastFit().geometry)
                QCOMPARE(sizing::loadPlacement(QSettings()).geometry, kept);
            else
                QTRY_COMPARE_WITH_TIMEOUT(sizing::loadPlacement(QSettings()).geometry, kept, 5000);
        }
    }

    // Fit pressed while the next file of the list is starting, before mpv
    // has said how large its picture is: until then the size known is the
    // last file's (and turned or non-square video has another shape than the
    // one before). The Fit must be for the new picture, with no bar, not for
    // the last one. Pressed with Next itself, and as the file has loaded.
    void fitAsTheNextFileStarts_data()
    {
        QTest::addColumn<QString>("first");
        QTest::addColumn<QSize>("firstVideo");
        QTest::addColumn<QString>("next");
        QTest::addColumn<QSize>("nextVideo");
        QTest::addColumn<bool>("atLoad");
        QTest::newRow("phone video, then film; Fit with Next")
            << "color_1280x720_rotated270.mp4" << QSize(720, 1280) << "color_1920x804.mp4" << QSize(1920, 804) << false;
        QTest::newRow("phone video, then film; Fit as it loads")
            << "color_1280x720_rotated270.mp4" << QSize(720, 1280) << "color_1920x804.mp4" << QSize(1920, 804) << true;
        // The same picture size and format twice: mpv reports no change at
        // all, and Fit must still come.
        QTest::newRow("two videos of the same size; Fit as it loads")
            << "clip_160x90.mp4" << QSize(160, 90) << "color_160x90.mp4" << QSize(160, 90) << true;
        QTest::newRow("HDV, then phone video; Fit as it loads")
            << "color_1440x1080_anamorphic.mp4" << QSize(1920, 1080) << "color_1280x720_rotated270.mp4"
            << QSize(720, 1280) << true;
    }

    void fitAsTheNextFileStarts()
    {
        QFETCH(QString, first);
        QFETCH(QSize, firstVideo);
        QFETCH(QString, next);
        QFETCH(QSize, nextVideo);
        QFETCH(bool, atLoad);
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->openFiles({data(first), data(next)});
        STEP(waitForPicture(first, firstVideo));
        m_window->player()->pause();
        FitSpy fitted(m_window->sizer());
        QObject context;
        QSize sizeWhenPressed;
        const auto pressFit = [&] {
            sizeWhenPressed = m_window->player()->videoSize();
            m_window->fitWindowToVideo();
        };
        if (atLoad) {
            connect(m_window->player(), &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
                if (QFileInfo(path).fileName() == next && !sizeWhenPressed.isValid())
                    pressFit();
            });
            m_window->playNext();
        } else {
            m_window->playNext();
            pressFit();
        }
        QTRY_VERIFY_WITH_TIMEOUT(sizeWhenPressed.isValid(), 10000);
        qInfo("Fit pressed while the size known was %dx%d", sizeWhenPressed.width(), sizeWhenPressed.height());
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        QCOMPARE(QFileInfo(m_window->player()->currentFile()).fileName(), next);
        QCOMPARE(m_window->player()->videoSize(), nextVideo);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QVERIFY2(sizing::mpvFillsFramebuffer(nextVideo, fit.framebuffer, m_window->player()->videoSourceHeight()),
                 qPrintable(QStringLiteral("fitted %1x%2, which a %3x%4 picture doesn't fill")
                                .arg(fit.framebuffer.width()).arg(fit.framebuffer.height())
                                .arg(nextVideo.width()).arg(nextVideo.height())));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        if (!m_rendering)
            return;
        QImage img;
        EdgeBars bars;
        const bool clean = QTest::qWaitFor([&] {
            img = grabPicture();
            bars = blackEdges(img);
            return img.size() == fb && bars.total() == 0;
        }, 3000);
        QVERIFY2(clean, qPrintable(describe(bars)));
        QTest::qWait(300);   // one Fit only: nothing resizes afterwards
        QCOMPARE(fitted.count(), 1);
        QCOMPARE(m_window->geometry(), fit.geometry);
    }

    // The same, when the next file is audio: the size known when Fit is
    // pressed is the last video's, but the new file has no picture, so Fit
    // does nothing and the window keeps its size.
    void fitAsAnAudioFileStartsDoesNothing()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();
        m_window->openFiles({data("color_1280x720_rotated270.mp4"), data("tone.opus")});
        STEP(waitForPicture("color_1280x720_rotated270.mp4", {720, 1280}));
        m_window->player()->pause();
        FitSpy fitted(m_window->sizer());
        QObject context;
        bool pressed = false;
        connect(m_window->player(), &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            if (QFileInfo(path).fileName() == QLatin1String("tone.opus") && !pressed) {
                pressed = true;
                QVERIFY(m_window->player()->videoSize().isValid());   // still the last video's
                m_window->fitWindowToVideo();
            }
        });
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(pressed, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isVideoSizeSettled(), 10000);
        QVERIFY(!m_window->player()->videoSize().isValid());
        QTest::qWait(300);
        QCOMPARE(fitted.count(), 0);
        QCOMPARE(m_window->geometry(), before);
    }

    // Fit pressed while the next file starts, then Next again before that
    // file's picture size is known: the Fit was for a file no longer
    // showing, and the file after it never resizes the window by itself.
    void fitThenNextAgainIsDropped()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();
        m_window->openFiles({data("color_1920x804.mp4"), data("color_1280x720_rotated270.mp4"),
                             data("color_1440x1080_anamorphic.mp4")});
        STEP(waitForPicture("color_1920x804.mp4", {1920, 804}));
        m_window->player()->pause();
        FitSpy fitted(m_window->sizer());
        m_window->playNext();
        m_window->fitWindowToVideo();   // waits: the size known is the film's
        QVERIFY(!m_window->player()->isVideoSizeSettled());
        m_window->playNext();           // before the phone video's size is known
        STEP(waitForPicture("color_1440x1080_anamorphic.mp4", {1920, 1080}));
        QTest::qWait(300);
        QCOMPARE(fitted.count(), 0);
        QCOMPARE(m_window->geometry(), before);
    }

    // Black bars burnt into the picture (docs/sizing.md, "Bars inside the
    // picture"; tests/data/make_bar_clips.py): Fit trims them and fits the
    // window to the picture itself, with no black edge and no darker line
    // where the bars were. A night scene, black at its top, is no bar: it
    // is fitted whole, as stored.
    // A karaoke folder ("MP3+G": each track its CD+G pictures and its song,
    // two files of one name; tests/data/make_karaoke.py): one row a track,
    // its pictures with the song as their sound. The pictures keep the
    // window's size, as any video (rule 1), and Fit fits the whole 300x216
    // screen at once: a lyric screen on black, its lines at the same rows
    // second after second, is no film with bars, and isn't looked at for
    // them.
    void karaokeScreenKeepsTheSizeAndFitsWhole()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();
        const QSize screen(300, 216);
        m_window->openFiles({data("karaoke")});
        STEP(waitForPicture(QStringLiteral("Track 01.cdg"), screen));
        // A folder's list holds absolute paths. The PC check kit builds this
        // test with a data folder relative to the test program ("data"), so
        // the expected path is made absolute the same way.
        QCOMPARE(m_window->playlist()->files(),
                 QStringList{QFileInfo(data("karaoke/Track 01.cdg")).absoluteFilePath()});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(
            player->getMpvProperty(QStringLiteral("current-tracks/audio")).toMap().value(QStringLiteral("external")).toBool(),
            5000);
        QCOMPARE(m_window->geometry(), before);   // Keep my size: the screen takes the window

        // Fitted at once: no look for bars first (a disc's screen has none,
        // and the look, from frames just after each new screen, sees black).
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        QCOMPARE(fitted.count(), 1);
        QVERIFY(!m_window->sizer()->trim()->isPreparing());
        QCOMPARE(m_window->sizer()->trim()->trim(), QMargins());
        QCOMPARE(player->videoSize(), screen);
        QVERIFY(!player->isPictureTrimmed());
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QVERIFY2(qAbs(double(fb.width()) / fb.height() - 300.0 / 216) < 0.01, "the window has the screen's shape");
    }

    void fitTrimsBarsInThePicture_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QMargins>("bars");   // in the clip's 640x360 frames, as stored
        // The look's second round runs to its end before the checks: what
        // it finds later must leave the window clean too.
        QTest::addColumn<bool>("lookToTheEnd");
        // How the frames are shown: their pixels' shape (1:1 square), and
        // turned a quarter by the file's note or not.
        QTest::addColumn<QSize>("pixel");
        QTest::addColumn<bool>("turned");
        const QSize square(1, 1);
        QTest::newRow("2.39:1 film letterboxed in 16:9")
            << "bars_letterbox.mp4" << QMargins(0, 46, 0, 46) << false << square << false;
        QTest::newRow("4:3 show pillarboxed in 16:9")
            << "bars_pillarbox.mp4" << QMargins(80, 0, 80, 0) << false << square << false;
        QTest::newRow("night scene, black at its top") << "bars_dark_scene.mp4" << QMargins() << false << square << false;
        // 10-bit HEVC whose picture later reaches 1-2 rows into the bars:
        // within the margin cut beyond them, so the trim stays, and no thin
        // black line comes back at the top and bottom.
        QTest::newRow("10-bit HEVC letterboxed, an uneven edge later")
            << "bars_edge_hevc10.mkv" << QMargins(0, 46, 0, 46) << true << square << false;
        // A phone's file stored on its side with a note to turn it: the
        // bars are found in the frames as stored (above and below), shown
        // at the sides, and the window takes the turned picture's shape.
        QTest::newRow("letterboxed, turned 90 degrees")
            << "bars_letterbox_rotated90.mp4" << QMargins(0, 46, 0, 46) << false << square << true;
        QTest::newRow("letterboxed, turned 270 degrees")
            << "bars_letterbox_rotated270.mp4" << QMargins(0, 46, 0, 46) << false << square << true;
        // Pixels not square (an anamorphic DVD, a camcorder): the trimmed
        // picture keeps their shape, wider or taller than its pixel count.
        QTest::newRow("letterboxed, wide pixels (4:3)")
            << "bars_letterbox_widepixels.mp4" << QMargins(0, 46, 0, 46) << false << QSize(4, 3) << false;
        QTest::newRow("letterboxed, tall pixels (3:4)")
            << "bars_letterbox_tallpixels.mp4" << QMargins(0, 46, 0, 46) << false << QSize(3, 4) << false;
    }

    /// The size mpv shows `part` of a frame at, for pixels of shape `pixel`
    /// (width:height) and a quarter turn or none: wider pixels make it
    /// wider, taller ones taller (mpv's mp_image_params_get_dsize(), which
    /// truncates), then turned.
    static QSize shownSize(QSize part, QSize pixel, bool turned)
    {
        if (pixel.width() > pixel.height())
            part.setWidth(int(qint64(part.width()) * pixel.width() / pixel.height()));
        else if (pixel.height() > pixel.width())
            part.setHeight(int(qint64(part.height()) * pixel.height() / pixel.width()));
        return turned ? part.transposed() : part;
    }

    void fitTrimsBarsInThePicture()
    {
        QFETCH(QString, file);
        QFETCH(QMargins, bars);
        QFETCH(bool, lookToTheEnd);
        QFETCH(QSize, pixel);
        QFETCH(bool, turned);
        const QSize frame(640, 360);
        const QSize shown = shownSize(frame, pixel, turned);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play(file, shown));   // opening trims nothing
        MpvPlayer *player = m_window->player();
        QVERIFY(!player->isPictureTrimmed());
        QCOMPARE(player->videoFrameSize(), frame);   // the frames as stored: the look's pixels

        FitSpy fitted(m_window->sizer());
        STEP(pressFit(fitted, file, !bars.isNull(), shown));
        if (lookToTheEnd) {
            const PictureTrim *picTrim = m_window->sizer()->trim();
            const QMargins first = picTrim->trim();
            QTRY_VERIFY_WITH_TIMEOUT(!picTrim->isStillLooking(), 30000);
            const QMargins later = picTrim->decision().trim;
            qInfo("%s: trim %d,%d,%d,%d at first, the look found %d,%d,%d,%d later", qPrintable(file), first.left(),
                  first.top(), first.right(), first.bottom(), later.left(), later.top(), later.right(),
                  later.bottom());
            QVERIFY2(later != first, "the look's second round found the picture's uneven edge");
            QCOMPARE(picTrim->trim(), first);   // ... and the trim stays
        }
        const QMargins trim = m_window->sizer()->trim()->trim();
        const QSize picture = player->videoSize();
        qInfo("%s: trim %d,%d,%d,%d, picture %dx%d", qPrintable(file), trim.left(), trim.top(), trim.right(),
              trim.bottom(), picture.width(), picture.height());
        if (bars.isNull()) {
            QCOMPARE(trim, QMargins());
            QCOMPARE(picture, shown);
            QVERIFY(!player->isPictureTrimmed());
        } else {
            // Each bar found, to the row (an encoder's dimmer edge row may
            // make it one smaller), and blackbars::kEdgeMargin more.
            const auto barAndMargin = [](int got, int bar) {
                constexpr int m = blackbars::kEdgeMargin;
                return bar == 0 ? got == 0 : got >= bar - 1 + m && got <= bar + m;
            };
            QVERIFY2(barAndMargin(trim.left(), bars.left()) && barAndMargin(trim.top(), bars.top())
                         && barAndMargin(trim.right(), bars.right()) && barAndMargin(trim.bottom(), bars.bottom()),
                     "the trim is the bars and kEdgeMargin rows or columns");
            // The part of the frames left, shown in its pixels' shape and
            // turned as the file says: not the stored shape.
            const QSize part(640 - trim.left() - trim.right(), 360 - trim.top() - trim.bottom());
            QCOMPARE(picture, shownSize(part, pixel, turned));
            QVERIFY(player->isPictureTrimmed());
        }

        // The window fits the picture shown: no bar, by mpv's arithmetic...
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        QVERIFY(sizing::mpvFillsFramebuffer(picture, fb, player->videoSourceHeight()));
        QVERIFY2(qAbs(double(fb.width()) / fb.height() - double(picture.width()) / picture.height()) < 0.01,
                 "the window has the picture's shape");
        // A second press uses what was found: fitted at once, the same.
        const int fits = fitted.count();
        m_window->fitWindowToVideo();
        QCOMPARE(fitted.count(), fits + 1);
        QCOMPARE(m_window->sizer()->lastFit().geometry, fit.geometry);

        if (bars.isNull())
            return;   // the night scene is dark at its edges itself
        if (!m_rendering)
            VP_SKIP("No OpenGL picture on this machine: the window checks passed, the pixel check can't run");

        // ... and in the pixels mpv drew: no black edge, and each edge row
        // or column as bright as the picture just inside it (a crop at the
        // bar's very edge leaves a darker line there).
        QImage img;
        EdgeBars edges;
        QString dark;
        (void)QTest::qWaitFor([&] {   // the checks below say what failed
            img = grabPicture();
            edges = blackEdges(img);
            dark = darkerEdges(img);
            return img.size() == fb && edges.total() == 0 && dark.isEmpty();
        }, 3000);
        QVERIFY2(img.size() == fb, "the drawn picture has the fitted size");
        QVERIFY2(edges.total() == 0, qPrintable(describe(edges)));
        QVERIFY2(dark.isEmpty(), qPrintable(dark));
        if (qEnvironmentVariableIntValue("VP_SCREEN_PIXELS"))
            STEP(checkScreenHasNoBars(fb));

    }

    // The trim is the file's: the next file, and the same one opened again,
    // show as stored, and the window keeps its size (rule 1).
    void trimEndsWithTheFile()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("bars_letterbox.mp4", {640, 360}));
        FitSpy fitted(m_window->sizer());
        STEP(pressFit(fitted, QStringLiteral("bars_letterbox.mp4"), true));
        QVERIFY(m_window->player()->isPictureTrimmed());
        const int fits = fitted.count();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), m_window->sizer()->lastFit().geometry, 5000);
        const QRect fitted1 = m_window->geometry();
        QTest::qWait(100);

        STEP(play("bars_pillarbox.mp4", {640, 360}));
        QVERIFY(!m_window->player()->isPictureTrimmed());
        QCOMPARE(m_window->sizer()->trim()->trim(), QMargins());
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), fitted1);

        STEP(play("bars_letterbox.mp4", {640, 360}));
        QVERIFY(!m_window->player()->isPictureTrimmed());
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), fitted1);
        QCOMPARE(fitted.count(), fits);
    }

    // Undo after a Fit that trimmed shows the whole picture again, in the
    // window from before: whoever finds the picture cut has a way back
    // without opening the file again. Fit pressed after that trims again,
    // even at once, while mpv still shows the picture trimmed.
    void undoFitShowsTheWholePicture()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        STEP(play("bars_letterbox.mp4", {640, 360}));
        MpvPlayer *player = m_window->player();
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        STEP(pressFit(fitted, QStringLiteral("bars_letterbox.mp4"), true));
        QTRY_VERIFY_WITH_TIMEOUT(sizer->canUndoFit(), 5000);
        const QMargins bars = sizer->trim()->trim();
        QVERIFY(player->isPictureTrimmed() && !bars.isNull());

        m_window->undoLast();
        QVERIFY(!player->isPictureTrimmed());
        // (Seen here, since pressFit() opens the file again where the look
        // gave no trim.)
        m_window->fitWindowToVideo();
        QVERIFY2(sizer->trim()->isPreparing(), "Fit didn't look for bars again");
        STEP(pressFit(fitted, QStringLiteral("bars_letterbox.mp4"), true));
        QTRY_VERIFY_WITH_TIMEOUT(sizer->canUndoFit(), 5000);
        QCOMPARE(sizer->trim()->trim(), bars);

        m_window->undoLast();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), QSize(640, 360), 5000);
        QCOMPARE(player->videoCrop(), QRect(0, 0, 640, 360));
        QVERIFY(!player->isPictureTrimmed());
        QCOMPARE(sizer->trim()->trim(), QMargins());
        QVERIFY(!sizer->trim()->isStillLooking());   // for a smaller trim
    }

    // The automatic Fit, as a video opens, fits the picture as stored: it
    // never looks for bars in it, nor trims them; only the Fit button does.
    // (A night view from a still camera, black above, was once cut.)
    void automaticFitNeverTrims()
    {
        STEP(openWindow());
        m_window->setAutoFit(true);
        FitSpy fitted(m_window->sizer());
        int fits = 0;
        for (const char *file : {"bars_letterbox.mp4", "bars_none_night_still.mp4"}) {
            STEP(setUserGeometry());   // not the fitted size: each is fitted
            STEP(play(QLatin1String(file), {640, 360}));
            ++fits;
            VP_TRY_FITS(fitted, fits, 5000);
            QTest::qWait(1500);   // a look and a trim take well under this
            MpvPlayer *player = m_window->player();
            QVERIFY2(!player->isPictureTrimmed(), file);
            QCOMPARE(m_window->sizer()->trim()->trim(), QMargins());
            QCOMPARE(m_window->sizer()->trim()->decision().frames, 0);   // not looked at
            QCOMPARE(player->videoSize(), QSize(640, 360));
            QCOMPARE(fitted.count(), fits);
            const sizing::FitResult fit = m_window->sizer()->lastFit();
            QVERIFY(fit.valid && fit.exact);
            QVERIFY2(qAbs(double(fit.videoArea.width()) / fit.videoArea.height() - 640.0 / 360.0) < 0.01,
                     "the window has the stored frame's shape");
            QTRY_COMPARE(m_window->geometry(), fit.geometry);
        }
        QSettings().remove(QStringLiteral("view/autoFit"));
    }

    // With the automatic Fit, the next episode of the same shape leaves a
    // window the person moved where they put it: after a Fit by itself,
    // and after the Fit button trimmed the bars of the last one (the next
    // shows untrimmed). A window they didn't move is fitted as usual.
    void nextEpisodeKeepsAWindowThePersonMoved()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->setAutoFit(true);
        FitSpy fitted(m_window->sizer());
        STEP(play("bars_fade_in.mp4", {640, 360}));
        VP_TRY_FITS(fitted, 1, 5000);
        QTRY_COMPARE(m_window->geometry(), m_window->sizer()->lastFit().geometry);
        STEP(moveByThePerson(QPoint(0, 60)));
        QRect placed = m_window->geometry();
        STEP(play("bars_letterbox.mp4", {640, 360}));   // the next episode: the same frames
        QTest::qWait(1500);
        QCOMPARE(fitted.count(), 1);
        QCOMPARE(m_window->geometry(), placed);
        QVERIFY(!m_window->player()->isPictureTrimmed());

        // The Fit button trims this one's bars; the person moves the window.
        STEP(pressFit(fitted, QStringLiteral("bars_letterbox.mp4"), true));
        QVERIFY(m_window->player()->isPictureTrimmed());
        int fits = fitted.count();
        QTRY_COMPARE(m_window->geometry(), m_window->sizer()->lastFit().geometry);
        STEP(moveByThePerson(QPoint(0, 60)));
        placed = m_window->geometry();
        STEP(play("bars_fade_in.mp4", {640, 360}));
        QTest::qWait(1500);
        QCOMPARE(fitted.count(), fits);
        QCOMPARE(m_window->geometry(), placed);
        QVERIFY(!m_window->player()->isPictureTrimmed());
        STEP(play("bars_letterbox.mp4", {640, 360}));   // and the one after
        QTest::qWait(1500);
        QCOMPARE(fitted.count(), fits);
        QCOMPARE(m_window->geometry(), placed);

        // Trimmed again, not moved: the next episode is fitted, as stored.
        STEP(pressFit(fitted, QStringLiteral("bars_letterbox.mp4"), true));
        QVERIFY(m_window->player()->isPictureTrimmed());
        fits = fitted.count();
        QTRY_COMPARE(m_window->geometry(), m_window->sizer()->lastFit().geometry);
        STEP(play("bars_fade_in.mp4", {640, 360}));
        VP_TRY_FITS(fitted, fits + 1, 5000);
        QVERIFY(!m_window->player()->isPictureTrimmed());
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY2(qAbs(double(fit.videoArea.width()) / fit.videoArea.height() - 640.0 / 360.0) < 0.01,
                 "fitted to the stored frame");
        QSettings().remove(QStringLiteral("view/autoFit"));
    }

    // The person resizes the window while Fit still looks for bars (a film
    // on a drive slow to answer): their size wins, and is the one
    // remembered; the picture is trimmed all the same.
    void resizeWhileFitLooksForBarsWins()
    {
#ifdef Q_OS_LINUX
        QVERIFY2(slowdrive::available(), "the stand-in for a slow network drive doesn't work in this build");
#else
        if (!slowdrive::available())
            VP_SKIP("the stand-in for a slow network drive is for Linux");
#endif
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(QFile::copy(data("bars_letterbox.mp4"), film));
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->openFiles({film});
        STEP(waitForPicture(QStringLiteral("Film.mp4"), {640, 360}));
        QTest::qWait(200);

        slowdrive::Scope drive;
        slowdrive::hold(share.path(), 8000);   // the look's own opening of the file waits
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        QVERIFY(m_window->sizer()->fitWaitsForTrim());
        QVERIFY(slowdrive::waitUntilHeld());
        // A size on the window manager's steps (X11 at 150 % and 175 %),
        // which go through the window's first size (WindowSizer's base
        // size), so it is made as asked. At 175 % on a 1600 x 1000 or
        // 1920 x 1080 screen that first size is an odd number of physical
        // pixels wide: steps counted from 0 gave a size cut by a pixel.
        const QSize mine =
            sizing::alignedSize(QSize(700, 450), m_window->baseSize(), m_window->devicePixelRatioF(), sizeStep());
        m_window->resize(mine);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), mine, 5000);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->fitWaitsForTrim(), PictureTrim::kLookWaitMs + 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->trim()->isPreparing(), PictureTrim::kCropWaitMs + 1000);
        QTest::qWait(500);
        QCOMPARE(fitted.count(), 0);
        QCOMPARE(m_window->size(), mine);
        QVERIFY(m_window->player()->isPictureTrimmed());
        m_window->sizer()->flush();
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry.size(), mine);
    }

    // The same, then Fit pressed again: the press dropped in the look is
    // over, so the new Fit's way back (Undo) is the window as the person
    // has it now, their size, or maximised; it went back to the window
    // from before the dropped press. Maximised in the look, the Fit is
    // dropped and says so, as for a resize: it was lost without a word
    // (the review of the Mac's window fixes, 19 December 2026). With no
    // window manager the window keeps its size, but reads as maximised,
    // which is what the player goes by.
    void aFitDroppedInItsLookIsOver_data()
    {
        QTest::addColumn<bool>("maximise");
        QTest::newRow("resized") << false;
        QTest::newRow("maximised") << true;
    }
    void aFitDroppedInItsLookIsOver()
    {
        QFETCH(bool, maximise);
#ifdef Q_OS_LINUX
        QVERIFY2(slowdrive::available(), "the stand-in for a slow network drive doesn't work in this build");
#else
        if (!slowdrive::available())
            VP_SKIP("the stand-in for a slow network drive is for Linux");
#endif
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(QFile::copy(data("bars_letterbox.mp4"), film));
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->openFiles({film});
        STEP(waitForPicture(QStringLiteral("Film.mp4"), {640, 360}));
        QTest::qWait(200);
        WindowSizer *sizer = m_window->sizer();

        FitSpy fitted(sizer);
        {
            slowdrive::Scope drive;
            slowdrive::hold(share.path(), 8000);   // the look's own opening of the file waits
            m_window->fitWindowToVideo();
            QVERIFY(sizer->fitWaitsForTrim());
            QVERIFY(slowdrive::waitUntilHeld());
            if (maximise) {
                m_window->showMaximized();
                QTRY_VERIFY_WITH_TIMEOUT(!sizer->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
            } else {
                const QSize mine = sizing::alignedSize(QSize(700, 450), m_window->baseSize(),
                                                       m_window->devicePixelRatioF(), sizeStep());
                m_window->resize(mine);
                QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), mine, 5000);
            }
            slowdrive::letGo();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->fitWaitsForTrim(), PictureTrim::kLookWaitMs + 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->trim()->isPreparing(), PictureTrim::kCropWaitMs + 1000);
        QTRY_COMPARE(fitted.drops().size(), 1);
        const QString dropped = QStringLiteral("the window was %1 while looking for bars in the picture")
                                    .arg(QLatin1String(maximise ? "maximised" : "resized"));
        QCOMPARE(fitted.drops().constFirst(), dropped);
        QCOMPARE(fitted.count(), 0);
        QCOMPARE(m_window->isMaximized(), maximise);
        const QRect theirs = m_window->normalGeometry();
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);

        fitted.forgetDrops();
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QVERIFY(!m_window->isMaximized());
        QTRY_VERIFY(sizer->canUndoFit());
        m_window->undoFit();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->isMaximized(), maximise, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->normalGeometry(), theirs, 5000);
    }

    // Fit pressed in full screen or maximised waits for the window to be
    // normal again (up to 2 s on a Mac). Made full screen or maximised
    // again in that wait, the window keeps that state, the person's, and
    // the Fit is dropped and says so; it was lost without a word, and the
    // next press's way back (Undo) was the window from before this one
    // (the review of pull request 616, 19 December 2026). The file was
    // looked at for bars by a first Fit, so the second has no look to wait
    // for: only the window state.
    void aFitDroppedInItsWaitForANormalWindowIsOver_data() { stateRows(); }
    void aFitDroppedInItsWaitForANormalWindowIsOver()
    {
        QFETCH(bool, fullScreen);
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        QTRY_VERIFY(sizer->canUndoFit());
        m_window->undoFit();
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->canUndoFit() && !sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QVERIFY(!sizer->trim()->isPreparing());

        STEP(enterState(fullScreen));
        m_window->fitWindowToVideo();
        QVERIFY(sizer->fitPending());
        QVERIFY(!sizer->fitWaitsForTrim());
        if (fullScreen)
            m_window->toggleFullscreen();
        else
            m_window->showMaximized();
        // On a Mac, once the window is out of full screen and back in it:
        // two animations.
        QTRY_COMPARE_WITH_TIMEOUT(fitted.drops().size(), 1, 2 * WindowSizer::kStateChangeTimeoutMs + 2000);
        const QString dropped = QStringLiteral("the window was %1 while waiting for it to be a normal window")
                                    .arg(QLatin1String(fullScreen ? "made full screen" : "maximised"));
        QCOMPARE(fitted.drops().constFirst(), dropped);
        QVERIFY(!sizer->fitPending());
        QTest::qWait(300);   // a Fit would have come by now
        QCOMPARE(fitted.count(), 1);
        QVERIFY(fullScreen ? m_window->isFullScreen() : m_window->isMaximized());

        // The person makes the window normal and gives it a size of their
        // own, then presses Fit: Undo goes back to that window.
        fitted.forgetDrops();
        if (fullScreen)
            m_window->toggleFullscreen();
        else
            m_window->showNormal();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isFullScreen() && !m_window->isMaximized() && !sizer->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 2000);
        const QSize mine =
            sizing::alignedSize(QSize(700, 450), m_window->baseSize(), m_window->devicePixelRatioF(), sizeStep());
        m_window->resize(mine);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), mine, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QRect theirs = m_window->geometry();
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 2, fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        m_window->undoFit();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), theirs, 5000);
        QVERIFY(!m_window->isMaximized() && !m_window->isFullScreen());
    }

    // On a Mac, full screen is animated, and Qt loses what is asked for
    // during the animation (PlaysMacFullScreen): Fit pressed as the window
    // went into full screen was dropped, and full screen pressed again as
    // Fit took the window out of it left a normal window, which the Fit
    // then resized (the Mac's check of 0.7.0, 22 December 2026). The window
    // ends as the person asked last. On a Mac with its own animations; on
    // Linux, where there is no window manager to answer, with played ones.
    void theLastAskedInFullScreensAnimationWins()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        WindowSizer *sizer = m_window->sizer();
#ifndef Q_OS_MACOS
        if (QGuiApplication::platformName() != QLatin1String("xcb") || hasWindowManager())
            VP_SKIP("macOS's full screen: played only on Linux with no window manager");
        PlaysMacFullScreen mac(m_window->windowHandle());
        sizer->setFullScreenAnimationLosesStatesForTests(true);
        sizer->setStateChangeTimeoutForTests(2000);   // macOS's
#endif
        STEP(play("color_1920x804.mp4", {1920, 804}));
        FitSpy fitted(sizer);

        // Into full screen, and Fit at once: out again, and fitted.
        m_window->toggleFullscreen();
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, 2 * WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QVERIFY(!m_window->isFullScreen());
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);

        // Fit in full screen, and full screen again at once: it stays full
        // screen, and the Fit is dropped.
        STEP(enterState(true));
        const int fits = fitted.count();
        m_window->fitWindowToVideo();
        m_window->toggleFullscreen();
        QTRY_COMPARE_WITH_TIMEOUT(fitted.drops().size(), 1, 2 * WindowSizer::kStateChangeTimeoutMs + 2000);
        QCOMPARE(fitted.drops().constFirst(),
                 QStringLiteral("the window was made full screen while waiting for it to be a normal window"));
        QCOMPARE(fitted.count(), fits);
        QVERIFY(m_window->isFullScreen() && !sizer->stateChangePending());
#ifndef Q_OS_MACOS
        QVERIFY(mac.isFullScreen());
#endif

        m_window->toggleFullscreen();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isFullScreen() && !sizer->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 2000);
    }

    // ---------------------------------------------------------------------
    // The automatic Fit as the app starts: off, so a new video keeps the
    // window's size, until the person turns it on in the menu, which is
    // remembered (docs/sizing.md, rule 1). The tests below that want it on
    // save it as that menu item does (turnAutoFitOnAsThePersonDid()).

    // A first start, nothing saved: the automatic Fit is off and not ticked
    // in the menu. The person gives the window a size; videos of other
    // shapes, a huge one and a tiny one, keep it, and the picture is scaled
    // into it. Ticked in the menu, the video showing is fitted at once.
    void windowKeepsItsSizeAtFirstStart()
    {
        STEP(openWindow(true));
        QVERIFY2(!m_window->sizer()->autoFit(), "the automatic Fit is off at a first start");
        QAction *menu = autoFitAction();
        QVERIFY(menu);
        QVERIFY2(!menu->isChecked(), "the menu shows it off");
        QVERIFY2(!QSettings().contains(QStringLiteral("view/autoFit")), "a start alone saves no choice");
        STEP(setUserGeometry());
        const QRect mine = m_window->geometry();
        FitSpy fitted(m_window->sizer());
        struct Clip { const char *file; QSize video; };
        for (const Clip &clip : {Clip{"color_720x1280.mp4", {720, 1280}}, Clip{"color_3840x2160.mp4", {3840, 2160}},
                                 Clip{"color_1920x804.mp4", {1920, 804}}, Clip{"color_160x90.mp4", {160, 90}}}) {
            STEP(playAlone(QLatin1String(clip.file), clip.video));
            QTest::qWait(500);   // an automatic Fit would have come by now
            QVERIFY2(m_window->geometry() == mine,
                     qPrintable(QStringLiteral("%1: the window kept the size the person gave it: now %2, given %3")
                                    .arg(QLatin1String(clip.file), describe(m_window->geometry()), describe(mine))));
            QCOMPARE(fitted.count(), 0);
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            if (m_rendering)
                STEP(checkPictureDrawnAt(
                    sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight()), fb));
        }
        QVERIFY(!QSettings().contains(QStringLiteral("view/autoFit")));

        // Ticked in the menu: on, saved, and the video showing is fitted.
        menu->trigger();
        QVERIFY(m_window->sizer()->autoFit());
        QVERIFY(menu->isChecked());
        QCOMPARE(QSettings().value(QStringLiteral("view/autoFit")).toBool(), true);
        STEP(checkFittedAutomatically(fitted, 1, {160, 90}));   // the last one opened
    }

    // Each shape as it opens, with the automatic Fit on: the window fitted
    // with no bar, top, bottom or sides. A size the person then gives it is
    // kept while that file plays, through its loops; the Fit button then
    // still leaves no bar.
    void automaticFitGivesABarFreeWindow_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("video");
        QTest::newRow("4K 16:9, larger than the screen") << "color_3840x2160.mp4" << QSize(3840, 2160);
        QTest::newRow("2.39:1 film") << "color_1920x804.mp4" << QSize(1920, 804);
        QTest::newRow("portrait phone video") << "color_720x1280.mp4" << QSize(720, 1280);
        QTest::newRow("phone video, turned 270 degrees") << "color_1280x720_rotated270.mp4" << QSize(720, 1280);
        QTest::newRow("16:9 DVD with wide pixels") << "color_720x480_widepixels.mp4" << QSize(853, 480);
        QTest::newRow("tiny 16:9, enlarged") << "color_160x90.mp4" << QSize(160, 90);
    }

    void automaticFitGivesABarFreeWindow()
    {
        QFETCH(QString, file);
        QFETCH(QSize, video);
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        STEP(setUserGeometry());
        FitSpy fitted(m_window->sizer());
        STEP(playAlone(file, video));
        STEP(checkFittedAutomatically(fitted, 1, video));

        // The person resizes it while the file plays: their size stays,
        // also when the clip (2 s) starts over.
        STEP(setUserGeometry(QPoint(60, 80), QSize(700, 450)));
        const QRect mine = m_window->geometry();
        m_window->player()->seekTo(1.5, false);
        QTest::qWait(1500);
        QCOMPARE(m_window->geometry(), mine);
        QCOMPARE(fitted.count(), 1);

        // The Fit button, with the automatic Fit on.
        STEP(fitAndCheckNoBars(video));
    }

    // The person resizes or maximises the window just as mpv has said the
    // next video's size, with the window fitted to it already (here by the
    // video before, of the same size). The player then still asked mpv
    // whether the picture is a song's cover, and the automatic Fit, done
    // with the answer, undid it.
    void changeAsTheVideosSizeComesStays_data()
    {
        QTest::addColumn<bool>("maximise");
        QTest::newRow("resized") << false;
        QTest::newRow("maximised") << true;
    }
    void changeAsTheVideosSizeComesStays()
    {
        QFETCH(bool, maximise);
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        STEP(setUserGeometry());
        if (maximise && !hasWindowManager())
            VP_SKIP("no window manager here: nothing maximises a window");
        FitSpy fitted(m_window->sizer());
        const QString file = QStringLiteral("color_640x360.mkv");
        const QSize video(640, 360);
        STEP(playAlone(file, video));
        STEP(checkFittedAutomatically(fitted, 1, video));
        MpvPlayer *player = m_window->player();
        bool changed = false;
        bool answered = false;
        QSize mine;
        // Connected after the sizer: called once it has asked, before the
        // answer. Asked again here, so answered after the sizer's.
        connect(player, &MpvPlayer::videoSizeSettled, m_window.get(), [&] {
            if (std::exchange(changed, true))
                return;
            if (maximise)
                m_window->showMaximized();
            else
                m_window->resize(m_window->size() * 3 / 4);
            mine = m_window->size();
            player->readMpvProperty(QStringLiteral("current-tracks/video/albumart"), m_window.get(),
                                    [&](const QVariant &) { answered = true; });
        });
        const LogLines log;
        STEP(playAlone(file, video));
        QTRY_VERIFY_WITH_TIMEOUT(answered, 10000);
        QVERIFY(changed);
        QTest::qWait(300);
        QCOMPARE(fitted.count(), 1);
        if (maximise)
            QTRY_VERIFY(m_window->isMaximized());
        else
            QCOMPARE(m_window->size(), mine);
        // The log says that the change was kept, and why (the review of the
        // Mac's window fixes: a rerun couldn't show when this happened).
        const QString kept = maximise ? QStringLiteral("maximised")
                                      : QStringLiteral("resized to %1x%2").arg(mine.width()).arg(mine.height());
        QCOMPARE(log.matching(QRegularExpression(QStringLiteral("^Fit: the window, fitted to this 640x360 video "
                                                                "already, was %1 since; keeping that")
                                                     .arg(kept))).size(),
                 1);
    }

    // The same a moment earlier: the window fitted to the next video before
    // its first picture, from the file's header (WindowSizer::fitAhead():
    // Matroska on every system, QuickTime too on a Mac), then resized or
    // maximised by the person while mpv is still to show that picture (a
    // film slow to start, from a network drive). Their change stays once
    // the picture comes: the automatic Fit undid it. So too where the window
    // had the fitted size already (the same video before), and nothing was
    // fitted ahead. Left alone, the window keeps that Fit, made once; if the
    // header said another size than mpv shows, it is fitted again, to the
    // picture. mpv is held before it starts the file, so the Fit ahead and
    // the person's change come first every time.
    void changeBeforeTheFirstPictureStays_data()
    {
        QTest::addColumn<QString>("change");
        QTest::addColumn<QSize>("header");         // what the header says, if not the file's own (846x360)
        QTest::addColumn<bool>("fittedAlready");   // by the same video, played first
        QTest::newRow("left alone") << QString() << QSize() << false;
        QTest::newRow("resized") << QStringLiteral("resize") << QSize() << false;
        QTest::newRow("maximised") << QStringLiteral("maximise") << QSize() << false;
        QTest::newRow("left alone, the header wrong") << QString() << QSize(640, 480) << false;
        QTest::newRow("resized, fitted already") << QStringLiteral("resize") << QSize() << true;
    }
    void changeBeforeTheFirstPictureStays()
    {
        QFETCH(QString, change);
        QFETCH(QSize, header);
        QFETCH(bool, fittedAlready);
        const QString file = QStringLiteral("color_640x360_aspect235.mkv");   // shown 846x360
        const QSize video(846, 360);
        // Else the file's own header, read on a thread of its own. Here at
        // once: where nothing is to be fitted ahead, the header's answer is
        // known to have come.
        bool headerRead = false;
        if (header.isValid() || fittedAlready) {
            videoprobe::setForTest([said = header.isValid() ? header : video, &headerRead](const QString &) {
                headerRead = true;
                return said;
            });
        }
        const auto ownHeader = qScopeGuard([] { videoprobe::setForTest(nullptr); });
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        STEP(setUserGeometry());
        if (change == QLatin1String("maximise") && !hasWindowManager())
            VP_SKIP("no window manager here: nothing maximises a window");
        MpvPlayer *player = m_window->player();
        FitSpy fitted(m_window->sizer());
        // Asked after the sizer's own question at the picture (is it a
        // song's cover?), so answered after it: the automatic Fit has
        // acted by then.
        bool answered = false;
        connect(player, &MpvPlayer::videoSizeSettled, m_window.get(), [&] {
            player->readMpvProperty(QStringLiteral("current-tracks/video/albumart"), m_window.get(),
                                    [&](const QVariant &) { answered = true; });
        });
        if (fittedAlready) {
            STEP(playAlone(file, video));
            QTRY_VERIFY_WITH_TIMEOUT(answered, 10000);
            STEP(checkFittedAutomatically(fitted, 1, video));
            answered = false;
            headerRead = false;
        }
        QSize mine;
        const LogLines log;
        {
            holdmpv::BeforeNextFile held(*player);
            m_window->openFiles({alone(file)});
            if (fittedAlready) {
                QTRY_VERIFY_WITH_TIMEOUT(headerRead && held.reached(), 10000);
                QCoreApplication::processEvents();   // the header's answer, queued to the window
                QCOMPARE(fitted.count(), 1);         // of that size already: nothing fitted ahead
            } else {
                VP_TRY_FITS(fitted, 1, 10000);   // fitted ahead, from the header
            }
            QVERIFY(held.reached());
            QVERIFY(!player->isVideoSizeSettled());
            if (change == QLatin1String("maximise")) {
                m_window->showMaximized();
                QTRY_VERIFY(m_window->isMaximized());
                QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->stateChangePending(),
                                         WindowSizer::kStateChangeTimeoutMs + 2000);
            } else if (change == QLatin1String("resize")) {
                mine = sizing::steppedMinimum(m_window->size() * 3 / 4, m_window->devicePixelRatioF(), sizeStep());
                m_window->resize(mine);
                QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), mine, 5000);
            }
        }   // mpv goes on, and shows the picture
        if (header.isValid()) {
            STEP(checkFittedAutomatically(fitted, 2, video));
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(answered, 10000);
        QCOMPARE(player->videoSize(), video);
        QTest::qWait(300);
        QCOMPARE(fitted.count(), 1);
        if (change == QLatin1String("maximise"))
            QTRY_VERIFY(m_window->isMaximized());
        else if (change == QLatin1String("resize"))
            QCOMPARE(m_window->size(), mine);
        else
            STEP(checkFittedAutomatically(fitted, 1, video));
        // The log says when the change was kept, and only then.
        const QStringList kept =
            log.matching(QRegularExpression(QStringLiteral("^Fit: the window, fitted to this 846x360 video .*, was "
                                                           "(resized to \\d+x\\d+|maximised) since; keeping that")));
        QCOMPARE(kept.size(), change.isEmpty() ? 0 : 1);
    }

    // Restarts: off at a first start, a video keeps the window's size, and
    // it stays off after a restart. Turned on in the menu, it fits the
    // video showing, and stays on after a restart: the window comes back at
    // the size the last video was fitted to, so the next one of that shape
    // keeps it; one of another shape is fitted. Turned off in the menu, it
    // stays off after a restart: the window comes back at the size the
    // person gave it, and a video of another shape keeps it. Turned on
    // again, it fits the video showing, and stays on after a restart.
    void automaticFitAcrossRestarts()
    {
        STEP(openWindow(true));
        QVERIFY2(!m_window->sizer()->autoFit(), "off at a first start");
        STEP(setUserGeometry());
        const QRect given = m_window->geometry();
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
            QTest::qWait(500);
            QCOMPARE(m_window->geometry(), given);
            QCOMPARE(fitted.count(), 0);
        }
        cleanupWindow();   // quit

        STEP(openWindow(true));
        QVERIFY2(!m_window->sizer()->autoFit(), "still off after a restart, never turned on");
        QVERIFY(!autoFitAction()->isChecked());
        QCOMPARE(m_window->geometry(), given);
        sizing::FitResult fit;
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_720x1280.mp4"), {720, 1280}));
            QTest::qWait(500);
            QCOMPARE(m_window->geometry(), given);
            QCOMPARE(fitted.count(), 0);
            // On, in the menu: the video showing is fitted at once.
            autoFitAction()->trigger();
            QVERIFY(m_window->sizer()->autoFit());
            QVERIFY(autoFitAction()->isChecked());
            STEP(checkFittedAutomatically(fitted, 1, {720, 1280}));
            fit = m_window->sizer()->lastFit();
        }
        cleanupWindow();   // quit

        STEP(openWindow(true));
        QVERIFY2(m_window->sizer()->autoFit(), "still on after a restart");
        QVERIFY(autoFitAction()->isChecked());
        const QRect restored = m_window->geometry();
        STEP(checkRestoredAfterFit(fit, restored));
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_720x1280.mp4"), {720, 1280}));
            int fits = 0;
            if (restored.size() == fit.geometry.size()) {
                // Already the fitted size: it stays where it is.
                QTest::qWait(500);
                QCOMPARE(fitted.count(), 0);
                QCOMPARE(m_window->geometry(), restored);
            } else {
                // No window manager (see checkRestoredAfterFit()): it came
                // back smaller, so it is fitted again.
                STEP(checkFittedAutomatically(fitted, ++fits, {720, 1280}));
            }
            STEP(playAlone(QStringLiteral("color_1920x804.mp4"), {1920, 804}));
            STEP(checkFittedAutomatically(fitted, ++fits, {1920, 804}));

            // Off, in the menu: the window stays as it is.
            const QRect fitted804 = m_window->geometry();
            autoFitAction()->trigger();
            QVERIFY(!m_window->sizer()->autoFit());
            QVERIFY(!autoFitAction()->isChecked());
            QTest::qWait(300);
            QCOMPARE(m_window->geometry(), fitted804);
            QCOMPARE(fitted.count(), fits);
        }
        STEP(setUserGeometry(QPoint(37, 61), QSize(700, 430)));
        const QRect chosen = m_window->geometry();
        cleanupWindow();

        STEP(openWindow(true));
        QVERIFY2(!m_window->sizer()->autoFit(), "still off after a restart");
        QVERIFY(!autoFitAction()->isChecked());
        QCOMPARE(m_window->geometry(), chosen);
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
            QTest::qWait(500);
            QCOMPARE(m_window->geometry(), chosen);
            QCOMPARE(fitted.count(), 0);

            // On again: the video showing is fitted at once.
            autoFitAction()->trigger();
            QVERIFY(m_window->sizer()->autoFit());
            STEP(checkFittedAutomatically(fitted, 1, {3840, 2160}));
        }
        cleanupWindow();
        STEP(openWindow(true));
        QVERIFY2(m_window->sizer()->autoFit(), "on again after a restart");
        QVERIFY(autoFitAction()->isChecked());
    }

    // With the automatic Fit on, then turned off: from then on the window
    // keeps the size the person gives it, whatever opens (rule 1 again),
    // and the picture is scaled into it.
    void automaticFitTurnedOffKeepsTheSize()
    {
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        FitSpy fitted(m_window->sizer());
        STEP(playAlone(QStringLiteral("color_1920x804.mp4"), {1920, 804}));
        STEP(checkFittedAutomatically(fitted, 1, {1920, 804}));
        autoFitAction()->trigger();
        QVERIFY(!m_window->sizer()->autoFit());
        STEP(setUserGeometry());
        const QRect before = m_window->geometry();

        struct Clip { const char *file; QSize video; };
        const Clip clips[] = {
            {"color_3840x2160.mp4", {3840, 2160}},
            {"color_160x90.mp4", {160, 90}},
            {"color_720x1280.mp4", {720, 1280}},
            {"color_1280x720_rotated270.mp4", {720, 1280}},
            {"color_720x480_widepixels.mp4", {853, 480}},
            {"color_1920x804.mp4", {1920, 804}},
            {"tone_cover.mp3", {300, 300}},
        };
        for (const Clip &clip : clips) {
            STEP(playAlone(QLatin1String(clip.file), clip.video));
            QTest::qWait(300);   // a Fit would have come by now
            QCOMPARE(m_window->geometry(), before);
            const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
            if (m_rendering)
                STEP(checkPictureDrawnAt(
                    sizing::mpvPictureRect(clip.video, fb, m_window->player()->videoSourceHeight()), fb));
        }
        QCOMPARE(fitted.count(), 1);
    }

    // With the automatic Fit on: the next file of a playlist is fitted as
    // it starts, audio and a song's cover art leave the window alone, and a
    // maximised window goes back to normal for the next video and is
    // fitted.
    void automaticFitThroughAPlaylist()
    {
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        STEP(setUserGeometry());
        FitSpy fitted(m_window->sizer());
        // Two files at once: the app may order them (biggest first).
        const QMap<QString, QSize> videos{{QStringLiteral("color_720x1280.mp4"), {720, 1280}},
                                           {QStringLiteral("color_1920x804.mp4"), {1920, 804}}};
        const QString dir = aloneFolder();
        QStringList paths;
        for (auto it = videos.cbegin(); it != videos.cend(); ++it) {
            QVERIFY(QFile::copy(data(it.key()), dir + QLatin1Char('/') + it.key()));
            paths << dir + QLatin1Char('/') + it.key();
        }
        m_window->openFiles(paths);
        QTRY_VERIFY_WITH_TIMEOUT(videos.contains(QFileInfo(m_window->player()->currentFile()).fileName()), 10000);
        const QString first = QFileInfo(m_window->player()->currentFile()).fileName();
        STEP(waitForPicture(first, videos.value(first)));
        STEP(checkFittedAutomatically(fitted, 1, videos.value(first)));
        m_window->playNext();
        const QString second = first == videos.firstKey() ? videos.lastKey() : videos.firstKey();
        STEP(waitForPicture(second, videos.value(second)));
        STEP(checkFittedAutomatically(fitted, 2, videos.value(second)));

        // Audio, and a song with cover art: no change.
        const QRect before = m_window->geometry();
        m_window->openFiles({alone(QStringLiteral("tone.opus"))});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
        QTest::qWait(500);
        QCOMPARE(m_window->geometry(), before);
        STEP(playAlone(QStringLiteral("tone_cover.flac"), {500, 500}));
        QTest::qWait(500);
        QCOMPARE(m_window->geometry(), before);
        QCOMPARE(fitted.count(), 2);

        // Maximised: normal again, and fitted.
        STEP(enterState(false));
        STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        VP_TRY_FIT(fitted, !m_window->isMaximized(), 5000);
        STEP(checkFittedAutomatically(fitted, 3, {3840, 2160}));
    }

    // Leaving maximised for the automatic Fit, a window manager may report
    // the window normal before it gives back the side and bottom borders
    // it leaves off a maximised window: openbox on a busy computer, 0.12 s
    // later. Fitted with the maximised frame, the window with its real
    // borders reached past the screen's bottom, the check after a monitor
    // change shrank it, and the picture got a thin bar
    // (automaticFitThroughAPlaylist under openbox at 1920 x 1080: 2 runs in
    // 5). The Fit waits for a normal window's frame, or else uses the one
    // the window had when it was last normal. Here the window manager is
    // that slow every time (LateFrame): its frame comes back while the Fit
    // waits, or only after it. Either way the Fit waits first (without the
    // wait, it would size the window by the frame remembered, which here is
    // the real one: automaticFitWaitsForTheFrameItGetsBack has another).
    //
    // And with the frame heard only after the save of the window's new
    // place and the check after the Fit, as on GitHub's machines once (the
    // frame given back at the Fit, heard 0.8 s later): the save took the
    // frame of the state left, still unchanged, for a normal window's,
    // since the window had kept still, and the check after the Fit, seeing
    // the frame "changed" from the one the Fit used, fitted again with it
    // (0,19,0,0), too tall for the screen once the borders came back.
    // Until the window system has placed the window, its frame is still
    // that state's (aFrameThatStaysCountsOnceTheWindowIsPlaced).
    //
    // The last row is the twin of a loaded computer where the stand-in
    // window manager read the window's place while openbox was still
    // placing it, and gave that back after openbox's own news of the Fit's
    // size, heard after the check after the Fit too: the player then took
    // the window for the old size, 820 x 380 for a Fit of 1875 x 1055, and
    // said so (LateFrame; the second row, once in a full run).
    void automaticFitWaitsForTheNormalFrame_data()
    {
        QTest::addColumn<int>("afterStateMs");
        QTest::addColumn<bool>("afterTheCheck");
        QTest::addColumn<bool>("readEarly");
        QTest::newRow("frame back 0.12 s after the state") << 120 << false << false;
        QTest::newRow("frame back only after the Fit") << -1 << false << false;
        QTest::newRow("frame back only after the check after the Fit") << -1 << true << false;
        QTest::newRow("frame back after the check, the place read before openbox placed it") << -1 << true << true;
    }

    void automaticFitWaitsForTheNormalFrame()
    {
#ifndef VP_HAVE_XCB
        VP_SKIP("plays an X11 window manager that gives the frame back late: Linux only");
#else
        QFETCH(int, afterStateMs);
        QFETCH(bool, afterTheCheck);
        QFETCH(bool, readEarly);
        // LateFrame needs Qt's X11 connection.
        if (QGuiApplication::platformName() != QLatin1String("xcb")
            || !qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            VP_SKIP("plays an X11 window manager: needs the X11 platform");
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^Fit: the (window system|video area)")));
        turnAutoFitOnAsThePersonDid();
        STEP(openWindow(true));
        if (!hasWindowManager()) {
            if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                QFAIL("openbox should frame the window here (VP_XVFB_WM=openbox)");
            VP_SKIP("needs a window manager that frames the window (VP_XVFB_WM=openbox)");
        }
        const auto frame = [this] {
            const QRect g = m_window->geometry();
            const QRect f = m_window->frameGeometry();
            return QMargins(g.left() - f.left(), g.top() - f.top(), f.right() - g.right(), f.bottom() - g.bottom());
        };
        STEP(setUserGeometry());
        // Once the window keeps still, its normal frame is the one known.
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QMargins normalFrame = frame();
        const QRect normalPlace = m_window->geometry();
        bool ownFrame = false;
        STEP(maximiseWithItsOwnFrame(normalFrame, &ownFrame));
        if (!ownFrame)
            VP_SKIP("this window manager draws a maximised window with the frame of a normal one");
        qInfo("Frame: %d,%d,%d,%d normal, %d,%d,%d,%d maximised", normalFrame.left(), normalFrame.top(),
              normalFrame.right(), normalFrame.bottom(), frame().left(), frame().top(), frame().right(),
              frame().bottom());

        FitSpy fitted(m_window->sizer());
        // The frame each Fit measured (a second Fit too: openbox itself
        // may put its own size back after the Fit's, and the check after
        // the Fit then fits again).
        QList<QMargins> measured;
        QObject watch;
        connect(m_window->sizer(), &WindowSizer::fitted, &watch,
                [&] { measured << m_window->sizer()->lastFit().frameMargins; });
        LateFrame late(m_window.get(), afterStateMs);
        if (readEarly)
            late.readBeforeTheWindowManagerPlacesIt(normalPlace,
                                                    [this] { return m_window->sizer()->lastFit().geometry; });
        if (afterStateMs < 0 && !afterTheCheck)
            connect(m_window->sizer(), &WindowSizer::fitted, &watch, [&late] { late.release(); });
        int waits = 0;
        connect(m_window->sizer(), &WindowSizer::waitingForFrame, &watch, [&waits] { ++waits; });
        const auto checkMeasured = [&] {
            for (const QMargins &m : std::as_const(measured)) {
                QVERIFY2(m == normalFrame,
                         qPrintable(QStringLiteral("a Fit measured the frame %1; a normal window's is %2")
                                        .arg(describeFrame(m), describeFrame(normalFrame))));
            }
        };
        STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        VP_TRY_FIT(fitted, !m_window->isMaximized(), 5000);
        if (afterTheCheck) {
            // The Fit, the save of the window's place after it and the check
            // after it run before the window manager's answer is heard.
            VP_TRY_FIT(fitted, !measured.isEmpty(), WindowSizer::kStateChangeTimeoutMs + 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->checkAfterFitPending() && !m_window->sizer()->savePending(),
                                     WindowSizer::kVerifyDelayMs + WindowSizer::kSaveDelayMs + 3000);
            QVERIFY(!late.released());
            late.release();
        }
        QTRY_VERIFY_WITH_TIMEOUT(late.released(), 5000);
        VP_TRY_FIT(fitted, !measured.isEmpty(), WindowSizer::kStateChangeTimeoutMs + 5000);
        STEP(checkMeasured());
        STEP(checkFittedAutomatically(fitted, 1, {3840, 2160}));
        STEP(checkMeasured());
        // Heard by now, but for the frame given back just now.
        QTRY_COMPARE_WITH_TIMEOUT(frame(), normalFrame, 5000);
        // The frame remembered is the real one here: that the Fit waited
        // for the frame is what shows the wait.
        QVERIFY2(waits > 0, "the automatic Fit waited for a normal window's frame");
        // And the video area stays as Fit asked (the sizer's own check, a
        // second after the Fit, warns otherwise).
        QTest::qWait(WindowSizer::kSettleCheckMs);
#endif
    }

    // The wait itself, where the frame the window had when it was last
    // normal can't stand in for it: that frame is not the one the window
    // manager gives back. Here the window starts maximised with another
    // frame remembered (saved at another scaling, say), so only the frame
    // that comes back sizes the window right: 0.08 s after the state, inside
    // the wait's 0.2 s, or while the player itself is held up through all of
    // the wait (a busy computer drawing a 4K picture in software, as on
    // GitHub's machines once): Qt runs the overdue end of the wait before it
    // reads the frame that came meanwhile, and the Fit hears that first.
    // Without the wait, or with one shorter than that, or one that ends
    // without hearing what came, the Fit sizes the window by the remembered
    // frame (automaticFitWaitsForTheNormalFrame passes then: there the
    // remembered frame is the real one).
    //
    // Or the player goes on just long enough for the wait to run out, and is
    // held up again before Qt has handled the wait's end, while the frame
    // comes (the last row): the frame is in by the time the player goes on,
    // and the Fit hears it before it goes ahead without it. Qt sends the
    // calls queued for it before it reads what the window system sent, so
    // with the wait's end one queued call after its timer, the Fit went
    // ahead first and used the remembered frame (the second row on a
    // loaded computer, where the player only came back to the test after the
    // wait had run out: 14 test programs on 2 processors beside four busy
    // loops, about 1 run in 20).
    //
    // Held up, the player hears the frame once Qt's own thread that reads
    // the X server's events has taken it in: the test holds the player
    // until then, for a frame in by the time it goes on.
    void automaticFitWaitsForTheFrameItGetsBack_data()
    {
        QTest::addColumn<int>("afterStateMs");
        QTest::addColumn<int>("heldUpMs");
        QTest::addColumn<bool>("ranOutFirst");
        QTest::newRow("frame back 0.08 s after the state") << 80 << 0 << false;
        QTest::newRow("frame back while the player is held up past the wait")
            << -1 << WindowSizer::kFrameWaitMs + 150 << false;
        QTest::newRow("frame back once the wait has run out, before its end is handled")
            << -1 << WindowSizer::kFrameWaitMs + 150 << true;
    }

    void automaticFitWaitsForTheFrameItGetsBack()
    {
#ifndef VP_HAVE_XCB
        VP_SKIP("plays an X11 window manager that gives the frame back late: Linux only");
#else
        QFETCH(int, afterStateMs);
        QFETCH(int, heldUpMs);
        QFETCH(bool, ranOutFirst);
        if (QGuiApplication::platformName() != QLatin1String("xcb")
            || !qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            VP_SKIP("plays an X11 window manager: needs the X11 platform");
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^Fit: the (window system|video area)")));
        turnAutoFitOnAsThePersonDid();
        // A first start learns this window manager's frames, and closes
        // maximised.
        STEP(openWindow(true));
        if (!hasWindowManager()) {
            if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                QFAIL("openbox should frame the window here (VP_XVFB_WM=openbox)");
            VP_SKIP("needs a window manager that frames the window (VP_XVFB_WM=openbox)");
        }
        STEP(setUserGeometry());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QMargins normalFrame = windowFrame();
        bool ownFrame = false;
        STEP(maximiseWithItsOwnFrame(normalFrame, &ownFrame));
        if (!ownFrame)
            VP_SKIP("this window manager draws a maximised window with the frame of a normal one");
        m_window->close();
        cleanupWindow();

        // Remembered with a wider frame than this window manager's.
        sizing::WindowPlacement saved = sizing::loadPlacement(QSettings());
        QVERIFY(saved.isValid() && saved.maximized);
        QCOMPARE(saved.frameMargins, normalFrame);
        const QMargins remembered = normalFrame + QMargins(2, 6, 2, 2);
        saved.frameMargins = remembered;
        {
            QSettings settings;
            sizing::savePlacement(settings, saved);
        }

        STEP(openWindow(true));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && windowFrame() != normalFrame
                                     && !m_window->sizer()->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 3000);
        // Still maximised, nothing measured a normal frame since the start.
        QCOMPARE(sizing::loadPlacement(QSettings()).frameMargins, remembered);

        FitSpy fitted(m_window->sizer());
        QList<QMargins> measured;
        QObject watch;
        connect(m_window->sizer(), &WindowSizer::fitted, &watch,
                [&] { measured << m_window->sizer()->lastFit().frameMargins; });
        LateFrame late(m_window.get(), afterStateMs);
        int waits = 0;
        connect(m_window->sizer(), &WindowSizer::waitingForFrame, &watch, [&waits] { ++waits; });
        // The player resizes the window for the Fit alone: the check after
        // a monitor change, which also runs once the window is normal
        // again, leaves a window that a Fit is about to place alone. (Run
        // in the wait, it shrank the maximised geometry the window still
        // had, as if the screen had got smaller.)
        const OwnResizes resizes(m_window.get());
        if (heldUpMs > 0) {
            // Once the Fit waits, the window manager gives the frame back,
            // and the player is held up past the wait's end, outside the
            // event loop (as a long drawing of a picture holds it up): Qt
            // then has the wait's overdue end and the frame to handle at
            // once, and runs the timer first.
            XEventReader reader;
            QVERIFY2(reader.found(), "Qt's thread that reads the X server's events (QXcbEventQueue) is running");
            QEventLoop untilWaiting;
            connect(m_window->sizer(), &WindowSizer::waitingForFrame, &untilWaiting, &QEventLoop::quit);
            QTimer::singleShot(10000, &untilWaiting, [&untilWaiting] { untilWaiting.exit(1); });
            m_window->openFiles({alone(QStringLiteral("color_3840x2160.mp4"))});
            QVERIFY2(untilWaiting.exec() == 0, "the automatic Fit waits for a normal window's frame");
            QVERIFY(m_window->sizer()->fitWaitsForFrame());
            if (ranOutFirst) {
                // The wait runs out, and the player goes on just long
                // enough for Qt to run its timer, not the end it queues.
                QTest::qSleep(WindowSizer::kFrameWaitMs + 50);
                QElapsedTimer ranOut;
                ranOut.start();
                while (!m_window->sizer()->frameWaitRanOut() && m_window->sizer()->fitWaitsForFrame()
                       && ranOut.elapsed() < 10000)
                    QCoreApplication::processEvents();
                QVERIFY2(m_window->sizer()->frameWaitRanOut(), "the wait has run out, its end still to come");
            }
            late.release();
            QTest::qSleep(heldUpMs);
            // In by then: the X server has sent it (a round trip on the
            // window manager's connection), and Qt's reader has taken it
            // in, however long that thread had to wait.
            late.geometryNow();
            QVERIFY2(reader.waitUntilTakenIn(20000), "Qt's X event reader takes in the frame within 20 s");
            STEP(waitForPicture(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        } else {
            STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        }
        VP_TRY_FIT(fitted, !m_window->isMaximized(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(late.released(), 5000);
        VP_TRY_FIT(fitted, !measured.isEmpty(), WindowSizer::kStateChangeTimeoutMs + 5000);
        const auto checkMeasured = [&] {
            for (const QMargins &m : std::as_const(measured)) {
                QVERIFY2(m == normalFrame,
                         qPrintable(QStringLiteral("a Fit measured the frame %1; the one the window got back is %2 "
                                                   "(%3 remembered)")
                                        .arg(describeFrame(m), describeFrame(normalFrame),
                                             describeFrame(remembered))));
            }
        };
        STEP(checkMeasured());
        STEP(checkFittedAutomatically(fitted, 1, {3840, 2160}));
        STEP(checkMeasured());
        QCOMPARE(windowFrame(), normalFrame);
        QVERIFY2(waits > 0, "the automatic Fit waited for a normal window's frame");
        for (const QSize &size : resizes.sizes()) {
            QVERIFY2(size == m_window->sizer()->lastFit().geometry.size(),
                     qPrintable(QStringLiteral("the player resized the window to %1x%2 as well as for the Fit (%3)")
                                    .arg(size.width())
                                    .arg(size.height())
                                    .arg(describe(m_window->sizer()->lastFit().geometry))));
        }
#endif
    }

    // A window manager may draw a normal window with the frame it gives a
    // maximised one, where the frame remembered from the window when it
    // was last normal is another (remembered under another window manager,
    // or at another scaling): once the window system has placed the window
    // after it left maximised, and the window has kept still since, that
    // frame is a normal window's, the one a Fit uses and the one
    // remembered. Not before the window system has placed the window: its
    // answer may still be on its way, or be in but not yet heard (a busy
    // computer), and the frame of the state left, taken as a normal
    // window's then, sized the window wrong (automaticFitWaitsForTheNormal
    // Frame, held up past the save).
    void aFrameThatStaysCountsOnceTheWindowIsPlaced_data()
    {
        QTest::addColumn<bool>("placed");
        QTest::newRow("placed, with the maximised frame") << true;
        QTest::newRow("not placed yet") << false;
    }

    void aFrameThatStaysCountsOnceTheWindowIsPlaced()
    {
#ifndef VP_HAVE_XCB
        VP_SKIP("plays an X11 window manager that keeps a maximised window's frame: Linux only");
#else
        QFETCH(bool, placed);
        if (QGuiApplication::platformName() != QLatin1String("xcb")
            || !qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            VP_SKIP("plays an X11 window manager: needs the X11 platform");
        STEP(openWindow());
        if (!hasWindowManager()) {
            if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                QFAIL("openbox should frame the window here (VP_XVFB_WM=openbox)");
            VP_SKIP("needs a window manager that frames the window (VP_XVFB_WM=openbox)");
        }
        STEP(setUserGeometry());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QMargins normalFrame = windowFrame();
        const QSize normalSize = m_window->size();
        bool ownFrame = false;
        STEP(maximiseWithItsOwnFrame(normalFrame, &ownFrame));
        if (!ownFrame)
            VP_SKIP("this window manager draws a maximised window with the frame of a normal one");
        const QMargins maximisedFrame = windowFrame();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(m_window->sizer()->frameForFit(), normalFrame);

        // The window manager gives the window its normal geometry back with
        // the frame it had maximised: Qt hears neither until release().
        LateFrame late(m_window.get(), -1);
        late.giveBackFrame(maximisedFrame);
        m_window->showNormal();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isMaximized() && !m_window->sizer()->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 3000);
        if (placed) {
            // Once the window manager has made the window normal-sized on
            // the X server, with its geometry and frame Qt hears together.
            QTRY_VERIFY_WITH_TIMEOUT(late.geometryNow().isValid() && late.geometryNow().size() == normalSize, 5000);
            late.release();
            QTRY_VERIFY_WITH_TIMEOUT(m_window->size() == normalSize, 5000);
        } else {
            // The window manager's answer came, unheard.
            QTRY_VERIFY_WITH_TIMEOUT(late.held() > 0, 5000);
        }
        QCOMPARE(windowFrame(), maximisedFrame);
        // The window keeps still: the save after the last move, and the
        // check after leaving maximised, are done (the save may come again
        // after a move by that check).
        const auto settled = [this] {
            return !m_window->sizer()->savePending() && !m_window->sizer()->screenCheckPending();
        };
        QTRY_VERIFY_WITH_TIMEOUT(settled(), WindowSizer::kSaveDelayMs + WindowSizer::kScreenSettleMs + 3000);
        QTRY_VERIFY_WITH_TIMEOUT(settled(), WindowSizer::kSaveDelayMs + 3000);
        QCOMPARE(windowFrame(), maximisedFrame);
        if (placed) {
            QCOMPARE(m_window->sizer()->frameForFit(), maximisedFrame);
            QCOMPARE(sizing::loadPlacement(QSettings()).frameMargins, maximisedFrame);
        } else {
            QVERIFY2(m_window->sizer()->frameForFit() == normalFrame,
                     qPrintable(QStringLiteral("a Fit would use the frame %1, the maximised window's, before the "
                                               "window system placed the window; the normal one is %2")
                                    .arg(describeFrame(m_window->sizer()->frameForFit()), describeFrame(normalFrame))));
            QCOMPARE(sizing::loadPlacement(QSettings()).frameMargins, normalFrame);
        }
#endif
    }

    // A Fit from maximised, where the frame remembered from the window when
    // it was last normal is not the one the window manager gives back
    // (remembered at another scaling, say), and the window manager gives
    // the borders back late (LateFrame). The automatic Fit, which takes the
    // same way as Fit pressed, without the look for bars in the picture
    // first: on a busy computer that look took seconds, and the player's
    // own check of the window against the screen, meanwhile, ended the Fit
    // (the window the stand-in keeps at its maximised size counts as
    // larger than the screen).
    //
    // While the Fit waits for the frame: the frame's arrival ends the wait
    // there and then, and the Fit sizes the window by it. Checked as the
    // frame comes, not by the clock: right after the player has heard the
    // move or resize that brings it, nothing waits any more. (A wait that
    // only ran out still found the frame by then, and passed every other
    // check, only 0.2 s later.)
    //
    // Only after the Fit, which then had to size the window by the frame
    // remembered: the check after the Fit sees the window has other
    // borders than the Fit used, and fits once more with them, so the
    // window, frame included, is as large as the screen allows and on it.
    // Heard only after that check, the frame's arrival does the same: the
    // player looks for it until it comes (kFrameToComeMs).
    //
    // For the frame given back while the Fit waits, what decides is whether
    // the player heard it in time, inside the wait, not the clock: on a
    // busy computer it can hear it seconds after it was sent (16 copies of
    // this test on 2 processors), so a try where it came too late gets
    // another go. One in time that goes wrong fails at once. A frame given
    // back after the Fit is checked on every try, whenever it is heard:
    // those tries once took "heard after the check after the Fit" for too
    // late to tell, and so hid that the player then left the window wrong
    // (three such tries in a row failed on GitHub's machines).
    void fitUsesTheFrameItGetsBackWhenItComes_data()
    {
        QTest::addColumn<bool>("inTheWait");
        // How the frame remembered differs from the one the window manager
        // gives back.
        QTest::addColumn<QMargins>("rememberedMore");
        // The Fit button rather than the automatic Fit: it looks for bars
        // in the picture first, while the window leaves maximised.
        QTest::addColumn<bool>("button");
        // The frame comes back only this long after the check after the
        // Fit is done (-1: given back with the Fit). Heard after it, not
        // by chance: the rows without it may hear it before that check or
        // after it, as the computer goes.
        QTest::addColumn<int>("afterTheCheckMs");
        QTest::newRow("frame back while the Fit waits") << true << QMargins(2, 6, 2, 2) << false << -1;
        QTest::newRow("frame back only after the Fit, other than the one remembered")
            << false << QMargins(2, 6, 2, 2) << false << -1;
        // Remembered narrower than the one given back: the window fitted by
        // it reaches past the screen once the borders come back, and the
        // player's own check of the window against the screen
        // (kScreenSettleMs) ran first and shrank it a little, out of the
        // video's shape; the check after the Fit then took that resize for
        // the person's, and kept it, with a thin bar.
        QTest::newRow("frame back only after the Fit, narrower than the one remembered")
            << false << QMargins(-1, -6, -1, -2) << false << -1;
        // Heard only after the check after the Fit (on GitHub's machines
        // 0.6-0.8 s after openbox sent it, three times in a row): the
        // player's check of the window against the screen shrank the
        // window, frame included too large for the screen, out of the
        // video's shape (1889x1063 to 1883x1060), with a thin bar. Heard
        // after that check too, nothing looked again: the window, frame
        // included, reached past the screen's top and bottom. openbox gives
        // the frame back with the window where it is, so no move or resize
        // of the window says so. The frame's arrival now fits once more,
        // whenever it comes, while the window keeps the Fit's size and
        // place.
        QTest::newRow("frame back only after the check after the Fit, narrower than the one remembered")
            << false << QMargins(-1, -6, -1, -2) << false << 0;
        QTest::newRow("frame back a second after the check after the Fit, narrower than the one remembered")
            << false << QMargins(-1, -6, -1, -2) << false << 1000;
        // The same by the Fit button. Through its look for bars the
        // stand-in window manager keeps the window at its maximised size,
        // and the player's check against the screen once shrank that too,
        // under load: the Fit took it for the person's resize, and was
        // dropped.
        QTest::newRow("Fit button, frame back only after the Fit, narrower than the one remembered")
            << false << QMargins(-1, -6, -1, -2) << true << -1;
        QTest::newRow("Fit button, frame back only after the Fit, other than the one remembered")
            << false << QMargins(2, 6, 2, 2) << true << -1;
    }

    void fitUsesTheFrameItGetsBackWhenItComes()
    {
#ifndef VP_HAVE_XCB
        VP_SKIP("plays an X11 window manager that gives the frame back late: Linux only");
#else
        QFETCH(bool, inTheWait);
        QFETCH(QMargins, rememberedMore);
        QFETCH(bool, button);
        QFETCH(int, afterTheCheckMs);
        if (QGuiApplication::platformName() != QLatin1String("xcb")
            || !qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            VP_SKIP("plays an X11 window manager: needs the X11 platform");
        constexpr int kTries = 3;
        for (int attempt = 1; attempt <= kTries; ++attempt) {
            bool inTime = false;
            STEP(fitWithTheFrameGivenBackLate(inTheWait, rememberedMore, button, afterTheCheckMs, &inTime));
            if (inTime)
                return;
            qInfo("Try %d: the player heard the frame too late to tell; trying again", attempt);
            cleanup();
        }
        QFAIL("the player never heard the frame given back in time");
#endif
    }

    // After a Fit made without a normal window's frame (openbox gave it
    // back only after the Fit and its check), the player fits once more
    // when the frame comes, but only while the window keeps the Fit's size
    // and place (refitForLateFrame()). What the person does meanwhile wins:
    // a resize or move is theirs, and a new file of another size keeps the
    // window's size (Keep my size). With that guard taken out, every other
    // test here still passed (review of #435). The frame is held back until
    // the person has acted, and the player is seen still looking for it
    // then, so each row reaches the guard itself.
    //
    // Not fitted again, the window still ends on the screen: a Fit to a
    // 16:9 video spans the screen's height, its title bar at the screen's
    // top, placed by the frame remembered. openbox's own frame, a few
    // pixels taller, then put the title bar above the top, where nobody
    // can grab it, and nothing checked the window against the screen
    // again (review of #435, its third note). Now the frame's arrival does
    // (sizing::placedForNewFrame(), and the check for a window larger than
    // its screen), keeping the person's size.
    void whatThePersonDoesBeforeTheLateFrameWins_data()
    {
        lateFrameColumns();
        // The video fitted: a 2.39:1 film, spanning the screen's width.
        QTest::newRow("resized") << QStringLiteral("resize") << false;
        QTest::newRow("moved") << QStringLiteral("move") << false;
        // These end the look themselves (a state change): the frame that
        // comes after them is not the Fit's to finish.
        QTest::newRow("Fit undone") << QStringLiteral("undo") << false;
        QTest::newRow("maximised and back") << QStringLiteral("maximise and back") << false;
        // Nothing to fit again: the player said "fitting again" and so
        // skipped its own check of the window against the screen that once.
        QTest::newRow("new file of another size") << QStringLiteral("other file") << false;
    }

    void whatThePersonDoesBeforeTheLateFrameWins()
    {
        STEP(personActsBeforeTheLateFrame());
    }

    // The same after a Fit to a 16:9 video, which spans the screen's
    // height, its title bar at the screen's top. A function of its own, so
    // CI runs these rows beside the others (tst_window_size_openbox_*,
    // tests/CMakeLists.txt): together they took one process to 47 s there.
    void whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight_data()
    {
        lateFrameColumns();
        QTest::newRow("resized") << QStringLiteral("resize") << true;
        QTest::newRow("new file of another size") << QStringLiteral("other file") << true;
        // Moved by the person after such a Fit: with the new title bar the
        // window, as tall as the screen, counts as larger than it, and was
        // placed as after a monitor change: pulled back from where the
        // person put it, and shrunk (review of #443). The frame alone moves
        // the title bar back down, no more. Mostly past the screen's edge,
        // it counts as lost, and stays too: the person put it there.
        QTest::newRow("moved down") << QStringLiteral("move down") << true;
        QTest::newRow("moved past the right edge") << QStringLiteral("move right") << true;
        QTest::newRow("moved mostly past the right edge") << QStringLiteral("move far right") << true;
    }

    void whatThePersonDoesBeforeTheLateFrameWinsAtTheScreensHeight()
    {
        STEP(personActsBeforeTheLateFrame());
    }

    // The person moves the fitted window onto a second monitor, and that
    // monitor is unplugged as the frame comes: the window comes back onto
    // the monitor that is left. The frame alone keeps the person's place
    // (above), but not when the monitors changed too: only the check after
    // a monitor change (WindowSizer::onScreensChanged() and its
    // m_screensChanged) brings it back. With that guard broken (the flag
    // never set, or not read), every other test here passed and the window
    // stayed on the monitor that was gone, 191 px of it in sight (review of
    // #443). The unplug and the frame reach the player together: one comes
    // straight after the other, with no event heard between, as when a
    // laptop is undocked while the window manager redraws, so both fall in
    // the same wait of the check (WindowSizer::kScreenSettleMs) every time.
    // Two monitors side by side, Left and Right, both 1920 x 1080
    // (VP_XVFB_MONITORS; tests/CMakeLists.txt).
    void aMonitorUnpluggedAsTheLateFrameComesStillBringsTheWindowBack_data()
    {
        lateFrameColumns();
        QTest::newRow("unplugged just before the frame") << QStringLiteral("unplug before") << false;
        QTest::newRow("unplugged just after the frame") << QStringLiteral("unplug after") << false;
        QTest::newRow("unplugged just after the frame, title bar at the screen's top")
            << QStringLiteral("unplug after") << true;
    }

    void aMonitorUnpluggedAsTheLateFrameComesStillBringsTheWindowBack()
    {
        STEP(personActsBeforeTheLateFrame());
    }

private:
    static void lateFrameColumns()
    {
        QTest::addColumn<QString>("action");
        // The video fitted: a 2.39:1 film spans the screen's width, a
        // 16:9 one its height, with the title bar at the screen's top.
        QTest::addColumn<bool>("sixteenNine");
    }

    static QString xrandrTool() { return qEnvironmentVariable("VP_XRANDR", QStringLiteral("xrandr")); }

    static QScreen *screenNamed(const QString &name)
    {
        for (QScreen *s : QGuiApplication::screens())
            if (s->name() == name)
                return s;
        return nullptr;
    }

    // The monitor named in VP_XVFB_MONITORS ("Right:1920x1080+1920+0"),
    // plugged back in after a row that unplugged it. Not named there (a
    // display of one monitor): nothing to plug in.
    void plugBackIn(const QString &name)
    {
        if (screenNamed(name))
            return;
        QString geometry;
        const QStringList monitors = qEnvironmentVariable("VP_XVFB_MONITORS").split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString &m : monitors)
            if (m.startsWith(name + QLatin1Char(':')))
                geometry = m.mid(name.size() + 1);
        if (geometry.isEmpty())
            return;
        const QRegularExpressionMatch parts =
            QRegularExpression(QStringLiteral("^(\\d+)x(\\d+)\\+(\\d+)\\+(\\d+)$")).match(geometry);
        QVERIFY2(parts.hasMatch(), qPrintable(QStringLiteral("no monitor %1 in VP_XVFB_MONITORS").arg(name)));
        const int w = parts.captured(1).toInt(), h = parts.captured(2).toInt();
        // Sizes in mm at 96 dpi, as tests/tools/with-xvfb.sh sets them.
        const QString spec = QStringLiteral("%1/%2x%3/%4+%5+%6")
                                 .arg(w).arg(w * 254 / 960).arg(h).arg(h * 254 / 960)
                                 .arg(parts.captured(3), parts.captured(4));
        QCOMPARE(QProcess::execute(xrandrTool(), {QStringLiteral("--setmonitor"), name, spec, QStringLiteral("none")}), 0);
        QTRY_VERIFY_WITH_TIMEOUT(screenNamed(name), 3000);
    }

    // One row of the three functions above.
    void personActsBeforeTheLateFrame()
    {
#ifndef VP_HAVE_XCB
        VP_SKIP("plays an X11 window manager that gives the frame back late: Linux only");
#else
        QFETCH(QString, action);
        QFETCH(bool, sixteenNine);
        if (QGuiApplication::platformName() != QLatin1String("xcb")
            || !qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
            VP_SKIP("plays an X11 window manager: needs the X11 platform");
        const bool unplug = action.startsWith(QLatin1String("unplug"));
        const QString kLeft = QStringLiteral("Left"), kRight = QStringLiteral("Right");
        if (unplug) {
            STEP(plugBackIn(kRight));   // after a row that failed
            if (QGuiApplication::screens().size() != 2 || !screenNamed(kLeft) || !screenNamed(kRight)) {
                const QString why = QStringLiteral("needs the monitors Left and Right of tests/tools/with-xvfb.sh "
                                                   "(VP_XVFB_MONITORS), made with \"")
                                    + xrandrTool() + QStringLiteral("\"");
                if (qEnvironmentVariableIntValue("VP_REQUIRE_SCREENS"))
                    QFAIL(qPrintable(why));
                VP_SKIP(qPrintable(why));
            }
        }
        // A first start learns this window manager's frames, and closes
        // maximised; the frame remembered is narrower than openbox's, so
        // the frame given back late is another than the Fit's.
        STEP(openWindow(true));
        if (!hasWindowManager()) {
            if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                QFAIL("openbox should frame the window here (VP_XVFB_WM=openbox)");
            VP_SKIP("needs a window manager that frames the window (VP_XVFB_WM=openbox)");
        }
        STEP(setUserGeometry());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QMargins normalFrame = windowFrame();
        bool ownFrame = false;
        STEP(maximiseWithItsOwnFrame(normalFrame, &ownFrame));
        if (!ownFrame)
            VP_SKIP("this window manager draws a maximised window with the frame of a normal one");
        m_window->close();
        cleanupWindow();
        sizing::WindowPlacement saved = sizing::loadPlacement(QSettings());
        QVERIFY(saved.isValid() && saved.maximized);
        const QMargins remembered = normalFrame + QMargins(-1, -6, -1, -2);
        saved.frameMargins = remembered;
        {
            QSettings settings;
            sizing::savePlacement(settings, saved);
        }

        STEP(openWindow(true));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && windowFrame() != normalFrame
                                     && !m_window->sizer()->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 3000);
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        QList<QMargins> measured;   // the frame each Fit sized the window by
        QObject watch;
        connect(sizer, &WindowSizer::fitted, &watch, [&] { measured << sizer->lastFit().frameMargins; });
        LateFrame late(m_window.get(), -1);
        // A 2.39:1 film: as good as a 4K one here, at a quarter of the
        // pixels to decode and draw. For the screen's height, a small 16:9
        // one: Fit makes it as large.
        const QString film = QStringLiteral("color_1920x804.mp4"), sixteenNineFilm = QStringLiteral("color_640x360.mkv");
        if (sixteenNine)
            STEP(playAlone(sixteenNineFilm, {640, 360}));
        else
            STEP(playAlone(film, {1920, 804}));
        QVERIFY2(m_window->isMaximized(), "a new video keeps the window's size");
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, !measured.isEmpty(), WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 3000);
        // The check of the window against the screen that the Fit started
        // is done too: only the frame's arrival can start another.
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), WindowSizer::kScreenSettleMs + 3000);
        QVERIFY2(!late.released(), "the frame is still held back");
        QCOMPARE(measured.size(), 1);
        QCOMPARE(measured.first(), remembered);
        QVERIFY2(sizer->looksForLateFrame(), "the player looks for the frame still to come");
        const QRect fittedAt = m_window->geometry();
        const QRect available = m_window->screen()->availableGeometry();
        if (sixteenNine)
            QVERIFY2(m_window->frameGeometry().top() <= available.top() + 1,
                     qPrintable(QStringLiteral("the Fit put the title bar at %1, not the screen's top %2")
                                    .arg(m_window->frameGeometry().top())
                                    .arg(available.top())));

        // The person's turn, before the frame comes.
        if (action == QLatin1String("resize")) {
            m_window->resize(fittedAt.width() - 300, fittedAt.height() - 200);
            QTRY_VERIFY_WITH_TIMEOUT(m_window->size() != fittedAt.size(), 3000);
        } else if (action == QLatin1String("move")) {
            m_window->move(fittedAt.topLeft() + QPoint(-120, 40));
            QTRY_VERIFY_WITH_TIMEOUT(m_window->pos() != fittedAt.topLeft(), 3000);
        } else if (action.startsWith(QLatin1String("move "))) {
            const QPoint by = action == QLatin1String("move down") ? QPoint(0, 150)
                : action == QLatin1String("move right")            ? QPoint(200, 0)
                                                                   : QPoint(fittedAt.width() * 3 / 5, 0);
            m_window->setGeometry(fittedAt.translated(by));
            QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() == fittedAt.translated(by), 3000);
        } else if (unplug) {
            // Onto the other monitor, at the Fit's size.
            QCOMPARE(m_window->screen()->name(), kLeft);
            const QPoint by(screenNamed(kRight)->geometry().left() - screenNamed(kLeft)->geometry().left(), 0);
            m_window->setGeometry(fittedAt.translated(by));
            QTRY_VERIFY_WITH_TIMEOUT(m_window->geometry() == fittedAt.translated(by), 3000);
        } else if (action == QLatin1String("undo")) {
            QVERIFY(sizer->canUndoFit());
            m_window->undoFit();
            QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 3000);
        } else if (action == QLatin1String("maximise and back")) {
            m_window->showMaximized();
            QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && !sizer->stateChangePending(), 3000);
            m_window->showNormal();
            QTRY_VERIFY_WITH_TIMEOUT(!m_window->isMaximized() && !sizer->stateChangePending(), 3000);
        } else {
            if (sixteenNine)
                STEP(playAlone(film, {1920, 804}));
            else
                STEP(playAlone(sixteenNineFilm, {640, 360}));
            QCOMPARE(m_window->geometry(), fittedAt);   // Keep my size
        }
        const bool stateChanged = action == QLatin1String("undo") || action == QLatin1String("maximise and back");
        QVERIFY2(sizer->looksForLateFrame() != stateChanged,
                 stateChanged ? "a state change ends the look for the frame"
                              : "the player still looks for the frame when the person has acted");
        const QRect personAt = m_window->geometry();
        const bool maximisedThen = m_window->isMaximized();
        const int fits = int(measured.size());

        // The frame comes; the player hears it, and decides.
        const LogLines log;
        // Unplugged: the unplug and the frame one straight after the other,
        // with no event heard between (above).
        const auto unplugRight = [&] {
            QCOMPARE(QProcess::execute(xrandrTool(), {QStringLiteral("--delmonitor"), kRight}), 0);
        };
        if (action == QLatin1String("unplug before"))
            STEP(unplugRight());
        late.release();
        if (action == QLatin1String("unplug after"))
            STEP(unplugRight());
        if (unplug)
            QTRY_VERIFY_WITH_TIMEOUT(QGuiApplication::screens().size() == 1, 3000);
        if (stateChanged) {
            // Nothing to wait for: a look wrongly still on would refit
            // within its next round or two (kFrameToComePollMs).
            QTest::qWait(5 * WindowSizer::kFrameToComePollMs);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(!sizer->looksForLateFrame(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(windowFrame() == normalFrame, 3000);
            // The player's check of the window against the screen, which
            // the frame's arrival starts, and the window manager's move.
            QTRY_VERIFY_WITH_TIMEOUT(!sizer->screenCheckPending(), WindowSizer::kScreenSettleMs + 3000);
            QTest::qWait(200);   // what the window manager does with that
        }
        const QRect end = m_window->geometry();
        const QString why = QStringLiteral("fitted at %1, the person's %2, now %3 (frame %4 given back)")
                                .arg(describe(fittedAt), describe(personAt), describe(end), describeFrame(normalFrame));
        QVERIFY2(measured.size() == fits, qPrintable(QStringLiteral("fitted again: ") + why));
        QVERIFY2(m_window->isMaximized() == maximisedThen, qPrintable(why));
        if (!stateChanged) {
            // The title bar in reach, whatever the person did: on the
            // screen's available area, its whole height.
            const QRect seen = m_window->frameGeometry();
            QVERIFY2(seen.top() >= available.top(),
                     qPrintable(QStringLiteral("title bar %1 px above the screen's top %2: ")
                                    .arg(available.top() - seen.top())
                                    .arg(available.top())
                                + why));
            // Its monitor unplugged: back on the monitor left, as a start-up
            // places it, the picture whole on it. (Its side borders may lie
            // a pixel past the screen's edges, as after a Fit across its
            // width, and its bottom one a few below, as after a Fit to its
            // height.) With the guard broken, it stayed at 1729,143 there,
            // 191 px of it on the screen.
            if (unplug)
                QVERIFY2(available.contains(end),
                         qPrintable(QStringLiteral("picture %1 not on the monitor left %2: ")
                                        .arg(describe(end), describe(available))
                                    + why));
            // Resized smaller by the person: the whole window, frame
            // included, on the screen (it was, by the frame it was placed by).
            if (action == QLatin1String("resize"))
                QVERIFY2(available.contains(seen),
                         qPrintable(QStringLiteral("window %1 past the screen %2: ")
                                        .arg(describe(seen), describe(available))
                                    + why));
        }
        if (action == QLatin1String("resize") || action.startsWith(QLatin1String("move"))) {
            // openbox may move the window by the border's change as the
            // frame comes back, and the player by as much to keep the title
            // bar on the screen; it keeps the person's size, and their
            // place, however far past the screen's edges they moved it. (Moved, or
            // kept at the Fit's size for the new file, the window with
            // its real frame is a few pixels too tall for the screen, and
            // the player's check of the window against the screen may
            // shrink it to fit: that is not a Fit.)
            QVERIFY2(std::abs(end.width() - personAt.width()) <= 2 && std::abs(end.height() - personAt.height()) <= 2,
                     qPrintable(QStringLiteral("size not kept: ") + why));
            const QMargins change = normalFrame - remembered;
            QVERIFY2(std::abs(end.x() - personAt.x()) <= std::abs(change.left()) + 2
                         && std::abs(end.y() - personAt.y()) <= std::abs(change.top()) + 2,
                     qPrintable(QStringLiteral("place not kept: ") + why));
        }
        // Says only what it did: nothing fitted, so the check of the window
        // against the screen goes on.
        const QStringList said = log.matching(QRegularExpression(QStringLiteral("^Fit: .*; fitting again$")));
        QVERIFY2(said.isEmpty(), qPrintable(QStringLiteral("said \"%1\" and fitted nothing").arg(said.value(0))));
#endif
    }

private slots:
    // Rule 3: the size and place the user gave the window come back after a
    // restart, and still don't change when a file is opened.
    void userSizeIsRememberedAcrossRestarts()
    {
        STEP(openWindow());
        STEP(setUserGeometry(QPoint(37, 61), QSize(700, 430)));
        const QRect chosen = m_window->geometry();
        // Closed before the save delay has passed: closing saves it.
        m_window->close();
        const sizing::WindowPlacement saved = sizing::loadPlacement(QSettings());
        QCOMPARE(saved.geometry, chosen);
        // With its screen's corner, so it follows that screen if the
        // screens' positions change (a Mac closed with a display attached).
        QVERIFY(saved.hasScreenOrigin);
        QCOMPARE(saved.screenOrigin, QGuiApplication::primaryScreen()->geometry().topLeft());
        cleanupWindow();   // quit

        STEP(openWindow());
        QCOMPARE(m_window->geometry(), chosen);
        STEP(play("color_3840x2160.mp4", {3840, 2160}));
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), chosen);

        // Resized again while playing: that size is the one remembered.
        // (First let the save from opening the window go by, so only the
        // resize can save the new size.)
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        STEP(setUserGeometry(QPoint(90, 75), QSize(640, 470)));
        const QRect second = m_window->geometry();
        // Saved without quitting, once the window has kept still.
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, second);
        cleanupWindow();
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), second);
    }

    // Rule 4: after Fit, the fitted size is the remembered one.
    void fitIsRememberedAcrossRestarts()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        // (A first press looks for bars in the picture first: a moment.)
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        cleanupWindow();

        STEP(openWindow());
        const QRect restored = m_window->geometry();
        STEP(checkRestoredAfterFit(fit, restored));
        // And the next video, of another shape, keeps it (rule 1 again).
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTest::qWait(150);
        QCOMPARE(m_window->geometry(), restored);
        cleanupWindow();

        // A third start comes back exactly where the second one closed,
        // everywhere: nothing moves the window a little at each start.
        STEP(openWindow());
        QCOMPARE(m_window->geometry(), restored);
    }

    // The first-use walk of 14 December: Fit on a phone video made the
    // window tall and narrow, and every film after it (and the next start)
    // came small in that window, with no way back to the half screen it had
    // been set to but dragging its edges. A Fit by the button can be undone:
    // the bar offers Undo, Ctrl+Z (Cmd+Z) and the menu's Undo Fit put the
    // window back where the person had it, and that is remembered again.
    void fitCanBeUndone()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        STEP(play("color_720x1280.mp4", {720, 1280}));
        WindowSizer *sizer = m_window->sizer();
        QVERIFY(!sizer->canUndoFit());   // nothing fitted yet
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QVERIFY(undo);
        QVERIFY(!undo->isVisible());

        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = sizer->lastFit();
        QVERIFY(fit.valid);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QVERIFY2(m_window->geometry() != own, "the Fit changed nothing to undo");
        // The bar says what happened, with Undo beside it.
        QTRY_VERIFY(undo->isVisible());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Window fitted to the video"));
        QTRY_VERIFY(sizer->canUndoFit());
        // The fitted size is remembered for now (rule 4)...
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, fit.geometry);

        // ...until Undo: the window is back where the person had it, and
        // that is the one remembered.
        undo->click();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QVERIFY(!undo->isVisible());
        QVERIFY(!sizer->canUndoFit());
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry, own);
        // It stays: nothing fits it again (the check after a Fit).
        QTest::qWait(WindowSizer::kVerifyDelayMs + 200);
        QCOMPARE(m_window->geometry(), own);

        // Fitted for two films in a row (the window keeps the first one's
        // size for the second, as any new file): the way back is to the
        // person's own window, not to the first Fit's.
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 2, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        STEP(play("color_1920x804.mp4", {1920, 804}));
        QTRY_VERIFY(sizer->canUndoFit());   // still the first Fit's window
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 3, fitwait::kButtonMs);
        const QRect wide = sizer->lastFit().geometry;
        QVERIFY2(wide.size() != fit.geometry.size(), qPrintable(describe(wide)));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), wide, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        // The menu's Undo Fit, once the bar's offer has gone.
        QAction *menuUndo = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QLatin1String("Undo Fit") && a->shortcuts().isEmpty())
                menuUndo = a;
        }
        QVERIFY(menuUndo);
        m_window->controls()->hideUndo();
        QTRY_VERIFY(menuUndo->isEnabled());
        menuUndo->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QVERIFY(!menuUndo->isEnabled());

        // Fitted, then resized by the person: that size is theirs, and
        // there is nothing to undo; Undo and Ctrl+Z leave it be.
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 4, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(undo->isVisible());
        const QSize resized = sizing::steppedMinimum(QSize(700, 450), m_window->devicePixelRatioF(), sizeStep());
        m_window->resize(resized);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), resized, 5000);
        QTRY_VERIFY(!sizer->canUndoFit());
        QTRY_VERIFY(!undo->isVisible());   // the offer goes with it
        QVERIFY(!menuUndo->isEnabled());
        const QRect theirs = m_window->geometry();
        m_window->undoLast();
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), theirs);

        // Fitted, then the playlist cleared: the bar offers the list back.
        // Undo Fit from the menu leaves that offer, and Ctrl+Z after it
        // still brings the list back.
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 5, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        const int listed = m_window->playlist()->count();
        QVERIFY(listed > 0);
        m_window->clearPlaylist();
        QTRY_VERIFY(m_window->playlist()->isEmpty());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
        QTRY_VERIFY(menuUndo->isEnabled());
        menuUndo->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), theirs, 5000);
        QVERIFY(undo->isVisible());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
        m_window->undoLast();
        QTRY_COMPARE(m_window->playlist()->count(), listed);
    }

    // Ctrl+Z (Cmd+Z on a Mac) undoes a Fit, and a Fit from a maximised
    // window goes back to maximised, also when Fit was pressed again while
    // the window was leaving maximised.
    void undoFitByKeyAndFromMaximised()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        STEP(play("color_1920x804.mp4", {1920, 804}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        if (keysactive::activate(m_window.get()) != keysactive::How::None) {
            m_window->fitWindowToVideo();
            VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
            QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
            QTRY_VERIFY(sizer->canUndoFit());
            QTest::keySequence(m_window.get(), QKeySequence::Undo);
            QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
            QVERIFY(!sizer->canUndoFit());
        } else {
            qInfo("The window can't be made active here: Ctrl+Z not tried");
        }

        if (!hasWindowManager())
            VP_SKIP("No window manager: a window can't be maximised here");
        STEP(enterState(false));
        QVERIFY(m_window->isMaximized());
        const int before = fitted.count();
        // Pressed twice, the second while the first waits for the window to
        // leave maximised: Undo still goes back to maximised.
        m_window->fitWindowToVideo();
        QVERIFY(!sizer->canUndoFit());   // on its way
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, before + 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        QTest::qWait(WindowSizer::kVerifyDelayMs + 200);   // the check after a Fit from maximised
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QVERIFY(!m_window->isMaximized());
        QTRY_VERIFY(sizer->canUndoFit());
        m_window->undoFit();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        // Its normal size, for when it leaves maximised, is the person's.
        QTRY_COMPARE_WITH_TIMEOUT(m_window->normalGeometry().size(), own.size(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const sizing::WindowPlacement saved = sizing::loadPlacement(QSettings());
        QVERIFY(saved.maximized);
        QCOMPARE(saved.geometry.size(), own.size());
    }

    // Fitted, then the playlist cleared: both can be undone. Ctrl+Z
    // (Cmd+Z) takes what the bar offers, the newer one, first: the list,
    // with the window kept at the Fit's size; then the Fit.
    void ctrlZBringsBackAClearedListBeforeTheFit()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        m_window->openFiles({data("color_720x1280.mp4"), data("color_1920x804.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isVideoSizeSettled(), 10000);
        QTRY_VERIFY(m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"))->isEnabled());
        const QStringList listed = m_window->playlist()->files();
        QCOMPARE(listed.size(), 2);
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        // Pressed twice quickly: one way back, to the person's window.
        m_window->fitWindowToVideo();
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        const QRect fit = m_window->geometry();
        QVERIFY2(fit != own, "the Fit changed nothing to undo");
        m_window->clearPlaylist();
        QTRY_VERIFY(m_window->playlist()->isEmpty());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
        QAction *ctrlZ = undoKey();
        QVERIFY(ctrlZ);
        QCOMPARE(ctrlZ->text(), QStringLiteral("Undo Clear Playlist"));
        ctrlZ->trigger();
        QTRY_COMPARE(m_window->playlist()->files(), listed);
        QTest::qWait(200);
        QCOMPARE(m_window->geometry(), fit);   // the list alone
        QVERIFY(sizer->canUndoFit());
        QCOMPARE(ctrlZ->text(), QStringLiteral("Undo Fit"));
        ctrlZ->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QCOMPARE(m_window->playlist()->files(), listed);
        QVERIFY(!ctrlZ->isEnabled());
    }

    // The playlist cleared, a new file opened and Fit pressed, all within
    // the few seconds Undo is offered for the list: the Fit's Undo shows on
    // the bar, and taking it offers the list again, for the rest of its
    // own time. A double click on Undo undoes the Fit alone. The list comes
    // back in front of the file opened since.
    void aClearedListOutlivesAFitWithinItsOffer()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QVERIFY(undo);
        m_window->openFiles({data("color_1920x804.mp4"), data("color_720x1280.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isVideoSizeSettled(), 10000);
        const QStringList listed = m_window->playlist()->files();
        QElapsedTimer sinceClear;
        sinceClear.start();
        m_window->clearPlaylist();
        QTRY_VERIFY(m_window->playlist()->isEmpty());
        STEP(play("color_720x1280.mp4", {720, 1280}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        QTRY_VERIFY(m_window->controls()->isUndoShown());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Window fitted to the video"));
        QAction *ctrlZ = undoKey();
        QVERIFY(ctrlZ);
        QCOMPARE(ctrlZ->text(), QStringLiteral("Undo Fit"));
        // The rest needs the list's offer still running when the Fit's
        // Undo is taken, with room for the checks below.
        if (sinceClear.elapsed() > ControlBar::kUndoMs - 3000)
            VP_SKIP(qPrintable(QStringLiteral("this machine took %1 ms from the Clear to the Fit").arg(sinceClear.elapsed())));
        undo->click();
        undo->click();   // a double click
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QVERIFY(!sizer->canUndoFit());
        QTRY_VERIFY(m_window->controls()->isUndoShown());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
        QCOMPARE(m_window->playlist()->count(), 1);   // the double click's second press took nothing
        QCOMPARE(ctrlZ->text(), QStringLiteral("Undo Clear Playlist"));
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        undo->click();
        QTRY_COMPARE(m_window->playlist()->count(), 3);
        QCOMPARE(m_window->playlist()->files().mid(0, 2), listed);
        QCOMPARE(QFileInfo(m_window->playlist()->files().at(2)).fileName(), QStringLiteral("color_720x1280.mp4"));
        QVERIFY(!m_window->controls()->isUndoShown());
        QCOMPARE(m_window->geometry(), own);
    }

    // ... but not beyond its own time: taken after the list's offer has run
    // out, the Fit's Undo puts the window back, and nothing else comes back.
    void aClearedListsOfferEndsInItsOwnTimeUnderAFit()
    {
        uitiming::setScaleForTests(0.5);   // 4 s offers
        const auto restoreScale = qScopeGuard([] { uitiming::setScaleForTests(1.0); });
        const int offerMs = uitiming::ms(ControlBar::kUndoMs);
        STEP(openWindow());
        STEP(setUserGeometry());
        const QRect own = m_window->geometry();
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        m_window->openFiles({data("color_1920x804.mp4"), data("color_720x1280.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isVideoSizeSettled(), 10000);
        QElapsedTimer sinceClear;
        sinceClear.start();
        m_window->clearPlaylist();
        STEP(play("color_720x1280.mp4", {720, 1280}));
        // Fit late in the list's offer, so the Fit's own (which a coarse
        // timer may end up to 5 % early) lasts well past the list's.
        if (sinceClear.elapsed() > offerMs - 1200)
            VP_SKIP(qPrintable(QStringLiteral("this machine took %1 ms to open a file").arg(sinceClear.elapsed())));
        QTest::qWait(int(offerMs - 1500 - sinceClear.elapsed()));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_VERIFY(sizer->canUndoFit());
        QTRY_VERIFY(m_window->controls()->isUndoShown());
        const qint64 fittedAt = sinceClear.elapsed();
        if (fittedAt > offerMs - 200)
            VP_SKIP(qPrintable(QStringLiteral("this machine took %1 ms from the Clear to the Fit").arg(fittedAt)));
        // The list's offer over, the Fit's not.
        QTest::qWait(int(offerMs + 300 - sinceClear.elapsed()));
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Window fitted to the video"));
        QVERIFY(m_window->controls()->isUndoShown());
        undo->click();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), own, 5000);
        QTest::qWait(200);
        QVERIFY(!m_window->controls()->isUndoShown());
        QAction *ctrlZ = undoKey();
        QVERIFY(ctrlZ);
        QVERIFY(!ctrlZ->isEnabled());
        ctrlZ->trigger();
        m_window->undoLast();
        QTest::qWait(200);
        QCOMPARE(m_window->playlist()->count(), 1);
        QCOMPARE(m_window->geometry(), own);
    }

    // The same, with the Fit's own way back ended by the person: the list
    // cleared, a file opened and fitted within the list's offer, then the
    // window resized. The Fit can no longer be undone, and the list is
    // offered again, for the rest of its own time, not a fresh offer from
    // the resize; after that Ctrl+Z brings nothing back.
    void aResizeAfterTheFitOffersTheClearedListForTheRestOfItsTime()
    {
        uitiming::setScaleForTests(0.5);   // 4 s offers
        const auto restoreScale = qScopeGuard([] { uitiming::setScaleForTests(1.0); });
        const int offerMs = uitiming::ms(ControlBar::kUndoMs);
        STEP(openWindow());
        STEP(setUserGeometry());
        m_window->openFiles({data("color_1920x804.mp4"), data("color_720x1280.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isVideoSizeSettled(), 10000);
        QElapsedTimer sinceClear;
        sinceClear.start();
        m_window->clearPlaylist();
        STEP(play("color_720x1280.mp4", {720, 1280}));
        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, fitted.count() >= 1, fitwait::kButtonMs);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), sizer->lastFit().geometry, 5000);
        QTRY_VERIFY(sizer->canUndoFit());
        QTRY_VERIFY(m_window->controls()->isUndoShown());
        // A second after the Fit, with room for the checks below: a fresh
        // offer from the resize would then outlast the list's own by that.
        if (sinceClear.elapsed() > offerMs - 2000)
            VP_SKIP(qPrintable(QStringLiteral("this machine took %1 ms from the Clear to the Fit").arg(sinceClear.elapsed())));
        QTest::qWait(1000);
        const QRect fit = m_window->geometry();
        m_window->setGeometry(fit.adjusted(0, 0, -60, -40));
        QTRY_VERIFY(!sizer->canUndoFit());
        QTRY_COMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));
        QVERIFY(m_window->controls()->isUndoShown());
        QAction *ctrlZ = undoKey();
        QVERIFY(ctrlZ);
        QCOMPARE(ctrlZ->text(), QStringLiteral("Undo Clear Playlist"));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controls()->isUndoShown(), offerMs + 2000);
        const qint64 endedAt = sinceClear.elapsed();
        QVERIFY2(endedAt < offerMs + 600,
                 qPrintable(QStringLiteral("the list's offer ended %1 ms after the Clear, not about %2")
                                .arg(endedAt).arg(offerMs)));
        QVERIFY(!ctrlZ->isEnabled());
        m_window->undoLast();
        QTest::qWait(200);
        QCOMPARE(m_window->playlist()->count(), 1);
    }

    // A Fit at the window's minimum size (a very wide strip: its height is
    // the minimum) comes back as it was after a restart. On X11 at 150 % and
    // 175 % that height, 150, is an odd number of physical pixels, which the
    // window manager makes only on steps moved to it: the restart must not
    // round it up to the minimum moved for the steps of the window's first
    // size (152 at 150 %).
    void fitAtTheMinimumSizeIsRememberedAcrossRestarts()
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_3200x40.mp4", {3200, 40}));
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid);
        QCOMPARE(fit.geometry.height(), m_window->sizer()->lastFitRequest().minimumSize.height());
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        qInfo("Fit at the minimum height: %dx%d, %dx%d physical", fit.geometry.width(), fit.geometry.height(),
              qRound(fit.geometry.width() * m_window->devicePixelRatioF()),
              qRound(fit.geometry.height() * m_window->devicePixelRatioF()));
        m_window->sizer()->flush();
        cleanupWindow();

        STEP(openWindow());
        // Across the whole screen's width (a small screen), its frame can't
        // fit under Wine (shrunkAcrossByHiddenFrame()).
        STEP(checkRestoredAfterFit(fit, m_window->geometry(), true));
    }

    // The playlist comes back open or closed as the person left it, as the
    // app starts (useAppDefaults()). The open panel takes its part of the
    // window beside the picture, so with the window back at its size, the
    // picture is back at its size too: a window fitted with the playlist
    // open comes back with the picture bar-free beside it, and one closed
    // comes back with the picture filling the window. Bringing the panel
    // back resizes and fits nothing, and the keyboard stays on the video.
    // Closed at a first start.
    void playlistComesBackAsLeft()
    {
        // A first start: closed, the picture the whole window.
        STEP(openWindow(true));
        QVERIFY2(!m_window->playlistPanel()->isVisible(), "closed at a first start");
        QCOMPARE(m_video->size(), m_window->size());

        // Opened, and the window fitted to a film beside it.
        STEP(setUserGeometry());
        STEP(playAlone(QStringLiteral("color_1920x804.mp4"), {1920, 804}));
        m_window->togglePlaylist();
        QVERIFY(m_window->playlistPanel()->isVisible());
        {
            FitSpy fitted(m_window->sizer());
            m_window->fitWindowToVideo();
            VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        }
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        QTRY_COMPARE(m_video->size(), fit.videoArea);
        m_window->sizer()->flush();
        cleanupWindow();   // quit

        // Back open, the window at the fitted size, the picture's part of it
        // the size Fit gave it, and no bar round the film.
        STEP(openWindow(true));
        STEP(checkPanelRestored(true));
        const QRect restored = m_window->geometry();
        // The film beside the panel fits the whole screen's width, so its
        // frame can't fit under Wine either (shrunkAcrossByHiddenFrame()).
        STEP(checkRestoredAfterFit(fit, restored, true));
        const bool exact = restored == fit.geometry;   // (not under Wine's window manager)
        if (exact)
            QCOMPARE(m_video->size(), fit.videoArea);
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_1920x804.mp4"), {1920, 804}));
            QTest::qWait(150);
            QCOMPARE(fitted.count(), 0);   // Keep my size: nothing fitted it
        }
        QCOMPARE(m_window->geometry(), restored);
        STEP(checkPanelRestored(true));
        if (exact) {
            QCOMPARE(m_video->size(), fit.videoArea);
            checkNoBarsDrawn({1920, 804}, fit.framebuffer);
            if (QTest::currentTestFailed())
                return;
        }

        // Closed, at a size the person gave it: back closed, at that size,
        // the picture the whole window.
        m_window->togglePlaylist();
        QVERIFY(!m_window->playlistPanel()->isVisible());
        STEP(setUserGeometry(QPoint(70, 80), QSize(720, 450)));
        const QRect chosen = m_window->geometry();
        cleanupWindow();   // quit (closing saves the size)

        STEP(openWindow(true));
        STEP(checkPanelRestored(false));
        QCOMPARE(m_window->geometry(), chosen);
        QCOMPARE(m_video->size(), chosen.size());
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
            QTest::qWait(150);
            QCOMPARE(fitted.count(), 0);
        }
        QCOMPARE(m_window->geometry(), chosen);
        QCOMPARE(m_video->size(), chosen.size());

        // Opened again at that size, and quit: back open, the picture's part
        // as it was.
        m_window->togglePlaylist();
        QTRY_COMPARE(m_video->width(), chosen.width() - MainWindow::kPanelWidth);
        const QSize picture = m_video->size();
        cleanupWindow();

        STEP(openWindow(true));
        STEP(checkPanelRestored(true));
        QCOMPARE(m_window->geometry(), chosen);
        QCOMPARE(m_video->size(), picture);
        // Keep my size with the panel back open too: a film of a shape far
        // from the picture's part of the window (narrower than tall there)
        // is scaled into it, and nothing fits the window to it. A restore
        // that turned on the automatic Fit would fit it.
        {
            FitSpy fitted(m_window->sizer());
            STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
            QTest::qWait(300);
            QCOMPARE(fitted.count(), 0);
        }
        QCOMPARE(m_window->geometry(), chosen);
        QCOMPARE(m_video->size(), picture);

        // A window under twice the panel's width, the panel open (half of
        // the window there): Fit places the panel itself, at the full width
        // it has in the fitted window, and only does that right when the
        // size logic knows the panel is open. Measured on screen alone, the
        // narrower panel would leave the fitted picture too wide for its
        // part once the panel grows back, with bars. So after a restart in
        // that window, Fit makes the picture's part bar-free beside the
        // panel at its full width.
        STEP(setUserGeometry(QPoint(70, 80), QSize(2 * MainWindow::kPanelWidth - 80, 400)));
        const QRect narrow = m_window->geometry();
        QVERIFY2(narrow.width() < 2 * MainWindow::kPanelWidth, qPrintable(describe(narrow)));
        QTRY_VERIFY(m_window->playlistPanel()->width() < MainWindow::kPanelWidth);
        cleanupWindow();   // quit (closing saves the size)

        STEP(openWindow(true));
        STEP(checkPanelRestored(true));
        QCOMPARE(m_window->geometry(), narrow);
        QVERIFY(m_window->playlistPanel()->width() < MainWindow::kPanelWidth);
        STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        STEP(fitAndCheckNoBars({3840, 2160}));
        QVERIFY2(m_window->width() >= 2 * MainWindow::kPanelWidth, qPrintable(describe(m_window->geometry())));
        STEP(checkPanelRestored(true));   // the panel at its full width beside it

        // A plain window (tests of the window alone) keeps the panel closed,
        // whatever the app's last start left.
        cleanupWindow();
        STEP(openWindow());
        QVERIFY(!m_window->playlistPanel()->isVisible());
    }

private:
    /// Called by a helper just before its QFAIL or QSKIP: STEP then ends the
    /// test function too.
    void stop() { m_stopped = true; }

    /// A window drawn the app's way (`direct`: mpv in its own window, the
    /// controls laid over it) or by Qt alone, at the user's size, paused on
    /// a solid-colour picture with the controls shown: the buttons at the
    /// bar's right end as they are on the screen, in physical pixels. The
    /// window is closed again.
    void controlsOnScreen(bool direct, QImage &out, QSize &size)
    {
        const QByteArray before = qgetenv("VP_VIDEO_DIRECT");
        if (direct)
            qunsetenv("VP_VIDEO_DIRECT");
        else
            qputenv("VP_VIDEO_DIRECT", "0");
        openWindow();
        if (before.isNull())
            qunsetenv("VP_VIDEO_DIRECT");
        else
            qputenv("VP_VIDEO_DIRECT", before);
        if (QTest::currentTestFailed() || m_stopped)
            return;
        // Odd logical sizes: at 150 % the bar and its buttons then start
        // half-way between two physical pixels.
        STEP(setUserGeometry(QPoint(40, 60), QSize(821, 381)));
        size = m_window->size();
        STEP(play(QStringLiteral("color_640x360.mkv"), {640, 360}));
        // The pointer away from the window: no button lit up under it.
        const QRect frame = m_window->frameGeometry();
        const QRect screen = m_window->screen()->geometry();
        for (const QPoint &corner : {screen.bottomRight(), screen.topLeft(), screen.bottomLeft(), screen.topRight()}) {
            if (!frame.contains(corner)) {
                QCursor::setPos(m_window->screen(), corner);
                break;
            }
        }
        m_window->player()->pause();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isPaused(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controlsShown() && m_window->controls()->isVisible(), 5000);
        if (direct) {
            QTRY_VERIFY_WITH_TIMEOUT(m_video->isDirect() && m_video->hasOverlay(), 5000);
        } else {
            QTest::qWait(500);
            QVERIFY(!m_video->isDirect());
        }
        QTest::qWait(800);   // the controls' fade in, on the screen
        const auto *fit = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(fit);
        const ControlBar *bar = m_window->controls();
        const qreal dpr = m_window->devicePixelRatioF();
        // From the Fit button to the bar's right end, in the window's
        // physical pixels.
        const QPoint from = fit->mapTo(m_window.get(), QPoint(0, 0));
        const QPoint to(bar->mapTo(m_window.get(), QPoint(bar->width(), 0)).x(), from.y() + fit->height());
        const QRect logical = QRect(from, to).adjusted(-2, -2, 2, 2);
        const QRect physical(QPoint(qFloor(logical.left() * dpr), qFloor(logical.top() * dpr)),
                             QPoint(qCeil((logical.right() + 1) * dpr) - 1, qCeil((logical.bottom() + 1) * dpr) - 1));
        const QImage shot =
            m_window->screen()->grabWindow(m_window->winId()).toImage().convertToFormat(QImage::Format_RGB32);
        const QRect inside = physical & shot.rect();
        QVERIFY2(inside.width() > physical.width() / 2 && inside.height() > physical.height() / 2,
                 qPrintable(QStringLiteral("the buttons at %1 lie outside the window's %2x%3 physical px")
                                .arg(describe(physical)).arg(shot.width()).arg(shot.height())));
        out = shot.copy(inside);
        cleanupWindow();
    }

    void cleanupWindow()
    {
        m_video = nullptr;
        m_window.reset();
    }

#ifdef VP_HAVE_XCB
    /// One try of fitUsesTheFrameItGetsBackWhenItComes: `inTime` is false
    /// if the player heard the frame too late for the try to tell (only
    /// for a frame given back while the Fit waits: given back after the
    /// Fit, it is heard in time whenever it comes).
    void fitWithTheFrameGivenBackLate(bool inTheWait, const QMargins &rememberedMore, bool button,
                                      int afterTheCheckMs, bool *inTime)
    {
        *inTime = false;
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^Fit: the (window system|video area)")));
        if (!button)
            turnAutoFitOnAsThePersonDid();
        // A first start learns this window manager's frames, and closes
        // maximised.
        STEP(openWindow(true));
        if (!hasWindowManager()) {
            if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                QFAIL("openbox should frame the window here (VP_XVFB_WM=openbox)");
            stop();   // the caller skips too, and tries no more
            VP_SKIP("needs a window manager that frames the window (VP_XVFB_WM=openbox)");
        }
        STEP(setUserGeometry());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->savePending(), WindowSizer::kSaveDelayMs + 2000);
        const QMargins normalFrame = windowFrame();
        bool ownFrame = false;
        STEP(maximiseWithItsOwnFrame(normalFrame, &ownFrame));
        if (!ownFrame) {
            stop();
            VP_SKIP("this window manager draws a maximised window with the frame of a normal one");
        }
        m_window->close();
        cleanupWindow();

        // Remembered with other borders than this window manager's.
        sizing::WindowPlacement saved = sizing::loadPlacement(QSettings());
        QVERIFY(saved.isValid() && saved.maximized);
        QCOMPARE(saved.frameMargins, normalFrame);
        const QMargins remembered = normalFrame + rememberedMore;
        QVERIFY2(remembered.left() >= 0 && remembered.top() > 0 && remembered.right() >= 0 && remembered.bottom() >= 0,
                 qPrintable(QStringLiteral("this window manager's frame %1 leaves room for the one remembered")
                                .arg(describeFrame(normalFrame))));
        saved.frameMargins = remembered;
        {
            QSettings settings;
            sizing::savePlacement(settings, saved);
        }

        // Back maximised: nothing measured a normal frame since the start.
        STEP(openWindow(true));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->isMaximized() && windowFrame() != normalFrame
                                     && !m_window->sizer()->stateChangePending(),
                                 WindowSizer::kStateChangeTimeoutMs + 3000);
        QCOMPARE(sizing::loadPlacement(QSettings()).frameMargins, remembered);

        WindowSizer *sizer = m_window->sizer();
        FitSpy fitted(sizer);
        QList<QMargins> measured;   // the frame each Fit sized the window by
        QObject watch;
        connect(sizer, &WindowSizer::fitted, &watch, [&] { measured << sizer->lastFit().frameMargins; });
        LateFrame late(m_window.get(), -1);
        int waits = 0;
        QElapsedTimer waiting;
        connect(sizer, &WindowSizer::waitingForFrame, &watch, [&] {
            ++waits;
            waiting.start();
            if (inTheWait) {
                late.release();
                // A round trip on the window manager's connection: the X
                // server has handled the frame's news, and sent it to Qt.
                late.geometryNow();
            }
        });
        const bool afterTheCheck = afterTheCheckMs >= 0;
        if (!inTheWait && !afterTheCheck)
            connect(sizer, &WindowSizer::fitted, &watch, [&late] { late.release(); });
        // Given back afterTheCheckMs after the check after the Fit is done.
        QTimer afterCheck;
        afterCheck.setInterval(10);
        QElapsedTimer sinceCheck;
        connect(&afterCheck, &QTimer::timeout, &watch, [&] {
            if (sizer->checkAfterFitPending())
                return;
            if (!sinceCheck.isValid())
                sinceCheck.start();
            if (sinceCheck.elapsed() < afterTheCheckMs)
                return;
            afterCheck.stop();
            late.release();
        });
        if (afterTheCheck)
            connect(sizer, &WindowSizer::fitted, &watch, [&] {
                if (!late.released())
                    afterCheck.start();
            });
        // As Qt is about to hear the window's geometry, and with it its
        // frame, for the first time since the stand-in gave the frame back:
        // whether the check after the Fit is still to come, and then reads
        // the frame given back.
        bool givenBackHeard = false;
        bool checkToComeThen = false;
        const ConfigureHeard givenBack(
            m_window.get(), [&late] { return late.released(); },
            [&] {
                givenBackHeard = true;
                checkToComeThen = sizer->checkAfterFitPending();
            });
        // The first move or resize the player hears with the frame given
        // back, as the player measures it then (this filter, installed
        // after the player's, sees each event before it): whether the Fit
        // still waited for it, and on the player's next turn, whether
        // anything still waits.
        bool heard = false;
        bool waitedThen = false;
        bool inTheWaitThen = false;
        qint64 heardAfterMs = -1;
        bool checkedAfterIt = false;
        bool stillWaitingAfterIt = false;
        const auto onMoveOrResize = [&] {
            if (heard || !late.released() || windowFrame() != normalFrame)
                return;
            heard = true;
            waitedThen = sizer->fitWaitsForFrame();
            // Before the wait ran out: after, the end of the wait would
            // find the frame too.
            inTheWaitThen = waitedThen && !sizer->frameWaitRanOut();
            heardAfterMs = waiting.isValid() ? waiting.elapsed() : -1;
            QMetaObject::invokeMethod(
                &watch,
                [&] {
                    checkedAfterIt = true;
                    stillWaitingAfterIt = sizer->fitWaitsForFrame();
                },
                Qt::QueuedConnection);
        };
        const EventWatch moves(m_window.get(), QEvent::Move, onMoveOrResize);
        const EventWatch resizes(m_window.get(), QEvent::Resize, onMoveOrResize);

        // The video's automatic Fit leaves maximised, or the Fit button.
        STEP(playAlone(QStringLiteral("color_3840x2160.mp4"), {3840, 2160}));
        if (button) {
            QVERIFY2(m_window->isMaximized(), "a new video keeps the window's size");
            m_window->fitWindowToVideo();
        }
        VP_TRY_FIT(fitted, !m_window->isMaximized(), 5000);
        VP_TRY_FIT(fitted, !measured.isEmpty(),
                   WindowSizer::kStateChangeTimeoutMs + (button ? fitwait::kButtonMs : 5000));
        QVERIFY2(waits > 0, "the Fit waited for a normal window's frame");
        QTRY_VERIFY_WITH_TIMEOUT(late.released(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(givenBackHeard, 5000);
        if (inTheWait)
            QTRY_VERIFY_WITH_TIMEOUT(heard && checkedAfterIt, 5000);
        else
            QTRY_VERIFY2_WITH_TIMEOUT(measured.size() >= 2,
                                      qPrintable(QStringLiteral("the window got the frame %1 back after a Fit by the "
                                                                "frame %2 (%3), and was not fitted again with it")
                                                     .arg(describeFrame(normalFrame), describeFrame(remembered),
                                                          checkToComeThen ? "heard before the check after the Fit"
                                                                          : "heard after the check after the Fit")),
                                      5000);
        // The check after the Fit has run (it may fit again), and its Fit's
        // own check too.
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 3000);
        QStringList fits;
        for (const QMargins &m : std::as_const(measured))
            fits << describeFrame(m);
        qInfo("Fits by the frames %s (%s remembered, %s given back); %s",
              qPrintable(fits.join(QStringLiteral(", "))), qPrintable(describeFrame(remembered)),
              qPrintable(describeFrame(normalFrame)),
              inTheWait ? qPrintable(QStringLiteral("the frame heard %1 ms into the wait, %2")
                                         .arg(heardAfterMs)
                                         .arg(inTheWaitThen ? "inside the wait"
                                              : waitedThen  ? "the wait run out"
                                                            : "the Fit not waiting"))
                        : checkToComeThen ? "heard before the check after the Fit"
                                          : "heard after the check after the Fit");
        if (inTheWait) {
            if (!inTheWaitThen)
                return;
            QVERIFY2(!stillWaitingAfterIt,
                     "the Fit still waited for the frame after the player heard the window get it: the frame's arrival "
                     "did not end the wait");
            QCOMPARE(measured.size(), 1);
        } else {
            // Whenever the frame came: before the check after the Fit, that
            // check fits again with it; after it, its arrival does.
            if (afterTheCheck)
                QVERIFY2(!checkToComeThen, "the frame was given back once the check after the Fit was done");
            QVERIFY2(measured.size() == 2,
                     qPrintable(QStringLiteral("the window got the frame %1 back after a Fit by the frame %2: it was "
                                               "fitted %3 time(s) in all, not once more with the frame it got")
                                    .arg(describeFrame(normalFrame), describeFrame(remembered))
                                    .arg(measured.size())));
            QCOMPARE(measured.first(), remembered);
        }
        *inTime = true;
        QCOMPARE(measured.last(), normalFrame);
        STEP(checkFittedAutomatically(fitted, int(measured.size()), {3840, 2160}));
        QCOMPARE(windowFrame(), normalFrame);
    }
#endif

    /// resizeRightAfterFitIsKept(): Fit from full screen or maximised, then
    /// the user resizes at once. `inTime` is false (and nothing is checked)
    /// if the resize reached the window only after the check.
    void resizeRightAfterFit(bool fullScreen, bool *inTime)
    {
        STEP(openWindow());
        STEP(setUserGeometry());
        STEP(play("color_1920x804.mp4", {1920, 804}));
        STEP(enterState(fullScreen));
        WindowSizer *sizer = m_window->sizer();

        // The user resizes at once, to a size of neither the window's past
        // nor the fit. (A window manager may round it: at 150 % on Linux
        // to even physical pixels.)
        const QSize asked(600, 350);
        const auto closeTo = [](QSize a, QSize b) {
            return qAbs(a.width() - b.width()) <= 2 && qAbs(a.height() - b.height()) <= 2;
        };
        QObject scope;   // ends the connections below with this function
        FitSpy fitted(sizer);
        QElapsedTimer sinceFit;
        connect(sizer, &WindowSizer::fitted, &scope, [&] {
            sinceFit.start();
            QTimer::singleShot(0, &scope, [&] { m_window->resize(asked); });
        });
        qint64 resizedAfter = -1;
        bool checkWaiting = false;
        EventWatch resized(m_window.get(), QEvent::Resize, [&] {
            if (resizedAfter < 0 && closeTo(m_window->size(), asked)) {
                resizedAfter = sinceFit.elapsed();
                checkWaiting = sizer->checkAfterFitPending();
            }
        });
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, WindowSizer::kStateChangeTimeoutMs + fitwait::kButtonMs);
        QTRY_VERIFY_WITH_TIMEOUT(resizedAfter >= 0, 5000);
        qInfo("Resized %lld ms after the Fit, %s the check", static_cast<long long>(resizedAfter),
              checkWaiting ? "before" : "after");
        if (!checkWaiting)
            return;
        *inTime = true;

        // Past the check (it fits again at once, if it does).
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        QTest::qWait(100);
        const QSize mine = m_window->size();
        QVERIFY2(closeTo(mine, asked), qPrintable(QStringLiteral("%1x%2").arg(mine.width()).arg(mine.height())));
        QCOMPARE(fitted.count(), 1);   // not fitted again
        QVERIFY(!m_window->isFullScreen() && !m_window->isMaximized());
        QTRY_VERIFY_WITH_TIMEOUT(!sizer->savePending(), WindowSizer::kSaveDelayMs + 2000);
        QCOMPARE(m_window->size(), mine);
        QCOMPARE(sizing::loadPlacement(QSettings()).geometry.size(), mine);   // and remembered
    }

    /// `asApp`: with the app's own defaults, as main.cpp starts it (the
    /// automatic Fit as its setting says, off until the person turns it on;
    /// a file opened alone brings its folder's files).
    /// `drawnInFull`: with mpv's whole renderer where there is a graphics
    /// chip, as the app draws (a VR video's flat view is a shader of it).
    void openWindow(bool asApp = false, bool drawnInFull = false)
    {
        m_window = std::make_unique<MainWindow>();
        if (asApp)
            m_window->useAppDefaults();
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Software OpenGL (CI machines) draws black frames without it.
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        // Keep each short clip on screen as long as a check needs it.
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        m_video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(m_video);
        signalwait::Until started;
        started.on(m_video, &MpvVideoWidget::ready).on(m_video, &MpvVideoWidget::failed);
        VP_WAIT_VERIFY(started, m_video->isReady() || m_video->hasFailed(), 10000);
        if (drawnInFull && vrshader::rendererHasIt())
            player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("auto"));
        if (!m_video->isReady()) {
            stop();
            if (pixelsRequired())
                QFAIL("No OpenGL here, and VP_REQUIRE_PIXELS is set");
            VP_SKIP("No OpenGL here: the window can't show video, so its size rules can't be tried");
        }
    }

    static void stateRows()
    {
        QTest::addColumn<bool>("fullScreen");
        QTest::newRow("from full screen") << true;
        QTest::newRow("from maximised") << false;
    }

    /// Full screen or maximised, and waits until the window system is there
    /// (without a window manager the size doesn't change at all).
    void enterState(bool fullScreen)
    {
        const QSize before = m_window->size();
        const bool manager = hasWindowManager();
        if (fullScreen)
            m_window->toggleFullscreen();
        else
            m_window->showMaximized();
        QTRY_VERIFY(fullScreen ? m_window->isFullScreen() : m_window->isMaximized());
        const bool resized = manager && QTest::qWaitFor([&] { return m_window->size() != before; }, 2000);
        // The state change confirmed: reported by the window system, or
        // taken as done after WindowSizer::kStateChangeTimeoutMs.
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        qInfo("%s: %s", fullScreen ? "Full screen" : "Maximised",
              resized ? qPrintable(describe(m_window->geometry())) : "same size (no window manager)");
    }

    /// The window's frame as it reads now: left, title bar, right, bottom.
    QMargins windowFrame() const
    {
        const QRect g = m_window->geometry();
        const QRect f = m_window->frameGeometry();
        return QMargins(g.left() - f.left(), g.top() - f.top(), f.right() - g.right(), f.bottom() - g.bottom());
    }

#ifdef VP_HAVE_XCB
    /// Maximises the window, framed by a window manager (enterState()), and
    /// waits until it reads as having the frame of a maximised window, as
    /// the player measures it (windowFrame()): `ownFrame` is then true. It
    /// is false where the window manager draws a maximised window with the
    /// frame of a normal one, `normalFrame`; openbox never does (it leaves
    /// the side and bottom borders off), so under VP_XVFB_WM=openbox that
    /// fails.
    /// On a busy computer the window reads as having the normal frame for a
    /// while: openbox makes the window larger before it gives it the
    /// maximised frame. And Qt's widget keeps the frame it read when the
    /// window last moved or was resized, so a read that falls in between
    /// can keep the normal frame after openbox has changed it, while Qt's
    /// window, which reads the frame again on each change, has the new one.
    /// The player then can't tell the two states' frames apart (and has
    /// nothing to wait for when the window leaves maximised): the window is
    /// made normal and maximised again.
    void maximiseWithItsOwnFrame(const QMargins &normalFrame, bool *ownFrame)
    {
        *ownFrame = false;
        const QSize normalSize = m_window->size();
        for (int attempt = 1;; ++attempt) {
            STEP(enterState(false));
            if (QTest::qWaitFor([&] { return windowFrame() != normalFrame; }, 2000)) {
                *ownFrame = true;
                return;
            }
            const QMargins system = m_window->windowHandle()->frameMargins();
            if (system == normalFrame) {
                if (qEnvironmentVariable("VP_XVFB_WM") == QLatin1String("openbox"))
                    QFAIL(qPrintable(QStringLiteral("openbox drew the maximised window %1 with the normal frame %2")
                                         .arg(describe(m_window->geometry()), describeFrame(normalFrame))));
                return;
            }
            QVERIFY2(attempt < 3, qPrintable(QStringLiteral("maximised %1 times, the window read as having the normal "
                                                            "frame %2, the window system's being %3")
                                                 .arg(attempt)
                                                 .arg(describeFrame(normalFrame), describeFrame(system))));
            qInfo("Maximised, the window reads as having the normal frame %s, and the window system the frame %s: "
                  "making it normal and maximising it again",
                  qPrintable(describeFrame(normalFrame)), qPrintable(describeFrame(system)));
            m_window->showNormal();
            QTRY_VERIFY_WITH_TIMEOUT(!m_window->isMaximized() && !m_window->sizer()->stateChangePending()
                                         && m_window->size() == normalSize && windowFrame() == normalFrame,
                                     5000);
        }
    }
#endif

    /// False on a bare virtual display (Xvfb on CI): no window manager, so
    /// nothing draws a frame, and nothing resizes the window for full screen
    /// or maximised. Ask while the window is normal (full screen has no
    /// frame anywhere).
    /// The action Ctrl+Z (Cmd+Z) fires: Undo Clear Playlist, or Undo Fit.
    QAction *undoKey() const
    {
        const QKeySequence key = QKeySequence::keyBindings(QKeySequence::Undo).value(0);
        for (QAction *a : m_window->actions()) {
            if (a->shortcuts().contains(key))
                return a;
        }
        return nullptr;
    }

    bool hasWindowManager() const
    {
        return m_window->frameGeometry() != m_window->geometry();
    }

    /// Moves and resizes the window as a user would, and waits until the
    /// window system has done it.
    void setUserGeometry(QPoint offset = QPoint(40, 60), QSize size = kUserSize)
    {
        const QRect available = m_window->screen()->availableGeometry();
        // On a small screen (or at high scaling), smaller, so the window
        // with its frame stays on the screen.
        size = size.boundedTo(available.size() - QSize(offset.x() + 40, offset.y() + 60));
        // A size the window manager makes as asked (X11 at 150 %: even
        // physical sizes only).
        size = sizing::steppedMinimum(size, m_window->devicePixelRatioF(), sizeStep());
        const QRect wanted(available.topLeft() + offset, size);
        m_window->setGeometry(wanted);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), size, 5000);
        // A window manager may still move it a little. Without one nothing
        // else places the window: the window system made the size and place
        // asked for in one change, and Qt has read both.
        if (hasWindowManager() || m_window->geometry() != wanted)
            QTest::qWait(100);
    }

    /// Presses Fit for `file`, playing now, and waits for the fit. If the
    /// file has bars (`hasBars`) and they weren't trimmed after a look that
    /// ran out of time with too few frames to be sure (on a machine this
    /// busy, BarProbe::kFirstRoundLongestMs; nothing is trimmed then, as
    /// meant, also on later presses for that file), the file is opened
    /// again and Fit pressed again. A file without bars needs no retry: a
    /// look cut short trims nothing either.
    void pressFit(FitSpy &fitted, const QString &file, bool hasBars, QSize shown = {640, 360})
    {
        for (int attempt = 1;; ++attempt) {
            const int before = fitted.count();
            m_window->fitWindowToVideo();
            VP_TRY_FITS(fitted, before + 1, fitwait::kButtonMs);
            const blackbars::Decision &d = m_window->sizer()->trim()->decision();
            if (!hasBars || m_window->player()->isPictureTrimmed()
                || d.informative >= qMax(blackbars::kMinInformative, blackbars::kMinPictures))
                return;
            QVERIFY2(attempt < 3, "the look ran out of time three times");
            qInfo("Fit: the look ran out of time on this busy machine (%d frames, %d different with picture); "
                  "opening %s again", d.frames, d.informative, qPrintable(file));
            const quint64 generation = m_window->player()->fileGeneration();
            m_window->openFiles({data(file)});
            QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->fileGeneration() != generation, 10000);
            waitForPicture(file, shown);
            if (QTest::currentTestFailed())
                return;
        }
    }

    /// Moves the window by `by`, as the person would by its title bar, and
    /// waits until it is there.
    void moveByThePerson(QPoint by)
    {
        const QPoint to = m_window->pos() + by;
        m_window->move(to);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->pos(), to, 5000);
        QTest::qWait(100);   // a window manager may still move it a little
    }

    /// After a restart, the window at `restored` came back as `fit` left it
    /// (rule 4). `wineShrink`: under Wine, a window that Linux's window
    /// manager made narrower by the side borders Windows programs can't see,
    /// to get them inside the free area, passes too (shrunkAcrossByHiddenFrame()).
    void checkRestoredAfterFit(const sizing::FitResult &fit, const QRect &restored, bool wineShrink = false)
    {
        if (fit.frameMargins.isNull()) {
            // No window manager (a bare virtual display): the window had no
            // title bar to measure, and a start-up without one assumes a
            // title bar and borders (docs/sizing.md, rule 3), so a window
            // filling the screen's height comes back that much smaller. It
            // keeps the fitted shape. Real desktops always have a frame.
            qInfo("No window frame here: checking the shape only (%dx%d after %dx%d)", restored.width(),
                  restored.height(), fit.geometry.width(), fit.geometry.height());
            QVERIFY2(restored.height()
                         >= fit.geometry.height() - sizing::kAssumedTitleBarHeight - sizing::kAssumedBorder,
                     qPrintable(QStringLiteral("%1 after %2").arg(describe(restored), describe(fit.geometry))));
            QVERIFY(qAbs(double(restored.width()) / restored.height()
                         - double(fit.geometry.width()) / fit.geometry.height()) < 0.01);
        } else if (wineWindowManagerRuns()
                   && movedInsideByHiddenFrame(fit.geometry, restored, m_window->screen()->availableGeometry())) {
            // Wine's window manager, not the app (see movedInsideByHiddenFrame()).
            // The third start in fitIsRememberedAcrossRestarts() shows that
            // it doesn't add up.
            qInfo("Under Wine: Linux's window manager moved the new window from %d,%d to %d,%d, inside the free area",
                  fit.geometry.x(), fit.geometry.y(), restored.x(), restored.y());
        } else if (wineShrink && wineWindowManagerRuns()
                   && shrunkAcrossByHiddenFrame(fit.geometry, restored, m_window->screen()->availableGeometry())) {
            qInfo("Under Wine: Linux's window manager made the new window %s, not %s, to fit its side borders"
                  " in the free area",
                  qPrintable(describe(restored)), qPrintable(describe(fit.geometry)));
        } else {
            QVERIFY2(restored == fit.geometry,
                     qPrintable(QStringLiteral("the window came back at %1, not at %2 as Fit left it (free area %3)%4")
                                    .arg(describe(restored), describe(fit.geometry),
                                         describe(m_window->screen()->availableGeometry()),
                                         wineWindowManagerHint())));
        }
    }

    /// Just after a start: the playlist panel is open (`open`) or closed,
    /// with its menu item ticked to match; the picture takes the window
    /// less the open panel, side by side; and the keyboard rests on the
    /// video, not in the list.
    void checkPanelRestored(bool open)
    {
        PlaylistPanel *panel = m_window->playlistPanel();
        QVERIFY2(panel->isVisible() == open, open ? "the playlist comes back open" : "the playlist comes back closed");
        QAction *item = nullptr;
        for (QAction *action : m_window->findChildren<QAction *>()) {
            if (action->text() == QLatin1String("Show Playlist"))
                item = action;
        }
        QVERIFY(item);
        QCOMPARE(item->isChecked(), open);
        if (open) {
            if (m_window->width() >= 2 * MainWindow::kPanelWidth)
                QCOMPARE(panel->width(), MainWindow::kPanelWidth);
            QCOMPARE(m_video->width() + panel->width(), m_window->width());
            QVERIFY(!m_video->geometry().intersects(panel->geometry()));
        } else {
            QCOMPARE(m_video->size(), m_window->size());
        }
        QCOMPARE(m_video->height(), m_window->height());
        QCOMPARE(m_window->focusWidget(), m_window->centralWidget());
        // The size logic told of the panel (Fit places it beside the
        // picture), and the automatic Fit left as the person set it: off,
        // as the menu shows, unless they ticked it.
        QCOMPARE(m_window->sizer()->sidePanel(), open ? MainWindow::kPanelWidth : 0);
        QAction *autoFit = autoFitAction();
        QVERIFY(autoFit);
        QCOMPARE(m_window->sizer()->autoFit(), autoFit->isChecked());
        QCOMPARE(autoFit->isChecked(), QSettings().value(QStringLiteral("view/autoFit"), false).toBool());
    }

    /// The setting as the menu's "Fit Every Video Automatically" leaves it
    /// when the person ticks it (MainWindow::setAutoFit()), for a test that
    /// starts with it on.
    static void turnAutoFitOnAsThePersonDid()
    {
        QSettings().setValue(QStringLiteral("view/autoFit"), true);
    }

    /// The menu's "Fit Every Video Automatically".
    QAction *autoFitAction() const
    {
        for (QAction *action : m_window->findChildren<QAction *>()) {
            if (action->text() == QLatin1String("Fit Every Video Automatically"))
                return action;
        }
        return nullptr;
    }

    /// A new empty folder of its own, gone after the test function.
    QString aloneFolder()
    {
        if (!m_alone)
            m_alone = std::make_unique<QTemporaryDir>();
        const QString dir = m_alone->path() + QStringLiteral("/%1").arg(++m_aloneFolders);
        QDir().mkpath(dir);
        return dir;
    }

    /// A copy of the clip `file` alone in a folder: opened in a window with
    /// the app's defaults, it brings no other file of its folder with it.
    QString alone(const QString &file)
    {
        const QString path = aloneFolder() + QLatin1Char('/') + file;
        if (!QFile::copy(data(file), path))
            qWarning("Could not copy %s", qPrintable(file));
        return path;
    }

    /// As play(), for a copy of the clip alone in a folder (alone()).
    void playAlone(const QString &file, QSize video)
    {
        m_window->openFiles({alone(file)});
        waitForPicture(file, video);
    }

    /// The automatic Fit has been applied `fits` times in all, the last for
    /// the picture of display size `video` showing now: the window has the
    /// fitted geometry, wholly on the screen, and mpv draws the picture
    /// over all of it, with no bar on any side.
    void checkFittedAutomatically(FitSpy &fitted, int fits, const QSize &video, const QRect &before = QRect())
    {
        VP_TRY_FITS(fitted, fits, WindowSizer::kStateChangeTimeoutMs + 5000);
        // After leaving maximised or full screen: once the check that the
        // system kept the fitted size and frame is done (it may fit again).
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->checkAfterFitPending(), WindowSizer::kVerifyDelayMs + 2000);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QVERIFY(sizing::mpvFillsFramebuffer(video, fit.framebuffer, m_window->player()->videoSourceHeight()));
        // Exactly where Fit asked, but for openbox's own pull of a window it
        // made wider in place under Wine (movedAcrossByHiddenBorders()), from
        // `before`, where the window was just before this Fit, if given.
        const QRect available = m_window->screen()->availableGeometry();
        const auto placed = [&] {
            const QRect now = m_window->geometry();
            return now == fit.geometry
                || (wineWindowManagerRuns() && movedAcrossByHiddenBorders(before, fit.geometry, now, available));
        };
        const auto why = [&] {
            return QStringLiteral("the automatic Fit asked for %1 and the window is at %2 (free area %3)%4")
                .arg(describe(fit.geometry), describe(m_window->geometry()), describe(available),
                     wineWindowManagerHint());
        };
        QTRY_VERIFY2_WITH_TIMEOUT(placed(), qPrintable(why()), 5000);
        if (wineWindowManagerRuns()) {
            QTest::qWait(100);   // the window manager's pull may come just after
            QVERIFY2(placed(), qPrintable(why()));
        }
        // What Fit asked for lies on the free area, frame that shows
        // included: where openbox pulled the window by the borders the app
        // can't see, it is where Fit put it that counts.
        const QPoint pulled = m_window->geometry().topLeft() - fit.geometry.topLeft();
        if (!pulled.isNull())
            qInfo("Under Wine: Linux's window manager pulled the window Fit made wider from %d,%d to %d,%d, to get"
                  " its side borders inside the free area",
                  fit.geometry.x(), fit.geometry.y(), m_window->geometry().x(), m_window->geometry().y());
        const QRect asked = visiblePart(m_window.get()).translated(-pulled);
        QVERIFY(!m_window->isMaximized() && !m_window->isFullScreen());
        QVERIFY2(available.contains(asked),
                 qPrintable(QStringLiteral("the fitted window %1 is on the screen's free area %2")
                                .arg(describe(asked), describe(available))));
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        STEP(checkNoBarsDrawn(video, fb));
        qInfo("Fitted automatically to %dx%d: window %s", video.width(), video.height(),
              qPrintable(describe(m_window->geometry())));
    }

    /// Presses Fit for the picture showing now, of display size `video`, and
    /// checks the result: the window made, and no bar in mpv's arithmetic or
    /// in the pixels it drew (and on the screen itself in the scaled runs).
    /// `seam`: the picture is made of quarters, whose colour seams meet each
    /// edge in its middle; so many of the video's pixels either side of it
    /// are left out of the pixel check (blackEdges()).
    /// `wineFrame`: under Wine, a window that Linux's window manager moved
    /// inside the free area by the frame Windows programs can't see passes
    /// too (movedInsideByHiddenFrame()); everywhere else it must be exact.
    void fitAndCheckNoBars(const QSize &video, int seam = 0, bool wineFrame = false)
    {
        FitSpy fitted(m_window->sizer());
        m_window->fitWindowToVideo();
        VP_TRY_FITS(fitted, 1, fitwait::kButtonMs);
        const sizing::FitResult fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
        QVERIFY(sizing::mpvFillsFramebuffer(video, fit.framebuffer, m_window->player()->videoSourceHeight()));
        if (wineFrame && wineWindowManagerRuns()) {
            const QRect available = m_window->screen()->availableGeometry();
            const auto placed = [&] {
                const QRect now = m_window->geometry();
                return now == fit.geometry || movedInsideByHiddenFrame(fit.geometry, now, available);
            };
            const auto why = [&] {
                return QStringLiteral("Fit asked for %1 and the window is at %2 (free area %3)")
                    .arg(describe(fit.geometry), describe(m_window->geometry()), describe(available));
            };
            QTRY_VERIFY2_WITH_TIMEOUT(placed(), qPrintable(why()), 5000);
            QTest::qWait(100);   // the window manager's move may come just after
            QVERIFY2(placed(), qPrintable(why()));
            if (m_window->geometry() != fit.geometry)
                qInfo("Under Wine: Linux's window manager moved the fitted window from %d,%d to %d,%d, inside the free area",
                      fit.geometry.x(), fit.geometry.y(), m_window->geometry().x(), m_window->geometry().y());
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(m_window->geometry(), fit.geometry, 5000);
        }
        const QSize fb = sizing::framebufferSize(m_video->size(), m_video->devicePixelRatioF());
        QCOMPARE(fb, fit.framebuffer);
        checkNoBarsDrawn(video, fb, seam);
    }

    /// No bar in the pixels mpv drew in a frame of `fb` physical pixels for
    /// the picture of display size `video` (and on the screen itself in the
    /// scaled runs). `seam`: as fitAndCheckNoBars().
    void checkNoBarsDrawn(const QSize &video, const QSize &fb, int seam = 0)
    {
        if (!m_rendering)
            return;
        QImage img;
        EdgeBars bars;
        const int seamPixels = seam > 0 ? int(std::ceil(seam * double(fb.width()) / video.width())) : 0;
        const bool clean = QTest::qWaitFor([&] {
            img = grabPicture();
            bars = blackEdges(img, seamPixels);
            return img.size() == fb && bars.total() == 0;
        }, 3000);
        QVERIFY2(clean, qPrintable(QStringLiteral("after Fit for %1x%2: ").arg(video.width()).arg(video.height())
                                   + describe(bars)));
        if (qEnvironmentVariableIntValue("VP_SCREEN_PIXELS"))
            checkScreenHasNoBars(fb, seamPixels);
    }

    /// Presses Fit for the plain picture playing now (no bars to look for)
    /// and runs `then` as the Fit is made: from WindowSizer::fitted(), right
    /// after the sizer's check a second later is set off
    /// (WindowSizer::kSettleCheckMs), before this process can run anything
    /// else. So `then` always acts before that check, however busy the
    /// computer: a test that first waited for the window to settle came too
    /// late now and then (0.9-1.25 s on a loaded machine).
    void fitAndAtOnce(sizing::FitResult &fit, const std::function<void()> &then)
    {
        m_settleChecks = std::make_unique<QSignalSpy>(m_window->sizer(), &WindowSizer::settleChecked);
        QObject scope;   // ends the connection with this function
        bool done = false;
        FitSpy fitted(m_window->sizer());
        connect(m_window->sizer(), &WindowSizer::fitted, &scope, [&] {
            if (done)
                return;
            done = true;
            QCOMPARE(m_settleChecks->count(), 0);
            then();
        });
        m_window->fitWindowToVideo();
        VP_TRY_FIT(fitted, done, fitwait::kButtonMs);
        fit = m_window->sizer()->lastFit();
        QVERIFY(fit.valid && fit.exact);
    }

    /// Waits until the sizer's check after the Fit of fitAndAtOnce() has run
    /// (WindowSizer::settleChecked()): its timer may fire well after its
    /// second when the computer is busy.
    void waitForSettleCheck()
    {
        QVERIFY(m_settleChecks);
        QTRY_VERIFY_WITH_TIMEOUT(m_settleChecks->count() > 0, 10000);
        QTest::qWait(50);   // nothing more comes of that one Fit
        QCOMPARE(m_settleChecks->count(), 1);
    }

    /// Opens `file` and waits until its picture shows.
    void play(const QString &file, QSize video)
    {
        m_window->openFiles({data(file)});
        waitForPicture(file, video);
    }

    /// Waits until `file` plays and its picture shows.
    void waitForPicture(const QString &file, QSize video)
    {
        MpvPlayer *player = m_window->player();
        signalwait::Until loading;
        loading.on(player, &MpvPlayer::fileLoaded)
            .on(player, &MpvPlayer::videoSizeChanged)
            .on(player, &MpvPlayer::videoSizeSettled);
        VP_WAIT_COMPARE(loading, QFileInfo(player->currentFile()).fileName(), file, 10000);
        VP_WAIT_COMPARE(loading, player->videoSize(), video, 10000);
        // ... and the player knows it is this file's, so Fit acts at once.
        VP_WAIT_VERIFY(loading, player->isVideoSizeSettled(), 10000);
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(button);
        QTRY_VERIFY(button->isEnabled());
        // Is anything drawn? A solid-colour picture is not black in the middle.
        if (!m_renderChecked) {
            m_renderChecked = true;
            m_rendering = QTest::qWaitFor([&] {
                const QImage img = grabPicture();
                return !img.isNull() && !isBlack(img.pixel(img.width() / 2, img.height() / 2));
            }, 5000);
            if (!m_rendering) {
                if (pixelsRequired()) {
                    stop();
                    QFAIL("mpv draws no picture here, and VP_REQUIRE_PIXELS is set");
                }
                qWarning("mpv draws no picture here (software OpenGL?): pixel checks are skipped");
            }
        }
    }

    /// Physical pixels a window manager steps window sizes by: 2 on X11 at
    /// 150 % and 175 %, else 1 (sizing::sizeStepFor()).
    int sizeStep() const
    {
        return sizing::sizeStepFor(sizing::usesLogicalPixelSteps(QGuiApplication::platformName()),
                                   QGuiApplication::primaryScreen()->devicePixelRatio());
    }

    /// The window's client area as the screen shows it, in physical pixels,
    /// once the controls have faded: no black row or column at any edge.
    /// `seam`: as blackEdges(), in screen pixels.
    void checkScreenHasNoBars(const QSize &framebuffer, int seam = 0)
    {
        // The pointer off the window, so the controls fade. A window that
        // covers the whole screen (16:9 on a 16:9 screen with no window
        // manager's frame) has no place off it: there the pointer rests
        // still over the picture, away from the controls, as a viewer's
        // does, and they fade all the same.
        // The wait before they fade and the fade itself at a tenth of their
        // length (ui/UiTiming.h): their order and the rule that hides them
        // stay the app's, but the picture is no longer drawn at its fitted
        // size for 2-3 s only to wait for them (most of what these checks
        // cost a busy computer).
        uitiming::setScaleForTests(0.1);
        const auto restoreScale = qScopeGuard([] { uitiming::setScaleForTests(1.0); });
        const QRect frame = m_window->frameGeometry();
        const QRect screen = m_window->screen()->geometry();
        bool off = false;
        for (const QPoint &corner : {screen.bottomRight(), screen.topLeft(), screen.bottomLeft(), screen.topRight()}) {
            if (!frame.contains(corner)) {
                QCursor::setPos(m_window->screen(), corner);
                off = true;
                break;
            }
        }
        if (!off)
            QCursor::setPos(m_window->screen(), m_window->mapToGlobal(QPoint(m_window->width() / 2, m_window->height() / 4)));
        // The wait before the fade starts now, at that scale, as after the
        // pointer's last move (a move off the window starts none).
        m_window->showControls();
        const bool faded = QTest::qWaitFor([&] { return !m_window->controlsShown(); }, 6000);
        if (!faded)
            stop();
        QVERIFY2(faded, "the controls did not fade");
        // The fade itself: the bar is hidden as it ends.
        const bool gone = QTest::qWaitFor([&] { return !m_window->controls()->isVisible(); }, 2000);
        if (!gone)
            stop();
        QVERIFY2(gone, "the controls faded but stayed on the window");
        // Drawn without them now, so no part of the bar left on the screen
        // can cover a black row at the picture's foot in the grabs below.
        m_window->repaint();
        // The client area on the screen's own pixels, as Qt rounds its corner
        // and size on their way to the window system: a row past the
        // screen's edge isn't shown, and the grab below reads it as black.
        // (Fit on a 1600 x 1000 screen at 150 %, which Qt shows as 1067 x 667
        // logical pixels, made the window a physical pixel too large.)
        QScreen *const on = m_window->screen();
        const QSize screenPixels = on->grabWindow(0).size();
        const qreal dpr = on->devicePixelRatio();
        const QPoint corner = m_window->geometry().topLeft() - on->geometry().topLeft();
        const QRect physical(QPoint(qRound(corner.x() * dpr), qRound(corner.y() * dpr)), m_window->size() * dpr);
        if (!QRect(QPoint(0, 0), screenPixels).contains(physical))
            stop();
        QVERIFY2(QRect(QPoint(0, 0), screenPixels).contains(physical),
                 qPrintable(QStringLiteral("the window is at %1 physical px, past the screen's %2x%3")
                                .arg(describe(physical)).arg(screenPixels.width()).arg(screenPixels.height())));
        QImage img;
        EdgeBars bars;
        // With the playlist open the picture is the window's left part, as
        // wide as its framebuffer; the panel takes the rest.
        const bool besidePanel = m_window->playlistPanel()->isVisible();
        const bool clean = QTest::qWaitFor([&] {
            img = m_window->screen()->grabWindow(m_window->winId()).toImage().convertToFormat(QImage::Format_RGB32);
            if (besidePanel && img.width() > framebuffer.width())
                img = img.copy(0, 0, framebuffer.width(), img.height());
            bars = blackEdges(img, seam);
            return img.size() == framebuffer && bars.total() == 0;
        }, 3000);
        if (!clean)
            stop();
        QVERIFY2(img.size() == framebuffer,
                 qPrintable(QStringLiteral("the window is %1x%2 physical px on screen, %3x%4 fitted")
                                .arg(img.width()).arg(img.height()).arg(framebuffer.width()).arg(framebuffer.height())));
        QVERIFY2(clean, qPrintable(QStringLiteral("on screen: ") + describe(bars)));
        qInfo("On screen: %dx%d physical px, no bar", img.width(), img.height());
    }

    QImage grabPicture()
    {
        return m_video->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
    }

    /// The solid-colour picture is drawn exactly in `picture`, in physical
    /// pixels: at the middle of each side, the edge pixel is the picture's
    /// and the next one out is black (unless that is outside the frame).
    void checkPictureDrawnAt(const QRect &picture, const QSize &framebuffer)
    {
        QImage img;
        QString why;
        const auto matches = [&] {
            img = grabPicture();
            if (img.size() != framebuffer) {
                why = QStringLiteral("frame is %1x%2").arg(img.width()).arg(img.height());
                return false;
            }
            const QPoint mid = picture.center();
            const struct { QPoint edge, out; const char *side; } sides[] = {
                {{picture.left(), mid.y()}, {picture.left() - 1, mid.y()}, "left"},
                {{picture.right(), mid.y()}, {picture.right() + 1, mid.y()}, "right"},
                {{mid.x(), picture.top()}, {mid.x(), picture.top() - 1}, "top"},
                {{mid.x(), picture.bottom()}, {mid.x(), picture.bottom() + 1}, "bottom"},
            };
            if (isBlack(img.pixel(mid))) {
                why = QStringLiteral("no picture in the middle");
                return false;
            }
            for (const auto &s : sides) {
                if (isBlack(img.pixel(s.edge))) {
                    why = QStringLiteral("%1 edge pixel is black").arg(QLatin1String(s.side));
                    return false;
                }
                if (img.rect().contains(s.out) && !isBlack(img.pixel(s.out))) {
                    why = QStringLiteral("picture goes past its %1 edge").arg(QLatin1String(s.side));
                    return false;
                }
            }
            return true;
        };
        const bool ok = QTest::qWaitFor(matches, 3000);
        if (!ok)
            stop();
        QVERIFY2(ok, qPrintable(QStringLiteral("picture not drawn at %1 in a %2x%3 frame: %4")
                                    .arg(describe(picture)).arg(framebuffer.width())
                                    .arg(framebuffer.height()).arg(why)));
    }

    std::unique_ptr<MainWindow> m_window;
    MpvVideoWidget *m_video = nullptr;
    std::unique_ptr<QTemporaryDir> m_alone;   // aloneFolder()
    int m_aloneFolders = 0;
    bool m_renderChecked = false;
    bool m_rendering = false;
    bool m_stopped = false;
    std::unique_ptr<QSignalSpy> m_settleChecks;   // fitAndAtOnce()
};

QTEST_MAIN(TestWindowSize)
#include "tst_window_size.moc"
