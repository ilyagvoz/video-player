// A real folder is not clean: videos, songs with and without cover art, and
// the odd empty, cut-short or misnamed file. Opened as a folder, it must play
// from its first file to its last by itself:
//   - a file that can't be played is skipped with a short note in the
//     control bar (never a dialog that stops the list), and marked in the
//     playlist; every file that can play, plays, once, in order;
//   - the window keeps the size the user gave it through every file, songs
//     and cover art included;
//   - seeking and the volume work on a song;
//   - a folder of nothing but bad files stops, with a note, and tries no
//     file twice;
//   - a copy-protected film or song is skipped the same way, and its note
//     says that it is copy-protected.
// Fit on a song (nothing to fit: does nothing) and on cover art (fits the
// cover's shape, as for a video) is proven in tst_window_size.
//
// A folder of files under the wrong name or none (a video saved as
// "clip.txt", a song with no extension) plays too, and a song cut off
// part-way says it ended early.
//
// The folder is made at test time from the sample files in tests/data, a
// few KB each, so no ffmpeg is needed where the tests run.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run, or with VP_TEST_OWN_DISPLAY under openbox). Sound goes
// nowhere (ao=null).

#include "LockedClip.h"
#include "OwnSettings.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScreen>
#include <QSignalSpy>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <memory>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

constexpr QSize kUserSize(820, 220);

/// Writes `bytes` to `path`.
bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

/// The first `bytes` bytes of the sample `name`: a download or copy that
/// stopped part-way.
QByteArray head(const QString &name, int bytes)
{
    QFile file(data(name));
    return file.open(QIODevice::ReadOnly) ? file.read(bytes) : QByteArray();
}

QStringList names(const QList<QList<QVariant>> &reports)
{
    QStringList out;
    for (const QList<QVariant> &args : reports)
        out.append(QFileInfo(args.first().toString()).fileName());
    return out;
}

/// Everything the window shows while a folder plays that the test must
/// see, not only how it ends: each size the window had, each dialog that
/// opened, and each note in the control bar. Polled every 10 ms, also while
/// a modal dialog waits (its own event loop runs the timer): a dialog that
/// opened and closed again in less is missed; one that waits for a click
/// can't be.
class Watch : public QObject
{
public:
    explicit Watch(MainWindow *window)
        : m_window(window)
        , m_size(window->geometry())
    {
        connect(&m_timer, &QTimer::timeout, this, &Watch::look);
        // Each note as it is shown: two bad files in a row can fail within
        // a few milliseconds, the second note taking the first one's place.
        connect(window->controls(), &ControlBar::attentionNeeded, this, &Watch::look);
        m_timer.start(10);
        look();
    }

    /// Each geometry other than the one at the start, as text.
    QStringList otherSizes;
    /// Each dialog seen, by class and title.
    QStringList dialogs;
    /// Each note shown in the control bar, in order, once each.
    QStringList notes;

    void look()
    {
        const QRect now = m_window->geometry();
        if (now != m_size) {
            const QString text = QStringLiteral("%1,%2 %3x%4").arg(now.x()).arg(now.y()).arg(now.width()).arg(now.height());
            if (otherSizes.isEmpty() || otherSizes.last() != text)
                otherSizes.append(text);
        }
        // A dialog is noted, then closed, so a test that sees one fails
        // where it checks, instead of waiting on a click until it times out.
        for (QWidget *top : QApplication::topLevelWidgets()) {
            if (top == m_window || !top->isVisible())
                continue;
            if (top->isModal() || qobject_cast<QDialog *>(top)) {
                dialogs.append(QStringLiteral("%1 \"%2\"").arg(QLatin1String(top->metaObject()->className()),
                                                                 top->windowTitle()));
                top->close();
            }
        }
        const QString note = m_window->controls()->message();
        if (!note.isEmpty() && !notes.contains(note))
            notes.append(note);
    }

    bool sawNoteAbout(const QString &name) const
    {
        for (const QString &note : notes) {
            if (note.contains(name))
                return true;
        }
        return false;
    }

private:
    MainWindow *m_window;
    QRect m_size;
    QTimer m_timer;
};

} // namespace

// Runs a helper, and ends the test function too if it failed.
#define STEP(...)                                                                                  \
    do {                                                                                           \
        __VA_ARGS__;                                                                               \
        if (QTest::currentTestFailed())                                                            \
            return;                                                                                \
    } while (false)

class TestMixedFolder : public QObject
{
    Q_OBJECT
private slots:
    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void initTestCase()
    {
#ifdef Q_OS_MACOS
        // As in main.cpp: mpv's renderer needs a 3.2 core profile on macOS.
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        ownsettings::use(QStringLiteral("tst_mixed_folder"));
        QVERIFY(m_dir.isValid());
    }

