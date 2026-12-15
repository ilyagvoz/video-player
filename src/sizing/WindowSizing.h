#pragma once

#include <QMargins>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>

class QScreen;

/// Window-size rules, kept free of widgets so they can be unit-tested.
/// docs/sizing.md states the rules in plain words; this header is the API the
/// window code calls.
///
/// All rectangles and sizes are in Qt's logical (device-independent) pixels,
/// the units of QWidget::geometry() and QScreen::availableGeometry(), except
/// where a name says "framebuffer" or "pixels": those are physical pixels,
/// logical size times the screen's device pixel ratio.
///
/// The owner's rules:
///  1. Keep-size (default): loading a file never resizes the window. The
///     picture is the largest aspect-correct rectangle inside the video area,
///     centred: scaled up for small videos, down for large ones.
///  2. Fit button: the window becomes the largest one whose video area has
///     exactly the video's aspect ratio and fits the screen's usable area, so
///     the picture fills it with no bar on any side.
///  3. The window's size and position are remembered across restarts, and
///     clamped back onto the screens if a monitor is gone or smaller
///     (WindowMemory.h).
///  4. After the Fit button, the new size is the remembered one
///     (placementAfterFit() in WindowMemory.h).
namespace sizing {

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------

/// One monitor as Qt reports it, in logical pixels.
struct Screen
{
    QString name;                  ///< QScreen::name(): finds it again after a restart
    QRect geometry;                ///< QScreen::geometry(): the whole monitor
    QRect available;               ///< QScreen::availableGeometry(): minus taskbar, Dock, menu bar
    qreal devicePixelRatio = 1.0;  ///< 1.5 at 150 % scaling, 2 on a Retina display
    bool primary = false;
    /// The monitor and its available area in physical pixels, as the window
    /// system itself reports them, where the app can ask it (Windows):
    /// Qt's logical numbers above are these, rounded. Empty when unknown;
    /// set them only through withNativePixels(), which checks them.
    QRect nativeGeometry{};
    QRect nativeAvailable{};
};
using Screens = QVector<Screen>;

/// The screens Qt knows about now, primary one flagged, with their physical
/// pixels where the window system tells them (withNativePixels()). Needs a
/// QGuiApplication; empty without one.
Screens currentScreens();
Screen screenFromQt(const QScreen &screen, bool primary = false);

/// `screen` as Qt reports it, with `nativeGeometry` and `nativeAvailable`,
/// the window system's physical pixels for it (on Windows, GetMonitorInfo's
/// rcMonitor and rcWork, from which Qt makes its own numbers). They are
/// kept only if Qt's numbers are theirs, rounded: the same top-left corner
/// (Qt scales a screen's size from its corner, which stays where the system
/// has it), each size within half a logical pixel, and the available area
/// inside the screen, its corner where Qt puts it: Qt 6.10 and 6.11 leave it
/// in physical pixels, other versions scale its offset from the screen's
/// corner. Then `available` becomes the free area in the logical pixels
/// that windows are placed in (their place from the screen's corner, scaled
/// as QHighDpi::fromNativeWindowGeometry() does), whatever Qt's version
/// said: with a taskbar at the top or left at 150 %, Qt 6.10's corner was
/// half again as far in as a window there is, and a window centred on it
/// reached past the screen's bottom or right. Else `screen` comes back as
/// it was.
Screen withNativePixels(const Screen &screen, const QRect &nativeGeometry, const QRect &nativeAvailable);

/// True when `screen` carries physical pixels that withNativePixels() kept.
bool hasNativePixels(const Screen &screen);

/// The whole window as the user sees it: its client area (`geometry`) plus
/// the frame (title bar and borders), less `hiddenFrame`, the part of the
/// frame the window system draws nothing in. On Windows 10 and 11 Qt counts
/// about 8 px of invisible resize border on the left, right and bottom as
/// frame, of which only a 1 px line shows; WindowSizer measures it. Linux
/// window managers draw all of their frame, and macOS has only a title bar,
/// so there it is none. Fit keeps all of this on the screen's available area.
QRect visiblePart(const QRect &geometry, const QMargins &frameMargins, const QMargins &hiddenFrame = QMargins());

/// `frameMargins` less `hiddenFrame`, side by side, never below 0.
QMargins visibleFrame(const QMargins &frameMargins, const QMargins &hiddenFrame);

/// Index into `screens` of the screen a window with frame geometry `frame` is
/// mostly on: the one with the largest overlap. Ties go to the screen holding
/// the window's centre. A window that overlaps no screen belongs to the
/// nearest one. -1 only if `screens` is empty.
int screenIndexFor(const QRect &frame, const Screens &screens);

// ---------------------------------------------------------------------------
// Rule 1: keep the window size, scale the picture into it
// ---------------------------------------------------------------------------

/// The picture of a video of display size `video` inside `area`: the largest
/// rectangle with the video's aspect ratio that fits, centred. Larger than the
/// video when the video is small, smaller when it is large. Invalid if either
/// argument is empty. (mpv itself does this inside the video widget; see
/// mpvPictureRect() for the exact pixels it draws.)
QRect fittedVideoRect(const QSize &video, const QRect &area);

/// The scale factor fittedVideoRect() applies: above 1 enlarges, below 1
/// shrinks. 0 if either argument is empty.
double fittedScale(const QSize &video, const QSize &area);

// ---------------------------------------------------------------------------
// What mpv draws, to the pixel
// ---------------------------------------------------------------------------

/// Physical framebuffer size of a widget of logical size `logical` on a
/// screen with device pixel ratio `dpr`, rounded the way QOpenGLWidget and
/// MpvVideoWidget round it (qRound of each side).
QSize framebufferSize(const QSize &logical, qreal dpr);

/// The rectangle mpv draws the picture into, inside a framebuffer of
/// `framebuffer` physical pixels, for a video of display size `video`.
///
/// This mirrors mpv's own code (video/out/aspect.c) with the player's
/// settings (keepaspect on; no panscan, zoom, pan, margins or unscaled mode;
/// square monitor pixels), including its float arithmetic and truncation.
/// That is what decides whether a 1-pixel bar appears.
///
/// `sourceHeight` is the height of the decoded frames as stored, before any
/// crop, after rotation: mpv's video-params/h, or /w when rotated by 90 or 270
/// degrees. mpv compares with it to choose between two ways of scaling. It
/// differs from video.height() for videos with tall pixels (PAR < 1) and for
/// cropped videos (an mkv crop, mpv's video-crop); 0 means "same as
/// video.height()", right for everything else.
QRect mpvPictureRect(const QSize &video, const QSize &framebuffer, int sourceHeight = 0);

/// True when mpv's picture covers the whole framebuffer, without cropping:
/// no bar of even one pixel.
bool mpvFillsFramebuffer(const QSize &video, const QSize &framebuffer, int sourceHeight = 0);

// ---------------------------------------------------------------------------
// Rule 2: the Fit button
// ---------------------------------------------------------------------------

/// Where the fitted window goes.
enum class FitPlacement {
    CenterOnScreen,  ///< centred in the available area of its screen (default)
    KeepCenter,      ///< centred where the window's centre is now, moved only to stay on screen
};

struct FitRequest
{
    /// Display size of the video: rotated and aspect-corrected, as
    /// MpvPlayer::videoSize() reports it. Empty for audio-only files.
    QSize video;
    /// Optional; see mpvPictureRect(). 0 = video.height().
    int sourceHeight = 0;
    /// The window's current QWidget::frameGeometry(): picks the screen.
    QRect frameGeometry;
    /// frameGeometry() minus geometry(): title bar and borders.
    QMargins frameMargins;
    /// The part of frameMargins nothing is drawn in (Windows 10 and 11's
    /// invisible resize borders); it may reach past the screen's edge. All
    /// the rest of the frame stays on screen; see visiblePart().
    QMargins hiddenFrame;
    /// Space inside the window around the video widget that is not video:
    /// e.g. a menu bar inside the window (Windows) or a control bar docked
    /// under the video. None when the controls overlay the video.
    QMargins chrome;
    /// The window's QWidget::minimumSize() (client area); empty for none.
    /// If it is larger than the bar-free size allows, the window is made
    /// that large and the picture gets bars (FitResult::exact is false).
    QSize minimumSize;
    FitPlacement placement = FitPlacement::CenterOnScreen;
    /// A panel inside the window on the video area's right (the open
    /// playlist), beside the picture rather than over it: this many logical
    /// pixels wide in a client area at least twice as wide, else half of it
    /// (sidePanelWidth()). 0 for none. It comes on top of `chrome`, and Fit
    /// sizes the video area, not the window, to the video: at the panel's
    /// full width, or, for a picture narrower than that (a tall video on a
    /// small screen), with the panel as wide as the picture.
    int sidePanel = 0;
    /// The window system makes only client areas whose physical size is a
    /// whole number of logical pixels' worth: a multiple of qRound(dpr) on
    /// each side (sizeStepFor()). True on Linux with X11, where Qt asks the
    /// window manager for resize steps of one logical pixel and the window
    /// manager cuts any other size down, a bar again (2 at 150 % and 175 %).
    /// Fit then picks only such sizes. False on Windows and macOS: any size.
    /// WindowSizer passes false on X11 too: it moves the steps so they go
    /// through the size Fit picks (stepOrigin()), so any size is made there
    /// as well. True is for a window system whose steps can't be moved.
    bool logicalPixelSteps = false;
    /// The frame that shows (visibleFrame()), side by side, in the physical
    /// pixels the window system draws it in, where the app can measure it
    /// (Windows: the desktop window manager's extended frame bounds): its
    /// 1 px line is 1 physical pixel at any scaling, though Qt's margins
    /// round it to a whole logical pixel. Negative on a side for unknown.
    /// Counts only on a screen of `shownFramePixelRatio`, the device pixel
    /// ratio it was measured at, and on a side only if it fits in that
    /// side's logical margin as Qt rounds it (mostFramePhysical(), which
    /// lets a 94 px title bar at 300 % be Qt's 31 logical pixels): a larger
    /// one means the window system's frame and Qt's disagree (under Wine
    /// the measure takes in more than Qt's frame), and Qt's margin counts.
    QMargins shownFramePixels{-1, -1, -1, -1};
    qreal shownFramePixelRatio = 0;
};

struct FitResult
{
    /// False when there is nothing to fit (audio only, no screens, or a
    /// screen too small for the window frame): leave the window alone.
    bool valid = false;
    /// For QWidget::setGeometry(): client area, logical pixels.
    QRect geometry;
    /// geometry plus the frame margins. Its visiblePart() (client area and
    /// the frame that shows) lies inside the screen's available area, unless
    /// minimumSize is larger than that area; only hiddenFrame may reach past
    /// it.
    QRect frameGeometry;
    /// Logical size of the video widget.
    QSize videoArea;
    /// Physical pixels mpv renders into (videoArea times the device pixel ratio).
    QSize framebuffer;
    /// True when mpv fills the video area with no bar at all.
    bool exact = false;
    /// The screen the window was fitted to (index into the screens given).
    int screenIndex = -1;
    QString screenName;
    /// That screen's top-left corner, remembered with the size so the window
    /// follows its screen if the screens' positions change (WindowMemory.h).
    QPoint screenOrigin;
    /// Copied from the request, so the result can be remembered (rule 4).
    QMargins frameMargins;
    QMargins hiddenFrame;
    /// That screen's device pixel ratio, remembered with the size so a later
    /// start at another scaling keeps the physical size (WindowMemory.h).
    qreal devicePixelRatio = 1.0;
};

/// The check after a Fit from full screen or maximised (WindowSizer): the
/// window kept the fitted size `fitted`, but its frame is `nowFrame`, not
/// the `fitFrame` the Fit used (an X11 window manager gives back the borders
/// it leaves off a maximised window only after the window is normal), so
/// the window, frame included, may reach past the screen. True to fit once
/// more, unless the window was moved meanwhile, to `now`: a move is the
/// user's. The window manager's own shift for the new frame is at most the
/// left and top border's change, and a pixel of its own.
bool refitForNewFrame(const QRect &fitted, const QMargins &fitFrame, const QRect &now, const QMargins &nowFrame);

/// The window manager gave the window another frame after a Fit, and the
/// window is not fitted again with it (the person resized or moved it
/// first, or another video started and the window keeps its size): with
/// the new borders it may reach past its screen, its title bar a few pixels
/// above the top, where nobody can grab it. Returns `geometry` (the client
/// area now) moved, at its size, so that each edge of the window as seen
/// (visiblePart()) that lay on its screen's available area with `before`,
/// the frame it was placed by, and lies past it with `after`, the one it
/// has now, is back on it. An edge already past the area with `before` was
/// put there by the person: it stays. Where both of two opposite edges go
/// past (the window, frame included, is now larger than the area that
/// way), the top and the left one come back: the title bar stays in reach.
/// `geometry` itself when nothing went past.
QRect placedForNewFrame(const QRect &geometry, const QMargins &before, const QMargins &after,
                        const QMargins &hiddenFrame, const Screens &screens);

/// FitRequest::logicalPixelSteps for a platform (QGuiApplication::
/// platformName()): true for X11 ("xcb"). Qt sets an X11 window's resize
/// increment to one logical pixel in physical ones, qRound(dpr), with a base
/// size of minus that, and window managers (openbox, KWin, Mutter...) honour
/// it.
bool usesLogicalPixelSteps(const QString &platformName);

/// The physical step a client size snaps to: qRound(dpr) with
/// logicalPixelSteps (2 at 150 % and 175 %, 3 at 250 %), else 1. At whole
/// ratios every size is a multiple anyway.
int sizeStepFor(bool logicalPixelSteps, qreal dpr);

/// The smallest size at least `minimum` whose physical size is a multiple of
/// `step` on each side. For the window's minimum size on X11: window managers
/// count resize steps from Qt's base size (minus one step) or, if they take
/// that for unset as openbox does, from the minimum size. With a minimum
/// that is a whole number of steps both count the same, and Fit's sizes
/// (logicalPixelSteps) are made exactly.
QSize steppedMinimum(const QSize &minimum, qreal dpr, int step);

/// The smallest size at least `size` that lies on the same steps as `like`:
/// on each side its physical size leaves the same remainder by `step` as
/// `like`'s does. steppedMinimum() is this for a `like` of 0 x 0. Sides that
/// find none within 64 logical pixels (just below a whole ratio) are left
/// as they are.
QSize alignedSize(const QSize &size, const QSize &like, qreal dpr, int step);

/// Where an X11 window manager's resize steps start, so that they go through
/// the client size `client` (FitRequest::logicalPixelSteps). The window
/// manager makes only sizes a whole number of steps (`step` physical pixels)
/// from the window's base size, or, if it takes the base size for unset as
/// openbox does with Qt's own (minus one step), from its minimum size. Fit's
/// sizes that are an odd number of physical pixels at 150 % or 175 % lie on
/// neither by default, and were cut by a pixel: a bar again. So WindowSizer
/// sets both: the base size to `base`, the smallest positive one on the
/// steps through `client`, and the minimum size to `minimum`, the smallest
/// size at least `wantedMinimum` on them (never above `client`, if `client`
/// is at least `wantedMinimum`).
struct StepOrigin
{
    QSize base;
    QSize minimum;
};
StepOrigin stepOrigin(const QSize &client, const QSize &wantedMinimum, qreal dpr, int step);

/// How much the Fit window may give up to avoid a 1-pixel bar: the side that
/// limits it (height for a video relatively wider than the free area, else
/// width) may end up this many logical pixels short of the available area's
/// edge (fitSearchRange()). The search starts at the edge and takes the first
/// bar-free length, so a wider range costs nothing where a closer size has
/// no bar.
///
/// Common shapes (16:9, 4:3, 3:2, 5:4, 1.85:1, 1.9:1, 2.2:1, 21:9, 2.39:1,
/// 9:16, 4:5, 3:4, 853 x 480, 1024 x 576), at every limiting length from
/// 150 to 2400 px (4800 across): a bar-free size within 2 px at 100 %, 7 at
/// 125-150 %, 10 at 200 %, 14-16 at 250 %, 300 % and 400 %, 22 at 275 %,
/// 29 at 175 %, 31 at 225 % and 35 at 350 % (tested at 125-250 %). So whole
/// ratios up to 400 % need no more than 16, and some fractional ones need
/// more: hence the wider range there. At 450 % and 500 % about 1 in 10,000
/// still has none in range.
///
/// Arbitrary shapes from 1:20 to 20:1: none in range for 0.2 % at 100 %,
/// 0.2-1.1 % at 125-275 %, about 2 % at 350-450 %, and 4-6.5 % at 200 %
/// and above, whole ratios, where only every other physical size or fewer
/// exists. Those get the full size and the thinnest bar mpv allows there (at
/// most 3 physical pixels in all), and FitResult::exact is false.
constexpr int kFitSearchRange = 16;
constexpr int kFitSearchRangeFractional = 48;

/// The search range for a screen's device pixel ratio: kFitSearchRange at a
/// whole ratio (100 %, 200 %, 300 %), kFitSearchRangeFractional at any other
/// (125 %, 150 %, 175 %, 225 %...).
int fitSearchRange(qreal dpr);

// ---------------------------------------------------------------------------
// Physical pixels behind Qt's logical ones
// ---------------------------------------------------------------------------
//
// At a fractional scaling Qt rounds what the system reports in physical
// pixels to the nearest logical pixel (QHighDpi::fromNative): a screen's
// size, its available area's size, and that area's offset from the
// screen's corner, each on its own. A 1600 x 1000 screen at 150 % is
// 1066.67 x 666.67 logical, and Qt says 1067 x 667; a window that size is
// 1601 x 1001 physical, a pixel past the screen on each side. The window's
// own place and size go back the other way, each rounded on its own too
// (QHighDpi::toNativeWindowGeometry()). At a whole scaling nothing is
// rounded: screens and taskbars there are whole logical pixels (a Mac's
// points; Windows at 200 %, whose taskbar is 96 px).

/// The fewest physical pixels that Qt reports as `logical` logical ones at
/// `dpr`: from (logical - 0.5) x dpr up, and none below 0. At a whole
/// ratio, logical x dpr.
int fewestPhysical(int logical, qreal dpr);

/// The most physical pixels that Qt reports as `logical` logical ones at
/// `dpr`: up to just under (logical + 0.5) x dpr. At a whole ratio,
/// logical x dpr.
int mostPhysical(int logical, qreal dpr);

/// The most physical pixels a side of a window's frame can have that Qt
/// reports as `logical` logical ones at `dpr`: up to just under
/// (logical + 0.5) x dpr, at a whole ratio too. Qt rounds each frame margin
/// on its own at any scaling (QHighDpi::fromNativePixels(QMargins)): a
/// 94 px title bar at 300 % is 31 logical pixels, of which mostPhysical()
/// would count 93, and a window whose title bar sits on the free area's
/// edge by Qt's numbers is then a pixel past it. At 100 % and 200 % no
/// pixel more: there the next one already rounds to the next logical one.
int mostFramePhysical(int logical, qreal dpr);

/// How many physical pixels of the window, whose client area is `geometry`
/// and whose frame that shows is `shownFrame` (logical; visibleFrame()),
/// lie past each edge of `screen`'s available area. The client area's
/// physical pixels are Qt's own rounding of `geometry`.
///
/// Where the screen has its physical pixels (hasNativePixels()), the area's
/// edges are those. Else they are as far in as Qt's rounded numbers allow,
/// so a side is 0 only if the window stays inside however Qt rounded them.
/// Of the frame, a side of `shownFramePixels` that is not negative is its
/// physical width as measured; else the most physical pixels Qt reports as
/// that many logical ones count (mostFramePhysical()): unmeasured, the
/// frame may be any of them, and all of it stays on the screen. (Before
/// that rule, the fewest counted, and a title bar Qt had rounded down
/// could sit 1-3 pixels past the top of the free area.)
QMargins physicalOverhang(const QRect &geometry, const QMargins &shownFrame, const Screen &screen,
                          const QMargins &shownFramePixels = QMargins(-1, -1, -1, -1));

/// The width of a side panel `panel` wide (FitRequest::sidePanel) in a
/// client area `clientWidth` wide: all of it in one at least twice as wide,
/// else half of it, rounded down. 0 for no panel.
int sidePanelWidth(int clientWidth, int panel);

/// The window geometry for the Fit button.
///
/// The video area gets the largest size, within the available area of the
/// screen the window is mostly on (minus the visible frame and chrome), for which
/// mpv's picture fills it to the last physical pixel (see fitSearchRange() for
/// the rare exception). One side of the window then reaches across the
/// available area, and the window is centred along the other.
///
/// The window is kept inside that area in physical pixels too
/// (physicalOverhang()): where a physical pixel of it would lie past the
/// area (or might, where the screen's physical pixels or the frame's are
/// unknown and Qt's rounding leaves it open), that side is a logical pixel
/// shorter, or the window a logical pixel further in.
///
/// With a side panel (FitRequest::sidePanel) the video area beside it is
/// what gets the video's shape; the window is that plus the panel, at the
/// width the panel has in a window of that size.
FitResult fitWindowToVideo(const FitRequest &request, const Screens &screens);

} // namespace sizing
