// Feature-conformance test for spec.md — ANTS-4444.
//
// Source-scrape, like its sibling audit_dedup_96bit: the filters live on
// AuditDialog, a QWidget whose suppression state is private, and the
// behaviour under test is which lookup each render path performs. Widening
// that state for a test would make an implementation detail a contract.
//
// INV-4 is not padding. The bulk edit that implements INV-3 also rewrites
// the parse-time cache line, which must NOT change — that mistake was made
// and caught while writing this fix, along with a self-recursive call the
// same edit produced.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#include <string>

#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

using ants_test::contains;

// The body of the Finding overload, bounded by the next function so an
// assertion about it cannot be met by a match elsewhere in the file.
std::string findingOverloadBody(const std::string &cpp) {
    const auto start = cpp.find("bool AuditDialog::isSuppressed(const Finding &f) const {");
    if (start == std::string::npos) return {};
    const auto end = cpp.find("bool AuditDialog::isKeySuppressed(", start);
    if (end == std::string::npos) return {};
    return cpp.substr(start, end - start);
}

size_t countOccurrences(const std::string &hay, const std::string &needle) {
    size_t n = 0;
    size_t p = hay.find(needle);
    while (p != std::string::npos) {
        ++n;
        p = hay.find(needle, p + needle.size());
    }
    return n;
}

}  // namespace

TEST(AuditLearnedFpFiltering, Ants4444LedgerIsConsulted) {
    expect_reset();
    const std::string cpp = ants_test::slurpAuditDialog();
    ASSERT_FALSE(cpp.empty()) << "auditdialog.cpp not readable";

    const std::string body = findingOverloadBody(cpp);
    ASSERT_FALSE(body.empty())
        << "INV-1: isSuppressed(const Finding &) not found";

    // INV-1 — the ledger is actually consulted.
    expect(contains(body, "m_learnedFps.hides("),
           "INV-1: isSuppressed reads the learned-FP ledger");

    // INV-2 — one definition of "suppressed by key".
    expect(contains(body, "isKeySuppressed(f)"),
           "INV-2: it delegates to the key lookup rather than repeating it");

    EXPECT_EQ(0, expect_failures());
}

TEST(AuditLearnedFpFiltering, Inv3FiltersTakeTheWholeFinding) {
    expect_reset();
    const std::string cpp = ants_test::slurpAuditDialog();
    ASSERT_FALSE(cpp.empty()) << "auditdialog.cpp not readable";

    // INV-3 — no render/export filter may ask the key lookup alone. That is
    // exactly what made the ledger invisible to every user-facing path.
    expect(!contains(cpp, "if (isKeySuppressed("),
           "INV-3: no filter asks isKeySuppressed; the ledger would be "
           "invisible to it");
    expect(countOccurrences(cpp, "if (isSuppressed(f))") >= 3,
           "INV-3: the export paths filter on the whole Finding");
    // ANTS-7312 — the render's counts and rows take it once per finding,
    // through findingFilter(f).
    expect(contains(cpp, "ff.suppressed = isSuppressed(f);"),
           "INV-3: findingFilter does not filter on the whole Finding");
    for (const char *fn : {"bool AuditDialog::isFindingVisible(",
                           "AuditDialog::SummaryCounts AuditDialog::countFindings(",
                           "QString AuditDialog::noiseFloorLineHtml("})
        expect(contains(ants_test::slurpFunctionBody(cpp, fn), "findingFilter(f)"),
               "INV-3: a render path filters without findingFilter");
    // ANTS-6191 — the results rows, Fold actionable and Triage visible take
    // that filter through one isFindingVisible(f).
    expect(countOccurrences(cpp, "if (!isFindingVisible(f)) continue;") >= 3,
           "INV-3: a visible-findings path filters without isFindingVisible");

    // INV-4 — but the parse-time cache keeps the key form. It runs BEFORE
    // applyLearnedFpSuppressions, so isSuppressed would hash for
    // nothing there.
    expect(contains(cpp, "f.suppressed = isKeySuppressed(f);"),
           "INV-4: the parse-time cache still primes from the key set");
    // INV-7 — the code is read with the scan, before anything asks about it.
    expect(contains(cpp, "f.context = m_learnedFps.contextAt(f.file, f.line);\n"
                         "        f.suppressed = isKeySuppressed(f);"),
           "INV-7: a parsed finding keeps the code the scan saw");

    EXPECT_EQ(0, expect_failures());
}
