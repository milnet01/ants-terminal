// ANTS-3663 — doc_lint VERB conformance test. Phase-1 rows: INV-2, INV-8,
// INV-11, INV-13. Behavioural rows drive the pure helper (and the engine, for the half INV-2
// asserts about narrowing) while wiring rows source-scrape the registration
// sites — the pattern ANTS-3601's, ANTS-3661's and ANTS-3660's verb tests use.
//
// ANTS-5506 adds two doc_facts verb-layer rows: INV-26 (version truth prefers
// `.claude/bump.json` over `CMakeLists.txt`) and INV-28 (the live tools/list
// schema is forwarded into verb_arg_unknown's map). Both need `cmdDocLint`'s
// two injected inputs (§ 2.6), which only a real MainWindow (or, here,
// ants-mcpd, which wires the same provider in src/mcpdmain.cpp) supplies — so
// both drive a real ants-mcpd child process via ants_test::McpdSession, the
// same harness tests/features/mcpd_call/ uses.
//
// ANTS-5294 adds INV-29..31 (`staged:true`, spec § 2.7). They drive
// `cmdDocLint` end to end on a bare RemoteControl against real git
// repositories, as spec_lint_verb's ANTS-5537 rows drive `cmdSpecLint`.

#include "remotecontrol.h"
#include "doclint.h"

#include "../standalone_mcp_server/mcpd_session.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"  // ANTS-3833 — slurpRemoteControl
#include "../../_support/testfiles.h"

#if !defined(ANTS_MAINWINDOW_SOURCES) || !defined(ANTS_RC_SOURCES) || \
    !defined(ANTS_CLAUDEINTEGRATION_SOURCES)
#error "doc_lint_verb test needs the test_claude source-path compile defs"
#endif
#ifndef ANTS_MCPD_BIN
#error "doc_lint_verb test needs ANTS_MCPD_BIN for the INV-26/INV-28 ants-mcpd cases"
#endif

namespace {

// A throwaway project root. Canonical for the reason doc_citations' shared
// fixture states: /tmp is a symlink on some distributions, and an
// uncanonicalised root makes every in-root citation look like an escape.
struct Tree {
    QTemporaryDir dir;
    QString root;
    Tree() : root(QFileInfo(dir.path()).canonicalFilePath()) {}
    void write(const QString &rel, const QByteArray &body) const {
        const QString abs = root + QLatin1Char('/') + rel;
        ants_test::writeFile(abs, body);
    }
};

DocLint::Options optsFor(const Tree &t) {
    DocLint::Options o;
    o.rootCanonical         = t.root;
    o.symbols.rootCanonical = t.root;
    o.specsDirRel           = QStringLiteral("docs/specs");
    return o;
}

// Defined with the staged:true fixtures below.
QJsonObject callDocLint(const QString &root, QJsonObject req);

int countVerb(const DocLint::Result &r, const QString &verb) {
    int n = 0;
    for (const DocFinding::Finding &f : r.findings) if (f.verb == verb) ++n;
    return n;
}

}  // namespace