    void cleanup()
    {
        m_window.reset();
    }

    // The whole folder plays to its last video, by itself, in a window that
    // keeps its size; the bad files are skipped with a note each.
    void mixedFolderPlaysToTheEnd()
    {
        const QString folder = m_dir.path() + QStringLiteral("/Mixed");
        QVERIFY(QDir().mkpath(folder));
        const auto add = [&](const char *name, const QString &from) {
            return QFile::copy(data(from), folder + QLatin1Char('/') + QLatin1String(name));
        };
        const auto make = [&](const char *name, const QByteArray &bytes) {
            return writeFile(folder + QLatin1Char('/') + QLatin1String(name), bytes);
        };
        QVERIFY(add("01 video.mp4", QStringLiteral("clip_160x90.mp4")));
        QVERIFY(add("02 song.flac", QStringLiteral("tone.flac")));                  // no picture
        QVERIFY(add("03 song with cover.mp3", QStringLiteral("tone_cover.mp3")));   // a 300x300 cover
        QVERIFY(make("04 empty.mp4", QByteArray()));                                // 0 bytes
        // Its index is whole, its pictures stop after 8 KB of 64: it plays
        // a moment and ends early.
        QVERIFY(make("05 cut short.mp4", head(QStringLiteral("clip_30s.mp4"), 8 * 1024)));
        // Cut inside its index: nothing in it can be read.
        QVERIFY(make("06 cut in its header.mp4", head(QStringLiteral("clip_30s.mp4"), 1500)));
        QVERIFY(add("07 notes.mkv", QStringLiteral("not_media.txt")));              // text, named .mkv
        // A damaged ZIP under a media name (another program's file, as
        // Finale's .musx scores are ZIPs): mpv reads it as a list of files,
        // finds none in it ("Empty playlist!") and has nothing to play.
        QVERIFY(make("07a broken zip.mp3", QByteArray("PK\x03\x04\x14\x00\x00\x00\x00\x00", 10) + QByteArray(16, '\0')
                                               + "mimetypeapplication/vnd.makemusic.notation" + QByteArray(400, '\0')));
        // A playlist saved under a media name that names itself: mpv plays
        // the file named in its place, finds the same list again, and stops
        // it as an endless loop ("Infinite playlist loading loop detected"),
        // said only in its log, with the end of a file stopped.
        QVERIFY(make("07b lists itself.mp4", "#EXTM3U\n07b lists itself.mp4\n"));
        QVERIFY(add("08 video.mp4", QStringLiteral("rotated_90.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        // Four times as fast: the same files, ends and starts, sooner.
        player->setMpvProperty(QStringLiteral("speed"), 4.0);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        // Each file that mpv played to its own end (a file the list moved on
        // from early would end otherwise, or not be here). Ended in this
        // function's scope, so a late report can't reach a list that's gone.
        QObject scope;
        QStringList ranToEnd;
        connect(player, &MpvPlayer::endOfFile, &scope, [&](MpvPlayer::EndReason reason, const QString &path) {
            if (reason == MpvPlayer::EndReason::Eof)
                ranToEnd.append(QFileInfo(path).fileName());
        });

        // The song without a picture stops when it starts, for the seek and
        // volume checks below; the one with a cover too. Each is paused as
        // the window asks mpv for it: in the end of the file before it, once
        // the window's own handling of that end (connected first, so run
        // first) has asked for the song and to play it. mpv takes what it is
        // asked in order, so the song starts paused. Paused when mpv says the
        // song has loaded, a busy computer heard of that too late: mpv
        // counts a song as ended as soon as its last sound is queued for the
        // sound output (its default gapless audio), some 0.4 s of sound
        // ahead of what is heard with ao=null; at four times the speed that
        // is 1.6 s of the 2 s song, so the song had ended 0.1 s after it
        // started, and the list had moved on to the next file (5 runs in
        // 36, 12 at once on 2 cores).
        QStringList heldAhead;
        connect(player, &MpvPlayer::endOfFile, &scope, [&](MpvPlayer::EndReason, const QString &) {
            const QString asked = QFileInfo(player->requestedFile()).fileName();
            if ((asked.startsWith(QLatin1String("02")) || asked.startsWith(QLatin1String("03")))
                && !heldAhead.contains(asked)) {
                player->pause();
                heldAhead.append(asked);
            }
        });
        // Once mpv says a song has loaded, it is still paused there: the
        // player plays on no song paused before it started. (Asked in turn
        // after all the player asked of mpv by then: mpv answers a read
        // that waits for an answer at once, ahead of what is queued.)
        QString pausedAt;
        QStringList loadedPaused;
        quint64 songGeneration = 0;
        connect(player, &MpvPlayer::fileLoaded, &scope, [&](const QString &path) {
            const QString name = QFileInfo(path).fileName();
            if (name.startsWith(QLatin1String("02")) || name.startsWith(QLatin1String("03"))) {
                pausedAt = name;
                songGeneration = player->fileGeneration();
                player->readMpvProperty(QStringLiteral("pause"), &scope, [&loadedPaused, name](const QVariant &paused) {
                    if (paused.toBool())
                        loadedPaused.append(name);
                });
            }
        });
        // Each song once its first sound or picture is ready (mpv's
        // playback-restart after "file loaded", which comes paused too): the
        // moment a player that started songs there would play on.
        QStringList soundReady;
        connect(player, &MpvPlayer::playbackRestarted, &scope, [&] {
            if (songGeneration != 0 && player->fileGeneration() == songGeneration && !soundReady.contains(pausedAt))
                soundReady.append(pausedAt);
        });

        Watch watch(m_window.get());
        m_window->openFiles({folder});

        // The song with no picture: the window as it was, and the song plays
        // where it is sent, as loud as it is set.
        QTRY_COMPARE_WITH_TIMEOUT(pausedAt, QStringLiteral("02 song.flac"), 15000);
        QCOMPARE(heldAhead, QStringList({"02 song.flac"}));   // paused before it started
        QTRY_COMPARE_WITH_TIMEOUT(loadedPaused, heldAhead, 5000);
        STEP(stillAtItsStart(soundReady, QStringLiteral("02 song.flac")));
        STEP(seekAndVolume(40));
        QVERIFY(!player->videoSize().isValid());
        player->play();

        // The song with a cover: its picture shows in the same window.
        QTRY_COMPARE_WITH_TIMEOUT(pausedAt, QStringLiteral("03 song with cover.mp3"), 15000);
        QCOMPARE(heldAhead, QStringList({"02 song.flac", "03 song with cover.mp3"}));
        QTRY_COMPARE_WITH_TIMEOUT(loadedPaused, heldAhead, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(player->videoSize(), QSize(300, 300), 5000);
        STEP(stillAtItsStart(soundReady, QStringLiteral("03 song with cover.mp3")));
        STEP(settled());
        STEP(seekAndVolume(70));
        QCOMPARE(player->videoSize(), QSize(300, 300));   // the cover stays after a seek
        player->play();

        // On to the last video, by itself, which stays on its last frame.
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && QFileInfo(loaded.last().first().toString()).fileName()
                                     == QStringLiteral("08 video.mp4"), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        // A late second load, a late failure, or the window changed once the
        // list has ended would show by now.
        QTest::qWait(800);
        watch.look();

        // Every file that can play played once, in order, and no other.
        QCOMPARE(names(loaded), QStringList({"01 video.mp4", "02 song.flac", "03 song with cover.mp3",
                                             "05 cut short.mp4", "08 video.mp4"}));
        // ...and each but the last ran to its own end: none was cut off.
        // (The last stays on its last frame; 05 ends at its cut, as it
        // should, with its "ended early" note below.)
        QCOMPARE(ranToEnd, QStringList({"01 video.mp4", "02 song.flac", "03 song with cover.mp3", "05 cut short.mp4"}));
        // Every file that can't failed once, and was told.
        QCOMPARE(names(failed), QStringList({"04 empty.mp4", "06 cut in its header.mp4", "07 notes.mkv",
                                             "07a broken zip.mp3", "07b lists itself.mp4"}));
        for (const char *name : {"04 empty.mp4", "06 cut in its header.mp4", "07 notes.mkv", "07a broken zip.mp3",
                                 "07b lists itself.mp4"}) {
            QVERIFY2(watch.sawNoteAbout(QStringLiteral("Can't play %1").arg(QLatin1String(name))),
                     qPrintable(QStringLiteral("no note about %1; notes: %2")
                                    .arg(QLatin1String(name), watch.notes.join(QStringLiteral(" | ")))));
            QVERIFY2(!m_window->playlist()->failureOf(folder + QLatin1Char('/') + QLatin1String(name)).isEmpty(),
                     name);
        }
        QVERIFY2(watch.sawNoteAbout(QStringLiteral("05 cut short.mp4 ended early")),
                 qPrintable(watch.notes.join(QStringLiteral(" | "))));
        // No dialog ever stood in the way.
        QVERIFY2(watch.dialogs.isEmpty(), qPrintable(watch.dialogs.join(QStringLiteral(", "))));
        // The window kept the size and place the user gave it throughout.
        QVERIFY2(watch.otherSizes.isEmpty(), qPrintable(QStringLiteral("the window changed to ")
                                                            + watch.otherSizes.join(QStringLiteral(", "))));
        QCOMPARE(m_window->playlist()->currentIndex(), 9);
        QVERIFY(!player->isIdle());
        QCOMPARE(player->volume(), 70.0);   // the volume set stays for the files after
    }

    // A folder of files saved under the wrong name or none, and a song cut
    // off part-way, as real download and backup folders hold them: each
    // plays, in the folder's order, and the cut song says it ended early.
    // Its real text file, a photo and a dot file are left out of the list.
    void misnamedFilesInAFolderPlay()
    {
        const QString folder = m_dir.path() + QStringLiteral("/Misnamed");
        QVERIFY(QDir().mkpath(folder));
        const auto add = [&](const char *name, const QString &from) {
            return QFile::copy(data(from), folder + QLatin1Char('/') + QLatin1String(name));
        };
        const auto make = [&](const char *name, const QByteArray &bytes) {
            return writeFile(folder + QLatin1Char('/') + QLatin1String(name), bytes);
        };
        QVERIFY(add("1 clip", QStringLiteral("clip_160x90.mp4")));               // no extension
        QVERIFY(add("2 Show.S01E02", QStringLiteral("rotated_90.mp4")));         // an extension the app doesn't know
        QVERIFY(add("3 clip.txt", QStringLiteral("clip_160x90.mp4")));           // saved as text
        QVERIFY(add("4 song", QStringLiteral("tone.mp3")));                      // a song, no extension
        QFile mp3(data(QStringLiteral("tone.mp3")));
        QVERIFY(mp3.open(QIODevice::ReadOnly));
        QVERIFY(make("5 cut song.mp3", mp3.read(mp3.size() / 2)));              // half a song
        QVERIFY(add("6 clip.avi", QStringLiteral("clip_160x90.mp4")));           // an MP4 named .avi
        QVERIFY(add("notes.txt", QStringLiteral("not_media.txt")));
        QVERIFY(add("readme", QStringLiteral("not_media.txt")));
        QVERIFY(add("photo.jpg", QStringLiteral("clip_160x90.mp4")));            // a photo's name is what it is
        QVERIFY(add(".DS_Store", QStringLiteral("clip_160x90.mp4")));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        // At their own speed: the cut song is told of once its frames are
        // counted, a moment after it starts, and at four times the speed
        // its second of sound ended before that, on a busy machine.
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QObject scope;
        QStringList ranToEnd;
        connect(player, &MpvPlayer::endOfFile, &scope, [&](MpvPlayer::EndReason reason, const QString &path) {
            if (reason == MpvPlayer::EndReason::Eof)
                ranToEnd.append(QFileInfo(path).fileName());
        });
        Watch watch(m_window.get());
        m_window->openFiles({folder});

        const QStringList all{"1 clip", "2 Show.S01E02", "3 clip.txt", "4 song", "5 cut song.mp3", "6 clip.avi"};
        // On to the last, which stays on its last frame; each before it ran
        // to its own end.
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && QFileInfo(loaded.last().first().toString()).fileName()
                                     == all.last(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(500);
        watch.look();
        QCOMPARE(names(loaded), all);
        QCOMPARE(ranToEnd, all.mid(0, all.size() - 1));
        QVERIFY2(failed.isEmpty(), qPrintable(names(failed).join(QStringLiteral(", "))));
        QCOMPARE(m_window->playlist()->count(), all.size());
        QVERIFY2(watch.sawNoteAbout(QStringLiteral("5 cut song.mp3 ended early")),
                 qPrintable(watch.notes.join(QStringLiteral(" | "))));
        // The others are whole: none is said to have ended early, and a
        // folder's text files and photos are no news.
        for (const QString &note : watch.notes) {
            QVERIFY2(note.contains(QLatin1String("5 cut song.mp3")) || !note.contains(QLatin1String("ended early")),
                     qPrintable(note));
            QVERIFY2(!note.contains(QLatin1String("Left out")), qPrintable(note));
        }
        QVERIFY2(watch.dialogs.isEmpty(), qPrintable(watch.dialogs.join(QStringLiteral(", "))));
        QVERIFY2(watch.otherSizes.isEmpty(), qPrintable(watch.otherSizes.join(QStringLiteral(", "))));
    }

    // Flash Video under JavaFX's name (.fxm) with each version of FLV's
    // header that FFmpeg reads (0 to 4: every encoder writes 1) is listed
    // from a folder and plays; a ZX Spectrum AY tune under the same name,
    // and a header version FFmpeg refuses, are left out
    // (media::headProvesMedia()), so the list never stops on them.
    void flashVideoOfEachVersionInAFolderPlays()
    {
        const QString folder = m_dir.path() + QStringLiteral("/Flash");
        QVERIFY(QDir().mkpath(folder));
        QFile sample(data(QStringLiteral("flv_160x90.flv")));
        QVERIFY(sample.open(QIODevice::ReadOnly));
        const QByteArray flv = sample.readAll();
        QVERIFY(flv.startsWith(QByteArray("FLV\x01", 4)));
        const auto make = [&](const QString &name, const QByteArray &bytes) {
            return writeFile(folder + QLatin1Char('/') + name, bytes);
        };
        QStringList all;
        for (const int version : {0, 1, 2, 3, 4, 5}) {
            QByteArray bytes = flv;
            bytes[3] = char(version);
            const QString name = QStringLiteral("Version %1.fxm").arg(version);
            QVERIFY(make(name, bytes));
            if (version < 5)
                all.append(name);
        }
        // An AY tune as Fuxoft's fxmasm.lua writes it: "FXSM", the load
        // address less 6, the three voices' addresses, their data.
        QVERIFY(make(QStringLiteral("Axel F.fxm"),
                     QByteArray("FXSM\x00\x80\x06\x80\x40\x80\x80\x80", 12) + QByteArray(1800, '\x84')));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        QObject scope;
        QStringList ranToEnd;
        connect(player, &MpvPlayer::endOfFile, &scope, [&](MpvPlayer::EndReason reason, const QString &path) {
            if (reason == MpvPlayer::EndReason::Eof)
                ranToEnd.append(QFileInfo(path).fileName());
        });
        Watch watch(m_window.get());
        m_window->openFiles({folder});

        // All the same size: in name order.
        QTRY_VERIFY_WITH_TIMEOUT(!loaded.isEmpty() && QFileInfo(loaded.last().first().toString()).fileName()
                                     == all.last(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isAtEnd(), 10000);
        QTest::qWait(300);
        watch.look();
        QCOMPARE(names(loaded), all);
        QCOMPARE(ranToEnd, all.mid(0, all.size() - 1));
        QVERIFY2(failed.isEmpty(), qPrintable(names(failed).join(QStringLiteral(", "))));
        QCOMPARE(m_window->playlist()->count(), all.size());
        QVERIFY2(watch.dialogs.isEmpty(), qPrintable(watch.dialogs.join(QStringLiteral(", "))));
    }

    // Nothing in the folder can be played: each file is tried once, the
    // player stops with a note, and nothing more happens.
    void everyFileBadStopsWithANote()
    {
        const QString folder = m_dir.path() + QStringLiteral("/Bad");
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(writeFile(folder + QStringLiteral("/a empty.mp4"), QByteArray()));
        QVERIFY(QFile::copy(data(QStringLiteral("not_media.txt")), folder + QStringLiteral("/b notes.mkv")));
        QVERIFY(writeFile(folder + QStringLiteral("/c cut in its header.mp4"), head(QStringLiteral("clip_30s.mp4"), 1500)));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        Watch watch(m_window.get());
        m_window->openFiles({folder});

        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 3, 15000);
        // Stopped: nothing is tried again, and the window says what happened.
        QTest::qWait(3000);
        watch.look();
        QCOMPARE(names(failed), QStringList({"a empty.mp4", "b notes.mkv", "c cut in its header.mp4"}));
        QCOMPARE(loaded.count(), 0);
        QVERIFY(!m_window->isReadingFolders());
        QVERIFY(player->isIdle());
        QVERIFY(!player->isStarting());
        QVERIFY2(watch.sawNoteAbout(QStringLiteral("Can't play c cut in its header.mp4")),
                 qPrintable(watch.notes.join(QStringLiteral(" | "))));
        QVERIFY2(!m_window->controls()->message().isEmpty(), "the note is gone at once");
        QCOMPARE(m_window->playlist()->count(), 3);
        for (const QString &file : m_window->playlist()->files())
            QVERIFY2(!m_window->playlist()->failureOf(file).isEmpty(), qPrintable(file));
        QVERIFY2(watch.dialogs.isEmpty(), qPrintable(watch.dialogs.join(QStringLiteral(", "))));
        QVERIFY2(watch.otherSizes.isEmpty(), qPrintable(watch.otherSizes.join(QStringLiteral(", "))));
    }

    // A copy-protected film or song says so, in a list and alone, and the
    // list goes on. It showed grey pictures with no sound, or jumped to its
    // end, and nothing said why. What isn't protected plays, also a song
    // that still calls itself so (LockedClip.h: stand-ins, no real ones).
    void copyProtectedFilesSaySo()
    {
        const QString folder = m_dir.path() + QStringLiteral("/Locked");
        QVERIFY(QDir().mkpath(folder));
        const auto make = [&](const char *name, const char *clip, const lockedclip::Lock &lock) {
            const QString path = folder + QLatin1Char('/') + QLatin1String(name);
            const QByteArray bytes = head(QLatin1String(clip), 1 << 20);
            return !bytes.isEmpty() && writeFile(path, lockedclip::make(bytes, lock)) ? path : QString();
        };
        const auto cenc = [](const QByteArray &kind, const QByteArray &entry) { return lockedclip::streaming(kind, entry); };
        const auto audible = [](const QByteArray &, const QByteArray &entry) { return lockedclip::renamed(entry, "aavd"); };
        const QStringList locked{
            make("Streaming film.mp4", "clip_30s_sound.mp4", {cenc, lockedclip::records()}),
            make("iTunes film.m4v", "clip_30s_sound.mp4", {lockedclip::iTunes}),
            make("iTunes song.m4p", "tone.m4a", {lockedclip::iTunes}),
            make("Audible book.aax", "tone.m4a", {audible}),
        };
        const QStringList plain{
            make("Unlocked song.m4a", "tone.m4a", {lockedclip::iTunes, {}, {}, {}, false}),
            data(QStringLiteral("clip_160x90.mp4")),
        };
        QVERIFY(!(locked + plain).contains(QString()));

        STEP(openWindow());
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("speed"), 8.0);
        QSignalSpy loaded(player, &MpvPlayer::fileLoaded);
        Watch watch(m_window.get());
        const Playlist *list = m_window->playlist();
        const auto failed = [list](const QStringList &files) {
            return std::count_if(files.begin(), files.end(), [list](const QString &f) { return !list->failureOf(f).isEmpty(); });
        };
        m_window->openFiles(locked + plain);
        QTRY_COMPARE_WITH_TIMEOUT(failed(locked) + loaded.count(), locked.size() + plain.size(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(player->isIdle() || player->isAtEnd(), 10000);
        watch.look();
        for (const QString &path : locked) {
            const QString name = QFileInfo(path).fileName();
            QVERIFY2(list->failureOf(path) == QStringLiteral("it is copy-protected"), qPrintable(name));
            QVERIFY2(watch.sawNoteAbout(QStringLiteral("Can't play %1: it is copy-protected").arg(name)),
                     qPrintable(watch.notes.join(QStringLiteral(" | "))));
        }
        QCOMPARE(failed(plain), 0);
        QVERIFY2(watch.otherSizes.isEmpty(), qPrintable(watch.otherSizes.join(QStringLiteral(", "))));

        // Alone: nothing after it makes mpv end it.
        loaded.clear();
        for (const QString &path : {locked.at(0), locked.at(2)}) {
            m_window->openFiles({path});
            QTRY_VERIFY_WITH_TIMEOUT(list->files() == QStringList{path} && failed({path}) == 1, 10000);
            QVERIFY(list->failureOf(path) == QStringLiteral("it is copy-protected"));
        }
        QCOMPARE(loaded.count(), 0);
    }

private:
    /// A new window at a size of the user's, which the window system has
    /// made.
    void openWindow()
    {
        m_window = std::make_unique<MainWindow>();
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Software OpenGL (CI machines) draws black frames without it.
        player->setMpvProperty(QStringLiteral("gpu-dumb-mode"), QStringLiteral("yes"));
        m_window->showRestored();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
        const QRect available = m_window->screen()->availableGeometry();
        const QSize size = kUserSize.boundedTo(available.size() - QSize(80, 120));
        m_window->setGeometry(QRect(available.topLeft() + QPoint(40, 60), size));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->size(), size, 5000);
        QTest::qWait(150);   // a window manager may still move it a little
    }

    /// Once the paused song's first sound or picture is ready, the song is
    /// still paused at its start: a player that started a song there (and
    /// not when it loaded) is caught here, before seekAndVolume() takes
    /// over and the song could no longer end early. Both read in turn
    /// after all the player asked of mpv up to and in its handling of that
    /// moment, so a play() sent then is in mpv's answer.
    void stillAtItsStart(const QStringList &soundReady, const QString &song)
    {
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY2_WITH_TIMEOUT(soundReady.contains(song),
                                  qPrintable(QStringLiteral("no first sound for %1; ready: %2")
                                                 .arg(song, soundReady.join(QStringLiteral(", ")))), 5000);
        QObject scope;
        QVariant paused;
        QVariant at;
        QVariant path;
        int answers = 0;
        player->readMpvProperty(QStringLiteral("pause"), &scope, [&](const QVariant &v) { paused = v, ++answers; });
        player->readMpvProperty(QStringLiteral("time-pos"), &scope, [&](const QVariant &v) { at = v, ++answers; });
        // ...of this song: one that played on could have ended by now, the
        // next held paused at its start in its place.
        player->readMpvProperty(QStringLiteral("path"), &scope, [&](const QVariant &v) { path = v, ++answers; });
        QTRY_COMPARE_WITH_TIMEOUT(answers, 3, 5000);
        QCOMPARE(QFileInfo(path.toString()).fileName(), song);
        QVERIFY2(paused.isValid() && paused.toBool(),
                 qPrintable(QStringLiteral("%1 plays once its first sound is ready").arg(song)));
        QVERIFY2(at.isValid() && at.toDouble() < 0.1,
                 qPrintable(QStringLiteral("%1 is at %2 s, not its start").arg(song, at.toString())));
        QVERIFY(player->isPaused());
    }

    /// The picture shown is drawn where it stays drawn, before
    /// seekAndVolume() times anything: 250 ms after a picture shows, the
    /// video moves to a window of its own (MpvVideoWidget::isDirect()), and
    /// the first frame drawn there of a picture of a new kind has the
    /// graphics driver build programs for it, on the window's thread. With
    /// software OpenGL, a busy computer and nothing in the driver's cache on
    /// disk (12 at once on 2 cores, each round with an empty cache) that
    /// took 430-615 ms for the cover, and it often fell just after Play: the
    /// test read the song 0.9-1.1 s late, while mpv played on, at its usual
    /// pace, to 1.65-1.75 s or to the song's end (24 runs in 36 passed;
    /// 36 in 36 with the video kept in the window, VP_VIDEO_DIRECT=0). The
    /// sound never stops for it, and the window only builds them once.
    /// A frame counts in the video's own window only once drawn there
    /// (MpvVideoWidget::framesDrawnDirect()): frameSwapped() also comes when
    /// Qt puts the window around it together.
    void settled()
    {
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        const auto drawnWhereItStays = [video] {
            return !video->directPending() && video->framesAnswered() == video->framesAsked()
                && (!video->isDirect() || video->framesDrawnDirect() > 0);
        };
        // qWaitFor, not QTRY_*: on a timeout that waits twice as long again.
        QVERIFY2(QTest::qWaitFor(drawnWhereItStays, 5000),
                 qPrintable(QStringLiteral("the picture is not drawn where it stays after 5 s: %1, %2 of %3 frames drawn%4")
                                .arg(video->directPending() ? QStringLiteral("a switch is on its way")
                                     : video->isDirect()    ? QStringLiteral("in its own window")
                                                            : QStringLiteral("in the window"))
                                .arg(video->framesAnswered())
                                .arg(video->framesAsked())
                                .arg(video->isDirect() && video->framesDrawnDirect() == 0 ? QStringLiteral(", none there yet")
                                                                                          : QString())));
    }

    /// On the paused song: a seek goes where it was sent, and the song
    /// plays on from there; the volume set is the volume mpv plays at.
    /// At half of normal speed, for these checks only.
    ///
    /// Paused right after a seek in a song, mpv reports a place up to its
    /// sound buffer short of the target (0.2 s of sound here with ao=null:
    /// 0.1 s of the song at half the speed, four times that at four times
    /// the speed): the sound it has queued is not counted yet. It plays
    /// from the target, so that is what is checked, as the song plays on.
    ///
    /// Half the speed, so the song is still playing when it is read: mpv
    /// ends a song as its last sound is queued, 0.4 s of sound ahead (see
    /// the pause held ahead in mixedFolderPlaysToTheEnd()). At normal speed
    /// the 2 s song sent to 1.2 s ended 0.4 s after Play, and the list went
    /// on; a read held back past that on a busy computer found mpv between
    /// files, with no place, which read as 0 s: "plays at 0 s", in 3 runs
    /// of 12 at once on 2 cores, each with no file in mpv. At half the
    /// speed it plays 1.2 s from there. It is read as soon as it moves on
    /// from the target, so a song that stands still fails too, and a read
    /// of no place, or of another file, says so. (A quarter of the speed
    /// is too slow: mpv 0.37 then stood still on the song with a cover.)
    ///
    /// Then it is read on, until 400 ms after Play and 0.15 s of the song
    /// later: each read is in the same song and never back from the one
    /// before. A player that plays from the target and then starts over (or
    /// goes back to it) a moment later, after the first read but within
    /// what a person hears as "it went back", fails there; the first read
    /// alone (55-73 ms after Play on an idle computer) missed one 100 ms
    /// after Play in 1 run of 3. A read between files is passed over (the
    /// next read says where it went on to); one in another file fails, as
    /// the first read does: the song played to its end, and the checks
    /// after this one, on this song, could not go on. The 2 s song sent to
    /// 1.2 s plays about 1.2 s at half the speed before mpv ends it, so that
    /// takes the test held up for 0.8 s past the read on (none in 36 runs of
    /// 12 at once on 2 cores).
    void seekAndVolume(double volume)
    {
        MpvPlayer *player = m_window->player();
        QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(player->duration() > 1.5, 5000);   // the 2 s tone
        player->setMpvProperty(QStringLiteral("speed"), 0.5);
        const auto timePos = [player] {
            return player->getMpvProperty(QStringLiteral("time-pos")).toDouble();
        };
        const auto fileName = [player] {
            return QFileInfo(player->getMpvProperty(QStringLiteral("path")).toString()).fileName();
        };
        const QString song = fileName();
        for (const double target : {1.2, 0.3}) {
            player->seekTo(target, true);
            QTRY_VERIFY2_WITH_TIMEOUT(timePos() > target - 0.3 && timePos() < target + 0.05,
                                      qPrintable(QStringLiteral("sent to %1 s, at %2 s").arg(target).arg(timePos())), 5000);
            const double paused = timePos();   // up to the sound buffer short of the target
            QElapsedTimer sincePlay;
            sincePlay.start();
            player->play();
            QTRY_VERIFY_WITH_TIMEOUT(!player->isPaused(), 5000);
            // Read until it has moved on from the target, or is anywhere
            // else: back from where it stood paused (started over, say), in
            // no file or in another.
            // (Once found, it is kept: QTRY asks again after its loop.)
            QVariant at;
            QString in;
            bool found = false;
            const auto movedOrElsewhere = [&] {
                if (found)
                    return true;
                at = player->getMpvProperty(QStringLiteral("time-pos"));
                in = fileName();
                found = in != song || !at.isValid() || at.toDouble() > target + 0.01 || at.toDouble() < paused - 0.02;
                return found;
            };
            QTRY_VERIFY2_WITH_TIMEOUT(movedOrElsewhere(),
                                      qPrintable(QStringLiteral("sent to %1 s and played, stands at %2 s")
                                                     .arg(target).arg(at.toDouble())), 5000);
            QVERIFY2(in == song && at.isValid(),
                     qPrintable(QStringLiteral("sent to %1 s in %2 and played, mpv is %3")
                                    .arg(target)
                                    .arg(song, in.isEmpty() ? QStringLiteral("between files: the song ended")
                                                            : QStringLiteral("in %1 at %2 s").arg(in, at.toString()))));
            QVERIFY2(at.toDouble() >= target - 0.02 && at.toDouble() < target + 0.5,
                     qPrintable(QStringLiteral("sent to %1 s, plays at %2 s").arg(target).arg(at.toDouble())));
            // Read on: in the same song, never back from the read before,
            // until 400 ms after Play and 0.15 s of the song on. (Kept once
            // found, as above.)
            double last = at.toDouble();
            QString wentBack;
            QString endedIn;
            bool readOn = false;
            const auto playedOn = [&] {
                if (readOn)
                    return true;
                const QVariant now = player->getMpvProperty(QStringLiteral("time-pos"));
                const QString nowIn = fileName();
                if (nowIn.isEmpty() || !now.isValid())
                    return false;   // between files: where it goes on to says
                if (nowIn != song) {   // the song ended, the list went on
                    endedIn = nowIn;
                    return readOn = true;
                }
                if (now.toDouble() < last - 0.02) {
                    wentBack = QStringLiteral("sent to %1 s and played, at %2 s, then back at %3 s, %4 ms after Play")
                                   .arg(target).arg(last).arg(now.toDouble()).arg(sincePlay.elapsed());
                    return readOn = true;
                }
                last = now.toDouble();
                return readOn = sincePlay.elapsed() >= 400 && last >= at.toDouble() + 0.15;
            };
            QTRY_VERIFY2_WITH_TIMEOUT(playedOn(),
                                      qPrintable(QStringLiteral("sent to %1 s and played, stands at %2 s")
                                                     .arg(target).arg(last)), 5000);
            player->pause();
            QVERIFY2(wentBack.isEmpty(), qPrintable(wentBack));
            QVERIFY2(endedIn.isEmpty(),
                     qPrintable(QStringLiteral("sent to %1 s in %2 and played, it ended before %3 ms after Play: mpv is in %4"
                                               " (the test was held up; the checks after this one need the song)")
                                    .arg(target).arg(song).arg(sincePlay.elapsed()).arg(endedIn)));
            QTRY_VERIFY_WITH_TIMEOUT(player->isPaused(), 5000);
        }
        player->setVolume(volume);
        QTRY_COMPARE_WITH_TIMEOUT(player->getMpvProperty(QStringLiteral("volume")).toDouble(), volume, 5000);
        // The player's own word (the volume bar) follows mpv's report of it.
        QTRY_COMPARE_WITH_TIMEOUT(player->volume(), volume, 5000);
        player->setMpvProperty(QStringLiteral("speed"), 4.0);
    }

    QTemporaryDir m_dir;
    std::unique_ptr<MainWindow> m_window;
};

QTEST_MAIN(TestMixedFolder)
#include "tst_mixed_folder.moc"
