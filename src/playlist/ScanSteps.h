#pragma once

// Apart from FolderScan.h, which goes into MainWindow.h and through it into
// most of the window's tests, so that they aren't all built again for it
// (as LeftOut.h; docs/ci.md).

/// Goes up as the disk gives what a FolderScan reads: while one runs, a count
/// that stays as it is means that the disk is waited for. One count for all
/// of them, as the window has one at a time; a stopped one adds nothing.
int folderScanSteps();