// INV-2 — checks[] narrows findings AND counts together; an unknown name
// refuses bad_args.
//
// GUARDED BY AN UNFILTERED RUN FIRST. Without it the narrowing half passes
// against an engine that produces nothing at all, which is the state it first
// runs in.
TEST(DocLintVerb, Inv2CheckFilterAndUnknownName) {
    Tree t;
    const QString doc = QStringLiteral("docs/a.md");
    t.write(doc, "# A\n\n[dead](nowhere.md)\n\nsee `src/gone.cpp:1` here\n");
    // A real src/ makes the cited file ours and missing, not foreign_path.
    t.write(QStringLiteral("src/present.cpp"), "x\n");

    // Guard: BOTH checkers really do produce findings on this fixture.
    const DocLint::Result all = DocLint::run({doc}, optsFor(t));
    ASSERT_GE(countVerb(all, QStringLiteral("doc_integrity")), 1)
        << "fixture must produce doc_integrity findings, or the row asserts nothing";
    ASSERT_GE(countVerb(all, QStringLiteral("doc_citations")), 1)
        << "fixture must produce doc_citations findings, or the row asserts nothing";

    DocLint::Options narrowed = optsFor(t);
    narrowed.checks = {QStringLiteral("doc_integrity")};
    const DocLint::Result one = DocLint::run({doc}, narrowed);

    EXPECT_GE(countVerb(one, QStringLiteral("doc_integrity")), 1);
    EXPECT_EQ(0, countVerb(one, QStringLiteral("doc_citations")));

    // ...and `counts` narrows WITH the findings, not independently of them.
    const QJsonObject o = RemoteControl::docLintBuildResponse(one, 500);
    const QJsonObject counts = o.value(QStringLiteral("counts")).toObject();
    EXPECT_TRUE(counts.contains(QStringLiteral("doc_integrity")));
    EXPECT_FALSE(counts.contains(QStringLiteral("doc_citations")));
    EXPECT_FALSE(o.value(QStringLiteral("checks_run")).toArray()
                     .contains(QJsonValue(QStringLiteral("doc_citations"))));

    // The refusal arm. A filter that silently widened would return the report
    // the caller passed it to avoid, and say nothing about why.
    const QString rc = QString::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(rc.isEmpty());
    const QString handler = QString::fromStdString(
        ants_test::slurpFunctionBody(rc.toStdString(), "RemoteControl::cmdDocLint"));
    ASSERT_FALSE(handler.isEmpty()) << "cmdDocLint body not found";
    EXPECT_TRUE(handler.contains(QStringLiteral("bad_args")));
    EXPECT_TRUE(handler.contains(QStringLiteral("accepted")));
    // The GUARD, not merely the identifier. `checkNames()` also appears in the
    // `accepted` list this refusal emits, so asserting the bare name passes
    // against a handler whose membership test has been deleted — measured: that
    // mutation survived until this assertion replaced it.
    EXPECT_TRUE(handler.contains(QStringLiteral("!DocLint::checkNames().contains(")))
        << "the unknown-name refusal must be GATED on membership, not just mention it";

    const QJsonObject refused = callDocLint(
        t.root, {{QStringLiteral("checks"), QJsonArray{QStringLiteral("nope")}}});
    EXPECT_FALSE(refused.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_FALSE(refused.value(QStringLiteral("accepted")).toArray().isEmpty());
}

// INV-8 — the verb-contract minimum mcp-tools.md § Tests requires of every
// Required tool, in the arms ANTS-3601 INV-10 and INV-15 establish.
TEST(DocLintVerb, Inv8VerbContractMinimums) {
    // (1) caller_cwd Required — at the call site AND in the static table.
    const QString mw = QString::fromStdString(ants_test::slurpMainWindow());
    ASSERT_FALSE(mw.isEmpty());
    EXPECT_GE(mw.indexOf(QStringLiteral("registerToolProvider(\"doc_lint\"")), 0);
    EXPECT_TRUE(QString::fromStdString(ants_test::regionBetween(
                    mw.toStdString(), "registerToolProvider(\"doc_lint\"",
                    "registerToolProvider("))
                    .contains(QStringLiteral("CallerCwdContract::Required")));

    const QString ci = QString::fromStdString(ants_test::slurpClaudeIntegration());
    ASSERT_FALSE(ci.isEmpty());
    const int cc = ci.indexOf(QStringLiteral("toolName == QStringLiteral(\"doc_lint\")"));
    EXPECT_GE(cc, 0);
    EXPECT_TRUE(cc >= 0 && ci.mid(cc, 100).contains(QStringLiteral("C::Required")));
    EXPECT_TRUE(ci.contains(QStringLiteral("docLint[\"name\"] = \"doc_lint\"")));

    // (2) a supplied path is validated BEFORE any enumeration → bad_path.
    const QString rc = QString::fromStdString(ants_test::slurpRemoteControl());
    const QString handler = QString::fromStdString(
        ants_test::slurpFunctionBody(rc.toStdString(), "RemoteControl::cmdDocLint"));
    ASSERT_FALSE(handler.isEmpty()) << "cmdDocLint body not found";
    const QString pathArgs = QString::fromStdString(
        ants_test::slurpFunctionBody(rc.toStdString(), "docLintPathArgs("));
    EXPECT_TRUE(pathArgs.contains(QStringLiteral("validatePath(")));
    EXPECT_TRUE(pathArgs.contains(QStringLiteral("check.err")));
    const int validate  = handler.indexOf(QStringLiteral("docLintPathArgs("));
    ASSERT_GE(validate, 0);
    const int enumerate = handler.indexOf(QStringLiteral("docIntegrityEnumerate("));
    ASSERT_GE(enumerate, 0);
    EXPECT_LT(validate, enumerate)
        << "the path must be validated before the walk, not after it";
}

// INV-8 (3) — THE ARM THAT IS NOT A REFUSAL. Nothing to scan, as in a folder
// holding no document, is ok:true with an empty checked_docs. A non-existent
// path refuses before this (ANTS-5554, test in spec_lint_verb). Its own case so
// a wiring miss above cannot hide it.
TEST(DocLintVerb, Inv8NothingToScanIsOk) {
    const QJsonObject empty = RemoteControl::docLintBuildResponse({}, 500);
    EXPECT_TRUE(empty.value(QStringLiteral("ok")).toBool());
    for (const char *k : {"findings", "checked_docs", "checks_run"}) {
        const QJsonValue v = empty.value(QString::fromUtf8(k));
        EXPECT_TRUE(v.isArray() && v.toArray().isEmpty()) << k;
    }
    EXPECT_FALSE(empty.contains(QStringLiteral("truncated")));
    // ANTS-7816 — skipped and check_errors arrive empty: [] is "every document
    // read, every check finished". The omit-when-empty keys stay absent.
    for (const char *k : {"skipped", "check_errors"})
        EXPECT_TRUE(empty.value(QString::fromUtf8(k)).isArray()) << k;
    for (const char *k : {"pairs", "clusters", "check_stats"})
        EXPECT_FALSE(empty.contains(QString::fromUtf8(k)));
    // Phase 1 has no fix path, so the three fix-only keys are absent entirely —
    // files_written:0 on a report-only run would read as "tried and wrote
    // nothing" when the truth is "never entered the fix path".
    for (const char *k : {"fixed", "files_written", "fix_errors", "dry_run"})
        EXPECT_FALSE(empty.contains(QString::fromUtf8(k)));
}

// INV-11 — max_findings truncates AFTER the sort, and counts is computed before
// it. The PREFIX IDENTITY is the assertion: a cap applied during collection also
// returns five findings and also sets the flag, and only the comparison against
// the uncapped run tells the two apart.
TEST(DocLintVerb, Inv11CapTruncatesAfterTheSort) {
    DocLint::Result r;
    for (int i = 0; i < 12; ++i) {
        DocFinding::Finding f;
        f.verb = QStringLiteral("doc_integrity");
        f.kind = QStringLiteral("broken_link");
        f.file = QStringLiteral("docs/%1.md").arg(i, 2, 10, QLatin1Char('0'));
        f.line = 1 + i;
        f.message = QStringLiteral("target %1 not found").arg(i);
        f.emissionIndex = i;
        r.findings.append(f);
    }
    r.checkedDocs << QStringLiteral("docs/00.md");
    r.checksRun   << QStringLiteral("doc_integrity");

    const QJsonArray full =
        RemoteControl::docLintBuildResponse(r, 500).value(QStringLiteral("findings")).toArray();
    const QJsonObject capped = RemoteControl::docLintBuildResponse(r, 5);
    const QJsonArray page = capped.value(QStringLiteral("findings")).toArray();

    ASSERT_EQ(12, full.size());
    ASSERT_EQ(5, page.size());
    for (int i = 0; i < page.size(); ++i)
        EXPECT_EQ(full.at(i).toObject(), page.at(i).toObject())
            << "the page must be a PREFIX of the uncapped run";
    EXPECT_TRUE(capped.value(QStringLiteral("truncated")).toBool());

    // counts describes the whole run, not the page.
    const QJsonObject counts = capped.value(QStringLiteral("counts")).toObject()
                                   .value(QStringLiteral("doc_integrity")).toObject();
    EXPECT_EQ(12, counts.value(QStringLiteral("broken_link")).toInt());

    // An uncapped run carries no flag at all.
    EXPECT_FALSE(RemoteControl::docLintBuildResponse(r, 500)
                     .contains(QStringLiteral("truncated")));

    // The bounds are clamped, never refused: 0 -> 1 and 9999 -> 5000.
    const QString rc = QString::fromStdString(ants_test::slurpRemoteControl());
    const QString handler = QString::fromStdString(
        ants_test::slurpFunctionBody(rc.toStdString(), "RemoteControl::cmdDocLint"));
    ASSERT_FALSE(handler.isEmpty());
    EXPECT_TRUE(handler.contains(QStringLiteral("qBound(1,")));
    EXPECT_TRUE(handler.contains(QStringLiteral("5000")));
    EXPECT_TRUE(handler.contains(QStringLiteral("toInt(500)")));

    // Both ends through the handler: clamped, so neither call is refused.
    Tree t;
    t.write(QStringLiteral("docs/a.md"), "# A\n\n[x](gone.md)\n\n[y](lost.md)\n");
    const QJsonObject low = callDocLint(t.root, {{QStringLiteral("max_findings"), 0}});
    EXPECT_TRUE(low.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(low.value(QStringLiteral("findings")).toArray().size(), 1);
    EXPECT_TRUE(low.value(QStringLiteral("truncated")).toBool());
    const QJsonObject high = callDocLint(t.root, {{QStringLiteral("max_findings"), 9999}});
    EXPECT_TRUE(high.value(QStringLiteral("ok")).toBool());
    EXPECT_GE(high.value(QStringLiteral("findings")).toArray().size(), 2);
}

// INV-13 — no doc_lint call can short-circuit to {ok, unchanged}. A REGISTRATION
// assertion by necessity: a verb outside the ETag set returns no etag, so there
// is nothing to feed back, and an arbitrary etag_match would never match even
// for a verb that IS in the set. This is the row that fails against the obvious
// registration, which is to add doc_lint alongside its five siblings.
TEST(DocLintVerb, Inv13EtagNeverSkipsAFix) {
    const QString ci = QString::fromStdString(ants_test::slurpClaudeIntegration());
    ASSERT_FALSE(ci.isEmpty());

    // (a) the registered schema carries no etag_match property.
    const QString descriptor = QString::fromStdString(ants_test::regionBetween(
        ci.toStdString(), "docLint[\"name\"] = \"doc_lint\"", "tools.append(docLint);"));
    ASSERT_FALSE(descriptor.isEmpty()) << "doc_lint tools/list entry not found";
    EXPECT_FALSE(descriptor.contains(QStringLiteral("props[\"etag_match\"]")))
        << "doc_lint must not advertise a short-circuit it never performs";

    // (b) isEtagSupportedTool has no doc_lint entry.
    const QString fn = QString::fromStdString(ants_test::slurpFunctionBody(
        ci.toStdString(), "ClaudeIntegration::isEtagSupportedTool"));
    ASSERT_FALSE(fn.isEmpty()) << "isEtagSupportedTool body not found";
    EXPECT_FALSE(fn.contains(QStringLiteral("\"doc_lint\"")))
        << "an etag_match that matched would report a COMPLETED repair as unchanged";
}

namespace {

// A version_drift finding count, read out of the wire envelope.
int wireVersionDriftFindings(const QJsonObject &r) {
    int n = 0;
    for (const auto &v : r.value(QStringLiteral("findings")).toArray())
        if (v.toObject().value(QStringLiteral("kind")).toString() ==
            QStringLiteral("version_drift"))
            ++n;
    return n;
}

// § 2.6 — version_unavailable is always PRESENT and boolean whenever
// doc_facts ran, never omitted. Returning the QJsonValue (not toBool())
// lets the caller tell "false" from "absent": QJsonValue().toBool() is also
// false, so a bare toBool() comparison passes vacuously against a key the
// implementation never emits.
QJsonValue wireDocFactsVersionUnavailable(const QJsonObject &r) {
    return r.value(QStringLiteral("check_stats")).toObject()
        .value(QStringLiteral("doc_facts")).toObject()
        .value(QStringLiteral("version_unavailable"));
}

// Writes CMakeLists.txt (VERSION 1.0.0), a document claiming that same
// version, and — when `withBumpFile` — a `.claude/bump.json` whose
// version_source/version_pattern resolve to 2.0.0. Returns the project's
// canonical root, or an empty string on failure.
QString writeVersionTruthFixture(const QTemporaryDir &tmp, const QString &name,
                                 bool withBumpFile) {
    const QString proj = tmp.filePath(name);
    if (!QDir().mkpath(proj + QStringLiteral("/docs"))) return {};
    if (withBumpFile) {
        if (!QDir().mkpath(proj + QStringLiteral("/.claude"))) return {};
        QFile bump(proj + QStringLiteral("/.claude/bump.json"));
        if (!bump.open(QIODevice::WriteOnly)) return {};
        const QByteArray bumpBody = QByteArray(
            "{\n"
            "  \"version_source\": \"docs/VERSION_TRUTH.txt\",\n"
            "  \"version_pattern\": \"^([0-9]+\\\\.[0-9]+\\\\.[0-9]+)$\"\n"
            "}\n");
        if (bump.write(bumpBody) != bumpBody.size()) return {};
        QFile truth(proj + QStringLiteral("/docs/VERSION_TRUTH.txt"));
        if (!truth.open(QIODevice::WriteOnly)) return {};
        const QByteArray truthBody = "version\n2.0.0\nend\n";
        if (truth.write(truthBody) != truthBody.size()) return {};
    }
    QFile cmake(proj + QStringLiteral("/CMakeLists.txt"));
    if (!cmake.open(QIODevice::WriteOnly)) return {};
    const QByteArray cmakeBody = "project(x VERSION 1.0.0)\n";
    if (cmake.write(cmakeBody) != cmakeBody.size()) return {};
    QFile claim(proj + QStringLiteral("/docs/claim.md"));
    if (!claim.open(QIODevice::WriteOnly)) return {};
    const QByteArray claimBody =
        "# Claim\n\nVersion <strong>1.0.0</strong> is what this document says.\n";
    if (claim.write(claimBody) != claimBody.size()) return {};
    return QFileInfo(proj).canonicalFilePath();
}

}  // namespace

// ANTS-5506 INV-26 — cmdDocLint resolves the version from .claude/bump.json
// BEFORE CMakeLists.txt. With the bump file present (pointing at 2.0.0) the
// document's "Version <strong>1.0.0" claim mismatches -> one version_drift
// finding. Without the bump file, the fallback (CMakeLists.txt's own 1.0.0)
// matches the same claim -> none. version_unavailable is false in both runs:
// some source always resolves.
TEST(DocLintVerb, Inv26VersionTruthPrefersBumpFile) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QString withBump = writeVersionTruthFixture(tmp, QStringLiteral("inv26-with"), true);
    const QString withoutBump =
        writeVersionTruthFixture(tmp, QStringLiteral("inv26-without"), false);
    ASSERT_FALSE(withBump.isEmpty());
    ASSERT_FALSE(withoutBump.isEmpty());

    ants_test::McpdSession withSession(withBump, tmp.filePath(QStringLiteral("with.sock")));
    ASSERT_TRUE(withSession.started());
    const QJsonObject withResult = withSession.call(QStringLiteral("doc_lint"),
        QJsonObject{{"caller_cwd", withBump}, {"checks", QJsonArray{QStringLiteral("doc_facts")}}});
    ASSERT_FALSE(withResult.value(QStringLiteral("test_timeout")).toBool())
        << "doc_lint call (with bump.json) timed out";
    EXPECT_EQ(1, wireVersionDriftFindings(withResult))
        << "bump.json points at 2.0.0, the document claims 1.0.0 — a mismatch: "
        << QJsonDocument(withResult).toJson().toStdString();
    EXPECT_TRUE(withResult.value(QStringLiteral("checks_run")).toArray()
                    .contains(QJsonValue(QStringLiteral("doc_facts"))))
        << "doc_facts must actually have run, or the zero/one-finding "
           "comparison below is vacuous: "
        << QJsonDocument(withResult).toJson().toStdString();
    const QJsonValue withUnavailable = wireDocFactsVersionUnavailable(withResult);
    ASSERT_TRUE(withUnavailable.isBool())
        << "version_unavailable must be present and boolean whenever doc_facts "
           "ran (§ 2.6), not merely absent: "
        << QJsonDocument(withResult).toJson().toStdString();
    EXPECT_FALSE(withUnavailable.toBool())
        << QJsonDocument(withResult).toJson().toStdString();

    ants_test::McpdSession withoutSession(withoutBump, tmp.filePath(QStringLiteral("without.sock")));
    ASSERT_TRUE(withoutSession.started());
    const QJsonObject withoutResult = withoutSession.call(QStringLiteral("doc_lint"),
        QJsonObject{{"caller_cwd", withoutBump}, {"checks", QJsonArray{QStringLiteral("doc_facts")}}});
    ASSERT_FALSE(withoutResult.value(QStringLiteral("test_timeout")).toBool())
        << "doc_lint call (without bump.json) timed out";
    EXPECT_EQ(0, wireVersionDriftFindings(withoutResult))
        << "no bump.json: falls back to CMakeLists.txt's 1.0.0, matching the "
           "document's claim — no drift: "
        << QJsonDocument(withoutResult).toJson().toStdString();
    EXPECT_TRUE(withoutResult.value(QStringLiteral("checks_run")).toArray()
                    .contains(QJsonValue(QStringLiteral("doc_facts"))))
        << "doc_facts must actually have run, or the zero-finding result "
           "above is vacuous (it never ran at all): "
        << QJsonDocument(withoutResult).toJson().toStdString();
    const QJsonValue withoutUnavailable = wireDocFactsVersionUnavailable(withoutResult);
    ASSERT_TRUE(withoutUnavailable.isBool())
        << "version_unavailable must be present and boolean whenever doc_facts "
           "ran (§ 2.6), not merely absent: "
        << QJsonDocument(withoutResult).toJson().toStdString();
    EXPECT_FALSE(withoutUnavailable.toBool())
        << QJsonDocument(withoutResult).toJson().toStdString();
}

// ANTS-7182 — § 2.6: with no bump file and no CMakeLists.txt, the version is
// pyproject.toml's [project] version, else its [tool.poetry] one; another
// table's `version` (the decoy 9.9.9) is never taken. The document claims the
// right version, so a resolved, correct version gives no finding.
TEST(DocLintVerb, Ants7182PyprojectVersion) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto project = [&tmp](const QString &name, const QByteArray &toml,
                                const QByteArray &version) {
        const QString proj = tmp.filePath(name);
        QDir().mkpath(proj + QStringLiteral("/docs"));
        QFile t(proj + QStringLiteral("/pyproject.toml"));
        QFile c(proj + QStringLiteral("/docs/claim.md"));
        if (!t.open(QIODevice::WriteOnly) || !c.open(QIODevice::WriteOnly)) return QString();
        t.write(toml);
        c.write("# Claim\n\nVersion <strong>" + version + "</strong> is what this says.\n");
        return QFileInfo(proj).canonicalFilePath();
    };
    const QString pep621 = project(QStringLiteral("pep621"),
        "[tool.other]\nversion = \"9.9.9\"\n\n[project]\nname = \"x\"\nversion = \"2.0.2\"\n", "2.0.2");
    const QString poetry = project(QStringLiteral("poetry"),
        "[tool.poetry]\nname = \"x\"\nversion = '3.1.0'\n[[tool.other]]\nversion = \"9.9.9\"\n", "3.1.0");
    for (const QString &proj : {pep621, poetry}) {
        ASSERT_FALSE(proj.isEmpty());
        ants_test::McpdSession s(proj, tmp.filePath(QFileInfo(proj).fileName() + ".sock"));
        ASSERT_TRUE(s.started());
        const QJsonObject r = s.call(QStringLiteral("doc_lint"),
            QJsonObject{{"caller_cwd", proj}, {"checks", QJsonArray{QStringLiteral("doc_facts")}}});
        ASSERT_FALSE(r.value(QStringLiteral("test_timeout")).toBool()) << proj.toStdString();
        const QJsonValue unavailable = wireDocFactsVersionUnavailable(r);
        ASSERT_TRUE(unavailable.isBool()) << QJsonDocument(r).toJson().toStdString();
        EXPECT_FALSE(unavailable.toBool()) << "no version found in " << proj.toStdString();
        EXPECT_EQ(0, wireVersionDriftFindings(r)) << "the wrong table's version was taken: "
                                                  << QJsonDocument(r).toJson().toStdString();
    }
}

