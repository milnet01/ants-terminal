// ANTS-1351 v1 — source-scrape regression test for audit_run.
// v1 covers the infrastructure invariants; behavioural tests
// (cap timing, env scrub, real tool spawning) land in v2.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"
#include "auditrunner.h"
#include "auditscope.h"
#include "auditengine.h"  // ANTS-2182 — resolveCompileCommands
#include "claudeintegration.h"
#include "mcpprojection.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#include <QDir>
#include <QFile>

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>   // ANTS-3694 — read the written SARIF back
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QRegularExpression>   // ANTS-3710 — mypy's --exclude is a regex
#include <QSet>
#include <QStandardPaths>   // ANTS-7984 — skip when shellcheck is absent
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cctype>
#include <filesystem>
#include <string>

ANTS_TEST_SCOPE();

namespace {


using ants_test::contains;

}  // namespace

// INV-1 — aggregate cap constant. ANTS-3585 raised the ceiling 240→900 s so a
// per-tool cap up to 300 s isn't re-clamped by the aggregate.
// ANTS-3611 promoted the constant to auditrunner.h, so this asserts the
// real value rather than scraping the .cpp for a byte-exact literal.
TEST(mcp_audit_run, Inv1AggregateCapConstant) {
    expect_reset();
    expect(AuditRunner::kAggregateCapMs == 900'000,
           "INV-1: aggregate cap = 900 s (ANTS-3585)");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — caller_cwd canonicalisation + isDir check.
TEST(mcp_audit_run, Inv2PathValidationCanonical) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "callerFi.canonicalFilePath()"),
           "INV-2: canonicalFilePath called on caller_cwd");
    expect(contains(cpp, "QFileInfo(canonProject).isDir()"),
           "INV-2: isDir check on canonical path");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — Required contract.
TEST(mcp_audit_run, Inv3RequiredContract) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "QStringLiteral(\"audit_run\"))          return C::Required"),
           "INV-3: audit_run classified Required");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — SIGTERM-then-SIGKILL pattern.
TEST(mcp_audit_run, Inv5TerminateThenKill) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "proc->terminate()") &&
           contains(cpp, "proc->kill()"),
           "INV-5: terminate then kill on cap exceed");
    expect(contains(cpp, "kKillGraceMs"),
           "INV-5: 2 s kill grace constant");
    EXPECT_EQ(0, expect_failures());
}

// INV-9 — inline in-flight gate.
TEST(mcp_audit_run, Inv9InFlightGateInline) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    expect(contains(h, "m_verbInFlight"),
           "INV-9: m_verbInFlight QHash member declared");
    expect(contains(h, "verbInFlightTryAcquire"),
           "INV-9: tryAcquire helper declared");
    expect(contains(h, "verbInFlightRelease"),
           "INV-9: release helper declared");
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "verbInFlightTryAcquire("),
           "INV-9: gate acquired in audit_run dispatch");
    expect(contains(mw, "verbInFlightRelease("),
           "INV-9: gate released after run");
    EXPECT_EQ(0, expect_failures());
}

// INV-9b (ANTS-3611) — the stale-slot reap windows must DERIVE from the
// runner's aggregate cap, not re-hardcode it. A reap window shorter than
// the cap frees the slot under a still-running worker, so a second
// audit_run for the same root can start concurrently (defeats INV-9).
TEST(mcp_audit_run, Inv9bReapWindowsDeriveFromAggregateCap) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    expect(contains(h, "AuditRunner::kAggregateCapMs"),
           "INV-9b: kVerbInFlightReapMs derived from the aggregate cap");
    expect(contains(h, "kAuditJobReapMs   = kVerbInFlightReapMs"),
           "INV-9b: the job reaper shares the same derived window");
    // The pre-ANTS-3611 hardcoded 240+30 s window must be gone.
    expect(!contains(h, "270'000"),
           "INV-9b: no stale hardcoded 270'000 reap window remains");
    EXPECT_EQ(0, expect_failures());
}

// INV-9c (ANTS-5090) — the reapers compare a monotonic clock. A wall-clock
// step or a suspend otherwise reads as elapsed time and reaps a live slot,
// letting two sweeps run on one project. A clock step cannot be staged from
// a test, so this is a source scrape.
TEST(mcp_audit_run, Inv9cReapersUseTheMonotonicClock) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const std::string acquire = ants_test::slurpFunctionBody(
        cpp, "ClaudeIntegration::verbInFlightTryAcquire(");
    const std::string reg = ants_test::slurpFunctionBody(
        cpp, "ClaudeIntegration::auditJobRegister(");
    const std::string poll = ants_test::slurpFunctionBody(
        cpp, "ClaudeIntegration::auditJobPollEnvelope(");
    expect(contains(acquire, "const qint64 now = monotonicNowMs();") &&
               contains(acquire, "now - it.value().startedMonoMs > kVerbInFlightReapMs"),
           "INV-9c: the in-flight reaper compares monotonic starts");
    expect(contains(reg, "const qint64 now = monotonicNowMs();") &&
               contains(reg, "now - it.value().startedMonoMs > kAuditJobReapMs") &&
               !contains(reg, "currentMSecsSinceEpoch"),
           "INV-9c: the audit-job reaper compares monotonic starts");
    expect(contains(poll, "monotonicNowMs() - j.startedMonoMs"),
           "INV-9c: a running job's elapsed_ms is monotonic");
    EXPECT_EQ(0, expect_failures());
}

// INV-10 — env allowlist/blocklist + tool resolve cache.
TEST(mcp_audit_run, Inv10EnvScrubToolResolve) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "kEnvAllowlist"),
           "INV-10: env allowlist declared");
    expect(contains(cpp, "kEnvBlocklist"),
           "INV-10: env blocklist declared");
    expect(contains(cpp, "SSH_AUTH_SOCK"),
           "INV-10: SSH_AUTH_SOCK on blocklist");
    expect(contains(ants_test::slurpFunctionBody(cpp, "kEnvAllowlist() {"),
                    "QStringLiteral(\"PATH\")"),
           "INV-10: PATH on allowlist");
    expect(contains(cpp, "AWS_"),
           "INV-10: AWS_* prefix block");
    expect(contains(cpp, "QStandardPaths::findExecutable"),
           "INV-10: absolute-path tool resolution");
    expect(contains(cpp, "kToolResolveCacheTtlMs"),
           "INV-10: 60 s TTL cache constant");
    EXPECT_EQ(0, expect_failures());
}

// INV-13 — sample-message 256 B cap (behavioural).
TEST(mcp_audit_run, Inv13MessageCap) {
    expect_reset();
    QString shortMsg = QStringLiteral("hello");
    expect(AuditRunner::internal::capMessage(shortMsg) == shortMsg,
           "INV-13: short message passes through unchanged");
    QString longMsg(1024, QLatin1Char('x'));
    const QString capped = AuditRunner::internal::capMessage(longMsg);
    expect(capped.toUtf8().size() <= 256,
           "INV-13: long message capped to ≤ 256 B");
    expect(capped.endsWith(QStringLiteral("…")),
           "INV-13: capped message ends with ellipsis");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-6776 — the cap never splits a character: a cut that lands inside
// one, or just after one, leaves no U+FFFD and keeps every whole character.
TEST(mcp_audit_run, Ants6776CapMessageKeepsWholeCharacters) {
    // "é" is 2 bytes; the cut (cap - 3) is odd, so it lands inside one.
    const QString inside = AuditRunner::internal::capMessage(QString(200, QChar(0xE9)));
    EXPECT_FALSE(inside.contains(QChar(0xFFFD))) << "a cut inside a character";
    // An ASCII lead shifts the cut to just after a whole "é".
    const QString after = AuditRunner::internal::capMessage(
        QStringLiteral("x") + QString(200, QChar(0xE9)));
    EXPECT_FALSE(after.contains(QChar(0xFFFD))) << "a cut just after a character";
    EXPECT_EQ(after.toUtf8().size(), 256) << "a whole character before the cut was dropped";
}

// INV-10 — the child keeps LC_* and drops what no list names, read back from
// the environment a stand-in tool actually got.
TEST(mcp_audit_run, Inv10ChildEnvironmentKeepsLcOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString seen = tmp.filePath(QStringLiteral("seen.env"));
    QFile tool(tmp.filePath(QStringLiteral("ruff")));
    ASSERT_TRUE(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\nenv > '" + seen.toUtf8() + "'\necho '[]'\n");
    tool.close();
    ASSERT_TRUE(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                    QFileDevice::ExeOwner));
    const QByteArray savedPath = qgetenv("PATH");
    qputenv("PATH", tmp.path().toLocal8Bit() + ":/usr/bin:/bin");
    qputenv("LC_ANTS_PROBE", "1");
    qputenv("AWS_ANTS_PROBE", "1");
    qputenv("ANTS_NOT_LISTED", "1");
    AuditRunner::RunRequest req;
    req.projectRoot = tmp.path();
    req.tools = {QStringLiteral("ruff")};
    AuditRunner::runAudit(req);
    qputenv("PATH", savedPath);
    qunsetenv("LC_ANTS_PROBE");
    qunsetenv("AWS_ANTS_PROBE");
    qunsetenv("ANTS_NOT_LISTED");

    QFile got(seen);
    ASSERT_TRUE(got.open(QIODevice::ReadOnly)) << "the stand-in tool never ran";
    const QByteArray env = got.readAll();
    EXPECT_TRUE(env.contains("LC_ANTS_PROBE=1"));
    EXPECT_FALSE(env.contains("AWS_ANTS_PROBE"));
    EXPECT_FALSE(env.contains("ANTS_NOT_LISTED"));
}

// INV-13 — the sample cascade: 10 kept while the reply fits, else 5, else 3.
TEST(mcp_audit_run, Inv13SampleCascade) {
    const struct { int messageBytes; int kept; } rows[] = {
        {100, 10}, {3000, 5}, {6000, 3}};
    for (const auto &row : rows) {
        QHash<QString, AuditRunner::ToolResult> byTool;
        AuditRunner::ToolResult &t = byTool[QStringLiteral("ruff")];
        for (int i = 0; i < 10; ++i)
            t.samples.append(QJsonObject{
                {QStringLiteral("message"), QString(row.messageBytes, QLatin1Char('x'))}});
        bool trimmed = false;
        AuditRunner::internal::trimSamplesCascade(byTool, trimmed);
        EXPECT_EQ(byTool.value(QStringLiteral("ruff")).samples.size(), row.kept)
            << row.messageBytes;
        EXPECT_EQ(trimmed, row.kept < 10) << row.messageBytes;
    }
}

// INV-15 — scope tag sanitisation (source anchor).
TEST(mcp_audit_run, Inv15ScopeTagRegex) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "^[A-Za-z0-9._/+-]{1,128}$"),
           "INV-15: tag sanitisation regex present");
    expect(contains(cpp, "!tag.startsWith(QLatin1Char('-'))"),
           "INV-15: leading-'-' reject");
    EXPECT_EQ(0, expect_failures());
}

// INV-16 — range check refusals.
TEST(mcp_audit_run, Inv16CapRanges) {
    expect_reset();
    // Hermetic projectRoot — never use real /tmp here, as
    // AuditRunner::runAudit may now (post AR-1) walk for src/ to
    // auto-detect a compile-commands path. A QTemporaryDir keeps the
    // refusal-path-only contract intact.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid()) << "INV-16: QTemporaryDir setup";
    const QString root = tmp.path();

    AuditRunner::RunRequest bad1;
    bad1.projectRoot = root;
    bad1.capPerToolSeconds = 4;  // < 5
    AuditRunner::RunResult r1 = AuditRunner::runAudit(bad1);
    expect(!r1.ok && r1.code == QStringLiteral("bad_args"),
           "INV-16: cap < 5 → bad_args");

    AuditRunner::RunRequest bad2;
    bad2.projectRoot = root;
    bad2.capPerToolSeconds = 301;  // > 300 (ANTS-3585 raised ceiling from 60)
    AuditRunner::RunResult r2 = AuditRunner::runAudit(bad2);
    expect(!r2.ok && r2.code == QStringLiteral("bad_args"),
           "INV-16: cap > 300 → bad_args");

    AuditRunner::RunRequest bad3;
    bad3.projectRoot = root;
    bad3.topFindingsCount = 101;
    AuditRunner::RunResult r3 = AuditRunner::runAudit(bad3);
    expect(!r3.ok && r3.code == QStringLiteral("bad_args"),
           "INV-16: top_findings_count > 100 → bad_args");
    EXPECT_EQ(0, expect_failures());
}

