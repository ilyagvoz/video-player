#pragma once

#include <QFile>
#include <QString>

#include <algorithm>
#include <vector>

namespace medialength {

/// Calls the hook that setOpenedHookForTests() set (MediaLength.h).
void callOpenedHookForTests(const QString &path);

// A file's bytes for a count of its length, read a window at a time with
// QFile::read(), never mapped. A mapping's pages are read only when they
// are first looked at, and where the file has been cut shorter meanwhile (a
// camera that starts its recording again under the same name, another file
// copied over it) looking at one that is gone crashes the app (SIGBUS on
// Linux and macOS). A read that comes up short instead just says so: cut().
//
// size() is what the file held when it was opened: what a camera that still
// records it writes after that isn't looked at (mpv's own length grows past
// the count as it reads on: MpvPlayer).
class FileBytes
{
public:
    // A window, read at once. 64 KB: a whole file from the disk cache counts
    // nearly as fast as through a mapping (0.25 s a GB, where a mapping took
    // 0.14 s; 256 KB and 1 MB were no faster), and the 256 looks of
    // estimateMotionJpeg() read little past what they search.
    static constexpr qint64 kWindow = 64 * 1024;

    // `window`: less for a count that jumps over most of the file (scanAvi()
    // reads only each chunk's header).
    explicit FileBytes(const QString &path, qint64 window = kWindow)
        : m_file(path)
        , m_window(window)
    {
    }

    // Opens the file and takes its size; then calls the test hook
    // (setOpenedHookForTests()), for a count (`count`), not for a look at
    // part of the file (countRawPictureStarts()).
    bool open(bool count = true)
    {
        if (!m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
            return false;
        m_size = m_file.size();
        if (count)
            callOpenedHookForTests(m_file.fileName());
        return true;
    }

    qint64 size() const { return m_size; }

    // True once a read came up short: the file holds fewer bytes than
    // size() now (or could not be read). What was counted is then no
    // count of anything, and the count gives nothing.
    bool cut() const { return m_cut; }

    // cut(), or the file holds fewer bytes than size() now: asked at the
    // end of a count, as a cut in bytes that no read reached (an estimate's
    // or an AVI chunk's, past what is looked at) shows in no read.
    bool cutNow()
    {
        if (!m_cut && m_file.size() < m_size)
            m_cut = true;
        return m_cut;
    }

    // The `n` bytes at `pos`, valid until the next call; with them, the
    // bytes after them up to the end of the window (until()). Null if they
    // lie past size(), or the file no longer holds them (cut()).
    const uchar *at(qint64 pos, qint64 n)
    {
        if (m_cut || pos < 0 || n < 0 || pos > m_size - n)
            return nullptr;
        if (pos < m_at || pos + n > m_at + m_length) {
            const qint64 want = std::min(m_size - pos, std::max(n, m_window));
            m_buffer.resize(size_t(want));
            m_at = pos;
            m_length = 0;
            if (!m_file.seek(pos)) {
                m_cut = true;
                return nullptr;
            }
            while (m_length < want) {
                const qint64 got = m_file.read(reinterpret_cast<char *>(m_buffer.data()) + m_length,
                                               want - m_length);
                if (got <= 0)
                    break;
                m_length += got;
            }
            // Short of what size() says is there: the file was cut shorter.
            if (m_length < want) {
                m_length = 0;
                m_cut = true;
                return nullptr;
            }
        }
        return m_buffer.data() + (pos - m_at);
    }

    // Where the window that at() last read ends.
    qint64 until() const { return m_at + m_length; }

private:
    QFile m_file;
    qint64 m_window;
    qint64 m_size = 0;
    std::vector<uchar> m_buffer;
    qint64 m_at = 0;
    qint64 m_length = 0;
    bool m_cut = false;
};

/// How long the ID3v2 tag is that starts with the 10 bytes at `h`, or 0 if
/// none does (its size is "syncsafe": 7 bits a byte).
inline qint64 id3v2Bytes(const uchar *h)
{
    if (h[0] != 'I' || h[1] != 'D' || h[2] != '3')
        return 0;
    return 10 + ((qint64(h[6] & 0x7F) << 21) | ((h[7] & 0x7F) << 14) | ((h[8] & 0x7F) << 7) | (h[9] & 0x7F))
           + ((h[5] & 0x10) ? 10 : 0);
}

} // namespace medialength
