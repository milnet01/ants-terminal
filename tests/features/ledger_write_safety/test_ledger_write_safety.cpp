// Feature-conformance test for spec.md — the indie-review #7 file-write
// safety bundle (ANTS-1988 private-dir perms + ANTS-1989 RMW lock).
//
// Behavioural (INV-1..INV-3): exercise the real ledger appenders end-to-end
//   (both ledgers live in ants_core_lib, which test_core links).
// Wiring (INV-4/INV-5): grep the audit-side call sites that aren't reachable
//   in-process here, plus re-assert the ledger wiring.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QFile>
#include <QTemporaryDir>

#include "configbackup.h"
#include "jsonlfile.h"
#include "modelswitchledger.h"
#include "modelnearmissledger.h"

#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SRC_MODELSWITCHLEDGER_CPP_PATH
#error "SRC_MODELSWITCHLEDGER_CPP_PATH compile definition required"
#endif
#ifndef SRC_MODELNEARMISSLEDGER_CPP_PATH
#error "SRC_MODELNEARMISSLEDGER_CPP_PATH compile definition required"
#endif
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

}  // namespace

// INV-1 — the firing ledger's cache dir is born 0700, not 0755.
TEST(LedgerWriteSafety, Inv1SwitchLedgerDirIsPrivate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // A not-yet-existing nested dir so writeLinesAtomic must create it.
    const QString dir  = tmp.path() + QStringLiteral("/ants-cache/x");
    const QString path = dir + QStringLiteral("/model-switch-ledger.jsonl");

    ModelSwitchLedger::Record r;
    r.ts        = QStringLiteral("2026-06-04T10:00:00Z");
    r.sessionId = QStringLiteral("s1");
    r.project   = QStringLiteral("/mnt/proj");
    r.fromTier  = QStringLiteral("opus");
    r.toTier    = QStringLiteral("haiku");
    r.trigger   = QStringLiteral("auto");
    ASSERT_TRUE(ModelSwitchLedger::appendRecord(path, r));

    EXPECT_EQ(dirMode(dir), 0700)
        << "ledger cache dir must be 0700, got 0" << dirMode(dir);
}

// INV-2 — the near-miss ledger's cache dir is likewise 0700.
TEST(LedgerWriteSafety, Inv2NearMissLedgerDirIsPrivate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir  = tmp.path() + QStringLiteral("/nm-cache/y");
    const QString path = dir + QStringLiteral("/nearmiss.jsonl");

    ModelNearMissLedger::Record r;
    r.ts              = QStringLiteral("2026-06-04T10:00:00Z");
    r.sessionId       = QStringLiteral("s1");
    r.project         = QStringLiteral("/mnt/proj");
    r.currentTier     = QStringLiteral("opus");
    r.recommendedTier = QStringLiteral("haiku");
    r.blockedBy       = {QStringLiteral("composer_not_empty")};
    ASSERT_TRUE(ModelNearMissLedger::appendRecord(path, r));

    EXPECT_EQ(dirMode(dir), 0700)
        << "near-miss cache dir must be 0700, got 0" << dirMode(dir);
}

// INV-3 — the lock leaves the happy path intact: two sequential appends both
// survive (lock released between calls) and a <path>.lock sibling exists.
TEST(LedgerWriteSafety, Inv3LockDoesNotBreakHappyPath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/ledger.jsonl");

    ModelSwitchLedger::Record r;
    r.ts       = QStringLiteral("2026-06-04T10:00:00Z");
    r.project  = QStringLiteral("/mnt/proj");
    r.fromTier = QStringLiteral("opus");
    r.toTier   = QStringLiteral("haiku");
    r.trigger  = QStringLiteral("auto");

    r.sessionId = QStringLiteral("A");
    ASSERT_TRUE(ModelSwitchLedger::appendRecord(path, r));
    r.sessionId = QStringLiteral("B");
    ASSERT_TRUE(ModelSwitchLedger::appendRecord(path, r));

    const QList<ModelSwitchLedger::Record> recs =
        ModelSwitchLedger::readRecords(path);
    ASSERT_EQ(recs.size(), 2) << "both sequential appends must survive";
    EXPECT_TRUE(QFile::exists(path + QStringLiteral(".lock")))
        << "ConfigWriteLock sibling lock file must exist after a write";
}

