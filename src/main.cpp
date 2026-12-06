#include "playlist/MediaFiles.h"
#include "ui/MainWindow.h"
#include "ui/Notices.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QFileOpenEvent>
#include <QIcon>
#include <QTextStream>
#include <QSurfaceFormat>
#include <QTimer>

#include <utility>

namespace {

/// macOS delivers files opened from Finder ("Open With", double-click,
/// dropping on the Dock icon) as QFileOpenEvents, one per file. Collect the
/// ones that arrive together and open them as one playlist, in the same fixed
/// order as a drop (Finder sends them in its own order).
class FileOpenCollector : public QObject
{
public:
    explicit FileOpenCollector(MainWindow *window)
        : QObject(window)
        , m_window(window)
    {
        m_timer.setSingleShot(true);
        m_timer.setInterval(150);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            m_window->openFiles(media::orderDroppedItems(std::exchange(m_files, {})));
        });
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::FileOpen) {
            auto *open = static_cast<QFileOpenEvent *>(event);
            m_files.append(open->file().isEmpty() ? open->url().toString() : open->file());
            m_timer.start();
            return true;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    MainWindow *m_window;
    QStringList m_files;
    QTimer m_timer;
};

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

    // The look (docs/design.md): stylesheet and window icon, compiled in.
    QFile qss(QStringLiteral(":/style/style.qss"));
    if (qss.open(QIODevice::ReadOnly))
        app.setStyleSheet(QString::fromUtf8(qss.readAll()));
    if (QFile::exists(QStringLiteral(":/icons/app.png")))
        QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));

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
    parser.process(app);

    if (parser.isSet(noticesPath)) {
        const QString path = Notices::installedPath();
        QTextStream(stdout) << QDir::toNativeSeparators(path) << Qt::endl;
        return !path.isEmpty() && QFileInfo(path).isFile() ? 0 : 1;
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
    app.installEventFilter(new FileOpenCollector(&window));
    window.showRestored();   // the size and place it had last time

    QStringList files;
    for (const QString &arg : parser.positionalArguments()) {
        const QFileInfo info(arg);
        files.append(info.exists() ? info.absoluteFilePath() : arg);
    }
    window.openFiles(files);   // waits for the video surface if needed

    return app.exec();
}
