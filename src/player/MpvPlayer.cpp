#include "MpvPlayer.h"

#include "player/MidiStream.h"
#include "player/PlaybackPolicy.h"

#include <mpv/client.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QSettings>
#include <QFileInfo>
#include <QMetaObject>
#include <QVariantMap>

#include <algorithm>
#include <clocale>
#include <cstring>
#include <utility>

namespace {

// Observed property ids (reply_userdata of mpv_observe_property).
enum PropertyId : quint64 {
    PropPause = 1,
    PropDuration,
    PropTimePos,
    PropVolume,
    PropMute,
    PropIdle,
    PropVideoParams,
    PropHwdecCurrent,
    PropEofReached,
};

// Command replies for loadfile carry this bit so they can be told apart;
// other commands and property writes use kOtherReply so failures get logged.
constexpr quint64 kLoadReplyTag = quint64(1) << 62;
constexpr quint64 kOtherReply = 1;

// mpv parses string arguments the same way in every version; seconds are
// passed as text in the C locale.
QString secondsArg(double seconds)
{
    return QString::number(seconds, 'f', 3);
}

// ---- QVariant <-> mpv_node ------------------------------------------------
// Nodes built here own their memory through `NodeBuilder`; nodes returned by
// mpv are freed with mpv_free_node_contents by the caller.

class NodeBuilder
{
public:
    explicit NodeBuilder(const QVariant &v) { build(&m_root, v); }
    ~NodeBuilder() { destroy(&m_root); }
    NodeBuilder(const NodeBuilder &) = delete;
    NodeBuilder &operator=(const NodeBuilder &) = delete;
    mpv_node *node() { return &m_root; }

private:
    static char *dupString(const QString &s)
    {
        const QByteArray utf8 = s.toUtf8();
        char *out = new char[utf8.size() + 1];
        std::copy(utf8.constData(), utf8.constData() + utf8.size() + 1, out);
        return out;
    }

    static void build(mpv_node *dst, const QVariant &v)
    {
        switch (v.typeId()) {
        case QMetaType::Bool:
            dst->format = MPV_FORMAT_FLAG;
            dst->u.flag = v.toBool() ? 1 : 0;
            return;
        case QMetaType::Int:
        case QMetaType::LongLong:
        case QMetaType::UInt:
        case QMetaType::ULongLong:
            dst->format = MPV_FORMAT_INT64;
            dst->u.int64 = v.toLongLong();
            return;
        case QMetaType::Double:
        case QMetaType::Float:
            dst->format = MPV_FORMAT_DOUBLE;
            dst->u.double_ = v.toDouble();
            return;
        case QMetaType::QVariantList:
        case QMetaType::QStringList: {
            const QVariantList list = v.toList();
            auto *arr = new mpv_node_list{};
            arr->num = int(list.size());
            arr->values = new mpv_node[list.size()];
            arr->keys = nullptr;
            for (int i = 0; i < list.size(); ++i)
                build(&arr->values[i], list[i]);
            dst->format = MPV_FORMAT_NODE_ARRAY;
            dst->u.list = arr;
            return;
        }
        case QMetaType::QVariantMap: {
            const QVariantMap map = v.toMap();
            auto *m = new mpv_node_list{};
            m->num = int(map.size());
            m->values = new mpv_node[map.size()];
            m->keys = new char *[map.size()];
            int i = 0;
            for (auto it = map.cbegin(); it != map.cend(); ++it, ++i) {
                m->keys[i] = dupString(it.key());
                build(&m->values[i], it.value());
            }
            dst->format = MPV_FORMAT_NODE_MAP;
            dst->u.list = m;
            return;
        }
        default:
            if (!v.isValid()) {
                dst->format = MPV_FORMAT_NONE;
                return;
            }
            dst->format = MPV_FORMAT_STRING;
            dst->u.string = dupString(v.toString());
            return;
        }
    }

