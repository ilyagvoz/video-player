// MpvPlayer against real files, with libmpv decoding headless (vo=null,
// ao=null). Proves libmpv is linked, loads on this OS, decodes H.264/AAC/Opus,
// plays MIDI through the app's synthesizer, and reports what the UI and the
// window-size logic rely on.

#include "HoldMpv.h"
#include "player/MediaLength.h"
#include "player/MidiStream.h"
#include "player/MpvPlayer.h"

#include <mpv/client.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <cstdlib>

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
