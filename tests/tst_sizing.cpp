// Window-size rules (docs/sizing.md):
//   1. keep-size: the window keeps its size, the picture scales into it;
//   2. the Fit button: the largest window whose video area mpv fills with no bar;
//   3. the window's placement is remembered and clamped back onto the screens;
//   4. after the Fit button, the fitted size is the remembered one.
//
// All numbers are Qt logical pixels unless a name says "framebuffer" or
// "physical". No display, media or libmpv calls are needed.

#include "sizing/WindowMemory.h"
#include "sizing/WindowSizing.h"

#include <QRandomGenerator>
#include <QRegion>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <iterator>

using namespace sizing;

Q_DECLARE_METATYPE(sizing::Screen)

namespace {

// --- Screens used throughout ------------------------------------------------

// 1920x1080 monitor at 100 %, 40 px taskbar along the bottom.
Screen windows1080p()
{
    return {QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), 1.0, true};
}

// 2560x1440 monitor at 150 % scaling: Qt sees 1707x960 logical pixels; the
// taskbar is 48 logical (72 physical) pixels.
Screen windows1440pAt150()
{
    return {QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 1707, 960), QRect(0, 0, 1707, 912), 1.5, true};
}

// MacBook Pro 14" at its default "looks like 1512 x 982": Retina (2x),
// 38 pt menu bar beside the notch, Dock hidden.
Screen macRetina()
{
    return {QStringLiteral("Built-in Retina Display"), QRect(0, 0, 1512, 982), QRect(0, 38, 1512, 944), 2.0, true};
}

// Window frames as Qt reports them (frameGeometry() minus geometry()). On
// Windows 10/11 the 8 px side and bottom borders are invisible resize area
// but for a 1 px line next to the client area: Fit keeps that line, the
// title bar and the client area on screen; the invisible 7 px may reach past.
const QMargins kWindowsFrame(8, 31, 8, 8);   // borders + 31 px title bar
const QMargins kWindowsHidden(7, 0, 7, 7);   // the invisible part of them
const QMargins kMacFrame(0, 28, 0, 0);       // 28 pt title bar, no borders
// Linux window managers (here openbox's): a frame drawn in full.
const QMargins kDrawnFrame(1, 24, 1, 1);

// The invisible part of a frame used here: only Windows 10/11 have one.
QMargins hiddenFor(const QMargins &frame)
{
    return frame == kWindowsFrame ? kWindowsHidden : QMargins();
}

// Where the window happens to be before Fit is pressed: on the first screen.
const QRect kSomewhere(100, 100, 976, 639);

FitResult fit(const Screens &screens, const QSize &video, const QMargins &frame,
              const QRect &current = kSomewhere, const QMargins &chrome = QMargins(),
              const QSize &minimumSize = QSize(),
              FitPlacement placement = FitPlacement::CenterOnScreen, int sourceHeight = 0)
{
    FitRequest r;
    r.video = video;
    r.sourceHeight = sourceHeight;
    r.frameGeometry = current;
    r.frameMargins = frame;
    r.hiddenFrame = hiddenFor(frame);
    r.chrome = chrome;
    r.minimumSize = minimumSize;
    r.placement = placement;
    return fitWindowToVideo(r, screens);
}

// fit() with the frame that shows measured in physical pixels at `dpr`, as
// WindowSizer measures it on Windows (FitRequest::shownFramePixels).
FitResult fitMeasured(const Screens &screens, const QSize &video, const QMargins &frame,
                      const QMargins &shownPixels, qreal dpr, const QRect &current = kSomewhere)
{
    FitRequest r;
    r.video = video;
    r.frameGeometry = current;
    r.frameMargins = frame;
    r.hiddenFrame = hiddenFor(frame);
    r.shownFramePixels = shownPixels;
    r.shownFramePixelRatio = dpr;
    return fitWindowToVideo(r, screens);
}

// Properties every valid Fit result must have. Returns an empty string when
// all hold, else what failed (so random tests can report the case). The
// frame that shows is `shownPixels` physical pixels where they are given,
// else as many as Qt's margins can stand for (physicalOverhang()).
QString fitProblems(const FitResult &r, const Screens &screens, const QSize &video,
                    const QMargins &frame, const QMargins &chrome, int sourceHeight = 0,
                    const QMargins &shownPixels = QMargins(-1, -1, -1, -1))
{
    if (!r.valid)
        return QStringLiteral("not valid");
    const Screen &s = screens.at(r.screenIndex);
    if (!s.available.contains(visiblePart(r.geometry, frame, hiddenFor(frame))))
        return QStringLiteral("the window, frame included, is not inside the available area");
    if (r.geometry != r.frameGeometry.marginsRemoved(frame))
        return QStringLiteral("geometry is not frame minus margins");
    if (r.videoArea != r.geometry.size().shrunkBy(chrome))
        return QStringLiteral("video area is not client minus chrome");
    if (r.framebuffer != framebufferSize(r.videoArea, s.devicePixelRatio))
        return QStringLiteral("framebuffer does not match video area");
    if (r.exact != mpvFillsFramebuffer(video, r.framebuffer, sourceHeight))
        return QStringLiteral("exact flag disagrees with mpv's picture");
    if (r.screenName != s.name || r.frameMargins != frame || r.hiddenFrame != hiddenFor(frame))
        return QStringLiteral("screen name or margins not copied");
    const QMargins over = physicalOverhang(r.geometry, visibleFrame(frame, hiddenFor(frame)), s, shownPixels);
    if (!over.isNull())
        return QStringLiteral("the window reaches %1,%2,%3,%4 physical px past the available area")
            .arg(over.left()).arg(over.top()).arg(over.right()).arg(over.bottom());
    return QString();
}

// Whether `dpr` is a whole scaling (100 %, 200 %, 300 %), where Qt's logical
// pixels are exact.
bool isWholeRatio(qreal dpr)
{
    return qFuzzyCompare(dpr, qreal(qRound(dpr)));
}

// The longest a window from the area's edge may be along a side of `logical`
// pixels at `dpr`, so that it stays inside the fewest physical pixels Qt
// shows as that many (fewestPhysical()): the whole side, or a pixel less
// where Qt rounded the side up.
int usableLength(int logical, qreal dpr)
{
    return qRound(logical * dpr) <= fewestPhysical(logical, dpr) ? logical : logical - 1;
}

// Braced initialisers evaluate left to right, so every compiler draws the
// same random cases.
QSize randomSize(QRandomGenerator &g, int lo, int hi)
{
    return QSize{g.bounded(lo, hi + 1), g.bounded(lo, hi + 1)};
}

const qreal kRatios[] = {1.0, 1.25, 1.5, 1.75, 2.0, 2.25, 2.5, 3.0};

} // namespace

class TestSizing : public QObject
{
    Q_OBJECT
private slots:
    // ---- Rule 1: keep-size ---------------------------------------------------
    void keepSize_data();
    void keepSize();
    void keepSizeTouchesTwoEdges();
    void keepSizeInvalidInput();

    // ---- mpv's picture -------------------------------------------------------
    void framebufferRounding();
    void mpvPicture_data();
    void mpvPicture();
    void mpvModelMatchesRealMpv_data();
    void mpvModelMatchesRealMpv();

    // ---- Screens -------------------------------------------------------------
    void screenTheWindowIsMostlyOn();

    // ---- Rule 2: Fit button --------------------------------------------------
    void fitWindows1080p_data();
    void fitWindows1080p();
    void fitWindows150Percent_data();
    void fitWindows150Percent();
    void fitMacRetina_data();
    void fitMacRetina();
    void fitTwoMonitors();
    void fitWithChrome();
    void fitBesideASidePanel_data();
    void fitBesideASidePanel();
    void fitBesideASidePanelRandom();
    void fitKeepCenter();
    void fitMinimumSizeGivesBars();
    void fitKeepsTheWholeFrameOnScreen();
    void fitNothingToDo();
    void fitTallPixels();
    void fitCommonShapesStayClose();
    void fitCommonShapesBarFreeAtFractionalScaling_data();
    void fitCommonShapesBarFreeAtFractionalScaling();
    void fitRandomCasesAreBarFree();
    void fitIsTheLargestBarFreeSize();
    void fitStaysOnThePhysicalScreen_data();
    void fitStaysOnThePhysicalScreen();
    void fitStaysOnThePhysicalScreenRandom();
    void nativePixelsCheckedAgainstQt_data();
    void nativePixelsCheckedAgainstQt();
    void fitWithNativePixels();
    void fitWithNativePixelsRandom();
    void fitKeepsTheTitleBarOnScreen();
    void fitInLogicalPixelSteps_data();
    void fitInLogicalPixelSteps();
    void fitInLogicalPixelStepsRandom();
    void steppedMinimumSize();
    void stepsMovedToTheFitSize();
    void refitForNewFrameKeepsAMove();
    void placedForNewFrameKeepsTheTitleBarOnScreen();

    // ---- Rules 3 and 4: remembered placement ---------------------------------
    void restoreUnchangedWhenOnScreen();
    void restoreSnappedHalfScreen();
    void restoreKeepsWindowAcrossTwoMonitors();
    void restoreAfterMonitorRemoved();
    void restoreShrinksToSmallerScreen();
    void restoreAfterResolutionLowered();
    void restorePartlyOffScreen();
    void restoreFindsMovedMonitorByName();
    void restoreFollowsItsScreen_data();
    void restoreFollowsItsScreen();
    void restoreFollowsNoScreenOfTwoWithOneName();
    void restoreFirstRunUsesDefault();
    void restoreFirstRunOnASmallScreen();
    void restoreKeepsMaximizedAndMinimum();
    void restoreWithoutScreens();
    void windowLostAfterMonitorChange();
    void windowTooLargeAfterMonitorChange();
    void fitBecomesRememberedSize();
    void settingsRoundTrip();
    void settingsRejectGarbage();

    // Scaling changed between two starts
    void rescaleKeepsPhysicalSize_data();
    void rescaleKeepsPhysicalSize();
    void rescaleLeavesAloneWhenUnknown();
    void restoreAtAnotherScalingKeepsHalfTheScreen();
    void settingsKeepTheScale();
    void settingsKeepTheScreenOrigin();
    void exactPixelsComeBack_data();
    void exactPixelsComeBack();
    void exactPixelsOnlyWhenNothingChanged();
    void nativeMatchesLogicalRounds();
    void settingsKeepTheNativeGeometry();
    void exactPixelsEachCheckAlone();
    void settingsNativeGeometryAllFourOrNone_data();
    void settingsNativeGeometryAllFourOrNone();
    void undoKeepsNativePixelsOnlyWhileTheyFit();
};

// ===========================================================================
// Rule 1: keep-size
// ===========================================================================

void TestSizing::keepSize_data()
{
    QTest::addColumn<QSize>("video");
    QTest::addColumn<QRect>("area");
    QTest::addColumn<QRect>("picture");

    // Owner's example: the window stays, a small video is enlarged to fill it...
    QTest::newRow("640x360 enlarged x1.5") << QSize(640, 360) << QRect(0, 0, 960, 540) << QRect(0, 0, 960, 540);
    // ...and a large one shrinks to it.
    QTest::newRow("4K shrunk x0.25") << QSize(3840, 2160) << QRect(0, 0, 960, 540) << QRect(0, 0, 960, 540);
    QTest::newRow("4:3 in 16:9, bars left/right") << QSize(1440, 1080) << QRect(0, 0, 1600, 900) << QRect(200, 0, 1200, 900);
    QTest::newRow("21:9 in 16:9, bars top/bottom") << QSize(2560, 1080) << QRect(0, 0, 1280, 720) << QRect(0, 90, 1280, 540);
    // 540 * 1080 / 1920 = 303.75 -> 304 wide, centred.
    QTest::newRow("9:16 portrait") << QSize(1080, 1920) << QRect(0, 0, 960, 540) << QRect(328, 0, 304, 540);
    // Scale min(800/1920, 600/1080) -> 800x450, centred in an offset area.
    QTest::newRow("offset area") << QSize(1920, 1080) << QRect(10, 20, 800, 600) << QRect(10, 95, 800, 450);
    // A window snapped to half of a 1080p screen: 958 x 1009 of video area.
    // 958 x 1080 / 1920 = 538.9 -> 539 high, 235 px bars above and below.
    QTest::newRow("half of a 1080p screen") << QSize(1920, 1080) << QRect(0, 0, 958, 1009) << QRect(0, 235, 958, 539);
}

void TestSizing::keepSize()
{
    QFETCH(QSize, video);
    QFETCH(QRect, area);
    QFETCH(QRect, picture);
    QCOMPARE(fittedVideoRect(video, area), picture);
    const double scale = fittedScale(video, area.size());
    QVERIFY(std::abs(video.width() * scale - picture.width()) <= 1.0);
    QVERIFY(std::abs(video.height() * scale - picture.height()) <= 1.0);
}

void TestSizing::keepSizeTouchesTwoEdges()
{
    // Whatever the video and window, the picture stays inside the window,
    // spans it fully in one direction (the "most space" of rule 1), keeps
    // the video's shape and is centred.
    QRandomGenerator g(1);
    for (int i = 0; i < 5000; ++i) {
        const QSize video = randomSize(g, 1, 8000);
        const QRect area{g.bounded(-500, 500), g.bounded(-500, 500), g.bounded(1, 4000), g.bounded(1, 3000)};
        const QRect p = fittedVideoRect(video, area);
        const QString ctx = QStringLiteral("video %1x%2 area %3x%4")
                                .arg(video.width()).arg(video.height()).arg(area.width()).arg(area.height());
        QVERIFY2(area.contains(p), qPrintable(ctx));
        // The limiting side spans the area; the other keeps the video's shape
        // to within a pixel.
        const bool heightLimits = qint64(area.height()) * video.width() <= qint64(area.width()) * video.height();
        if (heightLimits) {
            QVERIFY2(p.top() == area.top() && p.bottom() == area.bottom(), qPrintable(ctx));
            const double exactWidth = double(p.height()) * video.width() / video.height();
            QVERIFY2(std::abs(exactWidth - p.width()) <= 1.0 || p.width() == 1, qPrintable(ctx));
        } else {
            QVERIFY2(p.left() == area.left() && p.right() == area.right(), qPrintable(ctx));
            const double exactHeight = double(p.width()) * video.height() / video.width();
            QVERIFY2(std::abs(exactHeight - p.height()) <= 1.0 || p.height() == 1, qPrintable(ctx));
        }
        // Centred: the two leftover margins differ by at most a pixel.
        QVERIFY2(std::abs((p.left() - area.left()) - (area.right() - p.right())) <= 1, qPrintable(ctx));
        QVERIFY2(std::abs((p.top() - area.top()) - (area.bottom() - p.bottom())) <= 1, qPrintable(ctx));
    }
}

void TestSizing::keepSizeInvalidInput()
{
    QVERIFY(!fittedVideoRect(QSize(), QRect(0, 0, 800, 600)).isValid());   // audio only
    QVERIFY(!fittedVideoRect(QSize(1920, 1080), QRect()).isValid());
    QVERIFY(!fittedVideoRect(QSize(1920, 0), QRect(0, 0, 800, 600)).isValid());
    QCOMPARE(fittedScale(QSize(), QSize(800, 600)), 0.0);
}

// ===========================================================================
// mpv's picture
// ===========================================================================

void TestSizing::framebufferRounding()
{
    QCOMPARE(framebufferSize(QSize(1779, 1001), 1.0), QSize(1779, 1001));
    QCOMPARE(framebufferSize(QSize(1510, 849), 2.0), QSize(3020, 1698));
    // 150 %: 1163 x 1.5 = 1744.5 and 872 x 1.5 = 1308; qRound rounds halves up.
    QCOMPARE(framebufferSize(QSize(1163, 872), 1.5), QSize(1745, 1308));
    QCOMPARE(framebufferSize(QSize(1001, 601), 1.25), QSize(1251, 751));
}

void TestSizing::mpvPicture_data()
{
    QTest::addColumn<QSize>("video");
    QTest::addColumn<QSize>("framebuffer");
    QTest::addColumn<int>("sourceHeight");
    QTest::addColumn<QRect>("picture");

    QTest::newRow("same size") << QSize(1920, 1080) << QSize(1920, 1080) << 0 << QRect(0, 0, 1920, 1080);
    QTest::newRow("letterbox") << QSize(1920, 1080) << QSize(1920, 1200) << 0 << QRect(0, 60, 1920, 1080);
    // 1080 * 1080 / 1920 = 607.5, truncated to 607; (1920 - 607) / 2 = 656.5 -> 656.
    QTest::newRow("portrait pillarbox") << QSize(1080, 1920) << QSize(1920, 1080) << 0 << QRect(656, 0, 607, 1080);
    // Why the Fit search is needed: 1781x1001 is the nearest size to 16:9 at
    // 1001 high, yet mpv shrinks 1920x1080 to 1779 wide (it truncates
    // 1001 / 1080 * 1920 = 1779.6) and leaves a 1 px bar on each side...
    QTest::newRow("1px bars from truncation") << QSize(1920, 1080) << QSize(1781, 1001) << 0 << QRect(1, 0, 1779, 1001);
    // ...while it fills 1779x1001 exactly.
    QTest::newRow("downscale fills") << QSize(1920, 1080) << QSize(1779, 1001) << 0 << QRect(0, 0, 1779, 1001);
    // A smaller 16:9 video is enlarged by the other rule and fills 1781x1001.
    QTest::newRow("upscale fills") << QSize(1280, 720) << QSize(1781, 1001) << 0 << QRect(0, 0, 1781, 1001);
    QTest::newRow("upscale 1px bar at the bottom") << QSize(1280, 720) << QSize(1779, 1001) << 0 << QRect(0, 0, 1779, 1000);
}

void TestSizing::mpvPicture()
{
    QFETCH(QSize, video);
    QFETCH(QSize, framebuffer);
    QFETCH(int, sourceHeight);
    QFETCH(QRect, picture);
    QCOMPARE(mpvPictureRect(video, framebuffer, sourceHeight), picture);
    QCOMPARE(mpvFillsFramebuffer(video, framebuffer, sourceHeight),
             picture == QRect(QPoint(0, 0), framebuffer));
}