    static void destroy(mpv_node *n)
    {
        switch (n->format) {
        case MPV_FORMAT_STRING:
            delete[] n->u.string;
            break;
        case MPV_FORMAT_NODE_ARRAY:
        case MPV_FORMAT_NODE_MAP: {
            mpv_node_list *l = n->u.list;
            for (int i = 0; i < l->num; ++i) {
                destroy(&l->values[i]);
                if (l->keys)
                    delete[] l->keys[i];
            }
            delete[] l->values;
            delete[] l->keys;
            delete l;
            break;
        }
        default:
            break;
        }
        n->format = MPV_FORMAT_NONE;
    }

    mpv_node m_root{};
};

QVariant nodeToVariant(const mpv_node *n)
{
    switch (n->format) {
    case MPV_FORMAT_STRING:
    case MPV_FORMAT_OSD_STRING:
        return QString::fromUtf8(n->u.string);
    case MPV_FORMAT_FLAG:
        return bool(n->u.flag);
    case MPV_FORMAT_INT64:
        return qlonglong(n->u.int64);
    case MPV_FORMAT_DOUBLE:
        return n->u.double_;
    case MPV_FORMAT_NODE_ARRAY: {
        QVariantList list;
        for (int i = 0; i < n->u.list->num; ++i)
            list.append(nodeToVariant(&n->u.list->values[i]));
        return list;
    }
    case MPV_FORMAT_NODE_MAP: {
        QVariantMap map;
        for (int i = 0; i < n->u.list->num; ++i)
            map.insert(QString::fromUtf8(n->u.list->keys[i]),
                       nodeToVariant(&n->u.list->values[i]));
        return map;
    }
    default:
        return {};
    }
}

MpvPlayer::EndReason toEndReason(mpv_end_file_reason r)
{
    switch (r) {
    case MPV_END_FILE_REASON_EOF: return MpvPlayer::EndReason::Eof;
    case MPV_END_FILE_REASON_STOP: return MpvPlayer::EndReason::Stop;
    case MPV_END_FILE_REASON_QUIT: return MpvPlayer::EndReason::Quit;
    case MPV_END_FILE_REASON_ERROR: return MpvPlayer::EndReason::Error;
    case MPV_END_FILE_REASON_REDIRECT: return MpvPlayer::EndReason::Redirect;
    }
    return MpvPlayer::EndReason::Stop;
}

void setOption(mpv_handle *mpv, const char *name, const char *value)
{
    const int err = mpv_set_option_string(mpv, name, value);
    if (err < 0)
        qWarning("mpv: could not set option %s=%s: %s", name, value, mpv_error_string(err));
}

// Sets the first of `names` this libmpv knows (options renamed across versions).
void setOptionAnyName(mpv_handle *mpv, const QStringList &names, const char *value)
{
    for (const QString &name : names) {
        if (mpv_set_option_string(mpv, name.toUtf8().constData(), value) >= 0)
            return;
    }
    qWarning("mpv: could not set option %s=%s", qPrintable(names.join(QLatin1Char('/'))), value);
}

QString appVersion()
{
    return QCoreApplication::applicationVersion();
}

} // namespace

