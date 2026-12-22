// The global-shortcuts portal reports every failure — see spec.md.
// ANTS-5081. Source-scrape of src/globalshortcutsportal.cpp; INV-8 calls
// the Response slot directly.

#include "globalshortcutsportal.h"

#include <QDBusMessage>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QSignalSpy>
#include <QString>
#include <QVariantMap>

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"


namespace {

QString readSrc(const QString &name) {
    const QDir src = QDir(QStringLiteral(SRC_DIR));
    QFile f(src.filePath(name));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString portalSource() {
    return readSrc(QStringLiteral("globalshortcutsportal.cpp"));
}

QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int brace = src.indexOf(QChar('{'), start);
    if (brace < 0) return QString();
    int depth = 1;
    int i = brace + 1;
    while (i < src.size() && depth > 0) {
        if (src.at(i) == QChar('{')) ++depth;
        else if (src.at(i) == QChar('}')) --depth;
        ++i;
    }
    return src.mid(brace, i - brace);
}

}  // namespace

// INV-1
TEST(PortalFailurePaths, BindShortcutsReplyIsWatched) {
    const QString src = portalSource();
    ASSERT_FALSE(src.isEmpty()) << "globalshortcutsportal.cpp not readable";
    const int call = src.indexOf(QStringLiteral("QStringLiteral(\"BindShortcuts\")"));
    ASSERT_GE(call, 0) << "BindShortcuts call not found";
    // Scoped to flushPending: the destructor's Session.Close is a deliberate
    // fire-and-forget asyncCall (portal_session_close).
    const QString flush = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::flushPending()"));
    ASSERT_FALSE(flush.isEmpty()) << "flushPending not found";
    // The watcher's own lambda: the timeout after it also fails the session.
    const QString watcher = QString::fromStdString(ants_test::regionBetween(
        flush.toStdString(), "QDBusPendingCallWatcher::finished",
        "QTimer::singleShot"));
    ASSERT_FALSE(watcher.isEmpty())
        << "the BindShortcuts reply is discarded, so an error never fails the session";
    EXPECT_TRUE(watcher.contains(QStringLiteral("failPermanently(")));  // INV-6
    EXPECT_FALSE(flush.contains(QStringLiteral("    m_bus.asyncCall(msg);\n")))
        << "BindShortcuts is still a bare asyncCall whose reply nobody reads";
}

// INV-2
TEST(PortalFailurePaths, OnDemandPortalIsAvailable) {
    const QString body = functionBody(portalSource(),
        QStringLiteral("bool GlobalShortcutsPortal::isAvailable()"));
    ASSERT_FALSE(body.isEmpty()) << "isAvailable not found";
    EXPECT_TRUE(body.contains(QStringLiteral("activatableServiceNames()")))
        << "an on-demand portal that has not started yet is reported unavailable";
}

// INV-3
TEST(PortalFailurePaths, BindsAreSentBeforeSessionReady) {
    const QString body = functionBody(portalSource(),
        QStringLiteral("void GlobalShortcutsPortal::onCreateSessionResponse("));
    ASSERT_FALSE(body.isEmpty()) << "onCreateSessionResponse not found";
    const int flush = body.indexOf(QStringLiteral("flushPending();"));
    const int ready = body.indexOf(QStringLiteral("emit sessionReady();"));
    ASSERT_GE(flush, 0);
    ASSERT_GE(ready, 0);
    EXPECT_LT(flush, ready) << "sessionReady fires before BindShortcuts is sent";
}