// INV-4 / INV-5 — wiring greps over the cited source sites.
TEST(LedgerWriteSafety, Inv4Inv5Wiring) {
    const std::string msl = ants_test::slurpFile(SRC_MODELSWITCHLEDGER_CPP_PATH);
    const std::string nml = ants_test::slurpFile(SRC_MODELNEARMISSLEDGER_CPP_PATH);
    const std::string jf  = ants_test::slurpFile(SRC_JSONLFILE_CPP_PATH);
    const std::string ac  = ants_test::slurpFile(SRC_AUDITCACHE_CPP_PATH);
    const std::string ar  = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    const std::string af  = ants_test::slurpFile(SRC_AUDITAUTOFIX_CPP_PATH);
    const std::string fp  = ants_test::slurpFile(SRC_AUDITFPLEDGER_CPP_PATH);
    const std::string ad  = ants_test::slurpAuditDialog();

    // INV-4 — ensurePrivateDir wired; the bare mkpath idiom gone at each site.
    // ANTS-2119 — both model ledgers now share JsonlFile::writeLinesAtomic, so
    // the 0700 sequence lives once in jsonlfile.cpp and each ledger delegates to
    // it (a single copy that can't drift between the two).
    EXPECT_NE(jf.find("ensurePrivateDir(fi.absolutePath())"), std::string::npos);
    EXPECT_NE(msl.find("JsonlFile::writeLinesAtomic("), std::string::npos)
        << "firing ledger must route writes through the shared helper";
    EXPECT_EQ(msl.find("QDir().mkpath(fi.absolutePath())"), std::string::npos);
    EXPECT_NE(nml.find("JsonlFile::appendLine("), std::string::npos)
        << "near-miss ledger must route writes through the shared helper";
    EXPECT_NE(msl.find("JsonlFile::appendLine("), std::string::npos)
        << "firing ledger must append through the shared locked helper";
    EXPECT_EQ(nml.find("QDir().mkpath(fi.absolutePath())"), std::string::npos);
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
    // The ledgers pass a timeout after `path` (ANTS-5105), so match the
    // construction, not its closing bracket. Appends take the lock inside
    // JsonlFile::appendLine; the firing ledger's rewrite takes its own.
    EXPECT_NE(msl.find("ConfigWriteLock lock(path"), std::string::npos);
    EXPECT_NE(jf.find("ConfigWriteLock lock(path"), std::string::npos);
    EXPECT_NE(fp.find("ConfigWriteLock lock(path)"), std::string::npos);
    EXPECT_NE(ad.find("ConfigWriteLock lock(trendPath())"), std::string::npos);
}

