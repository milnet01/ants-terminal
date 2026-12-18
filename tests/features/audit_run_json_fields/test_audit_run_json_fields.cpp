// ANTS-7414 / ANTS-5857 — audit_run reads each JSON tool's own field names.
// Contract: spec.md beside this file. The JSON below is each tool's real
// output shape (captured 2026-12-18), trimmed to the fields that matter.

#include <gtest/gtest.h>

#include <QJsonObject>
#include <QString>

#include "auditrunner.h"

namespace {

QJsonObject firstSample(const char *tool, const char *json) {
    const auto c = AuditRunner::internal::parseWithSuppression(
        QString::fromLatin1(tool), QString::fromUtf8(json), 10, {});
    return c.samples.isEmpty() ? QJsonObject{} : c.samples.first().toObject();
}

void expectFields(const QJsonObject &s, const char *file, int line, const char *rule,
                  const char *message, const char *severity) {
    EXPECT_EQ(s.value("file").toString(), QString::fromUtf8(file));
    EXPECT_EQ(s.value("line").toInt(), line);
    EXPECT_EQ(s.value("rule").toString(), QString::fromUtf8(rule));
    EXPECT_EQ(s.value("message").toString(), QString::fromUtf8(message));
    EXPECT_EQ(s.value("severity").toString(), QString::fromUtf8(severity));
}

}  // namespace

// INV-1
TEST(AuditRunJsonFields, Ruff) {
    expectFields(firstSample("ruff", R"([{"code":"F401","filename":"src/app.py",
        "location":{"column":8,"row":1},"message":"unused import"}])"),
        "src/app.py", 1, "F401", "unused import", "");
}

TEST(AuditRunJsonFields, Bandit) {
    expectFields(firstSample("bandit", R"({"results":[{"filename":"src/app.py",
        "issue_severity":"HIGH","issue_text":"shell=True call","line_number":3,
        "test_id":"B602"}]})"),
        "src/app.py", 3, "B602", "shell=True call", "HIGH");
}

TEST(AuditRunJsonFields, Semgrep) {
    expectFields(firstSample("semgrep", R"({"results":[{"check_id":"shell-true",
        "path":"src/app.py","start":{"line":3,"col":1},
        "extra":{"message":"shell=True call","severity":"ERROR"}}]})"),
        "src/app.py", 3, "shell-true", "shell=True call", "ERROR");
}

TEST(AuditRunJsonFields, Gitleaks) {
    expectFields(firstSample("gitleaks", R"([{"RuleID":"github-pat",
        "Description":"GitHub token","StartLine":1,"File":"conf/token.txt",
        "Message":""}])"),
        "conf/token.txt", 1, "github-pat", "GitHub token", "");
}

TEST(AuditRunJsonFields, Shellcheck) {
    expectFields(firstSample("shellcheck", R"([{"file":"scripts/x.sh","line":2,
        "level":"warning","code":2164,"message":"cd may fail"}])"),
        "scripts/x.sh", 2, "SC2164", "cd may fail", "warning");
}

// INV-3 (ANTS-7983) — gitleaks prints its report only where --report-path
// says; without it, it logs "leaks found: N" and prints no JSON.
TEST(AuditRunJsonFields, GitleaksPrintsItsReport) {
    const QStringList argv =
        AuditRunner::internal::toolArgv(QStringLiteral("gitleaks"), QStringLiteral("/proj"));
    const qsizetype at = argv.indexOf(QStringLiteral("--report-path"));
    ASSERT_GE(at, 0) << argv.join(' ').toStdString();
    ASSERT_LT(at + 1, argv.size());
    EXPECT_EQ(argv.at(at + 1), QStringLiteral("-"));
}

// INV-2
TEST(AuditRunJsonFields, GenericShapeStillParses) {
    expectFields(firstSample("semgrep", R"([{"path":"a.py","message":"leak",
        "check_id":"r1","line_number":4,"severity":"WARNING"}])"),
        "a.py", 4, "r1", "leak", "WARNING");
}
