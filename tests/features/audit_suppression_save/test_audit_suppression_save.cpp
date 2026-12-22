// Audit suppressions take effect only when saved, read fresh lines, and are
// honoured everywhere a finding is shown or counted — see spec.md. ANTS-5083,
// ANTS-6381..6384. Mostly a source-scrape of the AuditDialog sources.

#include <QString>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "auditengine.h"

namespace {

QString auditSource() {
    return QString::fromStdString(
        ants_test::stripComments(ants_test::slurpAuditDialog()));
}

QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int brace = src.indexOf(QChar('{'), start);
    if (brace < 0) return QString();
    int depth = 1;
    int i = brace + 1;
    while (i < src.size() && depth > 0) {
        if (src.at(i) == QChar('{')) ++depth;
        else if (src.at(i) == QChar('}')) --depth;
        ++i;
    }
    return src.mid(brace, i - brace);
}

}  // namespace

// INV-1
TEST(AuditSuppressionSave, RunClearsTheLineCache) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("void AuditDialog::runAudit()"));
    ASSERT_FALSE(body.isEmpty()) << "runAudit not found";
    EXPECT_TRUE(body.contains(QStringLiteral("m_fileLineCache.clear()")))
        << "a run reuses the last run's cached lines, missing new inline suppressions";
}

// INV-2
TEST(AuditSuppressionSave, UnsavedSuppressionDoesNotHide) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("bool AuditDialog::saveSuppression("));
    ASSERT_FALSE(body.isEmpty()) << "saveSuppression not found";
    EXPECT_TRUE(body.contains(QStringLiteral("&& sf.commit()")))
        << "the rewrite ignores QSaveFile::commit()";
    const int guard = body.indexOf(QStringLiteral("if (!saved)"));
    const int insert = body.indexOf(QStringLiteral("m_suppressedKeys.insert(dedupKey)"));
    ASSERT_GE(guard, 0) << "saveSuppression never checks whether the save worked";
    ASSERT_GE(insert, 0);
    EXPECT_LT(guard, insert)
        << "the key is marked suppressed before checking the save";
}

// INV-3 — ANTS-6381
TEST(AuditSuppressionSave, ClaudeExportSkipsSuppressedFindings) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("QString AuditDialog::claudeReviewHandoff() const"));
    ASSERT_FALSE(body.isEmpty()) << "claudeReviewHandoff not found";
    EXPECT_TRUE(body.contains(QStringLiteral("isSuppressed(f)")))
        << "the Review-with-Claude export hands over suppressed findings";
}

// INV-4 — ANTS-6382
TEST(AuditSuppressionSave, LineAboveMarkersReachTheMatcher) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("bool AuditDialog::inlineSuppressed(const Finding &f) const"));
    ASSERT_FALSE(body.isEmpty()) << "inlineSuppressed not found";
    EXPECT_TRUE(body.contains(QStringLiteral("AuditEngine::lineAboveSuppresses(")))
        << "inlineSuppressed no longer asks lineAboveSuppresses about line N-1";

    using AuditEngine::lineAboveSuppresses;
    EXPECT_TRUE(lineAboveSuppresses(QStringLiteral("// cppcheck-suppress nullPointer"),
                                    QStringLiteral("cppcheck-suppress nullPointer"),
                                    QStringLiteral("nullpointer")));
    EXPECT_TRUE(lineAboveSuppresses(QStringLiteral("    # nosemgrep"),
                                    QStringLiteral("nosemgrep"),
                                    QStringLiteral("any-rule")));
    EXPECT_TRUE(lineAboveSuppresses(QStringLiteral("x(); // NOLINTNEXTLINE"),
                                    QStringLiteral("NOLINTNEXTLINE"),
                                    QStringLiteral("any-rule")))
        << "a next-line marker counts wherever its comment sits";
}

// INV-8 — ANTS-6400: a trailing cppcheck-suppress or nosemgrep covers its
// own line only, so it says nothing about the line below.
TEST(AuditSuppressionSave, TrailingLineAboveMarkerDoesNotReachTheNextLine) {
    using AuditEngine::lineAboveSuppresses;
    EXPECT_FALSE(lineAboveSuppresses(QStringLiteral("foo(); // nosemgrep"),
                                     QStringLiteral("nosemgrep"),
                                     QStringLiteral("any-rule")))
        << "a trailing nosemgrep hid the next line's finding";
    EXPECT_FALSE(lineAboveSuppresses(QStringLiteral("int *p = q; // cppcheck-suppress nullPointer"),
                                     QStringLiteral("cppcheck-suppress nullPointer"),
                                     QStringLiteral("nullpointer")))
        << "a trailing cppcheck-suppress hid the next line's finding";
}

// INV-5 — ANTS-6383: suppressed findings take no slot under the cap.
TEST(AuditSuppressionSave, SuppressedFindingsDoNotCountAgainstTheCap) {
    CheckResult r;
    for (int i = 0; i < 9; ++i) {
        Finding f;
        f.line = i + 1;
        f.dedupKey = QString::number(i);
        f.suppressed = (i % 2 == 0);   // 5 suppressed, 4 shown
        r.findings.append(f);
    }
    AuditEngine::capFindings(r, 3);
    int shown = 0, hidden = 0;
    for (const Finding &f : r.findings) (f.suppressed ? hidden : shown)++;
    EXPECT_EQ(shown, 3);
    EXPECT_EQ(r.omittedCount, 1) << "suppressed findings were counted as omitted";
    EXPECT_EQ(hidden, 5) << "suppressed findings must stay for the SARIF export";
}