// ANTS-8137 — with none of those, the version is package.json's. 0.0.0 is what
// an unpublished package carries, not a version its documents could claim.
TEST(DocLintVerb, Ants8137PackageJsonVersion) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto facts = [&tmp](const QString &name, const QByteArray &json) {
        const QString dir = tmp.filePath(name);
        QDir().mkpath(dir + QStringLiteral("/docs"));
        QFile p(dir + QStringLiteral("/package.json"));
        QFile c(dir + QStringLiteral("/docs/claim.md"));
        if (!p.open(QIODevice::WriteOnly) || !c.open(QIODevice::WriteOnly)) return QJsonObject();
        p.write(json);
        c.write("# Claim\n\nVersion <strong>0.5.0</strong> is what this says.\n");
        p.close();
        c.close();
        const QString proj = QFileInfo(dir).canonicalFilePath();
        ants_test::McpdSession s(proj, tmp.filePath(name + QStringLiteral(".sock")));
        if (!s.started()) return QJsonObject();
        return s.call(QStringLiteral("doc_lint"),
            QJsonObject{{"caller_cwd", proj}, {"checks", QJsonArray{QStringLiteral("doc_facts")}}});
    };
    const QJsonObject node = facts(QStringLiteral("node"),
        "{\"dependencies\": {\"x\": {\"version\": \"9.9.9\"}}, \"version\": \"0.6.0\"}");
    ASSERT_TRUE(wireDocFactsVersionUnavailable(node).isBool()) << QJsonDocument(node).toJson().toStdString();
    EXPECT_FALSE(wireDocFactsVersionUnavailable(node).toBool());
    EXPECT_EQ(1, wireVersionDriftFindings(node)) << QJsonDocument(node).toJson().toStdString();
    EXPECT_TRUE(wireDocFactsVersionUnavailable(facts(QStringLiteral("zero"), "{\"version\": \"0.0.0\"}")).toBool());
}

