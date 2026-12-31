#pragma once

// ANTS-8109 — desktop notices with buttons, through the desktop's own service
// (org.freedesktop.Notifications). QSystemTrayIcon's messages have no buttons.
// Contract: tests/features/claude_permission_notice/spec.md.

#include <QDBusConnection>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class DesktopNotices : public QObject {
    Q_OBJECT
public:
    struct Button {
        QString id;
        QString label;
    };
    using Chosen = std::function<void(const QString &buttonId)>;
    using Failed = std::function<void()>;

    explicit DesktopNotices(QObject *parent = nullptr, const QDBusConnection &bus = QDBusConnection::sessionBus());

    // Shows a notice that `key`, one word, names. `chosen` is called once, if a
    // button is pressed; `failed` if the desktop could not show the notice after
    // all. False, and nothing shown, where the desktop shows no text with buttons.
    virtual bool show(const QString &key, const QString &title, const QString &body,
                      const QList<Button> &buttons, Chosen chosen, Failed failed);
    virtual void close(const QString &key);

private slots:
    void onActionInvoked(uint id, const QString &action);
    void onNotificationClosed(uint id, uint reason);
    void onActivationToken(uint id, const QString &token);

private:
    struct Shown {
        uint id = 0;   // 0 until the desktop has answered
        Chosen chosen;
    };
    QString keyOf(uint id) const;
    void withdraw(uint id);
    void askCapabilities();

    QDBusConnection m_bus;
    QStringList m_capabilities;   // empty until the desktop has told them
    QHash<QString, Shown> m_shown;
    QString m_activationToken;   // for the press that follows it
};
