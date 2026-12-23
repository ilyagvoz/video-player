#include "player/EndPlace.h"

#include <mpv/client.h>

#include <chrono>
#include <utility>

namespace endplace {

namespace {

// The replies mpv gives this client's watch of its time, its speed, its
// sound (there from the first piece decoded on, until the file goes) and the
// pictures a second that the file states.
constexpr uint64_t kTime = 1;
constexpr uint64_t kSpeed = 2;
constexpr uint64_t kSound = 3;
constexpr uint64_t kRate = 4;
// Its replies to a question of how far it has read, and of the file's size:
// the file's playlist entry in the bits above these.
constexpr uint64_t kReadTo = 1;
constexpr uint64_t kSize = 2;
constexpr int kKindBits = 2;
constexpr uint64_t kKindMask = (1u << kKindBits) - 1;
// Asked with a new time, this long after the last ask at the soonest.
constexpr std::chrono::milliseconds kAskEvery{250};

// Its answers to ask(), the last asked last.
constexpr uint64_t kRead = uint64_t(1) << 62;
constexpr uint64_t kReadTime = kRead | 1;
constexpr uint64_t kReadAtEnd = kRead | 2;
constexpr uint64_t kReadPictureRate = kRead | 3;
constexpr uint64_t kReadCover = kRead | 4;
constexpr uint64_t kReadImage = kRead | 5;
constexpr uint64_t kReadSoundTime = kRead | 6;

// Times kept of files whose end the player hasn't read yet (it takes each
// as mpv says the file ended): enough for a few that end unread.
constexpr std::size_t kKept = 16;

} // namespace

Watch::Watch(mpv_handle *mpv)
    : m_client(mpv_create_client(mpv, "end-place"))
{
    if (!m_client)
        return;
    // Only a file's start (which file the time is of), the time, the answers
    // asked for with it, a seek, and the end wake this thread.
    for (int id = 1; id < 64; ++id) {
        if (id != MPV_EVENT_START_FILE && id != MPV_EVENT_PROPERTY_CHANGE
            && id != MPV_EVENT_GET_PROPERTY_REPLY && id != MPV_EVENT_SEEK && id != MPV_EVENT_SHUTDOWN)
            mpv_request_event(m_client, mpv_event_id(id), 0);
    }
    m_ok = mpv_observe_property(m_client, kTime, "time-pos", MPV_FORMAT_DOUBLE) >= 0;
    mpv_observe_property(m_client, kSpeed, "speed", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_client, kSound, "audio-params/samplerate", MPV_FORMAT_INT64);
    // (Not "container-fps", which says no rate below one in ten seconds.)
    mpv_observe_property(m_client, kRate, "current-tracks/video/demux-fps", MPV_FORMAT_DOUBLE);
    if (m_ok)
        m_thread = std::thread([this] { run(); });
}

Watch::~Watch()
{
    if (!m_client)
        return;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    mpv_wakeup(m_client);
    if (m_thread.joinable())
        m_thread.join();
    mpv_destroy(m_client);
}

std::optional<Place> Watch::take(int64_t entryId)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_places.find(entryId);
    if (it == m_places.end())
        return std::nullopt;
    const Place place = it->second;
    m_places.erase(it);
    return place;
}

std::optional<Place> Watch::last(int64_t entryId)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_places.find(entryId);
    return it == m_places.end() ? std::nullopt : std::optional<Place>(it->second);
}

bool Watch::ask(std::function<void(const Readings &)> answered)
{
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_answered = std::move(answered);
    }
    // mpv answers them in this order, all in one pause of its core.
    if (mpv_get_property_async(m_client, kReadTime, "time-pos", MPV_FORMAT_DOUBLE) >= 0
        && mpv_get_property_async(m_client, kReadAtEnd, "eof-reached", MPV_FORMAT_FLAG) >= 0
        && mpv_get_property_async(m_client, kReadPictureRate, "estimated-vf-fps", MPV_FORMAT_DOUBLE) >= 0
        && mpv_get_property_async(m_client, kReadCover, "current-tracks/video/albumart", MPV_FORMAT_FLAG) >= 0
        && mpv_get_property_async(m_client, kReadImage, "current-tracks/video/image", MPV_FORMAT_FLAG) >= 0
        && mpv_get_property_async(m_client, kReadSoundTime, "audio-pts", MPV_FORMAT_DOUBLE) >= 0)
        return true;
    stopAsking();
    return false;
}

void Watch::stopAsking()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_answered = nullptr;
}

