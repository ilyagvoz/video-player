# Look and feel

> **Archived.** This is the text of December 2026, with its measurements. The current
> document is [../design.md](../design.md).

The owner asked for a player that is "intuitive and easy to use" with "no
fancy features". So the design has one idea: **the video owns the whole
window.** Everything else stays out of the way until the mouse moves.

*(The mockup that stood here was removed; the current window is in [screenshot.png](../screenshot.png).)*


Out of scope on purpose: subtitles, picture adjustments (brightness, colour,
zoom, crop), equalisers, speed control, skins, a library or media database.

## 1. Principles

1. **Nothing between the user and the picture.** No permanent toolbars, no
   status bar. The controls float over the bottom of the video and fade away.
2. **The window keeps the size you give it.** Opening a video never resizes
   it; the picture scales into it. The Fit button sizes the window to the
   video with no black bars; "Fit Every Video Automatically" in the
   right-click menu, off by default, does that for each video as it starts. Because the controls
   and the playlist float *over* the video, opening or hiding them never
   changes the window or the video size either.
3. **One obvious way to do each thing**, with a tooltip that names the
   keyboard shortcut.
4. **Dark and quiet.** Neutral near-black surfaces, light text, one warm
   accent colour used sparingly (progress, the playing item, focus).

## 2. Palette and type

| Token | Value | Used for |
|---|---|---|
| window | `#0E0F13` | window background, letterbox area |
| panel | `#16181E` (94 % opaque, over the window background) | playlist panel |
| surface | `#1F222A` | tooltips, menus, buttons on the empty screen |
| line | `rgba(255,255,255,0.08)` | separators, panel edge |
| text | `#ECECEC` | primary text and icons (`#F2F2F2`) |
| text-dim | `#9AA0AA` | secondary text, durations, hints |
| accent | `#FF8A3D` (gradient `#FF6B3D` to `#FFB547`) | seek progress, playing item, checked buttons |

Type is the system UI font (Segoe UI on Windows, San Francisco on macOS) at
13 px; time and durations at 12 px with tabular figures. No custom fonts.

## 3. Main window

Layers from bottom to top, all children of the central widget:

1. **Video** (`MpvVideoWidget`) fills the window (beside the playlist panel
   when it is open). Letterbox bars, when the
   window and video shapes differ, are `window` black.
2. **Control bar** (`ControlBar`, object name `ControlBar`) overlaid on the
   bottom edge, full width (minus the playlist panel when it is open),
   ~100 px tall including a transparent-to-black gradient so it reads on
   bright video.
3. **Playlist panel** (`PlaylistPanel`) on the right edge, 300 px wide (half
   the window in a window under 600 px). It stands beside the picture, not
   over it: while it is open the video widget ends where the panel starts,
   so the whole picture shows, and Fit sizes that part to the video
   (docs/sizing.md, rule 2). Opening or closing it never resizes the window.
4. **Empty-state hint** (centred) when nothing is loaded.

On **Windows** hide the menu bar (it would put a permanent strip above the
video): its commands live in the controls, the empty screen and a right-click
menu. On **macOS** keep the menu bar; it is global and costs no window space.
With no menu bar and overlaid controls, the window's only chrome is the
system title bar, which keeps the Fit rule simple.

### Control bar

```
[seek bar ─────────────────●──────────────────────────────────]
[⏮] [⏯] [⏭]  [🔊 ───●──]  12:41 / 33:20  2 of 8 · Ep 2.mp4  [▣ Fit] [☰] [⛶]
```

| Control | Object name | Icon | Tooltip | Behaviour |
|---|---|---|---|---|
| Previous | `PreviousButton` | `previous` | Previous (B) | Restart the item if more than 3 s in, else go to the previous item; once the list has finished, play the previous item |
| Play/Pause | `PlayPauseButton` | `play` / `pause` | Play/Pause (Space) | 28 px icon, the one larger button |
| Next | `NextButton` | `next` | Next (N) | Disabled on the last item |
| Mute | `MuteButton` | `volume-high` / `volume-low` (< 50 %) / `volume-muted` | Mute (M) | Click toggles mute, kept over a restart as the level is; at 0 % (where it shows `volume-muted`) it brings the sound back instead, at the last level that stood, at least 25 % (50 % after a start at 0). Never hidden: in a window too narrow for the slider, pointing at it opens the volume pop-up |
| Volume | `VolumeSlider` | | Volume: 70 % | 84 px slider, 0-100 %; a click jumps to the clicked level (like the seek bar); mouse wheel over it or over the video changes it by 5 % |
| Time | `TimeLabel` | | | `position / duration`, `h:mm:ss` once over an hour; whole seconds played, and the whole length once the last file waits at its end (`3:00 / 3:00`, not `2:59 / 3:00`); a length under a second reads `0:01` |
| Seek | `SeekSlider` | | the time under the pointer, in a tip above the bar (`SeekTimeTip`), clear of the time and the name | Click jumps there, drag scrubs; the mouse wheel moves 5 s a notch, as Left and Right (sideways scrolling too); full width above the buttons |
| Fit | `FitButton` | `fit` (a window with a diagonal arrow) and the word **Fit** | **Fit window to video (W)** | Resizes the window to the largest size with no black bars (the sizing rules in `src/sizing/`); disabled when no video is showing (idle or audio only) |
| Playlist | `PlaylistButton` | `playlist` | Playlist (P) | Checkable; shows/hides the panel |
| Fullscreen | `FullscreenButton` | `fullscreen` / `fullscreen-exit` | Fullscreen (F) | Esc also leaves fullscreen |
| Now playing | `NowPlayingLabel` | | | "2 of 8 · name" when the list has more than one file, else the name; elided in the middle. It shows with the controls, which come up for 2 s whenever a new file starts, so the name is seen in fullscreen too |
| Message | `MessageLabel`, `WholeMessageLabel` | | | Short amber notices in place of the name, e.g. "Can't play clip.xyz" for 6 s, "Volume 45 %" or "Muted" for 1 s after a key or the wheel. One whose words don't fit there, even with its file name shortened and the volume slider out of its way, shows whole just above the bar instead, over the video, on as many lines as it needs (`ControlBar::placeWholeMessage()`), and nothing in the bar moves. What is said of the film on screen ("Flat VR view: …", "Looking 30° right", "This file can't be skipped through", "No sound: this player can't decode …") goes as another file is asked for, and that one's name shows (`MainWindow::sayOfFilm()`); the rest stands its time: files added or left out, the sound device, the volume. Why a file didn't play or stopped ("Can't play …") is read first: what the next film says by itself (that it shows in its flat VR view, has no sound, or waits for a download), what a folder added or left out once it is read, and the sound device wait until its 6 s are over (`ControlBar::showFailure()`, `SayWhen`), and only the volume, the answer to a key or a drop, an Undo offer, or another file that fails shows over it. It goes as soon as the file it names plays after all; "… ended early: the file is cut short" stays, being true still |
| Undo | `UndoButton` | | Undo (Ctrl+Z) | Beside "Playlist cleared" for 8 s after the playlist's Clear; brings the list back at the same file and time |

