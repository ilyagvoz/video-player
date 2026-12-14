// The app as the owner gets it: the built VideoPlayer program, started with
// its shipped defaults on (MainWindow::useAppDefaults(), which main.cpp
// calls): every list sorted from the biggest file to the smallest, one video
// bringing its folder's files, and the window keeping the size the person
// gave it as new videos open (the automatic Fit off until they turn it on).
// Most other tests turn those off (VP_PLAIN_OPEN, --exit-on-end, or a plain
// MainWindow), so a rule could hold there and not in the app; these don't.
//
//  - Opening a folder lists its playable files, biggest first, files of
//    the same size in a file manager's order (a space or a symbol before a
//    digit, a digit before a letter, "2" before "10").
//  - Opening one video brings its folder's files and starts with itself.
//  - Several files on one command line play biggest first, files of the
//    same size in a file manager's order.
//  - With nothing saved (a fresh install), the window keeps the size the
//    person gave it as new videos open, and each video, small or huge,
//    scales into it.
//  - With the automatic Fit turned on by its setting (the menu item), each
//    new video resizes the window to it, with no bars, as large as the
//    screen allows and fully on it; turned off again, the size is kept.
//  - The Fit key (W) sizes the window to the video with no bars, on screen.
//
// Nothing here sets VP_PLAIN_OPEN or --exit-on-end. What it does set, it
// sets for the machine and the measuring only: its own settings folder
// (VP_SETTINGS_DIR) and instance key, no sound device (ao=null), the
// system's media keys and panel left alone (VP_NO_SYSTEM_MEDIA_KEYS), mpv's
// speed, loop-file and IPC socket (mpv properties, which the app doesn't
// read), and openbox as the window manager.
//
// How it sees the app from outside: the app's log ("Playing 3/9: <path>"
// for each file it starts), mpv's own numbers for the picture's place in
// the window over mpv's IPC socket (osd-dimensions: its size and the black
// margins round the picture), and the X server's for the window and its
// frame (_NET_FRAME_EXTENTS). Keys go to the window as X key events. Linux
// (X11) only; elsewhere it skips.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <memory>
#include <optional>
#include <vector>

#ifdef VP_HAVE_XCB
#include <xcb/xcb.h>
#include <cstdlib>
#include <cstring>
#endif

/// Waits for `file` to play in a window fitted to it (TestShipped::fitted),
/// and ends the test function there if it doesn't come.
#define STEP_FIT(app, x, file, pic, win)                                                    \
    do {                                                                                     \
        waitForWindow(app, x, QStringLiteral(file), &TestShipped::fitted, &pic, &win);       \
        if (QTest::currentTestFailed())                                                      \
            return;                                                                          \
    } while (0)

/// Waits for `file` to play in a window whose client area keeps `size`,
/// the picture as wide or as tall as it (TestShipped::keptAt), still so a
/// second later (an automatic Fit would have come by then); else ends the
/// test function there.
#define STEP_KEPT(app, x, file, size, pic, win)                                                   \
    do {                                                                                           \
        for (int round_ = 0; round_ < 2; ++round_) {                                               \
            if (round_)                                                                            \
                QTest::qWait(1000);                                                                \
            waitForWindow(app, x, QStringLiteral(file), TestShipped::keptAt(size), &pic, &win);    \
            if (QTest::currentTestFailed())                                                        \
                return;                                                                            \
        }                                                                                          \
    } while (0)

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);
const QString kApp = QStringLiteral(VP_APP_PATH);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

/// Copies a sample clip to `path`, with `extra` zero bytes at its end
/// (mpv ignores them; they only make the file bigger).
bool makeClip(const QString &source, const QString &path, qint64 extra = 0)
{
    QFile::remove(path);
    if (!QFile::copy(data(source), path))
        return false;
    QFile f(path);
    f.setPermissions(f.permissions() | QFile::WriteUser);
    return extra == 0 || f.resize(f.size() + extra);
}

/// mpv's picture in the window: the video area's size and the black
/// margins round the picture, in pixels (mpv's osd-dimensions).
struct Picture
{
    int w = 0, h = 0;
    int top = 0, bottom = 0, left = 0, right = 0;
    int pictureWidth() const { return w - left - right; }
    int pictureHeight() const { return h - top - bottom; }
    bool noBars() const { return top <= 1 && bottom <= 1 && left <= 1 && right <= 1; }
    QString describe() const
    {
        return QStringLiteral("area %1x%2, picture %3x%4, bars top %5 bottom %6 left %7 right %8")
            .arg(w).arg(h).arg(pictureWidth()).arg(pictureHeight()).arg(top).arg(bottom).arg(left).arg(right);
    }
};

