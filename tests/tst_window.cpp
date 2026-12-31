// The real player window: playlist building (folders, drops, the Open Files
// and Add to Playlist windows, dragging rows to reorder), the controls,
// the keyboard, fading, the remembered volume, and the look (the app's own
// stylesheet is loaded, as in main.cpp).
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null).

#include "DragPoint.h"
#include "EveryTurn.h"
#include "FakeMediaControls.h"
#include "HoldMpv.h"
#include "KeysActive.h"
#include "LoadsSince.h"
#ifdef Q_OS_MACOS
#include "MacWindows.h"
#endif
#include "OwnSettings.h"
#include "Skip.h"
#include "ShortWindow.h"
#include "SignalWait.h"
#include "SlowDrive.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "player/ReadStops.h"
#include "player/VrFinder.h"
#include "playlist/Playlist.h"
#include "power/KeepAwake.h"
#include "ui/ControlBar.h"
#include "ui/DropZone.h"
#include "ui/EmptyState.h"
#include "ui/JumpSlider.h"
#include "ui/MediaKeys.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/UiTiming.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QGraphicsOpacityEffect>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMenuBar>
#include <QPointer>
#include <QProcess>
#include <QMessageBox>
#include <QMimeData>
#include <QProxyStyle>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTreeView>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTextLayout>
#include <QThread>
#include <QTest>
#include <QTimer>
#include <QtEndian>
#include <QtTest/qtestspontaneevent.h>
#include <QUrl>
#include <QWheelEvent>
#include <QWindow>
#include <QScopeGuard>

#ifdef VP_HAVE_XCB
#include <QtGui/qguiapplication_platform.h>
#include <xcb/xcb.h>

#include <cstdlib>
#endif

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace {

// The macOS style's way with a slider: a left click sets it where it lands,
// by the style's own sums. JumpSlider then holds the handle itself rather
// than through QSlider; with this, that way runs on Linux too.
class ClickSetsSliderStyle : public QProxyStyle
{
public:
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *returnData) const override
    {
        if (hint == SH_Slider_AbsoluteSetButtons)
            return Qt::LeftButton;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const char *name)
{
    return kData + QLatin1Char('/') + QLatin1String(name);
}

/// The window's requests to keep the screen on (power/KeepAwake.h), asked
/// of this stand-in instead of the system: counted, never sent.
struct ScreenRequests
{
    int held = 0;
    bool outOfTurn = false;   // held twice, or let go of when not held
};
class StandInScreenRequest final : public keepawake::Backend
{
public:
    explicit StandInScreenRequest(std::shared_ptr<ScreenRequests> r) : m_r(std::move(r)) {}
    void hold() override { m_r->outOfTurn |= (++m_r->held != 1); }
    void release() override { m_r->outOfTurn |= (--m_r->held != 0); }

private:
    std::shared_ptr<ScreenRequests> m_r;
};

/// Sends `paths` to `target` as a drag and drop from a file manager, at
/// `where` (-1, -1: the middle; over a video, that is "Add to playlist").
void drop(QWidget *target, const QStringList &paths, Qt::KeyboardModifiers mods = Qt::NoModifier,
          QPointF where = QPointF(-1, -1))
{
    QMimeData mime;
    QList<QUrl> urls;
    for (const QString &p : paths)
        urls.append(QUrl::fromLocalFile(p));
    mime.setUrls(urls);
    const QPointF pos = where.x() < 0 ? QPointF(target->width() / 2.0, target->height() / 2.0) : where;
    QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, mods);
    QApplication::sendEvent(target, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, mods);
    QApplication::sendEvent(target, &dropEvent);
    QVERIFY(dropEvent.isAccepted());
}

/// WCAG contrast ratio of two colours (1 to 21; 4.5 is the usual minimum
/// for text).
double contrast(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &c) {
        const auto channel = [](double v) {
            return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.redF()) + 0.7152 * channel(c.greenF()) + 0.0722 * channel(c.blueF());
    };
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

/// Text of the visible labels, buttons, fields and lists in `dialog` whose
/// colour is too close to the colour it is drawn on, e.g. light text on a
/// light dialog. Empty when everything reads.
QStringList unreadable(QWidget *dialog)
{
    QStringList bad;
    const auto check = [&](QWidget *w, QPalette::ColorRole fg, QPalette::ColorRole bg, const QString &what) {
        if (!w->isVisibleTo(dialog))
            return;
        const QPalette p = w->palette();
        const double ratio = contrast(p.color(fg), p.color(bg));
        if (ratio < 4.5)
            bad.append(QStringLiteral("%1 \"%2\" %3 on %4 (%5:1)")
                           .arg(QLatin1String(w->metaObject()->className()), what.left(30),
                                p.color(fg).name(), p.color(bg).name())
                           .arg(ratio, 0, 'f', 1));
    };
    // A label is drawn on the dialog's own background.
    const QColor window = dialog->palette().color(QPalette::Window);
    for (QLabel *l : dialog->findChildren<QLabel *>()) {
        if (l->isVisibleTo(dialog) && !l->text().isEmpty()) {
            const QColor text = l->palette().color(l->foregroundRole());
            const double ratio = contrast(text, window);
            if (ratio < 4.5)
                bad.append(QStringLiteral("QLabel \"%1\" %2 on %3 (%4:1)")
                               .arg(l->text().left(30), text.name(), window.name()).arg(ratio, 0, 'f', 1));
        }
    }
    for (QPushButton *b : dialog->findChildren<QPushButton *>())
        check(b, QPalette::ButtonText, QPalette::Button, b->text());
    for (QLineEdit *e : dialog->findChildren<QLineEdit *>())
        check(e, QPalette::Text, QPalette::Base, e->objectName());
    for (QAbstractItemView *v : dialog->findChildren<QAbstractItemView *>())
        check(v, QPalette::Text, QPalette::Base, v->objectName());
    return bad;
}

/// A light and a dark system palette, as the two modes of Windows and macOS.
QList<QPair<QString, QPalette>> lightAndDark()
{
    QPalette light;
    light.setColor(QPalette::Window, QColor(0xF0, 0xF0, 0xF0));
    light.setColor(QPalette::WindowText, Qt::black);
    light.setColor(QPalette::Base, Qt::white);
    light.setColor(QPalette::Text, Qt::black);
    light.setColor(QPalette::Button, QColor(0xF0, 0xF0, 0xF0));
    light.setColor(QPalette::ButtonText, Qt::black);
    QPalette dark;
    dark.setColor(QPalette::Window, QColor(0x2B, 0x2B, 0x2B));
    dark.setColor(QPalette::WindowText, Qt::white);
    dark.setColor(QPalette::Base, QColor(0x1E, 0x1E, 0x1E));
    dark.setColor(QPalette::Text, Qt::white);
    dark.setColor(QPalette::Button, QColor(0x3C, 0x3C, 0x3C));
    dark.setColor(QPalette::ButtonText, Qt::white);
    return {{QStringLiteral("light"), light}, {QStringLiteral("dark"), dark}};
}

/// While it lives, the window's message, Undo and fade delays run at a
/// quarter of their length (ui/UiTiming.h), for the checks that wait for a
/// message to go or the controls to fade: the delays keep their order and
/// their lengths against each other.
class QuickerMessages
{
public:
    QuickerMessages() { uitiming::setScaleForTests(0.25); }
    ~QuickerMessages() { uitiming::setScaleForTests(1.0); }
    QuickerMessages(const QuickerMessages &) = delete;
    QuickerMessages &operator=(const QuickerMessages &) = delete;
};

/// The native window that mpv draws the picture into while nothing covers
/// it (MpvVideoWidget, "drawing directly"), if it is up.
QWindow *directVideoWindow()
{
    for (QWindow *w : QGuiApplication::allWindows()) {
        if (w->objectName() == QLatin1String("DirectVideoWindow") && w->isVisible())
            return w;
    }
    return nullptr;
}

/// One notch of the mouse wheel over the middle of `w`, as the system hands
/// it over: spontaneous, so Qt passes it on to the parents while the widget
/// under the pointer leaves it, up to the window (QTest has no wheel, and a
/// plain sendEvent stops at the widget it is sent to). The way QTest itself
/// sends its key presses.
void systemWheel(QWidget *w, int dy)
{
    const QPointF at(w->width() / 2.0, w->height() / 2.0);
    QWheelEvent e(at, w->mapToGlobal(at), QPoint(), QPoint(0, dy), Qt::NoButton, Qt::NoModifier,
                  Qt::NoScrollPhase, false);
    QSpontaneKeyEvent::setSpontaneous(&e);
    QApplication::instance()->notify(w, &e);
}

/// Plays at `speed` times normal speed, for checks that wait for a file to
/// play to its end: mpv gets there sooner, and the end, the next file and
/// the hold on the last frame happen as they do at normal speed. Each test
/// has a new window, so the next one starts at normal speed.
void setSpeed(MpvPlayer *player, double speed)
{
    player->setMpvProperty(QStringLiteral("speed"), speed);
}

QStringList names(const Playlist *p)
{
    QStringList out;
    for (const QString &f : p->files())
        out.append(QFileInfo(f).fileName());
    return out;
}

/// Right-clicks the playlist row `row` and returns the menu that opens.
QMenu *rightClickRow(PlaylistView *view, int row)
{
    const QPoint pos = view->visualRect(view->model()->index(row, 0)).center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, view->viewport()->mapToGlobal(pos));
    QApplication::sendEvent(view->viewport(), &event);
    QMenu *menu = nullptr;
    QTest::qWaitFor([&menu] { return (menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())); }, 2000);
    return menu;
}

/// The Keyboard Shortcuts list's text: its columns, one after another.
QString keysListText(const QWidget *list)
{
    QString text;
    for (const QLabel *column : list->findChildren<QLabel *>(QStringLiteral("KeyboardShortcutsColumn")))
        text += column->text();
    return text;
}

QAction *menuAction(QMenu *menu, const char *name)
{
    for (QAction *a : menu->actions()) {
        if (a->objectName() == QLatin1String(name))
            return a;
    }
    return nullptr;
}

/// Plays the person at the app's own Open Files or Add to Playlist window,
/// as it shows on Linux (Qt's own dialog: Windows and macOS show the
/// system's, which no test can drive). Once the window is up, it goes to
/// `folder`, clicks `picks` there in the order given (Ctrl held from the
/// second on, so each joins the selection) and presses Open; with no picks
/// it presses Cancel. Make it, then open the window: it acts while the
/// window runs.
class FileDialogPerson : public QObject
{
public:
    FileDialogPerson(QString folder, QStringList picks)
        : m_folder(std::move(folder))
        , m_picks(std::move(picks))
    {
        connect(&m_poll, &QTimer::timeout, this, &FileDialogPerson::step);
        m_poll.start(20);
        m_clock.start();
    }

    bool done = false;
    QString title;          // the window's title
    QStringList handed;     // what the window held as picked when Open was pressed
    QString failure;        // empty unless something went wrong

private:
    void step()
    {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!dialog || !dialog->isVisible()) {
            if (m_clock.elapsed() > 15000) {
                failure = QStringLiteral("no file window came up");
                m_poll.stop();
            }
            return;
        }
        if (title.isEmpty()) {
            title = dialog->windowTitle();
            dialog->setDirectory(m_folder);
            return;
        }
        // The list or the details view, whichever the window shows.
        QAbstractItemView *view = dialog->findChild<QListView *>(QStringLiteral("listView"));
        if (!view || !view->isVisible())
            view = dialog->findChild<QTreeView *>(QStringLiteral("treeView"));
        auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
        if (!view || !view->isVisible() || !buttons) {
            failure = QStringLiteral("not Qt's own file window");
            m_poll.stop();
            dialog->reject();
            return;
        }
        // The folder is read a moment after the window goes there.
        QList<QModelIndex> rows;
        const QModelIndex root = view->rootIndex();
        for (const QString &pick : m_picks) {
            for (int row = 0; row < view->model()->rowCount(root); ++row) {
                const QModelIndex index = view->model()->index(row, 0, root);
                if (index.data().toString() == pick)
                    rows.append(index);
            }
        }
        if (rows.size() < m_picks.size()) {
            if (m_clock.elapsed() > 15000) {
                failure = QStringLiteral("the window doesn't list all of: ") + m_picks.join(QStringLiteral(", "));
                m_poll.stop();
                dialog->reject();
            }
            return;
        }
        m_poll.stop();
        if (m_picks.isEmpty()) {
            QTest::mouseClick(buttons->button(QDialogButtonBox::Cancel), Qt::LeftButton);
            done = true;
            return;
        }
        for (int i = 0; i < rows.size(); ++i) {
            view->scrollTo(rows.at(i));
            QTest::mouseClick(view->viewport(), Qt::LeftButton, i == 0 ? Qt::NoModifier : Qt::ControlModifier,
                              view->visualRect(rows.at(i)).center());
        }
        handed = dialog->selectedFiles();
        done = true;
        QTest::mouseClick(buttons->button(QDialogButtonBox::Open), Qt::LeftButton);
    }

    QString m_folder;
    QStringList m_picks;
    QTimer m_poll;
    QElapsedTimer m_clock;
};

/// Drags rows of the playlist panel with the mouse, as a person does: clicks
/// the first of `rows`, Ctrl+clicks the others, presses on the first one,
/// moves the mouse and lets go at `to` (in the list's viewport). A real drag
/// (QDrag, as the mouse starts it), so the panel's own drop code runs.
bool dragRows(PlaylistView *view, const QList<int> &rows, QPoint to)
{
    QWidget *area = view->viewport();
    const auto centre = [view](int row) { return view->visualRect(view->model()->index(row, 0)).center(); };
    for (int i = 0; i < rows.size(); ++i)
        QTest::mouseClick(area, Qt::LeftButton, i == 0 ? Qt::NoModifier : Qt::ControlModifier, centre(rows.at(i)));
    const QPoint from = centre(rows.first());
    const int step = from.y() < to.y() ? 1 : -1;
    const QPoint start = from + QPoint(0, step * (QApplication::startDragDistance() + 4));
    bool letGo = false;
    // Runs inside the drag: moves on to `to` and lets go there. A timer of
    // this function's own, so it can't fire once the function has returned.
    QTimer letGoTimer;
    letGoTimer.setSingleShot(true);
    QObject::connect(&letGoTimer, &QTimer::timeout, view, [&] {
        QTest::mouseMove(area, (start + to) / 2);
        QTest::mouseMove(area, to);
        QTest::mouseRelease(area, Qt::LeftButton, Qt::NoModifier, to);
        letGo = true;
    });
    letGoTimer.start(50);
    QTest::mousePress(area, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(area, from + QPoint(0, step * 2));
    QTest::mouseMove(area, start);   // past the drag distance: the drag starts, and runs until let go
    return QTest::qWaitFor([&] { return letGo; }, 5000);
}

/// Where to let go of a drag in the playlist panel to put rows just before
/// `row` (count(): after the last).
QPoint dropBefore(PlaylistView *view, int row)
{
    const int count = view->model()->rowCount();
    if (row >= count) {
        const QRect last = view->visualRect(view->model()->index(count - 1, 0));
        return QPoint(last.center().x(), last.bottom() - 2);
    }
    const QRect rect = view->visualRect(view->model()->index(row, 0));
    return QPoint(rect.center().x(), rect.top() + 2);
}

/// Presses and lets go of a key with no letter, like the keyboard's media
/// keys, the way a key press reaches Qt, shortcuts first. (QTest::keyClick()
/// takes only keys with a letter.) Nothing else runs in between: no event
/// from mpv is handled during the call.
void pressKey(QWidget *window, Qt::Key code)
{
    QTest::sendKeyEvent(QTest::Press, window, code, QString(), Qt::NoModifier);
    QTest::sendKeyEvent(QTest::Release, window, code, QString(), Qt::NoModifier);
}

#ifdef VP_HAVE_XCB
/// The X server's time now, as a real key press carries it: read from a
/// property change on a window of a connection of its own. Qt asks the
/// window manager or the X server to activate a window with the time of the
/// last X event it saw; the server ignores a request older than the last
/// focus change, so a key that carries no time can leave Qt asking with a
/// stale one, as a keyboard's own key never does.
xcb_timestamp_t serverTime()
{
    xcb_connection_t *c = xcb_connect(nullptr, nullptr);
    xcb_timestamp_t time = XCB_CURRENT_TIME;
    if (c && !xcb_connection_has_error(c)) {
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
        const xcb_window_t w = xcb_generate_id(c);
        const uint32_t events = XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_create_window(c, XCB_COPY_FROM_PARENT, w, root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                          XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &events);
        xcb_change_property(c, XCB_PROP_MODE_APPEND, w, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, 0, nullptr);
        xcb_flush(c);
        while (xcb_generic_event_t *event = xcb_wait_for_event(c)) {
            const bool property = (event->response_type & ~0x80) == XCB_PROPERTY_NOTIFY;
            if (property)
                time = reinterpret_cast<xcb_property_notify_event_t *>(event)->time;
            free(event);
            if (property)
                break;
        }
    }
    if (c)
        xcb_disconnect(c);
    return time;
}
#endif

/// Brings `window` to the front with the keyboard, as a click on it does: a
/// click carries the X server's time, which the window manager weighs
/// against the time of the window in front (openbox refuses an older
/// request), so Qt first sees an X event of now on that window (an empty
/// property change) and asks with that time.
void activateAsAClickDoes(QWidget *window)
{
#ifdef VP_HAVE_XCB
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        xcb_connection_t *c = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        static const char name[] = "_VP_TEST_NOW";
        xcb_intern_atom_reply_t *atom =
            xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, uint16_t(sizeof name - 1), name), nullptr);
        if (atom) {
            xcb_change_property(c, XCB_PROP_MODE_APPEND, xcb_window_t(window->winId()), atom->atom,
                                XCB_ATOM_STRING, 8, 0, nullptr);
            xcb_flush(c);
            free(atom);
            QTest::qWait(50);   // Qt reads the change, and its time
        }
    }
#endif
    window->windowHandle()->requestActivate();
}

/// Whether `upper` stands in front of `lower`, by the system's own stacking
/// order: on Linux the X server's (the root window's children, bottom to
/// top: each window itself, or the frame a window manager put around it).
/// Says in `seen` what it found. No answer where the test can't ask the
/// system (not X11).
std::optional<bool> stackedInFront(QWidget *upper, QWidget *lower, QString *seen)
{
#ifdef VP_HAVE_XCB
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        xcb_connection_t *c = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        const auto topLevel = [c](xcb_window_t w) {
            for (;;) {
                xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, w), nullptr);
                if (!tree)
                    return xcb_window_t(XCB_NONE);
                const xcb_window_t parent = tree->parent;
                const xcb_window_t root = tree->root;
                free(tree);
                if (parent == root || parent == XCB_NONE)
                    return w;
                w = parent;
            }
        };
        const xcb_window_t up = topLevel(xcb_window_t(upper->winId()));
        const xcb_window_t low = topLevel(xcb_window_t(lower->winId()));
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
        xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, root), nullptr);
        int upAt = -1;
        int lowAt = -1;
        if (tree) {
            const xcb_window_t *kids = xcb_query_tree_children(tree);
            const int count = xcb_query_tree_children_length(tree);
            for (int i = 0; i < count; ++i) {
                if (kids[i] == up)
                    upAt = i;
                if (kids[i] == low)
                    lowAt = i;
            }
            free(tree);
        }
        *seen = QStringLiteral("X stacking, bottom to top: %1 at %2, %3 at %4")
                    .arg(upper->objectName())
                    .arg(upAt)
                    .arg(lower->objectName().isEmpty() ? QString::fromLatin1(lower->metaObject()->className())
                                                       : lower->objectName())
                    .arg(lowAt);
        if (upAt < 0 || lowAt < 0)
            return false;
        return upAt > lowAt;
    }
#endif
    Q_UNUSED(upper);
    Q_UNUSED(lower);
    *seen = QStringLiteral("no stacking order to read here");
    return std::nullopt;
}

#ifdef VP_HAVE_XCB
/// Whether `window` stands in front of another program's X window `other`,
/// by the X server's stacking order (each window, or the frame a window
/// manager put around it, among the root window's children). Says in `seen`
/// what it found.
bool xStackedInFront(QWidget *window, xcb_window_t other, QString *seen)
{
    xcb_connection_t *c = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
    const auto topLevel = [c](xcb_window_t w) {
        for (;;) {
            xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, w), nullptr);
            if (!tree)
                return xcb_window_t(XCB_NONE);
            const xcb_window_t parent = tree->parent;
            const xcb_window_t root = tree->root;
            free(tree);
            if (parent == root || parent == XCB_NONE)
                return w;
            w = parent;
        }
    };
    const xcb_window_t up = topLevel(xcb_window_t(window->winId()));
    const xcb_window_t low = topLevel(other);
    const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, root), nullptr);
    int upAt = -1;
    int lowAt = -1;
    if (tree) {
        const xcb_window_t *kids = xcb_query_tree_children(tree);
        const int count = xcb_query_tree_children_length(tree);
        for (int i = 0; i < count; ++i) {
            if (kids[i] == up)
                upAt = i;
            if (kids[i] == low)
                lowAt = i;
        }
        free(tree);
    }
    *seen = QStringLiteral("X stacking, bottom to top: the player at %1, the other program at %2").arg(upAt).arg(lowAt);
    return upAt >= 0 && lowAt >= 0 && upAt > lowAt;
}
#endif

/// Whether a window manager runs on this X display (it names its own
/// window in _NET_SUPPORTING_WM_CHECK on the root). False off X11.
bool windowManagerRuns()
{
#ifdef VP_HAVE_XCB
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        xcb_connection_t *c = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        static const char name[] = "_NET_SUPPORTING_WM_CHECK";
        xcb_intern_atom_reply_t *atom =
            xcb_intern_atom_reply(c, xcb_intern_atom(c, 1, uint16_t(sizeof name - 1), name), nullptr);
        if (!atom)
            return false;
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
        xcb_get_property_reply_t *prop = xcb_get_property_reply(
            c, xcb_get_property(c, 0, root, atom->atom, XCB_ATOM_WINDOW, 0, 1), nullptr);
        free(atom);
        const bool runs = prop && xcb_get_property_value_length(prop) >= 4;
        free(prop);
        return runs;
    }
#endif
    return false;
}

/// Presses and lets go of `key` (F1, Return, keypad Enter or Esc) the way a
/// keyboard's own key arrives: at the window that the system gives the
/// keyboard to, not at a widget the test picks. On Linux that window is the
/// X server's: the key goes to the X input focus window as an X key event
/// with the server's time, through Qt's X11 support like a real one (a
/// keyboard's key that the X server delivers there, as an event of its own
/// sent from this program). Elsewhere it goes to the window Qt says the
/// system gave the keyboard (QGuiApplication::focusWindow()). Says in
/// `where` which window took it. False if the system gives the keyboard to
/// no window of this program.
///
/// systemKeyboardWindow() is that window (null if none of this program's),
/// and says in `where` which it is.
QWindow *systemKeyboardWindow(QString *where)
{
#ifdef VP_HAVE_XCB
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
        if (!x11) {
            *where = QStringLiteral("no X11 connection");
            return nullptr;
        }
        xcb_connection_t *c = x11->connection();
        xcb_get_input_focus_reply_t *focus = xcb_get_input_focus_reply(c, xcb_get_input_focus(c), nullptr);
        const xcb_window_t focused = focus ? focus->focus : xcb_window_t(XCB_NONE);
        free(focus);
        for (QWindow *w : QGuiApplication::allWindows()) {
            if (w->handle() && xcb_window_t(w->winId()) == focused) {
                *where = QStringLiteral("X input focus: %1 (0x%2)").arg(w->objectName()).arg(focused, 0, 16);
                return w;
            }
        }
        *where = QStringLiteral("X input focus: 0x%1, no window of this program").arg(focused, 0, 16);
        return nullptr;
    }
#endif
    QWindow *w = QGuiApplication::focusWindow();
    *where = w ? QStringLiteral("the system's focus window: ") + w->objectName()
               : QStringLiteral("no window of this program has the keyboard");
    return w;
}

bool pressAsTheKeyboardDoes(Qt::Key key, QString *where)
{
    QWindow *target = systemKeyboardWindow(where);
    if (!target)
        return false;
#ifdef VP_HAVE_XCB
    if (QGuiApplication::platformName() == QLatin1String("xcb")) {
        xcb_connection_t *c = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
        const xcb_window_t focused = xcb_window_t(target->winId());
        // The key's code in the X server's keyboard map.
        uint32_t keysym = 0;
        switch (key) {
        case Qt::Key_Return: keysym = 0xff0d; break;   // XK_Return
        case Qt::Key_Enter: keysym = 0xff8d; break;    // XK_KP_Enter
        case Qt::Key_Escape: keysym = 0xff1b; break;   // XK_Escape
        case Qt::Key_F1: keysym = 0xffbe; break;       // XK_F1
        case Qt::Key_Space: keysym = 0x0020; break;    // XK_space
        case Qt::Key_M: keysym = 0x006d; break;        // XK_m
        case Qt::Key_Right: keysym = 0xff53; break;    // XK_Right
        default: *where = QStringLiteral("a key this helper doesn't know"); return false;
        }
        const xcb_setup_t *setup = xcb_get_setup(c);
        const uint8_t first = setup->min_keycode;
        xcb_get_keyboard_mapping_reply_t *map = xcb_get_keyboard_mapping_reply(
            c, xcb_get_keyboard_mapping(c, first, uint8_t(setup->max_keycode - first + 1)), nullptr);
        xcb_keycode_t code = 0;
        if (map) {
            const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(map);
            const int per = map->keysyms_per_keycode;
            const int count = xcb_get_keyboard_mapping_keysyms_length(map);
            for (int i = 0; i < count && !code; ++i) {
                if (syms[i] == keysym)
                    code = xcb_keycode_t(first + i / per);
            }
            free(map);
        }
        if (!code) {
            *where += QStringLiteral(", but the key isn't on the X server's keyboard");
            return false;
        }
        const xcb_window_t root = xcb_setup_roots_iterator(setup).data->root;
        const xcb_timestamp_t time = serverTime();
        for (const uint8_t type : {uint8_t(XCB_KEY_PRESS), uint8_t(XCB_KEY_RELEASE)}) {
            xcb_key_press_event_t event{};
            event.response_type = type;
            event.detail = code;
            event.time = time;
            event.root = root;
            event.event = focused;
            event.child = XCB_NONE;
            event.same_screen = 1;
            xcb_send_event(c, 0, focused,
                           type == XCB_KEY_PRESS ? XCB_EVENT_MASK_KEY_PRESS : XCB_EVENT_MASK_KEY_RELEASE,
                           reinterpret_cast<const char *>(&event));
        }
        xcb_flush(c);
        return true;
    }
#endif
    // The press may close the window (Return on the key list), and on a Mac
    // its delivery may delete it then: no release to a window gone.
    const QPointer<QWindow> window = target;
    QTest::sendKeyEvent(QTest::Press, window, key, QString(), Qt::NoModifier);
    if (window)
        QTest::sendKeyEvent(QTest::Release, window, key, QString(), Qt::NoModifier);
    return true;
}

} // namespace

// Swallows the Leave events of the widgets it is installed on, as if the
// window system's were still on their way, and notes when one is hidden.
// With `enters`, their Enter events too: the test sends its own.
class LeaveHeldBack : public QObject
{
public:
    QElapsedTimer clock;
    qint64 hiddenAt = -1;   // ms on `clock`
    bool enters = false;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Hide && hiddenAt < 0)
            hiddenAt = clock.elapsed();
        if (event->type() == QEvent::Leave || (enters && event->type() == QEvent::Enter))
            return true;
        return QObject::eventFilter(watched, event);
    }
};

/// Counts the times the widget it watches is drawn.
class PaintCount : public QObject
{
public:
    explicit PaintCount(QWidget *widget) { widget->installEventFilter(this); }
    int count = 0;

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Paint)
            ++count;
        return false;
    }
};

/// Counts the mouse moves the window it watches gets from the system.
class MoveCount : public QObject
{
public:
    explicit MoveCount(QObject *watched) { watched->installEventFilter(this); }
    int count = 0;

protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::MouseMove)
            ++count;
        return false;
    }
};

/// Whether the native window `w` is a layered window (WS_EX_LAYERED). Only
/// Windows has them: false elsewhere.
bool isLayeredWindow(QWindow *w)
{
#ifdef Q_OS_WIN
    return GetWindowLongPtrW(reinterpret_cast<HWND>(w->winId()), GWL_EXSTYLE) & WS_EX_LAYERED;
#else
    Q_UNUSED(w);
    return false;
#endif
}

/// Whether a press of the left button on the native window `w`, while its
/// window is behind another app's, makes that window the active one, as
/// Windows asks the window under the pointer first (WM_MOUSEACTIVATE; Qt's
/// own answer for a window that takes no keyboard focus is no). True
/// elsewhere, where the system doesn't ask the window.
bool pressActivatesItsWindow(QWindow *w)
{
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    return SendMessageW(hwnd, WM_MOUSEACTIVATE, WPARAM(GetAncestor(hwnd, GA_ROOT)),
                        MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN))
           == MA_ACTIVATE;
#else
    Q_UNUSED(w);
    return true;
#endif
}

/// Moves the system's pointer to `to` in `widget` as a hand on a mouse
/// does: in a few steps, where QTest::mouseMove() jumps there at once, with
/// a single move. When mpv's own window comes up under a resting pointer,
/// the window under it is told the pointer left it (WM_MOUSELEAVE), and Qt
/// on Windows takes the next move for the pointer's coming back: an Enter,
/// with no move passed on (qwindowspointerhandler.cpp, translateMouseEvent(),
/// discardEvent). Windows itself sends a move when a window comes up under
/// the pointer, which is that one (Qt's comment there says so); Wine sends
/// none, so there the single jump over the picture became an Enter alone,
/// and the controls rightly stayed away. The moves after it come through.
void moveByHand(QWidget *widget, QPoint to)
{
    const QPoint from = to - QPoint(12, 6);
    for (int step = 1; step <= 3; ++step) {
        QTest::mouseMove(widget, from + (to - from) * step / 3);
        QTest::qWait(10);
    }
}

/// How much of the image is covered (its mean alpha, 0 to 1).
double coverage(const QImage &image)
{
    const QImage im = image.convertToFormat(QImage::Format_ARGB32);
    qint64 sum = 0;
    qint64 n = 0;
    for (int y = 0; y < im.height(); y += 2)
        for (int x = 0; x < im.width(); x += 2, ++n)
            sum += qAlpha(im.pixel(x, y));
    return n ? double(sum) / n / 255.0 : 0.0;
}

/// The mean grey on screen where the widget is (an X11 display's screen).
double greyOnScreen(QWidget *w)
{
    const QRect r(w->mapToGlobal(QPoint(0, 0)), w->size());
    const QImage shot = w->screen()->grabWindow(0, r.x(), r.y(), r.width(), r.height())
                            .toImage().convertToFormat(QImage::Format_RGB32);
    qint64 sum = 0;
    int n = 0;
    for (int y = 0; y < shot.height(); y += 2)
        for (int x = 0; x < shot.width(); x += 2, ++n)
            sum += qGray(shot.pixel(x, y));
    return n ? double(sum) / n : 0.0;
}

class TestWindow : public QObject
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
        // The pointer's place in a window is right from the start.
        macwindows::openWithoutAnimation();
#endif
        // Qt's own Open and Add windows on every system, which the tests
        // pick files in (FileDialogPerson): macOS's and Windows' own are
        // the system's windows, which a test can't find or close, and it
        // waited for ever in one. The filters and the picks are the app's
        // either way.
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
        // The look, as main.cpp loads it.
        QFile qss(QStringLiteral(":/style/style.qss"));
        QVERIFY(qss.open(QIODevice::ReadOnly));
        qApp->setStyleSheet(QString::fromUtf8(qss.readAll()));
        m_systemPalette = QApplication::palette();

        // Settings of this process alone, in a test folder (OwnSettings.h).
        ownsettings::use(QStringLiteral("tst_window"));
        // The screen is kept on by the stand-in alone, never the system.
        keepawake::setBackendFactoryForTests([r = m_screen] { return std::make_unique<StandInScreenRequest>(r); });

        // A folder as a user would have it: out of order names, a subfolder,
        // and files that are not media.
        QVERIFY(m_dir.isValid());
        const QString root = m_dir.path() + QStringLiteral("/Show");
        QDir().mkpath(root + QStringLiteral("/Extras"));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 10.mp4")));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 2.mp4")));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), root + QStringLiteral("/Ep 1.mp4")));
        QVERIFY(QFile::copy(data("tone.opus"), root + QStringLiteral("/Extras/theme.opus")));
        QVERIFY(QFile::copy(data("not_media.txt"), root + QStringLiteral("/notes.txt")));
        m_show = root;
    }

    void init()
    {
        // The system's media controls are a stand-in's, never the system's
        // (FakeMediaControls.h): a test window never takes the computer's
        // media keys.
        m_media = std::make_shared<FakeMediaControls::Record>();
        mediakeys::setBackendFactoryForTests(FakeMediaControls::factory(m_media));
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Shorter on Linux CI, at the same width: half the pixels to draw
        // in software (ShortWindow.h).
        shortwindow::apply(m_window.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        // Window shortcuts only fire in the active window.
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        signalwait::Until started;
        started.on(video, &MpvVideoWidget::ready).on(video, &MpvVideoWidget::failed);
        VP_WAIT_VERIFY(started, video->isReady() || video->hasFailed(), 10000);
        m_hasVideo = video->isReady();
    }

    void cleanup()
    {
        m_window.reset();
        QApplication::setPalette(m_systemPalette);
        // A window as the app starts (useAppDefaults()) remembers its
        // playlist open or closed: the next test's starts closed.
        QSettings().remove(QStringLiteral("view/playlistOpen"));
    }

    void emptyWindowInvitesToOpen()
    {
        QVERIFY(m_window->playlist()->isEmpty());
        QVERIFY(m_window->controlsShown());
        QVERIFY(!m_window->playlistPanel()->isVisible());
        auto *hint = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        QVERIFY(hint && hint->isVisible());
        QVERIFY(!m_window->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());
    }

    void openFolderPlaysMediaInNaturalOrder()
    {
        // A folder is read in the background: its files join the list as
        // they are found.
        m_window->openFiles({m_show});
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "theme.opus"}));
        QTRY_VERIFY(!m_window->isReadingFolders());
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
        QVERIFY(m_window->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());
    }

    void autoAdvanceToTheEnd()
    {
        // Short files, played through: each one starts the next.
        setSpeed(m_window->player(), 4);
        m_window->openFiles({data("clip_160x90.mp4"), data("tone.opus"), data("rotated_90.mp4")});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 3, 20000);
        QCOMPARE(QFileInfo(loaded.at(0).at(0).toString()).fileName(), QStringLiteral("clip_160x90.mp4"));
        QCOMPARE(QFileInfo(loaded.at(1).at(0).toString()).fileName(), QStringLiteral("tone.opus"));
        QCOMPARE(QFileInfo(loaded.at(2).at(0).toString()).fileName(), QStringLiteral("rotated_90.mp4"));
        // The last one stays on its last frame, paused, instead of going
        // back to the start screen.
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isAtEnd(), 10000);
        QVERIFY(!m_window->player()->isIdle());
        QVERIFY(m_window->player()->isPaused());
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
    }

    void endOfListHoldsTheLastFrame()
    {
        MpvPlayer *player = m_window->player();
        auto *hint = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *seekBar = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        setSpeed(player, 3);   // the 2 s clip plays twice
        m_window->openFiles({data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(400);   // past the moment the start screen came back before
        QVERIFY(!player->isIdle());
        QVERIFY(player->isPaused());
        QVERIFY(player->position() > 1.5);
        QVERIFY(!hint->isVisible());
        QVERIFY(seekBar->isEnabled());
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"));

        // The seek bar still works there.
        player->seek(0.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isAtEnd() && std::abs(player->position() - 0.5) < 0.2, 5000);

        // Play at the end plays the file again from the start.
        // Paused, a seek past the end stops on the last frame (mpv doesn't
        // call that the end); Play there starts again too.
        player->seek(10);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 1.8, 5000);
        QVERIFY(!player->isIdle());
        m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && player->position() < 1.5 && !player->isAtEnd(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);   // and ends held again
    }

    // The screen stays on while a video plays in the window, and may sleep
    // when it is paused, while a song plays, and once the window is closed.
    void screenStaysOnWhileAVideoPlays()
    {
        MpvPlayer *player = m_window->player();
        KeepAwake *awake = m_window->keepAwake();
        QVERIFY(awake);
        QCOMPARE(m_screen->held, 0);
        m_window->openFiles({data("clip_30s.mp4"), data("tone.opus")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->isVideoSizeSettled() && player->position() > 0.2, 10000);
        if (!m_hasVideo) {
            // No picture can be shown here: it plays as sound alone.
            QVERIFY(!awake->isHeld());
            VP_SKIP("No OpenGL video here: the rest needs a picture");
        }
        QTRY_VERIFY_WITH_TIMEOUT(awake->isHeld(), 5000);
        QCOMPARE(m_screen->held, 1);

        m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !awake->isHeld(), 5000);
        QCOMPARE(m_screen->held, 0);
        m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && awake->isHeld(), 5000);

        // The next file is a song (2 s, played at a quarter speed): let go
        // while it still plays, as it is sound alone, not at its end.
        setSpeed(player, 0.25);
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == QLatin1String("tone.opus")
                                     && player->isVideoSizeSettled(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!awake->isHeld(), 5000);
        QCOMPARE(m_screen->held, 0);
        QVERIFY2(!player->isIdle() && !player->isPaused() && !player->isAtEnd() && player->position() < 1.8,
                 qPrintable(QStringLiteral("let go only at %1 s of the song").arg(player->position())));
        setSpeed(player, 1);
        // And back to the film.
        m_window->playPrevious();
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == QLatin1String("clip_30s.mp4")
                                     && awake->isHeld(), 10000);
        QCOMPARE(m_screen->held, 1);

        // Closed while it plays.
        m_window.reset();
        QCOMPARE(m_screen->held, 0);
        QVERIFY(!m_screen->outOfTurn);
    }

    void seekingPastTheEndHolds()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->seek(20);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 19, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right, Qt::ShiftModifier);   // +30 s
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 5000);
        QTest::qWait(400);
        QVERIFY(!player->isIdle());
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        // Held there, forward has nowhere to go: the file stays at its end.
        // A seek there stopped mpv on the last frame, no longer at its end,
        // so the list no longer counted as finished.
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTest::qWait(400);
        QVERIFY2(player->isAtEnd() && !player->isSeeking(),
                 qPrintable(QStringLiteral("forward at the end left it, at %1 s").arg(player->position())));
        QTest::keyClick(m_window.get(), Qt::Key_Left);   // back 5 s from the end
        QTRY_VERIFY_WITH_TIMEOUT(!player->isAtEnd() && player->position() > 23 && player->position() < 27, 5000);

        // The same on a busy computer, where the window reads mpv's news
        // late (CI, with this test first in its share). Shift+Right during
        // the seek to 20 s goes to a keyframe first: mpv lands on the last
        // one and plays on to the end, and the exact seek that follows went
        // only once the window read that landing, after mpv had reached the
        // end. Here the window reads nothing until mpv is at the end.
        // (Back from an end it played to, it plays on from there:
        // seekBackFromTheListsEndPlays.)
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && !player->isSeeking(), 5000);
        QTest::qWait(300);   // a press of its own, not a held key
        player->seek(20);
        QVERIFY(player->isSeeking());
        QTest::keyClick(m_window.get(), Qt::Key_Right, Qt::ShiftModifier);   // +30 s
        QVERIFY2(holdmpv::untilEnd(*player), "mpv never reached the end");
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 5000);
        QTest::qWait(400);
        QVERIFY2(player->isAtEnd() && !player->isSeeking(),
                 qPrintable(QStringLiteral("the seek's end left it, at %1 s").arg(player->position())));

        // Back, and forward past the end again before mpv has made the step
        // back (mpv still holds the end): forward, the last one asked for,
        // is not dropped; the picture ends up on the last frame. mpv,
        // paused there, doesn't call that the end, but the list has
        // finished all the same: a file dropped then plays at once.
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTest::keyClick(m_window.get(), Qt::Key_Right, Qt::ShiftModifier);
        QTest::qWait(600);   // the held key's exact seek follows its keyframe seek (MainWindow::seekBy())
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && player->position() > 29,
                                  qPrintable(QStringLiteral("back and forward past the end stopped at %1 s")
                                                 .arg(player->position())),
                                  5000);
        QTRY_VERIFY2_WITH_TIMEOUT(player->isAtEnd(),
                                  qPrintable(QStringLiteral("back and forward past the end: not at the end, at %1 s")
                                                 .arg(player->position())),
                                  3000);
        drop(m_window.get(), {data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    // After the last file of the list, held at its end, the seek bar taken
    // to its right end (End on the bar, or dragged all the way): the list
    // stays finished. The bar counts whole milliseconds, and this clip,
    // like most films, doesn't last a whole number of them (211 frames at
    // 30 a second: 7.0333 s): its right end asked for 7.033 s, and mpv,
    // paused, stopped on the last frame without calling it the end, so a
    // file dropped then joined the list and waited, and Previous started
    // the file again rather than going back one.
    void seekBarToTheEndFinishesTheList()
    {
        MpvPlayer *player = m_window->player();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        setSpeed(player, 4);
        m_window->openFiles({data("clip_160x90.mp4"), data("clip_211f_30fps.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == 1 && player->duration() > 7, 20000);
        QVERIFY2(player->duration() * 1000 != std::floor(player->duration() * 1000),
                 qPrintable(QString::number(player->duration(), 'f', 6)));
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(300);
        m_window->showControls();

        // End on the bar, held at the end.
        seek->setFocus();
        QTest::keyClick(seek, Qt::Key_End);
        QTest::qWait(400);
        QVERIFY2(player->isAtEnd() && !player->isSeeking(),
                 qPrintable(QStringLiteral("End on the bar left the end, at %1 s").arg(player->position(), 0, 'f', 4)));

        // Dragged all the way, from part way in, paused.
        player->seek(3.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isAtEnd() && !player->isSeeking() && std::abs(player->position() - 3.0) < 0.1,
                                 5000);
        QVERIFY(player->isPaused());
        seek->setSliderDown(true);
        seek->setSliderPosition(seek->maximum());
        seek->setSliderDown(false);
        QTRY_VERIFY2_WITH_TIMEOUT(player->isAtEnd() && !player->isSeeking(),
                                  qPrintable(QStringLiteral("dragged to the end, at %1 s")
                                                 .arg(player->position(), 0, 'f', 4)),
                                  5000);
        // Finished: Previous goes back a file.
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
    }

    // Paused before the end of the list's last file, then skipped past it:
    // mpv stops on the last frame without calling it the end. The list has
    // finished there all the same: a file dropped then plays at once. Paused
    // short of the end, it hasn't: a drop joins the list and waits.
    void pausedSkipPastTheEndFinishesTheList()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        player->seek(26.0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && player->position() > 25.5, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);   // +5 s: past the end
        QTest::qWait(600);   // the key's exact seek follows its keyframe seek (MainWindow::seekBy())
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > 29, 5000);
        QTRY_VERIFY2_WITH_TIMEOUT(player->isAtEnd(),
                                  qPrintable(QStringLiteral("paused and skipped past the end: not at the end, at %1 s")
                                                 .arg(player->position())),
                                  3000);
        QVERIFY(player->isPaused());
        // Forward again has nowhere to go: no seek, the end stays.
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QVERIFY2(player->isAtEnd() && !player->isSeeking(), "forward at the end made a seek");
        // Back from there leaves the end; past it again comes back to it.
        QTest::keyClick(m_window.get(), Qt::Key_Left);   // -5 s
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && player->position() > 24 && player->position() < 26,
                                  qPrintable(QStringLiteral("back from the end: at %1 s").arg(player->position())), 5000);
        QVERIFY2(!player->isAtEnd(), "back from the end: still at the end");
        QTest::keyClick(m_window.get(), Qt::Key_Right, Qt::ShiftModifier);   // +30 s
        QTest::qWait(600);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->isAtEnd(), 5000);
        drop(m_window.get(), {data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_VERIFY(!player->isPaused());
        QVERIFY(!player->isAtEnd());   // the new file plays from its start

        // Paused a second short of the last file's end: not finished.
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == QStringLiteral("clip_30s.mp4")
                                     && player->duration() > 25, 10000);
        player->pause();
        player->seek(29.0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && player->position() > 28.5, 5000);
        QTest::qWait(300);
        QVERIFY(!player->isAtEnd());
        drop(m_window.get(), {data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 5000);
        QTest::qWait(300);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY(player->isPaused());
    }

    // A raw video film still being written (a recording, H.263+ here),
    // paused, then skipped past what has been written so far with Right,
    // twice at once: the second skip asks for 24 s while 21 s are written,
    // and goes no further than those 21 s (MpvPlayer::seekTo()). Play then
    // plays on from where the skip landed, as more is written. Before, the
    // window took that place for the end (MainWindow::heldAtEnd(): paused,
    // the last file, within a quarter second of a length that counted as
    // final), the bar read 24 s of 24, and Play started the film again
    // from 0:00 (the separate check of 17 December, in the real app under
    // Xvfb; the player's own test, with no window, couldn't see it).
    void pausedSkipPastARecordingsWrittenPartPlaysOn()
    {
        MpvPlayer *player = m_window->player();
        QFile source(data("h263p_128x96_15fps_3s.h263"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QByteArray three = source.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("recording.h263"));
        const auto append = [&](int times) {
            QFile grows(path);
            return grows.open(QIODevice::Append) && grows.write(three.repeated(times)) == three.size() * times;
        };
        QVERIFY(append(5));   // 15 s
        m_window->openFiles({path});
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isIdle() && std::abs(player->duration() - 15) < 0.1
                                      && !player->isLengthEstimated(),
                                  qPrintable(QString::number(player->duration(), 'f', 3)), 10000);
        player->pause();
        player->seek(14.0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && player->position() > 13.5, 5000);
        QVERIFY(append(2));   // 21 s written; 15 s counted
        // Right twice: 19 s, past the count (counted again: 21 s), then
        // 24 s, past what is written: to the 21 s. The rest is written 0.8 s
        // later, as a recording goes on.
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QObject later;
        QTimer::singleShot(800, &later, [&] { QVERIFY(append(3)); });   // 30 s
        QTest::qWait(1500);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 21) < 0.2,
                                  qPrintable(QStringLiteral("the skips landed at %1 s").arg(player->position())), 5000);
        QVERIFY(player->isPaused());
        QVERIFY2(player->duration() >= player->position(),
                 qPrintable(QStringLiteral("%1 s long at %2 s").arg(player->duration()).arg(player->position())));

        // Play: on from there, not from the start.
        double lowest = player->position();
        QObject watch;
        connect(player, &MpvPlayer::positionChanged, &watch, [&](double seconds) { lowest = std::min(lowest, seconds); });
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > 22.5,
                                  qPrintable(QStringLiteral("at %1 s, paused: %2")
                                                 .arg(player->position())
                                                 .arg(player->isPaused())),
                                  5000);
        QVERIFY2(lowest > 20, qPrintable(QStringLiteral("Play went back to %1 s").arg(lowest)));
        player->pause();
    }

    // A recording paused, then Right held (repeats 40 ms apart, each from
    // the last one's place) past what has been written so far: no skip goes
    // past it (MpvPlayer::seekTo()), the last one lands at its end, and
    // that is where it holds. Play then plays on from there, the recording
    // having gone on meanwhile. In a film no longer written, the same keys
    // end it, and Play starts it again, as at any film's end. Before, while
    // a skip into the grown file still ran (mpv waiting there for more of
    // it, held here until all the keys are in), each repeat went 5 s
    // further: 1:17 into a 30 s recording with 13 s written, the picture
    // standing still, and a recording stopped at 12 s read 0:17 of 0:17
    // after three presses (the separate check of 17 December, in the real
    // app). And, held at the end of what was written by a skip, Play
    // started the film again from 0:00 even with more written by then
    // (MainWindow::togglePlayPause()).
    void heldRightPastARecordingsWrittenPartStopsThereAndPlaysOn_data()
    {
        QTest::addColumn<bool>("goesOn");
        QTest::newRow("the recording goes on") << true;
        QTest::newRow("a film no longer written") << false;
    }

    void heldRightPastARecordingsWrittenPartStopsThereAndPlaysOn()
    {
        QFETCH(bool, goesOn);
        MpvPlayer *player = m_window->player();
        QFile source(data("h263p_128x96_15fps_3s.h263"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QByteArray three = source.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("recording.h263"));
        const auto append = [&](int times) {
            QFile grows(path);
            return grows.open(QIODevice::Append) && grows.write(three.repeated(times)) == three.size() * times;
        };
        // A recording opened at 15 s, then written on to 21 s; or a film
        // of 21 s, all of it there as it opens.
        QVERIFY(append(goesOn ? 5 : 7));
        m_window->openFiles({path});
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isIdle() && std::abs(player->duration() - (goesOn ? 15 : 21)) < 0.1
                                      && !player->isLengthEstimated(),
                                  qPrintable(QString::number(player->duration(), 'f', 3)), 10000);
        player->pause();
        player->seek(14.0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && player->position() > 13.5, 5000);
        if (goesOn)
            QVERIFY(append(2));   // 21 s written; 15 s counted

        double furthest = 0;
        double longest = 0;
        QObject watch;
        connect(player, &MpvPlayer::positionChanged, &watch,
                [&](double seconds) { furthest = std::max(furthest, seconds); });
        connect(player, &MpvPlayer::durationChanged, &watch,
                [&](double seconds) { longest = std::max(longest, seconds); });
        // Each skip held where it goes, as where mpv waits for more of the
        // file, until all the keys are in (well under the second after
        // which a seek held is taken for one mpv didn't make).
        player->holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player->holdPlaybackRestartsForTests(false); });
        // 19 s: in the recording, past the count, into what was written
        // since; counted again (21 s), in before the repeats come.
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QVERIFY(player->isSeeking());
        QTRY_VERIFY_WITH_TIMEOUT(!player->countsRawVideoAgainForTests(), 150);
        for (int i = 0; i < 9; ++i) {
            QTest::qWait(40);
            QTest::keyClick(m_window.get(), Qt::Key_Right);
        }
        QVERIFY2(furthest < 21.15, qPrintable(QStringLiteral("a skip went to %1 s, 21 s written").arg(furthest)));
        QVERIFY2(longest < 21.15 && player->duration() < 21.15,
                 qPrintable(QStringLiteral("%1 s long, 21 s written").arg(std::max(longest, player->duration()))));
        // The recording goes on as the keys end (with nothing more, the read
        // there would wait up to 3 s more while the file may still grow,
        // GrowingMatroska.h, before it showed the last picture).
        if (goesOn)
            QVERIFY(append(3));   // 30 s
        unhold.dismiss();
        player->holdPlaybackRestartsForTests(false);
        // Let go: the last skip lands exactly at the end of what is written,
        // and holds there.
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && player->isAtEnd(),
                                  qPrintable(QStringLiteral("at %1 s, seeking: %2")
                                                 .arg(player->position())
                                                 .arg(player->isSeeking())),
                                  5000);
        QVERIFY2(furthest < 21.15, qPrintable(QStringLiteral("a skip went to %1 s, 21 s written").arg(furthest)));
        QVERIFY2(std::abs(player->position() - 21) < 0.2, qPrintable(QString::number(player->position())));
        QVERIFY2(std::abs(player->duration() - 21) < 0.1 && !player->isLengthEstimated(),
                 qPrintable(QString::number(player->duration(), 'f', 3)));
        QVERIFY(player->isPaused());

        double lowest = player->position();
        QObject watchPlay;
        connect(player, &MpvPlayer::positionChanged, &watchPlay,
                [&](double seconds) { lowest = std::min(lowest, seconds); });
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        if (goesOn) {
            // More written meanwhile: Play plays on from there.
            QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > 22.5,
                                      qPrintable(QStringLiteral("at %1 s, paused: %2")
                                                     .arg(player->position())
                                                     .arg(player->isPaused())),
                                      5000);
            QVERIFY2(lowest > 20, qPrintable(QStringLiteral("Play went back to %1 s").arg(lowest)));
        } else {
            // Its end: Play starts it again.
            QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && lowest < 1,
                                      qPrintable(QStringLiteral("went back to %1 s, paused: %2")
                                                     .arg(lowest)
                                                     .arg(player->isPaused())),
                                      5000);
        }
        player->pause();
    }

    // Paused at the written edge of a recording (a raw video film still
    // being written, its length counted to where it was written then):
    // more of it is written meanwhile, and Play plays on into it. Before,
    // the window took the counted length for the end (paused, the last
    // file, within a quarter second of it: MainWindow::heldAtEnd()), and
    // Play started the film again from 0:00. A film that isn't growing
    // still starts again from there (endOfListHoldsTheLastFrame).
    void pausedAtARecordingsWrittenEdgePlaysOn()
    {
        MpvPlayer *player = m_window->player();
        QFile source(data("h263p_128x96_15fps_3s.h263"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QByteArray three = source.readAll();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("recording.h263"));
        const auto append = [&](int times) {
            QFile grows(path);
            return grows.open(QIODevice::Append) && grows.write(three.repeated(times)) == three.size() * times;
        };
        QVERIFY(append(5));   // 15 s
        m_window->openFiles({path});
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isIdle() && std::abs(player->duration() - 15) < 0.1
                                      && !player->isLengthEstimated(),
                                  qPrintable(QString::number(player->duration(), 'f', 3)), 10000);
        player->pause();
        player->seek(14.9);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && player->position() > 14.75, 5000);
        QTest::qWait(300);
        QVERIFY2(!player->isLengthEstimated() && player->duration() - player->position() < 0.25,
                 qPrintable(QStringLiteral("%1 s long at %2 s").arg(player->duration()).arg(player->position())));
        QVERIFY(append(3));   // 24 s written; 15 s counted

        double lowest = player->position();
        QObject watch;
        connect(player, &MpvPlayer::positionChanged, &watch, [&](double seconds) { lowest = std::min(lowest, seconds); });
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > 16.5,
                                  qPrintable(QStringLiteral("at %1 s, paused: %2")
                                                 .arg(player->position())
                                                 .arg(player->isPaused())),
                                  5000);
        QVERIFY2(lowest > 14, qPrintable(QStringLiteral("Play went back to %1 s").arg(lowest)));
        // Counted again, past where it plays.
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player->duration() - 24) < 0.1 && !player->isLengthEstimated(),
                                  qPrintable(QString::number(player->duration(), 'f', 3)), 10000);
        player->pause();
    }

    // A song paused, then taken to its last moment: Right in its last
    // seconds, the bar dragged to its end, or a click a tenth of a second
    // short of it. Unlike a film, which waits on its last frame
    // (pausedSkipPastTheEndFinishesTheList), mpv ends a sound's file once
    // its last sound is queued for the output, paused or not, and the list
    // moves on. The person's Pause holds: the next file waits, paused at its
    // start, and Play plays it. (It used to play at once.)
    void aSongPausedAtItsEndLeavesTheNextPaused_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("Right in its last seconds") << QStringLiteral("right");
        QTest::newRow("the bar dragged to its end") << QStringLiteral("drag");
        QTest::newRow("a seek a tenth of a second short of its end") << QStringLiteral("short");
    }

    void aSongPausedAtItsEndLeavesTheNextPaused()
    {
        QFETCH(QString, how);
        MpvPlayer *player = m_window->player();
        const QString song = QStringLiteral("song_6s_320k.mp3");
        const QString next = QStringLiteral("tone.flac");
        m_window->openFiles({data("song_6s_320k.mp3"), data("tone.flac")});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == song && !player->isIdle()
                                     && !player->isStarting() && player->duration() > 5,
                                 10000);
        QTest::keyClick(m_window.get(), Qt::Key_Space);   // Pause
        QTRY_VERIFY(player->isPaused());
        const double length = player->duration();

        // Whether mpv was still paused once the next file had loaded, read
        // in turn after all the window asked of mpv by then (mpv answers a
        // read that waits at once, ahead of what is queued).
        QObject scope;
        QStringList loaded;
        QStringList loadedPaused;
        connect(player, &MpvPlayer::fileLoaded, &scope, [&](const QString &path) {
            const QString name = QFileInfo(path).fileName();
            player->readMpvProperty(QStringLiteral("pause"), &scope, [&loaded, &loadedPaused, name](const QVariant &paused) {
                loaded.append(name);
                if (paused.toBool())
                    loadedPaused.append(name);
            });
        });

        if (how == QLatin1String("right")) {
            player->seek(length - 2.0);
            QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - (length - 2.0)) < 0.3, 5000);
            QCOMPARE(QFileInfo(player->currentFile()).fileName(), song);   // 2 s short of the end: still there
            QTest::keyClick(m_window.get(), Qt::Key_Right);   // +5 s: cut to the length
        } else if (how == QLatin1String("drag")) {
            auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
            QVERIFY(seek);
            seek->setSliderDown(true);
            seek->setSliderPosition(seek->maximum());
            seek->setSliderDown(false);
        } else {
            player->seek(length - 0.1);
        }

        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), next, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.contains(next), 10000);
        QVERIFY2(loadedPaused.contains(next), "the song paused at its end: the next file played once it loaded");
        QTest::qWait(500);
        QVERIFY2(player->isPaused(), "the song paused at its end: the next file plays");
        QVERIFY2(player->position() < 0.1,
                 qPrintable(QStringLiteral("the next file waits at %1 s, not at its start").arg(player->position())));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);

        // Play plays it.
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && player->position() > 0.2, 5000);
    }

    // The same, with Play pressed in the very moment the paused song is
    // taken to its end: the person's last word is Play, so the next file
    // plays. mpv says that pause changed only once its other reports are
    // read, the end among them, so the window must go by what it last asked
    // for, not by what mpv last said. "held": the window reads nothing until
    // mpv has ended the song, then Play is pressed, as on a busy computer
    // (it was lost every time); "at once": Play right after the seek, which
    // on a busy computer lost it about one time in two.
    void aPlayPressedAsAPausedSongEndsIsKept_data()
    {
        QTest::addColumn<QString>("when");
        QTest::addColumn<int>("key");
        QTest::newRow("Space, held") << QStringLiteral("held") << int(Qt::Key_Space);
        QTest::newRow("the Play key, held") << QStringLiteral("held") << int(Qt::Key_MediaPlay);
        QTest::newRow("Space, at once") << QStringLiteral("at once") << int(Qt::Key_Space);
    }

    void aPlayPressedAsAPausedSongEndsIsKept()
    {
        QFETCH(QString, when);
        QFETCH(int, key);
        MpvPlayer *player = m_window->player();
        const QString song = QStringLiteral("song_6s_320k.mp3");
        const QString next = QStringLiteral("tone.flac");
        m_window->openFiles({data("song_6s_320k.mp3"), data("tone.flac")});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == song && !player->isIdle()
                                     && !player->isStarting() && player->duration() > 5,
                                 10000);
        QTest::keyClick(m_window.get(), Qt::Key_Space);   // Pause
        QTRY_VERIFY(player->isPaused());
        const double length = player->duration();

        player->seek(length - 0.1);
        if (when == QLatin1String("held")) {
            // mpv ends the song at once; its report of the end waits unread.
            QVERIFY(holdmpv::untilIdle(*player));
            QVERIFY(player->isPaused());   // as mpv last said
        }
        QTest::keyClick(m_window.get(), Qt::Key(key));   // Play

        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), next, 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > 0.2,
                                  "Play pressed as the paused song ended: the next file waits paused", 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    // The last song plays to its end, where mpv pauses it by itself (its
    // keep-open-pause), with no Pause of the window's: the window's own last
    // word was Play. Moved back from there, it plays, and Space pauses and
    // plays as ever. The window goes by
    // the pause it asked for only until mpv says what pause is after all it
    // was asked (MpvPlayer::isPauseAsked()); kept longer, Space would ask
    // for the pause mpv already has, and the song would stay paused.
    void spaceAfterAMoveBackFromTheListsEndPlays()
    {
        MpvPlayer *player = m_window->player();
        const QString song = QStringLiteral("song_6s_320k.mp3");
        m_window->openFiles({data("song_6s_320k.mp3")});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName() == song && !player->isIdle()
                                     && !player->isStarting() && player->duration() > 5,
                                 10000);
        QVERIFY(!player->isPauseAsked());   // Play, as the file started
        setSpeed(player, 4);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && player->isPaused(), 10000);
        QVERIFY2(player->isPauseAsked(), "held paused at the list's end: the window still goes by its Play");
        setSpeed(player, 1);
        // Back from an end it played to, it plays on from there
        // (seekBackFromTheListsEndPlays), and Space pauses it there: the
        // window asks for the pause mpv doesn't have, not the play it has.
        QTest::keyClick(m_window.get(), Qt::Key_Left);   // -5 s
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && !player->isAtEnd() && !player->isPaused(),
                                  qPrintable(QStringLiteral("back from the end: at %1 s, paused %2")
                                                 .arg(player->position())
                                                 .arg(player->isPaused())),
                                  5000);
        QVERIFY(player->position() < 2.5);
        QTest::keyClick(m_window.get(), Qt::Key_Space);   // Pause
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        const double pausedAt = player->position();
        QTest::keyClick(m_window.get(), Qt::Key_Space);   // Play
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > pausedAt + 0.3,
                                  qPrintable(QStringLiteral("Space after a move back from the list's end: "
                                                            "paused %1, at %2 s")
                                                 .arg(player->isPaused())
                                                 .arg(player->position())),
                                  5000);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), song);
    }

    void filesAddedAtTheEndPlay()
    {
        // Held on the last frame, the list has finished: what is added plays.
        MpvPlayer *player = m_window->player();
        setSpeed(player, 4);
        m_window->openFiles({data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        drop(m_window.get(), {data("clip_30s.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_VERIFY(!player->isPaused());
    }

    void noWelcomeScreenBetweenFiles_data()
    {
        QTest::addColumn<int>("lateMs");
        QTest::newRow("the test keeps up") << 0;
        // What failed main's CI once: the test got to its checks after the
        // first file's picture 0.7 s late, by when the second file had
        // started (the first lasts 0.5 s here).
        QTest::newRow("the test 0.7 s late, as on a busy computer") << 700;
    }

    void noWelcomeScreenBetweenFiles()
    {
        // mpv may go idle for a moment between two files; the "drop files
        // here" screen must not flash up then. Each time it is shown is
        // counted (an event filter), from the moment the list is opened to
        // the end of its last file: a flash with a small file lasts about
        // 10 ms, which a look every 10 ms caught only half the time, and the
        // count holds however late the test itself gets to look. Any card
        // counts, and the story says what it said: under load it caught
        // the card of a file of sound alone over the first film, whose
        // picture came late (aLatePictureShowsNoSoundCard).
        QFETCH(int, lateMs);
        MpvPlayer *player = m_window->player();
        auto *hint = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        auto *words = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(hint && title && words);
        setSpeed(player, 4);
        const QStringList files({data("clip_160x90.mp4"), data("rotated_90.mp4"), data("clip_160x90.mp4")});
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(player, &MpvPlayer::reachedEnd);
        // What happened, for the failure message: when the start screen
        // came and went, and when each file loaded.
        QElapsedTimer clock;
        QStringList story;
        int shows = 0;
        struct ShowCounter : QObject {
            std::function<void(QEvent::Type)> seen;
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Show || e->type() == QEvent::Hide)
                    seen(e->type());
                return false;
            }
        } counter;
        counter.seen = [&](QEvent::Type type) {
            if (type == QEvent::Show) {
                ++shows;
                story << QStringLiteral("shown (\"%1\", \"%2\") at %3 ms")
                             .arg(title->text(), words->text().replace(QLatin1Char('\n'), QLatin1Char(' ')))
                             .arg(clock.elapsed());
                return;
            }
            story << QStringLiteral("hidden at %1 ms").arg(clock.elapsed());
        };
        QObject context;
        connect(player, &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            story << QStringLiteral("%1 loaded at %2 ms").arg(QFileInfo(path).fileName()).arg(clock.elapsed());
        });
        hint->installEventFilter(&counter);
        const auto removeFilter = qScopeGuard([&] { hint->removeEventFilter(&counter); });
        clock.start();
        m_window->openFiles(files);
        QTest::qWait(lateMs);
        // The last file plays to its end, and is held there (reachedEnd()).
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == files.size() && !ended.isEmpty(), 15000);
        for (int i = 0; i < files.size(); ++i)
            QVERIFY(holdmpv::sameFile(loaded.at(i).at(0).toString(), files.at(i)));
        const QByteArray what = story.join(QStringLiteral(", ")).toUtf8();
        QVERIFY2(shows == 0, what.constData());
        QVERIFY2(!hint->isVisible(), what.constData());
    }

    void aLatePictureShowsNoSoundCard_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("film");
        QTest::newRow("a film") << data("clip_30s.mp4") << true;
        QTest::newRow("sound alone") << data("tone.opus") << false;
    }

    void aLatePictureShowsNoSoundCard()
    {
        // A film's first picture can come well after the film has loaded:
        // 0.7 s on a busy computer (CI), longer from a slow drive. Until it
        // comes the window is black, as while any file starts. Before, it
        // waited 0.6 s for the picture, then put up the card of a file of
        // sound alone ("clip.mp4", "Audio") over the film until the picture
        // came (caught under load by noWelcomeScreenBetweenFiles). Here the
        // file's start is held back past that wait, however late its timer
        // fires: mpv's reports of the picture's size are off, and its word
        // that the first picture (or sound) is out waits. Once that word
        // comes, a film shows its picture, never the card, and sound alone
        // its card.
        QFETCH(QString, file);
        QFETCH(bool, film);
        if (film && !m_hasVideo)
            VP_SKIP("No OpenGL video here: a film plays as sound alone, with its card");
        MpvPlayer *player = m_window->player();
        auto *card = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *words = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        auto *pictureWait = m_window->findChild<QTimer *>(QStringLiteral("PictureWait"));
        QVERIFY(card && words && pictureWait);
        QVERIFY(mpv_unobserve_property(player->handle(), MpvPlayer::kVideoSizeReportId) > 0);
        player->holdPlaybackRestartsForTests(true);
        const auto unhold = qScopeGuard([&] { player->holdPlaybackRestartsForTests(false); });
        int shows = 0;
        struct ShowCounter : QObject {
            int *shows = nullptr;
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Show)
                    ++*shows;
                return false;
            }
        } counter;
        counter.shows = &shows;
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({file});
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && !card->isVisible(), 10000);
        card->installEventFilter(&counter);
        const auto removeFilter = qScopeGuard([&] { card->removeEventFilter(&counter); });
        // The window's wait for the picture, started as the file loaded,
        // has run out: nothing came meanwhile.
        QVERIFY(pictureWait->isActive());
        QTRY_VERIFY_WITH_TIMEOUT(!pictureWait->isActive(), 5000);
        QVERIFY(!player->isVideoSizeSettled());
        QVERIFY2(shows == 0 && !card->isVisible(), qPrintable(words->text()));

        player->holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 5000);
        if (film) {
            QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 5000);
            QTest::qWait(100);
            QVERIFY2(shows == 0 && !card->isVisible(), qPrintable(words->text()));
        } else {
            QVERIFY(!player->videoSize().isValid());
            QTRY_VERIFY2_WITH_TIMEOUT(card->isVisible() && words->text() == QStringLiteral("Audio"),
                                      qPrintable(words->text()), 5000);
        }
    }

    // The walk of 18 December: at each change of song the window went
    // black for about 0.9 s, with no name, before the next song's card came
    // (the card hid as the next file started, and waited 0.6 s for a
    // picture that a song never has). Now the card stays up and names each
    // next song at once, as Next moves on and as a song ends by itself.
    void aSongsCardStaysUpAsTheNextSongStarts()
    {
        MpvPlayer *player = m_window->player();
        auto *card = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        auto *words = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(card && title && words && video);
        const QStringList songs = {data("tone.mp3"), data("tone.flac"), data("tone.opus")};
        m_window->playlist()->insert(0, songs);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && card->isVisible() && words->text() == QStringLiteral("Audio"),
                                 10000);
        int hides = 0;
        struct HideCounter : QObject {
            int *hides = nullptr;
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Hide)
                    ++*hides;
                return false;
            }
        } counter;
        counter.hides = &hides;
        card->installEventFilter(&counter);
        const auto removeFilter = qScopeGuard([&] { card->removeEventFilter(&counter); });
        // Next, as the N key does.
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 2 && player->isVideoSizeSettled(), 10000);
        QCOMPARE(hides, 0);
        QVERIFY(card->isVisible() && video->isBlanked());
        QCOMPARE(title->text(), QStringLiteral("tone.flac"));
        QCOMPARE(words->text(), QStringLiteral("Audio"));
        // The song's own end: the list moves on by itself.
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 1.0, 5000);
        player->seek(player->duration() - 0.3);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 3 && player->isVideoSizeSettled(), 10000);
        QVERIFY(holdmpv::sameFile(loaded.last().at(0).toString(), songs.at(2)));
        QCOMPARE(hides, 0);
        QVERIFY(card->isVisible() && video->isBlanked());
        QCOMPARE(title->text(), QStringLiteral("tone.opus"));
        QCOMPARE(words->text(), QStringLiteral("Audio"));
    }

    // The same with covers: a song's card stays until the next song's
    // cover shows, and after a cover the next song's card is up as it
    // loads, over black, not over the last cover.
    void aCoverTakesOverFromASongsCardAndGivesBackToOne()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: a cover shows nowhere, a song has its card");
        MpvPlayer *player = m_window->player();
        auto *card = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(card && title && video);
        const QStringList songs = {data("tone.mp3"), data("tone_cover.mp3"), data("tone.flac")};
        m_window->playlist()->insert(0, songs);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && card->isVisible(), 10000);
        // Each time the card goes: whether the cover was there to take its
        // place.
        QStringList hides;
        struct HideWatch : QObject {
            QStringList *hides = nullptr;
            MpvPlayer *player = nullptr;
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Hide)
                    *hides << QStringLiteral("%1 settled %2 picture %3")
                                  .arg(QFileInfo(player->currentFile()).fileName())
                                  .arg(player->isVideoSizeSettled())
                                  .arg(player->videoSize().isValid());
                return false;
            }
        } watch;
        watch.hides = &hides;
        watch.player = player;
        card->installEventFilter(&watch);
        const auto removeFilter = qScopeGuard([&] { card->removeEventFilter(&watch); });
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 2 && player->isVideoSizeSettled() && player->videoSize().isValid()
                                     && !card->isVisible(),
                                 10000);
        QCOMPARE(hides, QStringList{QStringLiteral("tone_cover.mp3 settled 1 picture 1")});
        QVERIFY(!video->isBlanked());   // the cover shows
        // After the cover: the song's card is up by the time it has loaded
        // (MainWindow's own handler runs first), over black.
        bool upAtLoad = false;
        QObject context;
        connect(player, &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            if (holdmpv::sameFile(path, songs.at(2)))
                upAtLoad = card->isVisible() && video->isBlanked() && title->text() == QStringLiteral("tone.flac");
        });
        m_window->playRow(2);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 3, 10000);
        QVERIFY(upAtLoad);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 10000);
        QVERIFY(card->isVisible() && video->isBlanked());
    }

    // A song after a film, with a cover beside it that is no picture (a
    // download cut off, a web page saved as one): its card shows, as for a
    // song with no cover, and Fit has nothing to fit to. mpv keeps its
    // video output as the film left it, and says the film's size of it.
    void aBrokenCoverDoesntKeepTheLastFilmsPicture()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: a film plays as sound alone, with its card");
        MpvPlayer *player = m_window->player();
        auto *card = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        auto *fit = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(card && video && fit);
        QTemporaryDir dir;
        const QString song = dir.filePath(QStringLiteral("song.mp3"));
        QVERIFY(QFile::copy(data("tone.mp3"), song));
        QFile cover(dir.filePath(QStringLiteral("cover.jpg")));
        QVERIFY(cover.open(QIODevice::WriteOnly) && cover.write("<html>Not found</html>") > 0);
        cover.close();
        m_window->playlist()->insert(0, {data("clip_160x90.mp4"), song});
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->videoSize().isValid(), 10000);
        QVERIFY(fit->isEnabled());
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), song) && player->isVideoSizeSettled(), 10000);
        QCOMPARE(player->videoTrack(), MpvPlayer::VideoTrack::Still);   // mpv took it for a cover
        QTRY_VERIFY(card->isVisible() && video->isBlanked());
        QVERIFY(!fit->isEnabled());
        player->stop();   // so the copy can go
    }

    // A film after a song starts as any film does: black until its
    // picture, never under a card that names it as sound ("Audio").
    void aFilmAfterASongShowsNoCardForIt()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: a film plays as sound alone, with its card");
        MpvPlayer *player = m_window->player();
        auto *card = m_window->findChild<QWidget *>(QStringLiteral("EmptyState"));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(card && title && video);
        const QString film = data("clip_160x90.mp4");
        m_window->playlist()->insert(0, {data("tone.mp3"), film});
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 1 && card->isVisible(), 10000);
        // The card's name, each time it is drawn.
        QStringList drawn;
        struct PaintWatch : QObject {
            QStringList *drawn = nullptr;
            QLabel *title = nullptr;
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::Paint)
                    *drawn << title->text();
                return false;
            }
        } watch;
        watch.drawn = &drawn;
        watch.title = title;
        title->installEventFilter(&watch);
        const auto removeFilter = qScopeGuard([&] { title->removeEventFilter(&watch); });
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(loaded.count() == 2 && player->isVideoSizeSettled() && player->videoSize().isValid(),
                                 10000);
        QTest::qWait(100);
        QVERIFY2(!drawn.contains(QStringLiteral("clip_160x90.mp4")), qPrintable(drawn.join(QStringLiteral(", "))));
        QVERIFY(!card->isVisible() && !video->isBlanked());
    }

    void clearWhileStartingThenDropPlays()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        emit m_window->playlistPanel()->clearRequested();   // before mpv even starts it
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QTest::qWait(400);
        drop(m_window.get(), {data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QVERIFY(!m_window->player()->isIdle());
    }

    void dropWhilePlayingAppends()
    {
        // Opened from the start screen, a file loads; mpv says it is no
        // longer idle a moment later (on a busy computer, a long moment). A
        // file added in that moment joins the list after it, as a drop
        // while it plays does: neither takes over.
        MpvPlayer *player = m_window->player();
        const QString first = data("clip_30s.mp4");
        QObject context;
        bool addedOnLoad = false;
        connect(player, &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            if (path == first && !std::exchange(addedOnLoad, true))
                m_window->addFiles({data("clip_160x90.mp4")});
        });
        m_window->openFiles({first});
        QVERIFY(holdmpv::untilPlaying(*player, first));
        QTRY_VERIFY_WITH_TIMEOUT(addedOnLoad, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(player->currentFile(), first);
        drop(m_window.get(), {m_show + QStringLiteral("/Extras"), data("tone.opus"), data("not_media.txt")});
        // Loose files of the drop first, then the folder's.
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"clip_30s.mp4", "clip_160x90.mp4", "tone.opus", "theme.opus"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        // How many were added is said once the reading has ended. Its last
        // files can show before that: they wait on a 100 ms timer of their
        // own (FolderScan::onFound()), which on a busy computer may fire
        // before the reading thread reports its end.
        QTRY_VERIFY(m_window->controls()->message().contains(QStringLiteral("2 files")));
        QTest::qWait(300);
        QCOMPARE(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"));
    }

    // A pile dropped with a photo and a text file in it: those are left
    // out, as they can't play, and the message says so, both when the
    // rest joins the list and when it starts playing. A folder's own
    // non-media files (a cover picture) are no news, and not counted; nor
    // are the ".DS_Store" files a Mac leaves beside what is dragged, which
    // the person never saw.
    void dropSaysWhichFilesAreNotMedia()
    {
        QTemporaryDir dir;
        const QString photo = dir.filePath(QStringLiteral("photo.jpg"));
        const QString notes = dir.filePath(QStringLiteral("notes.txt"));
        const QString dsStore = dir.filePath(QStringLiteral(".DS_Store"));
        for (const QString &path : {photo, notes, dsStore}) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }
        // Nothing playing: the video plays, and the two are told of.
        drop(m_window.get(), {data("clip_30s.mp4"), photo, notes, dsStore});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip_30s.mp4"}), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(),
                                  QStringLiteral("Left out 2 files: not video or audio"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);

        // While it plays, onto "Add to playlist": one added, one left out.
        drop(m_window.get(), {photo, data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip_30s.mp4", "clip_160x90.mp4"}), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(),
                                  QStringLiteral("Left out photo.jpg: not a video or audio file · added 1 file"),
                                  10000);

        // A folder with a picture in it: nothing to tell beyond what joined.
        QVERIFY(QFile::copy(data("tone.flac"), dir.filePath(QStringLiteral("tone.flac"))));
        drop(m_window.get(), {dir.path()});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(), QStringLiteral("Added 1 file to the playlist"), 10000);

        // A folder and a text file together, read in the background: the
        // folder's file joins, the text file is told of, the dot file not.
        QTemporaryDir more;
        QVERIFY(QFile::copy(data("chirp_30s.mp4"), more.filePath(QStringLiteral("chirp_30s.mp4"))));
        drop(m_window.get(), {more.path(), notes, dsStore});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 4, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(),
                                  QStringLiteral("Left out notes.txt: not a video or audio file · added 1 file"), 10000);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
    }

    // A video saved as "clip.txt" (or a download still named ".part")
    // dropped with a real text file: the video plays, and only the text
    // file is told of as left out. Dropped alone, it plays with no word of
    // anything left out. (Only a look inside tells them apart, made on the
    // look's own thread, never the window's.)
    void dropPlaysAVideoNamedAsText()
    {
        QTemporaryDir dir;
        const QString video = dir.filePath(QStringLiteral("clip.txt"));
        const QString download = dir.filePath(QStringLiteral("film.mp4.part"));
        const QString notes = dir.filePath(QStringLiteral("notes.txt"));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), video));
        QVERIFY(QFile::copy(data("clip_160x90.mp4"), download));
        {
            QFile f(notes);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }
        drop(m_window.get(), {video});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip.txt"}), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip.txt"), 10000);
        QVERIFY2(!m_window->controls()->message().contains(QLatin1String("Left out")),
                 qPrintable(m_window->controls()->message()));

        // While it plays, onto "Add to playlist": the download joins, the
        // text file is told of.
        drop(m_window.get(), {notes, download});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip.txt", "film.mp4.part"}), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(),
                                  QStringLiteral("Left out notes.txt: not a video or audio file · added 1 file"), 10000);

        // A camera card: 300 raw photos and their edit files beside two
        // clips. Their names say what they are: the clips join, and the
        // message says only that, with no word of files not looked inside.
        QTemporaryDir card;
        const QString dcim = card.filePath(QStringLiteral("DCIM"));
        QVERIFY(QDir().mkpath(dcim));
        for (int i = 0; i < 300; ++i) {
            QFile f(dcim + QStringLiteral("/IMG_%1.CR3").arg(i, 4, 10, QLatin1Char('0')));
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write(QByteArray("\0\0\0\x18" "ftypcrx \0\0\0\x01crx isom", 24)) == 24);
        }
        for (const char *name : {"IMG_0001.AAE", "DSC0001.ARW"}) {
            QFile f(dcim + QLatin1Char('/') + QLatin1String(name));
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("raw") > 0);
        }
        QVERIFY(QFile::copy(data("clip_160x90.mp4"), dcim + QStringLiteral("/MVI_0001.MP4")));
        QVERIFY(QFile::copy(data("tone.flac"), dcim + QStringLiteral("/MVI_0002.MP4")));
        drop(m_window.get(), {dcim});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 4, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(), QStringLiteral("Added 2 files to the playlist"), 10000);
        m_window->player()->stop();   // lets go of the files, so the folder can be deleted
    }

    // A folder whose name ends like a file that can't play ("Trip.bak",
    // "Old.zip") is a folder all the same: it is read, its videos join the
    // list, and nothing says it was left out (it once did, by its name
    // alone, while its video played).
    void aFolderNamedLikeANonMediaFileIsNotLeftOut()
    {
        QTemporaryDir dir;
        const QString trip = dir.filePath(QStringLiteral("Trip.bak"));
        const QString old = dir.filePath(QStringLiteral("Old.zip"));
        QVERIFY(QDir().mkpath(trip) && QDir().mkpath(old));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), trip + QStringLiteral("/clip_30s.mp4")));
        QVERIFY(QFile::copy(data("chirp_30s.mp4"), old + QStringLiteral("/chirp_30s.mp4")));
        const QString notes = dir.filePath(QStringLiteral("notes.txt"));
        {
            QFile f(notes);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }

        // Alone, into an empty window: it plays, and nothing is left out.
        drop(m_window.get(), {trip});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip_30s.mp4"}), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QVERIFY2(!m_window->controls()->message().contains(QLatin1String("left out"), Qt::CaseInsensitive),
                 qPrintable(m_window->controls()->message()));

        // With a text file, onto "Add to playlist": the folder's video
        // joins, only the text file is told of.
        drop(m_window.get(), {old, notes});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip_30s.mp4", "chirp_30s.mp4"}), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(),
                                  QStringLiteral("Left out notes.txt: not a video or audio file · added 1 file"), 10000);
        m_window->player()->stop();   // lets go of the files, so the folders can be deleted
    }

    // In a window of the first-run size the bar has room for about one
    // short sentence. What was left out comes first and shows whole there;
    // a long name is shortened in its middle, so its end (".txt") shows,
    // and what was added is told by its number. (With the added film's
    // name first, "Added Holiday 2024 ... (1080p).mp4 · l…" said nothing of
    // what was left out.) Checked on what the bar draws, not on the words
    // it was given: those were right while the screen cut them.
    void leftOutFileShowsWholeInTheFirstWindow()
    {
        m_window->resize(WindowSizer::kDefaultSize);
        QTRY_COMPARE(m_window->size(), WindowSizer::kDefaultSize);
        ControlBar *bar = m_window->controls();
        QTemporaryDir dir;
        const QString film = dir.filePath(QStringLiteral("Holiday 2024 - Day 3 - Beach at sunset (1080p).mp4"));
        QVERIFY(QFile::copy(data("clip_160x90.mp4"), film));
        const QString longNotes = dir.filePath(QStringLiteral("Holiday 2024 - Day 3 - Beach at sunset - notes.txt"));
        const QString photo = dir.filePath(QStringLiteral("photo.jpg"));
        for (const QString &path : {longNotes, photo}) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }
        drop(m_window.get(), {data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);

        // A short name: all of it shows.
        drop(m_window.get(), {photo, film});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        const QString shortText = QStringLiteral("Left out photo.jpg: not a video or audio file · added 1 file");
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), shortText, 10000);
        QTRY_COMPARE(bar->shownMessage(), shortText);

        // A long one: only it is shortened, in its middle.
        m_window->playlist()->remove({1});
        drop(m_window.get(), {longNotes, film});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        const QString before = QStringLiteral("Left out ");
        const QString after = QStringLiteral(": not a video or audio file · added 1 file");
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), before + QFileInfo(longNotes).fileName() + after, 10000);
        QString shown;   // the last one looked at, for the failure's words (the message may be gone by then)
        QTRY_VERIFY2((shown = bar->shownMessage()).startsWith(before) && shown.endsWith(after),
                     qPrintable(QStringLiteral("cut off: \"%1\"").arg(shown)));
        const QString shownName = shown.mid(before.size()).chopped(after.size());
        // Its start and its end, a few letters in all ("Holid…s.txt" in
        // CI's font): how many depends on the font.
        const QString wholeName = QFileInfo(longNotes).fileName();
        const qsizetype cut = shownName.indexOf(QChar(0x2026));
        const QString head = shownName.left(cut);
        const QString tail = shownName.mid(cut + 1);
        QVERIFY2(cut > 0 && !tail.isEmpty() && wholeName.startsWith(head) && wholeName.endsWith(tail)
                     && head.size() + tail.size() >= ControlBar::kNameLetters,
                 qPrintable(shownName));
        m_window->player()->stop();   // lets go of the files, so the folder can be deleted
    }

    void dropZoneShowsOverAVideo()
    {
        DropZone *zone = m_window->dropZone();
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(data("tone.opus"))});
        const QPoint left(m_window->width() / 4, m_window->height() / 2);
        const QPoint right(m_window->width() * 3 / 4, m_window->height() / 2);

        // Nothing loaded: no choice to make, the start screen lights up.
        QDragEnterEvent enterEmpty(dragPoint(left), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &enterEmpty);
        QVERIFY(enterEmpty.isAccepted());
        QVERIFY(!zone->isVisible());
        QDragLeaveEvent leaveEmpty;
        QApplication::sendEvent(m_window.get(), &leaveEmpty);

        // Over a video: two halves, the one under the pointer lit.
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QDragEnterEvent enter(dragPoint(left), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &enter);
        QVERIFY(enter.isAccepted());
        QVERIFY(zone->isVisible());
        QCOMPARE(zone->highlighted(), DropZone::Choice::PlayNow);
        QDragMoveEvent move(dragPoint(right), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &move);
        QVERIFY(move.isAccepted());
        QCOMPARE(zone->highlighted(), DropZone::Choice::AddToPlaylist);
        // It covers the video, above the controls.
        QCOMPARE(zone->geometry(), m_window->centralWidget()->rect());
        QVERIFY(zone->halfRect(DropZone::Choice::PlayNow).right() < zone->halfRect(DropZone::Choice::AddToPlaylist).left());
        QDragLeaveEvent leave;
        QApplication::sendEvent(m_window.get(), &leave);
        QVERIFY(!zone->isVisible());
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_30s.mp4"}));   // nothing dropped
    }

    // "Add to playlist" says where dropped files go. In size order (the
    // app's own), a file goes in by size among the files still to come,
    // after the one playing (never above it, where Next would not reach
    // it: the walk of 17 December), so the half must not promise "Plays
    // after the rest"; with the list in the order things were added, that
    // is what happens, and it says so.
    void addToPlaylistSaysWhereFilesGo()
    {
        MpvPlayer *player = m_window->player();
        DropZone *zone = m_window->dropZone();
        const QPointF right(m_window->width() * 3 / 4.0, m_window->height() / 2.0);
        const auto hintOverRight = [&](const QString &file) {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(file)});
            QDragEnterEvent enter(dragPoint(right), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &enter);
            const bool shown = zone->isVisible() && zone->highlighted() == DropZone::Choice::AddToPlaylist;
            const QString hint = zone->hint(DropZone::Choice::AddToPlaylist);
            QDragLeaveEvent leave;
            QApplication::sendEvent(m_window.get(), &leave);
            return shown ? hint : QString();
        };

        // In size order: the smaller of two plays, a bigger one is dropped.
        m_window->setBiggestFirst(true);
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"clip_30s.mp4", "clip_160x90.mp4"}), 10000);
        m_window->playRow(1);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        const QString sorted = hintOverRight(data("seek_longgop.mp4"));
        QVERIFY2(!sorted.isEmpty(), "the two halves show over the video");
        QVERIFY2(!sorted.contains(QLatin1String("after the rest"), Qt::CaseInsensitive), qPrintable(sorted));
        QVERIFY2(sorted.contains(QLatin1String("size"), Qt::CaseInsensitive), qPrintable(sorted));
        drop(m_window.get(), {data("seek_longgop.mp4")}, Qt::NoModifier, right);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"clip_30s.mp4", "clip_160x90.mp4", "seek_longgop.mp4"}), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);   // it went in after the one playing, though bigger

        // In the order things were added: after the rest, as it says.
        m_window->setBiggestFirst(false);
        const QString after = hintOverRight(data("noindex.avi"));
        QCOMPARE(after, QStringLiteral("Plays after the rest"));
        drop(m_window.get(), {data("noindex.avi")}, Qt::NoModifier, right);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"clip_30s.mp4", "clip_160x90.mp4", "seek_longgop.mp4", "noindex.avi"}),
                                  10000);
        player->stop();
    }

    void dropOnPlayNowPlaysAtOnce()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        drop(m_window.get(), {data("tone.opus"), data("rotated_90.mp4")}, Qt::NoModifier,
             QPointF(m_window->width() / 4.0, m_window->height() / 2.0));
        QVERIFY(!m_window->dropZone()->isVisible());
        // Right after the playing file, the rest of the list kept.
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"clip_30s.mp4", "rotated_90.mp4", "tone.opus", "clip_160x90.mp4"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("rotated_90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    // A file in the list already, dropped on "Play now": it plays where it
    // is, as one opened from Explorer or Finder does, not as a second row.
    // Of several dropped, the one the drop starts with (biggest first, as
    // shipped) plays in its row if listed, and only the new ones join.
    void dropOnPlayNowPlaysAListedFileWhereItIs()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20)
                && make("d new.mp4", 1 << 19));
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        const auto dropNow = [&](const QStringList &files) {
            QStringList paths;
            for (const QString &file : files)
                paths.append(dir.filePath(file));
            drop(m_window.get(), paths, Qt::NoModifier, QPointF(m_window->width() / 4.0, m_window->height() / 2.0));
        };
        m_window->setBiggestFirst(true);
        m_window->openFiles({dir.filePath("a small.mp4"), dir.filePath("b big.mp4"), dir.filePath("c middle.mp4")});
        const QStringList sorted = {"b big.mp4", "c middle.mp4", "a small.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), sorted, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("b big.mp4"), 10000);

        // One in the list: it plays in its row, nothing is added.
        dropNow({"a small.mp4"});
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(names(m_window->playlist()), sorted);

        // A listed one and a new, smaller one: the listed plays in its row,
        // the new one joins the list once, in its place by size.
        dropNow({"d new.mp4", "c middle.mp4"});
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("c middle.mp4"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"b big.mp4", "c middle.mp4", "d new.mp4", "a small.mp4"}), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // A folder whose files are in the list already, dropped on "Play now":
    // only its new files join the list, once, and the file the drop starts
    // with plays where it is if listed, as for loose files. Read in the
    // background, as every folder is: biggest first in one batch (as
    // shipped), and in name order the first file at once and the rest
    // later, so a batch with nothing new doesn't count as the first.
    void folderDroppedOnPlayNowListsOnlyItsNewFiles()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20));
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        const auto dropFolderNow = [&] {
            drop(m_window.get(), {dir.path()}, Qt::NoModifier,
                 QPointF(m_window->width() / 4.0, m_window->height() / 2.0));
        };
        m_window->setBiggestFirst(true);
        m_window->openFiles({dir.path()});
        QStringList list = {"b big.mp4", "c middle.mp4", "a small.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), list, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("b big.mp4"), 10000);
        m_window->playRow(2);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);

        // All of it listed: the biggest plays in its row, nothing is added.
        dropFolderNow();
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("b big.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(names(m_window->playlist()), list);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        // Nor does it say the folder had nothing to play, or "Added 0 files".
        const auto saysNothingAdded = [&] {
            const QString said = m_window->controls()->message();
            return said.contains(QLatin1String("No video or audio")) || said.contains(QLatin1String("Nothing to play"))
                   || said.contains(QLatin1String("Added"));
        };
        QVERIFY2(!saysNothingAdded(), qPrintable(m_window->controls()->message()));

        // Each file the list's current entry turns to: a new file that
        // doesn't start is never asked for, not even for a moment.
        QStringList madeCurrent;
        const QMetaObject::Connection watch =
            connect(m_window->playlist(), &Playlist::currentIndexChanged, this,
                    [&] { madeCurrent.append(QFileInfo(m_window->playlist()->current()).fileName()); });

        // One new, smaller file: it joins once, in its place by size; the
        // biggest, listed, plays in its row.
        m_window->playRow(2);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);
        QVERIFY(make("d new.mp4", 1 << 19));
        madeCurrent.clear();
        dropFolderNow();
        list = QStringList({"b big.mp4", "c middle.mp4", "d new.mp4", "a small.mp4"});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), list, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("b big.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY2(!madeCurrent.contains(QStringLiteral("d new.mp4")), qPrintable(madeCurrent.join(QLatin1String(", "))));

        // A new file bigger than all: it joins once and plays, right after
        // the one that played (never above the files played already).
        QVERIFY(make("e huge.mp4", 5 << 20));
        dropFolderNow();
        list.insert(1, QStringLiteral("e huge.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("e huge.mp4"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), list, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(names(m_window->playlist()), list);

        // In name order: the folder's own files come first, all listed, and
        // the first ("a small") plays in its row; a new file in a subfolder,
        // read after them (held back until then where the drive can be
        // slowed, SlowDrive.h), joins once and doesn't start: the batch
        // with nothing new was the folder's first.
        m_window->setBiggestFirst(false);
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("later")));
        QVERIFY(make("later/f late.mp4", 0));
        slowdrive::Scope slow;
        const bool held = slowdrive::available();
        if (held)
            slowdrive::hold(dir.filePath("later"), 10000);
        madeCurrent.clear();
        dropFolderNow();
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);
        if (held) {
            QVERIFY(slowdrive::waitUntilHeld());
            QCOMPARE(names(m_window->playlist()), list);   // the subfolder isn't read yet
            slowdrive::letGo();
        }
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(playing(), QStringLiteral("a small.mp4"));
        const QStringList now = names(m_window->playlist());
        QCOMPARE(now.size(), list.size() + 1);
        QCOMPARE(now.count(QStringLiteral("f late.mp4")), 1);
        QCOMPARE(m_window->playlist()->fileAt(m_window->playlist()->currentIndex()),
                 QDir::cleanPath(dir.filePath("a small.mp4")));
        QVERIFY2(!madeCurrent.contains(QStringLiteral("f late.mp4")), qPrintable(madeCurrent.join(QLatin1String(", "))));
        disconnect(watch);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // More than 64 items dropped on "Play now", one of them a folder whose
    // files are listed: the loose ones are left out by their names
    // (playNowAfterCurrent()), and the folder, read in the background,
    // lists only its new files, as a folder dropped alone does.
    void bigDropWithAListedFolderOnPlayNowListsOnlyItsNewFiles()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QStringList items;
        for (int i = 0; i < 66; ++i) {
            const QString name = QStringLiteral("loose %1.mp4").arg(i, 2, 10, QLatin1Char('0'));
            QVERIFY(make(name, 0));
            items.append(dir.filePath(name));
        }
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("sub")));
        QVERIFY(make(QStringLiteral("sub/x one.mp4"), 1 << 10) && make(QStringLiteral("sub/y two.mp4"), 2 << 10));
        items.append(dir.filePath(QStringLiteral("sub")));
        QVERIFY(items.size() > 64);
        const auto dropNow = [&] {
            drop(m_window.get(), items, Qt::NoModifier, QPointF(m_window->width() / 4.0, m_window->height() / 2.0));
        };
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setBiggestFirst(true);
        m_window->openFiles(items);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 68, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders() && !playing().isEmpty(), 10000);

        // All listed: nothing is added.
        dropNow();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(m_window->playlist()->count(), 68);

        // A new file in the folder, bigger than all: it joins once, and plays.
        QVERIFY(make(QStringLiteral("sub/z new.mp4"), 1 << 20));
        dropNow();
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("z new.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);
        const QStringList now = names(m_window->playlist());
        QCOMPARE(now.size(), 69);
        for (const QString &name : {QStringLiteral("x one.mp4"), QStringLiteral("y two.mp4"), QStringLiteral("z new.mp4")})
            QVERIFY2(now.count(name) == 1, qPrintable(name));
        QCOMPARE(m_window->playlist()->fileAt(m_window->playlist()->currentIndex()),
                 QDir::cleanPath(dir.filePath(QStringLiteral("sub/z new.mp4"))));
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    void dropWithShiftReplaces()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        drop(m_window.get(), {data("tone.opus")}, Qt::ShiftModifier);
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"tone.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
    }

    void dropOnEmptyPlayerStartsPlaying()
    {
        drop(m_window.get(), {m_show});
        QTRY_COMPARE(m_window->playlist()->count(), 4);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
    }

    void dropFromAnotherAppTakesTheKeyboard_data()
    {
        QTest::addColumn<QString>("on");
        QTest::newRow("on the picture") << QStringLiteral("picture");
        QTest::newRow("on the open playlist") << QStringLiteral("list");
        // The panel's own drop (PlaylistPanel::dropEvent), around the list:
        // on its hint, "Drop files or folders here".
        QTest::newRow("on the open playlist's hint") << QStringLiteral("hint");
    }

    void dropFromAnotherAppTakesTheKeyboard()
    {
        // Files dragged from a file manager onto the player: Space, the
        // arrows and M work at once, with no click on the window first. The
        // file manager is the app in front with the keyboard while the
        // person drags, and a system doesn't hand the keyboard to the window
        // that takes a drop (Windows doesn't; macOS doesn't when the drag
        // came from another app), so the player takes it itself and comes
        // to the front (MainWindow::takeKeyboardAfterDrop).
        //
        // Here the other app is a program of its own (tests/tools/
        // drop_source.cpp), over the left part of the player and holding
        // the X input focus; it drops a clip on the right part through the
        // X server's drag protocol, as a file manager does. The keys are
        // then pressed as a keyboard's are, at the window that the X server
        // gives the keyboard (pressAsTheKeyboardDoes). The open playlist
        // takes its own drops (PlaylistPanel), and the same holds there.
        // Run with no window
        // manager (tst_window's shares) and under openbox
        // (tst_window_keys_1920x1080_1x).
#if !defined(VP_HAVE_XCB) || !defined(VP_DROP_SOURCE)
        QSKIP("Needs X11 and tests/tools/drop_source (Linux)");
#else
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            QSKIP("Needs X11: the other app's drop comes through the X server");
        QFETCH(QString, on);
        const bool onList = on != QLatin1String("picture");
        MainWindow *window = m_window.get();
        MpvPlayer *player = window->player();
        QVERIFY(window->playlist()->isEmpty());
        if (onList) {
            window->setPlaylistVisible(true);
            QTRY_VERIFY(window->playlistPanel()->isVisible());
        }

        const QRect frame = window->frameGeometry();
        const QRect over(frame.x(), frame.y(), std::max(120, frame.width() / 3), frame.height());
        QProcess source;
        source.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        source.start(QStringLiteral(VP_DROP_SOURCE),
                     {QString::number(over.x()), QString::number(over.y()), QString::number(over.width()),
                      QString::number(over.height()), data("clip_30s.mp4")});
        QVERIFY2(source.waitForStarted(5000), qPrintable(source.errorString()));
        const auto stop = qScopeGuard([&source] {
            source.closeWriteChannel();
            if (!source.waitForFinished(5000)) {
                source.kill();
                source.waitForFinished(2000);
            }
        });
        QString out;
        const auto readLine = [&source, &out](const QString &start) {
            (void)QTest::qWaitFor([&] {
                while (source.canReadLine()) {
                    const QString line = QString::fromUtf8(source.readLine()).trimmed();
                    if (line.startsWith(start)) {
                        out = line;
                        return true;
                    }
                }
                return source.state() != QProcess::Running;
            }, 10000);
            return out.startsWith(start);
        };

        // The other app is in front, with the keyboard.
        QVERIFY2(readLine(QStringLiteral("ready ")), "the other program never had the keyboard");
        const xcb_window_t other = xcb_window_t(out.section(QLatin1Char(' '), 1).toULongLong());
        QString where;
        QTRY_VERIFY_WITH_TIMEOUT(!systemKeyboardWindow(&where), 3000);
        QTRY_VERIFY(!window->isActiveWindow());
        QVERIFY2(!xStackedInFront(window, other, &where), qPrintable(where));

        // The drop, on the part of the player that shows: the clip plays.
        // It lands where it is meant to: the open playlist takes its own
        // drops (pathsDropped), the picture leaves them to the window.
        QWidget *hint = window->playlistPanel()->findChild<QWidget *>(QStringLiteral("PlaylistDropHint"));
        QVERIFY(hint);
        QPoint at;
        if (on == QLatin1String("hint")) {
            QTRY_VERIFY(hint->isVisible());
            at = hint->mapToGlobal(hint->rect().center());
        } else {
            QWidget *target = onList ? static_cast<QWidget *>(window->playlistPanel()) : window;
            at = target->mapToGlobal(QPoint(target->width() * 3 / 4, target->height() / 2));
        }
        QVERIFY2(at.x() > over.right(), "the drop point is under the other program's window");
        QWidget *under = QApplication::widgetAt(at);
        QVERIFY(onList == (under && window->playlistPanel()->isAncestorOf(under)));
        // The list's rows (PlaylistView) or the panel around them.
        QCOMPARE(under && window->playlistPanel()->view()->isAncestorOf(under), on == QLatin1String("list"));
        QCOMPARE(under == hint, on == QLatin1String("hint"));
        QSignalSpy onTheList(window->playlistPanel(), &PlaylistPanel::pathsDropped);
        const QRect geometry = window->geometry();
        source.write(QStringLiteral("drop %1 %2\n").arg(at.x()).arg(at.y()).toUtf8());
        QVERIFY2(readLine(QStringLiteral("dropped ")), "the drag never ended");
        QCOMPARE(out, QStringLiteral("dropped %1").arg(int(Qt::CopyAction)));
        QTRY_COMPARE(window->playlist()->count(), 1);
        QCOMPARE(onTheList.count(), onList ? 1 : 0);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused() && player->position() > 0, 10000);

        // The keyboard is the player's, by the system: Space pauses and M
        // mutes, pressed as a keyboard's keys, with no click first.
        QVERIFY2(QTest::qWaitFor([&] { return systemKeyboardWindow(&where) == window->windowHandle(); }, 2000),
                 qPrintable(where));
        QTRY_VERIFY(window->isActiveWindow());
        QVERIFY2(pressAsTheKeyboardDoes(Qt::Key_Space, &where), qPrintable(where));
        QTRY_VERIFY(player->isPaused());
        QVERIFY2(pressAsTheKeyboardDoes(Qt::Key_M, &where), qPrintable(where));
        QTRY_VERIFY(player->isMuted());
        // And it came to the front.
        QVERIFY2(QTest::qWaitFor([&] { return xStackedInFront(window, other, &where); }, 2000), qPrintable(where));
        // Neither moved nor resized (the size the person gave it stays).
        QCOMPARE(window->geometry(), geometry);
#endif
    }

    // The keyboard on one of the empty window's Open buttons (a person
    // tabbed there), and a file dropped from another app: the keyboard goes
    // to the video at the drop (MainWindow::takeKeyboardAfterDrop), not
    // only once the picture shows (updatePictureState()). Until then Space
    // would click Open and bring up the file dialog.
    void dropFromAnotherAppTakesTheKeyboardOffTheOpenButton()
    {
        MainWindow *window = m_window.get();
        const QList<QAbstractButton *> open = window->findChildren<QAbstractButton *>(QStringLiteral("EmptyOpenButton"));
        QVERIFY(!open.isEmpty() && open.first()->isVisible());
        open.first()->setFocus(Qt::TabFocusReason);
        QCOMPARE(window->focusWidget(), open.first());
        QWidget *video = window->findChild<QWidget *>(QStringLiteral("centralWidget"));
        QVERIFY(video);

        // A drop event with no drag of this app's: from another app. The
        // file plays only after the drop returns (MainWindow::dropEvent).
        drop(window, {data("clip_30s.mp4")});
        QVERIFY(open.first()->isVisible());
        QCOMPARE(window->focusWidget(), video);
        QTRY_VERIFY_WITH_TIMEOUT(!window->player()->isIdle(), 10000);
        QCOMPARE(window->focusWidget(), video);
    }

    void droppedFilesPlayInNameOrder()
    {
        // As Windows Explorer sends them when "Ep 2" is the file grabbed.
        drop(m_window.get(), {m_show + QStringLiteral("/Ep 2.mp4"), m_show + QStringLiteral("/Ep 10.mp4"),
                              m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Extras")});
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "theme.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"), 10000);
    }

    void dropOfFilesAndAFolderIsTheSameInAnyOrder()
    {
        // However the file manager orders the drag, the folder comes after
        // the loose files: never between two episodes.
        const QString ep1 = m_show + QStringLiteral("/Ep 1.mp4");
        const QString ep2 = m_show + QStringLiteral("/Ep 2.mp4");
        const QString ep10 = m_show + QStringLiteral("/Ep 10.mp4");
        const QString extras = m_show + QStringLiteral("/Extras");
        const QStringList expected = {"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "theme.opus"};
        const QList<QStringList> orders = {
            {extras, ep2, ep10, ep1},
            {ep2, extras, ep1, ep10},
            {ep10, ep1, extras, ep2},
            {ep1, ep2, ep10, extras},
        };
        for (const QStringList &order : orders) {
            // Shift replaces the list, so each drop starts from scratch.
            drop(m_window.get(), order, Qt::ShiftModifier);
            QTRY_COMPARE(names(m_window->playlist()), expected);
            QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(),
                                      QStringLiteral("Ep 1.mp4"), 10000);
        }
    }

    void filesDroppedOnPanelGoInNameOrder()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 10.mp4")),
                      QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 1.mp4")),
                      QUrl::fromLocalFile(m_show + QStringLiteral("/Ep 2.mp4"))});
        // Below the last row: added at the end.
        const QPoint pos(view->viewport()->width() / 2, view->viewport()->height() - 4);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"clip_30s.mp4", "Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4"}));
    }

    void dropOnPanelInsertsWhereDropped()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        // Drop at the top of the first row: before it.
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(data("tone.opus"))});
        const QRect first = view->visualRect(m_window->playlist()->index(0));
        const QPoint pos(first.center().x(), first.top() + 1);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"tone.opus", "clip_30s.mp4", "clip_160x90.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);   // still the same file
        // Nothing was removed by the drag machinery afterwards.
        QTest::qWait(100);
        QCOMPARE(m_window->playlist()->count(), 3);
    }

    void keyboard()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());

        // Right / Left: exactly 5 s, also between keyframes (this clip has
        // one a second; a keyframe seek from 2.4 s lands on 7 or 8 s).
        player->seek(2.4);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 2.4) < 0.05, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 7.4) < 0.15, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 12.4) < 0.15, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 7.4) < 0.15, 5000);
        // Shift+Right: 30 s.
        player->seek(0);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < 0.1, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 25 || player->isAtEnd(), 5000);
        player->seek(5);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 5) < 0.1, 5000);

        // Space: play/pause.
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(!player->isPaused());
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(player->isPaused());

        // Ctrl+Up / Ctrl+Down: volume 5 % a step; M mutes.
        m_window->setVolumeLevel(50);
        QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
        QTRY_COMPARE(player->volume(), 55.0);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 55 %"));
        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QTRY_COMPARE(player->volume(), 45.0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(!player->isMuted());

        // N / B: next and previous item.
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);

        // B more than 3 s into a file starts it again. (Right after the
        // switch back: the seek goes to 12 s, not to the 2 s clip's end.)
        player->pause();
        player->seek(12);
        QTRY_VERIFY2_WITH_TIMEOUT(player->position() > 10,
                                  qPrintable(QStringLiteral("at %1 s of %2 s, %3")
                                                 .arg(player->position())
                                                 .arg(player->duration())
                                                 .arg(player->isSeeking() ? "seeking" : "not seeking")),
                                  5000);
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < 1, 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // P: playlist panel. F: fullscreen, and F again or Esc leaves it;
        // F11, Return and Alt+Return (Windows) do the same.
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QVERIFY(m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_P);
        QVERIFY(!m_window->playlistPanel()->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_F);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_F);
        QTRY_VERIFY(!m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_F11);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Escape);
        QTRY_VERIFY(!m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Return);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_F11);
        QTRY_VERIFY(!m_window->isFullScreen());
#ifndef Q_OS_MACOS
        QTest::keyClick(m_window.get(), Qt::Key_Return, Qt::AltModifier);
        QTRY_VERIFY(m_window->isFullScreen());
        QTest::keyClick(m_window.get(), Qt::Key_Escape);
        QTRY_VERIFY(!m_window->isFullScreen());
#endif
    }

    void keysAreShownWhereTheCommandsAre()
    {
        // Fit has W (F is fullscreen, as in most players): the button says
        // "Fit" and its key, and so does the right-click menu.
        auto *fit = m_window->findChild<QAbstractButton *>(QStringLiteral("FitButton"));
        QVERIFY(fit);
        QCOMPARE(fit->text(), QStringLiteral("Fit"));
        QVERIFY2(fit->toolTip().contains(QStringLiteral("(W)")), qPrintable(fit->toolTip()));
        auto *full = m_window->findChild<QAbstractButton *>(QStringLiteral("FullscreenButton"));
        QVERIFY2(full->toolTip().contains(QStringLiteral("(F)")), qPrintable(full->toolTip()));
        bool fitSeen = false;
        bool fullSeen = false;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QStringLiteral("Fit Window to Video")) {
                fitSeen = true;
                QCOMPARE(a->shortcut(), QKeySequence(Qt::Key_W));
                // Shown in the right-click menu on a Mac too (Qt hides it
                // there unless asked).
                QVERIFY(a->isShortcutVisibleInContextMenu());
            } else if (a->text() == QStringLiteral("Fullscreen")) {
                fullSeen = true;
                QCOMPARE(a->shortcut(), QKeySequence(Qt::Key_F));
                QVERIFY(a->shortcuts().contains(QKeySequence(Qt::Key_F11)));
            }
        }
        QVERIFY(fitSeen && fullSeen);

        // Quit has a key on every system: Qt gives Windows none of its own.
        bool quitSeen = false;
        for (QAction *a : m_window->actions()) {
            if (a->text() == QStringLiteral("&Quit")) {
                quitSeen = true;
#ifdef Q_OS_MACOS
                QCOMPARE(a->shortcut(), QKeySequence(QKeySequence::Quit));
#else
                QCOMPARE(a->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_Q));
#endif
            }
        }
        QVERIFY(quitSeen);
    }

    // The Mac's menu bar, built here into a bar of the test's own (on a Mac
    // it is the window's, at the top of the screen): the commands and keys
    // a Mac user expects there. Qt::CTRL is the Command key on a Mac, so
    // Ctrl+O here is Cmd+O there. Quit and About carry the roles that make
    // Qt move them into the application menu ("Video Player"), where macOS
    // puts them; nothing else may move there.
    void macMenuBarFollowsAppleConventions()
    {
#ifdef Q_OS_MACOS
        constexpr bool onMac = true;
#else
        constexpr bool onMac = false;
#endif
        QMenuBar bar;
        m_window->fillMenuBar(&bar);
        QMap<QString, QMenu *> menus;
        QStringList titles;
        for (QAction *a : bar.actions()) {
            QVERIFY(a->menu());
            titles << a->text();
            menus.insert(a->text(), a->menu());
        }
        QCOMPARE(titles, (QStringList{"&File", "&Playback", "&View", "&Window", "&Help"}));
        const auto item = [&menus](const char *menu, const char *text) -> QAction * {
            for (QAction *a : menus.value(QLatin1String(menu))->actions()) {
                if (a->text() == QString::fromUtf8(text))
                    return a;
            }
            return nullptr;
        };
        for (const auto &[menu, text] : {std::pair{"&File", "&Open Files…"}, {"&File", "Close Window"},
                                         {"&File", "&Quit"}, {"&View", "Fullscreen"},
                                         {"&Window", "Minimize"}, {"&Help", "&About Video Player"}})
            QVERIFY2(item(menu, text), qPrintable(QStringLiteral("no %1 in %2").arg(QString::fromUtf8(text), QLatin1String(menu))));
        QCOMPARE(item("&File", "&Open Files…")->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_O));
        QCOMPARE(item("&File", "Close Window")->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_W));
        QCOMPARE(item("&File", "&Quit")->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_Q));
        QCOMPARE(item("&Window", "Minimize")->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_M));
        QCOMPARE(item("&File", "&Quit")->menuRole(), QAction::QuitRole);
        QCOMPARE(item("&Help", "&About Video Player")->menuRole(), QAction::AboutRole);
        // Every other item stays where it is: NoRole, or a text that Qt's
        // guess (TextHeuristicRole, the default) leaves alone. Qt 6.10's
        // guess (qcocoamenuitem.mm, detectMenuRole): starts with About,
        // Config, Preference, Options, Setting, Setup, Quit or Exit, ends
        // with About, or is Cut, Copy, Paste or Select All.
        const auto qtWouldMove = [](QString text) {
            text.remove(QLatin1Char('&'));
            for (const char *start : {"About", "Config", "Preference", "Options", "Setting", "Setup", "Quit", "Exit"}) {
                if (text.startsWith(QLatin1String(start), Qt::CaseInsensitive))
                    return true;
            }
            if (text.endsWith(QLatin1String("About"), Qt::CaseInsensitive))
                return true;
            for (const char *whole : {"Cut", "Copy", "Paste", "Select All"}) {
                if (text.compare(QLatin1String(whole), Qt::CaseInsensitive) == 0)
                    return true;
            }
            return false;
        };
        for (QMenu *menu : std::as_const(menus)) {
            for (QAction *a : menu->actions()) {
                if (a->isSeparator() || a->menuRole() == QAction::QuitRole || a->menuRole() == QAction::AboutRole
                    || a->menuRole() == QAction::NoRole)
                    continue;
                QCOMPARE(a->menuRole(), QAction::TextHeuristicRole);
                QVERIFY2(!qtWouldMove(a->text()), qPrintable(a->text()));
            }
        }
        // Close Window and Minimize are the Mac's alone: elsewhere Ctrl+W
        // and Ctrl+M stay free (no menu bar, so not the window's keys).
#ifndef Q_OS_MACOS
        QVERIFY(!m_window->actions().contains(item("&File", "Close Window")));
        QVERIFY(!m_window->actions().contains(item("&Window", "Minimize")));
#endif

        // Minimize sends the window to the Dock, as the yellow button does.
        // Qt calls it minimized at once; macOS takes it there (the window no
        // longer exposed) as its animation ends, and a window brought back
        // before then goes to the Dock all the same (macOS 26).
        item("&Window", "Minimize")->trigger();
        // A Mac reports the state before the window has gone: wait for that
        // too (an X server may keep a minimized window exposed).
        QTRY_VERIFY(m_window->isMinimized() && (!onMac || !m_window->windowHandle()->isExposed()));
        m_window->showNormal();
        QTRY_VERIFY(!m_window->isMinimized() && (!onMac || m_window->windowHandle()->isExposed()));
        // But not out of full screen, where macOS offers no minimising.
        m_window->showFullScreen();
        QTRY_VERIFY(m_window->isFullScreen());
        item("&Window", "Minimize")->trigger();
        QTest::qWait(200);
        QVERIFY(!m_window->isMinimized());
        QVERIFY(m_window->isFullScreen());
        m_window->showNormal();
        QTRY_VERIFY(!m_window->isFullScreen());

        // Close Window closes the window, as its close button does. (It acts
        // on the window in front: once back from full screen's own space.)
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QVERIFY(m_window->isVisible());
        item("&File", "Close Window")->trigger();
        QTRY_VERIFY(!m_window->isVisible());
    }

    // Close Window and Minimize act on the window in front, as on any Mac.
    // On a Mac the About box doesn't block the player (Qt shows it
    // modeless there): with it in front, Cmd+W closes the box and leaves
    // the player playing, and Cmd+M minimizes neither (the box has no
    // minimize button, and the player isn't the window in front).
    void macWindowKeysActOnTheWindowInFront()
    {
        QMenuBar bar;
        m_window->fillMenuBar(&bar);
        QAction *closeWindow = nullptr;
        QAction *minimize = nullptr;
        for (QAction *m : bar.actions()) {
            for (QAction *a : m->menu()->actions()) {
                if (a->text() == QLatin1String("Close Window"))
                    closeWindow = a;
                else if (a->text() == QLatin1String("Minimize"))
                    minimize = a;
            }
        }
        QVERIFY(closeWindow && minimize);
        // As qmessagebox.cpp builds the About box on a Mac: modeless, with
        // a title and a close button only.
        auto *box = new QMessageBox(QMessageBox::Information, QStringLiteral("About Video Player"), QStringLiteral("x"),
                                    QMessageBox::NoButton, m_window.get(),
                                    Qt::WindowTitleHint | Qt::WindowSystemMenuHint);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(false);
        const QPointer<QMessageBox> guard(box);
        box->show();
        QVERIFY(QTest::qWaitForWindowExposed(box));
        box->activateWindow();
        box->windowHandle()->requestActivate();
        QTRY_COMPARE(QApplication::activeWindow(), static_cast<QWidget *>(box));

        // Minimize is grey here (macWindowItemsGreyWithNoWindowInFront), and
        // a grey item's trigger() does nothing, so this would pass with or
        // without the guard. Turn it on to prove the guard itself: even if
        // the item failed to grey out, Cmd+M must minimize neither window.
        QTRY_VERIFY(!minimize->isEnabled());
        minimize->setEnabled(true);
        minimize->trigger();
        QTest::qWait(300);
        QVERIFY2(!m_window->isMinimized(), "Cmd+M in the About box minimized the player");
        QVERIFY(guard && !guard->isMinimized());

        closeWindow->trigger();
        QTRY_VERIFY(!guard);
        QTest::qWait(300);
        QVERIFY2(m_window->isVisible(), "Cmd+W in the About box closed the player");
    }

    // A Mac greys out Close Window and Minimize when there is no window in
    // front to act on. With the player minimized (in the Dock) nothing is in
    // front, so File > Close Window must not quit the player mid-film, and
    // Window > Minimize has nothing to minimize; both come back once the
    // player is in front again. Minimize is grey, too, where it can't act:
    // the player in full screen, or the About box (no minimize button) in
    // front. The items are the same QActions on every system, so a bar of
    // the test's own shows their state.
    void macWindowItemsGreyWithNoWindowInFront()
    {
        QMenuBar bar;
        m_window->fillMenuBar(&bar);
        QAction *closeWindow = nullptr;
        QAction *minimize = nullptr;
        for (QAction *m : bar.actions()) {
            for (QAction *a : m->menu()->actions()) {
                if (a->text() == QLatin1String("Close Window"))
                    closeWindow = a;
                else if (a->text() == QLatin1String("Minimize"))
                    minimize = a;
            }
        }
        QVERIFY(closeWindow && minimize);
        QTRY_VERIFY(closeWindow->isEnabled());
        QTRY_VERIFY(minimize->isEnabled());

        m_window->showMinimized();
        QTRY_VERIFY(m_window->isMinimized());
        QTRY_VERIFY2(!closeWindow->isEnabled(), "Close Window is not grey with the player minimized");
        QTRY_VERIFY2(!minimize->isEnabled(), "Minimize is not grey with the player minimized");
        // Even were an item stale and chosen (a key a moment before the
        // menu caught up), nothing is in front, so nothing closes.
        closeWindow->setEnabled(true);
        closeWindow->trigger();
        QTest::qWait(300);
        QVERIFY2(m_window->isVisible(), "Close Window with the player minimized closed the player");

        m_window->showNormal();
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QTRY_VERIFY2(closeWindow->isEnabled(), "Close Window stays grey with the player back in front");
        QTRY_VERIFY2(minimize->isEnabled(), "Minimize stays grey with the player back in front");

        // Full screen: macOS offers no minimising there.
        m_window->showFullScreen();
        QTRY_VERIFY(m_window->isFullScreen());
        QTRY_VERIFY2(!minimize->isEnabled(), "Minimize is not grey in full screen");
        QVERIFY(closeWindow->isEnabled());
        m_window->showNormal();
        QTRY_VERIFY(!m_window->isFullScreen());
        QTRY_VERIFY(minimize->isEnabled());

        // The About box in front: it can be closed, not minimized.
        auto *box = new QMessageBox(QMessageBox::Information, QStringLiteral("About Video Player"), QStringLiteral("x"),
                                    QMessageBox::NoButton, m_window.get(),
                                    Qt::WindowTitleHint | Qt::WindowSystemMenuHint);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(false);
        const QPointer<QMessageBox> guard(box);
        box->show();
        QVERIFY(QTest::qWaitForWindowExposed(box));
        box->activateWindow();
        box->windowHandle()->requestActivate();
        QTRY_COMPARE(QApplication::activeWindow(), static_cast<QWidget *>(box));
        QTRY_VERIFY2(!minimize->isEnabled(), "Minimize is not grey with the About box in front");
        QVERIFY(closeWindow->isEnabled());
        closeWindow->trigger();
        QTRY_VERIFY(!guard);
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QTRY_VERIFY(closeWindow->isEnabled());
        QTRY_VERIFY(minimize->isEnabled());
        QVERIFY(m_window->isVisible());
    }

    void nowPlayingShowsPlaceInList()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({m_show});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("1 of 4 · Ep 1.mp4"), 10000);
        auto *label = m_window->findChild<QLabel *>(QStringLiteral("NowPlayingLabel"));
        QVERIFY(label);
        QTRY_VERIFY(label->isVisible());
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("2 of 4 · Ep 2.mp4"), 10000);
        // A single file: its name alone.
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("clip_30s.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);

        // The second new-user walk's case: six files with long names, the
        // 5th playing, in the default 960 px window. The real label, not a
        // made-up width: closed, the playlist leaves room for part of the
        // name, shortened in its middle so ".mp4" stays; open, it leaves so
        // little that only the place in the list and a letter or two fit,
        // and "5 of 6 · " must stay whole (it used to read "5 of....mp4");
        // too little room for a few letters of the name leaves "5 of 6".
        QStringList six;
        for (int i = 1; i <= 6; ++i) {
            six.append(m_dir.path()
                       + QStringLiteral("/My holiday trip to the mountains with the whole family - day %1 "
                                        "of the long summer (full length, director's cut).mp4")
                             .arg(i));
            QVERIFY(QFile::exists(six.last()) || QFile::copy(data("clip_30s.mp4"), six.last()));
        }
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        m_window->openFiles(six);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->playRow(4);
        const QString place = QStringLiteral("5 of 6 · ");
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), place + QFileInfo(six.at(4)).fileName(), 10000);
        const auto fits = [label] {
            return label->isVisible()
                   && label->fontMetrics().horizontalAdvance(label->text()) <= label->contentsRect().width();
        };
        m_window->setPlaylistVisible(false);
        QTRY_VERIFY2(fits() && label->text().startsWith(place + QStringLiteral("My "))
                         && label->text().contains(QChar(0x2026)) && label->text().endsWith(QStringLiteral(".mp4")),
                     qPrintable(label->text()));
        // Open, the playlist leaves room for a stub of the name at most
        // ("5 of 6 · M…)"), which says nothing: the place alone shows.
        m_window->setPlaylistVisible(true);
        QTRY_VERIFY2(fits()
                         && (label->text() == QStringLiteral("5 of 6")
                             || (label->text().startsWith(place) && label->text().contains(QChar(0x2026))
                                 && label->text().size() > place.size() + ControlBar::kNameLetters)),
                     qPrintable(label->text()));
        qInfo("Now playing with the playlist open, %d px: \"%s\"", label->contentsRect().width(),
              qPrintable(label->text()));
        m_window->setPlaylistVisible(false);
    }

    void nowPlayingDropsANameStub()
    {
        // The third first-use walk: a 576 px window (Fit on a portrait
        // video) or the playlist open in the default window left
        // "3 of 8 · E…4". The place in the list alone reads better; with a
        // few letters' more room the shortened name comes back.
        const QFontMetrics fm(m_window->font());
        const QString name = QStringLiteral("Episode 10 of the long summer.mp4");
        const QString text = QStringLiteral("3 of 8 · ") + name;
        const int place = fm.horizontalAdvance(QStringLiteral("3 of 8 · "));
        const int letter = fm.horizontalAdvance(QLatin1Char('M'));
        QCOMPARE(ControlBar::fitText(fm, text, name, place + 3 * letter), QStringLiteral("3 of 8"));
        const QString roomy = ControlBar::fitText(fm, text, name, place + 14 * letter);
        QVERIFY2(roomy.startsWith(QStringLiteral("3 of 8 · Ep")) && roomy.contains(QChar(0x2026))
                     && roomy.endsWith(QStringLiteral(".mp4")),
                 qPrintable(roomy));
        QCOMPARE(ControlBar::fitText(fm, text, name, 10000), text);
        // A message keeps its words, as before: it is no place in a list.
        const QString added = QStringLiteral("Added ") + name + QStringLiteral(" to the playlist");
        const QString shortAdded = ControlBar::fitText(
            fm, added, name, fm.horizontalAdvance(QStringLiteral("Added  to the playlist")) + 3 * letter);
        QVERIFY2(shortAdded.startsWith(QStringLiteral("Added ")) && shortAdded.endsWith(QStringLiteral(" to the playlist")),
                 qPrintable(shortAdded));
    }

    void playingRowStaysOrangeWhenSelected()
    {
        // Clicking the playing file's row (or double-clicking it to play)
        // selects it; its text used to turn white then, like every other
        // row, so nothing showed which file plays.
        m_window->openFiles({m_show});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        auto *view = m_window->findChild<QListView *>(QStringLiteral("PlaylistView"));
        QVERIFY(view);
        QTRY_VERIFY(view->isVisible());
        const QModelIndex current = view->model()->index(m_window->playlist()->currentIndex(), 0);
        const QModelIndex other = view->model()->index(m_window->playlist()->currentIndex() + 1, 0);
        QVERIFY(current.isValid() && other.isValid());
        const auto orangeIn = [view](const QModelIndex &index) {
            // The text only, right of the row's icon.
            const QRect row = view->visualRect(index).adjusted(view->iconSize().width() + 16, 0, 0, 0);
            const QImage image = view->viewport()->grab(row).toImage();
            int orange = 0;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const QColor c = image.pixelColor(x, y);
                    if (c.red() > 180 && c.green() > 80 && c.green() < 180 && c.blue() < 110
                        && c.red() - c.blue() > 100)
                        ++orange;
                }
            }
            return orange;
        };
        view->selectionModel()->select(current, QItemSelectionModel::ClearAndSelect);
        QTRY_VERIFY2(orangeIn(current) > 15, qPrintable(QString::number(orangeIn(current))));
        // A selected row that doesn't play stays as it was: not orange.
        view->selectionModel()->select(other, QItemSelectionModel::ClearAndSelect);
        QCOMPARE(orangeIn(other), 0);
        m_window->setPlaylistVisible(false);
    }

    void mediaKeysPlayPauseAndSkip()
    {
        // The everyday walk on Windows: the keyboard's own play/pause key
        // (a laptop's Fn row, a media keyboard) did nothing. Now it does
        // what Space does, Next and Previous what N and P do, and the Play
        // and Pause keys that some keyboards and headsets send apart do only
        // what they say.
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        const auto key = [this](Qt::Key code) { pressKey(m_window.get(), code); };

        key(Qt::Key_MediaTogglePlayPause);
        QTRY_VERIFY(!player->isPaused());
        key(Qt::Key_MediaTogglePlayPause);
        QTRY_VERIFY(player->isPaused());

        // Pause while paused, and Play while playing, change nothing. (A
        // wrong toggle shows within this wait: mpv answers a pause in a few
        // milliseconds.)
        key(Qt::Key_MediaPause);
        QTest::qWait(400);
        QVERIFY(player->isPaused());
        key(Qt::Key_MediaPlay);
        QTRY_VERIFY(!player->isPaused());
        key(Qt::Key_MediaPlay);
        QTest::qWait(400);
        QVERIFY(!player->isPaused());
        key(Qt::Key_MediaPause);
        QTRY_VERIFY(player->isPaused());

        key(Qt::Key_MediaNext);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        key(Qt::Key_MediaPrevious);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);
    }

    void mediaPlayAndPausePressedTwiceAtOnce()
    {
        // A double tap, or a key pressed again while the PC is busy: the
        // second press comes before mpv has said that the first one paused
        // (or played). Pause twice is still paused, Play twice still playing.
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25 && !player->isPaused(), 10000);
        const auto twice = [this](Qt::Key code) {
            pressKey(m_window.get(), code);
            pressKey(m_window.get(), code);   // before mpv's answer to the first
        };

        twice(Qt::Key_MediaPause);
        QTRY_VERIFY(player->isPaused());
        QTest::qWait(400);   // a second press that switched it back shows by now
        QVERIFY(player->isPaused());

        twice(Qt::Key_MediaPlay);
        QTRY_VERIFY(!player->isPaused());
        QTest::qWait(400);
        QVERIFY(!player->isPaused());
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"));
    }

    void mediaPlayStartsAStoppedList()
    {
        // Files in the list, none loaded: the Play key starts the list, as
        // Space does, rather than doing nothing.
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->stop();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QTest::qWait(200);
        QVERIFY(player->isIdle());
        QCOMPARE(m_window->playlist()->count(), 2);

        pressKey(m_window.get(), Qt::Key_MediaPlay);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"));
    }

    void mediaPlayAtTheEndOfTheListStartsTheLastFileAgain()
    {
        // The last file of the list held at its end (played out, or paused
        // and sent past its end): the Play key starts it again from the
        // start, as Space does, rather than doing nothing there.
        MpvPlayer *player = m_window->player();
        setSpeed(player, 4);   // to the end sooner; normal speed for the presses
        m_window->openFiles({data("clip_160x90.mp4"), data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == 1 && player->duration() > 25
                                     && !player->isIdle(), 20000);
        player->seek(28.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && player->isPaused(), 10000);
        setSpeed(player, 1);
        const auto startedAgain = [player] {
            return !player->isPaused() && !player->isAtEnd() && player->position() < 1.5;
        };
        pressKey(m_window.get(), Qt::Key_MediaPlay);
        QTRY_VERIFY_WITH_TIMEOUT(startedAgain(), 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);

        // Paused a moment before its end and sent past it: mpv stops on the
        // last frame without calling it the end. Play starts it again there
        // too.
        player->pause();
        QTRY_VERIFY(player->isPaused());
        player->seek(40);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > player->duration() - 0.25, 5000);
        QTest::qWait(200);
        QVERIFY(player->isPaused());
        pressKey(m_window.get(), Qt::Key_MediaPlay);
        QTRY_VERIFY_WITH_TIMEOUT(startedAgain(), 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    void systemMediaKeysPlayPauseAndSkip()
    {
        // Another app in front: the keyboard's and headphones' media keys,
        // and the buttons of the system's media panel, reach the player
        // through the system (ui/MediaKeys.h): they do what the window's
        // own keys and buttons do, the panel shows the file, and the window
        // keeps the size it has.
        using mediakeys::Command;
        // Nothing has played yet: the keys stay with the app that had them.
        QCOMPARE(m_media->made, 0);
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25 && !player->isPaused(), 10000);
        QTRY_VERIFY(m_media->current);
        QCOMPARE(m_media->made, 1);
        const auto shown = [this] { return m_media->shown.isEmpty() ? mediakeys::NowPlaying() : m_media->shown.last(); };
        QTRY_COMPARE(shown().title, QStringLiteral("clip_30s.mp4"));
        QTRY_VERIFY(shown().playing);
        QVERIFY(shown().hasNext);
        QVERIFY(shown().hasPrevious);   // back to its start
        QTRY_VERIFY(shown().duration > 25);
        const QSize size = m_window->size();
        const auto press = [this](Command command) { m_media->current->press(command); };
        const auto file = [player] { return QFileInfo(player->currentFile()).fileName(); };

        press(Command::Pause);
        QTRY_VERIFY(player->isPaused());
        QTRY_VERIFY(!shown().playing);
        press(Command::Pause);   // Pause while paused changes nothing
        QTest::qWait(400);
        QVERIFY(player->isPaused());
        // A seek (the arrow keys, the seek bar) is a jump the panel can't
        // guess: it is told where the file is now. Paused, so that nothing
        // else (the screen kept on or let sleep) brings the news.
        player->seek(20);
        QTRY_VERIFY2(shown().position >= 19, qPrintable(QString::number(shown().position)));
        QVERIFY(player->isPaused());
        press(Command::Play);
        QTRY_VERIFY(!player->isPaused());
        QTRY_VERIFY(shown().playing);
        press(Command::PlayPause);
        QTRY_VERIFY(player->isPaused());
        press(Command::PlayPause);
        QTRY_VERIFY(!player->isPaused());

        press(Command::Next);
        QTRY_COMPARE_WITH_TIMEOUT(file(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTRY_COMPARE(shown().title, QStringLiteral("clip_160x90.mp4"));
        QTRY_VERIFY(!shown().hasNext);
        // The last file: Next is off, as its button is.
        press(Command::Next);
        QTest::qWait(400);
        QCOMPARE(file(), QStringLiteral("clip_160x90.mp4"));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        press(Command::Previous);
        QTRY_COMPARE_WITH_TIMEOUT(file(), QStringLiteral("clip_30s.mp4"), 10000);
        QTRY_COMPARE(shown().title, QStringLiteral("clip_30s.mp4"));
        QCOMPARE(m_window->size(), size);
        QCOMPARE(m_media->made, 1);
    }

    void aMediaKeyThatAlsoComesFromTheSystemCountsOnce()
    {
        // The window has the keys, and the system passes the same press on
        // too: one file on, not two; paused, not paused and played again.
        // Also on a busy computer, slow to act on the first of the two (as
        // CI's runners are at times): the other waits meanwhile, and is
        // still its twin.
        using mediakeys::Command;
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("chirp_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25 && !player->isPaused(), 10000);
        QTRY_VERIFY(m_media->current);
        const auto file = [player] { return QFileInfo(player->currentFile()).fileName(); };
        // The window's thread held up for longer than the twin window, once,
        // the next time `signal` comes: the work of acting on a press. Says
        // whether it came.
        const auto slowToAct = [](auto *sender, auto signal) {
            auto connection = std::make_shared<QMetaObject::Connection>();
            auto came = std::make_shared<bool>(false);
            *connection = connect(sender, signal, sender, [connection, came] {
                disconnect(*connection);
                *came = true;
                QThread::msleep(MediaKeys::kTwinMs + 100);
            });
            return came;
        };
        QAction *next = nullptr;
        for (QAction *a : m_window->findChildren<QAction *>())
            if (a->shortcuts().contains(QKeySequence(Qt::Key_MediaNext)))
                next = a;
        QVERIFY(next);

        // The window's key first, slow to act; the system's report of the
        // same press reaches the window's thread once it is done.
        const auto nextActed = slowToAct(next, &QAction::triggered);
        pressKey(m_window.get(), Qt::Key_MediaNext);
        QVERIFY(*nextActed);   // the window's key itself, not the system's after it
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        m_media->current->press(Command::Next);
        QTRY_COMPARE_WITH_TIMEOUT(file(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTest::qWait(MediaKeys::kTwinMs);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);

        // The system's first, slow to act: Windows sends the play/pause key
        // as Pause while it plays, the window sees Play/Pause, and its key
        // comes as soon as the window's thread is free.
        const auto pauseActed = slowToAct(m_window->mediaKeys(), &MediaKeys::commandRequested);
        m_media->current->press(Command::Pause);
        QCoreApplication::sendPostedEvents(m_window->mediaKeys(), QEvent::MetaCall);
        QVERIFY(*pauseActed);
        QVERIFY(player->isPauseAsked());
        pressKey(m_window.get(), Qt::Key_MediaTogglePlayPause);
        QTRY_VERIFY(player->isPaused());
        QTest::qWait(400);   // a second toggle shows by now
        QVERIFY(player->isPaused());
        QVERIFY(player->isPauseAsked());
        // A later press of the key is a press of its own.
        QTest::qWait(MediaKeys::kTwinMs);
        pressKey(m_window.get(), Qt::Key_MediaTogglePlayPause);
        QTRY_VERIFY(!player->isPaused());
    }

    void systemMediaKeysWithNothingToPlayOpenNoDialog()
    {
        // The window's Space with an empty list asks for files. The same key
        // pressed in another app must not put up a file dialog over it.
        using mediakeys::Command;
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        QTRY_VERIFY(m_media->current);
        m_window->clearPlaylist();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QVERIFY(m_window->playlist()->isEmpty());
        bool dialog = false;
        QTimer closer;
        connect(&closer, &QTimer::timeout, this, [&dialog] {
            if (QWidget *modal = QApplication::activeModalWidget()) {
                dialog = true;
                modal->close();
            }
        });
        closer.start(50);
        m_media->current->press(Command::PlayPause);
        m_media->current->press(Command::Play);
        QTest::qWait(500);
        QVERIFY(!dialog);
        QVERIFY(player->isIdle());
    }

    void systemMediaKeysTellThePanelOfAListChange()
    {
        // The last file plays, and the person adds another (a drop, Add):
        // the system's panel turns its Next on, with no key pressed and no
        // new file started. Paused, so that no tick of the clock brings the
        // news: only the list's change can.
        using mediakeys::Command;
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25 && !player->isPaused(), 10000);
        QTRY_VERIFY(m_media->current);
        const auto shown = [this] { return m_media->shown.isEmpty() ? mediakeys::NowPlaying() : m_media->shown.last(); };
        QTRY_COMPARE(shown().title, QStringLiteral("clip_30s.mp4"));
        QVERIFY(!shown().hasNext);
        m_media->current->press(Command::Pause);
        QTRY_VERIFY(player->isPaused());
        QTRY_VERIFY(!shown().playing);
        QTest::qWait(300);   // the screen let sleep: its news is in too
        const int told = m_media->shown.size();

        // Smaller than the file that plays, so it goes in after it.
        m_window->addFiles({data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_VERIFY(shown().hasNext);
        QVERIFY(m_media->shown.size() > told);
        QCOMPARE(shown().title, QStringLiteral("clip_30s.mp4"));
        QVERIFY(!shown().playing);
        QVERIFY(player->isPaused());

        // And off again when it goes.
        m_window->playlist()->remove({1});
        QTRY_COMPARE(m_window->playlist()->count(), 1);
        QTRY_VERIFY(!shown().hasNext);
        QVERIFY(player->isPaused());
    }

    void hintsNeverStartALineWithADot()
    {
        // The everyday walk: the playlist's hint wrapped as "Drop files or
        // folders here to add · Drag to reorder" over "· Delete removes".
        // A "·" belongs to the end of a line, never its start, at any width
        // the panel or a narrow window gives the text.
        m_window->openFiles({data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 1, 10000);
        auto *listHint = m_window->findChild<QLabel *>(QStringLiteral("PlaylistDropHint"));
        auto *startHint = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(listHint && startHint);
        auto *empty = m_window->findChild<EmptyState *>(QStringLiteral("EmptyState"));
        QVERIFY(empty);
        empty->showWelcome();
        for (QLabel *label : {listHint, startHint}) {
            // A "\n" in a label's plain text is a forced line break.
            QString text = label->text();
            text.replace(QLatin1Char('\n'), QChar::LineSeparator);
            QVERIFY2(text.contains(QChar(0x00B7)), qPrintable(text));
            for (int width = 80; width <= 520; width += 2) {
                // As a word-wrapped QLabel lays out its plain text.
                QTextLayout layout(text, label->font());
                QTextOption option(Qt::AlignCenter);
                option.setWrapMode(QTextOption::WordWrap);
                layout.setTextOption(option);
                layout.beginLayout();
                for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine())
                    line.setLineWidth(width);
                layout.endLayout();
                for (int i = 0; i < layout.lineCount(); ++i) {
                    const QTextLine line = layout.lineAt(i);
                    const QString shown = text.mid(line.textStart(), line.textLength()).trimmed();
                    QVERIFY2(!shown.startsWith(QChar(0x00B7)),
                             qPrintable(QStringLiteral("%1 px: line \"%2\" of \"%3\"").arg(width).arg(shown, text)));
                }
            }
        }
    }

    void rightClickOnARowOffersPlayAndRemove()
    {
        // The first-use walk of 11 December: a right-click on a row, to
        // remove that file, opened the window's menu, which says nothing
        // about the row. A row's own menu plays it or removes it; off the
        // rows the window's menu still opens; the hint says so.
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        const QStringList before = names(m_window->playlist());

        // Right-clicks `row` (-1: below the last row) and returns the menu.
        const auto rightClick = [view](int row) -> QMenu * {
            const QPoint pos = row >= 0 ? view->visualRect(view->model()->index(row, 0)).center()
                                        : QPoint(view->viewport()->width() / 2, view->viewport()->height() - 4);
            QContextMenuEvent event(QContextMenuEvent::Mouse, pos, view->viewport()->mapToGlobal(pos));
            QApplication::sendEvent(view->viewport(), &event);
            QMenu *menu = nullptr;
            QTest::qWaitFor([&menu] { return (menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())); },
                            2000);
            return menu;
        };
        const auto named = [](QMenu *menu, const char *name) -> QAction * {
            for (QAction *a : menu->actions()) {
                if (a->objectName() == QLatin1String(name))
                    return a;
            }
            return nullptr;
        };

        // Remove: that row goes, whichever row was chosen before.
        view->selectionModel()->setCurrentIndex(view->model()->index(0, 0), QItemSelectionModel::ClearAndSelect);
        QMenu *menu = rightClick(2);
        QVERIFY(menu);
        QCOMPARE(menu->objectName(), QStringLiteral("PlaylistRowMenu"));
        QCOMPARE(view->selectedRows(), QList<int>({2}));
        QAction *remove = named(menu, "PlaylistRowRemove");
        QVERIFY(remove);
        QVERIFY2(!remove->shortcut().isEmpty(), "the menu shows the key that does the same");
        remove->trigger();
        menu->close();
        QTRY_COMPARE(names(m_window->playlist()), before.mid(0, 2));

        // Play: that file plays.
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        menu = rightClick(1);
        QVERIFY(menu);
        QAction *play = named(menu, "PlaylistRowPlay");
        QVERIFY(play);
        play->trigger();
        menu->close();
        QTRY_COMPARE(m_window->playlist()->currentIndex(), 1);

        // Below the last row: the window's menu, as before.
        menu = rightClick(-1);
        QVERIFY(menu);
        QVERIFY(menu->objectName() != QStringLiteral("PlaylistRowMenu"));
        QVERIFY(!named(menu, "PlaylistRowRemove"));
        menu->close();

        // The panel's hint names both ways to remove, and double-click.
        auto *hint = m_window->findChild<QLabel *>(QStringLiteral("PlaylistDropHint"));
        QVERIFY(hint);
        QVERIFY2(hint->text().contains(QStringLiteral("Right-click")), qPrintable(hint->text()));
        QVERIFY2(hint->text().contains(QStringLiteral("Double-click")), qPrintable(hint->text()));
    }

    void rowMenuActsOnTheClickedFileWhenTheListChanges()
    {
        // The check of #252: the row menu kept plain row numbers, and the
        // list can change while the menu is open (a big folder's later batch
        // sorts in, biggest first). Remove then took out the playing file,
        // not the one clicked. The menu acts on the file clicked, wherever
        // it has moved, and on nothing once that file is gone.
        // Sizes: seek_longgop > clip_30s > chirp_30s > clip_160x90.
        m_window->setBiggestFirst(true);
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_30s.mp4", "clip_160x90.mp4"}));
        QTRY_COMPARE(m_window->playlist()->currentIndex(), 0);

        // Remove, after a bigger file sorted in above the clicked one.
        QMenu *menu = rightClickRow(view, 1);   // clip_160x90
        QVERIFY(menu);
        m_window->addFiles({data("seek_longgop.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 10000);
        QCOMPARE(names(m_window->playlist()),
                 QStringList({"clip_30s.mp4", "seek_longgop.mp4", "clip_160x90.mp4"}));
        QVERIFY(menu->isVisible());
        menuAction(menu, "PlaylistRowRemove")->trigger();
        menu->close();
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"clip_30s.mp4", "seek_longgop.mp4"}));

        // Play, after a file sorted in above the clicked one.
        m_window->addFiles({data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 10000);
        const int playing = m_window->playlist()->currentIndex();
        menu = rightClickRow(view, 2);   // clip_160x90
        QVERIFY(menu);
        m_window->addFiles({data("chirp_30s.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 4, 10000);
        QCOMPARE(names(m_window->playlist()),
                 QStringList({"clip_30s.mp4", "seek_longgop.mp4", "chirp_30s.mp4", "clip_160x90.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), playing);
        menuAction(menu, "PlaylistRowPlay")->trigger();
        menu->close();
        QTRY_COMPARE(m_window->playlist()->currentIndex(), 3);

        // The clicked file is gone before the menu is used: it does nothing.
        menu = rightClickRow(view, 2);   // chirp_30s
        QVERIFY(menu);
        m_window->playlist()->remove({2});
        const QStringList left = names(m_window->playlist());
        QCOMPARE(left, QStringList({"clip_30s.mp4", "seek_longgop.mp4", "clip_160x90.mp4"}));
        const int current = m_window->playlist()->currentIndex();
        menuAction(menu, "PlaylistRowRemove")->trigger();
        menuAction(menu, "PlaylistRowPlay")->trigger();
        menu->close();
        QTest::qWait(200);
        QCOMPARE(names(m_window->playlist()), left);
        QCOMPARE(m_window->playlist()->currentIndex(), current);
    }

    void rowMenuRemoveSparesTheOthersOnceTheClickedFileIsGone()
    {
        // The check of #252 found this guard with no test: two files chosen,
        // the menu opened on one of them, and that one leaves the list while
        // the menu is open. The menu was about it, so Remove does nothing;
        // without the guard it would take out the other chosen file, which
        // is still in the list.
        m_window->openFiles({data("clip_30s.mp4"), data("chirp_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 3, 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        const QStringList all = names(m_window->playlist());
        const QString kept = all.at(0);
        const QString clickedName = all.at(2);

        // The first and the last chosen; the menu opens on the last, which
        // keeps both chosen and offers to remove the two.
        view->selectionModel()->select(view->model()->index(0, 0),
                                       QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        view->selectionModel()->select(view->model()->index(2, 0),
                                       QItemSelectionModel::Select | QItemSelectionModel::Rows);
        QMenu *menu = rightClickRow(view, 2);
        QVERIFY(menu);
        QAction *remove = menuAction(menu, "PlaylistRowRemove");
        QVERIFY(remove);
        QCOMPARE(remove->text(), QStringLiteral("Remove 2 Files from Playlist"));

        // The clicked file goes while the menu is open; the other chosen one stays.
        m_window->playlist()->remove({2});
        QCOMPARE(names(m_window->playlist()), QStringList({kept, all.at(1)}));
        QVERIFY(!names(m_window->playlist()).contains(clickedName));
        remove->trigger();
        menu->close();
        QTest::qWait(200);
        QCOMPARE(names(m_window->playlist()), QStringList({kept, all.at(1)}));
    }

    void keyboardShortcutsListEveryKey()
    {
        // The first-use walk of 11 December pressed Up for louder and got the
        // next file: the keys were listed nowhere but a Mac's menu bar. The
        // right-click menu has Keyboard Shortcuts (F1, Cmd+? on a Mac), a
        // list made from the window's own commands: every key of every
        // command is in it.
        QAction *keys = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->text().remove(QLatin1Char('&')) == QStringLiteral("Keyboard Shortcuts"))
                keys = a;
        }
        QVERIFY2(keys, "a Keyboard Shortcuts command");
        QCOMPARE(keys->shortcut(), QKeySequence(QKeySequence::HelpContents));

        // In the right-click menu.
        const QPoint pos(m_window->width() / 2, m_window->height() / 3);
        QContextMenuEvent event(QContextMenuEvent::Mouse, pos, m_window->mapToGlobal(pos));
        QApplication::sendEvent(m_window.get(), &event);
        QMenu *menu = nullptr;
        QVERIFY(QTest::qWaitFor([&menu] { return (menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())); },
                                2000));
        QVERIFY(menu->actions().contains(keys));
        menu->close();

        // Its key opens the list.
        const auto box = [this]() -> QDialog * {
            const auto boxes = m_window->findChildren<QDialog *>(QStringLiteral("KeyboardShortcuts"));
            return boxes.size() == 1 && boxes.first()->isVisible() ? boxes.first() : nullptr;
        };
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QTest::keySequence(m_window.get(), QKeySequence(QKeySequence::HelpContents));
        QTRY_VERIFY(box());
        QDialog *list = box();
        // Not modal: the player still takes clicks and keys.
        QVERIFY(!list->isModal());
        const QString text = keysListText(list);
        int listed = 0;
        for (const QAction *a : m_window->actions()) {
            for (const QKeySequence &key : a->shortcuts()) {
                const int code = key[0].key();
                if (code == Qt::Key_MediaPlay || code == Qt::Key_MediaPause || code == Qt::Key_MediaPrevious
                    || code == Qt::Key_MediaNext || code == Qt::Key_MediaTogglePlayPause)
                    continue;   // a keyboard's own media keys, as the list leaves them out
                const QString shown = key.toString(QKeySequence::NativeText).toHtmlEscaped();
                QVERIFY2(text.contains(shown), qPrintable(a->text() + QStringLiteral(": ") + shown));
                ++listed;
            }
        }
        QVERIFY(listed >= 20);
        // Up and B are both "previous", but not the same: the list tells.
        QVERIFY(text.contains(QStringLiteral("Previous file")));
        QVERIFY(text.contains(QStringLiteral("Back to the start, or the previous file")));
        QVERIFY(text.contains(QStringLiteral("Mouse wheel")));
        // The playlist's own keys too (the check of #252 found them left
        // out): every key of its table, and by name the ones it acts on.
        QVERIFY(text.contains(QStringLiteral("In the playlist")));
        for (const PlaylistView::KeyHelp &help : PlaylistView::keyHelp()) {
            QVERIFY2(text.contains(help.what.toHtmlEscaped()), qPrintable(help.what));
            QVERIFY(!help.keys.isEmpty());
            for (const QKeySequence &key : help.keys) {
                const QString shown = key.toString(QKeySequence::NativeText).toHtmlEscaped();
                QVERIFY2(text.contains(shown), qPrintable(help.what + QStringLiteral(": ") + shown));
            }
        }
        for (const QKeySequence &key : {QKeySequence(Qt::Key_Delete), QKeySequence(Qt::Key_Backspace),
                                        QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter),
                                        QKeySequence(Qt::ALT | Qt::Key_Up), QKeySequence(Qt::ALT | Qt::Key_Down)}) {
            const QString shown = key.toString(QKeySequence::NativeText).toHtmlEscaped();
            QVERIFY2(text.contains(shown), qPrintable(shown));
        }

        // Asked again: the same list, not a second one.
        keys->trigger();
        QApplication::processEvents();
        QCOMPARE(m_window->findChildren<QDialog *>(QStringLiteral("KeyboardShortcuts")).size(), 1);
        list->close();
    }

    void keyboardShortcutsListFitsTheScreen()
    {
        // The check of #252: the list was 625x781 px, taller than a
        // 1366x768 laptop screen at 125 % (614 logical px), so its Close
        // button fell off the bottom. It fits the screen it opens on now,
        // all of it in view and Close in reach; ctest runs this at 1366x768
        // and 125 %, and at 1920x1080 and 100 %, under a window manager.
        // The player in the screen's top left corner, where the list,
        // centred over it, would start furthest out.
        const QRect room = m_window->screen()->availableGeometry();
        m_window->move(room.topLeft());
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QTest::keySequence(m_window.get(), QKeySequence(QKeySequence::HelpContents));
        QDialog *list = nullptr;
        QTRY_VERIFY((list = m_window->findChild<QDialog *>(QStringLiteral("KeyboardShortcuts")))
                    && list->isVisible());
        QVERIFY(QTest::qWaitForWindowExposed(list));
        QTest::qWait(300);   // the window manager places and frames it
        const QRect frame = list->frameGeometry();
        qInfo() << "screen" << m_window->screen()->geometry() << "room" << room << "list" << frame
                << "columns" << list->findChildren<QLabel *>(QStringLiteral("KeyboardShortcutsColumn")).size();
        QVERIFY2(room.contains(frame), "the whole list on the screen");

        // Close in reach, on the screen, and Return or Esc close the list.
        auto *buttons = list->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        QPushButton *close = buttons->button(QDialogButtonBox::Close);
        QVERIFY(close && close->isVisible());
        const QRect closeRect(close->mapToGlobal(QPoint(0, 0)), close->size());
        QVERIFY2(room.contains(closeRect), "Close on the screen");

        // Every row in view, nothing scrolled away, on these screens.
        auto *scroll = list->findChild<QScrollArea *>(QStringLiteral("KeyboardShortcutsScroll"));
        QVERIFY(scroll);
        QCOMPARE(scroll->verticalScrollBar()->maximum(), 0);
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        for (QLabel *column : list->findChildren<QLabel *>(QStringLiteral("KeyboardShortcutsColumn"))) {
            const QRect shown(column->mapTo(scroll->viewport(), QPoint(0, 0)), column->sizeHint());
            QVERIFY2(scroll->viewport()->rect().contains(shown), "a column cut off");
        }
        // And the playlist's heading starts a column or sits under others,
        // never last in one, away from its rows.
        for (QLabel *column : list->findChildren<QLabel *>(QStringLiteral("KeyboardShortcutsColumn")))
            QVERIFY(!column->text().endsWith(QStringLiteral("<b>In the playlist</b></td></tr></table>")));

        // In front with the keyboard, so Return reaches it, not the player's
        // Fullscreen behind it.
        QVERIFY(QTest::qWaitForWindowActive(list));
        QTest::keyClick(close, Qt::Key_Return);
        QVERIFY(!m_window->isFullScreen());
        QTRY_VERIFY(!m_window->findChild<QDialog *>(QStringLiteral("KeyboardShortcuts")));
    }

    void keyboardShortcutsListTakesTheKeys()
    {
        // The list opens in front of the player and takes the keyboard, so
        // Return, keypad Enter and Esc close it, and never reach the player
        // behind it, where Return and Enter are Fullscreen. A window manager
        // gives a new window the keyboard by itself; without one (the check
        // of #256: a bare X display) only the list's own raise and activate
        // do, and with them left out Return went to the player while every
        // test passed. So keys are pressed here as a keyboard's are, at the
        // window that the system gives the keyboard (not straight at Close),
        // and ctest runs this with a window manager and without (tst_window's
        // own shares and tst_window_keys_1366x768_1.25x_no_wm have none).
        //
        // A list left open behind the player comes to the front when asked
        // for again, by the system's stacking order, not only Qt's word: on
        // a Mac only raise() brings a window forward (activateWindow() there
        // makes it take the keys wherever it stands), and a click on the
        // player can put the player in front of the list. A bare X display
        // is like a Mac here: nothing but raise() restacks the list, so the
        // order is read from the X server (with openbox, which keeps a
        // dialog in front of its window, it holds anyway). So too a list
        // that was minimized.

        // Which window has the keyboard, by Qt and by the system (on Linux
        // the X server's input focus); empty if `window` has it by both.
        const auto keyboardNotOn = [](QWidget *window) -> QString {
            const auto name = [](const QObject *o) {
                return o ? (o->objectName().isEmpty() ? QString::fromLatin1(o->metaObject()->className())
                                                      : o->objectName())
                         : QStringLiteral("none");
            };
            QStringList seen;
            if (QApplication::activeWindow() != window)
                seen << QStringLiteral("Qt's active window: ") + name(QApplication::activeWindow());
            if (QGuiApplication::focusWindow() != window->windowHandle())
                seen << QStringLiteral("Qt's focus window: ") + name(QGuiApplication::focusWindow());
            QString where;
            if (systemKeyboardWindow(&where) != window->windowHandle())
                seen << where;
            return seen.join(QStringLiteral(", "));
        };
        const auto waitForKeyboardOn = [&](QWidget *window) {
            QTest::qWaitFor([&] { return keyboardNotOn(window).isEmpty(); }, 3000);
            return keyboardNotOn(window);
        };
        // The player in front with the keyboard, as a click on it does:
        // on top too, as on a Mac. (Asked of its QWindow:
        // QWidget::activateWindow() does nothing while the list, its own
        // dialog, has the keyboard.)
        const auto playerInFront = [&] {
            activateAsAClickDoes(m_window.get());
            m_window->windowHandle()->raise();
            return waitForKeyboardOn(m_window.get());
        };
        // The list in front of the player by the system's stacking order,
        // where the test can read it; empty if so.
        const auto listNotInFront = [this](QWidget *list) -> QString {
            QString seen;
            const bool inFront =
                QTest::qWaitFor([&] { return stackedInFront(list, m_window.get(), &seen).value_or(true); }, 3000);
            return inFront ? QString() : seen;
        };
        // F1 (Cmd+? on a Mac): on Linux pressed as the keyboard does too.
        const auto pressF1 = [this] {
            QString where;
            if (QKeySequence(QKeySequence::HelpContents) != QKeySequence(Qt::Key_F1)
                || !pressAsTheKeyboardDoes(Qt::Key_F1, &where))
                QTest::keySequence(m_window.get(), QKeySequence(QKeySequence::HelpContents));
        };
        const auto lists = [this] { return m_window->findChildren<QDialog *>(QStringLiteral("KeyboardShortcuts")); };

        QString notOn = playerInFront();
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("the player has no keyboard to start with: ") + notOn));

        // F1: the list is the active window, with the keyboard on Close.
        pressF1();
        QTRY_COMPARE(lists().size(), 1);
        QPointer<QDialog> list = lists().first();
        QVERIFY(QTest::qWaitForWindowExposed(list));
        auto *buttons = list->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        QPushButton *close = buttons->button(QDialogButtonBox::Close);
        QVERIFY(close);
        notOn = waitForKeyboardOn(list);
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("the list didn't take the keyboard: ") + notOn));
        QCOMPARE(QApplication::focusWidget(), close);
        notOn = listNotInFront(list);
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("the list opened behind the player: ") + notOn));

        // Return, as the keyboard sends it: the list closes, the player
        // stays as it was.
        QString where;
        QVERIFY2(pressAsTheKeyboardDoes(Qt::Key_Return, &where), qPrintable(where));
        qInfo("Return went to %s", qPrintable(where));
        QTRY_VERIFY2(!list, "Return left the list open");
        QVERIFY2(!m_window->isFullScreen(), "Return reached the player behind the list");

        // Open again, then the player back in front, the list left open
        // behind it: F1 brings the same list to the front, with the
        // keyboard, and keypad Enter closes it. (With no window manager
        // nothing gives the player the keyboard back once the list is gone:
        // the test does, as a click would.)
        notOn = playerInFront();
        QVERIFY2(notOn.isEmpty(), qPrintable(notOn));
        pressF1();
        QTRY_COMPARE(lists().size(), 1);
        list = lists().first();
        notOn = waitForKeyboardOn(list);
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("the list didn't take the keyboard: ") + notOn));
        notOn = playerInFront();
        QVERIFY2(notOn.isEmpty(), qPrintable(notOn));
        QVERIFY(list && list->isVisible());
        // With no window manager the click's raise put the player in front:
        // the list is hidden behind it now, so the check below means
        // something.
        QString seen;
        const std::optional<bool> listOnTop = stackedInFront(list, m_window.get(), &seen);
        qInfo("Before F1 again: %s", qPrintable(seen));
        if (listOnTop && !windowManagerRuns())
            QVERIFY2(!*listOnTop, qPrintable(QStringLiteral("the player didn't come in front of the list: ") + seen));
        pressF1();
        notOn = waitForKeyboardOn(list);
        QVERIFY2(notOn.isEmpty(),
                 qPrintable(QStringLiteral("F1 left the open list behind the player: ") + notOn));
        notOn = listNotInFront(list);
        QVERIFY2(notOn.isEmpty(),
                 qPrintable(QStringLiteral("F1 gave the list the keys but left it behind the player: ") + notOn));
        QCOMPARE(lists().size(), 1);
        QVERIFY2(pressAsTheKeyboardDoes(Qt::Key_Enter, &where), qPrintable(where));
        qInfo("keypad Enter went to %s", qPrintable(where));
        QTRY_VERIFY2(!list, "keypad Enter left the list open");
        QVERIFY2(!m_window->isFullScreen(), "keypad Enter reached the player behind the list");

        // Minimized (in the Dock or taskbar), then asked for again: the
        // same list comes back, in front, with the keyboard; Esc closes it.
        notOn = playerInFront();
        QVERIFY2(notOn.isEmpty(), qPrintable(notOn));
        pressF1();
        QTRY_COMPARE(lists().size(), 1);
        list = lists().first();
        notOn = waitForKeyboardOn(list);
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("the list didn't take the keyboard: ") + notOn));
        list->showMinimized();
        QTRY_VERIFY(list->isMinimized());
        // openbox minimizes the player with its dialog: back it comes, as
        // from its taskbar button (and the list with it there; without a
        // window manager, as on a Mac or Windows, the list stays minimized).
        if (windowManagerRuns() && QTest::qWaitFor([this] { return m_window->isMinimized(); }, 1000)) {
            qInfo("The window manager minimized the player with the list");
            m_window->showNormal();
            QTRY_VERIFY(!m_window->isMinimized());
        }
        notOn = playerInFront();
        QVERIFY2(notOn.isEmpty(), qPrintable(notOn));
        pressF1();
        QTRY_VERIFY2(list && !list->isMinimized(), "F1 left the list minimized");
        QVERIFY(list->isVisible());
        notOn = waitForKeyboardOn(list);
        QVERIFY2(notOn.isEmpty(),
                 qPrintable(QStringLiteral("F1 didn't give the minimized list the keyboard: ") + notOn));
        notOn = listNotInFront(list);
        QVERIFY2(notOn.isEmpty(), qPrintable(QStringLiteral("F1 left the minimized list behind the player: ") + notOn));
        QCOMPARE(lists().size(), 1);
        QVERIFY2(pressAsTheKeyboardDoes(Qt::Key_Escape, &where), qPrintable(where));
        QTRY_VERIFY2(!list, "Esc left the list open");
        QVERIFY2(!m_window->isFullScreen(), "Esc reached the player behind the list");
    }

    void unplayableFileIsMarkedInThePlaylist()
    {
        // Random bytes named .mp4: the player says it can't play it and goes
        // on; in the list it stays, dimmed with a warning mark, and its
        // tooltip says why.
        const QString broken = m_dir.path() + QStringLiteral("/broken.mp4");
        {
            QFile file(broken);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(4096, '\x5a'));
        }
        m_window->openFiles({broken, data("clip_160x90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("2 of 2 · clip_160x90.mp4"), 10000);
        Playlist *list = m_window->playlist();
        QCOMPARE(list->count(), 2);
        QVERIFY(!list->failureOf(broken).isEmpty());
        const QString tip = list->data(list->index(0), Qt::ToolTipRole).toString();
        QVERIFY2(tip.contains(QStringLiteral("Can't play: ")), qPrintable(tip));
        QVERIFY(list->data(list->index(0), Qt::ForegroundRole).value<QColor>().isValid());
        QVERIFY(!list->data(list->index(0), Qt::DecorationRole).value<QIcon>().isNull());
        // The file that plays is not marked.
        QVERIFY(list->failureOf(data("clip_160x90.mp4")).isEmpty());
        QCOMPARE(list->data(list->index(1), Qt::ToolTipRole).toString(),
                 QDir::toNativeSeparators(data("clip_160x90.mp4")));
        // Once it plays (here: mended in place), the mark goes.
        QVERIFY(QFile::remove(broken));
        QVERIFY(QFile::copy(data("clip_160x90.mp4"), broken));
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(list->failureOf(broken).isEmpty(), 10000);
        QVERIFY(!list->data(list->index(0), Qt::ToolTipRole).toString().contains(QStringLiteral("Can't play")));
        if (qEnvironmentVariableIsSet("VP_SHOT_DIR")) {
            m_window->setPlaylistVisible(true);
            QTest::qWait(400);
            m_window->grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/unplayable-marked.png");
        }
    }

    // A link in a playlist of a kind the player doesn't open stays in the
    // list, marked with the reason, and the list goes on to the next.
    void aLinkThatIsNotOpenedIsMarkedAndTheListGoesOn()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString link = QStringLiteral("av://lavfi:testsrc");
        const QString list = dir.filePath(QStringLiteral("films.m3u"));
        {
            QFile file(list);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("#EXTM3U\n" + link.toUtf8() + "\n" + data("clip_160x90.mp4").toUtf8() + "\n");
        }
        m_window->openFiles({list});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("2 of 2 · clip_160x90.mp4"), 10000);
        Playlist *files = m_window->playlist();
        QCOMPARE(files->files(), QStringList({link, data("clip_160x90.mp4")}));
        QVERIFY2(files->failureOf(link).contains(QStringLiteral("links of this kind")), qPrintable(files->failureOf(link)));
        QVERIFY(files->failureOf(data("clip_160x90.mp4")).isEmpty());
    }

    // An unfinished download can be zeros where its pictures should be, its
    // index whole. As the only file or a list's last, kept open at its end,
    // it stood there as "Audio", and nothing said that it can't be played.
    void aFilmOfZerosAtTheListsEndSaysItCantPlay()
    {
        QTemporaryDir dir;
        // A film, all zeros from its pictures' start ("mdat") on, and
        // `slower` times as long as it was.
        const auto zeros = [&dir](const char *film, const char *name, quint32 slower = 1) {
            QFile from(data(film));
            QFile to(dir.filePath(QLatin1String(name)));
            if (!from.open(QIODevice::ReadOnly) || !to.open(QIODevice::WriteOnly))
                return QString();
            QByteArray bytes = from.readAll();
            for (const char *header : {"mvhd", "mdhd"}) {
                char *perSecond = bytes.data() + bytes.indexOf(header) + 16;
                qToBigEndian(qFromBigEndian<quint32>(perSecond) / slower, perSecond);
            }
            const qsizetype pictures = bytes.indexOf("mdat") + 4;
            bytes.replace(pictures, bytes.size() - pictures, QByteArray(bytes.size() - pictures, '\0'));
            return to.write(bytes) == bytes.size() ? to.fileName() : QString();
        };
        const QString alone = zeros("clip_160x90.mp4", "zeros alone.mp4");
        const QString last = zeros("clip_160x90.mp4", "zeros last.mp4");
        const QString skipped = zeros("clip_30s.mp4", "zeros skipped.mp4", 4);
        QVERIFY(!alone.isEmpty() && !last.isEmpty() && !skipped.isEmpty());
        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        QVERIFY(title);
        player->setMpvProperty(QStringLiteral("speed"), 100.0);   // the good ones' ends come soon

        m_window->openFiles({alone});
        QTRY_VERIFY_WITH_TIMEOUT(!list->failureOf(alone).isEmpty(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(title->text(), QStringLiteral("Can't play zeros alone.mp4"), 5000);
        const QString said = m_window->controls()->message();
        QVERIFY2(said.startsWith(QStringLiteral("Can't play zeros alone.mp4: ")), qPrintable(said));
        QVERIFY2(!player->isPauseAsked(), "mpv's pause at the end it held stands as the person's");

        m_window->openFiles({data("clip_160x90.mp4"), last});
        QTRY_VERIFY_WITH_TIMEOUT(!list->failureOf(last).isEmpty(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QCOMPARE(list->count(), 2);
        QVERIFY(list->failureOf(data("clip_160x90.mp4")).isEmpty());

        // Skipped on in, as a big one is while it is still being read. And
        // paused by the person as it opened: that Pause stays.
        const auto skip = connect(player, &MpvPlayer::fileLoaded, this, [player] { player->seek(10); });
        m_window->openFiles({skipped});
        QTRY_VERIFY_WITH_TIMEOUT(!list->failureOf(skipped).isEmpty(), 10000);
        disconnect(skip);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        m_window->openFiles({alone});
        player->pause();
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 10000);
        QVERIFY(player->isPauseAsked());
        failed.clear();

        // A song, one with a cover, and a film stay at their end, as ever,
        // also after one that was let go of there.
        QSignalSpy ended(player, &MpvPlayer::endOfFile);
        const auto lookAnswered = [&] {
            // The player's look at what was decoded is answered before this:
            // two reads, one after the other, then mpv's end of the file.
            for (int round = 0; round < 3; ++round) {
                bool answered = false;
                player->readMpvProperty(QStringLiteral("pause"), this, [&answered](const QVariant &) { answered = true; });
                if (!QTest::qWaitFor([&answered] { return answered; }, 5000))
                    return false;
            }
            return true;
        };
        for (const char *good : {"tone.m4a", "tone_cover.m4a", "clip_160x90.mp4"}) {
            m_window->openFiles({data(good)});
            QTRY_VERIFY2_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), data(good)) && player->playedToEnd(), good,
                                      10000);
            ended.clear();
            QVERIFY(lookAnswered());
            QVERIFY2(player->playedToEnd() && ended.isEmpty() && failed.isEmpty(), good);
        }
    }

    // mpv takes a song's cover for a picture played, so a song with one whose
    // sound can't be decoded ended as if played to its end: the next in the
    // list started with no word of why, and alone it was called a song whose
    // disk doesn't answer.
    void aSongWithACoverWhoseSoundCantBeDecodedSaysSo()
    {
        QTemporaryDir dir;
        // A copy of a good song, with zeros for its sound.
        const auto broken = [&dir](const char *song, const auto &soundIn) {
            QFile good(data(song));
            if (!good.open(QIODevice::ReadOnly))
                return QString();
            QByteArray bytes = good.readAll();
            const auto [at, size] = soundIn(bytes);   // may change them
            bytes.replace(at, size, QByteArray(size, '\0'));
            const QString path = dir.filePath(QLatin1String("broken_") + QLatin1String(song));
            QFile to(path);
            return to.open(QIODevice::WriteOnly) && to.write(bytes) == bytes.size() ? path : QString();
        };
        const QString inAList = broken("tone_cover.m4a", [](QByteArray &bytes) {
            const qsizetype box = bytes.indexOf("mdat");
            return std::pair(box + 4, qsizetype(qFromBigEndian<quint32>(bytes.constData() + box - 4)) - 8);
        });
        // One of a minute or more that mpv finds no sound in at all: to the
        // player that looks like a disk that stopped (ReadStops.h).
        const QString alone = broken("tone_cover.flac", [](QByteArray &bytes) {
            bytes[23] = '\x40';   // STREAMINFO's number of samples
            qsizetype at = 4;
            for (bool last = false; !last;) {   // past its STREAMINFO, cover and tags
                const quint32 block = qFromBigEndian<quint32>(bytes.constData() + at);
                last = block >> 31;
                at += 4 + (block & 0xffffff);
            }
            return std::pair(at, bytes.size() - at);
        });
        QVERIFY(!inAList.isEmpty() && !alone.isEmpty());

        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QSignalSpy stopped(ReadStops::of(player), &ReadStops::stopped);
        // Alone, as a double-clicked file: opened ahead, paused, and at its
        // end before it is shown; and kept open there, as a list's last.
        QVERIFY(player->preload(alone));
        QTRY_VERIFY_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("eof-reached")).toBool(), 5000);
        m_window->openFiles({alone});
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QVERIFY2(stopped.isEmpty(), "its disk was said to have stopped");

        // In a list, the next one plays. (So fast that mpv may never say
        // that a good song's time moved.)
        list->clear();
        failed.clear();
        player->setMpvProperty(QStringLiteral("speed"), 100.0);
        list->insert(0, {inAList, data("tone_cover.m4a"), data("tone_cover.mp3")});
        m_window->playRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), data("tone_cover.mp3")) && player->playedToEnd(),
                                 10000);
        QCOMPARE(failed.size(), 1);
        QVERIFY(!list->failureOf(inAList).isEmpty());
        const QString said = m_window->controls()->message();
        QVERIFY2(said.startsWith(QStringLiteral("Can't play broken_tone_cover.m4a: ")), qPrintable(said));
    }

    // The other side of that look: a good film stays, though a skip into its
    // last minute, sent as it opened, had mpv meet its end with nothing
    // decoded. FFmpeg can find a place in a recording after its last
    // keyframe, from which nothing decodes, until mpv goes back for the last
    // picture by itself. On a slow disk, or a busy computer, the skip runs
    // before the film's first picture; here mpv starts it past that keyframe,
    // so there is none. (cache: as reviewPausedJumpIntoTheLastSecondKeepsThePause.)
    void aSkipNearTheEndAsAGoodFilmOpensKeepsIt()
    {
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));
        player->setMpvProperty(QStringLiteral("start"), QStringLiteral("24.9"));
        const QString recording = data("seek_gop10s.ts");
        const auto skip = connect(player, &MpvPlayer::fileLoaded, this, [player] { player->seek(24.9); });
        for (int round = 0; round < 5; ++round) {
            QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
            m_window->openFiles({recording});
            QTRY_COMPARE_WITH_TIMEOUT(loaded.size(), 1, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(player->isIdle() || !player->isSeeking(), 10000);
            QTest::qWait(150);   // for mpv to end it, if it was let go of
            const QString why = m_window->playlist()->failureOf(recording);
            QVERIFY2(why.isEmpty(), qPrintable(why));
            QVERIFY2(!player->isIdle(), "the film was taken away at its end");
        }
        disconnect(skip);
    }

    void failedLastFileKeepsTheListOnScreen()
    {
        // The everyday walk: the last file of a list of seven couldn't be
        // played, and the window went back to "Drop videos or a folder
        // here" as if the list were gone. Now it says which file and why,
        // and what Space does, for as long as the list has files.
        const auto brokenFile = [this](const char *name) {
            const QString path = m_dir.path() + QLatin1Char('/') + QLatin1String(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray(4096, '\x5a')) != 4096)
                return QString();
            return path;
        };
        const QString lastBroken = brokenFile("last broken.mp4");
        const QString otherBroken = brokenFile("other broken.mp4");
        QVERIFY(!lastBroken.isEmpty() && !otherBroken.isEmpty());
        MpvPlayer *player = m_window->player();
        auto *empty = m_window->findChild<EmptyState *>(QStringLiteral("EmptyState"));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        auto *text = m_window->findChild<QLabel *>(QStringLiteral("EmptyHintText"));
        QVERIFY(empty && title && text);
        const auto openButtonsShown = [empty] {
            const auto buttons = empty->findChildren<QPushButton *>(QStringLiteral("EmptyOpenButton"));
            return buttons.size() == 2 && buttons.at(0)->isVisible() && buttons.at(1)->isVisible();
        };
        const QString again = QStringLiteral("Space plays the playlist from the start");
        const QString why = QStringLiteral("It is not a video or audio file, or it is damaged or incomplete");
        // Says so, and still says so once mpv's last news is in.
        const auto checkStopped = [&](const QString &heading, const QString &lines) {
            QTRY_VERIFY_WITH_TIMEOUT(player->isIdle() && empty->isVisible() && title->text() == heading, 10000);
            QTest::qWait(400);
            QVERIFY2(empty->isVisible(), qPrintable(heading));
            QCOMPARE(title->text(), heading);
            QCOMPARE(text->text(), lines);
        };
        // A failed check in the lambda ends the test here, not only the lambda.
#define showsStopped(heading, lines) \
    do { \
        checkStopped(heading, lines); \
        if (QTest::currentTestFailed()) \
            return; \
    } while (false)

        setSpeed(player, 4);
        m_window->openFiles({data("clip_160x90.mp4"), lastBroken});
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);
        QVERIFY(!openButtonsShown());
        QCOMPARE(m_window->playlist()->count(), 2);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QVERIFY(!m_window->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());

        // Space plays the list from the start, and it ends the same way.
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 10000);
        QCOMPARE(QFileInfo(loaded.first().first().toString()).fileName(), QStringLiteral("clip_160x90.mp4"));
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);

        // Previous plays the file before it.
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);

        // Cleared, it is the start screen; Undo brings the list back, and
        // with it what happened.
        emit m_window->playlistPanel()->clearRequested();
        QTRY_COMPARE_WITH_TIMEOUT(title->text(), QStringLiteral("Drop videos or a folder here"), 5000);
        QVERIFY(openButtonsShown());
        m_window->undoClear();
        QCOMPARE(m_window->playlist()->count(), 2);
        // Undo puts the files back before it picks their row, so the screen
        // waits for the whole change: never "2 files in the playlist" on the
        // way, and the failed file's name at the next turn of the event loop,
        // long before mpv has anything to say. Counted in turns, not ms.
        QVERIFY2(title->text() != QStringLiteral("2 files in the playlist"), "the list's count before its row");
        for (int turn = 0; turn < 5 && title->text() != QStringLiteral("Can't play last broken.mp4"); ++turn) {
            QCoreApplication::processEvents();
            QVERIFY2(title->text() != QStringLiteral("2 files in the playlist"), "the list's count before its row");
        }
        QCOMPARE(title->text(), QStringLiteral("Can't play last broken.mp4"));
        QVERIFY(empty->isVisible());
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);

        // The failed row deleted: the list is still there.
        m_window->playlist()->remove({1});
        showsStopped(QStringLiteral("1 file in the playlist"), QStringLiteral("Space tries it again"));
        QVERIFY(openButtonsShown());
        // And once the last row goes, the start screen.
        m_window->playlist()->remove({0});
        QTRY_COMPARE_WITH_TIMEOUT(title->text(), QStringLiteral("Drop videos or a folder here"), 5000);
        QVERIFY(empty->isVisible());

        // Every file failed.
        m_window->openFiles({otherBroken, lastBroken});
        showsStopped(QStringLiteral("Can't play any file in the playlist"),
                     QStringLiteral("last broken.mp4: it is not a video or audio file, or it is damaged or incomplete\n")
                         + again);

        // A file alone that fails: the Open buttons stay, as Open is the
        // likely next step.
        m_window->openFiles({lastBroken});
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QStringLiteral("\nSpace tries it again"));
        QVERIFY(openButtonsShown());

        // A drop after a failed last file plays at once.
        loaded.clear();
        m_window->openFiles({data("clip_160x90.mp4"), lastBroken});
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 10000);   // not the screen of the list before
        showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);
        drop(m_window.get(), {data("rotated_90.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("rotated_90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        if (m_hasVideo)
            QTRY_VERIFY_WITH_TIMEOUT(!empty->isVisible(), 5000);

        if (qEnvironmentVariableIsSet("VP_SHOT_DIR")) {
            loaded.clear();
            m_window->openFiles({data("clip_160x90.mp4"), lastBroken});
            QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty(), 10000);
            showsStopped(QStringLiteral("Can't play last broken.mp4"), why + QLatin1Char('\n') + again);
            m_window->grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/failed-last-file.png");
        }
#undef showsStopped
    }

    void newFileShowsItsNameInFullscreen()
    {
        const QuickerMessages quicker;
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->videoSize().isValid(), 10000);
        m_window->toggleFullscreen();
        QTRY_VERIFY(m_window->isFullScreen());
        // The pointer on the picture, where it lets them go (a test before
        // may have left it on the controls, at the screen's foot here).
        QCursor::setPos(m_window->mapToGlobal(QPoint(m_window->width() / 2, m_window->height() / 3)));
        // The controls fade while it plays...
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 6000);
        // ...and come back with the name when the next file starts.
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controlsShown(), 5000);
        QCOMPARE(m_window->controls()->nowPlaying(), QStringLiteral("2 of 2 · clip_160x90.mp4"));
        m_window->leaveFullscreen();
        QTRY_VERIFY(!m_window->isFullScreen());
    }

    void volumeMessageGoesAway()
    {
        const QuickerMessages quicker;
        m_window->setVolumeLevel(40);
        m_window->changeVolume(5);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 45 %"));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controls()->message().isEmpty(), 2500);
        m_window->toggleMute();
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Muted"));
        m_window->toggleMute();
        m_window->setVolumeLevel(100);
    }

    // Playback that has caught up with a file still being written waits
    // there for more (MpvPlayer::isWaitingForDownload(): tst_player
    // downloadWaitsAtItsEdgeAndPlaysOnAsItComes), its picture and time standing
    // still: the bar says so for as long as it waits, also once a briefer
    // message over it (the volume) has gone, and no more once it plays on,
    // also where that briefer one still shows.
    void waitingForADownloadIsSaid()
    {
        const QuickerMessages quicker;
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        const QString waiting = QStringLiteral("Waiting for more of clip_30s.mp4 to download");
        emit player->waitingForDownloadChanged(true);
        QCOMPARE(m_window->controls()->message(), waiting);
        // Longer than any message shows (6 s, a quarter of it here).
        QTest::qWait(2500);
        QCOMPARE(m_window->controls()->message(), waiting);
        m_window->changeVolume(-5);
        QVERIFY(m_window->controls()->message().startsWith(QStringLiteral("Volume")));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->message(), waiting, 2500);
        emit player->waitingForDownloadChanged(false);
        QCOMPARE(m_window->controls()->message(), QString());
        // Again, and it plays on while the volume shows: that goes as it
        // would, and the note doesn't come back after it.
        emit player->waitingForDownloadChanged(true);
        QCOMPARE(m_window->controls()->message(), waiting);
        m_window->changeVolume(5);
        emit player->waitingForDownloadChanged(false);
        QVERIFY(m_window->controls()->message().startsWith(QStringLiteral("Volume")));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controls()->message().isEmpty(), 2500);
        QTest::qWait(300);
        QCOMPARE(m_window->controls()->message(), QString());
        // Short of the end of a download that has just come whole, mpv
        // makes sure it has ended (MpvPlayer::isWaitingForDownloadEnd():
        // tst_player aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill).
        const QString makingSure = QStringLiteral("Making sure clip_30s.mp4 has finished downloading");
        emit player->waitingForDownloadChanged(true, true);
        QCOMPARE(m_window->controls()->message(), makingSure);
        emit player->waitingForDownloadChanged(false);
        QCOMPARE(m_window->controls()->message(), QString());
        // Waiting for more, as the download comes whole: the word turns to
        // that (MpvPlayer::readToTheEnd(): tst_player
        // aDownloadThatComesWholeAsItWaitsAtItsEdgeSaysItHasAllCome), and
        // the first doesn't come back after it.
        emit player->waitingForDownloadChanged(true);
        QCOMPARE(m_window->controls()->message(), waiting);
        emit player->waitingForDownloadChanged(true, true);
        QCOMPARE(m_window->controls()->message(), makingSure);
        emit player->waitingForDownloadChanged(false);
        QCOMPARE(m_window->controls()->message(), QString());
        QTest::qWait(300);
        QCOMPARE(m_window->controls()->message(), QString());
    }

    // V on a file named "360" joined to letters, as a 360 camera's or a
    // channel's name has it: a hint, where the pictures can't tell (here the
    // look at them gets no time). What they show counts first, as that camera
    // also films VR180. A picture's lines ("360p") are no such name.
    void vReadsA360JoinedToLettersWhereThePicturesDontTell_data()
    {
        QTest::addColumn<QString>("clip");
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("inTime");
        QTest::addColumn<QString>("shown");
        const QString sphere = QStringLiteral("vrname_walk_360.mp4"), eyes = QStringLiteral("vrmeta_hemi_sbs.mp4");
        QTest::newRow("dim") << sphere << "Insta360 beach.mp4" << false << "360 mono";
        QTest::newRow("two eyes") << eyes << "Insta360 beach.mp4" << true << "VR180 side by side";
        QTest::newRow("two eyes named, dim") << eyes << "Insta360 beach_LR.mp4" << false << "VR180 side by side";
        QTest::newRow("a picture's lines") << eyes << "beach 360p.mp4" << false << "VR180 side by side";
        QTest::newRow("YouTube's 16:9") << "clip_160x90.mp4" << "Kyoto360 [abc].mp4" << true
                                        << vrview::describe({vrview::Projection::EquiAngularCubemap, vrview::Stereo::Mono, 0});
    }
    void vReadsA360JoinedToLettersWhereThePicturesDontTell()
    {
        QFETCH(QString, clip);
        QFETCH(QString, name);
        QFETCH(bool, inTime);
        QFETCH(QString, shown);
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: nothing to show flat");
        QTemporaryDir dir;
        QFile copy(dir.filePath(name)), stored(data(qPrintable(clip)));
        QVERIFY(copy.open(QIODevice::WriteOnly) && stored.open(QIODevice::ReadOnly));
        copy.write(stored.readAll().replace("sv3d", "free").replace("st3d", "free"));   // says nothing of VR
        copy.close();
        MpvPlayer *player = m_window->player();
        auto *finder = m_window->findChild<VrFinder *>();
        QVERIFY(finder);
        finder->setLongestAsked(inTime ? 60000 : 1);
        m_window->openFiles({copy.fileName()});
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), copy.fileName())
                                     && player->isVideoSizeSettled() && player->videoSize().isValid(), 10000);
        QVERIFY(!player->isVrViewOn());   // the name doesn't open it so by itself
        QTest::keyClick(m_window.get(), Qt::Key_V);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 65000);
        QCOMPARE(vrview::describe(player->vrLayout()), shown);
        player->stop();   // so the copy can go
    }

    // What the bar says of a film goes with it: V twice on a VR video, then N,
    // and "Flat VR view: drag to look around" stood for up to 6 s over the
    // ordinary film after it, in place of its name. Also from under a
    // briefer message (the volume), which stays. So does what is said on the
    // way to the next film: that a file can't be played.
    void whatIsSaidOfAFilmGoesWithIt()
    {
        const QString vr = data("vrmeta_hemi_sbs.mp4");
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        m_window->openFiles({vr, data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->isVrViewOn(), 10000);
        QCOMPARE(m_window->playlist()->current(), vr);
        QTRY_VERIFY_WITH_TIMEOUT(player->setVrView(false), 10000);
        QVERIFY(player->setVrView(true));
        const QString hint = bar->message();
        QVERIFY2(hint.startsWith(QStringLiteral("Flat VR view: ")), qPrintable(hint));
        m_window->playNext();
        QCOMPARE(bar->message(), QString());
        QCOMPARE(bar->nowPlaying(), QStringLiteral("2 of 2 \u00b7 clip_160x90.mp4"));
        // mpv's word on the film before, read only now.
        emit player->soundUndecodable(vr);
        QCOMPARE(bar->message(), QString());

        // The same under the volume.
        bar->showFilmMessage(hint);
        m_window->changeVolume(-5);
        const QString volume = bar->message();
        QVERIFY2(volume.startsWith(QStringLiteral("Volume ")), qPrintable(volume));
        m_window->playRow(0);
        QCOMPARE(bar->message(), volume);
        bar->endMessage(volume);
        QCOMPARE(bar->message(), QString());

        const QString cantPlay = QStringLiteral("Can't play broken.mkv: no video or audio");
        bar->showMessage(cantPlay);
        m_window->playNext();
        QCOMPARE(bar->message(), cantPlay);
        m_window->setVolumeLevel(100);
    }

    // Why a film didn't play stands its time, whatever comes next: before a
    // VR video, "Flat VR view: drag to look around" replaced it after a tenth
    // of a second. That now waits under it. What answers a key still shows
    // at once, and "Can't play" goes when that very film plays after all: it
    // stood over it for the rest of its 6 s.
    void whyAFilmDidNotPlayIsReadFirst()
    {
        uitiming::setScaleForTests(3);   // a busy computer takes its time to load a film
        const auto scaleBack = qScopeGuard([] { uitiming::setScaleForTests(1); });
        QTemporaryDir dir;
        const QString broken = dir.filePath(QStringLiteral("broken.mp4"));
        const QString vr = data("vrmeta_hemi_sbs.mp4");
        QVERIFY(QFile::copy(data("not_media.txt"), broken));
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        const auto says = [bar](const char *start) { return bar->message().startsWith(QLatin1String(start)); };
        m_window->openFiles({broken, vr});
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), vr) && player->isVrViewOn(), 10000);
        const QString cantPlay = bar->message();
        QVERIFY2(says("Can't play broken.mp4: "), qPrintable(cantPlay));
        // Also with the volume over it as the next film speaks.
        m_window->changeVolume(-5);
        emit player->soundUndecodable(vr);
        const QString volume = bar->message();
        QVERIFY2(says("Volume "), qPrintable(volume));
        bar->endMessage(volume);
        QCOMPARE(bar->message(), cantPlay);
        bar->endMessage(cantPlay);
        QVERIFY2(says("Flat VR view: "), qPrintable(bar->message()));
        bar->endMessage(bar->message());
        QVERIFY2(says("No sound: "), qPrintable(bar->message()));
        // Fit pressed meanwhile: what waited shows after its offer, too.
        bar->showFailure(broken, cantPlay);
        emit player->soundUndecodable(vr);
        bar->showUndo(QStringLiteral("Window fitted to the video"));
        m_window->changeVolume(5);   // over it, and gone again: the offer comes back
        bar->endMessage(bar->message());
        QVERIFY2(says("Window fitted"), qPrintable(bar->message()));
        bar->hideUndo();
        QVERIFY2(says("No sound: "), qPrintable(bar->message()));
        bar->endMessage(bar->message());

        // So it does, after the failure, if the offer came between the two.
        bar->showFailure(broken, cantPlay);
        bar->showUndo(QStringLiteral("Window fitted to the video"), ControlBar::kMessageMs / 2);
        emit player->soundUndecodable(vr);
        m_window->changeVolume(-5);
        bar->endMessage(bar->message());
        QVERIFY2(says("Window fitted"), qPrintable(bar->message()));
        bar->hideUndo();
        QCOMPARE(bar->message(), cantPlay);
        bar->endMessage(cantPlay);
        QVERIFY2(says("No sound: "), qPrintable(bar->message()));
        bar->endMessage(bar->message());

        // A longer message that the failure covers has its time left first:
        // it was over by the time the hint had shown ("Left out notes.txt").
        bar->showMessage(QStringLiteral("Left out notes.txt"), 2 * ControlBar::kMessageMs);
        bar->showFailure(broken, cantPlay);
        emit player->soundUndecodable(vr);
        bar->endMessage(cantPlay);
        QCOMPARE(bar->message(), QStringLiteral("Left out notes.txt"));
        // The bar comes back with a message that waited under an Undo offer:
        // it had faded by then, and the message with it.
        bar->showUndo(QStringLiteral("Window fitted to the video"));
        QSignalSpy seen(bar, &ControlBar::attentionNeeded);
        bar->hideUndo();
        QVERIFY(!bar->message().isEmpty());
        QCOMPARE(seen.count(), 1);
        // What waits to be said of a film goes as it fails, also the list's
        // last; not as one before it does, whose drive was slow to say why.
        bar->endAllMessages();
        bar->showFailure(broken, cantPlay);
        emit player->soundUndecodable(vr);
        emit player->loadFailed(broken, QStringLiteral("damaged"));
        bar->endMessage(bar->message());
        QVERIFY2(says("No sound: "), qPrintable(bar->message()));
        bar->showFailure(broken, cantPlay);
        emit player->soundUndecodable(vr);
        emit player->loadFailed(vr, QStringLiteral("damaged"));
        QVERIFY2(says("Can't play vrmeta_hemi_sbs.mp4"), qPrintable(bar->message()));
        bar->endMessage(bar->message());
        bar->endMessage(cantPlay);
        QVERIFY2(!says("No sound: "), qPrintable(bar->message()));
        bar->endAllMessages();
        // Also as one of these shows: what waits under it is read later.
        bar->showFailure(broken, cantPlay);
        bar->showMessage(QStringLiteral("Added 3 files"), ControlBar::kMessageMs, QString(), QString(),
                         SayWhen::AfterFailure);
        bar->showFilmMessage(QStringLiteral("Looking 30° right"));
        emit player->loadFailed(vr, QStringLiteral("damaged"));
        QVERIFY2(says("Can't play vrmeta_hemi_sbs.mp4"), qPrintable(bar->message()));
        bar->endMessage(bar->message());
        QCOMPARE(bar->message(), QStringLiteral("Added 3 files"));
        bar->endAllMessages();

        // V answers at once, off and on.
        bar->showFailure(broken, cantPlay);
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        pressKey(m_window.get(), Qt::Key_V);
        QTRY_VERIFY2_WITH_TIMEOUT(says("VR view off"), qPrintable(bar->message()), 5000);
        bar->showFailure(broken, cantPlay);
        pressKey(m_window.get(), Qt::Key_V);
        QTRY_VERIFY2_WITH_TIMEOUT(says("Flat VR view: "), qPrintable(bar->message()), 5000);

        // Waiting for a download is of the film on screen too: it goes as the
        // next one is asked for, not once a slow drive has let go of the file.
        emit player->waitingForDownloadChanged(true);
        QVERIFY2(says("Waiting for more of "), qPrintable(bar->message()));
        QVERIFY(QFile::remove(broken) && QFile::copy(data("clip_30s.mp4"), broken));
        m_window->playRow(0);
        QCOMPARE(bar->message(), QString());
        bar->showFailure(broken, cantPlay);
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QString(), 10000);
        QVERIFY(holdmpv::sameFile(player->currentFile(), broken));
        player->stop();   // lets go of the file, so the folder can be deleted
        m_window->setVolumeLevel(100);
    }

    void clearingThePlaylistCanBeUndone()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_160x90.mp4"), data("clip_30s.mp4")});
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking()
                                     && std::abs(player->position() - 12) < 0.3, 5000);

        emit m_window->playlistPanel()->clearRequested();
        QVERIFY(m_window->playlist()->isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QVERIFY(undo);
        QTRY_VERIFY(undo->isVisible());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Playlist cleared"));

        LoadsSince loads(*player);
        undo->click();
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_160x90.mp4", "clip_30s.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isSeeking()
                                     && std::abs(player->position() - 12) < 0.5, 10000);
        QVERIFY(player->isPaused());
        QVERIFY(!undo->isVisible());
        // Loaded once: a second load would start it over, losing the place.
        QVERIFY(loads.onlyOnce(data("clip_30s.mp4")));
        QVERIFY(player->isPaused() && std::abs(player->position() - 12) < 0.5);

        // Ctrl+Z (Cmd+Z) does it too, while it is offered.
        emit m_window->playlistPanel()->clearRequested();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        QTest::keySequence(m_window.get(), QKeySequence::Undo);
        QCOMPARE(m_window->playlist()->count(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
    }

    // A TV or screen recording whose keyframes are 10 s apart (at 0, 10 and
    // 20 s), with a file after it in the list: a place in its last stretch,
    // past its last keyframe, taken on the bar, or gone back to by Undo of a
    // cleared list the moment it opens, ended the recording, and the list
    // went on to the next file (MpvPlayer::sendSeek()). Both land there.
    void undoIntoTheLastStretchOfALongGopRecordingLands()
    {
        MpvPlayer *player = m_window->player();
        const QString recording = data("seek_gop10s.ts");
        m_window->openFiles({recording, data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 20, 10000);
        // Played into its last stretch (from 0:18, four times as fast), and
        // paused there.
        player->pause();
        QTRY_VERIFY(player->isPaused());
        player->seek(18);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 18) < 0.3, 10000);
        player->setMpvProperty(QStringLiteral("speed"), 4.0);
        player->play();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 21.5, 10000);
        player->pause();
        player->setMpvProperty(QStringLiteral("speed"), 1.0);
        QTRY_VERIFY(player->isPaused() && !player->isSeeking());
        const double at = player->position();
        QVERIFY2(at > 21.5 && at < 24, qPrintable(QString::number(at)));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        emit m_window->playlistPanel()->clearRequested();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        LoadsSince loads(*player);
        m_window->undoClear();
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT((!player->isIdle() && !player->isSeeking() && player->duration() > 20)
                                     || m_window->playlist()->currentIndex() != 0,
                                 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == 0 && holdmpv::sameFile(player->currentFile(), recording),
                 "Undo went on to the next file");
        QVERIFY2(std::abs(player->position() - at) < 0.3,
                 qPrintable(QStringLiteral("was at %1, back at %2").arg(at).arg(player->position())));
        QVERIFY(player->isPaused());
        QVERIFY(loads.onlyOnce(recording));
        QCOMPARE(loads.count(data("clip_160x90.mp4")), 0);

        // The bar, to another place past the last keyframe, the same.
        player->seek(20.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() || m_window->playlist()->currentIndex() != 0, 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == 0 && holdmpv::sameFile(player->currentFile(), recording),
                 "the bar to 0:20 went on to the next file");
        QVERIFY2(std::abs(player->position() - 20.5) < 0.3, qPrintable(QString::number(player->position())));
    }

    // Paused, a skip into the last second of a recording whose keyframes are
    // 10 s apart (past its last keyframe), or to its end, with more files
    // after it in the list: the recording stays, paused, and Play finishes
    // it and goes on to the next file, which plays, once. Before, the next
    // file came, waiting paused at its start, the film the person had
    // paused gone from the screen; and in the review of #573, which held
    // the file's end for the seek, the window moved on as at a played end,
    // and played: the Pause was lost, and a short next file ran on into the
    // one after it.
    // mpv's cache off, as it is by itself on the computer's own disk (and
    // not where the folder counts as a network drive, as in a container on
    // a Mac): with it the seek finds its keyframe, and nothing is tested.
    void reviewPausedJumpIntoTheLastSecondKeepsThePause_data()
    {
        QTest::addColumn<double>("target");   // 0: Right, past the end from 3 s before it
        QTest::newRow("24.5 s") << 24.5;
        QTest::newRow("24.95 s") << 24.95;
        QTest::newRow("Right, past the end") << 0.0;
    }

    void reviewPausedJumpIntoTheLastSecondKeepsThePause()
    {
        QFETCH(double, target);
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));
        const QString recording = data("seek_gop10s.ts");
        const QString next = data("clip_160x90.mp4");
        const QString third = data("bars_letterbox.mp4");
        m_window->openFiles({recording, next, third});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 20
                                     && holdmpv::sameFile(player->currentFile(), recording), 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        LoadsSince loads(*player);
        const int row = m_window->playlist()->currentIndex();
        if (target > 0) {
            player->seek(target);
        } else {
            player->seek(22.0);
            QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 22.0) < 0.3, 5000);
            QTest::keyClick(m_window.get(), Qt::Key_Right);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() || m_window->playlist()->currentIndex() != row, 10000);
        QTest::qWait(500);   // for a move on that would still come
        QVERIFY2(m_window->playlist()->currentIndex() == row && holdmpv::sameFile(player->currentFile(), recording),
                 "the paused film went on to the next file");
        QVERIFY2(player->position() > 24.4, qPrintable(QString::number(player->position())));
        QVERIFY2(player->isPaused(), "the Pause was lost");
        QTest::keyClick(m_window.get(), Qt::Key_Space);   // Play
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == row + 1 && loads.count(next) == 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && player->position() > 0.05, 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), row + 1);
        QCOMPARE(loads.count(third), 0);
    }

    // The seek bar dragged to the end of a film and held there, with the
    // mouse: the film stays, and the way back goes through it, not through
    // the next file. Playing, it plays on there, and let go at the end it
    // ends, and the next file plays. Paused, it stays paused all the while,
    // the last of a list too (a keyframe seek past the last keyframe met the
    // end, which counted as played to, and the bar moved on from there played
    // it). With a recording whose keyframes are 10 s apart, whose end such a
    // seek meets at once; mpv's cache off, as for any file on the computer's
    // own disk (reviewPausedJumpIntoTheLastSecondKeepsThePause).
    void aFilmStaysWhileTheSeekBarIsHeldAtItsEnd_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::newRow("playing, more files after it") << false;
        QTest::newRow("paused, the last of the list") << true;
    }

    void aFilmStaysWhileTheSeekBarIsHeldAtItsEnd()
    {
        QFETCH(bool, paused);
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("cache"), QStringLiteral("no"));
        const QString film = data("seek_gop10s.ts");
        const QString next = data("clip_160x90.mp4");
        m_window->openFiles(paused ? QStringList{film} : QStringList{film, next});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 20 && player->position() > 0.1, 10000);
        if (paused)
            player->pause();
        QTRY_COMPARE(player->isPaused(), paused);
        m_window->showControls();
        auto *bar = m_window->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(bar && bar->isEnabled());
        LoadsSince loads(*player);
        // Through the window, as the system's mouse comes. Past the bar's
        // right end, as a hand overshoots.
        QWindow *window = m_window->windowHandle();
        const auto on = [&](double part) {
            return bar->mapTo(m_window.get(), QPoint(int(part * bar->width()), bar->height() / 2));
        };
        const auto atTheEnd = [&] { return player->getMpvProperty(QStringLiteral("eof-reached")).toBool(); };
        const auto stays = [&] { return loads.spy().isEmpty() && holdmpv::sameFile(player->currentFile(), film); };

        QTest::mousePress(window, Qt::LeftButton, {}, on(0.5));
        QVERIFY(bar->isSliderDown());
        QTest::mouseMove(window, on(0.9));   // past the last keyframe, at 20 s of 25
        QTRY_VERIFY_WITH_TIMEOUT(atTheEnd() || !stays(), 5000);
        QTest::mouseMove(window, on(1.01));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() || !stays(), 5000);
        QTest::qWait(100);   // for a move on that would still come
        QVERIFY2(stays(), "held at the film's end, the bar left the film");
        QCOMPARE(player->isPaused(), paused);

        QTest::mouseMove(window, on(0.3));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() < 11, 5000);
        QTest::qWait(100);   // for a Play that would still come
        QVERIFY2(stays(), "on the way back, the bar moved through another file");
        QCOMPARE(player->isPaused(), paused);

        QTest::mouseMove(window, on(1.01));
        QTest::mouseRelease(window, Qt::LeftButton, {}, on(1.01));
        if (paused) {
            QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 5000);   // the list has finished
            QVERIFY(player->isPaused());
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(loads.count(next) == 1, 5000);
            QVERIFY(!player->isPaused());
        }

        // The window may go with the bar held: it lets go as it is hidden,
        // and must not seek in a window half gone (that crashed).
        QTRY_VERIFY_WITH_TIMEOUT(bar->isEnabled(), 5000);
        QTest::mousePress(window, Qt::LeftButton, {}, on(0.5));
        QTest::mouseMove(window, on(0.6));
        QVERIFY(bar->isSliderDown());
        m_window.reset();
    }

    void aSongWithACoverStaysAtItsEnd_data()
    {
        QTest::addColumn<bool>("paused");
        QTest::newRow("paused, dragged there") << true;
        QTest::newRow("playing, clicked there") << false;
    }

    void aSongWithACoverStaysAtItsEnd()
    {
        // Taken to its end by the seek bar, a song with a cover stood at
        // 0:00: with no sound left there, mpv's time is the picture's own.
        // Left and then Play started the song over.
        QFETCH(bool, paused);
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("tone_cover.mp3")});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 1.9 && player->position() > 0.05
                                     && player->videoTrack() == MpvPlayer::VideoTrack::Still, 10000);
        if (paused)
            player->pause();
        QTRY_COMPARE(player->isPaused(), paused);
        m_window->showControls();
        auto *bar = m_window->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(bar && bar->isEnabled());
        QWindow *window = m_window->windowHandle();
        const auto on = [&](int x) { return bar->mapTo(m_window.get(), QPoint(x, bar->height() / 2)); };
        const QPoint end = on(bar->width() - 1);
        QTest::mousePress(window, Qt::LeftButton, {}, paused ? on(bar->width() / 2) : end);
        if (paused) {
            QTest::mouseMove(window, end);
            QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking(), 5000);
        }
        QTest::mouseRelease(window, Qt::LeftButton, {}, end);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 5000);
        QTest::qWait(100);   // for a time of mpv's that would still come
        QVERIFY2(player->duration() - player->position() < 0.1, qPrintable(QString::number(player->position())));
        player->seekRelative(-0.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking(), 5000);
        QVERIFY2(std::abs(player->duration() - 0.5 - player->position()) < 0.3,
                 qPrintable(QString::number(player->position())));
    }

    void undoIsOfferedForAFewSecondsOnly()
    {
        const QuickerMessages quicker;
        const int offerMs = uitiming::ms(ControlBar::kUndoMs);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QElapsedTimer offered;
        offered.start();
        emit m_window->playlistPanel()->clearRequested();
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QTRY_VERIFY(undo->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!undo->isVisible(), offerMs + 2000);
        // For all of its time (a coarse timer may end up to 5 % early).
        QVERIFY2(offered.elapsed() >= offerMs * 0.94, qPrintable(QString::number(offered.elapsed())));
        // And no longer: once the button has gone, Ctrl+Z (Cmd+Z) does
        // nothing either, from that moment on: the key itself, and Undo.
        QTest::keySequence(m_window.get(), QKeySequence::Undo);
        QVERIFY(m_window->playlist()->isEmpty());
        m_window->undoClear();
        QVERIFY(m_window->playlist()->isEmpty());
        QTest::qWait(100);
        QTest::keySequence(m_window.get(), QKeySequence::Undo);
        m_window->undoClear();
        QVERIFY(m_window->playlist()->isEmpty());
    }

    void ctrlZStillUndoesLateInTheOffer()
    {
        // Ctrl+Z (Cmd+Z) works for as long as the Undo button shows, not
        // only right after the Clear: pressed at 85 % of the offer, the key
        // itself brings the list back. The offer's timer can end up to 5 %
        // early, so 85 % leaves 10 % (200 ms here) to spare; a press that a
        // busy machine made later than 90 % proves nothing either way, and
        // is tried again (twice at most).
        const QuickerMessages quicker;
        const int offerMs = uitiming::ms(ControlBar::kUndoMs);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QVERIFY(undo);
        for (int attempt = 1;; ++attempt) {
            QElapsedTimer offered;
            offered.start();
            emit m_window->playlistPanel()->clearRequested();
            QVERIFY(m_window->playlist()->isEmpty());
            const int pressAt = offerMs * 85 / 100;
            while (offered.elapsed() < pressAt)
                QTest::qWait(int(pressAt - offered.elapsed()));
            const qint64 pressedAt = offered.elapsed();
            const bool shown = undo->isVisible();
            QTest::keySequence(m_window.get(), QKeySequence::Undo);
            const bool back = m_window->playlist()->count() == 1;
            if (pressedAt > offerMs * 90 / 100 && attempt < 3 && !back) {
                qWarning("Ctrl+Z pressed late, at %lld of %d ms: trying again", pressedAt, offerMs);
                QTRY_VERIFY_WITH_TIMEOUT(!undo->isVisible(), offerMs + 2000);
                m_window->openFiles({data("clip_30s.mp4")});
                QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
                continue;
            }
            QVERIFY2(shown, qPrintable(QStringLiteral("Undo button gone at %1 of %2 ms").arg(pressedAt).arg(offerMs)));
            QVERIFY2(back, qPrintable(QStringLiteral("Ctrl+Z did nothing at %1 of %2 ms").arg(pressedAt).arg(offerMs)));
            QVERIFY(!undo->isVisible());
            break;
        }
    }

    void undoStaysWhileOtherMessagesShow()
    {
        const QuickerMessages quicker;
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        emit m_window->playlistPanel()->clearRequested();
        auto *undo = m_window->findChild<QAbstractButton *>(QStringLiteral("UndoButton"));
        QTRY_VERIFY(undo->isVisible());

        // The volume, changed meanwhile, shows its own message: the Undo
        // button stays beside it, and "Playlist cleared" comes back after.
        m_window->changeVolume(5);
        QVERIFY(bar->message().startsWith(QStringLiteral("Volume")));
        QVERIFY(undo->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QStringLiteral("Playlist cleared"), 2500);
        QVERIFY(undo->isVisible());
        LoadsSince loads(*player);
        undo->click();
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_30s.mp4"}));
        QVERIFY(!undo->isVisible());
        // The file comes back playing: loaded again, not only its name kept,
        // and once.
        QTRY_VERIFY_WITH_TIMEOUT(!loads.spy().isEmpty(), 10000);
        QCOMPARE(QFileInfo(loads.spy().first().first().toString()).fileName(), QStringLiteral("clip_30s.mp4"));
        QVERIFY(loads.onlyOnce(data("clip_30s.mp4"), LoadsSince::kNoWait));
        m_window->setVolumeLevel(100);
    }

    void briefMessageDoesNotCutALongOneShort()
    {
        const QuickerMessages quicker;
        ControlBar *bar = m_window->controls();
        const QString longOne = QStringLiteral("Can't play broken.mkv: no video or audio");
        bar->showMessage(longOne);
        m_window->changeVolume(-5);
        QVERIFY(bar->message().startsWith(QStringLiteral("Volume")));
        // After the volume's second, the first message is back for the rest
        // of its time, then goes.
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), longOne, 2500);
        QTRY_VERIFY_WITH_TIMEOUT(bar->message().isEmpty(), uitiming::ms(ControlBar::kMessageMs) + 1000);
        m_window->setVolumeLevel(100);
    }

    // What plays and what the bar says, with a name in it that looks like
    // HTML: their tooltips spell it out as it is, on as many lines and as
    // wide as any other name's, and a screen reader is given the text.
    void toolTipsOfTheBarShowNamesAsTheyAre()
    {
        ControlBar *bar = m_window->controls();
        auto *playing = m_window->findChild<QLabel *>(QStringLiteral("NowPlayingLabel"));
        auto *message = m_window->findChild<QLabel *>(QStringLiteral("MessageLabel"));
        QVERIFY(playing && message);
        const auto described = [](QLabel *label) {
            return QAccessible::queryAccessibleInterface(label)->text(QAccessible::Description);
        };
        // The size of the tooltip's own label for `tip` (QToolTip).
        const auto sizeShown = [](const QString &tip) {
            QLabel label(tip);
            label.setWordWrap(Qt::mightBeRichText(tip));   // as Qt's does
            return label.sizeHint();
        };
        const QString name = QStringLiteral("<b>Live</b> <img src=\"cover.png\"> ") + QString(12, QLatin1Char('x'))
                             + QStringLiteral(" and a long, long name to be read on one line.mkv");
        const QString text = QStringLiteral("2 of 3 · ") + name;
        bar->setNowPlaying(text, name);
        bar->showMessage(QStringLiteral("Can't play %1: it is damaged").arg(name), 60000, name);
        for (QLabel *label : {playing, message}) {
            const QString whole = label == playing ? text : bar->message();
            QTextDocument shown;
            shown.setHtml(label->toolTip());
            QCOMPARE(shown.toPlainText(), whole);
            QVERIFY2(!label->toolTip().contains(QLatin1String("<img")), qPrintable(label->toolTip()));
            QCOMPARE(described(label), whole);
            QLabel plain(whole);
            plain.setTextFormat(Qt::PlainText);
            const QSize asPlain = plain.sizeHint(), asShown = sizeShown(label->toolTip());
            QVERIFY2(std::abs(asShown.width() - asPlain.width()) <= 4 && std::abs(asShown.height() - asPlain.height()) <= 4,
                     qPrintable(QStringLiteral("%1x%2, as plain text %3x%4")
                                    .arg(asShown.width()).arg(asShown.height()).arg(asPlain.width()).arg(asPlain.height())));
        }
        // An ordinary name's are the text, as ever.
        bar->setNowPlaying(QStringLiteral("1 of 1 · Tom & Jerry.mkv"), QStringLiteral("Tom & Jerry.mkv"));
        QCOMPARE(playing->toolTip(), QStringLiteral("1 of 1 · Tom & Jerry.mkv"));
        QCOMPARE(described(playing), playing->toolTip());
        bar->endMessage(bar->message());
    }

    void addedMessageKeepsItsWordsInANarrowBar()
    {
        // About 1200 px wide with the playlist open: the bar has room for
        // the message beside all its controls, but not for the whole name:
        // it reads in its short form, "Added <name>", the name shortened in
        // the middle so its end shows. Narrower (1000 px), the volume slider
        // makes way for it, the time and the buttons stay, and it still
        // reads; the tooltip has it all.
        const QuickerMessages quicker;
        const QString longName = QStringLiteral("A rather long episode name - Season 1 Episode 10 (Director's cut).mp4");
        const QString longPath = m_dir.path() + QLatin1Char('/') + longName;
        QVERIFY(QFile::exists(longPath) || QFile::copy(data("clip_160x90.mp4"), longPath));
        m_window->resize(1200, 600);
        QTRY_COMPARE(m_window->width(), 1200);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        QTest::qWait(50);
        drop(m_window.get(), {longPath});   // the middle of the video: Add to playlist
        ControlBar *bar = m_window->controls();
        QTRY_COMPARE(bar->message(), QStringLiteral("Added %1 to the playlist").arg(longName));
        auto *label = m_window->findChild<QLabel *>(QStringLiteral("MessageLabel"));
        QVERIFY(label);
        QTRY_VERIFY(label->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QString shown = bar->shownMessage();
        qInfo("Message in a %d px label: \"%s\"", label->contentsRect().width(), qPrintable(shown));
        QVERIFY2(shown.startsWith(QStringLiteral("Added A ")), qPrintable(shown));
        QVERIFY2(shown.endsWith(QStringLiteral("cut).mp4")), qPrintable(shown));
        QVERIFY2(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width(), qPrintable(shown));
        QCOMPARE(label->toolTip(), bar->message());   // the whole of it
        // Here it was too long to show whole: the name was shortened.
        QVERIFY2(shown.contains(QChar(0x2026)), qPrintable(shown));
        // Nothing made way for it.
        const QStringList controls = {"VolumeSlider", "TimeLabel", "FitButton", "PlaylistButton", "FullscreenButton", "PlayPauseButton"};
        for (const QString &name : controls)
            QVERIFY2(m_window->findChild<QWidget *>(name)->isVisible(), qPrintable(name));

        // Narrower: the slider makes way, the other controls stay, and the
        // message reads in the room.
        m_window->resize(1000, 600);
        QTRY_COMPARE(m_window->width(), 1000);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QTRY_VERIFY(!m_window->findChild<QWidget *>(QStringLiteral("VolumeSlider"))->isVisible());
        shown = bar->shownMessage();
        qInfo("At 1000 px, in a %d px label: \"%s\"", label->contentsRect().width(), qPrintable(shown));
        QVERIFY2(shown.startsWith(QStringLiteral("Added A ")), qPrintable(shown));
        QVERIFY2(shown.endsWith(QStringLiteral(".mp4")), qPrintable(shown));
        QVERIFY2(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width(), qPrintable(shown));
        QCOMPARE(label->toolTip(), bar->message());
        for (const QString &name : controls) {
            if (name != QLatin1String("VolumeSlider"))
                QVERIFY2(m_window->findChild<QWidget *>(name)->isVisible(), qPrintable(name));
        }
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QTRY_VERIFY_WITH_TIMEOUT(bar->message().isEmpty(), uitiming::ms(ControlBar::kMessageMs) + 1000);
        QVERIFY(time->isVisibleTo(bar));
    }

    void volumeChangeKeepsTheSliderAndTimeInANarrowBar()
    {
        // The walk of 15 December: a 960 px window with the playlist open,
        // a bar of about 660 px. Changing the volume there (Ctrl+Down, the
        // wheel) hid the volume slider for as long as "Volume N %" showed,
        // and the time moved left into its place; "Can't play" hid the time
        // as well. A message now takes the room the row leaves it, shortened
        // if need be: the slider, the time and the buttons stay where they
        // were, and the slider shows the level as it changes.
        const QuickerMessages quicker;
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("clip_211f_30fps.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        ControlBar *bar = m_window->controls();
        auto *slider = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *time = bar->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(slider && time);
        QTRY_VERIFY(bar->width() < 700);
        QTRY_VERIFY(slider->isVisible() && time->isVisible());
        m_window->setVolumeLevel(80);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        qInfo("A %d px bar", bar->width());
        const QStringList names = {"VolumeSlider", "TimeLabel", "MuteButton", "FitButton", "PlaylistButton", "FullscreenButton"};
        QHash<QString, QRect> where;
        for (const QString &name : names)
            where.insert(name, bar->findChild<QWidget *>(name)->geometry());
        const auto unmoved = [&](const QByteArray &after) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            for (const QString &name : names) {
                auto *w = bar->findChild<QWidget *>(name);
                const QByteArray what = name.toUtf8() + " after " + after;
                QVERIFY2(w->isVisible(), (what + ": hidden").constData());
                QVERIFY2(w->geometry() == where.value(name), (what + ": moved").constData());
            }
        };

        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QCOMPARE(bar->message(), QStringLiteral("Volume 75 %"));
        unmoved("Ctrl+Down");
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(slider->value(), 75);
        // The level reads beside them, in its short form where "Volume 75 %"
        // doesn't fit (never cut to "Volume 7…").
        const QString shown = bar->shownMessage();
        qInfo("Beside them: \"%s\"", qPrintable(shown));
        QVERIFY2(shown == QStringLiteral("Volume 75 %") || shown == QStringLiteral("75 %"), qPrintable(shown));

        // The wheel over the video, towards you.
        const QPointF middle(m_window->width() / 4.0, m_window->height() / 2.0);
        QWheelEvent wheel(middle, m_window->mapToGlobal(middle), QPoint(), QPoint(0, -120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_window.get(), &wheel);
        QCOMPARE(bar->message(), QStringLiteral("Volume 70 %"));
        unmoved("the wheel");
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(slider->value(), 70);

        // Muting and back.
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(bar->message(), QStringLiteral("Muted"));
        unmoved("muting");
        QTest::keyClick(m_window.get(), Qt::Key_M);
        unmoved("unmuting");
        QVERIFY(!QTest::currentTestFailed());

        // A message whose words don't fit in the bar, even in the slider's
        // room too, shows whole above it, and nothing moves (the walk of 23
        // December: "…its disk or network folder doesn't answ…").
        const QString cantPlay = QStringLiteral("Can't play i_broken.mp4: it is not a video or audio file");
        bar->showMessage(cantPlay, ControlBar::kMessageMs, QStringLiteral("i_broken.mp4"));
        unmoved("a long message");
        QVERIFY(!QTest::currentTestFailed());
        auto *whole = m_window->findChild<QLabel *>(QStringLiteral("WholeMessageLabel"));
        QVERIFY(whole && whole->isVisible());
        QCOMPARE(whole->text(), cantPlay);
        QCOMPARE(bar->shownMessage(), cantPlay);
        QVERIFY(!bar->findChild<QLabel *>(QStringLiteral("MessageLabel"))->isVisible());
        QVERIFY(bar->findChild<QLabel *>(QStringLiteral("NowPlayingLabel"))->isVisible());
        bar->showMessage(QString(), 0);
        unmoved("the long message's end");
        QVERIFY(!whole->isVisible());
        QVERIFY(!QTest::currentTestFailed());

        // Wide, as before: the whole of "Volume 65 %", and nothing moves.
        m_window->setPlaylistVisible(false);
        m_window->resize(1400, 600);
        QTRY_COMPARE(m_window->width(), 1400);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QTRY_VERIFY(slider->isVisible() && time->isVisible());
        for (const QString &name : names)
            where.insert(name, bar->findChild<QWidget *>(name)->geometry());
        QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        unmoved("Ctrl+Down, wide");
        QCOMPARE(bar->shownMessage(), QStringLiteral("Volume 65 %"));
        m_window->setVolumeLevel(100);
    }

    void dropAtTheEndOfTheListOffersOneChoice()
    {
        // The list has finished: there is nothing to choose, so the drop
        // zone is one panel, "Play", and a drop on either half plays.
        MpvPlayer *player = m_window->player();
        DropZone *zone = m_window->dropZone();
        setSpeed(player, 4);
        m_window->openFiles({data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(data("clip_30s.mp4"))});
        const QPoint left(m_window->width() / 4, m_window->height() / 2);
        QDragEnterEvent enter(dragPoint(left), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &enter);
        QVERIFY(enter.isAccepted());
        QVERIFY(zone->isVisible());
        QVERIFY(zone->isSingle());
        QCOMPARE(zone->highlighted(), DropZone::Choice::Play);
        QCOMPARE(zone->choiceAt(left), DropZone::Choice::Play);
        QDropEvent dropEvent(left, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &dropEvent);
        QVERIFY(!zone->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_160x90.mp4", "clip_30s.mp4"}));
        QTRY_VERIFY(!player->isPaused());

        // Playing again: the two halves are back.
        QDragEnterEvent again(dragPoint(left), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &again);
        QVERIFY(zone->isVisible());
        QVERIFY(!zone->isSingle());
        QCOMPARE(zone->highlighted(), DropZone::Choice::PlayNow);
        QDragLeaveEvent leave;
        QApplication::sendEvent(m_window.get(), &leave);
    }

    // Once the list has finished, a drop on its one panel, "Play", plays
    // as "Play now" does: a listed file plays in its row, and a folder
    // lists only its new files, not a second row of each.
    void dropAfterTheListEndedListsOnlyNewFiles()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_160x90.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 1 << 20));
        MpvPlayer *player = m_window->player();
        DropZone *zone = m_window->dropZone();
        const auto playing = [&] { return QFileInfo(player->currentFile()).fileName(); };
        const QPointF left(m_window->width() / 4.0, m_window->height() / 2.0);
        const auto dropAtTheEnd = [&](const QStringList &paths) {
            // The last row, to its end: the list has finished.
            const int last = m_window->playlist()->count() - 1;
            if (m_window->playlist()->currentIndex() != last)
                m_window->playRow(last);
            QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == last && player->isAtEnd(), 10000);
            QMimeData mime;
            QList<QUrl> urls;
            for (const QString &p : paths)
                urls.append(QUrl::fromLocalFile(p));
            mime.setUrls(urls);
            QDragEnterEvent enter(dragPoint(left), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &enter);
            QVERIFY(enter.isAccepted());
            QVERIFY(zone->isVisible() && zone->isSingle());
            QDropEvent dropEvent(left, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &dropEvent);
            QVERIFY(dropEvent.isAccepted());
        };
        setSpeed(player, 4);
        m_window->setBiggestFirst(true);
        m_window->openFiles({dir.path()});
        QStringList list = {"b big.mp4", "a small.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), list, 10000);

        // A listed file: it plays in its row, nothing is added.
        dropAtTheEnd({dir.filePath("b big.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 0, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(playing() == QLatin1String("b big.mp4") && !player->isAtEnd(), 10000);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(names(m_window->playlist()), list);

        // The folder, with a new file bigger than all: it joins once, after
        // the files played, and plays.
        QVERIFY(make("c huge.mp4", 2 << 20));
        dropAtTheEnd({dir.path()});
        list.append(QStringLiteral("c huge.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), list, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->fileAt(m_window->playlist()->currentIndex()),
                 QDir::cleanPath(dir.filePath("c huge.mp4")));
        QTest::qWait(200);
        QCOMPARE(names(m_window->playlist()), list);

        // The folder again, all of it listed: its biggest plays in its row.
        // The list moves to the row at once, and the end of the file before
        // can be let go of first, but the player names the file only once
        // mpv has opened it (MPV_EVENT_FILE_LOADED): wait for the name, as
        // the first drop does, or a busy computer reads the one before.
        dropAtTheEnd({dir.path()});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(playing() == QLatin1String("c huge.mp4") && !player->isAtEnd(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);
        QCOMPARE(names(m_window->playlist()), list);
        player->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    void previousAtTheEndOfTheListPlaysTheFileBefore()
    {
        // The last file is 30 s and held at its end, well past the 3 s
        // under which Previous goes to the file before anyway: only the
        // end-of-list rule makes this press leave the last file.
        MpvPlayer *player = m_window->player();
        setSpeed(player, 4);   // to the end sooner; normal speed for the presses
        m_window->openFiles({data("clip_160x90.mp4"), data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == 1 && player->duration() > 25, 20000);
        player->seek(28.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QVERIFY(player->position() > MainWindow::kRestartThreshold);
        setSpeed(player, 1);
        // One press: the file before plays, not a rewind of the last one.
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_VERIFY(!player->isPaused() && !player->isAtEnd());

        // A single file, held at its end past 3 s: Previous plays it again
        // from the start, not paused.
        setSpeed(player, 4);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25 && !player->isIdle(), 10000);
        player->seek(28.5);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QVERIFY(player->position() > MainWindow::kRestartThreshold);
        setSpeed(player, 1);
        m_window->playPrevious();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && !player->isAtEnd() && player->position() < 1.5, 5000);
    }

    // Previous (B) and Up go back past a file that can't play, to the one
    // before it, as the list goes on past it forward: they bounced off it
    // to the file they were pressed in, which started again from 0:00. With
    // nothing before it, that file plays on where it was. A file's end still
    // moves the list forward, also after a move back.
    void previousGoesBackPastAFileThatCantPlay()
    {
        const auto brokenFile = [this](const char *name) {
            const QString path = m_dir.path() + QLatin1Char('/') + QLatin1String(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray(4096, '\x5a')) != 4096)
                return QString();
            return path;
        };
        const QString one = brokenFile("damaged one.mp4");
        const QString two = brokenFile("damaged two.mp4");
        QVERIFY(!one.isEmpty() && !two.isEmpty());
        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        const QString shortClip = QStringLiteral("clip_160x90.mp4");   // 2 s
        const QString longClip = QStringLiteral("clip_30s.mp4");
        const auto playing = [player] { return QFileInfo(player->currentFile()).fileName(); };
        // The last row's 30 s clip, loaded and paused at `at` s.
        const auto lastRowAt = [&](double at) {
            m_window->playRow(list->count() - 1);
            QTRY_VERIFY_WITH_TIMEOUT(playing() == longClip && player->duration() > 25 && !player->isStarting(), 10000);
            player->pause();
            player->seek(at);
            QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && qAbs(player->position() - at) < 0.5, 5000);
        };

        // Up, 12 s into the file after a damaged one: the file before that.
        m_window->openFiles({data("clip_160x90.mp4"), one, data("clip_30s.mp4")});
        QCOMPARE(names(list), QStringList({shortClip, QStringLiteral("damaged one.mp4"), longClip}));
        lastRowAt(12);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTRY_VERIFY2_WITH_TIMEOUT(!loaded.isEmpty(), "nothing loaded after Up", 10000);
        QCOMPARE(QFileInfo(loaded.first().first().toString()).fileName(), shortClip);
        QCOMPARE(list->currentIndex(), 0);
        QVERIFY(!list->failureOf(one).isEmpty());   // tried, and said so

        // That file's end moves the list forward, past the damaged file.
        player->play();
        loaded.clear();
        QTRY_VERIFY2_WITH_TIMEOUT(!loaded.isEmpty(), "nothing loaded after the file's end", 10000);
        QCOMPARE(QFileInfo(loaded.first().first().toString()).fileName(), longClip);
        QCOMPARE(list->currentIndex(), 2);

        // B, at the start of the file after two damaged ones in a row: past
        // both.
        m_window->openFiles({data("clip_160x90.mp4"), one, two, data("clip_30s.mp4")});
        QCOMPARE(names(list),
                 QStringList({shortClip, QStringLiteral("damaged one.mp4"), QStringLiteral("damaged two.mp4"), longClip}));
        lastRowAt(1);
        loaded.clear();
        QTest::keyClick(m_window.get(), Qt::Key_B);
        QTRY_VERIFY2_WITH_TIMEOUT(!loaded.isEmpty(), "nothing loaded after B", 10000);
        QCOMPARE(QFileInfo(loaded.first().first().toString()).fileName(), shortClip);
        QCOMPARE(list->currentIndex(), 0);
        QVERIFY(!list->failureOf(one).isEmpty() && !list->failureOf(two).isEmpty());

        // The damaged file first in the list: Up stays in the file it was
        // pressed in, where it was, still paused.
        m_window->openFiles({one, data("clip_30s.mp4")});
        QCOMPARE(names(list), QStringList({QStringLiteral("damaged one.mp4"), longClip}));
        lastRowAt(12);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        loaded.clear();
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTRY_VERIFY2_WITH_TIMEOUT(!failed.isEmpty() && !loaded.isEmpty(), "Up didn't try the damaged file and come back",
                                  10000);
        QCOMPARE(QFileInfo(loaded.first().first().toString()).fileName(), longClip);
        QCOMPARE(list->currentIndex(), 1);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && qAbs(player->position() - 12) < 1,
                                  qPrintable(QStringLiteral("back at %1 s, not at 12 s").arg(player->position())), 5000);
        QVERIFY(player->isPaused());

        // Up twice, the second before the first file has loaded: one move
        // back, from the file it started in, and back there where it was.
        m_window->openFiles({one, data("clip_160x90.mp4"), data("clip_30s.mp4")});
        QCOMPARE(names(list), QStringList({QStringLiteral("damaged one.mp4"), shortClip, longClip}));
        lastRowAt(12);
        failed.clear();
        loaded.clear();
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        // On a busy computer mpv can open the first Up's file before the
        // second Up replaces it, and report it loaded: no answer of the
        // window's. Where the window settles is.
        QTRY_VERIFY2_WITH_TIMEOUT(!failed.isEmpty() && list->currentIndex() == 2 && playing() == longClip
                                      && !player->isStarting() && !loaded.isEmpty()
                                      && QFileInfo(loaded.last().first().toString()).fileName() == longClip,
                                  "Up twice didn't try the damaged file and come back to the last one", 10000);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && qAbs(player->position() - 12) < 1,
                                  qPrintable(QStringLiteral("back at %1 s, not at 12 s").arg(player->position())), 5000);
    }

    // A download cut off early, with its index in front: it opens, and
    // only then turns out to hold nothing to play (mpv: "no audio or video
    // data played"). Up onto it goes on back too: what counts is that
    // nothing of it played, not that it opened.
    void previousGoesBackPastADownloadCutAfterItsIndex()
    {
        const QString cut = m_dir.path() + QStringLiteral("/cut short.mp4");
        {
            QFile source(data("clip_30s.mp4"));
            QVERIFY(source.open(QIODevice::ReadOnly));
            const QByteArray whole = source.readAll();
            const qsizetype index = whole.indexOf("moov");
            const qsizetype media = whole.indexOf("mdat");
            QVERIFY2(index > 0 && media > index, "the sample's index isn't in front");
            const QByteArray kept = whole.left(media + 4 + 64);   // 64 bytes of its media data
            QFile file(cut);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(kept) == kept.size());
        }
        MpvPlayer *player = m_window->player();
        Playlist *list = m_window->playlist();
        const QString shortClip = QStringLiteral("clip_160x90.mp4");
        const QString longClip = QStringLiteral("clip_30s.mp4");
        const auto playing = [player] { return QFileInfo(player->currentFile()).fileName(); };
        m_window->openFiles({data("clip_160x90.mp4"), cut, data("clip_30s.mp4")});
        QCOMPARE(names(list), QStringList({shortClip, QStringLiteral("cut short.mp4"), longClip}));
        m_window->playRow(2);
        QTRY_VERIFY_WITH_TIMEOUT(playing() == longClip && player->duration() > 25 && !player->isStarting(), 10000);
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && qAbs(player->position() - 12) < 0.5, 5000);
        // As mpv says it of such a file held at its end in case more of it
        // comes (made up here: it takes a computer so busy that mpv meets
        // that end only after the player's look at the file): its time is
        // the film's whole length, though nothing of it played.
        const auto held = connect(player, &MpvPlayer::fileLoaded, this, [player, cut](const QString &path) {
            if (path == cut)
                emit player->positionChanged(30);
        });
        QTest::keyClick(m_window.get(), Qt::Key_Up);
        QTRY_VERIFY2_WITH_TIMEOUT(list->currentIndex() == 0 && playing() == shortClip && !player->isStarting()
                                      && !list->failureOf(cut).isEmpty(),
                                  qPrintable(QStringLiteral("on row %1, %2, not back past the cut file")
                                                 .arg(list->currentIndex()).arg(playing())),
                                  10000);
        disconnect(held);

        // Once the file it went back to has played, the move is done: a
        // failure part way into it (made up here: mpv's word that it ended
        // with an error) moves the list forward, as at any file's end, not
        // back to where the move started, at 12 s.
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 5000);
        const double first = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > first + 0.1, 5000);
        player->pause();
        emit player->endOfFile(MpvPlayer::EndReason::Error, data("clip_160x90.mp4"));
        QTRY_VERIFY2_WITH_TIMEOUT(list->currentIndex() == 2 && playing() == longClip && !player->isStarting()
                                      && player->position() < 5,
                                  qPrintable(QStringLiteral("on row %1, %2 at %3 s, not forward from the start")
                                                 .arg(list->currentIndex()).arg(playing()).arg(player->position())),
                                  10000);
        // Paused as it failed, the Pause holds: the next file waits at its
        // start, as after any end while paused
        // (aSongPausedAtItsEndLeavesTheNextPaused). Not paused where the move
        // back started, at 12 s.
        QTRY_VERIFY(player->isPaused());
        QVERIFY2(player->position() < 1, qPrintable(QStringLiteral("paused at %1 s").arg(player->position())));
    }

    void altEnterInThePlaylistIsFullscreen()
    {
#ifdef Q_OS_MACOS
        VP_SKIP("Alt+Enter is a Windows and Linux key");
#endif
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        auto *list = m_window->playlistPanel()->findChild<QListView *>();
        QVERIFY(list);
        list->setFocus();
        list->setCurrentIndex(list->model()->index(1, 0));
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_Return, Qt::AltModifier);
        QTRY_VERIFY(m_window->isFullScreen());
        QCOMPARE(m_window->playlist()->currentIndex(), 0);   // the row did not play
        m_window->leaveFullscreen();
        QTRY_VERIFY(!m_window->isFullScreen());
        // Return alone still plays the row.
        list->setFocus();
        QTest::keyClick(list, Qt::Key_Return);
        QTRY_COMPARE(m_window->playlist()->currentIndex(), 1);
    }

    void playNearTheEndOfAFileThatIsNotLastPlaysOn()
    {
        // Paused a moment before the end of a file that isn't the last one,
        // Play plays on and the next file follows; it does not start the
        // file again (that is only for the last file, held at its end).
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25 && !player->isIdle(), 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        player->seek(player->duration() - 0.1);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > player->duration() - 0.25, 5000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        m_window->togglePlayPause();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
    }

    void undoResumesOnlyTheFileItRestored()
    {
        // Undo goes back to where the restored file was; if Next is pressed
        // before it loads, the next file starts at its own beginning.
        MpvPlayer *player = m_window->player();
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Ep 2.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        player->seek(20);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 20) < 0.3, 5000);
        emit m_window->playlistPanel()->clearRequested();
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle(), 5000);
        LoadsSince loads(*player);
        m_window->undoClear();
        m_window->playNext();   // before Ep 1 has loaded
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 2.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25, 5000);
        QTest::qWait(300);
        QVERIFY2(player->position() < 5, qPrintable(QString::number(player->position())));
        // Ep 2 loaded once, and nothing after it (Ep 1 may load, or not, before).
        QVERIFY(loads.onlyOnce(m_show + QStringLiteral("/Ep 2.mp4")));
        QVERIFY(holdmpv::sameFile(loads.spy().last().first().toString(), m_show + QStringLiteral("/Ep 2.mp4")));
    }

    // Next pressed in a file's last moment, as the list was already on its
    // way to the next file (seen under Wine: a 0.4 s clip's end, then N,
    // and the file after it was passed over unseen). That Next is the same
    // move, not one more: the file right after the one that ended plays.
    // A Next pressed once that file has started is one of its own.
    void nextAsAFileEndsIsThatSameMove()
    {
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), data("clip_30s.mp4"), data("tone.opus")};
        std::unique_ptr<holdmpv::BeforeNextFile> hold;
        playToTheEndOfRow(files, 0, 0, hold);
        if (QTest::currentTestFailed())
            return;
        LoadsSince loads(*player);
        m_window->playNext();
        hold->release();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.spy().size() > 0, 10000);
        QVERIFY(loads.onlyOnce(files.at(1)));
        QVERIFY2(m_window->playlist()->currentIndex() == 1 && holdmpv::sameFile(player->currentFile(), files.at(1)),
                 qPrintable(QStringLiteral("Next as the file ended went on to row %1, %2")
                                .arg(m_window->playlist()->currentIndex() + 1)
                                .arg(player->currentFile())));
        QCOMPARE(loads.count(files.at(2)), 0);

        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), files.at(2)), 10000);
    }

    // Once the file the list moved on to has started, Next is a press of
    // its own, also when nothing was pressed while it was on its way.
    void nextOnceTheNextFileHasStartedIsOneMore()
    {
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), data("clip_30s.mp4"), data("tone.opus")};
        // Before the file plays: where the system refuses the keyboard, asking
        // takes 5 s, and a key so late (MainWindow::kMoveOnGraceMs) is meant for
        // the next file.
        QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
        std::unique_ptr<holdmpv::BeforeNextFile> hold;
        playToTheEndOfRow(files, 0, 0, hold);
        if (QTest::currentTestFailed())
            return;
        LoadsSince loads(*player);
        // (Right, meant in the file that ended, doesn't skip in this one.)
        keepTheKeys();
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QVERIFY(player->isStarting());
        hold->release();
        QTRY_VERIFY_WITH_TIMEOUT(loads.count(files.at(1)) == 1 && !player->isStarting(), 10000);
        QVERIFY2(!player->isSeeking() && player->position() < 3, qPrintable(QString::number(player->position())));
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), files.at(2)), 10000);
    }

    // On a slow drive or share the next file can take seconds to load, and
    // the control bar names it at once. A Next pressed once that name has
    // stood a while (MainWindow::kMoveOnGraceMs) answers it: it skips that
    // file, as at any other time, and is not swallowed as the move that the
    // list already made by itself.
    void nextLateInASlowLoadMovesOn()
    {
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), data("clip_30s.mp4"), data("tone.opus")};
        std::unique_ptr<holdmpv::BeforeNextFile> hold;
        playToTheEndOfRow(files, 0, 0, hold);
        if (QTest::currentTestFailed())
            return;
        QTest::qWait(int(MainWindow::kMoveOnGraceMs) + 500);   // the next file still held back
        QVERIFY(player->isStarting());
        QCOMPARE(m_window->controls()->nowPlaying(), QStringLiteral("2 of 3 · clip_30s.mp4"));
        LoadsSince loads(*player);
        m_window->playNext();
        QVERIFY2(m_window->playlist()->currentIndex() == 2,
                 qPrintable(QStringLiteral("a Next %1 ms into a slow load was swallowed: row %2")
                                .arg(MainWindow::kMoveOnGraceMs + 500)
                                .arg(m_window->playlist()->currentIndex() + 1)));
        hold->release();
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), files.at(2)) && !player->isStarting(), 10000);
        QTest::qWait(300);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QCOMPARE(loads.count(files.at(1)), 0);
    }

    // Each move the list makes by itself has its own moment
    // (MainWindow::kMoveOnGraceMs from that file's end), not one left over
    // from an earlier move: Next pressed as the second file of a list ends,
    // over a second after the first move, is still that second move, and
    // the file after the one that ended plays.
    void nextAsTheSecondFileEndsIsThatSameMove()
    {
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), data("color_160x90.mp4"), data("clip_30s.mp4"),
                                   data("tone.opus")};
        m_window->openFiles(files);
        // The first file (2 s) ends, and the list moves on to the second
        // (2 s) by itself: it plays.
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->currentIndex() == 1
                                     && holdmpv::sameFile(player->currentFile(), files.at(1))
                                     && !player->isStarting() && player->duration() > 1,
                                 15000);
        QElapsedTimer sinceFirstMove;
        sinceFirstMove.start();
        // The second file ends, and the window asks for the third by itself.
        auto hold = std::make_unique<holdmpv::BeforeNextFile>(*player);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 10000);
        QVERIFY(hold->reached());
        QVERIFY(player->isStarting());
        QVERIFY2(sinceFirstMove.elapsed() > MainWindow::kMoveOnGraceMs,
                 qPrintable(QStringLiteral("the second file ended %1 ms after the first move, inside the first "
                                           "move's moment: this proves nothing")
                                .arg(sinceFirstMove.elapsed())));
        LoadsSince loads(*player);
        const qint64 pressedAt = sinceFirstMove.elapsed();
        m_window->playNext();
        hold->release();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.spy().size() > 0, 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == 2 && holdmpv::sameFile(player->currentFile(), files.at(2)),
                 qPrintable(QStringLiteral("Next as the second file ended, %1 ms after the first move, went on to "
                                           "row %2, %3")
                                .arg(pressedAt)
                                .arg(m_window->playlist()->currentIndex() + 1)
                                .arg(player->currentFile())));
        QCOMPARE(loads.count(files.at(3)), 0);
    }

    // Two presses in that moment: the first is the move already on its way,
    // the second one more.
    void nextTwiceAsAFileEndsGoesOneFurther()
    {
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), data("clip_30s.mp4"), data("tone.opus"),
                                   data("color_160x90.mp4")};
        std::unique_ptr<holdmpv::BeforeNextFile> hold;
        playToTheEndOfRow(files, 0, 0, hold);
        if (QTest::currentTestFailed())
            return;
        m_window->playNext();
        m_window->playNext();
        hold->release();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), files.at(2)) && !player->isStarting(), 10000);
    }

    // Previous and Up pressed in that moment are meant in the file that
    // ended, at its end: Previous plays it again if it ran over 3 s, else
    // the file before it; Up goes to the file before it.
    void previousAsAFileEndsIsMeantInIt_data()
    {
        QTest::addColumn<QString>("ended");
        QTest::addColumn<double>("from");
        QTest::addColumn<bool>("up");
        QTest::addColumn<int>("row");   // where the list ends up: 0 the file before, 1 the one that ended
        QTest::newRow("Previous, long file") << data("clip_30s.mp4") << 28.0 << false << 1;
        // 2 s at 25 pictures a second: it ends at 1.96 s, not at the start of a
        // long last picture, so a limit lowered from 3 s shows.
        QTest::newRow("Previous, short file") << data("crop_mp4_clap.mp4") << 0.0 << false << 0;
        QTest::newRow("Up") << data("clip_30s.mp4") << 28.0 << true << 0;
    }

    void previousAsAFileEndsIsMeantInIt()
    {
        QFETCH(QString, ended);
        QFETCH(double, from);
        QFETCH(bool, up);
        QFETCH(int, row);
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), ended, data("tone.opus")};
        std::unique_ptr<holdmpv::BeforeNextFile> hold;
        playToTheEndOfRow(files, 1, from, hold);
        if (QTest::currentTestFailed())
            return;
        LoadsSince loads(*player);
        if (up)
            m_window->playPreviousItem();
        else
            m_window->playPrevious();
        hold->release();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.spy().size() > 0, 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == row && holdmpv::sameFile(player->currentFile(), files.at(row)),
                 qPrintable(QStringLiteral("went to row %1, %2; expected row %3")
                                .arg(m_window->playlist()->currentIndex() + 1)
                                .arg(player->currentFile())
                                .arg(row + 1)));
        QVERIFY2(player->position() < 5, qPrintable(QString::number(player->position())));
        QCOMPARE(loads.count(files.at(2)), 0);
    }

    // A film on a network drive: mpv closes its file as it ends, before it
    // says that it ended, and the drive takes its time to answer. Meanwhile
    // mpv reports that the time is gone (as on a busy computer, where the
    // closing waits for the processor: the long-file row above failed now
    // and then). A Previous pressed as the film ends plays it again: it
    // ended at its end, not at 0 s, which would count it as a file under
    // 3 s and go to the file before it. Pressed later, while the next file
    // is still on its way (a slow load), it goes back to the film too: the
    // file before the one named now, as at any other time.
    void previousAsAFilmEndsOnASlowDriveRestartsIt_data()
    {
        QTest::addColumn<int>("waitMs");   // from the list's move to the press
        QTest::newRow("at once") << 0;
        QTest::newRow("late in a slow load") << int(MainWindow::kMoveOnGraceMs) + 500;
    }

    void previousAsAFilmEndsOnASlowDriveRestartsIt()
    {
        QFETCH(int, waitMs);
        if (!slowdrive::available())
            QSKIP("A drive slow to close a file can be made on Linux only (SlowDrive.h)");
        const QString share = m_dir.path() + QStringLiteral("/Share");
        const QString film = share + QStringLiteral("/Film.mp4");
        QVERIFY(QDir().mkpath(share));
        QVERIFY(QFile::exists(film) || QFile::copy(data("clip_30s.mp4"), film));
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), film, data("tone.opus")};
        m_window->openFiles(files);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && !player->isIdle(), 10000);
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), film) && !player->isStarting()
                                     && player->duration() > 1,
                                 10000);
        player->seek(28);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 27.5 && !player->isSeeking(), 5000);
        slowdrive::Scope slow;
        slowdrive::holdClosing(share, 10000);
        holdmpv::TimeWatch mpvTime(*player);
        holdmpv::BeforeNextFile hold(*player);
        // The film ends, and mpv closes its file: the drive takes its time,
        // and mpv says meanwhile that the time is gone. The window reads it.
        QTRY_VERIFY_WITH_TIMEOUT(slowdrive::closingHeld() && mpvTime.gone(), 10000);
        QTest::qWait(200);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);   // mpv hasn't said it ended
        slowdrive::letGo();
        // mpv says it ended, and the window asks for the next file by itself.
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 2, 10000);
        QVERIFY(hold.reached());
        QVERIFY(player->isStarting());
        // The time shown is no longer the film's, which has ended: the bar
        // names the next file already.
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        QTRY_VERIFY2_WITH_TIMEOUT(time->text().startsWith(QStringLiteral("0:00 /")), qPrintable(time->text()), 2000);
        if (waitMs > 0) {
            QTest::qWait(waitMs);   // the next file still held back
            QVERIFY(player->isStarting());
        }
        LoadsSince loads(*player);
        m_window->playPrevious();
        hold.release();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.spy().size() > 0, 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == 1 && holdmpv::sameFile(player->currentFile(), film),
                 qPrintable(QStringLiteral("went to row %1, %2; expected row 2, the film again")
                                .arg(m_window->playlist()->currentIndex() + 1)
                                .arg(player->currentFile())));
        QVERIFY2(player->position() < 5, qPrintable(QString::number(player->position())));
        QCOMPARE(loads.count(files.at(2)), 0);
    }

    // The same film on the same slow drive, but the person moves on: Next,
    // or another file picked in the list, and then Previous at once, to go
    // back. mpv takes the film down and the drive takes its time to let go
    // of it, so the next file hasn't started yet. Previous goes back to the
    // film (the file before the one named now), and meanwhile the time
    // shown beside the next file's name is not the film's. Also when the
    // film had just run to its end, and the person pressed Next before mpv
    // said it ended.
    void previousRightAfterNextOnASlowDriveGoesBack_data()
    {
        QTest::addColumn<bool>("toTheEnd");   // the film ran to its end first
        QTest::addColumn<bool>("picked");     // the next file picked in the list, not Next
        QTest::newRow("Next") << false << false;
        QTest::newRow("picked") << false << true;
        QTest::newRow("Next as the film ended") << true << false;
        // mpv has told the time on, and the window hasn't read it yet at the
        // press, as on a busy computer: that report, of the film's time,
        // comes after the press, and mpv's word that the time is gone after
        // it (MpvPlayer, PropTimePos: no place kept while a file starts).
        QTest::newRow("Next, film time unread") << false << false;
    }

    void previousRightAfterNextOnASlowDriveGoesBack()
    {
        QFETCH(bool, toTheEnd);
        QFETCH(bool, picked);
        if (!slowdrive::available())
            QSKIP("A drive slow to close a file can be made on Linux only (SlowDrive.h)");
        const QString share = m_dir.path() + QStringLiteral("/Share");
        const QString film = share + QStringLiteral("/Film.mp4");
        QVERIFY(QDir().mkpath(share));
        QVERIFY(QFile::exists(film) || QFile::copy(data("clip_30s.mp4"), film));
        MpvPlayer *player = m_window->player();
        const QStringList files = {data("clip_160x90.mp4"), film, data("tone.opus")};
        m_window->openFiles(files);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && !player->isIdle(), 10000);
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), film) && !player->isStarting()
                                     && player->duration() > 1,
                                 10000);
        player->seek(toTheEnd ? 28 : 12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > (toTheEnd ? 27.5 : 11.5) && !player->isSeeking(), 5000);
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        slowdrive::Scope slow;
        slowdrive::holdClosing(share, 10000);
        holdmpv::TimeWatch mpvTime(*player);
        if (toTheEnd) {
            // The film ends, and mpv closes its file: the drive holds it,
            // and mpv hasn't said yet that the film ended.
            QTRY_VERIFY_WITH_TIMEOUT(slowdrive::closingHeld() && mpvTime.gone(), 10000);
            QTest::qWait(200);
            QCOMPARE(m_window->playlist()->currentIndex(), 1);
        }
        if (QByteArray(QTest::currentDataTag()) == "Next, film time unread")
            QVERIFY(mpvTime.untilNewTimeAfter(player->position()));
        if (picked)
            m_window->playRow(2);
        else
            m_window->playNext();
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        // mpv takes the film down, and the drive holds its file.
        QTRY_VERIFY_WITH_TIMEOUT(slowdrive::closingHeld() && mpvTime.gone(), 10000);
        QVERIFY(player->isStarting());
        // The time shown beside the next file's name is none of the film's:
        // waited for, so mpv's word that the time is gone has been read.
        QTRY_VERIFY2_WITH_TIMEOUT(time->text() == QStringLiteral("0:00 / 0:00") && player->position() == 0,
                                  qPrintable(QStringLiteral("time shown '%1', place %2 s")
                                                 .arg(time->text())
                                                 .arg(player->position())),
                                  2000);
        LoadsSince loads(*player);
        m_window->playPrevious();
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.spy().size() > 0, 10000);
        QTest::qWait(300);
        QVERIFY2(m_window->playlist()->currentIndex() == 1 && holdmpv::sameFile(player->currentFile(), film),
                 qPrintable(QStringLiteral("went to row %1, %2; expected row 2, the film again")
                                .arg(m_window->playlist()->currentIndex() + 1)
                                .arg(player->currentFile())));
        QVERIFY2(player->position() < 5, qPrintable(QString::number(player->position())));
        QCOMPARE(loads.count(files.at(2)), 0);
    }

    // A download that lacks its last few bytes: mpv's reader warns of a
    // "partial file" as it reads the end, but the film plays to within a
    // moment of its end, so nothing is said when it ends (MpvPlayer,
    // MPV_EVENT_END_FILE). Also when the person presses Next as it ends,
    // and the window reads that press before mpv's word that the film
    // ended, as on a busy computer: the place and length the film had at
    // the press count, not the next file's none (the window had said
    // "Nearly.mp4 ended early: the file is cut short"). On a drive slow to
    // close the film, a Next pressed before mpv says it ended is one mpv
    // takes while it waits, and it says the film was stopped. A download
    // that stopped half way is still called cut short.
    void wholeFilmThatWarnsIsNotCutShortAfterNext_data()
    {
        QTest::addColumn<bool>("half");        // only half the film is there
        QTest::addColumn<QString>("next");     // Next pressed as it ends: "", "busy", "slow drive"
        QTest::newRow("last bytes missing, ends on its own") << false << QString();
        QTest::newRow("last bytes missing, Next on a busy computer") << false << QStringLiteral("busy");
        // No Next at all: the film ends on its own while the window is busy,
        // and the window reads none of mpv's time between a place well
        // before the end and mpv's word that the film ended.
        QTest::newRow("last bytes missing, ends on its own on a busy computer") << false
                                                                             << QStringLiteral("busy, no press");
        QTest::newRow("last bytes missing, Next on a slow drive") << false << QStringLiteral("slow drive");
        // The window last read a place well before the end (more than half
        // a second), and mpv has told the time on to the end since, unread
        // as Next is pressed: the window reads it after the press, and only
        // then mpv's word that the film ended at its end. The film's place
        // is the later one, not the one at the press.
        QTest::newRow("last bytes missing, Next with the film's time unread") << false << QStringLiteral("time unread");
        QTest::newRow("last bytes missing, Next on a busy computer, slow drive") << false
                                                                              << QStringLiteral("busy, slow drive");
        QTest::newRow("half missing, ends on its own") << true << QString();
        QTest::newRow("half missing, Next on a busy computer") << true << QStringLiteral("busy");
        // mpv stopped at the cut and waits for the drive to close the file
        // as Next is pressed: it takes the press then, and says the film
        // was stopped, not that it ended. The film had ended on its own
        // before the press all the same (MpvPlayer::forgetLastFilesTime()).
        QTest::newRow("half missing, Next on a slow drive") << true << QStringLiteral("slow drive");
        // So too where mpv's own thread is late to the press (a busy
        // computer). Had the drive been let go at the press, mpv would find
        // the film closed before it took the press, and say that the film
        // ended (seen once, in a full run under load): the drive is let go
        // once mpv has taken the press.
        QTest::newRow("half missing, Next on a slow drive, mpv late to it") << true
                                                                            << QStringLiteral("late, slow drive");
        // So too where the window hadn't read, as Next was pressed, that
        // mpv had stopped the film (a busy computer).
        QTest::newRow("half missing, Next on a busy computer, slow drive") << true
                                                                          << QStringLiteral("busy, slow drive");
        // Next pressed while it still plays, before the cut (mpv's reader
        // has warned already): the person skipped it, it didn't end early.
        QTest::newRow("half missing, Next before the cut, slow drive") << true
                                                                       << QStringLiteral("before the cut, slow drive");
    }

    void wholeFilmThatWarnsIsNotCutShortAfterNext()
    {
        QFETCH(bool, half);
        QFETCH(QString, next);
        const bool slowDrive = next.endsWith(QStringLiteral("slow drive"));
        const bool busySlowDrive = next == QStringLiteral("busy, slow drive");
        const bool beforeCut = next == QStringLiteral("before the cut, slow drive");
        const bool noPress = next == QStringLiteral("busy, no press");
        const bool lateMpv = next == QStringLiteral("late, slow drive");
        if (slowDrive && !slowdrive::available())
            QSKIP("A drive slow to close a file can be made on Linux only (SlowDrive.h)");
        const QString share = m_dir.path() + QStringLiteral("/Share");
        const QString film = share + (half ? QStringLiteral("/Half.mp4") : QStringLiteral("/Nearly.mp4"));
        QVERIFY(QDir().mkpath(share));
        if (!QFile::exists(film)) {
            QVERIFY(QFile::copy(data("clip_30s.mp4"), film));
            QFile file(film);
            QVERIFY(file.open(QIODevice::ReadWrite));
            // Its index comes first. Without its last 256 bytes the last
            // picture (at 29.8 s) is gone and the one before is broken:
            // mpv warns, and plays to 29.6 s. Half of it plays to 15 s.
            QVERIFY(file.resize(half ? file.size() / 2 : file.size() - 256));
            // Cut short long ago, not a download still being written: mpv
            // ends it where it is cut short, on its own, busy window or
            // not. (One written to lately is held at that end for a look
            // at whether more comes: MpvPlayer::holdAtDownloadEdgeIfWritten().)
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        }
        MpvPlayer *player = m_window->player();
        // Said in the failure of a seek that didn't land as asked.
        const auto seekSeen = [](const MpvPlayer &p) {
            return (p.isSeeking() ? QStringLiteral("still seeking to %1 s") : QStringLiteral("landed at %1 s"))
                .arg(p.position(), 0, 'f', 3);
        };
        QStringList warnings;
        QObject scope;
        connect(player, &MpvPlayer::logMessage, &scope, [&warnings](const QString &, const QString &text) {
            if (text.contains(QStringLiteral("partial file")))
                warnings << text;
        });
        QSignalSpy incomplete(player, &MpvPlayer::fileIncomplete);
        QSignalSpy ended(player, &MpvPlayer::endOfFile);
        const bool timeUnread = next == QStringLiteral("time unread");
        if (timeUnread) {
            if (!m_hasVideo)
                QSKIP("mpv is held as it lets go of the film's picture: there is none without OpenGL");
            // mpv closes the film at once as it ends, so the press is taken
            // only after mpv's word that it ended (holdmpv::AsFileEnds).
            player->setMpvProperty(QStringLiteral("demuxer-thread"), false);
        }
#ifdef Q_OS_WIN
        // The graphics card's decoder gives up on the broken picture at the
        // cut, and mpv needs the window's thread to go on with another
        // decoder: held here, it never came to the film's end.
        if (!next.isEmpty())
            player->setMpvProperty(QStringLiteral("hwdec"), QStringLiteral("no"));
#endif
        const QStringList files = {data("clip_160x90.mp4"), film, data("tone.opus")};
        m_window->openFiles(files);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && !player->isIdle(), 10000);
        m_window->playRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), film) && !player->isStarting()
                                     && player->duration() > 1,
                                 10000);
        player->seek(half ? 12 : 28);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > (half ? 11.5 : 27.5) && !player->isSeeking(), 5000);
        // mpv's reader has read the end of the film, and warned.
        QTRY_VERIFY_WITH_TIMEOUT(!warnings.isEmpty(), 5000);
        LoadsSince loads(*player);
        slowdrive::Scope slow;
        if (slowDrive) {
            slowdrive::holdClosing(share, 10000);
            holdmpv::TimeWatch mpvTime(*player);
            if (beforeCut) {
                // Still playing, 3 s before the cut.
                QVERIFY2(!player->isPaused() && !mpvTime.gone() && player->position() < 13,
                         qPrintable(QString::number(player->position())));
            } else if (busySlowDrive) {
                // Before its end, as the window last read it: paused there,
                // so the window reads mpv's place before it gets busy. For
                // the whole film, well before (more than half a second):
                // only mpv's own word on where it ended shows that it
                // played to its end.
                player->pause();
                const double lastRead = half ? 14.0 : 28.0;
                player->seekTo(lastRead, true);
                QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && player->position() >= lastRead - 0.1,
                                          qPrintable(seekSeen(*player)), 5000);
                QTest::qWait(100);
                const double readAt = player->position();
                QVERIFY2(half || readAt < player->duration() - 0.5, qPrintable(QString::number(player->duration())));
                // The film plays on to where its data ends, and mpv closes
                // its file, held by the drive; the window, busy, reads none
                // of it.
                player->play();
                QElapsedTimer clock;
                clock.start();
                while (!(slowdrive::closingHeld() && mpvTime.gone()) && clock.elapsed() < 10000)
                    QThread::msleep(2);
                QVERIFY(slowdrive::closingHeld() && mpvTime.gone());
                QCOMPARE(player->position(), readAt);
            } else {
                // The film ends where its data does, and mpv closes its
                // file: the drive holds it, so mpv hasn't said yet that it
                // ended.
                QTRY_VERIFY_WITH_TIMEOUT(slowdrive::closingHeld() && mpvTime.gone(), 10000);
            }
            QCOMPARE(m_window->playlist()->currentIndex(), 1);
            std::optional<holdmpv::LateToCommands> late;
            if (lateMpv) {
                late.emplace(*player);
                QVERIFY(late->hold(300));
            }
            m_window->playNext();
            // mpv takes the press while the drive holds the film; only then
            // does the drive answer. (Let go at the press, it could answer
            // first, where mpv's thread was late to the press: mpv then
            // found the film closed, and said that it ended.)
            QVERIFY(holdmpv::untilTaken(*player));
            slowdrive::letGo();
        } else if (timeUnread) {
            // Well before its end, as the window last read it: paused
            // there, so the window reads mpv's place before it gets busy.
            player->pause();
            const double lastRead = 28.0;
            player->seekTo(lastRead, true);
            QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - lastRead) < 0.1, 5000);
            QTest::qWait(100);
            const double length = player->duration();
            QVERIFY2(lastRead < length - 0.5, qPrintable(QString::number(length)));
            auto *video = m_window->findChild<MpvVideoWidget *>();
            QVERIFY(video);
            // The film plays on to its end, but the window is busy: it reads
            // none of mpv's reports, and only draws the pictures mpv hands
            // it (mpv waits for each to be drawn, and its time stands still
            // meanwhile). mpv stops the film, and is held before it lets go.
            holdmpv::AsFileEnds hold(*player);
            player->play();
            QElapsedTimer clock;
            clock.start();
            while (!hold.unloading(5) && clock.elapsed() < 10000)
                video->repaint();
            QVERIFY(hold.unloading(0));
            // mpv reads its time once more as it waits there (a client of
            // its own that asks now has it then): the window's copy of it,
            // still unread, is the film's last time.
            holdmpv::TimeWatch mpvTime(*player);
            clock.restart();
            double mpvEnd = -1;
            while ((mpvEnd = mpvTime.last()) < 0 && clock.elapsed() < 5000)
                QThread::msleep(2);
            QVERIFY2(mpvEnd >= 0, "mpv didn't report its time while it waited at its hook");
            hold.goOn();
            QVERIFY(hold.reached());
            qInfo("Read last at %.3f s; mpv's last time, unread: %.3f s, of %.3f s", player->position(), mpvEnd,
                  length);
            QVERIFY2(std::abs(player->position() - lastRead) < 0.1, qPrintable(QString::number(player->position())));
            QVERIFY2(mpvEnd >= length - 0.5, qPrintable(QString::number(mpvEnd)));
            QCOMPARE(m_window->playlist()->currentIndex(), 1);
            m_window->playNext();
            QCOMPARE(m_window->playlist()->currentIndex(), 2);
            QVERIFY(player->isStarting());
            // The window reads mpv's last time of the film after the press;
            // mpv's word that the film ended comes after it.
            QTRY_VERIFY2_WITH_TIMEOUT(player->position() >= mpvEnd - 0.001,
                                      qPrintable(QString::number(player->position())), 2000);
            ended.clear();
            QTest::qWait(50);
            QVERIFY(ended.isEmpty());
            hold.release();
            // mpv says the film ended, at its end.
            QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), 5000);
            QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
            QVERIFY(holdmpv::sameFile(ended.first().at(1).toString(), film));
        } else if (!next.isEmpty()) {
            // Before its end, as the window last read it: paused there, so
            // the window reads mpv's place before it gets busy. For the
            // whole film, well before (more than half a second): the window
            // reads none of mpv's time after this, and only mpv's own word
            // on where it ended shows that it played to its end.
            player->pause();
            const double lastRead = half ? 14.0 : 28.0;
            // Half the film: on a Mac, Apple's hardware decoder fails on the
            // broken frame at the cut as mpv makes this seek, which then
            // never landed until the player sent it again
            // (MpvPlayer::seekAgainAfterFallback()).
            player->seekTo(lastRead, true);
            QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && player->position() >= lastRead - 0.1,
                                      qPrintable(seekSeen(*player)), 5000);
            QTest::qWait(100);
            qInfo("Read last at %.3f s", player->position());
            QVERIFY2(half || player->position() < player->duration() - 0.5,
                     qPrintable(QString::number(player->duration())));
            // The film plays on to its end, and mpv says it ended, but the
            // window is busy: the press of Next is read first, mpv's word
            // after it. With no press, the window reads that word next.
            player->play();
            QVERIFY(holdmpv::untilIdle(*player));
            QCOMPARE(m_window->playlist()->currentIndex(), 1);
            if (!noPress)
                m_window->playNext();
        }
        if (!next.isEmpty() && !timeUnread && !noPress) {   // timeUnread: seen above, while mpv was held
            QCOMPARE(m_window->playlist()->currentIndex(), 2);
            QVERIFY(player->isStarting());
        }
        // mpv says the film ended, and the next file plays.
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && loads.count(files.at(2)) > 0
                                     && holdmpv::sameFile(player->currentFile(), files.at(2)),
                                 20000);
        QTest::qWait(300);
        if (slowDrive) {
            // mpv took the press while the drive held the film: it says the
            // film was stopped.
            QList<MpvPlayer::EndReason> filmEnds;
            for (const QList<QVariant> &end : std::as_const(ended)) {
                if (holdmpv::sameFile(end.at(1).toString(), film))
                    filmEnds << end.at(0).value<MpvPlayer::EndReason>();
            }
            QCOMPARE(filmEnds, QList<MpvPlayer::EndReason>{MpvPlayer::EndReason::Stop});
        }
        const QString message = m_window->controls()->message();
        if (half && !beforeCut) {
            QCOMPARE(incomplete.count(), 1);
            QVERIFY2(message.contains(QStringLiteral("Half.mp4 ended early: the file is cut short")),
                     qPrintable(message));
        } else {
            QVERIFY2(incomplete.isEmpty(), qPrintable(QStringLiteral("said to be cut short; message '%1'").arg(message)));
            QVERIFY2(!message.contains(QStringLiteral("cut short")), qPrintable(message));
        }
    }

    void volumeIsRemembered()
    {
        m_window->setVolumeLevel(35);
        m_window.reset();
        init();
        QTRY_COMPARE(m_window->player()->volume(), 35.0);
        auto *slider = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QCOMPARE(slider->value(), 35);
        m_window->setVolumeLevel(100);
    }

    // Muted, the app was quit and opened again: still muted (the walk of 17
    // December came back to sound, only the level kept). Unmuted, it comes
    // back unmuted, also after an unmute by turning the volume up.
    void muteIsRemembered()
    {
        const auto loud = qScopeGuard([&] {
            if (m_window->player()->isMuteAsked())
                m_window->toggleMute();
            m_window->setVolumeLevel(100);
        });
        m_window->setVolumeLevel(40);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(m_window->player()->isMuted());
        m_window.reset();
        init();
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        QVERIFY(button);
        QTRY_VERIFY(m_window->player()->isMuted());
        QCOMPARE(button->accessibleName(), QStringLiteral("Unmute"));
        QCOMPARE(m_window->player()->volume(), 40.0);
        // Unmuted by a louder level: so it comes back.
        m_window->setVolumeLevel(45);
        QTRY_VERIFY(!m_window->player()->isMuted());
        m_window.reset();
        init();
        QTest::qWait(50);
        QVERIFY(!m_window->player()->isMuted());
        QVERIFY(!m_window->player()->isMuteAsked());
    }

    // Played to its end, a film waits on its last frame, which mpv starts a
    // frame short of the length (29.97 s of 30.0): the time read "0:29 /
    // 0:30" and the bar stopped short (the walk of 17 December). At the end
    // it reads the whole length, the bar full; short of the end it counts
    // whole seconds as ever, never ahead.
    void timeAtTheEndReadsTheWholeLength()
    {
        // A sound shorter than a second: "0:00 / 0:01", and all of it at the
        // end, not "0:00 / 0:00".
        {
            ControlBar bar;
            auto *label = bar.findChild<QLabel *>(QStringLiteral("TimeLabel"));
            QVERIFY(label);
            bar.setDuration(0.4);
            bar.setPosition(0.36);
            QCOMPARE(label->text(), QStringLiteral("0:00 / 0:01"));
            bar.setAtEnd(true);
            QCOMPARE(label->text(), QStringLiteral("0:01 / 0:01"));
        }
        MpvPlayer *player = m_window->player();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(time && seek);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        player->seek(29.4);
        QTRY_VERIFY2_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && !player->isAtEnd()
                                      && std::abs(player->position() - 29.4) < 0.1,
                                  qPrintable(QStringLiteral("at %1 s of %2").arg(player->position()).arg(player->duration())),
                                  5000);
        QTRY_COMPARE(time->text(), QStringLiteral("0:29 / 0:30"));   // not ahead
        QVERIFY(player->position() < player->duration());
        m_window->togglePlayPause();
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 5000);
        QVERIFY(player->position() < 30.0);   // the last frame starts short of the length
        QTRY_COMPARE(time->text(), QStringLiteral("0:30 / 0:30"));
        QCOMPARE(seek->value(), seek->maximum());
        // Back from the end: whole seconds again.
        player->seek(10.5);
        QTRY_COMPARE_WITH_TIMEOUT(time->text(), QStringLiteral("0:10 / 0:30"), 5000);
        QVERIFY(seek->value() < seek->maximum());
    }

    // The list's last file played to its end and waits on its last frame.
    // A click on the seek bar, or Left, took the picture back but left it
    // paused until Space (the walk of 17 December): it plays from there, as
    // a seek in a playing file does. Paused by the person and then taken to
    // the end, a seek back stays paused, as any paused seek does.
    void seekBackFromTheListsEndPlays()
    {
        MpvPlayer *player = m_window->player();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        // Left is pressed below, after some seconds: another window can have
        // taken the keyboard by then (it did under Wine).
        const auto left = [&] {
            QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
            QTest::keyClick(m_window.get(), Qt::Key_Left);
        };
        const auto toTheEnd = [&] {
            player->seek(29.3);
            QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && player->isPaused(), 5000);
            QVERIFY(player->playedToEnd());
        };
        toTheEnd();
        m_window->showControls();
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() / 2, seek->height() / 2));
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && !player->isAtEnd(),
                                  qPrintable(QStringLiteral("a click back from the end: %1 at %2 s")
                                                 .arg(player->isPaused() ? "paused" : "playing")
                                                 .arg(player->position())),
                                  3000);
        QVERIFY(player->position() > 12 && player->position() < 20);

        toTheEnd();
        left();
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && player->position() > 24 && player->position() < 27,
                                  qPrintable(QStringLiteral("Left at the end: %1 at %2 s")
                                                 .arg(player->isPaused() ? "paused" : "playing")
                                                 .arg(player->position())),
                                  3000);

        // Paused by the person, then to the end: back stays paused.
        // mpv pauses and lands before the window reads either, as on a busy
        // computer: mpv's word that it paused then comes after the landing
        // (MpvPlayer::endSeek()), and the window took the landing for one
        // in a playing file, which mpv would take on to its end. Paused on
        // the last frame, mpv never said the end (2 CI runs of 18 December
        // 2026). Held here without reading mpv's reports until it has.
        player->pause();
        player->seek(40);
        const auto mpvLandedPaused = [&] {
            return player->getMpvProperty(QStringLiteral("pause")).toBool()
                   && !player->getMpvProperty(QStringLiteral("seeking")).toBool()
                   && player->getMpvProperty(QStringLiteral("time-pos")).toDouble() > 29;
        };
        QElapsedTimer held;
        held.start();
        while (!mpvLandedPaused() && held.elapsed() < 5000)
            QThread::msleep(2);
        QVERIFY2(mpvLandedPaused(), "mpv never paused at the end");
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && !player->isSeeking(), 5000);
        QVERIFY(!player->playedToEnd());
        left();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isAtEnd() && !player->isSeeking(), 5000);
        QTest::qWait(200);
        QVERIFY(player->isPaused());
    }

    // Right pressed twice to the end of the list's last film, in MPEG-TS and
    // MPEG-PS: mpv, at the end by the first, has paused there as the second
    // lands. That is no pause of the person's: Left plays on from there, as
    // in an .mp4. It stayed paused until Space. (With the person's own pause,
    // it still does.)
    void leftFromTheEndOfARecordingPlaysOn_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("pausedByHand");
        QTest::newRow("MPEG-TS") << QStringLiteral("ts_sound_past_picture.ts") << false;
        QTest::newRow("MPEG-PS") << QStringLiteral("ps_gop10s.mpg") << false;
        QTest::newRow("MPEG-TS, paused by hand") << QStringLiteral("ts_sound_past_picture.ts") << true;
    }
    void leftFromTheEndOfARecordingPlaysOn()
    {
        QFETCH(QString, file);
        QFETCH(bool, pausedByHand);
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data(qPrintable(file))});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 9 && player->position() > 0, 10000);
        if (pausedByHand)
            QTest::keyClick(m_window.get(), Qt::Key_Space);
        player->seek(player->duration() - 7);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > player->duration() - 8, 5000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        // mpv pauses at the end, and then the last picture is sought (the
        // .mpg film's counted length is a few pictures short of its end).
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking() && !player->playedToEnd()
                                 && (player->isAtEnd() || player->position() > player->duration() - 0.25), 5000);
        const double end = player->position();
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() < end - 3, 5000);
        if (pausedByHand)
            QTest::qWait(200);
        else
            QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused(), 3000);
        QCOMPARE(player->isPaused(), pausedByHand);
    }

    // Right to the end of the list's last film, and Left at once: mpv, at the
    // end by the first, pauses there by itself as the second is on its way.
    // The film goes back and plays on. It stayed paused where Left took it.
    // In MPEG-TS, where the first seek back can also land on the end again.
    void leftRightAfterRightToTheEndPlaysOn()
    {
        MpvPlayer *player = m_window->player();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        // (Not once it is near its end: it could play on to it meanwhile.)
        QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
        m_window->openFiles({data("seek_gop10s.ts")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 20 && player->position() > 0, 10000);
        const double length = player->duration();
        player->seek(length - 3.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() > length - 4, 5000);
        keepTheKeys();
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        // Until mpv has paused, which the window hasn't read yet.
        QElapsedTimer waited;
        waited.start();
        while (!player->getMpvProperty(QStringLiteral("pause")).toBool() && waited.elapsed() < 5000)
            QThread::msleep(2);
        QTest::keyClick(m_window.get(), Qt::Key_Left);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isPaused() && !player->isSeeking() && player->position() > length - 4.8
                                      && player->position() < length - 3,
                                  qPrintable(QStringLiteral("%1 at %2 s of %3").arg(player->isPaused() ? "paused" : "playing")
                                                 .arg(player->position()).arg(length)),
                                  3000);
        QCOMPARE(time->text().section(QLatin1Char(' '), 0, 0), QStringLiteral("0:%1").arg(int(player->position())));
    }

    // Right and Left pressed as a film opens, before mpv can take a skip in
    // it: they count once it has opened. They were lost. A film that can't be
    // skipped through plays on from its start: such a skip, sent to mpv
    // before it has said what the file is, ends it.
    void skipsAsAFilmOpensCount()
    {
        MpvPlayer *player = m_window->player();
        const auto press = [&](int key, int after = 0) {
            QThread::msleep(after);
            QTest::keyClick(m_window.get(), Qt::Key(key));
        };
        const auto at = [&] { return qPrintable(QStringLiteral("%1 s").arg(player->position())); };
        QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
        m_window->openFiles({data("clip_30s_sound.mp4"), data("clip_30s.mp4"), data("raw_160x90.h264")});
        QVERIFY(player->isIdle());
        press(Qt::Key_Left);   // back from the start: still the start
        press(Qt::Key_Right, 130);
        press(Qt::Key_Right, 130);
        for (int i = 0; i < 5; ++i)
            press(Qt::Key_Right);   // held down: its repeats don't count
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && !player->isIdle() && player->position() > 0
                                 && !player->isSeeking(), 10000);
        QVERIFY2(player->position() >= 9.9 && player->position() < 12, at());

        // Taken back: by Left right after it, or by Previous (the first film
        // starts over). It began 5 s in.
        // (The keyboard is looked after before the film opens: it would have
        // opened by the time it is back.)
        for (const bool byPrevious : {false, true}) {
            keepTheKeys();
            m_window->playRow(0);
            press(Qt::Key_Right);
            if (byPrevious)
                m_window->playPrevious();
            else
                press(Qt::Key_Left);
            QVERIFY(player->isStarting());
            QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && player->position() > 0 && !player->isSeeking(), 10000);
            QVERIFY2(player->position() < 2, at());
        }

        // One pressed in a film that never opened isn't the next one's.
        keepTheKeys();
        m_window->playRow(0);
        press(Qt::Key_Right);
        m_window->playNext();
        press(Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(player->currentFile() == data("clip_30s.mp4") && !player->isStarting()
                                 && player->position() > 0 && !player->isSeeking(), 10000);
        QVERIFY2(player->position() >= 4.9 && player->position() < 7, at());

        keepTheKeys();
        m_window->playNext();
        press(Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(player->currentFile() == data("raw_160x90.h264") && !player->isStarting()
                                 && !player->isSeeking() && player->position() > 0.2, 10000);
        QVERIFY2(!player->isAtEnd() && !player->isPaused() && player->position() < 2, at());
    }

    // The time under the pointer, over the seek bar or dragging its handle,
    // shows above the bar, over the picture: as a tooltip it sat below the
    // pointer, right over the bar's own time and the name of what plays
    // (the walk of 17 December).
    void seekBarTimeTipLeavesTheTimeAndNameClear()
    {
        // The moves here are made up (QTest's, to a QWindow), and the
        // system's own pointer stays where it is. Resting over the window, it
        // could be reported there in the middle of the test, which took the
        // tip away (macOS, 30 December 2026): so it waits in the screen's
        // corner, and the player's window, which the test doesn't need, is
        // gone before it moves.
        m_window.reset();
        const QPoint corner = QGuiApplication::primaryScreen()->availableGeometry().bottomRight() - QPoint(20, 20);
        QCursor::setPos(corner);
        QTRY_COMPARE(QCursor::pos(), corner);
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setDuration(180);
        bar->setSeekable(true);
        bar->setPosition(20);
        bar->setNowPlaying(QStringLiteral("A film.mp4"), QStringLiteral("A film.mp4"));
        auto *seek = bar->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        auto *time = bar->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        auto *name = bar->findChild<QLabel *>(QStringLiteral("NowPlayingLabel"));
        QVERIFY(seek && time && name);
        QTRY_VERIFY(time->isVisible() && name->isVisible());
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QVERIFY(!host.frameGeometry().contains(QCursor::pos()));
        const auto tip = [] () -> QLabel * {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                auto *label = qobject_cast<QLabel *>(w);
                if (label && label->isVisible() && w->windowType() == Qt::ToolTip)
                    return label;
            }
            return nullptr;
        };
        const auto globalRect = [](const QWidget *w) { return QRect(w->mapToGlobal(QPoint(0, 0)), w->size()); };
        const auto clear = [&](const char *when) {
            QLabel *shown = tip();
            QVERIFY2(shown, when);
            const QRect at = shown->frameGeometry();
            QVERIFY2(!at.intersects(globalRect(time)) && !at.intersects(globalRect(name)),
                     qPrintable(QStringLiteral("%1: the tip '%2' at %3,%4 %5x%6 covers the time or the name")
                                    .arg(when, shown->text()).arg(at.x()).arg(at.y()).arg(at.width()).arg(at.height())));
            QVERIFY2(at.bottom() < globalRect(seek).top(), when);
        };
        // Over the time, and further right over the name.
        for (const int x : {seek->width() / 8, seek->width() / 3, seek->width() * 2 / 3}) {
            const QPoint hand = seek->mapTo(&host, QPoint(x, seek->height() / 2));
            QTest::mouseMove(window, hand);
            QTRY_VERIFY(tip());
            clear("hovering");
            QCOMPARE(tip()->text(), ControlBar::formatTime(qobject_cast<JumpSlider *>(seek)->valueAt(x) / 1000.0));
        }
        // Dragging the handle.
        QPoint hand = seek->mapTo(&host, QPoint(seek->width() / 6, seek->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        hand.rx() += 40;
        QTest::mouseMove(window, hand);
        QVERIFY(seek->isSliderDown());
        clear("dragging");
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        // Gone with the pointer off the bar, and with the bar.
        QTest::mouseMove(window, QPoint(500, 20));
        QTRY_VERIFY(!tip());
        QTest::mouseMove(window, hand);
        QTRY_VERIFY(tip());
        host.hide();
        QTRY_VERIFY(!tip());
    }

    // The walk of 18 December: with the pointer resting on the seek bar
    // as the next song started, the tip kept the time worked out from the
    // last song's length ("3:36" over a 2:30 song) until the mouse moved.
    // It follows the new length at once, with the pointer where it is; a
    // length that goes while the next file starts takes the tip with it,
    // and it is back with the new one.
    void seekBarTimeTipFollowsANewLength()
    {
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        host.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&host));
        bar->setDuration(240);
        bar->setSeekable(true);
        auto *seek = bar->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        QTRY_VERIFY(seek->isVisible() && seek->isEnabled());
        const auto tip = [] () -> QLabel * {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                auto *label = qobject_cast<QLabel *>(w);
                if (label && label->isVisible() && w->windowType() == Qt::ToolTip)
                    return label;
            }
            return nullptr;
        };
        const int x = seek->width() * 9 / 10;
        const QPoint onBar = seek->mapToGlobal(QPoint(x, seek->height() / 2));
        const auto timeThere = [&] { return ControlBar::formatTime(seek->valueAt(x) / 1000.0); };
        // The pointer itself (the system's), as a hand moves it: Qt is told
        // it came onto the bar and moved there, as the app reads it when the
        // length changes. The second move waits until Qt has read the first:
        // Windows makes one move of two that nobody has read, and there Qt
        // takes the move that comes in from outside the app's windows as
        // coming in only, so the bar heard of no move and showed no tip.
        const auto pointTo = [seek](QPoint at) {
            const QPoint first = at - QPoint(3, 0);
            QCursor::setPos(first);
            QTRY_COMPARE(QCursor::pos(), first);
            QTRY_COMPARE(seek->underMouse(), seek->rect().contains(seek->mapFromGlobal(first)));
            QCursor::setPos(at);
            QTRY_COMPARE(QCursor::pos(), at);
        };
        pointTo(onBar);
        QTRY_VERIFY(tip() && tip()->text() == timeThere());
        const QString before = tip()->text();   // about 3:36

        // The next song, its length known at once.
        bar->setDuration(150);
        QVERIFY(tip());
        QCOMPARE(tip()->text(), timeThere());
        QVERIFY(tip()->text() != before);   // about 2:15

        // The next, with no length while it starts: the bar is greyed,
        // and the tip goes with the old length. Back, it shows the new
        // one at once if Qt has told the bar the pointer is on it again,
        // else with the pointer's next move; never the old.
        bar->setDuration(0);
        QTRY_VERIFY(!tip());
        bar->setDuration(180);
        QTest::qWait(50);
        if (QLabel *shown = tip())
            QCOMPARE(shown->text(), timeThere());
        pointTo(onBar);
        QTRY_VERIFY(tip());
        QCOMPARE(tip()->text(), timeThere());
        QVERIFY(tip()->text() != before);   // about 2:42

        // Off the bar, a new length brings no tip.
        pointTo(host.mapToGlobal(QPoint(500, 20)));
        QTRY_VERIFY(!tip());
        bar->setDuration(240);
        QTest::qWait(50);
        QVERIFY(!tip());
    }

    // The wheel over the seek bar moves through the file, 5 s a notch as
    // Left and Right: forward away from you (also with macOS's natural
    // scrolling) and to the right sideways; a trackpad's small steps add
    // up to whole ones. The owner asked for "scrolling through video
    // forward and back"; the bar passed the wheel on to the volume.
    void wheelOverTheSeekBarSteps()
    {
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        auto *seek = bar->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        QSignalSpy steps(bar, &ControlBar::seekStepsRequested);
        const auto wheel = [&](QPoint angle, bool inverted, Qt::ScrollPhase phase = Qt::NoScrollPhase) {
            const QPointF at(seek->width() / 2.0, seek->height() / 2.0);
            QWheelEvent e(at, seek->mapToGlobal(at), QPoint(), angle, Qt::NoButton, Qt::NoModifier, phase,
                          inverted);
            QSpontaneKeyEvent::setSpontaneous(&e);
            QApplication::instance()->notify(seek, &e);
            return e.isAccepted();
        };
        // Nothing loaded: nothing to step through, and not the volume either.
        QVERIFY(wheel({0, 120}, false));
        QVERIFY(steps.isEmpty());

        bar->setDuration(180);
        bar->setSeekable(true);
        const auto took = [&](int expected) {
            QCOMPARE(steps.size(), 1);
            QCOMPARE(steps.takeFirst().first().toInt(), expected);
        };
        wheel({0, 120}, false);    // away from you: forward
        took(1);
        wheel({0, -240}, false);   // towards you, two notches at once
        took(-2);
        wheel({0, -120}, true);    // away from you, natural scrolling
        took(1);
        wheel({-120, 0}, false);   // to the right: forward
        took(1);
        wheel({120, 10}, true);    // to the left, mostly: back, whatever the scrolling
        took(-1);
        for (int i = 0; i < 3; ++i)
            wheel({0, 40}, false);   // a trackpad: small steps add up
        took(1);
        wheel({0, 60}, false);     // half a notch ahead...
        wheel({0, -60}, false);    // ...then the other way: counts from there
        QVERIFY(steps.isEmpty());
        wheel({0, -60}, false);
        took(-1);
        // A trackpad's glide after the fingers lift moves nothing.
        wheel({0, 120}, false, Qt::ScrollMomentum);
        wheel({0, 120}, false, Qt::ScrollMomentum);
        QVERIFY(steps.isEmpty());
    }

    // A click on the picture of a window behind another app's only brings
    // it forward, as in most apps: what plays goes on. The walk of 18
    // December found that click pausing the film (and, at the end of the
    // list, starting the last file again). The click can come before the
    // window is told it is the active one, or just after, as systems differ;
    // neither pauses. Once the window is the one in use, a click pauses as
    // ever.
    void aClickThatBringsTheWindowForwardDoesNotPause()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->position() > 0.2, 10000);
        QVERIFY(!player->isPaused());
        auto *picture = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(picture);
        const auto click = [&] { QTest::mouseClick(picture, Qt::LeftButton, {}, QPoint(20, 20)); };
        // A single click waits this long for a second one (fullscreen).
        const int clickWait = QApplication::doubleClickInterval() + 300;

        // Another app's window, the active one.
        QWidget other;
        other.setWindowTitle(QStringLiteral("Another app"));
        other.resize(300, 200);
        other.show();
        QVERIFY(QTest::qWaitForWindowExposed(&other));
        other.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&other));
        QVERIFY(!m_window->isActiveWindow());

        // The click before the window is told it is the active one.
        click();
        QTest::qWait(clickWait);
        QVERIFY2(!player->isPaused(), "a click on the window behind another app's paused the film");

        // Just after: the window was told first.
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        click();
        QTest::qWait(clickWait);
        QVERIFY2(!player->isPaused(), "the click that brought the window forward paused the film");

        // The window in use: a click pauses.
        click();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 3000);
    }

    // The wheel over the video turns the volume up when moved away from you,
    // as on the volume slider, also with macOS's natural scrolling, where Qt
    // reports the same movement with its sign turned round ("inverted").
    void wheelOverVideoFollowsTheWheel()
    {
        m_window->setVolumeLevel(50);
        auto *slider = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(slider);
        const QPointF at(m_window->width() / 2.0, m_window->height() / 2.0);
        auto wheel = [&](int dy, bool inverted) {
            QWheelEvent e(at, m_window->mapToGlobal(at), QPoint(), QPoint(0, dy), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, inverted);
            QApplication::sendEvent(m_window.get(), &e);
        };
        wheel(120, false);   // away from you
        QCOMPARE(slider->value(), 55);
        wheel(-120, true);   // away from you, natural scrolling
        QCOMPARE(slider->value(), 60);
        wheel(120, true);    // towards you, natural scrolling
        QCOMPARE(slider->value(), 55);
        wheel(-120, false);  // towards you
        QCOMPARE(slider->value(), 50);
        m_window->setVolumeLevel(100);
    }

    // The wheel over the volume slider and a narrow window's volume pop-up
    // turns the volume as over the video, 5 % a notch, and says the level;
    // over the seek bar it moves through the film instead (the owner's
    // "scrolling through video forward and back", 17 December). The walk of 11 December found the slider taking it
    // itself: 10 % a notch, the level unsaid, unlike everywhere else.
    void wheelOverTheControlsTurnsTheVolumeAsOverTheVideo()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        player->seek(15);   // mid-film, so the bar could move either way
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused() && !player->isSeeking()
                                     && std::abs(player->position() - 15) < 0.5, 5000);
        m_window->setVolumeLevel(50);
        m_window->showControls();
        auto *volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(volume && seek);
        QTRY_VERIFY(volume->isVisible() && seek->isVisible());
        QTRY_VERIFY(std::abs(seek->value() - 15000) < 500);

        systemWheel(volume, 120);   // away from you: louder
        QCOMPARE(volume->value(), 55);
        QTRY_COMPARE(player->volume(), 55.0);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 55 %"));
        systemWheel(volume, -120);
        systemWheel(volume, -120);
        QCOMPARE(volume->value(), 45);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 45 %"));
        // Not over the seek bar: there the wheel moves through the film, as
        // Left and Right do (wheelOverTheSeekBarSteps), and the volume stays.
        systemWheel(seek, -120);
        QCOMPARE(volume->value(), 45);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 10) < 0.5,
                                  qPrintable(QStringLiteral("wheel back over the seek bar: at %1 s")
                                                 .arg(player->position())),
                                  5000);
        systemWheel(seek, 120);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 15) < 0.5, 5000);
        QCOMPARE(volume->value(), 45);
        QVERIFY(player->isPaused());

        // A window too narrow for the slider: the pop-up's upright slider.
        // (Its size is remembered: the next test's window gets the old one.)
        const QSize wide = m_window->size();
        const auto widen = qScopeGuard([&] { m_window->resize(wide); });
        m_window->resize(560, m_window->height());
        QTRY_VERIFY(!volume->isVisible());
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *popup = m_window->findChild<QWidget *>(QStringLiteral("VolumePopup"));
        auto *upright = m_window->findChild<QSlider *>(QStringLiteral("VolumePopupSlider"));
        QVERIFY(button && popup && upright);
        QCursor::setPos(button->mapToGlobal(button->rect().center()));
        const QPointF mid(button->width() / 2.0, button->height() / 2.0);
        QEnterEvent enter(mid, mid, button->mapToGlobal(mid));
        QApplication::sendEvent(button, &enter);
        QTRY_VERIFY(popup->isVisible());
        QCursor::setPos(upright->mapToGlobal(upright->rect().center()));
        systemWheel(upright, 120);
        QCOMPARE(upright->value(), 50);
        QTRY_COMPARE(player->volume(), 50.0);
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 50 %"));
        m_window->setVolumeLevel(100);
    }

    // At 0 the volume button shows a muted speaker, but muting or unmuting
    // left the volume at 0: the walk of 11 December pressed it, and M, again
    // and again, and the sound never came back, nor the speaker's look. Now
    // both bring back the level that stood before (not one passed on the
    // way down to 0), and never less than 25 %, and unmute; a start at 0
    // comes back at 50 %. At any other level they mute and unmute as ever.
    void muteAtZeroBringsTheSoundBack()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->showControls();
        auto *volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        QAction *muteAction = nullptr;
        for (QAction *a : m_window->findChildren<QAction *>())
            if (a->text() == QStringLiteral("Mute"))
                muteAction = a;
        QVERIFY(volume && button && muteAction);
        QTRY_VERIFY(volume->isVisible() && button->isVisible());
        // A level stands once it is saved, a moment after the slider settles.
        // (Waited for by that, not by the time: on a crowded machine 700 ms
        // could go by in one long turn of the window, with the save still
        // due.)
        const auto saved = [] { return QSettings().value(QStringLiteral("playback/volume")).toDouble(); };
        m_window->setVolumeLevel(70);
        QTRY_COMPARE_WITH_TIMEOUT(saved(), 70.0, 10000);

        // Dragged down to 0, past every low level on the way.
        const int y = volume->height() / 2;
        QTest::mousePress(volume, Qt::LeftButton, {}, QPoint(volume->width() * 7 / 10, y));
        for (int x = volume->width() * 6 / 10; x > -20; x -= volume->width() / 10)
            QTest::mouseMove(volume, QPoint(x, y));
        QTest::mouseRelease(volume, Qt::LeftButton, {}, QPoint(-20, y));
        QCOMPARE(volume->value(), 0);
        QTRY_COMPARE(player->volume(), 0.0);
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(volume->value(), 70);
        QTRY_COMPARE(player->volume(), 70.0);
        QVERIFY(!player->isMuted());
        QCOMPARE(m_window->controls()->message(), QStringLiteral("Volume 70 %"));
        // From there the button mutes and unmutes, the level kept.
        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_VERIFY(player->isMuted());
        QCOMPARE(volume->value(), 70);
        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_VERIFY(!player->isMuted());

        // Muted, then down to 0: M brings the sound back, unmuted, and the
        // menu's Mute isn't left ticked.
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTRY_VERIFY(muteAction->isChecked());
        m_window->setVolumeLevel(0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(volume->value(), 70);
        QTRY_VERIFY(!player->isMuted());
        QTRY_COMPARE(player->volume(), 70.0);
        QVERIFY(!muteAction->isChecked());
        // At 0 and not muted, M too, and its tick stays off.
        m_window->setVolumeLevel(0);
        QTRY_COMPARE(player->volume(), 0.0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(volume->value(), 70);
        QTest::qWait(100);   // mpv's word that it isn't muted would come by now
        QVERIFY(!muteAction->isChecked());
        QVERIFY(!player->isMuted());

        // A low level that stood: it comes back at 25 %, to be heard.
        m_window->setVolumeLevel(10);
        QTRY_COMPARE_WITH_TIMEOUT(saved(), 10.0, 10000);
        m_window->setVolumeLevel(0);
        QTRY_COMPARE_WITH_TIMEOUT(saved(), 0.0, 10000);   // 0 is saved too
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(volume->value(), 25);
        // The level it came back at is saved, as any other: the next start
        // has it, not the 0 before it.
        QTRY_COMPARE_WITH_TIMEOUT(saved(), 25.0, 10000);
        m_window.reset();
        init();
        volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QCOMPARE(volume->value(), 25);

        // Left at 0 when the player closed: the next start comes back at 50 %.
        m_window->setVolumeLevel(0);
        m_window.reset();
        init();
        volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QCOMPARE(volume->value(), 0);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(volume->value(), 50);
        m_window->setVolumeLevel(100);
    }

    // The walk of 16 December, on Windows: M, then a click on the volume
    // slider at about 20 %. The sound came back at 20 %, but "Muted" stayed
    // on the bar for the rest of its second; after Ctrl+Up, a click left
    // "Volume 75 %" there likewise. A volume message still showing says the
    // level as the slider set it (the slider alone says no new one).
    void volumeMessageFollowsTheSlider()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->showControls();
        ControlBar *bar = m_window->controls();
        auto *volume = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        QTRY_VERIFY(volume->isVisible());
        m_window->setVolumeLevel(70);
        QTRY_COMPARE(player->volume(), 70.0);
        const auto unmuted = qScopeGuard([&] { player->setMuted(false); m_window->setVolumeLevel(100); });
        const int y = volume->height() / 2;

        QTest::keyClick(m_window.get(), Qt::Key_M);
        QCOMPARE(bar->message(), QStringLiteral("Muted"));
        QTRY_VERIFY(player->isMuted());
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() / 5, y));
        const int low = volume->value();
        QVERIFY2(low > 0 && low < 50, qPrintable(QString::number(low)));
        QTRY_VERIFY(!player->isMuted());
        // Within the second the message lasts (it may have just ended).
        const QString afterMute = bar->message();
        QVERIFY2(afterMute == QStringLiteral("Volume %1 %").arg(low) || afterMute.isEmpty(),
                 qPrintable(afterMute));
        QTRY_VERIFY(bar->message().isEmpty());

        QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
        const QString up = QStringLiteral("Volume %1 %").arg(low + 5);
        QCOMPARE(bar->message(), up);
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() * 4 / 5, y));
        const int high = volume->value();
        QVERIFY2(high > 50, qPrintable(QString::number(high)));
        QCOMPARE(bar->message(), QStringLiteral("Volume %1 %").arg(high));
        QVERIFY2(bar->shownMessage().endsWith(QStringLiteral("%1 %").arg(high)), qPrintable(bar->shownMessage()));
    }

    // The second look at #476, the Windows walk of 16 December: M, then
    // within about 20 ms a click on the volume slider, Ctrl+Up or a turn of
    // the wheel, left the player muted, as if the second press had come
    // first: the window took whether to unmute from mpv's last report, and
    // mpv had not yet reported the mute. Here every press comes before the
    // window reads any of mpv's reports, as on a busy computer: the sound,
    // the slider, the bar's words, the button and the menu's tick end as the
    // last press left them, and none of them says an older state on the way
    // (mpv's late reports of the presses before, or of the state before
    // them).
    void muteAndVolumeFollowTheLastPress_data()
    {
        QTest::addColumn<bool>("startMuted");
        QTest::addColumn<QStringList>("presses");
        QTest::addColumn<bool>("muted");   // as the last press leaves it
        QTest::addColumn<int>("level");    // -1: where the slider's click put it
        QTest::addColumn<int>("startLevel");
        const auto row = [](const char *name, bool startMuted, const QStringList &presses, bool muted, int level,
                            int startLevel = 70) {
            QTest::newRow(name) << startMuted << presses << muted << level << startLevel;
        };
        row("M, Ctrl+Up", false, {"M", "up"}, false, 75);
        row("M, wheel", false, {"M", "wheel"}, false, 75);
        row("M, slider", false, {"M", "low"}, false, -1);
        row("M, M", false, {"M", "M"}, false, 70);
        row("M, M, M", false, {"M", "M", "M"}, true, 70);
        row("M, slider, M", false, {"M", "low", "M"}, true, -1);
        row("muted: slider, M", true, {"high", "M"}, true, -1);
        row("muted: Ctrl+Up, M", true, {"up", "M"}, true, 75);
        row("muted: M, Ctrl+Down", true, {"M", "down"}, false, 65);
        row("Ctrl+Up six times", false, {"up", "up", "up", "up", "up", "up"}, false, 100);
        row("wheel six times, M", false, {"wheel", "wheel", "wheel", "wheel", "wheel", "wheel", "M"}, true, 100);
        // From 100, the level a player starts at: mpv's late report of 100
        // is not the level last asked (95), and the slider stays at 95.
        row("at 100: Ctrl+Down", false, {"down"}, false, 95, 100);
    }

    void muteAndVolumeFollowTheLastPress()
    {
        QFETCH(bool, startMuted);
        QFETCH(QStringList, presses);
        QFETCH(bool, muted);
        QFETCH(int, level);
        QFETCH(int, startLevel);
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle(), 10000);
        m_window->showControls();
        ControlBar *bar = m_window->controls();
        auto *volume = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QAction *muteAction = nullptr;
        for (QAction *a : m_window->findChildren<QAction *>())
            if (a->text() == QStringLiteral("Mute"))
                muteAction = a;
        QVERIFY(volume && button && video && muteAction);
        QTRY_VERIFY(volume->isVisible());
        m_window->setVolumeLevel(startLevel);
        QTRY_COMPARE(player->volume(), double(startLevel));
        if (startMuted) {
            QTest::keyClick(m_window.get(), Qt::Key_M);
            QTRY_VERIFY(player->isMuted());
            QTRY_VERIFY(muteAction->isChecked());
        }
        QTRY_VERIFY_WITH_TIMEOUT(bar->message().isEmpty(), 3000);
        m_window->showControls();

        // Every press, one after another, with none of mpv's reports read
        // between them: QTest's keys and clicks and this wheel are handled
        // at once, without the event loop, where those reports are read.
        const int y = volume->height() / 2;
        for (const QString &press : std::as_const(presses)) {
            if (press == QLatin1String("M"))
                QTest::keyClick(m_window.get(), Qt::Key_M);
            else if (press == QLatin1String("up"))
                QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
            else if (press == QLatin1String("down"))
                QTest::keyClick(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
            else if (press == QLatin1String("wheel"))
                systemWheel(video, 120);
            else if (press == QLatin1String("low"))
                QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() / 5, y));
            else if (press == QLatin1String("high"))
                QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() * 4 / 5, y));
        }
        if (level < 0) {
            level = volume->value();
            QVERIFY2(level > 0 && level != startLevel, qPrintable(QString::number(level)));
        }

        // From the last press on, and while mpv's reports of all of them
        // come in: what the window shows is what the last press left.
        const QString words = muted ? QStringLiteral("Muted") : QStringLiteral("Volume %1 %").arg(level);
        const QString buttonName = muted ? QStringLiteral("Unmute") : QStringLiteral("Mute");
        QStringList wrong;
        QCOMPARE(bar->message(), words);
        const auto look = [&] {
            const QString seen = QStringLiteral("bar \"%1\", slider %2, button \"%3\", menu %4")
                                     .arg(bar->message())
                                     .arg(volume->value())
                                     .arg(button->accessibleName())
                                     .arg(muteAction->isChecked() ? "ticked" : "not ticked");
            const bool right = (bar->message() == words || bar->message().isEmpty())
                               && volume->value() == level && button->accessibleName() == buttonName
                               && muteAction->isChecked() == muted;
            if (!right && (wrong.isEmpty() || wrong.last() != seen))
                wrong << seen;
        };
        look();
        // First read after the presses, as on a busy computer: mpv's report
        // of the state before them, sent before it had them.
        emit player->volumeChanged(double(startLevel));
        emit player->mutedChanged(startMuted);
        look();
        everyturn::Watch(look).wait(250);   // mpv reports within milliseconds
        QVERIFY2(wrong.isEmpty(), qPrintable(QStringLiteral("expected %1 at %2 %, saw: %3")
                                                 .arg(muted ? "muted" : "unmuted")
                                                 .arg(level)
                                                 .arg(wrong.join(QStringLiteral("; ")))));
        // And the sound itself, once mpv has done all it was asked.
        QTRY_COMPARE(player->isMuted(), muted);
        QTRY_COMPARE(player->volume(), double(level));
        QTest::qWait(50);
        QCOMPARE(player->isMuted(), muted);
        QCOMPARE(player->volume(), double(level));
        player->setMuted(false);
        m_window->setVolumeLevel(100);
    }

    // Muted or set to a level some other way than by the window, as by an
    // mpv option at the start (--mpv-option mute=yes): mpv's report of it
    // counts in full, though the window never asked for it. The bar and the
    // menu say so, a level above 0 unmutes, and M mutes again (the review
    // of #478: such a mute was taken for a late report and left unsaid).
    void muteAndLevelSetAsMpvOptionsCount()
    {
        MpvPlayer *player = m_window->player();
        m_window->showControls();
        ControlBar *bar = m_window->controls();
        auto *volume = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        QAction *muteAction = nullptr;
        for (QAction *a : m_window->findChildren<QAction *>())
            if (a->text() == QStringLiteral("Mute"))
                muteAction = a;
        QVERIFY(volume && button && muteAction);
        const auto loud = qScopeGuard([&] { m_window->setVolumeLevel(100); });

        player->setMpvProperty(QStringLiteral("mute"), QStringLiteral("yes"));
        QTRY_VERIFY(player->isMuted());
        QTRY_COMPARE(button->accessibleName(), QStringLiteral("Unmute"));
        QVERIFY(muteAction->isChecked());
        m_window->setVolumeLevel(60);
        QTRY_VERIFY(!player->isMuted());
        QCOMPARE(button->accessibleName(), QStringLiteral("Mute"));

        player->setMpvProperty(QStringLiteral("volume"), QStringLiteral("40"));
        QTRY_COMPARE(player->volume(), 40.0);
        QTRY_COMPARE(volume->value(), 40);
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTest::qWait(50);
        QVERIFY(player->isMuted());
        QCOMPARE(button->accessibleName(), QStringLiteral("Unmute"));
        QVERIFY(muteAction->isChecked());
    }

    // The same once the window has asked for a mute itself: M, then an
    // option of mute=no. The option takes the place of the window's ask, so
    // mpv's report of it counts: the bar and the menu say unmuted, and M
    // mutes again (with the ask kept, the button and tick stayed muted).
    void muteSetAsAnMpvOptionAfterMCounts()
    {
        MpvPlayer *player = m_window->player();
        m_window->showControls();
        ControlBar *bar = m_window->controls();
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        QAction *muteAction = nullptr;
        for (QAction *a : m_window->findChildren<QAction *>())
            if (a->text() == QStringLiteral("Mute"))
                muteAction = a;
        QVERIFY(button && muteAction);

        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QCOMPARE(button->accessibleName(), QStringLiteral("Unmute"));
        QVERIFY(muteAction->isChecked());

        player->setMpvProperty(QStringLiteral("mute"), QStringLiteral("no"));
        QTRY_VERIFY(!player->isMuted());
        QTRY_COMPARE(button->accessibleName(), QStringLiteral("Mute"));
        QVERIFY(!muteAction->isChecked());
        QTest::keyClick(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
        QTest::qWait(50);
        QVERIFY(player->isMuted());
        QCOMPARE(button->accessibleName(), QStringLiteral("Unmute"));
        QVERIFY(muteAction->isChecked());
    }

    void seekBarClickJumps()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        player->pause();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek && seek->isEnabled());
        QTRY_VERIFY(seek->maximum() > 25000);
        m_window->showControls();
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() * 3 / 4, seek->height() / 2));
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 19 && player->position() < 26, 5000);

        // A report of the old place already waiting to be read when the
        // click comes, as mpv's often is on a busy computer: the click still
        // takes the playback where it points (from #294).
        const double before = player->position();
        QMetaObject::invokeMethod(player, [player, before] { emit player->positionChanged(before); },
                                  Qt::QueuedConnection);
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() / 4, seek->height() / 2));
        QTRY_VERIFY2_WITH_TIMEOUT(player->position() > 4 && player->position() < 11,
                                  qPrintable(QStringLiteral("at %1 s, from %2 s").arg(player->position()).arg(before)),
                                  5000);
    }

    // Paused, the last 0.25 s of the list's last file count as its end, and
    // the seek bar then stands at its right end: in a short clip, further from
    // a click there than its handle reaches. The click stays where it was
    // made. (It counted as one beside the handle, a page back: the clip went
    // to its start.)
    void aClickNearTheEndOfAShortClipStaysThere()
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("bars_letterbox.mp4")});   // 6 s
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 5.9, 10000);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        m_window->showControls();
        auto *bar = m_window->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(bar && bar->isEnabled());
        const auto at = [&](double seconds) {
            int x = 0;
            while (x < bar->width() && bar->valueAt(x) < seconds * 1000)
                ++x;
            return QPoint(x, bar->height() / 2);
        };
        QTest::mouseClick(bar, Qt::LeftButton, {}, at(3));
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 3) < 0.2, 5000);
        const QPoint nearTheEnd = at(5.8);
        const int clicked = bar->valueAt(nearTheEnd.x());   // held, the handle is drawn larger
        QTest::mousePress(bar, Qt::LeftButton, {}, nearTheEnd);
        QVERIFY(bar->isSliderDown());
        QCOMPARE(bar->sliderPosition(), clicked);
        QTest::mouseRelease(bar, Qt::LeftButton, {}, nearTheEnd);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking(), 5000);
        QVERIFY2(std::abs(player->position() - 5.8) < 0.1, qPrintable(QString::number(player->position())));
    }

    // Playing, the seek bar gets a new level with every frame of the video
    // (up to 120 a second), and each drawing of it is a pass over the whole
    // window, and a new copy of the controls laid over a picture that mpv
    // draws straight to the screen (MpvVideoWidget). Its handle is drawn
    // only when it moves to another pixel, ten times a second at most, and
    // soon where it stops.
    void seekBarDrawsItsHandleOnlyWhenItMoves()
    {
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setSeekable(true);
        bar->setDuration(600);
        bar->setPosition(60);
        auto *seek = bar->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek && seek->isVisible());
        QVERIFY2(seek->width() > 300, qPrintable(QString::number(seek->width())));
        PaintCount paints(seek);
        QTest::qWait(300);

        // Ten minutes long, a hundredth of a second at a time for half a
        // second: the handle moves a pixel at most.
        paints.count = 0;
        for (int i = 1; i <= 50; ++i) {
            bar->setPosition(60 + i * 0.01);
            QTest::qWait(10);
        }
        QTest::qWait(150);
        QVERIFY2(paints.count <= 1, qPrintable(QStringLiteral("drawn %1 times").arg(paints.count)));

        // Six seconds long, 120 new levels a second: the handle moves at
        // almost every one, and is drawn ten times a second.
        bar->setDuration(6);
        bar->setPosition(0);
        QTest::qWait(300);
        paints.count = 0;
        QElapsedTimer clock;
        clock.start();
        double at = 0;
        while (clock.elapsed() < 1000) {
            at += 1.0 / 120;
            bar->setPosition(at);
            QTest::qWait(8);
        }
        QVERIFY2(paints.count >= 5 && paints.count <= 12,
                 qPrintable(QStringLiteral("drawn %1 times in a second").arg(paints.count)));
        // Where it stops, it is drawn soon.
        const int before = paints.count;
        bar->setPosition(5);
        QTRY_VERIFY_WITH_TIMEOUT(paints.count > before, 300);
    }

    // FFmpeg can't seek in some formats (raw H.264 and HEVC, Flash .swf,
    // id's .roq, RealAudio 1.0; MediaLength.h, seekingFor()): any seek, even
    // back to the start, ended playback then and there. One arrow key froze
    // the picture, paused, under a time like "0:06 / 0:00", and Play after
    // the end did nothing. In them, the keys leave the file playing and say
    // why, the seek bar takes no click or drag, an unknown length or time
    // shows as "–:––", and Play after the end plays the file again.
    void keysLeaveAFileThatCantSeekPlaying()
    {
        MpvPlayer *player = m_window->player();
        auto *controls = m_window->findChild<ControlBar *>();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(controls && time);
        m_window->openFiles({data("raw_160x90.h264")});   // 10 s, no length
        // A moment for mpv to say the file's format, as a user's first key
        // would come.
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->position() > 0.8, 10000);
        QCOMPARE(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("–:––"));
        const QList<QKeySequence> keys = {QKeySequence(Qt::Key_Right), QKeySequence(Qt::Key_Left),
                                          QKeySequence(Qt::SHIFT | Qt::Key_Right)};
        for (const QKeySequence &key : keys) {
            const double before = player->position();
            QTest::keySequence(m_window.get(), key);
            QCOMPARE(controls->message(), QStringLiteral("This file can't be skipped through"));
            QTest::qWait(600);
            QVERIFY2(!player->isPaused() && !player->isAtEnd(), qPrintable(key.toString()));
            // Played on from where it was: no jump, no stop.
            QVERIFY2(player->position() > before + 0.2 && player->position() < before + 2,
                     qPrintable(QStringLiteral("%1: %2 s, then %3 s").arg(key.toString()).arg(before).arg(player->position())));
        }
        // To the end, then Play: the file plays again from its start.
        setSpeed(player, 4);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QVERIFY(player->isPaused());
        setSpeed(player, 1);
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && !player->isAtEnd() && player->position() > 0.3
                                     && player->position() < 3, 10000);
        const double again = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > again + 0.3, 5000);
    }

    void seekBarOfAFileThatCantSeekTakesNoClick()
    {
        MpvPlayer *player = m_window->player();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        // 10 s; its length grows as it plays, a second or two ahead.
        m_window->openFiles({data("flash_160x96.swf")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->position() > 0.8, 10000);
        QTRY_VERIFY(seek->maximum() > 0);
        QVERIFY(seek->isEnabled());   // it shows how far the file has played
        QCOMPARE(seek->toolTip(), QStringLiteral("This file can't be skipped through"));
        m_window->showControls();
        double before = player->position();
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() * 9 / 10, seek->height() / 2));
        // The bar didn't jump to the click (to snap back a moment later).
        QVERIFY2(seek->sliderPosition() < seek->maximum() * 0.8,
                 qPrintable(QStringLiteral("%1 of %2").arg(seek->sliderPosition()).arg(seek->maximum())));
        QTest::qWait(600);
        QVERIFY2(!player->isPaused() && !player->isAtEnd() && player->position() > before + 0.2
                     && player->position() < before + 2,
                 qPrintable(QStringLiteral("click: %1 s, then %2 s").arg(before).arg(player->position())));
        before = player->position();
        QTest::mousePress(seek, Qt::LeftButton, {}, QPoint(seek->width() / 2, seek->height() / 2));
        QTest::mouseMove(seek, QPoint(seek->width() / 10, seek->height() / 2));
        QVERIFY(!seek->isSliderDown());
        QTest::mouseRelease(seek, Qt::LeftButton, {}, QPoint(seek->width() / 10, seek->height() / 2));
        QTest::qWait(600);
        QVERIFY2(!player->isPaused() && !player->isAtEnd() && player->position() > before + 0.2
                     && player->position() < before + 2,
                 qPrintable(QStringLiteral("drag: %1 s, then %2 s").arg(before).arg(player->position())));
    }

    void clockThatStandsStillShowsUnknown()
    {
        // RealAudio 1.0 (".ra" 0xfd, 14.4 sound with no packets): mpv's time
        // stays at about -0.2 s while the sound plays, and its length is no
        // place on that clock. Not a frozen "0:00 / 0:06", and one arrow key
        // stopped it dead.
        MpvPlayer *player = m_window->player();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        m_window->openFiles({data("tone_ra144_v1.ra")});   // 6 s
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isStarting(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(time->text(), QStringLiteral("–:–– / –:––"), 3000);
        QTest::qWait(1000);
        QCOMPARE(time->text(), QStringLiteral("–:–– / –:––"));
        QVERIFY(!player->isPaused() && !player->isAtEnd());
        QVERIFY(!player->canSeek());
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTest::qWait(600);
        QVERIFY(!player->isPaused() && !player->isAtEnd());
        QCOMPARE(time->text(), QStringLiteral("–:–– / –:––"));
        // A file that can seek, next: its times again.
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("0:30"), 10000);
        QVERIFY(!time->text().contains(QStringLiteral("–")));
    }

    void oldRealAudioOtherSoundPlaysAgainAfterItsEnd()
    {
        // A bare RealAudio 2 file with 28.8 sound (".ra" 0xfd, header
        // version 4; 5.76 s): unlike 14.4, its clock runs and it states its
        // length, but FFmpeg can't seek in it, nor can the app's stream it
        // is read through (RealAudio1.h). Its seek bar took clicks that did
        // nothing, and Play after its end, a seek to the start, left it
        // there. Now the bar takes no click, the keys say why, its time
        // shows, and Play after the end plays it again from its start.
        MpvPlayer *player = m_window->player();
        auto *controls = m_window->findChild<ControlBar *>();
        auto *seek = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(controls && seek && time);
        m_window->openFiles({data("noise_ra288_v4.ra")});
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->position() > 0.8, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->canSeek(), 3000);
        QVERIFY(player->clockRuns());
        QCOMPARE(seek->toolTip(), QStringLiteral("This file can't be skipped through"));
        QVERIFY2(!time->text().contains(QStringLiteral("–")), qPrintable(time->text()));
        m_window->showControls();
        double before = player->position();
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() * 9 / 10, seek->height() / 2));
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QCOMPARE(controls->message(), QStringLiteral("This file can't be skipped through"));
        QTest::qWait(400);
        QVERIFY2(!player->isPaused() && !player->isAtEnd() && player->position() > before + 0.1
                     && player->position() < before + 1.5,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(player->position())));
        // To the end, then Play: the file plays again from its start.
        setSpeed(player, 4);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd() && player->isPaused(), 10000);
        setSpeed(player, 1);
        QTest::keyClick(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused() && !player->isAtEnd() && player->position() > 0.2
                                     && player->position() < 2.5,
                                 10000);
        before = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > before + 0.3, 5000);
        QVERIFY(!player->canSeek());
    }

    void soundAloneIn144SkipsWithTheArrowKeys()
    {
        // RealMedia with RealAudio 14.4 sound alone, as FFmpeg writes it (8 s,
        // a tone a second), written to a pipe: its header states an hour.
        // FFmpeg stamped all its sound 0:00, so mpv's clock stood still and
        // any skip ended it: it showed "–:–– / –:––" and the arrow keys did
        // nothing. Read with its sound's times put right (Ra144TimeFix.h),
        // it shows its own length and its time, and the arrow keys skip 5 s
        // there and back, its sound going on from where each lands.
        MpvPlayer *player = m_window->player();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        m_window->openFiles({data("tone_steps_ra144_piped.rm")});   // 8 s, "1:00:00"
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isStarting(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("0:08"), 3000);
        QVERIFY(player->canSeek() && player->clockRuns());
        QTRY_VERIFY_WITH_TIMEOUT(
            player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.2, 3000);   // started, so it stays paused
        player->pause();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 3000);
        player->seek(0.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() < 0.2, 3000);
        // Right: to 5 s, then Left: back to 0 s, then Right again, paused.
        // (Paused, mpv's time in a file of sound alone stands up to 0.16 s
        // short of the place skipped to while its sound output holds what
        // comes next: with an MP3 too.)
        for (const auto &[key, to] : {std::pair{Qt::Key_Right, 5.0}, {Qt::Key_Left, 0.0}, {Qt::Key_Right, 5.0}}) {
            QTest::keyClick(m_window.get(), key);
            QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - to) < 0.2,
                                      qPrintable(QStringLiteral("at %1 s, not %2 s").arg(player->position()).arg(to)),
                                      3000);
            QVERIFY(player->isPaused() && !player->isAtEnd());
            QVERIFY(player->canSeek() && player->clockRuns());
            QCOMPARE(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("0:08"));
        }
        // Its sound goes on from there, its time with it.
        player->play();
        QVariant sound;
        QTRY_VERIFY2_WITH_TIMEOUT((sound = player->getMpvProperty(QStringLiteral("audio-pts"))).isValid()
                                      && sound.toDouble() > 5.3,
                                  qPrintable(QStringLiteral("sound at %1").arg(sound.toString())), 3000);
        QVERIFY2(sound.toDouble() < 6.5, qPrintable(QStringLiteral("sound at %1").arg(sound.toString())));
        QVERIFY(!player->isAtEnd());
    }

    void realVideoWith144SoundSkipsWithItsSound()
    {
        // RealVideo with RealAudio 14.4 sound, written to a pipe: its header
        // states an hour, like the RealAudio above, but it has a picture,
        // so it seeks and shows its times (a stated length, wrong as it is,
        // is the file's own). FFmpeg stamped all its sound 0:00, so after
        // an arrow key the sound was gone for good; the app now reads it
        // with the sound stamped right (Ra144TimeFix.h).
        MpvPlayer *player = m_window->player();
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        m_window->openFiles({data("rv10_ra144_piped.rm")});   // 8 s, "1:00:00"
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isStarting(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("1:00:00"), 3000);
        QTest::qWait(300);   // its format and tracks known by now
        QVERIFY(player->canSeek() && player->clockRuns());
        QCOMPARE(time->text().section(QStringLiteral(" / "), 1), QStringLiteral("1:00:00"));
        // From the start, paused, so the 3 s of sound after the skip can't
        // run out before they are looked at on a busy machine.
        // Read whole ahead of play: FFmpeg wrote it with no index
        // (LocalStreams.h).
        QTRY_VERIFY_WITH_TIMEOUT(
            player->getMpvProperty(QStringLiteral("demuxer-cache-state")).toMap().value(QStringLiteral("eof")).toBool(),
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0.2, 3000);   // started, so it stays paused
        player->pause();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 3000);
        player->seek(0.0);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking() && player->position() < 0.2, 3000);
        QTest::keyClick(m_window.get(), Qt::Key_Right);
        QTRY_VERIFY2_WITH_TIMEOUT(!player->isSeeking() && std::abs(player->position() - 5.0) < 0.2,
                                  qPrintable(QStringLiteral("at %1 s").arg(player->position())), 3000);
        QVERIFY(player->isPaused() && !player->isAtEnd());
        // Its sound goes on from there, in step with the picture.
        player->play();
        QVariant sound;
        QTRY_VERIFY2_WITH_TIMEOUT((sound = player->getMpvProperty(QStringLiteral("audio-pts"))).isValid()
                                      && sound.toDouble() > 4.9,
                                  qPrintable(QStringLiteral("sound at %1, picture at %2")
                                                 .arg(sound.toString(), QString::number(player->position()))),
                                  3000);
        QVERIFY2(std::abs(sound.toDouble() - player->position()) < 0.5,
                 qPrintable(QStringLiteral("sound at %1, picture at %2")
                                .arg(sound.toString(), QString::number(player->position()))));
    }

    void volumeBarClickJumps()
    {
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setVolumeLevel(100);
        auto *volume = m_window->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        m_window->showControls();
        QTRY_VERIFY(volume->isVisible());
        QTRY_COMPARE(volume->value(), 100);
        // A click a quarter of the way along sets about 25 %, not 100 - 10.
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() / 4, volume->height() / 2));
        QVERIFY2(volume->value() >= 15 && volume->value() <= 35, qPrintable(QString::number(volume->value())));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(m_window->player()->volume() - volume->value()) < 1, 5000);
        // And near the right end, about 90 %.
        QTest::mouseClick(volume, Qt::LeftButton, {}, QPoint(volume->width() * 9 / 10, volume->height() / 2));
        QVERIFY2(volume->value() >= 80, qPrintable(QString::number(volume->value())));
        // Dragging from the clicked place goes on from there.
        QTest::mousePress(volume, Qt::LeftButton, {}, QPoint(volume->width() / 2, volume->height() / 2));
        QTest::mouseMove(volume, QPoint(volume->width() / 5, volume->height() / 2));
        QTest::mouseRelease(volume, Qt::LeftButton, {}, QPoint(volume->width() / 5, volume->height() / 2));
        QVERIFY2(volume->value() <= 30, qPrintable(QString::number(volume->value())));
    }

    // Down and Up: next and previous item, also deep into a file, and after a
    // click in the playlist.
    void arrowKeysGoThroughThePlaylist()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25, 10000);
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 10, 5000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        view->setFocus(Qt::MouseFocusReason);
        QTest::keyClick(view, Qt::Key_Down);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTest::keyClick(view, Qt::Key_Down);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25, 10000);
        player->pause();
        player->seek(12);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 10, 5000);
        QTest::keyClick(view, Qt::Key_Up);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
    }

    // A folder starts with its biggest file; one video brings its folder,
    // starts with itself and goes on to the smaller ones.
    void playsBiggestFirst()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20));
        const QStringList sorted = {"b big.mp4", "c middle.mp4", "a small.mp4"};
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setBiggestFirst(true);
        m_window->setFillFromFolder(true);
        m_window->openFiles({dir.path()});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), sorted, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(0), 10000);

        m_window->openFiles({dir.filePath("c middle.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(1), 10000);
        QCOMPARE(names(m_window->playlist()), sorted);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(2), 10000);

        // Opened from Explorer, and in the list already: played there.
        m_window->openFromOutside({QDir::toNativeSeparators(dir.filePath("b big.mp4"))}, FolderScan::Order::AsGiven);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(0), 10000);
        QCOMPARE(names(m_window->playlist()), sorted);

        // From another folder, also one inside this one: a new list.
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("sub")));
        QVERIFY(make("sub/x.mp4", 0) && make("sub/y.mp4", 1 << 20));
        m_window->openFromOutside({dir.filePath("sub/x.mp4")}, FolderScan::Order::AsGiven);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("x.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()), QStringList({"y.mp4", "x.mp4"}));
        m_window->openFromOutside({dir.filePath("b big.mp4")}, FolderScan::Order::AsGiven);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(0), 10000);
        QCOMPARE(names(m_window->playlist()), sorted);
        m_window->openFromOutside({dir.filePath("sub")}, FolderScan::Order::AsGiven);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("y.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()), QStringList({"y.mp4", "x.mp4"}));
        m_window->openFromOutside({dir.filePath("b big.mp4")}, FolderScan::Order::AsGiven);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), sorted.at(0), 10000);

        // Added while one plays: sorted in among the files still to come
        // (bigger than the one playing, so first of them), and the same one
        // plays on.
        QVERIFY(make("d huge.mp4", 5 << 20));
        m_window->addFiles({dir.filePath("d huge.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"b big.mp4", "d huge.mp4", "c middle.mp4", "a small.mp4"}), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(playing(), sorted.at(0));
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted

        // A scripted run plays what it was given.
        m_window->setExitOnEnd(true);
        m_window->openFiles({dir.filePath("a small.mp4")});
        QTRY_COMPARE(names(m_window->playlist()), QStringList{"a small.mp4"});
        m_window->setExitOnEnd(false);
        m_window.reset();
    }

    // Several files dropped on the window, as the app starts it
    // (useAppDefaults(), what main.cpp calls): biggest first, files of the
    // same size in a file manager's order, whatever order the drag brought
    // them in. A drop while one plays sorts the new files in, and the same
    // one plays on. Several files picked in the Open dialog play in the
    // same order. (tst_shipped checks a folder and a command line in the
    // app program itself.)
    void droppedFilesAsShippedPlayBiggestFirst()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_30s.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return extra == 0 || f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        const QStringList bySize = {"Movie.mp4", "Trailer.mp4", "Making of.mp4"};
        const QStringList sameSize = {" leading space.mp4", "_Extras.mp4", "3 Bonus.mp4", "Ep 2.mp4", "ep 3.mp4",
                                       "Ep 10.mp4"};
        QVERIFY(make(bySize[0], 3 << 20) && make(bySize[1], 2 << 20) && make(bySize[2], 1 << 20));
        for (const QString &name : sameSize)
            QVERIFY(make(name, 0));
        m_window->useAppDefaults();
        // As Explorer hands them over when "Ep 10" is the file grabbed.
        const QStringList dropped = {"Ep 10.mp4", "Making of.mp4", "3 Bonus.mp4", "ep 3.mp4", "_Extras.mp4",
                                     "Movie.mp4", " leading space.mp4", "Ep 2.mp4", "Trailer.mp4"};
        QStringList paths;
        for (const QString &name : dropped)
            paths << dir.filePath(name);
        drop(m_window.get(), paths);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), bySize + sameSize, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), bySize[0], 10000);

        // Two more while the biggest plays: one bigger still, sorted in
        // first of the files still to come (after the one playing: Next
        // reaches it), and one of the small size, which takes its place
        // among those of its size by name ("Ep 1" before "Ep 2", not after
        // "Ep 10"); the one playing goes on.
        QVERIFY(make("Director's cut.mp4", 4 << 20) && make("Ep 1.mp4", 0));
        drop(m_window.get(), {dir.filePath("Ep 1.mp4"), dir.filePath("Director's cut.mp4")});
        const QStringList all = QStringList{bySize[0], "Director's cut.mp4"} + bySize.mid(1) + sameSize.mid(0, 3)
                                + QStringList{"Ep 1.mp4"} + sameSize.mid(3);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), all, 10000);
        QCOMPARE(QFileInfo(m_window->player()->currentFile()).fileName(), bySize[0]);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // The same files picked together in the Open dialog (which hands
        // them over in an order of its own): a new list in the same order.
        m_window->openDropped(paths);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), bySize + sameSize, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), bySize[0], 10000);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // As the app starts it (useAppDefaults()): files dropped on a list while
    // one of it plays take their place among the files still to come, by
    // size, and among those of their size by name ("Ep 4" after "Ep 3",
    // not after "Ep 10"). Nothing goes above the one playing (the walk of
    // 17 December: Next never reached a bigger file put there), which
    // plays on, with no new start and no jump. So too for files handed
    // over from outside (a file manager, the shortcut, a command line),
    // which play at once.
    void droppedFilesTakeTheirPlaceByName()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_30s.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return extra == 0 || f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        for (const char *name : {"3 Bonus.mp4", "Ep 2.mp4", "Ep 3.mp4", "Ep 10.mp4"})
            QVERIFY(make(name, 0));
        QVERIFY(make("Movie.mp4", 3 << 20));
        MpvPlayer *player = m_window->player();
        const auto playing = [&] { return QFileInfo(player->currentFile()).fileName(); };
        m_window->useAppDefaults();
        m_window->openFiles({dir.path()});
        const QStringList opened = {"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Ep 3.mp4", "Ep 10.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), opened, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Movie.mp4"), 10000);
        // "Ep 2" plays, held at 10 s.
        m_window->openFiles({dir.filePath("Ep 2.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 2.mp4"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 25, 10000);
        player->pause();
        player->seek(10);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 10) < 0.5, 5000);
        QTest::qWait(300);   // the window has read mpv's report of the load
        LoadsSince loads(*player);

        // Dropped while it plays, in any order: one bigger than all, and
        // three of the episodes' size.
        QVERIFY(make("Cut.mp4", 4 << 20) && make("Ep 1.mp4", 0) && make("Ep 11.mp4", 0) && make("Ep 4.mp4", 0));
        drop(m_window.get(), {dir.filePath("Ep 11.mp4"), dir.filePath("Ep 1.mp4"), dir.filePath("Cut.mp4"),
                              dir.filePath("Ep 4.mp4")});
        const QStringList all = {"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Cut.mp4",  "Ep 1.mp4",
                                 "Ep 3.mp4",  "Ep 4.mp4",    "Ep 10.mp4", "Ep 11.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), all, 10000);
        QCOMPARE(playing(), QStringLiteral("Ep 2.mp4"));
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QTest::qWait(LoadsSince::kQuietMs);
        QCOMPARE(loads.count(dir.filePath("Ep 2.mp4")), 0);   // not started again
        QVERIFY2(std::abs(player->position() - 10) < 0.5, qPrintable(QString::number(player->position())));
        // Next: "Cut", the biggest of those to come.
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Cut.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 3);

        // Handed over from outside while it plays: the first plays now,
        // right after it, and the other takes its place by name among those
        // to come.
        QVERIFY(make("Ep 5.mp4", 0) && make("Ep 12.mp4", 0));
        m_window->openFromOutside({dir.filePath("Ep 12.mp4"), dir.filePath("Ep 5.mp4")}, FolderScan::Order::AsDrop);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Ep 5.mp4"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Cut.mp4", "Ep 5.mp4",
                                               "Ep 1.mp4", "Ep 3.mp4", "Ep 4.mp4", "Ep 10.mp4", "Ep 11.mp4",
                                               "Ep 12.mp4"}),
                                  10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 4);
        player->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // As the app starts it (useAppDefaults()): a folder dropped while one
    // plays is read by the folder reader, not handed over as files. Its
    // files of the playing size take their place among those still to
    // come by folder and name: "Season 1" goes before the rest of "Season
    // 2", after its first file, which plays on.
    void droppedFolderTakesItsPlaceByName()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("Season 1") && QDir(dir.path()).mkpath("Season 2"));
        const auto make = [&](const char *name) {
            return QFile::copy(data("clip_30s.mp4"), dir.filePath(QLatin1String(name)));
        };
        QVERIFY(make("Season 2/Ep 1.mp4") && make("Season 2/Ep 2.mp4") && make("Season 2/Ep 10.mp4")
                && make("Season 1/Ep 1.mp4") && make("Season 1/Ep 2.mp4"));
        const auto listed = [&] {
            QStringList out;
            for (const QString &f : m_window->playlist()->files())
                out.append(QDir(dir.path()).relativeFilePath(f));
            return out;
        };
        MpvPlayer *player = m_window->player();
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Season 2")});
        QTRY_COMPARE_WITH_TIMEOUT(listed(), QStringList({"Season 2/Ep 1.mp4", "Season 2/Ep 2.mp4", "Season 2/Ep 10.mp4"}),
                                  10000);
        QTRY_COMPARE_WITH_TIMEOUT(player->currentFile(), dir.filePath("Season 2/Ep 1.mp4"), 10000);
        drop(m_window.get(), {dir.filePath("Season 1")});
        QTRY_COMPARE_WITH_TIMEOUT(listed(),
                                  QStringList({"Season 2/Ep 1.mp4", "Season 1/Ep 1.mp4", "Season 1/Ep 2.mp4",
                                               "Season 2/Ep 2.mp4", "Season 2/Ep 10.mp4"}),
                                  10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(player->currentFile(), dir.filePath("Season 2/Ep 1.mp4"));
        player->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // As the app starts it: a file dropped on a row of the playlist panel
    // stays where it was dropped, also when files dropped on the window
    // later are sorted in by name among those still to come.
    void fileDroppedOnARowStaysThere()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name) {
            const QString path = dir.filePath(QLatin1String(name));
            return QFile::copy(data("clip_30s.mp4"), path);
        };
        QVERIFY(make("Ep 2.mp4") && make("Ep 10.mp4") && make("Ep 11.mp4") && make("Ep 1.mp4"));
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Ep 2.mp4"), dir.filePath("Ep 10.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"Ep 2.mp4", "Ep 10.mp4"}), 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(dir.filePath("Ep 11.mp4"))});
        const QPoint pos = dropBefore(view, 0);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"Ep 11.mp4", "Ep 2.mp4", "Ep 10.mp4"}),
                                  10000);
        drop(m_window.get(), {dir.filePath("Ep 1.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"Ep 11.mp4", "Ep 2.mp4", "Ep 1.mp4", "Ep 10.mp4"}), 10000);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // The playlist walk of 17 December (the app as shipped, a folder of
    // seven files, biggest first): a file added while one plays that is
    // bigger than it goes in among the files still to come, after the one
    // playing, never above it: Next to the end plays it. Before, it went
    // above the playing file, and Next never reached it.
    void fileAddedWhilePlayingIsNotSkipped()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_160x90.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("Holiday")) && QDir(dir.path()).mkpath(QStringLiteral("Concert")));
        const QStringList folder = {"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "Dinner.mp4",
                                    "Beach 10.mp4", "birds.mp4"};
        for (int i = 0; i < folder.size(); ++i)
            QVERIFY(make(QStringLiteral("Holiday/") + folder.at(i), qint64(7 - i) << 17));
        QVERIFY(make(QStringLiteral("Concert/Song B.mp4"), (qint64(7 - 2) << 17) + (1 << 16)));   // bigger than "Beach 2"
        MpvPlayer *player = m_window->player();
        const auto playing = [&] { return QFileInfo(player->currentFile()).fileName(); };
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Holiday")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), folder, 10000);
        m_window->playRow(3);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Beach 2.mp4"), 10000);

        // "Add to playlist", the right half of the video.
        drop(m_window.get(), {dir.filePath("Concert/Song B.mp4")}, Qt::NoModifier,
             QPointF(m_window->width() * 3 / 4.0, m_window->height() / 2.0));
        const QStringList withSong = {"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "Song B.mp4",
                                      "Dinner.mp4", "Beach 10.mp4", "birds.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), withSong, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 3);
        QCOMPARE(playing(), QStringLiteral("Beach 2.mp4"));
        // Next to the end: each file still to come, the added one first.
        QStringList nexts;
        while (m_window->playlist()->hasNext()) {
            const int row = m_window->playlist()->currentIndex() + 1;
            m_window->playNext();
            QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), row, 10000);
            nexts.append(QFileInfo(m_window->playlist()->current()).fileName());
        }
        QCOMPARE(nexts, withSong.mid(4));
        player->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // The same walk: "Play now" with a file bigger than the one playing
    // plays it, right after that one, and Next goes on with the file that
    // hadn't played yet. Before, it was sorted up the list, and Next went
    // back to files played already.
    void playNowWithABiggerFileGoesOnWithWhatHadNotPlayed()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_160x90.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);
        };
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("Holiday")) && QDir(dir.path()).mkpath(QStringLiteral("Concert")));
        const QStringList folder = {"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "Dinner.mp4",
                                    "Beach 10.mp4", "birds.mp4"};
        for (int i = 0; i < folder.size(); ++i)
            QVERIFY(make(QStringLiteral("Holiday/") + folder.at(i), qint64(7 - i) << 17));
        QVERIFY(make(QStringLiteral("Concert/Song B.mp4"), (qint64(7 - 2) << 17) + (1 << 16)));
        MpvPlayer *player = m_window->player();
        const auto playing = [&] { return QFileInfo(player->currentFile()).fileName(); };
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Holiday")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), folder, 10000);
        m_window->playRow(5);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Beach 10.mp4"), 10000);

        // "Play now", the left half of the video.
        drop(m_window.get(), {dir.filePath("Concert/Song B.mp4")}, Qt::NoModifier,
             QPointF(m_window->width() / 4.0, m_window->height() / 2.0));
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("Song B.mp4"), 10000);
        QStringList expected = folder;
        expected.insert(6, QStringLiteral("Song B.mp4"));
        QCOMPARE(names(m_window->playlist()), expected);
        QCOMPARE(m_window->playlist()->currentIndex(), 6);
        // Next: the one that hadn't played, and that is the end.
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("birds.mp4"), 10000);
        QVERIFY(!m_window->playlist()->hasNext());
        player->stop();
        m_window.reset();
    }

    // The same walk: an order made by hand (a row moved, as a drag or
    // Alt+Up does; a file dropped on a row) stays through the next add:
    // what is added goes among the files still to come, and not one listed
    // file moves. Before, the next add put the whole list back in size
    // order.
    void orderMadeByHandStaysThroughAnAdd()
    {
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_160x90.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);
        };
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("Holiday")));
        const QStringList folder = {"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "birds.mp4"};
        for (int i = 0; i < folder.size(); ++i)
            QVERIFY(make(QStringLiteral("Holiday/") + folder.at(i), qint64(5 - i) << 17));
        QVERIFY(make(QStringLiteral("clip three.mp4"), 0) && make(QStringLiteral("Song A.mp4"), 3 << 16));
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Holiday")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), folder, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 0, 10000);
        shortwindow::roomForRows(m_window.get());
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());

        // "birds" moved up, right after the playing file.
        QVERIFY(m_window->playlist()->move({4}, 1) >= 0);
        // "clip three" dropped on the row of "Hike".
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(dir.filePath("clip three.mp4"))});
        const QPoint pos = dropBefore(view, 3);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        const QStringList placed = {"Sunset.mkv", "birds.mp4", "Beach 1.mp4", "clip three.mp4", "Hike.mp4",
                                    "Beach 2.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), placed, 10000);

        // One more file added: in among those to come, and nothing listed
        // moves.
        drop(m_window.get(), {dir.filePath("Song A.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), placed.size() + 1, 10000);
        QTest::qWait(200);   // nothing more comes
        QStringList listed = names(m_window->playlist());
        QVERIFY(listed.indexOf(QStringLiteral("Song A.mp4")) > 0);
        listed.removeAll(QStringLiteral("Song A.mp4"));
        QCOMPARE(listed, placed);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        m_window->player()->stop();
        m_window.reset();
    }

    // The same walk: a folder (or files) added that is in the list already
    // isn't listed a second time, by the Add Folder button (whose dialog
    // opens in the playing file's folder), the video's "Add to playlist"
    // half, or a drop on the list; the bar says how many were there
    // already. Before, each file was listed twice.
    void addingListedFilesAgainListsThemOnce()
    {
        const QuickerMessages quicker;
        QTemporaryDir dir;
        const auto make = [&](const QString &name, qint64 extra) {
            const QString path = dir.filePath(name);
            if (!QFile::copy(data("clip_160x90.mp4"), path))
                return false;
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);
        };
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("Concert")));
        QVERIFY(make(QStringLiteral("Concert/Song A.mp4"), 1 << 17) && make(QStringLiteral("Concert/Song B.mp4"), 0));
        const QStringList songs = {"Song A.mp4", "Song B.mp4"};
        m_window->useAppDefaults();
        m_window->openFiles({dir.filePath("Concert")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), songs, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), songs.at(0), 10000);
        ControlBar *bar = m_window->controls();

        // Add Folder (the list's button) on the same folder: nothing new.
        m_window->addDropped({dir.filePath("Concert")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTest::qWait(200);   // nothing more comes
        QCOMPARE(names(m_window->playlist()), songs);
        QCOMPARE(bar->message(), QStringLiteral("All 2 files are in the playlist already"));

        // The folder with one new file, on the video's "Add to playlist"
        // half: only that one joins.
        QVERIFY(make(QStringLiteral("Concert/Song C.mp4"), 1 << 16));
        drop(m_window.get(), {dir.filePath("Concert")}, Qt::NoModifier,
             QPointF(m_window->width() * 3 / 4.0, m_window->height() / 2.0));
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QStringLiteral("Added 1 file · 2 were in the playlist already"), 10000);
        QCOMPARE(names(m_window->playlist()), QStringList({"Song A.mp4", "Song C.mp4", "Song B.mp4"}));

        // Loose files, one listed: the other joins, and the bar names it.
        QVERIFY(make(QStringLiteral("Song D.mp4"), 0));
        drop(m_window.get(), {dir.filePath("Concert/Song B.mp4"), dir.filePath("Song D.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QStringLiteral("Added Song D.mp4 · 1 was in the playlist already"),
                                  10000);
        QCOMPARE(m_window->playlist()->count(), 4);
        QCOMPARE(names(m_window->playlist()).count(QStringLiteral("Song B.mp4")), 1);

        // One listed file dropped on a row of the list: it stays once.
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QVERIFY(view->isVisible());
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(dir.filePath("Song D.mp4"))});
        const QPoint pos = dropBefore(view, 1);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &enter);
        QDragMoveEvent move(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &move);
        QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &dropEvent);
        QVERIFY(dropEvent.isAccepted());
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QStringLiteral("Song D.mp4 is in the playlist already"), 10000);
        QCOMPARE(m_window->playlist()->count(), 4);
        m_window->player()->stop();
        m_window.reset();
    }

    // The same walk, in the default 960 px window with the playlist open
    // (a bar of about 660 px): a message read "Added So…", and went with
    // the bar 2 s later. Now it reads whole, or in its short form
    // ("Added Song B.mp4"), the volume slider making way for it, and the
    // bar stays up for the message's time.
    void messageReadsAndStandsWithThePlaylistOpen()
    {
        // Half the app's delays: room enough between the bar's own 1 s and
        // the message's 3 s on a busy computer.
        struct HalfDelays {
            HalfDelays() { uitiming::setScaleForTests(0.5); }
            ~HalfDelays() { uitiming::setScaleForTests(1.0); }
        } half;
        QTemporaryDir dir;
        const QString song = dir.filePath(QStringLiteral("Song B.mp4"));
        QVERIFY(QFile::copy(data("clip_160x90.mp4"), song));
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        m_window->openFiles({data("clip_30s.mp4")});
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && player->duration() > 25, 10000);
        m_window->setPlaylistVisible(true);
        ControlBar *bar = m_window->controls();
        QTRY_VERIFY(bar->width() < 700);
        // The pointer on the picture, where it lets the bar go.
        QCursor::setPos(m_window->mapToGlobal(QPoint(m_window->width() / 4, m_window->height() / 3)));
        drop(m_window.get(), {song});
        QTRY_COMPARE_WITH_TIMEOUT(bar->message(), QStringLiteral("Added Song B.mp4 to the playlist"), 10000);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        const QString shown = bar->shownMessage();
        qInfo("In a %d px bar: \"%s\"", bar->width(), qPrintable(shown));
        QVERIFY2(shown == bar->message() || shown == QStringLiteral("Added Song B.mp4"), qPrintable(shown));
        auto *time = bar->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time->isVisible());

        // The bar stands while the message does: past the controls' own
        // delay (2 s, here half) and their fade, up to the message's 6 s.
        QElapsedTimer since;
        since.start();
        QTest::qWait(uitiming::ms(2000) + uitiming::ms(800));
        QVERIFY2(!bar->message().isEmpty(), "the message ended early");
        QVERIFY2(m_window->controlsShown(), qPrintable(QStringLiteral("the bar went after %1 ms").arg(since.elapsed())));
        // Once it has gone, the bar goes too.
        QTRY_VERIFY_WITH_TIMEOUT(bar->message().isEmpty(), uitiming::ms(ControlBar::kMessageMs) + 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        player->stop();
        m_window.reset();
    }

    // Files handed over together while one plays, from this folder and
    // another (Explorer's search results; a typed command line): a new list
    // whichever of them comes first, as their order is only set once they
    // are sorted. Before, the first one handed over decided: from this
    // folder, they played now inside the old list. A folder handed over
    // with them, even one inside this folder, makes a new list too, also
    // when it isn't the first.
    void filesFromTwoFoldersMakeANewListInAnyOrder_data()
    {
        QTest::addColumn<QString>("other");
        QTest::addColumn<bool>("hereFirst");
        QTest::newRow("this folder's first") << QStringLiteral("other/x.mp4") << true;
        QTest::newRow("the other's first") << QStringLiteral("other/x.mp4") << false;
        QTest::newRow("this folder's, then a sub-folder") << QStringLiteral("other") << true;
        QTest::newRow("a sub-folder, then this folder's") << QStringLiteral("other") << false;
    }

    // One file dropped on the empty window brings its folder: the list is
    // the folder biggest first, the dropped file in its place, and it
    // plays; Next goes on to the smaller ones. (Before, the bigger files
    // but the first went after the dropped one: they counted as added and
    // still to come.)
    void oneFileDroppedOnAnEmptyWindowListsItsFolderBiggestFirst()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20)
                && make("d huge.mp4", 5 << 20));
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setBiggestFirst(true);
        m_window->setFillFromFolder(true);
        m_window->addDropped({dir.filePath("c middle.mp4")});
        const QStringList sorted = {"d huge.mp4", "b big.mp4", "c middle.mp4", "a small.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), sorted, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("c middle.mp4"), 10000);
        QTest::keyClick(m_window.get(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()), sorted);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
    }

    void filesFromTwoFoldersMakeANewListInAnyOrder()
    {
        QFETCH(QString, other);
        QFETCH(bool, hereFirst);
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("other")));
        for (const char *name : {"a.mp4", "b.mp4", "c.mp4", "other/x.mp4"})
            QVERIFY(QFile::copy(data("clip_30s.mp4"), dir.filePath(QLatin1String(name))));
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setFillFromFolder(true);
        m_window->openFiles({dir.filePath("a.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), QStringList({"a.mp4", "b.mp4", "c.mp4"}), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a.mp4"), 10000);

        const QString here = dir.filePath("c.mp4");
        const QString there = dir.filePath("other/x.mp4");
        const QString given = dir.filePath(other);
        m_window->openFromOutside(hereFirst ? QStringList{here, given} : QStringList{given, here},
                                  FolderScan::Order::AsDrop);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 2, 10000);
        QStringList listed = m_window->playlist()->files();
        listed.sort();
        QCOMPARE(listed, (QStringList{here, there}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // Files of the playing folder opened again from outside (Explorer or
    // Finder) while one of it plays: its folder came with it, so they are
    // in the list already, and are not listed a second time. The one the
    // batch starts with (biggest first) plays where it is; new ones join
    // the list. Before, each was inserted again after the playing file.
    void filesInTheListAlreadyAreNotListedTwice()
    {
        QTemporaryDir dir;
        const auto make = [&](const char *name, qint64 extra) {
            const QString path = dir.filePath(QLatin1String(name));
            QFile::copy(data("clip_30s.mp4"), path);
            QFile f(path);
            f.setPermissions(f.permissions() | QFile::WriteUser);
            return f.resize(f.size() + extra);   // zeros at the end do no harm
        };
        QVERIFY(make("a small.mp4", 0) && make("b big.mp4", 3 << 20) && make("c middle.mp4", 1 << 20));
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        const auto open = [&](const char *first, const char *second) {
            m_window->openFromOutside({QDir::toNativeSeparators(dir.filePath(QLatin1String(first))),
                                       QDir::toNativeSeparators(dir.filePath(QLatin1String(second)))},
                                      FolderScan::Order::AsDrop);
        };
        m_window->setBiggestFirst(true);
        m_window->setFillFromFolder(true);
        m_window->openFiles({dir.filePath("a small.mp4")});
        const QStringList sorted = {"b big.mp4", "c middle.mp4", "a small.mp4"};
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()), sorted, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("a small.mp4"), 10000);

        // Both in the list: the bigger plays where it is.
        open("c middle.mp4", "b big.mp4");
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("b big.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()), sorted);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // A new one, the bigger: it joins the list and plays; the other
        // stays where it is, once.
        QVERIFY(make("d new.mp4", 2 << 20));
        open("a small.mp4", "d new.mp4");
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("d new.mp4"), 10000);
        QCOMPARE(names(m_window->playlist()),
                 QStringList({"b big.mp4", "d new.mp4", "c middle.mp4", "a small.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);

        // A new one, the smaller: it joins the list; the bigger, in the
        // list already, plays where it is.
        QVERIFY(make("e newer.mp4", 1 << 19));
        open("e newer.mp4", "c middle.mp4");
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("c middle.mp4"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(names(m_window->playlist()),
                                  QStringList({"b big.mp4", "d new.mp4", "c middle.mp4", "e newer.mp4", "a small.mp4"}),
                                  10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        m_window->player()->stop();   // lets go of the file, so the folder can be deleted
        m_window.reset();
    }

    // More files of the playing folder than are looked at at once (read in
    // the background): those in the list already are left out by name. The
    // clips last 30 s, so a new one plays because it is started, not
    // because the one before it ended.
    void manyFilesInTheListAlreadyAreNotListedTwice()
    {
        QTemporaryDir dir;
        QStringList all;
        for (int i = 0; i < 70; ++i) {
            const QString path = dir.filePath(QStringLiteral("v%1.mp4").arg(i, 2, 10, QLatin1Char('0')));
            QVERIFY(QFile::copy(data("clip_30s.mp4"), path));
            all.append(path);
        }
        const auto playing = [&] { return QFileInfo(m_window->player()->currentFile()).fileName(); };
        m_window->setFillFromFolder(true);
        m_window->openFiles({all.at(5)});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 70, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("v05.mp4"), 10000);

        // All in the list: the first of them in it plays, nothing is added.
        m_window->openFromOutside(all.mid(3), FolderScan::Order::AsDrop);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("v03.mp4"), 10000);
        QCOMPARE(m_window->playlist()->count(), 70);

        // One new among them: only it joins the list, right after the one
        // playing, and plays at once.
        const QString added = dir.filePath(QStringLiteral("w.mp4"));
        QVERIFY(QFile::copy(data("clip_30s.mp4"), added));
        m_window->openFromOutside(all + QStringList{added}, FolderScan::Order::AsDrop);
        QTRY_COMPARE_WITH_TIMEOUT(playing(), QStringLiteral("w.mp4"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 71, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 4);
        QTest::qWait(300);   // nothing more comes
        QCOMPARE(m_window->playlist()->count(), 71);
        m_window->player()->stop();
        m_window.reset();
    }

    void deleteInPanelRemovesAndMovesOn()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        view->setFocus(Qt::TabFocusReason);
        view->setCurrentIndex(m_window->playlist()->index(0));   // the playing one
        QTest::keyClick(view, Qt::Key_Delete);
        QCOMPARE(names(m_window->playlist()), QStringList({"clip_160x90.mp4", "tone.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        // Up/Down move in the list that Tab went to.
        const double volume = m_window->player()->volume();
        QTest::keyClick(view, Qt::Key_Down);
        QCOMPARE(view->currentIndex().row(), 1);
        QCOMPARE(m_window->player()->volume(), volume);
        // Return plays the selected row.
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("tone.opus"), 10000);
    }

    void controlsFadeAndReturn()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: the controls rightly stay up without a picture");
        const QuickerMessages quicker;
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        // Paused: they stay, well past the time they fade after.
        m_window->player()->pause();
        QTest::qWait(uitiming::ms(2000) + 600);
        QVERIFY(m_window->controlsShown());
        // Playing and the mouse still: they fade after 2 s (here a quarter).
        m_window->player()->play();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controls()->isVisible(), 2000);
        // A key that changes something brings them back...
        QTest::keyClick(m_window.get(), Qt::Key_Up, Qt::ControlModifier);
        QVERIFY(m_window->controlsShown());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 4000);
        // ... and so does moving the mouse.
        moveByHand(m_window.get(), QPoint(m_window->width() / 2 + 40, 80));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->controlsShown(), 2000);
        QVERIFY(m_window->controls()->isVisible());
    }

    // While the pointer moves over a playing picture the controls stay up,
    // and once it rests they stay the whole 2 s (here half) before they
    // start to fade: each move starts the wait again. A wait cut short, or
    // a move that leaves it running, would fade the controls under a moving
    // hand (a flicker), or soon after it stops.
    //
    // The check holds however late this machine runs: no fixed wait decides
    // it. It times each fade's start (the controls' opacity first going
    // down, which a move that follows soon can't undo, as it can a hide)
    // from the last move before it, timed from before the test moved the
    // pointer: the move restarts the wait no sooner than that, and the wait
    // ends at most a twentieth early (Qt's coarse timers), so on a slow
    // machine that time only grows. A fade that begins within three
    // quarters of the wait after a move fails: a wait cut to 0.3 s, or a
    // move that doesn't restart it, failed every run here.
    void controlsStayTheWholeWaitAfterEachMove()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: the controls rightly stay up without a picture");
        const double scale = 0.5;
        uitiming::setScaleForTests(scale);
        const auto restoreScale = qScopeGuard([] { uitiming::setScaleForTests(1.0); });
        const qint64 wait = uitiming::ms(2000);   // MainWindow.cpp, kHideDelayMs
        const qint64 tooSoon = wait * 3 / 4;
        auto *effect = qobject_cast<QGraphicsOpacityEffect *>(m_window->controls()->graphicsEffect());
        QVERIFY(effect);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);

        QElapsedTimer clock;
        clock.start();
        qint64 lastMove = -1;   // when the test began the last move the window had
        qint64 lastMoveHad = -1;   // when the window had it
        int fades = 0;
        qint64 lastFade = -1;   // when the last fade began
        qint64 shortest = std::numeric_limits<qint64>::max();
        QStringList story;
        double opacity = effect->opacity();
        bool fading = false;
        QObject context;
        connect(effect, &QGraphicsOpacityEffect::opacityChanged, &context, [&](qreal value) {
            const bool down = value < opacity;
            opacity = value;
            if (down && !fading && lastMove >= 0) {
                ++fades;
                lastFade = clock.elapsed();
                const qint64 after = lastFade - lastMove;
                shortest = std::min(shortest, after);
                story << QStringLiteral("a fade began %1 ms after a move").arg(after);
            }
            fading = down;
        });

        // The pointer moves over the picture, well clear of the controls,
        // for one and a half waits. Each move counts once the window has a
        // move to where it went: a late one from before can't stand in.
        struct LastMove : QObject {
            const QElapsedTimer *clock = nullptr;
            QPoint at;
            qint64 when = -1;   // on `clock`, when it first came there
            bool eventFilter(QObject *, QEvent *e) override
            {
                if (e->type() == QEvent::MouseMove) {
                    const QPoint to = static_cast<QMouseEvent *>(e)->globalPosition().toPoint();
                    if (to != at)
                        when = clock->elapsed();
                    at = to;
                }
                return false;
            }
        } seen;
        seen.clock = &clock;
        m_window->windowHandle()->installEventFilter(&seen);
        const auto removeFilter = qScopeGuard([&] { m_window->windowHandle()->removeEventFilter(&seen); });
        [[maybe_unused]] bool oneLost = false;
        auto move = [&](QPoint to, bool byHand) {
            const QPoint target = m_window->mapToGlobal(to);
            qint64 began = clock.elapsed();
            if (byHand)
                moveByHand(m_window.get(), to);
            else
                QTest::mouseMove(m_window.get(), to);
            const auto arrived = [&] { return (seen.at - target).manhattanLength() <= 2; };
#ifdef Q_OS_WIN
            // Windows loses one move, to no window at all, as mpv's own
            // window comes up under the pointer; all after it arrive. A
            // hand makes the next at once: so does this, but only once.
            if (!oneLost && !QTest::qWaitFor(arrived, 500)) {
                oneLost = true;
                began = clock.elapsed();
                moveByHand(m_window.get(), to);
            }
#endif
            if (!QTest::qWaitFor(arrived, 5000))
                return false;
            lastMove = began;
            lastMoveHad = seen.when;
            return true;
        };
        // The first by hand: QTest::mouseMove() makes none to where the
        // pointer already is.
        QVERIFY(move(QPoint(m_window->width() / 2 - 30, 70), true));
        const qint64 start = clock.elapsed();
        int count = 0;
        while (clock.elapsed() - start < wait * 3 / 2 || count < 8) {
            QVERIFY(move(QPoint(m_window->width() / 2 + (count % 2) * 30, 60), false));
            ++count;
            QTest::qWait(40);
        }
        // At rest, the controls fade: a fade that began once the window had
        // the last move (on a slow machine maybe in the wait above).
        QTRY_VERIFY2_WITH_TIMEOUT(lastFade >= lastMoveHad,
                                  "The controls never began to fade once the pointer rested", 10000);
        qInfo("%d moves; %s (the wait %lld ms)", count, qPrintable(story.join(QStringLiteral(", "))), wait);
        QVERIFY2(shortest >= tooSoon,
                 qPrintable(QStringLiteral("The controls began to fade %1 ms after the pointer moved, "
                                           "%2 ms or more expected (the wait %3 ms; %4 moves; %5 fades): %6")
                                .arg(shortest).arg(tooSoon).arg(wait).arg(count).arg(fades)
                                .arg(story.join(QStringLiteral(", ")))));
    }

    void pictureDrawnDirectlyWithTheControlsOverIt()
    {
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: no picture to draw");
        const QuickerMessages quicker;
        auto *video = m_window->findChild<MpvVideoWidget *>();
        if (video->forwardsInput())
            VP_SKIP("This system drops mouse moves over a window that lets the mouse through (macOS): "
                    "the controls never go over mpv's own window here "
                    "(pointerOverAPlayingPictureBringsTheControlsBack)");
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        // mpv draws straight into a window of its own, as plain mpv does.
        QTRY_VERIFY_WITH_TIMEOUT(video->isDirect(), 4000);
        QWindow *direct = directVideoWindow();
        QVERIFY(direct);
        QTRY_VERIFY(direct->isExposed());
        QCOMPARE(QRect(direct->mapToGlobal(QPoint(0, 0)), direct->size()),
                 QRect(video->mapToGlobal(QPoint(0, 0)), video->size()));
        // A plain child window, as mpv's own, never a layered one (Windows:
        // Qt 6.10 makes it one, MpvVideoWidget.cpp, before
        // directWindowFormat()).
        QVERIFY(!isLayeredWindow(direct));
        // It takes no keyboard focus, but a press on it brings the player
        // forward from behind another app's window as a press anywhere else
        // on it does (Windows: Qt alone answered no, and the press did
        // nothing, MpvVideoWidget's DirectWindow::nativeEvent()).
        QVERIFY2(pressActivatesItsWindow(direct), "a press on the picture leaves the player behind another app's window");

        // On screen, the bar's dark shade over the picture, with the bar laid
        // over it there (paused, the bar stays). The screen of an X11 display
        // alone: a system that puts windows together itself may show a grab
        // of mpv's window black although the screen is not.
        const bool x11 = QGuiApplication::platformName() == QLatin1String("xcb");
        const auto shadeUnderBar = [&] {
            const QRect r(bar->mapToGlobal(QPoint(0, 0)), bar->size());
            const QImage shot = m_window->screen()->grabWindow(0, r.x(), r.y(), r.width(), r.height())
                                    .toImage().convertToFormat(QImage::Format_RGB32);
            qint64 sum = 0;
            int n = 0;
            for (int y = 0; y < shot.height(); y += 2)
                for (int x = 0; x < shot.width(); x += 2, ++n)
                    sum += qGray(shot.pixel(x, y));
            return n ? double(sum) / n : 0.0;
        };
        player->pause();
        QTRY_VERIFY(player->isPaused());
        QTRY_VERIFY(bar->isVisible());
        QTRY_VERIFY(video->hasOverlay());
        QVERIFY(video->isDirect());
        QTest::qWait(400);   // the bar's fade in, on screen
        const double withBar = x11 ? shadeUnderBar() : 0;

        // Playing, frames come, each drawn as mpv asks (it waits for each).
        QSignalSpy switches(video, &MpvVideoWidget::directChanged);
        QSignalSpy swapped(video, &MpvVideoWidget::frameSwapped);
        player->play();
        QTRY_VERIFY_WITH_TIMEOUT(swapped.count() >= 8, 4000);
        QTRY_COMPARE(video->framesAnswered(), video->framesAsked());
        // The pointer resting, the controls fade: the picture stays direct,
        // with nothing over it now.
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 4000);
        QTRY_VERIFY(!video->hasOverlay());
        QVERIFY(video->isDirect());
        if (x11) {
            QTest::qWait(400);   // a frame without the bar on screen
            const double without = shadeUnderBar();
            QVERIFY2(withBar < without * 0.75,
                     qPrintable(QStringLiteral("grey under the bar %1 with it, %2 without").arg(withBar).arg(without)));
        }

        // The pointer moves over mpv's window: the move goes through it to
        // the window under it, and the controls come back over the picture,
        // with no switch from one way to the other.
        moveByHand(m_window.get(), QPoint(m_window->width() / 2 + 40, 80));
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
        QTRY_VERIFY(video->hasOverlay());
        QVERIFY(video->isDirect());
        QVERIFY(!isLayeredWindow(direct));
        QCOMPARE(switches.count(), 0);
    }

    void controlsComeOverAPausedPicture()
    {
        // The controls faded out while playing; a pause brings them back
        // over the picture. Nothing inside them is drawn anew meanwhile (the
        // seek bar stands still): only their fade changes.
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: no picture to draw");
        const QuickerMessages quicker;
        auto *video = m_window->findChild<MpvVideoWidget *>();
        if (video->forwardsInput())
            VP_SKIP("This system drops mouse moves over a window that lets the mouse through (macOS): "
                    "the controls never go over mpv's own window here "
                    "(pointerOverAPlayingPictureBringsTheControlsBack)");
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        QTRY_VERIFY_WITH_TIMEOUT(video->isDirect(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 4000);
        QTRY_VERIFY(!video->hasOverlay());
        const bool x11 = QGuiApplication::platformName() == QLatin1String("xcb");
        QTest::qWait(400);   // a frame without the bar on screen
        const double without = x11 ? greyOnScreen(bar) : 0;

        player->pause();
        QTRY_VERIFY(player->isPaused());
        QTRY_VERIFY(bar->isVisible());
        QTRY_VERIFY(video->hasOverlay());
        // What is laid over the picture holds the bar (its dark shade covers
        // more than half of it), once it has faded in.
        QTRY_VERIFY2_WITH_TIMEOUT(coverage(video->overlayImage()) > 0.3,
                                  qPrintable(QStringLiteral("bar laid over the picture covers %1")
                                                 .arg(coverage(video->overlayImage()))),
                                  2000);
        QVERIFY(video->isDirect());
        if (x11) {
            QTest::qWait(400);
            const double with = greyOnScreen(bar);
            QVERIFY2(with < without * 0.75,
                     qPrintable(QStringLiteral("grey under the bar %1 with it, %2 without").arg(with).arg(without)));
        }
    }

    void inputThatReachesThePictureWindowStillActs()
    {
        // Where the system hands the mouse to mpv's own window, in spite of
        // its asking to let it through, that window passes it on to the
        // video, and the controls come back over a picture drawn in the
        // window, where they get the mouse themselves.
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: no picture to draw");
        const QuickerMessages quicker;
        auto *video = m_window->findChild<MpvVideoWidget *>();
        MpvPlayer *player = m_window->player();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        m_window->setVolumeLevel(50);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        const auto untilDirect = [&] {
            QTRY_VERIFY_WITH_TIMEOUT(video->isDirect() && directVideoWindow() && directVideoWindow()->isExposed(),
                                     6000);
        };

        // The wheel: louder.
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        QWindow *direct = directVideoWindow();
        const QPointF middle(direct->width() / 2.0, direct->height() / 2.0);
        QWheelEvent wheel(middle, direct->mapToGlobal(middle), QPoint(), QPoint(0, 120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QSpontaneKeyEvent::setSpontaneous(&wheel);
        QApplication::instance()->notify(direct, &wheel);
        QTRY_COMPARE(player->volume(), 55.0);
        // The volume shows on the controls, over a picture drawn in the window.
        QTRY_VERIFY(m_window->controls()->isVisible());
        QVERIFY(!video->isDirect());

        // The right button: the window's menu.
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        QVERIFY(!m_window->controls()->isVisible());
        QTest::mouseClick(directVideoWindow(), Qt::RightButton);
        QMenu *menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())), 2000);
        menu->close();

        // A file dragged over it: the drop zone, as over the window.
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(data("tone.opus"))});
        QDragEnterEvent enter(dragPoint(middle), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(directVideoWindow(), &enter);
        QVERIFY(enter.isAccepted());
        QVERIFY(m_window->dropZone()->isVisible());
        QDragLeaveEvent leave;
        QApplication::sendEvent(m_window.get(), &leave);
        QVERIFY(!m_window->dropZone()->isVisible());

        // A double click: full screen, the picture still drawn where the
        // video is; and back. The events as Qt hands them to the window
        // (QTest's own double click gets none here: its made-up times are
        // behind those of the system's pointer moves before it).
        const auto doubleClick = [](QWindow *window) {
            const QPointF at(window->width() / 2.0, window->height() / 2.0);
            for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease,
                                            QEvent::MouseButtonPress, QEvent::MouseButtonDblClick,
                                            QEvent::MouseButtonRelease}) {
                const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
                QMouseEvent event(type, at, window->mapToGlobal(at), Qt::LeftButton, held, Qt::NoModifier);
                QSpontaneKeyEvent::setSpontaneous(&event);
                QApplication::instance()->notify(window, &event);
            }
        };
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        doubleClick(directVideoWindow());
        QTRY_VERIFY(m_window->isFullScreen());
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        QTRY_COMPARE(QRect(directVideoWindow()->mapToGlobal(QPoint(0, 0)), directVideoWindow()->size()),
                     QRect(video->mapToGlobal(QPoint(0, 0)), video->size()));
        doubleClick(directVideoWindow());
        QTRY_VERIFY(!m_window->isFullScreen());

        // A click: pause.
        untilDirect();
        if (QTest::currentTestFailed())
            return;
        QVERIFY(!player->isPaused());
        QTest::mouseClick(directVideoWindow(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 2000);
        // Paused, the controls stay up, over the window's own picture.
        QTRY_VERIFY(m_window->controls()->isVisible());
        QVERIFY(!video->isDirect());
    }

    void directDrawingCanBeLimited_data()
    {
        QTest::addColumn<QByteArray>("setting");
        QTest::addColumn<bool>("directWithNothingOver");
        QTest::newRow("off") << QByteArray("0") << false;
        QTest::newRow("only with nothing over the picture") << QByteArray("bare") << true;
    }

    void directDrawingCanBeLimited()
    {
        QFETCH(QByteArray, setting);
        QFETCH(bool, directWithNothingOver);
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: no picture to draw");
        m_window.reset();
        qputenv("VP_VIDEO_DIRECT", setting);
        const auto restore = qScopeGuard([] { qunsetenv("VP_VIDEO_DIRECT"); });
        init();
        if (QTest::currentTestFailed())
            return;
        const QuickerMessages quicker;
        auto *video = m_window->findChild<MpvVideoWidget *>();
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->videoSize().isValid(), 10000);
        // The pointer moving keeps the controls up: drawn in the window.
        // The first move comes by hand: QTest::mouseMove() makes none to
        // where the pointer already is (inputThatReachesThePictureWindowStillActs
        // leaves it on the first spot), and on a busy machine the controls
        // have faded by now, from the file's start. The hand goes on until
        // the window has a move: macOS counted the pointer as in this window
        // half a second late when the test before had only just left full
        // screen, and dropped the moves made until then (30 December 2026).
        // Each check then waits until the window has its move, which the
        // system hands on in its own time.
        QSignalSpy swapped(video, &MpvVideoWidget::frameSwapped);
        const MoveCount moves(m_window->windowHandle());
        for (int i = 0; i < 12; ++i) {
            const int movesBefore = moves.count;
            const QPoint to(m_window->width() / 2 + (i % 2) * 30, 60);
            if (i == 0) {
                QVERIFY(QTest::qWaitFor([&] {
                    moveByHand(m_window.get(), to);
                    return moves.count > movesBefore;
                }, 5000));
            } else {
                QTest::mouseMove(m_window.get(), to);
            }
            QTest::qWait(120);
            QVERIFY(QTest::qWaitFor([&] { return moves.count > movesBefore; }, 5000));
            QVERIFY(m_window->controls()->isVisible());
            QVERIFY(!video->isDirect());
        }
        QVERIFY(swapped.count() >= 5);
        // At rest, the controls fade: directly then, or still in the window.
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controls()->isVisible(), 4000);
        if (directWithNothingOver) {
            QTRY_VERIFY_WITH_TIMEOUT(video->isDirect(), 2000);
            QVERIFY(!video->hasOverlay());
        } else {
            swapped.clear();
            QTRY_VERIFY_WITH_TIMEOUT(swapped.count() >= 8, 4000);
            QVERIFY(!video->isDirect());
            QVERIFY(!directVideoWindow());
        }
    }

    void pointerOverAPlayingPictureBringsTheControlsBack_data()
    {
        QTest::addColumn<QByteArray>("setting");
        QTest::newRow("this system's way") << QByteArray();
        QTest::newRow("mpv's window takes the mouse and hands it on (macOS's way)") << QByteArray("forward");
    }

    // The controls faded out over a playing picture that mpv draws straight
    // into a window of its own, and the pointer hidden: a move of the mouse
    // brings both back. Qt on macOS drops every mouse move over a window that
    // asks to let the mouse through (qnsview_mouse.mm, mouseMovedImpl), so
    // there mpv's window never asks: it takes the mouse from the start and
    // hands it on, and the controls come back over a picture drawn in the
    // window. Elsewhere the move goes through it to the window under it, and
    // the controls come back over mpv's own picture. "forward" takes the
    // macOS way on any system, so Linux runs it too.
    void pointerOverAPlayingPictureBringsTheControlsBack()
    {
        QFETCH(QByteArray, setting);
        if (!m_hasVideo)
            VP_SKIP("No OpenGL video here: no picture to draw");
        const QByteArray before = qgetenv("VP_VIDEO_DIRECT");
        const auto restore = qScopeGuard([&] {
            if (!setting.isEmpty())
                qputenv("VP_VIDEO_DIRECT", before);
        });
        if (!setting.isEmpty()) {
            m_window.reset();
            qputenv("VP_VIDEO_DIRECT", setting);
            init();
            if (QTest::currentTestFailed())
                return;
        }
#ifdef Q_OS_MACOS
        const bool forwards = true;
#else
        const bool forwards = qgetenv("VP_VIDEO_DIRECT") == "forward";
#endif
        const QuickerMessages quicker;
        auto *video = m_window->findChild<MpvVideoWidget *>();
        MpvPlayer *player = m_window->player();
        ControlBar *bar = m_window->controls();
        // The mouse moves far from the controls: right above them, as in the
        // short window, a bar that comes back only for a pointer close by
        // comes back too.
        shortwindow::roomForRows(m_window.get());
        QVERIFY(bar->y() - 90 > bar->height());
        // The way is set from the start, before any mouse event.
        QCOMPARE(video->forwardsInput(), forwards);
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        QTest::mouseMove(m_window.get(), QPoint(m_window->width() / 2, 60));
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(video->isDirect(), 2000);
        QWindow *direct = directVideoWindow();
        QVERIFY(direct);
        QTRY_VERIFY(direct->isExposed());
        QCOMPARE(bool(direct->flags() & Qt::WindowTransparentForInput), !forwards);
        // Either way a plain child window (Windows: MpvVideoWidget.cpp,
        // before directWindowFormat()).
        QVERIFY(!isLayeredWindow(direct));
        // The bar's going takes its copy off the picture soon after (a queued
        // update), not at once.
        QTRY_VERIFY(!video->hasOverlay());
        QTRY_COMPARE(video->cursor().shape(), Qt::BlankCursor);
        QTRY_COMPARE(direct->cursor().shape(), Qt::BlankCursor);

        // The pointer moves over the playing picture, as the system moves it.
        const MoveCount moves(direct);
        QSignalSpy switches(video, &MpvVideoWidget::directChanged);
        moveByHand(m_window.get(), QPoint(m_window->width() / 2 + 40, 90));
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
        QCOMPARE(video->cursor().shape(), Qt::ArrowCursor);
        if (forwards) {
            // mpv's window had the move, and handed it on; the controls are
            // over a picture drawn in the window, where they get the mouse.
            QVERIFY2(moves.count > 0, "the move reached the controls some other way");
            QTRY_VERIFY(!video->isDirect());
            QVERIFY(!video->hasOverlay());
            QVERIFY(!directVideoWindow());
        } else {
            // Through mpv's window: the controls are laid over its picture.
            QCOMPARE(moves.count, 0);
            QTRY_VERIFY(video->hasOverlay());
            QVERIFY(video->isDirect());
            QCOMPARE(switches.count(), 0);
        }
        // At rest again, the controls fade, and mpv draws directly again.
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(video->isDirect(), 2000);
        QCOMPARE(video->forwardsInput(), forwards);
        // Again: the second time round works as the first.
        moveByHand(m_window.get(), QPoint(m_window->width() / 2 - 40, 70));
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
        QCOMPARE(video->cursor().shape(), Qt::ArrowCursor);
    }

    void narrowWindowKeepsTheMainControls()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        m_window->playNext();   // so previous and next both have somewhere to go
        m_window->setPlaylistVisible(true);
        ControlBar *bar = m_window->controls();
        const auto mainControlsReachable = [&](const char *where) {
            for (const char *name : {"PreviousButton", "PlayPauseButton", "NextButton", "MuteButton"}) {
                auto *w = bar->findChild<QWidget *>(QLatin1String(name));
                const QByteArray what = QByteArray(name) + " at " + where;
                QVERIFY2(w && w->isVisible(), what.constData());
                // Inside the bar, so neither clipped nor under the playlist panel.
                QVERIFY2(bar->rect().contains(w->geometry()), what.constData());
            }
            const QRect panel = m_window->playlistPanel()->geometry();
            QVERIFY2(!panel.intersects(bar->geometry()), where);
        };

        m_window->resize(420, 320);
        QTRY_COMPARE(m_window->width(), 420);
        QTest::qWait(100);
        mainControlsReachable("420 px");

        // The smallest window there is: play, previous and next still fit.
        QVERIFY(m_window->minimumWidth() >= bar->essentialWidth());
        m_window->resize(100, 100);
        QTRY_COMPARE(m_window->width(), m_window->minimumWidth());
        QTest::qWait(100);
        mainControlsReachable("the minimum size");

        // Wide again: everything comes back.
        m_window->setPlaylistVisible(false);
        m_window->resize(960, 600);
        QTRY_COMPARE(m_window->width(), 960);
        for (const char *name : {"VolumeSlider", "TimeLabel", "FitButton", "MuteButton", "PlaylistButton", "FullscreenButton"})
            QTRY_VERIFY2(bar->findChild<QWidget *>(QLatin1String(name))->isVisible(), name);
    }

    void controlsGoLeastNeededFirst()
    {
        // A bar of its own, so each width applies at once.
        QWidget host;
        host.resize(1000, 200);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        // The volume button is not in the list: it always stays, and opens
        // the volume pop-up when the slider has gone (volumeInReachAtEveryWidth).
        const QStringList order = {"FullscreenButton", "PlaylistButton", "FitButton", "TimeLabel", "VolumeSlider"};
        int previouslyShown = order.size();
        for (int width = 1000; width >= bar->essentialWidth(); width -= 10) {
            bar->setGeometry(0, 0, width, bar->sizeHint().height());
            const QByteArray at = QByteArray::number(width) + " px";
            for (const char *name : {"PreviousButton", "PlayPauseButton", "NextButton", "MuteButton"}) {
                auto *w = bar->findChild<QWidget *>(QLatin1String(name));
                QVERIFY2(w->isVisible() && bar->rect().contains(w->geometry()), (QByteArray(name) + " at " + at).constData());
            }
            // What shows is always the most needed few, never a gap.
            int shown = 0;
            while (shown < order.size() && bar->findChild<QWidget *>(order.at(shown))->isVisible())
                ++shown;
            for (int i = shown; i < order.size(); ++i)
                QVERIFY2(!bar->findChild<QWidget *>(order.at(i))->isVisible(),
                         qPrintable(order.at(i) + QStringLiteral(" shown without ") + order.at(shown) + " at " + at));
            QVERIFY2(shown <= previouslyShown, at.constData());   // narrower never shows more
            previouslyShown = shown;
            for (int i = 0; i < shown; ++i) {
                auto *w = bar->findChild<QWidget *>(order.at(i));
                QVERIFY2(bar->rect().contains(w->geometry()), qPrintable(order.at(i) + " clipped at " + at));
            }
        }
        QCOMPARE(previouslyShown, 0);   // at the narrowest, only play, previous, next and volume
    }

    void messagesReadAtEveryWidth()
    {
        // At every width a bar can have, in 2 px steps, with a list, a lone
        // file or nothing playing: every message reads, all its words (or
        // its short form), only a file name in it shortened: in the bar, or,
        // where its words don't fit there, above it; and a
        // volume message ("Volume 75 %", "Muted") never hides or moves a
        // control where the slider shows (the walk of 15 December: changing
        // the volume on a 660 px bar hid the very slider in use, and the
        // time moved); narrower, it asks only for the room of "75 %". Other
        // messages may take the slider's room, then the time's, as before,
        // never showing a control that wasn't there. The review of #417
        // found the message blank at 592-640 px and "Playlist cleared" at
        // 656-694 px (this machine's font; others move the bands).
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setDuration(600);
        auto *label = bar->findChild<QLabel *>(QStringLiteral("MessageLabel"));
        auto *whole = host.findChild<QLabel *>(QStringLiteral("WholeMessageLabel"));
        QVERIFY(label && whole);
        const QStringList order = {"FullscreenButton", "PlaylistButton", "FitButton", "TimeLabel", "VolumeSlider"};
        enum Kind { Volume, Muted, Plain, Undo };
        struct Message { Kind kind; QString text, name; };
        const QString longName = QStringLiteral("A.Very.Long.Film.Name.2019.Directors.Cut.2160p.BluRay.x265.10bit-GROUP.mkv");
        const QList<Message> messages = {
            {Volume, QStringLiteral("Volume 75 %"), {}},
            {Muted, QStringLiteral("Muted"), {}},
            {Plain, QStringLiteral("Can't play i_broken.mp4: it is not a video or audio file"), QStringLiteral("i_broken.mp4")},
            {Plain, QStringLiteral("No sound: the audio device could not be opened"), {}},
            {Plain, QStringLiteral("Waiting for more of Movie.mkv to download"), QStringLiteral("Movie.mkv")},
            {Plain, QStringLiteral("Added Day 4.mp4 to the playlist"), QStringLiteral("Day 4.mp4")},
            {Undo, QStringLiteral("Playlist cleared"), {}},
            {Plain, longName + QStringLiteral(" stopped at 12:41: its disk or network folder doesn't answer. It plays on once that does"), longName},
        };
        // All of `m` but a part of its file name, and all of it on the label.
        const auto readsWhole = [&](const Message &m, const QString &shown) {
            const qsizetype at = m.name.isEmpty() ? m.text.size() : m.text.indexOf(m.name);
            const QString before = m.text.left(at);
            const QString after = m.text.mid(at + m.name.size());
            if (!shown.startsWith(before) || !shown.endsWith(after)
                || (!m.name.isEmpty() && shown.size() < before.size() + after.size() + 3))
                return false;
            if (!whole->isVisible())
                return label->isVisible() && label->text() == shown;
            // (One word wider than the label would be cut at its side.)
            int widestWord = 0;
            for (const QString &word : shown.split(QLatin1Char(' ')))
                widestWord = std::max(widestWord, whole->fontMetrics().horizontalAdvance(word));
            return whole->text() == shown && host.rect().contains(whole->geometry())
                   && whole->heightForWidth(whole->width()) <= whole->height()
                   && widestWord <= whole->contentsRect().width();
        };
        const QList<std::pair<QString, QString>> playing = {
            {QStringLiteral("2 of 7 · Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4")},
            {QStringLiteral("Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4")},
            {QString(), QString()},
        };
        const auto settle = [] { QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest); };
        int madeRoomAt = 0;   // the widest width where a message hid something
        for (const auto &[now, nowName] : playing) {
            bar->setNowPlaying(now, nowName);
            // From 800 px down: wider, every control and message fits.
            for (int width = 800; width >= bar->essentialWidth(); width -= 2) {
                const int height = bar->sizeHint().height();
                bar->setGeometry(0, host.height() - height, width, height);
                // All that is waiting, not the layouts alone: left to pile
                // up over 5,000 messages, the other events were half of this
                // test's work, as Qt looks through them for each new one.
                QCoreApplication::sendPostedEvents();
                QHash<QString, QRect> before;
                for (const QString &name : order) {
                    auto *w = bar->findChild<QWidget *>(name);
                    if (w->isVisible())
                        before.insert(name, w->geometry());
                }
                for (const Message &m : messages) {
                    if (m.kind == Volume)
                        bar->showVolume(75, false);
                    else if (m.kind == Muted)
                        bar->showVolume(75, true);
                    else if (m.kind == Undo)
                        bar->showUndoUntil(m.text, QDeadlineTimer(60000));
                    else
                        bar->showMessage(m.text, 60000, m.name);
                    settle();
                    const QString shown = bar->shownMessage();
                    const QByteArray at = QByteArray::number(width) + " px, playing \"" + now.left(6).toUtf8()
                                          + "\", \"" + m.text.left(12).toUtf8() + "\": \"" + shown.toUtf8() + '"';
                    int kept = 0;
                    while (kept < order.size() && bar->findChild<QWidget *>(order.at(kept))->isVisible())
                        ++kept;
                    QCOMPARE(bar->message(), m.text);
                    if (m.kind == Plain || m.kind == Undo)
                        QVERIFY2(readsWhole(m, shown), ("not whole at " + at).constData());
                    // Where nothing is left to make way (the narrowest bars)
                    // a volume message may have no room, as before; elsewhere
                    // it reads.
                    if (kept > 0 && !whole->isVisible()) {
                        QVERIFY2(!shown.isEmpty(), ("blank at " + at).constData());
                        QVERIFY2(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width(),
                                 ("cut by the label at " + at).constData());
                        if (m.kind == Volume)
                            QVERIFY2(shown == m.text || shown == QStringLiteral("75 %"), at.constData());
                    }
                    for (int i = 0; i < order.size(); ++i) {
                        auto *w = bar->findChild<QWidget *>(order.at(i));
                        const QByteArray what = order.at(i).toUtf8() + " at " + at;
                        // (The Undo button takes room of its own.)
                        if ((whole->isVisible() && m.kind != Undo)
                            || ((m.kind == Volume || m.kind == Muted) && before.contains(QStringLiteral("VolumeSlider")))) {
                            QVERIFY2(w->isVisible() == before.contains(order.at(i)), (what + ": shown or hidden").constData());
                            QVERIFY2(!w->isVisible() || w->geometry() == before.value(order.at(i)), (what + ": moved").constData());
                        } else {
                            // The most needed few, none that wasn't there
                            // (a volume message, only where the slider
                            // wasn't either).
                            QVERIFY2(!w->isVisible() || before.contains(order.at(i)), (what + ": came").constData());
                            QVERIFY2(w->isVisible() == (i < kept), (what + ": out of order").constData());
                        }
                    }
                    if (kept < before.size() && madeRoomAt == 0)
                        madeRoomAt = width;
                    if (m.kind == Undo)
                        bar->hideUndo();
                    else
                        bar->showMessage(QString(), 0);
                    settle();
                    if (QTest::currentTestFailed())
                        return;
                }
            }
        }
        qInfo("A message made room from %d px down", madeRoomAt);
        QVERIFY2(madeRoomAt > 0, "a message never made room");

        // The lowest window too, at its narrowest.
        host.resize(200, 150);
        QTRY_COMPARE(host.size(), QSize(200, 150));
        const int height = bar->sizeHint().height();
        bar->setGeometry(0, host.height() - height, host.width(), height);
        const Message &stopped = messages.last();
        bar->showMessage(stopped.text, 60000, stopped.name);
        settle();
        QVERIFY2(whole->isVisible() && readsWhole(stopped, bar->shownMessage()), qPrintable(bar->shownMessage()));
        // It comes and goes with the bar.
        bar->hide();
        QVERIFY(!whole->isVisible());
        bar->show();
        QVERIFY(whole->isVisible());
        bar->endMessage(stopped.text);
        QVERIFY(!whole->isVisible());
    }

    void volumeInReachAtEveryWidth()
    {
        // The everyday walks: Fit on a phone video gives a window about
        // 540-580 px wide, too narrow for the volume slider, so the volume
        // could be changed only by keys, the wheel or muting. At every width
        // the bar can have, the volume can now be seen and set with the
        // mouse: the slider, or the volume button, which, pointed at, opens
        // the slider upright above it, inside the window.
        QWidget host;
        // As the player's window, it takes the keyboard itself: Windows gives it
        // to a window's first control, the bar's, where nothing else does.
        host.setFocusPolicy(Qt::StrongFocus);
        host.setFocus();
        host.resize(1000, 400);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setNowPlaying(QStringLiteral("2 of 7 · Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4"));
        bar->setVolume(40);
        auto *slider = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *popup = host.findChild<QWidget *>(QStringLiteral("VolumePopup"));
        auto *upright = host.findChild<QSlider *>(QStringLiteral("VolumePopupSlider"));
        QVERIFY(slider && button);
        QVERIFY2(popup && upright, "no volume pop-up");
        QSignalSpy requested(bar, &ControlBar::volumeRequested);
        const auto point = [](QWidget *w, bool enter) {
            if (enter) {
                const QPointF at(w->width() / 2.0, w->height() / 2.0);
                QEnterEvent e(at, at, w->mapToGlobal(at));
                QApplication::sendEvent(w, &e);
            } else {
                QEvent e(QEvent::Leave);
                QApplication::sendEvent(w, &e);
            }
        };
        int popupFrom = 0;   // the widest width that needed the pop-up, for the log
        for (int width = 1000; width >= bar->essentialWidth(); width -= 2) {
            bar->setGeometry(0, host.height() - bar->sizeHint().height(), width, bar->sizeHint().height());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            const QByteArray at = QByteArray::number(width) + " px";
            QVERIFY2(button->isVisible() && bar->rect().contains(button->geometry()), ("volume button at " + at).constData());
            if (slider->isVisible()) {
                QVERIFY2(bar->rect().contains(slider->geometry()), ("slider clipped at " + at).constData());
                // No pop-up beside the slider.
                point(button, true);
                QVERIFY2(!popup->isVisible(), ("pop-up beside the slider at " + at).constData());
                point(button, false);
                continue;
            }
            if (popupFrom == 0)
                popupFrom = width;
            point(button, true);
            QVERIFY2(popup->isVisible() && bar->isVolumePopupShown(), ("no pop-up at " + at).constData());
            // Inside the window, above the button, the slider upright in it
            // and showing the level.
            const QRect shown = popup->geometry();
            const QRect buttonRect(button->mapTo(&host, QPoint(0, 0)), button->size());
            QVERIFY2(host.rect().contains(shown), ("pop-up outside the window at " + at).constData());
            QVERIFY2(shown.bottom() < buttonRect.top() && shown.left() <= buttonRect.center().x()
                         && shown.right() >= buttonRect.center().x(),
                     ("pop-up not above the button at " + at).constData());
            QVERIFY2(upright->isVisible() && upright->height() >= 60, ("slider too short at " + at).constData());
            QCOMPARE(upright->value(), 40);
            point(button, false);
        }
        QVERIFY2(popupFrom > 0, "never narrow enough to need the pop-up");
        qInfo("The volume pop-up stands in for the slider from %d px down", popupFrom);

        // At a phone video's fitted width: it sets the volume by a click, a
        // drag and the wheel, and it stays while the pointer is on it.
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(!slider->isVisible());
        point(button, true);
        QVERIFY(popup->isVisible());
        QVERIFY(bar->isInteracting());   // the controls don't fade under the pointer
        point(button, false);
        point(popup, true);              // on into the pop-up
        // The pointer itself there too: it closes when the pointer is away,
        // also with no Leave event.
        QCursor::setPos(popup->mapToGlobal(popup->rect().center()));
        requested.clear();
        QTest::mouseClick(upright, Qt::LeftButton, {}, QPoint(upright->width() / 2, upright->height() / 10));
        QVERIFY2(!requested.isEmpty() && requested.last().first().toDouble() >= 75,
                 qPrintable(QString::number(upright->value())));
        QTest::mousePress(upright, Qt::LeftButton, {}, QPoint(upright->width() / 2, upright->height() / 2));
        QTest::mouseMove(upright, QPoint(upright->width() / 2, upright->height() * 8 / 10));
        QTest::mouseRelease(upright, Qt::LeftButton, {}, QPoint(upright->width() / 2, upright->height() * 8 / 10));
        QVERIFY2(requested.last().first().toDouble() <= 35, qPrintable(QString::number(upright->value())));
        // The wheel over it is left to the window, which turns the volume
        // by 5 % a notch, as over the video (the window's own test,
        // wheelOverTheControlsTurnsTheVolumeAsOverTheVideo).
        const int before = upright->value();
        const qsizetype asked = requested.size();
        QWheelEvent wheel(QPointF(upright->width() / 2.0, upright->height() / 2.0),
                          upright->mapToGlobal(QPointF(upright->width() / 2.0, upright->height() / 2.0)), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(upright, &wheel);
        QVERIFY(!wheel.isAccepted());
        QCOMPARE(upright->value(), before);
        QCOMPARE(requested.size(), asked);
        // The level set elsewhere (keys, the wheel over the video) shows in it.
        bar->setVolume(70);
        QCOMPARE(upright->value(), 70);
        QCOMPARE(slider->value(), 70);

        // The pointer leaves: it closes a moment later (unless the pointer
        // is really still on it: the test moves it away first).
        QCursor::setPos(host.mapToGlobal(QPoint(host.width() - 5, 5)));
        point(popup, false);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->isVisible(), 3000);
        QVERIFY(!bar->isInteracting());

        // Open, then the window widens enough for the slider: it closes.
        point(button, true);
        QVERIFY(popup->isVisible());
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(slider->isVisible());
        QVERIFY(!popup->isVisible());

        // Open, the slider being dragged, and the window widens (or a
        // message ends): it stays until let go, so the drag isn't cut off and
        // the slider isn't left held; then it closes.
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        point(button, true);
        QVERIFY(popup->isVisible());
        QCursor::setPos(upright->mapToGlobal(upright->rect().center()));
        QTest::mousePress(upright, Qt::LeftButton, {}, upright->rect().center());
        QVERIFY(upright->isSliderDown());
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(slider->isVisible());
        QVERIFY2(popup->isVisible(), "closed in the middle of a drag");
        QTest::mouseRelease(upright, Qt::LeftButton, {}, upright->rect().center());
        QVERIFY(!upright->isSliderDown());
        QTRY_VERIFY_WITH_TIMEOUT(!popup->isVisible(), 3000);

        // Open, and the pointer moves away with no Leave event at all (macOS
        // with another app in front): it closes all the same.
        // (The real pointer is away first, so the window system sends none.)
        QCursor::setPos(host.mapToGlobal(QPoint(host.width() - 5, 5)));
        QTest::qWait(50);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        point(button, true);
        QVERIFY(popup->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!popup->isVisible(), 3000);

        // Open, then the controls hide (faded out, fullscreen): it goes too.
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        point(button, true);
        QVERIFY(popup->isVisible());
        bar->hide();
        QVERIFY(!popup->isVisible());
    }

    // The volume pop-up's close delay (0.4 s) is the pointer's time to come
    // back, however its leaving is seen. While it is open, its timer looks
    // at the pointer every 0.4 s, and a look that found the pointer away
    // before the Leave event came closed it at once: the delay was anything
    // from 0 to 0.4 s. A busy app reads the system's events late, and
    // tst_window_size's fitOnAPhoneVideoKeepsVolumeInReach failed so under
    // load. Here no Leave comes at all, so the timer's look alone sees the
    // pointer go; three times, at other points of its round.
    void volumePopupGivesTheWholeDelayHoweverTheLeavingIsSeen()
    {
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        auto *slider = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *popup = host.findChild<QWidget *>(QStringLiteral("VolumePopup"));
        auto *upright = host.findChild<QSlider *>(QStringLiteral("VolumePopupSlider"));
        QVERIFY(slider && button && popup && upright);
        QVERIFY(!slider->isVisible());
        LeaveHeldBack held;
        for (QWidget *w : {static_cast<QWidget *>(button), popup, static_cast<QWidget *>(upright)})
            w->installEventFilter(&held);

        for (int round = 0; round < 3; ++round) {
            const QByteArray at = "round " + QByteArray::number(round + 1);
            const QPointF mid(button->width() / 2.0, button->height() / 2.0);
            QCursor::setPos(button->mapToGlobal(button->rect().center()));
            QEnterEvent enter(mid, mid, button->mapToGlobal(mid));
            QApplication::sendEvent(button, &enter);
            QVERIFY2(popup->isVisible(), at.constData());
            const QPoint on = upright->mapToGlobal(upright->rect().center());
            QCursor::setPos(on);
            if ((QCursor::pos() - on).manhattanLength() > 2)
                VP_SKIP("The pointer can't be moved here (on a Mac: Terminal may not control this computer)");
            QTest::qWait(150 + 100 * round);   // another point of the timer's round each time
            QVERIFY2(popup->isVisible(), (at + ": closed under the pointer").constData());

            held.hiddenAt = -1;
            held.clock.start();
            QCursor::setPos(host.mapToGlobal(QPoint(host.width() - 5, 5)));
            QTRY_VERIFY2_WITH_TIMEOUT(!popup->isVisible(), (at + ": never closed").constData(), 3000);
            // The timer may fire up to 5 % early (a coarse timer); a late one
            // only makes the wait longer.
            QVERIFY2(held.hiddenAt >= 380,
                     qPrintable(QStringLiteral("%1: closed %2 ms after the pointer left")
                                    .arg(QString::fromUtf8(at)).arg(held.hiddenAt)));
        }
    }

    // Leave, come back, leave again: the first Leave came (the pointer
    // marked away), the pointer came back onto the pop-up before the close
    // timer looked, and left again while the app was busy, its Leave late.
    // The mark from the first leaving was still set, so the timer's next
    // look closed it at once: 0.1-0.2 s after the second leaving, not the
    // whole 0.4 s. Coming back now clears the mark, whether the pop-up's
    // Enter event says so or the timer sees the pointer back. The app is
    // kept from reading events (not a qWait) while the pointer is back, so
    // the timer can't look early however busy the computer is.
    void volumePopupGivesTheWholeDelayAfterComingBack()
    {
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 560, bar->sizeHint().height());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        auto *slider = bar->findChild<QSlider *>(QStringLiteral("VolumeSlider"));
        auto *button = bar->findChild<QAbstractButton *>(QStringLiteral("MuteButton"));
        auto *popup = host.findChild<QWidget *>(QStringLiteral("VolumePopup"));
        auto *upright = host.findChild<QSlider *>(QStringLiteral("VolumePopupSlider"));
        QVERIFY(slider && button && popup && upright);
        QVERIFY(!slider->isVisible());
        // The pop-up's close timer: the bar's one timer set to its delay
        // (the others get theirs only when started).
        QTimer *closer = nullptr;
        for (QTimer *t : bar->findChildren<QTimer *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (t->interval() == 400 && t->isSingleShot()) {
                QVERIFY2(!closer, "two timers could be the pop-up's");
                closer = t;
            }
        }
        QVERIFY2(closer, "no close timer of 0.4 s");
        LeaveHeldBack held;
        for (QWidget *w : {static_cast<QWidget *>(button), popup, static_cast<QWidget *>(upright)})
            w->installEventFilter(&held);
        const QPoint away = host.mapToGlobal(QPoint(host.width() - 5, 5));
        // A crossing event to the pop-up as the window system would send
        // it, past `held`.
        const auto cross = [&](QEvent &event) {
            popup->removeEventFilter(&held);
            QApplication::sendEvent(popup, &event);
            popup->installEventFilter(&held);
        };

        for (const bool enterSent : {true, false}) {
            const QByteArray at = enterSent ? "Enter sent on coming back" : "no Enter on coming back";
            held.enters = false;
            const QPointF mid(button->width() / 2.0, button->height() / 2.0);
            QCursor::setPos(button->mapToGlobal(button->rect().center()));
            QEnterEvent showing(mid, mid, button->mapToGlobal(mid));
            QApplication::sendEvent(button, &showing);
            QVERIFY2(popup->isVisible(), at.constData());
            held.enters = true;   // from here only this test's own
            const QPoint on = upright->mapToGlobal(upright->rect().center());
            QCursor::setPos(on);
            if ((QCursor::pos() - on).manhattanLength() > 2)
                VP_SKIP("The pointer can't be moved here (on a Mac: Terminal may not control this computer)");

            // Leaves, and this Leave comes.
            QCursor::setPos(away);
            QEvent leave(QEvent::Leave);
            cross(leave);
            QVERIFY2(popup->isVisible(), (at + ": closed at the Leave").constData());
            // Back on the pop-up.
            QCursor::setPos(on);
            if (enterSent) {
                const QPointF inside(popup->width() / 2.0, popup->height() / 2.0);
                QEnterEvent enter(inside, inside, popup->mapToGlobal(inside));
                cross(enter);
            } else {
                // The timer's look sees it back.
                QSignalSpy looked(closer, &QTimer::timeout);
                QVERIFY2(looked.wait(3000), (at + ": the timer never looked").constData());
                QVERIFY2(popup->isVisible(), (at + ": closed under the pointer").constData());
            }
            // Stays a while, the app reading no events: its timer can't look.
            QThread::msleep(250);
            // Leaves again; this Leave never comes.
            held.hiddenAt = -1;
            held.clock.start();
            QCursor::setPos(away);
            QTRY_VERIFY2_WITH_TIMEOUT(!popup->isVisible(), (at + ": never closed").constData(), 3000);
            // The timer may fire up to 5 % early (a coarse timer); a late one
            // only makes the wait longer.
            QVERIFY2(held.hiddenAt >= 380,
                     qPrintable(QStringLiteral("%1: closed %2 ms after the pointer left again")
                                    .arg(QString::fromUtf8(at)).arg(held.hiddenAt)));
        }
    }

    void sliderDragsLastThroughMessages()
    {
        // A drag of the volume slider, or of the seek bar, goes on to where
        // it is let go, also when a message or a new file's label shows
        // meanwhile: the next file starts, a file can't be played, or the
        // level is said ("Volume 40 %"). Making room for those, the bar hid
        // the volume slider and showed it again, which let go of the
        // pointer: the level stayed where the message came (the volume and
        // seeking walk, at 0.456 of 1).
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        const auto place = [&](int width) {
            bar->setGeometry(0, host.height() - bar->sizeHint().height(), width, bar->sizeHint().height());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        place(1000);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        const QString first = QStringLiteral("2 of 7 · Day 2 - Phone.mp4");
        bar->setNowPlaying(first, QStringLiteral("Day 2 - Phone.mp4"));
        bar->setDuration(600);
        bar->setSeekable(true);
        bar->setPosition(60);
        bar->setVolume(20);
        auto *volume = bar->findChild<JumpSlider *>(QStringLiteral("VolumeSlider"));
        auto *seek = bar->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        auto *popup = host.findChild<QWidget *>(QStringLiteral("VolumePopup"));
        QVERIFY(volume && seek && popup);
        QSignalSpy volumeAsked(bar, &ControlBar::volumeRequested);
        QSignalSpy seekAsked(bar, &ControlBar::seekRequested);

        // What can come mid-drag: each one re-lays out the bar.
        const QString longMessage =
            QStringLiteral("Couldn't play \"A rather long file name that wants a lot of room in the bar.mkv\"");
        const QList<std::pair<const char *, std::function<void()>>> interruptions = {
            {"the level said", [&] { bar->showMessage(QStringLiteral("Volume 40 %"), 1500); }},
            {"the next file's label", [&] { bar->setNowPlaying(QStringLiteral("3 of 7 · Day 3 - Beach.mp4"), QStringLiteral("Day 3 - Beach.mp4")); }},
            {"a long message", [&] { bar->showMessage(longMessage); }},
            {"the message gone", [&] { bar->showMessage(QString(), 0); }},
            {"the first label again", [&] { bar->setNowPlaying(first, QStringLiteral("Day 2 - Phone.mp4")); }},
        };

        // Presses on `slider` at fraction `from` of its width, then moves on
        // through `to` (one move per interruption, each after it), and lets
        // go at the last; past either end counts too, as a person's hand
        // overshoots. Through the window, as the system's mouse comes: only
        // so does Qt pick the widget that gets each move (sent straight to
        // the slider, a move reaches it however the bar was laid out).
        // Fails at the first move the slider doesn't follow.
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        const auto drag = [&](JumpSlider *slider, double from, const QList<double> &to, const QByteArray &what) {
            const auto at = [&](double f) { return QPoint(int(f * slider->width()), slider->height() / 2); };
            const auto inWindow = [&](double f) { return slider->mapTo(&host, at(f)); };
            const auto expected = [&](double f) {
                return std::clamp(slider->valueAt(at(f).x()), slider->minimum(), slider->maximum());
            };
            // Within a pixel's worth of value.
            const int slack = std::max(1, (slider->maximum() - slider->minimum()) / std::max(1, slider->width() - 20));
            QTest::mousePress(window, Qt::LeftButton, {}, inWindow(from));
            QVERIFY2(slider->isSliderDown(), what.constData());
            for (qsizetype i = 0; i < to.size(); ++i) {
                const QByteArray step = what + ", after " + interruptions.at(i % interruptions.size()).first;
                interruptions.at(i % interruptions.size()).second();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
                QVERIFY2(slider->isVisible() && slider->isSliderDown(), step.constData());
                QTest::mouseMove(window, inWindow(to.at(i)));
                QVERIFY2(std::abs(slider->sliderPosition() - expected(to.at(i))) <= slack,
                         qPrintable(QString::fromUtf8(step) + QStringLiteral(": at %1, wanted %2")
                                                                   .arg(slider->sliderPosition())
                                                                   .arg(expected(to.at(i)))));
            }
            QTest::mouseRelease(window, Qt::LeftButton, {}, inWindow(to.last()));
            QVERIFY2(!slider->isSliderDown(), what.constData());
            QVERIFY2(std::abs(slider->value() - expected(to.last())) <= slack,
                     qPrintable(QString::fromUtf8(what) + QStringLiteral(": let go at %1, wanted %2")
                                                              .arg(slider->value())
                                                              .arg(expected(to.last()))));
        };

        // The volume, wide: the slider stays where it is, and the sound
        // follows the hand to the end, past it, and back.
        drag(volume, 0.3, {0.45, 0.6, 0.8, 1.2, 0.7}, "volume");
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(volume->value(), volume->valueAt(int(0.7 * volume->width())));
        QCOMPARE(volumeAsked.last().first().toDouble(), double(volume->value()));
        QVERIFY(!popup->isVisible());
        drag(volume, 0.7, {0.5, 0.3, 0.1, -0.5, -0.2}, "volume down to 0");
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(volume->value(), 0);
        QCOMPARE(volumeAsked.last().first().toDouble(), 0.0);

        // The seek bar, the same: let go, it seeks to where the hand is.
        drag(seek, 0.2, {0.3, 0.5, 0.6, 0.9, 0.75}, "seek bar");
        QVERIFY(!QTest::currentTestFailed());
        QVERIFY(!seekAsked.isEmpty());
        QCOMPARE(seekAsked.last().at(1).toBool(), true);   // an exact seek on letting go
        QVERIFY2(std::abs(seekAsked.last().first().toDouble() - seek->value() / 1000.0) < 0.01,
                 qPrintable(QString::number(seekAsked.last().first().toDouble())));

        // Narrower, where a message leaves the slider no room: while it
        // is held, it stays; let go, the bar makes room as without a drag,
        // and the volume button's pop-up stands in for it.
        bar->showMessage(QString(), 0);
        bar->setNowPlaying(first, QStringLiteral("Day 2 - Phone.mp4"));
        // (A longer one shows above the bar, and the slider stays.)
        const QString added = QStringLiteral("Added Day 4.mp4 to the playlist");
        int narrow = 0;
        for (int width = 1000; width >= bar->essentialWidth(); width -= 4) {
            place(width);
            if (!volume->isVisible())
                break;
            bar->showMessage(added);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            const bool hidden = !volume->isVisible();
            bar->showMessage(QString(), 0);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            if (hidden) {
                narrow = width;
                break;
            }
        }
        QVERIFY2(narrow > 0, "no width where a message hides the slider");
        QVERIFY(volume->isVisible());
        const auto onVolume = [&](int x) { return volume->mapTo(&host, QPoint(x, volume->height() / 2)); };
        QTest::mousePress(window, Qt::LeftButton, {}, onVolume(volume->width() / 2));
        bar->showMessage(added);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY2(volume->isVisible() && volume->isSliderDown(), QByteArray::number(narrow).constData());
        QVERIFY(bar->rect().contains(volume->geometry()));
        QVERIFY(!popup->isVisible());
        QTest::mouseMove(window, onVolume(volume->width() * 9 / 10));
        QTest::mouseRelease(window, Qt::LeftButton, {}, onVolume(volume->width() * 9 / 10));
        QCOMPARE(volume->value(), volume->valueAt(volume->width() * 9 / 10));
        QTRY_VERIFY2(!volume->isVisible(), "the slider kept after the drag, with no room for it");
        QCOMPARE(volumeAsked.last().first().toDouble(), double(volume->value()));
    }

    void heldSliderStaysWholeOnANarrowingBar()
    {
        // The bar narrows while the volume slider is held (auto-fit to a
        // narrow video with the playlist open): the slider stays whole and
        // in use down to the narrowest bar the window allows. It shrinks to
        // the room left; where even that is too little, previous and next
        // step aside until it is let go. The sound never jumps when the
        // slider changes under the hand: each move turns it by as much as
        // the hand moved. Let go, the bar is as a fresh one would be.
        // (The review of #275: under about 290 px the held slider was cut
        // off at the bar's right edge.)
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        const int barHeight = bar->sizeHint().height();
        const auto place = [&](ControlBar *b, int width) {
            b->setGeometry(0, host.height() - barHeight, width, barHeight);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        place(bar, 1000);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        const QString playing = QStringLiteral("2 of 7 · Day 2 - Phone.mp4");
        const QString name = QStringLiteral("Day 2 - Phone.mp4");
        bar->setNowPlaying(playing, name);
        bar->setVolume(50);
        auto *volume = bar->findChild<JumpSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        const int fullWidth = volume->width();
        const int essential = bar->essentialWidth();
        const QList<QWidget *> row = {bar->findChild<QWidget *>(QStringLiteral("PreviousButton")),
                                      bar->findChild<QWidget *>(QStringLiteral("PlayPauseButton")),
                                      bar->findChild<QWidget *>(QStringLiteral("NextButton")),
                                      bar->findChild<QWidget *>(QStringLiteral("MuteButton"))};
        QVERIFY(!row.contains(nullptr));

        // A fresh bar with the same text at `width`: which controls it shows.
        const auto shownBy = [&](ControlBar *b) {
            QStringList shown;
            for (QWidget *w : b->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                if (w->isVisibleTo(b))
                    shown << w->objectName() + QLatin1Char(':') + QString::number(w->width());
            }
            shown.sort();
            return shown;
        };
        const auto sameAsFresh = [&](int width, const QByteArray &what) {
            ControlBar fresh(&host);
            fresh.setNowPlaying(playing, name);
            fresh.show();
            place(&fresh, width);
            QCOMPARE(shownBy(bar), shownBy(&fresh));
            QVERIFY2(!QTest::currentTestFailed(), what.constData());
        };

        // Pressed in its middle, through the window as the system's mouse
        // comes (only so does Qt keep the grab Qt gives a pressed slider).
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = volume->mapTo(&host, QPoint(volume->width() / 2, volume->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(volume->isSliderDown());
        // The hand moves 4 px; the level follows by about as much, in the
        // same direction, wherever the slider is now: never a jump.
        int step = 4;
        const auto moveAndCheck = [&](const QByteArray &where) {
            const int before = volume->value();
            if (before > 80)
                step = -4;
            else if (before < 20)
                step = 4;
            hand.rx() += step;
            QTest::mouseMove(window, hand);
            const int moved = volume->value() - before;
            // A pixel's worth is under 3 % on the smallest slider; 4 px
            // turn it by no more than 4 of those, give or take one.
            QVERIFY2(step > 0 ? moved > 0 && moved <= 14 : moved < 0 && moved >= -14,
                     qPrintable(QString::fromUtf8(where) + QStringLiteral(": the hand moved %1 px, the level %2 (from %3)")
                                                               .arg(step).arg(moved).arg(before)));
        };

        for (int width = 640; width >= essential; width -= 3) {
            place(bar, width);
            const QByteArray at = "at " + QByteArray::number(width) + " px";
            QVERIFY2(volume->isVisible() && volume->isSliderDown(), at.constData());
            // Whole: inside the bar, as wide as the smallest usable slider,
            // and over none of the buttons beside it.
            QVERIFY2(bar->rect().contains(volume->geometry()), qPrintable(at + ": cut off at the bar's edge"));
            QVERIFY2(volume->width() >= 48, at.constData());
            for (QWidget *w : row) {
                QVERIFY2(!w->isVisible() || !w->geometry().intersects(volume->geometry()),
                         qPrintable(at + ": over " + w->objectName().toUtf8()));
            }
            // Play and the volume button stay, and so does the window's
            // room for previous and next.
            QVERIFY2(row.at(1)->isVisible() && row.at(3)->isVisible(), at.constData());
            QVERIFY2(bar->essentialWidth() == essential, at.constData());
            moveAndCheck(at);
        }
        // Wider again, still held: the slider grows back to its own width
        // and previous and next return.
        place(bar, 900);
        QVERIFY(volume->isSliderDown());
        QCOMPARE(volume->width(), fullWidth);
        QVERIFY(row.at(0)->isVisible() && row.at(2)->isVisible());
        moveAndCheck("widened again");
        // And narrow once more, then let go there: the bar is as a fresh one.
        place(bar, essential);
        moveAndCheck("narrowest again");
        const int level = volume->value();
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!volume->isSliderDown());
        QCOMPARE(volume->value(), level);
        QVERIFY(!volume->isVisible());   // no room: the volume button's pop-up stands in
        QVERIFY(row.at(0)->isVisible() && row.at(2)->isVisible());
        sameAsFresh(essential, "let go at the narrowest");
        place(bar, 1000);
        QVERIFY(volume->isVisible());
        QCOMPARE(volume->width(), fullWidth);
        sameAsFresh(1000, "widened after letting go");
    }

    void heldSliderStaysThroughANarrowingWithAMessage()
    {
        // The safeguard that keeps a held slider when it no longer leaves a
        // message its room: the bar narrows mid-drag while a message shows.
        // At 420 px the slider still fits whole beside the volume button,
        // but not with the message's room too, which hides it without a
        // drag. Held, it stays, at its own width, and follows the hand; let
        // go, it makes room.
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        const int barHeight = bar->sizeHint().height();
        const auto place = [&](int width) {
            bar->setGeometry(0, host.height() - barHeight, width, barHeight);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        place(1000);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setNowPlaying(QStringLiteral("2 of 7 · Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4"));
        bar->setVolume(50);
        auto *volume = bar->findChild<JumpSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        const int fullWidth = volume->width();
        const QString longMessage =
            QStringLiteral("Couldn't play \"A rather long file name that wants a lot of room in the bar.mkv\"");

        // Without a drag, 420 px and the message leave no room for the slider.
        place(420);
        bar->showMessage(longMessage);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY(!volume->isVisible());
        bar->showMessage(QString(), 0);
        place(1000);
        QVERIFY(volume->isVisible());

        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = volume->mapTo(&host, QPoint(volume->width() / 2, volume->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(volume->isSliderDown());
        bar->showMessage(longMessage);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        for (int width : {900, 700, 560, 480, 420}) {
            place(width);
            const QByteArray at = "at " + QByteArray::number(width) + " px";
            QVERIFY2(volume->isVisible() && volume->isSliderDown(), at.constData());
            QVERIFY2(volume->width() == fullWidth, at.constData());   // not squeezed: room enough
            QVERIFY2(bar->rect().contains(volume->geometry()), at.constData());
            const int before = volume->value();
            hand.rx() += 6;
            QTest::mouseMove(window, hand);
            QVERIFY2(volume->value() > before, qPrintable(at + ": the level didn't follow the hand"));
        }
        // Held, the others make room around the slider: the message reads.
        QCOMPARE(bar->message(), longMessage);
        QVERIFY(!bar->shownMessage().isEmpty());
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!volume->isSliderDown());
        QTRY_VERIFY2(!volume->isVisible(), "the slider kept after the drag, with no room for it");
        // Let go, the bar makes room for the message as without a drag.
        QTRY_VERIFY(!bar->shownMessage().isEmpty());
    }

    void heldSliderLetGoWithoutARelease_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<bool>("macStyle");   // ClickSetsSliderStyle
        for (const bool mac : {false, true}) {
            const char *const style = mac ? ", Mac's way" : "";
            // The release never reaches the player, and then the mouse comes
            // back with no button held: a move over the slider, or elsewhere.
            QTest::addRow("a move with no button%s", style) << QStringLiteral("move") << mac;
            QTest::addRow("a move with no button, away from it%s", style) << QStringLiteral("move-away") << mac;
            // Or the next thing is a click somewhere else.
            QTest::addRow("a click elsewhere%s", style) << QStringLiteral("click") << mac;
            // A window that pops up mid-drag takes the release: a modal one
            // (the player's own window gets no mouse while it is up) or a menu.
            QTest::addRow("a modal dialog took it%s", style) << QStringLiteral("modal") << mac;
            QTest::addRow("a menu took it%s", style) << QStringLiteral("menu") << mac;
        }
    }

    void heldSliderLetGoWithoutARelease()
    {
        // While the volume slider is held on a narrow bar, previous and next
        // step aside (heldSliderStaysWholeOnANarrowingBar). If the system
        // never delivers the release (the pointer let go outside the window,
        // a dialog or menu came up and took it, the grab was broken), the
        // slider stayed held: previous and next stayed aside until the next
        // press on the slider itself (the review of #277). The hold has
        // ended once the mouse is seen with its button up, or pressed
        // anew: then the slider is let go, and the bar is as without a drag.
        QFETCH(QString, how);
        QFETCH(bool, macStyle);
        ClickSetsSliderStyle clickSets;
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        const int barHeight = bar->sizeHint().height();
        const auto place = [&](int width) {
            bar->setGeometry(0, host.height() - barHeight, width, barHeight);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        place(1000);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setNowPlaying(QStringLiteral("2 of 7 · Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4"));
        bar->setVolume(50);
        auto *volume = bar->findChild<JumpSlider *>(QStringLiteral("VolumeSlider"));
        auto *previous = bar->findChild<QWidget *>(QStringLiteral("PreviousButton"));
        auto *next = bar->findChild<QWidget *>(QStringLiteral("NextButton"));
        QVERIFY(volume && previous && next);
        if (macStyle)
            volume->setStyle(&clickSets);

        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = volume->mapTo(&host, QPoint(volume->width() / 2, volume->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(volume->isSliderDown());
        place(bar->essentialWidth());
        hand.rx() += 2;
        QTest::mouseMove(window, hand);
        // Held at the narrowest bar: previous and next are aside.
        QVERIFY(volume->isSliderDown());
        QVERIFY(!previous->isVisible() && !next->isVisible());
        const int level = volume->value();

        // The mouse as the system sends it, with no button held (QTest's
        // own moves would say the left one still is).
        const auto moveWithNoButton = [&](const QPoint &to) {
            QTestPrivate::qtestMouseButtons = Qt::NoButton;
            QTest::lastMouseTimestamp += 20;
            qt_handleMouseEvent(window, to, window->mapToGlobal(to), Qt::NoButton, Qt::NoButton, QEvent::MouseMove,
                                Qt::NoModifier, QTest::lastMouseTimestamp);
            QCoreApplication::processEvents();
        };
        QDialog dialog(&host);
        QMenu menu(&host);
        menu.addAction(QStringLiteral("Something"));
        if (how == QLatin1String("move")) {
            moveWithNoButton(hand + QPoint(6, 0));
        } else if (how == QLatin1String("move-away")) {
            moveWithNoButton(QPoint(host.width() / 2, 40));
        } else if (how == QLatin1String("click")) {
            // Qt sends the pointer's way there first, with the button up as
            // it really is: the bar is laid out anew before the click lands.
            QTest::mouseClick(window, Qt::LeftButton, {}, QPoint(host.width() / 2, 40));
        } else if (how == QLatin1String("modal")) {
            dialog.setWindowModality(Qt::ApplicationModal);
            dialog.setGeometry(host.geometry().topLeft().x() + 600, host.geometry().topLeft().y() + 20, 200, 100);
            dialog.show();
            QVERIFY(QTest::qWaitForWindowExposed(&dialog));
            QTest::mouseRelease(window, Qt::LeftButton, {}, hand);   // blocked by the dialog: lost
            QVERIFY2(volume->isSliderDown(), "the release reached the slider: no lost release to test");
            dialog.close();
            QTRY_VERIFY(!dialog.isVisible());
            moveWithNoButton(hand + QPoint(3, 0));
        } else if (how == QLatin1String("menu")) {
            menu.popup(window->mapToGlobal(QPoint(100, 40)));
            QVERIFY(QTest::qWaitForWindowExposed(&menu));
            QTest::mouseRelease(window, Qt::LeftButton, {}, hand);   // to the menu
            menu.close();
            QTRY_VERIFY(!menu.isVisible());
            if (volume->isSliderDown())
                moveWithNoButton(hand + QPoint(3, 0));
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QVERIFY2(!volume->isSliderDown(), "still held");
        QVERIFY2(previous->isVisible() && next->isVisible(), "previous and next still aside");
        // The level is where the hand left it: a move with no button turns
        // nothing.
        QCOMPARE(volume->value(), level);

        // And the slider works as before: pressed and moved, it follows.
        place(1000);
        QTRY_VERIFY(volume->isVisible());
        hand = volume->mapTo(&host, QPoint(volume->width() / 4, volume->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(volume->isSliderDown());
        const int pressedAt = volume->value();
        hand.rx() += volume->width() / 2;
        QTest::mouseMove(window, hand);
        QVERIFY(volume->value() > pressedAt);
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!volume->isSliderDown());
    }

    void heldSeekBarDoesntFollowAMoveWithNoButton_data()
    {
        QTest::addColumn<bool>("macStyle");   // ClickSetsSliderStyle
        QTest::newRow("QSlider holds it") << false;
        QTest::newRow("Mac's way") << true;
    }

    void heldSeekBarDoesntFollowAMoveWithNoButton()
    {
        // The same lost release on the seek bar, which follows the pointer
        // even with no button (for the time under it): the hand let go, and
        // its next moves over the bar went on seeking.
        QFETCH(bool, macStyle);
        ClickSetsSliderStyle clickSets;
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setDuration(600);
        bar->setSeekable(true);
        bar->setPosition(60);
        auto *seek = bar->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        if (macStyle)
            seek->setStyle(&clickSets);
        QSignalSpy seekAsked(bar, &ControlBar::seekRequested);
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = seek->mapTo(&host, QPoint(seek->width() / 4, seek->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(seek->isSliderDown());
        hand.rx() += 30;
        QTest::mouseMove(window, hand);
        const int at = seek->sliderPosition();

        QTestPrivate::qtestMouseButtons = Qt::NoButton;
        const QPoint away = seek->mapTo(&host, QPoint(seek->width() * 3 / 4, seek->height() / 2));
        QTest::lastMouseTimestamp += 20;
        qt_handleMouseEvent(window, away, window->mapToGlobal(away), Qt::NoButton, Qt::NoButton, QEvent::MouseMove,
                            Qt::NoModifier, QTest::lastMouseTimestamp);
        QCoreApplication::processEvents();
        QVERIFY2(!seek->isSliderDown(), "still held");
        QCOMPARE(seek->sliderPosition(), at);
        // Let go where the hand let go: one exact seek there, as a release.
        QVERIFY(!seekAsked.isEmpty());
        QCOMPARE(seekAsked.last().at(1).toBool(), true);
        QVERIFY2(std::abs(seekAsked.last().first().toDouble() - at / 1000.0) < 0.01,
                 qPrintable(QString::number(seekAsked.last().first().toDouble())));
    }

    void heldSeekBarLetsGoWhenItGoesOutOfSight_data()
    {
        heldSeekBarDoesntFollowAMoveWithNoButton_data();
    }

    void heldSeekBarLetsGoWhenItGoesOutOfSight()
    {
        // The window minimised (or hidden) while the seek bar is held, and
        // the button let go outside it: that release never comes. The bar
        // counted as held until the mouse was over the window again, and
        // the film stayed at its end meanwhile, with the next file waiting.
        QFETCH(bool, macStyle);
        ClickSetsSliderStyle clickSets;
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        bar->setGeometry(0, host.height() - bar->sizeHint().height(), 1000, bar->sizeHint().height());
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setDuration(600);
        bar->setSeekable(true);
        bar->setPosition(60);
        auto *seek = bar->findChild<JumpSlider *>(QStringLiteral("SeekSlider"));
        QVERIFY(seek);
        if (macStyle)
            seek->setStyle(&clickSets);
        QSignalSpy held(bar, &ControlBar::seekBarHeld);
        QSignalSpy seekAsked(bar, &ControlBar::seekRequested);
        const auto on = [&](double part) {
            return seek->mapTo(&host, QPoint(int(part * seek->width()), seek->height() / 2));
        };
        QTest::mousePress(host.windowHandle(), Qt::LeftButton, {}, on(0.25));
        QTest::mouseMove(host.windowHandle(), on(0.5));
        QVERIFY(seek->isSliderDown());
        QCOMPARE(held, QList<QVariantList>{{true}});
        const int at = seek->sliderPosition();
        seekAsked.clear();

        host.hide();
        QVERIFY2(!seek->isSliderDown(), "still held");
        QCOMPARE(held, (QList<QVariantList>{{true}, {false}}));
        // As a release there: one exact seek to where the hand was.
        QCOMPARE(seekAsked.count(), 1);
        QCOMPARE(seekAsked.first().at(1).toBool(), true);
        QVERIFY2(std::abs(seekAsked.first().first().toDouble() - at / 1000.0) < 0.01,
                 qPrintable(QString::number(seekAsked.first().first().toDouble())));

        // Back again, the bar is really let go: the pointer passing over it
        // seeks nowhere, with the button up or still down from before.
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        for (const Qt::MouseButton button : {Qt::LeftButton, Qt::NoButton}) {
            const QPoint to = on(button == Qt::NoButton ? 0.75 : 0.8);
            QTestPrivate::qtestMouseButtons = button;
            QTest::lastMouseTimestamp += 20;
            qt_handleMouseEvent(host.windowHandle(), to, host.windowHandle()->mapToGlobal(to), button, Qt::NoButton,
                                QEvent::MouseMove, Qt::NoModifier, QTest::lastMouseTimestamp);
            QCoreApplication::processEvents();
        }
        QCOMPARE(seekAsked.count(), 1);
        QCOMPARE(seek->sliderPosition(), at);
    }

    void heldVolumeStaysWhereTheHandLeftIt_data()
    {
        QTest::addColumn<int>("start");
        QTest::addColumn<bool>("macStyle");   // ClickSetsSliderStyle
        for (const bool mac : {false, true}) {
            for (const int start : {5, 50, 95})
                QTest::addRow("%d %%%s", start, mac ? ", Mac's way" : "") << start << mac;
        }
    }

    void heldVolumeStaysWhereTheHandLeftIt()
    {
        // The bar narrows again and again under a held volume slider (the
        // window resized by hand, the playlist open), while the hand shakes
        // by a pixel or two. Back where it was pressed, the hand
        // finds the level it pressed at. Each re-measure of the slider used
        // to round by up to a point, and the errors added up: 50 % ended at
        // 62 % after 36 narrowings (the review of #277), at 72 % after
        // narrowing to the smallest and widening back.
        QFETCH(int, start);
        QFETCH(bool, macStyle);
        ClickSetsSliderStyle clickSets;
        QWidget host;
        host.resize(1000, 300);
        auto *bar = new ControlBar(&host);
        const int barHeight = bar->sizeHint().height();
        const auto place = [&](int width) {
            bar->setGeometry(0, host.height() - barHeight, width, barHeight);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        place(1000);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        bar->setNowPlaying(QStringLiteral("2 of 7 · Day 2 - Phone.mp4"), QStringLiteral("Day 2 - Phone.mp4"));
        bar->setVolume(start);
        auto *volume = bar->findChild<JumpSlider *>(QStringLiteral("VolumeSlider"));
        QVERIFY(volume);
        if (macStyle)
            volume->setStyle(&clickSets);
        const int fullWidth = volume->width();

        // Pressed on the handle itself, so the level doesn't jump.
        QStyleOptionSlider opt;
        opt.initFrom(volume);
        opt.orientation = Qt::Horizontal;
        opt.minimum = volume->minimum();
        opt.maximum = volume->maximum();
        opt.sliderPosition = opt.sliderValue = start;
        const QRect handle = volume->style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, volume);
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        const QPoint pressed = volume->mapTo(&host, handle.center());
        QPoint hand = pressed;
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(volume->isSliderDown());
        QCOMPARE(volume->value(), start);

        int shake = 0;
        int narrowest = fullWidth;
        const auto narrowTo = [&](int width) {
            place(width);
            narrowest = std::min(narrowest, volume->width());
            // A hand at rest still shakes, unevenly: a pixel right, one
            // more, two back.
            static constexpr int kShake[] = {1, 1, -2};
            hand.rx() += kShake[shake++ % 3];
            QTest::mouseMove(window, hand);
        };
        const auto handBack = [&](const QByteArray &where) {
            if (hand != pressed) {
                hand = pressed;
                QTest::mouseMove(window, hand);
            }
            QVERIFY2(volume->value() == start,
                     qPrintable(QString::fromUtf8(where) + QStringLiteral(": the hand is back, the level %1, pressed at %2")
                                                               .arg(volume->value()).arg(start)));
        };
        const int essential = bar->essentialWidth();
        for (int width = 640; width >= essential; --width)
            narrowTo(width);
        QVERIFY(narrowest < fullWidth);   // it was squeezed on the way
        handBack("narrowed to the smallest");
        for (int width = essential; width <= 640; ++width)
            narrowTo(width);
        handBack("widened back");
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!volume->isSliderDown());
        QCOMPARE(volume->value(), start);
    }

    void heldUprightSliderFollowsTheHandAfterAResize()
    {
        // The volume pop-up's slider is upright, its maximum at the top.
        // Changed in size while held, it goes on counting from the press
        // (heldVolumeStaysWhereTheHandLeftIt): up is still louder.
        QWidget host;
        host.resize(200, 400);
        auto *slider = new JumpSlider(Qt::Vertical, &host);
        slider->setRange(0, 100);
        slider->setValue(50);
        slider->setGeometry(80, 20, 30, 300);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        QStyleOptionSlider opt;
        opt.initFrom(slider);
        opt.orientation = Qt::Vertical;
        opt.minimum = 0;
        opt.maximum = 100;
        opt.sliderPosition = opt.sliderValue = 50;
        opt.upsideDown = true;
        const QRect handle = slider->style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, slider);
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = slider->mapTo(&host, handle.center());
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(slider->isSliderDown());
        QCOMPARE(slider->value(), 50);
        slider->setGeometry(80, 40, 30, 200);
        hand.ry() -= 20;
        QTest::mouseMove(window, hand);
        const int up = slider->value();
        QVERIFY2(up > 50, qPrintable(QString::number(up)));
        hand.ry() += 40;
        QTest::mouseMove(window, hand);
        QVERIFY2(slider->value() < 50, qPrintable(QString::number(slider->value())));
        hand.ry() -= 20;
        QTest::mouseMove(window, hand);
        QCOMPARE(slider->value(), 50);   // back where it was pressed
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!slider->isSliderDown());
    }

    void heldSliderKeepsItsHoldThroughAnotherButton_data()
    {
        QTest::addColumn<bool>("macStyle");   // ClickSetsSliderStyle
        QTest::newRow("QSlider holds it") << false;
        QTest::newRow("Mac's way") << true;
    }

    void heldSliderKeepsItsHoldThroughAnotherButton()
    {
        // A right click on the held slider, the left button still down: the
        // hold goes on, and ends with the left button's release.
        QFETCH(bool, macStyle);
        ClickSetsSliderStyle clickSets;
        QWidget host;
        host.resize(400, 200);
        auto *slider = new JumpSlider(Qt::Horizontal, &host);
        if (macStyle)
            slider->setStyle(&clickSets);
        slider->setRange(0, 100);
        slider->setValue(30);
        slider->setGeometry(20, 80, 300, 30);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        QWindow *window = host.windowHandle();
        QVERIFY(window);
        QPoint hand = slider->mapTo(&host, QPoint(slider->width() / 2, slider->height() / 2));
        QTest::mousePress(window, Qt::LeftButton, {}, hand);
        QVERIFY(slider->isSliderDown());
        QTest::mousePress(window, Qt::RightButton, {}, hand);
        QTest::mouseRelease(window, Qt::RightButton, {}, hand);
        QVERIFY(slider->isSliderDown());
        const int before = slider->value();
        hand.rx() += 30;
        QTest::mouseMove(window, hand);
        QVERIFY2(slider->isSliderDown(), "let go by the other button");
        QVERIFY(slider->value() > before);
        QTest::mouseRelease(window, Qt::LeftButton, {}, hand);
        QVERIFY(!slider->isSliderDown());
    }

    void nowPlayingReadsAtEveryWidth()
    {
        // The review of the third first-use walk: about 590-620 px wide the
        // volume slider still fitted and left the label by the clock no room
        // at all, so even "2 of 5" went; about 520 px wide it read "…". Half
        // of a laptop screen is that wide. At every width the bar can have,
        // the label must read: the place in the list whole, or a few letters
        // of the name, or nothing; never a stub. And it outranks the volume
        // slider, which the keys and the mute button stand in for.
        QWidget host;
        host.resize(1600, 200);
        auto *bar = new ControlBar(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        auto *label = bar->findChild<QLabel *>(QStringLiteral("NowPlayingLabel"));
        auto *volume = bar->findChild<QWidget *>(QStringLiteral("VolumeSlider"));
        auto *time = bar->findChild<QWidget *>(QStringLiteral("TimeLabel"));
        QVERIFY(label && volume && time);
        const QChar ellipsis(0x2026);
        const auto letters = [ellipsis](const QString &s) { return s.size() - s.count(ellipsis); };

        struct Case
        {
            QString place;   // "2 of 5", or empty for a single file
            QString name;
        };
        const QList<Case> cases = {
            {QString(), QString()},   // nothing loaded
            {QString(), QStringLiteral("Just one film with a fairly long name.mp4")},
            {QStringLiteral("2 of 5"), QStringLiteral("Episode 01 - The long summer (director's cut).mkv")},
            {QStringLiteral("148 of 1203"), QStringLiteral("Concert recording, second night, encore and credits.mp4")},
            {QStringLiteral("3 of 8"), QStringLiteral("a.mp4")},
        };
        int volumeFrom = 0;   // the narrowest width that showed the slider, for the log
        for (const Case &c : cases) {
            const QString text = c.place.isEmpty() ? c.name : c.place + QStringLiteral(" · ") + c.name;
            bar->setNowPlaying(text, c.name);
            for (int width = 900; width >= bar->essentialWidth(); --width) {
                bar->setGeometry(0, 0, width, bar->sizeHint().height());
                // The row lays out again for what the bar hid or showed.
                QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
                const QString shown = label->isVisibleTo(bar) ? label->text() : QString();
                const QByteArray at = QByteArray::number(width) + " px, \"" + text.toUtf8() + "\": \""
                                      + shown.toUtf8() + '"';
                // What shows fits the label (no clipped letters).
                QVERIFY2(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width(), at.constData());
                if (text.isEmpty()) {
                    QVERIFY2(shown.isEmpty(), at.constData());
                    continue;
                }
                // Readable or nothing: never a lone "…" or "3 o…".
                if (!shown.isEmpty()) {
                    QVERIFY2(letters(shown) >= std::min<qsizetype>(ControlBar::kNameLetters, text.size()), at.constData());
                    if (!c.place.isEmpty())
                        QVERIFY2(shown == c.place || shown.startsWith(c.place + QStringLiteral(" · ")), at.constData());
                }
                // Not hidden for nothing: at 760 px there is room for both.
                if (width >= 760)
                    QVERIFY2(volume->isVisibleTo(bar), at.constData());
                // The slider only with the label readable beside it.
                if (volume->isVisibleTo(bar)) {
                    QVERIFY2(!shown.isEmpty(), at.constData());
                    if (volumeFrom == 0 || width < volumeFrom)
                        volumeFrom = width;
                }
            }
            // Wide, it all shows (wide enough for the longest name with any
            // font: CI's fonts run wider than a desktop's).
            bar->setGeometry(0, 0, 1600, bar->sizeHint().height());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCOMPARE(label->text(), text);
            QVERIFY(volume->isVisibleTo(bar) && time->isVisibleTo(bar));
        }
        qInfo("With something playing, the volume slider shows from %d px", volumeFrom);

        // A new text at the same width weighs the slider again: a list
        // loaded into an empty window, or the place gaining a digit.
        const QString name = QStringLiteral("Episode 01 - The long summer.mkv");
        for (int width = 560; width <= 720; ++width) {
            bar->setNowPlaying(QString());
            bar->setGeometry(0, 0, width, bar->sizeHint().height());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            for (const QString &place : {QStringLiteral("9 of 12"), QStringLiteral("10 of 12")}) {
                bar->setNowPlaying(place + QStringLiteral(" · ") + name, name);
                QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
                const QString shown = label->isVisibleTo(bar) ? label->text() : QString();
                const QByteArray at = QByteArray::number(width) + " px, " + place.toUtf8() + ": \"" + shown.toUtf8() + '"';
                QVERIFY2(label->fontMetrics().horizontalAdvance(shown) <= label->contentsRect().width(), at.constData());
                // Readable or nothing (with other fonts there may be no
                // room), and never nothing beside the slider.
                QVERIFY2(shown.isEmpty() || shown == place || shown.startsWith(place + QStringLiteral(" · ")),
                         at.constData());
                QVERIFY2(!volume->isVisibleTo(bar) || !shown.isEmpty(), at.constData());
            }
        }
    }

    // The About box reads in both modes, and shows the app's icon also
    // with no app-wide icon set, as on macOS (main.cpp sets none there).
    void aboutBoxReadsInLightAndDarkMode()
    {
        QVERIFY(QApplication::windowIcon().isNull());   // as on macOS
        QAction *about = nullptr;
        for (QAction *a : m_window->actions()) {
            if (a->menuRole() == QAction::AboutRole)
                about = a;
        }
        QVERIFY(about);
        for (const auto &modeAndPalette : lightAndDark()) {
            const QString mode = modeAndPalette.first;   // captured below: no structured binding
            QApplication::setPalette(modeAndPalette.second);
            QStringList bad;
            bool seen = false;
            QTimer poll;
            connect(&poll, &QTimer::timeout, this, [&] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                // On macOS Qt's About box is modeless: a window of its own.
                for (QWidget *w : QApplication::topLevelWidgets()) {
                    if (!box && qobject_cast<QMessageBox *>(w) && w->isVisible())
                        box = qobject_cast<QMessageBox *>(w);
                }
                if (!box || !box->isVisible())
                    return;
                poll.stop();
                seen = true;
                bad = unreadable(box);
                if (box->iconPixmap().isNull())
                    bad << QStringLiteral("no icon");
                if (qEnvironmentVariableIsSet("VP_SHOT_DIR"))
                    box->grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/about-" + mode + ".png");
                box->accept();
            });
            poll.start(20);
            about->trigger();   // runs the box until the timer closes it (on macOS: returns at once)
            QTRY_VERIFY2(seen, qPrintable(mode));
            QVERIFY2(bad.isEmpty(), qPrintable(mode + QStringLiteral(": ") + bad.join(QStringLiteral("; "))));
        }
    }

    void openAndAddDialogsOfferMediaFirst()
    {
        // The real Open Files and Add to Playlist dialogs (Qt's own on
        // Linux): video and audio chosen first, All files second. Each is
        // looked at, then cancelled, which opens nothing.
        for (const bool add : {false, true}) {
            QStringList filters;
            QString chosen;
            QTimer poll;
            connect(&poll, &QTimer::timeout, this, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                if (!dialog || !dialog->isVisible())
                    return;
                poll.stop();
                filters = dialog->nameFilters();
                chosen = dialog->selectedNameFilter();
                dialog->reject();
            });
            poll.start(20);
            if (add)
                m_window->showAddDialog();
            else
                m_window->togglePlayPause();   // Space with nothing opened asks for files
            const char *which = add ? "Add" : "Open";
            QCOMPARE(filters.size(), 2);
            QVERIFY2(chosen.startsWith(QStringLiteral("Video and audio files")), which);
            QVERIFY2(filters.first().contains(QStringLiteral("*.mkv")), which);
            QCOMPARE(filters.at(1), QStringLiteral("All files (*)"));
        }
        QVERIFY(m_window->playlist()->isEmpty());
    }

    void qtFileDialogReadsInLightAndDarkMode()
    {
        // Linux uses Qt's own file dialog; Windows and macOS the system's.
        for (const auto &[mode, palette] : lightAndDark()) {
            QApplication::setPalette(palette);
            QFileDialog dialog(m_window.get(), QStringLiteral("Open"), m_show);
            dialog.setOption(QFileDialog::DontUseNativeDialog);
            // The Open and Add dialogs' filters: video and audio first.
            dialog.setOption(QFileDialog::HideNameFilterDetails);
            dialog.setNameFilters(MainWindow::mediaDialogFilters().split(QStringLiteral(";;")));
            QCOMPARE(dialog.nameFilters().size(), 2);
            QVERIFY2(dialog.selectedNameFilter().startsWith(QStringLiteral("Video and audio files")), qPrintable(dialog.selectedNameFilter().left(60)));
            QCOMPARE(dialog.nameFilters().at(1), QStringLiteral("All files (*)"));
            dialog.show();
            QVERIFY(QTest::qWaitForWindowExposed(&dialog));
            // It lists the episodes and the Extras folder, not notes.txt.
            auto *files = dialog.findChild<QListView *>(QStringLiteral("listView"));
            QVERIFY(files);
            const auto shownNames = [files] {
                QStringList names;
                const QModelIndex root = files->rootIndex();
                for (int row = 0; row < files->model()->rowCount(root); ++row)
                    names.append(files->model()->index(row, 0, root).data().toString());
                names.sort();
                return names;
            };
            QTRY_COMPARE(shownNames(), QStringList({"Ep 1.mp4", "Ep 10.mp4", "Ep 2.mp4", "Extras"}));
            const QStringList bad = unreadable(&dialog);
            if (qEnvironmentVariableIsSet("VP_SHOT_DIR"))
                dialog.grab().save(qEnvironmentVariable("VP_SHOT_DIR") + "/filedialog-" + mode + ".png");
            QVERIFY2(bad.isEmpty(), qPrintable(mode + QStringLiteral(": ") + bad.join(QStringLiteral("; "))));
            dialog.reject();
        }
    }

    void longPlaylistKeepsTheSlimDarkScrollBar()
    {
        // 30 entries: more than the panel shows, so the scroll bar appears.
        QStringList files;
        for (int i = 0; i < 30; ++i)
            files.append(data("tone.opus"));
        m_window->openFiles(files);
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QScrollBar *bar = view->verticalScrollBar();
        QTRY_VERIFY(bar->isVisible());
        // The stylesheet's 8 px bar, not the system's (16 px or more).
        QVERIFY2(bar->width() <= 10, qPrintable(QString::number(bar->width())));
        // Drawn dark: the handle is a faint light shade on the dark panel,
        // never a light system bar.
        QWidget *panel = m_window->playlistPanel();
        // A Mac set to show scroll bars only while scrolling (System
        // Settings, Appearance) shows the handle as the list scrolls, as
        // every Mac app does: scrolled, then.
        QTRY_VERIFY(bar->maximum() > 0);
        if (bar->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, bar))
            bar->setValue(bar->maximum());
        int lightest = 0;
        int darkest = 255;
        const auto measure = [&] {
            const QImage shot = panel->grab().toImage();
            // The picture is in the screen's pixels (two to a point on a
            // Retina Mac), the bar's place in points.
            const qreal dpr = shot.devicePixelRatio();
            const QRect logical(bar->mapTo(panel, QPoint(0, 0)), bar->size());
            const QRect strip = QRect(QPoint(qRound(logical.left() * dpr), qRound(logical.top() * dpr)),
                                      QSize(qRound(logical.width() * dpr), qRound(logical.height() * dpr)))
                                    .intersected(shot.rect());
            lightest = 0;
            darkest = 255;
            for (int y = strip.top(); y <= strip.bottom(); ++y) {
                for (int x = strip.left(); x <= strip.right(); ++x) {
                    const int l = QColor(shot.pixel(x, y)).lightness();
                    lightest = std::max(lightest, l);
                    darkest = std::min(darkest, l);
                }
            }
            return lightest - darkest >= 15;
        };
        QTRY_VERIFY_WITH_TIMEOUT(measure(), 1000);
        QVERIFY2(lightest < 140, qPrintable(QStringLiteral("light scroll bar: %1").arg(lightest)));
        QVERIFY2(lightest - darkest >= 15, qPrintable(QStringLiteral("no handle to see: %1..%2").arg(darkest).arg(lightest)));
    }

    void playerKeepsItsDarkLookInLightMode()
    {
        // Scoping the sheet to the player's own widgets must not lose it.
        QApplication::setPalette(lightAndDark().first().second);
        m_window->openFiles({data("clip_30s.mp4")});
        auto *time = m_window->findChild<QLabel *>(QStringLiteral("TimeLabel"));
        QVERIFY(time);
        QCOMPARE(time->palette().color(time->foregroundRole()), QColor(0xEC, 0xEC, 0xEC));
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QCOMPARE(view->palette().color(QPalette::Text), QColor(0xC9, 0xCD, 0xD4));
        auto *title = m_window->findChild<QLabel *>(QStringLiteral("PlaylistTitle"));
        QVERIFY(title);
        QCOMPARE(title->palette().color(title->foregroundRole()), QColor(0xEC, 0xEC, 0xEC));
    }

    void loadingNeverResizesTheWindow()
    {
        m_window->resize(700, 500);
        QTRY_COMPARE(m_window->size(), QSize(700, 500));
        setSpeed(m_window->player(), 4);
        m_window->openFiles({data("clip_160x90.mp4"), data("rotated_90.mp4")});
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 15000);
        m_window->setPlaylistVisible(true);
        m_window->setPlaylistVisible(false);
        QCOMPARE(m_window->size(), QSize(700, 500));
    }

    // --- The Open Files and Add to Playlist windows, as a person uses them ---

    void openFilesWindowPlaysSeveralPicksInNameOrder()
    {
        // Ctrl+O, five files picked in the window in a scrambled order:
        // videos and songs, "Episode 2" and "Episode 10", names in French
        // and Russian, and one file that is broken. Each joins the list once,
        // in name order (as a folder or a drop of the same files plays, and
        // whatever order the system's window hands them over in), and the
        // first by name plays.
        const QString dir = picksFolder();
        QVERIFY2(!dir.isEmpty(), "couldn't make the folder of picks");
        FileDialogPerson person(dir, {QStringLiteral("Ночь.mp3"), QStringLiteral("Episode 10.mp4"),
                                      QStringLiteral("Été.opus"), QStringLiteral("Episode 2.mp4"),
                                      QStringLiteral("Episode 3.mp4")});
        QTest::keyClick(m_window.get(), Qt::Key_O, Qt::ControlModifier);   // runs the window until Open
        QVERIFY2(person.failure.isEmpty(), qPrintable(person.failure));
        QVERIFY(person.done);
        QCOMPARE(person.title, QStringLiteral("Open Media Files"));
        // The window hands them over in the order of the clicks...
        QStringList handed;
        for (const QString &path : person.handed)
            handed.append(QFileInfo(path).fileName());
        QCOMPARE(handed, QStringList({"Ночь.mp3", "Episode 10.mp4", "Été.opus", "Episode 2.mp4", "Episode 3.mp4"}));
        // ...and they play in name order.
        const QStringList expected = {"Episode 2.mp4", "Episode 3.mp4", "Episode 10.mp4", "Été.opus", "Ночь.mp3"};
        QTRY_COMPARE(names(m_window->playlist()), expected);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(),
                                  QStringLiteral("Episode 2.mp4"), 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("1 of 5 · Episode 2.mp4"), 10000);
        // Next: the broken file is passed over, marked, and the next plays.
        m_window->findChild<QAbstractButton *>(QStringLiteral("NextButton"))->click();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("3 of 5 · Episode 10.mp4"), 10000);
        QVERIFY(!m_window->playlist()->failureOf(dir + QStringLiteral("/Episode 3.mp4")).isEmpty());
        QCOMPARE(names(m_window->playlist()), expected);   // nothing added or lost on the way
    }

    void addToPlaylistWindowAddsAfterWhatIsThere()
    {
        // While a file plays, the panel's + button: two files picked join
        // the end of the list, in name order, as a drop on the video does;
        // what plays goes on, and isn't loaded again.
        const QString dir = picksFolder();
        QVERIFY2(!dir.isEmpty(), "couldn't make the folder of picks");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Ep 2.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        loaded.clear();
        m_window->setPlaylistVisible(true);
        auto *add = m_window->findChild<QAbstractButton *>(QStringLiteral("PlaylistAddButton"));
        QVERIFY(add && add->isVisible());
        FileDialogPerson person(dir, {QStringLiteral("Ночь.mp3"), QStringLiteral("Episode 10.mp4")});
        QTest::mouseClick(add, Qt::LeftButton);   // runs the window until Open
        QVERIFY2(person.failure.isEmpty(), qPrintable(person.failure));
        QVERIFY(person.done);
        QCOMPARE(person.title, QStringLiteral("Add to Playlist"));
        QTRY_COMPARE(names(m_window->playlist()),
                     QStringList({"Ep 1.mp4", "Ep 2.mp4", "Episode 10.mp4", "Ночь.mp3"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QTRY_COMPARE(m_window->controls()->message(), QStringLiteral("Added 2 files to the playlist"));
        QTest::qWait(300);
        QCOMPARE(loaded.count(), 0);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"));
        QVERIFY(!player->isPaused());
        // Ctrl+O while it plays starts a new list with what is picked.
        // Back to the player (with no window manager, as here, nothing
        // hands it the focus back when the file window closes).
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        FileDialogPerson again(dir, {QStringLiteral("Été.opus"), QStringLiteral("Episode 2.mp4")});
        QTest::keyClick(m_window.get(), Qt::Key_O, Qt::ControlModifier);
        QVERIFY2(again.failure.isEmpty(), qPrintable(again.failure));
        QVERIFY(again.done);
        QTRY_COMPARE(names(m_window->playlist()), QStringList({"Episode 2.mp4", "Été.opus"}));
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Episode 2.mp4"), 10000);
    }

    void cancellingTheFileWindowsChangesNothing()
    {
        // While a file plays: Ctrl+O, then Cancel; the + button, then Cancel.
        const QString dir = picksFolder();
        QVERIFY2(!dir.isEmpty(), "couldn't make the folder of picks");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        const QStringList list = {"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4"};
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Ep 2.mp4"),
                             m_show + QStringLiteral("/Ep 10.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        m_window->playNext();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 2, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->controls()->nowPlaying(), QStringLiteral("2 of 3 · Ep 2.mp4"), 10000);
        loaded.clear();
        {
            FileDialogPerson person(dir, {});
            QTest::keyClick(m_window.get(), Qt::Key_O, Qt::ControlModifier);
            QVERIFY2(person.failure.isEmpty(), qPrintable(person.failure));
            QVERIFY(person.done);
        }
        m_window->activateWindow();   // as above: no window manager here
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        m_window->setPlaylistVisible(true);
        {
            FileDialogPerson person(dir, {});
            QTest::mouseClick(m_window->findChild<QAbstractButton *>(QStringLiteral("PlaylistAddButton")),
                              Qt::LeftButton);
            QVERIFY2(person.failure.isEmpty(), qPrintable(person.failure));
            QVERIFY(person.done);
        }
        const double at = player->position();
        QTest::qWait(400);
        QCOMPARE(names(m_window->playlist()), list);
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 2.mp4"));
        QCOMPARE(loaded.count(), 0);
        QVERIFY(!player->isPaused());
        QVERIFY2(player->position() > at, qPrintable(QStringLiteral("%1 -> %2").arg(at).arg(player->position())));
        QCOMPARE(m_window->controls()->nowPlaying(), QStringLiteral("2 of 3 · Ep 2.mp4"));
        QVERIFY2(!m_window->controls()->message().contains(QStringLiteral("Nothing to play"))
                     && !m_window->controls()->message().contains(QStringLiteral("Added")),
                 qPrintable(m_window->controls()->message()));
    }

    void addFolderJoinsThePlaylist()
    {
        // The first-use walk of 14 December: Open Folder replaces the list,
        // and the panel's + and Add to Playlist pick files only, so a
        // second folder could join the list only by a drag. The panel's
        // folder button, and Add Folder to Playlist in the right-click
        // menu, pick a folder: its video and audio join the list, as a
        // drop on "Add to playlist" does, and what plays goes on.
        const QString dir = picksFolder();
        QVERIFY2(!dir.isEmpty(), "couldn't make the folder of picks");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Ep 2.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        loaded.clear();
        m_window->setPlaylistVisible(true);
        auto *button = m_window->findChild<QAbstractButton *>(QStringLiteral("PlaylistAddFolderButton"));
        QVERIFY2(button && button->isVisible(), "a folder button in the playlist panel");
        QCOMPARE(button->toolTip(), QStringLiteral("Add a folder…"));

        // The person at the folder window (Qt's own on Linux): types the
        // folder's path, as the walk did, and presses Choose.
        QString title;
        QString failure;
        QTimer poll;
        QElapsedTimer clock;
        clock.start();
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog || !dialog->isVisible()) {
                if (clock.elapsed() > 15000) {
                    failure = QStringLiteral("no folder window came up");
                    poll.stop();
                }
                return;
            }
            poll.stop();
            title = dialog->windowTitle();
            if (dialog->fileMode() != QFileDialog::Directory)
                failure = QStringLiteral("the window picks files, not a folder");
            auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            auto *buttons = dialog->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
            if (!name || !buttons) {
                failure = QStringLiteral("not Qt's own file window");
                dialog->reject();
                return;
            }
            name->setText(dir);
            QTest::mouseClick(buttons->button(QDialogButtonBox::Open), Qt::LeftButton);
        });
        poll.start(20);
        QTest::mouseClick(button, Qt::LeftButton);   // runs the window until Choose
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(title, QStringLiteral("Add Folder to Playlist"));
        // The folder's media after what was there (notes.txt left out).
        const QStringList picks = {"Episode 10.mp4", "Episode 2.mp4", "Episode 3.mp4", "Ночь.mp3", "Été.opus"};
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->count(), 7, 10000);
        QStringList list = names(m_window->playlist());
        QCOMPARE(list.mid(0, 2), QStringList({"Ep 1.mp4", "Ep 2.mp4"}));
        QStringList added = list.mid(2);
        added.sort();
        QStringList expected = picks;
        expected.sort();
        QCOMPARE(added, expected);
        // What plays goes on: not loaded again, not paused.
        QTest::qWait(300);
        QCOMPARE(loaded.count(), 0);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"));
        QVERIFY(!player->isPaused());

        // And in the right-click menu, beside Add to Playlist.
        const QPoint pos(m_window->width() / 4, m_window->height() / 3);
        QContextMenuEvent event(QContextMenuEvent::Mouse, pos, m_window->mapToGlobal(pos));
        QApplication::sendEvent(m_window.get(), &event);
        QMenu *menu = nullptr;
        QVERIFY(QTest::qWaitFor([&menu] { return (menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())); },
                                2000));
        QStringList items;
        for (const QAction *a : menu->actions())
            items << a->text().remove(QLatin1Char('&'));
        menu->close();
        const int addAt = items.indexOf(QStringLiteral("Add to Playlist…"));
        QVERIFY2(addAt >= 0, qPrintable(items.join(QStringLiteral(" | "))));
        QCOMPARE(items.value(addAt + 1), QStringLiteral("Add Folder to Playlist…"));
    }

    // --- Changing the order: drag in the playlist panel ---

    void dragInPanelMakesAFileTheNextOne()
    {
        // Ep 1 plays; theme.opus, last, is dragged up to just after it: it
        // plays next. Ep 1 plays on, from where it was, not loaded again.
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            QSKIP("The test drives a real drag with the mouse on X11 (Linux) only");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        openShow();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        loaded.clear();
        shortwindow::roomForRows(m_window.get());
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QTRY_VERIFY(view->isVisible());
        const double at = player->position();
        QVERIFY(dragRows(view, {3}, dropBefore(view, 1)));
        QCOMPARE(names(m_window->playlist()), QStringList({"Ep 1.mp4", "theme.opus", "Ep 2.mp4", "Ep 10.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(view->selectedRows(), QList<int>({1}));   // the moved row stays selected where it landed
        QTRY_COMPARE(m_window->controls()->nowPlaying(), QStringLiteral("1 of 4 · Ep 1.mp4"));
        QTest::qWait(300);
        QCOMPARE(loaded.count(), 0);
        QVERIFY(!player->isPaused());
        QVERIFY(player->position() > at);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"));
        // A row dragged out of the list and let go over the video changes
        // nothing: no copy, no new list.
        const QPoint overVideo = view->viewport()->mapFrom(m_window.get(), QPoint(40, m_window->height() / 2));
        QVERIFY(!view->viewport()->rect().contains(overVideo));
        QVERIFY(dragRows(view, {2}, overVideo));
        QTest::qWait(100);
        QCOMPARE(names(m_window->playlist()), QStringList({"Ep 1.mp4", "theme.opus", "Ep 2.mp4", "Ep 10.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(loaded.count(), 0);
        // Next plays the file that was moved there.
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("theme.opus"), 10000);
        QTRY_COMPARE(m_window->controls()->nowPlaying(), QStringLiteral("2 of 4 · theme.opus"));
    }

    void draggingThePlayingFileKeepsItPlaying()
    {
        // The playing file itself is dragged further down: it plays on,
        // marked where it landed; Next and Previous follow the new order.
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            QSKIP("The test drives a real drag with the mouse on X11 (Linux) only");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        openShow();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        loaded.clear();
        shortwindow::roomForRows(m_window.get());
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QTRY_VERIFY(view->isVisible());
        QVERIFY(dragRows(view, {0}, dropBefore(view, 3)));
        QCOMPARE(names(m_window->playlist()), QStringList({"Ep 2.mp4", "Ep 10.mp4", "Ep 1.mp4", "theme.opus"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QVERIFY(m_window->playlist()->data(m_window->playlist()->index(2), Playlist::IsCurrentRole).toBool());
        QTRY_COMPARE(m_window->controls()->nowPlaying(), QStringLiteral("3 of 4 · Ep 1.mp4"));
        QTest::qWait(300);
        QCOMPARE(loaded.count(), 0);
        QVERIFY(!player->isPaused());
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"));
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("theme.opus"), 10000);
        QTRY_COMPARE(m_window->controls()->nowPlaying(), QStringLiteral("4 of 4 · theme.opus"));
    }

    void draggingSeveralFilesAboveThePlayingOne()
    {
        // Ep 10 and theme.opus, picked together, dragged to the top: they
        // keep their order; Ep 1 plays on, now third, and Ep 2 is next.
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            QSKIP("The test drives a real drag with the mouse on X11 (Linux) only");
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        openShow();
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isIdle() && !player->isPaused(), 10000);
        loaded.clear();
        shortwindow::roomForRows(m_window.get());
        m_window->setPlaylistVisible(true);
        PlaylistView *view = m_window->playlistPanel()->view();
        QTRY_VERIFY(view->isVisible());
        QVERIFY(dragRows(view, {2, 3}, dropBefore(view, 0)));
        QCOMPARE(names(m_window->playlist()), QStringList({"Ep 10.mp4", "theme.opus", "Ep 1.mp4", "Ep 2.mp4"}));
        QCOMPARE(m_window->playlist()->currentIndex(), 2);
        QCOMPARE(view->selectedRows(), QList<int>({0, 1}));
        QTest::qWait(300);
        QCOMPARE(loaded.count(), 0);
        QCOMPARE(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 1.mp4"));
        QTest::keyClick(m_window.get(), Qt::Key_N);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("Ep 2.mp4"), 10000);
        QTRY_COMPARE(m_window->controls()->nowPlaying(), QStringLiteral("4 of 4 · Ep 2.mp4"));
    }

private:
    // Right before a key pressed some time after the keyboard was asked for:
    // another program's window can have taken it meanwhile. Asks only then:
    // where macOS leaves Terminal in front, each ask takes 5 s (KeysActive.h).
    void keepTheKeys()
    {
        if (QApplication::activeWindow() != m_window.get())
            QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
    }

    // The list moves on by itself as a file ends; on a busy computer mpv
    // starts the next file some time after it was asked for, and the file
    // that ended stays on screen meanwhile. Plays `files` from `row`, from
    // `from` seconds in, and holds mpv before it starts the file after it,
    // once the window has asked for that one: a key pressed then was meant
    // in the file that ended.
    void playToTheEndOfRow(const QStringList &files, int row, double from,
                           std::unique_ptr<holdmpv::BeforeNextFile> &hold)
    {
        MpvPlayer *player = m_window->player();
        m_window->openFiles(files);
        if (row > 0) {
            QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && !player->isIdle(), 10000);
            m_window->playRow(row);
        }
        QTRY_VERIFY_WITH_TIMEOUT(holdmpv::sameFile(player->currentFile(), files.at(row)) && !player->isStarting()
                                     && player->duration() > 1,
                                 10000);
        if (from > 0) {
            player->seek(from);
            QTRY_VERIFY_WITH_TIMEOUT(player->position() > from - 0.5 && !player->isSeeking(), 5000);
        }
        hold = std::make_unique<holdmpv::BeforeNextFile>(*player);
        // The file ends, and the window asks for the next one by itself.
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), row + 1, 10000);
        QVERIFY(hold->reached());
        QVERIFY(player->isStarting());
    }

    /// A folder of picks for the file windows: videos and songs, names that
    /// sort differently as text and as numbers, names in French and
    /// Russian, a broken file, and a text file the window doesn't list.
    /// Empty if it couldn't be made.
    QString picksFolder()
    {
        const QString dir = m_dir.path() + QStringLiteral("/Picks");
        if (QFile::exists(dir + QStringLiteral("/Episode 3.mp4")))
            return dir;   // made by an earlier test (the broken file comes last)
        QFile broken(dir + QStringLiteral("/Episode 3.mp4"));   // random bytes named .mp4
        const bool made = QDir().mkpath(dir)
                          && QFile::copy(data("clip_30s.mp4"), dir + QStringLiteral("/Episode 2.mp4"))
                          && QFile::copy(data("clip_160x90.mp4"), dir + QStringLiteral("/Episode 10.mp4"))
                          && QFile::copy(data("tone.opus"), dir + QStringLiteral("/Été.opus"))
                          && QFile::copy(data("tone.mp3"), dir + QStringLiteral("/Ночь.mp3"))
                          && QFile::copy(data("not_media.txt"), dir + QStringLiteral("/notes.txt"))
                          && broken.open(QIODevice::WriteOnly) && broken.write(QByteArray(4096, '\x5a')) == 4096;
        return made ? dir : QString();
    }

    /// The Show folder's four files, opened in their order, Ep 1 playing.
    void openShow()
    {
        m_window->openFiles({m_show + QStringLiteral("/Ep 1.mp4"), m_show + QStringLiteral("/Ep 2.mp4"),
                             m_show + QStringLiteral("/Ep 10.mp4"), m_show + QStringLiteral("/Extras/theme.opus")});
    }

    QPalette m_systemPalette;
    std::shared_ptr<FakeMediaControls::Record> m_media;   // the system's media controls, as the window used them
    QTemporaryDir m_dir;
    QString m_show;
    std::unique_ptr<MainWindow> m_window;
    bool m_hasVideo = false;
    std::shared_ptr<ScreenRequests> m_screen = std::make_shared<ScreenRequests>();
};

QTEST_MAIN(TestWindow)
#include "tst_window.moc"
