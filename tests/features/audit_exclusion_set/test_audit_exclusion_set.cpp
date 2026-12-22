// Feature-conformance test for tests/features/audit_exclusion_set/spec.md.
//
// ANTS-1709 — centralised audit directory-exclusion set + the openUrl
// `fromLocalFile` idiom. Behavioural checks on the AuditEngine formatters
// plus source-grep drift guards on the two consumers (auditdialog.cpp,
// featurecoverage.cpp).

#include "auditengine.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif
#ifndef SRC_FEATURECOVERAGE_CPP_PATH
#error "SRC_FEATURECOVERAGE_CPP_PATH compile definition required"
#endif

namespace {


bool has(const QString &hay, const char *needle) {
    return hay.contains(QLatin1String(needle));
}

}  // namespace

// INV-1
TEST(AuditExclusionSet, CanonicalNamesPresentBuildExcluded) {
    const QStringList &names = AuditEngine::excludedDirNames();
    for (const char *d : {"node_modules", "vendor", ".audit_cache",
                          "__pycache__", "Testing", ".git", ".venv"}) {
        EXPECT_TRUE(names.contains(QLatin1String(d)))
            << "excludedDirNames() missing " << d;
    }
    // `build` is the globbed family; the per-tool formatters add it.
    EXPECT_FALSE(names.contains(QStringLiteral("build")))
        << "build must be handled as a glob by the formatters, not listed";
}

// INV-2
TEST(AuditExclusionSet, FindExprCoversBuildGlobAndNestedPycache) {
    const QString e = AuditEngine::findExcludeExpr();
    // ANTS-7155 — the build family at any depth too, as grep's --exclude-dir.
    EXPECT_TRUE(has(e, "-not -path '*/build/*'"));
    EXPECT_TRUE(has(e, "-not -path '*/build-*/*'"));      // build-fast / -workstation
    EXPECT_TRUE(has(e, "-not -path '*/__pycache__/*'"));  // any depth
    // ANTS-6895 — any depth, as grep's --exclude-dir (was './node_modules/*').
    EXPECT_TRUE(has(e, "-not -path '*/node_modules/*'"));
}

// INV-2a — ANTS-6895: run the expression through find(1). A nested
// node_modules/ is skipped like a top-level one; a source file is kept.
TEST(AuditExclusionSet, Ants6895FindSkipsNestedExcludedDir) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QDir root(tmp.path());
    for (const char *rel : {"node_modules/a.js", "tools/bridge/node_modules/b.js",
                            "src/keep.js", "build/c.js", "tools/x/build/d.js",
                            "lib/build-fast/e.js"}) {
        const QString path = root.filePath(QLatin1String(rel));
        ASSERT_TRUE(QDir().mkpath(QFileInfo(path).path()));
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    }
    QProcess p;
    p.setWorkingDirectory(tmp.path());
    p.start(QStringLiteral("sh"), {QStringLiteral("-c"),
            QStringLiteral("find . -type f") + AuditEngine::findExcludeExpr()});
    ASSERT_TRUE(p.waitForFinished(10000));
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    EXPECT_TRUE(out.contains(QStringLiteral("./src/keep.js"))) << out.toStdString();
    EXPECT_FALSE(out.contains(QStringLiteral("node_modules/a.js"))) << out.toStdString();
    EXPECT_FALSE(out.contains(QStringLiteral("tools/bridge/node_modules/b.js")))
        << "a nested node_modules/ was scanned: " << out.toStdString();
    // ANTS-7155 — the build family is skipped at any depth as well.
    for (const char *rel : {"./build/c.js", "tools/x/build/d.js", "lib/build-fast/e.js"})
        EXPECT_FALSE(out.contains(QLatin1String(rel)))
            << rel << " was scanned: " << out.toStdString();
}

// INV-3
TEST(AuditExclusionSet, GrepExprCoversBuildGlob) {
    const QString e = AuditEngine::grepExcludeExpr();
    EXPECT_TRUE(has(e, "--exclude-dir=build"));
    EXPECT_TRUE(has(e, "--exclude-dir='build-*'"));
    EXPECT_TRUE(has(e, "--exclude-dir=node_modules"));
}

// INV-4 — locks the ANTS-1707-class regression (static list misses presets).
TEST(AuditExclusionSet, TrivyCsvIsGlobBased) {
    const QString csv = AuditEngine::trivySkipDirsCsv();
    EXPECT_TRUE(has(csv, "build-*"))
        << "trivy --skip-dirs must use the build-* glob, not a static list "
           "that silently misses build-fast / build-workstation";
    EXPECT_TRUE(has(csv, "node_modules"));
    EXPECT_TRUE(has(csv, "vendor"));
    EXPECT_FALSE(has(csv, "build-test,build-release,build-asan"))
        << "the drift-prone static enumeration must be gone";
}

