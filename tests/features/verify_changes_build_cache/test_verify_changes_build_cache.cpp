// Feature-conformance test for ANTS-1359 verify_changes build-cache.
// Spec: tests/features/verify_changes_build_cache/spec.md +
// docs/specs/ANTS-1359-verify-changes-session-build-cache.md.

#include "remotecontrol.h"
#include "verifytrust.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include "support/testspawn.h"

#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>


#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif

namespace {

// ---- Helpers ----------------------------------------------------------


bool runGit(const QString &dir, const QStringList &argv) {
    QProcess p;
    p.setWorkingDirectory(dir);
    // No user or system gitconfig: a global commit.gpgsign, core.hooksPath or
    // init.templateDir would break the fixture's commit.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_CONFIG_GLOBAL"), QStringLiteral("/dev/null"));
    env.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    p.setProcessEnvironment(env);
    p.start(QStringLiteral("git"), argv);
    if (!ants_test::waitForHelper(p)) return false;   // ANTS-4651
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

// Initialise `dir` as a git repo with one committed file. Author /
// committer locally set so the test doesn't depend on a user-level
// gitconfig.
bool initGitProject(const QString &dir) {
    if (!runGit(dir, {QStringLiteral("init"), QStringLiteral("-q"),
                      QStringLiteral("-b"), QStringLiteral("main")})) {
        return false;
    }
    if (!runGit(dir, {QStringLiteral("config"),
                      QStringLiteral("user.email"),
                      QStringLiteral("test@example.com")})) return false;
    if (!runGit(dir, {QStringLiteral("config"),
                      QStringLiteral("user.name"),
                      QStringLiteral("Test")})) return false;
    QFile seed(QDir(dir).filePath(QStringLiteral("src/foo.cpp")));
    QDir().mkpath(QFileInfo(seed).absolutePath());
    if (!seed.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    seed.write("int foo() { return 0; }\n");
    seed.close();
    if (!runGit(dir, {QStringLiteral("add"),
                      QStringLiteral("src/foo.cpp")})) return false;
    return runGit(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                        QStringLiteral("-m"), QStringLiteral("init")});
}

void writeVerifyJson(const QString &dir, const QByteArray &body) {
    const QString p = QDir(dir).filePath(QStringLiteral(".ants/verify.json"));
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body);
}

QJsonObject argsForRoot(const QString &root) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    return o;
}

QJsonObject runVerify(RemoteControl &rc, const QString &root,
                      const QJsonObject &extra = {}) {
    QJsonObject args = argsForRoot(root);
    for (auto it = extra.begin(); it != extra.end(); ++it) {
        args[it.key()] = it.value();
    }
    return rc.cmdVerifyChangesWithRoot(root, args).object();
}

}  // namespace

// ---------------------------------------------------------------------------
// Direct cache-API tests — INV-1, INV-2, INV-6, INV-11.
// ---------------------------------------------------------------------------

// INV-1: hit returns byte-identical response (plus cache_hit will be
// added by the dispatch wrapper; the direct API stores the pre-wrap
// response and returns it).
TEST(VerifyChangesBuildCache, DirectApiPutGetRoundTrip) {
    RemoteControl rc(nullptr);
    QJsonObject resp;
    resp[QStringLiteral("ok")] = true;
    resp[QStringLiteral("all_passed")] = true;
    resp[QStringLiteral("marker")] = QStringLiteral("alpha");
    rc.putVerifyCacheForTest(QStringLiteral("k0"), resp);
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1);
    const QJsonObject got = rc.tryGetVerifyCacheForTest(QStringLiteral("k0"));
    EXPECT_EQ(got.value(QStringLiteral("marker")).toString(),
              QStringLiteral("alpha"));
}

// INV-6: cap at 8; insert of a 9th distinct key evicts the LRU entry.
TEST(VerifyChangesBuildCache, LruEvictionAtCap) {
    RemoteControl rc(nullptr);
    for (int i = 0; i < 9; ++i) {
        QJsonObject r;
        r[QStringLiteral("i")] = i;
        rc.putVerifyCacheForTest(
            QStringLiteral("k%1").arg(i), r);
    }
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 8)
        << "cap should clamp size to 8";
    // The first-inserted key (k0) is the LRU and should have been
    // evicted; k8 is most recent so it stays.
    const QStringList lru = rc.verifyCacheLruForTest();
    EXPECT_FALSE(lru.contains(QStringLiteral("k0")))
        << "LRU entry k0 should have been evicted";
    EXPECT_TRUE(lru.contains(QStringLiteral("k8")))
        << "most-recently inserted key should still be present";
}