MpvPlayer::MpvPlayer(Mode mode, QObject *parent)
    : QObject(parent)
    , m_mode(mode)
{
    // libmpv refuses to work with a non-C numeric locale, and Qt sets the
    // locale from the environment when the application object is created.
    std::setlocale(LC_NUMERIC, "C");

    m_mpv = mpv_create();
    if (!m_mpv)
        qFatal("mpv_create() failed");

    if (mode == Mode::Render) {
        setOption(m_mpv, "vo", "libmpv");
        // A hardware decoder that fails must cost as little as possible
        // (PlaybackPolicy.h): one decoder mode on macOS, and software after
        // its first failed frame rather than its third. Frames sent to the
        // failed decoder are decoded again in software, so none are lost.
        setOption(m_mpv, "hwdec", playback::hwdecOption().toUtf8().constData());
        setOptionAnyName(m_mpv, playback::softwareFallbackOptionNames(), "yes");
        // Otherwise mpv_render_context_render() waits for each frame's
        // display time, which would stall the GUI thread it runs on
        // (render.h, mpv_render_context_render).
        setOption(m_mpv, "video-timing-offset", "0");
    } else {
        setOption(m_mpv, "vo", "null");
        setOption(m_mpv, "ao", "null");
    }
    setOption(m_mpv, "idle", "yes");
    setOption(m_mpv, "keep-open", "no");
    setOption(m_mpv, "terminal", "no");
    setOption(m_mpv, "config", "no");
    setOption(m_mpv, "osc", "no");
    setOption(m_mpv, "input-default-bindings", "no");
    setOption(m_mpv, "input-vo-keyboard", "no");
    setOption(m_mpv, "ytdl", "no");
    setOption(m_mpv, "audio-client-name", "Video Player");

    mpv_observe_property(m_mpv, PropPause, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropDuration, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropTimePos, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropVolume, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, PropMute, "mute", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropIdle, "idle-active", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, PropVideoParams, "video-out-params", MPV_FORMAT_NODE);
    mpv_observe_property(m_mpv, PropEofReached, "eof-reached", MPV_FORMAT_FLAG);
    if (mode == Mode::Render)
        mpv_observe_property(m_mpv, PropHwdecCurrent, "hwdec-current", MPV_FORMAT_STRING);

    // VP_MPV_LOG=v (or debug, info, ...) shows more of mpv's log.
    const QByteArray logLevel = qgetenv("VP_MPV_LOG");
    mpv_request_log_messages(m_mpv, logLevel.isEmpty() ? "warn" : logLevel.constData());

    // Called from mpv's threads: hop to ours and drain the event queue there.
    mpv_set_wakeup_callback(m_mpv, [](void *ctx) {
        auto *self = static_cast<MpvPlayer *>(ctx);
        QMetaObject::invokeMethod(self, &MpvPlayer::onWakeup, Qt::QueuedConnection);
    }, this);

    const int err = mpv_initialize(m_mpv);
    if (err < 0)
        qFatal("mpv_initialize() failed: %s", mpv_error_string(err));

    // MIDI files play through the app's own synthesizer (MidiStream.h).
    if (!midi::registerProtocol(m_mpv))
        qWarning("mpv: could not register the MIDI stream; MIDI files won't play");

    if (mode == Mode::Render) {
        // Codecs whose hardware decoder already failed on this computer go
        // straight to software (PlaybackPolicy.h, hwdecmemory).
        if (char *codecs = mpv_get_property_string(m_mpv, "hwdec-codecs")) {
            m_defaultHwdecCodecs = QString::fromUtf8(codecs);
            mpv_free(codecs);
        }
        QSettings settings;
        m_hwdecFailedCodecs = playback::hwdecmemory::load(
            settings, appVersion(), QDateTime::currentDateTimeUtc());
        if (!m_hwdecFailedCodecs.isEmpty())
            applyHwdecCodecs();
    }
}

MpvPlayer::~MpvPlayer()
{
    mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
    // Any MpvVideoWidget must have freed its render context before this.
    mpv_terminate_destroy(m_mpv);
}

// --- generic access ---------------------------------------------------------

QVariant MpvPlayer::getMpvProperty(const QString &name) const
{
    mpv_node node{};
    if (mpv_get_property(m_mpv, name.toUtf8().constData(), MPV_FORMAT_NODE, &node) < 0)
        return {};
    QVariant v = nodeToVariant(&node);
    mpv_free_node_contents(&node);
    return v;
}

void MpvPlayer::setMpvProperty(const QString &name, const QVariant &value)
{
    NodeBuilder node(value);
    mpv_set_property_async(m_mpv, kOtherReply, name.toUtf8().constData(), MPV_FORMAT_NODE, node.node());
}

void MpvPlayer::mpvCommand(const QVariantList &args)
{
    NodeBuilder node(args);
    mpv_command_node_async(m_mpv, kOtherReply, node.node());
}