// Schema — descriptor block registered with audit_run name.
TEST(mcp_audit_run, SchemaDescriptorRegistered) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "t[\"name\"] = \"audit_run\""),
           "schema: audit_run descriptor present");
    expect(contains(cpp, "ANTS-1351 — audit_run"),
           "schema: ANTS-1351 anchor in descriptor block");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1456 AR-1/AR-2 — toolArgv auto-detects src/ for flat-layout
// projects so cppcheck/bandit don't silently fail on the missing
// hardcoded path.
TEST(mcp_audit_run, Ants1456SrcAutoDetect) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "hasSrcDir"),
           "AR-1: toolArgv must branch on hasSrcDir");
    expect(contains(cpp,
               "QFileInfo(\n        projectRoot + QLatin1String(\"/src\"))"),
           "AR-1: src/ existence is probed via QFileInfo");
    expect(contains(cpp, "const QString srcRoot ="),
           "AR-1: srcRoot constant captures the chosen scan path");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-5045 — ANTS-1456 AR-3/AR-4 let the audited project's
// .audit-config.json replace a tool's argv. A cloned project could use it to
// make a tool write any file or run code (cppcheck --addon), so it is gone.
// Comments are stripped: the history may still name the old loader.
TEST(mcp_audit_run, Ants5045NoProjectArgvOverride) {
    expect_reset();
    const std::string cpp = ants_test::stripComments(
        ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH));
    expect(!cpp.empty(), "ANTS-5045: auditrunner.cpp readable");
    expect(!contains(cpp, "loadProjectAuditConfig"),
           "ANTS-5045: no project audit-config loader");
    expect(!contains(cpp, "audit-config.json"),
           "ANTS-5045: no audit-config.json path is probed");
    expect(!contains(cpp, "projectConfig"),
           "ANTS-5045: toolArgv takes no project argv override");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1456 AR-5 — SARIF emit exposes config-warning signal.
TEST(mcp_audit_run, Ants1456SarifConfigWarningProperty) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "executionSuccessfulWithConfigWarnings"),
           "AR-5: SARIF invocation properties carry "
           "executionSuccessfulWithConfigWarnings");
    expect(contains(cpp, "tr.rawCount == 0"),
           "AR-5: the property is set on raw-count-zero clean runs");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1456 AR-6 — audit_run descriptor surfaces scope:"auto" semantics.
TEST(mcp_audit_run, Ants1456ScopeDescriptorClarified) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // Locate the audit_run descriptor block by anchoring on its name.
    const auto pos = ci.find("t[\"name\"] = \"audit_run\"");
    ASSERT_NE(pos, std::string::npos);
    // Bound the probe to the audit_run descriptor block (anchor → its
    // tools.append) rather than a fixed char window: ANTS-1870 grew the
    // scope description past the old 5000-char slice, pushing the "full"
    // guidance out of range. Block-bounding is robust to future growth.
    const auto blockEnd = ci.find("tools.append(t);", pos);
    ASSERT_NE(blockEnd, std::string::npos);
    const std::string region = ci.substr(pos, blockEnd - pos);
    expect(contains(region, "deterministic full sweep"),
           "AR-6: scope description recommends an explicit "
           "since-tag override for deterministic full sweeps");
    expect(contains(region, "ANTS-1456"),
           "AR-6: scope description carries the ANTS-1456 anchor");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2188 INV-17 — raw tool output is secret-scrubbed at the single
// capture point (ToolRecorder::record) before it reaches either sink:
// rawByTool (→ SARIF notification text on disk) or parseToolOutput
// (→ samples / top_findings in the MCP envelope). trivy's
// `--scanners secret` surfaces literal secret values; without this scrub
// they leak verbatim to the .audit_cache SARIF and back to the LLM
// (OWASP LLM06). gitleaks already runs --redact; trivy did not.
TEST(mcp_audit_run, Ants2188RawOutputSecretScrubbed) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "#include \"secretredact.h\""),
           "INV-17: auditrunner.cpp includes secretredact.h");
    // Bound the probe to ToolRecorder::record (anchor → where it stores
    // the result) so the wiring assertions can't be satisfied
    // by an unrelated scrub elsewhere in the file.
    const auto pos = cpp.find("bool ToolRecorder::record(");
    ASSERT_NE(pos, std::string::npos);
    const auto blockEnd = cpp.find("m_r.byTool[tool]", pos);
    ASSERT_NE(blockEnd, std::string::npos);
    const std::string body = cpp.substr(pos, blockEnd - pos);
    expect(contains(body, "SecretRedact::scrub(rawOutput)"),
           "INV-17: record() scrubs rawOutput through SecretRedact::scrub");
    // The scrubbed value — not the raw — must feed BOTH sinks.
    expect(contains(body, "rawByTool[tool] = scrubbed"),
           "INV-17: the scrubbed value feeds rawByTool (SARIF sink), "
           "not the raw output");
    expect(contains(body, "parseToolOutput(tool, scrubbed"),
           "INV-17: the scrubbed value feeds parseToolOutput (findings/"
           "samples sink), not the raw output");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3472 — mypy `note:` lines (informational: [annotation-unchecked],
// the check-untyped-defs hint, "see here" context) must NOT be counted as
// findings by the line-based parser. A deps-less mypy over untyped helpers
// emits them alone; counting them inflates total_actionable and can
// mis-route a /close-phase triage into a phantom fix-pass on a tree the
// gated `mypy` reports clean. Bounded to parseToolOutput's line-based
// section so the guard can't be satisfied by the tool-config `mypy` string.
TEST(mcp_audit_run, Ants3472MypyNoteSeverityExcluded) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    const auto pos = cpp.find("Line-based fallback for plain-text tools");
    ASSERT_NE(pos, std::string::npos);
    const auto blockEnd = cpp.find("out.rawCount = located;", pos);
    ASSERT_NE(blockEnd, std::string::npos);
    const std::string body = cpp.substr(pos, blockEnd - pos);
    expect(contains(body, "ANTS-3472"),
           "INV: parseToolOutput carries the ANTS-3472 mypy-note anchor");
    expect(contains(body, "QLatin1String(\"mypy\")") &&
           contains(body, "startsWith(QLatin1String(\"note:\")"),
           "INV: parseToolOutput skips mypy `note:` lines before `located`");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7196 — cppcheck closes a run with "Active checkers: N/M" on a
// nofile:0: location, tagged [checkersReport]. It is a run summary, so one
// real error is one finding, not two.
TEST(mcp_audit_run, Ants7196CppcheckCheckersReportIsNoFinding) {
    const QString raw = QStringLiteral(
        "src/main.c:3:5: error: Array 'a[2]' accessed at index 5, which is out "
        "of bounds. [arrayIndexOutOfBounds]\n"
        "nofile:0:0: information: Active checkers: 115/189 (use "
        "--checkers-report=<filename> to see details) [checkersReport]\n");
    const auto c = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("cppcheck"), raw, 10, {});
    EXPECT_EQ(c.rawCount, 1);
    EXPECT_EQ(c.findingsCount, 1);
}

// ANTS-3590 — parseToolOutput's JSON branch must DROP an entry that yields no
// file, no message AND no rule (e.g. trivy's native `Results[]` are per-target
// containers, so a clean scan emits one such empty entry that would otherwise
// become a blank placeholder SARIF result reading as "1 actionable"). Bounded
// to the JSON branch so a plain-text tool line can't satisfy the guard.
TEST(mcp_audit_run, Ants3590DropsEmptyJsonEntries) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    const auto pos = cpp.find("int emptyEntries = 0;");
    ASSERT_NE(pos, std::string::npos);
    const auto blockEnd = cpp.find("Line-based fallback for plain-text tools",
                                   pos);
    ASSERT_NE(blockEnd, std::string::npos);
    const std::string body = cpp.substr(pos, blockEnd - pos);
    expect(contains(body, "ANTS-3590"),
           "INV: parseToolOutput carries the ANTS-3590 empty-entry anchor");
    expect(contains(body, "fileStr.isEmpty() && msg.isEmpty() && "
                          "ruleStr.isEmpty()"),
           "INV: parseToolOutput skips a no-file/no-msg/no-rule JSON entry");
    expect(contains(body, "arr.size() - emptyEntries"),
           "INV: rawCount excludes the dropped empty entries");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2185 INV-18 — scoped positionals are guarded against argv
// option-injection: no tool branch may append the raw scopedPaths; every
// scoped path goes through the ./-guard first. A file named `-rf.cpp` in
// a hostile-clone tree must reach the child tool as a path, not a flag.
TEST(mcp_audit_run, Ants2185ToolArgvAppliesFlagGuard) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(!contains(cpp, "args += scopedPaths"),
           "INV-18: tool branches must append the guarded `scoped` list, "
           "not the raw scopedPaths (argv option-injection)");
    const QStringList argv = AuditRunner::internal::toolArgv(
        QStringLiteral("ruff"), QStringLiteral("/nonexistent-proj"),
        {QStringLiteral("-x.py")});
    expect(argv.contains(QStringLiteral("./-x.py")) &&
               !argv.contains(QStringLiteral("-x.py")),
           "INV-18: toolArgv normalises scoped positionals via the "
           "flag-safe guard");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2185 INV-18 — behavioural: the guard ./-prefixes dash-leading
// relative paths and leaves everything else byte-identical.
TEST(mcp_audit_run, Ants2185FlagSafeScopedPathTransform) {
    expect_reset();
    using AuditRunner::internal::flagSafeScopedPath;
    expect(flagSafeScopedPath(QStringLiteral("-x.cpp"))
               == QStringLiteral("./-x.cpp"),
           "INV-18: a dash-leading relative path is ./-prefixed");
    expect(flagSafeScopedPath(QStringLiteral("--config=evil"))
               == QStringLiteral("./--config=evil"),
           "INV-18: a long-option-shaped name is ./-prefixed");
    // ANTS-6447 — clang-tidy, gcc and javac read `@file` as a response file
    // of further options.
    expect(flagSafeScopedPath(QStringLiteral("@opts"))
               == QStringLiteral("./@opts"),
           "INV-18: an @-leading relative path is ./-prefixed");
    expect(flagSafeScopedPath(QStringLiteral("src/a.py"))
               == QStringLiteral("src/a.py"),
           "INV-18: an ordinary relative path passes through unchanged");
    expect(flagSafeScopedPath(QStringLiteral("/abs/-y.c"))
               == QStringLiteral("/abs/-y.c"),
           "INV-18: an absolute path passes through unchanged "
           "(never flag-parsed)");
    EXPECT_EQ(0, expect_failures());
}

// Dispatch — provider lambda registered in mainwindow.
TEST(mcp_audit_run, DispatchProviderRegistered) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "registerToolProvider(\"audit_run\""),
           "dispatch: audit_run provider registered");
    expect(contains(mw, "AuditRunner::runAudit(req)"),
           "dispatch: provider calls AuditRunner::runAudit");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2182 INV-19 — behavioural: resolveCompileCommands probes the
