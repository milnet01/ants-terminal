// Feature-conformance test for spec.md (canonical:
// docs/specs/ANTS-1337-first-run-trust-gate-ants.md). Phase 1: infrastructure + engine API.
//
// VT-* tests exercise VerifyEngine::loadGateConfig with the three
// trust-client states (nullptr / AlwaysTrust / AlwaysDeny /
// FilePersistedTrustClient with explicit pre-loaded trust).
// TF-* tests pin the trust-file format + mode 0600.
//
// Modal + MCP envelope tests live in Phase 2 (test_chrome bundle).

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "configbackup.h"
#include "verifyengine.h"
#include "verifytrust.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>

#include <regex>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <string>
#include <vector>

#include <gtest/gtest.h>

ANTS_TEST_SCOPE();

namespace {

// Build a minimal valid .ants/verify.json inside a freshly-created
// project root. Returns the canonical project path. The fixture
// also writes a CMakeLists.txt so the auto-detect fallback has
// something to return (Build gate via `cmake --build build`).
QString makeProject(QTemporaryDir &tmp, const QByteArray &verifyJson) {
    const QString root = tmp.path();
    QDir().mkpath(root + QStringLiteral("/.ants"));
    QFile cfg(root + QStringLiteral("/.ants/verify.json"));
    if (!cfg.open(QIODevice::WriteOnly | QIODevice::Truncate)) return root;
    if (cfg.write(verifyJson) < 0) return root;
    cfg.close();

    // Auto-detect fallback needs SOMETHING to detect. CMakeLists.txt
    // beside a build/ folder is the simplest trigger — the engine emits a
    // "cmake --build build" Build gate when it sees both.
    QDir().mkpath(root + QStringLiteral("/build"));
    QFile cmake(root + QStringLiteral("/CMakeLists.txt"));
    if (!cmake.open(QIODevice::WriteOnly | QIODevice::Truncate)) return root;
    if (cmake.write("project(stub)\n") < 0) return root;
    cmake.close();

    return root;
}

// Schema uses top-level "build" / "tests" / "lint" keys per
// docs/specs/ANTS-1289-verify-changes-mcp-tool.md § 2.4; each maps to a {command, format}
// object.
constexpr char kSampleConfig[] =
    "{\n"
    "  \"build\": {\"command\": \"echo bespoke-build\"}\n"
    "}\n";

// ---- VT-* engine tests --------------------------------------------

// ---- TF-L* default location (ANTS-6768) ---------------------------

// Points XDG_CONFIG_HOME at a fresh directory, with QStandardPaths' test
// mode off so it is honoured, and puts both back on destruction.
struct ConfigHome {
    QTemporaryDir dir;
    QByteArray oldXdg = qgetenv("XDG_CONFIG_HOME");
    bool hadXdg = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    bool oldTestMode = QStandardPaths::isTestModeEnabled();
    ConfigHome() {
        QStandardPaths::setTestModeEnabled(false);
        qputenv("XDG_CONFIG_HOME", dir.path().toLocal8Bit());
    }
    ~ConfigHome() {
        if (hadXdg) qputenv("XDG_CONFIG_HOME", oldXdg);
        else qunsetenv("XDG_CONFIG_HOME");
        QStandardPaths::setTestModeEnabled(oldTestMode);
    }
    QString target() const {
        return dir.path() + QStringLiteral("/ants-terminal/verify-trust.json");
    }
    // Where the file sat before: Qt's per-application config folder.
    QString legacy() const {
        return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
               + QStringLiteral("/verify-trust.json");
    }
};

bool writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate)
           && f.write(bytes) == bytes.size();
}

QByteArray readFile(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// A config the old file trusts by SHA.
constexpr char kLegacyConfig[] = "{\"build\": {\"command\": \"echo legacy\"}}\n";

QByteArray legacyTrustJson() {
    const QByteArray sha = QCryptographicHash::hash(
        QByteArray(kLegacyConfig), QCryptographicHash::Sha256).toHex();
    return "{\"version\":1,\"trusted_shas\":{\"" + sha + "\":{}},\"trusted_repos\":{}}";
}

// ---- TF-* trust-file format tests ---------------------------------

// ---- MD-* trust prompt (ANTS-1337 § 4.3) ---------------------------
// MD-1 and MD-2's checkbox are checked on the built dialog in
// test_verify_trust_prompt.cpp (ANTS-5480). What a click does is decided
// after exec(), which a unit test cannot drive, so that half stays a
// source scrape of showPrompt alone.

// ---- MCP envelope wiring (Phase 2) --------------------------------

// TF-14 (ANTS-8082) — a corrupt file replaced by a good one between the read
// and the move is kept, and read.
QString g_replacedPath;
}  // namespace

