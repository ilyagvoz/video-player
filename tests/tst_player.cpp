// MpvPlayer against real files, with libmpv decoding headless (vo=null,
// ao=null). Proves libmpv is linked, loads on this OS, decodes H.264/AAC/Opus,
// plays MIDI through the app's synthesizer, and reports what the UI and the
// window-size logic rely on.

#include "HoldMpv.h"
#include "Skip.h"
#include "player/MediaLength.h"
#include "player/MidiStream.h"
#include "player/MpvPlayer.h"

#include <mpv/client.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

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

// Writes a song (a quiet 440 Hz tone, mono 16-bit PCM WAV at
// 8 kHz) of `seconds` to `path`: long enough for 5-second jumps, with no
// file in tests/data.
bool writeToneWav(const QString &path, int seconds)
{
    constexpr quint32 rate = 8000;
    constexpr double pi = 3.14159265358979323846;
    const quint32 samples = rate * quint32(seconds);
    QByteArray data;
    data.reserve(int(44 + samples * 2));
    auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) data.append(char((v >> (8 * i)) & 0xff)); };
    auto u16 = [&](quint16 v) { data.append(char(v & 0xff)); data.append(char(v >> 8)); };
    data.append("RIFF");
    u32(36 + samples * 2);
    data.append("WAVEfmt ");
    u32(16);
    u16(1);            // PCM
    u16(1);            // mono
    u32(rate);
    u32(rate * 2);     // bytes per second
    u16(2);            // bytes per frame
    u16(16);           // bits per sample
    data.append("data");
    u32(samples * 2);
    for (quint32 i = 0; i < samples; ++i)
        u16(quint16(qint16(2000 * std::sin(2 * pi * 440 * double(i) / rate))));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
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

    // The helper that waits for mpv to play a file knows that file by its
    // name, which mpv on Windows gives back rewritten (whole, backslashes):
    // other spellings of the same file count, another file doesn't.
    void testHelperKnowsTheSameFile()
    {
        const QString clip = media("clip_160x90.mp4");
        const QFileInfo info(clip);
        QVERIFY(info.exists());
        QVERIFY(holdmpv::sameFile(clip, clip));
        QVERIFY(holdmpv::sameFile(info.absolutePath() + QStringLiteral("/../") + info.dir().dirName()
                                      + QStringLiteral("/./clip_160x90.mp4"),
                                  clip));
        QVERIFY(holdmpv::sameFile(QDir::current().relativeFilePath(clip), clip));
        QVERIFY(!holdmpv::sameFile(media("tone.opus"), clip));
        QVERIFY(!holdmpv::sameFile(info.absolutePath(), clip));
        QVERIFY(!holdmpv::sameFile(QString(), clip));
        QVERIFY(!holdmpv::sameFile(info.absolutePath() + QStringLiteral("/missing.mp4"), clip));
#ifdef Q_OS_WIN
        QVERIFY(holdmpv::sameFile(QDir::toNativeSeparators(info.absoluteFilePath()), clip));
        QVERIFY(holdmpv::sameFile(QDir::toNativeSeparators(info.absoluteFilePath()).toUpper(), clip));
#endif
    }

    void reportsVideoSizeAndDuration()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy size(&player, &MpvPlayer::videoSizeChanged);
        // When it says the file is loaded, the player is no longer idle,
        // even if mpv's own word on that is still to come (held back here,
        // as on a busy computer): a file added to a list in that moment
        // would take over playback. First mpv settles, idle.
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle() && player.getMpvProperty(QStringLiteral("idle-active")).toBool(),
                                 kTimeoutMs);
        bool idleWhenLoaded = true;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&] { idleWhenLoaded = player.isIdle(); });

        // Paused, so a slow machine can't reach the end (which resets
        // these values) before they are checked.
        player.pause();
        player.load(media("clip_160x90.mp4"));
        QVERIFY(holdmpv::untilPlaying(player, media("clip_160x90.mp4")));
        QVERIFY(loaded.wait(kTimeoutMs));
        QVERIFY(!idleWhenLoaded);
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
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);

        QSignalSpy idle(&player, &MpvPlayer::idleChanged);
        // Four times normal speed: to the end sooner, the end the same.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), media("clip_160x90.mp4"));
        QVERIFY(!position.isEmpty());
        QVERIFY(qAbs(player.position() - 2.0) < 0.2 || player.position() == 0.0);
        // Went busy while playing, then idle again after the end.
        QTRY_VERIFY_WITH_TIMEOUT(idle.count() >= 2 && player.isIdle(), kTimeoutMs);
        QVERIFY(incomplete.isEmpty());   // a whole file is not "cut short"
    }

    // An interrupted download: the first half of a file whose index comes
    // first. The half that is there plays, then the player says the file
    // ended early.
    void saysWhenAFileIsCutShort()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("half.mp4"));
        QVERIFY(QFile::copy(media("clip_160x90.mp4"), path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.resize(file.size() / 2));
        file.close();

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy incomplete(&player, &MpvPlayer::fileIncomplete);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        player.load(path);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(incomplete.count(), 1);
        QCOMPARE(incomplete.first().at(0).toString(), path);
        QVERIFY(failed.isEmpty());
    }

    // The reason shown for a file that can't be played says what is wrong
    // in plain words.
    // Windows: a path too long for plain CreateFileW (what mpv opens files
    // with) goes to mpv with the "\\?\" prefix, whole and with
    // backslashes; short paths, links and other systems' paths as they are.
    void longWindowsPathsGetThePrefix()
    {
        const QString dir = QStringLiteral("C:/Users/me/Videos/") + QString(240, QLatin1Char('x'));
        const QString winDir = QStringLiteral("C:\\Users\\me\\Videos\\") + QString(240, QLatin1Char('x'));
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/Ünï ✨ #1.mp4"), true),
                 QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\Ünï ✨ #1.mp4"));
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/sub/../a.mp4"), true),
                 QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\a.mp4"));
        QCOMPARE(MpvPlayer::pathForMpv(QStringLiteral("//server/share/") + QString(240, QLatin1Char('y')) + QStringLiteral("/a.mp4"), true),
                 QStringLiteral("\\\\?\\UNC\\server\\share\\") + QString(240, QLatin1Char('y')) + QStringLiteral("\\a.mp4"));
        const QString already = QStringLiteral("\\\\?\\") + winDir + QStringLiteral("\\a.mp4");
        QCOMPARE(MpvPlayer::pathForMpv(already, true), already);
        // Left as they are:
        const QString shortPath = QStringLiteral("C:/Users/me/Videos/Café #1.mp4");
        QCOMPARE(MpvPlayer::pathForMpv(shortPath, true), shortPath);
        const QString url = QStringLiteral("https://example.com/") + QString(300, QLatin1Char('z')) + QStringLiteral(".mp4");
        QCOMPARE(MpvPlayer::pathForMpv(url, true), url);
        QCOMPARE(MpvPlayer::pathForMpv(dir + QStringLiteral("/a.mp4"), false), dir + QStringLiteral("/a.mp4"));
    }

    void describesWhyAFileCantPlay()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString empty = dir.filePath(QStringLiteral("empty.mkv"));
        const QString midi = dir.filePath(QStringLiteral("song.mid"));
        QFile e(empty);
        QVERIFY(e.open(QIODevice::WriteOnly));
        e.close();
        QFile m(midi);
        QVERIFY(m.open(QIODevice::WriteOnly));
        m.write(QByteArray::fromHex("4d54686400000006000000010060"));
        m.close();

        const auto reasonFor = [](const QString &path) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            QSignalSpy failed(&player, &MpvPlayer::loadFailed);
            player.load(path);
            return failed.wait(kTimeoutMs) ? failed.first().at(1).toString() : QString();
        };
        // Each reason is asked for once: every call starts a player.
        const QString emptyReason = reasonFor(empty);
        QVERIFY2(emptyReason.contains(QLatin1String("empty")), qPrintable(emptyReason));
        // A MIDI header without any notes: a broken MIDI file.
        const QString midiReason = reasonFor(midi);
        QVERIFY2(midiReason.contains(QLatin1String("MIDI file, but it is damaged")), qPrintable(midiReason));
        const QString textReason = reasonFor(media("not_media.txt"));
        QVERIFY2(textReason.contains(QLatin1String("not a video or audio file")), qPrintable(textReason));
        const QString goneReason = reasonFor(dir.filePath(QStringLiteral("gone.mp4")));
        QVERIFY2(goneReason.contains(QLatin1String("no longer there")), qPrintable(goneReason));
    }

    // MIDI is notes, not sound: the app's synthesizer plays them
    // (MidiStream.h) and mpv gets a WAV. Length, seeking and the end of the
    // file work as for any audio file, and everything reported names the
    // .mid file.
    void playsMidiFiles()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(&player, &MpvPlayer::loadFailed);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        player.pause();
        player.load(media("tune.mid"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QCOMPARE(loaded.first().first().toString(), media("tune.mid"));
        // 2 s of notes and the 1 s release tail.
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 3.0) < 0.05, kTimeoutMs);
        QTRY_COMPARE_WITH_TIMEOUT(player.getMpvProperty(QStringLiteral("audio-codec-name")).toString(),
                                  QStringLiteral("pcm_s16le"), kTimeoutMs);
        player.seek(2.7);
        player.play();
        QVERIFY(ended.wait(kTimeoutMs));
        QCOMPARE(ended.first().at(0).value<MpvPlayer::EndReason>(), MpvPlayer::EndReason::Eof);
        QCOMPARE(ended.first().at(1).toString(), media("tune.mid"));
        QVERIFY(failed.isEmpty());
    }

    // The synthesizer makes sound: the notes are heard (piano, bass, drums),
    // the tail fades to silence, and an .rmi (the same song in a RIFF
    // wrapper) sounds the same.
    void midiSynthesizerMakesSound()
    {
        QFile f(media("tune.mid"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray song = f.readAll();
        const QString font = midi::findSoundFont();
        QVERIFY2(!font.isEmpty(), "no TimGM6mb.sf2 beside the test");

        const midi::SongInfo info = midi::songInfo(song);
        QVERIFY(info.ok);
        QCOMPARE(info.notes, 4 * 3 + 2 + 8 + 2 + 2);   // chords, bass, hi-hat, kick, snare
        QVERIFY(qAbs(info.lengthMs - 1990) <= 1);       // the last note ends 10 ms before 2 s
        const QByteArray pcm = midi::renderAll(song, font);
        const qsizetype frames = qsizetype(info.lengthMs + midi::kTailMs) * midi::kSampleRate / 1000;
        QCOMPARE(pcm.size(), frames * midi::kChannels * 2);

        const auto peak = [&](double from, double to) {
            const auto *s = reinterpret_cast<const qint16 *>(pcm.constData());
            Q_ASSERT(qsizetype(to * midi::kSampleRate) * midi::kChannels * 2 <= pcm.size());
            int p = 0;
            for (qsizetype i = qsizetype(from * midi::kSampleRate) * midi::kChannels;
                 i < qsizetype(to * midi::kSampleRate) * midi::kChannels; ++i)
                p = std::max(p, std::abs(int(s[i])));
            return p;
        };
        QVERIFY2(peak(0.0, 0.5) > 4000, qPrintable(QString::number(peak(0.0, 0.5))));
        QVERIFY2(peak(1.5, 2.0) > 4000, qPrintable(QString::number(peak(1.5, 2.0))));
        QVERIFY2(peak(2.88, 2.98) < 300, qPrintable(QString::number(peak(2.88, 2.98))));
        QVERIFY(peak(0.0, 2.98) < 32767);   // no clipping

        QByteArray rmi = "RIFF" + QByteArray(4, '\0') + "RMIDdata";
        const quint32 n = quint32(song.size());
        rmi += QByteArray(reinterpret_cast<const char *>(&n), 4) + song;   // little-endian hosts
        QCOMPARE(midi::renderAll(rmi, font), pcm);
        // A chunk that claims more bytes than the file has: refused, no crash.
        QVERIFY(midi::midiData("RIFF" + QByteArray(4, '\0') + "RMIDdata" + QByteArray(4, '\xff') + "MThd").isEmpty());
    }

    // Without the instrument sounds, the message says what is missing.
    void saysWhenTheInstrumentSoundsAreMissing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString song = dir.filePath(QStringLiteral("song.mid"));
        QVERIFY(QFile::copy(media("tune.mid"), song));
        qputenv("VP_SOUNDFONT", dir.filePath(QStringLiteral("gone.sf2")).toUtf8());
        const QString reason = MpvPlayer::describeLoadError(song, MPV_ERROR_LOADING_FAILED);
        qunsetenv("VP_SOUNDFONT");
        QVERIFY2(reason.contains(QLatin1String("instrument sounds")), qPrintable(reason));
        QVERIFY2(reason.contains(midi::soundFontFileName()), qPrintable(reason));
        // A sound device that fails is not blamed on the MIDI file.
        QVERIFY(!MpvPlayer::describeLoadError(song, MPV_ERROR_AO_INIT_FAILED).contains(QLatin1String("MIDI")));
    }

    void holdsTheLastFrameAtTheEnd()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy reached(&player, &MpvPlayer::reachedEnd);
        player.setHoldAtEnd(true);
        // Four times normal speed: the 2 s clip is played to its end three
        // times; the ends are the same.
        player.setMpvProperty(QStringLiteral("speed"), 4.0);
        player.load(media("clip_160x90.mp4"));
        player.play();
        QVERIFY(reached.wait(kTimeoutMs));
        QVERIFY(player.isAtEnd());
        QVERIFY(!player.isIdle());
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QCOMPARE(player.currentFile(), media("clip_160x90.mp4"));
        QVERIFY(ended.isEmpty());   // still loaded

        // Seeking back leaves the end; playing on reaches it again.
        player.seek(0.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isAtEnd() && qAbs(player.position() - 0.5) < 0.1, kTimeoutMs);
        player.play();
        QVERIFY(reached.wait(kTimeoutMs));
        QCOMPARE(reached.count(), 2);

        // A file loaded there is no longer at the end, even if mpv's own
        // word on that is still to come (held back here, as on a busy
        // computer). Turned off, the next end unloads the file as before.
        bool atEndWhenLoaded = true;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&] { atEndWhenLoaded = player.isAtEnd(); });
        player.setHoldAtEnd(false);
        player.load(media("tone.opus"));
        player.play();
        QVERIFY(holdmpv::untilPlaying(player, media("tone.opus")));
        QTRY_VERIFY_WITH_TIMEOUT(player.currentFile() == media("tone.opus"), kTimeoutMs);
        QVERIFY(!atEndWhenLoaded);
        QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty() && ended.last().at(0).value<MpvPlayer::EndReason>()
                                     == MpvPlayer::EndReason::Eof, kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(player.isIdle(), kTimeoutMs);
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

    // The size the window rules and Fit work from is the shape the picture
    // is shown in, for every way that differs from the size stored in the
    // file: turned by the file's display matrix (phone video), pixels that
    // aren't square (DVD, HDV camcorders), and both at once. The height of
    // the stored frames, turned like the picture, comes with it (Fit needs
    // it for tall pixels, sizing::mpvPictureRect()). Headless, mpv turns the
    // picture with a filter (vo=null can't turn it); the real window's
    // renderer turns it itself, which tst_window_size checks. Not here: wide
    // pixels that are also turned. mpv's filter keeps the pixels' shape
    // unturned (shown 568x720), the renderer turns it too (480x853), and the
    // app only ever plays through the renderer.
    void displaySizeOfTurnedAndNonSquareVideo_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QSize>("shown");
        QTest::addColumn<int>("sourceHeight");
        QTest::newRow("turned 90") << "color_160x90_rotated90.mp4" << QSize(90, 160) << 160;
        QTest::newRow("turned 180") << "color_160x90_rotated180.mp4" << QSize(160, 90) << 90;
        QTest::newRow("phone, turned 270") << "color_1280x720_rotated270.mp4" << QSize(720, 1280) << 1280;
        QTest::newRow("4:3 DVD, 8:9 pixels") << "color_720x480_tallpixels.mp4" << QSize(720, 540) << 480;
        QTest::newRow("16:9 DVD, 32:27 pixels") << "color_720x480_widepixels.mp4" << QSize(853, 480) << 480;
        QTest::newRow("16:9 PAL DVD, 64:45 pixels") << "color_720x576_widepixels.mp4" << QSize(1024, 576) << 576;
        QTest::newRow("4:3 PAL DVD, 16:15 pixels") << "color_720x576_43pixels.mp4" << QSize(768, 576) << 576;
        QTest::newRow("HDV 1440x1080, 4:3 pixels") << "color_1440x1080_anamorphic.mp4" << QSize(1920, 1080) << 1080;
    }

    void displaySizeOfTurnedAndNonSquareVideo()
    {
        QFETCH(QString, file);
        QFETCH(QSize, shown);
        QFETCH(int, sourceHeight);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media(qPrintable(file)));
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), shown, kTimeoutMs);
        QCOMPARE(player.videoSourceHeight(), sourceHeight);
    }

    // From load() until the new file's first picture shows, videoSize() is
    // still the last file's; isVideoSizeSettled() says when it is the new
    // one's (Fit waits for that). Also for a file of the same size, for
    // which mpv reports no change, and for an audio file, which has none.
    void videoSizeSettlesForEachFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy settled(&player, &MpvPlayer::videoSizeSettled);
        player.pause();
        const struct { const char *file; QSize size; } files[] = {
            {"color_1280x720_rotated270.mp4", {720, 1280}},
            {"color_720x1280.mp4", {720, 1280}},   // the same shape, not turned
            {"color_1440x1080_anamorphic.mp4", {1920, 1080}},
            {"tone.opus", {}},
        };
        for (const auto &f : files) {
            const int before = settled.count();
            player.load(media(f.file));
            QVERIFY(!player.isVideoSizeSettled());
            QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled(), kTimeoutMs);
            QCOMPARE(settled.count(), before + 1);
            QCOMPARE(player.currentFile(), media(f.file));
            QCOMPARE(player.videoSize(), f.size);
        }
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

    // An exact seek in an MPEG-TS file whose keyframes are 10 s apart: the
    // demuxer lands on the keyframe after the target, so the picture would
    // show up to 10 s too late. The player starts such seeks earlier
    // (hr-seek-demuxer-offset) until they land.
    void exactSeekInTransportStreamLands()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(media("seek_gop10s.ts"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 20 && !restarted.isEmpty(), kTimeoutMs);
        for (double target : {14.0, 6.5, 17.2}) {
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            QVERIFY2(std::abs(at - target) < 0.15,
                     qPrintable(QStringLiteral("asked %1, shows %2").arg(target).arg(at)));
        }
    }

    void pausedSongJumpsAddUp_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<double>("step");
        QTest::addColumn<double>("playTo");
        QTest::newRow("song, 5 s jumps") << QString() << 5.0 << 0.6;
        QTest::newRow("song with a cover") << media("tone_cover.flac") << 0.25 << 0.2;
    }

    // Paused on a song (no moving picture), five presses of Right go 5 x 5 s
    // and five of Left come back, wherever the sound device is. Once sound
    // has played, mpv's time-pos after an exact seek reads short of where
    // the seek went by the sound output's buffer (0.2 s with ao=null, times
    // the speed; unknown on real devices), while playback resumes at the
    // target: counting each jump from that reading lost the buffer each
    // time (five 5 s jumps went 24.0 s). The seek bar shows the target too.
    // Played again, jumps count from where playback is.
    void pausedSongJumpsAddUp()
    {
        QFETCH(QString, file);
        QFETCH(double, step);
        QFETCH(double, playTo);
        QTemporaryDir dir;
        if (file.isEmpty()) {
            QVERIFY(dir.isValid());
            file = dir.filePath(QStringLiteral("song.wav"));
            QVERIFY(writeToneWav(file, 40));
        }
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(file);
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > playTo, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        const double start = player.position();
        qInfo("paused at %.3f s", start);
        QSignalSpy bar(&player, &MpvPlayer::positionChanged);   // what the seek bar and the time show

        auto press = [&](double seconds) {
            player.seekRelative(seconds, /*exact=*/true);
            const double sent = player.position();
            if (!QTest::qWaitFor([&] { return !player.isSeeking(); }, kTimeoutMs))
                return -1.0;
            QTest::qWait(200);   // a hand's pace: mpv's later reports come in
            qInfo("sent to %.3f s, bar at %.3f s, time-pos %.3f s", sent, player.position(),
                  player.getMpvProperty(QStringLiteral("time-pos")).toDouble());
            return sent;
        };
        double sent = 0;
        for (int i = 1; i <= 5; ++i) {
            sent = press(step);
            QVERIFY2(sent >= 0, "the seek never ended");
            QVERIFY2(std::abs(sent - (start + i * step)) < 0.05,
                     qPrintable(QStringLiteral("jump %1 went to %2, not %3").arg(i).arg(sent).arg(start + i * step)));
        }
        QVERIFY2(std::abs(player.position() - sent) < 0.05,
                 qPrintable(QStringLiteral("the time is %1, the seek went to %2").arg(player.position()).arg(sent)));
        QVERIFY(!bar.isEmpty());
        QVERIFY2(std::abs(bar.last().first().toDouble() - sent) < 0.05,
                 qPrintable(QStringLiteral("the bar shows %1, the seek went to %2").arg(bar.last().first().toDouble()).arg(sent)));
        for (int i = 4; i >= 0; --i) {
            sent = press(-step);
            QVERIFY2(sent >= 0, "the seek never ended");
            QVERIFY2(std::abs(sent - (start + i * step)) < 0.05,
                     qPrintable(QStringLiteral("back %1 went to %2, not %3").arg(5 - i).arg(sent).arg(start + i * step)));
        }

        // Playing: playback goes on from the target, and once it has, a
        // jump counts from where it is, not from the old target.
        player.play();
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > start + 0.3, kTimeoutMs);
        player.pause();
        QTRY_VERIFY_WITH_TIMEOUT(player.isPaused(), kTimeoutMs);
        QTest::qWait(100);
        const double here = player.position();
        QVERIFY2(here > start + 0.1 && here < start + 1.5, qPrintable(QString::number(here)));
        sent = press(step);
        QVERIFY2(sent >= 0, "the seek never ended");
        QVERIFY2(std::abs(sent - (here + step)) < 0.05,
                 qPrintable(QStringLiteral("after playing went to %1, not %2").arg(sent).arg(here + step)));
    }

    // While a seek runs, position() is where it goes, never where the
    // picture was; and a burst of keyframe seeks ends exactly with
    // finishSeek().
    void positionIsTheTargetWhileSeeking()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused(), kTimeoutMs);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);
        player.seek(30);
        QCOMPARE(player.position(), 30.0);
        QVERIFY(player.isSeeking());
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        for (const QList<QVariant> &args : position)
            QVERIFY2(args.first().toDouble() > 29.9, "the bar never goes back to 0 meanwhile");
        QVERIFY(std::abs(player.position() - 30) < 0.15);

        // Five relative steps of 5 s in a row go 25 s, wherever the
        // keyframes are (one every 20 s here), and finishSeek() lands there.
        for (int i = 0; i < 5; ++i)
            player.seekRelative(5);
        QVERIFY(std::abs(player.position() - 55) < 0.15);
        player.finishSeek();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 55) < 0.15, qPrintable(QString::number(player.position())));
    }

    // A burst of keyframe seeks (a key held down, a drag) shows a picture
    // as it goes: a seek that comes while one runs waits for its picture,
    // and only the newest waiting one is kept. A keyframe seek that would
    // move the picture against the way the seeks go is not made.
    // seek_longgop.mp4 has a keyframe every 20 s.
    void burstOfKeyframeSeeksShowsPictures()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking(), kTimeoutMs);
        QTest::qWait(200);
        QList<double> shown;   // where each picture is, as it comes
        connect(&player, &MpvPlayer::playbackRestarted, this, [&] { shown.append(player.shownPosition()); });

        // Three seeks at once: the first is made, the second waits and is
        // replaced by the third, which is made once the first one's picture
        // is there. Unpaced, each would cancel the one before it and only
        // the last picture would show.
        player.seekTo(25, false);
        player.seekTo(45, false);
        player.seekTo(65, false);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTest::qWait(100);
        qInfo() << "pictures at" << shown;
        QCOMPARE(shown.size(), 2);
        QVERIFY2(shown[0] > 15 && shown[0] < 45, "the first seek's picture shows");
        QVERIFY2(shown[1] > 55 && shown[1] < 85, "then the last one's");

        // Back to just past the picture: the keyframe there is the one
        // shown, and a seek to it would not move the picture back. It is
        // not made; finishSeek() lands exactly.
        const double at = player.shownPosition();
        shown.clear();
        player.seekTo(at + 1, false);
        QVERIFY(!player.isSeeking());
        QTest::qWait(300);
        QVERIFY2(shown.isEmpty(), qPrintable(QString::number(shown.value(0))));
        player.finishSeek();
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - (at + 1)) < 0.15, qPrintable(QString::number(player.position())));
    }

    // While a seek runs during playback, the bar is told only where it
    // goes, never the place the picture plays on from before it lands.
    // mpv's reports of that place come late, after the seek was sent: the
    // test holds its thread a moment before each seek so they pile up.
    void playingSeekHoldsBackTheOldPlace()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.position() > 0.5 && !player.isSeeking(), kTimeoutMs);
        QSignalSpy position(&player, &MpvPlayer::positionChanged);
        for (double target : {30.0, 75.0, 15.0}) {
            QThread::msleep(150);   // playing on, mpv's reports unread
            const double before = player.shownPosition();
            position.clear();
            player.seek(target);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            for (const QList<QVariant> &args : position)
                QVERIFY2(std::abs(args.first().toDouble() - target) < 1.0,
                         qPrintable(QStringLiteral("seek from %1 to %2: the bar was sent to %3")
                                        .arg(before).arg(target).arg(args.first().toDouble())));
            QTest::qWait(100);
        }
    }

    // A seek sent the moment a file opens (Undo after clearing the list
    // goes back to the old place then) ends with its own picture, not the
    // file's first one: the bar never goes back to the start meanwhile.
    // The case, made sure: the file's first picture is there and its
    // report waits unread when the seek is sent, and mpv is busy with the
    // seek when that report is read.
    void seekAsAFileOpensLandsThere()
    {
        for (int i = 0; i < 3; ++i) {
            MpvPlayer player(MpvPlayer::Mode::Headless);
            showLog(player);
            bool firstPicture = false, seekRuns = false, sent = false;
            int endedEarly = 0;     // the player said done while mpv still sought
            QList<double> sentTo;   // what the bar was told after the seek
            connect(&player, &MpvPlayer::fileLoaded, this, [&] {
                firstPicture = holdmpv::untilSeeking(player, false);
                player.seek(19.5);   // 195 frames from the keyframe: mpv takes a while
                sent = true;
                seekRuns = holdmpv::untilSeeking(player, true);
            });
            connect(&player, &MpvPlayer::playbackRestarted, this, [&] {
                if (sent && !player.isSeeking() && player.getMpvProperty(QStringLiteral("seeking")).toBool())
                    ++endedEarly;
            });
            connect(&player, &MpvPlayer::positionChanged, this, [&](double v) {
                if (sent)
                    sentTo.append(v);
            });
            player.pause();
            player.load(media("seek_longgop.mp4"));
            QTRY_VERIFY_WITH_TIMEOUT(sent && !player.isSeeking(), kTimeoutMs);
            QVERIFY(firstPicture && seekRuns);
            QCOMPARE(endedEarly, 0);
            QTest::qWait(50);   // mpv's late reports of where the picture was
            const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
            QVERIFY2(std::abs(at - 19.5) < 0.15, qPrintable(QStringLiteral("try %1: ended with the picture at %2").arg(i).arg(at)));
            for (double v : std::as_const(sentTo))
                QVERIFY2(v > 19.4, qPrintable(QStringLiteral("try %1: the bar went to %2").arg(i).arg(v)));
        }
    }

    // A seek just after switching from a short file to a long one (the
    // previous item, then a key at once) goes where it was asked, not to
    // the short file's end. mpv reports the new file's length only after
    // "file loaded", and on a busy computer some time after it (held back
    // here): until then the player must not cut seeks to the old length.
    void seekRightAfterSwitchUsesTheNewLength()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.pause();
        player.load(media("clip_160x90.mp4"));   // 2 s long
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 2.0) < 0.1, kTimeoutMs);
        player.seek(1.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking() && qAbs(player.position() - 1.5) < 0.05, kTimeoutMs);

        double lengthWhenLoaded = -1, placeWhenLoaded = -1, aimedAt = -1;
        QObject context;
        connect(&player, &MpvPlayer::fileLoaded, &context, [&](const QString &path) {
            if (path != media("clip_30s.mp4"))
                return;
            lengthWhenLoaded = player.duration();
            placeWhenLoaded = player.position();
            player.seek(12);
            aimedAt = player.position();   // the target, while the seek runs
        });
        player.load(media("clip_30s.mp4"));
        // Its reports ("file loaded", then its length) wait unread together.
        QVERIFY(holdmpv::untilPlaying(player, media("clip_30s.mp4")));
        QTRY_VERIFY_WITH_TIMEOUT(aimedAt >= 0, kTimeoutMs);
        qInfo("at \"file loaded\": length %.2f s, place %.2f s; a seek to 12 s aimed at %.2f s",
              lengthWhenLoaded, placeWhenLoaded, aimedAt);
        QCOMPARE(aimedAt, 12.0);
        QVERIFY2(qAbs(lengthWhenLoaded - 2.0) > 0.1, "the length was still the last file's");
        QVERIFY2(placeWhenLoaded < 1.0, "the place was still in the last file");
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.position() - 12.0) < 0.1,
                                  qPrintable(QString::number(player.position())), kTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.duration() - 30.0) < 0.1, kTimeoutMs);

        // The next file is just as long: its length is known too. mpv
        // reports the length only when it changes, and on a busy computer
        // the "no length" between two files can go unseen, so a file as
        // long as the last one may get no report at all: here mpv sends
        // none.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString same = dir.filePath(QStringLiteral("same_30s.mp4"));
        QVERIFY(QFile::copy(media("clip_30s.mp4"), same));
        QCOMPARE(mpv_unobserve_property(player.handle(), MpvPlayer::kLengthReportId), 1);
        player.load(same);
        QTRY_VERIFY2_WITH_TIMEOUT(player.currentFile() == same && player.position() < 1.0,
                                  qPrintable(QStringLiteral("%1 at %2 s").arg(player.currentFile()).arg(player.position())),
                                  kTimeoutMs);
        QTRY_VERIFY2_WITH_TIMEOUT(qAbs(player.duration() - 30.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // Exact seeks a few milliseconds apart (faster than any hand): each
    // ends with its own picture, so none is taken for one that "landed
    // late", which would make every later seek in the file start earlier
    // and decode more.
    void quickExactSeeksAreNotTakenForLate()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking(), kTimeoutMs);
        for (double target = 115; target > 5; target -= 3) {
            player.seek(target);
            QTest::qWait(5);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QCOMPARE(player.getMpvProperty(QStringLiteral("hr-seek-demuxer-offset")).toDouble(), 0.0);
        QVERIFY2(std::abs(player.position() - 7) < 0.15, qPrintable(QString::number(player.position())));
    }

    // A slow seek (a big 4K file, a file on a network drive) is never cut
    // short. The player ends a seek mpv took but sent no playback-restart
    // for (seekThatCantBeMadeEnds()) only once mpv is no longer seeking, a
    // second after it took it. Slow on any machine: a filter lets mpv
    // decode at most 10 times as fast as the file plays, and every frame
    // from the keyframe on goes through it (hr-seek-framedrop=no), so the
    // exact seek to 19.5 s, 195 frames past its keyframe, takes about 2 s.
    void slowSeekIsNotCutShort()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        player.setMpvProperty(QStringLiteral("hr-seek-framedrop"), false);
        player.setMpvProperty(QStringLiteral("vf"), QStringLiteral("lavfi=[realtime=speed=10]"));
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy restarted(&player, &MpvPlayer::playbackRestarted);
        player.pause();
        player.load(media("seek_longgop.mp4"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(player.duration() > 100 && player.isPaused() && !player.isSeeking()
                                     && !restarted.isEmpty(), kTimeoutMs);
        restarted.clear();
        int endedEarly = 0;     // the player said done while mpv still sought
        QList<double> sentTo;   // what the bar was told after the seek
        connect(&player, &MpvPlayer::positionChanged, this, [&](double v) {
            sentTo.append(v);
            if (!player.isSeeking() && player.getMpvProperty(QStringLiteral("seeking")).toBool())
                ++endedEarly;
        });
        QElapsedTimer clock;
        clock.start();
        player.seek(19.5);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 20000);
        const qint64 took = clock.elapsed();
        qInfo("the exact seek ended after %lld ms", took);
        QCOMPARE(endedEarly, 0);
        QVERIFY2(!player.getMpvProperty(QStringLiteral("seeking")).toBool(), "mpv was still seeking");
        QCOMPARE(restarted.size(), 1);   // it ended with its own picture
        for (double v : std::as_const(sentTo))
            QVERIFY2(v > 19.4, qPrintable(QStringLiteral("the bar went to %1").arg(v)));
        const double at = player.getMpvProperty(QStringLiteral("time-pos")).toDouble();
        QVERIFY2(std::abs(at - 19.5) < 0.15, qPrintable(QString::number(at)));
        // The filter made the seek slower than the player's one-second wait;
        // without it this test would prove nothing.
        QVERIFY2(took > 1500, qPrintable(QString::number(took)));
    }

    // A live stream, or a file read from a pipe, can't be seeked beyond
    // what mpv has read. mpv then drops the seek ("Cannot seek in this
    // stream") and sends no playback-restart; the seek must still end, or
    // the clock and bar would stay at the target until the next file. With
    // mpv's log off, the player sees it a second later by itself.
    void seekThatCantBeMadeEnds()
    {
#ifdef Q_OS_WIN
        VP_SKIP("reads the file through a POSIX pipe (fd://)");
#else
        for (const char *log : {"", "no"}) {
            qputenv("VP_MPV_LOG", log);
            MpvPlayer player(MpvPlayer::Mode::Headless);
            qunsetenv("VP_MPV_LOG");
            QFile file(media("seek_gop10s.ts"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            // The first 90 KB of the 25 s file (about 13 s) go down a pipe
            // that stays open: what comes after is not there yet.
            const QByteArray part = file.read(90000);
            int fds[2];
            QVERIFY(::pipe(fds) == 0);
            std::thread writer([fd = fds[1], part] {
                for (qsizetype done = 0; done < part.size();) {
                    const ssize_t n = ::write(fd, part.constData() + done, size_t(part.size() - done));
                    if (n <= 0)
                        break;
                    done += n;
                }
            });
            struct Closer {
                int fd;
                std::thread &writer;
                ~Closer() { writer.join(); ::close(fd); }
            } closer{fds[1], writer};

            QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
            QSignalSpy position(&player, &MpvPlayer::positionChanged);
            player.pause();
            player.load(QStringLiteral("fdclose://%1").arg(fds[0]));
            QVERIFY(loaded.wait(kTimeoutMs));
            QTRY_VERIFY_WITH_TIMEOUT(player.isPaused() && !player.isSeeking(), kTimeoutMs);
            QTest::qWait(300);
            const double at = player.shownPosition();
            QVERIFY(at < 2);
            // An exact seek (a key press), then a keyframe one (a drag);
            // without the log, the first is enough.
            for (bool exact : {true, false}) {
                if (!exact && *log != '\0')
                    break;
                position.clear();
                QElapsedTimer clock;
                clock.start();
                // Past what was read (the length mpv knows grows with it).
                const double target = player.duration();
                QVERIFY2(target > at + 8, qPrintable(QString::number(target)));
                player.seekTo(target, exact);
                QCOMPARE(player.position(), target);
                QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), 3000);
                const qint64 took = clock.elapsed();
                qInfo("log '%s', %s seek: ended after %lld ms", log, exact ? "exact" : "keyframe", took);
                if (*log == '\0')
                    QVERIFY2(took < 900, "mpv's log says so at once");
                else   // not sooner: mpv may not have run a seek it took yet
                    QVERIFY2(took >= 1000, qPrintable(QStringLiteral("gave up after %1 ms").arg(took)));
                QVERIFY2(std::abs(player.position() - at) < 0.15, qPrintable(QString::number(player.position())));
                QVERIFY(!position.isEmpty());
                QVERIFY2(std::abs(position.last().first().toDouble() - at) < 0.15, "the bar goes back to the picture");
                // The picture stayed: there is nothing for finishSeek() to
                // land, and relative seeks count from the picture again.
                QVERIFY(!player.isKeyframeSeek());
            }
            // A relative seek counts from the picture, not from the place
            // that couldn't be reached.
            player.seekRelative(1.0, /*exact=*/true);
            QVERIFY2(std::abs(player.position() - (at + 1.0)) < 0.15, qPrintable(QString::number(player.position())));
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - (at + 1.0)) < 0.15, qPrintable(QString::number(player.position())));
            // A seek back, within what was read, is made as usual.
            player.seek(0.5);
            QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
            QVERIFY2(std::abs(player.position() - 0.5) < 0.15, qPrintable(QString::number(player.position())));
            player.stop();
        }