// canonical build-dir variants and returns the first existing
// compile_commands.json (and prefers `build/` when several exist).
TEST(mcp_audit_run, Ants2182ResolveCompileCommandsProbesBuildDirs) {
    expect_reset();
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString base = root.path();

    // No build dir yet → empty.
    expect(AuditEngine::resolveCompileCommands(base).isEmpty(),
           "INV-19: no compile DB anywhere → empty string");

    // DB only in build-fast/ (a non-`build/` tree) → found there. This is
    // the exact ANTS-2182 case where clazy used to hardcode build/ and get 0.
    ASSERT_TRUE(QDir(base).mkpath(QStringLiteral("build-fast")));
    const QString fastDb =
        base + QStringLiteral("/build-fast/compile_commands.json");
    { QFile f(fastDb); ASSERT_TRUE(f.open(QIODevice::WriteOnly)); f.write("[]"); }
    expect(AuditEngine::resolveCompileCommands(base) == fastDb,
           "INV-19: DB in build-fast/ is resolved when build/ is absent");

    // Now add build/ too → build/ wins (it is first in the probe order).
    ASSERT_TRUE(QDir(base).mkpath(QStringLiteral("build")));
    const QString buildDb =
        base + QStringLiteral("/build/compile_commands.json");
    { QFile f(buildDb); ASSERT_TRUE(f.open(QIODevice::WriteOnly)); f.write("[]"); }
    expect(AuditEngine::resolveCompileCommands(base) == buildDb,
           "INV-19: build/ takes precedence over build-fast/");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3367 — behavioural: resolveBuildDir shares the candidate list +
// probe with resolveCompileCommands but returns the dir NAME (for the
// in-app dialog's clang-tidy/clazy `-p <dir>` shell strings). Same order,
// same precedence; the two stay in lockstep off one list.
TEST(mcp_audit_run, Ants3367ResolveBuildDirReturnsName) {
    expect_reset();
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const QString base = root.path();

    // No build dir yet → empty NAME.
    expect(AuditEngine::resolveBuildDir(base).isEmpty(),
           "ANTS-3367: no compile DB anywhere → empty name");

    // DB only in build-fast/ → the NAME "build-fast" (not a path).
    ASSERT_TRUE(QDir(base).mkpath(QStringLiteral("build-fast")));
    { QFile f(base + QStringLiteral("/build-fast/compile_commands.json"));
      ASSERT_TRUE(f.open(QIODevice::WriteOnly)); f.write("[]"); }
    expect(AuditEngine::resolveBuildDir(base) == QStringLiteral("build-fast"),
           "ANTS-3367: DB in build-fast/ resolves to the name build-fast");

    // build/ added → build/ wins (first in the shared probe order), and the
    // NAME agrees with resolveCompileCommands's PATH (same list, one probe).
    ASSERT_TRUE(QDir(base).mkpath(QStringLiteral("build")));
    { QFile f(base + QStringLiteral("/build/compile_commands.json"));
      ASSERT_TRUE(f.open(QIODevice::WriteOnly)); f.write("[]"); }
    expect(AuditEngine::resolveBuildDir(base) == QStringLiteral("build"),
           "ANTS-3367: build/ takes precedence over build-fast/");
    expect(AuditEngine::resolveCompileCommands(base) ==
               base + QStringLiteral("/build/compile_commands.json"),
           "ANTS-3367: resolveCompileCommands PATH agrees with the NAME");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3367 — source-scrape: the in-app AuditDialog clang-tidy + clazy
// branches resolve their build dir through AuditEngine::resolveBuildDir,
// not an inline copy of the candidate list. Guards against re-inlining the
// {build, build-fast, …} list (the Rule-of-Three / ANTS-1707 miss class).
TEST(mcp_audit_run, Ants3367AuditDialogUsesSharedProbe) {
    expect_reset();
    const std::string cpp = ants_test::slurpAuditDialog();
    expect(contains(cpp, "AuditEngine::resolveBuildDir(m_projectPath)"),
           "ANTS-3367: AuditDialog resolves its build dir via the shared helper");
    expect(!contains(cpp, "\"build-asan\", \"build-workstation\""),
           "ANTS-3367: the inline build-dir candidate list is gone from auditdialog");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2182 INV-19 — source-scrape: the C/C++ tool branches in toolArgv
// resolve the compile DB through the shared helper instead of a bare
// hardcoded `build/compile_commands.json`, and cppcheck drives off
// --project when a DB is present.
TEST(mcp_audit_run, Ants2182ToolArgvUsesCompileDb) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(contains(cpp, "AuditEngine::resolveCompileCommands(projectRoot)"),
           "INV-19: toolArgv resolves the compile DB via the shared helper");
    expect(contains(cpp, "--project="),
           "INV-19: cppcheck drives off --project=<db> when present");
    expect(contains(cpp, "--suppress=missingIncludeSystem"),
           "INV-19: cppcheck suppresses the missingIncludeSystem flood "
           "(no-DB fallback)");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2183 INV-20 — the audit_run descriptor warns that a full sweep can
// trip the client's transport timer and to read results via
// last_audit_summary (the run still completes server-side).
TEST(mcp_audit_run, Ants2183TransportCapDocumented) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto pos = ci.find("t[\"name\"] = \"audit_run\"");
    ASSERT_NE(pos, std::string::npos);
    const auto blockEnd = ci.find("tools.append(t);", pos);
    ASSERT_NE(blockEnd, std::string::npos);
    const std::string region = ci.substr(pos, blockEnd - pos);
    expect(contains(region, "last_audit_summary"),
           "INV-20: descriptor points the caller at last_audit_summary "
           "for long sweeps");
    expect(contains(region, "ANTS-2183"),
           "INV-20: descriptor carries the ANTS-2183 anchor");
    EXPECT_EQ(0, expect_failures());
}

// ─────────────────────────────────────────── ANTS-3394 ──
// scope:"full" must not drown the real findings in build-output / vendored
// noise: each whole-tree (non-scoped) tool invocation carries the default
// exclusion set; a scoped invocation omits it (those files were chosen on
// purpose).
TEST(mcp_audit_run, Ants3394WholeTreeExclusionsApplied) {
    const QString root = QStringLiteral("/nonexistent-proj");
    auto joined = [](const QStringList &a) { return a.join(QLatin1Char(' ')); };

    const QStringList ruff = AuditRunner::internal::toolArgv("ruff", root, {});
    EXPECT_TRUE(ruff.contains(QStringLiteral("--extend-exclude")))
        << "ruff whole-tree run must add --extend-exclude";
    EXPECT_TRUE(joined(ruff).contains(QStringLiteral("dist")))
        << "exclusion set must list dist/";

    const QStringList bandit = AuditRunner::internal::toolArgv("bandit", root, {});
    EXPECT_TRUE(bandit.contains(QStringLiteral("-x")));
    EXPECT_TRUE(joined(bandit).contains(QStringLiteral("node_modules")));

    const QStringList semgrep = AuditRunner::internal::toolArgv("semgrep", root, {});
    EXPECT_TRUE(semgrep.contains(QStringLiteral("--exclude")));
    EXPECT_TRUE(joined(semgrep).contains(QStringLiteral("__pycache__")));

    const QStringList trivy = AuditRunner::internal::toolArgv("trivy", root, {});
    EXPECT_TRUE(trivy.contains(QStringLiteral("--skip-dirs")));
    EXPECT_TRUE(joined(trivy).contains(QStringLiteral("**/dist")));

    const QStringList mypy = AuditRunner::internal::toolArgv("mypy", root, {});
    EXPECT_TRUE(mypy.contains(QStringLiteral("--exclude")));
    EXPECT_TRUE(joined(mypy).contains(QStringLiteral("dist")));
}

TEST(mcp_audit_run, Ants3394ScopedInvocationOmitsExclusions) {
    const QString root = QStringLiteral("/nonexistent-proj");
    const QStringList scoped = {QStringLiteral("app.py")};
    EXPECT_FALSE(AuditRunner::internal::toolArgv("ruff", root, scoped)
                     .contains(QStringLiteral("--extend-exclude")))
        << "a scoped invocation must not re-broaden via exclusions";
    EXPECT_FALSE(AuditRunner::internal::toolArgv("mypy", root, scoped)
                     .contains(QStringLiteral("--exclude")));
}

// ─────────────────────────────────────────── ANTS-3710 ──
// exclude_paths: caller-supplied exclusions ride the same whole-tree path as
// the hardcoded set, and reach cppcheck — which has no hardcoded exclusions
// because it scans src/ (or "." on a flat layout, the case that walks a
// vendored dependency tree).
TEST(mcp_audit_run, Ants3710CallerExclusionsReachEachCapableTool) {
    const QString root = QStringLiteral("/nonexistent-proj");
    const QStringList excl = {QStringLiteral("mingw-deps")};
    auto joined = [](const QStringList &a) { return a.join(QLatin1Char(' ')); };

    const QStringList cppcheck =
        AuditRunner::internal::toolArgv("cppcheck", root, {}, excl);
    EXPECT_TRUE(cppcheck.contains(QStringLiteral("-i")))
        << "cppcheck must receive -i for a caller exclusion";
    EXPECT_TRUE(cppcheck.contains(QStringLiteral("mingw-deps")));

    for (const char *tool : {"ruff", "bandit", "semgrep", "trivy"}) {
        const QStringList a =
            AuditRunner::internal::toolArgv(tool, root, {}, excl);
        EXPECT_TRUE(joined(a).contains(QStringLiteral("mingw-deps")))
            << tool << " must carry the caller exclusion";
    }

    // mypy takes ONE regex, so its entries are QRegularExpression::escape'd
    // ("mingw\-deps") and a literal substring check would miss. Assert the
    // contract that matters: the emitted regex matches a path under the
    // excluded dir, and not a sibling that merely shares the prefix.
    const QStringList mypy =
        AuditRunner::internal::toolArgv("mypy", root, {}, excl);
    const int flagAt = mypy.indexOf(QStringLiteral("--exclude"));
    ASSERT_GE(flagAt, 0) << "mypy must receive --exclude";
    ASSERT_LT(flagAt + 1, mypy.size());
    const QRegularExpression rx(mypy.at(flagAt + 1));
    ASSERT_TRUE(rx.isValid()) << rx.errorString().toStdString();
    EXPECT_TRUE(rx.match(QStringLiteral("mingw-deps/foo.py")).hasMatch());
    EXPECT_FALSE(rx.match(QStringLiteral("mingw-depsx/foo.py")).hasMatch());
}

// The hardcoded set stays off cppcheck: adding build/ and dist/ to it unasked
// would change behaviour for every existing caller.
TEST(mcp_audit_run, Ants3710CppcheckKeepsNoDefaultExclusions) {
    const QString root = QStringLiteral("/nonexistent-proj");
    const QStringList a = AuditRunner::internal::toolArgv("cppcheck", root, {});
    EXPECT_FALSE(a.contains(QStringLiteral("-i")))
        << "no caller exclusions ⇒ cppcheck argv unchanged";
}

// ─────────────────────────────────────────── ANTS-6899 ──
// bandit -x drops a file when an entry fnmatches its whole path OR is a
// substring of it (bandit/core/manager.py, _is_file_included). Replay that
// rule over the emitted entries: a listed dir is skipped, a file whose name
// merely contains a listed word is not.
TEST(mcp_audit_run, Ants6899BanditSkipsDirsNotSubstrings) {
    const QStringList a = AuditRunner::internal::toolArgv(
        "bandit", QStringLiteral("."), {}, {QStringLiteral("src/vendor")});
    const int flagAt = a.indexOf(QStringLiteral("-x"));
    ASSERT_GE(flagAt, 0);
    ASSERT_LT(flagAt + 1, a.size());
    const QStringList entries = a.at(flagAt + 1).split(QLatin1Char(','));
    auto excluded = [&](const QString &path) {
        for (const QString &e : entries) {
            if (path.contains(e)) return true;
            // fnmatch: `*` matches any run, `/` included; anchored.
            QString rx = QRegularExpression::escape(e);
            rx.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
            if (QRegularExpression(QRegularExpression::anchoredPattern(rx))
                    .match(path).hasMatch())
                return true;
        }
        return false;
    };
    EXPECT_TRUE(excluded(QStringLiteral("./env/lib/site.py")));
    EXPECT_TRUE(excluded(QStringLiteral("./src/data/load.py")));
    EXPECT_FALSE(excluded(QStringLiteral("./src/environment.py")));
    EXPECT_FALSE(excluded(QStringLiteral("./metadata.py")));
    EXPECT_FALSE(excluded(QStringLiteral("./builder.py")));
    // A caller's path still matches where bandit scans src/ and its paths
    // carry no leading segment.
    EXPECT_TRUE(excluded(QStringLiteral("src/vendor/lib.py")));
}

// ─────────────────────────────────────────── ANTS-6199 ──
// The headless set holds every directory the GUI audit skips
// (AuditEngine's list, build family included) and still anchors each at a
// path segment.
TEST(mcp_audit_run, Ants6199HeadlessSetHoldsTheSharedSet) {
    const QString root = QStringLiteral("/nonexistent-proj");
    const QStringList shared =
        AuditEngine::trivySkipDirsCsv().split(QLatin1Char(','));
    const QStringList trivy = AuditRunner::internal::toolArgv("trivy", root, {});
    for (const QString &d : shared)
        EXPECT_TRUE(trivy.contains(QStringLiteral("**/") + d))
            << "trivy whole-tree run misses " << d.toStdString();

    const QStringList mypy = AuditRunner::internal::toolArgv("mypy", root, {});
    const int flagAt = mypy.indexOf(QStringLiteral("--exclude"));
    ASSERT_GE(flagAt, 0);
    ASSERT_LT(flagAt + 1, mypy.size());
    const QRegularExpression rx(mypy.at(flagAt + 1));
    ASSERT_TRUE(rx.isValid()) << rx.errorString().toStdString();
    EXPECT_TRUE(rx.match(QStringLiteral("build-asan/gen.py")).hasMatch());
    EXPECT_TRUE(rx.match(QStringLiteral("src/third_party/x.py")).hasMatch());
    EXPECT_FALSE(rx.match(QStringLiteral("builders/x.py")).hasMatch());
    EXPECT_FALSE(rx.match(QStringLiteral("build-asan.py")).hasMatch());
}

// ──────────────────────────────────────── ANTS-4094 ──
// `--library=qt` teaches cppcheck that `emit` is a Qt keyword. On a project
// that is not Qt, an ordinary identifier called `emit` (or signals / slots /
// foreach) then fails to parse, and the WHOLE translation unit gets zero
// coverage — surfacing as one syntaxError while the sweep still looks
// complete. The in-app dialog gates the flag on Qt detection; the headless
// argv hardcoded it, so every non-Qt project paid for Ants being a Qt app.
namespace {
void writeProjectFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(body);
}
}  // namespace

TEST(mcp_audit_run, Ants4094QtLibraryFlagGatedOnQtProject) {
    QTemporaryDir qtProj;
    QTemporaryDir plainProj;
    ASSERT_TRUE(qtProj.isValid());
    ASSERT_TRUE(plainProj.isValid());

    writeProjectFile(qtProj.path() + QStringLiteral("/CMakeLists.txt"),
                     "project(app)\nfind_package(Qt6 REQUIRED COMPONENTS Core)\n");
    // The DOOM shape: C/C++, no Qt anywhere, and an identifier named `emit`.
    writeProjectFile(plainProj.path() + QStringLiteral("/CMakeLists.txt"),
                     "project(doom)\nadd_executable(doom r_vulkan.cpp)\n");
    writeProjectFile(plainProj.path() + QStringLiteral("/r_vulkan.cpp"),
                     "#include <vector>\nvoid f(){std::vector<float> emit;"
                     "emit.push_back(1.f);}\n");

    EXPECT_TRUE(AuditEngine::projectUsesQt(qtProj.path()));
    EXPECT_FALSE(AuditEngine::projectUsesQt(plainProj.path()));

    EXPECT_TRUE(AuditRunner::internal::toolArgv("cppcheck", qtProj.path(), {})
                    .contains(QStringLiteral("--library=qt")))
        << "a Qt project still gets the Qt-aware parse";
    EXPECT_FALSE(AuditRunner::internal::toolArgv("cppcheck", plainProj.path(), {})
                     .contains(QStringLiteral("--library=qt")))
        << "a non-Qt project must not have `emit` treated as a Qt keyword";
}

// Fallback signal: a Qt project whose build file carries no Qt marker
// (qmake, Meson, hand-rolled) is still detected via Q_OBJECT in a header.
TEST(mcp_audit_run, Ants4094QtDetectedViaQObjectHeader) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    writeProjectFile(d.path() + QStringLiteral("/src/widget.h"),
                     "class W : public QWidget { Q_OBJECT\npublic: W(); };\n");
    EXPECT_TRUE(AuditEngine::projectUsesQt(d.path()));
}

