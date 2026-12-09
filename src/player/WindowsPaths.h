#pragma once

#include <QString>

/// Windows path spellings that the app hands to the system: the long-path
/// form, and the path Windows gives for an open file. Written so that every
/// computer runs the same logic (backslashes and the "\\?\" prefix are made
/// by hand, not by QDir::toNativeSeparators(), which does nothing off
/// Windows), and tested on Linux with a stand-in for the system
/// (tests/tst_playback.cpp). Only Windows builds ask the real system.
namespace windowspaths {

/// `path` as plain CreateFileW opens it on Windows, however long: a path of
/// 248 characters or more gets the "\\?\" prefix ("\\?\UNC\server\share\..."
/// for a network path), whole, with backslashes and nothing for Windows to
/// clean up ("." and ".." removed). Without the prefix CreateFileW refuses a
/// file path over 259 characters (MAX_PATH less its ending zero), and a
/// folder over 247, unless long paths are turned on in the registry and the
/// program says it can use them. Shorter paths, paths that already are
/// device paths ("\\?\..." or "\\.\..."), relative paths and links
/// ("https://...") are returned exactly as given.
QString longPathForm(const QString &path);

/// The question finalPath() puts to the system: open `nativeName` (a name
/// CreateFileW takes as it is) and give the path Windows has for the open
/// file, as GetFinalPathNameByHandleW(FILE_NAME_NORMALIZED |
/// VOLUME_NAME_DOS) spells it ("\\?\C:\..." or "\\?\UNC\server\share\..."),
/// or an empty string if it can't be opened.
using FinalPathQuery = QString (*)(const QString &nativeName);

/// FinalPathQuery's answer from Windows itself. Always empty off Windows.
QString systemFinalPath(const QString &nativeName);

/// The path Windows itself gives for the file at the whole path `path`
/// (either separator): links and junctions resolved, long names (not 8.3
/// ones) in their real case, a mapped network drive as its \\server\share
/// path; with forward slashes and without the "\\?\" prefix ("C:/...",
/// "//server/share/..."). `ask` is given the name longPathForm() makes, with
/// backslashes, so a path of any length can be opened. Empty if `ask` can't
/// open it (the file is gone, or `ask` answers empty).
QString finalPath(const QString &path, FinalPathQuery ask = &systemFinalPath);

} // namespace windowspaths
