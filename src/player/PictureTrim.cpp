#include "PictureTrim.h"

#include "player/MpvPlayer.h"
#include "playlist/MediaFiles.h"

#include <utility>

namespace {

#ifdef Q_OS_WIN
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

QString describe(const QRect &r)
{
    return QStringLiteral("%1x%2+%3+%4").arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y());
}

} // namespace

PictureTrim::PictureTrim(MpvPlayer *player, QObject *parent)
    : QObject(parent)
    , m_player(player)
{
    m_lookTimer.setSingleShot(true);
    m_lookTimer.setInterval(kLookWaitMs);
    connect(&m_lookTimer, &QTimer::timeout, this, [this] {
        if (m_state != State::Looking)
            return;
        // No answer in time (a drive that stopped answering): Fit goes on
        // with the picture as stored, now and for later presses.
        m_probe.stop();
        m_looked = true;
        m_decision = blackbars::Decision();
        m_decision.why = QStringLiteral("no answer in time");
        finishPreparing("no answer in time: no trim");
    });
    m_cropTimer.setSingleShot(true);
    m_cropTimer.setInterval(kCropWaitMs);
    connect(&m_cropTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Cropping)
            finishPreparing("mpv has not said the cropped picture's size in time");
    });

    connect(&m_probe, &BarProbe::decided, this, &PictureTrim::onDecided);
    connect(&m_probe, &BarProbe::revised, this, &PictureTrim::onRevised);
    connect(m_player, &MpvPlayer::videoSizeChanged, this, &PictureTrim::onVideoSize);
    // Another file: the look at the last one is of no more use. (Its trim
    // ended with it: MpvPlayer::setPictureTrim().)
    connect(m_player, &MpvPlayer::fileLoaded, this, [this] {
        if (m_player->fileGeneration() == m_generation)
            return;
        if (m_state != State::Idle)
            drop("another file started");
        forget();
        if (m_player->currentFile() != m_again.path)
            m_again = {};
    });
    connect(m_player, &MpvPlayer::videoSizeSettled, this, &PictureTrim::putBack);
    // The flat VR view turned on or off (MpvPlayer::setVrView()): another
    // picture, which mpv shows untrimmed. What was found was of the other
    // one; Fit looks again (with the view on, at nothing: its video-crop is
    // the view's).
    connect(m_player, &MpvPlayer::vrViewChanged, this, [this] {
        if (m_state != State::Idle)
            drop("the flat VR view was turned on or off");
        forget();
    });
    // The file ended (played to its end, stopped, failed), or the next one
    // was asked for: stop looking at it at once. Nothing more is read of a
    // file that no longer plays (it may be on a network drive), and no
    // later round changes a picture that is gone.
    connect(m_player, &MpvPlayer::endOfFile, this, [this] {
        if (m_state != State::Idle)
            drop(sameFile() ? "the file ended" : "another file was asked for");
        else
            m_probe.stop();
    });
}

bool PictureTrim::sameFile() const
{
    return m_generation != 0 && m_player->fileGeneration() == m_generation && m_player->loadSerial() == m_load
           && !m_player->isStarting();
}

void PictureTrim::forget()
{
    m_probe.stop();
    m_generation = 0;
    m_looked = false;
    m_decision = blackbars::Decision();
    m_shown = blackbars::Decision();
    m_applied = QRect();
    m_takenOff = QRect();
}

void PictureTrim::takeOff()
{
    m_again = {};
    if (trim().isNull())
        return;
    if (m_state != State::Idle)
        drop("the Fit was undone");
    const QRect crop = m_applied;
    forget();
    qInfo("Fit: showing all of the %dx%d frames again", m_frameSize.width(), m_frameSize.height());
    m_player->setPictureTrim(QRect());
    m_takenOff = crop;
}