void TestSizing::mpvModelMatchesRealMpv_data()
{
    QTest::addColumn<QSize>("video");
    QTest::addColumn<int>("sourceHeight");
    QTest::addColumn<QSize>("window");
    QTest::addColumn<QRect>("picture");

    // Recorded from the real mpv 0.37.0 binary: the "Video display: ... ->
    // (x, y) w x h" line of its -v log, playing clips made with ffmpeg in a
    // window of exactly that size (--geometry). A sample of 1,917 recorded
    // cases, which all match; docs/sizing.md says how they were made. The
    // second column is the stored height mpv compares with: the
    // tall-pixel DVD clip stores 480 lines and shows 540; the cropped clip
    // (mpv --video-crop=1920x800+0+140) stores 1080 and shows 800.
    QTest::newRow("1920x1080 cropped to 800 high in 2542x1059") << QSize(1920, 800) << 1080 << QSize(2542, 1059) << QRect(0, 0, 2541, 1059);
    QTest::newRow("1920x1080 cropped to 800 high in 2541x1059") << QSize(1920, 800) << 1080 << QSize(2541, 1059) << QRect(0, 0, 2541, 1059);
    QTest::newRow("anam_720x480_sar8_9 in 667x500") << QSize(720, 540) << 480 << QSize(667, 500) << QRect(0, 0, 667, 500);
    QTest::newRow("1920x1080 in 1779x1001") << QSize(1920, 1080) << 1080 << QSize(1779, 1001) << QRect(0, 0, 1779, 1001);
    QTest::newRow("1920x1080 in 3020x1698") << QSize(1920, 1080) << 1080 << QSize(3020, 1698) << QRect(0, 0, 3020, 1698);
    QTest::newRow("1920x1080 in 1656x931") << QSize(1920, 1080) << 1080 << QSize(1656, 931) << QRect(0, 0, 1655, 931);
    QTest::newRow("1920x1080 in 2329x1311") << QSize(1920, 1080) << 1080 << QSize(2329, 1311) << QRect(0, 0, 2329, 1310);
    QTest::newRow("1920x1080 in 3021x1274") << QSize(1920, 1080) << 1080 << QSize(3021, 1274) << QRect(378, 0, 2264, 1274);
    QTest::newRow("1280x720 in 3023x1700") << QSize(1280, 720) << 720 << QSize(3023, 1700) << QRect(0, 0, 3023, 1700);
    QTest::newRow("1280x720 in 2331x1311") << QSize(1280, 720) << 720 << QSize(2331, 1311) << QRect(0, 0, 2331, 1311);
    QTest::newRow("1280x720 in 1781x1002") << QSize(1280, 720) << 720 << QSize(1781, 1002) << QRect(0, 0, 1781, 1001);
    QTest::newRow("1280x720 in 852x481") << QSize(1280, 720) << 720 << QSize(852, 481) << QRect(0, 1, 852, 479);
    // mpv computes in float: double precision would give 117 high here.
    QTest::newRow("1280x720 in 208x300 (float precision)") << QSize(1280, 720) << 720 << QSize(208, 300) << QRect(0, 92, 208, 116);
    QTest::newRow("1280x720 in 3021x1697") << QSize(1280, 720) << 720 << QSize(3021, 1697) << QRect(2, 0, 3016, 1697);
    QTest::newRow("2560x1080 in 1903x803") << QSize(2560, 1080) << 1080 << QSize(1903, 803) << QRect(0, 0, 1903, 803);
    QTest::newRow("2560x1080 in 3022x1274") << QSize(2560, 1080) << 1080 << QSize(3022, 1274) << QRect(0, 0, 3022, 1274);
    QTest::newRow("2560x1080 in 2530x1068") << QSize(2560, 1080) << 1080 << QSize(2530, 1068) << QRect(0, 0, 2530, 1067);
    QTest::newRow("2560x1080 in 3022x1275") << QSize(2560, 1080) << 1080 << QSize(3022, 1275) << QRect(0, 0, 3022, 1274);
    QTest::newRow("2560x1080 in 1031x1833") << QSize(2560, 1080) << 1080 << QSize(1031, 1833) << QRect(0, 699, 1031, 434);
    QTest::newRow("1080x1920 in 735x1307") << QSize(1080, 1920) << 1920 << QSize(735, 1307) << QRect(0, 0, 735, 1307);
    QTest::newRow("1080x1920 in 1030x1832") << QSize(1080, 1920) << 1920 << QSize(1030, 1832) << QRect(0, 0, 1030, 1832);
    QTest::newRow("1080x1920 in 1030x1833") << QSize(1080, 1920) << 1920 << QSize(1030, 1833) << QRect(0, 1, 1030, 1831);
    QTest::newRow("1080x1920 in 1031x1832") << QSize(1080, 1920) << 1920 << QSize(1031, 1832) << QRect(0, 0, 1030, 1832);
    QTest::newRow("1080x1920 in 1904x797") << QSize(1080, 1920) << 1920 << QSize(1904, 797) << QRect(728, 0, 448, 797);
    QTest::newRow("640x480 in 1744x1308") << QSize(640, 480) << 480 << QSize(1744, 1308) << QRect(0, 0, 1744, 1308);
    QTest::newRow("640x480 in 2440x1830") << QSize(640, 480) << 480 << QSize(2440, 1830) << QRect(0, 0, 2440, 1830);
    QTest::newRow("640x480 in 721x541") << QSize(640, 480) << 480 << QSize(721, 541) << QRect(0, 0, 721, 540);
    QTest::newRow("640x480 in 1334x1001") << QSize(640, 480) << 480 << QSize(1334, 1001) << QRect(0, 0, 1334, 1000);
    QTest::newRow("640x480 in 3021x1698") << QSize(640, 480) << 480 << QSize(3021, 1698) << QRect(378, 0, 2264, 1698);
    QTest::newRow("3840x400 in 1900x198") << QSize(3840, 400) << 400 << QSize(1900, 198) << QRect(0, 0, 1900, 198);
    QTest::newRow("3840x400 in 1901x199") << QSize(3840, 400) << 400 << QSize(1901, 199) << QRect(0, 0, 1901, 198);
    QTest::newRow("3840x400 in 1901x198") << QSize(3840, 400) << 400 << QSize(1901, 198) << QRect(0, 0, 1900, 198);
    QTest::newRow("3840x400 in 3022x1700") << QSize(3840, 400) << 400 << QSize(3022, 1700) << QRect(0, 693, 3022, 314);
    QTest::newRow("1920x804 in 1903x797") << QSize(1920, 804) << 804 << QSize(1903, 797) << QRect(0, 0, 1903, 797);
    QTest::newRow("1920x804 in 1904x798") << QSize(1920, 804) << 804 << QSize(1904, 798) << QRect(0, 0, 1904, 797);
    QTest::newRow("1920x804 in 1902x796") << QSize(1920, 804) << 804 << QSize(1902, 796) << QRect(1, 0, 1900, 796);
    QTest::newRow("1920x804 in 959x600") << QSize(1920, 804) << 804 << QSize(959, 600) << QRect(0, 99, 959, 401);
    QTest::newRow("anam_720x480_sar8_9 in 2439x1829") << QSize(720, 540) << 480 << QSize(2439, 1829) << QRect(0, 0, 2439, 1829);
    QTest::newRow("anam_720x480_sar8_9 in 719x539") << QSize(720, 540) << 480 << QSize(719, 539) << QRect(0, 0, 719, 539);
    QTest::newRow("anam_720x480_sar8_9 in 1335x1000") << QSize(720, 540) << 480 << QSize(1335, 1000) << QRect(1, 0, 1333, 1000);
    QTest::newRow("anam_720x480_sar8_9 in 719x540") << QSize(720, 540) << 480 << QSize(719, 540) << QRect(0, 0, 719, 539);
    QTest::newRow("anam_720x480_sar8_9 in 1655x931") << QSize(720, 540) << 480 << QSize(1655, 931) << QRect(207, 0, 1241, 931);
    QTest::newRow("anam_720x480_sar32_27 in 3021x1699") << QSize(853, 480) << 480 << QSize(3021, 1699) << QRect(0, 0, 3021, 1699);
    QTest::newRow("anam_720x480_sar32_27 in 2331x1311") << QSize(853, 480) << 480 << QSize(2331, 1311) << QRect(0, 0, 2331, 1311);
    QTest::newRow("anam_720x480_sar32_27 in 1779x1000") << QSize(853, 480) << 480 << QSize(1779, 1000) << QRect(1, 0, 1777, 1000);
    QTest::newRow("anam_720x480_sar32_27 in 1778x1002") << QSize(853, 480) << 480 << QSize(1778, 1002) << QRect(0, 1, 1778, 1000);
    QTest::newRow("anam_720x480_sar32_27 in 2532x1069") << QSize(853, 480) << 480 << QSize(2532, 1069) << QRect(316, 0, 1899, 1069);
}

void TestSizing::mpvModelMatchesRealMpv()
{
    QFETCH(QSize, video);
    QFETCH(int, sourceHeight);
    QFETCH(QSize, window);
    QFETCH(QRect, picture);
    QCOMPARE(mpvPictureRect(video, window, sourceHeight), picture);
}

// ===========================================================================
// Screens
// ===========================================================================

void TestSizing::screenTheWindowIsMostlyOn()
{
    const Screen left{QStringLiteral("L"), QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), 1.0, true};
    const Screen right{QStringLiteral("R"), QRect(1920, 0, 1920, 1080), QRect(1920, 0, 1920, 1040), 1.0, false};
    const Screens two{left, right};

    QCOMPARE(screenIndexFor(QRect(100, 100, 800, 600), two), 0);
    QCOMPARE(screenIndexFor(QRect(2000, 100, 800, 600), two), 1);
    QCOMPARE(screenIndexFor(QRect(1600, 100, 800, 600), two), 1);    // 320 px left, 480 px right
    QCOMPARE(screenIndexFor(QRect(1500, 100, 800, 600), two), 0);    // 420 px left, 380 px right
    QCOMPARE(screenIndexFor(QRect(-5000, 100, 800, 600), two), 0);   // off-screen: nearest
    QCOMPARE(screenIndexFor(QRect(9000, 100, 800, 600), two), 1);
    QCOMPARE(screenIndexFor(QRect(100, 100, 800, 600), Screens()), -1);

    // Equal overlaps: the screen holding the window's centre wins, even when
    // it is not listed first. Right screen sits 200 px lower here.
    const Screen lower{QStringLiteral("R"), QRect(1920, 200, 1920, 1080), QRect(1920, 200, 1920, 1040), 1.0, false};
    // Overlap left: 400 x 600; right: 600 x 400. Centre (2020, 300) is on the right.
    QCOMPARE(screenIndexFor(QRect(1520, 0, 1000, 600), Screens{left, lower}), 1);
}

// ===========================================================================
// Rule 2: Fit button
// ===========================================================================

// Columns: video size; expected video area; expected client geometry.
static void fitColumns()
{
    QTest::addColumn<QSize>("video");
    QTest::addColumn<QSize>("area");
    QTest::addColumn<QRect>("geometry");
}

void TestSizing::fitWindows1080p_data()
{
    fitColumns();
    // Free area for the video: 1920 - 2 = 1918 wide (the 1 px border that
    // shows on each side stays on screen; the invisible 7 px beyond it may
    // reach past the edges) and 1040 - 31 - 1 = 1008 high. 16:9 is narrower
    // than 1918:1008, so the height limits: 1008 / 1080 * 1920 = 1792
    // exactly. Centred: (1920 - 1794) / 2 = 63 for the left border, 64 for
    // the client area.
    QTest::newRow("16:9 1080p video") << QSize(1920, 1080) << QSize(1792, 1008) << QRect(64, 31, 1792, 1008);
    QTest::newRow("16:9 720p video") << QSize(1280, 720) << QSize(1792, 1008) << QRect(64, 31, 1792, 1008);
    QTest::newRow("16:9 tiny 160x90") << QSize(160, 90) << QSize(1792, 1008) << QRect(64, 31, 1792, 1008);
    // 1008 / 1080 * 1440 = 1344 exactly.
    QTest::newRow("4:3 1440x1080") << QSize(1440, 1080) << QSize(1344, 1008) << QRect(288, 31, 1344, 1008);
    // A smaller video is enlarged instead: at 1344 x 1008 mpv draws it
    // 1344 x 1007 (a 1 px bar); at 1345 it fills.
    QTest::newRow("4:3 640x480") << QSize(640, 480) << QSize(1345, 1008) << QRect(287, 31, 1345, 1008);
    // 21:9 is wider than the free area: the width limits. At 1918 x 809 mpv
    // draws 1917 x 809 (a 1 px bar); 1917 x 809 fills.
    QTest::newRow("21:9 2560x1080") << QSize(2560, 1080) << QSize(1917, 809) << QRect(1, 130, 1917, 809);
    // The owner's 1920x804 clip: 1917 wide, so with its 1 px borders the
    // window spans x 0..1918, inside the screen (it was 2 px too wide before).
    QTest::newRow("2.39:1 1920x804") << QSize(1920, 804) << QSize(1917, 803) << QRect(1, 133, 1917, 803);
    // 1008 / 1920 * 1080 = 567.
    QTest::newRow("9:16 portrait") << QSize(1080, 1920) << QSize(567, 1008) << QRect(676, 31, 567, 1008);
    // A phone video arrives with its display size already rotated.
    QTest::newRow("phone video, rotated size") << QSize(720, 1280) << QSize(567, 1008) << QRect(676, 31, 567, 1008);
    // 9.6:1: no bar-free size between 1918 and 1911 wide; 1910 x 199 fills.
    QTest::newRow("very wide 3840x400") << QSize(3840, 400) << QSize(1910, 199) << QRect(5, 435, 1910, 199);
    // 1008 / 2000 * 400 = 201.6 -> 201.
    QTest::newRow("very tall 400x2000") << QSize(400, 2000) << QSize(201, 1008) << QRect(859, 31, 201, 1008);
}

void TestSizing::fitWindows1080p()
{
    QFETCH(QSize, video);
    QFETCH(QSize, area);
    QFETCH(QRect, geometry);
    const Screens screens{windows1080p()};
    const FitResult r = fit(screens, video, kWindowsFrame);
    QCOMPARE(fitProblems(r, screens, video, kWindowsFrame, QMargins()), QString());
    QVERIFY(r.exact);
    QCOMPARE(r.videoArea, area);
    QCOMPARE(r.geometry, geometry);
    QCOMPARE(r.screenIndex, 0);
}

void TestSizing::fitWindows150Percent_data()
{
    fitColumns();
    // Free area: 1707 - 2 = 1705 wide x 912 - 31 - 1 = 880 high, logical
    // (the 1 px borders that show stay on screen). The video area's physical
    // size is logical x 1.5, rounded; mpv must fill that. 880 high -> 1320
    // physical. At 1566 wide (2349 physical) mpv draws 2346 x 1320, a bar;
    // 1565 (2348 physical) fills.
    QTest::newRow("16:9") << QSize(1920, 1080) << QSize(1565, 880) << QRect(71, 31, 1565, 880);
    // 1173 and 1174 both fill (1760 and 1761 physical); 1173 is closer to
    // 4:3 (880 x 4 / 3 = 1173.3).
    QTest::newRow("4:3") << QSize(1440, 1080) << QSize(1173, 880) << QRect(267, 31, 1173, 880);
    // Width-bound; the first bar-free size below 1705 wide is 1701 x 718.
    QTest::newRow("21:9") << QSize(2560, 1080) << QSize(1701, 718) << QRect(3, 112, 1701, 718);
    // At 880 high (1320 physical) mpv draws a 742 x 1320 picture in 743
    // physical; one logical pixel lower, 494 x 879 (741 x 1319) fills.
    QTest::newRow("9:16") << QSize(1080, 1920) << QSize(494, 879) << QRect(606, 31, 494, 879);
}

void TestSizing::fitWindows150Percent()
{
    QFETCH(QSize, video);
    QFETCH(QSize, area);
    QFETCH(QRect, geometry);
    const Screens screens{windows1440pAt150()};
    // The frame that shows, as measured on Windows: the 1 px border lines
    // and a 46 px title bar (Qt's 31).
    const QMargins shownPixels(1, 46, 1, 1);
    const FitResult r = fitMeasured(screens, video, kWindowsFrame, shownPixels, 1.5);
    QCOMPARE(fitProblems(r, screens, video, kWindowsFrame, QMargins(), 0, shownPixels), QString());
    QVERIFY(r.exact);
    QCOMPARE(r.videoArea, area);
    QCOMPARE(r.geometry, geometry);
    // Unmeasured (before the window has shown at its normal size), the
    // lines may be 2 physical pixels and the title bar 47, by Qt's numbers:
    // the window keeps all of that on the screen, and is no larger.
    const FitResult guessed = fit(screens, video, kWindowsFrame);
    QCOMPARE(fitProblems(guessed, screens, video, kWindowsFrame, QMargins()), QString());
    QVERIFY(guessed.geometry.width() <= r.geometry.width() && guessed.geometry.height() <= r.geometry.height());
}

void TestSizing::fitMacRetina_data()
{
    fitColumns();
    // Free area: 1512 x (944 - 28) = 916 points; physical = points x 2, so
    // every physical size is even. 16:9 is wider than 1512:916: width limits.
    // mpv's height for 3024 or 3022 physical is odd (1701, 1699), so the
    // first even fit is 3020x1698 = 1510x849 points.
    QTest::newRow("16:9") << QSize(1920, 1080) << QSize(1510, 849) << QRect(1, 99, 1510, 849);
    QTest::newRow("16:9 4K") << QSize(3840, 2160) << QSize(1511, 850) << QRect(0, 99, 1511, 850);
    QTest::newRow("4:3") << QSize(1440, 1080) << QSize(1220, 915) << QRect(146, 66, 1220, 915);
    QTest::newRow("21:9") << QSize(2560, 1080) << QSize(1511, 637) << QRect(0, 205, 1511, 637);
    QTest::newRow("9:16") << QSize(1080, 1920) << QSize(515, 916) << QRect(498, 66, 515, 916);
}

void TestSizing::fitMacRetina()
{
    QFETCH(QSize, video);
    QFETCH(QSize, area);
    QFETCH(QRect, geometry);
    const Screens screens{macRetina()};
    const FitResult r = fit(screens, video, kMacFrame, QRect(100, 100, 800, 500));
    QCOMPARE(fitProblems(r, screens, video, kMacFrame, QMargins()), QString());
    QVERIFY(r.exact);
    QCOMPARE(r.videoArea, area);
    QCOMPARE(r.geometry, geometry);
    // Never under the menu bar.
    QVERIFY(r.frameGeometry.top() >= 38);
}

void TestSizing::fitTwoMonitors()
{
    // A 1080p laptop screen plus a 1440p monitor at 150 % to its right. Qt 6
    // keeps each screen's origin, so the second starts at x = 1920.
    Screen second = windows1440pAt150();
    second.name = QStringLiteral("\\\\.\\DISPLAY2");
    second.primary = false;
    second.geometry.moveLeft(1920);
    second.available.moveLeft(1920);
    const Screens screens{windows1080p(), second};
    const QSize video(1920, 1080);

    // Mostly on the second monitor: fitted and centred there, at 150 %,
    // with the frame measured there (fitWindows150Percent()).
    const QMargins shownPixels(1, 46, 1, 1);
    FitResult r = fitMeasured(screens, video, kWindowsFrame, shownPixels, 1.5, QRect(2200, 100, 976, 639));
    QCOMPARE(fitProblems(r, screens, video, kWindowsFrame, QMargins(), 0, shownPixels), QString());
    QCOMPARE(r.screenIndex, 1);
    QCOMPARE(r.screenName, QStringLiteral("\\\\.\\DISPLAY2"));
    QCOMPARE(r.videoArea, QSize(1565, 880));
    QCOMPARE(r.framebuffer, QSize(2348, 1320));
    QCOMPARE(r.geometry, QRect(1991, 31, 1565, 880));

    // Straddling, mostly on the first: fitted to the first, at 100 %.
    r = fit(screens, video, kWindowsFrame, QRect(1300, 100, 976, 639));
    QCOMPARE(r.screenIndex, 0);
    QCOMPARE(r.geometry, QRect(64, 31, 1792, 1008));

    // Off every screen (e.g. dragged away): fitted to the nearest one.
    r = fit(screens, video, kWindowsFrame, QRect(6000, 100, 976, 639));
    QCOMPARE(r.screenIndex, 1);
}

void TestSizing::fitWithChrome()
{
    // Menu bar (21 px) above and a docked control bar (48 px) below the
    // video: the video area loses 69 px of height (1008 - 69 = 939); the
    // window keeps them. At 1670 x 939 mpv draws 1669 x 939; 1669 fills.
    const Screens screens{windows1080p()};
    const QMargins chrome(0, 21, 0, 48);
    const FitResult r = fit(screens, QSize(1920, 1080), kWindowsFrame, kSomewhere, chrome);
    QCOMPARE(fitProblems(r, screens, QSize(1920, 1080), kWindowsFrame, chrome), QString());
    QVERIFY(r.exact);
    QCOMPARE(r.videoArea, QSize(1669, 939));
    QCOMPARE(r.geometry, QRect(125, 31, 1669, 1008));
}

// fit() with a side panel `panel` wide beside the video area on the right
// (FitRequest::sidePanel), the window's minimum `minimumSize`.
FitResult fitBeside(const Screens &screens, const QSize &video, const QMargins &frame, int panel,
                    const QSize &minimumSize = QSize(), const QMargins &chrome = QMargins())
{
    FitRequest r;
    r.video = video;
    r.frameGeometry = kSomewhere;
    r.frameMargins = frame;
    r.hiddenFrame = hiddenFor(frame);
    r.chrome = chrome;
    r.minimumSize = minimumSize;
    r.sidePanel = panel;
    return fitWindowToVideo(r, screens);
}

// What a Fit beside a side panel must hold, else why not: fitProblems() with
// the panel, at the width it has in the fitted window, as chrome, and the
// picture beside it with no bar.
QString sidePanelProblems(const FitResult &r, const Screens &screens, const QSize &video, const QMargins &frame,
                          int panel, const QMargins &chrome = QMargins())
{
    if (!r.valid)
        return QStringLiteral("not valid");
    const int shown = sidePanelWidth(r.geometry.width(), panel);
    const QString problems = fitProblems(r, screens, video, frame, chrome + QMargins(0, 0, shown, 0));
    if (!problems.isEmpty())
        return problems + QStringLiteral(" (panel %1 px)").arg(shown);
    if (!r.exact)
        return QStringLiteral("bars beside the panel: video area %1x%2, panel %3")
            .arg(r.videoArea.width()).arg(r.videoArea.height()).arg(shown);
    return QString();
}

void TestSizing::fitBesideASidePanel_data()
{
    QTest::addColumn<Screen>("screen");
    QTest::addColumn<QMargins>("frame");
    QTest::addColumn<QSize>("video");
    QTest::addColumn<int>("panelShown");   // the panel's width in the fitted window
    QTest::addColumn<QSize>("videoArea");  // 0 x 0: not checked
    // On 1080p a 16:9 picture as tall as the free area allows and the
    // panel beside it are wider than the screen: the width limits it.
    QTest::newRow("16:9 on 1080p") << windows1080p() << kWindowsFrame << QSize(1920, 1080) << 300 << QSize(0, 0);
    QTest::newRow("2.39:1 on 1080p") << windows1080p() << kWindowsFrame << QSize(1920, 804) << 300 << QSize(0, 0);
    QTest::newRow("phone video on 1080p") << windows1080p() << kWindowsFrame << QSize(720, 1280) << 300 << QSize(0, 0);
    QTest::newRow("16:9 on a Retina Mac") << macRetina() << kMacFrame << QSize(3840, 2160) << 300 << QSize(0, 0);
    QTest::newRow("16:9 at 150 %") << windows1440pAt150() << kWindowsFrame << QSize(1920, 1080) << 300 << QSize(0, 0);
    // A very wide film on a narrow screen: 1024 x 768, the picture 1024 - 2
    // - 300 = 722 across at most.
    const Screen narrow{QStringLiteral("N"), QRect(0, 0, 1024, 768), QRect(0, 0, 1024, 728), 1.0, true};
    QTest::newRow("4:1 on a narrow screen") << narrow << kWindowsFrame << QSize(4000, 1000) << 300 << QSize(0, 0);
    QTest::newRow("2.39:1 on a narrow screen") << narrow << kDrawnFrame << QSize(1920, 804) << 300 << QSize(0, 0);
    // A tall video on a short screen: 9:16 in 800 x 500 logical (a 1600 x
    // 1000 screen at 200 %) is 266 or so across, narrower than the panel: the
    // panel is half the window, as wide as the picture (or a pixel less).
    const Screen shortScreen{QStringLiteral("S"), QRect(0, 0, 800, 500), QRect(0, 0, 800, 500), 2.0, true};
    QTest::newRow("9:16 on a small screen at 200 %") << shortScreen << kDrawnFrame << QSize(720, 1280) << -1 << QSize(0, 0);
    QTest::newRow("9:16 on a short 100 % screen") << Screen{QStringLiteral("T"), QRect(0, 0, 1280, 480),
                                                             QRect(0, 0, 1280, 450), 1.0, true}
                                                   << kWindowsFrame << QSize(1080, 1920) << -1 << QSize(0, 0);
}

