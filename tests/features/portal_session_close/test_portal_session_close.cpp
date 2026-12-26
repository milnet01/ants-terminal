// Feature-conformance test for spec.md —
//
// Source-grep test. GlobalShortcutsPortal must declare a destructor
// in the header AND define one in the cpp that issues an async
// Session.Close on a non-empty session handle.

#include "../../_support/expect.h"

#include <cstdio>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_GLOBALSHORTCUTSPORTAL_H_PATH
#  error "SRC_GLOBALSHORTCUTSPORTAL_H_PATH compile definition required"
#endif
#ifndef SRC_GLOBALSHORTCUTSPORTAL_CPP_PATH
#  error "SRC_GLOBALSHORTCUTSPORTAL_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

// Slice from "GlobalShortcutsPortal::~GlobalShortcutsPortal()" up
// to the matched closing brace.
std::string extractDtor(const std::string &src) {
    return ants_test::slurpFunctionBody(src, "GlobalShortcutsPortal::~GlobalShortcutsPortal()");
}

}  // namespace

TEST(PortalSessionClose, Main) {
    expect_reset();
    const std::string hdr = ants_test::slurpFile(SRC_GLOBALSHORTCUTSPORTAL_H_PATH);
    const std::string cpp = ants_test::slurpFile(SRC_GLOBALSHORTCUTSPORTAL_CPP_PATH);

    // I1 — header declares the destructor with override.
    expect(contains(hdr, "~GlobalShortcutsPortal() override;"),
           "I1/header-declares-virtual-dtor-with-override");

    // I3 — kSessionIface constant exists in the cpp anonymous
    // namespace.
    expect(contains(cpp,
               "kSessionIface = \"org.freedesktop.portal.Session\""),
           "I3/kSessionIface-constant-defined");

    // I2 + I4 — destructor body checks emptiness and dispatches the
    // asyncCall through the Session.Close member.
    const std::string dtor = extractDtor(cpp);
    expect(!dtor.empty(), "extract/dtor-body-found");

    expect(contains(dtor, "if (m_sessionHandle.isEmpty()) return;"),
           "I4/early-return-on-empty-session-handle");

    // The destructor MUST construct the QDBusMessage targeting
    // kSessionIface + "Close" (not kIface — that's GlobalShortcuts,
    // not Session).
    expect(contains(dtor, "QDBusMessage::createMethodCall("),
           "I2/dispatches-via-createMethodCall");
    // The call's own arguments: the portal service, the session's path.
    const std::string args =
        ants_test::regionBetween(dtor, "createMethodCall(", ");");
    expect(contains(args, "QString::fromLatin1(kService)"),
           "I2/sent-to-the-portal-service");
    expect(contains(args, "m_sessionHandle"),
           "I2/sent-to-the-session-handle-path");
    expect(contains(args, "kSessionIface"),
           "I2/uses-kSessionIface-constant");
    expect(contains(dtor, "QStringLiteral(\"Close\")"),
           "I2/calls-Close-member");
    expect(contains(dtor, "m_bus.asyncCall(msg)"),
           "I2/uses-asyncCall-fire-and-forget");

    ASSERT_EQ(0, expect_finish());
    std::fprintf(stderr, "\nall invariants hold\n");
    return;
}