// INV-6 (HitBumpsToMru): putting an existing key bumps it to MRU.
TEST(VerifyChangesBuildCache, ReinsertBumpsToMru) {
    RemoteControl rc(nullptr);
    QJsonObject r;
    rc.putVerifyCacheForTest(QStringLiteral("kA"), r);
    rc.putVerifyCacheForTest(QStringLiteral("kB"), r);
    rc.putVerifyCacheForTest(QStringLiteral("kC"), r);
    // Re-insert kA — should move it to MRU position.
    rc.putVerifyCacheForTest(QStringLiteral("kA"), r);
    const QStringList lru = rc.verifyCacheLruForTest();
    ASSERT_FALSE(lru.isEmpty());
    EXPECT_EQ(lru.first(), QStringLiteral("kA"))
        << "kA should have been bumped to MRU";
}

// ANTS-7434 — the test seam and the real path share one insert, so the
// tests above exercise the eviction verify_changes runs.
TEST(VerifyChangesBuildCache, Ants7434SeamCallsTheRealInsert) {
    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_EQ(ants_test::countOccurrences(rc, "m_verifyCacheLru.takeLast()"), 1u);
    EXPECT_NE(ants_test::slurpFunctionBody(
                  rc, "void RemoteControl::putVerifyCacheForTest(")
                  .find("insertVerifyCache("), std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(
                  rc, "QJsonDocument RemoteControl::cmdVerifyChangesImpl(")
                  .find("insertVerifyCache(key, env, nowMs)"), std::string::npos);
}

// INV-11: reentrancy gate. Set the flag manually; a cmdVerifyChanges
// call returns verify_in_flight immediately.
TEST(VerifyChangesBuildCache, ReentrancyRejectedWhenFlagSet) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    rc.setVerifyInFlightForTest(true);
    const QJsonObject env = runVerify(rc, tmp.path());
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true));
    // ANTS-6379 — the code is under `code`, as on every other verb.
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("verify_in_flight"));
    // Flag still set — no RAII triggered because the call short-
    // circuits before the guard is installed (early-return path).
    rc.setVerifyInFlightForTest(false);
}

// ---------------------------------------------------------------------------
// Behavioural tests — INV-4 (exclusions), INV-5 (invalidation),
// INV-8 / INV-9 (control flags). Each uses a fresh QTemporaryDir
// git project with /bin/true gates so the build is sub-ms.
// ---------------------------------------------------------------------------

// First call runs gates, second call within TTL hits the cache.
TEST(VerifyChangesBuildCache, HitWithinTtl) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"},
        "tests": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    const QJsonObject a = runVerify(rc, tmp.path());
    EXPECT_TRUE(a.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(a.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1);

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_TRUE(b.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(a.value(QStringLiteral("gates")), b.value(QStringLiteral("gates")))
        << "INV-1: a hit returns the fresh run's gates";
}

// INV-6: a hit through verify_changes bumps the entry to most recent.
TEST(VerifyChangesBuildCache, HitBumpsToMru) {
    QTemporaryDir first, second;
    ASSERT_TRUE(first.isValid() && second.isValid());
    for (const QString &root : {first.path(), second.path()}) {
        ASSERT_TRUE(initGitProject(root));
        writeVerifyJson(root, R"({
            "build": {"command": "/bin/true", "format": "plain"}
        })");
    }

    RemoteControl rc(nullptr);
    (void)runVerify(rc, first.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);
    const QString firstKey = rc.verifyCacheLruForTest().first();
    (void)runVerify(rc, second.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 2);
    ASSERT_NE(rc.verifyCacheLruForTest().first(), firstKey);

    const QJsonObject again = runVerify(rc, first.path());
    ASSERT_TRUE(again.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheLruForTest().first(), firstKey);
}

