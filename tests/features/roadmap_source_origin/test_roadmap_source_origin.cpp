// ANTS-8038 — the one reading of what a `Source:` says about a review.
// Contract: spec.md beside this file.

#include "roadmapparse.h"

#include <gtest/gtest.h>

#include <QString>

using RoadmapParse::correctedSource;
using RoadmapParse::SourceOrigin;
using RoadmapParse::sourceOrigin;

namespace {

SourceOrigin originOf(const char *source) {
    return sourceOrigin(QString::fromUtf8(source));
}

}  // namespace

TEST(RoadmapSourceOrigin, Inv1CanonicalNames) {
    for (const char *name : {"review-code", "review-readability", "review-tests",
                             "review-contract", "review-contract-set", "review-skill",
                             "review-agent-rules", "review-readme", "review-ledger",
                             "check-code", "check-dependencies", "check-doc-facts",
                             "verify-delivery", "verify-instructions", "debt-sweep",
                             "code-review", "security-review", "review-external-gemini"}) {
        for (const char *tail : {"", "-2026-12-23", " 2026-12-23 (LD12)", ", lane parser",
                                 ": lane parser", "+user-request"}) {
            const std::string source = std::string(name) + tail;
            const SourceOrigin o = originOf(source.c_str());
            EXPECT_TRUE(o.fromReview) << source;
            EXPECT_EQ(o.canonical, QString::fromUtf8(name)) << source;
            EXPECT_FALSE(o.exactAlias) << source;
            EXPECT_FALSE(o.unrecognised) << source;
        }
    }
    // Without a name after it, the prefix names no outside reviewer.
    const SourceOrigin bare = originOf("review-external-2026-12-23");
    EXPECT_TRUE(bare.canonical.isEmpty()) << bare.canonical.toStdString();
    EXPECT_TRUE(bare.unrecognised);
}

TEST(RoadmapSourceOrigin, Inv2ExactOldSpellings) {
    const struct { const char *old, *now; } kAliases[] = {
        {"indie-review", "review-code"},       {"code-quality-review", "review-code"},
        {"codebase-review", "review-code"},    {"review-codebase", "review-code"},
        {"cold-eyes", "review-contract"},      {"audit", "check-code"},
        {"test-audit", "review-tests"},        {"review-test", "review-tests"},
        {"test-review", "review-tests"},       {"readability-review", "review-readability"},
    };
    for (const auto &a : kAliases) {
        for (const char *tail : {"", "-2026-05-13", " 2026-05-13"}) {
            const std::string source = std::string(a.old) + tail;
            const SourceOrigin o = originOf(source.c_str());
            EXPECT_TRUE(o.fromReview) << source;
            EXPECT_TRUE(o.exactAlias) << source;
            EXPECT_FALSE(o.unrecognised) << source;
            EXPECT_EQ(o.canonical, QString::fromUtf8(a.now)) << source;
        }
    }
    EXPECT_TRUE(originOf("Indie-Review-2026-05-13").exactAlias) << "case never decides";
}

TEST(RoadmapSourceOrigin, Inv3ReviewNamesAWriteKeeps) {
    for (const char *source :
         {"full-review-2026-09-14", "review 2026-09-14", "code-audit-2026-01-02",
          "full-audit", "cold-sweep-2026-01-02", "cold-read", "cold-review", "review-full",
          "review-document", "doc-review-2026-04-15", "optimise-refactor", "close-findings",
          "self-audit", "session-audit", "design-review", "peer-review",
          "ut-ants-review-2026-08-01", "review-code-perf-2026-10-01", "indie-review-8",
          "check-code-sweep-2026-09-01", "review-skill-run"}) {
        const SourceOrigin o = originOf(source);
        EXPECT_TRUE(o.fromReview) << source;
        EXPECT_FALSE(o.exactAlias) << source;
        EXPECT_TRUE(o.unrecognised) << source;
    }
    EXPECT_EQ(originOf("indie-review-8").canonical, QStringLiteral("review-code"));
    EXPECT_EQ(originOf("check-code-sweep-2026-09-01").canonical, QStringLiteral("check-code"));
    EXPECT_EQ(originOf("review-contract-set-two").canonical,
              QStringLiteral("review-contract-set"));
}

TEST(RoadmapSourceOrigin, Inv4EverythingElse) {
    for (const char *source :
         {"", "planned", "close-phase", "cross-session-report-2026-10-01", "skill-feedback",
          "claude-config", "self-found", "in-session", "user", "user-request-2026-09-14",
          "user-report (after a full-review)", "regression", "static-analysis",
          "warning-sweep", "upstream-review-2026-01-01", "external-CVE-2026-1234",
          "auditor-tooling-2026-05-13", "debt", "reviewer-notes"}) {
        const SourceOrigin o = originOf(source);
        EXPECT_FALSE(o.fromReview) << source;
        EXPECT_FALSE(o.exactAlias) << source;
        EXPECT_FALSE(o.unrecognised) << source;
        EXPECT_TRUE(o.canonical.isEmpty()) << source;
    }
    for (const char *source : {"review-debt-2026-10-01", "release-audit", "design-reviews-7"}) {
        EXPECT_FALSE(originOf(source).fromReview) << source;
        EXPECT_TRUE(originOf(source).unrecognised) << source;
    }
}

TEST(RoadmapSourceOrigin, Inv5CorrectionKeepsDateAndTail) {
    const struct { const char *from, *to; } kCases[] = {
        {"indie-review-2026-05-13", "review-code-2026-05-13"},
        {"Cold-Eyes 2026-05-13, loop 3", "review-contract 2026-05-13, loop 3"},
        {"audit", "check-code"},
        {"test-audit (indie-review)", "review-tests (indie-review)"},
        {"indie-review-8", "indie-review-8"},
        {"review-code-2026-12-23", "review-code-2026-12-23"},
        {"user-request (indie-review)", "user-request (indie-review)"},
    };
    for (const auto &c : kCases)
        EXPECT_EQ(correctedSource(QString::fromUtf8(c.from)), QString::fromUtf8(c.to));
}
