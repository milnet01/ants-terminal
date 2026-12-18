// ANTS-7413 — the audit catalogue reads as one function per family.
// Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

const std::string &src() {
    static const std::string s = ants_test::slurpAuditDialog();
    return s;
}

}  // namespace

// INV-1
TEST(AuditCatalogueFamilies, PopulateChecksOnlyCallsFamilies) {
    const std::string body =
        ants_test::slurpFunctionBody(src(), "void AuditDialog::populateChecks(");
    ASSERT_FALSE(body.empty());
    EXPECT_EQ(body.find("m_checks"), std::string::npos);
    EXPECT_EQ(body.find("addGrepCheck"), std::string::npos);
    const char *order[] = {"addGeneralChecks();", "addCoverageLaneChecks();",
                           "addProjectHygieneChecks();", "addSecurityChecks();",
                           "addGitChecks();", "addCppChecks();", "addQtChecks();",
                           "addScannerChecks();", "addLanguageChecks();"};
    std::size_t prev = 0;
    for (const char *call : order) {
        const std::size_t at = body.find(call);
        ASSERT_NE(at, std::string::npos) << call;
        EXPECT_GT(at, prev) << call << " is out of order";
        prev = at;
    }
}

// INV-2
TEST(AuditCatalogueFamilies, EveryHandBuiltCheckLabelsItsFlags) {
    const std::string catalogue = ants_test::regionBetween(
        src(), "void AuditDialog::populateChecks(", "pragma GCC diagnostic pop");
    const std::size_t appends = ants_test::countOccurrences(catalogue, "m_checks.append({");
    ASSERT_GT(appends, 0u);
    for (const char *label : {"/*autoSelect=*/", "/*available=*/", "/*toggle=*/nullptr"})
        EXPECT_EQ(ants_test::countOccurrences(catalogue, label), appends) << label;
}

// INV-3
TEST(AuditCatalogueFamilies, PathFilterNamedForWhatItDrops) {
    EXPECT_EQ(src().find("isGeneratedFile"), std::string::npos);
    EXPECT_NE(src().find("bool AuditDialog::isGeneratedOrAuditArtifact("), std::string::npos);
    EXPECT_EQ(src().find("/tests/audit_fixtures/"), std::string::npos)
        << "a second test the /audit_fixtures/ segment already covers";
}