// ANTS-7183 — doc_symbols honours the project's .ants_doc_drift_allow.txt
// (ANTS-3600 § 2.6): a name the docs mention on purpose but the code never
// defines, an X11 atom say, is no unresolved_symbol once listed there.
TEST(DocLintVerb, Ants7183AllowlistedNameIsNoUnresolvedSymbol) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.filePath(QStringLiteral("allow"));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/docs")));
    QFile doc(proj + QStringLiteral("/docs/x11.md"));
    ASSERT_TRUE(doc.open(QIODevice::WriteOnly));
    // A call, so it raises a finding unlisted (a bare name never does, ANTS-7158).
    doc.write("# X11\n\nThe window class comes from `WM_CLASS_ATOM_X()`.\n");
    doc.close();
    const QString root = QFileInfo(proj).canonicalFilePath();
    const auto unresolved = [&](const char *sock) {
        ants_test::McpdSession s(root, tmp.filePath(QString::fromLatin1(sock)));
        EXPECT_TRUE(s.started());
        const QJsonObject r = s.call(QStringLiteral("doc_lint"),
            QJsonObject{{"caller_cwd", root}, {"checks", QJsonArray{QStringLiteral("doc_symbols")}}});
        // A call that never ran the check would count 0 too.
        EXPECT_FALSE(r.value(QStringLiteral("test_timeout")).toBool());
        EXPECT_TRUE(r.value(QStringLiteral("checks_run")).toArray()
                        .contains(QJsonValue(QStringLiteral("doc_symbols"))));
        int n = 0;
        for (const QJsonValue &f : r.value(QStringLiteral("findings")).toArray())
            if (f.toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("unresolved_symbol"))
                ++n;
        return n;
    };
    EXPECT_EQ(unresolved("a.sock"), 1) << "setup: the name should be unresolved unlisted";
    QFile allow(root + QStringLiteral("/.ants_doc_drift_allow.txt"));
    ASSERT_TRUE(allow.open(QIODevice::WriteOnly));
    allow.write("# X11 atoms\nWM_CLASS_ATOM_X()\n");  // the span as the doc writes it
    allow.close();
    EXPECT_EQ(unresolved("b.sock"), 0) << "an allowlisted name was still reported";
}

// ANTS-7810 — the doc_integrity verb checks an anchor in a link to a file it
// was not asked to check, and `exclude` leaves path globs out of the walk.
TEST(DocLintVerb, Ants7810DocIntegrityOutOfScopeAnchorAndExclude) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.filePath(QStringLiteral("p7810"));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/docs/archive")));
    const auto put = [&](const QString &rel, const QByteArray &text) {
        return ants_test::writeFile(proj + QLatin1Char('/') + rel, text);
    };
    ASSERT_TRUE(put(QStringLiteral("CLAUDE.md"), "# Rules\n"));
    ASSERT_TRUE(put(QStringLiteral("docs/a.md"), "# A\n\nSee [rules](../CLAUDE.md#key-rules).\n"));
    ASSERT_TRUE(put(QStringLiteral("docs/archive/old.md"), "# Old\n\n[x](#gone)\n"));
    const QString root = QFileInfo(proj).canonicalFilePath();
    ants_test::McpdSession s(root, tmp.filePath(QStringLiteral("d.sock")));
    ASSERT_TRUE(s.started());
    const auto run = [&](const QJsonObject &extra) {
        QJsonObject args{{"caller_cwd", root}, {"paths", QJsonArray{QStringLiteral("docs")}}};
        for (auto it = extra.begin(); it != extra.end(); ++it) args[it.key()] = it.value();
        return s.call(QStringLiteral("doc_integrity"), args);
    };
    const auto deadIn = [](const QJsonObject &r, const QString &file) {
        int n = 0;
        for (const QJsonValue &f : r.value(QStringLiteral("findings")).toArray())
            if (f.toObject().value(QStringLiteral("kind")).toString() == QStringLiteral("dead_anchor") &&
                f.toObject().value(QStringLiteral("file")).toString() == file)
                ++n;
        return n;
    };
    const QJsonObject all = run({});
    EXPECT_EQ(deadIn(all, QStringLiteral("docs/a.md")), 1) << "CLAUDE.md#key-rules was not checked";
    EXPECT_EQ(deadIn(all, QStringLiteral("docs/archive/old.md")), 1) << "setup: archive is walked";

    const QJsonObject ex = run({{"exclude", QJsonArray{QStringLiteral("docs/archive/*")}}});
    EXPECT_EQ(deadIn(ex, QStringLiteral("docs/archive/old.md")), 0) << "exclude was ignored";
    EXPECT_FALSE(ex.value(QStringLiteral("checked_docs")).toArray()
                     .contains(QStringLiteral("docs/archive/old.md")));
    EXPECT_EQ(ex.value(QStringLiteral("excluded")).toInt(-1), 1);

    const QJsonObject bad = run({{"exclude", QStringLiteral("docs/archive")}});
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

