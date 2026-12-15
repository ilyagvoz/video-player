#include "BarProbe.h"

#include "player/EndPlace.h"
#include "player/EngineClose.h"
#include "player/LocalStreams.h"
#include "player/PlaybackPolicy.h"

#include <mpv/client.h>

#include <QMetaObject>

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstring>
#include <memory>

namespace {

// mpv's replies to this object's commands: the kind of command in the top
// bits, the look's serial number below (BarProbe::m_serial).
constexpr quint64 kSeekReply = quint64(1) << 60;
constexpr quint64 kShotReply = quint64(2) << 60;
constexpr quint64 kKindMask = quint64(0xf) << 60;

// Where the frames are taken, in percent of the file: kFirstRound +
// kSecondRound places evenly between 5 % and 95 % (the opening and the
// credits say little about the film's picture). The first round takes
// every fourth, spread over all of it; the second the rest, a quarter at a
// time, so the places looked at early lie across the whole file too.
// Within the first round, each next place is the one farthest from those
// before it (the middle, the two ends, ...): so a first round cut short (a
// slow or busy computer) has its few frames from across the file as well,
// not from its opening third.
QVector<double> places()
{
    constexpr int n = BarProbe::kFirstRound + BarProbe::kSecondRound;
    static_assert(n % 4 == 0 && BarProbe::kFirstRound * 4 == n, "a first round of every fourth place");
    const auto at = [](int k) { return 5.0 + 90.0 * (k + 0.5) / n; };
    QVector<double> first;
    for (int k = 2; k < n; k += 4)
        first.append(at(k));
    QVector<double> order;
    order.append(first.takeAt(first.size() / 2));
    while (!first.isEmpty()) {
        int farthest = 0;
        double farthestGap = -1;
        for (int i = 0; i < first.size(); ++i) {
            double gap = 100;
            for (const double taken : order)
                gap = std::min(gap, std::abs(first[i] - taken));
            if (gap > farthestGap + 1e-9) {
                farthest = i;
                farthestGap = gap;
            }
        }
        order.append(first.takeAt(farthest));
    }
    for (const int phase : {0, 1, 3}) {
        for (int k = phase; k < n; k += 4)
            order.append(at(k));
    }
    return order;
}

void setOption(mpv_handle *mpv, const char *name, const char *value)
{
    const int err = mpv_set_option_string(mpv, name, value);
    if (err < 0)
        qWarning("Fit: bars: could not set mpv's %s=%s: %s", name, value, mpv_error_string(err));
}

const mpv_node *mapValue(const mpv_node &map, const char *key)
{
    if (map.format != MPV_FORMAT_NODE_MAP || !map.u.list)
        return nullptr;
    for (int i = 0; i < map.u.list->num; ++i) {
        if (std::strcmp(map.u.list->keys[i], key) == 0)
            return &map.u.list->values[i];
    }
    return nullptr;
}

qint64 intValue(const mpv_node &map, const char *key)
{
    const mpv_node *v = mapValue(map, key);
    return v && v->format == MPV_FORMAT_INT64 ? v->u.int64 : -1;
}

} // namespace

BarProbe::BarProbe(QObject *parent)
    : QObject(parent)
{
    m_firstRoundTimer.setSingleShot(true);
    m_firstRoundTimer.setInterval(kFirstRoundMs);
    connect(&m_firstRoundTimer, &QTimer::timeout, this, [this] {
        if (m_decided)
            return;
        // Slow to decode (4K on a slow computer): decide with what there
        // is; the frame on its way, and the rest, are the second round's.
        // But too few frames can only end in no trim: if frames do come,
        // wait on for enough, a while.
        if (!m_waitingOn && !m_wrongSize && !m_scans.isEmpty() && !enoughToBeSure()) {
            m_waitingOn = true;
            qInfo("Fit: bars: %d frames in %d ms, too few to be sure: looking on, %d ms at most",
                  int(m_scans.size()), kFirstRoundMs, kFirstRoundLongestMs);
            m_firstRoundTimer.start(kFirstRoundLongestMs - kFirstRoundMs);
            return;
        }
        qInfo("Fit: bars: %d frames in %d ms", int(m_scans.size()), m_waitingOn ? kFirstRoundLongestMs : kFirstRoundMs);
        decideFirst();
    });
    m_stepTimer.setSingleShot(true);
    m_stepTimer.setInterval(kStepTimeoutMs);
    connect(&m_stepTimer, &QTimer::timeout, this, [this] { finish("a frame took too long"); });
    m_pauseTimer.setSingleShot(true);
    m_pauseTimer.setInterval(kSecondRoundPauseMs);
    connect(&m_pauseTimer, &QTimer::timeout, this, &BarProbe::next);
}

