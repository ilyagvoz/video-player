#pragma once

// shortwindow::apply(window): on Linux CI, a test window that isn't about its
// own size starts shorter than the first-start size, at the same width.
//
// Every frame of the video, and every change to the controls over it, is
// drawn in software on CI (Mesa's llvmpipe on a virtual display), and that
// costs CPU in proportion to the window's pixels: mpv draws the picture over
// the whole video area, and Qt puts the whole window together again for
// each change. Measured on 4 cores, the drawing was about two thirds of
// tst_window's CPU time, and the tests share those 4 cores with the build
// and every other test (docs/ci.md). At 960 x 300 instead of 960 x 600 the
// window has half the pixels, and tst_window, tst_seek and tst_access took
// a third less CPU (141 CPU-s to 93 CPU-s, each test run on its own), with
// every function passing and running the same lines (a coverage build).
// tst_big_folder, tst_open_files and tst_odd_names start short too (17
// December 2026): 51.5 CPU-s to 37.7 for their five tests on CI.
//
// 200 px since 22 December 2026: the picture is drawn a third smaller again,
// and the same lines of the app run (a coverage build). The tests that press
// or drop on the playlist's fourth row ask for the height it needs
// (roomForRows()).
//
// tst_hdr_colour starts short too, 300 px (24 December 2026): its picture has
// to stay larger than its clips.
//
// The width stays the first start's (WindowSizer::kDefaultSize): the
// control bar lays itself out by its width alone (ControlBar::
// fitControlsToWidth), so it shows the same controls as before, and every
// test takes the same way through them. Tests that need the first-start
// size, or another, set it themselves, as they did (leftOutFileShowsWhole
// InTheFirstWindow, loadingNeverResizesTheWindow, ...).
//
// Only where tests/CMakeLists.txt sets VP_TEST_WINDOW_HEIGHT: the Linux
// runs on displays of their own (CI, scripts/local/linux.sh), for the tests
// whose subject is not the window's size. The window-size and Fit tests
// (tst_window_size, tst_screens, tst_shipped) keep their sizes, and on the
// owner's Mac and PC every test window opens at its usual size.

#include "ui/WindowSizer.h"

#include <QRect>
#include <QSize>
#include <QWidget>
#include <QtGlobal>

namespace shortwindow {

/// The height set for test windows here, or 0 (the usual size).
inline int height()
{
    return qMax(0, qEnvironmentVariableIntValue("VP_TEST_WINDOW_HEIGHT"));
}

/// `usual`, or as wide and this height where one is set.
inline QSize size(QSize usual)
{
    if (const int h = height(); h > 0)
        usual.setHeight(h);
    return usual;
}

/// Sizes the window as `usual` (QWidget::resize), or, where a height is
/// set, at that height with the same centre as a window of the usual size
/// would have: so the pointer, where a test leaves it or at the screen's
/// centre where the display starts it, is over the same part of the window
/// as before (over the picture, not on the controls, which then stay up
/// while the pointer rests on them: MainWindow::controlsMustStay()). A
/// window that already comes at that height, placed where the last test's
/// short window was left (the window remembers its place: WindowSizer), is
/// only made as wide, where it is: centring it again would move each test's
/// window further down, off the screen. Before the window is first shown.
inline void resize(QWidget *window, QSize usual)
{
    if (height() <= 0 || window->height() == height()) {
        window->resize(size(usual));
        return;
    }
    QRect r(window->geometry().topLeft(), usual);
    const QPoint centre = r.center();
    r.setSize(size(usual));
    r.moveCenter(centre);
    window->setGeometry(r);
}

/// For a window that opens at the first-start size, where it opens
/// (WindowSizer places it): shorter where a height is set, as resize()
/// does; nothing otherwise.
inline void apply(QWidget *window)
{
    if (height() > 0)
        resize(window, WindowSizer::kDefaultSize);
}

/// For a test that presses or drops on rows of the playlist: the window at
/// least as tall as four rows need (300 px), where it is made shorter.
inline void roomForRows(QWidget *window)
{
    constexpr int kFourRows = 300;
    if (height() > 0 && window->height() < kFourRows)
        window->resize(window->width(), kFourRows);
}

} // namespace shortwindow