#endif
    }

    // A VBR MP3 without a Xing header doesn't say its length; FFmpeg
    // guesses about 23 s for this 12 s file. The player counts its frames.
    void vbrMp3WithoutHeaderHasItsTrueLength()
    {
        const std::optional<double> scanned = medialength::scanMpegAudio(media("vbr_noxing.mp3"));
        QVERIFY(scanned);
        QVERIFY2(std::abs(*scanned - 12.0) < 0.1, qPrintable(QString::number(*scanned)));
        QVERIFY(!medialength::scanMpegAudio(media("clip_160x90.mp4")));
        QVERIFY(!medialength::scanMpegAudio(media("not_media.txt")));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("vbr_noxing.mp3"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.1,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
    }

    // An AVI written to a pipe never gets its header filled in: it claims
    // 2^30 frames, and FFmpeg says 76 minutes for this 12 s file. The
    // player counts its frames.
    void aviWithoutHeaderHasItsTrueLength()
    {
        const std::optional<double> scanned = medialength::scanAvi(media("noindex.avi"));
        QVERIFY(scanned);
        QVERIFY2(std::abs(*scanned - 12.0) < 0.15, qPrintable(QString::number(*scanned)));
        QVERIFY(!medialength::scanAvi(media("clip_160x90.mp4")));
        QVERIFY(!medialength::scanAvi(media("not_media.txt")));

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        player.pause();
        player.load(media("noindex.avi"));
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY2_WITH_TIMEOUT(std::abs(player.duration() - 12.0) < 0.15,
                                  qPrintable(QString::number(player.duration())), kTimeoutMs);
        // A seek near the end lands there.
        player.seek(10);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isSeeking(), kTimeoutMs);
        QVERIFY2(std::abs(player.position() - 10) < 0.15, qPrintable(QString::number(player.position())));
    }

    void implausibleLengths()
    {
        // An AVI written to a pipe: 2^30 frames at 25 fps, 370 MB.
        QVERIFY(medialength::implausibleVideoLength(1073741824 / 25.0, 372840020));
        // A real 30-hour recording, and a tiny test clip.
        QVERIFY(!medialength::implausibleVideoLength(30 * 3600, 20LL * 1000 * 1000 * 1000));
        QVERIFY(!medialength::implausibleVideoLength(30, 30000));
    }

    // Formats FFmpeg can't seek in: any seek ends playback there and then
    // (MediaLength.h). The player then makes no seek, from anywhere (keys,
    // the bar, Undo's way back), and the file plays on.
    void fileThatCantSeekPlaysOnThroughASeek()
    {
        using medialength::seekingFor;
        for (const char *format : {"h264", "hevc", "dirac", "jpeg_pipe", "swf", "roq"}) {
            QVERIFY2(!seekingFor(QString::fromLatin1(format), 0).canSeek, format);
            QVERIFY2(!seekingFor(QString::fromLatin1(format), 12.5).canSeek, format);   // an estimate
            QVERIFY2(seekingFor(QString::fromLatin1(format), 0).clockRuns, format);
        }
        // RealAudio 1.0 has no length, and its clock stands still; a
        // RealMedia file with a length (.rm, .rmvb) has an index.
        QVERIFY(!seekingFor(QStringLiteral("rm"), 0).canSeek);
        QVERIFY(!seekingFor(QStringLiteral("rm"), 0).clockRuns);
        QVERIFY(seekingFor(QStringLiteral("rm"), 30).canSeek);
        QVERIFY(seekingFor(QStringLiteral("rm"), 30).clockRuns);
        // Raw streams FFmpeg does seek in, also without a length.
        for (const char *format : {"mpegvideo", "h263", "h261", "obu", "mlp", "truehd", "mov,mp4,m4a,3gp,3g2,mj2", ""})
            QVERIFY2(seekingFor(QString::fromLatin1(format), 0).canSeek, format);

        MpvPlayer player(MpvPlayer::Mode::Headless);
        showLog(player);
        QSignalSpy loaded(&player, &MpvPlayer::fileLoaded);
        QSignalSpy ended(&player, &MpvPlayer::endOfFile);
        QSignalSpy changed(&player, &MpvPlayer::seekingChanged);
        player.load(media("raw_160x90.h264"));   // 10 s
        QVERIFY(loaded.wait(kTimeoutMs));
        QTRY_VERIFY_WITH_TIMEOUT(!player.canSeek(), kTimeoutMs);
        QVERIFY(player.clockRuns());
        QTRY_VERIFY_WITH_TIMEOUT(player.position() > 0.5, kTimeoutMs);
        const double before = player.position();
        player.seek(5);
        player.seekRelative(-0.4, true);
        player.seekTo(0, false);
        QVERIFY(!player.isSeeking());
        QTest::qWait(500);
        QCOMPARE(ended.count(), 0);
        QVERIFY2(player.position() > before + 0.2 && player.position() < before + 1.5,
                 qPrintable(QStringLiteral("%1 s, then %2 s").arg(before).arg(player.position())));
        // The next file can be seeked in again.
        player.load(media("clip_30s.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.canSeek() && player.currentFile().endsWith(QLatin1String("clip_30s.mp4")),
                                 kTimeoutMs);
        QVERIFY(changed.count() >= 2);
        player.stop();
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
