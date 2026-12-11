// A window to drag files from, for walk.py: as a file manager does, it
// offers the files named in a list (one path a line, UTF-8) as a drag of
// file URLs when the mouse is pressed on it. walk.py presses, moves and
// releases the mouse with xdotool, so the drop reaches the player through
// the X server's own drag protocol (XDND), as a real drop does. Prints
// "drag ended <action>" when the drop is done, and stays open a few seconds
// more, as a file manager does, so the player can still read the data.
//
//   drag_source LIST_FILE
#include <QApplication>
#include <QDrag>
#include <QFile>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QTimer>
#include <QUrl>

#include <cstdio>

class Source : public QLabel
{
public:
    explicit Source(QList<QUrl> urls) : m_urls(std::move(urls))
    {
        setText(QStringLiteral("drag %1 item(s)").arg(m_urls.size()));
        setWindowTitle(QStringLiteral("vp-drag-source"));
        setAlignment(Qt::AlignCenter);
        resize(200, 150);
    }

protected:
    void mousePressEvent(QMouseEvent *) override
    {
        auto *drag = new QDrag(this);
        auto *mime = new QMimeData;
        mime->setUrls(m_urls);
        drag->setMimeData(mime);
        std::printf("drag started\n");
        std::fflush(stdout);
        const Qt::DropAction action = drag->exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
        std::printf("drag ended %d\n", int(action));
        std::fflush(stdout);
        QTimer::singleShot(5000, qApp, &QApplication::quit);
    }

private:
    QList<QUrl> m_urls;
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (argc < 2)
        return 2;
    QFile list(QString::fromLocal8Bit(argv[1]));
    if (!list.open(QIODevice::ReadOnly))
        return 2;
    QList<QUrl> urls;
    for (const QByteArray &line : list.readAll().split('\n')) {
        if (!line.isEmpty())
            urls.append(QUrl::fromLocalFile(QString::fromUtf8(line)));
    }
    Source source(urls);
    source.move(0, 0);
    source.show();
    std::printf("ready\n");
    std::fflush(stdout);
    return app.exec();
}
