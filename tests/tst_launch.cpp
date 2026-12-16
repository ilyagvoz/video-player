// The app itself, started as Explorer, Finder or a command line starts it:
//  - several files given at launch play in a drop's order (by name), as
//    files dropped on its shortcut come grabbed file first;
//  - a later start hands its files to the window already open and ends at
//    once (no second window), and they play there at once;
//  - after a crash, nothing left behind stops the next start.
//
// Runs the built VideoPlayer program, so it needs a display (on Linux:
// xvfb-run). Each test uses its own VP_INSTANCE_KEY, so it never reaches a
// player the person has open, and VP_SETTINGS_DIR, so it never changes the
// window size, place or volume that the person's own player remembers (the
// last test checks that, on every system), and VP_NO_SYSTEM_MEDIA_KEYS, so
// it never takes the keyboard's media keys or the system's panel of what
// plays from the app the person listens with.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <memory>
#include <vector>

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

    QTemporaryDir m_settings;   // VP_SETTINGS_DIR: the settings of the app under test
    // Linux: a stand-in for the person's own ~/.config (XDG_CONFIG_HOME),
    // with settings in it, which no run of the app may change.
    QTemporaryDir m_home;
    QByteArray m_homeSettingsBefore;
    // macOS and Windows: what the person's own player has saved (the Mac's
    // preferences, the registry), read here and never written.
    QMap<QString, QVariant> m_nativeBefore;
    QString m_key;

    QString homeSettingsFile() const
    {
        return m_home.filePath(QStringLiteral("VideoPlayer/Video Player.conf"));
    }

    static QMap<QString, QVariant> nativeSettings()
    {
        QMap<QString, QVariant> out;
#ifndef Q_OS_LINUX
        const QSettings s(QStringLiteral("VideoPlayer"), QStringLiteral("Video Player"));
        for (const QString &k : s.allKeys())
            out.insert(k, s.value(k));
#endif
        return out;
    }

    QProcessEnvironment env() const
    {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.insert(QStringLiteral("VP_INSTANCE_KEY"), m_key);
        e.insert(QStringLiteral("VP_PLAIN_OPEN"), QStringLiteral("1"));
        e.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
        e.insert(QStringLiteral("XDG_CONFIG_HOME"), m_home.path());
        e.insert(QStringLiteral("VP_SETTINGS_DIR"), m_settings.path());
        // The system's media keys and panel stay the person's (main.cpp).
        e.insert(QStringLiteral("VP_NO_SYSTEM_MEDIA_KEYS"), QStringLiteral("1"));
        return e;
    }

    // `ownWindow`: no VP_INSTANCE_KEY, so a scripted run (--exit-on-end)
    // opens a window of its own, with no hand-off between starts.
    std::unique_ptr<QProcess> start(const QStringList &args, const QString &workDir = QString(),
                                    bool ownWindow = false)
    {
        auto p = std::make_unique<QProcess>();
        QProcessEnvironment e = env();
        if (ownWindow)
            e.remove(QStringLiteral("VP_INSTANCE_KEY"));
        p->setProcessEnvironment(e);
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
        QVERIFY(m_home.isValid() && m_settings.isValid());
        // A person who sized the window and set the volume before.
        QVERIFY(QDir(m_home.path()).mkpath(QStringLiteral("VideoPlayer")));
        QFile f(homeSettingsFile());
        QVERIFY(f.open(QIODevice::WriteOnly));
        m_homeSettingsBefore = "[playback]\nvolume=37\n\n[window]\nx=11\ny=22\nwidth=777\nheight=555\n";
        f.write(m_homeSettingsBefore);
        f.close();
        m_nativeBefore = nativeSettings();
    }

    void init()
    {
        m_key = QStringLiteral("vp-test-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
    }

    // Several files given at launch on one command line, as Explorer gives
    // the files dropped on the app's shortcut (the grabbed one first, then
    // the rest as the folder shows them), play in a drop's order: by name,
    // "2" before "10". The app quits after the last one with --exit-on-end.
    // Both ways a start opens them: in the one window for all starts, and
    // in a window of its own (a scripted run, or no single-instance server).
    void launchWithFilesPlaysThemInFolderOrder_data()
    {
        QTest::addColumn<bool>("ownWindow");
        QTest::newRow("the one window") << false;
        QTest::newRow("a window of its own") << true;
    }

    void launchWithFilesPlaysThemInFolderOrder()
    {
        QFETCH(bool, ownWindow);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString ep1 = dir.filePath(QStringLiteral("Ep 1.mp4"));
        const QString ep2 = dir.filePath(QStringLiteral("Ep 2.mp4"));
        const QString ep10 = dir.filePath(QStringLiteral("Ep 10.mp4"));
        for (const QString &ep : {ep1, ep2, ep10})
            QVERIFY(QFile::copy(data("clip_160x90.mp4"), ep));
        // At four times normal speed: the files end sooner, in the same order.
        auto app = start({QStringLiteral("--exit-on-end"), QStringLiteral("--mpv-option"), QStringLiteral("speed=4"),
                          ep2, ep1, ep10},
                         QString(), ownWindow);
        QVERIFY(app->waitForFinished(60000));
        const QString log = QString::fromUtf8(app->readAll());
        QVERIFY2(app->exitStatus() == QProcess::NormalExit && app->exitCode() == 0, qPrintable(log));
        QCOMPARE(played(log), (QStringList{ep1, ep2, ep10}));
    }

    // One file plays as given, also when its name isn't a file's (a stream).
    void launchWithOneFilePlaysIt()
    {
        auto app = start({QStringLiteral("--exit-on-end"), QStringLiteral("--mpv-option"), QStringLiteral("speed=4"),
                          data("tone.mp3")});
        QVERIFY(app->waitForFinished(60000));
        const QString log = QString::fromUtf8(app->readAll());
        QVERIFY2(app->exitStatus() == QProcess::NormalExit && app->exitCode() == 0, qPrintable(log));
        QCOMPARE(played(log), QStringList{data("tone.mp3")});
        // ... and left the system's media keys and panel to the person.
        QVERIFY2(log.contains(QStringLiteral("Media keys: the system's are left alone")), qPrintable(log));
    }

    // A start while the app is open: its files go to the open window, which
    // plays them at once (after the current file, as "Play now"), in a
    // drop's order (by name, whatever order the start gave them in), and the
    // start ends without a window of its own. A path relative to where it
    // was started still finds the file.
    void secondStartHandsFilesToOpenWindow()
    {
        auto first = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_30s.mp4")});
        QString log;
        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));

        QElapsedTimer timer;
        timer.start();
        auto second = start({data("tone.mp3"), QStringLiteral("clip_160x90.mp4")}, kData);
        QVERIFY(second->waitForFinished(15000));
        const QString secondLog = QString::fromUtf8(second->readAll());
        QVERIFY2(second->exitCode() == 0, qPrintable(secondLog));
        QVERIFY2(timer.elapsed() < 8000, "a start that hands its files over must end at once");
        QVERIFY2(played(secondLog).isEmpty(), "the second start must not play anything itself");

        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 2; }), qPrintable(log));
        QCOMPARE(played(log).at(1), data("clip_160x90.mp4"));
        QVERIFY(log.contains(QStringLiteral("Playing 2/3: ")));   // clip_30s, clip_160x90, tone
        QCOMPARE(first->state(), QProcess::Running);
        stop(first.get());
    }

    // Several files selected in Explorer and opened together: Explorer
    // starts the app once per file ("%1"), all at once. With the player
    // open, they join its list as one batch, in name order, right after the
    // current file, and the first of them plays; none replaces another.
    void severalFilesOpenedTogetherJoinOneList()
    {
        auto first = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_30s.mp4")});
        QString log;
        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));

        const QStringList picked{data("tone.mp3"), data("clip_160x90.mp4"), data("color_160x90.mp4")};
        std::vector<std::unique_ptr<QProcess>> starts;
        for (const QString &f : picked)
            starts.push_back(start({f}));
        for (auto &p : starts) {
            QVERIFY(p->waitForFinished(15000));
            QCOMPARE(p->exitCode(), 0);
        }
        QVERIFY2(waitLog(first.get(), &log, [](const QString &l) { return played(l).size() == 2; }), qPrintable(log));
        // One list of four: what played, then the three by name.
        QVERIFY2(log.contains(QStringLiteral("Playing 2/4: ") + data("clip_160x90.mp4")), qPrintable(log));
        stop(first.get());
    }

    // The same with no player open yet: one of the starts opens the window
    // and the others' files join its own, one list in name order.
    void severalFilesOpenedTogetherStartOneWindow()
    {
        const QStringList picked{data("tone.mp3"), data("color_160x90.mp4"), data("clip_160x90.mp4")};
        std::vector<std::unique_ptr<QProcess>> starts;
        for (const QString &f : picked)
            starts.push_back(start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), f}));
        // Two hand over their file and end; one stays open and plays.
        QElapsedTimer timer;
        timer.start();
        QProcess *window = nullptr;
        while (timer.elapsed() < 20000) {
            int ended = 0;
            for (auto &p : starts)
                ended += p->state() == QProcess::NotRunning;
            if (ended == 2)
                break;
            QTest::qWait(50);
        }
        for (auto &p : starts) {
            if (p->state() == QProcess::NotRunning)
                QCOMPARE(p->exitCode(), 0);
            else
                window = p.get();
        }
        QVERIFY2(window, "one start must stay open with the window");
        QString log;
        QVERIFY2(waitLog(window, &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Playing 1/3: ") + data("clip_160x90.mp4")), qPrintable(log));
        for (auto &p : starts)
            stop(p.get());
    }

    // A double-clicked file (the start's own file): the wait for the other
    // selected files, whose starts Explorer made with this one, counts from
    // the app's start. So the file is asked for 0.3 s after main() began,
    // or 0.1 s (ExternalOpen::kSettleMs) after the window can take the
    // other starts' files if that is later; not 0.3 s after the window is
    // up, which was half the time to its first picture
    // (docs/startup-time.md). Read from the app's own timing log
    // (vp.startup): the wait it planned, not a clock, so a busy machine
    // can't trip it; and the file plays.
    void launchedFileWaitsFromTheStart()
    {
        qputenv("QT_LOGGING_RULES", "vp.startup.info=true");
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_160x90.mp4")});
        qunsetenv("QT_LOGGING_RULES");
        QString log;
        QVERIFY2(waitLog(app.get(), &log, [](const QString &l) { return played(l).size() == 1; }), qPrintable(log));
        stop(app.get());
        static const QRegularExpression waitLine(
            QStringLiteral("vp\\.startup: ([\\d.]+) ms \\(\\d+\\): files from outside wait for the rest of "
                           "their batch: (\\d+) ms"));
        const QRegularExpressionMatch m = waitLine.match(log);
        QVERIFY2(m.hasMatch(), qPrintable(log));
        const double at = m.captured(1).toDouble();   // ms since main() began
        const int wait = m.captured(2).toInt();
        constexpr int kBatchMs = 300;
        constexpr int kSettleMs = 100;
        // The mark comes just after the wait is set, and a coarse timer may
        // say a few ms more than it was given: 20 ms over is allowed (the
        // old wait, 0.3 s after the window, was 0.1 s and more over).
        const double latest = std::max<double>(kBatchMs, at + kSettleMs) + 20;
        QVERIFY2(at + wait <= latest,
                 qPrintable(QStringLiteral("asked for %1 ms after the start (at %2 ms, then a wait of %3 ms); "
                                           "the latest: %4 ms")
                                .arg(at + wait).arg(at).arg(wait).arg(latest)));
        QVERIFY2(wait >= kSettleMs - 10, qPrintable(QString::number(wait)));
        QCOMPARE(played(log), QStringList{data("clip_160x90.mp4")});
    }

    // A double-clicked file is asked of mpv at once, as the window comes
    // up, not after the wait for the other selected files: mpv opens it and
    // decodes its first picture out of sight meanwhile, and when the wait
    // ends, the file it has open is the one played, not opened again
    // (MpvPlayer::preload(), docs/startup-time.md). From the app's own
    // timing log.
    void launchedFileIsAskedForAtOnce()
    {
        qputenv("QT_LOGGING_RULES", "vp.startup.info=true");
        auto app = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"), data("clip_160x90.mp4")});
        qunsetenv("QT_LOGGING_RULES");
        QString log;
        QVERIFY2(waitLog(app.get(), &log,
                         [](const QString &l) { return l.contains(QStringLiteral("picture on screen")); }),
                 qPrintable(log));
        stop(app.get());
        const auto at = [&log](const QString &step) {
            const QRegularExpression line(QStringLiteral("vp\\.startup: ([\\d.]+) ms \\(\\d+\\): ")
                                          + QRegularExpression::escape(step));
            const QRegularExpressionMatch m = line.match(log);
            return m.hasMatch() ? m.captured(1).toDouble() : -1.0;
        };
        const QString file = data("clip_160x90.mp4");
        const double ahead = at(QStringLiteral("file asked of mpv ahead, out of sight: ") + file);
        const double wait = at(QStringLiteral("files from outside wait for the rest of their batch"));
        const double batch = at(QStringLiteral("batch complete"));
        const double taken = at(QStringLiteral("file asked of mpv (opened ahead): ") + file);
        QVERIFY2(ahead >= 0 && wait >= 0 && batch >= 0 && taken >= 0, qPrintable(log));
        QVERIFY2(ahead <= wait, "mpv must be asked for the file before the batch's wait begins");
        QVERIFY(taken >= batch);
        QVERIFY2(!log.contains(QStringLiteral("file asked of mpv: ")), "the file must not be opened a second time");
        QCOMPARE(played(log), QStringList{file});
    }

    // The same for a file double-clicked while the app is open with nothing
    // in it (started with no file, from the Start menu or the Dock): the
    // later start hands it over, and the open window asks mpv for it at
    // once, out of sight, while the batch waits for other selected files.
    // That same open plays: its first picture is decoded during the wait,
    // instead of after it (docs/startup-time.md).
    void fileHandedToAnEmptyWindowIsAskedForAtOnce()
    {
        qputenv("QT_LOGGING_RULES", "vp.startup.info=true");
        auto first = start({QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf")});
        qunsetenv("QT_LOGGING_RULES");
        QString log;
        QVERIFY2(waitLog(first.get(), &log,
                         [](const QString &l) { return l.contains(QStringLiteral("video surface ready")); }),
                 qPrintable(log));
        const QString file = data("clip_160x90.mp4");
        auto second = start({file});
        QVERIFY(second->waitForFinished(15000));
        QVERIFY2(second->exitCode() == 0, qPrintable(QString::fromUtf8(second->readAll())));
        QVERIFY2(waitLog(first.get(), &log,
                         [](const QString &l) { return l.contains(QStringLiteral("picture on screen")); }),
                 qPrintable(log));
        stop(first.get());
        const auto at = [&log](const QString &step) {
            const QRegularExpression line(QStringLiteral("vp\\.startup: ([\\d.]+) ms \\(\\d+\\): ")
                                          + QRegularExpression::escape(step));
            const QRegularExpressionMatch m = line.match(log);
            return m.hasMatch() ? m.captured(1).toDouble() : -1.0;
        };
        const double ahead = at(QStringLiteral("file asked of mpv ahead, out of sight: ") + file);
        const double wait = at(QStringLiteral("files from outside wait for the rest of their batch"));
        const double batch = at(QStringLiteral("batch complete"));
        const double taken = at(QStringLiteral("file asked of mpv (opened ahead): ") + file);
        QVERIFY2(ahead >= 0, "mpv must be asked for the file as it is handed over, not once its batch is complete");
        QVERIFY2(wait >= 0 && batch >= 0 && taken >= 0, qPrintable(log));
        QVERIFY2(ahead <= wait, "mpv must be asked for the file before the batch's wait begins");
        QVERIFY(taken >= batch);
        QVERIFY2(!log.contains(QStringLiteral("file asked of mpv: ")), "the file must not be opened a second time");
        QCOMPARE(played(log), QStringList{file});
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
        auto next = start({QStringLiteral("--exit-on-end"), QStringLiteral("--mpv-option"), QStringLiteral("speed=4"),
                           data("clip_160x90.mp4")});
        QVERIFY(next->waitForFinished(60000));
        const QString nextLog = QString::fromUtf8(next->readAll());
        QVERIFY2(next->exitCode() == 0, qPrintable(nextLog));
        QCOMPARE(played(nextLog), QStringList{data("clip_160x90.mp4")});
        QVERIFY2(timer.elapsed() < 30000, "what a crash left must not hold up the next start");
    }

    // Last, after every run above: the person's own settings are as they
    // were, and the runs kept theirs in VP_SETTINGS_DIR instead. No app run
    // of its own; the runs above saved their window size as they quit.
    void runsLeaveThePersonsSettingsAlone()
    {
        QFile f(homeSettingsFile());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), m_homeSettingsBefore);
        QCOMPARE(QDir(m_home.filePath(QStringLiteral("VideoPlayer"))).entryList(QDir::Files | QDir::Hidden),
                 QStringList{QStringLiteral("Video Player.conf")});
        // (A player of the person's own, open meanwhile and moved, would
        // also change these.)
        QVERIFY2(nativeSettings() == m_nativeBefore, "the person's own saved settings changed");

        // ... because the app kept them here, in VideoPlayer/Video Player.ini.
        const QString ownFile = m_settings.filePath(QStringLiteral("VideoPlayer/Video Player.ini"));
        QVERIFY2(QFileInfo::exists(ownFile), qPrintable(ownFile));
        const QSettings own(ownFile, QSettings::IniFormat);
        QVERIFY2(own.contains(QStringLiteral("window/width")), qPrintable(own.allKeys().join(u' ')));
    }
};

QTEST_GUILESS_MAIN(TestLaunch)
#include "tst_launch.moc"
