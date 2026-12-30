// Feature-conformance test for spec.md — ANTS-1504 audit_run
// since-last-run scope + the shared narrowing resolver (auditscope).
// INV-10..13 (ANTS-5043) lock the base-ref-existence gap: branch-diff and
// since-tag read a failed git call the same way they read a genuinely
// empty diff, both as noChanges.
//
// Pure helpers are exercised directly; resolveChangedFiles is exercised
// against a real git repo in a QTemporaryDir; the runAudit/envelope wiring
// is pinned by source-scrape. GUI-free (no QCoreApplication needed).

#include "auditcache.h"
#include "auditrunner.h"
#include "auditscope.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include <QByteArray>
#include <QDir>
#include <QFile>
#include "support/testspawn.h"

#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

namespace {

// ── git fixture helpers ───────────────────────────────────────────────

bool gitAvailable() {
    return !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty();
}

bool runGit(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    if (!ants_test::waitForHelper(p)) return false;   // ANTS-4651
    return p.exitCode() == 0;
}

QString gitOut(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    if (!ants_test::waitForHelper(p)) return {};      // ANTS-4651
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

bool initRepo(const QString &dir) {
    if (!runGit(dir, {QStringLiteral("init"), QStringLiteral("-q")})) return false;
    runGit(dir, {QStringLiteral("config"), QStringLiteral("user.email"),
                 QStringLiteral("t@t.test")});
    runGit(dir, {QStringLiteral("config"), QStringLiteral("user.name"),
                 QStringLiteral("Test")});
    runGit(dir, {QStringLiteral("config"), QStringLiteral("commit.gpgsign"),
                 QStringLiteral("false")});
    return true;
}

// ANTS-2063 — bool return so a failed open fails the TEST at the call
// site, not silently inside the helper.
bool writeFile(const QString &dir, const QString &rel, const QString &body) {
    const QString abs = dir + QLatin1Char('/') + rel;
    return ants_test::writeFile(abs, body.toUtf8());
}

bool commitAll(const QString &dir, const QString &msg) {
    return runGit(dir, {QStringLiteral("add"), QStringLiteral("-A")})
        && runGit(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                        QStringLiteral("-m"), msg});
}

// ANTS-5043 — one line naming what each base-ref resolution actually did,
// so a failing assertion is diagnosable from the gtest log alone.
std::string describe(const AuditScope::Resolution &r) {
    std::string s = "noChanges=";
    s += r.noChanges ? "true" : "false";
    s += " demotedReason=\"" + r.demotedReason.toStdString() + "\"";
    s += " files=[" + r.files.join(QStringLiteral(",")).toStdString() + "]";
    return s;
}

// Force the initial (unborn) branch's name before the first commit, so a
// fixture's branch name doesn't depend on the host's `init.defaultBranch`
// git config — deterministic whether this machine defaults to "main" or
// "master". Valid on an unborn HEAD (no commits yet).
bool forceInitialBranch(const QString &dir, const QString &branch) {
    return runGit(dir, {QStringLiteral("symbolic-ref"), QStringLiteral("HEAD"),
                         QStringLiteral("refs/heads/") + branch});
}

// One repo on branch "master" with one commit tagged v1, built once for the
// read-only resolver tests. "" when a git step failed.
const QString &oneCommitRepo() {
    static QTemporaryDir repo;
    static const bool ok = repo.isValid() && initRepo(repo.path())
        && forceInitialBranch(repo.path(), QStringLiteral("master"))
        && writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x;\n"))
        && commitAll(repo.path(), QStringLiteral("init"))
        && runGit(repo.path(), {QStringLiteral("tag"), QStringLiteral("v1")});
    static const QString path = ok ? repo.path() : QString();
    return path;
}

}  // namespace

// ── INV-4 — repo-global tools are not file-scoped ─────────────────────

TEST(AuditScopeSinceLastRun, Inv4FileScopedClassification) {
    EXPECT_FALSE(AuditScope::isFileScopedTool(QStringLiteral("gitleaks")));
    EXPECT_FALSE(AuditScope::isFileScopedTool(QStringLiteral("trivy")));
    for (const char *t : {"cppcheck", "clazy", "clang-tidy", "ruff",
                          "bandit", "mypy", "shellcheck", "semgrep"})
        EXPECT_TRUE(AuditScope::isFileScopedTool(QString::fromLatin1(t))) << t;
}

// ── INV-3 — per-tool language filter ──────────────────────────────────

