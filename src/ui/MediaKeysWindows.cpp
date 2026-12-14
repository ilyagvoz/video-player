#include "ui/MediaKeysSystem.h"

// Windows: the System Media Transport Controls (SMTC) of the player's
// window. Windows shows them in its volume and media pop-up (and, on
// Windows 11, in Quick Settings), and passes the keyboard's and a headset's
// media keys to them while another app is in front. Desktop apps reach them
// through ISystemMediaTransportControlsInterop::GetForWindow.
//
// Plain COM on the Windows Runtime's ABI headers (windows.media.h), with no
// C++/WinRT or WRL helpers: the same code builds with MSVC (the owner's
// release builds) and llvm-mingw (the Wine check, scripts/wine). Each call
// that fails is logged once and changes nothing else: the window's own keys
// still work.

#include <QDebug>
#include <QMutex>

#include <atomic>

#include <windows.h>
#include <roapi.h>
#include <systemmediatransportcontrolsinterop.h>
#include <windows.media.h>
#include <winstring.h>

namespace mediakeys {
namespace {

using ABI::Windows::Media::ISystemMediaTransportControls;
using ABI::Windows::Media::ISystemMediaTransportControlsButtonPressedEventArgs;
using ABI::Windows::Media::ISystemMediaTransportControlsDisplayUpdater;
using ABI::Windows::Media::SystemMediaTransportControls;
using ABI::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs;
using ButtonHandler = ABI::Windows::Foundation::ITypedEventHandler<SystemMediaTransportControls *,
                                                                   SystemMediaTransportControlsButtonPressedEventArgs *>;

/// Holds one COM pointer and releases it.
template<typename T>
class Com
{
public:
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { reset(); }
    void reset()
    {
        if (m_p)
            m_p->Release();
        m_p = nullptr;
    }
    T *get() const { return m_p; }
    T *operator->() const { return m_p; }
    T **put()
    {
        reset();
        return &m_p;
    }
    void **putVoid() { return reinterpret_cast<void **>(put()); }
    explicit operator bool() const { return m_p != nullptr; }

private:
    T *m_p = nullptr;
};

/// A string for the Windows Runtime.
class HString
{
public:
    explicit HString(const QString &text)
    {
        WindowsCreateString(reinterpret_cast<const wchar_t *>(text.utf16()), UINT32(text.size()), &m_h);
    }
    ~HString() { WindowsDeleteString(m_h); }
    HSTRING get() const { return m_h; }

private:
    HSTRING m_h = nullptr;
};

QString fromHString(HSTRING h)
{
    UINT32 length = 0;
    const wchar_t *text = WindowsGetStringRawBuffer(h, &length);
    return QString::fromWCharArray(text, int(length));
}

/// Called by Windows on a thread of its own for each button pressed: hands
/// it on to the app's main thread (Backend::pressed()). Free-threaded
/// (IAgileObject), as Windows calls it from any thread.
class Buttons final : public ButtonHandler
{
public:
    explicit Buttons(const Backend *backend) : m_backend(backend) {}

    /// The backend goes: no press is passed on from now on.
    void cut()
    {
        QMutexLocker lock(&m_mutex);
        m_backend = nullptr;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override
    {
        if (!out)
            return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IAgileObject) || iid == __uuidof(ButtonHandler)) {
            *out = static_cast<ButtonHandler *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE Invoke(ISystemMediaTransportControls *,
                                     ISystemMediaTransportControlsButtonPressedEventArgs *args) override
    {
        if (!args)
            return S_OK;
        ABI::Windows::Media::SystemMediaTransportControlsButton button;
        if (FAILED(args->get_Button(&button)))
            return S_OK;
        Command command;
        switch (int(button)) {
        case 0: command = Command::Play; break;       // SystemMediaTransportControlsButton_Play
        case 1: command = Command::Pause; break;      // _Pause
        case 6: command = Command::Next; break;       // _Next
        case 7: command = Command::Previous; break;   // _Previous
        default: return S_OK;                          // Stop, rewind and the rest: not offered
        }
        QMutexLocker lock(&m_mutex);
        if (m_backend)
            m_backend->pressed(command);
        return S_OK;
    }

private:
    std::atomic<ULONG> m_refs{1};
    QMutex m_mutex;
    const Backend *m_backend;
};

class WindowsBackend : public Backend
{
public:
    ~WindowsBackend() override
    {
        if (m_smtc) {
            if (m_registered)
                m_smtc->remove_ButtonPressed(m_token);
            m_smtc->put_PlaybackStatus(ABI::Windows::Media::MediaPlaybackStatus(0));   // _Closed
            m_smtc->put_IsEnabled(false);
        }
        if (m_buttons) {
            m_buttons->cut();
            m_buttons->Release();
        }
    }

    bool start(WId window)
    {
        HSTRING_HEADER header;
        HSTRING name = nullptr;
        const wchar_t *className = RuntimeClass_Windows_Media_SystemMediaTransportControls;
        if (!check("WindowsCreateStringReference",
                   WindowsCreateStringReference(className, UINT32(wcslen(className)), &header, &name)))
            return false;
        Com<ISystemMediaTransportControlsInterop> interop;
        if (!check("RoGetActivationFactory",
                   RoGetActivationFactory(name, __uuidof(ISystemMediaTransportControlsInterop), interop.putVoid())))
            return false;
        if (!check("GetForWindow", interop->GetForWindow(reinterpret_cast<HWND>(window),
                                                         __uuidof(ISystemMediaTransportControls), m_smtc.putVoid())))
            return false;
        check("get_DisplayUpdater", m_smtc->get_DisplayUpdater(m_updater.put()));
        return true;
    }

