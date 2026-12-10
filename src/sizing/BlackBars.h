#pragma once

#include <QMargins>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>
#include <QtGlobal>

/// Black bars burnt into a video's picture: a 2.39:1 film stored in a 16:9
/// frame with black rows above and below it (letterbox), a 4:3 show with
/// black columns at its sides (pillarbox). The Fit button trims them, so
/// the window fits the picture itself (docs/sizing.md, "Bars inside the
/// picture").
///
/// Trimming something that is picture would cut away part of the film, so
/// the rules are cautious, and leave the picture as it is whenever a sample
/// of frames from across the file doesn't show bars for certain:
///  - a bar is only what is black in every frame looked at (dark scenes,
///    fades and black frames never make a bar larger than in the others);
///  - each bar must be at black level, well below the noise of a dark
///    picture: no pixel of it above kBlackMax, on average kBlackMean;
///  - the picture must reach right up to the bar, clearly bright, in at
///    least kMinTouching different frames: a hard edge the film keeps
///    coming back to, not the edge of a dark area that moves with the scene;
///  - a frame whose picture reaches into a bar (an IMAX scene of a film
///    whose bars change) makes that bar smaller, or none;
///  - with too few frames that show anything (kMinInformative), or frames
///    of different sizes, nothing is trimmed.
///
/// Pure functions on pixels, so they are proven by unit tests
/// (tests/tst_black_bars.cpp); src/player/BarProbe.h feeds them frames
/// from the file.
namespace blackbars {

/// Luma (0-255, black 0) at or below which a pixel can be part of a bar.
/// Bars in films are stored black (luma 0-2 after conversion); the darkest
/// picture, with its noise and grain, goes above this.
constexpr int kBlackMax = 20;
/// A bar row's or column's average luma is at most this.
constexpr int kBlackMean = 6;
/// Luma above which a pixel is clearly picture.
constexpr int kBright = 48;
/// A row or column shows clear picture when at least this share of its
/// pixels (1/kBrightShare), and at least kMinBrightPixels, are above kBright.
constexpr int kBrightShare = 64;
constexpr int kMinBrightPixels = 4;
/// Clear picture must begin at most this many rows or columns inside a bar
/// for a frame to count as reaching it (a soft or dimmed edge row or two).
constexpr int kEdgeTolerance = 3;
/// Frames that must reach a bar before it is trimmed.
constexpr int kMinTouching = 3;
/// Different frames that show clear picture somewhere, needed at all.
constexpr int kMinInformative = 4;
/// Bars thinner than this (rows or columns) are left alone.
constexpr int kMinBar = 2;
/// Rows or columns cut beyond each bar found. mpv's renderer samples a few
/// pixels around each one it draws, so a crop right at the bar's edge
/// leaves a dark line where the black next to it is mixed in (measured: the
/// edge row 30 % darker with bilinear scaling). Two more hide it, as well
/// as the encoder's darker edge row a bar often has. Only where the picture
/// meets the bar in a straight edge across the frame (kWideEdge): where
/// what reaches a bar is narrower, like subtitles burnt into it, nothing of
/// it is cut, and a darker line under the text doesn't show.
constexpr int kEdgeMargin = 2;
/// An edge is straight across when, in a frame that reaches the bar, a row
/// or column next to it has clear picture in at least 1/kWideEdge of it.
constexpr int kWideEdge = 2;
/// What is left must be at least this share of the frame on each axis:
/// bars wider than that are more likely a dark film than a picture.
constexpr double kMinPictureShare = 0.25;

/// One frame, as the rules need it. In stored pixels (before any crop,
/// rotation or pixel-shape correction).
struct FrameScan
{
    QSize size;
    /// Rows from the top and bottom, columns from the left and right, that
    /// are black for certain (kBlackMax, kBlackMean). The frame's whole
    /// height or width if all of it is.
    QMargins black;
    /// Rows or columns from each edge to the first one with clear picture
    /// (kBright, kBrightShare). The frame's height or width if none has.
    QMargins content;
    /// The most pixels of clear picture in a row or column at the edge of
    /// `content` (its first kEdgeTolerance + 1), per side: a film's edge
    /// is clear picture nearly all across, subtitles are not.
    QMargins edge;
    /// Some row has clear picture: false for a black or nearly black frame
    /// (a fade, a dark moment), which shows nothing about the bars.
    bool informative = false;
    /// Tells frames apart: a keyframe seek can land on the frame an earlier
    /// one did, and a still picture is the same frame everywhere. Counted
    /// once: frames with the same signature and the same edges above. (A
    /// signature samples a grid, so two frames that differ only between its
    /// points, as by a line of subtitles, share it; their edges tell them
    /// apart.)
    quint64 signature = 0;
};

/// Scans a frame in mpv's "bgr0" layout (mpv's screenshot-raw; QImage's
/// Format_RGB32 on little-endian machines is the same): 4 bytes a pixel,
/// blue, green, red, unused. Luma by Rec. 709's weights.
FrameScan scanBgr0(const uchar *data, int width, int height, int stride);

/// What to trim, from the frames scanned.
struct Decision
{
    /// The frame size the decision is for; empty if no frames.
    QSize frameSize;
    /// The bars found, per side; none where there is none for certain.
    QMargins bars;
    /// What to cut on each side: a bar, and kEdgeMargin where the picture
    /// meets it in a straight edge; 0 elsewhere.
    QMargins trim;
    /// Frames scanned, and those of them that showed clear picture (each
    /// different frame once).
    int frames = 0;
    int informative = 0;
    /// Why, in a few words, for the log.
    QString why;

    bool trims() const { return !trim.isNull(); }
    /// The part of the frame to show: the frame less `trim`.
    QRect picture() const { return QRect(QPoint(0, 0), frameSize).marginsRemoved(trim); }
};

/// Applies the rules to `frames` (in any order; repeated frames count once).
Decision decide(const QVector<FrameScan> &frames);

/// `later` (more frames) never trims more than `earlier` did on any side:
/// once the picture is shown with a trim, more frames may only find that
/// the picture reaches further. The smaller trim of the two on each side.
Decision atMost(const Decision &later, const Decision &earlier);

} // namespace blackbars