// --- playback control ------------------------------------------------------

QStringList MpvPlayer::hwdecFailedCodecs() const
{
    return m_hwdecFailedCodecs;
}

void MpvPlayer::applyHwdecCodecs()
{
    m_hwdecCodecsChanged = false;
    if (m_defaultHwdecCodecs.isEmpty())
        return;
    const QString list = playback::codecListWithout(m_defaultHwdecCodecs, m_hwdecFailedCodecs);
    // Synchronous, so it is in force before the next loadfile command.
    const int err = mpv_set_property_string(m_mpv, "hwdec-codecs", list.toUtf8().constData());
    if (err < 0)
        qWarning("mpv: could not set hwdec-codecs=%s: %s", qPrintable(list), mpv_error_string(err));
}

void MpvPlayer::onHwdecCurrent(const QString &hwdec)
{
    // One line per file (and per change, e.g. a fall back to software), so a
    // run's log says which decoder played it (tests/formats/measure_decoding.py).
    const QString decoder = playback::decoderDescription(hwdec);
    if (decoder != m_loggedHwdec) {
        m_loggedHwdec = decoder;
        emit logMessage(QStringLiteral("info"),
                        QStringLiteral("[player] video decoder: %1").arg(decoder));
    }
    if (!m_hwdecDetector.hwdecReported(hwdec))
        return;
    const QString codec = getMpvProperty(QStringLiteral("video-format")).toString();
    if (codec.isEmpty() || m_hwdecFailedCodecs.contains(codec))
        return;
    emit logMessage(QStringLiteral("warn"),
                    QStringLiteral("[player] hardware decoding of %1 failed on this computer; "
                                   "%1 is decoded in software from now on (for %2 days)")
                        .arg(codec)
                        .arg(playback::hwdecmemory::kRememberDays));
    m_hwdecFailedCodecs.append(codec);
    m_hwdecFailedCodecs.sort();
    QSettings settings;
    playback::hwdecmemory::remember(settings, codec, appVersion(), QDateTime::currentDateTimeUtc());
    // Applied before the next file: changing it now would restart the
    // decoder of the file that is already playing in software.
    m_hwdecCodecsChanged = true;
}

void MpvPlayer::load(const QString &path)
{
    if (m_hwdecCodecsChanged)
        applyHwdecCodecs();
    const quint64 token = m_nextLoadToken++;
    m_pendingLoads.insert(token, path);
    m_lastRequested = path;
    m_lastLoadToken = token;
    m_lastLoadEntry = -1;
    m_starting = true;
    // A MIDI file is notes, not sound: mpv gets the sound of those notes from
    // the app's synthesizer (MidiStream.h). Everything reported about it
    // still names `path`.
    const QString target = !path.contains(QLatin1String("://")) && midi::isMidiFileName(path)
        ? midi::streamUrl(path) : path;
    NodeBuilder node(QVariantList{QStringLiteral("loadfile"), target, QStringLiteral("replace")});
    const int err = mpv_command_node_async(m_mpv, token | kLoadReplyTag, node.node());
    if (err < 0) {
        m_pendingLoads.remove(token);
        // Report from the event loop, like every other result, so callers
        // that load the next file on failure do not recurse.
        QMetaObject::invokeMethod(this, [this, path, err, token] {
            if (token == m_lastLoadToken)
                m_starting = false;
            failLoad(path, err);
        }, Qt::QueuedConnection);
    }
}

