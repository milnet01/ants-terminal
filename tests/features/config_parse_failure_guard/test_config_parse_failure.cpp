// Feature-conformance test for spec.md — asserts that Config::load()
// distinguishes fresh/ok/corrupt, latches m_loadFailed on corrupt
// input, rotates the corrupt file aside, and suppresses save() so a
// setter-triggered write can't destroy the user's broken-but-
// hand-fixable config.json.
//
// The test uses a sandboxed XDG_CONFIG_HOME so it cannot touch the
// real user config. Each scenario plants a specific file state,
// constructs a Config, and asserts observable state + filesystem.
//
// Exit 0 = all assertions hold. Non-zero = regression.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"
#include "config.h"
#include "secureio.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <memory>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <gtest/gtest.h>
ANTS_TEST_SCOPE();

namespace {



// Plant a specific `config.json` inside a sandboxed XDG_CONFIG_HOME
// and return the directory that contains it. `content == nullptr`
// means "don't create the file" (fresh-run scenario).
//
// Qt's QStandardPaths on Linux honors $XDG_CONFIG_HOME at call-time
// (no caching), so qputenv here is the whole sandbox. Do NOT use
// QStandardPaths::setTestModeEnabled — it routes to a Qt-test-specific
// path that ignores XDG and has collided with real user configs in
// practice. Caller owns the XdgGuard so the env restore
// happens after the QTemporaryDir is consumed.
QString setupSandbox(QTemporaryDir &tmp, ants_test::XdgGuard &guard,
                     const char *content) {
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toLocal8Bit());

    QString antsDir = tmp.path() + "/ants-terminal";
    QDir().mkpath(antsDir);

    if (content) {
        QFile f(antsDir + "/config.json");
        if (!f.open(QIODevice::WriteOnly)) return QString();
        f.write(content);
        f.close();
    }

    return antsDir;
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
    void release() {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    ~HeldFlock() { release(); }
    HeldFlock(const HeldFlock &) = delete;
    HeldFlock &operator=(const HeldFlock &) = delete;
};

int fontSizeOnDisk(const QString &cfgPath) {
    QFile f(cfgPath);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    return QJsonDocument::fromJson(f.readAll())
        .object().value(QStringLiteral("font_size")).toInt(-1);
}

void testFreshRun() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "freshRun: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    QString antsDir = setupSandbox(tmp, envGuard, nullptr);

    Config cfg;

    expect(!cfg.loadFailed(), "freshRun: loadFailed() == false");
    expect(cfg.loadFailureBackupPath().isEmpty(),
           "freshRun: no backup path");

    // Setter triggers save(); config.json should now exist.
    cfg.setFontSize(13);
    expect(QFile::exists(antsDir + "/config.json"),
           "freshRun: setter save() creates config.json");
}

void testValidConfig() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "validConfig: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    setupSandbox(tmp, envGuard, R"({"theme":"Dark","font_size":14})");

    Config cfg;

    expect(!cfg.loadFailed(), "validConfig: loadFailed() == false");
    expect(cfg.fontSize() == 14,
           "validConfig: parsed font_size honored",
           QString("got %1").arg(cfg.fontSize()).toUtf8().constData());
}