// INV-5
TEST(AuditExclusionSet, CppcheckExprExpandsAtRuntime) {
    const QString e = AuditEngine::cppcheckIgnoreShellExpr();
    EXPECT_TRUE(has(e, "for d in build build-*"));
    EXPECT_TRUE(has(e, "printf -- '-i %s '"));
}

// INV-6 — auditdialog.cpp routes through the engine; no inline copies survive.
TEST(AuditExclusionSet, DialogRoutesThroughEngine) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty()) << "could not read auditdialog.cpp";
    EXPECT_NE(src.find("AuditEngine::trivySkipDirsCsv()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::cppcheckIgnoreShellExpr()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::findExcludeExpr()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::grepExcludeExpr()"), std::string::npos);
    EXPECT_EQ(src.find("--skip-dirs build,build-test"), std::string::npos)
        << "trivy must not hardcode a static skip-dirs list again";
    EXPECT_EQ(src.find("for d in build build-* node_modules .audit_cache"),
              std::string::npos)
        << "cppcheck must not inline its own build-glob loop again";
}

// INV-7
TEST(AuditExclusionSet, FeatureCoverageDerivesFromEngine) {
    const std::string src = ants_test::slurpFile(SRC_FEATURECOVERAGE_CPP_PATH);
    ASSERT_FALSE(src.empty()) << "could not read featurecoverage.cpp";
    EXPECT_NE(src.find("AuditEngine::excludedDirNames()"), std::string::npos)
        << "featurecoverage must derive its skip set from the engine";
}

// INV-8 — openUrl rule recognises the fromLocalFile idiom.
TEST(AuditExclusionSet, OpenUrlRuleModelsFromLocalFile) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty());
    const size_t rule = src.find("qt_openurl_unchecked");
    ASSERT_NE(rule, std::string::npos);
    EXPECT_NE(src.find("fromLocalFile", rule), std::string::npos)
        << "openUrl rule must treat QUrl::fromLocalFile as a validated source";
}

// INV-9 — applyFilter drops a fromLocalFile-bearing openUrl line.
TEST(AuditExclusionSet, ApplyFilterDropsFromLocalFileLine) {
    OutputFilter f;
    f.dropIfContains = {QStringLiteral("fromLocalFile")};
    f.maxLines = 20;
    const QString raw = QStringLiteral(
        "src/foo.cpp:42: QDesktopServices::openUrl(QUrl::fromLocalFile(p));\n");
    const AuditEngine::FilterResult r =
        AuditEngine::applyFilter(raw, f, QStringLiteral("."));
    EXPECT_EQ(r.count, 0)
        << "fromLocalFile line should be dropped; body was: "
        << r.body.toStdString();
}

// INV-10 — ANTS-1707 regression lock: header_guards probes #pragma once
// whole-file BEFORE the head-limited #ifndef probe.
TEST(AuditExclusionSet, HeaderGuardsMatchesPragmaOnceWholeFile) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty());
    const size_t rule = src.find("header_guards");
    ASSERT_NE(rule, std::string::npos);
    const size_t pragma = src.find("#pragma[[:space:]]+once", rule);
    const size_t headLimited = src.find("head -50", rule);
    ASSERT_NE(pragma, std::string::npos)
        << "header_guards must grep for #pragma once";
    ASSERT_NE(headLimited, std::string::npos);
    EXPECT_LT(pragma, headLimited)
        << "the #pragma once probe must run whole-file, before the "
           "head-limited #ifndef probe (else a guard behind a long "
           "doc comment reads as 'unguarded' — the ANTS-1707 FP)";
}

// INV-11 — ANTS-1710: insecure_http rule models license/spec URLs as docs.
TEST(AuditExclusionSet, InsecureHttpDropsLicenseUrls) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty());
    const size_t rule = src.find("insecure_http");
    ASSERT_NE(rule, std::string::npos);
    EXPECT_NE(src.find("apache.org/licenses", rule), std::string::npos)
        << "insecure_http must drop Apache license-header URLs";
    EXPECT_NE(src.find("gnu.org/licenses", rule), std::string::npos)
        << "insecure_http must drop GNU license-header URLs";
}

