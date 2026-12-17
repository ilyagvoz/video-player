#include "MidiStream.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

// The synthesizer and the MIDI reader, compiled here once. Files are read
// with QFile (so any file name works on Windows), never with their stdio.
#define TSF_NO_STDIO
#define TML_NO_STDIO
#define TSF_IMPLEMENTATION
#define TML_IMPLEMENTATION
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "third_party/tinysoundfont/tml.h"
#include "third_party/tinysoundfont/tsf.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace midi {

namespace {

constexpr char kProtocol[] = "vpmidi";
constexpr int kBytesPerFrame = kChannels * 2;
constexpr int kHeaderBytes = 44;
// Overall loudness of the synthesizer. General MIDI songs play many notes at
// once; at 0 dB a full arrangement clips. -6 dB keeps a busy song under full
// scale and a single instrument still clearly audible (tests/tst_player).
constexpr float kGainDb = -6.0f;
// A WAV's sizes are 32-bit: at most ~6.7 hours of 44.1 kHz stereo. Songs
// whose events claim more (a broken tempo) are cut there.
constexpr qint64 kMaxFrames = (qint64(0xFFFFFFFFu) - kHeaderBytes) / kBytesPerFrame;
// Renders this many frames at a time (about 93 ms).
constexpr int kChunkFrames = 4096;
// No real MIDI file is near this; a bigger file is not read whole.
constexpr qint64 kMaxFileBytes = 64 * 1024 * 1024;

quint32 le32(const char *p)
{
    return quint32(quint8(p[0])) | quint32(quint8(p[1])) << 8 | quint32(quint8(p[2])) << 16
           | quint32(quint8(p[3])) << 24;
}

void putLe16(char *p, quint16 v)
{
    p[0] = char(v & 0xff);
    p[1] = char(v >> 8);
}

void putLe32(char *p, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        p[i] = char((v >> (8 * i)) & 0xff);
}

// The 44-byte header of a PCM WAV holding `frames` frames.
void wavHeader(char *h, qint64 frames)
{
    const quint32 dataBytes = quint32(frames * kBytesPerFrame);
    std::memcpy(h, "RIFF", 4);
    putLe32(h + 4, 36 + dataBytes);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    putLe32(h + 16, 16);                         // fmt chunk size
    putLe16(h + 20, 1);                          // PCM
    putLe16(h + 22, kChannels);
    putLe32(h + 24, kSampleRate);
    putLe32(h + 28, kSampleRate * kBytesPerFrame);
    putLe16(h + 32, kBytesPerFrame);
    putLe16(h + 34, 16);                         // bits per sample
    std::memcpy(h + 36, "data", 4);
    putLe32(h + 40, dataBytes);
}

qint64 frameOfMs(quint32 ms)
{
    return qint64(ms) * kSampleRate / 1000;
}

void setUpChannels(tsf *synth)
{
    // General MIDI: channel 10 (9 from 0) is the drum kit, bank 128. A
    // SoundFont without that bank (one given by VP_SOUNDFONT) gets TSF's own
    // fallback for drums.
    if (!tsf_channel_set_bank_preset(synth, 9, 128, 0))
        tsf_channel_set_presetnumber(synth, 9, 0, 1);
}

tsf *loadFont(const QString &path)
{
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly))
        return nullptr;
    const QByteArray bytes = file.readAll();
    tsf *font = tsf_load_memory(bytes.constData(), int(bytes.size()));
    if (font)
        tsf_set_output(font, TSF_STEREO_INTERLEAVED, kSampleRate, kGainDb);
    return font;
}

// One instrument set per process, loaded at the first MIDI file and kept:
// each song plays on a copy that shares its samples (tsf_copy). Copies are
// made and closed under the lock, as they count references to the samples.
struct FontCache {
    std::mutex lock;
    QString path;
    bool tried = false;
    bool failed = false;   // the last try found no usable SoundFont
    tsf *master = nullptr;
};

FontCache &fontCache()
{
    // Never destroyed: an mpv thread may still close a stream while the
    // app quits.
    static FontCache *cache = new FontCache;
    return *cache;
}

tsf *copyOfFont()
{
    FontCache &c = fontCache();
    std::lock_guard<std::mutex> guard(c.lock);
    // Tried again at each MIDI file until it loads: the file may have been
    // restored meanwhile.
    if (!c.master) {
        c.tried = true;
        c.master = loadFont(c.path);
        c.failed = !c.master;
    }
    return c.master ? tsf_copy(c.master) : nullptr;
}

void closeCopy(tsf *synth)
{
    std::lock_guard<std::mutex> guard(fontCache().lock);
    tsf_close(synth);
}