// INV-6 (ANTS-5105) — the ledgers write on the GUI thread, so a lock another
// process holds delays a write only briefly, and the record is still written.
// The delay is the lock's own count of its sleeps, not the clock: a loaded
// machine stretches the clock, never the count.
TEST(LedgerWriteSafety, Ants5105HeldLockDelaysWritesOnlyBriefly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString sw = tmp.path() + QStringLiteral("/switch.jsonl");
    const QString nm = tmp.path() + QStringLiteral("/nearmiss.jsonl");
    HeldFlock swLock(sw);
    HeldFlock nmLock(nm);
    ASSERT_GE(swLock.fd, 0);
    ASSERT_GE(nmLock.fd, 0);

    ModelSwitchLedger::Record r;
    r.ts       = QStringLiteral("2026-10-08T10:00:00Z");
    r.project  = QStringLiteral("/mnt/proj");
    r.fromTier = QStringLiteral("opus");
    r.toTier   = QStringLiteral("haiku");
    ModelNearMissLedger::Record n;
    n.ts              = QStringLiteral("2026-10-08T10:00:00Z");
    n.project         = QStringLiteral("/mnt/proj");
    n.currentTier     = QStringLiteral("opus");
    n.recommendedTier = QStringLiteral("haiku");
    n.blockedBy       = {QStringLiteral("composer_not_empty")};

    // Every wait since the last call, so a write that takes the lock twice
    // counts both.
    int before = ConfigWriteLock::waitedMs();
    const auto waitedBriefly = [&before](const char *what) {
        const int ms = ConfigWriteLock::waitedMs() - before;
        before += ms;
        EXPECT_GT(ms, 0) << what << " did not wait for the held lock";
        EXPECT_LE(ms, ConfigWriteLock::kGuiTimeoutMs) << what << " waited too long";
    };
    ASSERT_TRUE(ModelSwitchLedger::appendRecord(sw, r));
    waitedBriefly("firing-ledger append");
    ASSERT_TRUE(ModelSwitchLedger::writeRecords(sw, {r, r}));
    waitedBriefly("firing-ledger rewrite");
    ASSERT_TRUE(ModelNearMissLedger::appendRecord(nm, n));
    waitedBriefly("near-miss append");

    EXPECT_EQ(ModelSwitchLedger::readRecords(sw).size(), 2);
    EXPECT_EQ(ModelNearMissLedger::readRecords(nm).size(), 1);
}

// INV-7 (ANTS-6785) — a ledger that exists but cannot be read refuses each
// write, so the records already in it survive. Write-only: the read fails
// while the save would still go through.
TEST(LedgerWriteSafety, Ants6785UnreadableLedgerIsNotOverwritten) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString sw = tmp.path() + QStringLiteral("/switch.jsonl");
    const QString nm = tmp.path() + QStringLiteral("/nearmiss.jsonl");
    ModelSwitchLedger::Record r;
    r.ts       = QStringLiteral("2026-10-08T10:00:00Z");
    r.project  = QStringLiteral("/mnt/proj");
    r.fromTier = QStringLiteral("opus");
    r.toTier   = QStringLiteral("haiku");
    ModelNearMissLedger::Record n;
    n.ts              = QStringLiteral("2026-10-08T10:00:00Z");
    n.project         = QStringLiteral("/mnt/proj");
    n.currentTier     = QStringLiteral("opus");
    n.recommendedTier = QStringLiteral("haiku");
    n.blockedBy       = {QStringLiteral("composer_not_empty")};
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(ModelSwitchLedger::appendRecord(sw, r));
        ASSERT_TRUE(ModelNearMissLedger::appendRecord(nm, n));
    }
    for (const QString &p : {sw, nm})
        ASSERT_TRUE(QFile::setPermissions(p, QFileDevice::WriteOwner));
    QFile probe(sw);
    if (probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "running with rights that read a write-only file";

    EXPECT_FALSE(ModelSwitchLedger::appendRecord(sw, r))
        << "an unreadable model-switch ledger must refuse the append";
    EXPECT_FALSE(ModelSwitchLedger::writeRecords(sw, {r}))
        << "an unreadable model-switch ledger must refuse the rewrite";
    EXPECT_FALSE(ModelNearMissLedger::appendRecord(nm, n))
        << "an unreadable near-miss ledger must refuse the append";

    const auto readable = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    for (const QString &p : {sw, nm})
        ASSERT_TRUE(QFile::setPermissions(p, readable));
    EXPECT_EQ(ModelSwitchLedger::readRecords(sw).size(), 2)
        << "the model-switch ledger's records must survive";
    EXPECT_EQ(ModelNearMissLedger::readRecords(nm).size(), 2)
        << "the near-miss ledger's records must survive";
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