    void show(const NowPlaying &state) override
    {
        using namespace ABI::Windows::Media;
        if (!m_buttons) {
            // The buttons' handler, at the first show: MediaKeys has tied
            // this backend to itself by then, so a press can go nowhere else.
            m_buttons = new Buttons(this);
            m_registered = check("add_ButtonPressed", m_smtc->add_ButtonPressed(m_buttons, &m_token));
            check("put_IsEnabled", m_smtc->put_IsEnabled(true));
            check("put_IsStopEnabled", m_smtc->put_IsStopEnabled(false));
        }
        // MediaPlaybackStatus: _Closed 0, _Stopped 2, _Playing 3, _Paused 4.
        const int status = !state.canPlay ? 0 : !state.loaded ? 2 : state.playing ? 3 : 4;
        check("put_PlaybackStatus", m_smtc->put_PlaybackStatus(MediaPlaybackStatus(status)));
        check("put_IsPlayEnabled", m_smtc->put_IsPlayEnabled(state.canPlay));
        check("put_IsPauseEnabled", m_smtc->put_IsPauseEnabled(state.loaded));
        check("put_IsNextEnabled", m_smtc->put_IsNextEnabled(state.hasNext));
        check("put_IsPreviousEnabled", m_smtc->put_IsPreviousEnabled(state.hasPrevious));
        if (!m_updater)
            return;
        if (!state.loaded) {
            if (!m_title.isNull()) {
                check("ClearAll", m_updater->ClearAll());
                check("Update", m_updater->Update());
                m_title = QString();
            }
            return;
        }
        if (state.title == m_title)
            return;
        m_title = state.title;
        const HString title(state.title);
        // Shown as music (MediaPlaybackType_Music, 1), a film too: the
        // panel shows its title the same way, and the music properties are
        // in every Windows SDK's and MinGW's headers (the video ones are
        // missing from MinGW's).
        check("put_Type", m_updater->put_Type(MediaPlaybackType(1)));
        Com<IMusicDisplayProperties> music;
        if (check("get_MusicProperties", m_updater->get_MusicProperties(music.put())))
            check("put_Title", music->put_Title(title.get()));
        check("Update", m_updater->Update());
    }

    QVariantMap systemView() const override
    {
        using namespace ABI::Windows::Media;
        QVariantMap view;
        MediaPlaybackStatus status;
        if (SUCCEEDED(m_smtc->get_PlaybackStatus(&status))) {
            const int s = int(status);
            view.insert(QStringLiteral("status"), s == 3   ? QStringLiteral("playing")
                                                  : s == 4 ? QStringLiteral("paused")
                                                           : QStringLiteral("stopped"));
        }
        const auto flag = [&](const char *key, HRESULT (STDMETHODCALLTYPE ISystemMediaTransportControls::*get)(boolean *)) {
            boolean value = false;
            if (SUCCEEDED((m_smtc.get()->*get)(&value)))
                view.insert(QString::fromLatin1(key), bool(value));
        };
        flag("play", &ISystemMediaTransportControls::get_IsPlayEnabled);
        flag("pause", &ISystemMediaTransportControls::get_IsPauseEnabled);
        flag("next", &ISystemMediaTransportControls::get_IsNextEnabled);
        flag("previous", &ISystemMediaTransportControls::get_IsPreviousEnabled);
        if (m_updater) {
            Com<IMusicDisplayProperties> music;
            HSTRING title = nullptr;
            if (SUCCEEDED(m_updater->get_MusicProperties(music.put())) && SUCCEEDED(music->get_Title(&title)))
                view.insert(QStringLiteral("title"), fromHString(title));
            WindowsDeleteString(title);
        }
        if (!m_firstError.isEmpty())
            view.insert(QStringLiteral("error"), m_firstError);
        return view;
    }

private:
    /// True if `hr` is a success; else logs it, the first time.
    bool check(const char *what, HRESULT hr)
    {
        if (SUCCEEDED(hr))
            return true;
        if (m_firstError.isEmpty()) {
            m_firstError = QStringLiteral("%1: 0x%2").arg(QString::fromLatin1(what)).arg(quint32(hr), 8, 16, QLatin1Char('0'));
            qWarning("Media keys: Windows refused %s", qPrintable(m_firstError));
        }
        return false;
    }

    Com<ISystemMediaTransportControls> m_smtc;
    Com<ISystemMediaTransportControlsDisplayUpdater> m_updater;
    Buttons *m_buttons = nullptr;
    EventRegistrationToken m_token{};
    bool m_registered = false;
    QString m_title;
    QString m_firstError;
};

} // namespace

std::unique_ptr<Backend> makeSystemBackend(WId window)
{
    if (!window)
        return {};
    auto backend = std::make_unique<WindowsBackend>();
    if (!backend->start(window))
        return {};
    return backend;
}

const char *systemName()
{
    return "windows";
}

} // namespace mediakeys
