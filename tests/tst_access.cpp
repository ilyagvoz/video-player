// Keyboard and screen-reader access to every control of the window.
//
// What a screen reader hears is read here the way it reads it: through Qt's
// accessibility interface (QAccessible::queryAccessibleInterface and the
// tree of children under the window). Narrator (Windows, UI Automation),
// VoiceOver (macOS) and Orca (Linux, AT-SPI) all get their names, roles,
// values and actions from these interfaces. Keyboard paths are checked by
// pressing the keys: Tab walks, Space and Return on what Tab reached, the
// window's own keys, the Menu key.
//
// No test here moves the real pointer (a Mac's Terminal keeps Qt from
// seeing real pointer moves): clicks are sent to the widget directly.
//
// Needs a display and OpenGL, as tst_window (-DVP_UI_TESTS=ON).

#include "KeysActive.h"
#include "MacKey.h"
#include "OwnSettings.h"
#include "ShortWindow.h"
#include "Skip.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "power/KeepAwake.h"
#include "ui/ControlBar.h"
#include "ui/EmptyState.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/UiTiming.h"
#include "ui/WindowSizer.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QCursor>
#include <QListView>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QSlider>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const char *name)
{
    return kData + QLatin1Char('/') + QLatin1String(name);
}

class NoScreenRequests final : public keepawake::Backend
{
public:
    void hold() override {}
    void release() override {}
};

/// Every object a screen reader can reach by walking the accessibility tree
/// down from the window, as it does.
void walk(QAccessibleInterface *iface, QSet<QObject *> &seen, int depth = 0)
{
    if (!iface || depth > 30)
        return;
    if (QObject *o = iface->object())
        seen.insert(o);
    for (int i = 0; i < iface->childCount(); ++i)
        walk(iface->child(i), seen, depth + 1);
}

QString roleName(QAccessible::Role role)
{
    switch (role) {
    case QAccessible::Button: return QStringLiteral("button");
    case QAccessible::CheckBox: return QStringLiteral("check box");
    case QAccessible::Slider: return QStringLiteral("slider");
    case QAccessible::List: return QStringLiteral("list");
    case QAccessible::ListItem: return QStringLiteral("list item");
    case QAccessible::StaticText: return QStringLiteral("text");
    case QAccessible::Client: return QStringLiteral("pane");
    case QAccessible::Window: return QStringLiteral("window");
    case QAccessible::PopupMenu: return QStringLiteral("menu");
    case QAccessible::Grouping: return QStringLiteral("group");
    default: return QStringLiteral("role %1").arg(int(role));
    }
}

/// The window's key for a job, if one of its actions has it.
bool windowHasKey(QWidget *window, const QKeySequence &key)
{
    for (QAction *a : window->actions()) {
        if (a->shortcuts().contains(key))
            return true;
    }
    return false;
}

QWidget *focused()
{
    return QApplication::focusWidget();
}

/// Presses a key as the keyboard does: the window's shortcuts first (unless
/// the focused widget claims the key), then the focused widget. The way
/// tst_seek presses keys, which also works on a Mac where the window was
/// made active in Qt alone (KeysActive.h).
void key(QWidget *window, Qt::Key code, Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QWidget *f = focused();
    QTest::keyClick(f && f->window() == window ? f : window, code, mods);
}

/// Presses Tab (or Shift+Tab): Qt's own focus chain moves on.
void tab(QWidget *window, bool back = false)
{
    key(window, back ? Qt::Key_Backtab : Qt::Key_Tab, back ? Qt::ShiftModifier : Qt::NoModifier);
}

QString describe(QWidget *w)
{
    if (!w)
        return QStringLiteral("(nothing)");
    return w->objectName().isEmpty() ? QString::fromLatin1(w->metaObject()->className()) : w->objectName();
}

QString describe(const QList<QWidget *> &ws)
{
    QStringList names;
    for (QWidget *w : ws)
        names << describe(w);
    return names.join(QStringLiteral(" > "));
}

/// The window's delays at a quarter (ui/UiTiming.h), for the checks that
/// wait for the controls to fade.
class Quicker
{
public:
    Quicker() { uitiming::setScaleForTests(0.25); }
    ~Quicker() { uitiming::setScaleForTests(1.0); }
    Quicker(const Quicker &) = delete;
    Quicker &operator=(const Quicker &) = delete;
};

} // namespace