QString MpvPlayer::describeLoadError(const QString &path, int mpvError)
{
    const QFileInfo info(path);
    if (!path.contains(QLatin1String("://"))) {
        if (!info.exists())
            return tr("the file is no longer there");
        if (info.isFile() && !info.isReadable())
            return tr("there is no permission to read the file");
        if (info.isFile() && info.size() == 0)
            return tr("the file is empty (0 bytes)");
    }
    // A local MIDI file that didn't play: either the instrument sounds are
    // missing from this installation, or the file itself is broken. (A MIDI
    // link that failed to load, a network error, keeps that reason.)
    // Other failures, like a sound device that can't be opened, keep theirs.
    if ((mpvError == MPV_ERROR_LOADING_FAILED || mpvError == MPV_ERROR_UNKNOWN_FORMAT)
        && !path.contains(QLatin1String("://")) && midi::isMidiFileName(path)) {
        if (midi::findSoundFont().isEmpty() || midi::soundFontUnusable()) {
            return tr("MIDI music needs the player's instrument sounds (%1), and they are "
                      "missing or damaged in this installation; installing the player again "
                      "brings them back")
                .arg(midi::soundFontFileName());
        }
        return tr("it is a MIDI file, but it is damaged or has no notes to play");
    }
    switch (mpvError) {
    case MPV_ERROR_UNKNOWN_FORMAT:
        return tr("it is not a video or audio file, or it is damaged or incomplete");
    case MPV_ERROR_LOADING_FAILED:
        return tr("it could not be opened; it may be damaged or incomplete");
    case MPV_ERROR_NOTHING_TO_PLAY:
        return tr("it has no picture or sound that this player can decode");
    case MPV_ERROR_AO_INIT_FAILED:
        return tr("the sound device could not be opened");
    case MPV_ERROR_VO_INIT_FAILED:
        return tr("the video output could not be started");
    default:
        return QString::fromUtf8(mpv_error_string(mpvError));
    }
}

void MpvPlayer::failLoad(const QString &path, int error)
{
    emit loadFailed(path, describeLoadError(path, error));
    emit endOfFile(EndReason::Error, path);
}

void MpvPlayer::stop()
{
    m_starting = false;   // nothing asked for starts now
    mpvCommand({QStringLiteral("stop")});
}

void MpvPlayer::play()
{
    setMpvProperty(QStringLiteral("pause"), false);
}

void MpvPlayer::pause()
{
    setMpvProperty(QStringLiteral("pause"), true);
}

void MpvPlayer::togglePause()
{
    mpvCommand({QStringLiteral("cycle"), QStringLiteral("pause")});
}

void MpvPlayer::seek(double seconds)
{
    mpvCommand({QStringLiteral("seek"), secondsArg(seconds), QStringLiteral("absolute")});
}

void MpvPlayer::seekRelative(double seconds, bool exact)
{
    mpvCommand({QStringLiteral("seek"), secondsArg(seconds),
                exact ? QStringLiteral("relative+exact") : QStringLiteral("relative")});
}

void MpvPlayer::setVolume(double volume)
{
    setMpvProperty(QStringLiteral("volume"), volume);
}

void MpvPlayer::setMuted(bool muted)
{
    setMpvProperty(QStringLiteral("mute"), muted);
}

void MpvPlayer::setHoldAtEnd(bool hold)
{
    if (hold == m_holdAtEnd)
        return;
    m_holdAtEnd = hold;
    // Only one file is ever in mpv's own playlist (load() replaces it), so
    // "yes" holds every file that ends. mpv reads it when the file ends, so
    // a change counts for the file that is playing.
    setMpvProperty(QStringLiteral("keep-open"), hold ? QStringLiteral("yes") : QStringLiteral("no"));
}

// --- events ----------------------------------------------------------------

void MpvPlayer::onWakeup()
{
    while (m_mpv) {
        const mpv_event *event = mpv_wait_event(m_mpv, 0);
        if (event->event_id == MPV_EVENT_NONE)
            break;
        handleEvent(*event);
    }
}

