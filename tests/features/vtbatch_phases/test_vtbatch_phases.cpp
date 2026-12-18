// ANTS-7408 — onVtBatch runs its work as named phases in a stated order.
// Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

const std::string &source() {
    static const std::string src = ants_test::stripComments(
        ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/terminalwidget.cpp"));
    return src;
}

std::string body(const char *signature) {
    return ants_test::slurpFunctionBody(source(), signature);
}

}  // namespace

// INV-1
TEST(VtBatchPhases, PhasesRunInOrder) {
    const std::string vt = body("void TerminalWidget::onVtBatch(");
    ASSERT_FALSE(vt.empty());
    std::size_t last = 0;
    for (const char *call : {"beginBatch(batch)", "applyBatchActions(batch)",
                             "anchorScrollToBatch(start)", "releaseSyncOutput(start)",
                             "recordBatchOutput(batch)", "noteBatchOutput()",
                             "\"drainAck\""}) {
        const std::size_t at = vt.find(call, last);
        EXPECT_NE(at, std::string::npos) << call << " is missing or out of order";
        if (at != std::string::npos) last = at;
    }
}

// INV-2
TEST(VtBatchPhases, EachPhaseOwnsItsStep) {
    const struct { const char *owner; const char *step; } rows[] = {
        {"void TerminalWidget::applyBatchActions(", "processAction("},
        {"TerminalWidget::BatchStart TerminalWidget::beginBatch(", "captureScreenSnapshot()"},
        {"void TerminalWidget::releaseSyncOutput(", "harvestOutputDamage("},
    };
    for (const auto &r : rows) {
        const std::string owner = body(r.owner);
        ASSERT_FALSE(owner.empty()) << r.owner;
        EXPECT_NE(owner.find(r.step), std::string::npos) << r.owner << " lacks " << r.step;
        EXPECT_EQ(body("void TerminalWidget::onVtBatch(").find(r.step), std::string::npos)
            << "onVtBatch does " << r.step << " itself";
    }
}
