#pragma once

// Test-only: looks at the app's state on every turn of the event loop, for a
// state that must never be seen, not even for a moment.
//
// The app's state changes only while the loop handles something, so a look
// after each turn that handled anything sees every state a person could. A
// timer of 0 ms looked as often, and turned the loop as fast as it could for
// as long as the test watched: a whole core, on CI beside 15 other tests.
// Here the loop sleeps between the player's reports.
//
//     everyturn::Watch watch([&] { offTheEnd += !player->isAtEnd(); });
//     ...                 // QTRY_*, qWait: looked at there too
//     watch.wait(2000);   // 2 s with every turn looked at
//
// Wait with wait() where the moment matters: QTest::qWait (and QTRY_*, which
// is made of it) sleeps up to 10 ms between its turns, so two changes that
// come meanwhile are handled in one turn, and what was between them is over
// by the look.

#include <QAbstractEventDispatcher>
#include <QEventLoop>
#include <QObject>
#include <QTimer>

#include <functional>
#include <utility>

namespace everyturn {

class Watch
{
public:
    explicit Watch(std::function<void()> look) : m_look(std::move(look))
    {
        // After a turn, and before the loop sleeps (some event dispatchers
        // handle several rounds of events before they say either).
        QAbstractEventDispatcher *loop = QAbstractEventDispatcher::instance();
        QObject::connect(loop, &QAbstractEventDispatcher::awake, &m_context, m_look);
        QObject::connect(loop, &QAbstractEventDispatcher::aboutToBlock, &m_context, m_look);
    }
    Watch(const Watch &) = delete;
    Watch &operator=(const Watch &) = delete;

    /// Runs the event loop for `ms`, asleep while nothing happens.
    void wait(int ms)
    {
        QEventLoop loop;
        QTimer end;
        end.setSingleShot(true);
        end.setTimerType(Qt::PreciseTimer);
        QObject::connect(&end, &QTimer::timeout, &loop, &QEventLoop::quit);
        end.start(ms);
        loop.exec();
        m_look();
    }

private:
    std::function<void()> m_look;
    QObject m_context;   // last: its connections go first
};

} // namespace everyturn