/// The window as the X server has it: the client area in screen
/// coordinates, and the window manager's frame round it.
struct WindowOnScreen
{
    QRect client;
    QMargins frame;
    QRect screen;
    QRect outer() const { return client.marginsAdded(frame); }
    bool onScreen() const { return screen.contains(outer()); }
    QString describe() const
    {
        const auto r = [](const QRect &q) {
            return QStringLiteral("%1,%2 %3x%4").arg(q.x()).arg(q.y()).arg(q.width()).arg(q.height());
        };
        return QStringLiteral("window %1 (with frame %2) on screen %3").arg(r(client), r(outer()), r(screen));
    }
};

#ifdef VP_HAVE_XCB
/// Just enough of the X protocol to find the app's window, read where it
/// is, resize it as a person dragging its edge would, and press a key in it.
class X11
{
public:
    X11() { m_c = xcb_connect(nullptr, nullptr); }
    ~X11()
    {
        if (m_c)
            xcb_disconnect(m_c);
    }
    bool ok() const { return m_c && !xcb_connection_has_error(m_c); }

    xcb_screen_t *screen() const { return xcb_setup_roots_iterator(xcb_get_setup(m_c)).data; }
    QRect screenRect() const { return QRect(0, 0, screen()->width_in_pixels, screen()->height_in_pixels); }

    xcb_atom_t atom(const char *name)
    {
        auto *r = xcb_intern_atom_reply(m_c, xcb_intern_atom(m_c, 0, uint16_t(strlen(name)), name), nullptr);
        const xcb_atom_t a = r ? r->atom : xcb_atom_t(XCB_ATOM_NONE);
        free(r);
        return a;
    }

    std::vector<uint32_t> cardinals(xcb_window_t w, xcb_atom_t prop)
    {
        std::vector<uint32_t> out;
        auto *r = xcb_get_property_reply(
            m_c, xcb_get_property(m_c, 0, w, prop, XCB_ATOM_CARDINAL, 0, 16), nullptr);
        if (r && r->format == 32) {
            const auto *v = static_cast<const uint32_t *>(xcb_get_property_value(r));
            out.assign(v, v + xcb_get_property_value_length(r) / 4);
        }
        free(r);
        return out;
    }

    /// The app's main window: the biggest viewable window whose _NET_WM_PID
    /// is the app's (Qt also makes a 1x1 window of the app's, never shown).
    xcb_window_t findWindow(qint64 pid)
    {
        const xcb_atom_t pidAtom = atom("_NET_WM_PID");
        xcb_window_t best = XCB_WINDOW_NONE;
        int bestArea = 0;
        std::vector<xcb_window_t> todo{screen()->root};
        while (!todo.empty()) {
            const xcb_window_t w = todo.back();
            todo.pop_back();
            auto *tree = xcb_query_tree_reply(m_c, xcb_query_tree(m_c, w), nullptr);
            if (!tree)
                continue;
            const xcb_window_t *kids = xcb_query_tree_children(tree);
            todo.insert(todo.end(), kids, kids + xcb_query_tree_children_length(tree));
            free(tree);
            const std::vector<uint32_t> p = cardinals(w, pidAtom);
            if (p.empty() || qint64(p[0]) != pid)
                continue;
            auto *attr = xcb_get_window_attributes_reply(m_c, xcb_get_window_attributes(m_c, w), nullptr);
            const bool viewable = attr && attr->map_state == XCB_MAP_STATE_VIEWABLE;
            free(attr);
            auto *geo = xcb_get_geometry_reply(m_c, xcb_get_geometry(m_c, w), nullptr);
            const int area = geo ? geo->width * geo->height : 0;
            free(geo);
            if (viewable && area > bestArea) {
                best = w;
                bestArea = area;
            }
        }
        return best;
    }

    std::optional<WindowOnScreen> where(xcb_window_t w)
    {
        auto *geo = xcb_get_geometry_reply(m_c, xcb_get_geometry(m_c, w), nullptr);
        auto *pos = xcb_translate_coordinates_reply(m_c, xcb_translate_coordinates(m_c, w, screen()->root, 0, 0),
                                                    nullptr);
        std::optional<WindowOnScreen> out;
        if (geo && pos) {
            WindowOnScreen s;
            s.client = QRect(pos->dst_x, pos->dst_y, geo->width, geo->height);
            const std::vector<uint32_t> f = cardinals(w, atom("_NET_FRAME_EXTENTS"));   // left, right, top, bottom
            if (f.size() == 4)
                s.frame = QMargins(int(f[0]), int(f[2]), int(f[1]), int(f[3]));
            s.screen = screenRect();
            out = s;
        }
        free(geo);
        free(pos);
        return out;
    }

