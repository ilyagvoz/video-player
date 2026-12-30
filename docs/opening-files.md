# Opening files: what joins the playlist, and in what order

For how fast this is, see [startup-time.md](startup-time.md). For files that are
cut short, still downloading or gone, see [damaged-files.md](damaged-files.md).

## What an open does

| You open | What happens |
|---|---|
| A folder | Its videos and songs replace the list, subfolders included |
| One video | It plays first. The other videos of its folder join the list, sorted with it: the smaller ones play after it. |
| Several files | They become one list |
| Files while the player is open (double-click, Open with, the Dock) | The same window takes them. A file from another folder starts a new list; files of the playing folder join it. `--new-instance` opens a window of its own. |
| Files dropped on a playing video | Two halves to choose from: **Play now** puts the first right after the playing file and plays it; **Add to playlist** lets the film play on |
| Files dropped with Shift held (Option too on a Mac) | They replace the list |
| Files dropped on a row of the playlist | They go in at that place |

A file in the list already isn't listed twice. The message line says how many
were there.

Of up to 64 files opened together, the one that would play first plays, also if it
was listed already. Of more, the first new one plays, or, with none new, the
first of them in the list.

## The order

- **From the biggest file to the smallest**, as the app ships. Files of one size
  go by name.
- Names sort as in Explorer and Finder: "Ep 2" before "Ep 10", and a name that
  starts with a symbol before one that starts with a digit.
- Files added while something plays are sorted in among the files still to come,
  never above the one that plays.
- Once rows were put in an order by hand (dragged, or files dropped on a row),
  adding files never moves them.
- The order in which a file manager hands files over doesn't count: Explorer
  sends the one the drag started from first (`media::orderDroppedItems`).

## Big folders and slow drives

A folder, or more than 64 files at once, is read on a thread of its own
(`FolderScan`), so the window keeps answering. Sorted by size, the files join the
list together, once all are read. The pointer shows a small hourglass meanwhile.

- What was opened first plays first, in whatever order the drive answers.
- A few files opened while a folder is being read join at once.
- Opening something else in place of the list stops the reading. So does clearing
  the list, and Undo brings the whole folder back.
- Even a few files are looked at off the window's thread (`FolderScan::look()`):
  the window waits for the answer 0.1 s at most. If the disk gives nothing for a
  second, the message line says so.
- One open adds at most 200,000 files and reads at most 50,000 folders, 64 levels
  deep (`media::kMaxFiles`, `media::kMaxFolders`). When something was left out,
  the message line says so.

`tests/tst_big_folder` checks this on folders of up to 25,000 files, and on a
simulated slow drive.

## Playlist files and links

- **A playlist file** (`.m3u`, `.m3u8`, `.pls`) picked or dropped puts the files it
  names in the list, in its place. A folder's playlist files are not read, since
  the folder's own files are found anyway. A saved web stream (an `.m3u8` with
  `#EXT-X-` lines) plays as one video.
- **A `.cue` sheet** picked by hand plays the file it names, with its tracks as
  chapters.
- **Links** open only to files and web streams: `http`, `https`, `rtsp`, `rtmp`,
  `rtp`, `mms`, `srt` and their variants. The one list is `playback::mayOpen()` in
  `src/player/PlaybackPolicy.cpp`, wherever a link comes from. Any other link, such
  as `udp`, `ftp` or `smb`, stays in the list, marked "the player doesn't open links
  of this kind", and the list goes on.

## Which files count as video or sound

A folder's files are judged by their names, which costs nothing beyond the
listing. The names the app plays are in `src/playlist/MediaFiles.cpp`. Hidden
files, names that start with a dot, and folders reached twice through a link are
skipped.

Some files are looked inside too, off the window's thread:

- **Names that don't say what a file is**: no extension, `.txt`, `.dat`, or a last
  dot that starts no extension ("Show.S01E02"). They play if their first bytes are
  a video's or a song's (`media::looksLikeMedia()`). In a folder, at most 256 are
  looked at in one open.
- **Names that other programs use too**, such as `.ts` (also TypeScript), `.mod`
  (also Go's `go.mod`), `.dif`, `.mdl` or `.pcm`. One that is plainly another
  program's file is left out, so a folder doesn't stop on a spreadsheet with
  "Can't play". For some of these names the file must start with the media's own
  marks (`media::headProvesMedia()`). The full list, with what else uses each
  name, is `sharedExtensions()` in `src/playlist/MediaFiles.cpp`. Most files of
  16 MB or more are taken at their name, unread.

In a folder, never read, whatever they hold: pictures, subtitles, documents, archives,
programs, unfinished downloads (`.part`, `.crdownload`) and backups. A camera's
small copies (`.lrv`, `.lrf`) and DVD subtitles (`.sub`) are left out too.

**A file picked by hand is always tried**, except where its name and its first
bytes both say it is no media: then the message line says "Left out photo.jpg:
not a video or audio file". A video saved as `clip.txt` or `film.mp4.part` plays
when picked. A folder with nothing to play in it is named, and so is one that the
system doesn't let the player read.
