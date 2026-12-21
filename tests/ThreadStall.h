#pragma once

// Test-only: how long a thread's event loop went without running, and, for
// a failure to say, what the thread did meanwhile.
//
// On a busy machine (GitHub's runners, a shared CI box) the scheduler alone
// can hold a thread back for hundreds of ms: it is ready to run and waits
// for a CPU. A stall check that fails then says nothing about the app. So
// where the kernel tells (Linux: /proc/thread-self/schedstat), said() splits
// the longest stall into the time the thread worked (ran on a CPU), waited
// for a CPU, and was blocked (asleep on a lock, a socket, the disk). Only the
// message changes: the stall itself is the wall-clock time, as before, and
// elsewhere (Windows, macOS) said() is empty. "Blocked" holds the loop's
// ordinary wait for its next tick too, a few ms: a long one is a wait on
// something else (mpv's lock, the disk), which may itself be waiting for a
// CPU on a busy machine.
//
//     threadstall::Watch watch;   // ticks every 5 ms on this thread
//     watch.start();
//     ... the work, with the event loop running ...
//     watch.stop();
//     QVERIFY2(watch.longest() < 700,
//              qPrintable(QStringLiteral("stopped for %1 ms%2").arg(watch.longest()).arg(watch.said())));

#include <QElapsedTimer>
#include <QString>
#include <QTimer>

#include <algorithm>

#ifdef Q_OS_LINUX
#include <cstdio>
#endif

namespace threadstall {

/// The calling thread's time so far on a CPU and ready to run but waiting
/// for one (the kernel's run-queue wait), in ns; both -1 where the kernel
/// doesn't tell (not Linux, or no schedstat).
struct Times
{
    qint64 onCpuNs = -1;
    qint64 waitingNs = -1;
};

inline Times now()
{
    Times t;
#ifdef Q_OS_LINUX
    if (std::FILE *f = std::fopen("/proc/thread-self/schedstat", "r")) {
        long long onCpu = 0;
        long long waiting = 0;
        if (std::fscanf(f, "%lld %lld", &onCpu, &waiting) == 2) {
            t.onCpuNs = onCpu;
            t.waitingNs = waiting;
        }
        std::fclose(f);
    }
#endif
    return t;
}

/// The longest time the event loop of the thread that runs it went without
/// running (its timer ticked late), by the wall clock, from start() to
/// stop(); and what that thread did in that time, where the kernel tells.
class Watch
{
public:
    explicit Watch(int intervalMs = 5)
    {
        m_timer.setInterval(intervalMs);
        QObject::connect(&m_timer, &QTimer::timeout, &m_timer, [this] { tick(); });
    }
    Watch(const Watch &) = delete;
    Watch &operator=(const Watch &) = delete;

    void start()
    {
        m_longest = 0;
        m_working = m_waiting = m_blocked = -1;
        m_last = 0;
        m_lastTimes = now();
        m_clock.start();
        m_timer.start();
    }
    /// Stops the ticks, and counts the time since the last one.
    void stop()
    {
        m_timer.stop();
        tick();
    }

    /// The longest stall, in ms, by the wall clock.
    qint64 longest() const { return m_longest; }

    /// How the longest stall was spent, for a failure message:
    /// " (working 12 ms, waiting for a CPU 690 ms, blocked 29 ms)", or ""
    /// where the kernel doesn't tell.
    QString said() const
    {
        if (m_working < 0)
            return QString();
        return QStringLiteral(" (working %1 ms, waiting for a CPU %2 ms, blocked %3 ms)")
            .arg(m_working)
            .arg(m_waiting)
            .arg(m_blocked);
    }

private:
    void tick()
    {
        const qint64 nowMs = m_clock.elapsed();
        const Times times = now();
        const qint64 gap = nowMs - m_last;
        if (gap > m_longest) {
            m_longest = gap;
            if (times.onCpuNs >= 0 && m_lastTimes.onCpuNs >= 0) {
                // Blocked is the rest: neither on a CPU nor waiting for one.
                m_working = (times.onCpuNs - m_lastTimes.onCpuNs + 500000) / 1000000;
                m_waiting = (times.waitingNs - m_lastTimes.waitingNs + 500000) / 1000000;
                m_blocked = std::max<qint64>(0, gap - m_working - m_waiting);
            } else {
                m_working = m_waiting = m_blocked = -1;
            }
        }
        m_last = nowMs;
        m_lastTimes = times;
    }

    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_last = 0;   // ms, by the wall clock
    Times m_lastTimes;
    qint64 m_longest = 0;
    qint64 m_working = -1;   // ms, in the longest stall
    qint64 m_waiting = -1;
    qint64 m_blocked = -1;
};

} // namespace threadstall