void TestSizing::fitBesideASidePanel()
{
    QFETCH(Screen, screen);
    QFETCH(QMargins, frame);
    QFETCH(QSize, video);
    QFETCH(int, panelShown);
    const int panel = 300;
    const Screens screens{screen};
    const FitResult r = fitBeside(screens, video, frame, panel, QSize(200, 150));
    QCOMPARE(sidePanelProblems(r, screens, video, frame, panel), QString());
    const int shown = sidePanelWidth(r.geometry.width(), panel);
    if (panelShown > 0) {
        QCOMPARE(shown, panelShown);
    } else {
        // Half the window: as wide as the picture, or a pixel narrower.
        QVERIFY2(shown < panel && (shown == r.videoArea.width() || shown == r.videoArea.width() - 1),
                 qPrintable(QStringLiteral("panel %1, picture %2").arg(shown).arg(r.videoArea.width())));
    }
    // As large as the screen allows: the picture alone, with the panel's
    // room taken off the free area, is no larger.
    FitRequest without;
    without.video = video;
    without.frameGeometry = kSomewhere;
    without.frameMargins = frame;
    without.hiddenFrame = hiddenFor(frame);
    without.chrome = QMargins(0, 0, shown, 0);
    without.minimumSize = QSize(200, 150);
    const FitResult plain = fitWindowToVideo(without, screens);
    QCOMPARE(r.videoArea, plain.videoArea);
    QCOMPARE(r.geometry, plain.geometry);

    // No panel: the plain Fit, as before there was one.
    FitRequest none = without;
    none.chrome = QMargins();
    const FitResult closed = fitBeside(screens, video, frame, 0, QSize(200, 150));
    const FitResult before = fitWindowToVideo(none, screens);
    QCOMPARE(closed.geometry, before.geometry);
    QCOMPARE(closed.videoArea, before.videoArea);
    QCOMPARE(closed.exact, before.exact);
}

void TestSizing::fitBesideASidePanelRandom()
{
    // Shapes from 1:4 to 6:1 on screens of all sizes and scalings: the
    // picture beside the panel has no bar, the window stays on the free
    // area, and the panel has the width it has in that window.
    QRandomGenerator g(300);
    const qreal ratios[] = {1.0, 1.25, 1.5, 1.75, 2.0};
    int checked = 0, half = 0, barred = 0;
    for (int i = 0; i < 3000; ++i) {
        const qreal dpr = ratios[g.bounded(5)];
        const QSize logical(g.bounded(700, 2600), g.bounded(420, 1500));
        const Screen screen{QStringLiteral("R"), QRect(QPoint(0, 0), logical),
                            QRect(0, 0, logical.width(), logical.height() - g.bounded(0, 60)), dpr, true};
        const QSize video(g.bounded(200, 4000), g.bounded(200, 4000));
        const double aspect = double(video.width()) / video.height();
        if (aspect < 0.25 || aspect > 6)
            continue;
        const QMargins frame = g.bounded(2) ? kWindowsFrame : kDrawnFrame;
        const Screens screens{screen};
        const FitResult r = fitBeside(screens, video, frame, 300, QSize(200, 150));
        ++checked;
        const QString problems = sidePanelProblems(r, screens, video, frame, 300);
        if (!r.exact && r.valid && problems.startsWith(QLatin1String("bars"))) {
            // A thin bar only where the plain Fit would have one too, with
            // the panel's room taken off the free area: no bar-free size in
            // reach (fitSearchRange()), or the window's minimum height (a
            // very wide film on a narrow screen: the panel leaves it less
            // width, so less height). The panel never adds a bar itself.
            FitRequest plain;
            plain.video = video;
            plain.frameGeometry = kSomewhere;
            plain.frameMargins = frame;
            plain.hiddenFrame = hiddenFor(frame);
            plain.chrome = QMargins(0, 0, sidePanelWidth(r.geometry.width(), 300), 0);
            plain.minimumSize = QSize(200, 150);
            const FitResult p = fitWindowToVideo(plain, screens);
            // Or a picture so narrow that it and a panel as wide are less
            // than the window's minimum width: the panel is half the window.
            plain.chrome = QMargins();
            plain.minimumSize = QSize();
            const bool belowMinimum = 2 * fitWindowToVideo(plain, screens).videoArea.width() < 200;
            QVERIFY2(!p.exact || r.videoArea.height() == 150 || belowMinimum,
                     qPrintable(QStringLiteral("%1x%2 on %3x%4 at %5: a bar the plain Fit doesn't have (%6)")
                                    .arg(video.width()).arg(video.height())
                                    .arg(logical.width()).arg(logical.height()).arg(dpr).arg(problems)));
            ++barred;
            continue;
        }
        QVERIFY2(problems.isEmpty(), qPrintable(QStringLiteral("%1x%2 on %3x%4 at %5: %6")
                                                    .arg(video.width()).arg(video.height())
                                                    .arg(logical.width()).arg(logical.height()).arg(dpr)
                                                    .arg(problems)));
        if (sidePanelWidth(r.geometry.width(), 300) < 300)
            ++half;
    }
    qInfo("%d fits beside the panel, %d with the panel half the window, %d with a thin bar", checked, half, barred);
    QVERIFY(half > 0);
    QVERIFY(barred * 50 <= checked);
}

void TestSizing::fitKeepCenter()
{
    const QSize video(1080, 1920);   // fits as 567 x 1008, full height
    const Screens screens{windows1080p()};
    // Centred on the window's centre, not the screen's: the window as it
    // shows (client area, title bar, 1 px borders) spans x 1207..1593
    // (centre 1400), so the new 569 px starts at 1400 - 284.5 = 1115.5,
    // rounded down, and the client area 1 px further in.
    FitResult r = fit(screens, video, kWindowsFrame, QRect(1200, 200, 400, 300), QMargins(), QSize(),
                      FitPlacement::KeepCenter);
    QCOMPARE(fitProblems(r, screens, video, kWindowsFrame, QMargins()), QString());
    QCOMPARE(r.geometry, QRect(1116, 31, 567, 1008));
    // Near the right edge it is pushed back on screen (1920 - 569 = 1351,
    // client area at 1352).
    r = fit(screens, video, kWindowsFrame, QRect(1800, 200, 400, 300), QMargins(), QSize(),
            FitPlacement::KeepCenter);
    QCOMPARE(r.geometry, QRect(1352, 31, 567, 1008));

    // The mirror image on a screen left of the primary rounds the same way:
    // centre -1000, so -1000 - 284.5 = -1284.5 -> -1285, client at -1284.
    const Screen left{QStringLiteral("L"), QRect(-1920, 0, 1920, 1080), QRect(-1920, 0, 1920, 1040), 1.0, false};
    r = fit(Screens{windows1080p(), left}, video, kWindowsFrame, QRect(-1200, 200, 400, 300), QMargins(), QSize(),
            FitPlacement::KeepCenter);
    QCOMPARE(r.screenIndex, 1);
    QCOMPARE(r.geometry, QRect(-1284, 31, 567, 1008));
}

void TestSizing::fitMinimumSizeGivesBars()
{
    const Screens screens{windows1080p()};
    const QSize minimum(320, 180);

    // 1:8 would need a 126 px wide window; the minimum is 320, so the
    // window is 320 wide, the picture full height with bars at the sides.
    FitResult r = fit(screens, QSize(200, 1600), kWindowsFrame, kSomewhere, QMargins(), minimum);
    QCOMPARE(fitProblems(r, screens, QSize(200, 1600), kWindowsFrame, QMargins()), QString());
    QVERIFY(!r.exact);
    QCOMPARE(r.videoArea, QSize(320, 1008));
    QCOMPARE(r.geometry, QRect(800, 31, 320, 1008));
    QCOMPARE(mpvPictureRect(QSize(200, 1600), r.framebuffer), QRect(97, 0, 126, 1008));

    // 24:1 would be 80 px high: the window is 180 high, the picture full
    // width (1918, inside the 1 px borders) with bars above and below.
    r = fit(screens, QSize(3840, 160), kWindowsFrame, kSomewhere, QMargins(), minimum);
    QCOMPARE(fitProblems(r, screens, QSize(3840, 160), kWindowsFrame, QMargins()), QString());
    QVERIFY(!r.exact);
    QCOMPARE(r.videoArea, QSize(1918, 180));
    QCOMPARE(mpvPictureRect(QSize(3840, 160), r.framebuffer), QRect(0, 50, 1918, 79));
}

void TestSizing::fitKeepsTheWholeFrameOnScreen()
{
    // The window as the user sees it, borders included, never sits past the
    // screen's edge after Fit: on Linux, whose frames are drawn in full, the
    // ultra-wide 1920x804 clip used to give a window 2 px wider than the
    // screen (one border off each side).
    const Screens screens{windows1080p()};
    const QRect avail = screens.first().available;
    struct Frame
    {
        const char *name;
        QMargins frame;
    };
    const Frame frames[] = {{"Windows 10/11", kWindowsFrame}, {"Linux", kDrawnFrame}, {"macOS", kMacFrame}};
    const QSize videos[] = {{1920, 804}, {2560, 1080}, {3840, 2160}, {1080, 1920}, {3840, 400}, {400, 2000}};
    for (const Frame &f : frames) {
        for (const QSize &video : videos) {
            const FitResult r = fit(screens, video, f.frame);
            const QString ctx = QStringLiteral("%1, %2x%3 video -> frame %4,%5 %6x%7")
                                    .arg(QLatin1String(f.name)).arg(video.width()).arg(video.height())
                                    .arg(r.frameGeometry.x()).arg(r.frameGeometry.y())
                                    .arg(r.frameGeometry.width()).arg(r.frameGeometry.height());
            QVERIFY2(fitProblems(r, screens, video, f.frame, QMargins()).isEmpty(), qPrintable(ctx));
            QVERIFY2(r.exact, qPrintable(ctx));
            // All that shows is on screen: the whole frame, or on Windows
            // all but its invisible part.
            const QRect shown = r.frameGeometry.marginsRemoved(hiddenFor(f.frame));
            QVERIFY2(avail.contains(shown), qPrintable(ctx));
            if (hiddenFor(f.frame).isNull())
                QVERIFY2(avail.contains(r.frameGeometry), qPrintable(ctx));
            // And still as large as it can be: one side reaches (nearly)
            // across the free area.
            const int spareW = avail.width() - shown.width();
            const int spareH = avail.height() - shown.height();
            QVERIFY2(spareW >= 0 && spareH >= 0 && std::min(spareW, spareH) <= fitSearchRange(1.0), qPrintable(ctx));
        }
    }
    // The owner's clip with a drawn 1 px frame: 1917 wide inside it, the
    // window 1919 wide from x = 0.
    const FitResult r = fit(screens, QSize(1920, 804), kDrawnFrame);
    QCOMPARE(r.videoArea, QSize(1917, 803));
    QCOMPARE(r.frameGeometry, QRect(0, 106, 1919, 828));
}

void TestSizing::fitNothingToDo()
{
    const Screens screens{windows1080p()};
    // Audio only: no video size, Fit does nothing.
    QVERIFY(!fit(screens, QSize(), kWindowsFrame).valid);
    QVERIFY(!fit(screens, QSize(0, 0), kWindowsFrame).valid);
    // No screens known.
    QVERIFY(!fit(Screens(), QSize(1920, 1080), kWindowsFrame).valid);
    // A screen lower than the window's title bar.
    const Screen tiny{QStringLiteral("tiny"), QRect(0, 0, 40, 30), QRect(0, 0, 40, 30), 1.0, true};
    QVERIFY(!fit(Screens{tiny}, QSize(1920, 1080), kWindowsFrame).valid);
}

void TestSizing::fitTallPixels()
{
    // A 720x480 DVD stored with tall pixels (8:9) is shown as 720x540. mpv
    // decides between its two ways of scaling by comparing with the stored
    // height (480), so at window heights between 480 and 540 the stored
    // height changes which sizes it fills. A small free area puts the
    // window there: 684 x 481 (a frameless window, to keep the numbers plain).
    const Screen smallScreen{QStringLiteral("small"), QRect(0, 0, 684, 481), QRect(0, 0, 684, 481), 1.0, true};
    const Screens screens{smallScreen};
    const QSize video(720, 540);

    // Told the stored height: 642x481, which the real mpv 0.37 fills.
    FitResult r = fit(screens, video, QMargins(), QRect(0, 0, 300, 200), QMargins(), QSize(),
                      FitPlacement::CenterOnScreen, 480);
    QCOMPARE(fitProblems(r, screens, video, QMargins(), QMargins(), 480), QString());
    QVERIFY(r.exact);
    QCOMPARE(r.videoArea, QSize(642, 481));

    // Not told: it assumes 540 and picks 641x481, where the real mpv leaves
    // a 1 px bar at the bottom (picture 641x480).
    r = fit(screens, video, QMargins(), QRect(0, 0, 300, 200));
    QCOMPARE(r.videoArea, QSize(641, 481));
    QCOMPARE(mpvPictureRect(video, r.framebuffer, 480), QRect(0, 0, 641, 480));
}

void TestSizing::fitCommonShapesStayClose()
{
    // The limits stated for fitSearchRange(): for ordinary shapes, a
    // bar-free size within 2 px of the free area's edge at 100 %, within
    // 8 px at 125 % and 150 %, on 2,000 random screens.
    const QSize shapes[] = {{1920, 1080}, {1280, 720}, {1440, 1080}, {640, 480}, {1998, 1080},
                            {2048, 1080}, {2560, 1080}, {1920, 804}, {1080, 1920}, {1080, 1440},
                            {720, 1280}, {3840, 2160}, {853, 480}, {720, 576}};
    const qreal ratios[] = {1.0, 1.25, 1.5};
    QRandomGenerator g(42);
    for (int i = 0; i < 2000; ++i) {
        const qreal dpr = ratios[i % 3];
        const QSize video = shapes[g.bounded(int(std::size(shapes)))];
        const QSize free = randomSize(g, 400, 3000);
        const Screens screens{{QStringLiteral("S"), QRect(QPoint(0, 0), free), QRect(QPoint(0, 0), free), dpr, true}};
        const FitResult r = fit(screens, video, QMargins(), QRect(10, 10, 50, 50));
        const bool heightBound = double(free.width()) / free.height() >= double(video.width()) / video.height();
        const int shortfall = heightBound ? free.height() - r.videoArea.height() : free.width() - r.videoArea.width();
        const QString ctx = QStringLiteral("video %1x%2 free %3x%4 dpr %5 -> %6x%7")
                                .arg(video.width()).arg(video.height()).arg(free.width()).arg(free.height())
                                .arg(dpr).arg(r.videoArea.width()).arg(r.videoArea.height());
        QVERIFY2(r.exact, qPrintable(ctx));
        QVERIFY2(shortfall >= 0 && shortfall <= (dpr == 1.0 ? 2 : 8), qPrintable(ctx));
    }
}

void TestSizing::fitCommonShapesBarFreeAtFractionalScaling_data()
{
    // Free areas (the video area's room on screen) where no bar-free size
    // lay within 16 px, the search range at every scaling before, so the
    // picture got a 1 px bar. Windows makes any window size; these are what
    // a Windows window with its frame would get on a screen that size.
    QTest::addColumn<QSize>("video");
    QTest::addColumn<QSize>("free");
    QTest::addColumn<qreal>("dpr");
    QTest::addColumn<int>("shortfall");
    QTest::newRow("2.39:1 at 175 %, 972 wide") << QSize(1920, 804) << QSize(972, 507) << 1.75 << 17;
    QTest::newRow("21:9 at 175 %, 909 wide") << QSize(2560, 1080) << QSize(909, 483) << 1.75 << 18;
    QTest::newRow("21:9 at 175 %, 1048 wide") << QSize(2048, 858) << QSize(1048, 539) << 1.75 << 17;
    QTest::newRow("9:16 at 225 %, 1816 high") << QSize(1080, 1920) << QSize(1121, 1816) << 2.25 << 17;
}

void TestSizing::fitCommonShapesBarFreeAtFractionalScaling()
{
    // At 125-250 % the Fit button leaves no bar for any common video shape,
    // on any screen: the named cases above, then random screens with a
    // Windows frame and taskbar. The window stays as large as a bar-free
    // one can be: the search takes the first bar-free length from the edge
    // (fitIsTheLargestBarFreeSize proves that on small areas).
    QFETCH(QSize, video);
    QFETCH(QSize, free);
    QFETCH(qreal, dpr);
    QFETCH(int, shortfall);
    {
        // The free area plus the visible frame (1 px borders, 31 px title).
        const QRect available(0, 0, free.width() + 2, free.height() + 32);
        const Screens screens{{QStringLiteral("S"), available, available, dpr, true}};
        const FitResult r = fit(screens, video, kWindowsFrame);
        QCOMPARE(fitProblems(r, screens, video, kWindowsFrame, QMargins()), QString());
        QVERIFY2(r.exact, qPrintable(QStringLiteral("%1x%2: bar").arg(r.videoArea.width()).arg(r.videoArea.height())));
        const bool heightBound = double(free.width()) / free.height() >= double(video.width()) / video.height();
        QCOMPARE(heightBound ? free.height() - r.videoArea.height() : free.width() - r.videoArea.width(), shortfall);
    }

    if (QByteArray(QTest::currentDataTag()) != "2.39:1 at 175 %, 972 wide")
        return;
    const QSize shapes[] = {{1920, 1080}, {1280, 720}, {3840, 2160}, {1440, 1080}, {640, 480}, {1998, 1080},
                            {2048, 1080}, {2560, 1080}, {1920, 804}, {2048, 858}, {1920, 800}, {1920, 872},
                            {1080, 1920}, {1080, 1350}, {1080, 1440}, {853, 480}, {1024, 576}, {720, 576}};
    const qreal ratios[] = {1.25, 1.5, 1.75, 2.0, 2.25, 2.5};
    QRandomGenerator g(175);
    const int cases = 12000;
    int worst[std::size(ratios)] = {};
    for (int i = 0; i < cases; ++i) {
        const int ri = i % int(std::size(ratios));
        const qreal ratio = ratios[ri];
        const QSize v = shapes[g.bounded(int(std::size(shapes)))];
        // Physical monitors from 1280x720 to 7680x4320, as Qt sees them.
        const QSize physical(g.bounded(1280, 7681), g.bounded(720, 4321));
        const QRect geometry(0, 0, qRound(physical.width() / ratio), qRound(physical.height() / ratio));
        const QRect available = geometry.adjusted(0, 0, 0, -g.bounded(0, 64));
        const Screens screens{{QStringLiteral("S"), geometry, available, ratio, true}};
        const FitResult r = fit(screens, v, kWindowsFrame);
        const QString ctx = QStringLiteral("video %1x%2 available %3x%4 at %5 -> %6x%7")
                                .arg(v.width()).arg(v.height()).arg(available.width()).arg(available.height())
                                .arg(ratio).arg(r.videoArea.width()).arg(r.videoArea.height());
        QVERIFY2(fitProblems(r, screens, v, kWindowsFrame, QMargins()).isEmpty(), qPrintable(ctx));
        QVERIFY2(r.exact, qPrintable(ctx + QStringLiteral(": bar")));
        const QSize room = available.size().shrunkBy(visibleFrame(kWindowsFrame, kWindowsHidden));
        const bool heightBound = double(room.width()) / room.height() >= double(v.width()) / v.height();
        const int left = heightBound ? room.height() - r.videoArea.height() : room.width() - r.videoArea.width();
        QVERIFY2(left >= 0 && left <= fitSearchRange(ratio), qPrintable(ctx));
        worst[ri] = std::max(worst[ri], left);
    }
    QString summary;
    for (int ri = 0; ri < int(std::size(ratios)); ++ri)
        summary += QStringLiteral(" %1 %: %2 px").arg(qRound(ratios[ri] * 100)).arg(worst[ri]);
    qInfo("%d random fits bar-free; the most any gave up:%s", cases, qPrintable(summary));
}

void TestSizing::fitRandomCasesAreBarFree()
{
    // Many random screens (scaling 100 % to 300 %), frames, chrome and
    // videos from 1:20 to 20:1. Every result lies on its screen and reaches
    // the available area's edge within fitSearchRange() on its limiting side.
    // Nearly all are bar-free; the rest have a bar under one logical pixel.
    QRandomGenerator g(2026);
    const int cases = 3000;
    int exact = 0;
    for (int i = 0; i < cases; ++i) {
        const qreal dpr = kRatios[g.bounded(int(std::size(kRatios)))];
        const QSize screenSize = randomSize(g, 600, 5120).expandedTo(QSize(800, 600));
        const QRect geometry{g.bounded(-3000, 3000), g.bounded(-1000, 1000), screenSize.width(), screenSize.height()};
        const QMargins taskbars{g.bounded(0, 80), g.bounded(0, 60), g.bounded(0, 80), g.bounded(0, 80)};
        const QRect available = geometry.marginsRemoved(taskbars);
        const Screens screens{{QStringLiteral("S"), geometry, available, dpr, true}};
        const QMargins frame{g.bounded(0, 12), g.bounded(0, 40), g.bounded(0, 12), g.bounded(0, 12)};
        QMargins chrome;
        if (g.bounded(4) == 0)
            chrome = QMargins{0, g.bounded(0, 30), 0, g.bounded(0, 60)};
        const int w = g.bounded(16, 7681);
        const double aspect = std::exp(g.bounded(2.0 * std::log(20.0)) - std::log(20.0));
        const QSize video(w, std::max(1, int(std::lround(w / aspect))));
        const int sourceHeight = g.bounded(5) == 0 ? g.bounded(1, video.height() + 1) : 0;

        const FitResult r = fit(screens, video, frame, geometry.adjusted(100, 100, -100, -100), chrome,
                                QSize(), FitPlacement::CenterOnScreen, sourceHeight);
        const QString ctx = QStringLiteral("case %1: video %2x%3 (stored h %4) avail %5x%6 dpr %7 -> %8x%9")
                                .arg(i).arg(video.width()).arg(video.height()).arg(sourceHeight)
                                .arg(available.width()).arg(available.height()).arg(dpr)
                                .arg(r.videoArea.width()).arg(r.videoArea.height());
        const QString problems = fitProblems(r, screens, video, frame, chrome, sourceHeight);
        QVERIFY2(problems.isEmpty(), qPrintable(ctx + QStringLiteral(": ") + problems));

        // The free area as the engine sees it: the available area less the
        // whole frame (none of it hidden here) and the chrome.
        const QSize maxArea(available.width() - frame.left() - frame.right() - chrome.left() - chrome.right(),
                            available.height() - frame.top() - frame.bottom() - chrome.top() - chrome.bottom());
        const bool heightBound = double(maxArea.width()) / maxArea.height() >= double(video.width()) / video.height();
        const int shortfall = heightBound ? maxArea.height() - r.videoArea.height()
                                          : maxArea.width() - r.videoArea.width();
        // At a fractional scaling, a pixel or two less where Qt rounded the
        // available area up (fitProblems() checks the physical pixels); and
        // the pixels the frame may have beyond its logical margins, as Qt
        // rounds them (mostFramePhysical(): at 250 % and 300 % a side of none
        // may be 1 physical pixel, one of 31 may be 94), a logical pixel for
        // each side that has some, as the window moves by whole ones.
        const auto beyond = [dpr](int a, int b) {
            const auto side = [dpr](int logical) {
                return int(std::ceil(std::max(0, mostFramePhysical(logical, dpr) - qRound(logical * dpr)) / dpr));
            };
            return side(a) + side(b);
        };
        const int physicalSlack = (isWholeRatio(dpr) ? 0 : 2)
            + (heightBound ? beyond(frame.top(), frame.bottom()) : beyond(frame.left(), frame.right()));
        QVERIFY2(shortfall >= 0 && shortfall <= fitSearchRange(dpr) + physicalSlack, qPrintable(ctx));
        if (r.exact) {
            ++exact;
            continue;
        }
        // Not bar-free: the full size, and the thinnest bar there is: at most
        // one logical pixel in all, counted in whole physical pixels.
        QVERIFY2(shortfall <= physicalSlack, qPrintable(ctx));
        const QSize picture = mpvPictureRect(video, r.framebuffer, sourceHeight).size();
        const int bar = (r.framebuffer.width() - picture.width()) + (r.framebuffer.height() - picture.height());
        QVERIFY2(bar >= 1 && bar <= std::ceil(dpr), qPrintable(ctx + QStringLiteral(" bar ") + QString::number(bar)));
    }
    // With shapes as extreme as 1:20 and 20:1 in the mix; for ordinary
    // videos the share is higher (see fitSearchRange()).
    qInfo("%d of %d random fits are bar-free", exact, cases);
    QVERIFY(exact >= cases * 95 / 100);
}

