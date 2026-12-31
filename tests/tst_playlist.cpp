#include "BigFolder.h"
#include "Skip.h"

#include "player/CloudFiles.h"
#include "player/PlaybackPolicy.h"
#include "player/WindowsPaths.h"
#include "playlist/FolderScan.h"
#include "playlist/MediaFiles.h"
#include "playlist/MediaSniff.h"
#include "playlist/MissingFiles.h"
#include "playlist/Playlist.h"

#include <QBuffer>
#include <QDir>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFont>
#include <QHash>
#include <QPersistentModelIndex>
#include <QLocale>
#include <QMimeData>
#include <QPixmap>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QScopeGuard>
#include <QUrl>
#include <cmath>

#include <algorithm>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#ifdef Q_OS_LINUX
#include <ctime>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

/// The reading thread's own time to hand over the first file of a folder of
/// 25,000, past what a bare listing of the folder costs it, as a share of
/// the time the same thread takes, right after, to sort the same names with
/// naturalLess() alone (firstFileOfAHugeFolderCostsLittleWork()).
[[maybe_unused]] constexpr double kHugeFolderFirstFileCpuShare = 1.0;

/// Creates an empty file (and its folders) under `root`.
void touch(const QString &root, const QString &relative)
{
    const QString path = root + QLatin1Char('/') + relative;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(path));
}

/// Paths relative to `root`, with '/' separators, for readable comparisons.
QStringList relative(const QString &root, const QStringList &paths)
{
    QStringList out;
    const QDir dir(root);
    for (const QString &p : paths)
        out.append(dir.relativeFilePath(p));
    return out;
}

/// A playlist of 3,000 songs that are there ("00 big.m3u", read first)
/// and a song it doesn't name, picked together, in the order they play.
QStringList bigListAndASong(const QString &root)
{
    touch(root, "Album/01 One.flac");
    QByteArray text;
    for (int i = 0; i < 3000; ++i) {
        touch(root, QStringLiteral("Many/song %1.mp3").arg(i));
        text += "Many/song " + QByteArray::number(i) + ".mp3\n";
    }
    QFile list(root + "/00 big.m3u");
    if (!list.open(QIODevice::WriteOnly))
        return {};
    list.write(text);
    list.close();
    return media::orderDroppedItems({root + "/Album/01 One.flac", root + "/00 big.m3u"});
}

/// A tracker song (.mod) whose first 64 bytes are all text, as a real one
/// can start: a 20-letter title, a first instrument's 22-letter name with
/// no padding zeros, its length 0x2A2A words ("**"), a fine-tune of -5
/// (0x0B), full volume ("@"), a loop from 0x2020 words ("  ") for 0x0920,
/// and a second instrument's 22-letter name. ProTracker's 31 instruments,
/// its "M.K." tag at byte 1080, one pattern with a note of the first
/// instrument, then its sound: FFmpeg plays it (7.68 s, by libopenmpt).
QByteArray trackerSongWithTextStart()
{
    QByteArray song("Summer Evening Theme");
    song += QByteArray("Soft pad, long release", 22) + QByteArray::fromHex("2a2a0b4020200920");
    song += QByteArray("Bass guitar, picked 02", 22) + QByteArray::fromHex("0000000000000001");
    song += QByteArray(29 * 30, '\0');   // instruments 3 to 31, unused
    song += char(1);                     // the song's length: one order
    song += char(0x7f);
    song += QByteArray(128, '\0');       // its orders: pattern 0
    song += "M.K.";
    QByteArray pattern(1024, '\0');
    pattern.replace(0, 4, QByteArray::fromHex("01ac1000"));   // C-2, instrument 1
    song += pattern;
    for (int i = 0; i < 0x2a2a * 2; ++i)
        song += char((i / 16) % 2 ? 0x40 : -0x40);   // a square wave
    return song;
}

/// `names` sort one way: the key gives the order of the compare, both ways
/// round, and no three go round in a circle. Every pair is compared once and
/// every three are looked at (hundreds of millions of them): for each a < b,
/// all the names after b at once, 64 to a word, must come after a too.
void checkSortsOneWay(const QStringList &names)
{
    const size_t n = size_t(names.size());
    const size_t words = (n + 63) / 64;
    std::vector<std::u32string> keys;
    for (const QString &name : names)
        keys.push_back(media::naturalSortKey(name));
    std::vector<signed char> order(n * n);
    std::vector<quint64> after(n * words, 0);   // a row for each name: the names after it
    for (size_t a = 0; a < n; ++a) {
        const QString &nameA = names.at(qsizetype(a));
        const std::u32string &keyA = keys[a];
        signed char *const row = order.data() + a * n;
        for (size_t b = 0; b < n; ++b) {
            const QString &nameB = names.at(qsizetype(b));
            const int r = media::naturalCompare(nameA, nameB);
            row[b] = r < 0 ? -1 : (r > 0 ? 1 : 0);
            if (r < 0)
                after[a * words + b / 64] |= quint64(1) << (b % 64);
            const int byKey = keyA.compare(keys[b]);
            const int k = byKey != 0 ? byKey : nameA.compare(nameB);
            if (row[b] != (k < 0 ? -1 : (k > 0 ? 1 : 0)))
                QFAIL(qPrintable(QStringLiteral("key and compare differ: [%1] [%2]").arg(nameA, nameB)));
        }
    }
    for (size_t a = 0; a < n; ++a) {
        const signed char *const row = order.data() + a * n;
        const quint64 *const afterA = after.data() + a * words;
        for (size_t b = 0; b < n; ++b) {
            if (row[b] != -order[b * n + a])
                QFAIL(qPrintable(QStringLiteral("both ways: [%1] [%2]").arg(names.at(qsizetype(a)), names.at(qsizetype(b)))));
            if (row[b] >= 0)
                continue;
            const quint64 *const afterB = after.data() + b * words;
            for (size_t w = 0; w < words; ++w) {
                const quint64 astray = afterB[w] & ~afterA[w];
                if (astray)
                    QFAIL(qPrintable(QStringLiteral("a cycle: [%1] < [%2] < [%3]")
                                         .arg(names.at(qsizetype(a)), names.at(qsizetype(b)),
                                              names.at(qsizetype(w * 64 + qCountTrailingZeroBits(astray))))));
            }
        }
    }
}

} // namespace

class TestPlaylist : public QObject
{
    Q_OBJECT
private slots:
    // --- the list and its current entry ------------------------------------

    void emptyByDefault()
    {
        Playlist p;
        QVERIFY(p.isEmpty());
        QCOMPARE(p.currentIndex(), -1);
        QVERIFY(p.current().isEmpty());
        QVERIFY(!p.next());
        QVERIFY(!p.previous());
        QCOMPARE(p.rowCount(), 0);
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

    void advanceThroughWholeList()
    {
        // What auto-advance does at each end of file: next() until false.
        Playlist p;
        p.setFiles({"1", "2", "3", "4"});
        QStringList played{p.current()};
        while (p.next())
            played.append(p.current());
        QCOMPARE(played, QStringList({"1", "2", "3", "4"}));
        QVERIFY(!p.hasNext());
        QVERIFY(p.hasPrevious());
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
        // ... and makes a "next" appear at the end of the list.
        QVERIFY(p.hasNext());
    }

    void insertBeforeCurrentShiftsIt()
    {
        Playlist p;
        p.setFiles({"a", "b", "c"});
        p.setCurrentIndex(1);
        QSignalSpy current(&p, &Playlist::currentIndexChanged);
        QCOMPARE(p.insert(0, {"x", "y"}), 0);
        QCOMPARE(p.files(), QStringList({"x", "y", "a", "b", "c"}));
        QCOMPARE(p.currentIndex(), 3);
        QCOMPARE(p.current(), QStringLiteral("b"));
        QCOMPARE(current.count(), 1);

        // After the current entry: it stays where it is.
        QCOMPARE(p.insert(4, {"z"}), 4);
        QCOMPARE(p.files(), QStringList({"x", "y", "a", "b", "z", "c"}));
        QCOMPARE(p.current(), QStringLiteral("b"));
        // Out of range means at the end.
        QCOMPARE(p.insert(-1, {"end"}), 6);
        QCOMPARE(p.files().last(), QStringLiteral("end"));
    }

    void insertIntoEmptyListSelectsFirst()
    {
        Playlist p;
        p.insert(0, {"a", "b"});
        QCOMPARE(p.currentIndex(), 0);
    }

    void removeOthersKeepsCurrent()
    {
        Playlist p;
        p.setFiles({"a", "b", "c", "d", "e"});
        p.setCurrentIndex(2);   // c
        QSignalSpy removed(&p, &Playlist::currentRemoved);
        p.remove({0, 4, 4, 99, -1});   // duplicates and bad rows are ignored
        QCOMPARE(p.files(), QStringList({"b", "c", "d"}));
        QCOMPARE(p.current(), QStringLiteral("c"));
        QCOMPARE(p.currentIndex(), 1);
        QCOMPARE(removed.count(), 0);
    }

    void removeCurrentMovesToTheNextOne()
    {
        Playlist p;
        p.setFiles({"a", "b", "c", "d"});
        p.setCurrentIndex(1);   // b
        QSignalSpy removed(&p, &Playlist::currentRemoved);
        p.remove({1, 2});   // b (current) and c
        QCOMPARE(p.files(), QStringList({"a", "d"}));
        QCOMPARE(p.current(), QStringLiteral("d"));
        QCOMPARE(removed.count(), 1);
    }

    void removeCurrentAtTheEndLeavesNone()
    {
        Playlist p;
        p.setFiles({"a", "b"});
        p.setCurrentIndex(1);
        QSignalSpy removed(&p, &Playlist::currentRemoved);
        p.remove({1});
        QCOMPARE(p.files(), QStringList({"a"}));
        QCOMPARE(p.currentIndex(), -1);
        QVERIFY(p.current().isEmpty());
        QCOMPARE(removed.count(), 1);
        QVERIFY(!p.next());
    }

    void removeEverything()
    {
        Playlist p;
        p.setFiles({"a", "b", "c"});
        p.remove({2, 1, 0});
        QVERIFY(p.isEmpty());
        QCOMPARE(p.currentIndex(), -1);
    }

    void moveRowsDown()
    {
        Playlist p;
        p.setFiles({"a", "b", "c", "d", "e"});
        p.setCurrentIndex(3);   // d
        // Drag a and b to just before e.
        QCOMPARE(p.move({0, 1}, 4), 2);
        QCOMPARE(p.files(), QStringList({"c", "d", "a", "b", "e"}));
        QCOMPARE(p.current(), QStringLiteral("d"));
        QCOMPARE(p.currentIndex(), 1);
    }

    void moveRowsUpAndToTheEnd()
    {
        Playlist p;
        p.setFiles({"a", "b", "c", "d", "e"});
        p.setCurrentIndex(0);
        QCOMPARE(p.move({4, 2}, 1), 1);   // c and e, in list order, before b
        QCOMPARE(p.files(), QStringList({"a", "c", "e", "b", "d"}));
        QCOMPARE(p.current(), QStringLiteral("a"));
        QCOMPARE(p.move({0}, 5), 4);      // a to the end
        QCOMPARE(p.files(), QStringList({"c", "e", "b", "d", "a"}));
        QCOMPARE(p.currentIndex(), 4);
    }

    void moveTheCurrentEntry()
    {
        Playlist p;
        p.setFiles({"a", "b", "c"});
        p.setCurrentIndex(2);
        QSignalSpy removed(&p, &Playlist::currentRemoved);
        p.move({2}, 0);
        QCOMPARE(p.files(), QStringList({"c", "a", "b"}));
        QCOMPARE(p.currentIndex(), 0);
        QCOMPARE(removed.count(), 0);
        // Next now follows the new order.
        QVERIFY(p.next());
        QCOMPARE(p.current(), QStringLiteral("a"));
    }

    void moveOntoItselfChangesNothing()
    {
        Playlist p;
        p.setFiles({"a", "b", "c"});
        QSignalSpy changed(&p, &Playlist::filesChanged);
        p.move({1}, 1);
        p.move({1}, 2);
        QCOMPARE(p.files(), QStringList({"a", "b", "c"}));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(p.move({}, 0), -1);
    }

    void sameFileTwiceIsTrackedByPosition()
    {
        Playlist p;
        p.setFiles({"a", "b", "a"});
        p.setCurrentIndex(2);
        p.remove({0});
        QCOMPARE(p.currentIndex(), 1);
        QCOMPARE(p.current(), QStringLiteral("a"));
    }

    void modelShowsNamesAndMarksCurrent()
    {
        Playlist p;
        const QString a = QDir::fromNativeSeparators(QDir::tempPath() + "/movies/First.mkv");
        p.setFiles({a, "https://example.com/stream/live.m3u8", "song.mp3"});
        QCOMPARE(p.data(p.index(0)).toString(), QStringLiteral("First.mkv"));
        QCOMPARE(p.data(p.index(1)).toString(), QStringLiteral("live.m3u8"));
        QCOMPARE(p.data(p.index(0), Playlist::PathRole).toString(), a);
        QCOMPARE(p.data(p.index(0), Qt::ToolTipRole).toString(), QDir::toNativeSeparators(a));
        QVERIFY(p.data(p.index(0), Playlist::IsCurrentRole).toBool());
        QVERIFY(p.data(p.index(0), Qt::FontRole).value<QFont>().bold());
        QVERIFY(!p.data(p.index(1), Qt::FontRole).isValid());

        p.setCurrentStyle(QIcon(), QColor(0xFF, 0x8A, 0x3D));
        QCOMPARE(p.data(p.index(0), Qt::ForegroundRole).value<QColor>(), QColor(0xFF, 0x8A, 0x3D));

        QSignalSpy data(&p, &Playlist::dataChanged);
        p.setCurrentIndex(2);
        QVERIFY(data.count() >= 2);   // the old and the new current row repaint
        QVERIFY(!p.data(p.index(0), Playlist::IsCurrentRole).toBool());
        QVERIFY(p.data(p.index(2), Playlist::IsCurrentRole).toBool());
    }

    // Names and links with what looks like HTML in them: the tooltip spells
    // them out as they are, line for line, and shows and fetches nothing
    // they speak of. Other names' tooltips are the plain text.
    void toolTipsShowNamesAsTheyAre()
    {
        // What a tooltip shows of `tip`, as Qt draws it.
        const auto shown = [](const QString &tip) {
            if (!Qt::mightBeRichText(tip))
                return tip;
            QTextDocument text;
            text.setHtml(tip);
            return text.toPlainText();
        };
        for (const char *name : {"/m/<b>Live</b> in Rome.mkv", "/m/<img src=\"cover.png\">.mkv", "/m/<h1>.mkv",
                                 "https://example.com/<a href=\"x\">a</a>  &amp; b.mp4", "/m/A &lt;b> B.mkv",
                                 "/m/<i>two  spaces</i>/  <b>.mkv"}) {
            const QString path = QString::fromUtf8(name);
            Playlist p;
            p.setFiles({path});
            const auto tip = [&p] { return p.data(p.index(0), Qt::ToolTipRole).toString(); };
            QCOMPARE(shown(tip()), QDir::toNativeSeparators(path));
            QVERIFY2(!tip().contains(QLatin1String("<img")), qPrintable(tip()));
            p.setFailed(path, "the file is empty (0 bytes)");
            QCOMPARE(shown(tip()), QDir::toNativeSeparators(path) + "\nCan't play: the file is empty (0 bytes)");
            // The list itself and a screen reader have the name as it is.
            QVERIFY2(path.endsWith(p.data(p.index(0)).toString()), qPrintable(p.data(p.index(0)).toString()));
        }
        for (const char *name : {"/m/Tom & Jerry.mkv", "/m/1 < 2.mkv", "/m/a <3 b.mkv", "/m/Q&A \"x\" 'y'.mkv", "/m/Ünï ✨.mkv"}) {
            Playlist p;
            p.setFiles({QString::fromUtf8(name)});
            QCOMPARE(p.data(p.index(0), Qt::ToolTipRole).toString(), QDir::toNativeSeparators(QString::fromUtf8(name)));
        }
    }

    void unplayableFileIsMarkedUntilItPlays()
    {
        Playlist p;
        p.setFiles({"/m/a.mp4", "/m/broken.mp4", "/m/c.mp4", "/m/broken.mp4"});
        const QIcon mark(QPixmap(16, 16));
        p.setFailedStyle(mark, QColor(0x7A, 0x80, 0x8A));
        QSignalSpy changed(&p, &Playlist::dataChanged);
        p.setFailed("/m/broken.mp4", "it is not a video or audio file");
        QCOMPARE(changed.count(), 2);   // both of its rows repaint
        for (int row : {1, 3}) {
            QCOMPARE(p.data(p.index(row), Qt::ForegroundRole).value<QColor>(), QColor(0x7A, 0x80, 0x8A));
            QCOMPARE(p.data(p.index(row), Qt::DecorationRole).value<QIcon>().cacheKey(), mark.cacheKey());
            const QString tip = p.data(p.index(row), Qt::ToolTipRole).toString();
            QVERIFY2(tip.endsWith("\nCan't play: it is not a video or audio file"), qPrintable(tip));
            QVERIFY2(tip.startsWith(QDir::toNativeSeparators("/m/broken.mp4")), qPrintable(tip));
        }
        QVERIFY(!p.data(p.index(2), Qt::ForegroundRole).isValid());
        QCOMPARE(p.data(p.index(2), Qt::ToolTipRole).toString(), QDir::toNativeSeparators("/m/c.mp4"));
        // The mark follows the file when it moves...
        p.move({1}, 0);
        QCOMPARE(p.fileAt(0), QStringLiteral("/m/broken.mp4"));
        QVERIFY(p.data(p.index(0), Qt::ToolTipRole).toString().contains("Can't play"));
        QVERIFY(!p.data(p.index(1), Qt::ToolTipRole).toString().contains("Can't play"));
        // ...and goes once it plays.
        p.clearFailed("/m/broken.mp4");
        QVERIFY(p.failureOf("/m/broken.mp4").isEmpty());
        QVERIFY(!p.data(p.index(0), Qt::ToolTipRole).toString().contains("Can't play"));
        QVERIFY(!p.data(p.index(0), Qt::ForegroundRole).isValid());
    }

    // Many files marked at once (a run of files that are gone): each is
    // marked, with one change report for the rows they span.
    void manyFilesAreMarkedInOneStep()
    {
        Playlist p;
        QStringList files;
        for (int i = 0; i < 2000; ++i)
            files.append(QStringLiteral("/stick/%1.mp4").arg(i));
        p.setFiles(QStringList{"/disk/first.mp4"} + files + QStringList{"/disk/last.mp4"});
        QSignalSpy changed(&p, &Playlist::dataChanged);
        p.setFailed(files, "the file is no longer there");
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.first().at(0).value<QModelIndex>().row(), 1);
        QCOMPARE(changed.first().at(1).value<QModelIndex>().row(), 2000);
        for (const QString &file : files)
            QCOMPARE(p.failureOf(file), QStringLiteral("the file is no longer there"));
        QVERIFY(p.failureOf("/disk/first.mp4").isEmpty());
        QVERIFY(p.failureOf("/disk/last.mp4").isEmpty());
        // Marked again for the same reason: nothing changes, nothing repaints.
        p.setFailed(files, "the file is no longer there");
        QCOMPARE(changed.count(), 1);
        // Each still plays when it can: its mark goes alone.
        p.clearFailed(files.at(5));
        QVERIFY(p.failureOf(files.at(5)).isEmpty());
        QVERIFY(!p.failureOf(files.at(6)).isEmpty());
    }

    // The highest folder that is gone above a file that is gone: every file
    // below it can be passed over without asking the disk again.
    void goneFolderIsTheHighestOneGone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = QDir::cleanPath(dir.path());
        QVERIFY(QDir().mkpath(root + "/Stays"));
        // The file alone is gone: its folder is there, so nothing is.
        QVERIFY(missing::goneFolder(root + "/Stays/gone.mp4").isEmpty());
        // Its folder is gone: that folder.
        QCOMPARE(missing::goneFolder(root + "/Moved/gone.mp4"), root + "/Moved");
        // A drive with folders in folders, gone: the highest gone one.
        QCOMPARE(missing::goneFolder(root + "/Stick/Shows/Season 2/e01.mp4"), root + "/Stick");
        // Either kind of slash, and ".." spelled out.
        QCOMPARE(missing::goneFolder(QDir::toNativeSeparators(root + "/Stays/../Stick/a/b.mp4")), root + "/Stick");
        // A link is not a file on a disk.
        QVERIFY(missing::goneFolder("https://example.com/gone/video.mp4").isEmpty());
        QVERIFY(missing::goneFolder(QString()).isEmpty());
    }

    // How far a run of gone files reaches, as the window asks it.
    void findRunStopsAtTheFirstFileThatIsThere()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = QDir::cleanPath(dir.path());
        QVERIFY(QDir().mkpath(root + "/Stays"));
        QFile there(root + "/Stays/04.mp4");
        QVERIFY(there.open(QIODevice::WriteOnly));
        there.close();
        // Only files deleted: the next ones of its folder are asked about,
        // up to the first that is there.
        missing::Run run = missing::findRun(root + "/Stays/01.mp4", true,
                                            {root + "/Stays/02.mp4", root + "/Stays/03.mp4", root + "/Stays/04.mp4",
                                             root + "/Stays/05.mp4"},
                                            1000);
        QVERIFY(run.gone);
        QCOMPARE(run.following, 2);
        // Another folder is left to mpv, even if its files are gone.
        run = missing::findRun(root + "/Stays/01.mp4", true, {root + "/Elsewhere/02.mp4"}, 1000);
        QCOMPARE(run.following, 0);
        // A folder gone: all below it, subfolders too, by name alone, up to
        // a file elsewhere.
        run = missing::findRun(root + "/Stick/S1/01.mp4", false,
                               {root + "/Stick/S1/02.mp4", root + "/Stick/S2/01.mp4", root + "/Stays/04.mp4",
                                root + "/Stick/S2/02.mp4"},
                               1000);
        QVERIFY(run.gone);
        QCOMPARE(run.following, 2);
        // The file is there after all (a file cut short, not a drive gone).
        run = missing::findRun(root + "/Stays/04.mp4", true, {root + "/Stays/05.mp4"}, 1000);
        QVERIFY(!run.gone);
        QCOMPARE(run.following, 0);
        // No time to ask: nothing more is passed over.
        run = missing::findRun(root + "/Stays/01.mp4", true, {root + "/Stays/02.mp4"}, 0);
        QVERIFY(run.gone);
        QCOMPARE(run.following, 0);
    }

    void isInsideGoesByNameAlone()
    {
        QVERIFY(missing::isInside("/media/stick/a.mp4", "/media/stick"));
        QVERIFY(missing::isInside("/media/stick/Shows/S1/a.mp4", "/media/stick"));
        QVERIFY(missing::isInside("/media/stick/a.mp4", "/media/stick/"));
        // A folder whose name starts the same is another folder.
        QVERIFY(!missing::isInside("/media/stick2/a.mp4", "/media/stick"));
        QVERIFY(!missing::isInside("/media/stick", "/media/stick"));
        QVERIFY(!missing::isInside("/media/other/a.mp4", "/media/stick"));
        QVERIFY(!missing::isInside("/media/stick/a.mp4", QString()));
        QVERIFY(!missing::isInside("https://host/media/stick/a.mp4", "/media/stick"));
        // The top of a drive or of the disk.
        QVERIFY(missing::isInside("/a.mp4", "/"));
        // A folder given relative to the current folder is made absolute like
        // the path. Guards the Windows drive fix (#140) on Linux too: with the
        // folder left as "sub", this row fails on every system.
        QVERIFY(missing::isInside("sub/a.mp4", "sub"));
#ifdef Q_OS_WIN
        QVERIFY(missing::isInside("E:\\Films\\a.mp4", "E:/"));
        QVERIFY(missing::isInside("e:/films/a.mp4", "E:/Films"));   // any case
        QVERIFY(missing::isInside("//server/share/Films/a.mp4", "//server/share"));
        QVERIFY(!missing::isInside("F:/Films/a.mp4", "E:/"));
#else
        QVERIFY(!missing::isInside("/Media/Stick/a.mp4", "/media/stick"));   // case counts here
#endif
    }

    void dragDataNamesRows()
    {
        Playlist p;
        p.setFiles({"a", "b", "c"});
        std::unique_ptr<QMimeData> mime(p.mimeData({p.index(2), p.index(0)}));
        QCOMPARE(mime->data(Playlist::rowsMimeType()), QByteArray("0,2"));
        QCOMPARE(p.draggedRows(mime.get()), QList<int>({0, 2}));
        // Rows added above them while the drag is under way (a folder still
        // being read), and one of them removed: the drop moves the same
        // entries, where they are now.
        p.insert(1, {"x", "y"});
        p.remove({0});
        QCOMPARE(p.files(), QStringList({"x", "y", "b", "c"}));
        QCOMPARE(p.draggedRows(mime.get()), QList<int>({3}));
        // A drag from elsewhere: its row numbers.
        QMimeData plain;
        plain.setData(Playlist::rowsMimeType(), "1,2");
        QCOMPARE(p.draggedRows(&plain), QList<int>({1, 2}));
        QVERIFY(p.flags(p.index(0)) & Qt::ItemIsDragEnabled);
        QVERIFY(!(p.flags(p.index(0)) & Qt::ItemIsDropEnabled));   // drops land between rows
        QVERIFY(p.flags(QModelIndex()) & Qt::ItemIsDropEnabled);
    }

    // --- natural order ------------------------------------------------------

    void naturalOrder()
    {
        const QStringList expected = {
            "1.mp4",           "2.mp4",          "10.mp4",
            "clip 2.mp4",      "Clip 9.mp4",     "clip 10.mp4",    "Clip 100.mp4",   "Clip.mp4",
            "ep1.mkv",         "Ep2.mkv",        "ep10.mkv",       "Ep11.mkv",
            "show s1e2.mkv",   "show s1e10.mkv", "show s2e1.mkv",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
    }

    void naturalOrderDetails()
    {
        QVERIFY(media::naturalLess("a2", "a10"));
        QVERIFY(!media::naturalLess("a10", "a2"));
        QVERIFY(media::naturalLess("file", "file1"));
        QVERIFY(media::naturalLess("b", "C"));          // case doesn't decide order...
        QVERIFY(media::naturalCompare("ep01", "ep1") != 0);   // ...but ties are broken
        QCOMPARE(media::naturalCompare("x", "x"), 0);
        QVERIFY(media::naturalLess("track 007", "track 8"));
        QVERIFY(media::naturalLess("99999999999999999998", "99999999999999999999"));   // no overflow
    }

    // Accented letters sort with their plain letter, as Explorer and Finder
    // sort them, not after "z"; the accent only breaks a tie. The same
    // whether "é" is one character or "e" and a mark (as macOS may store
    // it). Scripts without such letters keep their own order.
    void naturalOrderWithAccents()
    {
        const QStringList expected = {
            "Apple.mp4",       "Cafe\u0301 2.mp4", "Cafe 3.mp4",  "Cafe.mp4",    "Café.mp4",
            "écho.mp3",        "Élan.flac",         "émission 9.mp3", "Émission 10.mp3",
            "Über.mp4",        "Zoë.mp4",           "Zoo.mp4",     "Привет.opus", "가다.m4a",   "각나.m4a",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
        QVERIFY(media::naturalCompare("Café", "Cafe") != 0);   // still told apart
        QVERIFY(media::naturalCompare("Cafe\u0301", "Café") != 0);
    }

    // The order doesn't hang on the computer's language: a folder plays in
    // the same order on a PC or Mac set to any language, and on CI. These
    // names are where languages' own alphabets disagree (Swedish puts "Ä"
    // and "Ö" after "Z", Czech "ch" after "h", Turkish tells "I" from "İ"),
    // so an order taken from the language (QCollator, QLocale::compare(),
    // which follow QLocale's default) would move them.
    void naturalOrderIsTheSameInEveryLanguage()
    {
        const QStringList expected = {
            "Apple.mp4", "Ärger.mp4", "chata.mp4", "hrad.mp4", "Istanbul.mp4", "İzmir.mp4",
            "Öl.mp4",    "Ozean.mp4", "Zebra.mp4", "Ёлка.mp4", "Жук.mp4",    "Яблоко.mp4",
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : expected)
            touch(dir.path(), name);
        const QLocale before;
        const auto restore = qScopeGuard([&before] { QLocale::setDefault(before); });
        for (const char *language : {"C", "en_US", "sv_SE", "cs_CZ", "tr_TR", "de_DE", "ru_RU", "ja_JP", "he_IL"}) {
            QLocale::setDefault(QLocale(QString::fromLatin1(language)));
            QStringList shuffled = expected;
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            const auto says = [language](const char *what, const QStringList &order) {
                return QStringLiteral("%1 in %2: %3").arg(QLatin1String(what), QLatin1String(language), order.join(u", "));
            };
            QVERIFY2(shuffled == expected, qPrintable(says("sorted", shuffled)));
            const QStringList scanned = relative(dir.path(), media::expandPaths({dir.path()}));
            QVERIFY2(scanned == expected, qPrintable(says("a folder", scanned)));
        }
    }

    // A name that starts with a space or a symbol comes before one that
    // starts with a digit, and a digit before a letter, as Explorer and
    // Finder list them: Windows' own sort tables (CompareStringEx with
    // SORT_DIGITSASNUMBERS) and ICU's (which Finder's sort uses) both put
    // spaces, punctuation and symbols first. The player put digits first
    // before (as Wine's own StrCmpLogicalW does, which real Windows
    // doesn't). The same for a folder read from the disk, which sorts by
    // naturalSortKey().
    void namesStartingWithASymbolComeFirst()
    {
        const QStringList expected = {
            " leading space.mp4", "_Extras.mp4",  "-leading dash.mp4",  "!Important.mp4",
            "(2019) Film.mp4",    "[Bonus] Making of.mp4", "~tilde.mp4", "✨ Sparkle.mp4",
            "\U0001F3AC Clapper.mp4", "01 Intro.mp4", "2 Two.mp4",   "10 Ten.mp4",
            "Apple.mp4",          "Élan.mp4",  "Zebra.mp4",        "\U0001D400 bold.mp4",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : expected)
            touch(dir.path(), name);
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
    }

    // Inside a name too: "Movie (2)" and "Movie 2" before "Movie2", and
    // "always.dat" before "always2.dat" (as Windows 10 lists them: Wine's
    // bug 49778). The space, "_", "-" and "." between them in Finder's
    // order; Explorer agrees on all of these but the hyphen, which it
    // passes over.
    void symbolsInsideANameSortBeforeDigits()
    {
        const QStringList expected = {
            "always.dat", "always2.dat",
            "Movie (2).mkv", "Movie 2.mkv", "Movie_2.mkv", "Movie-2.mkv", "Movie.mkv", "Movie2.mkv", "Movie10.mkv",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
    }

    // Explorer and Finder each have an order of their own among symbols,
    // and differ on a third of the pairs ("_" is first in Finder, late in
    // Explorer). The player's order keeps every pair the two agree on (each
    // of "+" "<" "=" ">" after "(" "[" "^" "_", curly quotes before them,
    // say); where they differ it goes by character code. The hyphen, the
    // dashes and the apostrophe are placed by Finder alone: Explorer passes
    // over them.
    void symbolOrderKeepsWhatExplorerAndFinderAgreeOn()
    {
        const QString order = QStringLiteral(" _-\u2013\u2014!,.:;?\u00a1\u00bf\u00b7\u2026'\"#$%&()*/@[\\]^`{|}~"
                                             "\u2018\u2019\u201c\u201d+<=>\u00a3\u00a5\u00ab\u00bb\u00a7\u00a9"
                                             "\u00ae\u00b0\u00b6\u2022\u20ac\u2605\u266a\u2728");
        QStringList expected;
        for (const QChar c : order)
            expected.append(QString(c) + QStringLiteral("x"));
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
        // Each symbol before "x" in Explorer's order (Windows' sort tables,
        // as CompareStringEx gives them under Wine) and Finder's (ICU's
        // root order): the player agrees with each pair the two agree on.
        const QString explorer = QStringLiteral(" !\"#$%&()*,./:;?@[\\]^_`{|}~\u00a1\u00bf\u2018\u2019\u201c\u201d"
                                                "\u00a3\u00a5\u20ac+<=>\u00ab\u00bb\u00a7\u00a9\u00ae\u00b0\u00b6"
                                                "\u00b7\u2026\u2605\u266a\u2728\u2022");
        const QString finder = QStringLiteral(" _-\u2013\u2014,;:!\u00a1?\u00bf\u2026.\u00b7'\u2018\u2019\"\u201c"
                                              "\u201d\u00ab\u00bb()[]{}\u00a7\u00b6@*/\\&#%\u2022`^\u00b0\u00a9\u00ae"
                                              "+<=>|~\u2605\u266a\u2728$\u00a3\u00a5\u20ac");
        QCOMPARE(finder.size(), order.size());
        int agreed = 0;
        for (const QChar a : finder) {
            for (const QChar b : finder) {
                if (a == b)
                    continue;
                const bool inFinder = finder.indexOf(a) < finder.indexOf(b);
                const bool known = explorer.contains(a) && explorer.contains(b);
                if (known && (explorer.indexOf(a) < explorer.indexOf(b)) != inFinder)
                    continue;
                ++agreed;
                QVERIFY2(media::naturalLess(QString(a) + "x", QString(b) + "x") == inFinder,
                         qPrintable(QStringLiteral("\"%1\" and \"%2\"").arg(a).arg(b)));
            }
        }
        QVERIFY(agreed > 2000);
        // A symbol with a stroke over it sorts as the symbol, as "é" sorts
        // as "e" ("≠" is "=" and a mark); math signs, arrows, other
        // symbols and emoji after those above, by their code (an arrow
        // before "✨", as in both).
        QVERIFY(media::naturalLess("\u2260x", ">x"));
        QVERIFY(media::naturalLess("\u2192x", "\u2728x"));
        QVERIFY(media::naturalLess("\u2728x", "\U0001F3ACx"));
    }

    // Symbols the order above doesn't name go where both Explorer and
    // Finder put them: a full-width, small or vertical form ("！", "﹙",
    // "︵") with its plain sign, a CJK bracket ("「", "【", "《") among the
    // brackets and quotes, a CJK comma or full stop with "," and ".",
    // "†" and "‰" after "¶", "¢" before "£", arrows and math signs among
    // the other symbols. The two orders below are Windows' sort tables
    // (CompareStringEx with SORT_DIGITSASNUMBERS, under Wine 9.0) and ICU
    // 74's (numeric, case ignored) for each sign followed by "x", ties
    // between tabs. The player keeps every pair the two agree on but those
    // with "¬" (both put it after the arrows and "±", "×", "÷"; the player
    // by its code, before them). Before, everything outside kSymbolOrder
    // went after it by code: 960 of these pairs the other way round.
    void symbolsOfEveryKindSortWithTheirKin()
    {
        const QStringList explorer = QStringLiteral(
            " \t!\t\uff01\t\"\t#\t\uff03\t$\t%\t&\t\uff06\t(\t\uff08\t"
            ")\t\uff09\t*\t,\t\u3001\t.\t\u3002\t/\t:\t;\t?\t@\t"
            "[\t\uff3b\t\\\t]\t\uff3d\t^\t_\t\uff3f\t`\t{\t|\t}\t"
            "~\t\u00a1\t\u00a6\t\u00a8\t\u00bf\t\u2018\t\u2019\t\u201a\t\u201c\t\u201d\t\u201e\t\u2032\t"
            "\u2033\t\u2039\t\u203a\t\u00a2\u300a\t\u00a3\t\u00a4\u300b\t\u00a5\t\u300c\t\u300d\t\u3010\t\u3011\t\u20ac\t"
            "+\t<\t=\t>\t\u00b1\t\u00ab\t\u00bb\t\u00d7\t\u00f7\t\u2192\t\u2190\t\u00a7\t"
            "\u00a9\t\u00ac\t\u00ae\t\u00b0\t\u00b6\t\u00b7\t\u30fb\t\u2026\t\u2606\t\u2605\t\u2665\t\u266a\t"
            "\u2713\t\u2728\t\u2020\t\u2021\t\u2022\t\u2030\t0\t1\t9\taA\t\u00e9\t\u2122\t"
            "'\t-\t\u2013\t\u2014\t\u03a9\t\u044f\t\U0001f3ac\t\U0001f600").split(u'\t');
        const QStringList finder = QStringLiteral(
            " \t_\uff3f\t-\t\u2013\t\u2014\t\u30fb\t,\t\u3001\t;\t:\t!\uff01\t\u00a1\t"
            "?\t\u00bf\t\u2026\t.\t\u3002\t\u00b7\t'\t\u2018\t\u2019\t\u201a\t\u2039\t\u203a\t"
            "\"\t\u201c\t\u201d\t\u201e\t\u00ab\t\u00bb\t(\uff08\t)\uff09\t[\uff3b\t]\uff3d\t{\t}\t"
            "\u300a\t\u300b\t\u300c\t\u300d\t\u3010\t\u3011\t\u00a7\t\u00b6\t@\t*\t/\t\\\t"
            "&\uff06\t#\uff03\t%\t\u2030\t\u2020\t\u2021\t\u2022\t\u2033\t\u2032\t`\t^\t\u00a8\t"
            "\u00b0\t\u00a9\t\u00ae\t\u2190\t\u2192\t+\t\u00b1\t\u00f7\t\u00d7\t<\t=\t>\t"
            "\u00ac\t|\t\u00a6\t~\t\u2605\t\u2606\t\u2665\t\u266a\t\u2713\t\u2728\t\U0001f3ac\t\U0001f600\t"
            "\u00a4\t\u00a2\t$\t\u00a3\t\u00a5\t\u20ac\t0\t1\t9\taA\t\u00e9\t\u2122\t"
            "\u03a9\t\u044f").split(u'\t');
        const auto rankIn = [](const QStringList &order) {
            QHash<QString, int> rank;
            for (int k = 0; k < order.size(); ++k) {
                const QString group = order.at(k);
                for (qsizetype i = 0; i < group.size(); ++i) {
                    const qsizetype n = group.at(i).isHighSurrogate() ? 2 : 1;
                    rank.insert(group.mid(i, n), k);
                    i += n - 1;
                }
            }
            return rank;
        };
        const QHash<QString, int> inExplorer = rankIn(explorer);
        const QHash<QString, int> inFinder = rankIn(finder);
        QCOMPARE(inExplorer.size(), inFinder.size());
        int agreed = 0;
        QStringList wrong;
        for (auto a = inExplorer.cbegin(); a != inExplorer.cend(); ++a) {
            for (auto b = inExplorer.cbegin(); b != inExplorer.cend(); ++b) {
                const int e = a.value() - b.value();
                const int f = inFinder.value(a.key()) - inFinder.value(b.key());
                if (e >= 0 || f >= 0)
                    continue;   // only pairs that both put a first
                if (a.key() == QStringLiteral("\u00ac") || b.key() == QStringLiteral("\u00ac"))
                    continue;
                ++agreed;
                if (!media::naturalLess(a.key() + "x", b.key() + "x"))
                    wrong.append(a.key() + " " + b.key());
            }
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(QStringLiteral("%1 pairs: %2").arg(wrong.size()).arg(wrong.mid(0, 40).join(u", "))));
        QVERIFY2(agreed > 3700, qPrintable(QString::number(agreed)));   // 3,745

        // Each form sorts as its plain sign: the same key, the plain text
        // breaking the tie.
        const QList<QPair<QString, QString>> forms = {
            {"\uff01", "!"}, {"\uff03", "#"}, {"\uff08", "("}, {"\uff3b", "["}, {"\uff3f", "_"},
            {"\uff5e", "~"}, {"\ufe59", "("}, {"\ufe35", "("}, {"\ufe50", ","}, {"\uff64", "\u3001"},
            {"\uff62", "\u300c"}, {"\u3000", " "}, {"\u00a0", " "}, {"\u2011", "\u2010"}, {"\uffe5", "\u00a5"},
            {"\uff21", "A"}, {"\uff5a", "z"}, {"\u203c", "!!"}, {"\u2049", "!?"}, {"\u2122", "TM"},
            {"\u2103", "\u00b0C"}, {"\u2033", "\u2032\u2032"}, {"\u222c", "\u222b\u222b"},
        };
        for (const auto &[form, plain] : forms) {
            QVERIFY2(media::naturalSortKey(form + "x") == media::naturalSortKey(plain + "x"),
                     qPrintable(form + " and " + plain));
            const int byName = media::naturalCompare(form + "x", plain + "x");
            QVERIFY(byName != 0 && (byName < 0) == ((form + "x").compare(plain + "x") < 0));
        }
        // The ellipsis keeps its own place, before "'" (as in both), not
        // as three full stops.
        QVERIFY(media::naturalLess("\u2026x", "'x"));
        QVERIFY(media::naturalLess(".x", "\u2026x"));
    }

    // A folder of such names, read from the disk, plays in the order on
    // which Explorer and Finder agree, pair by pair (measured as above):
    // wide forms with their plain twins, CJK brackets among the brackets,
    // "†" and "※" after "¶", "₩" after "€", arrows and "∞" before "★", a
    // wide "Ｚｅｂｒａ" with "Zebra", "™" as "TM". Before, every name led by
    // a sign outside kSymbolOrder came after "✨" by code (189 of the 601
    // pairs the two agree on the other way round), and "™ Brand" and
    // "Ｚｅｂｒａ" after "Zoo". Where they disagree ("_" first in Finder,
    // late in Explorer; "€" and "₩" early in Explorer, last in Finder; "∞"
    // after the digits in Explorer), the player keeps its order.
    void wideAndCjkNamesPlayInTheOrderBothAgreeOn()
    {
        const QStringList expected = {
            " Space.mp4",       "_Extras.mp4",      "!Important.mp4",   "\uff01Wide bang.mp4",
            "\u3001Comma.mp4", "(2019) Film.mp4",  "\uff082020\uff09 Wide.mp4", "[Bonus].mp4",
            "\uff3bWide\uff3d.mp4", "\u2018Quoted\u2019.mp4", "\u300aBook\u300b.mp4", "\u300cKagi\u300d.mp4",
            "\u300eDouble\u300f.mp4", "\u3010Live\u3011.mp4", "+Plus.mp4", "\uff0bWide plus.mp4",
            "=Equal.mp4",       "\uff1dWide equal.mp4", "\u20a9Won.mp4",  "\u00a7Section.mp4",
            "\u00b6Pilcrow.mp4", "\u2020Dagger.mp4", "\u203bNote.mp4", "\u20acEuro.mp4",
            "\u00d7Times.mp4", "\u2190Back.mp4",  "\u2192Next.mp4",  "\u221eInfinity.mp4",
            "\u2605Star.mp4",  "\u266aSong.mp4",  "\u2713Done.mp4",  "\u2728Sparkle.mp4",
            "01 Intro.mp4",     "2 Two.mp4",        "Apple.mp4",        "\u2122 Brand.mp4",
            "\uff3a\uff45\uff42\uff52\uff41 wide.mp4", "Zoo.mp4",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : expected)
            touch(dir.path(), name);
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
    }

    // A name led by a number written as one sign (a fraction, a superscript,
    // a circled or parenthesised number, a Roman numeral) comes after the
    // numbers and before the letters, as both Explorer and Finder list it:
    // "10 Ten", "¼ Quarter", "½ Time", "② Second", then "Apple". Before,
    // every such name came after "Zoo". Among themselves by value ("¼" "½"
    // "¹" "②" "⑩", then the Roman "Ⅱ" "Ⅲ"), as Windows lists them: this
    // list is Explorer's order (Windows' sort tables under Wine). Finder
    // (ICU) puts 9 of its 171 pairs the other way round: it reads "½" as
    // "1⁄2" (after "¹"), "⑩" as "1" "0" (before "②") and "Ⅱ" as the
    // letters "II" (after "Apple").
    void numberSignsSortAfterNumbersBeforeLetters()
    {
        const QStringList expected = {
            "10 Ten.mp4",   "\u00bc Quarter.mp4", "\u00bd Time.mp4", "\u00b9 First.mp4",
            "\u2461 Second.mp4", "\u2469 Tenth.mp4", "\u2161 Part.mp4", "\u2162 Part.mp4",
            "Apple.mp4",    "Movie 10.mkv", "Movie \u00bd.mkv", "Movie \u00b2.mkv",
            "Movie \u2161.mkv",  "Movie \u2162.mkv", "Movie A.mkv", "Movie II.mkv",
            "Movie III.mkv", "Show.mp4",    "Zoo.mp4",
        };
        QStringList shuffled = expected;
        for (int round = 0; round < 20; ++round) {
            std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, expected);
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : expected)
            touch(dir.path(), name);
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
    }

    // A series numbered with such signs plays in order: "Episode Ⅰ" to
    // "Episode Ⅻ" (Ⅸ ninth, not fifth, as reading it as the letters "IX"
    // would put it), "ⅰ" to "ⅻ", "Ⅰ" "Ⅴ" "Ⅹ" "Ⅼ" "Ⅽ" "Ⅾ" "Ⅿ" and the signs
    // for 1,000 to 100,000 ("ↀ" ... "ↈ"), "①" to "⑳", "¹" to "⁹" (by
    // code "²" and "³" came before "¹"). As Explorer lists them. Finder
    // (ICU) reads "Ⅸ" as the letters "IX", before "Ⅴ", and "⑩" as "1" "0",
    // before "②", and puts "ↀ" ... "ↈ" first.
    void seriesNumberedWithSignsPlayInOrder()
    {
        const QStringList series = {
            QStringLiteral("\u2160\u2161\u2162\u2163\u2164\u2165\u2166\u2167\u2168\u2169\u216a\u216b"),
            QStringLiteral("\u2170\u2171\u2172\u2173\u2174\u2175\u2176\u2177\u2178\u2179\u217a\u217b"),
            QStringLiteral("\u2160\u2164\u2169\u216c\u216d\u216e\u216f\u2180\u2181\u2182\u2187\u2188"),
            QStringLiteral("\u2460\u2461\u2462\u2463\u2464\u2465\u2466\u2467\u2468\u2469"
                           "\u246a\u246b\u246c\u246d\u246e\u246f\u2470\u2471\u2472\u2473"),
            QStringLiteral("\u00b9\u00b2\u00b3\u2074\u2075\u2076\u2077\u2078\u2079"),
        };
        for (const QString &signs : series) {
            for (const char *form : {"Episode %1.mkv", "%1 Part.mkv"}) {
                QStringList expected;
                for (const QChar c : signs)
                    expected.append(QString::fromLatin1(form).arg(c));
                QStringList shuffled = expected;
                for (int round = 0; round < 10; ++round) {
                    std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
                    std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
                    QCOMPARE(shuffled, expected);
                }
                QTemporaryDir dir;
                QVERIFY(dir.isValid());
                for (const QString &name : expected)
                    touch(dir.path(), name);
                QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
            }
        }
    }

    // Malayalam's fraction signs ("൘", 1/160) count for nothing, as in
    // Windows: "൘ Part" comes before "½ Part" and "Apple Part", as both
    // Explorer and Finder list it (it came after them before), and "൘x"
    // with "x".
    void malayalamFractionSignsCountForNothing()
    {
        for (const QChar c : QStringLiteral("\u0d58\u0d5b\u0d5e\u0d76\u0d78")) {
            const QString sign(c);
            QVERIFY(media::naturalLess(sign + " Part.mkv", "\u00bd Part.mkv"));
            QVERIFY(media::naturalLess(sign + " Part.mkv", "Apple Part.mkv"));
            QCOMPARE(media::naturalSortKey(sign + "x"), media::naturalSortKey("x"));
            QVERIFY(media::naturalLess(sign + "x", "xx"));
        }
    }

    // A sign that counts for nothing, or an accent, may stand anywhere in a
    // name, at its end too (a folder has no extension). Over every name of
    // up to three characters from a few that sort apart, together or not at
    // all, the order must stay one order: never a < b and b < a, never
    // a < b < c < a, and always the key's order (which std::sort and a
    // folder read rely on alike).
    void namesWithSkippedSignsSortOneWay()
    {
        const QString alphabet = QStringLiteral("xX൘൶a 1́");
        QStringList names;
        for (const QChar c1 : alphabet) {
            names << QString(c1);
            for (const QChar c2 : alphabet) {
                names << QString(c1) + c2;
                for (const QChar c3 : alphabet)
                    names << QString(c1) + c2 + c3;
            }
        }
        checkSortsOneWay(names);
        if (QTest::currentTestFailed())
            return;
        // The three names that went round in a circle, sorted from every
        // order they can come in.
        QStringList three = {"xx", "Xx൘", "X൘x"};
        std::sort(three.begin(), three.end());
        QStringList first;
        do {
            QStringList sorted = three;
            std::sort(sorted.begin(), sorted.end(), media::naturalLess);
            if (first.isEmpty())
                first = sorted;
            QCOMPARE(sorted, first);
        } while (std::next_permutation(three.begin(), three.end()));
    }

    // A leading zero is skipped whatever script the digits are written in,
    // not only a plain "0": "Ｅｐ ０１" (full-width), "Ep ٠١" (Arabic-Indic)
    // and "Ep ०१" (Devanagari) are episode 1, before "Ｅｐ ２", as in
    // Explorer and Finder. Before, "Ｅｐ ０１" counted as a two-digit number
    // and came after every one-digit episode. (Measured with Windows' sort
    // tables, CompareStringEx with SORT_DIGITSASNUMBERS under Wine 9.0, and
    // ICU 74 over the digits of 37 scripts: 92,039 pairs that both put one
    // way round went the other way; none now.)
    void leadingZerosOfEveryScriptAreSkipped()
    {
        const auto inDigits = [](char16_t zero, const QString &ascii) {
            QString out;
            for (const QChar d : ascii)
                out.append(QChar(char16_t(zero + d.digitValue())));
            return out;
        };
        QVERIFY(media::naturalLess(QStringLiteral("\uff25\uff50 \uff10\uff11"), QStringLiteral("\uff25\uff50 \uff12")));
        QVERIFY(media::naturalLess(QStringLiteral("\uff25\uff50 \uff10\uff11"), QStringLiteral("Ep 2")));
        QVERIFY(media::naturalLess(QStringLiteral("Ep \u0660\u0661"), QStringLiteral("Ep 2")));
        QVERIFY(media::naturalLess(QStringLiteral("Ep \u0966\u096f x"), QStringLiteral("Ep 10 x")));
        // The same number as "0", "00", "1", "01" in plain digits: the
        // same key (the text then breaks the tie).
        for (const char16_t zero : {u'\uff10', u'\u0660', u'\u06f0', u'\u0966', u'\u09e6', u'\u0e50'}) {
            for (const QString &n : {QStringLiteral("0"), QStringLiteral("00"), QStringLiteral("01"),
                                     QStringLiteral("010"), QStringLiteral("001")}) {
                const QString plain = QStringLiteral("Ep ") + n + QStringLiteral(" x");
                const QString other = QStringLiteral("Ep ") + inDigits(zero, n) + QStringLiteral(" x");
                QVERIFY2(media::naturalSortKey(other) == media::naturalSortKey(plain), qPrintable(other));
                QVERIFY2(media::naturalSortKey(other)
                             == media::naturalSortKey(QStringLiteral("Ep ") + QString::number(n.toInt()) + " x"),
                         qPrintable(other));
            }
        }
        // A whole series, each episode with two digits, mixed with a few
        // in plain digits, plays in order; a plain one comes first where
        // both stand for the same number.
        for (const char16_t zero : {u'\uff10', u'\u0660', u'\u06f0', u'\u0966', u'\u09e6', u'\u0e50'}) {
            const QString prefix = zero == u'\uff10' ? QStringLiteral("\uff25\uff50 ") : QStringLiteral("Ep ");
            QStringList expected;
            for (int k = 1; k <= 12; ++k) {
                const QString two = QStringLiteral("%1").arg(k, 2, 10, QLatin1Char('0'));
                if (k == 3 || k == 11)
                    expected.append(QStringLiteral("Ep %1.mkv").arg(k));
                if (k == 7)
                    expected.append(QStringLiteral("Ep 07.mkv"));
                expected.append(prefix + inDigits(zero, two) + QStringLiteral(".mkv"));
            }
            QStringList shuffled = expected;
            for (int round = 0; round < 10; ++round) {
                std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
                std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
                QCOMPARE(shuffled, expected);
            }
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            for (const QString &name : expected)
                touch(dir.path(), name);
            QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
        }
    }

    // The hyphen "‐" (U+2010, and its no-break twin "‑") and the figure
    // dash "‒" sort after the hyphen-minus "-" and before the en dash "–",
    // as in Explorer and Finder (as do the Armenian and Mongolian hyphens,
    // "֊" and "᠆", and, glued to a letter, the Canadian "᐀"); before,
    // they came after "—", with the other dashes. "―" stays after "—".
    void hyphensSortBeforeTheEnDash()
    {
        for (const char *form : {"A%1B", "%1x", "%1 Part", "Movie %1.mkv", "Ep 1 %1 Title.mkv"}) {
            const auto name = [form](QChar c) { return QString::fromLatin1(form).arg(c); };
            QStringList expected;
            for (const QChar c : QStringLiteral("-\u2010\u2011\u2012\u2013\u2014\u2015"))
                expected.append(name(c));
            QStringList shuffled = expected;
            for (int round = 0; round < 10; ++round) {
                std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
                std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
                QCOMPARE(shuffled, expected);
            }
            QVERIFY(media::naturalLess(name(u'-'), name(u'\u058a')));
            QVERIFY(media::naturalLess(name(u'\u058a'), name(u'\u2013')));
            QVERIFY(media::naturalLess(name(u'\u1806'), name(u'\u2013')));   // Mongolian
            if (QByteArray(form).startsWith("A") || QByteArray(form).startsWith("%1x"))   // Canadian, glued only
                QVERIFY(media::naturalLess(name(u'\u1400'), name(u'\u2013')));
        }
    }

    // Names made of the characters these change (zeros of other scripts,
    // the hyphen, the en dash, a space) still sort one way: the key gives
    // the order of the compare, both ways round, and no three go round in
    // a circle.
    void zerosAndHyphensSortOneWay()
    {
        const QString alphabet = QStringLiteral("0\uff10\u06601\uff11x \u2010\u2013");
        QStringList names;
        for (const QChar c1 : alphabet) {
            names << QString(c1);
            for (const QChar c2 : alphabet) {
                names << QString(c1) + c2;
                for (const QChar c3 : alphabet)
                    names << QString(c1) + c2 + c3;
            }
        }
        checkSortsOneWay(names);
    }

    // Each such sign followed by "x", in Explorer's order (Windows' sort
    // tables, CompareStringEx with SORT_DIGITSASNUMBERS, under Wine 9.0) and
    // Finder's (ICU 74, numeric, case ignored); "=" between ties. The
    // player keeps every pair on which the two agree (2,008 of them; 947
    // the other way round before). Where they don't, it keeps its order
    // against digits, symbols and letters, and among the signs goes by
    // value, as Explorer does.
    void numberSignsKeepWhatExplorerAndFinderAgreeOn()
    {
        const QString explorer = QStringLiteral(
            "(|.|_|0|1|9|10|100|\u2080|\u2070=\u24ea|\u2189|\u3007|\u215b|\u00bc|\u2153|"
            "\u00bd|\u2cfd|\u0f2a|\u2154|\u00be|\u2780|\u2081=\u2776|\u00b9=\u2460|\u1369|"
            "\u2474|\u2488|\u2082|\u00b2=\u2461|\u2475|\u2489|\u00b3|\u2074|\u2185|\u2468|"
            "\u277f|\u2469|\u1372|\u247d|\u2491|\u24eb|\u246a|\u2473|\u3251|\u09f4|\u215f|"
            "\u2160|\u2161=\u2171|\u2162|\u2163|\u216b=\u217b|\u216c|\u2180|a|b|\u00e9|iii|ii|"
            "iv|i|v|xii|x|z|\u16ee|\u3280");
        const QString finder = QStringLiteral(
            "_|.|\u2474|\u247d|\u2475|(|0|1|9|10|100|\u09f4|\u1372|\u2180|\u2cfd|\u2189|"
            "\u2070=\u2080=\u24ea=\u3007|\u2488|\u00bd|\u2153|\u00bc|\u215b|\u215f|\u2491|"
            "\u2469=\u277f|\u246a=\u24eb|\u00b9=\u2081=\u2460=\u2776=\u2780=\u1369=\u0f2a|"
            "\u2489|\u2154|\u2473|\u3251|\u00b2=\u2082=\u2461|\u00be|\u00b3|\u2074|\u2185|"
            "\u2468|a|b|\u00e9|\u2162=iii|\u2161=\u2171=ii|\u2163=iv|\u2160=i|\u216c|v|"
            "\u216b=\u217b=xii|x|z|\u16ee|\u3280");
        const auto rankIn = [](const QString &order) {
            QHash<QString, int> rank;
            const QStringList groups = order.split(u'|');
            for (int k = 0; k < groups.size(); ++k) {
                for (const QString &item : groups.at(k).split(u'='))
                    rank.insert(item + "x", k);
            }
            return rank;
        };
        const QHash<QString, int> inExplorer = rankIn(explorer);
        const QHash<QString, int> inFinder = rankIn(finder);
        QCOMPARE(inExplorer.size(), 71);
        QCOMPARE(QSet<QString>(inExplorer.keyBegin(), inExplorer.keyEnd()),
                 QSet<QString>(inFinder.keyBegin(), inFinder.keyEnd()));
        int agreed = 0;
        QStringList wrong;
        for (auto a = inExplorer.cbegin(); a != inExplorer.cend(); ++a) {
            for (auto b = inExplorer.cbegin(); b != inExplorer.cend(); ++b) {
                if (a.value() >= b.value() || inFinder.value(a.key()) >= inFinder.value(b.key()))
                    continue;   // only pairs that both put a first
                ++agreed;
                if (!media::naturalLess(a.key(), b.key()))
                    wrong.append(a.key() + " " + b.key());
                const int k = media::naturalSortKey(a.key()).compare(media::naturalSortKey(b.key()));
                if (k >= 0)
                    wrong.append("key: " + a.key() + " " + b.key());
            }
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(QStringLiteral("%1 pairs: %2").arg(wrong.size()).arg(wrong.mid(0, 40).join(u", "))));
        QCOMPARE(agreed, 2008);
        // Every number sign of the BMP that the player ranks among them
        // comes after "100" and before "a", whatever follows it.
        int signs = 0;
        for (char32_t u = 0x80; u < 0x10000; ++u) {
            const QChar c{char16_t(u)};
            if (c.category() != QChar::Number_Other && c.category() != QChar::Number_Letter)
                continue;
            const QString name = QString(c) + "x";
            const std::u32string key = media::naturalSortKey(name);
            if (key > media::naturalSortKey("100x") && key < media::naturalSortKey("a"))
                ++signs;
        }
        QVERIFY2(signs > 290, qPrintable(QString::number(signs)));   // 305
    }

    // Korean names (Hangul) before Chinese and Japanese ones (Han), as
    // Explorer and Finder list them: Windows' sort tables and ICU's put
    // the Chinese characters after every other letter, Hangul's too. The
    // player went by the characters' codes before, and so put "기생충"
    // after "三体". Each list holds only pairs on which both agree
    // (measured with CompareStringEx under Wine and with ICU 74):
    // kana and Hangul aren't in one list, since Windows puts kana first and
    // ICU Hangul; nor are two blocks of Chinese characters (Windows puts
    // the main block first, ICU sorts them together).
    void koreanNamesComeBeforeChineseAndJapanese()
    {
        const QList<QStringList> lists = {
            {
                "(Group) \uae30\uc0dd\ucda9 - 02.mkv", "(Group) \u4e09\u4f53 - 01.mkv",
                "[Group] \uae30\uc0dd\ucda9 - 02.mkv", "\uff3bGroup\uff3d \uae30\uc0dd\ucda9 - 10.mkv",
                "\uff3bGroup\uff3d \u4e09\u4f53 - 01.mkv", "Apple.mkv",
                "Show \uae30\uc0dd\ucda9.mkv", "Show \u4e09\u4f53.mkv", "Show \u7b2c1\u8a71.mkv",
                "Zebra.mkv", "\u0395\u03bb\u03bb\u03ac\u03b4\u03b1.mkv",
                "\u042f\u0431\u043b\u043e\u043a\u043e.mkv", "\u05e9\u05dc\u05d5\u05dd.mkv",
                "\u0633\u0644\u0627\u0645.mkv", "\u0e20\u0e32\u0e1e\u0e22\u0e19\u0e15\u0e23\u0e4c.mkv",
                "\ua997\ua9ae.mkv", "\uae30\uc0dd\ucda9 2.mkv", "\uae30\uc0dd\ucda9 10.mkv",
                "\uc0ac\ub791\uc758 \ubd88\uc2dc\ucc29.mkv", "\uc624\uc9d5\uc5b4 \uac8c\uc784.mkv",
                "\u4e09\u4f53.mkv", "\u6d41\u6d6a\u5730\u7403.mkv",
                "\u9032\u6483\u306e\u5de8\u4eba.mkv", "\u9b3c\u6ec5\u306e\u5203.mkv",
            },
            {
                "Zebra.mkv", "\u30a2\u30cb\u30e1.mkv", "\u30bf\u30a4\u30c8\u30eb.mkv",
                "\u4e09\u4f53.mkv", "\u9b3c\u6ec5\u306e\u5203.mkv",
            },
            // Each block of Chinese characters, after Hangul or after a
            // letter of Arabic's presentation forms (U+FB50), whose code is
            // above most of them: Extension A, Extension B (outside the
            // BMP), the compatibility block, Extension G (plane 3).
            {"\ua997\ua9ae.mkv", "\uae30\uc0dd\ucda9.mkv", "\u3400\u3401.mkv"},
            {"\ua997\ua9ae.mkv", "\uae30\uc0dd\ucda9.mkv", "\U00020000\U00020001.mkv"},
            {"\ufb50.mkv", "\U00020000\U00020001.mkv"},
            {"\ufb50.mkv", "\ufa0e.mkv"},
            {"\ufb50.mkv", "\U00030000\U00030001.mkv"},
            // A letter outside the BMP (Gothic) before them too.
            {"\U00010330.mkv", "\u4e09\u4f53.mkv"},
        };
        for (const QStringList &expected : lists) {
            QStringList shuffled = expected;
            for (int round = 0; round < 20; ++round) {
                std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
                std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
                QCOMPARE(shuffled, expected);
            }
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            for (const QString &name : expected)
                touch(dir.path(), name);
            QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
        }
    }

    void kanaNamesSortAsOneSetOfSounds()
    {
        // Explorer and Finder sort hiragana and katakana as one set of
        // sounds, with small and half-width kana among them, and a voiced
        // kana with its plain one: "アニメ" (a-ni-me) before "ひらがな"
        // (hi-ra-ga-na). In each list every pair is in the order that both
        // Windows' sort tables (CompareStringEx, under Wine) and ICU's
        // give it.
        const QList<QStringList> lists = {
            {
                "Zebra.mkv", "\u30a2\u30cb\u30e1 01.mkv", "\u30a2\u30cb\u30e1 2.mkv",
                "\u3042\u306b\u3081 10.mkv", "\uff71\uff86\uff92 11.mkv",
                "\u304a\u304a\u304b\u307f\u3053\u3069\u3082\u306e\u96e8\u3068\u96ea.mkv",
                "\u30ab\u30a6\u30dc\u30fc\u30a4\u30d3\u30d0\u30c3\u30d7 01.mkv",
                "\u30ab\u30c3\u30b3\u30a6.mkv", "\u304c\u3063\u3053\u3046.mkv",
                "\u304c\u3063\u3053\u3046\u3050\u3089\u3057\uff01 01.mkv",
                "\u304d\u3084\u3059\u3081.mkv", "\u30ad\u30e3\u30f3\u30d7.mkv",
                "\u3051\u3044\u304a\u3093\uff01 01.mkv",
                "\u30b2\u30b2\u30b2\u306e\u9b3c\u592a\u90ce 01.mkv",
                "\u3059\u305a\u3081\u306e\u6238\u7de0\u307e\u308a.mkv",
                "\u30b9\u30e9\u30e0\u30c0\u30f3\u30af 01.mkv",
                "\u30c1\u30e7\u30b3\u30ec\u30fc\u30c8.mkv", "\u3061\u3087\u3063\u3068.mkv",
                "\u3068\u306a\u308a\u306e\u30c8\u30c8\u30ed.mkv",
                "\u30c9\u30e9\u30b4\u30f3\u30dc\u30fc\u30eb 001.mkv",
                "\u30cf\u30a6\u30eb\u306e\u52d5\u304f\u57ce.mkv", "\u30cf\u30cf.mkv",
                "\u3070\u3070.mkv", "\u30d1\u30d1.mkv", "\u30d1\u30d7\u30ea\u30ab.mkv",
                "\u3070\u3089\u304b\u3082\u3093 01.mkv", "\u3072\u3089\u304c\u306a.mkv",
                "\u30dd\u30b1\u30c3\u30c8\u30e2\u30f3\u30b9\u30bf\u30fc 01.mkv",
                "\u307b\u3057\u306e\u3053\u3048.mkv", "\u30e9\u30fc\u30e1\u30f3.mkv",
                "\u3089\u304d\u2606\u3059\u305f 01.mkv", "\u30e9\u30e1.mkv",
                "\u30ef\u30f3\u30d4\u30fc\u30b9 01.mkv", "\u4e09\u4f53.mkv",
            },
            // Half-width kana and their voiced marks ("\uff84\uff9e" is "\u30c9").
            {"\u3068\u3089\u3053\u3093.mkv", "\uff84\uff9e\uff97\uff7a\uff9e\uff9d.mkv",
             "\u30c9\u30e9\u30b4\u30f3\u30dc\u30fc\u30eb 001.mkv"},
            // An iteration mark before every kana; the digraphs "\u30ff"
            // and "\u309f" as "\u30b3\u30c8" and "\u3088\u308a"; small kana
            // of the extensions block and "\u3096" with their full-size kana.
            {"\u3053\u309d\u308d.mkv", "\u3053\u3055\u3081.mkv"},
            {"\u30b3\u30fd\u30ed.mkv", "\u30b3\u30b5\u30e1.mkv"},
            {"\u30ff.mkv", "\u30b9\u30e9\u30e0\u30c0\u30f3\u30af 01.mkv"},
            {"\u309f.mkv", "\u3089\u304d\u2606\u3059\u305f 01.mkv"},
            {"\u31f0.mkv", "\u30b1.mkv"},
            {"\u3096.mkv", "\u30b3.mkv"},
            // Where names differ only in their kana's marks, a voiced kana
            // comes before a semi-voiced one, whatever their kind, the
            // first kana that differs deciding ("\u30ab\u30c3\u30b3\u30a6"
            // before "\u304c\u3063\u3053\u3046" above).
            {"\u30dc\u30af.mkv", "\u307d\u304f.mkv"},
            {"\uff76\uff76\uff9e.mkv", "\u304c\u304b.mkv"},
            // Kana that differ only in kind ("\u30ab" and "\u304b") leave it to a later
            // kana's voicing: "\u30ab\u304b" before "\u304b\u304c".
            {"\u30ab\u304b.mkv", "\u304b\u304c.mkv"},
            // A voicing mark after no kana makes a name more voiced.
            {"\uff68 Part.mkv", "\u3099\u30a4 Part.mkv"},
            {"\uff21.mkv", "a\uff9e.mkv"},
        };
        for (const QStringList &expected : lists) {
            QStringList shuffled = expected;
            for (int round = 0; round < 20; ++round) {
                std::shuffle(shuffled.begin(), shuffled.end(), *QRandomGenerator::global());
                std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
                QCOMPARE(shuffled, expected);
            }
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            for (const QString &name : expected)
                touch(dir.path(), name);
            QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), expected);
        }
    }

    // --- what counts as media -----------------------------------------------

    void mediaExtensions()
    {
        for (const char *name : {"a.mp4", "b.MKV", "c.webm", "d.avi", "e.mov", "f.mp3", "g.flac",
                                 "h.opus", "i.m4a", "j.ts", "k.wmv", "l.ogg", "m.wav", "dir/n.m2ts"})
            QVERIFY2(media::hasMediaExtension(name), name);
        for (const char *name : {"a.txt", "b.jpg", "c.srt", "noext", ".mp4", "._clip.mp4", "d.mp4.part"})
            QVERIFY2(!media::hasMediaExtension(name), name);
    }

    void dialogPatternsAreTheFolderReadersList()
    {
        const QStringList patterns = media::mediaNamePatterns();
        QVERIFY(patterns.size() > 50);
        for (const char *p : {"*.mp4", "*.mkv", "*.avi", "*.mov", "*.webm", "*.mp3", "*.flac", "*.m4a"})
            QVERIFY2(patterns.contains(QLatin1String(p)), p);
        const QStringList lists = {"*.m3u", "*.m3u8", "*.pls", "*.cue"};   // opened, not read from folders
        for (const QString &p : patterns) {
            QVERIFY2(p.startsWith("*.") && p == p.toLower(), qPrintable(p));
            // (a name of three digits: of VDR's type name, only a
            // recording's pieces, 001.vdr to 255.vdr, are media)
            QVERIFY2(media::hasMediaExtension("001" + p.mid(1)) != lists.contains(p), qPrintable(p));
        }
    }

    void knownNonMedia()
    {
        for (const char *name : {"a.txt", "b.JPG", "c.srt", "d.nfo", "e.zip", "f.exe", "._clip.mp4", ".DS_Store"})
            QVERIFY2(media::isKnownNonMedia(name), name);
        for (const char *name : {"a.mp4", "b.xyz", "noext"})
            QVERIFY2(!media::isKnownNonMedia(name), name);
    }

    void namedNotMediaIsWhatTheWindowTellsOf()
    {
        // What the window says it left out of a drop: files that can't play
        // by their names, as dropped (a path or a file URL).
        const QStringList dropped{"/m/clip.mp4", "/m/photo.jpg", QUrl::fromLocalFile("/m/notes.txt").toString(),
                                  "/m/song.flac", "/m/Old.zip"};
        QCOMPARE(media::namedNotMedia(dropped), QStringList({"photo.jpg", "notes.txt", "Old.zip"}));
        // Not dot names: macOS leaves ".DS_Store" and "._name" shadows
        // beside what is dragged, unseen, and a hidden folder is named so
        // too. Telling of them would name files the person never saw.
        QCOMPARE(media::namedNotMedia({"/m/.DS_Store", "/m/._clip.mp4", "/m/.hidden.txt", "/m/clip.mp4"}),
                 QStringList());
        QCOMPARE(media::namedNotMedia({"/m/.DS_Store", "/m/a.txt"}), QStringList({"a.txt"}));
        // Not a stream, whatever its name ends with.
        QCOMPARE(media::namedNotMedia({"https://example.com/notes.txt"}), QStringList());
        // Not what is a folder on the disk ("Trip.bak" is read as one): the
        // reading thread passes its look; the window's passes none.
        const auto isFolder = [](const QString &path) { return path == QLatin1String("/m/Old.zip"); };
        QCOMPARE(media::namedNotMedia(dropped, isFolder), QStringList({"photo.jpg", "notes.txt"}));
    }

    void rarerFilesPeopleKeep()
    {
        // Camcorder and recorder files under names of their own, voice
        // recorders' files, Musepack's older names: each played in the real
        // app on Linux (format check of rarer files), so a folder of them
        // must not leave them out.
        for (const char *name : {"MOV001.TOD", "VR_MOVIE.VRO", "rec.m2p", "rec.trp", "Voice 001.3ga",
                                 "memo.gsm", "song.mpp", "song.mp+"})
            QVERIFY2(media::hasMediaExtension(name), name);
        // Security cameras, dashcams, TV recorders and broadcast servers:
        // videos, so one of them opened brings the others in its folder.
        // 360-degree cameras' clips (Insta360's .insv, GoPro MAX's .360):
        // videos too.
        for (const char *name : {"ch01_20261212100000.DAV", "cam1.264", "cam1.265", "Recording.TP", "news.gxf",
                                 "VID_20261212_100000_00_001.insv", "GS010042.360",
                                 // more names of the containers the app plays
                                 // (format check, 15 December 2026)
                                 "Capture 01.dif", "movie.XVID", "talk.gvi", "lecture.ismv", "clip.wm",
                                 "Trailer.moov", "MOV00001.MQV", "phone.k3g", "phone.skm", "Show.ogx",
                                 // archives', recorders', Blu-ray 3D's and old
                                 // games' video (format check, 16 December 2026)
                                 "Reel 1.mj2", "001.vdr", "00001.ssif", "INTRO.FLI", "anim.flc",
                                 "Logo.flic",
                                 // planetary cameras', MythTV's and raw H.264
                                 // under its codec's name (16 December 2026)
                                 "Jupiter_2026-12-16.ser", "1051_20261216.nuv", "cam.avc",
                                 // games' cut scenes (Smacker, GameCube's THP,
                                 // Sega's FILM), Topfield's and other
                                 // recorders' .rec, raw H.266 (16 December 2026)
                                 "INTRO.SMK", "attract.thp", "LOGO.CPK", "Recording.rec", "clip.266",
                                 "clip.vvc", "clip.h266",
                                 // games' Sofdec2 film scenes, recorders' and IP
                                 // cameras' LVF, Amiga CDXL, Playdate video, raw
                                 // H.261 and H.263 (16 December 2026)
                                 "OPENING.USM", "cam1.lvf", "INTRO.CDXL", "video.pdv",
                                 "call.h261", "call.H263",
                                 // TiVo's recordings (whole, and copied off in
                                 // parts), Adobe's filmstrips, raw H.264 under
                                 // its draft's name (17 December 2026)
                                 "Show.ty", "Show.ty+", "render.FLM", "jm.h26l",
                                 // cheap MP4 players' films, DVB cards' recordings
                                 // (17 December 2026)
                                 "clip.MTV", "Tatort.pva",
                                 // HD DVD and WebM under mkvmerge's names,
                                 // Annodex; cheap players' SMV (18 December
                                 // 2026)
                                 "FEATURE_1.EVOB", "clip.webmv", "talk.anx", "MOVIE01.SMV",
                                 // karaoke discs' CD+G pictures, played with the
                                 // song beside them (18 December 2026)
                                 "Track 01.cdg", "SC8101-02.CDG"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        // Android's wideband voice recordings, field recorders' Broadcast
        // Wave, game music: sound alone.
        for (const char *name : {"Voice 002.awb", "Take 3.BWF", "bgm01.adx", "track01.ast",
                                 // older and rarer names (15 December 2026)
                                 "track.m1a", "track.m2a", "song.mpga", "Take 4.wave", "Take 5.RF64",
                                 "radio.latm", "radio.loas", "film.a52", "song.f4a", "book.f4b", "talk.isma",
                                 "tune.mptm", "tune.stm", "tune.669", "tune.mtm",
                                 // ringtones, sound tools', speech corpora's,
                                 // Sony's and more trackers' (16 December 2026)
                                 "ring.MMF", "take.sox", "piece.ircam", "call.g722", "SA1.SPH", "drum.avr",
                                 "track.oma", "track.AA3", "tune.nst", "tune.wow", "tune.stk", "tune.m15",
                                 "Mech8.umx", "tune.okt", "tune.ult", "tune.far", "tune.ptm",
                                 // game music and sound, dictation, samplers,
                                 // OpenMG and more trackers' (16 December 2026)
                                 "STRM_BGM_TITLE.brstm", "Field.bfstm", "BGM_MAP.BCSTM", "se_00.VAG",
                                 "voice.ss2", "BGM01.MSF", "music.xwm", "music.xwma", "SPEECH.AUD",
                                 "DS700001.DSS", "kick.sds", "song.omg", "tune.digi", "tune.dbm", "tune.gdm",
                                 // more trackers', DSD, game, voice and
                                 // Bluetooth sound (16 December 2026)
                                 "song.pt36", "tune.st26", "tune.ICE", "JAZZ.DSM", "tune.imf", "Track01.wsd",
                                 "music.dfpwm", "! Startup.rso", "capture.sbc", "call.msbc", "call.722",
                                 "piece.sf", "SA1.NIST", "message.pvf", "SKIN_TITLE.RSD", "theme.qoa",
                                 // PlayStation 2's, ATRAC3, DTS-HD and more
                                 // trackers' (16 December 2026)
                                 "BGM01.ADS", "track.at3", "film.dtsma", "SONG01.MED", "tune.psm",
                                 "CASTLE1.J2B", "tune.dmf", "tune.mt2", "tune.mdl", "tune.ams", "tune.sfx",
                                 "tune.stp", "tune.dtm", "tune.plm",
                                 // dictaphones' ACT, raw AAC as Windows names
                                 // it, more trackers' (16 December 2026)
                                 "VOICE001.ACT", "song.adt", "tune.rtm", "ZONE66.AMF", "tune.fc", "tune.fc13",
                                 "tune.fc14", "tune.smod", "tune.symmod",
                                 // more game sound (PS2, PS3, Vita, 3DS,
                                 // Switch, rippers' GENH), raw G.729, aptX
                                 // (16 December 2026)
                                 "BGM_TITLE.SVAG", "BGM01.VPK", "voice.xvag", "BGM01.SVS", "rip.genh",
                                 "music.musx", "BGM_MAP.mca", "call.g729", "capture.aptx",
                                 "capture.aptxhd",
                                 // more game sound, D-Cinema sound, samplers'
                                 // dumps, four more trackers' (17 December 2026)
                                 "music.tun", "voice.way", "reel1.302", "reel1.daud", "kick.sdx",
                                 "tune.sfx2", "tune.stx", "tune.unic", "tune.gmc",
                                 // Amiga sound, BW64, Psion's voice notes, MIDI
                                 // as .smf (17 December 2026)
                                 "kick.8svx", "kick.SVX", "kick.iff", "kick.16sv", "master.bw64", "memo.wve",
                                 "song.smf",
                                 // Dolby, DTS and WebM sound under mkvmerge's
                                 // names (18 December 2026)
                                 "film.eb3", "film.truehd", "film.TRUE-HD", "film.dts-hd", "song.webma"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }
        // A WavPack correction file goes with the .wv beside it, never alone.
        QVERIFY(media::isKnownNonMedia("song.wvc"));
        QVERIFY(!media::hasMediaExtension("song.wvc"));
    }

    // --- files whose names don't say what they are ---------------------------

    // What a video or song starts with, whatever it is named: each sample
    // of tests/data that plays, and files that look like media at a glance
    // but are not (a HEIC photo is built as an MP4 is; a WebP picture as a
    // WAV is).
    void contentTellsMediaFromOtherFiles()
    {
        const auto head = [](const QString &name) {
            QFile file(QStringLiteral(VP_TEST_DATA_DIR "/") + name);
            return file.open(QIODevice::ReadOnly) ? file.read(media::kSniffBytes) : QByteArray();
        };
        for (const char *name : {"clip_160x90.mp4", "color_640x360.mkv", "color_640x360.webm", "tone.mp3",
                                 "vbr_noxing.mp3", "tone.flac", "tone.m4a", "tone.opus", "seek_gop10s.ts",
                                 "raw_160x90.h264", "noindex.avi", "prores_1s.mov", "hevc10_160x90.mkv",
                                 "rv10_ac3_piped.rm"}) {
            const QByteArray bytes = head(QLatin1String(name));
            QVERIFY2(bytes.size() >= 12, name);
            QVERIFY2(media::looksLikeMediaHead(bytes), name);
        }
        // An MP3 with no tag before its frames, cut where a tag would be.
        const QByteArray mp3 = head(QStringLiteral("tone.mp3"));
        QVERIFY(media::looksLikeMediaHead(mp3.mid(45)));
        // AAC frames with no container (ADTS), three of 20 bytes.
        const QByteArray adts = QByteArray::fromHex("fff15080029ffc") + QByteArray(13, '\0');
        QVERIFY(media::looksLikeMediaHead(adts + adts + adts));
        QVERIFY(!media::looksLikeMediaHead(adts + QByteArray(40, 'x')));   // one frame, then other bytes
        // Two big frames, the third starting too near the end of what is
        // read for its header: two whole frames are enough.
        const QByteArray big = QByteArray::fromHex("fff15080ffdffc") + QByteArray(2046 - 7, '\0');
        QVERIFY(media::looksLikeMediaHead((big + big + big).left(media::kSniffBytes)));
        QVERIFY(!media::looksLikeMediaHead(mp3.mid(45, 4) + QByteArray(800, 'x')));

        const auto box = [](const char *type, const QByteArray &body) {
            QByteArray out(4, '\0');
            const quint32 size = quint32(body.size() + 8);
            out[0] = char(size >> 24);
            out[1] = char(size >> 16);
            out[2] = char(size >> 8);
            out[3] = char(size);
            return out + type + body;
        };
        QVERIFY(media::looksLikeMediaHead(box("ftyp", "M4V \0\0\0\0isom") + box("free", {})));
        QVERIFY(media::looksLikeMediaHead(box("ftyp", "qt  \0\0\0\0qt  ") + box("free", {})));
        QVERIFY(media::looksLikeMediaHead(box("wide", {}) + box("mdat", QByteArray(40, '\0'))));   // QuickTime before ftyp
        // A Video CD track as copied from the disc (MPEGAV/AVSEQ01.DAT): RIFF
        // "CDXA", raw 2352-byte sectors (the format check's vcd_dat_pal).
        QVERIFY(media::looksLikeMediaHead(QByteArray("RIFF\x5c\xf9\x02\0CDXAfmt \x10\0\0\0", 20) + QByteArray(40, '\0')));
        const QList<QByteArray> notMedia = {
            box("ftyp", QByteArray("heic\0\0\0\0mif1heic", 16)),   // an iPhone photo
            box("ftyp", QByteArray("avif\0\0\0\0avifmif1", 16)),
            box("ftyp", QByteArray("mif1\0\0\0\0mif1heic", 16)),
            QByteArray("RIFF\x10\0\0\0WEBPVP8 ", 16) + QByteArray(40, '\0'),
            QByteArray::fromHex("ffd8ffe000104a46494600010100000100010000"),          // JPEG
            QByteArray::fromHex("89504e470d0a1a0a0000000d4948445200000010"),          // PNG
            QByteArray("GIF89a\x10\0\x10\0\0\0\0\0", 14),
            QByteArray("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n1 0 obj"),
            QByteArray("PK\x03\x04\x14\0\0\0\x08\0\0\0\0\0", 14),                     // ZIP, DOCX
            QByteArray("\0\0\0\x01" "Bud1\0\0\x10\0\0\0\x08\0", 16),                   // .DS_Store
            QByteArray("MThd\0\0\0\x06\0\x01\0\x02\0\x60", 14),                       // MIDI: by its name
            QByteArray("This is not a video file.\n"),
            // Text that starts as a format does: a file's first 64 bytes
            // all text are none.
            QByteArray("caffeine intake, week by week: Monday 2 cups\n"),
            QByteArray("MAC address list for the office network, 2026\n"),
            QByteArray("Get free tickets to the show at the town hall\n"),
            QByteArray("The wide road to the coast, by car and by train\n"),
            QByteArray("DSD files: a note on what plays them on a Mac\n"),
            QByteArray("ID3 tags explained: a text about MP3 files\n"),
            QByteArray("RIFF....AVI"),   // 11 bytes: too short to be anything
            QByteArray(),
        };
        for (const QByteArray &bytes : notMedia)
            QVERIFY2(!media::looksLikeMediaHead(bytes), bytes.left(12).toHex().constData());
        QVERIFY(!media::looksLikeMediaHead(head(QStringLiteral("not_media.txt"))));
        QVERIFY(!media::looksLikeMediaHead(head(QStringLiteral("jpeg_64x36.mjpeg"))));   // pictures one after another
        QVERIFY(!media::looksLikeMedia(QStringLiteral(VP_TEST_DATA_DIR "/no such file")));
    }

    // A folder as people keep them: a video saved with no extension, one
    // named "Show.S01E02" (the app knows no ".S01E02"), a Video CD's
    // AVSEQ01.DAT, a video saved as .txt, a song with no extension. Each
    // plays, in the folder's order. Its real text files, a photo, and dot
    // files are left out, even one that holds a video's bytes: a photo's or
    // a dot file's name is what it is, and those are never read.
    void folderPlaysFilesNamedOtherwise()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto copy = [&](const char *from, const char *to) {
            return QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(from), dir.filePath(QLatin1String(to)));
        };
        QVERIFY(copy("clip_160x90.mp4", "a.mp4"));
        QVERIFY(copy("seek_gop10s.ts", "AVSEQ01.DAT"));
        QVERIFY(copy("clip_160x90.mp4", "clip"));
        QVERIFY(copy("clip_160x90.mp4", "Show.S01E02"));
        QVERIFY(copy("tone.mp3", "song"));
        QVERIFY(copy("clip_160x90.mp4", "video.txt"));
        QVERIFY(copy("not_media.txt", "notes.txt"));
        QVERIFY(copy("not_media.txt", "readme"));
        QVERIFY(copy("not_media.txt", "Notes.v2"));
        QVERIFY(copy("clip_160x90.mp4", "cover.jpg"));
        QVERIFY(copy("clip_160x90.mp4", ".DS_Store"));
        QVERIFY(copy("clip_160x90.mp4", "._clip"));
        QVERIFY(copy("clip_160x90.mp4", "album.m3u"));   // a playlist: a folder scan reads none
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("Season.1")));   // a folder with a dot in its name
        QVERIFY(copy("clip_160x90.mp4", "Season.1/Episode.1"));
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})),
                 QStringList({"a.mp4", "AVSEQ01.DAT", "clip", "Show.S01E02", "song", "video.txt", "Season.1/Episode.1"}));
        // So too read in the background, as a dropped folder is.
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        QCOMPARE(relative(dir.path(), scanned),
                 QStringList({"a.mp4", "AVSEQ01.DAT", "clip", "Show.S01E02", "song", "video.txt", "Season.1/Episode.1"}));
    }

    // Type names of media that other programs use too: a folder holds a
    // DV clip (.dif) and a spreadsheet saved as DIF, Scream Tracker music
    // (.stm) and a web page with server-side includes, a Korean phone's 3GP
    // (.skm) and a SketchUp material (a ZIP), a TV recording (.ts) and a
    // TypeScript source, tracker music (.mod) and Go's go.mod, Musepack
    // (.mpp) and a Microsoft Project plan, PS3 game sound (.msf) and
    // Thunderbird's mail folder summaries, an astronomy camera's video
    // (.ser) and a Java program's saved objects. Only the media play: the
    // others' first bytes are text, a ZIP, an Office file or Java's
    // serialization. Picked by hand, such a
    // file is still tried; a big one (but a .msf: Thunderbird's summary of
    // a big mail folder passes 16 MB), an empty one or one only in the
    // cloud is taken at its name, unread.
    void sharedTypeNamesAreLookedInside()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto copy = [&](const char *from, const char *to) {
            return QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(from), dir.filePath(QLatin1String(to)));
        };
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        // The reviewer's folder: a film, a spreadsheet and a web page.
        QVERIFY(copy("noindex.avi", "a_movie.xvid"));
        QVERIFY(write("budget.dif", "TABLE\r\n0,1\r\n\"EXCEL\"\r\nVECTORS\r\n0,3\r\n\"\"\r\nTUPLES\r\n0,2\r\n\"\"\r\n"
                                    "DATA\r\n0,0\r\n\"\"\r\n-1,0\r\nBOT\r\n1,0\r\n\"Rent\"\r\n0,1200\r\nV\r\n"));
        QVERIFY(write("page.stm", "<!DOCTYPE html>\n<html><head><title>Home</title></head>\n<body>\n"
                                  "<!--#include virtual=\"/header.html\" -->\n<p>Welcome</p>\n</body></html>\n"));
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), QStringList({"a_movie.xvid"}));

        // Media under each shared name, beside another program's file of it.
        QVERIFY(copy("dv_1frame.dif", "Capture 01.dif"));
        QVERIFY(copy("clip_160x90.mp4", "phone.skm"));   // an MP4 brand, as a 3GP is
        QVERIFY(write("Brick.skm", QByteArray::fromHex(
            "504b030414000000000097528f5d68b8efb413000000130000000c000000646f63756d656e742e786d6c3c6d6174657269616c"
            "446f63756d656e742f3e504b0102140314000000000097528f5d68b8efb413000000130000000c0000000000000000000000"
            "800100000000646f63756d656e742e786d6c504b050600000000010001003a0000003d0000000000")));
        QVERIFY(write("tune.stm", QByteArray("Song", 4) + QByteArray(16, '\0') + "!Scream!\x1a\x02\x02\x00"
                                      + QByteArray(1024, '\0')));
        // The same page in UTF-16, as Windows' Notepad saves "Unicode".
        QByteArray utf16("\xff\xfe", 2);
        for (const char c : QByteArray("<html><body><!--#include file=\"menu.inc\" --></body></html>\r\n")) {
            utf16 += c;
            utf16 += '\0';
        }
        QVERIFY(write("menu.stm", utf16));
        QVERIFY(copy("seek_gop10s.ts", "News 2026-12-14.ts"));
        QVERIFY(write("player.ts", "import { Player } from './player';\n\nexport function play(p: Player): void {\n  p.start();\n}\n"));
        QVERIFY(copy("tune.mod", "tune.mod"));
        // Go's go.mod, longer than the look inside: text all through it.
        QByteArray goMod("module example.com/player\n\ngo 1.22\n\nrequire (\n");
        for (int i = 0; goMod.size() < 2000; ++i)
            goMod += "\tgithub.com/example/module" + QByteArray::number(i) + " v1.0." + QByteArray::number(i) + "\n";
        QVERIFY(write("go.mod", goMod + ")\n"));
        // A tracker song whose first 64 bytes are text, as a title and an
        // instrument's name can make them: still a song.
        QVERIFY(write("Summer Evening.mod", trackerSongWithTextStart()));
        QVERIFY(write("song.mpp", QByteArray("MP+\x07", 4) + QByteArray(1020, '\x40')));   // Musepack SV7
        QVERIFY(write("Plan.mpp", QByteArray::fromHex("d0cf11e0a1b11ae1") + QByteArray(504, '\0')));
        // A PS3 game's sound (MSFC: MP3 inside), and the summary
        // Thunderbird keeps beside each mail folder (Mork, text).
        QVERIFY(write("BGM01.msf", QByteArray::fromHex("4d5346430000000700000002000010000000ac44ffffffff")
                                       + QByteArray(40, '\0') + QByteArray::fromHex("fffb9064") + QByteArray(1020, '\x55')));
        QVERIFY(write("Inbox.msf", "// <!-- <mdb:mork:z v=\"1.4\"/> -->\n< <(a=c)> // (f=iso-8859-1)\n"
                                   "  (B8=ns:msg:db:row:scope:dbfolderinfo:all)(80=ns:msg:db:row:scope:msgs:all)\n"
                                   "  (81=subject)(82=sender)(83=message-id)(84=references)(85=recipients)\n"
                                   "  (86=date)(87=size)(88=flags)(89=priority)(8A=label)>\n"
                                   "<(80=Re: the holiday photos)(81=friend@example.com)>\n"));
        // An astronomy camera's video (SER: an 8-bit RGB frame), and a Java
        // program's saved objects under the same name.
        QVERIFY(write("Jupiter.ser", QByteArray("LUCAM-RECORDER")
                                         + QByteArray::fromHex("0000000064000000000000004000000030000000"
                                                               "0800000001000000")
                                         + QByteArray(136, '\0') + QByteArray(64 * 48 * 3, '\x40')));
        QVERIFY(write("session.ser", QByteArray::fromHex("aced00057372001a636f6d2e6578616d706c652e706c61796572"
                                                         "2e53657373696f6e00000000000000010200014900056c6576656c"
                                                         "787000000003")));
        QVERIFY(write("empty.ts", {}));   // nothing to tell by: as before
        // A big one is taken at its name unread (a recording on a network
        // drive costs no round trip): text first, but 16 MB.
        {
            QFile big(dir.filePath(QStringLiteral("Recording.ts")));
            QVERIFY(big.open(QIODevice::WriteOnly) && big.write(QByteArray(100, 'x') + "\n") > 0);
            QVERIFY(big.resize(16 * 1024 * 1024));
        }
        // A .msf is looked inside at any size: the summary of a big mail
        // folder is left out, a game's long music kept.
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        // (Text all through the look: a row of Mork for each mail.)
        QByteArray mork("// <!-- <mdb:mork:z v=\"1.4\"/> -->\n< <(a=c)> // (f=iso-8859-1)\n"
                        "  (B8=ns:msg:db:row:scope:dbfolderinfo:all)(80=ns:msg:db:row:scope:msgs:all)>\n");
        for (int i = 0; mork.size() < 2 * media::kOtherAppsSniffBytes; ++i)
            mork += "[" + QByteArray::number(i + 1, 16).toUpper() + "(^81^" + QByteArray::number(0x100 + i, 16).toUpper()
                    + ")(^86=67e4b2" + QByteArray::number(i % 10) + ")]\n";
        QVERIFY(writeBig("All Mail.msf", mork));
        QVERIFY(writeBig("BGM02.msf", QByteArray::fromHex("4d5346430000000700000002000010000000ac44ffffffff")
                                          + QByteArray(40, '\0') + QByteArray::fromHex("fffb9064")
                                          + QByteArray(1020, '\x55')));
        // Names no other program shares are read as before: by name alone.
        QVERIFY(write("notes.669", "if this were a song it would play: Composer 669 starts with text\n"));
        const QStringList media = {"a_movie.xvid", "BGM01.msf", "BGM02.msf", "Capture 01.dif", "empty.ts", "Jupiter.ser",
                                   "News 2026-12-14.ts", "notes.669", "phone.skm", "Recording.ts", "song.mpp",
                                   "Summer Evening.mod", "tune.mod", "tune.stm"};
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), media);
        // So too read in the background, as a dropped folder is.
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        QCOMPARE(relative(dir.path(), scanned), media);

        // Picked by hand, each is still tried.
        for (const char *name : {"budget.dif", "page.stm", "Brick.skm", "player.ts", "Inbox.msf", "session.ser"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // Beside an opened video: its videos, not a spreadsheet, a page or
        // a material; a spreadsheet opened brings no videos.
        const QStringList videos = {dir.filePath("a_movie.xvid"), dir.filePath("Capture 01.dif"),
                                    dir.filePath("empty.ts"), dir.filePath("Jupiter.ser"),
                                    dir.filePath("News 2026-12-14.ts"), dir.filePath("phone.skm"),
                                    dir.filePath("Recording.ts")};
        QCOMPARE(media::videosBeside(dir.filePath("Capture 01.dif")), videos);
        QCOMPARE(media::videosBeside(dir.filePath("a_movie.xvid")), videos);
        for (const char *name : {"budget.dif", "Brick.skm", "player.ts", "session.ser"}) {
            const QString one = dir.filePath(QLatin1String(name));
            QCOMPARE(media::videosBeside(one), QStringList{one});
        }

        // One only in the cloud isn't read (that would fetch all of it
        // first): it is taken at its name, as before.
        cloudfiles::setForTest([](const QString &path) { return QFileInfo(path).fileName() == "budget.dif"; });
        const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
        QVERIFY(relative(dir.path(), media::expandPaths({dir.path()})).contains("budget.dif"));
    }

    // Names whose media proves itself by its first bytes
    // (media::isProvedByItsHead()): a folder lists such a file only where
    // they do, so the strangers that other programs name so (id's game
    // music, Java's signatures, PlantUML's diagrams, Space Engineers' data,
    // Visual C++ 6's macros, ZeroC's interfaces, Nintendo's modules, Ada's
    // specs, game and Simulink models, CAD parts, terrain, installers, Valve's
    // game archives, Minecraft's worlds, microscope slide scans, Finale's
    // scores, video projects, pictures, voxel models, StarMath's formulas), and
    // forms the engines can't play, are left out, not tried and failed;
    // picked by hand, each is still tried. The real app on such a folder:
    // app_others_files_folder (tools/others_files_folder.py).
    void provedNamesAreListedByTheirFirstBytes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto padded = [](QByteArray head, qsizetype size = 2048) {
            head += QByteArray(size - head.size(), '\x11');
            return head;
        };
        QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/tone.flac"), dir.filePath(QStringLiteral("01 Song.flac"))));
        // Media under each name, as the engines find it.
        QVERIFY(write("orpheus.imf", padded(QByteArray("Title", 5) + QByteArray(55, '\0') + "IM10")));
        QVERIFY(write("tune.ice", padded(QByteArray(1464, '\x01') + "IT10")));
        QVERIFY(write("mnemotron.ice", padded(QByteArray(1464, '\x01') + QByteArray("MTN\0", 4))));
        QVERIFY(write("song.dsm", padded(QByteArray("RIFF\x10\x20\0\0DSMF", 12))));
        QVERIFY(write("old.dsm", padded(QByteArray("DSMF\0\0\0\0", 8))));
        QVERIFY(write("studio.dsm", padded(QByteArray("DSm\x1a\x20", 5))));
        QVERIFY(write("Track01.wsd", padded(QByteArray("1bit\0\0\0\0", 8))));
        QVERIFY(write("csound.sf", padded(QByteArray::fromHex("64a30100"))));
        QVERIFY(write("carl.sf", padded(QByteArray::fromHex("0004a364"))));
        QVERIFY(write("capture.sbc", padded(QByteArray::fromHex("9c75"))));
        QVERIFY(write("wide.sbc", padded(QByteArray::fromHex("ad000077"))));
        QVERIFY(write("call.msbc", padded(QByteArray::fromHex("ad000077"))));
        QVERIFY(write("SKIN.rsd", padded(QByteArray("RSD4PCM ", 8))));
        QVERIFY(write("message.pvf", padded(QByteArray("PVF1\n1 8000 16\n"))));
        QVERIFY(write("! Startup.rso", padded(QByteArray::fromHex("010000401f400000"))));
        QVERIFY(write("BGM01.ads", padded(QByteArray("SShd", 4) + QByteArray(28, '\0') + "SSbd")));
        QVERIFY(write("SONG01.med", padded(QByteArray("MMD0", 4))));
        QVERIFY(write("tune.psm", padded(QByteArray("PSM \x10\x02\0\0FILE", 12))));
        QVERIFY(write("old.psm", padded(QByteArray("PSM\xfe", 4))));
        QVERIFY(write("CASTLE1.j2b", padded(QByteArray::fromHex("4d555345deadbeaf"))));
        QVERIFY(write("tune.dmf", padded(QByteArray("DDMF\x08", 5))));
        QVERIFY(write("tune.mt2", padded(QByteArray("MT20", 4))));
        QVERIFY(write("tune.mdl", padded(QByteArray("DMDL\x11", 5))));
        QVERIFY(write("tune.ams", padded(QByteArray("Extreme\x30\x01", 9))));
        QVERIFY(write("velvet.ams", padded(QByteArray("AMShdr\x1a", 7))));
        QVERIFY(write("tune.sfx", padded(QByteArray(60, '\0') + "SONG")));
        QVERIFY(write("tune31.sfx", padded(QByteArray(124, '\0') + "SO31")));
        QVERIFY(write("tune.stp", padded(QByteArray("STP3", 4))));
        QVERIFY(write("tune.dtm", padded(QByteArray("D.T.", 4))));
        QVERIFY(write("tune.plm", padded(QByteArray("PLM\x1a", 4))));
        QByteArray act(512, '\0');
        act.replace(0, 20, QByteArray("RIFF\0\0\0\0WAVEfmt \x10\0\0\0", 20));
        act[256] = '\x84';
        act[257] = '\x01';
        QVERIFY(write("VOICE001.act", padded(act)));
        QVERIFY(write("song.adt", padded(QByteArray::fromHex("fff15080"))));
        QVERIFY(write("tagged.adt", padded(QByteArray("ID3\x04\0\0\0\0\0\x10", 10))));
        QVERIFY(write("Recording.rec", padded(QByteArray("TFrc\x50\x00\x00\x00", 8), 4096)));
        QByteArray packet(188, '\xff');
        packet[0] = 0x47;
        QVERIFY(write("dvb.rec", packet.repeated(8)));
        QByteArray stamped(192, '\0');
        stamped[4] = 0x47;
        QVERIFY(write("stamped.rec", stamped.repeated(8)));
        QVERIFY(write("LOGO.cpk", padded(QByteArray("FILM\0\0\0\x20" "1.09\0\0\0\0FDSC", 20))));
        QVERIFY(write("ZONE66.amf", padded(QByteArray("AMF\x0e", 4))));
        QVERIFY(write("old.amf", padded(QByteArray("AMF\x01", 4))));
        QVERIFY(write("game.amf", padded(QByteArray("DMF\x0e", 4))));
        QVERIFY(write("asylum.amf", padded(QByteArray("ASYLUM Music Format V1.0\0", 25))));
        QVERIFY(write("tune.fc", padded(QByteArray("SMOD\0\0\0\x0d", 8))));
        QVERIFY(write("tune.smod", padded(QByteArray("FC14\0\0\0\x0d", 8))));
        QVERIFY(write("BGM01.vpk", padded(QByteArray(" KPV\0\x10\0\0\0\x08\0\0", 12))));
        QVERIFY(write("BGM_MAP.mca", padded(QByteArray("MADP\x05\0\x02\0", 8))));
        QVERIFY(write("music.musx", padded(QByteArray("MUSX\0\x10\0\0\x0a\0\0\0", 12))));
        QVERIFY(write("intro.pdv", padded(QByteArray("Playdate VID\0\0\0\0\x19\0", 18))));
        QVERIFY(write("BGM01.svs", padded(QByteArray("SVS\0", 4) + QByteArray(12, '\0') + QByteArray("\0\x10\0\0", 4))));
        QVERIFY(write("tune.stx", padded(QByteArray("tune").leftJustified(20, '\0') + "!Scream!" + QByteArray(32, '\0')
                                         + "SCRM")));
        QVERIFY(write("voice.way", padded(QByteArray("WADY\0\x02\x02\0\x22\x56\0\0", 12))));
        QVERIFY(write("kick.sdx", padded(QByteArray("SDX:Sample Dump Exchange file\r\n\x1a\x01"))));
        // D-Cinema sound: three blocks of 100 frames of 24-bit 5.1, each
        // after its size and FFmpeg's 80 10.
        QByteArray reel;
        for (int block = 0; block < 3; ++block) {
            reel += QByteArray::fromHex("07088010");
            for (int i = 0; i < 1800; ++i)
                reel += char((i * 37 + block) & 0xff);
        }
        QVERIFY(write("reel2.302", reel));
        // One block that is the whole file: a short reel is all of it.
        QVERIFY(write("reel3.302", reel.left(4 + 1800)));
        // D-Cinema sound under its other name, as FFmpeg writes it
        // (tests/data/tone_quiet_start.daud: three blocks, its first 10 ms
        // silent, all zero bytes), and a long one past 16 MB.
        QFile daud(QStringLiteral(VP_TEST_DATA_DIR "/tone_quiet_start.daud"));
        QVERIFY(daud.open(QIODevice::ReadOnly));
        const QByteArray quietReel = daud.readAll();
        QVERIFY(quietReel.size() == 43212);
        QVERIFY(write("Quiet reel.daud", quietReel));
        QVERIFY(write("Long reel.daud", quietReel.repeated(17 * 1024 * 1024 / quietReel.size() + 1)));
        QVERIFY(write("kick.iff", padded(QByteArray("FORM\0\0\x08\x00" "8SVXVHDR", 16))));
        QVERIFY(write("snare.svx", padded(QByteArray("FORM\0\0\x08\x00" "16SVVHDR", 16))));
        QVERIFY(write("maestro.iff", padded(QByteArray("FORM\0\0\x08\x00" "MAUDMHDR", 16))));
        QVERIFY(write("memo.wve", padded(QByteArray("ALawSoundFile**\0\x0f\x10\0\0\x5d\xc0\0\0\0\x01", 26)
                                         + QByteArray(6, '\0'))));
        QVERIFY(write("song.smf", padded(QByteArray("MThd\0\0\0\x06\0\x01\0\x02\x01\xe0", 14))));
        // Other programs' files, and forms neither engine plays.
        QVERIFY(write("WONDERIN.imf", QByteArray::fromHex("4001") + QByteArray::fromHex("0000000020010500409c0000").repeated(40)));
        QVERIFY(write("Hello.ice", "module Demo\n{\n    interface Hello\n    {\n        void sayHello();\n    }\n}\n"));
        QVERIFY(write("short.ice", padded(QByteArray(10, '\x01'), 1400)));   // a tag would be past its end
        QVERIFY(write("Sample.dsm", "'FILE DESCRIPTION: Sample macros\r\nSub Main()\r\nEnd Sub\r\n"));
        QVERIFY(write("sequence.wsd", "@startuml\nAlice -> Bob: Hello\n@enduml\n"));
        QVERIFY(write("CERT.SF", "Signature-Version: 1.0\r\nCreated-By: 17 (Oracle Corporation)\r\n\r\n"));
        QVERIFY(write("vax.sf", padded(QByteArray::fromHex("64a30400"))));   // FFmpeg reads no such IRCAM
        QVERIFY(write("next.sf", padded(QByteArray(".snd\0\0\0\x18", 8))));
        QVERIFY(write("CubeBlocks.sbc", "<?xml version=\"1.0\"?>\n<Definitions>\n  <CubeBlocks/>\n</Definitions>\n"));
        QVERIFY(write("framed.msbc", padded(QByteArray::fromHex("0108ad0000"))));   // H2 framing: plays nothing
        QVERIFY(write("lesson.rsd", padded(QByteArray::fromHex("00000001"))));
        QVERIFY(write("RSD1.rsd", padded(QByteArray("RSD1", 4))));
        QVERIFY(write("flowers.pvf", padded(QByteArray::fromHex("0300000050435374"))));
        QVERIFY(write("boot.rso", padded(QByteArray(20, '\0'))));
        QVERIFY(write("adpcm.rso", padded(QByteArray::fromHex("010100401f400000"))));
        QVERIFY(write("Spec.ads", "package Spec is\n   procedure Run;\nend Spec;\n"));
        QVERIFY(write("player.mdl", padded(QByteArray("IDPO\x06\0\0\0", 8))));       // Quake
        QVERIFY(write("scientist.mdl", padded(QByteArray("IDST\x0a\0\0\0", 8))));    // Half-Life
        QVERIFY(write("plant.mdl", "Model {\n  Name \"plant\"\n  Version 9.1\n}\n"));   // Simulink
        QVERIFY(write("bracket.stp", "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\nENDSEC;\n"));
        QVERIFY(write("hill.dtm", padded(QByteArray::fromHex("0000c84200004843"))));
        QVERIFY(write("deflemask.dmf", padded(QByteArray::fromHex("789c"))));
        QVERIFY(write("setup.sfx", padded(QByteArray("MZ\x90\0", 4))));
        QVERIFY(write("Extreme2.ams", padded(QByteArray("Extreme\x00\x02", 9))));   // no 1.x
        QVERIFY(write("Swatches.act", QByteArray::fromHex("c0392b").repeated(256) + QByteArray::fromHex("0100ffff")));
        QVERIFY(write("tone.act", padded(act.left(44) + QByteArray(468, '\x22'))));   // a plain WAV
        QVERIFY(write("customers.adt", padded(QByteArray::fromHex("0000000014000000"))));
        QVERIFY(write("mp3.adt", padded(QByteArray::fromHex("fffb9064"))));
        // An Amiga picture and a Maya render (.iff), a voxel model (.svx: a
        // ZIP), another program's project (.wve), a StarMath formula (.smf),
        // a Psion header with the rest not FFmpeg's.
        QVERIFY(write("Boing.iff", padded(QByteArray("FORM\0\0\x08\x00" "ILBMBMHD", 16))));
        QVERIFY(write("render.iff", padded(QByteArray("FOR4\0\0\x08\x00" "CIMGTBHD", 16))));
        QVERIFY(write("teapot.svx", padded(QByteArray("PK\x03\x04\x14\0\0\0", 8))));
        QVERIFY(write("Holiday.wve", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Project version=\"3.1\">\n</Project>\n"));
        QVERIFY(write("odd.wve", padded(QByteArray("ALawSoundFile**\0\x0f\x10\0\0\x5d\xc0\0\0\0\x02", 26))));
        // Each part of those two guards, by a file only it leaves out: an
        // IFF LIST (not a FORM) of 8SVX properties; a .wve whose rest is
        // Psion's but whose first 15 bytes are not "ALawSoundFile**"; one
        // whose first 15 are, but whose zero and 0F 10 after them are not.
        QVERIFY(write("props.iff", padded(QByteArray("LIST\0\0\x08\x00" "8SVXPROP", 16))));
        QVERIFY(write("mulaw.wve", padded(QByteArray("uLawSoundFile**\0\x0f\x10\0\0\x5d\xc0\0\0\0\x01", 26)
                                          + QByteArray(6, '\0'))));
        QVERIFY(write("v2.wve", padded(QByteArray("ALawSoundFile**\0\x0e\x10\0\0\x5d\xc0\0\0\0\x01", 26)
                                       + QByteArray(6, '\0'))));
        QVERIFY(write("formula.smf", padded(QByteArray::fromHex("d0cf11e0a1b11ae1"))));
        QVERIFY(write("books.rec", "%rec: Book\n%key: Id\n\nId: 1\nTitle: GNU Emacs Manual\n"));   // GNU recutils
        QVERIFY(write("short.rec", padded(QByteArray("\x47", 1), 200)));
        QVERIFY(write("data.cpk", padded(QByteArray("CPK \xff\0\0\0", 8))));
        QVERIFY(write("cube.amf", "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<amf unit=\"millimeter\">\n</amf>\n"));
        QVERIFY(write("packed.amf", padded(QByteArray("PK\x03\x04", 4))));   // a zipped one
        QVERIFY(write("AMF2.amf", padded(QByteArray("AMF\x02", 4))));          // a version none reads
        QVERIFY(write("file_contexts.fc", "/usr/sbin/httpd\t--\tgen_context(system_u:object_r:httpd_exec_t,s0)\n"));
        QVERIFY(write("geometry@impl.smod", padded(QByteArray::fromHex("1f8b0800"))));   // gfortran's
        QVERIFY(write("pak01_dir.vpk", padded(QByteArray::fromHex("3412aa5502000000"))));   // Valve's
        QVERIFY(write("pak01_000.vpk", padded(QByteArray::fromHex("89504e470d0a1a0a"))));   // a part: whatever it holds
        QVERIFY(write("r.0.0.mca", padded(QByteArray::fromHex("0000020100000301"), 8192)));   // Minecraft's
        QVERIFY(write("slide.svs", padded(QByteArray::fromHex("49492a0008000000"))));   // Aperio's (TIFF)
        // A Finale score (a ZIP, since Finale 2014), an MUSX version FFmpeg
        // doesn't read, and another program's .pdv (most start "BMDT").
        QVERIFY(write("Prelude in C.musx", padded(QByteArray("PK\x03\x04\x14\0\0\0\0\0", 10) + "mimetype"
                                                  + "application/vnd.makemusic.notation")));
        QVERIFY(write("old.musx", padded(QByteArray("MUSX\0\x10\0\0\x07\0\0\0", 12))));
        QVERIFY(write("Wedding edit.pdv", padded(QByteArray("BMDT\x01\0\0\0", 8))));
        QVERIFY(write("Square2.svs", padded(QByteArray("SVS\0", 4) + QByteArray(28, '\0'))));   // no pitch: FFmpeg refuses it
        // Another program's .stx (a text form), GPS waypoints (.way: text),
        // a WADY with no channels, another program's .sdx (an index).
        QVERIFY(write("Return 2025.stx", "STX-TAX 2.1\r\nFORM=1040\r\nNAME=Sample\r\n"));
        QVERIFY(write("Hike.way", "W  WPT001 S33.86 E151.21 Start\nW  WPT002 S33.87 E151.22 Summit\n"));
        QVERIFY(write("mute.way", padded(QByteArray("WADY\0\x02\0\0\x22\x56\0\0", 12))));
        QVERIFY(write("catalog.sdx", padded(QByteArray::fromHex("53445849000100000000000000000000"))));
        // The 302nd part of a split archive: no head of its own, bytes as
        // random as a compressed archive's.
        QByteArray part(4096, '\0');
        quint32 seed = 302;
        for (char &c : part) {
            seed = seed * 1664525u + 1013904223u;
            c = char(seed >> 24);
        }
        QVERIFY(write("backup.7z.302", part));
        QVERIFY(write("backup.7z.daud", part));
        // Each part of the .302 guard (laterBlocksProveMedia()), by a file
        // only it leaves out: a first block that runs past the file's end
        // (one block, not the whole file, is no proof); a block whose two
        // bytes after its size aren't the first block's; blocks whose
        // sizes aren't whole 5.1 frames of 24 bits; zeros, whose sizes are
        // 0; and three good blocks with no fourth after them: the first four
        // blocks are read, where the file has them.
        QVERIFY(write("cut.7z.302", QByteArray::fromHex("8ca08010") + part.left(4092)));
        const auto block = [](const char *header, int length) {
            return QByteArray::fromHex(header) + QByteArray(length, '\x5a');
        };
        QVERIFY(write("spliced.302", block("07088010", 1800) + block("07081234", 1800) + block("07088010", 1800)));
        QVERIFY(write("odd.302", block("07088010", 1800) + block("03e88010", 1000).repeated(3)));
        QVERIFY(write("zeros.302", QByteArray(4096, '\0')));
        QVERIFY(write("frayed.302", block("07088010", 1800).repeated(3) + block("03e88010", 1000)));
        // A big region file, a big slide: looked inside at any size, and
        // left out. So is a big split part whose first bytes happen to make
        // a D-Cinema block's header (a size of 36000, 80 10), but whose
        // bytes 36000 on make no next one.
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        QVERIFY(writeBig("r.-1.0.mca", padded(QByteArray::fromHex("0000020100000301"), 8192)));
        QVERIFY(writeBig("scan.svs", padded(QByteArray::fromHex("4d4d002a00000008"))));
        QVERIFY(writeBig("Symphony.musx", padded(QByteArray("PK\x03\x04\x14\0\0\0\0\0", 10))));
        QVERIFY(writeBig("Long edit.pdv", padded(QByteArray("BMDT\x01\0\0\0", 8))));
        QVERIFY(writeBig("streets.sdx", padded(QByteArray::fromHex("53445849000100000000000000000000"))));
        QVERIFY(writeBig("Movie.7z.302", QByteArray::fromHex("8ca08010") + part));
        QVERIFY(writeBig("Movie.7z.daud", QByteArray::fromHex("8ca08010") + part));
        // Raw G.722 has no header at all. A real call that starts quiet
        // (tests/data/tone_quiet_start.722: its silence is bytes past 0x7f
        // that a code page would read as letters) is kept, and so are the
        // same from its tone on and a long one, past 16 MB. The 722nd part
        // of a split archive, as random as the .302's, is left out; so is a
        // big part whose first bytes are all FA, as G.722's silence is, but
        // whose bytes further in are zeros, a part the other way round
        // (random, then FA), and a note in lower case, whose letters make
        // none of the codes G.722 never writes.
        QFile tone(QStringLiteral(VP_TEST_DATA_DIR "/tone_quiet_start.722"));
        QVERIFY(tone.open(QIODevice::ReadOnly));
        const QByteArray call = tone.readAll();
        QVERIFY(call.size() == 20000);
        QVERIFY(write("Quiet call.722", call));
        QVERIFY(write("call.722", call.mid(8000)));   // a byte is a pair of samples: cut anywhere, it plays
        QVERIFY(write("Long call.722", call.repeated(17 * 1024 * 1024 / call.size() + 1)));
        QVERIFY(write("backup.7z.722", part));
        QVERIFY(writeBig("Movie.mkv.722", QByteArray(media::kProvedNameSniffBytes, '\xfa')));
        QVERIFY(write("Film.mkv.722", part + QByteArray(40000, '\xfa')));
        QVERIFY(write("notes.722", "notes for the call: the venue first, then the caterer; agenda for monday\n"));
        QVERIFY(writeBig("Render 4K.iff", padded(QByteArray("FOR4\0\0\x08\x00" "CIMGTBHD", 16))));
        const QStringList media = {"! Startup.rso", "01 Song.flac", "asylum.amf", "BGM_MAP.mca", "BGM01.ads", "BGM01.svs",
                                   "BGM01.vpk", "call.722", "call.msbc", "capture.sbc",
                                   "carl.sf", "CASTLE1.j2b", "csound.sf", "dvb.rec", "game.amf", "intro.pdv", "kick.iff",
                                   "kick.sdx", "LOGO.cpk", "Long call.722", "Long reel.daud", "maestro.iff", "memo.wve",
                                   "message.pvf", "mnemotron.ice", "music.musx", "old.amf", "old.dsm", "old.psm",
                                   "orpheus.imf", "Quiet call.722", "Quiet reel.daud", "Recording.rec", "reel2.302",
                                   "reel3.302", "SKIN.rsd", "snare.svx", "song.adt", "song.dsm", "song.smf", "SONG01.med",
                                   "stamped.rec", "studio.dsm", "tagged.adt", "Track01.wsd", "tune.ams", "tune.dmf", "tune.dtm",
                                   "tune.fc", "tune.ice", "tune.mdl", "tune.mt2", "tune.plm", "tune.psm", "tune.sfx",
                                   "tune.smod", "tune.stp", "tune.stx", "tune31.sfx", "velvet.ams", "voice.way",
                                   "VOICE001.act", "wide.sbc", "ZONE66.amf"};
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        QCOMPARE(relative(dir.path(), scanned), media);

        // Picked by hand, each is still tried.
        for (const char *name : {"WONDERIN.imf", "Hello.ice", "CERT.SF", "framed.msbc", "boot.rso", "Spec.ads", "player.mdl",
                                 "bracket.stp", "Swatches.act", "books.rec", "data.cpk", "cube.amf",
                                 "file_contexts.fc", "pak01_dir.vpk", "r.0.0.mca", "slide.svs", "Prelude in C.musx",
                                 "Wedding edit.pdv", "Return 2025.stx", "Hike.way", "catalog.sdx", "backup.7z.302",
                                 "backup.7z.daud", "cut.7z.302", "spliced.302", "odd.302", "zeros.302", "frayed.302",
                                 "backup.7z.722", "Film.mkv.722", "notes.722",
                                 "Boing.iff", "teapot.svx", "Holiday.wve", "formula.smf", "props.iff", "mulaw.wve",
                                 "v2.wve"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and others' heads left alone.
        for (const char *name : {"imf", "ice", "dsm", "wsd", "sf", "sbc", "msbc", "rsd", "pvf", "rso", "ads", "med",
                                 "psm", "j2b", "dmf", "mt2", "mdl", "ams", "sfx", "stp", "dtm", "plm", "act", "adt",
                                 "rec", "cpk", "amf", "fc", "smod", "vpk", "mca", "svs", "musx", "pdv", "stx", "way",
                                 "sdx", "302", "daud", "722", "iff", "svx", "wve", "smf"}) {
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        }
        for (const char *name : {"st26", "pt36", "qoa", "nist", "dfpwm", "at3", "dtsma", "mod", "mp3", "smk",
                                 "thp", "266", "vvc", "h266", "bik", "tak", "ape", "rtm", "fc13", "fc14", "symmod",
                                 "usm", "lvf", "cdxl", "h261", "h263", "svag", "xvag", "genh", "g729", "aptx",
                                 "aptxhd", "ty", "ty+", "flm", "h26l", "tun", "sfx2", "unic", "gmc",
                                 "mtv", "pva", "8svx", "16sv", "bw64", ""})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
        QVERIFY(media::headProvesMedia(QStringLiteral("mp3"), "@startuml\n"));
    }

    // The fifteenth group (17 December 2026): Phantom cameras' films
    // (.cine), Monkey's Audio under its first name (.mac) and eight more
    // trackers' songs. Five of those names are other programs' too:
    // MacPaint's pictures (.mac), comic books packed with ACE (.cba: looked
    // inside at any size, as a book of scans passes 16 MB), Setext's text
    // (.etx), other programs' format and report files (.fmt) and
    // FamiTracker's songs and Family Tree Maker's trees (.ftm: FamiTracker's
    // neither engine reads; a tree is looked inside at any size, as one
    // with a family's photos passes 16 MB). A folder lists
    // those only where their first bytes are the media's, as libopenmpt and
    // FFmpeg check them; picked by hand, each is still tried.
    void fifteenthGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"take01.cine", "Shot 12.CINE"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"Album.mac", "tune.tcb", "tune.etx", "tune.CBA", "tune.c67", "tune.fmt",
                                 "tune.puma", "tune.ftm", "tune.gtk"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        const auto padded = [](QByteArray head, qsizetype size = 2048) {
            head += QByteArray(size - head.size(), '\x11');
            return head;
        };
        // Media under each name, as the engines find it: Monkey's Audio
        // 3.86 and 3.99 (and a whole album's rip, past 16 MB: taken at its
        // name, unread), and each tracker's head.
        QVERIFY(write("Song.mac", padded(QByteArray("MAC \x14\x0f", 6))));
        QVERIFY(write("Newer.mac", padded(QByteArray("MAC \x96\x0f", 6))));
        QVERIFY(writeBig("Album.mac", padded(QByteArray("MAC \x96\x0f", 6))));
        QVERIFY(write("tune.cba", padded(QByteArray("CBA\xf9", 4) + QByteArray("tune").leftJustified(32, ' ') + "\x1a")));
        QVERIFY(write("tune.etx", padded(QByteArray("EASYTRAX 1.0\x01\0", 14))));
        QVERIFY(write("tune.fmt", padded(QByteArray("FMTracker\x01\x01", 11))));
        QVERIFY(write("tune.ftm", padded(QByteArray("FTMN\x03\x04", 6))));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("take01.cine", padded(QByteArray("CI\x2c\0", 4))));
        QVERIFY(write("tune.tcb", padded(QByteArray("AN COOL!", 8))));
        QVERIFY(write("tune.c67", padded(QByteArray(2048, '\x07'))));
        QVERIFY(write("tune.puma", padded(QByteArray("tune", 4))));
        QVERIFY(write("tune.gtk", padded(QByteArray("GTK\x04", 4))));
        // Other programs' files: a MacPaint picture (version 2), an old
        // Monkey's Audio FFmpeg doesn't read (3.70), a comic book packed
        // with ACE (and a big one), a Setext text, another program's format
        // file, a FamiTracker song, a family tree with its photos (Family
        // Tree Maker's: a SQLite database, past 16 MB) and a CBA head with
        // no 1A after its title.
        QVERIFY(write("Portrait.mac", padded(QByteArray("\0\0\0\x02", 4) + QByteArray(300, '\xff'))));
        QVERIFY(write("Old.mac", padded(QByteArray("MAC \x74\x0e", 6))));
        const QByteArray ace = QByteArray::fromHex("3a6d3100000090") + "**ACE**" + QByteArray::fromHex("140a");
        QVERIFY(write("Issue 1.cba", padded(ace)));
        QVERIFY(writeBig("Annual.cba", padded(ace)));
        QVERIFY(write("Notes.etx", "Title\n=====\n\n  A paragraph of Setext, with **bold** and ~italic~ words.\n"));
        QVERIFY(write("report.fmt", "FORMAT REPORT\n  WIDTH 80\n  LINES 60\nEND\n"));
        QVERIFY(write("Theme.ftm", padded(QByteArray("FamiTracker Module\x40\x04\0\0", 22))));
        QVERIFY(writeBig("Family.ftm", padded(QByteArray("SQLite format 3\0\x10\0\x01\x01", 20))));
        QVERIFY(write("frayed.cba", padded(QByteArray("CBA\xf9", 4) + QByteArray(40, ' '))));
        const QStringList media = {"Album.mac", "Newer.mac", "Song.mac", "take01.cine", "tune.c67", "tune.cba",
                                   "tune.etx", "tune.fmt", "tune.ftm", "tune.gtk", "tune.puma", "tune.tcb"};
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        QCOMPARE(relative(dir.path(), scanned), media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Portrait.mac", "Old.mac", "Issue 1.cba", "Annual.cba", "Notes.etx", "report.fmt",
                                 "Theme.ftm", "Family.ftm", "frayed.cba"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and others' heads left alone.
        for (const char *name : {"mac", "cba", "etx", "fmt", "ftm"}) {
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        }
        for (const char *name : {"cine", "tcb", "c67", "puma", "gtk"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The fifteenth group's heads, each part of each pinned: a check that
    // drops one (a tag, a version byte, a bound) lets one of these other
    // programs' files, or another form the engines don't read, into a folder.
    void fifteenthGroupHeadsAreCheckedWhole()
    {
        const auto proves = [](const char *suffix, const QByteArray &head) {
            return media::headProvesMedia(QLatin1String(suffix), head + QByteArray(64, '\x11'));
        };
        const QByteArray title = QByteArray("tune").leftJustified(32, ' ');

        // Monkey's Audio: "MAC ", and a version from 3.80 to 3.99.
        QVERIFY(proves("mac", QByteArray("MAC \xd8\x0e", 6)));    // 3800
        QVERIFY(proves("mac", QByteArray("MAC \x96\x0f", 6)));    // 3990
        QVERIFY(!proves("mac", QByteArray("MAC \xd7\x0e", 6)));   // 3799
        QVERIFY(!proves("mac", QByteArray("MAC \x97\x0f", 6)));   // 3991
        QVERIFY(!proves("mac", QByteArray("MAC \xa0\x0f", 6)));   // 4000
        QVERIFY(!proves("mac", QByteArray("MACF\x96\x0f", 6)));
        QVERIFY(!proves("mac", QByteArray("XAC \x96\x0f", 6)));

        // Chuck Biscuits and Black Artist: "CBA", F9, and 1A after the title.
        QVERIFY(proves("cba", QByteArray("CBA\xf9", 4) + title + "\x1a"));
        QVERIFY(!proves("cba", QByteArray("CBA ", 4) + title + "\x1a"));
        QVERIFY(!proves("cba", QByteArray("CBB\xf9", 4) + title + "\x1a"));
        QVERIFY(!proves("cba", QByteArray("XBA\xf9", 4) + title + "\x1a"));
        QVERIFY(!proves("cba", QByteArray("CBA\xf9", 4) + title + " "));

        // EasyTrax: "EASYTRAX 1.0", then 01 00.
        QVERIFY(proves("etx", QByteArray("EASYTRAX 1.0\x01\0", 14)));
        QVERIFY(!proves("etx", QByteArray("EASYTRAX 1.0\x02\0", 14)));
        QVERIFY(!proves("etx", QByteArray("EASYTRAX 1.0\x01\x01", 14)));
        QVERIFY(!proves("etx", QByteArray("EASYTRAX 2.0\x01\0", 14)));
        QVERIFY(!proves("etx", QByteArray("EASYTRAX\n\n", 10)));

        // FM Tracker: "FMTracker", then 01 01.
        QVERIFY(proves("fmt", QByteArray("FMTracker\x01\x01", 11)));
        QVERIFY(!proves("fmt", QByteArray("FMTracker\x01\x02", 11)));
        QVERIFY(!proves("fmt", QByteArray("FMTracker\x02\x01", 11)));
        QVERIFY(!proves("fmt", QByteArray("FMTracker\n", 10)));

        // Face The Music: "FTMN", then version 3.
        QVERIFY(proves("ftm", QByteArray("FTMN\x03", 5)));
        QVERIFY(!proves("ftm", QByteArray("FTMN\x02", 5)));
        QVERIFY(!proves("ftm", QByteArray("FTMN\x04", 5)));
        QVERIFY(!proves("ftm", QByteArray("FTMX\x03", 5)));
    }

    // The sixteenth group (17 December 2026): RealVideo, RealAudio, 3GPP2,
    // Motion JPEG 2000 and AIFF-C under the names freedesktop.org's shared
    // MIME database gives them (.rv, .rvx, .rax, .3gpp2, .mjp2, .aiffc),
    // Vivo's web films (.viv, .vivo) and three more trackers' songs (.mms,
    // .fst, .dsym). FL Studio's plugin states are .fst too: a folder lists
    // an .fst only where ProTracker's tag, or one of its kin's, lies at 1080,
    // as libopenmpt reads it, at any size (a sampler's state with its sounds
    // passes 16 MB), after the song's length at 950; picked by hand, each
    // is still tried.
    void sixteenthGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.rv", "Clip.RVX", "Phone.3gpp2", "Archive.mjp2", "film.viv", "Film.VIVO"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.rax", "Song.AIFFC", "tune.mms", "tune.fst", "tune.dsym"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        const auto module = [](const QByteArray &tag) {
            QByteArray head = QByteArray("tune").leftJustified(1080, '\0');
            head[950] = 1;                                     // the song's length: one order
            return head + tag + QByteArray(1024, '\0');
        };
        const QByteArray flState = QByteArray("FLhd\x06\0\0\0\x10\0\x01\0\x60\0FLdt\xdc\x05\0\0", 22) + QByteArray(1500, '\0');
        // Modules under .fst: ProTracker's, Startrekker's and an 8-channel
        // one, each as libopenmpt finds it.
        QVERIFY(write("tune.fst", module("M.K.")));
        QVERIFY(write("Trekker.fst", module("FLT4")));
        QVERIFY(write("Eight.fst", module("8CHN")));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.rv", QByteArray(".RMF\0\0\0\x12", 8) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.rvx", QByteArray(".RMF\0\0\0\x12", 8) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.rax", QByteArray(".RMF\0\0\0\x12", 8) + QByteArray(2048, '\x11')));
        QVERIFY(write("Phone.3gpp2", QByteArray("\0\0\0\x18" "ftyp3g2a", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("Archive.mjp2", QByteArray("\0\0\0\x0cjP  \r\n\x87\n", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.viv", QByteArray("\0\x40\r\nVersion:Vivo/1.00\r\n", 23) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.vivo", QByteArray("\0\x40\r\nVersion:Vivo/1.00\r\n", 23) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.aiffc", QByteArray("FORM\0\0\x10\0AIFC", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("tune.mms", QByteArray(124, '\0') + "SO31" + QByteArray(2048, '\x11')));
        QVERIFY(write("tune.dsym", QByteArray("\x02\x01\x13\x13\x14\x12\x01\x0b\x01\x04", 10) + QByteArray(2048, '\x11')));
        // FL Studio's plugin states, a small one and a sampler's with its
        // sounds, past 16 MB; and a module's tag a byte out of place.
        QVERIFY(write("Lead synth.fst", flState));
        QVERIFY(writeBig("Drum kit.fst", flState));
        QVERIFY(write("Shifted.fst", QByteArray(1, ' ') + module("M.K.")));
        const QStringList media = {"Archive.mjp2", "Eight.fst", "Phone.3gpp2", "Trekker.fst", "clip.rv", "clip.rvx",
                                   "film.viv", "film.vivo", "song.aiffc", "song.rax", "tune.dsym", "tune.fst",
                                   "tune.mms"};
        // Which files, not their order (the biggest first, tested above).
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Lead synth.fst", "Drum kit.fst", "Shifted.fst"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and others' heads left alone.
        QVERIFY(media::isProvedByItsHead(QStringLiteral("fst")));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fst"), {}));
        for (const char *name : {"rv", "rvx", "rax", "3gpp2", "mjp2", "viv", "vivo", "aiffc", "mms", "dsym"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The .fst head, each part pinned: each tag of ProTracker and its kin
    // that libopenmpt's loader reads (hasTrackerTag()), only at 1080, and
    // only after a song length of 1 to 128 orders at 950.
    void sixteenthGroupFstHeadIsCheckedWhole()
    {
        const auto head = [](const QByteArray &tag, qsizetype at = 1080, char length = 1) {
            QByteArray h(at, '\0');
            if (h.size() > 950)
                h[950] = length;
            return h + tag + QByteArray(64, '\0');
        };
        const auto proves = [&](const QByteArray &tag, qsizetype at = 1080, char length = 1) {
            return media::headProvesMedia(QStringLiteral("fst"), head(tag, at, length));
        };
        for (const char *tag : {"M.K.", "M!K!", "M&K!", "N.T.", "FLT4", "FLT8", "EXO4", "EXO8", "CD61", "CD81",
                                "OKTA", "OCTA", "FA04", "FA06", "FA08", "FEST", "NSMS", "LARD", "PATT", "4CHN",
                                "9CHN", "10CH", "32CH", "99CN", "TDZ1", "TDZ9"})
            QVERIFY2(proves(tag), tag);
        for (const char *tag : {"M.K", "M.K!", "PATx", "FLT5", "EXO6", "FA05", "xCHN", "8CHX", "8CH ", "1xCH", "10CX",
                                "10C ", "TDZx", "FLhd"})
            QVERIFY2(!proves(tag), tag);
        QVERIFY(!proves("M.K.", 1079));
        QVERIFY(!proves("M.K.", 1081));
        QVERIFY(!proves("8CHN", 1079));
        QVERIFY(!proves("10CH", 1081));
        // The song's length: 1 to 128 orders.
        QVERIFY(proves("M.K.", 1080, char(128)));
        QVERIFY(!proves("M.K.", 1080, 0));
        QVERIFY(!proves("M.K.", 1080, char(129)));
        // A head that ends inside the tag.
        QVERIFY(!media::headProvesMedia(QStringLiteral("fst"), head("M.K.").left(1083)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fst"), head("10CH").left(1083)));
    }

    // The seventeenth group (17 December 2026): AVI, MP4 and ASF under the
    // names freedesktop.org's MIME database and Debian's /etc/mime.types
    // give them (.avf, .mpg4, .lsf), raw MPEG-2 video under Windows Media
    // Player's name (.mpv2), Annodex's Ogg (.axv, .axa), WavPack and MP3
    // under those lists' names (.wvp, .mpega), Ensoniq PARIS (.fap),
    // SBaGen's sequences (.sbg) and OggMod's modules (.oxm). IBM Spectrum
    // LSF's job scripts are .lsf too: a folder lists an .lsf only where
    // ASF's header object's GUID starts it; picked by hand, each is still
    // tried.
    void seventeenthGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.avf", "Clip.MPG4", "talk.lsf", "Talk.LSF", "film.mpv2", "film.axv"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.wvp", "Song.MPEGA", "song.axa", "take.fap", "relax.sbg", "tune.oxm"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const QByteArray asf("\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c", 16);
        const QByteArray job("#!/bin/bash\n#BSUB -J render\n#BSUB -n 4\n\n./render --frames 1-240\n");
        QVERIFY(write("talk.lsf", asf + QByteArray(2048, '\x11')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.avf", QByteArray("RIFF\0\x10\0\0AVI LIST", 16) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpg4", QByteArray("\0\0\0\x18" "ftypisom", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.mpv2", QByteArray("\0\0\x01\xb3", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.axv", QByteArray("OggS\0\x02", 6) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.axa", QByteArray("OggS\0\x02", 6) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.wvp", QByteArray("wvpk", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.mpega", QByteArray("\xff\xfb\x90\x64", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("take.fap", QByteArray("fap \0\0\0\0\x01\0\0\0", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("relax.sbg", QByteArray("-SE\ntone: 300+8/50\noff: -\nNOW tone\n+00:00:03 == off\n")));
        QVERIFY(write("tune.oxm", QByteArray("Extended Module: ") + QByteArray(2048, '\x11')));
        // A job script, and ASF's GUID a byte out of place or cut short.
        QVERIFY(write("render.lsf", job));
        QVERIFY(write("Shifted.lsf", QByteArray(1, '\0') + asf + QByteArray(2048, '\x11')));
        QVERIFY(write("Cut.lsf", asf.left(15)));
        const QStringList media = {"clip.avf", "clip.mpg4", "film.axv", "film.mpv2", "relax.sbg", "song.axa",
                                   "song.mpega", "song.wvp", "take.fap", "talk.lsf", "tune.oxm"};
        // Which files, not their order (the biggest first, tested above).
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"render.lsf", "Shifted.lsf", "Cut.lsf"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the head, each byte of the GUID pinned.
        QVERIFY(media::isProvedByItsHead(QStringLiteral("lsf")));
        QVERIFY(media::headProvesMedia(QStringLiteral("lsf"), asf));
        QVERIFY(!media::headProvesMedia(QStringLiteral("lsf"), {}));
        QVERIFY(!media::headProvesMedia(QStringLiteral("lsf"), job));
        for (int i = 0; i < asf.size(); ++i) {
            QByteArray changed = asf;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("lsf"), changed), qPrintable(QString::number(i)));
        }
        for (const char *name : {"avf", "mpg4", "mpv2", "axv", "axa", "wvp", "mpega", "fap", "sbg", "oxm"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The eighteenth group (17 December 2026): MPEG program streams, MP4,
    // ASF, AVI and FLV under the names VLC (.mpeg1, .mpeg2, .mpeg4, .ps),
    // Media Player Classic (.mpv4, .hdmov, .wmp), SMPlayer (.vfw) and
    // freedesktop.org's MIME database (.fxm) give them; MPEG audio and M4A
    // under the Apache web server's names (.mp2a, .m3a, .mp4a). PostScript
    // is .ps too, Windows Media Photo's pictures .wmp, and Fuxoft's ZX
    // Spectrum AY music .fxm: a folder lists a .ps only where an MPEG pack
    // header starts it, a .wmp only where ASF's header object's GUID does,
    // and an .fxm only where Flash Video's header does; picked by hand,
    // each is still tried.
    void eighteenthGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.mpeg1", "clip.MPEG2", "clip.mpeg4", "clip.ps", "Clip.PS", "clip.mpv4",
                                 "clip.hdmov", "clip.wmp", "clip.vfw", "clip.fxm"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.mp2a", "Song.M3A", "song.mp4a"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        const QByteArray asf("\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c", 16);
        // MPEG-2's pack header ('01' after the start code) and MPEG-1's ('0010').
        const QByteArray pack2("\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01", 10);
        const QByteArray pack1("\x00\x00\x01\xba\x21\x00\x01\x00\x01\x80", 10);
        const QByteArray page("%!PS-Adobe-3.0\n%%Pages: 1\n%%EndComments\n72 720 moveto (Hi) show showpage\n");
        const QByteArray eps = QByteArray("\xc5\xd0\xd3\xc6\x1e\x00\x00\x00", 8) + QByteArray(200, '\0');
        const QByteArray photo = QByteArray("II\xbc\x01\x08\x00\x00\x00", 8) + QByteArray(400, '\0');
        // FLV's header: "FLV", version 1, audio and video, a data offset of 9.
        const QByteArray flv("FLV\x01\x05\0\0\0\x09", 9);
        // An AY tune as Fuxoft's fxmasm.lua writes it: "FXSM", the load
        // address less 6, then the three voices' addresses and their data.
        const QByteArray ay = QByteArray("FXSM\x00\x80\x06\x80\x40\x80\x80\x80", 12) + QByteArray(1800, '\x84');
        QVERIFY(write("dvd.ps", pack2 + QByteArray(2048, '\x11')));
        QVERIFY(write("vcd.ps", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(write("talk.wmp", asf + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Recording.ps", pack2 + QByteArray(2048, '\x11')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.mpeg1", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpeg2", pack2 + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpeg4", QByteArray("\0\0\0\x18" "ftypisom", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpv4", QByteArray("\0\0\0\x18" "ftypisom", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.hdmov", QByteArray("\0\0\0\x18" "ftypisom", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.vfw", QByteArray("RIFF\0\x10\0\0AVI LIST", 16) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.fxm", flv + QByteArray(2048, '\x11')));
        // Past 16 MB, taken at its name unread: AY tunes are a few kilobytes.
        QVERIFY(writeBig("Film.fxm", QByteArray(9, '\0')));
        QVERIFY(write("song.mp2a", QByteArray("\xff\xfd\x94\x00", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.m3a", QByteArray("\xff\xfb\x90\x64", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.mp4a", QByteArray("\0\0\0\x18" "ftypM4A ", 12) + QByteArray(2048, '\x11')));
        // Pages, pictures, and a pack header a byte out of place, with the
        // wrong marker bits after it, or cut short; ASF's GUID cut short.
        QVERIFY(write("Poster.ps", page));
        QVERIFY(write("Logo.ps", eps));
        QVERIFY(write("Snapshot.wmp", photo));
        // Past 16 MB too: a print job of pictures, a camera's HDR photo.
        QVERIFY(writeBig("Brochure.ps", page));
        QVERIFY(writeBig("Sunset.wmp", photo));
        QVERIFY(write("Shifted.ps", QByteArray(1, '\0') + pack2 + QByteArray(2048, '\x11')));
        QVERIFY(write("Marker.ps", QByteArray("\x00\x00\x01\xba\x80", 5) + QByteArray(2048, '\x11')));
        QVERIFY(write("Cut.ps", pack2.left(4)));
        QVERIFY(write("Cut.wmp", asf.left(15)));
        // FLV's header with each other version FFmpeg reads (0 to 4; every
        // encoder writes 1), and with 101 bytes after it, the fewest
        // FFmpeg's probe opens.
        const auto version = [&](char v) {
            QByteArray header = flv;
            header[3] = v;
            return header + QByteArray(2048, '\x11');
        };
        QVERIFY(write("Version0.fxm", version('\x00')));
        QVERIFY(write("Version2.fxm", version('\x02')));
        QVERIFY(write("Version3.fxm", version('\x03')));
        QVERIFY(write("Version4.fxm", version('\x04')));
        QVERIFY(write("Short.fxm", flv + QByteArray(101, '\x11')));
        // An AY tune, and FLV's header a byte out of place, with a version
        // FFmpeg refuses, cut short, or with only 100 bytes after it.
        QVERIFY(write("Axel F.fxm", ay));
        QVERIFY(write("Shifted.fxm", QByteArray(1, '\0') + flv + QByteArray(2048, '\x11')));
        QVERIFY(write("Version5.fxm", version('\x05')));
        QVERIFY(write("Version255.fxm", version('\xff')));
        QVERIFY(write("Cut.fxm", flv.left(8)));
        QVERIFY(write("Header.fxm", flv + QByteArray(100, '\x11')));
        const QStringList media = {"Film.fxm",     "Recording.ps", "Short.fxm",  "Version0.fxm", "Version2.fxm",
                                   "Version3.fxm", "Version4.fxm", "clip.fxm",   "clip.hdmov",   "clip.mpeg1",
                                   "clip.mpeg2",   "clip.mpeg4",   "clip.mpv4",  "clip.vfw",     "dvd.ps",
                                   "song.m3a",     "song.mp2a",    "song.mp4a",  "talk.wmp",     "vcd.ps"};
        // Which files, not their order (the biggest first, tested above).
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Poster.ps", "Logo.ps", "Snapshot.wmp", "Brochure.ps", "Sunset.wmp", "Shifted.ps",
                                 "Marker.ps", "Cut.ps", "Cut.wmp", "Axel F.fxm", "Shifted.fxm", "Version5.fxm",
                                 "Version255.fxm", "Cut.fxm", "Header.fxm"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of the start code and of
        // the GUID pinned, and the marker bits after the start code.
        QVERIFY(media::isProvedByItsHead(QStringLiteral("ps")));
        QVERIFY(media::isProvedByItsHead(QStringLiteral("wmp")));
        QVERIFY(media::headProvesMedia(QStringLiteral("ps"), pack2));
        QVERIFY(media::headProvesMedia(QStringLiteral("ps"), pack1));
        QVERIFY(media::headProvesMedia(QStringLiteral("wmp"), asf));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), {}));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), page));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), eps));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), pack2.left(4)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("wmp"), {}));
        QVERIFY(!media::headProvesMedia(QStringLiteral("wmp"), photo));
        QVERIFY(!media::headProvesMedia(QStringLiteral("wmp"), pack2));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), asf));
        for (int i = 0; i < 4; ++i) {
            QByteArray changed = pack2;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("ps"), changed), qPrintable(QString::number(i)));
        }
        for (const char marker : {'\x00', '\x10', '\x30', '\x80', '\xc0'}) {
            QByteArray changed = pack2;
            changed[4] = marker;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("ps"), changed), qPrintable(QString::number(uchar(marker))));
        }
        for (int i = 0; i < asf.size(); ++i) {
            QByteArray changed = asf;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("wmp"), changed), qPrintable(QString::number(i)));
        }
        // FLV's, as FFmpeg's flvdec.c probes it: each byte of "FLV"
        // pinned, the versions FFmpeg reads (0 to 4) and no other, and the
        // data offset past the header, within 24 bits.
        QVERIFY(media::isProvedByItsHead(QStringLiteral("fxm")));
        QVERIFY(media::headProvesMedia(QStringLiteral("fxm"), flv));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fxm"), {}));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fxm"), ay));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fxm"), flv.left(8)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fxm"), asf));
        for (int v = 0; v < 256; ++v) {
            QByteArray changed = flv;
            changed[3] = char(v);
            QVERIFY2(media::headProvesMedia(QStringLiteral("fxm"), changed) == (v < 5), qPrintable(QString::number(v)));
        }
        for (int i = 0; i < 3; ++i) {
            QByteArray changed = flv;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("fxm"), changed), qPrintable(QString::number(i)));
        }
        for (const char offset : {'\x00', '\x08'}) {
            QByteArray changed = flv;
            changed[8] = offset;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("fxm"), changed), qPrintable(QString::number(offset)));
        }
        QByteArray wide = flv;
        wide[5] = '\x01';
        QVERIFY(!media::headProvesMedia(QStringLiteral("fxm"), wide));
        QByteArray later = flv;
        later[7] = '\x01';
        QVERIFY(media::headProvesMedia(QStringLiteral("fxm"), later));
        // And more than 100 bytes past the data offset, as FFmpeg's probe
        // wants them, within the 10 MB mpv hands it (demux_lavf.c).
        const auto followedBy = [](const QByteArray &header, qsizetype size) {
            QByteArray bytes = header + QByteArray(size - header.size(), '\x11');
            QBuffer buffer(&bytes);
            return buffer.open(QIODevice::ReadOnly) && media::laterBlocksProveMedia(QStringLiteral("fxm"), buffer);
        };
        QVERIFY(!followedBy(flv, 109));
        QVERIFY(followedBy(flv, 110));
        QByteArray refused = flv;
        refused[3] = '\x05';
        QVERIFY(!followedBy(refused, 2048));
        QVERIFY(!followedBy(ay, 2048));
        constexpr qint64 probed = 10 * 1024 * 1024;
        const auto withOffset = [&](qint64 offset) {
            QByteArray header = flv;
            header[6] = char(offset >> 16);
            header[7] = char(offset >> 8);
            header[8] = char(offset);
            return header;
        };
        QVERIFY(!followedBy(withOffset(300), 400));
        QVERIFY(followedBy(withOffset(300), 401));
        QVERIFY(followedBy(withOffset(probed - 101), probed + 4096));
        QVERIFY(!followedBy(withOffset(probed - 100), probed + 4096));
        for (const char *name : {"mpeg1", "mpeg2", "mpeg4", "mpv4", "hdmov", "vfw", "mp2a", "m3a", "mp4a"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The nineteenth group (18 December 2026): RealMedia, AVI, MP4,
    // MPEG-TS, raw H.263 and Sofdec films under the names mpv (.rmd, .hdv,
    // .263), DivX's players (.div), RealPlayer (.m4e) and MPC-BE (.sfd)
    // give them; RealAudio, NSV, FLAC, AAC and DTS-in-WAV under RealJukebox's
    // (.rmj), Winamp's (.nsa), Nero's (.fla), VLC's (.aacp) and Windows
    // Media Player's (.dtswav). R Markdown's notebooks are .rmd too,
    // NScripter's game archives .nsa, Flash's projects .fla and FontForge's
    // fonts .sfd: a folder lists those only where the media's first bytes
    // start them (and an .nsa or .fla at any size, as game archives and
    // Flash projects pass 16 MB); picked by hand, each is still tried.
    void nineteenthGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.rmd", "Clip.RMD", "clip.div", "clip.m4e", "clip.hdv", "clip.263", "clip.sfd"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.rmj", "song.nsa", "Song.FLA", "song.fla", "song.aacp", "song.dtswav"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        const QByteArray rmf(".RMF\0\0\0\0\0\x12\0\0", 12);
        const QByteArray rmp(".RMP\0\0\0\0\0\x12\0\0", 12);
        const QByteArray ra1(".ra\xfd\0\x03", 6);
        const QByteArray nsvf("NSVf\x1c\0\0\0", 8);
        const QByteArray nsvs("NSVsNONEMP3 ", 12);
        const QByteArray flac("fLaC\0\0\0\x22", 8);
        const QByteArray id3("ID3\x03\0\0\0\0\x0a\x00", 10);
        const QByteArray pack1("\x00\x00\x01\xba\x21\x00\x01\x00\x01\x80", 10);
        const QByteArray pack2("\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01", 10);
        const QByteArray notebook("---\ntitle: \"Survey\"\noutput: html_document\n---\n\n```{r}\nsummary(cars)\n```\n");
        const QByteArray archive = QByteArray("\x00\x02\x00\x00\x00\x40", 6) + "bg\\title.png" + QByteArray(300, '\0');
        const QByteArray compound = QByteArray("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8) + QByteArray(504, '\0');
        const QByteArray zip = QByteArray("PK\x03\x04\x14\x00", 6) + QByteArray(300, '\0');
        const QByteArray font("SplineFontDB: 3.2\nFontName: Sans\nFullName: Sans\n");
        QVERIFY(write("film.rmd", rmf + QByteArray(2048, '\x11')));
        QVERIFY(write("song.nsa", nsvf + QByteArray(2048, '\x11')));
        QVERIFY(write("stream.nsa", nsvs + QByteArray(2048, '\x11')));
        QVERIFY(write("song.fla", flac + QByteArray(2048, '\x11')));
        QVERIFY(write("tagged.fla", id3 + flac + QByteArray(2048, '\x11')));
        QVERIFY(write("intro.sfd", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Album.fla", flac + QByteArray(2048, '\x11')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.div", QByteArray("RIFF\0\x10\0\0AVI LIST", 16) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.m4e", QByteArray("\0\0\0\x18" "ftypisom", 12) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.hdv", QByteArray("\x47\x40\x00\x10", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.263", QByteArray("\x00\x00\x80\x02", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.rmj", rmf + QByteArray(2048, '\x11')));
        QVERIFY(write("song.aacp", QByteArray("\xff\xf1\x50\x80", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.dtswav", QByteArray("RIFF\0\x10\0\0WAVEfmt ", 16) + QByteArray(2048, '\x11')));
        // Notebooks, game archives, projects and fonts; past 16 MB too.
        QVERIFY(write("analysis.rmd", notebook));
        QVERIFY(write("arc.nsa", archive));
        QVERIFY(write("Banner.fla", compound));
        QVERIFY(write("Intro.fla", zip));
        QVERIFY(write("Sans.sfd", font));
        QVERIFY(writeBig("voice.nsa", archive));
        QVERIFY(writeBig("Game.fla", compound));
        QVERIFY(write("Cut.nsa", nsvf.left(3)));
        QVERIFY(write("Cut.rmd", rmf.left(5)));
        const QStringList media = {"Album.fla", "clip.263",  "clip.div",    "clip.hdv",   "clip.m4e",  "film.rmd",
                                   "intro.sfd", "song.aacp", "song.dtswav", "song.fla",   "song.nsa",  "song.rmj",
                                   "stream.nsa", "tagged.fla"};
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"analysis.rmd", "arc.nsa", "Banner.fla", "Intro.fla", "Sans.sfd", "voice.nsa",
                                 "Game.fla", "Cut.nsa", "Cut.rmd"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of each mark pinned.
        for (const char *name : {"rmd", "nsa", "fla", "sfd"})
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
        QVERIFY(media::headProvesMedia(QStringLiteral("rmd"), rmf));
        QVERIFY(media::headProvesMedia(QStringLiteral("rmd"), rmp));
        QVERIFY(media::headProvesMedia(QStringLiteral("rmd"), ra1));
        QVERIFY(media::headProvesMedia(QStringLiteral("nsa"), nsvf));
        QVERIFY(media::headProvesMedia(QStringLiteral("nsa"), nsvs));
        QVERIFY(media::headProvesMedia(QStringLiteral("fla"), flac));
        QVERIFY(media::headProvesMedia(QStringLiteral("fla"), id3 + flac));
        QVERIFY(media::headProvesMedia(QStringLiteral("sfd"), pack1));
        QVERIFY(media::headProvesMedia(QStringLiteral("sfd"), pack2));
        for (const char *name : {"rmd", "nsa", "fla", "sfd"})
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        QVERIFY(!media::headProvesMedia(QStringLiteral("rmd"), notebook));
        QVERIFY(!media::headProvesMedia(QStringLiteral("rmd"), rmf.left(5)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("nsa"), archive));
        QVERIFY(!media::headProvesMedia(QStringLiteral("nsa"), nsvf.left(3)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fla"), compound));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fla"), zip));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fla"), id3.left(9)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("sfd"), font));
        QVERIFY(!media::headProvesMedia(QStringLiteral("sfd"), QByteArray(1, '\0') + pack1));
        QVERIFY(!media::headProvesMedia(QStringLiteral("nsa"), flac));
        QVERIFY(!media::headProvesMedia(QStringLiteral("fla"), nsvf));
        QVERIFY(!media::headProvesMedia(QStringLiteral("rmd"), pack1));
        for (const QByteArray &mark : {rmf, rmp}) {
            for (int i = 0; i < 6; ++i) {
                QByteArray changed = mark;
                changed[i] = char(changed[i] ^ 0x01);
                QVERIFY2(!media::headProvesMedia(QStringLiteral("rmd"), changed), qPrintable(QString::number(i)));
            }
        }
        for (int i = 0; i < 4; ++i) {
            QByteArray changed = ra1;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("rmd"), changed), qPrintable(QString::number(i)));
        }
        for (const QByteArray &mark : {nsvf, nsvs}) {
            for (int i = 0; i < 4; ++i) {
                QByteArray changed = mark;
                changed[i] = char(changed[i] ^ 0x01);
                QVERIFY2(!media::headProvesMedia(QStringLiteral("nsa"), changed), qPrintable(QString::number(i)));
            }
        }
        for (int i = 0; i < 4; ++i) {
            QByteArray changed = flac;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("fla"), changed), qPrintable(QString::number(i)));
        }
        for (int i = 0; i < 3; ++i) {
            QByteArray changed = id3;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("fla"), changed), qPrintable(QString::number(i)));
        }
        for (const char version : {'\x00', '\x01', '\x05'}) {
            QByteArray changed = id3;
            changed[3] = version;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("fla"), changed), qPrintable(QString::number(version)));
        }
        for (int i = 0; i < 4; ++i) {
            QByteArray changed = pack1;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("sfd"), changed), qPrintable(QString::number(i)));
        }
        for (const char marker : {'\x00', '\x10', '\x30', '\x80', '\xc0'}) {
            QByteArray changed = pack1;
            changed[4] = marker;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("sfd"), changed), qPrintable(QString::number(uchar(marker))));
        }
        for (const char *name : {"div", "m4e", "hdv", "263", "rmj", "aacp", "dtswav"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The twentieth group (18 December 2026): Annodex (.anx) and SigmaTel's
    // Motion Video (.smv) share their names with HotDocs' answer files and
    // IBM i2 Analyst's Notebook's charts (XML), and with NIST Smokeview's
    // fire simulations and NuSMV's models (text). A folder lists such a
    // file only where the media's first bytes start it: an Ogg page
    // (.anx), a WAV (.smv); at any size, as an investigation's chart or a
    // big simulation passes 16 MB. Picked by hand, each is still tried.
    // The other new names (.evob, .webmv, .eb3, .truehd, .true-hd,
    // .dts-hd, .webma) are no other program's: listed at their name.
    void twentiethGroupIsListedAndProvedByItsHead()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        const QByteArray ogg("OggS\0\x02\0\0\0\0\0\0\0\0", 14);
        const QByteArray wav("RIFF\x24\x10\0\0WAVEfmt ", 16);
        const QByteArray answers("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                                 "<AnswerSet title=\"Client intake\" version=\"1.1\">\r\n</AnswerSet>\r\n");
        const QByteArray chart("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Chart IdReferenceLinking=\"true\">\n"
                               "<ChartItemCollection/>\n</Chart>\n");
        const QByteArray smokeview("TITLE\n Room fire test\n\nFDSVERSION\n FDS6.9.1-0-g889da6ae0-release\n\n"
                                   "NMESHES\n     1\n");
        const QByteArray nusmv("MODULE main\nVAR\n  turn : boolean;\nASSIGN\n  init(turn) := FALSE;\n");
        QVERIFY(write("talk.anx", ogg + QByteArray(2048, '\x11')));
        QVERIFY(write("MOVIE01.SMV", wav + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Lecture.anx", ogg + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("FILM02.smv", wav + QByteArray(2048, '\x11')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("FEATURE_1.EVOB", QByteArray("\x00\x00\x01\xba\x44", 5) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.webmv", QByteArray("\x1a\x45\xdf\xa3", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.eb3", QByteArray("\x0b\x77", 2) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.truehd", QByteArray(4, '\0') + QByteArray("\xf8\x72\x6f\xba", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.true-hd", QByteArray(4, '\0') + QByteArray("\xf8\x72\x6f\xba", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("film.dts-hd", QByteArray("\x7f\xfe\x80\x01", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.webma", QByteArray("\x1a\x45\xdf\xa3", 4) + QByteArray(2048, '\x11')));
        // Answer files, charts, simulations and models; past 16 MB too.
        QVERIFY(write("Client intake.anx", answers));
        QVERIFY(write("Network chart.anx", chart));
        QVERIFY(write("room_fire.smv", smokeview));
        QVERIFY(write("mutex.smv", nusmv));
        QVERIFY(writeBig("Case.anx", chart));
        QVERIFY(writeBig("tunnel.smv", smokeview));
        QVERIFY(write("Cut.anx", ogg.left(4)));
        QVERIFY(write("Cut.smv", wav.left(10)));
        const QStringList media = {"FEATURE_1.EVOB", "FILM02.smv", "Lecture.anx", "MOVIE01.SMV", "clip.webmv",
                                   "film.dts-hd", "film.eb3", "film.true-hd", "film.truehd", "song.webma",
                                   "talk.anx"};
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Client intake.anx", "Network chart.anx", "room_fire.smv", "mutex.smv", "Case.anx",
                                 "tunnel.smv", "Cut.anx", "Cut.smv"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of each mark pinned.
        for (const char *name : {"anx", "smv"}) {
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        }
        QVERIFY(media::headProvesMedia(QStringLiteral("anx"), ogg));
        QVERIFY(media::headProvesMedia(QStringLiteral("smv"), wav));
        QVERIFY(!media::headProvesMedia(QStringLiteral("anx"), answers));
        QVERIFY(!media::headProvesMedia(QStringLiteral("anx"), chart));
        QVERIFY(!media::headProvesMedia(QStringLiteral("smv"), smokeview));
        QVERIFY(!media::headProvesMedia(QStringLiteral("smv"), nusmv));
        QVERIFY(!media::headProvesMedia(QStringLiteral("anx"), ogg.left(5)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("smv"), wav.left(11)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("anx"), wav));
        QVERIFY(!media::headProvesMedia(QStringLiteral("smv"), ogg));
        for (int i = 0; i < 5; ++i) {
            QByteArray changed = ogg;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("anx"), changed), qPrintable(QString::number(i)));
        }
        // An Ogg page's header flags: 1, 2 and 4 (continued, first, last).
        for (const char flags : {'\x00', '\x01', '\x04', '\x07'}) {
            QByteArray changed = ogg;
            changed[5] = flags;
            QVERIFY2(media::headProvesMedia(QStringLiteral("anx"), changed), qPrintable(QString::number(flags)));
        }
        for (const char flags : {'\x08', '\x80', '\xff'}) {
            QByteArray changed = ogg;
            changed[5] = flags;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("anx"), changed), qPrintable(QString::number(uchar(flags))));
        }
        for (const int i : {0, 1, 2, 3, 8, 9, 10, 11}) {
            QByteArray changed = wav;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("smv"), changed), qPrintable(QString::number(i)));
        }
        for (const char *name : {"evob", "webmv", "eb3", "truehd", "true-hd", "dts-hd", "webma"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
    }

    // The twenty-first group (18 December 2026): raw Motion JPEG, MPEG
    // program streams and MPEG-1 under MPlayerX's (.mjp, .mpg2) and Apple's
    // (.m75) names, the Bitmap Brothers' JV films (.jv); MP3, Sun's µ-law
    // audio, IEC 61937 streams and ambisonic WAV under IINA's (.mpg3),
    // Apple's (.ulw), FFmpeg's (.spdif) and VLC's (.amb) names, Dreamcast
    // streams (.str) and Konami's XMD (.xmd). Many programs keep string
    // tables in .str files, µ-law with no header is .ulw too, synthesizers'
    // preset banks and renderers' lighting caches are .amb, plug-in packages
    // .mjp, games' data and disc images .xmd: a folder lists those only
    // where the media's first bytes start them ("Sega Stream" at byte 213,
    // ".snd" at 0, a WAV's header, a JPEG's FF D8 FF, "xmd" and its
    // counts), at any size; picked by hand, each is still tried.
    void twentyFirstGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.mjp", "Clip.MJP", "clip.mpg2", "clip.m75", "clip.jv"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.mpg3", "song.ulw", "song.spdif", "song.amb", "song.str", "Song.STR", "song.xmd"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        // A Dreamcast stream's header as offered_clips.py writes it:
        // channels, rate, codec, alignment, a zero, samples and their
        // multiplier, then "Sega Stream" at 213.
        QByteArray dcstr(213, '\0');
        const char counts[] = "\x02\0\0\0\x44\xac\0\0\x04\0\0\0\0\x04\0\0\0\0\0\0\x40\x1f\0\0\x01\0\0\0";
        dcstr.replace(0, 28, QByteArray(counts, 28));
        dcstr += "Sega Stream";
        dcstr += QByteArray(0x800 - dcstr.size(), '\0');
        const QByteArray snd(".snd\0\0\0\x18\xff\xff\xff\xff\0\0\0\x01\0\0\x1f\x40\0\0\0\x01", 24);
        const QByteArray textTable("STRINGTABLE\r\nBEGIN\r\n  IDS_OPEN \"Open\"\r\nEND\r\n");
        const QByteArray binaryTable = QByteArray("\x03\0\0\0\x10\0\0\0\x1c\0\0\0\x28\0\0\0", 16)
                                       + QByteArray("N\0e\0w\0 \0g\0a\0m\0e\0", 16) + QByteArray(300, '\0');
        const QByteArray rawMulaw = QByteArray("\xff\xf0\xe8\xf0\xff\x70\x68\x70", 8).repeated(500);
        QVERIFY(write("Theme.str", dcstr + QByteArray(2048, '\x11')));
        QVERIFY(write("Bell.ulw", snd + QByteArray(2048, '\xff')));
        QVERIFY(writeBig("Soundtrack.str", dcstr + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Meeting.ulw", snd + QByteArray(2048, '\xff')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.mjp", QByteArray("\xff\xd8\xff\xe0", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpg2", QByteArray("\x00\x00\x01\xba\x44", 5) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.m75", QByteArray("\x00\x00\x01\xba\x21", 5) + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.jv", QByteArray("JV00") + QByteArray(2048, '\x11')));
        QVERIFY(write("song.amb", QByteArray("RIFF\0\x10\0\0WAVEfmt ", 16) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.mpg3", QByteArray("\xff\xfb\x90\x64", 4) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.spdif", QByteArray("\x72\xf8\x1f\x4e\x01\x00", 6) + QByteArray(2048, '\x11')));
        QVERIFY(write("song.xmd", QByteArray("xmd\x01\x44\xac", 6) + QByteArray(2048, '\x11')));
        // String tables and headerless µ-law; past 16 MB too.
        QVERIFY(write("Menu.str", textTable));
        QVERIFY(write("english.str", binaryTable));
        QVERIFY(write("Beep.ulw", rawMulaw));
        QVERIFY(writeBig("strings.str", binaryTable));
        QVERIFY(writeBig("Call.ulw", rawMulaw));
        QVERIFY(write("Cut.str", dcstr.left(223)));
        QVERIFY(write("Cut.ulw", snd.left(3)));
        // The media under the three other names past 16 MB, and as a big
        // WAV is (RF64, its "ds64" chunk at 12).
        const QByteArray wav = QByteArray("RIFF\x24\x10\0\0WAVEfmt \x10\0\0\0\x01\0\x04\0\x80\xbb\0\0", 28)
                               + QByteArray(8, '\x11');
        const QByteArray rf64 = QByteArray("RF64\xff\xff\xff\xffWAVEds64\x1c\0\0\0", 20) + QByteArray(28, '\x11');
        const QByteArray jpeg("\xff\xd8\xff\xe0\0\x10JFIF\0", 11);
        const QByteArray xmd("xmd\x02\x44\xac\x00\x50\x01\x00", 10);
        QVERIFY(writeBig("Field recording.amb", wav + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Long field recording.amb", rf64 + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Camera.mjp", jpeg + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Stage.xmd", xmd + QByteArray(2048, '\x11')));
        // Other programs' files under them: a synthesizer's preset bank and
        // a renderer's lighting cache (.amb, binary; one a RIFF that is no
        // WAV), plug-in packages as XML and as INI text (.mjp), a game's
        // data and a disc image (.xmd), and one whose "xmd" has no
        // channels; the cache and the disc image past 16 MB.
        const QByteArray presetBank = QByteArray("RIFF\x00\x20\0\0PBNKhead", 16) + QByteArray(600, '\x40');
        const QByteArray lightCache = QByteArray("\x02\0\0\0\x00\x01\0\0", 8)
                                      + QByteArray("\x00\x00\x80\x3f\xcd\xcc\x4c\x3e", 8).repeated(80);
        const QByteArray pluginXml("<?xml version=\"1.0\"?>\r\n<package name=\"Reverb\" version=\"2.1\">\r\n"
                                   "  <file src=\"reverb.dll\"/>\r\n</package>\r\n");
        const QByteArray pluginIni("[Package]\r\nName=Reverb\r\nVersion=2.1\r\nFiles=reverb.dll\r\n");
        const QByteArray gameData = QByteArray("\x4b\x4f\x4e\x00\x10\x00\x00\x00", 8) + QByteArray(900, '\x5a');
        QByteArray discImage(0x8000, '\0');
        discImage += QByteArray("\x01" "CD001\x01\0", 8) + QByteArray(2040, '\x20');
        const QByteArray xmdNoChannels = QByteArray("xmd\x00\x44\xac\x00\x50\x01\x00", 10) + QByteArray(600, '\x11');
        QVERIFY(write("Pads.amb", presetBank));
        QVERIFY(writeBig("Scene.amb", lightCache));
        QVERIFY(write("Reverb.mjp", pluginXml));
        QVERIFY(write("Delay.mjp", pluginIni));
        QVERIFY(write("level1.xmd", gameData));
        QVERIFY(writeBig("Disc.xmd", discImage));
        QVERIFY(write("Empty.xmd", xmdNoChannels));
        const QStringList media = {"Bell.ulw",  "Camera.mjp", "Field recording.amb", "Long field recording.amb",
                                   "Meeting.ulw", "Soundtrack.str", "Stage.xmd", "Theme.str", "clip.jv",
                                   "clip.m75",  "clip.mjp",   "clip.mpg2", "song.amb", "song.mpg3",
                                   "song.spdif", "song.xmd"};
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Menu.str", "english.str", "Beep.ulw", "strings.str", "Call.ulw", "Cut.str", "Cut.ulw",
                                 "Pads.amb", "Scene.amb", "Reverb.mjp", "Delay.mjp", "level1.xmd", "Disc.xmd",
                                 "Empty.xmd"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of each mark pinned.
        for (const char *name : {"str", "ulw"})
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
        QVERIFY(media::headProvesMedia(QStringLiteral("str"), dcstr));
        QVERIFY(media::headProvesMedia(QStringLiteral("str"), dcstr.left(224)));
        QVERIFY(media::headProvesMedia(QStringLiteral("ulw"), snd));
        QVERIFY(media::headProvesMedia(QStringLiteral("ulw"), snd.left(4)));
        for (const char *name : {"str", "ulw"})
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        QVERIFY(!media::headProvesMedia(QStringLiteral("str"), dcstr.left(223)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("str"), textTable));
        QVERIFY(!media::headProvesMedia(QStringLiteral("str"), binaryTable));
        QVERIFY(!media::headProvesMedia(QStringLiteral("str"), QByteArray(1, '\0') + dcstr));
        QVERIFY(!media::headProvesMedia(QStringLiteral("str"), snd));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ulw"), snd.left(3)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ulw"), rawMulaw));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ulw"), QByteArray(1, '\0') + snd));
        QVERIFY(!media::headProvesMedia(QStringLiteral("ulw"), dcstr));
        for (int i = 213; i < 224; ++i) {
            QByteArray changed = dcstr;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("str"), changed), qPrintable(QString::number(i)));
        }
        for (int i = 0; i < 4; ++i) {
            QByteArray changed = snd;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("ulw"), changed), qPrintable(QString::number(i)));
        }
        for (const char *name : {"mpg2", "m75", "jv", "mpg3", "spdif"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);

        // .amb, .mjp and .xmd: each byte of each mark pinned.
        for (const char *name : {"amb", "mjp", "xmd"})
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
        QVERIFY(media::headProvesMedia(QStringLiteral("amb"), wav));
        QVERIFY(media::headProvesMedia(QStringLiteral("amb"), wav.left(33)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("amb"), wav.left(32)));
        QVERIFY(media::headProvesMedia(QStringLiteral("amb"), rf64));
        QByteArray rifx = wav, bw64 = rf64;
        rifx.replace(0, 4, "RIFX");
        bw64.replace(0, 4, "BW64");
        QVERIFY(media::headProvesMedia(QStringLiteral("amb"), rifx));
        QVERIFY(media::headProvesMedia(QStringLiteral("amb"), bw64));
        QByteArray rf64NoDs64 = rf64;
        rf64NoDs64.replace(12, 4, "fmt ");
        QVERIFY(!media::headProvesMedia(QStringLiteral("amb"), rf64NoDs64));
        for (const QByteArray &stranger : {presetBank, lightCache, pluginXml, gameData, xmd, QByteArray(jpeg + QByteArray(40, '\x11'))})
            QVERIFY(!media::headProvesMedia(QStringLiteral("amb"), stranger));
        for (int i : {0, 1, 2, 3, 8, 9, 10, 11}) {
            QByteArray changed = wav;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("amb"), changed), qPrintable(QString::number(i)));
        }
        for (int i = 12; i < 16; ++i) {
            QByteArray changed = rf64;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("amb"), changed), qPrintable(QString::number(i)));
        }

        QVERIFY(media::headProvesMedia(QStringLiteral("mjp"), jpeg));
        QVERIFY(media::headProvesMedia(QStringLiteral("mjp"), jpeg.left(3)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("mjp"), jpeg.left(2)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("mjp"), QByteArray(1, '\0') + jpeg));
        for (const QByteArray &stranger : {pluginXml, pluginIni, wav, xmd})
            QVERIFY(!media::headProvesMedia(QStringLiteral("mjp"), stranger));
        for (int i = 0; i < 3; ++i) {
            QByteArray changed = jpeg;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("mjp"), changed), qPrintable(QString::number(i)));
        }

        QVERIFY(media::headProvesMedia(QStringLiteral("xmd"), xmd));
        QByteArray mono = xmd;
        mono[3] = '\x01';
        QVERIFY(media::headProvesMedia(QStringLiteral("xmd"), mono));
        QVERIFY(!media::headProvesMedia(QStringLiteral("xmd"), xmd.left(9)));
        for (const char channels : {'\x00', '\x03', '\x10'}) {
            QByteArray changed = xmd;
            changed[3] = channels;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("xmd"), changed), qPrintable(QString::number(int(channels))));
        }
        QByteArray noRate = xmd, noSize = xmd;
        noRate.replace(4, 2, QByteArray(2, '\0'));
        noSize.replace(6, 4, QByteArray(4, '\0'));
        QVERIFY(!media::headProvesMedia(QStringLiteral("xmd"), noRate));
        QVERIFY(!media::headProvesMedia(QStringLiteral("xmd"), noSize));
        // Any one byte of the rate, or of the size, is enough.
        for (int i = 4; i < 10; ++i) {
            QByteArray one = i < 6 ? noRate : noSize;
            one[i] = '\x01';
            QVERIFY2(media::headProvesMedia(QStringLiteral("xmd"), one), qPrintable(QString::number(i)));
        }
        for (const QByteArray &stranger : {gameData, discImage, xmdNoChannels, wav, jpeg})
            QVERIFY(!media::headProvesMedia(QStringLiteral("xmd"), stranger));
        for (int i = 0; i < 3; ++i) {
            QByteArray changed = xmd;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("xmd"), changed), qPrintable(QString::number(i)));
        }
    }

    // The twenty-second group (18 December 2026): DVD-flavoured MPEG-2
    // program streams (.dvd), Silicon Graphics' movies (.mv, .movie),
    // Simbiosis Interactive's IMAX films (.imx), Youku's downloads (.kux);
    // Konami's MTAF (.mtaf), High Voltage's ALP (.pcm), Computerized Speech
    // Lab's speech files (.nsp), Xilam's DERF (.adp) and Ensoniq PARIS
    // under its other name (.paf). All but .kux and .mtaf are other
    // programs' names too (Nintendo Switch's packages are .nsp, raw sound
    // with no header .pcm, GameCube's headerless ADPCM .adp, Personal
    // Ancestral File's family trees .paf): a folder lists
    // those only where the media's first bytes start them, as FFmpeg probes
    // them, at any size; picked by hand, each is still tried.
    void twentySecondGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.dvd", "Clip.DVD", "clip.mv", "clip.movie", "clip.imx", "clip.kux"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"song.mtaf", "song.pcm", "song.nsp", "Song.NSP", "song.adp", "song.paf"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        // The heads as offered_clips.py and FFmpeg write them.
        const QByteArray dvd("\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01\x01\x89\xc3\xf8", 14);
        const QByteArray movi = QByteArray("MOVI\x00\x02", 6) + QByteArray(10, '\0')
                                + QByteArray("\x40\x2e\0\0\0\0\0\0", 8);
        const QByteArray imax("IMAX\x0a\0\0\0\x0a\0\x02\x01", 12);
        const QByteArray alp("ALP \x0c\0\0\0ADPCM\0\x02\0\x44\xac\0\0", 20);
        const QByteArray nsp("FORMDS16\x50\x77\x01\0HEDR", 16);
        const QByteArray derf("DERF\x02\0\0\0\x08\x07\x02\0", 12);
        const QByteArray paf = QByteArray(" paf\0\0\0\0\0\0\0\0\0\0\xac\x44\0\0\0\0\0\0\0\x02", 24);
        const QByteArray kux("KDK\0\0", 5);
        QByteArray mtaf(0x800, '\0');
        mtaf.replace(0, 4, "MTAF");
        mtaf.replace(0x40, 4, "HEAD");
        const QByteArray body(2048, '\x11');
        QVERIFY(write("clip.dvd", dvd + body));
        QVERIFY(write("clip.mv", movi + body));
        QVERIFY(write("clip.movie", movi + body));
        QVERIFY(write("clip.imx", imax + body));
        QVERIFY(write("song.pcm", alp + body));
        QVERIFY(write("song.nsp", nsp + body));
        QVERIFY(write("song.adp", derf + body));
        QVERIFY(write("song.paf", paf + body));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.kux", kux + body));
        QVERIFY(write("song.mtaf", mtaf + body));
        // The media past 16 MB.
        QVERIFY(writeBig("Film.dvd", dvd + body));
        QVERIFY(writeBig("Film.mv", movi + body));
        QVERIFY(writeBig("Film.movie", movi + body));
        QVERIFY(writeBig("Film.imx", imax + body));
        QVERIFY(writeBig("Long.pcm", alp + body));
        QVERIFY(writeBig("Long.nsp", nsp + body));
        QVERIFY(writeBig("Long.adp", derf + body));
        QVERIFY(writeBig("Long.paf", paf + body));
        // Other programs' files under the names, as others_files_folder.py
        // holds them: a Nintendo Switch package ("PFS0"; past 16 MB too, as
        // a game is gigabytes), raw 16-bit sound with no header, a
        // headerless GameCube ADPCM stream, a DERF with no channels, a
        // disc's own data, shell renames, a screenplay, a "MOVI" of a
        // version FFmpeg doesn't read, another program's binary data,
        // Personal Ancestral File's family tree; each past 16 MB too.
        const QByteArray switchPackage = QByteArray("PFS0\x02\0\0\0\x40\0\0\0\0\0\0\0", 16) + QByteArray(0x200, '\0');
        QByteArray rawPcm;
        for (int i = 0; i < 4000; ++i) {
            const qint16 v = qint16(8000 * std::sin(i / 7.0));
            rawPcm += char(v & 0xff);
            rawPcm += char((v >> 8) & 0xff);
        }
        const QByteArray dtk = QByteArray("\x22\x00\x22\x00", 4) + QByteArray("\x31\x13\x0f\xf0", 4).repeated(2000);
        const QByteArray derfNoChannels = QByteArray("DERF\0\0\0\0\0\x10\0\0", 12) + QByteArray(1200, '\x81');
        const QByteArray discData = QByteArray("DVDVIDEO-VMG") + QByteArray(0x2000, '\0');
        const QByteArray renames("mv old_name.txt new_name.txt\nmv draft.doc final.doc\n");
        const QByteArray screenplay("INT. KITCHEN - NIGHT\n\nA kettle boils. ANNA reads at the table.\n");
        const QByteArray moviVersion3 = QByteArray("MOVI\x00\x03", 6) + QByteArray(600, '\0');
        const QByteArray otherImx = QByteArray("IMX\x01\x07\0\0\0\0\x02\0\0\x01\x02", 14) + QByteArray(900, '\x5a');
        const QByteArray familyTree = QByteArray("PAF5\x00\x02\0\0", 8) + QByteArray(1200, '\x20');
        QVERIFY(write("Game.nsp", switchPackage));
        QVERIFY(writeBig("Big game.nsp", switchPackage));
        QVERIFY(write("Voice.pcm", rawPcm));
        QVERIFY(writeBig("Long voice.pcm", rawPcm));
        QVERIFY(write("Track.adp", dtk));
        QVERIFY(write("Silent.adp", derfNoChannels));
        QVERIFY(write("Menu.dvd", discData));
        QVERIFY(write("rename.mv", renames));
        QVERIFY(write("Scene.movie", screenplay));
        QVERIFY(write("Old.mv", moviVersion3));
        QVERIFY(write("Level.imx", otherImx));
        QVERIFY(write("Family.paf", familyTree));
        QVERIFY(write("Cut.paf", paf.left(23)));
        // And under each name past 16 MB, where a file under another
        // shared name is taken at its name unread.
        QVERIFY(writeBig("Big menu.dvd", discData));
        QVERIFY(writeBig("Big rename.mv", renames));
        QVERIFY(writeBig("Big scene.movie", screenplay));
        QVERIFY(writeBig("Big level.imx", otherImx));
        QVERIFY(writeBig("Big track.adp", dtk));
        QVERIFY(writeBig("Big family.paf", familyTree));
        const QStringList media = {"Film.dvd",  "Film.imx", "Film.movie", "Film.mv",   "Long.adp",  "Long.nsp",
                                   "Long.paf",  "Long.pcm", "clip.dvd",   "clip.imx",  "clip.kux",  "clip.movie",
                                   "clip.mv",   "song.adp", "song.mtaf",  "song.nsp",  "song.paf",  "song.pcm"};
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"Game.nsp", "Big game.nsp", "Voice.pcm", "Long voice.pcm", "Track.adp", "Silent.adp",
                                 "Menu.dvd", "rename.mv", "Scene.movie", "Old.mv", "Level.imx", "Family.paf",
                                 "Cut.paf", "Big menu.dvd", "Big rename.mv", "Big scene.movie", "Big level.imx",
                                 "Big track.adp", "Big family.paf"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of each mark pinned.
        for (const char *name : {"dvd", "mv", "movie", "imx", "pcm", "nsp", "adp", "paf"})
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
        for (const char *name : {"kux", "mtaf"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);
        const QList<QPair<const char *, QByteArray>> heads = {
            {"dvd", dvd}, {"mv", movi}, {"movie", movi}, {"imx", imax},
            {"pcm", alp}, {"nsp", nsp}, {"adp", derf},   {"paf", paf}};
        // How many first bytes are the mark under each name.
        const QHash<QString, int> marks = {{"dvd", 4}, {"mv", 6},  {"movie", 6}, {"imx", 4},
                                           {"pcm", 14}, {"nsp", 8}, {"adp", 8},  {"paf", 12}};
        const QList<QByteArray> strangers = {switchPackage, rawPcm,   dtk,         derfNoChannels, discData,
                                             renames,       screenplay, moviVersion3, otherImx,     familyTree,
                                             kux,           mtaf};
        for (const auto &[name, head] : heads) {
            const QString suffix = QLatin1String(name);
            QVERIFY2(media::headProvesMedia(suffix, head), name);
            QVERIFY2(!media::headProvesMedia(suffix, {}), name);
            QVERIFY2(!media::headProvesMedia(suffix, QByteArray(1, '\0') + head), name);
            QVERIFY2(!media::headProvesMedia(suffix, head.left(marks.value(suffix) - 1)), name);
            for (int i = 0; i < marks.value(suffix); ++i) {
                QByteArray changed = head;
                changed[i] = char(changed[i] ^ 0x01);
                QVERIFY2(!media::headProvesMedia(suffix, changed), qPrintable(suffix + QString::number(i)));
            }
            for (const QByteArray &stranger : strangers)
                QVERIFY2(!media::headProvesMedia(suffix, stranger), name);
            // Each other name's media is no proof under this one (.mv and
            // .movie are the same films).
            for (const auto &[other, otherHead] : heads) {
                if (otherHead != head)
                    QVERIFY2(!media::headProvesMedia(suffix, otherHead), qPrintable(suffix + QLatin1Char(' ') + other));
            }
        }

        // .dvd: MPEG-2's pack marker ('01') or MPEG-1's ('0010'), as .ps.
        QByteArray mpeg1 = dvd;
        mpeg1[4] = '\x21';
        QVERIFY(media::headProvesMedia(QStringLiteral("dvd"), mpeg1));
        for (char b : {'\x00', '\x80', '\xc4', '\x11'}) {
            QByteArray changed = dvd;
            changed[4] = b;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("dvd"), changed), qPrintable(QString::number(uchar(b))));
        }
        QVERIFY(!media::headProvesMedia(QStringLiteral("dvd"), dvd.left(4)));
        // .mv and .movie: versions 0 to 2, not 3 or past 255.
        for (char version : {'\x00', '\x01', '\x02'}) {
            QByteArray v = movi;
            v[5] = version;
            QVERIFY(media::headProvesMedia(QStringLiteral("mv"), v));
            QVERIFY(media::headProvesMedia(QStringLiteral("movie"), v));
        }
        QByteArray past255 = movi;
        past255[4] = '\x01';
        QVERIFY(!media::headProvesMedia(QStringLiteral("mv"), past255));
        QVERIFY(!media::headProvesMedia(QStringLiteral("mv"), moviVersion3));
        // .imx: a frame count and a rate that aren't 0 (any byte of each
        // will do), then 02 01.
        for (int i : {4, 5, 6, 7, 8, 9}) {
            QByteArray zero = imax;
            zero.replace(i < 8 ? 4 : 8, i < 8 ? 4 : 2, QByteArray(i < 8 ? 4 : 2, '\0'));
            QVERIFY2(!media::headProvesMedia(QStringLiteral("imx"), zero), qPrintable(QString::number(i)));
            zero[i] = '\x01';
            QVERIFY2(media::headProvesMedia(QStringLiteral("imx"), zero), qPrintable(QString::number(i)));
        }
        for (int i : {10, 11}) {
            QByteArray changed = imax;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("imx"), changed), qPrintable(QString::number(i)));
        }
        QVERIFY(!media::headProvesMedia(QStringLiteral("imx"), imax.left(11)));
        // .pcm: a header of 8 or 12 bytes, "ADPCM" and its zero.
        QByteArray eight = alp;
        eight[4] = '\x08';
        QVERIFY(media::headProvesMedia(QStringLiteral("pcm"), eight));
        for (int size : {0, 4, 10, 16, 8 + 256, 12 + 65536}) {
            QByteArray changed = alp;
            changed.replace(4, 4, QByteArray::fromRawData(reinterpret_cast<const char *>(&size), 4));
            QVERIFY2(!media::headProvesMedia(QStringLiteral("pcm"), changed), qPrintable(QString::number(size)));
        }
        // .adp: 1 or 2 channels.
        QByteArray mono = derf;
        mono[4] = '\x01';
        QVERIFY(media::headProvesMedia(QStringLiteral("adp"), mono));
        for (int channels : {0, 3, 2 + 256}) {
            QByteArray changed = derf;
            changed.replace(4, 4, QByteArray::fromRawData(reinterpret_cast<const char *>(&channels), 4));
            QVERIFY2(!media::headProvesMedia(QStringLiteral("adp"), changed), qPrintable(QString::number(channels)));
        }
        // .paf: "fap " with 1 (little-endian) or " paf" with 0 (big-endian)
        // at byte 8, a zero at 4, a rate and a channel count that aren't 0
        // (any byte of each will do), as offered_clips.py's .fap and .paf.
        QByteArray little = QByteArray("fap \0\0\0\0\x01\0\0\0\x44\xac\0\0\0\0\0\0\x01\0\0\0", 24);
        QVERIFY(media::headProvesMedia(QStringLiteral("paf"), little));
        QVERIFY(!media::headProvesMedia(QStringLiteral("paf"), little.left(23)));
        for (int i : {4, 5, 6, 7, 8, 9, 10, 11}) {
            for (QByteArray changed : {paf, little}) {
                changed[i] = char(changed[i] ^ (i == 8 ? 0x03 : 0x01));
                QVERIFY2(!media::headProvesMedia(QStringLiteral("paf"), changed), qPrintable(QString::number(i)));
            }
        }
        QByteArray swapped = paf;   // " paf" with little-endian's 1
        swapped[8] = '\x01';
        QVERIFY(!media::headProvesMedia(QStringLiteral("paf"), swapped));
        for (int i : {12, 13, 14, 15, 20, 21, 22, 23}) {
            QByteArray zero = paf;
            zero.replace(i < 16 ? 12 : 20, 4, QByteArray(4, '\0'));
            QVERIFY2(!media::headProvesMedia(QStringLiteral("paf"), zero), qPrintable(QString::number(i)));
            zero[i] = '\x01';
            QVERIFY2(media::headProvesMedia(QStringLiteral("paf"), zero), qPrintable(QString::number(i)));
        }
    }

    // The twenty-third group (18 December 2026): MPEG-1, 3GPP, MP4 and
    // MPEG-TS under QuickTime Player's and Windows Media Player's (.m1s,
    // .mpm), Android's (.mpv1, .mp1v), Apple's (.sdv), GOM Player's and
    // PotPlayer's (.lmp4) and K-Lite's (.tps) names; Apple's Voice Memos
    // (.qta), AIFF as QuickTime and iTunes name an audio CD's track (.cdda)
    // and MP3 as QuickTime names it (.swa). Mach3's CNC macros are .m1s
    // too, Max Payne's mod packages .mpm, LibreOffice's gallery views .sdv,
    // Clarion's TopSpeed databases, Topcon receivers' logs and
    // TexturePacker's projects .tps, a "qtar" archive .qta, ACDSee's and
    // Scrapbook Factory's albums .swa, and a disc tool and a driver
    // installer register .cdda and .lmp4: a folder lists those only where
    // the media's first bytes start them (a pack header or a sequence
    // header, "ftyp" with a film's brand, three TS packets, "FORM" and
    // "AIFF", an ID3 tag or MP3 frames, Shockwave Audio's head with MP3
    // frames after it), at any size, as a mod package, a database or raw CD
    // audio passes 16 MB; picked by hand, each is still tried.
    void twentyThirdGroupIsListedAndProvedByItsHead()
    {
        for (const char *name : {"clip.m1s", "Clip.M1S", "clip.mpm", "clip.mpv1", "clip.mp1v", "clip.sdv",
                                 "clip.lmp4", "clip.tps", "CLIP.TPS"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
        }
        for (const char *name : {"New Recording.qta", "Track 01.cdda", "song.swa", "SONG.SWA"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto writeBig = [&](const char *name, const QByteArray &head) {
            QFile f(dir.filePath(QLatin1String(name)));
            return f.open(QIODevice::WriteOnly) && f.write(head) == head.size() && f.resize(40 * 1024 * 1024);
        };
        // MPEG-1's and MPEG-2's pack headers, MPEG video's sequence header,
        // 3GPP's and MP4's first boxes, MPEG-TS's packets (188 bytes, and
        // 192 with a time stamp before each), AIFF's and AIFF-C's heads.
        const QByteArray pack1("\x00\x00\x01\xba\x21\x00\x01\x00\x01\x80\x00\x01", 12);
        const QByteArray pack2("\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01\x01\x89\xc3\xf8", 14);
        const QByteArray sequence("\x00\x00\x01\xb3\x14\x00\xb4\x13", 8);
        const QByteArray gpp("\0\0\0\x18" "ftyp3gp5\0\0\x02\0" "3gp5isom", 24);
        const QByteArray mp4("\0\0\0\x18" "ftypisom\0\0\x02\0" "isomiso2", 24);
        QByteArray ts(400, '\xff'), m2ts(420, '\xff');
        for (const int i : {0, 188, 376})
            ts[i] = '\x47';
        for (const int i : {4, 196, 388})
            m2ts[i] = '\x47';
        const QByteArray aiff("FORM\0\0\x10\x2e" "AIFFCOMM", 16);
        const QByteArray aifc("FORM\0\0\x10\x2e" "AIFCFVER", 16);
        QVERIFY(write("Talk.mpm", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(write("Old.mpm", pack2 + QByteArray(2048, '\x11')));
        QVERIFY(write("Intro.mpm", sequence + QByteArray(2048, '\x11')));
        QVERIFY(write("Phone.sdv", gpp + QByteArray(2048, '\x11')));
        QVERIFY(write("Holiday.lmp4", mp4 + QByteArray(2048, '\x11')));
        QVERIFY(write("Concert.tps", ts + QByteArray(2048, '\x11')));
        QVERIFY(write("Camera.tps", m2ts + QByteArray(2048, '\x11')));
        QVERIFY(write("Track 01.cdda", aiff + QByteArray(2048, '\x11')));
        QVERIFY(write("Track 02.cdda", aifc + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Lecture.mpm", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Party.sdv", gpp + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Film.lmp4", mp4 + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Match.tps", ts + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Album.cdda", aiff + QByteArray(2048, '\x11')));
        // Names no other program is known to use: listed at their name.
        QVERIFY(write("clip.m1s", pack1 + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mpv1", sequence + QByteArray(2048, '\x11')));
        QVERIFY(write("clip.mp1v", pack1 + QByteArray(2048, '\x11')));
        // Apple's QuickTime audio as Voice Memos starts it; MP3 as frames
        // (MPEG-1 layer III, 128 kb/s, 44.1 kHz: 417 bytes each), after an
        // ID3v2 tag, and after Director's Shockwave Audio head.
        const QByteArray qta("\0\0\0\x14" "ftypqt  \0\0\0\0" "qt  ", 20);
        const QByteArray frames = (QByteArray("\xff\xfb\x90\x64", 4) + QByteArray(413, '\x11')).repeated(4);
        const QByteArray id3 = QByteArray("ID3\x04\0\0\0\0\x02\x00", 10) + QByteArray(256, '\0');
        const QByteArray shockwave = QByteArray("\x00\x00\x01\x40\x00\x00\x00\x03\x00\x00" "MACRZ", 15)
                                     + QByteArray(320 - 15, '\0');
        QVERIFY(write("New Recording.qta", qta + QByteArray(2048, '\x11')));
        QVERIFY(writeBig("Long recording.qta", qta + QByteArray(2048, '\x11')));
        QVERIFY(write("song.swa", frames));
        QVERIFY(write("Tagged.swa", id3 + frames));
        QVERIFY(write("Loop.swa", shockwave + frames));
        QVERIFY(writeBig("Podcast.swa", id3 + frames));
        // Other programs' files under the shared names, as their formats
        // start: a Mach3 macro (.m1s, text), a Max Payne mod package (.mpm,
        // "RAS"), a web page (.mpm), a LibreOffice gallery view (.sdv, OLE2)
        // and its settings as XML, a TopSpeed database (.tps, "tOpS" at 14),
        // a Topcon receiver's log, a TexturePacker project (XML) and an R
        // script (.tps), boxes as QuickTime's files start before "ftyp",
        // which no MP4 under .lmp4 does, an HEIF photo's "ftyp" (.sdv), raw
        // CD audio with no header (.cdda), a pack header with no MPEG
        // marker bits and cut heads; the mod package, the gallery view, the
        // database, the log, the boxes and the CD audio past 16 MB too.
        const QByteArray macro("' M6 tool change\r\nSub Main()\r\n  DoSpinStop()\r\n  Code \"G00 Z1.0\"\r\nEnd Sub\r\nMain\r\n");
        const QByteArray mod = QByteArray("RAS\0", 4) + QByteArray("\x5a\x01\x00\x00", 4) + QByteArray(600, '\x33');
        const QByteArray page("<html>\r\n<head><title>Start</title></head>\r\n<body>Welcome</body>\r\n</html>\r\n");
        const QByteArray ole = QByteArray("\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8) + QByteArray(16, '\0')
                               + QByteArray("\x3e\0\x03\0\xfe\xff\x09\0", 8) + QByteArray(600, '\0');
        const QByteArray settings("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                                  "<oor:items xmlns:oor=\"http://openoffice.org/2001/registry\">\n</oor:items>\n");
        const QByteArray database = QByteArray(4, '\0') + QByteArray("\x00\x02", 2) + QByteArray(8, '\0')
                                    + QByteArray("tOpS\0\0", 6) + QByteArray(600, '\x47');
        const QByteArray receiverLog = QByteArray("JP055RLOGF JPS 0612 ") + QByteArray(600, '\x47');
        const QByteArray project("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<data version=\"1.0\">\n"
                                 "<struct type=\"Settings\">\n</struct>\n</data>\n");
        const QByteArray script("# Tinn-R\nlibrary(stats)\nx <- rnorm(100)\nsummary(x)\n");
        const QByteArray moovFirst = QByteArray("\0\0\x01\0" "moov\0\0\0\x6c" "mvhd", 16) + QByteArray(600, '\0');
        const QByteArray photo("\0\0\0\x18" "ftypheic\0\0\0\0" "mif1heic", 24);
        const QByteArray rawAudio = QByteArray("\x00\x10\x00\x10\xf0\xef\xf0\xef", 8).repeated(600);
        const QByteArray badPack("\x00\x00\x01\xba\x00\x00\x01\x00\x01\x80\x00\x01", 12);
        // Bytes as random as an album's or a GPS program's binary file.
        QByteArray noise(4096, '\0');
        quint32 seed = 1402;
        for (char &c : noise) {
            seed = seed * 1664525u + 1013904223u;
            c = char(seed >> 24);
        }
        noise[0] = '\x52';
        // A "qtar" archive (tar: a file's name, then "ustar" at 257).
        const QByteArray tar = QByteArray("Recording.m4a").leftJustified(100, '\0') + QByteArray("0000644\0", 8)
                               + QByteArray(148, '\0') + QByteArray("ustar\x00" "00", 8) + QByteArray(255, '\0')
                               + noise.left(1024);
        QVERIFY(write("M6Start.m1s", macro));
        // Four in five .m1s files filext.com has seen are of no format it
        // knows: read at any size too.
        QVERIFY(writeBig("Unknown.m1s", macro));
        QVERIFY(write("Small mod.mpm", mod));
        QVERIFY(writeBig("Mod.mpm", mod));
        QVERIFY(write("Start.mpm", page));
        QVERIFY(write("Gallery.sdv", ole));
        QVERIFY(writeBig("Big gallery.sdv", ole));
        // Two in five .sdv files filext.com has seen start 19 00, 5 to 620 MB,
        // of a program it doesn't name: no 3GPP film.
        QVERIFY(writeBig("Unknown.sdv", QByteArray("\x19\x00\x00\x00", 4) + QByteArray(600, '\x10')));
        QVERIFY(write("Customers.tps", database));
        QVERIFY(writeBig("Orders.tps", database));
        QVERIFY(write("log0612a.tps", receiverLog));
        QVERIFY(writeBig("log0613a.tps", receiverLog));
        QVERIFY(write("sprites.tps", project));
        QVERIFY(writeBig("Big unknown.lmp4", moovFirst));
        QVERIFY(write("Bad pack.mpm", badPack + QByteArray(2048, '\x11')));
        QVERIFY(write("Setup.sdv", settings));
        QVERIFY(write("Photo.sdv", photo + QByteArray(2048, '\x11')));
        QVERIFY(write("analysis.tps", script));
        QVERIFY(write("Unknown.lmp4", moovFirst));
        QVERIFY(write("Track 03.cdda", rawAudio));
        QVERIFY(writeBig("Raw track.cdda", rawAudio));
        QVERIFY(write("Cut.tps", ts.left(376)));
        QVERIFY(write("Cut.cdda", aiff.left(11)));
        QVERIFY(write("album.swa", noise));
        QVERIFY(writeBig("Big album.swa", noise));
        QVERIFY(write("Silent loop.swa", shockwave + noise));
        QVERIFY(write("One frame.swa", frames.left(417) + QByteArray(2048, '\x11')));
        QVERIFY(write("Backup.qta", tar));
        QVERIFY(writeBig("Big backup.qta", tar));
        const QStringList media = {"Album.cdda", "Camera.tps", "Concert.tps", "Film.lmp4", "Holiday.lmp4",
                                   "Intro.mpm", "Lecture.mpm", "Long recording.qta", "Loop.swa", "Match.tps",
                                   "New Recording.qta", "Old.mpm", "Party.sdv", "Phone.sdv", "Podcast.swa",
                                   "Tagged.swa", "Talk.mpm", "Track 01.cdda", "Track 02.cdda",
                                   "clip.m1s", "clip.mp1v", "clip.mpv1", "song.swa"};
        QStringList expanded = relative(dir.path(), media::expandPaths({dir.path()}));
        expanded.sort();
        QCOMPARE(expanded, media);
        QStringList scanned;
        media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        scanned = relative(dir.path(), scanned);
        scanned.sort();
        QCOMPARE(scanned, media);

        // Picked by hand, each is still tried.
        for (const char *name : {"M6Start.m1s", "Unknown.m1s", "Small mod.mpm", "Mod.mpm", "Start.mpm", "Bad pack.mpm",
                                 "Gallery.sdv", "Big gallery.sdv", "Unknown.sdv", "Setup.sdv", "Photo.sdv", "Customers.tps",
                                 "Orders.tps", "log0612a.tps", "log0613a.tps", "sprites.tps", "analysis.tps",
                                 "Unknown.lmp4", "Big unknown.lmp4", "Track 03.cdda", "Raw track.cdda",
                                 "Cut.tps", "Cut.cdda", "album.swa", "Big album.swa", "Silent loop.swa",
                                 "One frame.swa", "Backup.qta", "Big backup.qta"}) {
            const QString path = dir.filePath(QLatin1String(name));
            QCOMPARE(media::expandPaths({path}), QStringList{path});
        }

        // The names, and the heads: each byte of each mark pinned.
        for (const char *name : {"m1s", "mpm", "sdv", "lmp4", "tps", "cdda", "qta", "swa"}) {
            QVERIFY2(media::isProvedByItsHead(QLatin1String(name)), name);
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), {}), name);
        }
        for (const char *name : {"mpv1", "mp1v"})
            QVERIFY2(!media::isProvedByItsHead(QLatin1String(name)), name);

        for (const QByteArray &head : {pack1, pack2, sequence}) {
            QVERIFY(media::headProvesMedia(QStringLiteral("mpm"), head));
            QVERIFY(media::headProvesMedia(QStringLiteral("m1s"), head));
        }
        for (const QByteArray &stranger : {macro, badPack, pack1.left(4), sequence.left(3), ts, mp4})
            QVERIFY(!media::headProvesMedia(QStringLiteral("m1s"), stranger));
        // The sequence header alone proves .m1s and .mpm only, not .ps or .sfd.
        QVERIFY(!media::headProvesMedia(QStringLiteral("ps"), sequence));
        QVERIFY(!media::headProvesMedia(QStringLiteral("sfd"), sequence));
        for (const QByteArray &stranger : {mod, page, badPack, pack1.left(4), sequence.left(3), ts, mp4})
            QVERIFY(!media::headProvesMedia(QStringLiteral("mpm"), stranger));
        for (const char *name : {"m1s", "mpm"}) {
            for (int i = 0; i < 4; ++i) {
                for (const QByteArray &mark : {pack1, sequence}) {
                    QByteArray changed = mark;
                    changed[i] = char(changed[i] ^ 0x01);
                    QVERIFY2(!media::headProvesMedia(QLatin1String(name), changed), qPrintable(QString::number(i)));
                }
            }
            // Another start code where a sequence header's is: a picture's, a
            // group's, a system header's.
            for (const char code : {'\x00', '\xb8', '\xbb', '\xb2'}) {
                QByteArray changed = sequence;
                changed[3] = code;
                QVERIFY2(!media::headProvesMedia(QLatin1String(name), changed), qPrintable(QString::number(uchar(code))));
            }
        }

        for (const char *name : {"sdv", "lmp4"}) {
            QVERIFY2(media::headProvesMedia(QLatin1String(name), gpp), name);
            QVERIFY2(media::headProvesMedia(QLatin1String(name), mp4), name);
            QVERIFY2(media::headProvesMedia(QLatin1String(name), mp4.left(12)), name);
            QVERIFY2(!media::headProvesMedia(QLatin1String(name), mp4.left(11)), name);
            for (const QByteArray &stranger : {ole, settings, photo, moovFirst, ts, aiff, QByteArray(QByteArray(1, '\0') + mp4)})
                QVERIFY2(!media::headProvesMedia(QLatin1String(name), stranger), name);
            for (int i = 4; i < 8; ++i) {
                QByteArray changed = mp4;
                changed[i] = char(changed[i] ^ 0x01);
                QVERIFY2(!media::headProvesMedia(QLatin1String(name), changed), qPrintable(QString::number(i)));
            }
        }

        QVERIFY(media::headProvesMedia(QStringLiteral("tps"), ts));
        QVERIFY(media::headProvesMedia(QStringLiteral("tps"), ts.left(377)));
        QVERIFY(media::headProvesMedia(QStringLiteral("tps"), m2ts));
        QVERIFY(!media::headProvesMedia(QStringLiteral("tps"), ts.left(376)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("tps"), m2ts.left(388)));
        for (const QByteArray &stranger : {database, receiverLog, project, script, pack1, mp4, QByteArray(QByteArray(1, '\0') + ts)})
            QVERIFY(!media::headProvesMedia(QStringLiteral("tps"), stranger));
        for (const int i : {0, 188, 376}) {
            QByteArray changed = ts;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("tps"), changed), qPrintable(QString::number(i)));
        }
        for (const int i : {4, 196, 388}) {
            QByteArray changed = m2ts;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("tps"), changed), qPrintable(QString::number(i)));
        }

        QVERIFY(media::headProvesMedia(QStringLiteral("cdda"), aiff));
        QVERIFY(media::headProvesMedia(QStringLiteral("cdda"), aifc));
        QVERIFY(media::headProvesMedia(QStringLiteral("cdda"), aiff.left(12)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("cdda"), aiff.left(11)));
        const QByteArray wav("RIFF\x24\x10\0\0WAVEfmt ", 16);
        for (const QByteArray &stranger : {rawAudio, wav, QByteArray(QByteArray(1, '\0') + aiff)})
            QVERIFY(!media::headProvesMedia(QStringLiteral("cdda"), stranger));
        for (const int i : {0, 1, 2, 3, 8, 9, 10, 11}) {
            QByteArray changed = aiff;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("cdda"), changed), qPrintable(QString::number(i)));
        }

        QVERIFY(media::headProvesMedia(QStringLiteral("qta"), qta));
        QVERIFY(media::headProvesMedia(QStringLiteral("qta"), qta.left(12)));
        QVERIFY(!media::headProvesMedia(QStringLiteral("qta"), qta.left(11)));
        for (const QByteArray &stranger : {tar, noise, photo, moovFirst, frames, QByteArray(QByteArray(1, '\0') + qta)})
            QVERIFY(!media::headProvesMedia(QStringLiteral("qta"), stranger));
        for (int i = 4; i < 8; ++i) {
            QByteArray changed = qta;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("qta"), changed), qPrintable(QString::number(i)));
        }

        // .swa: MP3 frames from the start (two at least, alike), an ID3v2
        // tag of version 2 to 4, or Director's head with frames after it,
        // wherever they start.
        QVERIFY(media::headProvesMedia(QStringLiteral("swa"), frames));
        QVERIFY(media::headProvesMedia(QStringLiteral("swa"), id3));
        QVERIFY(media::headProvesMedia(QStringLiteral("swa"), QByteArray(shockwave + frames)));
        QVERIFY(media::headProvesMedia(QStringLiteral("swa"), QByteArray(shockwave.left(100) + frames)));
        QVERIFY(media::headProvesMedia(QStringLiteral("swa"), QByteArray(shockwave + frames).left(media::kProvedNameSniffBytes)));
        for (const QByteArray &stranger : {noise, shockwave, QByteArray(shockwave + noise), QByteArray(frames.left(417) + noise),
                                           QByteArray(shockwave + frames.left(417) + noise), tar, qta, aiff, page,
                                           QByteArray(QByteArray(1, '\0') + frames),
                                           QByteArray(QByteArray(1, '\0') + shockwave + frames)})
            QVERIFY(!media::headProvesMedia(QStringLiteral("swa"), stranger));
        for (const char version : {'\x01', '\x05'}) {
            QByteArray changed = id3;
            changed[3] = version;
            QVERIFY2(!media::headProvesMedia(QStringLiteral("swa"), changed), qPrintable(QString::number(version)));
        }
        for (int i = 0; i < 3; ++i) {
            QByteArray changed = id3;
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("swa"), changed), qPrintable(QString::number(i)));
        }
        for (int i = 0; i < 8; ++i) {
            QByteArray changed = QByteArray(shockwave + frames);
            changed[i] = char(changed[i] ^ 0x01);
            QVERIFY2(!media::headProvesMedia(QStringLiteral("swa"), changed), qPrintable(QString::number(i)));
        }
        // The second frame where the first ends, alike: one byte off, or
        // another sample rate, and it is no MP3.
        QVERIFY(!media::headProvesMedia(QStringLiteral("swa"), QByteArray(frames.left(417) + QByteArray(1, '\0') + frames.mid(417))));
        QByteArray otherRate = frames;
        otherRate[417 + 2] = '\x94';
        QVERIFY(!media::headProvesMedia(QStringLiteral("swa"), otherRate));
    }

    // Raw G.722 (.722) has no header: it is told by the low band codes
    // its encoders never write (0 to 3, a byte's low six bits), at most one
    // byte in 256, in its head and 31 more stretches of 1468 bytes evenly
    // spread to its end. A split archive's part that is a raw film's or a
    // screenshot's bytes can fit in long flat stretches; read in fewer
    // places, about one such part in 7 was listed and played as noise.
    // Each stretch, the threshold and which bits are the code are pinned
    // here: a guard that reads fewer stretches, allows twice as many codes
    // or masks other bits lets one of these files through.
    void g722IsToldByItsCodesThroughToItsEnd()
    {
        QFile tone(QStringLiteral(VP_TEST_DATA_DIR "/tone_quiet_start.722"));
        QVERIFY(tone.open(QIODevice::ReadOnly));
        const QByteArray call = tone.readAll();
        constexpr int stretches = 32;
        constexpr int stretch = media::kProvedNameSniffBytes;
        QCOMPARE(stretch, 1468);
        const QByteArray good = call.repeated(stretches * 4096 / call.size() + 1).left(stretches * 4096);
        const auto later = [](const QByteArray &bytes) {
            QBuffer buffer;
            buffer.setData(bytes);
            return buffer.open(QIODevice::ReadOnly) && media::laterBlocksProveMedia(QStringLiteral("722"), buffer);
        };
        QVERIFY(media::headProvesMedia(QStringLiteral("722"), good.left(stretch)));
        QVERIFY(later(good));
        // Bytes as random as an archive's in one stretch alone: left out,
        // whichever stretch it is.
        QByteArray noise(stretch, '\0');
        quint32 seed = 722;
        for (char &c : noise) {
            seed = seed * 1664525u + 1013904223u;
            c = char(seed >> 24);
        }
        QVERIFY(!media::headProvesMedia(QStringLiteral("722"), QByteArray(good).replace(0, stretch, noise).left(stretch)));
        for (int i = 1; i < stretches; ++i) {
            QByteArray bad = good;
            bad.replace(qsizetype(good.size()) * i / stretches, stretch, noise);
            QCOMPARE(bad.size(), good.size());
            QVERIFY2(!later(bad), qPrintable(QStringLiteral("random bytes in stretch %1 of %2").arg(i).arg(stretches)));
        }
        // A call with a code it never writes in every 320 bytes (4 or 5 in
        // a stretch: one in 256 allows 5) is kept, as a damaged byte or two
        // may be; one with such a code in every 160 bytes (9 or 10) is not.
        // The codes are 3 under high band codes 1 and 3 (43, C3): a guard
        // that took the code from other bits than the low six, or counted
        // 0 to 2 alone, would find none.
        const auto damaged = [&](int every) {
            QByteArray bytes = good;
            for (qsizetype i = every / 2, n = 0; i < bytes.size(); i += every, ++n)
                bytes[i] = n % 2 ? '\x43' : '\xc3';
            return bytes;
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto look = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.filePath(QLatin1String(name)));
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return media::OtherAppsLook::Unread;
            f.close();
            return media::lookForOtherApps(f.fileName());
        };
        QCOMPARE(look("call.722", good), media::OtherAppsLook::NotOtherApps);
        QCOMPARE(look("worn call.722", damaged(320)), media::OtherAppsLook::NotOtherApps);
        QCOMPARE(look("part.722", damaged(160)), media::OtherAppsLook::OtherApps);
    }

    // The start of other programs' files, against the media that share
    // their type names (sharedTypeNamesAreLookedInside()).
    void otherProgramsFilesByTheirFirstBytes()
    {
        const auto head = [](const QString &name) {
            QFile file(QStringLiteral(VP_TEST_DATA_DIR "/") + name);
            return file.open(QIODevice::ReadOnly) ? file.read(media::kOtherAppsSniffBytes) : QByteArray();
        };
        for (const char *name : {"dv_1frame.dif", "seek_gop10s.ts", "tune.mod", "clip_160x90.mp4", "tone.mp3",
                                 "tone.flac", "noindex.avi"})
            QVERIFY2(!media::looksLikeOtherAppsHead(head(QLatin1String(name))), name);
        QVERIFY(media::looksLikeMediaHead(head(QStringLiteral("dv_1frame.dif"))));
        QVERIFY(!media::looksLikeOtherAppsHead({}));
        QVERIFY(!media::looksLikeOtherAppsHead(QByteArray::fromHex("fffe9044") + QByteArray(60, '\0')));   // MPEG audio's bytes
        for (const QByteArray &other : {QByteArray("TABLE\r\n0,1\r\n\"\"\r\n"),
                                        QByteArray("\xef\xbb\xbf<!DOCTYPE html><html lang=\"ru\">\xd0\x94\xd0\xbe\xd0\xbc"),
                                        QByteArray("\xfe\xff\0<\0h\0t\0m\0l\0>", 14),
                                        QByteArray("PK\x03\x04\x14\0\0\0\x08\0", 10),
                                        QByteArray("PK\x05\x06", 4) + QByteArray(18, '\0'),
                                        QByteArray::fromHex("d0cf11e0a1b11ae10000000000000000"),
                                        QByteArray("// <!-- <mdb:mork:z v=\"1.4\"/> -->\n< <(a=c)>\n"),   // Thunderbird's .msf
                                        QByteArray::fromHex("aced0005737200") + QByteArray(40, '\0')})   // Java's .ser
            QVERIFY2(media::looksLikeOtherAppsHead(other), other.left(12).toHex().constData());
        // A tracker song whose first 64 bytes are text: its later bytes, or
        // its tag, tell it from a text file that starts the same.
        const QByteArray song = trackerSongWithTextStart().left(media::kOtherAppsSniffBytes);
        QVERIFY(!media::looksLikeOtherAppsHead(song));
        QVERIFY(media::looksLikeOtherAppsHead(song.left(64)));   // all the head there is: text
        // Text for 64 bytes, then a byte of another kind, no tag: not text.
        QByteArray textThenNot = QByteArray(media::kOtherAppsSniffBytes, 'x');
        QVERIFY(media::looksLikeOtherAppsHead(textThenNot));
        textThenNot[600] = '\0';
        QVERIFY(!media::looksLikeOtherAppsHead(textThenNot));
        QByteArray tagged = song;
        for (char &c : tagged) {
            if (uchar(c) < 0x20 || c == 0x7f)
                c = ' ';   // text through its first kilobyte, its tag too
        }
        QVERIFY(!media::looksLikeOtherAppsHead(tagged));
        QByteArray noLength = tagged;
        noLength.replace(950, 2, "\xc3\xa9");   // an "é" where the song's length would be: no song
        QVERIFY(media::looksLikeOtherAppsHead(noLength));
        tagged.replace(1080, 4, "M.K,");
        QVERIFY(media::looksLikeOtherAppsHead(tagged));
        QVERIFY(!media::looksLikeOtherAppsFile(QStringLiteral(VP_TEST_DATA_DIR "/no such file")));
    }

    // A tree of thousands of files with names that don't tell (a home
    // folder dropped by mistake) costs a bounded number of reads: past
    // kMaxLooksInside such files, the rest are left out unread.
    void looksInsideAFolderAreBounded()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray video = QByteArray("\0\0\0\x18" "ftypisom\0\0\0\0isomavc1", 24);
        const int made = media::kMaxLooksInside + 5;
        for (int i = 0; i < made; ++i) {
            QFile file(dir.filePath(QStringLiteral("clip%1").arg(i)));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(video) == video.size());
        }
        QCOMPARE(media::expandPaths({dir.path()}).size(), media::kMaxLooksInside);
        // The window says some weren't looked inside.
        int scanned = 0;
        const media::LeftOut leftOut =
            media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += int(files.size()); }, [] { return true; });
        QCOMPARE(scanned, media::kMaxLooksInside);
        QVERIFY(leftOut.unread);
        QVERIFY(!leftOut.files && !leftOut.folders && !leftOut.deep);
        for (int i = 0; i < 5; ++i)
            QVERIFY(QFile::remove(dir.filePath(QStringLiteral("clip%1").arg(i))));
        QVERIFY(!media::scanPaths({dir.path()}, [](const QStringList &) {}, [] { return true; }).any());
        // Files named as media cost no read, and aren't bounded by it.
        QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/clip_160x90.mp4"), dir.filePath(QStringLiteral("real.mp4"))));
        QCOMPARE(media::expandPaths({dir.path()}).size(), media::kMaxLooksInside + 1);
    }

    // A saved web stream's thousands of small .ts pieces, on a network
    // drive, cost a bounded number of reads before the first one plays:
    // once kSharedNameTrustAfter of them in a row prove to be media, the
    // rest of the folder's .ts files are taken at their names. Each folder
    // and each type name counts on its own, and a tree of program sources
    // (.ts too) costs kMaxSharedNameLooks reads at most.
    void sharedNameLooksAreBounded()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        // Transport stream packets: a sync byte each 188, binary between.
        QByteArray piece;
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        const QDir top(dir.path());
        QVERIFY(top.mkpath(QStringLiteral("stream")));
        const int pieces = 2000;
        for (int i = 0; i < pieces; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("stream/segment%1.ts").arg(i, 4, 10, QLatin1Char('0'))), piece));

        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        const QString stream = top.filePath(QStringLiteral("stream"));
        QCOMPARE(media::expandPaths({stream}).size(), pieces);
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter);
        // So too read in the background, as a dropped folder is.
        looked.clear();
        int scanned = 0;
        const media::LeftOut leftOut =
            media::scanPaths({stream}, [&](const QStringList &files) { scanned += int(files.size()); }, [] { return true; });
        QCOMPARE(scanned, pieces);
        QVERIFY(!leftOut.any());
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter);
        // And beside one piece opened.
        looked.clear();
        QCOMPARE(media::videosBeside(top.filePath(QStringLiteral("stream/segment0000.ts"))).size(), pieces);
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter);

        // Another type name in the same folder is still looked at: a
        // spreadsheet among the pieces, named after them, is left out.
        QVERIFY(write(top.filePath(QStringLiteral("stream/totals.dif")), "TABLE\r\n0,1\r\n\"EXCEL\"\r\n"));
        looked.clear();
        QCOMPARE(media::expandPaths({stream}).size(), pieces);
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 1);
        QVERIFY(looked.contains(top.filePath(QStringLiteral("stream/totals.dif"))));

        // Each folder counts on its own: a second stream's pieces are
        // looked at again, as the first ones were.
        QVERIFY(top.mkpath(QStringLiteral("stream2")));
        for (int i = 0; i < 20; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("stream2/part%1.ts").arg(i)), piece));
        looked.clear();
        QCOMPARE(media::expandPaths({dir.path()}).size(), pieces + 20);
        QCOMPARE(looked.size(), 2 * media::kSharedNameTrustAfter + 1);

        // "In a row": a program's file among a folder's pieces starts the
        // count again, so one a few names further on is read too. The
        // files are read in the order of their names.
        QTemporaryDir mixed;
        QVERIFY(mixed.isValid());
        const QByteArray source = "import { a } from './a';\nexport const b = a;\n";
        QStringList names;
        for (int i = 1; i <= media::kSharedNameTrustAfter - 1; ++i)
            names << QStringLiteral("a%1.ts").arg(i, 2, 10, QLatin1Char('0'));
        names << QStringLiteral("b.ts");
        for (int i = 1; i <= media::kSharedNameTrustAfter - 1; ++i)
            names << QStringLiteral("c%1.ts").arg(i, 2, 10, QLatin1Char('0'));
        names << QStringLiteral("d.ts") << QStringLiteral("e.ts");
        for (const QString &name : std::as_const(names))
            QVERIFY(write(QDir(mixed.path()).filePath(name), name == "b.ts" || name == "d.ts" ? source : piece));
        QStringList pieceNames = names;
        pieceNames.removeAll(QStringLiteral("b.ts"));
        pieceNames.removeAll(QStringLiteral("d.ts"));
        looked.clear();
        QCOMPARE(relative(mixed.path(), media::expandPaths({mixed.path()})), pieceNames);
        QCOMPARE(relative(mixed.path(), looked), names);
        looked.clear();
        QStringList beside = media::videosBeside(QDir(mixed.path()).filePath(QStringLiteral("c01.ts")));
        QCOMPARE(relative(mixed.path(), beside), pieceNames);
        names.removeAll(QStringLiteral("c01.ts"));   // the one opened is looked at apart
        QCOMPARE(relative(mixed.path(), looked), names);

        // Program sources prove no media, so each is looked at, up to the
        // bound in all; past it the rest of their name shape are left out
        // unread, as the reads in their folder found that shape programs',
        // and the window says so.
        QTemporaryDir sources;
        QVERIFY(sources.isValid());
        const int made = media::kMaxSharedNameLooks + 20;
        for (int i = 0; i < made; ++i)
            QVERIFY(write(QDir(sources.path()).filePath(QStringLiteral("module%1.ts").arg(i)),
                          "import { a } from './a';\nexport const b = a;\n"));
        looked.clear();
        QCOMPARE(media::expandPaths({sources.path()}).size(), 0);
        QCOMPARE(looked.size(), media::kMaxSharedNameLooks);
        looked.clear();
        const media::LeftOut sourcesLeftOut = media::scanPaths({sources.path()}, [](const QStringList &) {}, [] { return true; });
        QVERIFY(sourcesLeftOut.programs && !sourcesLeftOut.unread);
        QCOMPARE(looked.size(), media::kMaxSharedNameLooks);

        // A scan stopped while it looks (the window closed, another folder
        // dropped) makes no more of them.
        bool going = true;
        media::setSharedNameLookHookForTests([&](const QString &path) {
            looked.append(path);
            going = false;
        });
        looked.clear();
        media::scanPaths({sources.path()}, [](const QStringList &) {}, [&] { return going; });
        QCOMPARE(looked.size(), 1);
    }

    // A dropped project's TypeScript sources stay out of the list, past
    // the bound on looks too, and the looks stay bounded: declarations
    // (".d.ts") are a program's by their names, unread; a config.ts after
    // eight real clips is still read, as its name has another shape than
    // theirs; files only in the cloud, or that can't be read, prove nothing
    // toward the run that lets the rest go unread; and a stream's pieces
    // past the bound are still kept where the reads found them media.
    void programFilesStayOutPastTheLookBound()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        QByteArray piece;   // transport stream packets: a sync byte each 188, binary between
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        const QByteArray source = "export interface Options {\n  name: string;\n}\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });

        // 1,000 declaration files, in a project's tree: none listed, none read.
        {
            QTemporaryDir project;
            QVERIFY(project.isValid());
            const QDir top(project.path());
            QVERIFY(top.mkpath(QStringLiteral("node_modules/@types/node")));
            QVERIFY(top.mkpath(QStringLiteral("src")));
            for (int i = 0; i < 1000; ++i) {
                const QString dir = i % 2 ? QStringLiteral("node_modules/@types/node") : QStringLiteral("src");
                QVERIFY(write(top.filePath(QStringLiteral("%1/module%2.d.ts").arg(dir).arg(i)), source));
            }
            QVERIFY(write(top.filePath(QStringLiteral("src/Index.D.TS")), source));
            QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/clip_160x90.mp4"), top.filePath(QStringLiteral("demo.mp4"))));
            looked.clear();
            QCOMPARE(relative(project.path(), media::expandPaths({project.path()})), QStringList{"demo.mp4"});
            QCOMPARE(looked.size(), 0);
            const media::LeftOut leftOut = media::scanPaths({project.path()}, [](const QStringList &) {}, [] { return true; });
            QVERIFY(!leftOut.any());   // left out as programs' files, not for want of a look
        }

        // 1,000 sources of all sorts of names in ten folders: none listed,
        // and bounded reads: past the first ones, each later folder reads
        // two files of each name shape, and judges the rest by them.
        {
            QTemporaryDir project;
            QVERIFY(project.isValid());
            const QDir top(project.path());
            const QStringList words = {"app", "config", "index", "router", "store", "utils", "api", "types"};
            for (int i = 0; i < 1000; ++i) {
                const QString dir = QStringLiteral("src/part%1").arg(i / 100);
                QVERIFY(top.mkpath(dir));
                QVERIFY(write(top.filePath(QStringLiteral("%1/%2%3.ts").arg(dir, words[i % words.size()]).arg(i)), source));
            }
            looked.clear();
            QCOMPARE(media::expandPaths({project.path()}).size(), 0);
            // (At most kSharedNameShapeReads more for each shape in each
            // folder the first reads didn't cover all of, and that many for
            // each in the seven they didn't reach.)
            QVERIFY2(looked.size() >= media::kMaxSharedNameLooks + 7 * int(words.size()) * media::kSharedNameShapeReads
                         && looked.size() <= media::kMaxSharedNameLooks + 8 * int(words.size()) * media::kSharedNameShapeReads,
                     qPrintable(QString::number(looked.size())));
            QVERIFY(media::scanPaths({project.path()}, [](const QStringList &) {}, [] { return true; }).programs);
        }

        // Eight real clips, then a program's config.ts: it is still read, and left out.
        QTemporaryDir clips;
        QVERIFY(clips.isValid());
        const QDir folder(clips.path());
        QStringList clipNames;
        for (int i = 1; i <= media::kSharedNameTrustAfter; ++i) {
            clipNames << QStringLiteral("clip%1.ts").arg(i);
            QVERIFY(write(folder.filePath(clipNames.last()), piece));
        }
        QVERIFY(write(folder.filePath(QStringLiteral("config.ts")), source));
        looked.clear();
        QCOMPARE(relative(clips.path(), media::expandPaths({clips.path()})), clipNames);
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 1);
        looked.clear();
        QCOMPARE(relative(clips.path(), media::videosBeside(folder.filePath(QStringLiteral("clip1.ts")))), clipNames);
        QVERIFY(looked.contains(folder.filePath(QStringLiteral("config.ts"))));
        // A ninth clip of the same shape after them is taken at its name.
        QVERIFY(write(folder.filePath(QStringLiteral("clip9.ts")), piece));
        looked.clear();
        QCOMPARE(relative(clips.path(), media::expandPaths({clips.path()})), clipNames + QStringList{"clip9.ts"});
        QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 1);   // the eight, and config.ts
        QVERIFY(!looked.contains(folder.filePath(QStringLiteral("clip9.ts"))));
        QVERIFY(QFile::remove(folder.filePath(QStringLiteral("clip9.ts"))));

        // A declaration among the clips starts the run again too, as a
        // program's file found by its first bytes does: a source after
        // eight clips split by it is still read.
        {
            QTemporaryDir split;
            QVERIFY(split.isValid());
            const QDir dir(split.path());
            QStringList names;
            for (int i = 1; i <= media::kSharedNameTrustAfter + 1; ++i) {
                if (i == media::kSharedNameTrustAfter / 2 + 1) {
                    QVERIFY(write(dir.filePath(QStringLiteral("clip%1.d.ts").arg(i)), source));
                    continue;
                }
                names << QStringLiteral("clip%1.ts").arg(i);
                QVERIFY(write(dir.filePath(names.last()), piece));
            }
            QVERIFY(write(dir.filePath(QStringLiteral("clip%1.ts").arg(media::kSharedNameTrustAfter + 2)), source));
            looked.clear();
            QCOMPARE(relative(split.path(), media::expandPaths({split.path()})), names);
            QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 1);
        }

        // Clips only in the cloud prove nothing: a program's file named
        // like them after eight of them is still read, and left out.
        {
            QTemporaryDir cloud;
            QVERIFY(cloud.isValid());
            const QDir dir(cloud.path());
            QStringList names;
            for (int i = 1; i <= media::kSharedNameTrustAfter; ++i) {
                names << QStringLiteral("clip%1.ts").arg(i);
                QVERIFY(write(dir.filePath(names.last()), piece));
            }
            QVERIFY(write(dir.filePath(QStringLiteral("clip9.ts")), source));
            cloudfiles::setForTest([](const QString &path) { return !path.endsWith(QLatin1String("clip9.ts")); });
            const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
            looked.clear();
            QCOMPARE(relative(cloud.path(), media::expandPaths({cloud.path()})), names);
            QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 1);
        }

        // A saved stream's pieces named by a hash share one shape: eight reads.
        {
            QTemporaryDir stream;
            QVERIFY(stream.isValid());
            for (int i = 0; i < 300; ++i) {
                const QByteArray hash = QCryptographicHash::hash(QByteArray::number(i), QCryptographicHash::Sha1).toHex().left(12);
                QVERIFY(write(QDir(stream.path()).filePath(QString::fromLatin1(hash) + QStringLiteral(".ts")), piece));
            }
            looked.clear();
            QCOMPARE(media::expandPaths({stream.path()}).size(), 300);
            QCOMPARE(looked.size(), media::kSharedNameTrustAfter);
        }

        // A program's file found by its first bytes starts the run again:
        // a source after eight clips split by another source is still read.
        {
            QTemporaryDir split;
            QVERIFY(split.isValid());
            const QDir dir(split.path());
            QStringList names;
            for (int i = 1; i <= media::kSharedNameTrustAfter + 1; ++i) {
                const QString name = QStringLiteral("clip%1.ts").arg(i);
                const bool program = i == media::kSharedNameTrustAfter / 2 + 1;
                QVERIFY(write(dir.filePath(name), program ? source : piece));
                if (!program)
                    names << name;
            }
            QVERIFY(write(dir.filePath(QStringLiteral("clip%1.ts").arg(media::kSharedNameTrustAfter + 2)), source));
            looked.clear();
            QCOMPARE(relative(split.path(), media::expandPaths({split.path()})), names);
            QCOMPARE(looked.size(), media::kSharedNameTrustAfter + 2);
        }

        // Past the first reads (a code project read first, in one drop), a
        // later folder is judged by its own files, not by the project's:
        // clips each read once (each name of its own shape), a stream's
        // pieces by one read of their shape; the project's sources past the
        // first reads stay out, and the window says so.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(top.mkpath(QStringLiteral("a-project/src")));
            QVERIFY(top.mkpath(QStringLiteral("b-recordings")));
            QVERIFY(top.mkpath(QStringLiteral("c-stream")));
            const QStringList words = {"app", "config", "index", "router", "store", "utils", "api", "types"};
            for (int i = 0; i < 300; ++i)
                QVERIFY(write(top.filePath(QStringLiteral("a-project/src/%1%2.ts").arg(words[i % words.size()]).arg(i)), source));
            QStringList clips;
            for (int i = 0; i < 20; ++i) {
                clips << QStringLiteral("b-recordings/Holiday %1.ts").arg(QChar(u'A' + i));
                QVERIFY(write(top.filePath(clips.last()), piece));
            }
            for (int i = 0; i < 2000; ++i)
                QVERIFY(write(top.filePath(QStringLiteral("c-stream/segment%1.ts").arg(i, 5, 10, QLatin1Char('0'))), piece));
            looked.clear();
            const QStringList listed = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(listed.size(), 2020);
            QCOMPARE(listed.mid(0, 20), clips);
            QVERIFY(listed.filter(QStringLiteral("a-project")).isEmpty());
            // The first reads, two more for the project's last name shape
            // ("utils#.ts", none of which the first reads reached: one
            // program's file alone doesn't judge a shape), the 20 clips,
            // and one piece.
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks + media::kSharedNameShapeReads + 20 + 1);
            const media::LeftOut leftOut = media::scanPaths({drop.path()}, [](const QStringList &) {}, [] { return true; });
            QVERIFY(leftOut.programs && !leftOut.unread);
            // So too dropped as three folders at once.
            QCOMPARE(media::expandPaths({top.filePath(QStringLiteral("a-project")), top.filePath(QStringLiteral("b-recordings")),
                                         top.filePath(QStringLiteral("c-stream"))})
                         .size(),
                     2020);
        }

        // In one folder too: sources of one shape that took the first reads
        // stay out unread, and clips after them by name are read and kept.
        {
            QTemporaryDir mixedFolder;
            QVERIFY(mixedFolder.isValid());
            const QDir dir(mixedFolder.path());
            for (int i = 0; i < 300; ++i)
                QVERIFY(write(dir.filePath(QStringLiteral("a%1.ts").arg(i)), source));
            QStringList clips;
            for (int i = 0; i < 20; ++i) {
                clips << QStringLiteral("z clip %1.ts").arg(QChar(u'A' + i));
                QVERIFY(write(dir.filePath(clips.last()), piece));
            }
            looked.clear();
            QCOMPARE(relative(mixedFolder.path(), media::expandPaths({mixedFolder.path()})), clips);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks + 20);
        }

        // A name shape whose reads were as many programs' as not is kept:
        // past the first reads, "x03.ts" after a clip "x01.ts" and a source
        // "x02.ts" is taken at its name.
        {
            QTemporaryDir tie;
            QVERIFY(tie.isValid());
            const QDir dir(tie.path());
            for (int i = 0; i < media::kMaxSharedNameLooks - 2; ++i)
                QVERIFY(write(dir.filePath(QStringLiteral("a%1.ts").arg(i, 3, 10, QLatin1Char('0'))), source));
            QVERIFY(write(dir.filePath(QStringLiteral("x01.ts")), piece));
            QVERIFY(write(dir.filePath(QStringLiteral("x02.ts")), source));
            QVERIFY(write(dir.filePath(QStringLiteral("x03.ts")), piece));
            looked.clear();
            QCOMPARE(relative(tie.path(), media::expandPaths({tie.path()})), QStringList({"x01.ts", "x03.ts"}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks);
        }

        // A later folder of sources under names of no one shape: each name
        // is read once, as all reads last, and left out by its read.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(top.mkpath(QStringLiteral("a")));
            QVERIFY(top.mkpath(QStringLiteral("b")));
            for (int i = 0; i < media::kMaxSharedNameLooks; ++i)
                QVERIFY(write(top.filePath(QStringLiteral("a/m%1.ts").arg(i)), source));
            for (int i = 0; i < 60; ++i)
                QVERIFY(write(top.filePath(QStringLiteral("b/m%1%2.ts").arg(QChar(u'g' + i / 20)).arg(QChar(u'g' + i % 20))), source));
            looked.clear();
            QCOMPARE(media::expandPaths({drop.path()}).size(), 0);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks + 60);
        }

        // All reads of one drop are bounded, the folders' own included: a
        // tree of thousands of sources under names of no one shape.
        {
            QTemporaryDir monorepo;
            QVERIFY(monorepo.isValid());
            const QDir top(monorepo.path());
            for (int f = 0; f < 50; ++f) {
                const QString dir = QStringLiteral("pkg%1").arg(f, 2, 10, QLatin1Char('0'));
                QVERIFY(top.mkpath(dir));
                for (int i = 0; i < 40; ++i)
                    QVERIFY(write(top.filePath(QStringLiteral("%1/m%2%3.ts").arg(dir).arg(QChar(u'g' + i / 20)).arg(QChar(u'g' + i % 20))),
                                  source));
            }
            looked.clear();
            media::expandPaths({monorepo.path()});
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
        }

        // Pieces under names of no one shape: each read while all reads
        // last, and the rest kept at their names, as the reads in their
        // folder found them media.
        {
            QTemporaryDir stream;
            QVERIFY(stream.isValid());
            const int made = media::kMaxSharedNameLooksInAll + 44;
            for (int i = 0; i < made; ++i) {
                const QString name = QStringLiteral("take-") + QChar(u'g' + i / 400) + QChar(u'g' + i / 20 % 20)
                                     + QChar(u'g' + i % 20) + QStringLiteral(".ts");
                QVERIFY(write(QDir(stream.path()).filePath(name), piece));
            }
            looked.clear();
            QCOMPARE(media::expandPaths({stream.path()}).size(), made);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            const media::LeftOut leftOut = media::scanPaths({stream.path()}, [](const QStringList &) {}, [] { return true; });
            QVERIFY(!leftOut.any());
        }
    }

    // Short clips beside program files in a later folder of one drop, past
    // the first reads, are still listed: each name shape that no read has
    // reached in a folder gets a read of its own while all the drop's reads
    // last, however many other shapes that folder read before it; one
    // program's file of a shape doesn't judge the rest of it alone, two do;
    // and once all the reads are spent, a file of a shape no read reached
    // is judged by its folder's reads: kept unless more were programs'.
    void clipsBesideProgramFilesPastTheLookBound()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        QByteArray piece;   // transport stream packets: a sync byte each 188, binary between
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        const QByteArray source = "export interface Options {\n  name: string;\n}\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        // A code project's sources of one name shape, more than the first reads.
        const auto project = [&](const QDir &top, const QString &dir) {
            if (!top.mkpath(dir))
                return false;
            for (int i = 0; i < media::kMaxSharedNameLooks + 44; ++i) {
                if (!write(top.filePath(QStringLiteral("%1/module%2.ts").arg(dir).arg(i)), source))
                    return false;
            }
            return true;
        };

        // A code project read first takes the first reads; a later folder
        // holds 40 sources of all sorts of names, then five short clips.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(project(top, QStringLiteral("a-project/src")));
            QVERIFY(top.mkpath(QStringLiteral("b-mixed")));
            const QStringList words = {"account", "admin",     "alerts",   "analytics", "api",      "app",      "auth",
                                       "billing", "cache",     "cart",     "checkout",  "client",   "config",   "constants",
                                       "dashboard", "database", "editor",  "events",    "filters",  "format",   "guards",
                                       "hooks",   "http",      "index",    "logger",    "main",     "middleware", "models",
                                       "notifications", "orders", "payments", "profile", "router",  "search",   "server",
                                       "session", "settings",  "store",    "theme",     "users"};
            QCOMPARE(words.size(), 40);
            for (const QString &word : words)
                QVERIFY(write(top.filePath(QStringLiteral("b-mixed/%1.ts").arg(word)), source));
            QStringList clips;
            for (int i = 0; i < 5; ++i) {
                clips << QStringLiteral("b-mixed/zz Holiday %1.ts").arg(QChar(u'A' + i));
                QVERIFY(write(top.filePath(clips.last()), piece));
            }
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), clips);
            // The first reads, all the project's, and one for each of the
            // folder's 45 names; the project's sources past the first
            // reads are judged by those, unread.
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks + 45);
            QCOMPARE(relative(drop.path(), looked).filter(QStringLiteral("b-mixed/")).size(), 45);
            QStringList scanned;
            const media::LeftOut leftOut =
                media::scanPaths({drop.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
            QCOMPARE(relative(drop.path(), scanned), clips);
            QVERIFY(leftOut.programs && !leftOut.unread);
            // So too dropped as two folders at once.
            QCOMPARE(relative(drop.path(), media::expandPaths({top.filePath(QStringLiteral("a-project")),
                                                               top.filePath(QStringLiteral("b-mixed"))})),
                     clips);
        }

        // Past the first reads, one program's file at the head of a run of
        // clips of its name shape ("part1.ts" a note, "part2.ts" to
        // "part20.ts" clips) doesn't take them with it: the shape gets a
        // second read, a clip's, and the rest are kept at their names. Two
        // programs' files of a shape do judge the rest: a later folder's
        // numbered sources cost two reads, and stay out unread.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(project(top, QStringLiteral("a")));
            QVERIFY(top.mkpath(QStringLiteral("b")));
            QVERIFY(top.mkpath(QStringLiteral("c")));
            QVERIFY(write(top.filePath(QStringLiteral("b/part1.ts")), source));
            QStringList clips;
            for (int i = 2; i <= 20; ++i) {
                clips << QStringLiteral("b/part%1.ts").arg(i);
                QVERIFY(write(top.filePath(clips.last()), piece));
            }
            for (int i = 1; i <= 50; ++i)
                QVERIFY(write(top.filePath(QStringLiteral("c/migration%1.ts").arg(i)), source));
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), clips);
            QCOMPARE(relative(drop.path(), looked.mid(media::kMaxSharedNameLooks)),
                     QStringList({"b/part1.ts", "b/part2.ts", "c/migration1.ts", "c/migration2.ts"}));
            const media::LeftOut leftOut = media::scanPaths({drop.path()}, [](const QStringList &) {}, [] { return true; });
            QVERIFY(leftOut.programs && !leftOut.unread);

            // Clips only in the cloud aren't read (a read would download
            // each), and looks that prove nothing stop at two for their
            // shape too: the rest of it are kept at their names, as those
            // were, also where a program's file read in the folder (a note
            // of another name, or of theirs) would otherwise judge them.
            QVERIFY(top.mkpath(QStringLiteral("d")));
            QVERIFY(top.mkpath(QStringLiteral("e")));
            QVERIFY(top.mkpath(QStringLiteral("f")));
            const QStringList inTheCloud = {"e/clip2.ts", "e/clip3.ts", "f/clip1.ts", "f/clip2.ts"};
            QStringList cloud;
            for (int i = 1; i <= 30; ++i) {
                cloud << QStringLiteral("d/clip%1.ts").arg(i);
                QVERIFY(write(top.filePath(cloud.last()), source));   // text: kept, so not read
            }
            QVERIFY(write(top.filePath(QStringLiteral("e/clip1.ts")), source));
            QVERIFY(write(top.filePath(QStringLiteral("f/about.ts")), source));
            for (const char *folder : {"e", "f"}) {
                for (int i = 1; i <= 9; ++i) {
                    const QString name = QStringLiteral("%1/clip%2.ts").arg(QLatin1String(folder)).arg(i);
                    if (name == QLatin1String("e/clip1.ts"))
                        continue;
                    cloud << name;
                    QVERIFY(write(top.filePath(name), inTheCloud.contains(name) ? source : piece));
                }
            }
            cloudfiles::setForTest([inTheCloud](const QString &path) {
                return path.contains(QLatin1String("/d/clip"))
                       || std::any_of(inTheCloud.cbegin(), inTheCloud.cend(),
                                      [&](const QString &name) { return path.endsWith(QLatin1Char('/') + name); });
            });
            const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), clips + cloud);
            QCOMPARE(relative(drop.path(), looked.mid(media::kMaxSharedNameLooks)),
                     QStringList({"b/part1.ts", "b/part2.ts", "c/migration1.ts", "c/migration2.ts", "d/clip1.ts",
                                  "d/clip2.ts", "e/clip1.ts", "e/clip2.ts", "e/clip3.ts", "f/about.ts", "f/clip1.ts",
                                  "f/clip2.ts"}));
        }

        // Once all the drop's reads are spent, a file of a shape that no
        // read reached is judged by its folder's reads: kept where as many
        // were media as programs' (a source and a clip read, two more clips
        // after them), left out unread where more were programs' (two
        // sources read, two more after them).
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            // Sources of a name shape each, all read: all reads but two.
            QVERIFY(top.mkpath(QStringLiteral("a")));
            for (int i = 0; i < media::kMaxSharedNameLooksInAll - 2; ++i) {
                // Letters past "f" alone: no part of a name reads as a
                // number or a hash (nameShape()), so each is a shape of its own.
                const QString name = QStringLiteral("a/m") + QChar(u'g' + i / 400) + QChar(u'g' + i / 20 % 20)
                                     + QChar(u'g' + i % 20) + QStringLiteral(".ts");
                QVERIFY(write(top.filePath(name), source));
            }
            QVERIFY(top.mkpath(QStringLiteral("tie")));
            QVERIFY(write(top.filePath(QStringLiteral("tie/notes.ts")), source));
            const QStringList clips = {"tie/opening.ts", "tie/zz Holiday A.ts", "tie/zz Holiday B.ts"};
            for (const QString &clip : clips)
                QVERIFY(write(top.filePath(clip), piece));
            QVERIFY(top.mkpath(QStringLiteral("more")));
            for (const char *name : {"index.ts", "main.ts", "router.ts", "store.ts"})
                QVERIFY(write(top.filePath(QStringLiteral("more/") + QLatin1String(name)), source));

            looked.clear();
            const QStringList tie = {top.filePath(QStringLiteral("a")), top.filePath(QStringLiteral("tie"))};
            QCOMPARE(relative(drop.path(), media::expandPaths(tie)), clips);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(relative(drop.path(), looked.mid(looked.size() - 2)), QStringList({"tie/notes.ts", "tie/opening.ts"}));
            QVERIFY(!media::scanPaths(tie, [](const QStringList &) {}, [] { return true; }).any());

            looked.clear();
            const QStringList more = {top.filePath(QStringLiteral("a")), top.filePath(QStringLiteral("more"))};
            QCOMPARE(media::expandPaths(more), QStringList());
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(relative(drop.path(), looked.mid(looked.size() - 2)), QStringList({"more/index.ts", "more/main.ts"}));
            const media::LeftOut leftOut = media::scanPaths(more, [](const QStringList &) {}, [] { return true; });
            QVERIFY(leftOut.programs && !leftOut.unread);
        }
    }

    // ".mts" is an AVCHD camcorder's clip and TypeScript's ES module source
    // ("index.mts") alike, and ".d.mts" its declaration. In a folder the
    // sources stay out and the camcorder's clips play: a small clip is
    // read once (its first bytes are binary, packets of 192 bytes), a big
    // one is taken at its name unread, as is one only in the cloud (a read
    // would download it), and a declaration is left out by its name alone.
    // A tree of module sources costs the same bounded reads as .ts ones.
    void typeScriptModulesStayOutBesideCamcorderClips()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const QString avchd = QStringLiteral(VP_TEST_DATA_DIR "/avchd_160x90.mts");
        const QByteArray source = "import { readFile } from 'node:fs/promises';\n\nexport async function load(path: string) {\n"
                                  "  return JSON.parse(await readFile(path, 'utf8'));\n}\n";
        const QByteArray declaration = "export declare function load(path: string): Promise<unknown>;\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(QFileInfo(path).fileName()); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });

        // The clip is what an AVCHD camcorder saves: 192-byte packets, each
        // a 4-byte time and then MPEG-TS's sync byte.
        {
            QFile clip(avchd);
            QVERIFY(clip.open(QIODevice::ReadOnly));
            const QByteArray bytes = clip.readAll();
            QVERIFY(bytes.size() > 3 * 192 && bytes.size() % 192 == 0);
            for (qsizetype at = 4; at < bytes.size(); at += 192)
                QCOMPARE(quint8(bytes.at(at)), quint8(0x47));
        }

        // The owner's case: a module's source and declaration beside a clip.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir folder(dir.path());
        QVERIFY(write(folder.filePath(QStringLiteral("index.mts")), source));
        QVERIFY(write(folder.filePath(QStringLiteral("index.d.mts")), declaration));
        QVERIFY(write(folder.filePath(QStringLiteral("types.D.MTS")), declaration));
        QVERIFY(QFile::copy(avchd, folder.filePath(QStringLiteral("00000.MTS"))));
        looked.clear();
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), QStringList{"00000.MTS"});
        QCOMPARE(looked, QStringList({"00000.MTS", "index.mts"}));   // the declarations unread
        QStringList scanned;
        const media::LeftOut leftOut =
            media::scanPaths({dir.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
        QCOMPARE(relative(dir.path(), scanned), QStringList{"00000.MTS"});
        QVERIFY(!leftOut.any());   // left out as programs' files by a read or a name, nothing unread
        // Beside the opened clip: the clip alone; picked by hand, a source is still tried.
        QCOMPARE(media::videosBeside(folder.filePath(QStringLiteral("00000.MTS"))),
                 QStringList{folder.filePath(QStringLiteral("00000.MTS"))});
        QCOMPARE(media::expandPaths({folder.filePath(QStringLiteral("index.mts"))}),
                 QStringList{folder.filePath(QStringLiteral("index.mts"))});

        // A long clip, past the size a program's file has, is taken at its
        // name unread; one only in the cloud isn't read either (its bytes
        // here are text: kept, so it wasn't read). Both still listed.
        {
            QFile big(folder.filePath(QStringLiteral("00001.MTS")));
            QVERIFY(big.open(QIODevice::WriteOnly));
            QFile clip(avchd);
            QVERIFY(clip.open(QIODevice::ReadOnly) && big.write(clip.readAll()) > 0);
            QVERIFY(big.resize(20 * 1024 * 1024));   // some 15 s of AVCHD
        }
        QVERIFY(write(folder.filePath(QStringLiteral("00002.MTS")), source));
        cloudfiles::setForTest([](const QString &path) { return path.endsWith(QLatin1String("00002.MTS")); });
        const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
        const QStringList clips = {"00000.MTS", "00001.MTS", "00002.MTS"};
        looked.clear();
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), clips);
        QVERIFY2(!looked.contains("00001.MTS") && !looked.contains("index.d.mts"), qPrintable(looked.join(' ')));
        QCOMPARE(relative(dir.path(), media::videosBeside(folder.filePath(QStringLiteral("00001.MTS")))), clips);
        cloudfiles::setForTest(nullptr);

        // A camera card's STREAM folder of short clips: all kept, eight reads.
        {
            QTemporaryDir card;
            QVERIFY(card.isValid());
            const QDir stream(card.path());
            QVERIFY(stream.mkpath(QStringLiteral("PRIVATE/AVCHD/BDMV/STREAM")));
            QStringList names;
            for (int i = 0; i < 40; ++i) {
                names << QStringLiteral("PRIVATE/AVCHD/BDMV/STREAM/%1.MTS").arg(i, 5, 10, QLatin1Char('0'));
                QVERIFY(QFile::copy(avchd, stream.filePath(names.last())));
            }
            looked.clear();
            QCOMPARE(relative(card.path(), media::expandPaths({card.path()})), names);
            QCOMPARE(looked.size(), media::kSharedNameTrustAfter);
        }

        // A package's module sources and declarations, more than the
        // first reads: none listed, and the reads stay bounded.
        {
            QTemporaryDir package;
            QVERIFY(package.isValid());
            const QDir top(package.path());
            QVERIFY(top.mkpath(QStringLiteral("dist")));
            const int made = media::kMaxSharedNameLooks + 40;
            for (int i = 0; i < made; ++i) {
                QVERIFY(write(top.filePath(QStringLiteral("dist/module%1.mts").arg(i)), source));
                QVERIFY(write(top.filePath(QStringLiteral("dist/module%1.d.mts").arg(i)), declaration));
            }
            looked.clear();
            QCOMPARE(media::expandPaths({package.path()}).size(), 0);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooks);
            QVERIFY(media::scanPaths({package.path()}, [](const QStringList &) {}, [] { return true; }).programs);
        }
    }

    // A huge code tree with no declaration files spends all the reads of
    // one drop: a folder that no read reached is judged by the folders
    // beside it. Packages like the ones read before them stay out; a
    // camcorder's card dropped beside the project, real clips among the
    // packages, and clips beside a branch of clips are kept; and no read
    // is added for it.
    void bigCodeTreesStayOutPastAllReads_data()
    {
        QTest::addColumn<QString>("type");
        QTest::newRow("mts") << QStringLiteral("mts");
        QTest::newRow("ts") << QStringLiteral("ts");
    }
    void bigCodeTreesStayOutPastAllReads()
    {
        QFETCH(QString, type);
        const auto write = [](const QString &path, const QByteArray &bytes) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath()))
                return false;
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const QString avchd = QStringLiteral(VP_TEST_DATA_DIR "/avchd_160x90.mts");
        const QByteArray source = "import { readFile } from 'node:fs/promises';\n\nexport async function load(path: string) {\n"
                                  "  return JSON.parse(await readFile(path, 'utf8'));\n}\n";
        QByteArray piece;   // transport stream packets: a sync byte each 188, binary between
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        const QStringList modules = {"index", "utils", "client", "server", "types"};
        // A package manager's tree: `packages` packages of five modules
        // each, under names of no one shape, so each is read while reads last.
        const auto codeTree = [&](const QDir &top, const QString &dir, int packages) {
            for (int p = 0; p < packages; ++p) {
                for (const QString &module : modules) {
                    if (!write(top.filePath(QStringLiteral("%1/node_modules/pkg%2/dist/%3.%4").arg(dir).arg(p).arg(module, type)), source))
                        return false;
                }
            }
            return true;
        };
        const auto countIn = [](const QStringList &paths, const QString &prefix) {
            return int(std::count_if(paths.begin(), paths.end(), [&](const QString &p) { return p.startsWith(prefix); }));
        };

        // 3,000 sources in 600 packages, then a camcorder's card: every
        // clip listed, in order, no source, and no more reads than before,
        // none of them at the card.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(codeTree(top, QStringLiteral("aaa-project"), 600));
            QStringList clips;
            for (int i = 0; i < 44; ++i) {
                clips << QStringLiteral("zzz-card/PRIVATE/AVCHD/BDMV/STREAM/%1.MTS").arg(i, 5, 10, QLatin1Char('0'));
                QVERIFY(top.mkpath(QFileInfo(top.filePath(clips.last())).path()));
                QVERIFY(QFile::copy(avchd, top.filePath(clips.last())));
                if (i >= 40) {   // some long ones, taken at their names
                    QFile big(top.filePath(clips.last()));
                    QVERIFY(big.open(QIODevice::ReadWrite) && big.resize(40 * 1024 * 1024));
                }
            }
            QVERIFY(write(top.filePath(QStringLiteral("zzz-card/PRIVATE/AVCHD/BDMV/INDEX.BDM")), "INDX0200"));
            QVERIFY(write(top.filePath(QStringLiteral("zzz-card/PRIVATE/AVCHD/BDMV/CLIPINF/00000.CPI")), "HDMV0200"));
            QVERIFY(write(top.filePath(QStringLiteral("zzz-card/PRIVATE/AVCHD/BDMV/PLAYLIST/00000.MPL")), "MPLS0200"));

            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), clips);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(countIn(relative(drop.path(), looked), QStringLiteral("zzz-card")), 0);
            // So too read in the background, as a dropped folder is; the
            // window says programs' files were left out.
            looked.clear();
            QStringList scanned;
            const media::LeftOut leftOut =
                media::scanPaths({drop.path()}, [&](const QStringList &files) { scanned += files; }, [] { return true; });
            QCOMPARE(relative(drop.path(), scanned), clips);
            QVERIFY(leftOut.programs && !leftOut.unread);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
        }

        // Among the packages past the reads, a folder of real clips (more
        // than a program's source holds) is kept; tiny files there that
        // aren't whole packets (one cut short) are judged by the packages
        // beside them.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(codeTree(top, QStringLiteral("app"), 300));
            const QString real = QStringLiteral("app/node_modules/zz-videos/take 1.") + type;
            QVERIFY(top.mkpath(QStringLiteral("app/node_modules/zz-videos")));
            QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/seek_gop10s.ts"), top.filePath(real)));
            QVERIFY(QFileInfo(top.filePath(real)).size() >= media::kSharedNameFoldersJudgeMaxBytes);
            QVERIFY(write(top.filePath(QStringLiteral("app/node_modules/zz-videos/tiny.") + type), piece.left(700)));
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), QStringList{real});
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
        }

        // A branch of clips among the packages read before the reads ran
        // out: past them, packages and clips alike are kept at their
        // names, as before, since the branches beside them don't agree.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QStringList clips;
            for (int i = 1; i <= 3; ++i) {
                clips << QStringLiteral("app/node_modules/aaa-clips/clip%1.%2").arg(i).arg(type);
                QVERIFY(write(top.filePath(clips.last()), piece));
            }
            QVERIFY(codeTree(top, QStringLiteral("app"), 300));
            QStringList later;
            for (int i = 1; i <= 3; ++i) {
                later << QStringLiteral("app/node_modules/zz-clips/clip%1.%2").arg(i).arg(type);
                QVERIFY(write(top.filePath(later.last()), piece));
            }
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(got.mid(0, 3), clips);
            QCOMPARE(got.mid(got.size() - 3), later);
            QVERIFY2(countIn(got, QStringLiteral("app/node_modules/pkg")) > 0, qPrintable(QString::number(got.size())));
        }

        // A folder whose looks proved nothing (clips only in the cloud,
        // the drop's last two looks) keeps the rest of its clips at their
        // names, as before: its own looks were all there was to go by.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            const int before = media::kMaxSharedNameLooksInAll - 2;
            QVERIFY(codeTree(top, QStringLiteral("app"), before / int(modules.size())));
            for (int i = 0; i < before % int(modules.size()); ++i)
                QVERIFY(write(top.filePath(QStringLiteral("app/node_modules/pkgz/%1.%2").arg(modules[i], type)), source));
            const QStringList clips = {"a.", "b.", "c.", "d."};
            QStringList names;
            for (const QString &clip : clips) {
                names << QStringLiteral("app/node_modules/zz-cloud/") + clip + type;
                QVERIFY(write(top.filePath(names.last()), piece));
            }
            cloudfiles::setForTest([](const QString &path) {
                return path.contains(QLatin1String("/zz-cloud/a.")) || path.contains(QLatin1String("/zz-cloud/b."));
            });
            const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), names);
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
        }

        // A folder's own files are a branch beside its subfolders: a
        // project's sources, then two folders of more, tell of a third.
        // A clip beside them, over kSharedNameFoldersJudgeMaxBytes, is kept
        // at its name, though it ends mid-packet: outside a package
        // manager's tree, only small files are judged by the folders beside.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            const int own = media::kMaxSharedNameLooksInAll - 4;
            for (int i = 0; i < own; ++i) {
                // Letters past "f" alone: no part of a name reads as a
                // number or a hash (nameShape()), so each is a shape of its own.
                const QString name = QStringLiteral("app/m") + QChar(u'g' + i / 400) + QChar(u'g' + i / 20 % 20)
                                     + QChar(u'g' + i % 20) + QLatin1Char('.') + type;
                QVERIFY(write(top.filePath(name), source));
            }
            for (const char *dir : {"a", "b", "c"}) {
                for (const QString &module : {QStringLiteral("index"), QStringLiteral("utils")})
                    QVERIFY(write(top.filePath(QStringLiteral("app/%1/%2.%3").arg(QLatin1String(dir), module, type)), source));
            }
            const QString clip = QStringLiteral("app/d-video/raw.") + type;
            QVERIFY(write(top.filePath(clip), piece.repeated(300).chopped(50)));
            QVERIFY(QFileInfo(top.filePath(clip)).size() >= media::kSharedNameFoldersJudgeMaxBytes);
            looked.clear();
            QCOMPARE(relative(drop.path(), media::expandPaths({drop.path()})), QStringList{clip});
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QVERIFY(!looked.contains(top.filePath(QStringLiteral("app/c/index.") + type)));
        }

        // A package that ships its sources beside its declarations
        // ("rxjs/src/internal/operators" beside "rxjs/dist"), past the
        // reads: its one branch of declarations is too few to tell, so the
        // folders above it judge, four up, whose packages beside it are
        // programs'. None of its sources is listed, and no read is added.
        // Nor are a second project's, whose first package ("@trpc/server")
        // has no package beside it read, nor any beside the project: its
        // "node_modules" tells by its name, its big sources too.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(codeTree(top, QStringLiteral("app"), 300));
            for (const char *name : {"index", "operators", "testing"}) {
                QVERIFY(write(top.filePath(QStringLiteral("app/node_modules/zz-lib/dist/%1.d.%2").arg(QLatin1String(name), type)),
                              "export declare function map<T>(f: (value: T) => T): T;\n"));
            }
            for (int i = 0; i < 40; ++i) {
                // Letters past "f" alone: each name a shape of its own (nameShape()).
                const QString name = QStringLiteral("app/node_modules/zz-lib/src/internal/operators/") + QChar(u'g' + i / 20)
                                     + QChar(u'g' + i % 20) + QLatin1Char('.') + type;
                QVERIFY(write(top.filePath(name), source));
            }
            QVERIFY(write(top.filePath(QStringLiteral("app/node_modules/zz-lib/src/index.") + type), source));
            const QString scoped = QStringLiteral("zz-proj/node_modules/@scope/server/");
            QVERIFY(write(top.filePath(scoped + QStringLiteral("dist/index.d.") + type),
                          "export declare function serve(port: number): void;\n"));
            for (const char *name : {"router", "client", "server"})
                QVERIFY(write(top.filePath(scoped + QStringLiteral("src/http/%1.").arg(QLatin1String(name)) + type), source));
            QVERIFY(write(top.filePath(scoped + QStringLiteral("src/schema.") + type), source.repeated(2000)));
            QVERIFY(QFileInfo(top.filePath(scoped + QStringLiteral("src/schema.") + type)).size()
                    >= media::kSharedNameFoldersJudgeMaxBytes);
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(got.filter(QStringLiteral("zz-lib/")), QStringList());
            QCOMPARE(got.filter(QStringLiteral("zz-proj/")), QStringList());
            QCOMPARE(countIn(looked, top.filePath(QStringLiteral("app/node_modules/zz-lib"))), 0);
        }
    }

    // Real media under 128 KB, walked after a big code tree spent all the
    // drop's reads, beside three or more code folders: kept at its names,
    // as before. A saved stream's pieces, a course's, a recorder's clips
    // are a run of one name shape; tracker songs (.mod) beside Go tools'
    // "go.mod" files are not TypeScript's. And the nearest folder whose
    // branches tell judges: a branch of media there keeps the clips.
    void realMediaBesideCodeTreesStaysPastAllReads()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath()))
                return false;
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        // A transport stream of `size` bytes: a sync byte each 188.
        const auto tsOf = [](qint64 size) {
            QByteArray out;
            out.reserve(size);
            while (out.size() < size)
                out += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
            out.truncate(size);
            return out;
        };
        // A ProTracker song: "M.K." at 1080.
        const auto modOf = [](qint64 size) {
            QByteArray out = QByteArray("space debris", 12) + QByteArray(8, '\0');
            while (out.size() < 1080)
                out += QByteArray("\x00\x10\x00\x40\x00\x00\x00\x01", 8);
            out.truncate(1080);
            out += "M.K.";
            while (out.size() < size)
                out += QByteArray("\x0c\x35\x10\x00", 4);
            out.truncate(size);
            return out;
        };
        const QByteArray source = "import { readFile } from 'node:fs/promises';\nexport const x = 1;\n";
        const QByteArray declaration = "export declare function load(path: string): Promise<unknown>;\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        // A Node project: `src` sources, and `packages` packages of three
        // modules and a declaration each.
        const auto nodeProject = [&](const QDir &top, const QString &dir, int src, int packages) {
            const QStringList words = {"app", "router", "store", "view", "api", "auth", "config", "main"};
            for (int i = 0; i < src; ++i) {
                if (!write(top.filePath(QStringLiteral("%1/src/%2%3.ts").arg(dir, words[i % words.size()]).arg(QChar(u'g' + i / 8))), source))
                    return false;
            }
            for (int p = 0; p < packages; ++p) {
                for (const char *module : {"client", "server", "utils"}) {
                    if (!write(top.filePath(QStringLiteral("%1/node_modules/pkg%2/dist/%3.ts").arg(dir).arg(p).arg(QLatin1String(module))), source))
                        return false;
                }
                if (!write(top.filePath(QStringLiteral("%1/node_modules/pkg%2/dist/index.d.ts").arg(dir).arg(p)), declaration))
                    return false;
            }
            return true;
        };
        const auto pieces = [&](const QDir &top, const QString &dir, int n, qint64 size, qint64 other) {
            QStringList names;
            for (int i = 0; i < n; ++i) {
                names << QStringLiteral("%1/seg%2.ts").arg(dir).arg(i, 5, 10, QLatin1Char('0'));
                if (!write(top.filePath(names.last()), tsOf(i % 2 ? other : size)))
                    return QStringList();
            }
            return names;
        };
        const auto sourcesIn = [](const QStringList &paths) {
            return int(std::count_if(paths.begin(), paths.end(), [](const QString &p) { return p.contains(QLatin1String("node_modules/")); }));
        };

        // Downloads: two small projects, a big one that spends the reads,
        // then a saved stream of pieces of 100 and 150 KB, and a course of
        // 60 KB pieces in three lessons: all kept, the packages still out.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(nodeProject(top, QStringLiteral("a-site"), 12, 20));
            QVERIFY(nodeProject(top, QStringLiteral("b-tool"), 12, 20));
            QVERIFY(nodeProject(top, QStringLiteral("c-app"), 20, 400));
            QStringList media;
            for (int lesson = 1; lesson <= 3; ++lesson)
                media += pieces(top, QStringLiteral("Course/lesson%1").arg(lesson), 12, 60 * 1024, 60 * 1024);
            media += pieces(top, QStringLiteral("stream-capture"), 40, 100 * 1024, 150 * 1024);
            QCOMPARE(media.size(), 3 * 12 + 40);
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(got.mid(got.size() - media.size()), media);
            QCOMPARE(sourcesIn(got), 0);
        }

        // A work folder of three projects, then a day's recordings.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            QVERIFY(nodeProject(top, QStringLiteral("work/a-site"), 12, 20));
            QVERIFY(nodeProject(top, QStringLiteral("work/b-tool"), 12, 20));
            QVERIFY(nodeProject(top, QStringLiteral("work/c-app"), 20, 400));
            QStringList recordings;
            for (int i = 0; i < 12; ++i) {
                recordings << QStringLiteral("work/d-recordings/2026-12-01 %1-%2.ts").arg(9 + i / 4, 2, 10, QLatin1Char('0')).arg(i % 4 * 15, 2, 10, QLatin1Char('0'));
                QVERIFY(write(top.filePath(recordings.last()), tsOf(60 * 1024)));
            }
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(got.mid(got.size() - recordings.size()), recordings);
            QCOMPARE(sourcesIn(got), 0);
        }

        // A home folder: three Go tools (their "go.mod" read, and found a
        // program's), a big project that spends the reads, then tracker songs.
        {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            for (const char *tool : {"go-a", "go-b", "go-c"}) {
                QVERIFY(write(top.filePath(QStringLiteral("%1/go.mod").arg(QLatin1String(tool))), "module example.com/tool\n\ngo 1.22\n"));
                QVERIFY(nodeProject(top, QLatin1String(tool), 3, 0));
            }
            QVERIFY(nodeProject(top, QStringLiteral("j-big"), 10, 400));
            QStringList songs;
            for (int i = 0; i < 12; ++i) {
                songs << QStringLiteral("Music/mods/song%1.mod").arg(QChar(u'g' + i));
                QVERIFY(write(top.filePath(songs.last()), modOf(40 * 1024 + i * 5000)));
            }
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            QCOMPARE(got.mid(got.size() - songs.size()), songs);
            QCOMPARE(sourcesIn(got), 0);
        }

        // A folder with too few branches doesn't tell, and the folder
        // above it judges; one with a branch of media there keeps the
        // clips. Small projects (and a folder of clips, read before the
        // reads ran out), then a folder whose one project spends the
        // reads, then a few short clips of names of their own beside it,
        // cut mid-packet. That folder has one branch of programs' files,
        // not enough, so the drop judges, by its branches beside that
        // folder: three projects and a folder of clips keep them, three
        // projects alone don't, and two are too few to tell.
        for (const auto &[clipsAbove, projects, kept] : {std::tuple{true, 3, true}, {false, 3, false}, {false, 2, true}}) {
            QTemporaryDir drop;
            QVERIFY(drop.isValid());
            const QDir top(drop.path());
            for (const char *dir : QList<const char *>{"a", "b", "c"}.mid(0, projects)) {
                for (const char *module : {"index", "utils"})
                    QVERIFY(write(top.filePath(QStringLiteral("%1/%2.ts").arg(QLatin1String(dir), QLatin1String(module))), source));
            }
            if (clipsAbove)
                QVERIFY(write(top.filePath(QStringLiteral("a-clips/holiday.ts")), tsOf(60 * 1024)));
            for (int i = 0; i < media::kMaxSharedNameLooksInAll; ++i) {
                // Letters past "f" alone: each name a shape of its own (nameShape()).
                const QString name = QStringLiteral("d/x/m") + QChar(u'g' + i / 400) + QChar(u'g' + i / 20 % 20)
                                     + QChar(u'g' + i % 20) + QStringLiteral(".ts");
                QVERIFY(write(top.filePath(name), source));
            }
            const QStringList clips = {"d/zz-clips/beach.ts", "d/zz-clips/garden.ts", "d/zz-clips/party.ts"};
            for (const QString &clip : clips)
                QVERIFY(write(top.filePath(clip), tsOf(60 * 1024 + 100)));
            looked.clear();
            const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
            QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
            if (kept)
                QCOMPARE(got.mid(got.size() - clips.size()), clips);
            else
                QCOMPARE(got.filter(QStringLiteral("zz-clips/")), QStringList());
        }
    }

    // Short clips under 128 KB, walked after a big code tree spent all the
    // drop's reads, beside three code folders, not in a run of 8 of one
    // name shape: kept where they are whole transport stream packets (188
    // or 192 bytes each), as a saved stream's pieces and a recorder's clips
    // are, and most small files of their type in their folder are too. A
    // file cut mid-packet is judged by the folders beside it, as before:
    // 7 numbered pieces go, 8 stay. Sources of whole-packet size by chance
    // stay out where their folder has a declaration or a script beside
    // them, or most of its sources aren't. No read is added.
    void shortClipsBesideCodeTreesStayPastAllReads_data()
    {
        QTest::addColumn<QStringList>("names");
        QTest::addColumn<qint64>("size");
        QTest::addColumn<QStringList>("beside");   // other files in the folder: sources, or a script
        QTest::addColumn<int>("kept");             // of `names`
        QTest::addColumn<int>("longClips");        // long clips beside them, cut mid-packet: kept at their size
        const auto numbered = [](int n, const QString &pattern) {
            QStringList out;
            for (int i = 0; i < n; ++i)
                out << pattern.arg(i);
            return out;
        };
        const qint64 cut = 327 * 188 + 100;   // neither 188 nor 192 bytes a packet
        // The run line: 7 pieces of one shape are judged by the folders
        // beside them, 8 are kept at their names (kSharedNameTrustAfter).
        QTest::newRow("7 pieces cut mid-packet") << numbered(7, "seg%1.ts") << cut << QStringList() << 0 << 0;
        QTest::newRow("8 pieces cut mid-packet") << numbered(8, "seg%1.ts") << cut << QStringList() << 8 << 0;
        QTest::newRow("7 pieces") << numbered(7, "seg%1.ts") << qint64(327 * 188) << QStringList() << 7 << 0;
        QTest::newRow("7 pieces of 192-byte packets") << numbered(7, "seg%1.ts") << qint64(320 * 192) << QStringList() << 7 << 0;
        QTest::newRow("intro alone") << QStringList{"intro.ts"} << qint64(490 * 188) << QStringList() << 1 << 0;
        QTest::newRow("intro, outro, bumper, sting")
            << QStringList{"bumper.ts", "intro.ts", "outro.ts", "sting.ts"} << qint64(490 * 188) << QStringList() << 4 << 0;
        QStringList lettered;
        for (int i = 0; i < 40; ++i)
            lettered << QStringLiteral("chunk-%1%2%3.ts").arg(QChar(u'k' + i % 15)).arg(QChar(u'q' + i / 15)).arg(QChar(u'z' - i % 7));
        QTest::newRow("40 pieces named by letters") << lettered << qint64(327 * 188) << QStringList() << 40 << 0;
        QTest::newRow("two clips beside one source")
            << QStringList{"clip.ts", "take.ts"} << qint64(490 * 188) << QStringList{"notes.ts"} << 2 << 0;
        QTest::newRow("a clip beside two sources")
            << QStringList{"clip.ts"} << qint64(490 * 188) << QStringList{"notes.ts", "todo.ts"} << 0 << 0;
        // Half is not more than half: a source of whole-packet size by
        // chance beside one other source stays out.
        QTest::newRow("half of them whole packets")
            << QStringList{"clip.ts"} << qint64(490 * 188) << QStringList{"notes.ts"} << 0 << 0;
        // Only small files count for the folder: two long recordings cut
        // mid-packet don't outweigh a short clip.
        QTest::newRow("a short clip beside long ones")
            << QStringList{"clip.ts"} << qint64(490 * 188) << QStringList() << 1 << 2;
        QTest::newRow("whole-packet sources beside a script")
            << QStringList{"client.ts", "server.ts"} << qint64(20 * 188) << QStringList{"index.js"} << 0 << 0;
        QTest::newRow("whole-packet sources beside a declaration")
            << QStringList{"client.ts", "server.ts"} << qint64(20 * 192) << QStringList{"index.d.ts"} << 0 << 0;
    }
    void shortClipsBesideCodeTreesStayPastAllReads()
    {
        QFETCH(QStringList, names);
        QFETCH(qint64, size);
        QFETCH(QStringList, beside);
        QFETCH(int, kept);
        QFETCH(int, longClips);
        const auto write = [](const QString &path, const QByteArray &bytes) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath()))
                return false;
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        // A transport stream of `size` bytes: a sync byte each 188.
        const auto tsOf = [](qint64 size) {
            QByteArray out;
            out.reserve(size);
            while (out.size() < size)
                out += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
            out.truncate(size);
            return out;
        };
        const QByteArray source = "import { readFile } from 'node:fs/promises';\nexport const x = 1;\n";
        const QByteArray declaration = "export declare function load(path: string): Promise<unknown>;\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        QTemporaryDir drop;
        QVERIFY(drop.isValid());
        const QDir top(drop.path());
        // Three Node projects, the last spending the reads: `src` sources,
        // and packages of three modules and a declaration each.
        const QStringList words = {"app", "router", "store", "view", "api", "auth", "config", "main"};
        for (const auto &[dir, src, packages] : {std::tuple{"a-site", 12, 20}, {"b-tool", 12, 20}, {"c-app", 20, 400}}) {
            for (int i = 0; i < src; ++i) {
                QVERIFY(write(top.filePath(QStringLiteral("%1/src/%2%3.ts").arg(QLatin1String(dir), words[i % words.size()]).arg(QChar(u'g' + i / 8))),
                              source));
            }
            for (int p = 0; p < packages; ++p) {
                for (const char *module : {"client", "server", "utils"}) {
                    QVERIFY(write(top.filePath(QStringLiteral("%1/node_modules/pkg%2/dist/%3.ts").arg(QLatin1String(dir)).arg(p).arg(QLatin1String(module))),
                                  source));
                }
                QVERIFY(write(top.filePath(QStringLiteral("%1/node_modules/pkg%2/dist/index.d.ts").arg(QLatin1String(dir)).arg(p)), declaration));
            }
        }
        QStringList media;
        for (const QString &name : names) {
            media << QStringLiteral("d-media/") + name;
            QVERIFY(write(top.filePath(media.last()), tsOf(size)));
        }
        for (const QString &name : beside)
            QVERIFY(write(top.filePath(QStringLiteral("d-media/") + name), name.endsWith(QLatin1String(".d.ts")) ? declaration : source));
        QStringList longOnes;
        for (int i = 0; i < longClips; ++i) {
            longOnes << QStringLiteral("d-media/long%1.ts").arg(i);
            QVERIFY(write(top.filePath(longOnes.last()), tsOf(1000 * 188 + 100)));
        }

        looked.clear();
        const QStringList got = relative(drop.path(), media::expandPaths({drop.path()}));
        QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);
        QStringList listed = got.filter(QStringLiteral("d-media/"));
        listed.sort();
        media.sort();
        QStringList expected = media.mid(0, kept) + longOnes;
        expected.sort();
        QCOMPARE(listed, expected);
        QCOMPARE(got.filter(QStringLiteral("node_modules/")), QStringList());
    }

    // Named by themselves (opened, dropped, or given on the command line),
    // files whose names say they can't play are looked inside: a video
    // saved as .txt, a download still named ".part" play; a real text file
    // is left out, and is the one the window tells of.
    void namedFilesAreLookedInside()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto copy = [&](const char *from, const char *to) {
            return QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(from), dir.filePath(QLatin1String(to)));
        };
        QVERIFY(copy("clip_160x90.mp4", "video.txt"));
        QVERIFY(copy("not_media.txt", "notes.txt"));
        QVERIFY(copy("clip_30s.mp4", "film.mp4.part"));
        QVERIFY(copy("clip_160x90.mp4", ".hidden"));
        QVERIFY(copy("tone.mp3", "song.dat"));
        // Built as a video is, but what their names say: a GoPro's small
        // copy of a clip, and a DVD's subtitles. Picked with the rest of a
        // folder, neither plays as a film of its own.
        QVERIFY(copy("clip_160x90.mp4", "GH010001.LRV"));
        QVERIFY(copy("seek_gop10s.ts", "film.sub"));
        const QStringList picked = {dir.filePath("video.txt"), dir.filePath("notes.txt"), dir.filePath("film.mp4.part"),
                                    dir.filePath(".hidden"), dir.filePath("song.dat"), dir.filePath("GH010001.LRV"),
                                    dir.filePath("film.sub")};
        QCOMPARE(relative(dir.path(), media::expandPaths(picked)), QStringList({"video.txt", "film.mp4.part", "song.dat"}));
        // The window tells of the text file and those two; by names alone
        // (on the window's thread, no look at the disk) it can't tell the
        // text files apart.
        QCOMPARE(media::namedNotMedia(picked, {}, media::looksLikeMedia),
                 QStringList({"notes.txt", "GH010001.LRV", "film.sub"}));
        QCOMPARE(media::namedNotMedia(picked),
                 QStringList({"video.txt", "notes.txt", "film.mp4.part", "GH010001.LRV", "film.sub"}));
        // The look that a few files named like media or not get, on its own
        // thread, says the same. (A name that tells nothing, "song.dat",
        // is read in the background, as a folder is.)
        QObject context;
        const QStringList named = picked.mid(0, 4);
        const std::optional<FolderScan::Look> look =
            FolderScan::look(named, FolderScan::Order::AsGiven, {}, 10000, &context, [](const FolderScan::Look &) {});
        QVERIFY(look);
        QVERIFY(!look->read);
        QCOMPARE(relative(dir.path(), look->files), QStringList({"video.txt", "film.mp4.part"}));
        QCOMPARE(look->notMedia, QStringList({"notes.txt"}));

        // A file only in the cloud (iCloud Drive, OneDrive) is not read: its
        // first bytes would download all of it, and the look would wait.
        // It goes by its name, as before.
        cloudfiles::setForTest([](const QString &path) { return path.endsWith(QLatin1String("video.txt")); });
        const auto cloudBack = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
        QVERIFY(!media::looksLikeMedia(dir.filePath("video.txt")));
        QCOMPARE(relative(dir.path(), media::expandPaths(picked)), QStringList({"film.mp4.part", "song.dat"}));
    }

    // Downloads still in progress, as other apps name them, and a drone's
    // small copy of each clip, aren't read in a folder: they would play
    // twice, or stop where the download is.
    void folderLeavesOutDownloadsAndProxies()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const char *name : {"clip.mp4", "film.mkv.!qB", "film2.mkv.!ut", "film3.mp4.partial", "DJI_0001.LRF",
                                 "GH010001.LRV", "film4.mp4.part", "film5.mp4.crdownload",
                                 // backups a tool leaves beside a film (ExifTool, an editor), and
                                 // Matroska subtitles alone: the film plays once, and they don't
                                 "clip.mp4_original", "clip.mp4~", "clip.mks"})
            QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/clip_160x90.mp4"), dir.filePath(QLatin1String(name))));
        QCOMPARE(relative(dir.path(), media::expandPaths({dir.path()})), QStringList({"clip.mp4"}));
    }

    // A Linux VDR recording (VDR before 1.7) as the recorder leaves it:
    // the film in pieces, 001.vdr to 255.vdr, beside its own files under
    // the same type name (VDR's man page: index.vdr and resume.vdr binary,
    // info.vdr and marks.vdr text, summary.vdr before 1.3.25). Only the
    // pieces play; the rest would each fail as "Can't play".
    void vdrRecordingFolderListsOnlyItsPieces()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString rec = tmp.path() + "/Show/2008-01-01.20.15.50.99.rec";
        QVERIFY(QDir().mkpath(rec));
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(rec + "/" + QLatin1String(name));
            QVERIFY2(f.open(QIODevice::WriteOnly), name);
            f.write(bytes);
        };
        const QByteArray pes("\x00\x00\x01\xE0\x07\xEC\x81\x80", 8);   // an MPEG video packet's start
        write("001.vdr", pes);
        write("002.vdr", pes);
        write("010.vdr", pes);
        write("index.vdr", QByteArray("\x00\x00\x00\x00\x01\x01\x00\x00", 8));
        write("resume.vdr", QByteArray("\x10\x27\x00\x00", 4));
        write("info.vdr", "C S19.2E-1-1079-28006 ZDF\nE 1234 1199214900 2700 4E 10\nT Show\nE\nV 1199214900\n");
        write("marks.vdr", "0:00:12.10 \n0:44:50.05 \n");
        write("summary.vdr", "Show\n\nWhat it was about.\n");
        const QStringList pieces{"001.vdr", "002.vdr", "010.vdr"};
        // Dropped or opened as a folder, or the folder above it
        QCOMPARE(relative(rec, media::expandPaths({rec})), pieces);
        QCOMPARE(relative(rec, media::expandPaths({tmp.path() + "/Show"})), pieces);
        // Opened as files: the recorder's own are told of as not media
        QStringList all;
        for (const char *name : {"001.vdr", "index.vdr", "info.vdr", "marks.vdr", "resume.vdr", "summary.vdr"})
            all.append(rec + "/" + QLatin1String(name));
        QCOMPARE(relative(rec, media::expandPaths(all)), QStringList{"001.vdr"});
        QCOMPARE(media::namedNotMedia(all), QStringList({"index.vdr", "info.vdr", "marks.vdr", "resume.vdr", "summary.vdr"}));
        QVERIFY(media::namesOnlyFiles(all));
        // One piece opened brings the others, not the recorder's files
        QCOMPARE(relative(rec, media::videosBeside(rec + "/002.vdr")), pieces);

        // By name alone, in any case: 001 to 255, three digits
        for (const char *name : {"001.vdr", "002.VDR", "099.Vdr", "255.vdr", "/video/x.rec/128.vdr"}) {
            QVERIFY2(media::hasMediaExtension(name), name);
            QVERIFY2(media::hasVideoExtension(name), name);
            QVERIFY2(!media::isKnownNonMedia(name), name);
        }
        for (const char *name : {"index.vdr", "INFO.VDR", "marks.vdr", "resume.vdr", "summary.vdr", "000.vdr",
                                 "256.vdr", "999.vdr", "01.vdr", "0001.vdr", "1.vdr", "a01.vdr", "film.vdr"}) {
            QVERIFY2(!media::hasMediaExtension(name), name);
            QVERIFY2(!media::hasVideoExtension(name), name);
            QVERIFY2(media::isKnownNonMedia(name), name);
        }
    }

    // Karaoke discs as rippers save them ("MP3+G"): each track is two files
    // of one name, its song and its CD+G pictures (.cdg). A folder of them,
    // or a track's two files dropped together, lists each track once, as
    // its pictures, which play with the song as their sound (tst_player
    // karaokePicturesPlayWithTheirSong).
    void karaokeFolderListsEachTrackOnce()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString disc = tmp.path() + "/Karaoke";
        for (const char *name : {"SC8101-01 - Artist - Song One.mp3", "SC8101-01 - Artist - Song One.cdg",
                                 "Track 02.CDG", "Track 02.MP3",   // upper case
                                 "track 03.cdg", "Track 03.ogg",   // the name in another case, an OGG song
                                 // two songs: the MP3 plays with the pictures, the WAV is a song of its own
                                 "Track 04.cdg", "Track 04.wav", "Track 04.mp3",
                                 "Track 05.cdg",    // no song: the pictures play silent
                                 "Track 06.flac",   // a song with no pictures
                                 "Track 07 [SF].cdg", "Track 07 [SF].mp3", "cover.jpg"})
            touch(disc, QLatin1String(name));
        const QStringList once{"SC8101-01 - Artist - Song One.cdg", "Track 02.CDG", "track 03.cdg", "Track 04.cdg",
                               "Track 04.wav", "Track 05.cdg", "Track 06.flac", "Track 07 [SF].cdg"};
        QCOMPARE(relative(disc, media::expandPaths({disc})), once);
        QCOMPARE(relative(tmp.path(), media::expandPaths({tmp.path()})).size(), once.size());

        // The song the pictures play with, as the folder pairs them.
        const auto songOf = [&](const QString &pictures) {
            return relative(disc, {media::karaokeSongBeside(disc + "/" + pictures)}).value(0);
        };
        QCOMPARE(songOf("SC8101-01 - Artist - Song One.cdg"), QStringLiteral("SC8101-01 - Artist - Song One.mp3"));
        QCOMPARE(songOf("Track 02.CDG").toLower(), QStringLiteral("track 02.mp3"));
        QCOMPARE(songOf("track 03.cdg").toLower(), QStringLiteral("track 03.ogg"));
        QCOMPARE(songOf("Track 04.cdg"), QStringLiteral("Track 04.mp3"));
        QCOMPARE(songOf("Track 07 [SF].cdg"), QStringLiteral("Track 07 [SF].mp3"));
        QVERIFY(media::karaokeSongBeside(disc + "/Track 05.cdg").isEmpty());
        QVERIFY(media::karaokeSongBeside(disc + "/Track 06.flac").isEmpty());
        QCOMPARE(media::karaokeSongAmong("Track 08.cdg", {"Track 08.wav", "track 08.OGG", "Track 08.flac", "Track 8.mp3"}),
                 QStringLiteral("track 08.OGG"));

        // A track's two files dropped together, in either order: one row.
        QCOMPARE(relative(disc, media::expandPaths({disc + "/Track 02.MP3", disc + "/Track 02.CDG"})),
                 QStringList{"Track 02.CDG"});
        QCOMPARE(relative(disc, media::expandPaths({disc + "/Track 07 [SF].cdg", disc + "/Track 07 [SF].mp3"})),
                 QStringList{"Track 07 [SF].cdg"});
        // A song dropped alone is a song; with pictures it isn't the song of
        // (the .wav beside Track 04's .mp3) both play.
        QCOMPARE(relative(disc, media::expandPaths({disc + "/Track 02.MP3"})), QStringList{"Track 02.MP3"});
        QCOMPARE(relative(disc, media::expandPaths({disc + "/Track 04.cdg", disc + "/Track 04.wav"})),
                 QStringList({"Track 04.cdg", "Track 04.wav"}));
        // Pictures picked with their folder: the track once, where picked.
        QStringList picked = once;
        picked.removeOne("Track 02.CDG");
        picked.prepend("Track 02.CDG");
        QCOMPARE(relative(disc, media::expandPaths({disc + "/Track 02.CDG", disc})), picked);
        QCOMPARE(media::karaokeSongsByName({"Track 10.cdg", "Track 10.wav", "track 10.mp3", "Track 11.ogg"}),
                 (QHash<QString, QString>{{QStringLiteral("track 10"), QStringLiteral("track 10.mp3")},
                                          {QStringLiteral("track 11"), QStringLiteral("Track 11.ogg")}}));

#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
        // On a drive that tells case apart, the MP3 in another case beats
        // the WAV spelled as the pictures are: the pictures play with the
        // song the folder's list leaves out, and the WAV is listed.
        const QString cased = tmp.path() + "/Cased";
        for (const char *name : {"Track 09.cdg", "track 09.mp3", "Track 09.wav"})
            touch(cased, QLatin1String(name));
        QCOMPARE(relative(cased, media::expandPaths({cased})), QStringList({"Track 09.cdg", "Track 09.wav"}));
        QCOMPARE(relative(cased, {media::karaokeSongBeside(cased + "/Track 09.cdg")}), QStringList{"track 09.mp3"});
#endif
    }

    // A Blu-ray 3D disc copied to a drive: each 3D film is there twice, as
    // BDMV/STREAM/00001.m2ts (what a 2D player plays) and as
    // BDMV/STREAM/SSIF/00001.ssif (the same film with the second eye's
    // picture woven in, bigger). A dropped disc lists each film once.
    void blurayThreeDFolderListsEachFilmOnce()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString disc = tmp.path() + "/FILM_3D";
        for (const char *name : {"BDMV/index.bdmv", "BDMV/MovieObject.bdmv", "BDMV/PLAYLIST/00000.mpls",
                                 "BDMV/CLIPINF/00001.clpi", "BDMV/CLIPINF/00002.clpi", "BDMV/BACKUP/index.bdmv",
                                 "BDMV/STREAM/00001.m2ts", "BDMV/STREAM/00002.m2ts", "BDMV/STREAM/00003.M2TS",
                                 "BDMV/STREAM/SSIF/00001.ssif", "BDMV/STREAM/SSIF/00003.SSIF",
                                 // no 2D copy beside it: the 3D one is the only one
                                 "BDMV/STREAM/SSIF/00004.ssif", "CERTIFICATE/id.bdmv"})
            touch(disc, QLatin1String(name));
        const QStringList once{"BDMV/STREAM/00001.m2ts", "BDMV/STREAM/00002.m2ts", "BDMV/STREAM/00003.M2TS",
                               "BDMV/STREAM/SSIF/00004.ssif"};
        QCOMPARE(relative(disc, media::expandPaths({disc})), once);
        QCOMPARE(relative(disc, media::expandPaths({disc + "/BDMV"})), once);
        QCOMPARE(relative(disc, media::expandPaths({disc + "/BDMV/STREAM"})), once);
        // The SSIF folder dropped by itself: the 3D copies are what was asked for
        QCOMPARE(relative(disc, media::expandPaths({disc + "/BDMV/STREAM/SSIF"})),
                 QStringList({"BDMV/STREAM/SSIF/00001.ssif", "BDMV/STREAM/SSIF/00003.SSIF", "BDMV/STREAM/SSIF/00004.ssif"}));
        // The film picked by name with its disc still plays once, where picked
        QCOMPARE(relative(disc, media::expandPaths({disc + "/BDMV/STREAM/00001.m2ts", disc})),
                 QStringList({"BDMV/STREAM/00001.m2ts", "BDMV/STREAM/00002.m2ts", "BDMV/STREAM/00003.M2TS",
                              "BDMV/STREAM/SSIF/00004.ssif"}));
        // Outside a disc too: a .ssif is the copy of the .m2ts of its name,
        // in any case, in the folder above, and only of that one; another
        // type under that name is a film of its own
        const QString other = tmp.path() + "/Films";
        touch(other, "Trip.m2ts");
        touch(other, "3D/trip.SSIF");
        touch(other, "3D/Trip.mkv");
        touch(other, "3D/Concert.ssif");
        touch(other, "3D/More/Trip.ssif");
        QCOMPARE(relative(other, media::expandPaths({other})),
                 QStringList({"Trip.m2ts", "3D/Concert.ssif", "3D/Trip.mkv", "3D/More/Trip.ssif"}));
    }

    // macOS counts a disc's or a camcorder card's folder with its index
    // file in it as one thing, as it does an app: the films in it are listed
    // all the same, from the card, from any folder on the way, and with a
    // clip or a CUE sheet picked too. An app's own films stay out on a Mac,
    // also those of one that holds a BDMV (elsewhere an app is a folder as
    // any other).
    void discAndCardFoldersAreReadThoughAMacTakesThemForOneThing()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *name : {"Card/PRIVATE/AVCHD/BDMV/INDEX.BDM", "Card/PRIVATE/AVCHD/BDMV/MOVIEOBJ.BDM",
                                 "Card/PRIVATE/AVCHD/BDMV/STREAM/00000.MTS", "Card/PRIVATE/AVCHD/BDMV/STREAM/00001.MTS",
                                 "Imports/Trip.avchd/BDMV/INDEX.BDM", "Imports/Trip.avchd/BDMV/STREAM/00002.MTS",
                                 "Imports/disc/bdmv/index.bdmv", "Imports/disc/bdmv/STREAM/00003.m2ts",
                                 "Imports/Tool.app/Contents/Info.plist", "Imports/Tool.app/Contents/Resources/intro.mp4",
                                 "Imports/Tool.app/BDMV/INDEX.BDM", "Imports/Tool.app/BDMV/STREAM/00004.MTS"})
            touch(root, QLatin1String(name));
        const QStringList card{"Card/PRIVATE/AVCHD/BDMV/STREAM/00000.MTS", "Card/PRIVATE/AVCHD/BDMV/STREAM/00001.MTS"};
#ifdef Q_OS_MACOS
        // What this test is about, as this macOS sees it.
        QVERIFY(QFileInfo(root + "/Card/PRIVATE/AVCHD").isBundle());
        QVERIFY(QFileInfo(root + "/Card/PRIVATE/AVCHD/BDMV").isBundle());
        QVERIFY(QFileInfo(root + "/Imports/Trip.avchd").isBundle());
        QVERIFY(QFileInfo(root + "/Imports/Tool.app").isBundle());
#endif
        for (const char *from : {"/Card", "/Card/PRIVATE", "/Card/PRIVATE/AVCHD", "/Card/PRIVATE/AVCHD/BDMV"})
            QCOMPARE(relative(root, media::expandPaths({root + QLatin1String(from)})), card);
        QStringList imports{"Imports/disc/bdmv/STREAM/00003.m2ts"};
#ifndef Q_OS_MACOS
        imports << "Imports/Tool.app/BDMV/STREAM/00004.MTS" << "Imports/Tool.app/Contents/Resources/intro.mp4";
#endif
        imports << "Imports/Trip.avchd/BDMV/STREAM/00002.MTS";
        QStringList listed = relative(root, media::expandPaths({root + "/Imports"}));
        listed.sort();
        imports.sort();
        QCOMPARE(listed, imports);
        // A clip picked with its card plays once, where it was picked.
        QCOMPARE(relative(root, media::expandPaths({root + "/" + card.at(1), root + "/Card"})),
                 QStringList({card.at(1), card.at(0)}));
        // A CUE sheet of the card's clips, picked with the card: the card
        // gives them, once each (Scan::folderGivesFrom()).
        QFile cue(root + "/clips.cue");
        QVERIFY(cue.open(QIODevice::WriteOnly));
        for (const QString &clip : card)
            cue.write("FILE \"" + clip.toUtf8() + "\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
        cue.close();
        QCOMPARE(relative(root, media::expandPaths({root + "/clips.cue", root + "/Card"})), card);
    }

    // A camera card: hundreds of raw photos and their edit files beside a
    // couple of clips. Their extensions say what they are: none is read
    // (even one holding a video's first bytes would stay out), and nothing
    // is left out unread, so the window says only what was added.
    void cameraCardGivesItsClipsAlone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("DCIM/100CANON")));
        const QString card = dir.filePath(QStringLiteral("DCIM/100CANON"));
        const QByteArray video = QByteArray("\0\0\0\x18" "ftypisom\0\0\0\0isomavc1", 24);
        for (int i = 0; i < 300; ++i) {
            QFile file(card + QStringLiteral("/IMG_%1.CR3").arg(i, 4, 10, QLatin1Char('0')));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(video) == video.size());
        }
        for (const char *name : {"DSC0001.ARW", "DSCF0001.RAF", "P0001.ORF", "P1000001.RW2", "IMG_0001.AAE",
                                 "IMG_0001.CR2", "DSC_0001.NEF", "IMG_0001.DNG"}) {
            QFile file(card + QLatin1Char('/') + QLatin1String(name));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(video) == video.size());
        }
        for (const char *name : {"MVI_0001.MP4", "MVI_0002.MP4"})
            QVERIFY(QFile::copy(QStringLiteral(VP_TEST_DATA_DIR "/clip_160x90.mp4"), card + QLatin1Char('/') + QLatin1String(name)));
        QStringList scanned;
        const media::LeftOut leftOut =
            media::scanPaths({dir.filePath(QStringLiteral("DCIM"))}, [&](const QStringList &files) { scanned += files; },
                             [] { return true; });
        QCOMPARE(relative(card, scanned), QStringList({"MVI_0001.MP4", "MVI_0002.MP4"}));
        QVERIFY(!leftOut.any());
        // Named by themselves, a raw photo and its edit file are left out,
        // and told of, as a JPEG is.
        QCOMPARE(media::namedNotMedia({card + QStringLiteral("/IMG_0001.CR3"), card + QStringLiteral("/IMG_0001.AAE")},
                                      {}, media::looksLikeMedia),
                 QStringList({"IMG_0001.CR3", "IMG_0001.AAE"}));
    }

    // --- playlists (M3U, M3U8, PLS) and CUE sheets --------------------------

    void playlistBecomesTheFilesItNames()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *f : {"Album/music/01 One.flac", "Album/music/02 Two.mp3",
                              "Album/music/03 Für Elise.ogg", "Album/Live/a.mkv", "Album/Live/b.mkv",
                              "Album/notes.txt"})
            touch(root, QString::fromUtf8(f));
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(root + "/Album/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        // UTF-8 with a byte-order mark and Windows line ends; comments and
        // #EXTINF lines; a relative path, one with "./", a folder, a file
        // that is not media, a stream, a file that has gone, and a list
        // that names itself (read once).
        write("album.m3u8", "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:2,One\r\nmusic/01 One.flac\r\n\r\n"
                            "./music/03 F\xC3\xBCr Elise.ogg\r\nLive\r\nnotes.txt\r\n"
                            "http://radio.example/stream\r\nmusic/gone.mp3\r\nalbum.m3u8\r\n");
        // A Windows app's list: backslashes, Latin-1 text ("F\xFCr").
        write("windows.m3u", "music\\02 Two.mp3\r\nmusic\\03 F\xFCr Elise.ogg\r\n");
        // PLS: the FileN= lines, by N, whatever their order in the file.
        write("album.pls", "[playlist]\nFile2=music/02 Two.mp3\nTitle2=Two\nFile1=music/01 One.flac\n"
                           "NumberOfEntries=2\nVersion=2\n");
        // A list of lists.
        write("all.m3u", "windows.m3u\nalbum.pls\n");

        const QString album = root + "/Album";
        QCOMPARE(media::expandPaths({album + "/album.m3u8"}),
                 QStringList({album + "/music/01 One.flac", album + QString::fromUtf8("/music/03 Für Elise.ogg"),
                              album + "/Live/a.mkv", album + "/Live/b.mkv", "http://radio.example/stream",
                              album + "/music/gone.mp3"}));
        QCOMPARE(relative(album, media::expandPaths({album + "/windows.m3u"})),
                 QStringList({"music/02 Two.mp3", QString::fromUtf8("music/03 Für Elise.ogg")}));
        QCOMPARE(relative(album, media::expandPaths({QUrl::fromLocalFile(album + "/album.pls").toString()})),
                 QStringList({"music/01 One.flac", "music/02 Two.mp3"}));
        QCOMPARE(relative(album, media::expandPaths({album + "/all.m3u"})),
                 QStringList({"music/02 Two.mp3", QString::fromUtf8("music/03 Für Elise.ogg"),
                              "music/01 One.flac", "music/02 Two.mp3"}));
        // A saved HLS stream is one video in pieces: mpv plays the manifest.
        QDir().mkpath(album + "/stream");
        write("stream/video.m3u8", "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n#EXT-X-MAP:URI=\"init.mp4\"\n"
                                   "#EXTINF:4.0,\nseg0.m4s\n#EXTINF:4.0,\nseg1.m4s\n#EXT-X-ENDLIST\n");
        QCOMPARE(media::expandPaths({album + "/stream/video.m3u8"}), QStringList({album + "/stream/video.m3u8"}));
        // Which opened paths may join the list as a few files, told by the
        // name alone, never the disk (on a network drive a look is a round
        // trip to the server, seconds while a NAS wakes up): videos, songs,
        // a CUE sheet, streams, and a film's subtitles, poster or notes
        // picked with it (adding passes over those). Playlists, and names
        // that tell nothing (they may be folders'), are read in the
        // background, even where the disk would say there is nothing there.
        const QString nowhere = album + "/not-there";
        QVERIFY(media::namesOnlyFiles({album + "/music/01 One.flac", album + "/album.cue", "http://radio.example/x.m3u"}));
        QVERIFY(media::namesOnlyFiles({nowhere + "/Episode 1.mkv", nowhere + "/song.mp3",
                                       QUrl::fromLocalFile(nowhere + "/Film.mp4").toString()}));
        QVERIFY(media::namesOnlyFiles({nowhere + "/Film.mkv", nowhere + "/Film.srt", nowhere + "/poster.jpg",
                                       nowhere + "/Film.nfo", nowhere + "/.DS_Store"}));
        QVERIFY(!media::namesOnlyFiles({album + "/music/01 One.flac", album + "/album.m3u8"}));
        QVERIFY(!media::namesOnlyFiles({QUrl::fromLocalFile(album + "/album.pls").toString()}));
        QVERIFY(!media::namesOnlyFiles({album + "/music"}));
        QVERIFY(!media::namesOnlyFiles({nowhere + "/Episode 1.mkv", nowhere + "/Season 1"}));
        QVERIFY(!media::namesOnlyFiles({nowhere + "/Films/Some.Film.2020"}));
        QVERIFY(!media::namesOnlyFiles({QUrl::fromLocalFile(nowhere + "/Season 1").toString()}));
        // What only the disk tells, asked on a thread of their own
        // (FolderScan::look()): a folder named like a video, or like
        // subtitles, is still a folder, and is read as one.
        QDir().mkpath(album + "/Trip.mp4");
        QDir().mkpath(album + "/Subs.srt");
        QVERIFY(media::namesOnlyFiles({album + "/Trip.mp4"}));
        QVERIFY(media::anyFolder({album + "/music/01 One.flac", album + "/Trip.mp4"}));
        QVERIFY(media::anyFolder({QUrl::fromLocalFile(album + "/Trip.mp4").toString()}));
        QVERIFY(media::anyFolder({album + "/Subs.srt"}));
        QVERIFY(!media::anyFolder({album + "/music/01 One.flac", album + "/album.cue", nowhere + "/Film.mkv",
                                   nowhere + "/Film.srt", "http://radio.example/x.m3u"}));
        // The limit counts what a playlist gives.
        QCOMPARE(media::expandPaths({album + "/album.m3u8"}, 2).size(), 2);
        // The Open dialog shows playlists and CUE sheets.
        const QStringList patterns = media::mediaNamePatterns();
        for (const char *p : {"*.m3u", "*.m3u8", "*.pls", "*.cue"})
            QVERIFY2(patterns.contains(QLatin1String(p)), p);
    }

    // The links in a playlist, whichever kind of list names them, stay in
    // the list as they were written, for the player to open or to say why it
    // doesn't: only files and web streams open (playback::mayOpen()), and no
    // way of writing another link makes it one of those.
    void linksInAPlaylistOpenOnlyAsWebStreams()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(tmp.filePath(QLatin1String(name)));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        const auto opened = [&](const char *name) {
            QStringList links;
            for (const QString &file : media::expandPaths({tmp.filePath(QLatin1String(name))})) {
                if (playback::mayOpen(file))
                    links.append(file);
            }
            return links;
        };
        const QStringList web{"http://radio.example/stream", "HTTPS://radio.example/a.m3u8", "rtsp://camera.example/1"};
        write("web.m3u", "#EXTM3U\nhttp://radio.example/stream\n  HTTPS://radio.example/a.m3u8  \nrtsp://camera.example/1\n");
        QCOMPARE(opened("web.m3u"), web);
        write("web.pls", "[playlist]\nFile1=http://radio.example/stream\nFile2= HTTPS://radio.example/a.m3u8\n"
                         "File3=rtsp://camera.example/1\n");
        QCOMPARE(opened("web.pls"), web);

        const QStringList others{"av://lavfi:testsrc", "AV://lavfi:testsrc", "edl://a.mp4", "lavf://http://radio.example/a",
                                 "memory://text", "archive://a.zip", "vpwav://a.wav", "%61v://lavfi:testsrc"};
        QByteArray m3u = "#EXTM3U\n", pls = "[playlist]\n";
        for (qsizetype i = 0; i < others.size(); ++i) {
            m3u += "  " + others.at(i).toUtf8() + "\n";
            pls += "File" + QByteArray::number(i + 1) + "= " + others.at(i).toUtf8() + "\n";
        }
        write("others.m3u", m3u);
        write("others.m3u8", m3u);
        write("others.pls", pls);
        write("list.m3u", "others.m3u\nothers.pls\n");   // a list of lists
        for (const char *name : {"others.m3u", "others.m3u8", "others.pls", "list.m3u"}) {
            const QStringList files = media::expandPaths({tmp.filePath(QLatin1String(name))});
            QVERIFY2(files.size() >= others.size(), name);   // none dropped without a word
            for (const QString &file : files) {
                QVERIFY2(others.contains(file), qPrintable(file));
                QVERIFY2(!playback::mayOpen(file), qPrintable(file));
            }
        }
        // As a file's address, with its slashes written as they are or in
        // code: a file of an odd name, if anything.
        write("address.m3u", "file:av://lavfi:testsrc\nfile:av%3A%2F%2Flavfi:testsrc\nfile:///av://lavfi:testsrc\nav:\\\\lavfi:testsrc\n");
        for (const QString &file : media::expandPaths({tmp.filePath(QStringLiteral("address.m3u"))}))
            QVERIFY2(!file.contains(QLatin1String("://")) || !playback::mayOpen(file), qPrintable(file));
        // A CUE sheet that names a link is the sheet alone.
        write("disc.cue", "FILE \"av://lavfi:testsrc\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
        QCOMPARE(media::expandPaths({tmp.filePath(QStringLiteral("disc.cue"))}),
                 QStringList({tmp.filePath(QStringLiteral("disc.cue"))}));
    }

    void playlistsInAFolderOrBesideTheirFilesAreNotReadTwice()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *f : {"01 One.flac", "02 Two.flac", "album.flac", "album.cue"})
            touch(root, f);
        QFile list(root + "/album.m3u");
        QVERIFY(list.open(QIODevice::WriteOnly));
        list.write("01 One.flac\n02 Two.flac\n");
        list.close();
        // The folder: its media files once, no playlist or CUE sheet.
        QCOMPARE(relative(root, media::expandPaths({root})),
                 QStringList({"01 One.flac", "02 Two.flac", "album.flac"}));
        // All its files selected and dropped: the files once.
        QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(
                     {root + "/album.m3u", root + "/02 Two.flac", root + "/01 One.flac"}))),
                 QStringList({"01 One.flac", "02 Two.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/album.flac", root + "/album.cue"})),
                 QStringList({"album.flac"}));
        // A cover picture or subtitle picked with it plays nothing: the playlist stays.
        touch(root, "cover.jpg");
        QCOMPARE(relative(root, media::expandPaths({root + "/album.m3u", root + "/cover.jpg"})),
                 QStringList({"01 One.flac", "02 Two.flac"}));
        // Alone, each opens: the playlist as its files, the CUE sheet as itself
        // (mpv plays the file it names, its tracks as chapters).
        QCOMPARE(relative(root, media::expandPaths({root + "/album.m3u"})), QStringList({"01 One.flac", "02 Two.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/album.cue"})), QStringList({"album.cue"}));
    }

    void playlistPickedWithOtherFilesStillPlays()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        const QString album = root + "/Album";
        for (const char *f : {"Album/01 One.flac", "Album/02 Two.flac", "Album/03 Three.flac",
                              "Album/stray.mkv", "Album/disc.flac", "Album/rip.flac", "Other/x.mkv"})
            touch(root, f);
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(root + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        write("Album/album.m3u", "01 One.flac\n02 Two.flac\n03 Three.flac\n");
        const auto pick = [](const QStringList &paths) { return media::expandPaths(media::orderDroppedItems(paths)); };

        // A playlist and one unrelated video from its folder: both play.
        QCOMPARE(relative(album, pick({album + "/album.m3u", album + "/stray.mkv"})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac", "stray.mkv"}));
        // Picked by URL, as a drop hands them over: the same.
        QCOMPARE(relative(album, pick({QUrl::fromLocalFile(album + "/album.m3u").toString(),
                                       QUrl::fromLocalFile(album + "/stray.mkv").toString()})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac", "stray.mkv"}));
        // And the whole album picked by URL: each song once.
        QCOMPARE(relative(album, pick({QUrl::fromLocalFile(album + "/album.m3u").toString(),
                                       QUrl::fromLocalFile(album + "/01 One.flac").toString(),
                                       QUrl::fromLocalFile(album + "/02 Two.flac").toString(),
                                       QUrl::fromLocalFile(album + "/03 Three.flac").toString()})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac"}));
        // A video from another folder with it: both play.
        QCOMPARE(relative(root, pick({album + "/album.m3u", root + "/Other/x.mkv"})),
                 QStringList({"Album/01 One.flac", "Album/02 Two.flac", "Album/03 Three.flac", "Other/x.mkv"}));

        // All of the album selected, playlist too: each song once.
        QCOMPARE(relative(album, pick({album + "/album.m3u", album + "/01 One.flac", album + "/02 Two.flac",
                                       album + "/03 Three.flac"})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac"}));
        // Some of its songs and the playlist: the songs picked once, and the
        // one that wasn't picked still plays, where the playlist stands.
        QCOMPARE(relative(album, pick({album + "/01 One.flac", album + "/02 Two.flac", album + "/album.m3u"})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac"}));

        // A playlist that names a picked song in any way it may be written
        // (absolute, "./", backslashes, file: URL, through another folder),
        // a file in another folder, and a file that has gone (an out of
        // date list): the song once, the other folder's file, nothing for
        // the file that has gone.
        write("Album/mixed.m3u", "./02 Two.flac\n" + album.toUtf8() + "/02 Two.flac\n"
                                 "..\\Album\\02 Two.flac\n"
                                 + QUrl::fromLocalFile(album + "/02 Two.flac").toEncoded() + "\n"
                                 "../Other/x.mkv\ngone.mp3\n");
        QCOMPARE(relative(root, pick({album + "/02 Two.flac", album + "/mixed.m3u"})),
                 QStringList({"Album/02 Two.flac", "Other/x.mkv"}));
        // Picked with nothing it names, the same list plays as written, the
        // file that has gone too (reported when it comes up).
        QCOMPARE(relative(root, pick({album + "/mixed.m3u", album + "/stray.mkv"})),
                 QStringList({"Album/02 Two.flac", "Album/02 Two.flac", "Album/02 Two.flac", "Album/02 Two.flac",
                              "Other/x.mkv", "Album/gone.mp3", "Album/stray.mkv"}));

        // Two playlists with all the songs: each song once. Two playlists
        // alone: each as written.
        write("Album/best.m3u", "03 Three.flac\n01 One.flac\n");
        QCOMPARE(relative(album, pick({album + "/album.m3u", album + "/best.m3u", album + "/01 One.flac",
                                       album + "/02 Two.flac", album + "/03 Three.flac"})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac"}));
        QCOMPARE(relative(album, pick({album + "/album.m3u", album + "/best.m3u"})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac", "03 Three.flac", "01 One.flac"}));
        // A list of lists picked with a song: that song isn't played again.
        write("Album/outer.m3u", "best.m3u\n");
        QCOMPARE(relative(album, pick({album + "/outer.m3u", album + "/01 One.flac"})),
                 QStringList({"01 One.flac", "03 Three.flac"}));
        // And when that outer list names a picked song itself, a list it
        // names stays quiet about its files that have gone too.
        write("Album/stale.m3u", "gone.mp3\n02 Two.flac\n");
        write("Album/outer2.m3u", "01 One.flac\nstale.m3u\n");
        QCOMPARE(relative(album, pick({album + "/outer2.m3u", album + "/01 One.flac"})),
                 QStringList({"01 One.flac", "02 Two.flac"}));

        // The folder with its songs and playlist: each song once, as before.
        QCOMPARE(relative(album, media::expandPaths({album})),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac", "disc.flac", "rip.flac", "stray.mkv"}));
        // A playlist that names that folder, picked with a song of it: the
        // folder's other files, the song once.
        write("Album/here.m3u", ".\n");
        QCOMPARE(relative(album, pick({album + "/here.m3u", album + "/02 Two.flac"})),
                 QStringList({"02 Two.flac", "01 One.flac", "03 Three.flac", "disc.flac", "rip.flac", "stray.mkv"}));

        // CUE sheets: one for a picked file is left out (mpv plays a sheet
        // whole), by the file it names, by that name with another extension
        // (written for a .wav, ripped to .flac), or by its own name; one
        // picked with an unrelated file plays.
        write("Album/disc.cue", "REM GENRE Rock\nFILE \"disc.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
        write("Album/sheet.cue", "FILE rip.wav WAVE\n  TRACK 01 AUDIO\n");
        QCOMPARE(relative(album, pick({album + "/disc.cue", album + "/disc.flac"})), QStringList({"disc.flac"}));
        QCOMPARE(relative(album, pick({album + "/sheet.cue", album + "/rip.flac"})), QStringList({"rip.flac"}));
        QCOMPARE(relative(album, pick({album + "/disc.cue", album + "/stray.mkv"})),
                 QStringList({"disc.cue", "stray.mkv"}));

#ifdef Q_OS_UNIX
        // A song picked through a link to it is the same song.
        QVERIFY(QFile::link(album + "/01 One.flac", root + "/one-link.flac"));
        QCOMPARE(relative(album, pick({album + "/album.m3u", root + "/one-link.flac"})),
                 QStringList({"02 Two.flac", "03 Three.flac", "../one-link.flac"}));
        // And a list that names the song through the link, picked with the song.
        write("Album/linked.m3u", "../one-link.flac\n02 Two.flac\n");
        QCOMPARE(relative(album, pick({album + "/01 One.flac", album + "/linked.m3u"})),
                 QStringList({"01 One.flac", "02 Two.flac"}));
        // A CUE sheet for a link to the picked file is for that file.
        QVERIFY(QFile::link(album + "/disc.flac", root + "/disc-link.flac"));
        write("Album/linked.cue", "FILE \"../disc-link.flac\" WAVE\n  TRACK 01 AUDIO\n");
        QCOMPARE(relative(album, pick({album + "/linked.cue", album + "/disc.flac"})), QStringList({"disc.flac"}));
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // Drives that ignore case: a list that writes a name in other case
        // names the same song.
        write("Album/upper.m3u", "01 ONE.FLAC\n02 Two.flac\n");
        QCOMPARE(relative(album, pick({album + "/upper.m3u", album + "/01 One.flac"})).size(), 2);
#endif
    }

    void folderPickedWithItsPlaylistPlaysEachFileOnce()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString album = tmp.path() + "/Album";
        for (const char *f : {"01 One.flac", "02 Two.flac", "03 Three.flac", "stray.mkv"})
            touch(album, f);
        QFile list(album + "/album.m3u");
        QVERIFY(list.open(QIODevice::WriteOnly));
        list.write("01 One.flac\n02 Two.flac\n03 Three.flac\n");
        list.close();
        const auto pick = [](const QStringList &paths) { return media::expandPaths(media::orderDroppedItems(paths)); };
        const QStringList all = {"01 One.flac", "02 Two.flac", "03 Three.flac", "stray.mkv"};

        // The folder, its playlist and one of its songs: each file once.
        QCOMPARE(relative(album, pick({album, album + "/album.m3u", album + "/01 One.flac"})), all);
        // The folder and its playlist.
        QCOMPARE(relative(album, pick({album + "/album.m3u", album})), all);
        // The folder and one of its songs: that song first, the rest once.
        QCOMPARE(relative(album, pick({album, album + "/02 Two.flac"})),
                 QStringList({"02 Two.flac", "01 One.flac", "03 Three.flac", "stray.mkv"}));
        // A folder alone, and a playlist alone, as before.
        QCOMPARE(relative(album, pick({album})), all);
        QCOMPARE(relative(album, pick({album + "/album.m3u"})), all.mid(0, 3));

        // In the order given (a command line, which may name the folder
        // first): still each file once.
        const auto sorted = [&album](const QStringList &files) {
            QStringList names = relative(album, files);
            names.sort();
            return names;
        };
        QCOMPARE(sorted(media::expandPaths({album, album + "/album.m3u", album + "/01 One.flac"})), all);
        QCOMPARE(sorted(media::expandPaths({album, album + "/02 Two.flac"})), all);
        QCOMPARE(sorted(media::expandPaths({album, album + "/album.m3u"})), all);
        QCOMPARE(relative(album, media::expandPaths({album + "/album.m3u", album})), all);
        // A file picked twice plays twice: only a folder or a list doesn't
        // give again what was picked.
        QCOMPARE(relative(album, media::expandPaths({album + "/stray.mkv", album + "/01 One.flac", album + "/stray.mkv"})),
                 QStringList({"stray.mkv", "01 One.flac", "stray.mkv"}));
    }

    void bigPlaylistCheckKeepsToTheLimit()
    {
        // A playlist picked with a file is first checked for whether it
        // names that file (the "select all" of an album). For a big list,
        // that check looks only as far as files can still play: on a slow
        // drive each look is a round trip.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QStringList paths = bigListAndASong(tmp.path());
        int looks = 0;
        media::setDiskLookHookForTests([&looks](const QString &) { ++looks; });
        const auto noHook = qScopeGuard([] { media::setDiskLookHookForTests({}); });
        // One look for each file that plays (and its folder), not one for
        // each entry, nor two for one.
        const QStringList files = media::expandPaths(paths, 50);
        QCOMPARE(files.size(), 50);
        QCOMPARE(relative(tmp.path(), files.mid(0, 2)), QStringList({"Many/song 0.mp3", "Many/song 1.mp3"}));
        QVERIFY2(looks <= 50 + 5, qPrintable(QString::number(looks)));
    }

    void bigPlaylistCheckStopsWhenStopped()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QStringList paths = bigListAndASong(tmp.path());
        int looks = 0;
        media::setDiskLookHookForTests([&looks](const QString &) { ++looks; });
        const auto noHook = qScopeGuard([] { media::setDiskLookHookForTests({}); });
        // Stopped while it checks the list: it stops looking.
        QStringList given;
        media::scanPaths(
            paths, [&given](QStringList f) { given += f; }, [&looks] { return looks < 5; });
        QVERIFY2(looks <= 10, qPrintable(QString::number(looks)));
        QVERIFY(given.isEmpty());
    }

    void songPickedThroughALink()
    {
#ifdef Q_OS_WIN
        VP_SKIP("File links need extra rights on Windows");
#else
        // The list names the picked song only through a link: it is still
        // the album's own list, so its out-of-date entry is left out.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        touch(root, "Album/01 One.flac");
        touch(root, "Album/02 Two.flac");
        QVERIFY(QFile::link(root + "/Album/01 One.flac", root + "/one-link.flac"));
        QFile list(root + "/Album/linked.m3u");
        QVERIFY(list.open(QIODevice::WriteOnly));
        list.write("gone.mp3\n../one-link.flac\n");
        list.close();
        QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(
                                    {root + "/Album/linked.m3u", root + "/Album/01 One.flac"}))),
                 QStringList({"Album/01 One.flac"}));
        // A list that names the song's folder, picked with the song through
        // the link: the folder gives the song's file only once.
        QFile here(root + "/Album/here.m3u");
        QVERIFY(here.open(QIODevice::WriteOnly));
        here.write(".\n");
        here.close();
        QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(
                                    {root + "/one-link.flac", root + "/Album/here.m3u"}))),
                 QStringList({"Album/02 Two.flac", "one-link.flac"}));
        // A CUE sheet with a file for each track, picked with a link to one
        // of them: each track once, in the sheet's order.
        touch(root, "Cue/01.flac");
        touch(root, "Cue/02.flac");
        QFile sheet(root + "/Cue/disc.cue");
        QVERIFY(sheet.open(QIODevice::WriteOnly));
        sheet.write("FILE \"01.flac\" WAVE\n  TRACK 01 AUDIO\nFILE \"02.flac\" WAVE\n  TRACK 02 AUDIO\n");
        sheet.close();
        QVERIFY(QFile::link(root + "/Cue/01.flac", root + "/track-link.flac"));
        QCOMPARE(relative(root, media::expandPaths({root + "/Cue/disc.cue", root + "/track-link.flac"})),
                 QStringList({"Cue/01.flac", "Cue/02.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/track-link.flac", root + "/Cue/disc.cue"})),
                 QStringList({"track-link.flac", "Cue/02.flac"}));
#endif
    }

    void pickedSongLateInAStaleListStillPlays()
    {
        // Near the limit, a list's gone entries take no place: the check
        // for whether it names a picked song looks at all of it.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString album = tmp.path() + "/Album";
        touch(album, "other.flac");
        touch(album, "picked.flac");
        QFile list(album + "/list.m3u");
        QVERIFY(list.open(QIODevice::WriteOnly));
        list.write("gone.mp3\nother.flac\npicked.flac\n");
        list.close();
        QCOMPARE(relative(album, media::expandPaths(media::orderDroppedItems({album + "/list.m3u", album + "/picked.flac"}), 2)),
                 QStringList({"other.flac", "picked.flac"}));
    }

    void outOfDateListKeepsEntriesOfAnUnpluggedDrive()
    {
        // Picked with its song, a list leaves out files that have gone from
        // a folder that is there; one on a drive or share that isn't there
        // is kept, so it is reported, not lost without a word.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString album = tmp.path() + "/Album";
        touch(album, "01 One.flac");
        const QString unplugged = tmp.path() + "/Unplugged/Music/x.mp3";
        QFile list(album + "/album.m3u");
        QVERIFY(list.open(QIODevice::WriteOnly));
        list.write("gone.mp3\n" + unplugged.toUtf8() + "\n01 One.flac\n");
        list.close();
        QCOMPARE(media::expandPaths(media::orderDroppedItems({album + "/album.m3u", album + "/01 One.flac"})),
                 QStringList({album + "/01 One.flac", unplugged}));
    }

    void cueSheetWithAFileForEachTrack()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *f : {"01.flac", "02.flac", "03.flac", "rip/01 A.flac", "rip/02 B.flac"})
            touch(root, f);
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(root + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        write("disc.cue", "FILE \"01.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                          "FILE \"02.flac\" WAVE\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n"
                          "FILE \"03.flac\" WAVE\n  TRACK 03 AUDIO\n    INDEX 01 00:00:00\n");
        // Written for .wav files, ripped to .flac.
        write("rip/rip.cue", "FILE \"01 A.wav\" WAVE\n  TRACK 01 AUDIO\nFILE \"02 B.wav\" WAVE\n  TRACK 02 AUDIO\n");
        const auto pick = [](const QStringList &paths) { return media::expandPaths(media::orderDroppedItems(paths)); };

        // The sheet and one track: every track once (the picked one first).
        QCOMPARE(relative(root, pick({root + "/disc.cue", root + "/01.flac"})),
                 QStringList({"01.flac", "02.flac", "03.flac"}));
        QCOMPARE(relative(root, pick({root + "/disc.cue", root + "/02.flac"})),
                 QStringList({"02.flac", "01.flac", "03.flac"}));
        // The sheet and all its tracks: each once.
        QCOMPARE(relative(root, pick({root + "/disc.cue", root + "/01.flac", root + "/02.flac", root + "/03.flac"})),
                 QStringList({"01.flac", "02.flac", "03.flac"}));
        QCOMPARE(relative(root, pick({root + "/rip/rip.cue", root + "/rip/02 B.flac"})),
                 QStringList({"rip/02 B.flac", "rip/01 A.flac"}));
        // In the order given (a command line naming the sheet first): the
        // tracks in the sheet's order, each once.
        QCOMPARE(relative(root, media::expandPaths({root + "/disc.cue", root + "/02.flac"})),
                 QStringList({"01.flac", "02.flac", "03.flac"}));
        // The sheet alone plays as itself, as before.
        QCOMPARE(relative(root, pick({root + "/disc.cue"})), QStringList({"disc.cue"}));
    }

    void folderPickedWithItsCueSheetPlaysEachTrackOnce()
    {
        // An album's folder picked together with its own CUE sheet, and no
        // track: each track once, in any order of picking (the sheet must
        // not play the album a second time after the folder's files).
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *f : {"Cue/01.flac", "Cue/02.flac", "Cue/03.flac", "Cue/bonus.mkv", "Rip/album.flac",
                              "Wav/album.flac", "NoFile/live.flac", "Img/disc.bin", "Other/other.mkv"})
            touch(root, f);
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(root + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        // A file for each track.
        write("Cue/disc.cue", "FILE \"01.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                              "FILE \"02.flac\" WAVE\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n"
                              "FILE \"03.flac\" WAVE\n  TRACK 03 AUDIO\n    INDEX 01 00:00:00\n");
        // One file for the whole album: as named, written for a .wav that
        // was ripped to .flac, and with no FILE line (named like the sheet).
        write("Rip/album.cue", "FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                               "  TRACK 02 AUDIO\n    INDEX 01 03:00:00\n");
        write("Wav/album.cue", "FILE \"album.wav\" WAVE\n  TRACK 01 AUDIO\n  TRACK 02 AUDIO\n");
        write("NoFile/live.cue", "TITLE \"Live\"\n  TRACK 01 AUDIO\n");
        // A CD image, which no folder plays.
        write("Img/disc.cue", "FILE \"disc.bin\" BINARY\n  TRACK 01 AUDIO\n");
        const auto pick = [](const QStringList &paths) { return media::expandPaths(media::orderDroppedItems(paths)); };
        const auto both = [&root](const QString &folder, const QString &sheet) {
            // Command line, the folder first and the sheet first; then a drop.
            const QString f = root + "/" + folder;
            const QString c = f + "/" + sheet;
            return QList<QStringList>{relative(root, media::expandPaths({f, c})),
                                      relative(root, media::expandPaths({c, f})),
                                      relative(root, media::expandPaths(media::orderDroppedItems({f, c}))),
                                      relative(root, media::expandPaths(media::orderDroppedItems({c, f})))};
        };

        const QStringList tracks = {"Cue/01.flac", "Cue/02.flac", "Cue/03.flac", "Cue/bonus.mkv"};
        for (const QStringList &got : both("Cue", "disc.cue"))
            QCOMPARE(got, tracks);
        for (const QStringList &got : both("Rip", "album.cue"))
            QCOMPARE(got, QStringList({"Rip/album.flac"}));
        for (const QStringList &got : both("Wav", "album.cue"))
            QCOMPARE(got, QStringList({"Wav/album.flac"}));
        for (const QStringList &got : both("NoFile", "live.cue"))
            QCOMPARE(got, QStringList({"NoFile/live.flac"}));

        // The sheet in a folder below the one picked: still its folder.
        QStringList all = relative(root, media::expandPaths({root, root + "/Cue/disc.cue"}));
        QCOMPARE(all.count("Cue/01.flac"), 1);
        QCOMPARE(all.count("Rip/album.flac"), 1);
        QVERIFY(!all.contains("Cue/disc.cue"));
        all = relative(root, pick({root + "/Rip/album.cue", root}));
        QCOMPARE(all.count("Rip/album.flac"), 1);
        QVERIFY(!all.contains("Rip/album.cue"));

        // A sheet for a CD image plays: the folder gives nothing of it.
        for (const QStringList &got : both("Img", "disc.cue"))
            QCOMPARE(got, QStringList({"Img/disc.cue"}));
        // A sheet for a file that the folder's scan leaves out (in a hidden
        // folder, or hidden itself) plays: the folder doesn't give the file.
        touch(root, "Music/.archive/album.flac");
        touch(root, "Music/Vault/album.flac");
        write("Music/album.cue", "FILE \".archive/album.flac\" WAVE\n  TRACK 01 AUDIO\n");
        write("Music/vault.cue", "FILE \"Vault/album.flac\" WAVE\n  TRACK 01 AUDIO\n");
        // As on Windows, where a dot folder has no hidden mark: the scan
        // still leaves it out by its name.
        media::setHiddenCheckForTests([](const QFileInfo &) { return false; });
        const QList<QStringList> dotFolder = both("Music", "album.cue");
        media::setHiddenCheckForTests({});
        for (QStringList got : dotFolder) {
            got.sort();   // the sheet where it was picked, before or after the folder's files
            QCOMPARE(got, QStringList({"Music/Vault/album.flac", "Music/album.cue"}));
        }
        media::setHiddenCheckForTests([](const QFileInfo &e) { return e.fileName() == QLatin1String("Vault"); });
        const QStringList hiddenVault = relative(root, pick({root + "/Music/vault.cue", root + "/Music"}));
        media::setHiddenCheckForTests({});
        QCOMPARE(hiddenVault, QStringList({"Music/vault.cue"}));
        // A file with a hidden mark beside its sheet (as Windows marks one).
        touch(root, "Music/secret.flac");
        write("Music/secret.cue", "FILE \"secret.flac\" WAVE\n  TRACK 01 AUDIO\n");
        media::setHiddenCheckForTests([](const QFileInfo &e) { return e.fileName() == QLatin1String("secret.flac"); });
        const QStringList hiddenFile = relative(root, pick({root + "/Music/secret.cue", root + "/Music"}));
        media::setHiddenCheckForTests({});
        QCOMPARE(hiddenFile, QStringList({"Music/secret.cue", "Music/Vault/album.flac"}));
        // The sheet's file plays where the sheet was picked (dropped files
        // before folders), then the folder's other files.
        QCOMPARE(relative(root, pick({root + "/Music/vault.cue", root + "/Music"})),
                 QStringList({"Music/Vault/album.flac", "Music/secret.flac"}));

        // A sheet picked with a folder that isn't its own plays, as before.
        QCOMPARE(relative(root, media::expandPaths({root + "/Cue/disc.cue", root + "/Other"})),
                 QStringList({"Cue/disc.cue", "Other/other.mkv"}));
        QCOMPARE(relative(root, pick({root + "/Rip/album.cue", root + "/Other"})),
                 QStringList({"Rip/album.cue", "Other/other.mkv"}));
        // A track picked twice on purpose, around its sheet and folder,
        // still plays twice.
        QCOMPARE(relative(root, media::expandPaths({root + "/Cue/01.flac", root + "/Cue/disc.cue", root + "/Cue",
                                                    root + "/Cue/01.flac"})),
                 QStringList({"Cue/01.flac", "Cue/02.flac", "Cue/03.flac", "Cue/bonus.mkv", "Cue/01.flac"}));

#ifdef Q_OS_UNIX
        // The folder picked through a link to it.
        QVERIFY(QFile::link(root + "/Rip", root + "/rip-link"));
        QCOMPARE(relative(root, media::expandPaths({root + "/rip-link", root + "/Rip/album.cue"})),
                 QStringList({"rip-link/album.flac"}));
        // And the sheet picked through it, with the folder by its own path:
        // the sheet, first, gives the album by its path.
        QCOMPARE(relative(root, media::expandPaths({root + "/rip-link/album.cue", root + "/Rip"})),
                 QStringList({"rip-link/album.flac"}));
#endif
    }

    void oneFileRipPlaysWhereItsSheetWasPicked()
    {
        // A big folder dropped with the CUE sheet of a one-file rip inside
        // it (album.flac and album.cue): the album plays once, where the
        // sheet comes, as a sheet with a file for each track does, and
        // isn't lost when the folder fills the list.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (int i = 0; i < 5; ++i)
            touch(root, QStringLiteral("A/%1.flac").arg(i));
        for (const char *f : {"Rip/album.flac", "Cue/01.flac", "Cue/02.flac", "Gone/other.flac"})
            touch(root, f);
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(root + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        write("Rip/album.cue", "FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                               "  TRACK 02 AUDIO\n    INDEX 01 03:00:00\n");
        write("Cue/disc.cue", "FILE \"01.flac\" WAVE\n  TRACK 01 AUDIO\nFILE \"02.flac\" WAVE\n  TRACK 02 AUDIO\n");
        write("Gone/gone.cue", "FILE \"gone.flac\" WAVE\n  TRACK 01 AUDIO\n");
        const QString sheet = root + "/Rip/album.cue";
        const QStringList folder = {"A/0.flac", "A/1.flac", "A/2.flac", "A/3.flac", "A/4.flac",
                                    "Cue/01.flac", "Cue/02.flac", "Gone/other.flac"};

        // Dropped, in either order: the sheet (a file) comes first.
        for (const QStringList &drop : {QStringList{root, sheet}, QStringList{sheet, root}}) {
            QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(drop))),
                     QStringList{"Rip/album.flac"} + folder);
            // The folder alone would fill the list: the album still plays.
            QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(drop), 3)),
                     QStringList({"Rip/album.flac", "A/0.flac", "A/1.flac"}));
            QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems(drop), 1)),
                     QStringList({"Rip/album.flac"}));
        }
        // On the command line, in the order given: once either way.
        QCOMPARE(relative(root, media::expandPaths({sheet, root})), QStringList{"Rip/album.flac"} + folder);
        QCOMPARE(relative(root, media::expandPaths({root, sheet})), folder + QStringList{"Rip/album.flac"});
        QCOMPARE(relative(root, media::expandPaths({root, sheet}, 3)),
                 QStringList({"A/0.flac", "A/1.flac", "A/2.flac"}));
        // The same for a sheet with a file for each track, as before.
        QCOMPARE(relative(root, media::expandPaths(media::orderDroppedItems({root, root + "/Cue/disc.cue"}), 3)),
                 QStringList({"Cue/01.flac", "Cue/02.flac", "A/0.flac"}));

        // What the sheet did before stays: alone it plays as the sheet; with
        // its own file picked, that file plays once, where it was picked; a
        // sheet whose file is gone plays as the sheet, beside its folder.
        QCOMPARE(relative(root, media::expandPaths({sheet})), QStringList({"Rip/album.cue"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Rip/album.flac", sheet})),
                 QStringList({"Rip/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({sheet, root + "/Rip/album.flac"})),
                 QStringList({"Rip/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Rip/album.flac", sheet, root + "/Rip"})),
                 QStringList({"Rip/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Gone/gone.cue", root + "/Gone"})),
                 QStringList({"Gone/gone.cue", "Gone/other.flac"}));

#ifdef Q_OS_UNIX
        // The folder or the sheet picked through a link, the other by its
        // own path: still once, for both kinds of sheet.
        QVERIFY(QFile::link(root + "/Rip", root + "/rip-link"));
        QVERIFY(QFile::link(root + "/Cue", root + "/cue-link"));
        QCOMPARE(relative(root, media::expandPaths({root + "/Rip/album.cue", root + "/rip-link"})),
                 QStringList({"Rip/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/rip-link", root + "/Rip/album.cue"})),
                 QStringList({"rip-link/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Rip", root + "/rip-link/album.cue"})),
                 QStringList({"Rip/album.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Cue/disc.cue", root + "/cue-link"})),
                 QStringList({"Cue/01.flac", "Cue/02.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/cue-link/disc.cue", root + "/Cue"})),
                 QStringList({"cue-link/01.flac", "cue-link/02.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/cue-link", root + "/Cue/disc.cue"})),
                 QStringList({"cue-link/01.flac", "cue-link/02.flac"}));
        QCOMPARE(relative(root, media::expandPaths({root + "/Cue", root + "/cue-link/disc.cue"})),
                 QStringList({"Cue/01.flac", "Cue/02.flac"}));
#endif
    }

    void cueSheetsAndPlaylistsAsAppsWriteThem()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *f : {"t.flac", "my song.flac", "c.flac", "u.flac", "a.flac", "b.flac", "Track #1.flac"})
            touch(root, QString::fromUtf8(f));
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(root + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        // CUE sheets for a picked file, each left out: a tab after FILE, a
        // name with spaces and no type, old Mac line ends (CR alone), and
        // UTF-16 text with a byte-order mark.
        write("tab.cue", "FILE\t\"t.flac\" WAVE\n  TRACK 01 AUDIO\n");
        write("spaces.cue", "FILE my song.flac\n  TRACK 01 AUDIO\n");
        write("cr.cue", "REM GENRE Rock\rFILE \"c.flac\" WAVE\r  TRACK 01 AUDIO\r");
        QString utf16Text = QStringLiteral("FILE \"u.flac\" WAVE\r\n  TRACK 01 AUDIO\r\n");
        QByteArray utf16("\xFF\xFE");
        for (const QChar c : utf16Text) {
            utf16.append(char(c.unicode() & 0xFF));
            utf16.append(char(c.unicode() >> 8));
        }
        write("utf16.cue", utf16);
        const auto pick = [](const QStringList &paths) { return media::expandPaths(media::orderDroppedItems(paths)); };
        QCOMPARE(relative(root, pick({root + "/tab.cue", root + "/t.flac"})), QStringList({"t.flac"}));
        QCOMPARE(relative(root, pick({root + "/spaces.cue", root + "/my song.flac"})), QStringList({"my song.flac"}));
        QCOMPARE(relative(root, pick({root + "/cr.cue", root + "/c.flac"})), QStringList({"c.flac"}));
        QCOMPARE(relative(root, pick({root + "/utf16.cue", root + "/u.flac"})), QStringList({"u.flac"}));

        // A playlist with CR alone at line ends, and one whose file: URL
        // has a "#" written as it is (part of the name).
        write("cr.m3u", "a.flac\rb.flac\r");
        QCOMPARE(relative(root, media::expandPaths({root + "/cr.m3u"})), QStringList({"a.flac", "b.flac"}));
        write("hash.m3u", QUrl::fromLocalFile(root + "/Track ").toEncoded() + "#1.flac\n");
        QCOMPARE(relative(root, media::expandPaths({root + "/hash.m3u"})), QStringList({"Track #1.flac"}));
    }

    // --- opening folders ----------------------------------------------------

    void folderScanOrderAndFilter()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + "/Show";
        for (const char *f : {"Episode 10.mkv", "Episode 2.mp4", "Episode 1.avi", "song.FLAC",
                              "cover.jpg", "notes.txt", "Episode 1.srt", ".hidden.mp4", "._Episode 1.avi",
                              "Extras/b.webm", "Extras/a.mov", "Extras/readme.txt",
                              "Season 10/x.mkv", "Season 2/s2e1.mkv", "Season 2/Deeper/z.mp3",
                              ".git/objects/x.mp4", "Empty/.keep"})
            touch(root, f);

        const QStringList files = media::expandPaths({root});
        QCOMPARE(relative(root, files), QStringList({
                                            "Episode 1.avi",
                                            "Episode 2.mp4",
                                            "Episode 10.mkv",
                                            "song.FLAC",
                                            "Extras/a.mov",
                                            "Extras/b.webm",
                                            "Season 2/s2e1.mkv",
                                            "Season 2/Deeper/z.mp3",
                                            "Season 10/x.mkv",
                                        }));
        for (const QString &f : files)
            QVERIFY2(QFileInfo(f).isAbsolute(), qPrintable(f));
    }

    void videosBesideOne()
    {
        QTemporaryDir tmp;
        const QString root = tmp.path();
        for (const char *name : {"ep10.mkv", "Ep2.MP4", "ep1.avi", "song.mp3", "ep1.srt", ".hidden.mp4", "sub/ep3.mp4"})
            touch(root, QLatin1String(name));
        const QDir dir(root);
        const QStringList videos = {dir.absoluteFilePath("ep1.avi"), dir.absoluteFilePath("Ep2.MP4"),
                                    dir.absoluteFilePath("ep10.mkv")};
        for (const QString &one : videos)
            QCOMPARE(media::videosBeside(one), videos);
        // Not a video, or not there: only itself.
        for (const QString &one : {dir.absoluteFilePath("song.mp3"), dir.absoluteFilePath("gone.mp4"),
                                   QStringLiteral("http://example.com/a.mp4")})
            QCOMPARE(media::videosBeside(one), QStringList{one});
    }

    // The look beside one opened video is waited for before it starts, and
    // each read is a round trip on a network drive: among 1,500 small clips
    // of names of their own shape it reads kMaxSharedNameLooksBeside (288,
    // some 0.9 s at 3 ms a read), not a drop's 1,024, and still lists them
    // all. A dropped folder of the same clips keeps the drop's reads, and
    // sources beside one opened clip are still left out past the reads.
    void lookBesideOneVideoStaysCheap()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        // A name of its own shape: letters past "f", no digits.
        const auto letters = [](int i) {
            return QString(QChar(u'g' + i / 400)) + QChar(u'g' + i / 20 % 20) + QChar(u'g' + i % 20);
        };
        QByteArray piece;   // transport stream packets: a sync byte each 188, binary between
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        const QByteArray source = "export interface Options {\n  name: string;\n}\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });
        QVERIFY(media::kMaxSharedNameLooksBeside <= 300);
        QVERIFY(media::kMaxSharedNameLooksBeside < media::kMaxSharedNameLooksInAll);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir top(dir.path());
        const int clips = 1500;
        for (int i = 0; i < clips; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("clips/%1 trip.ts").arg(letters(i))), piece));
        const QString opened = top.filePath(QStringLiteral("clips/%1 trip.ts").arg(letters(700)));
        QCOMPARE(media::videosBeside(opened).size(), clips);
        QCOMPARE(looked.size(), media::kMaxSharedNameLooksBeside);
        QVERIFY(!looked.contains(opened));   // the opened one is tried apart
        // Dropped, the folder still has a drop's reads.
        looked.clear();
        QCOMPARE(media::expandPaths({top.filePath(QStringLiteral("clips"))}).size(), clips);
        QCOMPARE(looked.size(), media::kMaxSharedNameLooksInAll);

        // A clip opened among 1,500 sources of names of their own: past the
        // reads the rest are judged by them, left out as before.
        for (int i = 0; i < clips; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("src/%1.ts").arg(letters(i))), source));
        const QString demo = top.filePath(QStringLiteral("src/zz demo.ts"));
        QVERIFY(write(demo, piece));
        looked.clear();
        QCOMPARE(media::videosBeside(demo), QStringList{demo});
        QCOMPARE(looked.size(), media::kMaxSharedNameLooksBeside);
    }

    // A saved stream of numbered pieces (seg00001.ts...) behind many small
    // program sources of other names under the same type name, one piece
    // opened: the first reads all go to the sources, and past them a shape
    // that no read reached would be judged by its folder's reads, the
    // sources', so the stream would shrink to the opened piece. The opened
    // piece was read already, found to be media: it counts for its shape,
    // at no read of its own, and the whole stream stays.
    void openedPieceKeepsItsStreamBehindSources()
    {
        const auto write = [](const QString &path, const QByteArray &bytes) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        const auto letters = [](int i) {
            return QString(QChar(u'g' + i / 400)) + QChar(u'g' + i / 20 % 20) + QChar(u'g' + i % 20);
        };
        QByteArray piece;   // transport stream packets, as a saved stream's
        for (int i = 0; i < 4; ++i)
            piece += QByteArray("\x47\x41\x00\x10", 4) + QByteArray(184, '\xff');
        const QByteArray source = "export interface Options {\n  name: string;\n}\n";
        QStringList looked;
        media::setSharedNameLookHookForTests([&looked](const QString &path) { looked.append(path); });
        const auto noHook = qScopeGuard([] { media::setSharedNameLookHookForTests({}); });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir top(dir.path());
        const int sources = 300;   // more than kMaxSharedNameLooksBeside: past all reads
        QVERIFY(sources > media::kMaxSharedNameLooksBeside);
        for (int i = 0; i < sources; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("dl/a-%1.ts").arg(letters(i))), source));
        QStringList pieces;
        for (int i = 1; i <= 500; ++i) {
            pieces.append(top.filePath(QStringLiteral("dl/seg%1.ts").arg(i, 5, 10, QLatin1Char('0'))));
            QVERIFY(write(pieces.last(), piece));
        }
        const QString opened = pieces.at(249);
        QCOMPARE(media::videosBeside(opened), pieces);
        QVERIFY(looked.size() <= media::kMaxSharedNameLooksBeside);
        QVERIFY(!looked.contains(opened));   // its own read is the one made before the looks

        // Dropped, the folder lists the same pieces, with a drop's reads.
        looked.clear();
        QCOMPARE(media::expandPaths({top.filePath(QStringLiteral("dl"))}), pieces);
        QVERIFY(looked.size() <= media::kMaxSharedNameLooksInAll);

        // Twice as many sources, and a stream behind them still stays.
        for (int i = sources; i < 2 * sources; ++i)
            QVERIFY(write(top.filePath(QStringLiteral("dl/a-%1.ts").arg(letters(i))), source));
        looked.clear();
        QCOMPARE(media::videosBeside(opened), pieces);
        QCOMPARE(looked.size(), media::kMaxSharedNameLooksBeside);

        // Only a read proves it: an empty piece opened tells nothing, and
        // the stream behind the sources is judged by them, as before.
        QVERIFY(write(top.filePath(QStringLiteral("dl/seg00000.ts")), {}));
        const QString empty = top.filePath(QStringLiteral("dl/seg00000.ts"));
        QCOMPARE(media::videosBeside(empty), QStringList{empty});
    }

    void camcorderModBringsItsFolder()
    {
        // An SD camcorder's .MOD files are MPEG-2 videos under the type name
        // of tracker music: by their first bytes, one opened brings the
        // others (and the folder's other videos); a tracker module stays
        // sound, alone.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const auto write = [&](const char *name, const QByteArray &bytes) {
            QFile f(dir.absoluteFilePath(QLatin1String(name)));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(bytes);
        };
        const QByteArray pack = QByteArray::fromRawData("\x00\x00\x01\xBA\x44\x00\x04\x00", 8);
        write("MOV001.MOD", pack);
        write("MOV002.MOD", pack);
        write("MOV003.mod", pack);
        write("clip.mp4", QByteArray(16, 'x'));
        write("tune.mod", QByteArray("intro tune") + QByteArray(1070, '\0') + "M.K.");
        write("empty.mod", QByteArray());
        const QStringList videos = {dir.absoluteFilePath("clip.mp4"), dir.absoluteFilePath("MOV001.MOD"),
                                    dir.absoluteFilePath("MOV002.MOD"), dir.absoluteFilePath("MOV003.mod")};
        for (const QString &one : videos)
            QCOMPARE(media::videosBeside(one), videos);
        for (const char *name : {"tune.mod", "empty.mod"}) {
            const QString one = dir.absoluteFilePath(QLatin1String(name));
            QCOMPARE(media::videosBeside(one), QStringList{one});
        }
        // One only in the cloud isn't read (that would fetch all of it
        // first), so it stays out, as every .mod did before.
        write("MOV004.MOD", pack);
        cloudfiles::setForTest([](const QString &path) { return QFileInfo(path).fileName() == "MOV004.MOD"; });
        const auto back = qScopeGuard([] { cloudfiles::setForTest(nullptr); });
        QCOMPARE(media::videosBeside(videos.first()), videos);
        const QString inCloud = dir.absoluteFilePath("MOV004.MOD");
        QCOMPARE(media::videosBeside(inCloud), QStringList{inCloud});
    }

    // Windows' side of the cloud check (cloudfiles::windows), with a
    // stand-in for Windows, so it runs on every system: a file in OneDrive
    // that is "online-only" counts as in the cloud by its attributes alone,
    // so the folder reader never reads it (camcorderModBringsItsFolder()),
    // and Windows never downloads it unasked.
    void windowsCloudOnlyFiles()
    {
        using namespace cloudfiles::windows;
        // Attributes as OneDrive's files are reported with (PowerShell's
        // [int](Get-Item f).Attributes on Windows 10 and 11; not seen on a
        // real PC from here): online-only, here, and "always keep on this
        // device".
        constexpr quint32 onlineOnly = 0x501620;   // 5248544: archive, sparse, reparse point, offline,
                                                    // unpinned, recall on data access
        constexpr quint32 hereSynced = 0x620;       // 1568: archive, sparse, reparse point
        constexpr quint32 alwaysKept = 0x80620;     // 525856: the same, pinned
        constexpr quint32 archive = 0x20, normal = 0x80;
        QVERIFY(attributesSayCloudOnly(onlineOnly));
        QVERIFY(attributesSayCloudOnly(kAttributeRecallOnDataAccess | archive));
        QVERIFY(attributesSayCloudOnly(kAttributeRecallOnOpen | archive));
        // Offline alone (Windows 8.1's OneDrive, tape storage): nothing would
        // tell when it is here, so it is read as before.
        QVERIFY(!attributesSayCloudOnly(0x1000 | archive));
        QVERIFY(!attributesSayCloudOnly(hereSynced));
        QVERIFY(!attributesSayCloudOnly(alwaysKept));
        QVERIFY(!attributesSayCloudOnly(archive));
        QVERIFY(!attributesSayCloudOnly(normal));
        // A OneDrive folder whose list isn't here yet: listing it is fine.
        QVERIFY(!attributesSayCloudOnly(kAttributeDirectory | kAttributeRecallOnOpen));

        // isCloudOnly() asks Windows by the name CreateFileW takes, and
        // never about a network path or a link.
        static QHash<QString, quint32> disk;
        static QStringList asked;
        disk.clear();
        asked.clear();
        const AttributesQuery ask = [](const QString &name) -> std::optional<quint32> {
            asked.append(name);
            const auto it = disk.constFind(name);
            return it == disk.constEnd() ? std::nullopt : std::optional<quint32>(*it);
        };
        disk.insert(QStringLiteral("C:\\Users\\me\\OneDrive\\Videos\\MOV004.MOD"), onlineOnly);
        disk.insert(QStringLiteral("C:\\Users\\me\\OneDrive\\Videos\\MOV001.MOD"), hereSynced);
        disk.insert(QStringLiteral("C:\\Users\\me\\OneDrive\\Videos"), kAttributeDirectory | kAttributeRecallOnOpen);
        disk.insert(QStringLiteral("\\\\?\\D:\\clips\\long.mp4"), kAttributeRecallOnDataAccess);
        QVERIFY(isCloudOnly(QStringLiteral("C:/Users/me/OneDrive/Videos/MOV004.MOD"), ask));
        QCOMPARE(asked, QStringList{QStringLiteral("C:\\Users\\me\\OneDrive\\Videos\\MOV004.MOD")});
        QVERIFY(isCloudOnly(QStringLiteral("C:\\Users\\me\\OneDrive\\Videos\\MOV004.MOD"), ask));
        QVERIFY(!isCloudOnly(QStringLiteral("C:/Users/me/OneDrive/Videos/MOV001.MOD"), ask));
        QVERIFY(!isCloudOnly(QStringLiteral("C:/Users/me/OneDrive/Videos"), ask));
        QVERIFY(!isCloudOnly(QStringLiteral("C:/Users/me/OneDrive/Videos/gone.mp4"), ask));
        QVERIFY(isCloudOnly(QStringLiteral("\\\\?\\D:\\clips\\long.mp4"), ask));
        asked.clear();
        for (const char *network : {"//server/share/MOV004.MOD", "\\\\server\\share\\MOV004.MOD",
                                "\\\\?\\UNC\\server\\share\\MOV004.MOD", "https://example.com/MOV004.MOD", ""})
            QVERIFY2(!isCloudOnly(QLatin1String(network), ask), network);
        QCOMPARE(asked, QStringList());
        // A long path is asked by its long-path form, which Windows takes
        // however long it is.
        const QString deep = QStringLiteral("C:/Users/me/OneDrive/") + QString(120, QLatin1Char('a'))
                             + QLatin1Char('/') + QString(120, QLatin1Char('b')) + QStringLiteral("/MOV009.MOD");
        QString deepNative = QStringLiteral("\\\\?\\") + deep;
        deepNative.replace(QLatin1Char('/'), QLatin1Char('\\'));
        disk.insert(deepNative, onlineOnly);
        QVERIFY(isCloudOnly(deep, ask));
        QCOMPARE(asked, QStringList{deepNative});

        // The service named while it downloads.
        const QStringList folders = {QStringLiteral("C:\\Users\\me\\OneDrive"),
                                     QStringLiteral("C:/Users/me/OneDrive - Contoso/")};
        const QString oneDrive = QStringLiteral("OneDrive");
        QCOMPARE(serviceName(QStringLiteral("C:/Users/me/OneDrive/Videos/a.mp4"), folders), oneDrive);
        QCOMPARE(serviceName(QStringLiteral("c:\\users\\ME\\onedrive\\a.mp4"), folders), oneDrive);
        QCOMPARE(serviceName(QStringLiteral("C:/Users/me/OneDrive - Contoso/a.mp4"), folders), oneDrive);
        QCOMPARE(serviceName(QStringLiteral("C:/Users/me/OneDriveOld/a.mp4"), folders), QString());
        QCOMPARE(serviceName(QStringLiteral("C:/Users/me/OneDrive"), folders), QString());
        QCOMPARE(serviceName(QStringLiteral("D:/Videos/a.mp4"), folders), QString());
        QCOMPARE(serviceName(QStringLiteral("C:/Users/me/OneDrive/a.mp4"), QStringList()), QString());

#ifdef Q_OS_WIN
        // On Windows, the real question: a file's own attributes, asked by
        // the long-path form of a path too long for plain names. (Windows
        // sets the recall attributes itself: no test can make a file
        // online-only.) A file that is here counts as here, and the folder
        // reader reads it.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString folder = tmp.path() + QLatin1Char('/') + QString(120, QLatin1Char('a')) + QLatin1Char('/')
                               + QString(120, QLatin1Char('b'));
        QVERIFY(QDir().mkpath(folder));
        const QString file = folder + QStringLiteral("/MOV001.MOD"), other = folder + QStringLiteral("/MOV002.MOD");
        for (const QString &one : {file, other}) {
            QFile f(one);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray::fromRawData("\x00\x00\x01\xBA\x44\x00\x04\x00", 8));
        }
        QString native = file;
        native.replace(QLatin1Char('/'), QLatin1Char('\\'));
        native = windowspaths::longPathForm(native);
        QVERIFY(native.startsWith(QLatin1String("\\\\?\\")));
        const std::wstring name = native.toStdWString();
        // Read-only: kept by Wine too, which drops most attributes.
        QVERIFY(SetFileAttributesW(name.c_str(), FILE_ATTRIBUTE_READONLY));
        const auto writable = qScopeGuard([&name] { SetFileAttributesW(name.c_str(), FILE_ATTRIBUTE_NORMAL); });
        const std::optional<quint32> attributes = systemAttributes(native);
        QVERIFY(attributes);
        QVERIFY(*attributes & FILE_ATTRIBUTE_READONLY);
        QVERIFY(!(*attributes & FILE_ATTRIBUTE_DIRECTORY));
        QVERIFY(!systemAttributes(native + QStringLiteral(".gone")));
        QVERIFY(!cloudfiles::isCloudOnly(file));
        QVERIFY(!cloudfiles::isCloudOnly(folder));
        QCOMPARE(media::videosBeside(file), (QStringList{file, other}));
        // Windows' download of a file that is here: its reading thread
        // starts and stops, and the wait ends at its first look; one let go
        // at once (another file picked) ends its thread with nothing said.
        {
            delete new cloudfiles::Download(file);
            cloudfiles::Download download(file);
            QSignalSpy finished(&download, &cloudfiles::Download::finished);
            QSignalSpy failed(&download, &cloudfiles::Download::failed);
            QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
            QTest::qWait(2 * cloudfiles::Download::kLookMs);
            QCOMPARE(failed.count(), 0);
            QCOMPARE(finished.count(), 1);
        }
#endif
    }

    void biggestFirst()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        const auto make = [&](const QString &name, qint64 size) {
            QFile f(dir.filePath(name));
            return f.open(QIODevice::WriteOnly) && f.resize(size);
        };
        QVERIFY(make("a.mp4", 10) && make("b.mp4", 3 << 20) && make("c.mp4", 10) && make("d.mp4", 2000));
        const QString a = dir.filePath("a.mp4"), b = dir.filePath("b.mp4"), c = dir.filePath("c.mp4"),
                      d = dir.filePath("d.mp4"), url = QStringLiteral("http://example.com/a.mp4");
        const QStringList sorted = {b, d, a, c, url};
        QCOMPARE(media::knownSize(b), qint64(-1));
        QCOMPARE(media::biggestFirst({url, a, b, c, d}), sorted);
        QCOMPARE(media::knownSize(b), qint64(3 << 20));

        // Added while "c" plays: sorted in after it, biggest first.
        Playlist p;
        p.setFiles({c});
        p.append({url, a, b, d}, true);
        const QPersistentModelIndex biggest(p.index(3));
        p.sortBySize();
        QCOMPARE(p.files(), (QStringList{c, b, d, a, url}));
        QCOMPARE(p.current(), c);
        QCOMPARE(biggest.row(), 1);   // rows others keep track of follow their entries
        QSignalSpy changed(&p, &Playlist::filesChanged);
        p.sortBySize();   // already sorted
        QVERIFY(changed.isEmpty());
        QCOMPARE(p.index(1).data(Playlist::SizeTextRole).toString(),
                 QLocale().formattedDataSize(3 << 20, 2, QLocale::DataSizeTraditionalFormat));
        QVERIFY(p.index(4).data(Playlist::SizeTextRole).toString().isEmpty());

        // Many files of one folder (their sizes come from its listing).
        QStringList many;
        for (int i = 0; i < 40; ++i) {
            QVERIFY(make(QStringLiteral("m%1.mp4").arg(i), 100 + i));
            many.prepend(dir.filePath(QStringLiteral("m%1.mp4").arg(i)));
        }
        QStringList reversed(many.crbegin(), many.crend());
        QCOMPARE(media::biggestFirst(reversed), many);
    }

    // Files added to a list sorted by size go in among the files still to
    // come, after the one that plays: by size, and among those of their
    // size by name, wherever they came from. What was listed keeps its
    // order, and the current entry stays current.
    void addedFilesTakeTheirPlaceByName()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        QVERIFY(dir.mkpath(QStringLiteral("sub")));
        const auto make = [&](const QString &name, qint64 size) {
            QFile f(dir.filePath(name));
            return f.open(QIODevice::WriteOnly) && f.resize(size);
        };
        const QStringList tied = {"3 Bonus.mp4", "Ep 1.mp4", "Ep 2.mp4", "Ep 3.mp4", "Ep 10.mp4", "Ep 11.mp4",
                                  "sub/Ep 0.mp4"};
        for (const QString &name : tied)
            QVERIFY(make(name, 1000));
        QVERIFY(make("Movie.mp4", 5000) && make("Cut.mp4", 9000));
        const auto path = [&](const QString &name) { return dir.filePath(name); };
        const auto paths = [&](const QStringList &list) {
            QStringList out;
            for (const QString &name : list)
                out.append(path(name));
            return out;
        };
        const auto names = [&](const Playlist &p) {
            QStringList out;
            for (const QString &file : p.files())
                out.append(dir.relativeFilePath(file));
            return out;
        };
        const QString url1 = QStringLiteral("http://example.com/b.mp4"), url2 = QStringLiteral("http://example.com/a.mp4");
        media::biggestFirst(paths(tied + QStringList{"Movie.mp4", "Cut.mp4"}));   // learns the sizes

        // As a folder opens: biggest first, then by name. "Ep 2" plays.
        Playlist p;
        p.setFiles(paths({"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Ep 10.mp4"}));
        p.setCurrentIndex(2);
        // Dropped while it plays, in a drop's order (biggest first, then by
        // name): each goes where it would be among the files still to come.
        // Nothing goes above the one that plays, the biggest neither: Next
        // would never reach it there.
        p.append(paths({"Cut.mp4", "Ep 1.mp4", "Ep 3.mp4", "Ep 11.mp4"}), true);
        QSignalSpy current(&p, &Playlist::currentIndexChanged);
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Cut.mp4", "Ep 1.mp4", "Ep 3.mp4",
                                        "Ep 10.mp4", "Ep 11.mp4"}));
        QCOMPARE(p.current(), path("Ep 2.mp4"));
        QCOMPARE(p.currentIndex(), 2);
        QCOMPARE(p.fileAt(p.currentIndex() + 1), path("Cut.mp4"));   // up next
        QCOMPARE(current.size(), 0);
        // Sorted again with nothing added: nothing moves.
        QSignalSpy changed(&p, &Playlist::filesChanged);
        p.sortBySize();
        QVERIFY(changed.isEmpty());

        // Another folder's file of the same size goes after this folder's;
        // one added above the playing file goes among those to come.
        p.insert(0, paths({"sub/Ep 0.mp4"}), true);
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Movie.mp4", "3 Bonus.mp4", "Ep 2.mp4", "Cut.mp4", "Ep 1.mp4", "Ep 3.mp4",
                                        "Ep 10.mp4", "Ep 11.mp4", "sub/Ep 0.mp4"}));
        QCOMPARE(p.current(), path("Ep 2.mp4"));

        // A list put in an order of its own (a playlist file, rows dragged)
        // keeps it; the new file goes before the first it sorts before.
        p.setFiles(paths({"Ep 1.mp4", "Ep 10.mp4", "Ep 3.mp4"}) + QStringList{url1});
        p.append(paths({"Ep 2.mp4"}) + QStringList{url2}, true);
        p.sortBySize();
        QCOMPARE(names(p).mid(0, 4), QStringList({"Ep 1.mp4", "Ep 2.mp4", "Ep 10.mp4", "Ep 3.mp4"}));
        QCOMPARE(p.files().mid(4), QStringList({url1, url2}));   // no size: as listed, then as added
        QCOMPARE(p.current(), path("Ep 1.mp4"));

        // Rows moved or removed before the sort: what was listed and what
        // was added stay told apart; a row moved by hand stays where put.
        p.setFiles(paths({"Ep 10.mp4", "Ep 2.mp4"}));
        p.append(paths({"Ep 1.mp4"}), true);
        p.move({2}, 0);   // "Ep 1" to the top, by hand
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Ep 1.mp4", "Ep 10.mp4", "Ep 2.mp4"}));
        p.setFiles(paths({"Ep 10.mp4", "Ep 2.mp4"}));
        p.append(paths({"Ep 1.mp4"}), true);
        p.remove({0});   // the playing one: "Ep 2" is current now
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Ep 2.mp4", "Ep 1.mp4"}));

        // Files put in a place of their own (dropped on a row, brought back
        // by Undo) count as listed there: the next files sorted in don't
        // move them.
        p.setFiles(paths({"Ep 2.mp4", "Ep 10.mp4"}));
        p.insert(0, paths({"Ep 11.mp4"}));
        p.append(paths({"Ep 1.mp4"}), true);
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Ep 11.mp4", "Ep 2.mp4", "Ep 1.mp4", "Ep 10.mp4"}));

        // The same file added again goes after its listed copy, which plays
        // on: the copy is up next.
        p.setFiles(paths({"Ep 2.mp4"}));
        p.append(paths({"Ep 2.mp4"}), true);
        p.sortBySize();
        QCOMPARE(p.currentIndex(), 0);
        QCOMPARE(p.count(), 2);
    }

    // The playlist walk of 17 December, in the list itself: a file bigger
    // than the one playing, added while it plays, went above it, and Next
    // never reached it; "Play now" with a bigger file sent Next back to
    // files played already; and the next add put an order made by hand
    // back in size order.
    void addsKeepWhatPlayedAndWhatWasPlaced()
    {
        QTemporaryDir tmp;
        const QDir dir(tmp.path());
        const auto make = [&](const QString &name, qint64 size) {
            QFile f(dir.filePath(name));
            return f.open(QIODevice::WriteOnly) && f.resize(size);
        };
        const QList<std::pair<QString, qint64>> files = {
            {"Sunset.mkv", 9000}, {"Beach 1.mp4", 7000}, {"Hike.mp4", 6000}, {"Beach 2.mp4", 5000},
            {"Dinner.mp4", 4000}, {"Beach 10.mp4", 3000}, {"birds.mp3", 1000},
            {"Song B.mp3", 6500}, {"Song A.mp3", 2000}, {"clip.mov", 500}};
        QStringList all;
        for (const auto &[name, size] : files) {
            QVERIFY(make(name, size));
            all.append(dir.filePath(name));
        }
        media::biggestFirst(all);   // learns the sizes
        const auto path = [&](const QString &name) { return dir.filePath(name); };
        const auto paths = [&](const QStringList &list) {
            QStringList out;
            for (const QString &name : list)
                out.append(path(name));
            return out;
        };
        const auto names = [&](const Playlist &p) {
            QStringList out;
            for (const QString &file : p.files())
                out.append(dir.relativeFilePath(file));
            return out;
        };
        const QStringList folder = {"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "Dinner.mp4",
                                    "Beach 10.mp4", "birds.mp3"};
        // Playing the 4th; "Song B", bigger, added: after it, and Next to
        // the end plays it.
        Playlist p;
        p.setFiles(paths(folder));
        p.setCurrentIndex(3);
        p.append(paths({"Song B.mp3"}), true);
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"Sunset.mkv", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4", "Song B.mp3",
                                        "Dinner.mp4", "Beach 10.mp4", "birds.mp3"}));
        QCOMPARE(p.current(), path("Beach 2.mp4"));
        QStringList nexts;
        while (p.next())
            nexts.append(dir.relativeFilePath(p.current()));
        QCOMPARE(nexts, QStringList({"Song B.mp3", "Dinner.mp4", "Beach 10.mp4", "birds.mp3"}));

        // "Play now" while the 6th plays: right after it, and it plays; Next
        // goes on with the one that hadn't played, never back.
        p.setFiles(paths(folder));
        p.setCurrentIndex(5);
        p.insert(6, paths({"Song B.mp3"}), true);
        p.setCurrentIndex(6);
        p.sortBySize();
        QCOMPARE(names(p).mid(0, 6), folder.mid(0, 6));   // played: where they were
        QCOMPARE(p.current(), path("Song B.mp3"));
        QVERIFY(p.next());
        QCOMPARE(p.current(), path("birds.mp3"));
        QVERIFY(!p.hasNext());

        // An order made by hand ("birds" dragged to the top of what is to
        // come, a file dropped on a row) stays through the next add; what is
        // added goes among what is to come, by size.
        p.setFiles(paths(folder));
        p.move({6}, 1);   // "birds" right after the playing "Sunset"
        p.insert(3, paths({"clip.mov"}));   // dropped on a row
        QCOMPARE(names(p), QStringList({"Sunset.mkv", "birds.mp3", "Beach 1.mp4", "clip.mov", "Hike.mp4",
                                        "Beach 2.mp4", "Dinner.mp4", "Beach 10.mp4"}));
        const QStringList placed = names(p);
        p.append(paths({"Song A.mp3"}), true);
        p.sortBySize();
        QStringList listed = names(p);
        listed.removeAll(QStringLiteral("Song A.mp3"));
        QCOMPARE(listed, placed);   // not one listed file moved
        QCOMPARE(p.count(), placed.size() + 1);
        QCOMPARE(p.current(), path("Sunset.mkv"));
        // In before the first listed file still to come that is smaller.
        QCOMPARE(names(p).indexOf(QStringLiteral("Song A.mp3")), 1);

        // A folder still being read: its files are listed (to be sorted
        // in when the read ends), and two of them play before it ends.
        // The sort leaves those where they played; Next goes on, not back.
        p.setFiles(paths({"birds.mp3"}));
        p.append(paths({"Beach 1.mp4", "Hike.mp4", "Beach 2.mp4"}), true);
        QVERIFY(p.next());
        QVERIFY(p.next());
        QCOMPARE(p.current(), path("Hike.mp4"));
        p.sortBySize();
        QCOMPARE(names(p), QStringList({"birds.mp3", "Beach 1.mp4", "Hike.mp4", "Beach 2.mp4"}));
        QCOMPARE(p.current(), path("Hike.mp4"));
        QVERIFY(p.next());
        QCOMPARE(p.current(), path("Beach 2.mp4"));
    }

    void namedFilesAndFoldersKeepTheirOrder()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        touch(root, "z.mp4");
        touch(root, "odd.xyz");      // unknown extension: kept when named directly
        touch(root, "notes.txt");    // known not to be media: dropped
        touch(root, "dir/b.mp3");
        touch(root, "dir/a.mp3");

        const QStringList files = media::expandPaths({
            root + "/z.mp4",
            root + "/notes.txt",
            QUrl::fromLocalFile(root + "/dir").toString(),   // file:// URLs work too
            root + "/odd.xyz",
            "https://example.com/video.mp4",                 // kept as it is
        });
        QCOMPARE(files.size(), 5);
        QCOMPARE(relative(root, files.mid(0, 4)), QStringList({"z.mp4", "dir/a.mp3", "dir/b.mp3", "odd.xyz"}));
        QCOMPARE(files.at(4), QStringLiteral("https://example.com/video.mp4"));
    }

    void emptyOrMediaFreeFolder()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        touch(tmp.path(), "photos/a.jpg");
        touch(tmp.path(), "photos/b.png");
        QVERIFY(media::expandPaths({tmp.path() + "/photos"}).isEmpty());
        QVERIFY(media::expandPaths({}).isEmpty());
    }

    void folderScanStopsAtLimit()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        for (int i = 1; i <= 10; ++i)
            touch(tmp.path(), QStringLiteral("c%1.mp4").arg(i));
        const QStringList files = media::expandPaths({tmp.path()}, 3);
        QCOMPARE(relative(tmp.path(), files), QStringList({"c1.mp4", "c2.mp4", "c3.mp4"}));
    }

    void folderScanStopsAtFolderLimit()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        touch(tmp.path(), "a.mp4");
        for (int i = 1; i <= 5; ++i)
            touch(tmp.path(), QStringLiteral("d%1/x.mp4").arg(i));
        // The top folder and two subfolders are read; the rest are not.
        const QStringList files = media::expandPaths({tmp.path()}, 1000, 3);
        QCOMPARE(relative(tmp.path(), files), QStringList({"a.mp4", "d1/x.mp4", "d2/x.mp4"}));
    }

    void folderLinkLoopIsReadOnce()
    {
#ifdef Q_OS_WIN
        VP_SKIP("Folder links need extra rights on Windows");
#else
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + "/root";
        touch(root, "a.mp4");
        touch(root, "sub/b.mp4");
        QVERIFY(QFile::link(root, root + "/sub/loop"));   // sub/loop -> root
        const QStringList files = media::expandPaths({root});
        QCOMPARE(relative(root, files), QStringList({"a.mp4", "sub/b.mp4"}));
#endif
    }

    void sameFolderTwiceIsReadOnce()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        touch(tmp.path(), "a.mp4");
        QCOMPARE(media::expandPaths({tmp.path(), tmp.path()}).size(), 1);
    }

    void looseFilesOfADropPlayInNameOrder()
    {
        // Windows Explorer sends the grabbed file first: episodes dragged by
        // "Ep 5" arrive as 5, 1, 2, ... and must still play from 1.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        QStringList dropped;
        for (const char *name : {"Ep 5.mkv", "Ep 1.mkv", "Ep 2.mkv", "Ep 3.mkv", "Ep 4.mkv", "Ep 10.mkv"}) {
            touch(root, name);
            dropped.append(root + "/" + name);
        }
        const QStringList sorted = media::orderDroppedItems(dropped);
        QCOMPARE(relative(root, sorted),
                 QStringList({"Ep 1.mkv", "Ep 2.mkv", "Ep 3.mkv", "Ep 4.mkv", "Ep 5.mkv", "Ep 10.mkv"}));
        // And so the playlist built from them.
        QCOMPARE(relative(root, media::expandPaths(sorted)), relative(root, sorted));
    }

    void shuffledDropOfFilesAndFoldersGivesOnePlaylist()
    {
        // A season, its "Bonus" folder and a "Behind the scenes" folder,
        // dragged together. Whichever order the file manager hands them
        // over in, the playlist is the same: loose files by name, then each
        // folder's contents, folders by name.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        for (const char *name : {"Ep 1.mkv", "Ep 2.mkv", "Ep 3.mkv", "Ep 10.mkv", "Bonus/extra 2.mp4",
                                 "Bonus/extra 1.mp4", "Behind the scenes/making of.mp4"})
            touch(root, name);
        QStringList dropped = {root + "/Ep 3.mkv",  root + "/Bonus",    root + "/Ep 10.mkv",
                               root + "/Ep 1.mkv",  root + "/Behind the scenes", root + "/Ep 2.mkv"};
        const QStringList expectedOrder = {"Ep 1.mkv", "Ep 2.mkv", "Ep 3.mkv", "Ep 10.mkv",
                                           "Behind the scenes", "Bonus"};
        const QStringList expectedPlaylist = {"Ep 1.mkv", "Ep 2.mkv", "Ep 3.mkv", "Ep 10.mkv",
                                              "Behind the scenes/making of.mp4",
                                              "Bonus/extra 1.mp4", "Bonus/extra 2.mp4"};
        // Every one of the 720 drag orders.
        std::sort(dropped.begin(), dropped.end());
        int orders = 0;
        do {
            const QStringList ordered = media::orderDroppedItems(dropped);
            QCOMPARE(relative(root, ordered), expectedOrder);
            QCOMPARE(relative(root, media::expandPaths(ordered)), expectedPlaylist);
            ++orders;
        } while (std::next_permutation(dropped.begin(), dropped.end()));
        QCOMPARE(orders, 720);
    }

    void foldersComeAfterFilesAndUrlsLast()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        touch(root, "b 10.mp3");
        touch(root, "b 9.mp3");
        touch(root, "A.mp3");
        touch(root, "Season/s01e02.mp4");
        touch(root, "Season/s01e01.mp4");
        touch(root, "audio/z.mp3");
        const QString url = QStringLiteral("https://example.com/stream.m3u8");
        const QString gone = root + "/gone.mp4";   // no longer exists: kept, with the URLs
        const QStringList dropped = {
            root + "/b 10.mp3",
            root + "/Season",
            QUrl::fromLocalFile(root + "/b 9.mp3").toString(),   // a file URL is a file
            url,
            gone,
            QUrl::fromLocalFile(root + "/audio").toString(),     // a folder URL is a folder
            root + "/A.mp3",
        };
        const QStringList sorted = media::orderDroppedItems(dropped);
        QCOMPARE(sorted, QStringList({
            root + "/A.mp3",
            QUrl::fromLocalFile(root + "/b 9.mp3").toString(),   // kept as given
            root + "/b 10.mp3",
            QUrl::fromLocalFile(root + "/audio").toString(),     // folders by name, any case
            root + "/Season",
            gone,                                                 // then the rest by text
            url,
        }));
        QCOMPARE(relative(root, media::expandPaths(sorted).mid(0, 6)),
                 QStringList({"A.mp3", "b 9.mp3", "b 10.mp3", "audio/z.mp3", "Season/s01e01.mp4",
                              "Season/s01e02.mp4"}));
    }

    void sameNameFromTwoFoldersSortsByFolder()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path();
        touch(root, "Disc 2/track 1.flac");
        touch(root, "Disc 10/track 1.flac");
        touch(root, "Disc 1/track 2.flac");
        touch(root, "A/Extras/x.mp4");
        touch(root, "B/Extras/y.mp4");
        const QStringList sorted = media::orderDroppedItems({
            root + "/B/Extras", root + "/Disc 2/track 1.flac", root + "/A/Extras",
            root + "/Disc 1/track 2.flac", root + "/Disc 10/track 1.flac"});
        QCOMPARE(relative(root, sorted),
                 QStringList({"Disc 2/track 1.flac", "Disc 10/track 1.flac", "Disc 1/track 2.flac",
                              "A/Extras", "B/Extras"}));
    }

    // --- big folders (tests/BigFolder.h) ------------------------------------

    void bigFolderInNaturalOrder()
    {
        // 2,000 media files beside 1,800 subtitles, pictures, .nfo files,
        // hidden files and folders, and links (one loops back to the top):
        // the list has every media file once, in the order people expect.
        const bigfolder::Tree &tree = big();
        QVERIFY(tree.ok);
        QElapsedTimer clock;
        clock.start();
        const QStringList files = media::expandPaths({tree.root});
        const qint64 ms = clock.elapsed();
        QCOMPARE(relative(tree.root, files), relative(tree.root, tree.expected));
        // About 15 ms on a laptop; a clear slowdown fails, a slow machine
        // doesn't.
        QVERIFY2(ms < 3000, qPrintable(QStringLiteral("reading the folder took %1 ms").arg(ms)));
    }

    void naturalOrderOfRealNames()
    {
        // Names as real folders have them, each list in the order it must
        // play.
        const QList<QStringList> lists = {
            {"Ep 1.mkv", "Ep 2.mkv", "Ep 10.mkv", "Ep 100.mkv"},
            {"001.mp3", "002.mp3", "010.mp3", "099.mp3", "100.mp3"},
            {"007.mp3", "7.mp3", "08.mp3", "9.mp3"},   // same number: the exact text decides, so the order is fixed
            {"episode 1.mp4", "Episode 2.mp4", "EPISODE 3.mp4", "episode 10.mp4"},
            {"Season 1", "Season 2", "Season 10", "Season 10 Extras"},
            {"Show.S01E09.mkv", "Show.S01E10.mkv", "Show.S02E01.mkv", "Show.S10E01.mkv"},
            {"Серия 2.mkv", "Серия 10.mkv", "серия 11.mkv"},
            {"第2話.mp4", "第10話.mp4", "第11話.mp4"},
            {"Track 18446744073709551615.flac", "Track 18446744073709551616.flac",
             "Track 100000000000000000000.flac", "Track 99999999999999999999999999999.flac"},
            {"Ep 1.mkv", "Ep 1a.mkv", "Ep 1b.mkv", "Ep 2.mkv"},
            {"2 Fast.mp4", "10 Things.mp4", "Alpha.mp4", "beta.mp4", "Zulu.mp4"},
        };
        for (const QStringList &ordered : lists) {
            QStringList shuffled = ordered;
            std::reverse(shuffled.begin(), shuffled.end());
            std::sort(shuffled.begin(), shuffled.end(), media::naturalLess);
            QCOMPARE(shuffled, ordered);
        }
    }

    void aFewFilesAreLookedAtOnAThreadOfTheirOwn()
    {
        // The look the window has made before a few files join the list
        // (FolderScan::look()): what they give, in a drop's order, or that
        // one is a folder after all. Given in time here (a local disk); a
        // look that comes late is handed over on this thread.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString a = dir.path() + "/a.mp4";
        const QString b = dir.path() + "/b.mkv";
        const QString show = dir.path() + "/Show.mkv";
        for (const QString &file : {a, b, show + "/Episode 1.mp4"}) {
            QDir().mkpath(QFileInfo(file).absolutePath());
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        int lateCalls = 0;
        const auto noLateCall = [&lateCalls](const FolderScan::Look &) { ++lateCalls; };
        std::optional<FolderScan::Look> answer = FolderScan::look({b, a}, FolderScan::Order::AsDrop, {}, 10000, this, noLateCall);
        QVERIFY(answer.has_value());
        QVERIFY(!answer->read);
        QCOMPARE(answer->files, QStringList({a, b}));
        answer = FolderScan::look({b, a}, FolderScan::Order::AsGiven, {}, 10000, this, noLateCall);
        QVERIFY(answer.has_value());
        QCOMPARE(answer->files, QStringList({b, a}));
        answer = FolderScan::look({a, show}, FolderScan::Order::AsGiven, {}, 10000, this, noLateCall);
        QVERIFY(answer.has_value());
        QVERIFY(answer->read);   // a folder named like a film: read as a folder
        QVERIFY(answer->files.isEmpty());

        // No time to wait: the answer comes later, on this thread, unless
        // it was there at once.
        std::optional<FolderScan::Look> late;
        answer = FolderScan::look({a}, FolderScan::Order::AsGiven, {}, 0, this,
                                  [&late](const FolderScan::Look &look) { late = look; });
        if (!answer) {
            QTRY_VERIFY(late.has_value());
            answer = late;
        }
        QCOMPARE(answer->files, QStringList({a}));
        QVERIFY(FolderScan::waitForAllThreads(10000));
        QCoreApplication::processEvents();
        QCOMPARE(lateCalls, 0);
    }

    void naturalSortKeyGivesTheSameOrder()
    {
        // A big folder sorts by naturalSortKey() (then naturalTieCompare()),
        // not by naturalCompare() itself: the two orders must be one. Random
        // names from the characters that decide it: digits (also Arabic-
        // Indic ones, which are digits too, and leading zeros), letters of
        // both cases, an accented letter as one character and as a letter
        // and a mark, other scripts, characters outside the BMP (two
        // UTF-16 units each: an emoji, which is a symbol, and a bold "A",
        // which is a letter),
        // punctuation and symbols (ASCII ones in an order of their own,
        // others by code, "≠" as "="), and a control character.
        const QList<QString> parts = {
            "0", "1", "2", "9", "00", "a", "A", "b", "Z", "e", "\u00e9", "\u00c9", "\u0301", "\u0660",
            "\u0663", "\u0416", "\u0436", "\u8a71", "\U0001F600", " ", ".", "-", "_", "\x01", "~",
            "(", "[", "+", "=", "'", "$", "\u2013", "\u2728", "\u2260", "\U0001D400", "\u037e",
            "\uff01", "\uff08", "\u3010", "\u300c", "\u3001", "\u00a0", "\uff21", "\u203c", "\u2122",
            "\u2033", "\u2026", "\u2190", "\u20a9",
            // Kana: hiragana, katakana, voiced, small and half-width ones, a
            // voiced mark of its own, the prolonged sound and iteration marks.
            "\u3042", "\u30a2", "\u304b", "\u304c", "\u30ab", "\u30ac", "\u3063", "\u30c4",
            "\u31f0", "\uff76", "\u3099", "\u30fc", "\u309d",
        };
        QRandomGenerator random(20261209);
        const auto name = [&] {
            QString n;
            const int length = random.bounded(1, 9);
            for (int k = 0; k < length; ++k)
                n += parts.at(random.bounded(int(parts.size())));
            return n;
        };
        const auto sign = [](int v) { return v > 0 ? 1 : (v < 0 ? -1 : 0); };
        const auto byKey = [&](const QString &a, const QString &b) {
            const int k = media::naturalSortKey(a).compare(media::naturalSortKey(b));
            return sign(k != 0 ? k : media::naturalTieCompare(a, b));
        };
        for (int round = 0; round < 50000; ++round) {
            const QString a = name();
            // Half of the pairs share a start, so the later tokens decide.
            const QString b = round % 2 ? name() : a.left(random.bounded(int(a.size()) + 1)) + name();
            if (byKey(a, b) != sign(media::naturalCompare(a, b)))
                QFAIL(qPrintable(QStringLiteral("\"%1\" and \"%2\": the key says %3, naturalCompare() %4")
                                     .arg(a, b).arg(byKey(a, b)).arg(sign(media::naturalCompare(a, b)))));
        }
    }

    void aFolderAndADropOfItPlayInOneOrder()
    {
        // A folder read sorts by naturalSortKey(), then naturalTieCompare();
        // dropped files sort by naturalCompare(). Every name of one to three
        // characters from those that decide a tie: a letter in both cases
        // and full-width, a voicing mark (U+3099, and the half-width one)
        // and an accent (U+0301) after a letter, before one or on their
        // own, and a kana in its three forms. The voicing marks after a
        // letter are where a check that broke a key tie by the plain text
        // saw the two orders differ ("a" and "A" with U+3099); the player
        // breaks it with naturalTieCompare() on both paths.
        const QList<QString> alphabet = {"a", "A", "\uff21", "\u3099", "\uff9e", "\u0301",
                                         "\u30ab", "\uff76", "\u304b", " ", "x"};
        QStringList names;
        for (const QString &c1 : alphabet) {
            names.append(c1);
            for (const QString &c2 : alphabet) {
                names.append(c1 + c2);
                for (const QString &c3 : alphabet)
                    names.append(c1 + c2 + c3);
            }
        }
        const auto sign = [](int v) { return v > 0 ? 1 : (v < 0 ? -1 : 0); };
        std::vector<std::u32string> keys;
        keys.reserve(names.size());
        for (const QString &name : std::as_const(names))
            keys.push_back(media::naturalSortKey(name));
        for (qsizetype i = 0; i < names.size(); ++i) {
            for (qsizetype j = i + 1; j < names.size(); ++j) {
                const int k = keys[i].compare(keys[j]);
                const int byKey = sign(k != 0 ? k : media::naturalTieCompare(names[i], names[j]));
                const int byCompare = sign(media::naturalCompare(names[i], names[j]));
                if (byKey != byCompare)
                    QFAIL(qPrintable(QStringLiteral("\"%1\" and \"%2\": the key says %3, naturalCompare() %4")
                                         .arg(names[i], names[j]).arg(byKey).arg(byCompare)));
            }
        }

        // The same names as files: the folder read and a drop of every file
        // in it, in reverse, play in one order, naturalLess()'s. (A disk
        // that ignores case or normalizes keeps one of a few names: the
        // files listed are the ones it kept.)
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : std::as_const(names))
            touch(dir.path(), name + ".mkv");
        QStringList files = QDir(dir.path()).entryList(QDir::Files);
        QVERIFY(files.size() >= 500);
        std::sort(files.begin(), files.end(), media::naturalLess);
        const QStringList folder = relative(dir.path(), media::expandPaths({dir.path()}));
        QCOMPARE(folder, files);
        QStringList dropped;
        for (auto it = files.crbegin(); it != files.crend(); ++it)
            dropped.append(dir.path() + QLatin1Char('/') + *it);
        QCOMPARE(relative(dir.path(), media::orderDroppedItems(dropped)), files);
    }

    void aRareSignBeforeAKanaKeepsTheFolderOrderInADrop()
    {
        // A form of several characters ("‼", "™") or a sign that counts for
        // nothing ("൘") sends naturalCompare() to compare the two names'
        // keys whole, and a tie there is naturalTieCompare()'s, as on a
        // folder read. Plain text would put "‼が" (U+304C) before "‼カ"
        // (U+30AB); the voicing puts it after. The alphabet of the test
        // above has none of these signs, so this guards that branch with a
        // few names: each sign at the start and after a letter, before a
        // kana voiced and not, in its three forms.
        const QList<QString> signs = {"‼", "™", "൘"};
        const QList<QString> kana = {"カ", "が", "ｶ", "か", "ガ"};
        QStringList names;
        for (const QString &sign : signs) {
            for (const QString &k : kana) {
                names.append(sign + k);
                names.append("x" + sign + k);
            }
        }
        QVERIFY(media::naturalCompare("‼カ", "‼が") < 0);
        QVERIFY(media::naturalCompare("™カ", "™が") < 0);
        QVERIFY(media::naturalCompare("൘カ", "൘が") < 0);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const QString &name : std::as_const(names))
            touch(dir.path(), name + ".mkv");
        QStringList files = QDir(dir.path()).entryList(QDir::Files);
        QCOMPARE(files.size(), names.size());
        const QStringList folder = relative(dir.path(), media::expandPaths({dir.path()}));
        QStringList dropped;
        for (auto it = folder.crbegin(); it != folder.crend(); ++it)
            dropped.append(dir.path() + QLatin1Char('/') + *it);
        QCOMPARE(relative(dir.path(), media::orderDroppedItems(dropped)), folder);
        // The folder plays them by voicing first: "‼カ" before "‼が".
        QVERIFY(folder.indexOf("‼カ.mkv") < folder.indexOf("‼が.mkv"));
    }

    void namesOfTheSameNumberKeepAFixedOrder()
    {
        // "Track 1", "Track 01" and "Track 001" are the same number and the
        // same letters: naturalSortKey() can't tell them apart, and the
        // plain text decides ("001" before "01" before "1"), as in
        // naturalCompare(). A folder of them read from the disk, created in
        // a shuffled order, plays in that one order.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + "/Same";
        QVERIFY(QDir().mkpath(root));
        QStringList names;
        for (int n = 1; n <= 300; ++n) {
            for (const char *pad : {"", "0", "00"})
                names.append(QStringLiteral("Track %1%2.mp3").arg(QLatin1String(pad)).arg(n));
        }
        QStringList shuffled = names;
        std::shuffle(shuffled.begin(), shuffled.end(), std::mt19937(20261209));
        for (const QString &name : shuffled)
            touch(root, name);
        QStringList expected = names;
        std::sort(expected.begin(), expected.end(), media::naturalLess);
        QCOMPARE(expected.mid(0, 4), QStringList({"Track 001.mp3", "Track 01.mp3", "Track 1.mp3", "Track 002.mp3"}));
        QCOMPARE(relative(root, media::expandPaths({root})), expected);
    }

    void firstFileOfAHugeFolderCostsLittleWork()
    {
        // The first file of a folder of 25,000 can play only once all of
        // its names are read and sorted. That work was 0.3 s of the reading
        // thread's own time in a Debug build here, most of it sorting, and
        // on a busy computer it stretched to over 2 s before the first file
        // played (tst_big_folder's openAFolderOf25000Files). Now about
        // 0.1 s.
        //
        // A bar in milliseconds went over now and then beside heavy load,
        // even as the best of three scans: the thread's own CPU time leaves
        // out waits for a CPU, but not the cache misses, page faults and
        // kernel time a busy machine adds, and a slow spell lasts long
        // enough to cover all three. So the scan is held to a yardstick
        // measured on the same thread right after it, which a slow spell
        // slows alike: sorting the same 25,000 names with naturalLess(), as
        // the folder's names were sorted before.
        //
        // What is held to it is the scan's own work: its time less that of
        // a bare listing of the folder, the cheaper of one right before it
        // and one after the yardstick (Qt's directory iterator, and
        // whether each entry is a visible file).
        // That listing is the file system's and Qt's work, which every scan
        // pays and no change of ours makes cheaper: about 40 ms here in a
        // Debug and in a Release build alike, while the yardstick, our own
        // code, takes 180 ms in Debug and 32 ms in Release. Held to the
        // yardstick whole, the scan passed in Debug (0.5) and failed in
        // every Release build (1.4-2.0), with its own work as cheap in both.
        //
        // The scan's own work must cost less than the sort alone did.
        // Here that share is about 0.7 in a Release build and 0.35 in
        // Debug (at most 0.75 and 0.45 beside heavy load), and with the old
        // sort back, more than 1.4 in Release and 1.1 in Debug every time.
        //
        // Linux only: the thread's CPU time is measured there.
#ifndef Q_OS_LINUX
        QSKIP("The thread's CPU time is measured on Linux only");
#else
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + "/All";
        QVERIFY(QDir().mkpath(root));
        QStringList names;
        for (int i = 25000; i >= 1; --i) {
            names.append(QStringLiteral("Track %1.mp3").arg(i));
            QVERIFY(bigfolder::touchFile(root + QLatin1Char('/') + names.last()));
        }
        media::expandPaths({root});   // the folder's listing is in memory, as right after it is made
        const auto cpuUs = [] {
            timespec ts{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
            return qint64(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
        };
        double best = -1;
        QStringList rounds;
        // The bare listing: what the file system and Qt charge for the
        // folder, which the scan pays as well, before any work of ours.
        const auto bareListingUs = [&] {
            const qint64 start = cpuUs();
            int listed = 0;
            QDirIterator it(root, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            while (it.hasNext()) {
                it.next();
                const QFileInfo entry = it.fileInfo();
                if (entry.isFile() && !entry.isHidden() && !entry.absoluteFilePath().isEmpty())
                    ++listed;
            }
            const qint64 us = cpuUs() - start;
            return listed == names.size() ? us : qint64(-1);
        };
        for (int round = 0; round < 3; ++round) {
            const qint64 listBeforeUs = bareListingUs();
            QVERIFY(listBeforeUs >= 0);
            qint64 start = cpuUs();
            qint64 scanUs = -1;
            QString first;
            media::scanPaths({root}, [&](const QStringList &files) {
                if (scanUs < 0) {
                    scanUs = cpuUs() - start;
                    first = files.first();
                }
            }, [&] { return scanUs < 0; }, media::scanFileLimit(), media::scanFolderLimit());
            QCOMPARE(first, root + "/Track 1.mp3");

            QStringList sorted = names;
            start = cpuUs();
            std::sort(sorted.begin(), sorted.end(), media::naturalLess);
            const qint64 yardstickUs = std::max<qint64>(1, cpuUs() - start);
            QCOMPARE(sorted.first(), QStringLiteral("Track 1.mp3"));

            // The listing is timed on both sides of the scan and the sort,
            // and the cheaper time kept: a slow spell over one listing
            // alone would take off more than the scan paid for its own, and
            // let a costly scan through.
            const qint64 listAfterUs = bareListingUs();
            QVERIFY(listAfterUs >= 0);
            const qint64 listUs = std::min(listBeforeUs, listAfterUs);

            const double share = double(std::max<qint64>(0, scanUs - listUs)) / double(yardstickUs);
            best = best < 0 ? share : std::min(best, share);
            rounds.append(QStringLiteral("(%1 ms - %2 ms) / %3 ms = %4")
                              .arg(scanUs / 1000).arg(listUs / 1000).arg(yardstickUs / 1000).arg(share, 0, 'f', 2));
            if (best < kHugeFolderFirstFileCpuShare)
                break;   // the best round decides, and this one is good enough: more can't change it
        }
        const QString detail = rounds.join(QStringLiteral("; "));
        if (qEnvironmentVariableIsSet("VP_BIG_FOLDER_REPORT"))
            qInfo("first of 25,000 files handed over, less a bare listing, after this share of a naturalLess() "
                  "sort of the names: %s",
                  qPrintable(detail));
        QVERIFY2(best < kHugeFolderFirstFileCpuShare,
                 qPrintable(QStringLiteral("reading 25,000 files to the first one, less a bare listing of them, "
                                           "cost %1 of a naturalLess() sort of their names at best (%2)")
                                .arg(best, 0, 'f', 2).arg(detail)));
#endif
    }

    void backgroundScanGivesTheSameListInBatches()
    {
        const bigfolder::Tree &tree = big();
        QVERIFY(tree.ok);
        FolderScan scan({tree.root});
        QStringList got;
        int batches = 0;
        connect(&scan, &FolderScan::filesFound, this, [&](const QStringList &files) {
            QVERIFY(!files.isEmpty());
            got += files;
            ++batches;
        });
        QSignalSpy finished(&scan, &FolderScan::finished);
        scan.start();
        QVERIFY(scan.isRunning());
        QVERIFY(finished.wait(10000));
        QVERIFY(!scan.isRunning());
        QCOMPARE(relative(tree.root, got), relative(tree.root, tree.expected));
        QVERIFY2(batches >= 2, "the first files come before the rest");
    }

    void slowDriveGivesTheFirstFilesEarly()
    {
        // A network drive: every folder takes 40 ms to list. The first
        // files come after the first folder, not after all 16.
        const bigfolder::Tree &tree = big();
        QVERIFY(tree.ok);
        media::setFolderDelayForTests(40);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        FolderScan scan({tree.root});
        QElapsedTimer clock;
        qint64 first = -1;
        QStringList got;
        connect(&scan, &FolderScan::filesFound, this, [&](const QStringList &files) {
            if (first < 0)
                first = clock.elapsed();
            got += files;
        });
        QSignalSpy finished(&scan, &FolderScan::finished);
        clock.start();
        scan.start();
        QVERIFY(finished.wait(20000));
        const qint64 all = clock.elapsed();
        QCOMPARE(relative(tree.root, got), relative(tree.root, tree.expected));
        QVERIFY2(all >= 16 * 40, qPrintable(QStringLiteral("all in %1 ms").arg(all)));
        QVERIFY2(first >= 0 && first < all / 2,
                 qPrintable(QStringLiteral("first files after %1 ms, all after %2 ms").arg(first).arg(all)));
        QCOMPARE(got.first(), tree.expected.first());
    }

    void stoppedScanSendsNothingMore()
    {
        const bigfolder::Tree &tree = big();
        QVERIFY(tree.ok);
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        auto scan = std::make_unique<FolderScan>(QStringList{tree.root});
        QSignalSpy found(scan.get(), &FolderScan::filesFound);
        QSignalSpy finished(scan.get(), &FolderScan::finished);
        scan->start();
        QVERIFY(found.wait(5000));
        scan->stop();
        const int seen = int(found.size());
        QTest::qWait(300);
        QCOMPARE(int(found.size()), seen);
        QCOMPARE(int(finished.size()), 0);
        // Deleting it waits only for the folder being read.
        QElapsedTimer clock;
        clock.start();
        scan.reset();
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
    }

    void veryDeepTreeIsBounded()
    {
        // 200 folders, each inside the last: read down to kMaxFolderDepth
        // levels, without running out of stack.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QString rel;
        QStringList expected;
        for (int depth = 0; depth <= 200; ++depth) {
            const QString file = rel + QStringLiteral("level %1.mp4").arg(depth);
            touch(tmp.path(), file);
            if (depth <= media::kMaxFolderDepth)
                expected.append(file);
            rel += QStringLiteral("d/");
        }
        media::LeftOut cut;
        QCOMPARE(relative(tmp.path(), media::expandPaths({tmp.path()}, media::kMaxFiles, media::kMaxFolders, &cut)),
                 expected);
        QVERIFY(cut.deep);   // and it says so
        QVERIFY(!cut.files && !cut.folders);
    }

    void boundsReachedAreSaid()
    {
        // The bounds only stop a runaway walk (a whole drive), and when one
        // is reached the scan says what it left out; reached exactly, with
        // nothing more there, it says nothing.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString flat = tmp.path() + QStringLiteral("/Flat");
        for (int i = 1; i <= 30; ++i)
            touch(flat, QStringLiteral("song %1.mp3").arg(i));
        media::LeftOut cut;
        QCOMPARE(media::expandPaths({flat}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(cut.files);
        QVERIFY(!cut.folders && !cut.deep);
        QCOMPARE(media::expandPaths({flat}, 30, media::kMaxFolders, &cut).size(), 30);
        QVERIFY(!cut.any());

        // Ten folders below the top one, a song in each, and a link that
        // loops back to the top: it is read once, and counts once.
        const QString tree = tmp.path() + QStringLiteral("/Tree");
        for (int i = 1; i <= 10; ++i)
            touch(tree, QStringLiteral("Album %1/song.mp3").arg(i));
#ifndef Q_OS_WIN
        QVERIFY(QFile::link(tree, tree + QStringLiteral("/Loop")));
#endif
        QCOMPARE(media::expandPaths({tree}, media::kMaxFiles, 5, &cut).size(), 4);   // the top and 4 albums
        QVERIFY(cut.folders);
        QVERIFY(!cut.files && !cut.deep);
        QCOMPARE(media::expandPaths({tree}, media::kMaxFiles, 11, &cut).size(), 10);
        QVERIFY(!cut.any());

        // The bound on files holds across what was picked, and for a
        // playlist's entries.
        QCOMPARE(media::expandPaths({flat + "/song 1.mp3", flat + "/song 2.mp3", flat + "/song 3.mp3"}, 2,
                                    media::kMaxFolders, &cut)
                     .size(),
                 2);
        QVERIFY(cut.files);
        QFile list(tmp.path() + QStringLiteral("/list.m3u"));
        QVERIFY(list.open(QIODevice::WriteOnly));
        for (int i = 1; i <= 30; ++i)
            list.write(QStringLiteral("Flat/song %1.mp3\n").arg(i).toUtf8());
        list.close();
        QCOMPARE(media::expandPaths({list.fileName()}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(cut.files);
        QCOMPARE(media::expandPaths({list.fileName()}, 30, media::kMaxFolders, &cut).size(), 30);
        QVERIFY(!cut.any());

        // The window's reading (FolderScan) says it too.
        media::setScanLimitsForTests(20, 0);
        const auto undo = qScopeGuard([] { media::setScanLimitsForTests(0, 0); });
        const ScanResult got = scanInTheBackground({flat});
        QCOMPARE(int(got.files.size()), 20);
        QVERIFY(got.leftOut.files);
    }

    void limitReachedExactlyLeavesNothingOut()
    {
        // The limit reached exactly, with nothing more there to add: the
        // scan says nothing, though there is more to look at (an empty
        // folder, one of only pictures, a picked .txt, a playlist's entry
        // that is no media). It once said files were left out.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        media::LeftOut cut;
        const QString top = tmp.path() + QStringLiteral("/Top");
        for (int i = 1; i <= 20; ++i)
            touch(top, QStringLiteral("song %1.mp3").arg(i));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/Empty")));
        touch(top, QStringLiteral("Pictures/cover.jpg"));
        touch(top, QStringLiteral("Pictures/Deeper/notes.txt"));
        QVERIFY(QDir().mkpath(top + QStringLiteral("/Pictures/Deeper/Empty too")));
        QCOMPARE(media::expandPaths({top}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(!cut.any());

        // Two folders picked, the first fills the list, the second is empty.
        const QString empty = tmp.path() + QStringLiteral("/Nothing");
        QVERIFY(QDir().mkpath(empty + QStringLiteral("/Inside")));
        QCOMPARE(media::expandPaths({top, empty}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(!cut.any());

        // Picks past the limit that are no media.
        touch(tmp.path(), QStringLiteral("readme.txt"));
        QCOMPARE(media::expandPaths({top + "/song 1.mp3", top + "/song 2.mp3", tmp.path() + "/readme.txt"}, 2,
                                    media::kMaxFolders, &cut)
                     .size(),
                 2);
        QVERIFY(!cut.any());

        // A playlist whose entries past the limit are no media.
        QFile list(tmp.path() + QStringLiteral("/list.m3u"));
        QVERIFY(list.open(QIODevice::WriteOnly));
        for (int i = 1; i <= 20; ++i)
            list.write(QStringLiteral("Top/song %1.mp3\n").arg(i).toUtf8());
        list.write("readme.txt\nTop/Pictures/cover.jpg\nTop/Empty\n");
        list.close();
        QCOMPARE(media::expandPaths({list.fileName()}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(!cut.any());

        // A playlist that fills the list, picked with the folder of its
        // songs: the folder adds nothing more (each song plays once).
        QFile songs(tmp.path() + QStringLiteral("/songs.m3u"));
        QVERIFY(songs.open(QIODevice::WriteOnly));
        for (int i = 1; i <= 20; ++i)
            songs.write(QStringLiteral("Top/song %1.mp3\n").arg(i).toUtf8());
        songs.close();
        QCOMPARE(media::expandPaths({songs.fileName(), top}, 20, media::kMaxFolders, &cut).size(), 20);
        QVERIFY(!cut.any());
        QCOMPARE(media::expandPaths({songs.fileName(), top}, 19, media::kMaxFolders, &cut).size(), 19);
        QVERIFY(cut.files);

        // The window's reading (FolderScan) says nothing either.
        media::setScanLimitsForTests(20, 0);
        const auto undo = qScopeGuard([] { media::setScanLimitsForTests(0, 0); });
        const ScanResult got = scanInTheBackground({top});
        QCOMPARE(int(got.files.size()), 20);
        QVERIFY(!got.leftOut.any());
    }

    void limitReachedAtAFolderEndIsSaid()
    {
        // The limit reached with the last file of a folder, more folders
        // waiting: what they hold was left out, and the scan says so, also
        // when the next folders are empty and the files are further on.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        media::LeftOut cut;
        // Its own files fill the list; a subfolder holds more.
        const QString top = tmp.path() + QStringLiteral("/Top");
        for (int i = 1; i <= 10; ++i)
            touch(top, QStringLiteral("song %1.mp3").arg(i));
        touch(top, QStringLiteral("Sub/more.mp3"));
        QCOMPARE(media::expandPaths({top}, 10, media::kMaxFolders, &cut).size(), 10);
        QVERIFY(cut.files);
        QVERIFY(!cut.folders && !cut.deep);
        QCOMPARE(media::expandPaths({top}, 11, media::kMaxFolders, &cut).size(), 11);
        QVERIFY(!cut.any());

        // The first album fills it; two empty ones, then songs deeper down.
        const QString lib = tmp.path() + QStringLiteral("/Lib");
        for (int i = 1; i <= 10; ++i)
            touch(lib, QStringLiteral("A/song %1.mp3").arg(i));
        QVERIFY(QDir().mkpath(lib + QStringLiteral("/B")));
        touch(lib, QStringLiteral("C/cover.jpg"));
        touch(lib, QStringLiteral("D/Disc 2/song.mp3"));
        QCOMPARE(media::expandPaths({lib}, 10, media::kMaxFolders, &cut).size(), 10);
        QVERIFY(cut.files);
        QVERIFY(!cut.folders && !cut.deep);

        // Two folders picked: the first fills it, the second has more.
        QCOMPARE(media::expandPaths({lib + "/A", lib + "/D"}, 10, media::kMaxFolders, &cut).size(), 10);
        QVERIFY(cut.files);

        // And in the background, as the window reads.
        media::setScanLimitsForTests(10, 0);
        const auto undo = qScopeGuard([] { media::setScanLimitsForTests(0, 0); });
        const ScanResult got = scanInTheBackground({lib});
        QCOMPARE(int(got.files.size()), 10);
        QVERIFY(got.leftOut.files);
    }

    void cueTracksPastTheLimitAreSaid()
    {
        // A CUE sheet with a file for each track, picked with its first
        // track: the tracks play from the sheet, each once. Past the limit
        // the rest of its tracks are left out, and the scan says so; the
        // pick that follows adds nothing, so it can't say it in the
        // sheet's place.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString album = tmp.path() + QStringLiteral("/Album");
        for (const char *f : {"01 One.flac", "02 Two.flac", "03 Three.flac"})
            touch(album, f);
        QFile sheet(album + QStringLiteral("/album.cue"));
        QVERIFY(sheet.open(QIODevice::WriteOnly));
        sheet.write("FILE \"01 One.flac\" WAVE\n  TRACK 01 AUDIO\n"
                    "FILE \"02 Two.flac\" WAVE\n  TRACK 02 AUDIO\n"
                    "FILE \"03 Three.flac\" WAVE\n  TRACK 03 AUDIO\n");
        sheet.close();
        const QStringList picked = {sheet.fileName(), album + QStringLiteral("/01 One.flac")};
        media::LeftOut cut;
        QCOMPARE(relative(album, media::expandPaths(picked, media::kMaxFiles, media::kMaxFolders, &cut)),
                 QStringList({"01 One.flac", "02 Two.flac", "03 Three.flac"}));
        QVERIFY(!cut.any());
        QCOMPARE(relative(album, media::expandPaths(picked, 2, media::kMaxFolders, &cut)),
                 QStringList({"01 One.flac", "02 Two.flac"}));
        QVERIFY(cut.files);
        QVERIFY(!cut.folders && !cut.deep);
        // Exactly its tracks: nothing left out (the picked track is one).
        QCOMPARE(media::expandPaths(picked, 3, media::kMaxFolders, &cut).size(), 3);
        QVERIFY(!cut.any());
    }

    void manyLooseFilesInTheBackground()
    {
        // A whole folder selected and dragged: 2,000 files, any order, read
        // in the background and sorted like any drop.
        const bigfolder::Tree &tree = big();
        QVERIFY(tree.ok);
        QStringList season;
        for (const QString &f : tree.expected)
            if (f.contains(QLatin1String("/Season 1/")))
                season.append(f);
        QCOMPARE(int(season.size()), 150);
        QStringList dropped = season;
        std::reverse(dropped.begin(), dropped.end());
        FolderScan scan(dropped, FolderScan::Order::AsDrop);
        QStringList got;
        connect(&scan, &FolderScan::filesFound, this, [&](const QStringList &files) { got += files; });
        QSignalSpy finished(&scan, &FolderScan::finished);
        scan.start();
        QVERIFY(finished.wait(10000));
        QCOMPARE(got, season);
    }

    void orderingADropKeepsEverything()
    {
        QCOMPARE(media::orderDroppedItems({}), QStringList());
        const QStringList missing = {"/no/such/b.mp4", "/no/such/a.mp4"};   // not paths: by text
        QCOMPARE(media::orderDroppedItems(missing), QStringList({"/no/such/a.mp4", "/no/such/b.mp4"}));
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        touch(tmp.path(), "a.mp4");
        const QString same = tmp.path() + "/a.mp4";
        QCOMPARE(media::orderDroppedItems({same, same}), QStringList({same, same}));   // no item lost
    }

private:
    struct ScanResult
    {
        QStringList files;
        media::LeftOut leftOut;
    };

    /// Reads `paths` as the window does: in the background, with the
    /// bounds the window has.
    ScanResult scanInTheBackground(const QStringList &paths)
    {
        ScanResult result;
        FolderScan scan(paths);
        connect(&scan, &FolderScan::filesFound, this, [&](const QStringList &files) { result.files += files; });
        QSignalSpy finished(&scan, &FolderScan::finished);
        scan.start();
        if (!finished.wait(30000))
            qWarning("the reading did not finish");
        result.leftOut = scan.leftOut();
        return result;
    }

    /// The big folder (tests/BigFolder.h), made once for the tests that
    /// only read it.
    const bigfolder::Tree &big()
    {
        if (!m_big.ok && m_bigDir.isValid())
            m_big = bigfolder::make(m_bigDir.path(), QStringLiteral(VP_TEST_DATA_DIR "/clip_160x90.mp4"));
        return m_big;
    }

    QTemporaryDir m_bigDir;
    bigfolder::Tree m_big;
};

QTEST_MAIN(TestPlaylist)   // a GUI app: the model returns fonts
#include "tst_playlist.moc"
