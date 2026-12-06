// Window-size rules. Placeholder: the "window-size lock and fit button" task
// replaces these with real cases (lock keeps the window, fit removes bars).

#include "sizing/WindowSizing.h"

#include <QTest>

class TestSizing : public QObject
{
    Q_OBJECT
private slots:
    void invalidVideoGivesInvalidResult()
    {
        QVERIFY(!sizing::fittedVideoRect(QSize(), QRect(0, 0, 800, 600)).isValid());
        QVERIFY(!sizing::fitWindowToVideo(QSize(), QRect(0, 0, 1920, 1080), QMargins(),
                                          QRect(100, 100, 800, 600)).isValid());
    }
};

QTEST_GUILESS_MAIN(TestSizing)
#include "tst_sizing.moc"