TEST(AuditScopeSinceLastRun, Inv3LanguageFilter) {
    const QStringList files = {QStringLiteral("src/a.cpp"),
                               QStringLiteral("src/b.h"),
                               QStringLiteral("tool.py"),
                               QStringLiteral("run.sh"),
                               QStringLiteral("web/app.tsx"),
                               QStringLiteral("README.md")};

    const auto cpp = AuditScope::filterForTool(files, QStringLiteral("cppcheck"));
    EXPECT_TRUE(cpp.contains(QStringLiteral("src/a.cpp")));
    EXPECT_TRUE(cpp.contains(QStringLiteral("src/b.h")));
    EXPECT_FALSE(cpp.contains(QStringLiteral("tool.py")));
    EXPECT_FALSE(cpp.contains(QStringLiteral("README.md")));

    const auto py = AuditScope::filterForTool(files, QStringLiteral("ruff"));
    EXPECT_EQ(py, QStringList{QStringLiteral("tool.py")});

    const auto sh = AuditScope::filterForTool(files, QStringLiteral("shellcheck"));
    EXPECT_EQ(sh, QStringList{QStringLiteral("run.sh")});

    const auto js = AuditScope::filterForTool(files, QStringLiteral("eslint"));
    EXPECT_EQ(js, QStringList{QStringLiteral("web/app.tsx")});

    // semgrep self-selects → receives every changed file.
    EXPECT_EQ(AuditScope::filterForTool(files, QStringLiteral("semgrep")), files);
}

// ── INV-1 — parseChangedFiles (pure) ──────────────────────────────────

TEST(AuditScopeSinceLastRun, Inv1ParseChangedFiles) {
    const QString diff = QStringLiteral("src/a.cpp\nsrc/b.cpp\n");
    const QString status = QStringLiteral(
        " M src/a.cpp\n"      // modified (dup of diff → deduped)
        "?? newfile.py\n"     // untracked → kept
        " D gone.cpp\n"       // deleted → dropped
        "R  old.cpp -> new.cpp\n");  // rename → new path

    const auto withWt = AuditScope::parseChangedFiles(diff, status, true);
    EXPECT_TRUE(withWt.contains(QStringLiteral("src/a.cpp")));
    EXPECT_TRUE(withWt.contains(QStringLiteral("src/b.cpp")));
    EXPECT_TRUE(withWt.contains(QStringLiteral("newfile.py")));
    EXPECT_TRUE(withWt.contains(QStringLiteral("new.cpp")));
    EXPECT_FALSE(withWt.contains(QStringLiteral("gone.cpp")));
    EXPECT_FALSE(withWt.contains(QStringLiteral("old.cpp")));
    // dedup: a.cpp appears once.
    EXPECT_EQ(withWt.count(QStringLiteral("src/a.cpp")), 1);

    // includeWorkingTree=false → only the diff lines.
    const auto noWt = AuditScope::parseChangedFiles(diff, status, false);
    EXPECT_EQ(noWt, (QStringList{QStringLiteral("src/a.cpp"),
                                 QStringLiteral("src/b.cpp")}));
}

// ── INV-6 — demotion reasons (no git needed for the string cases) ─────

TEST(AuditScopeSinceLastRun, Inv6DemotionNoGitAndNoPrior) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Not a git work tree → not_git for a narrowing scope.
    auto r = AuditScope::resolveChangedFiles(tmp.path(),
        QStringLiteral("since-last-run"), QStringLiteral("abc1234"));
    EXPECT_TRUE(r.narrowed);
    EXPECT_EQ(r.demotedReason, QStringLiteral("not_git"));

    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("init")));

    // empty prior commit → no_prior_run.
    EXPECT_EQ(AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), QString()).demotedReason,
        QStringLiteral("no_prior_run"));
    // "nogit" prior commit → no_prior_commit.
    EXPECT_EQ(AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), QStringLiteral("nogit")).demotedReason,
        QStringLiteral("no_prior_commit"));
    // unreachable commit → prior_commit_unreachable.
    EXPECT_EQ(AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"),
        QStringLiteral("deadbeefdeadbeefdeadbeefdeadbeefdeadbeef")).demotedReason,
        QStringLiteral("prior_commit_unreachable"));
    // files scope, single root commit, no origin → no_merge_base.
    EXPECT_EQ(AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("files"), QString()).demotedReason,
        QStringLiteral("no_merge_base"));
    // auto → not narrowed.
    EXPECT_FALSE(AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("auto"), QString()).narrowed);
}

// ── INV-1/INV-7 — resolve against a real repo ─────────────────────────

