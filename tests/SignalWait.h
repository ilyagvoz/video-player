#pragma once

// Test-only: waiting for a state the app reaches, woken by the signals that
// can bring it, instead of a QTRY_* loop's fixed steps.
//
// Qt 6.4's QTRY_* (Ubuntu 24.04, as on CI) checks its condition only every
// 50 ms: each wait for a file to load, a picture to show or a window to be
// ready ran on for 25 ms after the fact on average, with the picture drawn
// in software meanwhile. Here the condition is checked again as soon as one
// of the named signals fires, and, for any change that comes without one,
// every kPollMs as before: never later than a QTRY, by the clock, not by
// counted steps (a QTRY's steps take longer than 50 ms on a busy computer,
// see FitWait.h).
//
//     signalwait::Until loaded;
//     loaded.on(player, &MpvPlayer::videoSizeChanged).on(player, &MpvPlayer::videoSizeSettled);
//     VP_WAIT_VERIFY(loaded, player->isVideoSizeSettled(), 10000);
//
// The condition is the state itself, read again on each wake, never a count
// of signals: a signal that fired before the wait began leaves the state
// true, and the wait ends at once.

#include <QDeadlineTimer>
#include <QEventLoop>
#include <QObject>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <vector>

namespace signalwait {

/// The fallback check for changes that come without a signal: a QTRY's step.
constexpr int kPollMs = 50;

class Until
{
public:
    Until() = default;
    Until(const Until &) = delete;
    Until &operator=(const Until &) = delete;
    ~Until()
    {
        for (const QMetaObject::Connection &c : m_connections)
            QObject::disconnect(c);
    }

    /// Checks the condition again whenever `sender` emits `signal`.
    template <typename Sender, typename Signal>
    Until &on(const Sender *sender, Signal signal)
    {
        m_connections.push_back(QObject::connect(sender, signal, &m_context, [this] { check(); }));
        return *this;
    }

    /// Waits at most `ms`, by the clock, for `done()`; returns it. Spins no
    /// event loop when it is true already (as QTest::qWaitFor). Read again
    /// once the event that woke it has been handled in full: a state true
    /// only while a signal is sent, and changed again before the event
    /// ends, keeps the wait going, as a QTRY loop would.
    bool wait(const std::function<bool()> &done, int ms)
    {
        if (done())
            return true;
        const QDeadlineTimer until(ms, Qt::PreciseTimer);
        m_done = done;
        while (!until.hasExpired()) {
            QEventLoop loop;
            m_loop = &loop;
            QTimer poll;
            poll.setInterval(kPollMs);
            QObject::connect(&poll, &QTimer::timeout, &loop, [this] { check(); });
            poll.start();
            QTimer deadline;
            deadline.setSingleShot(true);
            deadline.setTimerType(Qt::PreciseTimer);
            QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
            deadline.start(std::max<qint64>(1, until.remainingTime()));
            loop.exec();
            m_loop = nullptr;
            if (done())
                break;
        }
        m_done = nullptr;
        return done();
    }

private:
    void check()
    {
        if (m_loop && m_done && m_done())
            m_loop->quit();
    }

    QObject m_context;
    std::vector<QMetaObject::Connection> m_connections;
    std::function<bool()> m_done;
    QEventLoop *m_loop = nullptr;
};

} // namespace signalwait

/// QTRY_VERIFY_WITH_TIMEOUT, woken by `until`'s signals.
#define VP_WAIT_VERIFY(until, expr, ms)                                                            \
    do {                                                                                           \
        if (!(until).wait([&] { return bool(expr); }, (ms)))                                       \
            QVERIFY2(expr, "not within " #ms " ms");                                               \
    } while (false)

/// QTRY_COMPARE_WITH_TIMEOUT, woken by `until`'s signals: on a timeout it
/// fails as QCOMPARE does, with both values.
#define VP_WAIT_COMPARE(until, actual, expected, ms)                                               \
    do {                                                                                           \
        if (!(until).wait([&] { return (actual) == (expected); }, (ms)))                           \
            QCOMPARE(actual, expected);                                                            \
    } while (false)
