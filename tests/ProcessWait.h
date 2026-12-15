#pragma once

// Test-only: waiting for a helper program (a QProcess) to end, in a way that
// is safe under Wine 9.0 as well as on Windows, Linux and macOS.
//
//     QVERIFY(processwait::waitEnded(*p, 10000));   // in place of p->waitForFinished(10000)
//
// On Windows, QProcess watches the child's process handle in the thread
// pool (QWinEventNotifier). waitForFinished() sees the child end on the
// calling thread first and deletes that notifier, which calls
// SetThreadpoolWait(w, NULL, NULL) and then WaitForThreadpoolWaitCallbacks(w,
// TRUE): after those two calls Windows starts no more callbacks for w (the
// steps Microsoft documents for CloseThreadpoolWait). Wine 9.0's thread pool
// (Ubuntu 24.04's Wine, which scripts/wine uses) still can, when the handle
// was signalled just before: its wait thread doesn't check that the wait was
// cancelled (Wine 10.0 does, with update_serial). The late callback posts an
// event to the deleted notifier: a thread-pool thread crashes in postEvent,
// or QCoreApplication's destructor crashes on the event after every test
// passed (tst_startup_trace: about 1 run in 150 under Wine, #398).
//
// Under Wine, waitEnded() waits in the event loop instead, until the process
// is NotRunning: the notifier's own one-shot callback ends the process, and
// QProcess deletes the notifier when nothing is armed, so no late callback
// can exist. On Windows, Linux and macOS it is exactly waitForFinished(), as
// before, with the same timeout. Under Wine it returns true if the process
// has ended within `ms` (also if it had ended before the call), and
// exitStatus(), exitCode() and the output are set as after waitForFinished().
//
// tst_startup_trace has the same wait of its own (#398); it can move here.

#include <QProcess>
#include <QTest>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace processwait {

/// Running as a Windows program under Wine (scripts/wine), not on Windows.
inline bool underWine()
{
#ifdef Q_OS_WIN
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
#else
    return false;
#endif
}

/// Waits up to `ms` for `p` to end; true if it has. 30 s by default, as
/// waitForFinished().
inline bool waitEnded(QProcess &p, int ms = 30000)
{
    if (!underWine())
        return p.waitForFinished(ms);
    return p.state() == QProcess::NotRunning
           || QTest::qWaitFor([&p] { return p.state() == QProcess::NotRunning; }, ms);
}

}   // namespace processwait