TEST(AuditScopeSinceLastRun, Inv1ResolveDiffAndInv7NoChanges) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("A")));
    const QString anchor = gitOut(repo.path(),
        {QStringLiteral("rev-parse"), QStringLiteral("--short"),
         QStringLiteral("HEAD")});
    ASSERT_FALSE(anchor.isEmpty());

    // INV-7: clean tree at HEAD == anchor → noChanges, no demotion.
    auto clean = AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), anchor);
    EXPECT_TRUE(clean.narrowed);
    EXPECT_TRUE(clean.demotedReason.isEmpty());
    EXPECT_TRUE(clean.noChanges);
    EXPECT_TRUE(clean.files.isEmpty());
    EXPECT_EQ(clean.anchorCommit, anchor);

    // Commit a second change + leave an uncommitted edit + an untracked file.
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("b.cpp"), QStringLiteral("int y;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("B")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x=1;\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("c.py"), QStringLiteral("z=1\n")));

    auto r = AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), anchor);
    EXPECT_TRUE(r.narrowed);
    EXPECT_TRUE(r.demotedReason.isEmpty());
    EXPECT_FALSE(r.noChanges);
    // committed-since-anchor: b.cpp; working-tree: a.cpp (mod) + c.py (untracked).
    EXPECT_TRUE(r.files.contains(QStringLiteral("b.cpp")));
    EXPECT_TRUE(r.files.contains(QStringLiteral("a.cpp")));
    EXPECT_TRUE(r.files.contains(QStringLiteral("c.py")));
}

// ── INV-1 — an untracked file in a new directory is listed by name ────
// ANTS-6622: plain `status --porcelain` printed "newdir/", which no
// per-tool language filter keeps, so the new source was never scanned.

TEST(AuditScopeSinceLastRun, Inv1UntrackedFileInNewDirListed) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("A")));
    const QString anchor = gitOut(repo.path(),
        {QStringLiteral("rev-parse"), QStringLiteral("--short"),
         QStringLiteral("HEAD")});
    ASSERT_FALSE(anchor.isEmpty());
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("newdir/d.cpp"),
                          QStringLiteral("int d;\n")));

    const auto r = AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), anchor);
    EXPECT_TRUE(r.files.contains(QStringLiteral("newdir/d.cpp"))) << describe(r);
    EXPECT_FALSE(r.files.contains(QStringLiteral("newdir/"))) << describe(r);
}

