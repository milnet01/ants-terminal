#include "desktopnotices.h"

#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QGuiApplication>
#include <QVariantMap>

#include <utility>

namespace {

const QString kService = QStringLiteral("org.freedesktop.Notifications");
const QString kPath = QStringLiteral("/org/freedesktop/Notifications");

QDBusMessage call(const char *method) {
    return QDBusMessage::createMethodCall(kService, kPath, kService, QLatin1String(method));
}

}  // namespace

DesktopNotices::DesktopNotices(QObject *parent, const QDBusConnection &bus) : QObject(parent), m_bus(bus) {
    if (!m_bus.isConnected()) return;
    // Qt takes these signals from the service's owner only.
    m_bus.connect(kService, kPath, kService, QStringLiteral("ActionInvoked"), this, SLOT(onActionInvoked(uint, QString)));
    m_bus.connect(kService, kPath, kService, QStringLiteral("NotificationClosed"), this,
                  SLOT(onNotificationClosed(uint, uint)));
    m_bus.connect(kService, kPath, kService, QStringLiteral("ActivationToken"), this,
                  SLOT(onActivationToken(uint, QString)));
    // A new service knows none of the old one's notices, and may show other things.
    auto *owner = new QDBusServiceWatcher(kService, m_bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(owner, &QDBusServiceWatcher::serviceOwnerChanged, this,
            [this](const QString &, const QString &, const QString &now) {
        m_shown.clear();
        m_capabilities.clear();
        if (!now.isEmpty()) askCapabilities();
    });
    askCapabilities();
}

void DesktopNotices::askCapabilities() {
    auto *watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call("GetCapabilities")), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QStringList> reply = *w;
        if (!reply.isError()) m_capabilities = reply.value();
    });
}

bool DesktopNotices::show(const QString &key, const QString &title, const QString &body,
                          const QList<Button> &buttons, Chosen chosen, Failed failed) {
    if (!m_capabilities.contains(QLatin1String("actions")) || !m_capabilities.contains(QLatin1String("body"))) return false;
    close(key);
    m_shown.insert(key, {0, std::move(chosen)});
    QStringList actions;
    // The key goes with each button, so that no other notice's press can be taken
    // for this one's, whatever number the desktop gave it.
    for (const Button &button : buttons) actions << key + u' ' + button.id << button.label;
    const bool isMarkup = m_capabilities.contains(QLatin1String("body-markup"));
    const QString app = QGuiApplication::desktopFileName();
    QDBusMessage notify = call("Notify");
    notify << QStringLiteral("Ants Terminal") << uint(0) << app << title << (isMarkup ? body.toHtmlEscaped() : body)
           << actions << QVariantMap{{QStringLiteral("desktop-entry"), app}} << -1;
    auto *watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(notify), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, key, failed = std::move(failed)](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<uint> reply = *w;
        const auto shown = m_shown.find(key);
        if (reply.isError()) {
            if (shown == m_shown.end()) return;
            m_shown.erase(shown);
            if (failed) failed();
        } else if (shown == m_shown.end()) {
            withdraw(reply.value());   // closed before the desktop had shown it
        } else {
            shown->id = reply.value();
        }
    });
    return true;
}

void DesktopNotices::close(const QString &key) {
    const uint id = m_shown.take(key).id;
    if (id > 0) withdraw(id);
}

void DesktopNotices::withdraw(uint id) {
    QDBusMessage message = call("CloseNotification");
    message << id;
    m_bus.asyncCall(message);
}

QString DesktopNotices::keyOf(uint id) const {
    for (auto it = m_shown.cbegin(); it != m_shown.cend(); ++it)
        if (it->id == id && id > 0) return it.key();
    return {};
}

void DesktopNotices::onActionInvoked(uint /*id*/, const QString &action) {
    // The signal tells of every program's notices.
    const Chosen chosen = m_shown.take(action.section(u' ', 0, 0)).chosen;
    if (!chosen) return;
    // Qt gives it to Wayland when a window asks to come to the front, which the
    // desktop refuses without it. A shell started later must not get it.
    if (!m_activationToken.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", m_activationToken.toUtf8());
    chosen(action.section(u' ', 1));
    if (!m_activationToken.isEmpty()) qunsetenv("XDG_ACTIVATION_TOKEN");
    m_activationToken.clear();
}

void DesktopNotices::onNotificationClosed(uint id, uint reason) {
    // One that ran out of time can still be in the desktop's list, with its buttons.
    constexpr uint kExpired = 1;
    if (reason != kExpired) m_shown.remove(keyOf(id));
}

void DesktopNotices::onActivationToken(uint id, const QString &token) {
    // Comes before ActionInvoked.
    if (!keyOf(id).isEmpty()) m_activationToken = token;
}
