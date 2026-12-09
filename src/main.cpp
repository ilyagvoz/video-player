#include "instance/SingleInstance.h"
#include "player/MediaLength.h"
#include "ui/ExternalOpen.h"
#include "ui/MainWindow.h"
#include "ui/Notices.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QIcon>
#include <QSettings>
#include <QTextStream>
#include <QSurfaceFormat>

#include <algorithm>
#include <memory>

namespace {

/// Runs that a script drives (format tests, install checks) open a window of
/// their own and never hand their files to a player the person has open.
/// VP_INSTANCE_KEY turns the hand-off on anyway, under that key (tests).
bool isScriptedRun(const QCommandLineParser &parser, const QStringList &options)
{
    for (const QString &name : options) {
        if (parser.isSet(name))
            return true;
    }
    return false;
}

/// VP_SETTINGS_DIR: this run keeps its settings (window size and place,
/// volume, decoder notes) in an INI file under that folder, not where a
/// person's own copy keeps them (the registry on Windows, the Mac's
/// preferences, ~/.config on Linux). Every test and script that starts the
/// real app sets it, so a test run never changes what the person's player
/// remembers. Unset, as for everyone else, nothing changes.
void useSettingsDirFromEnvironment()
{
    const QString dir = qEnvironmentVariable("VP_SETTINGS_DIR");
    if (dir.isEmpty())
        return;
    const QString path = QDir(dir).absolutePath();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path);
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, path + QStringLiteral("/system"));
    qInfo("Settings: kept in %s (VP_SETTINGS_DIR)", qPrintable(QDir::toNativeSeparators(path)));
}

/// VP_TEST_COUNT_PAUSE_US, for the checks that quit the app while it still
/// counts a file's length (tests/tools/quit_during_count.py, run by ctest,
/// the Mac build script and the PC check kit): each count waits this many
/// microseconds at each step (an MP3 frame, an AVI chunk, a RealAudio
/// packet, a Motion JPEG picture), as a big file on a slow drive would make
/// it, so a small sample file counts for seconds on any computer. At most
/// a second a step. Unset, as for everyone else, nothing changes.
void useCountPauseFromEnvironment()
{
    const int us = qEnvironmentVariableIntValue("VP_TEST_COUNT_PAUSE_US");
    if (us <= 0)
        return;
    medialength::setScanPauseForTests(std::min(us, 1000000));
    qInfo("Length counts: %d us a step (VP_TEST_COUNT_PAUSE_US)", std::min(us, 1000000));
}

} // namespace

int main(int argc, char *argv[])
{
#ifdef Q_OS_MACOS
    // macOS only offers modern OpenGL as a 3.2+ core profile; mpv's renderer
    // needs it (the default legacy context is GL 2.1).
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setVersion(3, 2);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(format);
#endif

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Video Player"));
    QApplication::setOrganizationName(QStringLiteral("VideoPlayer"));
    QApplication::setApplicationVersion(QStringLiteral(VP_VERSION));
    useSettingsDirFromEnvironment();   // before anything reads a setting
    useCountPauseFromEnvironment();

    // The look (docs/design.md): stylesheet and window icon, compiled in.
    QFile qss(QStringLiteral(":/style/style.qss"));
    if (qss.open(QIODevice::ReadOnly))
        app.setStyleSheet(QString::fromUtf8(qss.readAll()));
#ifndef Q_OS_MACOS
    // Not on macOS: there the app's icon is the Dock's, and setting one here
    // would swap the bundle's icon.icns (with Apple's margins) for this
    // full-bleed picture while the app runs.
    if (QFile::exists(QStringLiteral(":/icons/app.png")))
        QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Plays video and audio files."));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("files"),
                                 QStringLiteral("Files or folders to play, in order."),
                                 QStringLiteral("[files...]"));
    const QCommandLineOption exitOnEnd(
        QStringLiteral("exit-on-end"),
        QStringLiteral("Quit after the last file; exit code 1 if any file failed to play."));
    parser.addOption(exitOnEnd);
    const QCommandLineOption mpvOption(
        QStringLiteral("mpv-option"),
        QStringLiteral("Set an mpv property before playing, e.g. ao=null (repeatable; for testing)."),
        QStringLiteral("name=value"));
    parser.addOption(mpvOption);
    QCommandLineOption testHooks(
        QStringLiteral("test-hooks"),
        QStringLiteral("For automated tests: lets a client of mpv's IPC ask for a picture of the video area."));
    testHooks.setFlags(QCommandLineOption::HiddenFromHelp);
    parser.addOption(testHooks);
    const QCommandLineOption noticesPath(
        QStringLiteral("notices-path"),
        QStringLiteral("Print where the third-party notices file is; exit code 1 if it is missing "
                       "(for install checks)."));
    parser.addOption(noticesPath);
    const QCommandLineOption newInstance(
        QStringLiteral("new-instance"),
        QStringLiteral("Open a window of its own, even if Video Player is already open."));
    parser.addOption(newInstance);
    parser.process(app);

    if (parser.isSet(noticesPath)) {
        const QString path = Notices::installedPath();
        QTextStream(stdout) << QDir::toNativeSeparators(path) << Qt::endl;
        return !path.isEmpty() && QFileInfo(path).isFile() ? 0 : 1;
    }

    QStringList files;
    for (const QString &arg : parser.positionalArguments()) {
        const QFileInfo info(arg);
        files.append(info.exists() ? info.absoluteFilePath() : arg);
    }

    // One window for all opens: if Video Player already runs, it plays
    // these files (SingleInstance), and this start ends here.
    std::unique_ptr<SingleInstance> instance;
    const QString testKey = qEnvironmentVariable("VP_INSTANCE_KEY");
    const bool scripted = isScriptedRun(parser, {QStringLiteral("exit-on-end"), QStringLiteral("mpv-option"),
                                                 QStringLiteral("test-hooks"), QStringLiteral("new-instance")});
    if (!testKey.isEmpty() || !scripted) {
        instance = std::make_unique<SingleInstance>(testKey.isEmpty() ? SingleInstance::defaultKey() : testKey);
        switch (instance->start(files)) {
        case SingleInstance::Role::Sent:
            return 0;
        case SingleInstance::Role::Primary:
            break;
        case SingleInstance::Role::Standalone:
            qWarning("Opening a window of its own: %s", qPrintable(instance->errorString()));
            instance.reset();
            break;
        }
    }

    MainWindow window;
    window.setExitOnEnd(parser.isSet(exitOnEnd));
    if (parser.isSet(testHooks))
        window.enableTestHooks();
    for (const QString &opt : parser.values(mpvOption)) {
        const qsizetype eq = opt.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            qWarning("Ignoring --mpv-option %s (expected name=value)", qPrintable(opt));
            continue;
        }
        window.player()->setMpvProperty(opt.left(eq), opt.mid(eq + 1));
    }
    // Files from Finder (macOS) and from later starts of the app.
    auto *external = new ExternalOpen(&window);
    app.installEventFilter(external);
    window.showRestored();   // the size and place it had last time

    if (instance) {
        QObject::connect(instance.get(), &SingleInstance::filesReceived,
                         external, &ExternalOpen::addFromOtherStart);
        // With the files of starts that come right after this one: Explorer
        // starts the app once per selected file.
        external->add(files);
    } else {
        window.openFiles(files);   // waits for the video surface if needed
    }

    return app.exec();
}
