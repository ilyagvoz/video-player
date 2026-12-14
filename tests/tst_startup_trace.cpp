// The start-up timing log (src/player/StartupTrace, VP_STARTUP_LOG) keeps
// every line of every copy of the app that writes to it, as when Explorer
// starts one copy per selected file and they all open the log together.
// On Windows, QFile's Append mode moved to the end only once, at open, so
// copies that opened the log at once wrote over each other's lines (five
// copies under Wine left one "Qt started" line of five). Headless: copies
// of this program stand in for the app.
//
// A copy that opens the log after others wrote to it keeps their lines
// (Explorer doesn't start every copy at the same moment, and the PC check
// counts copies by their lines), and on Windows the log is opened by its
// extended-length path ("\\?\C:\..."), as QFile opened it, so a log path
// over 260 characters opens too.
//
// A copy that waits too long for its turn at the log (Windows: a mutex
// that lets one copy write at a time, as Wine's appends from several
// copies at once cut lines) writes its line later, whole, not beside the
// copy that has the turn.

#include "player/StartupTrace.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <memory>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

// Running as a Windows program under Wine (scripts/wine), not on Windows.
bool underWine()
{
#ifdef Q_OS_WIN
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
#else
    return false;
#endif
}

// Waits up to `ms` for a copy to end; true if it did. Under Wine it waits
// in the event loop, not with waitForFinished(). On Windows, QProcess
// watches the copy's process handle in the thread pool (QWinEventNotifier).
// waitForFinished() sees the copy end on this thread first and deletes that
// notifier, which first calls SetThreadpoolWait(NULL) and then
// WaitForThreadpoolWaitCallbacks(): after those, Windows starts no more
// callbacks. Wine 9.0's thread pool still can, when the handle was signalled
// just before (its wait thread doesn't check that the wait was cancelled;
// Wine 12 does). The late callback posts an event to the deleted notifier,
// and QCoreApplication's destructor crashes on it, after every test passed
// (about 1 run in 100 under Wine). In the event loop, the notifier's own
// callback ends the process, so none is left behind. On Windows, Linux and
// macOS the wait is waitForFinished(), as it was.
bool waitEnded(QProcess &p, int ms)
{
    if (!underWine())
        return p.waitForFinished(ms);
    return p.state() == QProcess::NotRunning
           || QTest::qWaitFor([&p] { return p.state() == QProcess::NotRunning; }, ms);
}

// childMain(): opens the log, says so with a file of its own, waits for the
// "go" file (VP_TEST_GO names it), then (after `delay` ms) writes `count`
// lines into the log.
int childMain()
{
    const QString dir = qEnvironmentVariable("VP_TEST_DIR");
    const QString id = qEnvironmentVariable("VP_TEST_CHILD");
    const int delay = qEnvironmentVariableIntValue("VP_TEST_DELAY");
    const int count = qEnvironmentVariableIntValue("VP_TEST_COUNT");
    const QString goName = qEnvironmentVariable("VP_TEST_GO");
    startuptrace::begin();   // opens VP_STARTUP_LOG, as main() does first
    QFile ready(dir + QStringLiteral("/ready-") + id);
    if (!ready.open(QIODevice::WriteOnly))
        return 2;
    ready.close();
    QElapsedTimer waited;
    waited.start();
    while (!QFile::exists(dir + QLatin1Char('/') + goName)) {
        if (waited.elapsed() > 60000)
            return 3;
        QThread::msleep(5);
    }
    if (delay > 0)
        QThread::msleep(delay);
    for (int i = 0; i < count; ++i)
        startuptrace::mark("copy writes", QStringLiteral("%1 line %2").arg(id).arg(i));
    return 0;
}

} // namespace

class TestStartupTrace : public QObject
{
    Q_OBJECT

