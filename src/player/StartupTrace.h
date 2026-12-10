#pragma once

#include <QLoggingCategory>

/// How long the app takes to open, step by step (docs/startup-time.md):
/// one line per step, off unless asked for: on the "vp.startup" log with
/// QT_LOGGING_RULES="vp.startup.info=true", and into the file that
/// VP_STARTUP_LOG names (on Windows a windowed app's log goes nowhere one
/// can read). Each line gives the milliseconds since main() began and the
/// wall clock (ms since 1970), so a script that starts the app can add the
/// time before main() too (scripts/timing/open-times.py).
///
///   vp.startup: 123.4 ms (1796000000123): window shown
Q_DECLARE_LOGGING_CATEGORY(lcStartup)

namespace startuptrace {

/// Starts the clock, and opens VP_STARTUP_LOG: first thing in main().
void begin();

/// One line for `step`, if the log is on.
void mark(const char *step);
void mark(const char *step, const QString &detail);

/// The next picture drawn is a new file's first (mpv's playback restart):
/// pictureDrawn() then marks "picture on screen", once.
void awaitPicture();
void pictureDrawn();

} // namespace startuptrace
