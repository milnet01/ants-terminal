// Feature-conformance test for spec.md —
//
// Source-grep portion only. The runtime portion would require
// constructing a SettingsDialog (QDialog subclass), which pulls in
// most of the Qt6::Widgets stack. The dependency-gating logic is
// trivial QCheckBox::toggled wiring; the regression class we want
// to catch is "someone deletes the connect() or the syncXxx()
// call". Source-grep covers that.

#include "../../_support/expect.h"

#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

TEST(SettingsDependencyGating, I1I4AiTabFollowsMaster) {
    expect_reset();
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH));
    // Each gate is checked inside its own sync lambda, each master's toggled
    // signal must drive that lambda, and the one-shot call follows it.
    auto lambdaBody = [&src](const char *head) {
        return ants_test::regionBetween(src, head, "};");
    };
    auto wired = [&src](const char *connectRe, const char *syncCall) {
        ants_test::SrcMatch m;
        return ants_test::srcFirst(src, connectRe, &m)
               && src.find(syncCall, m.pos + m.len) != std::string::npos;
    };
    // I1 and I4 — AI tab.
    const std::string ai = lambdaBody("auto syncAi = [this]()");
    expect(contains(ai, "const bool on = m_aiEnabled->isChecked();"),
           "I1/ai-follows-master-both-ways");
    expect(contains(ai, "m_aiEndpoint->setEnabled(on)"), "I1/ai-endpoint-gated");
    expect(contains(ai, "m_aiApiKey->setEnabled(on)"), "I1/ai-apikey-gated");
    expect(contains(ai, "m_aiModel->setEnabled(on)"), "I1/ai-model-gated");
    expect(contains(ai, "m_aiContextLines->setEnabled(on)"),
           "I1/ai-context-lines-gated");
    expect(wired(R"(connect\(\s*m_aiEnabled\s*,\s*&QCheckBox::toggled\s*,\s*this\s*,\s*syncAi\s*\))",
                 "syncAi();"),
           "I1/ai-toggled-connect-and-I4-initial-sync");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsDependencyGating, I2I4AutoColorFollowsMaster) {
    expect_reset();
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH));
    // Each gate is checked inside its own sync lambda, each master's toggled
    // signal must drive that lambda, and the one-shot call follows it.
    auto lambdaBody = [&src](const char *head) {
        return ants_test::regionBetween(src, head, "};");
    };
    auto wired = [&src](const char *connectRe, const char *syncCall) {
        ants_test::SrcMatch m;
        return ants_test::srcFirst(src, connectRe, &m)
               && src.find(syncCall, m.pos + m.len) != std::string::npos;
    };
    // I2 and I4 — Auto color scheme.
    const std::string color = lambdaBody("auto syncAutoColor = [this]()");
    expect(contains(color, "const bool on = m_autoColorScheme->isChecked();"),
           "I2/autocolor-follows-master-both-ways");
    expect(contains(color, "m_darkThemeCombo->setEnabled(on)"),
           "I2/dark-combo-gated");
    expect(contains(color, "m_lightThemeCombo->setEnabled(on)"),
           "I2/light-combo-gated");
    expect(contains(color, "m_themeCombo->setEnabled(!systemDecides)"),
           "I2/main-theme-combo-greyed-while-the-system-decides");
    expect(contains(color, "m_themeNote->setVisible(systemDecides)"),
           "I2/settings-says-why-the-theme-is-greyed");
    expect(wired(R"(connect\(\s*m_autoColorScheme\s*,\s*&QCheckBox::toggled\s*,\s*this\s*,\s*syncAutoColor\s*\))",
                 "syncAutoColor();"),
           "I2/autocolor-toggled-connect-and-I4-initial-sync");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsDependencyGating, I3I4QuakeModeFollowsMaster) {
    expect_reset();
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH));
    // Each gate is checked inside its own sync lambda, each master's toggled
    // signal must drive that lambda, and the one-shot call follows it.
    auto lambdaBody = [&src](const char *head) {
        return ants_test::regionBetween(src, head, "};");
    };
    auto wired = [&src](const char *connectRe, const char *syncCall) {
        ants_test::SrcMatch m;
        return ants_test::srcFirst(src, connectRe, &m)
               && src.find(syncCall, m.pos + m.len) != std::string::npos;
    };
    // I3 and I4 — Quake mode.
    const std::string quake =
        lambdaBody("auto syncQuake = [this, portalStatus]()");
    expect(contains(quake, "const bool on = m_quakeMode->isChecked();"),
           "I3/quake-follows-master-both-ways");
    expect(contains(quake, "m_quakeHotkey->setEnabled(on)"),
           "I3/quake-hotkey-gated");
    expect(contains(quake, "portalStatus->setEnabled(on)"),
           "I3/portal-status-gated");
    expect(wired(R"(connect\(\s*m_quakeMode\s*,\s*&QCheckBox::toggled\s*,\s*this\s*,\s*syncQuake\s*\))",
                 "syncQuake();"),
           "I3/quake-toggled-connect-and-I4-initial-sync");
    EXPECT_EQ(0, expect_finish());
}
