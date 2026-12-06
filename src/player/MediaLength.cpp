#include "MediaLength.h"

#include <QFile>

#include <cstring>

#include <array>

namespace medialength {

namespace {

// Bitrates in kbit/s by [MPEG-1?][layer 1..3][index].
constexpr std::array<std::array<std::array<int, 16>, 3>, 2> kBitrates{{
    // MPEG-2 and 2.5
    {{{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0},
      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
      {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}}},
    // MPEG-1
    {{{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0},
      {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0},
      {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}}},
}};

struct Frame {
    int bytes = 0;
    int samples = 0;
    int sampleRate = 0;
};

// The frame whose 4-byte header is at `h`, or bytes == 0 if it isn't one.
Frame parseHeader(const uchar *h)
{
    Frame f;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0)
        return f;
    const int version = (h[1] >> 3) & 3;   // 0: 2.5, 2: 2, 3: 1
    const int layer = 4 - ((h[1] >> 1) & 3); // 1..3; 4 is reserved
    const int bitrateIndex = h[2] >> 4;
    const int rateIndex = (h[2] >> 2) & 3;
    const int padding = (h[2] >> 1) & 1;
    if (version == 1 || layer == 4 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3)
        return f;
    static constexpr int kRates[3] = {44100, 48000, 32000};
    const bool mpeg1 = version == 3;
    f.sampleRate = kRates[rateIndex] >> (mpeg1 ? 0 : (version == 2 ? 1 : 2));
    const int bitrate = kBitrates[mpeg1][layer - 1][bitrateIndex] * 1000;
    if (layer == 1) {
        f.samples = 384;
        f.bytes = (12 * bitrate / f.sampleRate + padding) * 4;
    } else {
        f.samples = (layer == 3 && !mpeg1) ? 576 : 1152;
        f.bytes = f.samples / 8 * bitrate / f.sampleRate + padding;
    }
    return f;
}

} // namespace

std::optional<double> scanMpegAudio(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const qint64 size = file.size();
    uchar *data = file.map(0, size);
    QByteArray buffer;
    if (!data) {
        buffer = file.readAll();
        data = reinterpret_cast<uchar *>(buffer.data());
    }
    qint64 pos = 0;
    // An ID3v2 tag first (its size is "syncsafe": 7 bits a byte).
    if (size >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3')
        pos = 10 + ((qint64(data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) | ((data[8] & 0x7F) << 7)
                    | (data[9] & 0x7F)) + ((data[5] & 0x10) ? 10 : 0);

    double seconds = 0;
    qint64 frames = 0;
    int skipped = 0;
    while (pos + 4 <= size) {
        const Frame f = parseHeader(data + pos);
        // A frame counts if the next one follows it (or the file ends),
        // so stray 0xFF bytes in a tag or in damage don't.
        if (f.bytes >= 4 && pos + f.bytes <= size
            && (pos + f.bytes + 4 > size || parseHeader(data + pos + f.bytes).bytes > 0
                || std::memcmp(data + pos + f.bytes, "TAG", 3) == 0)) {
            seconds += double(f.samples) / f.sampleRate;
            ++frames;
            pos += f.bytes;
            continue;
        }
        if (pos + 3 <= size && std::memcmp(data + pos, "TAG", 3) == 0 && size - pos == 128)
            break;   // ID3v1 at the end
        ++pos;
        // Not MPEG audio, or not a file worth trusting: give up early.
        if (++skipped > 64 * 1024 && frames < 16)
            return std::nullopt;
    }
    if (frames < 16)
        return std::nullopt;
    return seconds;
}

bool implausibleVideoLength(double seconds, qint64 bytes)
{
    return seconds > 24 * 3600 && bytes > 0 && double(bytes) / seconds < 2000;
}

} // namespace medialength
