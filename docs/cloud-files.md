# Files only in the cloud

On a Mac, a file in iCloud Drive (or another File Provider folder: Dropbox,
OneDrive, Google Drive) may be a placeholder: listed with its size, but with
no data on this Mac until something reads it. Reading it then waits, as long
as the download takes, with no way to tell how far it has got.

The player used to read such a file as any other: mpv's header look (the
`on_load` hook, `src/player/LocalStreams.h`) blocked on it, playback stayed
paused, and as mpv runs one hook at a time, picking another file didn't help.

Windows has the same: a file in OneDrive set to "online-only" (or a
placeholder of another app that uses Windows' cloud files: Dropbox, Google
Drive, iCloud for Windows) is listed with its size, and the first read of it
waits while Windows downloads all of it. Opening one video in such a folder
used to read every online-only camcorder `.MOD` beside it (to tell a video
from tracker music), so OneDrive fetched them all.

## What it does now

- **Telling them apart** (`cloudfiles::isCloudOnly()`,
  `src/player/CloudFiles.h`): a file under the home folder whose `stat()`
  flags include `SF_DATALESS`. Nothing is read, so nothing starts a download.
  On Windows (`cloudfiles::windows::isCloudOnly()`): a file, not a folder,
  on one of the computer's own drives whose attributes
  (`GetFileAttributesW()`, which reads the folder's record, not the file)
  include `RECALL_ON_DATA_ACCESS` or `RECALL_ON_OPEN` (`OFFLINE` alone
  doesn't count: nothing would tell when such a file is here). Network
  paths (`\\server\share`, mapped drive letters) are never asked, as a share
  that doesn't answer would hold up the window.
- **Downloading** (`cloudfiles::Download`, `CloudFiles.mm`): the app asks
  macOS for the file (`NSFileManager startDownloadingUbiquitousItemAtURL:`,
  or a file coordinator's read for other providers) and follows its progress
  (`NSProgress`). The picture area shows "Downloading <name> from iCloud"
  (just "Downloading <name>" for another provider's file) with a bar
  (`EmptyState::showFetching()`); the list shows ☁︎ beside the size. When
  the file is here, it plays where it was picked, paused or not as before. A
  download macOS reports as failed is reported as a file that can't be
  played, and the list moves on. One with no progress for 15 s
  (`kStalledMs`) keeps waiting, and the card asks whether the Mac is online.
  On Windows (`CloudFilesWindows.cpp`) a thread of its own reads the file
  through, which is what has Windows fetch it, and stops as soon as the file
  is no longer only in the cloud (if Windows still marks it so a moment
  after all of it was read, that is reported as a download that failed).
  Its progress is the space the file takes
  on the disk (`GetCompressedFileSizeW()`: a placeholder is a sparse file
  that fills as its data comes), "Downloading <name> from OneDrive" for a
  file in the person's OneDrive folders (`%OneDrive%`). Picking another file
  cancels the read, which tells OneDrive to stop.
- **Moving on**: picking another file, clearing the list or removing the file
  ends the wait at once. A header look still stuck on an earlier file
  (`OnLoad::abandonAllBut()`) is let go as soon as mpv takes the next file,
  so the next one never waits behind it.
- **Never read ahead**: the window's early fit (`videoprobe`, docs/sizing.md)
  and the file opened while the launch waits (`ExternalOpen`) skip such
  files.

## Tests

`tst_playlist`'s `windowsCloudOnlyFiles` drives the Windows check with a
stand-in for Windows (attributes as OneDrive sets them, network paths,
long paths), on every system; on Windows it also reads a real file's
attributes by its long-path form. Windows sets the recall attributes
itself, so no test here can make a real online-only file.
`tst_cloud_files` fakes the cloud (`cloudfiles::setForTest()`): the card and
its progress, playing once here, failing, and picking another file
meanwhile. `tst_player`'s `aStalledFileDoesNotHoldTheNext` checks the header
look letting go. A real download can't be tested on a machine with no iCloud
account; it was tried by hand on 12 December 2026 (six videos of 0.1-1 GB,
each played once downloaded, switching between them while they came).
A real OneDrive download on Windows hasn't been tried yet.