    // Starts `copies` copies (numbered from `first`) that all open the log
    // before any of them writes, lets them write (the k-th after k * stagger
    // ms), waits for them to end, and returns all the log's lines. The log
    // is `logPath`, or timing.log in `dir`.
    static QStringList run(const QString &dir, int copies, int stagger, int count, int first = 1,
                           const QString &logPath = QString())
    {
        const QString log = logPath.isEmpty() ? dir + QStringLiteral("/timing.log") : logPath;
        const QString goName = QStringLiteral("go-%1").arg(first);
        std::vector<std::unique_ptr<QProcess>> procs;
        for (int k = 0; k < copies; ++k) {
            auto p = std::make_unique<QProcess>();
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("VP_STARTUP_LOG"), QDir::toNativeSeparators(log));
            env.insert(QStringLiteral("VP_TEST_DIR"), dir);
            env.insert(QStringLiteral("VP_TEST_CHILD"), QStringLiteral("copy%1").arg(first + k));
            env.insert(QStringLiteral("VP_TEST_GO"), goName);
            env.insert(QStringLiteral("VP_TEST_DELAY"), QString::number(k * stagger));
            env.insert(QStringLiteral("VP_TEST_COUNT"), QString::number(count));
            p->setProcessEnvironment(env);
            p->setProcessChannelMode(QProcess::ForwardedChannels);
            p->start(QCoreApplication::applicationFilePath(), {});
            procs.push_back(std::move(p));
        }
        // Every copy has its log open before the first line is written: if
        // one never says so, the run proves nothing, so it fails (no lines).
        QElapsedTimer waited;
        waited.start();
        for (int k = 0; k < copies; ++k) {
            const QString ready = dir + QStringLiteral("/ready-copy%1").arg(first + k);
            while (!QFile::exists(ready) && waited.elapsed() < 60000)
                QThread::msleep(5);
            if (!QFile::exists(ready)) {
                qWarning("copy %d didn't open the log within 60 s", first + k);
                for (auto &p : procs) {
                    p->kill();
                    waitEnded(*p, 30000);
                }
                return {};
            }
        }
        QFile go(dir + QLatin1Char('/') + goName);
        if (!go.open(QIODevice::WriteOnly))
            return {};
        go.close();
        for (auto &p : procs) {
            if (!waitEnded(*p, 60000)) {
                p->kill();
                waitEnded(*p, 30000);
            }
            if (p->exitStatus() != QProcess::NormalExit || p->exitCode() != 0)
                qWarning("a copy ended with %d", p->exitCode());
        }
        QFile f(log);
        if (!f.open(QIODevice::ReadOnly))
            return {};
        QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        if (!lines.isEmpty() && lines.last().isEmpty())
            lines.removeLast();
        return lines;
    }

    // "copyN line I" for copies first..last, `count` lines each.
    static QStringList linesOf(int first, int last, int count)
    {
        QStringList want;
        for (int k = first; k <= last; ++k)
            for (int i = 0; i < count; ++i)
                want << QStringLiteral("copy%1 line %2").arg(k).arg(i);
        return want;
    }

    // Every line whole ("vp.startup: <ms> ms (<wall>): copy writes: copyN line I"),
    // and every line of `want` there, once, and no other.
    static void checkAll(const QStringList &lines, QStringList want)
    {
        static const QRegularExpression whole(QStringLiteral(
            R"(^vp\.startup: \d+\.\d ms \(\d+\): copy writes: (copy\d+ line \d+)\r?$)"));
        QStringList got;
        for (const QString &l : lines) {
            const auto m = whole.match(l);
            QVERIFY2(m.hasMatch(), qPrintable(QStringLiteral("not a whole line: %1").arg(l)));
            got << m.captured(1);
        }
        got.sort();
        want.sort();
        QCOMPARE(got.size(), want.size());
        QCOMPARE(got, want);
    }

private slots:
    // Five copies open the log together, then write one line each, one
    // after another: each line must land after the ones before it, not
    // where the log ended when the copy opened it.
    void copiesOpenedTogetherKeepEveryLine()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        checkAll(run(dir.path(), 5, 150, 1), linesOf(1, 5, 1));
    }

    // Five copies write 200 lines each, all at the same time: no line is
    // lost, cut or mixed with another.
    void copiesWritingAtOnceKeepWholeLines()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        checkAll(run(dir.path(), 5, 0, 200), linesOf(1, 5, 200));
    }

    // Two copies write 3 lines each and end; then three more open the log
    // together and write: opening it never empties it, so the first two
    // copies' lines are still there. (A copy that opened the log emptied,
    // as CREATE_ALWAYS does on Windows, would lose them: the copies in the
    // tests above all open the log before any line is written.)
    void lateCopiesKeepEarlierLines()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        checkAll(run(dir.path(), 2, 0, 3), linesOf(1, 2, 3));
        if (QTest::currentTestFailed())
            return;
        checkAll(run(dir.path(), 3, 150, 1, 3), linesOf(1, 2, 3) + linesOf(3, 5, 1));
    }

    // The extended-length form of a full path, as QFile builds it.
    void extendedLengthForms()
    {
        using startuptrace::extendedLengthPath;
        QCOMPARE(extendedLengthPath(QStringLiteral("C:\\Users\\a\\timing.log")),
                 QStringLiteral("\\\\?\\C:\\Users\\a\\timing.log"));
        QCOMPARE(extendedLengthPath(QStringLiteral("\\\\server\\share\\timing.log")),
                 QStringLiteral("\\\\?\\UNC\\server\\share\\timing.log"));
        QCOMPARE(extendedLengthPath(QStringLiteral("\\\\?\\C:\\a\\timing.log")),
                 QStringLiteral("\\\\?\\C:\\a\\timing.log"));
        QCOMPARE(extendedLengthPath(QStringLiteral("\\\\?\\UNC\\server\\share\\timing.log")),
                 QStringLiteral("\\\\?\\UNC\\server\\share\\timing.log"));
        QCOMPARE(extendedLengthPath(QStringLiteral("\\\\.\\pipe\\log")), QStringLiteral("\\\\.\\pipe\\log"));
    }

    // Windows: the path begin() opens is full, with "\\", no "." or "..",
    // in the extended-length form: a relative path, "/" and ".." resolved.
    void windowsOpenPathIsFull()
    {
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString native = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(dir.path()).absoluteFilePath()));
        const QString want = startuptrace::extendedLengthPath(native + QStringLiteral("\\timing.log"));
        QVERIFY2(want.startsWith(QStringLiteral("\\\\?\\")), qPrintable(want));
        QCOMPARE(startuptrace::windowsOpenPath(native + QStringLiteral("\\timing.log")), want);
        QCOMPARE(startuptrace::windowsOpenPath(dir.path() + QStringLiteral("/sub/./../timing.log")), want);
        const QString before = QDir::currentPath();
        QVERIFY(QDir::setCurrent(dir.path()));
        const QString relative = startuptrace::windowsOpenPath(QStringLiteral("timing.log"));
        QDir::setCurrent(before);
        QCOMPARE(relative, want);
        QCOMPARE(startuptrace::windowsOpenPath(want), want);
