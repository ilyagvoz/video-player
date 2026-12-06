#include "SingleInstance.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QThread>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {

const QByteArray kMagic = QByteArrayLiteral("VP1");
const QByteArray kAnswer = QByteArrayLiteral("OK\n");
constexpr qsizetype kMaxMessage = 8 * 1024 * 1024;   // thousands of paths; more is not a real start
constexpr int kConnectMs = 1000;
constexpr int kAnswerMs = 5000;

} // namespace

SingleInstance::SingleInstance(const QString &key, QObject *parent)
    : QObject(parent)
    , m_key(key)
{
}

SingleInstance::~SingleInstance()
{
    if (m_server)
        m_server->close();   // removes the socket file on Linux and macOS
    // m_lock unlocks (deletes the lock file) as it goes.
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

std::optional<QStringList> SingleInstance::decode(const QByteArray &data, bool *complete)
{
    *complete = false;
    const qsizetype first = data.indexOf('\n');
    if (first < 0)
        return std::nullopt;
    const qsizetype second = data.indexOf('\n', first + 1);
    if (second < 0)
        return std::nullopt;
    *complete = true;
    if (data.left(first) != kMagic)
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
            // window of our own is better than nothing.
            m_error = QStringLiteral("the running Video Player did not answer");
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

SingleInstance::Send SingleInstance::sendTo(const QStringList &files)
{
    QLocalSocket socket;
    socket.connectToServer(m_key);
    if (!socket.waitForConnected(kConnectMs))
        return Send::NotRunning;
#ifdef Q_OS_WIN
    // Windows lets only the program in front bring a window to the front.
    // This start was launched by Explorer, so it is in front: pass that on.
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    if (socket.write(encode(files)) < 0 || !socket.waitForBytesWritten(kAnswerMs))
        return Send::NoAnswer;
    QByteArray answer;
    QElapsedTimer timer;
    timer.start();
    while (!answer.contains('\n')) {
        const int left = kAnswerMs - int(timer.elapsed());
        if (left <= 0 || !socket.waitForReadyRead(left)) {
            answer += socket.readAll();
            break;
        }
        answer += socket.readAll();
    }
    return answer.startsWith(kAnswer) ? Send::Delivered : Send::NoAnswer;
}

bool SingleInstance::listen()
{
    // We hold the lock, so nobody else listens: anything at this name is
    // left over from a crash (a socket file on Linux and macOS).
    QLocalServer::removeServer(m_key);
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(m_key)) {
        m_error = QStringLiteral("cannot listen on %1: %2").arg(m_key, m_server->errorString());
        delete m_server;
        m_server = nullptr;
        return false;
    }
    connect(m_server, &QLocalServer::newConnection, this, &SingleInstance::onNewConnection);
    return true;
}

void SingleInstance::onNewConnection()
{
    while (QLocalSocket *socket = m_server->nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        // A client that connects and sends nothing is dropped after a while.
        QTimer::singleShot(kAnswerMs * 2, socket, [socket] { socket->abort(); });
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
            *buffer += socket->readAll();
            bool complete = false;
            const std::optional<QStringList> files = decode(*buffer, &complete);
            if (!complete) {
                if (buffer->size() > kMaxMessage)
                    socket->abort();
                return;
            }
            if (!files) {
                socket->abort();
                return;
            }
            buffer->clear();
            socket->write(kAnswer);
            socket->flush();
            socket->disconnectFromServer();
            emit filesReceived(*files);
        });
    }
}
