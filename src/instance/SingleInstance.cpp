#include "SingleInstance.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMetaMethod>
#include <QPointer>
#include <QThread>
#include <QTimer>

#include <atomic>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_UNIX
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {

const QByteArray kMagic = QByteArrayLiteral("VP2");
const QByteArray kMagicV1 = QByteArrayLiteral("VP1");   // older versions: no "ACK"
const QByteArray kAnswer = QByteArrayLiteral("OK\n");
const QByteArray kConfirm = QByteArrayLiteral("ACK\n");
constexpr qsizetype kMaxMessage = 8 * 1024 * 1024;   // thousands of paths; more is not a real start
constexpr int kConnectMs = 1000;
// A connection that hasn't finished by then is dropped. Well above what a
// start may take (up to 5 s to send and 5 s for the answer, then "ACK"), so a
// start that confirms is never cut off after it was told "OK".
constexpr int kServerKeepsMs = 30000;
constexpr int kAfterConfirmMs = 1000;

#ifdef Q_OS_WIN
// The user account (SID) a process runs as, as bytes.
QByteArray processUser(HANDLE process)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    QByteArray buffer(qsizetype(size), '\0');
    QByteArray sid;
    if (size > 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        PSID user = reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid;
        if (IsValidSid(user))
            sid = QByteArray(static_cast<const char *>(user), qsizetype(GetLengthSid(user)));
    }
    CloseHandle(token);
    return sid;
}
#endif

enum class Account { Same, Other, Unknown };

// Whether whoever listens at the other end of `socket` runs as this user
// account. The key is predictable, so another account could listen under it
// first (named pipes are machine-wide on Windows; /tmp is shared on Linux)
// and receive the paths this user opens. Unknown when the system won't say
// (on Windows, a player started with "Run as administrator" hides its
// account from a normal start): no files go there either.
Account accountOf(QLocalSocket &socket)
{
#if defined(Q_OS_WIN)
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(socket.socketDescriptor()), &pid))
        return Account::Unknown;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return Account::Unknown;
    const QByteArray theirs = processUser(process);
    CloseHandle(process);
    if (theirs.isEmpty())
        return Account::Unknown;
    return theirs == processUser(GetCurrentProcess()) ? Account::Same : Account::Other;
#elif defined(Q_OS_LINUX)
    struct ucred cred {};
    socklen_t length = sizeof(cred);
    if (::getsockopt(int(socket.socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &cred, &length) != 0)
        return Account::Unknown;
    return cred.uid == ::geteuid() ? Account::Same : Account::Other;
#elif defined(Q_OS_UNIX)
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(int(socket.socketDescriptor()), &uid, &gid) != 0)
        return Account::Unknown;
    return uid == ::geteuid() ? Account::Same : Account::Other;
#else
    Q_UNUSED(socket);
    return Account::Same;
#endif
}

} // namespace

namespace SingleInstanceDetail {

/// The primary's listening end, on a thread of its own so it answers while
/// the main thread is still building the window. No Q_OBJECT: it only uses
/// functor connections.
class Server : public QObject
{
public:
    explicit Server(SingleInstance *owner)
        : m_owner(owner)
    {
    }

    /// Set (from the main thread) once the main thread's event loop runs.
    /// Before that, and only within `earlyAnswerMs` of listening, a start is
    /// answered from here at once; otherwise only when the main thread is
    /// free to take the files.
    std::atomic<bool> mainLoopRunning{false};

    bool listen(const QString &key, int earlyAnswerMs, QString *error)
    {
        m_earlyAnswerMs = earlyAnswerMs;
        m_sinceListen.start();
        // We hold the lock, so nobody else listens: anything at this name is
        // left over from a crash (a socket file on Linux and macOS).
        QLocalServer::removeServer(key);
        m_server = new QLocalServer(this);
        m_server->setSocketOptions(QLocalServer::UserAccessOption);
        // Connected before listen(): on Windows, listen() makes the pipe's
        // instances one by one and, before it returns, takes up the starts
        // that connected meanwhile, telling of them (newConnection) then.
        // Connected after, nothing answered those starts until another one
        // came; if none did, each waited 5 s and opened a window of its own
        // (under Wine, where listen() can take 0.1-0.4 s on a busy machine,
        // about 1 run in 20 of racingStartsEndUpInOneWindow).
        connect(m_server, &QLocalServer::newConnection, this, [this] { onNewConnection(); });
        if (!m_server->listen(key)) {
            *error = m_server->errorString();
            return false;
        }
        return true;
    }

private:
    enum class State { Reading, WaitingForMain, WaitingForConfirm, Done };
    struct Connection {
        QLocalSocket *socket = nullptr;
        QByteArray buffer;
        QStringList files;
        bool confirms = false;
        bool underWay = false;   // counted in handOffsUnderWay(): its files are read
        State state = State::Reading;
    };

