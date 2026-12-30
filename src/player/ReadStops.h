#pragma once

#include <QFile>
#include <QObject>
#include <QString>

#include <algorithm>
#include <functional>
#include <optional>

namespace endplace { struct Place; }

/// A film whose disk or network folder stops giving its data part-way.
///
/// mpv takes a read that fails for the file's end: it plays what it has read
/// and ends the file, in nearly every format with no word of why (of an MP4
/// FFmpeg says "partial file", as of one cut short). So a film on a network
/// drive that dropped out for a few seconds at 0:08 ended as if it had been
/// played to its end at 0:40: the next film started, or, the last of the
/// list, it stood at 0:40 / 0:40 (a walk of 22 December 2026).
///
/// It is told by how far mpv had read (EndPlace.h): a file that is all read,
/// whatever length its header states, was read to its last bytes, and one
/// whose disk stopped has as much of its bytes left as of its time.
///
/// Just after a skip mpv hasn't said yet where in the file it reads. A film
/// that ends there, short of its length, may have been stopped or not
/// (FFmpeg finds nothing to play after the last keyframe of some files): the
/// disk is asked (tryLater()).
///
/// The player tells of it here, not by a signal of its own: MpvPlayer.h is
/// read by 33 files, and a change to it has CI compile them all again.
class ReadStops : public QObject
{
    Q_OBJECT

public:
    /// The one of `player` (an MpvPlayer), made as it is first asked for.
    static ReadStops *of(QObject *player);

    enum class End {
        Whole,    // it played to its end, or the end of what there is of it
        Stopped,  // left there with much of it unread
        Unsure,   // short of its length, and how far it was read isn't known
    };
    /// How a file of `length` seconds ended at `endedAt` (`place`: as mpv
    /// last had it). `skipped`: a skip went there, and the file hasn't played
    /// on from it (skipOpen()). `again`: not to another place, but to the
    /// picture that showed there (wentAgain()).
    static End howItEnded(double endedAt, double length, const std::optional<endplace::Place> &place, bool skipped,
                          bool again = false);
    /// The same for the file that plays, as mpv went last. Where mpv hasn't
    /// said how far it read since it went again, `place` gets how far that was
    /// before, if much of the file was unread then.
    End howItEndedNow(double endedAt, double length, std::optional<endplace::Place> &place, bool skipped) const;

    /// For the player. A skip that finds nothing to read lands for mpv as any
    /// does, and on the file's end: its time is then that of the end, as if
    /// played to it. So the place the last skip was asked to go to counts
    /// until the film has played on from there.
    void skipSent()
    {
        m_skipOpen = true;
        m_wentAgainAt.reset();
        m_readBefore = -1;
    }
    void playedAt(double seconds, double skippedTo, double length);
    /// For a file that starts.
    void forgetSkip()
    {
        m_skipOpen = false;
        m_wentAgainAt.reset();
        m_filtersChange = false;
        m_readBefore = -1;
    }
    bool skipOpen() const { return m_skipOpen; }
    /// As a film's filters change (V, where the processor makes the flat VR
    /// view), or its decoder (checkDecoderAfterFallback()), mpv goes again to where it is, `at`, for that picture, by itself
    /// or told to (showFrameAgain()): as a skip to there, for all of the above.
    /// `readTo`: how far it had read the file by then (EndPlace.h). Not known
    /// so soon after another change (V twice, the view turned by hand), it is
    /// as before that one.
    void filtersChange(qint64 readTo)
    {
        m_filtersChange = true;
        if (readTo >= 0)
            m_readBefore = readTo;
    }
    void mpvGoesAgain(double at);
    /// Where the skip that is open went, `asked` if it was one of the player's.
    double skippedTo(double asked) const { return m_wentAgainAt.value_or(asked); }
    bool wentAgain() const { return m_skipOpen && m_wentAgainAt; }
    /// The pause last asked of the player. mpv pauses a file by itself too,
    /// at the end it holds, and says both alike.
    void pauseAsked(bool paused) { m_pauseAsked = paused; }
    bool wasPauseAsked() const { return m_pauseAsked; }

    /// The file at `path`, `length` seconds long, was asked for once more, to
    /// play on from where its disk stopped. If that stops again as it opens,
    /// mpv may know no length yet, or guess one from the little it could read
    /// (a transport stream's is read at its end): it has at least this one.
    void opensAgain(const QString &path, double length) { m_againPath = path; m_againLength = length; }
    bool hasOpenedAgain(const QString &path) const { return !path.isEmpty() && path == m_againPath; }
    double lengthOf(const QString &path, double known) const
    {
        return hasOpenedAgain(path) ? std::max(known, m_againLength) : known;
    }

    /// Someone hears stopped(). With no one, a file that isn't known to have
    /// been stopped has ended.
    bool isHeard() const;

    /// Tries the disk, on a thread of its own (a network folder that dropped
    /// can take its time to answer, or never does): whether the file at
    /// `path` gives its data from byte `from` on, or, where that is -1, from
    /// `part` (0 to 1) of its sound and picture on. `done` gets the answer on
    /// the thread of `receiver`, unless `receiver` is gone by then.
    static void tryLater(QObject *receiver, const QString &path, qint64 from, double part,
                         std::function<void(bool)> done);

    /// Where the sound begins in a song whose cover comes before it: after an
    /// ID3 tag, FLAC's own blocks, an MP4's index or Ogg's first pages; else
    /// 0. A cover can be megabytes, more than a try of the disk reads. If the
    /// disk fails on the way there: that place.
    static qint64 soundBegins(QFile &file);
    /// The disk gives an error in the `bytes` from `from` on (not where the
    /// file is just over), or in what comes before the sound.
    static bool failsToRead(QFile &file, qint64 from, qint64 bytes);
    static bool failsBeforeSound(QFile &file, qint64 sound);
    /// Or in an MP4's index, where that comes after the sound and picture
    /// (a song's cover is in it, and a long film's is megabytes).
    static bool failsInIndexAfter(QFile &file, qint64 sound);

    /// The disk gives the data of a file that mpv holds where it ended, told
    /// by stopped() with no place: that is its end, and the player says so
    /// (MpvPlayer::reachedEnd()).
    void takeAsEnd();
    bool takenAsEnd() const { return m_takenAsEnd; }

signals:
    /// `path` stopped at `at` seconds, `readTo` bytes into it, its data no
    /// longer given: in place of MpvPlayer::fileIncomplete(). Or it may be
    /// (End::Unsure), `readTo` -1: fileIncomplete() then follows if it is due.
    /// As that, followed by endOfFile() where mpv ended the file; a file that mpv
    /// holds at its end (MpvPlayer::setHoldAtEnd()) stays there, paused, not
    /// at its end for the player (no reachedEnd()), and this comes again if
    /// it is played there.
    void stopped(const QString &path, double at, qint64 readTo);
    /// takeAsEnd(): for the player.
    void endTaken();

private:
    explicit ReadStops(QObject *player);

    bool m_takenAsEnd = false;   // while endTaken() is out
    bool m_skipOpen = false;     // skipSent(), and not played on since
    bool m_filtersChange = false;           // filtersChange(), in this file
    qint64 m_readBefore = -1;               // ... how far the file was read by then
    std::optional<double> m_wentAgainAt;    // the skip open is mpv's own (mpvGoesAgain())
    bool m_pauseAsked = false;
    QString m_againPath;         // opensAgain()
    double m_againLength = 0.0;
};
