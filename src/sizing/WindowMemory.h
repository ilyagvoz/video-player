#pragma once

#include "sizing/WindowSizing.h"

#include <QMargins>
#include <QRect>
#include <QSize>
#include <QString>

class QSettings;

/// Rules 3 and 4: the window's size and position are remembered across
/// restarts, and the Fit button's result becomes the remembered size.
/// Pure functions plus QSettings helpers; no widgets. See docs/sizing.md.
namespace sizing {

/// What is remembered about the window.
struct WindowPlacement
{
    /// Client-area geometry (QWidget::geometry()), logical pixels. While the
    /// window is maximised or full screen, its normal geometry
    /// (QWidget::normalGeometry()), so it comes back at the size the user set.
    QRect geometry;
    /// frameGeometry() minus geometry() when saved. Used to keep the title bar
    /// on screen at the next start, before the window has a frame to measure.
    /// Measure it while the window is normal: in full screen it is zero.
    QMargins frameMargins;
    /// QScreen::name() of the screen the window was mostly on.
    QString screenName;
    /// The window was maximised: restore the geometry, then maximise.
    /// (Full screen is not restored; the window comes back at its normal size.)
    bool maximized = false;
    /// That screen's device pixel ratio when saved (1.25 at 125 % scaling);
    /// 0 if unknown (saved by an older version). restorePlacement() keeps the
    /// window's physical size when the screen's scaling has changed since.
    qreal scale = 0.0;
    /// That screen's top-left corner (QScreen::geometry().topLeft()) when
    /// saved, if known (`hasScreenOrigin`). Global coordinates start at the
    /// primary screen's corner (on macOS the display with the menu bar), so
    /// they all shift when another screen becomes the primary one: a laptop
    /// closed with an external display (clamshell), the menu bar dragged to
    /// another display. followedScreen() moves the window with its screen.
    QPoint screenOrigin;
    bool hasScreenOrigin = false;
    /// The client area of a normal window in the window system's own
    /// physical pixels, where the app can read them (Windows:
    /// native::windowClientPixels()); invalid where unknown (macOS, Linux,
    /// older versions). At a fractional scaling `geometry` is these
    /// rounded to whole logical pixels, and can't bring every size back:
    /// at 150 % a window 880 px wide is 586.67 logical pixels, saved as 587,
    /// which Qt makes 881 px at the next start. See exactNativeGeometry().
    QRect nativeGeometry;