// INV-7 — no changes since the last run: nothing is spawned or recorded.
TEST(AuditScopeSinceLastRun, Inv7NoChangesRecordsNothing) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(repo.isValid() && bin.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral(".gitignore"),
                          QStringLiteral(".audit_cache/\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("init")));

    const QJsonObject lastRun{
        {QStringLiteral("iso_timestamp"), QStringLiteral("2026-01-01T00:00:00Z")},
        {QStringLiteral("commit"),
         gitOut(repo.path(), {QStringLiteral("rev-parse"), QStringLiteral("HEAD")})}};
    QJsonObject prior;
    ASSERT_TRUE(AuditCache::recordRun(repo.path(), lastRun, &prior, {}).ok);
    const QJsonObject before = AuditCache::loadManifest(repo.path()).lastRun;

    ASSERT_TRUE(writeFile(bin.path(), QStringLiteral("mypy"),
                          QStringLiteral("#!/bin/sh\nexit 0\n")));
    ASSERT_TRUE(QFile::setPermissions(bin.path() + QStringLiteral("/mypy"),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    AuditRunner::RunRequest req;
    req.projectRoot = repo.path();
    req.tools = {QStringLiteral("mypy")};
    req.scope = QStringLiteral("since-last-run");
    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    ASSERT_TRUE(r.ok) << r.code.toStdString() << ": " << r.error.toStdString();
    EXPECT_TRUE(r.noChanges);
    EXPECT_TRUE(r.byTool.isEmpty()) << "no tool may be spawned";
    EXPECT_EQ(AuditCache::loadManifest(repo.path()).lastRun, before)
        << "the run must not be recorded";
}

// ── INV-9 — pure/impure split (source-scrape) ─────────────────────────

TEST(AuditScopeSinceLastRun, Inv9PureHelpersDoNotSpawnGit) {
    const std::string src = ants_test::slurpFile(SRC_AUDITSCOPE_CPP_PATH);
    ASSERT_FALSE(src.empty());
    // The pure helpers live between isFileScopedTool and resolveChangedFiles;
    // none of them may call git.
    const auto pureStart = src.find("bool isFileScopedTool");
    const auto impure = src.find("Resolution resolveChangedFiles");
    ASSERT_NE(pureStart, std::string::npos);
    ASSERT_NE(impure, std::string::npos);
    ASSERT_LT(pureStart, impure);
    const std::string pureRegion = src.substr(pureStart, impure - pureStart);
    EXPECT_FALSE(ants_test::contains(pureRegion, "runGit"))
        << "pure helpers must not call git";
    EXPECT_FALSE(ants_test::contains(pureRegion, "QProcess"))
        << "pure helpers must not spawn a process";
    // The impure resolver does shell out.
    EXPECT_TRUE(ants_test::contains(src.substr(impure), "runGit"));
}

// ── INV-2/INV-5 — runAudit wires the resolver + path-safety drop ──────

TEST(AuditScopeSinceLastRun, Inv2And5RunAuditWiring) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(ants_test::contains(src, "AuditScope::resolveChangedFiles"))
        << "runAudit must call the narrowing resolver";
    EXPECT_TRUE(ants_test::contains(src, "isFileScopedTool"))
        << "repo-global tools must be classified";
    EXPECT_TRUE(ants_test::contains(src, "not_file_scoped"));
    EXPECT_TRUE(ants_test::contains(src, "no_changed_files_for_languages"));
    // INV-5: git-derived paths re-validated before argv. Read resolveScope
    // alone: validateRequest checks the caller's own paths the same way. Its
    // full-sweep arm and its narrowed arm each drop unsafe paths.
    const std::string scope = ants_test::stripComments(
        ants_test::slurpFunctionBody(src, "bool resolveScope(const RunRequest"));
    ASSERT_FALSE(scope.empty());
    EXPECT_GE(ants_test::countOccurrences(scope, "isAuditArgSafe(p)"), 2u)
        << "scoped paths must pass isAuditArgSafe before argv";
}

// ── INV-8 — envelope surfaces the scope fields (source-scrape) ────────

TEST(AuditScopeSinceLastRun, Inv8EnvelopeFields) {
    // ANTS-6221 — the reply's fields come from AuditRunner::doneEnvelope.
    AuditRunner::RunResult r;
    r.scopeResolved      = QStringLiteral("since-last-run");
    r.changedFilesCount  = 4;
    r.scopeAnchorCommit  = QStringLiteral("abc123");
    r.scopeDemoted       = QStringLiteral("full");
    r.scopeDemotedReason = QStringLiteral("stale cache");
    r.noChanges          = true;
    const QJsonObject env = AuditRunner::doneEnvelope(r);
    for (const char *key : {"scope_resolved", "changed_files_count",
                            "scope_anchor_commit", "scope_demoted",
                            "scope_demoted_reason", "no_changes"})
        EXPECT_TRUE(env.contains(QLatin1String(key))) << key;
    EXPECT_EQ(env.value(QStringLiteral("changed_files_count")).toInt(), 4);
}

// ── INV-10 — branch-diff demotes when no "main" ref exists (ANTS-5043) ─

// Why this exists: branch-diff hardcodes base="main"; on a repo whose only
// branch is "master", `git diff main..HEAD` fails, runGit swallows the
// non-zero exit as "", and the empty diff reads as noChanges=true with no
// demotion — a clean-looking result on a repo that was never actually
// diffed. ANTS-1504 § 2.8 licenses the short-circuit only for a genuinely
// clean tree, not for a failed git call.
TEST(AuditScopeSinceLastRun, Inv10BranchDiffNoMainBranchDemotes) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    const QString repo = oneCommitRepo();
    ASSERT_FALSE(repo.isEmpty());
    // Sanity: this repo really has no "main" ref.
    ASSERT_FALSE(runGit(repo, {QStringLiteral("rev-parse"),
                                       QStringLiteral("--verify"),
                                       QStringLiteral("main")}));

    const auto r = AuditScope::resolveChangedFiles(repo,
        QStringLiteral("branch-diff"), QString());
    EXPECT_FALSE(r.noChanges) << describe(r);
    EXPECT_FALSE(r.demotedReason.isEmpty()) << describe(r);
}

// ── INV-11 — since-tag demotes when the tag is unresolvable (ANTS-5043) ─

// Why this exists: a mistyped or unfetched tag makes `git diff <tag>..HEAD`
// fail; runGit returns "" on the non-zero exit, and the empty diff reads as
// noChanges=true on a repo that was never actually diffed.
TEST(AuditScopeSinceLastRun, Inv11SinceTagUnresolvableDemotes) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    const QString repo = oneCommitRepo();
    ASSERT_FALSE(repo.isEmpty());
    // Sanity: this tag really doesn't exist in the repo.
    ASSERT_FALSE(runGit(repo, {QStringLiteral("rev-parse"),
                                       QStringLiteral("--verify"),
                                       QStringLiteral("does-not-exist-v1")}));

    const auto r = AuditScope::resolveChangedFiles(repo,
        QStringLiteral("since-tag:does-not-exist-v1"), QString());
    EXPECT_FALSE(r.noChanges) << describe(r);
    EXPECT_FALSE(r.demotedReason.isEmpty()) << describe(r);
}

