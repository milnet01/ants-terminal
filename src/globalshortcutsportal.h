#pragma once

// Freedesktop Portal GlobalShortcuts client (0.6.39).
//
// Wraps the `org.freedesktop.portal.GlobalShortcuts` D-Bus interface so
// Ants can register a true out-of-focus global hotkey on Wayland
// (replacing the KGlobalAccel + GNOME-settings-daemon path the original
// roadmap called for with one compositor-agnostic portal API — the same
// approach the upstream Wayland ecosystem has converged on since 2023).
//
// Responsibility split:
//   - GlobalShortcutsPortal owns the D-Bus handshake: CreateSession →
//     session_handle → BindShortcuts → Activated signal pump.
//   - MainWindow owns policy: which shortcut id maps to which action,
//     debouncing against the in-app QShortcut when both fire.
//
// Availability matrix as of 2026-04:
//   - xdg-desktop-portal-kde    : ✓ (Plasma 6 routes to KGlobalAccel)
//   - xdg-desktop-portal-hyprland : ✓ (built-in GlobalShortcuts impl)
//   - xdg-desktop-portal-wlr    : ✓ (sway, river, ...)
//   - xdg-desktop-portal-gnome  : ✗ (not implemented yet; CreateSession
//     succeeds but BindShortcuts fails — we emit sessionFailed and
//     MainWindow falls back to the in-app QShortcut from 0.6.38)
//   - X11 sessions              : the portal service is typically still
//     running (xdg-desktop-portal is session-bus, not compositor-tied)
//     but global hotkey semantics on X11 are conventionally handled by
//     the desktop's own keybinding manager (KWin keyboard shortcuts,
//     sxhkd, etc.) pointing at `ants-terminal --dropdown`; users who
//     want an in-process path get the QShortcut fallback.

#include <QObject>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QList>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantMap>

class GlobalShortcutsPortal : public QObject {
    Q_OBJECT
public:
    explicit GlobalShortcutsPortal(QObject *parent = nullptr);
    ~GlobalShortcutsPortal() override;

    // Returns true when the xdg-desktop-portal service is registered on
    // the session bus, or can be started on demand (D-Bus activatable,
    // ANTS-5081). Cheap synchronous query — safe to
    // call from a constructor. Does NOT verify the GlobalShortcuts
    // interface is actually implemented by the running portal backend;
    // that can only be detected by dispatching CreateSession and
    // waiting for the Response (see sessionReady / sessionFailed).
    static bool isAvailable();

    // Register (or replace) a single shortcut. Idempotent per id. The
    // actual BindShortcuts D-Bus call is deferred until the session
    // handshake completes; calls made before the session is ready are
    // queued and flushed from onCreateSessionResponse.
    //
    // preferredTrigger uses the freedesktop shortcut syntax
    // ("CTRL+ALT+T", "F12", "LOGO+grave", …). An empty string omits
    // the preferred_trigger property, in which case the compositor
    // presents a configuration UI on first bind (KDE) or accepts the
    // bind with no default (portal behaviour is backend-defined).
    void bindShortcut(const QString &id,
                      const QString &description,
                      const QString &preferredTrigger);

signals:
    // Fired whenever the portal reports a bound shortcut has been
    // triggered. shortcutId matches the id passed to bindShortcut().
    void activated(const QString &shortcutId);

    // Emitted once the session exists and BindShortcuts has been SENT,
    // before any reply, so it does not mean the binds succeeded. Nothing
    // connects to it today.
    void sessionReady();

    // Fired if any step of the handshake fails. reason is the portal
    // error message (or a synthesised reason string for invariant
    // violations like missing session_handle in the response).
    void sessionFailed(const QString &reason);

private slots:
    // D-Bus signal handlers. Must be slots (not lambdas) because
    // QDBusConnection::connect() takes a SLOT()-string target.
    void onCreateSessionResponse(uint response, const QVariantMap &results);
    // ANTS-5081 — takes the message so each Response detaches its own
    // request path; binds can overlap.
    void onBindShortcutsResponse(uint response, const QVariantMap &results,
                                 const QDBusMessage &message);
    void onActivatedSignal(const QDBusObjectPath &sessionHandle,
                           const QString &shortcutId,
                           qulonglong timestamp,
                           const QVariantMap &options);

private:
    struct PendingBind {
        QString id;
        QString description;
        QString trigger;
    };

    void createSession();
    void flushPending();
    QString predictRequestPath(const QString &handleToken) const;
    void detachResponseSlots(const QString &requestPath);
    void endCreateSession();
    // ANTS-6190 — the one way any step of the handshake fails.
    void failPermanently(const QString &reason);

    QDBusConnection m_bus;
    QString m_sessionHandle;                // empty until the handshake completes
    QString m_createSessionReqPath;          // per-request, reset on completion
    bool m_sessionPending = false;           // CreateSession in flight
    // ANTS-5081 — a portal that never sends the CreateSession Response
    // would otherwise leave the session pending and queue every bind.
    static constexpr int kCreateSessionTimeoutMs = 30000;
    QTimer m_createSessionTimer;
    // Each BindShortcuts request path whose Response, error reply or
    // timeout has not arrived yet; whichever comes first removes it.
    static constexpr int kBindShortcutsTimeoutMs = 30000;
    QSet<QString> m_bindsInFlight;
    // ANTS-1152 — terminal-failure latch, set by failPermanently() on
    // every failed portal response or DBus reply error. Once latched, every
    // subsequent bindShortcut() call early-returns with a
    // sessionFailed signal — the failure is treated as
    // process-permanent. Today's only caller (MainWindow's
    // QuakeMode setup) fires once at startup, but a future
    // config-reload / "Reload Plugins" path that re-bound
    // shortcuts would otherwise re-enter the failure loop the
    // 0.7.67 ANTS-1142 H-1 fix tried to close.
    bool m_permanentlyFailed = false;
    QList<PendingBind> m_pending;
};
