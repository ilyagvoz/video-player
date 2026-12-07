#pragma once

// Test-only: the files the player reports loaded from a moment on, such as
// an Undo, to check that it loads the file it brings back once.

#include "HoldMpv.h"
#include "player/MpvPlayer.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>

/// Every file the player reports loaded from the moment this is made.
///
/// An Undo that loads the file it brings back a second time starts it over
/// and loses the place it was at. Such a second load can come a moment
/// after the first, so onlyOnce() watches until `kQuietMs` after this was
/// made: long enough for a second load asked for in the first ~0.5 s to be
/// reported also on a busy computer (mpv takes 0.1-0.3 s to load a test
/// clip with all cores busy); one asked for later than ~0.9 s is missed. A test that already ran that long after Undo
/// waits no more; the others wait the rest, so only a few tests watch that
/// long (it would add ~0.5 s to each), and the rest check, with kNoWait,
/// that no second load came while they ran.
///
/// A folder that Undo resumes is read on after it, and its reading ends
/// later still, a second or more on a busy computer: past that window. A
/// test that waits for that end checks with onlyOnceAfterReading() instead,
/// which watches kAfterReadingMs more from the end, so a load asked for when
/// the reading ends is reported before the test passes.
///
/// Make it before the Undo, after the window has read mpv's report of the
/// load before the Clear (untilLoaded() or a wait as long): a late report
/// of that load would count as a second one.
class LoadsSince
{
public:
    static constexpr int kQuietMs = 700;
    static constexpr int kNoWait = 0;
    /// A load asked for as the reading ends is reported 0.1-0.3 s later with
    /// all cores busy; 500 ms leaves room. Only the four folder tests wait it.
    static constexpr int kAfterReadingMs = 500;

    explicit LoadsSince(MpvPlayer &player)
        : m_spy(&player, &MpvPlayer::fileLoaded)
    {
        m_clock.start();
    }

    QSignalSpy &spy() { return m_spy; }

    /// How many times `path` was reported loaded so far.
    int count(const QString &path) const
    {
        int n = 0;
        for (const QList<QVariant> &args : m_spy)
            n += holdmpv::sameFile(args.first().toString(), path) ? 1 : 0;
        return n;
    }

    /// True if `path` was reported loaded exactly once until `quietMs` after
    /// this was made, or until it loaded, if that came later (with kNoWait:
    /// once so far). Fails as soon as it loads a second time.
    bool onlyOnce(const QString &path, int quietMs = kQuietMs)
    {
        (void)QTest::qWaitFor([&] { return count(path) > 1 || (count(path) == 1 && m_clock.elapsed() >= quietMs); },
                              quietMs + 10000);
        const int n = count(path);
        if (n != 1) {
            QStringList all;
            for (const QList<QVariant> &args : m_spy)
                all << args.first().toString();
            qWarning("%s loaded %d times in %lld ms; expected once. Loads: %s", qPrintable(path), n,
                     static_cast<long long>(m_clock.elapsed()), qPrintable(all.join(QStringLiteral(", "))));
            return false;
        }
        return true;
    }

    /// Call right when the reading that Undo resumed has ended: as
    /// onlyOnce(), watching `moreMs` from now, and at least until `quietMs`
    /// after this was made.
    bool onlyOnceAfterReading(const QString &path, int quietMs = kNoWait, int moreMs = kAfterReadingMs)
    {
        return onlyOnce(path, static_cast<int>(qMax<qint64>(quietMs, m_clock.elapsed() + moreMs)));
    }

private:
    QSignalSpy m_spy;
    QElapsedTimer m_clock;
};