// ── INV-12 — guard: since-tag at the exact tag still short-circuits ────

// Why this exists: the fix for INV-11 must not over-demote — a clean tree
// whose HEAD IS the tagged commit has genuinely zero changes, and the
// ANTS-1504 § 2.8 short-circuit (noChanges, no demotion) must still hold.
TEST(AuditScopeSinceLastRun, Inv12SinceTagAtExactTagStaysNoChanges) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    const QString repo = oneCommitRepo();
    ASSERT_FALSE(repo.isEmpty());

    const auto r = AuditScope::resolveChangedFiles(repo,
        QStringLiteral("since-tag:v1"), QString());
    EXPECT_TRUE(r.noChanges) << describe(r);
    EXPECT_TRUE(r.demotedReason.isEmpty()) << describe(r);
}

// ── INV-13 — guard: branch-diff resolves normally when "main" exists ───

// Why this exists: the fix for INV-10 must not over-demote a repo that
// genuinely has a "main" branch — a feature branch with a real committed
// change since main must still resolve to that file, undemoted.
TEST(AuditScopeSinceLastRun, Inv13BranchDiffWithMainResolvesNormally) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(forceInitialBranch(repo.path(), QStringLiteral("main")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.cpp"), QStringLiteral("int x;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("init")));
    ASSERT_TRUE(runGit(repo.path(), {QStringLiteral("checkout"), QStringLiteral("-q"),
                                      QStringLiteral("-b"), QStringLiteral("feature")}));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("feature.cpp"),
                          QStringLiteral("int y;\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("feature work")));

    const auto r = AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("branch-diff"), QString());
    EXPECT_TRUE(r.demotedReason.isEmpty()) << describe(r);
    EXPECT_FALSE(r.noChanges) << describe(r);
    EXPECT_TRUE(r.files.contains(QStringLiteral("feature.cpp"))) << describe(r);
}

// ── INV-14 / INV-15 (ANTS-8086) — what a partial run leaves behind ──────
namespace {

// A repo holding a.py and b.py, and a stand-in ruff that runs `script`.
bool setUpStandInRuff(const QString &repo, const QString &bin, const QString &script) {
    const QString ruff = bin + QStringLiteral("/ruff");
    return initRepo(repo)
        && writeFile(repo, QStringLiteral(".gitignore"), QStringLiteral(".audit_cache/\n"))
        && writeFile(repo, QStringLiteral("a.py"), QStringLiteral("x = 1\n"))
        && writeFile(repo, QStringLiteral("b.py"), QStringLiteral("y = 1\n"))
        && commitAll(repo, QStringLiteral("init"))
        && writeFile(bin, QStringLiteral("ruff"), QStringLiteral("#!/bin/sh\n") + script)
        && QFile::setPermissions(ruff, QFileDevice::ReadOwner
               | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

AuditRunner::RunResult runRuff(const QString &repo, const QString &scope,
                               const QStringList &paths = {}) {
    AuditRunner::RunRequest req;
    req.projectRoot = repo;
    req.tools = {QStringLiteral("ruff")};
    req.scope = scope;
    req.paths = paths;
    return AuditRunner::runAudit(req);
}

}  // namespace

TEST(AuditScopeSinceLastRun, Inv14NarrowRunKeepsTheBaselineAndAnchor) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(repo.isValid() && bin.isValid());
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QStringLiteral(
        "a='{\"filename\":\"a.py\",\"code\":\"F1\",\"message\":\"m\"}'\n"
        "b='{\"filename\":\"b.py\",\"code\":\"F1\",\"message\":\"m\"}'\n"
        "case \" $* \" in *\" . \"*) echo \"[$a,$b]\";; *) echo \"[$a]\";; esac\n"
        "exit 1\n")));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto")).ok);
    const QString anchor = AuditCache::loadManifest(repo.path())
        .lastRun.value("anchor_commit").toString();
    ASSERT_FALSE(anchor.isEmpty());

    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x = 2\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("change")));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto"), {QStringLiteral("a.py")}).ok);

    const QJsonObject last = AuditCache::loadManifest(repo.path()).lastRun;
    EXPECT_EQ(last.value("anchor_commit").toString(), anchor);
    const auto sidecar = AuditCache::readFindingsSidecar(
        repo.path(), last.value("findings_file").toString());
    ASSERT_TRUE(sidecar.valid);
    QStringList files;
    for (const auto &v : sidecar.findings) files << v.toObject().value("file").toString();
    files.sort();
    EXPECT_EQ(files, (QStringList{QStringLiteral("a.py"), QStringLiteral("b.py")}));
}

