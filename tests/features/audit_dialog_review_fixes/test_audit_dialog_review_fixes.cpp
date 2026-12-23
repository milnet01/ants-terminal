// ANTS-6621 — the smaller audit-dialog bugs the 2026-11-06 reviews found.
// Contract: spec.md beside this file.

#include "auditdialog.h"
#include "auditengine.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>

namespace {

QString auditSource() {
    return QString::fromStdString(
        ants_test::stripComments(ants_test::slurpAuditDialog()));
}

// The text from `from` up to the next `to` after it; empty when either is
// missing.
QString between(const QString &src, const QString &from, const QString &to) {
    const qsizetype a = src.indexOf(from);
    if (a < 0) return QString();
    const qsizetype b = src.indexOf(to, a);
    if (b < 0) return QString();
    return src.mid(a, b - a);
}

QString functionText(const QString &src, const char *signature) {
    return between(src, QString::fromLatin1(signature), QStringLiteral("\n}\n"));
}

}  // namespace

// INV-1 — row 292
TEST(AuditDialogReviewFixes, FilteredRunWritesNoTrendSnapshot) {
    const QString finish = functionText(auditSource(), "void AuditDialog::finishRun() {");
    ASSERT_FALSE(finish.isEmpty()) << "finishRun not found";
    const qsizetype save = finish.indexOf(QStringLiteral("appendSnapshot("));
    ASSERT_GE(save, 0) << "finishRun does not save a snapshot";
    const qsizetype gate = finish.lastIndexOf(QStringLiteral("if ("), save);
    ASSERT_GE(gate, 0) << "the snapshot save has no gate";
    const QString cond = finish.mid(gate, finish.indexOf(QChar('{'), gate) - gate);
    for (const char *flag : {"!m_snapshotPersisted", "!m_showNewOnly",
                             "!m_sinceBaseline", "!m_recentOnly"})
        EXPECT_TRUE(cond.contains(QLatin1String(flag)))
            << "a filtered count is written to trend.json as the run's total; "
               "gate lacks " << flag << ": " << cond.toStdString();
}

// INV-2 — row 294
TEST(AuditDialogReviewFixes, BlameReadsTheWorkingTree) {
    const QString src = auditSource();
    const QString blame = functionText(src, "void AuditDialog::startQueuedBlame() {");
    ASSERT_FALSE(blame.isEmpty()) << "startQueuedBlame not found";
    ASSERT_TRUE(blame.contains(QStringLiteral("--line-porcelain")));
    EXPECT_FALSE(blame.contains(QStringLiteral("HEAD")))
        << "blame reads HEAD while findings carry working-tree line numbers";
    const QString run = functionText(src, "void AuditDialog::runAudit() {");
    ASSERT_FALSE(run.isEmpty()) << "runAudit not found";
    EXPECT_TRUE(run.contains(QStringLiteral("m_blameCache.clear();")))
        << "a new run reuses the last run's blame for lines that have moved";
}

// INV-3 — row 295
TEST(AuditDialogReviewFixes, DebtPromptDropsTheFindingByContent) {
    const QString body = functionText(auditSource(),
        "void AuditDialog::onDebtAnchorClicked(const QUrl &url) {");
    ASSERT_FALSE(body.isEmpty()) << "onDebtAnchorClicked not found";
    const qsizetype prompt = body.indexOf(QStringLiteral("QInputDialog::getText("));
    ASSERT_GE(prompt, 0) << "the allow prompt not found";
    EXPECT_FALSE(body.mid(prompt).contains(QStringLiteral("removeAt(")))
        << "an index taken before a modal prompt removes whatever a re-scan "
           "put there meanwhile";
    EXPECT_EQ(body.count(QStringLiteral("dropDebtFinding(m_debtFindings, f)")), 2)
        << "the allow and defer paths do not drop the finding by content";
}

