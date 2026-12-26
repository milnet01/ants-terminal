// Feature-conformance test for tests/features/audit_run_allowlist/spec.md.
//
// ANTS-3615 — the headless `audit_run` engine now applies
// `.audit_allowlist.json` (previously GUI-only) and honours the
// `suppressions` request field (previously a silent no-op).

#include "auditengine.h"
#include "auditrunner.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

namespace {

// One cppcheck-shaped finding line; the line-based parser keys its check id
// on the tool name, so an allowlist entry with "rule":"cppcheck" targets it.
const char *kRaw =
    "src/foo.cpp:42:7: warning: bogus thing here [uselessAssignment]\n";

bool writeAllowlist(const QString &path, const QString &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(body.toUtf8());
    f.close();
    return true;
}

QString entryJson(const QString &rule, const QString &glob,
                  const QString &lineRegex) {
    return QStringLiteral(
        "{\"version\":1,\"allowlist\":[{\"rule\":\"%1\","
        "\"path_glob\":\"%2\",\"line_regex\":\"%3\","
        "\"reason\":\"fixture\"}]}").arg(rule, glob, lineRegex);
}

}  // namespace

// INV-1 — a matching entry drops the finding from afterFilterCount while
// rawCount keeps the tool's true raw total.
TEST(AuditRunAllowlist, Inv1MatchingEntrySuppresses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("cppcheck", "src/**", "bogus thing")));

    const AuditRunner::internal::ParsedCounts before =
        AuditRunner::internal::parseWithSuppression("cppcheck", kRaw, 10, {});
    ASSERT_EQ(before.rawCount, 1) << "fixture must parse as one finding";
    EXPECT_EQ(before.afterFilterCount, 1) << "no allowlist → not suppressed";

    const AuditRunner::internal::ParsedCounts after =
        AuditRunner::internal::parseWithSuppression(
            "cppcheck", kRaw, 10, {}, path);
    EXPECT_EQ(after.rawCount, 1) << "INV-1: rawCount keeps the raw total";
    EXPECT_EQ(after.afterFilterCount, 0) << "INV-1: allowlisted finding drops";
    EXPECT_EQ(after.sampleCount, 0) << "INV-1: suppressed → not sampled";
    EXPECT_EQ(after.findingsCount, 0) << "INV-1: suppressed → not in SARIF set";
}

// INV-2 — rule identity is exact; a non-matching rule never suppresses even
// when path and message patterns both match.
TEST(AuditRunAllowlist, Inv2RuleIdentityIsExact) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("clazy", "src/**", "bogus thing")));

    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            "cppcheck", kRaw, 10, {}, path);
    EXPECT_EQ(c.afterFilterCount, 1)
        << "INV-2: an entry for a different rule must not suppress";
}

// INV-2b — a non-matching path_glob does not suppress either.
TEST(AuditRunAllowlist, Inv2bPathGlobMustMatch) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("cppcheck", "tests/**", "bogus thing")));

    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            "cppcheck", kRaw, 10, {}, path);
    EXPECT_EQ(c.afterFilterCount, 1)
        << "INV-2: src/foo.cpp is not under tests/**";
}

// INV-3 — a catastrophic line_regex is dropped by the loader, so it can
// neither suppress nor pin the parser; the file stays usable.
TEST(AuditRunAllowlist, Inv3CatastrophicRegexDropped) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    // (a+)+ — quantifier inside a quantified group, the canonical
    // catastrophic-backtracking shape isCatastrophicRegex rejects.
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("cppcheck", "src/**", "(a+)+")));

    EXPECT_TRUE(AuditEngine::loadAllowlist(path).isEmpty())
        << "INV-3: shape-DoS entry rejected at load";

    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            "cppcheck", kRaw, 10, {}, path);
    EXPECT_EQ(c.afterFilterCount, 1)
        << "INV-3: a rejected entry suppresses nothing";
}

