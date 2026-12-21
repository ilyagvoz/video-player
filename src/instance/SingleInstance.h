#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>
#include <optional>

class QLocalSocket;
class QLockFile;
class QThread;

namespace SingleInstanceDetail {
class Server;
}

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
/// The primary answers on a thread of its own, so a later start is answered
/// at once even while the first start is still building its window (a cold
/// start can take seconds, and Explorer starts the app once per selected
/// file). Received files reach the main thread once its event loop runs.
/// That early answer is given only for the first 30 s: a first start that
/// is stuck before its window then stops taking files. After that, and once
/// the window is up, an answer waits for the main thread, so a player that
/// is hung doesn't take files it can't play: the later start opens a window
/// of its own instead. A start that gave up never has its files played by the
/// primary too: the primary plays them only after the start confirms it
/// got the answer.
///
/// A later start hands its files only to a player run by the same user
/// account, so another account can't take them by listening first under
/// the (predictable) key.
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

    /// How long a later start waits for the running one to answer once it
    /// has reached it (default 5 s). For tests.
    void setAnswerTimeout(int ms) { m_answerMs = ms; }
    /// How long after it starts listening the primary answers before its
    /// window is up (default 30 s). Set before start(). For tests.
    void setEarlyAnswerWindow(int ms) { m_earlyAnswerMs = ms; }

    /// Primary only: whether another start's files are on their way: read
    /// from it, but not yet given out by filesReceived(), nor dropped (that
    /// start gave up or left). The window holds a batch of files from outside
    /// open meanwhile (ExternalOpen): the hand-off still needs the window's
    /// thread twice, and a busy window would otherwise end the batch first.
    /// Any thread.
    bool handOffsUnderWay() const { return m_handOffs.load() > 0; }

    QString key() const { return m_key; }
    QString lockFilePath() const;
    /// Why start() returned Standalone.
    QString errorString() const { return m_error; }

    /// Wire format (one message per connection): the line "VP2", then the
    /// files as a JSON array of strings on one line. The primary answers
    /// "OK"; the later start confirms with "ACK" and only then do the files
    /// count as delivered (a start that gave up sends no "ACK", and its files
    /// are dropped by the primary). "VP1" (no confirmation; the files count
    /// on "OK") is still read, from a start of an older version. Public for
    /// tests.
    static QByteArray encode(const QStringList &files);
    /// The files of a complete message, or nothing if it isn't one yet.
    /// `complete` is set when `data` holds a whole message, valid or not;
    /// `confirms` (if given) whether its sender confirms with "ACK" (VP2).
    static std::optional<QStringList> decode(const QByteArray &data, bool *complete, bool *confirms = nullptr);

signals:
    /// Primary only: another start sent these files (maybe none). Files that
    /// arrive before anything is connected are kept and sent once something
    /// is.
    void filesReceived(const QStringList &files);

protected:
    void connectNotify(const QMetaMethod &signal) override;

private:
    friend class SingleInstanceDetail::Server;
    void received(const QStringList &files);
    void emitPending();
    enum class Send { NotRunning, Delivered, NoAnswer, OtherAccount, UnknownAccount };
    Send sendTo(const QStringList &files);
    bool listen();
    void stopServer();

    QString m_key;
    QString m_error;
    int m_answerMs = 5000;
    int m_earlyAnswerMs = 30000;
    std::unique_ptr<QLockFile> m_lock;
    QThread *m_thread = nullptr;
    SingleInstanceDetail::Server *m_server = nullptr;   // lives on m_thread
    QList<QStringList> m_pending;   // received before anything listened
    std::atomic<int> m_handOffs{0};  // handOffsUnderWay()
};