void testCorruptConfig() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "corruptConfig: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    const char *corrupt = "{\"theme\":\"Dark\",\"font_size\":14,"; // truncated
    QString antsDir = setupSandbox(tmp, envGuard, corrupt);
    const QString cfgPath = antsDir + "/config.json";

    // Capture original bytes — we'll assert they survive unchanged.
    QFile before(cfgPath);
    if (!before.open(QIODevice::ReadOnly)) {
        expect(false, "corruptConfig: could not open planted corrupt file");
        return;
    }
    const QByteArray originalBytes = before.readAll();
    before.close();

    Config cfg;

    expect(cfg.loadFailed(), "corruptConfig: loadFailed() == true");
    expect(!cfg.loadFailureBackupPath().isEmpty(),
           "corruptConfig: backup path reported");
    expect(QFile::exists(cfg.loadFailureBackupPath()),
           "corruptConfig: backup file actually written");

    // Verify backup content matches original corrupt bytes
    QFile bak(cfg.loadFailureBackupPath());
    if (bak.open(QIODevice::ReadOnly)) {
        expect(bak.readAll() == originalBytes,
               "corruptConfig: backup content matches corrupt original");
        bak.close();
    } else {
        expect(false, "corruptConfig: could not open backup for verification");
    }

    // The critical assertion: a setter must NOT overwrite the corrupt
    // config.json. Before 0.7.12, setFontSize would trigger save() which
    // would write fresh defaults and destroy the user's prior bytes.
    cfg.setFontSize(99);
    // L34-F11 (user, 2026-10-29) — every setter applies for this session,
    // and none is saved. Keybindings and plugin settings used to refuse.
    cfg.setKeybinding(QStringLiteral("new_tab"), QStringLiteral("Ctrl+Alt+F11"));
    expect(cfg.keybinding(QStringLiteral("new_tab"), QString())
               == QStringLiteral("Ctrl+Alt+F11"),
           "corruptConfig: a keybinding set after a failed load applies");
    cfg.setPluginGrants(QStringLiteral("p"), {QStringLiteral("clipboard.write")});
    expect(cfg.pluginGrants(QStringLiteral("p"))
               == QStringList{QStringLiteral("clipboard.write")},
           "corruptConfig: a plugin grant set after a failed load applies");

    QFile after(cfgPath);
    if (!after.open(QIODevice::ReadOnly)) {
        expect(false,
               "corruptConfig: config.json disappeared after setter — "
               "save() must leave it alone, not delete it");
        return;
    }
    const QByteArray afterBytes = after.readAll();
    after.close();

    expect(afterBytes == originalBytes,
           "corruptConfig: setter's save() did NOT overwrite corrupt file");
}

void testEmptyStringParsesAsNull() {
    // An empty file parses as null doc → not an object → loadFailed
    // path. Common outcome of a failed write mid-fsync.
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "emptyFile: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    setupSandbox(tmp, envGuard, "");

    Config cfg;
    expect(cfg.loadFailed(), "emptyFile: empty file → loadFailed == true");
}

void testNonObjectJson() {
    // Valid JSON but not an object — e.g. array. Same protection
    // applies: don't clobber whatever the user had.
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "nonObject: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    setupSandbox(tmp, envGuard, "[1,2,3]");

    Config cfg;
    expect(cfg.loadFailed(), "nonObject: JSON array → loadFailed == true");
}

// Invariant 6 — `.corrupt-<ms>` backups are capped at the newest 5.
// Repeatedly opening Ants with a broken config would otherwise
// accumulate one backup per launch forever. Plant 8 stale backups
// from an earlier-timestamp run, then trip one more parse-failure —
// afterwards only the 5 newest (4 old + 1 fresh) may remain. Implemented
// inside secureio.h::rotateCorruptFileAside so Config + ClaudeAllowlist +
// SettingsDialog all benefit from the same cap.
void testRetentionCap() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) { expect(false, "retentionCap: sandbox setup"); return; }
    ants_test::XdgGuard envGuard;
    QString antsDir = setupSandbox(tmp, envGuard, "{bad");
    const QString cfgPath = antsDir + "/config.json";

    // Plant 8 synthetic `.corrupt-*` siblings with decreasing (older)
    // mtimes. The retention logic uses QDir::Time (mtime) to rank them,
    // so we MUST set the file mtime explicitly (QFile::open alone would
    // give all 8 a near-identical "now" mtime and the "newest 5"
    // selection would be effectively random).
    const QDateTime now = QDateTime::currentDateTime();
    for (int i = 0; i < 8; ++i) {
        const qint64 stampMs = now.toMSecsSinceEpoch() - (i + 1) * 60000;
        const QString old = cfgPath + QStringLiteral(".corrupt-")
                          + QString::number(stampMs);
        QFile f(old);
        if (!f.open(QIODevice::WriteOnly)) continue;
        f.write("stale");
        f.setFileTime(QDateTime::fromMSecsSinceEpoch(stampMs),
                      QFileDevice::FileModificationTime);
        f.close();
    }

    auto countCorrupt = [&]() {
        QDir d(antsDir);
        return d.entryList({QStringLiteral("config.json.corrupt-*")},
                           QDir::Files).size();
    };

    expect(countCorrupt() == 8,
           "retentionCap: planted 8 stale .corrupt-* siblings");

    // Trigger a fresh rotateCorruptFileAside via Config::load(). The
    // prune loop should remove everything past the newest 5.
    Config cfg;
    expect(cfg.loadFailed(), "retentionCap: fresh parse failure latched");
    expect(!cfg.loadFailureBackupPath().isEmpty(),
           "retentionCap: fresh .corrupt-<ms> backup written");

    // Expected after prune: newest 5 = {fresh backup, 4 newest stale}.
    const auto remaining = countCorrupt();
    expect(remaining == 5,
           "retentionCap: pruned to newest 5",
           QString("got %1").arg(remaining).toUtf8().constData());
}

}  // namespace

