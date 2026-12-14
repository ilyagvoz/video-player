// The app's Windows manifest (resources/windows/VideoPlayer.manifest, put in
// by cmake/WindowsManifest.cmake), on Windows only:
//
//  - The built VideoPlayer.exe, and this test program, carry one manifest,
//    as resource 1 of type RT_MANIFEST, where Windows reads it as it starts
//    a program. It names Windows 8, 8.1 and 10/11 as the versions the app
//    was made for, leaves DPI awareness to Qt, and asks for no rights
//    beyond the user's ("asInvoker", from Microsoft's linker, in the
//    owner's builds).
//  - Windows takes it, here in this program, which carries the same
//    manifest the same way: asked "is this at least Windows <its real
//    version>?", it says yes (without a manifest, Windows 8.1 and later
//    answer as if they were Windows 8, 6.2); and a child window may be
//    layered (Windows 8 and later allow that only to a program whose
//    manifest names Windows 8; Qt makes a child window layered for
//    transparency, and the app's own video window was one until it was
//    made plain).
//
// VP_APP_EXE names another VideoPlayer.exe to check (an installed copy);
// by default it is the one beside this program, in the build's bin folder.

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QXmlStreamReader>

#include <iterator>

#include <windows.h>

namespace {

const QSet<QString> kSupportedOs = {
    QStringLiteral("{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}"),   // Windows 8
    QStringLiteral("{1f676c76-80e1-4239-95bb-83d0f6d0da78}"),   // Windows 8.1
    QStringLiteral("{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"),   // Windows 10 and 11
};

QString thisProgramsFolder()
{
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return QFileInfo(QString::fromWCharArray(buf, int(n))).absolutePath();
}

QString appExe()
{
    const QString given = qEnvironmentVariable("VP_APP_EXE");
    return given.isEmpty() ? thisProgramsFolder() + QStringLiteral("/VideoPlayer.exe") : given;
}

BOOL CALLBACK addName(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR list)
{
    auto *names = reinterpret_cast<QStringList *>(list);
    names->append(IS_INTRESOURCE(name) ? QString::number(quintptr(name)) : QString::fromWCharArray(name));
    return TRUE;
}

// The RT_MANIFEST resources of `module` by name ("1" for resource 1), and
// the text of resource 1.
struct Manifests {
    QStringList names;
    QByteArray first;
};

Manifests manifestsOf(HMODULE module)
{
    Manifests m;
    EnumResourceNamesW(module, RT_MANIFEST, &addName, LONG_PTR(&m.names));
    if (HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(1), RT_MANIFEST)) {
        if (HGLOBAL data = LoadResource(module, res))
            m.first = QByteArray(static_cast<const char *>(LockResource(data)), int(SizeofResource(module, res)));
    }
    return m;
}

// What the tests look at in a manifest's XML.
struct ManifestText {
    QString error;              // the XML reader's, if it couldn't read it
    QSet<QString> supportedOs;  // the supportedOS ids, in lower case
    QStringList levels;         // requestedExecutionLevel's level, each time
    QStringList dpiElements;    // dpiAware or dpiAwareness, if there
};

ManifestText readManifest(const QByteArray &xml)
{
    ManifestText t;
    QXmlStreamReader r(xml);
    while (!r.atEnd()) {
        if (r.readNext() != QXmlStreamReader::StartElement)
            continue;
        const QString name = r.name().toString();
        if (name == QLatin1String("supportedOS"))
            t.supportedOs.insert(r.attributes().value(QLatin1String("Id")).toString().toLower());
        else if (name == QLatin1String("requestedExecutionLevel"))
            t.levels.append(r.attributes().value(QLatin1String("level")).toString());
        else if (name == QLatin1String("dpiAware") || name == QLatin1String("dpiAwareness"))
            t.dpiElements.append(name);
    }
    if (r.hasError())
        t.error = r.errorString();
    return t;
}

// The real version of Windows, from the kernel (as Qt asks:
// QOperatingSystemVersion), which no manifest changes.
RTL_OSVERSIONINFOW realVersion()
{
    RTL_OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    using RtlGetVersionFn = LONG(WINAPI *)(RTL_OSVERSIONINFOW *);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        if (auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion"))))
            fn(&v);
    }
    return v;
}

LRESULT CALLBACK plainWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