A click never focuses a button or slider, so for a mouse user Space and the
arrow keys always reach the window's shortcuts. Tab alone does (section 7,
"Keyboard alone and screen readers").

In a narrow window the least needed controls go first: the volume slider,
then the time, Fit, the playlist button and fullscreen (each has a key, and
the right-click menu has them). The volume slider also goes as soon as it would leave the label by the
clock too little room to read ("2 of 8", or six letters of a single file's
name): what plays matters more, and Ctrl+Up, Ctrl+Down and the mute button
stand in for it. The volume button itself always stays: without the slider
beside it, pointing at it opens the **volume pop-up** (`VolumePopup`), the
same slider upright above the button, inside the window (shorter in a window
too low for all of it), where a click, a drag or the wheel sets the volume.
It closes a moment after the pointer has left it and the button, at once
when the window is wide enough for the slider again, and with the controls;
the controls don't fade while it is open. So after Fit on a phone video,
whose window is too narrow for the slider, the volume is still one move of
the mouse away. The label shows readable text or nothing: never a lone "…",
and the place in the list whole or not at all. **Play, previous, next and the volume button
always stay**; the window is never narrower
than they need, and when the playlist panel would leave them too little room
the bar keeps the full width and the panel stops above it.

The stylesheet colours only the player's own widgets (the bar, the panel and
the empty screen). Qt's own dialogs (About, message boxes, the file dialog on
Linux) keep the system's colours, so they read in light and dark mode.

### Fading

- The control bar is shown on any mouse movement
  over the window and fade out after **2 s** without movement; fade in
  120 ms, fade out 250 ms (`QPropertyAnimation` on a `QGraphicsOpacityEffect`,
  or on `windowOpacity` of an overlay).
- When the controls are hidden and the pointer is over the video, the
  **cursor is hidden** too (`Qt::BlankCursor`); it returns on movement.
- Controls stay visible while: the pointer is over the bar or the playlist
  panel, a slider is being dragged, a menu or tooltip is open, playback is
  paused, nothing is loaded, or the file is audio only.
- A keyboard action that changes something visible (seek, volume) shows the
  bar briefly, then it fades again after 2 s.
- The playlist panel does not auto-hide: the user opened it, the user closes it.

### Mouse on the video