// Plays one song's events on a synthesizer, from any point.
class Player
{
public:
    Player(tsf *synth, tml_message *first, qint64 totalFrames)
        : m_synth(synth), m_first(first), m_next(first), m_totalFrames(totalFrames)
    {
        setUpChannels(m_synth);
    }
    ~Player() { tml_free(m_first); }
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    tsf *synth() const { return m_synth; }
    qint64 frame() const { return m_frame; }
    qint64 totalFrames() const { return m_totalFrames; }

    // Silently to `target`: every setting that changed before it applies,
    // no note before it sounds.
    void restartAt(qint64 target)
    {
        tsf_reset(m_synth);
        setUpChannels(m_synth);
        m_next = m_first;
        while (m_next && frameOfMs(m_next->time) < target) {
            if (m_next->type != TML_NOTE_ON && m_next->type != TML_NOTE_OFF)
                apply(m_next);
            m_next = m_next->next;
        }
        m_frame = target;
    }

    // The next `frames` frames, each event at its exact frame.
    void render(short *out, qint64 frames)
    {
        while (frames > 0) {
            while (m_next && frameOfMs(m_next->time) <= m_frame) {
                apply(m_next);
                m_next = m_next->next;
            }
            qint64 n = std::min<qint64>(frames, kChunkFrames);
            if (m_next)
                n = std::min(n, frameOfMs(m_next->time) - m_frame);
            tsf_render_short(m_synth, out, int(n), 0);
            out += n * kChannels;
            frames -= n;
            m_frame += n;
        }
    }

private:
    void apply(const tml_message *m)
    {
        switch (m->type) {
        case TML_PROGRAM_CHANGE:
            tsf_channel_set_presetnumber(m_synth, m->channel, m->program, m->channel == 9);
            break;
        case TML_NOTE_ON:
            tsf_channel_note_on(m_synth, m->channel, m->key, m->velocity / 127.0f);
            break;
        case TML_NOTE_OFF:
            tsf_channel_note_off(m_synth, m->channel, m->key);
            break;
        case TML_PITCH_BEND:
            tsf_channel_set_pitchwheel(m_synth, m->channel, m->pitch_bend);
            break;
        case TML_CONTROL_CHANGE:
            tsf_channel_midi_control(m_synth, m->channel, m->control, m->control_value);
            break;
        default:
            break;
        }
    }

    tsf *m_synth;
    tml_message *m_first;
    tml_message *m_next;
    qint64 m_totalFrames;
    qint64 m_frame = 0;
};

// Parses a song; on success *lengthMs holds its length without the tail.
tml_message *loadSong(const QByteArray &bytes, int *notes, quint32 *lengthMs)
{
    const QByteArray data = midiData(bytes);
    if (data.isEmpty())
        return nullptr;
    tml_message *first = tml_load_memory(data.constData(), int(data.size()));
    if (!first)
        return nullptr;
    unsigned int length = 0;
    const int count = tml_get_info(first, nullptr, nullptr, nullptr, nullptr, &length);
    if (count <= 0) {
        tml_free(first);
        return nullptr;
    }
    *notes = count;
    *lengthMs = length;
    return first;
}

qint64 framesFor(quint32 lengthMs)
{
    return std::min(frameOfMs(lengthMs) + frameOfMs(kTailMs), kMaxFrames);
}

// ---- the mpv stream -------------------------------------------------------

struct Stream {
    std::unique_ptr<Player> player;
    qint64 size = 0;               // bytes: header + samples
    qint64 pos = 0;
    char header[kHeaderBytes];
    std::vector<short> chunk;      // the last frames rendered
    qint64 chunkStart = -1;        // their byte offset in the stream
};

qint64 chunkBytes(const Stream *s)
{
    return qint64(s->chunk.size()) * 2;
}

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    qint64 done = 0;
    const qint64 want = qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30));
    while (done < want && s->pos < s->size) {
        if (s->pos < kHeaderBytes) {
            const qint64 n = std::min(want - done, kHeaderBytes - s->pos);
            std::memcpy(buf + done, s->header + s->pos, size_t(n));
            done += n;
            s->pos += n;
            continue;
        }
        if (s->chunkStart < 0 || s->pos < s->chunkStart || s->pos >= s->chunkStart + chunkBytes(s)) {
            Player &p = *s->player;
            const qint64 frame = (s->pos - kHeaderBytes) / kBytesPerFrame;
            if (frame != p.frame())
                p.restartAt(frame);   // a seek
            const qint64 frames = std::min<qint64>(kChunkFrames, p.totalFrames() - frame);
            s->chunk.resize(size_t(frames * kChannels));
            p.render(s->chunk.data(), frames);
            s->chunkStart = kHeaderBytes + frame * kBytesPerFrame;
        }
        const qint64 offset = s->pos - s->chunkStart;
        const qint64 n = std::min(want - done, chunkBytes(s) - offset);
        std::memcpy(buf + done, reinterpret_cast<const char *>(s->chunk.data()) + offset, size_t(n));
        done += n;
        s->pos += n;
    }
    return done;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (offset < 0)
        return MPV_ERROR_GENERIC;
    s->pos = std::min<qint64>(offset, s->size);
    return s->pos;
}

