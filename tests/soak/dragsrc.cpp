// Drag source for the manual drop test: a small window; pressing the mouse
// in it starts a real (XDND) drag of the files named on the command line.
// It stays alive a few seconds after the drop so the target can read the data.
#include <QApplication>
#include <QDrag>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QTimer>
#include <QUrl>
class Src : public QLabel {
public:
    QStringList files;
    void mousePressEvent(QMouseEvent *) override {
        auto *drag = new QDrag(this);
        auto *mime = new QMimeData;
        QList<QUrl> urls;
        for (const QString &f : files) urls << QUrl::fromLocalFile(f);
        mime->setUrls(urls);
        drag->setMimeData(mime);
        Qt::DropAction a = drag->exec(Qt::CopyAction);
        qInfo("drag finished: %d", int(a));
        QTimer::singleShot(4000, qApp, &QApplication::quit);
    }
};
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Src s;
    s.files = app.arguments().mid(1);
    s.setText("DRAG ME");
    s.setWindowTitle("dragsrc");
    s.resize(160, 100);
    s.move(10, 10);
    s.show();
    return app.exec();
}