// INV-12 — applyFilter drops a license-header http:// line.
TEST(AuditExclusionSet, ApplyFilterDropsLicenseUrlLine) {
    OutputFilter f;
    f.dropIfContains = {QStringLiteral("apache.org/licenses")};
    f.maxLines = 30;
    const QString raw = QStringLiteral(
        "src/foo.cpp:3: // http://www.apache.org/licenses/LICENSE-2.0\n");
    const AuditEngine::FilterResult r =
        AuditEngine::applyFilter(raw, f, QStringLiteral("."));
    EXPECT_EQ(r.count, 0)
        << "license-header URL line should be dropped; body was: "
        << r.body.toStdString();
}

// INV-13 — ANTS-1710: secrets_scan models the env-read idiom as safe.
TEST(AuditExclusionSet, SecretsScanDropsEnvReadIdiom) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty());
    const size_t rule = src.find("secrets_scan");
    ASSERT_NE(rule, std::string::npos);
    EXPECT_NE(src.find("qEnvironmentVariable", rule), std::string::npos)
        << "secrets_scan must treat qEnvironmentVariable reads as non-secrets";
    EXPECT_NE(src.find("getenv", rule), std::string::npos)
        << "secrets_scan must treat getenv reads as non-secrets";
}

// INV-14 — applyFilter drops a secret-from-env line.
TEST(AuditExclusionSet, ApplyFilterDropsEnvReadSecretLine) {
    OutputFilter f;
    f.dropIfContains = {QStringLiteral("qEnvironmentVariable")};
    f.maxLines = 50;
    const QString raw = QStringLiteral(
        "src/foo.cpp:9: password = qEnvironmentVariable(\"APP_PASSWORD\");\n");
    const AuditEngine::FilterResult r =
        AuditEngine::applyFilter(raw, f, QStringLiteral("."));
    EXPECT_EQ(r.count, 0)
        << "env-read secret line should be dropped; body was: "
        << r.body.toStdString();
}

// ANTS-6463 — a tool output path that leads out of the project is not read for
// the context filter, so text outside the project cannot drop a finding.
TEST(AuditExclusionSet, Ants6463ContextFilterSkipsFileOutsideProject) {
    QTemporaryDir parent;
    ASSERT_TRUE(parent.isValid());
    ASSERT_TRUE(QDir(parent.path()).mkpath(QStringLiteral("proj")));
    ASSERT_TRUE(QDir(parent.path()).mkpath(QStringLiteral("out")));
    QFile h(parent.filePath(QStringLiteral("out/x.h")));
    ASSERT_TRUE(h.open(QIODevice::WriteOnly));
    h.write("int x; // OUTSIDE_MARK\n");
    h.close();
    OutputFilter f;
    f.dropIfContextContains = {QStringLiteral("OUTSIDE_MARK")};
    const AuditEngine::FilterResult r = AuditEngine::applyFilter(
        QStringLiteral("./../out/x.h:1: warning: something\n"), f,
        parent.filePath(QStringLiteral("proj")));
    EXPECT_EQ(r.count, 1) << "the outside file was read: " << r.body.toStdString();
}

// ANTS-7176 — semgrep, bandit, trufflehog and checkov take their skip lists
// from the engine too, each in its own syntax.
TEST(AuditExclusionSet, Ants7176SemgrepAndBanditFormatters) {
    const QString s = AuditEngine::semgrepExcludeExpr();
    EXPECT_TRUE(has(s, " --exclude 'build'")) << s.toStdString();
    EXPECT_TRUE(has(s, " --exclude 'build-*'")) << s.toStdString();
    for (const QString &d : AuditEngine::excludedDirNames())
        EXPECT_TRUE(s.contains(QStringLiteral(" --exclude '%1'").arg(d))) << d.toStdString();

    // bandit fnmatches each entry against a ./-prefixed path, where * crosses
    // '/', so */<dir>/* skips the folder at any depth and */<dir> the entry
    // itself (ANTS-7200: audit_run's form). Quoted: unquoted, the shell would
    // expand the globs.
    const QString b = AuditEngine::banditExcludeArg();
    EXPECT_TRUE(b.startsWith(QStringLiteral(" -x '"))) << b.toStdString();
    EXPECT_TRUE(has(b, "*/build/*,*/build,*/build-*/*,*/build-*,")) << b.toStdString();
    EXPECT_TRUE(has(b, "*/.audit_cache/*")) << b.toStdString();
}

