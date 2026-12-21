#pragma once

#include <QString>

struct mpv_handle;

/// mpv's log in a file, as mpv's own "log-file" option writes it, for tests
/// and checks (--mpv-option log-file=<path>), but written by the app.
///
/// mpv's own log file can stop the app for good with the libmpv of Ubuntu
/// 24.04 (0.37, the one Linux CI builds with): a thread that logs a line
/// while the file's 100-line queue is full lets go of the queue, then waits
/// to be told that the writer has taken lines from it, without looking
/// again. If the writer empties the queue in between, both wait for each
/// other forever (mpv's common/msg.c, write_msg_to_buffers(); mended in mpv
/// 0.42 by commit 4e4126745). The app's window thread logs ~500 lines in
/// one go as it makes mpv's picture (mpv_render_context_create()), and once
/// on CI it stopped there for good, with the files given to it never
/// opened (tst_odd_names, 20 December 2026). The app itself never asks for
/// mpv's log file; only tests and checks do.
///
/// So the app reads mpv's log as a client of its own, a weak one (it keeps
/// nothing of mpv's open), and writes it on a thread of its own, line by
/// line, in mpv's form ("[  12.345][d][cplayer] text"; the time is seconds
/// since the writing began). mpv hands a client its lines through a queue
/// of 10000 that drops the oldest when full rather than wait, so no thread
/// of mpv's or the app's ever waits on the file.
namespace mpvlogfile {

/// Starts writing the log of the mpv core `mpv` to `path`, replacing what
/// the file held: true if it started. The writing ends, and the file
/// closes, when the core does; at a quick exit (EngineClose.h) with the core
/// still closing, every line written so far is in the file.
bool start(mpv_handle *mpv, const QString &path);

} // namespace mpvlogfile