    void onNewConnection()
    {
        while (QLocalSocket *socket = m_server->nextPendingConnection()) {
            const quint64 id = ++m_lastId;
            Connection connection;
            connection.socket = socket;
            m_connections.insert(id, connection);
            // A start that gives up (or never sends) leaves: its files are
            // dropped here, unless it had confirmed them.
            connect(socket, &QLocalSocket::disconnected, this, [this, id] {
                const auto it = m_connections.find(id);
                if (it == m_connections.end())
                    return;
                // Gone before its files were given out: none are coming.
                if (it->underWay && it->state != State::Done)
                    --m_owner->m_handOffs;
                it->socket->deleteLater();
                m_connections.erase(it);
            });
            QTimer::singleShot(kServerKeepsMs, socket, [socket] { socket->abort(); });
            connect(socket, &QLocalSocket::readyRead, this, [this, id] { onReadyRead(id); });
            // A start that connected before this end was ready may have
            // written already, and that readyRead came before the connect
            // above (seen with Windows pipes under Wine): read it now.
            if (socket->bytesAvailable() > 0)
                QMetaObject::invokeMethod(this, [this, id] { onReadyRead(id); }, Qt::QueuedConnection);
        }
    }

    // Each socket->abort(), disconnectFromServer() or failed write below can
    // remove the connection at once (disconnected): nothing touches it
    // afterwards.
    void onReadyRead(quint64 id)
    {
        const auto it = m_connections.find(id);
        if (it == m_connections.end())
            return;
        Connection &c = *it;
        QLocalSocket *socket = c.socket;
        const QByteArray bytes = socket->readAll();
        if (bytes.isEmpty())
            return;   // nothing new (Windows' pipe reader can say so)
        c.buffer += bytes;
        switch (c.state) {
        case State::Reading: {
            bool complete = false;
            bool confirms = false;
            const std::optional<QStringList> files = SingleInstance::decode(c.buffer, &complete, &confirms);
            if (!complete) {
                if (c.buffer.size() > kMaxMessage)
                    socket->abort();
                return;
            }
            if (!files) {
                socket->abort();
                return;
            }
            c.buffer.clear();
            c.files = *files;
            c.confirms = confirms;
            // From here until the main thread has them (deliver()) or the
            // start leaves, the window keeps its batch of files open.
            c.underWay = true;
            ++m_owner->m_handOffs;
            if (!mainLoopRunning && m_sinceListen.elapsed() < m_earlyAnswerMs) {
                answer(id);   // still starting: the files wait for the window
                return;
            }
            // Running, or a start that is taking too long to be believed
            // (stuck before its window): answer only once the main thread is
            // free to take the files, so a hung player doesn't take what it
            // can't play, and the start opens a window of its own.
            c.state = State::WaitingForMain;
            QPointer<Server> self(this);
            QMetaObject::invokeMethod(
                m_owner,
                [self, id] {
                    if (self)
                        QMetaObject::invokeMethod(self.data(), [self, id] { self->answer(id); }, Qt::QueuedConnection);
                },
                Qt::QueuedConnection);
            return;
        }
        case State::WaitingForConfirm:
            if (!c.buffer.contains('\n')) {
                if (c.buffer.size() > kConfirm.size())
                    socket->abort();
                return;
            }
            if (c.buffer != kConfirm) {
                socket->abort();
                return;
            }
            c.state = State::Done;
            deliver(c.files);
            socket->disconnectFromServer();
            return;
        case State::WaitingForMain:
        case State::Done:
            socket->abort();   // a start says nothing more until answered
            return;
        }
    }

    void answer(quint64 id)
    {
        const auto it = m_connections.find(id);
        if (it == m_connections.end())
            return;   // the start gave up meanwhile: it opens its own window
        if (it->state != State::Reading && it->state != State::WaitingForMain)
            return;
        // A write to a start that has just left fails and aborts the socket,
        // which removes the connection: look it up again afterwards.
        QLocalSocket *socket = it->socket;
        if (socket->write(kAnswer) < 0) {
            socket->abort();   // the start then gives up and opens its own window
            return;
        }
        socket->flush();
        const auto after = m_connections.find(id);
        if (after == m_connections.end())
            return;   // it left without the answer: it opens its own window
        Connection &c = *after;
        if (c.confirms) {
            c.state = State::WaitingForConfirm;
            return;
        }
        c.state = State::Done;   // an older start: the answer is enough
        deliver(c.files);
        socket->disconnectFromServer();
    }

