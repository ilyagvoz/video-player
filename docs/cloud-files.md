# Files only in the cloud

On a Mac, a file in iCloud Drive (or another File Provider folder: Dropbox,
OneDrive, Google Drive) may be a placeholder: listed with its size, but with
no data on this Mac until something reads it. Reading it then waits, as long
as the download takes, with no way to tell how far it has got.

The player used to read such a file as any other: mpv's header look (the
`on_load` hook, `src/player/LocalStreams.h`) blocked on it, playback stayed
paused, and as mpv runs one hook at a time, picking another file didn't help.

## What it does now

- **Telling them apart** (`cloudfiles::isCloudOnly()`,
  `src/player/CloudFiles.h`): a file under the home folder whose `stat()`
  flags include `SF_DATALESS`. Nothing is read, so nothing starts a download.
- **Downloading** (`cloudfiles::Download`, `CloudFiles.mm`): the app asks
  macOS for the file (`NSFileManager startDownloadingUbiquitousItemAtURL:`,
  or a file coordinator's read for other providers) and follows its progress
  (`NSProgress`). The picture area shows "Downloading <name> from iCloud
  Drive" with a bar (`EmptyState::showFetching()`); the list shows ☁︎ beside
  the size. When the file is here, it plays where it was picked, paused or
  not as before. A download macOS reports as failed is reported as a file
  that can't be played, and the list moves on. One with no progress for
  15 s (`kStalledMs`) keeps waiting, and the card asks whether the Mac is
  online.
- **Moving on**: picking another file, clearing the list or removing the file
  ends the wait at once. A header look still stuck on an earlier file
  (`OnLoad::abandonAllBut()`) is let go as soon as mpv takes the next file,
  so the next one never waits behind it.
- **Never read ahead**: the window's early fit (`videoprobe`, docs/sizing.md)
  and the file opened while the launch waits (`ExternalOpen`) skip such
  files.

## Tests

`tst_cloud_files` fakes the cloud (`cloudfiles::setForTest()`): the card and
its progress, playing once here, failing, and picking another file
meanwhile. `tst_player`'s `aStalledFileDoesNotHoldTheNext` checks the header
look letting go. A real download can't be tested on a machine with no iCloud
account; it was tried by hand on 12 December 2026 (six videos of 0.1-1 GB,
each played once downloaded, switching between them while they came).