BarProbe::~BarProbe()
{
    close();
}

void BarProbe::start(const QString &path, const QSize &frameSize, const QString &videoFilters)
{
    close();
    ++m_serial;
    m_frameSize = frameSize;
    m_places = places();
    m_nextPlace = 0;
    m_scans.clear();
    m_decision = blackbars::Decision();
    m_decided = false;
    m_waitingOn = false;
    m_noBarCanBe = false;
    m_wrongSize = false;
    m_step = Step::Opening;
    m_clock.start();

    // libmpv works only with C's own number format (MpvPlayer sets it too).
    std::setlocale(LC_NUMERIC, "C");
    m_mpv = mpv_create();
    if (!m_mpv) {
        failToStart();
        return;
    }
    // Decode only: no picture shown, no sound, no subtitles; one picture at
    // a time, paused, from the keyframe nearest each place; no cache read
    // ahead (a file on a network drive is read only where looked at).
    setOption(m_mpv, "vo", "null");
    setOption(m_mpv, "ao", "null");
    setOption(m_mpv, "aid", "no");
    setOption(m_mpv, "sid", "no");
    setOption(m_mpv, "audio-display", "no");   // a song's cover is no film
    setOption(m_mpv, "pause", "yes");
    setOption(m_mpv, "hr-seek", "no");
    setOption(m_mpv, "hwdec", "no");
    setOption(m_mpv, "cache", "no");
    setOption(m_mpv, "keep-open", "always");   // a seek near the end keeps the file open
    setOption(m_mpv, "idle", "yes");
    setOption(m_mpv, "config", "no");
    setOption(m_mpv, "terminal", "no");
    setOption(m_mpv, "osc", "no");
    setOption(m_mpv, "ytdl", "no");
    setOption(m_mpv, "load-scripts", "no");
    for (const QString &name : playback::builtinScriptOffOptions())
        mpv_set_option_string(m_mpv, name.toUtf8().constData(), "no");   // as MpvPlayer
    setOption(m_mpv, "input-default-bindings", "no");
    // The frames as stored: all of each (video-crop over the whole frame
    // takes the place of a crop in the file), not turned, square pixels.
    setOption(m_mpv, "video-crop", "+0+0");
    setOption(m_mpv, "video-rotate", "no");
    setOption(m_mpv, "video-aspect-override", "no");
    // Newer mpv (0.41, as on Windows and macOS) scales a screenshot to the
    // pixels' shape whatever video-aspect-override says: a 16:9 DVD's
    // 720x480 frames came as 853x480, so the look trimmed nothing for any
    // video with pixels not square. The last filter says each frame's
    // pixels are square, so the picture taken is the frame as stored, at
    // any size the frames have (mpv 0.37 took it so already).
    QByteArray filters = videoFilters.toUtf8();
    if (!filters.isEmpty())
        filters += ',';
    filters += "lavfi-setsar=sar=1";
    setOption(m_mpv, "vf", filters.constData());

    mpv_set_wakeup_callback(m_mpv, [](void *ctx) {
        auto *self = static_cast<BarProbe *>(ctx);
        QMetaObject::invokeMethod(self, &BarProbe::drain, Qt::QueuedConnection);
    }, this);
    if (mpv_initialize(m_mpv) < 0) {
        mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
        failToStart();
        return;
    }
    const QByteArray file = path.toUtf8();
    const char *load[] = {"loadfile", file.constData(), nullptr};
    mpv_command_async(m_mpv, 0, load);
    m_firstRoundTimer.start(kFirstRoundMs);
    m_stepTimer.start();
}

void BarProbe::failToStart()
{
    qWarning("Fit: bars: could not start mpv");
    // decided() from the event loop, as always: never inside start().
    const quint64 serial = m_serial;
    QMetaObject::invokeMethod(this, [this, serial] {
        if (serial == m_serial && !m_decided)
            decideFirst();
    }, Qt::QueuedConnection);
}