bool PictureTrim::prepare()
{
    if (m_state != State::Idle)
        return false;   // ready() comes
    if (sameFile() && m_looked)
        return true;    // looked at before: trimmed if it has bars
    const QRect takenOff = m_takenOff;   // mpv may show that crop for a moment yet
    forget();
    m_generation = m_player->fileGeneration();
    m_load = m_player->loadSerial();
    const QString path = m_player->currentFile();
    m_frameSize = m_player->videoFrameSize();
    if (path.isEmpty() || path.contains(QLatin1String("://")) || !m_frameSize.isValid()
        || !m_player->videoSize().isValid()) {
        // A stream, or no picture: nothing to look at.
        m_looked = true;
        return true;
    }
    if (media::isKaraokePictures(path)) {
        // Karaoke pictures (CD+G) are a disc's own screen, 300x216, never a
        // film stored with bars: a lyric screen on black, the lines at the
        // same rows screen after screen, could read as bars, and Fit would
        // cut the screen down to a band of lyrics.
        qInfo("Fit: karaoke pictures: no look for bars");
        m_looked = true;
        return true;
    }
    if (m_player->isVrViewOn()) {
        // The flat view is all picture, made from a part of the frames: a
        // trim of theirs would cut what it is made from.
        qInfo("Fit: the flat VR view: no look for bars");
        m_looked = true;
        return true;
    }
    const QRect whole(QPoint(0, 0), m_frameSize);
    if ((m_player->videoCrop().isValid() && m_player->videoCrop() != whole && m_player->videoCrop() != takenOff)
        || m_player->isVideoCropSetForFile()) {
        // The file asks for a crop of its own (an MKV's PixelCrop, or one
        // its container names that the player sets as the file opens):
        // shown as that crop has it, not trimmed. Both would be mpv's
        // video-crop, and the trim, taken off, would leave the file's crop
        // off too.
        qInfo("Fit: the file crops its own picture: no look for bars");
        m_looked = true;
        return true;
    }
    m_state = State::Looking;
    m_lookTimer.start();
    qInfo("Fit: looking for black bars in the picture (frames %dx%d)", m_frameSize.width(), m_frameSize.height());
    m_probe.start(MpvPlayer::pathForMpv(path, kWindows), m_frameSize);
    return false;
}

QMargins PictureTrim::trim() const
{
    if (!m_applied.isValid() || m_player->fileGeneration() != m_generation)
        return QMargins();
    return QMargins(m_applied.left(), m_applied.top(), m_frameSize.width() - 1 - m_applied.right(),
                    m_frameSize.height() - 1 - m_applied.bottom());
}

void PictureTrim::keepForOpeningAgain()
{
    if (!trim().isNull())   // else it hasn't opened since the last time
        m_again = {m_player->currentFile(), m_shown, m_frameSize};
}

void PictureTrim::putBack()
{
    if (m_again.path.isEmpty() || m_player->isStarting() || m_player->currentFile() != m_again.path)
        return;
    const auto again = std::exchange(m_again, {});
    if (m_player->videoFrameSize() != again.frameSize || m_player->isVrViewOn())
        return;
    m_generation = m_player->fileGeneration();
    m_load = m_player->loadSerial();
    m_frameSize = again.frameSize;
    m_decision = again.shown;
    m_looked = true;
    m_sizeBefore = m_player->videoSize();
    if (!apply(again.shown))
        return;
    // A Fit pressed now waits for the picture's new size (onVideoSize()).
    m_state = State::Cropping;
    m_cropTimer.start();
}

void PictureTrim::drop(const char *why)
{
    m_lookTimer.stop();
    m_cropTimer.stop();
    m_probe.stop();
    m_state = State::Idle;
    qInfo("Fit: the look for black bars dropped, %s", why);
    emit dropped();
}

void PictureTrim::finishPreparing(const char *how)
{
    m_lookTimer.stop();
    m_cropTimer.stop();
    m_state = State::Idle;
    qInfo("Fit: picture ready (%s)", how);
    emit ready();
}