// Flat-layout projects have no src/ — the header scan must still find the
// marker at the project root, or every qmake-style flat Qt project silently
// loses the Qt-aware parse.
TEST(mcp_audit_run, Ants4094QtDetectionHandlesFlatLayout) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    writeProjectFile(d.path() + QStringLiteral("/mainwindow.h"),
                     "class M : public QMainWindow { Q_OBJECT\n};\n");
    EXPECT_TRUE(AuditEngine::projectUsesQt(d.path()));
}

// ──────────────────────────────────────── ANTS-4124 ──
// ANTS-4094 added AuditEngine::projectUsesQt because the headless argv and the
// GUI disagreed about what a Qt project is. Leaving the GUI's inline copy in
// place would have kept two implementations of the predicate whose divergence
// caused that bug — and auditdialog.cpp already states the no-drift principle
// for its find / grep / trivy / cppcheck / FeatureCoverage copies.
//
// Source-level, deliberately: detectProject() is private and this codebase
// tests AuditDialog invariants by source-grep (see
// audit_dialog_render_hardening). The BEHAVIOUR the dialog gains by adopting
// the helper — flat-layout detection — is covered above by
// Ants4094QtDetectionHandlesFlatLayout against the helper itself.
TEST(mcp_audit_run, Ants4124DialogUsesTheSharedQtDetector) {
    const std::string dlg = ants_test::slurpAuditDialog();

    EXPECT_NE(dlg.find("AuditEngine::projectUsesQt("), std::string::npos)
        << "the dialog must call the shared detector";

    // The duplicated predicate is gone. Asserted on the CODE shape, not the
    // bare literals: auditdialog.cpp legitimately discusses `find_package(Qt6
    // REQUIRED ...)` in prose for the unrelated version-floor hygiene rule, so
    // banning the substring would forbid an innocent comment and, worse, would
    // pass or fail for reasons unrelated to this invariant.
    EXPECT_EQ(dlg.find("contains(\"find_package(Qt6\")"), std::string::npos)
        << "the dialog still tests the Qt CMake marker itself";
    EXPECT_EQ(dlg.find("contains(\"find_package(Qt5\")"), std::string::npos)
        << "the dialog still tests the Qt CMake marker itself";
    EXPECT_EQ(dlg.find("contains(\"Q_OBJECT\")"), std::string::npos)
        << "the dialog still runs its own Q_OBJECT header scan";

    // The detected-types label is still fed — adopting the helper must not
    // drop the "Qt" chip the dialog shows and populateChecks() reads.
    EXPECT_NE(dlg.find("m_detectedTypes << \"Qt\""), std::string::npos)
        << "the Qt entry must still reach m_detectedTypes";
}

// ─────────────────────────────────────────── ANTS-3395 ──
// A JSON tool's progress bar / log noise must not be parsed as findings.
// bandit emits its Rich progress bar to stderr; merged after the JSON it
// would (pre-fix) break the whole-blob JSON parse and drop the tool into the
// line-based fallback, which manufactures a phantom finding.
TEST(mcp_audit_run, Ants3395BanditProgressBarNotParsedAsFinding) {
    const QString raw =
        QStringLiteral("{\"results\":["
                       "{\"filename\":\"a.py\",\"line_number\":1},"
                       "{\"filename\":\"b.py\",\"line_number\":2}]}\n"
                       "Working... 100%");
    const auto counts =
        AuditRunner::internal::parseWithSuppression("bandit", raw, 10, {});
    EXPECT_EQ(counts.rawCount, 2)
        << "both real JSON findings recovered, progress bar ignored";
    EXPECT_FALSE(counts.aborted);
}

// ANTS-8093 — a log line with brackets of its own, before the report or after it,
// does not lose the findings.
TEST(mcp_audit_run, Ants8093BracketsInALogLineDoNotLoseTheReport) {
    const QString report = QStringLiteral(
        "{\"results\":[{\"filename\":\"a.py\",\"line_number\":1,\"issue_text\":\"a ] and a } in it\"}]}");
    for (const QString &raw : {report + QStringLiteral("\n[warn] skipped {b.py}, see [docs]"),
                               QStringLiteral("[main] INFO running {3}\n") + report}) {
        const auto counts =
            AuditRunner::internal::parseWithSuppression("bandit", raw, 10, {});
        EXPECT_EQ(counts.rawCount, 1) << raw.toStdString();
        EXPECT_FALSE(counts.aborted);
    }
}

// A trivy FATAL run-error means the scan aborted: it must yield zero findings
// (not a phantom finding minted from the timestamp-prefixed log line) and be
// flagged aborted so the runner records it as crashed (incomplete_tools[]).
TEST(mcp_audit_run, Ants3395TrivyFatalRoutedToAbort) {
    const QString raw = QStringLiteral(
        "2026-06-30T20:13:45.123Z\tFATAL\trun error: fs scan error: "
        "walk error: open static/images/x.png: unsupported file");
    const auto counts =
        AuditRunner::internal::parseWithSuppression("trivy", raw, 10, {});
    EXPECT_EQ(counts.rawCount, 0)
        << "a FATAL log line is not a finding";
    EXPECT_TRUE(counts.aborted)
        << "the abort marker must surface so the tool is marked crashed";
}