static int runMain() {
    expect_reset();
    // ANTS-1217: bundle_main creates the QCoreApplication

    testFreshRun();
    testValidConfig();
    testCorruptConfig();
    testEmptyStringParsesAsNull();
    testNonObjectJson();
    testRetentionCap();

    return expect_finish();
}

TEST(ConfigParseFailureGuard, Main) {
    ASSERT_EQ(0, runMain());
}

// ANTS-5106 — an older build never lowers the schema stamp. save() wrote its
// own kSchemaVersion over a newer one, so the newer build re-ran migrations it
// had already applied the next time it loaded the file.
TEST(ConfigParseFailureGuard, Ants5106SaveKeepsANewerSchemaStamp) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    const QString antsDir =
        setupSandbox(tmp, envGuard, R"({"_schema":99,"font_size":14})");
    {
        Config cfg;
        cfg.setFontSize(15);   // triggers save()
    }
    QFile f(antsDir + "/config.json");
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_EQ(o.value(QStringLiteral("_schema")).toInt(), 99)
        << "an older build must not stamp its own, lower schema version";
    EXPECT_EQ(o.value(QStringLiteral("font_size")).toInt(), 15);
}

// ANTS-6473 — Invariant 8: two Ants processes loaded the same config.json;
// each saves a different change. The second save used to write its whole
// stale copy and wipe the first process's change.
TEST(ConfigParseFailureGuard, Ants6473SaveKeepsAnotherProcessChange) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    const QString antsDir =
        setupSandbox(tmp, envGuard, R"({"_schema":1,"font_size":14,"theme":"Dark"})");
    Config first;
    Config second;
    first.setFontSize(15);
    second.setTheme(QStringLiteral("Light"));
    QFile f(antsDir + "/config.json");
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_EQ(o.value(QStringLiteral("font_size")).toInt(), 15) << "the first process's change";
    EXPECT_EQ(o.value(QStringLiteral("theme")).toString(), QStringLiteral("Light"));
    EXPECT_EQ(second.fontSize(), 15) << "the merged value is the one this process now holds";
    second.setFontSize(16);   // a key this process changes still wins
    EXPECT_EQ(fontSizeOnDisk(antsDir + "/config.json"), 16);

    const auto onDisk = [&] {
        QFile in(antsDir + "/config.json");
        if (!in.open(QIODevice::ReadOnly)) return QJsonObject();
        return QJsonDocument::fromJson(in.readAll()).object();
    };
    // A key this process removes stays removed, though the file still has it.
    QJsonObject data = second.rawData();
    data.remove(QStringLiteral("theme"));
    second.setRawData(data);
    EXPECT_FALSE(onDisk().contains(QStringLiteral("theme")));

    // A file that is not an object, then no file: written from memory. The
    // first is copied aside, since it is someone's hand edit (ANTS-8090).
    {
        QFile out(antsDir + "/config.json");
        ASSERT_TRUE(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write("[1]");
    }
    second.setFontSize(17);
    EXPECT_EQ(onDisk().value(QStringLiteral("font_size")).toInt(), 17);
    EXPECT_TRUE(onDisk().contains(QStringLiteral("_schema")));
    const QStringList kept = QDir(antsDir).entryList({QStringLiteral("config.json.corrupt-*")});
    ASSERT_EQ(kept.size(), 1) << "the hand edit was overwritten with no copy";
    QFile keptFile(antsDir + '/' + kept.at(0));
    ASSERT_TRUE(keptFile.open(QIODevice::ReadOnly));
    EXPECT_EQ(keptFile.readAll(), QByteArray("[1]"));
    ASSERT_TRUE(QFile::remove(antsDir + "/config.json"));
    second.setFontSize(18);
    EXPECT_EQ(onDisk().value(QStringLiteral("font_size")).toInt(), 18);
    EXPECT_TRUE(onDisk().contains(QStringLiteral("_schema")));
}