// ANTS-5506 INV-28 — the verb layer forwards the LIVE tools/list schema. An
// ants-mcpd session that has served tools/list before calling doc_lint sees
// two verb_arg_unknown findings over three doc_lint call spans: a typo'd
// "pathz" key, a clean {encoding, path} call, and an "etag_match" key doc_lint
// does not honour (§ 2.5 — doc_lint is outside isEtagSupportedTool, INV-13).
// schema_unavailable is false because tools/list was served first.
TEST(DocLintVerb, Inv28LiveSchemaIsForwarded) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.filePath(QStringLiteral("inv28"));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/docs")));
    QFile f(proj + QStringLiteral("/docs/calls.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    const QByteArray body =
        "# Calls\n"
        "\n"
        "`doc_lint {pathz:\"docs\"}`\n"
        "\n"
        "`doc_lint {encoding:\"tabular\", path:\"docs\"}`\n"
        "\n"
        "`doc_lint {etag_match:\"e\"}`\n";
    ASSERT_EQ(f.write(body), body.size());
    f.close();
    const QString root = QFileInfo(proj).canonicalFilePath();

    ants_test::McpdSession session(root, tmp.filePath(QStringLiteral("inv28.sock")));
    ASSERT_TRUE(session.started());

    // Serve tools/list FIRST — before it, the vocabulary provider's published
    // copy is empty and verb_arg_unknown does not run at all (§ 2.6).
    const int listId = session.send(QStringLiteral("tools/list"));
    const QJsonObject listReply = session.await(listId);
    ASSERT_FALSE(listReply.value(QStringLiteral("test_timeout")).toBool())
        << "tools/list timed out";

    const QJsonObject r = session.call(QStringLiteral("doc_lint"),
        QJsonObject{{"caller_cwd", root}, {"checks", QJsonArray{QStringLiteral("doc_facts")}}});
    ASSERT_FALSE(r.value(QStringLiteral("test_timeout")).toBool())
        << "doc_lint call timed out";

    QStringList unknownArgMessages;
    for (const auto &v : r.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject fo = v.toObject();
        if (fo.value(QStringLiteral("kind")).toString() ==
            QStringLiteral("verb_arg_unknown"))
            unknownArgMessages << fo.value(QStringLiteral("message")).toString();
    }
    ASSERT_EQ(2, unknownArgMessages.size())
        << QJsonDocument(r).toJson().toStdString();
    bool sawPathz = false, sawEtagMatch = false;
    for (const QString &m : unknownArgMessages) {
        if (m.contains(QStringLiteral("pathz"))) sawPathz = true;
        if (m.contains(QStringLiteral("etag_match"))) sawEtagMatch = true;
    }
    EXPECT_TRUE(sawPathz) << QJsonDocument(r).toJson().toStdString();
    EXPECT_TRUE(sawEtagMatch)
        << "doc_lint does not honour ETags (§ 2.5) — etag_match must be "
           "flagged as an unknown top-level key: "
        << QJsonDocument(r).toJson().toStdString();

    // § 2.6 — schema_unavailable must be PRESENT and boolean whenever
    // doc_facts ran, never merely absent: QJsonValue().toBool() is also
    // false, so a bare toBool() comparison passes vacuously against a key
    // the implementation never emits.
    const QJsonValue schemaUnavailable = r.value(QStringLiteral("check_stats")).toObject()
        .value(QStringLiteral("doc_facts")).toObject()
        .value(QStringLiteral("schema_unavailable"));
    ASSERT_TRUE(schemaUnavailable.isBool())
        << "schema_unavailable must be present and boolean whenever doc_facts ran: "
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_FALSE(schemaUnavailable.toBool())
        << "tools/list was served before this call: " << QJsonDocument(r).toJson().toStdString();
}

// ===========================================================================
// ANTS-5294 — staged:true (spec § 2.7; INV-29, INV-30, INV-31).
// ===========================================================================
namespace {

// Resolved once, so every fixture runs the real git.
QString realGit() {
    static const QString g = QStandardPaths::findExecutable(QStringLiteral("git"));
    return g;
}

bool gitRun(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(realGit(),
            QStringList{QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                        QStringLiteral("-c"), QStringLiteral("user.name=t"),
                        QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")}
                << args);
    if (!p.waitForFinished(20000)) return false;
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

bool gitCommitAll(const QString &dir) {
    return gitRun(dir, {QStringLiteral("add"), QStringLiteral("-A")}) &&
           gitRun(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                        QStringLiteral("-m"), QStringLiteral("x")});
}

QJsonObject callDocLint(const QString &root, QJsonObject req) {
    req[QStringLiteral("caller_cwd")] = root;
    RemoteControl rc(nullptr);
    return rc.cmdDocLint(req).object();
}

std::string dumpJson(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
}

// The three checkers INV-29 names, and only those, so another checker's
// findings on the fixture cannot move a count.
QJsonArray inv29Checks() {
    return QJsonArray{QStringLiteral("doc_integrity"), QStringLiteral("doc_citations"),
                      QStringLiteral("doc_facts")};
}

QMap<QString, int> lineByVerb(const QJsonObject &r) {
    QMap<QString, int> out;
    for (const QJsonValue &v : r.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject f = v.toObject();
        out.insert(f.value(QStringLiteral("verb")).toString(),
                   f.value(QStringLiteral("line")).toInt());
    }
    return out;
}

const QByteArray kClean = "# A\n\nclean text.\n";
// One defect per checker, on lines 4, 6 and 8.
const QByteArray kDefects =
    "# A\n\nclean text.\n[x](missing.md)\n\nsee `src/nothere.cpp:3` here\n\n"
    "<invoke name=\"x\">\n";

}  // namespace

// INV-29 — under staged:true every checker reads the index copy, the two
// adapters included. Each arm is the other's control: an adapter that reads
// the disk loses its finding in the first arm and gains one in the second.
TEST(DocLintVerb, Inv29StagedTextReachesEveryChecker) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString doc = QStringLiteral("docs/a.md");
    // A real src/ makes the cited file ours and missing, not foreign_path.
    t.write(QStringLiteral("src/present.cpp"), "x\n");
    t.write(doc, kClean);
    ASSERT_TRUE(gitCommitAll(t.root));

    // Arm 1: defects staged, worktree clean.
    t.write(doc, kDefects);
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), doc}));
    t.write(doc, kClean);
    {
        QJsonObject q;
        q[QStringLiteral("checks")] = inv29Checks();
        const QJsonObject plain = callDocLint(t.root, q);
        ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dumpJson(plain);
        EXPECT_EQ(0, plain.value(QStringLiteral("findings")).toArray().size())
            << "control: the worktree copy is clean: " << dumpJson(plain);

        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callDocLint(t.root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        EXPECT_EQ(3, r.value(QStringLiteral("findings")).toArray().size()) << dumpJson(r);
        const QMap<QString, int> lines = lineByVerb(r);
        EXPECT_EQ(4, lines.value(QStringLiteral("doc_integrity"))) << dumpJson(r);
        EXPECT_EQ(6, lines.value(QStringLiteral("doc_citations"))) << dumpJson(r);
        EXPECT_EQ(8, lines.value(QStringLiteral("doc_facts"))) << dumpJson(r);
    }

    // Arm 2: a clean copy that differs from HEAD staged, defects in the
    // worktree. Differing from HEAD keeps the document in the staged set.
    const QByteArray cleanEdited = kClean + "another line.\n";
    t.write(doc, cleanEdited);
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), doc}));
    t.write(doc, kDefects);
    {
        QJsonObject q;
        q[QStringLiteral("checks")] = inv29Checks();
        const QJsonObject plain = callDocLint(t.root, q);
        ASSERT_TRUE(plain.value(QStringLiteral("ok")).toBool()) << dumpJson(plain);
        EXPECT_EQ(3, plain.value(QStringLiteral("findings")).toArray().size())
            << "control: the worktree copy holds three defects: " << dumpJson(plain);

        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callDocLint(t.root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        EXPECT_EQ(0, r.value(QStringLiteral("findings")).toArray().size()) << dumpJson(r);
        EXPECT_EQ(QJsonArray{doc}, r.value(QStringLiteral("checked_docs")).toArray())
            << dumpJson(r);
    }
}

// INV-30 — the staged document set is git's, not the walk's. A tree walk
// lists docs/b.md and, with no path, misses README.md; a listing without
// --no-renames misses docs/e.md, and one without -z misses docs/é.md.
TEST(DocLintVerb, Inv30StagedSetIsGits) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    t.write(QStringLiteral("README.md"), "# R\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n");
    t.write(QStringLiteral("docs/c.md"), "# C\n");
    t.write(QStringLiteral("docs/old.md"), "# Old\n\nkept body so the rename is detectable.\n");
    ASSERT_TRUE(gitCommitAll(t.root));

    t.write(QStringLiteral("README.md"), "# R\n\nedited.\n");
    t.write(QStringLiteral("docs/a.md"), "# A\n");
    t.write(QString::fromUtf8("docs/\xc3\xa9.md"), "# E acute\n");
    t.write(QStringLiteral("notes.txt"), "not a document\n");
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), QStringLiteral("README.md"),
                                QStringLiteral("docs/a.md"),
                                QString::fromUtf8("docs/\xc3\xa9.md"),
                                QStringLiteral("notes.txt")}));
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("rm"), QStringLiteral("-q"),
                                QStringLiteral("docs/c.md")}));
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("mv"), QStringLiteral("docs/old.md"),
                                QStringLiteral("docs/e.md")}));
    t.write(QStringLiteral("docs/b.md"), "# B\n\nunstaged edit.\n");

    const QString eAcute = QString::fromUtf8("docs/\xc3\xa9.md");
    {
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callDocLint(t.root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        const QJsonArray want{QStringLiteral("README.md"), QStringLiteral("docs/a.md"),
                              QStringLiteral("docs/e.md"), eAcute};
        EXPECT_EQ(want, r.value(QStringLiteral("checked_docs")).toArray()) << dumpJson(r);
    }
    {
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        q[QStringLiteral("path")]   = QStringLiteral("docs");
        const QJsonObject r = callDocLint(t.root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        const QJsonArray want{QStringLiteral("docs/a.md"), QStringLiteral("docs/e.md"), eAcute};
        EXPECT_EQ(want, r.value(QStringLiteral("checked_docs")).toArray()) << dumpJson(r);
    }
}

// INV-31 — the staged refusals run no checker. The document carries a TOC gap
// fix:true would repair, so a fix that ran instead of refusing changes bytes.
TEST(DocLintVerb, Inv31StagedRefusalsRunNothing) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    const QString doc = QStringLiteral("docs/a.md");
    const QByteArray tocGap =
        "# Doc\n\n## Contents\n\n- [Alpha](#alpha)\n- [Gamma](#gamma)\n\n"
        "## Alpha\n\na\n\n## Beta\n\nb\n\n## Gamma\n\ng\n";
    t.write(doc, kClean);
    ASSERT_TRUE(gitCommitAll(t.root));
    t.write(doc, tocGap);
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), doc}));

    // Guard: a plain fix run on a copy of this document would repair it, so
    // byte-identical below is not vacuous.
    {
        Tree probe;
        probe.write(doc, tocGap);
        QJsonObject q;
        q[QStringLiteral("fix")] = true;
        const QJsonObject r = callDocLint(probe.root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        ASSERT_EQ(1, r.value(QStringLiteral("files_written")).toInt())
            << "fixture lost its repairable TOC gap: " << dumpJson(r);
    }

    {
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        q[QStringLiteral("fix")]    = true;
        const QJsonObject r = callDocLint(t.root, q);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        EXPECT_EQ(QStringLiteral("bad_mode_combo"), r.value(QStringLiteral("code")).toString())
            << dumpJson(r);
        QFile f(t.root + QStringLiteral("/") + doc);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        EXPECT_EQ(tocGap, f.readAll()) << "a refused call wrote the worktree";
    }

    // Outside any git work tree.
    {
        Tree bare;
        bare.write(doc, kClean);
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callDocLint(bare.root, q);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        EXPECT_EQ(QStringLiteral("not_a_git_repo"), r.value(QStringLiteral("code")).toString())
            << dumpJson(r);
    }
}