// INV-3 — a hostile or uncompilable entry is skipped and the rest still load.
TEST(AuditRunAllowlist, Inv3BadEntriesLeaveTheRest) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(path, QStringLiteral(
        "{\"version\":1,\"allowlist\":["
        "{\"rule\":\"cppcheck\",\"path_glob\":\"src/**\",\"line_regex\":\"(a+)+\"},"
        "{\"rule\":\"cppcheck\",\"path_glob\":\"src/**\",\"line_regex\":\"(unclosed\"},"
        "{\"rule\":\"cppcheck\",\"path_glob\":\"src/**\",\"line_regex\":\"kept\"}]}")));
    const auto al = AuditEngine::loadAllowlist(path);
    ASSERT_EQ(al.size(), 1) << "one bad entry dropped the file, or a bad one loaded";
    EXPECT_TRUE(AuditEngine::allowlisted(al, "cppcheck", "src/a.cpp", "kept"));
}

// INV-3b — missing and malformed files yield an empty allowlist, not an error.
TEST(AuditRunAllowlist, Inv3bMissingAndMalformedAreEmpty) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    EXPECT_TRUE(AuditEngine::loadAllowlist(
        dir.path() + "/.audit_allowlist.json").isEmpty())
        << "INV-3: missing file → empty";

    const QString bad = dir.path() + "/bad.json";
    ASSERT_TRUE(writeAllowlist(bad, QStringLiteral("{not json")));
    EXPECT_TRUE(AuditEngine::loadAllowlist(bad).isEmpty())
        << "INV-3: malformed file → empty";
}

// INV-10 — a headless run obeys .ants/project.json: a rule kept quiet counts as
// suppressed, and a finding in a path the project skips is reported as skipped.
TEST(AuditRunAllowlist, Inv10TheProjectsAuditSettingsApply) {
    QTemporaryDir dir;
    QTemporaryDir bin;
    ASSERT_TRUE(dir.isValid() && bin.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkpath(QStringLiteral(".ants")));
    ASSERT_TRUE(writeAllowlist(dir.path() + "/.ants/project.json", QStringLiteral(
        R"({"audit_skip":[{"path":"ext/","by":"owner","at":"2026-12-26"}],)"
        R"("audit_quiet_rules":[)"
        R"({"checker":"cppcheck","rule":"unreadVariable","by":"owner","at":"2026-12-26"},)"
        R"({"checker":"ruff","rule":"UP031","by":"owner","at":"2026-12-26"}]})")));
    const auto fake = [&bin](const char *tool, const char *script) {
        const QString path = bin.filePath(QLatin1String(tool));
        return writeAllowlist(path, QStringLiteral("#!/bin/sh\n") + QLatin1String(script))
            && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                           | QFileDevice::ExeOwner);
    };
    ASSERT_TRUE(fake("cppcheck",
        "echo 'src/a.cpp:1:1: style: unused [unreadVariable]' >&2\n"
        "echo 'src/a.cpp:2:1: error: null [nullPointer]' >&2\n"
        "echo 'ext/b.cpp:3:1: error: null [nullPointer]' >&2\n"
        // A folder only the audit's own skip list names.
        "echo 'src/target/c.cpp:4:1: error: null [nullPointer]' >&2\n"));
    ASSERT_TRUE(fake("ruff",
        "echo '[{\"filename\":\"a.py\",\"code\":\"UP031\",\"message\":\"old format\"},"
        "{\"filename\":\"a.py\",\"code\":\"F401\",\"message\":\"unused\"}]'\n"));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ":" + qgetenv("PATH"));

    const auto counts = [&dir](const QString &mode) {
        AuditRunner::RunRequest req;
        req.projectRoot      = dir.path();
        req.tools            = {QStringLiteral("cppcheck"), QStringLiteral("ruff")};
        req.suppressionsMode = mode;
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        const auto c = r.byTool.value(QStringLiteral("cppcheck"));
        const auto p = r.byTool.value(QStringLiteral("ruff"));
        const int skipped =
            AuditRunner::doneEnvelope(r).value("project_skipped_count").toInt();
        return QStringLiteral("%1/%2 %3/%4 skipped %5 %6").arg(c.afterFilterCount)
            .arg(c.rawCount).arg(p.afterFilterCount).arg(p.rawCount).arg(skipped)
            .arg(r.error).trimmed().toStdString();
    };
    EXPECT_EQ(counts(QStringLiteral("auto")), "2/3 1/2 skipped 1");
    EXPECT_EQ(counts(QStringLiteral("none")), "3/3 2/2 skipped 1")
        << "\"none\" kept a rule quiet, or counted a skipped path";
}