// ANTS-5106 — Invariant 6: a save that meets a lock another process holds
// waits only briefly, keeps the change, and retries once the lock is free.
TEST(ConfigParseFailureGuard, Ants5106LockedSaveIsRetried) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    const QString cfgPath =
        setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
    HeldFlock held(cfgPath);
    ASSERT_GE(held.fd, 0);

    Config cfg;
    cfg.setSaveRetryDelayForTest(20);
    QElapsedTimer t;
    t.start();
    cfg.setFontSize(15);   // triggers save()
    const qint64 ms = t.elapsed();
    EXPECT_LT(ms, 1000) << "save() waited " << ms << " ms for the lock";
    EXPECT_EQ(fontSizeOnDisk(cfgPath), 14) << "premise: the locked save wrote nothing";

    held.release();
    t.restart();
    while (fontSizeOnDisk(cfgPath) != 15 && t.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    EXPECT_EQ(fontSizeOnDisk(cfgPath), 15) << "the deferred save was never retried";
}

// ANTS-5106 — Invariant 6: a save still deferred when the Config goes away
// is written then. No event loop runs here, so only ~Config can write it.
TEST(ConfigParseFailureGuard, Ants5106DeferredSaveIsWrittenOnDestruction) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard envGuard;
    const QString cfgPath =
        setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
    HeldFlock held(cfgPath);
    ASSERT_GE(held.fd, 0);

    auto cfg = std::make_unique<Config>();
    cfg->setFontSize(15);
    EXPECT_EQ(fontSizeOnDisk(cfgPath), 14) << "premise: the save was deferred";
    held.release();
    cfg.reset();
    EXPECT_EQ(fontSizeOnDisk(cfgPath), 15) << "the deferred save was lost";
}

// ANTS-7015 — Invariant 9: save() says whether it wrote config.json, so a
// caller that must not lose data on a failed write can tell.
TEST(ConfigParseFailureGuard, Ants7015SaveReportsWhetherItWrote) {
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        setupSandbox(tmp, envGuard, R"({"font_size":14})");
        Config cfg;
        EXPECT_TRUE(cfg.save()) << "a save that wrote";
    }
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        const QString cfgPath =
            setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
        HeldFlock held(cfgPath);
        ASSERT_GE(held.fd, 0);
        Config cfg;
        EXPECT_FALSE(cfg.save()) << "a save deferred by a held lock";
        held.release();   // else ~Config waits out the lock
    }
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        setupSandbox(tmp, envGuard, "{\"font_size\":14,");
        Config cfg;
        ASSERT_TRUE(cfg.loadFailed());
        EXPECT_FALSE(cfg.save()) << "a save skipped by a latched load failure";
    }
    {
        // The flush to disk fails.
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        const QString cfgPath =
            setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
        Config cfg;
        g_fsyncTempForTest = [](int) { return -1; };
        const bool wrote = cfg.save();
        g_fsyncTempForTest = nullptr;
        EXPECT_FALSE(wrote) << "a save whose write failed";
        EXPECT_FALSE(QFile::exists(cfgPath + ".tmp"));
        EXPECT_EQ(fontSizeOnDisk(cfgPath), 14);
    }
    {
        // The rename fails: config.json has become a directory.
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        const QString cfgPath =
            setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
        Config cfg;
        ASSERT_TRUE(QFile::remove(cfgPath));
        ASSERT_TRUE(QDir().mkpath(cfgPath + "/keep"));
        EXPECT_FALSE(cfg.save()) << "a save whose rename failed";
        EXPECT_FALSE(QFile::exists(cfgPath + ".tmp")) << "the tmp file was left";
        EXPECT_TRUE(QDir(cfgPath + "/keep").exists());
    }
}

// ANTS-8090 — Invariant 10: reload().
namespace {
void putConfig(const QString &path, const QByteArray &json) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(json);
}
QByteArray configBytes(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
}  // namespace

