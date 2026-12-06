#include "DaemonClient.h"

#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <optional>

class FakeDaemon : public QObject
{
    Q_OBJECT

public:
    std::function<std::optional<QJsonObject>(const QJsonObject &)> reply;
    QList<QPointer<QLocalSocket>> subscribers;
    QList<QJsonObject> requests;

    bool listen(const QString &path)
    {
        QLocalServer::removeServer(path);
        connect(&m_server, &QLocalServer::newConnection, this, &FakeDaemon::accept, Qt::UniqueConnection);
        return m_server.listen(path);
    }

    void close() { m_server.close(); }

    void broadcast(const QJsonObject &event)
    {
        const QByteArray line = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
        for (const auto &socket : std::as_const(subscribers)) {
            if (socket)
                socket->write(line);
        }
    }

    void dropSubscribers()
    {
        for (const auto &socket : std::as_const(subscribers)) {
            if (socket)
                socket->disconnectFromServer();
        }
        subscribers.clear();
    }

private:
    void accept()
    {
        while (QLocalSocket *socket = m_server.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
                *buffer += socket->readAll();
                const qsizetype newline = buffer->indexOf('\n');
                if (newline < 0)
                    return;
                const QJsonObject request = QJsonDocument::fromJson(buffer->left(newline)).object();
                buffer->clear();
                requests.append(request);
                if (request.value(QStringLiteral("action")).toString() == QStringLiteral("subscribe")) {
                    subscribers.append(socket);
                    return;
                }
                const std::optional<QJsonObject> response = reply ? reply(request) : std::nullopt;
                if (!response)
                    return;
                socket->write(QJsonDocument(*response).toJson(QJsonDocument::Compact) + '\n');
                socket->flush();
                socket->disconnectFromServer();
            });
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        }
    }

    QLocalServer m_server;
};

QJsonObject stateEvent(bool recording)
{
    return {{QStringLiteral("type"), QStringLiteral("state")},
            {QStringLiteral("state"), QJsonObject{{QStringLiteral("recording"), recording}}}};
}

class DaemonClientTests : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        QVERIFY(m_directory.isValid());
        m_path = m_directory.filePath(QStringLiteral("d.sock"));
    }

    void commandReturnsTheDaemonReply()
    {
        FakeDaemon daemon;
        daemon.reply = [](const QJsonObject &) {
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("state"), QJsonObject{{QStringLiteral("recording"), true}}}};
        };
        QVERIFY(daemon.listen(m_path));
        DaemonClient client(m_path);

        std::optional<DaemonReply> received;
        client.send({{QStringLiteral("action"), QStringLiteral("start")}},
                    [&](const DaemonReply &reply) { received = reply; });
        QTRY_VERIFY(received.has_value());
        QVERIFY(received->delivered);
        QVERIFY(received->ok);
        QVERIFY(received->state.value(QStringLiteral("recording")).toBool());
        QCOMPARE(daemon.requests.first().value(QStringLiteral("action")).toString(), QStringLiteral("start"));
    }

    void commandReportsADaemonError()
    {
        FakeDaemon daemon;
        daemon.reply = [](const QJsonObject &) {
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), QStringLiteral("no recording is active")}};
        };
        QVERIFY(daemon.listen(m_path));
        DaemonClient client(m_path);

        std::optional<DaemonReply> received;
        client.send({{QStringLiteral("action"), QStringLiteral("stop")}},
                    [&](const DaemonReply &reply) { received = reply; });
        QTRY_VERIFY(received.has_value());
        QVERIFY(received->delivered);
        QVERIFY(!received->ok);
        QCOMPARE(received->error, QStringLiteral("no recording is active"));
    }

    void commandWithoutADaemonFailsWithoutBlocking()
    {
        DaemonClient client(m_path);
        std::optional<DaemonReply> received;
        QElapsedTimer elapsed;
        elapsed.start();
        client.send({{QStringLiteral("action"), QStringLiteral("status")}},
                    [&](const DaemonReply &reply) { received = reply; });
        QVERIFY(!received.has_value());
        QVERIFY(elapsed.elapsed() < 100);
        QTRY_VERIFY(received.has_value());
        QVERIFY(!received->delivered);
        QCOMPARE(received->error, QStringLiteral("The recorder service is not running."));
    }

    void commandTimesOutWhenTheDaemonDoesNotAnswer()
    {
        FakeDaemon daemon;
        daemon.reply = [](const QJsonObject &) { return std::nullopt; };
        QVERIFY(daemon.listen(m_path));
        DaemonClient client(m_path);

        std::optional<DaemonReply> received;
        client.send({{QStringLiteral("action"), QStringLiteral("stop")}},
                    [&](const DaemonReply &reply) { received = reply; }, 200);
        QTRY_VERIFY_WITH_TIMEOUT(received.has_value(), 2000);
        QVERIFY(!received->delivered);
        QCOMPARE(received->error, QStringLiteral("The recorder did not answer in time."));
    }

    void subscriptionDeliversStateAndKeys()
    {
        FakeDaemon daemon;
        QVERIFY(daemon.listen(m_path));
        DaemonClient client(m_path);
        QSignalSpy connected(&client, &DaemonClient::connectedChanged);
        QSignalSpy states(&client, &DaemonClient::stateReceived);
        QSignalSpy keys(&client, &DaemonClient::keysReceived);

        client.start();
        QTRY_COMPARE(daemon.subscribers.size(), 1);
        QVERIFY(!client.connected());

        daemon.broadcast(stateEvent(false));
        daemon.broadcast({{QStringLiteral("type"), QStringLiteral("keys")},
                          {QStringLiteral("keys"), QJsonObject{{QStringLiteral("hold_seconds"), 2.5}}}});
        QTRY_COMPARE(keys.size(), 1);
        QVERIFY(client.connected());
        QCOMPARE(connected.size(), 1);
        QCOMPARE(states.size(), 1);
        QCOMPARE(keys.first().first().toJsonObject().value(QStringLiteral("hold_seconds")).toDouble(), 2.5);

        daemon.broadcast(stateEvent(true));
        QTRY_COMPARE(states.size(), 2);
        QVERIFY(states.last().first().toJsonObject().value(QStringLiteral("recording")).toBool());
    }

    void subscriptionReconnectsAfterTheDaemonRestarts()
    {
        auto daemon = std::make_unique<FakeDaemon>();
        QVERIFY(daemon->listen(m_path));
        DaemonClient client(m_path);
        QSignalSpy connected(&client, &DaemonClient::connectedChanged);

        client.start();
        QTRY_COMPARE(daemon->subscribers.size(), 1);
        daemon->broadcast(stateEvent(false));
        QTRY_VERIFY(client.connected());

        daemon->dropSubscribers();
        daemon->close();
        daemon.reset();
        QTRY_VERIFY(!client.connected());

        daemon = std::make_unique<FakeDaemon>();
        QVERIFY(daemon->listen(m_path));
        QTRY_VERIFY_WITH_TIMEOUT(daemon->subscribers.size() == 1, 5000);
        daemon->broadcast(stateEvent(true));
        QTRY_VERIFY(client.connected());
        QCOMPARE(connected.size(), 3);
    }

    void failedAttemptsAreReported()
    {
        DaemonClient client(m_path);
        QSignalSpy failed(&client, &DaemonClient::attemptFailed);
        client.start();
        QTRY_VERIFY(failed.size() >= 1);
        QVERIFY(!client.connected());
    }

private:
    QTemporaryDir m_directory;
    QString m_path;
};

QTEST_GUILESS_MAIN(DaemonClientTests)
#include "daemonclient.moc"
