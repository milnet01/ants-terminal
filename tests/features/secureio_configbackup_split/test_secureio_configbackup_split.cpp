// Feature-conformance test for spec.md —
//
// Source-grep test (no Qt). Verifies the secureio.h / configbackup.h
// split:
//   I1: secureio.h is perms-only.
//   I2: configbackup.h owns rotation + lock and ConfigWriteLock is
//       non-copyable.
//   I3: every rotateCorruptFileAside caller includes configbackup.h.
//   I4: setOwnerOnlyPerms callers continue to include secureio.h.

#include "../../_support/expect.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_SECUREIO_H_PATH
#  error "SRC_SECUREIO_H_PATH compile definition required"
#endif
#ifndef SRC_CONFIGBACKUP_H_PATH
#  error "SRC_CONFIGBACKUP_H_PATH compile definition required"
#endif
#ifndef SRC_CONFIG_CPP_PATH
#  error "SRC_CONFIG_CPP_PATH compile definition required"
#endif
#ifndef SRC_CLAUDEALLOWLIST_CPP_PATH
#  error "SRC_CLAUDEALLOWLIST_CPP_PATH compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

TEST(SecureioConfigbackupSplit, I1SecureioHHasPermsHelpersBut) {
    expect_reset();
    const std::string secureio  = ants_test::slurpFile(SRC_SECUREIO_H_PATH);
    // I1 — secureio.h has perms helpers but NOT rotation / lock.
    expect(contains(secureio, "setOwnerOnlyPerms(QFileDevice &f)"),
           "I1/secureio-defines-setOwnerOnlyPerms-fd-overload");
    expect(contains(secureio, "setOwnerOnlyPerms(const QString &path)"),
           "I1/secureio-defines-setOwnerOnlyPerms-path-overload");
    expect(!contains(secureio, "rotateCorruptFileAside"),
           "I1/secureio-does-NOT-define-rotation",
           "rotateCorruptFileAside leaked back into secureio.h");
    expect(!contains(secureio, "class ConfigWriteLock"),
           "I1/secureio-does-NOT-define-ConfigWriteLock",
           "ConfigWriteLock leaked back into secureio.h");
    EXPECT_EQ(0, expect_finish());
}

TEST(SecureioConfigbackupSplit, I2ConfigbackupHOwnsRotationLockNon) {
    expect_reset();
    const std::string backup    = ants_test::slurpFile(SRC_CONFIGBACKUP_H_PATH);
    // I2 — configbackup.h owns rotation + lock + non-copyable lock.
    expect(contains(backup, "rotateCorruptFileAside"),
           "I2/configbackup-defines-rotation");
    expect(contains(backup, "class ConfigWriteLock"),
           "I2/configbackup-defines-ConfigWriteLock-class");
    expect(contains(backup,
               "ConfigWriteLock(const ConfigWriteLock &) = delete"),
           "I2/ConfigWriteLock-non-copyable-ctor");
    expect(contains(backup,
               "ConfigWriteLock &operator=(const ConfigWriteLock &) = delete"),
           "I2/ConfigWriteLock-non-copyable-assign");
    expect(contains(backup, "::flock("),
           "I2/ConfigWriteLock-uses-POSIX-flock");
    // The destructor owns the release: its own body must unlock and close.
    const std::string dtor =
        ants_test::slurpFunctionBody(backup, "~ConfigWriteLock()");
    expect(contains(dtor, "::flock(m_fd, LOCK_UN)")
               && contains(dtor, "::close(m_fd)"),
           "I2/ConfigWriteLock-destructor-releases-the-fd");
    EXPECT_EQ(0, expect_finish());
}

TEST(SecureioConfigbackupSplit, I3EveryRotationCallerIncludesConfigbackupH) {
    expect_reset();
    const std::string config    = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
    const std::string allowlist = ants_test::slurpFile(SRC_CLAUDEALLOWLIST_CPP_PATH);
    const std::string settings  = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    // I3 — every rotation caller includes configbackup.h.
    expect(contains(config, "#include \"configbackup.h\""),
           "I3/config.cpp-includes-configbackup");
    expect(contains(allowlist, "#include \"configbackup.h\""),
           "I3/claudeallowlist.cpp-includes-configbackup");
    expect(contains(settings, "#include \"configbackup.h\""),
           "I3/settingsdialog.cpp-includes-configbackup");
    // The rest of the callers, found rather than listed.
    int callers = 0;
    const std::filesystem::path srcDir =
        std::filesystem::path(SRC_CONFIGBACKUP_H_PATH).parent_path();
    for (const auto &entry : std::filesystem::directory_iterator(srcDir)) {
        if (entry.path().extension() != ".cpp") continue;
        const std::string text = ants_test::slurpFile(entry.path().string());
        if (!contains(text, "rotateCorruptFileAside(")) continue;
        ++callers;
        const std::string name = "I3/" + entry.path().filename().string()
                                 + "-includes-configbackup";
        expect(contains(text, "#include \"configbackup.h\""), name.c_str());
    }
    expect(callers >= 3, "I3/rotation-callers-were-found");
    EXPECT_EQ(0, expect_finish());
}

TEST(SecureioConfigbackupSplit, I4PermsHelperCallersRetainSecureioH) {
    expect_reset();
    const std::string config    = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
    const std::string allowlist = ants_test::slurpFile(SRC_CLAUDEALLOWLIST_CPP_PATH);
    const std::string settings  = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    // I4 — perms-helper callers retain the secureio.h include. Each
    // of these files calls setOwnerOnlyPerms (config.cpp + allowlist
    // do; settingsdialog also does after the 0.7.31 chmod hardening).
    expect(contains(config, "#include \"secureio.h\""),
           "I4/config.cpp-still-includes-secureio");
    expect(contains(allowlist, "#include \"secureio.h\""),
           "I4/claudeallowlist.cpp-still-includes-secureio");
    expect(contains(settings, "#include \"secureio.h\""),
           "I4/settingsdialog.cpp-still-includes-secureio");
    EXPECT_EQ(0, expect_finish());
}
