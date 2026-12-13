// CloudFiles.h on Windows: has a file that is only in the cloud (OneDrive's
// "online-only", or another sync app's placeholder) fetched, and reads how
// far it has come.
//
// Windows fetches such a file when a program reads it, and the read waits
// until its part has come (all of the file, as OneDrive does it). So a
// thread of its own opens the file and reads it through, stopping as soon
// as the file is no longer only in the cloud. That is the whole fetch:
// Windows' cloud files API (cfapi.h, CfHydratePlaceholder()) would do the
// same with a handle opened the same way, and isn't in every toolchain that
// builds this (llvm-mingw, scripts/wine).
//
// How far it has come: a placeholder is a sparse file, and what has come is
// written into it, so the space it takes on the disk
// (GetCompressedFileSizeW(), which reads no contents) grows from 0 to its
// size; past what the thread has read, if that is more. Not known (-1) for
// a file that isn't sparse.
#include "CloudFiles.h"

#include "WindowsPaths.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cloudfiles {

namespace {

/// What the reading thread and the window share: it lives until both are
/// done with it.
struct Fetch
{
    std::wstring name;     // as CreateFileW takes it
    qint64 size = -1;      // the file's whole size; -1 if not known
    bool sparse = false;   // what it takes on the disk tells how far it is
    std::atomic<qint64> read{0};
    std::atomic<bool> stop{false};
    std::mutex mutex;
    QString error;         // why it couldn't be read (mutex)

    void fail(const QString &why)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        error = why;
    }

    /// Windows' words for error `code`.
    void fail(DWORD code)
    {
        wchar_t *text = nullptr;
        const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                                           | FORMAT_MESSAGE_IGNORE_INSERTS,
                                       nullptr, code, 0, reinterpret_cast<wchar_t *>(&text), 0, nullptr);
        QString why = n && text ? QString::fromWCharArray(text, int(n)).trimmed() : QString();
        if (text)
            LocalFree(text);
        if (why.endsWith(QLatin1Char('.')))
            why.chop(1);
        fail(why.isEmpty() ? QStringLiteral("error %1").arg(code) : why);
    }

    bool stillInCloud() const
    {
        const DWORD attributes = GetFileAttributesW(name.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && windows::attributesSayCloudOnly(attributes);
    }
};

DWORD WINAPI readThrough(void *arg)
{
    const std::unique_ptr<std::shared_ptr<Fetch>> owner(static_cast<std::shared_ptr<Fetch> *>(arg));
    Fetch &fetch = **owner;
    if (fetch.stop)
        return 0;   // let go before it began
    const HANDLE file = CreateFileW(fetch.name.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code != ERROR_OPERATION_ABORTED && !fetch.stop)
            fetch.fail(code);
        return 0;
    }
    std::vector<char> buffer(1 << 20);
    while (!fetch.stop) {
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), DWORD(buffer.size()), &got, nullptr)) {
            const DWORD code = GetLastError();
            if (code != ERROR_OPERATION_ABORTED && !fetch.stop)
                fetch.fail(code);
            break;
        }
        if (got == 0) {
            // All of it was read. Windows takes the mark away once it is
            // all here: if it is still there a moment later, the window
            // would wait for ever, so this is a download that failed.
            for (int look = 0; look < 20 && fetch.stillInCloud() && !fetch.stop; ++look)
                Sleep(100);
            if (fetch.stillInCloud() && !fetch.stop)
                fetch.fail(QStringLiteral("Windows still marks it as only in the cloud"));
            break;
        }
        fetch.read += got;
        // All of it may have come with this read: then the rest needn't be
        // read from the disk.
        if (!fetch.stillInCloud())
            break;
    }
    CloseHandle(file);
    return 0;
}

/// Ends the reading thread `arg` (its handle), on a thread of its own so the
/// window never waits: cancels its read until it has ended. One cancel
/// alone can miss: CancelSynchronousIo() ends only a read already waiting,
/// and the thread may be between its look at `stop` and its next read.
DWORD WINAPI cancelUntilEnded(void *arg)
{
    const HANDLE reader = static_cast<HANDLE>(arg);
    while (WaitForSingleObject(reader, 0) == WAIT_TIMEOUT) {
        CancelSynchronousIo(reader);
        WaitForSingleObject(reader, 50);
    }
    CloseHandle(reader);
    return 0;
}

} // namespace

struct Download::Native
{
    std::shared_ptr<Fetch> fetch;
    HANDLE thread = nullptr;

    ~Native()
    {
        fetch->stop = true;
        if (!thread)
            return;
        // Ends the read that waits for the cloud: Windows tells OneDrive to
        // stop. The reading thread keeps what it shares until it ends.
        if (WaitForSingleObject(thread, 0) == WAIT_OBJECT_0
            || !QueueUserWorkItem(&cancelUntilEnded, thread, WT_EXECUTELONGFUNCTION)) {
            CancelSynchronousIo(thread);
            CloseHandle(thread);
        }
    }
};

Download::~Download() = default;

std::shared_ptr<Download::Native> Download::startNative(const QString &path)
{
    auto native = std::make_shared<Native>();
    native->fetch = std::make_shared<Fetch>();
    Fetch &fetch = *native->fetch;
    QString name = path;
    name.replace(QLatin1Char('/'), QLatin1Char('\\'));
    fetch.name = windowspaths::longPathForm(name).toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (GetFileAttributesExW(fetch.name.c_str(), GetFileExInfoStandard, &data)) {
        fetch.size = (qint64(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        fetch.sparse = (data.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE) != 0;
    }
    auto *arg = new std::shared_ptr<Fetch>(native->fetch);
    native->thread = CreateThread(nullptr, 0, &readThrough, arg, 0, nullptr);
    if (!native->thread) {
        delete arg;
        fetch.fail(GetLastError());
    }
    return native;
}

double Download::nativeFraction(const Native &native)
{
    const Fetch &fetch = *native.fetch;
    if (fetch.size <= 0)
        return -1;
    qint64 here = fetch.read;
    if (fetch.sparse) {
        DWORD high = 0;
        const DWORD low = GetCompressedFileSizeW(fetch.name.c_str(), &high);
        if (low != INVALID_FILE_SIZE || GetLastError() == NO_ERROR)
            here = std::max(here, (qint64(high) << 32) | low);
    } else if (here == 0) {
        return -1;   // nothing to tell by until the first read comes
    }
    return std::clamp(double(here) / double(fetch.size), 0.0, 1.0);
}

QString Download::nativeError(const Native &native)
{
    Fetch &fetch = *native.fetch;
    const std::lock_guard<std::mutex> lock(fetch.mutex);
    return fetch.error;
}

} // namespace cloudfiles