// INV-4 — row 298
TEST(AuditDialogReviewFixes, ClaudeHandoffIsScrubbed) {
    const QString region = between(auditSource(),
        QStringLiteral("connect(m_reviewBtn, &QPushButton::clicked"),
        QStringLiteral("emit reviewRequested("));
    ASSERT_FALSE(region.isEmpty()) << "the Review-with-Claude handler not found";
    EXPECT_TRUE(region.contains(QStringLiteral("SecretRedact::scrub(claudeReviewHandoff())")))
        << "the hand-off file carries secrets_scan and gitleaks snippets verbatim";
}

// INV-5 and INV-6 — rows 299 and 300
TEST(AuditDialogReviewFixes, SarifSuppressionAndFingerprint) {
    const QString sarif = functionText(auditSource(), "QString AuditDialog::exportSarif() const {");
    ASSERT_FALSE(sarif.isEmpty()) << "exportSarif not found";
    EXPECT_FALSE(sarif.contains(QStringLiteral("if (reason.isEmpty()) reason = f.aiReasoning;")))
        << "a TRUE_POSITIVE rationale is exported as a suppression's justification";
    const qsizetype fallback = sarif.indexOf(QStringLiteral("reason = f.aiReasoning;"));
    // Non-fatal, so the INV-6 checks below still report.
    EXPECT_GE(fallback, 0) << "the learned-FP note is no longer exported";
    const qsizetype guard = fallback < 0 ? -1
        : sarif.lastIndexOf(QStringLiteral("if (reason.isEmpty()"), fallback);
    EXPECT_GE(guard, 0) << "the fallback has no guard";
    if (guard >= 0) {
        EXPECT_TRUE(sarif.mid(guard, fallback - guard).contains(QStringLiteral("FALSE_POSITIVE")))
            << "the fallback does not check the verdict";
    }

    const qsizetype fp = sarif.indexOf(QStringLiteral("partialFp[\"primaryLocationLineHash/v1\"]"));
    ASSERT_GE(fp, 0) << "the partial fingerprint not found";
    const QString assign = sarif.mid(fp, sarif.indexOf(QChar(';'), fp) - fp);
    EXPECT_FALSE(assign.contains(QStringLiteral("dedupKey")))
        << "the fingerprint holds the line number, so alerts re-key when lines move";
    EXPECT_TRUE(assign.contains(QStringLiteral("computeFingerprint(")));
}

// INV-7 — row 302
TEST(AuditDialogReviewFixes, ProjectTextIsEscapedInRichText) {
    const QString src = auditSource();
    EXPECT_TRUE(src.contains(QStringLiteral("\"<b>Project:</b> \" + m_projectPath.toHtmlEscaped()")))
        << "the project path goes into a rich-text label unescaped";
    static const QRegularExpression rawPath(QStringLiteral(
        R"(<[^"\n]*>[^"\n]*"\s*\+\s*m_projectPath(?!\.toHtmlEscaped\(\)))"));
    EXPECT_FALSE(src.contains(rawPath))
        << "another rich-text string takes the project path unescaped";
    EXPECT_TRUE(src.contains(QStringLiteral("prev.timestamp.left(10).toHtmlEscaped()")))
        << "trend.json's timestamp goes into rich text unescaped";
}

// INV-8 — row 303
TEST(AuditDialogReviewFixes, StuckProcessIsReplacedBeforeTheNextCheck) {
    // ANTS-7313 — every check starts on a process of its own, so one that
    // outlived SIGKILL is never reused.
    const QString body = functionText(auditSource(), "void AuditDialog::startCheck(int index) {");
    ASSERT_FALSE(body.isEmpty()) << "startCheck not found";
    const qsizetype start = body.indexOf(QStringLiteral("process->start("));
    ASSERT_GE(start, 0) << "the check's process start not found";
    EXPECT_TRUE(body.left(start).contains(QStringLiteral("auto *process = new QProcess(this);")))
        << "a check's process is not made for that check: one that outlived SIGKILL "
           "would be reused, start() fails on it, and every later check times out";
    EXPECT_FALSE(auditSource().contains(QStringLiteral("m_process")))
        << "a dialog-wide process is back";
}

// INV-9 — row 305
TEST(AuditDialogReviewFixes, PercentInANameIsNotFilledIn) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    CheckResult r;
    r.checkId = QStringLiteral("x");
    r.checkName = QStringLiteral("rule %6");
    Finding f;
    f.checkId = r.checkId;
    f.file = QStringLiteral("src/a%1.cpp");
    f.line = 7;
    f.message = QStringLiteral("the message");
    r.findings = {f};
    r.findingCount = 1;
    const QString text = dlg.claudeReviewHandoffForTest({r});
    EXPECT_TRUE(text.contains(QStringLiteral("src/a%1.cpp:7  the message")))
        << "a %1 in the file name took the message";
    EXPECT_TRUE(text.contains(QStringLiteral("rule %6")))
        << "a %6 in the check name took the finding count";

    const QString row = functionText(auditSource(),
        "QString AuditDialog::findingRowHtml(const Finding &f) const {");
    ASSERT_FALSE(row.isEmpty()) << "findingRowHtml not found";
    EXPECT_FALSE(row.contains(QStringLiteral(".arg(f.file.toHtmlEscaped()).arg(f.line)")))
        << "a %2 in the file name takes the line number in the results pane";
    static const QRegularExpression oneArg(QStringLiteral(
        R"(\.arg\(\s*f\.file\.toHtmlEscaped\(\)\s*,\s*QString::number\(f\.line\)\s*\))"));
    EXPECT_TRUE(row.contains(oneArg))
        << "the row's file and line no longer go in by one multi-arg call";
}