// INV-4
TEST(PortalFailurePaths, CreateSessionTimesOut) {
    const QString src = portalSource();
    const QString create = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::createSession()"));
    ASSERT_FALSE(create.isEmpty()) << "createSession not found";
    EXPECT_TRUE(create.contains(QStringLiteral("m_createSessionTimer.start()")))
        << "CreateSession has no timeout, so a missing Response queues every bind";

    const QString ctor = functionBody(src,
        QStringLiteral("GlobalShortcutsPortal::GlobalShortcutsPortal(QObject *parent)"));
    ASSERT_FALSE(ctor.isEmpty()) << "constructor not found";
    const int timeout = ctor.indexOf(QStringLiteral("&QTimer::timeout"));
    ASSERT_GE(timeout, 0) << "nothing handles the CreateSession timeout";
    const QString handler = ctor.mid(timeout);
    EXPECT_TRUE(handler.contains(QStringLiteral("endCreateSession();")))
        << "a timed-out CreateSession keeps its Response match";
    EXPECT_TRUE(handler.contains(QStringLiteral("failPermanently(")));  // INV-6

    const int watched = create.indexOf(QStringLiteral("QDBusPendingCallWatcher::finished"));
    ASSERT_GE(watched, 0) << "the CreateSession reply is not watched";
    EXPECT_TRUE(create.mid(watched).contains(QStringLiteral("endCreateSession();")))
        << "an error reply leaves the CreateSession timeout running";

    const QString response = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::onCreateSessionResponse("));
    EXPECT_TRUE(response.contains(QStringLiteral("endCreateSession();")))
        << "a Response that arrives does not end the CreateSession request";
    const QString end = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::endCreateSession()"));
    ASSERT_FALSE(end.isEmpty()) << "endCreateSession not found";
    EXPECT_TRUE(end.contains(QStringLiteral("m_createSessionTimer.stop();")))
        << "a Response that arrives does not cancel the timeout";
    EXPECT_TRUE(end.contains(QStringLiteral("detachResponseSlots(m_createSessionReqPath);")))
        << "an ended CreateSession keeps its Response match";
}

// ANTS-7453 — the CreateSession teardown and the Response slot strings are
// written once each.
TEST(PortalFailurePaths, CreateSessionTeardownAndSlotStringsAreShared) {
    const QString src = portalSource();
    EXPECT_EQ(src.count(QStringLiteral("m_createSessionReqPath.clear();")), 1)
        << "the CreateSession teardown is written out again instead of endCreateSession()";
    EXPECT_EQ(src.count(QStringLiteral("SLOT(onCreateSessionResponse(")), 1)
        << "the CreateSession slot string is spelled more than once";
    EXPECT_EQ(src.count(QStringLiteral("SLOT(onBindShortcutsResponse(")), 1)
        << "the BindShortcuts slot string is spelled more than once";
}

// INV-5
TEST(PortalFailurePaths, EachBindResponseDetachesItsOwnPath) {
    const QString response = functionBody(portalSource(),
        QStringLiteral("void GlobalShortcutsPortal::onBindShortcutsResponse("));
    ASSERT_FALSE(response.isEmpty()) << "onBindShortcutsResponse not found";
    EXPECT_TRUE(response.contains(QStringLiteral("detachResponseSlots(message.path());")))
        << "the Response detaches a remembered path, not its own";
    EXPECT_FALSE(readSrc(QStringLiteral("globalshortcutsportal.h"))
                     .contains(QStringLiteral("m_bindShortcutsReqPath")))
        << "one member still holds the BindShortcuts request path, so a second flush overwrites it";
}

// INV-6
TEST(PortalFailurePaths, EveryFailureCleansUpOneWay) {
    const QString src = portalSource();
    const QString fail = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::failPermanently("));
    ASSERT_FALSE(fail.isEmpty()) << "failPermanently not found";
    EXPECT_TRUE(fail.contains(QStringLiteral("m_pending.clear();")))
        << "a failed portal keeps binds it will never send";
    EXPECT_TRUE(fail.contains(QStringLiteral("emit sessionFailed(reason);")));
    EXPECT_EQ(src.count(QStringLiteral("m_permanentlyFailed = true;")), 1)
        << "a failure path sets the latch itself instead of calling failPermanently";
    EXPECT_TRUE(fail.contains(QStringLiteral("m_permanentlyFailed = true;")));
    EXPECT_FALSE(src.contains(QStringLiteral("m_sessionHandle.clear()")))
        << "a failure drops the session handle, so the destructor never closes the session";
}

// INV-7 (ANTS-6625)
TEST(PortalFailurePaths, BindShortcutsTimesOut) {
    const QString src = portalSource();
    const QString flush = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::flushPending()"));
    ASSERT_FALSE(flush.isEmpty()) << "flushPending not found";
    EXPECT_TRUE(flush.contains(QStringLiteral("m_bindsInFlight.insert(reqPath);")))
        << "a bind is not recorded as in flight";
    const int timer = flush.indexOf(QStringLiteral("QTimer::singleShot(kBindShortcutsTimeoutMs"));
    ASSERT_GE(timer, 0)
        << "BindShortcuts has no timeout, so a missing Response leaves the shortcut unbound silently";
    const QString handler = flush.mid(timer);
    EXPECT_TRUE(handler.contains(QStringLiteral("if (!m_bindsInFlight.remove(reqPath)) return;")))
        << "the timeout fails a bind that already finished";
    EXPECT_TRUE(handler.contains(QStringLiteral("failPermanently(")));  // INV-6
    // The error-reply path must not fail a bind the timeout already failed.
    EXPECT_EQ(flush.count(QStringLiteral("if (!m_bindsInFlight.remove(reqPath)) return;")), 2)
        << "the error reply and the timeout do not share one outcome per bind";

    const QString response = functionBody(src,
        QStringLiteral("void GlobalShortcutsPortal::onBindShortcutsResponse("));
    EXPECT_TRUE(response.contains(QStringLiteral("m_bindsInFlight.remove(message.path());")))
        << "a Response that arrives does not cancel the timeout";
}

// INV-8 (ANTS-6985) — a Response for a bind no longer in flight, one the
// timeout or the error reply already failed, fails nothing a second time.
// Calls the slot directly; no portal or D-Bus call is made.
TEST(PortalFailurePaths, LateBindResponseDoesNotFailTwice) {
    GlobalShortcutsPortal portal;
    QSignalSpy failed(&portal, &GlobalShortcutsPortal::sessionFailed);
    const QDBusMessage late = QDBusMessage::createSignal(
        QStringLiteral("/org/freedesktop/portal/desktop/request/1_0/ants_bind_late"),
        QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"));
    ASSERT_TRUE(QMetaObject::invokeMethod(&portal, "onBindShortcutsResponse",
                                          Qt::DirectConnection, Q_ARG(uint, 2u),
                                          Q_ARG(QVariantMap, QVariantMap()),
                                          Q_ARG(QDBusMessage, late)));
    EXPECT_EQ(failed.count(), 0)
        << "a rejected Response for a bind that already failed emits sessionFailed again";
}
