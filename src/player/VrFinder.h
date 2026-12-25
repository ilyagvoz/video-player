#pragma once

#include "player/VrView.h"

#include <QHash>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QVector>

class MpvPlayer;
struct mpv_handle;
struct mpv_event;

/// Finds a VR video that says so nowhere, neither in its container nor in
/// its name, by its pictures (docs/vr.md, "By its pictures"): two eyes'
/// pictures side by side are the same scene twice, moved a little by its
/// depth, which no ordinary film's two halves are.
namespace vrview {

/// What one picture of a file says: two square halves, `half` pixels a side.
struct EyesSeen {
    double alike = 0;       ///< how well the left half's detail is found again in the right (0 to 1)
    int detail = 0;         ///< the blocks of the left half with detail found in one place only (of kBlocks)
    bool darkCorners = false;   ///< black outside each half's circle, as around a lens's picture
    bool litRim = false;    ///< picture just inside that circle, near the corners
    /// Whether it goes on across its middle, or from its right edge to its
    /// left, as one picture of a whole sphere does; or is cut at both, as two
    /// pictures side by side are.
    enum class Joins { Unsaid, GoOn, Cut } joins = Joins::Unsaid;
    /// How much more it steps than beside: across its middle, round from its
    /// right edge to its left, and from its upper half to its lower. About 1
    /// where it goes on; below 0 where it doesn't say.
    double middleStep = -1, roundStep = -1, halfwayStep = -1;
    /// `alike` and `detail` of its upper half and its lower one.
    double alikeBelow = 0;
    int detailBelow = 0;
    bool informative() const { return detail >= kEnoughDetail; }
    static constexpr int kBlocks = 64, kEnoughDetail = 12;
};
/// Reads one picture of 2 x `half` by `half` pixels, B, G, R and a spare byte each.
EyesSeen eyesIn(const uchar *bgr0, int half, qsizetype bytesPerLine);

/// The layout `seen` shows (in frames of `frame`): VR180 or a lens's, side
/// by side; None if they show no two eyes. `sure`: more pictures wouldn't
/// change it.
Layout layoutSeen(const QVector<EyesSeen> &seen, const QSize &frame, bool *sure = nullptr);

/// The layout `seen` shows (in frames of `frame`) once the viewer has said
/// that they are VR: 2:1 frames two eyes' halves side by side, one whole sphere
/// or two squeezed one above the other; 16:9 frames these, squeezed, or
/// YouTube's cube map; 4:3 frames YouTube's VR180; 1:1 frames, whose upper half
/// was seen as the left one, two whole spheres one above the other or one eye's
/// half. None if they don't say.
Layout askedLayoutSeen(const QVector<EyesSeen> &seen, const QSize &frame);

/// What the container of `path` says of its picture has been read (as the
/// file opens, on any thread): `spoke` if it calls it flat, or VR of any
/// kind, a mesh the flat view can't show among them.
void noteContainersWord(const QString &path, bool spoke);
bool containerSpoke(const QString &path);

/// The flat view that `path` says itself it has, by its container and its
/// name (decide()), whatever the viewer chose: noted each time it opens (on
/// any thread), None too. V shows it so (VrFinder::flatView()) where the
/// viewer's choice had it open as stored.
void noteOwnLayout(const QString &path, const Layout &own);
Layout ownLayout(const QString &path);

/// The viewer chose how to see `path` (the V key), whose frames are
/// `stored` in size as the file keeps them (before any crop, not turned):
/// its flat view as `shown`, or as stored (None). That stands each time the
/// file opens again while the player runs, over what its container, its
/// name or its pictures say (LocalStreams.cpp, VrFinder), as long as its
/// frames are still that size: a file of another size at that path is
/// another file, put in its place, and opens as it says itself. Not kept
/// once the player quits, as nothing else is kept of a file.
void noteViewersChoice(const QString &path, const QSize &stored, const Layout &shown);
/// Whether the viewer chose how to see `path`, for frames of any size.
bool viewerChose(const QString &path);
/// What the viewer chose for `path` with frames of `stored`, in `shown`;
/// false if nothing, or if it was for frames of another size.
bool viewersChoice(const QString &path, const QSize &stored, Layout *shown);
/// The flat view `path` opens with, its frames `stored` and `frame` as they
/// leave its crop: the viewer's choice for it, if any, else what its
/// container and name say (decide()).
Layout opensWith(const Metadata &metadata, const QString &path, const QSize &stored, const QSize &frame);
/// For tests: every choice forgotten, as when the player starts.
void forgetViewersChoices();

} // namespace vrview