// INV-10 and INV-11 — rows 306 and 1322
TEST(AuditDialogReviewFixes, BatchTriageTakesOnlyItsOwnKeysAndSaysWhenOff) {
    const QString body = functionText(auditSource(),
        "void AuditDialog::requestAiTriageBatch(const QStringList &dedupKeys) {");
    ASSERT_FALSE(body.isEmpty()) << "requestAiTriageBatch not found";
    EXPECT_TRUE(body.contains(QStringLiteral("if (!sentKeys.contains(key)) continue;")))
        << "a verdict is applied to any key the model returns";
    EXPECT_FALSE(body.contains(QStringLiteral("if (key.isEmpty()) continue;")));

    const QString off = between(body,
        QStringLiteral("if (!aiConfigured(cfg))"),
        QStringLiteral("return;"));
    ASSERT_FALSE(off.isEmpty()) << "the AI-off check not found";
    EXPECT_TRUE(off.contains(QStringLiteral("setFullText(")))
        << "a queued batch with AI turned off returns with no status line";
}

// INV-12 — ANTS-6982
TEST(AuditDialogReviewFixes, FilteredViewShowsNoTrendLine) {
    const QString trend = functionText(auditSource(),
        "QString AuditDialog::trendLineHtml(const SummaryCounts &c) const {");
    ASSERT_FALSE(trend.isEmpty()) << "trendLineHtml not found";
    const qsizetype ret = trend.indexOf(QStringLiteral("return QString();"));
    ASSERT_GE(ret, 0) << "trendLineHtml has no early return";
    const qsizetype cond = trend.lastIndexOf(QStringLiteral("if ("), ret);
    ASSERT_GE(cond, 0) << "the early return has no condition";
    const QString gate = trend.mid(cond, ret - cond);
    for (const char *flag : {"m_showNewOnly", "m_sinceBaseline", "m_recentOnly"})
        EXPECT_TRUE(gate.contains(QLatin1String(flag)))
            << "the trend line compares a filtered count with a full run's; "
               "its early return lacks " << flag;
}

// INV-13 — ANTS-6982
TEST(AuditDialogReviewFixes, TodoScanKeepsCommentLines) {
    const QString reg = between(auditSource(),
        QStringLiteral("addGrepCheck(\"todo_scan\""), QStringLiteral("addFindCheck("));
    ASSERT_FALSE(reg.isEmpty()) << "todo_scan not found";
    EXPECT_TRUE(reg.contains(QStringLiteral("m_checks.last().codeLinesOnly = false;")))
        << "todo_scan drops every annotation written in a comment";
}