// ANTS-3605 — the headless audit_run path must dispatch the in-process
// (inProcessRunner) audit lanes — spec↔code / contract-doc / changelog↔test
// drift — that previously fired only when a human opened the GUI Audit dialog
// (auditdialog.cpp populateChecks registers all three autoSelect). A default
// auto-detect sweep (empty tools) at full scope runs them alongside the
// external QProcess tools, so the automated CC/MCP workflow gets the same
// doc-vs-code drift coverage the GUI has.
//
// Hermetic: a QTemporaryDir project carrying one tests/features/*/spec.md that
// cites a back-ticked identifier absent from the whole tree. The spec-drift
// lane (FeatureCoverage::runSpecDriftCheck) must report it and land in
// r.byTool. RED pre-fix (byTool has no in-process lane, it only ran the
// external QProcess tools); GREEN post-fix.
//
// Host-robust: the assertion is on the in-process lane only, so it holds
// whether or not any external audit tool is installed — on a tool-less host
// the INV-14 refusal relaxation lets the auto-detect sweep proceed to the
// lanes instead of returning no_tools_runnable.
TEST(mcp_audit_run, Ants3605InProcessLanesDispatchedHeadless) {
    expect_reset();
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        expect(false, "ANTS-3605: QTemporaryDir setup");
        return;
    }
    const QString root = tmp.path();
    QDir d(root);

    // A src/ tree must exist or runSpecDriftCheck self-disables (returns "").
    ASSERT_TRUE(d.mkpath(QStringLiteral("src")));
    {
        QFile f(root + QStringLiteral("/src/only.cpp"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("int realSymbol() { return 0; }\n");
    }
    // A feature spec citing a token present NOWHERE else in the tree → drift.
    ASSERT_TRUE(d.mkpath(QStringLiteral("tests/features/sentinel")));
    {
        QFile f(root + QStringLiteral("/tests/features/sentinel/spec.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("# spec\n\nThe function `ZzDriftSentinel_absent` was renamed.\n");
    }

    AuditRunner::RunRequest req;
    req.projectRoot = root;
    req.scope       = QStringLiteral("full");  // whole-tree, no git dependency
    // tools left empty → auto-detect sweep, the only mode that runs the
    // whole-project in-process lanes (an explicit tools=[…] request or a
    // narrowed file-diff scope skips them, mirroring the not_file_scoped skip
    // of repo-global tools like gitleaks).
    const AuditRunner::RunResult r = AuditRunner::runAudit(req);

    expect(r.ok, "ANTS-3605: runAudit ok on the hermetic project");
    expect(r.byTool.contains(QStringLiteral("spec_code_drift")),
           "ANTS-3605: spec_code_drift in-process lane ran via headless audit_run");
    if (r.byTool.contains(QStringLiteral("spec_code_drift"))) {
        expect(r.byTool.value(QStringLiteral("spec_code_drift")).rawCount >= 1,
               "ANTS-3605: spec-drift lane reported the absent sentinel token");
    }
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3658 — a per-test ctest TIMEOUT in tests/slow_test_timeouts.cmake is
// keyed by the ctest name `suite.test`. CMake cannot check it: the bundles are
// discovered lazily, so a stale name is silently ignored and the override
// lapses with no diagnostic anywhere.
TEST(mcp_audit_run, Ants3658TimeoutOverrideNamesALiveTest) {
    expect_reset();
    const std::string cmake = ants_test::slurpFile(SLOW_TEST_TIMEOUTS_CMAKE);
    expect(!cmake.empty(), "ANTS-3658: tests/slow_test_timeouts.cmake is readable");

    // A name may live in any bundle, so each is checked against the test
    // sources: a name with no TEST() is ignored by CTest.
    std::string sources;
    const std::filesystem::path testsDir =
        std::filesystem::path(SLOW_TEST_TIMEOUTS_CMAKE).parent_path();
    for (const auto &entry : std::filesystem::recursive_directory_iterator(testsDir)) {
        if (entry.path().extension() != ".cpp") continue;
        for (char ch : ants_test::slurpFile(entry.path().string().c_str()))
            if (!std::isspace(static_cast<unsigned char>(ch))) sources += ch;
    }
    int named = 0;
    const QRegularExpression call(QStringLiteral("set_tests_properties\\(([^)]*?)PROPERTIES"));
    const QRegularExpression name(QStringLiteral("(\\w+)\\.(\\w+)"));
    auto calls = call.globalMatch(QString::fromStdString(cmake));
    while (calls.hasNext()) {
        auto names = name.globalMatch(calls.next().captured(1));
        while (names.hasNext()) {
            const auto m = names.next();
            const std::string args = "(" + m.captured(1).toStdString() + ","
                                     + m.captured(2).toStdString() + ")";
            const bool defined = sources.find("TEST" + args) != std::string::npos
                                 || sources.find("TEST_F" + args) != std::string::npos;
            const std::string why = "slow_test_timeouts.cmake names no TEST(): "
                                    + m.captured(0).toStdString();
            expect(defined, why.c_str());
            ++named;
        }
    }
    expect(named > 1, "the names in slow_test_timeouts.cmake were parsed");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3694 — the SARIF a run writes must carry `level` on every result.
//
// Without it SARIF defaults each result to "warning", so `last_audit_summary`
// counted 2291 warnings and 0 errors over a document that contained a real
// out-of-bounds read and two signed-overflow errors, and the documented
// `severity_floor:"error"` query always returned nothing. The severity was
// present the whole time, as a text prefix inside message.text that no
// consumer parsed.
TEST(mcp_audit_run, Ants3694SeverityRecoveredFromMessagePrefix) {
    expect_reset();
    using AuditRunner::internal::severityFromMessagePrefix;

    expect(severityFromMessagePrefix(
               QStringLiteral("error: Array 'a[41]' accessed at index 49"))
               == QStringLiteral("error"),
           "ANTS-3694: cppcheck's error prefix is recovered");
    expect(severityFromMessagePrefix(QStringLiteral("style: unused variable"))
               == QStringLiteral("style"),
           "ANTS-3694: a style prefix is recovered");
    expect(severityFromMessagePrefix(QStringLiteral("Warning : spaced"))
               == QStringLiteral("warning"),
           "ANTS-3694: case and spacing before the colon are tolerated");
    expect(severityFromMessagePrefix(
               QStringLiteral("no prefix here: just prose")).isEmpty(),
           "ANTS-3694: an unrecognised prefix yields no severity");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3694 — the severity→level mapping. The default matters as much as the
// hits: an unclassifiable finding maps to "warning", which is what SARIF
// already defaults an absent level to, so the mapping cannot invent a
// severity the tool never expressed.
TEST(mcp_audit_run, Ants3694SarifLevelMapping) {
    expect_reset();
    using AuditRunner::internal::sarifLevelFor;

    expect(sarifLevelFor(QStringLiteral("error")) == QStringLiteral("error"),
           "ANTS-3694: error → error");
    expect(sarifLevelFor(QStringLiteral("HIGH")) == QStringLiteral("error"),
           "ANTS-3694: a JSON tool's HIGH → error (case-insensitive)");
    expect(sarifLevelFor(QStringLiteral("warning")) == QStringLiteral("warning"),
           "ANTS-3694: warning → warning");
    expect(sarifLevelFor(QStringLiteral("style")) == QStringLiteral("note"),
           "ANTS-3694: style → note");
    expect(sarifLevelFor(QStringLiteral("portability")) == QStringLiteral("note"),
           "ANTS-3694: portability → note");
    expect(sarifLevelFor(QStringLiteral("UNKNOWN")) == QStringLiteral("warning"),
           "ANTS-3694: an unknown severity falls back to SARIF's own default");
    expect(sarifLevelFor(QString()) == QStringLiteral("warning"),
           "ANTS-3694: an absent severity falls back to SARIF's own default");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3694 — end to end: a written SARIF carries `level` on 100% of results,
// and a cppcheck-shaped error lands at level "error" so severity_floor can
// actually find it.
TEST(mcp_audit_run, Ants3694WrittenSarifCarriesLevelOnEveryResult) {
    expect_reset();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    QHash<QString, AuditRunner::ToolResult> byTool;
    QHash<QString, QJsonArray>              findingsByTool;
    AuditRunner::ToolResult tr;
    tr.tool   = QStringLiteral("cppcheck");
    tr.status = QStringLiteral("ok");
    byTool.insert(tr.tool, tr);

    QJsonArray fs;
    const QList<QPair<QString, QString>> rows = {
        {QStringLiteral("error"),   QStringLiteral("error")},
        {QStringLiteral("style"),   QStringLiteral("note")},
        {QStringLiteral("UNKNOWN"), QStringLiteral("warning")},
    };
    for (const auto &row : rows) {
        QJsonObject f;
        f[QStringLiteral("file")]     = QStringLiteral("src/a.cpp");
        f[QStringLiteral("line")]     = 41;
        f[QStringLiteral("rule")]     = QStringLiteral("cppcheck");
        f[QStringLiteral("severity")] = row.first;
        f[QStringLiteral("message")]  = row.first + QStringLiteral(": text");
        fs.append(f);
    }
    findingsByTool.insert(tr.tool, fs);

    bool docTruncated = false;
    const QString out = dir.path() + QStringLiteral("/o.sarif");
    ASSERT_TRUE(AuditRunner::internal::writeSarifForTest(
        out, byTool, findingsByTool, &docTruncated));

    QFile f(out);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
    f.close();

    int seen = 0, withLevel = 0, errors = 0;
    const QJsonArray runs = doc.value(QStringLiteral("runs")).toArray();
    for (const QJsonValue &rv : runs) {
        const QJsonArray results =
            rv.toObject().value(QStringLiteral("results")).toArray();
        for (const QJsonValue &resv : results) {
            const QJsonObject res = resv.toObject();
            ++seen;
            const QString lvl = res.value(QStringLiteral("level")).toString();
            if (!lvl.isEmpty()) ++withLevel;
            if (lvl == QLatin1String("error")) ++errors;
        }
    }
    expect(seen == 3, "ANTS-3694: all three findings reached the SARIF",
           QString::number(seen));
    expect(withLevel == seen,
           "ANTS-3694: every result carries a level", QString::number(withLevel));
    expect(errors == 1,
           "ANTS-3694: the cppcheck error is findable at severity_floor:error",
           QString::number(errors));
    EXPECT_EQ(0, expect_failures());
}

// trivy nests its findings under each `Results[]` target. Flattened, every
// vulnerability and secret is one entry with file, rule and message, so the
// ANTS-3590 empty-entry drop removes only a target with nothing in it.
// Unflattened, a target holding a CVE had no top-level file/message/rule and
// was dropped as empty: a scan with real findings read as clean.
TEST(mcp_audit_run, TrivyNestedFindingsAreFlattened) {
    const QByteArray json = R"({"Results":[
      {"Target":"clean.lock","Class":"lang-pkgs","Type":"npm"},
      {"Target":"package-lock.json","Vulnerabilities":[
        {"VulnerabilityID":"CVE-2024-0001","PkgName":"lodash",
         "InstalledVersion":"4.17.20","Title":"Prototype pollution",
         "Severity":"HIGH"}],
       "Secrets":[{"RuleID":"aws-access-key-id","Title":"AWS Access Key",
         "Severity":"CRITICAL","StartLine":12}]}]})";
    const QJsonArray flat = AuditEngine::flattenTrivyResults(
        QJsonDocument::fromJson(json).object().value("Results").toArray());
    ASSERT_EQ(flat.size(), 3);
    EXPECT_FALSE(flat.at(0).toObject().contains("check_id"))
        << "a target with no findings passes through as the empty entry";
    const QJsonObject vuln = flat.at(1).toObject();
    EXPECT_EQ(vuln.value("File").toString(), QStringLiteral("package-lock.json"));
    EXPECT_EQ(vuln.value("check_id").toString(), QStringLiteral("CVE-2024-0001"));
    EXPECT_TRUE(vuln.value("Description").toString().contains("lodash"));
    EXPECT_EQ(vuln.value("severity").toString(), QStringLiteral("HIGH"));
    const QJsonObject secret = flat.at(2).toObject();
    EXPECT_EQ(secret.value("check_id").toString(), QStringLiteral("aws-access-key-id"));
    EXPECT_EQ(secret.value("line_number").toInt(), 12);
}

// ──────────────────────────────────────── ANTS-7984 ──
// INV-22 — shellcheck reads only files: handed a folder it prints
// "openBinaryFile: inappropriate type (is a directory)" and an empty list.
// A whole-tree run gives it every shell script outside the excluded
// folders; with none left to read, it is skipped and the reply says why.
namespace {
AuditRunner::RunResult runShellcheck(const QString &root,
                                     const QStringList &excludePaths = {}) {
    AuditRunner::RunRequest req;
    req.projectRoot  = root;
    req.tools        = {QStringLiteral("shellcheck")};
    req.excludePaths = excludePaths;
    return AuditRunner::runAudit(req);
}

bool skippedWith(const AuditRunner::RunResult &r, const QString &reason) {
    for (const AuditRunner::ToolSkip &s : r.toolsSkipped)
        if (s.tool == QLatin1String("shellcheck") && s.reason == reason) return true;
    return false;
}
}  // namespace

TEST(mcp_audit_run, Ants7984ShellcheckReadsTheProjectsScripts) {
    if (QStandardPaths::findExecutable(QStringLiteral("shellcheck")).isEmpty())
        GTEST_SKIP() << "shellcheck is not installed";
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    // SC2164 (cd without || exit) is a warning, so -S warning keeps it.
    writeProjectFile(project.path() + "/tools/deploy.sh", "#!/bin/bash\ncd somewhere\n");
    writeProjectFile(project.path() + "/build/gen.sh", "#!/bin/bash\ncd elsewhere\n");

    const AuditRunner::RunResult r = runShellcheck(project.path());
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    ASSERT_TRUE(r.byTool.contains(QStringLiteral("shellcheck")));
    const AuditRunner::ToolResult &sc = r.byTool.value(QStringLiteral("shellcheck"));
    EXPECT_EQ(sc.status, QStringLiteral("ok"));
    EXPECT_EQ(sc.rawCount, 1) << "INV-22: tools/deploy.sh is read, build/gen.sh is not";
    ASSERT_FALSE(sc.samples.isEmpty());
    EXPECT_TRUE(sc.samples.at(0).toObject().value("file").toString()
                    .endsWith(QStringLiteral("tools/deploy.sh")));
    EXPECT_TRUE(sc.wholeProject) << "the coverage fields still say whole tree";
}

// ──────────────────────────────────────── ANTS-7860 ──
// INV-23 — eslint, from the project's node_modules. A stand-in script prints
// what ESLint 8.57.1 and 9.39.5 print.
namespace {
AuditRunner::RunResult runEslint(const QString &root, const QByteArray &script,
                                 const QStringList &tools = {QStringLiteral("eslint")}) {
    const QString bin = root + QStringLiteral("/node_modules/.bin/eslint");
    writeProjectFile(bin, "#!/bin/sh\n" + script);
    EXPECT_TRUE(QFile::setPermissions(bin, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner));
    AuditRunner::RunRequest req;
    req.projectRoot = root;
    req.tools       = tools;
    return AuditRunner::runAudit(req);
}
}  // namespace

TEST(mcp_audit_run, Ants7860EslintFindingsAreRead) {
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    writeProjectFile(root + "/eslint.config.js", "module.exports=[];\n");
    writeProjectFile(root + "/report.json",
        R"([{"filePath":"/p/src/a.js","messages":[)"
        R"({"ruleId":"no-unused-vars","severity":1,"message":"'unused' is never used.","line":1,"column":5},)"
        R"({"ruleId":"eqeqeq","severity":2,"message":"Expected '===' and instead saw '=='.","line":2,"column":7}]},)"
        R"({"filePath":"/p/src/broken.js","messages":[)"
        R"({"ruleId":null,"fatal":true,"severity":2,"message":"Parsing error: Unexpected token ;","line":1,"column":9}]},)"
        R"({"filePath":"/p/src/ign.js","messages":[)"
        R"({"ruleId":null,"fatal":false,"severity":1,"message":"File ignored because of a matching ignore pattern."}]},)"
        R"({"filePath":"/p/src/clean.js","messages":[]}])" "\n");
    // The bracketed lines stand for what a config or plugin may print.
    const AuditRunner::RunResult r = runEslint(root,
        "echo '[config] loading'\ncat report.json\necho '[BABEL] Note: x' >&2\nexit 1\n");
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    const AuditRunner::ToolResult es = r.byTool.value(QStringLiteral("eslint"));
    EXPECT_EQ(es.status, QStringLiteral("ok"));
    EXPECT_EQ(es.rawCount, 3) << "two lint findings and one file that did not parse";
    ASSERT_EQ(es.samples.size(), 3);
    const QJsonObject second = es.samples.at(1).toObject();
    EXPECT_EQ(second.value("file").toString(), QStringLiteral("/p/src/a.js"));
    EXPECT_EQ(second.value("line").toInt(), 2);
    EXPECT_EQ(second.value("rule").toString(), QStringLiteral("eqeqeq"));
    EXPECT_EQ(second.value("severity").toString(), QStringLiteral("error"));
    EXPECT_EQ(es.samples.at(0).toObject().value("severity").toString(),
              QStringLiteral("warning"));
    EXPECT_EQ(es.parseFailureFiles, (QStringList{QStringLiteral("/p/src/broken.js"),
                                                 QStringLiteral("/p/src/ign.js")}));
}

TEST(mcp_audit_run, Ants7860EslintThatChecksNothingIsNotClean) {
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QByteArray fails = "echo 'Oops! Something went wrong! :(' >&2\nexit 2\n";

    const AuditRunner::RunResult none = runEslint(root, fails);
    ASSERT_TRUE(none.ok) << none.code.toStdString();
    EXPECT_FALSE(none.byTool.contains(QStringLiteral("eslint")));
    ASSERT_EQ(none.toolsSkipped.size(), 1);
    EXPECT_EQ(none.toolsSkipped.at(0).reason, QStringLiteral("no_eslint_config"));

    writeProjectFile(root + "/package.json", R"({"eslintConfig":{"root":true}})");
    const AuditRunner::RunResult bad = runEslint(root, fails);
    ASSERT_TRUE(bad.ok) << bad.code.toStdString();
    EXPECT_EQ(bad.byTool.value(QStringLiteral("eslint")).status, QStringLiteral("crashed"));

    const AuditRunner::RunResult silent = runEslint(root, "exit 2\n");
    EXPECT_EQ(silent.byTool.value(QStringLiteral("eslint")).status, QStringLiteral("crashed"));

    const AuditRunner::RunResult clean = runEslint(root, "echo '[]'\n");
    EXPECT_EQ(clean.byTool.value(QStringLiteral("eslint")).status, QStringLiteral("ok"));
}

TEST(mcp_audit_run, Ants7860EslintRunsOnlyWhenNamed) {
    using AuditRunner::internal::eslintSkipReason;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    EXPECT_EQ(eslintSkipReason(root, false), QString()) << "no config: nothing to say";

    writeProjectFile(root + "/.eslintrc.json", "{}\n");
    EXPECT_TRUE(eslintSkipReason(root, false).startsWith(QStringLiteral("runs_project_code")));
    EXPECT_EQ(eslintSkipReason(root, true), QString());
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("web")));
    EXPECT_EQ(eslintSkipReason(root + "/web", true), QString())
        << "ESLint reads a config in a folder above";
}

TEST(mcp_audit_run, Ants7860EslintArgv) {
    using AuditRunner::internal::toolArgv;
    const QStringList whole =
        toolArgv(QStringLiteral("eslint"), QStringLiteral("/p"), {}, {QStringLiteral("vendor/lib")});
    EXPECT_EQ(whole.mid(0, 3), (QStringList{"--format", "json", "."}));
    EXPECT_TRUE(whole.contains(QStringLiteral("**/node_modules/")));
    EXPECT_TRUE(whole.contains(QStringLiteral("vendor/lib")));
    EXPECT_EQ(toolArgv(QStringLiteral("eslint"), QStringLiteral("/p"), {QStringLiteral("a.js")}),
              (QStringList{"--format", "json", "a.js"}));
}

TEST(mcp_audit_run, Ants7984ShellcheckWithNoScriptsIsSkipped) {
    if (QStandardPaths::findExecutable(QStringLiteral("shellcheck")).isEmpty())
        GTEST_SKIP() << "shellcheck is not installed";
    QTemporaryDir empty;
    ASSERT_TRUE(empty.isValid());
    writeProjectFile(empty.path() + "/app.py", "print(1)\n");
    const AuditRunner::RunResult none = runShellcheck(empty.path());
    ASSERT_TRUE(none.ok) << none.code.toStdString();
    EXPECT_FALSE(none.byTool.contains(QStringLiteral("shellcheck")));
    EXPECT_TRUE(skippedWith(none, QStringLiteral("no_shell_scripts")));

    // exclude_paths reaches shellcheck's list, so it is no longer named in
    // exclude_paths_ignored_by.
    QTemporaryDir vendored;
    ASSERT_TRUE(vendored.isValid());
    writeProjectFile(vendored.path() + "/third/x.sh", "#!/bin/bash\ncd x\n");
    const AuditRunner::RunResult ex =
        runShellcheck(vendored.path(), {QStringLiteral("third")});
    ASSERT_TRUE(ex.ok) << ex.code.toStdString();
    EXPECT_TRUE(skippedWith(ex, QStringLiteral("no_shell_scripts")));
    EXPECT_FALSE(ex.excludePathsIgnoredBy.contains(QStringLiteral("shellcheck")));
}

// ANTS-8076 — a file ESLint ignored was not checked: it is named, and is not
// a finding.
TEST(mcp_audit_run, Ants8076IgnoredFileIsNamed) {
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    writeProjectFile(root + "/eslint.config.js", "module.exports=[];\n");
    writeProjectFile(root + "/report.json",
        R"([{"filePath":"/p/src/a.ts","messages":[)"
        R"({"ruleId":null,"fatal":false,"severity":1,"message":"File ignored because no matching configuration was supplied."}]}])" "\n");
    const AuditRunner::RunResult r = runEslint(root, "cat report.json\n");
    ASSERT_TRUE(r.ok) << r.code.toStdString();
    EXPECT_EQ(r.byTool.value(QStringLiteral("eslint")).rawCount, 0);
    EXPECT_EQ(r.parseFailures, QStringList{QStringLiteral("/p/src/a.ts")});
}

// ANTS-8076 — a named run finds a config kept beside the scoped path, and an
// unscoped one says the configs are in subfolders.
TEST(mcp_audit_run, Ants8076EslintConfigInASubfolder) {
    using AuditRunner::internal::eslintSkipReason;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    writeProjectFile(root + "/packages/a/.eslintrc.json", "{}\n");
    writeProjectFile(root + "/packages/a/src/x.js", "1;\n");
    EXPECT_EQ(eslintSkipReason(root, true, {QStringLiteral("packages/a/src/x.js")}),
              QString());
    EXPECT_TRUE(eslintSkipReason(root, true).contains(QStringLiteral("subfolders")));

    const QByteArray bin = "echo '[]'\n";
    writeProjectFile(root + "/node_modules/.bin/eslint", "#!/bin/sh\n" + bin);
    ASSERT_TRUE(QFile::setPermissions(root + "/node_modules/.bin/eslint",
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    AuditRunner::RunRequest req;
    req.projectRoot = root;
    req.tools       = {QStringLiteral("eslint")};
    req.paths       = {QStringLiteral("packages/a/src/x.js")};
    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    EXPECT_EQ(r.byTool.value(QStringLiteral("eslint")).status, QStringLiteral("ok"));
}

// ANTS-8076 — the argument text on the wire names every tool and each one a
// default run leaves out.
TEST(mcp_audit_run, Ants8076WireToolListMatchesTheRunner) {
    ClaudeIntegration ci;
    QByteArray line;
    McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                        [] { return true; });
    ci.handleMcpLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", &out);
    QString text, warning;
    const QJsonArray tools = QJsonDocument::fromJson(line).object()
        .value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("tools")).toArray();
    for (const auto &v : tools) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("name")).toString() != QStringLiteral("audit_run")) continue;
        warning = t["inputSchema"].toObject()["properties"].toObject()["tools"].toObject()
                     ["items"].toObject()["description"].toString();
        text = t.value(QStringLiteral("inputSchema")).toObject()
                   .value(QStringLiteral("properties")).toObject()
                   .value(QStringLiteral("tools")).toObject()
                   .value(QStringLiteral("description")).toString();
    }
    ASSERT_FALSE(text.isEmpty());
    const QString excluded = text.section(QStringLiteral(" + "), 1);
    for (const QString &tool : AuditRunner::kKnownTools()) {
        EXPECT_TRUE(text.contains(tool)) << tool.toStdString();
        EXPECT_EQ(excluded.contains(tool), !AuditRunner::kAutoDetectTools().contains(tool))
            << tool.toStdString() << ": " << text.toStdString();
    }
    // INV-27 — naming either one runs the project's own code, and it says so.
    EXPECT_TRUE(warning.contains("eslint and mypy run project code")) << warning.toStdString();
    EXPECT_TRUE(warning.contains("pip-audit goes online")) << warning.toStdString();
}

