# Look and feel

The owner asked for a player that is "intuitive and easy to use" with "no
fancy features". So the design has one idea: **the video owns the whole
window.** Everything else stays out of the way until the mouse moves.

![The player with its playlist open](screenshot.png)

*The app itself, on Linux, playing a made-up film.*

Out of scope on purpose: subtitles, picture adjustments (brightness, colour,
zoom, crop), equalisers, speed control, skins, a library or media database.

## 1. Principles

1. **Nothing between the user and the picture.** No permanent toolbars, no
   status bar. The controls float over the bottom of the video and fade away.
2. **The window keeps the size you give it.** Opening a video never resizes
   it; the picture scales into it. The Fit button sizes the window to the
   video with no black bars. "Fit Every Video Automatically" in the
   right-click menu, off by default, does that for each video as it starts.
   Opening or closing the playlist never resizes the window either.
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
| text-dim | `#9AA0AA` | secondary text, file sizes, hints |
| accent | `#FF8A3D` (gradient `#FF6B3D` to `#FFB547`) | seek progress, playing item, checked buttons |

Type is the system UI font (Segoe UI on Windows, San Francisco on macOS) at
13 px; the time at 12 px with tabular figures. No custom fonts.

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
   ([sizing.md](sizing.md), rule 2). Opening or closing it never resizes the window.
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
| Message | `MessageLabel`, `WholeMessageLabel` | | | Short amber notices in place of the name (below) |
| Undo | `UndoButton` | | Undo (Ctrl+Z) | Beside "Playlist cleared" for 8 s after the playlist's Clear: brings the list back at the same file and time. Beside "Window fitted to the video" after a Fit: brings back the size, place and picture from before it ([sizing.md](sizing.md)) |

**Messages.** "Can't play clip.xyz" stands for 6 s; "Volume 45 %" or "Muted" for
1 s after a key or the wheel.

- One whose words don't fit there shows whole just above the bar instead, on as
  many lines as it needs (`ControlBar::placeWholeMessage()`). Nothing in the bar
  moves.
- What is said of the film on screen ("Flat VR view: …", "This file can't be
  skipped through") goes as another file is asked for (`MainWindow::sayOfFilm()`).
- Why a file didn't play is read first: other notices wait until its time is over
  (`ControlBar::showFailure()`). Only the volume, the answer to a key or a drop, an
  Undo offer, or another file that fails shows over it.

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

- The control bar shows on any mouse movement
  over the window and fades out after **2 s** without movement; fade in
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
  ([vr.md](vr.md)).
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
- Right click: the menu (below).

### Menus

The right-click menu has every command, each with its key. On macOS the same
commands are in the menu bar too, under File, Playback, View, Window and Help.

| Group | Commands |
|---|---|
| File | Open Files…, Open Folder…, Add to Playlist…, Add Folder to Playlist…, Quit |
| Playback | Play/Pause, Previous, Next, Back and Forward 5 and 30 Seconds, Volume Up, Volume Down, Mute, Undo Clear Playlist |
| View | Fit Window to Video, Undo Fit, Fit Every Video Automatically, Flat VR View, Fullscreen, Show Playlist |
| Help | Keyboard Shortcuts, About Video Player, Third-Party Notices… |

macOS adds Close Window (File) and Minimize (Window).

## 4. Playlist panel

- Header: title "Playlist", item count, and four small buttons: **Add files**
  (`add`), **Add a folder** (`folder`), **Clear** (`clear`: empties the list and
  stops, with **Undo** offered in the control bar for 8 s, also Ctrl+Z / Cmd+Z),
  **Close** (`close`).
- One row per item: file name without the folder, its size on the right. Long
  names are elided in the middle. A file that can't be played is dimmed, with a
  warning mark and the reason in its tooltip.
- **Current item**: bold, accent colour, `now-playing` icon. The stylesheet
  can't tell which row plays, so the model provides it (`Qt::FontRole`,
  `Qt::ForegroundRole` `#FF8A3D`, `Qt::DecorationRole`). Give the other rows a
  transparent icon of the same size so all names line up.