- Single click: play/pause. Double click: fullscreen on/off (delay the single
  click by the double-click interval so a double click doesn't also pause).
- A drag on a VR video's flat view looks around, and doesn't pause
  (`docs/vr.md`).
- A click that brings the window forward (another app's window was the
  active one) only does that, as in most apps: it neither pauses nor plays
  (`MainWindow::pressBringsWindowForward()`). The system may say the window
  is active just before that click or just after it: a press in the 300 ms
  after counts as that click too. A double click there is still fullscreen.
  On Windows the press on mpv's own window of the picture brings the player
  forward too: that window takes no keyboard focus, but passes the system's
  question whether a press activates on to the player's window
  (`MpvVideoWidget`'s `DirectWindow::nativeEvent()`).
- Wheel: volume up/down 5 %. Over the seek bar it moves through the file
  instead, 5 s a notch: away from you (or to the right) forward.
- Right click: menu with Open files…, Open folder…, Add to playlist…,
  Play/Pause, Previous, Next, Mute, Fit window to video, Fullscreen, Show
  playlist, About, Third-party notices and Quit, each with its key.

## 4. Playlist panel

- Header: title "Playlist", item count, and three small buttons: **Add**
  (`add`, opens files), **Clear** (`clear`: empties the list and stops, with
  **Undo** offered in the control bar for 8 s, also Ctrl+Z / Cmd+Z), **Close**
  (`close`).
- One row per item: file name without the folder, duration on the right once
  known. Long names are elided in the middle.
- **Current item**: bold, accent colour, `now-playing` icon. The stylesheet
  can't tell which row plays, so the model provides it (`Qt::FontRole`,
  `Qt::ForegroundRole` `#FF8A3D`, `Qt::DecorationRole`). Give the other rows a
  transparent icon of the same size so all names line up.
- Double click or Enter on a row plays it. Click selects (several with
  Shift/Ctrl/Cmd).
- **Drag to reorder** inside the list (an accent line shows where it lands).
- **Delete / Backspace** removes the selected rows. Removing the playing item
  stops it and moves on to the next one.
- **Drop target**: files or folders dropped on the panel are inserted where
  they are dropped. Folders are added recursively, media files only, in
  natural order ("2" before "10"; as in Explorer and Finder, a name that
  starts with a space or symbol, like "_Extras" or "[Bonus]", before one
  that starts with a digit, and digits before letters). Loose files of one
  drop go in that order too, whichever file the drag started from.
- Footer hint, two lines: "Drop files or folders here to add" over "Drag to
  reorder · Delete removes". Empty list: "Drop files or folders here". A "·"
  is glued to the word before it (a no-break space), so a narrow panel never
  starts a line with it.

### Dropping on the video

While files are dragged over a playing (or paused) video, the video dims
and shows **two halves** (`DropZone`), the one under the pointer lit:

- **Play now** (left): the first of the files goes right after the playing
  one and plays at once; the others join the files still to come. What has
  played stays where it is, and Next goes on with what hadn't.
- **Add to playlist** (right): the files join the files still to come
  without interrupting what plays (sorted in by size as the app ships, never
  above the playing file), and a short message says how many were added.

Files in the list already are not listed again, however they are added
(a drop, the Add buttons, Add Folder); the message says how many were
there already. Once rows have been put in an order by hand (dragged, or
files dropped on a row), adding files never moves them.

If nothing is playing (an empty window, or the list has finished), there is
nothing to choose: the first dropped file starts at once. Over a finished
list the video dims and shows one panel, **Play** ("The playlist has
finished: this plays now"); the files go to the end of the list. Hold **Shift** (macOS: **Option** works too) while dropping
to **replace** the playlist and play the drop right away. Dropping on the open
playlist panel inserts the files where they are dropped.

A drop from another app (Explorer, Finder) brings the window to the front
with the keyboard, so Space, the arrows and M work at once, with no click
on it first (`MainWindow::takeKeyboardAfterDrop`, `ui/ComeForward.h`): the
app that started the drag keeps both otherwise, as Windows' foreground lock
and macOS's active app have it. The window is neither moved nor resized,
and a drag from within the window changes nothing.

The items of one drop (and of one pick in the Open or Add dialog, one
batch opened from Finder, or several items on one command line, as
Explorer starts the app for files dropped on its shortcut) play in a fixed
order, whatever order the file manager sends them in (`media::orderDroppedItems`): first the loose files,
in **natural name order** like a folder's; then each folder's contents,
folders in natural name order; then anything else, such as a URL, by its
text. Windows Explorer sends the item the drag started from first, so
episodes dragged by "Ep 5" would otherwise start mid-series, and a "Bonus"
folder could land between two episodes. Where the drop goes (the end of
the list, after the current file, or the row it is dropped on) is decided
as before; only the order within the drop is fixed.

### Big folders

A folder (or more than 64 files at once, such as a whole folder selected
and dragged) is read on a thread of its own (`FolderScan`), so the window
keeps answering while a big folder or a slow network drive is read. The
files join the list in batches, already in their final order: the first
batch as soon as the first folder with media in it has been read, so its
first file starts playing at once, then the rest at most every 100 ms (at
once when 500 wait), even while the drive is still listing folders with
nothing to play in them. The pointer shows a small hourglass meanwhile. A
few files (up to 64, no folder) opened or dropped while a folder is being
read join the list at once, and "Play now" plays them at once, right
after the playing file, whether the folder has shown anything yet or not;
folders wait their turn. Either way everything joins the list in the order
it was opened: what was opened earlier and is still being read goes before
files added later at the same place (the end, or the same row), and plays
first if nothing played. A folder stays where it was opened even if a file
added after it is dragged elsewhere before the folder shows, and a folder
dropped between two rows stays together even if rows, its own included,
are dragged around or deleted meanwhile; a drag inside the list moves the
rows picked up, even if the folder adds rows above them during the drag,
and files dropped between two rows land there even if the folder adds rows
above them in the same moment. If the list runs out before the next files are found,
the next one found plays. Opening something else in place of the list
stops the reading; clearing the list stops it too, and Undo brings back
the whole folder, playing on where it was; a folder opened after the
Clear whose files hadn't come yet goes after it, and one that is showing
already plays on, whole, with files added after it still after it. Only names are judged,
so subtitles, pictures and `.nfo` files cost nothing beyond the folder
listing; hidden files and folders (and, on every system, names starting
with a dot), folders reached twice through a link (a loop included) and
folders more than 64 levels down are skipped.
A 2,000-file folder takes about 20 ms on a local disk; `tests/tst_big_folder`
times it, and the same folder on a simulated slow drive, a music library
laid out artist / album (6,400 folders, 6,000 songs, about 0.1 s) and one
folder of 25,000 files (about 0.3 s, as the whole folder is listed before
its first file is known).

Even a few files are looked at on the disk on a thread of their own
(`FolderScan::look()`): on a network drive one look can take a second or
more (a NAS waking its disks, a share on busy Wi-Fi). The window waits
for the answer 0.1 s at most; a local disk gives it in well under a
millisecond, so there they join the list at once, as above. On a slower
drive the window goes on, and they wait their turn as a folder being read
does: they join when the drive answers, in the order opened, "Play now"
plays them right after the playing file then, opening in place of the
list replaces it then, and Clear and Undo bring them back. If the
disk gives nothing of them, or of a folder, for a second, that is said
("Waiting for the disk or network folder of Show.mkv. It opens once that
answers"), as a disk that hangs would leave the window with no word of why
nothing plays. The app's start looks at nothing it was given either: with
a file in a folder that didn't answer it had no window until that did.
Only the names
decide which files may go this way (videos, songs, CUE sheets, streams,
and a film's subtitles, poster or notes picked with it); the look asks
the disk only whether one of them is a folder after all ("Show.mkv"),
which is then read as a folder. `tests/tst_big_folder` opens them on a
drive that takes 0.6 s for each look, and wants the window never to stop
for over 0.2 s.

One open or drop adds at most 200,000 files and reads at most 50,000
folders (`media::kMaxFiles`, `media::kMaxFolders`): far past real
libraries, they only stop a runaway walk such as a whole drive dropped by
mistake. Nothing is cut off without a word: when a bound is reached, or
folders more than 64 levels down are skipped, the message line says so
for 12 s, what was left out first, e.g. "Some files were left out: added
the first 200,000 of Music" (a long folder name is shortened in its
middle; the rest always shows whole in the first-run window). It says so
only when a file was really left out: reached exactly, with nothing more
to add after it (an empty folder, say), it says nothing. One folder opened
with nothing to play in it is named: "No video or audio files in Music", or,
if the system doesn't let the player read it (macOS asks the person first
for Downloads, say), "Can't open Music: there is no permission to read the
folder". A folder inside it that may not be read is passed over without a
word: every drive has some of the system's own.

Dropped or opened files that can't play by their names (a photo, a text
file) are left out of the list, and the message line says so, again what
was left out first: "Left out photo.jpg: not a video or audio file ·
added 1 file" (a long name shortened in its middle; several go by their
number). Dot files a Mac leaves beside what is dragged (".DS_Store") are
not named. A folder whose name ends like such a file ("Trip.bak") is a
folder all the same: it is read, and never called left out. A video or
song saved under such a name (a video saved as "clip.txt", a download
still named "film.mp4.part") is looked inside: its first 4 KB tell
(`media::looksLikeMedia()`, `src/playlist/MediaSniff.cpp`), and it plays,
and isn't called left out. A camera's small copy of each clip (GoPro's
".LRV", DJI's ".LRF") and a DVD's subtitles (".sub") are built as videos
are, and are what their names say all the same: never looked inside,
even picked with the rest of a folder. Every such look at the disk is made off the
window's thread, as one could hold it up on a slow network drive: a few
files are looked at on a thread of their own (`FolderScan::look()`, whose
answer carries what was left out), and what is read in the background is
looked at by the reading thread (`FolderScan::namedNotMedia()`).

A folder's files are judged by their names, at no cost beyond the
listing, but for files whose names plainly don't say what they are: no
extension ("clip", from a chat app or a phone backup), ".txt", a Video
CD's ".DAT", or a last dot that starts no extension at all: an episode
("Show.S01E02"), a short number ("Episode.1") or words ("Mr. Robot S01").
Those are looked inside too,
on the reading thread, and play if they hold a video or a song; up to
256 of them in one open or drop (`media::kMaxLooksInside`), so a home
folder dropped by mistake costs a bounded number of reads (under a second
on a network drive, before that folder's files play); past it the rest
are left out, and the message line says some files weren't looked
inside. A file whose first 64 bytes are all text is no video or song,
whatever word it starts with ("caffeine", "MAC address", "Get free").
Any other extension the app doesn't know is taken at its word, and so
are pictures (cameras' raw photos too: ".CR3", ".ARW", ".RAF"), photo
apps' edit files (".AAE"), subtitles (".mks" too), documents, archives,
programs, downloads still in progress (".part", ".crdownload", ".!qB"),
backups ("film.mp4_original", "film.mp4~") and dot files: never read,
whatever they hold. A folder of videos holds them as a matter of course;
reading them would cost a look each on a network drive, list a backup
beside its film, and tell of a camera card's photos as not looked inside.

A few type names of media are other programs' too, and a folder of
videos or songs may hold such a file: raw DV and a spreadsheet saved as
DIF (".dif"), Scream Tracker music and a web page with server-side
includes (".stm"), a Korean phone's 3GP and a SketchUp material
(".skm"), a TV recording and a TypeScript source (".ts"), tracker music
and Go's "go.mod" (".mod"), Musepack and a Microsoft Project plan
(".mpp"). A folder's file under one of these names, and one beside an
opened video, is looked inside before it is listed: its first 64 bytes
plainly another program's (all text, in UTF-8 or UTF-16, a ZIP, an
Office file) leave it out, so a folder doesn't stop on a spreadsheet
with "Can't play" (`media::looksLikeOtherAppsHead()`; the names in
`sharedExtensions()`, `src/playlist/MediaFiles.cpp`). Under some names
the other programs' files may be binary, and the media always starts
with marks of its own: id Software's game music and Imago Orpheus songs
(".imf"), ZeroC's interfaces and Ice Tracker songs (".ice"), Visual C++
6's macros and DSIK modules (".dsm"), PlantUML's diagrams and WSD's DSD
(".wsd"), Java's signature files and IRCAM sound (".sf"), Space
Engineers' data and Bluetooth SBC (".sbc", and ".msbc"), Rosetta Stone's
and Radical's game sound (".rsd"), PC Stitch's patterns and voice
modems' PVF (".pvf"), Nintendo's game modules and Lego Mindstorms' sound
(".rso"), Ada's package specs and PlayStation 2 sound (".ads"), and
eleven trackers' songs against 3D models (".mdl": Quake, Half-Life,
Simulink), STEP CAD parts (".stp"), terrain models (".dtm"),
self-extracting archives' modules (".sfx"), DefleMask's songs (".dmf")
and the like (".med", ".psm", ".j2b", ".mt2", ".ams", ".plm"), Photoshop's
colour tables and dictaphones' ACT (".act"), Advantage Database's tables
and raw AAC (".adt"), countless programs' records and video recorders'
recordings (".rec"), CRI's game archives and Sega FILM (".cpk"), 3D
printers' models and DSMI's tracker music (".amf"), SELinux's file
contexts, Fortran's submodules and Future Composer's songs (".fc",
".smod"), Valve's game archives and Sony's PlayStation 2 sound (".vpk"),
Minecraft's region files and Capcom's game sound (".mca"), Aperio's
microscope slide scans and Square's PlayStation 2 sound (".svs"),
Finale's scores and Eurocom's game sound (".musx"), other programs' video
projects and Panic's Playdate video (".pdv"), other programs' templates
and forms and Scream Tracker Music Interface Kit's songs (".stx"), GPS
programs' waypoint lists and Marble's visual novel voices (".way"), other
programs' indexes and samplers' sample dumps (".sdx"), split archives'
302nd parts and D-Cinema sound (".302"; its other name ".daud", which
random bytes can have too), split archives' 722nd parts and
raw G.722 (".722"), Amiga's and Maya's pictures, voxel models and Amiga
sound (".iff", ".svx"), Wondershare's video editing projects and Psion's
voice notes (".wve"), StarMath's formulas and MIDI music (".smf"),
MacPaint's pictures and Monkey's Audio (".mac"), comic books packed with
ACE and Chuck Biscuits and Black Artist's songs (".cba"), Setext's text and
EasyTrax's songs (".etx"), other programs' format and report files and FM
Tracker's songs (".fmt"), FamiTracker's songs, which neither engine reads,
Family Tree Maker's trees and Face The Music's songs (".ftm"), FL
Studio's plugin states and ProTracker's modules (".fst"), IBM Spectrum
LSF's job scripts and NetShow's streaming ASF (".lsf"), PostScript and
MPEG program streams (".ps"), Windows Media Photo's pictures and Windows
Media (".wmp"), Fuxoft's ZX Spectrum AY music, which neither engine reads,
and Flash Video (".fxm"), R Markdown notebooks and RealMedia (".rmd"),
NScripter's game archives and Nullsoft Streaming Audio (".nsa"), Flash and
Animate projects and Nero's FLAC (".fla"), FontForge's fonts and Sega's
Sofdec films (".sfd"), HotDocs' answer files, IBM i2 Analyst's Notebook's
charts and Annodex (".anx"), NIST Smokeview's fire simulations,
NuSMV's models and SigmaTel's Motion Video (".smv"), many programs' string
tables and Sega's Dreamcast streams (".str"), µ-law sound with no
header and Sun's audio (".ulw"), synthesizers' preset banks, renderers'
lighting caches and ambisonic WAV (".amb"), plug-in packages and raw
Motion JPEG (".mjp"), games' data files, disc images and Konami's
XMD sound (".xmd"), Nintendo Switch's game packages and Computerized
Speech Lab's speech files (".nsp"), raw sound with no header and High
Voltage's ALP (".pcm"), GameCube's headerless ADPCM and Xilam's DERF
(".adp"), Personal Ancestral File's family trees and Ensoniq PARIS
(".paf"), the short names many programs' files take: DVD-flavoured
program streams (".dvd"), Silicon Graphics' movies (".mv", ".movie") and
Simbiosis's IMAX films (".imx"), Mach3's and Mach4's CNC macros and MPEG
(".m1s"), Max Payne's mod packages, a Motorola browser's documents and
MPEG (".mpm"), LibreOffice's gallery views and Apple's 3GPP (".sdv"),
Clarion's TopSpeed databases, Topcon receivers' logs, TexturePacker's
projects, Tinn-R's scripts and MPEG-TS (".tps"), MP4 under GOM Player's
name, which a driver installer registers too (".lmp4"), an audio CD's tracks as AIFF, which a disc
tool registers too and may save as raw CD audio with no header (".cdda"),
a "qtar" archive's name and Apple's QuickTime audio (".qta"), and
ACDSee's, Scrapbook Factory's and a GPS program's name and MP3 or
Shockwave Audio (".swa"). There a folder's file is listed only where its first bytes are
the media's, as the engines look for them (`media::headProvesMedia()`),
which also leaves out the forms they can't play (an IRCAM file FFmpeg
doesn't read, a Bluetooth capture with its radio's framing). A file of 16 MB
or more under such a name is taken at its name unread, as other
programs' are small, and hundreds of TV recordings on a network drive
then cost no round trip each; so is one only in the cloud. Not so
under ".msf", ".vpk", ".mca", ".svs", ".musx", ".pdv", ".sdx", ".302", ".daud", ".722", ".iff", ".cba", ".ftm", ".fst", ".ps", ".wmp", ".nsa", ".fla", ".anx", ".smv", ".ulw", ".str", ".amb", ".mjp", ".xmd", ".dvd", ".mv", ".movie", ".imx", ".pcm", ".nsp", ".adp", ".paf", ".m1s", ".mpm", ".sdv", ".lmp4", ".tps", ".cdda", ".qta" and ".swa", whose other
programs' files (Thunderbird's mail summaries, game archives, Minecraft
worlds, slide scans, scores with their sounds, video projects, maps'
spatial indexes, split archives' parts, Maya's renders, comic books of
scans, family trees with their photos, a sampler's state with its sounds,
print jobs, HDR photos, visual novels' archives, Flash projects,
investigators' charts, fire simulations, an hour's call as raw µ-law, a
game's string tables in every language, a Switch game, an album of raw
sound, a family tree with its photos, a game's mod package, a
database or a receiver's day of logs, a gallery with its pictures, a CD
track as raw CD audio)
can pass 16 MB, and whose media comes a few files to a folder:
those are looked inside at any size. Picked by
hand (opened, dropped, Open with), such a file is still tried. Raw G.722
(".722") has no header at all, and FFmpeg takes any file by that name for
it: a split archive's 722nd part played as loud white noise. Its bytes
are told by the codes its encoders write: no low band code of 0 to 3
(the byte's low six bits), which one byte in 16 of an archive's has: at
most one in 256 in its start and in 31 more stretches evenly spread to
its end (a raw film's or a screenshot's bytes can fit in long flat
stretches, but not everywhere), and its start is no ASCII text
(`media::laterBlocksProveMedia()`).

A file cut off part-way (an unfinished download or copy) plays up to the
cut, and the message line says it ended early. For an MP3 that is told
by its first frame, which states how many frames the whole song has
(LAME's and FFmpeg's Info and Xing headers, Fraunhofer's VBRI): the
player counts the frames there are, and a song more than 0.5 s short of
what it states ended early (`medialength::countMpegAudio()`), if the
file is also shorter than the bytes the header states: a whole song with
damage inside, whose broken frames don't count, isn't cut short. An AVI
is told the same way, by the frames its header states and where its RIFF
header says the file ends (`medialength::countAvi()`). Such a song or AVI
that is still being copied or downloaded as it opens looks the same, and
mpv plays it on as it grows: its end is judged against the length the
header states, so one that grew whole and played to its end says nothing.
It is looked at again each second (its size only), and counted again once
it reaches the size its header states, when it gets its whole length.
On a network drive mpv's cache reads such a file to its end as it opens,
and mpv's reader keeps that end however the file grows: the player then
has mpv read on (it drops what it read ahead and seeks to where it
plays), once the file is whole, or earlier as playback comes within 8 s
of what was read, for this and for a Matroska or MP4 file still being
written (`MpvPlayer::readOnIfMpvHeldAnOldEnd()`, tst_player
`grownAfterItsOldEndWasReadPlaysToItsEnd`). Once the file is seen to grow,
mpv reads it only 2 s ahead of playback, and as far as any file once it is
whole (`MpvPlayer::limitReadAhead()`; a file cut short for good is read as
any other), and the next file as far as any, also where the limit went
out as it started (tst_player `nextFileReadsAheadAsAnyAfterADownloadsLimit`): read to the end of what was there, mpv's reader waited at the
part still being written, and after 2 s with nothing new took it for all
there was, so a download that comes in bursts skipped seconds of a Matroska
film (mpv took the rest of that part for damage) and had an MP4 read on at
each burst, a gap in its sound each time (tst_player
`downloadInBurstsPlaysWholeAndReadsOnOnce`). A jump while mpv holds that
end drops what mpv read ahead with the jump, also a jump in what mpv holds
once the file is seen to grow: that had its reader go on from the old end,
where it stopped part way into a piece, and skip the rest of it. A jump past that end, into what has come
since, would land at it and end the file there (mpv's cache takes the jump
as one in what it holds, and FFmpeg's reader fails a short jump forward
once it has met an end). The drop goes with the jump, and with each read
on, in one command list, so a playing file can't end between the two, and
for FFmpeg's reader mpv reads on from where it plays first, and the jump
follows (`MpvPlayer::readOnForASeek()` decides, `sendSeekAfterADrop()`
sends; mpv may say the drop's own restart before it runs the jump, so the
jump ends at the first restart after mpv says it runs it, `MPV_EVENT_SEEK`;
tst_player `seekIntoWhatCameSinceMpvReadPlaysOn`, also with a pause right
after the drop, and right after another jump). mpv 0.37 crashes, and the
app with it, if it drops what it read ahead with no file there; the file
playing could end between the player's look at mpv and the drop (a jump
to the end of a cut-off file as it ends, or a read on as playback reaches
what mpv read). So for each drop mpv holds the file open (keep-open, not
paused there) before it is asked whether one is there, and the drop goes
only if one is: an end mpv says meanwhile doesn't count while the seek
after the drop runs, which decides (`MpvPlayer::dropReadAhead()`;
tst_player `aDropAsTheFilmEndsEndsItOrPlaysOn`, with a pause at the drop
until the film has met its end, before mpv holds it and while it does).
mpv runs what is asked at once (that look, the drop) ahead of what waits
in its queue, so a stop, or a change of keep-open (the end of the list
held or let go), that the player queued before could still run between
the look and the drop: none is dropped until mpv has answered each of
those, and said that the file a stop ended has gone (tst_player
`aStopOrUnholdQueuedBeforeADropDropsNothing`). The holds are set at once;
the player's other asks stay queued, as all are, and never wait for mpv.
Playback that catches up with a download waits at the end of what has come, and doesn't end
there: mpv held such an end only 2 s, and not at all before it had seen
the file grow, and then ended the file, cut short. While a file found cut
short may still be written (written to within the last 30 s as it opens,
or seen to grow since), mpv holds it at that end (its keep-open, not
paused there), the message line says "Waiting for more of film.mkv to
download" once the file has been seen to grow, and mpv reads on once 4 s
more have come (by the length counted for a Matroska or MP4 film, by the
bytes a second its header states for an MP3 or AVI), or the file is whole
(`MpvPlayer::onDownloadEdge()`, `afterGrowthLook()`). One that hasn't
grown for 30 s ends there, told as cut short (the last of a list is
held there, as at any end), after playing what came since mpv last read it,
if anything (what mpv's reader still followed as it came counts as read):
the message stays until playback moves on from there, or it ends. One
never seen to grow ends at the next look, within a second; one cut short
long before it opened ends at once, as mpv ends it (tst_player
`downloadWaitsAtItsEdgeAndPlaysOnAsItComes`). The read on there is a seek
to where playback waits, which mpv holds as an end; a song's or an AVI's
length is where playback is by then, so it gets past the refusal of a
seek to the end of a file mpv holds at its end (`MpvPlayer::startSeek()`),
short of the file's own end: one of the person's that took the read on's
place, as the file reached that end, is refused as any other there
(tst_player `aSeekToTheEndAfterAWaitingReadOnKeepsTheHeldEnd`).
A download that comes on steadily, but slower than it plays, never meets
such an end: mpv's reader waits at the end of a file that grows, and mpv
stood playback still until a second more was in (its paused-for-cache),
for about 2 s every 3 s, with no word of why. While such a file grows at
each look (two in a row; a look that finds it no bigger breaks the row only
once it last grew 3 s or more before, so a download written in pieces 2 s
apart still counts as coming), mpv now waits until 4 s are in, as at the edge,
reading that far ahead meanwhile (as before once a look finds it no
bigger: a download that stopped meets the edge, and waits there as above),
and the message line says "Waiting for more of film.mkv to download"
until playback moves on: a 60 s song or film coming at 0.6 times the
speed stops 5 times for about 7 s, each said, not 14-19 times for 2 s.
Once the file is whole, mpv reads on to its end ahead of playback, so its
reader's 2 s wait there doesn't stop playback short of it
(`MpvPlayer::onPausedForCache()`, `readToTheEnd()`; tst_player
`steadySlowDownloadWaitsAFewSecondsAndSaysSo`). Unless playback is near
that end as the file comes whole: mpv's reader, which saw it grow, waits
2 s at the end each time it meets it (FFmpeg's AVI and MP3 readers meet it
twice: 4 s), and mpv's decoders give their last moment only once it has.
Reading ahead can't make up for that, and no option of mpv's ends the
wait, so playback stood still up to 4 s a moment short of the end, unsaid
(a 60 s AVI coming at 0.6 times the speed: 1.3-2.6 s at 59.8 s). It is
said now, "Making sure film.avi has finished downloading", until mpv plays
on (`MpvPlayer::isWaitingForDownloadEnd()`; tst_player
`aDownloadThatComesWholeNearItsEndSaysWhyItStandsStill`).
A Matroska film written in pieces 2 s or more apart (one every 2 s, at 0.6
times the playing speed) met mpv's own reader in the middle of a cluster
(the part of the file that holds a few seconds of picture and sound): that
reader waits 2 s at the end of a file that grows, then takes what it has
for the end, and when the rest came mpv's Matroska reader read on from the
middle of a frame, took it for damage ("Corrupt file detected"), and
skipped to the next cluster. A 60 s film jumped seconds ahead 4-5 times a
minute, stood still 23 times unsaid, and ended a second short, told as cut
short, though all of it had come. Such a film (a Matroska or WebM file
whose Segment, of a size it states, ends past the file's end, written to
within the last 30 s as it opens) is now read through a stream of the app's
own ("vpgrowmkv://", `growingmkv`, GrowingMatroska.h): mpv reads only up to
the end of the last whole top-level element (each cluster, counted by the
sizes in its headers, never by its frames), and there the read waits while
the file grew within the last 3 s; mpv's playback waits meanwhile, said as
above. Once the file has stood still 3 s, all of it can be read, its end as
mpv's own reader takes one, so a download that stopped meets the edge as
before; once its Segment is all there, its end is the end at once (mpv's
own reader waits 2 s there too; tst_player
`matroskaDownloadThatComesWholeEndsWithNoWait`: a film that comes whole
as playback waits at its edge ends half a second later, not 3 s); a cut file last written a moment before it
opens is taken for one still coming, so its end shows up to 3 s later than
before (mpv's own reader ends at once on a file it hasn't seen grow). A
seek of the player's ends such a wait at once (`growingmkv::wake()`), so a
jump back doesn't wait for the next piece; so does one that first drops
what mpv read ahead, whose drop starts mpv's reader again at the end it
had met, after the seek is sent: that read waited until the file stood
still, and the seek 3 s with it (tst_player
`downloadInBurstsPlaysWholeAndReadsOnOnce`, a seek in what mpv holds). The same film now plays to its
end, its 11 stops each said, nothing skipped (tst_player
`matroskaDownloadInPiecesSecondsApartSkipsNothing`, in 7 s: a 30 s clip at
twice the speed, written at 0.4 times that, with a jump back during a wait;
the walk over the parts and which files go through the stream:
tst_matroska_start `growingFileWholeParts`, `stillBeingWritten`). A whole
file, one cut short long ago, a live recording (a Segment of no stated
size) and every other format are read by mpv as before. An
MP4 or MOV whose index comes last, as cameras and phones write them, can't play
at all once cut off before it; the reason says so ("the file is cut off
before its index (an unfinished download or copy?)"), or that its index is
missing, for a recording that was never finished
(`medialength::mp4Index()`), in place of "not a video or audio file".

**Copy-protected files.** An MP4 film or song whose every picture and sound
track is encrypted (saved from a streaming service, bought from iTunes, an
Audible book) can't play here, and says so: "Can't play Film.mp4: it is
copy-protected", short enough to be read whole in the bar, and marked in the
list, which goes on. It isn't opened at all
(`containercrop::Header::copyProtected`, `localstreams::Route`): mpv showed
grey pictures with no sound to the end, or jumped there, and saw no fault in
it. The player only names the reason, and nothing in it unlocks anything. A
file that would play must never be called protected, so the file's own word is
checked against what else it holds:

- one track that isn't encrypted is enough to play the file as before (a film
  with only its picture locked shows grey over its sound, with no message).
  Only an iTunes film's chapter pictures don't count: JPEG or PNG ones that a
  locked track names as its chapters';
- so is a track with some parts not encrypted, each with its own description;
- a "pssh" box, a key's place, says nothing: it stays in unlocked files;
- streaming services' "encv" and "enca" count only where their "tenc" box says
  that the samples are encrypted, and the records of how ("senc", "saiz") are
  there. Where the samples share one start value, sound may do without them: a
  locked song of that kind, or a film not in fragments, can then get no
  message, since nothing else tells it from an unlocked one;
- where the sound can be read as AAC, as an encoder writes it, the file has
  been unlocked and kept its old description: it plays. (A locked clip of a
  few tenths of a second can pass for that by chance: no message.)

Two rare kinds of unlocked file are refused all the same. Both kept their old
description and the records: a film in fragments with AAC sound (its movie box
lists no pieces of sound to check), and a film or song with no AAC sound. A
film whose start is unlocked, under the same description as the rest, mostly
isn't opened either, so that start no longer plays.

Not told, as nothing in the file is sure enough or it hasn't been looked into:
a DVD copied as it is (its packs' "scrambled" bits can stay set in a copy that
plays), and protected WebM, Matroska, Windows Media and transport streams.
`tst_container_crop` and `tst_mixed_folder` check all of this on stand-ins
(`tests/LockedClip.h`); no real protected file has been tried.

Files can go away under a playing list: deleted, renamed, a folder moved,
a USB stick or network share gone. A file that is gone is skipped with a
note ("Can't play 2.mp4: the file is no longer there") and marked in the
list, and the list goes on. A run of them goes in one step, after one try:
if the file's folder is gone, everything below the highest folder that is
gone (a whole drive, subfolders included) is passed over without asking
the disk again; if only files of a folder that is still there were
deleted, the next ones in that folder are checked, for 250 ms at most at a
time. The disk is asked on a thread of its own, so a share that takes
long to answer never holds the window. One note says how many: "Can't play 001.mp4 or 1,999 more: they are
no longer there". A file whose drive goes away while it plays stops where
the drive went, and the note says "2.mp4 stopped: the file is no longer
there", not that it is cut short. (mpv hands out its log after its other
news, so on a busy computer its word that the data ended early can come
after the end; then the file that stopped isn't named, and the note is
about the next ones: "Can't play 2.mp4 or 1 more". The same for a
transport stream, of which mpv never says so.) Rows added, removed or
dragged while the answer is out don't stop the list: it goes on from
where the file is then. A gone file plays again once it is back.

A disk or network folder can also stop giving its data for a moment, the
file still there. mpv takes a read that fails for the file's end, with
no word of it, so the player looks at how much of the file was read by
then (`ReadStops`): one that ends more than 2 s short of its length,
with a good part of its bytes unread, was stopped. The film waits there,
its place kept, and the disk is tried once a second, off the window's
thread: "2.mp4 stopped at 0:08: its disk or network folder doesn't
answer. It plays on once that does". When it answers, the file is opened
again at that place, paused if it was, trimmed of its black bars if Fit
had trimmed them, and in the window as it is, also with the automatic
Fit on. If it can't be opened yet, the same wait goes on. A skip
meanwhile (the keys, the bar, Previous) moves the place it goes on from,
and Pause has it wait there: the window keeps both itself and asks
nothing of mpv, which holds the last film of a list open where it
stopped and goes to its end after a skip that finds nothing to show.
After 20 s the wait ends: the file is marked, the note says that its
disk or network folder stopped answering, and the list goes on; the last
film of a list stays there, and Play or a skip tries the disk again. If
the disk answers all along and the film ends at the same place once
more, that is its end, as at any (a damaged file, or a slide show whose
last picture stands much longer than the others): the list goes on
without a word. A film stopped in the last 3% of its bytes (32 MB at
most) ends as if played, since a whole file can hold its index there.
After a skip that finds nothing to play, mpv's time is that of the file's
end. So the place skipped to counts, and the disk is tried first: if it
answers, that was the end, as before. The same goes for the place V was
pressed at where the processor makes the flat view: mpv goes there again
for its picture (`ReadStops::mpvGoesAgain()`).

A disk or network folder can hang instead: a read of it neither gives data
nor fails, for minutes or for good. mpv waits for it, the picture standing
still, and plays on by itself from there once it answers. So while a film
stands still for a second where it should play, skip or open, its disk is
asked for a few bytes of it, off the window's thread (`DiskHangs`). A slow
disk gives them, and nothing is said. If none come for 3 s, the note above
says so, or "2.mp4 can't open yet: its disk or network folder doesn't
answer. It opens once that does", until the disk answers or another file is
asked for. Next, Previous or a stop doesn't wait for that disk: mpv can't
let go of the film before its read ends, so after a second (at once if the
note shows) the player leaves that engine to close by itself, once the disk
answers, and plays on with a new one, set as the old one was. At most four
are left so at a time; then a film waits for one of them, as it would have.
mpv also lists the film's folder as it opens it, for subtitles, and answers
nothing until it has. So that folder is asked for its first entry before
mpv gets the film (`localstreams::OnLoad`): if it doesn't come, the player
can still say so, and go on to another film.
`tests/tst_closing` checks this.

A film saved over while it plays, as by a program that exports it once
more, mostly ends the same way: what was opened is empty, or no longer a
film from there on. So each try also asks whether the file is still the one
that was opened (`missing::versionLater()`, as in section 7a). If it has
changed, the new version is opened at the place kept, or plays from its
start if it is shorter than that. While that can't be opened (an MP4's index
comes last), the note says "2.mp4 stopped at 0:08: its file has changed and
can't be played yet. It plays on once it can", and no disk is blamed; after
the 20 s, that it can't be played as it is now.
`tests/tst_vanished_files` checks all of this.