// INV-4 — an unrecognised `suppressions` value refuses bad_args rather than
// being silently ignored. Refusal lands before any tool is resolved.
TEST(AuditRunAllowlist, Inv4UnknownSuppressionsModeRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    AuditRunner::RunRequest req;
    req.projectRoot      = dir.path();
    req.suppressionsMode = QStringLiteral("sometimes");

    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("bad_args"))
        << "INV-4: unrecognised suppressions must refuse, not no-op";
}

// INV-4 — each mode's effect, through a run with a fake cppcheck: "none"
// keeps the finding the project's allowlist names, "path:" drops it using the
// file it names.
TEST(AuditRunAllowlist, Inv4ModesChooseTheAllowlist) {
    QTemporaryDir dir;
    QTemporaryDir bin;
    ASSERT_TRUE(dir.isValid() && bin.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkpath(QStringLiteral("src")));
    ASSERT_TRUE(writeAllowlist(dir.path() + "/src/foo.cpp", "int x;\n"));
    ASSERT_TRUE(writeAllowlist(dir.path() + "/.audit_allowlist.json",
                               entryJson("cppcheck", "src/**", "bogus thing")));
    ASSERT_TRUE(writeAllowlist(dir.path() + "/named.json",
                               entryJson("cppcheck", "src/**", "bogus thing")));
    const QString fake = bin.path() + "/cppcheck";
    ASSERT_TRUE(writeAllowlist(fake, QStringLiteral(
        "#!/bin/sh\necho 'src/foo.cpp:42:7: warning: bogus thing here "
        "[uselessAssignment]' >&2\n")));
    ASSERT_TRUE(QFile::setPermissions(fake, QFileDevice::ReadOwner
                | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ":" + qgetenv("PATH"));

    const auto kept = [&](const QString &mode) {
        AuditRunner::RunRequest req;
        req.projectRoot      = dir.path();
        req.tools            = {QStringLiteral("cppcheck")};
        req.suppressionsMode = mode;
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        const auto tool = r.byTool.value(QStringLiteral("cppcheck"));
        EXPECT_EQ(tool.rawCount, 1) << mode.toStdString() << ": " << r.error.toStdString();
        return tool.afterFilterCount;
    };
    EXPECT_EQ(kept(QStringLiteral("none")), 1) << "\"none\" applied the allowlist";
    // Only named.json can suppress once the default file is gone.
    ASSERT_TRUE(QFile::remove(dir.path() + "/.audit_allowlist.json"));
    EXPECT_EQ(kept(QStringLiteral("path:named.json")), 0)
        << "\"path:\" did not read the named file";
}

// INV-4b — the three recognised forms are accepted by the validator (they do
// not refuse with bad_args / bad_path on a well-formed request).
TEST(AuditRunAllowlist, Inv4bRecognisedModesAccepted) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("cppcheck", "src/**", "bogus thing")));

    QTemporaryDir noTools;
    ASSERT_TRUE(noTools.isValid());
    ants_test::XdgGuard env;
    env.setEnv("PATH", noTools.path().toLocal8Bit());

    for (const QString &mode : {QStringLiteral(""), QStringLiteral("auto"),
                                QStringLiteral("none"),
                                QStringLiteral("path:.audit_allowlist.json")}) {
        AuditRunner::RunRequest req;
        req.projectRoot      = dir.path();
        req.suppressionsMode = mode;
        // Name a tool that cannot resolve, so the run stops at tool
        // resolution — well past the suppressions gate — without spawning.
        req.tools            = {QStringLiteral("cppcheck")};
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        EXPECT_NE(r.code, QStringLiteral("bad_args"))
            << "INV-4: \"" << mode.toStdString() << "\" must be accepted";
        EXPECT_NE(r.code, QStringLiteral("bad_path"))
            << "INV-5: \"" << mode.toStdString() << "\" is inside the root";
    }
}

