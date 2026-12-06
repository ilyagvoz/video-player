#pragma once

// A big folder as people keep them, for the "big folder" tests: 2,000 video
// and audio files in a show's season folders and an Extras folder, beside
// what such folders also hold (subtitles, .nfo, pictures, hidden files,
// macOS "._" shadows, Thumbs.db), a hidden folder, and links: one to a
// file, one to a folder already in the tree, one that loops back to the
// top, and one that points nowhere.
//
// The files are empty (so the tests stay fast) except the first one, which
// is a real clip so the window can play it. `expected` is the playlist, in
// the order it must have, built here from how the names were made rather
// than by sorting them.

#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>

#include <random>

namespace bigfolder {

constexpr int kMediaFiles = 2000;

inline bool touchFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly);
}

struct Tree
{
    QString root;           // the folder to open
    QStringList expected;   // the playlist it must give, absolute paths
    int otherEntries = 0;   // files and links that must not be in it
    bool ok = false;
};

/// Name of episode `e` of season `s`, in the styles real folders mix:
/// plain numbers, zero-padded numbers, mixed case, Cyrillic and Japanese
/// names, and a tag with the season number before the episode.
inline QString episodeName(int s, int e)
{
    switch (s % 6) {
    case 1: return QStringLiteral("Episode %1.mkv").arg(e);                          // 2 before 10 before 100
    case 2: return QStringLiteral("Episode %1.mp4").arg(e, 3, 10, QLatin1Char('0'));  // 001, 002 ...
    case 3: return QStringLiteral("%1 %2.MP4").arg(e % 2 ? QStringLiteral("episode") : QStringLiteral("Episode")).arg(e);
    case 4: return QStringLiteral("Серия %1.mkv").arg(e);
    case 5: return QStringLiteral("第%1話.mp4").arg(e);
    default: return QStringLiteral("Show.S%1E%2.720p.avi").arg(s, 2, 10, QLatin1Char('0')).arg(e, 2, 10, QLatin1Char('0'));
    }
}

/// Builds the tree in `parent`/Show. `firstClip` is copied as the first
/// file of the playlist.
inline Tree make(const QString &parent, const QString &firstClip)
{
    Tree t;
    t.root = parent + QStringLiteral("/Show");
    const QString root = t.root;
    QDir().mkpath(root);

    QStringList toCreate;   // relative paths of empty files
    QStringList expectedRel;

    // Loose files in the top folder, in the order they must play. Numbers
    // with many digits (past 64 bits), leading zeros, case.
    const QStringList loose = {
        QStringLiteral("00 Trailer.mp4"),   // the real clip
        QStringLiteral("01 Intro.MKV"),
        QStringLiteral("Clip 1.webm"),
        QStringLiteral("clip 2.webm"),
        QStringLiteral("Clip 10.webm"),
        QStringLiteral("favourite.mkv"),    // a link to a file, see below
        QStringLiteral("Mix 007.mp3"),
        QStringLiteral("mix 8.mp3"),
        QStringLiteral("Mix 0010.mp3"),
        QStringLiteral("Recording 18446744073709551615.flac"),
        QStringLiteral("Recording 18446744073709551616.flac"),
        QStringLiteral("Recording 100000000000000000000.flac"),
        QStringLiteral("Recording 99999999999999999999999999999.flac"),
    };
    expectedRel += loose;

    // Extras (100) and Extras/Deleted Scenes (87) sort before "Season ...".
    const int deleted = kMediaFiles - int(loose.size()) - 100 - 12 * 150;
    for (int i = 1; i <= 100; ++i)
        expectedRel.append(QStringLiteral("Extras/Extra %1.m4a").arg(i));
    for (int i = 1; i <= deleted; ++i)
        expectedRel.append(QStringLiteral("Extras/Deleted Scenes/Scene %1.mov").arg(i));
    // Season 1 .. Season 12: 2 before 10, 150 episodes each.
    for (int s = 1; s <= 12; ++s)
        for (int e = 1; e <= 150; ++e)
            expectedRel.append(QStringLiteral("Season %1/%2").arg(s).arg(episodeName(s, e)));

    for (const QString &rel : expectedRel)
        if (rel != loose.at(0) && rel != QLatin1String("favourite.mkv"))
            toCreate.append(rel);

    // What such folders also hold, none of it to play.
    QStringList other = {
        QStringLiteral("tvshow.nfo"), QStringLiteral("poster.jpg"), QStringLiteral("fanart.png"),
        QStringLiteral(".DS_Store"), QStringLiteral("._00 Trailer.mp4"), QStringLiteral("Thumbs.db"),
        QStringLiteral("Extras/notes.txt"), QStringLiteral(".hidden/secret.mp4"),
        QStringLiteral(".hidden/more/other.mkv"), QStringLiteral("Extras/Deleted Scenes/.thumbs/x.mp4"),
        QStringLiteral("Empty/.keep"),
    };
    for (int s = 1; s <= 12; ++s) {
        const QString dir = QStringLiteral("Season %1/").arg(s);
        other += {dir + QStringLiteral("season.nfo"), dir + QStringLiteral("folder.jpg"),
                  dir + QStringLiteral(".DS_Store"), dir + QStringLiteral("._") + episodeName(s, 1)};
        for (int e = 1; e <= 150; ++e) {
            QString srt = episodeName(s, e);
            srt.truncate(srt.lastIndexOf(QLatin1Char('.')));
            other.append(dir + srt + QStringLiteral(".srt"));
        }
    }
    toCreate += other;
    t.otherEntries = int(other.size());

    // Create in a shuffled order, so the folder's own order means nothing.
    std::mt19937 rng(20261206);
    std::shuffle(toCreate.begin(), toCreate.end(), rng);
    for (const QString &rel : toCreate) {
        const QString path = root + QLatin1Char('/') + rel;
        QDir().mkpath(path.left(path.lastIndexOf(QLatin1Char('/'))));
        if (!touchFile(path))
            return t;
    }
    if (!QFile::copy(firstClip, root + QLatin1Char('/') + loose.at(0)))
        return t;

#ifndef Q_OS_WIN   // links need extra rights on Windows
    // A link to a file plays like the file; a link to a folder already in
    // the tree, a loop back to the top and a link to nothing add nothing.
    if (!QFile::link(root + QStringLiteral("/Season 1/Episode 1.mkv"), root + QStringLiteral("/favourite.mkv"))
        || !QFile::link(root + QStringLiteral("/Season 1"), root + QStringLiteral("/Season 1 (link)"))
        || !QFile::link(root, root + QStringLiteral("/Season 2/loop"))
        || !QFile::link(root + QStringLiteral("/gone.mp4"), root + QStringLiteral("/broken.mp4")))
        return t;
    t.otherEntries += 3;
#else
    if (!touchFile(root + QStringLiteral("/favourite.mkv")))
        return t;
#endif

    for (const QString &rel : expectedRel)
        t.expected.append(root + QLatin1Char('/') + rel);
    t.ok = int(t.expected.size()) == kMediaFiles;
    return t;
}

} // namespace bigfolder