class TestAccess : public QObject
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
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        QFile qss(QStringLiteral(":/style/style.qss"));
        QVERIFY(qss.open(QIODevice::ReadOnly));
        qApp->setStyleSheet(QString::fromUtf8(qss.readAll()));
        ownsettings::use(QStringLiteral("tst_access"));
        keepawake::setBackendFactoryForTests([] { return std::make_unique<NoScreenRequests>(); });
        // A Mac's Tab passes over buttons and sliders unless "Keyboard
        // navigation" is on in its settings (Qt follows that setting); the
        // checks here are of the window's own order, so as with it on.
        // (The setter is in Qt 6.4 too, though documented from 6.5.)
        QGuiApplication::styleHints()->setTabFocusBehavior(Qt::TabFocusAllControls);
        QVERIFY2(QGuiApplication::styleHints()->tabFocusBehavior() == Qt::TabFocusAllControls,
                 "Tab must reach every kind of control here");
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Shorter on Linux CI, at the same width (ShortWindow.h).
        shortwindow::resize(m_window.get(), {900, 560});
        keysactive::prepare(m_window.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        // Keys go to it: made active by the system, or, on a Mac where
        // Terminal stays in front, in Qt alone (KeysActive.h). Anywhere else
        // a window that won't become active fails.
        const keysactive::How how = keysactive::activate(m_window.get());
        QVERIFY2(how != keysactive::How::None, "the window can't be made active, so no key reaches it");
        if (keysactive::withoutSystem())
            QCOMPARE(how, keysactive::How::QtOnly);
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
        m_hasVideo = video->isReady();
    }

    void cleanup()
    {
        m_window.reset();
    }

    /// The count: every control, what a screen reader hears of it, and
    /// whether the keyboard alone reaches it. Prints the table; fails with
    /// the number of gaps.
    void inventory()
    {
        MainWindow *w = m_window.get();
        // Every Tab stop with nothing loaded (the open buttons show then).
        const QSet<QWidget *> emptyStops = tabStops();
        w->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!w->player()->isIdle() && w->player()->duration() > 25, 10000);
        w->player()->pause();
        QTRY_VERIFY(w->player()->isPaused());
        w->player()->seek(5);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(w->player()->position() - 5) < 0.2, 5000);
        QTest::keyClick(w, Qt::Key_P);   // the playlist open
        QTRY_VERIFY(w->playlistPanel()->isVisible());
        const QSet<QWidget *> playingStops = tabStops();

        QSet<QObject *> tree;
        QAccessibleInterface *root = QAccessible::queryAccessibleInterface(w);
        QVERIFY(root);
        walk(root, tree);

        struct Control
        {
            QString what;
            QWidget *widget;
            QList<QKeySequence> keys;   // the window's keys for its job
        };
        const auto byName = [w](const char *name) { return w->findChild<QWidget *>(QLatin1String(name)); };
        QWidget *openFiles = nullptr;
        QWidget *openFolder = nullptr;
        for (QPushButton *b : w->findChildren<QPushButton *>()) {
            if (b->objectName() == QLatin1String("EmptyOpenButton") || b->objectName() == QLatin1String("EmptyOpenFilesButton")
                || b->objectName() == QLatin1String("EmptyOpenFolderButton")) {
                if (b->text().contains(QLatin1String("folder"), Qt::CaseInsensitive))
                    openFolder = b;
                else
                    openFiles = b;
            }
        }
        const QList<Control> controls = {
            {QStringLiteral("Video area"), byName("centralWidget"), {}},
            {QStringLiteral("Open files (no file)"), openFiles, {QKeySequence::Open}},
            {QStringLiteral("Open folder (no file)"), openFolder, {QKeySequence(QStringLiteral("Ctrl+Shift+O"))}},
            {QStringLiteral("Seek bar"), byName("SeekSlider"), {Qt::Key_Left, Qt::Key_Right}},
            {QStringLiteral("Previous"), byName("PreviousButton"), {Qt::Key_B}},
            {QStringLiteral("Play/Pause"), byName("PlayPauseButton"), {Qt::Key_Space}},
            {QStringLiteral("Next"), byName("NextButton"), {Qt::Key_N}},
            {QStringLiteral("Volume button (mute)"), byName("MuteButton"), {Qt::Key_M}},
            {QStringLiteral("Volume slider"), byName("VolumeSlider"), {QKeySequence(Qt::CTRL | Qt::Key_Up), QKeySequence(Qt::CTRL | Qt::Key_Down)}},
            {QStringLiteral("Volume pop-up slider"), byName("VolumePopupSlider"), {QKeySequence(Qt::CTRL | Qt::Key_Up), QKeySequence(Qt::CTRL | Qt::Key_Down)}},
            {QStringLiteral("Time"), byName("TimeLabel"), {}},
            {QStringLiteral("Undo"), byName("UndoButton"), {QKeySequence::Undo}},
            {QStringLiteral("Fit"), byName("FitButton"), {Qt::Key_W}},
            {QStringLiteral("Playlist button"), byName("PlaylistButton"), {Qt::Key_P}},
            {QStringLiteral("Fullscreen"), byName("FullscreenButton"), {Qt::Key_F}},
            {QStringLiteral("Playlist (list)"), byName("PlaylistView"), {}},
            {QStringLiteral("Playlist: Add"), byName("PlaylistAddButton"), {}},
            {QStringLiteral("Playlist: Add folder"), byName("PlaylistAddFolderButton"), {}},
            {QStringLiteral("Playlist: Clear"), byName("PlaylistClearButton"), {}},
            {QStringLiteral("Playlist: Hide"), byName("PlaylistCloseButton"), {Qt::Key_P}},
        };

        int gaps = 0;
        QStringList table;
        table << QStringLiteral("| Control | Role | Name | Value | Keyboard | Gaps |");
        for (const Control &c : controls) {
            QVERIFY2(c.widget, qPrintable(c.what));
            QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(c.widget);
            QVERIFY2(iface, qPrintable(c.what));
            QStringList problems;
            const QString name = iface->text(QAccessible::Name);
            const QString value = iface->text(QAccessible::Value);
            if (!tree.contains(c.widget))
                problems << QStringLiteral("not in the tree");
            if (name.trimmed().isEmpty())
                problems << QStringLiteral("no name");
            if (iface->role() == QAccessible::Slider) {
                if (!iface->valueInterface())
                    problems << QStringLiteral("no value");
                // The seek bar's value must say a time, not milliseconds.
                if (c.widget->objectName() == QLatin1String("SeekSlider") && !value.contains(QLatin1Char(':')))
                    problems << QStringLiteral("value is not a time");
            }
            QStringList keys;
            const bool tabbed = emptyStops.contains(c.widget) || playingStops.contains(c.widget);
            if (tabbed)
                keys << QStringLiteral("Tab");
            for (const QKeySequence &k : c.keys) {
                if (windowHasKey(w, k))
                    keys << k.toString(QKeySequence::PortableText);
            }
            // The video area and the time are no control: nothing to press.
            const bool needsKey = c.widget->objectName() != QLatin1String("TimeLabel")
                                  && c.widget->objectName() != QLatin1String("centralWidget");
            if (needsKey && keys.isEmpty())
                problems << QStringLiteral("no keyboard path");
            gaps += int(!problems.isEmpty());
            table << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |")
                         .arg(c.what, roleName(iface->role()), name.isEmpty() ? QStringLiteral("-") : name,
                              value.isEmpty() ? QStringLiteral("-") : value,
                              keys.isEmpty() ? QStringLiteral("-") : keys.join(QStringLiteral(", ")),
                              problems.isEmpty() ? QStringLiteral("none") : problems.join(QStringLiteral("; ")));
        }

        // The rows: the playing one must say so.
        QAccessibleInterface *list = QAccessible::queryAccessibleInterface(byName("PlaylistView"));
        QVERIFY(list);
        QStringList rowNames;
        for (int i = 0; i < list->childCount(); ++i) {
            QAccessibleInterface *row = list->child(i);
            if (row && row->role() == QAccessible::ListItem)
                rowNames << row->text(QAccessible::Name);
        }
        QStringList rowProblems;
        if (rowNames.size() != 2)
            rowProblems << QStringLiteral("rows not in the tree");
        else if (!rowNames.at(0).contains(QLatin1String("playing"), Qt::CaseInsensitive))
            rowProblems << QStringLiteral("playing row not told apart");
        if (!playingStops.contains(byName("PlaylistView")))
            rowProblems << QStringLiteral("no keyboard path");
        gaps += int(!rowProblems.isEmpty());
        table << QStringLiteral("| Playlist rows | list item | %1 | - | %2 | %3 |")
                     .arg(rowNames.join(QStringLiteral(" / ")),
                          playingStops.contains(byName("PlaylistView")) ? QStringLiteral("Tab, arrows") : QStringLiteral("-"),
                          rowProblems.isEmpty() ? QStringLiteral("none") : rowProblems.join(QStringLiteral("; ")));

        // The right-click menu from the keyboard: the Menu key.
        const bool menuKey = menuKeyOpensMenu();
        gaps += int(!menuKey);
        table << QStringLiteral("| Right-click menu | menu | - | - | %1 | %2 |")
                     .arg(menuKey ? QStringLiteral("Menu key") : QStringLiteral("-"),
                          menuKey ? QStringLiteral("none") : QStringLiteral("no keyboard path"));

        qInfo().noquote() << "\n" + table.join(QLatin1Char('\n'));
        qInfo("Controls with a gap: %d of %d", gaps, int(controls.size()) + 2);
        QCOMPARE(gaps, 0);
    }


    /// The window starts with the keyboard on the video, never on a
    /// control: Space must play and pause from the first press.
    void startsOnTheVideo()
    {
        QWidget *f = focused();
        QVERIFY2(!f || f == area(), qPrintable(describe(f)));
        open2();
        QVERIFY(m_window->player()->isPaused());
        key(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(!m_window->player()->isPaused());
    }

    /// On a Mac with its default keyboard setting, Tab reaches only text
    /// and list controls, so Qt finds no other control to give a window
    /// that becomes active. The window must still rest on the video: at the
    /// start, and when it has the keys again after another window had them
    /// (an app switch, a closed dialog), with the playlist open. Else the
    /// list takes the keys: Down moves its row instead of the volume.
    void restsOnTheVideoWithTheMacDefaultTab()
    {
        QStyleHints *hints = QGuiApplication::styleHints();
        hints->setTabFocusBehavior(Qt::TabFocusBehavior(Qt::TabFocusTextControls | Qt::TabFocusListControls));
        const auto allControlsAgain = qScopeGuard([hints] { hints->setTabFocusBehavior(Qt::TabFocusAllControls); });
        m_window.reset();
        init();   // a new window, made active with the Mac's Tab mode
        if (QTest::currentTestFailed())
            return;
        QCOMPARE(describe(focused()), describe(area()));
        open2();
        key(m_window.get(), Qt::Key_P);
        QTRY_VERIFY(m_window->playlistPanel()->isVisible());
        QCOMPARE(describe(focused()), describe(area()));

        // Another window has the keys, then this one again.
        QWidget other;
        other.resize(200, 100);
        keysactive::prepare(&other);
        other.show();
        QVERIFY(QTest::qWaitForWindowExposed(&other));
        QVERIFY(keysactive::activate(&other) != keysactive::How::None);
        QTRY_COMPARE(QApplication::activeWindow(), &other);
        other.hide();
        QVERIFY(keysactive::activate(m_window.get()) != keysactive::How::None);
        QTRY_COMPARE(QApplication::activeWindow(), m_window.get());
        QCOMPARE(describe(focused()), describe(area()));

        // Ctrl+Down still sets the volume, and leaves the list's row alone.
        auto *list = qobject_cast<QListView *>(byName("PlaylistView"));
        QVERIFY(list);
        const QModelIndex row = list->currentIndex();
        MpvPlayer *player = m_window->player();
        const double volume = player->volume();
        key(m_window.get(), Qt::Key_Down, Qt::ControlModifier);
        QTRY_VERIFY(player->volume() < volume);
        QCOMPARE(list->currentIndex(), row);
    }

    /// Tab walks every shown control once, in reading order, and comes
    /// round to the video; Shift+Tab walks it back.
    void tabWalksEveryControlInOrder()
    {
        m_window->resize(1200, 600);   // room for every control beside the open playlist
        open2();
        key(m_window.get(), Qt::Key_P);
        QTRY_VERIFY(m_window->playlistPanel()->isVisible());
        area()->setFocus(Qt::OtherFocusReason);
        QList<QWidget *> expected;
        for (const char *name : {"SeekSlider", "PreviousButton", "PlayPauseButton", "NextButton", "MuteButton",
                                 "VolumeSlider", "FitButton", "PlaylistButton", "FullscreenButton", "PlaylistView",
                                 "PlaylistAddButton", "PlaylistAddFolderButton", "PlaylistClearButton",
                                 "PlaylistCloseButton"}) {
            QWidget *w = byName(name);
            QVERIFY2(w, name);
            QVERIFY2(w->isVisible() && w->isEnabled(), name);   // so Tab must stop on it
            expected << w;
        }
        expected << area();
        QList<QWidget *> walked;
        for (int i = 0; i < expected.size(); ++i) {
            tab(m_window.get());
            walked << focused();
        }
        QCOMPARE(describe(walked), describe(expected));
        QList<QWidget *> back;
        QList<QWidget *> backExpected;
        for (int i = expected.size() - 2; i >= 0; --i)
            backExpected << expected.at(i);
        backExpected << area();
        for (int i = 0; i < backExpected.size(); ++i) {
            tab(m_window.get(), true);
            back << focused();
        }
        QCOMPARE(describe(back), describe(backExpected));
    }

    /// With nothing open, Tab reaches the two Open buttons, and Return on
    /// one opens its window (not fullscreen, Return's job elsewhere).
    void emptyWindowOpensByKeyboard()
    {
        area()->setFocus(Qt::OtherFocusReason);
        tab(m_window.get());
        QWidget *first = focused();
        QVERIFY2(qobject_cast<QPushButton *>(first), qPrintable(describe(first)));
        QVERIFY(static_cast<QPushButton *>(first)->text().contains(QLatin1String("files"), Qt::CaseInsensitive));
        tab(m_window.get());
        QVERIFY(qobject_cast<QPushButton *>(focused()));
        QVERIFY(static_cast<QPushButton *>(focused())->text().contains(QLatin1String("folder"), Qt::CaseInsensitive));
        // Its press, not the folder window: that would wait for a person.
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        QVERIFY(QObject::disconnect(empty, &EmptyState::openFolderClicked, m_window.get(), nullptr));
        QSignalSpy pressed(empty, &EmptyState::openFolderClicked);
        key(m_window.get(), Qt::Key_Return);
        QTRY_COMPARE(pressed.count(), 1);
        QTest::qWait(100);
        QVERIFY(!m_window->isFullScreen());
    }

    /// The keyboard on an Open button when a file starts (the button goes):
    /// it goes back to the video, not on to the seek bar, which would hold
    /// the bar up for the whole film.
    void openButtonGivesTheKeysBackWhenAFileStarts()
    {
        area()->setFocus(Qt::OtherFocusReason);
        tab(m_window.get());
        QWidget *button = focused();
        QVERIFY2(qobject_cast<QPushButton *>(button), qPrintable(describe(button)));
        m_window->openFiles({data("clip_30s.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!button->isVisible(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QApplication::processEvents();
        QCOMPARE(describe(focused()), describe(area()));
    }

    /// Space and Return press the focused button, not the window's job for
    /// those keys (play/pause, fullscreen).
    void spaceAndReturnPressTheFocusedButton()
    {
        open2();
        MpvPlayer *player = m_window->player();
        tabTo(byName("NextButton"));
        key(m_window.get(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->currentIndex(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        // The playlist button by Return: it opens the list, no fullscreen.
        tabTo(byName("PlaylistButton"));
        key(m_window.get(), Qt::Key_Return);
        QTRY_VERIFY(m_window->playlistPanel()->isVisible());
        QTest::qWait(100);
        QVERIFY(!m_window->isFullScreen());
        // The window's other keys still work there: M mutes.
        key(m_window.get(), Qt::Key_M);
        QTRY_VERIFY(player->isMuted());
    }

    /// The focus ring shows on the control Tab reaches and on no other, and
    /// takes no room: nothing moves, and what the control shows inside the
    /// ring stays as it was.
    void focusRingShowsOnlyThereAndMovesNothing()
    {
        m_window->resize(1200, 600);
        open2();
        key(m_window.get(), Qt::Key_P);
        QTRY_VERIFY(m_window->playlistPanel()->isVisible());
        if (QGuiApplication::platformName() == QLatin1String("xcb"))
            QCursor::setPos(m_window->mapToGlobal(QPoint(m_window->width() / 3, 30)));   // off every control
        area()->setFocus(Qt::OtherFocusReason);
        QApplication::processEvents();
        QList<QWidget *> controls = m_window->controls()->tabOrder();
        controls << m_window->playlistPanel()->tabOrder();
        const auto places = [&controls] {
            QStringList list;
            for (QWidget *w : controls) {
                const QRect r(w->mapTo(w->window(), QPoint(0, 0)), w->size());
                list << QStringLiteral("%1 %2,%3 %4x%5").arg(describe(w)).arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
            }
            return list;
        };
        const QStringList before = places();
        // Each control's look with the keyboard elsewhere (the pointer, where
        // it is on a desktop, may be over one: that one is passed over).
        QHash<QWidget *, QImage> unfocused;
        for (QWidget *w : controls) {
            if (w->isVisible() && !w->underMouse())
                unfocused.insert(w, w->grab().toImage());
        }
        // Unfocused, no slider is framed (a stylesheet rule for the focused
        // handle once framed both sliders all the time).
        for (const char *name : {"SeekSlider", "VolumeSlider"}) {
            QWidget *slider = byName(name);
            if (!unfocused.contains(slider))
                continue;
            const QImage &image = unfocused.value(slider);
            const QColor top = image.pixelColor(image.width() / 2, 0);
            QVERIFY2(!(top.red() > 200 && top.green() > 100 && top.green() < 170 && top.blue() < 110),
                     qPrintable(QStringLiteral("%1 has a frame: %2").arg(QLatin1String(name), top.name())));
        }
        for (int i = 0; i < 14; ++i) {
            tab(m_window.get());
            QApplication::processEvents();
            QCOMPARE(places(), before);
            QWidget *f = focused();
            if (!unfocused.contains(f) || qobject_cast<QListView *>(f))
                continue;   // the list shows its chosen row, not a ring
            const QImage now = f->grab().toImage();
            const QImage then = unfocused.value(f);
            QCOMPARE(now.size(), then.size());
            QVERIFY2(now != then, qPrintable(describe(f) + QStringLiteral(": no ring")));
            if (qobject_cast<QSlider *>(f))
                continue;   // its ring is on the handle
            // Inside the ring (2 px, and its rounded corners), all is as it
            // was: the ring took its width from the padding. The grab is in
            // the screen's own pixels, two to a point on a Retina Mac, so
            // the ring's margins are counted in them too.
            const qreal ratio = now.devicePixelRatio();
            const int edge = int(std::ceil(3 * ratio));
            const int corner = int(std::ceil(5 * ratio));
            const QRect wide = now.rect().adjusted(edge, corner, -edge, -corner);
            const QRect tall = now.rect().adjusted(corner, edge, -corner, -edge);
            QVERIFY2(now.copy(wide) == then.copy(wide) && now.copy(tall) == then.copy(tall),
                     qPrintable(describe(f) + QStringLiteral(": moved inside its ring")));
        }
    }

    /// A click never gives a control the focus: no ring after a click, and
    /// Space keeps playing and pausing.
    void clickLeavesTheFocusAlone()
    {
        open2();
        for (const char *name : {"NextButton", "MuteButton", "FitButton", "PlaylistButton"}) {
            QWidget *button = byName(name);
            QTest::mouseClick(button, Qt::LeftButton);
            QVERIFY2(focused() != button, name);
        }
        QVERIFY(m_window->controls()->hasKeyboardFocus() == false);
    }

    /// What a screen reader says of the buttons whose job changes: what a
    /// press does now.
    void namesFollowWhatAPressDoes()
    {
        open2();
        MpvPlayer *player = m_window->player();
        const auto nameOf = [this](const char *object) {
            QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(byName(object));
            return iface ? iface->text(QAccessible::Name) : QStringLiteral("(no such control: %1)").arg(QLatin1String(object));
        };
        QCOMPARE(nameOf("PlayPauseButton"), QStringLiteral("Play"));
        player->play();
        QTRY_COMPARE(nameOf("PlayPauseButton"), QStringLiteral("Pause"));
        QCOMPARE(nameOf("MuteButton"), QStringLiteral("Mute"));
        key(m_window.get(), Qt::Key_M);
        QTRY_COMPARE(nameOf("MuteButton"), QStringLiteral("Unmute"));
        QCOMPARE(nameOf("FullscreenButton"), QStringLiteral("Fullscreen"));
        m_window->toggleFullscreen();
        QTRY_COMPARE(nameOf("FullscreenButton"), QStringLiteral("Leave fullscreen"));
        // Each change made before the next: macOS animates full screen and
        // passes over a request to leave it made meanwhile, so the window
        // would stay full screen (named "Leave fullscreen" again) over the
        // next tests' windows. The window system's report, as tst_window_size
        // waits for it (at most 2 s on a Mac, 0.3 s elsewhere).
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        m_window->leaveFullscreen();
        QTRY_COMPARE(nameOf("FullscreenButton"), QStringLiteral("Fullscreen"));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->sizer()->stateChangePending(), WindowSizer::kStateChangeTimeoutMs + 2000);
        QCOMPARE(nameOf("FullscreenButton"), QStringLiteral("Fullscreen"));
        // The playlist button is a toggle: its state says open or closed.
        QAccessibleInterface *list = QAccessible::queryAccessibleInterface(byName("PlaylistButton"));
        QVERIFY(list);
        QVERIFY(list->state().checkable);
        QVERIFY(!list->state().checked);
        key(m_window.get(), Qt::Key_P);
        QTRY_VERIFY(list->state().checked);
    }

    /// The seek bar as a screen reader has it: a time, in seconds, and a
    /// value it sets seeks there. On the focused bar Home goes to the start.
    void seekBarSpeaksATimeAndSeeks()
    {
        open2();
        MpvPlayer *player = m_window->player();
        QAccessibleInterface *seek = QAccessible::queryAccessibleInterface(byName("SeekSlider"));
        QVERIFY(seek && seek->valueInterface());
        QCOMPARE(seek->role(), QAccessible::Slider);
        QCOMPARE(seek->text(QAccessible::Name), QStringLiteral("Position"));
        QTRY_COMPARE(seek->text(QAccessible::Value), QStringLiteral("0:05 of 0:30"));
        QCOMPARE(seek->valueInterface()->currentValue().toInt(), 5);
        QCOMPARE(seek->valueInterface()->maximumValue().toInt(), 30);
        QCOMPARE(seek->valueInterface()->minimumStepSize().toInt(), 5);
        // A screen reader sets 12 s (VoiceOver's increment does it so too).
        seek->valueInterface()->setCurrentValue(12);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 12) < 0.2, 5000);
        QTRY_COMPARE(seek->text(QAccessible::Value), QStringLiteral("0:12 of 0:30"));
        // Home on the focused bar: back to the start.
        tabTo(byName("SeekSlider"));
        key(m_window.get(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < 0.2, 5000);
        // Page Up: 30 s on (here to the end, the clip's 30 s): it seeks.
        player->seek(2);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(player->position() - 2) < 0.2, 5000);
        key(m_window.get(), Qt::Key_PageUp);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 20 || m_window->playlist()->currentIndex() == 1, 5000);
    }

    /// The focused volume slider takes the arrow keys (the film stays where
    /// it is); a screen reader reads and sets the volume as a number.
    void volumeSliderByKeyboard()
    {
        open2();
        MpvPlayer *player = m_window->player();
        m_window->setVolumeLevel(50);
        tabTo(byName("VolumeSlider"));
        const double at = player->position();
        key(m_window.get(), Qt::Key_Right);
        QTRY_COMPARE(player->volume(), 55.0);
        key(m_window.get(), Qt::Key_Left);
        key(m_window.get(), Qt::Key_Left);
        QTRY_COMPARE(player->volume(), 45.0);
        QTest::qWait(200);
        QVERIFY2(std::abs(player->position() - at) < 0.5, "the arrows seeked the film");
        QAccessibleInterface *volume = QAccessible::queryAccessibleInterface(byName("VolumeSlider"));
        QVERIFY(volume && volume->valueInterface());
        QCOMPARE(volume->text(QAccessible::Name), QStringLiteral("Volume"));
        QCOMPARE(volume->valueInterface()->currentValue().toInt(), 45);
        volume->valueInterface()->setCurrentValue(70);
        QTRY_COMPARE(player->volume(), 70.0);
    }

    /// While the keyboard is on the bar it stays shown; Tab brings faded
    /// controls back first, so it lands on them.
    // Cmd+? on a Mac opens the player's list of keys, from the first press
    // on. The Mac's check of 0.5.0 found that it opened macOS's own Help
    // search instead, until the list had been opened from the menu once.
    void commandQuestionMarkOpensTheKeyList()
    {
#ifdef Q_OS_MACOS
        const auto list = [this] { return m_window->findChild<QDialog *>(QStringLiteral("KeyboardShortcuts")); };
        QVERIFY(!list());
        QVERIFY2(!mackey::pressCommandQuestionMark(), "macOS's Help menu opened");
        QTRY_VERIFY(list() && list()->isVisible());
        // Again with the list open: the same list, no second one.
        QVERIFY(!mackey::pressCommandQuestionMark());
        QCOMPARE(m_window->findChildren<QDialog *>(QStringLiteral("KeyboardShortcuts")).size(), 1);
        list()->close();
        QTRY_VERIFY(!list());
        QVERIFY(!mackey::pressCommandQuestionMark());
        QTRY_VERIFY(list() && list()->isVisible());
#else
        VP_SKIP("macOS only: elsewhere no system key is in the way (tst_window presses the list's key)");
#endif
    }

    // The player's window destroyed with its list of keys still open, as by
    // the test above. The list, as it went, gave the focus away, which set
    // the menu items for the window in front: they were gone already, and
    // the program crashed. (The app itself didn't, closed by its window's
    // button with the list open: 0.5.0 on a Mac, 19 December.)
    void theWindowClosesWithTheKeyListOpen()
    {
        const QList<QAction *> actions = m_window->actions();
        const auto keys = std::find_if(actions.begin(), actions.end(), [](const QAction *a) {
            return a->shortcut() == QKeySequence(QKeySequence::HelpContents);
        });
        QVERIFY(keys != actions.end());
        (*keys)->trigger();
        auto *list = m_window->findChild<QDialog *>(QStringLiteral("KeyboardShortcuts"));
        QVERIFY(list);
        // Without the focus the list gives none away as it goes. (A Mac that
        // keeps Terminal in front leaves it without: KeysActive.h.)
        if (!QTest::qWaitFor([&] { return QGuiApplication::focusWindow() == list->windowHandle(); }, 5000))
            VP_SKIP("the system didn't give the list the keyboard, so its going shows nothing");
        m_window.reset();
    }

    void barStaysWhileTheKeyboardIsOnIt()
    {
        const Quicker quicker;
        open2();
        ControlBar *bar = m_window->controls();
        QVERIFY(!bar->isInteracting());
        tabTo(byName("PlayPauseButton"));
        QVERIFY(bar->hasKeyboardFocus());
        QVERIFY(bar->isInteracting());
        // Away again: the video.
        area()->setFocus(Qt::OtherFocusReason);
        QVERIFY(!bar->isInteracting());
        // The rest needs a picture, and the pointer off the bar so that the
        // controls fade: only X11 lets a test move it here (a Mac's Terminal
        // keeps Qt from seeing real pointer moves). Said, not passed over.
        if (QGuiApplication::platformName() != QLatin1String("xcb"))
            VP_SKIP("the keyboard's checks passed; that Tab brings faded controls back was not tested: "
                    "it needs the pointer moved off the bar, which a test does only on Linux (X11)");
        if (!m_hasVideo)
            VP_SKIP("the keyboard's checks passed; that Tab brings faded controls back was not tested: "
                    "mpv showed no picture here");
        QCursor::setPos(m_window->mapToGlobal(QPoint(m_window->width() / 2, 40)));
        m_window->player()->play();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 6000);
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 3000);
        tab(m_window.get());
        QVERIFY(m_window->controlsShown());
        QCOMPARE(focused(), byName("SeekSlider"));
        QTest::qWait(uitiming::ms(2000) + 800);   // past the time they fade after
        QVERIFY(m_window->controlsShown());
        // A click on the picture: the keyboard leaves the bar, which fades.
        QTest::mouseClick(m_window->findChild<MpvVideoWidget *>(), Qt::LeftButton, {}, QPoint(20, 20));
        QCOMPARE(focused(), area());
        // The pointer moves a little after the click, as a hand does; that
        // brings the controls back for their full time, so they can't fade
        // before the click pauses the film.
        QCursor::setPos(m_window->mapToGlobal(QPoint(m_window->width() / 2 + 10, 50)));
        // The click pauses only once the time for a double click has passed
        // (a double click is fullscreen); paused, the controls stay. Wait for
        // that pause, then play: the bar must fade with the keyboard off it.
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isPaused(), 5000);
        m_window->player()->play();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isPaused(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 6000);
    }

    /// The playlist by keyboard alone: Tab chooses the playing row, the
    /// arrows and Return play another, Alt+arrows move it, Delete removes
    /// it, and Clear and Undo are reached by Tab.
    void playlistByKeyboard()
    {
        m_window->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4"), data("tone.opus")});
        QTRY_COMPARE(m_window->playlist()->count(), 3);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->player()->pause();
        key(m_window.get(), Qt::Key_P);
        QTRY_VERIFY(m_window->playlistPanel()->isVisible());
        PlaylistView *view = m_window->playlistPanel()->view();
        tabTo(view);
        QCOMPARE(view->selectedRows(), QList<int>{0});   // the playing one, shown chosen
        key(m_window.get(), Qt::Key_Down);
        QCOMPARE(view->selectedRows(), QList<int>{1});
        key(m_window.get(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_160x90.mp4"), 10000);
        QVERIFY(!m_window->isFullScreen());
        // Alt+Down, then Alt+Up twice: to the end, and to the top.
        key(m_window.get(), Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(names(), QStringList({"clip_30s.mp4", "tone.opus", "clip_160x90.mp4"}));
        QCOMPARE(view->selectedRows(), QList<int>{2});
        key(m_window.get(), Qt::Key_Up, Qt::AltModifier);
        key(m_window.get(), Qt::Key_Up, Qt::AltModifier);
        QCOMPARE(names(), QStringList({"clip_160x90.mp4", "clip_30s.mp4", "tone.opus"}));
        QCOMPARE(view->selectedRows(), QList<int>{0});
        key(m_window.get(), Qt::Key_Up, Qt::AltModifier);   // at the top: stays
        QCOMPARE(names(), QStringList({"clip_160x90.mp4", "clip_30s.mp4", "tone.opus"}));
        // Delete removes the chosen row (the last, two down).
        key(m_window.get(), Qt::Key_Down);
        key(m_window.get(), Qt::Key_Down);
        QCOMPARE(view->selectedRows(), QList<int>{2});
        key(m_window.get(), Qt::Key_Delete);
        QCOMPARE(names(), QStringList({"clip_160x90.mp4", "clip_30s.mp4"}));
        // Clear, by Tab and Space; then Undo, by Tab and Space too.
        tabTo(byName("PlaylistClearButton"));
        key(m_window.get(), Qt::Key_Space);
        QTRY_VERIFY(m_window->playlist()->isEmpty());
        QTRY_VERIFY(m_window->controls()->isUndoShown());
        tabTo(byName("UndoButton"));
        key(m_window.get(), Qt::Key_Space);
        QTRY_COMPARE(names(), QStringList({"clip_160x90.mp4", "clip_30s.mp4"}));
    }

    /// The rows say which file plays and which can't be played (the list
    /// shows it by colour and a mark), and why.
    void rowsSayWhichPlaysAndWhichFailed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile broken(dir.path() + QStringLiteral("/broken.mp4"));   // random bytes named .mp4
        QVERIFY(broken.open(QIODevice::WriteOnly) && broken.write(QByteArray(4096, '\x5a')) == 4096);
        broken.close();
        m_window->openFiles({broken.fileName(), data("clip_30s.mp4")});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("clip_30s.mp4"), 10000);
        QAccessibleInterface *list = QAccessible::queryAccessibleInterface(byName("PlaylistView"));
        QVERIFY(list);
        QCOMPARE(list->text(QAccessible::Name), QStringLiteral("Playlist"));
        const auto row = [list](int i) {
            QAccessibleInterface *cell = list->child(i);
            return cell ? cell->text(QAccessible::Name) + QStringLiteral(" | ") + cell->text(QAccessible::Description) : QString();
        };
        QTRY_VERIFY_WITH_TIMEOUT(row(0).startsWith(QLatin1String("broken.mp4, can't be played | Can't play: ")), 5000);
        QCOMPARE(row(1), QStringLiteral("clip_30s.mp4, playing | "));
    }

private:
    QWidget *byName(const char *name) const
    {
        return m_window->findChild<QWidget *>(QLatin1String(name));
    }

    QWidget *area() const { return byName("centralWidget"); }

    QStringList names() const
    {
        QStringList list;
        for (int i = 0; i < m_window->playlist()->count(); ++i)
            list << m_window->playlist()->index(i).data().toString();
        return list;
    }

    /// Two clips, the first paused at 5 s.
    void open2()
    {
        MainWindow *w = m_window.get();
        w->openFiles({data("clip_30s.mp4"), data("clip_160x90.mp4")});
        QTRY_VERIFY_WITH_TIMEOUT(!w->player()->isIdle() && w->player()->duration() > 25, 10000);
        w->player()->pause();
        QTRY_VERIFY(w->player()->isPaused());
        w->player()->seek(5);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(w->player()->position() - 5) < 0.2, 5000);
        QTRY_VERIFY(w->controls()->findChild<QWidget *>(QStringLiteral("NextButton"))->isEnabled());
    }

    /// Presses Tab until `target` has the focus (fails after a round).
    void tabTo(QWidget *target)
    {
        QVERIFY(target);
        for (int i = 0; i < 30 && focused() != target; ++i)
            tab(m_window.get());
        QVERIFY2(focused() == target, qPrintable(describe(target) + QStringLiteral(" never got the focus")));
    }

    /// Every widget Tab reaches, going round the window's whole chain.
    QSet<QWidget *> tabStops()
    {
        QSet<QWidget *> stops;
        for (int i = 0; i < 40; ++i) {
            tab(m_window.get());
            QApplication::processEvents();
            if (QWidget *f = focused(); f && f->window() == m_window.get())
                stops.insert(f);
        }
        return stops;
    }

    /// The Menu key (and Shift+F10 on Windows) as the system hands it on:
    /// Windows and X11 turn the key into a context-menu request from the
    /// keyboard for the window, which Qt gives to the focused widget. (A
    /// key event sent by QTest never becomes one: that is the platform's
    /// part. A real Menu key press on X11 was checked by hand.)
    bool menuKeyOpensMenu()
    {
        QWidget *target = focused() && focused()->window() == m_window.get() ? focused() : m_window.get();
        QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(5, 5), target->mapToGlobal(QPoint(5, 5)));
        QApplication::sendEvent(target, &event);
        const bool open = QTest::qWaitFor([] { return qobject_cast<QMenu *>(QApplication::activePopupWidget()); }, 2000);
        if (QWidget *popup = QApplication::activePopupWidget())
            popup->close();
        return open;
    }

    std::unique_ptr<MainWindow> m_window;
    bool m_hasVideo = false;
};

QTEST_MAIN(TestAccess)
#include "tst_access.moc"
