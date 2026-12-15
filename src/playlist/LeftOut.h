#pragma once

// Apart from MediaFiles.h, which changes often, so that a header that only
// needs this (FolderScan.h, and through it MainWindow.h) doesn't rebuild most
// of the app and its tests on each change there (docs/ci.md).
namespace media {

/// What a scan left out because it reached one of its bounds. Nothing is
/// left out quietly: the window tells the person (MainWindow).
struct LeftOut
{
    bool files = false;     ///< it stopped at `limit` files: more were there
    bool folders = false;   ///< it stopped after `maxFolders` folders: more were there
    bool deep = false;      ///< folders more than kMaxFolderDepth levels down weren't read
    bool unread = false;    ///< more than kMaxLooksInside files whose names don't say: the rest weren't looked inside
    bool programs = false;  ///< files under a type name of media that programs use too (.ts, .mts), left out unread as their folder's reads found programs' files
    bool any() const { return files || folders || deep || unread || programs; }
};

} // namespace media
