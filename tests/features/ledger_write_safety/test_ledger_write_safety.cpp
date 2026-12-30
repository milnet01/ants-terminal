// Feature-conformance test for spec.md — the indie-review #7 file-write
// safety bundle (ANTS-1988 private-dir perms + ANTS-1989 RMW lock).
//
// Behavioural (INV-1, INV-3): exercise a real ledger appender end-to-end
//   (the undeclared-argument ledger, which test_core links).
// Wiring (INV-4/INV-5): grep the audit-side call sites that aren't reachable
//   in-process here, plus re-assert the ledger wiring.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QFile>
#include <QTemporaryDir>

#include "configbackup.h"
#include "jsonlfile.h"
#include "mcpundeclaredargs.h"

#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SRC_JSONLFILE_CPP_PATH
#error "SRC_JSONLFILE_CPP_PATH compile definition required"
#endif
#ifndef SRC_AUDITCACHE_CPP_PATH
#error "SRC_AUDITCACHE_CPP_PATH compile definition required"
#endif
#ifndef SRC_AUDITRUNNER_CPP_PATH
#error "SRC_AUDITRUNNER_CPP_PATH compile definition required"
#endif
#ifndef SRC_AUDITAUTOFIX_CPP_PATH
#error "SRC_AUDITAUTOFIX_CPP_PATH compile definition required"
#endif
#ifndef SRC_AUDITFPLEDGER_CPP_PATH
#error "SRC_AUDITFPLEDGER_CPP_PATH compile definition required"
#endif
#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif

