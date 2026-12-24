// Phone HDR video shows natural colour on an ordinary (SDR) screen.
//
// Phones film in HDR by default: 10-bit HEVC in HLG (iPhone, most Android
// phones), HDR10 (PQ) or Dolby Vision 8.4 (an HLG picture underneath). A
// player that ignores this shows them grey and washed out; one that cuts the
// brightness above white off (clips) loses the sky and the lamps; one that
// compresses it too hard shows the whole picture dim and dull. mpv
// tone-maps HDR to the screen; the app picks the curve (MpvPlayer.cpp,
// "tone-mapping"), the same on every renderer.
//
// The clips (tests/data/make_hdr_clips.py) hold one known picture: black,
// greys, white, colours and skin as an SDR picture shows them, with white at
// HDR's reference white (203 cd/m2), and two neutral patches brighter than
// white (400 and 1000 cd/m2). The test plays each one in the real window,
// with the app's own settings, takes the window's pixels from the screen,
// and measures the patches against that picture:
//   - colour difference (CIEDE2000, mean over the patches): small
//   - colourfulness (mean CIELAB chroma of the colour patches, as a share of
//     the picture's): not greyed out
//   - white: not dimmed far below the screen's white
//   - the two bright patches: brighter than white and than each other, so
//     highlights keep their detail rather than flattening into one white
//   - black stays black, dark grey is not lifted
// It also checks that mpv reads each file's colours as the file declares
// them (transfer, primaries, matrix, range): exact, so no margin to wear thin.
// Two more clips: HDR10 whose colour tags were lost (its HDR10 metadata
// says what it is: shown as HDR10) and 10-bit SDR without tags (left as SDR).
// And Dolby Vision profile 5, as streaming services send it: the picture in
// Dolby's own colour space (IPTPQc2), which only a player that applies the
// Dolby Vision metadata turns back into the picture; one that doesn't shows
// it green and purple (colour difference about 28). mpv's gpu-next renderer
// applies it, its old gpu renderer doesn't; the libmpv render API draws with
// gpu-next from client API 2.7 on (the Windows and macOS builds), so an
// older libmpv (Linux CI) skips that clip.
// docs/hdr.md has the measured numbers of right and of wrong pictures that
// the limits below were chosen between.
//
// Two ways one renderer draws the same file: mpv's gpu renderer (Linux CI's
// libmpv) measures each frame's brightness and dims bright scenes
// (hdr-compute-peak) only where OpenGL has compute shaders. Linux CI's
// software OpenGL has them; without them (OpenGL 4.1, as on a Mac) the same
// clips come out brighter and closer to the picture (colour difference
// about 1.7 against 6.5). The Windows and macOS builds draw with gpu-next,
// which gives the same picture with or without them (about 3.7). The
// limits hold for all with a margin; docs/hdr.md has the numbers.
//
// Needs a display and OpenGL, like tst_window_size (opt-in: -DVP_UI_TESTS=ON).
// With VP_REQUIRE_PIXELS=1 (CI), a machine where mpv draws nothing fails.
//
// Where the pixels come from: the screen, where the system allows it. macOS
// gives a program the screen's pixels only with Screen Recording access for
// the app that started it (Terminal, on the owner's Mac run, which must not
// change that setting): without it a screen grab holds the desktop picture,
// not the window, and the first one asks for that access. There, as with
// VP_HDR_GRAB=framebuffer anywhere, the test measures the picture mpv drew
// in the window's video area instead (what tst_window_size reads too): the
// same tone mapping, before the system's colour management, which a Mac's
// SDR control is not judged against anyway.
//
// A screen can also show nothing: no monitor on the PC, or one that is off or
// locked. Every point then read as white on the owner's PC (0.7.0's first two
// checks), as if the player had lost its colours. So where all the patches
// read alike, the test shows plain colours in a window of its own, with no
// player in it. If those don't come back either, it says NO SCREEN and fails:
// nothing was measured, which is no pass.

#include "OwnSettings.h"
#include "ShortWindow.h"
#include "Skip.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "ui/MainWindow.h"
#include "ui/UiTiming.h"

#include <mpv/client.h>

#include <QApplication>
#include <QCursor>
#include <QFileInfo>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPixmap>
#include <QRegularExpression>
#include <QScreen>
#include <QSurfaceFormat>
#include <QTest>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

#ifdef Q_OS_MACOS
// CoreGraphics (CGWindow.h, macOS 10.15+): whether this process may read the
// screen's pixels, without asking for it (CGRequestScreenCaptureAccess asks).
extern "C" bool CGPreflightScreenCaptureAccess(void);
#endif

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

