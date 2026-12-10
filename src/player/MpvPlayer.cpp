#include "MpvPlayer.h"

#include <mpv/client.h>

#include <QDebug>
#include <QMetaObject>
#include <QVariantMap>

#include <algorithm>
#include <clocale>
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
};

// Command replies for loadfile carry this bit so they can be told apart;
// other commands and property writes use kOtherReply so failures get logged.
constexpr quint64 kLoadReplyTag = quint64(1) << 62;
constexpr quint64 kOtherReply = 1;
// Property reads when a file starts (handleStartReply()).
constexpr quint64 kStartTracksReply = 2;
constexpr quint64 kStartVideoReply = 3;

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
        setOption(m_mpv, "hwdec", "auto-safe");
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

void MpvPlayer::load(const QString &path)
{
    const quint64 token = m_nextLoadToken++;
    m_pendingLoads.insert(token, path);
    m_lastRequested = path;
    NodeBuilder node(QVariantList{QStringLiteral("loadfile"), path, QStringLiteral("replace")});
    const int err = mpv_command_node_async(m_mpv, token | kLoadReplyTag, node.node());
    if (err < 0) {
        m_pendingLoads.remove(token);
        // Report from the event loop, like every other result, so callers
        // that load the next file on failure do not recurse.
        QMetaObject::invokeMethod(this, [this, path, err] { failLoad(path, err); },
                                  Qt::QueuedConnection);
    }
}

void MpvPlayer::failLoad(const QString &path, int error)
{
    emit loadFailed(path, QString::fromUtf8(mpv_error_string(error)));
    emit endOfFile(EndReason::Error, path);
}

void MpvPlayer::stop()
{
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
            const QString path = m_pendingLoads.take(event.reply_userdata & ~kLoadReplyTag);
            if (event.error < 0) {
                failLoad(path.isEmpty() ? m_lastRequested : path, event.error);
                break;
            }
            const auto *reply = static_cast<const mpv_event_command *>(event.data);
            const QVariantMap result = nodeToVariant(&reply->result).toMap();
            const QVariant id = result.value(QStringLiteral("playlist_entry_id"));
            if (id.isValid())
                m_entryPaths.insert(id.toLongLong(), path);
        }
        break;

    case MPV_EVENT_START_FILE: {
        const auto *sf = static_cast<const mpv_event_start_file *>(event.data);
        m_startedFile = m_entryPaths.value(sf->playlist_entry_id, m_lastRequested);
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        m_startAsked = false;
        m_coverArt = false;
        m_videoStarted = false;
        break;
    }

    case MPV_EVENT_FILE_LOADED:
        m_currentFile = m_startedFile;
        m_fileWasLoaded = true;
        emit fileLoaded(m_currentFile);
        break;

    case MPV_EVENT_PLAYBACK_RESTART:
        // The first one after loading: the file's first frame is up (later
        // ones follow seeks). mpv keeps the last file's video size until
        // then and reports it only if it changes, so ask for it, and
        // whether the picture is a video at all.
        if (m_fileWasLoaded && !m_startAsked) {
            m_startAsked = true;
            mpv_get_property_async(m_mpv, kStartTracksReply, "track-list", MPV_FORMAT_NODE);
            mpv_get_property_async(m_mpv, kStartVideoReply, "video-out-params", MPV_FORMAT_NODE);
        }
        break;

    case MPV_EVENT_GET_PROPERTY_REPLY:
        handleStartReply(event);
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
        m_fileWasLoaded = false;
        m_fileHadVideo = false;
        m_videoStarted = false;
        if (reason == EndReason::Error)
            emit loadFailed(path, QString::fromUtf8(mpv_error_string(ef->error)));
        emit endOfFile(reason, path);
        break;
    }

    case MPV_EVENT_LOG_MESSAGE: {
        const auto *msg = static_cast<const mpv_event_log_message *>(event.data);
        const QString text = QStringLiteral("[%1] %2")
                                 .arg(QString::fromUtf8(msg->prefix),
                                      QString::fromUtf8(msg->text).trimmed());
        emit logMessage(QString::fromUtf8(msg->level), text);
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
    case PropVideoParams:
        updateVideoParams(has ? nodeToVariant(static_cast<mpv_node *>(prop->data)).toMap() : QVariantMap());
        break;
    default:
        break;
    }
}

void MpvPlayer::handleStartReply(const mpv_event &event)
{
    const auto *prop = static_cast<const mpv_event_property *>(event.data);
    if (!m_startAsked || !m_fileWasLoaded)
        return;   // for a file that is gone
    if (event.error < 0 || prop->format != MPV_FORMAT_NODE)
        return;   // no video (audio only)
    const QVariant value = nodeToVariant(static_cast<mpv_node *>(prop->data));
    if (event.reply_userdata == kStartTracksReply) {
        for (const QVariant &v : value.toList()) {
            const QVariantMap track = v.toMap();
            if (track.value(QStringLiteral("type")).toString() == QLatin1String("video")
                && track.value(QStringLiteral("selected")).toBool())
                m_coverArt = track.value(QStringLiteral("albumart")).toBool();
        }
    } else if (event.reply_userdata == kStartVideoReply) {
        updateVideoParams(value.toMap());
        if (m_videoSize.isValid() && !m_coverArt) {
            m_videoStarted = true;
            emit videoStarted(m_videoSize);
        }
    }
}

/// `p`: mpv's video-out-params; empty without video.
void MpvPlayer::updateVideoParams(const QVariantMap &p)
{
    QSize size;
    int sourceHeight = 0;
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
    m_videoSourceHeight = sourceHeight;   // before the signal, so it is current
    updateVideoSize(size);
}

void MpvPlayer::updateVideoSize(const QSize &size)
{
    if (size.isValid())
        m_fileHadVideo = true;
    if (size == m_videoSize)
        return;
    m_videoSize = size;
    emit videoSizeChanged(size);
    if (m_videoStarted && size.isValid())
        emit videoStarted(size);   // it changed while playing
}