    // To the main thread, in order; it gets them once its event loop runs.
    // They stop counting as under way only there, as they are given out, so
    // the window never sees a moment with neither.
    void deliver(const QStringList &files)
    {
        SingleInstance *owner = m_owner;
        QMetaObject::invokeMethod(
            owner,
            [owner, files] {
                --owner->m_handOffs;
                owner->received(files);
            },
            Qt::QueuedConnection);
    }

    SingleInstance *m_owner;
    QLocalServer *m_server = nullptr;
    QElapsedTimer m_sinceListen;
    int m_earlyAnswerMs = 0;
    QHash<quint64, Connection> m_connections;
    quint64 m_lastId = 0;
};

} // namespace SingleInstanceDetail

using SingleInstanceDetail::Server;

SingleInstance::SingleInstance(const QString &key, QObject *parent)
    : QObject(parent)
    , m_key(key)
{
}

SingleInstance::~SingleInstance()
{
    stopServer();   // removes the socket file on Linux and macOS
    // m_lock unlocks (deletes the lock file) as it goes.
}

void SingleInstance::stopServer()
{
    if (!m_thread)
        return;
    if (m_server) {
        Server *server = m_server;
        QMetaObject::invokeMethod(server, [server] { delete server; }, Qt::BlockingQueuedConnection);
        m_server = nullptr;
    }
    m_thread->quit();
    m_thread->wait();
    delete m_thread;
    m_thread = nullptr;
}

