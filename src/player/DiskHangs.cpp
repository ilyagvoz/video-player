#include "player/DiskHangs.h"

#include "player/CloudFiles.h"
#include "player/DiskLooks.h"
#include "player/MpvPlayer.h"

#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>

namespace {

constexpr int kLookMs = 250;

// A film that stands still this long is asked after: longer than a skip
// takes, or a picture in a slow film.
constexpr int kStillMs = 1000;
int g_stillMs = kStillMs;

// A disk that gives nothing of a small read for this long hangs. A busy
// computer, or a disk that wakes, may take a second or two over one.
constexpr int kSilentMs = 3000;
int g_silentMs = kSilentMs;

// It answered, and the film still stands: asked again after this.
constexpr int kAgainMs = 2000;

constexpr qint64 kLookBytes = 4096;
constexpr int kReads = 2;

} // namespace

DiskHangs::DiskHangs(MpvPlayer *player)
    : QObject(player)
    , m_player(player)
    , m_timer(new QTimer(this))
{
    m_timer->setInterval(kLookMs);
    connect(m_timer, &QTimer::timeout, this, &DiskHangs::look);
    // Paused and landed, it owes nothing, and no timer runs (look()).
    connect(player, &MpvPlayer::pausedChanged, this, &DiskHangs::wake);
    connect(player, &MpvPlayer::positionChanged, this, &DiskHangs::wake);
}

DiskHangs *DiskHangs::of(MpvPlayer *player)
{
    DiskHangs *hangs = player->findChild<DiskHangs *>(QString(), Qt::FindDirectChildrenOnly);
    return hangs ? hangs : new DiskHangs(player);
}

void DiskHangs::setTimesForTests(int stillMs, int silentMs)
{
    g_stillMs = stillMs;
    g_silentMs = silentMs;
}

void DiskHangs::asked(const QString &path)
{
    over();
    // Of a link, no disk can be asked.
    m_path = path.contains(QLatin1String("://")) ? QString() : path;
    m_opened = false;
    m_place = -1;
    m_still.start();
    wake();
}

void DiskHangs::opened()
{
    m_opened = true;
}

void DiskHangs::over()
{
    m_path.clear();
    m_timer->stop();
    movesOn();
}

void DiskHangs::wake()
{
    if (m_path.isEmpty() || m_timer->isActive())
        return;
    m_still.start();
    m_timer->start();
}

void DiskHangs::movesOn()
{
    m_look.reset();   // a read still waiting ends unheard
    m_still.start();
    if (std::exchange(m_said, false))
        emit hangOver();
}

void DiskHangs::look()
{
    const bool seeking = m_player->isSeeking();
    if (m_opened && !seeking
        && (m_player->isPauseAsked() || m_player->isAtEnd() || m_player->isWaitingForDownload())) {
        m_timer->stop();
        movesOn();
        return;
    }
    // While a skip runs, the place is where it goes, and says nothing.
    if (const double place = m_player->shownPosition(); m_opened && !seeking && place != m_place) {
        m_place = place;
        movesOn();
        return;
    }
    if (!m_look) {
        if (g_stillMs < 0 || m_still.elapsed() < g_stillMs)
            return;
        const double length = m_player->duration();
        m_look = startLook(m_path, m_opened && length > 0 ? std::clamp(m_player->position() / length, 0.0, 1.0) : 0.0);
        m_steps = 0;
        m_silent.start();
        return;
    }
    if (const int steps = m_look->steps; steps != m_steps) {
        m_steps = steps;
        m_silent.start();
        if (std::exchange(m_said, false))
            emit hangOver();
    }
    if (m_look->done) {
        if (m_silent.elapsed() >= kAgainMs)
            m_look.reset();
        return;
    }
    if (!m_said && m_silent.elapsed() >= g_silentMs) {
        m_said = true;
        qWarning("The disk of %s doesn't answer", qPrintable(QFileInfo(m_path).fileName()));
        emit hangs(m_path, m_player->position(), m_opened);
    }
}

std::shared_ptr<DiskHangs::Look> DiskHangs::startLook(const QString &path, double from)
{
    auto look = std::make_shared<Look>();
    // Counted until it ends: the app's end doesn't wait for it (DiskLooks.h).
    disklooks::start(disklooks::kHangingName, [look, path, from] {
        // (A read of a file that is only in the cloud waits for all of it to
        // come; and of a pipe, it would take what mpv is to read.)
        if (!cloudfiles::isCloudOnly(path) && QFileInfo(path).isFile()) {
            ++look->steps;
            QFile file(path);
            if (file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
                ++look->steps;
                // Somewhere still to be played: what was, the system may
                // give from memory, with no word from the disk.
                const auto first = qint64(from * double(file.size()));
                const qint64 left = std::max<qint64>(1, file.size() - first);
                char bytes[kLookBytes];
                for (int i = 0; i < kReads; ++i) {
                    if (file.seek(first + QRandomGenerator::global()->bounded(left)))
                        file.read(bytes, sizeof bytes);
                    ++look->steps;
                }
            }
        }
        look->done = true;
    });
    return look;
}