// INV-5 — a `path:` target outside the project root refuses bad_path.
TEST(AuditRunAllowlist, Inv5PathEscapeRefused) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    AuditRunner::RunRequest req;
    req.projectRoot      = dir.path();
    req.suppressionsMode = QStringLiteral("path:/etc/passwd");

    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("bad_path"))
        << "INV-5: a suppressions path outside the root must refuse";

    // ...and so does a traversal that starts relative.
    req.suppressionsMode = QStringLiteral("path:../../etc/passwd");
    const AuditRunner::RunResult r2 = AuditRunner::runAudit(req);
    EXPECT_FALSE(r2.ok);
    EXPECT_EQ(r2.code, QStringLiteral("bad_path"))
        << "INV-5: relative traversal must refuse too";
}

// INV-6 — one implementation: the engine's glob compiler is what the dialog's
// allowlist globs go through, and the matcher is a pure free function.
TEST(AuditRunAllowlist, Inv6SharedEngineImplementation) {
    const QRegularExpression rx = AuditEngine::globToRegex("src/**");
    EXPECT_TRUE(rx.match("src/foo.cpp").hasMatch());
    EXPECT_TRUE(rx.match("src/a/b/foo.cpp").hasMatch()) << "** spans slashes";
    EXPECT_FALSE(rx.match("tests/foo.cpp").hasMatch());

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + "/.audit_allowlist.json";
    ASSERT_TRUE(writeAllowlist(
        path, entryJson("cppcheck", "src/**", "bogus thing")));
    const QList<AuditEngine::AllowlistEntry> al =
        AuditEngine::loadAllowlist(path);
    ASSERT_EQ(al.size(), 1);
    EXPECT_TRUE(AuditEngine::allowlisted(
        al, "cppcheck", "src/foo.cpp", "warning: bogus thing here"));
    EXPECT_FALSE(AuditEngine::allowlisted(
        al, "cppcheck", "src/foo.cpp", "warning: some other message"));
    EXPECT_FALSE(AuditEngine::allowlisted({}, "cppcheck", "src/foo.cpp",
                                          "warning: bogus thing here"))
        << "empty allowlist never matches";
}

// INV-6 — the dialog keeps no copy of its own: its type is an alias and its
// three functions call the engine's.
TEST(AuditRunAllowlist, Inv6DialogDelegates) {
    const std::string here = __FILE__;
    const std::string src = here.substr(0, here.rfind('/')) + "/../../../src/";
    const std::string header =
        ants_test::stripComments(ants_test::slurpFile(src + "auditdialog.h"));
    const std::string cpp =
        ants_test::stripComments(ants_test::slurpFile(src + "auditdialog.cpp"));
    EXPECT_NE(header.find("using AllowlistEntry = AuditEngine::AllowlistEntry;"),
              std::string::npos);
    for (const auto &[signature, call] :
         {std::pair{"void AuditDialog::loadAllowlist()", "AuditEngine::loadAllowlist("},
          std::pair{"bool AuditDialog::allowlisted(", "AuditEngine::allowlisted("},
          std::pair{"QRegularExpression AuditDialog::globToRegex(",
                    "AuditEngine::globToRegex("}}) {
        EXPECT_NE(ants_test::slurpFunctionBody(cpp, signature).find(call),
                  std::string::npos)
            << signature << " does not delegate";
    }
}

// INV-7 (ANTS-3626) — `formats` is validated, the same silent-no-op class
// INV-4 closed for `suppressions`. An unrecognised value used to be
// simultaneously non-empty (suppressing the ["sarif"] default) and matched
// by neither the sarif nor the html branch, so the run wrote no artifact,
// omitted sarif_path/cache_path, and still returned ok:true — discarding a
// potentially 15-minute sweep on a typo.
TEST(AuditRunAllowlist, Inv7UnknownFormatRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    AuditRunner::RunRequest req;
    req.projectRoot = dir.path();
    req.formats     = {QStringLiteral("json")};

    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("bad_args"))
        << "INV-7: an unrecognised format must refuse, not silently "
           "produce no artifact";

    // A mixed list refuses on the bad member — a valid sibling does not
    // launder it through.
    req.formats = {QStringLiteral("sarif"), QStringLiteral("pdf")};
    const AuditRunner::RunResult r2 = AuditRunner::runAudit(req);
    EXPECT_FALSE(r2.ok);
    EXPECT_EQ(r2.code, QStringLiteral("bad_args"));
}