    bool isValid() const { return geometry.isValid(); }
    QRect frameGeometry() const { return geometry.marginsAdded(frameMargins); }
};

/// Rule 4: what to remember after the Fit button was applied. Not maximised.
/// Invalid if the fit was (nothing was resized).
WindowPlacement placementAfterFit(const FitResult &fit);

struct RestoredPlacement
{
    /// For QWidget::setGeometry() before the window is shown; then
    /// showMaximized() if `maximized`.
    QRect geometry;
    bool maximized = false;
    /// Index into the screens given of the screen the window lands on; -1 if
    /// there were none.
    int screenIndex = -1;
    /// The saved placement was changed to fit the screens as they are now
    /// (moved, shrunk, or the default used).
    bool adjusted = false;
};

/// Title bar height assumed when the frame margins are not known (first
/// start, or saved without them). Windows' is about 31 px, macOS's 28 pt.
constexpr int kAssumedTitleBarHeight = 40;

/// Side and bottom border assumed when the frame margins are not known, for
/// a window restorePlacement() has to shrink or move: Windows reports 8 px
/// (a 1 px line and an invisible resize area), openbox's bottom grip is
/// 6 physical px, macOS has none.
constexpr int kAssumedBorder = 8;

/// `saved` as it is at the screens' scaling now. If the screen it was saved
/// on (by name) now has another device pixel ratio, the window keeps its
/// physical size and its physical place on that screen: logical sizes,
/// position and frame margins are multiplied by the old ratio over the new
/// one. A window that filled half of a screen at 125 % fills half of it at
/// 150 % too, instead of growing by a fifth. Unchanged if the scale is not
/// known, the screen is gone, or its ratio is the same.
WindowPlacement rescaledPlacement(const WindowPlacement &saved, const Screens &screens);

/// `saved` moved by as much as its screen's corner has moved since, so it
/// comes back at the same place on the same screen. Global coordinates are
/// counted from the primary screen's corner: when another screen becomes the
/// primary one (on a Mac, closing the laptop with an external display
/// attached, or dragging the menu bar to another display in the display
/// settings), every screen's position changes, and so do the screens'
/// positions when they are rearranged. Unchanged if the origin was not saved
/// (older versions), no screen or several have the saved name (two monitors
/// of one model), or that screen has not moved.
WindowPlacement followedScreen(const WindowPlacement &saved, const Screens &screens);

/// Rule 3: where the window goes at start-up. Only the client area and title
/// bar count as the window here (visiblePart()), so side and bottom borders
/// may reach past a screen's edge, as for a window Windows snapped. Where the
/// frame is not known (first start), a window that is shrunk or moved keeps
/// room for borders too (kAssumedBorder), so it is wholly on the screen.
///
/// - A placement lying wholly on the screens' available areas (one screen,
///   or several side by side) comes back exactly as saved.
/// - Otherwise it goes to the screen it overlaps most; with no overlap (its
///   monitor was removed or moved), to the screen with the saved name, else
///   the primary screen.
/// - If it is larger than that screen's available area it shrinks, keeping
///   its proportions, but never below `minimumSize`.
/// - If at least half of it was on that screen, it moves only as far as
///   needed to lie inside the available area; otherwise it is centred there.
/// - With no valid saved placement (first start, unreadable settings), a
///   window of `defaultSize` is centred on the primary screen.
/// - All of this after followedScreen() and rescaledPlacement(): the window
///   follows its screen if that screen's position changed, and a change of
///   scaling keeps the physical size.
///
/// Known limit: on Windows with monitors at different scaling, Qt's logical
/// coordinates leave a gap between those screens, so a window spanning them
/// is moved wholly onto one at the next start.
RestoredPlacement restorePlacement(const WindowPlacement &saved, const Screens &screens,
                                   const QSize &defaultSize, const QSize &minimumSize = QSize());

/// True when Qt reports a top-level window whose client area is `native`
/// (physical pixels) on `screen` as `logical`: each side's size, and its
/// place counted from the screen's corner (which Qt keeps where the system
/// has it), scaled by the screen's device pixel ratio and rounded, as
/// QHighDpi::fromNativeWindowGeometry() does. A half pixel either way
/// counts as rounding.
bool nativeMatchesLogical(const QRect &native, const QRect &logical, const Screen &screen);

/// Rule 3 at a fractional scaling: the client area to give the window in
/// the window system's physical pixels after restorePlacement() placed it
/// as `placed`, so it comes back at exactly the size and place it had, not
/// the logical geometry's rounding of them (881 px for 880 at 150 %, and a
/// pixel lower). Only where nothing changed since it was saved: `placed`
/// is `saved` as it was (not adjusted, not maximised), the screen it was
/// saved on is there once by its name, at the scale and corner saved, and
/// `saved.nativeGeometry` is what Qt reports as `saved.geometry` there
/// (nativeMatchesLogical(): a value an older version left beside a newer
/// logical one, or a hand-edited one, doesn't). Invalid otherwise, and then
/// the logical geometry stands. At a whole scaling the result is that
/// geometry's own pixels: nothing moves.
QRect exactNativeGeometry(const WindowPlacement &saved, const RestoredPlacement &placed, const Screens &screens);

/// Undo after a Fit, at a fractional scaling: the client area to give the
/// window in the window system's physical pixels once Undo has set it to
/// the logical geometry `back`, when `native` were its pixels at the
/// logical geometry `before` that the Fit left, and it is on `screen` now.
/// `native` only while Undo puts the window back where it was (`back` is
/// `before`: not moved or shrunk onto a screen) and `native` is still what
/// Qt reports as `back` on that screen (nativeMatchesLogical()): after a
/// change of scaling or a move of the screens since the Fit, those pixels
/// are another size or place, and Qt's geometry stands. Invalid otherwise.
QRect nativeForUndo(const QRect &native, const QRect &before, const QRect &back, const Screen &screen);

/// Rule 3 while the player runs: after the monitors changed (one unplugged,
/// its resolution lowered, the screens rearranged), is the window lost? True
/// when less than half of `visible` (the window as the user sees it, see
/// visiblePart()) lies on the screens' available areas, or when less than
/// kGrabbableTitleBar pixels of its top strip (`titleBarHeight` high, at
/// least 1 px) do, so the title bar can't be grabbed to drag it back. A
/// window the user left hanging partly off a screen edge is not lost.
/// Windows and macOS move windows off a monitor that goes away themselves;
/// X11 window managers may not. False without screens.
bool isWindowLost(const QRect &visible, int titleBarHeight, const Screens &screens);

/// Rule 3 while the player runs, too: after the monitors changed, is the
/// window larger than the screen it is on, though not lost? True when
/// `window` (the client area and title bar, what restorePlacement() keeps on
/// screen) is wider or taller than the available area of the screen holding
/// most of it, and does not lie wholly on the screens' available areas.
/// That is a screen made smaller under the window: a lower resolution, a
/// larger scaling (Windows keeps a window's logical size then, while the
/// screen's shrinks), a smaller monitor in place of a larger one, or one of
/// two monitors a window was stretched across unplugged. At start-up the
/// same window would be shrunk onto that screen; while running it would be
/// left sticking out past the screen's edges, its controls out of sight.
/// A window across two monitors side by side, wholly on them, is the
/// user's: false. False without screens.
bool isWindowTooLarge(const QRect &window, const Screens &screens);

/// How much of the title bar must stay on a screen to grab it: this many
/// pixels across, or its whole width if narrower.
constexpr int kGrabbableTitleBar = 100;

/// Settings keys live under this group ("window/x", "window/width", ...).
inline constexpr char kSettingsGroup[] = "window";

/// Writes `placement` to `settings` (group kSettingsGroup).
void savePlacement(QSettings &settings, const WindowPlacement &placement);

/// Reads what savePlacement() wrote. Invalid if the position or size is
/// missing, not a number or absurd. Unreadable frame margins count as none,
/// an unreadable maximised flag as not maximised, an unreadable native
/// geometry as unknown.
WindowPlacement loadPlacement(const QSettings &settings);

} // namespace sizing