void TestSizing::fitIsTheLargestBarFreeSize()
{
    // Brute force on small free areas: try every logical size that fits and
    // that mpv fills. The Fit rule is: the limiting side as long as possible,
    // then the other side as close to the video's shape as possible (the
    // larger on a tie). A bar-free Fit must be exactly that size; a Fit with
    // a bar is allowed only when no bar-free size lies within
    // fitSearchRange() of the limiting side's maximum.
    QRandomGenerator g(7);
    int exact = 0;
    for (int i = 0; i < 150; ++i) {
        const qreal dpr = kRatios[g.bounded(int(std::size(kRatios)))];
        const QSize maxArea{g.bounded(80, 421), g.bounded(60, 321)};
        const Screens screens{{QStringLiteral("S"), QRect(QPoint(0, 0), maxArea), QRect(QPoint(0, 0), maxArea), dpr, true}};
        const int w = g.bounded(16, 4001);
        const double shape = std::exp(g.bounded(2.0 * std::log(6.0)) - std::log(6.0));
        const QSize video(w, std::max(1, int(std::lround(w / shape))));
        const double aspect = double(video.width()) / video.height();
        // The sizes that stay inside the screen's physical pixels too.
        const QSize usable(usableLength(maxArea.width(), dpr), usableLength(maxArea.height(), dpr));
        const bool heightBound = double(usable.width()) / usable.height() >= aspect;
        const int limitMax = heightBound ? usable.height() : usable.width();

        QSize best;
        int bestLimit = 0;
        double bestDeviation = 0;
        for (int vw = 1; vw <= usable.width(); ++vw) {
            for (int vh = 1; vh <= usable.height(); ++vh) {
                if (!mpvFillsFramebuffer(video, framebufferSize(QSize(vw, vh), dpr)))
                    continue;
                const int limit = heightBound ? vh : vw;
                const int other = heightBound ? vw : vh;
                const double deviation = std::abs(other - (heightBound ? limit * aspect : limit / aspect));
                const int bestOther = heightBound ? best.width() : best.height();
                if (limit > bestLimit || (limit == bestLimit && (deviation < bestDeviation
                                          || (deviation == bestDeviation && other > bestOther)))) {
                    best = QSize(vw, vh);
                    bestLimit = limit;
                    bestDeviation = deviation;
                }
            }
        }
        // A window with no frame at all, as the window system says (a frame
        // Qt merely reports as none may be a physical pixel at 250 %).
        const FitResult r = fitMeasured(screens, video, QMargins(), QMargins(0, 0, 0, 0), dpr, QRect(10, 10, 50, 50));
        const QString ctx = QStringLiteral("case %1: video %2x%3 area %4x%5 dpr %6 got %7x%8, brute force %9x%10")
                                .arg(i).arg(video.width()).arg(video.height())
                                .arg(maxArea.width()).arg(maxArea.height()).arg(dpr)
                                .arg(r.videoArea.width()).arg(r.videoArea.height())
                                .arg(best.width()).arg(best.height());
        QVERIFY2(r.valid, qPrintable(ctx));
        if (bestLimit >= limitMax - fitSearchRange(dpr)) {
            QVERIFY2(r.exact, qPrintable(ctx));
            QCOMPARE(r.videoArea, best);
            ++exact;
        } else {
            QVERIFY2(!r.exact, qPrintable(ctx));
        }
    }
    QVERIFY(exact >= 130);
}

namespace {

// A screen as the system reports it, in physical pixels, as Qt shows it at
// `dpr` (QHighDpi::fromNative in Qt 6): the screen's corner kept, and its
// size, the available area's offset from that corner and that area's size
// each multiplied by 1 / dpr and rounded to the nearest logical pixel.
Screen qtScreen(const QRect &physical, const QRect &physicalAvailable, qreal dpr)
{
    const QPoint origin = physical.topLeft();
    const qreal toLogical = qreal(1) / dpr;
    const QPoint offset = physicalAvailable.topLeft() - origin;
    return {QStringLiteral("S"), QRect(origin, physical.size() * toLogical),
            QRect(origin + QPoint(qRound(offset.x() * toLogical), qRound(offset.y() * toLogical)),
                  physicalAvailable.size() * toLogical),
            dpr, true};
}

// The physical pixels of a window's client area at logical `geometry` on
// `screen`, as Qt asks the window system for them
// (QHighDpi::toNativeWindowGeometry): the corner, from the screen's, and
// the size, each rounded.
QRect physicalClient(const QRect &geometry, const Screen &screen)
{
    const QPoint origin = screen.geometry.topLeft();
    const qreal dpr = screen.devicePixelRatio;
    return QRect(origin + (geometry.topLeft() - origin) * dpr, geometry.size() * dpr);
}

} // namespace

void TestSizing::fitStaysOnThePhysicalScreen_data()
{
    QTest::addColumn<QRect>("physical");
    QTest::addColumn<QRect>("physicalAvailable");
    QTest::addColumn<qreal>("dpr");
    QTest::addColumn<QMargins>("frame");
    // Qt shows 1600 x 1000 at 150 % as 1067 x 667 (1066.67 x 666.67 rounded
    // up): a window that tall was 1001 physical pixels, one past the screen,
    // and Fit's phone video lost its last row there (the window test's
    // small screen, with no window manager).
    QTest::newRow("1600x1000 at 150 %, nothing else on it")
        << QRect(0, 0, 1600, 1000) << QRect(0, 0, 1600, 1000) << 1.5 << QMargins();
    // A 16:10 laptop at 150 %: 1706.67 x 1018.67 rounded up on both sides.
    QTest::newRow("2560x1600 at 150 %, Windows taskbar")
        << QRect(0, 0, 2560, 1600) << QRect(0, 0, 2560, 1528) << 1.5 << kWindowsFrame;
    QTest::newRow("2560x1600 at 150 %, no frame")
        << QRect(0, 0, 2560, 1600) << QRect(0, 0, 2560, 1528) << 1.5 << QMargins();
    // 1645.71 x 980.57: both up.
    QTest::newRow("2880x1800 at 175 %, Windows taskbar")
        << QRect(0, 0, 2880, 1800) << QRect(0, 0, 2880, 1716) << 1.75 << kWindowsFrame;
    QTest::newRow("2880x1800 at 175 %, drawn frame")
        << QRect(0, 0, 2880, 1800) << QRect(0, 0, 2880, 1716) << 1.75 << kDrawnFrame;
    // 1092.8 up, 574.4 down.
    QTest::newRow("1366x768 at 125 %, Windows taskbar")
        << QRect(0, 0, 1366, 768) << QRect(0, 0, 1366, 718) << 1.25 << kWindowsFrame;
    // A top panel (GNOME's 32 px is 21.33 at 150 %), on a second screen
    // right of a 1920 px one.
    QTest::newRow("1600x1000 at 150 %, top panel, second screen")
        << QRect(1920, 0, 1600, 1000) << QRect(1920, 32, 1600, 968) << 1.5 << kDrawnFrame;
    // Exact: nothing changes where nothing is rounded.
    QTest::newRow("1920x1080 at 150 %, Windows taskbar")
        << QRect(0, 0, 1920, 1080) << QRect(0, 0, 1920, 1008) << 1.5 << kWindowsFrame;
    QTest::newRow("1600x1000 at 200 %") << QRect(0, 0, 1600, 1000) << QRect(0, 0, 1600, 1000) << 2.0 << QMargins();
}

void TestSizing::fitStaysOnThePhysicalScreen()
{
    QFETCH(QRect, physical);
    QFETCH(QRect, physicalAvailable);
    QFETCH(qreal, dpr);
    QFETCH(QMargins, frame);
    const Screens screens{qtScreen(physical, physicalAvailable, dpr)};
    const QRect avail = screens.first().available;
    struct Video { QSize size; int sourceHeight; };
    // The window test's clips: 4K, 2.39:1, phone (also turned), DVD with tall
    // pixels (480 lines shown 540 high), tiny 16:9, square cover art.
    const Video videos[] = {{{3840, 2160}, 0}, {{1920, 804}, 0}, {{720, 1280}, 0}, {{720, 540}, 480},
                            {{160, 90}, 0}, {{90, 160}, 0}, {{300, 300}, 0}, {{853, 480}, 480}};
    for (const Video &v : videos) {
        const FitResult r = fit(screens, v.size, frame, avail.adjusted(50, 50, -50, -50), QMargins(), QSize(),
                                FitPlacement::CenterOnScreen, v.sourceHeight);
        const QRect client = physicalClient(r.geometry, screens.first());
        const QString ctx = QStringLiteral("%1x%2 video: window %3,%4 %5x%6, %7,%8 %9x%10 physical")
                                .arg(v.size.width()).arg(v.size.height())
                                .arg(r.geometry.x()).arg(r.geometry.y()).arg(r.geometry.width()).arg(r.geometry.height())
                                .arg(client.x()).arg(client.y()).arg(client.width()).arg(client.height());
        QVERIFY2(fitProblems(r, screens, v.size, frame, QMargins(), v.sourceHeight).isEmpty(), qPrintable(ctx));
        QVERIFY2(r.exact, qPrintable(ctx));
        // The picture's pixels all on the screen's free area, as the system
        // has it, with the frame that shows around them: however many
        // physical pixels it has that Qt rounds to its logical margins (a
        // title bar Qt rounded down included).
        const QMargins shown = visibleFrame(frame, hiddenFor(frame));
        const QMargins shownPhysical(mostFramePhysical(shown.left(), dpr), mostFramePhysical(shown.top(), dpr),
                                     mostFramePhysical(shown.right(), dpr), mostFramePhysical(shown.bottom(), dpr));
        QVERIFY2(physicalAvailable.contains(client.marginsAdded(shownPhysical)), qPrintable(ctx));
        QCOMPARE(r.framebuffer, client.size());
        // Still as large as Fit makes it: one side within the search range of
        // the free area's edge (a pixel more where Qt rounded it up).
        const QRect visible = visiblePart(r.geometry, frame, hiddenFor(frame));
        QVERIFY2(std::min(avail.width() - visible.width(), avail.height() - visible.height())
                     <= fitSearchRange(dpr) + 1,
                 qPrintable(ctx));
    }
}

void TestSizing::fitStaysOnThePhysicalScreenRandom()
{
    // Screens as the system has them, in physical pixels, at fractional
    // scalings, with taskbars on any side and frames drawn in physical
    // pixels, turned into Qt's logical numbers as Qt does. The fitted
    // client area, all of the picture, lies on the free area's physical
    // pixels, and so does all of the frame, though Qt's rounded margins
    // don't tell its last pixel (mostFramePhysical()): a title bar of 94 px
    // at 300 % is Qt's 31, and Fit once took it for 93.
    QRandomGenerator g(1600);
    const qreal ratios[] = {1.25, 1.5, 1.75, 2.25, 2.5, 1.0, 2.0, 3.0, 4.0, 5.0, 3.5};
    for (int i = 0; i < 4000; ++i) {
        const qreal dpr = ratios[g.bounded(int(std::size(ratios)))];
        QSize size = randomSize(g, 900, 4000);
        QRect physical{g.bounded(-3000, 3000), g.bounded(-1000, 1000), size.width(), size.height()};
        QMargins taskbars{g.bounded(0, 2) * g.bounded(0, 120), g.bounded(0, 2) * g.bounded(0, 90),
                          g.bounded(0, 2) * g.bounded(0, 120), g.bounded(0, 2) * g.bounded(0, 120)};
        if (isWholeRatio(dpr)) {
            // At a whole scaling, screens and taskbars are whole logical
            // pixels (macOS's points; Windows at 200 %, its taskbar 96 px).
            const int n = qRound(dpr);
            const auto whole = [n](int v) { return v - (v % n + n) % n; };
            physical = QRect(whole(physical.x()), whole(physical.y()), whole(physical.width()), whole(physical.height()));
            taskbars = QMargins(whole(taskbars.left()), whole(taskbars.top()), whole(taskbars.right()),
                                whole(taskbars.bottom()));
        }
        const QRect physicalAvailable = physical.marginsRemoved(taskbars);
        const Screens screens{qtScreen(physical, physicalAvailable, dpr)};
        const QMargins physicalFrame{g.bounded(0, 10), g.bounded(0, 60), g.bounded(0, 10), g.bounded(0, 10)};
        const QMargins frame(qRound(physicalFrame.left() / dpr), qRound(physicalFrame.top() / dpr),
                             qRound(physicalFrame.right() / dpr), qRound(physicalFrame.bottom() / dpr));
        const int w = g.bounded(16, 7681);
        const double aspect = std::exp(g.bounded(2.0 * std::log(20.0)) - std::log(20.0));
        const QSize video(w, std::max(1, int(std::lround(w / aspect))));
        const FitPlacement placement = g.bounded(2) ? FitPlacement::CenterOnScreen : FitPlacement::KeepCenter;
        const QRect avail = screens.first().available;
        const QRect current(avail.x() + g.bounded(0, avail.width() / 2), avail.y() + g.bounded(0, avail.height() / 2),
                            g.bounded(200, 900), g.bounded(150, 700));
        const FitResult r = fit(screens, video, frame, current, QMargins(), QSize(), placement);
        const QRect client = physicalClient(r.geometry, screens.first());
        const QString ctx = QStringLiteral("case %1: %2 at %3, free %4,%5 %6x%7 physical; window %8,%9 %10x%11 is "
                                           "%12,%13 %14x%15 physical")
                                .arg(i).arg(QStringLiteral("%1x%2").arg(size.width()).arg(size.height())).arg(dpr)
                                .arg(physicalAvailable.x()).arg(physicalAvailable.y())
                                .arg(physicalAvailable.width()).arg(physicalAvailable.height())
                                .arg(r.geometry.x()).arg(r.geometry.y()).arg(r.geometry.width()).arg(r.geometry.height())
                                .arg(client.x()).arg(client.y()).arg(client.width()).arg(client.height());
        QVERIFY2(r.valid, qPrintable(ctx));
        const QString problems = fitProblems(r, screens, video, frame, QMargins());
        QVERIFY2(problems.isEmpty(), qPrintable(ctx + QStringLiteral(": ") + problems));
        QVERIFY2(physicalAvailable.contains(client), qPrintable(ctx));
        QVERIFY2(physicalAvailable.contains(client.marginsAdded(physicalFrame)), qPrintable(ctx));
        QCOMPARE(r.framebuffer, client.size());
    }
}

namespace {

// A screen as the system has it in physical pixels, as Qt 6.10 and 6.11
// report it: the free area's corner left in physical pixels, its size
// scaled (QScreenPrivate::updateGeometry()). Other versions scale its
// offset from the screen's corner (qtScreen()).
Screen qt610Screen(const QRect &physical, const QRect &physicalAvailable, qreal dpr)
{
    Screen s = qtScreen(physical, physicalAvailable, dpr);
    s.available.moveTopLeft(physicalAvailable.topLeft());
    return s;
}

// A Windows 10/11 frame at `dpr`, drawn in physical pixels: side borders
// of round(8 x dpr), of which a 1 px line shows, and a title bar of
// `title` physical pixels (round(31 x dpr) if 0) that shows in full. `frame` and `hidden` are Qt's
// logical margins and WindowSizer's measure of the part that doesn't show
// (the part that shows, rounded up to whole logical pixels).
struct DrawnFrame
{
    QMargins physical;
    QMargins shownPhysical;
    QMargins frame;
    QMargins hidden;
};
DrawnFrame windowsFrameAt(qreal dpr, int title = 0)
{
    const int side = int(std::lround(8 * dpr));
    if (title <= 0)
        title = int(std::lround(31 * dpr));
    DrawnFrame f;
    f.physical = QMargins(side, title, side, side);
    f.shownPhysical = QMargins(1, title, 1, 1);
    const auto logical = [dpr](int px) { return qRound(px / dpr); };
    f.frame = QMargins(logical(side), logical(title), logical(side), logical(side));
    const auto up = [dpr](int px) { return int(std::ceil(px / dpr)); };
    const QMargins shown(std::min(f.frame.left(), up(1)), std::min(f.frame.top(), up(title)),
                         std::min(f.frame.right(), up(1)), std::min(f.frame.bottom(), up(1)));
    f.hidden = f.frame - shown;
    return f;
}

} // namespace

void TestSizing::nativePixelsCheckedAgainstQt_data()
{
    QTest::addColumn<Screen>("qt");
    QTest::addColumn<QRect>("physical");
    QTest::addColumn<QRect>("physicalAvailable");
    QTest::addColumn<bool>("kept");
    QTest::addColumn<QRect>("available");
    const QRect laptop(0, 0, 2560, 1440);
    const QRect taskbarBelow(0, 0, 2560, 1368);
    const QRect taskbarAbove(0, 72, 2560, 1368);
    QTest::newRow("150 %, taskbar below")
        << qtScreen(laptop, taskbarBelow, 1.5) << laptop << taskbarBelow << true << QRect(0, 0, 1707, 912);
    // The same corner either way Qt puts it: 48 logical pixels down, where
    // a window 72 physical pixels down is.
    QTest::newRow("150 %, taskbar above, Qt 6.9")
        << qtScreen(laptop, taskbarAbove, 1.5) << laptop << taskbarAbove << true << QRect(0, 48, 1707, 912);
    QTest::newRow("150 %, taskbar above, Qt 6.10")
        << qt610Screen(laptop, taskbarAbove, 1.5) << laptop << taskbarAbove << true << QRect(0, 48, 1707, 912);
    // A second monitor left of and above the first, its taskbar on the left.
    const QRect second(-3840, -500, 3840, 2160);
    const QRect taskbarLeft(-3720, -500, 3720, 2160);
    QTest::newRow("250 %, second monitor, taskbar left, Qt 6.10")
        << qt610Screen(second, taskbarLeft, 2.5) << second << taskbarLeft << true << QRect(-3792, -500, 1488, 864);
    QTest::newRow("200 %, taskbar above, Qt 6.10")
        << qt610Screen(QRect(0, 0, 3200, 1800), QRect(0, 96, 3200, 1704), 2.0) << QRect(0, 0, 3200, 1800)
        << QRect(0, 96, 3200, 1704) << true << QRect(0, 48, 1600, 852);
    // Numbers that are not Qt's for this screen are not kept.
    const Screen qt = qtScreen(laptop, taskbarBelow, 1.5);
    // Each check on its own.
    QTest::newRow("another corner") << qt << QRect(-1, 0, 2561, 1440) << taskbarBelow << false << qt.available;
    QTest::newRow("a wider screen") << qt << QRect(0, 0, 2562, 1440) << taskbarBelow << false << qt.available;
    QTest::newRow("a taller screen") << qt << QRect(0, 0, 2560, 1443) << taskbarBelow << false << qt.available;
    QTest::newRow("a narrower free area") << qt << laptop << QRect(0, 0, 2557, 1368) << false << qt.available;
    QTest::newRow("a lower free area") << qt << laptop << QRect(0, 0, 2560, 1300) << false << qt.available;
    const QRect offScreen(0, 100, 2560, 1368);
    QTest::newRow("free area off the screen")
        << qtScreen(laptop, offScreen, 1.5) << laptop << offScreen << false << qtScreen(laptop, offScreen, 1.5).available;
    QTest::newRow("free corner neither way") << qt610Screen(laptop, taskbarAbove, 1.5) << laptop
                                             << QRect(0, 60, 2560, 1368) << false << QRect(0, 72, 1707, 912);
    // macOS's numbers are points, Qt's own: never physical pixels.
    QTest::newRow("Mac points") << macRetina() << macRetina().geometry << macRetina().available << false
                                << macRetina().available;
}

void TestSizing::nativePixelsCheckedAgainstQt()
{
    QFETCH(Screen, qt);
    QFETCH(QRect, physical);
    QFETCH(QRect, physicalAvailable);
    QFETCH(bool, kept);
    QFETCH(QRect, available);
    const Screen s = withNativePixels(qt, physical, physicalAvailable);
    QCOMPARE(hasNativePixels(s), kept);
    QCOMPARE(s.available, available);
    QCOMPARE(s.geometry, qt.geometry);
    if (kept) {
        QCOMPARE(s.nativeGeometry, physical);
        QCOMPARE(s.nativeAvailable, physicalAvailable);
    }
}