// INV-2: an entry is served up to 300 s old and is a miss after that. The
// figures are literals, so a changed TTL constant fails here (ANTS-5526).
TEST(VerifyChangesBuildCache, MissAfterTtl) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    rc.ageVerifyCacheForTest(240 * 1000);   // 240 s old: inside the TTL
    const QJsonObject young = runVerify(rc, tmp.path());
    ASSERT_TRUE(young.value(QStringLiteral("cache_hit")).isBool());
    EXPECT_TRUE(young.value(QStringLiteral("cache_hit")).toBool())
        << "a 240 s old entry is inside the 300 s TTL";

    rc.ageVerifyCacheForTest(61 * 1000);    // 301 s old: past it
    const QJsonObject old = runVerify(rc, tmp.path());
    ASSERT_TRUE(old.value(QStringLiteral("cache_hit")).isBool());
    EXPECT_FALSE(old.value(QStringLiteral("cache_hit")).toBool())
        << "a 301 s old entry is past the 300 s TTL";
}

// INV-5: tracked-file edit between calls busts the cache.
TEST(VerifyChangesBuildCache, TrackedEditBustsCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    // Modify the tracked file's content (mtime+content change shows
    // in git status --porcelain).
    QFile f(QDir(tmp.path()).filePath(QStringLiteral("src/foo.cpp")));
    ASSERT_TRUE(f.open(QIODevice::Append));
    f.write("// tweak\n");
    f.close();

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_FALSE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 2)
        << "tracked edit should produce a fresh cache entry";
}

// INV-5: untracked new file (not gitignored) busts the cache.
TEST(VerifyChangesBuildCache, UntrackedFileBustsCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    QFile nf(QDir(tmp.path()).filePath(QStringLiteral("new.cpp")));
    ASSERT_TRUE(nf.open(QIODevice::WriteOnly));
    nf.write("int x;\n");
    nf.close();

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_FALSE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 2);
}

// INV-5: git status lists a new untracked directory as one `?? dir/` entry,
// so an in-place edit to a file inside it changes neither the status nor the
// directory's mtime. It still busts the cache.
TEST(VerifyChangesBuildCache, EditInsideUntrackedDirBustsCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");
    const QString inner = QDir(tmp.path()).filePath(QStringLiteral("newdir/a.cpp"));
    QDir().mkpath(QFileInfo(inner).absolutePath());
    {
        QFile nf(inner);
        ASSERT_TRUE(nf.open(QIODevice::WriteOnly));
        nf.write("int a;\n");
    }

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    {
        QFile nf(inner);
        ASSERT_TRUE(nf.open(QIODevice::Append));
        nf.write("int b;\n");
    }

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_FALSE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 2);
}

// ANTS-6522: the walk of untracked folders is capped. A tree with more
// untracked files than the cap is not snapshotted, so the run is not cached.
TEST(VerifyChangesBuildCache, Ants6522HugeUntrackedTreeIsNotCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");
    const QString bulk = QDir(tmp.path()).filePath(QStringLiteral("bulk"));
    for (int d = 0; d < 11; ++d) {
        const QString sub = bulk + QStringLiteral("/d%1").arg(d);
        ASSERT_TRUE(QDir().mkpath(sub));
        for (int i = 0; i < 1000; ++i) {
            QFile f(sub + QStringLiteral("/f%1").arg(i));
            ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        }
    }
    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, tmp.path());
    // The run completed, so only the walk cap can have kept it uncached.
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    ASSERT_EQ(env.value(QStringLiteral("ran_count")).toInt(-1), 1);
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0)
        << "a run over 11000 untracked files was cached after an uncapped walk";
}

// INV-5: an empty commit changes HEAD and busts the cache.
TEST(VerifyChangesBuildCache, CommitBustsCache) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    ASSERT_TRUE(runGit(tmp.path(),
        {QStringLiteral("commit"), QStringLiteral("-q"),
         QStringLiteral("--allow-empty"), QStringLiteral("-m"),
         QStringLiteral("empty")}));

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_FALSE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 2);
}

// INV-4 class 1: bad_config never inserted.
TEST(VerifyChangesBuildCache, BadConfigNotCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), "{ this is not json");

    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, tmp.path());
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true));
    // ANTS-6379 — the code is under `code`, as on every other verb.
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_config"));
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0)
        << "bad_config should never insert into the cache";
}

