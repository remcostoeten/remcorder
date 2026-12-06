#include "GlobalShortcuts.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusMetaType>
#include <QSignalSpy>
#include <QtTest>

const QString fakeService = QStringLiteral("org.remcorder.FakePortal");
const QString portalPath = QStringLiteral("/org/freedesktop/portal/desktop");

class FakeSession : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Session")

public:
    bool closed = false;

public slots:
    void Close() { closed = true; }
};

class FakePortal : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.GlobalShortcuts")
    Q_PROPERTY(uint version READ version)

public:
    explicit FakePortal(const QDBusConnection &connection)
        : m_connection(connection)
    {
    }

    uint version() const { return 2; }

    uint bindResponse = 0;
    QString assignedTrigger = QStringLiteral("Meta+Shift+R");
    PortalShortcutList requested;
    QString sessionPath;
    FakeSession session;
    int configureCalls = 0;

    void emitActivated(const QString &session, const QString &id)
    {
        QDBusMessage signal = QDBusMessage::createSignal(
            portalPath, QStringLiteral("org.freedesktop.portal.GlobalShortcuts"), QStringLiteral("Activated"));
        signal.setArguments({QVariant::fromValue(QDBusObjectPath(session)), id, qulonglong(0), QVariantMap{}});
        m_connection.send(signal);
    }

    void emitChanged(const QString &trigger)
    {
        PortalShortcutList shortcuts{{QStringLiteral("toggle-recording"),
                                      {{QStringLiteral("trigger_description"), trigger}}}};
        QDBusMessage signal = QDBusMessage::createSignal(
            portalPath, QStringLiteral("org.freedesktop.portal.GlobalShortcuts"), QStringLiteral("ShortcutsChanged"));
        signal.setArguments({QVariant::fromValue(QDBusObjectPath(sessionPath)), QVariant::fromValue(shortcuts)});
        m_connection.send(signal);
    }

public slots:
    QDBusObjectPath CreateSession(const QVariantMap &options)
    {
        const QString sender = senderPath();
        sessionPath = QStringLiteral("/org/freedesktop/portal/desktop/session/%1/%2")
                          .arg(sender, options.value(QStringLiteral("session_handle_token")).toString());
        m_connection.registerObject(sessionPath, &session, QDBusConnection::ExportAllSlots);
        return respondLater(options, 0, {{QStringLiteral("session_handle"), sessionPath}});
    }

    QDBusObjectPath BindShortcuts(const QDBusObjectPath &, const PortalShortcutList &shortcuts,
                                  const QString &, const QVariantMap &options)
    {
        requested = shortcuts;
        PortalShortcutList bound;
        for (const PortalShortcut &shortcut : shortcuts) {
            bound.append({shortcut.id,
                          {{QStringLiteral("description"), shortcut.properties.value(QStringLiteral("description"))},
                           {QStringLiteral("trigger_description"),
                            shortcut.id == QStringLiteral("toggle-recording") ? assignedTrigger : QString()}}});
        }
        return respondLater(options, bindResponse, {{QStringLiteral("shortcuts"), QVariant::fromValue(bound)}});
    }

    void ConfigureShortcuts(const QDBusObjectPath &, const QString &, const QVariantMap &) { ++configureCalls; }

private:
    QString senderPath() const
    {
        QString sender = message().service();
        return sender.remove(0, 1).replace(QLatin1Char('.'), QLatin1Char('_'));
    }

    QDBusObjectPath respondLater(const QVariantMap &options, uint response, const QVariantMap &results)
    {
        const QString path = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
                                 .arg(senderPath(), options.value(QStringLiteral("handle_token")).toString());
        QTimer::singleShot(10, this, [this, path, response, results] {
            QDBusMessage signal = QDBusMessage::createSignal(
                path, QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"));
            signal.setArguments({response, results});
            m_connection.send(signal);
        });
        return QDBusObjectPath(path);
    }

    QDBusConnection m_connection;
};

QList<GlobalShortcuts::Definition> definitions()
{
    return {{QStringLiteral("toggle-recording"), QStringLiteral("Start or stop recording"), QStringLiteral("LOGO+SHIFT+r")},
            {QStringLiteral("toggle-pause"), QStringLiteral("Pause or resume recording"), QStringLiteral("LOGO+SHIFT+p")}};
}

class GlobalShortcutsTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        if (!QDBusConnection::sessionBus().isConnected())
            QSKIP("no D-Bus session bus");
        qDBusRegisterMetaType<PortalShortcut>();
        qDBusRegisterMetaType<PortalShortcutList>();
    }

    void init()
    {
        m_portalConnection = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fake-portal"));
        m_portal = std::make_unique<FakePortal>(m_portalConnection);
        QVERIFY(m_portalConnection.registerObject(portalPath, m_portal.get(),
                                                  QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllProperties));
        QVERIFY(m_portalConnection.registerService(fakeService));
        m_client = std::make_unique<GlobalShortcuts>(
            QStringLiteral("remcorder"), definitions(), nullptr,
            QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("client-%1").arg(++m_round)),
            fakeService);
    }

    void cleanup()
    {
        m_client.reset();
        m_portalConnection.unregisterService(fakeService);
        m_portalConnection.unregisterObject(portalPath);
        if (!m_portal->sessionPath.isEmpty())
            m_portalConnection.unregisterObject(m_portal->sessionPath);
        m_portal.reset();
        QDBusConnection::disconnectFromBus(QStringLiteral("fake-portal"));
    }

    void probesThePortalVersion()
    {
        QTRY_VERIFY(m_client->available());
        QVERIFY(!m_client->bound());
    }

    void enableBindsAndReportsTriggers()
    {
        QSignalSpy changed(m_client.get(), &GlobalShortcuts::changed);
        m_client->enable();
        QTRY_VERIFY(m_client->bound());

        QCOMPARE(m_portal->requested.size(), 2);
        QCOMPARE(m_portal->requested.first().id, QStringLiteral("toggle-recording"));
        QCOMPARE(m_portal->requested.first().properties.value(QStringLiteral("preferred_trigger")).toString(),
                 QStringLiteral("LOGO+SHIFT+r"));

        const QVariantList shortcuts = m_client->shortcuts();
        QCOMPARE(shortcuts.size(), 2);
        QCOMPARE(shortcuts.first().toMap().value(QStringLiteral("trigger")).toString(), QStringLiteral("Meta+Shift+R"));
        QCOMPARE(shortcuts.last().toMap().value(QStringLiteral("trigger")).toString(), QString());
    }

    void activationOnlyCountsForTheOwnSession()
    {
        m_client->enable();
        QTRY_VERIFY(m_client->bound());
        QSignalSpy activated(m_client.get(), &GlobalShortcuts::activated);

        m_portal->emitActivated(QStringLiteral("/org/freedesktop/portal/desktop/session/other/x"),
                                QStringLiteral("toggle-recording"));
        m_portal->emitActivated(m_portal->sessionPath, QStringLiteral("toggle-pause"));
        QTRY_COMPARE(activated.size(), 1);
        QTest::qWait(50);
        QCOMPARE(activated.size(), 1);
        QCOMPARE(activated.first().first().toString(), QStringLiteral("toggle-pause"));
    }

    void changedShortcutsUpdateTheTriggers()
    {
        m_client->enable();
        QTRY_VERIFY(m_client->bound());
        m_portal->emitChanged(QStringLiteral("Ctrl+Alt+R"));
        QTRY_COMPARE(m_client->shortcuts().first().toMap().value(QStringLiteral("trigger")).toString(),
                     QStringLiteral("Ctrl+Alt+R"));
    }

    void configureOpensTheDesktopSettings()
    {
        m_client->enable();
        QTRY_VERIFY(m_client->bound());
        m_client->configure();
        QTRY_COMPARE(m_portal->configureCalls, 1);
    }

    void aCancelledBindLeavesShortcutsOff()
    {
        m_portal->bindResponse = 1;
        m_client->enable();
        QTRY_VERIFY(!m_portal->requested.isEmpty());
        QTest::qWait(100);
        QVERIFY(!m_client->bound());
    }

    void disableClosesTheSession()
    {
        m_client->enable();
        QTRY_VERIFY(m_client->bound());
        m_client->disable();
        QVERIFY(!m_client->bound());
        QTRY_VERIFY(m_portal->session.closed);
    }

    void withoutAPortalShortcutsStayUnavailable()
    {
        GlobalShortcuts client(QStringLiteral("remcorder"), definitions(), nullptr,
                               QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("lonely")),
                               QStringLiteral("org.remcorder.MissingPortal"));
        client.enable();
        QTest::qWait(200);
        QVERIFY(!client.available());
        QVERIFY(!client.bound());
    }

private:
    QDBusConnection m_portalConnection{QString()};
    std::unique_ptr<FakePortal> m_portal;
    std::unique_ptr<GlobalShortcuts> m_client;
    int m_round = 0;
};

QTEST_GUILESS_MAIN(GlobalShortcutsTests)
#include "globalshortcuts.moc"
