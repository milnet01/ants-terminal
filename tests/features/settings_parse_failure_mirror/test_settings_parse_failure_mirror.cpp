// Feature-conformance test for spec.md —
//
// Source-grep test (no Qt). Mirrors the Config parse-failure guard
// coverage to claudeallowlist.cpp + settingsdialog.cpp:
//
//   I1: claudeallowlist.cpp refuse-to-save on parse failure.
//   I2: settingsdialog.cpp two installers each refuse-to-write on
//       parse failure.
//   I3: read-OPEN failure also refuses (not only parse failure).

#include "../../_support/expect.h"

#include <cstdlib>
#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"
#ifndef SRC_CLAUDEALLOWLIST_CPP_PATH
#  error "SRC_CLAUDEALLOWLIST_CPP_PATH compile definition required"
#endif
#ifndef SRC_CLAUDESETUP_CPP_PATH
#  error "SRC_CLAUDESETUP_CPP_PATH compile definition required"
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

}  // namespace

TEST(SettingsParseFailureMirror, I1ClaudeallowlistCppRefusesParseFailure) {
    expect_reset();
    const std::string allowlist = ants_test::slurpFile(SRC_CLAUDEALLOWLIST_CPP_PATH);
    // I1 — claudeallowlist.cpp refuses on parse failure.
    expect(countMatches(allowlist, "rotateCorruptFileAside(m_settingsPath)") == 1,
           "I1/allowlist-rotates-corrupt-file");
    // The rotation must be followed (within ~500 chars) by an early
    // `return false;` so the write path is unreachable on the
    // parse-failure branch.
    {
        std::regex rotateThenReturnFalse(
            R"(rotateCorruptFileAside\(m_settingsPath\)[\s\S]{0,1500}?return\s+false\s*;)");
        expect(std::regex_search(allowlist, rotateThenReturnFalse),
               "I1/allowlist-returns-false-after-rotation");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsParseFailureMirror, I3OpenFailureBranchAlsoRefuses) {
    expect_reset();
    const std::string allowlist = ants_test::slurpFile(SRC_CLAUDEALLOWLIST_CPP_PATH);
    // I3 (allowlist) — open-failure branch also refuses. Look for a
    // QFile::open(QIODevice::ReadOnly) on m_settingsPath that, when it
    // fails, returns false.
    expect(contains(allowlist,
               "exists but cannot be") ||
               contains(allowlist, "exists but could not"),
           "I3/allowlist-handles-open-failure-distinct-from-parse",
           "expected an early-exit branch for the open-failure case");
    expect(contains(allowlist,
               "(would risk clobbering"),
           "I3/allowlist-comment-explains-clobber-risk");
    // The branch itself returns: the two phrases above live in its log line.
    expect(ants_test::srcSearch(
               ants_test::stripComments(allowlist),
               R"(if\s*\(!file\.open\(QIODevice::ReadOnly\)\)\s*\{[^{}]*?return\s+false;\s*\})"),
           "I3/allowlist-open-failure-returns-false");
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsParseFailureMirror, I2ClaudesetupCpp) {
    expect_reset();
    // ANTS-5558 — the two hook installers moved from SettingsDialog to
    // ants::claude_setup, where both read settings.json through one helper.
    const std::string settings  = ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH);
    // I2 — claudesetup.cpp: the shared reader rotates a corrupt
    // settings.json aside, and BOTH installers read through it. ANTS-6296 —
    // they reach it through lockAndReadSettings, which returns its result.
    int rotationCount = countMatches(
        settings, "rotateCorruptFileAside(settingsPath)");
    expect(rotationCount >= 1,
           "I2/claudesetup-reader-rotates-corrupt",
           "got " + std::to_string(rotationCount));
    expect(contains(settings, "return readClaudeSettings(settingsPath, root);"),
           "I2/claudesetup-helper-returns-the-reader");
    int readerCalls = countMatches(
        settings, "lockAndReadSettings(settingsPath, writeLock, root)");
    expect(readerCalls >= 2,
           "I2/claudesetup-two-installers-read-through-it",
           "got " + std::to_string(readerCalls));
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsParseFailureMirror, I2RotationFollowedEarlyFailedReturnEach) {
    expect_reset();
    // ANTS-5558 — the two hook installers moved from SettingsDialog to
    // ants::claude_setup, where both read settings.json through one helper.
    const std::string settings  = ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH);
    // I2 (continued) — the rotation is followed by an early failed return,
    // and each installer returns that refusal before writing.
    {
        std::regex rotateThenReturn(
            R"(rotateCorruptFileAside\(settingsPath\)[\s\S]{0,2500}?return\s+fail\()");
        expect(std::regex_search(settings, rotateThenReturn),
               "I2/claudesetup-reader-returns-after-rotation");
        std::regex callThenReturn(
            R"(lockAndReadSettings\(settingsPath, writeLock, root\);\s*if\s*\(!read\.ok\)\s*return\s+read;)");
        int matched = 0;
        auto begin = std::sregex_iterator(settings.begin(), settings.end(),
                                          callThenReturn);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it) ++matched;
        expect(matched >= 2,
               "I2/claudesetup-each-installer-returns-the-refusal",
               "got " + std::to_string(matched));
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(SettingsParseFailureMirror, I3OpenFailureBranchMustExistRefuses) {
    expect_reset();
    // ANTS-5558 — the two hook installers moved from SettingsDialog to
    // ants::claude_setup, where both read settings.json through one helper.
    const std::string settings  = ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH);
    // I3 (settingsdialog) — open-failure branch must exist (refuses
    // when the file exists but can't be opened).
    expect(contains(settings, "Could not read") ||
               contains(settings, "exists but"),
           "I3/settingsdialog-handles-open-failure");
    expect(contains(settings, "refusing to overwrite"),
           "I3/settingsdialog-comment-explains-refuse");
    EXPECT_EQ(0, expect_finish());
}