void TestSizing::fitWithNativePixels()
{
    // A 4K laptop at 250 % with the taskbar (120 physical pixels): Qt's
    // numbers alone leave it open whether the 1 px border line is 1 or 2
    // physical pixels, and the free area a pixel smaller than it is. Known,
    // a 16:9 film fits 1394 x 784, the size before Fit learnt to keep the
    // last physical pixel on the screen, which really fits; guessed, 1389 x 781.
    const qreal dpr = 2.5;
    const QRect physical(0, 0, 3840, 2160), physicalAvailable(0, 0, 3840, 2040);
    const DrawnFrame f = windowsFrameAt(dpr);
    FitRequest r;
    r.video = QSize(1920, 1080);
    r.frameMargins = f.frame;
    r.hiddenFrame = f.hidden;
    r.frameGeometry = QRect(200, 100, 800, 500);
    const Screen guessed = qtScreen(physical, physicalAvailable, dpr);
    QCOMPARE(fitWindowToVideo(r, {guessed}).geometry.size(), QSize(1389, 781));
    const Screen known = withNativePixels(guessed, physical, physicalAvailable);
    QVERIFY(hasNativePixels(known));
    r.shownFramePixels = f.shownPhysical;
    r.shownFramePixelRatio = dpr;
    const FitResult fit = fitWindowToVideo(r, {known});
    QCOMPARE(fit.geometry.size(), QSize(1394, 784));
    QVERIFY(fit.exact);
    const QRect client = physicalClient(fit.geometry, known);
    QVERIFY(physicalAvailable.contains(client.marginsAdded(f.shownPhysical)));
    // Unmeasured, the frame may have as many pixels as Qt's margins stand
    // for, and all of them stay on the screen: here the lines 3 pixels
    // (Qt's 1 at 250 %), which costs a few.
    FitRequest unmeasured = r;
    unmeasured.shownFramePixels = QMargins(-1, -1, -1, -1);
    unmeasured.shownFramePixelRatio = 0;
    const FitResult guessedFrame = fitWindowToVideo(unmeasured, {known});
    QVERIFY(physicalAvailable.contains(physicalClient(guessedFrame.geometry, known)
                                           .marginsAdded(QMargins(3, mostFramePhysical(f.frame.top(), dpr), 3, 3))));
    QVERIFY(guessedFrame.geometry.height() < fit.geometry.height());
    // Measured at another scaling, the frame's pixels don't count.
    r.shownFramePixels = QMargins(1, f.shownPhysical.top(), 1, 1);
    r.shownFramePixelRatio = 1.5;
    QCOMPARE(fitWindowToVideo(r, {known}).geometry, guessedFrame.geometry);
    // Nor do more pixels than the frame's logical margin stands for: the
    // window system's frame and Qt's disagree (Wine: its measure took in 4
    // pixels below Qt's 5 px frame at 100 %, and Fit lost them).
    r.shownFramePixelRatio = dpr;
    FitRequest bottomUnmeasured = r;
    bottomUnmeasured.shownFramePixels = QMargins(1, f.shownPhysical.top(), 1, -1);
    const QRect bottomGuessed = fitWindowToVideo(bottomUnmeasured, {known}).geometry;
    r.shownFramePixels = QMargins(1, f.shownPhysical.top(), 1, mostFramePhysical(1, dpr) + 20);
    QCOMPARE(fitWindowToVideo(r, {known}).geometry, bottomGuessed);
    r.shownFramePixels = QMargins(1, f.shownPhysical.top(), 1, mostFramePhysical(1, dpr) + 1);
    QCOMPARE(fitWindowToVideo(r, {known}).geometry, bottomGuessed);
    r.shownFramePixels = QMargins(1, f.shownPhysical.top(), 1, mostFramePhysical(1, dpr) - 1);
    QVERIFY(fitWindowToVideo(r, {known}).geometry != bottomGuessed);

    // Qt 6.10 with the taskbar above, at 150 %: its free area starts at
    // 72, a window there at 48. Centred on Qt's numbers, the window's
    // bottom was 36 physical pixels past the screen's.
    const QRect above(0, 72, 1920, 1008);
    const Screen qt610 = withNativePixels(qt610Screen(QRect(0, 0, 1920, 1080), above, 1.5), QRect(0, 0, 1920, 1080),
                                          above);
    const DrawnFrame f150 = windowsFrameAt(1.5);
    r.frameMargins = f150.frame;
    r.hiddenFrame = f150.hidden;
    r.shownFramePixels = f150.shownPhysical;
    r.shownFramePixelRatio = 1.5;
    r.frameGeometry = QRect(100, 100, 800, 500);
    const FitResult top = fitWindowToVideo(r, {qt610});
    QVERIFY(top.exact);
    QVERIFY2(above.contains(physicalClient(top.geometry, qt610).marginsAdded(f150.shownPhysical)),
             qPrintable(QStringLiteral("window %1,%2 %3x%4").arg(top.geometry.x()).arg(top.geometry.y())
                            .arg(top.geometry.width()).arg(top.geometry.height())));
}

void TestSizing::fitWithNativePixelsRandom()
{
    // Screens and frames as Windows has them in physical pixels, reported
    // as Qt 6.9 or 6.10 does, with the physical pixels known. Fit then keeps
    // the window, and the frame's pixels that show, inside the free area to
    // the last physical pixel, and trims only where one would really reach
    // past it: its window is the one Fit makes with no physical check at
    // all (a free area too large to reach past), wherever that one fits.
    // Where neither is known it is as before (the fallback test above), and
    // so is a whole scaling with Qt 6.9's numbers.
    QRandomGenerator g(2510);
    const qreal ratios[] = {1.25, 1.5, 1.75, 2.25, 2.5, 3.0, 1.0, 2.0, 4.0, 5.0, 3.5};
    int trimmed = 0, larger = 0, beforeOff = 0;
    for (int i = 0; i < 3000; ++i) {
        const qreal dpr = ratios[g.bounded(int(std::size(ratios)))];
        const bool qt610 = g.bounded(2);
        const QSize size = randomSize(g, 900, 4000);
        const QRect physical{g.bounded(-3000, 3000), g.bounded(-1000, 1000), size.width(), size.height()};
        // A taskbar on one side, or none.
        const int bar = int(std::lround(g.bounded(30, 62) * dpr));
        const int side = g.bounded(5);
        const QMargins taskbar(side == 0 ? bar : 0, side == 1 ? bar : 0, side == 2 ? bar : 0, side == 3 ? bar : 0);
        const QRect physicalAvailable = physical.marginsRemoved(taskbar);
        const Screen qt = qt610 ? qt610Screen(physical, physicalAvailable, dpr)
                                : qtScreen(physical, physicalAvailable, dpr);
        const Screen known = withNativePixels(qt, physical, physicalAvailable);
        // Title bars of any height: Windows' own, or a pixel or two more
        // (a line above it), which Qt may round down, at 300 % too. Border
        // lines of 0-2 pixels, side by side, so each side's measure counts
        // for that side.
        DrawnFrame f = windowsFrameAt(dpr, int(std::lround(31 * dpr)) + g.bounded(3));
        if (g.bounded(3) == 0) {
            f.shownPhysical = QMargins(g.bounded(3), f.shownPhysical.top(), g.bounded(3), g.bounded(3));
            const auto up = [dpr](int px) { return int(std::ceil(px / dpr)); };
            f.hidden = QMargins(f.frame.left() - std::min(f.frame.left(), up(f.shownPhysical.left())), 0,
                                f.frame.right() - std::min(f.frame.right(), up(f.shownPhysical.right())),
                                f.frame.bottom() - std::min(f.frame.bottom(), up(f.shownPhysical.bottom())));
        }
        const int w = g.bounded(16, 7681);
        const double aspect = std::exp(g.bounded(2.0 * std::log(20.0)) - std::log(20.0));
        FitRequest r;
        r.video = QSize(w, std::max(1, int(std::lround(w / aspect))));
        r.frameMargins = f.frame;
        r.hiddenFrame = f.hidden;
        r.placement = g.bounded(2) ? FitPlacement::CenterOnScreen : FitPlacement::KeepCenter;
        const QRect avail = known.available;
        r.frameGeometry = QRect(avail.x() + g.bounded(0, avail.width() / 2), avail.y() + g.bounded(0, avail.height() / 2),
                                g.bounded(200, 900), g.bounded(150, 700));
        const QString ctx = QStringLiteral("case %1: %2x%3 at %4 (Qt %5), free %6,%7 %8x%9 physical, video %10x%11")
                                .arg(i).arg(size.width()).arg(size.height()).arg(dpr).arg(qt610 ? "6.10" : "6.9")
                                .arg(physicalAvailable.x()).arg(physicalAvailable.y())
                                .arg(physicalAvailable.width()).arg(physicalAvailable.height())
                                .arg(r.video.width()).arg(r.video.height());
        QVERIFY2(hasNativePixels(known), qPrintable(ctx));

        // With no physical check: the same logical free area, nothing to
        // reach past.
        Screen unbounded = known;
        unbounded.nativeAvailable = QRect(-100000, -100000, 200000, 200000);
        FitRequest noFrame = r;
        noFrame.shownFramePixels = QMargins(0, 0, 0, 0);
        noFrame.shownFramePixelRatio = dpr;
        const FitResult plain = fitWindowToVideo(noFrame, {unbounded});

        r.shownFramePixels = f.shownPhysical;
        r.shownFramePixelRatio = dpr;
        const FitResult fit = fitWindowToVideo(r, {known});
        QVERIFY2(fit.valid, qPrintable(ctx));
        const QRect shown = physicalClient(fit.geometry, known).marginsAdded(f.shownPhysical);
        const QString at = QStringLiteral(": window %1,%2 %3x%4, shown %5,%6 %7x%8 physical")
                               .arg(fit.geometry.x()).arg(fit.geometry.y()).arg(fit.geometry.width())
                               .arg(fit.geometry.height()).arg(shown.x()).arg(shown.y()).arg(shown.width())
                               .arg(shown.height());
        QVERIFY2(physicalAvailable.contains(shown), qPrintable(ctx + at));
        QVERIFY2(physicalOverhang(fit.geometry, visibleFrame(f.frame, f.hidden), known, f.shownPhysical).isNull(),
                 qPrintable(ctx + at));
        QCOMPARE(fit.framebuffer, framebufferSize(fit.videoArea, dpr));
        const bool plainFits =
            physicalAvailable.contains(physicalClient(plain.geometry, known).marginsAdded(f.shownPhysical));
        if (plainFits)
            QVERIFY2(fit.geometry == plain.geometry, qPrintable(ctx + at));
        else
            ++trimmed;

        // Never smaller than Fit with Qt's numbers alone, where that one is
        // on the screen. It was not with Qt 6.10's free area above or left
        // of the screen's corner.
        const Screen guessedScreen = qt;
        FitRequest guessed = r;
        guessed.shownFramePixels = QMargins(-1, -1, -1, -1);
        guessed.shownFramePixelRatio = 0;
        const FitResult before = fitWindowToVideo(guessed, {guessedScreen});
        const bool beforeFits =
            physicalAvailable.contains(physicalClient(before.geometry, known).marginsAdded(f.shownPhysical));
        if (beforeFits) {
            QVERIFY2(fit.geometry.width() >= before.geometry.width()
                         && fit.geometry.height() >= before.geometry.height(),
                     qPrintable(ctx + at));
            larger += fit.geometry.size() != before.geometry.size();
            // At 100 % and 200 % Qt's numbers are exact, frame included.
            if (!qt610 && isWholeRatio(dpr) && dpr <= 2)
                QVERIFY2(fit.geometry == before.geometry, qPrintable(ctx + at));
        } else {
            ++beforeOff;
        }
    }
    qInfo("%d of 3000 larger than with Qt's numbers alone, %d trimmed where a pixel reached past, %d were "
          "past the free area with Qt's numbers alone",
          larger, trimmed, beforeOff);
    // Each kind happens in these cases.
    QVERIFY(trimmed > 0);
    QVERIFY(larger > 0);
    QVERIFY(beforeOff > 0);
}

void TestSizing::fitKeepsTheTitleBarOnScreen()
{
    // Qt rounds each side of a window's frame to whole logical pixels, at a
    // whole scaling too: a 94 px title bar at 300 % is 31 logical pixels,
    // as is a 93 px one. Fit then took a measured 94 for more than Qt's 31
    // allow (a frame Qt and the window system disagree on, as under Wine),
    // dropped it and counted 93: the window's top line was a pixel past the
    // top of the free area. Unmeasured (before the window has been shown
    // at its normal size, or measured on another monitor), it counted the
    // fewest pixels Qt's margin stands for, 1-3 too few at 125-500 %.
    //
    // Every title bar height from 20 to 45 logical pixels' worth, at each
    // scaling, measured, measured elsewhere and unmeasured, with the
    // taskbar above (also a few pixels thicker), below or on neither side,
    // on a screen whose physical pixels Fit knows and on one where it has
    // Qt's numbers alone: the
    // client area and the frame that shows lie on the free area. Measured,
    // Fit gives up no pixel to the title bar it doesn't really have: its
    // window is the one made with no physical check at all, wherever that
    // one fits, and never smaller than unmeasured.
    const qreal ratios[] = {1.0, 1.25, 1.5, 1.75, 2.0, 2.25, 2.5, 3.0, 3.5, 4.0, 4.5, 5.0};
    const QRect physical(0, 0, 3840, 2160);
    const QSize videos[] = {{1440, 1080}, {1920, 1080}};
    enum Measure { Measured, MeasuredElsewhere, Unmeasured };
    int spillsBefore = 0, cases = 0;
    for (const qreal dpr : ratios) {
        const int bar = int(std::lround(48 * dpr));
        // A taskbar above a few pixels thicker than Windows makes it, too
        // (another bar docked beside it): the free area's top then lies
        // between whole logical pixels. At 500 % a title bar of 156 px is
        // Qt's 31, which stand for up to 157: counted as 157, the window
        // below a 244 px bar would have been a logical pixel lower.
        const QRect taskbars[] = {physical.adjusted(0, 0, 0, -bar), physical.adjusted(0, bar, 0, 0),
                                  physical.adjusted(0, bar + 1, 0, 0), physical.adjusted(0, bar + 4, 0, 0), physical};
        for (int title = int(std::lround(20 * dpr)); title <= int(std::lround(45 * dpr)); ++title) {
            const DrawnFrame f = windowsFrameAt(dpr, title);
            for (const QRect &physicalAvailable : taskbars) {
                const bool qt610 = (title + physicalAvailable.y()) % 2;
                const Screen qt = qt610 ? qt610Screen(physical, physicalAvailable, dpr)
                                        : qtScreen(physical, physicalAvailable, dpr);
                const Screen known = withNativePixels(qt, physical, physicalAvailable);
                QVERIFY(hasNativePixels(known));
                for (const bool native : {true, false}) {
                    // Qt 6.10's free area is off by its corner without the
                    // screen's physical pixels (fitWithNativePixelsRandom).
                    if (!native && qt610 && physicalAvailable.y() > 0)
                        continue;
                    // Nor does Qt's free area alone tell a taskbar a pixel
                    // off a whole logical one at 200 % or 300 %, which it
                    // takes for exact (Windows gives its physical pixels).
                    if (!native && physicalAvailable.y() > bar)
                        continue;
                    const Screen &screen = native ? known : qt;
                    for (const QSize &video : videos) {
                        for (const Measure measure : {Measured, MeasuredElsewhere, Unmeasured}) {
                            FitRequest r;
                            r.video = video;
                            r.frameMargins = f.frame;
                            // Unmeasured, all of Qt's frame counts as shown.
                            r.hiddenFrame = measure == Unmeasured ? QMargins() : f.hidden;
                            r.frameGeometry = QRect(screen.available.topLeft() + QPoint(100, 100), QSize(600, 400));
                            if (measure != Unmeasured) {
                                r.shownFramePixels = f.shownPhysical;
                                r.shownFramePixelRatio = measure == Measured ? dpr : (dpr == 1.0 ? 1.5 : 1.0);
                            }
                            const FitResult fit = fitWindowToVideo(r, {screen});
                            const QString ctx =
                                QStringLiteral("%1 %, title bar %2 px (Qt's %3), free area %4,%5 %6x%7 (Qt %8, %9), "
                                               "video %10x%11, %12: window %13,%14 %15x%16")
                                    .arg(dpr * 100).arg(title).arg(f.frame.top()).arg(physicalAvailable.x())
                                    .arg(physicalAvailable.y()).arg(physicalAvailable.width())
                                    .arg(physicalAvailable.height()).arg(qt610 ? "6.10" : "6.9")
                                    .arg(native ? "physical pixels known" : "Qt's numbers alone")
                                    .arg(video.width()).arg(video.height())
                                    .arg(measure == Measured ? "measured"
                                                             : measure == MeasuredElsewhere ? "measured elsewhere"
                                                                                            : "unmeasured")
                                    .arg(fit.geometry.x()).arg(fit.geometry.y()).arg(fit.geometry.width())
                                    .arg(fit.geometry.height());
                            QVERIFY2(fit.valid, qPrintable(ctx));
                            ++cases;
                            const QRect shown = physicalClient(fit.geometry, screen).marginsAdded(f.shownPhysical);
                            QVERIFY2(physicalAvailable.contains(shown),
                                     qPrintable(ctx + QStringLiteral(", shown %1,%2 %3x%4 physical")
                                                          .arg(shown.x()).arg(shown.y()).arg(shown.width())
                                                          .arg(shown.height())));
                            QCOMPARE(fit.framebuffer, framebufferSize(fit.videoArea, dpr));
                            // The rule before: the fewest pixels, and a
                            // measure over mostPhysical() dropped.
                            const QMargins shownLogical = visibleFrame(r.frameMargins, r.hiddenFrame);
                            if (measure != Measured || f.shownPhysical.top() > mostPhysical(shownLogical.top(), dpr))
                                spillsBefore += fewestPhysical(shownLogical.top(), dpr) < title;
                            if (measure != Measured || !native)
                                continue;
                            FitRequest unchecked = r;
                            unchecked.shownFramePixels = QMargins(0, 0, 0, 0);
                            Screen unbounded = known;
                            unbounded.nativeAvailable = QRect(-100000, -100000, 200000, 200000);
                            const FitResult plain = fitWindowToVideo(unchecked, {unbounded});
                            if (physicalAvailable.contains(
                                    physicalClient(plain.geometry, known).marginsAdded(f.shownPhysical)))
                                QVERIFY2(fit.geometry == plain.geometry, qPrintable(ctx));
                            FitRequest unmeasured = r;
                            unmeasured.shownFramePixels = QMargins(-1, -1, -1, -1);
                            unmeasured.shownFramePixelRatio = 0;
                            const FitResult guessed = fitWindowToVideo(unmeasured, {known});
                            QVERIFY2(fit.geometry.width() >= guessed.geometry.width()
                                         && fit.geometry.height() >= guessed.geometry.height(),
                                     qPrintable(ctx));
                        }
                    }
                }
            }
        }
    }
    qInfo("%d cases; the rule before took the title bar for fewer pixels than it has in %d", cases, spillsBefore);
    QVERIFY(spillsBefore > 0);
}

// ===========================================================================
// Rules 3 and 4: remembered placement
// ===========================================================================

namespace {

WindowPlacement placement(const QRect &geometry, const QString &screen = QString(),
                          const QMargins &frame = kWindowsFrame, bool maximized = false)
{
    WindowPlacement p;
    p.geometry = geometry;
    p.frameMargins = frame;
    p.screenName = screen;
    p.maximized = maximized;
    return p;
}

Screen rightOf1080p(const QString &name = QStringLiteral("\\\\.\\DISPLAY2"))
{
    return {name, QRect(1920, 0, 2560, 1440), QRect(1920, 0, 2560, 1400), 1.0, false};
}

const QSize kDefault(960, 600);

} // namespace

void TestSizing::restoreUnchangedWhenOnScreen()
{
    const RestoredPlacement r = restorePlacement(placement(QRect(100, 100, 960, 600)), {windows1080p()}, kDefault);
    QCOMPARE(r.geometry, QRect(100, 100, 960, 600));
    QVERIFY(!r.adjusted);
    QVERIFY(!r.maximized);
    QCOMPARE(r.screenIndex, 0);
}

void TestSizing::restoreSnappedHalfScreen()
{
    // Snapped to the left half of the work area on Windows: the visible
    // window is (0, 0, 960, 1040), but Qt's frame includes the 7-8 px
    // invisible resize borders, which reach past the screen's left and
    // bottom edges. Only the client area and title bar count: left alone.
    const RestoredPlacement r = restorePlacement(placement(QRect(1, 31, 958, 1008)), {windows1080p()}, kDefault);
    QCOMPARE(r.geometry, QRect(1, 31, 958, 1008));
    QVERIFY(!r.adjusted);
    QCOMPARE(r.screenIndex, 0);
}

void TestSizing::restoreKeepsWindowAcrossTwoMonitors()
{
    // Placed across both monitors on purpose: wholly visible, left alone.
    const Screens screens{windows1080p(), rightOf1080p()};
    const RestoredPlacement r = restorePlacement(placement(QRect(1500, 200, 900, 500)), screens, kDefault);
    QCOMPARE(r.geometry, QRect(1500, 200, 900, 500));
    QVERIFY(!r.adjusted);
}

void TestSizing::restoreAfterMonitorRemoved()
{
    // Saved on the external monitor, which is now unplugged: the window
    // keeps its size and is centred on the remaining screen.
    const WindowPlacement saved = placement(QRect(2400, 200, 960, 600), QStringLiteral("\\\\.\\DISPLAY2"));
    const RestoredPlacement r = restorePlacement(saved, {windows1080p()}, kDefault);
    // Client plus title bar, 960 x 631, centred in 1920 x 1040: (480, 204);
    // the client area starts 31 px lower.
    QCOMPARE(r.geometry, QRect(480, 235, 960, 600));
    QVERIFY(r.adjusted);
    QCOMPARE(r.screenIndex, 0);

    // Saved on a monitor that is gone, whose name matches none of the
    // screens now: the primary screen, even when it is not listed first.
    const WindowPlacement elsewhere = placement(QRect(5000, 200, 960, 600), QStringLiteral("\\\\.\\DISPLAY3"));
    const RestoredPlacement p = restorePlacement(elsewhere, {rightOf1080p(), windows1080p()}, kDefault);
    QCOMPARE(p.screenIndex, 1);
    QCOMPARE(p.geometry, QRect(480, 235, 960, 600));
}