void BarProbe::stop()
{
    close();
    ++m_serial;   // a decision on its way from failToStart() doesn't come
}

void BarProbe::close()
{
    m_firstRoundTimer.stop();
    m_stepTimer.stop();
    m_pauseTimer.stop();
    if (!m_mpv)
        return;
    mpv_handle *mpv = m_mpv;
    m_mpv = nullptr;
    mpv_set_wakeup_callback(mpv, nullptr, nullptr);
    // On a thread of its own, as the player's own core: a read from a drive
    // that stopped answering must not hold the window (EngineClose.h).
    engineclose::close(mpv, nullptr);
}

void BarProbe::drain()
{
    while (m_mpv) {
        const mpv_event *event = mpv_wait_event(m_mpv, 0);
        if (event->event_id == MPV_EVENT_NONE)
            break;
        handle(*event);
    }
}

void BarProbe::handle(const mpv_event &event)
{
    switch (event.event_id) {
    case MPV_EVENT_FILE_LOADED:
        m_step = Step::FirstFrame;
        break;
    case MPV_EVENT_PLAYBACK_RESTART:
        // The file's first picture (paused at its start), then each seek's.
        if (m_step == Step::FirstFrame)
            next();
        else if (m_step == Step::Seeking)
            shoot();
        break;
    case MPV_EVENT_END_FILE: {
        const auto *end = static_cast<const mpv_event_end_file *>(event.data);
        if (end && end->reason == MPV_END_FILE_REASON_ERROR)
            finish("mpv could not open the file");
        break;
    }
    case MPV_EVENT_COMMAND_REPLY: {
        const quint64 kind = event.reply_userdata & kKindMask;
        if ((event.reply_userdata & ~kKindMask) != m_serial)
            break;
        if (kind == kSeekReply && event.error < 0 && m_step == Step::Seeking) {
            next();   // no such place (a file without a length): the next one
        } else if (kind == kShotReply && m_step == Step::Shooting) {
            scanReply(event);
            if (!m_mpv)
                break;
            if (m_decided) {
                m_step = Step::Pausing;
                m_pauseTimer.start();
            } else {
                next();
            }
        }
        break;
    }
    case MPV_EVENT_SHUTDOWN:
        finish("mpv ended");
        break;
    default:
        break;
    }
}

void BarProbe::next()
{
    if (!m_mpv)
        return;
    if (!m_decided && m_nextPlace >= kFirstRound)
        decideFirst();
    if (!m_mpv)
        return;
    if (m_nextPlace >= m_places.size()) {
        finish("all frames looked at");
        return;
    }
    const QByteArray place = QByteArray::number(m_places[m_nextPlace++], 'f', 3);
    const char *seek[] = {"seek", place.constData(), "absolute-percent+keyframes", nullptr};
    m_step = Step::Seeking;
    m_stepTimer.start();
    if (mpv_command_async(m_mpv, kSeekReply | m_serial, seek) < 0)
        finish("mpv refused a seek");
}

void BarProbe::shoot()
{
    // The picture shown (decoded, before any rendering) as 8-bit B, G, R.
    const char *shot[] = {"screenshot-raw", "video", nullptr};
    m_step = Step::Shooting;
    m_stepTimer.start();
    if (mpv_command_async(m_mpv, kShotReply | m_serial, shot) < 0)
        finish("mpv refused a screenshot");
}