TEST(ConfigParseFailureGuard, Ants8090ReloadKeepsSettingsOnAMistake) {
    QTemporaryDir tmp;
    ants_test::XdgGuard envGuard;
    const QString path = setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
    Config cfg;
    putConfig(path, R"({"font_size":15,)");
    EXPECT_FALSE(cfg.reload());
    EXPECT_EQ(cfg.fontSize(), 14);
    EXPECT_FALSE(cfg.loadFailed()) << "later changes would not be saved";
    putConfig(path, R"({"font_size":16})");
    EXPECT_TRUE(cfg.reload());
    EXPECT_EQ(cfg.fontSize(), 16);

    // A file that was bad at launch and is mended: its values count, and saving resumes.
    putConfig(path, "{");
    Config late;
    ASSERT_TRUE(late.loadFailed());
    late.setFontSize(20);
    putConfig(path, R"({"font_size":17})");
    EXPECT_TRUE(late.reload());
    EXPECT_EQ(late.fontSize(), 17);
    late.setFontSize(18);
    EXPECT_EQ(fontSizeOnDisk(path), 18);
}

TEST(ConfigParseFailureGuard, Ants8090ReloadKeepsASaveStillWaiting) {
    QTemporaryDir tmp;
    ants_test::XdgGuard envGuard;
    const QString path =
        setupSandbox(tmp, envGuard, R"({"font_size":14,"theme":"Dark"})") + "/config.json";
    HeldFlock held(path);
    ASSERT_GE(held.fd, 0);
    Config cfg;
    cfg.setSaveRetryDelayForTest(20);
    cfg.setFontSize(15);
    putConfig(path, R"({"font_size":14,"theme":"Light"})");
    ASSERT_TRUE(cfg.reload());
    EXPECT_EQ(cfg.fontSize(), 15) << "the waiting change was dropped";
    EXPECT_EQ(cfg.theme(), QStringLiteral("Light"));
    held.release();
    QElapsedTimer t;
    t.start();
    while (fontSizeOnDisk(path) != 15 && t.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    EXPECT_EQ(fontSizeOnDisk(path), 15);
}

// ANTS-8090 — Invariant 11: a save that took in another writer's change is not
// passed over as our own write.
TEST(ConfigParseFailureGuard, Ants8090ATakenInChangeStillNeedsApplying) {
    QTemporaryDir tmp;
    ants_test::XdgGuard envGuard;
    const QString path = setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
    Config cfg;
    cfg.setFontSize(15);
    EXPECT_TRUE(cfg.isAppliedOwnWrite(configBytes(path)));
    Config other;
    other.setTheme(QStringLiteral("Light"));
    cfg.setFontSize(16);
    cfg.setFontSize(17);   // a second save must not hide it
    EXPECT_FALSE(cfg.isAppliedOwnWrite(configBytes(path)));
    ASSERT_TRUE(cfg.reload());
    cfg.setFontSize(18);
    EXPECT_TRUE(cfg.isAppliedOwnWrite(configBytes(path)));
}

TEST(ConfigParseFailureGuard, Ants8090AScratchConfigNeverWrites) {
    QTemporaryDir tmp;
    ants_test::XdgGuard envGuard;
    const QString path = setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
    Config c = Config::scratch({{QStringLiteral("font_size"), 20}});
    c.setFontSize(21);
    EXPECT_EQ(c.rawData().value(QStringLiteral("font_size")).toInt(), 21);
    EXPECT_EQ(fontSizeOnDisk(path), 14);
}

// ANTS-8094 — a change whose write failed (a full disk) is written later: at
// the next retry, or when the Config goes.
TEST(ConfigParseFailureGuard, Ants8094AFailedWriteIsTriedAgain) {
    for (const bool waitForRetry : {true, false}) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ants_test::XdgGuard envGuard;
        const QString cfgPath =
            setupSandbox(tmp, envGuard, R"({"font_size":14})") + "/config.json";
        auto cfg = std::make_unique<Config>();
        cfg->setSaveRetryDelayForTest(20);
        g_fsyncTempForTest = [](int) { return -1; };
        cfg->setFontSize(15);
        g_fsyncTempForTest = nullptr;
        EXPECT_EQ(fontSizeOnDisk(cfgPath), 14) << "premise: the write failed";
        if (waitForRetry) {
            QElapsedTimer t;
            t.start();
            while (fontSizeOnDisk(cfgPath) != 15 && t.elapsed() < 5000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        } else {
            cfg.reset();
        }
        EXPECT_EQ(fontSizeOnDisk(cfgPath), 15) << "retry " << waitForRetry;
    }
}
