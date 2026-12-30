// The status bar's model suggestion chip: its off switch, its tooltip and the
// setting that tunes it. Source-grep; see spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <string>

#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif
#ifndef SRC_CONFIG_CPP_PATH
#error "SRC_CONFIG_CPP_PATH compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif

namespace {

std::string between(const std::string &src, const std::string &begin,
                    const std::string &end) {
    const auto b = src.find(begin);
    if (b == std::string::npos) return {};
    const auto e = src.find(end, b + begin.size());
    if (e == std::string::npos) return {};
    return src.substr(b, e - b);
}

std::string refreshBody() {
    return ants_test::slurpFunctionBody(
        ants_test::slurpClaudeStatusWidgets(),
        "void ClaudeStatusBarController::refreshModelChip()");
}

}  // namespace

// INV-1 (ANTS-5754) — the chip has its own off switch, read before any
// scoring work.
TEST(ModelSuggestionChip, Inv1HasOwnOffSwitch) {
    const std::string cfg = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
    const std::string getter = between(
        cfg, "bool Config::claudeModelSuggestionChipEnabled() const", "}");
    ASSERT_FALSE(getter.empty())
        << "Config::claudeModelSuggestionChipEnabled() not found";
    EXPECT_NE(getter.find("\"claude.model_suggestion_chip_enabled\""),
              std::string::npos)
        << "getter must read claude.model_suggestion_chip_enabled";
    EXPECT_NE(getter.find("toBool(true)"), std::string::npos)
        << "the chip must stay on by default";

    const std::string body = refreshBody();
    ASSERT_FALSE(body.empty()) << "refreshModelChip body not found";
    const auto gatePos = body.find("claudeModelSuggestionChipEnabled()");
    const auto scorePos = body.find("ModelRecommender::score(");
    ASSERT_NE(gatePos, std::string::npos)
        << "refreshModelChip must read claudeModelSuggestionChipEnabled()";
    ASSERT_NE(scorePos, std::string::npos);
    EXPECT_LT(gatePos, scorePos)
        << "the off switch must be read before ModelRecommender::score";

    const std::string dlg = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    // ANTS-7404 — one generalChecks() row loads, saves and restores it.
    EXPECT_NE(dlg.find("{&D::m_claudeModelSuggestionChip, &C::claudeModelSuggestionChipEnabled,"),
              std::string::npos)
        << "Settings must load the setting";
    EXPECT_NE(dlg.find("&C::setClaudeModelSuggestionChipEnabled}"), std::string::npos)
        << "Settings must save the setting";
}

// INV-2 — whoever offers the switch says what it costs.
TEST(ModelSuggestionChip, Inv2TooltipSaysWhatASwitchCosts) {
    const std::string body = refreshBody();
    const std::string tip = ants_test::regionBetween(
        body, "setProperty(kRecommendTipProp,", ".arg(");
    ASSERT_FALSE(tip.empty()) << "the recommendation tooltip is gone";
    EXPECT_NE(tip.find("Click to send /model %3"), std::string::npos);
    EXPECT_NE(tip.find("re-reads the whole conversation"), std::string::npos);
    EXPECT_NE(tip.find("right after /clear"), std::string::npos);
}

// INV-3 — the home-model list is greyed with the suggestions it tunes.
TEST(ModelSuggestionChip, Inv3HomeModelGreyedWithTheChip) {
    const std::string dlg = ants_test::squashWhitespace(
        ants_test::stripComments(ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH)));
    EXPECT_NE(dlg.find("connect(m_claudeModelSuggestionChip, &QCheckBox::toggled, "
                       "m_claudeAutoModelHomeTier, &QWidget::setEnabled);"),
              std::string::npos)
        << "the checkbox must grey and ungrey the list";
    EXPECT_NE(dlg.find("m_claudeAutoModelHomeTier->setEnabled("
                       "m_claudeModelSuggestionChip->isChecked());"),
              std::string::npos)
        << "the list must match the checkbox when the dialog opens";
}