// INV-7b — the accepted set, and an EMPTY array, are not refused. Empty is
// valid and keeps the ["sarif"] default; pinning it here stops a future
// tightening from turning the default path into a refusal.
TEST(AuditRunAllowlist, Inv7bAcceptedFormatsNotRefused) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QList<QStringList> ok = {
        {},
        {QStringLiteral("sarif")},
        {QStringLiteral("html")},
        {QStringLiteral("sarif"), QStringLiteral("html")},
    };
    QTemporaryDir noTools;
    ASSERT_TRUE(noTools.isValid());
    ants_test::XdgGuard env;
    env.setEnv("PATH", noTools.path().toLocal8Bit());
    for (const QStringList &f : ok) {
        AuditRunner::RunRequest req;
        req.projectRoot = dir.path();
        req.formats     = f;
        // Name a tool that cannot resolve, so the run stops well past the
        // formats gate without spawning anything.
        req.tools       = {QStringLiteral("cppcheck")};
        const AuditRunner::RunResult r = AuditRunner::runAudit(req);
        EXPECT_NE(r.code, QStringLiteral("bad_args"))
            << "INV-7b: formats [" << f.join(QLatin1Char(',')).toStdString()
            << "] must be accepted";
    }
}

namespace {
// N synthetic findings shaped enough for sarifResultFromFinding.
QJsonArray syntheticFindings(int n, const QString &tool) {
    QJsonArray a;
    for (int i = 0; i < n; ++i) {
        QJsonObject o;
        o[QStringLiteral("file")]     = QStringLiteral("src/f%1.cpp").arg(i);
        o[QStringLiteral("line")]     = i + 1;
        o[QStringLiteral("severity")] = QStringLiteral("warning");
        o[QStringLiteral("message")]  = tool + QStringLiteral(" finding");
        o[QStringLiteral("check_id")] = tool;
        a.append(o);
    }
    return a;
}
}  // namespace

// INV-8 (ANTS-3629) — the DOCUMENT-wide SARIF ceiling reports its shed.
//
// writeSarif bounds the whole document at kSarifFindingsMax (10 000)
// across every tool, but only the PER-TOOL caps used to set
// findings_truncated. So N tools each comfortably under the per-tool cap
// could sum past the document ceiling: results were dropped from the
// artifact while the envelope still said findings_truncated:false. That
// is silent loss in the file a reviewer treats as the complete finding
// set — the shape below (4 tools x 3 000 = 12 000) is deliberately one
// where no per-tool cap fires, because that is the case that escaped.
TEST(AuditRunAllowlist, Inv8SarifDocumentCapReportsTruncation) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    QHash<QString, AuditRunner::ToolResult>  byTool;
    QHash<QString, QJsonArray>               findingsByTool;
    const QStringList tools = {QStringLiteral("cppcheck"),
                               QStringLiteral("ruff"),
                               QStringLiteral("bandit"),
                               QStringLiteral("semgrep")};
    for (const QString &t : tools) {
        AuditRunner::ToolResult tr;
        tr.tool   = t;
        tr.status = QStringLiteral("ok");
        byTool.insert(t, tr);
        findingsByTool.insert(t, syntheticFindings(3000, t));
    }

    bool docTruncated = false;
    const QString out = dir.path() + QStringLiteral("/o.sarif");
    ASSERT_TRUE(AuditRunner::internal::writeSarifForTest(
        out, byTool, findingsByTool, &docTruncated));
    EXPECT_TRUE(docTruncated)
        << "INV-8: 12 000 findings across 4 tools exceed the 10 000 "
           "document ceiling — the shed must be reported";
}