void BarProbe::scanReply(const mpv_event &event)
{
    const auto *reply = static_cast<const mpv_event_command *>(event.data);
    if (event.error < 0 || !reply) {
        qInfo("Fit: bars: no picture at a place: %s", mpv_error_string(event.error));
        return;
    }
    const mpv_node &result = reply->result;
    const mpv_node *format = mapValue(result, "format");
    const mpv_node *data = mapValue(result, "data");
    const qint64 w = intValue(result, "w");
    const qint64 h = intValue(result, "h");
    const qint64 stride = intValue(result, "stride");
    if (!format || format->format != MPV_FORMAT_STRING || std::strcmp(format->u.string, "bgr0") != 0 || !data
        || data->format != MPV_FORMAT_BYTE_ARRAY || w <= 0 || h <= 0 || stride < w * 4
        || qint64(data->u.ba->size) < stride * h) {
        qInfo("Fit: bars: a picture in a form not known");
        return;
    }
    if (QSize(int(w), int(h)) != m_frameSize) {
        // Frames of another size than the player's (a filter of the
        // player's own this core lacks?): what is found would be in other
        // pixels. Trim nothing.
        qInfo("Fit: bars: frames are %lldx%lld, the player's %dx%d: no trim", w, h, m_frameSize.width(),
              m_frameSize.height());
        m_wrongSize = true;
        if (!m_decided) {
            decideFirst();
        } else {
            // The file's frames change size (a TV recording, a joined
            // file): a trim found in the others' pixels is wrong here.
            // Take it off.
            if (m_decision.trims()) {
                m_decision.bars = m_decision.trim = QMargins();
                m_decision.why = QStringLiteral("frames of another size later in the file");
                qInfo("Fit: bars: after %d frames, no trim (frames of another size later in the file)",
                      int(m_scans.size()));
                emit revised(m_decision);
                if (!m_mpv)
                    return;
            }
            finish("frames of another size");
        }
        return;
    }
    m_scans.append(blackbars::scanBgr0(static_cast<const uchar *>(data->u.ba->data), int(w), int(h), int(stride)));
    if (!m_decided) {
        // A frame with picture at all its edges (most films): no bar can
        // be, so the answer is no trim now; more frames can't change it.
        if (!blackbars::barsStillPossible(m_scans)) {
            m_noBarCanBe = true;
            decideFirst();
        } else if (m_waitingOn && enoughToBeSure()) {
            decideFirst();
        }
        return;
    }
    // Second round: a smaller trim as soon as a frame shows picture inside one.
    const blackbars::Decision later = blackbars::atMost(blackbars::decide(m_scans), m_decision);
    if (later.trim != m_decision.trim) {
        m_decision = later;
        qInfo("Fit: bars: after %d frames, trim %d,%d,%d,%d (%s)", int(m_scans.size()), later.trim.left(),
              later.trim.top(), later.trim.right(), later.trim.bottom(), qPrintable(later.why));
        emit revised(m_decision);
        if (!m_mpv)
            return;
        if (!m_decision.trims())
            finish("nothing left to trim");
    }
}

void BarProbe::decideFirst()
{
    if (m_decided)
        return;
    m_decided = true;
    m_firstRoundTimer.stop();
    m_decision = blackbars::decide(m_wrongSize ? QVector<blackbars::FrameScan>() : m_scans);
    if (m_wrongSize)
        m_decision.why = QStringLiteral("frames of another size than the player's");
    else if (m_noBarCanBe && !m_decision.trims())
        m_decision.why = QStringLiteral("no bar can be: each edge shows picture in a frame");
    qInfo("Fit: bars: %d frames in %lld ms: trim %d,%d,%d,%d (%s)", int(m_scans.size()),
          static_cast<long long>(m_clock.elapsed()), m_decision.trim.left(), m_decision.trim.top(),
          m_decision.trim.right(), m_decision.trim.bottom(), qPrintable(m_decision.why));
    // Whoever hears it may stop this object, or start another look.
    const quint64 serial = m_serial;
    emit decided(m_decision);
    if (serial != m_serial || !m_mpv)
        return;
    // Nothing to trim: nothing for more frames to make smaller.
    if (!m_decision.trims() || m_wrongSize)
        finish(m_wrongSize ? "frames of another size" : "no trim");
}

bool BarProbe::enoughToBeSure() const
{
    return blackbars::decide(m_scans).informative >= std::max(blackbars::kMinInformative, blackbars::kMinPictures);
}

void BarProbe::finish(const char *why)
{
    if (!m_mpv && m_decided)
        return;
    const quint64 serial = m_serial;
    if (!m_decided) {
        qInfo("Fit: bars: the look ended early (%s)", why);
        decideFirst();   // with the frames there are
        if (serial != m_serial)
            return;
    }
    if (!m_mpv)
        return;
    close();
    qInfo("Fit: bars: done after %d frames, %lld ms (%s)", int(m_scans.size()),
          static_cast<long long>(m_clock.elapsed()), why);
    emit finished();
}
