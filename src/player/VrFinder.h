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
    bool informative() const { return detail >= kEnoughDetail; }
    static constexpr int kBlocks = 64, kEnoughDetail = 12;
};
/// Reads one picture of 2 x `half` by `half` pixels, B, G, R and a spare byte each.
EyesSeen eyesIn(const uchar *bgr0, int half, qsizetype bytesPerLine);

/// The layout `seen` shows (in frames of `frame`): VR180 or a lens's, side
/// by side; None if they show no two eyes. `sure`: more pictures wouldn't
/// change it.
Layout layoutSeen(const QVector<EyesSeen> &seen, const QSize &frame, bool *sure = nullptr);

/// What the container of `path` says of its picture has been read (as the
/// file opens, on any thread): `spoke` if it calls it flat, or VR of any
/// kind, a mesh the flat view can't show among them.
void noteContainersWord(const QString &path, bool spoke);
bool containerSpoke(const QString &path);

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
    /// For tests: a file's pictures are being looked at now.
    bool isLooking() const { return m_mpv; }

signals:
    /// The file playing now is VR, laid out so.
    void found(const vrview::Layout &layout);

private:
    enum class Step { Opening, FirstFrame, Seeking, Shooting };

    void consider();
    void start(const QString &path);
    void drain();
    void handle(const mpv_event &event);
    void next();
    void read(const mpv_event &event);
    void finish(const char *why);
    void close();

    MpvPlayer *m_player;
    mpv_handle *m_mpv = nullptr;
    Step m_step = Step::Opening;
    int m_leastHeight = kLeastHeight;
    int m_place = 0;
    quint64 m_serial = 0;
    quint64 m_generation = 0;     // MpvPlayer::fileGeneration() of the file looked at, or considered
    QSize m_frame;
    QString m_path;
    qint64 m_startedMs = 0;
    QVector<vrview::EyesSeen> m_seen;
    // Files looked at in this run, by their frames' size: seen again, shown
    // so at once. A file of another size at that path is another file.
    struct Known {
        QSize frame;
        vrview::Layout layout;
    };
    QHash<QString, Known> m_known;
    QTimer m_timer;
};
