// Feature-conformance test for ANTS-1723 — workflow_state MCP tool.
// See tests/features/mcp_workflow_state/spec.md.

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>

#include "remotecontrol.h"
#include "rootprovider.h"

#include "../../_support/srcgrep.h"

#include <string>

// INV-6: CallerCwdContract::Required registered
TEST(McpWorkflowState, Inv6CallerCwdRequired) {
        // ANTS-2067 — match the actual contract row (proximity), not the two
    // tokens "workflow_state" and "Required" appearing anywhere in the
    // (large) file. Whitespace-normalised to survive `return` realignment.
    const std::string txt =
        ants_test::squashWhitespace(QByteArray::fromStdString(ants_test::slurpClaudeIntegration()).toStdString());
    EXPECT_NE(txt.find("if (toolName == QStringLiteral(\"workflow_state\")) "
                       "return C::Required;"),
              std::string::npos)
        << "CallerCwdContract::Required must be registered for workflow_state";
}

// INV-1: "found" field emitted in cmdWorkflowState
TEST(McpWorkflowState, Inv1FoundFieldPresent) {
    // ANTS-3833 — the class spans several TUs; read all of them.
    const QByteArray fSrc =
        QByteArray::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(fSrc.isEmpty());
    // ANTS-2067 — scope to the cmdWorkflowState body so an unrelated
    // "found" elsewhere in remotecontrol.cpp can't satisfy this.
    const std::string body = ants_test::slurpFunctionBody(
        fSrc.toStdString(), "RemoteControl::cmdWorkflowState");
    EXPECT_NE(body.find("\"found\""), std::string::npos)
        << "found field missing in cmdWorkflowState";
}

// INV-4: 72h TTL constant present
TEST(McpWorkflowState, Inv4TtlLogicPresent) {
    // ANTS-3833 — the class spans several TUs; read all of them.
    const QByteArray fSrc =
        QByteArray::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(fSrc.isEmpty());
    const QByteArray &txt = fSrc;
    EXPECT_TRUE(txt.contains("kTtlMs") || txt.contains("259200000"))
        << "72h TTL constant (kTtlMs) missing in cmdWorkflowState";
    EXPECT_TRUE(txt.contains("updated_at_ms"))
        << "updated_at_ms field missing";
}

// INV-7: a skill name outside ^[A-Za-z0-9_-]{1,32}$ is refused.
TEST(McpWorkflowState, Inv7SkillNameRegex) {
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    for (const QString &skill : {QStringLiteral("a/b"), QString(33, QLatin1Char('a'))}) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = QDir::currentPath();
        req[QStringLiteral("op")]         = QStringLiteral("get");
        req[QStringLiteral("skill")]      = skill;
        const QJsonObject out = rc.cmdWorkflowState(req).object();
        EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << skill.toStdString();
        EXPECT_TRUE(out.value(QStringLiteral("error")).toString()
                        .contains(QStringLiteral("invalid skill name")))
            << QJsonDocument(out).toJson().toStdString();
    }
}

