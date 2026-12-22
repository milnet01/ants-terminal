// Audit changed-lines scope and batch triage — see spec.md.
// ANTS-5084. Source-scrape of the AuditDialog sources.

#include <QString>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {

QString auditSource() {
    return QString::fromStdString(ants_test::slurpAuditDialog());
}

// Body of the function whose definition starts with `signature`; the first
// line that is exactly "}" closes it.
QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), start);
    if (end < 0) return QString();
    return src.mid(start, end - start);
}

}  // namespace

// INV-1
TEST(AuditScopeAndTriage, RunKeepsSetsForSinceBaseline) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("void AuditDialog::runAudit()"));
    ASSERT_FALSE(body.isEmpty()) << "runAudit not found";
    EXPECT_TRUE(body.contains(QStringLiteral("m_recentOnly || m_sinceBaseline")))
        << "a run clears the changed-line sets the Since baseline pill reads";
}

// INV-2
TEST(AuditScopeAndTriage, GitFailureIsReported) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("AuditDialog::RecentChangeSets AuditDialog::readRecentChangeSets("));
    ASSERT_FALSE(body.isEmpty()) << "readRecentChangeSets not found";
    EXPECT_TRUE(body.contains(QStringLiteral("out.error = runGit(")));
    EXPECT_TRUE(body.contains(QStringLiteral("QStringLiteral(\"hash-object\")")))
        << "a repository without HEAD~N gets no diff at all";
    // ProcessDrain::run stops a git that runs past its time.
    EXPECT_TRUE(body.contains(QStringLiteral("ProcessDrain::run(")))
        << "a timed-out git is left running";
    EXPECT_TRUE(body.contains(QStringLiteral("if (read.timedOut)")))
        << "a timed-out git reads as no changes";
}

// INV-3
TEST(AuditScopeAndTriage, FiltersStandDownOnError) {
    const QString src = auditSource();
    EXPECT_TRUE(src.contains(QStringLiteral(
        "if (m_recentOnly && m_recentScopeError.isEmpty() && !f.file.isEmpty())")));
    // One definition and one call, whatever the call's arguments are.
    const QString code = QString::fromStdString(
        ants_test::stripComments(src.toStdString()));
    EXPECT_EQ(code.count(QStringLiteral("visibleSinceBaseline(")) -
                  code.count(QStringLiteral("AuditDialog::visibleSinceBaseline(")),
              1)
        << "a Since baseline call site bypasses passesSinceBaselineFilter";
    const QString filter = functionBody(src,
        QStringLiteral("bool AuditDialog::passesSinceBaselineFilter("));
    ASSERT_FALSE(filter.isEmpty()) << "passesSinceBaselineFilter not found";
    const int errorBranch = filter.indexOf(
        QStringLiteral("if (!m_recentScopeError.isEmpty())"));
    ASSERT_GE(errorBranch, 0) << "the pill filters on changed lines it could not read";
    EXPECT_LT(errorBranch, filter.indexOf(QStringLiteral("visibleSinceBaseline(f,")));
    const QString request = functionBody(src,
        QStringLiteral("void AuditDialog::requestRecentChangeSets("));
    ASSERT_FALSE(request.isEmpty()) << "requestRecentChangeSets not found";
    EXPECT_TRUE(request.contains(
        QStringLiteral("m_recentScopeError = std::move(result->error)")))
        << "a failed git run's reason is dropped";
    const QString render = functionBody(src, QStringLiteral("void AuditDialog::renderResults()"));
    ASSERT_FALSE(render.isEmpty());
    EXPECT_TRUE(render.contains(QStringLiteral("Changed-lines filter off")));
}

// INV-4
TEST(AuditScopeAndTriage, BatchTriageIsBounded) {
    const QString src = auditSource();
    EXPECT_TRUE(src.contains(QStringLiteral("m_triageBatchQueue.append(")));
    const QString pump = functionBody(src, QStringLiteral("void AuditDialog::pumpTriageBatches()"));
    ASSERT_FALSE(pump.isEmpty()) << "pumpTriageBatches not found";
    EXPECT_TRUE(pump.contains(QStringLiteral("m_triageBatchesInFlight < kMaxTriageInFlight")));
    const QString batch = functionBody(src,
        QStringLiteral("void AuditDialog::requestAiTriageBatch("));
    ASSERT_FALSE(batch.isEmpty()) << "requestAiTriageBatch not found";
    EXPECT_FALSE(QString::fromStdString(ants_test::stripComments(batch.toStdString()))
                     .contains(QStringLiteral("QNetworkAccessManager")))
        << "each batch builds its own network manager";
    EXPECT_TRUE(batch.contains(QStringLiteral("postTriageRequest(")));
    EXPECT_FALSE(batch.contains(QStringLiteral("renderResults()")));
    // ANTS-6174 — the one triage POST builder uses the shared manager.
    const QString builder = functionBody(src,
        QStringLiteral("QNetworkReply *AuditDialog::postTriageRequest("));
    ASSERT_FALSE(builder.isEmpty()) << "postTriageRequest not found";
    EXPECT_TRUE(builder.contains(QStringLiteral("m_triageNam->post(")));
}

// INV-5
TEST(AuditScopeAndTriage, TriageRepliesAreCapped) {
    const QString src = auditSource();
    const QString single = functionBody(src,
        QStringLiteral("void AuditDialog::requestAiTriage(const QString"));
    const QString batch = functionBody(src,
        QStringLiteral("void AuditDialog::requestAiTriageBatch("));
    ASSERT_FALSE(single.isEmpty());
    ASSERT_FALSE(batch.isEmpty());
    // ANTS-6174 — both paths post through the one builder, which caps.
    const QString builder = functionBody(src,
        QStringLiteral("QNetworkReply *AuditDialog::postTriageRequest("));
    ASSERT_FALSE(builder.isEmpty());
    EXPECT_TRUE(single.contains(QStringLiteral("postTriageRequest(")));
    EXPECT_TRUE(batch.contains(QStringLiteral("postTriageRequest(")));
    EXPECT_TRUE(builder.contains(QStringLiteral("capTriageReply(reply)")));
    EXPECT_TRUE(src.contains(QStringLiteral("received > LlmClient::kMaxBytes")));
}
