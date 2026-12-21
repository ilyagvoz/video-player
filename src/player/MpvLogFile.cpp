#include "player/MpvLogFile.h"

#include <QDir>
#include <QFile>

#include <mpv/client.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <thread>

namespace mpvlogfile {

namespace {

// Until the core ends: then mpv's last client lets it go. The thread owns
// the client and the file, so nothing of it outlives the app's objects;
// it may outlive main() at a quick exit, and is ended with the process.
void writeUntilShutdown(mpv_handle *client, std::FILE *file)
{
    const auto began = std::chrono::steady_clock::now();
    for (;;) {
        const mpv_event *event = mpv_wait_event(client, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (event->event_id != MPV_EVENT_LOG_MESSAGE)
            continue;
        const auto *msg = static_cast<const mpv_event_log_message *>(event->data);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        const char *text = msg->text ? msg->text : "";
        const size_t length = std::strlen(text);
        // mpv's own form: its level's first letter (d, v, i, w, e, f, t),
        // the module, the text with its own line end.
        std::fprintf(file, "[%8.3f][%c][%s] %s%s", seconds, msg->level && msg->level[0] ? msg->level[0] : '?',
                     msg->prefix ? msg->prefix : "", text, length && text[length - 1] == '\n' ? "" : "\n");
        std::fflush(file);   // read while the app runs, and kept at a quick exit
    }
    mpv_destroy(client);
    std::fclose(file);
}

} // namespace

bool start(mpv_handle *mpv, const QString &path)
{
    if (!mpv || path.isEmpty())
        return false;
#ifdef Q_OS_WIN
    std::FILE *file = _wfopen(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), L"wb");
#else
    std::FILE *file = std::fopen(QFile::encodeName(path).constData(), "wb");
#endif
    if (!file) {
        qWarning("mpv's log: can't write %s", qPrintable(QDir::toNativeSeparators(path)));
        return false;
    }
    mpv_handle *client = mpv_create_weak_client(mpv, "vp_log_file");
    if (!client) {
        std::fclose(file);
        return false;
    }
    // What mpv's own log file opens with: which mpv and FFmpeg.
    char *version = mpv_get_property_string(mpv, "mpv-version");
    char *ffmpeg = mpv_get_property_string(mpv, "ffmpeg-version");
    std::fprintf(file, "[%8.3f][v][vp_log_file] %s, FFmpeg %s; this log is written by the app (MpvLogFile.h)\n", 0.0,
                 version ? version : "mpv", ffmpeg ? ffmpeg : "unknown");
    mpv_free(version);
    mpv_free(ffmpeg);
    // Only its log and mpv's end: nothing else queues up for it.
    for (int id = MPV_EVENT_NONE + 1; id <= MPV_EVENT_HOOK; ++id) {
        if (id != MPV_EVENT_SHUTDOWN && id != MPV_EVENT_LOG_MESSAGE)
            mpv_request_event(client, mpv_event_id(id), 0);
    }
    // mpv's log file has every line up to "debug" (mpv's msg.c).
    mpv_request_log_messages(client, "debug");
    try {
        std::thread(writeUntilShutdown, client, file).detach();
    } catch (const std::system_error &) {
        mpv_destroy(client);
        std::fclose(file);
        return false;
    }
    return true;
}

} // namespace mpvlogfile
