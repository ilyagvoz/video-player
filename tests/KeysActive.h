#pragma once

// keysactive::activate(window): makes a test window the one that key presses
// go to, so that the app's menu shortcuts (arrow keys seek, W fits) fire.
//
// The key tests press keys with QTest, straight into Qt. A shortcut fires
// only while its window is Qt's active window (QApplication::activeWindow(),
// which Qt's shortcut map reads). Qt makes a window its active one when the
// system says the window came to the front. On a Mac desktop, started from
// Terminal (or Claude Code in Terminal), macOS may refuse to bring the test
// program to the front: since macOS 14 activation is the system's call, and
// Terminal keeps it. The key tests then skipped, and a Mac run proved
// nothing about keys.
//
// So, first the system is asked, as before. If it says no, on macOS the
// window is made Qt's active window directly (QApplication::setActiveWindow,
// the call Qt's own Mac support makes when macOS activates a window: it sets
// the active window and focus, and sends the activation and focus events).
// The key presses then take the same way through Qt and the app as a real
// keyboard's once a person clicks the window. Only macOS's own step of
// bringing the program to the front is left out; the installed app gets
// that from the click (the guide's hands-on check presses a key there).
// Everywhere else a window that the system won't activate is a failure, as
// before: activate() returns None.
//
// VP_TEST_KEYS_WITHOUT_SYSTEM=1 takes the Mac's way on any system: the window
// is shown without being activated and is made active in Qt alone. Linux CI
// runs tst_seek's key tests that way too (tst_seek_keys_without_system), so
// the way a Mac takes is checked on every change.
//
// Each test program prints one "Keys: ..." line saying which way its keys
// went; the Mac build script's summary shows it (scripts/local/build-macos.sh).

#include <QApplication>
#include <QTest>
#include <QWidget>

namespace keysactive {

enum class How { System, QtOnly, None };

inline bool withoutSystem()
{
    return qEnvironmentVariableIntValue("VP_TEST_KEYS_WITHOUT_SYSTEM") == 1;
}

/// Call before the window is first shown.
inline void prepare(QWidget *window)
{
    if (withoutSystem())
        window->setAttribute(Qt::WA_ShowWithoutActivating);
}

/// Prints which way keys reach the window, once per program.
inline void say(How how)
{
    static bool said = false;
    if (said || how == How::None)
        return;
    said = true;
    if (how == How::System)
        qInfo("Keys: the system made the window active; key presses went to it");
    else
        qInfo("Keys: the system left the window inactive (on a Mac: Terminal stayed in front), so it was made "
              "active in Qt alone; key presses took the app's usual way through Qt to it");
}

/// Makes `window` (shown and exposed) the one that keys go to: by the
/// system, else, on macOS or with VP_TEST_KEYS_WITHOUT_SYSTEM=1, in Qt alone.
inline How activate(QWidget *window)
{
    How how = How::None;
    if (!withoutSystem()) {
        window->activateWindow();
        if (QTest::qWaitForWindowActive(window))
            how = How::System;
    } else if (QApplication::activeWindow() == window->window()) {
        how = How::System;   // a window manager activated it unasked: Qt's way alone isn't shown
    }
#ifndef Q_OS_MACOS
    if (how == How::None && !withoutSystem())
        return How::None;
#endif
    if (how == How::None) {
        // Deprecated since Qt 6.5 for apps ("use activateWindow()"), which is
        // what the system refused above; still Qt's own way in.
        QT_WARNING_PUSH
        QT_WARNING_DISABLE_DEPRECATED
        QApplication::setActiveWindow(window);
        QT_WARNING_POP
        if (QApplication::activeWindow() == window->window())
            how = How::QtOnly;
    }
    say(how);
    return how;
}

} // namespace keysactive
