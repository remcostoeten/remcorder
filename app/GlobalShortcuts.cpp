#include "GlobalShortcuts.h"

#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>

namespace {

const QString portalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString shortcutsInterface = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");

QString pathString(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QDBusObjectPath>())
        return value.value<QDBusObjectPath>().path();
    return value.toString();
}

}

QDBusArgument &operator<<(QDBusArgument &argument, const PortalShortcut &shortcut)
{
    argument.beginStructure();
    argument << shortcut.id << shortcut.properties;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, PortalShortcut &shortcut)
{
    argument.beginStructure();
    argument >> shortcut.id >> shortcut.properties;
    argument.endStructure();
    return argument;
}

GlobalShortcuts::GlobalShortcuts(const QString &appId,
                                 const QList<Definition> &definitions,
                                 QObject *parent,
                                 const QDBusConnection &connection,
                                 const QString &service)
    : QObject(parent)
    , m_appId(appId)
    , m_definitions(definitions)
    , m_connection(connection)
    , m_service(service)
{
    qDBusRegisterMetaType<PortalShortcut>();
    qDBusRegisterMetaType<PortalShortcutList>();
    if (!m_connection.isConnected())
        return;

    m_connection.connect(m_service, portalPath, shortcutsInterface, QStringLiteral("Activated"),
                         this, SLOT(handleActivated(QDBusObjectPath,QString,qulonglong,QVariantMap)));
    m_connection.connect(m_service, portalPath, shortcutsInterface, QStringLiteral("ShortcutsChanged"),
                         this, SLOT(handleShortcutsChanged(QDBusObjectPath,PortalShortcutList)));

    QDBusMessage registration = QDBusMessage::createMethodCall(
        m_service, portalPath, QStringLiteral("org.freedesktop.host.portal.Registry"), QStringLiteral("Register"));
    registration.setArguments({m_appId, QVariantMap{}});
    auto *watcher = new QDBusPendingCallWatcher(m_connection.asyncCall(registration), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *call) {
        call->deleteLater();
        probe();
    });
}

QVariantList GlobalShortcuts::shortcuts() const
{
    QVariantList list;
    for (const Definition &definition : m_definitions) {
        list.append(QVariantMap{
            {QStringLiteral("id"), definition.id},
            {QStringLiteral("description"), definition.description},
            {QStringLiteral("trigger"), m_triggers.value(definition.id)},
        });
    }
    return list;
}

void GlobalShortcuts::probe()
{
    QDBusMessage get = QDBusMessage::createMethodCall(
        m_service, portalPath, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    get.setArguments({shortcutsInterface, QStringLiteral("version")});
    auto *watcher = new QDBusPendingCallWatcher(m_connection.asyncCall(get), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *call) {
        call->deleteLater();
        const QDBusPendingReply<QDBusVariant> reply = *call;
        if (reply.isError())
            return;
        m_version = reply.value().variant().toUInt();
        emit changed();
        if (m_wanted)
            enable();
    });
}

void GlobalShortcuts::enable()
{
    m_wanted = true;
    if (!available())
        return;
    if (m_session.isEmpty())
        createSession();
    else
        bind();
}

void GlobalShortcuts::configure()
{
    if (m_session.isEmpty() || m_version < 2) {
        enable();
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(
        m_service, portalPath, shortcutsInterface, QStringLiteral("ConfigureShortcuts"));
    call.setArguments({QVariant::fromValue(QDBusObjectPath(m_session)), QString(), QVariantMap{}});
    auto *watcher = new QDBusPendingCallWatcher(m_connection.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *pending) {
        pending->deleteLater();
        if (pending->isError())
            bind();
    });
}

void GlobalShortcuts::disable()
{
    m_wanted = false;
    if (!m_session.isEmpty()) {
        m_connection.asyncCall(QDBusMessage::createMethodCall(
            m_service, m_session, QStringLiteral("org.freedesktop.portal.Session"), QStringLiteral("Close")));
    }
    m_session.clear();
    m_triggers.clear();
    emit changed();
}