    /// True if a window manager runs on the display (it names its window
    /// in _NET_SUPPORTING_WM_CHECK on the root).
    bool hasWindowManager()
    {
        auto *r = xcb_get_property_reply(
            m_c, xcb_get_property(m_c, 0, screen()->root, atom("_NET_SUPPORTING_WM_CHECK"), XCB_ATOM_WINDOW, 0, 1),
            nullptr);
        const bool has = r && r->format == 32 && xcb_get_property_value_length(r) == 4;
        free(r);
        return has;
    }

    /// As a person dragging the window's corner: a resize the window
    /// manager carries out (_NET_MOVERESIZE_WINDOW, size only), or, with
    /// none on the display, the window's own size set directly.
    void resize(xcb_window_t w, QSize size)
    {
        if (!hasWindowManager()) {
            const uint32_t values[] = {uint32_t(size.width()), uint32_t(size.height())};
            xcb_configure_window(m_c, w, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
            xcb_flush(m_c);
            return;
        }
        xcb_client_message_event_t ev{};
        ev.response_type = XCB_CLIENT_MESSAGE;
        ev.format = 32;
        ev.window = w;
        ev.type = atom("_NET_MOVERESIZE_WINDOW");
        // Gravity: the window's own (0); flags: width and height given;
        // source: a pager or tool acting for the user (2).
        ev.data.data32[0] = (1u << 10) | (1u << 11) | (2u << 12);
        ev.data.data32[3] = uint32_t(size.width());
        ev.data.data32[4] = uint32_t(size.height());
        xcb_send_event(m_c, 0, screen()->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       reinterpret_cast<const char *>(&ev));
        xcb_flush(m_c);
    }

    /// A press and release of the key that types `keysym` (lower case), sent
    /// to the window after giving it the keyboard.
    bool pressKey(xcb_window_t w, uint32_t keysym)
    {
        const xcb_setup_t *setup = xcb_get_setup(m_c);
        const uint8_t first = setup->min_keycode;
        const uint8_t count = uint8_t(setup->max_keycode - setup->min_keycode + 1);
        auto *map = xcb_get_keyboard_mapping_reply(m_c, xcb_get_keyboard_mapping(m_c, first, count), nullptr);
        if (!map)
            return false;
        const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(map);
        xcb_keycode_t code = 0;
        for (int i = 0; i < count && !code; ++i) {
            for (int j = 0; j < map->keysyms_per_keycode; ++j) {
                if (syms[i * map->keysyms_per_keycode + j] == keysym) {
                    code = xcb_keycode_t(first + i);
                    break;
                }
            }
        }
        free(map);
        if (!code)
            return false;
        xcb_set_input_focus(m_c, XCB_INPUT_FOCUS_POINTER_ROOT, w, XCB_CURRENT_TIME);
        xcb_flush(m_c);
        QTest::qWait(200);   // the window takes the focus (FocusIn) first
        for (const uint8_t type : {uint8_t(XCB_KEY_PRESS), uint8_t(XCB_KEY_RELEASE)}) {
            xcb_key_press_event_t ev{};
            ev.response_type = type;
            ev.detail = code;
            ev.time = XCB_CURRENT_TIME;
            ev.root = screen()->root;
            ev.event = w;
            ev.child = XCB_WINDOW_NONE;
            ev.event_x = ev.event_y = 10;
            ev.same_screen = 1;
            xcb_send_event(m_c, 1, w, XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE,
                           reinterpret_cast<const char *>(&ev));
        }
        xcb_flush(m_c);
        return true;
    }

private:
    xcb_connection_t *m_c = nullptr;
};
#endif

/// One start of the app, its log, and mpv's IPC socket.
class App
{
public:
    App(const QProcessEnvironment &env, const QString &socket, const QStringList &args)
        : m_socketPath(socket)
    {
        m_p.setProcessEnvironment(env);
        m_p.setProcessChannelMode(QProcess::MergedChannels);
        QStringList all{QStringLiteral("--mpv-option"), QStringLiteral("ao=null")};
        if (!socket.isEmpty())
            all << QStringLiteral("--mpv-option") << QStringLiteral("input-ipc-server=") + socket;
        m_p.start(kApp, all + args);
    }
    ~App() { stop(); }

    QProcess *process() { return &m_p; }
    qint64 pid() const { return m_p.processId(); }

    const QString &log()
    {
        m_log += QString::fromUtf8(m_p.readAll());
        return m_log;
    }

    /// The files the app started, in order ("Playing <n>/<count>: <path>").
    QStringList played()
    {
        QStringList out;
        static const QRegularExpression re(QStringLiteral("^Playing \\d+/\\d+: (.*)$"),
                                           QRegularExpression::MultilineOption);
        for (auto it = re.globalMatch(log()); it.hasNext();)
            out.append(QFileInfo(it.next().captured(1).trimmed()).fileName());
        return out;
    }