int64_t streamSize(void *cookie)
{
    return static_cast<Stream *>(cookie)->size;
}

void streamClose(void *cookie)
{
    auto *s = static_cast<Stream *>(cookie);
    tsf *synth = s->player ? s->player->synth() : nullptr;
    delete s;
    if (synth)
        closeCopy(synth);
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    const QString path = QUrl::fromPercentEncoding(url.mid(prefix.size()));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFileBytes)
        return MPV_ERROR_LOADING_FAILED;
    int notes = 0;
    quint32 lengthMs = 0;
    tml_message *first = loadSong(file.readAll(), &notes, &lengthMs);
    if (!first)
        return MPV_ERROR_LOADING_FAILED;   // the only failure stream_cb.h allows
    tsf *synth = copyOfFont();
    if (!synth) {
        tml_free(first);
        return MPV_ERROR_LOADING_FAILED;
    }
    auto *s = new Stream;
    s->player = std::make_unique<Player>(synth, first, framesFor(lengthMs));
    s->size = kHeaderBytes + s->player->totalFrames() * kBytesPerFrame;
    wavHeader(s->header, s->player->totalFrames());

    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

QString soundFontFileName()
{
    return QStringLiteral("TimGM6mb.sf2");
}

bool isMidiFileName(const QString &path)
{
    static const QSet<QString> suffixes{QStringLiteral("mid"), QStringLiteral("midi"),
                                        QStringLiteral("kar"), QStringLiteral("rmi"), QStringLiteral("smf")};
    return suffixes.contains(QFileInfo(path).suffix().toLower());
}

QString findSoundFont()
{
    const QString fromEnv = qEnvironmentVariable("VP_SOUNDFONT");
    if (!fromEnv.isEmpty())
        return QFileInfo::exists(fromEnv) ? fromEnv : QString();
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates{
        appDir.filePath(soundFontFileName()),
        appDir.filePath(QStringLiteral("../Resources/") + soundFontFileName()),
        QStringLiteral("/usr/share/sounds/sf2/") + soundFontFileName(),
    };
    for (const QString &c : candidates) {
        if (QFileInfo(c).isFile())
            return QDir::cleanPath(c);
    }
    return QString();
}

bool soundFontUnusable()
{
    FontCache &c = fontCache();
    std::lock_guard<std::mutex> guard(c.lock);
    return c.failed;
}

bool registerProtocol(mpv_handle *mpv)
{
    {
        FontCache &c = fontCache();
        std::lock_guard<std::mutex> guard(c.lock);
        if (!c.master)
            c.path = findSoundFont();
    }
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

QByteArray midiData(const QByteArray &bytes)
{
    if (bytes.startsWith("MThd"))
        return bytes;
    // RMID: a RIFF file whose "data" chunk is a standard MIDI file.
    if (bytes.size() >= 12 && bytes.startsWith("RIFF") && bytes.mid(8, 4) == "RMID") {
        qsizetype at = 12;
        while (at + 8 <= bytes.size()) {
            const quint32 len = le32(bytes.constData() + at + 4);
            if (qint64(len) > qint64(bytes.size()) - at - 8)
                break;   // a chunk longer than the file: damaged
            if (bytes.mid(at, 4) == "data") {
                const QByteArray data = bytes.mid(at + 8, qsizetype(len));
                return data.startsWith("MThd") ? data : QByteArray();
            }
            at += 8 + qsizetype(len) + qsizetype(len & 1);
        }
    }
    return QByteArray();
}

SongInfo songInfo(const QByteArray &bytes)
{
    SongInfo info;
    quint32 lengthMs = 0;
    tml_message *first = loadSong(bytes, &info.notes, &lengthMs);
    if (!first)
        return info;
    tml_free(first);
    info.ok = true;
    info.lengthMs = lengthMs;
    return info;
}

QByteArray renderAll(const QByteArray &bytes, const QString &soundFontPath)
{
    int notes = 0;
    quint32 lengthMs = 0;
    tml_message *first = loadSong(bytes, &notes, &lengthMs);
    if (!first)
        return QByteArray();
    tsf *synth = loadFont(soundFontPath);
    if (!synth) {
        tml_free(first);
        return QByteArray();
    }
    QByteArray out;
    {
        Player player(synth, first, framesFor(lengthMs));
        out.resize(player.totalFrames() * kBytesPerFrame);
        player.render(reinterpret_cast<short *>(out.data()), player.totalFrames());
    }
    tsf_close(synth);
    return out;
}

} // namespace midi