#else
        QSKIP("Windows only: elsewhere the log opens by its own path");
#endif
    }

    // A log path over 260 characters: every copy opens it and keeps its
    // lines (on Windows only by the extended-length path: the plain one
    // stops at 260 characters, though Wine opens it).
    void longLogPathKeepsEveryLine()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString deep = dir.path();
        const QString part(60, QLatin1Char('d'));
        while (deep.size() < 300)
            deep += QLatin1Char('/') + part;
        QVERIFY(QDir().mkpath(deep));
        const QString log = deep + QStringLiteral("/timing.log");
        QVERIFY2(log.size() > 300, qPrintable(QString::number(log.size())));
        checkAll(run(dir.path(), 3, 100, 2, 1, log), linesOf(1, 3, 2));
    }

    // Windows: another copy holds the turn at the log for `holdMs` after the
    // copies start writing, far over the second each waits for it. Their
    // lines wait and go later, whole: with the next line that gets the
    // turn ("carried"), or as the copy ends ("at the end"). Before, each
    // went without the turn after that second, all five at once, which
    // under Wine cut lines.
    void aCopyThatWaitsTooLongKeepsItsLines_data()
    {
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("holdMs");
        // marks at about 0, 1 and 2 s (each waits 1 s): the first two wait
        // and go with the third, once the turn comes at 2.5 s
        QTest::newRow("carried") << 3 << 2500;
        // marks at about 0 and 1 s: both still wait when the copy ends,
        // which waits up to 5 s more, and gets the turn at 3.5 s
        QTest::newRow("at the end") << 2 << 3500;
    }

    void aCopyThatWaitsTooLongKeepsItsLines()
    {
#ifdef Q_OS_WIN
        QFETCH(int, count);
        QFETCH(int, holdMs);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.path() + QStringLiteral("/timing.log");
        const QString name = startuptrace::writeTurnName(QDir::toNativeSeparators(log));
        const QString go = dir.path() + QStringLiteral("/go-1");
        HANDLE taken = nullptr;
        bool held = false;   // this test made the mutex, and holds it
        std::thread holder;
        {
            // The mutex belongs to the thread that took it, so one thread
            // takes it, holds it until `holdMs` after "go", and lets it go.
            HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            QVERIFY(ready);
            holder = std::thread([&] {
                taken = CreateMutexW(nullptr, TRUE, reinterpret_cast<const wchar_t *>(name.utf16()));
                held = taken && GetLastError() != ERROR_ALREADY_EXISTS;
                SetEvent(ready);
                if (!held)
                    return;
                QElapsedTimer waited;
                waited.start();
                while (!QFile::exists(go) && waited.elapsed() < 120000)
                    QThread::msleep(5);
                QThread::msleep(holdMs);
                ReleaseMutex(taken);
            });
            WaitForSingleObject(ready, INFINITE);
            CloseHandle(ready);
        }
        const QStringList lines = held ? run(dir.path(), 5, 0, count, 1, log) : QStringList();
        holder.join();
        if (taken)
            CloseHandle(taken);
        QVERIFY2(held, "couldn't take the log's turn first");
        checkAll(lines, linesOf(1, 5, count));
#else
        QFETCH(int, count);
        QFETCH(int, holdMs);
        Q_UNUSED(count);
        Q_UNUSED(holdMs);
        QSKIP("Windows only: elsewhere each line goes whole without a turn (O_APPEND)");
#endif
    }
};

int main(int argc, char **argv)
{
    if (!qEnvironmentVariableIsEmpty("VP_TEST_CHILD"))
        return childMain();
    QCoreApplication app(argc, argv);
    TestStartupTrace test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_startup_trace.moc"