    /// "<n>/<count>" of each file started.
    QStringList positions()
    {
        QStringList out;
        static const QRegularExpression re(QStringLiteral("^Playing (\\d+/\\d+): "),
                                           QRegularExpression::MultilineOption);
        for (auto it = re.globalMatch(log()); it.hasNext();)
            out.append(it.next().captured(1));
        return out;
    }

    template <typename Pred>
    bool waitFor(Pred pred, int timeoutMs = 20000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            m_p.waitForReadyRead(50);
            if (pred())
                return true;
            if (m_p.state() == QProcess::NotRunning)
                break;
            QCoreApplication::processEvents();
        }
        return pred();
    }

    /// mpv's osd-dimensions, over its IPC socket.
    std::optional<Picture> picture()
    {
        if (m_ipc.state() != QLocalSocket::ConnectedState) {
            m_ipc.connectToServer(m_socketPath);
            if (!m_ipc.waitForConnected(1000))
                return std::nullopt;
        }
        const int id = ++m_requestId;
        const QJsonObject request{{QStringLiteral("command"),
                                   QJsonArray{QStringLiteral("get_property"), QStringLiteral("osd-dimensions")}},
                                  {QStringLiteral("request_id"), id}};
        m_ipc.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        m_ipc.flush();
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 2000) {
            while (m_ipc.canReadLine()) {
                const QJsonObject o = QJsonDocument::fromJson(m_ipc.readLine()).object();
                if (o.value(QStringLiteral("request_id")).toInt() != id)
                    continue;
                const QJsonObject d = o.value(QStringLiteral("data")).toObject();
                if (d.isEmpty())
                    return std::nullopt;
                Picture p;
                p.w = d.value(QStringLiteral("w")).toInt();
                p.h = d.value(QStringLiteral("h")).toInt();
                p.top = d.value(QStringLiteral("mt")).toInt();
                p.bottom = d.value(QStringLiteral("mb")).toInt();
                p.left = d.value(QStringLiteral("ml")).toInt();
                p.right = d.value(QStringLiteral("mr")).toInt();
                return p;
            }
            m_ipc.waitForReadyRead(100);
        }
        return std::nullopt;
    }

    void stop()
    {
        if (m_p.state() == QProcess::NotRunning)
            return;
        m_p.terminate();
        if (!m_p.waitForFinished(5000)) {
            m_p.kill();
            m_p.waitForFinished(5000);
        }
    }

private:
    QProcess m_p;
    QString m_log;
    QString m_socketPath;
    QLocalSocket m_ipc;
    int m_requestId = 0;
};

} // namespace

class TestShipped : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;        // sample files, settings, sockets
#ifdef VP_HAVE_XCB
    // One connection for the whole run: also keeps a bare Xvfb (no window
    // manager) from resetting when the app's own connections close.
    std::unique_ptr<X11> m_x;
