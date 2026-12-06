// The app itself, started as Explorer, Finder or a command line starts it:
//  - files given at launch play, in the order given;
//  - a later start hands its files to the window already open and ends at
//    once (no second window), and they play there at once;
//  - after a crash, nothing left behind stops the next start.
//
// Runs the built VideoPlayer program, so it needs a display (on Linux:
// xvfb-run). Each test uses its own VP_INSTANCE_KEY, so it never reaches a
// player the person has open, and its own settings folder.

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);
const QString kApp = QStringLiteral(VP_APP_PATH);

QString data(const char *name)
{
    return kData + QLatin1Char('/') + QLatin1String(name);
}

} // namespace

class TestLaunch : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;   // settings of the app under test
    QString m_key;

    QProcessEnvironment env() const
    {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.insert(QStringLiteral("VP_INSTANCE_KEY"), m_key);
        e.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), m_home.path());
        return e;
    }

    std::unique_ptr<QProcess> start(const QStringList &args, const QString &workDir = QString())
    {
        auto p = std::make_unique<QProcess>();
        p->setProcessEnvironment(env());
        p->setProcessChannelMode(QProcess::MergedChannels);
        if (!workDir.isEmpty())
            p->setWorkingDirectory(workDir);
        p->start(kApp, QStringList{QStringLiteral("--mpv-option"), QStringLiteral("ao=null")} + args);
        return p;
    }

    // The app logs "Playing <n>/<count>: <path>" for each file it starts.
    static QStringList played(const QString &log)
    {
        QStringList out;
        static const QRegularExpression re(QStringLiteral("^Playing \\d+/\\d+: (.*)$"),
                                           QRegularExpression::MultilineOption);
        for (auto it = re.globalMatch(log); it.hasNext();)
            out.append(it.next().captured(1).trimmed());
        return out;
    }

    // Reads what the app has printed so far, until `pred` holds.
    template <typename Pred>
    static bool waitLog(QProcess *p, QString *log, Pred pred, int timeoutMs = 20000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            p->waitForReadyRead(100);
            *log += QString::fromUtf8(p->readAll());
            if (pred(*log))
                return true;
            if (p->state() == QProcess::NotRunning)
                break;
        }
        *log += QString::fromUtf8(p->readAll());
        return pred(*log);
    }

    static void stop(QProcess *p)
    {
        if (p->state() == QProcess::NotRunning)
            return;
        p->terminate();
        if (!p->waitForFinished(5000)) {
            p->kill();
            p->waitForFinished(5000);
        }
    }

private slots:
    void initTestCase()
    {
        QVERIFY2(QFileInfo(kApp).isExecutable(), qPrintable(kApp));
        QVERIFY(m_home.isValid());
    }

    void init()
    {
        m_key = QStringLiteral("vp-test-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
    }

    // Files given at launch (a command line, or several files opened at
    // once) play, in the order given; the app quits after the last one with
    // --exit-on-end.
    void launchWithFilesPlaysThemInOrder()
    {
        auto app = start({QStringLiteral("--exit-on-end"), data("tone.mp3"), data("clip_160x90.mp4")});
        QVERIFY(app->waitForFinished(60000));
        const QString log = QString::fromUtf8(app->readAll());
        QVERIFY2(app->exitStatus() == QProcess::NormalExit && app->exitCode() == 0, qPrintable(log));
        QCOMPARE(played(log), (QStringList{data("tone.mp3"), data("clip_160x90.mp4")}));
    }

    // A start while the app is open: its files go to the open window, which
    // plays them at once (after the current file, as "Play now"), and the
    // start ends without a window of its own. A path relative to where it
    // was started still finds the file.
    void secondStartHandsFilesToOpenWindow()
    {
        auto first = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_30s.mp4")});
        QString log;
        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));

        QElapsedTimer timer;
        timer.start();
        auto second = start({QStringLiteral("tone.mp3"), data("clip_160x90.mp4")}, kData);
        QVERIFY(second->waitForFinished(15000));
        const QString secondLog = QString::fromUtf8(second->readAll());
        QVERIFY2(second->exitCode() == 0, qPrintable(secondLog));
        QVERIFY2(timer.elapsed() < 8000, "a start that hands its files over must end at once");
        QVERIFY2(played(secondLog).isEmpty(), "the second start must not play anything itself");

        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 2; }), qPrintable(log));
        QCOMPARE(played(log).at(1), data("tone.mp3"));
        QVERIFY(log.contains(QStringLiteral("Playing 2/3: ")));   // clip_30s, tone, clip_160x90
        QCOMPARE(first->state(), QProcess::Running);
        stop(first.get());
    }

    // A crash (killed, no clean-up) leaves the lock and the socket behind:
    // the next start must open and play as normal.
    void startAfterCrash()
    {
        auto first = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_30s.mp4")});
        QString log;
        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));
        first->kill();
        QVERIFY(first->waitForFinished(5000));

        QElapsedTimer timer;
        timer.start();
        auto next = start({QStringLiteral("--exit-on-end"), data("clip_160x90.mp4")});
        QVERIFY(next->waitForFinished(60000));
        const QString nextLog = QString::fromUtf8(next->readAll());
        QVERIFY2(next->exitCode() == 0, qPrintable(nextLog));
        QCOMPARE(played(nextLog), QStringList{data("clip_160x90.mp4")});
        QVERIFY2(timer.elapsed() < 30000, "what a crash left must not hold up the next start");
    }
};

QTEST_GUILESS_MAIN(TestLaunch)
#include "tst_launch.moc"