// INV-28 (ANTS-8085) — no tool takes a write from the audited project's config.
TEST(mcp_audit_run, Ants8085ProjectConfigCannotMakeAToolWrite) {
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const QStringList &scoped : {QStringList{}, QStringList{QStringLiteral("a.py")}}) {
        const QStringList ruff = AuditRunner::internal::toolArgv(
            QStringLiteral("ruff"), project.path(), scoped);
        EXPECT_TRUE(ruff.contains(QStringLiteral("--no-fix")));
        EXPECT_TRUE(ruff.contains(QStringLiteral("--no-fix-only")));
    }
    const QStringList trivy = AuditRunner::internal::toolArgv(
        QStringLiteral("trivy"), project.path());
    const qsizetype at = trivy.indexOf(QStringLiteral("--config"));
    ASSERT_GE(at, 0);
    ASSERT_LT(at + 1, trivy.size());
    EXPECT_TRUE(trivy.at(at + 1).isEmpty()) << trivy.at(at + 1).toStdString();
}

// INV-29 (ANTS-8085) — a package.json that is no regular file is not read.
TEST(mcp_audit_run, Ants8085DevicePackageJsonIsNotRead) {
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    ASSERT_TRUE(QFile::link(QStringLiteral("/dev/zero"),
                            project.filePath(QStringLiteral("package.json"))));
    EXPECT_EQ(AuditRunner::internal::eslintSkipReason(project.path(), false), QString());
}

// ──────────────────────────────────────── ANTS-8086 ──
namespace {
void writeStandIn(const QString &path, const QByteArray &body) {
    writeProjectFile(path, "#!/bin/sh\n" + body);
    EXPECT_TRUE(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                | QFileDevice::ExeOwner));
}
// Runs `tool` with the stand-ins in `bin` ahead on PATH.
AuditRunner::RunResult runStandIn(const QString &bin, const QString &root,
                                  const QString &tool) {
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.toLocal8Bit() + ':' + qgetenv("PATH"));
    AuditRunner::RunRequest req;
    req.projectRoot = root;
    req.tools       = {tool};
    return AuditRunner::runAudit(req);
}
}  // namespace

// INV-30 and INV-31.
TEST(mcp_audit_run, Ants8086ClazyRunsTheStandaloneBinaryAndSaysItHadNoFiles) {
    QTemporaryDir bin, project;
    ASSERT_TRUE(bin.isValid() && project.isValid());
    writeStandIn(bin.filePath("clazy"), ": > \"${0%/*}/ran-wrapper\"\n");
    writeStandIn(bin.filePath("clazy-standalone"), ": > \"${0%/*}/ran-standalone\"\n");
    const AuditRunner::RunResult r =
        runStandIn(bin.path(), project.path(), QStringLiteral("clazy"));
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    EXPECT_TRUE(QFile::exists(bin.filePath("ran-standalone")));
    EXPECT_FALSE(QFile::exists(bin.filePath("ran-wrapper")));
    const QJsonObject clazy = AuditRunner::doneEnvelope(r)
        .value("by_tool").toObject().value("clazy").toObject();
    EXPECT_TRUE(clazy.value("no_files").toBool());
    EXPECT_FALSE(clazy.value("scanned_whole_project").toBool());
}

// INV-32.
TEST(mcp_audit_run, Ants8086FailingExitCodeIsNotClean) {
    for (const char *fails : {"echo boom >&2\nexit 2\n", "exit 1\n"}) {
        QTemporaryDir bin, project;
        ASSERT_TRUE(bin.isValid() && project.isValid());
        writeStandIn(bin.filePath("ruff"), fails);
        const AuditRunner::RunResult r =
            runStandIn(bin.path(), project.path(), QStringLiteral("ruff"));
        ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
        EXPECT_TRUE(r.incompleteTools.contains(QStringLiteral("ruff"))) << fails;
    }
}

// INV-33.
TEST(mcp_audit_run, Ants8086FingerprintIsTheSameForBothPathForms) {
    const auto fps = [](const QString &file) {
        return AuditRunner::internal::parseWithSuppression(
            QStringLiteral("cppcheck"), file + QStringLiteral(":3:1: warning: x [id]\n"),
            10, {}, {}, {}, QStringLiteral("/p")).fingerprints;
    };
    ASSERT_EQ(fps(QStringLiteral("src/a.cpp")).size(), 1);
    EXPECT_EQ(fps(QStringLiteral("src/a.cpp")), fps(QStringLiteral("/p/src/a.cpp")));
}

// INV-34 (ANTS-8098).
TEST(mcp_audit_run, Ants8098NamesTheProjectsIgnoreFiles) {
    QTemporaryDir bin, project;
    ASSERT_TRUE(bin.isValid() && project.isValid());
    writeStandIn(bin.filePath("trivy"), "echo '{\"Results\":[]}'\n");
    for (const char *name : {".trivyignore", "trivy-secret.yaml", ".semgrepignore"})
        writeProjectFile(project.filePath(name), "x\n");
    const AuditRunner::RunResult r =
        runStandIn(bin.path(), project.path(), QStringLiteral("trivy"));
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    // semgrep did not run, so its file hid nothing.
    EXPECT_EQ(AuditRunner::doneEnvelope(r).value("project_ignore_files").toArray(),
              (QJsonArray{".trivyignore", "trivy-secret.yaml"}));
}