/// One patch of the clips' 5x3 grid, row by row, and how the SDR picture
/// shows it (BT.709 signal, 0..1). Bright patches are white in SDR.
/// tests/data/make_hdr_clips.py holds the same table.
struct Patch
{
    const char *name;
    double r, g, b;
    enum Kind { Neutral, Colour, AboveWhite } kind;
};

constexpr int kCols = 5, kRows = 3;
constexpr std::array<Patch, kCols * kRows> kPatches{{
    {"black", 0, 0, 0, Patch::Neutral},
    {"dark grey", 0.25, 0.25, 0.25, Patch::Neutral},
    {"mid grey", 0.5, 0.5, 0.5, Patch::Neutral},
    {"white", 1, 1, 1, Patch::Neutral},
    {"bright", 1, 1, 1, Patch::AboveWhite},      // 400 cd/m2 in HDR
    {"red", 0.75, 0, 0, Patch::Colour},
    {"green", 0, 0.75, 0, Patch::Colour},
    {"blue", 0, 0, 0.75, Patch::Colour},
    {"skin", 0.85, 0.62, 0.5, Patch::Colour},
    {"peak", 1, 1, 1, Patch::AboveWhite},        // 1000 cd/m2 in HDR
    {"yellow", 0.75, 0.75, 0, Patch::Colour},
    {"cyan", 0, 0.75, 0.75, Patch::Colour},
    {"magenta", 0.75, 0, 0.75, Patch::Colour},
    {"orange", 0.9, 0.55, 0.1, Patch::Colour},
    {"sky", 0.45, 0.65, 0.9, Patch::Colour},
}};

enum PatchIndex { Black = 0, DarkGrey = 1, White = 3, Bright = 4, Peak = 9 };

/// How each clip declares its colours, in mpv's names (video-out-params): the
/// transfer, primaries, matrix and range mpv must use to show it.
struct Declared
{
    const char *file, *gamma, *primaries, *matrix, *levels;
};
constexpr std::array<Declared, 7> kDeclared{{
    {"hdr_sdr_control.mp4", "bt.1886", "bt.709", "bt.709", "limited"},
    {"hdr_hlg.mov", "hlg", "bt.2020", "bt.2020-ncl", "limited"},
    {"hdr_pq.mp4", "pq", "bt.2020", "bt.2020-ncl", "limited"},
    {"hdr_dv84.mp4", "hlg", "bt.2020", "bt.2020-ncl", "limited"},   // Dolby Vision 8.4: an HLG picture
    // Dolby Vision 5: Dolby's IPT, full range; mpv shows it as PQ BT.2020.
    {"hdr_dv5.mp4", "pq", "bt.2020", "dolbyvision", "full"},
    // HDR10 whose colour tags were lost: its HDR10 metadata says what it is
    // (playback::untaggedHdr10Filter()).
    {"hdr_pq_untagged.mkv", "pq", "bt.2020", "bt.2020-ncl", "limited"},
    // No tags and no HDR metadata: what mpv assumes for a small picture.
    {"hdr_sdr10_untagged.mkv", "bt.1886", "bt.709", "bt.601", "limited"},
}};

/// Files whose picture is SDR: shown as the SDR picture itself.
bool isSdr(const QString &file)
{
    return file == QLatin1String("hdr_sdr_control.mp4") || file == QLatin1String("hdr_sdr10_untagged.mkv");
}

struct Lab
{
    double L, a, b;
};