TEST(AuditScopeSinceLastRun, Inv15FailedToolHoldsTheAnchor) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(repo.isValid() && bin.isValid());
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QStringLiteral(
        "[ -e \"${0%/*}/fail\" ] && exit 2\necho '[]'\n")));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto")).ok);

    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x = 2\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("change")));
    ASSERT_TRUE(writeFile(bin.path(), QStringLiteral("fail"), QString()));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("since-last-run")).partial);

    ASSERT_TRUE(QFile::remove(bin.path() + QStringLiteral("/fail")));
    const AuditRunner::RunResult again =
        runRuff(repo.path(), QStringLiteral("since-last-run"));
    EXPECT_EQ(again.byTool.value(QStringLiteral("ruff")).pathsGiven, 1);
}

// ── INV-16 to INV-19 (ANTS-8093) — a narrowed run checks those files ─────
namespace {

// The stand-in tools' script: writes its arguments beside itself, then reports
// one finding for each .py file it was given (or a.py and b.py for ".") that
// holds "bad".
const char *const kArgsAndBad =
    "me=${0##*/}; printf '%s\\n' \"$@\" > \"${0%/*}/$me.args\"\n"
    "sep=; printf '['\n"
    "for a in \"$@\"; do case \"$a\" in .) set -- a.py b.py;; esac; done\n"
    "for a in \"$@\"; do case \"$a\" in *.py)\n"
    "  if grep -q bad \"$a\" 2>/dev/null; then\n"
    "    printf '%s{\"filename\":\"%s\",\"code\":\"F1\",\"message\":\"m\"}' \"$sep\" \"$a\"; sep=,\n"
    "  fi;; esac; done\n"
    "echo ']'\n";

QStringList argsOf(const QString &bin, const QString &tool) {
    QFile f(bin + QLatin1Char('/') + tool + QStringLiteral(".args"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

QString skipReason(const AuditRunner::RunResult &r, const QString &tool) {
    for (const auto &s : r.toolsSkipped)
        if (s.tool == tool) return s.reason;
    return {};
}

// The files the last run's record holds findings for.
QStringList recordedFiles(const QString &repo) {
    const QJsonObject last = AuditCache::loadManifest(repo).lastRun;
    const auto sidecar = AuditCache::readFindingsSidecar(
        repo, last.value("findings_file").toString());
    QStringList files;
    for (const auto &v : sidecar.findings) files << v.toObject().value("file").toString();
    files.sort();
    return files;
}

}  // namespace

TEST(AuditScopeSinceLastRun, Inv16ExcludingEveryPathSkipsTheTool) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QLatin1String(kArgsAndBad)));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    AuditRunner::RunRequest req;
    req.projectRoot = repo.path();
    req.tools = {QStringLiteral("ruff")};
    req.paths = {QStringLiteral("a.py")};
    req.excludePaths = {QStringLiteral("a.py")};
    const auto r = AuditRunner::runAudit(req);
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(argsOf(bin.path(), QStringLiteral("ruff")), QStringList{})
        << "the emptied list became a whole-tree scan";
    EXPECT_EQ(skipReason(r, QStringLiteral("ruff")), QStringLiteral("all_paths_excluded"));
}