class TestManifest : public QObject
{
    Q_OBJECT

private:
    void checkManifestOf(HMODULE module, const QString &what)
    {
        const Manifests m = manifestsOf(module);
        QVERIFY2(m.names == QStringList{QStringLiteral("1")},
                 qPrintable(what + QStringLiteral(": RT_MANIFEST resources: [") + m.names.join(QLatin1String(", "))
                            + QStringLiteral("], one, resource 1, expected")));
        const ManifestText t = readManifest(m.first);
        QVERIFY2(t.error.isEmpty(), qPrintable(what + QStringLiteral(": the manifest isn't XML that reads: ") + t.error
                                               + QLatin1Char('\n') + QString::fromUtf8(m.first)));
        for (const QString &id : kSupportedOs)
            QVERIFY2(t.supportedOs.contains(id), qPrintable(what + QStringLiteral(": no supportedOS ") + id + QLatin1Char('\n')
                                                            + QString::fromUtf8(m.first)));
        // Qt sets the DPI awareness as it starts (per monitor, v2); a
        // manifest's would win, and Qt's call would fail.
        QVERIFY2(t.dpiElements.isEmpty(), qPrintable(what + QStringLiteral(": DPI awareness in the manifest: ")
                                                     + t.dpiElements.join(QLatin1String(", "))));
        // Never more rights than the user's. Microsoft's linker adds this
        // part (the owner's builds); llvm-mingw's adds none (the Wine build).
        for (const QString &level : t.levels)
            QCOMPARE(level, QStringLiteral("asInvoker"));
#ifdef _MSC_VER
        QVERIFY2(t.levels == QStringList{QStringLiteral("asInvoker")},
                 qPrintable(what + QStringLiteral(": requestedExecutionLevel: [") + t.levels.join(QLatin1String(", "))
                            + QStringLiteral("], one \"asInvoker\" (the linker's) expected")));
#endif
    }

private slots:
    void appCarriesTheManifest()
    {
        const QString exe = appExe();
        QVERIFY2(QFileInfo::exists(exe), qPrintable(QStringLiteral("no app at ") + exe));
        const HMODULE module = LoadLibraryExW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(exe).utf16()), nullptr,
                                              LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        QVERIFY2(module, qPrintable(QStringLiteral("can't open ") + exe + QStringLiteral(" to read its resources, error ")
                                    + QString::number(GetLastError())));
        checkManifestOf(module, exe);
        FreeLibrary(module);
    }

    void testProgramCarriesTheManifest()
    {
        checkManifestOf(GetModuleHandleW(nullptr), QStringLiteral("tst_manifest.exe"));
    }

    // Without a manifest that names Windows 8.1 or 10, Windows 8.1 and
    // later answer version questions as Windows 8 (6.2).
    void windowsGivesItsRealVersion()
    {
        const RTL_OSVERSIONINFOW real = realVersion();
        QVERIFY2(real.dwMajorVersion > 0, "the kernel gave no version (RtlGetVersion)");
        OSVERSIONINFOEXW want{};
        want.dwOSVersionInfoSize = sizeof want;
        want.dwMajorVersion = real.dwMajorVersion;
        want.dwMinorVersion = real.dwMinorVersion;
        DWORDLONG mask = 0;
        mask = VerSetConditionMask(mask, VER_MAJORVERSION, VER_GREATER_EQUAL);
        mask = VerSetConditionMask(mask, VER_MINORVERSION, VER_GREATER_EQUAL);
        const bool atLeast = VerifyVersionInfoW(&want, VER_MAJORVERSION | VER_MINORVERSION, mask);
        QVERIFY2(atLeast, qPrintable(QStringLiteral("Windows %1.%2 (build %3) says this program runs on an older one: "
                                                    "it didn't take the manifest's Windows versions")
                                         .arg(real.dwMajorVersion).arg(real.dwMinorVersion).arg(real.dwBuildNumber)));
    }

    // Windows 8 and later let a child window be layered only in a program
    // whose manifest names Windows 8.
    void childWindowCanBeLayered()
    {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = &plainWindowProc;
        wc.hInstance = instance;
        wc.lpszClassName = L"VpManifestTestWindow";
        QVERIFY(RegisterClassW(&wc));
        const HWND top = CreateWindowExW(0, wc.lpszClassName, L"manifest test", WS_OVERLAPPEDWINDOW,
                                         0, 0, 200, 150, nullptr, nullptr, instance, nullptr);
        QVERIFY2(top, qPrintable(QStringLiteral("no top-level window, error ") + QString::number(GetLastError())));
        const HWND child = CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName, L"", WS_CHILD | WS_VISIBLE,
                                           0, 0, 100, 100, top, nullptr, instance, nullptr);
        const DWORD createError = child ? 0 : GetLastError();
        const bool layered = child && (GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
        const bool alphaSet = child && SetLayeredWindowAttributes(child, 0, 255, LWA_ALPHA);
        const DWORD alphaError = alphaSet ? 0 : GetLastError();
        DestroyWindow(top);
        UnregisterClassW(wc.lpszClassName, instance);
        QVERIFY2(child, qPrintable(QStringLiteral("Windows refused a layered child window, error ") + QString::number(createError)));
        QVERIFY2(layered, "Windows made the child window without its layered style");
        QVERIFY2(alphaSet, qPrintable(QStringLiteral("SetLayeredWindowAttributes failed on the child window, error ")
                                      + QString::number(alphaError)));
    }
};

QTEST_APPLESS_MAIN(TestManifest)
#include "tst_manifest.moc"