#endif
    QString m_settings;          // VP_SETTINGS_DIR of the current test
    QString m_key;               // VP_INSTANCE_KEY of the current test
    int m_sockets = 0;

    // The folder: three files of different sizes and six of one size, plus
    // a text file that is no media.
    QString folder() const { return m_dir.filePath(QStringLiteral("Season")); }
    QString inFolder(const QString &name) const { return folder() + QLatin1Char('/') + name; }
    // Biggest first; the six of one size as Explorer and Finder list them.
    static QStringList folderOrder()
    {
        return {QStringLiteral("Biggest.mp4"), QStringLiteral("2nd biggest.mp4"), QStringLiteral("Middle.mp4"),
                QStringLiteral(" leading space.mp4"), QStringLiteral("_Extras.mp4"), QStringLiteral("2 b.mp4"),
                QStringLiteral("10 b.mp4"), QStringLiteral("a.mp4"), QStringLiteral("B.mp4")};
    }

    QString shape(const char *name) const { return m_dir.filePath(QStringLiteral("shapes/") + QLatin1String(name)); }

    QProcessEnvironment env() const
    {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.remove(QStringLiteral("VP_PLAIN_OPEN"));   // the app's own defaults, as shipped
        e.insert(QStringLiteral("VP_INSTANCE_KEY"), m_key);
        e.insert(QStringLiteral("VP_SETTINGS_DIR"), m_settings);
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), m_settings + QStringLiteral("/home"));
        e.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
        // The system's media keys and panel stay the person's (main.cpp).
        e.insert(QStringLiteral("VP_NO_SYSTEM_MEDIA_KEYS"), QStringLiteral("1"));
        return e;
    }

    std::unique_ptr<App> start(const QStringList &args, bool ipc = false)
    {
        const QString socket = ipc ? m_dir.filePath(QStringLiteral("mpv-%1.sock").arg(++m_sockets)) : QString();
        return std::make_unique<App>(env(), socket, args);
    }

    /// A later start with `file`, as a double-click in Explorer or Finder
    /// while the app is open: it hands the file over, which plays at once.
    void handOver(const QString &file)
    {
        App next(env(), QString(), {file});
        QVERIFY(next.process()->waitForFinished(15000));
        QVERIFY2(next.process()->exitCode() == 0, qPrintable(next.log()));
    }

    void writeSettings(const QByteArray &ini)
    {
        QVERIFY(QDir().mkpath(m_settings + QStringLiteral("/VideoPlayer")));
        QFile f(m_settings + QStringLiteral("/VideoPlayer/Video Player.ini"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(ini);
    }

#ifdef VP_HAVE_XCB
    /// Waits until `file` plays, mpv's picture and the X window satisfy
    /// `pred`, and stay so for a moment (a window manager's last nudge).
    /// The picture must have the shape of the video named in `file`
    /// ("color_1920x804.mp4"), so the window of the file before can't pass
    /// for this one's while mpv still shows that.
    template <typename Pred>
    void waitForWindow(App *app, X11 &x, const QString &file, Pred pred, Picture *picOut, WindowOnScreen *winOut,
                       int timeoutMs = 15000)
    {
        static const QRegularExpression size(QStringLiteral("(\\d+)x(\\d+)"));
        const QRegularExpressionMatch m = size.match(file);
        QVERIFY2(m.hasMatch(), qPrintable(file));
        const double aspect = m.captured(1).toDouble() / m.captured(2).toDouble();
        const auto sameShape = [aspect](const Picture &p) {
            return p.pictureWidth() > 0 && p.pictureHeight() > 0
                   && qAbs(double(p.pictureWidth()) / p.pictureHeight() / aspect - 1.0) < 0.02;
        };
        QVERIFY2(app->waitFor([&] { return !app->played().isEmpty() && app->played().constLast() == file; }),
                 qPrintable(QStringLiteral("%1 never started; log:\n%2").arg(file, app->log())));
        QElapsedTimer t;
        t.start();
        Picture pic;
        WindowOnScreen win;
        int heldFor = 0;
        while (t.elapsed() < timeoutMs) {
            const xcb_window_t w = x.findWindow(app->pid());
            const auto p = app->picture();
            const auto s = w ? x.where(w) : std::nullopt;
            if (p && s) {
                pic = *p;
                win = *s;
                // mpv's area is the window's client area: the two readings
                // agree once the resize has reached both.
                const bool settled = pic.w == win.client.width() && pic.h == win.client.height();
                heldFor = settled && sameShape(pic) && pred(pic, win) ? heldFor + 1 : 0;
                if (heldFor >= 3)
                    break;
            }
            QTest::qWait(100);
        }
        *picOut = pic;
        *winOut = win;
        QVERIFY2(heldFor >= 3, qPrintable(QStringLiteral("%1: %2; %3").arg(file, pic.describe(), win.describe())));
    }

    /// The window's client area at `size`, and the picture as wide or as
    /// tall as it (scaled into the window, larger or smaller than stored).
    static auto keptAt(QSize size)
    {
        return [size](const Picture &p, const WindowOnScreen &s) {
            return s.client.size() == size
                   && (p.pictureWidth() >= size.width() - 2 || p.pictureHeight() >= size.height() - 2);
        };
    }

    /// The window fitted to a video of `video`'s shape: no bars, fully on
    /// the screen, and as large as the screen allows (at least 90 % of its
    /// width or height, frame included).
    static bool fitted(const Picture &pic, const WindowOnScreen &win)
    {
        const QRect o = win.outer();
        const bool large = o.width() >= win.screen.width() * 9 / 10 || o.height() >= win.screen.height() * 9 / 10;
        return pic.noBars() && win.onScreen() && large;
    }
#endif

private slots:
    void initTestCase()
    {
#ifdef VP_HAVE_XCB
        if (!qEnvironmentVariableIsEmpty("DISPLAY"))
            m_x = std::make_unique<X11>();
#endif
        QVERIFY2(QFileInfo(kApp).isExecutable(), qPrintable(kApp));
        QVERIFY(m_dir.isValid());
        QVERIFY(QDir().mkpath(folder()));
        // Different sizes, made bigger with zeros at their ends.
        QVERIFY(makeClip(QStringLiteral("clip_160x90.mp4"), inFolder(QStringLiteral("Biggest.mp4")), 3 << 20));
        QVERIFY(makeClip(QStringLiteral("clip_160x90.mp4"), inFolder(QStringLiteral("2nd biggest.mp4")), 2 << 20));
        QVERIFY(makeClip(QStringLiteral("clip_160x90.mp4"), inFolder(QStringLiteral("Middle.mp4")), 1 << 20));
        // Six of one size, made in an order unlike a file manager's.
        for (const char *name : {"B.mp4", "10 b.mp4", "a.mp4", "_Extras.mp4", "2 b.mp4", " leading space.mp4"})
            QVERIFY(makeClip(QStringLiteral("clip_160x90.mp4"), inFolder(QLatin1String(name))));
        QFile notes(inFolder(QStringLiteral("notes.txt")));
        QVERIFY(notes.open(QIODevice::WriteOnly));
        notes.write("Not a video, so not in the list.\n");
        notes.close();
        // Videos of different shapes, each alone in its folder (no folder
        // fill).
        for (const char *name : {"color_1920x804.mp4", "color_720x1280.mp4", "color_3840x2160.mp4",
                                 "color_160x90.mp4"}) {
            const QString dir = m_dir.filePath(QStringLiteral("shapes/") + QLatin1String(name) + QStringLiteral(".d"));
            QVERIFY(QDir().mkpath(dir));
            QVERIFY(makeClip(QLatin1String(name), dir + QLatin1Char('/') + QLatin1String(name)));
        }
    }

    void init()
    {
        m_key = QStringLiteral("vp-shipped-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
        m_settings = m_dir.filePath(QStringLiteral("settings-") + m_key);
        QVERIFY(QDir().mkpath(m_settings));
    }

    // Open a folder: every playable file of it in the list (the text file
    // not), biggest first, the six of one size in a file manager's order.
    void openFolderPlaysBiggestFirst()
    {
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("speed=8"), folder()});
        const int n = int(folderOrder().size());
        QVERIFY2(app->waitFor([&] { return app->played().size() >= n; }, 30000), qPrintable(app->log()));
        QCOMPARE(app->played(), folderOrder());
        QCOMPARE(app->positions().constFirst(), QStringLiteral("1/%1").arg(n));
        QCOMPARE(app->positions().constLast(), QStringLiteral("%1/%1").arg(n));
    }

    // Open one video: its folder's other videos join the list, sorted by
    // size, and it plays first; the smaller ones follow it.
    void openOneVideoBringsItsFolder()
    {
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("speed=8"),
                          inFolder(QStringLiteral("Middle.mp4"))});
        const QStringList order = folderOrder();
        const int n = int(order.size());
        const int from = int(order.indexOf(QStringLiteral("Middle.mp4")));
        QVERIFY2(app->waitFor([&] { return app->played().size() >= n - from; }, 30000), qPrintable(app->log()));
        QCOMPARE(app->positions().constFirst(), QStringLiteral("%1/%2").arg(from + 1).arg(n));
        QCOMPARE(app->played(), order.mid(from));
    }

    // Several files on one command line (Explorer starts the app so with
    // files dropped on its shortcut): biggest first, whatever their order.
    void commandLineFilesPlayBiggestFirst()
    {
        const QStringList given{QStringLiteral("a.mp4"), QStringLiteral("Middle.mp4"), QStringLiteral("2 b.mp4"),
                                QStringLiteral("Biggest.mp4"), QStringLiteral("10 b.mp4"),
                                QStringLiteral("2nd biggest.mp4")};
        QStringList args{QStringLiteral("--mpv-option"), QStringLiteral("speed=8")};
        for (const QString &name : given)
            args << inFolder(name);
        auto app = start(args);
        QVERIFY2(app->waitFor([&] { return app->played().size() >= given.size(); }, 30000), qPrintable(app->log()));
        QCOMPARE(app->played(),
                 (QStringList{QStringLiteral("Biggest.mp4"), QStringLiteral("2nd biggest.mp4"),
                              QStringLiteral("Middle.mp4"), QStringLiteral("2 b.mp4"), QStringLiteral("10 b.mp4"),
                              QStringLiteral("a.mp4")}));
        QCOMPARE(app->positions().constFirst(), QStringLiteral("1/%1").arg(given.size()));
    }

    // Files of one size on one command line: in a file manager's order, as
    // a drop on the window plays them (Explorer puts the file grabbed
    // first; here "a").
    void commandLineFilesOfOneSizeInNameOrder()
    {
        const QStringList given{QStringLiteral("a.mp4"), QStringLiteral("10 b.mp4"), QStringLiteral("_Extras.mp4"),
                                QStringLiteral("2 b.mp4")};
        QStringList args{QStringLiteral("--mpv-option"), QStringLiteral("speed=8")};
        for (const QString &name : given)
            args << inFolder(name);
        auto app = start(args);
        QVERIFY2(app->waitFor([&] { return app->played().size() >= given.size(); }, 30000), qPrintable(app->log()));
        QCOMPARE(app->played(), (QStringList{QStringLiteral("_Extras.mp4"), QStringLiteral("2 b.mp4"),
                                             QStringLiteral("10 b.mp4"), QStringLiteral("a.mp4")}));
    }

    // As shipped, with nothing saved (a fresh install): the window opens at
    // its first-start size and keeps it as the video changes. The person
    // gives it a size of their own (as one drags it to half the screen);
    // each new video (here, each opened from Explorer or Finder while the
    // app is open), huge, tiny or tall, keeps that size and scales into it.
    // W (Fit) then sizes the window to the video, with no bars, on screen.
    void freshInstallKeepsTheWindowSize()
    {
#ifndef VP_HAVE_XCB
        QSKIP("Needs X11 (libxcb) to see the window from outside");
#else
        if (qEnvironmentVariableIsEmpty("DISPLAY"))
            QSKIP("No X display (DISPLAY is not set)");
        X11 &x = *m_x;
        QVERIFY2(x.ok(), "Can't connect to the X display in DISPLAY");
        QVERIFY2(!QFile::exists(m_settings + QStringLiteral("/VideoPlayer/Video Player.ini")), "nothing saved");
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"),
                          shape("color_1920x804.mp4.d/color_1920x804.mp4")}, true);
        Picture pic;
        WindowOnScreen win;
        // The first start's size (WindowSizer::kDefaultSize), the wide film
        // inside it with bars above and below: not fitted to the film.
        const QSize first(960, 600);
        STEP_KEPT(app.get(), x, "color_1920x804.mp4", first, pic, win);
        QVERIFY2(pic.top > 10 && pic.bottom > 10, qPrintable(pic.describe()));

        // The person's own size.
        const QSize mine(700, 600);
        x.resize(x.findWindow(app->pid()), mine);
        STEP_KEPT(app.get(), x, "color_1920x804.mp4", mine, pic, win);

        // 4K: shrunk into it.
        handOver(shape("color_3840x2160.mp4.d/color_3840x2160.mp4"));
        if (QTest::currentTestFailed())
            return;
        STEP_KEPT(app.get(), x, "color_3840x2160.mp4", mine, pic, win);
        QVERIFY2(pic.pictureWidth() <= mine.width() && pic.top > 80, qPrintable(pic.describe()));

        // A tiny video: scaled up to the window's width (160x90 shown 700x394).
        handOver(shape("color_160x90.mp4.d/color_160x90.mp4"));
        if (QTest::currentTestFailed())
            return;
        STEP_KEPT(app.get(), x, "color_160x90.mp4", mine, pic, win);
        QVERIFY2(pic.pictureWidth() >= mine.width() - 2, qPrintable(pic.describe()));

        // A portrait video: as tall as the window, bars at the sides.
        handOver(shape("color_720x1280.mp4.d/color_720x1280.mp4"));
        if (QTest::currentTestFailed())
            return;
        STEP_KEPT(app.get(), x, "color_720x1280.mp4", mine, pic, win);
        QVERIFY2(pic.left > 100 && pic.right > 100, qPrintable(pic.describe()));

        // W: the window fits the portrait video, no bars, on screen.
        QVERIFY(x.pressKey(x.findWindow(app->pid()), 'w'));
        STEP_FIT(app.get(), x, "color_720x1280.mp4", pic, win);
        QVERIFY2(win.client.height() > win.client.width(), qPrintable(win.describe()));