void verifyCorruptReplacedMidRead() {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    g_replacedPath = tmp.path() + QStringLiteral("/verify-trust.json");
    {
        QFile f(g_replacedPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("{ not json");
    }
    VerifyTrust::g_afterCorruptReadForTest = [] {
        VerifyTrust::g_afterCorruptReadForTest = nullptr;
        // A new file renamed into place, as a save by another process is.
        QFile f(g_replacedPath + QStringLiteral(".next"));
        if (!f.open(QIODevice::WriteOnly)) return;
        f.write("{\"version\":1,\"trusted_shas\":{\"abc\":{}},\"trusted_repos\":{}}\n");
        f.close();
        std::rename(QFile::encodeName(f.fileName()).constData(),
                    QFile::encodeName(g_replacedPath).constData());
    };
    VerifyTrust::FilePersistedTrustClient client(g_replacedPath);
    VerifyTrust::g_afterCorruptReadForTest = nullptr;
    QFile f(g_replacedPath);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << "TF-14 the newer file stays in place";
    expect(f.readAll().contains("abc"), "TF-14 the newer file is not moved aside");
}

TEST(VerifyTrustGate, CorruptReplacedMidRead) {
    expect_reset();
    verifyCorruptReplacedMidRead();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, VT1TrustedSHABespokeGatesHonoured) {
    expect_reset();
    // VT-1 trusted SHA → bespoke gates honoured; verifyUntrusted=false.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString root = makeProject(tmp, kSampleConfig);

        VerifyTrust::AlwaysTrustClient client;
        QString source;
        bool untrusted = false;
        const auto gates = VerifyEngine::loadGateConfig(
            root, &source, &client, &untrusted);

        expect(gates.size() == 1, "VT-1 one bespoke gate returned");
        expect(source == QStringLiteral(".ants/verify.json"),
               (std::string("VT-1 configSource bespoke, got ")
                + source.toStdString()).c_str());
        expect(!untrusted, "VT-1 verifyUntrusted=false");
        if (!gates.isEmpty()) {
            expect(gates.first().command.contains(
                       QStringLiteral("bespoke-build")),
                   "VT-1 command is the bespoke one");
        }
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, VT2UntrustedSHAAutoDetectFallback) {
    expect_reset();
    // VT-2 untrusted SHA → auto-detect fallback;
    //      verifyUntrusted=true; configSource=untrusted-bespoke.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString root = makeProject(tmp, kSampleConfig);

        VerifyTrust::AlwaysDenyClient client;
        QString source;
        bool untrusted = false;
        const auto gates = VerifyEngine::loadGateConfig(
            root, &source, &client, &untrusted);

        expect(untrusted, "VT-2 verifyUntrusted=true");
        expect(source == QStringLiteral("auto (untrusted-bespoke)"),
               (std::string("VT-2 configSource flagged, got ")
                + source.toStdString()).c_str());
        // Bespoke command must NOT appear in the returned gates.
        bool bespokeLeaked = false;
        for (const auto &g : gates) {
            if (g.command.contains(QStringLiteral("bespoke-build"))) {
                bespokeLeaked = true; break;
            }
        }
        expect(!bespokeLeaked, "VT-2 bespoke command did not leak");
        bool autoDetected = false;
        for (const auto &g : gates)
            autoDetected = autoDetected
                || g.command.contains(QStringLiteral("cmake --build build"));
        expect(autoDetected, "VT-2 the auto-detected build gate came back");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, VT6NullptrTrustClientBespokeHonouredPhase) {
    expect_reset();
    // VT-6 nullptr trust client → bespoke honoured (Phase-1 back-compat).
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString root = makeProject(tmp, kSampleConfig);

        QString source;
        bool untrusted = false;
        const auto gates = VerifyEngine::loadGateConfig(
            root, &source, /*trustClient*/ nullptr, &untrusted);

        expect(gates.size() == 1, "VT-6 one bespoke gate returned");
        expect(source == QStringLiteral(".ants/verify.json"),
               "VT-6 configSource bespoke (back-compat)");
        expect(!untrusted, "VT-6 verifyUntrusted=false (back-compat)");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, VT3TrustedRepoSHAPinMatchingBespoke) {
    expect_reset();
    // VT-3 trusted repo with SHA-pin matching → bespoke honoured.
    // Uses FilePersistedTrustClient with explicit-path ctor to avoid
    // touching the real ~/.config dir.
    [&] {
        QTemporaryDir trustHome; ASSERT_TRUE(trustHome.isValid());
        QTemporaryDir projTmp; ASSERT_TRUE(projTmp.isValid());
        const QString root = makeProject(projTmp, kSampleConfig);
        const QString rootCanon = QFileInfo(root).canonicalFilePath();

        const QString trustPath =
            trustHome.path() + QStringLiteral("/verify-trust.json");
        VerifyTrust::FilePersistedTrustClient client(trustPath);
        // Pre-trust the repo with the current SHA.
        const QByteArray cfgBytes = kSampleConfig;
        // Compute SHA via the same helper the engine will use.
        // We trust the SHA directly here (simpler than computing in
        // the test).
        QFile cfg(root + QStringLiteral("/.ants/verify.json"));
        ASSERT_TRUE(cfg.open(QIODevice::ReadOnly));
        const QByteArray actualBytes = cfg.readAll();
        cfg.close();
        const QByteArray shaBin =
            QCryptographicHash::hash(actualBytes,
                                     QCryptographicHash::Sha256);
        const QString shaHex = QString::fromLatin1(shaBin.toHex());
        ASSERT_TRUE(client.addTrustedRepo(rootCanon, shaHex,
                                          /*untilShaChanges*/ true));

        QString source; bool untrusted = false;
        const auto gates = VerifyEngine::loadGateConfig(
            root, &source, &client, &untrusted);
        expect(gates.size() == 1, "VT-3 repo-trust honours bespoke");
        // Auto-detect also yields one gate here, so name what came back.
        expect(source == QStringLiteral(".ants/verify.json"),
               "VT-3 configSource is the bespoke file");
        expect(!gates.isEmpty()
                   && gates.first().command.contains(QStringLiteral("bespoke-build")),
               "VT-3 command is the bespoke one");
        expect(!untrusted, "VT-3 verifyUntrusted=false");
        (void)cfgBytes;
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF1TrustFileWrittenMode0600) {
    expect_reset();
    // TF-1 trust file written with mode 0600.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        VerifyTrust::FilePersistedTrustClient client(path);
        ASSERT_TRUE(client.addTrustedSha(
            QStringLiteral("0000000000000000000000000000000000000000"
                           "000000000000000000000000")));

        struct stat st{};
        ASSERT_EQ(0, ::lstat(path.toLocal8Bit().constData(), &st));
        const int mode = st.st_mode & 0777;
        expect(mode == 0600,
               (std::string("TF-1 mode 0600 expected, got 0")
                + std::to_string(mode)).c_str());
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF2Atomic) {
    expect_reset();
    // TF-2 atomic — the .tmp sibling doesn't linger after success.
    // (We can't easily SIGKILL mid-write in a unit test; the
    // post-rename check is the best proxy.)
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        VerifyTrust::FilePersistedTrustClient client(path);
        ASSERT_TRUE(client.addTrustedSha(
            QStringLiteral("abcd1234567890123456789012345678901234567"
                           "89012345678901234567890")));  // 64 hex (ANTS-1614)

        expect(QFile::exists(path), "TF-2 final file present");
        // Only the file and its lock file remain (ANTS-6475 — the temp
        // file's name is unique, so look for any sibling).
        const QStringList left = QDir(tmp.path()).entryList(QDir::Files);
        expect(left == QStringList({QStringLiteral("verify-trust.json"),
                                    QStringLiteral("verify-trust.json.lock")}),
               "TF-2 no temp file lingers");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF3CorruptJSONEmptyTrustSet) {
    expect_reset();
    // TF-3 corrupt JSON → empty trust set; subsequent write replaces.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        // Pre-place garbage.
        QFile bad(path);
        ASSERT_TRUE(bad.open(QIODevice::WriteOnly));
        ASSERT_GT(bad.write("not valid json {{{"), 0);
        bad.close();

        VerifyTrust::FilePersistedTrustClient client(path);
        // Internal state is empty: no config is trusted.
        expect(client.outcomeForConfig(QStringLiteral("/tf3"), QByteArray(kSampleConfig))
                       .outcome != VerifyTrust::Outcome::Trusted,
               "TF-3 a corrupt file trusts nothing");
        // The next save overwrites the corrupt file.
        const QString sha3 = QStringLiteral("deadbeefcafef00d12345678901234567890123456"
                                            "7890123456789012345678");  // 64 hex (ANTS-1614)
        ASSERT_TRUE(client.addTrustedSha(sha3));

        // Read back, confirm it parses now.
        QFile good(path);
        ASSERT_TRUE(good.open(QIODevice::ReadOnly));
        const QByteArray bytes = good.readAll();
        good.close();
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(bytes, &perr);
        expect(perr.error == QJsonParseError::NoError,
               "TF-3 corrupt file replaced by valid JSON");
        expect(doc.object().value(QStringLiteral("trusted_shas")).toObject().contains(sha3),
               "TF-3 the replacement holds the added SHA");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF5SaveToDiskChecksWriteFlushClosePermissions) {
    expect_reset();
    // TF-5 (ANTS-5082) — saveToDisk checks the write, flush, close and
    // permissions before renaming. Source-scrape: a full disk cannot be
    // simulated here.
    [&] {
        const QString srcPath =
            QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/verifytrust.cpp");
        QFile sf(srcPath);
        ASSERT_TRUE(sf.open(QIODevice::ReadOnly | QIODevice::Text))
            << "cannot read " << srcPath.toStdString();
        const QString code = QString::fromUtf8(sf.readAll());
        const int s = code.indexOf(QStringLiteral("::saveToDisk("));
        ASSERT_GE(s, 0);
        const QString body = code.mid(s, 3000);
        expect(body.contains(QStringLiteral("f.write(bytes) == bytes.size()"))
                   && body.contains(QStringLiteral("f.flush()"))
                   && body.contains(QStringLiteral("!setOwnerOnlyPerms(tmp)")),
               "TF-5 save checks write, flush and permissions before rename");
        const QString save = QString::fromStdString(ants_test::slurpFunctionBody(
            code.toStdString(), "::saveToDisk("));
        const int closed = save.indexOf(QStringLiteral("f.close();"));
        const int renamed = save.indexOf(QStringLiteral("std::rename("));
        expect(closed >= 0 && renamed > closed
                   && save.mid(closed, renamed - closed)
                          .contains(QStringLiteral("f.error() != QFileDevice::NoError")),
               "TF-5 save checks the close before rename");
        // Auto-remove stays on until the rename has happened.
        expect(renamed >= 0
                   && save.indexOf(QStringLiteral("f.setAutoRemove(false)")) > renamed
                   && save.count(QStringLiteral("setAutoRemove(")) == 1,
               "TF-5 a failed save removes its temp file");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF6CorruptTrustFileMovedAsideDestroyed) {
    expect_reset();
    // TF-6 (ANTS-5082) — a corrupt trust file is moved aside, not destroyed.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        QFile bad(path);
        ASSERT_TRUE(bad.open(QIODevice::WriteOnly));
        ASSERT_GT(bad.write("corrupt trust {{{"), 0);
        bad.close();

        VerifyTrust::FilePersistedTrustClient client(path);
        const QStringList aside = QDir(tmp.path()).entryList(
            { QStringLiteral("verify-trust.json.corrupt.*") }, QDir::Files);
        expect(aside.size() == 1, "TF-6 corrupt file moved aside");
        if (aside.size() == 1) {
            QFile kept(QDir(tmp.path()).filePath(aside.first()));
            ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
            expect(kept.readAll() == QByteArray("corrupt trust {{{"),
                   "TF-6 moved-aside copy keeps the original bytes");
        }
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF4TrustFileStampedFUTURESchemaVersion) {
    expect_reset();
    // TF-4 (ANTS-1825) — a trust file stamped with a FUTURE schema
    // version is refused: the v1 reader honours none of its entries
    // (fail-closed) and a subsequent write no-ops, leaving the newer
    // file byte-identical (no downgrade-clobber).
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");

        // A real SHA so we can prove the future file's trust entry is
        // NOT honoured via outcomeForConfig.
        const QByteArray cfgBytes =
            "{\"build\":{\"command\":\"echo hi\"}}";
        const QString shaHex = QString::fromLatin1(
            QCryptographicHash::hash(cfgBytes,
                                     QCryptographicHash::Sha256).toHex());

        const QByteArray futureFile =
            QByteArray("{\n  \"version\": 999,\n  "
                       "\"trusted_shas\": {\n    \"")
            + shaHex.toLatin1()
            + "\": {\"first_trusted\": \"x\"}\n  }\n}\n";
        {
            QFile f(path);
            ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ASSERT_GT(f.write(futureFile), 0);
            f.close();
        }

        VerifyTrust::FilePersistedTrustClient client(path);

        // Fail-closed: the future file's trusted SHA must NOT be
        // honoured (base client has no modal → Headless, never
        // Trusted). Without the gate, the v999 entry would load and
        // this would return Trusted.
        const auto dec =
            client.outcomeForConfig(QStringLiteral("/some/proj"), cfgBytes);
        expect(dec.outcome != VerifyTrust::Outcome::Trusted,
               "TF-4 future-schema trust entry not honoured "
               "(fail-closed)");

        // Refuse-to-clobber: a write attempt no-ops (returns false)
        // and leaves the newer file untouched.
        const bool saved =
            client.addTrustedSha(QString(64, QLatin1Char('b')));
        expect(!saved,
               "TF-4 addTrustedSha no-ops under a future-schema file");

        QFile after(path);
        ASSERT_TRUE(after.open(QIODevice::ReadOnly));
        const QByteArray onDiskAfter = after.readAll();
        after.close();
        expect(onDiskAfter == futureFile,
               "TF-4 future-schema file left byte-identical "
               "(no downgrade-clobber)");

        // TF-9 — a trust whose save failed is not honoured later in the
        // session. The in-memory map is what outcomeForConfig reads, so
        // an entry left behind by a failed save would read as Trusted.
        expect(!client.addTrustedSha(shaHex),
               "TF-9 addTrustedSha reports the failed save");
        expect(client.outcomeForConfig(QStringLiteral("/some/proj"), cfgBytes)
                   .outcome != VerifyTrust::Outcome::Trusted,
               "TF-9 a SHA whose save failed is not trusted afterwards");
        expect(!client.addTrustedRepo(QStringLiteral("/some/proj"), shaHex,
                                      /*untilShaChanges=*/false),
               "TF-9 addTrustedRepo reports the failed save");
        expect(client.outcomeForConfig(QStringLiteral("/some/proj"), cfgBytes)
                   .outcome != VerifyTrust::Outcome::Trusted,
               "TF-9 a repo whose save failed is not trusted afterwards");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF10ClientSeesTrustAnotherProcessWrote) {
    expect_reset();
    // TF-10 (ANTS-5411) — a client sees a trust another process wrote after
    // it loaded, and a revocation the same way. `a` is ants-mcpd's long-lived
    // client; `b` stands in for the terminal granting trust from its prompt.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        const QByteArray cfg("{\"gates\":[\"ctest\"]}\n");
        const QString sha = QString::fromLatin1(
            QCryptographicHash::hash(cfg, QCryptographicHash::Sha256).toHex());
        VerifyTrust::FilePersistedTrustClient a(path);
        expect(a.outcomeForConfig(QStringLiteral("/p"), cfg).outcome
                   == VerifyTrust::Outcome::Headless,
               "TF-10 untrusted before any grant");
        {
            VerifyTrust::FilePersistedTrustClient b(path);
            ASSERT_TRUE(b.addTrustedSha(sha));
        }
        expect(a.outcomeForConfig(QStringLiteral("/p"), cfg).outcome
                   == VerifyTrust::Outcome::Trusted,
               "TF-10 a trust written after load is honoured");
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("{\"version\":1,\"trusted_shas\":{},\"trusted_repos\":{}}\n");
        f.close();
        expect(a.outcomeForConfig(QStringLiteral("/p"), cfg).outcome
                   != VerifyTrust::Outcome::Trusted,
               "TF-10 a trust revoked after load is no longer honoured");
    }();
    EXPECT_EQ(0, expect_finish());
}

void verifyTF13TrustFileCannotReadReplaced() {
    // TF-13 (ANTS-5846) — a trust file that cannot be read is not replaced.
    [&] {
        if (::geteuid() == 0) return;   // root reads it anyway
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QStringLiteral("/verify-trust.json");
        const QString first(64, QLatin1Char('a'));
        const QString second(64, QLatin1Char('b'));
        {
            VerifyTrust::FilePersistedTrustClient seed(path);
            ASSERT_TRUE(seed.addTrustedSha(first));
        }
        ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::Permissions()));
        VerifyTrust::FilePersistedTrustClient client(path);
        expect(!client.addTrustedSha(second),
               "TF-13 a save over an unreadable trust file is refused");
        ASSERT_TRUE(QFile::setPermissions(
            path, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        ASSERT_TRUE(client.addTrustedSha(second));
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        const QByteArray onDisk = f.readAll();
        expect(onDisk.contains(first.toLatin1()) && onDisk.contains(second.toLatin1()),
               "TF-13 both entries are kept once the file is readable");
    }();
}

TEST(VerifyTrustGate, TF13TrustFileCannotReadReplaced) {
    expect_reset();
    verifyTF13TrustFileCannotReadReplaced();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF12FileVersionReadsCurrentSchema) {
    expect_reset();
    // TF-12 — a file with no `version` reads as the current schema.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QStringLiteral("/verify-trust.json");
        const QByteArray cfgBytes = "{\"build\":{\"command\":\"echo tf12\"}}";
        const QByteArray shaHex =
            QCryptographicHash::hash(cfgBytes, QCryptographicHash::Sha256).toHex();
        ASSERT_TRUE(writeFile(path, "{\"trusted_shas\":{\"" + shaHex + "\":{}}}"));
        VerifyTrust::FilePersistedTrustClient client(path);
        expect(client.outcomeForConfig(QStringLiteral("/tf12"), cfgBytes).outcome
                   == VerifyTrust::Outcome::Trusted,
               "TF-12 a trust file with no version is honoured");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF7FirstTrustedDateEntryWasFirst) {
    expect_reset();
    // TF-7 (ANTS-5082) — first_trusted is the date an entry was first
    // trusted: a later save keeps it, and only a new entry gets a new date.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        const QString oldSha(64, QLatin1Char('a'));
        const QByteArray seeded =
            QByteArray("{\n  \"version\": 1,\n  \"trusted_shas\": {\"")
            + oldSha.toLatin1()
            + "\": {\"first_trusted\": \"2020-01-02T03:04:05Z\"}},\n"
              "  \"trusted_repos\": {\"/old/repo\": {\"first_trusted\": "
              "\"2021-01-02T03:04:05Z\", \"sha\": \""
            + oldSha.toLatin1() + "\", \"until_sha_changes\": true}}\n}\n";
        {
            QFile f(path);
            ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ASSERT_GT(f.write(seeded), 0);
        }

        VerifyTrust::FilePersistedTrustClient client(path);
        const QString newSha(64, QLatin1Char('c'));
        ASSERT_TRUE(client.addTrustedSha(newSha));
        ASSERT_TRUE(client.addTrustedSha(oldSha, QStringLiteral("again")));

        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject shas =
            root.value(QStringLiteral("trusted_shas")).toObject();
        const QString firstTrusted = QStringLiteral("first_trusted");
        expect(shas.value(oldSha).toObject().value(firstTrusted).toString()
                   == QStringLiteral("2020-01-02T03:04:05Z"),
               "TF-7 an existing SHA keeps its first_trusted date");
        expect(root.value(QStringLiteral("trusted_repos")).toObject()
                       .value(QStringLiteral("/old/repo")).toObject()
                       .value(firstTrusted).toString()
                   == QStringLiteral("2021-01-02T03:04:05Z"),
               "TF-7 an existing repo keeps its first_trusted date");
        expect(!shas.value(newSha).toObject().value(firstTrusted)
                    .toString().isEmpty(),
               "TF-7 a new SHA gets a first_trusted date");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF8SharedTrustFileWarnedButHonoured) {
    expect_reset();
    // TF-8 (ANTS-5082) — ANTS-1337 § 6: a trust file other users can read
    // is warned about on load, and its entries are still honoured.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path =
            tmp.path() + QStringLiteral("/verify-trust.json");
        const QByteArray cfgBytes = "{\"build\":{\"command\":\"echo tf8\"}}";
        const QString shaHex = QString::fromLatin1(
            QCryptographicHash::hash(cfgBytes,
                                     QCryptographicHash::Sha256).toHex());
        {
            QFile f(path);
            ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ASSERT_GT(f.write(QByteArray("{\"version\":1,\"trusted_shas\":{\"")
                              + shaHex.toLatin1() + "\":{}}}"), 0);
        }
        ASSERT_EQ(0, ::chmod(path.toLocal8Bit().constData(), 0644));

        QFile cap(tmp.path() + QStringLiteral("/stderr.txt"));
        ASSERT_TRUE(cap.open(QIODevice::WriteOnly));
        std::fflush(stderr);
        const int savedErr = ::dup(2);
        ASSERT_GE(savedErr, 0);
        // No ASSERT until stderr is restored.
        ::dup2(cap.handle(), 2);
        bool trusted = false;
        {
            VerifyTrust::FilePersistedTrustClient client(path);
            trusted = client.outcomeForConfig(QStringLiteral("/tf8/proj"),
                                              cfgBytes).outcome
                      == VerifyTrust::Outcome::Trusted;
        }
        std::fflush(stderr);
        ::dup2(savedErr, 2);
        ::close(savedErr);
        cap.close();

        QFile logged(cap.fileName());
        ASSERT_TRUE(logged.open(QIODevice::ReadOnly));
        const QByteArray text = logged.readAll();
        expect(text.contains(path.toLocal8Bit()) && text.contains("other users"),
               "TF-8 a trust file other users can read is warned about");
        expect(trusted, "TF-8 a trust file other users can read is still honoured");

        // The next save narrows it.
        VerifyTrust::FilePersistedTrustClient saver(path);
        ASSERT_TRUE(saver.addTrustedSha(QString(64, QLatin1Char('d'))));
        struct stat narrowed{};
        expect(::lstat(path.toLocal8Bit().constData(), &narrowed) == 0
                   && (narrowed.st_mode & 0777) == 0600,
               "TF-8 the next save narrows the file to 0600");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TF11TwoProcessesWritingTrustFileOnce) {
    expect_reset();
    // TF-11 (ANTS-6475) — two processes writing the trust file at once.
    const QByteArray cfgA = "{\"build\":{\"command\":\"echo tf11\"}}";
    const QString shaA = QString::fromLatin1(
        QCryptographicHash::hash(cfgA, QCryptographicHash::Sha256).toHex());
    // (a) The write lock is taken: while another holder has it, a save
    // is refused and the file is not written.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QStringLiteral("/verify-trust.json");
        VerifyTrust::FilePersistedTrustClient client(path);
        bool saved = true;
        bool repoSaved = true;
        {
            ConfigWriteLock held(path);
            ASSERT_TRUE(held.acquired());
            saved = client.addTrustedSha(shaA);
            repoSaved = client.addTrustedRepo(QStringLiteral("/tf11"), shaA);
        }
        expect(!repoSaved, "TF-11a a repo trust refuses without the write lock too");
        expect(!saved && !QFile::exists(path),
               "TF-11a a save waits for the write lock and refuses without it");
        expect(client.outcomeForConfig(QStringLiteral("/tf11"), cfgA).outcome
                   != VerifyTrust::Outcome::Trusted,
               "TF-11a the refused trust is rolled back");
    }();
    // (b) A save writes through its own temp file, so another writer's
    // half-written `<path>.tmp` is neither truncated nor renamed into place.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QStringLiteral("/verify-trust.json");
        QFile other(path + QStringLiteral(".tmp"));
        ASSERT_TRUE(other.open(QIODevice::WriteOnly));
        ASSERT_GT(other.write("half-written"), 0);
        other.close();
        VerifyTrust::FilePersistedTrustClient client(path);
        expect(client.addTrustedSha(shaA), "TF-11b the save succeeds");
        QFile check(path + QStringLiteral(".tmp"));
        expect(check.open(QIODevice::ReadOnly) && check.readAll() == "half-written",
               "TF-11b another writer's temp file is left alone");
    }();
    // (c) Writers in separate processes, each adding its own SHAs, lose
    // none of each other's entries.
    [&] {
        QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QStringLiteral("/verify-trust.json");
        constexpr qsizetype kProcs = 4;
        constexpr qsizetype kEach = 25;
        std::vector<pid_t> kids;
        for (int p = 0; p < kProcs; ++p) {
            const pid_t pid = ::fork();
            ASSERT_GE(pid, 0);
            if (pid == 0) {
                VerifyTrust::FilePersistedTrustClient client(path);
                int failed = 0;
                for (int i = 0; i < kEach; ++i) {
                    const QString sha =
                        QStringLiteral("%1%2").arg(p, 2, 10, QLatin1Char('0'))
                            .arg(i, 62, 10, QLatin1Char('0'));
                    // ANTS-6808 — TF-11 lets a save refuse when the lock
                    // stays busy past its GUI-thread wait, which a loaded
                    // run (the CI image) reaches. What TF-11c guards is that
                    // no SAVED entry is lost, so a refusal is retried.
                    bool saved = false;
                    for (int t = 0; t < 20 && !saved; ++t)
                        saved = client.addTrustedSha(sha);
                    if (!saved) ++failed;
                }
                ::_exit(failed == 0 ? 0 : 1);
            }
            kids.push_back(pid);
        }
        bool allSaved = true;
        for (pid_t pid : kids) {
            int status = 0;
            ::waitpid(pid, &status, 0);
            allSaved = allSaved && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        expect(allSaved, "TF-11c every concurrent save succeeds");
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        const QJsonObject shas = QJsonDocument::fromJson(f.readAll()).object()
                                     .value(QStringLiteral("trusted_shas")).toObject();
        expect(shas.size() == kProcs * kEach,
               (std::string("TF-11c every process's SHAs survive: expected ")
                + std::to_string(kProcs * kEach) + ", got "
                + std::to_string(shas.size())).c_str());
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, TFL1DefaultFileSitsSettings) {
    expect_reset();
    // TF-L1 the default file sits in the settings folder.
    [&] {
        ConfigHome home; ASSERT_TRUE(home.dir.isValid());
        VerifyTrust::FilePersistedTrustClient client;
        expect(client.trustFilePath() == home.target(),
               ("TF-L1 default path is <config>/ants-terminal/verify-trust.json, got "
                + client.trustFilePath().toStdString()).c_str());
    }();
    // TF-L2 an old file is carried across whole, at mode 0600, and trusted.
    [&] {
        ConfigHome home; ASSERT_TRUE(home.dir.isValid());
        ASSERT_TRUE(writeFile(home.legacy(), legacyTrustJson()));
        ::chmod(home.legacy().toLocal8Bit().constData(), 0644);
        VerifyTrust::FilePersistedTrustClient client;
        expect(readFile(home.target()) == legacyTrustJson(),
               "TF-L2 the old file's bytes are at the new path");
        expect(!QFile::exists(home.legacy()), "TF-L2 the old file is moved, not copied");
        struct stat st{};
        expect(::lstat(home.target().toLocal8Bit().constData(), &st) == 0
                   && (st.st_mode & 0777) == 0600,
               "TF-L2 the carried file is mode 0600");
        expect(client.outcomeForConfig(QStringLiteral("/nowhere"), QByteArray(kLegacyConfig))
                       .outcome == VerifyTrust::Outcome::Trusted,
               "TF-L2 what the old file trusted is still trusted");
    }();
    // TF-L3 both exist: the new file wins and the old one stays.
    [&] {
        ConfigHome home; ASSERT_TRUE(home.dir.isValid());
        const QByteArray current("{\"version\":1,\"trusted_shas\":{},\"trusted_repos\":{}}");
        ASSERT_TRUE(writeFile(home.legacy(), legacyTrustJson()));
        ASSERT_TRUE(writeFile(home.target(), current));
        VerifyTrust::FilePersistedTrustClient client;
        expect(readFile(home.target()) == current, "TF-L3 the new file is untouched");
        expect(readFile(home.legacy()) == legacyTrustJson(), "TF-L3 the old file stays");
    }();
    // TF-L4 a symlinked old file is not followed.
    [&] {
        ConfigHome home; ASSERT_TRUE(home.dir.isValid());
        const QString elsewhere = home.dir.path() + QStringLiteral("/elsewhere.json");
        ASSERT_TRUE(writeFile(elsewhere, legacyTrustJson()));
        QDir().mkpath(QFileInfo(home.legacy()).absolutePath());
        ASSERT_EQ(0, ::symlink(elsewhere.toLocal8Bit().constData(),
                               home.legacy().toLocal8Bit().constData()));
        VerifyTrust::FilePersistedTrustClient client;
        expect(!QFile::exists(home.target()), "TF-L4 a symlinked old file is not carried");
        expect(QFileInfo(home.legacy()).isSymLink(), "TF-L4 the symlink is left alone");
    }();
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, ModalPrompt) {
    expect_reset();
    const QString srcPath =
        QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
        + QStringLiteral("/../../../src/verifytrustmodal.cpp");
    QFile sf(srcPath);
    ASSERT_TRUE(sf.open(QIODevice::ReadOnly | QIODevice::Text))
        << "cannot read " << srcPath.toStdString();
    const QString code = QString::fromUtf8(sf.readAll());
    const QString body = QString::fromStdString(ants_test::slurpFunctionBody(
        code.toStdString(), "ModalClient::showPrompt("));
    ASSERT_FALSE(body.isEmpty());
    expect(body.contains(QStringLiteral(
               "addTrustedRepo(projectPath, shaHex, c.reprompt->isChecked())")),
           "MD-2 Trust this repo passes the checkbox's state");
    EXPECT_EQ(0, expect_finish());
}

TEST(VerifyTrustGate, MissingDefineMustFailBuildDrop) {
    expect_reset();
    // A missing define must fail the build, not drop MC-1 to MC-4 unseen.
    #ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
    const std::string rc = ants_test::slurpRemoteControl();
    // ANTS-1359 refactored cmdVerifyChanges into a thin RcGate wrapper
    // + a cmdVerifyChangesImpl that holds the trust-client wiring and
    // the new build-cache. Slurp both bodies and search the combined
    // text so the trust-gate invariants (MC-2..MC-4) keep firing
    // against whichever function carries them.
    const std::string wrapper =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdVerifyChanges");
    const std::string impl =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdVerifyChangesImpl");
    const std::string body = wrapper + "\n" + impl;
    expect(!wrapper.empty(), "MC-1 cmdVerifyChanges body slurped");
    // CC-T2 (audit 2026-09-26) — `body` always holds the joining newline, so
    // testing it could never fail; each half is checked on its own.
    expect(!impl.empty(), "MC-1 cmdVerifyChangesImpl body slurped");
    if (!wrapper.empty() && !impl.empty()) {
        // MC-2: response envelope carries the new field.
        expect(body.find("\"verify_untrusted\"") != std::string::npos,
               "MC-2 cmdVerifyChanges emits verify_untrusted field");
        // MC-3: trust client wired into VerifyOptions.
        expect(body.find("opts.trustClient") != std::string::npos,
               "MC-3 cmdVerifyChanges sets opts.trustClient");
        // MC-4: ANTS_VERIFY_TRUST_AUTOTRUST env-var bypass present
        // (transition window).
        // The read itself: a comment naming the variable does not count.
        expect(std::regex_search(body, std::regex(
                   R"(qgetenv\(\s*"ANTS_VERIFY_TRUST_AUTOTRUST"\))")),
               "MC-4 ANTS_VERIFY_TRUST_AUTOTRUST env-var bypass present");
    }
    EXPECT_EQ(0, expect_finish());
}