TEST(AuditScopeSinceLastRun, Inv17PathsStayInTheProjectAndGoToToolsThatReadThem) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin, outside;
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QLatin1String(kArgsAndBad)));
    ASSERT_TRUE(writeFile(outside.path(), QStringLiteral("o.py"), QStringLiteral("bad\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("c.cpp"), QStringLiteral("int x;\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("d/e.py"), QStringLiteral("x = 1\n")));
    ASSERT_TRUE(QFile::link(outside.path(), repo.filePath(QStringLiteral("link"))));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    const QString oneUp = QStringLiteral("../") + QFileInfo(outside.path()).fileName();
    for (const QString &bad : {outside.filePath(QStringLiteral("o.py")),
                               oneUp + QStringLiteral("/o.py"), QStringLiteral("link/o.py")}) {
        const auto r = runRuff(repo.path(), QString(), {bad});
        EXPECT_FALSE(r.ok) << bad.toStdString();
        EXPECT_EQ(r.code, QStringLiteral("bad_path")) << bad.toStdString();
    }
    // An absolute path inside is the same file.
    ASSERT_TRUE(runRuff(repo.path(), QString(), {repo.filePath(QStringLiteral("a.py"))}).ok);
    EXPECT_TRUE(argsOf(bin.path(), QStringLiteral("ruff")).contains(QStringLiteral("a.py")));

    // Two tools: each is given the files in its language, and folders.
    ASSERT_TRUE(QFile::copy(bin.filePath(QStringLiteral("ruff")),
                            bin.filePath(QStringLiteral("cppcheck"))));
    AuditRunner::RunRequest req;
    req.projectRoot = repo.path();
    req.tools = {QStringLiteral("ruff"), QStringLiteral("cppcheck")};
    req.paths = {QStringLiteral("a.py"), QStringLiteral("c.cpp"), QStringLiteral("d")};
    ASSERT_TRUE(AuditRunner::runAudit(req).ok);
    const QStringList ruff = argsOf(bin.path(), QStringLiteral("ruff"));
    EXPECT_TRUE(ruff.contains(QStringLiteral("a.py")) && ruff.contains(QStringLiteral("d")));
    EXPECT_FALSE(ruff.contains(QStringLiteral("c.cpp")));
    const QStringList cpp = argsOf(bin.path(), QStringLiteral("cppcheck"));
    EXPECT_TRUE(cpp.contains(QStringLiteral("c.cpp")) && !cpp.contains(QStringLiteral("a.py")));
    req.paths = {QStringLiteral("a.py")};
    const auto r = AuditRunner::runAudit(req);
    EXPECT_EQ(skipReason(r, QStringLiteral("cppcheck")),
              QStringLiteral("no_paths_for_languages"));
    EXPECT_TRUE(r.byTool.contains(QStringLiteral("ruff")));
}

TEST(AuditScopeSinceLastRun, Inv18AProjectInASubfolder) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("app/a.py"), QStringLiteral("x = 1\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("other/o.py"), QStringLiteral("x = 1\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("one")));
    ASSERT_TRUE(runGit(repo.path(), {QStringLiteral("tag"), QStringLiteral("v1")}));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("app/a.py"), QStringLiteral("x = 2\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("other/o.py"), QStringLiteral("x = 2\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("two")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("app/new.py"), QString()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("other/new.py"), QString()));
    const auto r = AuditScope::resolveChangedFiles(
        repo.filePath(QStringLiteral("app")), QStringLiteral("since-tag:v1"), QString());
    EXPECT_EQ(r.files, (QStringList{QStringLiteral("a.py"), QStringLiteral("new.py")}))
        << describe(r);
}

TEST(AuditScopeSinceLastRun, Inv19FindingsThatAreGoneAreNotCarriedForward) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QLatin1String(kArgsAndBad)));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("b.py"), QStringLiteral("bad\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("bad b")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("bad\n")));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto")).ok);
    ASSERT_EQ(recordedFiles(repo.path()),
              (QStringList{QStringLiteral("a.py"), QStringLiteral("b.py")}));

    // a.py is put back as committed, b.py is renamed.
    ASSERT_TRUE(runGit(repo.path(), {QStringLiteral("checkout"), QStringLiteral("-q"),
                                     QStringLiteral("a.py")}));
    ASSERT_TRUE(runGit(repo.path(), {QStringLiteral("mv"), QStringLiteral("b.py"),
                                     QStringLiteral("c.py")}));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("rename")));
    const auto r = runRuff(repo.path(), QStringLiteral("since-last-run"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(recordedFiles(repo.path()), QStringList{QStringLiteral("c.py")});
    EXPECT_EQ(r.delta.value("removed_count").toInt(), 2);
}

// INV-23 — a set over the findings cap still gives a delta.
TEST(AuditScopeSinceLastRun, Inv23ACappedSetStillGivesADelta) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    // The whole tree reports 10005 findings: 10000 in b.py, then five in c.py,
    // which the cap cuts whole. a.py alone gives one when bad.
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QStringLiteral(
        "case \" $* \" in *\" . \"*)\n"
        "  awk 'BEGIN { printf \"[\"; for (i = 0; i < 10005; i++) printf \"%s{\\\"filename\\\":"
        "\\\"%s\\\",\\\"code\\\":\\\"F1\\\",\\\"message\\\":\\\"m%d\\\"}\", (i ? \",\" : \"\"),"
        " (i < 10000 ? \"b.py\" : \"c.py\"), i;"
        " print \"]\" }'; exit 1;; esac\n"
        "grep -q bad a.py || { echo '[]'; exit 0; }\n"
        "echo '[{\"filename\":\"a.py\",\"code\":\"F1\",\"message\":\"bad\"}]'; exit 1\n")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("c.py"), QStringLiteral("z = 1\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("c")));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto")).findingsTruncated);

    // Twice: the first run's own set is over the cap too.
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("bad\n")));
    auto r = runRuff(repo.path(), QStringLiteral("since-last-run"));
    EXPECT_EQ(r.deltaUnavailableReason, QString());
    EXPECT_EQ(r.delta.value("added_count").toInt(-1), 1);
    EXPECT_FALSE(r.delta.contains("not_compared_count"));
    EXPECT_TRUE(r.findingsTruncated);
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x = 2\n")));
    r = runRuff(repo.path(), QStringLiteral("since-last-run"));
    EXPECT_EQ(r.delta.value("removed_count").toInt(-1), 1);

    // A cut file that is deleted is no longer in doubt, whether or not any of
    // its findings were kept.
    ASSERT_TRUE(QFile::remove(repo.path() + QStringLiteral("/b.py")));
    ASSERT_TRUE(QFile::remove(repo.path() + QStringLiteral("/c.py")));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x = 4\n")));
    EXPECT_FALSE(runRuff(repo.path(), QStringLiteral("since-last-run")).findingsTruncated);
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("b.py"), QStringLiteral("y = 1\n")));
    ASSERT_TRUE(runRuff(repo.path(), QStringLiteral("auto")).findingsTruncated);

    // A set cut by an earlier build does not say which files it cut.
    const QString sidecar = AuditCache::cacheDir(repo.path()) + QLatin1Char('/')
        + AuditCache::loadManifest(repo.path()).lastRun.value("findings_file").toString();
    QFile f(sidecar);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    ASSERT_TRUE(doc.contains("cut_files"));
    doc.remove(QStringLiteral("cut_files"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(doc).toJson(QJsonDocument::Compact));
    f.close();
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x = 3\n")));
    EXPECT_EQ(runRuff(repo.path(), QStringLiteral("since-last-run")).deltaUnavailableReason,
              QStringLiteral("findings_truncated"));
}

