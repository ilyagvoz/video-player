#pragma once

// For tests of what happens when mpv's reports come late, as on a busy
// computer: holds the test's thread until mpv plays a file, without reading
// mpv's reports meanwhile; or holds mpv itself before it starts the next
// file, while the window reads what mpv reported before.

#include "player/MpvPlayer.h"

#include <mpv/client.h>

#include <algorithm>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QString>
#include <QThread>

namespace holdmpv {

/// True if `reported`, a file's name as mpv gives it back, and `asked`, the
/// name the test gave mpv, are the same file. mpv on Windows gives the name
/// back rewritten: whole, with backslashes (C:\..., or Z:\... under Wine),
/// so the two strings can differ for the same file.
inline bool sameFile(const QString &reported, const QString &asked)
{
    if (reported.isEmpty() || asked.isEmpty())
        return false;
    if (reported == asked)
        return true;
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    // On Linux and macOS a backslash is part of a name, and stays.
    const QFileInfo a(QDir::fromNativeSeparators(reported));
    const QFileInfo b(QDir::fromNativeSeparators(asked));
    const QString realA = a.canonicalFilePath();
    const QString realB = b.canonicalFilePath();
    if (!realA.isEmpty() && !realB.isEmpty())
        return realA.compare(realB, cs) == 0;
    return QDir::cleanPath(a.absoluteFilePath()).compare(QDir::cleanPath(b.absoluteFilePath()), cs) == 0;
}

/// Holds this thread, without reading the player's reports, until mpv plays
/// `path`. Its "file loaded" and its new state (not idle, not at the end)
/// then wait unread together. mpv sends changes of its state only once all
/// its other reports are read, so the state comes after "file loaded"; on a
/// busy computer that can be some time after. True if mpv got there within
/// `ms`.
///
/// mpv starts playing only once the player has read its reports once: let
/// the event loop run after making the player, before the file is loaded.
inline bool untilPlaying(MpvPlayer &player, const QString &path, int ms = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms) {
        // mpv knows the time from the moment it reports the file loaded;
        // the file's name first, so the time is not the last file's.
        if (sameFile(player.getMpvProperty(QStringLiteral("path")).toString(), path)
            && player.getMpvProperty(QStringLiteral("time-pos")).isValid())
            return true;
        QThread::msleep(2);
    }
    return false;
}

/// Holds this thread, without reading the player's reports, until mpv has
/// stopped and is idle: its reports of that then wait unread. True if mpv
/// got there within `ms`.
inline bool untilIdle(MpvPlayer &player, int ms = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms) {
        if (player.getMpvProperty(QStringLiteral("idle-active")).toBool())
            return true;
        QThread::msleep(2);
    }
    return false;
}

/// Holds this thread, without reading the player's reports, until mpv is
/// (`seeking` true) or is no longer (false) busy with a seek or with a
/// file's first picture (mpv's "seeking": from a seek, or a file's start,
/// until its picture is there and its playback-restart is sent). The
/// restart then waits unread. True if mpv got there within `ms`.
inline bool untilSeeking(MpvPlayer &player, bool seeking, int ms = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms) {
        const QVariant v = player.getMpvProperty(QStringLiteral("seeking"));
        if (v.isValid() && v.toBool() == seeking)
            return true;
        QThread::msleep(1);
    }
    return false;
}

/// Holds this thread, without reading the player's reports, until mpv
/// holds the file at its end (its "eof-reached"; only with
/// MpvPlayer::setHoldAtEnd(true)). Whatever mpv reported before then waits
/// unread. True if mpv got there within `ms`.
inline bool untilEnd(MpvPlayer &player, int ms = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms) {
        if (player.getMpvProperty(QStringLiteral("eof-reached")).toBool())
            return true;
        QThread::msleep(2);
    }
    return false;
}

