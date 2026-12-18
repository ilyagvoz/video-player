#include "ui/MediaKeys.h"

#include "ui/MediaKeysSystem.h"

#include <QPointer>
#include <QWidget>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

namespace mediakeys {

/// Hands the system's presses to MediaKeys on its own thread. The system
/// may press from a thread of its own (Windows does) at any moment, also
/// while the window closes: the link is cut first, under its lock, so a
/// press is either posted to a MediaKeys that is still there (and dropped
/// with it, if it goes before the post is read) or not posted at all.
class Link
{
public:
    explicit Link(MediaKeys *target) : m_target(target) {}

    void post(Command command)
    {
        // When the system passed it on: the app's thread may get to it only
        // later, busy with other work.
        const qint64 arrived = MediaKeys::clockMs();
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_target)
            return;
        QMetaObject::invokeMethod(
            m_target, [target = m_target, command, arrived] { target->systemPress(command, arrived); },
            Qt::QueuedConnection);
    }
    void cut()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_target = nullptr;
    }

private:
    std::mutex m_mutex;
    MediaKeys *m_target;
};

Backend::~Backend() = default;

void Backend::pressed(Command command) const
{
    if (m_link)
        m_link->post(command);
}

namespace {
BackendFactory &testFactory()
{
    static BackendFactory factory;
    return factory;
}
} // namespace

std::unique_ptr<Backend> systemBackend(WId window)
{
    if (testFactory())
        return testFactory()(window);
    return makeSystemBackend(window);
}

const char *systemBackendName()
{
    return systemName();
}

void setBackendFactoryForTests(BackendFactory factory)
{
    testFactory() = std::move(factory);
}

} // namespace mediakeys

using mediakeys::Command;

namespace {
int family(Command command)
{
    switch (command) {
    case Command::Play:
    case Command::Pause:
    case Command::PlayPause:
        return 0;
    case Command::Next:
        return 1;
    case Command::Previous:
        return 2;
    }
    return -1;
}
} // namespace

MediaKeys::MediaKeys(QWidget *window, QObject *parent)
    : QObject(parent)
    , m_window(window)
    , m_link(std::make_shared<mediakeys::Link>(this))
{
}

MediaKeys::~MediaKeys()
{
    // No press reaches this object from now on, then the controls go.
    m_link->cut();
    m_backend.reset();
}

void MediaKeys::setNowPlaying(const mediakeys::NowPlaying &state)
{
    m_state = state;
    if (!m_backend) {
        // Taken at the first file that plays, once (a system with none
        // isn't asked again).
        if (m_tried || !state.loaded)
            return;
        m_tried = true;
        m_backend = mediakeys::systemBackend(m_window ? m_window->winId() : WId(0));
        if (!m_backend) {
            qInfo("Media keys: the system's media controls (%s) are not available",
                  mediakeys::systemBackendName());
            return;
        }
        m_backend->m_link = m_link;
    } else if (state.sameShow(m_shown)) {
        // The panel moves its own clock on while it plays: only a jump
        // (a seek, a file started again) is news.
        const double since = m_shown.playing ? m_shownAt.elapsed() / 1000.0 : 0;
        if (std::abs(state.position - (m_shown.position + since)) < 2.0)
            return;
    }
    m_shown = state;
    m_shownAt.start();
    m_backend->show(state);
}

qint64 MediaKeys::clockMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool MediaKeys::windowKey(Command command, const std::function<void()> &act)
{
    // From when the window gets it: the time a system gives a key event is
    // on a clock of that system's own.
    return press(command, false, clockMs(), act);
}

void MediaKeys::systemPress(Command command, qint64 arrived)
{
    press(command, true, arrived, [this, command] { emit commandRequested(command); });
}

bool MediaKeys::press(Command command, bool fromSystem, qint64 arrived, const std::function<void()> &act)
{
    // A press of the other way is a twin if this one arrived while the app
    // acted on it, or within kTwinMs after: a report of the same press can
    // have waited for the app all that time (the time it took to act, on a
    // busy computer). Each is kept a while longer than that, as reports can
    // be handled in another order than they arrived in: a key of the
    // window's that came after another's twin was passed on, and was
    // handled first, must leave that twin its press.
    const qint64 now = clockMs();
    m_presses.erase(std::remove_if(m_presses.begin(), m_presses.end(),
                                   [now](const Press &p) { return p.done != kActing && now - p.done > kKeepMs; }),
                    m_presses.end());
    const int kind = family(command);
    const auto twin = std::find_if(m_presses.begin(), m_presses.end(), [&](const Press &p) {
        return p.family == kind && p.fromSystem != fromSystem
            && (p.done == kActing || arrived - p.done <= kTwinMs);
    });
    if (twin != m_presses.end()) {
        m_presses.erase(twin);
        return false;
    }
    const quint64 serial = ++m_serial;
    m_presses.push_back({kind, fromSystem, serial, kActing});
    const QPointer<MediaKeys> self(this);
    if (act)
        act();   // may run an event loop (a dialog), and take the twin meanwhile
    if (!self)
        return true;
    const qint64 done = clockMs();
    for (Press &p : m_presses) {
        if (p.serial == serial)
            p.done = done;
    }
    return true;
}