/// A screen colour (0..1 signal, the screen taken as gamma 2.2 with BT.709 /
/// sRGB primaries) in CIELAB (D65).
Lab toLab(double r, double g, double b)
{
    const auto lin = [](double v) { return std::pow(std::clamp(v, 0.0, 1.0), 2.2); };
    const double R = lin(r), G = lin(g), B = lin(b);
    const double X = 0.4124 * R + 0.3576 * G + 0.1805 * B;
    const double Y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
    const double Z = 0.0193 * R + 0.1192 * G + 0.9505 * B;
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    const double fx = f(X / 0.95047), fy = f(Y), fz = f(Z / 1.08883);
    return {116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

double chroma(const Lab &c)
{
    return std::hypot(c.a, c.b);
}

/// CIEDE2000 colour difference (Sharma, Wu and Dalal's formulation).
double deltaE2000(const Lab &x, const Lab &y)
{
    constexpr double kPi = 3.14159265358979323846;
    const auto rad = [](double deg) { return deg * kPi / 180.0; };
    const auto deg = [](double r) { return r * 180.0 / kPi; };
    const double C1 = chroma(x), C2 = chroma(y), Cb = (C1 + C2) / 2;
    const double G = 0.5 * (1 - std::sqrt(std::pow(Cb, 7) / (std::pow(Cb, 7) + std::pow(25.0, 7))));
    const double a1 = (1 + G) * x.a, a2 = (1 + G) * y.a;
    const double C1p = std::hypot(a1, x.b), C2p = std::hypot(a2, y.b);
    const auto hue = [&](double b, double a) {
        const double h = deg(std::atan2(b, a));
        return h < 0 ? h + 360 : h;
    };
    const double h1 = hue(x.b, a1), h2 = hue(y.b, a2);
    const double dL = y.L - x.L, dC = C2p - C1p;
    double dh = 0;
    if (C1p * C2p != 0) {
        dh = h2 - h1;
        if (dh > 180)
            dh -= 360;
        else if (dh < -180)
            dh += 360;
    }
    const double dH = 2 * std::sqrt(C1p * C2p) * std::sin(rad(dh / 2));
    const double Lb = (x.L + y.L) / 2, Cbp = (C1p + C2p) / 2;
    double hb = h1 + h2;
    if (C1p * C2p != 0)
        hb = std::abs(h1 - h2) <= 180 ? (h1 + h2) / 2 : (h1 + h2 + 360) / 2;
    const double T = 1 - 0.17 * std::cos(rad(hb - 30)) + 0.24 * std::cos(rad(2 * hb))
                     + 0.32 * std::cos(rad(3 * hb + 6)) - 0.2 * std::cos(rad(4 * hb - 63));
    const double dth = 30 * std::exp(-std::pow((hb - 275) / 25, 2));
    const double Rc = 2 * std::sqrt(std::pow(Cbp, 7) / (std::pow(Cbp, 7) + std::pow(25.0, 7)));
    const double Sl = 1 + 0.015 * std::pow(Lb - 50, 2) / std::sqrt(20 + std::pow(Lb - 50, 2));
    const double Sc = 1 + 0.045 * Cbp, Sh = 1 + 0.015 * Cbp * T;
    const double Rt = -std::sin(rad(2 * dth)) * Rc;
    return std::sqrt(std::pow(dL / Sl, 2) + std::pow(dC / Sc, 2) + std::pow(dH / Sh, 2)
                     + Rt * (dC / Sc) * (dH / Sh));
}

using Picture = std::array<Lab, kPatches.size()>;

/// The SDR picture as the clips hold it.
Picture meantPicture()
{
    Picture lab{};
    for (size_t i = 0; i < kPatches.size(); ++i)
        lab[i] = toLab(kPatches[i].r, kPatches[i].g, kPatches[i].b);
    return lab;
}

/// What the screen shows of each patch, measured.
struct Measured
{
    Picture lab{};
    double meanDeltaE = 0, maxDeltaE = 0;
    const char *worst = "";
    double chromaShare = 0;   // colour patches' mean chroma / the picture's
};

/// The mean colour of the middle of each patch of the grid drawn in
/// `picture` (physical pixels of `img`), against `reference`.
Measured measure(const QImage &img, const QRect &picture, const Picture &reference)
{
    Measured m;
    double sumDe = 0, chromaShown = 0, chromaMeant = 0;
    for (int i = 0; i < int(kPatches.size()); ++i) {
        const int col = i % kCols, row = i / kCols;
        // The middle 40 % of the patch, clear of its edges (chroma is
        // stored at half resolution, and the picture is scaled).
        const QRect area(picture.x() + int(picture.width() * (col + 0.3) / kCols),
                         picture.y() + int(picture.height() * (row + 0.3) / kRows),
                         int(picture.width() * 0.4 / kCols), int(picture.height() * 0.4 / kRows));
        double r = 0, g = 0, b = 0;
        int n = 0;
        for (int y = area.top(); y <= area.bottom(); ++y) {
            for (int x = area.left(); x <= area.right(); ++x) {
                const QRgb c = img.pixel(x, y);
                r += qRed(c);
                g += qGreen(c);
                b += qBlue(c);
                ++n;
            }
        }
        const Patch &p = kPatches[size_t(i)];
        m.lab[size_t(i)] = toLab(r / n / 255.0, g / n / 255.0, b / n / 255.0);
        const Lab &meant = reference[size_t(i)];
        const double de = deltaE2000(meant, m.lab[size_t(i)]);
        sumDe += de;
        if (de > m.maxDeltaE) {
            m.maxDeltaE = de;
            m.worst = p.name;
        }
        if (p.kind == Patch::Colour) {
            chromaShown += chroma(m.lab[size_t(i)]);
            chromaMeant += chroma(meant);
        }
    }
    m.meanDeltaE = sumDe / double(kPatches.size());
    m.chromaShare = chromaShown / chromaMeant;
    return m;
}

QString describe(const Measured &m)
{
    QString s = QStringLiteral("mean colour difference %1 (most: %2, %3), colourfulness %4 %, "
                               "L*: black %5, dark grey %6, white %7, bright %8, peak %9")
                    .arg(m.meanDeltaE, 0, 'f', 1)
                    .arg(QLatin1String(m.worst))
                    .arg(m.maxDeltaE, 0, 'f', 1)
                    .arg(m.chromaShare * 100, 0, 'f', 0)
                    .arg(m.lab[Black].L, 0, 'f', 1)
                    .arg(m.lab[DarkGrey].L, 0, 'f', 1)
                    .arg(m.lab[White].L, 0, 'f', 1)
                    .arg(m.lab[Bright].L, 0, 'f', 1)
                    .arg(m.lab[Peak].L, 0, 'f', 1);
    return s;
}

/// Whether every patch reads as the same colour, whichever it is.
bool allAlike(const Measured &m)
{
    return std::all_of(m.lab.begin(), m.lab.end(),
                       [&](const Lab &c) { return deltaE2000(m.lab[Black], c) < 1; });
}

/// Red, green and blue side by side, and nothing of the player's. Drawn with
/// OpenGL as its picture is: with no screen, Windows may still give back a
/// window that is drawn without it.
class PlainColours : public QOpenGLWidget
{
public:
    PlainColours() { setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint); }

    /// Whether they come back from the screen, read as the player's window is.
    bool comeBack()
    {
        for (int tries = 0; tries < 10; ++tries) {   // a second for the system to show the window
            QTest::qWait(100);
            const QImage seen = screen()->grabWindow(winId()).toImage();
            bool all = !seen.isNull();
            for (int i = 0; i < 3 && all; ++i) {
                const QColor c = seen.pixelColor(seen.width() * (2 * i + 1) / 6, seen.height() / 2);
                const std::array<int, 3> levels{c.red(), c.green(), c.blue()};
                for (int channel = 0; channel < 3; ++channel)
                    all = all && (channel == i ? levels[size_t(channel)] > 150 : levels[size_t(channel)] < 100);
            }
            if (all)
                return true;
        }
        return false;
    }

protected:
    void paintGL() override
    {
        QOpenGLFunctions *gl = context()->functions();
        const QSize size = (QSizeF(this->size()) * devicePixelRatioF()).toSize();
        gl->glEnable(GL_SCISSOR_TEST);
        for (int i = 0; i < 3; ++i) {
            gl->glScissor(i * size.width() / 3, 0, size.width() / 3 + 1, size.height());
            gl->glClearColor(i == 0, i == 1, i == 2, 1);
            gl->glClear(GL_COLOR_BUFFER_BIT);
        }
        gl->glDisable(GL_SCISSOR_TEST);
    }
};

bool pixelsRequired()
{
    return qEnvironmentVariableIntValue("VP_REQUIRE_PIXELS") != 0;
}

} // namespace

