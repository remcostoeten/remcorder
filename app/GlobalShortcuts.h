#pragma once

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

struct PortalShortcut
{
    QString id;
    QVariantMap properties;
};
using PortalShortcutList = QList<PortalShortcut>;

QDBusArgument &operator<<(QDBusArgument &argument, const PortalShortcut &shortcut);
const QDBusArgument &operator>>(const QDBusArgument &argument, PortalShortcut &shortcut);

Q_DECLARE_METATYPE(PortalShortcut)
Q_DECLARE_METATYPE(PortalShortcutList)

class GlobalShortcuts : public QObject
{
    Q_OBJECT

public:
    struct Definition
    {
        QString id;
        QString description;
        QString preferredTrigger;
    };

    GlobalShortcuts(const QString &appId,
                    const QList<Definition> &definitions,
                    QObject *parent = nullptr,
                    const QDBusConnection &connection = QDBusConnection::connectToBus(QDBusConnection::SessionBus,
                                                                                    QStringLiteral("remcorder-shortcuts")),
                    const QString &service = QStringLiteral("org.freedesktop.portal.Desktop"));

    bool available() const { return m_version > 0; }
    bool bound() const { return !m_triggers.isEmpty(); }
    QVariantList shortcuts() const;

    void enable();
    void configure();
    void disable();

signals:
    void changed();
    void activated(const QString &id);
    void failed(const QString &message);

private slots:
    void handleResponse(uint response, const QVariantMap &results, const QDBusMessage &message);
    void handleActivated(const QDBusObjectPath &session,
                         const QString &id,
                         qulonglong timestamp,
                         const QVariantMap &options);
    void handleShortcutsChanged(const QDBusObjectPath &session, const PortalShortcutList &shortcuts);

private:
    using Handler = std::function<void(uint, const QVariantMap &)>;

    void probe();
    void createSession();
    void bind();
    void request(const QString &method, QVariantList arguments, QVariantMap options, Handler handler);
    void applyShortcuts(const PortalShortcutList &shortcuts);
    QString objectPath(const QString &kind, const QString &token) const;

    QString m_appId;
    QList<Definition> m_definitions;
    QDBusConnection m_connection;
    QString m_service;
    uint m_version = 0;
    bool m_wanted = false;
    bool m_creating = false;
    QString m_session;
    QHash<QString, QString> m_triggers;
    QHash<QString, Handler> m_pending;
    int m_tokenCounter = 0;
};
