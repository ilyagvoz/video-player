#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>

#include <atomic>
#include <memory>

class MpvPlayer;
class QTimer;

/// A film whose disk or network folder hangs: a read of it neither gives
/// data nor fails, for as long as the disk is silent (a network share whose
/// server went quiet, a drive that is stuck). A disk that fails says so, and
/// is ReadStops.h's.
///
/// mpv says nothing of it: the picture stands still, as in a film that waits
/// for a slow disk. So while the film stands still where it should move, or
/// open, the disk is asked for a few bytes of it on a thread of its own. A
/// disk that is only slow gives them; one that gives none for kSilentMs
/// hangs, and hangs() says so. mpv's own read goes on waiting meanwhile, and
/// the film plays on from its place by itself once the disk answers.
///
/// Nor does mpv let go of such a film for another one: closing it waits for
/// that read (stream_file.c's fill_buffer() can't be cancelled, and
/// kill_demuxers_reentrant() in player/loadfile.c waits for it before the
/// next file starts; 0.37 and 0.41 alike). So the player leaves the engine
/// to it, which closes once the disk answers (EngineClose.h), and plays on
/// with a new one (MpvPlayer::Private::leaveStuckEngine()). What draws the
/// old one's picture lets go of it at engineGoes(), and takes the new one's
/// at engineCame().
///
/// Told of here, not by MpvPlayer itself, for ReadStops.h's reason: 33 files
/// read MpvPlayer.h, and a change to it has CI compile them all again.
class DiskHangs : public QObject
{
    Q_OBJECT

public:
    /// The one of `player`, made as it is first asked for.
    static DiskHangs *of(MpvPlayer *player);

    /// For the player: a file is asked for, has opened, or is over (ended,
    /// failed or stopped).
    void asked(const QString &path);
    void opened();
    void over();
    /// Said by hangs(), and not over since.
    bool isHanging() const { return m_said; }

    /// Tests only: the disk of a film that stands still for `stillMs` is
    /// asked (kStillMs; < 0: never), and hangs once it gives nothing for
    /// `silentMs` (kSilentMs).
    static void setTimesForTests(int stillMs, int silentMs);

signals:
    /// The disk of `path`, which should play or open now, doesn't answer.
    /// `opened`: it stands still at `at` seconds; else it is still to open.
    void hangs(const QString &path, double at, bool opened);
    /// That is over: the disk answers, or the file is no longer waited for.
    void hangOver();

    /// For the player: its mpv_handle is about to be left behind, and a new
    /// one is there, with no file yet.
    void engineGoes();
    void engineCame();

private:
    explicit DiskHangs(MpvPlayer *player);

    /// Bytes of a file being read on a thread of its own.
    struct Look
    {
        std::atomic<int> steps = 0;    // each a thing the disk has answered
        std::atomic<bool> done = false;
        int seen = 0;                  // the window's: its steps at the last look, and
        QElapsedTimer silent;          // ... since when there are no more
    };
    void wake();
    void look();
    void movesOn();
    void endSaid();
    static std::shared_ptr<Look> startLook(const QString &path, double from);

    MpvPlayer *const m_player;
    QTimer *m_timer;             // look(), while something is owed
    QString m_path;              // the file asked for last; empty: none
    bool m_opened = false;
    bool m_said = false;         // hangs(), and not hangOver() since
    double m_place = -1;         // where it was at the last look
    QElapsedTimer m_still;       // since it last moved
    std::shared_ptr<Look> m_look;
    // Every file's look that hasn't ended: one is enough, however often the
    // file is asked for while its disk is silent.
    QHash<QString, std::shared_ptr<Look>> m_out;
};