## 5. Empty state

When nothing is loaded the whole window is a drop target. With the list
empty it shows (a list that stopped on a file it couldn't play: see 7a):

- the app icon, 64 px, slightly dimmed;
- **"Drop videos or a folder here"** (`EmptyHintTitle`);
- "Ctrl+O to open files · Ctrl+Shift+O for a folder" (`EmptyHintText`,
  Cmd on macOS; the "·" never starts a line);
- two buttons, **Open files…** and **Open folder…** (`EmptyOpenButton`);
- while something is dragged over the window, a dashed outline appears.

## 6. Audio-only files

No picture, so the window shows the empty-state background with the app icon
and the file name in place of the hint, and the controls stay visible. Fit is
disabled. The window size does not change. A song whose cover gives no picture
(an empty or damaged one) is shown so too: mpv's video output keeps the last
film's picture and size then, so the size counts for a cover only once its
decoder has given a picture (`MpvPlayer::Private::isCoverUnread()`).

## 7. Keyboard shortcuts

| Key | Action |
|---|---|
| Space | Play / pause. With an empty list, the Open Files window; not while a folder just opened is still being read, whose first film plays by itself |
| Left / Right | Seek back / forward 5 s |
| Shift+Left / Shift+Right | Seek back / forward 30 s |
| Up / Down | Previous / next item |
| Ctrl+Up / Ctrl+Down, mouse wheel (over the video or the volume slider) | Volume up / down 5 % |
| Mouse wheel over the seek bar | Seek forward (away from you, or to the right) / back 5 s a notch |
| M | Mute on/off; at 0 % it brings the sound back, as the volume button does |
| F, F11, Enter (Return) | Fullscreen on/off; also Alt+Enter on Windows and Linux, Ctrl+Cmd+F on macOS |
| W | Fit window to video ("window"; F is fullscreen, as in most players) |
| V | A VR video's flat view on/off: one eye's forward view, undistorted, or the picture as stored (docs/vr.md) |
| J / L, I / K | In the flat VR view: look left / right, up / down, 30 degrees a press, as far as the picture goes |
| Esc | Leave fullscreen |
| N / B | Next / previous item (B: restart it if more than 3 s in) |
| P | Show / hide playlist |
| Delete, Backspace | Remove selected playlist items (when the list has focus) |
| Alt+Up / Alt+Down (Option on a Mac) | Move the selected playlist items up / down (when the list has focus) |
| Tab / Shift+Tab | Walk the controls (below) |
| Menu key, Shift+F10 (Windows) | The right-click menu |
| Ctrl+O (Cmd+O) | Open files |
| Ctrl+Shift+O (Cmd+Shift+O) | Open folder |
| Ctrl+Z (Cmd+Z) | Undo clearing the playlist (for 8 s) |
| Ctrl+Q (Cmd+Q) | Quit |
| Cmd+W (macOS) | Close the window, as its close button does (File > Close Window) |
| Cmd+M (macOS) | Minimize to the Dock, not in full screen (Window > Minimize) |

Left/Right seeks are exact (mpv's `exact` seek), so 5 s is 5 s even on files
with keyframes far apart.

### Keyboard alone and screen readers

Every key above works wherever the keyboard is. Tab also walks the controls
one by one, in reading order: the video (where the window starts), the two
Open buttons of an empty window, the seek bar, Previous, Play/Pause, Next,
the volume button and slider, Undo (while offered), Fit, the playlist button,
fullscreen, then the open playlist: its list, Add, Clear and Hide. Hidden and
disabled controls are passed over, and Tab brings faded controls back first.
On the control Tab reached, Space or Return presses it, the volume slider
takes Left and Right, and Home, End, Page Up and Page Down move the seek bar.
Only Tab gives a control the focus, never a click, so the ring (white round a
button, orange round a slider's handle) shows only then, and takes no room.
The controls stay while the keyboard is on them; a click on the picture ends
that. Tab into the list chooses the playing row; Up and Down then choose another (after a click in
the list they play the previous and next item, as everywhere else),
Return plays it. On a Mac, Tab reaches buttons and sliders only with
"Keyboard navigation" on in its settings (the list always).

The keyboard rests on the video: the window starts there and comes back to
it after an app switch or a dialog. Without that resting place Qt would give
a window that becomes active the first control Tab could reach, which on a
Mac with its default setting is the open playlist, and Up, Down and Return
would then move in the list. When an Open button the keyboard is on goes (a
file starts), the keyboard goes back to the video too, not on to the seek bar.

Screen readers (Narrator, VoiceOver, Orca) read Qt's accessible names, so
each control has one (`src/ui/Accessibility.h`, `setAccessibleName`): the
icon buttons say what a press does now ("Play" or "Pause", "Mute" or
"Unmute", "Fullscreen" or "Leave fullscreen"), with the tooltip and its key as
the description; the seek bar is "Position", its value a time ("1:05 of
4:30") over seconds, and a value the screen reader sets seeks there; the
playlist's rows add ", playing" or ", can't be played" (with why) to the
name. `tests/tst_access.cpp` reads all this the way a screen reader does,
and walks the keys.

## 7a. End of the list

When the last file ends, the player stays on its **last frame, paused**
(mpv's `keep-open` for the last file only); the seek bar still works, and
Play starts that file again. A seek past the end does the same. Files added
then play at once. A seek back into it from there (a click on the bar,
Left, the wheel over the bar) plays on from that place, as a seek in a
playing file does (`MainWindow::playsOnFromTheEnd()`); one that was paused
by the person and then taken to its end stays paused, as any paused seek.
Who paused it is the person's own last word, Play or Pause, and not mpv's: a
skip to the end of an MPEG-TS or MPEG-PS film often lands once mpv has
paused there (its last picture is sought again), which looks like a paused
film taken to its end (`MainWindow::pausedByItsEnd()`, `tst_window`
`leftFromTheEndOfARecordingPlaysOn`). And mpv can pause there while the seek
back is on its way (Left right after a Right to the end), so that it lands
paused: Play goes with such a seek, and again once it has landed
(`MainWindow::mayMeetTheEnd()`, `MpvPlayer::Private::endSeek()`,
`tst_window` `leftRightAfterRightToTheEndPlaysOn`).

A file can change while it is open: an export saved once more over the same
file, a recording still being written, a file deleted or emptied. mpv holds
on to the one it opened, and one written over in place stood still at its
end, whatever was pressed. So when it is played again from its end, the disk
is asked whether the file is still the one that was opened (its size and the
time it was last written: `missing::versionLater()`), and if not it is opened
again and plays from the same place, or says why it can't
(`MainWindow::playNewVersion()`). The disk is asked on a thread of its own
while the file plays again as ever, so a slow or sleeping disk holds nothing
up, and an unchanged file isn't opened again. A seek bar still held is let go
first, a skip pressed while the new version opens counts from the place it
is to play from, and one shorter than that place plays from its start. A disk that doesn't answer for
the file's folder either says nothing of the file, and nothing changes. On
Windows a file that is open may keep the other program from saving over it.
`tests/tst_vanished_files` checks this too.

A last file that is cut short says so there, by the same rule as any other
(`MpvPlayer::endedEarly()`): held, it never ends for mpv, so the player tells
it as it reaches that end (`sayIfCutShort()`), each time it is played to it.

A last file of which nothing could be decoded (an unfinished download whose
pictures are all zeros) has no last frame to stay on: the player lets go of
it there, so that mpv says that it failed, and it shows as "Can't play", as
it would with another file after it (`endIfNothingPlayed()`).

Paused before the end of any other file, a seek to its end (Right, the bar
dragged there) keeps the pause: a film waits on its last frame, and a song,
which mpv ends once its last sound is queued for the output (paused or not,
within about 0.2 s of its end; mpv 0.37 and 0.41 alike), leaves the next
file paused at its start, where Play plays it (`MainWindow::onEndOfFile()`,
tst_window `aSongPausedAtItsEndLeavesTheNextPaused`). Paused means as the
window last asked mpv, not as mpv last said (`MpvPlayer::isPauseAsked()`):
mpv says pause changed only after its other reports, so a Play pressed in
the moment the song ends counts, and the next file plays
(`aPlayPressedAsAPausedSongEndsIsKept`).

When the last file **can't be played**, the list stays, and so does what
happened: in place of the start screen the window says "Can't play
Song.mp3", the reason ("The sound device could not be opened") and "Space
plays the playlist from the start". If no file of the list could be played:
"Can't play any file in the playlist", with the last one's name and reason.
A file alone says "Space tries it again" and keeps the two Open buttons. With
no file current (the last row deleted while it played) it says "3 files in
the playlist". Previous, Play, a pick in the list and a drop work as after a
finished list. The start screen shows only once the list is empty.

## 8. App icon

A dark rounded tile with a warm "viewfinder" frame around a play mark. The
frame is the player's signature feature, fitting the window to the video;
the `fit` control icon used the same shape until a first-use test found it
read as the logo; it is now a window with a diagonal arrow, with the word
"Fit" beside it. At 32 px and below a bolder
variant (two corners, larger play mark) keeps it legible.

| File | What it is |
|---|---|
| `resources/icons/app/icon.svg` | master artwork |
| `resources/icons/app/icon-small.svg` | 16-32 px variant |
| `resources/icons/app/icon.ico` | Windows, 16-256 px (embedded in the .exe) |
| `resources/icons/app/icon.icns` | macOS, 16-1024 px on Apple's icon grid (in the .app bundle) |
| `resources/icons/app/icon-256.png` | window icon, `:/icons/app.png` |

## 9. Using the resources in code

Everything is compiled into the app from `resources/resources.qrc` by
`cmake/AppResources.cmake`.

| Resource | Path |
|---|---|
| Stylesheet | `:/style/style.qss` |
| Control icons, 24 px and 48 px | `:/icons/<name>.png`, `:/icons/<name>@2x.png` |
| Window icon | `:/icons/app.png` |

Icon names: `play`, `pause`, `previous`, `next`, `volume-high`, `volume-low`,
`volume-muted`, `fit`, `fullscreen`, `fullscreen-exit`, `playlist`, `add`,
`clear`, `close`, `folder`, `now-playing`.

```cpp
// main.cpp, after creating QApplication
QFile qss(QStringLiteral(":/style/style.qss"));
if (qss.open(QIODevice::ReadOnly))
    app.setStyleSheet(QString::fromUtf8(qss.readAll()));
app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));

// Build icons from both sizes. Qt 6.4 only picks up "@2x" files on its own
// when the screen is already high-DPI at load time, so add both explicitly.
QIcon vpIcon(const QString &name)
{
    QIcon icon;
    icon.addFile(QStringLiteral(":/icons/%1.png").arg(name));
    icon.addFile(QStringLiteral(":/icons/%1@2x.png").arg(name));
    return icon;
}
```

Widgets styled by object name (`ControlBar`, `PlaylistPanel`) are plain
`QWidget`s, which only paint a stylesheet background with
`setAttribute(Qt::WA_StyledBackground)`.

Overlaying normal widgets on the `QOpenGLWidget` video works, since Qt
composites `QOpenGLWidget` with its siblings; keep the overlays as siblings
of the video widget (not children of it), raised above it.

## 10. Changing the artwork

Edit the SVGs, then regenerate the PNG, ICO, ICNS and `.qrc` files and the
mockup:

```sh
pip install cairosvg pillow
python3 scripts/design/make_icons.py          # --check only reports stale files
npm install playwright && npx playwright install chromium
node scripts/design/render_mockup.mjs
```
