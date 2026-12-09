#pragma once

#include <QString>

/// Files of a playlist that are no longer there: deleted, renamed, or in a
/// folder that was moved, or on a USB stick or network share that went away
/// while the list played. The player skips them, but asking libmpv for each
/// one costs the window a full update (about 6 ms of one CPU core each:
/// a moved folder of 2,000 files took 12 s at full CPU, flashing a note per
/// file). These find, with as few questions to the disk as can be, how far a
/// run of such files reaches, so the window skips it in one step.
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

} // namespace missing
