#include "playlist/Playlist.h"

#include <QSignalSpy>
#include <QTest>

class TestPlaylist : public QObject
{
    Q_OBJECT
private slots:
    void emptyByDefault()
    {
        Playlist p;
        QVERIFY(p.isEmpty());
        QCOMPARE(p.currentIndex(), -1);
        QVERIFY(p.current().isEmpty());
        QVERIFY(!p.next());
        QVERIFY(!p.previous());
    }

    void setFilesSelectsFirst()
    {
        Playlist p;
        QSignalSpy current(&p, &Playlist::currentIndexChanged);
        p.setFiles({"a.mp4", "b.mkv", "c.mp3"});
        QCOMPARE(p.count(), 3);
        QCOMPARE(p.current(), QStringLiteral("a.mp4"));
        QCOMPARE(current.count(), 1);
    }

    void nextAndPreviousStopAtEnds()
    {
        Playlist p;
        p.setFiles({"a", "b"});
        QVERIFY(p.next());
        QCOMPARE(p.current(), QStringLiteral("b"));
        QVERIFY(!p.next());
        QCOMPARE(p.current(), QStringLiteral("b"));
        QVERIFY(p.previous());
        QVERIFY(!p.previous());
        QCOMPARE(p.currentIndex(), 0);
    }

    void appendKeepsCurrent()
    {
        Playlist p;
        p.append({"a"});
        QCOMPARE(p.currentIndex(), 0);
        p.next();
        p.append({"b", "c"});
        QCOMPARE(p.currentIndex(), 0);
        QCOMPARE(p.count(), 3);
    }
};

QTEST_GUILESS_MAIN(TestPlaylist)
#include "tst_playlist.moc"