// INV-8b — under the ceiling, nothing is reported as truncated. Guards
// against the flag becoming always-true, which would be just as useless.
TEST(AuditRunAllowlist, Inv8bUnderDocumentCapNotTruncated) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    QHash<QString, AuditRunner::ToolResult>  byTool;
    QHash<QString, QJsonArray>               findingsByTool;
    for (const QString &t : {QStringLiteral("cppcheck"),
                             QStringLiteral("ruff")}) {
        AuditRunner::ToolResult tr;
        tr.tool   = t;
        tr.status = QStringLiteral("ok");
        byTool.insert(t, tr);
        findingsByTool.insert(t, syntheticFindings(100, t));
    }

    bool docTruncated = false;
    const QString out = dir.path() + QStringLiteral("/o.sarif");
    ASSERT_TRUE(AuditRunner::internal::writeSarifForTest(
        out, byTool, findingsByTool, &docTruncated));
    EXPECT_FALSE(docTruncated) << "INV-8b: 200 findings must not truncate";
}

// RC-40 (audit 2026-09-26) — a finding with no line emits no region, never
// startLine 0, which SARIF's schema forbids (minimum 1).
TEST(AuditRunAllowlist, LinelessFindingEmitsNoZeroStartLine) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QHash<QString, AuditRunner::ToolResult>  byTool;
    QHash<QString, QJsonArray>               findingsByTool;
    AuditRunner::ToolResult tr;
    tr.tool   = QStringLiteral("gitleaks");
    tr.status = QStringLiteral("ok");
    byTool.insert(tr.tool, tr);
    QJsonArray one = syntheticFindings(1, tr.tool);
    QJsonObject o = one.at(0).toObject();
    o.remove(QStringLiteral("line"));
    one[0] = o;
    findingsByTool.insert(tr.tool, one);

    bool docTruncated = false;
    const QString out = dir.path() + QStringLiteral("/o.sarif");
    ASSERT_TRUE(AuditRunner::internal::writeSarifForTest(
        out, byTool, findingsByTool, &docTruncated));
    QFile f(out);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QByteArray bytes = f.readAll();
    EXPECT_FALSE(bytes.contains("\"startLine\":0") || bytes.contains("\"startLine\": 0"))
        << "a line-less finding was written with startLine 0";
    EXPECT_TRUE(bytes.contains("src/f0.cpp")) << "the finding itself was dropped";
}

// INV-9 — ANTS-7154: on a whole-tree run a finding in a folder git ignores is
// out of scope, as the audit dialog treats it (ANTS-6894). It drops before it
// is counted, so rawCount does not see it either. Covers the line-based and
// JSON parsers, and a root-relative, a "./" and an absolute path.
TEST(AuditRunAllowlist, Inv9FindingInAGitIgnoredFolderIsOutOfScope) {
    using AuditRunner::internal::parseWithSuppression;
    const QString root = QStringLiteral("/proj");
    const QStringList ignored{QStringLiteral(".ci-tools/")};

    const QString lines = QStringLiteral(
        "src/foo.cpp:1:1: warning: kept [a]\n"
        ".ci-tools/x.cpp:2:1: warning: ignored relative [b]\n"
        "./.ci-tools/y.cpp:3:1: warning: ignored dot [c]\n"
        "/proj/.ci-tools/z.cpp:4:1: warning: ignored absolute [d]\n");
    const auto all = parseWithSuppression("cppcheck", lines, 10, {});
    ASSERT_EQ(all.rawCount, 4) << "fixture must parse as four findings";
    const auto lineRun =
        parseWithSuppression("cppcheck", lines, 10, {}, {}, ignored, root);
    EXPECT_EQ(lineRun.rawCount, 1) << "INV-9: ignored-folder lines not counted";
    EXPECT_EQ(lineRun.afterFilterCount, 1);
    EXPECT_EQ(lineRun.sampleCount, 1);

    const QString json = QStringLiteral(
        "{\"results\":["
        "{\"path\":\"src/a.py\",\"check_id\":\"r\",\"message\":\"kept\"},"
        "{\"path\":\"/proj/.ci-tools/b.py\",\"check_id\":\"r\",\"message\":\"gone\"}]}");
    const auto jsonRun =
        parseWithSuppression("semgrep", json, 10, {}, {}, ignored, root);
    EXPECT_EQ(jsonRun.rawCount, 1) << "INV-9: ignored-folder entries not counted";
    EXPECT_EQ(jsonRun.findingsCount, 1);
}
