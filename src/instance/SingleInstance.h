#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

class QLocalServer;
class QLocalSocket;
class QLockFile;

/// One window for all opens: the first start of the app becomes the
/// "primary" instance and listens on a local socket (a named pipe on
/// Windows); a later start (a double-click in Explorer or Finder, "Open
/// with", or the command line) hands its files to it and exits, so they play
/// in the window that is already open.
///
/// Who is primary is decided by a lock file, not by the socket: on Windows
/// two programs can listen on one pipe name, and on Linux and macOS a socket
/// file can be left behind by a crash. The lock file names the process that
/// holds it; one left by a process that no longer runs is stale and is taken
/// over (QLockFile does that check), and the primary then removes any
/// leftover socket before it listens. So a crash never blocks the next
/// start.
///
/// The key names both the lock and the socket. defaultKey() is one per user
/// account; tests use their own, so they never reach a player the user has
/// open.
class SingleInstance : public QObject
{
    Q_OBJECT
public:
    enum class Role {
        Primary,      ///< this start owns the window; filesReceived() brings others' files
        Sent,         ///< the files went to the running window: this start should exit
        Standalone,   ///< neither (no lock possible, or the running one doesn't answer): open a window anyway
    };

    explicit SingleInstance(const QString &key, QObject *parent = nullptr);
    ~SingleInstance() override;

    /// "VideoPlayer-" and a hash of the user account (name, home folder,
    /// and user id on Linux and macOS): one instance per account, also where
    /// several accounts share /tmp or a named-pipe namespace.
    static QString defaultKey();

    /// Becomes the primary instance, or hands `files` to the one that runs
    /// (in order; an empty list just brings its window to the front). Waits
    /// up to `timeoutMs` for an instance that is still starting. Blocks;
    /// call it once, before the window is made.
    Role start(const QStringList &files, int timeoutMs = 5000);

    QString key() const { return m_key; }
    QString lockFilePath() const;
    /// Why start() returned Standalone.
    QString errorString() const { return m_error; }

    /// Wire format (one message per connection): the line "VP1", then the
    /// files as a JSON array of strings on one line. The primary answers
    /// "OK". Public for tests.
    static QByteArray encode(const QStringList &files);
    /// The files of a complete message, or nothing if it isn't one yet.
    /// `complete` is set when `data` holds a whole message, valid or not.
    static std::optional<QStringList> decode(const QByteArray &data, bool *complete);

signals:
    /// Primary only: another start sent these files (maybe none).
    void filesReceived(const QStringList &files);

private:
    enum class Send { NotRunning, Delivered, NoAnswer };
    Send sendTo(const QStringList &files);
    bool listen();
    void onNewConnection();

    QString m_key;
    QString m_error;
    std::unique_ptr<QLockFile> m_lock;
    QLocalServer *m_server = nullptr;
};