void TestSizing::restoreShrinksToSmallerScreen()
{
    // A 2560x1440 window from a big monitor, which is gone. Below the title
    // bar, the laptop has 1920 x 1009 free: it shrinks to 1009 high, keeping
    // its 16:9 shape (2560 x 1009 / 1440 = 1793.8 -> 1793).
    const WindowPlacement saved = placement(QRect(2000, 0, 2560, 1440), QStringLiteral("\\\\.\\DISPLAY2"));
    RestoredPlacement r = restorePlacement(saved, {windows1080p()}, kDefault);
    QCOMPARE(r.geometry, QRect(63, 31, 1793, 1009));
    QVERIFY(r.adjusted);
    // Never below the window's minimum size, even if the shape changes.
    r = restorePlacement(saved, {windows1080p()}, kDefault, QSize(1900, 1000));
    QCOMPARE(r.geometry, QRect(10, 31, 1900, 1009));
}

void TestSizing::restoreAfterResolutionLowered()
{
    // Same monitor, resolution lowered from 1920x1080 to 1366x768. More than
    // half of the old window is still on it, so it stays near where it was:
    // shrunk to 697 high (16:9 kept: 1600 x 697 / 900 = 1239.1 -> 1239),
    // then moved left just enough to fit.
    const Screen lowRes{QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 1366, 768), QRect(0, 0, 1366, 728), 1.0, true};
    const RestoredPlacement r = restorePlacement(placement(QRect(200, 100, 1600, 900)), {lowRes}, kDefault);
    QCOMPARE(r.geometry, QRect(127, 31, 1239, 697));
    QVERIFY(r.adjusted);
}

void TestSizing::restorePartlyOffScreen()
{
    const Screens screens{windows1080p()};
    // Half over the right edge (52 % still visible): slid back, not centred.
    RestoredPlacement r = restorePlacement(placement(QRect(1500, 300, 800, 500)), screens, kDefault);
    QCOMPARE(r.geometry, QRect(1120, 300, 800, 500));
    // Mostly off the right edge (15 % visible): centred.
    r = restorePlacement(placement(QRect(1800, 300, 800, 500)), screens, kDefault);
    QCOMPARE(r.geometry, QRect(560, 285, 800, 500));
    // Title bar above the top of the screen: moved down so it can be grabbed.
    r = restorePlacement(placement(QRect(300, 10, 800, 500)), screens, kDefault);
    QCOMPARE(r.geometry, QRect(300, 31, 800, 500));
    // Over the taskbar: moved up until the client area clears it.
    r = restorePlacement(placement(QRect(300, 600, 800, 500)), screens, kDefault);
    QCOMPARE(r.geometry, QRect(300, 540, 800, 500));
}

void TestSizing::restoreFindsMovedMonitorByName()
{
    // The second monitor was to the right when saved; now it is arranged to
    // the left. The saved spot overlaps nothing, so the name finds it.
    const Screen movedLeft{QStringLiteral("\\\\.\\DISPLAY2"), QRect(-1920, 0, 1920, 1080), QRect(-1920, 0, 1920, 1040), 1.0, false};
    const Screens screens{windows1080p(), movedLeft};
    const WindowPlacement saved = placement(QRect(2400, 200, 960, 600), QStringLiteral("\\\\.\\DISPLAY2"));
    const RestoredPlacement r = restorePlacement(saved, screens, kDefault);
    QCOMPARE(r.screenIndex, 1);
    QCOMPARE(r.geometry, QRect(-1440, 235, 960, 600));
}

// MacBook (main display, menu bar) with a 27" display to its right, saved
// there. Global coordinates start at the main display's corner.
Screen macExternalAt(const QPoint &origin, bool primary)
{
    const QRect geometry(origin, QSize(2560, 1440));
    return {QStringLiteral("DELL U2720Q"), geometry, geometry.adjusted(0, 25, 0, 0), 1.0, primary};
}

Screen macRetinaAt(const QPoint &origin, bool primary)
{
    Screen s = macRetina();
    s.geometry.moveTopLeft(origin);
    s.available.moveTopLeft(origin + QPoint(0, 38));
    s.primary = primary;
    return s;
}

Screens arrangement(const QString &name)
{
    // Saved on the external display at 1512,0, 188 pt from its left edge.
    if (name == QLatin1String("laptop closed"))
        return {macExternalAt(QPoint(0, 0), true)};
    if (name == QLatin1String("menu bar moved"))
        return {macRetinaAt(QPoint(-1512, 458), false), macExternalAt(QPoint(0, 0), true)};
    if (name == QLatin1String("rearranged"))
        return {macRetinaAt(QPoint(0, 0), true), macExternalAt(QPoint(-524, -1440), false)};
    return {macRetinaAt(QPoint(0, 0), true), macExternalAt(QPoint(1512, 0), false)};
}

void TestSizing::restoreFollowsItsScreen_data()
{
    QTest::addColumn<QString>("screens");
    QTest::addColumn<QRect>("expected");
    // The laptop closed (clamshell): the external display is the only one,
    // so the main one, and its corner is 0,0. Before, the window kept its
    // old coordinates, hung 340 pt off the right edge and was pushed back.
    QTest::newRow("laptop closed") << QStringLiteral("laptop closed") << QRect(188, 200, 1200, 700);
    // The menu bar dragged to the external display: it is the main one now,
    // the laptop's display sits to its left.
    QTest::newRow("menu bar moved") << QStringLiteral("menu bar moved") << QRect(188, 200, 1200, 700);
    // Rearranged: the external display placed above the laptop's.
    QTest::newRow("rearranged") << QStringLiteral("rearranged") << QRect(-336, -1240, 1200, 700);
    // Nothing moved: exactly as saved.
    QTest::newRow("as saved") << QStringLiteral("as saved") << QRect(1700, 200, 1200, 700);
}

void TestSizing::restoreFollowsItsScreen()
{
    QFETCH(QString, screens);
    QFETCH(QRect, expected);
    const Screens now = arrangement(screens);
    WindowPlacement saved = placement(QRect(1700, 200, 1200, 700), QStringLiteral("DELL U2720Q"), kMacFrame);
    saved.scale = 1.0;
    saved.screenOrigin = QPoint(1512, 0);
    saved.hasScreenOrigin = true;
    const RestoredPlacement r = restorePlacement(saved, now, kDefault);
    QCOMPARE(r.geometry, expected);
    QCOMPARE(now[r.screenIndex].name, QStringLiteral("DELL U2720Q"));
    QCOMPARE(r.adjusted, expected != saved.geometry);

    // Saved by an older version, without the corner: as before (the moved
    // display's coordinates are taken as they were).
    saved.hasScreenOrigin = false;
    QCOMPARE(followedScreen(saved, now).geometry, saved.geometry);
}

void TestSizing::restoreFollowsNoScreenOfTwoWithOneName()
{
    // Two displays of one model share a name: which one was meant is
    // unknown, so the window keeps its coordinates.
    Screen left = macExternalAt(QPoint(0, 0), true);
    Screen right = macExternalAt(QPoint(2560, 0), false);
    WindowPlacement saved = placement(QRect(2700, 200, 1200, 700), left.name, kMacFrame);
    saved.screenOrigin = QPoint(5000, 0);
    saved.hasScreenOrigin = true;
    QCOMPARE(followedScreen(saved, {left, right}).geometry, saved.geometry);
    // With one of them, it follows.
    QCOMPARE(followedScreen(saved, {right}).geometry, QRect(260, 200, 1200, 700));
}

void TestSizing::restoreFirstRunUsesDefault()
{
    // Nothing saved: the default size, centred on the primary screen, even
    // when it is not listed first. The frame is not known yet, so a 40 px
    // title bar and 8 px borders are assumed: 976 x 648 centred in
    // 1920 x 1040.
    Screen notPrimary = rightOf1080p();
    Screen primary = windows1080p();
    RestoredPlacement r = restorePlacement(WindowPlacement(), {notPrimary, primary}, kDefault);
    QCOMPARE(r.geometry, QRect(480, 236, 960, 600));
    QCOMPARE(r.screenIndex, 1);
    QVERIFY(r.adjusted);
    QVERIFY(!r.maximized);
    // A default larger than the screen shrinks to it, with room for the
    // borders: 1904 x 952 inside 1920 x 1040.
    r = restorePlacement(WindowPlacement(), {windows1080p()}, QSize(3000, 1500));
    QCOMPARE(r.geometry, QRect(8, 60, 1904, 952));
}

void TestSizing::restoreFirstRunOnASmallScreen()
{
    // The default 960 x 600 doesn't fit a small laptop's free area at a
    // large scaling: shrunk, keeping its shape, with the frame the window
    // system draws then on the screen too, all round. (The client area
    // used to reach the free area's bottom edge, so a Linux window
    // manager's bottom grip, and Windows' 1 px line, hung past it.)
    const Screen smallScreens[] = {
        // 1920 x 1080 at 175 %, Windows taskbar.
        {QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 1097, 617), QRect(0, 0, 1097, 569), 1.75, true},
        // 1366 x 768 at 125 %, Windows taskbar.
        {QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 1093, 614), QRect(0, 0, 1093, 574), 1.25, true},
        // 1600 x 1000 at 200 %, no panel (the window test's small screen).
        {QStringLiteral("screen"), QRect(0, 0, 800, 500), QRect(0, 0, 800, 500), 2.0, true},
    };
    const struct { const char *name; QMargins frame, hidden; } frames[] = {
        {"Windows", kWindowsFrame, kWindowsHidden}, {"openbox", QMargins(1, 12, 1, 3), QMargins()},
        {"Linux, wide borders", QMargins(4, 30, 4, 6), QMargins()}, {"macOS", kMacFrame, QMargins()}};
    for (const Screen &screen : smallScreens) {
        const RestoredPlacement r = restorePlacement(WindowPlacement(), {screen}, kDefault, QSize(480, 270));
        const QString ctx = QStringLiteral("%1x%2 free: %3,%4 %5x%6").arg(screen.available.width())
                                .arg(screen.available.height()).arg(r.geometry.x()).arg(r.geometry.y())
                                .arg(r.geometry.width()).arg(r.geometry.height());
        QVERIFY2(r.geometry.width() < kDefault.width(), qPrintable(ctx));
        QVERIFY2(std::abs(double(r.geometry.width()) / r.geometry.height() - 1.6) < 0.01, qPrintable(ctx));
        for (const auto &f : frames)
            QVERIFY2(screen.available.contains(visiblePart(r.geometry, f.frame, f.hidden)),
                     qPrintable(ctx + QStringLiteral(", ") + QLatin1String(f.name)));
        // As large as the room it keeps allows.
        QCOMPARE(r.geometry.height(), screen.available.height() - kAssumedTitleBarHeight - kAssumedBorder);
    }
}

void TestSizing::restoreKeepsMaximizedAndMinimum()
{
    const Screens screens{windows1080p()};
    // Maximised: the normal geometry comes back, with the flag to maximise.
    RestoredPlacement r = restorePlacement(placement(QRect(100, 100, 960, 600), QString(), kWindowsFrame, true),
                                           screens, kDefault);
    QCOMPARE(r.geometry, QRect(100, 100, 960, 600));
    QVERIFY(r.maximized);
    // Smaller than the window's minimum size: grown to it, top-left kept.
    r = restorePlacement(placement(QRect(100, 100, 300, 200)), screens, kDefault, QSize(480, 320));
    QCOMPARE(r.geometry, QRect(100, 100, 480, 320));
    QVERIFY(r.adjusted);
}

void TestSizing::windowLostAfterMonitorChange()
{
    // The player runs on a laptop (1920x1080, taskbar below) with a monitor
    // on its right, which is unplugged: only the laptop is left.
    const Screens both{windows1080p(), rightOf1080p()};
    const Screens laptop{windows1080p()};
    const int title = kWindowsFrame.top();

    // On the laptop: not lost, with or without the monitor.
    QVERIFY(!isWindowLost(QRect(100, 100, 960, 631), title, both));
    QVERIFY(!isWindowLost(QRect(100, 100, 960, 631), title, laptop));
    // Wholly on the monitor that is gone: lost.
    QVERIFY(!isWindowLost(QRect(2400, 200, 960, 631), title, both));
    QVERIFY(isWindowLost(QRect(2400, 200, 960, 631), title, laptop));
    // Across both, mostly on the laptop: still there and grabbable.
    QVERIFY(!isWindowLost(QRect(1300, 200, 960, 631), title, laptop));
    // Across both, mostly on the monitor that is gone: lost.
    QVERIFY(isWindowLost(QRect(1700, 200, 960, 631), title, laptop));

    // Left hanging off a screen edge on purpose, title bar in reach: not lost.
    QVERIFY(!isWindowLost(QRect(-300, 200, 960, 631), title, laptop));
    // Over half on the laptop, but the title bar above its top edge (and
    // so out of reach): lost.
    QVERIFY(isWindowLost(QRect(100, -40, 960, 631), title, laptop));
    // The right-hand monitor set 400 px lower: a window mostly on it, its
    // title bar in the gap above it but for 70 px on the laptop, too little
    // to grab. 120 px is enough.
    Screen lower = rightOf1080p();
    lower.geometry.moveTop(400);
    lower.available.moveTop(400);
    const Screens offset{windows1080p(), lower};
    QVERIFY(isWindowLost(QRect(1850, 200, 960, 631), title, offset));
    QVERIFY(!isWindowLost(QRect(1800, 200, 960, 631), title, offset));
    // Under the taskbar but for 20 px: lost (under half visible).
    QVERIFY(isWindowLost(QRect(300, 1020, 960, 631), title, laptop));

    // No frame (a bare X display): the top pixel row counts as the title bar.
    QVERIFY(!isWindowLost(QRect(0, 0, 800, 500), 0, laptop));
    QVERIFY(isWindowLost(QRect(0, -1, 800, 500), 0, laptop));
    // Nothing to check against.
    QVERIFY(!isWindowLost(QRect(5000, 5000, 800, 500), title, Screens()));
}

void TestSizing::windowTooLargeAfterMonitorChange()
{
    // A 2560x1440 monitor beside a 1080p laptop; a big window on it, client
    // area and title bar 2160x1180 (what start-up keeps on screen).
    const Screens both{windows1080p(), rightOf1080p()};
    const QRect big(2000, 100, 2160, 1180);
    QVERIFY(!isWindowTooLarge(big, both));

    // That monitor set to 1920x1080 (or swapped for a smaller one): the
    // window, still mostly on it and not lost, no longer fits it.
    Screen smaller = rightOf1080p();
    smaller.geometry.setSize(QSize(1920, 1080));
    smaller.available.setSize(QSize(1920, 1040));
    const Screens shrunk{windows1080p(), smaller};
    QVERIFY(!isWindowLost(big, kWindowsFrame.top(), shrunk));
    QVERIFY(isWindowTooLarge(big, shrunk));
    // Taller than it only, or wider only: too large all the same.
    QVERIFY(isWindowTooLarge(QRect(2000, 0, 1000, 1100), shrunk));
    QVERIFY(isWindowTooLarge(QRect(1950, 100, 1940, 700), shrunk));
    // Smaller than the screen, left hanging off its edge: the user's.
    QVERIFY(!isWindowTooLarge(QRect(3200, 100, 1000, 700), shrunk));
    // Fitting it exactly: not too large. Also when it hangs off an edge,
    // just as wide (off the top) or just as tall (off the right) as the
    // screen's available area.
    QVERIFY(!isWindowTooLarge(smaller.available, shrunk));
    QVERIFY(!isWindowTooLarge(QRect(1920, -50, 1920, 600), shrunk));
    QVERIFY(!isWindowTooLarge(QRect(3500, 0, 800, 1040), shrunk));
    // The taskbar counts: taller than the area above it, though not than
    // the whole screen, is too large.
    QVERIFY(isWindowTooLarge(QRect(2000, 20, 1000, 1060), shrunk));

    // Measured against the screen holding most of the window, not the
    // primary one: on the larger second monitor, wider and taller than the
    // laptop allows but within its own area, hanging off its right edge.
    QVERIFY(!isWindowTooLarge(QRect(3000, 100, 2200, 1200), both));

    // Stretched across both monitors, wholly on them, wider than either:
    // the user's.
    const QRect across(500, 100, 3000, 900);
    QVERIFY(!isWindowTooLarge(across, both));
    // One of the two unplugged: what is left of it can't hold it.
    QVERIFY(isWindowTooLarge(across, Screens{windows1080p()}));

    // A 1440p monitor's scaling raised from 100 % to 150 % in Windows'
    // display settings: Windows keeps the window's logical size, while the
    // screen's shrinks to 1707x960 logical (912 above the taskbar).
    const Screen at100{QStringLiteral("\\\\.\\DISPLAY1"), QRect(0, 0, 2560, 1440), QRect(0, 0, 2560, 1392), 1.0, true};
    const QRect window(100, 100, 1800, 1000);
    QVERIFY(!isWindowTooLarge(window, Screens{at100}));
    QVERIFY(!isWindowLost(window, kWindowsFrame.top(), Screens{windows1440pAt150()}));
    QVERIFY(isWindowTooLarge(window, Screens{windows1440pAt150()}));

    // Nothing to check against.
    QVERIFY(!isWindowTooLarge(big, Screens()));
    QVERIFY(!isWindowTooLarge(QRect(), both));
}

void TestSizing::restoreWithoutScreens()
{
    const RestoredPlacement r = restorePlacement(placement(QRect(100, 100, 960, 600)), Screens(), kDefault);
    QCOMPARE(r.geometry, QRect(100, 100, 960, 600));
    QCOMPARE(r.screenIndex, -1);
}

void TestSizing::fitBecomesRememberedSize()
{
    // Rule 4, end to end: press Fit, remember, quit, start again on the same
    // screens: the window comes back exactly as fitted.
    const Screens screens{windows1080p(), rightOf1080p()};
    const FitResult fitted = fit(screens, QSize(1920, 1080), kWindowsFrame, QRect(2200, 300, 976, 639));
    QVERIFY(fitted.valid);
    const WindowPlacement remembered = placementAfterFit(fitted);
    QCOMPARE(remembered.geometry, fitted.geometry);
    QCOMPARE(remembered.frameMargins, kWindowsFrame);
    QCOMPARE(remembered.screenName, QStringLiteral("\\\\.\\DISPLAY2"));
    QVERIFY(!remembered.maximized);
    QCOMPARE(remembered.frameGeometry(), fitted.frameGeometry);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString file = dir.filePath(QStringLiteral("settings.ini"));
    {
        QSettings settings(file, QSettings::IniFormat);
        savePlacement(settings, remembered);
    }
    QSettings settings(file, QSettings::IniFormat);
    const RestoredPlacement r = restorePlacement(loadPlacement(settings), screens, kDefault);
    QCOMPARE(r.geometry, fitted.geometry);
    QVERIFY(!r.adjusted);
    QCOMPARE(r.screenIndex, 1);

    // Fit on an audio file changes nothing, so nothing new is remembered.
    QVERIFY(!placementAfterFit(fit(screens, QSize(), kWindowsFrame)).isValid());
}

void TestSizing::settingsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString file = dir.filePath(QStringLiteral("settings.ini"));
    const WindowPlacement saved = placement(QRect(-1500, -20, 1234, 567), QStringLiteral("DELL U2720Q"),
                                            QMargins(1, 30, 2, 3), true);
    {
        QSettings settings(file, QSettings::IniFormat);
        QVERIFY(!loadPlacement(settings).isValid());   // nothing saved yet
        savePlacement(settings, saved);
    }
    QSettings settings(file, QSettings::IniFormat);
    const WindowPlacement loaded = loadPlacement(settings);
    QVERIFY(loaded.isValid());
    QCOMPARE(loaded.geometry, saved.geometry);
    QCOMPARE(loaded.frameMargins, saved.frameMargins);
    QCOMPARE(loaded.screenName, saved.screenName);
    QCOMPARE(loaded.maximized, true);

    // Windows screen names hold backslashes, which INI files escape.
    {
        QSettings settings2(file, QSettings::IniFormat);
        savePlacement(settings2, placement(QRect(10, 20, 800, 450), QStringLiteral("\\\\.\\DISPLAY2")));
    }
    QSettings reread(file, QSettings::IniFormat);
    QCOMPARE(loadPlacement(reread).screenName, QStringLiteral("\\\\.\\DISPLAY2"));
    QCOMPARE(loadPlacement(reread).maximized, false);
}

void TestSizing::settingsRejectGarbage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings settings(dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    savePlacement(settings, placement(QRect(10, 20, 800, 450)));
    QVERIFY(loadPlacement(settings).isValid());

    settings.setValue(QStringLiteral("window/width"), QStringLiteral("wide"));
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/width"), 0);
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/width"), 5000000);
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/width"), 800);
    settings.remove(QStringLiteral("window/y"));
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/y"), 20);
    QCOMPARE(loadPlacement(settings).geometry, QRect(10, 20, 800, 450));
    settings.setValue(QStringLiteral("window/x"), 2000000);
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/x"), 10);
    settings.setValue(QStringLiteral("window/height"), 200000);
    QVERIFY(!loadPlacement(settings).isValid());
    settings.setValue(QStringLiteral("window/height"), 450);
    QVERIFY(loadPlacement(settings).isValid());

    // Only "true" maximises: anything else counts as not maximised.
    settings.setValue(QStringLiteral("window/maximized"), QStringLiteral("garbage"));
    QCOMPARE(loadPlacement(settings).maximized, false);
    settings.setValue(QStringLiteral("window/maximized"), 1);
    QCOMPARE(loadPlacement(settings).maximized, false);
    settings.setValue(QStringLiteral("window/maximized"), true);
    QCOMPARE(loadPlacement(settings).maximized, true);

    // Unreadable frame margins are only a hint: treated as none.
    settings.setValue(QStringLiteral("window/frameTop"), -7);
    const WindowPlacement p = loadPlacement(settings);
    QVERIFY(p.isValid());
    QCOMPARE(p.frameMargins, QMargins());
}

