// Feature-conformance test for spec.md —
//
// Source-grep test. The Profiles tab's Save/Delete/Load buttons
// must route mutations through the pending-state pair, and only
// applySettings may call m_config->setProfiles / setActiveProfile.

#include "../../_support/expect.h"

#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_H_PATH
#  error "SRC_SETTINGSDIALOG_H_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

int countMatches(const std::string &h, const std::string &n) {
    if (n.empty()) return 0;
    int c = 0;
    size_t pos = 0;
    while ((pos = h.find(n, pos)) != std::string::npos) {
        ++c;
        pos += n.size();
    }
    return c;
}

// Extract the body of `setupProfilesTab` so we can assert what's
// inside that function specifically (vs. applySettings or
// loadSettings, which are allowed to call setProfiles).
std::string extractFnBody(const std::string &src, const std::string &fnName) {
    return ants_test::slurpFunctionBody(src, " SettingsDialog::" + fnName + "(");
}

}  // namespace

TEST(SettingsProfileCancelRollback, I1I2I3PendingStateDeclaredHeader) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    const std::string hdr = ants_test::slurpFile(SRC_SETTINGSDIALOG_H_PATH);
    // I1+I2+I3 (declarations) — pending state declared in the
    // header.
    expect(contains(hdr, "QJsonObject m_pendingProfiles"),
           "decl/m_pendingProfiles-declared-in-header");
    expect(contains(hdr, "QString     m_pendingActiveProfile") ||
               contains(hdr, "QString m_pendingActiveProfile"),
           "decl/m_pendingActiveProfile-declared-in-header");
    // Extract the relevant function bodies.
    const std::string profilesBody  = extractFnBody(cpp, "setupProfilesTab");
    const std::string applyBody     = extractFnBody(cpp, "formValues");
    const std::string loadBody      = extractFnBody(cpp, "loadSettings");
    expect(!profilesBody.empty(), "extract/setupProfilesTab-body-found");
    expect(!applyBody.empty(),    "extract/formValues-body-found");
    expect(!loadBody.empty(),     "extract/loadSettings-body-found");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsProfileCancelRollback, I1I2I3SetupProfilesTabBodyMustContainMConfig) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    // Extract the relevant function bodies.
    const std::string profilesBody  = extractFnBody(cpp, "setupProfilesTab");
    // I1+I2+I3 — setupProfilesTab body must NOT contain
    // m_config->setProfiles( or m_config->setActiveProfile(.
    // Those are reserved for applySettings.
    expect(!contains(profilesBody, "m_config->setProfiles("),
           "I1+I2/save-delete-do-NOT-mutate-m_config-directly",
           "Save/Delete must mutate m_pendingProfiles only");
    expect(!contains(profilesBody, "m_config->setActiveProfile("),
           "I3/load-does-NOT-mutate-m_config-directly",
           "Load must mutate m_pendingActiveProfile only");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsProfileCancelRollback, I1I2I3PendingStateMutated) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    // Extract the relevant function bodies.
    const std::string profilesBody  = extractFnBody(cpp, "setupProfilesTab");
    // I1+I2+I3 — pending state IS mutated.
    expect(contains(profilesBody, "m_pendingProfiles"),
           "I1+I2/profiles-buttons-mutate-pending-profiles-dict");
    expect(contains(profilesBody, "m_pendingActiveProfile"),
           "I3/load-button-mutates-pending-active-profile");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsProfileCancelRollback, I4FormValuesWhichApplySettingsSavesCarriesBoth) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    const std::string applyBody     = extractFnBody(cpp, "formValues");
    // I4 — formValues, which applySettings saves, carries both pending fields.
    expect(contains(applyBody, "setProfiles(m_pendingProfiles)"),
           "I4/formValues-carries-pendingProfiles");
    expect(contains(applyBody, "setActiveProfile(m_pendingActiveProfile)"),
           "I4/formValues-carries-pendingActiveProfile");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsProfileCancelRollback, I5LoadSettingsReinitializesPendingStateMConfig) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    const std::string loadBody      = extractFnBody(cpp, "loadSettings");
    // I5 — loadSettings reinitializes pending state from m_config.
    expect(contains(loadBody, "m_pendingProfiles = m_config->profiles()"),
           "I5/loadSettings-reinits-pendingProfiles");
    expect(contains(loadBody, "m_pendingActiveProfile = m_config->activeProfile()"),
           "I5/loadSettings-reinits-pendingActiveProfile");
    // Sanity — the only `setProfiles(` call across the
    // whole file appears inside formValues. countMatches across
    // the cpp should be 1.
    int setProfilesCalls = countMatches(cpp, "to.setProfiles(");
    expect(setProfilesCalls == 1,
           "global/single-setProfiles-call-site",
           "expected 1, got " + std::to_string(setProfilesCalls));
    int setActiveProfileCalls = countMatches(cpp, "to.setActiveProfile(");
    expect(setActiveProfileCalls == 1,
           "global/single-setActiveProfile-call-site",
           "expected 1, got " + std::to_string(setActiveProfileCalls));
    EXPECT_EQ(0, expect_finish());
}
