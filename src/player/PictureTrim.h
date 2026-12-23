#pragma once

#include "player/BarProbe.h"
#include "sizing/BlackBars.h"

#include <QMargins>
#include <QObject>
#include <QRect>
#include <QSize>
#include <QTimer>

class MpvPlayer;

/// The Fit button's trim of black bars burnt into the picture
/// (docs/sizing.md, "Bars inside the picture"): a 2.39:1 film stored in a
/// 16:9 frame with black above and below it, a 4:3 show with black at its
/// sides. Fit makes the window fit the picture itself, not the frame.
///
/// Only the Fit button trims, never the opening of a file nor the automatic
/// Fit (WindowSizer::setAutoFit()): a file shows as stored until the button
/// is pressed. The first press for a file looks for bars in
/// frames from across it (BarProbe, blackbars::decide()), which takes a
/// moment (0.2 s for a 1080p film to 2 s for a 4K one, measured; up to 4 s
/// on a computer too busy to give enough frames in 2 s, or for a short clip
/// with few keyframes), then
/// crops them off with mpv's video-crop (MpvPlayer::setPictureTrim()), and
/// ready() says when mpv shows the cropped picture and has said its new
/// size, for Fit to size the window to. Later presses for the same file
/// use what was found. The trim stays while that file plays (the window
/// resized, full screen and back), until the Fit is undone (takeOff()) or
/// another file starts (MpvPlayer::setPictureTrim()).
///
/// A file that asks for a crop of its own (MpvPlayer::videoCrop(), like
/// an MKV's PixelCrop) is not trimmed: it shows as its crop has it. Nor is
/// a VR video's flat view (MpvPlayer::isVrViewOn()), whose video-crop is the
/// view's; turned on or off, what was found is forgotten.
///
/// If the file's frames change size while it plays (a TV recording, a
/// joined file), the trim comes off: it was found in the other frames.
///
/// While the file plays on (not after it has ended or stopped), a second
/// round looks at more frames; if one
/// shows picture inside a bar (a film whose bars change, like the IMAX
/// scenes of some films), the trim is made smaller or taken off at once,
/// so nothing of the picture stays cut off. The window keeps its size then,
/// as for any change of picture (rule 1). A smaller trim that would show
/// again only the rows or columns cut beyond the bars as a margin (no more
/// than blackbars::kEdgeMargin on any side: an encoder's uneven edge row)
/// is not shown: the trim in force stays (blackbars::withinEdgeMargin()),
/// as it would only bring back a thin black line. Where no margin was cut
/// (subtitles burnt into a bar), every smaller trim is shown.
class PictureTrim : public QObject
{
    Q_OBJECT
public:
    /// The longest wait for the look's first round: past it, Fit goes on
    /// without a trim (a drive that stopped answering).
    static constexpr int kLookWaitMs = BarProbe::kFirstRoundLongestMs + 3000;
    /// The longest wait for mpv to show the cropped picture.
    static constexpr int kCropWaitMs = 2000;

    explicit PictureTrim(MpvPlayer *player, QObject *parent = nullptr);

    /// Fit was pressed. True if the picture is ready to be fitted now: the
    /// file was looked at before (and trimmed if it has bars), or there is
    /// nothing to look at (no picture, not a local file, a crop of the
    /// file's own). Else the look
    /// starts, or is still running, and ready() comes once the picture
    /// shows as it will be fitted, or dropped() if the file ended or
    /// another one started meanwhile.
    bool prepare();
    /// A look, or a wait for mpv's cropped picture, is running.
    bool isPreparing() const { return m_state != State::Idle; }
    /// Rows and columns cut off each side of the frames of the file
    /// playing now, in their stored pixels; none if none.
    QMargins trim() const;
    /// What the newest look found, for the file playing now (none before
    /// Fit was pressed for it). Its trim can be smaller than trim() by up
    /// to blackbars::kEdgeMargin a side: such a change is not shown.
    const blackbars::Decision &decision() const { return m_decision; }
    /// The Fit was undone (WindowSizer::undoFit()): the picture shows whole
    /// again, and nothing more is looked at. What was found is forgotten:
    /// Fit pressed after this looks again.
    void takeOff();
    /// The file playing was asked for once more, to play on from where its
    /// disk stopped (ReadStops.h): as it opens it is trimmed as it was.
    void keepForOpeningAgain();
    /// The look's second round still runs (it may make the trim smaller).
    bool isStillLooking() const { return m_probe.isRunning(); }

signals:
    void ready();
    void dropped();
    /// While the file plays: the second round found picture inside a bar,
    /// or the frames changed size, and the trim is now smaller, or none.
    void trimChanged();

private:
    enum class State { Idle, Looking, Cropping };

    bool sameFile() const;
    void forget();
    void drop(const char *why);
    void onDecided(const blackbars::Decision &decision);
    void onRevised(const blackbars::Decision &decision);
    /// Shows the frames less `decision`'s trim; true if that changes the
    /// crop in force.
    bool apply(const blackbars::Decision &decision);
    void onVideoSize(const QSize &size);
    void putBack();
    void finishPreparing(const char *how);

    MpvPlayer *m_player;
    BarProbe m_probe;
    State m_state = State::Idle;
    quint64 m_generation = 0;     // MpvPlayer::fileGeneration() of the file looked at
    quint64 m_load = 0;           // MpvPlayer::loadSerial() then
    bool m_looked = false;        // decided for that file
    blackbars::Decision m_decision;
    blackbars::Decision m_shown;  // the decision whose trim is in force
    QSize m_frameSize;            // the frames then
    QRect m_applied;              // the trim's crop in force, null if none
    QSize m_sizeBefore;           // the picture's size before the crop
    QRect m_takenOff;             // the crop that takeOff() took off this file
    struct {
        QString path;             // empty: none
        blackbars::Decision shown;
        QSize frameSize;
    } m_again;                    // keepForOpeningAgain(), until it has opened
    QTimer m_lookTimer;
    QTimer m_cropTimer;
};