// ANTS-5293 — genre:"auto" reaches the engine and its report reaches the
// response; the default and an unknown value do neither. Contract:
// tests/features/doc_lint_genre/spec.md.
TEST(DocLintVerb, GenreArgReachesTheEngine) {
    Tree t;
    t.write(QStringLiteral("docs/design.md"), QByteArray("# D\n\nGenre: spec\n\nBody.\n"));
    t.write(QStringLiteral("docs/odd.md"), QByteArray("# O\n\nGenre: poem\n"));

    QJsonObject q;
    q[QStringLiteral("genre")] = QStringLiteral("auto");
    const QJsonObject autoRun = callDocLint(t.root, q);
    ASSERT_TRUE(autoRun.value(QStringLiteral("ok")).toBool()) << dumpJson(autoRun);
    EXPECT_EQ(QStringLiteral("spec"),
              autoRun.value(QStringLiteral("genres")).toObject()
                  .value(QStringLiteral("docs/design.md")).toString()) << dumpJson(autoRun);
    EXPECT_EQ(QStringLiteral("poem"),
              autoRun.value(QStringLiteral("genre_unknown")).toObject()
                  .value(QStringLiteral("docs/odd.md")).toString()) << dumpJson(autoRun);
    EXPECT_TRUE(autoRun.value(QStringLiteral("checks_run")).toArray()
                    .contains(QJsonValue(QStringLiteral("spec_lint")))) << dumpJson(autoRun);

    const QJsonObject pathRun = callDocLint(t.root, QJsonObject{});
    ASSERT_TRUE(pathRun.value(QStringLiteral("ok")).toBool()) << dumpJson(pathRun);
    EXPECT_FALSE(pathRun.contains(QStringLiteral("genres"))) << dumpJson(pathRun);
    EXPECT_FALSE(pathRun.contains(QStringLiteral("genre_unknown"))) << dumpJson(pathRun);
    EXPECT_FALSE(pathRun.value(QStringLiteral("checks_run")).toArray()
                     .contains(QJsonValue(QStringLiteral("spec_lint")))) << dumpJson(pathRun);

    q[QStringLiteral("genre")] = QStringLiteral("poem");
    const QJsonObject bad = callDocLint(t.root, q);
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool()) << dumpJson(bad);
    EXPECT_EQ(QStringLiteral("bad_args"), bad.value(QStringLiteral("code")).toString())
        << dumpJson(bad);
}

// ANTS-6315 — the project's spec_test_clause_coverage reaches doc_lint as it
// reaches spec_lint, so the two verbs agree about one spec.
TEST(DocLintVerb, Ants6315ProjectCoverageSwitchReachesTheSpecChecker) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/.ants")));
    QFile spec(root + QStringLiteral("/docs/specs/ANTS-1.md"));
    ASSERT_TRUE(spec.open(QIODevice::WriteOnly));
    spec.write("# ANTS-1 — a spec\n\n## 3. Invariants\n\n"
               "- **INV-1** — a. *Test:* x → y.\n"
               "- **INV-2** — b. *Test:* x → z.\n\n"
               "## 6. Tests\n\nINV-1 is covered by the fixture.\n");
    spec.close();
    QJsonObject q;
    q[QStringLiteral("checks")] = QJsonArray{QStringLiteral("spec_lint")};
    const auto gaps = [&] {
        const QJsonObject r = callDocLint(root, q);
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
        return r.value(QStringLiteral("counts")).toObject()
            .value(QStringLiteral("spec_lint")).toObject()
            .value(QStringLiteral("test_coverage_gap")).toInt();
    };
    EXPECT_EQ(gaps(), 1) << "the default compares the Tests section's id list";

    QFile settings(root + QStringLiteral("/.ants/project.json"));
    ASSERT_TRUE(settings.open(QIODevice::WriteOnly));
    settings.write("{\"spec_test_clause_coverage\":true}");
    settings.close();
    EXPECT_EQ(gaps(), 0) << "the switch was not read";
}

// ANTS-6637 — project-global INV numbering reaches doc_lint as it reaches
// spec_lint: INV-2, owned by ANTS-2.md, is no gap in ANTS-1.md.
TEST(DocLintVerb, Ants6637SiblingInvNumbersAreNoGap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));
    const auto write = [&](const char *rel, const char *body) {
        QFile f(root + QLatin1Char('/') + QLatin1String(rel));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    };
    write("docs/specs/ANTS-1.md", "# ANTS-1 — one\n\n## 3. Invariants\n\n"
                                  "- **INV-1** — a.\n- **INV-3** — c.\n");
    write("docs/specs/ANTS-2.md", "# ANTS-2 — two\n\n## 3. Invariants\n\n"
                                  "- **INV-2** — b.\n");
    QJsonObject q;
    q[QStringLiteral("checks")] = QJsonArray{QStringLiteral("spec_lint")};
    const QJsonObject r = callDocLint(root, q);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
    EXPECT_EQ(r.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("spec_lint")).toObject()
                  .value(QStringLiteral("invariant_id_gap")).toInt(), 0)
        << dumpJson(r);
    EXPECT_TRUE(r.value(QStringLiteral("checks_run")).toArray()
                    .contains(QJsonValue(QStringLiteral("spec_lint")))) << dumpJson(r);

    // Control: without the sibling that owns INV-2, the gap is reported.
    ASSERT_TRUE(QFile::remove(root + QStringLiteral("/docs/specs/ANTS-2.md")));
    const QJsonObject alone = callDocLint(root, q);
    EXPECT_EQ(alone.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("spec_lint")).toObject()
                  .value(QStringLiteral("invariant_id_gap")).toInt(), 1)
        << dumpJson(alone);
}

// ANTS-6834 — a backticked name the symbol walks find nowhere raises no
// unresolved_symbol when a tracked file they skip writes it: an installer's
// attribute, a workflow's environment variable. A comment in code, another
// document and an untracked file are no such place, so a removed function
// still reports.
TEST(DocLintVerb, Ants6834NameInASkippedTrackedFileIsNoFinding) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    t.write(QStringLiteral("packaging/app.wxs"), "<Package UpgradeCode=\"FE9B\" />\n");
    t.write(QStringLiteral(".github/workflows/release.yml"),
            "env:\n  RELEASE_SIGNING_KEY: ${{ secrets.RELEASE_SIGNING_KEY }}\n");
    t.write(QStringLiteral("src/a.cpp"), "// GoneHelper was removed\nint kept = 0;\n");
    t.write(QStringLiteral("docs/other.md"), "`GoneHelper()` once lived here.\n");
    t.write(QStringLiteral("docs/a.md"),
            // Calls, so each raises a finding unless found (a bare name never does,
            // ANTS-7158).
            "# A\n\n`UpgradeCode()` `RELEASE_SIGNING_KEY()` `GoneHelper()` `UntrackedKey()`\n");
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), QStringLiteral("-A")}));
    t.write(QStringLiteral("packaging/new.wxs"), "<Package UntrackedKey=\"1\" />\n");

    QJsonObject q;
    q[QStringLiteral("checks")] = QJsonArray{QStringLiteral("doc_symbols")};
    const QJsonObject r = callDocLint(t.root, q);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
    QStringList unresolved;
    for (const QJsonValue &v : r.value(QStringLiteral("findings")).toArray()) {
        const QJsonObject f = v.toObject();
        if (f.value(QStringLiteral("file")).toString() == QLatin1String("docs/a.md")
            && f.value(QStringLiteral("kind")).toString() == QLatin1String("unresolved_symbol"))
            unresolved << f.value(QStringLiteral("message")).toString();
    }
    const QString all = unresolved.join(QLatin1Char('|'));
    EXPECT_EQ(unresolved.size(), 2) << dumpJson(r);
    EXPECT_TRUE(all.contains(QStringLiteral("`GoneHelper`"))) << dumpJson(r);
    EXPECT_TRUE(all.contains(QStringLiteral("`UntrackedKey`"))) << dumpJson(r);
    EXPECT_FALSE(all.contains(QStringLiteral("UpgradeCode"))) << dumpJson(r);
    EXPECT_FALSE(all.contains(QStringLiteral("RELEASE_SIGNING_KEY"))) << dumpJson(r);
}