void Watch::run()
{
    // The playlist entry mpv plays. mpv hands a reader that is behind its
    // words (a file's start) before the newest time; a time read after the
    // next file's start may still be the last file's (it goes as mpv takes
    // that file down, so mostly it is read as gone), and is put right by
    // the next file's own first time.
    int64_t entry = -1;
    Readings readings;   // the answers so far to ask()
    double speed = 1.0;
    double stated = 0.0;
    std::optional<std::chrono::steady_clock::time_point> asked;
    // mpv's times since a seek: its first can be the place that was asked
    // for, and the next where it landed. The way between them is no
    // picture's: the length of one from before the seek stays. (A file's
    // first time, at its start, is its first picture's.)
    int sinceSeek = 0;
    for (;;) {
        const mpv_event *event = mpv_wait_event(m_client, -1);
        if (event->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (event->event_id == MPV_EVENT_START_FILE) {
            entry = static_cast<const mpv_event_start_file *>(event->data)->playlist_entry_id;
            asked.reset();
            sinceSeek = 1;
            stated = 0.0;
        } else if (event->event_id == MPV_EVENT_SEEK) {
            // It reads elsewhere now: asked again with the next time.
            asked.reset();
            sinceSeek = 0;
            const std::lock_guard<std::mutex> lock(m_mutex);
            if (const auto it = m_places.find(entry); it != m_places.end())
                it->second.readTo = -1;
        } else if (event->event_id == MPV_EVENT_PROPERTY_CHANGE && event->reply_userdata == kTime) {
            const auto *prop = static_cast<const mpv_event_property *>(event->data);
            if (prop->format == MPV_FORMAT_DOUBLE && prop->data && entry >= 0) {
                const std::lock_guard<std::mutex> lock(m_mutex);
                Place &place = m_places[entry];
                const double time = *static_cast<const double *>(prop->data);
                if (++sinceSeek > 2 && time > place.time)
                    place.step = time - place.time;
                place.time = time;
                place.speed = speed;
                place.stated = stated;
                while (m_places.size() > kKept)
                    m_places.erase(m_places.begin());   // the oldest entry
                // Asked without waiting for the answer: this thread waits
                // for nothing but mpv's words (EndPlace.h).
                const auto now = std::chrono::steady_clock::now();
                if (!asked || now - *asked >= kAskEvery) {
                    asked = now;
                    const uint64_t file = uint64_t(entry) << kKindBits;
                    mpv_get_property_async(m_client, file | kReadTo, "stream-pos", MPV_FORMAT_INT64);
                    mpv_get_property_async(m_client, file | kSize, "file-size", MPV_FORMAT_INT64);
                }
            }
        } else if (event->event_id == MPV_EVENT_PROPERTY_CHANGE && event->reply_userdata == kSound) {
            if (static_cast<const mpv_event_property *>(event->data)->format != MPV_FORMAT_NONE && entry >= 0) {
                const std::lock_guard<std::mutex> lock(m_mutex);
                m_places[entry].sound = true;
            }
        } else if (event->event_id == MPV_EVENT_PROPERTY_CHANGE && event->reply_userdata == kRate) {
            const auto *prop = static_cast<const mpv_event_property *>(event->data);
            if (prop->format == MPV_FORMAT_DOUBLE && prop->data) {
                stated = 1.0 / *static_cast<const double *>(prop->data);
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (const auto it = m_places.find(entry); it != m_places.end())
                    it->second.stated = stated;
            }
        } else if (event->event_id == MPV_EVENT_PROPERTY_CHANGE && event->reply_userdata == kSpeed) {
            const auto *prop = static_cast<const mpv_event_property *>(event->data);
            if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
                speed = *static_cast<const double *>(prop->data);
        } else if (event->event_id == MPV_EVENT_GET_PROPERTY_REPLY && (event->reply_userdata & kRead)) {
            const auto *prop = static_cast<const mpv_event_property *>(event->data);
            const bool has = event->error >= 0 && prop && prop->data;
            const auto number = [&]() -> std::optional<double> {
                return has ? std::optional(*static_cast<const double *>(prop->data)) : std::nullopt;
            };
            const auto flag = [&]() -> std::optional<bool> {
                return has ? std::optional(*static_cast<const int *>(prop->data) != 0) : std::nullopt;
            };
            switch (event->reply_userdata) {
            case kReadTime:
                readings.time = number();
                break;
            case kReadAtEnd:
                readings.atEnd = flag();
                break;
            case kReadPictureRate:
                readings.pictureRate = number();
                break;
            case kReadCover:
                readings.movingPicture = !flag().value_or(true);   // no video track: no answer
                break;
            case kReadImage:
                readings.movingPicture = readings.movingPicture && !flag().value_or(false);
                break;
            case kReadSoundTime: {
                readings.soundTime = number();
                // Called under the lock: none after stopAsking().
                const std::lock_guard<std::mutex> lock(m_mutex);
                if (const auto answered = std::exchange(m_answered, nullptr))
                    answered(readings);
                break;
            }
            default:
                break;
            }
        } else if (event->event_id == MPV_EVENT_GET_PROPERTY_REPLY && event->error >= 0) {
            // An answer that comes once the file has ended, and its place
            // was taken, is of no one's.
            const auto *prop = static_cast<const mpv_event_property *>(event->data);
            const std::lock_guard<std::mutex> lock(m_mutex);
            const auto it = m_places.find(int64_t(event->reply_userdata >> kKindBits));
            if (it != m_places.end() && prop->format == MPV_FORMAT_INT64 && prop->data) {
                const int64_t value = *static_cast<const int64_t *>(prop->data);
                ((event->reply_userdata & kKindMask) == kSize ? it->second.size : it->second.readTo) = value;
            }
        }
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop)
            break;
    }
}

} // namespace endplace