/// Looks at each file that opens without a flat view though its frame has
/// the shape two eyes side by side have (2:1) and a VR video's size, with
/// an mpv core of its own that decodes a few keyframes, small (as
/// BarProbe). found() if they are two eyes', while the file still plays.
/// And at a file that the viewer asks for the flat view of (flatView()).
class VrFinder : public QObject
{
    Q_OBJECT
public:
    /// The least height looked at: VR180 is sold from 3400x1700 up; films of
    /// 2.00:1 are 3840x1920 at most, and mostly smaller.
    static constexpr int kLeastHeight = 1400;
    static constexpr int kPictures = 7;
    static constexpr int kHalf = 128;
    /// The look ends after this long, with what it has seen. An external
    /// disk that slept needs 10 s and more for its first answers, with the
    /// player reading the same file beside this: a 6K file on one gave no
    /// picture in 8 s, and all it needed in 0.9 s once awake.
    static constexpr int kLongestMs = 45000;

    explicit VrFinder(MpvPlayer *player, QObject *parent = nullptr);
    ~VrFinder() override;

    /// For tests, whose sample clips are small.
    void setLeastHeight(int height) { m_leastHeight = height; }
    /// For tests: the time a look that V waits for has, in place of the
    /// app's kLongestAskedMs, so that a slow machine doesn't decide what is seen.
    void setLongestAsked(int ms) { m_longestAskedMs = ms; }
    int longestAsked() const { return m_longestAskedMs; }
    /// For tests: a file's pictures are being looked at now.
    bool isLooking() const { return m_mpv; }

    /// The viewer asked for the flat view (V) of the file playing now, which
    /// didn't open in one: how to show it, by what the file says itself
    /// (vrview::ownLayout()), by its name, else by its pictures where its
    /// shape can be two kinds of VR (docs/vr.md, "V on a file that doesn't
    /// say"). None: as the player guesses (MpvPlayer::setVrView()).
    /// False if its pictures have still to be looked at: answered() comes
    /// once they have been, within kLongestAskedMs. If that was too short (a
    /// large film on a slow computer), what was seen by then has to do for
    /// answered(), the look goes on, and decided() comes once it has ended.
    bool flatView(vrview::Layout *layout);
    /// flatView() is still to be answered, for the file playing now.
    bool isAsked() const;
    /// It needn't be any more: no answer comes, no found() and no decided().
    void forgetAsked()
    {
        if (m_asked || m_late)
            close();
    }
    static constexpr int kLongestAskedMs = 3000;

signals:
    /// The file playing now is VR, laid out so.
    void found(const vrview::Layout &layout);
    /// flatView() can say now.
    void answered();
    /// The file playing now is laid out so, and not as flatView() said when
    /// time ran out: its pictures, with frames of `frame`, have shown it now.
    void decided(const vrview::Layout &layout, const QSize &frame);

private:
    enum class Step { Opening, FirstFrame, Seeking, Shooting };

    void consider();
    bool layoutKnown(const QString &path, const QSize &frame, vrview::Layout *layout) const;
    void lookOn(const QString &path);
    void start(const QString &path);
    void drain();
    void handle(const mpv_event &event);
    void next();
    void read(const mpv_event &event);
    void timeIsUp();
    void finish(const char *why);
    vrview::Layout note(const char *why, bool cutShort);
    void close();

    MpvPlayer *m_player;
    mpv_handle *m_mpv = nullptr;
    Step m_step = Step::Opening;
    int m_leastHeight = kLeastHeight;
    int m_longestAskedMs = kLongestAskedMs;
    int m_place = 0;
    quint64 m_serial = 0;
    quint64 m_generation = 0;     // MpvPlayer::fileGeneration() of the file looked at, or considered
    bool m_asked = false;         // flatView() waits for this look
    bool m_late = false;          // it waited in vain: this look goes on for decided()
    quint64 m_viewed = 0;         // fileGeneration() of the last file shown in its flat view
    QSize m_frame;
    QString m_path;
    qint64 m_startedMs = 0;
    QVector<vrview::EyesSeen> m_seen;
    // Files looked at in this run, by their frames' size: seen again, shown
    // so at once. A file of another size at that path is another file.
    struct Known {
        QSize frame;
        vrview::Layout layout;   // layoutSeen(): shown so by itself
        vrview::Layout asked;    // askedLayoutSeen(): shown so with V
        bool cutShort;           // the look hadn't ended: a guess
        qsizetype seen;          // from this many pictures
    };
    QHash<QString, Known> m_known;
    QTimer m_timer;
};
