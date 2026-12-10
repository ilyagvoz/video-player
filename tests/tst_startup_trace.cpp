// The start-up timing log (src/player/StartupTrace, VP_STARTUP_LOG) keeps
// every line of every copy of the app that writes to it, as when Explorer
// starts one copy per selected file and they all open the log together.
// On Windows, QFile's Append mode moved to the end only once, at open, so
// copies that opened the log at once wrote over each other's lines (five
// copies under Wine left one "Qt started" line of five). Headless: copies
// of this program stand in for the app.

#include "player/StartupTrace.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <memory>
#include <vector>

namespace {

// childMain(): opens the log, says so with a file of its own, waits for the
// "go" file, then (after `delay` ms) writes `count` lines into the log.
int childMain()
{
    const QString dir = qEnvironmentVariable("VP_TEST_DIR");
    const QString id = qEnvironmentVariable("VP_TEST_CHILD");
    const int delay = qEnvironmentVariableIntValue("VP_TEST_DELAY");
    const int count = qEnvironmentVariableIntValue("VP_TEST_COUNT");
    startuptrace::begin();   // opens VP_STARTUP_LOG, as main() does first
    QFile ready(dir + QStringLiteral("/ready-") + id);
    if (!ready.open(QIODevice::WriteOnly))
        return 2;
    ready.close();
    QElapsedTimer waited;
    waited.start();
    while (!QFile::exists(dir + QStringLiteral("/go"))) {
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

    // Starts `copies` copies that all open the log before any writes, lets
    // them write (copy k after k * stagger ms), and returns the log's lines.
    static QStringList run(const QString &dir, int copies, int stagger, int count)
    {
        const QString log = dir + QStringLiteral("/timing.log");
        std::vector<std::unique_ptr<QProcess>> procs;
        for (int k = 0; k < copies; ++k) {
            auto p = std::make_unique<QProcess>();
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("VP_STARTUP_LOG"), QDir::toNativeSeparators(log));
            env.insert(QStringLiteral("VP_TEST_DIR"), dir);
            env.insert(QStringLiteral("VP_TEST_CHILD"), QStringLiteral("copy%1").arg(k + 1));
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
            const QString ready = dir + QStringLiteral("/ready-copy%1").arg(k + 1);
            while (!QFile::exists(ready) && waited.elapsed() < 60000)
                QThread::msleep(5);
            if (!QFile::exists(ready)) {
                qWarning("copy %d didn't open the log within 60 s", k + 1);
                for (auto &p : procs) {
                    p->kill();
                    p->waitForFinished();
                }
                return {};
            }
        }
        QFile go(dir + QStringLiteral("/go"));
        if (!go.open(QIODevice::WriteOnly))
            return {};
        go.close();
        for (auto &p : procs) {
            if (!p->waitForFinished(60000)) {
                p->kill();
                p->waitForFinished();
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

    // Every line whole ("vp.startup: <ms> ms (<wall>): copy writes: copyN line I"),
    // and every copy's every line there, once.
    static void checkAll(const QStringList &lines, int copies, int count)
    {
        static const QRegularExpression whole(QStringLiteral(
            R"(^vp\.startup: \d+\.\d ms \(\d+\): copy writes: (copy\d+ line \d+)\r?$)"));
        QStringList got;
        for (const QString &l : lines) {
            const auto m = whole.match(l);
            QVERIFY2(m.hasMatch(), qPrintable(QStringLiteral("not a whole line: %1").arg(l)));
            got << m.captured(1);
        }
        QStringList want;
        for (int k = 1; k <= copies; ++k)
            for (int i = 0; i < count; ++i)
                want << QStringLiteral("copy%1 line %2").arg(k).arg(i);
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
        checkAll(run(dir.path(), 5, 150, 1), 5, 1);
    }

    // Five copies write 200 lines each, all at the same time: no line is
    // lost, cut or mixed with another.
    void copiesWritingAtOnceKeepWholeLines()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        checkAll(run(dir.path(), 5, 0, 200), 5, 200);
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