// INV-4 class 2: cfgSource == "none" not inserted (no .ants/, no
// build system → no gates ran).
TEST(VerifyChangesBuildCache, NoneConfigNotCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));

    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, tmp.path());
    EXPECT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("config_source")).toString(),
              QStringLiteral("none"));
    // ANTS-1289 INV-14 (ANTS-5498) — nothing ran, so nothing passed.
    EXPECT_FALSE(env.value(QStringLiteral("all_passed")).toBool(true));
    EXPECT_EQ(env.value(QStringLiteral("ran_count")).toInt(-1), 0);
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0)
        << "config_source=none should never insert";
}

// INV-4 class 5: non-git project bypasses cache entirely.
TEST(VerifyChangesBuildCache, NonGitNotCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // No git init — just a verify.json.
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, tmp.path());
    EXPECT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0)
        << "non-git project should bypass cache";
}

// Note: INV-4 class 6 first-half ("command not resolvable") only fires
// when QProcess fails to start /bin/sh itself (verifyengine.cpp:296-302).
// A bogus *command* under sh -c produces ran:true, passed:false,
// exitCode:127 — that's a deterministic test failure and IS cached
// (covered by TestFailureIsCached below). The /bin/sh-missing case is
// unreachable from a user-side .ants/verify.json on a normal system,
// so no behavioural test for it; the exclusion is structurally correct
// in the code path.

// INV-4 timeout-killed: a gate killed by its per-gate budget is not
// cached, and the reply names the gate and its budget (ANTS-1525,
// ANTS-1647). The 10 s timeout floor is lowered to 1 s on this instance.
TEST(VerifyChangesBuildCache, TimeoutKilledNotCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "sleep 30", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    rc.setVerifyTimeoutFloorForTest(1);
    QJsonObject extra;
    extra[QStringLiteral("timeout_sec")] = 1;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_TRUE(env.value(QStringLiteral("tool_timed_out")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("timed_out_gate")).toString(),
              QStringLiteral("build"));
    EXPECT_EQ(env.value(QStringLiteral("per_gate_timeout_sec")).toInt(), 1);
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0)
        << "a timed-out gate is not a deterministic result";
}

// INV-1: failing tests over identical inputs ARE cached.
TEST(VerifyChangesBuildCache, TestFailureIsCached) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"},
        "tests": {"command": "/bin/false", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    const QJsonObject a = runVerify(rc, tmp.path());
    EXPECT_FALSE(a.value(QStringLiteral("all_passed")).toBool(true));
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1)
        << "deterministic failure over identical inputs should be cached";

    const QJsonObject b = runVerify(rc, tmp.path());
    EXPECT_TRUE(b.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_FALSE(b.value(QStringLiteral("all_passed")).toBool(true));
}

// INV-8: force_refresh bypasses lookup.
TEST(VerifyChangesBuildCache, ForceRefreshBypassesLookup) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    QJsonObject extra;
    extra[QStringLiteral("force_refresh")] = true;
    const QJsonObject b = runVerify(rc, tmp.path(), extra);
    ASSERT_TRUE(b.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(b).toJson().toStdString();
    ASSERT_EQ(b.value(QStringLiteral("ran_count")).toInt(-1), 1);
    EXPECT_FALSE(b.value(QStringLiteral("cache_hit")).toBool())
        << "force_refresh must bypass the lookup";
    // The entry should be re-inserted (same key) — size stays at 1.
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1);
}

// INV-8: a force_refresh run inserts its result. The cache starts empty, so
// the entry the next call hits can only be the forced run's (ANTS-5526).
TEST(VerifyChangesBuildCache, ForceRefreshInsertsItsResult) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    QJsonObject extra;
    extra[QStringLiteral("force_refresh")] = true;
    const QJsonObject forced = runVerify(rc, tmp.path(), extra);
    ASSERT_TRUE(forced.value(QStringLiteral("ok")).toBool());
    ASSERT_EQ(forced.value(QStringLiteral("ran_count")).toInt(-1), 1);
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1)
        << "a forced run that completed must be inserted";

    const QJsonObject next = runVerify(rc, tmp.path());
    ASSERT_TRUE(next.value(QStringLiteral("cache_hit")).isBool());
    EXPECT_TRUE(next.value(QStringLiteral("cache_hit")).toBool())
        << "a normal call after a forced run must hit the forced run's entry";
}

// INV-9 (cache_only miss): probe before any cache entry returns
// cache_miss without running gates.
TEST(VerifyChangesBuildCache, CacheOnlyProbeMiss) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    QJsonObject extra;
    extra[QStringLiteral("cache_only")] = true;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("cache_miss")).toBool());
    EXPECT_FALSE(env.contains(QStringLiteral("gates")))
        << "cache_only miss must not include a gates field";
}

