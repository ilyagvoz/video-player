#pragma once

#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class QObject;

/// Files of a playlist that are no longer there: deleted, renamed, or in a
/// folder that was moved, or on a USB stick or network share that went away
/// while the list played. The player skips them, but asking libmpv for each
/// one costs the window a full update (about 6 ms of one CPU core each:
/// a moved folder of 2,000 files took 12 s at full CPU, flashing a note per
/// file). These find, with as few questions to the disk as can be, how far a
/// run of such files reaches, so the window skips it in one step.
///
/// The questions to the disk are asked on a thread of their own
/// (checkLater()): on a network share that has just dropped, one can wait
/// for the system's network timeout, and the window must not wait with it.
namespace missing {

/// True for a file on a disk (not a link such as https://...).
bool isLocal(const QString &path);

/// The highest folder above `path` that is gone, so every file under it is
/// gone too: the folder of `path` itself if that is gone and the folder
/// that held it is still there, else that folder's, and so on up to a
/// drive or mount that went away (E:/ on Windows). Empty if the folder of
/// `path` is still there (only the file itself is gone), or for a link.
/// Asks the disk once per folder level that is gone, plus once.
QString goneFolder(const QString &path);

/// True if `path` is inside `folder` (at any depth), by name alone: no
/// question to the disk. Either kind of slash; on Windows any case.
bool isInside(const QString &path, const QString &folder);

/// What findRun() found.
struct Run
{
    bool gone = false;   // `path` itself is not there
    int following = 0;   // how many of the files right after it are gone too
};

/// Is `path` gone (asked only if `askPath`; else it is known to be), and how
/// many of `following`, the files right after it in the list, in order, are
/// gone too: every one below goneFolder() of `path`, by name alone; else, if
/// only the file is gone, those in its own folder that are not there, asked
/// one by one for `lookAheadMs` at most. Stops at the first that is there,
/// or elsewhere.
Run findRun(const QString &path, bool askPath, const QStringList &following, int lookAheadMs);

/// Runs findRun() on a thread of its own, then `done` with its answer on
/// the thread of `receiver`, unless `receiver` is gone by then. A thread
/// that waits on a disk that never answers is left to wait; closing the
/// player doesn't wait for it.
void checkLater(QObject *receiver, const QString &path, bool askPath, const QStringList &following,
                int lookAheadMs, std::function<void(const Run &)> done);

/// What tells one version of a file from the next, as far as the disk says
/// without a read of it.
struct Version
{
    bool there = false;
    qint64 size = 0;
    qint64 modified = 0;   // ms since 1970
    bool operator==(const Version &other) const
    {
        return there == other.there && size == other.size && modified == other.modified;
    }
};

/// The file at `path` as it is now. Nothing for a link, or where neither the
/// file nor its folder answers: its drive went away, which says nothing of
/// the file.
std::optional<Version> versionOf(const QString &path);

/// versionOf() on a thread of its own, as checkLater().
void versionLater(QObject *receiver, const QString &path,
                  std::function<void(const std::optional<Version> &)> done);

/// For tests: how the disk is asked whether a file or folder is there
/// (QFileInfo::exists() unless set; nullptr puts that back).
using ExistsFunction = bool (*)(const QString &path);
void setExistsForTest(ExistsFunction exists);

} // namespace missing