namespace {

int dirMode(const QString &path) {
    struct stat st{};
    if (::lstat(path.toLocal8Bit().constData(), &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return -1;
    return st.st_mode & 0777;
}

// Holds an exclusive flock on <path>.lock, as another Ants process would.
// flock(2) treats each open() separately, so it contends in-process too.
struct HeldFlock {
    int fd = -1;
    explicit HeldFlock(const QString &path) {
        fd = ::open((path + QStringLiteral(".lock")).toLocal8Bit().constData(),
                    O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd);
            fd = -1;
        }
    }
    ~HeldFlock() {
        if (fd >= 0) ::close(fd);
    }
    HeldFlock(const HeldFlock &) = delete;
    HeldFlock &operator=(const HeldFlock &) = delete;
};

// Appends one record for `verb`, as the MCP dispatcher does.
bool append(const QString &path, const char *verb) {
    return McpUndeclaredArgs::appendRecord(path, QString::fromLatin1(verb),
                                           {QStringLiteral("k")});
}

}  // namespace

// INV-1 — the ledger's cache dir is born 0700, not 0755.
TEST(LedgerWriteSafety, Inv1LedgerDirIsPrivate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // A not-yet-existing nested dir so writeLinesAtomic must create it.
    const QString dir  = tmp.path() + QStringLiteral("/ants-cache/x");
    ASSERT_TRUE(append(dir + QStringLiteral("/ledger.jsonl"), "a"));

    EXPECT_EQ(dirMode(dir), 0700)
        << "ledger cache dir must be 0700, got 0" << dirMode(dir);
}

// INV-3 — the lock leaves the happy path intact: two sequential appends both
// survive (lock released between calls) and a <path>.lock sibling exists.
TEST(LedgerWriteSafety, Inv3LockDoesNotBreakHappyPath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/ledger.jsonl");
    ASSERT_TRUE(append(path, "a"));
    ASSERT_TRUE(append(path, "b"));

    ASSERT_EQ(JsonlFile::readLines(path).size(), 2)
        << "both sequential appends must survive";
    EXPECT_TRUE(QFile::exists(path + QStringLiteral(".lock")))
        << "ConfigWriteLock sibling lock file must exist after a write";
}

// INV-4 / INV-5 — wiring greps over the cited source sites.
TEST(LedgerWriteSafety, Inv4Inv5Wiring) {
    const std::string jf  = ants_test::slurpFile(SRC_JSONLFILE_CPP_PATH);
    const std::string ac  = ants_test::slurpFile(SRC_AUDITCACHE_CPP_PATH);
    const std::string ar  = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    const std::string af  = ants_test::slurpFile(SRC_AUDITAUTOFIX_CPP_PATH);
    const std::string fp  = ants_test::slurpFile(SRC_AUDITFPLEDGER_CPP_PATH);
    const std::string ad  = ants_test::slurpAuditDialog();

    // INV-4 — ensurePrivateDir wired; the bare mkpath idiom gone at each site.
    EXPECT_NE(jf.find("ensurePrivateDir(fi.absolutePath())"), std::string::npos);
    EXPECT_NE(ac.find("return ensurePrivateDir(d)"), std::string::npos);
    EXPECT_NE(ar.find("ensurePrivateDir(AuditCache::cacheDir(canonProject))"),
              std::string::npos);
    EXPECT_NE(af.find("ensurePrivateDir(cacheDir)"), std::string::npos);
    EXPECT_NE(fp.find("ensurePrivateDir(dir)"), std::string::npos);
    for (const char *sig : {"void AuditDialog::appendSnapshot(",
                            "void AuditDialog::saveBaseline("}) {
        const std::string body = ants_test::slurpFunctionBody(
            ants_test::stripComments(ad), sig);
        EXPECT_NE(body.find("ensurePrivateDir(AuditCacheDir::path(m_projectPath))"),
                  std::string::npos) << sig;
        EXPECT_EQ(body.find("mkpath("), std::string::npos) << sig;
    }

    // INV-5 — ConfigWriteLock wired at each RMW site.
    // appendLine passes a timeout after `path` (ANTS-5105), so match the
    // construction, not its closing bracket.
    EXPECT_NE(jf.find("ConfigWriteLock lock(path"), std::string::npos);
    EXPECT_NE(fp.find("ConfigWriteLock lock(path)"), std::string::npos);
    EXPECT_NE(ad.find("ConfigWriteLock lock(trendPath())"), std::string::npos);
}

// INV-6 (ANTS-5105) — an append can run on the GUI thread, so a lock another
// process holds delays it only briefly, and the record is still written.
// The delay is the lock's own count of its sleeps, not the clock: a loaded
// machine stretches the clock, never the count.
TEST(LedgerWriteSafety, Ants5105HeldLockDelaysWritesOnlyBriefly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/ledger.jsonl");
    HeldFlock held(path);
    ASSERT_GE(held.fd, 0);

    const int before = ConfigWriteLock::waitedMs();
    ASSERT_TRUE(append(path, "a"));
    const int ms = ConfigWriteLock::waitedMs() - before;
    EXPECT_GT(ms, 0) << "the append did not wait for the held lock";
    EXPECT_LE(ms, ConfigWriteLock::kGuiTimeoutMs) << "the append waited too long";
    EXPECT_EQ(JsonlFile::readLines(path).size(), 1);
}

// INV-7 (ANTS-6785) — a ledger that exists but cannot be read refuses the
// write, so the records already in it survive. Write-only: the read fails
// while the save would still go through.
TEST(LedgerWriteSafety, Ants6785UnreadableLedgerIsNotOverwritten) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/ledger.jsonl");
    ASSERT_TRUE(append(path, "a"));
    ASSERT_TRUE(append(path, "b"));
    ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::WriteOwner));
    QFile probe(path);
    if (probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "running with rights that read a write-only file";

    EXPECT_FALSE(append(path, "c")) << "an unreadable ledger must refuse the append";

    ASSERT_TRUE(QFile::setPermissions(
        path, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    EXPECT_EQ(JsonlFile::readLines(path).size(), 2)
        << "the records already in it must survive";
}

// INV-7 (ANTS-8084) — a read that fails part-way is not a complete read. This
// file opens, and reading it at offset 0 is an I/O error.
TEST(LedgerWriteSafety, Ants8084AFailedReadIsNotOk) {
    const QString path = QStringLiteral("/proc/self/mem");
    QFile probe(path);
    if (!probe.open(QIODevice::ReadOnly)) GTEST_SKIP() << "/proc/self/mem does not open";
    bool ok = true;
    EXPECT_TRUE(JsonlFile::readLines(path, &ok).isEmpty());
    EXPECT_FALSE(ok);
}
