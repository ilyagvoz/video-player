#include "VrMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <optional>
#include <vector>

namespace vrview {

// ---------------------------------------------------------- unpacking --

namespace {

// The bits of a DEFLATE stream, each byte's lowest first. Past the end it
// gives zeros and says so (`over`).
class DeflateBits
{
public:
    explicit DeflateBits(const QByteArray &bytes) : m_bytes(bytes) {}
    bool over = false;

    int take(int count)
    {
        int value = 0;
        for (int i = 0; i < count; ++i)
            value |= one() << i;
        return value;
    }
    int one()
    {
        if (m_at >= m_bytes.size() * 8) {
            over = true;
            return 0;
        }
        const int bit = quint8(m_bytes[m_at / 8]) >> (m_at % 8) & 1;
        ++m_at;
        return bit;
    }
    void toNextByte() { m_at = (m_at + 7) / 8 * 8; }

private:
    const QByteArray &m_bytes;
    qsizetype m_at = 0;
};

// A Huffman code, from how long each symbol's is (0: not used).
class Huffman
{
public:
    explicit Huffman(const std::vector<int> &lengths)
    {
        for (const int length : lengths)
            ++m_count[size_t(length)];
        m_count[0] = 0;
        std::array<int, kLongest + 2> start{};
        for (int length = 1; length <= kLongest; ++length)
            start[size_t(length) + 1] = start[size_t(length)] + m_count[size_t(length)];
        m_symbols.resize(size_t(start[kLongest + 1]));
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            if (lengths[symbol] > 0)
                m_symbols[size_t(start[size_t(lengths[symbol])]++)] = int(symbol);
        }
    }
    // -1 for a code that no symbol has.
    int next(DeflateBits &bits) const
    {
        int code = 0, first = 0, index = 0;
        for (int length = 1; length <= kLongest; ++length) {
            code |= bits.one();
            const int count = m_count[size_t(length)];
            if (code - first < 0)
                return -1;   // more codes than fit: a damaged table
            if (code - first < count)
                return m_symbols[size_t(index + code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

private:
    static constexpr int kLongest = 15;
    std::array<int, kLongest + 1> m_count{};
    std::vector<int> m_symbols;
};

// One block's symbols, as `literals` and `distances` code them, onto `out`.
bool inflateBlock(DeflateBits &bits, const Huffman &literals, const Huffman &distances, QByteArray &out, int most)
{
    static constexpr int kLength[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int kLengthBits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr int kDistance[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr int kDistanceBits[] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                            6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        const int symbol = literals.next(bits);
        if (symbol < 0 || bits.over)
            return false;
        if (symbol == 256)
            return true;
        if (symbol < 256) {
            if (out.size() >= most)
                return false;
            out.append(char(symbol));
            continue;
        }
        if (symbol - 257 >= int(std::size(kLength)))
            return false;
        const int length = kLength[symbol - 257] + bits.take(kLengthBits[symbol - 257]);
        const int code = distances.next(bits);
        if (code < 0 || code >= int(std::size(kDistance)))
            return false;
        const int distance = kDistance[code] + bits.take(kDistanceBits[code]);
        if (bits.over || distance > out.size() || length > most - out.size())
            return false;
        for (int i = 0; i < length; ++i)
            out.append(out[out.size() - distance]);
    }
}

} // namespace

QByteArray inflated(const QByteArray &packed, int most)
{
    DeflateBits bits(packed);
    QByteArray out;
    for (bool last = false; !last;) {
        last = bits.one();
        const int kind = bits.take(2);
        if (kind == 0) {   // stored
            bits.toNextByte();
            const int size = bits.take(16), check = bits.take(16);
            if (bits.over || (size ^ check) != 0xffff || size > most - out.size())
                return {};
            for (int i = 0; i < size && !bits.over; ++i)
                out.append(char(bits.take(8)));
            if (bits.over)
                return {};
            continue;
        }
        std::vector<int> literals, distances;
        if (kind == 1) {   // the codes that every reader knows
            literals.assign(288, 8);
            std::fill(literals.begin() + 144, literals.begin() + 256, 9);
            std::fill(literals.begin() + 256, literals.begin() + 280, 7);
            distances.assign(30, 5);
        } else if (kind == 2) {   // its own codes, their lengths packed too
            const int literalCount = bits.take(5) + 257, distanceCount = bits.take(5) + 1, packedCount = bits.take(4) + 4;
            static constexpr int kOrder[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            std::vector<int> packedLengths(19, 0);
            for (int i = 0; i < packedCount; ++i)
                packedLengths[size_t(kOrder[i])] = bits.take(3);
            const Huffman lengthCode(packedLengths);
            std::vector<int> lengths;
            while (int(lengths.size()) < literalCount + distanceCount) {
                const int symbol = lengthCode.next(bits);
                if (symbol < 0 || bits.over || (symbol == 16 && lengths.empty()))
                    return {};
                if (symbol < 16)
                    lengths.push_back(symbol);
                else if (symbol == 16)
                    lengths.insert(lengths.end(), size_t(3 + bits.take(2)), int(lengths.back()));
                else
                    lengths.insert(lengths.end(), size_t(symbol == 17 ? 3 + bits.take(3) : 11 + bits.take(7)), 0);
            }
            if (int(lengths.size()) > literalCount + distanceCount)
                return {};
            literals.assign(lengths.begin(), lengths.begin() + literalCount);
            distances.assign(lengths.begin() + literalCount, lengths.end());
        } else {
            return {};
        }
        if (!inflateBlock(bits, Huffman(literals), Huffman(distances), out, most))
            return {};
    }
    return out;
}

// ----------------------------------------------------------- the mesh --

namespace {

struct Vertex {
    float x, y, z;   // right, up, behind: seen from the middle
    float u, v;      // its place in the eye's picture: from its left, from its bottom (0 to 1)
};

quint32 word(const QByteArray &bytes, qsizetype at)
{
    return quint32(quint8(bytes[at])) << 24 | quint32(quint8(bytes[at + 1])) << 16
           | quint32(quint8(bytes[at + 2])) << 8 | quint32(quint8(bytes[at + 3]));
}

// The points of the first "mesh" box in `bytes`; none if it is damaged. (How
// they join up isn't read: a layout is told from the points alone.)
std::vector<Vertex> firstMesh(const QByteArray &bytes)
{
    if (bytes.size() < 16 || bytes.mid(4, 4) != "mesh" || word(bytes, 0) > quint32(bytes.size()))
        return {};
    const qint64 end = word(bytes, 0);
    // The numbers that its points are made of, then how many points, then for
    // each point which five numbers: as steps from the point before, in just
    // as many bits as the most of them need.
    const qint64 numbers = word(bytes, 8) & 0x7fffffff;
    const qint64 numbersEnd = 12 + 4 * numbers;
    if (numbers < 1 || numbersEnd + 4 > end)
        return {};
    std::vector<float> number;
    number.reserve(size_t(numbers));
    for (qint64 i = 0; i < numbers; ++i) {
        const quint32 stored = word(bytes, 12 + 4 * i);
        float value;
        std::memcpy(&value, &stored, 4);
        if (!std::isfinite(value))
            return {};
        number.push_back(value);
    }
    const qint64 points = word(bytes, numbersEnd) & 0x7fffffff;
    int width = 1;   // whole of log2(2 x numbers), rounded up
    while ((qint64(1) << width) < 2 * numbers)
        ++width;
    if (points < 4 || (numbersEnd + 4) * 8 + points * 5 * width > end * 8)
        return {};
    std::vector<Vertex> mesh;
    mesh.reserve(size_t(points));
    qint64 bit = (numbersEnd + 4) * 8;
    std::array<qint64, 5> index{};
    for (qint64 point = 0; point < points; ++point) {
        std::array<float, 5> is{};
        for (size_t field = 0; field < 5; ++field) {
            quint32 step = 0;
            for (int i = 0; i < width; ++i, ++bit)
                step = step << 1 | (quint8(bytes[bit / 8]) >> (7 - bit % 8) & 1);
            index[field] += step & 1 ? -qint64(step >> 1) - 1 : qint64(step >> 1);
            if (index[field] < 0 || index[field] >= numbers)
                return {};
            is[field] = number[size_t(index[field])];
        }
        mesh.push_back({is[0], is[1], is[2], is[3], is[4]});
    }
    return mesh;
}

struct Direction {
    double x, y, z;   // right, up, behind
};

constexpr double kRadian = M_PI / 180;

// A sphere's points lie this near to where its layout has them. A cube's may
// lie further off: YouTube leaves out a pixel or two along each face's edges,
// half a degree in a 1080p file and more in smaller ones. (A plain cube, whose
// faces aren't even in angle, is 4 degrees off.)
constexpr double kSphereDegrees = 0.5, kCubeDegrees = 2;

bool sameWay(const Vertex &p, const Direction &d, double degreesOff)
{
    const double length = std::sqrt(double(p.x) * p.x + double(p.y) * p.y + double(p.z) * p.z)
                          * std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    return p.x * d.x + p.y * d.y + p.z * d.z >= std::cos(degreesOff * kRadian) * length && length > 0;
}

// The degrees across a sphere's picture, even in angle both ways and 180
// degrees high, that all of `mesh` lies on; 0 if it doesn't.
double sphereAcross(const std::vector<Vertex> &mesh)
{
    // By the points well to the side and near the horizon.
    double sum = 0;
    int counted = 0;
    for (const Vertex &p : mesh) {
        if (std::abs(p.u - 0.5) > 0.25 && std::abs(p.u - 0.5) < 0.45 && std::abs(p.v - 0.5) < 0.25) {
            sum += std::atan2(p.x, -p.z) / kRadian / (p.u - 0.5);
            ++counted;
        }
    }
    const double across = counted > 0 ? sum / counted : 0;
    const bool all = across > 0 && std::all_of(mesh.begin(), mesh.end(), [&](const Vertex &p) {
        const double yaw = (p.u - 0.5) * across * kRadian, pitch = (p.v - 0.5) * 180 * kRadian;
        return sameWay(p, {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)}, kSphereDegrees);
    });
    return all ? across : 0;
}

// Whether `mesh` is YouTube's cube map: in the upper row the left, the front
// and the right face, in the lower one those below, behind and above, on their
// side; each even in angle. `turned`: all of it a quarter turn to the right,
// as it is for each of two eyes side by side.
bool isYouTubesCube(const std::vector<Vertex> &mesh, bool turned)
{
    return std::all_of(mesh.begin(), mesh.end(), [&](const Vertex &p) {
        const double u = turned ? p.v : p.u, v = turned ? 1 - p.u : p.v;
        // A point on an edge belongs to two faces, which may lie apart in the
        // picture: any that has it will do.
        for (int face = 0; face < 6; ++face) {
            const double across = u * 3 - face % 3, up = v * 2 - (face < 3 ? 1 : 0);
            if (std::min(across, up) < -0.02 || std::max(across, up) > 1.02)
                continue;
            const double a = std::tan((across - 0.5) * M_PI / 2), b = std::tan((up - 0.5) * M_PI / 2);
            const std::array<Direction, 6> is{{{-1, b, -a}, {a, b, -1}, {1, b, a}, {b, -1, a}, {b, a, 1}, {b, 1, -a}}};
            if (sameWay(p, is[size_t(face)], kCubeDegrees))
                return true;
        }
        return false;
    });
}

} // namespace

Layout layoutOfMesh(const QByteArray &body)
{
    // Version and flags, a checksum, how the rest is packed, the rest.
    if (body.size() < 12)
        return {};
    const QByteArray packing = body.mid(8, 4);
    const QByteArray boxes = packing == "dfl8" && body.size() <= kMostPackedMeshBytes ? inflated(body.mid(12), kMostMeshBytes)
                             : packing == "raw " && body.size() <= kMostMeshBytes    ? body.mid(12)
                                                                                     : QByteArray();
    const std::vector<Vertex> mesh = firstMesh(boxes);
    if (mesh.empty())
        return {};
    // It has to be of all the picture.
    const auto fills = [&](float Vertex::*place) {
        const auto [least, most] = std::minmax_element(mesh.begin(), mesh.end(), [place](const Vertex &a, const Vertex &b) {
            return a.*place < b.*place;
        });
        return std::abs((*least).*place) < 0.02 && std::abs((*most).*place - 1) < 0.02;
    };
    if (!fills(&Vertex::u) || !fills(&Vertex::v))
        return {};
    if (const double across = sphereAcross(mesh); across > 0) {
        if (std::abs(across - 360) < 1)
            return {Projection::Equirect, Stereo::Mono, 0};
        if (std::abs(across - 180) < 1)
            return {Projection::HalfEquirect, Stereo::Mono, 0};
        // In thousandths, as the filter and the shader are told it.
        if (across >= kLeastHalfAcross && across <= kMostHalfAcross)
            return {Projection::HalfEquirect, Stereo::Mono, std::round(across * 1000) / 1000};
        return {};
    }
    if (isYouTubesCube(mesh, false))
        return {Projection::EquiAngularCubemap, Stereo::Mono, 0};
    if (isYouTubesCube(mesh, true))
        return {Projection::TurnedEquiAngularCubemap, Stereo::Mono, 0};
    return {};
}

} // namespace vrview
