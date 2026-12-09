#include "power/KeepAwake.h"

#include "player/MpvPlayer.h"

#include <QVariantMap>

KeepAwake::KeepAwake(MpvPlayer *player, std::unique_ptr<keepawake::Backend> backend, QObject *parent)
    : QObject(parent)
    , m_player(player)
    , m_backend(std::move(backend))
{
    if (!m_backend) {
        m_backend = keepawake::systemBackend();
        qInfo("Screen kept on while a video plays by: %s", keepawake::systemBackendName());
    }
    if (!m_player)
        return;
    connect(m_player, &MpvPlayer::pausedChanged, this, &KeepAwake::update);
    connect(m_player, &MpvPlayer::idleChanged, this, [this](bool idle) {
        if (idle)
            m_movingPicture = false;
        update();
    });
    connect(m_player, &MpvPlayer::videoSizeSettled, this, [this] {
        readPicture();
        update();
    });
    // The picture can go while a file plays (the window's video output
    // fails, and it plays on as sound alone).
    connect(m_player, &MpvPlayer::videoSizeChanged, this, [this] {
        if (m_player && m_player->isVideoSizeSettled()) {
            readPicture();
            update();
        }
    });
    connect(m_player, &MpvPlayer::fileLoaded, this, &KeepAwake::update);
    connect(m_player, &MpvPlayer::endOfFile, this, &KeepAwake::update);
    connect(m_player, &MpvPlayer::reachedEnd, this, &KeepAwake::update);
    connect(m_player, &MpvPlayer::loadFailed, this, &KeepAwake::update);
    // The player goes first (a window's children go in the order they were
    // made): let go then, as nothing plays any more.
    connect(m_player, &QObject::destroyed, this, [this] {
        m_player = nullptr;   // only its QObject part is left now
        m_movingPicture = false;
        update();
    });
    if (m_player->isVideoSizeSettled())
        readPicture();
    update();
}

KeepAwake::~KeepAwake()
{
    shutDown();
}

void KeepAwake::shutDown()
{
    m_shutDown = true;
    update();
}

keepawake::PlayState KeepAwake::state() const
{
    keepawake::PlayState s;
    if (!m_player)
        return s;
    s.loaded = !m_player->isIdle();
    s.paused = m_player->isPaused();
    s.movingPicture = m_movingPicture;
    return s;
}

void KeepAwake::readPicture()
{
    if (!m_player)
        return;
    // No video track (a song), or a still one (a song's cover, an image),
    // as mpv shows it now: no picture that moves.
    const QVariantMap video = m_player->getMpvProperty(QStringLiteral("current-tracks/video")).toMap();
    m_movingPicture = m_player->videoSize().isValid() && !video.isEmpty()
                      && !video.value(QStringLiteral("albumart")).toBool()
                      && !video.value(QStringLiteral("image")).toBool();
}

void KeepAwake::update()
{
    const bool want = !m_shutDown && keepawake::wanted(state());
    if (want == m_held)
        return;
    m_held = want;
    if (want)
        m_backend->hold();
    else
        m_backend->release();
    qInfo(want ? "Screen kept on: a video plays" : "Screen may sleep again");
    emit heldChanged(want);
}