/// Watches mpv's time (its time-pos) on an mpv client of its own, as the
/// player watches it on its own. mpv reports a change to every client in
/// one go, the player's first (made first): once gone() is true, mpv's
/// report that the time is gone waits for the player too, or has been read.
class TimeWatch
{
public:
    explicit TimeWatch(MpvPlayer &player)
        : m_client(mpv_create_client(player.handle(), "test-time"))
    {
        if (m_client)
            mpv_observe_property(m_client, 0, "time-pos", MPV_FORMAT_DOUBLE);
    }
    ~TimeWatch()
    {
        if (m_client)
            mpv_destroy(m_client);
    }
    TimeWatch(const TimeWatch &) = delete;
    TimeWatch &operator=(const TimeWatch &) = delete;

    /// mpv's last report says the time is gone (none read yet: false).
    bool gone()
    {
        while (m_client) {
            const mpv_event *event = mpv_wait_event(m_client, 0);
            if (event->event_id == MPV_EVENT_NONE)
                break;
            if (event->event_id == MPV_EVENT_PROPERTY_CHANGE)
                m_gone = static_cast<const mpv_event_property *>(event->data)->format == MPV_FORMAT_NONE;
        }
        return m_gone;
    }

    /// Holds this thread, without reading the player's reports, until mpv
    /// reports a time later than `than` (the player's place, as it last
    /// read it) and later than any it had reported when this began. That
    /// report came while this thread held, so it waits for the player too,
    /// unread: the player is behind mpv, as on a busy computer. True if mpv
    /// got there within `ms`.
    bool untilNewTimeAfter(double than, int ms = 5000)
    {
        auto read = [this](double timeout, double *time) {
            const mpv_event *event = mpv_wait_event(m_client, timeout);
            if (event->event_id == MPV_EVENT_NONE)
                return false;
            if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
                const auto *prop = static_cast<const mpv_event_property *>(event->data);
                m_gone = prop->format == MPV_FORMAT_NONE;
                if (prop->format == MPV_FORMAT_DOUBLE)
                    *time = *static_cast<const double *>(prop->data);
            }
            return true;
        };
        if (!m_client)
            return false;
        double known = than;
        double time = than;
        while (read(0, &time))   // what mpv had reported already
            known = std::max(known, time);
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < ms) {
            time = known;
            read(0.05, &time);
            if (time > known)
                return true;
        }
        return false;
    }

private:
    mpv_handle *m_client;
    bool m_gone = false;
};

/// Holds mpv before it starts the next file it is asked for, as a busy
/// computer can: the file waits, not started, until release() or the end
/// of this object. Meanwhile the window reads what mpv reported before
/// (a file stopped, mpv idle), as it would on a busy computer.
///
/// With `hook` "on_load", mpv holds a moment later: it has reported that
/// the file starts, and waits before it opens it.
class BeforeNextFile
{
public:
    explicit BeforeNextFile(MpvPlayer &player, const char *hook = "on_before_start_file")
        : m_client(mpv_create_client(player.handle(), "test-hold"))
    {
        if (m_client)
            mpv_hook_add(m_client, 0, hook, 0);
    }
    ~BeforeNextFile() { release(); }
    BeforeNextFile(const BeforeNextFile &) = delete;
    BeforeNextFile &operator=(const BeforeNextFile &) = delete;

    /// Holds this thread, without reading the player's reports, until mpv
    /// waits here with the next file. True if it did within `ms`.
    bool reached(int ms = 10000)
    {
        QElapsedTimer clock;
        clock.start();
        while (m_client && !m_held && clock.elapsed() < ms) {
            const mpv_event *event = mpv_wait_event(m_client, 0.05);
            if (event->event_id == MPV_EVENT_HOOK)
                m_held = static_cast<const mpv_event_hook *>(event->data)->id;
        }
        return m_held != 0;
    }

    /// mpv goes on, with this file and every later one.
    void release()
    {
        if (!m_client)
            return;
        if (m_held)
            mpv_hook_continue(m_client, m_held);
        mpv_destroy(m_client);
        m_client = nullptr;
        m_held = 0;
    }

private:
    mpv_handle *m_client;
    uint64_t m_held = 0;   // the hook mpv waits on
};

} // namespace holdmpv