QString SingleInstance::defaultKey()
{
    // Who this is: the user name, the home folder and, on Linux and macOS,
    // the user id, which is there even where the environment names nobody
    // (some containers), so two accounts never share a key.
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = qEnvironmentVariable("USERNAME");
    user += QLatin1Char('\n') + QDir::homePath();
#ifdef Q_OS_UNIX
    user += QLatin1Char('\n') + QString::number(::getuid());
#endif
    const QByteArray hash = QCryptographicHash::hash(user.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("VideoPlayer-") + QString::fromLatin1(hash.left(16));
}

QString SingleInstance::lockFilePath() const
{
    return QDir(QDir::tempPath()).filePath(m_key + QStringLiteral(".lock"));
}

QByteArray SingleInstance::encode(const QStringList &files)
{
    return kMagic + '\n'
           + QJsonDocument(QJsonArray::fromStringList(files)).toJson(QJsonDocument::Compact) + '\n';
}

std::optional<QStringList> SingleInstance::decode(const QByteArray &data, bool *complete, bool *confirms)
{
    *complete = false;
    if (confirms)
        *confirms = false;
    const qsizetype first = data.indexOf('\n');
    if (first < 0)
        return std::nullopt;
    const qsizetype second = data.indexOf('\n', first + 1);
    if (second < 0)
        return std::nullopt;
    *complete = true;
    const QByteArray magic = data.left(first);
    if (magic != kMagic && magic != kMagicV1)
        return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(data.mid(first + 1, second - first - 1));
    if (!doc.isArray())
        return std::nullopt;
    QStringList files;
    for (const QJsonValue &value : doc.array()) {
        if (!value.isString())
            return std::nullopt;
        files.append(value.toString());
    }
    if (confirms)
        *confirms = magic == kMagic;
    return files;
}

SingleInstance::Role SingleInstance::start(const QStringList &files, int timeoutMs)
{
    m_lock = std::make_unique<QLockFile>(lockFilePath());
    // Never stale by age: the primary holds it for as long as it runs. Only
    // a lock whose process is gone is stale (QLockFile checks the PID and the
    // program name).
    m_lock->setStaleLockTime(0);

    QElapsedTimer waited;
    waited.start();
    for (;;) {
        switch (sendTo(files)) {
        case Send::Delivered:
            return Role::Sent;
        case Send::NoAnswer:
            // It runs but doesn't answer (hung, or busy for seconds): a
            // window of our own is better than nothing. sendTo() said why.
            return Role::Standalone;
        case Send::OtherAccount:
            m_error = QStringLiteral("the Video Player that answers runs under another user account");
            return Role::Standalone;
        case Send::UnknownAccount:
            m_error = QStringLiteral("cannot tell which user account the running Video Player belongs to "
                                     "(was it started as administrator?)");
            return Role::Standalone;
        case Send::NotRunning:
            break;
        }
        if (m_lock->tryLock(0))
            return listen() ? Role::Primary : Role::Standalone;
        if (m_lock->error() != QLockFile::LockFailedError) {
            // The temp folder isn't writable, or similar: no hand-off at all.
            m_error = QStringLiteral("cannot create %1").arg(QDir::toNativeSeparators(lockFilePath()));
            return Role::Standalone;
        }
        // Another start holds the lock and is about to listen.
        if (waited.elapsed() > timeoutMs) {
            m_error = QStringLiteral("another Video Player is starting but does not listen");
            return Role::Standalone;
        }
        QThread::msleep(50);
    }
}

void SingleInstance::received(const QStringList &files)
{
    // Kept until something listens (the window connects filesReceived once
    // it is built; a dialog or the like could run events before that).
    m_pending.append(files);
    if (isSignalConnected(QMetaMethod::fromSignal(&SingleInstance::filesReceived)))
        emitPending();
}

void SingleInstance::emitPending()
{
    while (!m_pending.isEmpty())
        emit filesReceived(m_pending.takeFirst());
}

void SingleInstance::connectNotify(const QMetaMethod &signal)
{
    if (signal == QMetaMethod::fromSignal(&SingleInstance::filesReceived) && !m_pending.isEmpty())
        QMetaObject::invokeMethod(this, &SingleInstance::emitPending, Qt::QueuedConnection);
}

SingleInstance::Send SingleInstance::sendTo(const QStringList &files)
{
    QLocalSocket socket;
    socket.connectToServer(m_key);
    if (!socket.waitForConnected(kConnectMs))
        return Send::NotRunning;
    // Nothing is sent unless it is ours: these paths stay here.
    switch (accountOf(socket)) {
    case Account::Same:
        break;
    case Account::Other:
        return Send::OtherAccount;
    case Account::Unknown:
        return Send::UnknownAccount;
    }
#ifdef Q_OS_WIN
    // Windows lets only the program in front bring a window to the front.
    // This start was launched by Explorer, so it is in front: pass that on.
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    if (socket.write(encode(files)) < 0 || !socket.waitForBytesWritten(m_answerMs)) {
        m_error = QStringLiteral("the running Video Player did not take the files (%1)").arg(socket.errorString());
        return Send::NoAnswer;
    }
    // The answer may be here already. On Windows the running one can answer
    // before this start learns that its files were written (Qt hears of the
    // write on a thread-pool thread, late on a busy PC), and
    // waitForBytesWritten() then takes the answer in while it waits.
    // waitForReadyRead() waits only for more, so the answer is read first:
    // waited for, an answer that had come cost the whole m_answerMs (5 s),
    // and the file joined the window that much later.
    QByteArray answer = socket.readAll();
    QElapsedTimer timer;
    timer.start();
    while (!answer.contains('\n')) {
        const int left = m_answerMs - int(timer.elapsed());
        const bool more = left > 0 && socket.waitForReadyRead(left);
        answer += socket.readAll();
        if (!more)
            break;
    }
    // No answer in time: give up, and send no confirmation, so the primary
    // drops these files when it gets round to them (this start opens them).
    if (!answer.startsWith(kAnswer)) {
        m_error = QStringLiteral("the running Video Player did not answer in %1 ms (%2)")
                      .arg(timer.elapsed())
                      .arg(socket.state() == QLocalSocket::ConnectedState ? QStringLiteral("still connected")
                                                                           : socket.errorString());
        return Send::NoAnswer;
    }
    // From here the files are the primary's.
    if (socket.write(kConfirm) < 0 || !socket.waitForBytesWritten(m_answerMs)) {
        // It is gone, files and all.
        m_error = QStringLiteral("the running Video Player closed before it took the files (%1)")
                      .arg(socket.errorString());
        return Send::NoAnswer;
    }
    // The primary closes once it has read the confirmation; waiting for that
    // keeps a closing pipe from taking the last bytes with it.
    if (socket.state() == QLocalSocket::ConnectedState)
        socket.waitForDisconnected(kAfterConfirmMs);
    return Send::Delivered;
}

bool SingleInstance::listen()
{
    m_thread = new QThread;
    m_thread->setObjectName(QStringLiteral("SingleInstance"));
    m_server = new Server(this);
    m_server->moveToThread(m_thread);
    m_thread->start();
    bool listening = false;
    QString error;
    Server *server = m_server;
    QMetaObject::invokeMethod(
        server, [&] { listening = server->listen(m_key, m_earlyAnswerMs, &error); }, Qt::BlockingQueuedConnection);
    if (!listening) {
        m_error = QStringLiteral("cannot listen on %1: %2").arg(m_key, error);
        stopServer();
        return false;
    }
    // Fires once this thread's event loop runs (the window is up).
    QTimer::singleShot(0, this, [server] { server->mainLoopRunning = true; });
    return true;
}
