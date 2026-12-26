// ANTS-4108 — spec_conformance VERB conformance test.
// See tests/features/spec_conformance_verb/spec.md. The engine lane
// (tests/features/spec_conformance/) owns SpecConformance::run; this lane owns
// only the MCP boundary.
//
// Behavioural rows drive the pure helper, or the handler on a bare
// RemoteControl, which needs no MainWindow; wiring rows source-scrape the
// registration sites.

#include "remotecontrol.h"

#include <string>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#if !defined(ANTS_MAINWINDOW_SOURCES) || !defined(ANTS_RC_SOURCES) || \
    !defined(ANTS_CLAUDEINTEGRATION_SOURCES)
#error "spec_conformance_verb test needs the test_claude source-path compile defs"
#endif

namespace {

// A minimal engine envelope in the § 2.3 shape — enough to tell a 304 from a
// full body without running the engine.
QJsonObject engineEnvelope() {
    QJsonObject finding;
    finding[QStringLiteral("kind")] = QStringLiteral("mismatch");
    finding[QStringLiteral("line")] = 88;
    QJsonObject timing;
    timing[QStringLiteral("kind")]   = QStringLiteral("timing");
    timing[QStringLiteral("micros")] = 77;

    QJsonObject env;
    env[QStringLiteral("ok")]           = true;
    env[QStringLiteral("path")]         = QStringLiteral("/abs/root/docs/specs/x.md");
    env[QStringLiteral("cases_run")]    = 1;
    env[QStringLiteral("findings")]     = QJsonArray{finding};
    env[QStringLiteral("candidates")]   = QJsonArray{};
    env[QStringLiteral("refusals")]     = QJsonArray{};
    env[QStringLiteral("truncated")]    = false;
    env[QStringLiteral("etag")]         = QStringLiteral("abc123");
    env[QStringLiteral("observations")] = QJsonArray{timing};
    return env;
}

QString rel() { return QStringLiteral("docs/specs/x.md"); }

std::string ciSource() {
    return ants_test::stripComments(
        ants_test::slurpClaudeIntegration());
}

}  // namespace

