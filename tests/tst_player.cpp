// MpvPlayer against real files, with libmpv decoding headless (vo=null,
// ao=null). Proves libmpv is linked, loads on this OS, decodes H.264/AAC/Opus
// and reports what the UI and the window-size logic rely on.

#include "player/MpvPlayer.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
QString media(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}
constexpr int kTimeoutMs = 10000;

// Shows mpv's warnings and errors in the test output, for failures on CI.
void showLog(MpvPlayer &player)
{
    QObject::connect(&player, &MpvPlayer::logMessage, [](const QString &level, const QString &text) {
        qInfo("mpv %s: %s", qPrintable(level), qPrintable(text));
    });
}
} // namespace

class TestPlayer : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qRegisterMetaType<MpvPlayer::EndReason>();
    }

    void reportsVideoSizeAndDuration()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy size(&player, &MpvPlayer::videoSizeChanged);

        // Paused, so a slow machine can't reach the end (which resets
        // these values) before they are checked.
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), media("clip_160x90.mp4"));
        QCOMPARE(player.currentFile(), media("clip_160x90.mp4"));

        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        QVERIFY(!size.isEmpty());
        QCOMPARE(size.last().first().toSize(), QSize(160, 90));
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
    }

    void playsToEndOfFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);

        QSignalSpy idle(&player, &MpvPlayer::idleChanged);
        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), media("clip_160x90.mp4"));
        QVERIFY(!position.isEmpty());
        QVERIFY(qAbs(player.position() - 2.0) < 0.2 || player.position() == 0.0);
        // Went busy while playing, then idle again after the end.
        QTRY_VERIFY_WITH_TIMEOUT(idle.count() >= 2 && player.isIdle(), kTimeoutMs);
    }

    void rotatedVideoReportsDisplaySize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("rotated_90.mp4"));
        // Stored as 160x90, shown rotated: the window logic needs 90x160.
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
    }

    void audioOnlyHasNoVideoSize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("tone.opus"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
        QVERIFY(!player.videoSize().isValid());
    }

    void videoSizeFollowsNewFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        player.load(media("rotated_90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.currentFile(), media("rotated_90.mp4"), kTimeoutMs);
        // Replacing a file ends the old one with Stop, naming the old file.
        QVERIFY(!ended.isEmpty());
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Stop);
        QCOMPARE(ended.first().at(1).toString(), media("clip_160x90.mp4"));
    }

    // Once for each video, also one of the same size as the last; not again
    // after a seek, and not for audio.
    void reportsEachVideoThatStarts()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy started(&player, &MpvPlayer::videoStarted);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();   // so no clip reaches its end meanwhile
        player.load(media("clip_30s.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, kTimeoutMs);
        QCOMPARE(started.last().at(0).toSize(), QSize(160, 90));
        QVERIFY(player.isVideoStarted());
        player.seek(10);
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 9, kTimeoutMs);
        QTest::qWait(200);
        QCOMPARE(started.count(), 1);

        player.load(media("clip_160x90.mp4"));   // the same size
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 2, kTimeoutMs);
        QCOMPARE(started.last().at(0).toSize(), QSize(160, 90));
        player.load(media("rotated_90.mp4"));    // another
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 3, kTimeoutMs);
        QCOMPARE(started.last().at(0).toSize(), QSize(90, 160));

        player.load(media("tone.opus"));
        QTRY_COMPARE_WITH_TIMEOUT(loaded.count(), 4, kTimeoutMs);
        QTest::qWait(500);
        QCOMPARE(started.count(), 3);
        QVERIFY(!player.isVideoStarted());
    }

    // An audio file's cover art is a picture, but no video that started.
    void coverArtIsNoVideo()
    {
        QTemporaryDir dir;
        QFile png(dir.filePath(QStringLiteral("cover.png")));
        QVERIFY(png.open(QIODevice::WriteOnly));
        png.write(QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9Q"
                                         "DwADhgGAWjR9awAAAABJRU5ErkJggg=="));
        png.close();

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy started(&player, &MpvPlayer::videoStarted);
        player.pause();
        player.setMpvProperty(QStringLiteral("cover-art-files"), png.fileName());
        player.load(media("tone.opus"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(1, 1), kTimeoutMs);
        QTest::qWait(500);
        QCOMPARE(started.count(), 0);
        QVERIFY(!player.isVideoStarted());
    }

    void pauseAndSeek()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        qInfo("loaded and paused at %.3f", player.position());

        player.seek(1.0);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 1.0) < 0.05,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        player.seekRelative(-0.5, /*exact=*/true);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 0.5) < 0.05,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        // A plain relative seek may land on an earlier keyframe.
        player.seekRelative(-0.3);
        QTRY_VERIFY2_WITH_TIMEOUT(player.position() <= 0.25,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);

        player.togglePause();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused(), kTimeoutMs);
    }

    void volumeAndMute()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setVolume(35);
        QTRY_COMPARE_WITH_TIMEOUT(player.volume(), 35.0, kTimeoutMs);
        player.setMuted(true);
        QTRY_VERIFY_WITH_TIMEOUT(player.isMuted(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("volume")).toDouble(), 35.0);
    }

    void reportsFailureForNonMedia()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(media("not_media.txt"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("not_media.txt"));
        QVERIFY(!failed.first().at(1).toString().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Error);
        QCOMPARE(ended.first().at(1).toString(), media("not_media.txt"));
    }

    void reportsFailureForMissingFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        player.load(media("does-not-exist.mkv"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("does-not-exist.mkv"));
    }
};

QTEST_GUILESS_MAIN(TestPlayer)
#include "tst_player.moc"