// INV-14 — ANTS-6982, row 295's race on the Defer all path
TEST(AuditDialogReviewFixes, DeferAllFilesWhatItPrompted) {
    const QString tab = functionText(auditSource(), "void AuditDialog::buildDebtSweepTab() {");
    ASSERT_FALSE(tab.isEmpty()) << "buildDebtSweepTab not found";
    const QString handler = between(tab, QStringLiteral("connect(m_debtDeferAllBtn"),
                                    QStringLiteral("btnRow->addWidget(m_debtDeferAllBtn);"));
    ASSERT_FALSE(handler.isEmpty()) << "the Defer all handler not found";
    const qsizetype prompt = handler.indexOf(QStringLiteral("QInputDialog::getText("));
    ASSERT_GE(prompt, 0) << "the heading prompt not found";
    const QString after = handler.mid(prompt);
    EXPECT_FALSE(after.contains(QStringLiteral("debtDeferToRoadmap(m_debtFindings")))
        << "Defer all files whatever list a re-scan put there during the prompt";
    EXPECT_FALSE(after.contains(QStringLiteral("m_debtFindings.clear()")))
        << "Defer all clears findings a re-scan added during the prompt";
    EXPECT_TRUE(after.contains(QStringLiteral("dropDebtFinding(m_debtFindings, ")))
        << "Defer all does not drop what it filed by content";
}

// INV-15 — ANTS-6982
TEST(AuditDialogReviewFixes, EarlierRunsBlameIsDropped) {
    const QString src = auditSource();
    const QString run = functionText(src, "void AuditDialog::runAudit() {");
    ASSERT_FALSE(run.isEmpty()) << "runAudit not found";
    ASSERT_TRUE(run.contains(QStringLiteral("m_blameCache.clear();")));
    EXPECT_TRUE(run.contains(QStringLiteral("++m_blameGeneration;")))
        << "a new run does not mark the blame jobs still running as stale";
    const QString blame = functionText(src, "void AuditDialog::startQueuedBlame() {");
    ASSERT_FALSE(blame.isEmpty()) << "startQueuedBlame not found";
    const qsizetype insert = blame.indexOf(QStringLiteral("m_blameCache.insert("));
    ASSERT_GE(insert, 0) << "the blame result is not cached";
    const qsizetype check = blame.indexOf(QStringLiteral("generation == m_blameGeneration"));
    ASSERT_GE(check, 0) << "a blame job from the last run refills the cleared cache";
    EXPECT_LT(check, insert);
}

// INV-16 — ANTS-6894
TEST(AuditDialogReviewFixes, FindingInAFolderGitIgnoresIsDropped) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    const QDir root(project.path());
    ASSERT_TRUE(root.mkpath(QStringLiteral(".ci-tools/cmake")));
    ASSERT_TRUE(root.mkpath(QStringLiteral("src")));
    for (const char *rel : {".ci-tools/cmake/key.pfx", "src/a.cpp"}) {
        QFile f(root.filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    }
    const auto finding = [](const QString &file) {
        Finding f;
        f.checkId = QStringLiteral("env_files");
        f.file = file;
        return f;
    };
    const QString key = QStringLiteral("./.ci-tools/cmake/key.pfx");
    Config cfg;
    QProcess git;
    git.setWorkingDirectory(project.path());
    git.start(QStringLiteral("git"), {QStringLiteral("init"), QStringLiteral("-q")});
    ASSERT_TRUE(git.waitForFinished(10000));
    ASSERT_EQ(git.exitCode(), 0);
    {
        // Before any ignore rule the folder is the project's, and is kept.
        AuditDialog dlg(project.path(), nullptr, &cfg);
        EXPECT_TRUE(dlg.keepsFindingForTest(finding(key)));
    }
    QFile ignore(root.filePath(QStringLiteral(".gitignore")));
    ASSERT_TRUE(ignore.open(QIODevice::WriteOnly));
    ignore.write(".ci-tools/\n");
    ignore.close();

    AuditDialog dlg(project.path(), nullptr, &cfg);
    EXPECT_FALSE(dlg.keepsFindingForTest(finding(key)))
        << "a finding in a folder git ignores was kept";
    EXPECT_FALSE(dlg.keepsFindingForTest(
        finding(root.filePath(QStringLiteral(".ci-tools/cmake/key.pfx")))))
        << "an absolute path into the ignored folder was kept";
    EXPECT_TRUE(dlg.keepsFindingForTest(finding(QStringLiteral("./src/a.cpp"))))
        << "a finding outside the ignored folder was dropped";
}