- Double click or Enter on a row plays it. Click selects (several with
  Shift/Ctrl/Cmd).
- **Drag to reorder** inside the list (an accent line shows where it lands).
- **Delete / Backspace** removes the selected rows. Removing the playing item
  stops it and moves on to the next one.
- **Right click** on a row: Play, Remove from Playlist.
- **Drop target**: files or folders dropped on the panel are inserted where
  they are dropped.
- Footer hint: "Drop files or folders here to add", "Double-click plays · Drag to
  reorder", "Right-click or Delete removes". Empty list: "Drop files or folders
  here". A "·" is glued to the word before it (a no-break space), so a narrow
  panel never starts a line with it.

### Dropping on the video

While files are dragged over a playing (or paused) video, the video dims
and shows **two halves** (`DropZone`), the one under the pointer lit:

- **Play now** (left): the first of the files goes right after the playing
  one and plays at once; the others join the files still to come. What has
  played stays where it is, and Next goes on with what hadn't.
- **Add to playlist** (right): the files join the files still to come
  without interrupting what plays (sorted in by size as the app ships, never
  above the playing file), and a short message says how many were added.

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

The order of the files in one drop is the list's own
([opening-files.md](opening-files.md)), whichever file the drag started from.

### Big folders

Read in the background, while the window keeps answering:
[opening-files.md](opening-files.md), "Big folders and slow drives".

### Copy-protected files

Named, never opened: [damaged-files.md](damaged-files.md), "Copy-protected". That
document has files that are cut short, still downloading, gone or changed too.

## 5. Empty state

When nothing is loaded the whole window is a drop target. With the list
empty it shows (a list that stopped on a file it couldn't play: see section 8):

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
| V | A VR video's flat view on/off: one eye's forward view, undistorted, or the picture as stored ([vr.md](vr.md)) |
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

## 8. End of the list

When the last file ends, the player stays on its **last frame, paused**
(mpv's `keep-open`, for the last file only). The seek bar still works.

| From there | What happens |
|---|---|
| Play | The file starts again. If it changed on disk meanwhile, the new version opens ([damaged-files.md](damaged-files.md), "Changed while it is open"). |
| A seek back (the bar, Left, the wheel over the bar) | It plays on from that place (`MainWindow::playsOnFromTheEnd()`). If the person had paused it, it stays paused. |
| Files are added | They play at once |
| Previous | The item before it plays |

A last file that is cut short says so there. One of which nothing could be decoded
has no last frame, and shows as "Can't play".

**Paused before the end** of any file, a seek to its end keeps the pause: a film
waits on its last frame, and a song leaves the next file paused at its start.
Paused means as the window last asked mpv (`MpvPlayer::isPauseAsked()`), since mpv
reports a pause only after its other news. mpv can also pause by itself at the end
of an MPEG-TS or MPEG-PS film, which must not be taken for the person's pause
(`MainWindow::pausedByItsEnd()`, `mayMeetTheEnd()`).

When the last file **can't be played**, the list stays, and so does what
happened: in place of the start screen the window says "Can't play
Song.mp3", the reason ("The sound device could not be opened") and "Space
plays the playlist from the start". If no file of the list could be played:
"Can't play any file in the playlist", with the last one's name and reason.
A file alone says "Space tries it again" and keeps the two Open buttons. With
no file current (the last row deleted while it played) it says "3 files in
the playlist". Previous, Play, a pick in the list and a drop work as after a
finished list. The start screen shows only once the list is empty.

## 9. App icon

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

## 10. Using the resources in code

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

## 11. Changing the artwork

Edit the SVGs, then regenerate the PNG, ICO, ICNS and `.qrc` files:

```sh
pip install cairosvg pillow
python3 scripts/design/make_icons.py          # --check only reports stale files
```

The screenshot above is the Release build playing a film made from a drawing. Take
a new one when the window changes, never with a real film or a private file.