// INV-9 (cache_only hit): probe AFTER an entry exists returns the
// cached response.
TEST(VerifyChangesBuildCache, CacheOnlyProbeHit) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    (void)runVerify(rc, tmp.path());

    QJsonObject extra;
    extra[QStringLiteral("cache_only")] = true;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_TRUE(env.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_TRUE(env.contains(QStringLiteral("gates")));
}

// INV-9 (combo): force_refresh + cache_only together → incompatible_args.
TEST(VerifyChangesBuildCache, ForceAndCacheOnlyIncompatible) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), R"({
        "build": {"command": "/bin/true", "format": "plain"}
    })");

    RemoteControl rc(nullptr);
    QJsonObject extra;
    extra[QStringLiteral("force_refresh")] = true;
    extra[QStringLiteral("cache_only")]    = true;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true));
    // ANTS-6379 — the code is under `code`, as on every other verb.
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("incompatible_args"));
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 0);
}

namespace {

// A trust client over a test file whose prompt only counts, and denies.
class CountingPromptClient : public VerifyTrust::FilePersistedTrustClient {
public:
    using VerifyTrust::FilePersistedTrustClient::FilePersistedTrustClient;
    int prompts = 0;

protected:
    VerifyTrust::Decision prompt(const QString &, const QString &shaHex,
                                 const QByteArray &) override {
        ++prompts;
        return {VerifyTrust::Outcome::UntrustedFellBack, shaHex};
    }
};

// The trust client is skipped while ANTS_VERIFY_TRUST_AUTOTRUST is "1".
struct AutotrustUnset {
    const QByteArray saved = qgetenv("ANTS_VERIFY_TRUST_AUTOTRUST");
    const bool had = qEnvironmentVariableIsSet("ANTS_VERIFY_TRUST_AUTOTRUST");
    AutotrustUnset() { qunsetenv("ANTS_VERIFY_TRUST_AUTOTRUST"); }
    ~AutotrustUnset() {
        if (had) qputenv("ANTS_VERIFY_TRUST_AUTOTRUST", saved);
    }
};

const QByteArray kTrueBuild =
    R"({"build": {"command": "/bin/true", "format": "plain"}})";

}  // namespace

// ANTS-6639 — cache_only skips the caller_cwd gate, so a probe of a config
// nobody has trusted answers cache_miss and never prompts.
TEST(VerifyChangesBuildCache, Ants6639CacheOnlyProbeNeverPrompts) {
    AutotrustUnset autotrust;
    QTemporaryDir tmp, trustDir;
    ASSERT_TRUE(tmp.isValid() && trustDir.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), kTrueBuild);

    RemoteControl rc(nullptr);
    auto client = std::make_unique<CountingPromptClient>(
        trustDir.filePath(QStringLiteral("verify-trust.json")));
    CountingPromptClient *counter = client.get();
    rc.setVerifyTrustClient(std::move(client));

    QJsonObject extra;
    extra[QStringLiteral("cache_only")] = true;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_TRUE(env.value(QStringLiteral("cache_miss")).toBool());
    EXPECT_EQ(counter->prompts, 0) << "a cache_only probe must not prompt";
}

// ANTS-6639 — the probe still reads trust: a trusted config's cached run hits.
TEST(VerifyChangesBuildCache, Ants6639CacheOnlyProbeHitsTrustedRun) {
    AutotrustUnset autotrust;
    QTemporaryDir tmp, trustDir;
    ASSERT_TRUE(tmp.isValid() && trustDir.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), kTrueBuild);

    RemoteControl rc(nullptr);
    auto client = std::make_unique<CountingPromptClient>(
        trustDir.filePath(QStringLiteral("verify-trust.json")));
    ASSERT_TRUE(client->addTrustedSha(QString::fromLatin1(
        QCryptographicHash::hash(kTrueBuild, QCryptographicHash::Sha256).toHex())));
    CountingPromptClient *counter = client.get();
    rc.setVerifyTrustClient(std::move(client));

    const QJsonObject first = runVerify(rc, tmp.path());
    ASSERT_FALSE(first.value(QStringLiteral("verify_untrusted")).toBool(true));
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    QJsonObject extra;
    extra[QStringLiteral("cache_only")] = true;
    const QJsonObject env = runVerify(rc, tmp.path(), extra);
    EXPECT_TRUE(env.value(QStringLiteral("cache_hit")).toBool());
    EXPECT_EQ(counter->prompts, 0);
}