void MpvPlayer::handleEvent(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_PROPERTY_CHANGE:
        handlePropertyChange(event);
        break;

    case MPV_EVENT_SET_PROPERTY_REPLY:
        if (event.error < 0)
            emit logMessage(QStringLiteral("error"),
                            QStringLiteral("setting a property failed: %1")
                                .arg(QString::fromUtf8(mpv_error_string(event.error))));
        break;

    case MPV_EVENT_COMMAND_REPLY:
        if (!(event.reply_userdata & kLoadReplyTag)) {
            if (event.error < 0)
                emit logMessage(QStringLiteral("error"),
                                QStringLiteral("command failed: %1")
                                    .arg(QString::fromUtf8(mpv_error_string(event.error))));
        } else {
            const quint64 token = event.reply_userdata & ~kLoadReplyTag;
            const bool last = token == m_lastLoadToken;
            const QString path = m_pendingLoads.take(token);
            if (event.error < 0) {
                if (last)
                    m_starting = false;
                failLoad(path.isEmpty() ? m_lastRequested : path, event.error);
                break;
            }
            const auto *reply = static_cast<const mpv_event_command *>(event.data);
            const QVariantMap result = nodeToVariant(&reply->result).toMap();
            const QVariant id = result.value(QStringLiteral("playlist_entry_id"));
            if (id.isValid())
                m_entryPaths.insert(id.toLongLong(), path);
            // mpv starts a file only after its reply: the next start of
            // that entry (of any, without an id) is the file asked for last.
            if (last)
                m_lastLoadEntry = id.isValid() ? id.toLongLong() : 0;
        }
        break;

    case MPV_EVENT_START_FILE: {
        const auto *sf = static_cast<const mpv_event_start_file *>(event.data);
        if (m_lastLoadEntry == 0 || m_lastLoadEntry == sf->playlist_entry_id)
            m_starting = false;
        m_startedFile = m_entryPaths.value(sf->playlist_entry_id, m_lastRequested);
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        m_hwdecDetector.fileStarted();
        m_loggedHwdec.clear();
        m_fileCutShort = false;
        break;
    }

    case MPV_EVENT_FILE_LOADED:
        m_currentFile = m_startedFile;
        m_fileWasLoaded = true;
        // A file that has loaded plays from its start: it is neither idle
        // nor at its end. mpv says so too, but only once all its other
        // events are read (it sends property changes last), and on a busy
        // computer some time after this one. Until then the file would look
        // idle, or held at the end of the one before, and a file added in
        // that moment would take over instead of joining the list.
        m_atEnd = false;
        if (m_idle) {
            m_idle = false;
            emit idleChanged(false);
        }
        emit fileLoaded(m_currentFile);
        break;

    case MPV_EVENT_END_FILE: {
        const auto *ef = static_cast<const mpv_event_end_file *>(event.data);
        QString path = m_entryPaths.take(ef->playlist_entry_id);
        if (path.isEmpty())
            path = m_startedFile;
        EndReason reason = toEndReason(mpv_end_file_reason(ef->reason));
        // mpv flags a video whose audio device could not be opened as an
        // error when it ends, although the picture played to the end. That
        // is a device problem, not a file that can't be played. (For an
        // audio-only file it stays an error: nothing played.)
        if (reason == EndReason::Error && ef->error == MPV_ERROR_AO_INIT_FAILED
            && m_fileWasLoaded && m_fileHadVideo) {
            emit audioDeviceFailed();
            reason = EndReason::Eof;
        }
        // A file cut short (an interrupted download) plays up to the cut and
        // then ends like any other. mpv's demuxer says so in its log
        // ("partial file", "incomplete file?"); only if playback also
        // stopped short of the stated length is the user told, so a
        // warning about a file that played in full says nothing.
        const bool cutShort = reason == EndReason::Eof && m_fileWasLoaded && m_fileCutShort
                              && (m_duration <= 0.0 || m_position < m_duration - 0.5);
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        m_fileCutShort = false;
        if (cutShort)
            emit fileIncomplete(path);
        if (reason == EndReason::Error)
            emit loadFailed(path, describeLoadError(path, ef->error));
        emit endOfFile(reason, path);
        break;
    }

    case MPV_EVENT_LOG_MESSAGE: {
        const auto *msg = static_cast<const mpv_event_log_message *>(event.data);
        m_hwdecDetector.logLine(QString::fromUtf8(msg->prefix), QString::fromUtf8(msg->text));
        // FFmpeg's MP4 reader: "stream 0, offset 0x9543: partial file";
        // mpv's Matroska reader: "mkv metadata beyond end of file -
        // incomplete file?".
        if (std::strstr(msg->text, "partial file") || std::strstr(msg->text, "incomplete file"))
            m_fileCutShort = true;
        const QString text = QStringLiteral("[%1] %2")
                                 .arg(QString::fromUtf8(msg->prefix),
                                      QString::fromUtf8(msg->text).trimmed());
        emit logMessage(QString::fromUtf8(msg->level), text);
        break;
    }

    case MPV_EVENT_CLIENT_MESSAGE: {
        // "script-message" sent by any mpv client, e.g. a test over IPC.
        const auto *msg = static_cast<const mpv_event_client_message *>(event.data);
        QStringList args;
        for (int i = 0; i < msg->num_args; ++i)
            args.append(QString::fromUtf8(msg->args[i]));
        emit clientMessage(args);
        break;
    }

    case MPV_EVENT_SHUTDOWN:
        // Only happens if something sent "quit"; the core is unusable now.
        qWarning("mpv core shut down");
        break;

    default:
        break;
    }
}