// INV-17 — ANTS-7162: the grep checks that look for a code construct judge
// where on the line the match sits; a check whose target is a literal (a
// secret) does not, or it would drop its own findings.
TEST(AuditDialogReviewFixes, CodeConstructChecksMatchInCodeOnly) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const char *rel : {"CMakeLists.txt", "a.cpp"}) {
        QFile f(QDir(project.path()).filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int main() { return 0; }\n");
    }
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QHash<QString, AuditCheck> byId;
    for (const AuditCheck &c : dlg.checksForTest()) byId.insert(c.id, c);
    for (const char *id : {"memory_patterns", "unsafe_c_funcs", "cmd_injection"}) {
        ASSERT_TRUE(byId.contains(QLatin1String(id))) << id << " not registered";
        EXPECT_TRUE(byId[QLatin1String(id)].matchInCodeOnly) << id;
        EXPECT_TRUE(byId[QLatin1String(id)].grepRegex.isValid()) << id;
    }
    ASSERT_TRUE(byId.contains(QStringLiteral("secrets_scan")));
    EXPECT_FALSE(byId[QStringLiteral("secrets_scan")].matchInCodeOnly);
    // The expression compiled from grep's pattern finds what grep finds, and
    // -i carries over.
    EXPECT_TRUE(byId[QStringLiteral("unsafe_c_funcs")].grepRegex
                    .match(QStringLiteral("strcpy(dst, src);")).hasMatch());
    EXPECT_TRUE(byId[QStringLiteral("memory_patterns")].grepRegex
                    .match(QStringLiteral("auto *p = new Foo();")).hasMatch());
    EXPECT_TRUE(byId[QStringLiteral("secrets_scan")].grepRegex.patternOptions()
                & QRegularExpression::CaseInsensitiveOption);
}

// INV-18 — ANTS-5848: the path words judge a hit's path, never its text, and
// the TODO and conflict-marker scans take no noise list at all.
TEST(AuditDialogReviewFixes, NoiseListSparesTodoAndConflictHits) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const char *rel : {"CMakeLists.txt", "a.cpp"}) {
        QFile f(QDir(project.path()).filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int main() { return 0; }\n");
    }
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QHash<QString, AuditCheck> byId;
    for (const AuditCheck &c : dlg.checksForTest()) byId.insert(c.id, c);
    ASSERT_TRUE(byId.contains(QStringLiteral("todo_scan")));
    ASSERT_TRUE(byId.contains(QStringLiteral("conflict_markers")));
    ASSERT_TRUE(byId.contains(QStringLiteral("unsafe_c_funcs")));
    const auto kept = [&](const char *id, const QString &line) {
        return !AuditEngine::applyFilter(line, byId[QLatin1String(id)].filter,
                                         project.path()).body.isEmpty();
    };
    EXPECT_TRUE(kept("todo_scan", QStringLiteral("./src/a.cpp:1:// TODO: fix")));
    EXPECT_TRUE(kept("todo_scan", QStringLiteral("./tests/a.cpp:1:// FIXME: x")));
    EXPECT_TRUE(kept("conflict_markers",
                     QStringLiteral("./tests/a.cpp:1:<<<<<<< HEAD")));
    EXPECT_TRUE(kept("unsafe_c_funcs",
                     QStringLiteral("./src/a.cpp:3: strcpy(sampleBuf, src);")));
    EXPECT_FALSE(kept("unsafe_c_funcs",
                      QStringLiteral("./tests/a.cpp:3: strcpy(dst, src);")));
}