// INV-20 — a run that could not be recorded says so.
TEST(AuditScopeSinceLastRun, Inv20AnUnrecordedRunSaysSo) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo, bin;
    ASSERT_TRUE(setUpStandInRuff(repo.path(), bin.path(), QLatin1String(kArgsAndBad)));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    // A manifest a newer Ants wrote is left alone, so this run is not recorded.
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral(".audit_cache/index.json"),
                          QStringLiteral("{\"version\":2}")));
    const auto r = runRuff(repo.path(), QStringLiteral("auto"));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.cachePath.isEmpty());
    EXPECT_FALSE(r.cacheError.isEmpty());
    EXPECT_TRUE(QFile::exists(r.sarifPath)) << "the report itself was written";
}

// INV-21 — scope full with no file list from git is not an empty project.
TEST(AuditScopeSinceLastRun, Inv21FullWithoutAFileListSaysSo) {
    QTemporaryDir plain, bin;
    ASSERT_TRUE(writeFile(bin.path(), QStringLiteral("ruff"),
                          QStringLiteral("#!/bin/sh\necho '[]'\n")));
    ASSERT_TRUE(QFile::setPermissions(bin.filePath(QStringLiteral("ruff")),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    const auto r = runRuff(plain.path(), QStringLiteral("full"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.scopeDemoted, QStringLiteral("auto"));
    EXPECT_EQ(r.scopeDemotedReason, QStringLiteral("git_failed"));
}

// INV-22 (ANTS-8094) — git quotes a name with a space or an accent; every list
// of files carries the name the file has on disk.
TEST(AuditScopeSinceLastRun, Inv22QuotedNamesAreRead) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    ASSERT_TRUE(initRepo(repo.path()));
    ASSERT_TRUE(writeFile(repo.path(), QStringLiteral("a.py"), QStringLiteral("x=1\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("A")));
    const QString anchor = gitOut(repo.path(),
        {QStringLiteral("rev-parse"), QStringLiteral("--short"), QStringLiteral("HEAD")});
    const QString committed = QString::fromUtf8("d\303\251j\303\240.py");
    const QString untracked = QString::fromUtf8("\303\251t\303\251 un.py");
    ASSERT_TRUE(writeFile(repo.path(), committed, QStringLiteral("y=1\n")));
    ASSERT_TRUE(commitAll(repo.path(), QStringLiteral("B")));
    ASSERT_TRUE(writeFile(repo.path(), untracked, QStringLiteral("z=1\n")));

    const auto r = AuditScope::resolveChangedFiles(repo.path(),
        QStringLiteral("since-last-run"), anchor);
    EXPECT_EQ(QSet<QString>(r.files.begin(), r.files.end()),
              (QSet<QString>{committed, untracked})) << describe(r);
    bool ok = false;
    EXPECT_TRUE(AuditScope::enumerateSourceFiles(repo.path(), &ok).contains(committed));
    EXPECT_TRUE(ok);
}
