# The screen stays on while a video plays

While a video plays, the screen doesn't dim, lock, start the screen saver or
sleep. When the video is paused, stopped, ends, can't be played, the window
closes, or only sound plays (music, also a song with a cover picture), the
screen sleeps again as the computer's own settings say.

## Why the app asks the system itself

mpv's `stop-screensaver` option (on by default) works through mpv's own
video windows: on Windows, macOS, X11 and Wayland the window code answers
mpv's "kill screensaver" request. This app draws mpv's pictures into its own
Qt window through libmpv's render API (`vo=libmpv`), and that output answers
the request with "not implemented" (`video/out/vo_libmpv.c` in mpv's
source). Before this change the screen slept in the middle of a film like
on an idle desktop.

## The rule

`src/power/KeepAwake.h`: the screen is kept on only while

- a file is open (mpv isn't idle),
- it plays (not paused, and not held on its last frame at the end, which is
  paused too), and
- it has a picture that moves: mpv's current video track is neither a cover
  (`albumart`) nor a still image.

Whether the picture moves is read once mpv knows the file's picture
(`MpvPlayer::videoSizeSettled()`). Until then the last file's answer stands,
so from one film to the next the screen stays on without a gap, and a song
after a film lets go as soon as it is known to be sound alone. A seek is no
pause: the screen stays on through it.

That read never waits for mpv (`MpvPlayer::readMpvProperty()`): it comes
as the file's first picture is shown, while mpv's core is still busy
starting the decoders and the video output, and a plain read
(`getMpvProperty()`) waits for the core, 0.2-0.5 s on a busy computer, with
the window frozen meanwhile. The answer arrives a moment later and updates
the request.

`KeepAwake` holds at most one request, whatever the order of play, pause,
seek, next file, sound-only file and close. It lets go when the window
closes (`MainWindow`'s destructor, before its slower teardown), when it is
destroyed itself, and when the player goes first.

## What each system is asked

`src/power/SystemKeepAwake.cpp`, behind a small seam
(`keepawake::Backend`), so tests can stand in for the system:

| System | Held with | Let go with | How to see it |
| --- | --- | --- | --- |
| Windows | `SetThreadExecutionState(ES_CONTINUOUS \| ES_DISPLAY_REQUIRED \| ES_SYSTEM_REQUIRED)` on the app's main thread | `SetThreadExecutionState(ES_CONTINUOUS)` | `powercfg /requests` (as administrator) lists VideoPlayer.exe under DISPLAY and SYSTEM |
| macOS | IOKit assertion `PreventUserIdleDisplaySleep` | `IOPMAssertionRelease` | `pmset -g assertions` lists "Video Player is playing a video" |
| Linux | `org.freedesktop.ScreenSaver.Inhibit` on the session bus, where Qt has its D-Bus module | `UnInhibit` with the cookie it gave | the desktop's own tools; nothing is asked without D-Bus |

These are what mpv's own windows ask on Windows and macOS. The system ends
each request itself when the app ends, also after a crash. On Linux the
calls never wait on the bus (a screen saver that hangs can't stall the
window), and a request that is let go of before the screen saver answers is
ended as soon as it does.

## Tests

- `tst_keep_awake`: the rule; the rule on a real (headless) player with a
  counting stand-in: a film, pause, play, seek, stop, songs with and
  without covers, a list from film to film to song and back, the end (held
  on the last frame and played out), a file that fails, 25 quick pauses,
  and closing in either order; `neverWaitsForMpv`: with every plain read of
  mpv made to wait 500 ms, the watcher's own work at each report of the
  picture stays under 100 ms, from a film to a song and back. Then the
  system's own request: on Windows
  the thread's execution state as Windows gives it back, on macOS the
  assertions macOS lists for the process.
- `tst_keep_awake_dbus` (Linux, where `dbus-run-session` is installed): the
  same test program on a session bus of its own, against a stand-in screen
  saver: Inhibit and UnInhibit with the right cookie, a let-go before the
  answer, and no screen saver at all.
- `tst_window`'s `screenStaysOnWhileAVideoPlays`: the real window holds the
  request while a film plays and lets go on pause, for the song after it,
  and when the window closes.
- Under Wine, `scripts/wine/check-wine.py` runs `tst_keep_awake.exe` with
  no test allowed to skip.
