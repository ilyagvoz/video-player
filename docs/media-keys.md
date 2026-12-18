# Media keys and the system's media panel

The keyboard's play/pause, next and previous keys (a laptop's Fn row, a
media keyboard), a Mac's Touch Bar and the buttons of Bluetooth headphones
control the player wherever the person is, another app in front too. The
system's own panel of what plays shows the file's name and has the same
buttons:

| System | The panel | How the player takes part |
|---|---|---|
| Windows 10 and 11 | the media pop-up beside the volume (Windows 11: also in Quick Settings) | the System Media Transport Controls (SMTC) of the player's window, `ISystemMediaTransportControlsInterop::GetForWindow` |
| macOS 13+ | Now Playing in Control Center and the menu bar | `MPRemoteCommandCenter` (the buttons) and `MPNowPlayingInfoCenter` (the file, playing or paused, its length and place) |
| Linux | the desktop's media panel and keys; `playerctl` | MPRIS on the session bus (`org.mpris.MediaPlayer2.VideoPlayer.instance<pid>`), where Qt has D-Bus |

`src/ui/MediaKeys.h` is the part every system shares; one file per system
does the rest (`MediaKeysWindows.cpp`, `MediaKeysMac.mm`,
`MediaKeysMpris.cpp`, `MediaKeysNone.cpp`).

## What a press does

Exactly what the window's own key for it does (`MainWindow::onMediaCommand`
triggers the same actions):

- **Play** and **Pause** set the state (Windows sends its play/pause key as
  one of these, by what the panel shows; headsets often have both). Play
  with the list played out, or held on the last frame, starts the list or
  that file again, as Space does.
- **Play/Pause** switches it (the Mac's key and the Touch Bar).
- **Next** and **Previous** follow the playlist as the buttons do: Next is
  off on the last file; Previous goes back to the start of the file, or in
  its first 3 seconds to the file before.
- Nothing changes the window's size or place ("Keep my size").
- With an empty list a press does nothing: the window's Space asks for
  files, but a key pressed in another app must not put up a file dialog.

Stop, seeking, speed, shuffle and repeat are not offered to the system.

## When the controls are taken

At the first file that plays, not when the app starts: a player that was
only opened leaves the keys to the app the person was listening to. They
are let go when the window closes. The system hears of a change (another
file, playing or paused, Next on or off), not of each tick; the panel runs
its own clock while a file plays, and a seek is told as a jump.

## A press that comes twice

While the window has the keys, a media key can reach the player both as a
key event of the window and from the system, which may pass the same press
on. Each press counts once: a press from the other way for the same thing
(play/pause, next or previous) within half a second
(`MediaKeys::kTwinMs`) is its twin and is dropped, whichever came first.
Two presses from the same way are two presses.

The half second runs from when the app was done acting on the first (the
next file asked for, the pause set) to when the second reached the app:
the system's press when the system passed it on (`Backend::pressed()`;
Windows calls it from a thread of its own as the press comes, MPRIS and
macOS on the app's thread as it gets to them), the window's key when the
window gets it (each system times its key events on a clock of its own).
On a busy computer the app can take longer than that to act on the first,
or to get round to the second, which waits meanwhile; timed from when each
was handled, the second counted anew and one press of Next skipped two
files (Linux CI, 18 December 2026). The window's media keys act through
`MediaKeys::windowKey()`, which runs the action, so it knows when the
action is done; the app's event filter sees each key once. A press is
kept for its twin for 10 s, as reports can be handled in another order
than they came in: Windows hands the window its keys ahead of the app's
queue, where the system's report of an earlier press may wait.

Not covered: where both reports reach the app only through its own
thread (MPRIS on Linux, and the window's key), other work of the app's
between the first and the second, longer than half a second, still
splits them. On Linux the desktop usually takes the media keys for
itself, so the window rarely gets them at all; a Mac sends them only to
Now Playing.

## Notes per system

- **Windows**: plain COM on the Windows Runtime's ABI headers
  (`windows.media.h`), no C++/WinRT, so the same code builds with MSVC (the
  installers) and llvm-mingw (the Wine check). Windows calls the button
  handler on a thread of its own; the press is passed to the app's thread.
  The panel shows every file as music (the title shows the same way, and
  MinGW's headers lack the video properties). A call Windows refuses is
  logged once ("Media keys: Windows refused ...") and changes nothing else:
  the window's own keys still work. The name the panel shows for the app
  comes from the installed program.
- **macOS**: the Mac sends the media keys only to the app that is "now
  playing", so the window never sees them as key events. An app that plays
  through Core Audio, as mpv does, becomes it by giving the commands targets
  and setting `playbackState` itself. libmpv's own Now Playing code is left
  out of its build (`-Dmacos-media-player=disabled`,
  `packaging/macos/build-libmpv.sh`): it would skip within mpv's own
  playlist, not the app's. On Windows, libmpv's own SMTC (`media-controls`)
  is off for libmpv by default.

## Tests

- `tests/tst_media_keys.cpp`: the shared rules on a stand-in (taken only once
  something plays, what the system hears, presses from another thread, a
  press as the window closes, a press that comes twice, also when the
  app's thread gets to the second late); then this
  system's own controls, read back from the system: on Windows the SMTC
  of a real window (Wine has them only in part, so there the check is
  skipped with Wine's answer); on a Mac Now Playing; on Linux MPRIS on a
  session bus of its own (`tst_media_keys_dbus`), called the way the
  desktop calls it: each change in the news the panel hears
  (`PropertiesChanged`), a seek as `Seeked`, and no look for a session
  bus when none is named (`noSessionBusLeavesDBusAlone`, first in that run).
- `tests/tst_window.cpp` (`systemMediaKeys*`,
  `aMediaKeyThatAlsoComesFromTheSystemCountsOnce`): the real window acting
  on the system's presses, the window's size unchanged, the panel told
  of a change of the list with no key pressed (a file added after the last),
  and one press that comes both ways counted once, each way first, with
  the window's thread held up for longer than `kTwinMs` while it acts on
  the first (as a busy computer is).
- Every other test program that makes the player's window uses a stand-in
  that does nothing (`tests/NoSystemMediaKeys.cpp`), so a test run never
  takes the media keys or the panel of the computer it runs on.

What only a person at the computer can see: the real keys and headphones
with another app in front, and the panel itself (the app's name and icon
in it).

Tests that start the real app (`tst_launch`, `tst_shipped`, `tst_odd_names`)
set `VP_NO_SYSTEM_MEDIA_KEYS=1` (read in `src/main.cpp`): that run takes
neither the system's media keys nor its panel, so a test run on the person's
own computer leaves them with the app they listen with. Unset, as when
anyone opens the app, nothing changes.
`app_media_keys_switch` (Linux CI, `tests/tools/media_keys_switch.py`)
proves both ways on the real app, on a session bus of its own: unset, the
app takes its `org.mpris.MediaPlayer2` name; with the switch, it takes none.