/// Runs a helper and ends the test function if the helper failed or skipped
/// (QVERIFY and QSKIP inside a helper only leave the helper).
#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed() || m_stopped)                                               \
            return;                                                                                \
    } while (false)

class TestHdrColour : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        // As in main.cpp: mpv's renderer needs a 3.2 core profile on macOS.
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        QGuiApplication::setQuitOnLastWindowClosed(false);
        ownsettings::use(QStringLiteral("tst_hdr_colour"));
        // The controls fade in a quarter of the app's time, so the picture
        // is clear sooner.
        uitiming::setScaleForTests(0.25);

        // The screen's pixels, or mpv's own (see the top of this file).
#ifdef Q_OS_MACOS
        m_fromScreen = CGPreflightScreenCaptureAccess();
#endif
        if (qEnvironmentVariable("VP_HDR_GRAB") == QLatin1String("framebuffer"))
            m_fromScreen = false;
        qInfo("Measuring %s", m_fromScreen ? "the window's pixels on the screen"
                                           : "the picture mpv drew in the window (no screen grab: VP_HDR_GRAB, "
                                             "or no Screen Recording access on this Mac)");

        // The HDR pictures are compared with the SDR picture as this screen
        // shows it, measured the same way. On Linux and Windows a screen
        // grab gives the window's own pixels, so that is the picture the
        // clips hold (naturalColour checks it). Where the system converts a
        // grab to the display's colour space (macOS with a wide-gamut
        // display, possibly), both pictures go through the same conversion.
        STEP(openWindow());
        Measured sdr;
        STEP(playAndMeasure(QStringLiteral("hdr_sdr_control.mp4"), meantPicture(), sdr));
        m_reference = sdr.lab;
        m_sdrAsMeant = sdr;
        cleanup();
    }

    void cleanupTestCase()
    {
        uitiming::setScaleForTests(1.0);
        ownsettings::remove();
    }

    void cleanup()
    {
        m_video = nullptr;
        m_window.reset();
    }

    void naturalColour_data()
    {
        QTest::addColumn<QString>("file");
        // The control first: it proves the measurement (an SDR picture must
        // come out as it went in).
        QTest::newRow("SDR control") << QStringLiteral("hdr_sdr_control.mp4");
        QTest::newRow("HLG, as phones film") << QStringLiteral("hdr_hlg.mov");
        QTest::newRow("HDR10 (PQ)") << QStringLiteral("hdr_pq.mp4");
        QTest::newRow("Dolby Vision 8.4 (HLG base)") << QStringLiteral("hdr_dv84.mp4");
        QTest::newRow("Dolby Vision 5 (streaming)") << QStringLiteral("hdr_dv5.mp4");
        QTest::newRow("HDR10 that lost its colour tags") << QStringLiteral("hdr_pq_untagged.mkv");
        QTest::newRow("10-bit SDR without colour tags") << QStringLiteral("hdr_sdr10_untagged.mkv");
    }

    /// Each clip as the first file of a new window.
    void naturalColour()
    {
        QFETCH(QString, file);
        if (file == QLatin1String("hdr_sdr_control.mp4")) {
            // The measurement itself: an SDR picture comes out as it went
            // in (measured in initTestCase()).
            const QString why = file + QStringLiteral(": ") + describe(m_sdrAsMeant);
#ifdef Q_OS_MACOS
            // A grab may be in the display's colour space here (see
            // initTestCase()): reported, not judged.
            if (m_sdrAsMeant.meanDeltaE > 2.0 || m_sdrAsMeant.chromaShare < 0.97)
                qWarning("The screen grab is not the window's own pixels (colour-managed?): %s", qPrintable(why));
            return;
#endif
            QVERIFY2(m_sdrAsMeant.meanDeltaE <= 2.0, qPrintable(why));
            QVERIFY2(m_sdrAsMeant.chromaShare >= 0.97, qPrintable(why));
            return;
        }
        if (file == QLatin1String("hdr_dv5.mp4"))
            STEP(skipIfNoDolbyVisionRenderer());
        STEP(openWindow());
        if (file == QLatin1String("hdr_pq_untagged.mkv")) {
            STEP(skipIfColoursStayAsFirstShown());
            STEP(skipIfNoHdrDataFilter());
        }
        STEP(playAndCheck(file));
    }

    /// A folder of phone videos mixes HLG (iPhone) and HDR10 (many Android
    /// phones): each file in turn, in one window, keeps natural colour.
    void naturalColourFromFileToFile()
    {
        STEP(openWindow());
        STEP(skipIfColoursStayAsFirstShown());
        // The HDR10 file without tags gets its colours for itself alone: the
        // SDR files after it, tagged or not, are shown as SDR again. An mpv
        // that refuses its colour filter (before 0.41) plays the rest.
        const bool untaggedHdr = !mpvBefore(41);
        if (!untaggedHdr)
            qInfo("mpv before 0.41 refuses the colour filter for HDR10 without tags: that clip is left out");
        for (const QString &file : {QStringLiteral("hdr_hlg.mov"), QStringLiteral("hdr_pq.mp4"),
                                    QStringLiteral("hdr_dv84.mp4"), QStringLiteral("hdr_sdr_control.mp4"),
                                    QStringLiteral("hdr_pq.mp4"), QStringLiteral("hdr_hlg.mov"),
                                    QStringLiteral("hdr_pq_untagged.mkv"), QStringLiteral("hdr_sdr_control.mp4"),
                                    QStringLiteral("hdr_pq_untagged.mkv"), QStringLiteral("hdr_sdr10_untagged.mkv")}) {
            if (file == QLatin1String("hdr_pq_untagged.mkv") && !untaggedHdr)
                continue;
            STEP(playAndCheck(file));
        }
    }

