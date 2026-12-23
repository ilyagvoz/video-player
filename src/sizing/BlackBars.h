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
///    fades and black frames never make a bar larger than in the others).
///    In a short clip a few dark specks next to the picture are no picture
///    (Rules);
///  - each bar must be at black level, well below the noise of a dark
///    picture: no pixel of it above kBlackMax, on average kBlackMean;
///  - the picture must reach right up to the bar, clearly bright, in at
///    least kMinTouching different frames: a hard edge the film keeps
///    coming back to, not the edge of a dark area that moves with the scene;
///  - bars come in pairs: above and below the picture, or at both its
///    sides, with the picture's straight edges about as far in from the
///    frame's edges on both (kMatchedShare). Black on one side only, or
///    much more on one side than on the other, is part of the scene: a
///    night sky over a lit street, a dark ground. A bar on one side that
///    the other rules keep (subtitles often in it) keeps its pair too;
///  - the picture next to the bars changes between the frames looked at,
///    which come from across the whole file: kMinPictures different ones
///    (kBandChange) at least, as a film cuts from shot to shot. A camera
///    that stands still on a scene with black around it (a painting on a
///    dark wall, a night view) shows the same edge in every frame, and is
///    left whole, however long the black stays. In a short clip, pictures
///    that differ only in brightness are the same one (Rules);
///  - a frame whose picture reaches into a bar (an IMAX scene of a film
///    whose bars change) makes that bar smaller, or none;
///  - with too few frames that show anything (kMinInformative), or frames
///    of different sizes, nothing is trimmed.
///
/// So a film whose bars are uneven by more than kMatchedShare allows, one
/// with a logo or coloured subtitles that keep one bar from counting, or a
/// clip of one still shot, keeps its bars: when unsure, nothing is trimmed.
/// (Flat black, with no grain, was tried as a rule too: after compression a
/// dark wall's grain and a bar's black near the picture's edge vary about
/// as much, a spread of 0.6 against 0.7 luma in the clips measured, so it
/// doesn't tell them apart.)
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
/// How far a hard-compressed picture spills into a bar (rows or columns): an
/// encoder works in blocks, mostly of 8, and leaves specks, none brighter
/// than kBright, in the part of the bar that shares one with the picture.
constexpr int kSpill = 8;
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
/// Bars come in pairs: where the picture's straight edge lies on one side
/// (rows or columns from the frame's edge) is at least this share of where
/// it lies on the other, or within kMatchedSlack of it.
constexpr double kMatchedShare = 0.5;
constexpr int kMatchedSlack = 8;
/// The picture next to a bar: the kBandLines rows or columns inside its
/// edge, as the mean luma of each of kBandParts equal parts along them.
constexpr int kBandLines = 8;
constexpr int kBandParts = 16;
/// Two frames show different pictures next to a bar when their bands'
/// parts are this far apart on average. A still camera's frames differ by
/// grain and noise only (under 1 measured); a film's shots by tens.
constexpr int kBandChange = 4;
/// Different pictures next to each bar, among the frames looked at, for a
/// trim: a film cuts from shot to shot.
constexpr int kMinPictures = 3;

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
    /// The same to the first one with any pixel above kBright.
    QMargins bright;
    /// The most pixels of clear picture in a row or column at the edge of
    /// `content` (its first kEdgeTolerance + 1), per side: a film's edge
    /// is clear picture nearly all across, subtitles are not.
    QMargins edge;
    /// Rows or columns from each edge to the first one with clear picture
    /// straight across (in at least 1/kWideEdge of it): where the film's
    /// own edge is, past subtitles or a logo in a bar. The frame's height
    /// or width if none has.
    QMargins wide;
    /// Each row's mean luma in kBandParts equal parts along it, row by row
    /// (height x kBandParts), and each column's likewise, column by column
    /// (width x kBandParts): what the picture next to a bar looks like.
    QVector<quint8> rowParts;
    QVector<quint8> colParts;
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

/// What differs for frames of a short clip, fractions of a second apart,
/// from keyframes of a film.
struct Rules
{
    /// Many frames of one clip: some have specks of picture spilt into a bar
    /// by the encoder (kSpill). Specks in fewer than half of them don't end
    /// a bar; a single pixel above kBright (the tail of a letter in a
    /// subtitle) does.
    bool specksAreNoPicture = false;
    /// A fade from or to black, or a light going on, can take up a good part
    /// of a clip, and makes one still picture look like several: pictures
    /// next to a bar that differ only in how bright they are count as one.
    bool brightnessIsNoChange = false;
};

/// Applies the rules to `frames` (in any order; repeated frames count once).
Decision decide(const QVector<FrameScan> &frames, const Rules &rules = Rules());

/// False once each side has a frame among `frames` with less than kMinBar
/// black rows or columns at it: a bar is black in every frame, so no frame
/// more can make one, and decide() trims nothing however many come.
bool barsStillPossible(const QVector<FrameScan> &frames);

/// `later` (more frames) never trims more than `earlier` did on any side:
/// once the picture is shown with a trim, more frames may only find that
/// the picture reaches further. The smaller trim of the two on each side.
Decision atMost(const Decision &later, const Decision &earlier);

/// A later trim that may be left unshown: on every side, `later` still cuts
/// all of the bar `inForce` found, and gives back at most the kEdgeMargin
/// rows or columns cut beyond it (inForce.bars <= later <= inForce.trim),
/// and it still trims. What it would show again is only that margin: the
/// encoder's uneven edge row or two that a later frame lets through. Shown,
/// it would leave the window, which keeps its size, with a line of black on
/// two sides (docs/sizing.md, "Bars that change"), so the trim in force
/// stays. Where no margin was cut (subtitles burnt into a bar), any smaller
/// trim is picture, and is shown; so is one that cuts less than a bar on
/// any side (more than the margin), or none.
bool withinEdgeMargin(const QMargins &later, const Decision &inForce);

} // namespace blackbars
