// MpvPlayer against real files, with libmpv decoding headless (vo=null,
// ao=null). Proves libmpv is linked, loads on this OS, decodes H.264/AAC/Opus
// and reports what the UI and the window-size logic rely on.

#include "player/MpvPlayer.h"

#include <QSignalSpy>
#include <QTest>

namespace {
QString media(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}
constexpr int kTimeoutMs = 15000;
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
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy size(&player, &MpvPlayer::videoSizeChanged);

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
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);

        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QVERIFY(!position.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
    }

    void rotatedVideoReportsDisplaySize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.load(media("rotated_90.mp4"));
        // Stored as 160x90, shown rotated: the window logic needs 90x160.
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
    }

    void audioOnlyHasNoVideoSize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(media("tone.opus"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
        QVERIFY(!player.videoSize().isValid());
    }

    void videoSizeFollowsNewFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.load(media("clip_160x90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(160, 90), kTimeoutMs);
        player.load(media("rotated_90.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(90, 160), kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.currentFile(), media("rotated_90.mp4"), kTimeoutMs);
    }

    void pauseAndSeek()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);

        player.seek(1.0);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.position() - 1.0) < 0.05, kTimeoutMs);
        player.seekRelative(-0.5);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.position() - 0.5) < 0.3, kTimeoutMs);

        player.togglePause();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPaused(), kTimeoutMs);
    }

    void volumeAndMute()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setVolume(35);
        QTRY_COMPARE_WITH_TIMEOUT(player.volume(), 35.0, kTimeoutMs);
        player.setMuted(true);
        QTRY_VERIFY_WITH_TIMEOUT(player.isMuted(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("volume")).toDouble(), 35.0);
    }

    void reportsFailureForNonMedia()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.load(media("not_media.txt"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("not_media.txt"));
        QVERIFY(!failed.first().at(1).toString().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), kTimeoutMs);
        QCOMPARE(ended.first().first().value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Error);
    }

    void reportsFailureForMissingFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        player.load(media("does-not-exist.mkv"));
        QVERIFY(failed.wait(kTimeoutMs));
        QCOMPARE(failed.first().at(0).toString(), media("does-not-exist.mkv"));
    }
};

QTEST_GUILESS_MAIN(TestPlayer)
#include "tst_player.moc"
