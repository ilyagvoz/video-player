// The system's own ways to keep the screen on (power/KeepAwake.h), one for
// each system the app runs on. Each is let go of by the system itself when
// the app ends, also when it crashes.

#include "power/KeepAwake.h"

#include <QtGlobal>

#if defined(Q_OS_WIN)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(Q_OS_MACOS)
// AssertMacros.h (pulled in by IOKit) would define check(), verify() and
// require() as macros, which clash with Qt and the C++ library.
#  define __ASSERT_MACROS_DEFINE_VERSIONS_WITHOUT_UNDERSCORES 0
#  include <CoreFoundation/CoreFoundation.h>
#  include <IOKit/pwr_mgt/IOPMLib.h>
#elif defined(VP_HAVE_QTDBUS)
#  include <QDBusConnection>
#  include <QDBusMessage>
#  include <QDBusPendingCallWatcher>
#  include <QDBusPendingReply>
#  include <QObject>
#  include <optional>
#endif

namespace keepawake {
namespace {

BackendFactory &testFactory()
{
    static BackendFactory factory;
    return factory;
}

#if defined(Q_OS_WIN)

// SetThreadExecutionState: the way Microsoft gives for video players. The
// state belongs to the thread that set it, so it is set and cleared on the
// app's main thread (where KeepAwake lives), which lasts as long as the app.
// powercfg /requests lists it while it is held.
class WindowsBackend final : public Backend
{
public:
    ~WindowsBackend() override
    {
        if (m_held)
            release();
    }
    void hold() override
    {
        m_held = true;
        if (SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) == 0)
            qWarning("Windows did not take the request to keep the screen on");
    }
    void release() override
    {
        m_held = false;
        SetThreadExecutionState(ES_CONTINUOUS);   // sleeps as its settings say again
    }

private:
    bool m_held = false;
};

#elif defined(Q_OS_MACOS)

// An IOKit power assertion, as Apple's own players take: the display doesn't
// dim or sleep while it is held, and so the Mac doesn't idle-sleep either.
// `pmset -g assertions` lists it while it is held.
class MacBackend final : public Backend
{
public:
    ~MacBackend() override
    {
        if (m_id != kIOPMNullAssertionID)
            release();
    }
    void hold() override
    {
        if (m_id != kIOPMNullAssertionID)
            return;
        IOPMAssertionID id = kIOPMNullAssertionID;
        const IOReturn result = IOPMAssertionCreateWithName(
            kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
            CFSTR("Video Player is playing a video"), &id);
        if (result == kIOReturnSuccess)
            m_id = id;
        else
            qWarning("macOS did not take the request to keep the screen on (IOKit error 0x%x)", unsigned(result));
    }
    void release() override
    {
        if (m_id == kIOPMNullAssertionID)
            return;
        IOPMAssertionRelease(m_id);
        m_id = kIOPMNullAssertionID;
    }

private:
    IOPMAssertionID m_id = kIOPMNullAssertionID;
};

#elif defined(VP_HAVE_QTDBUS)

// org.freedesktop.ScreenSaver on the session bus: KDE, GNOME (through its
// settings daemon's proxy), Xfce and others answer it. Inhibit's reply, a
// cookie, is what UnInhibit takes. The calls never wait on the bus: a
// screen saver that is slow to answer must not stall the window. The bus
// ends the request itself when the app's connection closes.
class DBusBackend final : public Backend
{
public:
    ~DBusBackend() override
    {
        // Sent without waiting, as the others: a screen saver that hangs
        // must not hold up the app's end. Should the app be gone before it
        // is sent, the request ends with the app's connection to the bus.
        if (m_cookie)
            send(QStringLiteral("UnInhibit"), {*m_cookie});
    }
    void hold() override
    {
        m_wanted = true;
        if (m_cookie || m_asking)
            return;
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            note("no session bus");
            return;
        }
        QDBusMessage call = message(QStringLiteral("Inhibit"));
        call << QStringLiteral("Video Player") << QStringLiteral("Playing a video");
        m_asking = true;
        auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), &m_context);
        QObject::connect(watcher, &QDBusPendingCallWatcher::finished, &m_context,
                         [this](QDBusPendingCallWatcher *w) {
            w->deleteLater();
            m_asking = false;
            const QDBusPendingReply<uint> reply = *w;
            if (reply.isError()) {
                note(qPrintable(reply.error().message()));
                return;
            }
            if (m_wanted) {
                m_cookie = reply.value();
            } else {
                // Let go of while the answer was on its way.
                send(QStringLiteral("UnInhibit"), {reply.value()});
            }
        });
    }
    void release() override
    {
        m_wanted = false;
        if (m_cookie) {
            send(QStringLiteral("UnInhibit"), {*m_cookie});
            m_cookie.reset();
        }
    }

private:
    static QDBusMessage message(const QString &method)
    {
        return QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.ScreenSaver"),
                                              QStringLiteral("/org/freedesktop/ScreenSaver"),
                                              QStringLiteral("org.freedesktop.ScreenSaver"), method);
    }
    // Sent without waiting for the answer.
    static void send(const QString &method, const QVariantList &args)
    {
        QDBusMessage call = message(method);
        call.setArguments(args);
        QDBusConnection::sessionBus().call(call, QDBus::NoBlock);
    }
    void note(const char *why)
    {
        if (!m_noted)
            qInfo("The screen saver can't be asked to wait (%s): the screen may sleep during videos", why);
        m_noted = true;
    }

    QObject m_context;   // ends the answers still on their way with this object
    std::optional<uint> m_cookie;
    bool m_asking = false;
    bool m_wanted = false;
    bool m_noted = false;
};

#else

class NoBackend final : public Backend
{
public:
    void hold() override {}
    void release() override {}
};

#endif

} // namespace

std::unique_ptr<Backend> systemBackend()
{
    if (testFactory())
        return testFactory()();
#if defined(Q_OS_WIN)
    return std::make_unique<WindowsBackend>();
#elif defined(Q_OS_MACOS)
    return std::make_unique<MacBackend>();
#elif defined(VP_HAVE_QTDBUS)
    return std::make_unique<DBusBackend>();
#else
    return std::make_unique<NoBackend>();
#endif
}

const char *systemBackendName()
{
    if (testFactory())
        return "test";
#if defined(Q_OS_WIN)
    return "windows";
#elif defined(Q_OS_MACOS)
    return "macos";
#elif defined(VP_HAVE_QTDBUS)
    return "dbus";
#else
    return "none";
#endif
}

void setBackendFactoryForTests(BackendFactory factory)
{
    testFactory() = std::move(factory);
}

} // namespace keepawake
