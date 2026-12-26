// Feature-conformance test for spec.md (canonical:
// docs/specs/ANTS-1365-tmp-socket-path-fallback-hardening.md). Pins the ensureSocketDir helper +
// the defaultSocketPath fallback format.
//
// SD-1..SD-4 exercise ensureSocketDir directly via QTemporaryDir.
// WI-1..WI-3 grep remotecontrol.cpp / secureio.h for the wiring.

#include "../../_support/expect.h"
#include "secureio.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_SECUREIO_H_PATH
#error "SRC_SECUREIO_H_PATH compile definition required"
#endif

// NOTE: this test deliberately exercises only the static-inline helper
// in secureio.h. Calling `RemoteControl::defaultSocketPath()` (defined
// in remotecontrol.cpp) would drag the full remotecontrol.cpp.o into
// the link line, which in turn pulls AuditEngine / FeatureCoverage /
// VtParser symbols that aren't part of ants_core_lib's transitive
// closure. The path-format invariant is covered by the WI-2 source-
// grep assertions below instead.

ANTS_TEST_SCOPE();

namespace {


// Quick check of dir mode bits. Returns -1 on failure, mode-bits
// masked with 0777 on success.
int dirMode(const QString &path) {
    struct stat st{};
    if (::lstat(path.toLocal8Bit().constData(), &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return -1;
    return st.st_mode & 0777;
}

// ---- Engine tests --------------------------------------------------

// ---- Wiring tests (source-grep) -----------------------------------

}  // namespace

TEST(RcSocketDirHardening, SD1HappyPath) {
    expect_reset();
    // SD-1 happy path — call on a non-existent path; helper creates
    // it 0700, owned by us, ISDIR.
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString target = tmp.path() + QStringLiteral("/ants-N");
        const bool ok = ensureSocketDir(target);
        expect(ok, "SD-1 ensureSocketDir creates the dir");
        expect(QDir(target).exists(), "SD-1 dir exists post-call");
        expect(dirMode(target) == 0700,
               (std::string("SD-1 dir mode 0700, got 0")
                + std::to_string(dirMode(target))).c_str());
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, SD2Idempotent) {
    expect_reset();
    // SD-2 idempotent — second call on the same path returns true,
    // no recreation needed.
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString target = tmp.path() + QStringLiteral("/ants-N");
        expect(ensureSocketDir(target), "SD-2 first call creates");
        // Touch a marker file inside to confirm we don't recreate.
        QFile marker(target + QStringLiteral("/marker"));
        expect(marker.open(QIODevice::WriteOnly),
               "SD-2 marker file writable after first call");
        marker.close();
        expect(ensureSocketDir(target), "SD-2 second call returns true");
        expect(QFile::exists(target + QStringLiteral("/marker")),
               "SD-2 idempotent — marker survives");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, SD3SymlinkReject) {
    expect_reset();
    // SD-3 symlink reject — pre-create as a symlink (even one
    // pointing to a valid dir) → helper rejects.
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString validDir = tmp.path() + QStringLiteral("/real-dir");
        ASSERT_TRUE(QDir().mkdir(validDir));
        ::chmod(validDir.toLocal8Bit().constData(), 0700);

        const QString symlinkTarget = tmp.path() + QStringLiteral("/ants-N");
        ASSERT_EQ(0, ::symlink(validDir.toLocal8Bit().constData(),
                               symlinkTarget.toLocal8Bit().constData()));

        const bool ok = ensureSocketDir(symlinkTarget);
        expect(!ok, "SD-3 symlink rejected (even pointing to valid dir)");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, SD4WrongModeReject) {
    expect_reset();
    // SD-4 wrong-mode reject — pre-create 0755 → reject.
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString target = tmp.path() + QStringLiteral("/ants-N");
        ASSERT_TRUE(QDir().mkdir(target));
        ::chmod(target.toLocal8Bit().constData(), 0755);
        const bool ok = ensureSocketDir(target);
        expect(!ok, "SD-4 mode-0755 rejected");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, WI1EnsureSocketDirDefinedSecureioH) {
    expect_reset();
    const std::string secio = ants_test::slurpFile(SRC_SECUREIO_H_PATH);
    // WI-1 — ensureSocketDir defined in secureio.h.
    {
        expect(secio.find("ensureSocketDir") != std::string::npos,
               "WI-1 ensureSocketDir defined in secureio.h");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, WI2DefaultSocketPathFallbackUsesTmpAntsUid) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    // WI-2 — defaultSocketPath fallback uses /tmp/ants-<uid>/ form,
    // not the old /tmp/ants-terminal-<uid>.sock form.
    {
        expect(rc.find("/tmp/ants-%1") != std::string::npos,
               "WI-2a new /tmp/ants-<uid>/ subdir format present");
        expect(rc.find("/tmp/ants-terminal-%1.sock") == std::string::npos,
               "WI-2b old /tmp/ants-terminal-<uid>.sock format removed");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, WI3StartCallsEnsureSocketDirSocketContainingDirectory) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    // WI-3 — start() calls ensureSocketDir on the socket-containing
    // directory before listen().
    {
        // ANTS-3681 — the brace-matched start() body, not a byte window.
        const std::string body =
            ants_test::slurpFunctionBody(rc, "bool RemoteControl::start()");
        expect(!body.empty(),
               "WI-3 anchor: start() definition present");
        if (!body.empty()) {
            expect(body.find("ensureSocketDir(") != std::string::npos,
                   "WI-3 start() calls ensureSocketDir before listen");
        }
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcSocketDirHardening, WI5BothArmsRefuseDirectoryAnotherUser) {
    expect_reset();
    const std::string secio = ants_test::slurpFile(SRC_SECUREIO_H_PATH);
    // WI-4 — ensureSocketDir creates atomically with ::mkdir(…, 0700).
    // WI-5 (INV-3) — both its arms refuse a directory another user owns; a
    // test cannot fixture that without CAP_CHOWN, so the check is scraped.
    {
        const std::string body = ants_test::slurpFunctionBody(
            ants_test::stripComments(secio), "inline bool ensureSocketDir(");
        expect(body.find("::mkdir(dirBytes.constData(), 0700)")
                   != std::string::npos,
               "WI-4 ensureSocketDir creates with ::mkdir(..., 0700)");
        expect(body.find("mkpath") == std::string::npos,
               "WI-4b no two-step mkpath in ensureSocketDir");
        expect(ants_test::countOccurrences(
                   body, "if (st.st_uid != ::getuid()) return false;") == 2,
               "WI-5 ensureSocketDir refuses a foreign owner in both arms");
    }
    EXPECT_EQ(0, expect_finish());
}