// INV-4 class 3 and INV-7: an untrusted run is not cached, and an entry made
// while the config was trusted is not served once it no longer is.
TEST(VerifyChangesBuildCache, TrustFlipChangesKeyAndUntrustedIsNotCached) {
    AutotrustUnset autotrust;
    QTemporaryDir tmp, trustDir;
    ASSERT_TRUE(tmp.isValid() && trustDir.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), kTrueBuild);

    RemoteControl rc(nullptr);
    auto trusted = std::make_unique<CountingPromptClient>(
        trustDir.filePath(QStringLiteral("trusted.json")));
    ASSERT_TRUE(trusted->addTrustedSha(QString::fromLatin1(
        QCryptographicHash::hash(kTrueBuild, QCryptographicHash::Sha256).toHex())));
    rc.setVerifyTrustClient(std::move(trusted));
    (void)runVerify(rc, tmp.path());
    ASSERT_EQ(rc.verifyCacheSizeForTest(), 1);

    rc.setVerifyTrustClient(std::make_unique<CountingPromptClient>(
        trustDir.filePath(QStringLiteral("untrusted.json"))));
    QJsonObject probe;
    probe[QStringLiteral("cache_only")] = true;
    EXPECT_TRUE(runVerify(rc, tmp.path(), probe)
                    .value(QStringLiteral("cache_miss")).toBool())
        << "the trusted run's entry was served to an untrusted config";

    const QJsonObject env = runVerify(rc, tmp.path());
    ASSERT_TRUE(env.value(QStringLiteral("verify_untrusted")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(rc.verifyCacheSizeForTest(), 1) << "an untrusted run was cached";
}

// ANTS-6639 — git lists a new untracked folder as one `?? dir/` entry; a
// source file inside it is still reported when no CMake file names it.
TEST(VerifyChangesBuildCache, Ants6639SourceInUntrackedDirIsOrphaned) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    writeVerifyJson(tmp.path(), kTrueBuild);
    const QString added = QDir(tmp.path()).filePath(QStringLiteral("newmod/extra.cpp"));
    ASSERT_TRUE(QDir().mkpath(QFileInfo(added).absolutePath()));
    QFile f(added);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("int extra() { return 1; }\n");
    f.close();

    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, tmp.path());
    EXPECT_TRUE(env.value(QStringLiteral("orphaned_sources")).toArray()
                    .contains(QJsonValue(QStringLiteral("newmod/extra.cpp"))))
        << QJsonDocument(env).toJson().toStdString();
}

// ANTS-6992 — a project in a subfolder of a repository is not told about a
// source added outside it; one added inside it is still reported.
TEST(VerifyChangesBuildCache, Ants6992SourceOutsideRootIsNotOrphaned) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(initGitProject(tmp.path()));
    const QDir repo(tmp.path());
    ASSERT_TRUE(repo.mkpath(QStringLiteral("sub")));
    const QString sub = repo.filePath(QStringLiteral("sub"));
    writeVerifyJson(sub, kTrueBuild);
    for (const char *rel : {"sibling/outside.cpp", "sub/inside.cpp"}) {
        const QString path = repo.filePath(QString::fromLatin1(rel));
        ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("int f() { return 1; }\n");
    }

    RemoteControl rc(nullptr);
    const QJsonObject env = runVerify(rc, sub);
    const QJsonArray orphans =
        env.value(QStringLiteral("orphaned_sources")).toArray();
    EXPECT_EQ(orphans, QJsonArray{QStringLiteral("sub/inside.cpp")})
        << QJsonDocument(env).toJson().toStdString();
}

// ---------------------------------------------------------------------------
// Source-grep — cap constant.
// ---------------------------------------------------------------------------

TEST(VerifyChangesBuildCache, CapConstantDeclared) {
    const std::string h = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    ASSERT_FALSE(h.empty());
    EXPECT_NE(h.find("kVerifyCacheCap   = 8"), std::string::npos)
        << "kVerifyCacheCap = 8 declaration missing in remotecontrol.h";
}
