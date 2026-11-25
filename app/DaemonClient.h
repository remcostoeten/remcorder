#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>

class QLocalSocket;

struct DaemonReply
{
    bool delivered = false;
    bool ok = false;
    QString error;
    QJsonObject state;
};

class DaemonClient : public QObject
{
    Q_OBJECT

public:
    using Callback = std::function<void(const DaemonReply &)>;

    explicit DaemonClient(const QString &socketPath, QObject *parent = nullptr);
    ~DaemonClient() override;

    void start();
    void reconnect();
    bool connected() const { return m_connected; }
    void send(const QJsonObject &payload, Callback callback = {}, int timeoutMilliseconds = 1500);

signals:
    void connectedChanged(bool connected);
    void attemptFailed();
    void stateReceived(const QJsonObject &state);
    void keysReceived(const QJsonObject &keys);

private:
    void subscribe();
    void readEvents();
    void dropSubscription();
    void setConnected(bool connected);

    QString m_socketPath;
    QLocalSocket *m_subscription = nullptr;
    QByteArray m_buffer;
    QTimer m_reconnectTimer;
    int m_reconnectDelay = 250;
    bool m_connected = false;
};