// INV-2, INV-3, INV-6, INV-8: one set/get/clear round trip and its refusals.
TEST(McpWorkflowState, SetGetClearRoundTrip) {
    QTemporaryDir store;
    ASSERT_TRUE(store.isValid());
    const bool had = qEnvironmentVariableIsSet("ANTS_SESSION_MEMORY_DIR");
    const QByteArray saved = qgetenv("ANTS_SESSION_MEMORY_DIR");
    qputenv("ANTS_SESSION_MEMORY_DIR", store.path().toUtf8());
    const auto restore = qScopeGuard([&] {
        if (had) qputenv("ANTS_SESSION_MEMORY_DIR", saved);
        else     qunsetenv("ANTS_SESSION_MEMORY_DIR");
    });

    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    const auto call = [&](const char *op, QJsonObject req = {}) {
        if (!req.contains(QStringLiteral("caller_cwd")))
            req[QStringLiteral("caller_cwd")] = QDir::currentPath();
        req[QStringLiteral("op")]    = QString::fromLatin1(op);
        req[QStringLiteral("skill")] = QStringLiteral("roundtrip");
        return rc.cmdWorkflowState(req).object();
    };
    const auto code = [](const QJsonObject &o) {
        return o.value(QStringLiteral("code")).toString().toStdString();
    };

    EXPECT_EQ(code(call("set", {{QStringLiteral("phase"), QStringLiteral("p")}})),
              "bad_args");
    EXPECT_EQ(code(call("set", {{QStringLiteral("step"), 1}})), "bad_args");
    EXPECT_EQ(code(call("get", {{QStringLiteral("caller_cwd"), QString()}})),
              "cwd_missing");
    EXPECT_EQ(code(call("get", {{QStringLiteral("caller_cwd"),
                                 QStringLiteral("/nonexistent/ants-wf")}})),
              "cwd_bad");

    const QJsonArray notes{QStringLiteral("n1")};
    ASSERT_TRUE(call("set", {{QStringLiteral("step"), 2},
                             {QStringLiteral("phase"), QStringLiteral("p")},
                             {QStringLiteral("notes"), notes},
                             {QStringLiteral("updated_at_ms"), 1}})
                    .value(QStringLiteral("ok")).toBool());
    const QJsonObject got = call("get");
    EXPECT_TRUE(got.value(QStringLiteral("found")).toBool())
        << QJsonDocument(got).toJson().toStdString();
    const QJsonObject state = got.value(QStringLiteral("state")).toObject();
    EXPECT_EQ(state.value(QStringLiteral("step")).toInt(), 2);
    EXPECT_EQ(state.value(QStringLiteral("phase")).toString(), QStringLiteral("p"));
    EXPECT_EQ(state.value(QStringLiteral("notes")).toArray(), notes);
    // The server's clock, not the caller's value.
    EXPECT_GT(state.value(QStringLiteral("updated_at_ms")).toDouble(), 1e12);

    EXPECT_TRUE(call("clear").value(QStringLiteral("deleted")).toBool());
    const QJsonObject again = call("clear");
    EXPECT_TRUE(again.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(again.value(QStringLiteral("deleted")).toBool(true));
}

// INV-11 (ANTS-3511): arg-validation messages name all missing required
// args and distinguish an absent skill from a malformed one. Scoped to the
// cmdWorkflowState body so an unrelated match elsewhere can't satisfy it.
TEST(McpWorkflowState, Inv11ArgValidationMessages) {
    // ANTS-3833 — the class spans several TUs; read all of them.
    const QByteArray fSrc =
        QByteArray::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(fSrc.isEmpty());
    const std::string body = ants_test::slurpFunctionBody(
        fSrc.toStdString(), "RemoteControl::cmdWorkflowState");
    // Absent op names BOTH required args in one refusal.
    EXPECT_NE(body.find("op and skill are required"), std::string::npos)
        << "absent op must name `skill` as also-required";
    // Absent skill reads as required, not \"invalid\".
    EXPECT_NE(body.find("skill is required"), std::string::npos)
        << "empty/absent skill must refuse with \"skill is required\", "
           "not the regex message";
    // Regex message retained for a present-but-non-conforming skill (INV-7).
    EXPECT_NE(body.find("invalid skill name"), std::string::npos)
        << "present-but-malformed skill keeps the regex message";
}

// INV-9: 4 KiB payload cap
TEST(McpWorkflowState, Inv9PayloadCap) {
    // ANTS-3833 — the class spans several TUs; read all of them.
    const QByteArray fSrc =
        QByteArray::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(fSrc.isEmpty());
    const QByteArray &txt = fSrc;
    EXPECT_TRUE(txt.contains("payload_too_large"))
        << "payload_too_large refusal code missing";
}

// INV-10: wf. dot prefix used (not slash)
TEST(McpWorkflowState, Inv10DotPrefixNotSlash) {
    // ANTS-3833 — the class spans several TUs; read all of them.
    const QByteArray fSrc =
        QByteArray::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(fSrc.isEmpty());
    const QByteArray &txt = fSrc;
    EXPECT_FALSE(txt.contains("\"wf/\""))
        << "slash separator must not be used (not valid in key charset)";
    EXPECT_TRUE(txt.contains("\"wf.\"") || txt.contains("wf."))
        << "dot separator wf.<skill> must be used";
}

// ANTS-6639 — op:set refuses a step that is not a whole int (a fraction, or
// 1e300, whose conversion to int was undefined), and stores a whole one.
// The store is a scratch dir; the write gate wants the server's own cwd.
TEST(McpWorkflowState, Ants6639NonIntegerStepRefused) {
    QTemporaryDir store;
    ASSERT_TRUE(store.isValid());
    const bool had = qEnvironmentVariableIsSet("ANTS_SESSION_MEMORY_DIR");
    const QByteArray saved = qgetenv("ANTS_SESSION_MEMORY_DIR");
    qputenv("ANTS_SESSION_MEMORY_DIR", store.path().toUtf8());
    const auto restore = qScopeGuard([&] {
        if (had) qputenv("ANTS_SESSION_MEMORY_DIR", saved);
        else     qunsetenv("ANTS_SESSION_MEMORY_DIR");
    });

    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    auto set = [&](const QJsonValue &step) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = QDir::currentPath();
        req[QStringLiteral("op")]         = QStringLiteral("set");
        req[QStringLiteral("skill")]      = QStringLiteral("ants6639");
        req[QStringLiteral("phase")]      = QStringLiteral("p");
        req[QStringLiteral("step")]       = step;
        return rc.cmdWorkflowState(req).object();
    };
    for (const double bad : {1.5, 1e300}) {
        const QJsonObject out = set(bad);
        EXPECT_EQ(out.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"))
            << bad << QJsonDocument(out).toJson().toStdString();
    }
    const QJsonObject ok = set(3);
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
}

// ANTS-7434 — workflow_state, build_status and test_results share one
// integer check, so a fix to it reaches all three.
TEST(McpWorkflowState, Ants7434OneIntegerCheck) {
    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_EQ(ants_test::countOccurrences(rc, "static bool isExactInt("), 1u);
    for (const char *fn : {"RemoteControl::cmdWorkflowState",
                           "RemoteControl::cmdBuildStatus",
                           "RemoteControl::cmdTestResults"}) {
        const std::string body = ants_test::slurpFunctionBody(rc, fn);
        EXPECT_EQ(body.find("toDouble() != "), std::string::npos)
            << fn << ": a hand-written copy of the check";
    }
    EXPECT_NE(ants_test::slurpFunctionBody(rc, "RemoteControl::cmdWorkflowState")
                  .find("isExactInt("), std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(rc, "parseRecordArgs")
                  .find("isExactInt("), std::string::npos);
}

// ANTS-7990 — build_status and test_results share one set of op and
// op=record argument checks.
TEST(McpWorkflowState, Ants7990RecordArgChecksAreShared) {
    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_EQ(ants_test::countOccurrences(rc, "static RecordArgs parseRecordArgs("), 1u);
    EXPECT_EQ(ants_test::countOccurrences(rc, "must be non-empty for"), 1u);
    for (const char *fn : {"RemoteControl::cmdBuildStatus",
                           "RemoteControl::cmdTestResults"}) {
        const std::string body = ants_test::slurpFunctionBody(rc, fn);
        EXPECT_NE(body.find("parseRecordArgs("), std::string::npos) << fn;
        EXPECT_NE(body.find("checkRootAndOp("), std::string::npos) << fn;
    }
}
