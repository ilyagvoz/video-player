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

/// Writes the lines still waiting for their turn at the log (Windows: see
/// StartupTrace.cpp), waiting up to 5 s for it, then without it. Runs at
/// exit on its own; main() also calls it before an exit that skips that.
void end();

/// The next picture drawn is a new file's first (mpv's playback restart):
/// pictureDrawn() then marks "picture on screen", once.
void awaitPicture();
void pictureDrawn();

/// Windows: the extended-length form ("\\?\C:\...", "\\?\UNC\server\share\...")
/// of `fullPath`, a full path as GetFullPathNameW gives it; a path already in
/// that form, or a device path ("\\.\..."), comes back as it is. begin()
/// opens the log by this form, as QFile did, so a log path longer than 260
/// characters opens too (the app declares no long-path awareness). Plain
/// text, so tests check it on every system.
QString extendedLengthPath(const QString &fullPath);

#ifdef Q_OS_WIN
/// The path begin() hands CreateFileW for `path` (VP_STARTUP_LOG): made full
/// by GetFullPathNameW, then in its extended-length form.
QString windowsOpenPath(const QString &path);

/// The name of the mutex that lets one copy at a time write to the log at
/// `path` (VP_STARTUP_LOG): the same for every way of writing that path.
QString writeTurnName(const QString &path);
#endif

} // namespace startuptrace
