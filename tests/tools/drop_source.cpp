// Another app that drops files on the player, for tst_window's
// dropFromAnotherAppTakesTheKeyboard (Linux, X11): a program of its own, so
// the drop reaches the player through the X server's drag protocol (XDND)
// from another X client, as one from a file manager does, and the player
// is not the app the person was using.
//
//   drop_source X Y W H PATH...
//
// Shows a window at X,Y (W x H, the screen's pixels), takes the keyboard (X
// input focus) and prints "ready <X window id>". On a line "drop AX AY" on
// its input it drags PATH... as file URLs, as a file manager does, and lets
// go at AX,AY on the screen. Qt's own drag code does the XDND part; only the
// mouse is played by the program itself, so no xdotool or XTest is needed:
// the pointer is moved to AX,AY first (Qt's X11 drag finds the window under
// the real pointer, whatever position its mouse events carry), then the
// moves and the release go to Qt as a mouse's would. Prints
// "dropped <Qt::DropAction>" when the drop is done, and stays until its
// input closes, so the player can still read the dragged data.
#include <QApplication>
#include <QCursor>
#include <QDrag>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>
#include <QWidget>
#include <QWindow>

#include <cstdio>
#include <unistd.h>

namespace {

// Plays the mouse during the drag: moves over `at` until the target answers
// that it takes the drop (XdndStatus: QDrag::actionChanged), then lets go
// there. Lets go after 5 s anyway (the drag then ends with nothing taken).
void playMouse(QDrag *drag, QWindow *window, QPoint at)
{
    const QPointF local = window->mapFromGlobal(at);
    const QPointer<QWindow> guard(window);
    auto send = [guard, local, at](QEvent::Type type, Qt::MouseButtons buttons) {
        if (!guard)
            return;
        // Posted, as the window system's are: Qt's drag code reads them in
        // its own loop (QBasicDrag's event filter).
        QCoreApplication::postEvent(guard, new QMouseEvent(type, local, local, QPointF(at), Qt::LeftButton,
                                                           buttons, Qt::NoModifier));
    };
    auto *moves = new QTimer(drag);
    QObject::connect(moves, &QTimer::timeout, drag, [send] { send(QEvent::MouseMove, Qt::LeftButton); });
    moves->start(50);
    auto release = [moves, send] {
        if (!moves->isActive())
            return;
        moves->stop();
        send(QEvent::MouseButtonRelease, Qt::NoButton);
    };
    QObject::connect(drag, &QDrag::actionChanged, drag, [release](Qt::DropAction action) {
        if (action != Qt::IgnoreAction)
            release();
    });
    QTimer::singleShot(5000, drag, release);
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (argc < 6)
        return 2;
    const QRect geometry(atoi(argv[1]), atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
    QList<QUrl> urls;
    for (int i = 5; i < argc; ++i)
        urls.append(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[i])));

    QWidget window;
    window.setWindowTitle(QStringLiteral("vp-drop-source"));
    window.setGeometry(geometry);
    window.show();
    window.activateWindow();

    // Ready once the system gave this window the keyboard.
    QTimer readyCheck;
    QObject::connect(&readyCheck, &QTimer::timeout, &window, [&] {
        if (!window.isActiveWindow())
            return;
        readyCheck.stop();
        std::printf("ready %llu\n", static_cast<unsigned long long>(window.winId()));
        std::fflush(stdout);
    });
    readyCheck.start(20);

    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&input, &QSocketNotifier::activated, &window, [&] {
        char line[256];
        const ssize_t n = read(STDIN_FILENO, line, sizeof line - 1);
        if (n <= 0) {
            app.quit();
            return;
        }
        line[n] = '\0';
        int x = 0;
        int y = 0;
        if (std::sscanf(line, "drop %d %d", &x, &y) != 2)
            return;
        QTimer::singleShot(0, &window, [&window, &urls, x, y] {
            // The person's hand: the pointer over the drop point. Without
            // it the drop lands wherever the pointer happens to be.
            QCursor::setPos(QPoint(x, y));
            auto *drag = new QDrag(&window);
            auto *mime = new QMimeData;
            mime->setUrls(urls);
            drag->setMimeData(mime);
            playMouse(drag, window.windowHandle(), QPoint(x, y));
            const Qt::DropAction action = drag->exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
            std::printf("dropped %d\n", int(action));
            std::fflush(stdout);
        });
    });
    return app.exec();
}