// ---------------------------------------------------------------------------
// Linux (X11) at 150 % and 175 %: the window manager makes only sizes of
// whole logical-pixel steps (FitRequest::logicalPixelSteps)
// ---------------------------------------------------------------------------

namespace {

// 1920x1080 at 150 % and 175 % as Qt sees it under X11 (QT_SCALE_FACTOR),
// openbox's frame in logical pixels: 1 px borders, 20 px title bar.
Screen x11At(qreal dpr)
{
    const QRect g(0, 0, qRound(1920 / dpr), qRound(1080 / dpr));
    return {QStringLiteral("screen"), g, g, dpr, true};
}

FitResult fitInSteps(const Screens &screens, const QSize &video, const QMargins &frame, bool steps)
{
    FitRequest r;
    r.video = video;
    r.frameGeometry = QRect(100, 100, 500, 400);
    r.frameMargins = frame;
    r.minimumSize = QSize(200, 152);
    r.logicalPixelSteps = steps;
    return fitWindowToVideo(r, screens);
}

} // namespace

void TestSizing::fitInLogicalPixelSteps_data()
{
    QTest::addColumn<qreal>("dpr");
    QTest::addColumn<QSize>("video");
    QTest::addColumn<QMargins>("frame");
    // Measured on Xvfb with openbox before the fix: the window manager cut
    // each of these Fit sizes by a physical pixel, and a bar showed.
    QTest::newRow("150 %, 2.39:1") << qreal(1.5) << QSize(1920, 804) << QMargins(1, 13, 1, 3);
    QTest::newRow("150 %, 9:16") << qreal(1.5) << QSize(720, 1280) << QMargins(1, 13, 1, 3);
    QTest::newRow("150 %, 16:9") << qreal(1.5) << QSize(3840, 2160) << QMargins(1, 13, 1, 3);
    QTest::newRow("150 %, DVD tall pixels") << qreal(1.5) << QSize(720, 540) << QMargins(1, 13, 1, 3);
    QTest::newRow("175 %, 9:16") << qreal(1.75) << QSize(720, 1280) << QMargins(1, 11, 1, 3);
    QTest::newRow("175 %, DVD tall pixels") << qreal(1.75) << QSize(720, 540) << QMargins(1, 11, 1, 3);
}

void TestSizing::fitInLogicalPixelSteps()
{
    QFETCH(qreal, dpr);
    QFETCH(QSize, video);
    QFETCH(QMargins, frame);
    const Screens screens{x11At(dpr)};
    const int step = sizeStepFor(true, dpr);
    QCOMPARE(step, 2);

    const FitResult r = fitInSteps(screens, video, frame, true);
    QVERIFY(r.valid);
    QVERIFY(r.exact);
    // A size the window manager makes as asked: both sides whole steps.
    QCOMPARE(r.framebuffer.width() % step, 0);
    QCOMPARE(r.framebuffer.height() % step, 0);
    QVERIFY(mpvFillsFramebuffer(video, r.framebuffer));
    QVERIFY(screens[0].available.contains(r.frameGeometry));

    // Without steps (Windows, macOS) the same screen gives the size as before.
    const FitResult free = fitInSteps(screens, video, frame, false);
    QVERIFY(free.exact);
    QVERIFY(free.videoArea.width() >= r.videoArea.width() && free.videoArea.height() >= r.videoArea.height());
}

void TestSizing::fitInLogicalPixelStepsRandom()
{
    // Random screens and common shapes at 150 % and 175 %: every bar-free
    // result is made exactly by the window manager. Without steps three in
    // four of them would be cut by a pixel.
    QRandomGenerator g(77);
    const QSize videos[] = {{1920, 1080}, {1920, 804}, {1440, 1080}, {720, 1280}, {1998, 1080},
                            {2560, 1080}, {853, 480}, {1024, 576}};
    int cases = 0, exact = 0, cutWithoutSteps = 0;
    for (const qreal dpr : {1.5, 1.75}) {
        const int step = sizeStepFor(true, dpr);
        for (int i = 0; i < 150; ++i) {
            const QSize physical(g.bounded(1000, 3841), g.bounded(700, 2161));
            const QRect geometry(0, 0, qRound(physical.width() / dpr), qRound(physical.height() / dpr));
            const Screens screens{{QStringLiteral("S"), geometry, geometry.adjusted(0, 0, 0, -g.bounded(0, 50)), dpr, true}};
            for (const QSize &video : videos) {
                ++cases;
                const FitResult r = fitInSteps(screens, video, QMargins(1, 12, 1, 3), true);
                QVERIFY(r.valid);
                const bool whole = r.framebuffer.width() % step == 0 && r.framebuffer.height() % step == 0;
                exact += r.exact && whole;
                QVERIFY2(!r.exact || whole, qPrintable(QStringLiteral("%1x%2 at %3: %4x%5").arg(video.width())
                         .arg(video.height()).arg(dpr).arg(r.framebuffer.width()).arg(r.framebuffer.height())));
                const FitResult free = fitInSteps(screens, video, QMargins(1, 12, 1, 3), false);
                cutWithoutSteps += free.framebuffer.width() % step || free.framebuffer.height() % step;
            }
        }
    }
    qInfo("%d of %d fits bar-free in whole steps; %d would be cut without them", exact, cases, cutWithoutSteps);
    QVERIFY(exact >= cases * 95 / 100);
    QVERIFY(cutWithoutSteps >= cases / 2);
}

namespace {

// The client width or height (physical pixels) an X11 window manager makes
// when asked for `asked`, with resize steps of `inc` from `base`, or, if
// `base` is below 0 (Qt's own, minus one step), from `min`, as openbox
// does (client_try_configure(): kept to the minimum, then cut down to a
// whole step). Mutter and KWin count from the base size too.
int madeByWindowManager(int asked, int base, int min, int inc)
{
    const int from = base >= 0 ? base : min;
    const int size = std::max(asked, min) - from;
    return from + size / inc * inc;
}

} // namespace

void TestSizing::stepsMovedToTheFitSize()
{
    // X11 at 150 %, 175 %, 225 % and 250 %: Fit picks any size, as on
    // Windows and macOS (logicalPixelSteps false), and the steps are moved
    // to it (stepOrigin()). Over random screens and common shapes the
    // window manager then makes every Fit size as asked, whichever of the
    // base and minimum size it counts from, and so the picture has no bar.
    // With the default steps (Qt's base size of minus one step, a minimum
    // of whole steps: steppedMinimum()) many were cut by a pixel.
    QRandomGenerator g(1750);
    const QSize videos[] = {{1920, 1080}, {1920, 804}, {1440, 1080}, {720, 1280}, {1998, 1080},
                            {2560, 1080}, {853, 480}, {1024, 576}, {720, 540}};
    const QSize wantedMinimum(200, 150);   // MainWindow's
    int fits = 0, cases = 0, cutWithDefaultSteps = 0;
    for (const qreal dpr : {1.5, 1.75, 2.25, 2.5}) {
        const int step = sizeStepFor(true, dpr);
        QVERIFY(step >= 2);
        for (int i = 0; i < 150; ++i) {
            const QSize physical(g.bounded(1000, 3841), g.bounded(700, 2161));
            const QRect geometry(0, 0, qRound(physical.width() / dpr), qRound(physical.height() / dpr));
            const Screens screens{{QStringLiteral("S"), geometry, geometry.adjusted(0, 0, 0, -g.bounded(0, 50)), dpr, true}};
            for (const QSize &video : videos) {
                FitRequest r;
                r.video = video;
                r.frameGeometry = QRect(100, 100, 500, 400);
                r.frameMargins = QMargins(1, 12, 1, 3);
                r.minimumSize = wantedMinimum;
                const FitResult fit = fitWindowToVideo(r, screens);
                QVERIFY(fit.valid);
                ++fits;
                if (!fit.exact)
                    continue;   // the rare shape with no bar-free size near the edge, as on Windows
                ++cases;
                const QSize client = fit.geometry.size();
                const QSize asked = framebufferSize(client, dpr);
                const StepOrigin origin = stepOrigin(client, wantedMinimum, dpr, step);
                QVERIFY(origin.base.width() >= 1 && origin.base.height() >= 1);
                QVERIFY(origin.minimum.width() >= wantedMinimum.width() && origin.minimum.height() >= wantedMinimum.height());
                QVERIFY(origin.minimum.width() <= client.width() && origin.minimum.height() <= client.height());
                const QSize base = framebufferSize(origin.base, dpr);
                const QSize min = framebufferSize(origin.minimum, dpr);
                for (const bool fromBase : {true, false}) {
                    const QSize made(madeByWindowManager(asked.width(), fromBase ? base.width() : -step, min.width(), step),
                                     madeByWindowManager(asked.height(), fromBase ? base.height() : -step, min.height(), step));
                    QVERIFY2(made == asked,
                             qPrintable(QStringLiteral("%1x%2 at %3, counting from the %4: asked %5x%6, made %7x%8")
                                            .arg(video.width()).arg(video.height()).arg(dpr)
                                            .arg(fromBase ? "base size" : "minimum")
                                            .arg(asked.width()).arg(asked.height()).arg(made.width()).arg(made.height())));
                }
                const QSize oldMin = framebufferSize(steppedMinimum(wantedMinimum, dpr, step), dpr);
                cutWithDefaultSteps += madeByWindowManager(asked.width(), -step, oldMin.width(), step) != asked.width()
                    || madeByWindowManager(asked.height(), -step, oldMin.height(), step) != asked.height();
            }
        }
    }
    qInfo("%d of %d Fit sizes bar-free and made as asked; %d would have been cut with the default steps", cases,
          fits, cutWithDefaultSteps);
    QVERIFY(cases >= fits * 98 / 100);
    QVERIFY(cutWithDefaultSteps >= cases / 2);

    // One case by hand: 2.39:1 on 1920 x 1080 at 175 % (1097 x 617 logical),
    // openbox's frame. The full-width size is 1915 x 802 physical, an odd
    // width; on the default steps the nearest bar-free size is 38 px in
    // (with a 16 px search at fractional scaling there was none: a bar).
    FitRequest r;
    r.video = QSize(1920, 804);
    r.frameGeometry = QRect(100, 100, 500, 400);
    r.frameMargins = QMargins(1, 11, 1, 3);
    r.minimumSize = wantedMinimum;
    const Screens laptop{x11At(1.75)};
    const FitResult fit = fitWindowToVideo(r, laptop);
    QVERIFY(fit.exact);
    QCOMPARE(fit.framebuffer, QSize(1915, 802));
    r.logicalPixelSteps = true;
    const FitResult stepped = fitWindowToVideo(r, laptop);
    QVERIFY(stepped.exact);
    QCOMPARE(stepped.framebuffer, QSize(1848, 774));
    const StepOrigin origin = stepOrigin(fit.geometry.size(), wantedMinimum, 1.75, 2);
    QCOMPARE(framebufferSize(origin.base, 1.75).width() % 2, 1);
    QCOMPARE(framebufferSize(origin.base, 1.75).height() % 2, 0);
    QCOMPARE(framebufferSize(origin.minimum, 1.75).width() % 2, 1);

    // A whole scaling, or no steps: nothing to move.
    QVERIFY(!stepOrigin(QSize(500, 300), wantedMinimum, 2.0, 1).base.isValid());
    QCOMPARE(stepOrigin(QSize(500, 300), wantedMinimum, 2.0, 1).minimum, wantedMinimum);
    QCOMPARE(alignedSize(QSize(200, 150), QSize(0, 0), 1.5, 2), steppedMinimum(QSize(200, 150), 1.5, 2));
}

void TestSizing::refitForNewFrameKeepsAMove()
{
    // Fit from maximised under openbox: fitted with the maximised frame (no
    // side or bottom border), which comes back once the window is normal.
    const QRect fitted(0, 10, 1280, 536);
    const QMargins maximised(0, 10, 0, 0), normal(1, 11, 1, 3);
    // The frame came back, the window where the Fit put it: fit again.
    QVERIFY(refitForNewFrame(fitted, maximised, fitted, normal));
    // ... or shifted by the window manager for the new borders.
    QVERIFY(refitForNewFrame(fitted, maximised, fitted.translated(1, 1), normal));
    QVERIFY(refitForNewFrame(fitted, maximised, fitted.translated(2, -2), normal));
    // The person dragged it meanwhile: their place stays.
    QVERIFY(!refitForNewFrame(fitted, maximised, fitted.translated(40, 25), normal));
    QVERIFY(!refitForNewFrame(fitted, maximised, fitted.translated(0, 3), normal));
    QVERIFY(!refitForNewFrame(fitted, maximised, fitted.translated(-120, 0), normal));
    // Same frame, no frame measured, or another size (handled apart): no.
    QVERIFY(!refitForNewFrame(fitted, normal, fitted, normal));
    QVERIFY(!refitForNewFrame(fitted, maximised, fitted, QMargins()));
    QVERIFY(!refitForNewFrame(fitted, maximised, QRect(fitted.topLeft(), QSize(600, 350)), normal));
}

void TestSizing::placedForNewFrameKeepsTheTitleBarOnScreen()
{
    // openbox, 1920 x 1080 with no panel: a Fit placed the window by a
    // frame narrower than the one openbox gives back after the person's
    // resize (title bar 6 px taller, borders 1 px wider, the bottom one 2).
    Screen s;
    s.geometry = s.available = QRect(0, 0, 1920, 1080);
    const Screens screens{s};
    const QMargins fitFrame(3, 20, 3, 2), given(4, 26, 4, 4);
    // Placed with its title bar at the screen's top: the new one would
    // reach 6 px above it. Moved down by that, at its size.
    const QRect resized(3, 20, 1500, 700);
    QCOMPARE(placedForNewFrame(resized, fitFrame, given, QMargins(), screens), resized.translated(1, 6));
    // The same at the right and bottom: moved back in by as much.
    const QRect lowRight(1920 - 3 - 900, 1080 - 2 - 500, 900, 500);
    QCOMPARE(placedForNewFrame(lowRight, fitFrame, given, QMargins(), screens), lowRight.translated(-1, -2));
    // Within the screen with the new frame too: unchanged.
    const QRect inside(400, 300, 800, 450);
    QCOMPARE(placedForNewFrame(inside, fitFrame, given, QMargins(), screens), inside);
    // Too tall now (the Fit's own size, kept for a new file): the title
    // bar comes back, the bottom border stays past the screen.
    const QRect fitted(3, 20, 1500, 1080 - 22);
    QCOMPARE(placedForNewFrame(fitted, fitFrame, given, QMargins(), screens), fitted.translated(1, 6));
    // An edge the person left past the screen stays there: a window
    // dragged half off the left, or below the bottom, is theirs.
    const QRect draggedLeft(-300, 20, 900, 500);
    QCOMPARE(placedForNewFrame(draggedLeft, fitFrame, given, QMargins(), screens), draggedLeft.translated(0, 6));
    const QRect draggedDown(500, 900, 900, 500);
    QCOMPARE(placedForNewFrame(draggedDown, fitFrame, given, QMargins(), screens), draggedDown);
    // A taskbar at the top: the available area is what counts.
    Screen panel = s;
    panel.available = QRect(0, 40, 1920, 1040);
    QCOMPARE(placedForNewFrame(resized.translated(0, 40), fitFrame, given, QMargins(), Screens{panel}),
             resized.translated(1, 46));
    // No screens: unchanged.
    QCOMPARE(placedForNewFrame(resized, fitFrame, given, QMargins(), Screens()), resized);
}

void TestSizing::steppedMinimumSize()
{
    // 200 x 150 logical: at 150 % that is 300 x 225, an odd height.
    QCOMPARE(steppedMinimum(QSize(200, 150), 1.5, 2), QSize(200, 152));
    QCOMPARE(steppedMinimum(QSize(200, 150), 1.75, 2), QSize(200, 151));
    for (const qreal dpr : {1.25, 1.5, 1.75, 2.5}) {
        const int step = sizeStepFor(true, dpr);
        const QSize m = steppedMinimum(QSize(333, 151), dpr, step);
        QVERIFY(m.width() >= 333 && m.width() < 333 + 2 * step);
        QCOMPARE(qRound(m.width() * dpr) % step, 0);
        QCOMPARE(qRound(m.height() * dpr) % step, 0);
    }
    // Just below a whole ratio long runs of sizes miss the step (at 1.95,
    // 11 to 21 logical px are all odd physical sizes): still found.
    for (int k = 101; k <= 197; ++k) {
        const qreal dpr = k / 100.0;
        const int step = sizeStepFor(true, dpr);
        for (int v = 1; v < 400; ++v) {
            const QSize m = steppedMinimum(QSize(v, v), dpr, step);
            QVERIFY2(qRound(m.width() * dpr) % step == 0,
                     qPrintable(QStringLiteral("%1 at %2").arg(v).arg(dpr)));
        }
    }
    // Whole ratios and other platforms: as asked.
    QCOMPARE(steppedMinimum(QSize(201, 151), 2.0, 2), QSize(201, 151));
    QCOMPARE(steppedMinimum(QSize(201, 151), 1.5, 1), QSize(201, 151));
    QCOMPARE(sizeStepFor(false, 1.5), 1);
    QVERIFY(usesLogicalPixelSteps(QStringLiteral("xcb")));
    QVERIFY(!usesLogicalPixelSteps(QStringLiteral("windows")));
    QVERIFY(!usesLogicalPixelSteps(QStringLiteral("cocoa")));
}

// ---------------------------------------------------------------------------
// The scaling changed between two starts
// ---------------------------------------------------------------------------

namespace {

// A 1920 x 1080 laptop screen at `dpr`, 48 physical px of taskbar.
Screen laptopAt(qreal dpr)
{
    const QRect g(0, 0, qRound(1920 / dpr), qRound(1080 / dpr));
    return {QStringLiteral("\\\\.\\DISPLAY1"), g, g.adjusted(0, 0, 0, -qRound(48 / dpr)), dpr, true};
}

QSize physicalSize(const QSize &logical, qreal dpr)
{
    return framebufferSize(logical, dpr);
}

} // namespace

void TestSizing::rescaleKeepsPhysicalSize_data()
{
    QTest::addColumn<qreal>("before");
    QTest::addColumn<qreal>("after");
    QTest::newRow("125 % -> 150 %") << qreal(1.25) << qreal(1.5);
    QTest::newRow("150 % -> 125 %") << qreal(1.5) << qreal(1.25);
    QTest::newRow("100 % -> 175 %") << qreal(1.0) << qreal(1.75);
    QTest::newRow("200 % -> 100 %") << qreal(2.0) << qreal(1.0);
    QTest::newRow("175 % -> 200 %") << qreal(1.75) << qreal(2.0);
}

void TestSizing::rescaleKeepsPhysicalSize()
{
    QFETCH(qreal, before);
    QFETCH(qreal, after);
    // Half of the screen, as the user snapped it: 958 x 1000 physical px at
    // the left edge, below a title bar.
    const QSize physical(958, 1000);
    WindowPlacement saved;
    saved.geometry = QRect(QPoint(0, qRound(31 / before)),
                           QSize(qRound(physical.width() / before), qRound(physical.height() / before)));
    saved.frameMargins = QMargins(0, qRound(31 / before), 0, 0);
    saved.screenName = laptopAt(after).name;
    saved.scale = before;
    const Screens screens{laptopAt(after)};

    const WindowPlacement now = rescaledPlacement(saved, screens);
    QCOMPARE(now.scale, after);
    const QSize was = physicalSize(saved.geometry.size(), before);
    const QSize is = physicalSize(now.geometry.size(), after);
    // The same physical size, to within the rounding of one logical pixel.
    QVERIFY2(std::abs(is.width() - was.width()) <= std::ceil(after) && std::abs(is.height() - was.height()) <= std::ceil(after),
             qPrintable(QStringLiteral("%1x%2 physical became %3x%4").arg(was.width()).arg(was.height())
                            .arg(is.width()).arg(is.height())));
    QVERIFY(std::abs(now.frameMargins.top() * after - 31) <= after);

    // And restorePlacement() keeps it: it fits, so nothing is shrunk.
    const RestoredPlacement r = restorePlacement(saved, screens, QSize(960, 600));
    QCOMPARE(r.geometry, now.geometry);
    QVERIFY(r.adjusted);
}

void TestSizing::rescaleLeavesAloneWhenUnknown()
{
    WindowPlacement saved;
    saved.geometry = QRect(10, 40, 800, 450);
    saved.screenName = laptopAt(1.5).name;
    const Screens screens{laptopAt(1.5)};
    // Saved by an older version: no scale.
    QCOMPARE(rescaledPlacement(saved, screens).geometry, saved.geometry);
    // Same scale.
    saved.scale = 1.5;
    QCOMPARE(rescaledPlacement(saved, screens).geometry, saved.geometry);
    QVERIFY(!restorePlacement(saved, screens, QSize(960, 600)).adjusted);
    // Its screen is gone: restorePlacement() decides where it goes.
    saved.scale = 1.25;
    saved.screenName = QStringLiteral("unplugged");
    QCOMPARE(rescaledPlacement(saved, screens).geometry, saved.geometry);
}

void TestSizing::restoreAtAnotherScalingKeepsHalfTheScreen()
{
    // Measured before the fix: a window snapped to the left half at 125 %
    // came back at 150 % a fifth larger, was shrunk to fit, and that size
    // was what came back at 125 % again (841 x 879 physical, not 958 x 1000).
    WindowPlacement saved;
    saved.geometry = QRect(0, 25, 766, 800);   // 958 x 1000 physical at 125 %
    saved.frameMargins = QMargins(1, 16, 1, 4);
    saved.screenName = laptopAt(1.25).name;
    saved.scale = 1.25;

    const RestoredPlacement at150 = restorePlacement(saved, {laptopAt(1.5)}, QSize(960, 600));
    const QSize physical150 = physicalSize(at150.geometry.size(), 1.5);
    QVERIFY2(std::abs(physical150.width() - 958) <= 2 && std::abs(physical150.height() - 1000) <= 2,
             qPrintable(QStringLiteral("%1x%2").arg(physical150.width()).arg(physical150.height())));
    QCOMPARE(at150.geometry.topLeft(), QPoint(0, 21));   // the same place: 31 physical px down
    // Still the left half of the screen (958 of 1920 physical px).
    QVERIFY(std::abs(at150.geometry.width() * 2 - laptopAt(1.5).geometry.width()) <= 4);

    // The saved placement itself is still the one from 125 %: back there, it
    // comes back exactly (WindowSizer keeps it until the user changes it).
    const RestoredPlacement at125 = restorePlacement(saved, {laptopAt(1.25)}, QSize(960, 600));
    QCOMPARE(at125.geometry, saved.geometry);
    QVERIFY(!at125.adjusted);
}