private:
    void stop()
    {
        m_stopped = true;
    }

    /// libmpv before 0.38 keeps the colours it first showed a file's picture
    /// with when only the colours change (same size and pixel format):
    /// mpv's player/video.c left colour out of its "reconfigure the video
    /// output" test until 0.38. So there the next file keeps the last one's
    /// colours, and an HDR10 file without tags keeps the SDR colours mpv
    /// first assumed, although the app gives it its own a moment later.
    /// Ubuntu 24.04 (Linux CI) has 0.37; the Windows and macOS builds have
    /// newer.
    /// Dolby Vision profile 5 needs mpv's gpu-next renderer (libplacebo
    /// applies the Dolby Vision metadata); its old gpu renderer shows the
    /// IPT picture as it is, green and purple. libmpv's render API draws
    /// with gpu-next by default from client API 2.7 on (mpv after 0.42:
    /// the Windows and macOS builds); with an older libmpv (Linux CI, a
    /// Homebrew mpv 0.42) only gpu.
    void skipIfNoDolbyVisionRenderer()
    {
        const unsigned long api = mpv_client_api_version();
        if (api < MPV_MAKE_VERSION(2, 7)) {
            const QByteArray why = QByteArrayLiteral("libmpv client API ") + QByteArray::number(qulonglong(api >> 16))
                                   + '.' + QByteArray::number(qulonglong(api & 0xffff))
                                   + " draws with mpv's gpu renderer, which can't apply Dolby Vision (gpu-next "
                                     "from client API 2.7)";
            stop();   // ends the test function too (STEP)
            VP_SKIP(why.constData());
        }
    }

    /// Whether the window's libmpv is a 0.x older than 0.`minor` (an
    /// unknown version is taken as new, as the app does).
    bool mpvBefore(int minor) const
    {
        const QString version = m_window->player()->getMpvProperty(QStringLiteral("mpv-version")).toString();
        const QRegularExpressionMatch v = QRegularExpression(QStringLiteral("(\\d+)\\.(\\d+)")).match(version);
        return v.hasMatch() && v.captured(1).toInt() == 0 && v.captured(2).toInt() < minor;
    }

    void skipIfColoursStayAsFirstShown()
    {
        if (mpvBefore(38)) {
            const QByteArray why = m_window->player()->getMpvProperty(QStringLiteral("mpv-version")).toString().toUtf8()
                                   + " keeps the colours it first showed when only they change (fixed in mpv 0.38)";
            stop();   // ends the test function too (STEP)
            VP_SKIP(why.constData());
        }
    }

    /// mpv's "format" filter takes the HDR data that the app gives an HDR10
    /// file without colour tags (min-luma, max-luma, max_cll, max_fall) from
    /// 0.41 on; older mpv refuses the filter, so the app sets none
    /// (playback::formatFilterTakesHdrData()) and mpv shows its SDR guess.
    void skipIfNoHdrDataFilter()
    {
        if (mpvBefore(41)) {
            const QByteArray why = m_window->player()->getMpvProperty(QStringLiteral("mpv-version")).toString().toUtf8()
                                   + " refuses the colour filter for HDR10 without tags (its HDR data options came "
                                     "with mpv 0.41)";
            stop();   // ends the test function too (STEP)
            VP_SKIP(why.constData());
        }
    }

    void openWindow()
    {
        m_stopped = false;
        m_window = std::make_unique<MainWindow>();
        MpvPlayer *player = m_window->player();
        // Only what a test needs: no sound, and each 1 s clip kept on
        // screen. Every drawing setting stays the app's own (no
        // gpu-dumb-mode here: the app picks that itself, as it does for
        // people, MpvVideoWidget.cpp).
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        // VP_HDR_MPV="name=value;...": other settings of mpv's, to compare.
        for (const QString &setting : qEnvironmentVariable("VP_HDR_MPV").split(QLatin1Char(';'), Qt::SkipEmptyParts))
            player->setMpvProperty(setting.section(QLatin1Char('='), 0, 0), setting.section(QLatin1Char('='), 1));
        // Shorter on Linux CI (ShortWindow.h): tone mapping is the most work
        // a picture takes there, and the patches measure the same smaller.
        if (shortwindow::height() > 0) {
            shortwindow::apply(m_window.get());
            m_window->show();
        } else {
            m_window->showRestored();
        }
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        m_video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(m_video);
        QTRY_VERIFY_WITH_TIMEOUT(m_video->isReady() || m_video->hasFailed(), 10000);
        if (!m_video->isReady()) {
            stop();
            if (pixelsRequired())
                QFAIL("No OpenGL here, and VP_REQUIRE_PIXELS is set");
            VP_SKIP("No OpenGL here: the window can't show video");
        }
    }

    /// Plays `file` (a clip of tests/data/make_hdr_clips.py) and checks
    /// the picture on the screen against the SDR picture.
    void playAndCheck(const QString &file)
    {
        Measured m;
        STEP(playAndMeasure(file, m_reference, m));
        const QString why = file + QStringLiteral(": ") + describe(m);
        if (isSdr(file)) {
            // An SDR picture is shown as it is.
            QVERIFY2(m.meanDeltaE <= 2.0, qPrintable(why));
            QVERIFY2(m.chromaShare >= 0.97, qPrintable(why));
            return;
        }
        // Natural: close to the picture, colours not greyed out. A player
        // that shows HDR as if it were SDR, or sends the screen HDR's own
        // signal, misses both by far (colourfulness 39-72 %, difference
        // 7-27); one whose curve compresses too hard, by less (80 %, 9).
        // gpu-next measuring each frame's brightness, as on an NVIDIA card,
        // shows 85 % (84.6 to 86) and 6.0, by design (docs/hdr.md).
        QVERIFY2(m.meanDeltaE <= 7.5, qPrintable(why));
        QVERIFY2(m.chromaShare >= 0.83, qPrintable(why));
        // Not dim: white (HDR's reference white) near the screen's white.
        QVERIFY2(m.lab[White].L >= 80, qPrintable(why));
        // Black stays black; dark grey is not lifted (a washed-out picture's is).
        QVERIFY2(m.lab[Black].L <= 3, qPrintable(why));
        QVERIFY2(m.lab[DarkGrey].L <= 30, qPrintable(why));
        // Highlights keep their detail: 400 and 1000 cd/m2 brighter than
        // white and than each other (clipped, they are one flat white: both
        // steps exactly 0). A tone curve without frame measuring (the Mac's
        // OpenGL) puts 1000 cd/m2 at the screen's white and 400 just below
        // it: L* 98.3 against 100, pixel values 250 against 255. So the
        // second step's limit is small; clipped highlights (0) still fail it.
        QVERIFY2(m.lab[Bright].L - m.lab[White].L >= 3, qPrintable(why));
        QVERIFY2(m.lab[Peak].L - m.lab[Bright].L >= 0.5, qPrintable(why));
    }

    /// Fails with NO SCREEN if the screen gives back plain colours no better
    /// than it gave the picture: then that says nothing about the player.
    void checkTheScreen()
    {
        PlainColours plain;
        plain.setGeometry(QRect(m_window->geometry().center() - QPoint(150, 50), QSize(300, 100)));
        plain.show();
        // (Not QVERIFY: with no screen, the system may never say it is shown.)
        const bool exposed = QTest::qWaitForWindowExposed(&plain, 2000);
        if (!plain.comeBack())
            QFAIL(qPrintable(QStringLiteral("NO SCREEN: this computer's screen shows nothing (no monitor, or it is off "
                                            "or locked). Plain colours didn't come back from it either%1, so the "
                                            "player's colours were not measured")
                                 .arg(exposed ? QString() : QStringLiteral(" (the system never showed them)"))));
    }

    /// Plays `file` and measures the picture on the screen against `reference`.
    void playAndMeasure(const QString &file, const Picture &reference, Measured &m)
    {
        const QString path = kData + QLatin1Char('/') + file;
        QVERIFY2(QFileInfo::exists(path), qPrintable(path));
        MpvPlayer *player = m_window->player();
        m_window->openFiles({path});
        QTRY_COMPARE_WITH_TIMEOUT(QFileInfo(player->currentFile()).fileName(), file, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), QSize(320, 180), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled(), 10000);

        // The pointer off the window, so the controls fade and leave the
        // whole picture in view. (mpv's own picture has no controls on it:
        // then the pointer stays where it is.)
        if (m_fromScreen) {
            const QRect frame = m_window->frameGeometry();
            const QRect screen = m_window->screen()->geometry();
            for (const QPoint &corner : {screen.bottomRight(), screen.topLeft(), screen.bottomLeft(), screen.topRight()}) {
                if (!frame.contains(corner)) {
                    QCursor::setPos(m_window->screen(), corner);
                    break;
                }
            }
            QTRY_VERIFY_WITH_TIMEOUT(!m_window->controlsShown(), 6000);
        }
        // The fade itself, and a few rounds of the clip, so the new file's
        // picture is up and mpv's measure of its brightness (HDR peak
        // detection) has settled.
        QTest::qWait(1500);

        // The picture as the screen shows it: the window's pixels from the
        // display; else mpv's own framebuffer, the video area alone.
        const qreal dpr = m_window->devicePixelRatioF();
        const QRect videoArea(m_fromScreen ? (QPointF(m_video->mapTo(m_window.get(), QPoint(0, 0))) * dpr).toPoint()
                                           : QPoint(0, 0),
                              (QSizeF(m_video->size()) * dpr).toSize());
        // mpv fits the 16:9 picture in the middle of its area.
        const QSize pictureSize = QSize(320, 180).scaled(videoArea.size(), Qt::KeepAspectRatio);
        const QRect picture(videoArea.topLeft()
                                + QPoint((videoArea.width() - pictureSize.width()) / 2,
                                         (videoArea.height() - pictureSize.height()) / 2),
                            pictureSize);
        const QImage img = (m_fromScreen ? m_window->screen()->grabWindow(m_window->winId()).toImage()
                                         : m_video->grabFramebuffer())
                               .convertToFormat(QImage::Format_RGB32);
        if (m_fromScreen && !img.rect().contains(picture))
            STEP(checkTheScreen());
        QVERIFY2(img.rect().contains(picture), m_fromScreen ? "the window's picture is not on the screen"
                                                            : "the picture is not in mpv's framebuffer");
        m = measure(img, picture, reference);
        if (m_fromScreen && allAlike(m))
            STEP(checkTheScreen());
        if (m.lab[White].L < 5 && m.lab[Peak].L < 5) {
            // Nothing drawn at all (no picture is that dark in its whites).
            stop();
            if (pixelsRequired())
                QFAIL("mpv draws no picture here, and VP_REQUIRE_PIXELS is set");
            VP_SKIP("mpv draws no picture here (software OpenGL?)");
        }
        qInfo("%s: %s", qPrintable(file), qPrintable(describe(m)));
        // VP_HDR_SHOTS=<folder>: keep each measured picture there.
        if (qEnvironmentVariableIsSet("VP_HDR_SHOTS"))
            img.copy(picture).save(qEnvironmentVariable("VP_HDR_SHOTS") + QLatin1Char('/') + file + QStringLiteral(".png"));
        STEP(checkDeclaredColours(file));
    }

    /// mpv shows `file` with the colours the file declares: the transfer
    /// (HLG, PQ or SDR), the primaries, the YCbCr matrix and the range, as
    /// mpv reports them for the picture it draws (video-out-params: after any
    /// filter). A wrong matrix moves colours only a little on screen (cyan's
    /// hue by about 4 degrees, less than the right pictures of two renderers
    /// differ), and a wrong range passes on a Mac (where the SDR control is
    /// not judged), so the measured picture can't tell them apart; this can.
    void checkDeclaredColours(const QString &file)
    {
        const auto it = std::find_if(kDeclared.begin(), kDeclared.end(),
                                     [&](const Declared &d) { return file == QLatin1String(d.file); });
        QVERIFY2(it != kDeclared.end(), qPrintable(file));
        MpvPlayer *player = m_window->player();
        const auto param = [&](const char *name) {
            return player->getMpvProperty(QStringLiteral("video-out-params/") + QLatin1String(name)).toString();
        };
        const QString shown = QStringLiteral("%1/%2/%3/%4").arg(param("gamma"), param("primaries"),
                                                                 param("colormatrix"), param("colorlevels"));
        const QString declared = QStringLiteral("%1/%2/%3/%4").arg(QLatin1String(it->gamma), QLatin1String(it->primaries),
                                                                    QLatin1String(it->matrix), QLatin1String(it->levels));
        qInfo("%s: mpv shows it as %s (transfer/primaries/matrix/range)", qPrintable(file), qPrintable(shown));
        QVERIFY2(shown == declared, qPrintable(file + QStringLiteral(": mpv shows it as ") + shown
                                               + QStringLiteral(", the file declares ") + declared));
    }

    std::unique_ptr<MainWindow> m_window;
    MpvVideoWidget *m_video = nullptr;
    bool m_stopped = false;
    bool m_fromScreen = true;               // measure the screen's pixels (else mpv's framebuffer)
    Picture m_reference = meantPicture();   // the SDR picture as this screen shows it
    Measured m_sdrAsMeant;                  // ... against the picture the clip holds
};

QTEST_MAIN(TestHdrColour)
#include "tst_hdr_colour.moc"