// ANTS-8098 — cppcheck reads the build file too, so an escaping include path
// refuses its run; a run given files reads no build file.
TEST(mcp_audit_run, Ants8098CppcheckRunChecksTheBuildFile) {
    QTemporaryDir bin, project;
    ASSERT_TRUE(bin.isValid() && project.isValid());
    writeStandIn(bin.filePath("cppcheck"), "exit 0\n");
    ASSERT_TRUE(QDir(project.path()).mkpath("build"));
    writeProjectFile(project.filePath("a.cpp"), "int a;\n");
    writeProjectFile(project.filePath("build/compile_commands.json"),
                     "[{\"directory\":\"\",\"file\":\"a.cpp\",\"arguments\":"
                     "[\"c++\",\"-include\",\"/home/user/.ssh/id_rsa\"]}]");
    EXPECT_EQ(runStandIn(bin.path(), project.path(), QStringLiteral("cppcheck")).code,
              QStringLiteral("compile_commands_escape"));

    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    AuditRunner::RunRequest req;
    req.projectRoot = project.path();
    req.tools       = {QStringLiteral("cppcheck")};
    req.paths       = {QStringLiteral("a.cpp")};
    const AuditRunner::RunResult scoped = AuditRunner::runAudit(req);
    EXPECT_TRUE(scoped.ok) << scoped.code.toStdString();
}

// INV-35 (ANTS-8094) — mypy and trivy honour an excluded file, not only an
// excluded folder.
TEST(mcp_audit_run, Ants8094AnExcludedFileIsPassedToMypyAndTrivy) {
    const QString root = QStringLiteral("/nonexistent-proj");
    const QStringList excluded = {QStringLiteral("a/b.py"), QStringLiteral("legacy")};
    const QStringList mypy = AuditRunner::internal::toolArgv("mypy", root, {}, excluded);
    const QRegularExpression rx(mypy.value(mypy.indexOf(QStringLiteral("--exclude")) + 1));
    ASSERT_TRUE(rx.isValid()) << rx.pattern().toStdString();
    const auto skips = [&rx](const char *p) {
        return rx.match(QLatin1String(p)).hasMatch();
    };
    EXPECT_TRUE(skips("a/b.py"));
    EXPECT_TRUE(skips("legacy/x.py"));
    EXPECT_TRUE(skips("dist/x.py"));
    EXPECT_FALSE(skips("a/b.pyi"));
    EXPECT_FALSE(skips("a/bc.py"));
    EXPECT_FALSE(skips("build-tools.py")) << "build-* names folders only";

    const QStringList trivy = AuditRunner::internal::toolArgv("trivy", root, {}, excluded);
    const auto at = trivy.indexOf(QStringLiteral("--skip-files"));
    ASSERT_GE(at, 0);
    EXPECT_EQ(trivy.value(at + 1), QStringLiteral("**/a/b.py"));
}

// INV-36 (ANTS-8094) — the sweep of old fallback reports takes only the names
// audit_run makes. A report of the user's own in /tmp stays.
TEST(mcp_audit_run, Ants8094OnlyItsOwnOldReportsAreSwept) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString ours = dir.filePath(QStringLiteral("audit-12-1700000000-1-0123456789abcdef.sarif"));
    const QString fresh = dir.filePath(QStringLiteral("audit-12-1700000000-2-0123456789abcdef.html"));
    const QString theirs = dir.filePath(QStringLiteral("audit-notes.html"));
    for (const QString &p : {ours, fresh, theirs}) {
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        if (p != fresh) {
            ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addDays(-30),
                                      QFileDevice::FileModificationTime));
        }
    }
    AuditRunner::internal::reapStaleFallbackArtifacts(dir.path());
    EXPECT_FALSE(QFile::exists(ours));
    EXPECT_TRUE(QFile::exists(fresh));
    EXPECT_TRUE(QFile::exists(theirs));
}

// INV-37 — pip-audit uses a synthetic dependency report.
TEST(mcp_audit_run, ExternalCheckerReports) {
    struct Example {
        QString tool, report, file;
        int line;
        QString rule, message;
    };
    const Example examples[] = {
        {"zizmor", R"([{"ignored":true,"ident":"hidden"},{"ident":"artipacked","desc":"credential persistence through GitHub Actions artifacts","determinations":{"confidence":"Low","severity":"Medium","persona":"Regular"},"locations":[{"symbolic":{"kind":"Related"}},{"symbolic":{"key":{"Local":{"verbatim_path":"./.github/workflows/x.yml"}},"annotation":"does not set persist-credentials: false","kind":"Primary"},"concrete":{"location":{"start_point":{"row":6,"column":8}},"feature":"uses: actions/checkout@v4"}}],"ignored":false}])",
         "./.github/workflows/x.yml", 7, "artipacked", "credential persistence through GitHub Actions artifacts"},
        {"actionlint", R"([{"message":"shellcheck reported issue in this script: SC2086:info:1:45: Double quote to prevent globbing","filepath":".github/workflows/x.yml","line":9,"column":9,"kind":"shellcheck","snippet":"..."}])",
         ".github/workflows/x.yml", 9, "shellcheck", "shellcheck reported issue in this script: SC2086:info:1:45: Double quote to prevent globbing"},
        {"vulture", "src/a.py:1: unused import 'os' (90% confidence)",
         "src/a.py", 1, "vulture", "unused import 'os' (90% confidence)"},
        {"vulture", "src/a.py:1: unused\x1b[31m name",
         "src/a.py", 1, "vulture", "unused [31m name"},
        {"deptry", R"([{"error":{"code":"DEP001","message":"'requests' imported but missing from the dependency definitions"},"module":"requests","location":{"file":"src/a.py","line":2,"column":8}}])",
         "src/a.py", 2, "DEP001", "'requests' imported but missing from the dependency definitions"},
        {"deptry", R"([{"error":{"code":"DEP002","message":"unused"},"location":{"file":"pyproject.toml","line":null}}])",
         "pyproject.toml", 0, "DEP002", "unused"},
        {"typos", R"({"type":"binary","path":"image"}
{"type":"typo","path":"./src/a.py","line_num":4,"byte_offset":14,"typo":"recieve","corrections":["receive"]})",
         "./src/a.py", 4, "typos", "'recieve' should be 'receive'"},
        {"pip-audit", R"({"dependencies":[{"name":"demo","version":"1","vulns":[{"id":"PYSEC-TEST","description":"sample"}]}],"fixes":[]})",
         "requirements.txt", 0, "PYSEC-TEST", "demo 1: sample"},
    };
    for (const auto &e : examples) {
        SCOPED_TRACE(e.tool.toStdString());
        const auto parsed = AuditRunner::internal::parseWithSuppression(e.tool, e.report, 5, {});
        EXPECT_EQ(parsed.rawCount, 1);
        EXPECT_TRUE(parsed.allFindingsHaveHexFp);
        const auto sample = parsed.samples.at(0).toObject();
        EXPECT_EQ(sample["file"].toString(), e.file);
        EXPECT_EQ(sample["line"].toInt(), e.line);
        EXPECT_EQ(sample["rule"].toString(), e.rule);
        EXPECT_EQ(sample["message"].toString(), e.message);
        if (e.tool == "zizmor") {
            EXPECT_EQ(sample["severity"].toString(), "Medium");
        }

        AuditCheck check;
        check.id = e.tool;
        const auto findings = AuditEngine::parseFindings(e.report, check);
        ASSERT_EQ(findings.size(), 1);
        const auto &finding = findings.first();
        EXPECT_EQ(finding.source, e.tool);
        EXPECT_EQ(finding.file, e.file);
        EXPECT_EQ(finding.line, e.line);
        EXPECT_EQ(finding.checkId, e.rule);
        EXPECT_EQ(finding.message, e.message);
        ants::auditfp::Ledger ledger;
        ledger.add(ants::auditfp::computeFingerprint(QDir::cleanPath(e.file), e.rule, e.message));
        EXPECT_EQ(AuditRunner::internal::parseWithSuppression(e.tool, e.report, 5, ledger)
                      .afterFilterCount, 0);
    }
}

// INV-38
TEST(mcp_audit_run, ExternalCheckerScopeAndSafety) {
    const QStringList files{"a.py", "a.yml", ".github/workflows/a.yaml", ".github/workflows/sub/a.yml"};
    for (const QString tool : {"actionlint", "zizmor"}) {
        SCOPED_TRACE(tool.toStdString());
        EXPECT_EQ(AuditScope::filterForTool(files, tool), QStringList{".github/workflows/a.yaml"});
        EXPECT_TRUE(AuditRunner::kAutoDetectTools().contains(tool));
    }
    EXPECT_EQ(AuditScope::filterForTool(files, "vulture"), QStringList{"a.py"});
    EXPECT_EQ(AuditScope::filterForTool(files, "typos"), files);
    EXPECT_FALSE(AuditScope::isFileScopedTool("deptry"));
    EXPECT_FALSE(AuditScope::isFileScopedTool("pip-audit"));
    EXPECT_TRUE(AuditRunner::kAutoDetectTools().contains("vulture"));
    for (const QString tool : {"deptry", "typos", "pip-audit"}) {
        SCOPED_TRACE(tool.toStdString());
        EXPECT_TRUE(AuditRunner::kKnownTools().contains(tool));
        EXPECT_FALSE(AuditRunner::kAutoDetectTools().contains(tool));
    }
    using AuditRunner::internal::toolArgv;
    for (const QString tool : {"vulture", "typos", "deptry"}) {
        SCOPED_TRACE(tool.toStdString());
        const auto args = toolArgv(tool, {}, {}, {"ignored"});
        const auto flag = args.indexOf(tool == "deptry" ? "--extend-exclude" : "--exclude");
        ASSERT_GE(flag, 0);
        EXPECT_TRUE(args.join(' ').contains("ignored"));
    }
    EXPECT_TRUE(toolArgv("zizmor", {}).contains("--offline"));
    EXPECT_TRUE(toolArgv("vulture", {}).contains("80"));
    EXPECT_EQ(AuditRunner::internal::sarifLevelFor("Informational"), "note");
    EXPECT_EQ(toolArgv("pip-audit", {}), (QStringList{"-r", "requirements.txt", "-f", "json",
                                                      "--disable-pip", "--no-deps"}));
}