// INV-19 — ANTS-5848: a stand-in value or a reserved host is still noise for
// the secret and URL scans; the same word elsewhere on the line is not.
TEST(AuditDialogReviewFixes, SecretAndUrlScansDropStandInsOnly) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const char *rel : {"CMakeLists.txt", "a.cpp"}) {
        QFile f(QDir(project.path()).filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int main() { return 0; }\n");
    }
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QHash<QString, AuditCheck> byId;
    for (const AuditCheck &c : dlg.checksForTest()) byId.insert(c.id, c);
    const auto kept = [&](const char *id, const QString &line) {
        return !AuditEngine::applyFilter(line, byId[QLatin1String(id)].filter,
                                         project.path()).body.isEmpty();
    };
    ASSERT_TRUE(byId.contains(QStringLiteral("secrets_scan")));
    ASSERT_TRUE(byId.contains(QStringLiteral("insecure_http")));
    for (const char *line : {
             "./src/a.cpp:1:password = \"dummy-password-0123456\"",
             "./src/a.cpp:1:api_key: 'sk_test_0123456789abcdef'",
             "./cfg.yaml:1:auth_token: mock-0123456789abcdef"})
        EXPECT_FALSE(kept("secrets_scan", QLatin1String(line))) << line;
    EXPECT_TRUE(kept("secrets_scan", QStringLiteral(
        "./src/a.cpp:1:password = \"q8Zr2LmN5vXw7Ty1\"; // used by the test")));
    EXPECT_TRUE(kept("secrets_scan", QStringLiteral(
        "./src/a.cpp:1:password = \"thelatestq8Zr2LmN5\"")));
    for (const char *host : {"example.org/x", "a.example.net", "db.test:80/",
                             "x.example", "y.invalid", "app.localhost"})
        EXPECT_FALSE(kept("insecure_http",
                          QStringLiteral("./a.json:1:\"http://%1\"").arg(QLatin1String(host))))
            << host;
    EXPECT_TRUE(kept("insecure_http",
                     QStringLiteral("./src/a.js:1:re.test(\"http://api.corp.io\")")));
}

// INV-20 — ANTS-5848: a path word counts only where a word of the path starts.
TEST(AuditDialogReviewFixes, PathWordsMatchOnlyWhereAWordStarts) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const char *rel : {"CMakeLists.txt", "a.cpp"}) {
        QFile f(QDir(project.path()).filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int main() { return 0; }\n");
    }
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QHash<QString, AuditCheck> byId;
    for (const AuditCheck &c : dlg.checksForTest()) byId.insert(c.id, c);
    const auto kept = [&](const char *id, const QString &line) {
        return !AuditEngine::applyFilter(line, byId[QLatin1String(id)].filter,
                                         project.path()).body.isEmpty();
    };
    ASSERT_TRUE(byId.contains(QStringLiteral("unsafe_c_funcs")));
    const auto hit = [&](const char *path) {
        return kept("unsafe_c_funcs",
                    QStringLiteral("./%1:3: strcpy(d, s);").arg(QLatin1String(path)));
    };
    for (const char *path : {"src/resampler.cpp", "src/attestation.cpp",
                             "src/latest.cpp"})
        EXPECT_TRUE(hit(path)) << path;
    for (const char *path : {"tests/a.cpp", "testing/a.cpp", "samples/a.cpp",
                             "src/test_foo.cpp", "src/FooTest.cpp"})
        EXPECT_FALSE(hit(path)) << path;
}

// INV-21 — ANTS-5848: an annotation on a line does not hide the hit on it.
TEST(AuditDialogReviewFixes, TodoAnnotationKeepsTheHit) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    for (const char *rel : {"CMakeLists.txt", "a.cpp"}) {
        QFile f(QDir(project.path()).filePath(QLatin1String(rel)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int main() { return 0; }\n");
    }
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QHash<QString, AuditCheck> byId;
    for (const AuditCheck &c : dlg.checksForTest()) byId.insert(c.id, c);
    const auto kept = [&](const char *id, const QString &line) {
        return !AuditEngine::applyFilter(line, byId[QLatin1String(id)].filter,
                                         project.path()).body.isEmpty();
    };
    ASSERT_TRUE(byId.contains(QStringLiteral("unsafe_c_funcs")));
    for (const char *tag : {"TODO:", "FIXME:"})
        EXPECT_TRUE(kept("unsafe_c_funcs",
            QStringLiteral("./src/a.cpp:3: strcpy(dst, src); // %1 bounds check")
                .arg(QLatin1String(tag)))) << tag;
}