TEST(AuditExclusionSet, Ants7176RegexesMatchWholeFolderNames) {
    const QStringList &res = AuditEngine::excludedDirRegexes();
    ASSERT_EQ(res.size(), AuditEngine::excludedDirGlobs().size());
    const auto skipped = [&res](const QString &path) {
        for (const QString &re : res)
            if (QRegularExpression(re).match(path).hasMatch()) return true;
        return false;
    };
    for (const char *p : {"dist/a.js", "web/dist/a.js", "./build/x.c", "lib/build-fast/y.c",
                          ".git/config", "tools/x/node_modules/b.js", ".audit_cache"})
        EXPECT_TRUE(skipped(QLatin1String(p))) << p;
    for (const char *p : {"src/distance.py", "src/buildinfo.cpp", "src/agit/x.c",
                          "docs/target.md", "src/keep.js"})
        EXPECT_FALSE(skipped(QLatin1String(p))) << p;
}

TEST(AuditExclusionSet, Ants7176CatalogueRoutesThroughEngine) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty()) << "could not read the audit dialog sources";
    EXPECT_NE(src.find("AuditEngine::semgrepExcludeExpr()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::banditExcludeArg()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::excludedDirRegexes()"), std::string::npos);
    for (const char *literal : {"--exclude node_modules", "build .git node_modules",
                                "--skip-path node_modules", "./build,./build-test"})
        EXPECT_EQ(src.find(literal), std::string::npos)
            << "a hand-written skip list is back: " << literal;
}


// ANTS-7200 — the dialog's shell flags and audit_run's argv come from one
// formatter per tool; each caller feeds it its own folder set.
TEST(AuditExclusionSet, Ants7200OneFormatterPerTool) {
    const std::string runner = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(runner.empty());
    EXPECT_NE(runner.find("AuditEngine::semgrepExcludeArgs("), std::string::npos);
    EXPECT_NE(runner.find("AuditEngine::banditExcludeArgs("), std::string::npos);
    EXPECT_EQ(runner.find("QStringLiteral(\"*/\") + d"), std::string::npos)
        << "audit_run spells bandit's globs itself";
}

// INV-19 — ANTS-7975: ESLint and ast-grep skip the folders every check skips.
TEST(AuditExclusionSet, Ants7975EslintAndAstGrepFormatters) {
    const QString eslint = AuditEngine::eslintIgnoreExpr();
    const QString astGrep = AuditEngine::astGrepGlobsExpr();
    for (const QString &d : AuditEngine::excludedDirGlobs()) {
        EXPECT_TRUE(eslint.contains(QStringLiteral(" --ignore-pattern '**/%1/'").arg(d)))
            << d.toStdString();
        EXPECT_TRUE(astGrep.contains(QStringLiteral(" --globs '!**/%1/**'").arg(d)))
            << d.toStdString();
    }
    const std::string src = ants_test::slurpAuditDialog();
    EXPECT_NE(src.find("AuditEngine::eslintIgnoreExpr()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::astGrepGlobsExpr()"), std::string::npos);
    EXPECT_NE(src.find("AuditEngine::skippedPathEre()"), std::string::npos);
}

// INV-20 — ANTS-7975: QRegularExpression and grep -E read it the same way.
TEST(AuditExclusionSet, Ants7975SkippedPathMatchesThirdPartyAndGeneratedFiles) {
    const QStringList skipped{"third_party/a.c", "x/node_modules/b.js", "build/x.c",
                              "lib/build-fast/y.c", "x/generated/z.py", "CMakeFiles/q.c",
                              "./dist/a.js", "src/moc_dialog.cpp", "ui_main.h", "qrc_icons.cpp"};
    const QStringList kept{"src/distance.py", "src/buildinfo.cpp", "src/generated.py",
                           "src/moc_notes.md", "src/gui_main.h", "src/ui_main.cpp", "build"};
    const QRegularExpression re(AuditEngine::skippedPathEre());
    ASSERT_TRUE(re.isValid());
    for (const QString &p : skipped) EXPECT_TRUE(re.match(p).hasMatch()) << p.toStdString();
    for (const QString &p : kept) EXPECT_FALSE(re.match(p).hasMatch()) << p.toStdString();

    QProcess grep;
    grep.start(QStringLiteral("grep"), {QStringLiteral("-vE"), AuditEngine::skippedPathEre()});
    ASSERT_TRUE(grep.waitForStarted());
    grep.write((skipped + kept).join(QLatin1Char('\n')).toUtf8() + '\n');
    grep.closeWriteChannel();
    ASSERT_TRUE(grep.waitForFinished());
    EXPECT_EQ(QString::fromUtf8(grep.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts),
              kept);
}