// ANTS-3663-INV-32 (ANTS-4917) — the reply says how many distinct names the run
// had and how many it looked up, so a thin doc_symbols result reads as one.
TEST(DocLintVerb, Ants4917NeedleTotalsReachTheReply) {
    Tree t;
    t.write(QStringLiteral("src/a.cpp"), "void AlphaThing::run() {}\n");
    t.write(QStringLiteral("docs/a.md"), "# A\n\n`AlphaThing::run()` and `GoneHelper()`.\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n\n`GoneHelper()` again.\n");
    const QJsonObject r = callDocLint(
        t.root, {{QStringLiteral("checks"), QJsonArray{QStringLiteral("doc_symbols")}}});
    const QJsonObject s = r.value(QStringLiteral("check_stats")).toObject()
                              .value(QStringLiteral("doc_symbols")).toObject();
    EXPECT_EQ(s.value(QStringLiteral("needles_total")).toInt(-1), 2) << dumpJson(r);
    EXPECT_EQ(s.value(QStringLiteral("needles_checked")).toInt(-1), 2) << dumpJson(r);
    EXPECT_EQ(s.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("total")).toInt(), 3) << dumpJson(r);

    // Checked and total are not one number written twice.
    DocLint::Result cut;
    cut.checksRun << QStringLiteral("doc_symbols");
    cut.stats.symbolNeedlesTotal   = 9;
    cut.stats.symbolNeedlesChecked = 4;
    const QJsonObject c = RemoteControl::docLintBuildResponse(cut, 500)
                              .value(QStringLiteral("check_stats")).toObject()
                              .value(QStringLiteral("doc_symbols")).toObject();
    EXPECT_EQ(c.value(QStringLiteral("needles_total")).toInt(), 9);
    EXPECT_EQ(c.value(QStringLiteral("needles_checked")).toInt(), 4);
}

// ANTS-7298 — `exclude` leaves documents out of the walk by path glob (a
// fixture tree of deliberately broken files failed doc_citations), and
// `max_doc_bytes` raises the per-document cap that skipped ROADMAP.md.
TEST(DocLintVerb, Ants7298ExcludeAndMaxDocBytes) {
    Tree t;
    t.write(QStringLiteral("docs/a.md"), "# A\n\nFine.\n");
    t.write(QStringLiteral("docs/fixtures/bad/b.md"), "# B\n\n[gone](nowhere.md)\n");
    t.write(QStringLiteral("docs/big.md"),
            "# Big\n\n" + QByteArray(3 * 1024 * 1024, 'x') + "\n");

    QJsonObject q;
    q[QStringLiteral("checks")]        = QJsonArray{QStringLiteral("doc_integrity")};
    q[QStringLiteral("exclude")]       = QJsonArray{QStringLiteral("docs/fixtures/*")};
    q[QStringLiteral("max_doc_bytes")] = 4 * 1024 * 1024;
    const QJsonObject r = callDocLint(t.root, q);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);
    const QJsonArray checked = r.value(QStringLiteral("checked_docs")).toArray();
    EXPECT_TRUE(checked.contains(QStringLiteral("docs/a.md"))) << dumpJson(r);
    EXPECT_FALSE(checked.contains(QStringLiteral("docs/fixtures/bad/b.md"))) << dumpJson(r);
    EXPECT_TRUE(checked.contains(QStringLiteral("docs/big.md"))) << dumpJson(r);
    EXPECT_EQ(r.value(QStringLiteral("excluded")).toInt(-1), 1) << dumpJson(r);

    // Malformed arguments refuse rather than run unfiltered or uncapped.
    for (const auto &[key, value] : {std::pair{"exclude", QJsonValue(QStringLiteral("docs/*"))},
                                     std::pair{"max_doc_bytes", QJsonValue(0)}}) {
        QJsonObject bad;
        bad[QLatin1String(key)] = value;
        EXPECT_EQ(callDocLint(t.root, bad).value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << key;
    }
}

// ANTS-7833 — doc_symbols' inline unresolved list is usable on its own: each
// row names its document, unresolved_by_shape adds up to the unresolved count
// (bare names raise no finding, so counting findings left it short), an
// `external` list keeps outside-library names out, and an environment-variable
// name the code reads by its quoted name is referenced, not unresolved.
TEST(DocLintVerb, Ants7833UnresolvedListStandsAlone) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    t.write(QStringLiteral("app/settings.py"),
            "import os\nKEY = os.environ.get(\"CONTACT_DB_URL\")\n");
    t.write(QStringLiteral("docs/a.md"),
            "# A\n\n`GoneThing` `OtherGone` `Sdk::Widget` `CONTACT_DB_URL`\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n\n`gone_call()`\n");
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), QStringLiteral("-A")}));

    QJsonObject q;
    q[QStringLiteral("caller_cwd")] = t.root;
    q[QStringLiteral("external")]   = QJsonArray{QStringLiteral("Sdk::Widget")};
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdDocSymbols(q).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dumpJson(r);

    QMap<QString, QJsonObject> rows;
    for (const QJsonValue &v : r.value(QStringLiteral("symbols")).toArray())
        rows.insert(v.toObject().value(QStringLiteral("symbol")).toString(), v.toObject());
    EXPECT_EQ(rows.value(QStringLiteral("GoneThing")).value(QStringLiteral("doc")).toString(),
              QStringLiteral("docs/a.md")) << dumpJson(r);
    EXPECT_EQ(rows.value(QStringLiteral("gone_call()")).value(QStringLiteral("doc")).toString(),
              QStringLiteral("docs/b.md")) << dumpJson(r);
    EXPECT_FALSE(rows.contains(QStringLiteral("Sdk::Widget"))) << dumpJson(r);
    EXPECT_FALSE(rows.contains(QStringLiteral("CONTACT_DB_URL"))) << dumpJson(r);

    const QJsonObject counts = r.value(QStringLiteral("counts")).toObject();
    const QJsonObject shape = counts.value(QStringLiteral("unresolved_by_shape")).toObject();
    EXPECT_EQ(shape.value(QStringLiteral("bare")).toInt() + shape.value(QStringLiteral("call")).toInt()
                  + shape.value(QStringLiteral("qualified")).toInt(),
              counts.value(QStringLiteral("unresolved")).toInt()) << dumpJson(r);
    EXPECT_EQ(shape.value(QStringLiteral("bare")).toInt(), 2) << dumpJson(r);
}

// ANTS-7920 — `paths` checks several files and folders in one call.
TEST(DocLintVerb, Ants7920PathsTakesSeveral) {
    Tree t;
    t.write(QStringLiteral("README.md"), "# R\n");
    t.write(QStringLiteral("docs/a.md"), "# A\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n");
    t.write(QStringLiteral("docs/sub/c.md"), "# C\n");
    const auto ask = [&](const QJsonValue &paths) {
        return callDocLint(t.root, {{QStringLiteral("paths"), paths},
                                    {QStringLiteral("path"), QStringLiteral("docs/b.md")},
                                    {QStringLiteral("checks"),
                                     QJsonArray{QStringLiteral("doc_integrity")}}});
    };
    const QJsonObject r = ask(QJsonArray{QStringLiteral("docs/sub"), QStringLiteral("README.md"),
                                         QStringLiteral("docs/a.md"), QStringLiteral("docs/a.md")});
    EXPECT_EQ(r.value(QStringLiteral("checked_docs")).toArray(),
              (QJsonArray{QStringLiteral("README.md"), QStringLiteral("docs/a.md"),
                          QStringLiteral("docs/sub/c.md")})) << dumpJson(r);

    // A mistyped list must not read as a clean run over the default folder.
    for (const auto &[paths, code] :
         {std::pair{QJsonValue(QJsonArray{QStringLiteral("docs/gone.md")}), "not_found"},
          std::pair{QJsonValue(QJsonArray{QStringLiteral("../x.md")}), "bad_path"},
          std::pair{QJsonValue(QStringLiteral("docs/a.md")), "bad_args"},
          std::pair{QJsonValue(QJsonArray{}), "bad_args"}})
        EXPECT_EQ(ask(paths).value(QStringLiteral("code")).toString(), QLatin1String(code))
            << dumpJson(ask(paths));
}