void GlobalShortcuts::createSession()
{
    if (m_creating)
        return;
    m_creating = true;
    const QString sessionToken = QStringLiteral("remcorder_session%1").arg(++m_tokenCounter);
    request(QStringLiteral("CreateSession"), {}, {{QStringLiteral("session_handle_token"), sessionToken}},
            [this](uint response, const QVariantMap &results) {
                m_creating = false;
                if (response != 0)
                    return;
                m_session = pathString(results.value(QStringLiteral("session_handle")));
                if (m_wanted)
                    bind();
                else
                    disable();
            });
}

void GlobalShortcuts::bind()
{
    PortalShortcutList shortcuts;
    for (const Definition &definition : m_definitions) {
        shortcuts.append({definition.id,
                          {{QStringLiteral("description"), definition.description},
                           {QStringLiteral("preferred_trigger"), definition.preferredTrigger}}});
    }
    request(QStringLiteral("BindShortcuts"),
            {QVariant::fromValue(QDBusObjectPath(m_session)), QVariant::fromValue(shortcuts), QString()},
            {},
            [this](uint response, const QVariantMap &results) {
                if (response != 0)
                    return;
                applyShortcuts(qdbus_cast<PortalShortcutList>(results.value(QStringLiteral("shortcuts"))));
            });
}

void GlobalShortcuts::request(const QString &method, QVariantList arguments, QVariantMap options, Handler handler)
{
    const QString token = QStringLiteral("remcorder%1").arg(++m_tokenCounter);
    options.insert(QStringLiteral("handle_token"), token);
    const QString path = objectPath(QStringLiteral("request"), token);
    m_pending.insert(path, std::move(handler));
    m_connection.connect(m_service, path, QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
                         this, SLOT(handleResponse(uint,QVariantMap,QDBusMessage)));

    QDBusMessage call = QDBusMessage::createMethodCall(m_service, portalPath, shortcutsInterface, method);
    arguments.append(options);
    call.setArguments(arguments);
    auto *watcher = new QDBusPendingCallWatcher(m_connection.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, path](QDBusPendingCallWatcher *pending) {
        pending->deleteLater();
        if (!pending->isError())
            return;
        const Handler handler = m_pending.take(path);
        m_connection.disconnect(m_service, path, QStringLiteral("org.freedesktop.portal.Request"),
                                QStringLiteral("Response"), this, SLOT(handleResponse(uint,QVariantMap,QDBusMessage)));
        emit failed(pending->error().message());
        if (handler)
            handler(2, {});
    });
}

void GlobalShortcuts::handleResponse(uint response, const QVariantMap &results, const QDBusMessage &message)
{
    const QString path = message.path();
    const Handler handler = m_pending.take(path);
    m_connection.disconnect(m_service, path, QStringLiteral("org.freedesktop.portal.Request"),
                            QStringLiteral("Response"), this, SLOT(handleResponse(uint,QVariantMap,QDBusMessage)));
    if (handler)
        handler(response, results);
}

void GlobalShortcuts::handleActivated(const QDBusObjectPath &session,
                                      const QString &id,
                                      qulonglong,
                                      const QVariantMap &)
{
    if (session.path() == m_session)
        emit activated(id);
}

void GlobalShortcuts::handleShortcutsChanged(const QDBusObjectPath &session, const PortalShortcutList &shortcuts)
{
    if (session.path() == m_session)
        applyShortcuts(shortcuts);
}

void GlobalShortcuts::applyShortcuts(const PortalShortcutList &shortcuts)
{
    m_triggers.clear();
    for (const PortalShortcut &shortcut : shortcuts)
        m_triggers.insert(shortcut.id, shortcut.properties.value(QStringLiteral("trigger_description")).toString());
    emit changed();
}

QString GlobalShortcuts::objectPath(const QString &kind, const QString &token) const
{
    QString sender = m_connection.baseService();
    sender.remove(0, 1).replace(QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/%1/%2/%3").arg(kind, sender, token);
}
