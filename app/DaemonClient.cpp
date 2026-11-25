#include "DaemonClient.h"

#include <QJsonDocument>
#include <QLocalSocket>

#include <memory>
#include <utility>

namespace {

constexpr int firstReconnectDelay = 250;
constexpr int longestReconnectDelay = 2000;

bool parseReply(const QByteArray &buffer, DaemonReply *reply)
{
    const qsizetype newline = buffer.indexOf('\n');
    if (newline < 0)
        return false;
    const QJsonDocument document = QJsonDocument::fromJson(buffer.left(newline));
    if (!document.isObject()) {
        reply->error = QStringLiteral("The recorder returned an unreadable response.");
        return true;
    }
    const QJsonObject object = document.object();
    reply->delivered = true;
    reply->ok = object.value(QStringLiteral("ok")).toBool();
    reply->error = object.value(QStringLiteral("error")).toString();
    if (!reply->ok && reply->error.isEmpty())
        reply->error = QStringLiteral("Recording command failed.");
    reply->state = object.value(QStringLiteral("state")).toObject();
    return true;
}

}

DaemonClient::DaemonClient(const QString &socketPath, QObject *parent)
    : QObject(parent)
    , m_socketPath(socketPath)
{
    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, &DaemonClient::subscribe);
}

DaemonClient::~DaemonClient()
{
    const auto sockets = findChildren<QLocalSocket *>();
    for (QLocalSocket *socket : sockets) {
        socket->disconnect();
        socket->abort();
    }
}

void DaemonClient::start()
{
    subscribe();
}

void DaemonClient::reconnect()
{
    m_reconnectDelay = firstReconnectDelay;
    if (m_subscription)
        return;
    m_reconnectTimer.stop();
    subscribe();
}

void DaemonClient::subscribe()
{
    if (m_subscription)
        return;
    m_buffer.clear();
    auto *socket = new QLocalSocket(this);
    m_subscription = socket;
    connect(socket, &QLocalSocket::connected, this, [socket] {
        socket->write(QByteArrayLiteral("{\"action\":\"subscribe\"}\n"));
    });
    connect(socket, &QLocalSocket::readyRead, this, &DaemonClient::readEvents);
    connect(socket, &QLocalSocket::disconnected, this, &DaemonClient::dropSubscription);
    connect(socket, &QLocalSocket::errorOccurred, this, &DaemonClient::dropSubscription);
    socket->connectToServer(m_socketPath);
}

void DaemonClient::readEvents()
{
    if (!m_subscription || sender() != m_subscription)
        return;
    m_buffer += m_subscription->readAll();
    qsizetype newline = m_buffer.indexOf('\n');
    while (newline >= 0) {
        const QJsonObject event = QJsonDocument::fromJson(m_buffer.left(newline)).object();
        m_buffer.remove(0, newline + 1);
        const QString type = event.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("state")) {
            m_reconnectDelay = firstReconnectDelay;
            setConnected(true);
            emit stateReceived(event.value(QStringLiteral("state")).toObject());
        } else if (type == QStringLiteral("keys")) {
            emit keysReceived(event.value(QStringLiteral("keys")).toObject());
        }
        if (!m_subscription)
            return;
        newline = m_buffer.indexOf('\n');
    }
}

void DaemonClient::dropSubscription()
{
    if (!m_subscription || sender() != m_subscription)
        return;
    QLocalSocket *socket = std::exchange(m_subscription, nullptr);
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    if (!m_connected)
        emit attemptFailed();
    setConnected(false);
    m_reconnectTimer.start(m_reconnectDelay);
    m_reconnectDelay = qMin(m_reconnectDelay * 2, longestReconnectDelay);
}

void DaemonClient::setConnected(bool connected)
{
    if (connected == m_connected)
        return;
    m_connected = connected;
    emit connectedChanged(connected);
}

void DaemonClient::send(const QJsonObject &payload, Callback callback, int timeoutMilliseconds)
{
    auto *socket = new QLocalSocket(this);
    auto *timer = new QTimer(socket);
    auto buffer = std::make_shared<QByteArray>();
    auto done = std::make_shared<bool>(false);

    auto finish = [this, socket, timer, callback, done](const DaemonReply &reply) {
        if (*done)
            return;
        *done = true;
        timer->stop();
        socket->disconnect();
        socket->abort();
        socket->deleteLater();
        if (callback)
            QMetaObject::invokeMethod(this, [callback, reply] { callback(reply); }, Qt::QueuedConnection);
    };
    auto readReply = [socket, buffer, finish] {
        *buffer += socket->readAll();
        DaemonReply reply;
        if (parseReply(*buffer, &reply))
            finish(reply);
    };

    QByteArray message = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    message.append('\n');
    connect(socket, &QLocalSocket::connected, socket, [socket, message] { socket->write(message); });
    connect(socket, &QLocalSocket::readyRead, socket, readReply);
    connect(socket, &QLocalSocket::errorOccurred, socket, [socket, readReply, finish](QLocalSocket::LocalSocketError error) {
        readReply();
        DaemonReply reply;
        if (error == QLocalSocket::ServerNotFoundError || error == QLocalSocket::ConnectionRefusedError)
            reply.error = QStringLiteral("The recorder service is not running.");
        else
            reply.error = QStringLiteral("Lost the connection to the recorder: %1").arg(socket->errorString());
        finish(reply);
    });
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, socket, [finish] {
        DaemonReply reply;
        reply.error = QStringLiteral("The recorder did not answer in time.");
        finish(reply);
    });
    timer->start(timeoutMilliseconds);
    socket->connectToServer(m_socketPath);
}