TEST(DocLintVerb, Ants7920PathsNarrowsAStagedRun) {
    Tree t;
    ASSERT_FALSE(realGit().isEmpty()) << "git is not installed";
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("init"), QStringLiteral("-q")}));
    for (const char *rel : {"docs/a.md", "docs/b.md", "docs/sub/c.md"})
        t.write(QLatin1String(rel), "# T\n");
    ASSERT_TRUE(gitRun(t.root, {QStringLiteral("add"), QStringLiteral("-A")}));
    const QJsonObject r = callDocLint(
        t.root, {{QStringLiteral("staged"), true},
                 {QStringLiteral("paths"),
                  QJsonArray{QStringLiteral("docs/sub"), QStringLiteral("docs/a.md")}}});
    EXPECT_EQ(r.value(QStringLiteral("checked_docs")).toArray(),
              (QJsonArray{QStringLiteral("docs/a.md"), QStringLiteral("docs/sub/c.md")}))
        << dumpJson(r);
}

// ANTS-7867 — `kinds` narrows findings[] and leaves `counts` whole, so a caller
// after one kind still learns what else is there. A kind nothing matched is
// named: a mistyped one must not read as a clean run.
TEST(DocLintVerb, Ants7867KindsFilterKeepsTheCounts) {
    Tree t;
    QByteArray stanza;
    for (int i = 0; i < 40; ++i) stanza += "word" + QByteArray::number(i) + ' ';
    t.write(QStringLiteral("docs/a.md"),
            "# A\n\n[gone](nowhere.md)\n\n`src/gone.cpp:3`\n\n" + stanza + "\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n\n" + stanza + "\n");

    const QJsonObject whole = callDocLint(t.root, {});
    ASSERT_TRUE(whole.contains(QStringLiteral("pairs"))) << dumpJson(whole);
    const QJsonObject r = callDocLint(
        t.root, {{QStringLiteral("kinds"),
                  QJsonArray{QStringLiteral("broken_link"), QStringLiteral("brokn_link")}}});
    const QJsonArray found = r.value(QStringLiteral("findings")).toArray();
    ASSERT_EQ(found.size(), 1) << dumpJson(r);
    EXPECT_EQ(found.at(0).toObject().value(QStringLiteral("kind")).toString(),
              QStringLiteral("broken_link"));
    EXPECT_EQ(r.value(QStringLiteral("counts")), whole.value(QStringLiteral("counts")));
    EXPECT_FALSE(r.contains(QStringLiteral("pairs"))) << dumpJson(r);
    EXPECT_FALSE(r.contains(QStringLiteral("clusters"))) << dumpJson(r);
    EXPECT_EQ(r.value(QStringLiteral("kinds_unmatched")).toArray(),
              QJsonArray{QStringLiteral("brokn_link")}) << dumpJson(r);

    const QJsonObject bad =
        callDocLint(t.root, {{QStringLiteral("kinds"), QStringLiteral("broken_link")}});
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

// ANTS-7867 — doc_citations pages its reply; doc_lint does not page, so every
// citation is checked. The one cut left, a very long document, says where it is.
TEST(DocLintVerb, Ants7867EveryCitationIsChecked) {
    Tree t;
    t.write(QStringLiteral("src/a.cpp"), "int a;\n");   // so src/ is this project's
    QByteArray many = "# A\n\n";
    for (int i = 0; i < 1500; ++i)
        many += "Line `src/gone" + QByteArray::number(i) + ".cpp:3`.\n";
    t.write(QStringLiteral("docs/a.md"), many);
    t.write(QStringLiteral("docs/long.md"), "# L\n" + QByteArray(20100, '\n'));
    const QJsonObject r = callDocLint(
        t.root, {{QStringLiteral("checks"), QJsonArray{QStringLiteral("doc_citations")}},
                 {QStringLiteral("max_findings"), 1}});
    EXPECT_EQ(r.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("doc_citations")).toObject()
                  .value(QStringLiteral("missing_file")).toInt(), 1500) << dumpJson(r);
    const QJsonArray errs = r.value(QStringLiteral("check_errors")).toArray();
    ASSERT_EQ(errs.size(), 1) << dumpJson(r);
    const QJsonObject e = errs.at(0).toObject();
    EXPECT_EQ(e.value(QStringLiteral("file")).toString(), QStringLiteral("docs/long.md"));
    EXPECT_EQ(e.value(QStringLiteral("reason")).toString(), QStringLiteral("citations_truncated"));
    EXPECT_TRUE(e.value(QStringLiteral("detail")).toString().contains(QStringLiteral("20000")))
        << dumpJson(r);
}

// ANTS-7848 — a bare name that resolves nowhere raises no finding (ANTS-7158),
// so the reply lists it: once each, with the first place it was written.
TEST(DocLintVerb, Ants7848UnresolvedBareNamesAreListed) {
    Tree t;
    t.write(QStringLiteral("docs/a.md"), "# A\n\n`GoneThing` and `GoneCall()`.\n");
    t.write(QStringLiteral("docs/b.md"), "# B\n\n`GoneThing` and `OtherGone`.\n");
    const QJsonObject r = callDocLint(
        t.root, {{QStringLiteral("checks"), QJsonArray{QStringLiteral("doc_symbols")}}});
    const QJsonObject s = r.value(QStringLiteral("check_stats")).toObject()
                              .value(QStringLiteral("doc_symbols")).toObject();
    EXPECT_EQ(s.value(QStringLiteral("unresolved_bare")).toArray(),
              (QJsonArray{QJsonObject{{QStringLiteral("symbol"), QStringLiteral("GoneThing")},
                                      {QStringLiteral("doc"), QStringLiteral("docs/a.md")},
                                      {QStringLiteral("doc_line"), 3}},
                          QJsonObject{{QStringLiteral("symbol"), QStringLiteral("OtherGone")},
                                      {QStringLiteral("doc"), QStringLiteral("docs/b.md")},
                                      {QStringLiteral("doc_line"), 3}}}))
        << dumpJson(r);
    EXPECT_EQ(s.value(QStringLiteral("unresolved_bare_total")).toInt(-1), 2) << dumpJson(r);
}

// ANTS-7875 — a project whose version doc_facts cannot find is told which file
// to add, and one it can is not.
TEST(DocLintVerb, Ants7875VersionUnavailableNamesTheFix) {
    Tree t;
    t.write(QStringLiteral("docs/a.md"), "# A\n");
    const auto facts = [&] {
        return callDocLint(t.root, {{QStringLiteral("checks"),
                                     QJsonArray{QStringLiteral("doc_facts")}}})
            .value(QStringLiteral("check_stats")).toObject()
            .value(QStringLiteral("doc_facts")).toObject();
    };
    const QString hint = facts().value(QStringLiteral("version_hint")).toString();
    for (const char *word : {".claude/bump.json", "version_source", "version_pattern"})
        EXPECT_TRUE(hint.contains(QLatin1String(word))) << word << ": " << hint.toStdString();

    t.write(QStringLiteral("CMakeLists.txt"), "project(X VERSION 1.2.3)\n");
    EXPECT_FALSE(facts().contains(QStringLiteral("version_hint")));
}

// ANTS-7921 — the per-document mark for a spec older than the format exists;
// a run that finds many such specs names it.
TEST(DocLintVerb, Ants7921ManyOldSpecsNameTheMark) {
    Tree t;
    t.write(QStringLiteral("docs/standards/spec-format.md"),
            "# F\n\n<!-- required-sections -->\n```\n## 1. Problem\n## 2. Surface\n```\n");
    const auto hint = [&] {
        const QJsonObject r = callDocLint(
            t.root, {{QStringLiteral("checks"), QJsonArray{QStringLiteral("spec_lint")}}});
        const int found = r.value(QStringLiteral("counts")).toObject()
                              .value(QStringLiteral("spec_lint")).toObject()
                              .value(QStringLiteral("missing_section")).toInt();
        EXPECT_GT(found, 0) << dumpJson(r);
        return r.value(QStringLiteral("missing_section_hint")).toString();
    };
    const auto writeOld = [&](int n) {
        t.write(QStringLiteral("docs/specs/OLD-%1.md").arg(n), "# OLD — a spec\n\nProse.\n");
    };
    writeOld(1);
    EXPECT_TRUE(hint().isEmpty());
    for (int n = 2; n <= 5; ++n) writeOld(n);
    EXPECT_TRUE(hint().contains(QStringLiteral("spec-lint: no-required-sections")));
}