void TestSizing::settingsKeepTheScale()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings settings(dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    WindowPlacement p = placement(QRect(10, 20, 800, 450), QStringLiteral("S"));
    p.scale = 1.75;
    savePlacement(settings, p);
    QCOMPARE(loadPlacement(settings).scale, 1.75);
    // From an older version, or nonsense: unknown, and the rest still loads.
    settings.remove(QStringLiteral("window/scale"));
    QCOMPARE(loadPlacement(settings).scale, 0.0);
    for (const QVariant &junk : {QVariant(QStringLiteral("big")), QVariant(0), QVariant(-2), QVariant(100)}) {
        settings.setValue(QStringLiteral("window/scale"), junk);
        QVERIFY(loadPlacement(settings).isValid());
        QCOMPARE(loadPlacement(settings).scale, 0.0);
    }
    // Fit's result carries its screen's scale into what is remembered.
    const FitResult r = fit({windows1440pAt150()}, QSize(1920, 1080), kWindowsFrame);
    QCOMPARE(placementAfterFit(r).scale, 1.5);
}

void TestSizing::settingsKeepTheScreenOrigin()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings settings(dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    WindowPlacement p = placement(QRect(10, 20, 800, 450), QStringLiteral("S"));
    p.screenOrigin = QPoint(-1512, 458);
    p.hasScreenOrigin = true;
    savePlacement(settings, p);
    QVERIFY(loadPlacement(settings).hasScreenOrigin);
    QCOMPARE(loadPlacement(settings).screenOrigin, QPoint(-1512, 458));
    // From an older version, half there, or nonsense: unknown, the rest loads.
    settings.remove(QStringLiteral("window/screenY"));
    QVERIFY(loadPlacement(settings).isValid());
    QVERIFY(!loadPlacement(settings).hasScreenOrigin);
    settings.setValue(QStringLiteral("window/screenY"), QStringLiteral("top"));
    QVERIFY(!loadPlacement(settings).hasScreenOrigin);
    p.hasScreenOrigin = false;
    savePlacement(settings, p);
    QVERIFY(!settings.contains(QStringLiteral("window/screenX")));
    QVERIFY(!loadPlacement(settings).hasScreenOrigin);
    // Fit's result carries its screen's corner into what is remembered.
    const FitResult r = fit({windows1080p(), rightOf1080p()}, QSize(1920, 1080), kWindowsFrame, QRect(2200, 300, 976, 639));
    QVERIFY(r.valid);
    QVERIFY(placementAfterFit(r).hasScreenOrigin);
    QCOMPARE(placementAfterFit(r).screenOrigin, rightOf1080p().geometry.topLeft());
}

namespace {

// Qt's own rounding of a top-level window's physical client area to
// logical pixels on a screen whose corner is at the origin, and back
// (QHighDpi::fromNativeWindowGeometry() and toNativeWindowGeometry()).
QRect qtLogical(const QRect &native, qreal dpr)
{
    return QRect(qRound(native.x() / dpr), qRound(native.y() / dpr), qRound(native.width() / dpr),
                 qRound(native.height() / dpr));
}

QRect qtNative(const QRect &logical, qreal dpr)
{
    return QRect(qRound(logical.x() * dpr), qRound(logical.y() * dpr), qRound(logical.width() * dpr),
                 qRound(logical.height() * dpr));
}

// What WindowSizer saves for a normal window whose client area is
// `native` physical pixels on `screen`.
WindowPlacement savedAt(const QRect &native, const Screen &screen)
{
    WindowPlacement p;
    p.geometry = qtLogical(native, screen.devicePixelRatio);
    p.frameMargins = QMargins(1, qRound(31 / screen.devicePixelRatio), 1, 1);
    p.screenName = screen.name;
    p.scale = screen.devicePixelRatio;
    p.screenOrigin = screen.geometry.topLeft();
    p.hasScreenOrigin = true;
    p.nativeGeometry = native;
    return p;
}

} // namespace

void TestSizing::exactPixelsComeBack_data()
{
    QTest::addColumn<qreal>("dpr");
    QTest::newRow("100 %") << qreal(1.0);
    QTest::newRow("125 %") << qreal(1.25);
    QTest::newRow("150 %") << qreal(1.5);
    QTest::newRow("175 %") << qreal(1.75);
    QTest::newRow("200 %") << qreal(2.0);
}

void TestSizing::exactPixelsComeBack()
{
    // Measured under Wine at 144 dpi (150 %): a window the person left at
    // 880 x 500 physical px at 50,70 came back at 881 x 500 at 50,71. Its
    // logical geometry, 587 x 333 at 33,47, is all Qt can be given, and Qt
    // makes 880.5 and 70.5 of it, rounded up. With the physical pixels kept
    // beside it, every size and place on the screen comes back exactly, at
    // any scaling.
    QFETCH(qreal, dpr);
    const Screen screen = laptopAt(dpr);
    const Screens screens{screen};
    int lostByRounding = 0;
    for (int w = 870; w <= 890; ++w) {
        for (int x = 50; x <= 53; ++x) {
            const QRect native(x, 70, w, 500);
            const WindowPlacement saved = savedAt(native, screen);
            const RestoredPlacement placed = restorePlacement(saved, screens, QSize(960, 600));
            QVERIFY(!placed.adjusted);
            QCOMPARE(placed.geometry, saved.geometry);
            if (qtNative(placed.geometry, dpr) != native)
                ++lostByRounding;
            QCOMPARE(exactNativeGeometry(saved, placed, screens), native);
        }
    }
    // The logical geometry alone brings back other pixels at any scaling
    // but 100 % (the fault): Windows sizes a window in physical pixels, and
    // at 200 % an odd width is half a logical pixel. (A Mac sizes windows
    // in points, whole logical pixels, so it has none of this.)
    if (dpr == 1.0)
        QCOMPARE(lostByRounding, 0);
    else
        QVERIFY(lostByRounding > 0);
    if (dpr == 1.5)
        QCOMPARE(qtNative(savedAt(QRect(50, 70, 880, 500), screen).geometry, dpr), QRect(50, 71, 881, 500));
}

void TestSizing::exactPixelsOnlyWhenNothingChanged()
{
    const Screen screen = laptopAt(1.5);
    const Screens screens{screen};
    const QRect native(50, 70, 880, 500);
    const WindowPlacement saved = savedAt(native, screen);
    const RestoredPlacement placed = restorePlacement(saved, screens, QSize(960, 600));
    QCOMPARE(exactNativeGeometry(saved, placed, screens), native);

    // Saved by a version without them: the logical geometry stands.
    WindowPlacement older = saved;
    older.nativeGeometry = QRect();
    QVERIFY(!exactNativeGeometry(older, placed, screens).isValid());
    // Left by this version beside a logical geometry an older one saved
    // since (the window moved, then the app downgraded): not this window's.
    WindowPlacement stale = saved;
    stale.geometry.translate(40, 0);
    const RestoredPlacement placedStale = restorePlacement(stale, screens, QSize(960, 600));
    QVERIFY(!placedStale.adjusted);
    QVERIFY(!exactNativeGeometry(stale, placedStale, screens).isValid());
    // Another scaling now: restorePlacement() rescales the logical one.
    const Screens at125{laptopAt(1.25)};
    QVERIFY(!exactNativeGeometry(saved, restorePlacement(saved, at125, QSize(960, 600)), at125).isValid());
    // Its screen moved (another one became the primary one).
    Screen moved = screen;
    moved.geometry.translate(-1280, 0);
    moved.available.translate(-1280, 0);
    Screen primary = laptopAt(1.5);
    primary.name = QStringLiteral("\\\\.\\DISPLAY2");
    const Screens movedScreens{primary, moved};
    QVERIFY(!exactNativeGeometry(saved, restorePlacement(saved, movedScreens, QSize(960, 600)), movedScreens)
                 .isValid());
    // Its screen is gone, or two screens have its name.
    Screen other = screen;
    other.name = QStringLiteral("\\\\.\\DISPLAY9");
    const Screens gone{other};
    QVERIFY(!exactNativeGeometry(saved, restorePlacement(saved, gone, QSize(960, 600)), gone).isValid());
    Screen twin = screen;
    twin.geometry.translate(1280, 0);
    twin.available.translate(1280, 0);
    twin.primary = false;
    const Screens twins{screen, twin};
    QVERIFY(!exactNativeGeometry(saved, restorePlacement(saved, twins, QSize(960, 600)), twins).isValid());
    // Maximised: it comes back maximised, its normal size Qt's.
    WindowPlacement maximized = saved;
    maximized.maximized = true;
    QVERIFY(!exactNativeGeometry(maximized, restorePlacement(maximized, screens, QSize(960, 600)), screens).isValid());
    // Too large for the screen now: shrunk, so adjusted.
    WindowPlacement large = savedAt(QRect(0, 40, 2400, 1500), screen);
    const RestoredPlacement shrunk = restorePlacement(large, screens, QSize(960, 600));
    QVERIFY(shrunk.adjusted);
    QVERIFY(!exactNativeGeometry(large, shrunk, screens).isValid());
}

void TestSizing::nativeMatchesLogicalRounds()
{
    const Screen at150 = laptopAt(1.5);
    // 880 / 1.5 = 586.67, which Qt reports as 587; 70 / 1.5 = 46.67 -> 47.
    QVERIFY(nativeMatchesLogical(QRect(50, 70, 880, 500), QRect(33, 47, 587, 333), at150));
    // 881 / 1.5 = 587.33 rounds to 587 too; 882 is 588.
    QVERIFY(nativeMatchesLogical(QRect(50, 70, 881, 500), QRect(33, 47, 587, 333), at150));
    QVERIFY(!nativeMatchesLogical(QRect(50, 70, 882, 500), QRect(33, 47, 587, 333), at150));
    QVERIFY(!nativeMatchesLogical(QRect(53, 70, 880, 500), QRect(33, 47, 587, 333), at150));
    // The top and the height count alike: 73 / 1.5 = 48.67 -> 49; 503 / 1.5 = 335.33 -> 335.
    QVERIFY(!nativeMatchesLogical(QRect(50, 73, 880, 500), QRect(33, 47, 587, 333), at150));
    QVERIFY(!nativeMatchesLogical(QRect(50, 70, 880, 503), QRect(33, 47, 587, 333), at150));
    // From the screen's corner, which keeps the system's coordinates.
    Screen right = at150;
    right.geometry.moveTopLeft(QPoint(1920, 0));
    QVERIFY(nativeMatchesLogical(QRect(1970, 70, 880, 500), QRect(1953, 47, 587, 333), right));
    QVERIFY(!nativeMatchesLogical(QRect(1970, 70, 880, 500), QRect(1313, 47, 587, 333), right));
    // The top edge alike, on a screen placed below: 70 / 1.5 rounds to 47
    // from its corner at 1080 (1127), not 1150 / 1.5 from the system's (767).
    Screen below = at150;
    below.geometry.moveTopLeft(QPoint(0, 1080));
    QVERIFY(nativeMatchesLogical(QRect(50, 1150, 880, 500), QRect(33, 1127, 587, 333), below));
    QVERIFY(!nativeMatchesLogical(QRect(50, 1150, 880, 500), QRect(33, 767, 587, 333), below));
    // At 100 % only the same rectangle.
    const Screen at100 = laptopAt(1.0);
    QVERIFY(nativeMatchesLogical(QRect(50, 70, 880, 500), QRect(50, 70, 880, 500), at100));
    QVERIFY(!nativeMatchesLogical(QRect(50, 70, 881, 500), QRect(50, 70, 880, 500), at100));
    QVERIFY(!nativeMatchesLogical(QRect(), QRect(50, 70, 880, 500), at100));
}

void TestSizing::settingsKeepTheNativeGeometry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings settings(dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    WindowPlacement p = savedAt(QRect(-1870, 70, 880, 500), laptopAt(1.5));
    savePlacement(settings, p);
    QCOMPARE(loadPlacement(settings).nativeGeometry, QRect(-1870, 70, 880, 500));
    // From an older version, half there, or nonsense: unknown, the rest loads.
    settings.remove(QStringLiteral("window/nativeHeight"));
    QVERIFY(loadPlacement(settings).isValid());
    QVERIFY(!loadPlacement(settings).nativeGeometry.isValid());
    settings.setValue(QStringLiteral("window/nativeHeight"), QStringLiteral("tall"));
    QVERIFY(!loadPlacement(settings).nativeGeometry.isValid());
    settings.setValue(QStringLiteral("window/nativeHeight"), 0);
    QVERIFY(!loadPlacement(settings).nativeGeometry.isValid());
    // Saved without them (macOS, Linux, a Fit): none are left behind.
    p.nativeGeometry = QRect();
    savePlacement(settings, p);
    for (const char *k : {"window/nativeX", "window/nativeY", "window/nativeWidth", "window/nativeHeight"})
        QVERIFY2(!settings.contains(QLatin1String(k)), k);
    QVERIFY(!loadPlacement(settings).nativeGeometry.isValid());
}

void TestSizing::exactPixelsEachCheckAlone()
{
    // exactNativeGeometry() hands back the saved physical pixels only when
    // nothing about the screen or the placement changed. Its checks overlap:
    // most real changes trip several, so exactPixelsOnlyWhenNothingChanged()
    // passes with any one of them gone. Each case here changes one thing,
    // which only one check sees, so a later edit can't drop one quietly and
    // bring back a size measured at another scaling or place.
    const Screen screen = laptopAt(1.5);
    const Screens screens{screen};
    const QRect native(50, 70, 880, 500);
    const WindowPlacement saved = savedAt(native, screen);
    const auto asSaved = [](const WindowPlacement &p) {
        RestoredPlacement placed;
        placed.geometry = p.geometry;
        placed.screenIndex = 0;
        return placed;
    };
    QCOMPARE(exactNativeGeometry(saved, asSaved(saved), screens), native);
    QCOMPARE(exactNativeGeometry(saved, restorePlacement(saved, screens, QSize(960, 600)), screens), native);

    // Saved at another scaling, though the logical geometry and the pixels
    // would still round to each other at this one: the scale check.
    WindowPlacement otherScale = saved;
    otherScale.scale = 1.25;
    QVERIFY(!exactNativeGeometry(otherScale, asSaved(otherScale), screens).isValid());

    // Its screen's corner was elsewhere when saved: the origin check.
    WindowPlacement otherCorner = saved;
    otherCorner.screenOrigin = QPoint(-1920, 0);
    QVERIFY(!exactNativeGeometry(otherCorner, asSaved(otherCorner), screens).isValid());

    // Saved without the corner (it is a hint): the pixels still count, also
    // on a screen whose corner isn't the origin.
    Screen right = screen;
    right.geometry.moveTopLeft(QPoint(1920, 0));
    right.available.moveTopLeft(QPoint(1920, 0));
    const Screens rightOnly{right};
    const QRect nativeRight(1970, 70, 880, 500);
    WindowPlacement noCorner = savedAt(nativeRight, right);
    // Counted from the screen's corner, which keeps the system's place.
    noCorner.geometry = QRect(1953, 47, 587, 333);
    QVERIFY(nativeMatchesLogical(nativeRight, noCorner.geometry, right));
    noCorner.screenOrigin = QPoint();
    noCorner.hasScreenOrigin = false;
    QCOMPARE(exactNativeGeometry(noCorner, asSaved(noCorner), rightOnly), nativeRight);

    // restorePlacement() changed the placement: the adjusted check, and the
    // check that it is the geometry saved.
    RestoredPlacement adjusted = asSaved(saved);
    adjusted.adjusted = true;
    QVERIFY(!exactNativeGeometry(saved, adjusted, screens).isValid());
    RestoredPlacement elsewhere = asSaved(saved);
    elsewhere.geometry.translate(1, 0);
    QVERIFY(!exactNativeGeometry(saved, elsewhere, screens).isValid());
    RestoredPlacement maximized = asSaved(saved);
    maximized.maximized = true;
    QVERIFY(!exactNativeGeometry(saved, maximized, screens).isValid());

    // Two screens of its name, the one it was saved on last: which one it
    // is can't be told, whatever their order.
    Screen twin = screen;
    twin.geometry.translate(1280, 0);
    twin.available.translate(1280, 0);
    twin.primary = false;
    QVERIFY(!exactNativeGeometry(saved, asSaved(saved), Screens{twin, screen}).isValid());
    QVERIFY(!exactNativeGeometry(saved, asSaved(saved), Screens{screen, twin}).isValid());

    // A screen with no name: names are what tell screens apart.
    Screen unnamed = screen;
    unnamed.name.clear();
    WindowPlacement savedUnnamed = savedAt(native, unnamed);
    QVERIFY(savedUnnamed.screenName.isEmpty());
    QVERIFY(!exactNativeGeometry(savedUnnamed, asSaved(savedUnnamed), Screens{unnamed}).isValid());

    // Unknown scale, no pixels, no placement: nothing to go by. (Each of
    // these is also refused by nativeMatchesLogical().)
    WindowPlacement noScale = saved;
    noScale.scale = 0;
    QVERIFY(!exactNativeGeometry(noScale, asSaved(noScale), screens).isValid());
    WindowPlacement noPixels = saved;
    noPixels.nativeGeometry = QRect();
    QVERIFY(!exactNativeGeometry(noPixels, asSaved(noPixels), screens).isValid());
    QVERIFY(!exactNativeGeometry(WindowPlacement(), asSaved(saved), screens).isValid());
    // Its screen is gone.
    Screen other = screen;
    other.name = QStringLiteral("\\\\.\\DISPLAY9");
    QVERIFY(!exactNativeGeometry(saved, asSaved(saved), Screens{other}).isValid());
    QVERIFY(!exactNativeGeometry(saved, asSaved(saved), Screens{}).isValid());
}

void TestSizing::settingsNativeGeometryAllFourOrNone_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QVariant>("value");
    for (const char *name : {"nativeX", "nativeY", "nativeWidth", "nativeHeight"}) {
        const QString key = QLatin1String(name);
        const bool size = key.endsWith(QLatin1String("Width")) || key.endsWith(QLatin1String("Height"));
        QTest::addRow("%s missing", name) << key << QVariant();
        QTest::addRow("%s not a number", name) << key << QVariant(QStringLiteral("tall"));
        QTest::addRow("%s too large", name) << key << QVariant(size ? 100001 : 1000001);
        QTest::addRow("%s too small", name) << key << QVariant(size ? 0 : -1000001);
    }
}

void TestSizing::settingsNativeGeometryAllFourOrNone()
{
    // One of the four keys of the physical pixels missing or unreadable
    // (an older version, a hand edit): none count, and the rest loads.
    QFETCH(QString, name);
    QFETCH(QVariant, value);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings settings(dir.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    const WindowPlacement p = savedAt(QRect(-1870, 70, 880, 500), laptopAt(1.5));
    savePlacement(settings, p);
    QCOMPARE(loadPlacement(settings).nativeGeometry, p.nativeGeometry);
    const QString key = QStringLiteral("window/") + name;
    if (value.isValid())
        settings.setValue(key, value);
    else
        settings.remove(key);
    const WindowPlacement loaded = loadPlacement(settings);
    QCOMPARE(loaded.geometry, p.geometry);
    QVERIFY(!loaded.nativeGeometry.isValid());
}

void TestSizing::undoKeepsNativePixelsOnlyWhileTheyFit()
{
    // Undo after a Fit puts the window back at the logical geometry it had,
    // and, at a fractional scaling, at the physical pixels read for it then
    // (WindowSizer::undoFit()). Qt keeps a window's logical size when the
    // screen's scaling changes, so Undo stays possible across one; those
    // pixels were measured at the old scaling, and setting them would give
    // the window another size, which would then be saved.
    const Screen at150 = laptopAt(1.5);
    const QRect native(50, 70, 880, 500);
    const QRect before = qtLogical(native, 1.5);
    QCOMPARE(before, QRect(33, 47, 587, 333));
    QCOMPARE(nativeForUndo(native, before, before, at150), native);
    // The scaling changed since the Fit: the logical geometry stands.
    Screen at175 = at150;
    at175.devicePixelRatio = 1.75;
    QVERIFY(!nativeForUndo(native, before, before, at175).isValid());
    QVERIFY(!nativeForUndo(native, before, before, laptopAt(1.25)).isValid());
    // Its screen moved (another one became the primary one).
    Screen moved = at150;
    moved.geometry.translate(-1280, 0);
    QVERIFY(!nativeForUndo(native, before, before, moved).isValid());
    // Undo placed it elsewhere (its monitor got smaller since the Fit), at
    // a geometry those pixels happen to round to as well (at 200 % 881 px
    // is 440.5, which 440 and 441 both claim): not the window's pixels.
    const Screen at200 = laptopAt(2.0);
    const QRect odd(50, 70, 881, 500);
    const QRect oddBefore = qtLogical(odd, 2.0);
    QCOMPARE(nativeForUndo(odd, oddBefore, oddBefore, at200), odd);
    const QRect narrower = oddBefore.adjusted(0, 0, -1, 0);
    QVERIFY(nativeMatchesLogical(odd, narrower, at200));
    QVERIFY(!nativeForUndo(odd, oddBefore, narrower, at200).isValid());
    // None were read (macOS, Linux, a window that wasn't normal).
    QVERIFY(!nativeForUndo(QRect(), before, before, at150).isValid());
}

QTEST_GUILESS_MAIN(TestSizing)
#include "tst_sizing.moc"