#endif
    }

    // With the automatic Fit turned on by its setting, as the person does
    // with "Fit Every Video Automatically" in the right-click menu: each
    // new video (here, each opened from Explorer or Finder while the app
    // is open) resizes the window to its shape, with no bars, as large as
    // the screen allows, on screen. Then the person resizes the window,
    // and W fits it again.
    void everyVideoFitsWithAutomaticFitOn()
    {
#ifndef VP_HAVE_XCB
        QSKIP("Needs X11 (libxcb) to see the window from outside");
#else
        if (qEnvironmentVariableIsEmpty("DISPLAY"))
            QSKIP("No X display (DISPLAY is not set)");
        X11 &x = *m_x;
        QVERIFY2(x.ok(), "Can't connect to the X display in DISPLAY");
        writeSettings("[view]\nautoFit=true\n");
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"),
                          shape("color_1920x804.mp4.d/color_1920x804.mp4")}, true);
        Picture pic;
        WindowOnScreen win;
        STEP_FIT(app.get(), x, "color_1920x804.mp4", pic, win);
        QVERIFY2(win.client.width() > 2 * win.client.height(), qPrintable(win.describe()));
        const QRect wide = win.client;

        handOver(shape("color_720x1280.mp4.d/color_720x1280.mp4"));
        if (QTest::currentTestFailed())
            return;
        STEP_FIT(app.get(), x, "color_720x1280.mp4", pic, win);
        QVERIFY2(win.client.height() > win.client.width(), qPrintable(win.describe()));
        QVERIFY(win.client.size() != wide.size());

        // Bigger than the screen: shrunk onto it.
        handOver(shape("color_3840x2160.mp4.d/color_3840x2160.mp4"));
        if (QTest::currentTestFailed())
            return;
        STEP_FIT(app.get(), x, "color_3840x2160.mp4", pic, win);

        // The person drags the window to another shape: kept, with bars,
        // until W (Fit) sizes it to the video again.
        const xcb_window_t w = x.findWindow(app->pid());
        x.resize(w, QSize(700, 600));
        waitForWindow(app.get(), x, QStringLiteral("color_3840x2160.mp4"),
                      [](const Picture &p, const WindowOnScreen &s) {
                          return s.client.size() == QSize(700, 600) && p.top + p.bottom > 100;
                      },
                      &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY(x.pressKey(w, 'w'));
        STEP_FIT(app.get(), x, "color_3840x2160.mp4", pic, win);
#endif
    }

    // With the automatic Fit turned off by its setting, as a person does in
    // the right-click menu after turning it on: the window keeps the size they gave it, whatever video
    // comes, and the video scales into it (a small one up, a huge one
    // down). W still fits the window to the video, with no bars, on screen.
    void keptSizeWithAutomaticFitOff()
    {
#ifndef VP_HAVE_XCB
        QSKIP("Needs X11 (libxcb) to see the window from outside");
#else
        if (qEnvironmentVariableIsEmpty("DISPLAY"))
            QSKIP("No X display (DISPLAY is not set)");
        X11 &x = *m_x;
        QVERIFY2(x.ok(), "Can't connect to the X display in DISPLAY");
        const QSize mine(900, 500);
        writeSettings("[view]\nautoFit=false\n\n[window]\nversion=1\nx=120\ny=100\nwidth=900\nheight=500\n"
                      "maximized=false\n");
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"),
                          shape("color_1920x804.mp4.d/color_1920x804.mp4")}, true);
        Picture pic;
        WindowOnScreen win;
        const auto kept = [mine](const Picture &p, const WindowOnScreen &s) {
            // The size given, and the picture as wide or as tall as the
            // window, with bars on the other sides.
            return s.client.size() == mine && (p.pictureWidth() >= mine.width() - 2 || p.pictureHeight() >= mine.height() - 2)
                   && p.top + p.bottom + p.left + p.right > 10;
        };
        waitForWindow(app.get(), x, QStringLiteral("color_1920x804.mp4"), kept, &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY2(pic.top > 10 && pic.bottom > 10, qPrintable(pic.describe()));   // a wide film: bars above and below

        // A tiny video: scaled up to the window (160x90 shown about 889x500).
        handOver(shape("color_160x90.mp4.d/color_160x90.mp4"));
        if (QTest::currentTestFailed())
            return;
        waitForWindow(app.get(), x, QStringLiteral("color_160x90.mp4"), kept, &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY2(pic.pictureHeight() >= mine.height() - 2 && pic.pictureWidth() > 800, qPrintable(pic.describe()));

        // 4K: shrunk into the same window.
        handOver(shape("color_3840x2160.mp4.d/color_3840x2160.mp4"));
        if (QTest::currentTestFailed())
            return;
        waitForWindow(app.get(), x, QStringLiteral("color_3840x2160.mp4"), kept, &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY2(pic.pictureWidth() <= mine.width() && pic.pictureHeight() <= mine.height(), qPrintable(pic.describe()));

        // A portrait video: bars at the sides, the window as it was.
        handOver(shape("color_720x1280.mp4.d/color_720x1280.mp4"));
        if (QTest::currentTestFailed())
            return;
        waitForWindow(app.get(), x, QStringLiteral("color_720x1280.mp4"), kept, &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY2(pic.left > 100 && pic.right > 100, qPrintable(pic.describe()));

        // W: the window fits the portrait video, no bars, on screen.
        QVERIFY(x.pressKey(x.findWindow(app->pid()), 'w'));
        STEP_FIT(app.get(), x, "color_720x1280.mp4", pic, win);
        QVERIFY2(win.client.height() > win.client.width(), qPrintable(win.describe()));

        // And a wide one, after W again.
        handOver(shape("color_1920x804.mp4.d/color_1920x804.mp4"));
        if (QTest::currentTestFailed())
            return;
        // Not fitted by itself: the window stays as it was (the Fit's size,
        // now the person's), the film with bars.
        waitForWindow(app.get(), x, QStringLiteral("color_1920x804.mp4"),
                      [size = win.client.size()](const Picture &p, const WindowOnScreen &s) {
                          return s.client.size() == size && p.top + p.bottom > 100;
                      },
                      &pic, &win);
        if (QTest::currentTestFailed())
            return;
        QVERIFY(x.pressKey(x.findWindow(app->pid()), 'w'));
        STEP_FIT(app.get(), x, "color_1920x804.mp4", pic, win);
        QVERIFY2(win.client.width() > 2 * win.client.height(), qPrintable(win.describe()));
#endif
    }
};

QTEST_GUILESS_MAIN(TestShipped)
#include "tst_shipped.moc"
