// ANTS-7412 — the audit dialog keeps one copy of each shared step.
// Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>
#include "../../_support/testfiles.h"

#ifndef SRC_AUDITDIALOG_H_PATH
#error "SRC_AUDITDIALOG_H_PATH compile definition required"
#endif

namespace {

const std::string &src() {
    static const std::string s = ants_test::stripComments(ants_test::slurpAuditDialog());
    return s;
}

std::string body(const char *signature) {
    return ants_test::slurpFunctionBody(src(), signature);
}

}  // namespace

// INV-1
TEST(AuditdialogSharedHelpers, NoDeadClassifier) {
    EXPECT_FALSE(ants_test::contains(src(), "lineIsCode"));
    EXPECT_FALSE(ants_test::contains(ants_test::slurpFile(SRC_AUDITDIALOG_H_PATH), "lineIsCode"));
}

// INV-2
TEST(AuditdialogSharedHelpers, OneAiGateAndDefaultModel) {
    EXPECT_EQ(ants_test::countOccurrences(src(), "cfg.aiEnabled()"), 1u)
        << "an AI on/off test is written out again beside aiConfigured";
    EXPECT_EQ(ants_test::countOccurrences(src(), "\"gpt-4o-mini\""), 1u);
    const std::string one = body("void AuditDialog::requestAiTriage(");
    ASSERT_FALSE(one.empty());
    EXPECT_TRUE(ants_test::contains(one, "aiConfigured(cfg)"));
    EXPECT_TRUE(ants_test::contains(one, "aiModelOrDefault(cfg)"));
}

// INV-4
TEST(AuditdialogSharedHelpers, OneSeverityColourTable) {
    QString s = QString::fromStdString(src()).toLower();
    EXPECT_EQ(s.count(QStringLiteral("#8b0000")), 1)
        << "the severity colours are typed out again beside severityColor";
    EXPECT_FALSE(ants_test::contains(src(), "const char *color;")) << "the filter pills carry their own colours";
}

// INV-5
TEST(AuditdialogSharedHelpers, OneConfidenceBand) {
    for (const char *band : {"confidence >= 70", "confidence < 70", "confidence >= 40",
                             "confidence < 40"})
        EXPECT_FALSE(ants_test::contains(src(), band)) << band << " is written out again";
    EXPECT_TRUE(ants_test::contains(src(), "{{CONF_HIGH}}"));
}

// INV-6 — ANTS-5855: line 0 is no line, so no renderer prints file:0.
TEST(AuditdialogSharedHelpers, OneHasALineTest) {
    EXPECT_FALSE(ants_test::contains(src(), "line >= 0"));
    EXPECT_EQ(ants_test::countOccurrences(src(), ".line > 0"), 1u)
        << "only the HTML export's script tests a line by itself";
    EXPECT_GE(ants_test::countOccurrences(src(), "findingHasLine("), 4u);
}

// INV-7
TEST(AuditdialogSharedHelpers, OneSourceExtensionList) {
    EXPECT_EQ(ants_test::countOccurrences(src(), "const QStringList &kSourceExtensions() {"), 1u);
    EXPECT_TRUE(ants_test::contains(src(), "includes = grepIncludes(kSourceExtensions())"));
    EXPECT_GE(ants_test::countOccurrences(src(), "findNames(kSourceExtensions())"), 3u)
        << "line_stats, long_files and encoding_check keep their own lists";
    const std::string dup = ants_test::regionBetween(src(), "\"dup_files\"", "CheckType::CodeSmell");
    ASSERT_FALSE(dup.empty());
    EXPECT_EQ(ants_test::countOccurrences(dup, "kDupExts"), 2u)
        << "dup_files' git filter and find fallback read different lists";
    EXPECT_FALSE(ants_test::contains(dup, "-name '*.cpp'"));
}

// INV-3
TEST(AuditdialogSharedHelpers, OneSendConfirmation) {
    for (const char *sig : {"void AuditDialog::requestAiTriage(",
                            "void AuditDialog::onBatchTriageClicked(",
                            "void AuditDialog::onDebtTriageClicked("}) {
        const std::string b = body(sig);
        ASSERT_FALSE(b.empty()) << sig;
        EXPECT_TRUE(ants_test::contains(b, "confirmAiSend(this,")) << sig;
        EXPECT_FALSE(ants_test::contains(b, "QMessageBox::question(")) << sig << " asks by itself";
    }
}
