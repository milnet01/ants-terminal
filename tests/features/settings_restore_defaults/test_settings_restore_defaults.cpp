// Feature-conformance test for spec.md —
//
// Source-grep test. Every primary tab must declare a Restore
// Defaults QPushButton with a stable objectName, and the reset
// slot must mutate widgets only (no m_config-> calls inside the
// reset lambda body).

#include "../../_support/expect.h"

#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

// Locate the restore-defaults lambda body for a given objectName.
// We anchor on `setObjectName(QStringLiteral("<name>"))` and walk
// to the next `connect(...)`'s lambda body.
std::string extractResetLambda(const std::string &src,
                               const std::string &objectName) {
    const std::string anchor = "setObjectName(QStringLiteral(\""
                             + objectName + "\"))";
    const size_t a = src.find(anchor);
    if (a == std::string::npos) return {};
    // Find next "[this]() {" after the anchor, which is the reset
    // lambda body.
    const size_t lambda = src.find("[this]() {", a);
    if (lambda == std::string::npos) return {};
    const size_t openBrace = src.find('{', lambda);
    if (openBrace == std::string::npos) return {};
    int depth = 1;
    size_t i = openBrace + 1;
    while (i < src.size() && depth > 0) {
        const char c = src[i];
        if (c == '"') {
            ++i;
            while (i < src.size() && src[i] != '"') {
                if (src[i] == '\\') ++i;
                if (i < src.size()) ++i;
            }
            if (i < src.size()) ++i;
            continue;
        }
        if (c == '{') ++depth;
        else if (c == '}') --depth;
        ++i;
    }
    return src.substr(openBrace, i - openBrace);
}

}  // namespace

static int runMain() {
    expect_reset();
    const std::string src = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);

    // I1 — every primary tab declares its Restore Defaults button.
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsGeneral\"))"),
           "I1/general-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsAppearance\"))"),
           "I1/appearance-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsTerminal\"))"),
           "I1/terminal-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsAi\"))"),
           "I1/ai-restore-defaults-button");

    // I2 — each tab's reset slot resets the documented controls.
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsGeneral");
        expect(!body.empty(), "extract/general-reset-body");
        expect(contains(body, "m_sessionPersistence->setChecked(defaults.sessionPersistence())"),
               "I2/general-resets-sessionPersistence");
        expect(contains(body, "m_autoCopy->setChecked(defaults.autoCopyOnSelect())"),
               "I2/general-resets-autoCopy");
        expect(contains(body, "m_notificationTimeout->setValue(defaults.notificationTimeoutMs() / 1000)"),
               "I2/general-resets-notificationTimeout");
        expect(contains(body, "m_claudeTokensSavedChip->setChecked(defaults.claudeTokensSavedChipEnabled())"),
               "I2/general-resets-tokensSavedChip");  // ANTS-7174
        // I3 — no m_config-> in the reset body.
        expect(!contains(body, "m_config->"),
               "I3/general-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsAppearance");
        expect(!body.empty(), "extract/appearance-reset-body");
        expect(contains(body, "m_fontSize->setValue(defaults.fontSize())"),
               "I2/appearance-resets-fontSize");
        expect(contains(body, "m_themeCombo->setCurrentText(defaults.theme())"),
               "I2/appearance-resets-theme");
        expect(contains(body, "m_opacitySlider->setValue(static_cast<int>(defaults.opacity() * 100))"),
               "I2/appearance-resets-opacity");
        expect(contains(body, "m_paddingSpinner->setValue(defaults.terminalPadding())"),
               "I2/appearance-resets-padding");
        expect(!contains(body, "m_config->"),
               "I3/appearance-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsTerminal");
        expect(!body.empty(), "extract/terminal-reset-body");
        expect(contains(body, "m_scrollbackLines->setValue(defaults.scrollbackLines())"),
               "I2/terminal-resets-scrollback");
        expect(contains(body, "m_showCommandMarks->setChecked(defaults.showCommandMarks())"),
               "I2/terminal-resets-showCommandMarks");
        expect(contains(body, "m_quakeMode->setChecked(defaults.quakeMode())"),
               "I2/terminal-resets-quakeMode");
        expect(contains(body, "m_quakeHotkey->setText(defaults.quakeHotkey())"),
               "I2/terminal-resets-quakeHotkey");
        expect(!contains(body, "m_config->"),
               "I3/terminal-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsAi");
        expect(!body.empty(), "extract/ai-reset-body");
        expect(contains(body, "m_aiEnabled->setChecked(defaults.aiEnabled())"),
               "I2/ai-resets-aiEnabled");
        expect(contains(body, "m_aiModel->setText(defaults.aiModel())"),
               "I2/ai-resets-aiModel");
        expect(contains(body, "m_aiContextLines->setValue(defaults.aiContextLines())"),
               "I2/ai-resets-aiContextLines");
        expect(!contains(body, "m_config->"),
               "I3/ai-reset-no-direct-config-write");
    }

    return expect_finish();
}

TEST(SettingsRestoreDefaults, Main) {
    ASSERT_EQ(0, runMain());
}