// INV-39
TEST(mcp_audit_run, ExternalCheckerSelection) {
    QTemporaryDir bin, project;
    ASSERT_TRUE(bin.isValid() && project.isValid());
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit());
    writeStandIn(bin.filePath("zizmor"), "echo '[]'\n");
    writeStandIn(bin.filePath("actionlint"),
                 "[ \"$3\" = .github/workflows/a.yml ] || exit 4\necho '[{\"kind\":\"syntax\"}]'\nexit 1\n");
    writeStandIn(bin.filePath("vulture"), "echo 'a.py:1: unused variable'\nexit 3\n");
    writeStandIn(bin.filePath("deptry"),
                 "echo '[{\"error\":{\"code\":\"DEP001\"}}]' > \"$3\"\nexit 1\n");
    writeStandIn(bin.filePath("typos"), "echo '{\"type\":\"typo\",\"typo\":\"recieve\"}'\nexit 2\n");
    writeStandIn(bin.filePath("pip-audit"), "echo '{\"dependencies\":[]}'\n");
    AuditRunner::RunRequest req;
    req.projectRoot = project.path();
    const auto empty = AuditRunner::runAudit(req);
    for (const QString tool : {"zizmor", "actionlint", "vulture"}) {
        SCOPED_TRACE(tool.toStdString());
        EXPECT_FALSE(empty.byTool.contains(tool));
    }
    writeProjectFile(project.filePath(".github/workflows/a.yml"), "on: push\n");
    writeProjectFile(project.filePath("a.py"), "x = 1\n");
    req.excludePaths = {"vendor"};
    const auto automatic = AuditRunner::runAudit(req);
    ASSERT_TRUE(automatic.ok);
    EXPECT_FALSE(automatic.excludePathsIgnoredBy.contains("zizmor"));
    EXPECT_FALSE(automatic.excludePathsIgnoredBy.contains("actionlint"));
    EXPECT_FALSE(automatic.excludePathsIgnoredBy.contains("vulture"));
    for (const QString tool : {"zizmor", "actionlint", "vulture"}) {
        SCOPED_TRACE(tool.toStdString());
        EXPECT_EQ(automatic.byTool.value(tool).status, "ok");
    }
    const auto reason = [](const AuditRunner::RunResult &result, const QString &tool) {
        for (const auto &skip : result.toolsSkipped)
            if (skip.tool == tool) return skip.reason;
        return QString();
    };
    EXPECT_TRUE(reason(automatic, "deptry").contains("installed"));
    EXPECT_TRUE(reason(automatic, "typos").contains("word list"));
    EXPECT_TRUE(reason(automatic, "pip-audit").contains("online"));
    req.tools = {"pip-audit"};
    EXPECT_TRUE(reason(AuditRunner::runAudit(req), "pip-audit").contains("requirements.txt"));
    writeProjectFile(project.filePath("requirements.txt"), "demo==1\n");
    for (const QString tool : {"deptry", "typos", "pip-audit"}) {
        SCOPED_TRACE(tool.toStdString());
        EXPECT_FALSE(automatic.byTool.contains(tool));
        req.tools = {tool};
        EXPECT_EQ(AuditRunner::runAudit(req).byTool.value(tool).status, "ok");
    }
    req.tools = {"zizmor", "actionlint", "vulture", "typos"};
    req.paths = {"a.py"};
    const auto scoped = AuditRunner::runAudit(req);
    EXPECT_FALSE(scoped.byTool.contains("zizmor"));
    EXPECT_FALSE(scoped.byTool.contains("actionlint"));
    EXPECT_EQ(scoped.byTool.value("vulture").status, "ok");
    EXPECT_EQ(scoped.byTool.value("typos").status, "ok");
    req.paths.clear();
    req.tools = {"pip-audit"};
    ASSERT_TRUE(QFile::rename(bin.filePath("pip-audit"), bin.filePath("disabled")));
    const auto missing = AuditRunner::runAudit(req);
    EXPECT_EQ(missing.code, "no_tools_runnable");
    EXPECT_FALSE(missing.byTool.contains("pip-audit"));
    EXPECT_EQ(reason(missing, "pip-audit"), "not found on PATH");
}

// INV-40
TEST(mcp_audit_run, ExternalArguments) {
    ants_test::XdgGuard env;
    QTemporaryDir bin, parent;
    env.setEnv("PATH", bin.path().toLocal8Bit());
    AuditRunner::RunRequest req;
    req.projectRoot = parent.filePath("data/project");
    const QString a = ".github/workflows/a.yml", b = ".github/workflows/b.yaml";
    for (const QString &file : QStringList{a, b, "src/metadata.py", "requirements.txt"})
        writeProjectFile(req.projectRoot + "/" + file, "demo\n");
    const QString root = QDir(req.projectRoot).canonicalPath();
    writeStandIn(bin.filePath("git"), R"SH(case "$1 $2" in
    'rev-parse --is-inside-work-tree') echo true;;
    'ls-files '*) echo src/metadata.py;;
    'diff '*) printf '%s\n' src/metadata.py .github/workflows/a.yml;;
esac
)SH");
    const QStringList selected{"src/metadata.py", a};
    for (const QString mode : {"full", "named", "excluded", "branch-diff"}) {
        SCOPED_TRACE(mode.toStdString());
        req.scope = mode == "full" || mode == "branch-diff" ? mode : "auto";
        req.paths = mode == "named" ? selected : QStringList{};
        req.excludePaths = mode == "excluded" ? QStringList{b, "vendor"} : QStringList{};
        QStringList dirs = AuditEngine::excludedDirGlobs();
        dirs += {"_build", "logs", "data", "database", "env"};
        dirs += req.excludePaths;
        QStringList patterns, deptry{".", "--json-output", "/dev/stdout"}, typos{"--format", "json"};
        for (const auto &dir : dirs) {
            patterns += {root + "/" + dir + "/*", root + "/*/" + dir + "/*"};
            deptry += {"--extend-exclude", "(^|/)" + QRegularExpression::escape(dir).replace("\\*", "[^/]*") + "(/|$)"};
            typos += {"--exclude", dir};
        }
        const QStringList workflows = mode == "full" ? QStringList{a, b} : QStringList{a};
        if (mode == "full") typos << "src/metadata.py";
        else if (mode == "excluded") typos << ".";
        else typos += selected;
        QStringList vulture{"--min-confidence", "80"};
        if (mode == "named") vulture << "src/metadata.py";
        else vulture += {"--exclude", patterns.join(','), "."};
        const QHash<QString, QStringList> expected{
            {"vulture", vulture}, {"deptry", deptry},
            {"typos", typos},
            {"actionlint", QStringList{"-format", "{{json .}}"} + workflows},
            {"zizmor", QStringList{"--offline", "--format=json-v1", "--no-exit-codes"} + workflows},
            {"pip-audit", {"-r", "requirements.txt", "-f", "json", "--disable-pip", "--no-deps"}}};
        for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
            SCOPED_TRACE(it.key().toStdString());
            const QString tool = it.key();
            req.tools = {tool};
            const QString path = bin.filePath(tool);
            writeProjectFile(path + ".args", "not run");
            writeProjectFile(path + ".expected", it.value().join('\n').toUtf8() + "\n");
            writeStandIn(path, R"SH(printf '%s\n' "$@" > "$0.args"
for arg do
    IFS= read -r expected && [ "$expected" = "$arg" ] || exit 5
done < "$0.expected"
case "${0##*/}" in
    vulture)
        if [ "$3" = --exclude ]; then
            IFS=,
            set -f
            for pattern in $4; do
                case "$PWD/src/metadata.py" in $pattern) exit 6;; esac
            done
        fi
        echo 'src/metadata.py:1: unused name'; exit 3;;
    deptry) echo '[]' > "$3";;
    pip-audit) printf '%s\n' '{"dependencies":[{"name":"demo","skip_reason":"private\u001bpackage"}]}';;
    typos) exit 0;;
    *) echo '[]';;
esac
)SH");
            const auto r = AuditRunner::runAudit(req);
            if (mode == "branch-diff" && (tool == "deptry" || tool == "pip-audit")) {
                ASSERT_TRUE(r.ok) << r.error.toStdString();
                EXPECT_FALSE(r.byTool.contains(tool));
                ASSERT_EQ(r.toolsSkipped.size(), 1);
                EXPECT_EQ(r.toolsSkipped.first().reason, "not_file_scoped");
                continue;
            }
            QFile args(path + ".args");
            ASSERT_TRUE(args.open(QIODevice::ReadOnly)) << r.error.toStdString();
            EXPECT_EQ(args.readAll(), it.value().join('\n').toUtf8() + "\n");
            EXPECT_EQ(r.byTool.value(tool).status, "ok");
            if (tool == "vulture") {
                EXPECT_EQ(r.totalRaw, 1);
            }
            if (tool == "pip-audit") {
                EXPECT_EQ(AuditRunner::doneEnvelope(r)["packages_not_checked"].toArray(),
                          (QJsonArray{QJsonObject{{"name","demo"},{"skip_reason","private package"}}}));
            }
        }
    }
}

// INV-41
TEST(mcp_audit_run, VultureDiagnosticsAndMissingTools) {
    ants_test::XdgGuard env;
    QTemporaryDir bin, project;
    env.setEnv("PATH", bin.path().toLocal8Bit());
    AuditRunner::RunRequest req;
    req.projectRoot = project.path();
    writeProjectFile(project.filePath("src/broken.py"), "def\n");
    EXPECT_TRUE(AuditRunner::doneEnvelope(AuditRunner::runAudit(req))["missing_tools"].toArray().contains("vulture"));
    QTemporaryDir installed;
    env.setEnv("PATH", installed.path().toLocal8Bit());
    req.tools = {"pip-audit"};
    EXPECT_EQ(AuditRunner::runAudit(req).code, "no_tools_runnable");
    req.tools = {"vulture", "typos"};
    for (int code : {1, 3}) {
        SCOPED_TRACE(code);
        writeStandIn(installed.filePath("vulture"), "echo 'src/broken.py:1: invalid syntax at def' >&2\n"
            + QByteArray(code == 3 ? "echo 'src/a.py:2: unused name'\n" : "")
            + "exit " + QByteArray::number(code) + "\n");
        const auto r = AuditRunner::runAudit(req);
        EXPECT_TRUE(r.ok);
        EXPECT_EQ(AuditRunner::doneEnvelope(r)["missing_tools"].toArray(), QJsonArray{"typos"});
        EXPECT_EQ(AuditRunner::doneEnvelope(r)["parse_failures"].toArray(), QJsonArray{"src/broken.py"});
        EXPECT_EQ(r.totalRaw, code == 3 ? 1 : 0);
        EXPECT_FALSE(r.partial);
        EXPECT_EQ(r.byTool.value("vulture").status, "ok");
    }
}

// INV-42
TEST(mcp_audit_run, VultureSinceLastRun) {
    ants_test::XdgGuard env;
    QTemporaryDir bin;
    env.setEnv("PATH", bin.path().toLocal8Bit());
    writeStandIn(bin.filePath("git"), R"SH(case "$1 $2" in
    'rev-parse --is-inside-work-tree') echo true;;
    'rev-parse --short') echo abc1234;;
    'diff '*) echo src/a.py;;
esac
)SH");
    writeStandIn(bin.filePath("typos"), R"SH(echo '{"type":"typo","path":"./src/a.py","line_num":1,"typo":"recieve"}'
exit 2
)SH");
    writeStandIn(bin.filePath("vulture"), R"SH(printf '%s\n' "$@" > "$0.args"
[ -f clean ] && exit 0
for file do last=$file; done
if [ "$last" != . ] || ! read -r use < src/client.py || [ "$use" != 'used()' ]; then
    echo 'src/a.py:1: unused function used'
fi
echo 'src/client.py:2: unused name'
echo 'src/a.py:2: unused function dead'
exit 3
)SH");
    for (const QString first : {"present", "absent", "clean", "legacy-present", "legacy-absent"}) {
        SCOPED_TRACE(first.toStdString());
        const bool firstHasVulture = !first.endsWith("absent");
        QTemporaryDir project;
        writeProjectFile(project.filePath("src/a.py"), "def used(): pass\ndef dead(): pass\n");
        writeProjectFile(project.filePath("src/client.py"), "used()\n");
        AuditRunner::RunRequest req;
        req.projectRoot = project.path();
        req.tools = {"typos"};
        if (firstHasVulture) req.tools << "vulture";
        if (first == "clean") {
            req.tools = {"vulture"};
            writeProjectFile(project.filePath("clean"), "");
        }
        const auto initial = AuditRunner::runAudit(req);
        ASSERT_TRUE(initial.ok) << initial.error.toStdString();
        if (first == "clean") {
            ASSERT_TRUE(QFile::remove(project.filePath("clean")));
        }
        if (first.startsWith("legacy")) {
            QFile index(project.filePath(".audit_cache/index.json"));
            ASSERT_TRUE(index.open(QIODevice::ReadOnly));
            auto manifest = QJsonDocument::fromJson(index.readAll()).object();
            index.close();
            auto last = manifest.value("last_run").toObject();
            last.remove("findings_tools");
            manifest["last_run"] = last;
            writeProjectFile(index.fileName(), QJsonDocument(manifest).toJson());
        }
        req.scope = "since-last-run";
        req.tools = {"vulture"};
        const auto r = AuditRunner::runAudit(req);
        ASSERT_TRUE(r.ok) << r.error.toStdString();
        EXPECT_EQ(r.totalRaw, 1);
        EXPECT_EQ(r.byTool.value("vulture").status, "ok");
        EXPECT_TRUE(r.byTool.value("vulture").wholeProject);
        EXPECT_EQ(r.delta["added_count"].toInt(-1), first == "clean" ? 1 : 0);
        EXPECT_EQ(r.delta["tools_not_in_baseline"].toArray().contains("vulture"), !firstHasVulture);
    }
}

// INV-40
TEST(mcp_audit_run, UncheckedPackagePreviewIsBounded) {
    AuditRunner::RunResult run;
    run.packagesNotChecked.append(QJsonObject{{"name", "sample"}, {"skip_reason", QString(10000, 'x')}});
    const auto reply = AuditRunner::doneEnvelope(run);
    EXPECT_EQ(reply["packages_not_checked_total"].toInt(), 1);
    const auto entries = reply["packages_not_checked"].toArray();
    ASSERT_EQ(entries.size(), 1);
    EXPECT_EQ(entries.first().toObject()["name"].toString(), "sample");
    EXPECT_EQ(entries.first().toObject()["skip_reason"].toString(),
              AuditRunner::internal::capMessage(QString(10000, 'x')));
}