// INV-5 — ANTS-6383: the noise floor counts findings hidden this run.
TEST(AuditSuppressionSave, NoiseFloorCountsThisRunsSuppressions) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("void AuditDialog::renderResults()"));
    ASSERT_FALSE(body.isEmpty()) << "renderResults not found";
    // renderResults' counts come from countFindings, over this run's findings.
    const QString counts = functionBody(auditSource(),
        QStringLiteral("AuditDialog::SummaryCounts AuditDialog::countFindings() const"));
    ASSERT_FALSE(counts.isEmpty()) << "countFindings not found";
    EXPECT_TRUE(counts.contains(QStringLiteral("if (ff.suppressed) { ++c.suppressed; continue; }")))
        << "the suppressed count is not the findings this run hid";
    EXPECT_FALSE(counts.contains(QStringLiteral("m_suppressedKeys")));
    const QString floor = functionBody(auditSource(),
        QStringLiteral("QString AuditDialog::noiseFloorLineHtml("));
    ASSERT_FALSE(floor.isEmpty()) << "noiseFloorLineHtml not found";
    EXPECT_TRUE(floor.contains(QStringLiteral("c.total + c.suppressed")));
    EXPECT_FALSE(floor.contains(QStringLiteral("m_suppressedKeys")))
        << "the noise floor counts keys in .audit_suppress, not findings it hid";
}

// INV-6 — ANTS-6384
TEST(AuditSuppressionSave, FailedSaveStopsTheCaller) {
    const QString src = auditSource();
    EXPECT_TRUE(src.contains(QStringLiteral("bool AuditDialog::saveSuppression(")))
        << "saveSuppression cannot tell its caller the save failed";
    const QString caller = functionBody(src,
        QStringLiteral("void AuditDialog::onResultAnchorClicked("));
    ASSERT_FALSE(caller.isEmpty()) << "onResultAnchorClicked not found";
    const int stop = caller.indexOf(
        QStringLiteral("if (!saveSuppression(key, ruleId, reason)) return;"));
    const int learned = caller.indexOf(QStringLiteral("ants::auditfp::appendEntry("));
    ASSERT_GE(stop, 0) << "the caller reports Suppressed after a failed save";
    ASSERT_GE(learned, 0);
    EXPECT_LT(stop, learned) << "a failed save still records a learned false positive";
}

// INV-2 — both write paths check what they wrote.
TEST(AuditSuppressionSave, BothSavePathsCheckTheirWrites) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("bool AuditDialog::saveSuppression("));
    ASSERT_FALSE(body.isEmpty()) << "saveSuppression not found";
    EXPECT_TRUE(body.contains(QStringLiteral("saved = sf.write(body) == body.size() && sf.commit()")))
        << "the rewrite ignores a short write";
    EXPECT_TRUE(body.contains(QStringLiteral("f.write(line) == line.size() && f.flush()")))
        << "the append ignores a short write or a failed flush";
}

// INV-3 — the export's totals come from what is left after suppression.
TEST(AuditSuppressionSave, ClaudeExportCountsOnlyWhatItShows) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("QString AuditDialog::claudeReviewHandoff() const"));
    ASSERT_FALSE(body.isEmpty()) << "claudeReviewHandoff not found";
    EXPECT_TRUE(body.contains(QStringLiteral("shown.size() + r.omittedCount")))
        << "a check's total counts suppressed findings";
    const int tag = body.indexOf(QStringLiteral("int corroborated = 0;"));
    ASSERT_GE(tag, 0);
    EXPECT_TRUE(body.mid(tag, body.indexOf(QStringLiteral("corroTag ="), tag) - tag)
                    .contains(QStringLiteral(": shown)")))
        << "the corroborated tag counts suppressed findings";
}

// INV-7 — ANTS-6385: a baseline in another format is not read as v2.
TEST(AuditSuppressionSave, OldBaselineIsNotReadAsCurrent) {
    const QString body = functionBody(auditSource(),
        QStringLiteral("void AuditDialog::loadBaseline()"));
    ASSERT_FALSE(body.isEmpty()) << "loadBaseline not found";
    const int version = body.indexOf(QStringLiteral("value(\"version\")"));
    const int insert = body.indexOf(QStringLiteral("m_baselineFingerprints.insert("));
    ASSERT_GE(version, 0) << "loadBaseline never checks the baseline's version";
    ASSERT_GE(insert, 0);
    EXPECT_LT(version, insert) << "the version is checked after the keys are loaded";
    EXPECT_TRUE(body.contains(QStringLiteral("setFullText(outdatedBaselineText())")))
        << "an ignored old baseline is not reported";
    const QString text = functionBody(auditSource(),
        QStringLiteral("QString AuditDialog::outdatedBaselineText()"));
    EXPECT_TRUE(text.contains(QStringLiteral("save a new one")));
}