void PictureTrim::onDecided(const blackbars::Decision &decision)
{
    if (m_state != State::Looking)
        return;
    m_lookTimer.stop();
    if (!sameFile()) {
        drop("another file started");
        return;
    }
    m_decision = decision;
    m_looked = true;
    m_sizeBefore = m_player->videoSize();
    if (!apply(decision)) {
        finishPreparing("no bars to trim");
        return;
    }
    // mpv shows the next picture cropped (paused too), and says its size.
    m_state = State::Cropping;
    m_cropTimer.start();
}

void PictureTrim::onRevised(const blackbars::Decision &decision)
{
    if (!sameFile() || !m_looked)
        return;
    m_decision = decision;
    const QMargins inForce = trim();
    if (decision.frameSize == m_frameSize && !inForce.isNull() && m_shown.trim == inForce
        && blackbars::withinEdgeMargin(decision.trim, m_shown)) {
        // Only the margin cut beyond the bars would show again (an uneven
        // edge row the encoder left): the window keeps its size, so it
        // would be a thin black line on two sides. The trim stays.
        qInfo("Fit: a later frame reaches only into the %d rows or columns cut beyond the bars (trim %d,%d,%d,%d): "
              "the trim in force (%d,%d,%d,%d) stays",
              blackbars::kEdgeMargin, decision.trim.left(), decision.trim.top(), decision.trim.right(),
              decision.trim.bottom(), inForce.left(), inForce.top(), inForce.right(), inForce.bottom());
        return;
    }
    if (apply(decision)) {
        qInfo("Fit: a later frame shows picture inside the trimmed bars: the trim is now %d,%d,%d,%d",
              decision.trim.left(), decision.trim.top(), decision.trim.right(), decision.trim.bottom());
        emit trimChanged();
    }
}

bool PictureTrim::apply(const blackbars::Decision &decision)
{
    QRect crop;
    if (decision.trims() && decision.frameSize == m_frameSize && m_player->videoFrameSize() == m_frameSize) {
        crop = decision.picture();
        if (crop.width() < 2 || crop.height() < 2)
            crop = QRect();
    }
    if (crop == m_applied)
        return false;
    qInfo("Fit: showing %s of the %dx%d frames (bars: %d,%d,%d,%d)",
          crop.isValid() ? qPrintable(describe(crop)) : "all", m_frameSize.width(), m_frameSize.height(),
          decision.bars.left(), decision.bars.top(), decision.bars.right(), decision.bars.bottom());
    if (!m_player->setPictureTrim(crop)) {
        qInfo("Fit: the file's own crop stays: no trim");
        return false;
    }
    m_applied = crop;
    m_shown = crop.isValid() ? decision : blackbars::Decision();
    return true;
}

void PictureTrim::onVideoSize(const QSize &size)
{
    if (m_state == State::Idle) {
        // The file's frames changed size while trimmed (a TV recording, a
        // joined file): the trim was found in the other frames' pixels and
        // could cut this picture. Off for the rest of the file.
        const QSize frames = m_player->videoFrameSize();
        if (m_applied.isValid() && sameFile() && frames.isValid() && frames != m_frameSize) {
            qInfo("Fit: the frames are now %dx%d, the trim was for %dx%d: taken off", frames.width(),
                  frames.height(), m_frameSize.width(), m_frameSize.height());
            m_probe.stop();
            m_decision = blackbars::Decision();
            m_decision.why = QStringLiteral("frames of another size later in the file");
            m_applied = QRect();
            m_shown = blackbars::Decision();
            m_player->setPictureTrim(QRect());
            emit trimChanged();
        }
        return;
    }
    if (m_state != State::Cropping)
        return;
    if (!sameFile()) {
        drop("another file started");
        return;
    }
    // mpv may say "no picture" for a moment while its output takes the new
    // shape: wait for the new size itself.
    if (size.isValid() && size != m_sizeBefore)
        finishPreparing("trimmed");
}