void MpvPlayer::handlePropertyChange(const mpv_event &event)
{
    const auto *prop = static_cast<const mpv_event_property *>(event.data);
    const bool has = prop->format != MPV_FORMAT_NONE && prop->data;

    switch (event.reply_userdata) {
    case PropPause: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_paused) {
            m_paused = v;
            emit pausedChanged(v);
        }
        break;
    }
    case PropDuration: {
        const double v = has ? *static_cast<double *>(prop->data) : 0.0;
        if (v != m_duration) {
            m_duration = v;
            emit durationChanged(v);
        }
        break;
    }
    case PropTimePos: {
        const double v = has ? *static_cast<double *>(prop->data) : 0.0;
        if (v != m_position) {
            m_position = v;
            emit positionChanged(v);
        }
        break;
    }
    case PropVolume:
        if (has) {
            m_volume = *static_cast<double *>(prop->data);
            emit volumeChanged(m_volume);
        }
        break;
    case PropMute: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_muted) {
            m_muted = v;
            emit mutedChanged(v);
        }
        break;
    }
    case PropIdle: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_idle) {
            m_idle = v;
            emit idleChanged(v);
        }
        break;
    }
    case PropVideoParams: {
        QSize size;
        int sourceHeight = 0;
        if (has) {
            const QVariantMap p = nodeToVariant(static_cast<mpv_node *>(prop->data)).toMap();
            int w = p.value(QStringLiteral("dw")).toInt();
            int h = p.value(QStringLiteral("dh")).toInt();
            int storedW = p.value(QStringLiteral("w")).toInt();
            int storedH = p.value(QStringLiteral("h")).toInt();
            const int rotate = p.value(QStringLiteral("rotate")).toInt();
            if (((rotate % 180) + 180) % 180 == 90) {
                std::swap(w, h);
                std::swap(storedW, storedH);
            }
            if (w > 0 && h > 0) {
                size = QSize(w, h);
                sourceHeight = std::max(storedH, 0);
            }
        }
        m_videoSourceHeight = sourceHeight;   // before the signal, so it is current
        updateVideoSize(size);
        break;
    }
    case PropEofReached: {
        const bool v = has && *static_cast<int *>(prop->data);
        if (v != m_atEnd) {
            m_atEnd = v;
            if (v)
                emit reachedEnd();
        }
        break;
    }
    case PropHwdecCurrent:
        if (prop->format == MPV_FORMAT_STRING && prop->data)
            onHwdecCurrent(QString::fromUtf8(*static_cast<char **>(prop->data)));
        break;
    default:
        break;
    }
}

void MpvPlayer::updateVideoSize(const QSize &size)
{
    if (size.isValid())
        m_fileHadVideo = true;
    if (size == m_videoSize)
        return;
    m_videoSize = size;
    emit videoSizeChanged(size);
}