// INV-9's second half — the engine lane proves the etag is stable across runs;
// only the verb can prove a matching one short-circuits. The negative scrape is
// what keeps that true: `spec_conformance` must stay OUT of
// isEtagSupportedTool, because the central etag hashes the whole response text
// and observations[] carries a measured microsecond count per case. Wired
// centrally, the etag would differ on every run, the 304 would never fire, and
// the engine's stable etag would be overwritten by a timing-sensitive one.
TEST(spec_conformance_verb, Inv9EtagShortCircuitIsHandlerLocal) {
    const QJsonObject env = engineEnvelope();

    // (a) no etag_match → the full envelope, etag intact.
    const QJsonObject full =
        RemoteControl::specConformanceBuildResponse(env, rel(), QString());
    EXPECT_TRUE(full.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(full.value(QStringLiteral("etag")).toString().toStdString(), "abc123");
    EXPECT_EQ(full.value(QStringLiteral("findings")).toArray().size(), 1);
    EXPECT_FALSE(full.contains(QStringLiteral("unchanged")));

    // (b) a matching etag_match → {ok, unchanged, etag} and nothing else.
    const QJsonObject same = RemoteControl::specConformanceBuildResponse(
        env, rel(), QStringLiteral("abc123"));
    EXPECT_TRUE(same.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(same.value(QStringLiteral("unchanged")).toBool());
    EXPECT_EQ(same.value(QStringLiteral("etag")).toString().toStdString(), "abc123");
    EXPECT_FALSE(same.contains(QStringLiteral("findings")))
        << "a 304 carries no body";
    EXPECT_FALSE(same.contains(QStringLiteral("observations")));

    // (c) a stale etag_match → the full envelope, not a 304.
    const QJsonObject stale = RemoteControl::specConformanceBuildResponse(
        env, rel(), QStringLiteral("stale"));
    EXPECT_FALSE(stale.contains(QStringLiteral("unchanged")));
    EXPECT_EQ(stale.value(QStringLiteral("findings")).toArray().size(), 1);

    // (d) a refusal is never short-circuited. It carries no etag, and reporting
    // "unchanged" for a call that never ran hides the refusal from the caller.
    QJsonObject bad;
    bad[QStringLiteral("ok")]    = false;
    bad[QStringLiteral("code")]  = QStringLiteral("bad_args");
    bad[QStringLiteral("error")] = QStringLiteral("max_cases out of range");
    const QJsonObject refused = RemoteControl::specConformanceBuildResponse(
        bad, rel(), QStringLiteral("abc123"));
    EXPECT_FALSE(refused.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(refused.contains(QStringLiteral("unchanged")));
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString().toStdString(),
              "bad_args");

    // The negative that makes (b) reachable at all.
    const std::string etagFn = ants_test::slurpFunctionBody(
        ciSource(), "ClaudeIntegration::isEtagSupportedTool");
    ASSERT_FALSE(etagFn.empty()) << "isEtagSupportedTool body not located";
    EXPECT_FALSE(ants_test::contains(etagFn, "spec_conformance"))
        << "the central etag hashes observations[]; wiring both mechanisms "
           "kills the 304 silently";
}

// The engine is handed an absolute path (it opens the file); the envelope
// crosses the wire, where an absolute path leaks the caller's home directory
// and differs per machine. § 2.3's example is project-relative.
TEST(spec_conformance_verb, PathIsRewrittenProjectRelative) {
    const QJsonObject out = RemoteControl::specConformanceBuildResponse(
        engineEnvelope(), rel(), QString());
    EXPECT_EQ(out.value(QStringLiteral("path")).toString().toStdString(),
              "docs/specs/x.md");
}

// The verb-contract minimum per docs/standards/mcp-tools.md: caller_cwd
// Required at BOTH declaration sites, `path` required and validated before the
// engine opens anything, max_cases forwarded unclamped, and a kindForName
// bucket so the verb is not tagged `[other]` in tools/list.
TEST(spec_conformance_verb, VerbContractMinimums) {
    const std::string mw =
        ants_test::stripComments(ants_test::slurpMainWindow());
    ASSERT_FALSE(mw.empty());
    // The registration statement, up to its terminating `;`.
    const std::string reg = ants_test::regionBetween(
        mw, "registerToolProvider(\"spec_conformance\"", ";");
    ASSERT_FALSE(reg.empty()) << "verb is not registered";
    EXPECT_TRUE(ants_test::contains(reg, "CallerCwdContract::Required"));

    const std::string ci = ciSource();
    ASSERT_FALSE(ci.empty());
    // The contract-table row, up to its `return ...;`.
    const std::string cc = ants_test::regionBetween(
        ci, "toolName == QStringLiteral(\"spec_conformance\")", ";");
    ASSERT_FALSE(cc.empty()) << "no explicit CallerCwdContract entry";
    EXPECT_TRUE(ants_test::contains(cc, "C::Required"));
    EXPECT_TRUE(ants_test::contains(ci, "specConf[\"name\"] = \"spec_conformance\""))
        << "no tools/list schema";

    // `path` is required — this verb runs one document, so an absent path has
    // no sane default (spec_lint's tree walk is what makes its path optional).
    // The whole descriptor — name + description + schema — up to the
    // `tools.append(specConf);` that ends it, so description growth
    // (ANTS-4370's fences paragraph) cannot push the schema out of view.
    const std::string block = ants_test::regionBetween(
        ci, "specConf[\"name\"] = \"spec_conformance\"", "tools.append(specConf);");
    ASSERT_FALSE(block.empty());
    // The required list, up to its terminating `;`.
    const std::string required =
        ants_test::regionBetween(block, "setInputSchema(specConf, schema,", ";");
    ASSERT_FALSE(required.empty());
    EXPECT_TRUE(ants_test::contains(required, "caller_cwd"));
    EXPECT_TRUE(ants_test::contains(required, "path"));
    EXPECT_TRUE(ants_test::contains(block, "max_cases"));
    EXPECT_TRUE(ants_test::contains(block, "etag_match"));

    // Every registered verb has a kindForName bucket (ANTS-1567); this one is
    // asserted here as well so the requirement is visible from its own lane.
    const std::size_t kind = ci.find("QString kindForName(const QString &name)");
    ASSERT_NE(kind, std::string::npos);
    EXPECT_TRUE(ants_test::contains(ants_test::slurpFunctionBody(ci, "QString kindForName("),
                    "spec_conformance"));

}

// Its own test, so a failed registration or schema check above does not hide
// these.
TEST(spec_conformance_verb, VerbContractHandler) {
    // The handler validates `path` before the engine opens anything, refuses an
    // absent one, and does NOT clamp max_cases — an out-of-range value refuses
    // the call (engine INV-7), and a qBound here would silently defeat that.
    const std::string handler = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpRemoteControl()),
        "RemoteControl::cmdSpecConformance");
    ASSERT_FALSE(handler.empty()) << "handler not found in any RC source";
    EXPECT_TRUE(ants_test::contains(handler, "validatePath("));
    const auto validate = handler.find("validatePath(");
    const auto run = handler.find("SpecConformance::run(");
    EXPECT_NE(run, std::string::npos);
    EXPECT_LT(validate, run) << "path must be validated before the engine runs";
    EXPECT_TRUE(ants_test::contains(handler, "check.err"));
    EXPECT_TRUE(ants_test::contains(handler, "path is required"));
    EXPECT_TRUE(ants_test::contains(handler, "max_cases"));
    EXPECT_FALSE(ants_test::contains(handler, "qBound"))
        << "max_cases must refuse out of range, not clamp";
}

// ANTS-6637 — a max_cases that is not a whole number refuses bad_args; it
// never falls back to the default 200. Driven on a bare RemoteControl, which
// this handler needs no MainWindow for.
TEST(SpecConformanceVerb, Ants6637MaxCasesMustBeAWholeNumber) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));
    QFile f(root + QStringLiteral("/docs/specs/x.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# X\n\nNo cases.\n");
    f.close();

    RemoteControl rc(nullptr);
    const auto call = [&](const QJsonValue &maxCases) {
        QJsonObject req{{QStringLiteral("caller_cwd"), root},
                        {QStringLiteral("path"), QStringLiteral("docs/specs/x.md")}};
        if (!maxCases.isUndefined()) req[QStringLiteral("max_cases")] = maxCases;
        return rc.cmdSpecConformance(req).object();
    };
    for (const QJsonValue &bad : {QJsonValue(2.5), QJsonValue(1e10), QJsonValue(5000),
                                  QJsonValue(QStringLiteral("500"))}) {
        const QJsonObject r = call(bad);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(r).toJson().toStdString();
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
            << QJsonDocument(r).toJson().toStdString();
    }
    EXPECT_TRUE(call(QJsonValue(5)).value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(call(QJsonValue(QJsonValue::Undefined)).value(QStringLiteral("ok")).toBool());
}
